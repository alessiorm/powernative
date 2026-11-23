// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): a diagnostic of the actors' area judge (DM_OOT_JUDGE_LOG).
//
// The judge (main+0x1ca0, called from the LOD component update main+0x3b5614c) runs per actor LOD component and view: from the component's bounding sphere (its radius times
// ActorRadiusScale, spilled at [sp+0x98c]) and its squared camera distance it picks an area level (5 near .. 1 far: AreaNearDistance + r, 5 x AreaNear + r, ...) and tests the
// sphere against the view's frustum (1 outside, 2 / 3 inside). At main+0x5768 it stores them: `strb w24,[x20,#0xb4]` (the area), `strb w8,[x20,#0xb5]` (the visibility),
// `str w28,[x20,#0x94]` (the squared distance's bits). The game hides an actor's models itself (main+0x134600: a hide reason in the model's list) only where EnableDrawSkip (bit 13 of
// the component's flags at +0xb8, set from its LODParam) allows; the hidden state is bit 13 of +0xc4. PowerVR pays ~11 us of GPU a draw whatever its size, and a draw distance of 150
// removed ~550 mostly tiny draws in Hyrule Field (2026-11-23): this counts how many of the judged actors are small and far, may be hidden by the game, and are, to decide whether a
// "small and far" hide in the judge would reach those draws (or whether they are map geometry outside it, main+0x7bb80).
//
// The gate (patches.py OBS row, OBS_OOT_JUDGE) sits on that store, before it runs: x20 the component, w24 the area, w8 the visibility, w28 the squared distance's float bits, x29 the
// frame (sp = x29 - 0xbf0 from the judge's prologue, so the radius is at x29 - 0x264). DM_OOT_JUDGE_LOG=<seconds> (live; unset or 0: off) logs one summary line per period;
// DM_OOT_JUDGE_R (default 2) and DM_OOT_JUDGE_D (default 100, game units, about metres) set what "small and far" means. It only reads.
#include "hle.h"
#include "dm.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define OOT_MAIN_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"
enum { C_AREA = 0xb4, C_STATE = 0xb6, C_FLAGS = 0xb8, C_HIDDEN = 0xc4, FRAME_RADIUS = 0x264 };
enum { N_R = 6, N_D = 5 };
static const float R_EDGE[N_R - 1] = {0.5f, 1, 2, 5, 10}, D_EDGE[N_D - 1] = {25, 50, 100, 200};

static struct {
    _Atomic uint64_t calls, vis[4], area[6], skip_on, calc_on, hidden, state1, r[N_R], d[N_D], sf, sf_skip, sf_hidden;
} g;
static _Atomic uint64_t g_next_ns, g_period_ns, g_start_ns;   // (g_next_ns: when the switches are read again)
static _Atomic uint32_t g_rmax_bits, g_dmin_bits;

static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static double env_num(const char *k, double def) { const char *e = getenv(k); char *end; double v = e && *e ? strtod(e, &end) : def; return e && *e && *end ? def : v; }
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bitsf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static int bin(float v, const float *edge, int n) { int i = 0; while (i < n - 1 && !(v < edge[i])) i++; return i; }
#define INC(x) atomic_fetch_add_explicit(&(x), 1, memory_order_relaxed)
#define TAKE(x) atomic_exchange_explicit(&(x), 0, memory_order_relaxed)

