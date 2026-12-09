// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): LIFE_CAP, a shorter life radius for small static scenery.
// bcdec/REA-LIFECONDITION-2026-12-08.md.
//
// Every placement radius check (actor create, delete, resource load, unload; 15 call sites, checker vtable main+0x4b26a68) gets its radius from RSDB/ActorInfo through
// main+0x34d9b0, which scales it by the placement (mode at row+0x80, at most x10). That leaf function's one exit main+0x34da04 `orr x0,x8,x0,lsl #32` holds the scaled radius in w8,
// the entry in x2, and the caller's return address in the guest x30 (the gate block pushed it: [regs[99] + 8], entry.S). The game then tests the distance as an XYZ sphere
// (DistanceType EuclideanXYZ, table main+0x3ef0410, main+0x34d850) to observer 0 with r and to observers 1-5 with r + 40 m.
// DM_OOT_LIFE_CAP=<m> (live; unset/0: off) caps that radius for small non-far scenery: create checks to m, delete to m + DeleteRadiusOffset, load to m + pad, unload to
// m + pad + UnloadRadiusOffset, so the game's own order create < delete and load < unload stays. Capped are only entries whose
//   - ActorName (row+0x8) starts with DM_OOT_LIFE_CAP_PREFIX (default "Land_": static scenery; Obj_/NPC/enemy logic actors untouched),
//   - name matches no entry of DM_OOT_LIFE_CAP_KEEP_NAMES (comma list of substrings, a leading '-' excludes; default below: silhouettes),
//   - name matches an entry of DM_OOT_LIFE_IMPOSTOR (a type with a card in the atlas; any other is kept, counted as "name list": no card means it would just vanish),
//   - model box (row ModelAabbMax - Min, largest edge x the placement scale) is in (0, DM_OOT_LIFE_CAP_SIZE) (default 20 m; no box: events, triggers, managers),
//   - flags lack bit 17 (IsFarActor) and that have an ActorInfo row (none: radius -1, always present).
// Scenery with UsePreActorRenderer (all small Land_ of the field, flags bit 15) is different (B, bcdec/LIFE-CAPPED0-2026-12-09.md): its create, delete and state checks above
// take CalcRadius + CreateRadiusOffset (20 + 5 m), its far display is tested by the checker's slot 9 main+0x34e940, which scales DisplayRadius inline and never calls
// main+0x34d9b0. A second gate there, main+0x34ec18 `fmov s0,w8` (w8 the unscaled DisplayRadius, x19 the entry), takes it down so the scaled radius is the cap ("show" kind).
// DM_OOT_LIFE_CAP_PAD (default 50), DM_OOT_LIFE_LOG=1 (a line every 10 s: checks per kind, then why the rest was left alone). Impostor types (DM_OOT_LIFE_IMPOSTOR, comma list of substrings, the index is the type) get a slot in
// oot_life_slot[] (oot_life.h) at each create or show check LIFE_CAP turns down; the delete check marks it alive again.
// shortcut: the caller table below is the 15 call sites of v131072; an unknown caller is left alone and counted.
//
// The impostor rings (oot_ring.h, bcdec/IMPOSTOR-RINGE-2026-12-09.md): while DM_OOT_IMPOSTOR=1 and a ring is on, LIFE_CAP's rule steps aside. Any placement of any kind whose
// name is an impostor type (DM_OOT_LIFE_IMPOSTOR; no prefix, name list, box or far-bit filter: the card decides) gets a slot while its card's coverage there is > 0, and the game
// hides it where the card stands fully (oot_ring_hide), but only once vka_impostor.h has found that placement's card in the atlas (slot card == 1): no object goes without one.
// Hidden through: create / show checks (radius 0: not created, not shown), delete checks (radius 0: deleted), and (param 2) the return of the checker's slot 9 main+0x34e940
// at its one epilogue main+0x34eab8 (`ldp x20,x19,[sp,#0x40]`, x19 the entry, w0 1 = displayed). REA 09.12.: for small Land_ pre-actors slot 9 returns 1 without any radius
// test (main+0x34f07c -> 0x34f120 -> 0x34ec24 `mov w0,#1`), the DisplayRadius test (0x34ec0c, the show gate 0x34ec18) runs only for entries with entry+0x14 bit 7 or
// parameter flag bits 17/20 set: that is why the 09.12. run logged show 0. V: that a 0 there hides the pre-actor instance, and how often the game asks (counted: "slot 9").
// Load and unload stay the game's: a placement that leaves the ring is back at once.
#include "hle.h"
#include "dm.h"
#include "oot_life.h"
#include "oot_ring.h"
#include "wide_shape.h"
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

