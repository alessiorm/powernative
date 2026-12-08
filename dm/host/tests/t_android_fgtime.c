// The desired present time with frame generation (dm/gfx/vk_android/vka_fgtime.h, vka_present.c present_one) in a timing model: a panel at a fixed refresh, a
// present thread held by the swapchain (image n is taken once image n-2 is on screen: FIFO, three images) and a producer that makes the images at the requested
// rate (x2, x3 or x4 frame generation; it waits while two images are queued). Each image is shown at the first refresh at or after the time sent (the desired time
// less half a refresh). Checked for each rate and panel, with DM_LSFG_PACE_GAME on and off, without and with jitter on "now" and on the last present time, and with
// a reported refresh 0.05 % off the panel's: the long-run rate of the desired times is the requested rate (0.5 %), every time lies on the panel's refreshes, at least
// one refresh after now and after the time before. Also: the chain alone (no pull back, "now" far behind) keeps the requested rate; whole-refresh periods (60 fps on
// a 60 or 120 Hz panel) give the same number of refreshes for every image; without frame generation or with DM_VK_FG_GRID=0 the time is the chained one, not moved
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../gfx/vk_android/vka_fgtime.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint64_t rng = 88172645463325252ull;
static uint64_t rnd(uint64_t n) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return n ? rng % n : 0; }
static int64_t jit(int64_t j) { return j ? (int64_t)rnd((uint64_t)(2 * j + 1)) - j : 0; }

enum { N = 20000 };
static const uint64_t t0 = 1000000000000ull;
static double g_rt;   // the panel's true refresh (ns)
static uint64_t vs_at(int64_t k) { return t0 + (uint64_t)llround((double)k * g_rt); }
static uint64_t vs_on_or_after(uint64_t t) { return t <= t0 ? t0 : vs_at((int64_t)ceil((double)(t - t0) / g_rt - 1e-9)); }
static uint64_t vs_before(uint64_t t) { return t <= t0 ? t0 : vs_at((int64_t)floor((double)(t - t0) / g_rt)); }
static uint64_t dist_grid(uint64_t t) { uint64_t a = vs_before(t), b = vs_on_or_after(t); return t - a < b - t ? t - a : b - t; }

typedef struct { double rate, shown; int gaps[8]; int bad_grid, bad_floor, bad_order; } result;
static uint64_t sent[N], disp[N], nows[N];

// One run. fps: the requested rate; hz: the panel; mult: frame generation's multiplier (first image of each game frame); pace: DM_LSFG_PACE_GAME;
// jn: jitter on now (0..jn ns); jv: on the last present time (+-jv ns); err: the reported refresh against the panel's; chain: images always ready, the present
// thread held by the swapchain only
static result run(double fps, double hz, int mult, int pace, int64_t jn, int64_t jv, double err, int chain) {
    result r; memset(&r, 0, sizeof r);
    g_rt = 1e9 / hz;
    uint64_t R = (uint64_t)llround(g_rt * (1 + err)), P = (uint64_t)llround(1e9 / fps), last = 0, tp = t0;
    int64_t frac = 0;
    if (P < R) P = R;   // (vka_present.c: with frame generation at least one refresh)
    for (int n = 0; n < N; n++) {
        if (chain) tp = t0;
        else if (n) { tp += P; if (n >= 2 && nows[n - 2] > tp) tp = nows[n - 2]; }
        uint64_t now = tp;
        if (n >= 2 && disp[n - 2] > now) now = disp[n - 2];
        now += jn ? rnd((uint64_t)jn + 1) : 0;
        nows[n] = now;
        uint64_t vs = (uint64_t)((int64_t)vs_before(now) + jit(jv));
        uint64_t w = vkft_next(&last, &frac, now, P, R, vs, 1, n % mult == 0, pace, 1);
        sent[n] = w; disp[n] = vs_on_or_after(w - R / 2);
        uint64_t tol = (uint64_t)jv + (uint64_t)(8 * fabs((double)R - g_rt)) + 2;
        if (dist_grid(w) > tol) r.bad_grid++;
        if (w < now + R) r.bad_floor++;
        if (n && w + 2 * tol < sent[n - 1] + R) r.bad_order++;   // (both times off the true refresh by up to tol: the last present time's jitter)
        if (n > N / 10) { long g = lround((double)(disp[n] - disp[n - 1]) / g_rt); r.gaps[g < 0 ? 0 : g > 7 ? 7 : g]++; }
    }
    int a = N / 10;
    r.rate = (N - 1 - a) / ((double)(sent[N - 1] - sent[a]) / 1e9);
    r.shown = (N - 1 - a) / ((double)(disp[N - 1] - disp[a]) / 1e9);
    return r;
}

