// Check legacy audio mixing and service session lifetime without game data.
#include "../hle.h"
#undef HLE_FORCE
#define HLE_FORCE(mangled, why, ret, cname, ...) static ret cname(__VA_ARGS__)
#undef HLE_FORCE_BIG
#define HLE_FORCE_BIG HLE_FORCE
#include "../hle_sf.c"
#include "../hle_audren_svc.c"
#include <math.h>

static int checks, fails;
#define CHECK(c, msg) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); } } while (0)

// The host's side the service calls, as stand-ins
static int events, closed_events;
int svc_thread(int num, uint64_t *regs) { (void)regs; if (num == 0x16) closed_events++; return 1; }
int dm_sdk_major(void) { return 1; }
#if !PLAT_APPLE
const void *plat_table(const char *name, unsigned long *size) {
    *size = !strcmp(name, "swsf") ? sizeof sf_service_manager_answer : 0;
    return *size ? &sf_service_manager_answer : NULL;
}
#endif
uint32_t hle_new_event(uint32_t *write_end) { events++; if (write_end) *write_end = 0x2000 + events; return 0x1000 + events; }
int hle_signal_event_handle(uint32_t write_end) { (void)write_end; return 1; }
uint32_t hle_dup_readable_handle(uint32_t h) { return h; }
static int g_pcm_opened, g_pcm_closed;
void *dm_pcmout_open(int ch) { (void)ch; g_pcm_opened++; return &g_pcm_opened; }
void dm_pcmout_close(void *k) { (void)k; g_pcm_closed++; }
void dm_pcmout_start(void *k) { (void)k; }
int dm_pcmout_append(void *k, void *b) { (void)k; (void)b; return 0; }
void *dm_pcmout_released(void *k) { (void)k; return NULL; }
void dm_pcmout_wait(void *k, int ms) { (void)k; (void)ms; }
void *guest_sym(const char *name) { (void)name; return NULL; }   // no ExecuteAudioRendererRendering: the service serves
uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

static void mix_set(rmix *m, int32_t id, int32_t dest, uint32_t nbuf, uint32_t off, float vol) {
    memset(m, 0, sizeof *m); m->use = 1; m->id = id; m->dest = dest; m->nbuf = nbuf; m->off = off; m->vol = vol;
}

int main(void) {
    // ---- the mixer, on a renderer set up by hand ----
    ren_t *r = calloc(1, sizeof *r);
    CHECK(r != NULL, "a renderer");
    r->rate = 48000; r->samples = 240; r->nv = 2;
    r->v = calloc(2, sizeof *r->v); r->res = calloc(RES_MAX, sizeof *r->res);
    static int16_t wave[480]; for (int i = 0; i < 480; i++) wave[i] = 16384;   // 0.5, mono
    vstate *s = &r->v[0];
    s->use = 1; s->play = 0; s->fmt = 2; s->rate = 48000; s->nch = 1; s->pitch = 1; s->vol = 1; s->dest = 2; s->resid[0] = 5;
    s->wb[0] = (rwb){(uint64_t)(uintptr_t)wave, sizeof wave, 0, 0, 0, 480, 0, 0}; s->valid[0] = 1;
    r->res[5][0] = 1.0f;                                     // the voice into mix 2's buffer 0
    r->nmix = 3;
    mix_set(&r->mix[0], 0, -1, 2, 0, 1.0f);                  // the final mix: buffers 0, 1
    mix_set(&r->mix[1], 1, 0, 1, 2, 1.0f);                   // mix 1 -> final: buffer 2 into 0 and 1, halves
    r->mix[1].m[0][0] = 0.5f; r->mix[1].m[0][1] = 0.5f;
    mix_set(&r->mix[2], 2, 1, 1, 3, 0.5f);                   // mix 2 -> mix 1: buffer 3 into 2 at volume 0.5
    r->mix[2].m[0][0] = 1.0f;
    r->sink_n = 2; r->sink_in[0] = 0; r->sink_in[1] = 1;
    int16_t out[FRAME_MAX * 2];
    int n = render_frame(r, out);
    CHECK(n == 240, "a frame of 240 samples at 48000 Hz");
    // 0.5 (the wave) x 0.5 (mix 2's volume) x 0.5 (mix 1's matrix) = 0.125 -> 4096 on each side
    CHECK(abs(out[0] - 4096) <= 1 && abs(out[1] - 4096) <= 1 && abs(out[2 * 200] - 4096) <= 1, "the voice reaches the sink through both submixes, the deepest first");
    // an absurd channel count from the game: silence, no division by zero (wb_len)
    s->nch = 0x80000000u;
    n = render_frame(r, out);
    CHECK(n == 240, "a voice with channel count 0x80000000 renders a frame");
    free(r->v); free(r->res); free(r);

    int32_t par[8] = {48000, 240, 24, 0, 16, 1, 0, 0};
    sf_req q = {.cmd = 0, .in = (const uint8_t *)par, .in_len = sizeof par};
    CHECK(manager_answer(&q) == RES_OK && q.out_move, "OpenAudioRenderer moves a renderer session");
    uint32_t m[64] = {4, 8, 0, 0, 0x49434653};
    CHECK(h_sf_Send(q.out_move, m, sizeof m) == RES_OK && m[6] == RES_OK && m[8] == 48000, "GetSampleRate on the renderer session");
    uint32_t duplicate = 0;
    CHECK(h_sf_Dup(&duplicate, q.out_move) == RES_OK, "duplicate renderer session");
    h_sf_Close(q.out_move);
    CHECK(g_pcm_closed == 0, "renderer stays alive through a duplicate");
    h_sf_Close(duplicate);
    CHECK(g_pcm_opened == 1 && g_pcm_closed == 1, "renderer thread joined on the last close");
    CHECK(closed_events == 2, "renderer closes its event ends");

    uint32_t root = 0, root_id = 0;
    CHECK(h_sf_Connect(&root, "audren:u") == RES_OK, "audren:u is registered");
    CHECK(h_sf_ToDomain(&root_id, root) == RES_OK && root_id == 1, "convert the manager to a domain");
    memset(m, 0, sizeof m);
    m[0] = 4; m[1] = 18; m[4] = 1; m[5] = root_id; m[8] = 0x49434653;
    memcpy(m + 12, par, sizeof par);
    CHECK(h_sf_Send(root, m, sizeof m) == RES_OK && m[4] == 1 && m[10] == RES_OK && m[12] >= 2, "the domain returns a renderer object ID");
    unsigned child = m[12];
    memset(m, 0, sizeof m);
    m[0] = 4; m[1] = 10; m[4] = 1; m[5] = child; m[8] = 0x49434653;
    CHECK(h_sf_Send(root, m, sizeof m) == RES_OK && m[12] == 48000, "domain GetSampleRate");
    memset(m, 0, sizeof m);
    m[0] = 4; m[1] = 6; m[4] = 2; m[5] = child;
    CHECK(h_sf_Send(root, m, sizeof m) == RES_OK && g_pcm_closed == 2, "domain CloseObject joins the renderer");
    h_sf_Close(root);
    CHECK(closed_events == 4, "domain renderer closes its event ends");

    fprintf(stderr, "t_audren_svc: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
