// hle_audio.c unit test (silent sink): release events wake the reader, which drains the buffers in order.
// Expected values are computed directly from the sample rate and block length: 4800 frames / 48 kHz = 100 ms.
#include "../hle_audio.c"
#include <time.h>
#include <sys/mman.h>
__thread _Atomic int dm_host_work;   // defined by the graphics host in a full build
uint64_t g_t0_ns; uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }
static struct { const void *k; void *v; } om[8];
void *objmap_get(const void *k) { for (int i = 0; i < 8; i++) if (om[i].k == k) return om[i].v; return NULL; }
void objmap_put(const void *k, void *v) { for (int i = 0; i < 8; i++) if (!om[i].k) { om[i].k = k; om[i].v = v; return; } }
void *objmap_del(const void *k) { for (int i = 0; i < 8; i++) if (om[i].k == k) { om[i].k = 0; return om[i].v; } return NULL; }
// SDK auto-clear events coalesce concurrent signals. Popping one buffer re-signals
// when more are queued. Count the wakes that actually deliver a buffer to a waiter.
static _Atomic int g_sig;
void hle_signal_system_event(void *g) { (void)g; atomic_store_explicit(&g_sig, 1, memory_order_release); }
int hle_signal_bound_system_event(void *g) { hle_signal_system_event(g); return 1; }
void hle_bind_system_event(void *g, int autoclear) { (void)g; (void)autoclear; }   // the real implementation needs a guest thread + SDK kernel event; use the auto-clear flag above
module_t *module_of(const void *p) { (void)p; return NULL; }   // call sites in the log: no guest modules in the unit test
int dm_guest_as_contains(uintptr_t a) { (void)a; return 0; }   // hle_svc.c: no guest address space in the unit test, so the big-stack take-overs (Start / Stop / CloseAudioOut, hle_bigstack.c) run on the calling host stack
void dm_host_helper_qos(qos_class_t q) { (void)q; }   // hle_thread.c: the helper threads keep the default class in the unit test

// A callback can finish several buffers, and the notifier can combine pending wakes.
// Only inspect the released queue after an event, then take everything it announced.
static int drain_signaled(void *out, gbuf *buffers, int count, int *got, int *seen) {
    int signals = atomic_load_explicit(&g_sig, memory_order_acquire);
    if (signals == *seen) return 1;
    *seen = signals;
    gbuf *r;
    while ((r = h_au_Released(out))) {
        if (*got >= count || r != &buffers[*got]) {
            fprintf(stderr, "unexpected released buffer at index %d of %d\n", *got, count);
            return 0;
        }
        (*got)++;
    }
    return 1;
}

