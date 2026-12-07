// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): no occlusion queries, by the game's own options
// (DM_OOT_OCC_OFF).
//
// Where the game decides it. main+0x11ac790 copies a parameter object's values into a list of options (an option found by the CRC-32 of its name, value at +0x18). Two
// of them are create_z_pre_pass_occlusion_query (0x2b8ea8de) and create_samples_passed_query (0xd1eaac2b). The function reads each parameter byte with `ldrb w8,[x0]`
// at three places: the first write (main+0x11ace68 / 0x11acec8), an update's compare (0x11b828c / 0x11b82dc) and its store (0x11b82a4 / 0x11b82f4). With 0 there the
// options are never set: the game makes no z-prepass occlusion queries and no samples-passed queries, so no reports, no proxy test draws and no render conditions on
// them, and draws every object it would have tested. These are cLohan's community "Occlusion Off" sites (zortos293/Lichii#641, Fritchii 1a46ba972, Hookshot
// nx2/oot_occlusion.py, NX2navi patches-v111.txt); the six words match this build (bcdec/VERDECKUNG-ANALYSE-2026-12-08.md).
//
// Why on PowerVR: with DM_VK_OCCLUSION=0 (the default there) every report writes the constant 1, so every condition draws anyway and the queries change nothing on
// screen; their test draws (about 1,067 a frame in the field capture) and records still cost. The gates (patches.py OBS rows, OBS_OOT_OCCOFF, the site in the
// parameter) sit on the instruction after each load and set w8 to 0. Live: an update compares the byte with the option and stores it, so a change takes effect at the
// game's next update of these options (when that is: not established).
#include "hle.h"
#include "dm.h"
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define OOT_OCC_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"

static void oot_occoff_gate(uint64_t *x, int param) {
    static _Atomic int build_ok = -1, last = -1;
    int ok = atomic_load_explicit(&build_ok, memory_order_relaxed);
    if (ok < 0) { ok = !strcmp(dm_main_build(), OOT_OCC_BUILD); atomic_store(&build_ok, ok); if (!ok) LOG("[RED] oot occlusion off: the gate ran outside main %s; the game's queries", OOT_OCC_BUILD); }
    const char *e = getenv("DM_OOT_OCC_OFF"); int on = ok && e && !strcmp(e, "1");
    if (atomic_exchange_explicit(&last, on, memory_order_relaxed) != on)
        LOG("oot occlusion off: DM_OOT_OCC_OFF=%s, the game's occlusion query options %s (site %d)", on ? "1" : "off", on ? "read 0: no queries, no render conditions" : "as the game sets them", param & 0xff);
    if (on) x[8] = 0;   // w8: the option byte just loaded (the gate sits on the instruction after `ldrb w8,[x0]`)
}

__attribute__((constructor)) static void oot_occoff_attach(void) { gate_obs_set(OBS_OOT_OCCOFF, oot_occoff_gate); }
