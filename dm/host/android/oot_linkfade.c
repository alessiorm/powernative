// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): Link's near-camera fade as a hard cut (DM_OOT_LINK_FADE).
//
// The camera's parameter object (0x238 bytes, built by main+0x117f750, vtable main+0x4b42038, registered by main+0x10c05b0) has, by its field visitor main+0x2d75290
// (vtable slot +0x90; one call per field with its name): PlayerAlphaFadeDist +0x1a8 (default 0.5), ...ForBow +0x1ac (1.8), ...ForClimb +0x1b0 (0.7), ...ForEvent +0x1b4 (0.3),
// ...ForTalkNear +0x1b8 (0.3), PlayerAlphaOutDist +0x1bc (0.25): Link fades out between the fade distance and the out distance from the camera. While he is part transparent
// the frame rate drops (his pixel shader 7d5f72d617cb0dc7 multiplies its alpha by a constant buffer value, then the pipeline's alpha test or blending; which of the two is open),
// fully drawn or fully gone is fast.
//
// The gate (patches.py OBS row, OBS_OOT_LINKFADE) sits on the visitor's epilogue (main+0x2d769c0, `ldp x20,x19,[sp,#0x80]`; every path passes it), after the game's data
// has filled the fields; x20 the object. With DM_OOT_LINK_FADE=hard each fade distance but the bow's becomes the out distance + 0.01, so the ramp is 1 cm long: Link is drawn
// whole until the out distance and then not at all. =<metres> (0.05..3) moves that cut: the out distance becomes it. The bow's distance stays the game's (aiming looks
// through Link on purpose). Unset or invalid: the game's values (given back to an object changed before). Read when the camera's parameters are visited (loading), not live.
// Which code turns the distance into the model's alpha was not found on the PC; that it is this fade (and not GfxCol's, for actors between camera and Link) is open.
#include "hle.h"
#include "dm.h"
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OOT_LFADE_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"
enum { LF_FADE = 0x1a8, LF_BOW = 0x1ac, LF_OUT = 0x1bc, LF_N = 6, LF_NSEEN = 4 };   // the six floats 0x1a8 .. 0x1bc

typedef struct { uint64_t obj; float orig[LF_N]; } lf_seen_t;
static lf_seen_t g_seen[LF_NSEEN];
static unsigned g_seen_next, g_logged;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_build_ok = -1;   // under g_lock

// The cut: <0 off, 0 the game's out distance, >0 that distance in metres
static float lf_cut(void) {
    const char *e = getenv("DM_OOT_LINK_FADE");
    if (!e || !*e) return -1;
    if (!strcmp(e, "hard")) return 0;
    char *end;
    float v = strtof(e, &end);
    if (*end || !(v >= 0.05f && v <= 3.0f)) { LOG("[RED] oot link fade: DM_OOT_LINK_FADE=%s is not hard or 0.05..3; the game's fade", e); return -1; }
    return v;
}

static void oot_linkfade_gate(uint64_t *r, int param) {
    int reg = param & 31;
    if (reg > 28) return;
    pthread_mutex_lock(&g_lock);
    if (g_build_ok < 0) {
        g_build_ok = !strcmp(dm_main_build(), OOT_LFADE_BUILD);
        if (!g_build_ok) LOG("[RED] oot link fade: the gate ran outside main %s; the game's fade", OOT_LFADE_BUILD);
    }
    uint64_t obj = r[reg];
    if (g_build_ok && obj && !(obj & 7)) {
        float *f = (float *)(uintptr_t)(obj + LF_FADE);
        float cut = lf_cut();
        lf_seen_t *s = NULL;
        for (unsigned i = 0; i < LF_NSEEN; i++) if (g_seen[i].obj == obj) s = &g_seen[i];
        if (s && cut < 0) { memcpy(f, s->orig, sizeof s->orig); s->obj = 0; }   // unset again: the game's values
        else if (cut >= 0) {
            if (!s) { s = &g_seen[g_seen_next++ % LF_NSEEN]; s->obj = obj; memcpy(s->orig, f, sizeof s->orig); }
            float out = cut > 0 ? cut : s->orig[LF_N - 1];
            for (int i = 0; i < LF_N - 1; i++) f[i] = i == (LF_BOW - LF_FADE) / 4 ? s->orig[i] : out + 0.01f;
            f[LF_N - 1] = out;
        }
        if (g_logged < 4) {
            g_logged++;
            LOG("oot link fade: DM_OOT_LINK_FADE=%s, fade %.2f bow %.2f climb %.2f event %.2f talk %.2f out %.2f", cut < 0 ? "off" : cut > 0 ? "<m>" : "hard",
                f[0], f[1], f[2], f[3], f[4], f[5]);
        }
    }
    pthread_mutex_unlock(&g_lock);
}

__attribute__((constructor)) static void oot_linkfade_attach(void) { gate_obs_set(OBS_OOT_LINKFADE, oot_linkfade_gate); }
