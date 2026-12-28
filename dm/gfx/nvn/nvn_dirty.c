// Write-protect dirty-page tracking for guest memory: pool pages of packaged textures (CPU writes, GPU reads) are set read-only after upload, and as soon as the game writes it faults -> mark dirty, unprotect;
// before use, check the write generation of the covered pages and re-upload if newer than at upload time. NVN semantics: a texture descriptor points to pool memory, and the GPU reads the current content every time
// (measured: the game writes streamed assets into texture storage that is still being sampled, without re-registering).
// Signal handler constraint: the page-fault path uses only atomic operations and mprotect, no allocation, no locks.
#include "nvn_dirty.h"
#include "../../host/dm.h"
#include <stdatomic.h>
#include <errno.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#ifdef __ANDROID__
#define DIRTY_BLOCK_KB 64
#else
#define DIRTY_BLOCK_KB 0
#endif

// Order of page state and mprotect: the side changing protection first sets the state to BUSY and sets the final state only after mprotect has landed; other threads wait when they see BUSY.
//   set read-only: NONE -> BUSY -> mprotect(read-only) -> PROT; unprotect: PROT -> BUSY -> mprotect(writable) -> NONE.
// Invariant: a page whose state is NONE is always writable, one whose state is PROT is always read-only. Setting read-only used to be "record PROT, then mprotect"; in between, another thread's unprotect-before-write
// (the movie decoder thread writing a frame into texture storage, a disk read into a guest buffer) could set the state back to NONE, then the mprotect landed => the page read-only with state NONE: a game thread writing it got only
// "re-execute" from the fault handler and spun forever; a host system call reading into it saw NONE in prep_write, skipped, and failed with EFAULT (reproduced by t_dirty_race).
// BUSY lasts at most one mprotect (plus a few atomic writes when setting read-only). The wait is capped at BUSY_WAIT_MS and reports red beyond it: in the fault handler it then returns "not our page" so the crash handler reports truthfully
enum { PG_NONE = 0, PG_PROT = 1, PG_BUSY = 2, PG_WB = 3, PG_GW = 4, PG_SHARED_NONE = 5, PG_SHARED_PROT = 6 };   // PG_GW: no access, a GPU-write trap (DM_NVN_WB=2/3, "GPU-write trap" below); back to NONE after the wait   // PG_WB: read-only for the write barrier (see "Write barrier" below); released as PG_PROT is, after the wait
// (upstream 514bf0de) PG_SHARED_*: claimed by protect_shared for a page two ranges share; waited out like BUSY. WB / GW are settled states, not busy
static int page_busy(uint8_t state) { return state == PG_BUSY || state >= PG_SHARED_NONE; }
enum { BUSY_WAIT_MS = 2000 };
// Tracked ranges = the memory pools (registered by MemoryPoolInitialize). After a pool is destroyed its live=0 slot is reused; the signal handler scans without locks.
// The table grows in blocks of 1,024 slots, up to 262,144; a block is never moved or freed, so the signal handler reads it without locks. A pool past the end goes untracked: its textures count
// as dirty and are re-uploaded at every use. The table was a fixed 256 slots (Zelda has about 300 pools at the title), then a fixed 4,096, and Breath of the Wild reaches 4,006 pools in its first
// shrine. The scans only cover slots in use, so the capacity itself costs nothing
enum { BLK_SHIFT = 10, BLK = 1 << BLK_SHIFT, NBLK = 256, MAX_RANGE = BLK * NBLK };
// Ranges are rounded to host pages (16 KB) but guest memory pools are only 4 KB aligned: adjacent pools share their first / last pages, so one address can fall in several registered ranges.
// So: "is this texture tracked" looks for a range that holds its whole span; a fault / host pre-write unprotects and stamps every range covering that page; pool destruction identifies its range by the pool's exact start mem.
// (Previously the first range containing the address was always taken: two SMBW ASTC 6x5 textures whose pool's first page is shared with a small preceding pool were judged untracked and re-uploaded on every use, about 6 MB per frame)
// born: the clock when the range was registered. A page's generation starts at 0 then, so a stamp taken before that (content checked in a pool this memory held before, or while
// it was in no pool) could not see a write made in between: the old pool's pages were made writable when it was destroyed, and the game wrote the next pool's data into them
// without a fault. A stamp older than born therefore counts as written (nvn_dirty_since_span, nvn_dirty_bounds_since). Atomic: a reader through a kept handle may read it while
// the slot is registered again; it then sees either value, and the next check, after the release store of live, sees the new one
typedef struct { uintptr_t base, end, mem; _Atomic uint8_t *state; _Atomic uint64_t *gen; _Atomic(_Atomic uint8_t *) sparse; uint8_t *ever; size_t cap; _Atomic int live, red, shared; _Atomic uint64_t born, latest; } range_t;   // latest: upper bound of the range's page generations (upstream fbc3e414e: a clean range skips the page scan)   // red: a write protection in it failed (logged once)
static _Atomic(range_t *) g_blk[NBLK];
static inline range_t *rg(int i) { return &atomic_load_explicit(&g_blk[i >> BLK_SHIFT], memory_order_acquire)[i & (BLK - 1)]; }
static _Atomic int g_nr;
static uintptr_t g_pg, g_shift;
// Protection changes in blocks of this many bytes, aligned to it, less one (DM_DIRTY_BLOCK_KB; 0 = by the page). Android's GPU memory is mapped by the kernel driver, and such maps never merge
// again once mprotect has split them: page-by-page tracking left a mapping per page ever protected, and Mario Kart World reached the system's limit of 65,530 mappings a process
// (39,726 of them single pages of /kgsl-3d0), after which any allocation in the process fails. In blocks, splits only land on block boundaries. The cost is on the safe side: a write
// stamps the whole block, so a texture beside the written one may upload again, so it starts only under pressure: when DM_DIRTY_BLOCK_AT separate regions have been protected for the first time. Regions, not pages:
// a large texture is many pages and one split, and Donkey Kong Bananza passes 16,384 pages at its title with 4,000 textures. Games that never get there stay page by page, with no extra uploads
static _Atomic uintptr_t g_bmask;
static uintptr_t g_bwant; static uint64_t g_ever, g_block_at;   // the block mask to use; regions first protected (under g_slot_mu), and the count where blocks start
static _Atomic uint64_t g_now = 1;
static _Atomic uint64_t g_faults, g_preps;
static _Atomic uint64_t g_adds_total;
static _Atomic int g_live, g_live_peak;   // number of registered pools and peak (for the memory readout line)
void nvn_dirty_stat(int *live, int *peak, int *cap) { *live = atomic_load(&g_live); *peak = atomic_load(&g_live_peak); *cap = MAX_RANGE; }
static _Atomic int g_overflow_logged;
static pthread_mutex_t g_slot_mu = PTHREAD_MUTEX_INITIALIZER;   // Pool creation, retirement and protection serialize descriptor lifetime; the page-fault path does not touch this mutex
static _Atomic uint64_t g_shared_protect;   // odd while protections of shared pages are changing
static _Atomic uint64_t g_mp_calls, g_mp_pages, g_mp_ticks;   // This module's mprotect: call count, pages covered, time spent (mach timebase, safe in the page-fault path too)
// Failed mprotect calls: counted, with the last one's errno, address, length and protection (nvn_dirty_mp_fail, nvn_dirty_debug). A page's state follows what mprotect did, not
// what was asked: a protection that failed leaves the page NONE (writable) and GEN_UNPROT, an unprotection that failed leaves it PROT. Until 2026-11-09 a failure was only counted
// and the pages were marked PROT anyway: a page left writable never faulted, every later CPU write into it was missed and its textures kept their first upload
// (docs/reference/memory.md "A failed write protection hid CPU writes")
static _Atomic uint64_t g_mp_fail; static _Atomic int g_mp_errno, g_mp_fail_prot; static _Atomic uintptr_t g_mp_fail_a; static _Atomic size_t g_mp_fail_n;
// 0 = done, else the errno. errno is put back as it was: this runs in the page-fault handler too, and the interrupted code may be reading it
static int mp(uintptr_t a, size_t len, int prot) {
    int saved = errno, err = 0;
    uint64_t t = plat_abs_time();
    if (mprotect((void *)a, len, prot)) {
        err = errno ? errno : -1;
        atomic_store(&g_mp_errno, err); atomic_store(&g_mp_fail_a, a); atomic_store(&g_mp_fail_n, len); atomic_store(&g_mp_fail_prot, prot); atomic_fetch_add(&g_mp_fail, 1);
    }
    atomic_fetch_add(&g_mp_ticks, plat_abs_time() - t); atomic_fetch_add(&g_mp_calls, 1); atomic_fetch_add(&g_mp_pages, len >> g_shift);
    errno = saved;
    return err;
}
// The generation of a page whose write protection failed: writable and never faulting, so no write to it can be seen. It is above every stamp, so each texture over it counts as
// written at every check (uploaded again, as an untracked texture is) until a later protection of the page succeeds and stamps it
#define GEN_UNPROT UINT64_MAX

