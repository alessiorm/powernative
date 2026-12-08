// The texture cache prune's texture IDs in one registry pass (dm/gfx/vk_android/vka_prunebatch.h, vka_tex.c vka_tex_prune_locked, DM_VK_PRUNE_BATCH): on fixtures of a
// registry (texture ID -> serial), a serial -> image map and a prune's candidates, the IDs written again are the same set as the per-image way (redirty_ids before each
// eviction, then the evicted image's serials leave the map), whatever the eviction order, with candidates skipped or a prune cut short, with several IDs and serials per
// image, IDs of images that are not candidates, unregistered IDs and serials with no image; the one pass looks the map up once per ID instead of once per ID and image.
// The map can also change between evictions in ways vka_tex.c never makes (the review's cases: a serial bound to another existing candidate, a serial moved off a candidate
// to an image that is not one, another image's entries removed as a side effect, an image evicted that is not a candidate): the batch sees the map write (vkpb_evict) and
// goes the per-image way from there, so the set stays the per-image one. Evicted images are freed before vkpb_finish (it compares keys taken while they were live). An
// allocation that fails leaves the arrays as they were (vkpb_grow, which vka_tex.c's candidate array uses too). vkpb_set_diff is DM_VK_PRUNE_BATCH_CHECK's comparison
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail_alloc;   // 1: every realloc from now on fails; n > 1: n - 1 succeed, then they fail; 0: none fails
static void *test_realloc(void *p, size_t n) { if (fail_alloc > 0 && --fail_alloc == 0) { fail_alloc = 1; return NULL; } return realloc(p, n); }
#define VKPB_REALLOC test_realloc
#include "../../gfx/vk_android/vka_prunebatch.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { int serial; } img;              // a stand-in for vka_img (only its address matters)
enum { NID = 4096, NSER = 2048 };
static int reg[NID], nreg;                       // texture ID -> serial (0: not registered); IDs 1..nreg-1
static img *map[NSER];                           // serial -> image (NULL: none), as vka_tex.c's g_smap
static unsigned long long writes;                // vka_tex.c g_smap_writes: every map write
static long lookups;
static img *map_get(int s) { lookups++; return s > 0 && s < NSER ? map[s] : NULL; }
static void map_put(int s, img *im) { writes++; map[s] = im; }
static void map_del_im(const img *im) { int n = 0; for (int s = 0; s < NSER; s++) if (map[s] == im) { map[s] = NULL; n++; } if (n) writes++; }

static unsigned char want[NID], got[NID];
static void emit(int id, void *ctx) { (void)ctx; CHECK(!got[id], "texture ID %d emitted twice", id); got[id] = 1; }
static void redirty(const img *im, unsigned char *out) { for (int id = 1; id < nreg; id++) { if (!reg[id]) continue; img *e = map_get(reg[id]); if (e && e == im) out[id] = 1; } }

// A map write between evictions (what vka_tex.c's proof rules out; here to exercise the batch's check)
typedef enum { EV_REBIND, EV_DEL } ev_kind;
typedef struct { int before; ev_kind kind; int serial; img *to; const img *del; } event;   // before: made before the eviction with this index (in the order evicted)
static void apply(const event *ev, int nev, int k) {
    for (int i = 0; i < nev; i++) if (ev[i].before == k) {
        if (ev[i].kind == EV_REBIND) map_put(ev[i].serial, ev[i].to);
        else map_del_im(ev[i].del);
    }
}

