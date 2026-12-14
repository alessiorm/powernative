// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): counts the game's own precomputed culling (romfs
// PreComputedCulling/<scene>/Boxes.bbox + one .bcul per 22 m cell, the actors hidden from it). Reads only; changes nothing.
//
// main+0xbb740 is IsCulled(mgr, banc hash): 1 when the actor is in the list of every active cell (then the actor code puts it to sleep, main+0xa6740 reason bit 11).
// It answers 0 at once unless ([mgr+0x48] & 0x1003) == 0x1003, bit 6 of [mgr+0x4c] is set (SeqOneShotActivateCulling, main+0x32ca180), [mgr+0x50] == 5 (loaded),
// [mgr+0x1d0] (active cells) != 0 and bits 7/8 of [mgr+0x4c] are clear. The gate sits on its epilogue main+0xbb7f0 (ldp x20,x19,[sp,#0x20]; no branch targets it):
// w0 the result, x19 the manager. In the field ~97 % of the cell lists are Land_* scenery, which slot 9 (main+0x34e940) tests itself without IsCulled: a second
// gate (parameter 1) on main+0x34e9fc (ldr x22,[x19,#0x88], past the manager's 0x1003 check, before bit 6; no branch targets it) counts those tests and reads the
// manager from x21. The actor fast path (main+0xa48dc, dungeon rooms) is not counted. bcdec/PVS-FELD-1214.md.
// bcdec/PRECOMPUTED-CULLING-1214.md, bcdec/NUP-MODELLE-CULLING-1214.md.
//
// DM_OOT_PVS_LOG (live, default 1; 0 off): every 5 s one line: calls, culled, the manager's state; and a line whenever the first active cell changes.
#include "hle.h"
#include "dm.h"
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define OOT_PVS_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"

static _Atomic uint64_t g_calls, g_culled, g_s9, g_s9_key, g_next_ns, g_cell = ~0ull;
static _Atomic uint32_t g_f48, g_f4c, g_st, g_act;

static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

static void note_mgr(uint64_t m) {   // the manager's switches as last seen
    if (!m || (m & 7)) return;
    atomic_store_explicit(&g_f48, *(const uint32_t *)(uintptr_t)(m + 0x48), memory_order_relaxed);
    atomic_store_explicit(&g_f4c, *(const uint32_t *)(uintptr_t)(m + 0x4c), memory_order_relaxed);
    atomic_store_explicit(&g_st, *(const uint32_t *)(uintptr_t)(m + 0x50), memory_order_relaxed);
    uint32_t act = *(const uint32_t *)(uintptr_t)(m + 0x1d0), head = *(const uint32_t *)(uintptr_t)(m + 0x1cc);
    atomic_store_explicit(&g_act, act, memory_order_relaxed);
    uint64_t ring = *(const uint64_t *)(uintptr_t)(m + 0x1c0);
    // shortcut: the cell is the ring's first entry as the REA read it (bcdec/PRECOMPUTED-CULLING-1214.md 4); a wrong layout shows as nonsense ids, the counts stay right
    uint64_t cell = act && ring && !(ring & 7) ? *(const uint64_t *)(uintptr_t)(ring + (uint64_t)head * 8) : 0;
    if (atomic_exchange_explicit(&g_cell, cell, memory_order_relaxed) != cell)
        LOG("oot pvs: first active cell %#llx (active cells %u, state %u)", (unsigned long long)cell, act, *(const uint32_t *)(uintptr_t)(m + 0x50));
}

static void oot_pvs_gate(uint64_t *r, int param) {
    static int build_ok = -1;
    if (build_ok < 0) { build_ok = !strcmp(dm_main_build(), OOT_PVS_BUILD); if (!build_ok) LOG("[RED] oot pvs: the gate ran outside main %s; not counted", OOT_PVS_BUILD); }
    if (!build_ok) return;
    const char *e = getenv("DM_OOT_PVS_LOG");
    if (e && e[0] == '0') return;
    if ((param & 0xff) == 1) {   // slot 9 main+0x34e9fc: x21 the manager (just loaded from its global), x19 the pre-actor entry, [x19+0x88] its key
        atomic_fetch_add_explicit(&g_s9, 1, memory_order_relaxed);
        if (r[19] && !(r[19] & 7) && *(const uint64_t *)(uintptr_t)(r[19] + 0x88)) atomic_fetch_add_explicit(&g_s9_key, 1, memory_order_relaxed);
        note_mgr(r[21]);
    } else {                     // IsCulled's epilogue main+0xbb7f0: w0 the result; x19 is the manager only past main+0xbb768 (the early exit 0xbb760 keeps the caller's)
        atomic_fetch_add_explicit(&g_calls, 1, memory_order_relaxed);
        if (r[0] & 1) { atomic_fetch_add_explicit(&g_culled, 1, memory_order_relaxed); note_mgr(r[19]); }
    }
    uint64_t now = mono_ns(), next = atomic_load(&g_next_ns);
    if (now >= next && atomic_compare_exchange_strong(&g_next_ns, &next, now + 5000000000ull) && next) {
        uint64_t c = atomic_exchange(&g_calls, 0), h = atomic_exchange(&g_culled, 0), s = atomic_exchange(&g_s9, 0), k = atomic_exchange(&g_s9_key, 0);
        uint32_t f48 = atomic_load(&g_f48), f4c = atomic_load(&g_f4c);
        LOG("oot pvs: 5 s: scenery (slot 9) %llu tests past the manager check, %llu with a key; actors IsCulled %llu calls, %llu culled; manager [+0x48]&0x1003 %#x (on: 0x1003), on bit6 %u, cell change bit7 %u, event bit8 %u, state %u (ready: 5), active cells %u",
            (unsigned long long)s, (unsigned long long)k, (unsigned long long)c, (unsigned long long)h, f48 & 0x1003, f4c >> 6 & 1, f4c >> 7 & 1, f4c >> 8 & 1, atomic_load(&g_st), atomic_load(&g_act));
    }
}

__attribute__((constructor)) static void oot_pvs_attach(void) { gate_obs_set(OBS_OOT_PVS, oot_pvs_gate); }
