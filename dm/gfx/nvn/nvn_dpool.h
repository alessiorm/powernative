// The descriptor pools' ranges in the host's texture and sampler tables (hle_nvn.c "Descriptor pools"): each pool gets a base, its registrations go to base + ID, so two pools
// that use the same IDs do not meet. Free of locks and of NVN, so dm/host/tests/t_nvn_dpool.c can check it; the caller holds its lock.
#ifndef NVN_DPOOL_H
#define NVN_DPOOL_H

#define NVN_NDPOOL 16
typedef struct { const void *pool; int base, cap, count; } nvn_dpool_ent;   // cap: rounded range size; count: live guest slots; pool NULL: a free range
typedef struct { nvn_dpool_ent e[NVN_NDPOOL]; int n, next; } nvn_dpool_tab;   // n ranges made, next: where a new one starts (the table's size)

// Reserve the all-ones 20-bit texture ID for overflow in multi-pool numbering. A full-size
// texture pool at base zero can address its last slot directly. The replay's sampler table has 16K slots.
static inline int nvn_dpool_add(nvn_dpool_tab *t, const void *pool, int n, int tex) {
    const int limit = tex ? (1 << 20) : (1 << 14);
    if (!pool || n <= 0 || n > (tex ? limit : 4096)) return -1;
    int need = (n + 255) & ~255, fit = -1;
    for (int i = 0; i < t->n; i++) {
        nvn_dpool_ent *e = &t->e[i];
        int fits = e->cap >= need && n <= limit - e->base - (tex && e->base != 0);
        if (e->pool == pool) {
            if (!fits) return -1;
            e->count = n;
            return e->base;
        }
        if (!e->pool && fits &&
            (fit < 0 || e->cap < t->e[fit].cap)) fit = i;
    }
    if (fit >= 0) { t->e[fit].pool = pool; t->e[fit].count = n; return t->e[fit].base; }
    if (t->n == NVN_NDPOOL || n > limit - t->next - (tex && t->next != 0)) return -1;
    t->e[t->n++] = (nvn_dpool_ent){pool, t->next, need, n}; t->next += need;
    return t->e[t->n - 1].base;
}
static inline int nvn_dpool_slot(const nvn_dpool_tab *t, const void *pool, int id) {
    if (!pool || id < 0) return -1;
    for (int i = 0; i < t->n; i++)
        if (t->e[i].pool == pool && id < t->e[i].count) return t->e[i].base + id;
    return -1;
}
static inline int nvn_dpool_find(const nvn_dpool_tab *t, const void *pool) {   // its base; 0 when it has none
    if (!pool) return 0;
    for (int i = 0; i < t->n; i++) if (t->e[i].pool == pool) return t->e[i].base;
    return 0;
}
// nvnTexturePoolFinalize / nvnSamplerPoolFinalize: the pool's range is free for a later pool (kept at its place: the table does not shrink)
static inline void nvn_dpool_release(nvn_dpool_tab *t, const void *pool) { for (int i = 0; i < t->n; i++) if (t->e[i].pool == pool) { t->e[i].pool = 0; return; } }
#endif
