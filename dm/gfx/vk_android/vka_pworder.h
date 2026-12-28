// Prewarm list ordering and heavy-compute lane scheduler (vka_pso.c pw_start / pw_main), free of Vulkan so host tests (dm/host/tests/t_android_pworder.c) check it.
//  - Graphics first (DM_VK_PREWARM_ORDER=1, default): mesh pipelines first (handled one-at-a-time by thread 0 when native mesh is on, skipped when lowered to compute),
//    then graphics and compute buckets. Synchronous dispatches can stall the frame thread just like kept draws, so the scheduler can interleave imported
//    compute records with graphics. With asynchronous compute requested, graphics keeps priority and dispatches have a bounded wait (DM_VK_CS_WAIT_MS).
//  - Heavy-compute lane (DM_VK_PREWARM_HEAVY_LANES, default 1): at most N prewarm threads at a time may compile a compute key on .heavy or one whose active compile has
//    already exceeded DM_VK_PREWARM_HEAVY_MS. Other threads skip ahead past held heavy compute keys to graphics or non-heavy keys and return to held keys later; no key
//    is ever dropped.
//  - DM_VK_PREWARM_ORDER=0 restores v0.3.51's order (mesh, compute, graphics) and ungated heavy-compute behavior.
#ifndef VKA_PWORDER_H
#define VKA_PWORDER_H
#include "vka_pwlist.h"
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

enum { VKPO_MAX_THREADS = 8 };

typedef struct {
    size_t off;
    uint64_t cs_key, priority;
    uint32_t first;   // prior first-use frame plus one, zero for stale or unknown
    uint8_t kind;
    uint8_t state;   // 0 = pending, 1 = taken
} vkpo_item;

typedef struct {
    uint8_t active;
    uint8_t is_cs;
    uint8_t known_heavy;
    uint64_t t0_ns;
} vkpo_slot;

typedef struct {
    vkpo_item *items;
    uint32_t n;
    uint32_t nm;       // count of VKA_PW_MESH records at [0, nm)
    uint32_t limit;    // min(n, DM_VK_PREWARM_MAX)
    uint32_t head;     // lowest index in [nm, limit) that may still be pending
    uint32_t import_next, import_after;  // optional compute seed among synchronous dispatches
    int heavy_lanes;
    uint64_t heavy_ns;
    vkpo_slot slots[VKPO_MAX_THREADS];
} vkpo_queue;

static inline int vkpo_bucket(uint8_t kind, int order) {
    if (kind == VKA_PW_MESH) return 0;
    if (order) return kind == VKA_PW_CS ? 2 : 1;   // graphics (and any kind > VKA_PW_MESH) before compute
    return kind == VKA_PW_CS ? 1 : 2;              // v0.3.51: compute before graphics
}

static inline int vkpo_init(vkpo_queue *q, const uint8_t *load_buf, uint32_t n, uint32_t max, int order, int heavy_lanes, uint64_t heavy_ns) {
    memset(q, 0, sizeof *q);
    q->n = n;
    q->limit = n < max ? n : max;
    q->heavy_lanes = heavy_lanes < 1 ? 1 : heavy_lanes;
    q->heavy_ns = heavy_ns;
    q->items = malloc((n ? n : 1) * sizeof *q->items);
    if (!q->items) return 0;
    uint32_t cnt[3] = {0, 0, 0};
    size_t o = 0;
    for (uint32_t j = 0; j < n; j++) {
        pwrec r; memcpy(&r, load_buf + o, sizeof r);
        cnt[vkpo_bucket(r.kind, order)]++;
        o += vka_pw_size(&r);
    }
    uint32_t pos[3] = {0, cnt[0], cnt[0] + cnt[1]};
    o = 0;
    for (uint32_t j = 0; j < n; j++) {
        pwrec r; memcpy(&r, load_buf + o, sizeof r);
        int b = vkpo_bucket(r.kind, order);
        q->items[pos[b]++] = (vkpo_item){.off = o, .cs_key = r.kind == VKA_PW_CS ? r.key[0] : 0, .kind = r.kind, .state = 0};
        o += vka_pw_size(&r);
    }
    q->nm = cnt[0];
    q->head = q->nm < q->limit ? q->nm : q->limit;
    return 1;
}

