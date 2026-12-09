// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): small far models cut per view (M37).
//
// gsys::ModelUnit::calcView (main+0x7bb80) tests every model against every view (the main camera, shadow cascades, ...) and stores the model's visibility word ([x23+0x10])
// into the view's result (`str w8,[res,#0x58]`), right before `cbz w8` skips the model's work in that view. For a model outside the frustum the game itself stores the word
// with bits 0-1 cleared (main+0x7dfcc..0x7dfd8). PGO inlined three of the 36 specializations, each with an AABB and a sphere path: six stores, six gates (patches.py,
// OBS_OOT_CULL, the site in the parameter); a seventh only counts the colder specializations (main+0x7c11c, before their `blr x8`).
// At the gate (read in the binary, 02.12.): x23 the view state, view = [x23], cfg = [x23+8], the view's frustum = [view + 0x18 + 8 * cfg[0x22]]; the frustum's view-space z
// row at +0xc8..+0xd4 (z = dot(row, centre) + w, negative in front: the game's own sphere path, main+0x863e4) and its projection scale at +0x1e0. The bounds: sphere sites
// 1 and 5 x25, site 3 x22 (centre, radius at +0xc); AABB sites 0 and 4 x20, min at +0x74, max at +0x80; site 2's bounds register is not known (counted, never cut).
// The main camera = slot 0 with a perspective scale (0.1 .. 20): an orthographic shadow cascade has none (unverified: the log counts views per slot and kind).
//
// Switches (live, read four times a second; all default 0 = off; only on main e0f3ccfa…):
//   DM_OOT_CULL_LOG=<seconds>: one line per period: calls per site, views (main / other), and for visible main-camera models a histogram radius x distance. Reads only.
//   DM_OOT_SMALL_DIST=<m> with DM_OOT_SMALL_R=<m>: a visible main-camera model farther than SMALL_DIST whose radius is below SMALL_R is stored as the game stores one outside
//     the frustum (bits 0-1 cleared). Shadow views keep it. Both must be set.
//   DM_OOT_PX_CUT=<px> (0..8; with DM_OOT_PX_CUT_DIST=<m>, default 150): a visible main-camera model at least PX_CUT_DIST away whose screen radius is under <px> pixels at
//     448 lines (the game's projection scale x radius / distance x 224) is stored as one outside the frustum. Shadow views keep it. Every model passes these gates, also
//     those with one LOD level, which DM_OOT_LOD_FAR cannot make coarser (Hyrule Field 07.12.: of 1,597 LOD calls at 150 m and more, a bias of 2 raised 270).
//   The impostor rings (DM_OOT_IMPOSTOR=1 with DM_OOT_RING_A/_B/_C, oot_ring.h; bcdec/PREACTOR-RINGE-STAND-2026-12-09.md): a visible main-camera model whose world sphere
//     matches an atlas placement (oot_ring_find) is marked seen (the card pass draws its card only then); it is stored as outside the frustum where its placement is
//     deep enough in a ring that is on (oot_ring_hide) and the card pass ran within 0.5 s. No match: the model stays (Bild vor FPS). Shadow views keep it.
//   The far cache (DM_VK_FERN_CACHE=1, oot_fern.h, vka_fern.h; bcdec/FERN-CACHE-2026-12-09.md): a visible main-camera model wholly beyond DM_VK_FERN_CACHE_DIST
//     (default 220 m: depth - radius) with a radius of at least _MINR (2 m) is stored as outside the frustum unless its slice is drawn now (hash of its bounds' address
//     % S == frame % S), it reaches into the edge band (_EDGE percent of the half width / height at each side, default 12: a turn brings it in) or the cache asks for a
//     full frame. Only while the layer went in within 0.1 s (vka_fern.h clears the heartbeat at every try and on a frame without it). The edge band needs the view's x and y rows (+0xa8 / +0xb8, checked unit and orthogonal to the z row at +0xc8;
//     otherwise the model is kept: counted as "rows unknown"). Shadow views keep everything.
// Why: draw distance 300 -> 200 saved 9.3 ms GPU (41.0 -> 31.7 ms) but cut the castle and town walls (bcdec/LOD-OCARINA-2026-12-02.md); this cuts only small models.
#include "hle.h"
#include "dm.h"
#include "oot_ring.h"
#include "oot_fern.h"
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define OOT_MAIN_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"
enum { N_SITE = 7, N_R = 6, N_D = 7 };
static const float R_EDGE[N_R - 1] = {1, 2, 5, 10, 25}, D_EDGE[N_D - 1] = {50, 100, 150, 200, 250, 300};

