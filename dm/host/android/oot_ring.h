// SPDX-License-Identifier: MIT
// Ocarina of Time (Switch 2): the three impostor rings (bcdec/IMPOSTOR-RINGE-2026-12-09.md), shared by oot_life.c (which placements the game hides) and vka_impostor.h (which
// cards stand). Ring A = [edge0, edge1), B = [edge1, edge2), C = [edge2, the far end); a placement in a ring that is on is a card, nearer than edge0 it is always the model.
// Live (read by each side about twice a second): DM_OOT_RING_A / _B / _C = 1 turn a ring on (default 0), DM_OOT_RING_EDGES=<m>,<m>,<m> (default 150,200,300),
// DM_OOT_IMPOSTOR_FADE=<m> (default 10) the dithered band at the edge of the rings that are on: the card fades in over it while the model still stands, the model goes
// at its inner end (no pop: model and card overlap in the band, both at the same place).
// Distance: horizontal, from the camera (oot_wide.c publishes it at each camera update): the same for the hiding gate and the card pass.
#pragma once
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { float e[3], fade; int on[3]; } oot_ring_cfg;

static inline void oot_ring_read(oot_ring_cfg *c) {
    const char *k[3] = {"DM_OOT_RING_A", "DM_OOT_RING_B", "DM_OOT_RING_C"};
    for (int i = 0; i < 3; i++) { const char *v = getenv(k[i]); c->on[i] = v && atoi(v) == 1; }
    c->e[0] = 150; c->e[1] = 200; c->e[2] = 300;
    const char *v = getenv("DM_OOT_RING_EDGES");
    if (v && *v) {
        float t[3]; char *end; const char *s = v; int n = 0;
        while (n < 3) { double x = strtod(s, &end); if (end == s) break; t[n++] = (float)x; s = end; if (*s == ',') s++; else break; }
        if (n == 3 && t[0] >= 10 && t[1] > t[0] && t[2] > t[1] && t[2] <= 5000) memcpy(c->e, t, sizeof t);
    }
    const char *f = getenv("DM_OOT_IMPOSTOR_FADE"); double fd = f && *f ? atof(f) : 10.0;
    c->fade = fd < 0 ? 0 : fd > 200 ? 200 : (float)fd;
}
static inline int oot_ring_any(const oot_ring_cfg *c) { return c->on[0] || c->on[1] || c->on[2]; }

// Signed depth into the rings that are on: > 0 inside (the distance to the nearer edge of the run of adjacent rings that are on), < 0 outside (minus the distance to the
// nearest such run), -1e9 with no ring on. A run that reaches ring C has no outer edge.
static inline float oot_ring_depth(const oot_ring_cfg *c, float d) {
    float best = -1e9f;
    for (int i = 0; i < 3; i++) {
        if (!c->on[i] || (i && c->on[i - 1])) continue;   // the start of a run
        int j = i; while (j < 2 && c->on[j + 1]) j++;
        float lo = c->e[i], hi = j == 2 ? INFINITY : c->e[j + 1];
        float s = d < lo ? d - lo : d > hi ? hi - d : fminf(d - lo, hi - d);
        if (s > best) best = s;
    }
    return best;
}
// The card's coverage at distance d (0..1, dithered) and whether the model is hidden there (the card fully stands)
static inline float oot_ring_alpha(const oot_ring_cfg *c, float d) {
    float s = oot_ring_depth(c, d);
    if (c->fade < 0.1f) return s >= 0 ? 1.0f : 0.0f;
    float a = s / c->fade + 0.5f;
    return a < 0 ? 0 : a > 1 ? 1 : a;
}
static inline int oot_ring_hide(const oot_ring_cfg *c, float d) { return oot_ring_depth(c, d) >= 0.5f * c->fade; }
static inline int oot_ring_index(const oot_ring_cfg *c, float d) { return d < c->e[0] ? -1 : d < c->e[1] ? 0 : d < c->e[2] ? 1 : 2; }

// The card pass's heartbeat (vka_impostor.h, CLOCK_MONOTONIC ns of its last frame in ring mode): the game hides nothing while it is older than 0.5 s (no pass: no cards)
extern _Atomic uint64_t oot_ring_pass_ns;
// The camera's horizontal position (x, z as two floats), from oot_wide.c's camera update; 0: none yet
extern _Atomic uint64_t oot_ring_cam;
static inline int oot_ring_cam_xz(float *x, float *z) {
    uint64_t v = atomic_load_explicit(&oot_ring_cam, memory_order_relaxed);
    if (!v) return 0;
    uint32_t a = (uint32_t)v, b = (uint32_t)(v >> 32); memcpy(x, &a, 4); memcpy(z, &b, 4);
    return 1;
}
