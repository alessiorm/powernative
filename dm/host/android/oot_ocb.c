// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): no neighbouring map preloaded during play
// (DM_OOT_OCB_PRELOAD=0, live; default the game's preload).
//
// The game's OptimizeChangeBank manager (vtable main+0x4ba1a28) preloads the neighbouring map Link heads towards: layouts, actor packs and models read and unpacked
// on the game's threads during play. Its per-frame update main+0x3299880 (x19 the manager, from x0) picks one of up to 16 units into w21 and tests it at +0x548
// (tbnz w21, #31: negative = none in range, so nothing is asked for and the unit asked for before is let go). Taken from Longshot 0bf5fbef0 (MagicBeanDev/Longshot,
// game/oot_ocb_hold.h, same build: their f_832b9880+0x548 is our main+0x3299dc8): on PC the preload cost more while walking than it saved at the door (frames over
// 20 ms in the Market halved, the heaviest frame after an entry 233 -> 139 ms; an entry's black screen up to 0.4 s longer).
// Our gate: the tbnz is PC-relative, so the gate sits at +0x520 (fcmp s1, s0; the gate runs before it, so the flags of the b.le at +0x524 are its own), after w21 is chosen (csel at +0x51c); every way to +0x548 passes it (+0x524 b.le to
// +0x534, else +0x528..+0x530 b +0x548; +0x534..+0x544 fall or branch to +0x548; nothing else branches into +0x520..+0x548), and w21 is callee-saved over the bl at
// +0x544. As Longshot: the game's choice stays with a direct request (manager +0x28 bit 0) and with a manager whose vtable is not the build's.
#include "hle.h"
#include "dm.h"
#include "wide_shape.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define OOT_OCB_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"
#define OOT_OCB_VTABLE 0x4ba1a28u   // main+, Longshot's 0x84bc1a28 - 0x80020000

static void oot_ocb_gate(uint64_t *r, int param) {
    (void)param;
    static int build_ok = -1, last = -2;
    if (build_ok < 0) build_ok = !strcmp(dm_main_build(), OOT_OCB_BUILD);
    const char *e = getenv("DM_OOT_OCB_PRELOAD");
    int on = !(e && e[0] == '0' && !e[1]);
    if (on != last) { last = on; LOG("oot ocb: DM_OOT_OCB_PRELOAD=%s, %s", e && *e ? e : "(unset)", on ? "the game's preload of the neighbouring map" : "no neighbouring map preloaded during play: an area loads when it is entered"); }
    if (on || !build_ok || (int32_t)r[21] < 0) return;
    uint64_t m = r[19]; uint8_t *base = ws_main_base();
    if (!m || (m & 7) || !base || *(const uint64_t *)(uintptr_t)m != (uint64_t)(uintptr_t)(base + OOT_OCB_VTABLE)) return;   // another class or build: the game's choice
    if (*(const uint8_t *)(uintptr_t)(m + 0x28) & 1) return;   // a direct request: the game's own load
    r[21] = 0xffffffffu;   // w21 = -1, none in range
}

__attribute__((constructor)) static void oot_ocb_attach(void) { gate_obs_set(OBS_OOT_OCB, oot_ocb_gate); }