oot_life_slot_t oot_life_slot[OOT_LIFE_SLOTS];
_Atomic uint64_t oot_ring_cam, oot_ring_pass_ns;
_Atomic(oot_ring_tab_t *) oot_ring_tab;   // oot_ring.h: the atlas placements for calcView's ring gate
static oot_ring_cfg g_ring; static int g_ring_on;   // refreshed with the other switches; g_ring_on: a ring on and DM_OOT_IMPOSTOR=1
enum { RS_S9, RS_S9_SHOWN, RS_NOCAM, RS_NOTYPE, RS_TYPED, RS_NOPASS, RS_WAIT, RS_NOCARD, RS_N };   // ring counters (DM_OOT_LIFE_LOG)
static _Atomic uint64_t g_rname[3][6];   // the first names (RSDB row strings) that reached ring_gate per kind in this log window (abnahme 09.12.: which kinds arrive)
static _Atomic uint64_t g_rs[RS_N], g_rhid[3][3];   // g_rhid[ring][0 create/show, 1 delete, 2 slot 9]

#define OOT_LIFE_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"
enum { E_POS = 0x18, E_SCALE = 0x48, E_PARAM = 0x58, P_FLAGS = 0xbc, P_ROW = 0xc8, FAR_BIT = 1u << 17,
       R_NAME = 0x8, R_MODE = 0x80, R_DEL_OFF = 0xa4, R_AABB_MAX = 0xbc, R_AABB_MIN = 0xc8, R_UNLOAD_OFF = 0xdc };
enum { K_CREATE, K_DELETE, K_LOAD, K_UNLOAD, K_SHOW, K_N };
enum { W_NOROW, W_FAR, W_PREFIX, W_NAME, W_SIZE, W_SHORT, W_N };   // why a check was left alone (DM_OOT_LIFE_LOG)

// return address (call site + 4) -> kind; B: callers of main+0x34d9b0 and the row fields each one reads before the call
static const struct { uint32_t lr; uint8_t kind; } SITES[] = {
    {0x9ceec, K_CREATE},  {0x1aac48, K_CREATE}, {0x34b560, K_CREATE}, {0x34b7d4, K_CREATE}, {0x2c2ef04, K_CREATE},
    {0x9fa90, K_DELETE},  {0x9fcc4, K_DELETE},
    {0x34c1b0, K_LOAD},   {0x34dba8, K_LOAD},   {0x34dbe8, K_LOAD},
    {0x34d088, K_UNLOAD}, {0x34d3ac, K_UNLOAD}, {0x34e1e8, K_UNLOAD}, {0x2c2e5bc, K_UNLOAD}, {0x2c2ec4c, K_UNLOAD},
};

static _Atomic uint64_t g_cnt[K_N + 1], g_why[W_N], g_capped, g_full, g_next_ns, g_env_ns;
static float g_cap, g_size = 20, g_pad = 50;
static char g_prefix[32] = "Land_";
static char g_names[512] = "Cliff,Mountain,Castle,Wall,Fence,Gate,Tower,OuterSet,Tree,Far,LonLon_FieldProp,-TreeDebris,-TreeRoot,-Farm,"
                         "-HrlField_Tree_A,-Tree_GenericBroadleaf_A,-Kokiri_Tree_A,-Kokiri_TreeStump_A,-Kokiri_OuterTree_B,-LakeHrl_FallenTree_A";   // trees with impostor cards (vka_impostor.h)