static struct { _Atomic uint64_t site[N_SITE], main, other, nobounds, hidden_in, hist[N_R][N_D], cut, pxcut, r_test, r_match, r_off, r_none, r_hid, r_nopass; } g;
_Atomic uint64_t oot_fern_alive_ns, oot_fern_full_until_ns;
_Atomic uint32_t oot_fern_frame, oot_fern_s, oot_fern_aspect_bits;
static struct { _Atomic uint64_t far, cut, edge, full, small, rows; } gf;   // DM_VK_FERN_CACHE: models wholly beyond D, sliced away, kept in the edge band, kept for a full frame, too small, rows unknown
static _Atomic uint32_t g_fern_dist_bits, g_fern_edge_bits, g_fern_minr_bits;
static oot_ring_cfg g_rc;   // shortcut: copied four times a second while the gate may read it (floats and ints, a torn read only mistimes one model's card band)
static _Atomic uint64_t g_next_ns, g_period_ns, g_start_ns;
static _Atomic uint32_t g_dist_bits, g_r_bits, g_px_bits, g_pxd_bits;
static _Atomic int g_on;   // 1 log, 2 cut, 4 pixel cut, 8 rings, 16 far cache

static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static double env_num(const char *k, double def) { const char *e = getenv(k); char *end; double v = e && *e ? strtod(e, &end) : def; return e && *e && *end ? def : v; }
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bitsf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static float ld(uint64_t a) { float f; memcpy(&f, (const void *)(uintptr_t)a, 4); return f; }
static uint64_t ldq(uint64_t a) { uint64_t v; memcpy(&v, (const void *)(uintptr_t)a, 8); return v; }
static int bin(float v, const float *edge, int n) { int i = 0; while (i < n - 1 && !(v < edge[i])) i++; return i; }
static int ptr_ok(uint64_t p) { return p >= 0x1000 && !(p & 7); }
#define INC(x) atomic_fetch_add_explicit(&(x), 1, memory_order_relaxed)
#define TAKE(x) atomic_exchange_explicit(&(x), 0, memory_order_relaxed)

static void report(uint64_t now) {
    double s = (now - atomic_exchange(&g_start_ns, now)) / 1e9;
    uint64_t st[N_SITE]; for (int i = 0; i < N_SITE; i++) st[i] = TAKE(g.site[i]);
    char h[1400]; size_t o = 0;
    for (int r = 0; r < N_R && o < sizeof h; r++) {
        o += (size_t)snprintf(h + o, sizeof h - o, "%sr%s%.0f:", r ? " | " : "", r < N_R - 1 ? "<" : ">=", r < N_R - 1 ? R_EDGE[r] : R_EDGE[N_R - 2]);
        for (int d = 0; d < N_D && o < sizeof h; d++) o += (size_t)snprintf(h + o, sizeof h - o, "%s%llu", d ? "/" : "", (unsigned long long)TAKE(g.hist[r][d]));
    }
    LOG("oot cull: %.1f s; calls per site (1 AABB/1 sphere/2 AABB/2 sphere/3 AABB/3 sphere/colder) %llu/%llu/%llu/%llu/%llu/%llu/%llu; main camera %llu, other views %llu, bounds unknown %llu, "
        "already outside %llu; visible main-camera models by radius (m) and distance <50/<100/<150/<200/<250/<300/more: %s; cut (DM_OOT_SMALL_DIST %.0f, DM_OOT_SMALL_R %.1f) %llu",
        s, (unsigned long long)st[0], (unsigned long long)st[1], (unsigned long long)st[2], (unsigned long long)st[3], (unsigned long long)st[4], (unsigned long long)st[5], (unsigned long long)st[6],
        (unsigned long long)TAKE(g.main), (unsigned long long)TAKE(g.other), (unsigned long long)TAKE(g.nobounds), (unsigned long long)TAKE(g.hidden_in), h,
        bitsf(atomic_load(&g_dist_bits)), bitsf(atomic_load(&g_r_bits)), (unsigned long long)TAKE(g.cut));
    LOG("oot cull: pixel cut (DM_OOT_PX_CUT %.2f px from %.0f m) %llu", bitsf(atomic_load(&g_px_bits)), bitsf(atomic_load(&g_pxd_bits)), (unsigned long long)TAKE(g.pxcut));
    LOG("oot cull: rings: models tested %llu, matched an atlas placement %llu (hidden %llu, card pass not running %llu), a placement there but of another size %llu, none there %llu",
        (unsigned long long)TAKE(g.r_test), (unsigned long long)TAKE(g.r_match), (unsigned long long)TAKE(g.r_hid), (unsigned long long)TAKE(g.r_nopass),
        (unsigned long long)TAKE(g.r_off), (unsigned long long)TAKE(g.r_none));
    LOG("oot cull: far cache: models wholly beyond %.0f m %llu, sliced away %llu, kept in the edge band %llu, kept for a full frame %llu, too small %llu, view rows unknown %llu; S %u",
        bitsf(atomic_load(&g_fern_dist_bits)), (unsigned long long)TAKE(gf.far), (unsigned long long)TAKE(gf.cut), (unsigned long long)TAKE(gf.edge), (unsigned long long)TAKE(gf.full),
        (unsigned long long)TAKE(gf.small), (unsigned long long)TAKE(gf.rows), atomic_load(&oot_fern_s));
}

