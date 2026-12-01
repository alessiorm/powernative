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
    puts("font-engine core ownership and finalization passed");
    return 0;
}
