// SPDX-License-Identifier: MIT
// Ocarina of Time (Switch 2) LIFE_CAP slot table for the impostor ring (oot_life.c writes, vka_impostor.c reads). One slot per map placement (entry pointer) of an
// impostor type whose create check LIFE_CAP turned down. created_ns: the last create check (the game only checks entries that are not alive); alive_ns: the last delete check
// (only alive actors get one). The real model stands when alive_ns > created_ns; show the impostor when created_ns > alive_ns and the slot is younger than ~2 s.
#pragma once
#include <stdatomic.h>
#include <stdint.h>

typedef struct {
    _Atomic uint64_t entry;          // 0: free
    _Atomic uint64_t created_ns, alive_ns;
    float pos[3], rot_y, scale;      // rot_y: NaN, the entry's rotation offset is not known (take it from the Banc by position)
    int32_t type;                    // index into DM_OOT_LIFE_IMPOSTOR (oot_life.c)
} oot_life_slot_t;

#define OOT_LIFE_SLOTS 2048
extern oot_life_slot_t oot_life_slot[OOT_LIFE_SLOTS];
