// The pipeline dedup table (vka_guest.c "Pipelines made again"): graphics pipelines by key (the create info serialized by vka_guest.c pd_key), each pipeline's
// references from the game, and an index from each shader module and pipeline layout to the entries that name it. The index makes the work of a module's or
// layout's destroy the number of entries that name it: the table had to look at every one of its 32,768 chains, under its lock, at each destroy. An entry leaves the
// lookup when a module or layout it names is destroyed, before the driver's destroy, so a handle value the driver gives out again later never finds an old entry.
// Free of Vulkan and Android (handles are 64-bit values, 0 none), so the host test (dm/host/tests/t_android_pdtab.c) can run it, also from several threads.
#ifndef VKA_PDTAB_H
#define VKA_PDTAB_H
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { PDT_NB = 32768, PDT_CAP = 16384, PDT_MAXMOD = 8, PDT_MAXH = PDT_MAXMOD + 1 };
enum { PDT_MOD = 0, PDT_LAYOUT = 1 };   // the two kinds of handle an entry names (each kind its own index: two kinds may share a value)
// The result of pdt_create: the game gets an entry's pipeline (HIT, RACE: another thread put the same key first, the one made here is given back), a new one put in
// the table (NEW), one made and not kept (FULL: the table is full; NOMEM: no memory), or the driver's error (FAIL)
enum { PDT_HIT, PDT_NEW, PDT_RACE, PDT_FULL, PDT_NOMEM, PDT_FAIL };

// An open-addressing map of 64-bit keys (0 never a key, ~0 a deleted slot) to 64-bit values; under the table's lock
typedef struct { uint64_t *k, *v; uint32_t cap, n, dead; } pdt_map;
static inline uint64_t pdt_mix(uint64_t k) { k ^= k >> 33; k *= 0xff51afd7ed558ccdull; k ^= k >> 33; return k; }
static inline int pdt_map_find(const pdt_map *m, uint64_t k) {
    if (!m->cap) return -1;
    for (uint32_t i = (uint32_t)pdt_mix(k) & (m->cap - 1);; i = (i + 1) & (m->cap - 1)) {
        if (m->k[i] == k) return (int)i;
        if (!m->k[i]) return -1;
    }
}
static inline int pdt_map_put(pdt_map *m, uint64_t k, uint64_t v) {   // 0 done, -1 no memory (the map as it was)
    int f = pdt_map_find(m, k); if (f >= 0) { m->v[f] = v; return 0; }
    if ((m->n + 1) * 4 > m->cap * 3) {
        pdt_map o = *m, g = {0};
        g.cap = o.cap ? o.cap * 2 : 256;
        if (o.cap && (o.n - o.dead) * 4 < o.cap) g.cap = o.cap;   // mostly deleted slots: rebuilt at the same size
        if (!(g.k = calloc(g.cap, 8)) || !(g.v = calloc(g.cap, 8))) { free(g.k); free(g.v); return -1; }
        for (uint32_t i = 0; i < o.cap; i++) if (o.k[i] && o.k[i] != ~0ull) {
            uint32_t j = (uint32_t)pdt_mix(o.k[i]) & (g.cap - 1); while (g.k[j]) j = (j + 1) & (g.cap - 1);
            g.k[j] = o.k[i]; g.v[j] = o.v[i]; g.n++; }
        free(o.k); free(o.v); *m = g;
    }
    for (uint32_t i = (uint32_t)pdt_mix(k) & (m->cap - 1);; i = (i + 1) & (m->cap - 1))
        if (!m->k[i]) { m->k[i] = k; m->v[i] = v; m->n++; return 0; }
}
static inline void pdt_map_del(pdt_map *m, uint64_t k) { int f = pdt_map_find(m, k); if (f >= 0) { m->k[f] = ~0ull; m->v[f] = 0; m->dead++; } }
static inline void pdt_map_free(pdt_map *m) { free(m->k); free(m->v); memset(m, 0, sizeof *m); }

