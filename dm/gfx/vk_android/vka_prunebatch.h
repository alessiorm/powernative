// The texture cache prune's texture IDs in one registry pass (vka_tex.c vka_tex_prune_locked, DM_VK_PRUNE_BATCH), free of Vulkan so the Mac's unit test
// (dm/host/tests/t_android_prunebatch.c) can check it. An evicted image's texture IDs are written again at the next submission (redirty_ids), and finding them is a pass over
// the whole texture registry. One pass per evicted image made a prune cost (images evicted) x (registry size): Mario Kart World evicts hundreds of images a prune from a
// registry of tens of thousands of IDs. Here the IDs of every candidate are found in one pass before the evictions (vkpb_note for each registered ID with the image its serial
// maps to now), the evicted images are noted as they go (vkpb_evict), and afterwards the IDs whose image went are the ones written again (vkpb_finish).
//
// Why that is the per-image set. The per-image way writes, at eviction k, the IDs whose serial maps to candidate X_k in the map as it is then. The batch writes the IDs whose
// serial mapped to X_k at the registry pass. They are the same IDs when, between the pass and X_k's eviction, (a) the registry did not change and (b) the only map changes were
// removals of entries naming an image other than X_k: such a removal neither adds nor removes an entry naming X_k. In vka_tex.c the pass, the evictions and vkpb_finish run in
// one hold of g_tmu (vka_tex_prune_locked never lets it go), and every registry write (treg, through treg_add) and map write (map_put, map_del, map_del_im, and
// vka_tex_drop_pool's own vksm_del_im) is made under g_tmu, so only the eviction loop itself could change them. Its body writes no registry entry, and its one map writer is
// the eviction: map_del_im(X) (X's own entries), then img_let_go_locked(X): X taken off the parking list (park_del, no map write; a parked image's entries went when it was
// parked) or refs = 1, unref_locked(X). For a candidate, unref_locked(X) removes nothing else: its park branch needs g_park_ok (set only around the Finalize path's unref_locked, never
// during a prune); its own map_del_im(X) finds no entry left; its level-child branch (unref_locked(X->par), which can let the parent go and remove the parent's entries) needs
// X->par, and a level child is never live (level_child makes it inited, and only an image not inited is live_add'ed), so never a candidate (candidates come from g_live, and a
// parent with children is skipped: im->nkids); vka_after may run img_destroy(X) at once, which frees X's views and memory and touches no map. So (a) and (b) hold, and an
// evicted image's own entries go only after the point where the per-image way reads them.
//
// The proof is also checked as the prune runs: vka_tex.c counts every write of a map entry and of a registered ID's serial (g_tex_writes, in map_put, map_del, map_del_im,
// vka_tex_drop_pool's removal and treg), and the batch notes the count before the registry pass (vkpb_seal; checked again after it) and after each evicted image's own removal (vkpb_owned). Before the next eviction the count must be the same
// (vkpb_evict). When it is not, a map or registry write other than an evicted image's own removal happened (a serial bound to another image, or another image's entries removed as a
// side effect), and that eviction and the rest of the prune go the per-image way, which reads the map as it is; the IDs of the images evicted before still come from the pass
// (they were right at their eviction). The same for an image that is not a candidate, or no room left to note it: asserted with a [RED] line, never dropped silently.
// What the check cannot see: a write of g_smap or of a registered serial made other than at those counted sites (every one in vka_tex.c is; a new writer must count
// too), and anything inside an evicted image's own removal, which vksm_del_im limits to that image's entries. It guards the proof against the writes it counts.
//
// Images are kept as integer keys (uintptr_t), taken while the image is live (vkpb_cand, vkpb_note, vkpb_evict): an evicted image may be freed at once, and vkpb_finish
// compares only the keys, never a pointer to a freed image. No two keys stand for different images: every candidate was live when the candidates were taken, so their
// addresses are distinct, an ID is noted only for a candidate and only in the pass, and no image is made from the pass to vkpb_finish (nothing in the loop allocates one),
// so no address is reused within one prune.
// Mechanism from the D2N fork (MIT); written here with a sorted candidate list instead of a flag in the image, so vka_img is unchanged
#ifndef VKA_PRUNEBATCH_H
#define VKA_PRUNEBATCH_H
#include <stdint.h>
#include <stdlib.h>
#include <limits.h>

