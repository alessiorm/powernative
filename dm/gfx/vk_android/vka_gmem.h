// Raw global memory's pool table (dmsh_abi.h DMSH_GMEM_MAP_*), the parts that need no device (vka_draw.c gmem_map, vka_mem.c vka_mem_sink; t_android_gmem):
// - the lookup hints: the translator's helper (GlobalToStorage.cs TryGenerateRawStorageOp) reads word 6 of entry (chunk & (entries - 1)) for the address's 2 MiB chunk
//   (DMSH_GMEM_HINT_SHIFT); a hint names the entry holding the whole chunk, tagged with the chunk (chunk << 13 | entry), 0 = none, so a missing or colliding one searches.
//   Entry 0's words 6 and 7 are the sink (vk_android_spv.py gmem_sink, the device address where an access in no pool goes), so the chunks that map to entry 0
//   (c = 8192, 16384, ...) get no hint: written there, a hint overwrote the sink's low word;
// - the sink's address: 8 KiB aligned, so its low word, read as a hint for those chunks, names entry 0 (its low 13 bits are 0), which the helper takes as no hint;
// - the spans: word 7 of entries 1.., the byte length of a range inside one 4 GiB window, else 0. A raw load reuses the entry it chose last when the address has
//   the start's high word and (low - start low) < span (GlobalToStorage.cs, PR #1833): two table reads and two compares instead of the 64-bit range check. The
//   helper never reuses entry 0, whose word 7 is the sink's high word, not a span. A library from before the span reads no word 7, and one after it on an older
//   host sees 0 there and looks up as before
#ifndef VKA_GMEM_H
#define VKA_GMEM_H
#include <stdint.h>
#include <string.h>
#include "../nvn/dmsh_abi.h"

#define VKA_GMEM_INDEX_BITS 13   // log2 DMSH_GMEM_MAP_ENTRIES (GlobalToStorage.GmemMapLog2)
#define VKA_GMEM_HINT_WORD 6
#define VKA_GMEM_SPAN_WORD 7
#define VKA_GMEM_SINK_ALIGN (1u << VKA_GMEM_INDEX_BITS)   // a sink address whose index bits are 0 is never a hint

_Static_assert(DMSH_GMEM_MAP_ENTRIES == 1 << VKA_GMEM_INDEX_BITS, "the hint's index bits are the table's");

// The entry whose word 6 holds chunk c's hint; 0 for the chunks whose entry is entry 0 (the sink's): they get none
static inline uint32_t vka_gmem_hint_entry(uint64_t c) { return (uint32_t)(c & (DMSH_GMEM_MAP_ENTRIES - 1)); }

// The hints of a table whose entries 1..k hold the pools [lo, hi) by address (entry i + 1 = pool i): every 2 MiB chunk a pool holds whole, whose tag fits (chunks below
// 2^19, the helper's addrHigh < 256), at its entry unless that is entry 0. A later pool's chunk at the same entry replaces an earlier one's (the tag tells them apart)
// Every other entry's hint word is 0 first: an unused entry is all ones (start ~0), whose word 6 would read as entry 8191 tagged with chunk 2^19 - 1
static inline void vka_gmem_hints(uint8_t *table, const uint64_t *lo, const uint64_t *hi, int k) {
    for (uint32_t e = 1; e < DMSH_GMEM_MAP_ENTRIES; e++) memset(table + (size_t)e * DMSH_GMEM_MAP_ENTRY + VKA_GMEM_HINT_WORD * 4, 0, 4);
    for (int i = 0; i < k && i + 1 < DMSH_GMEM_MAP_ENTRIES; i++) {
        uint64_t size = 1ull << DMSH_GMEM_HINT_SHIFT, first = (lo[i] + size - 1) >> DMSH_GMEM_HINT_SHIFT, last = hi[i] >> DMSH_GMEM_HINT_SHIFT;
        for (uint64_t c = first; c < last && c < (1ull << (32 - VKA_GMEM_INDEX_BITS)); c++) {
            uint32_t e = vka_gmem_hint_entry(c);
            if (!e) continue;   // entry 0: the sink
            uint32_t hint = (uint32_t)(c << VKA_GMEM_INDEX_BITS | (unsigned)(i + 1));
            memcpy(table + (size_t)e * DMSH_GMEM_MAP_ENTRY + VKA_GMEM_HINT_WORD * 4, &hint, sizeof hint);
        }
    }
}

// DM_SPV_GMPAGE (spv_gmpage.h; port of droidnative 6bbfcc20 gmem_table.h): a page map after the table, one word per 4 KiB guest page by its low VKA_GMEM_PAGE_BITS bits,
// holding the entry that holds the whole page in the low 13 bits and the page's high bits (page >> VKA_GMEM_PAGE_BITS) above them, 0 = none. Pages below 2^28 (addresses
// below 2^40, the hint's own limit) fit: 10 tag bits. Only pages whose 2 MiB chunk's hint does not already name their entry are mapped
#define VKA_GMEM_PAGE_SHIFT 12
#define VKA_GMEM_PAGE_BITS 18
#define VKA_GMEM_TAB_BYTES ((size_t)DMSH_GMEM_MAP_ENTRIES * DMSH_GMEM_MAP_ENTRY)
#define VKA_GMEM_PAGE_WORD (VKA_GMEM_TAB_BYTES / 4)   // spv_gmpage.h SPV_GMPAGE_WORD
#define VKA_GMEM_PAGED_BYTES (VKA_GMEM_TAB_BYTES + ((size_t)4 << VKA_GMEM_PAGE_BITS))
_Static_assert(VKA_GMEM_PAGE_WORD == 65536, "spv_gmpage.h SPV_GMPAGE_WORD");

