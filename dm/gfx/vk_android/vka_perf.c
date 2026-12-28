// CPU scheduling for the replay on Android: what Apple's time-constraint policy does for nvn_mtl.m's present thread (hle_nvn.c set_time_constraint_comp), here an ADPF
// performance hint session (APerformanceHint_*, Android 13): the threads that carry a frame (the game's submitting and presenting threads, the replay's present and completion
// threads) are in one session whose target is the present period, and each frame reports how long the submitting thread worked on it (its CPU time between two presents).
// The system then keeps the clocks those threads need, and moves them to faster cores, instead of ramping down between frames and back up late (the frame-to-frame swings on the
// SM8850 phone). The replay's own threads also run at THREAD_PRIORITY_URGENT_DISPLAY (nice -8). DM_VK_ADPF=0 turns the session off.
// The entry points are looked up at run time: libandroid has them from API 33, setThreads from 34.
// From API 35 the report also carries the frame's GPU time (APerformanceHint_reportActualWorkDuration2, AWorkDuration_setActualGpuDurationNanos): the GPU's governor sees
// the frame's GPU work against the target instead of only its busy percentage (on the SM8850 phone the same replayed frame took 35 ms of GPU time right after a busy
// stretch and 94-98 ms after 2.6 s of idle GPU: its clock follows load). DM_VK_ADPF_GPU=0 (live) reports CPU time only
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_pace.h"
#include <dlfcn.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <errno.h>
#include <time.h>
#include <stdio.h>
#include <unistd.h>
#include <dirent.h>
#include <string.h>
#include <pthread.h>
uint64_t vka_frame(void); double mtl_gpu_ms(uint64_t f);

typedef struct APerformanceHintManager APerformanceHintManager;
typedef struct APerformanceHintSession APerformanceHintSession;
static struct {
    APerformanceHintManager *(*get)(void);
    APerformanceHintSession *(*create)(APerformanceHintManager *, const int32_t *, size_t, int64_t);
    int (*target)(APerformanceHintSession *, int64_t);
    int (*report)(APerformanceHintSession *, int64_t);
    int (*threads)(APerformanceHintSession *, const int32_t *, size_t);
    void (*close)(APerformanceHintSession *);
    void *(*wd_create)(void); void (*wd_release)(void *); void (*wd_start)(void *, int64_t); void (*wd_total)(void *, int64_t); void (*wd_cpu)(void *, int64_t);
    void (*wd_gpu)(void *, int64_t); int (*report2)(APerformanceHintSession *, void *);
    // API 36: a session made from a creation config, marked as part of the graphics pipeline (the frame's work, CPU and GPU, rather than any thread's); the feature query
    void *(*cfg_create)(void); void (*cfg_release)(void *); void (*cfg_tids)(void *, const int32_t *, size_t); void (*cfg_target)(void *, int64_t); void (*cfg_pipeline)(void *, _Bool);
    int (*create_cfg)(APerformanceHintManager *, void *, APerformanceHintSession **); _Bool (*feature)(int);
    void (*cfg_surfaces)(void *, void **, size_t, void **, size_t); void (*cfg_auto)(void *, _Bool, _Bool);   // API 36: DM_VK_ADPF_AUTO
    int (*boost)(APerformanceHintSession *, _Bool, _Bool, const char *); int (*spike)(APerformanceHintSession *, _Bool, _Bool, const char *); int (*pe)(APerformanceHintSession *, _Bool);   // API 36 / 35: DM_VK_ADPF_BOOST
} H;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static APerformanceHintSession *g_s; static int g_state;   // 0 not tried, 1 usable, -1 not available / off
enum { MAXT = 24 };   // (16 until 2026-11-16: DKB's main, job and execute threads with the replay's own need about 17)
static int32_t g_tid[MAXT]; static uint8_t g_guest[MAXT]; static int g_nt, g_dirty, g_guests_off;   // g_guest: added by adpf_guests; g_guests_off: a session with them was refused
static int64_t g_target = 16666667;

