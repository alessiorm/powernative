// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): small far objects culled in the game's frustum test (M43, "Weg B").
//
// The game's two frustum-against-box tests (read in the binary, 03.12.): main+0x354d390 (6 planes, 8 callers) and main+0x354d490 (5 planes, 36 callers, among them the
// cell cullers), both leaf functions: x0 the frustum, x1 the box's min (3 floats), x2 its max. The frustum keeps its planes at +0x1f0 as six (nx, ny, nz, d) with the normal
// pointing out (the test returns 0 when n.p + d > 0 for the box corner farthest inside, main+0x354d478), then its own bounding box, min at +0x250 and max at +0x25c. The first
// thing either test does is compare the frustum's box max against the object's min (main+0x354d390: add x8,x0,#0x25c; ...; fminv; fcmp; b.mi return 0).
//
// The lever. An observation gate (patches.py, OBS_OOT_LOD, the site in the parameter) on that first instruction of each test. When the frustum is a perspective one (exactly
// one antiparallel plane pair: near and far; an orthographic shadow cascade has three) and the box is small (half diagonal under DM_OOT_LOD_R) and far (its centre farther
// than DM_OOT_LOD_DIST from the camera, the point the four side planes share), x1 and x2 are pointed at a box at 1e9 on every axis: the test fails its first comparison and
// returns 0, as for any object outside. The game's memory is never written. x1 and x2 are caller-saved and none of the 44 callers reads them after the call (checked by
// disassembly, 03.12.). Large objects (castle, town walls, mountains) keep the game's own test, so the horizon stays.
//
// Switches (live, read every 4096 calls; both must be set, in metres; default off): DM_OOT_LOD_DIST=<m>, DM_OOT_LOD_R=<m>. A line every ~5 s while on: tests, perspective
// frustums, cut. Only on main e0f3ccfa….
#include "hle.h"
#include "dm.h"
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define OOT_LOD_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"

static const _Alignas(16) float k_out[4] = {1e9f, 1e9f, 1e9f, 1e9f};   // a box no frustum reaches
static _Atomic uint32_t g_dist_bits, g_r_bits;                       // the switches as float bits (0: off)
static _Atomic uint64_t g_calls, g_persp, g_cut, g_next_ns;
static _Atomic int g_build_ok = -1;
static _Atomic int g_sites = 2;                                       // DM_OOT_LOD_SITES: bit 0 the 6-plane test may cut, bit 1 the 5-plane test (default 2)

static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static float env_f(const char *k) { const char *e = getenv(k); char *end; double v = e && *e ? strtod(e, &end) : 0; return e && *e && !*end && v > 0 && v < 1e6 ? (float)v : 0.0f; }
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bitsf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// The camera of a perspective frustum: the point three side planes share (n.x = -d), the three with the best-conditioned system. 0 when the frustum is not one
// perspective view (not exactly one antiparallel pair, or no solvable triple)
static int camera_of(const float pl[6][4], float e[3]) {
    int pair = 0, a = -1, b = -1;
    float len[6];
    for (int i = 0; i < 6; i++) len[i] = sqrtf(dot3(pl[i], pl[i]));
    for (int i = 0; i < 6; i++)
        for (int j = i + 1; j < 6; j++)
            if (len[i] > 0 && len[j] > 0 && dot3(pl[i], pl[j]) < -0.999f * len[i] * len[j]) { pair++; a = i; b = j; }
    if (pair != 1) return 0;
    int s[4], ns = 0;
    for (int i = 0; i < 6; i++) if (i != a && i != b) s[ns++] = i;
    float best = 0; int ok = 0;
    for (int skip = 0; skip < 4; skip++) {
        const float *p[3]; int k = 0;
        for (int i = 0; i < 4; i++) if (i != skip) p[k++] = pl[s[i]];
        float c0[3] = {p[1][1] * p[2][2] - p[1][2] * p[2][1], p[1][2] * p[2][0] - p[1][0] * p[2][2], p[1][0] * p[2][1] - p[1][1] * p[2][0]};   // p1 x p2
        float det = dot3(p[0], c0);
        float norm = sqrtf(dot3(p[0], p[0]) * dot3(p[1], p[1]) * dot3(p[2], p[2]));
        if (!(norm > 0) || fabsf(det) <= best * norm) continue;
        best = fabsf(det) / norm;
        // Cramer: x = (-d0 (p1 x p2) - d1 (p2 x p0) - d2 (p0 x p1)) / det
        float c1[3] = {p[2][1] * p[0][2] - p[2][2] * p[0][1], p[2][2] * p[0][0] - p[2][0] * p[0][2], p[2][0] * p[0][1] - p[2][1] * p[0][0]};
        float c2[3] = {p[0][1] * p[1][2] - p[0][2] * p[1][1], p[0][2] * p[1][0] - p[0][0] * p[1][2], p[0][0] * p[1][1] - p[0][1] * p[1][0]};
        for (int i = 0; i < 3; i++) e[i] = -(p[0][3] * c0[i] + p[1][3] * c1[i] + p[2][3] * c2[i]) / det;
        ok = 1;
    }
    return ok && best > 1e-3f && isfinite(e[0]) && isfinite(e[1]) && isfinite(e[2]);
}

