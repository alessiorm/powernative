// The background pipeline compiles' gate (dm/gfx/vk_android/vka_psogate.h; vka_pso.c gate_enter / gate_leave): how many compiles memory and the memory maps allow at
// once, the frame's compiles before the speculative ones (prewarm, optimizer), a known long compile alone, and a simulated market backlog (Ocarina of Time,
// Castle Town, Turnip on the Adreno 840) under the gate against the one-at-a-time mutex it replaced
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
static int fail_sync, syncs;
static off_t size_at_sync;
static int test_sync(int fd) {
    syncs++;
    if (!fail_sync) return fsync(fd);
    struct stat st;
    size_at_sync = fstat(fd, &st) == 0 ? st.st_size : -1;
    return -1;
}
#define fsync test_sync
#ifdef __linux__
#include <errno.h>
#include <sys/syscall.h>
// The writer's only direct system call is sync_file_range: call number fail_range_at (0: none) answers with fail_range
static int fail_range, fail_range_at, ranges;
static long test_range(long nr, int fd, long long at, long long n, unsigned flags) {
    if (++ranges == fail_range_at) { errno = fail_range; return -1; }
    return syscall(nr, fd, at, n, flags);
}
#define syscall test_range
#endif
#include "../../gfx/vk_android/vka_psogate.h"
#undef fsync
#undef syscall

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// A toy scheduler over the gate: jobs arrive (frame or speculative, a cost in ticks), each tick admits waiters in order (frame ones first in the queue the threads
// would form; the gate decides), running jobs advance one tick. Returns the tick the last frame job finished
typedef struct { int frame, heavy, cost, left, state; } job;   // state 0 waiting, 1 running, 2 done
static int run(job *j, int n, int slots, int threads_frame, int threads_spec, int *max_busy, int *spec_before_frame) {
    vkpg_state s = {0}; int t = 0, last_frame = 0; *max_busy = 0; *spec_before_frame = 0;
    for (int i = 0; i < n; i++) { j[i].left = j[i].cost; j[i].state = 0; }
    for (t = 0; t < 100000; t++) {
        // waiting counts: the oldest threads_frame frame jobs and threads_spec speculative jobs are what the threads hold
        int fw = 0, fhw = 0, sw = 0, shw = 0, cf = 0, cs = 0;
        for (int i = 0; i < n; i++) if (!j[i].state) {
            if (j[i].frame && cf < threads_frame) { cf++; if (j[i].heavy) fhw++; else fw++; }
            if (!j[i].frame && cs < threads_spec) { cs++; if (j[i].heavy) shw++; else sw++; }
        }
        s.frame_wait = fw; s.frame_heavy_wait = fhw; s.spec_wait = sw; s.spec_heavy_wait = shw;
        cf = cs = 0;
        for (int i = 0; i < n; i++) {
            if (j[i].state) continue;
            int mine = j[i].frame ? cf++ < threads_frame : cs++ < threads_spec;
            if (!mine) continue;
            // the asking thread is not counted among the waiters
            vkpg_state o = s;
            if (j[i].frame) { if (j[i].heavy) o.frame_heavy_wait--; else o.frame_wait--; } else { if (j[i].heavy) o.spec_heavy_wait--; else o.spec_wait--; }
            if (vkpg_may_enter(&o, slots, j[i].frame, j[i].heavy)) {
                if (!j[i].frame && o.frame_wait + o.frame_heavy_wait > 0) (*spec_before_frame)++;   // (a speculative start while a frame compile waited)
                j[i].state = 1; s.busy++; s.heavy_busy += j[i].heavy;
                if (j[i].frame) { if (j[i].heavy) s.frame_heavy_wait--; else s.frame_wait--; } else { if (j[i].heavy) s.spec_heavy_wait--; else s.spec_wait--; }
            }
        }
        if (s.busy > *max_busy) *max_busy = s.busy;
        int done = 1;
        for (int i = 0; i < n; i++) {
            if (j[i].state == 1 && --j[i].left <= 0) { j[i].state = 2; s.busy--; s.heavy_busy -= j[i].heavy; if (j[i].frame) last_frame = t + 1; }
            if (j[i].state != 2) done = 0;
        }
        if (done) break;
    }
    return last_frame;
}

// The asynchronous queue on one compile at a time (Turnip's default): jobs of a cost in ticks arrive at their tick, one runs at a time; ordered = least cost first with the
// oldest in turn (vkpg_take_oldest; fair = ticks), else arrival order. Fills done[] with each job's finishing tick; returns the tick the last one finished
typedef struct { int arrive, cost, done; } qjob;
static int qrun(qjob *j, int n, int ordered, int fair, int *n_oldest) {
    int t = 0, left = n; long credit = 0; *n_oldest = 0;
    for (int i = 0; i < n; i++) j[i].done = -1;
    while (left) {
        int head = -1, best = -1;   // head: the oldest queued (arrival, then index); best: the least cost (first among equals)
        for (int i = 0; i < n; i++) if (j[i].done < 0 && j[i].arrive <= t) {
            if (head < 0 || j[i].arrive < j[head].arrive) head = i;
            if (best < 0 || j[i].cost < j[best].cost || (j[i].cost == j[best].cost && j[i].arrive < j[best].arrive)) best = i;
        }
        if (head < 0) { t++; continue; }
        int pick = head, old = 1;
        if (ordered && !vkpg_take_oldest((uint64_t)(t - j[head].arrive), (uint64_t)fair, credit)) { pick = best; old = pick == head; }
        t += j[pick].cost; j[pick].done = t; left--;
        if (old) { credit -= j[pick].cost; (*n_oldest)++; } else credit += j[pick].cost;
        if (credit > fair) credit = fair;
    }
    return t;
}
static int qnth(const qjob *j, int n, int pct) {   // the tick by which pct % of the jobs were done
    static int d[4096]; for (int i = 0; i < n; i++) d[i] = j[i].done;
    for (int i = 1; i < n; i++) for (int k = i; k > 0 && d[k - 1] > d[k]; k--) { int x = d[k]; d[k] = d[k - 1]; d[k - 1] = x; }
    return d[(n * pct + 99) / 100 - 1];
}