static void avail_init(void) {
    g_state = -1;
    const char *e = getenv("DM_VK_ADPF"); if (e && !atoi(e)) { VLOG("DM_VK_ADPF=0: no performance hint session"); return; }
    void *h = dlopen("libandroid.so", RTLD_NOW);
    if (!h) return;
    H.get = dlsym(h, "APerformanceHint_getManager"); H.create = dlsym(h, "APerformanceHint_createSession"); H.target = dlsym(h, "APerformanceHint_updateTargetWorkDuration");
    H.report = dlsym(h, "APerformanceHint_reportActualWorkDuration"); H.threads = dlsym(h, "APerformanceHint_setThreads"); H.close = dlsym(h, "APerformanceHint_closeSession");
    H.wd_create = dlsym(h, "AWorkDuration_create"); H.wd_release = dlsym(h, "AWorkDuration_release"); H.wd_start = dlsym(h, "AWorkDuration_setWorkPeriodStartTimestampNanos");
    H.wd_total = dlsym(h, "AWorkDuration_setActualTotalDurationNanos"); H.wd_cpu = dlsym(h, "AWorkDuration_setActualCpuDurationNanos");
    H.wd_gpu = dlsym(h, "AWorkDuration_setActualGpuDurationNanos"); H.report2 = dlsym(h, "APerformanceHint_reportActualWorkDuration2");
    if (!H.get || !H.create || !H.target || !H.report || !H.get()) { VRED("no ADPF performance hint manager: the frame's threads run on the default governor"); return; }
    H.cfg_create = dlsym(h, "ASessionCreationConfig_create"); H.cfg_release = dlsym(h, "ASessionCreationConfig_release"); H.cfg_tids = dlsym(h, "ASessionCreationConfig_setTids");
    H.cfg_target = dlsym(h, "ASessionCreationConfig_setTargetWorkDurationNanos"); H.cfg_pipeline = dlsym(h, "ASessionCreationConfig_setGraphicsPipeline");
    H.create_cfg = dlsym(h, "APerformanceHint_createSessionUsingConfig"); H.feature = dlsym(h, "APerformanceHint_isFeatureSupported");
    H.cfg_surfaces = dlsym(h, "ASessionCreationConfig_setNativeSurfaces"); H.cfg_auto = dlsym(h, "ASessionCreationConfig_setUseAutoTiming");
    H.boost = dlsym(h, "APerformanceHint_notifyWorkloadIncrease"); H.spike = dlsym(h, "APerformanceHint_notifyWorkloadSpike"); H.pe = dlsym(h, "APerformanceHint_setPreferPowerEfficiency");
    if (H.feature) {   // APerformanceHintFeature in the NDK's order: sessions, power efficiency, surface binding, graphics pipeline, auto CPU, auto GPU
        static const char *const nm[] = {"sessions", "power efficiency", "surface binding", "graphics pipeline", "auto CPU", "auto GPU"};
        char b[160]; size_t o = 0; for (int i = 0; i < 6 && o < sizeof b; i++) o += (size_t)snprintf(b + o, sizeof b - o, "%s%s %d", i ? "," : "", nm[i], (int)H.feature(i));
        VLOG("ADPF features: %s; report with GPU time %s", b, H.report2 && H.wd_gpu ? "yes" : "no");
    }
    g_state = 1;
}
// Looked up once: a thread that came while another was still looking returned with nothing and never joined the session; pthread_once also publishes H to every caller
static int avail(void) { static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, avail_init); return g_state > 0; }
static void session_make(void);
// A thread that has exited makes the platform refuse the whole thread list (Echoes of Wisdom's intro movie thread, added by adpf_guests: no session at all, 27 -> 23 fps,
// 2026-11-11), so exited ones leave the list first; a list still refused loses the game's threads and they are not added again
static void session_update(void) {   // g_mu held
    if (!g_dirty || !g_nt) return;
    g_dirty = 0;
    int n = 0; char path[48];
    for (int i = 0; i < g_nt; i++) { snprintf(path, sizeof path, "/proc/self/task/%d", g_tid[i]); if (!access(path, F_OK)) { g_tid[n] = g_tid[i]; g_guest[n++] = g_guest[i]; } }
    g_nt = n; if (!g_nt) return;
    if (g_s && H.threads && !H.threads(g_s, g_tid, (size_t)g_nt)) return;
    session_make();
    int ng = 0; for (int i = 0; i < g_nt; i++) ng += g_guest[i];
    if (!g_s && ng) {
        n = 0; for (int i = 0; i < g_nt; i++) if (!g_guest[i]) g_tid[n++] = g_tid[i];
        for (int i = 0; i < n; i++) g_guest[i] = 0;
        g_nt = n; g_guests_off = 1;
        VRED("ADPF: the session with the game's %d threads was refused: without them, and no more added (DM_VK_ADPF_GUESTS)", ng);
        if (g_nt) session_make();
    }
}
// DM_VK_ADPF_AUTO (live, default 0): the graphics pipeline session bound to the present's window (vka_perf_window) with the platform's own timing: 1 GPU, 2 CPU and GPU, 3 CPU.
// The platform then measures the frames itself (the Pixel 10 Pro XL reports "auto GPU" and "surface binding"); our reports go on. A test against DM_VK_GPU_WARM, whose
// dummy dispatch is what holds the PowerVR clock today (DKB: 18.0 fps with it, 14.4 without, the reported GPU time alone not enough, 2026-11-16)
static void *g_pwin; static int g_auto_made;
void vka_perf_window(void *w) {   // vka_present.c: the window the swapchain is on (NULL: none); a session with auto timing is made again on it
    pthread_mutex_lock(&g_mu); g_pwin = w; if (g_auto_made && g_nt) session_make(); pthread_mutex_unlock(&g_mu);
}
static void session_make(void) {   // g_mu held: a new session of g_tid
    if (g_s && H.close) H.close(g_s);
    g_s = NULL; int pipe = 0, au = VKA_ENV("DM_VK_ADPF_AUTO", 0); g_auto_made = 0;
    // DM_VK_ADPF_PIPELINE=0 (restart with the session; default 1): a plain session. With 1 (API 36) the session is made as part of the graphics pipeline, whose reported
    // GPU time is the platform's input for the GPU's clock as well; a session the platform refuses as one (it limits graphics pipeline threads) is made plainly
    if (H.cfg_create && H.cfg_tids && H.cfg_target && H.cfg_pipeline && H.create_cfg && VKA_ENV("DM_VK_ADPF_PIPELINE", 1)) {
        void *c = H.cfg_create();
        if (c) { H.cfg_tids(c, g_tid, (size_t)g_nt); H.cfg_target(c, g_target); H.cfg_pipeline(c, 1);
                 if (au > 0 && g_pwin && H.cfg_surfaces && H.cfg_auto) { void *w = g_pwin; H.cfg_surfaces(c, &w, 1, NULL, 0); H.cfg_auto(c, au >= 2, au <= 2); g_auto_made = au; }
                 int r = H.create_cfg(H.get(), c, &g_s); if (r || !g_s) { static int n; if (n++ < 2) VRED("ADPF graphics pipeline session of %d threads not made (%d): a plain one", g_nt, r); g_s = NULL; } else pipe = 1;
                 if (H.cfg_release) H.cfg_release(c); }
    }
    if (!g_s) g_s = H.create(H.get(), g_tid, (size_t)g_nt, g_target);
    if (!g_s) { static int n; if (n++ < 2) VRED("ADPF session of %d threads not made", g_nt); }
    else VLOG("ADPF session%s: %d threads, target %.2f ms%s", pipe ? " (graphics pipeline)" : "", g_nt, g_target / 1e6,
              !pipe || !g_auto_made ? (au > 0 ? (g_pwin ? "; auto timing not made" : "; auto timing: no window yet") : "") : g_auto_made == 1 ? "; auto timing GPU (DM_VK_ADPF_AUTO=1)" : g_auto_made == 2 ? "; auto timing CPU and GPU (DM_VK_ADPF_AUTO=2)" : "; auto timing CPU (DM_VK_ADPF_AUTO=3)");
    if (au > 0 && !g_auto_made && g_s) g_auto_made = -1;   // (asked, not made: not tried again until the switch changes)
}
// The calling thread takes part in frames: into the session (once)
void vka_perf_thread(int nice) {
    static __thread int in;   // 1: in the session (or there is none), 2: priority set, the session was full
    if (in == 1) return;
    if (nice && !in) setpriority(PRIO_PROCESS, 0, nice);
    in = avail() ? 2 : 1;
    if (in == 1) return;
    int32_t t = (int32_t)gettid();
    pthread_mutex_lock(&g_mu);
    int k = 0; while (k < g_nt && g_tid[k] != t) k++;
    if (k == g_nt && g_nt < MAXT) { g_guest[g_nt] = 0; g_tid[g_nt++] = t; g_dirty = 1; }
    if (k < g_nt) in = 1;
    session_update();
    pthread_mutex_unlock(&g_mu);
}
// The game's own busy threads into the session too (DM_VK_ADPF_GUESTS, live, default 1; 0 adds no more). Echoes of Wisdom on the Pixel 10 Pro XL (Perfetto, 2026-11-11): the main
// thread slept 6.4 of 10 s waiting for its job threads, those waited ~0.85 s each for a core, and the cores they ran on averaged 587-698 of 3052 MHz: the session held only
// the submitting and replay threads, so nothing told the governor the job threads carry the frame. Every 2 s the sampler (ts_main) adds the guest threads ("0x<handle> …",
// hle_thread.c) that ran at least DM_VK_ADPF_GUEST_PCT % of that window (10, 4 on PowerVR), while the session has room (24 threads), and those under 2 % leave again
// (adpf_guests, after the sampler below)
// Once per frame, on the thread that presents (mtl_present): the present period the game asked for, and this thread's CPU time since its last present as the work done
// DM_VK_ADPF_SPAN=p (live; default 0 = off): the reports with GPU time say how long the frame's work took, not how long the frame was shown. Without it the total
// duration of each report is the wall time between two presents, which is the present period itself: every report reads "exactly on target" whatever the work took
// (DKB's 20 ms of recording at 30 fps, or 36 ms at a 2 GHz cap that put it at 20 fps), so the session can neither see slack to give back nor a frame it is about to
// miss. With p > 0 the report is the newest frame whose GPU work is done: its start the replay's start of recording its first submission, its total that start to
// the GPU end of its last submission (vka_exec.c, the same span as the adaptive GPU clock floor; the game's frame-rate controller measures about the same), CPU the
// replay thread's time, GPU its busy time; the target p % of the period, at most 33.3 ms (so a game the controller dropped to 20 fps still aims at 30: with the 50 ms
// period as target the session would lower the clocks until the frame took 50 ms and keep it there). Each frame is reported once. Not phone-checked (STUTTER-TEST.md)
// Since 2026-11-05 the period is the game's shortest (vka_dev.c vka_floor_period_ns: 16.7 ms unless the game asked for less, or DM_VK_GPU_FLOOR_PERIOD), not the current
// one capped at 33.3 ms: at 30 fps a frame the controller could only take back to 60 fps once it fits in a vsync. Unset (-1), DM_VK_ADPF_SPAN is 100 when this session
// is the GPU clock floor (vka_floor_adpf) and 0 otherwise: with the queue hint or KGSL the reports go against the present period with the frame's GPU time. With
// DM_VK_ADPF_SPAN_ANY=1 (live, default 0; Game settings > Keep GPU clock up) it is 100 whenever a GPU clock floor is on (vka_floor_on: VK_QCOM_queue_perf_hint,
// the KGSL constraint or this session) but the KGSL one on a host-DCVS kernel (below), and 0 with DM_VK_GPU_FLOOR=0 either way (vkpace_span_pct, vka_pace.h). PR 472 made that the default on 2026-11-18; since 2026-11-21 it
// is opt-in again, because it keeps the GPU clock higher in menus and idle scenes for every game (572 -> 986 MHz in a menu on the Odin 3): more heat and power. On a host-DCVS Adreno (830, System Driver v800.72)
// the system caps the GPU from userspace (kgsl-3d0 max_pwrlevel: level 5, 734 MHz, a few seconds after launch, with or without this session) and moves that cap with these
// reports: 0.3 ms of GPU time against 16.7 ms in a menu walked it down to 389-525 MHz in 5 of 6 runs, and when the game's frames began there it took 39 ms of GPU time, the
// controller went to 20 fps, and 39 against the new 50 ms target read as on target, so the cap never rose (OoT, 1 run of 6 stuck at 734 MHz for good). The floor itself
// held: KGSL's "highest" is the cap. Against the shortest period the same frame reads 2-3 times over target (docs/reference/frame-rate.md "The GPU stays at a low clock
// after a menu: the system's cap, moved by the ADPF reports")
// Not with the KGSL floor on a host-DCVS kernel (vka_floor_kgsl_host): there DM_VK_ADPF_SPAN_ANY=1 is the floor itself (vka_dev.c floor_def, off by default there),
// and the reports stay the present period's. With the span reports as well the CPU side of a game near its period ran slower: the span (recording start to GPU end)
// leaves out the game's own CPU work, so with the GPU at its highest clock it read under the target while the frames came late, and the session took that as slack.
// Xenoblade Chronicles X's Switch 2 Edition without its cap (Adreno 830, Turnip V39, 832 MHz): 57.8 fps with the present period's reports, 51.5-51.9 with the span
// reports (span p50 15.9-16.1 ms against 16.7), the replay's recording 8.7 -> 10.2-10.5 ms a frame at the same GPU time (docs/reference/frame-rate.md "A GPU clock
// floor that holds the highest clock in every game")
static int span_pct(void) { int vka_floor_on(void), vka_floor_adpf(void), vka_floor_kgsl_host(void); return vkpace_span_pct(VKA_ENV("DM_VK_ADPF_SPAN", -1), VKA_ENV("DM_VK_ADPF_SPAN_ANY", 0), vka_floor_on(), vka_floor_adpf(), vka_floor_kgsl_host()); }
// DM_VK_ADPF_TARGET (live, default 0): what the span is reported against. 0: the game's shortest period, as above (no gain from 1 measured: Echoes held at 30 fps,
// Donkey Kong Bananza 24-25 fps alike against 33.3 and 8.3 ms, 2026-11-12). 1: the period it presents at now (Echoes of Wisdom's 33.3 ms
// at interval 2), at most 33.3 ms, so a game its controller dropped to 20 fps still aims at 30 (the trap above). 2: the period it presents at now, uncapped (a frame step of
// 3 aims at 50 ms). Never shorter than the shortest period. Against 16.7 ms every frame of a game held at 30 fps reads twice late (2026-11-11). "The period it presents at"
// is the longer of the present period and the time between the game's frames (g_frame_ns, smoothed over about 8): Donkey Kong Bananza, decoupled, presents on the 120 Hz
// display tick (period 8.3 ms) while its frames take ~45 ms, so the present period alone left its target at 8.3 ms (2026-11-12)
static int64_t g_frame_ns;   // the time between the game's frames, smoothed (vka_perf_frame's thread only)
static int64_t span_target(double period_s, int pct) {
    int64_t vka_floor_period_ns(void); int64_t p = vka_floor_period_ns(); int m = VKA_ENV("DM_VK_ADPF_TARGET", 0);
    if (m && period_s > 0.004 && period_s < 0.2) { int64_t c = (int64_t)(period_s * 1e9); if (g_frame_ns > c) c = g_frame_ns; if (m == 1 && c > 33333334) c = 33333334; if (c > p) p = c; }
    return p * pct / 100;
}
uint64_t vka_floor_span_of(uint64_t f); uint64_t vka_frame_start_ns(uint64_t f); uint64_t now_ns(void);
static void pace_tick(double period_s); void vka_profile_tick(void);
// Android Game Mode (GameManager.getGameMode()): 0 unsupported, 1 standard, 2 performance, 3 battery.
// Updates arrive on the UI thread (onResume); the replay thread syncs cached ADPF overrides without per-frame getenv churn.
static _Atomic int g_android_game_mode, g_game_mode_perf, g_game_mode_logged = -1;
static _Atomic uint64_t g_pace_wait_ns;   // host pacing sleeps (fps_limit_wait / acquire pace_ns) excluded from ADPF work duration
void vka_perf_game_mode(int mode) { atomic_store_explicit(&g_android_game_mode, mode, memory_order_release); }
int vka_perf_game_mode_perf(void) { return atomic_load_explicit(&g_game_mode_perf, memory_order_acquire); }
void vka_perf_pace_wait(uint64_t ns) { if (ns) atomic_fetch_add_explicit(&g_pace_wait_ns, ns, memory_order_relaxed); }

