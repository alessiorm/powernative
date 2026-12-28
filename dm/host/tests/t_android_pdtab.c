// The pipeline dedup table (dm/gfx/vk_android/vka_pdtab.h), with made-up keys, handles and a made-up driver: concurrent identical creates (one driver pipeline
// kept, the others given back), reference-counted destruction (the driver's destroy once, at the last reference), module and layout handle reuse (a destroyed
// handle that comes back finds no old entry), and the work of a module's or layout's destroy (only the entries that name it are looked at).
// Also under ThreadSanitizer (t_android_pdtab_tsan, part of make tsan).
#include "test_start_gate.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "../../gfx/vk_android/vka_pdtab.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// The made-up driver: each pipeline a new handle (or a given one, to make the driver hand a value out again); made and given back counted
static atomic_uint_fast64_t next_pipe = 0x100000, made, unmade, reuse_value;
static int slow;
static int fake_make(void *ctx, uint64_t *p) {
    (void)ctx; if (slow) usleep(1000);
    uint64_t v = atomic_exchange(&reuse_value, 0); *p = v ? v : atomic_fetch_add(&next_pipe, 1); atomic_fetch_add(&made, 1); return 0;
}
static int fail_make(void *ctx, uint64_t *p) { (void)ctx; *p = 0; return -3; }
static void fake_unmake(void *ctx, uint64_t p) { (void)ctx; (void)p; atomic_fetch_add(&unmade, 1); }

// A key as vka_guest.c pd_key writes it: the handles it names are part of its bytes
typedef struct { uint64_t vmod, fmod, layout, state; } key;
static uint64_t key_hash(const key *k) { return pdt_mix(pdt_mix(k->vmod ^ pdt_mix(k->fmod)) ^ pdt_mix(k->layout + k->state)); }
static int create(pdt *t, key k, uint64_t *out) {
    pdt_names nm = {k.layout, {k.vmod, k.fmod}, 2}; int res;
    return pdt_create(t, key_hash(&k), (const uint8_t *)&k, sizeof k, &nm, fake_make, fake_unmake, NULL, out, &res);
}
static uint64_t indexed(const pdt *t, int kind) { return t->by[kind].n - t->by[kind].dead; }   // handles with entries

typedef struct { pdt *t; key k; uint64_t out; int st; test_start_gate *go; } rec;
static void *thr(void *a) { rec *r = a; test_start_wait(r->go); r->st = create(r->t, r->k, &r->out); return NULL; }

