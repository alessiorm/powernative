// Pins on the snapshot rings of frame generation under the UI (dm/gfx/vk_android/vka_fgpin.h, used by vka_fgui.c): a snapshot slot that a frame generation submission
// reads is neither rewritten nor resized by the recording thread until that submission's fence is done.
// 1. The calls: a pin per (command slot, ring slot) once, a full list refuses, unpin releases once, a pinned slot is not written (counted).
// 2. A model of the two threads as vka_fgui.c / vka_framegen.c run them, one step a game frame: the present thread lags the game by 0..8 frames, the GPU takes 0..3
//    frames, frame generation has 3 command slots (NFG) and polls their fences at each frame's start; the picture changes size now and then; a submission fails now
//    and then; the present thread is away for a while and comes back; the readers of the motion-vector engine (frame C, and A and A2 read in place with margins 2 and 3)
//    are pinned too. Checked: no pinned slot is ever rewritten or resized while its reader runs, every pinned slot holds the frame asked for, no list overflows, and the
//    pins drain to 0 once the submissions are done.
// 3. Two threads (run under ThreadSanitizer: make fgpin-tsan): the recording thread writes slot contents outside the lock as vka_fgui.c does, the present thread reads
//    pinned ones outside the lock; the pins are the only ordering between the two.
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../gfx/vk_android/vka_fgpin.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void calls(void) {
    fgp_state P; memset(&P, 0, sizeof P);
    CHECK(fgp_pin(&P, 1, FGP_SNAP, 2) && fgp_pin(&P, 1, FGP_SNAP, 2), "a second pin of the same slot was refused");
    CHECK(P.pins[FGP_SNAP][2] == 1 && P.fk[1].n == 1, "a second pin of the same slot counted twice (%d)", P.pins[FGP_SNAP][2]);
    CHECK(fgp_pin(&P, 1, FGP_MV, 2) && P.pins[FGP_MV][2] == 1, "the motion-vector ring's slot 2 is another slot");
    CHECK(fgp_pin(&P, 2, FGP_SNAP, 2) && P.pins[FGP_SNAP][2] == 2, "two command slots reading one ring slot hold two pins");
    CHECK(!fgp_may_write(&P, FGP_SNAP, 2) && P.held[FGP_SNAP] == 1, "a pinned slot was written, or not counted");
    CHECK(fgp_may_write(&P, FGP_SNAP, 3) && P.held[FGP_SNAP] == 1, "an unpinned slot was refused");
    CHECK(fgp_unpin(&P, 1) == 2 && fgp_unpin(&P, 1) == 0, "unpin did not release the 2 pins once");
    CHECK(P.pins[FGP_SNAP][2] == 1 && !fgp_may_write(&P, FGP_SNAP, 2), "command slot 2's pin went with slot 1's");
    for (unsigned s = 0; s < FGP_NS; s++) fgp_pin(&P, 3, FGP_SNAP, s);
    CHECK(P.fk[3].n == FGP_MAX && P.full == 0, "the list did not take %d slots", FGP_MAX);
    CHECK(!fgp_pin(&P, 3, FGP_MV, 0) && P.full == 1 && P.fk[3].n == FGP_MAX, "a full list took one more");
    CHECK(fgp_pin(&P, 3 + FGP_NK, FGP_SNAP, 0), "a slot command slot 3 holds was refused under fk + NK");
    CHECK(fgp_pinned(&P) == FGP_MAX + 1 && fgp_unpin_all(&P) == FGP_MAX + 1 && fgp_pinned(&P) == 0, "unpin_all did not release all");
    for (unsigned r = 0; r < FGP_RINGS; r++) for (unsigned s = 0; s < FGP_NS; s++) CHECK(P.pins[r][s] == 0, "ring %u slot %u has %d pins after unpin_all", r, s, P.pins[r][s]);
    CHECK(fgp_live(7, 7, 1) && !fgp_live(2, 7, 1) && fgp_live(3, 7, 1) && !fgp_live(3, 7, 2) && !fgp_live(0, 0, 1), "fgp_live: the ring's margins");
    CHECK(fgp_slot(1) == 0 && fgp_slot(FGP_NS) == FGP_NS - 1 && fgp_slot(FGP_NS + 1) == 0, "fgp_slot: ring number q is slot (q - 1) %% NS");
}