// The modules and layout a key names (pd_key fills it)
typedef struct { uint64_t layout, mod[PDT_MAXMOD]; uint32_t nmod; } pdt_names;
struct pdt_ent;
typedef struct pdt_link { struct pdt_link *prev, *next; struct pdt_ent *e; } pdt_link;   // one entry in the list of one handle
typedef struct pdt_ent {
    struct pdt_ent *next; uint64_t h, pipe;   // chain, key hash, its pipeline
    uint32_t nh; uint8_t kind[PDT_MAXH]; uint64_t hd[PDT_MAXH]; pdt_link lk[PDT_MAXH];   // the distinct handles it names, each with its link
    size_t n; uint8_t key[];
} pdt_ent;
typedef struct { uint64_t refs; pdt_ent *ent; } pdt_ref;   // a pipeline of the table: the game's references, its entry (NULL once out of the lookup)
// mu: everything below. n: entries; live: pipelines held through the table; looked: entries the drops looked at (the test's measure of their work)
typedef struct { pthread_mutex_t mu; pdt_ent **tab; uint32_t n; uint64_t live, looked; pdt_map refs, by[2]; } pdt;

static inline int pdt_init(pdt *t) {   // 0 done
    memset(t, 0, sizeof *t); pthread_mutex_init(&t->mu, NULL);
    return (t->tab = calloc(PDT_NB, sizeof *t->tab)) ? 0 : -1;
}
static inline pdt_ent *pdt_find(const pdt *t, uint64_t h, const uint8_t *k, size_t n) {   // under mu
    for (pdt_ent *e = t->tab[h & (PDT_NB - 1)]; e; e = e->next) if (e->h == h && e->n == n && !memcmp(e->key, k, n)) return e;
    return NULL;
}
static inline void pdt_link_out(pdt *t, pdt_ent *e, uint32_t i) {   // under mu: the entry out of handle i's list
    pdt_link *l = &e->lk[i]; pdt_map *m = &t->by[e->kind[i]];
    if (l->prev) l->prev->next = l->next;
    else if (l->next) { int f = pdt_map_find(m, e->hd[i]); if (f >= 0) m->v[f] = (uint64_t)(uintptr_t)l->next; }   // (the key is there: no growth)
    else pdt_map_del(m, e->hd[i]);
    if (l->next) l->next->prev = l->prev;
    l->prev = l->next = NULL;
}
static inline int pdt_link_in(pdt *t, pdt_ent *e, uint32_t i) {   // under mu: at the head of handle i's list; -1 no memory (not linked)
    pdt_map *m = &t->by[e->kind[i]]; int f = pdt_map_find(m, e->hd[i]);
    pdt_link *l = &e->lk[i], *head = f >= 0 ? (pdt_link *)(uintptr_t)m->v[f] : NULL;
    if (f >= 0) m->v[f] = (uint64_t)(uintptr_t)l; else if (pdt_map_put(m, e->hd[i], (uint64_t)(uintptr_t)l)) return -1;
    l->e = e; l->prev = NULL; l->next = head; if (head) head->prev = l;
    return 0;
}
// Under mu: the entry out of its chain and every list, its pipeline's reference no longer pointing at it, freed (its pipeline stays while the game holds it)
static inline void pdt_unlink(pdt *t, pdt_ent *e) {
    pdt_ent **pp = &t->tab[e->h & (PDT_NB - 1)]; while (*pp && *pp != e) pp = &(*pp)->next;
    if (*pp) *pp = e->next;
    for (uint32_t i = 0; i < e->nh; i++) pdt_link_out(t, e, i);
    int f = pdt_map_find(&t->refs, e->pipe); if (f >= 0) ((pdt_ref *)(uintptr_t)t->refs.v[f])->ent = NULL;
    t->n--; free(e);
}
// A new entry for key k, naming nm, not yet in the table; NULL no memory
static inline pdt_ent *pdt_new(uint64_t h, const uint8_t *k, size_t n, const pdt_names *nm, uint64_t pipe) {
    pdt_ent *e = calloc(1, sizeof *e + n); if (!e) return NULL;
    e->h = h; e->pipe = pipe; e->n = n; memcpy(e->key, k, n);
    for (uint32_t i = 0; i <= nm->nmod && i < PDT_MAXH; i++) {
        uint64_t v = i < nm->nmod ? nm->mod[i] : nm->layout; uint8_t kd = i < nm->nmod ? PDT_MOD : PDT_LAYOUT; int seen = !v;
        for (uint32_t j = 0; j < e->nh && !seen; j++) seen = e->kind[j] == kd && e->hd[j] == v;   // (one module in two stages: one link)
        if (!seen) { e->kind[e->nh] = kd; e->hd[e->nh] = v; e->nh++; }
    }
    return e;
}

