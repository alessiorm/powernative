// SPDX-License-Identifier: MIT
// The pacing of Native FG (the motion-vector engine, vka_fgmv.c; vka_framegen.c mv_frame): when the game's frame rate is steady enough to put one generated frame
// between two game frames, and how long each image is held. The math alone, no Vulkan (tested on the host, dm/host/tests/t_android_fgnpace.c). Written for Native FG,
// which only ever asks for one generated frame a game frame; it is independent of LSFG's pacer (lsfg/lsfg_pacer.c), so a build without LSFG (-PnxLsfg=false) has it.
//
// A game frame's interval is taken from the times the caller passes (the game's frame time, or the present's). It is not taken while the cadence is unsettled: at the
// start, after a gap (an interval of 0 or over NP_GAP s), and for NP_SETTLE s after either; a burst of short intervals (a drained queue: under a third of the smoothed
// one) is skipped for up to NP_BURST frames. When the present thread itself was held by the display (it waited for an image, not for the game) the interval is the
// measured one less that wait, so the pacing does not lengthen itself. The smoothed interval follows each sample by NP_EMA; each image is then held for an equal share.
#ifndef VKA_FGNPACE_H
#define VKA_FGNPACE_H
#include <math.h>
#include <stddef.h>
#include <stdint.h>

// Both engines hold changes to the measured refresh budget to avoid oscillation.
// A movie has its own clock. Reserve a refresh per picture immediately, even
// while the held budget and the smoothed interval still describe gameplay.
static inline size_t vka_fg_movie_fit(size_t held, uint64_t refresh_ns, int hz) {
    if (!held || !refresh_ns || hz <= 0) return held;
    double n = 1e9 / (double)refresh_ns / hz;
    size_t fit = n < 1.9 ? 0 : (size_t)(n + 0.1) - 1;
    return fit < held ? fit : held;
}

#define NP_GAP 0.1        // s: a longer interval (under 10 fps) is a stall, not the cadence
#define NP_SETTLE 1.0     // s: no plan for this long after the start or a stall
#define NP_EMA 0.25       // the smoothed interval moves this share of the way to each sample
#define NP_BURST 4        // short intervals in a row skipped before they count
#define NP_BURST_DIV 3.0  // short: under the smoothed interval / this

typedef struct {
    double last;          // the previous frame's time (0: none yet)
    double smoothed;      // the smoothed game frame interval (s, 0: none)
    double settle_until;  // no plan before this time (0: settled)
    unsigned burst;       // short intervals in a row
} vka_fgnpace;

typedef struct {
    double now, period;   // the frame's time and the game's requested period (s)
    uint64_t rns;         // the panel's refresh (ns, 0: unknown)
    int prev_gen;         // the frame before generated
    double acq_wait, game_wait;   // the present thread's waits before this frame: for a swapchain image, for the game (s)
    int decoupled;        // the game's speed follows its rate (uncapped display-interval mode)
} vka_fgnpace_in;

static inline void vka_fgnpace_reset(vka_fgnpace *p) { p->last = p->smoothed = p->settle_until = 0; p->burst = 0; }

// The interval to take when the display, not the game, held the present thread (0: the measured one)
static inline double vka_fgnpace_display_held(const vka_fgnpace_in *in, double measured) {
    double half = in->rns ? (double)in->rns * 0.5e-9 : 0.004;
    if (!in->prev_gen || in->acq_wait < half || in->game_wait >= 0.002) return 0;
    double v = measured - in->acq_wait; if (v < in->period) v = in->period;
    double r = in->rns ? (double)in->rns * 1e-9 : 0;
    int uncapped = r > 0 && (in->decoupled || (r < 0.010 && in->period <= 1.05 * r));
    if (uncapped && in->period < 1.9 * r && v < 2 * r) v = 2 * r;   // never under two refreshes there, or generation flips on and off at 1.9
    return v;
}

// One game frame: 1 when one frame is to be generated before it (the cadence is settled), else 0
static inline int vka_fgnpace_plan(vka_fgnpace *p, const vka_fgnpace_in *in) {
    double t = in->now;
    if (p->last <= 0) { p->last = t; return 0; }
    double iv = t - p->last; p->last = t;
    if (iv <= 0 || iv > NP_GAP) { p->smoothed = 0; p->burst = 0; p->settle_until = t + NP_SETTLE; return 0; }
    double floor_iv = 0;
    if (p->smoothed > 0 && iv < p->smoothed / NP_BURST_DIV) {
        if (++p->burst <= NP_BURST) { if (p->settle_until) p->settle_until += iv; return 0; }
        floor_iv = p->smoothed / NP_BURST_DIV;
    } else p->burst = 0;
    double held = vka_fgnpace_display_held(in, iv);
    double sample = held > 0 ? held : iv > floor_iv ? iv : floor_iv;
    p->smoothed = p->smoothed > 0 ? p->smoothed + (sample - p->smoothed) * NP_EMA : sample;
    if (p->settle_until) { if (t < p->settle_until) return 0; p->settle_until = 0; }
    return 1;
}

// How long each image (ng generated frames, then the game frame) is held: an equal share of the interval, kept on whole refreshes when it is close to them
static inline double vka_fgnpace_hold(double interval, size_t ng, uint64_t rns) {
    if (!ng) return 0;
    double h = interval / (double)(ng + 1);
    if (!rns) return h;
    double r = (double)rns * 1e-9, n = h / r, below = floor(n), above = ceil(n);
    if (below >= 1 && n - below <= 0.15) return below * r;   // a little over a whole number of refreshes: that number (34 ms on 60 Hz -> 33.3)
    if (above >= 1 && above > n && above - n <= 0.02) return above * r;   // just under one (an off-nominal 59.94 Hz panel): up to it
    return h;
}
#endif