static void refresh(uint64_t now) {
    int ours = !strcmp(dm_main_build(), OOT_MAIN_BUILD);
    double p = ours ? env_num("DM_OOT_CULL_LOG", 0) : 0, dist = ours ? env_num("DM_OOT_SMALL_DIST", 0) : 0, r = ours ? env_num("DM_OOT_SMALL_R", 0) : 0;
    uint64_t pn = p > 0 && p <= 3600 ? (uint64_t)(p * 1e9) : 0, old = atomic_exchange(&g_period_ns, pn);
    if (pn && !old) atomic_store(&g_start_ns, now);
    int cut = dist > 0 && r > 0;
    atomic_store(&g_dist_bits, fbits(cut ? (float)dist : 0)); atomic_store(&g_r_bits, fbits(cut ? (float)r : 0));
    double px = ours ? env_num("DM_OOT_PX_CUT", 0) : 0, pxd = ours ? env_num("DM_OOT_PX_CUT_DIST", 150) : 150;
    int pcut = px > 0 && px <= 8 && pxd >= 0;
    atomic_store(&g_px_bits, fbits(pcut ? (float)px : 0)); atomic_store(&g_pxd_bits, fbits((float)pxd));
    oot_ring_read(&g_rc);
    const char *im = getenv("DM_OOT_IMPOSTOR");
    int ring = ours && oot_ring_any(&g_rc) && im && atoi(im) == 1;
    int fern = ours && env_num("DM_VK_FERN_CACHE", 0) == 1;
    double fd = env_num("DM_VK_FERN_CACHE_DIST", 220), fe = env_num("DM_VK_FERN_CACHE_EDGE", 12), fr = env_num("DM_VK_FERN_CACHE_MINR", 2);
    atomic_store(&g_fern_dist_bits, fbits((float)(fd < 50 ? 50 : fd > 5000 ? 5000 : fd))); atomic_store(&g_fern_edge_bits, fbits((float)(fe < 0 ? 0 : fe > 50 ? 0.5 : fe / 100)));
    atomic_store(&g_fern_minr_bits, fbits((float)(fr < 0 ? 0 : fr)));
    int on = (pn ? 1 : 0) | (cut ? 2 : 0) | (pcut ? 4 : 0) | (ring ? 8 : 0) | (fern ? 16 : 0), was = atomic_exchange(&g_on, on);
    if (on != was) LOG("oot cull: log %s, cut %s, pixel cut %s (%.2f px from %.0f m), rings %s, far cache %s", on & 1 ? "on" : "off", on & 2 ? "on" : "off", on & 4 ? "on" : "off", pcut ? px : 0, pxd,
                       on & 8 ? "on" : "off", on & 16 ? "on" : "off");
    if (pn && now - atomic_load(&g_start_ns) >= pn) report(now);
}

