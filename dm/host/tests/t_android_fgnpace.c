// Native FG's pacing (dm/gfx/vk_android/vka_fgnpace.h, used by vka_framegen.c mv_frame): when one frame is generated between two game frames, and the hold of each image.
// 1. A steady 30 fps game: a frame generated from the second game frame on, the smoothed interval at 33.3 ms, each image held 16.7 ms on a 60 Hz panel.
// 2. A stall (an interval over 100 ms, or one of 0): nothing generated for 1 s after it, then again.
// 3. A burst of short intervals (a drained queue): up to 4 skipped, the 5th taken, no shorter than a third of the smoothed interval.
// 4. The present thread held by the display (it waited for an image, not for the game): that wait is taken off the interval, never under the game's period, and in
//    an uncapped display-interval mode never under two refreshes.
// 5. The hold: an equal share, snapped to whole refreshes near them (34 ms on 60 Hz, a 59.94 Hz panel), none without generated frames.
// 6. Reset forgets everything.
#include <math.h>
#include <stdio.h>
#include "../../gfx/vk_android/vka_fgnpace.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define NEAR(a, b) (fabs((a) - (b)) < 1e-6)

static int frame(vka_fgnpace *p, double t, int prev, double acq, double gw) {
    vka_fgnpace_in in = {t, 1.0 / 30, 16666667ull, prev, acq, gw, 0};
    return vka_fgnpace_plan(p, &in);
}

int main(void) {
    CHECK(vka_fg_movie_fit(1, 16666667, 60) == 0, "60 Hz movie takes every refresh");
    CHECK(vka_fg_movie_fit(3, 8333333, 60) == 1, "120 Hz panel has one spare refresh per picture");
    CHECK(vka_fg_movie_fit(1, 16666667, 30) == 1, "30 Hz movie still fits");
    CHECK(vka_fg_movie_fit(1, 8333333, 30) == 1, "never raise the held budget");
    CHECK(vka_fg_movie_fit(2, 16666667, 0) == 2, "restore gameplay budget after movie");
    vka_fgnpace p; vka_fgnpace_reset(&p);
    double t = 10.0, dt = 1.0 / 30;
    CHECK(frame(&p, t, 0, 0, 0) == 0, "the first frame only starts the clock");
    int g = 0; for (int i = 0; i < 60; i++) { t += dt; g += frame(&p, t, g > 0, 0, 0.005); }
    CHECK(g == 60, "steady 30 fps: %d of 60 generated", g);
    CHECK(fabs(p.smoothed - dt) < 1e-9, "smoothed %.6f", p.smoothed);
    CHECK(NEAR(vka_fgnpace_hold(p.smoothed, 1, 16666667ull), 1.0 / 60), "hold %.6f", vka_fgnpace_hold(p.smoothed, 1, 16666667ull));
    // 2. a stall
    t += 0.25; CHECK(frame(&p, t, 1, 0, 0) == 0 && p.smoothed == 0, "a 250 ms gap: nothing, the smoothed interval forgotten");
    int n = 0; double t0 = t; while (t - t0 < 0.99) { t += dt; n += frame(&p, t, 0, 0, 0.005); }
    CHECK(n == 0, "settling: %d generated within 1 s", n);
    t += dt; t += dt; CHECK(frame(&p, t - dt, 0, 0, 0.005) + frame(&p, t, 0, 0, 0.005) >= 1, "generating again after 1 s");
    t += dt; frame(&p, t, 1, 0, 0.005);
    CHECK(frame(&p, t, 1, 0, 0) == 0 && p.settle_until > 0, "an interval of 0 is a stall too");
    // 3. a burst
    vka_fgnpace_reset(&p); t = 20; frame(&p, t, 0, 0, 0); for (int i = 0; i < 30; i++) { t += dt; frame(&p, t, 1, 0, 0.005); }
    double before = p.smoothed; int got = 0;
    for (int i = 0; i < 4; i++) { t += 0.002; got += frame(&p, t, 1, 0, 0.005); }
    CHECK(got == 0 && p.smoothed == before, "4 short intervals skipped (%d, %.6f)", got, p.smoothed);
    t += 0.002; CHECK(frame(&p, t, 1, 0, 0.005) == 1, "the 5th taken");
    CHECK(NEAR(p.smoothed, before + (before / 3 - before) * 0.25), "taken at a third of the smoothed interval: %.6f", p.smoothed);
    t += dt; frame(&p, t, 1, 0, 0.005); CHECK(p.burst == 0, "a normal interval ends the burst");
    // 4. held by the display
    vka_fgnpace_in in = {0, 1.0 / 30, 16666667ull, 1, 0.012, 0.0005, 0};
    CHECK(NEAR(vka_fgnpace_display_held(&in, 0.050), 0.038), "50 ms less a 12 ms acquire wait: %.6f", vka_fgnpace_display_held(&in, 0.050));
    CHECK(NEAR(vka_fgnpace_display_held(&in, 0.040), 1.0 / 30), "never under the period");
    in.game_wait = 0.003; CHECK(vka_fgnpace_display_held(&in, 0.050) == 0, "waited for the game: the measured interval");
    in.game_wait = 0; in.acq_wait = 0.005; CHECK(vka_fgnpace_display_held(&in, 0.050) == 0, "a short acquire wait: the measured interval");
    in.acq_wait = 0.012; in.prev_gen = 0; CHECK(vka_fgnpace_display_held(&in, 0.050) == 0, "nothing generated before: the measured interval");
    vka_fgnpace_in up = {0, 1.0 / 120, 8333333ull, 1, 0.006, 0, 0};
    CHECK(NEAR(vka_fgnpace_display_held(&up, 0.012), 2 * 0.008333333), "uncapped at 120 Hz: never under two refreshes (%.6f)", vka_fgnpace_display_held(&up, 0.012));
    // 5. the hold
    CHECK(NEAR(vka_fgnpace_hold(0.034, 1, 16666667ull), 0.016666667), "34 ms: two whole refreshes' share");
    CHECK(NEAR(vka_fgnpace_hold(1.0 / 30, 1, 16683333ull), 0.016683333), "59.94 Hz: up to one refresh");
    CHECK(NEAR(vka_fgnpace_hold(0.040, 1, 16666667ull), 0.020), "20 ms: not near a refresh, kept");
    CHECK(vka_fgnpace_hold(0.033, 0, 16666667ull) == 0, "nothing generated: no hold");
    CHECK(NEAR(vka_fgnpace_hold(0.033, 1, 0), 0.0165), "no refresh known: the plain share");
    // 6. reset
    vka_fgnpace_reset(&p); CHECK(p.last == 0 && p.smoothed == 0 && p.settle_until == 0 && p.burst == 0, "reset");
    printf("t_android_fgnpace: %d failed\n", fails);
    return fails != 0;
}
