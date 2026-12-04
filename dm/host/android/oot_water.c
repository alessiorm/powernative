// SPDX-License-Identifier: MIT
// Ocarina of Time (Switch 2), main v131072 (e0f3ccfaf50065ae4ea01eb5aeb13b1a): water at half resolution by the game's own switch (DM_OOT_WATER_HALF=1).
// The run-time scene config (builder main+0x703ef0, value at param+0x18) has water_resolution_half at +0x1588. Its readers: the water draw step main+0x648370
// (config at [step+8]; 1 -> the half path main+0x6484e0 with the reduced depth draw-back main+0x34fd360), the target choice main+0x5347c0 (the view's half
// viewport at +0x3eb0, set every frame by main+0x6557f8, the reduced buffer's size) and the pass mask main+0x25db8c. Set before the pipeline is built, the
// engine builds and draws as if the game's data said so. Only when create_reduced_buffer (+0xd80) and create_xlu_water (+0xd20) are 1. Default off.
// The first builds also log the config's create_ bits and the water/reduced/g_buffer values (the game's data is not readable on the PC).
#include "hle.h"
#include "dm.h"
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define OOT_WH_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"
enum { WH_HALF = 0x1588, WH_NLD_FULL = 0x1568, WH_BACK_LIN = 0x15a8, WH_BACK_RAW = 0x15c8, WH_RB16 = 0x11e8, WH_GB_N8 = 0x1468,
       CREATE = 0x9e0, NFEAT = 43, F_XLU_WATER = 26, F_REDUCED = 29, F_MBLUR = 32, WH_NSEEN = 8 };
typedef struct { uint64_t cfg; uint8_t orig, orig16, origmb, set; } wh_seen_t;   // set: 1 water half, 2 reduced buffer 8 bit, 4 motion blur off
static wh_seen_t g_seen[WH_NSEEN];
static unsigned g_seen_next, g_logged;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_build_ok = -1;   // under g_lock

static int env1(const char *n) { const char *e = getenv(n); return e && !strcmp(e, "1"); }

static void oot_water_gate(uint64_t *r, int param) {
    int reg = param & 31;
    if (reg > 28) return;
    pthread_mutex_lock(&g_lock);
    if (g_build_ok < 0) {
        g_build_ok = !strcmp(dm_main_build(), OOT_WH_BUILD);
        if (!g_build_ok) LOG("[RED] oot water: the gate ran outside main %s; the game's water", OOT_WH_BUILD);
    }
    uint64_t cfg = r[reg];
    if (g_build_ok && cfg && !(cfg & 7)) {
        uint8_t *c = (uint8_t *)(uintptr_t)cfg, *v = c + WH_HALF;
        wh_seen_t *s = NULL;
        for (unsigned i = 0; i < WH_NSEEN; i++) if (g_seen[i].cfg == cfg) s = &g_seen[i];
        uint8_t *b16 = c + WH_RB16;
        int has_rb = c[CREATE + 0x20 * F_REDUCED] == 1;   // configs without the reduced buffer (e.g. "UI") stay untouched
        int on = env1("DM_OOT_WATER_HALF"), r8 = env1("DM_OOT_REDUCED_8BIT") && has_rb;
        int can = has_rb && c[CREATE + 0x20 * F_XLU_WATER] == 1;
        uint8_t *mb = c + CREATE + 0x20 * F_MBLUR;
        int nomb = env1("DM_OOT_NO_MOTION_BLUR");   // its only reader (main+0x25e9a8) tests the object for null
        if (!s && ((on && can) || r8 || nomb)) { s = &g_seen[g_seen_next++ % WH_NSEEN]; memset(s, 0, sizeof *s); s->cfg = cfg; }
        if (s) {   // each switch: keep the game's value the first time, give it back when the switch is unset again
            if (on && can) { if (!(s->set & 1)) { s->orig = *v; s->set |= 1; } *v = 1; }
            else if (s->set & 1) { *v = s->orig; s->set &= ~1; }
            if (r8) { if (!(s->set & 2)) { s->orig16 = *b16; s->set |= 2; } *b16 = 0; }
            else if (s->set & 2) { *b16 = s->orig16; s->set &= ~2; }
            if (nomb) { if (!(s->set & 4)) { s->origmb = *mb; s->set |= 4; } *mb = 0; }
            else if (s->set & 4) { *mb = s->origmb; s->set &= ~4; }
        }
        int g_half = s && (s->set & 1) ? s->orig : *v, g_16 = s && (s->set & 2) ? s->orig16 : *b16, g_mb = s && (s->set & 4) ? s->origmb : *mb;
        if (s && !s->set) s->cfg = 0;
        if (g_logged < 6) {
            g_logged++;
            uint64_t bits = 0;
            for (int i = 0; i < NFEAT; i++) bits |= (uint64_t)(c[CREATE + 0x20 * i] & 1) << i;
            LOG("oot water: DM_OOT_WATER_HALF=%s%s DM_OOT_REDUCED_8BIT=%s, water_resolution_half %d (game's %d), reduced_16bit %d (game's %d), nld_full %d, draw_back lin %d raw %d, g_buffer_normal_8bit %d, motion_blur %d (game's %d, DM_OOT_NO_MOTION_BLUR=%s), create bits %#llx",
                on ? "1" : "off", on && !can ? " (no reduced buffer or xlu water: left alone)" : "", r8 ? "1" : "off", *v, g_half, *b16, g_16,
                c[WH_NLD_FULL], c[WH_BACK_LIN], c[WH_BACK_RAW], c[WH_GB_N8], *mb, g_mb, nomb ? "1" : "off", (unsigned long long)bits);
        }
    }
    pthread_mutex_unlock(&g_lock);
}

__attribute__((constructor)) static void oot_water_attach(void) { gate_obs_set(OBS_OOT_WATER, oot_water_gate); }