// The game's create with key k: an entry's pipeline (a reference more), else one made by make with the lock released and put in the table. make: the driver's
// create (its VkResult, 0 done); unmake: the driver's destroy, for a pipeline another thread made first with the same key. *res: make's result (PDT_FAIL)
static inline int pdt_create(pdt *t, uint64_t h, const uint8_t *k, size_t n, const pdt_names *nm, int (*make)(void *ctx, uint64_t *pipe),
                             void (*unmake)(void *ctx, uint64_t pipe), void *ctx, uint64_t *out, int *res) {
    *res = 0;
    pthread_mutex_lock(&t->mu);
    pdt_ent *e = pdt_find(t, h, k, n);
    if (e) { int f = pdt_map_find(&t->refs, e->pipe); if (f >= 0) ((pdt_ref *)(uintptr_t)t->refs.v[f])->refs++; *out = e->pipe; }
    pthread_mutex_unlock(&t->mu);
    if (e) return PDT_HIT;
    uint64_t p = 0; int r = make(ctx, &p);
    if (r || !p) { *out = p; *res = r; return PDT_FAIL; }
    pdt_ent *ne = pdt_new(h, k, n, nm, p); pdt_ref *nr = malloc(sizeof *nr); uint64_t dup = 0; int st;
    pthread_mutex_lock(&t->mu);
    pdt_ent *o = pdt_find(t, h, k, n);
    if (o) { int f = pdt_map_find(&t->refs, o->pipe); if (f >= 0) ((pdt_ref *)(uintptr_t)t->refs.v[f])->refs++; dup = p; p = o->pipe; st = PDT_RACE; }
    else if (!ne || !nr) st = PDT_NOMEM;
    else if (t->n >= PDT_CAP) st = PDT_FULL;   // full: made as asked from now on, the entries there kept
    else {
        uint32_t i = 0; while (i < ne->nh && !pdt_link_in(t, ne, i)) i++;
        if (i < ne->nh || pdt_map_put(&t->refs, p, (uint64_t)(uintptr_t)nr)) { while (i--) pdt_link_out(t, ne, i); st = PDT_NOMEM; }
        else { ne->next = t->tab[h & (PDT_NB - 1)]; t->tab[h & (PDT_NB - 1)] = ne; t->n++; nr->refs = 1; nr->ent = ne; t->live++; ne = NULL; nr = NULL; st = PDT_NEW; }
    }
    pthread_mutex_unlock(&t->mu);
    free(ne); free(nr);
    if (dup) unmake(ctx, dup);
    *out = p; return st;
}
// The game's destroy of pipeline p: -1 not one of the table's (the driver's destroy now), 0 still referenced, 1 its last reference (out of the table: the driver's destroy now)
static inline int pdt_release(pdt *t, uint64_t p) {
    pthread_mutex_lock(&t->mu);
    int f = pdt_map_find(&t->refs, p);
    if (f < 0) { pthread_mutex_unlock(&t->mu); return -1; }
    pdt_ref *r = (pdt_ref *)(uintptr_t)t->refs.v[f];
    if (--r->refs) { pthread_mutex_unlock(&t->mu); return 0; }
    pdt_map_del(&t->refs, p); t->live--;
    if (r->ent) pdt_unlink(t, r->ent);
    pthread_mutex_unlock(&t->mu);
    free(r); return 1;
}
// The entries that name handle v of this kind (a module or layout the game destroys) out of the lookup; how many
static inline uint64_t pdt_drop(pdt *t, uint64_t v, int kind) {
    uint64_t n = 0; if (!v) return 0;
    pthread_mutex_lock(&t->mu);
    for (;;) {
        int f = pdt_map_find(&t->by[kind], v); if (f < 0) break;
        pdt_link *l = (pdt_link *)(uintptr_t)t->by[kind].v[f];
        t->looked++; pdt_unlink(t, l->e); n++;   // (the head goes: the list's next one becomes the head)
    }
    pthread_mutex_unlock(&t->mu);
    return n;
}
// Every entry out of the lookup (vkDestroyDevice); how many
static inline uint64_t pdt_drop_all(pdt *t) {
    uint64_t n = 0;
    pthread_mutex_lock(&t->mu);
    for (uint32_t i = 0; i < PDT_NB && t->n; i++) while (t->tab[i]) { pdt_unlink(t, t->tab[i]); n++; }
    pthread_mutex_unlock(&t->mu);
    return n;
}
#endif
