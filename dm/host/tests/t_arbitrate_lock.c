// Lock words whose owner handle names no thread, against Horizon's KConditionVariable (issue #872):
// - ArbitrateLock (svc 0x1A, WaitForAddress): a tag that differs from the owner handle with the waiters bit returns success at once; an owner handle that names no thread
//   (0, an unused handle, a closed thread handle, an event's handle, the current-thread pseudo handle) answers InvalidHandle at once, with no wait and the word unchanged;
//   a handle that names a thread waits until ArbitrateUnlock (svc 0x1B) hands the lock over, also when that thread has exited with its handle still open or is the caller itself.
// - SignalProcessWideKey (svc 0x1D, SignalImpl): a condition waiter whose lock word names no thread gets the waiters bit set and its wait ended with InvalidState;
//   one whose word names a thread becomes a lock waiter behind it.
// - TLR[0x110] (CurrentThreadHandle, Horizon/SDK 22+): svc_thread_main_init and CreateThread/thread_main store the thread's handle (not its svcGetThreadId ID) at TLR+0x110,
//   so a mutex owner word taken from TLR+0x110 is accepted by ArbitrateLock.
// The host used to wait on the word alone in both, so a word of 0x40000000 (owner 0 with the waiters bit) held its caller until some thread released that address.
// Each call runs on a guest thread of its own, so a call that blocks shows as a failed check rather than a hang.
#include "../hle_thread.c"
#include <assert.h>
#include <unistd.h>

pthread_key_t g_key18, g_keytls, g_keytlr, g_keygate;
_Alignas(4096) uint64_t dm_gate_top[1024];
const uint8_t dm_gate_stubs[16 * 1024];

static uint32_t tlr_current_handle(void) {
    uint8_t *tlr = dm_slot_get(tlr);
    assert(tlr);
    return *(uint32_t *)(tlr + 0x110);
}
void dm_thread_enter(uint64_t entry, uint64_t arg, uint64_t sp) {
    (void)sp;
    ((void (*)(uint64_t))entry)(arg);
    uint64_t r[31] = {0}; svc_thread(0x0A, r);
    abort();
}

static _Atomic uint32_t g_worker_tlr;
static _Atomic int g_worker_release;
static void tlr_worker(uint64_t unused) {
    (void)unused;
    atomic_store_explicit(&g_worker_tlr, tlr_current_handle(), memory_order_release);
    while (!atomic_load_explicit(&g_worker_release, memory_order_acquire)) usleep(1000);
}

static void fp_status_worker(uint64_t arg) {
    uint64_t fpcr = 0, fpsr = 0;
#if defined(__aarch64__)
    __asm__ volatile("mrs %0, fpcr\n\tmrs %1, fpsr" : "=r"(fpcr), "=r"(fpsr));
#endif
    atomic_store((_Atomic uint64_t *)(uintptr_t)arg, (fpcr << 32) | fpsr);
}

static void check_create_thread_fp_status(void) {
    _Atomic uint64_t observed = 0;
    uint64_t frame[100] = {
        [1] = (uint64_t)fp_status_worker, [2] = (uint64_t)(uintptr_t)&observed,
        [4] = 44, [97] = 1u << 4, [98] = 1u << 24,
    };
    thr_svc_enter(frame, 0);
    assert(svc_thread(0x08, frame) && !frame[0]);
    thr_svc_leave();

    uint32_t child_handle = (uint32_t)frame[1];
    frame[97] = frame[98] = 0;
    pthread_mutex_lock(&G);
    thr_t *child = h_get(child_handle, O_THREAD);
    assert(child && child->init_fpcr == 1u << 24 && child->init_fpsr == 1u << 4);
    pthread_mutex_unlock(&G);
    uint64_t start[31] = {child_handle};
    assert(svc_thread(0x09, start) && !start[0]);
    uint64_t wait[31] = {0, (uint64_t)(uintptr_t)&child_handle, 1, (uint64_t)-1};
    assert(svc_thread(0x18, wait) && !wait[0]);
#if defined(__aarch64__)
    assert(atomic_load(&observed) == ((UINT64_C(1) << 56) | (1u << 4)));
#endif
    uint64_t close[31] = {child_handle};
    assert(svc_thread(0x16, close) && !close[0]);
}