static plat_timebase_t g_tb;   // obtained when the first pool is registered (the fault path only multiplies and divides)
static _Atomic int g_busy_red;
// Wait for this page to leave BUSY. Returns 1 = it has left; 0 = waited past the limit (reported red once). Usable in a signal handler: only atomic reads, mach_absolute_time and sched_yield
static int busy_wait(range_t *r, uintptr_t p) {
    uint64_t t0 = 0;
    for (unsigned n = 1; page_busy(atomic_load(&r->state[p])); n++) {
        if (n & 0x3ff) continue;
        uint64_t now = plat_abs_time(); if (!t0) t0 = now;
        if ((now - t0) * g_tb.numer / g_tb.denom > (uint64_t)BUSY_WAIT_MS * 1000000ull) {
            if (!atomic_exchange(&g_busy_red, 1)) LOG("[RED] dirty-page tracking: page %p stuck 'busy' for over %d ms (the thread changing its protection has not finished), no longer waiting", (void *)(r->base + (p << g_shift)), BUSY_WAIT_MS);
            return 0; }
        sched_yield();
    }
    return 1;
}
static int live_at(int i) { return atomic_load_explicit(&rg(i)->live, memory_order_acquire); }
// The first registered range that holds all of [a, a+len) (used for a texture's tracking / protection / dirty check). The first, not any: host-page rounding can make
// several ranges hold one span, and only the one that was protected has its writes stamped. A scan of Mario Kart World's 5,000 pools per look is a large share of its
// submit thread's time, so each thread keeps its last SPAN_CACHE selections, each with the bounds that made every earlier live range fail that lookup: a hit must keep
// failing them too, so it is the scan's own answer. Registration and retirement bracket their changes with an odd epoch, which drops every thread's cached selections.
// Only descriptors are cached, never page generations or clean/dirty answers (nxnative a2c731e3)
static _Atomic uint64_t g_range_epoch;
typedef struct { range_t *r; uintptr_t base, end, start_ub, end_lb; uint64_t epoch; } span_cache_t;   // start_ub / end_lb: exclusive bounds from the earlier ranges
enum { SPAN_CACHE = 8, SPAN_CACHE_MASK = SPAN_CACHE - 1 };   // a power of two, so the insertion counter wraps
static range_t *find_span(uintptr_t a, size_t len) {
    static _Thread_local span_cache_t sc[SPAN_CACHE]; static _Thread_local unsigned next;
    uintptr_t e = a + len;
    uint64_t ep = atomic_load_explicit(&g_range_epoch, memory_order_acquire);
    if (!(ep & 1))
        for (unsigned k = 0; k < SPAN_CACHE; k++) {   // newest first: lookups come in runs over one pool
            const span_cache_t *c = &sc[(next - 1 - k) & SPAN_CACHE_MASK];
            if (!c->r || c->epoch != ep || a < c->base || e > c->end) continue;
            if (a >= c->start_ub || e <= c->end_lb) continue;   // an earlier range would hold this span
            if (atomic_load_explicit(&g_range_epoch, memory_order_acquire) == ep) return c->r;
        }
    uintptr_t start_ub = UINTPTR_MAX, end_lb = 0;
    int n = atomic_load(&g_nr);
    for (int i = 0; i < n; i++) {
        range_t *r = rg(i);
        if (!live_at(i)) continue;
        uintptr_t b = r->base, l = r->end;
        if (a < b) { if (b < start_ub) start_ub = b; continue; }   // later hits must keep starting before this range
        if (e > l) { if (l > end_lb) end_lb = l; continue; }       // and keep ending past this one
        if (!(ep & 1) && atomic_load_explicit(&g_range_epoch, memory_order_acquire) == ep)
            sc[next++ & SPAN_CACHE_MASK] = (span_cache_t){ r, b, l, start_ub, end_lb, ep };
        return r;
    }
    return NULL;
}
// Pages p..q widened to their blocks, within the range
static void block_bounds(const range_t *r, uintptr_t *p, uintptr_t *q) {
    uintptr_t a = (r->base + (*p << g_shift)) & ~g_bmask, b = (r->base + (*q << g_shift)) | g_bmask;
    if (a < r->base) a = r->base;
    if (b >= r->end) b = r->end - 1;
    *p = (a - r->base) >> g_shift; *q = (b - r->base) >> g_shift;
}
// latest bounds every page generation in this registration. Publish it first, taking the maximum because faults on different
// pages can finish out of order. A protection failure keeps the range on exact page checks until registration ends.
static void publish_page(range_t *r, uintptr_t p, uint64_t gen) {
    uint64_t prev = atomic_load(&r->latest);
    while (prev < gen && !atomic_compare_exchange_weak(&r->latest, &prev, gen)) {}
    atomic_store(&r->gen[p], gen);
}
static void stamp_page(range_t *r, uintptr_t p) {
    publish_page(r, p, atomic_fetch_add(&g_now, 1) + 1);
    // Publish completion after the generation: a checker may have cached "clean" using the incremented clock before the generation store. Both fault and host-write paths
    // must invalidate that cached clock, as the page stays writable until the next upload protects it again.
    atomic_fetch_add(&g_now, 1);
}
static _Atomic uint64_t g_sparse_writes;   // writes to pages protected for a placement sparse tile (nvn_dirty_sparse_writes)
static void sparse_note(range_t *r, uintptr_t p) { _Atomic uint8_t *sp = atomic_load(&r->sparse); if (sp && atomic_exchange(&sp[p], 0)) atomic_fetch_add(&g_sparse_writes, 1); }
// The caller has already changed the state from PROT to BUSY. 0 = done; else the errno: the page is still read-only, so it stays PROT (NONE is always writable) and the caller
// reports it as not released (a fault on it then reaches the crash handler, which says what it is, instead of re-executing the write forever)
static int unprotect_page(range_t *r, uintptr_t p) {
    if (mp(r->base + (p << g_shift), g_pg, PROT_READ | PROT_WRITE)) { atomic_store(&r->state[p], PG_PROT); return 1; }
    stamp_page(r, p); sparse_note(r, p);
    atomic_store(&r->state[p], PG_NONE);
    return 0;
}
// Unprotect one page of a range: if protected, unprotect and stamp it; if another thread is changing its protection, wait for it to finish and look again -- if the other side was setting read-only, the page is PROT after the wait and still has to be unprotected
// (an unprotect-before-write never reaches the fault handler, so it must be done here). Returns 1 = this page is managed by this module; 0 = it is not, the wait on BUSY timed out, or it could not be made writable
static int take_prot(range_t *r, uintptr_t p, uint8_t *st) {   // PROT or WB -> BUSY; *st: the state seen
    *st = PG_PROT;
    return atomic_compare_exchange_strong(&r->state[p], st, PG_BUSY) || (*st == PG_WB && atomic_compare_exchange_strong(&r->state[p], st, PG_BUSY));
}
static int release_page(range_t *r, uintptr_t p, _Atomic uint64_t *count) {
    for (;;) {
        uint8_t st;
        if (take_prot(r, p, &st)) { if (unprotect_page(r, p)) return 0; if (count) atomic_fetch_add(count, 1); return 1; }
        if (!page_busy(st)) return atomic_load(&r->gen[p]) != 0;   // already NONE: just unprotected by another thread (the fault happened before the unprotect) -> re-execute; pages never protected are not ours
        if (!busy_wait(r, p)) return 0;
    }
}
static void release_pages(range_t *r, uintptr_t p, uintptr_t q, _Atomic uint64_t *count);
// A write fault releases the run of protected pages around the faulting page (up to g_frun pages each way, DM_DIRTY_FAULT_RUN_KB, default 1024), in one mprotect, not
// the page alone. Placed GPU memory is mapped by the kernel driver (/dev/kgsl-3d0), and its maps never merge again once split: a page made writable in the middle of a
// read-only stretch left two more maps. Kirby and the Forgotten Land overwrites hundreds of MiB of protected texture storage when it loads an area (60,864 write faults
// in about 10 s, 2026-11-13); page by page that passed vm.max_map_count (65,530) between two looks of the maps budget (vka_mem.c maps_tick, every 5 s), and from then on
// every mmap, mprotect and thread creation in the process failed with ENOMEM: an unprotect failed and the write crashed the game, placed maps failed, MapMemory stopped
// the host, Java could not start a thread. A whole run is one protection call's stretch (one texture's pages, nvn_dirty_protect), so releasing it splits nothing; the
// cap bounds what a write next to many textures stamps. The textures over the run upload again at their next use, as the pages the game is overwriting would anyway
static uintptr_t g_frun = 256;
static void fault_run(range_t *r, uintptr_t *p, uintptr_t *q) {
    size_t np = (r->end - r->base) >> g_shift; uintptr_t s = *p, e = *q;
    while (s > 0 && *p - s < g_frun && atomic_load(&r->state[s - 1]) == PG_PROT) s--;
    while (e + 1 < np && e - *q < g_frun && atomic_load(&r->state[e + 1]) == PG_PROT) e++;
    *p = s; *q = e;
}
static void wb_fault(uintptr_t a, int prot, const range_t *pr, uintptr_t rlo, uintptr_t rhi);
static int wb_recent(void);
static int gw_fault(uintptr_t a, int is_write, void *uc);
static int on_fault(void *addr, int is_write, void *uc) {
    if (gw_fault((uintptr_t)addr, is_write, uc)) return 1;   // DM_NVN_WB=2/3: a read or write into memory a GPU submission still writes
    if (!is_write) return 0;
    uintptr_t a = (uintptr_t)addr;
    int claimed = 0;
    for (unsigned attempt = 0; attempt < 64; attempt++) {
        uint64_t epoch = atomic_load(&g_shared_protect);
        int ours = 0, n = atomic_load(&g_nr);
        for (int i = 0; i < n; i++) {
            range_t *r = rg(i);
            if (!live_at(i) || a < r->base || a >= r->end) continue;
            uintptr_t f = (a - r->base) >> g_shift, p = f, q = f;
            uint8_t s0 = atomic_load(&r->state[f]);
            int prot = s0 == PG_PROT || s0 == PG_WB, wide = prot && !atomic_load(&r->shared);   // (upstream) a widened run must never silently open another range's pages
            if (wide) { if (g_bmask) block_bounds(r, &p, &q); fault_run(r, &p, &q); }   // the pages its release frees (below)
            if (s0 == PG_WB || (s0 == PG_PROT && wb_recent())) wb_fault(a, s0 == PG_PROT ? 1 : 0, r, r->base + (p << g_shift), r->base + ((q + 1) << g_shift));   // the GPU may still read it: wait for that work first (a dirty-tracked page too, while the barrier is armed)
            if (wide) {   // (a page this range never protected releases nothing around it)
                release_pages(r, p, q, &g_faults);   // (the faulting page among them, in one mprotect with its run)
            }
            ours |= release_page(r, f, &g_faults);
        }
        claimed |= ours;
        if (!ours || (!(epoch & 1) && epoch == atomic_load(&g_shared_protect))) break;
    }
    return claimed;
}
// Unprotect pages p..q of a range with one mprotect per run of protected pages (a host write over a whole texture, e.g. WriteTexels, used to make one system call per 16 KB page:
// Link's Awakening, about 275 a frame). Pages another thread is changing are handled one by one after the run so far is finished, so no BUSY page is held while waiting.
// The state is read before the exchange: most pages a host write covers are already writable, and an exchange on each takes its cache line exclusively
static void release_pages(range_t *r, uintptr_t p, uintptr_t q, _Atomic uint64_t *count) {
    uintptr_t run = 0; int open = 0;
    for (uintptr_t i = p; i <= q + 1; i++) {
        uint8_t st = i <= q ? atomic_load(&r->state[i]) : PG_NONE;
        int took = (st == PG_PROT || st == PG_WB) && take_prot(r, i, &st);
        if (took) { if (!open) { run = i; open = 1; } continue; }
        if (open) {
            if (mp(r->base + (run << g_shift), (i - run) << g_shift, PROT_READ | PROT_WRITE)) {
                // Linux changes protection mapping by mapping, so part of the run may have become writable: page by page, each page's state as it ends up
                for (uintptr_t k = run; k < i; k++) {
                    if (mp(r->base + (k << g_shift), g_pg, PROT_READ | PROT_WRITE)) { atomic_store(&r->state[k], PG_PROT); continue; }   // still read-only: the write faults and is reported
                    stamp_page(r, k); sparse_note(r, k); atomic_store(&r->state[k], PG_NONE); if (count) atomic_fetch_add(count, 1);
                }
            } else {
                for (uintptr_t k = run; k < i; k++) { stamp_page(r, k); sparse_note(r, k); atomic_store(&r->state[k], PG_NONE); }
                if (count) atomic_fetch_add(count, i - run);
            }
            open = 0;
        }
        if (i <= q && page_busy(st)) release_page(r, i, count);   // another thread is changing it: wait, then unprotect it if it ended up protected
    }
}
// A host write releases every live range over its span (widened to blocks). The Vulkan replay's completion writes (query reports, event signals) come by the thousand a
// frame, and a scan of every range for each made the completion thread Ocarina of Time's busiest (about 3,400 pools, nearly 2,000 occlusion reports a frame). So each thread keeps
// its last PREP_CACHE scans that met at most one range, with the window [win_lo, win_hi) between the nearest live ranges that missed the span: a span inside the window
// meets that range or none, so it is the scan's own answer. The epoch rule is find_span's. A span over two ranges or more (a shared page) is always scanned
typedef struct { range_t *r; uintptr_t base, end, win_lo, win_hi; uint64_t epoch; } prep_cache_t;   // r: the one range met (NULL = none), with its bounds
enum { PREP_CACHE = 8, PREP_CACHE_MASK = PREP_CACHE - 1 };   // a power of two, so the insertion counter wraps
static void prep_pages(range_t *r, uintptr_t p, uintptr_t q) {
    for (uintptr_t k = p; k <= q; k++) { uint8_t sk = atomic_load(&r->state[k]); if (sk == PG_WB || (sk == PG_PROT && wb_recent())) wb_fault(r->base + (k << g_shift), sk == PG_PROT ? 2 : 0, r, r->base + (p << g_shift), r->base + ((q + 1) << g_shift)); }   // a host write waits as a game write does
    release_pages(r, p, q, &g_preps);
}
static void prep_write(void *addr, size_t len) {
    static _Thread_local prep_cache_t pc[PREP_CACHE]; static _Thread_local unsigned next;
    if (!len) return;
    uintptr_t mask = atomic_load(&g_bmask), a = (uintptr_t)addr & ~mask;
    uintptr_t e = (((uintptr_t)addr + len - 1) | mask) + 1;
    uint64_t ep = atomic_load_explicit(&g_range_epoch, memory_order_acquire);
    int cache = e > a && !(ep & 1);   // not while the registry changes (retirement releases its range then)
    for (unsigned k = 0; cache && k < PREP_CACHE; k++) {   // newest first
        const prep_cache_t *c = &pc[(next - 1 - k) & PREP_CACHE_MASK];
        if (c->epoch != ep || a < c->win_lo || e > c->win_hi) continue;   // an unused entry's window [0, 0) holds no span
        if (!c->r || e <= c->base || a >= c->end) { if (atomic_load_explicit(&g_range_epoch, memory_order_acquire) == ep) return; break; }
        uint64_t sh = atomic_load(&g_shared_protect);
        if (atomic_load_explicit(&g_range_epoch, memory_order_acquire) != ep) break;
        uintptr_t lo = a > c->base ? a : c->base, hi = e < c->end ? e : c->end;
        prep_pages(c->r, (lo - c->base) >> g_shift, (hi - 1 - c->base) >> g_shift);
        if (atomic_load_explicit(&g_range_epoch, memory_order_acquire) == ep && !(sh & 1) && sh == atomic_load(&g_shared_protect)) return;
        break;   // the registry or a shared protection changed meanwhile: scan
    }
    for (unsigned attempt = 0; attempt < 64; attempt++) {
        uint64_t epoch = atomic_load(&g_shared_protect);
        int n = atomic_load(&g_nr), hits = 0;
        range_t *hit = NULL; uintptr_t hb = 0, hl = 0, win_lo = 0, win_hi = UINTPTR_MAX;
        for (int i = 0; i < n; i++) {
            range_t *r = rg(i);
            if (!live_at(i)) continue;
            uintptr_t b = r->base, l = r->end;
            if (l <= a) { if (l > win_lo) win_lo = l; continue; }   // a later span must keep starting past this range
            if (b >= e) { if (b < win_hi) win_hi = b; continue; }   // and keep ending before this one
            uintptr_t lo = a > b ? a : b, hi = e < l ? e : l;
            prep_pages(r, (lo - b) >> g_shift, (hi - 1 - b) >> g_shift);
            hit = r; hb = b; hl = l; hits++;
        }
        if (!hits || (!(epoch & 1) && epoch == atomic_load(&g_shared_protect))) {
            if (cache && hits <= 1 && atomic_load_explicit(&g_range_epoch, memory_order_acquire) == ep)
                pc[next++ & PREP_CACHE_MASK] = (prep_cache_t){ hit, hb, hl, win_lo, win_hi, ep };
            break;
        }
    }
}

