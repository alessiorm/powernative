// Large memory pools placed by parts (dm/gfx/vk_android/vka_place.h): which pools are placed by parts, and the part an ask places: the granules it touches, counted from
// the pool's start and clipped to it; an ask over the whole pool (or outside it) places the whole pool. Joining parts: the run of segments an ask across parts lies in
// (vkp_join), and a model of placing by parts with joins (vka_mem.c mtl_pool_need, cover, vka_mem_join_due) in which every ask, straddling ones included, ends in one segment
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../gfx/vk_android/vka_place.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define MIB (1ull << 20)


// The model: the pool's segments as vka_mem.c's table holds them (sorted, disjoint), placed as cover does (each gap in the part a segment of its own) and joined as
// vka_mem_join_due does (the run vkp_join names becomes one segment)
typedef struct { uint64_t lo, hi; } seg;
enum { MAXSEG = 4096 };
static seg g_s[MAXSEG]; static int g_n;
static void ins(uint64_t lo, uint64_t hi) {
    int i = 0; while (i < g_n && g_s[i].lo < lo) i++;
    memmove(&g_s[i + 1], &g_s[i], (size_t)(g_n - i) * sizeof *g_s); g_s[i] = (seg){lo, hi}; g_n++;
}
static void cover(uint64_t lo, uint64_t hi) {
    for (uint64_t a = lo; a < hi;) {
        int k = -1; for (int i = 0; i < g_n; i++) if (g_s[i].lo <= a && a < g_s[i].hi) k = i;
        if (k >= 0) { a = g_s[k].hi; continue; }
        uint64_t e = hi; for (int i = 0; i < g_n; i++) if (g_s[i].lo > a && g_s[i].lo < e) e = g_s[i].lo;
        ins(a, e); a = e;
    }
}
static void joinrun(int k0, int k1) { g_s[k0].hi = g_s[k1].hi; memmove(&g_s[k0 + 1], &g_s[k1 + 1], (size_t)(g_n - k1 - 1) * sizeof *g_s); g_n -= k1 - k0; }
static uint64_t rnd(uint64_t *x) { *x ^= *x << 13; *x ^= *x >> 7; *x ^= *x << 17; return *x; }
// One ask as mtl_pool_need and the next submission's join handle it; returns the segments the ask lay across before the join (1: none)
static int ask(uint64_t mem, uint64_t size, uint64_t a, uint64_t e, uint64_t G, int join_on) {
    uint64_t sa = a > mem ? a : mem, se = e < mem + size ? e : mem + size, lo, hi; int k0, k1;
    if (vkp_join(g_s, sizeof *g_s, g_n, sa, se, &k0, &k1) == 1) return 1;   // placed already, in one piece
    if (!vkp_part(mem, size, a, e, G, &lo, &hi)) return 0;
    cover(lo, hi);
    int c = vkp_join(g_s, sizeof *g_s, g_n, sa, se, &k0, &k1);
    if (c > 1 && join_on) joinrun(k0, k1);
    return c;
}

// The registry as vka_mem.c's pool_ent holds it (start and size first, then what the address rule reads) and the lookup of vka_mem.c mtl_pool_by_parts over it
typedef struct { uint64_t mem, size; int lazy, part, noted; } preg;
static int by_parts(preg *r, int n, uint64_t mem, uint64_t size, int *first) {
    int k = vkp_addr_pick(r, sizeof *r, n, mem, size), f = 0, s = 0;
    if (k >= 0) s = vkp_addr_skip(1, r[k].lazy, r[k].part, &r[k].noted, &f);
    if (first) *first = f;
    return s;
}