static int g_fails, g_checks;
#define CHECK(c, ...) do { g_checks++; int ok_ = (c); if (!ok_) g_fails++; printf("%s ", ok_ ? "✓" : "✗"); printf(__VA_ARGS__); printf("\n"); } while (0)

static thr_t *new_thread(void) {
    thr_t *t = calloc(1, sizeof *t); assert(t);
    pthread_cond_init(&t->cv, NULL); pthread_cond_init(&t->pcv, NULL);
    t->started = t->entered = 1; t->prio = 44; t->mask = 7;
    pthread_mutex_lock(&G); t->handle = h_new(O_THREAD, t); t->all = g_all; g_all = t; pthread_mutex_unlock(&G);
    return t;
}
static _Atomic uint32_t *word_new(uint32_t v) {   // a lock word or condition key of its own for each case
    static _Atomic uint32_t words[128]; static int n;
    assert(n < (int)(sizeof words / sizeof *words));
    atomic_store(&words[n], v); return &words[n++];
}
typedef struct { thr_t *t; int num; uint64_t r[31]; _Atomic int done; pthread_t pt; } call_t;
static void *call_body(void *a) {
    call_t *c = a;
    pthread_setspecific(g_keythr, c->t);
    svc_thread(c->num, c->r);
    atomic_store(&c->done, 1);
    return NULL;
}
// Run svc num on guest thread t (x0..x3); the call_t stays allocated, as a call that never returns still uses it
static call_t *call_start(thr_t *t, int num, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3) {
    call_t *c = calloc(1, sizeof *c); assert(c);
    c->t = t; c->num = num; c->r[0] = x0; c->r[1] = x1; c->r[2] = x2; c->r[3] = x3;
    assert(!pthread_create(&c->pt, NULL, call_body, c));
    return c;
}
static int wait_kind(thr_t *t) { pthread_mutex_lock(&G); int k = t->wkind; pthread_mutex_unlock(&G); return k; }
// 1 once the call has returned, 0 once its thread waits with wait kind `kind` (when non-zero), -1 if neither happened within 2 s
static int call_settle(call_t *c, int kind) {
    for (int i = 0; i < 2000; i++) {
        if (atomic_load(&c->done)) { pthread_join(c->pt, NULL); return 1; }
        if (kind && wait_kind(c->t) == kind) return 0;
        usleep(1000);
    }
    return -1;
}
static const char *settled(int s) { return s == 1 ? "returned" : s == 0 ? "waiting" : "neither returned nor waiting after 2 s"; }

// ArbitrateLock with an owner that names a thread: the caller waits, and ArbitrateUnlock hands it the lock
static void waits_for(const char *what, thr_t *caller, uint32_t owner) {
    _Atomic uint32_t *w = word_new(owner | WAITERS_BIT);
    call_t *c = call_start(caller, 0x1A, owner, (uint64_t)w, caller->handle, 0);
    int s = call_settle(c, 1);
    CHECK(s == 0, "%s: the caller waits on the lock (%s)", what, settled(s));
    uint64_t r[31] = {(uint64_t)w}; svc_thread(0x1B, r);
    s = call_settle(c, 0);
    CHECK(s == 1 && c->r[0] == 0 && atomic_load(w) == caller->handle, "%s: ArbitrateUnlock hands it the lock (%s, result %#llx, word %#x, its handle %#x)",
          what, settled(s), (unsigned long long)c->r[0], atomic_load(w), caller->handle);
}

