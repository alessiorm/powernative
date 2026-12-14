// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): every model's LOD level n steps coarser (DM_OOT_LOD_BIAS).
//
// gsys::ModelUnit::calcView (main+0x7bb80) picks a model's LOD level per view: the distance path (start distance S, the scene manager's +0xd8c/+0xd90) or the screen-size
// path (+0x1510/+0x1514), then takes the higher of it and the model's own lowest level ([x23+0x2c], kept at [x29-0x98]). The three inlined specializations end in the same
// four instructions (main+0x7e2b4, 0x84fd8, 0x867d4): `cmp w8,w22; csel w8,w8,w22,gt; and w9,w8,#0xff; strb w8,[x21]`. w8 is the level, stored per view at [x21]; w9 is
// tested against the result's byte +0x4c (res = [x29-0xc0]): a level at or past it clears the view word's bits 5-8 (main+0x7f6b0, the shadow cascades). The level count
// is [x29-0x94] (main+0x7e230: the screen-size loop stops at count - 1). Read in the binary, 07.12. (bcdec/OCARINA-GEOMETRIE-2026-12-07.md).
// The gate sits on `and w9,w8,#0xff` (OBS_OOT_LODBIAS, the site in the parameter) and raises w8 before both the store and the test.
// Why: near the camera the game keeps LOD 0 (the distance path: LOD 0 while distance < S * scale - offset). DM_OOT_LOD_SCALE stops at S >= 100 and DM_OOT_LOD_OFFSET moves
// only the threshold; this moves the level itself, also for models right at the camera. The colour pass (#194) draws 432,447 vertices, cost ~ vertices x varyings.
//
// Switches (live, read four times a second; default 0 = off; only on main e0f3ccfa…):
//   DM_OOT_LOD_BIAS=<1..4>: level = min(level + n, count - 1); a level below the result's +0x4c stays below it (the model keeps its shadow). Models with one level keep it.
//   DM_OOT_LOD_FAR=<m> with DM_OOT_LOD_FAR_BIAS=<1..4>: models at least <m> away get that bias (the higher of it and DM_OOT_LOD_BIAS), the same rules.
//   DM_OOT_LOD_BIAS_LOG=<seconds>: one `oot lod bias:` line per period: calls per site, models by level count (1/2/3/4+), levels raised and the sum of the steps, and per
//     distance band (<50/<100/<150/<200/<300/more m): calls, calls with 2+ levels, the game's levels summed, levels raised. Reads only.
//     For models at 150 m and more also: single-level and multi-level models by screen radius in pixels at 448 lines (<1/<2/<4/<8/more; res+0x5c, the game's
//     projection scale x radius / distance, main+0x7df14), so a cut of sub-pixel single-level models (they gain nothing from a bias) can be sized first.
// The distance: the game stores the model's bounding-sphere centre in view space, z = dot(frustum z row, centre) + w, at res+0x60 before any view test (main+0x7def0,
// 0x84144, 0x86410; negative in front), and its LOD distance path reads it from there (main+0x7f034). distance = -z.
#include "hle.h"
#include "dm.h"
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define OOT_MAIN_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"
enum { N_SITE = 4, N_CNT = 4, N_D = 6, N_PX = 5 };
static const float PX_EDGE[N_PX - 1] = {1, 2, 4, 8};
static const float D_EDGE[N_D - 1] = {50, 100, 150, 200, 300};

static struct { _Atomic uint64_t site[N_SITE], cnt[N_CNT], raised, steps, kept_shadow, d_calls[N_D], d_multi[N_D], d_lvl[N_D], d_raised[N_D], far_px[2][N_PX]; } g;
static _Atomic uint64_t g_next_ns, g_period_ns, g_start_ns;
static _Atomic int g_bias, g_log, g_far_bias;
static _Atomic uint32_t g_far_bits;

static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static double env_num(const char *k, double def) { const char *e = getenv(k); char *end; double v = e && *e ? strtod(e, &end) : def; return e && *e && *end ? def : v; }
static int ptr_ok(uint64_t p) { return p >= 0x1000 && !(p & 7); }
#define INC(x) atomic_fetch_add_explicit(&(x), 1, memory_order_relaxed)
#define TAKE(x) (unsigned long long)atomic_exchange_explicit(&(x), 0, memory_order_relaxed)

