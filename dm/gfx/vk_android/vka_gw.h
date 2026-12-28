// Pending buffer writes in Vulkan command order. No Vulkan dependency so
// the binding walker tests can exercise copy chains against synthetic RAM.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum { GW_COPY, GW_FILL, GW_UPDATE, GW_OPAQUE };
typedef struct { uint64_t lo, hi, src, seq, fence; uint32_t kind, value; uint8_t *data; } gw_t;

// Resolve a copied uniform word at the copy's position in the log. Follow
// each byte back to its last writer. Every copy moves strictly earlier in
// the log, even when two buffers copy back and forth. This avoids recursion
// and never needs a shadow of the whole buffer. read_ram returns the number
// of unreadable pages, as dm_guest_read_mapped does.
static inline int gw_copy_word(const gw_t *log, int count, uint64_t done, uint64_t src, size_t n,
                               uint8_t *out, uint64_t (*read_ram)(void *, uintptr_t, size_t)) {
    if (!n || n > sizeof(uint64_t) || src > UINT64_MAX - n) return 0;
    uint64_t addr[8];
    unsigned pending = (1u << n) - 1;
    for (size_t j = 0; j < n; j++) addr[j] = src + j;
    uint64_t low = src, high = src + n;
    for (int i = count - 1; i >= 0 && pending; i--) {
        const gw_t *w = &log[i];
        if ((w->fence && w->fence <= done) || w->hi <= low || w->lo >= high) continue;
        for (size_t j = 0; j < n; j++) {
            if (!(pending & (1u << j)) || addr[j] < w->lo || addr[j] >= w->hi) continue;
            uint64_t offset = addr[j] - w->lo;
            if (w->kind == GW_COPY) {
                if (w->src >= UINT64_MAX - offset) return 0;
                addr[j] = w->src + offset;
                if (addr[j] < low) low = addr[j];
                if (addr[j] >= high) high = addr[j] + 1;
                continue;
            }
            if (w->kind == GW_UPDATE) out[j] = w->data[offset];
            else if (w->kind == GW_FILL) out[j] = ((const uint8_t *)&w->value)[offset & 3];
            else return 0;
            pending &= ~(1u << j);
        }
    }
    // Read only uncovered bytes. Adjacent bytes usually share a source.
    for (size_t j = 0; j < n;) {
        if (!(pending & (1u << j))) { j++; continue; }
        size_t first = j++;
        while (j < n && (pending & (1u << j)) && addr[j] == addr[j - 1] + 1) j++;
        if (read_ram(out + first, addr[first], j - first)) return 0;
    }
    return 1;
}
