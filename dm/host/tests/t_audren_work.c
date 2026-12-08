// Exercise the public size -> caller allocation -> both SDK open routes -> close boundary.
// The service requirement must not be inflated by the local backend's different command representation.
#include "../hle.h"
#include <assert.h>
#include <errno.h>

static void *backing;
static size_t backing_size;
static int allocations, frees, fail_alloc;
static int work_alloc(void **out, size_t align, size_t size) {
    if (fail_alloc) return ENOMEM;
    int r = posix_memalign(out, align, size);
    if (!r) { assert(!backing); backing = *out; backing_size = size; allocations++; }
    return r;
}
static void work_free(void *p) {
    if (p) { assert(p == backing); backing = NULL; backing_size = 0; frees++; }
    free(p);
}
#define posix_memalign work_alloc
#define free work_free
#include "../hle_audren.c"
int dm_audren_served(void) { return 0; }   // the host's audio renderer service (hle_audren_svc.c), not served here
#undef posix_memalign
#undef free

enum { SDK_WORK = 0x760000, SERVICE_WORK = 0x61d000 };
static int opens, starts, joins, closes, fail_open, nested;
static int event_destroys, event_binds, attaches, event_in_handle, expect_game_event;
static int sdk_updates, sdk_impl_execs, sdk_ars_execs;
static void *sdk_event, *game_event;
static int expect_game_event;   // an explicit CPU renderer's open: the SDK keeps the game's own event, as on Horizon
static void *sdk_work;
static void *map_key, *map_value;
static size_t sdk_size(const uint8_t *param) {
    assert(*(int32_t *)(param + P_DEVICE) == 1 && *(int32_t *)(param + P_MODE) == 1);
    assert((*(uint32_t *)(param + 0x34) & 0xffffff) == 0x564552 || (*(uint32_t *)(param + 0x38) & 0xffffff) == 0x564552);
    return SDK_WORK;
}
static Result sdk_open(void **handle, const uint8_t *param, void *work, size_t size) {
    opens++;
    size_t need = h_ar_WorkSize(param);   // SDK opens can query the already converted parameter through the PLT
    assert(need == SDK_WORK);
    if (!work || ((uintptr_t)work & (WORK_PAGE - 1)) || size < need) return RES_FAIL;
    if (fail_open) return RES_FAIL;
    assert(!backing || (work == backing && size == backing_size));
    sdk_work = work;
    memset(work, 0x5a, need);   // touch the entire area, not just the handle
    handle[0] = work; handle[1] = (uint8_t *)work + 0x80;
    return RES_OK;
}
static Result sdk_open_ev(void **handle, void *ev, const uint8_t *param, void *work, size_t size) {
    assert(ev && (expect_game_event ? ev == game_event : ev != game_event));   // the SDK's CPU / manual open keeps this object and signals it on every render: the renderer's, never the game's (unless the game opened a CPU renderer itself)
    sdk_event = ev;
    Result r = nested ? h_ar_Open0(handle, param, work, size) : sdk_open(handle, param, work, size);
    if (!r && event_in_handle) handle[1] = ev;   // SDK 3 to 12 keep the event in the handle (SDK 3 sdk+0x17dffc, SDK 12 sdk+0x4d274); SDK 18 keeps it at *handle[1]
    return r;
}
static Result sdk_impl_exec(void *impl) { (void)impl; sdk_impl_execs++; return RES_OK; }
static Result sdk_ars_exec(void *sys) { (void)sys; sdk_ars_execs++; return RES_OK; }
static void sdk_destroy_event(void *ev) { assert(ev == sdk_event); event_destroys++; }
static uint32_t sdk_readable(const void *ev) { assert(ev == sdk_event && event_binds); return 0x1002; }
static void sdk_attach(void *ev, uint32_t h, int managed, int clear) {   // the game's object gets the copied read end, managed by the game, auto-clear: what the DSP open attaches
    assert(ev == game_event && h == 0x1003 && managed == 1 && clear == 1);
    attaches++;
}
// Each update clears the renderer event the game waits on (upstream nxnative 67e671465): the bound kernel event through the host, a local SDK event through ClearSystemEvent
static int event_clears, local_clears;
static Result update_rc;
static void *last_cleared;
static Result sdk_update(void *sys, void *o, size_t on, void *p, size_t pn, const void *in, size_t inn) {
    (void)sys; (void)o; (void)on; (void)p; (void)pn; (void)in; (void)inn; sdk_updates++; return update_rc;
}
static void sdk_clear_event(void *ev) { local_clears++; last_cleared = ev; }
void hle_clear_system_event(void *ev) { event_clears++; last_cleared = ev; }
static void sdk_close(void *obj, void *state) {
    assert(obj == sdk_work && state == (event_in_handle ? sdk_event : (uint8_t *)sdk_work + 0x80));
    assert(((uint8_t *)obj)[SDK_WORK - 1] == 0x5a);   // storage is alive through SDK teardown
    closes++;
}
void *guest_sym(const char *name) {
    if (!strcmp(name, hle_force_h_ar_WorkSize.name)) return sdk_size;
    if (!strcmp(name, hle_force_h_ar_Open.name)) return sdk_open_ev;
    if (!strcmp(name, hle_force_h_ar_Open0.name)) return sdk_open;
    if (!strcmp(name, hle_force_h_ar_Close.name)) return sdk_close;
    if (!strcmp(name, hle_force_h_ar_ImplExec.name)) return sdk_impl_exec;
    if (!strcmp(name, hle_force_h_ars_Exec.name)) return sdk_ars_exec;
    if (!strcmp(name, "_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE")) return sdk_destroy_event;
    if (!strcmp(name, "_ZN2nn2os30GetReadableHandleOfSystemEventEPKNS0_15SystemEventTypeE")) return sdk_readable;
    if (!strcmp(name, "_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE")) return sdk_attach;
    if (!strcmp(name, hle_force_h_ars_Update.name)) return sdk_update;
    if (!strcmp(name, "_ZN2nn2os16ClearSystemEventEPNS0_15SystemEventTypeE")) return sdk_clear_event;
    return NULL;
}
void *objmap_get(const void *key) { return key == map_key ? map_value : NULL; }
void objmap_put(const void *key, void *value) { assert(!map_key); map_key = (void *)key; map_value = value; }
void *objmap_del(const void *key) {
    if (key != map_key) return NULL;
    void *value = map_value; map_key = map_value = NULL; return value;
}
void *dm_guest_thread_spawn(void (*fn)(void *), void *arg, int prio, size_t stack) {
    (void)fn; (void)arg; (void)prio; (void)stack; starts++; return (void *)1;
}
static int join_slot;   // More than one audio renderer: upstream nxnative 18b435ac38 and a334797d12 (the slot of the renderer being closed)
void dm_guest_thread_join(void *tt) {
    assert(tt == (void *)1 && !atomic_load(&g_ar[join_slot].open));
    assert(((uint8_t *)sdk_work)[SDK_WORK - 1] == 0x5a);   // storage also survives the render thread
    joins++;
}
uint64_t g_t0_ns; uint64_t now_ns(void) { return 0; }
module_t *module_of(const void *p) { (void)p; return NULL; }
__thread _Atomic int dm_host_work;   // dm.h's host-work count (hle_thread.c), which the render lock's waiters raise
void *dm_pcmout_open(int ch) { (void)ch; return NULL; }
void dm_pcmout_close(void *k) { (void)k; }
void dm_pcmout_start(void *k) { (void)k; }
int dm_pcmout_append(void *k, void *b) { (void)k; (void)b; return 0; }
void *dm_pcmout_released(void *k) { (void)k; return NULL; }
void dm_pcmout_wait(void *k, int ms) { (void)k; (void)ms; }
void hle_bind_system_event(void *ev, int ac) {
    assert(ev == sdk_event && ac == 1 && event_destroys == 2 * event_binds + 1);   // after the open destroys the SDK's local event (each earlier Close destroyed one more)
    event_binds++;
}
uint32_t hle_dup_readable_handle(uint32_t h) { assert(h == 0x1002); return 0x1003; }

