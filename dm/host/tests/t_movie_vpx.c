// Synthetic 16x16 red key frames encoded with ffmpeg's libvpx encoders; no game data.
// Include the real decoder, without registering unrelated SDK hooks in this test.
#include "../hle.h"
#undef HLE_FORCE_BIG
#define HLE_FORCE_BIG(mangled, why, ret, cname, ...) static ret cname(__VA_ARGS__)
#include "../hle_movie.c"
#include <assert.h>

static const uint8_t vp8[] = {
    0xf0,0x02,0x00,0x9d,0x01,0x2a,0x10,0x00,0x10,0x00,0x00,0x47,0x08,0x85,0x85,0x88,
    0x85,0x84,0x88,0x02,0x02,0x02,0x75,0xaa,0x03,0xf8,0x03,0xfa,0x02,0x0d,0x4d,0x18,
    0x00,0xfe,0xfd,0x6e,0xf3,0xff,0xe3,0x99,0x37,0x30,0xc4,0xff,0x8e,0x6d,0xff,0xf1,
    0x61,0x3c,0x0e,0x28,0xc8,0xff,0xf1,0x51,0x00,
};
static const uint8_t vp9[] = {
    0x82,0x49,0x83,0x42,0x00,0x00,0xf0,0x00,0xf6,0x00,0x38,0x24,0x1c,0x18,0x4a,0x00,
    0x00,0x30,0x60,0x00,0x00,0x10,0xbf,0xff,0xf7,0x1d,0xaf,0xff,0xff,0xff,0x5f,0xdf,
    0xff,0xff,0xff,0xf2,0x2a,0xc0,0x00,
};
static void decode(int type, int format, const uint8_t *packet, int size) {
    mdec_t d = { .type = type, .fmt = format, .w = 16, .h = 16 };
    assert(md_vpx(&d, packet, size, 0) == 1);
    const uint8_t *p = d.out[0].frm;
    if (format == MD_FMT_NV12) {
        assert(d.out[0].cap == 16 * 16 * 3 / 2);
        for (int i = 0; i < 256; i++) assert(abs(p[i] - 81) <= 3);
        for (int i = 256; i < 384; i += 2) { assert(abs(p[i] - 90) <= 3); assert(abs(p[i+1] - 240) <= 3); }
    } else {
        assert(d.out[0].cap == 16 * 16 * 4);
        for (int i = 0; i < 1024; i += 4) assert(p[i] >= 250 && p[i+1] <= 5 && p[i+2] <= 5 && p[i+3] == 255);
    }
    vpx_codec_destroy(&d.vpx);
    free(d.out[0].frm);
}
// The frame step's movie signal (dm_movie_hz): the rate of the video pictures handed out in the last MD_PLAYING_NS, from their times; audio outputs do not count
static uint64_t test_now = 1000000000ull;
uint64_t now_ns(void) { return test_now; }
__thread _Atomic int dm_host_work;   // hle_thread.c
void dm_host_lock(pthread_mutex_t *m) { pthread_mutex_lock(m); }
void *dm_guest_thread_spawn(void (*fn)(void *), void *arg, int prio, size_t stack_size) { (void)fn; (void)arg; (void)prio; (void)stack_size; return NULL; }
void mavc_drop(mavc *a) { (void)a; }   // hle_movie_avc.c: no H.264 here
static void playing(void) {
    static mdec_t video = { .type = MD_TYPE_VP9, .nout = MD_NOUT_VIDEO, .started = 1 }, audio = { .type = MD_TYPE_VORBIS, .nout = MD_NOUT, .started = 1 }, other = { .type = MD_TYPE_VP9, .nout = MD_NOUT_VIDEO, .started = 1 };
    pthread_mutex_init(&video.mu, NULL); pthread_mutex_init(&audio.mu, NULL); pthread_mutex_init(&other.mu, NULL);
    void *vs[2] = { NULL, &video }, *as[2] = { NULL, &audio }, *os[2] = { NULL, &other };
    int idx, left; int64_t pts; uint32_t flags;
#define HAND(d, q, slot, time) do { (d).outq[0] = (slot); (d).noutq = 1; (d).out[slot].pts = (time); assert(!h_movie_AcqOut(q, &idx, &pts, &flags, &left) && idx == (slot)); } while (0)
    assert(!dm_movie_hz());
    HAND(audio, as, 0, 0); HAND(audio, as, 0, 16667); HAND(audio, as, 0, 33333); assert(!dm_movie_hz());   // audio outputs are no movie
    HAND(video, vs, 3, 0); assert(!dm_movie_hz());   // one picture gives no rate yet
    test_now += 33000000; HAND(video, vs, 3, 33333); assert(dm_movie_hz() == 30);   // 33,333 µs apart: 30 a second
    test_now += MD_PLAYING_NS - 1; assert(dm_movie_hz() == 30);
    assert(h_movie_AcqOut(vs, &idx, &pts, &flags, &left) == MD_NO_OUTPUT && dm_movie_hz() == 30);   // no picture ready: nothing handed out, the signal is not renewed
    test_now += 1; assert(!dm_movie_hz());
    HAND(video, vs, 3, 2000000); assert(dm_movie_hz() == 30);   // after a pause the decoder keeps its rate
    HAND(other, os, 1, 0); test_now += 16000000; HAND(other, os, 1, 16667); assert(dm_movie_hz() == 60);   // two decoders: the faster one's rate
    dm_movie_stopped(&other); assert(dm_movie_hz() == 30);   // a stopped decoder leaves at once
    dm_movie_stopped(&video); assert(!dm_movie_hz());
    for (int k = 0; k < 20; k++) { test_now += 16666667; HAND(other, os, 1, k * 16667 / 1000 * 1000); if (k >= MD_RATE_PICS) assert(dm_movie_hz() == 60); }   // whole milliseconds (Ocarina of Time's times), 16 and 17 apart: 60 over the window
    dm_movie_stopped(&other);
    for (int k = 0; k < MD_RATE_AFTER; k++) { assert(!dm_movie_hz()); HAND(video, vs, 3, 0); }   // times that give no rate: nn::movie's pictures count as 30 after MD_RATE_AFTER
    assert(dm_movie_hz() == 30);
    dm_movie_stopped(&video);
#undef HAND
    puts("movie signal: the rate of the video pictures handed out in the last half second, the fastest decoder's; audio outputs do not count; a stop ends it");
}
// A Flush (a seek, or a movie that loops) must not end the movie's Vorbis sound. A synthetic one-channel stream (both block sizes 64, all-zero residue; no game data), made as the demuxer hands it over:
// the identification and setup headers, then raw audio packets. Before the fix, stb_vorbis_flush_pushdata left the decoder searching for an Ogg page and it gave no sample again
typedef struct { unsigned char data[1024]; int bits; } vpkt;
static void vbits(vpkt *p, unsigned value, int n) { for (int i = 0; i < n; i++, p->bits++) p->data[p->bits / 8] |= ((value >> i) & 1) << (p->bits % 8); }
static void vhead(vpkt *p, int type) { vbits(p, type, 8); for (int i = 0; i < 6; i++) vbits(p, "vorbis"[i], 8); }
static void vcodebook(vpkt *p, int lookup) {
    vbits(p, 0x564342, 24); vbits(p, 1, 16); vbits(p, 1, 24);     // one dimension, one entry
    vbits(p, 0, 1); vbits(p, 0, 1); vbits(p, 0, 5);                // unordered, dense, one-bit code
    vbits(p, lookup, 4);
    if (lookup) { vbits(p, (788u << 21) | 1, 32); vbits(p, 0, 32); vbits(p, 0, 4); vbits(p, 0, 1); vbits(p, 0, 1); }   // minimum 1.0, delta 0.0, one-bit multiplicand, no sequence
}
static int vorbis_samples(mdec_t *d, vpkt *packets, int n) {
    int got = 0; for (int i = 0; i < n; i++) got += md_vorbis(d, packets[i].data, (packets[i].bits + 7) / 8, 0); return got;
}
// One channel, blocksizes as in the identification header (0x66: both 64; 0x86: 64 and 256), one mode per window size in use; packets as vaudio makes them
static void vstream(mdec_t *d, vpkt *id, vpkt *setup, int blocksizes, int modes) {
    vhead(id, 1); vbits(id, 0, 32); vbits(id, 1, 8); vbits(id, 48000, 32); for (int i = 0; i < 3; i++) vbits(id, 0, 32); vbits(id, blocksizes, 8); vbits(id, 1, 8);
    vhead(setup, 5); vbits(setup, 1, 8); vcodebook(setup, 0); vcodebook(setup, 1);
    vbits(setup, 0, 6); vbits(setup, 0, 16);                                          // one time configuration
    vbits(setup, 0, 6); vbits(setup, 1, 16); vbits(setup, 0, 5); vbits(setup, 0, 2); vbits(setup, 5, 4); vbits(setup, 0, 6);   // one floor 1, no partitions
    vbits(setup, 0, 16); vbits(setup, 0, 24); vbits(setup, 32, 24); vbits(setup, 31, 24); vbits(setup, 0, 6); vbits(setup, 0, 8);   // residue 0: partition size 32, classbook 0
    vbits(setup, 1, 3); vbits(setup, 0, 1); vbits(setup, 1, 8);                       // pass 0 uses vector codebook 1
    vbits(setup, 0, 6); vbits(setup, 0, 16); vbits(setup, 0, 1); vbits(setup, 0, 1); vbits(setup, 0, 2);   // one mapping, no coupling, reserved bits
    vbits(setup, 0, 8); vbits(setup, 0, 8); vbits(setup, 0, 8);
    vbits(setup, modes - 1, 6); for (int m = 0; m < modes; m++) { vbits(setup, m, 1); vbits(setup, 0, 16); vbits(setup, 0, 16); vbits(setup, 0, 8); }   // mode m: short (0) or long (1) window
    vbits(setup, 1, 1);
    d->vhdr[0] = id->data; d->vhdr_n[0] = (id->bits + 7) / 8; d->vhdr[1] = setup->data; d->vhdr_n[1] = (setup->bits + 7) / 8;
    pthread_mutex_init(&d->mu, NULL); pthread_mutex_init(&d->dmu, NULL);
}
static void vaudio(vpkt *p, int modes, int blockflag, int prev_long, int next_long) {   // the window flags are only in a long window's packet
    vbits(p, 0, 1);
    if (modes > 1) { vbits(p, blockflag, 1); if (blockflag) { vbits(p, prev_long, 1); vbits(p, next_long, 1); } }
    vbits(p, 1, 1); vbits(p, 255, 8); vbits(p, 255, 8); vbits(p, 0, 1); vbits(p, 0, 32);
}
static void vorbis_flush(void) {
    static vpkt id, setup, audio[8]; static mdec_t d = { .type = MD_TYPE_VORBIS, .nout = MD_NOUT, .started = 1 };
    vstream(&d, &id, &setup, 0x66, 1);
    for (int i = 0; i < 8; i++) vaudio(&audio[i], 1, 0, 0, 0);
    int before = vorbis_samples(&d, audio, 8);
    assert(before > 0);
    void *self[2] = { NULL, &d };
    assert(h_movie_Flush(self) == 0);
    assert(vorbis_samples(&d, audio, 8) == before);   // the stream starts afresh: the same samples again
    assert(h_movie_Flush(self) == 0 && h_movie_Flush(self) == 0);   // Dread and others flush twice in a row
    assert(vorbis_samples(&d, audio, 8) == before);
    puts("Vorbis movie sound: the samples come again after a Flush");
}

