// Placing large memory pools by parts (vka_mem.c mtl_pool_need; docs/reference/memory.md "Placed pools commit what the game only reserved"): the range arithmetic, free of
// Vulkan so the Mac's unit test (dm/host/tests/t_android_place.c) can check it. A pool of at least the part minimum is placed in parts: when the GPU is given [a, e) in it,
// the granules of the pool that [a, e) touches become placed memory (granules counted from the pool's start), not the whole pool. An ask that covers the whole pool
// (nvnMemoryPoolGetBufferAddress) places all of it. The caller aligns the part outward to the placed-map alignment, as it does a whole pool.
// An ask across a part placed earlier and one placed now lies in two segments; vkp_join finds the run of segments to join into one (vka_mem.c "Joining parts")
#ifndef VKA_PLACE_H
#define VKA_PLACE_H
#include <stddef.h>
#include <stdint.h>

// 1 = the pool [mem, mem + size) is placed by parts (part_min 0: never; a pool of less than two granules is placed whole, a part would be most of it)
static inline int vkp_by_parts(uint64_t size, uint64_t part_min, uint64_t granule) {
    return part_min && granule && size >= part_min && size >= 2 * granule;
}
// The part of the pool to place for the ask [a, e): the granules it touches, clipped to the pool, into [*lo, *hi). Returns 0 when the ask covers the whole pool or lies
// outside it (the caller places the whole pool, as before), 1 for a part
static inline int vkp_part(uint64_t mem, uint64_t size, uint64_t a, uint64_t e, uint64_t granule, uint64_t *lo, uint64_t *hi) {
    uint64_t end = mem + size;
    if (!granule || e <= a || a >= end || e <= mem || (a <= mem && e >= end)) return 0;
    uint64_t s = a > mem ? a - mem : 0, t = (e < end ? e : end) - mem;   // [s, t): the ask in the pool, as offsets
    s -= s % granule;
    t = t % granule ? t + (granule - t % granule) : t;
    if (t > size || t < s) t = size;   // (the last granule may be short; t < s: overflow of the round up)
    if (s == 0 && t == size) return 0;
    *lo = mem + s; *hi = mem + t;
    return 1;
}
// Which registered pool a pool-address ask (nvnMemoryPoolGetBufferAddress) names: the one entry whose start and size both equal the pool's own, so a pool that merely
// contains the start, or starts at the same address with another size, is never taken for it. pools: n entries stride bytes apart, each beginning with its start and
// size as two uint64_t (vka_mem.c's pool_ent). Returns its index, or -1 when none or more than one entry has exactly that range (ambiguous): the caller then places
// the pool whole, as without the address rule
static inline int vkp_addr_pick(const void *pools, size_t stride, int n, uint64_t mem, uint64_t size) {
    int k = -1;
    for (int i = 0; i < n; i++) {
        const uint64_t *e = (const uint64_t *)((const char *)pools + (size_t)i * stride);
        if (e[0] != mem || e[1] != size) continue;
        if (k >= 0) return -1;
        k = i;
    }
    return k;
}
// The pool's own address asked (nvnMemoryPoolGetBufferAddress) with the address rule on (vka_lowram.h vklr_addr_noplace): 1 = a pool placed by parts that is not wholly
// placed yet is left as it is (the ask would place all of it), its later buffer and texture asks place their parts. *noted: the pool's flag, set here; *first = 1 on the
// first such ask of that pool (its one log line)
static inline int vkp_addr_skip(int on, int lazy, int part, int *noted, int *first) {
    *first = 0;
    if (!on || !lazy || !part) return 0;
    if (!*noted) { *noted = 1; *first = 1; }
    return 1;
}
// Joining parts (vka_mem.c "Joining parts"): the run of placed segments that holds [a, e). segs: n segments sorted by start and disjoint, each starting with its bounds
// [lo, hi) as two uint64_t, stride bytes apart (vka_mem.c's seg_t). Returns the number of segments from *k0 to *k1 when they hold all of [a, e) end to end (1: one
// segment holds it, nothing to join), 0 when some byte of it lies in no segment or between two that do not touch
static inline int vkp_join(const void *segs, size_t stride, int n, uint64_t a, uint64_t e, int *k0, int *k1) {
#define VKP_LO(i) (((const uint64_t *)((const char *)segs + (size_t)(i) * stride))[0])
#define VKP_HI(i) (((const uint64_t *)((const char *)segs + (size_t)(i) * stride))[1])
    if (e <= a || n <= 0) return 0;
    int lo = 0, hi = n - 1, k = -1;   // the last segment starting at or before a
    while (lo <= hi) { int m = lo + (hi - lo) / 2; if (VKP_LO(m) <= a) { k = m; lo = m + 1; } else hi = m - 1; }
    if (k < 0 || a >= VKP_HI(k)) return 0;
    int j = k;
    while (VKP_HI(j) < e) { if (j + 1 >= n || VKP_LO(j + 1) != VKP_HI(j)) return 0; j++; }
    *k0 = k; *k1 = j;
    return j - k + 1;
#undef VKP_LO
#undef VKP_HI
}
typedef struct { uint64_t id; uintptr_t a, e; const char *why; } vkp_request;

// Plan without consuming anything. Requests arrive in arbitrary order, so
// a later bridge may connect a range we skipped on the first pass.
static inline vkp_request vkp_batch(vkp_request q, const vkp_request *pending, int n, uint64_t limit) {
    int changed;
    do {
        changed = 0;
        for (int i = 0; i < n; i++) {
            const vkp_request *r = &pending[i];
            if (r->id != q.id || r->a > q.e || r->e < q.a || r->a >= r->e) continue;
            uintptr_t a = r->a < q.a ? r->a : q.a, e = r->e > q.e ? r->e : q.e;
            if ((a != q.a || e != q.e) && e - a <= limit) {
                q.a = a; q.e = e; changed = 1;
            }
        }
    } while (changed);
    return q;
}

// Only after the new segment exists. A refused batch leaves the other
// requests intact, including ones whose smaller allocations can still fit.
static inline int vkp_retire(vkp_request *queue, int n, uint64_t id, uintptr_t lo, uintptr_t hi) {
    int kept = 0;
    for (int i = 0; i < n; i++) {
        if (queue[i].id == id && queue[i].a >= lo && queue[i].e <= hi) continue;
        queue[kept++] = queue[i];
    }
    return kept;
}

// Every segment base in this contiguous range was replaced. One pool
// takes exactly one reference, regardless of how many parts it held.
static inline int vkp_replace(uintptr_t *bases, int *n, uintptr_t lo, uintptr_t hi) {
    int w = 0;
    for (int i = 0; i < *n; i++)
        if (bases[i] < lo || bases[i] >= hi) bases[w++] = bases[i];
    if (w == *n) return 0;
    bases[w++] = lo;
    *n = w;
    return 1;
}

// The per-thread record of an ask with nothing left to do (vka_mem.c t_neg) holds for a later ask only if that record's ask did all
// the later one needs: an ask that only placed (mtl_pool_place: a texture's storage) leaves a range across two parts not joined, so a joining ask of the same range
// (the same texture as a linear or buffer texture, its address, a command naming it) must not be answered from it. rec_join / join: 1 = the ask joins
static inline int vkp_neg_hit(uint64_t rec_gen, uint64_t rec_a, uint64_t rec_e, int rec_join, uint64_t gen, uint64_t a, uint64_t e, int join) {
    return rec_gen == gen && a >= rec_a && e <= rec_e && (rec_join || !join);
}
#endif