// ---------- 2. the model ----------
enum { NFG = 3, FRAMES = 400 };
typedef struct { uint64_t n, frame; int ready, w; } slot;   // n: ring number - 1; frame: the game frame copied in; w: its size
typedef struct { int busy; uint64_t done_at; unsigned nr; unsigned ring[FGP_MAX], s[FGP_MAX]; uint64_t frame[FGP_MAX]; int w[FGP_MAX]; } sub;   // a submission and what it reads
typedef struct { int lag, gpu, mv, fail_every, away_from, away_to; uint64_t held, takes, gen, failed; } run;

static slot R[FGP_RINGS][FGP_NS]; static uint64_t ring_n[FGP_RINGS], q_of[FRAMES][FGP_RINGS]; static fgp_state P; static sub F[NFG];

static void check_readers(const char *when, uint64_t t) {   // what every running submission reads is what it pinned
    for (int k = 0; k < NFG; k++) if (F[k].busy) for (unsigned i = 0; i < F[k].nr; i++) {
        const slot *s = &R[F[k].ring[i]][F[k].s[i]];
        CHECK(s->ready && s->frame == F[k].frame[i] && s->w == F[k].w[i], "%s t %llu: command slot %d reads ring %u slot %u as frame %llu %dpx, it holds frame %llu %dpx",
              when, (unsigned long long)t, k, F[k].ring[i], F[k].s[i], (unsigned long long)F[k].frame[i], F[k].w[i], (unsigned long long)s->frame, s->w);
    }
}
static void record(uint64_t f, int w) {   // the recording thread's game frame f: a copy into each ring (vka_fgui_pass_end / vka_fgui_dlss)
    for (unsigned r = 0; r < FGP_RINGS; r++) {
        unsigned k = (unsigned)(ring_n[r] % FGP_NS);
        if (!fgp_may_write(&P, r, k)) { q_of[f][r] = 0; continue; }
        R[r][k].ready = 0;
        R[r][k].frame = f; R[r][k].w = w;   // (rewritten, resized when w changed)
        R[r][k].n = ring_n[r]++; R[r][k].ready = 1;
        q_of[f][r] = ring_n[r];
    }
}
static int pin_q(unsigned fk, unsigned r, uint64_t q, unsigned margin, uint64_t want_frame) {   // take / vka_fgui_pin_q: the slot still holds ring number q, with margin
    if (!fgp_live(q, ring_n[r], margin)) return 0;
    unsigned k = fgp_slot(q);
    if (R[r][k].n != q - 1 || !R[r][k].ready || !fgp_pin(&P, fk, r, k)) return 0;
    CHECK(R[r][k].frame == want_frame, "ring %u q %llu: slot holds frame %llu, not %llu", r, (unsigned long long)q, (unsigned long long)R[r][k].frame, (unsigned long long)want_frame);
    sub *S = &F[fk]; int dup = 0;
    for (unsigned i = 0; i < S->nr; i++) dup |= S->ring[i] == r && S->s[i] == k;
    if (!dup) { S->ring[S->nr] = r; S->s[S->nr] = k; S->frame[S->nr] = R[r][k].frame; S->w[S->nr] = R[r][k].w; S->nr++; }
    return 1;
}
static void poll(uint64_t t) { for (int k = 0; k < NFG; k++) if (F[k].busy && F[k].done_at <= t) { F[k].busy = 0; fgp_unpin(&P, (unsigned)k); } }   // fences done, no wait
static void simulate(run *X) {
    memset(R, 0, sizeof R); memset(ring_n, 0, sizeof ring_n); memset(q_of, 0, sizeof q_of); memset(&P, 0, sizeof P); memset(F, 0, sizeof F);
    uint64_t count = 0; int w = 1280;
    for (uint64_t t = 0; t < FRAMES; t++) {
        if (t % 97 == 50) w = w == 1280 ? 1920 : 1280;   // a size change now and then
        record(t, w); check_readers("after the recording", t);
        if (X->lag > (int)t || ((int)t >= X->away_from && (int)t < X->away_to)) continue;   // the present thread: not yet / away
        uint64_t pf = t - (uint64_t)X->lag;   // the game frame it presents now
        poll(t);   // vka_fg_frame's start (A1)
        unsigned fk = (unsigned)(count++ % NFG);
        if (F[fk].busy) { F[fk].busy = 0; F[fk].done_at = t; }   // the slot's fence waited for (the GPU is done with it)
        fgp_unpin(&P, fk);   // vka_fgui_post_done
        CHECK(P.fk[fk].n == 0, "command slot %u still holds %u pins when reused", fk, P.fk[fk].n);
        memset(&F[fk], 0, sizeof F[fk]);
        int c = pin_q(fk, FGP_SNAP, q_of[pf][FGP_SNAP], 1, pf); pin_q(fk, FGP_MV, q_of[pf][FGP_MV], 1, pf); X->takes += c;
        if (X->mv && c) {   // the motion-vector engine: C again (in_of), A with margin 2, A2's layer with margin 3
            pin_q(fk, FGP_SNAP, q_of[pf][FGP_SNAP], 1, pf);
            if (pf >= 1) pin_q(fk, FGP_SNAP, q_of[pf - 1][FGP_SNAP], 2, pf - 1);
            if (pf >= 2) pin_q(fk, FGP_SNAP, q_of[pf - 2][FGP_SNAP], 3, pf - 2);
        }
        CHECK(P.fk[fk].n <= FGP_MAX && F[fk].nr == P.fk[fk].n, "command slot %u: %u pins, %u readers", fk, P.fk[fk].n, F[fk].nr);
        if (X->fail_every && count % (uint64_t)X->fail_every == 0) { X->failed++; fgp_unpin(&P, fk); memset(&F[fk], 0, sizeof F[fk]); continue; }   // never queued
        F[fk].busy = 1; F[fk].done_at = t + (uint64_t)X->gpu;
        check_readers("after the submission", t);
    }
    for (int k = 0; k < NFG; k++) F[k].busy = 0;   // teardown: the queue goes idle, the fences are polled
    for (int k = 0; k < NFG; k++) fgp_unpin(&P, (unsigned)k);
    CHECK(fgp_unpin_all(&P) == 0, "pins left after every fence was done (lag %d gpu %d)", X->lag, X->gpu);
    X->held = P.held[FGP_SNAP] + P.held[FGP_MV];
}
static void model(void) {
    for (int mv = 0; mv < 2; mv++) for (int lag = 0; lag <= 8; lag++) for (int gpu = 0; gpu <= 3; gpu++) {
        run X = {lag, gpu, mv, 0, 0, 0};
        simulate(&X);
        if (lag <= 3 && gpu <= 1) CHECK(X.held == 0, "lag %d gpu %d mv %d: %llu copies held back in steady play", lag, gpu, mv, (unsigned long long)X.held);
        if (lag <= 3) CHECK(X.takes > FRAMES / 2, "lag %d gpu %d mv %d: %llu frames had their snapshot", lag, gpu, mv, (unsigned long long)X.takes);
        if (gpu == 1 || lag == 4) printf("model: engine %s lag %d gpu %d: %llu of %d frames with snapshots, %llu copies held back\n", mv ? "mv" : "lsfg", lag, gpu,
                                        (unsigned long long)X.takes, FRAMES - lag, (unsigned long long)X.held);
    }
    run A = {2, 1, 1, 7, 0, 0}; simulate(&A); CHECK(A.failed > 0 && A.held == 0, "failed submissions: %llu failed, %llu held", (unsigned long long)A.failed, (unsigned long long)A.held);
    run B = {1, 1, 1, 0, 120, 180}; simulate(&B);   // the present thread away for 60 frames: the slots its last submissions pinned stay pinned until it comes back
    CHECK(B.held > 0 && B.takes > (FRAMES - 60) / 2, "present thread away and back: %llu held, %llu takes", (unsigned long long)B.held, (unsigned long long)B.takes);
    printf("model: failed submissions %llu (held %llu); present away 60 frames: held %llu, %llu frames with snapshots after\n", (unsigned long long)A.failed, (unsigned long long)A.held,
           (unsigned long long)B.held, (unsigned long long)B.takes);
    // teardown without the fence poll before it (vka_fgui_post_reset's red line): the pins are released all the same
    memset(&P, 0, sizeof P); fgp_pin(&P, 0, FGP_SNAP, 1); fgp_pin(&P, 2, FGP_MV, 4);
    CHECK(fgp_unpin_all(&P) == 2 && P.pins[FGP_SNAP][1] == 0 && P.pins[FGP_MV][4] == 0, "reset did not release the pins left");
}