// ---------- Write barrier (DM_NVN_WB, nvn_queue.inc nvn_sync_wait) ----------
// DM_NVN_SYNC_EARLY answers the game's wait for the frame before early, so the game writes the next frame's uniform and vertex data while the GPU may still read the last
// frame's from the same memory (DKB's dithered fade flickered in heavy scenes: 6,000-10,000 uniform ranges changed before their fence every 2 s, bcdec/DKB-2026-11-19.md).
// Copying them at recording froze GPU-written data (DK black), so instead the 64 KB blocks the replay reads in place (nvn_dirty_wb_read, with the submission) are made
// read-only (PG_WB) at each early answer (nvn_dirty_wb_arm) while that submission is still on the GPU; a write into one waits in the fault handler until its fence is
// done, then releases the page as a tracked write. Only blocks seen written during such a wait (hot) are protected each time; every probe-th answer protects all read blocks
// to find new ones. The completion thread never waits (nvn_dirty_wb_nowait): it publishes the fences waited for
enum { WB_SHIFT = 16, WB_CAP = 16384 };
typedef struct { _Atomic uintptr_t blk, addr, lo[4], hi[4]; _Atomic uint64_t sub, gsub, esub, egsub, gkey, cseen[4]; _Atomic uint16_t hot_pg, rd_pg; _Atomic uint8_t hot, nr, gw, gwo, kd[4], chot, rr; _Atomic uint32_t pw, pwh; _Atomic uintptr_t pwa, pwb, pwe; } wb_ent;   // hot_pg/rd_pg: 4 KB pages hit in-range by wb_fault / ever read in-place; esub/egsub: submit-thread seq (DM_NVN_EARLY_READS), separate from replay sub/gsub so late replay never overwrites a newer submit   // pw/pwh: waits of game/host writes into a dirty-tracked page of the block (pwa the last address, pwb-pwe its tracked range)   // gsub/gkey/gw: the last GPU write into the block (DM_NVN_WB=2/3)   // lo/hi: the last 4 ranges read in place in the block (where a fault lands: in one or beside)
static wb_ent g_wb[WB_CAP];
static _Atomic int g_wb_on, g_wb_full, g_wb_early_on;
enum { WB_IGN_MAX = 8 };
static struct { _Atomic uintptr_t lo, hi; } g_wb_ign[WB_IGN_MAX];
static _Atomic int g_wb_nign;
void nvn_dirty_wb_ignore_range(uintptr_t lo, uintptr_t hi) {
    if (hi <= lo) return;
    int n = atomic_load_explicit(&g_wb_nign, memory_order_acquire);
    for (int i = 0; i < n; i++) if (atomic_load_explicit(&g_wb_ign[i].lo, memory_order_relaxed) == lo) return;
    int idx = atomic_fetch_add_explicit(&g_wb_nign, 1, memory_order_acq_rel);
    if (idx >= WB_IGN_MAX) { atomic_store_explicit(&g_wb_nign, WB_IGN_MAX, memory_order_release); return; }
    atomic_store_explicit(&g_wb_ign[idx].lo, lo, memory_order_relaxed);
    atomic_store_explicit(&g_wb_ign[idx].hi, hi, memory_order_release);
}
static inline int wb_is_ignored(uintptr_t a) {
    int n = atomic_load_explicit(&g_wb_nign, memory_order_acquire);
    for (int i = 0; i < n; i++) {
        uintptr_t hi = atomic_load_explicit(&g_wb_ign[i].hi, memory_order_acquire);
        if (hi && a >= atomic_load_explicit(&g_wb_ign[i].lo, memory_order_relaxed) && a < hi) return 1;
    }
    return 0;
}
static uint64_t (*_Atomic g_wb_done)(void), (*_Atomic g_wb_fence_of)(uint64_t), (*_Atomic g_wb_early_fence_of)(uint64_t);
static _Atomic uint64_t g_wb_faults, g_wb_waits, g_wb_wait_ns, g_wb_runs, g_wb_arms, g_wb_in, g_wb_out, g_wb_spared;   // spared: faults not waited for with DM_NVN_WB_SPANS
static _Atomic uint64_t g_wb_tot_ns, g_wb_tot_pend_ns;   // never reset (vka_profile.c)
uint64_t nvn_dirty_wait_totals(uint64_t *pend_ns) { *pend_ns = atomic_load_explicit(&g_wb_tot_pend_ns, memory_order_relaxed); return atomic_load_explicit(&g_wb_tot_ns, memory_order_relaxed); }
static _Atomic uint64_t g_wb_cap, g_wb_capped;   // DM_NVN_WB_PRESENT_CAP: the fence a wait stops at (0 = none), set by nvn_dirty_wb_arm_cap; waits it shortened
static _Atomic uint64_t g_wb_sub0_faults, g_wb_pend_waits, g_wb_pend_wait_ns, g_wb_pend_timeouts;   // S0/S1: faults hitting NVN_FENCE_PENDING (recording/unsubmitted), pending waits, timeouts (250 ms cap)
static _Atomic uintptr_t g_wb_smp[8][3]; static _Atomic unsigned g_wb_nsmp;   // the first faults of a log period: address, the range it fell in (or 0), its end
_Thread_local int nvn_dirty_wb_nowait;
// DM_NVN_WB_SPANS=1 (live, default 0; read at each early answer): the barrier keeps to the bytes read in place, after Longshot 682a6640 (git.magicbean.dev/MagicBeanDev/Longshot,
// reads wait only for their own bytes, not their page's). While a block has fewer than 4 ranges read in place (lo/hi then hold all of them), only its pages touching one are
// made PG_WB, and a write fault waits only if the pages it releases (the whole run and block, [p, q]) hold bytes of one: released, they no longer hold later writes either.
// DKB 2026-11-23: of ~65,000 faults ~43,000 fell beside the ranges read in their block (bcdec/DKB-FLACKERN-2026-11-23.md). 0: the whole block, as before
static _Atomic int g_wb_spans;
// DM_NVN_WB_CENSUS=1 (live, read at each early answer; diagnostic): with DM_NVN_WB_AUTO past its learning (WB=4 + COPY) the barrier also covers every block read in
// place, but a write into one is only counted, never waited for: by what the read in place was (uniform, storage, vertex, index, indirect, copy source, buffer texture)
// and, once per range and answer, the range's bytes. That is what a ring of copies of the blocks WB=4 leaves open would copy a frame (DKB flickers there under WB_AUTO,
// 2026-11-25). Every 128 answers one line per kind
static _Atomic int g_wb_census, g_wb_census_log, g_wb_ring_beside, g_wb_ring_gwo_wait; static _Atomic uint64_t g_wb_ring_new, g_wb_ring_marked, g_wb_ring_gwo_faults, g_wb_ring_gwo_waits, g_wb_ring_gwo_wait_ns; static _Atomic uint64_t g_wb_answer, g_cs_faults[WBK_N], g_cs_bytes[WBK_N], g_cs_beside;
static int wb_census_note(wb_ent *e, uintptr_t a) {   // signal-safe: 1 = counted (the fault does not wait)
    if (!atomic_load_explicit(&g_wb_census, memory_order_relaxed)) return 0;
    int n = atomic_load(&e->nr); uint64_t ans = atomic_load_explicit(&g_wb_answer, memory_order_relaxed);
    for (int k = 0; k < n && k < 4; k++) { uintptr_t l = atomic_load(&e->lo[k]), h = atomic_load(&e->hi[k]); if (a < l || a >= h) continue;
        int kd = atomic_load_explicit(&e->kd[k], memory_order_relaxed); if (kd >= WBK_N) kd = WBK_UNKNOWN;
        { uint8_t z = 0; if (!atomic_load_explicit(&e->chot, memory_order_relaxed) && atomic_compare_exchange_strong(&e->chot, &z, 1)) { atomic_fetch_add(&g_wb_ring_new, 1); atomic_fetch_add(&g_wb_ring_marked, 1); } }   // DM_NVN_WB_RING: a block written while read in place (nvn_dirty_wb_ring_hot)
        atomic_fetch_add(&g_cs_faults[kd], 1);
        uint64_t seen = atomic_load(&e->cseen[k]);
        if (seen != ans && atomic_compare_exchange_strong(&e->cseen[k], &seen, ans)) atomic_fetch_add(&g_cs_bytes[kd], h - l);   // (once per range and answer)
        return 1; }
    atomic_fetch_add(&g_cs_beside, 1);
    // A block with 4 ranges noted may hold more (lo/hi keep the last 4): the write may be in one the table forgot, so the ring marks the block all the same
    // (DKB 2026-11-25: two bushes kept flickering with the ring on; the blocks the census saw written beside the known ranges were never marked)
    if (n >= 4 && atomic_load_explicit(&g_wb_ring_beside, memory_order_relaxed)) { uint8_t z = 0;   // DM_NVN_WB_RING_BESIDE=1 (live, default 0)
                  if (!atomic_load_explicit(&e->chot, memory_order_relaxed) && atomic_compare_exchange_strong(&e->chot, &z, 1)) { atomic_fetch_add(&g_wb_ring_new, 1); atomic_fetch_add(&g_wb_ring_marked, 1); } }
    return 1;
}
static uint16_t wb_blk_pgmask(uintptr_t b, uintptr_t a, size_t len) {
    uintptr_t bs = b << WB_SHIFT, be = bs + ((uintptr_t)1 << WB_SHIFT);
    uintptr_t lo = a > bs ? a : bs, hi = (a + len) < be ? (a + len) : be;
    if (lo >= hi) return 0;
    unsigned p0 = (unsigned)((lo - bs) >> 12), p1 = (unsigned)((hi - 1 - bs) >> 12);
    return (uint16_t)(((1u << (p1 - p0 + 1)) - 1u) << p0);
}
static int wb_span_hit(const wb_ent *e, uintptr_t lo, uintptr_t hi) {   // signal-safe: [lo, hi) may hold bytes read in place in e's block (n >= 4 falls back to 4 KB rd_pg bitmask)
    if (lo >= hi) return 0;
    int n = atomic_load(&e->nr);
    if (n >= 4) {
        uintptr_t blk = atomic_load_explicit(&e->blk, memory_order_relaxed);
        uint16_t rp = atomic_load_explicit(&e->rd_pg, memory_order_acquire);
        return (rp & wb_blk_pgmask(blk, lo, (size_t)(hi - lo))) != 0;
    }
    for (int k = 0; k < n; k++) if (atomic_load(&e->lo[k]) < hi && atomic_load(&e->hi[k]) > lo) return 1;
    return 0;
}
static wb_ent *wb_find(uintptr_t blk, int add) {   // (the fault path calls it with add 0: atomic loads only)
    for (unsigned n = 0, s = (unsigned)((blk * 0x9e3779b97f4a7c15ull) >> 50); n < WB_CAP; n++, s = (s + 1) & (WB_CAP - 1)) {
        uintptr_t v = atomic_load_explicit(&g_wb[s].blk, memory_order_acquire);
        if (v == blk) return &g_wb[s];
        if (!v) { if (!add) return NULL; if (atomic_compare_exchange_strong(&g_wb[s].blk, &v, blk) || v == blk) return &g_wb[s]; }
    }
    if (add) atomic_store(&g_wb_full, 1);
    return NULL;
}
int nvn_dirty_wb_active(void) { return atomic_load_explicit(&g_wb_on, memory_order_relaxed); }
static _Atomic int g_wb_auto_copy;   // DM_NVN_WB_AUTO past its learning (nvn_queue.inc): the replay copies hot blocks as with DM_NVN_WB_COPY=1
int nvn_dirty_wb_auto(int on) {
    if (on < 0) return atomic_load_explicit(&g_wb_auto_copy, memory_order_relaxed);
    atomic_store(&g_wb_auto_copy, on);
    int nh = 0; for (int s = 0; s < WB_CAP; s++) nh += atomic_load_explicit(&g_wb[s].hot, memory_order_relaxed);
    return nh;
}
int nvn_dirty_wb_ring_hot(const void *addr, size_t len) {   // DM_NVN_WB_RING: a 64 KB block of the range was written while read in place (marked under the census barrier)
    if (!nvn_dirty_wb_active() || !len) return 0;
    uintptr_t a = (uintptr_t)addr, b0 = a >> WB_SHIFT, b1 = (a + len - 1) >> WB_SHIFT;
    if (b1 - b0 > 63) b1 = b0 + 63;
    int hot = 0;
    for (uintptr_t b = b0; b <= b1; b++) { wb_ent *e = wb_find(b, 0); if (!e) continue;
        if (atomic_load_explicit(&e->gwo, memory_order_relaxed)) return 0;   // the GPU writes the block: a copy would freeze it (as nvn_dirty_wb_hot)
        hot |= atomic_load_explicit(&e->chot, memory_order_relaxed); }
    return hot;
}
int nvn_dirty_wb_hot(const void *addr, size_t len) {   // DM_NVN_WB_COPY: a 64 KB block of the range had a write held by the barrier (hot; learnt while DM_NVN_WB=1 ran)
    if (!nvn_dirty_wb_active() || !len) return 0;
    uintptr_t a = (uintptr_t)addr, b0 = a >> WB_SHIFT, b1 = (a + len - 1) >> WB_SHIFT;
    if (b1 - b0 > 63) b1 = b0 + 63;
    int hot = 0;
    for (uintptr_t b = b0; b <= b1; b++) { wb_ent *e = wb_find(b, 0); if (!e) continue;
        if (atomic_load_explicit(&e->gwo, memory_order_relaxed)) return 0;   // the GPU writes the block (lights, results): a copy froze them (DKB lasers, 2026-11-23)
        hot |= atomic_load_explicit(&e->hot, memory_order_relaxed); }
    return hot;
}
void nvn_dirty_wb_read(const void *addr, size_t len, uint64_t sub) { nvn_dirty_wb_read_k(addr, len, sub, WBK_UNKNOWN); }
void nvn_dirty_wb_read_k(const void *addr, size_t len, uint64_t sub, int kind) {
    if (!nvn_dirty_wb_active() || !len || wb_is_ignored((uintptr_t)addr)) return;
    uintptr_t a = (uintptr_t)addr, b0 = a >> WB_SHIFT, b1 = (a + len - 1) >> WB_SHIFT;
    if (b1 - b0 > 63) b1 = b0 + 63;   // (a vertex stream bound to its segment's end)
    for (uintptr_t b = b0; b <= b1; b++) {
        wb_ent *e = wb_find(b, 1); if (!e) return;
        if (!atomic_load_explicit(&e->addr, memory_order_relaxed)) atomic_store(&e->addr, b == b0 ? a : b << WB_SHIFT);   // an address inside a range (find_span)
        atomic_store_explicit(&e->sub, sub, memory_order_relaxed);
        atomic_fetch_or_explicit(&e->rd_pg, wb_blk_pgmask(b, a, len), memory_order_release);   // before lo/hi so a concurrent fault never misses a fresh read
        uintptr_t lo = a, hi = a + len; int k, n = atomic_load_explicit(&e->nr, memory_order_relaxed);
        for (k = 0; k < 4 && k < n; k++) if (atomic_load_explicit(&e->lo[k], memory_order_relaxed) == lo && atomic_load_explicit(&e->hi[k], memory_order_relaxed) == hi) break;
        if (k == 4 || k == n) { k = n < 4 ? n : atomic_fetch_add_explicit(&e->rr, 1, memory_order_relaxed) & 3;   // full: the slots in turn (sub & 3 put every range of a submission into one slot)
                                 atomic_store(&e->lo[k], lo); atomic_store(&e->hi[k], hi); if (n < 4) atomic_store(&e->nr, (uint8_t)(n + 1)); }
        atomic_store_explicit(&e->kd[k], (uint8_t)kind, memory_order_relaxed);
    }
}
// ---------- S0 / S1 submit-thread registration & signal-safe PENDING resolution ----------
static uint64_t wb_resolve(uint64_t (*fo)(uint64_t), uint64_t (*efo)(uint64_t), uint64_t rsub, uint64_t esub, uint64_t rgsub, uint64_t egsub) {
    uint64_t m = 0, f;
    if (fo && rsub) { f = fo(rsub); if (f > m) m = f; }
    if (efo && esub) { f = efo(esub); if (f > m) m = f; }
    if (fo && rgsub) { f = fo(rgsub); if (f > m) m = f; }
    if (efo && egsub) { f = efo(egsub); if (f > m) m = f; }
    return m;
}
void nvn_dirty_wb_set_early_fn(uint64_t (*done)(void), uint64_t (*early_fence_of)(uint64_t seq)) {
    if (done) atomic_store(&g_wb_done, done);
    atomic_store(&g_wb_early_fence_of, early_fence_of);
    if (done && early_fence_of) atomic_store_explicit(&g_wb_on, 1, memory_order_release);
}
void nvn_dirty_wb_early_set(int on) { atomic_store_explicit(&g_wb_early_on, on != 0, memory_order_release); }
int nvn_dirty_wb_block_seen_replay(uintptr_t addr) { wb_ent *e = wb_find(addr >> WB_SHIFT, 0); return e && atomic_load_explicit(&e->sub, memory_order_relaxed) != 0; }
uint64_t nvn_dirty_wb_sub0_faults_take(void) { return atomic_exchange(&g_wb_sub0_faults, 0); }
// Invariant: any range without a set 4-KB hot_pg bit (or chot) is not shadowed (sp->patched < sp->refs) and remains under full S1 protection (nvn_dirty_wb_read_early); a finer mask can at most trigger one wait (which sets the bit), never flickering.
int nvn_dirty_wb_submit_copy_ok(const void *addr, size_t len, int is_ssbo) {
    if (!len || wb_is_ignored((uintptr_t)addr)) return 0;
    uintptr_t a = (uintptr_t)addr, b0 = a >> WB_SHIFT, b1 = (a + len - 1) >> WB_SHIFT;
    if (b1 - b0 > 63) return 0;
    int hot = 0;
    for (uintptr_t b = b0; b <= b1; b++) {
        wb_ent *e = wb_find(b, 0);
        if (!e) { if (is_ssbo) return 0; continue; }
        if (atomic_load_explicit(&e->gw, memory_order_acquire) || atomic_load_explicit(&e->gwo, memory_order_acquire)) return 0;
        if (is_ssbo && !atomic_load_explicit(&e->sub, memory_order_acquire)) return 0;   // wait until replay shader reflection confirms !gw/!gwo
        uint16_t pm = wb_blk_pgmask(b, a, len);
        uint16_t hp = atomic_load_explicit(&e->hot_pg, memory_order_acquire);
        hot |= ((hp & pm) != 0) | atomic_load_explicit(&e->chot, memory_order_relaxed);
    }
    return hot != 0;
}
static void wb_max_store(_Atomic uint64_t *slot, uint64_t v) {
    uint64_t cur = atomic_load_explicit(slot, memory_order_relaxed);
    while (v > cur && !atomic_compare_exchange_weak_explicit(slot, &cur, v, memory_order_release, memory_order_relaxed)) {}
}
void nvn_dirty_wb_read_early(const void *addr, size_t len, uint64_t seq, int kind) {
    if (!len || !seq || wb_is_ignored((uintptr_t)addr)) return;
    uintptr_t a = (uintptr_t)addr, b0 = a >> WB_SHIFT, b1 = (a + len - 1) >> WB_SHIFT;
    if (b1 - b0 > 63) b1 = b0 + 63;
    for (uintptr_t b = b0; b <= b1; b++) {
        wb_ent *e = wb_find(b, 1); if (!e) return;
        if (!atomic_load_explicit(&e->addr, memory_order_relaxed)) atomic_store(&e->addr, b == b0 ? a : b << WB_SHIFT);
        wb_max_store(&e->esub, seq);
        atomic_fetch_or_explicit(&e->rd_pg, wb_blk_pgmask(b, a, len), memory_order_release);   // before lo/hi so a concurrent fault never misses a fresh read
        uintptr_t lo = a, hi = a + len; int k, n = atomic_load_explicit(&e->nr, memory_order_relaxed);
        for (k = 0; k < 4 && k < n; k++) if (atomic_load_explicit(&e->lo[k], memory_order_relaxed) == lo && atomic_load_explicit(&e->hi[k], memory_order_relaxed) == hi) break;
        if (k == 4 || k == n) { k = n < 4 ? n : atomic_fetch_add_explicit(&e->rr, 1, memory_order_relaxed) & 3;
                                 atomic_store(&e->lo[k], lo); atomic_store(&e->hi[k], hi); if (n < 4) atomic_store(&e->nr, (uint8_t)(n + 1)); }
        atomic_store_explicit(&e->kd[k], (uint8_t)kind, memory_order_relaxed);
    }
}
void nvn_dirty_wb_gpuwrite_early(const void *addr, size_t len, uint64_t seq, uint64_t key) {
    if (!len || !seq || wb_is_ignored((uintptr_t)addr)) return;
    uintptr_t a = (uintptr_t)addr, b0 = a >> WB_SHIFT, b1 = (a + len - 1) >> WB_SHIFT;
    if (b1 - b0 > 255) b1 = b0 + 255;
    for (uintptr_t b = b0; b <= b1; b++) {
        wb_ent *e = wb_find(b, 1); if (!e) return;
        if (!atomic_load_explicit(&e->addr, memory_order_relaxed)) atomic_store(&e->addr, b == b0 ? a : b << WB_SHIFT);
        wb_max_store(&e->egsub, seq); atomic_store(&e->gkey, key); atomic_store(&e->gw, 1);
        uint64_t tag = key >> 48; if (tag != 0xC0B5 && tag != 0xC0B6 && tag != 0xC0B7) atomic_store(&e->gwo, 1);
    }
}
static void wb_protect(const wb_ent *e);
static void gw_protect(const wb_ent *e);
static _Atomic int g_gw_on;
void nvn_dirty_wb_protect_range(const void *addr, size_t len, int gw_only) {
    if (!len || !g_pg || !atomic_load(&g_nr)) return;
    if (gw_only ? !atomic_load_explicit(&g_gw_on, memory_order_acquire) : !atomic_load_explicit(&g_wb_on, memory_order_acquire)) return;   // never protect while fault handler is disarmed
    uintptr_t a = (uintptr_t)addr, b0 = a >> WB_SHIFT, b1 = (a + len - 1) >> WB_SHIFT;
    if (b1 - b0 > 63) b1 = b0 + 63;
    pthread_mutex_lock(&g_slot_mu);
    for (uintptr_t b = b0; b <= b1; b++) {
        wb_ent *e = wb_find(b, 0); if (!e) continue;
        if (gw_only) gw_protect(e); else wb_protect(e);
    }
    pthread_mutex_unlock(&g_slot_mu);
}
static void wb_fault(uintptr_t a, int prot, const range_t *pr, uintptr_t rlo, uintptr_t rhi) {   // signal-safe: atomic loads, the clock, sched_yield. prot: 1 a game write, 2 a host write into a dirty-tracked page (PG_PROT). [rlo, rhi): the bytes the caller releases after it
    atomic_fetch_add(&g_wb_faults, 1);
    uint64_t (*done)(void) = atomic_load(&g_wb_done), (*fo)(uint64_t) = atomic_load(&g_wb_fence_of), (*efo)(uint64_t) = atomic_load(&g_wb_early_fence_of);
    wb_ent *e = wb_find(a >> WB_SHIFT, 0);
    int in_range = 0;
    if (e) {   // in a range read in place, or beside one in the same block
        uintptr_t lo = 0, hi = 0; int n = atomic_load(&e->nr);
        for (int k = 0; k < n && k < 4; k++) { uintptr_t l = atomic_load(&e->lo[k]), h = atomic_load(&e->hi[k]); if (a >= l && a < h) { lo = l; hi = h; break; } }
        in_range = (lo != 0);
        atomic_fetch_add(lo ? &g_wb_in : &g_wb_out, 1);
        unsigned j = atomic_fetch_add(&g_wb_nsmp, 1); if (j < 8) { atomic_store(&g_wb_smp[j][0], a); atomic_store(&g_wb_smp[j][1], lo); atomic_store(&g_wb_smp[j][2], hi); }
    }
    if (!e || !done || (!fo && !efo) || nvn_dirty_wb_nowait) return;
    if (atomic_load_explicit(&g_wb_spans, memory_order_relaxed) && !wb_span_hit(e, rlo, rhi)) { atomic_fetch_add(&g_wb_spared, 1); return; }   // (DM_NVN_WB_SPANS: none of its read bytes go free)
    int early_on = atomic_load_explicit(&g_wb_early_on, memory_order_acquire);
    uint64_t rsub = atomic_load_explicit(&e->sub, memory_order_acquire), esub = early_on ? atomic_load_explicit(&e->esub, memory_order_acquire) : 0;
    int gwo = atomic_load_explicit(&e->gwo, memory_order_relaxed), cs = atomic_load_explicit(&g_wb_census, memory_order_relaxed);
    uint64_t rgsub = (cs && gwo) ? atomic_load_explicit(&e->gsub, memory_order_acquire) : 0;
    uint64_t egsub = (cs && gwo && early_on) ? atomic_load_explicit(&e->egsub, memory_order_acquire) : 0;
    uint64_t f = wb_resolve(fo, efo, rsub, esub, 0, 0);
    uint64_t fg = (cs && gwo) ? wb_resolve(fo, efo, 0, 0, rgsub, egsub) : 0;
    uint64_t fw = fg > f ? fg : f, d = done();
    if (fw == NVN_FENCE_PENDING) {
        atomic_fetch_add(&g_wb_sub0_faults, 1);
        if (!early_on) return;   // S0 / default: count the recording-in-progress hole without changing behavior
    }
    if (!fw || (fw != NVN_FENCE_PENDING && d >= fw)) return;   // the GPU is through with it
    if (cs && gwo) {
        atomic_fetch_add(&g_wb_ring_gwo_faults, 1);
        if (!atomic_load_explicit(&g_wb_ring_gwo_wait, memory_order_relaxed)) { if (f && (f == NVN_FENCE_PENDING || d < f)) wb_census_note(e, a); return; }   // DM_NVN_WB_RING_GWO_WAIT=1 (live, default 0): wait instead of skipping uncopied GPU-written blocks
        f = fw;
    } else if (wb_census_note(e, a)) return;   // DM_NVN_WB_CENSUS: counted, not waited for, not made hot
    else { rgsub = 0; egsub = 0; }
    atomic_store(&e->hot, 1);
    if (in_range) atomic_fetch_or_explicit(&e->hot_pg, (uint16_t)(1u << ((a >> 12) & 15)), memory_order_release);
    if (prot) { atomic_fetch_add(prot == 2 ? &e->pwh : &e->pw, 1); atomic_store(&e->pwa, a); if (pr) { atomic_store(&e->pwb, pr->base); atomic_store(&e->pwe, pr->end); } }
    int was_pend = (f == NVN_FENCE_PENDING), timed_out = 0;
    uint64_t cap = atomic_load_explicit(&g_wb_cap, memory_order_acquire);
    if (cap && f != NVN_FENCE_PENDING && f > cap) { f = cap; atomic_fetch_add(&g_wb_capped, 1); }   // DM_NVN_WB_PRESENT_CAP: wait for the frame before, not this frame (a pending block first waits until recorded)
    uint64_t t0 = plat_abs_time();
    for (unsigned n = 1; ; n++) {
        if (f == NVN_FENCE_PENDING) {
            f = wb_resolve(fo, efo, rsub, esub, rgsub, egsub);
            if (!f) break;
            if (cap && f != NVN_FENCE_PENDING && f > cap) { f = cap; atomic_fetch_add(&g_wb_capped, 1); }
        }
        if (f != NVN_FENCE_PENDING && done() >= f) break;
        if (!(n & 63) && (plat_abs_time() - t0) * g_tb.numer / g_tb.denom > 250000000ull) { timed_out = 1; break; }
        sched_yield();
    }
    uint64_t wns = (plat_abs_time() - t0) * g_tb.numer / g_tb.denom;
    atomic_fetch_add(&g_wb_waits, 1); atomic_fetch_add(&g_wb_wait_ns, wns); atomic_fetch_add(&g_wb_tot_ns, wns);
    if (was_pend) { atomic_fetch_add(&g_wb_tot_pend_ns, wns); atomic_fetch_add(&g_wb_pend_waits, 1); atomic_fetch_add(&g_wb_pend_wait_ns, wns); if (timed_out) atomic_fetch_add(&g_wb_pend_timeouts, 1); }
    if (cs && gwo) { atomic_fetch_add(&g_wb_ring_gwo_waits, 1); atomic_fetch_add(&g_wb_ring_gwo_wait_ns, wns); }
}
static void wb_protect(const wb_ent *e) {   // under g_slot_mu: the block's NONE pages in the range holding its address -> WB
    uintptr_t a = atomic_load(&e->addr), b = atomic_load(&e->blk) << WB_SHIFT, be = b + ((uintptr_t)1 << WB_SHIFT);
    range_t *r = a ? find_span(a, 1) : NULL; if (!r) return;
    uintptr_t lo = b > r->base ? b : r->base, hi = be < r->end ? be : r->end; if (lo >= hi) return;
    uintptr_t p = (lo - r->base) >> g_shift, q = (hi - 1 - r->base) >> g_shift, run = 0; int open = 0, spans = atomic_load_explicit(&g_wb_spans, memory_order_relaxed);   // (DM_NVN_WB_SPANS: only pages holding read bytes)
    for (uintptr_t i = p; i <= q + 1; i++) {
        uint8_t st = PG_NONE; int took = i <= q && (!spans || wb_span_hit(e, r->base + (i << g_shift), r->base + ((i + 1) << g_shift))) && atomic_compare_exchange_strong(&r->state[i], &st, PG_BUSY);
        if (took) { if (!open) { run = i; open = 1; } continue; }
        if (!open) continue;
        uintptr_t ra = r->base + (run << g_shift); size_t rn = (i - run) << g_shift;
        int err = mp(ra, rn, PROT_READ);
        if (err) mp(ra, rn, PROT_READ | PROT_WRITE);   // (a partly applied protection undone: NONE is always writable)
        for (uintptr_t k = run; k < i; k++) atomic_store(&r->state[k], err ? PG_NONE : PG_WB);
        if (!err) atomic_fetch_add(&g_wb_runs, 1);
        open = 0;
    }
}
// The barrier also holds writes into pages the dirty tracking keeps read-only (PG_PROT: textures share pools with uniform and vertex data), which it never takes to PG_WB:
// before 2026-11-23 such a write released the page at once, without waiting for the GPU (4,000-7,400 pages per 128 answers in DKB). Only while answers arm it (the last within 0.5 s)
static _Atomic uint64_t g_wb_last_arm;
static int wb_recent(void) { uint64_t t = atomic_load_explicit(&g_wb_last_arm, memory_order_relaxed); return t && (plat_abs_time() - t) * g_tb.numer / g_tb.denom < 500000000ull; }
void nvn_dirty_wb_arm(uint64_t fence, int probe, uint64_t (*done)(void), uint64_t (*fence_of)(uint64_t)) { nvn_dirty_wb_arm_cap(fence, probe, done, fence_of, 0); }
void nvn_dirty_wb_arm_cap(uint64_t fence, int probe, uint64_t (*done)(void), uint64_t (*fence_of)(uint64_t), uint64_t cap) {
    atomic_store_explicit(&g_wb_cap, cap, memory_order_release);   // before any page is protected below; 0 = waits exactly as before
    atomic_store_explicit(&g_wb_last_arm, plat_abs_time(), memory_order_relaxed);
    atomic_store(&g_wb_done, done); atomic_store(&g_wb_fence_of, fence_of); atomic_store(&g_wb_on, 1);
    { const char *sp = getenv("DM_NVN_WB_SPANS"), *sc = getenv("DM_NVN_SUBMIT_COPY");
      int sc_on = sc && *sc && atoi(sc) > 0;
      int spans_on = (sp && *sp) ? (atoi(sp) != 0) : sc_on;
      atomic_store_explicit(&g_wb_spans, spans_on, memory_order_relaxed); }   // (live: ctl.txt sets the environment; defaults on under SUBMIT_COPY)
    { const char *ce = getenv("DM_NVN_WB_CENSUS"), *rg = getenv("DM_NVN_WB_RING"); int cs = ce && *ce == '1', ring = rg && *rg && *rg != '0';
      atomic_store_explicit(&g_wb_census, cs || ring, memory_order_relaxed); atomic_store_explicit(&g_wb_census_log, cs, memory_order_relaxed); atomic_fetch_add(&g_wb_answer, 1);
      const char *bs = getenv("DM_NVN_WB_RING_BESIDE"), *gw = getenv("DM_NVN_WB_RING_GWO_WAIT"); atomic_store_explicit(&g_wb_ring_beside, bs && *bs == '1', memory_order_relaxed); atomic_store_explicit(&g_wb_ring_gwo_wait, gw && *gw == '1', memory_order_relaxed); }   // (the ring marks the blocks the same way, without the log)
    if (!g_pg || !atomic_load(&g_nr)) return;
    uint64_t d = done(), arms = atomic_fetch_add(&g_wb_arms, 1) + 1;
    uint64_t (*efo)(uint64_t) = atomic_load(&g_wb_early_fence_of);
    int early_on = atomic_load_explicit(&g_wb_early_on, memory_order_acquire);
    pthread_mutex_lock(&g_slot_mu);
    for (int s = 0; s < WB_CAP; s++) {
        const wb_ent *e = &g_wb[s];
        if (!atomic_load_explicit(&e->blk, memory_order_relaxed) || (!probe && !atomic_load_explicit(&e->hot, memory_order_relaxed))) continue;
        uint64_t f = wb_resolve(fence_of, efo, atomic_load_explicit(&e->sub, memory_order_acquire), early_on ? atomic_load_explicit(&e->esub, memory_order_acquire) : 0, 0, 0);
        if (f && (f == NVN_FENCE_PENDING || f > d)) wb_protect(e);   // read by work still recording or on the GPU
    }
    pthread_mutex_unlock(&g_slot_mu);
    if (!(arms & 127)) {
        int nb = 0, nh = 0; for (int s = 0; s < WB_CAP; s++) if (atomic_load(&g_wb[s].blk)) { nb++; nh += atomic_load(&g_wb[s].hot); }
        uint64_t w = atomic_exchange(&g_wb_waits, 0), wn = atomic_exchange(&g_wb_wait_ns, 0);
        LOG("write barrier (DM_NVN_WB): last 128 early answers (fence %llu): %llu protected runs, %llu faults, %llu waits (%.2f ms each, %.2f ms an answer); %d blocks read in place, %d hot%s",
            (unsigned long long)fence, (unsigned long long)atomic_exchange(&g_wb_runs, 0), (unsigned long long)atomic_exchange(&g_wb_faults, 0), (unsigned long long)w,
            w ? wn / 1e6 / (double)w : 0.0, wn / 1e6 / 128.0, nb, nh, atomic_load(&g_wb_full) ? " (table full)" : "");
        { uint64_t pw = atomic_exchange(&g_wb_pend_waits, 0), pwn = atomic_exchange(&g_wb_pend_wait_ns, 0), pt = atomic_exchange(&g_wb_pend_timeouts, 0);
          uint64_t cw = atomic_exchange(&g_wb_capped, 0);
          if (early_on || pw || pt) LOG("write barrier early (DM_NVN_EARLY_READS): %llu pending waits (%.2f ms each, %.2f ms an answer), %llu timeouts (250 ms cap), %llu waits capped at the frame before (DM_NVN_WB_PRESENT_CAP, fence %llu)",
              (unsigned long long)pw, pw ? pwn / 1e6 / (double)pw : 0.0, pwn / 1e6 / 128.0, (unsigned long long)pt, (unsigned long long)cw, (unsigned long long)atomic_load(&g_wb_cap)); }
        LOG("write barrier (DM_NVN_WB): faults in a range read in place %llu, beside one in its 64 KB block %llu; not waited for (DM_NVN_WB_SPANS=%d) %llu", (unsigned long long)atomic_exchange(&g_wb_in, 0), (unsigned long long)atomic_exchange(&g_wb_out, 0),
            atomic_load(&g_wb_spans), (unsigned long long)atomic_exchange(&g_wb_spared, 0));
        { uint64_t gf = atomic_exchange(&g_wb_ring_gwo_faults, 0), gw = atomic_exchange(&g_wb_ring_gwo_waits, 0), gwn = atomic_exchange(&g_wb_ring_gwo_wait_ns, 0);
          const char *rg = getenv("DM_NVN_WB_RING"); if (rg && *rg && *rg != '0') LOG("write barrier ring (DM_NVN_WB_RING): %llu blocks newly marked in the last 128 early answers, %llu marked in all; gwo faults %llu, waits %llu (%.2f ms an answer, GWO_WAIT=%d)",
              (unsigned long long)atomic_exchange(&g_wb_ring_new, 0), (unsigned long long)atomic_load(&g_wb_ring_marked),
              (unsigned long long)gf, (unsigned long long)gw, gwn / 1e6 / 128.0, atomic_load_explicit(&g_wb_ring_gwo_wait, memory_order_relaxed)); }
        if (atomic_load(&g_wb_census_log)) {
            static const char *const kn[WBK_N] = {"unknown", "uniform", "storage", "vertex", "index", "indirect", "copy source", "buffer texture"};
            char cb[600]; int co = 0; double kb_all = 0;
            for (int k = 0; k < WBK_N; k++) { uint64_t fa = atomic_exchange(&g_cs_faults[k], 0), by = atomic_exchange(&g_cs_bytes[k], 0); kb_all += by / 1024.0 / 128.0;
                if (fa && co < (int)sizeof cb - 64) co += snprintf(cb + co, sizeof cb - co, " %s %.1f KB (%.1f faults);", kn[k], by / 1024.0 / 128.0, fa / 128.0); }
            LOG("write census (DM_NVN_WB_CENSUS): per early answer, written while still read in place: %.1f KB in all;%s beside the ranges %.1f faults", kb_all, co ? cb : " none;", atomic_exchange(&g_cs_beside, 0) / 128.0);
        }
        unsigned ns = atomic_exchange(&g_wb_nsmp, 0); if (ns > 8) ns = 8;
        for (unsigned j = 0; j < ns; j++) { uintptr_t fa = atomic_load(&g_wb_smp[j][0]), lo = atomic_load(&g_wb_smp[j][1]), hi = atomic_load(&g_wb_smp[j][2]);
            if (lo) LOG("write barrier: fault %#lx in the range %#lx-%#lx (+%#lx)", (unsigned long)fa, (unsigned long)lo, (unsigned long)hi, (unsigned long)(fa - lo));
            else LOG("write barrier: fault %#lx beside the ranges read in its block", (unsigned long)fa); }
        for (int m = 0; m < 16; m++) {   // the blocks whose dirty-tracked pages (PG_PROT) held writes most often in these 128 answers
            int b = -1; uint32_t bn = 0;
            for (int s2 = 0; s2 < WB_CAP; s2++) { uint32_t c = atomic_load(&g_wb[s2].pw) + atomic_load(&g_wb[s2].pwh); if (c > bn) { bn = c; b = s2; } }
            if (b < 0) break;
            wb_ent *e = &g_wb[b]; uintptr_t rb = atomic_load(&e->pwb), re = atomic_load(&e->pwe);
            LOG("write barrier PG_PROT: %u game + %u host writes held in block %#lx (last %#lx), read in place there %#lx-%#lx; tracked range %#lx-%#lx (%lu KB)",
                atomic_load(&e->pw), atomic_load(&e->pwh), (unsigned long)(atomic_load(&e->blk) << WB_SHIFT), (unsigned long)atomic_load(&e->pwa),
                (unsigned long)atomic_load(&e->lo[0]), (unsigned long)atomic_load(&e->hi[0]), (unsigned long)rb, (unsigned long)re, (unsigned long)((re - rb) >> 10));
            atomic_store(&e->pw, 0); atomic_store(&e->pwh, 0);
        }
        for (int s2 = 0; s2 < WB_CAP; s2++) { atomic_store(&g_wb[s2].pw, 0); atomic_store(&g_wb[s2].pwh, 0); }
    }
}
// ---------- GPU-write trap (DM_NVN_WB=2, or 3 with the write barrier) ----------
// The write barrier only sees the game writing memory the GPU still reads. DKB's black DK and plants with DM_NVN_SYNC_EARLY need the other half: the game reading (or
// writing) memory a submission of the frame before still writes, after the early answer. Stepping DM_NVN_EARLY_WAIT_SUB put it in the 7th fence after the answer
// (6 flickers, 7 clean, 2026-11-23). The replay notes each GPU write into guest memory (storage buffers bound read-write, buffer textures stored to, texture -> buffer
// copies, linear-texture copy-backs: nvn_dirty_wb_gpuwrite) with its submission; each early answer takes those blocks whose submission is still on the GPU to no access.
// A fault there is logged (read or write, the guest PC, the fence's place after the answer, the writing shader) and waits for that fence, then the block is accessible again.
// Diagnostic: while a page is PG_GW the dirty tracking skips it (a texture protected meanwhile misses that page)
static _Atomic int g_gw_on, g_gw_ro; static _Atomic uint64_t g_gw_base, g_gw_arms, g_gw_runs, g_gw_rf, g_gw_wf, g_gw_wns, g_gw_pos[16][2];
static _Atomic uintptr_t g_gw_smp[8][6]; static _Atomic unsigned g_gw_nsmp;
static _Atomic uint64_t g_gw_skip;   // pages of a written block left out: another state than NONE (the dirty tracking's, the write barrier's)
enum { GW_TOP = 64 };
static struct { _Atomic uint64_t id, key, pc, n; } g_gw_top[GW_TOP];   // id: hash of (writer, pc, place, read/write), 0 = free
static void gw_count(uint64_t key, uintptr_t pc, uint64_t pos, int is_write) {   // signal-safe
    uint64_t id = (key * 0x9e3779b97f4a7c15ull) ^ ((uint64_t)pc * 0xff51afd7ed558ccdull) ^ (pos << 1 | (uint64_t)(is_write != 0)) ^ 1;
    id = (id & ~(uint64_t)0x1f) | (pos < 15 ? pos : 15) << 1 | (uint64_t)(is_write != 0);   // (the low bits keep the place and read/write for the log)
    if (!id) id = 0x20;
    for (unsigned k = 0, h = (unsigned)(id >> 7) % GW_TOP; k < GW_TOP; k++, h = (h + 1) % GW_TOP) {
        uint64_t v = atomic_load(&g_gw_top[h].id);
        if (!v && atomic_compare_exchange_strong(&g_gw_top[h].id, &v, id)) { atomic_store(&g_gw_top[h].key, key); atomic_store(&g_gw_top[h].pc, (uint64_t)pc); v = id; }
        if (v == id) { atomic_fetch_add(&g_gw_top[h].n, 1); return; }
    }
}