// A thread that waits for the render lock counts as blocked (host work), so the same-core handoff of the render thread's signal of the game's renderer event
// (which it makes holding that lock) ends when the woken sound thread's catch-up render waits for it: the deadlock seen in Metroid Dread
static _Atomic(_Atomic int *) lock_waiter_work;
static _Atomic int lock_waiter_done;
static void *lock_waiter(void *arg) {
    (void)arg;
    atomic_store(&lock_waiter_work, &dm_host_work);
    render_lock(); render_unlock();
    assert(atomic_load(&dm_host_work) == 0);
    atomic_store(&lock_waiter_done, 1);
    return NULL;
}
static void render_lock_wait_is_host_work(void) {
    pthread_t th; int counted = 0;
    render_lock(); render_lock(); render_unlock();   // the render thread's lock, and the nested one of its render
    assert(!pthread_create(&th, NULL, lock_waiter, NULL));
    for (int i = 0; i < 5000 && !counted; i++) {   // up to 5 s for the waiter to block
        _Atomic int *w = atomic_load(&lock_waiter_work);
        counted = w && atomic_load(w) == 1;
        if (!counted) usleep(1000);
    }
    assert(counted && !atomic_load(&lock_waiter_done));
    render_unlock();
    pthread_join(th, NULL);
    assert(atomic_load(&lock_waiter_done));
}

