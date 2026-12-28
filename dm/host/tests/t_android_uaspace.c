// The aligned upload space (dm/gfx/vk_android/vka_uaspace.h): two command buffers on separate command pools, recorded on two threads, make their first aligned
// upload at the same time, and both get upload space on a 256-byte offset (the aligned path), not NULL (the game's unaligned upload). The functions that make a chunk
// are set once before the threads start, as vka_guest.c's gv_up sets them before any command buffer records. Also: unset functions give NULL with no call; idle
// chunks are reused, and those beyond the limit are given back. Also under ThreadSanitizer (t_android_uaspace_tsan, part of make tsan).
#include "test_start_gate.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "../../gfx/vk_android/vka_uaspace.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// A made-up driver: each buffer and memory a new handle, counted; make takes a while, so the two first uploads overlap in it
static atomic_uint_fast64_t next_handle = 0x1000, made, unmade;
static int fake_make(void *ctx, uint64_t sz, uas_chunk *c) {
    (void)ctx; (void)sz; usleep(2000);
    c->buf = atomic_fetch_add(&next_handle, 1); c->mem = atomic_fetch_add(&next_handle, 1); atomic_fetch_add(&made, 1); return 0;
}
static void fake_unmake(void *ctx, uas_chunk *c) { (void)ctx; (void)c; atomic_fetch_add(&unmade, 1); }

// One recording thread: its own command buffer (its own list of chunks, as each cb_pass has), from its own pool; waits for the other, then makes its first upload
typedef struct { uas_pool *p; uas_chunk *own; uint64_t off; uas_chunk *got; test_start_gate *go; } rec;
static void *record(void *a) {
    rec *r = a;
    test_start_wait(r->go);
    uas_chunk *c = uas_get(r->p, &r->own, 4096);   // vka_guest.c ua_copy: the region's bytes, at the next 256-byte offset
    if (c) { r->off = (c->used + 255) & ~(uint64_t)255; c->used = r->off + 4096; }
    r->got = c;
    return NULL;
}

int main(void) {
    uas_fns fns = {fake_make, fake_unmake, NULL};
    // two first uploads on separate pools and threads, the functions set before the threads start: both on the aligned path, each in a chunk of its own
    for (int round = 0; round < 50; round++) {
        uas_pool p = UAS_POOL_INIT; uas_set(&p, &fns);
        test_start_gate go = TEST_START_GATE(2);
        rec a = {&p, NULL, 0, NULL, &go}, b = {&p, NULL, 0, NULL, &go};
        pthread_t ta, tb; pthread_create(&ta, NULL, record, &a); pthread_create(&tb, NULL, record, &b);
        pthread_join(ta, NULL); pthread_join(tb, NULL); test_start_destroy(&go);
        CHECK(a.got && b.got, "round %d: an upload fell back to the unaligned path (%p, %p)", round, (void *)a.got, (void *)b.got);
        if (!a.got || !b.got) break;
        CHECK(a.got != b.got && a.got->buf && b.got->buf && a.got->buf != b.got->buf, "round %d: each buffer its own chunk", round);
        CHECK(a.off % 256 == 0 && b.off % 256 == 0, "round %d: offsets %llu and %llu on 256 bytes", round, (unsigned long long)a.off, (unsigned long long)b.off);
        CHECK(p.live == 2 * (4u << 20) && p.hw == p.live && p.idle == 0, "round %d: two 4 MiB chunks held", round);
        uas_release(&p, &a.own); uas_release(&p, &b.own);
        CHECK(!a.own && !b.own && p.idle == p.live, "round %d: both back on the free list", round);
        uas_unmake(&p, uas_trim(&p, 0));
        CHECK(p.live == 0 && p.idle == 0 && !p.free, "round %d: all given back", round);
    }
    CHECK(atomic_load(&made) == atomic_load(&unmade), "made %llu, given back %llu", (unsigned long long)atomic_load(&made), (unsigned long long)atomic_load(&unmade));

    // functions not set (the driver lacks one, or the word is off): NULL, the upload as the game made it, and nothing made
    { uas_pool p = UAS_POOL_INIT; uas_chunk *own = NULL; uint64_t m = atomic_load(&made);
      uas_fns half = {fake_make, NULL, NULL}; uas_set(&p, &half);
      CHECK(!uas_get(&p, &own, 64) && !own && atomic_load(&made) == m, "not set: NULL, nothing made"); }

    // reuse: a buffer begun again gives its chunk back, and the next upload takes that one (no new chunk); a larger need gets a chunk of its own size
    { uas_pool p = UAS_POOL_INIT; uas_set(&p, &fns); uas_chunk *own = NULL;
      uas_chunk *c = uas_get(&p, &own, 1000); CHECK(c && c->size == 4u << 20, "first chunk 4 MiB");
      CHECK(uas_get(&p, &own, 1000) == c, "fits: the same chunk");
      uint64_t m = atomic_load(&made); uas_release(&p, &own);
      CHECK(uas_get(&p, &own, 1000) == c && atomic_load(&made) == m, "idle chunk reused");
      uas_chunk *big = uas_get(&p, &own, (5u << 20) + 1); CHECK(big && big != c && big->size == 6u << 20, "5 MiB + 1 byte: a 6 MiB chunk");
      uas_release(&p, &own);
      CHECK(p.live == (10u << 20) && p.idle == p.live, "10 MiB held, idle");
      uas_unmake(&p, uas_trim(&p, 4u << 20));   // beyond 4 MiB idle: the largest goes first, then nothing more
      CHECK(p.live == (4u << 20) && p.trims == 1 && p.free == c, "the 6 MiB chunk given back, the 4 MiB one kept");
      uas_unmake(&p, uas_trim(&p, 0)); }
    CHECK(atomic_load(&made) == atomic_load(&unmade), "made %llu, given back %llu", (unsigned long long)atomic_load(&made), (unsigned long long)atomic_load(&unmade));

    if (fails) { printf("t_android_uaspace: %d failures\n", fails); return 1; }
    printf("t_android_uaspace: ok\n");
    return 0;
}