void nvn_dirty_wb_gpuwrite(const void *addr, size_t len, uint64_t sub, uint64_t key) {
    if ((!atomic_load_explicit(&g_gw_on, memory_order_relaxed) && !nvn_dirty_wb_active()) || !len || wb_is_ignored((uintptr_t)addr)) return;   // (also under the barrier alone: DM_NVN_WB_COPY leaves GPU-written blocks out)
    uintptr_t a = (uintptr_t)addr, b0 = a >> WB_SHIFT, b1 = (a + len - 1) >> WB_SHIFT;
    if (b1 - b0 > 255) b1 = b0 + 255;
    for (uintptr_t b = b0; b <= b1; b++) {
        wb_ent *e = wb_find(b, 1); if (!e) return;
        if (!atomic_load_explicit(&e->addr, memory_order_relaxed)) atomic_store(&e->addr, b == b0 ? a : b << WB_SHIFT);
        atomic_store(&e->gsub, sub); atomic_store(&e->gkey, key); atomic_store(&e->gw, 1);
        uint64_t tag = key >> 48; if (tag != 0xC0B5 && tag != 0xC0B6 && tag != 0xC0B7) atomic_store(&e->gwo, 1);   // opaque: shader stores, texture copies, copy-backs (not buffer copies, fills, inline updates, whose bytes a copy reads right)
    }
}
static int gw_fault(uintptr_t a, int is_write, void *uc) {   // signal-safe: atomic loads, the clock, sched_yield, mprotect
    if (!atomic_load_explicit(&g_gw_on, memory_order_relaxed)) return 0;
    int n = atomic_load(&g_nr), hit = 0, pass = 0;
    for (int i = 0; i < n && !hit; i++) { range_t *r = rg(i); if (live_at(i) && a >= r->base && a < r->end) {
        uint8_t st = atomic_load(&r->state[(a - r->base) >> g_shift]); hit = st == PG_GW; pass |= st == PG_BUSY || st == PG_NONE; } }
    if (!hit) {   // the trap was there when the access faulted and another thread is restoring or has restored it (or is setting it): run the access again
        static _Thread_local uintptr_t last; static _Thread_local unsigned tries;
        if (!pass) return 0;
        wb_ent *e0 = wb_find(a >> WB_SHIFT, 0); if (!e0 || !atomic_load(&e0->gw)) return 0;
        if (last == a) { if (++tries > 200000) { tries = 0; return 0; } } else { last = a; tries = 0; }
        sched_yield(); return 1;
    }
    uint64_t (*done)(void) = atomic_load(&g_wb_done), (*fo)(uint64_t) = atomic_load(&g_wb_fence_of), (*efo)(uint64_t) = atomic_load(&g_wb_early_fence_of);
    wb_ent *e = wb_find(a >> WB_SHIFT, 0);
    int early_on = atomic_load_explicit(&g_wb_early_on, memory_order_acquire);
    uint64_t rgsub = e ? atomic_load_explicit(&e->gsub, memory_order_acquire) : 0;
    uint64_t egsub = (e && early_on) ? atomic_load_explicit(&e->egsub, memory_order_acquire) : 0;
    uint64_t f = wb_resolve(fo, efo, 0, 0, rgsub, egsub), base = atomic_load(&g_gw_base);
    uint64_t pos = (f && f != NVN_FENCE_PENDING && f > base) ? f - base : 0;
    uintptr_t pc = 0;
#if defined(__ANDROID__) && defined(__aarch64__)
    if (uc) pc = (uintptr_t)((ucontext_t *)uc)->uc_mcontext.pc;
#else
    (void)uc;
#endif
    atomic_fetch_add(is_write ? &g_gw_wf : &g_gw_rf, 1); atomic_fetch_add(&g_gw_pos[pos < 15 ? pos : 15][is_write ? 1 : 0], 1);
    gw_count(e ? atomic_load(&e->gkey) : 0, pc, pos, is_write);
    int was_pend = (f == NVN_FENCE_PENDING), timed_out = 0;
    if (was_pend) atomic_fetch_add(&g_wb_sub0_faults, 1);
    uint64_t t0 = plat_abs_time();
    if (f && done && !nvn_dirty_wb_nowait && (early_on || !was_pend)) {
        for (unsigned k = 1; ; k++) {
            if (f == NVN_FENCE_PENDING) { f = wb_resolve(fo, efo, 0, 0, rgsub, egsub); if (!f) break; }
            if (f != NVN_FENCE_PENDING && done() >= f) break;
            if (!(k & 63) && (plat_abs_time() - t0) * g_tb.numer / g_tb.denom > 250000000ull) { timed_out = 1; break; }
            sched_yield();
        }
    }
    uint64_t wns = (plat_abs_time() - t0) * g_tb.numer / g_tb.denom; atomic_fetch_add(&g_gw_wns, wns);
    atomic_fetch_add(&g_wb_tot_ns, wns);
    if (was_pend && early_on) { atomic_fetch_add(&g_wb_tot_pend_ns, wns); atomic_fetch_add(&g_wb_pend_waits, 1); atomic_fetch_add(&g_wb_pend_wait_ns, wns); if (timed_out) atomic_fetch_add(&g_wb_pend_timeouts, 1); }
    unsigned j = atomic_fetch_add(&g_gw_nsmp, 1);
    if (j < 8) { atomic_store(&g_gw_smp[j][0], a); atomic_store(&g_gw_smp[j][1], (uintptr_t)is_write); atomic_store(&g_gw_smp[j][2], pc); atomic_store(&g_gw_smp[j][3], (uintptr_t)pos);
                 atomic_store(&g_gw_smp[j][4], e ? (uintptr_t)atomic_load(&e->gkey) : 0); atomic_store(&g_gw_smp[j][5], (uintptr_t)(wns / 1000)); }
    for (int i = 0; i < n; i++) {   // the whole 64 KB block back to NONE, in every range over it
        range_t *r = rg(i); if (!live_at(i) || a < r->base || a >= r->end) continue;
        uintptr_t b = a >> WB_SHIFT << WB_SHIFT, lo = b > r->base ? b : r->base, hi = b + ((uintptr_t)1 << WB_SHIFT); if (hi > r->end) hi = r->end;
        for (uintptr_t p = (lo - r->base) >> g_shift, q = (hi - 1 - r->base) >> g_shift; p <= q; p++) {
            uint8_t st = PG_GW;
            if (atomic_compare_exchange_strong(&r->state[p], &st, PG_BUSY)) { mp(r->base + (p << g_shift), g_pg, PROT_READ | PROT_WRITE); atomic_store(&r->state[p], PG_NONE); }
            else for (unsigned k = 0; st == PG_BUSY && k < 100000; k++) { sched_yield(); st = atomic_load(&r->state[p]); }   // another fault restores it
        }
    }
    return 1;
}
static void gw_protect(const wb_ent *e) {   // under g_slot_mu: the block's NONE pages in the range holding its address -> no access (PG_GW)
    uintptr_t a = atomic_load(&e->addr), b = atomic_load(&e->blk) << WB_SHIFT, be = b + ((uintptr_t)1 << WB_SHIFT);
    range_t *r = a ? find_span(a, 1) : NULL; if (!r) return;
    uintptr_t lo = b > r->base ? b : r->base, hi = be < r->end ? be : r->end; if (lo >= hi) return;
    uintptr_t p = (lo - r->base) >> g_shift, q = (hi - 1 - r->base) >> g_shift, run = 0; int open = 0;
    for (uintptr_t i = p; i <= q + 1; i++) {
        uint8_t st = PG_NONE; int took = i <= q && atomic_compare_exchange_strong(&r->state[i], &st, PG_BUSY);
        if (took) { if (!open) { run = i; open = 1; } continue; }
        if (i <= q) atomic_fetch_add(&g_gw_skip, 1);
        if (!open) continue;
        uintptr_t ra = r->base + (run << g_shift); size_t rn = (i - run) << g_shift;
        int err = mp(ra, rn, atomic_load(&g_gw_ro) ? PROT_READ : PROT_NONE);   // (DM_NVN_WB=4: writes only, reads stay free)
        if (err) mp(ra, rn, PROT_READ | PROT_WRITE);
        for (uintptr_t k = run; k < i; k++) atomic_store(&r->state[k], err ? PG_NONE : PG_GW);
        if (!err) atomic_fetch_add(&g_gw_runs, 1);
        open = 0;
    }
}
void nvn_dirty_gw_arm(uint64_t base, uint64_t (*done)(void), uint64_t (*fence_of)(uint64_t), int write_only) {
    atomic_store(&g_gw_ro, write_only);
    atomic_store(&g_wb_done, done); atomic_store(&g_wb_fence_of, fence_of); atomic_store(&g_gw_base, base); atomic_store(&g_gw_on, 1); atomic_store(&g_wb_on, 1);
    if (!g_pg || !atomic_load(&g_nr)) return;
    uint64_t d = done(), arms = atomic_fetch_add(&g_gw_arms, 1) + 1;
    uint64_t (*efo)(uint64_t) = atomic_load(&g_wb_early_fence_of);
    int early_on = atomic_load_explicit(&g_wb_early_on, memory_order_acquire);
    pthread_mutex_lock(&g_slot_mu);
    for (int s = 0; s < WB_CAP; s++) {
        const wb_ent *e = &g_wb[s];
        if (!atomic_load_explicit(&e->blk, memory_order_relaxed) || !atomic_load_explicit(&e->gw, memory_order_relaxed)) continue;
        uint64_t f = wb_resolve(fence_of, efo, 0, 0, atomic_load_explicit(&e->gsub, memory_order_acquire), early_on ? atomic_load_explicit(&e->egsub, memory_order_acquire) : 0);
        if (f && (f == NVN_FENCE_PENDING || f > d)) gw_protect(e);   // written by work still recording or on the GPU
    }
    pthread_mutex_unlock(&g_slot_mu);
    if (arms & 127) return;
    char pb[400]; int o = 0;
    for (int p = 0; p < 16 && o < 360; p++) {
        uint64_t rd = atomic_exchange(&g_gw_pos[p][0], 0), wr = atomic_exchange(&g_gw_pos[p][1], 0);
        if (rd | wr) o += snprintf(pb + o, sizeof pb - o, " +%d%s:%llur/%lluw", p, p == 15 ? "+" : "", (unsigned long long)rd, (unsigned long long)wr);
    }
    uint64_t rf = atomic_exchange(&g_gw_rf, 0), wf = atomic_exchange(&g_gw_wf, 0), wn = atomic_exchange(&g_gw_wns, 0);
    LOG("GPU-write trap (DM_NVN_WB=2): last 128 early answers (fence %llu): %llu runs protected, %llu read faults, %llu write faults, %.2f ms waited an answer; by the fence's place after the answer:%s",
        (unsigned long long)base, (unsigned long long)atomic_exchange(&g_gw_runs, 0), (unsigned long long)rf, (unsigned long long)wf, wn / 1e6 / 128.0, o ? pb : " none");
    LOG("GPU-write trap: %llu pages of written blocks left out (protected by the dirty tracking or the write barrier)", (unsigned long long)atomic_exchange(&g_gw_skip, 0));
    for (int m = 0; m < 16; m++) {   // the most frequent (writer, guest pc, place, read/write) of these 128 answers
        int b = -1; uint64_t bn = 0;
        for (int h = 0; h < GW_TOP; h++) { uint64_t c = atomic_load(&g_gw_top[h].n); if (c > bn) { bn = c; b = h; } }
        if (b < 0) break;
        uint64_t id = atomic_load(&g_gw_top[b].id);
        LOG("GPU-write trap top: %llu x %s at pc %#llx, fence +%llu, written by %#llx", (unsigned long long)bn, id & 1 ? "write" : "read", (unsigned long long)atomic_load(&g_gw_top[b].pc),
            (unsigned long long)(id >> 1 & 15), (unsigned long long)atomic_load(&g_gw_top[b].key));
        atomic_store(&g_gw_top[b].n, 0);
    }
    for (int h = 0; h < GW_TOP; h++) { atomic_store(&g_gw_top[h].n, 0); atomic_store(&g_gw_top[h].id, 0); }
    unsigned ns = atomic_exchange(&g_gw_nsmp, 0); if (ns > 8) ns = 8;
    for (unsigned j = 0; j < ns; j++)
        LOG("GPU-write trap: %s %#lx at pc %#lx, fence +%lu, written by %#llx, waited %lu us", atomic_load(&g_gw_smp[j][1]) ? "write" : "read", (unsigned long)atomic_load(&g_gw_smp[j][0]),
            (unsigned long)atomic_load(&g_gw_smp[j][2]), (unsigned long)atomic_load(&g_gw_smp[j][3]), (unsigned long long)atomic_load(&g_gw_smp[j][4]), (unsigned long)atomic_load(&g_gw_smp[j][5]));
}
// For the crash report (a write fault no hook claimed): every range, live or retired, that covers the address, with the page's state, generation and whether it was ever
// protected. A read-only page that no live range holds as PROT is a protection nobody owns (Kirby, 2026-11-13: writes into placed pool memory left r--s)
static void explain(void *addr) {
    uintptr_t a = (uintptr_t)addr; int n = atomic_load(&g_nr), k = 0;
    for (int i = 0; i < n; i++) {
        range_t *r = rg(i);
        if (a < r->base || a >= r->end) continue;
        uintptr_t p = (a - r->base) >> g_shift; uint64_t g = r->gen ? atomic_load(&r->gen[p]) : 0;
        fprintf(stderr, "[dm] fault dirty: range %d %s pool %#lx (%#lx-%#lx): page state %d (0 none, 1 protected, 2 busy), generation %llu (clock %llu), ever protected %d\n",
                i, live_at(i) ? "live" : "retired", (unsigned long)r->mem, (unsigned long)r->base, (unsigned long)r->end, r->state ? atomic_load(&r->state[p]) : -1,
                (unsigned long long)g, (unsigned long long)atomic_load(&g_now), r->ever ? r->ever[p] : -1);
        if (++k >= 8) break;
    }
    fprintf(stderr, "[dm] fault dirty: %d ranges cover it; blocks of %zu KiB; mprotect failures %llu, the last errno %d (%s) on %#lx+%#zx to prot %d\n", k, g_bmask ? (size_t)(g_bmask + 1) >> 10 : 0,
            (unsigned long long)atomic_load(&g_mp_fail), atomic_load(&g_mp_errno), strerror(atomic_load(&g_mp_errno) > 0 ? atomic_load(&g_mp_errno) : 0),
            (unsigned long)atomic_load(&g_mp_fail_a), atomic_load(&g_mp_fail_n), atomic_load(&g_mp_fail_prot));
}
// Page geometry, the timebase and the hooks (page fault, host pre-write, crash explanation) are set when the host loads, on one thread before main: every pool registration,
// fault and host pre-write sees them complete. They were set by the first nvn_dirty_add_range behind a plain flag, published before the geometry and the hooks and with no lock:
// a pool registered on another thread at that moment could get zero geometry or return before the hooks existed, and a host write into guest memory (hle_fs.c reading a file on a
// game thread) read crash.c's hook table while it grew (upstream PR #2225). With no pool registered the hooks scan an empty table, so a game that never makes one pays nothing for them
__attribute__((constructor)) static void dirty_init(void) {
    g_pg = (uintptr_t)getpagesize(); g_shift = __builtin_ctzl(g_pg); plat_timebase(&g_tb);
    dm_fault_explain_register(explain); dm_fault_hook_register(on_fault); dm_guest_write_prep_register(prep_write);
}
// The switches are read at the first registration, not at load: the launcher's settings may reach the environment after the host library is loaded
static void dirty_env(void) {
    const char *e = getenv("DM_DIRTY_BLOCK_KB"); size_t kb = e ? strtoul(e, NULL, 0) : DIRTY_BLOCK_KB; size_t b = kb << 10;   // a power of two of at least a page, else by the page
    g_bwant = b > g_pg && !(b & (b - 1)) ? b - 1 : 0;
    e = getenv("DM_DIRTY_BLOCK_AT"); g_block_at = e ? strtoull(e, NULL, 0) : 8192;
    if (!g_block_at) g_bmask = g_bwant;
    e = getenv("DM_DIRTY_FAULT_RUN_KB"); { size_t kb2 = e ? strtoul(e, NULL, 0) : 1024; g_frun = (kb2 << 10) >> g_shift; }
}
void nvn_dirty_add_range(const void *mem, size_t size) {
    static pthread_once_t env_once = PTHREAD_ONCE_INIT;
    pthread_once(&env_once, dirty_env);   // before the range is published (the release store of live), so a fault in it sees the block settings
    atomic_fetch_add(&g_adds_total, 1);
    pthread_mutex_lock(&g_slot_mu);
    int n = atomic_load(&g_nr);
    int slot = -1;
    for (int i = 0; i < n; i++) if (!live_at(i)) { slot = i; break; }
    if (slot < 0) {
        if (n >= MAX_RANGE) {
            int expected = 0;
            if (atomic_compare_exchange_strong(&g_overflow_logged, &expected, 1)) LOG("[RED] dirty-page tracking ranges are full (%d), pool %p not tracked", MAX_RANGE, mem);
            pthread_mutex_unlock(&g_slot_mu); return;
        }
        slot = n;
        if (!atomic_load_explicit(&g_blk[n >> BLK_SHIFT], memory_order_acquire)) {   // published before g_nr counts the slot (the scans read g_nr first)
            range_t *b = calloc(BLK, sizeof *b); if (!b) die("dirty-page tracking range table allocation failed (block %d)", n >> BLK_SHIFT);
            atomic_store_explicit(&g_blk[n >> BLK_SHIFT], b, memory_order_release);
        }
    }
    atomic_fetch_add(&g_range_epoch, 1);   // odd while the registry changes: the cached lookups of find_span and prep_write are dropped
    { int lv = atomic_fetch_add(&g_live, 1) + 1, pk = atomic_load(&g_live_peak); while (lv > pk && !atomic_compare_exchange_weak(&g_live_peak, &pk, lv)) {} }
    range_t *r = rg(slot);
    uintptr_t base = (uintptr_t)mem & ~(g_pg - 1), end = ((uintptr_t)mem + size + g_pg - 1) & ~(g_pg - 1);
    size_t np = (end - base) >> g_shift;
    _Atomic uint8_t *state = r->state;
    _Atomic uint64_t *gen = r->gen;
    uint8_t *ever = r->ever;
    if (r->cap < np) {
        state = calloc(np, 1); gen = calloc(np, sizeof *gen); ever = calloc(np, 1);
        if (!state || !gen || !ever) die("dirty-page table allocation failed (%zu pages)", np);
        // The old array is not freed: the signal handler may still have a very brief stale reader; leak = 9 bytes per page.
        atomic_store(&r->sparse, NULL);   // sized for the old cap, not freed for the same reason
        r->cap = np;
    } else {
        memset((void *)state, 0, np); memset((void *)gen, 0, np * sizeof *gen); memset(ever, 0, np);
        _Atomic uint8_t *sp = atomic_load(&r->sparse); if (sp) memset((void *)sp, 0, np);
    }
    r->base = base; r->end = end; r->mem = (uintptr_t)mem; r->state = state; r->gen = gen; r->ever = ever; atomic_store(&r->red, 0);
    atomic_store(&r->latest, 0);
    atomic_store_explicit(&r->born, atomic_fetch_add(&g_now, 1) + 1, memory_order_relaxed); atomic_fetch_add(&g_now, 1);   // published by the release store of live below; stamps taken from now on are past it
    int shared = 0;
    for (int i = 0; i < n; i++) {
        range_t *other = rg(i);
        if (live_at(i) && other->base < end && other->end > base) {
            atomic_fetch_add(&other->shared, 1);
            shared++;
        }
    }
    atomic_store(&r->shared, shared);
    if (slot == n) atomic_store(&g_nr, n + 1);
    atomic_store_explicit(&r->live, 1, memory_order_release);
    atomic_fetch_add(&g_range_epoch, 1);
    pthread_mutex_unlock(&g_slot_mu);
}
// Pool destruction: first restore still-protected pages to writable (the pool memory may be reused for something else once returned to the game), then mark invalid
void nvn_dirty_remove_range(const void *mem) {
    pthread_mutex_lock(&g_slot_mu);
    range_t *r = NULL; int n = atomic_load(&g_nr);
    for (int i = 0; i < n && !r; i++) if (live_at(i) && rg(i)->mem == (uintptr_t)mem) r = rg(i);   // Match by the pool's exact start: an adjacent pool sharing a page may have the same rounded base
    if (r) {
        atomic_fetch_add(&g_range_epoch, 1);
        prep_write((void *)r->base, r->end - r->base);
        atomic_store_explicit(&r->live, 0, memory_order_release);
        if (atomic_load(&r->shared)) for (int i = 0; i < n; i++) {
            range_t *other = rg(i);
            if (live_at(i) && other->base < r->end && other->end > r->base) atomic_fetch_sub(&other->shared, 1);
        }
        atomic_fetch_sub(&g_live, 1);
        atomic_fetch_add(&g_range_epoch, 1);
    }
    pthread_mutex_unlock(&g_slot_mu);
}
// A zero-copy Metal buffer made while any of its pages is read-only drops every GPU write through it, with no error, even to pages never protected and even once its pages are writable again;
// one made over writable pages keeps working when they are protected later (M4 Pro probe; LEGO Star Wars: The Skywalker Saga's font copies inside its 1.4 GB pool, issue #1591). So every
// protected page of [addr, addr + len) is made writable and counts as written (its textures are read again and protected again at their next use, as after a host write), and no protection
// starts until nvn_dirty_unhold: hold, make the buffer, unhold. Protection and pool retirement wait meanwhile; the page-fault path takes no lock and is not held up.
// The Vulkan replay holds it the same way around a swap of guest pages it places (vka_mem.c place), whose protections must not change under it; the holder must not wait for
// anything that waits on nvn_dirty_protect's callers
void nvn_dirty_hold(const void *addr, size_t len) {
    pthread_mutex_lock(&g_slot_mu);
    if (g_pg) prep_write((void *)addr, len);   // nothing tracked before the first range
}
void nvn_dirty_unhold(void) { pthread_mutex_unlock(&g_slot_mu); }
// M37 (vka_mem.c fb_move, DM_MEM_FILEBACK_CHUNK_MB): the same hold, but the protected pages stay protected and unstamped, so the textures over a range whose bytes only
// move (anonymous -> file) keep their uploads (nvn_dirty_hold stamped every protected page: 239-243 textures, 405 MB uploaded again after one 2.4 GB move, 02.12.). The
// caller reads the protections only inside its swap (faults and host writes wait in the swap's hooks, which run before this module's) and puts them back as read.
// A fault that passed the swap's hook just before it began may have made a page writable (state NONE) after that read: the swap then left it read-only, so
// nvn_dirty_unhold_keep makes every NONE page of the range writable again (the invariant: NONE is always writable) before it lets go
void nvn_dirty_hold_keep(void) { pthread_mutex_lock(&g_slot_mu); }
void nvn_dirty_unhold_keep(const void *addr, size_t len) {
    uintptr_t a = (uintptr_t)addr, e = a + len; int n = atomic_load(&g_nr);
    for (int i = 0; len && g_pg && i < n; i++) {
        range_t *r = rg(i);
        if (!live_at(i) || e <= r->base || a >= r->end) continue;
        uintptr_t lo = a > r->base ? a : r->base, hi = e < r->end ? e : r->end;
        uintptr_t p = (lo - r->base) >> g_shift, q = (hi - 1 - r->base) >> g_shift, run = 0; int open = 0;
        for (uintptr_t k = p; k <= q + 1; k++) {
            int none = k <= q && atomic_load(&r->state[k]) == PG_NONE && atomic_load(&r->gen[k]) != 0;   // (gen 0: never protected, the swap left it as it was)
            if (none && !open) { run = k; open = 1; }
            if (!none && open) { mp(r->base + (run << g_shift), (k - run) << g_shift, PROT_READ | PROT_WRITE); open = 0; }
        }
    }
    pthread_mutex_unlock(&g_slot_mu);
}
int nvn_dirty_tracked(const void *addr, size_t len) {
    return find_span((uintptr_t)addr, len) != NULL;
}
// The tracked range holding [addr, addr+len), as a handle a caller keeps (packaged textures: the scan over every range ran twice per texture lookup). NULL = untracked
const void *nvn_dirty_span(const void *addr, size_t len) { return len ? find_span((uintptr_t)addr, len) : NULL; }
// All descriptors for shared pages are claimed before mprotect. If another
// thread is releasing one, finish its mprotect before claiming that descriptor.
// This path still merges the physical protection into one contiguous call.
static int protect_shared(uintptr_t lo, uintptr_t hi) {
    int n = atomic_load(&g_nr), err = 0, need = 0, blocked = 0;
    atomic_fetch_add(&g_shared_protect, 1);
    for (int i = 0; i < n && !blocked; i++) {
        range_t *r = rg(i);
        if (!live_at(i) || lo >= r->end || hi <= r->base) continue;
        uintptr_t a = lo > r->base ? lo : r->base, e = hi < r->end ? hi : r->end;
        for (uintptr_t p = (a - r->base) >> g_shift; p < (e - r->base) >> g_shift; p++) {
            uint8_t state = atomic_load(&r->state[p]);
            if (page_busy(state)) {
                if (!busy_wait(r, p)) { blocked = 1; break; }
                p--;
                continue;
            }
            uint8_t next = state == PG_PROT || state == PG_WB ? PG_SHARED_PROT : PG_SHARED_NONE;   // (merge) a write-barrier page is read-only already; it ends PROT
            if (!atomic_compare_exchange_strong(&r->state[p], &state, next)) { p--; continue; }
            need |= next == PG_SHARED_NONE;
        }
    }
    int retry_pages = 0;
    if (!blocked && need && (err = mp(lo, hi - lo, PROT_READ)))
        retry_pages = mp(lo, hi - lo, PROT_READ | PROT_WRITE);
    for (int i = 0; i < n; i++) {
        range_t *r = rg(i);
        if (!live_at(i) || lo >= r->end || hi <= r->base) continue;
        uintptr_t a = lo > r->base ? lo : r->base, e = hi < r->end ? hi : r->end;
        for (uintptr_t p = (a - r->base) >> g_shift; p < (e - r->base) >> g_shift; p++) {
            uint8_t state = atomic_load(&r->state[p]);
            if (state < PG_SHARED_NONE) continue;
            int ro = err && retry_pages && mp(r->base + (p << g_shift), g_pg, PROT_READ | PROT_WRITE);
            if (err) publish_page(r, p, GEN_UNPROT);
            else if (!blocked && atomic_load(&r->gen[p]) == GEN_UNPROT) stamp_page(r, p);
            atomic_store(&r->state[p], (blocked ? state == PG_SHARED_PROT : !err || ro) ? PG_PROT : PG_NONE);
        }
    }
    if (err) atomic_fetch_add(&g_now, 1);
    atomic_fetch_add(&g_shared_protect, 1);
    return err;
}