static void report(uint64_t now) {
    uint64_t c = TAKE(g.calls); if (!c) return;
    uint64_t v[4], a[6], r[N_R], d[N_D];
    for (int i = 0; i < 4; i++) v[i] = TAKE(g.vis[i]);
    for (int i = 0; i < 6; i++) a[i] = TAKE(g.area[i]);
    for (int i = 0; i < N_R; i++) r[i] = TAKE(g.r[i]);
    for (int i = 0; i < N_D; i++) d[i] = TAKE(g.d[i]);
    double s = (now - atomic_exchange(&g_start_ns, now)) / 1e9;
    LOG("oot judge: %.1f s, %llu judged; visibility out/in/in-recent/other %llu/%llu/%llu/%llu; area 1..5 %llu/%llu/%llu/%llu/%llu (other %llu); draw skip allowed %llu, calc skip allowed %llu, "
        "hidden %llu (state 1: %llu); radius <0.5/<1/<2/<5/<10/more %llu/%llu/%llu/%llu/%llu/%llu; distance <25/<50/<100/<200/more %llu/%llu/%llu/%llu/%llu; "
        "small (r<%.1f) and far (d>%.0f) %llu, of them draw skip allowed %llu, hidden %llu", s, (unsigned long long)c,
        (unsigned long long)v[1], (unsigned long long)v[2], (unsigned long long)v[3], (unsigned long long)v[0],
        (unsigned long long)a[1], (unsigned long long)a[2], (unsigned long long)a[3], (unsigned long long)a[4], (unsigned long long)a[5], (unsigned long long)a[0],
        (unsigned long long)TAKE(g.skip_on), (unsigned long long)TAKE(g.calc_on), (unsigned long long)TAKE(g.hidden), (unsigned long long)TAKE(g.state1),
        (unsigned long long)r[0], (unsigned long long)r[1], (unsigned long long)r[2], (unsigned long long)r[3], (unsigned long long)r[4], (unsigned long long)r[5],
        (unsigned long long)d[0], (unsigned long long)d[1], (unsigned long long)d[2], (unsigned long long)d[3], (unsigned long long)d[4],
        bitsf(atomic_load(&g_rmax_bits)), bitsf(atomic_load(&g_dmin_bits)), (unsigned long long)TAKE(g.sf), (unsigned long long)TAKE(g.sf_skip), (unsigned long long)TAKE(g.sf_hidden));
}

// DM_OOT_SMALL_FAR=<s> (experimental, live; unset or 0: off): an actor the frustum test sees, farther than DM_OOT_SMALL_FAR_D (default 50) and whose apparent size radius /
// distance is below s (0.01: smaller than about 1 % of the distance), is stored as outside the view (w8 = 1) and gets EnableDrawSkip (bit 13 of +0xb8) for as long as that holds,
// so the game's own draw skip hides its models (its hide reason in the model, main+0x134600) and shows them again (main+0x134760) when it is back. The host never calls game
// code: a game function behind PAC and the rewriter's x18 is not ours to call. A component we set the bit on is remembered; when it no longer qualifies (Link near, the switch
// off) the visibility is left alone and the bit is cleared once the game has shown its models again (bit 13 of +0xc4 clear), so nothing stays hidden or flagged.
// DM_OOT_SMALL_FAR_MODE (live, default 2) picks what is forced: 1 the visibility (outside), 2 the area (1, the farthest), 3 both; EnableDrawSkip is set in every mode. Mode 1
// alone hid nothing (Hyrule Field, 2026-11-23: 23 actors held, 0 hidden), and no code reading bit 13 of +0xb8 was found, so which state starts the game's hide is what the
// modes find out. The area also starts the calc skip (actor update) of an actor with EnableCalcSkip (bit 11 of +0xb8, at area <= 3: main+0x2074): such actors are left alone
// unless DM_OOT_SMALL_FAR_CALC=1. shortcut: the trigger of the game's hide is not proven; the log line's hidden count says whether a mode works
enum { SF_N = 4096 };
static struct { uint64_t comp; uint8_t set_bit, hid; } g_sf[SF_N];   // (hid: hidden at its last judgement; a stale pointer is never read)
static int g_sf_used;
static pthread_mutex_t g_sf_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_sf_on, g_sf_mode, g_sf_calc;                                   // the switch on, or components still to release
static _Atomic uint32_t g_sf_k_bits, g_sf_dmin_bits;
static _Atomic uint64_t g_sf_forced, g_sf_released, g_sf_log_ns;

