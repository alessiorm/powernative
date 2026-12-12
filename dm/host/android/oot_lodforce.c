// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): the game's own forced LOD level, set per model
// (DM_OOT_LOD_FORCE), and a per-model LOD table in the log (DM_OOT_LOD_LOG).
//
// gsys::ModelUnit::calcView reads each model's LOD info (x = [[[unit+8]]+0x78]+0x18: +0x40 start distance factor, +0x44 level width, +0x48 screen-size table,
// +0x84 forced level, signed byte, -1 = none, +0x87 mode). In all three inlined specializations the forced level is `ldrsb w9,[xN,#0x84]; cmn w9,#1; b.ne`
// (main+0x7e1c8 x25, 0x84584 x24, 0x866e8 x25). Not -1: the level is min(forced, count - 1) (main+0x7f71c: count at [x29-0x94]), then the model's lowest
// level and DM_OOT_LOD_BIAS (OBS 57) as usual. Read in the binary 12.12. (bcdec/MATERIAL-9MS-2026-12-12.md). The same field is read by the second model LOD
// calculator main+0x31d4f14 (not gated here).
// The gate sits on the `cmn` (OBS_OOT_LODFORCE; parameter bits 0-4 the LOD info register, bits 5-6 the site), so a w9 set here takes the game's forced path.
// Why: the Steppe's material pass spends ~4 ms (V) on 88 draws of big map models with no BFRES on the PC; this names them by their LOD data first, then lets
// chosen ones drop to a coarser level through the game's own field, with no change for any other model.
//
// Switches (live, read four times a second; default off; only on main e0f3ccfa…):
//   DM_OOT_LOD_LOG=<seconds>: one `oot lod force:` line per period with the 24 most called models: key count:S:W (level count, +0x40, +0x44), calls, mean and
//     least distance (m), the game's own forced level, how often DM_OOT_LOD_FORCE set it, and the first two floats of +0x48 (`dev`; V: the BFRES user data
//     lod_max_deviation, so bcdec/inventur/lodforce_auswerten.py can tell models with a BFRES on the PC from those without). Reads only.
//   DM_OOT_LOD_FORCE=<count>:<S>:<level>[,…]: models with that level count and start factor (±0.001) and no forced level of their own get <level>
//     (the game caps it at count - 1). At most 8 entries.
//   DM_OOT_LOD_FORCE_MIN=<m>: only at this distance and more (default 0).
#include "hle.h"
#include "dm.h"
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define OOT_MAIN_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"
enum { N_KEY = 128, N_SHOW = 24, N_FORCE = 8 };

static struct slot { _Atomic uint64_t key; _Atomic uint64_t calls, dist_cm, min_cm, forced; _Atomic int game; _Atomic uint32_t dev0, dev1; } g_tab[N_KEY];
static struct { int count; float s; int level; } g_force[N_FORCE];
static _Atomic int g_nforce, g_log;
static _Atomic uint32_t g_min_bits;
static _Atomic uint64_t g_next_ns, g_period_ns, g_start_ns;
static char g_force_env[256];

static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static double env_num(const char *k, double def) { const char *e = getenv(k); char *end; double v = e && *e ? strtod(e, &end) : def; return e && *e && *end ? def : v; }
static int ptr_ok(uint64_t p) { return p >= 0x1000 && !(p & 3); }
static float f32(uint64_t p) { float f; memcpy(&f, (const void *)(uintptr_t)p, 4); return f; }
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float fdev(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

static struct slot *find(uint64_t key) {   // open addressing, a full table drops new keys
    for (unsigned i = 0, h = (unsigned)(key * 0x9E3779B97F4A7C15ull >> 57); i < N_KEY; i++, h = (h + 1) % N_KEY) {
        uint64_t k = atomic_load_explicit(&g_tab[h].key, memory_order_acquire), z = 0;
        if (k == key) return &g_tab[h];
        if (!k && atomic_compare_exchange_strong(&g_tab[h].key, &z, key)) { atomic_store(&g_tab[h].min_cm, UINT64_MAX); return &g_tab[h]; }
        if (!k && z == key) return &g_tab[h];
    }
    return 0;
}

static void report(uint64_t now) {
    double s = (now - atomic_exchange(&g_start_ns, now)) / 1e9;
    int idx[N_KEY], n = 0;
    for (int i = 0; i < N_KEY; i++) if (atomic_load(&g_tab[i].calls)) idx[n++] = i;
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && atomic_load(&g_tab[idx[j]].calls) > atomic_load(&g_tab[idx[j - 1]].calls); j--) { int t = idx[j]; idx[j] = idx[j - 1]; idx[j - 1] = t; }
    char h[4096]; size_t o = 0;
    for (int r = 0; r < n && r < N_SHOW && o < sizeof h; r++) {
        struct slot *e = &g_tab[idx[r]]; uint64_t k = atomic_load(&e->key), c = atomic_exchange(&e->calls, 0), mc = atomic_exchange(&e->min_cm, UINT64_MAX);
        uint32_t sb = (uint32_t)(k >> 32) & 0xffffff, wb = (uint32_t)k; float S, W; uint32_t s32 = sb << 8, w32 = wb; memcpy(&S, &s32, 4); memcpy(&W, &w32, 4);
        o += (size_t)snprintf(h + o, sizeof h - o, "%s%u:%.3f:%.3f %llu x, %.0f m (least %.0f), game %d, set %llu, dev %.6f %.6f", r ? " | " : "", (unsigned)(k >> 56), S, W,
                              (unsigned long long)c, c ? atomic_exchange(&e->dist_cm, 0) / 100.0 / c : 0, mc == UINT64_MAX ? -1 : mc / 100.0,
                              atomic_load(&e->game), (unsigned long long)atomic_exchange(&e->forced, 0), (double)fdev(atomic_load(&e->dev0)), (double)fdev(atomic_load(&e->dev1)));
    }
    for (int r = N_SHOW; r < n; r++) { atomic_store(&g_tab[idx[r]].calls, 0); atomic_store(&g_tab[idx[r]].dist_cm, 0); atomic_store(&g_tab[idx[r]].forced, 0); }
    LOG("oot lod force: %.1f s, %d models (count:S:W calls, mean distance, game's forced level, set by DM_OOT_LOD_FORCE): %s", s, n, h);
}