// One prune both ways from the same map: order[] the images evicted, in that order; ev the map writes between evictions. Returns how many IDs the per-image way wrote again;
// the batch must write the same set. *closed: the batch went the per-image way part of the way
static int both_ways(img **order, int norder, img **cand, int ncand, const event *ev, int nev, int free_gone, const char *what, int *closed, long *lk_batch, long *lk_per) {
    img *saved[NSER]; memcpy(saved, map, sizeof map);
    // the per-image way (img_evict_locked: redirty_ids, then the image's serials leave the map)
    memset(want, 0, sizeof want); lookups = 0;
    for (int k = 0; k < norder; k++) { apply(ev, nev, k); redirty(order[k], want); map_del_im(order[k]); }
    *lk_per = lookups;
    // the one pass, as vka_tex.c vka_tex_prune_locked runs it
    memcpy(map, saved, sizeof map);
    unsigned char per_image_part[NID]; memset(per_image_part, 0, sizeof per_image_part); lookups = 0;
    vkpb b = {0};
    CHECK(vkpb_begin(&b, ncand), "%s: begin", what);
    for (int k = 0; k < ncand; k++) vkpb_cand(&b, cand[k]);
    vkpb_seal(&b, writes);
    for (int id = 1; id < nreg; id++) { if (!reg[id]) continue; img *e = map_get(reg[id]); if (e) vkpb_note(&b, id, e); }
    CHECK(vkpb_ok(&b), "%s: ok", what);
    for (int k = 0; k < norder; k++) {
        apply(ev, nev, k);
        if (vkpb_evict(&b, order[k], writes)) { map_del_im(order[k]); vkpb_owned(&b, writes); }
        else { redirty(order[k], per_image_part); map_del_im(order[k]); }   // (img_evict_locked)
    }
    *lk_batch = lookups;
    if (free_gone) for (int k = 0; k < norder; k++) { order[k]->serial = -1; free(order[k]); order[k] = NULL; }   // (img_destroy may run at once: finish sees keys only)
    memset(got, 0, sizeof got);
    vkpb_finish(&b, emit, NULL);
    int nwant = 0, ngot = 0, same = 1, first = -1;
    for (int id = 0; id < NID; id++) { got[id] |= per_image_part[id]; nwant += want[id]; ngot += got[id]; if (want[id] != got[id]) { same = 0; if (first < 0) first = id; } }
    CHECK(same, "%s: the same IDs written again (%d batch, %d per image, first differing ID %d)", what, ngot, nwant, first);
    *closed = b.closed;
    vkpb_free(&b);
    return nwant;
}

static unsigned rnd_s = 12345;
static unsigned rnd(void) { rnd_s = rnd_s * 1103515245u + 12345u; return (rnd_s >> 8) & 0xffffff; }
static int g_nclosed;

