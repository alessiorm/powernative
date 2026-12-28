// Keep a core's font state between calls, then let a waiting peer in when the owner blocks.
#include "../hle.h"
#include <assert.h>
#include <stdatomic.h>
#include "../hle_fontll.c"

static __thread uint64_t thread_id;
__thread int dm_core_excl_held;
void (*dm_core_excl_release)(void);
void *(*dm_fontll_enter)(void *, const char *);
void (*dm_fontll_leave)(void *, int);

static _Atomic int wait_seen, entered;
uint64_t dm_thread_id_self(void) { return thread_id; }
int dm_thread_core_excl_wait(uint64_t owner) { return thread_id == 2 && owner == 1; }
void dm_thread_describe(uint64_t id, char *buf, size_t n) { snprintf(buf, n, "test thread %llu", (unsigned long long)id); }
void dm_thread_native_wait(int entering) { if (entering) atomic_store(&wait_seen, 1); }
void *guest_sym(const char *name) { (void)name; return NULL; }

static void *peer(void *engine) {
    thread_id = 2;
    void *slot = dm_fontll_enter(engine, "SetFont");
    assert(slot);
    atomic_store(&entered, 1);
    dm_fontll_leave(slot, 1);
    return NULL;
}

int main(void) {
    int engine;
    thread_id = 1;
    font_eng_t *slot = dm_fontll_enter(&engine, "SetFont");
    assert(slot && slot->inside == 1);
    dm_fontll_leave(slot, 0);
    assert(slot->owner == 1 && dm_core_excl_held);
    pthread_t worker;
    assert(!pthread_create(&worker, NULL, peer, &engine));
    for (unsigned i = 0; i < 2000 && !atomic_load(&wait_seen); i++) {
        struct timespec delay = {0, 1000000};
        nanosleep(&delay, NULL);
    }
    assert(atomic_load(&wait_seen) && !atomic_load(&entered));
    dm_core_excl_release();
    assert(!pthread_join(worker, NULL));
    assert(atomic_load(&entered) && !slot->self && !dm_core_excl_held);

    // One thread sets up 200 engines without blocking (Kirby and the Forgotten Land's boot has more than 64): it keeps every one of them, then gives all back
    static char row[200];
    thread_id = 5;
    for (int i = 0; i < 200; i++) { font_eng_t *e = dm_fontll_enter(&row[i], "Initialize"); assert(e); dm_fontll_leave(e, 0); }
    int kept_n = 0, own_n = 0;
    for (int i = 0; i < font_eng_n; i++) kept_n += font_eng[i].owner == 5;
    assert(kept_n == 200);
    dm_core_excl_release();
    for (int i = 0; i < font_eng_n; i++) own_n += font_eng[i].owner == 5;
    assert(!own_n);
    // More engines than slots, one after another, none finalized: an engine no thread owns, is in or waits for keeps nothing in its slot
    static char many[4 * FONT_ENG_SLOTS];
    thread_id = 1;
    font_eng_t *kept = dm_fontll_enter(&engine, "SetFont");   // in a call all the while: its slot is never given to another
    assert(kept);
    for (int i = 0; i < 4 * FONT_ENG_SLOTS; i++) {
        thread_id = 3;
        font_eng_t *e = dm_fontll_enter(&many[i], "SetFont");
        assert(e && e != kept && e->self == (void *)&many[i] && e->owner == 3 && e->inside == 1);
        dm_fontll_leave(e, 0);
        assert(dm_fontll_enter(&many[i], "GetAdvance") == (void *)e);   // the same slot between two calls: still the owner's
        dm_fontll_leave(e, 0);
        dm_core_excl_release();   // the thread blocks
        assert(!e->owner);
    }
    assert(kept->self == (void *)&engine && kept->owner == 1 && kept->inside == 1);
    // Every slot in use: refused, as before
    thread_id = 4;
    int held = 0;
    for (int i = 0; i < 4 * FONT_ENG_SLOTS; i++) held += dm_fontll_enter(&many[i], "SetFont") != NULL;
    assert(held == FONT_ENG_SLOTS - 1);
    puts("font-engine core ownership, finalization and slot reuse passed");
    return 0;
}
