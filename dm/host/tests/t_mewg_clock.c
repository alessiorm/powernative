// Mewgenics game clock (android/mewg_clock.c) on a sparse copy of main's layout, with the frame-time function main+0xaf13e0 modelled here from its disassembly: the clock gives
// each frame its real length (game time = real time to the tick at 120, 109 steady, 90 in 1-1-2, 30 and uneven frames), at the 60 cap (a limit of 60, or none) too: 54 fps
// runs at real speed, a full 60 gives 1/60 s a frame and rate 60.0 (with +-0.3 ms of jitter the rate stays near 60.0 and game time = real time); a pause or load counts as one
// 1/60 s frame; a live 120 -> 60 -> 120 -> none -> 120 keeps real speed with no output at or below 0; DM_MEWG_CLOCK=off, no high_rate, another build, a GOT that does
// not match, x9 not the clock, a timer without frequency and a clock not in the game's own state at the on edge (now, prev, err, flag, rate) write nothing, at 120 and at the
// 60 cap; x9 not the clock while on writes rate 60.0 back once. Every case runs in its own process.
#include "../android/mewg_clock.c"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static module_t test_modules[2];
module_t *g_mod = test_modules;
int g_nmod;
static void (*callbacks[OBS_MAX])(uint64_t *, int);
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) { assert(id > 0 && id < OBS_MAX); callbacks[id] = fn; }
static uint64_t g_now;
uint64_t now_ns(void) { return g_now; }
static int g_lim = 120;
int nxhost_fps_limit_get(void) { return g_lim; }
int vka_guest_high_rate(void) { const char *e = getenv("DM_VK_GUEST_HIGH_RATE"); return !e || atoi(e) != 0; }   // the layer's answer: on unless a case sets 0
static int g_writes;
void dm_guest_write_prepare(void *p, size_t n) { (void)p; assert(n == 1 || n == 8); g_writes++; }

#define MS 1000000ull
static uint8_t *g_img;
static uint64_t get8(uint64_t off) { uint64_t v; memcpy(&v, g_img + off, 8); return v; }
static void put8(uint64_t off, uint64_t v) { memcpy(g_img + off, &v, 8); }
static double getd(uint64_t off) { double d; memcpy(&d, g_img + off, 8); return d; }

static void setup(const char *build, int got_ok, int64_t freq) {
    size_t len = M_CLOCK + 0x1000;
    g_img = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(g_img != MAP_FAILED);
    g_nmod = 2;
    strcpy(g_mod[0].name, "main"); strcpy(g_mod[0].build_id, build); g_mod[0].base = g_img; g_mod[0].size = len;
    strcpy(g_mod[1].name, "sdk"); strcpy(g_mod[1].build_id, "00000000000000000000000000000001");
    put8(M_CLOCK_GOT, (uint64_t)(uintptr_t)g_img + M_CLOCK + (got_ok ? 0 : 8)); put8(M_TIMER_GOT, (uint64_t)(uintptr_t)g_img + M_TIMER);
    // the init (0xaf14e0): memset, then flag 1 and rate 60.0, then the frequency
    g_img[M_CLOCK + S_FLAG] = 1; put8(M_CLOCK + S_RATE, RATE_60); put8(M_TIMER + T_FREQ, (uint64_t)freq);
    g_now = 1000 * MS;
}