static char g_imp[1024] = "GerudoValley_Rock_A,Kokiri_Rock_A,LakeHrl_Rock_B,HrlField_Rock_C,Kokiri_Rock_B,HrlField_Rock_F,Kakariko_Rock_A,HrlField_Rock_A,"
                         "HrlField_Tree_A,Tree_GenericBroadleaf_A,Kokiri_Tree_A,Kokiri_TreeStump_A,Kokiri_OuterTree_B,LakeHrl_FallenTree_A,"
                         "HrlField_Rock_B,Kokiri_RockMossy_A,HrlField_EponaObstacles_Rock_A,HrlField_Stone_C,HrlField_Rock_G,HrlField_Rock_H,"
                         "LakeHrl_LakeBottomRock_A,HrlField_Riverbank_A,HrlField_RockGround_B,HrlField_RockGround_A,LakeHrl_TreeDebris_A,HrlField_Stone_B,"
                         "HrlField_Stone_A,Kokiri_Ground_B,Gerudo_RockGround_A,Kokiri_FieldProp_A,Deku_Ground_A,HrlField_Rock_D,"
                         "LakeHrl_CliffEdge_A,LakeHrl_MatsuCliff_E,LakeHrl_MatsuCliff_D,HrlField_MatsuCliff_M,HrlField_KakarikoCliff_A,HrlField_CastleGateRubble_A,"
                         "Obj_Tree_A,HrlField_RubbleDebris_A";   // = atlas v7's 40 types in its order (vka_impostor.h checks the type; v7: 8 azimuths, 1280 of the device's 2048 layers).
                                                                 // With a v6 atlas the last 8 find no placement: their models stay (card -1)
static _Atomic uint32_t g_gen = 1;   // bumps when a list changes, empties the cache
static struct { _Atomic uint64_t row; _Atomic uint32_t gen_v; } g_memo[4096];   // row -> (impostor type + 1) << 2 | why (0 cap, W_PREFIX, W_NAME), for generation gen

// keep_name: 1 when a word of the list is in n and no '-' word is; imp_type: the index of the first word in n, -1 none
static int list_scan(const char *list, const char *n, int first) {
    int hit = first ? -1 : 0;
    for (int i = 0; *list; i++) {
        const char *e = strchr(list, ','); size_t l = e ? (size_t)(e - list) : strlen(list);
        int neg = *list == '-'; char w[64]; size_t wl = l - neg < sizeof w - 1 ? l - neg : sizeof w - 1;
        memcpy(w, list + neg, wl); w[wl] = 0;
        if (wl && strstr(n, w)) { if (first) return i; if (neg) return 0; hit = 1; }
        if (!e) break;
        list = e + 1;
    }
    return hit;
}
static uint32_t classify(uint64_t row) {   // bits 0-1: 0 or W_PREFIX / W_NAME, bits 2+ impostor type + 1
    size_t h = (size_t)((row >> 4) * 0x9e3779b97f4a7c15ull >> 52);
    uint32_t gen = atomic_load_explicit(&g_gen, memory_order_relaxed), gv = atomic_load_explicit(&g_memo[h].gen_v, memory_order_relaxed);
    if (atomic_load_explicit(&g_memo[h].row, memory_order_relaxed) == row && gv >> 16 == (gen & 0xffff)) return gv & 0xffff;
    const char *n = *(const char *const *)(uintptr_t)(row + R_NAME);
    uint32_t why = !n || strncmp(n, g_prefix, strlen(g_prefix)) ? W_PREFIX : list_scan(g_names, n, 0) ? W_NAME : 0;
    int imp = why ? -1 : list_scan(g_imp, n, 1);
    if (!why && imp < 0) why = W_NAME;   // no card in the atlas: kept (Bild vor FPS, bcdec/IMPOSTOR-ATLAS-V5-2026-12-09.md)
    uint32_t v = why | (why ? 0 : (uint32_t)(imp + 1) << 2);
    atomic_store_explicit(&g_memo[h].row, row, memory_order_relaxed); atomic_store_explicit(&g_memo[h].gen_v, (gen & 0xffff) << 16 | v, memory_order_relaxed);
    return v;
}

