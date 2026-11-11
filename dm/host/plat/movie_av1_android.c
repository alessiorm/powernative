// AV1 for the nn::codec decoders (hle_movie_av1.h) on Android: the phone's AMediaCodec "video/av01" decoder (the Tensor's hardware one, or the platform's dav1d), ByteBuffer
// output asked as NV12 and copied out through the output format's stride, slice height and crop (av_android.h), as movie_avc_android.c does for H.264. Ocarina of Time's intro
// and title movies are AV1. The sequence header comes in the stream (every key frame carries one, AV1 5.5): the decoder starts at the first temporal unit that has one.
// MediaCodec is asynchronous inside while mav1_decode is synchronous: a call waits briefly for a picture and hands out the oldest one it has.
// shortcut: pictures still inside the decoder when the stream ends are not taken out (the interface has no flush), so a movie may lose its last few frames; upgrade with an end-of-stream drain in hle_codec_video.c
#include "../hle.h"
#include "../hle_movie_av1.h"
#include "../android/av_android.h"
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#define QMAX 8
struct mav1 {
    AMediaCodec *c; char name[64];
    nx_yuv_layout L; int bt709, full;
    struct { uint8_t *nv12; int w, h; } q[QMAX]; int nq;
    uint8_t *shown; int shown_w, shown_h;   // the picture mav1_decode handed out: valid until the next call
    int64_t pts;
    int red, red_fmt;
};

mav1 *mav1_new(void) { mav1 *a = calloc(1, sizeof *a); if (!a) die("movie: AV1 decoder allocation failed"); return a; }
const char *mav1_backend(const mav1 *a) { return a->c ? a->name : "AMediaCodec"; }
static void close_codec(mav1 *a) {
    if (a->c) { AMediaCodec_stop(a->c); AMediaCodec_delete(a->c); a->c = NULL; }
    for (int i = 0; i < a->nq; i++) free(a->q[i].nv12);
    a->nq = 0;
}
void mav1_reset(mav1 *a) { close_codec(a); }   // a new stream (maybe of another size) makes a new decoder at its sequence header
void mav1_free(mav1 *a) { if (a) { close_codec(a); free(a->shown); free(a); } }
int mav1_av1c(const uint8_t *obu, size_t n, uint8_t c[4], int *w, int *h) { (void)obu; (void)n; (void)c; (void)w; (void)h; return 0; }   // VideoToolbox's record: MediaCodec does not need it