static void test_batch(void) {
    vkp_request q = {7, 10, 20, "head"};
    vkp_request pending[] = {
        {7, 30, 40, "tail"}, {7, 20, 30, "bridge"}, {7, 5, 12, "overlap"},
        {7, 41, 50, "gap"}, {8, 10, 20, "other pool"}, {7, 13, 17, "contained"},
    };
    vkp_request b = vkp_batch(q, pending, 6, 35);
    CHECK(b.a == 5 && b.e == 40, "out-of-order touching requests and overlaps");
    b = vkp_batch(q, pending, 6, 20);
    CHECK(b.a == 10 && b.e == 30, "stop at the allocation limit");
    CHECK(vkp_retire(pending, 6, 7, 10, 30) == 4, "only covered requests retired");
    CHECK(pending[0].a == 30 && pending[1].a == 5 && pending[2].a == 41 && pending[3].id == 8,
          "partial ranges and other pools keep their requests");

    // A join at the start of an unsorted owner list used to compact the
    // same storage again using the old count, duplicating the last part.
    uintptr_t bases[] = {10, 20, 50, 40};
    int n = 4;
    CHECK(vkp_replace(bases, &n, 10, 30) && n == 3 && bases[0] == 50 && bases[1] == 40 && bases[2] == 10,
          "each unaffected segment retained exactly once");
    CHECK(!vkp_replace(bases, &n, 20, 40) && n == 3, "the next segment starts at the exclusive end");
    CHECK(vkp_replace(bases, &n, 0, 40) && n == 3 && bases[2] == 0, "another pool held only a later part");
    CHECK(vkp_replace(bases, &n, 0, 60) && n == 1 && bases[0] == 0, "all parts now share a reference");
}

