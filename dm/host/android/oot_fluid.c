// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): the 2D fluid simulation's pace (DM_OOT_FLUID_EVERY=<n>, live).
//
// What it is. AglShader's program `eularian_fluid_simulation` (compute variants TYPE=2/3/4 = shader keys f4a0f6e6…, 04dcc000…, 69c96afe…; tools/agl-sharc/keys.py) is a
// 512x512 velocity / density / pressure field around the camera (simulator S = scene+0xb68, made by main+0xea6bc0 / 0x9c72e0; layers of 0x1600 at S+0x80). The grass
// samples it (cFluidSimulationVelocity) and `eularian_fluid_simulation_draw` draws its density.
// Where the game decides it. Once a frame main+0x4747c8 calls the simulator's update main+0x46b8a0 (x0 = S, x2 = the view, its layer index at +8): it returns at once
// unless the enable byte S+0x30 is 1 (`ldrb w8,[x0,#0x30]; cmp w8,#1; b.ne ret`), else it scrolls the field to the camera (previous origin at layer+0x15c8..), fills the
// uniform blocks with the frame's time step (`ldr s9,[x24]` at main+0x46bad8) and the noise phase step (`ldr s1,[x24,#8]` at main+0x46bba4) and ends by setting bit 3 of
// S+8, "simulate". The render side (main+0x641134, main+0x31d4544) runs the compute steps (main+0x28df20) only when S+0x30 is 1 and bit 3 is set, and clears the bit;
// with S+0x30 not 1 it binds a default texture instead of the field. Found with REA/Ghidra on 2026-12-05/07 (switch-dumps/ocarina-main/rea/comp-*).
//
// The gates (patches.py OBS rows, OBS_OOT_FLUID, the site in the parameter): site 0 on main+0x46b8a0 (x0 = S), site 1 on main+0x46bad8, site 2 on main+0x46bba4 (x24 the
// base of the load; the game overwrites x24 before it reads it again).
//   <n> >= 2: in n-1 of n frames site 0 points x0 at a zeroed block, so the update takes the game's own "not enabled" return: nothing is scrolled, bit 3 stays clear, no
//     compute step, the field of the last step stays bound. In the n-th frame the update runs and sites 1 and 2 point x24 at the game's step times n, so the field moves
//     as far as in n frames (no slow motion); the scroll is the game's own difference to the stored origin.
//   0: S+0x30 is written 0, the game's own off: no update, no compute step, consumers get the default texture. Put back to 1 when the switch changes.
//   unset or 1: nothing is touched.
// Open: the picture (grass and mist reacting in steps; a step of n frames is outside what the game runs), the layer change timer S+0x28a0 (counts only in simulated
// frames), other readers of S+0x30 with 0 (twelve functions, read but not followed).
#include "hle.h"
#include "dm.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define OOT_FL_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"

static void oot_fluid_gate(uint64_t *r, int site) {
    static int build_ok = -1, last = -2, off, scale;   // scale: the factor for this frame's steps (sites 1 and 2), 0 = leave them
    static unsigned frame[4];                          // per layer: the update is called once per view
    static uint8_t zero[0x40];                         // a simulator whose enable byte (+0x30) is 0
    static float step[3];
    if (build_ok < 0) build_ok = !strcmp(dm_main_build(), OOT_FL_BUILD);
    if (!build_ok) return;
    if (site) {   // x24 -> the game's float (site 1 at +0, site 2 at +8)
        if (scale < 2 || !r[24]) return;
        float f; memcpy(&f, (const void *)(uintptr_t)(r[24] + (site == 2 ? 8 : 0)), 4);
        step[site == 2 ? 2 : 0] = f * (float)scale;
        r[24] = (uint64_t)(uintptr_t)step;
        return;
    }
    uint8_t *s = (uint8_t *)(uintptr_t)r[0];
    if (!s) return;
    const char *e = getenv("DM_OOT_FLUID_EVERY");
    int n = e && *e ? atoi(e) : 1;
    if (n < 0 || n > 60) n = 1;
    if (n != last) { uint32_t fl; memcpy(&fl, s + 8, 4); last = n; LOG("oot fluid: DM_OOT_FLUID_EVERY=%d (the game's: 1, every frame; enable byte %u, flags %#x)", n, s[0x30], fl); }
    scale = 0;
    if (n == 0) { if (s[0x30] == 1) { s[0x30] = 0; off = 1; } return; }
    if (off) { s[0x30] = 1; off = 0; }
    if (n < 2 || s[0x30] != 1 || !r[2]) return;
    if (++frame[*(const uint8_t *)(uintptr_t)(r[2] + 8) & 3] % (unsigned)n) r[0] = (uint64_t)(uintptr_t)zero;
    else scale = n;
}

__attribute__((constructor)) static void oot_fluid_attach(void) { gate_obs_set(OBS_OOT_FLUID, oot_fluid_gate); }
