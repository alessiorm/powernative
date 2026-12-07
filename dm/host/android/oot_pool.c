// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): two of the game's NVN memory pools made CPU_NO_ACCESS
// (DM_OOT_POOL_NOCPU=1, read at start-up when the pools are made; default 0, the game's flags).
//
// Taken from Longshot 19f9da05e (MagicBeanDev/Longshot, game/oot_sites.c, same build: their f_80966440+0x130 and f_80f69040+0x24c are our main+0x946570 and
// main+0xf4928c). Site 0, main+0x946440: the descriptor pool (memory pool at +0x208, then the texture pool +0x1a0 and sampler pool +0x180 over it), `mov w1,#0x22`
// (CPU_UNCACHED | GPU_CACHED) -> 0x21 (CPU_NO_ACCESS | GPU_CACHED). Site 1, main+0xf49040: the 4 KB pool of two NVNevents (+0xa8, events at +0xb0/+0xf0, offsets 0 and
// 4), `mov w1,#0x12` -> 0x11; the same function's second 0x12 pool (buffers it maps with nvnBufferMap) is left alone. Neither pool is mapped by the game (Longshot:
// no nvnMemoryPoolMap/nvnBufferMap on them; REA/Ghidra 2026-12-07, switch-dumps/ocarina-main/rea/pool-dec1.c: none in the two creators).
// Our gates: the mov sets w1, so each gate sits on the next instruction (`ldr x8,[x8,#0xff0]`, the SetFlags pointer; +0x134 and +0x250), before the blr to
// nvnMemoryPoolBuilderSetFlags(builder, w1); nothing branches to either (whole-binary scan). The gate changes w1 only when it holds the game's value.
// What it does here: on this host a pool's CPU flag only makes nvnMemoryPoolMap/nvnBufferMap answer NULL (hle_nvn.c pool_cpu_map) and changes how textures in the pool
// are uploaded (vka_tex.c); events use the pool's memory directly (nvnEventInitialize). Neither pool holds a texture, so the effect expected is nil: Longshot's win
// (+3.7 % avg, 1 % low +22 % on PC) came from its write-watch/readback of CPU-visible pools, which this host does not have.
#include "hle.h"
#include "dm.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define OOT_POOL_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"

static void oot_pool_gate(uint64_t *r, int param) {
    static int build_ok = -1;
    static const uint32_t game[2] = {0x22, 0x12}, nocpu[2] = {0x21, 0x11};
    static const char *const what[2] = {"descriptor pool", "event pool"};
    int site = param & 1;
    if (build_ok < 0) build_ok = !strcmp(dm_main_build(), OOT_POOL_BUILD);
    const char *e = getenv("DM_OOT_POOL_NOCPU");
    int on = e && e[0] == '1' && !e[1];
    uint32_t w1 = (uint32_t)r[1];
    int set = on && build_ok && w1 == game[site];
    LOG("oot pool: DM_OOT_POOL_NOCPU=%s, %s flags game %#x -> %#x", e && *e ? e : "(unset)", what[site], w1, set ? nocpu[site] : w1);
    if (set) r[1] = nocpu[site];
}

__attribute__((constructor)) static void oot_pool_attach(void) { gate_obs_set(OBS_OOT_POOL, oot_pool_gate); }
