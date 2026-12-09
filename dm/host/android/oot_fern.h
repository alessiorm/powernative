// SPDX-License-Identifier: MIT
// Ocarina of Time (Switch 2): the far cache (DM_VK_FERN_CACHE, bcdec/FERN-CACHE-2026-12-09.md), shared by oot_cull.c (calcView lets a model wholly beyond D draw only in
// its slice: hash(model) % S == frame % S, or in the edge band, or while the cache asks for a full frame) and vka_fern.h (the layer: it keeps what the slices drew,
// carries it to each frame's camera and puts it into the scene before its translucent draws). The cache writes, calcView reads; all relaxed (a torn pair mistimes one model).
#pragma once
#include <stdatomic.h>
#include <stdint.h>
extern _Atomic uint64_t oot_fern_alive_ns;       // CLOCK_MONOTONIC of the layer's last frame: calcView slices only while it is younger than 0.1 s; 0 after a try that failed
extern _Atomic uint64_t oot_fern_full_until_ns;  // until then calcView slices nothing (a jump, a fast turn, too many holes, a new area)
extern _Atomic uint32_t oot_fern_frame;          // the layer's frame count: the slice drawn now is frame % S
extern _Atomic uint32_t oot_fern_s;              // S now (DM_VK_FERN_CACHE_SLICES, lowered while the camera moves fast)
extern _Atomic uint32_t oot_fern_aspect_bits;    // the scene's width / height as float bits (the edge band's horizontal extent)