// A random fixture: nimg images, each with 0-3 serials and each serial with 0-4 registered IDs; ncand of them candidates (shuffled: the prune's LRU order is not address
// order); every skip_every-th refused (vktl_guard_ws); cut: the prune stops after that many evictions (-1: none); nev random map writes between evictions (0: as in vka_tex.c)
static void fixture(int nimg, int ncand, int skip_every, int cut, int free_gone, int nev, const char *what) {
    img **ims = calloc((size_t)nimg, sizeof *ims);
    memset(reg, 0, sizeof reg); memset(map, 0, sizeof map);
    int ns = 1, nid = 1;
    for (int i = 0; i < nimg; i++) {
        ims[i] = calloc(1, sizeof **ims);
        int nser = (int)(rnd() % 4);
        for (int s = 0; s < nser && ns < NSER; s++, ns++) {
            map[ns] = ims[i];
            int nids = (int)(rnd() % 5);
            for (int j = 0; j < nids && nid < NID; j++) reg[nid++] = ns;
        }
    }
    for (int j = 0; j < 64 && nid < NID; j++) reg[nid++] = NSER - 1 - j;   // registered serials with no image
    nid += 7;                                                               // and a gap of unregistered IDs
    nreg = nid > NID ? NID : nid;
    img **cand = calloc((size_t)ncand, sizeof *cand);
    for (int k = 0; k < ncand; k++) cand[k] = ims[k];
    for (int k = ncand - 1; k > 0; k--) { int j = (int)(rnd() % (unsigned)(k + 1)); img *t = cand[k]; cand[k] = cand[j]; cand[j] = t; }
    img **order = calloc((size_t)ncand + 1, sizeof *order); int norder = 0;
    for (int k = 0; k < ncand; k++) {
        if (cut >= 0 && norder >= cut) break;
        if (skip_every && k % skip_every == 0) continue;
        order[norder++] = cand[k];
    }
    event *ev = calloc((size_t)nev + 1, sizeof *ev);
    for (int i = 0; i < nev; i++) {
        ev[i].before = norder ? (int)(rnd() % (unsigned)norder) : 0;
        int s = 1 + (int)(rnd() % (unsigned)(ns - 1));
        switch (rnd() % 3) {
        case 0: ev[i].kind = EV_REBIND; ev[i].serial = s; ev[i].to = cand[rnd() % (unsigned)ncand]; break;                   // to a candidate (evicted or not, earlier or later)
        case 1: ev[i].kind = EV_REBIND; ev[i].serial = s; ev[i].to = ims[ncand + rnd() % (unsigned)(nimg - ncand)]; break;   // to an image that is not a candidate
        default: ev[i].kind = EV_DEL; ev[i].del = ims[rnd() % (unsigned)nimg]; break;                                         // an image's entries out as a side effect
        }
    }
    int closed; long lb, lp;
    free_gone = free_gone && !nev;   // (a map write may name an evicted image: kept for those)
    if (free_gone) for (int k = 0; k < norder; k++) for (int i = 0; i < nimg; i++) if (ims[i] == order[k]) { ims[i] = NULL; break; }   // (both_ways frees them, while live here)
    int n = both_ways(order, norder, cand, ncand, ev, nev, free_gone, what, &closed, &lb, &lp);
    if (!nev && norder > 1) CHECK(lb * 2 <= lp && !closed, "%s: %ld map lookups in one pass, %ld per image; closed %d", what, lb, lp, closed);
    g_nclosed += closed;
    printf("  %s: %d evicted, %d texture IDs written again; map lookups %ld one pass, %ld per image%s\n", what, norder, n, lb, lp, closed ? " (per image after a map write)" : "");
    for (int i = 0; i < nimg; i++) free(ims[i]);
    free(ims); free(cand); free(order); free(ev);
}