// An update waiting for the renderer's lock, which the render thread holds through its signal of the renderer event, counts as blocked as well (the same Metroid Dread case:
// the woken sound thread's next update must not hold the same-core handoff)
static _Atomic(_Atomic int *) update_waiter_work;
static _Atomic int update_waiter_done;
static void *update_waiter(void *sys) {
    atomic_store(&update_waiter_work, &dm_host_work);
    assert(h_ars_Update(sys, NULL, 0, NULL, 0, NULL, 0) == RES_OK);
    assert(atomic_load(&dm_host_work) == 0);
    atomic_store(&update_waiter_done, 1);
    return NULL;
}
static void update_waits_as_host_work(ar_t *a, uint8_t *sys) {
    pthread_t th; int counted = 0;
    pthread_mutex_lock(&a->mu);   // the render thread inside exec()
    assert(!pthread_create(&th, NULL, update_waiter, sys));
    for (int i = 0; i < 5000 && !counted; i++) {
        _Atomic int *w = atomic_load(&update_waiter_work);
        counted = w && atomic_load(w) == 1;
        if (!counted) usleep(1000);
    }
    assert(counted && !atomic_load(&update_waiter_done));
    pthread_mutex_unlock(&a->mu);
    pthread_join(th, NULL);
    assert(atomic_load(&update_waiter_done));
}

