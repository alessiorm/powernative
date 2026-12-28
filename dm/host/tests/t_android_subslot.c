// The submission slots in use (dm/gfx/vk_android/vka_subslot.h; vka_exec.c mtl_sub_begin): DM_VK_SUB_SLOTS clamped to 8-64; one slot more at a frame's start
// only after the frame before waited 1 ms or more for slots of its own; the lowest free slot taken; the top slot given back after 10 s unused, never below 8.
// Simulated: a game with three submissions in flight stays on slots 0-2; 24 submissions a frame settle on a fixed count with no growth or retirement after;
// a burst followed by a menu goes back to 8
#include <stdio.h>
#include "../../gfx/vk_android/vka_subslot.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define MS 1000000ull
#define S 1000000000ull

// A game of `n` submissions a frame, each recorded in `rec` ns and run by the GPU in `gpu` ns, in order. A frame begins no earlier than its vsync (`period`) and
// once the GPU has finished the frame `lag` + 1 before it. The slots follow mtl_sub_begin. From `menu_at` the game submits `menu_n` a frame
typedef struct { unsigned cap_end, cap_max, top_used, grows, retires, changes_after; uint64_t last_change, retire_first, sf_wait_after; } sim_out;
static sim_out sim(int n, uint64_t rec, uint64_t gpu, int lag, uint64_t period, uint64_t secs, uint64_t menu_at, int menu_n, uint64_t settle) {
    vkss s; vkss_init(&s, VKSS_MAX);
    uint64_t done[VKSS_MAX] = {0}, seq[VKSS_MAX] = {0}, sfr[VKSS_MAX] = {0}, sub = 0, gfree = 0, t0 = 100 * S, now = t0;
    static uint64_t fdone[20000]; int used[VKSS_MAX] = {0};
    sim_out o = {0}; o.cap_max = s.cap; unsigned cap = s.cap;
    for (uint64_t f = 1; f < sizeof fdone / sizeof *fdone && now - t0 < secs; f++) {
        if (now < t0 + f * period) now = t0 + f * period;
        if (f > (uint64_t)lag + 1 && now < fdone[f - 1 - lag]) now = fdone[f - 1 - lag];
        int subs = menu_at && now - t0 >= menu_at ? menu_n : n;
        for (int i = 0; i < subs; i++) {
            vkss_frame(&s, f, now);
            uint64_t avail = 0;
            for (unsigned k = 0; k < s.cap; k++) if (!used[k] || done[k] <= now) avail |= 1ull << k;
            int r = vkss_retire(&s, now, avail);
            if (r >= 0) { used[r] = 0; avail &= ~(1ull << r); o.retires++; if (!o.retire_first) o.retire_first = now - t0; }
            int pk = vkss_pick(&s, avail); unsigned k = pk >= 0 ? (unsigned)pk : vkss_oldest(seq, s.cap);
            CHECK(pk >= 0 || (used[k] && done[k] > now), "a wait for a slot that is free");
            if (pk < 0) { uint64_t w = done[k] - now; now = done[k]; vkss_wait(&s, f, sfr[k], w); if (sfr[k] == f && now - t0 >= settle) o.sf_wait_after += w; }
            seq[k] = ++sub; sfr[k] = f; used[k] = 1; vkss_used(&s, k, now);
            if (k > o.top_used) o.top_used = k;
            now += rec; gfree = (gfree > now ? gfree : now) + gpu; done[k] = fdone[f] = gfree;
            if (s.cap != cap) { if (s.cap > cap) o.grows++; if (now - t0 >= settle) o.changes_after++; o.last_change = now - t0; cap = s.cap; }
            if (s.cap > o.cap_max) o.cap_max = s.cap;
        }
    }
    o.cap_end = s.cap; return o;
}