static int sf_find(uint64_t comp, int add) {   // (under g_sf_mu) the slot of comp, or a new one when add; -1 none or full
    unsigned h = (unsigned)((comp >> 4) * 0x9E3779B1u) % SF_N;
    for (int n = 0; n < SF_N; n++, h = (h + 1) % SF_N) {
        if (g_sf[h].comp == comp) return (int)h;
        if (!g_sf[h].comp) { if (!add) return -1; g_sf[h].comp = comp; g_sf[h].set_bit = 0; g_sf[h].hid = 0; g_sf_used++; return (int)h; }
    }
    return -1;
}
static void sf_drop(int i) {   // (under g_sf_mu) remove slot i, keeping the probe chains whole
    g_sf[i].comp = 0; g_sf_used--;
    for (int j = (i + 1) % SF_N; g_sf[j].comp; j = (j + 1) % SF_N) {
        uint64_t c = g_sf[j].comp; uint8_t b = g_sf[j].set_bit, hd = g_sf[j].hid; g_sf[j].comp = 0; g_sf_used--;
        int k = sf_find(c, 1); if (k >= 0) { g_sf[k].set_bit = b; g_sf[k].hid = hd; }
    }
}
static void sf_refresh(uint64_t now) {
    float k = strcmp(dm_main_build(), OOT_MAIN_BUILD) ? 0 : (float)env_num("DM_OOT_SMALL_FAR", 0);
    if (!(k > 0 && k < 1)) k = 0;
    atomic_store(&g_sf_k_bits, fbits(k));
    atomic_store(&g_sf_dmin_bits, fbits((float)env_num("DM_OOT_SMALL_FAR_D", 50)));
    int mode = (int)env_num("DM_OOT_SMALL_FAR_MODE", 2); atomic_store(&g_sf_mode, mode >= 1 && mode <= 3 ? mode : 2);
    atomic_store(&g_sf_calc, env_num("DM_OOT_SMALL_FAR_CALC", 0) == 1);
    pthread_mutex_lock(&g_sf_mu); int used = g_sf_used; pthread_mutex_unlock(&g_sf_mu);
    atomic_store(&g_sf_on, k > 0 || used > 0);
    if ((k > 0 || used) && now - atomic_load(&g_sf_log_ns) >= 5000000000ull) {
        atomic_store(&g_sf_log_ns, now);
        int hid = 0;
        pthread_mutex_lock(&g_sf_mu);
        for (int i = 0; i < SF_N; i++) if (g_sf[i].comp) hid += g_sf[i].hid;
        pthread_mutex_unlock(&g_sf_mu);
        LOG("oot small far: mode %d%s, size < %.4f beyond %.0f: %d actors held (%d of them hidden by the game), %llu judgements forced, %llu released in 5 s", atomic_load(&g_sf_mode), atomic_load(&g_sf_calc) ? " with calc skip actors" : "", k,
            bitsf(atomic_load(&g_sf_dmin_bits)), used, hid, (unsigned long long)TAKE(g_sf_forced), (unsigned long long)TAKE(g_sf_released));
    }
}
static void small_far(uint64_t *x, uint64_t comp, unsigned vis, float r, float d, uint64_t flags, int hidden) {
    float k = bitsf(atomic_load_explicit(&g_sf_k_bits, memory_order_relaxed)), dmin = bitsf(atomic_load_explicit(&g_sf_dmin_bits, memory_order_relaxed));
    int mode = atomic_load_explicit(&g_sf_mode, memory_order_relaxed);
    int want = k > 0 && (vis == 2 || vis == 3) && isfinite(r) && r >= 0 && d > dmin && d > 0 && r / d < k && (!((flags >> 11) & 1) || atomic_load_explicit(&g_sf_calc, memory_order_relaxed));
    pthread_mutex_lock(&g_sf_mu);
    int i = sf_find(comp, want);
    if (i >= 0) g_sf[i].hid = (uint8_t)hidden;
    if (want && i >= 0) {
        if (mode & 1) x[8] = (x[8] & ~0xffull) | 1;     // stored as outside the view (the gate sits before `strb w8,[x20,#0xb5]`)
        if (mode & 2) x[24] = (x[24] & ~0xffull) | 1;   // stored as the farthest area (the gated instruction itself, `strb w24,[x20,#0xb4]`)
        if (!((flags >> 13) & 1)) { flags |= 0x2000; memcpy((void *)(uintptr_t)(comp + C_FLAGS), &flags, 8); g_sf[i].set_bit = 1; }
        INC(g_sf_forced);
    } else if (!want && i >= 0 && !hidden) {   // shown again by the game (or never hidden): our bit off, forgotten
        if (g_sf[i].set_bit) { flags &= ~0x2000ull; memcpy((void *)(uintptr_t)(comp + C_FLAGS), &flags, 8); }
        sf_drop(i); INC(g_sf_released);
    }
    pthread_mutex_unlock(&g_sf_mu);
}

