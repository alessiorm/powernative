// Raw global memory's pool table (vka_gmem.h; vka_draw.c gmem_map, vka_mem.c vka_mem_sink) read as the translator's helper reads it (GlobalToStorage.cs
// TryGenerateRawStorageOp: the 2 MiB chunk's hint in word 6 of entry chunk & 8191, else the 13-step binary search, then the inPool check). The hints never touch
// entry 0, whose words 6 and 7 are the sink (c = 8192, 16384, ... overwrote its low word), an 8 KiB-aligned sink never reads as a hint, an unused entry's word 6 is
// no hint, and every address of 600 pools (past the 64 a 6-step search found) finds its own pool, by hint or by search. DM_SPV_GMPAGE (vka_gmem_pages): pieces smaller
// than a 2 MiB chunk, not page-aligned, get page words; a lookup through the page map finds the same entry as the search, for every address, also in partial pages and gaps
#include <stdio.h>
#include <stdlib.h>
#include "../../gfx/vk_android/vka_gmem.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define N DMSH_GMEM_MAP_ENTRIES
#define POOLS 600

static uint8_t table[VKA_GMEM_PAGED_BYTES];
static uint32_t w(uint32_t e, int word) { uint32_t v; memcpy(&v, table + (size_t)e * DMSH_GMEM_MAP_ENTRY + word * 4, 4); return v; }
static uint64_t start(uint32_t e) { return (uint64_t)w(e, 1) << 32 | w(e, 0); }
static uint64_t end(uint32_t e) { return (uint64_t)w(e, 3) << 32 | w(e, 2); }

// The helper's lookup (without the entry chosen last): → the entry, 0 when the address is in no pool; *by_hint whether the hint chose it
static uint32_t lookup(uint64_t a, int *by_hint) {
    uint32_t lo = (uint32_t)a, hi = (uint32_t)(a >> 32), chunk = hi << (32 - DMSH_GMEM_HINT_SHIFT) | lo >> DMSH_GMEM_HINT_SHIFT;
    uint32_t hint = w(chunk & (N - 1), VKA_GMEM_HINT_WORD), hidx = hint & (N - 1), sel;
    *by_hint = hidx != 0 && hint >> VKA_GMEM_INDEX_BITS == chunk && hi < (1u << (DMSH_GMEM_HINT_SHIFT - VKA_GMEM_INDEX_BITS));
    if (*by_hint) sel = hidx;
    else {
        sel = 0;
        for (uint32_t step = N / 2; step; step >>= 1) if (start(sel + step) <= a) sel += step;
    }
    return a < end(sel) ? sel : 0;
}

static void make(const uint64_t *lo, const uint64_t *hi, int k, uint64_t sink) {
    memset(table, 0xff, VKA_GMEM_TAB_BYTES); memset(table, 0, DMSH_GMEM_MAP_ENTRY);
    memcpy(table + 24, &sink, 8);
    for (int i = 0; i < k; i++) { uint64_t e[4] = {lo[i], hi[i], 0x1000, 0}; memcpy(table + (size_t)(i + 1) * DMSH_GMEM_MAP_ENTRY, e, sizeof e); }
    vka_gmem_hints(table, lo, hi, k);
}

