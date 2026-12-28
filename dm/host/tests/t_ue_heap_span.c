// Wwise finds its span header by masking an interior pointer returned from Unreal's heap (hle_uemalloc.c align_of; Princess Peach: Showtime!, nxnative #996). Runs on the host's
// own heap through the platform layer: Apple's malloc zone on the Mac, Scudo on Android (build it with plat_android.c and run it on the phone, docs/agents/06-dev-loop.md)
#include "../hle_uemalloc.c"
#include <assert.h>

module_t *g_mod;
int g_nmod;
int dm_guest_as_contains(uintptr_t address) { (void)address; return 0; }
int dm_map_source_overlap(uint64_t addr, uint64_t size, uint64_t *s, uint64_t *n) { (void)addr; (void)size; (void)s; (void)n; return 0; }
int gate_obs_present(int id) { (void)id; return 0; }
void gate_obs_set(int id, void (*callback)(uint64_t *, int)) { (void)id; (void)callback; }

int main(void) {
    enum { span = 65536, count = 16 };
    uint8_t *blocks[count];
    g_zone = plat_zone_create("t_ue_heap_span");
    assert(g_zone);
    for (unsigned i = 0; i < count; ++i) {
        blocks[i] = m_Malloc(NULL, span + (i % 2) * 4096, (i % 4 < 2) ? 4096 : 0);
        assert(((uintptr_t)(blocks[i] + 0x2a0) & ~(uintptr_t)(span - 1)) == (uintptr_t)blocks[i]);
        blocks[i][0x2a0] = (uint8_t)(i + 1);
    }
    for (unsigned i = 0; i < count; ++i) {
        uint8_t *grown = m_Realloc(NULL, blocks[i], 3 * span + 4096, 0);
        assert(((uintptr_t)grown & (span - 1)) == 0 && grown[0x2a0] == i + 1);
        uint8_t *shrunk = m_Realloc(NULL, grown, span, 2 * span);
        assert(((uintptr_t)shrunk & (2 * span - 1)) == 0 && shrunk[0x2a0] == i + 1);
        m_Free(NULL, shrunk);
    }
    uint8_t *small = m_Malloc(NULL, 48, 0);
    small[47] = 0x5a;
    uint8_t *span_block = m_Realloc(NULL, small, span + 4096, 0);
    assert(((uintptr_t)span_block & (span - 1)) == 0 && span_block[47] == 0x5a);
    m_Free(NULL, span_block);
    // A block just under the threshold can grow across it in place, off the boundary: it must be moved with its contents
    for (unsigned i = 0; i < count; ++i) {
        uint8_t *under = m_Malloc(NULL, span - 4096, 0);
        memset(under, (int)(i + 1), span - 4096);
        uint8_t *over = m_Realloc(NULL, under, span + 4096, 0);
        assert(((uintptr_t)over & (span - 1)) == 0 && over[0] == i + 1 && over[span - 4097] == i + 1);
        m_Free(NULL, over);
    }
    // A shrink gives the memory back, at either alignment (keeping the old block would hold its pages for the block's life)
    for (uint32_t alignment = 0; alignment <= 4096; alignment += 4096) {
        enum { big = 8 << 20, kept = 2 * span };
        uint8_t *large = m_Malloc(NULL, big, alignment);
        large[kept - 1] = 0x77;
        uint8_t *less = m_Realloc(NULL, large, kept, alignment);
        assert(((uintptr_t)less & (span - 1)) == 0 && less[kept - 1] == 0x77);
        assert(plat_malloc_size(less) < big);
        m_Free(NULL, less);
    }
    // Blocks under 64 KiB keep the alignment they ask for, and no more is promised
    for (unsigned i = 0; i < count; ++i) {
        uint8_t *p = m_Malloc(NULL, 4096 + i * 64, i % 2 ? 4096 : 0);
        assert(((uintptr_t)p & ((i % 2 ? 4096 : 16) - 1)) == 0);
        m_Free(NULL, p);
    }
    for (size_t size = 1; size < 16; size++) {
        assert(malloc16_size(size) == 16);
        uint8_t *p = m_Malloc(NULL, size, 16);
        assert(p && !((uintptr_t)p & 15));
        *p = 0x7f;
        p = m_Realloc(NULL, p, size + 1, 16);
        assert(p && !((uintptr_t)p & 15) && *p == 0x7f);
        m_Free(NULL, p);
    }
    assert(malloc16_size(17) == 17);
    m_Trim(NULL);
    assert(atomic_load(&g_used) == 0);
    puts("Unreal virtual-span alignment and realloc contents passed");
    return 0;
}
