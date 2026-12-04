// SPDX-License-Identifier: MIT
// Ocarina of Time (Switch 2), main v131072 (e0f3ccfaf50065ae4ea01eb5aeb13b1a): the grass (turf) cost by the game's own foliage parameters, set where the scene's
// foliage resources are read (DM_OOT_TURF_DENSITY, DM_OOT_TURF_MIN_BLADES, DM_OOT_HANDHELD_AGGRESSIVE, DM_OOT_TURF_POLYLEN; all off by default).
// game__foliage__ResFoliageScene's field visitor (main+0x2be91f0, x20 = the object from main+0x2be9220 to its epilogue) keeps TurfDensity f32 +0x68 (set byte +0x9c,
// default 50), TurfMinBlades i32 +0x70 (+0x9d, default 1), HandheldAggressive u8 +0x89 (+0xa9, default 0); game__foliage__ResLodSetting's visitor (main+0x2bed2f8,
// x20 from main+0x2bed330) keeps Turf_1PolyLen f32 +0x58 (+0x64, default 0.3). Their one reader is the foliage update main+0x567c80 (TurfDensity main+0x568f10,
// TurfMinBlades 0x568f40, Turf_1PolyLen 0x568258; HandheldAggressive main+0x2be2b04), which follows the parent chain only for a field whose set byte is clear.
// The gates (OBS_OOT_TURF, OBS_OOT_TURFLOD) sit on each visitor's every-exit epilogue (csinc w21 after cmp w0,#1): value and set byte written, so neither the
// scene's data nor a parent overrides it. Absolute values, not scaled, so a visitor that runs twice on one object never compounds. Read at load: set before the start.
// Found with REA/Ghidra on 2026-12-04 (bcdec/REA-LAUB-2026-12-04.md, REA-SCHATTEN-2026-12-04.md section 4).
#include "hle.h"
#include "dm.h"
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define OOT_TURF_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"
enum { S_DENSITY = 0x68, S_DENSITY_SET = 0x9c, S_MINBLADES = 0x70, S_MINBLADES_SET = 0x9d, S_HH_AGGR = 0x89, S_HH_AGGR_SET = 0xa9,
       L_POLYLEN = 0x58, L_POLYLEN_SET = 0x64 };
static _Atomic int g_build_ok = -1;
static _Atomic unsigned g_logged;

// 1 and the switch's value in *out when it is a number within [lo, hi]; 0 when unset or out of range (logged)
static int envnum(const char *name, double lo, double hi, double *out) {
    const char *e = getenv(name);
    if (!e || !*e) return 0;
    char *end; double v = strtod(e, &end);
    if (*end || !(v >= lo && v <= hi)) { LOG("[RED] oot turf: %s=%s is not %g..%g; the game's own", name, e, lo, hi); return 0; }
    *out = v; return 1;
}

static uint8_t *turf_obj(uint64_t *r, int param) {
    int reg = param & 31;
    if (reg > 28) return NULL;
    int ok = g_build_ok;
    if (ok < 0) {
        ok = !strcmp(dm_main_build(), OOT_TURF_BUILD);
        if (!ok) LOG("[RED] oot turf: the gate ran outside main %s; the game's own grass", OOT_TURF_BUILD);
        g_build_ok = ok;
    }
    uint64_t o = r[reg];
    return ok && o && !(o & 7) ? (uint8_t *)(uintptr_t)o : NULL;
}

static void oot_turf_gate(uint64_t *r, int param) {   // ResFoliageScene's visitor epilogue
    uint8_t *o = turf_obj(r, param); if (!o) return;
    double d, m, h; int hd = envnum("DM_OOT_TURF_DENSITY", 0.5, 200, &d), hm = envnum("DM_OOT_TURF_MIN_BLADES", 0, 16, &m), hh = envnum("DM_OOT_HANDHELD_AGGRESSIVE", 0, 1, &h);
    if (!hd && !hm && !hh) return;
    float gd; int32_t gm; memcpy(&gd, o + S_DENSITY, 4); memcpy(&gm, o + S_MINBLADES, 4);
    uint8_t gh = o[S_HH_AGGR], gset = (uint8_t)(o[S_DENSITY_SET] | o[S_MINBLADES_SET] << 1 | o[S_HH_AGGR_SET] << 2);
    if (hd) { float v = (float)d; memcpy(o + S_DENSITY, &v, 4); o[S_DENSITY_SET] = 1; }
    if (hm) { int32_t v = (int32_t)m; memcpy(o + S_MINBLADES, &v, 4); o[S_MINBLADES_SET] = 1; }
    if (hh) { o[S_HH_AGGR] = h != 0; o[S_HH_AGGR_SET] = 1; }
    if (atomic_fetch_add(&g_logged, 1) < 8)
        LOG("oot turf: ResFoliageScene %p TurfDensity %.2f TurfMinBlades %d HandheldAggressive %d (game's %.2f / %d / %d, set bits %#x)",
            (void *)o, hd ? d : gd, hm ? (int)m : gm, hh ? (int)h : gh, gd, gm, gh, gset);
}

static void oot_turflod_gate(uint64_t *r, int param) {   // ResLodSetting's visitor epilogue
    uint8_t *o = turf_obj(r, param); if (!o) return;
    double p; if (!envnum("DM_OOT_TURF_POLYLEN", 0.05, 5, &p)) return;
    float g; memcpy(&g, o + L_POLYLEN, 4);
    uint8_t gset = o[L_POLYLEN_SET];
    float v = (float)p; memcpy(o + L_POLYLEN, &v, 4); o[L_POLYLEN_SET] = 1;
    if (atomic_fetch_add(&g_logged, 1) < 8) LOG("oot turf: ResLodSetting %p Turf_1PolyLen %.3f (game's %.3f, set %d)", (void *)o, p, g, gset);
}

__attribute__((constructor)) static void oot_turf_attach(void) { gate_obs_set(OBS_OOT_TURF, oot_turf_gate); gate_obs_set(OBS_OOT_TURFLOD, oot_turflod_gate); }