static const char *game_mode_name(int mode) {
    return mode == 2 ? "performance" : mode == 1 ? "standard" : mode == 3 ? "battery" : "unsupported";
}
static void game_mode_sync(void) {
    static unsigned frames; static uint32_t env_g; static int explicit_override;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (frames++ % 30 == 0 || g != env_g) {
        env_g = g;
        const char *e = getenv("DM_VK_ADPF");
        explicit_override = (e && *e) || getenv("DM_VK_ADPF_TARGET") || getenv("DM_VK_ADPF_SPAN");
    }
    int mode = atomic_load_explicit(&g_android_game_mode, memory_order_acquire);
    int perf = mode == 2 && !explicit_override;
    atomic_store_explicit(&g_game_mode_perf, perf, memory_order_release);
    int was = atomic_load_explicit(&g_game_mode_logged, memory_order_relaxed);
    if (mode != was) {
        atomic_store_explicit(&g_game_mode_logged, mode, memory_order_relaxed);
        if (was >= 0 || mode != 0)
            VLOG("Android Game Mode: %s (%d)%s", game_mode_name(mode), mode,
                 perf ? " (performance policy)" : mode == 2 && explicit_override ? " (explicit ADPF override kept)" : "");
    }
}
void vka_perf_frame(double period_s) {
    game_mode_sync();
    int nxhost_fps_limit_get(void) __attribute__((weak));
    int lim = &nxhost_fps_limit_get ? nxhost_fps_limit_get() : 0;
    double eff_period_s = lim > 0 && (period_s <= 0 || period_s < 1.0 / lim) ? 1.0 / lim : period_s;
    pace_tick(period_s);
    if (period_s > 0.004 && period_s < 0.2) {   // the shortest period the game asked for (vka_dev.c vka_floor_period_ns)
        extern _Atomic int64_t vka_period_min_ns; int64_t p = (int64_t)(period_s * 1e9), m = atomic_load_explicit(&vka_period_min_ns, memory_order_relaxed);
        if (!m || p < m) atomic_store_explicit(&vka_period_min_ns, p, memory_order_relaxed);
    }
    uint64_t pace_wait = atomic_exchange_explicit(&g_pace_wait_ns, 0, memory_order_relaxed);
    if (!avail()) return;
    vka_perf_thread(0);
    { static int au_was; int au = VKA_ENV("DM_VK_ADPF_AUTO", 0);   // a change makes the session again (DM_VK_ADPF_AUTO above)
      if (au != au_was) { au_was = au; pthread_mutex_lock(&g_mu); if (g_nt) session_make(); pthread_mutex_unlock(&g_mu); } }
    static __thread int64_t last; struct timespec ts; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    int64_t c = (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec, work = last ? c - last : 0; last = c;
    uint64_t vka_worker_sub_cpu(void);
    static __thread uint64_t rlast; uint64_t rc = vka_worker_sub_cpu(), rwork = rlast && rc > rlast ? rc - rlast : 0; rlast = rc;
    if ((int64_t)rwork > work) work = (int64_t)rwork;
    static __thread int64_t wlast; clock_gettime(CLOCK_MONOTONIC, &ts); int64_t w = (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec, w0 = wlast; wlast = w;
    if (w0 && w > w0) { int64_t d = w - w0 > 200000000 ? 200000000 : w - w0; g_frame_ns = g_frame_ns ? g_frame_ns + (d - g_frame_ns) / 8 : d; }   // (a load's long frame counts at most 200 ms)
    int64_t gpu = 0;   // the newest frame whose GPU time is in (it comes in a few frames late)
    int64_t s_start = 0, s_total = 0;   // DM_VK_ADPF_SPAN: that frame's start (CLOCK_MONOTONIC) and its span
    int with_gpu = H.report2 && H.wd_create && H.wd_gpu && VKA_ENV("DM_VK_ADPF_GPU", 1), pct = with_gpu ? span_pct() : 0;   // (the span goes in the reports with GPU time only)
    if (with_gpu) {
        static __thread uint64_t reported; uint64_t f = vka_frame();
        for (uint64_t k = 2; k < 14 && k < f; k++) {
            uint64_t g = f - k; double gm = mtl_gpu_ms(g); if (!(gm > 0)) continue;
            if (!pct) { gpu = (int64_t)(gm * 1e6); break; }
            if (g <= reported) break;   // reported already: nothing newer is in
            uint64_t sp = vka_floor_span_of(g), st = vka_frame_start_ns(g), now = now_ns();
            if (!sp || !st || st > now || now - st > 2000000000ull) continue;
            gpu = (int64_t)(gm * 1e6); s_total = (int64_t)sp; s_start = w - (int64_t)(now - st); reported = g;
            break;
        }
    }
    int64_t tgt = pct ? span_target(eff_period_s, pct) : eff_period_s > 0.004 && eff_period_s < 0.2 ? (int64_t)(eff_period_s * 1e9) : 16666667;
    pthread_mutex_lock(&g_mu);
    session_update();
    if (g_s && tgt != g_target) { g_target = tgt; H.target(g_s, tgt); VLOG("ADPF target %.2f ms", tgt / 1e6); }
    // DM_VK_ADPF_BOOST (live, default 1 on PowerVR, else 0): 1 asks for power efficiency off once and announces a CPU workload increase every frame, 2 only in frames slower than the target.
    // Echoes of Wisdom in the village (2026-11-15, Perfetto): the fast cores sat at 0.7 of 3.05 GHz, 55-65 % busy, the job threads ~0.57 s of 10 s runnable; span reports did not raise them
    { int bo = VKA_ENV("DM_VK_ADPF_BOOST", V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY ? 1 : 0); static int pe_was = -1;
      if (g_s && H.pe && (bo > 0) != pe_was) { pe_was = bo > 0; int r = H.pe(g_s, !pe_was); VLOG("ADPF prefer power efficiency %s: %d", pe_was ? "off" : "on", r); }
      if (g_s && H.boost && bo > 0 && bo < 3 && (bo == 1 || work > g_target)) { int r = H.boost(g_s, 1, 0, "dm frame"); static int nl; if (nl++ < 2) VLOG("ADPF workload increase: %d (DM_VK_ADPF_BOOST=%d)", r, bo); }
      if (g_s && H.spike && bo == 3) { int r = H.spike(g_s, 1, 0, "dm frame"); static int nl; if (nl++ < 2) VLOG("ADPF workload spike: %d (DM_VK_ADPF_BOOST=3)", r); } }   // 3: the stronger one-shot hint, every frame
    if (g_s && pct) {
        if (gpu > 0 && s_total > 0 && s_start > 0) {
            static void *wd; if (!wd) wd = H.wd_create();
            if (wd) { H.wd_start(wd, s_start); H.wd_total(wd, s_total); H.wd_cpu(wd, work > 0 ? work : 0); H.wd_gpu(wd, gpu);
                      int r = H.report2(g_s, wd); static int nl; if (r && nl++ < 3) VRED("ADPF report of the frame's span: %d", r); else if (!r && !nl++) VLOG("ADPF: frames report their span (%.2f ms, GPU %.2f ms) against %.2f ms (DM_VK_ADPF_SPAN=%d)", s_total / 1e6, gpu / 1e6, tgt / 1e6, pct); }
        }
    } else if (g_s && gpu > 0 && w0 && w > w0) {
        static void *wd; if (!wd) wd = H.wd_create();
        if (wd) {
            // Host frame-limit / acquire pacing sleeps are wait time, not frame work: exclude them so ADPF does not boost for cap idle time
            int64_t wall_ns = w - w0, cpu_ns = work > 0 ? work : 0;
            int64_t total_ns = wall_ns > (int64_t)pace_wait ? wall_ns - (int64_t)pace_wait : 0;
            if (total_ns < cpu_ns) total_ns = cpu_ns;
            if (gpu > total_ns) total_ns = gpu;
            if (total_ns > 0) {
                H.wd_start(wd, w - total_ns); H.wd_total(wd, total_ns); H.wd_cpu(wd, cpu_ns); H.wd_gpu(wd, gpu);
                int r = H.report2(g_s, wd); static int nl; if (r && nl++ < 3) VRED("ADPF report with GPU time: %d", r); else if (!r && !nl++) VLOG("ADPF: frames report their GPU time (%.2f ms)", gpu / 1e6);
            }
        }
    } else if (g_s && work > 0) H.report(g_s, work);
    pthread_mutex_unlock(&g_mu);
}
// ---------- The pace line (vka_pace.h) ----------
// DM_VK_PACE_LOG=<ms> (live; default 5000, 0 off): every that many ms, on the replay thread at a present, one line with what decides a dynamic interval's frame rate:
//   [vk] pace up to frame F (5.0 s): interval 2 60 %, 3 40 %; 24.1 fps; GPU busy p50/p90 31.2/40.3 ms, recording start to GPU end p50/p90 48.0/60.1 ms; replay recording
//   32.0 ms a frame (its CPU 21.0), 21000 draws; GPU clock floor KGSL 100 % (0); ADPF span against 16.7 ms; window 30 fps, panel 30.00 Hz; thermal 3, headroom nan; CPU MHz 2745/3628 3129/4608; GPU MHz 680/680
// The game's controller (DKB main+0x204a18) steps up only once its measure of a frame (start to GPU end, about the span here) fits the faster interval, so the line tells
// a frame that cannot fit (the span, the recording or the GPU time over the period of the next faster interval) from one held by the clocks: the floor, ADPF, the thermal
// status (AThermal_getCurrentThermalStatus: 0 none, 1 light, 2 moderate, 3 severe, 4 critical) and the CPU and GPU clocks (cpufreq policies, KGSL: now / cap). The window's rate and the
// panel's refresh show whether the panel runs below the game's rate (vka_present.c frame_rate, DM_VK_FRAME_RATE_HOLD)
void vka_worker_waits(uint64_t *room_ns, uint64_t *sub_ns); uint64_t vka_worker_sub_cpu(void); void mtl_stats(uint64_t *passes, uint64_t *draws);
const char *vka_floor_state(int *pct, int *res); void vka_present_rates(int *fps, double *hz);
int pace_thermal(float *headroom) {   // the thermal status (-1: not available) and the headroom (NaN when the platform has none)
    static int looked; static void *mgr; static int (*st)(void *); static float (*hr)(void *, int);
    if (!looked) { looked = 1; void *h = dlopen("libandroid.so", RTLD_NOW); void *(*acq)(void) = h ? (void *(*)(void))dlsym(h, "AThermal_acquireManager") : NULL;
                   if (acq) { mgr = acq(); st = (int (*)(void *))dlsym(h, "AThermal_getCurrentThermalStatus"); hr = (float (*)(void *, int))dlsym(h, "AThermal_getThermalHeadroom"); } }
    *headroom = mgr && hr ? hr(mgr, 0) : __builtin_nanf("");
    return mgr && st ? st(mgr) : -1;
}
void pace_cpu(char *b, size_t n) {   // "now/cap" MHz of each cpufreq policy
    size_t o = 0; b[0] = 0;
    for (int k = 0; k < 16 && o < n; k++) {
        char p[96]; unsigned long cur = 0, max = 0; FILE *f;
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpufreq/policy%d/scaling_cur_freq", k); if (!(f = fopen(p, "r"))) continue; if (fscanf(f, "%lu", &cur) != 1) cur = 0; fclose(f);
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpufreq/policy%d/scaling_max_freq", k); if ((f = fopen(p, "r"))) { if (fscanf(f, "%lu", &max) != 1) max = 0; fclose(f); }
        int w = snprintf(b + o, n - o, "%s%lu/%lu", o ? " " : "", cur / 1000, max / 1000); if (w < 0) break; o += (size_t)w;
    }
    if (!b[0]) snprintf(b, n, "not readable");
}
// "now/cap" MHz of the GPU (KGSL: gpuclk and max_gpuclk in Hz, the cap lowered by thermal limits; else devfreq's cur_freq / max_freq), "not readable" where neither is.
// With the CPU's it tells a frame held by a clock cap (Forgejo #224, #248, #264: CPU caps of 1.7-2.0 GHz on a Galaxy S25 with Qualcomm's driver while the GPU clock floor
// asked for its highest clock) from one that is not
void pace_gpu(char *b, size_t n) {
    static const char *const pp[2][2] = {{"/sys/class/kgsl/kgsl-3d0/gpuclk", "/sys/class/kgsl/kgsl-3d0/max_gpuclk"}, {"/sys/class/kgsl/kgsl-3d0/devfreq/cur_freq", "/sys/class/kgsl/kgsl-3d0/devfreq/max_freq"}};
    for (int k = 0; k < 2; k++) {
        unsigned long cur = 0, max = 0; FILE *f;
        if (!(f = fopen(pp[k][0], "re"))) continue;
        int ok = fscanf(f, "%lu", &cur) == 1; fclose(f);
        if (!ok || !cur) continue;
        if ((f = fopen(pp[k][1], "re"))) { if (fscanf(f, "%lu", &max) != 1) max = 0; fclose(f); }
        snprintf(b, n, "%lu/%lu", cur / 1000000, max / 1000000); return;
    }
    snprintf(b, n, "not readable");
}
// The second pace line: where the recording's time goes. Its parts a frame: the draws (the timed sample's mean per draw, vka_draw.c, times the draws), the texture work at each
// submission's start (vka_tex_prepare), the rest of the start, the commit; the remainder is the walk of the other records (passes, clears, copies, barriers, state). The
// start is split (vka_exec_begin_parts) into the wait for a command buffer slot's fence (the GPU's work, not the replay thread's), the segment joins with their queue-idle
// wait (vka_mem_join_stats) and the rest: a replay that waits for the GPU there would otherwise read as CPU work at the start. Then
// the replay thread's and the encoder's scheduling: time on a core, time runnable but waiting for one (another thread had it), and their switches (voluntary: blocked
// on a lock, a futex or a fence; involuntary: preempted); then the encoder's time by kind of call and the draw path by phase
void vka_draw_pace(char *b, size_t n, double *draw_us); void vka_enc_pace(char *b, size_t n, double frames); void vka_exec_phases(uint64_t *begin, uint64_t *prep, uint64_t *commit); void vka_exec_commit_parts(uint64_t *enc, uint64_t *up, uint64_t *sub); void vka_exec_begin_parts(uint64_t *slot, uint64_t *join); void vka_mem_join_stats(uint64_t *idle_ns); void vka_submit_stats(uint64_t *lock_ns, uint64_t *call_ns, uint64_t *n); void vka_qhold_stats(uint64_t *v);
int vka_rec_tid(void); int vka_enc_tid(void);
static int pace_thr(int tid, vkpace_thr *o) {
    if (tid <= 0) return 0;
    char p[64], b[2048]; FILE *f; int ok = 0;
    snprintf(p, sizeof p, "/proc/self/task/%d/schedstat", tid);
    if ((f = fopen(p, "re"))) { size_t k = fread(b, 1, sizeof b - 1, f); b[k] = 0; fclose(f); ok = vkpace_schedstat(b, o); }
    snprintf(p, sizeof p, "/proc/self/task/%d/status", tid);
    if (ok && (f = fopen(p, "re"))) { size_t k = fread(b, 1, sizeof b - 1, f); b[k] = 0; fclose(f); if (!vkpace_status(b, o)) o->vol = o->invol = 0; }
    return ok;
}
static void pace_cost(uint64_t f, double nf, uint64_t draws, double rec_ms) {
    static int rtid, etid; static vkpace_thr r0, e0; static uint64_t b0, p0, c0, ce0, cu0, cs0, ql0, qc0, qn0, qh0[4], sl0, jn0, ji0;
    uint64_t bg, pr, cm, ce, cu, cs, ql, qc, qn, qh[4], sl, jn, ji; vka_qhold_stats(qh); vka_exec_phases(&bg, &pr, &cm); vka_exec_commit_parts(&ce, &cu, &cs); vka_submit_stats(&ql, &qc, &qn);
    vka_exec_begin_parts(&sl, &jn); vka_mem_join_stats(&ji);
    int rt = vka_rec_tid(), et = vka_enc_tid(); vkpace_thr r1 = {0}, e1 = {0};
    int rok = pace_thr(rt, &r1), eok = pace_thr(et, &e1);
    int rfirst = rt != rtid, efirst = et != etid;   // (a new thread: its counters from the next window)
    vkpace_thr rd = vkpace_thr_delta(&r0, &r1), ed = vkpace_thr_delta(&e0, &e1);
    char dp[1400], ep[400]; double dus = 0; vka_draw_pace(dp, sizeof dp, &dus); vka_enc_pace(ep, sizeof ep, nf);
    double dms = nf ? dus * (double)draws / nf / 1e3 : 0, pms = nf ? (pr - p0) / 1e6 / nf : 0, bms = nf ? (bg - b0) / 1e6 / nf - pms : 0, cms = nf ? (cm - c0) / 1e6 / nf : 0;
    double sms = nf ? (sl - sl0) / 1e6 / nf : 0, jms = nf ? (jn - jn0) / 1e6 / nf : 0, ims = nf ? (ji - ji0) / 1e6 / nf : 0;
    char rs[160], es[160];
    if (rok && !rfirst && nf) snprintf(rs, sizeof rs, "on a core %.1f ms, waited for a core %.1f ms, %.0f blocked / %.0f preempted switches", rd.run_ns / 1e6 / nf, rd.wait_ns / 1e6 / nf, rd.vol / nf, rd.invol / nf);
    else snprintf(rs, sizeof rs, "%s", rok ? "from the next line" : "not readable");
    if (eok && !efirst && nf) snprintf(es, sizeof es, "on a core %.1f ms, waited for a core %.1f ms, %.0f blocked / %.0f preempted switches", ed.run_ns / 1e6 / nf, ed.wait_ns / 1e6 / nf, ed.vol / nf, ed.invol / nf);
    else snprintf(es, sizeof es, "%s", eok ? "from the next line" : et ? "not readable" : "off");
    if (nf) VLOG("pace cost up to frame %llu, a frame: recording %.1f ms = draws %.1f + texture prepare %.1f + submission start %.1f (waiting for a command buffer slot's GPU work %.1f, segment joins %.1f (queue idle %.1f), the rest %.1f) + commit %.1f (encoder drain %.1f, uploads %.1f, queue submit %.1f) + other records %.1f; all queue submits %.1f a frame: their lock %.1f ms, the driver %.1f ms; the lock held by the present %.1f ms (its submit %.1f, vkQueuePresentKHR %.1f; its copy waited for unlocked %.1f) and the GPU clock floor %.1f; replay thread %s; encoder %s; "
                 "encoder calls ms (count): %s; %s", (unsigned long long)f, rec_ms, dms, pms, bms, sms, jms, ims, bms - sms - jms, cms, (ce - ce0) / 1e6 / nf, (cu - cu0) / 1e6 / nf, (cs - cs0) / 1e6 / nf,
                 rec_ms - dms - pms - bms - cms, (qn - qn0) / nf, (ql - ql0) / 1e6 / nf, (qc - qc0) / 1e6 / nf,
                 (qh[0] - qh0[0] + qh[1] - qh0[1]) / 1e6 / nf, (qh[0] - qh0[0]) / 1e6 / nf, (qh[1] - qh0[1]) / 1e6 / nf, (qh[3] - qh0[3]) / 1e6 / nf, (qh[2] - qh0[2]) / 1e6 / nf, rs, es, ep[0] ? ep : "none", dp[0] ? dp : "no draws timed");
    rtid = rt; etid = et; if (rok) r0 = r1; if (eok) e0 = e1; b0 = bg; p0 = pr; c0 = cm; sl0 = sl; jn0 = jn; ji0 = ji; ce0 = ce; cu0 = cu; cs0 = cs; ql0 = ql; qc0 = qc; qn0 = qn; for (int i = 0; i < 4; i++) qh0[i] = qh[i];
}
static void pace_tick(double period_s) {
    static vkpace P; static uint64_t sampled;
    vka_profile_tick();   // DM_PROFILE (vka_profile.c): independent of DM_VK_PACE_LOG
    int ms = VKA_ENV("DM_VK_PACE_LOG", 5000); if (ms <= 0) return;
    uint64_t now = now_ns(), f = vka_frame(), draws = 0, rec = 0, cpu = vka_worker_sub_cpu(); mtl_stats(NULL, &draws); vka_worker_waits(NULL, &rec);
    if (!P.t0) { vkpace_reset(&P, now, f, draws, rec, cpu); sampled = f > 10 ? f - 10 : 0; return; }   // (sampled <= f - 10 from here on: the catch-up below cannot wrap)
    vkpace_frame(&P, period_s);
    if (f > 10 + 64 && f - 10 - sampled > 64) sampled = f - 10 - 64;   // (the rings keep 64 frames)
    for (uint64_t g = sampled + 1; f > 10 && g <= f - 10; g++) { double sp = vka_floor_span_of(g) / 1e6; vkpace_gpu(&P, mtl_gpu_ms(g), sp); }   // GPU times come in a few frames late
    if (f > 10 && f - 10 > sampled) sampled = f - 10;
    if (now - P.t0 < (uint64_t)ms * 1000000ull) return;
    double s = (now - P.t0) / 1e9, nf = f > P.f0 ? (double)(f - P.f0) : 0;
    char itv[96], cpus[160], gpus[48]; vkpace_intervals(&P, itv, sizeof itv); pace_cpu(cpus, sizeof cpus); pace_gpu(gpus, sizeof gpus);
    int fl = -1, flr = 0; const char *fk = vka_floor_state(&fl, &flr); int wfps = 0; double hz = 0; vka_present_rates(&wfps, &hz);
    float head; int th = pace_thermal(&head);
    int pct = H.report2 && H.wd_create && H.wd_gpu && VKA_ENV("DM_VK_ADPF_GPU", 1) ? span_pct() : 0;
    pthread_mutex_lock(&g_mu); int have = g_state > 0 && g_s; int64_t tg = g_target; pthread_mutex_unlock(&g_mu);   // (other threads join the session under g_mu)
    char adpf[64]; if (!have) snprintf(adpf, sizeof adpf, "no session"); else if (pct) snprintf(adpf, sizeof adpf, "span against %.1f ms", tg / 1e6); else snprintf(adpf, sizeof adpf, "present period against %.1f ms", tg / 1e6);
    char flb[48]; if (fl < 0) snprintf(flb, sizeof flb, "%s", fk); else snprintf(flb, sizeof flb, "%s %d %% (%d)", fk, fl, flr);
    VLOG("pace up to frame %llu (%.1f s): interval %s; %.1f fps; GPU busy p50/p90 %.1f/%.1f ms, recording start to GPU end p50/p90 %.1f/%.1f ms; replay recording %.1f ms a frame (its CPU %.1f), %.0f draws; "
         "GPU clock floor %s; ADPF %s; window %d fps, panel %.2f Hz; thermal %d, headroom %.2f; CPU MHz %s; GPU MHz %s",
         (unsigned long long)f, s, itv, nf / s, vkpace_pct(P.gpu_us, P.ng, 50), vkpace_pct(P.gpu_us, P.ng, 90), vkpace_pct(P.span_us, P.ns, 50), vkpace_pct(P.span_us, P.ns, 90),
         nf ? (rec - P.rec0) / 1e6 / nf : 0.0, nf ? (cpu - P.cpu0) / 1e6 / nf : 0.0, nf ? (draws - P.draws0) / nf : 0.0, flb, adpf, wfps, hz, th, (double)head, cpus, gpus);
    { extern uint8_t *dm_fps_state __attribute__((weak)); uint8_t *st = &dm_fps_state ? dm_fps_state : NULL;   // the game's add-on flags as they are now: the menu flips them live, the start line only shows the start
      if (st) { uint32_t f38, f40; memcpy(&f38, st + 0x38, 4); memcpy(&f40, st + 0x40, 4);
        VLOG("game state: Max Resolution %s, Texture Pool x2 %s, FPS Unlock %s, drs +0x40 %u", f38 & 1 ? "on" : "off", f38 & 2 ? "on" : "off", f38 & 4 ? "on" : "off", f40); } }
    pace_cost(f, nf, draws - P.draws0, nf ? (rec - P.rec0) / 1e6 / nf : 0.0);
    { void vka_kgsl_perf(uint64_t, double); vka_kgsl_perf(f, nf); }   // DM_VK_KGSL_PERF: the GPU's performance counters a frame over the same window (vka_dev.c)
    vkpace_reset(&P, now, f, draws, rec, cpu);
}
// hle_nvn.c's time-constraint request for its acquire / present thread (Apple's THREAD_TIME_CONSTRAINT_POLICY): that thread joins the session, at display priority
void dm_perf_time_constraint(uint64_t period_ns, uint64_t comp_ns) {
    (void)comp_ns;
    vka_perf_thread(-8);
    if (!avail()) return;
    int nxhost_fps_limit_get(void) __attribute__((weak));
    int lim = &nxhost_fps_limit_get ? nxhost_fps_limit_get() : 0;
    if (lim > 0) { uint64_t lp = 1000000000ull / (uint64_t)lim; if (period_ns < lp) period_ns = lp; }
    pthread_mutex_lock(&g_mu);
    if (!(H.report2 && span_pct()) && period_ns >= 4000000 && period_ns <= 200000000 && (int64_t)period_ns != g_target) { g_target = (int64_t)period_ns; if (g_s) H.target(g_s, g_target); }   // (with DM_VK_ADPF_SPAN vka_perf_frame sets it)
    pthread_mutex_unlock(&g_mu);
}
// ---------- The [longframe] line's attribution on the Vulkan replay (hle_nvn.c lf_attr's hooks) ----------
// mtl_frame_extra, at the end of each game frame on the game's presenting thread: what the replay side spent or waited since the last frame. "game waited for the replay
// worker" is the game's submit blocked on a full job queue (vka_worker.c push: the replay is a frame behind and still recording); "replay recording" the worker's time in
// submissions; "replay waited for the encoder" the replay thread blocked on the command encoder's ring (vka_enc.c); "cache save" the saver thread's time writing the
// pipeline cache (off the frame path since 2026-11-03, listed to rule it out); "waited for prewarm" the frame path waiting for a prewarm thread that was making the same
// pipeline; "pool placement" the time memory pools took to become placed Vulkan memory on any thread (vka_mem.c; the work only, not the wait for another placement),
// "give-back" the time finalized pools took to become anonymous memory again (with the wait for the GPU to be done with them), and "the pool table's lock waited for"
// the lookups that waited for the segment table meanwhile, on the replay thread and on the others (the game's NVN calls). mtl_gpu_extra, when the line is printed (8 frames later): the GPU's span against its busy time (vka_exec.c): a span far above the busy time is GPU time spent
// waiting for the recording, i.e. a CPU stall on the replay thread, not GPU work
void vka_worker_waits(uint64_t *room_ns, uint64_t *sub_ns); uint64_t vka_enc_waits(void); uint64_t vka_worker_sub_cpu(void);
void vka_mem_waits(uint64_t *place_ns, uint64_t *place_bytes, uint64_t *place_n, uint64_t *give_ns, uint64_t *wait_rec_ns, uint64_t *wait_other_ns);
void vka_tex_new_stats(uint64_t *n, uint64_t *ns);   // vka_tex.c: new images and the time they took on the replay thread (with their first content), for "new images" below
// The busiest threads of a long frame. A sampler thread (dm-lfthreads) reads every thread's run time (/proc/self/task/<tid>/schedstat, ns; else stat's utime + stime in
// clock ticks) every DM_LONGFRAME_THREADS ms (250; 0 = off, restart) into a ring. A frame of at least 100 ms posts a request at its end; the sampler takes a fresh reading
// and names the 3 threads that ran most since the newest reading older than the frame's start (the window is the frame plus at most one period, and the moment the sampler
// took it). The line is printed 8 frames later (mtl_gpu_extra), by when the answer is in; the presenting thread never scans /proc itself. Names are /proc's comm: the guest
// threads carry "<handle> <guest name>" (hle_thread.c), the replay's "vk-…". A loading hitch whose own thread is idle then says who ran: the game's loader, a vk- thread, nobody
enum { TS_MAX = 192, TS_RING = 16, TS_REQ = 16 };
typedef struct { uint64_t t; int n; struct { int tid; int cpu; uint64_t ns; } e[TS_MAX]; } tsnap;   // (cpu: the core it last ran on, DM_VK_CPU_LOG only, else -1)
static void adpf_guests(const tsnap *base, const tsnap *now);   // the game's busy threads into the ADPF session (above)
static int cpu_log_on(void) { return VKA_ENV("DM_VK_CPU_LOG", 0) > 0; }
static void cpu_map(const tsnap *prev, const tsnap *now);   // DM_VK_CPU_LOG (below)
static tsnap g_ts[TS_RING]; static unsigned g_tsn;
static struct { uint64_t f, since; int state; char s[220]; } g_tsq[TS_REQ];   // state 1 = asked, 2 = answered (under g_tsmu)
static pthread_mutex_t g_tsmu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_tscv = PTHREAD_COND_INITIALIZER;
static uint64_t ts_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static int ts_read(tsnap *s) {
    DIR *d = opendir("/proc/self/task"); if (!d) return 0;
    static long hz; if (!hz) { hz = sysconf(_SC_CLK_TCK); if (hz <= 0) hz = 100; }
    struct dirent *de; s->n = 0; s->t = ts_now(); char path[64], b[512];
    int want_cpu = cpu_log_on();
    while ((de = readdir(d)) && s->n < TS_MAX) {
        int tid = atoi(de->d_name); if (tid <= 0) continue;
        uint64_t ns = 0; int ok = 0;
        snprintf(path, sizeof path, "/proc/self/task/%d/schedstat", tid);
        FILE *f = fopen(path, "re");
        if (f) { unsigned long long r; ok = fscanf(f, "%llu", &r) == 1; fclose(f); ns = ok ? r : 0; }
        if (!ok) {
            snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
            if ((f = fopen(path, "re"))) {
                size_t k = fread(b, 1, sizeof b - 1, f); fclose(f); b[k] = 0;
                char *q = strrchr(b, ')'); unsigned long long ut, st;
                if (q && sscanf(q + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &st) == 2) { ns = (ut + st) * (1000000000ull / (uint64_t)hz); ok = 1; }
            }
        }
        int cpu = -1;
        if (ok && want_cpu) {   // stat's field 39, the core it last ran on (the 37th after the ')' that ends comm)
            snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
            if ((f = fopen(path, "re"))) {
                size_t k = fread(b, 1, sizeof b - 1, f); fclose(f); b[k] = 0;
                char *q = strrchr(b, ')'); int fld = 2;
                for (; q && *q; q++) if (*q == ' ' && ++fld == 39) { cpu = atoi(q + 1); break; }
            }
        }
        if (ok) { s->e[s->n].tid = tid; s->e[s->n].cpu = cpu; s->e[s->n].ns = ns; s->n++; }
    }
    closedir(d);
    return s->n;
}
static int ts_period_ms(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_LONGFRAME_THREADS"); v = e ? atoi(e) : 250; if (v < 0) v = 0; } return v; }
static void ts_busiest(const tsnap *base, const tsnap *now, char *out, size_t n) {   // "busiest threads over <ms>: '<name>' <ms>, …" between two readings
    struct { int tid; uint64_t d; } top[3] = {{0}};
    for (int i = 0; i < now->n; i++) {
        uint64_t prev = 0; for (int j = 0; j < base->n; j++) if (base->e[j].tid == now->e[i].tid) { prev = base->e[j].ns; break; }   // a thread born since: all of its time
        uint64_t d = now->e[i].ns > prev ? now->e[i].ns - prev : 0;
        for (int k = 0; k < 3; k++) if (d > top[k].d) { for (int m = 2; m > k; m--) top[m] = top[m - 1]; top[k].tid = now->e[i].tid; top[k].d = d; break; }
    }
    size_t o = (size_t)snprintf(out, n, "busiest threads over %.0f ms:", (now->t - base->t) / 1e6);
    for (int k = 0; k < 3 && top[k].d && o < n; k++) {
        char path[64], nm[32] = "?"; snprintf(path, sizeof path, "/proc/self/task/%d/comm", top[k].tid);
        FILE *f = fopen(path, "re"); if (f) { if (fgets(nm, sizeof nm, f)) nm[strcspn(nm, "\n")] = 0; fclose(f); }
        o += (size_t)snprintf(out + o, n - o, "%s '%s' %.0f", k ? "," : "", nm, top[k].d / 1e6);
    }
}
static void *ts_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "dm-lfthreads");
    tsnap *tmp = malloc(sizeof *tmp), *base = malloc(sizeof *base);
    if (!tmp || !base) {
        free(tmp);
        free(base);
        return NULL;
    }
    uint64_t next = 0;
    pthread_mutex_lock(&g_tsmu);
    for (;;) {
        int q = -1; for (int i = 0; i < TS_REQ; i++) if (g_tsq[i].state == 1) { q = i; break; }
        uint64_t now = ts_now();
        if (q < 0 && now < next) {   // nothing asked and not yet time for a reading: wait for either
            uint64_t dl = next - now; struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += (time_t)(dl / 1000000000ull); ts.tv_nsec += (long)(dl % 1000000000ull); if (ts.tv_nsec >= 1000000000l) { ts.tv_sec++; ts.tv_nsec -= 1000000000l; }
            pthread_cond_timedwait(&g_tscv, &g_tsmu, &ts); continue;
        }
        uint64_t since = q >= 0 ? g_tsq[q].since : 0, fq = q >= 0 ? g_tsq[q].f : 0;
        pthread_mutex_unlock(&g_tsmu);
        int ok = ts_read(tmp);
        pthread_mutex_lock(&g_tsmu);
        if (q >= 0) {
            int got = 0;
            for (unsigned k = 0; k < TS_RING && k < g_tsn; k++) { const tsnap *s = &g_ts[(g_tsn - 1 - k) % TS_RING]; if (s->t <= since) { *base = *s; got = 1; break; } }
            g_tsq[q].s[0] = 0;
            char b[220] = "";
            if (got && ok) { pthread_mutex_unlock(&g_tsmu); ts_busiest(base, tmp, b, sizeof b); pthread_mutex_lock(&g_tsmu); }
            if (g_tsq[q].f == fq && g_tsq[q].state == 1) { memcpy(g_tsq[q].s, b, sizeof b); g_tsq[q].state = 2; }   // (else a newer frame took the slot meanwhile: asked again)
        }
        if (ok && g_tsn && cpu_log_on()) { const tsnap *pv = &g_ts[(g_tsn - 1) % TS_RING]; pthread_mutex_unlock(&g_tsmu); cpu_map(pv, tmp); pthread_mutex_lock(&g_tsmu); }
        if (ok) { g_ts[g_tsn++ % TS_RING] = *tmp; next = ts_now() + (uint64_t)ts_period_ms() * 1000000ull;
                  if (g_tsn > 8 && g_tsn % 8 == 0) { *base = g_ts[(g_tsn - 9) % TS_RING]; pthread_mutex_unlock(&g_tsmu); adpf_guests(base, tmp); pthread_mutex_lock(&g_tsmu); } }
    }
    return NULL;
}
// DM_VK_GUEST_UCLAMP=<0..1024> (live; default 384 for Echoes of Wisdom on PowerVR, else 0): the game's busy threads (the ones DM_VK_ADPF_GUESTS takes) get this util clamp
// minimum (sched_setattr, SCHED_FLAG_UTIL_CLAMP_MIN, policy and nice kept, as droidnative's DM_VK_UCLAMP_MIN) and stay out of the ADPF session, whose power HAL sets its
// threads' clamp itself on every report. Echoes in the desert town on the Pixel 10 Pro XL (2026-12-07): its 60 fps blocks ran the middle cores at 2.1-2.2 GHz, its 50 fps
// blocks at 1.1 (prime 0.9 of 3.78), GPU p90 14-15 ms either way; the ADPF session's reports never raised them (DM_VK_ADPF_SPAN 40/50, 2026-11-15/18). 384 of 1024 asks
// a middle core for about the 60 fps blocks' clock without pulling the threads onto the one prime core. Threads under 2 % of the window, and all on 0, get 0 back
enum { UC_MAX = 48 };
static int32_t g_uc_tid[UC_MAX]; static int g_uc_n, g_uc_val;
static int uc_set(int32_t tid, int v) {
    struct { uint32_t size, policy; uint64_t flags; int32_t nice; uint32_t prio; uint64_t runtime, deadline, period; uint32_t util_min, util_max; } a;   // uapi sched_attr VER1
    memset(&a, 0, sizeof a); a.size = sizeof a; a.flags = 0x08 | 0x10 | 0x20;   // SCHED_FLAG_KEEP_POLICY | SCHED_FLAG_KEEP_PARAMS | SCHED_FLAG_UTIL_CLAMP_MIN
    errno = 0; int nv = getpriority(PRIO_PROCESS, (id_t)tid); a.nice = errno ? 0 : nv;   // (the permission check compares the nice given with the thread's)
    a.util_min = (uint32_t)v; a.util_max = 1024;
    return syscall(SYS_sched_setattr, tid, &a, 0) ? errno : 0;
}
static int guest_uclamp_val(void) {
    int v = VKA_ENV("DM_VK_GUEST_UCLAMP", DM_GAME_PROGRAM_ID == UINT64_C(0x01008CF01BAAC000) && V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY ? 384 : 0);
    return v < 0 ? 0 : v > 1024 ? 1024 : v;
}
static void guest_uclamp(const tsnap *base, const tsnap *now) {
    int v = guest_uclamp_val(); uint64_t win = now->t > base->t ? now->t - base->t : 0;
    if (!win) return;
    static int refused;
    if (refused) return;
    int n = 0;
    for (int k = 0; k < g_uc_n; k++) {   // the clamped ones that idled (or all, on a change): back to 0
        uint64_t d = 0;
        for (int i = 0; i < now->n; i++) if (now->e[i].tid == g_uc_tid[k]) { uint64_t prev = 0; for (int j = 0; j < base->n; j++) if (base->e[j].tid == g_uc_tid[k]) { prev = base->e[j].ns; break; }
            d = now->e[i].ns > prev ? now->e[i].ns - prev : 0; }
        if (v && v == g_uc_val && d * 50 >= win) { g_uc_tid[n++] = g_uc_tid[k]; continue; }
        uc_set(g_uc_tid[k], 0);   // (an exited one fails: nothing to give back)
    }
    if (g_uc_n && (!v || v != g_uc_val)) VLOG("guest threads: util clamp minimum %d -> %d (DM_VK_GUEST_UCLAMP)", g_uc_val, v);
    g_uc_n = n; g_uc_val = v;
    if (!v) return;
    int pct = VKA_ENV("DM_VK_ADPF_GUEST_PCT", V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY ? 4 : 10); if (pct < 1) pct = 1;
    for (int i = 0; i < now->n && g_uc_n < UC_MAX; i++) {
        int32_t t = (int32_t)now->e[i].tid; int k = 0; while (k < g_uc_n && g_uc_tid[k] != t) k++;
        if (k < g_uc_n) continue;
        uint64_t prev = 0; for (int j = 0; j < base->n; j++) if (base->e[j].tid == t) { prev = base->e[j].ns; break; }
        uint64_t d = now->e[i].ns > prev ? now->e[i].ns - prev : 0;
        if (d * 100 < win * (uint64_t)pct) continue;
        char path[64], nm[32] = ""; snprintf(path, sizeof path, "/proc/self/task/%d/comm", t);
        FILE *f = fopen(path, "re"); if (f) { if (fgets(nm, sizeof nm, f)) nm[strcspn(nm, "\n")] = 0; fclose(f); }
        if (strncmp(nm, "0x", 2)) continue;   // the game's threads only
        int r = uc_set(t, v);
        if (r) { refused = 1; VRED("guest threads: util clamp minimum %d for '%s' refused (errno %d): none set, the ADPF session takes them again (DM_VK_GUEST_UCLAMP)", v, nm, r); g_uc_val = 0; return; }
        g_uc_tid[g_uc_n++] = t;
        VLOG("guest threads: '%s' (%.0f %% of the last %.1f s) util clamp minimum %d, outside the ADPF session (DM_VK_GUEST_UCLAMP)", nm, 100.0 * d / win, win / 1e9, v);
    }
}
// DM_VK_CPU_LOG=1 (live, default 0; Ocarina CPU map 2026-12-09): every 5 s one silent line of where the process's CPU time went, from the sampler's readings above (every
// DM_LONGFRAME_THREADS ms) and nothing on the game's threads: the 10 threads that ran most (ms a second, and the share on the little cores), the vk-submit thread among them
// (the driver's vkQueueSubmit, 18 ms a frame of wall time in Ocarina: is it on a core or waiting?), and each core's ms a second split into ours (vk-*), the game's main
// thread (0x1001), the game's other threads (0x…) and the rest. A thread's time between two readings is put on the core it was on at the second one (an estimate of
// the scheduler's placement, good over 20 readings). "little" = cores below 75 % of the top clock, as nxlaunch.c's placement keeps the game and vk- threads off them
enum { CM_T = 192 };
static void cpu_map(const tsnap *prev, const tsnap *now) {
    static struct { int tid, cls; uint64_t ns, little; } th[CM_T]; static int nth; static double core[8][4]; static uint64_t t0; static int little = -1, nlittle;
    if (little < 0) {   // the little cores' mask, from cpuinfo_max_freq as nxlaunch.c reads it
        long k[8] = {0}, top = 0; little = 0;
        for (int c = 0; c < 8; c++) { char p[96]; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c); FILE *f = fopen(p, "re"); if (f) { if (fscanf(f, "%ld", &k[c]) != 1) k[c] = 0; fclose(f); } if (k[c] > top) top = k[c]; }
        for (int c = 0; c < 8; c++) if (k[c] > 0 && k[c] * 4 < top * 3) { little |= 1 << c; nlittle++; }
    }
    if (!t0) t0 = prev->t;
    for (int i = 0; i < now->n; i++) {
        uint64_t pv = 0; int seen = 0; for (int j = 0; j < prev->n; j++) if (prev->e[j].tid == now->e[i].tid) { pv = prev->e[j].ns; seen = 1; break; }
        if (!seen || now->e[i].ns <= pv) continue;
        uint64_t d = now->e[i].ns - pv; int c = now->e[i].cpu, tid = now->e[i].tid;
        int k = 0; while (k < nth && th[k].tid != tid) k++;
        if (k == nth) {   // a thread new to this window: its class from its name, read once
            if (nth == CM_T) continue;
            char p[64], nm[32] = ""; snprintf(p, sizeof p, "/proc/self/task/%d/comm", tid); FILE *f = fopen(p, "re"); if (f) { if (fgets(nm, sizeof nm, f)) nm[strcspn(nm, "\n")] = 0; fclose(f); }
            th[nth].tid = tid; th[nth].cls = !strncmp(nm, "vk-", 3) ? 0 : !strncmp(nm, "0x1001", 6) ? 1 : !strncmp(nm, "0x", 2) ? 2 : 3; th[nth].ns = th[nth].little = 0; nth++;
        }
        th[k].ns += d; if (c >= 0 && c < 8 && (little >> c & 1)) th[k].little += d;
        if (c >= 0 && c < 8) core[c][th[k].cls] += (double)d;
    }
    double s = (now->t - t0) / 1e9;
    if (s < 5.0) return;
    char b[1400]; size_t o = (size_t)snprintf(b, sizeof b, "cpu map over %.1f s (DM_VK_CPU_LOG), ms a second; busiest threads:", s);
    for (int r = 0; r < 10 && o < sizeof b; r++) {   // the 10 busiest, each taken out once named
        int m = -1; for (int k = 0; k < nth; k++) if (th[k].ns && (m < 0 || th[k].ns > th[m].ns)) m = k;
        if (m < 0) break;
        char p[64], nm[32] = "?"; snprintf(p, sizeof p, "/proc/self/task/%d/comm", th[m].tid); FILE *f = fopen(p, "re"); if (f) { if (fgets(nm, sizeof nm, f)) nm[strcspn(nm, "\n")] = 0; fclose(f); }
        o += (size_t)snprintf(b + o, sizeof b - o, "%s '%s' %.0f (little %.0f %%)", r ? "," : "", nm, th[m].ns / 1e6 / s, 100.0 * th[m].little / th[m].ns);
        th[m].ns = 0;
    }
    if (o < sizeof b) o += (size_t)snprintf(b + o, sizeof b - o, "; cores (ours / game main / game other / rest)%s:", nlittle ? ", little marked *" : "");
    for (int c = 0; c < 8 && o < sizeof b; c++)
        o += (size_t)snprintf(b + o, sizeof b - o, " %d%s %.0f/%.0f/%.0f/%.0f", c, little >> c & 1 ? "*" : "", core[c][0] / 1e6 / s, core[c][1] / 1e6 / s, core[c][2] / 1e6 / s, core[c][3] / 1e6 / s);
    VLOG("%s", b);
    nth = 0; memset(core, 0, sizeof core); t0 = now->t;
}
static void adpf_guests(const tsnap *base, const tsnap *now) {
    guest_uclamp(base, now);
    if (!VKA_ENV("DM_VK_ADPF_GUESTS", 1) || !avail() || now->t <= base->t) return;
    int ucl = g_uc_val > 0;   // clamped game threads stay out of the session: its power HAL would set their clamp on every report
    uint64_t win = now->t - base->t;
    // The game's threads that ran under 2 % of the window leave again: Donkey Kong Bananza's loaders (al::Init, ARes Loader, Zstd, StageScene) filled the 16 places at the
    // level load and idled from then on (2026-11-12)
    pthread_mutex_lock(&g_mu);
    int n = 0, gone = 0;
    for (int k = 0; k < g_nt; k++) {
        uint64_t d = 0; int seen = 0;
        for (int i = 0; i < now->n && !seen; i++) if (now->e[i].tid == g_tid[k]) { seen = 1; uint64_t prev = 0;
            for (int j = 0; j < base->n; j++) if (base->e[j].tid == g_tid[k]) { prev = base->e[j].ns; break; }
            d = now->e[i].ns > prev ? now->e[i].ns - prev : 0; }
        if (g_guest[k] && (d * 50 < win || ucl)) { gone++; continue; }   // (an exited one, unseen, goes too)
        g_tid[n] = g_tid[k]; g_guest[n++] = g_guest[k];
    }
    if (gone) { g_nt = n; g_dirty = 1; session_update(); }
    pthread_mutex_unlock(&g_mu);
    if (gone) VLOG("ADPF: %d of the game's threads %s leave the session, now %d threads", gone, ucl ? "(util clamp, DM_VK_GUEST_UCLAMP)" : "idle", n);
    for (int i = 0; i < now->n && !ucl; i++) {
        uint64_t prev = 0; for (int j = 0; j < base->n; j++) if (base->e[j].tid == now->e[i].tid) { prev = base->e[j].ns; break; }
        uint64_t d = now->e[i].ns > prev ? now->e[i].ns - prev : 0;
        // DM_VK_ADPF_GUEST_PCT=<n> (live; default 10, 4 on PowerVR): the share of the window a game thread must run to join. Donkey Kong Bananza's heavy area on the Pixel 10 Pro
        // XL (Perfetto, 2026-11-16): its five GameUpdate job threads ran 8-9 % each and its ExecuteD threads ~4.5 %, so none joined; the main thread waited on them over 3,000 times a
        // second, they waited ~12 % for a core, and the cores averaged 1.7 of 3.05 GHz
        int pct = VKA_ENV("DM_VK_ADPF_GUEST_PCT", V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY ? 4 : 10); if (pct < 1) pct = 1;
        if (d * 100 < win * (uint64_t)pct) continue;
        char path[64], nm[32] = ""; snprintf(path, sizeof path, "/proc/self/task/%d/comm", now->e[i].tid);
        FILE *f = fopen(path, "re"); if (f) { if (fgets(nm, sizeof nm, f)) nm[strcspn(nm, "\n")] = 0; fclose(f); }
        if (strncmp(nm, "0x", 2)) continue;   // the game's threads only (the replay's own join through vka_perf_thread)
        int32_t t = (int32_t)now->e[i].tid; int added = 0, nt;
        pthread_mutex_lock(&g_mu);
        int k = 0; while (k < g_nt && g_tid[k] != t) k++;
        if (!g_guests_off && k == g_nt && g_nt < MAXT) { g_guest[g_nt] = 1; g_tid[g_nt++] = t; g_dirty = 1; added = 1; session_update(); added = !g_guests_off; }
        nt = g_nt;
        pthread_mutex_unlock(&g_mu);
        if (added) VLOG("ADPF: the game's thread '%s' (%.0f %% of the last %.1f s) joins the session, now %d threads (DM_VK_ADPF_GUESTS)", nm, 100.0 * d / win, win / 1e9, nt);
    }
}
void mtl_frame_extra(uint64_t f, char *out, size_t n) {
    static uint64_t proom, psub, penc, psave, ppw, ppl, pplb, ppln, pgv, pwr, pwo, pt, psc, pnn, pnns; static int init;
    uint64_t nn = 0, nns = 0; vka_tex_new_stats(&nn, &nns);
    uint64_t room = 0, sub = 0, enc = vka_enc_waits(), save = 0, pw = 0, pl = 0, plb = 0, pln = 0, gv = 0, wr = 0, wo = 0, t = ts_now(), sc = vka_worker_sub_cpu(); vka_worker_waits(&room, &sub); vka_pso_waits(&save, &pw);
    vka_mem_waits(&pl, &plb, &pln, &gv, &wr, &wo);
    static int ts_on = -1; if (ts_on < 0) { ts_on = ts_period_ms() > 0; if (ts_on) { pthread_t th; if (pthread_create(&th, NULL, ts_main, NULL)) ts_on = 0; else pthread_detach(th); } }
    if (init && n) {
        snprintf(out, n, "game waited for the replay worker %.1f, replay recording %.1f (its CPU %.1f), replay waited for the encoder %.1f, cache save %.1f, waited for prewarm %.1f; "
                         "pool placement %.1f ms (%llu pools, %.1f MB), give-back %.1f ms, the pool table's lock waited for: replay %.1f, others %.1f; new images %llu, %.1f ms with their first content",
                 (room - proom) / 1e6, (sub - psub) / 1e6, (sc - psc) / 1e6, (enc - penc) / 1e6, (save - psave) / 1e6, (pw - ppw) / 1e6,
                 (pl - ppl) / 1e6, (unsigned long long)(pln - ppln), (plb - pplb) / 1048576.0, (gv - pgv) / 1e6, (wr - pwr) / 1e6, (wo - pwo) / 1e6,
                 (unsigned long long)(nn - pnn), (nns - pnns) / 1e6);
        if (ts_on && t - pt >= 100000000ull) {   // a long frame: the sampler names its busiest threads (read back at print time, mtl_gpu_extra)
            pthread_mutex_lock(&g_tsmu);
            int q = (int)(f % TS_REQ); g_tsq[q].f = f; g_tsq[q].since = pt; g_tsq[q].state = 1; g_tsq[q].s[0] = 0;
            pthread_cond_signal(&g_tscv);
            pthread_mutex_unlock(&g_tsmu);
        }
    } else if (n) out[0] = 0;
    proom = room; psub = sub; penc = enc; psave = save; ppw = pw; ppl = pl; pplb = plb; ppln = pln; pgv = gv; pwr = wr; pwo = wo; pt = t; psc = sc; pnn = nn; pnns = nns; init = 1;
}
void mtl_gpu_extra(uint64_t f, char *out, size_t n) {
    double s = vka_gpu_span_ms(f), b = mtl_gpu_ms(f);
    if (!n) return;
    size_t o = 0; out[0] = 0;
    if (s >= 0 && b >= 0) o = (size_t)snprintf(out, n, " (busy; span %.1f ms, %.1f waiting for the recording)", s, s > b ? s - b : 0.0);
    pthread_mutex_lock(&g_tsmu);
    int q = (int)(f % TS_REQ);
    if (g_tsq[q].f == f && g_tsq[q].state == 2 && g_tsq[q].s[0] && o < n) snprintf(out + o, n - o, "; %s", g_tsq[q].s);
    else if (g_tsq[q].f == f && g_tsq[q].state == 1 && o < n) snprintf(out + o, n - o, "; busiest threads: not read yet");
    pthread_mutex_unlock(&g_tsmu);
}
#endif