int main(void) {
    // concurrent identical creates: 8 threads, one key, all miss at once (the driver is slow); one entry, one driver pipeline kept, the others given back
    slow = 1;
    for (int round = 0; round < 20; round++) {
        pdt t; CHECK(!pdt_init(&t), "init");
        enum { N = 8 }; rec r[N]; pthread_t th[N]; test_start_gate go = TEST_START_GATE(N);
        uint64_t m0 = atomic_load(&made), u0 = atomic_load(&unmade);
        for (int i = 0; i < N; i++) { r[i] = (rec){&t, {0x10, 0x20, 0x30, 7}, 0, -1, &go}; pthread_create(&th[i], NULL, thr, &r[i]); }
        for (int i = 0; i < N; i++) pthread_join(th[i], NULL);
        test_start_destroy(&go);
        int news = 0, races = 0, hits = 0;
        for (int i = 0; i < N; i++) { news += r[i].st == PDT_NEW; races += r[i].st == PDT_RACE; hits += r[i].st == PDT_HIT;
                                      CHECK(r[i].out == r[0].out, "round %d: thread %d got %#llx, thread 0 %#llx", round, i, (unsigned long long)r[i].out, (unsigned long long)r[0].out); }
        CHECK(news == 1 && news + races + hits == N, "round %d: %d new, %d races, %d hits", round, news, races, hits);
        CHECK(atomic_load(&made) - m0 == (uint64_t)(news + races) && atomic_load(&unmade) - u0 == (uint64_t)races, "round %d: each race's own pipeline given back", round);
        CHECK(t.n == 1 && t.live == 1, "round %d: one entry, one pipeline held", round);
        // reference-counted destruction: the game destroys it once per create; the driver's destroy at the last one only
        for (int i = 0; i < N; i++) { int rel = pdt_release(&t, r[0].out); CHECK(rel == (i == N - 1), "round %d: release %d gave %d", round, i, rel); }
        CHECK(t.n == 0 && t.live == 0 && !indexed(&t, PDT_MOD) && !indexed(&t, PDT_LAYOUT), "round %d: table empty", round);
        CHECK(pdt_release(&t, r[0].out) == -1, "round %d: a destroyed pipeline is no longer the table's", round);
        free(t.tab); pdt_map_free(&t.refs); pdt_map_free(&t.by[0]); pdt_map_free(&t.by[1]);
    }
    slow = 0;

    pdt t; CHECK(!pdt_init(&t), "init");
    key a = {0x10, 0x20, 0x30, 1};
    // reference counts: three creates of one key, one driver pipeline; destroyed at the third release; the next create makes a new one
    { uint64_t p1, p2, p3; CHECK(create(&t, a, &p1) == PDT_NEW && create(&t, a, &p2) == PDT_HIT && create(&t, a, &p3) == PDT_HIT && p1 == p2 && p2 == p3, "three creates, one pipeline");
      CHECK(pdt_release(&t, p1) == 0 && pdt_release(&t, p1) == 0 && pdt_release(&t, p1) == 1, "the driver's destroy at the last reference");
      uint64_t p4; CHECK(create(&t, a, &p4) == PDT_NEW && p4 != p1, "after the last reference: made again");
      CHECK(pdt_release(&t, p4) == 1, "released"); }
    CHECK(pdt_release(&t, 0xdead) == -1, "a pipeline not made through the table: the driver's destroy");
    { uint64_t p; int res; pdt_names nm = {a.layout, {a.vmod, a.fmod}, 2};
      CHECK(pdt_create(&t, key_hash(&a), (const uint8_t *)&a, sizeof a, &nm, fail_make, fake_unmake, NULL, &p, &res) == PDT_FAIL && res == -3 && t.n == 0, "the driver's error, nothing kept"); }

    // module handle reuse: the game destroys module 0x10 while it still holds a pipeline made with it; the driver gives 0x10 to a new module; the same key bytes
    // must make a new pipeline, not get the old one back
    { uint64_t p1, p2, p3;
      CHECK(create(&t, a, &p1) == PDT_NEW, "made");
      CHECK(pdt_drop(&t, 0x10, PDT_MOD) == 1 && t.n == 0 && t.live == 1, "module 0x10 destroyed: its entry leaves the lookup, the pipeline stays held");
      CHECK(create(&t, a, &p2) == PDT_NEW && p2 != p1, "module 0x10 again (another module): a new pipeline, not %#llx", (unsigned long long)p1);
      CHECK(pdt_release(&t, p1) == 1, "the old pipeline: the driver's destroy at its last reference");
      CHECK(create(&t, a, &p3) == PDT_HIT && p3 == p2, "the new entry is untouched by the old pipeline's destroy");
      CHECK(pdt_release(&t, p2) == 0 && pdt_release(&t, p2) == 1 && t.n == 0, "released"); }
    // layout handle reuse, the same way
    { uint64_t p1, p2;
      CHECK(create(&t, a, &p1) == PDT_NEW && pdt_drop(&t, 0x30, PDT_LAYOUT) == 1, "layout 0x30 destroyed: its entry leaves the lookup");
      CHECK(create(&t, a, &p2) == PDT_NEW && p2 != p1, "layout 0x30 again: a new pipeline");
      CHECK(pdt_release(&t, p1) == 1 && pdt_release(&t, p2) == 1 && t.n == 0 && t.live == 0, "released"); }
    // pipeline handle reuse: the driver gives a destroyed pipeline's value to the next pipeline it makes; the table holds it as a new one
    { uint64_t p1, p2; key b = {0x11, 0x20, 0x30, 2};
      CHECK(create(&t, a, &p1) == PDT_NEW && pdt_release(&t, p1) == 1, "made and destroyed");
      atomic_store(&reuse_value, p1);
      CHECK(create(&t, b, &p2) == PDT_NEW && p2 == p1, "the driver hands %#llx out again", (unsigned long long)p1);
      uint64_t p3; CHECK(create(&t, a, &p3) == PDT_NEW && p3 != p1, "the first key finds no entry");
      CHECK(pdt_release(&t, p2) == 1 && pdt_release(&t, p3) == 1 && t.n == 0, "released"); }
    // a module and a layout with the same value: each kind its own index
    { uint64_t p1; key c = {0x55, 0x20, 0x66, 3}, d = {0x66, 0x20, 0x55, 4}; uint64_t p2;
      CHECK(create(&t, c, &p1) == PDT_NEW && create(&t, d, &p2) == PDT_NEW, "made");
      CHECK(pdt_drop(&t, 0x55, PDT_MOD) == 1, "module 0x55: the entry whose layout is 0x55 stays");
      uint64_t q; CHECK(create(&t, d, &q) == PDT_HIT && q == p2, "still there");
      CHECK(pdt_release(&t, p1) == 1 && pdt_release(&t, p2) == 0 && pdt_release(&t, p2) == 1, "released"); }
    // one module in two stages: one link; its destroy drops the entry once
    { key e = {0x77, 0x77, 0x30, 5}; uint64_t p;
      CHECK(create(&t, e, &p) == PDT_NEW && pdt_drop(&t, 0x77, PDT_MOD) == 1 && indexed(&t, PDT_MOD) == 0 && indexed(&t, PDT_LAYOUT) == 0, "one link per handle");
      CHECK(pdt_release(&t, p) == 1, "released"); }

    // the work of a destroy: with 1000 other entries, a module named by none looks at none, a module named by three looks at three, a shared one at all it names
    { uint64_t pipes[1000], q[3];
      for (int i = 0; i < 1000; i++) { key k = {0x1000 + i, 0x20, 0x30, 6}; CHECK(create(&t, k, &pipes[i]) == PDT_NEW, "made %d", i); }
      uint64_t l0 = t.looked; CHECK(pdt_drop(&t, 0x999999, PDT_MOD) == 0 && t.looked == l0, "an unknown module: no entry looked at");
      CHECK(pdt_drop(&t, 0x999999, PDT_LAYOUT) == 0 && t.looked == l0, "an unknown layout: no entry looked at");
      for (int i = 0; i < 3; i++) { key k = {0x9000, 0x21 + i, 0x30, 6}; CHECK(create(&t, k, &q[i]) == PDT_NEW, "made"); }
      l0 = t.looked; CHECK(pdt_drop(&t, 0x9000, PDT_MOD) == 3 && t.looked - l0 == 3, "a module named by three: three looked at (%llu)", (unsigned long long)(t.looked - l0));
      CHECK(t.n == 1000, "the others stay");
      l0 = t.looked; CHECK(pdt_drop(&t, 0x20, PDT_MOD) == 1000 && t.looked - l0 == 1000 && t.n == 0, "the shared fragment module: its 1000 entries");
      CHECK(indexed(&t, PDT_MOD) == 0 && indexed(&t, PDT_LAYOUT) == 0, "no index left");
      for (int i = 0; i < 1000; i++) CHECK(pdt_release(&t, pipes[i]) == 1, "held %d: destroyed at its last reference", i);
      for (int i = 0; i < 3; i++) CHECK(pdt_release(&t, q[i]) == 1, "released");
      CHECK(t.live == 0, "nothing held"); }
    // the device's destroy: every entry out of the lookup; their pipelines still counted until the game destroys them
    { uint64_t p1, p2; key k1 = {0x1, 0x2, 0x3, 8}, k2 = {0x4, 0x2, 0x3, 8};
      CHECK(create(&t, k1, &p1) == PDT_NEW && create(&t, k2, &p2) == PDT_NEW && pdt_drop_all(&t) == 2 && t.n == 0 && !indexed(&t, PDT_MOD) && !indexed(&t, PDT_LAYOUT), "all dropped");
      CHECK(pdt_release(&t, p1) == 1 && pdt_release(&t, p2) == 1 && t.live == 0, "released"); }
    free(t.tab); pdt_map_free(&t.refs); pdt_map_free(&t.by[0]); pdt_map_free(&t.by[1]);

    if (fails) { printf("t_android_pdtab: %d failures\n", fails); return 1; }
    printf("t_android_pdtab: ok\n");
    return 0;
}