// slot of entry: open addressing; claim a free slot or one unseen for 2 s when add
static oot_life_slot_t *slot_of(uint64_t entry, uint64_t now, int add) {
    size_t h = (size_t)((entry >> 3) * 0x9e3779b97f4a7c15ull >> 53) & (OOT_LIFE_SLOTS - 1);
    for (int i = 0; i < 32; i++) {
        oot_life_slot_t *s = &oot_life_slot[(h + (size_t)i) & (OOT_LIFE_SLOTS - 1)];
        uint64_t e = atomic_load_explicit(&s->entry, memory_order_acquire);
        if (e == entry) return s;
        if (!add) { if (!e) return NULL; continue; }
        uint64_t seen = atomic_load_explicit(&s->created_ns, memory_order_relaxed), al = atomic_load_explicit(&s->alive_ns, memory_order_relaxed);
        if (al > seen) seen = al;
        if ((!e || now - seen > 2000000000ull) && atomic_compare_exchange_strong(&s->entry, &e, entry)) {
            atomic_store_explicit(&s->alive_ns, 0, memory_order_relaxed);
            atomic_store_explicit(&s->card, 0, memory_order_relaxed);   // the card side looks this entry up anew
            return s;
        }
    }
    if (add) atomic_fetch_add_explicit(&g_full, 1, memory_order_relaxed);
    return NULL;
}

static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static float env_f(const char *k, float def) { const char *e = getenv(k); char *end; double v = e && *e ? strtod(e, &end) : def; return e && *e && *end ? def : (float)v; }
static float rdf(uint64_t a) { float f; memcpy(&f, (const void *)(uintptr_t)a, 4); return f; }
static void env_list(const char *k, char *dst, size_t n) {   // shortcut: racy with a reader mid-list, only at a live switch
    const char *v = getenv(k);
    if (v && *v && strcmp(v, dst)) { strncpy(dst, v, n - 1); dst[n - 1] = 0; atomic_fetch_add(&g_gen, 1); }
}

// main+0x34d9b0's scaling (B, its disassembly; slot 9 inlines the same): radius -> radius x mul + add
static void life_scale(uint64_t entry, uint64_t p, uint64_t row, float *mul, float *add) {
    float x = rdf(entry + E_SCALE), y = rdf(entry + E_SCALE + 4), z = rdf(entry + E_SCALE + 8);
    float mx = x > z ? x : z, myz = y > z ? y : z, len = sqrtf(x * x + y * y + z * z);
    mx = x > y ? mx : myz;
    *mul = 1; *add = 0;
    if (*(const uint8_t *)(uintptr_t)(p + P_FLAGS) & 1) {   // the entry's own mode (+0x9c bits 1-3): 0 add the largest scale, 1 add its length, else as below
        int m = *(const uint16_t *)(uintptr_t)(entry + 0x9c) >> 1 & 7;
        if (m == 0) { *add = mx; return; }
        if (m == 1) { *add = len; return; }
    }
    switch (row ? *(const int32_t *)(uintptr_t)(row + R_MODE) : 3) {
        case 0: *mul = mx > 100 ? 100 : mx; break;
        case 1: *mul = mx > 10 ? 10 : mx; break;
        case 2: *mul = mx > 2 ? 2 : mx; break;
        case 4: *mul = len; break;
        case 5: *add = mx; break;
        case 6: *add = len; break;
        case 7: *add = x + y; break;
        case 8: break;
        default: *mul = mx;
    }
}