// One contended ArbitrateLock of `caller` on a word that names `owner`, released by ArbitrateUnlock: 1 when the caller polled the word and got success with the lock left free
// for its own code (never a waiter: the release cleared the word), 0 when it waited and the release handed it the lock, -1 for anything else.
// expect_wait: the release comes once the wait is registered; otherwise after 20 ms, which a poll of 10 s is still inside
static int lock_round(thr_t *caller, uint32_t owner, int expect_wait) {
    _Atomic uint32_t *w = word_new(owner | WAITERS_BIT);
    uint64_t polled = atomic_load_explicit(&caller->nlspin, memory_order_relaxed);
    call_t *c = call_start(caller, 0x1A, owner, (uint64_t)w, caller->handle, 0);
    if (expect_wait) { if (call_settle(c, 1) != 0) return -1; }
    else usleep(20000);
    uint64_t r[31] = {(uint64_t)w}; svc_thread(0x1B, r);
    if (call_settle(c, 0) != 1 || c->r[0] != 0) return -1;
    uint32_t v = atomic_load(w);
    uint64_t now_polled = atomic_load_explicit(&caller->nlspin, memory_order_relaxed);
    if (now_polled == polled + 1 && v == 0 && !wait_kind(caller)) return 1;
    return now_polled == polled && v == caller->handle ? 0 : -1;
}