// ---------- 3. two threads ----------
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static fgp_state TP; static uint64_t tn, tq[1 << 12], tlast; static int tany;   // under mu
static struct { uint64_t n; int ready; } TS[FGP_NS];     // under mu
static uint64_t content[FGP_NS][64];                     // written by the recording thread outside mu (as vkCmdCopyImage into the slot), read by the present thread outside mu
static _Atomic int done;
static void *recorder(void *arg) {
    (void)arg;
    for (uint64_t f = 0; f < (1 << 12); f++) {
        pthread_mutex_lock(&mu); unsigned k = (unsigned)(tn % FGP_NS); int ok = fgp_may_write(&TP, FGP_SNAP, k); if (ok) TS[k].ready = 0; pthread_mutex_unlock(&mu);
        if (ok) for (int i = 0; i < 64; i++) content[k][i] = f;
        pthread_mutex_lock(&mu); if (ok) { TS[k].n = tn++; TS[k].ready = 1; } tq[f] = ok ? tn : 0; if (ok) { tlast = f; tany = 1; } pthread_mutex_unlock(&mu);
    }
    atomic_store(&done, 1);
    return NULL;
}
static void *presenter(void *arg) {
    unsigned seed = 12345, fk = 0; uint64_t reads = 0, *got = arg;
    unsigned want_k[NFG]; int pinned[NFG] = {0}; uint64_t want_f[NFG];
    while (!atomic_load(&done)) {
        fk = (fk + 1) % NFG;
        if (pinned[fk]) {   // its fence: the GPU reads the slot once more, then the pin goes
            for (int i = 0; i < 64; i++) if (content[want_k[fk]][i] != want_f[fk]) { CHECK(0, "pinned slot %u rewritten: %llu, wanted %llu", want_k[fk], (unsigned long long)content[want_k[fk]][i], (unsigned long long)want_f[fk]); break; }
            pthread_mutex_lock(&mu); fgp_unpin(&TP, fk); pthread_mutex_unlock(&mu); pinned[fk] = 0;
        }
        seed = seed * 1103515245u + 12345u; unsigned lag = (seed >> 16) % 9;
        pthread_mutex_lock(&mu);
        uint64_t f = tlast;   // the newest frame with a snapshot
        uint64_t q = tany && f >= lag ? tq[f - lag] : 0; unsigned k = q ? fgp_slot(q) : 0;
        int ok = q && fgp_live(q, tn, 1) && TS[k].n == q - 1 && TS[k].ready && fgp_pin(&TP, fk, FGP_SNAP, k);
        pthread_mutex_unlock(&mu);
        if (ok) { pinned[fk] = 1; want_k[fk] = k; want_f[fk] = f - lag; reads++;
                  for (int i = 0; i < 64; i++) if (content[k][i] != f - lag) { CHECK(0, "slot %u holds %llu, take said %llu", k, (unsigned long long)content[k][i], (unsigned long long)(f - lag)); break; } }
    }
    pthread_mutex_lock(&mu); fgp_unpin_all(&TP); pthread_mutex_unlock(&mu);
    *got = reads;
    return NULL;
}
static void threads(void) {
    pthread_t a, b; uint64_t reads = 0;
    pthread_create(&b, NULL, presenter, &reads); pthread_create(&a, NULL, recorder, NULL);
    pthread_join(a, NULL); pthread_join(b, NULL);
    printf("threads: %llu pinned reads, %llu copies held back, %llu snapshots\n", (unsigned long long)reads, (unsigned long long)TP.held[FGP_SNAP], (unsigned long long)tn);
    CHECK(fgp_pinned(&TP) == 0, "pins left after the present thread ended");
}

int main(void) {
    calls(); model(); threads();
    printf("== t_android_fgpin: %d failed ==\n", fails);
    return fails != 0;
}
