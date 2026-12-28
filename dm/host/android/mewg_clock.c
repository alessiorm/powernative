// SPDX-License-Identifier: MIT
// Mewgenics (Switch 2), main of build 2b5b50dd34e74ff21c7488a7507523bd: game time at real speed at every frame limit, 60 included.
//
// The game's frame time comes from main+0xaf13e0, called once a frame from the main loop (0xa41508); its result (the timer's +0, read through 0xaf14d0) is added to the update
// accumulator (+0xc28), which runs the fixed 1/60 s updates, and with unlock_framerate (the default) is also the frame's own dt for what moves between updates. The function reads a
// vsync clock (main+0x140b510, GOT main+0x137fb18: +0 now, +8 rate (double), +0x10 snap flag) and keeps a timer 0x38 below it (main+0x140b4d8: +0 output, +8 frequency, +0x10 prev,
// +0x18 snap error, +0x20 average, +0x28 residual, +0x30 drift). With P = trunc(frequency / rate) and delta = P while prev is 0: with the flag set, n = round(err + delta) / P (at
// least 1), output = n * P, err = delta + err / 2 - output. Its init (0xaf14e0) writes flag 1 and rate 60.0, and nothing writes "now", so prev stays 0, delta = P, n = 1, err = 0:
// every frame is exactly 1/60 s of game time and the game runs at fps / 60 of real speed (2x at 120, 0.5x at 30).
//
// One observation gate (patches.py, OBS_MEWG_CLOCK) on the function's first read of the clock (0xaf13ec, ldrb w10,[x9,#0x10]; x9 the clock), before any of its fields is read.
// While on, now stays 0 and the flag 1, so the game runs today's path, and the host writes only the rate: 1 / the real time since the last gate (clamped to 1..100 ms; a longer
// gap, a pause or a load, counts as 1/60 s, so the game never fast-forwards after it). The output is then trunc(frequency / rate), the frame's real length; the host carries what
// trunc drops into the next frame, so the sum of outputs equals real time to the tick. Off (a failed check while on) writes back today's state, rate 60.0, and reads it back; a session where the gate never
// turns on writes nothing.
//
// On, at every frame limit, while the guest Vulkan layer's high_rate is on (vka_guest_high_rate: guest_vk high_rate or DM_VK_GUEST_HIGH_RATE, which paces the game above 60):
// at a limit above 60 the game gets more, shorter frames, and at the 60 cap (a limit of 60, or none: the game's own interval) a frame that comes late gets its real length, so
// a game that reaches only 54 fps runs at real speed, not 54 / 60 of it; at a full 60 fps the rate is 60.0 within the frames' jitter, and game time equals real time as before. A live limit change needs no edge: each frame takes
// its real length. Only this game's gate (patches.py, main 2b5b50dd) calls it, and the profile's high_rate keeps it to this profile. DM_MEWG_CLOCK=off keeps it off: the game
// clock as the game has it (one 1/60 s step a frame). The callback writes guest memory only; it checks the build, the clock's GOT
// slot and x9 at the gate, and at the on edge the timer's frequency and that the clock is in the game's own state (now 0, prev 0, err 0, flag 1, rate 60.0); a failed check
// before the gate is on turns it off for the session and writes nothing; one while it is on (x9, frequency) writes back rate 60.0 once, then nothing.
// Gate frame (entry.S dm_gate): x0..x30 at r[0..30].
#include "hle.h"
#include "dm.h"
#include <stdlib.h>
#include <string.h>

#define MEWG_CLOCK_BUILD "2b5b50dd34e74ff21c7488a7507523bd"
enum { M_CLOCK = 0x140b510, M_CLOCK_GOT = 0x137fb18, M_TIMER = 0x140b4d8, M_TIMER_GOT = 0x137fb20 };   // main offsets: the vsync clock, the timer, their GOT slots
enum { S_NOW = 0, S_RATE = 8, S_FLAG = 0x10, T_OUT = 0, T_FREQ = 8, T_PREV = 0x10, T_ERR = 0x18 };
#define RATE_60 0x404e000000000000ull   // 60.0, the init's rate
#define DT_MIN_NS 1000000ull            // a frame counts at least 1 ms
#define DT_MAX_NS 100000000ull          // a longer gap (pause, load) counts as one 1/60 s frame
#define DT_RESYNC_NS 16666667ull
#define LOG_FRAMES 300                  // the statistics line's window
#define LOG_LINES 2000                  // at most that many statistics lines a session (DM_MEWG_CLOCK_LOG=1)
#define HIST_MS 40                      // the gate-interval histogram's 1 ms buckets (the last: that many ms or more)

int nxhost_fps_limit_get(void) __attribute__((weak));
int vka_guest_high_rate(void) __attribute__((weak));