int main(void) {
    CHECK(vkpg_prewarm_slots(0, 2048, 4) == 4 && vkpg_prewarm_slots(1000, 0, 4) == 4, "unknown or disabled");
    CHECK(vkpg_prewarm_slots(1024, 2048, 4) == 1 && vkpg_prewarm_slots(2048, 2048, 4) == 1 && vkpg_prewarm_slots(2559, 2048, 4) == 1, "one compile goes on below the reserve");
    CHECK(!vkpg_prewarm_slots(1023, 2048, 4) && !vkpg_prewarm_slots(1023, 4096, 4), "none under the low mark");
    CHECK(vkpg_prewarm_slots(600, 512, 4) == 1 && !vkpg_prewarm_slots(511, 512, 4), "a smaller reserve is its own low mark");
    CHECK(vkpg_prewarm_slots(2560, 2048, 4) == 1 && vkpg_prewarm_slots(3584, 2048, 4) == 3, "one share per worker");
    CHECK(vkpg_prewarm_slots(8192, 2048, 1) == 1 && vkpg_prewarm_slots(5120, 4096, 4) == 2, "driver cap and custom reserve");
    CHECK(vkpg_low_step(0) == VKPG_LOW_WAIT && vkpg_low_step(1999999999ull) == VKPG_LOW_WAIT, "a dip only pauses the queue");
    CHECK(vkpg_low_step(2000000000ull) == VKPG_LOW_RELEASE && vkpg_low_step(29999999999ull) == VKPG_LOW_RELEASE, "a longer one lets the game go on from the boot hold");
    CHECK(vkpg_low_step(30000000000ull) == VKPG_LOW_END, "lasting pressure ends the queue");
    CHECK(vkpg_reuse_window(1536, 0, 1, 1, 1, 1) == 4, "recent repeat with measured small growth");
    CHECK(!vkpg_reuse_window(1535, 0, 1, 1, 1, 1), "emergency pressure drops every extension");
    CHECK(!vkpg_reuse_window(1800, 1, 1, 1, 1, 1), "previous large allocation overrides new sample");
    CHECK(!vkpg_reuse_window(2047, 0, 1, 1, 1, 0), "critical pressure overrides reuse");
    CHECK(!vkpg_reuse_window(4096, 1, 1, 1, 1, 0), "large growth uses normal retirement");
    CHECK(vkpg_reuse_window(2048, 0, 0, 1, 0, 0) == 4, "low headroom shortens reuse");
    CHECK(vkpg_reuse_window(2560, 0, 1, 1, 0, 0) == 16, "expensive active state");
    CHECK(vkpg_reuse_window(3072, 0, 1, 1, 1, 0) == 32, "bounded rebuild window");
    CHECK(vkpg_pending_use(1, 23, 22), "do not duplicate a live handle during a burst");
    CHECK(!vkpg_pending_use(1, 23, 23) && !vkpg_pending_use(2, 23, 22) &&
          !vkpg_pending_use(1, 0, 0), "completed, older and never-bound handles remain reclaimable");
    CHECK(vkpg_keep_rebuilt(7, 1, 2048) && !vkpg_keep_rebuilt(8, 1, 4096), "bounded retention after a rebuild");
    CHECK(!vkpg_keep_rebuilt(2, 0, 2048) && !vkpg_keep_rebuilt(2, 1, 2047), "only proven reuse above the reserve");
    CHECK(vkpg_fresh_quota(1535, 128) == 128 && vkpg_fresh_quota(1536, 128) == 32, "emergency and low headroom");
    CHECK(vkpg_fresh_quota(2047, 128) == 1 && !vkpg_fresh_quota(2048, 128), "round up the actual deficit");
    CHECK(vkpg_fresh_quota(1800, 7) == 7, "never exceed the trim batch");
    CHECK(vkpg_keep_fresh(1, 21, 21, 2048), "keep the newly compiled scene for the next submission");
    CHECK(!vkpg_keep_fresh(1, 21, 21, 2047) && !vkpg_keep_fresh(2, 21, 21, 4096) &&
          !vkpg_keep_fresh(1, 20, 21, 4096), "critical pressure or older handles remain eligible");
    CHECK(vkpg_pressure_slots(4, 0, 0, 9, 10) == 1, "speculation under pressure");
    CHECK(vkpg_pressure_slots(4, 1, 0, 9, 10) == 4, "frame compiles keep their slots");
    CHECK(vkpg_pressure_slots(4, 0, 1, 9, 10) == 4, "startup hold keeps its slots");
    CHECK(vkpg_pressure_slots(4, 0, 0, 10, 10) == 4, "restore after pressure");
    CHECK(vkpg_prepare_cap(1, 1, 0, VKPG_CAP) == 4, "Turnip can prepare in parallel before replay");
    CHECK(vkpg_prepare_cap(1, 0, 0, VKPG_CAP) == 1, "Skip restores the gameplay cap");
    CHECK(vkpg_prepare_cap(1, 1, 1, VKPG_CAP) == 1, "Strong keeps its memory budget");
    CHECK(vkpg_prepare_cap(1, 1, 0, 2) == 2 && vkpg_prepare_cap(4, 1, 0, 2) == 4, "explicit preparation slots can raise the cap");
    // Speculative compiles hold from half the memory maps' limit (the frame's never: the caller does not ask); unknown counts hold nothing
    CHECK(vkpg_spec_ok(11645, 65530, 50) && vkpg_spec_ok(32764, 65530, 50), "speculative compiles start under half of the limit (a compile adds up to 28,000 maps: 43 %%)");
    CHECK(!vkpg_spec_ok(32765, 65530, 50) && !vkpg_spec_ok(57807, 65530, 50) && !vkpg_spec_ok(66276, 65530, 50) && !vkpg_spec_ok(11645, 65530, 10), "and not from half of it on (#338 ran prewarm on at 57,807 and 64,529)");
    CHECK(vkpg_spec_ok(-1, 65530, 50) && vkpg_spec_ok(60000, 0, 50) && vkpg_spec_ok(60000, -1, 50) && vkpg_spec_ok(60000, 65530, 0), "an unknown count or limit holds nothing");
    // The default cap by driver
    CHECK(vkpg_cap_default(1) == 1 && vkpg_cap_default(0) == VKPG_CAP, "one compile at a time on Turnip, the cap elsewhere");
    CHECK(vkpg_slots(6430, 10616, 65530, vkpg_cap_default(1)) == 1, "Turnip with memory and maps to spare: still one");
    CHECK(!vkpg_take_oldest(1999, 2000, 0) && vkpg_take_oldest(2000, 2000, 0) && !vkpg_take_oldest(5000, 2000, -1), "the oldest's turn: waited long enough and the cheap ones had their time");

    // Ocarina of Time's Castle Town market on Turnip, cold (run2-tu, 2026-11-11), in ticks of 10 ms: 552 pipelines queued within a few seconds, 58 of their libraries slow
    // (pixel shaders of 99-130 KB, ~1.9 s each: 120 of the 125 s of library time), the ~210 others ~5 s in all; one compile at a time. In arrival order a slow one came
    // every ~10 jobs, so most of the cheap ones waited behind them
    {
        enum { NQ = 552 }; static qjob Q[NQ]; int no;
        for (int i = 0; i < NQ; i++) Q[i] = (qjob){i / 2, i % 10 == 4 ? 190 : 1, 0};   // (arriving over ~2.8 s, a slow one every 10th: 55)
        int fifo_end = qrun(Q, NQ, 0, 200, &no), fifo90 = qnth(Q, NQ, 90), fifo50 = qnth(Q, NQ, 50);
        int ord_end = qrun(Q, NQ, 1, 200, &no), ord90 = qnth(Q, NQ, 90), ord50 = qnth(Q, NQ, 50);
        int slow_max = 0; for (int i = 0; i < NQ; i++) if (Q[i].cost > 1 && Q[i].done > slow_max) slow_max = Q[i].done;
        CHECK(ord_end == fifo_end, "the same work either way: done at the same tick (%d against %d)", ord_end, fifo_end);
        CHECK(ord50 * 5 < fifo50, "half the pipelines made 5 times sooner (8.5 here) (tick %d against %d)", ord50, fifo50);
        CHECK(ord90 * 5 < fifo90, "90 %% of them 5 times sooner (9.3 here) (tick %d against %d)", ord90, fifo90);
        CHECK(no > 0 && slow_max <= fifo_end, "the slow ones took their turns and all were made (%d oldest picks, last at %d)", no, slow_max);
    }
    // Cheap pipelines that never stop coming (one a tick, each one tick) do not starve a slow one: it waits about the fair time, not for ever
    {
        enum { NQ = 2001 }; static qjob Q[NQ]; int no;
        Q[0] = (qjob){0, 190, 0}; for (int i = 1; i < NQ; i++) Q[i] = (qjob){i - 1, 1, 0};
        qrun(Q, NQ, 1, 200, &no);
        CHECK(Q[0].done > 0 && Q[0].done <= 200 + 190 + 1, "the slow one made after its fair wait (tick %d)", Q[0].done);
        int late = 0; for (int i = 1; i < NQ; i++) if (Q[i].done - Q[i].arrive > 190 + 200 + 2) late++;
        CHECK(!late, "no cheap one waited more than one slow compile and the fair time (%d did)", late);
    }

    // Slots by memory and maps
    CHECK(vkpg_slots(0, -1, 0, 4) == 4, "nothing known: the cap");
    CHECK(vkpg_slots(1700, -1, 0, 4) == 1, "the market's 1.7 GB available: one at a time");
    CHECK(vkpg_slots(2048, -1, 0, 4) == 1, "at the free share: one");
    CHECK(vkpg_slots(2048 + 512, -1, 0, 4) == 2, "512 MiB more: two");
    CHECK(vkpg_slots(6430, -1, 0, 4) == 4, "a fresh start (6.4 GB): the cap");
    CHECK(vkpg_slots(6430, -1, 0, 2) == 2, "DM_VK_PSO_SLOTS=2");
    CHECK(vkpg_slots(6430, -1, 0, 0) == 1 && vkpg_slots(6430, -1, 0, -3) == 1, "a cap under 1: one");
    CHECK(vkpg_slots(64000, -1, 0, 99) == VKPG_CAP_MAX, "the cap's own limit");
    CHECK(vkpg_slots(6430, 10616, 65530, 4) == 4, "16 %% of the maps: room for the cap (got %d)", vkpg_slots(6430, 10616, 65530, 4));
    CHECK(vkpg_slots(6430, 33600, 65530, 4) == 2, "the market's 33,600 of 65,530 maps: 15,500 to the budget, two (got %d)", vkpg_slots(6430, 33600, 65530, 4));
    CHECK(vkpg_slots(6430, 49200, 65530, 4) == 1, "past the budget (75 %%): one");
    CHECK(vkpg_slots(6430, 65530, 65530, 4) == 1, "at the limit: still one (the frame's pipelines must be made)");
    for (long m = 0; m < 65530; m += 101) CHECK(vkpg_slots(6430, m + 101, 65530, 4) <= vkpg_slots(6430, m, 65530, 4), "never more as the maps climb (%ld)", m);
    for (uint64_t a = 1; a < 8000; a += 37) CHECK(vkpg_slots(a + 37, -1, 0, 4) >= vkpg_slots(a, -1, 0, 4), "never fewer as memory frees (%llu)", (unsigned long long)a);

    // Admission
    vkpg_state s = {0};
    CHECK(vkpg_may_enter(&s, 1, 1, 0) && vkpg_may_enter(&s, 1, 0, 0), "an idle gate admits either kind");
    s.busy = 1;
    CHECK(!vkpg_may_enter(&s, 1, 1, 0), "one slot taken: the frame's waits");
    CHECK(vkpg_may_enter(&s, 2, 1, 0) && vkpg_may_enter(&s, 2, 0, 0), "a second slot: either");
    s.frame_wait = 1;
    CHECK(vkpg_may_enter(&s, 2, 1, 0) && !vkpg_may_enter(&s, 2, 0, 0), "a frame compile waiting: no speculative one starts, another frame one does");
    s = (vkpg_state){.busy = 1, .heavy_busy = 1};
    CHECK(!vkpg_may_enter(&s, 4, 1, 0) && !vkpg_may_enter(&s, 4, 1, 1), "a long one runs alone");
    s = (vkpg_state){.busy = 1};
    CHECK(!vkpg_may_enter(&s, 4, 1, 1), "a long one waits for the others to finish");
    s = (vkpg_state){.busy = 0};
    CHECK(vkpg_may_enter(&s, 4, 1, 1) && vkpg_may_enter(&s, 4, 0, 1), "and starts on an idle gate");
    s = (vkpg_state){.busy = 1, .frame_heavy_wait = 1};
    CHECK(!vkpg_may_enter(&s, 4, 1, 0) && !vkpg_may_enter(&s, 4, 0, 0), "the frame's long one waiting: the gate drains for it");
    s = (vkpg_state){.busy = 1, .spec_heavy_wait = 1};
    CHECK(vkpg_may_enter(&s, 4, 1, 0) && !vkpg_may_enter(&s, 4, 0, 0), "a speculative long one waiting: frame compiles go on, speculative ones drain");
    s = (vkpg_state){.busy = 0, .frame_wait = 1};
    CHECK(!vkpg_may_enter(&s, 4, 0, 1), "a speculative long one does not start while the frame's wait");

    // The market: 2 asynchronous threads with 300 frame jobs (5 ticks each, some long), 4 prewarm threads with 700 speculative jobs, arriving at once.
    enum { NF = 300, NS = 700 };
    static job J[NF + NS]; int mb, sbf;
    for (int i = 0; i < NS; i++) J[i] = (job){0, i % 50 == 7, 5, 0, 0};          // the prewarm list, queued first (it starts at the title screen)
    for (int i = 0; i < NF; i++) J[NS + i] = (job){1, i % 60 == 3, 5, 0, 0};     // the market's misses
    int one = run(J, NF + NS, 1, 2, 4, &mb, &sbf);
    CHECK(mb == 1, "one slot: never two at once (%d)", mb);
    CHECK(sbf == 0, "one slot: no speculative compile starts while frame ones wait (%d did)", sbf);
    CHECK(one <= NF * 5 + 5, "one slot: the frame's backlog drains in its own compile time, not behind the prewarm list (tick %d)", one);
    int two = run(J, NF + NS, 2, 2, 4, &mb, &sbf);
    CHECK(mb <= 2 && sbf == 0, "two slots: at most two, frame first (max %d, speculative early %d)", mb, sbf);
    CHECK(two < one * 3 / 4, "two slots drain the frame's backlog faster (%d against %d)", two, one);
    // The mutex it replaced, modelled as one slot taken in arrival order whatever the kind: the frame's backlog waited for the prewarm list
    int fifo_last = (NS + NF) * 5;   // every job before the last frame one ran first, one at a time
    CHECK(one < fifo_last / 2, "frame first beats arrival order by more than half (%d against %d)", one, fifo_last);

    // Which draws wait (bounded, DM_VK_PSO_WAIT_MS) and which are skipped under DM_VK_PSO_ASYNC (vkpg_draw_waits)
    CHECK(vkpg_draw_waits(1, 0, 0, 0, 1, 0, 1, 1920, 1080) == VKPG_WAIT_MEM, "a draw that writes shader memory waits (%s)", vkpg_wait_why(VKPG_WAIT_MEM));
    CHECK(vkpg_draw_waits(0, 1, 0, 0, 1, 0, 0, 1920, 1080) == VKPG_WAIT_DISCARD, "a rasterizer-discard or transform-feedback draw waits (%s)", vkpg_wait_why(VKPG_WAIT_DISCARD));
    CHECK(vkpg_draw_waits(0, 0, 1, 0, 1, 0, 0, 1920, 1080) == VKPG_WAIT_DS, "a depth-only prepass draw (c0 mask 0, depth write 1) waits (%s)", vkpg_wait_why(VKPG_WAIT_DS));
    CHECK(vkpg_draw_waits(0, 0, 1, 0, 1, 0, 1, 1920, 1080) == VKPG_WAIT_DS, "a depth-writing blended draw (b41a4c84b127d96f) waits (%s)", vkpg_wait_why(VKPG_WAIT_DS));
    CHECK(vkpg_draw_waits(0, 0, 0, 0, 1, 0, 2, 1920, 1080) == VKPG_WAIT_MRT, "a multi-target G-buffer or dual-output draw waits (%s)", vkpg_wait_why(VKPG_WAIT_MRT));
    CHECK(vkpg_draw_waits(0, 0, 0, 0, 1, 0, 1, 960, 540) == VKPG_WAIT_OFFSCREEN && vkpg_draw_waits(0, 0, 0, 0, 1, 0, 1, 480, 270) == VKPG_WAIT_OFFSCREEN,
          "a small offscreen pass (960x540 analysis, 480x270 light/bloom) waits even when blended (%s)", vkpg_wait_why(VKPG_WAIT_OFFSCREEN));
    CHECK(vkpg_draw_waits(0, 0, 0, 1, 1, 0, 1, 1920, 1080) == VKPG_WAIT_OPAQUE,
          "an EQUAL-depth opaque colour draw (Ocarina of Time's main lit geometry: 3c571def, 35a02875, edce918b) waits (%s)", vkpg_wait_why(VKPG_WAIT_OPAQUE));
    CHECK(vkpg_draw_waits(0, 0, 0, 0, 1, 0, 1, 1920, 1080) == VKPG_WAIT_NONE && vkpg_draw_waits(0, 0, 0, 0, 1, 0, 1, 1280, 720) == VKPG_WAIT_NONE,
          "a blended depth-tested draw on one full-size target with no depth or memory write (a particle, a decal) is skipped while compiling");
    CHECK(vkpg_draw_waits(0, 0, 0, 0, 0, 0, 1, 1280, 720) == VKPG_WAIT_LAYER,
          "a blended full-size layer without a depth test (Mario Kart World's route map background, 44a158136cfe4b81: drawn once, then copied) waits (%s)", vkpg_wait_why(VKPG_WAIT_LAYER));
    CHECK(vkpg_draw_waits(0, 0, 0, 0, 0, 0, 0, 1280, 720) == VKPG_WAIT_NONE, "a draw that writes no colour is no layer");
    CHECK(vkpg_draw_waits(0, 0, 0, 0, 1, 1, 1, 1152, 648) == VKPG_WAIT_EQUAL,
          "a blended draw with an EQUAL depth test (Tears of the Kingdom's deferred light, 26305dd668a7040f: a frame without it is black) waits (%s)", vkpg_wait_why(VKPG_WAIT_EQUAL));
    CHECK(vkpg_draw_waits(0, 0, 0, 0, 1, 1, 0, 1152, 648) == VKPG_WAIT_NONE, "one that writes no colour has nothing to add");

    // The frame's wait budget (vkpg_wait_budget, DM_VK_PSO_WAIT_FRAME_MS)
    CHECK(vkpg_wait_budget(5000000000ull, 0, 200) == 200, "no frame budget: every wait keeps its 200 ms bound");
    CHECK(vkpg_wait_budget(0, 250, 200) == 200 && vkpg_wait_budget(100000000ull, 250, 200) == 150, "a frame that waited 100 ms of 250 may wait 150 ms more");
    CHECK(vkpg_wait_budget(250000000ull, 250, 200) == 0 && vkpg_wait_budget(400000000ull, 250, 200) == 0, "a spent budget skips the draw");
    CHECK(vkpg_wait_budget(249500000ull, 250, 200) == 1, "a part of a ms left rounds up to 1 ms");
    CHECK(vkpg_wait_budget(0, 250, 0) == 0, "no wait when DM_VK_PSO_WAIT_MS is 0");

    // The pipeline cache saver's debounce (vkpg_save_wait_ns)
    CHECK(vkpg_save_wait_ns(10000000000ull, 0, 0, 3, 20) == 0 && vkpg_save_wait_ns(10000000000ull, 0, 1, 3, 20) == 0, "first save is due at once");
    CHECK(vkpg_save_wait_ns(11200000000ull, 10000000000ull, 1, 3, 20) == 1800000000ull, "slow compile 1.2 s after a save waits the remaining 1.8 s instead of being dropped");
    CHECK(vkpg_save_wait_ns(13000000000ull, 10000000000ull, 1, 3, 20) == 0 && vkpg_save_wait_ns(15000000000ull, 10000000000ull, 1, 3, 20) == 0, "due once the 3 s slow-save debounce ends");
    CHECK(vkpg_save_wait_ns(15000000000ull, 10000000000ull, 0, 3, 20) == 15000000000ull && vkpg_save_wait_ns(30000000000ull, 10000000000ull, 0, 3, 20) == 0, "periodic save still waits the full 20 s");

    // Pipeline cache save skip (size + vendor/device/UUID + whole-blob hash) and atomic write (vkpg_pcache_unchanged, vkpg_write_atomic)
    vkpg_pcache_stamp st = {0};
    const uint8_t uuid_a[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    const uint8_t uuid_b[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,99};
    const uint32_t VEN = 0x5143, DEV = 0x44050001;
    uint8_t blob[1024]; for (int i = 0; i < 1024; i++) blob[i] = (uint8_t)(i * 7);
    uint64_t h1 = vkpg_hash64(blob, sizeof blob);
    CHECK(!vkpg_pcache_unchanged(&st, 1024, VEN, DEV, uuid_a, h1), "invalid stamp never skips");
    vkpg_pcache_mark(&st, 1024, VEN, DEV, uuid_a, h1);
    CHECK(vkpg_pcache_unchanged(&st, 1024, VEN, DEV, uuid_a, h1), "same blob, size and device skips save");
    blob[517] ^= 1; uint64_t h2 = vkpg_hash64(blob, sizeof blob);
    CHECK(h2 != h1, "one changed byte changes the hash");
    CHECK(!vkpg_pcache_unchanged(&st, 1024, VEN, DEV, uuid_a, h2), "equal size, changed content triggers save");
    CHECK(!vkpg_pcache_unchanged(&st, 2048, VEN, DEV, uuid_a, h1), "changed size triggers save");
    CHECK(!vkpg_pcache_unchanged(&st, 1024, VEN, DEV, uuid_b, h1), "changed UUID triggers save");
    CHECK(!vkpg_pcache_unchanged(&st, 1024, VEN + 1, DEV, uuid_a, h1), "changed vendorID triggers save");
    CHECK(!vkpg_pcache_unchanged(&st, 1024, VEN, DEV + 1, uuid_a, h1), "changed deviceID triggers save");
    CHECK(!vkpg_pcache_unchanged(&st, 0, VEN, DEV, uuid_a, h1), "zero size never skips");
    blob[517] ^= 1;

    // The hash (XXH64): every byte and its position count, little-endian word reads, and the two-word reconvergence of the word-wise FNV used before now differs
    {
        uint64_t w[2] = {0x0123456789abcdefull, 0xfedcba9876543210ull}, x = 0x40ull;
        uint64_t P = 1099511628211ull, B = 1469598103934665603ull;
        uint64_t s0 = (B ^ w[0]) * P, s0x = (B ^ w[0] ^ x) * P;   // the old hash's state after the first word, and after it changed
        uint64_t w2[2] = {w[0] ^ x, w[1] ^ s0 ^ s0x};                  // the second word XORed with the difference: the old states met again
        CHECK(((s0 ^ w[1]) * P) == ((s0x ^ w2[1]) * P), "the old FNV-over-words reconverged on two words");
        uint8_t b1[16], b2[16]; memcpy(b1, w, 16); memcpy(b2, w2, 16);
        CHECK(vkpg_hash64(b1, 16) != vkpg_hash64(b2, 16), "two-word reconvergence: the new hash differs");
        uint8_t big1[4096], big2[4096]; for (int i = 0; i < 4096; i++) big1[i] = (uint8_t)(i * 13 + (i >> 7));
        for (int off = 640; off <= 648; off += 8) {   // the two words in one 16-byte block, then across two
            memcpy(big1 + off, b1, 16); memcpy(big2, big1, sizeof big2); memcpy(big2 + off, b2, 16);
            CHECK(vkpg_hash64(big1, sizeof big1) != vkpg_hash64(big2, sizeof big2), "two-word reconvergence inside a long blob differs (offset %d)", off);
        }
        uint8_t le[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        CHECK(vkpg_rd64_(le) == 0x0807060504030201ull, "words are read little-endian");
        uint8_t sw[32]; for (int i = 0; i < 32; i++) sw[i] = (uint8_t)i;
        uint64_t hs = vkpg_hash64(sw, 32);
        uint8_t tb[16]; memcpy(tb, sw, 16); memcpy(sw, sw + 16, 16); memcpy(sw + 16, tb, 16);
        CHECK(vkpg_hash64(sw, 32) != hs, "two swapped blocks differ");
        uint8_t z[64] = {0};
        CHECK(vkpg_hash64(z, 63) != vkpg_hash64(z, 64) && vkpg_hash64(z, 0) != vkpg_hash64(z, 1), "zero bytes count by the length");
        int seen_bad = 0;   // every single-bit flip over lengths around the stripe and block sizes changes the hash
        for (size_t len = 1; len <= 200 && !seen_bad; len += 7) {
            uint8_t m[200]; for (size_t i = 0; i < len; i++) m[i] = (uint8_t)(i * 31 + len);
            uint64_t h0 = vkpg_hash64(m, len);
            for (size_t i = 0; i < len * 8; i++) { m[i / 8] ^= (uint8_t)(1u << (i % 8)); if (vkpg_hash64(m, len) == h0) seen_bad = 1; m[i / 8] ^= (uint8_t)(1u << (i % 8)); }
        }
        CHECK(!seen_bad, "every single-bit flip changes the hash (lengths 1, 8, 15, ... 197)");
        // XXH64 (seed 0): the reference implementation's values (the specification's empty and "abc" vectors, and bytes 0, 1, 2, ... at three lengths that take the
        // 32-byte stripes, the 8- and 4-byte tails and the single bytes)
        uint8_t seq[100]; for (int i = 0; i < 100; i++) seq[i] = (uint8_t)i;
        CHECK(vkpg_hash64("", 0) == 0xef46db3751d8e999ull && vkpg_hash64("abc", 3) == 0x44bc2cf5ad770999ull, "XXH64 reference vectors (empty, abc)");
        {   // exact-sized buffers (the end of each is the end of an allocation, so ASan sees any read past it) around the 4-, 8- and 32-byte steps
            static const size_t lens[] = {0, 1, 3, 4, 5, 7, 8, 9, 31, 32, 33, 36, 40, 63, 64};
            for (unsigned li = 0; li < sizeof lens / sizeof lens[0]; li++) {
                uint8_t *x = malloc(lens[li] ? lens[li] : 1); memcpy(x, seq, lens[li]);
                uint64_t hx = vkpg_hash64(x, lens[li]); free(x);
                CHECK(hx == vkpg_hash64(seq, lens[li]), "exact-sized buffer of %zu bytes hashes as the same bytes inside a larger one", lens[li]);
            }
        }
        CHECK(vkpg_hash64(seq, 100) == 0x6ac1e58032166597ull && vkpg_hash64(seq, 7) == 0x14cc643f630c72d2ull && vkpg_hash64(seq, 36) == 0xdde0ef85e3aef05cull,
              "XXH64 reference vectors (0..99 at lengths 100, 7, 36)");
        // The cases that defeated the multiply-fold hash used before: a word next to the changed one equal to a key (a multiply factor of 0), or to its complement (all
        // ones, which folds every product to the same value). Here a one-bit change of any word changes the hash whatever its neighbours hold
        {
            static const uint64_t special[] = {0, ~0ull, 0xa0761d6478bd642full ^ 0xe7037ed1a0b428dbull, 0x8ebc6af09c88c6e3ull + 0xe7037ed1a0b428dbull,
                                               ~(0x8ebc6af09c88c6e3ull + 0xe7037ed1a0b428dbull), 1, 0x8000000000000000ull};
            uint8_t m[256]; for (int i = 0; i < 256; i++) m[i] = (uint8_t)(i * 29 + 7);
            int hidden = 0;
            for (unsigned sv = 0; sv < sizeof special / sizeof special[0] && !hidden; sv++)
                for (int j = 0; j < 32 && !hidden; j++) {
                    uint8_t t[256]; memcpy(t, m, sizeof t);
                    for (int q = 0; q < 32; q++) if (q != j) for (int i = 0; i < 8; i++) t[q * 8 + i] = (uint8_t)(special[sv] >> (8 * i));
                    uint64_t h0 = vkpg_hash64(t, sizeof t);
                    t[j * 8] ^= 1; if (vkpg_hash64(t, sizeof t) == h0) hidden = 1;
                    t[j * 8] ^= 1; t[j * 8 + 7] ^= 0x80; if (vkpg_hash64(t, sizeof t) == h0) hidden = 1;
                }
            CHECK(!hidden, "no neighbouring value hides a one-bit change of a word (0, all ones, the old keys and their complements)");
        }
    }

    // The header check at load: vendorID, deviceID and pipelineCacheUUID all name this device
    {
        uint8_t hdr[48] = {0}; uint32_t hl = 32, ver = 1;
        memcpy(hdr, &hl, 4); memcpy(hdr + 4, &ver, 4); memcpy(hdr + 8, &VEN, 4); memcpy(hdr + 12, &DEV, 4); memcpy(hdr + 16, uuid_a, 16);
        CHECK(vkpg_pcache_header_ok(hdr, sizeof hdr, VEN, DEV, uuid_a), "header of this device");
        CHECK(!vkpg_pcache_header_ok(hdr, sizeof hdr, VEN + 1, DEV, uuid_a), "header of another vendor");
        CHECK(!vkpg_pcache_header_ok(hdr, sizeof hdr, VEN, DEV + 1, uuid_a), "header of another device");
        CHECK(!vkpg_pcache_header_ok(hdr, sizeof hdr, VEN, DEV, uuid_b), "header of another UUID");
        CHECK(!vkpg_pcache_header_ok(hdr, 31, VEN, DEV, uuid_a), "short header");
        uint32_t bad = 33; memcpy(hdr, &bad, 4);
        CHECK(!vkpg_pcache_header_ok(hdr, sizeof hdr, VEN, DEV, uuid_a), "headerSize other than 32");
        memcpy(hdr, &hl, 4); bad = 2; memcpy(hdr + 4, &bad, 4);
        CHECK(!vkpg_pcache_header_ok(hdr, sizeof hdr, VEN, DEV, uuid_a), "header version other than 1");
        memcpy(hdr + 4, &ver, 4);
        CHECK(vkpg_pcache_header_ok(hdr, sizeof hdr, VEN, DEV, uuid_a), "restored header passes again");
    }

    char dir[] = "/tmp/t_pcache_XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    char path[256], tmp[256];
    snprintf(path, sizeof path, "%s/cache.bin", dir);
    snprintf(tmp, sizeof tmp, "%s/cache.bin.tmp", dir);
    const char *v1 = "hello-v1";
    vkpg_write_ns wt = {0};
    CHECK(vkpg_write_atomic(path, tmp, v1, strlen(v1), 0, &wt) && !syncs, "atomic write v1 succeeds, without a sync");
    CHECK(wt.write && !wt.sync, "its time is counted as writing");
    CHECK(access(tmp, F_OK) != 0, "tmp removed after rename");
    FILE *rf = fopen(path, "rb");
    char rbuf[32] = {0};
    CHECK(rf && fread(rbuf, 1, sizeof rbuf, rf) == strlen(v1) && strcmp(rbuf, v1) == 0, "v1 contents match");
    if (rf) fclose(rf);
    fail_sync = 1;
    CHECK(!vkpg_write_atomic(path, tmp, "v2", 2, 1, &wt) && syncs == 1 && wt.sync, "sync failure rejects replacement");
    fail_sync = 0;
    CHECK(size_at_sync == 2, "the replacement was flushed before sync");
    CHECK(access(tmp, F_OK) != 0, "sync failure removes temporary file");
    rf = fopen(path, "rb");
    memset(rbuf, 0, sizeof rbuf);
    CHECK(rf && fread(rbuf, 1, sizeof rbuf, rf) == strlen(v1) && strcmp(rbuf, v1) == 0, "sync failure preserves v1");
    if (rf) fclose(rf);
    // Failed write (NULL data with len > 0) must preserve v1 and leave no tmp
    CHECK(!vkpg_write_atomic(path, tmp, NULL, 10, 0, NULL), "atomic write with NULL data fails");
    CHECK(access(tmp, F_OK) != 0, "tmp absent after failed write");
    rf = fopen(path, "rb");
    memset(rbuf, 0, sizeof rbuf);
    CHECK(rf && fread(rbuf, 1, sizeof rbuf, rf) == strlen(v1) && strcmp(rbuf, v1) == 0, "existing file preserved on failure");
    if (rf) fclose(rf);
    // A paced write: the same file, the rests of each piece, and none once another thread waits for it
    {
        CHECK(vkpg_pace_rest_ns(70000000, 25) == 210000000 && vkpg_pace_rest_ns(1000, 25) == 2000000 && vkpg_pace_rest_ns(900000000, 25) == 1000000000, "a rest is three times the piece at 25 percent, 2 ms to 1 s");
        CHECK(!vkpg_pace_rest_ns(70000000, 0) && !vkpg_pace_rest_ns(70000000, 100), "0 and 100 percent do not rest");
        CHECK(!vkpg_pace_gap_s(200000000) && vkpg_pace_gap_s(30000000000ull) == 120 && vkpg_pace_gap_s(900000000000ull) == 600, "the next save keeps four times the paced time, 10 min at most");
        size_t big = 5 * (size_t)VKPG_PACE_PIECE + 123; unsigned char *bd = malloc(big), *rd = malloc(big); CHECK(bd && rd, "malloc");
        for (size_t i = 0; i < big; i++) bd[i] = (unsigned char)(i * 131 + (i >> 11));
        _Atomic int hurry = 0; vkpg_pace pc = {25, &hurry}; vkpg_write_ns pt = {0};
        for (int k = 0; k < 2; k++) {
            memset(&pt, 0, sizeof pt); atomic_store(&hurry, k);
            CHECK(vkpg_write_paced(path, tmp, bd, big, 0, &pc, &pt), "a paced write succeeds");
            CHECK(k ? !pt.paced : pt.paced >= 5 * 2000000ull, "five rests; none in a hurry");
            struct stat ps; memset(rd, 0, big); FILE *pf = fopen(path, "rb");
            CHECK(!stat(path, &ps) && (size_t)ps.st_size == big && pf && fread(rd, 1, big, pf) == big && !memcmp(rd, bd, big), "its contents are whole");
            if (pf) fclose(pf);
            CHECK(access(tmp, F_OK) != 0, "tmp removed after a paced write");
        }
        fail_sync = 1; atomic_store(&hurry, 0);
        CHECK(!vkpg_write_paced(path, tmp, v1, strlen(v1), 1, &pc, NULL), "a paced write whose sync fails is refused"); fail_sync = 0;
#ifdef __linux__
        // The storage refuses a piece (first or later): the write fails with and without a sync, the file there stays and the next write goes through. A refused call is no error
        bd[0] ^= 1;   // (the new contents differ from the file's)
        for (int k = 0; k < 6; k++) {
            ranges = 0; fail_range_at = 1 + k % 3 * 2; fail_range = k % 2 ? ENOSPC : EIO;
            CHECK(!vkpg_write_paced(path, tmp, bd, big, k / 3, &pc, NULL) && ranges == fail_range_at, "a piece the storage refuses fails the write at once (case %d)", k);
            CHECK(access(tmp, F_OK) != 0, "tmp removed");
            FILE *pf = fopen(path, "rb"); CHECK(pf && fread(rd, 1, big, pf) == big && rd[0] != bd[0] && !memcmp(rd + 1, bd + 1, big - 1), "the file there before is kept");
            if (pf) fclose(pf);
        }
        static const int none[] = {ENOSYS, EINVAL, ESPIPE, EOPNOTSUPP, EPERM, EINTR};
        for (size_t k = 0; k < sizeof none / sizeof *none; k++) {
            ranges = 0; fail_range_at = 1; fail_range = none[k]; bd[0] = (unsigned char)k;
            CHECK(vkpg_write_paced(path, tmp, bd, big, 0, &pc, NULL) && ranges == 5 + (none[k] == EINTR), "errno %d is no write error", none[k]);
            FILE *pf = fopen(path, "rb"); CHECK(pf && fread(rd, 1, big, pf) == big && !memcmp(rd, bd, big), "the next write replaces the file");
            if (pf) fclose(pf);
        }
        fail_range_at = 0;
#endif
        free(bd); free(rd);
    }
    // A failure after the temporary file was written (the rename refused: path is a directory that holds a file): 0, the temporary file removed, the directory kept
    {
        char dp[256], df[300], dt[300]; snprintf(dp, sizeof dp, "%s/adir", dir); snprintf(df, sizeof df, "%s/f", dp); snprintf(dt, sizeof dt, "%s/adir.tmp", dir);
        CHECK(mkdir(dp, 0700) == 0, "mkdir");
        FILE *ff = fopen(df, "wb"); if (ff) { fputs("x", ff); fclose(ff); }
        CHECK(!vkpg_write_atomic(dp, dt, v1, strlen(v1), 0, NULL), "a refused rename fails");
        CHECK(access(dt, F_OK) != 0 && access(df, F_OK) == 0, "tmp removed after the refused rename; what path held is kept");
        unlink(df); rmdir(dp);
    }
    // The stamp <file>.lib apart from the blob (vka_pso.c save_now): a valid blob read with its stamp missing, then stale; the export is identical (save skipped), and the
    // stamp is still written with the shader keys this run learned; written once, not again while its text stays the same
    {
        char lp[256], lt[256]; snprintf(lp, sizeof lp, "%s/cache.bin.lib", dir); snprintf(lt, sizeof lt, "%s/cache.bin.lib.tmp", dir);
        vkpg_pcache_stamp bs = {0}; vkpg_lib_stamp ls = {0};
        vkpg_pcache_mark(&bs, sizeof blob, VEN, DEV, uuid_a, vkpg_hash64(blob, sizeof blob));   // load: the blob read
        vkpg_lib_known(&ls, NULL, 0);                                                            // ... without its stamp
        CHECK(vkpg_pcache_unchanged(&bs, sizeof blob, VEN, DEV, uuid_a, vkpg_hash64(blob, sizeof blob)), "identical export: blob save skipped");
        const char *t1 = "00000000000000aa\nkeep 1 dead 0 shaders 1\n0000000000000001 0000000000000011\n";
        CHECK(vkpg_lib_sync(&ls, lp, lt, t1, strlen(t1), 0, NULL) == 1, "missing stamp: written although the blob was skipped");
        char rb[256] = {0}; FILE *lf = fopen(lp, "rb");
        CHECK(lf && fread(rb, 1, sizeof rb, lf) == strlen(t1) && !strcmp(rb, t1), "stamp holds this run's keys");
        if (lf) fclose(lf);
        CHECK(access(lt, F_OK) != 0, "stamp tmp removed");
        CHECK(vkpg_lib_sync(&ls, lp, lt, t1, strlen(t1), 0, NULL) == 0, "same stamp text: not written again");
        // Stale: the stamp read at load lists fewer keys than this run's
        const char *t0 = "00000000000000aa\nkeep 1 dead 0 shaders 0\n";
        lf = fopen(lp, "wb"); if (lf) { fputs(t0, lf); fclose(lf); }
        vkpg_lib_known(&ls, t0, strlen(t0));
        CHECK(vkpg_lib_sync(&ls, lp, lt, t1, strlen(t1), 0, NULL) == 1, "stale stamp: rewritten although the blob was skipped");
        memset(rb, 0, sizeof rb); lf = fopen(lp, "rb");
        CHECK(lf && fread(rb, 1, sizeof rb, lf) == strlen(t1) && !strcmp(rb, t1), "stale stamp replaced by this run's");
        if (lf) fclose(lf);
        const char *t2 = "00000000000000aa\nkeep 1 dead 0 shaders 2\n0000000000000001 0000000000000011\n0000000000000002 0000000000000022\n";
        CHECK(vkpg_lib_sync(&ls, lp, lt, t2, strlen(t2), 0, NULL) == 1, "a key learned later: rewritten");
        char bad[300]; snprintf(bad, sizeof bad, "%s/no-such-dir/x.tmp", dir);
        CHECK(vkpg_lib_sync(&ls, lp, bad, t1, strlen(t1), 0, NULL) == -1 && access(lp, F_OK) == 0 && ls.valid && ls.hash == vkpg_hash64(t2, strlen(t2)), "a stamp that cannot be written leaves the one there");
        CHECK(vkpg_lib_sync(&ls, lp, lt, t1, strlen(t1), 0, NULL) == 1, "written at the next save");
        CHECK(vkpg_lib_sync(&ls, lp, lt, NULL, 0, 0, NULL) == -1 && access(lp, F_OK) != 0 && !ls.valid, "no stamp text (no library, or not made): the stamp removed, as before");
        CHECK(vkpg_lib_sync(&ls, lp, lt, t1, strlen(t1), 0, NULL) == 1 && access(lp, F_OK) == 0, "the next save with text writes it again");
        unlink(lp);
    }

    CHECK(!vkpg_repeat_keys(0, 100, 8192) && !vkpg_repeat_keys(1, 0, 8192), "need matching cache and local history");
    CHECK(!vkpg_repeat_keys(1, 100, 0) && !vkpg_repeat_keys(1, 100, 4127), "keep the reserve and one allocation");
    CHECK(vkpg_repeat_keys(1, 100, 4128) == 1 && vkpg_repeat_keys(1, 100, 8192) == 64, "scale and cap speculative work");
    CHECK(vkpg_repeat_keys(1, 3, 8192) == 3, "stay within the local list");
    CHECK(vkpg_retire_rank(1, 2, 1, 0, 0) == 1, "cost cannot override the minimum age");
    CHECK(vkpg_retire_rank(2, 2, 1, 0, 0) > vkpg_retire_rank(2, 2, 0, 0, 0), "retire large idle allocations first");
    CHECK(vkpg_retire_rank(2, 2, 1, 1, 1) < vkpg_retire_rank(2, 2, 1, 0, 0), "prefer to retain reused and slow pipelines");
    CHECK(vkpg_gfx_keep_frames(0) == 2 && vkpg_gfx_keep_frames(63) == 2, "steady scenes keep the preceding frame");
    CHECK(vkpg_gfx_keep_frames(64) == 1, "a burst can retire the preceding frame");
    CHECK(vkpg_pipeline_age(9, 10, 1) == 0 && vkpg_pipeline_age(10, 10, 1) == 0, "recent use cannot wrap to an old age");
    CHECK(vkpg_pipeline_age(70, 11, 30) == 1 && vkpg_pipeline_age(70, 10, 30) == 2, "ordinary graphics trim keeps two intervals");
    CHECK(!vkpg_gfx_pressure(0), "unknown available memory keeps normal trim cadence");
    CHECK(vkpg_gfx_pressure(2048) && vkpg_gfx_pressure(3071), "trim before the compile reserve is exhausted");
    CHECK(!vkpg_gfx_pressure(3072), "normal cadence above the pressure threshold");
    unlink(path); rmdir(dir);

    if (fails) { printf("t_android_psogate: %d failed\n", fails); return 1; }
    printf("t_android_psogate: ok\n");
    return 0;
}