int main(void) {
    test_batch();
    const uint64_t G = 64 * MIB, MIN = 1024 * MIB;
    // which pools
    CHECK(vkp_by_parts(0xdac00000ull, MIN, G), "Pokopia's 3.4 GiB pool is placed by parts");
    CHECK(!vkp_by_parts(0x14c00000ull, MIN, G), "a 332 MiB pool is placed whole");
    CHECK(!vkp_by_parts(0xdac00000ull, 0, G), "part minimum 0: whole");
    CHECK(!vkp_by_parts(96 * MIB, 64 * MIB, G), "less than two granules: whole");
    CHECK(vkp_by_parts(128 * MIB, 64 * MIB, G), "two granules: by parts");

    // the part: Pokopia's first ask, a buffer 0x25c0000 into the pool (the granule it lies in)
    uint64_t mem = 0x41479fb000ull, size = 0xdac00000ull, lo = 0, hi = 0;
    CHECK(vkp_part(mem, size, mem + 0x25c0000, mem + 0x25c0000 + 0x10000, G, &lo, &hi) && lo == mem && hi == mem + G, "first granule: %#llx-%#llx", (unsigned long long)lo, (unsigned long long)hi);
    // an ask across a granule's end takes both granules
    CHECK(vkp_part(mem, size, mem + G - 4096, mem + G + 4096, G, &lo, &hi) && lo == mem && hi == mem + 2 * G, "two granules");
    // an ask that ends on a granule's end takes no more
    CHECK(vkp_part(mem, size, mem + G, mem + 2 * G, G, &lo, &hi) && lo == mem + G && hi == mem + 2 * G, "exactly one granule");
    // the last granule is short (3,500 MiB = 54 granules + 44 MiB): clipped to the pool
    CHECK(vkp_part(mem, size, mem + size - 4096, mem + size, G, &lo, &hi) && lo == mem + 54 * G && hi == mem + size, "last, short granule: %#llx-%#llx", (unsigned long long)lo, (unsigned long long)hi);
    // an ask past the pool's end is clipped to it
    CHECK(vkp_part(mem, size, mem + size - 4096, mem + size + G, G, &lo, &hi) && lo == mem + 54 * G && hi == mem + size, "past the end: clipped");
    // an ask that starts before the pool is clipped to its start
    CHECK(vkp_part(mem, size, mem - 4096, mem + 4096, G, &lo, &hi) && lo == mem && hi == mem + G, "before the start: clipped");
    // whole-pool asks (nvnMemoryPoolGetBufferAddress) and asks outside: 0, the whole pool
    CHECK(!vkp_part(mem, size, mem, mem + size, G, &lo, &hi), "the pool's own range: whole");
    CHECK(!vkp_part(mem, size, mem - G, mem + size + G, G, &lo, &hi), "more than the pool: whole");
    CHECK(!vkp_part(mem, size, mem + size, mem + size + 4096, G, &lo, &hi), "after the pool: not a part");
    CHECK(!vkp_part(mem, size, mem - 8192, mem, G, &lo, &hi), "before the pool: not a part");
    CHECK(!vkp_part(mem, size, mem + 4096, mem + 4096, G, &lo, &hi), "empty ask: not a part");
    // a pool of two granules: an ask over both is the whole pool
    CHECK(!vkp_part(mem, 2 * G, mem + 4096, mem + 2 * G - 4096, G, &lo, &hi), "both granules of a two-granule pool: whole");
    // an ask near the top of the address space does not wrap
    uint64_t top = 0xffffffffffff0000ull - 4 * G;
    CHECK(vkp_part(top, 4 * G, top + 3 * G + 4096, top + 4 * G, G, &lo, &hi) && lo == top + 3 * G && hi == top + 4 * G, "near the top");

    // vkp_join: the run of segments that holds a range
    { seg t[] = {{0x1000, 0x2000}, {0x2000, 0x3000}, {0x3000, 0x5000}, {0x6000, 0x7000}}; int k0 = -1, k1 = -1;
      CHECK(vkp_join(t, sizeof *t, 4, 0x1100, 0x1200, &k0, &k1) == 1 && k0 == 0 && k1 == 0, "inside one segment");
      CHECK(vkp_join(t, sizeof *t, 4, 0x1000, 0x2000, &k0, &k1) == 1 && k0 == 0, "a whole segment, to its end");
      CHECK(vkp_join(t, sizeof *t, 4, 0x1f00, 0x2100, &k0, &k1) == 2 && k0 == 0 && k1 == 1, "across two segments that touch");
      CHECK(vkp_join(t, sizeof *t, 4, 0x1f00, 0x4000, &k0, &k1) == 3 && k0 == 0 && k1 == 2, "across three");
      CHECK(vkp_join(t, sizeof *t, 4, 0x4f00, 0x6100, &k0, &k1) == 0, "across a gap: not all placed");
      CHECK(vkp_join(t, sizeof *t, 4, 0x0f00, 0x1100, &k0, &k1) == 0, "starting before the first segment");
      CHECK(vkp_join(t, sizeof *t, 4, 0x6f00, 0x7100, &k0, &k1) == 0, "past the last segment's end");
      CHECK(vkp_join(t, sizeof *t, 4, 0x5000, 0x5100, &k0, &k1) == 0, "in the gap");
      CHECK(vkp_join(t, sizeof *t, 4, 0x1100, 0x1100, &k0, &k1) == 0, "empty range");
      CHECK(vkp_join(t, sizeof *t, 0, 0x1100, 0x1200, &k0, &k1) == 0, "no segments");
      struct { uint64_t lo, hi; void *mem, *buf; int refs; } w[] = {{0x1000, 0x2000, 0, 0, 1}, {0x2000, 0x3000, 0, 0, 1}};   // a stride of vka_mem.c's seg_t's kind
      CHECK(vkp_join(w, sizeof *w, 2, 0x1800, 0x2800, &k0, &k1) == 2 && k0 == 0 && k1 == 1, "a wider stride"); }

    // Pokopia's straddle (v0.2.6 log, 16 MiB granules): a part placed earlier, then a buffer from its last granule into the next one
    { const uint64_t g = 16 * MIB; uint64_t pm = 0x41479fb000ull, ps = 0xdac00000ull, b = 0x41a99dab00ull, bl = 0x20a60; g_n = 0;
      uint64_t gi = (b - pm) / g; CHECK(b + bl > pm + (gi + 1) * g, "the buffer crosses a granule's end");
      CHECK(ask(pm, ps, b - 0x100000, b - 0xff000, g, 1) == 1 && g_n == 1, "the first part: its granule");
      int c = ask(pm, ps, b, b + bl, g, 0); int k0, k1;
      CHECK(c == 2 && g_n == 2, "without joins the buffer lies across two segments (%d, %d segments)", c, g_n);
      CHECK(vkp_join(g_s, sizeof *g_s, g_n, b, b + bl, &k0, &k1) == 2, "a lookup over it needs two");
      g_n = 0; ask(pm, ps, b - 0x100000, b - 0xff000, g, 1);
      CHECK(ask(pm, ps, b, b + bl, g, 1) == 2 && g_n == 1 && vkp_join(g_s, sizeof *g_s, g_n, b, b + bl, &k0, &k1) == 1, "joined: one segment holds it");
      CHECK(g_s[0].lo == pm + gi * g && g_s[0].hi == pm + (gi + 2) * g, "the joined segment is the two granules");
      // both parts placed by two other asks first, then a buffer over both: nothing to place (mtl_pool_need's join_placed), still joined
      g_n = 0; uint64_t edge = pm + (gi + 1) * g;
      ask(pm, ps, edge - 0x2000, edge - 0x1000, g, 1); ask(pm, ps, edge + 0x1000, edge + 0x2000, g, 1);
      CHECK(g_n == 2, "two parts from two asks");
      CHECK(ask(pm, ps, edge - 0x800, edge + 0x800, g, 1) == 2 && g_n == 1 && vkp_join(g_s, sizeof *g_s, g_n, edge - 0x800, edge + 0x800, &k0, &k1) == 1, "a buffer over two parts placed earlier: joined"); }

    // The model over many asks (buffers of 256 B to 48 MiB anywhere in a 3.4 GiB pool of 16 MiB granules): every ask lies in one segment once its submission begins,
    // the segments stay sorted, disjoint and granule-aligned, and they cover exactly the granules an ask touched
    { const uint64_t g = 16 * MIB, pm = 0x41479fb000ull, ps = 0xdac00000ull; const uint64_t ng = (ps + g - 1) / g;
      static uint8_t touched[256]; uint64_t x = 0x9e3779b97f4a7c15ull; int nstraddle = 0, nask = 0, bad = 0;
      static uint64_t as[400], es[400];
      g_n = 0; memset(touched, 0, sizeof touched);
      for (int i = 0; i < 400; i++) {
          uint64_t len = (rnd(&x) % 32 == 0) ? 1 + rnd(&x) % (48 * MIB) : 256 + rnd(&x) % (512 * 1024), off = rnd(&x) % ps;
          if (off + len > ps) len = ps - off;
          uint64_t a = pm + off, e = a + len; as[nask] = a; es[nask++] = e;
          for (uint64_t k = off / g; k <= (off + len - 1) / g; k++) touched[k] = 1;
          if (ask(pm, ps, a, e, g, 1) > 1) nstraddle++;
          int k0, k1; if (vkp_join(g_s, sizeof *g_s, g_n, a, e, &k0, &k1) != 1) bad++;
      }
      CHECK(!bad, "%d asks not in one segment after their join", bad);
      CHECK(nstraddle > 0, "the model met straddles (%d)", nstraddle);
      int k0, k1; bad = 0; for (int i = 0; i < nask; i++) if (vkp_join(g_s, sizeof *g_s, g_n, as[i], es[i], &k0, &k1) != 1) bad++;
      CHECK(!bad, "%d earlier asks no longer in one segment at the end", bad);
      uint64_t cov = 0; for (int i = 0; i < g_n; i++) {
          CHECK(g_s[i].lo < g_s[i].hi && (i == 0 || g_s[i - 1].hi <= g_s[i].lo), "segment %d sorted and disjoint", i);
          CHECK((g_s[i].lo - pm) % g == 0 && ((g_s[i].hi - pm) % g == 0 || g_s[i].hi == pm + ps), "segment %d granule-aligned", i);
          cov += g_s[i].hi - g_s[i].lo; }
      uint64_t want = 0; for (uint64_t k = 0; k < ng; k++) if (touched[k]) want += (k + 1) * g <= ps ? g : ps - k * g;
      CHECK(cov < ps, "part of the pool stays not placed (%llu MiB placed)", (unsigned long long)(cov / MIB));
      CHECK(cov == want, "placed %llu MiB, the granules touched %llu MiB", (unsigned long long)(cov / MIB), (unsigned long long)(want / MIB));
      printf("t_android_place: model: %d asks, %d across parts, all joined; %d segments, %llu MiB placed\n", nask, nstraddle, g_n, (unsigned long long)(cov / MIB)); }

    // Asks that place without a join (vka_mem.c mtl_pool_place: a texture's storage). Kirby and the Forgotten Land's 1.4 GiB pool in 16 MiB
    // granules, textures of 172 KiB to 1.3 MiB laid out end to end: with joins, every texture across a segment's end joins the whole segments, so one segment keeps growing
    // (352 MiB on the Thor, then refused past DM_VK_PLACE_JOIN_MB); placed only, the segments stay one granule each; a command across a granule's end then joins two granules
    { const uint64_t g = 16 * MIB, pm = 0x40377ec000ull, ps = 0x5aa00000ull; uint64_t x = 0x2545f4914f6cdd1dull, a = pm + 0x1000, big = 0;
      static uint64_t as[2048], es[2048]; int n = 0;
      while (n < 2048) { uint64_t len = 0x2b400 + rnd(&x) % 0x12aa00; if (a + len > pm + 512 * MIB) break; as[n] = a; es[n++] = a + len; a += len; }
      g_n = 0; for (int i = 0; i < n; i++) ask(pm, ps, as[i], es[i], g, 1);
      for (int i = 0; i < g_n; i++) if (g_s[i].hi - g_s[i].lo > big) big = g_s[i].hi - g_s[i].lo;
      CHECK(big > 256 * MIB, "joined for textures, a segment grows past the join cap (%llu MiB)", (unsigned long long)(big / MIB));
      g_n = 0; big = 0; for (int i = 0; i < n; i++) ask(pm, ps, as[i], es[i], g, 0);
      for (int i = 0; i < g_n; i++) if (g_s[i].hi - g_s[i].lo > big) big = g_s[i].hi - g_s[i].lo;
      CHECK(big == g, "placed only, every segment is one granule (largest %llu MiB)", (unsigned long long)(big / MIB));
      int k0, k1, across = 0; for (int i = 0; i < n; i++) if (vkp_join(g_s, sizeof *g_s, g_n, as[i], es[i], &k0, &k1) > 1) { across = i; break; }
      CHECK(across, "some texture lies across two granules");
      CHECK(ask(pm, ps, as[across], es[across], g, 1) == 2 && vkp_join(g_s, sizeof *g_s, g_n, as[across], es[across], &k0, &k1) == 1 && g_s[k0].hi - g_s[k0].lo == 2 * g,
            "a command over it joins just its two granules");
      printf("t_android_place: textures placed only: %d textures, %d segments, the largest %llu MiB\n", n, g_n, (unsigned long long)(big / MIB)); }

    // the record of an ask with nothing left to do (vka_mem.c t_neg, vkp_neg_hit). A texture across two parts is placed without a join
    // (mtl_pool_place) and recorded; the same range asked for with a join (the texture is linear, or the game takes its address) must not be answered from that record,
    // or its two parts are never joined. A joining ask's record answers both kinds; another generation or a range outside the record answers none
    { const uint64_t a = 0x4037fe0000ull, e = a + 0x40000;
      CHECK(vkp_neg_hit(7, a, e, 0, 7, a, e, 0), "placed, then placed again: answered");
      CHECK(!vkp_neg_hit(7, a, e, 0, 7, a, e, 1), "placed, then a joining ask of the same range: not answered");
      CHECK(!vkp_neg_hit(7, a, e, 0, 7, a + 0x1000, e - 0x1000, 1), "placed, then a joining ask inside it: not answered");
      CHECK(vkp_neg_hit(7, a, e, 1, 7, a, e, 1) && vkp_neg_hit(7, a, e, 1, 7, a, e, 0), "joined: answers both kinds");
      CHECK(!vkp_neg_hit(7, a, e, 1, 8, a, e, 1), "another generation: not answered");
      CHECK(!vkp_neg_hit(7, a, e, 1, 7, a, e + 1, 0) && !vkp_neg_hit(7, a, e, 1, 7, a - 1, e, 0), "a range past the record: not answered"); }

    // The pool's own address under the address rule (vka_place.h vkp_addr_skip; hle_nvn.c nvnMemoryPoolGetBufferAddress, vka_mem.c mtl_pool_by_parts): a pool placed
    // by parts is not placed for it, so nothing is placed until a buffer or texture ask places its part; a pool placed whole (or the rule off) is placed whole by it as
    // before; the first ask of each pool says so once
    { const uint64_t G = 16 * MIB, mem = 0x5000000000ull, size = 512 * MIB, small = 24 * MIB; int noted = 0, noted2 = 0, first = 0, firsts = 0;
      int part = vkp_by_parts(size, 32 * MIB, G), part2 = vkp_by_parts(small, 32 * MIB, G);
      CHECK(part && !part2, "a 512 MiB pool by parts from 32 MiB, a 24 MiB one whole");
      g_n = 0;
      for (int k = 0; k < 3; k++) {   // the game asks for the address three times
          if (vkp_addr_skip(1, 1, part, &noted, &first)) { firsts += first; continue; }
          cover(mem, mem + size);
      }
      CHECK(g_n == 0 && firsts == 1 && noted, "by parts: 0 bytes placed for the address, one first ask (%d segments, %d firsts)", g_n, firsts);
      uint64_t lo, hi;
      CHECK(vkp_part(mem, size, mem + 100 * MIB, mem + 100 * MIB + 4096, G, &lo, &hi) && hi - lo == G, "a buffer in it then places one 16 MiB part");
      cover(lo, hi);
      CHECK(g_n == 1 && g_s[0].lo == mem + 96 * MIB && g_s[0].hi == mem + 112 * MIB, "only that part is placed");
      CHECK(vkp_addr_skip(1, 1, part, &noted, &first) && !first, "the address again after a part: still not placed, no second first");
      CHECK(!vkp_addr_skip(1, 1, part2, &noted2, &first) && !first && !noted2, "a pool placed whole: placed for its address as before");
      int n3 = 0, asks = 0;
      for (int k = 0; k < 2; k++) if (!vkp_addr_skip(1, 1, part2, &n3, &first)) { asks++; cover(0x6000000000ull, 0x6000000000ull + small); }
      CHECK(asks == 2 && g_n == 2 && g_s[1].hi - g_s[1].lo == small, "a pool placed whole is asked for whole (%d asks, %d segments)", asks, g_n);
      CHECK(!vkp_addr_skip(0, 1, part, &noted2, &first) && !first, "the rule off: placed whole as before");
      CHECK(!vkp_addr_skip(1, 0, part, &noted2, &first), "a pool already wholly placed: nothing to skip (the ask finds it placed)");
      g_n = 0; }

    // The pool the address ask names is the registered one with exactly its start and size (vkp_addr_pick), not any partly placed pool that contains the start
    { const uint64_t G = 16 * MIB, mem = 0x5000000000ull, big = 512 * MIB, small = 24 * MIB; int first = 0;
      int part = vkp_by_parts(big, 32 * MIB, G), whole = vkp_by_parts(small, 32 * MIB, G);
      preg r[4];
      // one pool placed by parts, exact ask: skipped, one first
      r[0] = (preg){mem, big, 1, part, 0};
      CHECK(vkp_addr_pick(r, sizeof *r, 1, mem, big) == 0, "the one pool, its own range: picked");
      CHECK(by_parts(r, 1, mem, big, &first) == 1 && first, "an exact by-parts match: skip, first ask");
      CHECK(by_parts(r, 1, mem, big, &first) == 1 && !first, "the same pool again: skip, no second first");
      // the reviewer's fixture: a pool placed whole lies inside a pool placed by parts; its ask must not inherit the skip
      r[0] = (preg){mem, big, 1, part, 0}; r[1] = (preg){mem + 64 * MIB, small, 1, whole, 0};
      CHECK(!whole && part, "the overlapping pool is placed whole, the other by parts");
      CHECK(by_parts(r, 2, mem + 64 * MIB, small, &first) == 0 && !first, "an overlapping whole-placement pool: skip 0");
      CHECK(r[0].noted == 0, "the pool placed by parts was not marked by that ask");
      CHECK(by_parts(r, 2, mem, big, &first) == 1 && first, "the pool placed by parts, asked by its own range: skip 1");
      // same start, different size: neither takes the other's skip
      r[0] = (preg){mem, big, 1, part, 0}; r[1] = (preg){mem + big, small, 1, whole, 0};
      CHECK(by_parts(r, 2, mem, small, &first) == 0 && !first && r[0].noted == 0, "same start as a pool placed by parts, another size: skip 0");
      CHECK(by_parts(r, 2, mem, big / 2, &first) == 0 && !first, "same start, half the size: skip 0");
      CHECK(by_parts(r, 2, mem + 4096, big - 4096, &first) == 0, "inside the pool placed by parts, to its end: skip 0");
      CHECK(by_parts(r, 2, mem + big, small, &first) == 0 && !first, "a pool placed whole next to it, exact: placed whole as before");
      // two registered pools that share a start: each ask finds its own pool
      r[0] = (preg){mem, big, 1, part, 0}; r[1] = (preg){mem, small, 1, whole, 0};
      CHECK(vkp_addr_pick(r, sizeof *r, 2, mem, small) == 1 && vkp_addr_pick(r, sizeof *r, 2, mem, big) == 0, "two pools with one start: each picked by its size");
      CHECK(by_parts(r, 2, mem, small, &first) == 0 && !first && r[0].noted == 0 && r[1].noted == 0, "the whole-placement pool that shares the start: skip 0, the other pool not marked");
      CHECK(by_parts(r, 2, mem, big, &first) == 1 && first && r[1].noted == 0, "the pool placed by parts that shares the start: skip 1");
      // two entries with the same range: ambiguous, no skip and none marked
      r[0] = (preg){mem, big, 1, part, 0}; r[1] = (preg){mem, big, 1, part, 0};
      CHECK(vkp_addr_pick(r, sizeof *r, 2, mem, big) == -1, "two identical ranges: no pool picked");
      CHECK(by_parts(r, 2, mem, big, &first) == 0 && !first && !r[0].noted && !r[1].noted, "two identical ranges: skip 0, nothing marked");
      r[2] = (preg){mem + 2 * big, small, 1, whole, 0};
      CHECK(vkp_addr_pick(r, sizeof *r, 3, mem + 2 * big, small) == 2, "another pool beside the identical pair: still picked");
      // a range nobody registered, or no pools at all
      CHECK(vkp_addr_pick(r, sizeof *r, 3, mem + 8 * big, small) == -1 && by_parts(r, 3, mem + 8 * big, small, &first) == 0, "an unregistered range: skip 0");
      CHECK(vkp_addr_pick(r, sizeof *r, 0, mem, big) == -1, "no pools: nothing picked");
      // exact match, but the pool is placed whole, or already wholly placed (lazy 0): never skipped
      r[0] = (preg){mem, small, 1, whole, 0}; r[1] = (preg){mem + small, big, 0, part, 0};
      CHECK(by_parts(r, 2, mem, small, &first) == 0 && by_parts(r, 2, mem + small, big, &first) == 0 && !first, "exact, placed whole or wholly placed: skip 0");
      // the pick follows the range, not the order of the table
      r[0] = (preg){mem + 64 * MIB, small, 1, whole, 0}; r[1] = (preg){mem, big, 1, part, 0};
      CHECK(by_parts(r, 2, mem, big, &first) == 1 && first && by_parts(r, 2, mem + 64 * MIB, small, &first) == 0, "the table's order does not matter"); }

    if (fails) { printf("t_android_place: %d FAILED\n", fails); return 1; }
    printf("t_android_place: ok\n");
    return 0;
}