static uint64_t rd8(uintptr_t a) { uint64_t v; memcpy(&v, (const void *)a, 8); return v; }
static void wr8(uintptr_t a, uint64_t v) { dm_guest_write_prepare((void *)a, 8); __atomic_store_n((uint64_t *)a, v, __ATOMIC_RELAXED); }
static uint64_t dbits(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }

static int g_build_ok = -1;   // -1 not checked yet, 0 another build or layout (the gate does nothing), 1 main 2b5b50dd
static uintptr_t g_base, g_clock, g_timer;
static int build_ok(void) {
    if (g_build_ok >= 0) return g_build_ok;
    int v = 0;
    for (int i = 0; i < g_nmod; i++) if (!g_mod[i].nro && !strcmp(g_mod[i].name, "main") && !strcmp(g_mod[i].build_id, MEWG_CLOCK_BUILD)) g_base = (uintptr_t)g_mod[i].base;
    if (!g_base) LOG("[RED] mewg clock: the gate ran outside main %s; the game clock is left as it is", MEWG_CLOCK_BUILD);
    else if (rd8(g_base + M_CLOCK_GOT) != g_base + M_CLOCK || rd8(g_base + M_TIMER_GOT) != g_base + M_TIMER)
        LOG("[RED] mewg clock: main's GOT does not point at the clock and the timer (%#llx, %#llx); the game clock is left as it is",
            (unsigned long long)(rd8(g_base + M_CLOCK_GOT) - g_base), (unsigned long long)(rd8(g_base + M_TIMER_GOT) - g_base));
    else { v = 1; g_clock = g_base + M_CLOCK; g_timer = g_base + M_TIMER; }
    g_build_ok = v;
    return v;
}

// The switches, read at the first gate
static int g_cfg, g_off, g_high, g_log;
static void config(void) {
    const char *e = getenv("DM_MEWG_CLOCK");
    g_off = e && (!strcmp(e, "off") || !strcmp(e, "0"));
    if (e && *e && !g_off) LOG("[RED] mewg clock: DM_MEWG_CLOCK=%s is not off; on", e);
    g_high = vka_guest_high_rate ? vka_guest_high_rate() : 0;
    e = getenv("DM_MEWG_CLOCK_LOG"); g_log = e && *e && atoi(e) != 0;
    LOG("mewg clock: %s", g_off ? "off (DM_MEWG_CLOCK=off)" : g_high ? "on at every frame limit" : "off: no guest_vk high_rate");
    g_cfg = 1;
}
static int wanted(void) { return !g_off && g_high; }

static int g_on, g_dead;
static uint64_t g_last;   // the last active gate (ns), 0 = the next one starts again
static int64_t g_carry;   // ticks trunc dropped, given to the next frame
static struct {
    uint32_t frames, resync, lines, hist[HIST_MS];
    double real, game;          // ns: the real intervals and the outputs they gave (resync frames left out)
    int64_t out_max;
    uint64_t prev_dt; int prev_ok;   // the last frame's real interval and whether its output counts
} g_st;

static void stats_reset(void) { uint32_t l = g_st.lines; memset(&g_st, 0, sizeof g_st); g_st.lines = l; }

// Back to the game's own state (rate 60), read back
static void restore(int lim, const char *why) {
    wr8(g_clock + S_RATE, RATE_60);
    uint64_t rate = rd8(g_clock + S_RATE), now = rd8(g_clock + S_NOW), prev = rd8(g_timer + T_PREV), err = rd8(g_timer + T_ERR);
    uint8_t flag = *(volatile uint8_t *)(g_clock + S_FLAG);
    if (rate != RATE_60 || now || prev || err || flag != 1)
        LOG("[RED] mewg clock: off but the clock is not the game's own (rate %#llx now %llu prev %llu err %lld flag %u)", (unsigned long long)rate, (unsigned long long)now,
            (unsigned long long)prev, (long long)err, flag);
    else LOG("mewg clock: off (%s; frame limit %d fps): rate 60 restored", why, lim);
}

static void stats_line(void) {
    char h[HIST_MS * 12] = "", *p = h;
    for (int i = 0; i < HIST_MS; i++) if (g_st.hist[i]) p += snprintf(p, sizeof h - (size_t)(p - h), " %d%s:%u", i, i == HIST_MS - 1 ? "+" : "", g_st.hist[i]);
    LOG("mewg clock: %u frames: game %.4f s / real %.4f s = %.4f; output max %.2f ms; resync %u; gate interval ms%s", g_st.frames, g_st.game / 1e9,
        g_st.real / 1e9, g_st.real > 0 ? g_st.game / g_st.real : 0.0, g_st.out_max / 1e6, g_st.resync, h);
}