static _Thread_local struct { uint64_t fr; float pl[6][4]; int persp; float e[3]; } t_cam;   // the last frustum this thread tested against

static void oot_lod_gate(uint64_t *r, int param) {
    uint64_t n = atomic_fetch_add_explicit(&g_calls, 1, memory_order_relaxed);
    if (!(n & 4095)) {
        atomic_store_explicit(&g_dist_bits, fbits(env_f("DM_OOT_LOD_DIST")), memory_order_relaxed);
        atomic_store_explicit(&g_r_bits, fbits(env_f("DM_OOT_LOD_R")), memory_order_relaxed);
        { const char *e = getenv("DM_OOT_LOD_SITES"); atomic_store_explicit(&g_sites, e && *e ? atoi(e) & 3 : 2, memory_order_relaxed); }
        uint64_t now = mono_ns(), due = atomic_load_explicit(&g_next_ns, memory_order_relaxed);
        if (now >= due && atomic_compare_exchange_strong(&g_next_ns, &due, now + 5000000000ull) && due && atomic_load_explicit(&g_dist_bits, memory_order_relaxed))
            LOG("oot lod: %llu frustum tests, %llu against a perspective view, %llu small far objects cut (DM_OOT_LOD_DIST %.0f, DM_OOT_LOD_R %.1f)",
                (unsigned long long)n, (unsigned long long)atomic_load(&g_persp), (unsigned long long)atomic_load(&g_cut),
                bitsf(atomic_load(&g_dist_bits)), bitsf(atomic_load(&g_r_bits)));
    }
    float dist = bitsf(atomic_load_explicit(&g_dist_bits, memory_order_relaxed)), rmax = bitsf(atomic_load_explicit(&g_r_bits, memory_order_relaxed));
    if (!(dist > 0) || !(rmax > 0)) return;
    // Only the 5-plane test (site 1, main+0x354d490: its 36 callers are the model scene's queue callbacks and calcView). The 6-plane test (site 0) also serves
    // QueryAABBInScreen (main+0x296b2d4), a gameplay query whose answer must stay the game's own; DM_OOT_LOD_SITES=3 cuts in both (M43b)
    if (!((param == 1 ? 2 : 1) & (int)atomic_load_explicit(&g_sites, memory_order_relaxed))) return;
    int ok = g_build_ok;
    if (ok < 0) {
        ok = !strcmp(dm_main_build(), OOT_LOD_BUILD);
        if (!ok) LOG("[RED] oot lod: the gate ran outside main %s; nothing cut", OOT_LOD_BUILD);
        g_build_ok = ok;
    }
    if (!ok) return;
    uint64_t fr = r[0], mn = r[1], mx = r[2];
    if (!fr || !mn || !mx || ((fr | mn | mx) & 3)) return;
    float pl[6][4];
    memcpy(pl, (const void *)(uintptr_t)(fr + 0x1f0), sizeof pl);
    if (t_cam.fr != fr || memcmp(t_cam.pl, pl, sizeof pl)) { t_cam.fr = fr; memcpy(t_cam.pl, pl, sizeof pl); t_cam.persp = camera_of(pl, t_cam.e); }
    if (!t_cam.persp) return;
    atomic_fetch_add_explicit(&g_persp, 1, memory_order_relaxed);
    float a[3], b[3];
    memcpy(a, (const void *)(uintptr_t)mn, 12); memcpy(b, (const void *)(uintptr_t)mx, 12);
    float c[3] = {(a[0] + b[0]) * 0.5f, (a[1] + b[1]) * 0.5f, (a[2] + b[2]) * 0.5f}, h[3] = {(b[0] - a[0]) * 0.5f, (b[1] - a[1]) * 0.5f, (b[2] - a[2]) * 0.5f};
    float rad2 = dot3(h, h);
    if (!(rad2 >= 0) || rad2 >= rmax * rmax) return;   // large (or not a box the game made): its own test
    float d[3] = {c[0] - t_cam.e[0], c[1] - t_cam.e[1], c[2] - t_cam.e[2]};
    if (!(dot3(d, d) > dist * dist)) return;
    r[1] = r[2] = (uint64_t)(uintptr_t)k_out;
    atomic_fetch_add_explicit(&g_cut, 1, memory_order_relaxed);
}

__attribute__((constructor)) static void oot_lod_attach(void) { gate_obs_set(OBS_OOT_LOD, oot_lod_gate); }
