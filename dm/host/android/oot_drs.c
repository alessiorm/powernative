// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): the GPU budget of the game's own dynamic resolution
// (DM_OOT_DRS_BUDGET_MS=<ms>, live).
//
// Where the game decides it. Its GPU load profiler (main+0x5a8f0, callers main+0x627c4 / 0x642d4) takes two NVN timestamp reports of a frame, turns them into ns
// (x21 the later, x22 the earlier) and computes load % = us * 100 / 16666.666: the divisor is a 60 Hz frame, the constant at main+0x3e40ec8, loaded once in the
// whole program, at main+0x5aa54 (`ldr s2,[x8,#0xec8]`; x8 the adrp page, written again at main+0x5aa64 before any read). The dynamic resolution controller
// (main+0x805aa0; its read at main+0x805bc4 is the only reader of the load) lowers the scene while the load is over its threshold (LoadThreshold 95 minus 16 at graphics
// scale 2: 79 %; a level is allowed while its predicted cost + 3 is under it). On the Pixel a frame takes 31-44 ms, 190-260 % of 16.67 ms, so the controller sits on
// its lowest level. bcdec/REA-RENDERPIPELINE-SWITCH2-2026-12-08.md section 1.3, bcdec/DRS-PORT-2026-12-08.md.
//
// The gate (patches.py OBS row, OBS_OOT_DRS, the register in the parameter bits 0-4) sits on that load and points x8 at a host float holding <ms> * 1000, so the
// divisor is the given budget; the read-only constant is not written. Unset or outside 10..100: the game's 16.67 ms. The controller then aims for about 76 % of the
// budget: 44 holds a 33.3 ms GPU frame (30 fps), 33.3 aims for 25 ms. Every 900th call, set or not, a line `oot drs:` with the measured GPU span and its load
#include "hle.h"
#include "dm.h"
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define OOT_DRS_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"
#define OOT_DRS_GAME_US 16666.666f

static float g_budget_us = OOT_DRS_GAME_US;   // what the redirected `ldr s2,[x8,#0xec8]` reads

static float drs_budget_ms(void) {   // 0: the game's own
    const char *e = getenv("DM_OOT_DRS_BUDGET_MS");
    if (!e || !*e) return 0;
    char *end; float v = strtof(e, &end);
    return *end || !(v >= 10.0f && v <= 100.0f) ? 0 : v;
}

// DM_OOT_DRS_LEVEL (live; captures of the same scene at two sizes, bcdec/FSR4-TPU-2026-12-12.md): <0..9> holds the palette's level k (game.tsv scene_scale_palette,
// 0.75 .. 0.5 (6) .. 0.33334 (9) of the window's output) through the level function's stub (patches.py dynamic_resolution, state +0x40 = 2 + k); `max` takes the
// controller's full-scale branch (Max Resolution's flag, state +0x38 bit 0; main+0x805bd0 → 0x80640c sets the scale 1.0 and skips the levels). Both act only while the
// controller runs (DM_DYNAMIC_RESOLUTION=1, Quality's palette). Unset: the values from the start come back. Full scale wants DM_OOT_TEXTURE_POOL_X2=1 from the start
// (Lichii: a null allocation in the guard house with full scale and the original pool).
static void drs_level_apply(void) {
    static int last = -1; static uint32_t boot40, boot38; static int saved;
    if (!dm_fps_state) return;
    const char *e = getenv("DM_OOT_DRS_LEVEL");
    int want = -1;   // -1 unset, 0..9 a level, 10 max
    if (e && *e) {
        char *end; long k = strtol(e, &end, 10);
        if (!strcmp(e, "max")) want = 10;
        else if (!*end && k >= 0 && k <= 9) want = (int)k;
        else { if (last != -3) LOG("[RED] oot drs: DM_OOT_DRS_LEVEL=%s: must be 0..9 or max; the game's level", e); last = -3; return; }
    }
    if (want == last) return;
    if (!saved) { memcpy(&boot40, dm_fps_state + 0x40, 4); memcpy(&boot38, dm_fps_state + 0x38, 4); saved = 1; }
    uint32_t f40 = boot40, f38 = boot38;
    if (want == 10) f38 |= 1u;
    else if (want >= 0) { f40 = 2u + (uint32_t)want; f38 &= ~1u; }
    memcpy(dm_fps_state + 0x40, &f40, 4); memcpy(dm_fps_state + 0x38, &f38, 4);
    last = want;
    LOG("oot drs: DM_OOT_DRS_LEVEL=%s: state +0x40 %u, Max Resolution %s", want < 0 ? "off" : e, f40, f38 & 1u ? "on" : "off");
}

static void oot_drs_gate(uint64_t *r, int param) {
    static _Atomic int build_ok = -1, last_x10 = -1; static _Atomic unsigned calls;
    int reg = param & 31, ok = atomic_load_explicit(&build_ok, memory_order_relaxed);
    if (reg > 28) return;
    if (ok < 0) { ok = !strcmp(dm_main_build(), OOT_DRS_BUILD); atomic_store(&build_ok, ok); if (!ok) LOG("[RED] oot drs: the gate ran outside main %s; the game's budget", OOT_DRS_BUILD); }
    if (!ok) return;
    drs_level_apply();   // once a frame, on the profiler's thread
    float ms = drs_budget_ms(), us = ms > 0 ? ms * 1000.0f : OOT_DRS_GAME_US;
    if (atomic_exchange_explicit(&last_x10, (int)(ms * 10.0f), memory_order_relaxed) != (int)(ms * 10.0f))
        LOG("oot drs: DM_OOT_DRS_BUDGET_MS=%s, the dynamic resolution's GPU budget %.1f ms (the game's 16.7 ms); it aims for about 76 %% of it at graphics scale 2",
            ms > 0 ? getenv("DM_OOT_DRS_BUDGET_MS") : "off", (double)us / 1000.0);
    if (ms > 0) { g_budget_us = us; r[reg] = (uint64_t)(uintptr_t)&g_budget_us - 0xec8; }
    if (atomic_fetch_add_explicit(&calls, 1, memory_order_relaxed) % 900 == 0) {
        double span = (double)(int64_t)(r[21] - r[22]) / 1e6;   // the frame's two reports in ns (x21 the later; main+0x5aa34 subtracts them)
        LOG("oot drs: GPU span %.2f ms, load %.0f %% of %.1f ms (of the game's 16.7 ms: %.0f %%)", span, span * 1e5 / (double)us, (double)us / 1000.0, span * 1e5 / (double)OOT_DRS_GAME_US);
    }
}

__attribute__((constructor)) static void oot_drs_attach(void) { gate_obs_set(OBS_OOT_DRS, oot_drs_gate); }