// Exercise the actual device callback, not just a mixing helper. A stereo
// device must hear every channel of a 5.1 guest buffer and release the complete
// six-channel buffers at the same frame count, including a split inside a block.
static int test_surround_output(void) {
    enum { FRAMES = 273, SPLIT = 17 };
    const int16_t expected[8][2] = {
        {10000, 0}, {0, 10000}, {7070, 7070}, {2509, 2509},
        {7070, 0}, {0, 7070}, {32767, 32767}, {-32768, -32768}
    };
    for (int test = 0; test < 8; test++) {
        int16_t in[FRAMES * 6] = {0}, out[FRAMES * 2];
        for (int f = 0; f < FRAMES; f++) for (int ch = 0; ch < 6; ch++)
            in[f * 6 + ch] = test < 6 ? (test == ch ? 10000 : 0) : test == 6 ? 32767 : -32768;
        memset(out, 0xa5, sizeof out);
        gbuf b[2] = {{in, SPLIT * 12, SPLIT * 12}, {in + SPLIT * 6, (FRAMES - SPLIT) * 12, (FRAMES - SPLIT) * 12}};
        aout a = {.ch = 6};
        atomic_init(&a.state, STATE_STARTED); atomic_init(&a.vol, 0x3f800000u);
        a.q[0] = b; a.q[1] = b + 1; atomic_init(&a.q_tail, 2);
        AudioBufferList bl = {.mNumberBuffers = 1, .mBuffers = {{2, sizeof out, out}}};
        au_render(&a, NULL, NULL, 0, FRAMES, &bl);
        for (int f = 0; f < FRAMES; f++) for (int ch = 0; ch < 2; ch++) {
            if (out[f * 2 + ch] != expected[test][ch]) {
                printf("FAIL surround callback: case %d frame %d channel %d expected %d got %d\n", test, f, ch, expected[test][ch], out[f * 2 + ch]); return 1;
            }
        }
        if (atomic_load(&a.q_head) != 2 || atomic_load(&a.rel_tail) != 2 || a.rel[0] != b || a.rel[1] != b + 1 || a.pos || atomic_load(&a.under_n)) {
            puts("FAIL surround callback: guest buffer consumption / release order"); return 1;
        }
    }
    puts("surround callback: all six channels audible, saturation and split-buffer release verified");
    return 0;
}
// The guest AudioOut's front as the SDK fills it (au_info), and its lifetime under a guard like the middleware's: open, play, go to the background, close only if the first word says open,
// make the PCM inaccessible (a consumer left running would fault on it) and come back, 12 times (PR #109). Old pages stay mapped PROT_NONE, so no new buffer lands at a stale address
static int test_output_lifetime(void) {
    enum { CYCLES = 12 };
    uint32_t out[16] = {0}; uint8_t prm[16];
    size_t page = (size_t)getpagesize(), bytes = page * 4;
    void *pcm[CYCLES]; gbuf *buf[CYCLES];
    h_au_InitParam(prm);
    for (int i = 0; i < CYCLES; i++) {
        pcm[i] = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        buf[i] = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (pcm[i] == MAP_FAILED || buf[i] == MAP_FAILED) return 1;
        memset(out, 0, sizeof out);
        if (h_au_OpenDef0(out, prm)) return 1;
        if (out[0] != RATE || out[1] != 2 || out[2] != FMT_PCM16 || out[3] != STATE_STOPPED) {
            printf("FAIL AudioOut open: guest fields %u %u %u %u, expected %u 2 %u %u as the SDK writes them\n", out[0], out[1], out[2], out[3], RATE, FMT_PCM16, STATE_STOPPED); return 1;
        }
        h_au_SetBuf(buf[i], pcm[i], bytes, bytes);
        if (!h_au_Append(out, buf[i])) return 1;
        h_au_Start(out); usleep(1000); dm_audio_suspend(1);
        if (out[0]) { if (h_au_State(out) == STATE_STARTED) h_au_Stop(out); h_au_Close(out); }
        if (out[0] != RATE || out[3] != STATE_STOPPED || objmap_get(out)) { puts("FAIL AudioOut close: state not stopped or the host output still open"); return 1; }
        for (int k = 0; k < AOMAX; k++) if (g_aos[k]) { puts("FAIL AudioOut close: a consumer is still registered"); return 1; }
        if (mprotect(pcm[i], bytes, PROT_NONE) || mprotect(buf[i], page, PROT_NONE)) return 1;
        dm_audio_suspend(0); usleep(10000);
    }
    for (int i = 0; i < CYCLES; i++) { munmap(pcm[i], bytes); munmap(buf[i], page); }
    printf("AudioOut fields and lifetime (%s): %d guarded open / close / unmap / resume cycles, no consumer left\n", real_audio() ? "real output" : "silent sink", CYCLES);
    return 0;
}
static int test_master_volume(void) {
    enum { FRAMES = 16 };
    if (master_vol_parse_env(NULL) != 1.0f || master_vol_parse_env("") != 1.0f
            || master_vol_parse_env("abc") != 1.0f || master_vol_parse_env("50x") != 1.0f
            || master_vol_parse_env("-5") != 0.0f || master_vol_parse_env("0") != 0.0f
            || master_vol_parse_env("75") != 0.75f || master_vol_parse_env("250") != 1.0f) {
        puts("FAIL master_vol_parse_env"); return 1;
    }
    setenv("DM_AUDIO_VOLUME", "50", 1);
    if (dm_audio_get_volume() != 0.5f) { printf("FAIL env DM_AUDIO_VOLUME=50 -> %.3f\n", dm_audio_get_volume()); return 1; }
    unsetenv("DM_AUDIO_VOLUME");

    int16_t in[FRAMES * 2], out[FRAMES * 2];
    for (int i = 0; i < FRAMES * 2; i++) in[i] = (i & 1) ? -10000 : 10000;
    const float gains[3] = {0.5f, 0.25f, 0.0f};
    const float guest[3] = {1.0f, 0.5f, 1.0f};
    const int16_t exp_pos[3] = {5000, 1250, 0};
    for (int t = 0; t < 3; t++) {
        gbuf b = {in, sizeof in, sizeof in};
        aout a = {.ch = 2};
        atomic_init(&a.state, STATE_STARTED); atomic_init(&a.vol, 0x3f800000u);
        a.q[0] = &b; atomic_init(&a.q_tail, 1);
        int key = 1; objmap_put(&key, &a);
        h_au_SetVol(&key, guest[t]);
        if (h_au_GetVol(&key) != guest[t]) { objmap_del(&key); puts("FAIL GetAudioOutVolume"); return 1; }
        dm_audio_set_volume(gains[t]);
        memset(out, 0x5a, sizeof out);
        AudioBufferList bl = {.mNumberBuffers = 1, .mBuffers = {{2, sizeof out, out}}};
        au_render(&a, NULL, NULL, 0, FRAMES, &bl);
        objmap_del(&key);
        for (int i = 0; i < FRAMES * 2; i++) {
            int16_t want = (i & 1) ? (int16_t)-exp_pos[t] : exp_pos[t];
            if (out[i] != want) { printf("FAIL volume case %d idx %d: want %d got %d\n", t, i, want, out[i]); return 1; }
        }
        if (atomic_load(&a.q_head) != 1 || atomic_load(&a.rel_tail) != 1 || atomic_load(&a.under_n)) {
            printf("FAIL volume case %d buffer release\n", t); return 1;
        }
    }
    dm_audio_set_volume(-1.0f); if (dm_audio_get_volume() != 0.0f) return 1;
    dm_audio_set_volume(2.5f); if (dm_audio_get_volume() != 1.0f) return 1;
    dm_audio_set_volume(0.0f / 0.0f); if (dm_audio_get_volume() != 0.0f) return 1;
    dm_audio_set_volume(1.0f);
    puts("master volume: env init, scaling, SetAudioOutVolume composition, mute & clamp verified");
    return 0;
}
// Every accepted descriptor must have a guaranteed slot in the released queue: admission bounds total in-flight
// descriptors (pending + unreclaimed released) to QMAX across uint32_t counter wraparound, playback drain and Stop.
static int test_inflight_limit(void) {
    uint32_t out[16] = {0}; uint8_t prm[16];
    h_au_InitParam(prm);
    if (h_au_OpenDef0(out, prm)) return 1;
    aout *a = ao(out);
    atomic_store(&a->state, STATE_STARTED);   // drive playback deterministically with pull()
    uint32_t base = UINT32_MAX - 3;
    atomic_store(&a->q_head, base); atomic_store(&a->q_tail, base);
    atomic_store(&a->rel_head, base); atomic_store(&a->rel_tail, base);

    int16_t pcm[QMAX + 2][2], played[QMAX * 2];
    gbuf b[QMAX + 2] = {0};
    for (int i = 0; i < QMAX + 2; i++) {
        pcm[i][0] = (int16_t)(i + 1); pcm[i][1] = (int16_t)-(i + 1);
        h_au_SetBuf(&b[i], pcm[i], sizeof pcm[i], sizeof pcm[i]);
    }
    for (int i = 0; i < QMAX; i++)
        if (!h_au_Append(out, &b[i])) { printf("FAIL inflight: append %d refused\n", i); h_au_Close(out); return 1; }
    if (h_au_Append(out, &b[QMAX])) { puts("FAIL inflight: 65th pending append accepted"); h_au_Close(out); return 1; }

    // Play all 64 frames without reclaiming: pending is 0, released is 64, so a 65th append must still be refused.
    pull(a, (uint8_t *)played, QMAX * sizeof pcm[0]);
    if (h_au_BufCount(out) != 0) { puts("FAIL inflight: pending count not drained"); h_au_Close(out); return 1; }
    if (h_au_Append(out, &b[QMAX])) { puts("FAIL inflight: 65th append accepted while 64 released unreclaimed"); h_au_Close(out); return 1; }

    // Reclaim one -> exactly one slot opens; Stop flushes the newly appended buffer into that slot without overflow.
    if (h_au_Released(out) != &b[0]) { puts("FAIL inflight: first reclaim wrong descriptor"); h_au_Close(out); return 1; }
    if (!h_au_Append(out, &b[QMAX])) { puts("FAIL inflight: append after one reclaim refused"); h_au_Close(out); return 1; }
    if (h_au_Append(out, &b[QMAX + 1])) { puts("FAIL inflight: second append after one reclaim accepted"); h_au_Close(out); return 1; }
    h_au_Stop(out);
    for (int i = 1; i <= QMAX; i++) {
        gbuf *r = h_au_Released(out);
        if (r != &b[i]) { printf("FAIL inflight: stop reclaim %d wrong descriptor\n", i); h_au_Close(out); return 1; }
    }
    if (h_au_Released(out) != NULL) { puts("FAIL inflight: extra descriptor after stop drain"); h_au_Close(out); return 1; }

    // Second pass: exercise full playback drain of 64 descriptors split across two 32-buffer pulls without reclaim.
    atomic_store(&a->state, STATE_STARTED);
    for (int i = 0; i < QMAX / 2; i++) if (!h_au_Append(out, &b[i])) { puts("FAIL inflight: half1 append"); h_au_Close(out); return 1; }
    pull(a, (uint8_t *)played, (QMAX / 2) * sizeof pcm[0]);
    for (int i = QMAX / 2; i < QMAX; i++) if (!h_au_Append(out, &b[i])) { puts("FAIL inflight: half2 append"); h_au_Close(out); return 1; }
    if (h_au_Append(out, &b[QMAX])) { puts("FAIL inflight: 65th append accepted across half-played queue"); h_au_Close(out); return 1; }
    pull(a, (uint8_t *)played, (QMAX / 2) * sizeof pcm[0]);
    for (int i = 0; i < QMAX; i++) {
        gbuf *r = h_au_Released(out);
        if (r != &b[i]) { printf("FAIL inflight: drain reclaim %d wrong descriptor\n", i); h_au_Close(out); return 1; }
    }
    if (h_au_Released(out) != NULL) { puts("FAIL inflight: extra descriptor after playback drain"); h_au_Close(out); return 1; }

    h_au_Close(out);
    puts("AudioOut in-flight limit: 64-descriptor cap verified across wraparound, playback drain and Stop");
    return 0;
}
static int test_notify_worker_lifecycle(void) {
    char out[64], event[64]; uint8_t param[16];
    h_au_InitParam(param);
    if (h_au_OpenDef0(out, param)) return 1;
    int bad = ao(out)->notify_sem != NULL || atomic_load(&ao(out)->notify_run);
    h_au_Close(out);
    if (h_au_Open(out, event, NULL, param)) return 1;
    bad |= ao(out)->notify_sem == NULL || !atomic_load(&ao(out)->notify_run);
    h_au_Close(out);
    if (bad) puts("FAIL AudioOut release worker lifetime");
    return bad;
}
// Two 320-frame buffers on a device requesting 240 frames. Give the producer
// one callback to refill a returned descriptor, overwriting its storage immediately.
static int test_short_tail(void) {
    enum { BLOCK = 320, BURST = 240 };
    int16_t pcm[2][BLOCK * 2], out[BURST * 2];
    gbuf b[2];
    aout a = {.ch = 2, .guest_out = 1};
    atomic_init(&a.state, STATE_STARTED); atomic_init(&a.vol, 0x3f800000u);
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < BLOCK * 2; j++) pcm[i][j] = i * BLOCK * 2 + j;
        b[i] = (gbuf){pcm[i], sizeof pcm[i], sizeof pcm[i]};
        a.q[i] = b + i;
    }
    atomic_store(&a.q_tail, 2);
    for (int burst = 0; burst < 4; burst++) {
        pull_device(&a, (uint8_t *)out, sizeof out);
        for (int j = 0; j < BURST * 2; j++)
            if (out[j] != burst * BURST * 2 + j) return 1;
        if (atomic_load(&a.q_played) != (burst + 1) * BURST / BLOCK) return 1;
        if (!burst) {
            if (atomic_load(&a.rel_tail) != 1 || a.rel[0] != b) return 1;
            atomic_store(&a.rel_head, 1);
            for (int j = 0; j < BLOCK * 2; j++) pcm[0][j] = 4 * BLOCK + j;
        }
        if (burst == 1) { a.q[2] = b; atomic_store(&a.q_tail, 3); }
    }
    if (atomic_load(&a.under_n) || a.staged_size || atomic_load(&a.rel_tail) != 3) return 1;
    // A flush must also clear a tail when the last descriptor is already released.
    a.q[3] = b; atomic_store(&a.q_tail, 4);
    pull_device(&a, (uint8_t *)out, sizeof out);
    pthread_mutex_init(&a.m, NULL);
    int ok = au_release_pending(&a) && !a.staged_size && atomic_load(&a.q_played) == 4 && atomic_load(&a.rel_tail) == 4;
    pthread_mutex_destroy(&a.m);
    return !ok;
}