#ifndef VKPB_REALLOC
#define VKPB_REALLOC realloc   // (the unit test makes it fail)
#endif

typedef uintptr_t vkpb_key;
typedef struct { int id; vkpb_key im; } vkpb_id;
typedef struct {
    vkpb_key *cand; int ncand, ccap;   // the prune's candidates, sorted by key once the registry pass starts
    vkpb_id *ids; int nids, icap;      // the registered texture IDs that name a candidate (registry order)
    vkpb_key *gone; int ngone, gcap;   // the candidates evicted the batch way, sorted by vkpb_finish
    int nmax;                          // the candidates vkpb_begin took room for (the arrays may hold more)
    uint64_t writes;                   // the map and registry write count the batch accounts for (vkpb_seal, vkpb_owned)
    int bad, sorted, closed;           // bad: an allocation failed, the whole prune goes the per-image way (vkpb_ok); closed: the per-image way from that eviction on (vkpb_evict)
    int why;                           // why it closed (VKPB_*), for the caller's log
} vkpb;
enum { VKPB_OPEN = 0, VKPB_MAP_WRITE = 1, VKPB_NOT_CAND = 2, VKPB_NO_ROOM = 3 };

static inline vkpb_key vkpb_k(const void *im) { return (vkpb_key)im; }   // (only for an image that is live now)
static inline int vkpb_key_cmp(const void *a, const void *b) {
    vkpb_key x = *(const vkpb_key *)a, y = *(const vkpb_key *)b;
    return x < y ? -1 : x > y;
}
// A block of at least need elements of elem bytes in place of p (whose room is *cap): the grown block, with *cap its room; NULL without memory or on a size that overflows,
// with p (still valid) and *cap as they were. Only for *cap < need (vkpb_room first). It returns the block instead of writing through a void ** so no caller's typed pointer
// is accessed as a void * (C's aliasing rules); the caller assigns it to its own pointer
static inline int vkpb_room(int cap, int need) { return cap >= need; }
static inline void *vkpb_grow(void *p, int *cap, int need, size_t elem) {
    int c = *cap > 0 ? *cap : 256;
    while (c < need) { if (c > INT_MAX / 2) { c = need; break; } c *= 2; }
    if (elem == 0 || (size_t)c > SIZE_MAX / elem) return NULL;
    void *q = VKPB_REALLOC(p, (size_t)c * elem);
    if (q) *cap = c;
    return q;
}
// A new prune of up to n candidates, then vkpb_cand for each: 1, or 0 when memory ran out (b->bad)
static inline int vkpb_begin(vkpb *b, int n) {
    b->ncand = b->nids = b->ngone = 0; b->bad = 0; b->sorted = 0; b->closed = 0; b->why = VKPB_OPEN; b->writes = 0;
    if (n < 0) n = 0;
    b->nmax = n;
    if (!vkpb_room(b->ccap, n)) { vkpb_key *q = vkpb_grow(b->cand, &b->ccap, n, sizeof *b->cand); if (!q) { b->bad = 1; return 0; } b->cand = q; }
    if (!vkpb_room(b->gcap, n)) { vkpb_key *q = vkpb_grow(b->gone, &b->gcap, n, sizeof *b->gone); if (!q) { b->bad = 1; return 0; } b->gone = q; }
    return 1;
}
static inline void vkpb_cand(vkpb *b, const void *im) {
    if (b->bad) return;
    if (b->ncand >= b->nmax) { b->bad = 1; return; }   // (more candidates than vkpb_begin took: the per-image way, never a candidate left out)
    b->cand[b->ncand++] = vkpb_k(im); b->sorted = 0;
}
static inline int vkpb_is_cand_key(const vkpb *b, vkpb_key k) {
    return k && b->ncand && b->sorted && bsearch(&k, b->cand, (size_t)b->ncand, sizeof *b->cand, vkpb_key_cmp) != NULL;
}
static inline void vkpb_sort(vkpb *b) { if (!b->sorted) { if (b->ncand > 1) qsort(b->cand, (size_t)b->ncand, sizeof *b->cand, vkpb_key_cmp); b->sorted = 1; } }
// Registered texture ID id names image im now (the registry pass; im live): kept when im is a candidate
static inline void vkpb_note(vkpb *b, int id, const void *im) {
    if (b->bad) return;
    vkpb_sort(b);
    vkpb_key k = vkpb_k(im);
    if (!vkpb_is_cand_key(b, k)) return;
    if (b->nids == INT_MAX) { b->bad = 1; return; }   // (bounded by the registry's size, an int; never reached)
    if (!vkpb_room(b->icap, b->nids + 1)) { vkpb_id *q = vkpb_grow(b->ids, &b->icap, b->nids + 1, sizeof *b->ids); if (!q) { b->bad = 1; return; } b->ids = q; }
    b->ids[b->nids].id = id; b->ids[b->nids].im = k; b->nids++;
}
static inline int vkpb_ok(const vkpb *b) { return !b->bad; }
// Before the registry pass (sorts the candidates): writes = the write count now; the caller checks after the pass that it has not moved
static inline void vkpb_seal(vkpb *b, uint64_t writes) { vkpb_sort(b); b->writes = writes; }
// Before evicting im (live); writes = the map's write count now. 1: the batch way, im noted (the caller removes im's own entries, then vkpb_owned, then lets im go without
// writing its IDs). 0: the per-image way for im and every later eviction of this prune (b->why says why); the IDs of the images noted before are still vkpb_finish's
static inline int vkpb_evict(vkpb *b, const void *im, uint64_t writes) {
    if (b->bad || b->closed) return 0;
    int why = writes != b->writes ? VKPB_MAP_WRITE : !vkpb_is_cand_key(b, vkpb_k(im)) ? VKPB_NOT_CAND : b->ngone >= b->nmax ? VKPB_NO_ROOM : VKPB_OPEN;
    if (why) { b->closed = 1; b->why = why; return 0; }
    b->gone[b->ngone++] = vkpb_k(im);
    return 1;
}
// The evicted image's own entries are out of the map; writes = the count after that removal (what the batch accounts for)
static inline void vkpb_owned(vkpb *b, uint64_t writes) { b->writes = writes; }
// After the evictions: emit(id, ctx) for every noted ID whose image was evicted the batch way; the number emitted. Compares keys only
static inline int vkpb_finish(vkpb *b, void (*emit)(int id, void *ctx), void *ctx) {
    if (b->bad || !b->ngone || !b->nids) return 0;
    if (b->ngone > 1) qsort(b->gone, (size_t)b->ngone, sizeof *b->gone, vkpb_key_cmp);
    int n = 0;
    for (int i = 0; i < b->nids; i++)
        if (bsearch(&b->ids[i].im, b->gone, (size_t)b->ngone, sizeof *b->gone, vkpb_key_cmp)) { emit(b->ids[i].id, ctx); n++; }
    return n;
}
static inline void vkpb_free(vkpb *b) { free(b->cand); free(b->ids); free(b->gone); b->cand = NULL; b->ids = NULL; b->gone = NULL; b->ccap = b->icap = b->gcap = 0; b->ncand = b->nids = b->ngone = 0; }