int main(void) {
    // DM_VK_SUB_SLOTS clamped to 8-64; 8 slots at the start
    const int env[] = {-1, 0, 5, 8, 24, 64, 100}; const unsigned want[] = {8, 8, 8, 8, 24, 64, 64};
    for (int i = 0; i < 7; i++) { vkss s; vkss_init(&s, env[i]); CHECK(s.max == want[i] && s.cap == VKSS_FLOOR && !s.frame && !s.stall_ns, "init %d: max %u cap %u", env[i], s.max, s.cap); }

    {   // growth: one slot at the next frame after 1 ms of waits for the same frame's slots; none for an earlier frame's; at most one a frame; up to max
        vkss s; vkss_init(&s, 64);
        vkss_frame(&s, 1, 1 * S); vkss_wait(&s, 1, 1, MS); vkss_frame(&s, 1, 1 * S); CHECK(s.cap == 8, "grew within the frame: %u", s.cap);
        vkss_frame(&s, 2, 2 * S); CHECK(s.cap == 9 && s.last[8] == 2 * S, "1 ms of own waits: cap %u", s.cap);
        vkss_wait(&s, 2, 1, 50 * MS); vkss_frame(&s, 3, 3 * S); CHECK(s.cap == 9, "grew for an earlier frame's slot: %u", s.cap);
        vkss_wait(&s, 3, 3, MS - 1); vkss_frame(&s, 4, 4 * S); CHECK(s.cap == 9, "grew under 1 ms: %u", s.cap);
        for (int i = 0; i < 20; i++) vkss_wait(&s, 4, 4, 5 * MS);
        vkss_frame(&s, 5, 5 * S); CHECK(s.cap == 10, "many waits in a frame: cap %u (one slot more at most)", s.cap);
        for (uint64_t f = 6; f < 200; f++) { vkss_wait(&s, f - 1, f - 1, 10 * MS); vkss_frame(&s, f, f * S); }
        CHECK(s.cap == 64, "growth past max: %u", s.cap);
        vkss_init(&s, 24); for (uint64_t f = 1; f < 100; f++) { vkss_wait(&s, f - 1, f - 1, 10 * MS); vkss_frame(&s, f, f * S); } CHECK(s.cap == 24, "max 24: cap %u", s.cap);
        vkss_init(&s, 8); for (uint64_t f = 1; f < 100; f++) { vkss_wait(&s, f - 1, f - 1, 10 * MS); vkss_frame(&s, f, f * S); } CHECK(s.cap == 8, "max 8 grew: %u", s.cap);
        vkss_init(&s, 64); vkss_frame(&s, 7, S);   // a load: one frame, many waits
        for (int i = 0; i < 1000; i++) { vkss_wait(&s, 7, 7, 10 * MS); vkss_frame(&s, 7, S + (uint64_t)i * MS); }
        CHECK(s.cap == 8, "grew without a new frame: %u", s.cap);
        vkss_frame(&s, 8, 3 * S); CHECK(s.cap == 9, "after the load frame: %u (one slot more)", s.cap);
        // out-of-order frame (a parked queue's earlier submission): must not rewind s.frame, clear stall_ns or double-grow
        vkss_wait(&s, 8, 8, 2 * MS);
        vkss_frame(&s, 7, 4 * S);
        CHECK(s.frame == 8 && s.cap == 9 && s.stall_ns == 2 * MS, "out-of-order frame rewound: frame %llu cap %u stall %llu", (unsigned long long)s.frame, s.cap, (unsigned long long)s.stall_ns);
        vkss_frame(&s, 8, 4 * S);
        CHECK(s.cap == 9 && s.stall_ns == 2 * MS, "same frame after parked grew: cap %u", s.cap);
        vkss_frame(&s, 9, 5 * S);
        CHECK(s.cap == 10, "next frame after parked did not grow: cap %u", s.cap);
    }
    {   // waits count only for the active frame's submission on a slot of that frame: frame 9 resumed after frame 10 began (a parked queue), waiting for a slot
        // of frame 9 or 10, and frame 10 waiting for a slot of frame 9 add none; frame 10 waiting for its own adds one at frame 11
        const uint64_t sf[] = {9, 9, 10, 10}, kf[] = {9, 10, 9, 10}; const unsigned cap[] = {8, 8, 8, 9};
        for (int i = 0; i < 4; i++) {
            vkss s; vkss_init(&s, 64);
            vkss_frame(&s, 10, 10 * S); vkss_frame(&s, 9, 10 * S);
            vkss_wait(&s, sf[i], kf[i], 5 * MS);
            uint64_t st = s.stall_ns; vkss_frame(&s, 11, 11 * S);
            CHECK(s.cap == cap[i] && st == (cap[i] > 8 ? 5 * MS : 0), "frame %llu waiting for a slot of frame %llu: cap %u, stall %llu",
                  (unsigned long long)sf[i], (unsigned long long)kf[i], s.cap, (unsigned long long)st);
        }
    }
    {   // the lowest free slot below cap; none; bit 63 at cap 64
        vkss s; vkss_init(&s, 64);
        CHECK(vkss_pick(&s, ~0ull) == 0, "all free");
        CHECK(vkss_pick(&s, 0xF0ull) == 4, "lowest of 4-7: %d", vkss_pick(&s, 0xF0ull));
        CHECK(vkss_pick(&s, 0x100ull) == -1, "a free slot above cap taken");
        CHECK(vkss_pick(&s, 0) == -1, "none free");
        s.cap = 64;
        CHECK(vkss_pick(&s, 1ull << 63) == 63, "slot 63 at cap 64: %d", vkss_pick(&s, 1ull << 63));
        CHECK(vkss_pick(&s, ~0ull) == 0, "all free at cap 64");
        s.cap = 63; CHECK(vkss_pick(&s, 1ull << 63) == -1, "slot 63 at cap 63");
        uint64_t seq[VKSS_MAX] = {0}; for (unsigned i = 0; i < VKSS_MAX; i++) seq[i] = 1000 - i;
        CHECK(vkss_oldest(seq, 8) == 7, "oldest of 8: %u", vkss_oldest(seq, 8));
        seq[3] = 5; CHECK(vkss_oldest(seq, 8) == 3, "oldest: %u", vkss_oldest(seq, 8));
        seq[60] = 1; CHECK(vkss_oldest(seq, 8) == 3 && vkss_oldest(seq, 64) == 60, "oldest above cap counted");
    }
    {   // retirement: the top slot only, free, unused 10 s or more; never below 8; a clock that went back; a slot just added is not idle
        vkss s; vkss_init(&s, 64);
        CHECK(vkss_retire(&s, 100 * S, ~0ull) == -1 && s.cap == 8, "retired below 8");
        s.cap = 12; for (unsigned i = 0; i < 12; i++) s.last[i] = 10 * S;
        CHECK(vkss_retire(&s, 10 * S + VKSS_IDLE_NS - 1, ~0ull) == -1, "retired before 10 s");
        CHECK(vkss_retire(&s, 30 * S, ~0ull & ~(1ull << 11)) == -1 && s.cap == 12, "a busy top slot retired");
        CHECK(vkss_retire(&s, 5 * S, ~0ull) == -1 && s.cap == 12, "retired with the clock behind");
        CHECK(vkss_retire(&s, 10 * S + VKSS_IDLE_NS, 1ull << 11) == 11 && s.cap == 11, "top slot not retired at 10 s");
        s.last[10] = 25 * S;
        CHECK(vkss_retire(&s, 30 * S, ~0ull) == -1 && s.cap == 11, "a slot used 5 s ago retired");
        CHECK(vkss_retire(&s, 40 * S, ~0ull) == 10 && s.cap == 10, "top slot after 15 s");
        s.cap = 8; s.stall_ns = MS; vkss_frame(&s, 99, 50 * S);
        CHECK(s.cap == 9 && vkss_retire(&s, 50 * S + VKSS_IDLE_NS - 1, ~0ull) == -1, "a slot just added retired");
        vkss_used(&s, 8, 70 * S); CHECK(s.last[8] == 70 * S && vkss_retire(&s, 75 * S, ~0ull) == -1, "used slot retired");
    }
    {   // Donkey Kong Bananza-like: 3 submissions a frame at 30 fps, at most three in flight: slots 0-2 only, 8 in use
        sim_out o = sim(3, 3 * MS, 6 * MS, 0, 33333333, 120 * S, 0, 0, 0);
        CHECK(o.top_used <= 2 && o.cap_max == 8 && !o.grows && !o.retires, "shallow: top slot %u, cap %u, %u grows, %u retires", o.top_used, o.cap_max, o.grows, o.retires);
    }
    {   // Elden Ring-like: 24 submissions a frame recorded faster than the GPU runs them, the GPU a frame behind. The slots grow within the first second while the
        // frame waits for its own, then stay: no growth and no retirement over the next 100 s, and the frame's own waits under 1 ms a frame (an earlier frame's are
        // the GPU being behind). Fewer slots than submissions a frame: the first ones are done before the last are recorded
        sim_out o = sim(24, 100000, 1300000, 1, 33333333, 110 * S, 0, 0, 10 * S);
        CHECK(o.cap_end >= 16 && o.cap_end <= 32 && o.cap_end == o.cap_max, "24 a frame: cap %u (most %u)", o.cap_end, o.cap_max);
        CHECK(o.last_change < 2 * S && !o.changes_after && !o.retires, "24 a frame: last change at %.1f s, %u after 10 s, %u retires", o.last_change / 1e9, o.changes_after, o.retires);
        CHECK(o.sf_wait_after < 100 * 30 * MS, "24 a frame: own-frame waits %.1f ms over 100 s", o.sf_wait_after / 1e6);
        CHECK(o.top_used + 1 == o.cap_end, "24 a frame: top slot %u of %u", o.top_used, o.cap_end);
        sim_out g = sim(24, 200000, 1000000, 1, 16666666, 110 * S, 0, 0, 10 * S);   // the GPU the bottleneck (24 ms of work at a 16.7 ms vsync)
        CHECK(g.cap_end >= 16 && g.cap_end <= 32 && !g.changes_after && !g.retires, "GPU-bound: cap %u, %u changes after 10 s, %u retires", g.cap_end, g.changes_after, g.retires);
    }
    {   // a burst (24 a frame for 20 s) then a menu (2 a frame): the slots go back to 8, the first only 10 s after the menu began
        sim_out o = sim(24, 100000, 1300000, 1, 33333333, 60 * S, 20 * S, 2, 0);
        CHECK(o.cap_max > 8 && o.cap_end == 8 && o.retires == o.cap_max - 8, "burst then menu: most %u, end %u, %u retires", o.cap_max, o.cap_end, o.retires);
        CHECK(o.retire_first >= 20 * S + VKSS_IDLE_NS && o.retire_first < 20 * S + VKSS_IDLE_NS + S, "first retire at %.2f s", o.retire_first / 1e9);
    }
    if (fails) { printf("t_android_subslot: %d failed\n", fails); return 1; }
    printf("t_android_subslot: ok\n");
    return 0;
}
