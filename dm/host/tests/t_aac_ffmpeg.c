// AAC on libavcodec (dm/host/plat/aac_ffmpeg.c) with and without SBR: what a packet gives is what the movie player takes (dm/host/aac_asc.h), so no samples pile up in the FIFO.
// The packets are made here: silent AAC-LC frames, with an SBR extension payload in the SBR ones (its header absent: the decoder upsamples the core), which is what makes a
// decoder answer 2048 samples. Built and run by dm/tools/tests/test_linux_aac.py; needs libavcodec
#include "../plat/aac_ffmpeg.c"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { uint8_t b[64]; int n; } bits;
static void put(bits *w, unsigned v, int n) { while (n--) { if (v >> n & 1) w->b[w->n / 8] |= (uint8_t)(0x80 >> (w->n % 8)); w->n++; } }
static int packet(uint8_t *out, int ch, int sbr) {
    bits w = {0};
    put(&w, ch == 2 ? 1 : 0, 3); put(&w, 0, 4);                              // a channel pair or a single channel element
    if (ch == 2) { put(&w, 1, 1); put(&w, 0, 11); put(&w, 0, 2); }           // common window: long, sine, no bands, no prediction; no mid/side
    for (int c = 0; c < ch; c++) { put(&w, 0, 8); if (ch == 1) put(&w, 0, 11); put(&w, 0, 3); }   // gain; no pulses, noise shaping or gain control
    if (sbr) { put(&w, 6, 3); put(&w, 8, 4); put(&w, 13, 4); put(&w, 0, 60); }   // a fill element of 8 bytes: EXT_SBR_DATA
    put(&w, 7, 3); int n = (w.n + 7) / 8; memcpy(out, w.b, (size_t)n); return n;
}
// 50 packets as md_aac (hle_movie.c) decodes them: track rate and channels, the configuration, SBR in the packets; want: samples per channel a packet, 0 = refused
static void run(const char *what, int rate, int ch, const uint8_t *asc, int an, int sbr, int want) {
    int r = rate, c = ch, max = aac_packet_samples(rate, asc, an) * ch; uint8_t p[64]; int16_t *out = malloc((size_t)max * 2);
    maac *m = maac_new(&r, &c, asc, an); CHECK(m, "%s: no decoder", what); if (!m) { free(out); return; }
    int n = packet(p, ch, sbr); size_t got = 0, left = 0;
    for (int i = 0; i < 50; i++) { got += (size_t)maac_decode(m, p, n, i * 1000, out, max); if (m->fn > left) left = m->fn; }
    CHECK(got == (size_t)want * 50 * (size_t)ch, "%s: %zu values from 50 packets, %d expected", what, got, want * 50 * ch);
    CHECK(!left, "%s: %zu values left in the FIFO", what, left);
    CHECK(!m->red, "%s: a packet was not decoded", what);
    CHECK(!m->red_rate == (want != 0), "%s: rate message %d", what, m->red_rate);
    maac_free(m); free(out);
}

int main(void) {
    static const uint8_t lc48[] = {0x11, 0x90}, lc24[] = {0x13, 0x10}, lc24m[] = {0x13, 0x08}, named[] = {0x13, 0x10, 0x56, 0xe5, 0x98}, he[] = {0x2b, 0x11, 0x88, 0x00}, dep[] = {0x13, 0x12, 0x00, 0x00};
    av_log_set_level(AV_LOG_QUIET);
    run("AAC-LC 48 kHz", 48000, 2, lc48, 2, 0, 1024);
    run("no configuration", 48000, 2, NULL, 0, 0, 1024);
    run("implicit SBR, the track at the SBR rate", 48000, 2, lc24, 2, 1, 2048);
    run("implicit SBR, mono", 48000, 1, lc24m, 2, 1, 2048);
    run("implicit SBR, the track at the core's rate", 24000, 2, lc24, 2, 1, 1024);
    run("the track at twice the rate, no SBR in the packets", 48000, 2, lc24, 2, 0, 2048);
    run("SBR named after an AAC-LC configuration", 48000, 2, named, 5, 1, 2048);
    run("the same, the track at the core's rate", 24000, 2, named, 5, 1, 1024);
    run("SBR object type", 48000, 2, he, 4, 1, 2048);
    run("a configuration SBR cannot be named in, the track at the core's rate", 24000, 2, dep, 4, 1, 0);
    if (fails) { printf("t_aac_ffmpeg: %d FAILED\n", fails); return 1; }
    printf("t_aac_ffmpeg: ok\n"); return 0;
}
