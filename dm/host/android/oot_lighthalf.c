// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): the light pre-pass at half size, by the game's own switch
// (DM_OOT_LIGHT_HALF).
//
// Where the game decides it. The scene config the render pipeline reads at run time is the parameter object built by main+0x703ef0 (agl::utl::Parameter of 0x20
// bytes: name hash at +0x8, value at +0x18). Its light_prepass_texture_half parameter sits at +0x1750, the value byte at +0x1768 (names recovered from the inline CRC32
// hashes, rea/laufkarte.py). Reader: main+0x5e7b0 (`ldr x8,[x26,#0x168]` the config of the pipeline x26, `ldrb w8,[x8+0x1000,#0x768]`, set: the half-size path at
// main+0x5ea2c). gsys's ModelSceneConfigParam (LightPrepassTextureHalf value +0x5b7, set flag +0x62d) is only the loaded form that fills it.
// First version (wrong, 04.12. morning): gated the byte +0x62d at main+0x3541710/798, which is another object there. Found with REA/Ghidra on 2026-12-04
// (bcdec/REA-LICHT-2026-12-04.md).
//
// The gate (patches.py OBS row, OBS_OOT_LIGHTHALF) sits in the model scene pipeline build (main+0xc5bd00) right after it loads the config (`ldr x20,[x0,#0x168]` at
// main+0xc5bd24; the gate on the next instruction main+0xc5bd2c `mov x26,x2`, x20 the config), before any feature or buffer is made, like DM_OOT_MOBILE_FX's gate.
// DM_OOT_LIGHT_HALF=1 sets the value to 1 as if the game's data said so; unset gives the game's value back at the next build. Read at a scene's pipeline build, not live.
// Open: that every reader of the light buffers follows its size (the game's own path).
#include "hle.h"
#include "dm.h"
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define OOT_LH_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"
enum { LH_HALF = 0x1768, LH_NSEEN = 8 };
typedef struct { uint64_t cfg; uint8_t orig; } lh_seen_t;
static lh_seen_t g_seen[LH_NSEEN];
static unsigned g_seen_next, g_logged;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_build_ok = -1;   // under g_lock

static int lh_on(void) { const char *e = getenv("DM_OOT_LIGHT_HALF"); return e && !strcmp(e, "1"); }

static void oot_lighthalf_gate(uint64_t *r, int param) {
    int reg = param & 31;
    if (reg > 28) return;
    pthread_mutex_lock(&g_lock);
    if (g_build_ok < 0) {
        g_build_ok = !strcmp(dm_main_build(), OOT_LH_BUILD);
        if (!g_build_ok) LOG("[RED] oot light half: the gate ran outside main %s; the game's light pre-pass size", OOT_LH_BUILD);
    }
    uint64_t cfg = r[reg];
    if (g_build_ok && cfg) {
        uint8_t *v = (uint8_t *)(uintptr_t)(cfg + LH_HALF);
        lh_seen_t *s = NULL;
        for (unsigned i = 0; i < LH_NSEEN; i++) if (g_seen[i].cfg == cfg) s = &g_seen[i];
        int on = lh_on();
        if (on) { if (!s) { s = &g_seen[g_seen_next++ % LH_NSEEN]; s->cfg = cfg; s->orig = *v; } *v = 1; }
        else if (s) { *v = s->orig; s->cfg = 0; }   // unset again: the game's value
        if (g_logged < 6) { g_logged++; LOG("oot light half: DM_OOT_LIGHT_HALF=%s, light_prepass_texture_half %d (game's %d) at a pipeline build", on ? "1" : "off", *v, s ? s->orig : *v); }
    }
    pthread_mutex_unlock(&g_lock);
}

__attribute__((constructor)) static void oot_lighthalf_attach(void) { gate_obs_set(OBS_OOT_LIGHTHALF, oot_lighthalf_gate); }