// main+0xaf13e0 as disassembled (0xaf13ec..0xaf14c4)
static int64_t game_frame(void) {
    uint64_t c = M_CLOCK, t = M_TIMER;
    uint8_t flag = g_img[c + S_FLAG]; int64_t now = (int64_t)get8(c + S_NOW); double rate = getd(c + S_RATE);
    int64_t prev = (int64_t)get8(t + T_PREV); put8(t + T_PREV, (uint64_t)now);
    int64_t P = (int64_t)((double)(int64_t)get8(t + T_FREQ) / rate);
    int64_t d = prev == 0 ? P : now - prev, out, resid;
    if (flag & 1) {
        int64_t err = (int64_t)get8(t + T_ERR); resid = 0; put8(t + 0x28, 0);
        int32_t n = (int32_t)lround((double)(err + d) / (double)P);   // fcvtas: round half away
        if (!((uint32_t)n > 1)) n = 1;
        out = (int64_t)n * P;
        put8(t + T_ERR, (uint64_t)(d + ((err + (int64_t)((uint64_t)err >> 63)) >> 1) - out));
    } else { resid = (int64_t)get8(t + 0x28); out = d; }
    int64_t avg = (int64_t)((double)(out - resid) / 4.0 + (double)(int64_t)((double)(int64_t)get8(t + 0x20) * 0.75));
    put8(t + 0x20, (uint64_t)avg);
    if (!(flag & 1)) { out = avg < 0 ? 0 : avg; put8(t + 0x28, (uint64_t)(resid - d + out)); }
    put8(t + T_OUT, (uint64_t)out);
    return out;
}
// One frame: the gate (x9 the clock), the function; the frame then takes dt ns
static int64_t frame(uint64_t dt) {
    uint64_t r[32] = {0}; r[9] = (uint64_t)(uintptr_t)g_img + M_CLOCK;
    callbacks[OBS_MEWG_CLOCK](r, 0);
    int64_t out = game_frame();
    g_now += dt;
    return out;
}
// n frames from times(i); game time / real time from frame 2 on (the first counts 1/60 s: the on edge), the smallest output
static double run(int n, uint64_t (*times)(int), int64_t *omin) {
    double game = 0, real = 0; int64_t mn = INT64_MAX;
    for (int i = 0; i < n; i++) { uint64_t dt = times(i); int64_t o = frame(dt); if (i >= 2) { game += (double)o; real += (double)times(i - 1); } if (o < mn) mn = o; }
    if (omin) *omin = mn;
    return game / real;
}
static uint64_t t120(int i) { return 8333333 + (uint64_t)((i * 7919) % 300000) - 150000; }
static uint64_t t109(int i) { return (i % 10 == 3) ? 16666667 : 8333333; }
static uint64_t t92(int i) { (void)i; return 9200000; }
static uint64_t t90(int i) { return i % 3 == 2 ? 16666667 : 8333333; }
static uint64_t t30(int i) { (void)i; return 33333333; }
static uint64_t tuneven(int i) { return 4000000 + (uint64_t)((i * 104729) % 11000000); }
static uint64_t t60(int i) { (void)i; return 16666667; }