static struct { _Atomic uint64_t row; _Atomic uint32_t gen_t; } g_tmemo[4096];   // row -> impostor type + 1 (any name), for generation gen
static int ring_type(uint64_t row) {
    size_t h = (size_t)((row >> 4) * 0x9e3779b97f4a7c15ull >> 52);
    uint32_t gen = atomic_load_explicit(&g_gen, memory_order_relaxed), gt = atomic_load_explicit(&g_tmemo[h].gen_t, memory_order_relaxed);
    if (atomic_load_explicit(&g_tmemo[h].row, memory_order_relaxed) == row && gt >> 16 == (gen & 0xffff)) return (int)(gt & 0xffff) - 1;
    const char *n = *(const char *const *)(uintptr_t)(row + R_NAME);
    int t = n ? list_scan(g_imp, n, 1) : -1;
    atomic_store_explicit(&g_tmemo[h].row, row, memory_order_relaxed); atomic_store_explicit(&g_tmemo[h].gen_t, (gen & 0xffff) << 16 | (uint32_t)(t + 1), memory_order_relaxed);
    return t;
}
// The rings: 1 = the game is to hide this entry now (the caller turns its check down), 0 = left as it is. Marks the slot while the card has coverage here.
static int ring_gate(uint64_t entry, uint64_t row, int k, uint64_t now) {   // k: 0 create/show, 1 delete, 2 slot 9
    float cx, cz;
    if (!oot_ring_cam_xz(&cx, &cz)) { atomic_fetch_add_explicit(&g_rs[RS_NOCAM], 1, memory_order_relaxed); return 0; }
    uint64_t nm = *(const uint64_t *)(uintptr_t)(row + R_NAME);
    for (int i = 0; nm && i < 6; i++) {   // name sample: first 6 distinct a window
        uint64_t z = 0, v = atomic_load_explicit(&g_rname[k][i], memory_order_relaxed);
        if (v == nm || (!v && atomic_compare_exchange_strong(&g_rname[k][i], &z, nm)) || z == nm) break;
    }
    int t = ring_type(row);
    if (t < 0) { atomic_fetch_add_explicit(&g_rs[RS_NOTYPE], 1, memory_order_relaxed); return 0; }   // no card type: the model stays (Bild vor FPS)
    atomic_fetch_add_explicit(&g_rs[RS_TYPED], 1, memory_order_relaxed);
    float x = rdf(entry + E_POS), z = rdf(entry + E_POS + 8), d = hypotf(x - cx, z - cz);
    if (!(oot_ring_alpha(&g_ring, d) > 0)) return 0;
    oot_life_slot_t *s = slot_of(entry, now, 1);
    if (!s) return 0;
    float sc = 0;
    for (int a = 0; a < 3; a++) { float v = rdf(entry + E_SCALE + 4 * a); if (v > sc) sc = v; }
    memcpy(s->pos, (const void *)(uintptr_t)(entry + E_POS), 12);
    s->rot_y = NAN; s->scale = sc > 0 ? sc : 1; s->type = t;
    atomic_store_explicit(&s->created_ns, now, memory_order_release);   // the card side draws it while this is fresh
    if (!oot_ring_hide(&g_ring, d)) return 0;   // the dithered band: card and model both
    // hiding needs the card pass running (its heartbeat) and this placement's card found; the slot above is made either way (no circle: the pass needs the slot to look it up)
    uint64_t pn = atomic_load_explicit(&oot_ring_pass_ns, memory_order_relaxed);
    if (!pn || (int64_t)(now - pn) > 500000000) { atomic_fetch_add_explicit(&g_rs[RS_NOPASS], 1, memory_order_relaxed); return 0; }
    int c = atomic_load_explicit(&s->card, memory_order_acquire);
    if (c != 1) { atomic_fetch_add_explicit(&g_rs[c ? RS_NOCARD : RS_WAIT], 1, memory_order_relaxed); return 0; }
    int ri = oot_ring_index(&g_ring, d);
    atomic_fetch_add_explicit(&g_rhid[ri < 0 ? 0 : ri][k], 1, memory_order_relaxed);
    return 1;
}