// DM_VK_FERN_CACHE: see the head. A model reaches into the edge band when its sphere's projection comes within the band of an edge (x scaled by the aspect)
static void fern_gate(uint64_t *x, uint64_t fr, float ps, const float c[3], float rad, float d, uint64_t key, uint64_t now) {
    float dist = bitsf(atomic_load_explicit(&g_fern_dist_bits, memory_order_relaxed));
    if (!(d - rad > dist)) return;
    uint64_t alive = atomic_load_explicit(&oot_fern_alive_ns, memory_order_relaxed);
    if (!alive || (int64_t)(now - alive) > 100000000) return;   // (0.1 s: the layer is cleared at every try and set only when it went in)
    INC(gf.far);
    if (rad < bitsf(atomic_load_explicit(&g_fern_minr_bits, memory_order_relaxed))) { INC(gf.small); return; }
    if ((int64_t)(now - atomic_load_explicit(&oot_fern_full_until_ns, memory_order_relaxed)) < 0) { INC(gf.full); return; }
    float xr[4], yr[4], zr[3];
    for (int i = 0; i < 4; i++) { xr[i] = ld(fr + 0xa8 + 4 * i); yr[i] = ld(fr + 0xb8 + 4 * i); }
    for (int i = 0; i < 3; i++) zr[i] = ld(fr + 0xc8 + 4 * i);
    float lx = xr[0] * xr[0] + xr[1] * xr[1] + xr[2] * xr[2], ly = yr[0] * yr[0] + yr[1] * yr[1] + yr[2] * yr[2];
    float oxz = xr[0] * zr[0] + xr[1] * zr[1] + xr[2] * zr[2], oyz = yr[0] * zr[0] + yr[1] * zr[1] + yr[2] * zr[2];
    if (!(fabsf(lx - 1) < 0.05f && fabsf(ly - 1) < 0.05f && fabsf(oxz) < 0.05f && fabsf(oyz) < 0.05f)) { INC(gf.rows); return; }
    float vx = xr[0] * c[0] + xr[1] * c[1] + xr[2] * c[2] + xr[3], vy = yr[0] * c[0] + yr[1] * c[1] + yr[2] * c[2] + yr[3];
    float asp = bitsf(atomic_load_explicit(&oot_fern_aspect_bits, memory_order_relaxed)); if (!(asp > 0.3f && asp < 5)) asp = 16.0f / 9.0f;
    float e = 1.0f - bitsf(atomic_load_explicit(&g_fern_edge_bits, memory_order_relaxed)), k = ps / d;   // ps: the projection scale per half height
    if (fabsf(vx) * k / asp + rad * k / asp > e || fabsf(vy) * k + rad * k > e) { INC(gf.edge); return; }
    uint32_t s = atomic_load_explicit(&oot_fern_s, memory_order_relaxed); if (s < 1) s = 1;
    uint64_t h = (key >> 3) * 0x9e3779b97f4a7c15ull;
    if ((uint32_t)(h >> 40) % s == atomic_load_explicit(&oot_fern_frame, memory_order_relaxed) % s) return;
    x[8] &= ~3ull; INC(gf.cut);
}

