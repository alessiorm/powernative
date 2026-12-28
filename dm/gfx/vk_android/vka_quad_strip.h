#pragma once
#include <stdint.h>

// Consecutive pairs share an edge. Keep A first in both triangles and split
// along A-D, including when a restart begins a new sequence of pairs.
static inline uint32_t vka_quad_strip_capacity(uint32_t count) {
    uint32_t pairs = count / 2;
    return pairs < 2 || pairs - 1 > UINT32_MAX / 6 ? 0 : (pairs - 1) * 6;
}

static inline uint32_t vka_quad_strip(uint32_t *out, const uint32_t *src, uint32_t first,
                                      uint32_t count, int restart, uint32_t marker) {
    uint32_t n = 0, run = 0, a = 0, b = 0, c = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t x = src ? src[i] : first + i;
        if (src && restart && x == marker) { run = 0; continue; }
        if (++run == 1) a = x;
        else if (run == 2) b = x;
        else if (run & 1) c = x;
        else {
            out[n++] = a; out[n++] = b; out[n++] = x;
            out[n++] = a; out[n++] = x; out[n++] = c;
            a = c; b = x;
        }
    }
    return n;
}
