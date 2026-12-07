// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): the engine's own far actors (HLOD) seen, and the near actors'
// display radius scaled so the game's far actors take over sooner (DM_OOT_FAR_LOG, DM_OOT_NEAR_RADIUS). bcdec/REA-FERNAKTEURE-2026-12-08.md.
//
// A map placement (entry) is created when an observer point is inside its radius and the actor deletes itself outside a larger one. The create checks main+0x9cd80 and
// main+0x1aaba0 take GameActorInfo.DisplayRadius (+0xa8; CalcRadius +0x88 for an actor with UsePreActorRenderer) and the delete check main+0x9f7e0 DisplayRadius +
// DeleteRadiusOffset (+0xa4), all three through main+0x34d9b0 (the placement's scale applied, the radius back in w0, the distance type in the upper word). The gates sit on the
// first instruction after that call (main+0x9ceec x22 the entry, main+0x1aac48 and main+0x9fa90 x21 the entry), before w0 is read. The entry's actor parameters are at
// [entry+0x58]: flags at +0xbc (bit 17 IsFarActor, set at main+0x3adaeac from GameActorInfo+0xe1), GameActorInfo at +0xc8. No game code reads bit 17 for a distance: a far actor
// is an ordinary actor with its own (large) radius, its near counterparts list the far ones to delete (FarDeleteGroups, Banc). So shrinking the near radius only helps where far
// actors exist; without them it is a plain draw-distance cut, which is not the goal.
// DM_OOT_FAR_LOG=1 (live): one line every 10 s: checks of far and near entries and the largest radius of each (reads only). DM_OOT_NEAR_RADIUS=<0.2..1> (live; unset or 1: off): the
// radius of a near entry times the factor, never below min(radius, DM_OOT_NEAR_RADIUS_MIN, default 100), and only once a far actor has been checked in this run.
// shortcut: the "far actor seen" switch is per run, not per map; upgrade when a map without far actors shows holes after a field visit
#include "hle.h"
#include "dm.h"
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define OOT_FAR_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"
enum { E_PARAM = 0x58, P_FLAGS = 0xbc, FAR_BIT = 1u << 17 };

static _Atomic uint64_t g_far, g_near, g_scaled, g_next_ns;
static _Atomic uint32_t g_far_max, g_near_max;   // float bits of positive floats order like the floats
static _Atomic int g_far_seen;

static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static float bitsf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static double env_num(const char *k, double def) { const char *e = getenv(k); char *end; double v = e && *e ? strtod(e, &end) : def; return e && *e && *end ? def : v; }
static void max_u32(_Atomic uint32_t *m, uint32_t v) { uint32_t o = atomic_load(m); while (v > o && !atomic_compare_exchange_weak(m, &o, v)) {} }

static void oot_far_gate(uint64_t *r, int param) {
    static int build_ok = -1;
    if (build_ok < 0) build_ok = !strcmp(dm_main_build(), OOT_FAR_BUILD);
    if (!build_ok) return;
    uint64_t entry = r[param & 31];
    if (!entry || (entry & 7)) return;
    uint64_t p = *(const uint64_t *)(uintptr_t)(entry + E_PARAM);
    if (!p || (p & 7)) return;
    int far = !!(*(const uint32_t *)(uintptr_t)(p + P_FLAGS) & FAR_BIT);
    uint32_t rb = (uint32_t)r[0];
    float rad = bitsf(rb);
    if (!(rad > 0)) return;   // negative: the game's "always present"; NaN left alone
    const char *log = getenv("DM_OOT_FAR_LOG");
    if (log && log[0] == '1') {
        atomic_fetch_add_explicit(far ? &g_far : &g_near, 1, memory_order_relaxed);
        max_u32(far ? &g_far_max : &g_near_max, rb);
        uint64_t now = mono_ns(), next = atomic_load(&g_next_ns);
        if (now >= next && atomic_compare_exchange_strong(&g_next_ns, &next, now + 10000000000ull) && next)
            LOG("oot far: 10 s: far actor checks %llu (largest radius %.0f), near %llu (largest %.0f), near radii scaled %llu",
                (unsigned long long)atomic_exchange(&g_far, 0), bitsf(atomic_exchange(&g_far_max, 0)), (unsigned long long)atomic_exchange(&g_near, 0),
                bitsf(atomic_exchange(&g_near_max, 0)), (unsigned long long)atomic_exchange(&g_scaled, 0));
    }
    if (far) { atomic_store_explicit(&g_far_seen, 1, memory_order_relaxed); return; }
    double f = env_num("DM_OOT_NEAR_RADIUS", 1);
    if (!(f >= 0.2 && f < 1) || !atomic_load_explicit(&g_far_seen, memory_order_relaxed)) return;
    double lo = env_num("DM_OOT_NEAR_RADIUS_MIN", 100), nr = rad * f;
    if (nr < (rad < lo ? rad : lo)) nr = rad < lo ? rad : lo;
    float out = (float)nr; uint32_t ob; memcpy(&ob, &out, 4);
    r[0] = (r[0] & 0xffffffff00000000ull) | ob;   // the distance type in the upper word stays
    atomic_fetch_add_explicit(&g_scaled, 1, memory_order_relaxed);
}

__attribute__((constructor)) static void oot_far_attach(void) { gate_obs_set(OBS_OOT_FAR, oot_far_gate); }