static inline void vkpo_free(vkpo_queue *q) {
    free(q->items);
    q->items = NULL;
    q->n = q->nm = q->limit = q->head = 0;
}

static inline int vkpo_heavy_active(const vkpo_queue *q, uint64_t now_ns) {
    int c = 0;
    for (int t = 0; t < VKPO_MAX_THREADS; t++) {
        const vkpo_slot *s = &q->slots[t];
        if (!s->active || !s->is_cs) continue;
        if (s->known_heavy || (q->heavy_ns > 0 && s->t0_ns > 0 && now_ns >= s->t0_ns && (now_ns - s->t0_ns) >= q->heavy_ns)) c++;
    }
    return c;
}

// Only the appended compute manifest is eligible. Keep the queue sorted
// for scene lookups and never move work over the user-selected limit.
enum { VKPO_IMPORT_INTERVAL = 8 };
static inline void vkpo_imports(vkpo_queue *q, size_t start) {
    q->import_next = q->limit;
    while (q->import_next > q->nm) {
        vkpo_item *it = q->items + q->import_next - 1;
        if (it->kind != VKA_PW_CS || it->off < start) break;
        q->import_next--;
    }
    q->import_after = q->nm + VKPO_IMPORT_INTERVAL;
}

// Pick the next item in [nm, limit) for thread tid. Caller holds the queue mutex.
// Returns 1 with *out_idx set when an item is claimed (slot tid becomes active).
// Returns 0 when nothing can start now: *out_wait is 1 if held heavy compute keys remain, 0 if all items are taken.
static inline int vkpo_pick(vkpo_queue *q, int tid, uint64_t now_ns, int (*is_heavy)(void *ctx, uint64_t key), void *ctx, uint32_t *out_idx, int *out_wait) {
    *out_wait = 0;
    if (!q->items || tid < 0 || tid >= VKPO_MAX_THREADS) return 0;
    q->slots[tid] = (vkpo_slot){0};
    while (q->head < q->limit && q->items[q->head].state) q->head++;
    if (q->head >= q->limit) return 0;
    int heavy_full = vkpo_heavy_active(q, now_ns) >= q->heavy_lanes;
    // A synchronous dispatch can stall just like a kept graphics draw.
    // Admit one imported compute job per graphics interval. Known heavy
    // jobs stay in the normal queue and retain the existing lane rules.
    if (q->import_after && q->head >= q->import_after && q->head < q->import_next &&
        q->items[q->head].kind == VKA_PW_GFX && !heavy_full) {
        while (q->import_next < q->limit) {
            uint32_t i = q->import_next++;
            vkpo_item *it = q->items + i;
            if (it->state || (is_heavy && is_heavy(ctx, it->cs_key))) continue;
            it->state = 1;
            q->import_after = q->head + VKPO_IMPORT_INTERVAL;
            q->slots[tid] = (vkpo_slot){.active = 1, .is_cs = 1};
            *out_idx = i;
            return 1;
        }
    }
    int saw_held = 0;
    for (uint32_t i = q->head; i < q->limit; i++) {
        vkpo_item *it = &q->items[i];
        if (it->state) continue;
        int h = it->kind == VKA_PW_CS && is_heavy && is_heavy(ctx, it->cs_key);
        if (h && heavy_full) { saw_held = 1; continue; }
        it->state = 1;
        if (i == q->head) { while (q->head < q->limit && q->items[q->head].state) q->head++; }
        q->slots[tid] = (vkpo_slot){.active = 1, .is_cs = it->kind == VKA_PW_CS, .known_heavy = (uint8_t)h, .t0_ns = 0};
        *out_idx = i;
        return 1;
    }
    *out_wait = saw_held;
    return 0;
}

static inline void vkpo_compiling(vkpo_queue *q, int tid, uint64_t now_ns) {
    if (tid >= 0 && tid < VKPO_MAX_THREADS && q->slots[tid].active) q->slots[tid].t0_ns = now_ns;
}

static inline void vkpo_done(vkpo_queue *q, int tid) {
    if (tid >= 0 && tid < VKPO_MAX_THREADS) q->slots[tid] = (vkpo_slot){0};
}

static inline int vkpo_has_pending(const vkpo_queue *q) {
    return q->items && q->head < q->limit;
}
#endif
