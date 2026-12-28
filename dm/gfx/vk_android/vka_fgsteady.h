// SPDX-License-Identifier: GPL-3.0-or-later
// When frame generation's images are shown (DM_LSFG_STEADY, vka_present.c; Evenwake a46d3251): one timeline on the panel's refreshes. Every image follows the one before by its hold, and the
// timeline moves only when images turn out late, or early for a long while.
// Before, a game frame's first image (a generated one) was asked for at once, before the GPU had made it, and came to the screen a refresh late; the next was timed from when
// the first was done and came on time: 25 ms and 8 ms in turn on a 120 Hz panel instead of 16.7 and 16.7 (Ocarina of Time at 30 fps on an AYN Thor).
// Plain arithmetic, no Vulkan: t_android_fgsteady.c runs it. Times in ns, all on one clock
#ifndef VKA_FGSTEADY_H
#define VKA_FGSTEADY_H
#include <stdint.h>
#include <math.h>
#define FGPACE_LATCH 3000000.0   // an image must be done this long before the refresh that shows it (1.6 ms was seen to do on the Thor)
#define FGPACE_SPARE 4000000.0   // left between an image and its refresh when the timeline comes earlier: a busy GPU's frames differ by this much
#define FGPACE_CALM 300          // game frames without need of the time given before the timeline comes a refresh earlier
#define FGPACE_AGAIN 60          // a first image late by up to a refresh moves the timeline only when another was late this many game frames ago or less
typedef struct {
    double t;            // the last image's time on the timeline (not rounded to a refresh); 0: none yet
    double first;        // the refresh this game frame's first image was given
    double seen, iv;     // when the last game frame came; the game frames' interval, averaged over about 60
    double worst;        // the latest "done" against its refresh in this calm stretch (negative: early)
    int calm, since;     // game frames in the stretch; game frames since the last late one
    unsigned moved_later, moved_earlier;   // for the log
} fgpace;
static inline void fgpace_reset(fgpace *p) { unsigned a = p->moved_later, b = p->moved_earlier; *p = (fgpace){.worst = -1e18, .since = 1 << 20, .moved_later = a, .moved_earlier = b}; }
static inline double fgpace_grid(double t, double vsync, double refresh) { return vsync > 0 ? vsync + floor((t - vsync) / refresh + 0.5) * refresh : t; }
// The next image's refresh: hold after the image before; the first of a game frame never more than two of its game frame's intervals from now, no image in the past
static inline double fgpace_next(fgpace *p, int first, double hold, double game, double now, double vsync, double refresh) {
    if (first) {
        double dt = now - p->seen;
        if (p->iv <= 0 || p->iv < 0.7 * game || p->iv > 1.4 * game) p->iv = game;   // the start, or another rate
        else if (dt > 0.5 * p->iv && dt < 2 * p->iv) p->iv += (dt - p->iv) / 60;
        p->seen = now;
    }
    // The game's own average rate, not the last frames': a hold rounded to two refreshes at 31 fps would fall behind the game by 1.3 ms a frame. As good as whole refreshes: those
    if (p->iv > 0) { hold *= p->iv / game; double w = floor(hold / refresh + 0.5); if (w >= 1 && fabs(hold - w * refresh) < 0.004 * hold) hold = w * refresh; }
    if (hold < refresh) hold = refresh;
    double t = p->t > 0 ? p->t + hold : now + refresh;
    if (first && p->t > 0 && t > now + 2 * game) t = now + 2 * game;
    if (t < now) t = now + refresh;
    p->t = t; t = fgpace_grid(t, vsync, refresh);
    if (first) p->first = t;
    return t;
}
// The first image was done on the GPU at this time: the images after it, and every later game frame's, move with it when it was too late for its refresh
static inline void fgpace_done(fgpace *p, double done, double refresh) {
    double late = done + FGPACE_LATCH - p->first; if (p->t <= 0 || p->first <= 0) return;
    if (p->since < 1 << 20) p->since++;
    if (late > 0) {
        if (late > refresh || p->since <= FGPACE_AGAIN) { p->t += ceil(late / refresh) * refresh; p->moved_later++; }
        p->since = 0; p->calm = 0; p->worst = -1e18; return;
    }
    if (late > p->worst) p->worst = late;
    if (++p->calm >= FGPACE_CALM || (p->calm >= 90 && p->worst < -2.5 * refresh)) {   // far too early (after a load's long frames): soon
        if (p->worst < -(refresh + FGPACE_SPARE)) { p->t -= refresh; p->moved_earlier++; }
        p->calm = 0; p->worst = -1e18;
    }
}
#endif