static void oot_life_gate(uint64_t *r, int param) {   // param 0: exit of main+0x34d9b0 (w8 scaled, x2 entry); 1: main+0x34ec18 (w8 unscaled DisplayRadius, x19 entry); 2: slot 9's epilogue main+0x34eab8 (w0 the result, x19 entry)
    static int build_ok = -1;
    if (build_ok < 0) build_ok = !strcmp(dm_main_build(), OOT_LIFE_BUILD);
    if (!build_ok) return;
    uint64_t now = mono_ns(), en = atomic_load_explicit(&g_env_ns, memory_order_relaxed);
    if (now >= en && atomic_compare_exchange_strong(&g_env_ns, &en, now + 500000000ull)) {   // live, read twice a second
        g_cap = env_f("DM_OOT_LIFE_CAP", 0);
        g_pad = env_f("DM_OOT_LIFE_CAP_PAD", 50); g_size = env_f("DM_OOT_LIFE_CAP_SIZE", 20);
        env_list("DM_OOT_LIFE_CAP_PREFIX", g_prefix, sizeof g_prefix);
        env_list("DM_OOT_LIFE_CAP_KEEP_NAMES", g_names, sizeof g_names);
        env_list("DM_OOT_LIFE_IMPOSTOR", g_imp, sizeof g_imp);
        oot_ring_read(&g_ring);
        const char *im = getenv("DM_OOT_IMPOSTOR");
        int ron = oot_ring_any(&g_ring) && im && atoi(im) == 1;   // without the card pass nothing is hidden
        if (ron != g_ring_on) LOG("oot life: impostor rings %s (A %d, B %d, C %d; edges %.0f/%.0f/%.0f m, band %.0f m)", ron ? "on" : "off", g_ring.on[0], g_ring.on[1], g_ring.on[2],
                                  g_ring.e[0], g_ring.e[1], g_ring.e[2], g_ring.fade);
        g_ring_on = ron;
        const char *lg = getenv("DM_OOT_LIFE_LOG"); uint64_t nx = atomic_load(&g_next_ns);
#define X(a) (unsigned long long)atomic_exchange(&a, 0)
        if (lg && lg[0] == '1' && now >= nx && atomic_compare_exchange_strong(&g_next_ns, &nx, now + 10000000000ull) && nx) {
            LOG("oot life: 10 s: checks create %llu delete %llu load %llu unload %llu show %llu, unknown caller %llu, capped %llu; left alone: no row/always %llu, "
                "far bit %llu, prefix %llu, name list %llu, box size %llu, radius already <= cap %llu; slot table full %llu (cap %.0f m)",
                X(g_cnt[K_CREATE]), X(g_cnt[K_DELETE]), X(g_cnt[K_LOAD]), X(g_cnt[K_UNLOAD]), X(g_cnt[K_SHOW]), X(g_cnt[K_N]), X(g_capped),
                X(g_why[W_NOROW]), X(g_why[W_FAR]), X(g_why[W_PREFIX]), X(g_why[W_NAME]), X(g_why[W_SIZE]), X(g_why[W_SHORT]), X(g_full), g_cap);
            uint64_t pn = atomic_load_explicit(&oot_ring_pass_ns, memory_order_relaxed); float cx = 0, cz = 0; int cam = oot_ring_cam_xz(&cx, &cz);
            LOG("oot life: 10 s rings: slot 9 calls %llu (displayed %llu); gate calls: no camera %llu, not a card type %llu, card type %llu; hidden A %llu/%llu/%llu B %llu/%llu/%llu C %llu/%llu/%llu "
                "(create+show/delete/slot 9); not hidden: no card pass %llu, card not looked up yet %llu, no card in the atlas %llu; camera %s %.0f/%.0f, card pass %.0f ms ago",
                X(g_rs[RS_S9]), X(g_rs[RS_S9_SHOWN]), X(g_rs[RS_NOCAM]), X(g_rs[RS_NOTYPE]), X(g_rs[RS_TYPED]), X(g_rhid[0][0]), X(g_rhid[0][1]), X(g_rhid[0][2]), X(g_rhid[1][0]), X(g_rhid[1][1]),
                X(g_rhid[1][2]), X(g_rhid[2][0]), X(g_rhid[2][1]), X(g_rhid[2][2]), X(g_rs[RS_NOPASS]), X(g_rs[RS_WAIT]), X(g_rs[RS_NOCARD]), cam ? "at" : "none", cx, cz,
                pn ? (double)(int64_t)(now - pn) / 1e6 : -1.0);
            for (int k = 0; k < 3; k++) {   // which kinds arrive: the name sample of each check
                char b[400]; size_t o = 0; b[0] = 0;
                for (int i = 0; i < 6; i++) {
                    uint64_t v = atomic_exchange_explicit(&g_rname[k][i], 0, memory_order_relaxed);
                    if (v && o < sizeof b - 64) o += (size_t)snprintf(b + o, sizeof b - o, "%s%.60s", o ? ", " : "", (const char *)(uintptr_t)v);
                }
                if (o) LOG("oot life: 10 s rings: names at %s: %s", k == 0 ? "create/show" : k == 1 ? "delete" : "slot 9", b);
            }
        }
#undef X
    }
    if (param == 2) {   // slot 9's epilogue: only the rings use it
        atomic_fetch_add_explicit(&g_rs[RS_S9], 1, memory_order_relaxed);
        if ((uint32_t)r[0] != 1) return;
        atomic_fetch_add_explicit(&g_rs[RS_S9_SHOWN], 1, memory_order_relaxed);
        uint64_t e = r[19];
        if (!g_ring_on || !e || (e & 7)) return;
        uint64_t p = *(const uint64_t *)(uintptr_t)(e + E_PARAM), rw = p && !(p & 7) ? *(const uint64_t *)(uintptr_t)(p + P_ROW) : 0;
        if (rw && !(rw & 3) && ring_gate(e, rw, 2, now)) r[0] &= 0xffffffff00000000ull;   // w0 = 0: not displayed, as beyond its radius
        return;
    }
    if (g_ring_on) {   // the rings instead of LIFE_CAP: create / show / delete checks of impostor types
        uint64_t e = param ? r[19] : r[2];
        if (!e || (e & 7)) return;
        int kind = K_SHOW;
        if (!param) {
            uint8_t *base = ws_main_base();
            uint64_t lr = r[99] ? ((const uint64_t *)(uintptr_t)r[99])[1] : 0;
            kind = K_N;
            if (base && lr > (uint64_t)(uintptr_t)base)
                for (size_t i = 0; i < sizeof SITES / sizeof *SITES; i++) if (SITES[i].lr == lr - (uint64_t)(uintptr_t)base) { kind = SITES[i].kind; break; }
        }
        atomic_fetch_add_explicit(&g_cnt[kind], 1, memory_order_relaxed);
        if (kind != K_CREATE && kind != K_SHOW && kind != K_DELETE) return;   // load and unload stay the game's
        uint64_t p = *(const uint64_t *)(uintptr_t)(e + E_PARAM), rw = p && !(p & 7) ? *(const uint64_t *)(uintptr_t)(p + P_ROW) : 0;
        uint32_t rb = (uint32_t)r[8]; float rad; memcpy(&rad, &rb, 4);
        if (!rw || (rw & 3) || !(rad > 0)) return;   // no row or radius < 0: always there, as the game keeps it
        if (ring_gate(e, rw, kind == K_DELETE, now)) { r[8] &= 0xffffffff00000000ull; atomic_fetch_add_explicit(&g_capped, 1, memory_order_relaxed); }   // radius 0.0f
        return;
    }
    if (param == 2) return;
    if (!(g_cap > 0)) return;
    uint64_t entry = param ? r[19] : r[2];
    if (!entry || (entry & 7)) return;
    int kind = K_SHOW;
    if (!param) {
        uint8_t *base = ws_main_base();
        uint64_t lr = r[99] ? ((const uint64_t *)(uintptr_t)r[99])[1] : 0;   // the guest x30: 0x34d9b0 is a leaf, x30 is its caller's return address
        kind = K_N;
        if (base && lr > (uint64_t)(uintptr_t)base)
            for (size_t i = 0; i < sizeof SITES / sizeof *SITES; i++) if (SITES[i].lr == lr - (uint64_t)(uintptr_t)base) { kind = SITES[i].kind; break; }
    }
    atomic_fetch_add_explicit(&g_cnt[kind], 1, memory_order_relaxed);
    if (kind == K_N) return;
    int why = W_N;
    uint64_t p = *(const uint64_t *)(uintptr_t)(entry + E_PARAM), row = 0;
    if (p && !(p & 7)) row = *(const uint64_t *)(uintptr_t)(p + P_ROW);
    uint32_t rb = (uint32_t)r[8]; float rad, mul = 1, add = 0; memcpy(&rad, &rb, 4);
    if (!row || (row & 3) || !(rad > 0)) why = W_NOROW;   // no ActorInfo row or radius < 0: the game keeps it always, so do we (NaN left alone too)
    else if (*(const uint32_t *)(uintptr_t)(p + P_FLAGS) & FAR_BIT) why = W_FAR;
    if (why != W_N) { atomic_fetch_add_explicit(&g_why[why], 1, memory_order_relaxed); return; }
    if (kind == K_SHOW) { life_scale(entry, p, row, &mul, &add); rad = rad * mul + add; }
    uint32_t cls = classify(row);
    float ext = 0, sc = 0;
    for (int a = 0; a < 3; a++) {
        float e = rdf(row + R_AABB_MAX + 4 * a) - rdf(row + R_AABB_MIN + 4 * a), s = rdf(entry + E_SCALE + 4 * a);
        if (e > ext) ext = e;
        if (s > sc) sc = s;
    }
    if (!(sc > 0)) sc = 1;
    if (cls & 3) why = (int)(cls & 3);
    else if (!(ext * sc > 0) || ext * sc >= g_size) why = W_SIZE;   // no model box (logic actor) or big (silhouette): keep
    if (why != W_N) { atomic_fetch_add_explicit(&g_why[why], 1, memory_order_relaxed); return; }
    int imp = (int)(cls >> 2) - 1;
    if (kind == K_DELETE && imp >= 0) {   // only alive actors get a delete check: the real model stands
        oot_life_slot_t *s = slot_of(entry, now, 0);
        if (s) atomic_store_explicit(&s->alive_ns, now, memory_order_release);
    }
    float cap = g_cap;
    if (kind == K_DELETE) cap += rdf(row + R_DEL_OFF);
    if (kind == K_LOAD) cap += g_pad;
    if (kind == K_UNLOAD) cap += g_pad + rdf(row + R_UNLOAD_OFF);
    if (!(rad > cap)) { atomic_fetch_add_explicit(&g_why[W_SHORT], 1, memory_order_relaxed); return; }
    if ((kind == K_CREATE || kind == K_SHOW) && imp >= 0) {   // B: entry+0x18 is the position the create checks test (caller main+0x96d58 passes x19+0x18)
        oot_life_slot_t *s = slot_of(entry, now, 1);
        if (s) {
            memcpy(s->pos, (const void *)(uintptr_t)(entry + E_POS), 12);
            s->rot_y = NAN; s->scale = sc; s->type = imp;
            atomic_store_explicit(&s->created_ns, now, memory_order_release);
        }
    }
    float out = cap;
    if (kind == K_SHOW) { out = mul > 0 ? (cap - add) / mul : 0; if (!(out > 0)) out = 0; }   // unscaled, so that the game's own scaling lands on the cap
    memcpy(&rb, &out, 4);
    r[8] = (r[8] & 0xffffffff00000000ull) | rb;   // keep x8's upper word: 0 at the exit (fmov w8,s0), the distance type at main+0x34ec18
    atomic_fetch_add_explicit(&g_capped, 1, memory_order_relaxed);
}

__attribute__((constructor)) static void oot_life_attach(void) { gate_obs_set(OBS_OOT_LIFE, oot_life_gate); }