static void gaps_str(const result *r, char *s, size_t n) {
    size_t o = 0; s[0] = 0;
    for (int g = 0; g < 8; g++) if (r->gaps[g] && o < n) o += (size_t)snprintf(s + o, n - o, " %d:%d", g, r->gaps[g]);
}

int main(int argc, char **argv) {
    int verbose = argc > 1 && !strcmp(argv[1], "-v");
    static const struct { double fps, hz; } cases[] = {{60, 60}, {60, 90}, {60, 120}, {60, 144}, {30, 60}, {30, 90}, {40, 120}, {60, 165}};
    static const struct { int64_t jn, jv; double err; const char *name; } jits[] = {
        {0, 0, 0, "no jitter"}, {500000, 30000, 0, "jitter"}, {500000, 30000, 0.0005, "jitter, refresh +0.05 %"}, {500000, 30000, -0.0005, "jitter, refresh -0.05 %"}};
    char gs[96];
    if (verbose) printf("%-24s %-9s %-4s %-3s %10s %10s  refreshes between shown images\n", "noise", "case", "pace", "x", "desired/s", "shown/s");
    for (size_t j = 0; j < sizeof jits / sizeof *jits; j++)
        for (size_t c = 0; c < sizeof cases / sizeof *cases; c++)
            for (int pace = 1; pace >= 0; pace--)
                for (int m = 2; m <= 4; m++) {
                    result r = run(cases[c].fps, cases[c].hz, m, pace, jits[j].jn, jits[j].jv, jits[j].err, 0);
                    double e = fabs(r.rate / cases[c].fps - 1);
                    CHECK(e <= 0.005, "%g fps on %g Hz x%d pace %d (%s): %.3f desired times a second", cases[c].fps, cases[c].hz, m, pace, jits[j].name, r.rate);
                    CHECK(!r.bad_grid && !r.bad_floor && !r.bad_order, "%g fps on %g Hz x%d pace %d (%s): off the grid %d, under a refresh ahead %d, under a refresh after the one before %d",
                          cases[c].fps, cases[c].hz, m, pace, jits[j].name, r.bad_grid, r.bad_floor, r.bad_order);
                    if (verbose) { gaps_str(&r, gs, sizeof gs);
                        printf("%-24s %3g on %3g %-4d %-3d %10.3f %10.3f %s\n", jits[j].name, cases[c].fps, cases[c].hz, pace, m, r.rate, r.shown, gs); }
                }
    // The chain alone: no pull back, "now" far behind the chain (never limiting): after N images the time is within one refresh of N periods
    for (size_t c = 0; c < sizeof cases / sizeof *cases; c++) {
        g_rt = 1e9 / cases[c].hz;
        uint64_t R = (uint64_t)llround(g_rt), P = (uint64_t)llround(1e9 / cases[c].fps), last = 0, first = 0;
        int64_t frac = 0;
        if (P < R) P = R;
        for (int n = 0; n < N; n++) { uint64_t w = vkft_next(&last, &frac, t0, P, R, t0, 1, 0, 0, 1); if (!n) first = w; }
        uint64_t want = first + (uint64_t)(N - 1) * P, d = last > want ? last - want : want - last;
        CHECK(d <= R, "chain alone, %g fps on %g Hz: %llu ns off %d periods", cases[c].fps, cases[c].hz, (unsigned long long)d, N - 1);
        if (verbose) printf("chain alone %3g on %3g: last time %.3f ms off %d periods\n", cases[c].fps, cases[c].hz, (double)d / 1e6, N - 1);
    }
    // Whole-refresh periods (60 fps x2 on a 60 or 120 Hz panel, also at 59.8 / 119.6 Hz, with jitter): every image is shown the same number of refreshes after the one before
    static const struct { double fps, hz; int k; } whole[] = {{60, 60, 1}, {60, 120, 2}, {59.8, 59.8, 1}, {59.8, 119.6, 2}, {30, 60, 2}, {40, 120, 3}};
    for (size_t c = 0; c < sizeof whole / sizeof *whole; c++)
        for (int pace = 0; pace <= 1; pace++) {
            result r = run(whole[c].fps, whole[c].hz, 2, pace, 500000, 30000, 0, 0);
            int other = 0; for (int g = 0; g < 8; g++) if (g != whole[c].k) other += r.gaps[g];
            CHECK(!other, "%g fps on %g Hz pace %d: %d images not %d refreshes after the one before", whole[c].fps, whole[c].hz, pace, other, whole[c].k);
        }
    // Without frame generation, or with DM_VK_FG_GRID=0: the chained time (the time before plus the period, never before now; DM_LSFG_PACE_GAME's pull back with
    // frame generation), not moved to the grid; the part of a refresh is dropped, so turning the grid on again starts from whole refreshes
    {
        uint64_t R = 16666667, last = 0; int64_t frac = 0;
        for (int fg = 0; fg <= 1; fg++)
            for (int n = 0; n < 2000; n++) {
                uint64_t now = t0 + (uint64_t)n * 20000000 + rnd(3000000), P = 25000000 + rnd(9000000), vs = t0 + rnd(1000000), prev = last;
                int first = n % 2 == 0;
                uint64_t want = prev ? prev + P : now;
                if (want < now) want = now;
                if (fg && first && prev && want > now + P) want = now + P > prev + R ? now + P : prev + R;
                frac = (int64_t)rnd(1000) - 500;
                uint64_t w = vkft_next(&last, &frac, now, P, R, vs, fg, first, 1, 0);
                CHECK(w == want && last == want && frac == 0, "grid off, fg %d, image %d: %llu, the chained time %llu, part of a refresh %lld", fg, n, (unsigned long long)w,
                      (unsigned long long)want, (long long)frac);
            }
    }
    // A new chain (after a new swapchain, a new refresh, frame generation off: the caller sets *last to 0) starts from now: on the grid, a refresh ahead, nothing carried
    {
        uint64_t R = 11111111, last = 0; int64_t frac = 1234567;
        uint64_t now = t0 + 5000000, w = vkft_next(&last, &frac, now, 16666667, R, t0, 1, 1, 1, 1);
        CHECK(frac == 0 && w >= now + R && w < now + 2 * R && (w - t0) % R == 0, "new chain: %llu, part %lld", (unsigned long long)(w - now), (long long)frac);
        // 1.5 refreshes: 2, 1, 2, 1 refreshes from there
        uint64_t prev = w; int steps[6];
        for (int i = 0; i < 6; i++) { w = vkft_next(&last, &frac, now, 16666667, R, t0, 1, 0, 1, 1); steps[i] = (int)((w - prev + R / 2) / R); prev = w; }
        CHECK(steps[0] + steps[1] == 3 && steps[2] + steps[3] == 3 && steps[4] + steps[5] == 3 && steps[0] != steps[1], "1.5 refreshes: %d %d %d %d %d %d", steps[0], steps[1], steps[2],
              steps[3], steps[4], steps[5]);
    }
    // DM_LSFG_PACE_GAME pulls a chain running ahead back to one hold from now (still a refresh after the one before), on the grid, and starts the part of a refresh again
    {
        uint64_t R = 11111111, now = t0 + 100 * R, last = now + 10 * R; int64_t frac = 3000000;
        uint64_t w = vkft_next(&last, &frac, now, 16666667, R, t0, 1, 1, 1, 1);
        CHECK(w == last && w == now + 11 * R && frac == 0, "pull back: %lld refreshes from now, part %lld", (long long)((int64_t)(w - now) / (int64_t)R), (long long)frac);
        last = now + 2 * R; frac = -3000000;   // the pull back finds the time already a refresh after the one before: kept with its part
        w = vkft_next(&last, &frac, now - 20 * R, 16666667, R, t0, 1, 1, 1, 1);
        CHECK(w == now + 3 * R && frac == 16666667 - 3000000 - (int64_t)R, "kept chain: %lld ns from now, part %lld", (long long)(w - now), (long long)frac);
    }
    printf("t_android_fgtime: %s (%d)\n", fails ? "FAIL" : "ok", fails);
    return fails != 0;
}