// Fill the page map of table t (VKA_GMEM_PAGED_BYTES; entries and hints done; e: entries used, 1 + pools) -> pages mapped; *lost: pages whose word another page took
static inline int vka_gmem_pages(uint8_t *t, int e, int *lost) {
    uint32_t *pm = (uint32_t *)(void *)(t + VKA_GMEM_TAB_BYTES); memset(pm, 0, (size_t)4 << VKA_GMEM_PAGE_BITS);
    int got = 0; *lost = 0;
    for (int k = 1; k < e && k < DMSH_GMEM_MAP_ENTRIES; k++) {
        uint64_t r[2]; memcpy(r, t + (size_t)k * DMSH_GMEM_MAP_ENTRY, 16);
        uint64_t p = (r[0] + (1u << VKA_GMEM_PAGE_SHIFT) - 1) >> VKA_GMEM_PAGE_SHIFT, last = r[1] >> VKA_GMEM_PAGE_SHIFT;
        if (last > 1ull << 28) last = 1ull << 28;
        while (p < last) {
            uint64_t c = p >> (DMSH_GMEM_HINT_SHIFT - VKA_GMEM_PAGE_SHIFT), cend = (c + 1) << (DMSH_GMEM_HINT_SHIFT - VKA_GMEM_PAGE_SHIFT); uint32_t hint;
            memcpy(&hint, t + (size_t)vka_gmem_hint_entry(c) * DMSH_GMEM_MAP_ENTRY + VKA_GMEM_HINT_WORD * 4, 4);
            if (vka_gmem_hint_entry(c) && hint == (uint32_t)(c << VKA_GMEM_INDEX_BITS | (unsigned)k)) { p = cend; continue; }   // the chunk's hint names this entry already
            for (; p < last && p < cend; p++) { uint32_t *w = &pm[p & ((1u << VKA_GMEM_PAGE_BITS) - 1)];
                if (*w) { (*lost)++; continue; }
                *w = (uint32_t)(p >> VKA_GMEM_PAGE_BITS) << VKA_GMEM_INDEX_BITS | (unsigned)k; got++; }
        }
    }
    return got;
}
// The entry the translator's helper takes for address a (paged: with spv_gmpage.h's page map), from the invocation's cached entry *last, and the cache it leaves; 0: in
// no entry. Its order: the cached entry's range, the chunk's hint (a's high word under 256), with paged the page map, the 13-step search (t_android_gmem)
static inline uint32_t vka_gmem_find(const uint8_t *t, uint64_t a, uint32_t *last, int paged) {
    uint64_t r[2]; memcpy(r, t + (size_t)*last * DMSH_GMEM_MAP_ENTRY, 16);
    if (r[0] <= a && a < r[1]) return *last;
    uint32_t chunk = (uint32_t)(a >> DMSH_GMEM_HINT_SHIFT), hint; memcpy(&hint, t + (size_t)(chunk & (DMSH_GMEM_MAP_ENTRIES - 1)) * DMSH_GMEM_MAP_ENTRY + VKA_GMEM_HINT_WORD * 4, 4);
    if ((hint & (DMSH_GMEM_MAP_ENTRIES - 1)) && hint >> VKA_GMEM_INDEX_BITS == chunk && (a >> 32) < 256) return *last = hint & (DMSH_GMEM_MAP_ENTRIES - 1);
    if (paged && (a >> 32) < 256) {
        uint32_t page = (uint32_t)(a >> VKA_GMEM_PAGE_SHIFT), pw; memcpy(&pw, t + VKA_GMEM_TAB_BYTES + 4 * (size_t)(page & ((1u << VKA_GMEM_PAGE_BITS) - 1)), 4);
        if ((pw & (DMSH_GMEM_MAP_ENTRIES - 1)) && pw >> VKA_GMEM_INDEX_BITS == page >> VKA_GMEM_PAGE_BITS) return *last = pw & (DMSH_GMEM_MAP_ENTRIES - 1);
    }
    uint32_t i = 0;
    for (uint32_t step = DMSH_GMEM_MAP_ENTRIES / 2; step; step >>= 1) { uint64_t s; memcpy(&s, t + (size_t)(i + step) * DMSH_GMEM_MAP_ENTRY, 8); if (s <= a) i += step; }
    memcpy(r, t + (size_t)i * DMSH_GMEM_MAP_ENTRY, 16);
    return *last = r[0] <= a && a < r[1] ? i : 0;
}

// Word 7 of the entry holding [lo, hi): its length when the range lies in one 4 GiB window (the high words of its first and last byte equal), else 0
static inline uint32_t vka_gmem_span(uint64_t lo, uint64_t hi) {
    return hi > lo && hi - lo <= UINT32_MAX && (lo >> 32) == ((hi - 1) >> 32) ? (uint32_t)(hi - lo) : 0;
}

// The sink's address in a buffer at device address raw of at least 2 * VKA_GMEM_SINK_ALIGN bytes
static inline uint64_t vka_gmem_sink_at(uint64_t raw) { return (raw + VKA_GMEM_SINK_ALIGN - 1) & ~(uint64_t)(VKA_GMEM_SINK_ALIGN - 1); }
#endif
