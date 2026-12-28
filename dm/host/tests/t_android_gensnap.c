// One coherent settings snapshot for several threads (dm/gfx/vk_android/vka_gensnap.h, vka_fgui.c keys()). Run under ThreadSanitizer (make gensnap-tsan).
// A writer changes three settings together (under the settings' own lock, as vka_ctl.c's env table) and then bumps the generation with release, as vka_ctl.c does; four
// readers read the snapshot all the time. Checked: a reader never sees the three values from two different changes, never a generation with older values than one it
// saw before, the snapshot is built once per generation at most (and logged once), and each reader ends on the last change.
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include "../../gfx/vk_android/vka_gensnap.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { atomic_fetch_add(&nfail, 1); printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static _Atomic int nfail;

enum { CHANGES = 20000, READERS = 4 };
static pthread_mutex_t env_mu = PTHREAD_MUTEX_INITIALIZER;   // the settings themselves (vka_ctl.c keeps its table under a lock)
static int env_a, env_b, env_c;
static _Atomic uint32_t env_gen = 1;
static _Atomic int builds, logged;

typedef struct { uint32_t gen; int a, b, c; } snap;
static void build(snap *n, const snap *was) {
    pthread_mutex_lock(&env_mu); n->a = env_a; n->b = env_b; n->c = env_c; pthread_mutex_unlock(&env_mu);
    atomic_fetch_add(&builds, 1);
    if (n->a != was->a) atomic_fetch_add(&logged, 1);   // (the one log line of a change)
}
VKA_GENSNAP(keys, snap, build, env_gen)

static void *writer(void *arg) {
    (void)arg;
    for (int i = 1; i <= CHANGES; i++) {
        pthread_mutex_lock(&env_mu); env_a = i; env_b = 2 * i; env_c = 3 * i; pthread_mutex_unlock(&env_mu);
        atomic_fetch_add_explicit(&env_gen, 1, memory_order_release);
    }
    return NULL;
}
static void *reader(void *arg) {
    int last = 0; uint32_t lastgen = 0; long reads = 0;
    for (;;) {
        const snap *K = keys(); reads++;
        CHECK(K->b == 2 * K->a && K->c == 3 * K->a, "a mixed snapshot: %d %d %d", K->a, K->b, K->c);
        CHECK(K->a >= last && K->gen >= lastgen, "went back: %d after %d (generation %u after %u)", K->a, last, K->gen, lastgen);
        last = K->a; lastgen = K->gen;
        if (last == CHANGES && K->gen == atomic_load(&env_gen)) break;
    }
    *(long *)arg = reads;
    return NULL;
}

int main(void) {
    pthread_t w, r[READERS]; long reads[READERS];
    for (int i = 0; i < READERS; i++) pthread_create(&r[i], NULL, reader, &reads[i]);
    pthread_create(&w, NULL, writer, NULL);
    pthread_join(w, NULL);
    for (int i = 0; i < READERS; i++) pthread_join(r[i], NULL);
    int b = atomic_load(&builds), l = atomic_load(&logged);
    printf("gensnap: %d changes, %d builds, %d logged, reads %ld %ld %ld %ld\n", CHANGES, b, l, reads[0], reads[1], reads[2], reads[3]);
    CHECK(b <= CHANGES + 1 && l <= b && l >= 1, "builds %d (generations %d), logged %d", b, CHANGES + 1, l);
    const snap *K = keys();
    CHECK(K->a == CHANGES && K->gen == atomic_load(&env_gen), "the main thread's snapshot is not the last: %d gen %u", K->a, K->gen);
    fails = atomic_load(&nfail);
    printf("== t_android_gensnap: %d failed ==\n", fails);
    return fails != 0;
}