// Set read-only: mark the pages BUSY first and mark them PROT only after mprotect has landed (for the order and the invariant see the state notes at the top of the file)
void nvn_dirty_protect(const void *addr, size_t len) {
    // Keep this descriptor live through the last mprotect. Retirement restores
    // RW under this same mutex; it must not finish between lookup and PG_BUSY.
    pthread_mutex_lock(&g_slot_mu);
    range_t *r = len ? find_span((uintptr_t)addr, len) : NULL;
    if (!r) { pthread_mutex_unlock(&g_slot_mu); return; }
    uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift;
    if (g_bmask) block_bounds(r, &p, &q);
    if (atomic_load(&r->shared)) {
        uintptr_t lo = r->base + (p << g_shift), hi = r->base + ((q + 1) << g_shift);
        int err = protect_shared(lo, hi), report = err && !atomic_exchange(&r->red, 1);
        pthread_mutex_unlock(&g_slot_mu);
        if (report) LOG("[RED] dirty-page tracking: mprotect(read-only) of shared span %#lx-%#lx failed: %s", (unsigned long)lo, (unsigned long)hi, strerror(err));
        return;
    }
    // Consecutive pages are merged into one mprotect (per-page calls reach thousands per frame on the first upload of large textures; character select page startup frame 5: 4888 calls).
    // Pages already PROT / BUSY break the consecutive run: do not protect again, and do not touch pages another thread is changing.
    // A BUSY page is waited out (the run so far is protected first, so none of ours is BUSY meanwhile) and looked at again: an unprotect in progress leaves the page writable
    // with a generation the caller's stamp may cover, so skipped, its later writes never faulted and the texture stayed stale (MacNativeGames a166602)
    // A run whose mprotect fails is not protected (vm.max_map_count reached: ENOMEM; see the note at mp). Linux may have made part of it read-only before failing, so the run is
    // made writable again, and its pages stay NONE with GEN_UNPROT: the textures over them count as written at every check instead of keeping their first upload. The clock
    // moves, so the next check runs (vka_tex_prepare scans only when it moved). A page that cannot be made writable again either stays PROT (GEN_UNPROT too): NONE would
    // break the invariant, and its first write faults into unprotect_page. A later protection of such a page that succeeds stamps it (one more upload, then tracked as any
    // other). The failure is logged once per range, after the mutex is let go (a log line takes stderr's lock)
    uintptr_t run = 0, fa = 0; size_t fn = 0; int open = 0, fresh = 0, nfail = 0, ferr = 0, nstuck = 0;
    for (uintptr_t i = p; i <= q + 1; i++) {
        uint8_t st = PG_NONE;   // a write-barrier page (already read-only) becomes a texture's PROT page: its writes are seen, though no longer held for the GPU
        int took = i <= q && (atomic_compare_exchange_strong(&r->state[i], &st, PG_BUSY) || (st == PG_WB && atomic_compare_exchange_strong(&r->state[i], &st, PG_BUSY)));
        if (took && !r->ever[i]) { r->ever[i] = 1; if (!fresh) { fresh = 1; if (++g_ever == g_block_at && g_bwant && g_bmask != g_bwant) { g_bmask = g_bwant; LOG("dirty-page tracking: %llu regions protected so far, from now on in blocks of %zu KiB", (unsigned long long)g_ever, (size_t)((g_bwant + 1) >> 10)); } } }
        else fresh = 0;
        if (took && !open) { run = i; open = 1; }
        if (!took && open) {
            uintptr_t ra = r->base + (run << g_shift); size_t rn = (i - run) << g_shift; int err = mp(ra, rn, PROT_READ);
            if (!err) { for (uintptr_t k = run; k < i; k++) { if (atomic_load(&r->gen[k]) == GEN_UNPROT) stamp_page(r, k); atomic_store(&r->state[k], PG_PROT); } }
            else {
                int rerr = mp(ra, rn, PROT_READ | PROT_WRITE);
                for (uintptr_t k = run; k < i; k++) {
                    int w = !rerr || !mp(r->base + (k << g_shift), g_pg, PROT_READ | PROT_WRITE);
                    publish_page(r, k, GEN_UNPROT); atomic_store(&r->state[k], w ? PG_NONE : PG_PROT); nstuck += !w;
                }
                atomic_fetch_add(&g_now, 1);
                if (!nfail++) { fa = ra; fn = rn; ferr = err; }
            }
            open = 0;
        }
        if (!took && i <= q && st == PG_BUSY && busy_wait(r, i)) i--;   // this page again
    }
    int red = nfail && !atomic_exchange(&r->red, 1); uintptr_t rb = r->base, re = r->end, rm = r->mem;
    pthread_mutex_unlock(&g_slot_mu);
    if (red) {
        long maps = -1, maxc = -1;
#if defined(__linux__)
        {   // the process's mappings and their limit: each protection splits a mapping, and past vm.max_map_count mprotect answers ENOMEM
            FILE *f = fopen("/proc/self/maps", "re"); if (f) { int c; maps = 0; while ((c = getc(f)) != EOF) maps += c == '\n'; fclose(f); }
            f = fopen("/proc/sys/vm/max_map_count", "re"); if (f) { if (fscanf(f, "%ld", &maxc) != 1) maxc = -1; fclose(f); }
        }
#endif
        LOG("[RED] dirty-page tracking: mprotect(read-only) of %#lx+%#zx failed (errno %d: %s; %d runs in this call, %llu mprotect failures so far) in pool %#lx (range %#lx-%#lx); "
            "process mappings %ld, vm.max_map_count %ld: those pages stay writable and their textures upload again at every check%s",
            (unsigned long)fa, fn, ferr, strerror(ferr > 0 ? ferr : 0), nfail, (unsigned long long)atomic_load(&g_mp_fail), (unsigned long)rm, (unsigned long)rb, (unsigned long)re, maps, maxc,
            nstuck ? "; some could not be made writable again and stay protected (their first write faults and unprotects them)" : "");
    }
}
// As nvn_dirty_protect, for the pages behind a placement sparse tile: a write to one of them moves nvn_dirty_sparse_writes, which nothing else moves, so its textures need no look at their tiles
// until one is written (the page table's walk per look is what this replaces; nvn_mtl.m sparse_look)
void nvn_dirty_protect_sparse(const void *addr, size_t len) {
    nvn_dirty_protect(addr, len);
    pthread_mutex_lock(&g_slot_mu);
    range_t *r = len ? find_span((uintptr_t)addr, len) : NULL;
    if (r) {
        _Atomic uint8_t *sp = atomic_load(&r->sparse);
        if (!sp) { sp = calloc(r->cap, 1); atomic_store(&r->sparse, sp); }
        if (sp) for (uintptr_t i = ((uintptr_t)addr - r->base) >> g_shift, q = ((uintptr_t)addr + len - 1 - r->base) >> g_shift; i <= q; i++) atomic_store(&sp[i], 1);
    }
    pthread_mutex_unlock(&g_slot_mu);
}
uint64_t nvn_dirty_sparse_writes(void) { return atomic_load(&g_sparse_writes); }
// Coarser blocks from now on (the Vulkan replay's memory maps budget, vka_mem.c maps_tick): a power of two of at least a page; the block size only grows. Blocks start at
// once whatever DM_DIRTY_BLOCK_AT says. A boundary of the coarser block is also one of every finer block, so no split made before lies where the new blocks would not
// have made one: from here on new splits land only on the coarse boundaries. Pages already protected stay as they are; the next protection or release of a block takes
// the whole coarse block. Returns the block size in force (0 = by the page: the tracker has not started)
size_t nvn_dirty_block_at_least(size_t bytes) {
    pthread_mutex_lock(&g_slot_mu);
    size_t cur = g_bmask ? (size_t)g_bmask + 1 : 0;
    if (g_pg && bytes > cur && bytes > g_pg && !(bytes & (bytes - 1))) {
        g_bwant = bytes - 1; atomic_store(&g_bmask, (uintptr_t)(bytes - 1)); cur = bytes;
        LOG("dirty-page tracking: in blocks of %zu KiB from now on (%llu regions protected so far)", bytes >> 10, (unsigned long long)g_ever);
    }
    pthread_mutex_unlock(&g_slot_mu);
    return cur;
}
size_t nvn_dirty_block_bytes(void) { uintptr_t m = atomic_load(&g_bmask); return m ? (size_t)m + 1 : 0; }
void nvn_dirty_release_all(void) {
    pthread_mutex_lock(&g_slot_mu);
    int n = atomic_load(&g_nr);
    for (int i = 0; i < n; i++) {
        if (!live_at(i)) continue;
        range_t *r = rg(i);
        size_t np = (r->end - r->base) >> g_shift;
        if (np > 0) release_pages(r, 0, np - 1, NULL);
    }
    pthread_mutex_unlock(&g_slot_mu);
}
uint64_t nvn_dirty_now(void) { return atomic_load(&g_now); }
// As nvn_dirty_since, with the caller's last range kept in *span (rechecked, scanned again only if it no longer holds the span; a slot reused by another pool over the same memory is as
// good): a packaged texture keeps its handle (the scan over every range ran twice per texture lookup), and a sparse texture's page-table walk (hle_nvn.c vpt_walk) asks once per run of
// physical pages, which mostly lie in one pool, where find_span scans every registered range (about 4,300 in a Mario Kart World race)
int nvn_dirty_since_cached(const void **span, const void *addr, size_t len, uint64_t stamp) {
    if (!len) return 0;
    range_t *r = (range_t *)*span; uintptr_t a = (uintptr_t)addr;
    if (!r || !atomic_load_explicit(&r->live, memory_order_acquire) || a < r->base || a + len > r->end) { r = find_span(a, len); *span = r; }
    if (!r) return 1;   // When untracked, conservatively treat as dirty: better to upload more than to show stale content
    if (stamp < atomic_load_explicit(&r->born, memory_order_relaxed)) return 1;   // checked before this pool was registered over the memory (born)
    if (atomic_load(&r->latest) <= stamp) return 0;
    uintptr_t p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift;
    for (uintptr_t i = p; i <= q; i++) if (atomic_load(&r->gen[i]) > stamp) return 1;   // The generation of the last write before upload is <= the stamp; any later write must be > the stamp
    return 0;
}
// The written part of [addr, addr+len) since stamp, by pages: [*lo, *hi) as offsets from addr (clipped to the span). 0 = nothing written; untracked = all of it
int nvn_dirty_bounds_since(const void *span, const void *addr, size_t len, uint64_t stamp, size_t *lo, size_t *hi) {
    *lo = 0; *hi = len;
    if (!len) return 0;
    range_t *r = (range_t *)span; uintptr_t a = (uintptr_t)addr;
    if (!r || !atomic_load_explicit(&r->live, memory_order_acquire) || a < r->base || a + len > r->end) r = find_span(a, len);
    if (!r) return 1;
    if (stamp < atomic_load_explicit(&r->born, memory_order_relaxed)) return 1;   // all of it: checked before this pool was registered over the memory (born)
    if (atomic_load(&r->latest) <= stamp) return 0;
    uintptr_t p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift, f = UINTPTR_MAX, l = 0;
    for (uintptr_t i = p; i <= q; i++) if (atomic_load(&r->gen[i]) > stamp) { if (f == UINTPTR_MAX) f = i; l = i; }
    if (f == UINTPTR_MAX) return 0;
    uintptr_t b0 = r->base + (f << g_shift), b1 = r->base + ((l + 1) << g_shift);
    *lo = b0 > a ? b0 - a : 0; *hi = b1 - a < len ? b1 - a : len;
    return 1;
}
void nvn_dirty_debug(const void *span, const void *addr, size_t len, uint64_t stamp, char *out, size_t n) {   // diagnostics (DM_VK_NANSCAN): the kept range, the range now, page states and generations
    range_t *k = (range_t *)span, *r = find_span((uintptr_t)addr, len);
    int live = k && atomic_load(&k->live), np = 0, nn = 0, nb = 0, nl = 0; uint64_t mg = 0;
    if (r) { uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift;
        for (uintptr_t i = p; i <= q; i++) { uint8_t st = atomic_load(&r->state[i]); np += st == PG_PROT; nn += st == PG_NONE; nb += st == PG_BUSY; uint64_t g = atomic_load(&r->gen[i]); if (g > mg) mg = g; nl++; } }
    int nu = 0; if (r) { uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift; for (uintptr_t i = p; i <= q; i++) nu += atomic_load(&r->gen[i]) == GEN_UNPROT; }
    size_t o0 = (size_t)snprintf(out, n, "mprotect failures %llu (errno %d, last %#lx+%#zx prot %d); %d pages whose protection failed; ", (unsigned long long)atomic_load(&g_mp_fail), atomic_load(&g_mp_errno),
                                 (unsigned long)atomic_load(&g_mp_fail_a), (size_t)atomic_load(&g_mp_fail_n), atomic_load(&g_mp_fail_prot), nu);
    if (o0 >= n) return;
    out += o0; n -= o0;
    snprintf(out, n, "kept range %p (%s, %#lx-%#lx), range now %p (%#lx-%#lx, base mem %#lx); %d pages: %d protected, %d writable, %d busy; newest page generation %llu, stamp %llu, clock %llu",
             span, live ? "live" : "dead", k ? (unsigned long)k->base : 0ul, k ? (unsigned long)k->end : 0ul, (void *)r, r ? (unsigned long)r->base : 0ul, r ? (unsigned long)r->end : 0ul, r ? (unsigned long)r->mem : 0ul,
             nl, np, nn, nb, (unsigned long long)mg, (unsigned long long)stamp, (unsigned long long)atomic_load(&g_now));
}
int nvn_dirty_since_span(const void *span, const void *addr, size_t len, uint64_t stamp) { return nvn_dirty_since_cached(&span, addr, len, stamp); }
int nvn_dirty_since(const void *addr, size_t len, uint64_t stamp) { return nvn_dirty_since_span(NULL, addr, len, stamp); }
void nvn_dirty_slot_stats(int *live, int *used_slots, uint64_t *adds_total) {
    int n = atomic_load(&g_nr), active = 0;
    for (int i = 0; i < n; i++) active += live_at(i) != 0;
    *live = active; *used_slots = n; *adds_total = atomic_load(&g_adds_total);
}
void nvn_dirty_stats(uint64_t *faults, uint64_t *preps) { *faults = atomic_load(&g_faults); *preps = atomic_load(&g_preps); }
void nvn_dirty_mp_fail(uint64_t *fails, int *err) { *fails = atomic_load(&g_mp_fail); *err = atomic_load(&g_mp_errno); }
void nvn_dirty_mp_stats(uint64_t *calls, uint64_t *pages, uint64_t *ns) {
    static plat_timebase_t tb; if (!tb.denom) plat_timebase(&tb);
    *calls = atomic_load(&g_mp_calls); *pages = atomic_load(&g_mp_pages); *ns = atomic_load(&g_mp_ticks) * tb.numer / tb.denom;
}