int main(void) {
    static uint64_t lo[POOLS], hi[POOLS];
    // pools of 6 MiB every 16 MiB from 1 GiB (to about 10 GiB), the last one at 16 GiB
    for (int i = 0; i < POOLS; i++) { lo[i] = (1ull << 30) + (uint64_t)i * (16ull << 20); hi[i] = lo[i] + (6ull << 20); }
    lo[POOLS - 1] = 8192ull << DMSH_GMEM_HINT_SHIFT; hi[POOLS - 1] = lo[POOLS - 1] + (8ull << 20);   // one holding chunk 8192 whole (entry 0's slot)
    CHECK(lo[POOLS - 2] < lo[POOLS - 1], "sorted by start");
    uint64_t sink = vka_gmem_sink_at(0x7f3a12345000ull);
    CHECK(sink % VKA_GMEM_SINK_ALIGN == 0 && sink >= 0x7f3a12345000ull && sink + 16 <= 0x7f3a12345000ull + 2 * VKA_GMEM_SINK_ALIGN, "the sink inside its 16 KiB, 8 KiB aligned (%llx)", (unsigned long long)sink);
    make(lo, hi, POOLS, sink);
    uint64_t got; memcpy(&got, table + 24, 8);
    CHECK(got == sink, "entry 0's words 6 and 7 are still the sink (%llx, not %llx): no hint was written there", (unsigned long long)got, (unsigned long long)sink);
    CHECK(vka_gmem_hint_entry(8192) == 0 && vka_gmem_hint_entry(16384) == 0 && vka_gmem_hint_entry(8193) == 1, "chunks 8192, 16384 map to entry 0");
    // every address of every pool: its own pool; just past each: none
    int hinted = 0, searched = 0;
    for (int i = 0; i < POOLS; i++) {
        for (uint64_t a = lo[i]; a < hi[i]; a += 0x7ff01) {
            int h; uint32_t e = lookup(a, &h);
            CHECK(e == (uint32_t)i + 1, "address %llx of pool %d found entry %u", (unsigned long long)a, i, e);
            h ? hinted++ : searched++;
        }
        int h; CHECK(lookup(hi[i], &h) == 0, "the end of pool %d is in no pool", i);
    }
    CHECK(hinted > 0 && searched > 0, "both paths taken (%d by hint, %d by search)", hinted, searched);
    { int h; uint32_t e = lookup(lo[POOLS - 1] + 4096, &h); CHECK(e == POOLS && !h, "chunk 8192: no hint (the sink's word), found by the search (%u)", e); }
    { int h; CHECK(lookup(0xFFFFE00000ull, &h) == 0 && !h, "chunk 2^19 - 1 (an unused entry's word 6 was ~0): no hint, no pool"); }
    CHECK(lookup(0, &(int){0}) == 0, "address 0: entry 0, which holds nothing");
    // a sink that is not aligned would read as a hint for chunk 8192 when its tag matches; an aligned one never names an entry
    for (uint64_t raw = 0x100000000ull; raw < 0x100000000ull + (1ull << 26); raw += 4096 * 7) {
        uint32_t s = (uint32_t)vka_gmem_sink_at(raw);
        CHECK((s & (N - 1)) == 0, "sink %llx: its low word names entry %u", (unsigned long long)vka_gmem_sink_at(raw), s & (N - 1));
    }
    // DM_SPV_GMPAGE: 300 pieces of 64 KiB to 1.3 MiB, 4 KiB apart from page alignment, in and across 2 MiB chunks, and one that holds a chunk whole
    enum { SMALL = 300 };
    static uint64_t sl[SMALL], sh[SMALL];
    uint64_t at = 0x200000000ull + 0x800;
    for (int i = 0; i < SMALL; i++) { sl[i] = at; sh[i] = at + (64ull << 10) * (uint64_t)(1 + i % 20); at = sh[i] + 0x3000 + (uint64_t)(i % 7) * 0x1000; }
    sl[SMALL - 1] = (at + (4ull << 20)) & ~((2ull << 20) - 1); sh[SMALL - 1] = sl[SMALL - 1] + (6ull << 20);   // a 6 MiB piece: its whole chunks by hint
    make(sl, sh, SMALL, sink);
    int lost = 0, pages = vka_gmem_pages(table, SMALL + 1, &lost);
    CHECK(pages > 0, "pages mapped (%d, %d lost)", pages, lost);
    int by_page = 0, n_addr = 0;
    for (int i = 0; i < SMALL; i++) {
        for (uint64_t a = sl[i]; a < sh[i]; a += 0xffd) {
            uint32_t l0 = 0, l1 = 0, e0 = vka_gmem_find(table, a, &l0, 0), e1 = vka_gmem_find(table, a, &l1, 1);
            CHECK(e0 == (uint32_t)i + 1 && e1 == e0, "piece %d address %llx: search %u, page map %u", i, (unsigned long long)a, e0, e1);
            uint32_t pw; memcpy(&pw, table + VKA_GMEM_TAB_BYTES + 4 * (size_t)((a >> VKA_GMEM_PAGE_SHIFT) & ((1u << VKA_GMEM_PAGE_BITS) - 1)), 4);
            by_page += (pw & (N - 1)) == (uint32_t)i + 1 && pw >> VKA_GMEM_INDEX_BITS == (uint32_t)(a >> VKA_GMEM_PAGE_SHIFT) >> VKA_GMEM_PAGE_BITS; n_addr++;
        }
        uint32_t l = 0; CHECK(vka_gmem_find(table, sh[i], &l, 1) == 0 || (i + 1 < SMALL && sh[i] == sl[i + 1]), "the gap after piece %d is in no piece", i);
    }
    CHECK(by_page > n_addr / 2, "most addresses found through the page map (%d of %d)", by_page, n_addr);
    { uint32_t l = 0; CHECK(vka_gmem_find(table, sl[SMALL - 1] + (3ull << 20), &l, 1) == SMALL, "the 6 MiB piece: by its chunk hint"); }
    if (fails) { printf("t_android_gmem: %d failures\n", fails); return 1; }
    printf("t_android_gmem: ok (%d addresses by hint, %d by search, %d pools)\n", hinted, searched, POOLS);
    return 0;
}
