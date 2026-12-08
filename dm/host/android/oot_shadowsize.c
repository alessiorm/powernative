// SPDX-License-Identifier: MIT
// Ocarina of Time (Switch 2), main v131072 (e0f3ccfaf50065ae4ea01eb5aeb13b1a): the dynamic shadow maps' size by the game's own parameters (DM_OOT_SHADOW_SIZE=<n>).
// The run-time scene config (builder main+0x703ef0, value at param+0x18) has depth_shadow_tex_width at +0x1b58 and depth_shadow_tex_height at +0x1b78 (u32, data 1024;
// height -1 means the width). Readers: main+0x8c828 / main+0x8c830 (config at [Pipeline+0xae0+8]), scaled by base_reso and the view, clamped to [32, width], rounded
// down to 8, stored per cascade (+0x408 / +0x428) and used by main+0x71292c..0x71299c. Post-load readers main+0xd93ec0 / main+0xd93f7c. Found by Antigravity with
// REA/Ghidra on 2026-12-04 (bcdec/REA-SCHATTEN-2026-12-04.md). The gate (OBS_OOT_SHADOWSIZE) sits in the model scene pipeline build after the config is loaded
// (main+0xc5bd30 `mov x25,x1`, x20 the config), before the depth shadow is made. <n> 256..2048, rounded down to 8; unset gives the game's values back at the next build.
#include "hle.h"
#include "dm.h"
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define OOT_SS_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"
enum { SS_W = 0x1b58, SS_H = 0x1b78, SS_CASC = 0x1d98, SS_CUBE_W = 0x2098, SS_CUBE_PAR = 0x20f8, SS_CUBE_SHP = 0x21b8, SS_NSEEN = 8 };
// DM_OOT_CUBE_PARALLEL=<n>, DM_OOT_CUBE_SHAPES=<n> (2026-12-05, start switches, only fewer than the game's): cube_map_parallel_update_num (+0x20f8) and cubema_max_shae_num
// (+0x21b8, the game's own spelling hash). One reader, the environment cube map manager's setup main+0xc3e630 (called by main+0x9aa980 from the pipeline build at main+0xc5d01c,
// after this gate): its init main+0xc3e790 makes parallel * 6 face renderers (0x600 each) and parallel * 12 views, and shape lists of max_shape entries. The host cannot
// leave the cube pass out (its 128x128 targets are transient and overwritten every frame: pass every 8c9918f14dc7b061 ran 32 of 32), so fewer cube maps a frame or fewer
// shapes in them is the game's own way to the ~214 draws a frame it costs. Open: what the game does when more shapes come than the list holds (picture check).
// DM_OOT_SHADOW_CASCADES=<1..3> (2026-12-04): depth_shadow_cascade_num_0 at +0x1d98 (u32, data 3), read in the pipeline build main+0x9adbb4 / +0x9add84 and clamped there to
// [1, slices] (REA-SCHATTEN-2026-12-04.md); fewer cascades = fewer shadow passes and draws, the far bound 3000 stays on the last one. Unset gives the game's value back.
// DM_OOT_CUBE_SIZE=<16..> (2026-12-08, start switch, only smaller than the game's 128): env_cube_map max_tex_width (+0x2098). Read by the same setup main+0xc3e630 (`ldr w12,[x8,#0x2098]`)
// into the manager's init main+0xc3e790 -> main+0x8f1e10 (face size at +0x2c8, the cube textures and their targets made from it); main+0x8f2ce0 then clamps the mip count
// (+0x20b8 / +0x20d8, data 15) to log2(width) + 1, so 64 gives 7 levels and one filter step less (REA 2026-12-08, bcdec/EFFEKT-PAKET-2026-12-08.md). A power of two (rounded down).
typedef struct { uint64_t cfg; uint32_t w, h, c, cp, cs, cw; } ss_seen_t;
static ss_seen_t g_seen[SS_NSEEN];
static unsigned g_seen_next, g_logged;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_build_ok = -1;   // under g_lock

static uint32_t ss_size(void) {   // 0: off
    const char *e = getenv("DM_OOT_SHADOW_SIZE");
    if (!e || !*e) return 0;
    long v = strtol(e, NULL, 0);
    if (v < 256 || v > 2048) { LOG("[RED] oot shadow size: DM_OOT_SHADOW_SIZE=%s is not 256..2048; the game's size", e); return 0; }
    return (uint32_t)v & ~7u;
}

