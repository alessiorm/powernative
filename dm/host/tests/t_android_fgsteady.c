// SPDX-License-Identifier: GPL-3.0-or-later
// Frame generation's timeline (vk_android/vka_fgsteady.h) against a model of a 120 Hz panel: a game at a steady rate whose frames take a varying time on the GPU, two images a
// game frame, shown at the first refresh from half a refresh before their time on that they are done for. Counts the refreshes between images.
//   cc -O2 -Wall -o t_android_fgsteady dm/host/tests/t_android_fgsteady.c -lm && ./t_android_fgsteady
#include "../../gfx/vk_android/vka_fgsteady.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define R 8333333.0
static unsigned seed; static double rnd(void) { seed = seed * 1103515245u + 12345u; return (double)(seed >> 16 & 0x7fff) / 32767.0; }
typedef struct { int by[8], n; double wait; unsigned later, earlier; } result;
// interval: the game frame's (ns); gpu, jitter: the first image is done gpu + 0..jitter after it was handed over; spike: every so many game frames one takes 20 ms more
static result run(double interval, double hold, double gpu, double jitter, int spike, int frames) {
    fgpace p = {0}; fgpace_reset(&p); result r = {0}; double shown = 0, vs0 = 1e12 + 1234567, done_prev = 0; seed = 7;
    for (int f = 0; f < frames; f++) {
        double now = 1e12 + 5e8 + f * interval + rnd() * 1e6, done = now + gpu + rnd() * jitter + (spike && f % spike == spike - 1 ? 2e7 : 0); if (done < done_prev) done = done_prev; done_prev = done;
        for (int i = 0; i < 2; i++) {
            double w = fgpace_next(&p, !i, hold, 2 * hold, i ? done : now, vs0, R);
            assert(fabs((w - vs0) / R - floor((w - vs0) / R + 0.5)) < 1e-3);   // on a refresh
            double from = w - R / 2; if (from < done + FGPACE_LATCH) from = done + FGPACE_LATCH;
            double at = vs0 + ceil((from - vs0) / R - 1e-6) * R; if (at < shown + R) at = shown + R;   // FIFO: one image a refresh
            if (f > 60) { int k = (int)floor((at - shown) / R + 0.5); r.by[k > 7 ? 7 : k]++; r.n++; r.wait += at - now; }
            shown = at;
            if (!i) fgpace_done(&p, done, R);
        }
    }
    r.wait /= r.n; r.later = p.moved_later; r.earlier = p.moved_earlier; return r;
}
static void show(const char *what, result r) {
    printf("%-44s", what); for (int k = 1; k < 8; k++) printf(" %d:%5.1f%%", k, 100.0 * r.by[k] / r.n); printf("  %.1f ms from hand-over, moved later %u, earlier %u\n", r.wait / 1e6, r.later, r.earlier);
}
int main(void) {
    result r = run(4 * R, 2 * R, 12e6, 4e6, 0, 5000); show("30 fps, done 12-16 ms after", r); assert(r.by[2] >= r.n * 0.99);
    r = run(4 * R, 2 * R, 5e6, 12e6, 0, 5000); show("30 fps, done 5-17 ms after", r); assert(r.by[2] >= r.n * 0.98);
    r = run(4 * R, 2 * R, 12e6, 4e6, 50, 5000); show("30 fps, every 50th frame 20 ms late", r); assert(r.by[2] >= r.n * 0.93);
    r = run(4 * R * 1.0005, 2 * R, 12e6, 4e6, 0, 20000); show("the game 0.05 % slower than the panel", r); assert(r.by[2] >= r.n * 0.98);
    r = run(4 * R * 0.9995, 2 * R, 12e6, 4e6, 0, 20000); show("the game 0.05 % faster than the panel", r); assert(r.by[2] >= r.n * 0.98);
    r = run(4 * R, 2 * R, 30e6, 1e6, 0, 5000); show("30 fps, done 30 ms after", r); assert(r.by[2] >= r.n * 0.98);
    double slow = r.wait; r = run(4 * R, 2 * R, 2e6, 1e6, 0, 5000); show("30 fps, done 2 ms after", r); assert(r.wait < slow - 15e6);   // no longer wait than the images need
    r = run(32e6, 2 * R, 12e6, 4e6, 0, 5000); show("31 fps, held two refreshes", r); assert(r.by[2] >= r.n * 0.85 && r.wait < 45e6);
    r = run(27.3e6, 13.65e6, 12e6, 4e6, 0, 5000); show("36.6 fps", r); assert(r.by[1] + r.by[2] >= r.n * 0.97 && r.wait < 45e6);
    // The time needed falls by 20 ms in mid-run: the timeline comes back
    fgpace p = {0}; fgpace_reset(&p); double now = 1e12;
    for (int f = 0; f < 4000; f++, now += 4 * R) { fgpace_next(&p, 1, 2 * R, 4 * R, now, 1e12, R); fgpace_done(&p, now + (f < 1000 ? 25e6 : 5e6), R); fgpace_next(&p, 0, 2 * R, 4 * R, now, 1e12, R); }
    assert(p.moved_earlier >= 1 && p.first - now < 25e6);
    puts("t_android_fgsteady: all right"); return 0;
}