static void refresh(uint64_t now) {
    int ours = !strcmp(dm_main_build(), OOT_MAIN_BUILD);
    double p = ours ? env_num("DM_OOT_LOD_LOG", 0) : 0;
    uint64_t pn = p > 0 && p <= 3600 ? (uint64_t)(p * 1e9) : 0, old = atomic_exchange(&g_period_ns, pn);
    if (pn && !old) atomic_store(&g_start_ns, now);
    atomic_store(&g_log, pn != 0);
    float mn = ours ? (float)env_num("DM_OOT_LOD_FORCE_MIN", 0) : 0; atomic_store(&g_min_bits, fbits(mn));
    const char *e = ours ? getenv("DM_OOT_LOD_FORCE") : 0; if (!e) e = "";
    if (strncmp(e, g_force_env, sizeof g_force_env)) {   // parsed on change only; the gate reads g_force[0..g_nforce) without a lock, so shrink first
        atomic_store(&g_nforce, 0);
        int n = 0; const char *q = e;
        while (*q && n < N_FORCE) { int c, l; float s; if (sscanf(q, "%d:%f:%d", &c, &s, &l) == 3 && c >= 1 && c <= 16 && l >= 0 && l < 16) g_force[n++] = (typeof(g_force[0])){c, s, l};
            q = strchr(q, ','); if (!q) break; q++; }
        snprintf(g_force_env, sizeof g_force_env, "%s", e);
        atomic_store(&g_nforce, n);
        LOG("oot lod force: DM_OOT_LOD_FORCE %d entries (%s), from %.0f m, log %s", n, e, mn, pn ? "on" : "off");
    }
    if (pn && now - atomic_load(&g_start_ns) >= pn) report(now);
}

static void oot_lodforce_gate(uint64_t *x, int param) {
    uint64_t now = mono_ns(), next = atomic_load_explicit(&g_next_ns, memory_order_relaxed);
    if (now >= next && atomic_compare_exchange_strong(&g_next_ns, &next, now + 250000000ull)) refresh(now);
    int log = atomic_load_explicit(&g_log, memory_order_relaxed), nf = atomic_load_explicit(&g_nforce, memory_order_acquire);
    if (!log && !nf) return;
    uint64_t info = x[param & 31], fp = x[29];
    if (!ptr_ok(info) || !ptr_ok(fp)) return;
    int32_t count; memcpy(&count, (const void *)(uintptr_t)(fp - 0x94), 4);
    if (count < 1 || count > 16) return;
    float S = f32(info + 0x40), W = f32(info + 0x44), dist = -1;
    uint64_t res; memcpy(&res, (const void *)(uintptr_t)(fp - 0xc0), 8);
    if (ptr_ok(res)) { float z = f32(res + 0x60); if (z == z && z < 0) dist = -z; }
    int game = (int8_t)(uint8_t)x[9], set = 0;
    if (nf && game == -1) {
        float mn; uint32_t mb = atomic_load_explicit(&g_min_bits, memory_order_relaxed); memcpy(&mn, &mb, 4);
        for (int i = 0; i < nf; i++)
            if (g_force[i].count == count && fabsf(g_force[i].s - S) < 0.001f && (mn <= 0 || dist >= mn)) { x[9] = (uint32_t)g_force[i].level; set = 1; break; }   // w9: cmn w9,#1 then takes the game's forced path
    }
    if (!log) return;
    struct slot *e = find((uint64_t)count << 56 | (uint64_t)(fbits(S) >> 8) << 32 | fbits(W));
    if (!e) return;
    atomic_fetch_add_explicit(&e->calls, 1, memory_order_relaxed); atomic_store_explicit(&e->game, game, memory_order_relaxed);
    atomic_store_explicit(&e->dev0, fbits(f32(info + 0x48)), memory_order_relaxed); atomic_store_explicit(&e->dev1, fbits(f32(info + 0x4c)), memory_order_relaxed);   // the screen-size table, V: the BFRES lod_max_deviation
    if (set) atomic_fetch_add_explicit(&e->forced, 1, memory_order_relaxed);
    if (dist >= 0) { uint64_t cm = (uint64_t)(dist * 100), m = atomic_load_explicit(&e->min_cm, memory_order_relaxed);
        atomic_fetch_add_explicit(&e->dist_cm, cm, memory_order_relaxed);
        while (cm < m && !atomic_compare_exchange_weak_explicit(&e->min_cm, &m, cm, memory_order_relaxed, memory_order_relaxed)) {} }
}

__attribute__((constructor)) static void oot_lodforce_attach(void) { gate_obs_set(OBS_OOT_LODFORCE, oot_lodforce_gate); }