// Generate AAC with the system encoder, then seek back to the first packet.
// A flushed decoder must produce the same samples as a freshly opened decoder,
// not overlap them with the tail of the old playback position. No game media.
typedef struct { int16_t samples[48000 * 6]; unsigned pos, ch; } aac_input;
static OSStatus aac_pcm(AudioConverterRef c, UInt32 *n, AudioBufferList *b, AudioStreamPacketDescription **pd, void *u) {
    (void)c; (void)pd; aac_input *s = u;
    if (*n > 48000 - s->pos) *n = 48000 - s->pos;
    b->mNumberBuffers = 1;
    b->mBuffers[0] = (AudioBuffer){s->ch, *n * s->ch * 2, s->samples + s->pos * s->ch};
    s->pos += *n; return 0;
}
static void aac_flush(unsigned ch) {
    aac_input *input = calloc(1, sizeof *input); assert(input); input->ch = ch;
    for (unsigned i = 0; i < 48000 * ch; i++) input->samples[i] = (int16_t)((i * 37u % 24000) - 12000);
    AudioStreamBasicDescription pcm = {.mSampleRate = 48000, .mFormatID = kAudioFormatLinearPCM,
        .mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked,
        .mBytesPerPacket = 2 * ch, .mFramesPerPacket = 1, .mBytesPerFrame = 2 * ch, .mChannelsPerFrame = ch, .mBitsPerChannel = 16};
    AudioStreamBasicDescription compressed = {.mSampleRate = 48000, .mFormatID = kAudioFormatMPEG4AAC,
        .mFramesPerPacket = 1024, .mChannelsPerFrame = ch};
    AudioConverterRef encoder = NULL; assert(!AudioConverterNew(&pcm, &compressed, &encoder));
    uint8_t packets[12][8192]; unsigned lengths[12];
    for (int i = 0; i < 12; i++) {
        UInt32 n = 1; AudioStreamPacketDescription desc;
        AudioBufferList b = {1, {{ch, sizeof packets[i], packets[i]}}};
        assert(!AudioConverterFillComplexBuffer(encoder, aac_pcm, input, &n, &b, &desc));
        assert(n == 1 && b.mBuffers[0].mDataByteSize > 0);
        lengths[i] = b.mBuffers[0].mDataByteSize;
    }
    AudioConverterDispose(encoder); free(input);
    mdec_t d = {.type = MD_TYPE_AAC, .nout = MD_NOUT_AAC, .started = 1, .ch = (int)ch, .rate = 48000};
    pthread_mutex_init(&d.dmu, NULL); pthread_mutex_init(&d.mu, NULL);
    uint8_t first[16384]; size_t first_n = 0;
    for (int i = 0; i < 12; i++) {
        assert(md_aac(&d, packets[i], (int)lengths[i], 0));
        assert(d.out[0].bytes == 1024 * ch * 2);
        if (!i) { first_n = d.out[0].bytes; assert(first_n <= sizeof first); memcpy(first, d.out[0].frm, first_n); }
    }
    // Negative control: replaying packet zero without resetting retains the
    // previous position's overlap. This is the behavior before the repair.
    assert(md_aac(&d, packets[0], (int)lengths[0], 0));
    assert(d.out[0].bytes == first_n && memcmp(first, d.out[0].frm, first_n));
    void *self[2] = {NULL, &d};
    for (int repeat = 0; repeat < 3; repeat++) {
        assert(!h_movie_Flush(self));
        assert(md_aac(&d, packets[0], (int)lengths[0], 0));
        assert(d.out[0].bytes == first_n && !memcmp(first, d.out[0].frm, first_n));
    }
    AudioConverterDispose(d.aac); free(d.out[0].frm);
    pthread_mutex_destroy(&d.dmu); pthread_mutex_destroy(&d.mu);
    printf("AAC %u channels: seek / repeated Flush restarts with the original PCM and frame count\n", ch);
}
// At a window change each packet leaves with (previous blocksize + its blocksize) / 4 samples. With blocksizes 64 / 256, stb_vorbis gives 176 and 32 for a long window before a short one and the short one,
// where the specification has 128 and 80. Samples kept across a change do not survive a Flush
static void vorbis_window_change(void) {
    static vpkt id, setup, audio[11]; static mdec_t d = { .type = MD_TYPE_VORBIS, .nout = MD_NOUT, .started = 1 };
    static const int window[11] = { 256, 256, 256, 64, 64, 256, 256, 64, 256, 64, 256 };
    vstream(&d, &id, &setup, 0x86, 2);
    for (int i = 0; i < 11; i++) vaudio(&audio[i], 2, window[i] == 256, i && window[i - 1] == 256, i == 10 || window[i + 1] == 256);
    void *self[2] = { NULL, &d };
    for (int run = 0; run < 2; run++) {
        assert(!md_vorbis(&d, audio[0].data, (audio[0].bits + 7) / 8, 0));   // the first packet only primes the overlap
        for (int i = 1; i < 11; i++) {
            assert(md_vorbis(&d, audio[i].data, (audio[i].bits + 7) / 8, 0));
            assert(d.out[0].bytes == (size_t)(window[i - 1] + window[i]) / 4 * sizeof(int16_t));
        }
        assert(!d.hold_n);   // the last window has a long one after it: nothing lies past its centre
        assert(h_movie_Flush(self) == 0);
        for (int i = 0; i < 3; i++) md_vorbis(&d, audio[i].data, (audio[i].bits + 7) / 8, 0);
        assert(d.hold_n);    // the long window before a short one left samples behind
        assert(h_movie_Flush(self) == 0 && !d.hold_n && !d.vb_prev);
    }
    puts("Vorbis movie sound: outputs as long as the specification says at a window change");
}
// An output takes the values asked for and leaves the rest for the next one; at most what is kept
static void vorbis_split(void) {
    static mdec_t d = { .type = MD_TYPE_VORBIS, .nout = MD_NOUT, .started = 1 };
    d.hold_cap = 1472 + 128; d.hold = malloc(d.hold_cap * sizeof *d.hold); d.hold_n = d.hold_cap;
    for (size_t i = 0; i < d.hold_n; i++) d.hold[i] = (int16_t)i;
    assert(md_vorbis_emit(&d, 0, 1024) && d.out[0].bytes == 1024 * sizeof *d.hold && d.hold_n == 576);
    assert(((int16_t *)d.out[0].frm)[1023] == 1023 && d.hold[0] == 1024);
    assert(md_vorbis_emit(&d, 0, 1024) && d.out[0].bytes == 576 * sizeof *d.hold && !d.hold_n);
    assert(!md_vorbis_emit(&d, 0, 1024));
    puts("Vorbis movie sound: an output takes the length asked for and leaves the rest");
}
// SDK 1 exports these three getters without const. Later SDKs export the const overloads.
typedef struct { char bytes[16]; size_t used; } test_buffer;
static void *buffer_data(const void *buf) { return (void *)((const test_buffer *)buf)->bytes; }
static size_t buffer_size(const void *buf) { return ((const test_buffer *)buf)->used; }
static size_t buffer_capacity(const void *buf) { return sizeof ((const test_buffer *)buf)->bytes; }
static void unused_export(void) { abort(); }
static int exports_const, exports_mutable, mutable_lookups;
void *guest_sym(const char *name) {
    static const struct { const char *modern, *early; void *fn; } getters[] = {
        {"_ZNK5movie6Buffer4DataEv", "_ZN5movie6Buffer4DataEv", buffer_data},
        {"_ZNK5movie6Buffer8CapacityEv", "_ZN5movie6Buffer8CapacityEv", buffer_capacity},
        {"_ZNK5movie6Buffer4SizeEv", "_ZN5movie6Buffer4SizeEv", buffer_size},
    };
    for (size_t i = 0; i < sizeof getters / sizeof *getters; i++) {
        if (!strcmp(name, getters[i].modern)) return exports_const ? getters[i].fn : NULL;
        if (!strcmp(name, getters[i].early)) { mutable_lookups++; return exports_mutable ? getters[i].fn : NULL; }
    }
    return unused_export;  // the other required SDK methods exist but this test never calls them
}
static void movie_buffer_exports(void) {
    test_buffer buf = {.bytes = "frame", .used = 5};
    for (int sdk = 1; sdk <= 3; sdk++) {  // mutable only, const only, both
        exports_const = sdk & 2; exports_mutable = sdk & 1; mutable_lookups = 0;
        memset(&G, 0, sizeof G);
        md_syms();
        assert(G.data(&buf) == buf.bytes && G.size(&buf) == 5 && G.cap(&buf) == 16);
        assert(mutable_lookups == (exports_const ? 0 : 3));
    }
    memset(&G, 0, sizeof G);
}

