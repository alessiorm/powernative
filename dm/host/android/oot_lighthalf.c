// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): the light pre-pass at half size, by the game's own switch
// (DM_OOT_LIGHT_HALF).
//
// Where the game decides it. gsys's ModelSceneConfigParam (reflection main+0x35667c0, next to CreateLightPrePass at +0x600) has LightPrepassTextureHalf, a bool at +0x62d.
// The light pre-pass buffers are made by the function around main+0x3541710: x19 the config, it reads the mode (+0x624), LightPrepassTextureHalf (+0x62d,
// `ldrb w10,[x19,#0x62d]` at main+0x3541710 and main+0x3541798, one per buffer) and two floats (+0x630, +0x634) into the target's description, then makes it
// (main+0x351e230 / main+0x351e220). Found with REA/Ghidra on 2026-12-04 (bcdec/REA-LICHT-2026-12-04.md). The other loads of +0x62d (main+0xe89114, main+0x3816c34) are
// other objects; main+0x11c0cbc is the param's serializer.
//
// The gate (patches.py OBS rows, OBS_OOT_LIGHTHALF) sits on both loads; x19 the config. DM_OOT_LIGHT_HALF=1 sets the byte to 1 before the game reads it, as if its data
// said so; unset gives the game's value back at the next build. Read when the buffers are made (a scene's pipeline build), not live.
// Open: that every reader of the light buffers follows its size (the game's own path, used where its data sets it; Ocarina's Main config does not).
#include "hle.h"
#include "dm.h"
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define OOT_LH_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"
enum { LH_HALF = 0x62d, LH_NSEEN = 8 };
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
        if (g_logged < 6) { g_logged++; LOG("oot light half: DM_OOT_LIGHT_HALF=%s, LightPrepassTextureHalf %d (game's %d) for a light pre-pass buffer", on ? "1" : "off", *v, s ? s->orig : *v); }
    }
    pthread_mutex_unlock(&g_lock);
}

__attribute__((constructor)) static void oot_lighthalf_attach(void) { gate_obs_set(OBS_OOT_LIGHTHALF, oot_lighthalf_gate); }