static void oot_judge_gate(uint64_t *x, int param) {
    (void)param;
    uint64_t now = mono_ns(), next = atomic_load_explicit(&g_next_ns, memory_order_relaxed);
    if (now >= next && atomic_compare_exchange_strong(&g_next_ns, &next, now + 250000000ull)) {   // the switches, four times a second (no getenv per actor)
        double p = strcmp(dm_main_build(), OOT_MAIN_BUILD) ? 0 : env_num("DM_OOT_JUDGE_LOG", 0);
        uint64_t pn = p > 0 && p <= 3600 ? (uint64_t)(p * 1e9) : 0, old = atomic_exchange(&g_period_ns, pn);
        if (pn && !old) atomic_store(&g_start_ns, now);
        atomic_store(&g_rmax_bits, fbits((float)env_num("DM_OOT_JUDGE_R", 2)));
        atomic_store(&g_dmin_bits, fbits((float)env_num("DM_OOT_JUDGE_D", 100)));
        if (pn && now - atomic_load(&g_start_ns) >= pn) report(now);
        sf_refresh(now);
    }
    int diag = atomic_load_explicit(&g_period_ns, memory_order_relaxed) != 0, sf = atomic_load_explicit(&g_sf_on, memory_order_relaxed);
    if (!diag && !sf) return;
    uint64_t comp = x[20], fp = x[29];
    if (!comp || (comp & 7) || !fp || (fp & 7)) return;
    unsigned vis = (unsigned)(x[8] & 0xff), area = (unsigned)(x[24] & 0xff);
    float d2 = bitsf((uint32_t)x[28]), r; memcpy(&r, (void *)(uintptr_t)(fp - FRAME_RADIUS), 4);
    uint64_t flags; uint16_t hid; uint8_t st;
    memcpy(&flags, (void *)(uintptr_t)(comp + C_FLAGS), 8); memcpy(&hid, (void *)(uintptr_t)(comp + C_HIDDEN), 2); st = *(uint8_t *)(uintptr_t)(comp + C_STATE);
    int skip = (flags >> 13) & 1, hidden = (hid >> 13) & 1;
    float d = d2 >= 0 && isfinite(d2) ? sqrtf(d2) : -1;
    if (sf) small_far(x, comp, vis, r, d, flags, hidden);
    if (!diag) return;
    INC(g.calls); INC(g.vis[vis >= 1 && vis <= 3 ? vis : 0]); INC(g.area[area >= 1 && area <= 5 ? area : 0]);
    if (skip) INC(g.skip_on);
    if ((flags >> 11) & 1) INC(g.calc_on);
    if (hidden) INC(g.hidden);
    if (st == 1) INC(g.state1);
    if (isfinite(r) && r >= 0) INC(g.r[bin(r, R_EDGE, N_R)]);
    if (d >= 0) INC(g.d[bin(d, D_EDGE, N_D)]);
    if (isfinite(r) && r >= 0 && r < bitsf(atomic_load(&g_rmax_bits)) && d > bitsf(atomic_load(&g_dmin_bits))) { INC(g.sf); if (skip) INC(g.sf_skip); if (hidden) INC(g.sf_hidden); }
}

__attribute__((constructor)) static void oot_judge_attach(void) { gate_obs_set(OBS_OOT_JUDGE, oot_judge_gate); }
