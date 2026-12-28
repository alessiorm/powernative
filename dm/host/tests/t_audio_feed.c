// The Android output path of hle_audio.c on Linux (stubbed AAudio): a six-channel AudioOut played through the stereo device callback, and the feeder ring that keeps a game with
// a shallow queue (3 blocks of 256 frames) from underrunning a 960-frame burst (Octopath Traveler 0). The "game" is a thread that gives each released block back at once.
#include <stdbool.h>
#include "../hle.h"
// the take-overs' trampolines are arm64 assembly and a section table: on Linux they are plain functions nothing calls
#undef HLE_FORCE
#undef HLE_FORCE_BIG
#define HLE_FORCE(mangled, why, ret, cname, ...) static ret cname(__VA_ARGS__) __attribute__((unused)); static ret cname(__VA_ARGS__)
#define HLE_FORCE_BIG HLE_FORCE
plat_sem_t *plat_sem_create(long v) { (void)v; return NULL; }   // the release notify and host outputs, not reached
void plat_sem_signal(plat_sem_t *s) { (void)s; }
int plat_sem_wait_ns(plat_sem_t *s, int64_t ns) { (void)s; (void)ns; return -1; }
void plat_sem_destroy(plat_sem_t *s) { (void)s; }
void *dm_bigstack_caller(void *ra) { return ra; }
#include "../hle_audio.c"
#include <assert.h>
#include <time.h>
__thread _Atomic int dm_host_work;
uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }
void *objmap_get(const void *k) { (void)k; return NULL; }
void objmap_put(const void *k, void *v) { (void)k; (void)v; }
void *objmap_del(const void *k) { (void)k; return NULL; }
static int release_signals;
void hle_signal_system_event(void *g) { (void)g; release_signals++; }
int hle_signal_bound_system_event(void *g) { hle_signal_system_event(g); return 1; }
void hle_bind_system_event(void *g, int ac) { (void)g; (void)ac; }
module_t *module_of(const void *p) { (void)p; return NULL; }
int dm_guest_as_contains(uintptr_t a) { (void)a; return 0; }
void dm_host_helper_qos(plat_qos_t q) { (void)q; }

// the NDK's calls the stream's open and close reach; no test starts a stream
aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder **b) { (void)b; return -1; }
const char *AAudio_convertResultToText(aaudio_result_t r) { (void)r; return "stub"; }
const char *AAudio_convertStreamStateToText(aaudio_stream_state_t s) { (void)s; return "stub"; }
void AAudioStreamBuilder_setDirection(AAudioStreamBuilder *b, int v) { (void)b; (void)v; }
void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder *b, int v) { (void)b; (void)v; }
void AAudioStreamBuilder_setSharingMode(AAudioStreamBuilder *b, int v) { (void)b; (void)v; }
void AAudioStreamBuilder_setFormat(AAudioStreamBuilder *b, int v) { (void)b; (void)v; }
void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder *b, int v) { (void)b; (void)v; }
void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder *b, int v) { (void)b; (void)v; }
void AAudioStreamBuilder_setUsage(AAudioStreamBuilder *b, int v) { (void)b; (void)v; }
void AAudioStreamBuilder_setContentType(AAudioStreamBuilder *b, int v) { (void)b; (void)v; }
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *b, AAudioStream_dataCallback f, void *c) { (void)b; (void)f; (void)c; }
void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder *b, AAudioStream_errorCallback f, void *c) { (void)b; (void)f; (void)c; }
aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *b, AAudioStream **s) { (void)b; (void)s; return -1; }
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *b) { (void)b; return 0; }
aaudio_result_t AAudioStream_close(AAudioStream *s) { (void)s; return 0; }
aaudio_result_t AAudioStream_requestStart(AAudioStream *s) { (void)s; return 0; }
aaudio_result_t AAudioStream_requestStop(AAudioStream *s) { (void)s; return 0; }
int32_t AAudioStream_getBufferCapacityInFrames(AAudioStream *s) { (void)s; return 0; }
int32_t AAudioStream_getDeviceId(AAudioStream *s) { (void)s; return 0; }
static int xruns;
int32_t AAudioStream_getXRunCount(AAudioStream *s) { (void)s; return xruns; }
int32_t AAudioStream_getFramesPerBurst(AAudioStream *s) { (void)s; return 0; }
int32_t AAudioStream_getPerformanceMode(AAudioStream *s) { (void)s; return 0; }
int32_t AAudioStream_getSampleRate(AAudioStream *s) { (void)s; return 0; }
int32_t AAudioStream_getSharingMode(AAudioStream *s) { (void)s; return 0; }
aaudio_stream_state_t AAudioStream_getState(AAudioStream *s) { (void)s; return 0; }
aaudio_result_t AAudioStream_setBufferSizeInFrames(AAudioStream *s, int32_t n) { (void)s; return n; }
aaudio_result_t AAudioStream_waitForStateChange(AAudioStream *s, aaudio_stream_state_t i, aaudio_stream_state_t *o, int64_t t) { (void)s; (void)i; (void)o; (void)t; return -1; }

