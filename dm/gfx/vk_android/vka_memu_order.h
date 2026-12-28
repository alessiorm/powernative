// SPDX-FileCopyrightText: Copyright 2026 Banana Native
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Mesh draws through compute (vka_memu_draw.inc): which entry of a look-ahead's batch a draw being replayed takes. The batch holds the mesh draw records the look-ahead
// met, in walk order, one entry per meeting; the replay then meets them in the same order. One look-ahead can meet the same record more than once: the game calls one
// command list twice in a render pass with another program bound in between (Ocarina of Time draws a model's list for its depth prepass, then again for its colour
// pass). Each meeting has its own shaders and its own mesh output, so a draw takes the next entry of its record from the replay's cursor, which then moves past it; the
// first entry of the record (the old lookup) gave the colour draw the prepass's mesh output and vertex shader (docs/reference/rendering.md "Mesh draws through compute
// matched to the wrong meeting of a record"). Plain C, no Vulkan: unit-tested on the Mac (dm/host/tests t_android_memu).
#ifndef VKA_MEMU_ORDER_H
#define VKA_MEMU_ORDER_H
#include <stddef.h>
#include <stdint.h>

enum { VKA_MEMU_ORDER_MAX = 128 };
// Limit the byte range before converting to words, even for an oversized live setting.
static inline uint32_t vka_memu_words(int mib, uint32_t range) {
    uint64_t words = (uint64_t)(mib > 0 ? mib : 256) << 18;
    return words < range / 4 ? (uint32_t)words : range / 4;
}
// All possible allocation orders fit if each direct draw is charged its
// largest possible alignment gap. Indirect and task counts are GPU data.
static inline uint32_t vka_memu_bound(uint32_t used, uint32_t count, uint32_t vs, uint32_t ps,
                                      uint32_t vw, int interleaved, int generated) {
    if (used == UINT32_MAX || generated || !vs || !vw) return UINT32_MAX;
    if (!count) return used;
    uint64_t stride = interleaved ? vs : (uint64_t)vs + ps;
    uint64_t base = (uint64_t)used + (interleaved ? vs : vw) - 1;
    if (base >= UINT32_MAX || count > (UINT32_MAX - base) / stride) return UINT32_MAX;
    return (uint32_t)(base + count * stride);
}
static inline uint32_t vka_memu_reserve(uint32_t bound, uint32_t limit) {
    uint64_t words = 1u << 18;  // 1 MiB, grow geometrically before dispatch
    while (words < bound && words < limit) words *= 2;
    return words < limit ? (uint32_t)words : limit;
}
// A fenced arena reports the smallest multi-draw batch that overflowed, complemented
// so the GPU can use atomicMax against a zeroed word. Older submissions can finish
// after we already shortened the walk. Never halve the new limit for stale feedback.
static inline int vka_memu_next_limit(int limit, uint32_t overflow) {
    uint32_t n = ~overflow;
    return n >= 2 && n <= (uint32_t)limit ? (int)((n + 1) / 2) : limit;
}
typedef struct { const void *p[VKA_MEMU_ORDER_MAX]; int n, next; } vka_memu_order;   // the records in walk order; next: the replay's cursor

static inline void vka_memu_order_reset(vka_memu_order *o) { o->n = o->next = 0; }
// A meeting of record p appended: its entry, -1 when the batch is full
static inline int vka_memu_order_add(vka_memu_order *o, const void *p) { if (o->n >= VKA_MEMU_ORDER_MAX) return -1; o->p[o->n] = p; return o->n++; }
// The next entry of record p from the cursor, -1 none (it is not taken)
static inline int vka_memu_order_find(const vka_memu_order *o, const void *p) { for (int i = o->next; i < o->n; i++) if (o->p[i] == p) return i; return -1; }
// The same, taken: the cursor moves past it (entries before it that the replay did not meet are passed over). -1 none, the cursor unchanged
static inline int vka_memu_order_take(vka_memu_order *o, const void *p) { int i = vka_memu_order_find(o, p); if (i >= 0) o->next = i + 1; return i; }
// The look-ahead crosses game barriers: bar[i], the barriers entry i's draw came after (not decreasing in walk order). At a barrier the replay did not take inside the
// pass, having taken bars before it, the entries past it go (their draws look ahead again). The entries dropped
static inline int vka_memu_order_cut(vka_memu_order *o, const uint16_t *bar, int bars) {
    int n = o->n; while (n > 0 && bar[n - 1] > bars) n--;
    int d = o->n - n; o->n = n; if (o->next > n) o->next = n;
    return d;
}
#endif