static void report(uint64_t now) {
    double s = (now - atomic_exchange(&g_start_ns, now)) / 1e9;
    unsigned long long a = TAKE(g.site[0]), b = TAKE(g.site[1]), c = TAKE(g.site[2]), o4 = TAKE(g.site[3]), n1 = TAKE(g.cnt[0]), n2 = TAKE(g.cnt[1]), n3 = TAKE(g.cnt[2]), n4 = TAKE(g.cnt[3]);
    LOG("oot lod bias: %.1f s; calls per site (1/2/3/out-of-line) %llu/%llu/%llu/%llu; models by level count 1/2/3/4+ %llu/%llu/%llu/%llu; DM_OOT_LOD_BIAS %d raised %llu, %llu steps, "
        "held below the shadow level %llu", s, a, b, c, o4, n1, n2, n3, n4, atomic_load(&g_bias), TAKE(g.raised), TAKE(g.steps), TAKE(g.kept_shadow));
    char h[600]; size_t o = 0;
    for (int d = 0; d < N_D && o < sizeof h; d++)
        o += (size_t)snprintf(h + o, sizeof h - o, "%s%s%.0f: %llu/%llu/%llu/%llu", d ? " | " : "", d < N_D - 1 ? "<" : ">=", d < N_D - 1 ? D_EDGE[d] : D_EDGE[N_D - 2],
                              TAKE(g.d_calls[d]), TAKE(g.d_multi[d]), TAKE(g.d_lvl[d]), TAKE(g.d_raised[d]));
    float far; uint32_t fb = atomic_load(&g_far_bits); memcpy(&far, &fb, 4);
    char q[2][120];
    for (int k = 0; k < 2; k++) snprintf(q[k], sizeof q[k], "%llu/%llu/%llu/%llu/%llu", TAKE(g.far_px[k][0]), TAKE(g.far_px[k][1]), TAKE(g.far_px[k][2]), TAKE(g.far_px[k][3]), TAKE(g.far_px[k][4]));
    LOG("oot lod bias: at 150 m and more by screen radius (px at 448 lines) <1/<2/<4/<8/more: one level %s, 2+ levels %s", q[0], q[1]);
    LOG("oot lod bias: by distance (m) calls/with 2+ levels/game levels summed/raised: %s; DM_OOT_LOD_FAR %.0f, DM_OOT_LOD_FAR_BIAS %d", h, far, atomic_load(&g_far_bias));
}

static void refresh(uint64_t now) {
    int ours = !strcmp(dm_main_build(), OOT_MAIN_BUILD);
    double p = ours ? env_num("DM_OOT_LOD_BIAS_LOG", 0) : 0, bias = ours ? env_num("DM_OOT_LOD_BIAS", 0) : 0;
    uint64_t pn = p > 0 && p <= 3600 ? (uint64_t)(p * 1e9) : 0, old = atomic_exchange(&g_period_ns, pn);
    if (pn && !old) atomic_store(&g_start_ns, now);
    double far = ours ? env_num("DM_OOT_LOD_FAR", 0) : 0, fbias = ours ? env_num("DM_OOT_LOD_FAR_BIAS", 0) : 0;
    int fbi = far > 0 && fbias >= 1 && fbias <= 4 ? (int)fbias : 0; float ff = fbi ? (float)far : 0; uint32_t fu; memcpy(&fu, &ff, 4);
    int bi = bias >= 1 && bias <= 4 ? (int)bias : 0, was = atomic_exchange(&g_bias, bi), lw = atomic_exchange(&g_log, pn != 0), fw = atomic_exchange(&g_far_bias, fbi);
    uint32_t fuw = atomic_exchange(&g_far_bits, fu);
    if (bi != was || (pn != 0) != lw || fbi != fw || fu != fuw) LOG("oot lod bias: DM_OOT_LOD_BIAS %d, DM_OOT_LOD_FAR %.0f with bias %d, log %s", bi, ff, fbi, pn ? "on" : "off");
    if (pn && now - atomic_load(&g_start_ns) >= pn) report(now);
}