enum { NB = 3, BF = 256, BURST = 960 };
static int16_t pcm[NB][BF * 6];
static gbuf blk[NB];
static aout A; static struct aa_out O;
static _Atomic int game_run;
static void *game(void *p) {   // as the game's audio thread: a released block goes straight back to the pending queue
    (void)p;
    while (atomic_load(&game_run)) {
        uint32_t rh = atomic_load(&A.rel_head), rt = atomic_load(&A.rel_tail);
        if (rh == rt) { usleep(200); continue; }
        gbuf *b = A.rel[rh & (RELMAX - 1)]; atomic_store(&A.rel_head, rh + 1);
        uint32_t qt = atomic_load(&A.q_tail); A.q[qt & (QMAX - 1)] = b; atomic_store(&A.q_tail, qt + 1);
    }
    return NULL;
}
static void setup(uint32_t target) {   // target: the frames the ring holds, 0 for no ring
    memset(&A, 0, sizeof A); memset(&O, 0, sizeof O);
    A.ch = 6; atomic_init(&A.state, STATE_STARTED); atomic_init(&A.vol, 0x3f800000u);
    for (int i = 0; i < NB; i++) {
        for (int f = 0; f < BF; f++) { int16_t *s = pcm[i] + f * 6; memset(s, 0, 12); s[0] = 10000; s[2] = 10000; }   // front left and center: left 10000 + 7070, right 7070
        blk[i] = (gbuf){pcm[i], sizeof pcm[i], sizeof pcm[i]}; A.q[i] = &blk[i];
    }
    atomic_init(&A.q_tail, NB);
    O.a = &A; O.ch = 2; O.rate = RATE; atomic_init(&O.lost, 0);
    if (target) { O.ring = malloc((size_t)FEED_RING * 4); O.target = target; }
}
static unsigned run(uint32_t target, int burst, int *bad_samples) {   // every 20 ms the device takes BURST frames, in callbacks of at most burst frames, one right after the other
    setup(target); atomic_store(&game_run, 1); pthread_t g; pthread_create(&g, NULL, game, NULL);
    aa_feed_start(&O);
    int16_t out[BURST * 2]; *bad_samples = 0;
    for (int c = 0; c < 25; c++) {
        memset(out, 0x55, sizeof out);
        for (int f = 0; f < BURST; f += burst) aa_render(NULL, &O, out + f * 2, BURST - f < burst ? BURST - f : burst);
        if (c) for (int f = 0; f < BURST; f++) if (out[f * 2] != 10000 + 7070 || out[f * 2 + 1] != 7070) (*bad_samples)++;
        usleep(20000);
    }
    aa_feed_stop(&O); atomic_store(&game_run, 0); pthread_join(g, NULL); free(O.ring);
    return (unsigned)atomic_load(&A.under_n);
}
static int preparing;
int guest_clock_preparing(void) { return preparing; }
int main(void) {
    struct aa_out probe = {.ch = 2};
    int16_t wave[] = {20000, -20000, 20001, -20001};
    int16_t zero[4] = {0};
    pcm_check(&probe, wave, 2, 0);
    pcm_check(&probe, wave, 2, 0);
    assert(probe.pcm.repeats == 1 && probe.pcm.edges == 2 && !probe.pcm.jumps && !probe.pcm.inside);
    pcm_check(&probe, zero, 2, 0);
    pcm_check(&probe, zero, 2, 0);
    assert(probe.pcm.jumps == 2 && probe.pcm.silent == 2 && probe.pcm.repeats == 1);
    pcm_check(&probe, zero, 2, 1);
    pcm_check(&probe, wave, 2, 0);
    pcm_check(&probe, wave, INT32_MAX, 0);
    assert(probe.pcm.jumps == 2 && probe.pcm.excluded == 2 && !probe.previous);

    setup(0);
    audio_report report;
    A.au = &O;
    O.s = (AAudioStream *)&O;
    xruns = 3; A.st_pending = 1;
    assert(stats_take(&A, &report) && report.xruns == 3 && !report.stats.underruns);
    xruns = 5; A.st_pending = 1;
    assert(stats_take(&A, &report) && report.xruns == 2);
    xruns = 1; A.st_pending = 1;
    assert(stats_take(&A, &report) && report.xruns == 1);
    O.s = NULL; A.st_pending = 1;
    assert(stats_take(&A, &report) && report.xruns == -1);
    A.au = NULL;
    int16_t hold[BURST * 2];
    memset(hold, 0x55, sizeof hold);
    preparing = 1;
    aa_render(NULL, &O, hold, BURST);
    for (int i = 0; i < BURST * 2; i++) assert(!hold[i]);
    assert(A.cb_n == 1 && A.st_held == 1 && !A.st_calls && !A.under_n && !A.q_head && !A.rel_tail);
    preparing = 0;
    aa_render(NULL, &O, hold, 1);
    assert(hold[0] == 17070 && hold[1] == 7070 && !A.under_n);

    // one callback, no ring: a 6-channel block reaches the stereo device whole and in order (the frame stride is the guest's 12 bytes, the device's 4), the rest is silence
    setup(0); int16_t out[BURST * 2]; memset(out, 0x55, sizeof out);
    aa_render(NULL, &O, out, BURST);
    for (int f = 0; f < NB * BF; f++) assert(out[f * 2] == 10000 + 7070 && out[f * 2 + 1] == 7070);
    for (int f = NB * BF; f < BURST; f++) assert(out[f * 2] == 0 && out[f * 2 + 1] == 0);
    assert(atomic_load(&A.under_n) >= 1 && atomic_load(&A.under_b) == (BURST - NB * BF) * 12);   // the shortfall in the guest's 6-channel bytes (one underrun per 128-frame pull that found the queue empty)
    assert(atomic_load(&A.rel_tail) == NB);
    pthread_mutex_init(&A.m, NULL);
    A.event = &A;
    assert(au_pop_released(&A, 1) == &blk[0] && release_signals == 1);
    assert(au_pop_released(&A, 0) == &blk[1] && release_signals == 1);
    assert(au_pop_released(&A, 1) == &blk[2] && release_signals == 1);
    pthread_mutex_destroy(&A.m);
    char names[0x100];
    const int32_t stereo[] = {OS_FLOAT, 2, RATE};
    const int32_t wrong_rate[] = {OS_FLOAT, 2, 44100};
    assert(h_os_List(names, 1) == 1 && !strcmp(names, "AudioVirtualOutput"));
    assert(h_os_FmtSupported(names, stereo) == RES_OK && h_os_FmtSupported(names, wrong_rate) != RES_OK);
    // the ring a stream gets: 1200 frames for the Thor's 960-frame burst; none for a low-latency stream or the audio renderer's own output; a mixer period and 5 ms for a slow stream with a short burst
    assert(aa_feed_target(-1, 0, 0, 960, RATE) == 1200 && aa_feed_target(-1, 0, 1, 480, RATE) == 720 && aa_feed_target(-1, 0, 0, 882, 44100) == 1200);
    assert(aa_feed_target(-1, 0, 1, 192, RATE) == 0 && aa_feed_target(-1, 1, 0, 960, RATE) == 0 && aa_feed_target(-1, 1, 0, 384, RATE) == 0);
    assert(aa_feed_target(-1, 0, 0, 384, RATE) == 1152 + 240);
    assert(aa_feed_target(0, 0, 0, 960, RATE) == 0 && aa_feed_target(1, 0, 1, 192, RATE) == 432 && aa_feed_target(1, 1, 0, 960, RATE) == 1200);   // DM_AUDIO_FEED
    int bad; unsigned plain = run(0, BURST, &bad), fed = run(aa_feed_target(-1, 0, 0, BURST, RATE), BURST, &bad);
    printf("audio feed: burst of %d frames, %d-frame blocks queued x%d: %u underruns without the ring, %u with it (%d wrong samples)\n", BURST, BF, NB, plain, fed, bad);
    fflush(stdout); assert(plain >= 20);   // a callback comes up short each time: the shallow queue, as in the report
    assert(fed <= 1 && bad == 0);   // the ring is primed before the stream starts; every sample is the downmix
    // a slow stream that calls back for 384 frames at a time (Sparking! ZERO on an iQOO Neo 9): short in every period without the ring, never with it
    unsigned p384 = run(0, 384, &bad), f384 = run(aa_feed_target(-1, 0, 0, 384, RATE), 384, &bad);
    printf("audio feed: %d frames in callbacks of 384: %u underruns without the ring, %u with it (%d wrong samples)\n", BURST, p384, f384, bad);
    fflush(stdout); assert(p384 >= 20 && f384 <= 1 && bad == 0);
    puts("audio feed: six-channel blocks through the stereo path, ring, and underrun accounting passed");
    return 0;
}