// DM_VK_PRUNE_BATCH_CHECK: two lists of texture IDs compared as sets (sorted here; repeats count once). 0 when they are the same set; else how many IDs are in one and not the
// other, with the smallest ID only in a (*only_a; -1: none) and only in b (*only_b)
static inline int vkpb_int_cmp(const void *a, const void *b) { int x = *(const int *)a, y = *(const int *)b; return x < y ? -1 : x > y; }
static inline int vkpb_set_diff(int *a, int na, int *b, int nb, int *only_a, int *only_b) {
    if (na > 1) qsort(a, (size_t)na, sizeof *a, vkpb_int_cmp);
    if (nb > 1) qsort(b, (size_t)nb, sizeof *b, vkpb_int_cmp);
    *only_a = *only_b = -1; int d = 0, i = 0, j = 0;
    while (i < na || j < nb) {
        if (i < na && i > 0 && a[i] == a[i - 1]) { i++; continue; }
        if (j < nb && j > 0 && b[j] == b[j - 1]) { j++; continue; }
        if (j >= nb || (i < na && a[i] < b[j])) { if (*only_a < 0) *only_a = a[i]; d++; i++; }
        else if (i >= na || b[j] < a[i]) { if (*only_b < 0) *only_b = b[j]; d++; j++; }
        else { i++; j++; }
    }
    return d;
}
#endif