// md_rgba in bands on several threads (pictures of 1280x720 and up) writes the same bytes as one pass over the whole picture: a synthetic picture of noise,
// limited and full range, a width not a multiple of 16 and an odd height, and a picture smaller than its target (the padding is written once, by the first band)
static void rgba_bands(int w, int h, int tw, int th, int full) {
    vpx_image_t im; memset(&im, 0, sizeof im);
    im.d_w = (unsigned)w; im.d_h = (unsigned)h; im.range = full ? VPX_CR_FULL_RANGE : VPX_CR_STUDIO_RANGE; im.cs = full ? VPX_CS_BT_601 : VPX_CS_BT_709;
    int cw = (w + 1) / 2, ch = (h + 1) / 2; uint8_t *y = malloc((size_t)w * h), *u = malloc((size_t)cw * ch), *v = malloc((size_t)cw * ch);
    uint32_t r = 12345u; for (size_t i = 0; i < (size_t)w * h; i++) { r = r * 1103515245u + 12345u; y[i] = (uint8_t)(r >> 16); }
    for (size_t i = 0; i < (size_t)cw * ch; i++) { r = r * 1103515245u + 12345u; u[i] = (uint8_t)(r >> 16); v[i] = (uint8_t)(r >> 24); }
    im.planes[0] = y; im.planes[1] = u; im.planes[2] = v; im.stride[0] = w; im.stride[1] = im.stride[2] = cw;
    uint8_t *a = malloc((size_t)tw * th * 4), *b = malloc((size_t)tw * th * 4);
    memset(a, 0x55, (size_t)tw * th * 4); memset(b, 0xaa, (size_t)tw * th * 4);
    md_rgba(&im, a, tw, th);               // in bands when the target is large enough
    md_rgba_band(&im, b, tw, th, 0, th);   // one pass
    assert(!memcmp(a, b, (size_t)tw * th * 4));
    free(y); free(u); free(v); free(a); free(b);
}
// The first md_rgba calls come from several threads at once (a game may start movies on more than one thread): the settings it reads at first use
// (DM_MOVIE_RGBA_THREADS, DM_MOVIE_RGBA_NEON) are set once, before any caller reads them, and every caller still gets the one-pass bytes. Run first in main, so
// these are the process's first calls; the test is built with ThreadSanitizer, which reports a racy first use
enum { FIRST_USERS = 4 };
static struct { pthread_mutex_t mu; pthread_cond_t cv; int waiting, go; const vpx_image_t *im; uint8_t *out[FIRST_USERS]; } g_first = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER};
static void *first_user(void *arg) {
    int k = (int)(intptr_t)arg;
    pthread_mutex_lock(&g_first.mu);   // Apple has no pthread_barrier: all four wait here, then start together
    if (++g_first.waiting == FIRST_USERS) { g_first.go = 1; pthread_cond_broadcast(&g_first.cv); }
    while (!g_first.go) pthread_cond_wait(&g_first.cv, &g_first.mu);
    pthread_mutex_unlock(&g_first.mu);
    md_rgba(g_first.im, g_first.out[k], 2560, 1440);
    return NULL;
}
static void rgba_first_use_concurrent(void) {
    const int w = 2560, h = 1440, cw = w / 2, ch = h / 2;
    vpx_image_t im; memset(&im, 0, sizeof im);
    im.d_w = (unsigned)w; im.d_h = (unsigned)h; im.range = VPX_CR_STUDIO_RANGE; im.cs = VPX_CS_BT_709;
    uint8_t *y = malloc((size_t)w * h), *u = malloc((size_t)cw * ch), *v = malloc((size_t)cw * ch);
    uint32_t r = 777u; for (size_t i = 0; i < (size_t)w * h; i++) { r = r * 1103515245u + 12345u; y[i] = (uint8_t)(r >> 16); }
    for (size_t i = 0; i < (size_t)cw * ch; i++) { r = r * 1103515245u + 12345u; u[i] = (uint8_t)(r >> 16); v[i] = (uint8_t)(r >> 24); }
    im.planes[0] = y; im.planes[1] = u; im.planes[2] = v; im.stride[0] = w; im.stride[1] = im.stride[2] = cw;
    g_first.im = &im;
    pthread_t th[FIRST_USERS];
    for (int k = 0; k < FIRST_USERS; k++) { g_first.out[k] = malloc((size_t)w * h * 4); assert(!pthread_create(&th[k], NULL, first_user, (void *)(intptr_t)k)); }
    for (int k = 0; k < FIRST_USERS; k++) pthread_join(th[k], NULL);
    uint8_t *ref = malloc((size_t)w * h * 4); md_rgba_band(&im, ref, w, h, 0, h);
    for (int k = 0; k < FIRST_USERS; k++) { assert(!memcmp(g_first.out[k], ref, (size_t)w * h * 4)); free(g_first.out[k]); }
    free(ref); free(y); free(u); free(v);
    puts("md_rgba: four threads' concurrent first calls each match one pass");
}
// libvpx's row-MT setup when an allocation fails (Swap2 15b6e73): every vpx_* allocation is counted
// here (the archive's vpx_mem.o is not linked, all four are defined), and each one of the first decode's is made to fail in turn
static _Atomic int vpx_alloc_seq, vpx_fail_at, vpx_live;
void *vpx_memalign(size_t align, size_t size) {
    int seq = atomic_fetch_add_explicit(&vpx_alloc_seq, 1, memory_order_relaxed) + 1;
    int fa = atomic_load_explicit(&vpx_fail_at, memory_order_relaxed);
    if (fa > 0 && seq == fa) return NULL;
    size_t a = align < sizeof(void *) ? sizeof(void *) : align;
    while (a & (a - 1)) a++;
    void *p = NULL;
    if (posix_memalign(&p, a, size ? size : 1) != 0) return NULL;
    atomic_fetch_add_explicit(&vpx_live, 1, memory_order_relaxed);
    return p;
}
void *vpx_malloc(size_t size) { return vpx_memalign(sizeof(void *), size); }
void *vpx_calloc(size_t num, size_t size) {
    if (num && size > SIZE_MAX / num) return NULL;
    size_t n = num * size;
    void *p = vpx_memalign(sizeof(void *), n);
    if (p && n) memset(p, 0, n);
    return p;
}
void vpx_free(void *memblk) {
    if (!memblk) return;
    atomic_fetch_sub_explicit(&vpx_live, 1, memory_order_relaxed);
    free(memblk);
}
static void vp9_open(vpx_codec_ctx_t *ctx) {   // as md_vpx opens it, on one thread: row-MT on
    vpx_codec_dec_cfg_t cfg = { .threads = 1, .w = 16, .h = 16 };
    assert(vpx_codec_dec_init(ctx, vpx_codec_vp9_dx(), &cfg, 0) == VPX_CODEC_OK);
    vpx_codec_control(ctx, VP9D_SET_ROW_MT, 1);
}
static void vp9_row_mt_oom(void) {
    vpx_codec_ctx_t ctx;
    assert(atomic_load(&vpx_live) == 0);
    vp9_open(&ctx);
    atomic_store(&vpx_alloc_seq, 0);
    assert(vpx_codec_decode(&ctx, vp9, sizeof vp9, NULL, 0) == VPX_CODEC_OK);
    int total = atomic_load(&vpx_alloc_seq);
    vpx_codec_destroy(&ctx);
    assert(total > 10 && atomic_load(&vpx_live) == 0);
    // Upstream's case (nxnative #4296): dqcoeff[1] failed, num_sbs stayed set with recon_map NULL, and the next same-size frame crashed in memset(recon_map)
    int saw_mutex = 0, saw_cond = 0, saw_dqcoeff = 0, saw_eob = 0, saw_part = 0, saw_recon = 0, saw_thread = 0, saw_jobq = 0, saw_twd = 0;
    int base = -1, tested = 0;
    for (int fail = 1; fail <= total && !saw_twd; fail++) {
        // the first packet runs out of memory, then the same key frame decodes on the same decoder
        vp9_open(&ctx);
        atomic_store(&vpx_alloc_seq, 0); atomic_store(&vpx_fail_at, fail);
        vpx_codec_err_t e = vpx_codec_decode(&ctx, vp9, sizeof vp9, NULL, 0);
        atomic_store(&vpx_fail_at, 0);
        assert(e == VPX_CODEC_MEM_ERROR);
        const char *detail = vpx_codec_error_detail(&ctx);
        int row_mt = 0;
        #define SAW(text, n, member) if (detail && strstr(detail, text)) { n++; row_mt |= member; }
        SAW("recon_sync_mutex", saw_mutex, 1) SAW("recon_sync_cond", saw_cond, 1) SAW("dqcoeff[plane]", saw_dqcoeff, 1) SAW("eob[plane]", saw_eob, 1)
        SAW("row_mt_worker_data->partition", saw_part, 1) SAW("row_mt_worker_data->recon_map", saw_recon, 1) SAW("row_mt_worker_data->thread_data", saw_thread, 1)
        SAW("jobq_buf", saw_jobq, 0) SAW("tile_worker_data", saw_twd, 0)
        #undef SAW
        if (row_mt) {   // what vp9_dec_alloc_row_mt_mem had allocated is freed at once
            int live = atomic_load(&vpx_live);
            if (base < 0) base = live; else assert(live == base);
        }
        assert(vpx_codec_decode(&ctx, vp9, sizeof vp9, NULL, 0) == VPX_CODEC_OK);
        vpx_codec_iter_t it = NULL;
        vpx_image_t *im = vpx_codec_get_frame(&ctx, &it);
        assert(im && im->fmt == VPX_IMG_FMT_I420 && im->d_w == 16 && im->d_h == 16);
        for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) assert(abs(im->planes[0][y * im->stride[0] + x] - 81) <= 3);
        vpx_codec_destroy(&ctx);
        assert(atomic_load(&vpx_live) == 0);
        // the first packet runs out of memory, then the decoder is destroyed: nothing leaks, no uninitialised job queue is touched
        vp9_open(&ctx);
        atomic_store(&vpx_alloc_seq, 0); atomic_store(&vpx_fail_at, fail);
        e = vpx_codec_decode(&ctx, vp9, sizeof vp9, NULL, 0);
        atomic_store(&vpx_fail_at, 0);
        assert(e == VPX_CODEC_MEM_ERROR);
        vpx_codec_destroy(&ctx);
        assert(atomic_load(&vpx_live) == 0);
        tested++;
    }
    assert(saw_mutex == 1 && saw_cond == 1 && saw_dqcoeff == 3 && saw_eob == 3 && saw_part == 1 && saw_recon == 1 && saw_thread == 1 && saw_jobq == 1 && saw_twd == 1);
    printf("VP9 row-MT out of memory: %d allocation failures rolled back, then a retry and a destroy without leaks\n", tested);
}
int main(void) {
    rgba_first_use_concurrent();   // first: the process's first md_rgba calls
    movie_buffer_exports();
    playing();
    vorbis_flush();
    aac_flush(2); aac_flush(6);
    vorbis_window_change();
    vorbis_split();
    int w = 0, h = 0;
    assert(!vp8_size(vp8, 9, &w, &h));
    assert(vp8_size(vp8, sizeof vp8, &w, &h) && w == 16 && h == 16);
    for (int format = MD_FMT_ABGR; format <= MD_FMT_NV12; format++) {
        decode(3, format, vp9, sizeof vp9);
        decode(2, format, vp8, sizeof vp8);
    }
    rgba_bands(2560, 1440, 2560, 1440, 0); rgba_bands(1921, 1081, 1921, 1081, 1); rgba_bands(1280, 720, 1920, 1080, 0); rgba_bands(320, 240, 320, 240, 1);
    vp9_row_mt_oom();
    puts("VP8 and VP9 key frames: NV12 and RGBA pixels match; md_rgba in bands matches one pass");
}