int main(void) {
    // The first mixer read caches DM_AUDIO_VOLUME for the process. Exercise initialization before mixing.
    if (test_master_volume()) return 1;
    if (test_short_tail()) { puts("FAIL short guest PCM tail"); return 1; }
    if (test_surround_output() || test_output_lifetime() || test_inflight_limit() || test_notify_worker_lifecycle()) return 1;
    g_sig = 0;
    char out[64], ev[64]; uint8_t prm[16]; gbuf b[3]; static int16_t pcm[3][4800 * 2];
    h_au_InitParam(prm);
    if (h_au_Open(out, ev, NULL, prm)) return 1;
    if (h_au_Ch(out) != 2 || h_au_Rate(out) != 48000 || h_au_State(out) != STATE_STOPPED) { puts("FAIL parameters"); return 1; }
    for (int i = 0; i < 3; i++) { h_au_SetBuf(&b[i], pcm[i], sizeof pcm[i], sizeof pcm[i]); if (!h_au_Append(out, &b[i])) return 1; }
    if (h_au_Released(out)) { puts("FAIL buffers released before start"); return 1; }
    uint64_t t0 = now_ns(); h_au_Start(out);
    int got = 0, seen = 0, order_ok = 1;
    while (got < 3 && now_ns() - t0 < 10000000000ull) {
        order_ok = drain_signaled(out, b, 3, &got, &seen);
        if (!order_ok) break;
        if (got < 3) usleep(1000);
    }
    h_au_Close(out);
    printf("released %d/3 in order=%d after %d signals\n", got, order_ok, seen);
    if (!order_ok || got != 3) return 1;

    // Scenario 2: the real audio output sink (PCM all 0, inaudible) plays 6 blocks of 100 ms each, pausing at 150 ms (app to background / incoming call) and resuming at 350 ms.
    // During the pause the silent sink takes over. Release events must let the reader reclaim all six blocks in order at real-time pace.
    setenv("DM_AUDIO", "1", 1);
    if (test_output_lifetime()) return 1;
    char out2[64]; gbuf b2[6]; static int16_t pcm2[6][4800 * 2]; g_sig = 0;
    if (h_au_Open(out2, ev, NULL, prm)) return 1;
    for (int i = 0; i < 6; i++) { h_au_SetBuf(&b2[i], pcm2[i], sizeof pcm2[i], sizeof pcm2[i]); h_au_Append(out2, &b2[i]); }
    t0 = now_ns(); h_au_Start(out2);
    int got2 = 0, seen2 = 0, susp = 0, resumed = 0;
    while (got2 < 6 && now_ns() - t0 < 10000000000ull) {
        uint64_t ms = (now_ns() - t0) / 1000000;
        if (!susp && ms >= 150) { dm_audio_suspend(1); susp = 1; }
        if (susp && !resumed && ms >= 350) { dm_audio_suspend(0); resumed = 1; }
        order_ok = drain_signaled(out2, b2, 6, &got2, &seen2);
        if (!order_ok) break;
        if (got2 < 6) usleep(1000);
    }
    double total = (now_ns() - t0) / 1e6;
    h_au_Close(out2);
    int ok2 = got2 == 6 && order_ok && susp && resumed && total > 520;
    printf("suspend / resume: released %d/6 in order=%d after %d signals, total duration lower bound 520 ms, got %.0f ms %s\n", got2, order_ok, seen2, total, ok2 ? "✓" : "✗");
    if (!ok2) return 1;

    // Scenario 3: the device stops calling back while the output plays (iOS does this when another audio session takes over, without telling the AudioUnit). 20 blocks of 100 ms; at 150 ms the AudioUnit is stopped behind the host's back.
    // Expected: the watchdog sees no callback for 200 ms, the silent sink takes over (all 20 blocks still released in order, about 2 s plus the 200-250 ms gap), and the AudioUnit is restarted 1 s later and calls back again
    // Allow 5 s for scheduling and AudioUnit stop/start delays on virtual CI Macs; buffer order, the playback lower bound and resumed callbacks still have to hold.
    // The virtual output of a CI Mac can also pause by itself for more than 200 ms after the restart: the watchdog then rightly stands the silent sink in again and retries 1 s later, which can fall after the
    // last release (CI: "AudioUnit restarted", a second "has not called back for 204 ms", then Close 1 s later, "calling back again=0"). So the backend is followed on every poll until a restarted AudioUnit
    // has called back, up to 20 s (the watchdog's back-off of 1, 2, 4 s fits), instead of being read once 100 ms after the last release; it still fails when no restarted AudioUnit ever calls back
    char out3[64]; gbuf b3[20]; static int16_t pcm3[20][4800 * 2]; g_sig = 0;
    if (h_au_Open(out3, ev, NULL, prm)) return 1;
    for (int i = 0; i < 20; i++) h_au_SetBuf(&b3[i], pcm3[i], sizeof pcm3[i], sizeof pcm3[i]);
    int app3 = 0; for (; app3 < 20 && h_au_Append(out3, &b3[app3]); app3++) ;
    aout *a3 = ao(out3); t0 = now_ns(); h_au_Start(out3);
    int got3 = 0, order3 = 1, cut = 0, standins = 0, sink = 0, restarted = 0, back = 0; uint64_t cb_restart = 0; double total3 = 0;
    while (!(got3 == 20 && back) && now_ns() - t0 < 20000000000ull) {
        uint64_t ms = (now_ns() - t0) / 1000000;
        if (!cut && ms >= 150) { AudioOutputUnitStop(a3->au); cut = 1; }
        // The watchdog changes the backend under g_aos_lock, and a restart comes at least 1 s after the silent sink stood in, so a 1 ms poll sees every stand-in and every restart
        pthread_mutex_lock(&g_aos_lock);
        if (cut && a3->backend == BK_NULL && a3->stalled) { standins += !sink; sink = 1; restarted = 0; }
        else if (standins && a3->backend == BK_AU && !a3->stalled) {
            uint64_t n = atomic_load(&a3->cb_n); sink = 0;
            if (!restarted) { restarted = 1; cb_restart = n; } else if (n > cb_restart) back = 1;   // callbacks counted after the restart was seen
        }
        pthread_mutex_unlock(&g_aos_lock);
        gbuf *r = got3 < 20 ? h_au_Released(out3) : NULL;
        if (!r) { usleep(1000); continue; }
        order3 &= r == &b3[got3];
        if (++got3 == 20) total3 = (now_ns() - t0) / 1e6;
        if (app3 < 20) h_au_Append(out3, &b3[app3++]);
    }
    double waited3 = (now_ns() - t0) / 1e6;
    h_au_Close(out3);
    int ok3 = got3 == 20 && order3 && total3 > 1900 && total3 < 5000 && back;
    printf("device stall: released %d/20 in order=%d in %.0f ms (expected 1900-5000), AudioUnit restarted and calling back again=%d (silent sink stood in %d times, %.0f ms) %s\n", got3, order3, total3, back, standins, waited3, ok3 ? "✓" : "✗");
    return !ok3;
}