static void gate_rates(void) {
    setup(MEWG_CLOCK_BUILD, 1, 1000000000);
    int64_t mn; double r;
    r = run(3000, t120, &mn); assert(fabs(r - 1) < 1e-6 && mn > 0);
    r = run(3000, t109, &mn); assert(fabs(r - 1) < 1e-6);
    r = run(3000, t92, &mn); assert(fabs(r - 1) < 1e-6);
    r = run(3000, t90, &mn); assert(fabs(r - 1) < 1e-6);
    r = run(3000, tuneven, &mn); assert(fabs(r - 1) < 1e-6 && mn > 0);
    g_lim = 30; r = run(900, t30, &mn); assert(fabs(r - 1) < 1e-6);
}
static void gate_freq(void) {   // the output counts timer ticks: game time in ns = ticks * 1e9 / 19.2 MHz
    setup(MEWG_CLOCK_BUILD, 1, 19200000); double r = run(3000, t120, NULL) * (1e9 / 19200000.0); assert(fabs(r - 1) < 1e-5);
}
static void gate_gap(void) {   // a 5 s pause: one 1/60 s frame, no fast-forward after it
    setup(MEWG_CLOCK_BUILD, 1, 1000000000);
    run(600, t120, NULL);
    g_now += 5000 * MS;
    int64_t o = frame(8333333); assert(o >= 16666666 && o <= 16666667);   // 1/60 s, give or take the carry's 1 tick
    for (int i = 0; i < 60; i++) { o = frame(8333333); assert(o > 8000000 && o < 8700000); }
}
static uint64_t t54(int i) { (void)i; return 18518519; }
static uint64_t t60j(int i) { return 16666667 + (uint64_t)((i * 7919) % 600000) - 300000; }   // 60 fps with +-0.3 ms of jitter
// n frames of times(i) at the 60 cap: the largest distance of the written rate from 60.0 (from frame 2 on)
static double rate_dev(int n, uint64_t (*times)(int)) {
    double d = 0;
    for (int i = 0; i < n; i++) { frame(times(i)); if (i >= 2) d = fmax(d, fabs(getd(M_CLOCK + S_RATE) - 60.0)); }
    return d;
}
static void cap60(int lim) {   // the 60 cap (a limit of 60, or none: the game's own interval): real speed below 60 fps, rate 60.0 at a full 60
    setup(MEWG_CLOCK_BUILD, 1, 1000000000);
    g_lim = lim;
    int64_t mn; double r = run(3000, t54, &mn); assert(fabs(r - 1) < 1e-6 && mn > 0);   // 54 fps: real speed (it was 54 / 60 = 0.9)
    frame(16666667);   // its output is the last 54 fps frame's length
    for (int i = 0; i < 300; i++) { int64_t o = frame(16666667); assert(o >= 16666666 && o <= 16666667); }   // a full 60: 1/60 s a frame, as before, to the tick
    double d60 = rate_dev(600, t60); assert(d60 < 60e-6);   // the rate 60.0 within 1e-6 of it
    double dj = rate_dev(3000, t60j); r = run(3000, t60j, &mn); assert(fabs(r - 1) < 1e-6 && mn > 0 && dj < 1.2);   // +-0.3 ms: game time = real time, the rate 58.9-61.1
    printf("t_mewg_clock: cap %d: 54 fps ratio 1, full 60 rate 60.0 +-%.2g, jitter +-0.3 ms rate 60.0 +-%.3f\n", lim, d60, dj); fflush(stdout);
}
static void gate_60(void) { cap60(60); }
static void gate_none(void) { cap60(0); }
static void gate_switch(void) {   // live 120 -> 60 -> 120 -> none -> 120: each frame its real length all along, no output at or below 0
    setup(MEWG_CLOCK_BUILD, 1, 1000000000);
    int64_t mn; double r = run(1200, t120, &mn); assert(mn > 0 && fabs(r - 1) < 1e-6);
    g_lim = 60; r = run(1200, t54, &mn); assert(mn > 0 && fabs(r - 1) < 1e-6);
    for (int i = 0; i < 60; i++) frame(16666667);
    assert(fabs(getd(M_CLOCK + S_RATE) - 60.0) < 60e-6 && g_img[M_CLOCK + S_FLAG] == 1 && get8(M_CLOCK + S_NOW) == 0 && get8(M_TIMER + T_PREV) == 0);
    g_lim = 120; r = run(1200, t120, &mn); assert(mn > 0 && fabs(r - 1) < 1e-6);
    g_lim = 0; r = run(1200, t54, &mn); assert(mn > 0 && fabs(r - 1) < 1e-6);
    g_lim = 120; r = run(1200, t120, &mn); assert(mn > 0 && fabs(r - 1) < 1e-6);
}
static void nothing(const char *env, const char *val, const char *build, int got, int64_t freq, int high) {
    if (env) setenv(env, val, 1);
    if (!high) setenv("DM_VK_GUEST_HIGH_RATE", "0", 1);
    setup(build, got, freq);
    for (int i = 0; i < 300; i++) assert(frame(8333333) == 16666666);
    g_lim = 60; for (int i = 0; i < 300; i++) assert(frame(18518519) == 16666666);   // the 60 cap at 54 fps: 1/60 s a frame, the game's own
    g_lim = 0; for (int i = 0; i < 300; i++) assert(frame(18518519) == 16666666);
    assert(g_writes == 0);
}
static void gate_mode_off(void) { nothing("DM_MEWG_CLOCK", "off", MEWG_CLOCK_BUILD, 1, 1000000000, 1); }
static void gate_no_high(void) { nothing(NULL, NULL, MEWG_CLOCK_BUILD, 1, 1000000000, 0); }
static void gate_other_build(void) { nothing(NULL, NULL, "00000000000000000000000000000000", 1, 1000000000, 1); }
static void gate_bad_got(void) { nothing(NULL, NULL, MEWG_CLOCK_BUILD, 0, 1000000000, 1); }
static void gate_no_freq(void) {   // the game's own frame divides by the frequency: only the gate runs here, and it must write nothing
    setup(MEWG_CLOCK_BUILD, 1, 0);
    uint64_t r[32] = {0}; r[9] = (uint64_t)(uintptr_t)g_img + M_CLOCK;
    for (int i = 0; i < 300; i++) { callbacks[OBS_MEWG_CLOCK](r, 0); g_now += 8333333; }
    assert(g_writes == 0 && getd(M_CLOCK + S_RATE) == 60.0 && g_img[M_CLOCK + S_FLAG] == 1);
}
// The on edge with the clock not in the game's own state: the gate turns off for the session and writes nothing (one case for each field it checks)
static void off_state(uint64_t off, int byte, uint64_t v) {
    setup(MEWG_CLOCK_BUILD, 1, 1000000000);
    if (byte) g_img[off] = (uint8_t)v; else put8(off, v);
    uint64_t r[32] = {0}; r[9] = (uint64_t)(uintptr_t)g_img + M_CLOCK;
    uint64_t rate = get8(M_CLOCK + S_RATE);
    for (int i = 0; i < 300; i++) { callbacks[OBS_MEWG_CLOCK](r, 0); g_now += 8333333; }
    assert(g_writes == 0 && g_dead && !g_on && get8(M_CLOCK + S_RATE) == rate);
    if (byte) assert(g_img[off] == (uint8_t)v); else assert(get8(off) == v);
}
static void gate_state_now(void) { off_state(M_CLOCK + S_NOW, 0, 123456789); }
static void gate_state_prev(void) { off_state(M_TIMER + T_PREV, 0, 987654321); }
static void gate_state_err(void) { off_state(M_TIMER + T_ERR, 0, (uint64_t)-5); }
static void gate_state_flag(void) { off_state(M_CLOCK + S_FLAG, 1, 0); }
static void gate_state_rate(void) { off_state(M_CLOCK + S_RATE, 0, 0x404d800000000000ull); }   // 59.0
// x9 not the clock while the gate is on: rate 60.0 written back once, then nothing
static void gate_x9_while_on(void) {
    setup(MEWG_CLOCK_BUILD, 1, 1000000000);
    run(300, t120, NULL);
    int w = g_writes;
    uint64_t r[32] = {0}; r[9] = (uint64_t)(uintptr_t)g_img + M_CLOCK + 0x40;
    for (int i = 0; i < 300; i++) { callbacks[OBS_MEWG_CLOCK](r, 0); game_frame(); g_now += 8333333; }
    assert(g_writes == w + 1 && get8(M_CLOCK + S_RATE) == RATE_60 && g_dead && !g_on);
    for (int i = 0; i < 300; i++) frame(8333333);
    assert(g_writes == w + 1);
}
static void gate_bad_x9(void) {
    setup(MEWG_CLOCK_BUILD, 1, 1000000000);
    uint64_t r[32] = {0}; r[9] = (uint64_t)(uintptr_t)g_img + M_CLOCK + 0x40;
    for (int i = 0; i < 10; i++) { callbacks[OBS_MEWG_CLOCK](r, 0); assert(game_frame() == 16666666); }
    assert(g_writes == 0);
}
static void in_child(void (*fn)(void), const char *what) {
    fflush(stdout);
    pid_t p = fork();
    if (!p) { fn(); _exit(0); }
    int st = 0; waitpid(p, &st, 0);
    if (!(p > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0)) { printf("FAIL t_mewg_clock: %s\n", what); exit(1); }
}