// The review's cases, by hand: images A, B (candidates), C (not one); serial S named by texture IDs 42 and 45, B's serial by 43, C's by 44
static void review_cases(void) {
    for (int c = 0; c < 4; c++) {
        img *A = calloc(1, sizeof *A), *B = calloc(1, sizeof *B), *C = calloc(1, sizeof *C);
        memset(reg, 0, sizeof reg); memset(map, 0, sizeof map); nreg = 64;
        enum { S = 10, SB = 11, SC = 12 };
        map[S] = A; map[SB] = B; map[SC] = C; reg[42] = S; reg[43] = SB; reg[44] = SC; reg[45] = S;
        img *cand[2] = {A, B}; int closed, n; long lb, lp; const char *what;
        if (c == 0) {   // S rebound from A to existing candidate B, then B evicted, A kept: the per-image way writes 42 and 45 (they name B then) and 43; so must the batch
            event ev[1] = {{0, EV_REBIND, S, B, NULL}}; img *order[1] = {B}; what = "serial S rebound from A to candidate B, B evicted, A kept";
            n = both_ways(order, 1, cand, 2, ev, 1, 0, what, &closed, &lb, &lp);
            CHECK(n == 3 && got[42] && got[45] && got[43] && closed, "%s: IDs 42, 43, 45 (%d)", what, n);
        } else if (c == 1) {   // the converse: S moved off A to C before A is evicted: 42 and 45 are not A's any more, neither way writes them
            event ev[1] = {{0, EV_REBIND, S, C, NULL}}; img *order[1] = {A}; what = "serial S moved off candidate A to C, A evicted";
            n = both_ways(order, 1, cand, 2, ev, 1, 0, what, &closed, &lb, &lp);
            CHECK(n == 0 && !got[42] && !got[45] && closed, "%s: nothing written (%d)", what, n);
        } else if (c == 2) {   // B evicted the batch way, then a side effect removes C's entries (C is not a candidate), then A per image; 44 written by neither way
            event ev[1] = {{1, EV_DEL, 0, NULL, C}}; img *order[2] = {B, A}; what = "C's entries removed as a side effect between evictions (both freed before finish)";
            n = both_ways(order, 2, cand, 2, ev, 1, 1, what, &closed, &lb, &lp);
            CHECK(n == 3 && got[42] && got[43] && got[45] && !got[44] && closed, "%s: IDs 42, 43, 45 (%d)", what, n);
            A = B = NULL;   // (freed by both_ways)
        } else {   // an image that is not a candidate evicted: asserted (the batch closes, VKPB_NOT_CAND), its IDs and the rest written the per-image way
            img *order[2] = {A, C}; what = "an image that is not a candidate evicted";
            n = both_ways(order, 2, cand, 2, NULL, 0, 0, what, &closed, &lb, &lp);
            CHECK(n == 3 && got[42] && got[45] && got[44] && closed, "%s: IDs 42, 44, 45 (%d)", what, n);
        }
        printf("  %s: %d texture IDs written again, ok\n", what, n);
        free(A); free(B); free(C);
    }
    // the reason recorded: a map write, not a candidate, no room
    { vkpb b = {0}; img a = {1}, x = {2};
      CHECK(vkpb_begin(&b, 1), "begin"); vkpb_cand(&b, &a); vkpb_seal(&b, 5);
      CHECK(!vkpb_evict(&b, &a, 6) && b.closed && b.why == VKPB_MAP_WRITE, "a map write: closed");
      CHECK(vkpb_begin(&b, 1), "begin"); vkpb_cand(&b, &a); vkpb_seal(&b, 5);
      CHECK(!vkpb_evict(&b, &x, 5) && b.why == VKPB_NOT_CAND, "not a candidate: closed");
      CHECK(!vkpb_evict(&b, &a, 5), "closed stays closed for the rest of the prune");
      CHECK(vkpb_begin(&b, 1), "begin"); vkpb_cand(&b, &a); vkpb_seal(&b, 5);
      CHECK(vkpb_evict(&b, &a, 5) && b.ngone == 1, "a candidate: noted");
      CHECK(!vkpb_evict(&b, &a, 5) && b.why == VKPB_NO_ROOM, "more evictions than candidates: no room, closed");
      vkpb_cand(&b, &x); CHECK(!vkpb_ok(&b), "more candidates than begin took: bad, not left out silently");
      vkpb_free(&b); }
}

// Allocation failures: the array keeps its pointer and capacity (vkpb_grow; vka_tex.c's candidate array uses it), and a batch without memory says so (the per-image way)
static void alloc_cases(void) {
    int *p = NULL, cap = 0, *q = NULL;
    CHECK(!vkpb_room(cap, 10) && (q = vkpb_grow(p, &cap, 10, sizeof *p)) && cap == 256, "grow from empty");
    p = q; p[0] = 7; int *old = p;
    CHECK(vkpb_room(cap, 200), "room: no grow needed");
    fail_alloc = 1;
    CHECK(!vkpb_grow(p, &cap, 1000, sizeof *p), "grow fails");
    CHECK(p == old && cap == 256 && p[0] == 7, "a failed grow leaves the pointer, the capacity and the content");
    fail_alloc = 0;
    CHECK((q = vkpb_grow(p, &cap, 1000, sizeof *p)) && cap == 1024 && q[0] == 7, "grow after a failure");
    p = q;
    CHECK(!vkpb_grow(p, &cap, INT_MAX, (size_t)-1 / 2) && cap == 1024, "a size that overflows: refused, nothing changed");
    free(p);
    vkpb b = {0}; img ims[4];
    fail_alloc = 2;   // the candidates' array made, the evicted ones' not
    CHECK(!vkpb_begin(&b, 4) && !vkpb_ok(&b), "begin without memory: bad");
    fail_alloc = 0;
    CHECK(vkpb_begin(&b, 4) && vkpb_ok(&b), "begin again");
    for (int i = 0; i < 4; i++) vkpb_cand(&b, &ims[i]);
    vkpb_seal(&b, 0);
    fail_alloc = 1;   // the noted IDs' array
    vkpb_note(&b, 1, &ims[0]);
    fail_alloc = 0;
    memset(got, 0, sizeof got);
    CHECK(!vkpb_ok(&b) && !vkpb_evict(&b, &ims[0], 0) && vkpb_finish(&b, emit, NULL) == 0, "a note without memory: the whole prune per image, nothing from the batch");
    vkpb_free(&b);
    printf("  allocation failures: ok\n");
}

