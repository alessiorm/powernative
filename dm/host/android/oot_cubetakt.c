// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): the environment cube map's capture pace, by the game's own
// mode byte (DM_OOT_CUBE_FACES=<1..6>, live).
//
// Where the game decides it. The cube map manager M (pipeline+0x30f0, made by main+0xc3e630) is planned once a frame by main+0x33d6a0 (x19 = M; only caller
// main+0x33ca3c): for its capture slot it takes the start face (slot+0x1b8), adds the faces a frame `ldrb w9,[x19,#0xb]` (main+0x33d734) and stores the end face
// (slot+0x1b9, main+0x33d75c); main+0x268d10 then draws those faces (main+0x268e50 each) and, once the end is past face 6, filters the cube (main+0x84e790) and marks it
// valid (main+0x889970). M+0xb is the game's own mode: 7 = all six faces and the filter every frame (written by main+0xe82c40, main+0x3344c0, main+0x3346d8), 1 = one
// face a frame, the filter in the seventh (main+0xe82c28, main+0x334678). In the field the game runs 7: ~214 draws a frame into 128x128 targets that the host cannot
// leave out (transient, overwritten every frame). Found with REA/Ghidra on 2026-12-05 (switch-dumps/ocarina-main/rea/cubetakt-*.c, bcdec/REA-CUBETAKT-2026-12-05.md).
//
// The gate (patches.py OBS row, OBS_OOT_CUBETAKT) sits on main+0x33d730 (`ldr w10,[x19,#0x268]`, the instruction before the read; x19 = M) and writes M+0xb every
// frame, because the game puts 7 back at mode and scene changes. With <n> the cube map is n faces a frame: 1 is the game's economy mode (a new cube every 7 frames,
// its faces from different frames). Unset: the byte is left alone (the game's next mode write restores it). Open: the picture (reflections lagging), M+0xc88
// (the game sets it to 3 when M+0xb is 1, 0 otherwise, at main+0x268d58).
#include "hle.h"
#include "dm.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define OOT_CT_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"

static void oot_cubetakt_gate(uint64_t *r, int param) {
    static int build_ok = -1, last = -2;
    int reg = param & 31;
    if (reg > 28) return;
    if (build_ok < 0) build_ok = !strcmp(dm_main_build(), OOT_CT_BUILD);
    uint64_t m = r[reg];
    if (!build_ok || !m) return;
    const char *e = getenv("DM_OOT_CUBE_FACES");
    int n = e && *e ? atoi(e) : 0;
    if (n < 1 || n > 6) n = 0;
    uint8_t *b = (uint8_t *)(uintptr_t)(m + 0xb);
    if (n != last) { last = n; LOG("oot cube pace: DM_OOT_CUBE_FACES=%d, faces a frame %d (the game's mode byte %u)", n, n ? n : *b, *b); }
    if (n && *b != n) *b = (uint8_t)n;
}

__attribute__((constructor)) static void oot_cubetakt_attach(void) { gate_obs_set(OBS_OOT_CUBETAKT, oot_cubetakt_gate); }