// One active frame at t: the last frame's output against its real interval, then this frame's write
static void clock_frame(uint64_t t, int64_t freq) {
    double fq = (double)freq;
    int64_t out = (int64_t)rd8(g_timer + T_OUT);   // the last frame's output (ticks)
    double out_ns = (double)out * 1e9 / fq;
    if (g_st.prev_ok) { g_st.real += (double)g_st.prev_dt; g_st.game += out_ns; }
    if (g_st.prev_ok || g_st.frames) { int64_t o = (int64_t)out_ns; if (o > g_st.out_max) g_st.out_max = o; }
    uint64_t raw = g_last ? t - g_last : 0, dt;
    int resync = 0;
    if (!g_last) { dt = DT_RESYNC_NS; resync = 1; }
    else if (raw > DT_MAX_NS) { dt = DT_RESYNC_NS; resync = 1; }
    else dt = raw < DT_MIN_NS ? DT_MIN_NS : raw;
    if (g_last) { uint64_t b = raw / 1000000ull; g_st.hist[b >= HIST_MS ? HIST_MS - 1 : b]++; }
    g_last = t;
    g_st.prev_dt = raw; g_st.prev_ok = !resync && raw >= DT_MIN_NS;
    g_st.resync += (uint32_t)resync;
    int64_t lo = (int64_t)(DT_MIN_NS * fq / 1e9), hi = (int64_t)(DT_MAX_NS * fq / 1e9);
    int64_t ticks = (int64_t)((double)dt * fq / 1e9), want = ticks + g_carry;
    if (want < lo) want = lo;
    if (want > hi) want = hi;
    double rate = fq / (double)want;
    int64_t got = (int64_t)(fq / rate);   // what the game computes from it (scvtf, fdiv, fcvtzs at 0xaf1410..0xaf1418)
    g_carry = ticks + g_carry - got;
    if (g_carry > lo || g_carry < -lo) g_carry = 0;
    wr8(g_clock + S_RATE, dbits(rate));
    if (++g_st.frames >= LOG_FRAMES) {
        if (g_log && g_st.lines < LOG_LINES) { g_st.lines++; stats_line(); }
        uint64_t pd = g_st.prev_dt; int pk = g_st.prev_ok;
        stats_reset(); g_st.prev_dt = pd; g_st.prev_ok = pk;
    }
}

static void mewg_clock_gate(uint64_t *r, int param) {
    (void)param;
    if (!build_ok()) return;
    if (!g_cfg) config();
    if (g_dead) return;
    if (r[9] != g_clock) {   // the gate's register is not the clock: another layout; leave the game's state as it was
        LOG("[RED] mewg clock: x9 at the gate is %#llx, not the clock main+%#x; the game clock is left as it is", (unsigned long long)(r[9] - g_base), M_CLOCK);
        if (g_on) restore(0, "x9 mismatch");
        g_on = 0; g_dead = 1;
        return;
    }
    int lim = nxhost_fps_limit_get ? nxhost_fps_limit_get() : 0;   // for the log lines only: the gate is on at every limit
    if (!g_on) {
        if (!wanted()) return;
        // every check before the first write: a failed one turns the gate off for the session and writes nothing
        int64_t freq = (int64_t)rd8(g_timer + T_FREQ);
        if (freq <= 0) { LOG("[RED] mewg clock: the timer's frequency is %lld; the game clock is left as it is", (long long)freq); g_dead = 1; return; }
        uint64_t now = rd8(g_clock + S_NOW), prev = rd8(g_timer + T_PREV), err = rd8(g_timer + T_ERR), rate = rd8(g_clock + S_RATE);
        uint8_t flag = *(volatile uint8_t *)(g_clock + S_FLAG);
        if (now || prev || err || flag != 1 || rate != RATE_60) {
            LOG("[RED] mewg clock: the clock is not in the game's own state at the on edge (now %llu prev %llu err %lld flag %u rate %#llx); off for this session, "
                "the game clock is left as it is", (unsigned long long)now, (unsigned long long)prev, (long long)err, flag, (unsigned long long)rate);
            g_dead = 1;
            return;
        }
        LOG("mewg clock: on (the vsync rate from real time; frame limit %d fps%s)", lim ? lim : 60, lim ? "" : ", none: the game's own 60");
        g_last = 0; g_carry = 0; stats_reset();
        g_on = 1;
    }
    int64_t freq = (int64_t)rd8(g_timer + T_FREQ);
    if (freq <= 0) {
        LOG("[RED] mewg clock: the timer's frequency is %lld; the game clock is put back", (long long)freq);
        restore(lim, "no frequency"); g_on = 0; g_dead = 1;
        return;
    }
    clock_frame(now_ns(), freq);
}

__attribute__((constructor)) static void mewg_clock_attach(void) { gate_obs_set(OBS_MEWG_CLOCK, mewg_clock_gate); }