static void diff_cases(void) {
    int a[] = {5, 3, 9, 3, 1}, b[] = {1, 9, 5, 3, 3, 3}, oa, ob;
    CHECK(vkpb_set_diff(a, 5, b, 6, &oa, &ob) == 0 && oa == -1 && ob == -1, "the same set (repeats once)");
    int c[] = {4, 2, 8}, d[] = {2, 7, 8, 1};
    CHECK(vkpb_set_diff(c, 3, d, 4, &oa, &ob) == 3 && oa == 4 && ob == 1, "differ: 4 only in a, 1 and 7 only in b (%d %d)", oa, ob);
    CHECK(vkpb_set_diff(NULL, 0, d, 4, &oa, &ob) == 4 && oa == -1 && ob == 1, "a empty");
    CHECK(vkpb_set_diff(NULL, 0, NULL, 0, &oa, &ob) == 0, "both empty");
    printf("  DM_VK_PRUNE_BATCH_CHECK's comparison: ok\n");
}

int main(void) {
    fixture(600, 400, 0, -1, 0, 0, "every candidate evicted");
    fixture(600, 400, 3, -1, 0, 0, "every third candidate refused (the working-set guard)");
    fixture(600, 400, 0, 37, 0, 0, "cut after 37 evictions (DM_VK_PRUNE_MS, or the target reached)");
    fixture(600, 400, 5, 120, 1, 0, "skips, a cut, and the evicted images freed before the IDs are written");
    fixture(40, 2, 0, -1, 0, 0, "two candidates");
    fixture(800, 800, 0, -1, 1, 0, "every image a candidate, all evicted and freed");
    for (int r = 0; r < 40; r++) { char w[96]; snprintf(w, sizeof w, "random map writes between evictions, %d", r); fixture(300, 200, r % 4 ? r % 4 + 1 : 0, r % 3 ? -1 : 50, 0, 1 + r % 5, w); }
    CHECK(g_nclosed >= 35, "most random fixtures with map writes closed the batch (%d of 40)", g_nclosed);
    review_cases();
    alloc_cases();
    diff_cases();

    // nothing evicted: nothing written; an ID naming no candidate is never kept
    { vkpb b = {0}; img a = {1}, c = {2}; memset(got, 0, sizeof got);
      CHECK(vkpb_begin(&b, 1), "begin"); vkpb_cand(&b, &a); vkpb_seal(&b, 0);
      vkpb_note(&b, 5, &c); vkpb_note(&b, 6, &a);
      CHECK(b.nids == 1 && b.ids[0].id == 6 && b.ids[0].im == vkpb_k(&a), "only the candidate's ID is kept, as a key");
      CHECK(vkpb_finish(&b, emit, NULL) == 0 && !got[6], "nothing evicted: nothing written again");
      CHECK(vkpb_evict(&b, &a, 0), "a candidate evicted");
      CHECK(vkpb_finish(&b, emit, NULL) == 1 && got[6], "evicted: its ID written again");
      CHECK(vkpb_begin(&b, 0) && b.ncand == 0 && b.nids == 0 && b.ngone == 0 && !b.closed, "begin resets");
      vkpb_note(&b, 7, &a); CHECK(b.nids == 0, "no candidates: no ID kept");
      vkpb_free(&b); }
    if (fails) { printf("t_android_prunebatch: %d FAILED\n", fails); return 1; }
    printf("t_android_prunebatch: ok\n");
    return 0;
}