int main(void) {
    render_lock_wait_is_host_work();
    uint8_t param[P_SIZE] = {0}, saved[P_SIZE];
    const uint32_t words[] = {48000, 240, 132, 19, 138, 1, 16, 0, 0, 85, 1800, 0, 0, 0x38564552};
    memcpy(param, words, sizeof words);
    memcpy(saved, param, sizeof param);
    // Expected results were obtained by executing Horizon audio build 3a75b4a6's sizing routine,
    // independently of this implementation. A changed count must change the service requirement.
    const struct { int revision, word, value; size_t expected; } cases[] = {
        {8, 4, 138, 0x61d000}, {8, 4, 137, 0x61b000}, {8, 3, 18, 0x5f7000},
        {8, 10, 1799, 0x61c000}, {8, 7, 2, 0x622000}, {9, 4, 138, 0x61e000},
        {12, 4, 138, 0x5f7000}, {14, 4, 138, 0x621000}, {15, 4, 138, 0x6a4000}
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        memcpy(param, saved, sizeof param);
        *(uint32_t *)(param + 0x34) = 0x30564552 + ((uint32_t)cases[i].revision << 24);
        ((uint32_t *)param)[cases[i].word] = cases[i].value;
        size_t got = h_ar_WorkSize(param);
        if (got != cases[i].expected) { fprintf(stderr, "service size case %zu: expected %#zx got %#zx\n", i, cases[i].expected, got); return 1; }
    }
    memcpy(param, saved, sizeof param);
    *(uint32_t *)(param + 0x34) = 0x34564552;
    *(uint32_t *)(param + 0x24) = *(uint32_t *)(param + 0x28) = 0;
    assert(h_ar_WorkSize(param) == 0x308000);   // fixed command buffer and performance format 1
    // The longer SDK 8 public layout, padding bytes, and unknown future revisions.
    memcpy(param, saved, sizeof param);
    *(uint32_t *)(param + 0x34) = 0;
    *(uint32_t *)(param + 0x38) = 0x38564552;
    param[0x21] = param[0x22] = param[0x23] = 0xff;
    assert(h_ar_WorkSize(param) == SERVICE_WORK);
    memcpy(param, saved, sizeof param);
    *(uint32_t *)(param + 0x34) = 0x40564552;
    assert(h_ar_WorkSize(param) == SDK_WORK);
    memcpy(param, saved, sizeof param);
    assert(h_ar_WorkSize(param) == SERVICE_WORK);
    void *work; assert(!posix_memalign(&work, WORK_PAGE, SDK_WORK));
    memset(work, 0xa5, SDK_WORK);
    void *handle[2], *event[8]; game_event = event;
    for (int route = 0; route < 4; route++) {   // no event, event, nested open, event kept in the handle (SDK 3 to 12)
        nested = route == 2; event_in_handle = route == 3;
        int a = allocations, s = starts, c = closes;
        Result r = route ? h_ar_Open(handle, event, param, work, SERVICE_WORK) : h_ar_Open0(handle, param, work, SERVICE_WORK);
        assert(!r && allocations == a + 1 && starts == s + 1);
        assert(handle[0] != work && map_value == backing);
        assert(((uint8_t *)work)[0] == 0xa5 && ((uint8_t *)work)[SERVICE_WORK - 1] == 0xa5);
        assert(!memcmp(param, saved, sizeof param));
        if (route) {
            assert((uint8_t *)sdk_event >= (uint8_t *)g_rev && (uint8_t *)sdk_event < (uint8_t *)(g_rev + 4));
            assert(g_ar[0].handle[1] == (event_in_handle ? sdk_event : (uint8_t *)sdk_work + 0x80));
            memset(event, 0xee, sizeof event);   // the game may reuse its object at once (LEGO Star Wars: on its stack; Little Nightmares): nothing refers to it
        }
        int d = event_destroys;
        h_ar_Close(handle[0], handle[1]);
        assert(!backing && !map_key && allocations == frees && closes == c + 1 && joins == starts);
        assert(event_destroys == d + !!route && !rev_find(handle[0]));   // Close destroys the renderer's event and frees its slot
    }
    event_in_handle = nested = 0;
    assert(event_destroys == 6 && event_binds == 3 && attaches == 3);   // each event open replaces the SDK's local event once, attaches the game's, and Close destroys it
    fail_open = 1;
    int s = starts;
    assert(h_ar_Open0(handle, param, work, SERVICE_WORK));
    assert(!backing && !map_key && allocations == frees && starts == s);
    fail_open = 0; fail_alloc = 1;
    int o = opens;
    assert(h_ar_Open0(handle, param, work, SERVICE_WORK));
    assert(opens == o && starts == s && !backing);
    fail_alloc = 0;
    // Invalid caller storage is still rejected, without giving it a host allocation.
    int a = allocations;
    assert(h_ar_Open0(handle, param, NULL, WORK_PAGE));
    assert(h_ar_Open0(handle, param, (uint8_t *)work + 1, WORK_PAGE));
    assert(h_ar_Open0(handle, param, work, WORK_PAGE - 1));
    assert(h_ar_Open0(handle, param, work, SERVICE_WORK - WORK_PAGE));
    assert(allocations == a && starts == s);
    // An existing full-size buffer and an explicitly CPU renderer retain caller ownership.
    for (int cpu = 0; cpu < 2; cpu++) {
        *(int32_t *)(param + P_DEVICE) = cpu;
        if (cpu) assert(h_ar_WorkSize(param) == SDK_WORK);
        assert(!h_ar_Open0(handle, param, work, SDK_WORK));
        assert(handle[0] == work && allocations == a && !map_key);
        h_ar_Close(handle[0], handle[1]);
    }
    // Two renderers open at once (upstream nxnative 18b435ac38; this case is Peanuts Native's). Each gets a slot and a render thread, Close ends its own and frees its slot
    // for the next open, and the other renderer goes on
    void *work2, *handle2[2]; assert(!posix_memalign(&work2, WORK_PAGE, SDK_WORK));
    s = starts; int j = joins;
    assert(!h_ar_Open0(handle, param, work, SDK_WORK) && !h_ar_Open0(handle2, param, work2, SDK_WORK));
    assert(starts == s + 2 && g_ar[0].handle[0] == work && g_ar[1].handle[0] == work2 && atomic_load(&g_ar[0].open) && atomic_load(&g_ar[1].open));
    sdk_work = work; join_slot = 0; h_ar_Close(handle[0], handle[1]);
    assert(joins == j + 1 && !g_ar[0].handle[0] && g_ar[1].handle[0] == work2 && atomic_load(&g_ar[1].open));
    assert(!h_ar_Open0(handle, param, work, SDK_WORK) && starts == s + 3 && g_ar[0].handle[0] == work && atomic_load(&g_ar[0].open));
    sdk_work = work2; join_slot = 1; h_ar_Close(handle2[0], handle2[1]);
    assert(joins == j + 2 && !g_ar[1].handle[0] && atomic_load(&g_ar[0].open));
    sdk_work = work; join_slot = 0; h_ar_Close(handle[0], handle[1]);
    assert(joins == j + 3 && !g_ar[0].handle[0] && allocations == a && !map_key);
    // The renderer event each update clears (upstream nxnative 67e671465). A DSP open with an event (what games ask for): the renderer's own kernel event, cleared through
    // the host after a successful SDK update, kept after a failed one, and forgotten by Close before it destroys the event
    *(int32_t *)(param + P_DEVICE) = 0; *(int32_t *)(param + P_MODE) = 0;
    uint8_t dsp_sys[8] = {0};
    sdk_work = work; join_slot = 0;
    assert(!h_ar_Open(handle, event, param, work, SDK_WORK) && allocations == a);
    assert(g_ar[0].ev == sdk_event && g_ar[0].ev_kernel && (uint8_t *)sdk_event >= (uint8_t *)g_rev && (uint8_t *)sdk_event < (uint8_t *)(g_rev + 4));
    for (int i = 0; i < 3; i++) assert(h_ars_Update(dsp_sys, NULL, 0, NULL, 0, NULL, 0) == RES_OK);   // back-to-back updates: no render, no wait, each clears
    assert(sdk_updates == 3 && event_clears == 3 && !local_clears && last_cleared == sdk_event && g_ar[0].sys == dsp_sys && atomic_load(&g_ar[0].renders) == 0);
    update_rc = RES_FAIL;
    assert(h_ars_Update(dsp_sys, NULL, 0, NULL, 0, NULL, 0) == RES_FAIL && sdk_updates == 4 && event_clears == 3);
    update_rc = RES_OK;
    update_waits_as_host_work(&g_ar[0], dsp_sys);
    assert(sdk_updates == 5 && event_clears == 4);
    h_ar_Close(handle[0], handle[1]);
    assert(!g_ar[0].handle[0] && !g_ar[0].ev && !g_ar[0].ev_kernel && !rev_find(handle[0]));
    // A DSP open without an event (Balatro): nothing to clear
    assert(!h_ar_Open0(handle, param, work, SDK_WORK) && !g_ar[0].ev && !g_ar[0].ev_kernel);
    assert(h_ars_Update(dsp_sys, NULL, 0, NULL, 0, NULL, 0) == RES_OK && sdk_updates == 6 && event_clears == 4 && !local_clears);
    h_ar_Close(handle[0], handle[1]);
    // An explicit CPU renderer in auto mode (device 1, mode 0): the SDK keeps the game's local event, cleared through nn::os::ClearSystemEvent
    *(int32_t *)(param + P_DEVICE) = 1;
    int d = event_destroys, bnd = event_binds;
    expect_game_event = 1;
    assert(!h_ar_Open(handle, event, param, work, SDK_WORK));
    assert(g_ar[0].ev == (void *)event && !g_ar[0].ev_kernel && event_destroys == d && event_binds == bnd);
    assert(h_ars_Update(dsp_sys, NULL, 0, NULL, 0, NULL, 0) == RES_OK && sdk_updates == 7 && event_clears == 4 && local_clears == 1 && last_cleared == (void *)event);
    h_ar_Close(handle[0], handle[1]);
    assert(!g_ar[0].ev && event_destroys == d);
    // The game's own CPU + manual renderer (device 1, mode 1; nxnative issue #3212): the SDK's work size and the game's parameter, no render thread, the game's event
    // kept as on Horizon, its updates straight to the SDK without catch-up frames, and its renders to the SDK's originals (no host render, no DeviceSink capture)
    *(int32_t *)(param + P_DEVICE) = 1; *(int32_t *)(param + P_MODE) = 1;
    memcpy(saved, param, sizeof param);
    assert(h_ar_WorkSize(param) == SDK_WORK);
    s = starts; j = joins;
    int manual_destroys = event_destroys, manual_binds = event_binds, at = attaches;
    const int updates_before_manual = sdk_updates;
    const int clears_before_manual = local_clears;
    expect_game_event = 1;
    assert(!h_ar_Open(handle, event, param, work, SDK_WORK));
    expect_game_event = 0;
    assert(handle[0] == work && allocations == a && !map_key && !memcmp(param, saved, sizeof param));
    assert(starts == s && !g_ar[0].render_tt && g_ar[0].manual && atomic_load(&g_ar[0].open));
    assert(event_destroys == manual_destroys && event_binds == manual_binds && attaches == at && !rev_find(handle[0]));
    uint8_t manual_impl[0x1100] = {0};   // impl_sys_off reads an add's 12-bit immediate (at most 0xfff): manual_sys stays inside the object
    uint8_t *manual_sys = manual_impl + impl_sys_off();
    for (int i = 0; i < 6; i++) assert(h_ars_Update(manual_sys, NULL, 0, NULL, 0, NULL, 0) == RES_OK);
    assert(sdk_updates == updates_before_manual + 6 && g_ar[0].sys == manual_sys && !atomic_load(&g_ar[0].updates) && !atomic_load(&g_ar[0].renders));
    assert(h_ar_ImplExec(manual_impl) == RES_OK && sdk_impl_execs == 1);
    assert(h_ars_Exec(manual_sys) == RES_OK && sdk_ars_execs == 1);
    assert(!atomic_load(&g_ar[0].renders) && !g_ar[0].sink_logged);
    sdk_work = work; h_ar_Close(handle[0], handle[1]);
    assert(joins == j && !g_ar[0].handle[0] && !g_ar[0].manual && !atomic_load(&g_ar[0].open) && event_destroys == manual_destroys);
    // The game's own renderer beside a host-driven one, neither rendered yet: the game's render binds its own slot, never the host's, and both close cleanly
    assert(!h_ar_Open0(handle, param, work, SDK_WORK));   // slot 0: the game's, no render thread
    *(int32_t *)(param + P_DEVICE) = 0; *(int32_t *)(param + P_MODE) = 0;
    assert(!h_ar_Open0(handle2, param, work2, SDK_WORK));   // slot 1: the host's, with its render thread
    assert(starts == s + 1 && g_ar[0].manual && !g_ar[1].manual && !g_ar[0].sys && !g_ar[1].sys);
    assert(h_ars_Exec(manual_sys) == RES_OK && sdk_ars_execs == 2);
    assert(g_ar[0].sys == manual_sys && !g_ar[1].sys);
    assert(h_ars_Update(manual_sys, NULL, 0, NULL, 0, NULL, 0) == RES_OK && sdk_updates == updates_before_manual + 7);
    assert(!atomic_load(&g_ar[1].renders));
    sdk_work = work; h_ar_Close(handle[0], handle[1]);
    assert(joins == j && !g_ar[0].handle[0] && !g_ar[0].manual && g_ar[1].handle[0] == work2 && atomic_load(&g_ar[1].open));
    sdk_work = work2; join_slot = 1; h_ar_Close(handle2[0], handle2[1]);
    assert(local_clears == clears_before_manual);
    assert(joins == j + 1 && !g_ar[1].handle[0] && allocations == a && !map_key);
    free(work2);
    free(work);
    puts("audren work buffer: Horizon sizing fixtures, both opens, nested open, failures, close lifetime, two renderers at once and the game's own CPU / manual renderer passed");
    return 0;
}
