// SPDX-License-Identifier: MIT
// Ocarina of Time (Switch 2) LIFE_CAP slot table for the impostor ring (oot_life.c writes, vka_impostor.c reads). One slot per map placement (entry pointer) of an
// impostor type whose create or pre-actor display check LIFE_CAP turned down. created_ns: the last such check (the game only checks entries that are not alive); alive_ns: the last delete check
// (only alive actors get one). The real model stands when alive_ns > created_ns; show the impostor when created_ns > alive_ns and the slot is younger than ~2 s.
// shortcut: created_ns means "a capped create-kind check ran", not "it failed". For PreActorRenderer scenery (Land_, UsePreActorRenderer) the display check main+0x2c2ee90 is a
// stateless "inside any observer's radius" test (B) that may run while the model is shown, and only real actors (< CalcRadius) get delete checks: a fresh created_ns does not
// prove the model is hidden (V). Upgrade: gate the check's result (its returns) instead of the radius, or let the reader also require distance > cap.
#pragma once
#include <stdatomic.h>
#include <stdint.h>

typedef struct {
    _Atomic uint64_t entry;          // 0: free
    _Atomic uint64_t created_ns, alive_ns;
    float pos[3], rot_y, scale;      // rot_y: NaN, the entry's rotation offset is not known (take it from the Banc by position)
    int32_t type;                    // index into DM_OOT_LIFE_IMPOSTOR (oot_life.c)
    _Atomic int32_t card;            // the rings (oot_ring.h): 0 not looked up yet, 1 the atlas has this placement's card (vka_impostor.h found it), -1 it has none; the game may hide it only at 1
} oot_life_slot_t;

#define OOT_LIFE_SLOTS 2048
extern oot_life_slot_t oot_life_slot[OOT_LIFE_SLOTS];