static void oot_cull_gate(uint64_t *x, int param) {
    uint64_t now = mono_ns(), next = atomic_load_explicit(&g_next_ns, memory_order_relaxed);
    if (now >= next && atomic_compare_exchange_strong(&g_next_ns, &next, now + 250000000ull)) refresh(now);
    int on = atomic_load_explicit(&g_on, memory_order_relaxed);
    if (!on) return;
    int site = param & 0xff; if (site >= N_SITE) return;
    if (on & 1) INC(g.site[site]);
    if (site == 6) return;
    unsigned vis = (unsigned)x[8];
    if (!(vis & 3)) { if (on & 1) INC(g.hidden_in); return; }
    uint64_t st = x[23]; if (!ptr_ok(st)) return;
    uint64_t view = ldq(st), cfg = ldq(st + 8); if (!ptr_ok(view) || !ptr_ok(cfg)) return;
    unsigned slot = *(const uint8_t *)(uintptr_t)(cfg + 0x22);
    uint64_t fr = ldq(view + 0x18 + 8ull * slot); if (!ptr_ok(fr)) return;
    float ps = ld(fr + 0x1e0);
    int main_cam = slot == 0 && ps > 0.1f && ps < 20.0f;
    if (!main_cam) { if (on & 1) INC(g.other); return; }
    if (on & 1) INC(g.main);
    float c[3], rad; uint64_t key;
    if (site == 1 || site == 3 || site == 5) {
        uint64_t sp = x[site == 3 ? 22 : 25]; if (!ptr_ok(sp & ~7ull) || (sp & 3)) { if (on & 1) INC(g.nobounds); return; }
        key = sp;
        c[0] = ld(sp); c[1] = ld(sp + 4); c[2] = ld(sp + 8); rad = ld(sp + 12);
    } else if (site == 0 || site == 4) {
        uint64_t b = x[20]; if (!ptr_ok(b & ~7ull) || (b & 3)) { if (on & 1) INC(g.nobounds); return; }
        key = b;
        float mn[3] = {ld(b + 0x74), ld(b + 0x78), ld(b + 0x7c)}, mx[3] = {ld(b + 0x80), ld(b + 0x84), ld(b + 0x88)}, e2 = 0;
        for (int i = 0; i < 3; i++) { c[i] = 0.5f * (mn[i] + mx[i]); float e = 0.5f * (mx[i] - mn[i]); e2 += e * e; }
        rad = sqrtf(e2);
    } else { if (on & 1) INC(g.nobounds); return; }
    float z = ld(fr + 0xc8) * c[0] + ld(fr + 0xcc) * c[1] + ld(fr + 0xd0) * c[2] + ld(fr + 0xd4), d = -z;
    if (!isfinite(d) || !isfinite(rad) || rad < 0) { if (on & 1) INC(g.nobounds); return; }
    if (on & 1) INC(g.hist[bin(rad, R_EDGE, N_R)][bin(d, D_EDGE, N_D)]);
    if (on & 8) {   // the impostor rings: only where a card can stand (the ring band, 5 m slack for the sphere centre against the placement)
        const oot_ring_tab_t *t = atomic_load_explicit(&oot_ring_tab, memory_order_acquire);
        float cx, cz;
        if (t && oot_ring_cam_xz(&cx, &cz) && oot_ring_depth(&g_rc, hypotf(c[0] - cx, c[2] - cz)) > -0.5f * g_rc.fade - 5.0f) {
            int off, i = oot_ring_find(t, c, rad, &off);
            INC(g.r_test);
            if (i < 0) { if (off) INC(g.r_off); else INC(g.r_none); }
            else {
                INC(g.r_match);
                atomic_store_explicit(&t->seen[i], now, memory_order_relaxed);
                const float *q = t->p + 4 * i;
                if (oot_ring_hide(&g_rc, hypotf(q[0] - cx, q[2] - cz))) {   // the card pass's own distance: the placement's
                    uint64_t pn = atomic_load_explicit(&oot_ring_pass_ns, memory_order_relaxed);
                    if (pn && (int64_t)(now - pn) < 500000000) { x[8] &= ~3ull; INC(g.r_hid); }
                    else INC(g.r_nopass);
                }
            }
        }
    }
    if ((on & 16) && (x[8] & 3)) fern_gate(x, fr, ps, c, rad, d, key, now);
    if (on & 2) {
        float dist = bitsf(atomic_load_explicit(&g_dist_bits, memory_order_relaxed)), rmax = bitsf(atomic_load_explicit(&g_r_bits, memory_order_relaxed));
        if (d > dist && rad < rmax) { x[8] &= ~3ull; INC(g.cut); }   // stored as the game stores a model outside the frustum (the gate sits before `str w8,[res,#0x58]`)
    }
    if ((on & 4) && (x[8] & 3) && d > 0) {
        float pmax = bitsf(atomic_load_explicit(&g_px_bits, memory_order_relaxed)), pd = bitsf(atomic_load_explicit(&g_pxd_bits, memory_order_relaxed));
        if (d >= pd && ps * rad / d * 224.0f < pmax) { x[8] &= ~3ull; INC(g.pxcut); }   // the same store; 224 = half of 448 lines (the projection scale is per half height)
    }
}

__attribute__((constructor)) static void oot_cull_attach(void) { gate_obs_set(OBS_OOT_CULL, oot_cull_gate); }