static int has_sequence_header(const uint8_t *p, size_t n) {   // the temporal unit's OBUs (low-overhead format: each with its size)
    size_t i = 0;
    while (i < n) {
        unsigned h = p[i], type = h >> 3 & 15; size_t at = i + (h & 4 ? 2 : 1);
        if (type == 1) return 1;
        if (!(h & 2)) return 0;   // no size field: the rest of the unit is this OBU
        uint64_t size = 0; size_t k = 0;
        for (; at + k < n && k < 8; k++) { size |= (uint64_t)(p[at + k] & 0x7f) << (k * 7); if (!(p[at + k] & 0x80)) break; }
        if (at + k >= n || size > n - (at + k + 1)) return 0;
        i = at + k + 1 + (size_t)size;
    }
    return 0;
}
static int open_codec(mav1 *a) {
    a->c = AMediaCodec_createDecoderByType("video/av01");
    if (!a->c) { if (!a->red++) LOG("[RED] movie: the phone has no AV1 decoder (video/av01): the movie shows nothing"); return 0; }
    AMediaFormat *f = AMediaFormat_new();
    AMediaFormat_setString(f, AMEDIAFORMAT_KEY_MIME, "video/av01");
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_WIDTH, 1920); AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_HEIGHT, 1080);   // the stream's own size comes as an output format change
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_COLOR_FORMAT, 21);   // COLOR_FormatYUV420SemiPlanar: NV12 in the ByteBuffer
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_MAX_INPUT_SIZE, 4 << 20);
    media_status_t st = AMediaCodec_configure(a->c, f, NULL, NULL, 0);
    AMediaFormat_delete(f);
    if (st == AMEDIA_OK) st = AMediaCodec_start(a->c);
    if (st != AMEDIA_OK) { if (!a->red++) LOG("[RED] movie: AMediaCodec refuses the AV1 configuration (%d): the movie shows nothing", (int)st); AMediaCodec_delete(a->c); a->c = NULL; return 0; }
    char *name = NULL; AMediaCodec_getName(a->c, &name); snprintf(a->name, sizeof a->name, "%s", name ? name : "AMediaCodec"); if (name) AMediaCodec_releaseName(a->c, name);
    a->L = (nx_yuv_layout){NXYUV_NV12, 1920, 1080, 0, 0, 1920, 1080}; a->bt709 = 1; a->full = 0;
    LOG("[movie] AV1: %s decoding", a->name);
    return 1;
}
static void out_format(mav1 *a) {
    AMediaFormat *f = AMediaCodec_getOutputFormat(a->c); int32_t v, w = a->L.cw, h = a->L.ch, stride, slice, cf = 21;
    AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_WIDTH, &w); AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_HEIGHT, &h);
    AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_COLOR_FORMAT, &cf);
    if (!AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_STRIDE, &stride) || stride < w) stride = w;
    if (!AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_SLICE_HEIGHT, &slice) || slice < h) slice = h;
    int32_t l = 0, t = 0, r = w - 1, b = h - 1;
    if (!AMediaFormat_getRect(f, AMEDIAFORMAT_KEY_DISPLAY_CROP, &l, &t, &r, &b)) {
        AMediaFormat_getInt32(f, "crop-left", &l); AMediaFormat_getInt32(f, "crop-top", &t); AMediaFormat_getInt32(f, "crop-right", &r); AMediaFormat_getInt32(f, "crop-bottom", &b);
    }
    if (l < 0 || t < 0 || r < l || b < t || r >= stride || b >= slice) { l = t = 0; r = w - 1; b = h - 1; }
    a->L = (nx_yuv_layout){nx_yuv_kind(cf), stride, slice, l, t, r - l + 1, b - t + 1};
    a->bt709 = a->L.ch >= 720; if (AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_COLOR_STANDARD, &v)) a->bt709 = v == 1;   // COLOR_STANDARD_BT709
    a->full = AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_COLOR_RANGE, &v) && v == 1;      // COLOR_RANGE_FULL
    AMediaFormat_delete(f);
    if (a->L.kind == NXYUV_NONE && !a->red_fmt++) LOG("[RED] movie: %s outputs colour format %#x, which the host cannot read: no pictures", a->name, cf);
    LOG("[movie] AV1 output: %d×%d (crop %d,%d %d×%d), stride %d, slice height %d, colour format %#x", w, h, l, t, a->L.cw, a->L.ch, stride, slice, cf);
}
static void keep_picture(mav1 *a, const uint8_t *p, size_t n) {
    nx_yuv_layout L = a->L;
    if (L.kind == NXYUV_NONE) return;
    if (n < nx_yuv_bytes(&L) && L.slice > L.ct + L.ch) L.slice = L.ct + L.ch;   // a decoder whose slice height overstates its buffer: try the picture's own height
    int W = (L.cw + 1) & ~1, H = (L.ch + 1) & ~1;
    uint8_t *f = malloc((size_t)W * H * 3 / 2); if (!f) return;
    if (nx_yuv_to_nv12(p, n, &L, f)) { free(f); if (!a->red_fmt++) LOG("[RED] movie: %s gave a %zu-byte picture, smaller than its format", a->name, n); return; }
    if (a->nq == QMAX) { free(a->q[0].nv12); memmove(a->q, a->q + 1, --a->nq * sizeof a->q[0]); }
    a->q[a->nq].nv12 = f; a->q[a->nq].w = W; a->q[a->nq].h = H; a->nq++;
}
static void drain(mav1 *a, int64_t wait_us) {
    while (a->c) {
        AMediaCodecBufferInfo info; ssize_t i = AMediaCodec_dequeueOutputBuffer(a->c, &info, wait_us);
        if (i == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) { out_format(a); continue; }
        if (i == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
        if (i < 0) return;
        wait_us = 0;
        size_t sz = 0; uint8_t *b = AMediaCodec_getOutputBuffer(a->c, (size_t)i, &sz);
        if (b && info.size > 0 && (size_t)info.offset + (size_t)info.size <= sz) keep_picture(a, b + info.offset, (size_t)info.size);
        AMediaCodec_releaseOutputBuffer(a->c, (size_t)i, false);
    }
}
// shortcut: Ocarina of Time's movies go through its movie network, which is skipped on the PowerVR (vka_draw.c DM_VK_CS_SKIP): they would play black for minutes.
// Refused pictures end each movie at once (the game goes on, as before AV1 decoding). DM_AV1=1 decodes them; upgrade when the network runs, or its output is replaced
static int movies_off(void) { const char *e = getenv("DM_AV1"); return e && *e ? *e == '0' : DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000); }
int mav1_decode(mav1 *a, const uint8_t *data, size_t n, mav1_picture *out) {
    if (movies_off()) { if (!a->red++) LOG("[RED] movie: AV1 movies off for this game (DM_AV1=1 decodes them): the movie ends at once"); return -1; }
    if (!a->c) { if (!has_sequence_header(data, n)) return 0; if (!open_codec(a)) return -1; }
    ssize_t i = -1;
    for (int k = 0; k < 50 && i < 0; k++) { i = AMediaCodec_dequeueInputBuffer(a->c, 10000); if (i < 0) drain(a, 10000); }   // a full decoder frees inputs only when its outputs are taken
    if (i < 0) { if (!a->red++) LOG("[RED] movie: %s takes no input (first case): a packet is dropped", a->name); return -1; }
    size_t cap = 0; uint8_t *b = AMediaCodec_getInputBuffer(a->c, (size_t)i, &cap);
    if (!b || n > cap) { AMediaCodec_queueInputBuffer(a->c, (size_t)i, 0, 0, 0, 0); if (!a->red++) LOG("[RED] movie: AV1 temporal unit of %zu bytes, the input buffer has %zu", n, cap); return -1; }
    memcpy(b, data, n);
    a->pts += 33333;   // MediaCodec wants increasing times; the caller keeps the packet's own
    if (AMediaCodec_queueInputBuffer(a->c, (size_t)i, 0, n, (uint64_t)a->pts, 0) != AMEDIA_OK) { if (!a->red++) LOG("[RED] movie: AV1 packet not queued (first case)"); return -1; }
    drain(a, a->nq ? 0 : 20000);
    if (!a->nq) return 0;
    free(a->shown); a->shown = a->q[0].nv12; a->shown_w = a->q[0].w; a->shown_h = a->q[0].h;
    memmove(a->q, a->q + 1, --a->nq * sizeof a->q[0]);
    *out = (mav1_picture){a->shown, a->shown + (size_t)a->shown_w * a->shown_h, (size_t)a->shown_w, (size_t)a->shown_w, a->shown_w, a->shown_h, a->bt709 ? 2 : 1, a->full};
    return 1;
}

// Frame-parallel dav1d (BananaNative v0.3.1's hle_movie_av1.c, profile av1_decoder dav1d): not in this decoder, which decodes one packet at a time on AMediaCodec.
// shortcut: never asynchronous here, so hle_codec_video.c keeps calling mav1_decode; port hle_movie_av1.c's frame-parallel path if a profile's av1_decoder dav1d is needed on Android
int mav1_async(const mav1 *a) { (void)a; return 0; }
int mav1_send(mav1 *a, const uint8_t *data, size_t n, int64_t ts, mav1_emit emit, void *ctx) { (void)a; (void)data; (void)n; (void)ts; (void)emit; (void)ctx; return 0; }
int mav1_flush(mav1 *a, mav1_emit emit, void *ctx) { (void)a; (void)emit; (void)ctx; return 0; }