int main(void) {
    alarm(60);
    plat_slots_init();
    guest_thread_init();
    uint32_t self = svc_thread_main_init();
    check_create_thread_fp_status();
    uint64_t ev[31] = {0}; assert(svc_thread(0x45, ev) && !ev[0]);   // CreateEvent: handles of another object
    uint32_t ev_w = (uint32_t)ev[1];

    // ArbitrateLock, owner handles that name no thread. Each caller exists before the closed handle is closed, so no caller takes over its slot
    thr_t *callers[5]; for (int i = 0; i < 5; i++) callers[i] = new_thread();
    thr_t *gone = new_thread(); uint32_t closed = gone->handle;
    { uint64_t r[31] = {closed}; assert(svc_thread(0x16, r) && !r[0]); }   // CloseHandle: the slot is free, the object is not exited
    struct { const char *what; uint32_t owner; } none[] = {
        {"owner 0 (the #872 word 0x40000000)", 0},
        {"an unused handle", 0x1000 + MAX_H - 1},
        {"a closed thread handle", closed},
        {"an event's handle", ev_w},
        {"the current-thread pseudo handle", H_CUR_THREAD},
    };
    for (int i = 0; i < 5; i++) {
        uint32_t v = none[i].owner | WAITERS_BIT; _Atomic uint32_t *w = word_new(v);
        call_t *c = call_start(callers[i], 0x1A, none[i].owner, (uint64_t)w, callers[i]->handle, 0);
        int s = call_settle(c, 1);
        CHECK(s == 1 && c->r[0] == R_BAD_HANDLE && atomic_load(w) == v && !wait_kind(callers[i]),
              "ArbitrateLock, %s: %s, result %#llx (InvalidHandle %#x), word %#x (unchanged %#x)", none[i].what, settled(s), (unsigned long long)c->r[0], R_BAD_HANDLE, atomic_load(w), v);
    }
    {   // A tag that differs from owner | waiters bit: success at once, the caller reads the word again
        _Atomic uint32_t *w = word_new(self | WAITERS_BIT);
        thr_t *t = new_thread(); call_t *c = call_start(t, 0x1A, 0, (uint64_t)w, t->handle, 0);
        int s = call_settle(c, 1);
        CHECK(s == 1 && c->r[0] == 0 && atomic_load(w) == (self | WAITERS_BIT), "ArbitrateLock, a stale tag: %s, result %#llx (0), word unchanged", settled(s), (unsigned long long)c->r[0]);
    }

    // ArbitrateLock, owner handles that name a thread: Horizon waits behind it, whatever its state
    { thr_t *owner = new_thread(); waits_for("ArbitrateLock, a live owner", new_thread(), owner->handle); }
    { thr_t *owner = new_thread(); pthread_mutex_lock(&G); owner->exited = 1; pthread_mutex_unlock(&G); waits_for("ArbitrateLock, an exited owner whose handle is open", new_thread(), owner->handle); }
    { thr_t *t = new_thread(); waits_for("ArbitrateLock, the caller's own handle", t, t->handle); }

    // TLR[0x110] (CurrentThreadHandle, Horizon/SDK 22+): must carry the thread handle, not the svcGetThreadId ID (0x51+), so SDK 22 mutex words work with ArbitrateLock
    {
        uint32_t main_tlr = tlr_current_handle();
        uint64_t r[31] = {0, self}; assert(svc_thread(0x25, r) && !r[0]);
        CHECK(main_tlr == self && main_tlr != (uint32_t)r[1], "TLR[0x110] main thread: %#x (handle %#x, tid %#llx)", main_tlr, self, (unsigned long long)r[1]);
        waits_for("ArbitrateLock, main thread TLR[0x110] owner", new_thread(), main_tlr);
    }
    {
        static uint8_t stack[4096] __attribute__((aligned(16)));
        uint64_t cr[31] = {0, (uint64_t)tlr_worker, 0, (uint64_t)(stack + sizeof stack), 44, 0};
        assert(svc_thread(0x08, cr) && !cr[0]);
        uint32_t wh = (uint32_t)cr[1];
        uint64_t st[31] = {wh}; assert(svc_thread(0x09, st) && !st[0]);
        uint32_t w_tlr = 0;
        for (int i = 0; i < 2000 && !(w_tlr = atomic_load_explicit(&g_worker_tlr, memory_order_acquire)); i++) usleep(1000);
        uint64_t idr[31] = {0, wh}; assert(svc_thread(0x25, idr) && !idr[0]);
        CHECK(w_tlr == wh && w_tlr != (uint32_t)idr[1], "TLR[0x110] created thread: %#x (handle %#x, tid %#llx)", w_tlr, wh, (unsigned long long)idr[1]);
        waits_for("ArbitrateLock, created thread TLR[0x110] owner", new_thread(), w_tlr);
        atomic_store_explicit(&g_worker_release, 1, memory_order_release);
        uint64_t wr[31] = {0, (uint64_t)&wh, 1, (uint64_t)-1}; assert(svc_thread(0x18, wr) && !wr[0]);
        uint64_t cl[31] = {wh}; assert(svc_thread(0x16, cl) && !cl[0]);
    }

    // SignalProcessWideKey: a condition waiter W holds its lock and waits on the key (svc 0x1C lets the lock go); then the lock word is set to name `owner` and the key is signalled
    for (int named = 0; named < 2; named++) {
        thr_t *w = new_thread(), *owner = named ? new_thread() : NULL;
        _Atomic uint32_t *lock = word_new(w->handle), *key = word_new(0);
        call_t *c = call_start(w, 0x1C, (uint64_t)lock, (uint64_t)key, w->handle, (uint64_t)-1);
        int s = call_settle(c, 2);
        assert(s == 0 && atomic_load(lock) == 0 && atomic_load(key) == 1);
        uint32_t word = named ? owner->handle : 0x1000 + MAX_H - 1;
        atomic_store(lock, word);
        uint64_t r[31] = {(uint64_t)key, 1}; svc_thread(0x1D, r);
        if (!named) {
            s = call_settle(c, 1);
            CHECK(s == 1 && c->r[0] == R_BAD_STATE && atomic_load(lock) == (word | WAITERS_BIT) && atomic_load(key) == 0,
                  "SignalProcessWideKey, lock word naming no thread: the waiter %s, result %#llx (InvalidState %#x), word %#x (%#x with the waiters bit), key %u (0)",
                  settled(s), (unsigned long long)c->r[0], R_BAD_STATE, atomic_load(lock), word, atomic_load(key));
        } else {
            s = call_settle(c, 1);
            CHECK(s == 0 && atomic_load(lock) == (word | WAITERS_BIT), "SignalProcessWideKey, lock word naming a thread: the waiter waits on the lock (%s), word %#x", settled(s), atomic_load(lock));
            uint64_t u[31] = {(uint64_t)lock}; svc_thread(0x1B, u);
            s = call_settle(c, 0);
            CHECK(s == 1 && c->r[0] == 0 && atomic_load(lock) == w->handle, "SignalProcessWideKey, lock word naming a thread: ArbitrateUnlock hands it the lock (%s, result %#llx, word %#x)",
                  settled(s), (unsigned long long)c->r[0], atomic_load(lock));
        }
    }

    // A contended lock is polled before the wait (lock_spin): only behind an owner the caller has waited for before, with no thread change since, and never by a caller
    // whose wake would be a same-core handoff or QoS inversion. The poll is 10 s here, so that a release 20 ms into it is inside it on any machine
    {
        uint64_t spin = g_lock_spin_ns;
        // DM_LOCK_SPIN parsing: 0 disables, numeric sets µs, anything else keeps the default, off
        setenv("DM_LOCK_SPIN", "0", 1); lock_spin_init();
        uint64_t p0 = g_lock_spin_ns;
        setenv("DM_LOCK_SPIN", "35", 1); lock_spin_init();
        uint64_t p35 = g_lock_spin_ns;
        setenv("DM_LOCK_SPIN", "bogus", 1); lock_spin_init();
        uint64_t pbad = g_lock_spin_ns;
        setenv("DM_LOCK_SPIN", "-5", 1); lock_spin_init();
        uint64_t pneg = g_lock_spin_ns;
        unsetenv("DM_LOCK_SPIN"); lock_spin_init();
        CHECK(p0 == 0 && p35 == 35000 && pbad == 0 && pneg == 0 && g_lock_spin_ns == 0,
              "lock poll: DM_LOCK_SPIN parsing (0=%llu, 35=%llu, bad=%llu, neg=%llu, default=%llu)",
              (unsigned long long)p0, (unsigned long long)p35, (unsigned long long)pbad, (unsigned long long)pneg, (unsigned long long)g_lock_spin_ns);

        g_lock_spin_ns = 10000000000ull;
        thr_t *a = new_thread(), *o = new_thread();
        int first = lock_round(a, o->handle, 1), second = lock_round(a, o->handle, 0), third = lock_round(a, o->handle, 0);
        CHECK(first == 0, "lock poll: the first wait behind an owner sleeps and is handed the lock (%d)", first);
        CHECK(second == 1 && third == 1, "lock poll: the next ones poll, get success when the owner lets go, and the word is left free (%d, %d)", second, third);
        // a thread's priority changes: what the caller noted no longer stands, and the next wait decides again
        { uint64_t r[31] = {o->handle, 43}; assert(svc_thread(0x0D, r) && !r[0]); }
        int after = lock_round(a, o->handle, 1), again = lock_round(a, o->handle, 0);
        CHECK(after == 0 && again == 1, "lock poll: after SetThreadPriority the caller waits once (%d), then polls again (%d)", after, again);
        // two owners that share the same low bits (2-way set-associative cache must not thrash on a mod-8/mod-16 collision)
        thr_t *o_same = NULL;
        for (int i = 0; i < 32; i++) { thr_t *cand = new_thread(); if ((cand->handle & 15) == (o->handle & 15)) { o_same = cand; break; } }
        assert(o_same);
        int col_a1 = lock_round(a, o->handle, 1), col_b1 = lock_round(a, o_same->handle, 1);
        int col_a2 = lock_round(a, o->handle, 0), col_b2 = lock_round(a, o_same->handle, 0);
        CHECK(col_a1 == 0 && col_b1 == 0 && col_a2 == 1 && col_b2 == 1,
              "lock poll: two owners with the same low handle bits (%#x, %#x) both stay cached (%d, %d, %d, %d)", o->handle, o_same->handle, col_a1, col_b1, col_a2, col_b2);
        // a caller of higher priority pinned to the owner's core: its wake is a same-core handoff, so it always waits
        thr_t *hi = new_thread(), *lo = new_thread();
        pthread_mutex_lock(&G); hi->prio = 30; hi->core = 1; hi->mask = 2; lo->prio = 44; lo->core = 1; lo->mask = 2; thr_epoch_bump(); pthread_mutex_unlock(&G);   // core 1: the releases below come from this thread, on core 0
        int h1 = lock_round(hi, lo->handle, 1), h2 = lock_round(hi, lo->handle, 1), l1 = lock_round(lo, hi->handle, 1), l2 = lock_round(lo, hi->handle, 0);
        CHECK(h1 == 0 && h2 == 0, "lock poll: a higher-priority caller pinned to the owner's core waits every time (%d, %d)", h1, h2);
        CHECK(l1 == 0 && l2 == 1, "lock poll: the lower-priority one of that pair polls behind the other (%d, %d)", l1, l2);
        // under DM_QOS_MAP, a waiter of higher QoS class than the owner sleeps so block() lends its QoS class immediately
        thr_t *qhi = new_thread(), *qlo = new_thread();
        pthread_mutex_lock(&G); qhi->prio = 44; qlo->prio = 60; g_qos_map = 1; thr_epoch_bump(); pthread_mutex_unlock(&G);
        int q1 = lock_round(qhi, qlo->handle, 1), q2 = lock_round(qhi, qlo->handle, 1);
        int ql1 = lock_round(qlo, qhi->handle, 1), ql2 = lock_round(qlo, qhi->handle, 0);
        pthread_mutex_lock(&G); g_qos_map = 0; thr_epoch_bump(); pthread_mutex_unlock(&G);
        CHECK(q1 == 0 && q2 == 0 && ql1 == 0 && ql2 == 1, "lock poll: DM_QOS_MAP higher-QoS waiter waits (%d, %d), lower-QoS polls (%d, %d)", q1, q2, ql1, ql2);
        // core_preempt: no polls
        thr_t *p = new_thread(), *q = new_thread();
        g_core_preempt = 1; int c1 = lock_round(p, q->handle, 1), c2 = lock_round(p, q->handle, 1); g_core_preempt = 0;
        CHECK(c1 == 0 && c2 == 0, "lock poll: none with core_preempt (%d, %d)", c1, c2);
        // an owner handle closed since the caller noted it: InvalidHandle at once, not after a poll
        { uint64_t r[31] = {o->handle}; assert(svc_thread(0x16, r) && !r[0]); }
        { uint32_t v = o->handle | WAITERS_BIT; _Atomic uint32_t *w = word_new(v);
          call_t *c = call_start(a, 0x1A, o->handle, (uint64_t)w, a->handle, 0); int s = call_settle(c, 1);
          CHECK(s == 1 && c->r[0] == R_BAD_HANDLE && atomic_load(w) == v, "lock poll: a closed owner handle answers InvalidHandle at once (%s, result %#llx)", settled(s), (unsigned long long)c->r[0]); }
        // polls that run out (the owner keeps the lock longer than the poll): after two in a row the next eight waits sleep at once
        thr_t *b = new_thread(), *k = new_thread();
        int n0 = lock_round(b, k->handle, 1);
        g_lock_spin_ns = 2000000;
        int r1 = lock_round(b, k->handle, 1), r2 = lock_round(b, k->handle, 1); uint64_t lost = atomic_load_explicit(&b->nlspin_lost, memory_order_relaxed);
        g_lock_spin_ns = 10000000000ull;
        int skipped = 1; for (int i = 0; i < 8; i++) if (lock_round(b, k->handle, 1) != 0) skipped = 0;
        int back = lock_round(b, k->handle, 0);
        uint64_t lost_after = atomic_load_explicit(&b->nlspin_lost, memory_order_relaxed);
        CHECK(n0 == 0 && r1 == 0 && r2 == 0 && lost == 2, "lock poll: two polls of 2 ms run out and the caller sleeps (%d, %d, %d; %llu ran out)", n0, r1, r2, (unsigned long long)lost);
        CHECK(skipped && lost_after == 2 && back == 1, "lock poll: the next eight waits sleep without a poll, the ninth polls again (%d, %llu, %d)", skipped, (unsigned long long)lost_after, back);
        g_lock_spin_ns = spin;
    }

    if (g_fails) printf("FAILED: %d/%d\n", g_fails, g_checks); else printf("all passed: %d/%d\n", g_checks, g_checks);
    fflush(stdout); _exit(g_fails ? 1 : 0);
}