int main(void) {
    in_child(gate_rates, "120, 109, 9.2 ms, 90 in 1-1-2, uneven, 30");
    in_child(gate_freq, "a 19.2 MHz timer");
    in_child(gate_gap, "a 5 s pause");
    in_child(gate_60, "the 60 cap: real speed at 54 fps, rate 60.0 at 60");
    in_child(gate_none, "no limit (the game's own 60): as the 60 cap");
    in_child(gate_switch, "live 120 -> 60 -> 120 -> none -> 120");
    in_child(gate_mode_off, "DM_MEWG_CLOCK=off");
    in_child(gate_no_high, "no high_rate");
    in_child(gate_other_build, "another main build");
    in_child(gate_bad_got, "a GOT that does not match");
    in_child(gate_no_freq, "a timer without frequency");
    in_child(gate_bad_x9, "x9 not the clock");
    in_child(gate_state_now, "the clock's now not 0 at the on edge: nothing written");
    in_child(gate_state_prev, "the timer's prev not 0 at the on edge: nothing written");
    in_child(gate_state_err, "the timer's error not 0 at the on edge: nothing written");
    in_child(gate_state_flag, "the snap flag not 1 at the on edge: nothing written");
    in_child(gate_state_rate, "the rate not 60.0 at the on edge: nothing written");
    in_child(gate_x9_while_on, "x9 not the clock while on: rate 60.0 back once, then nothing");
    printf("t_mewg_clock: ok\n");
    return 0;
}