static void oot_lodbias_gate(uint64_t *x, int param) {
    uint64_t now = mono_ns(), next = atomic_load_explicit(&g_next_ns, memory_order_relaxed);
    if (now >= next && atomic_compare_exchange_strong(&g_next_ns, &next, now + 250000000ull)) refresh(now);
    int bias = atomic_load_explicit(&g_bias, memory_order_relaxed), log = atomic_load_explicit(&g_log, memory_order_relaxed),
        fbias = atomic_load_explicit(&g_far_bias, memory_order_relaxed);
    if (!bias && !log && !fbias) return;
    int site = param & 0xff; if (site >= N_SITE) return;
    // sites 0-2: the inlined specializations (count [x29-0x94], result [x29-0xc0], level w8); site 3: the out-of-line LOD pick main+0x36982e0 that every
    // non-inlined specialization calls, e.g. calcView with the occlusion query options off (count [x1+0x2c], result [x1], level w10; bcdec/OCC-OFF-GEOMETRIE-1214.md)
    int ool = site == 3, reg = ool ? 10 : 8;
    uint64_t base = ool ? x[1] : x[29]; if (!ptr_ok(base)) return;
    int32_t count; memcpy(&count, (const void *)(uintptr_t)(ool ? base + 0x2c : base - 0x94), 4);
    if (count < 1 || count > 16) return;
    uint32_t lvl = (uint32_t)x[reg];
    uint64_t res; memcpy(&res, (const void *)(uintptr_t)(ool ? base : base - 0xc0), 8);
    int d = -1;
    if ((log || fbias) && ptr_ok(res)) {
        float z; memcpy(&z, (const void *)(uintptr_t)(res + 0x60), 4);
        if (z == z && z < 0) { float dist = -z, far; uint32_t fb = atomic_load_explicit(&g_far_bits, memory_order_relaxed); memcpy(&far, &fb, 4);
            d = 0; while (d < N_D - 1 && !(dist < D_EDGE[d])) d++;
            if (fbias > bias && dist >= far) bias = fbias;
            if (log && dist >= 150) { float r; memcpy(&r, (const void *)(uintptr_t)(res + 0x5c), 4); r *= 224;   // half of 448 lines
                int b = 0; while (b < N_PX - 1 && !(r < PX_EDGE[b])) b++;
                if (r == r && r >= 0) INC(g.far_px[count >= 2][b]); } }
    }
    if (log) {
        INC(g.site[site]); INC(g.cnt[count < N_CNT ? count - 1 : N_CNT - 1]);
        if (d >= 0) { INC(g.d_calls[d]); if (count >= 2) INC(g.d_multi[d]); atomic_fetch_add_explicit(&g.d_lvl[d], lvl, memory_order_relaxed); }
    }
    if (!bias || count < 2 || lvl >= (uint32_t)count - 1) return;
    uint32_t cap = (uint32_t)count - 1, want = lvl + (uint32_t)bias;
    if (ptr_ok(res)) {
        uint32_t sh = *(const uint8_t *)(uintptr_t)(res + 0x4c);   // levels at or past it drop the shadow cascades (main+0x7f6b0)
        if (lvl < sh && cap > sh - 1) { cap = sh - 1; if (want > cap && log) INC(g.kept_shadow); }
    }
    if (want > cap) want = cap;
    if (want <= lvl) return;
    if (log) { INC(g.raised); atomic_fetch_add_explicit(&g.steps, want - lvl, memory_order_relaxed); if (d >= 0) INC(g.d_raised[d]); }
    x[reg] = want;   // w8 (w10 out of line): the level the game stores at [x21] and tests against +0x4c (the gate sits before `and w9,w8,#0xff`)
}

__attribute__((constructor)) static void oot_lodbias_attach(void) { gate_obs_set(OBS_OOT_LODBIAS, oot_lodbias_gate); }