static uint32_t ss_casc(void) {   // 0: off
    const char *e = getenv("DM_OOT_SHADOW_CASCADES");
    if (!e || !*e) return 0;
    long v = strtol(e, NULL, 0);
    return v >= 1 && v <= 3 ? (uint32_t)v : 0;
}

static uint32_t ss_cube(void) {   // 0: off; a power of two 16..2048
    uint32_t v = 0; const char *e = getenv("DM_OOT_CUBE_SIZE"); long n = e && *e ? strtol(e, NULL, 0) : 0;
    if (n >= 16 && n <= 2048) for (v = 16; v * 2 <= (uint32_t)n; v *= 2) {}
    return v;
}

static uint32_t ss_u(const char *k) { const char *e = getenv(k); long v = e && *e ? strtol(e, NULL, 0) : 0; return v >= 1 && v <= 65535 ? (uint32_t)v : 0; }   // 0: off

static void oot_shadowsize_gate(uint64_t *r, int param) {
    int reg = param & 31;
    if (reg > 28) return;
    pthread_mutex_lock(&g_lock);
    if (g_build_ok < 0) {
        g_build_ok = !strcmp(dm_main_build(), OOT_SS_BUILD);
        if (!g_build_ok) LOG("[RED] oot shadow size: the gate ran outside main %s; the game's shadow size", OOT_SS_BUILD);
    }
    uint64_t cfg = r[reg];
    if (g_build_ok && cfg && !(cfg & 7)) {
        uint32_t *w = (uint32_t *)(uintptr_t)(cfg + SS_W), *h = (uint32_t *)(uintptr_t)(cfg + SS_H), *c = (uint32_t *)(uintptr_t)(cfg + SS_CASC), n = ss_size(), nc = ss_casc();
        uint32_t *cp = (uint32_t *)(uintptr_t)(cfg + SS_CUBE_PAR), *cs = (uint32_t *)(uintptr_t)(cfg + SS_CUBE_SHP), np = ss_u("DM_OOT_CUBE_PARALLEL"), ns = ss_u("DM_OOT_CUBE_SHAPES");
        uint32_t *cw = (uint32_t *)(uintptr_t)(cfg + SS_CUBE_W), nw = ss_cube();
        ss_seen_t *s = NULL;
        for (unsigned i = 0; i < SS_NSEEN; i++) if (g_seen[i].cfg == cfg) s = &g_seen[i];
        if (n || nc || np || ns || nw) {
            if (!s) { s = &g_seen[g_seen_next++ % SS_NSEEN]; s->cfg = cfg; s->w = *w; s->h = *h; s->c = *c; s->cp = *cp; s->cs = *cs; s->cw = *cw; }
            if (n) { *w = n; if (*h != 0xffffffffu) *h = n; } else { *w = s->w; *h = s->h; }   // -1 stays: the game takes the width
            *c = nc && nc < s->c ? nc : s->c;   // only fewer than the game's
            *cp = np && np < s->cp ? np : s->cp; *cs = ns && ns < s->cs ? ns : s->cs;
            *cw = nw && nw < s->cw ? nw : s->cw;
        } else if (s) { *w = s->w; *h = s->h; *c = s->c; *cp = s->cp; *cs = s->cs; *cw = s->cw; s->cfg = 0; }
        if (g_logged < 6) { g_logged++; LOG("oot shadow size: DM_OOT_SHADOW_SIZE=%u, depth_shadow_tex %ux%d (game's %ux%d); DM_OOT_SHADOW_CASCADES=%u, cascades %u (game's %u); cube maps: width %u (game's %u), parallel %u (game's %u), shapes %u (game's %u)", n, *w, (int)*h,
                                             s ? s->w : *w, s ? (int)s->h : (int)*h, nc, *c, s ? s->c : *c,
                                             *cw, s ? s->cw : *cw, *cp, s ? s->cp : *cp, *cs, s ? s->cs : *cs); }
    }
    pthread_mutex_unlock(&g_lock);
}

__attribute__((constructor)) static void oot_shadowsize_attach(void) { gate_obs_set(OBS_OOT_SHADOWSIZE, oot_shadowsize_gate); }
