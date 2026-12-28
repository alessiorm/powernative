// H.264 for the movie and video codec decoders (hle_movie_avc.h) where the system gives no decoder of its own (the Linux host: linux/host/CMakeLists.txt, NX_FFMPEG):
// FFmpeg's libavcodec, its software "h264" decoder, built with nothing else in it (linux/build-ffmpeg.sh). The interface is the one hle_movie_avc.c gives on VideoToolbox
// and plat/movie_avc_android.c on MediaCodec: SPS / PPS from Configure (csd-0 / csd-1, Annex B) or the avcC box, or from the stream; one access unit per mavc_decode;
// pictures in presentation order from mavc_take, all of them with flush.
// libavcodec reorders by itself (its pictures come in presentation order, late by the stream's reorder depth), takes parameter sets in the stream, and makes a new
// decoder state of its own when they change: so they are sent in band, before the next access unit, whenever they are new, and one context lasts the decoder's life.
// The pictures are the stream's own 8-bit 4:2:0 planes, copied into tight NV12: their matrix and range are what the SPS says (nx_avc_pick_colour with no decoder answer)
#include "../dm.h"
#include "../hle_movie_avc.h"
#include "../android/av_android.h"
#include <libavcodec/avcodec.h>
#include <libavutil/pixfmt.h>

#define QMAX 16
struct mavc {
    uint8_t sps[512], pps[512]; int nsps, npps, dirty;
    AVCodecContext *c; AVPacket *pkt; AVFrame *fr;
    nx_avc_colour col;   // the SPS's VUI colour signal
    struct { uint8_t *nv12; int w, h; int64_t pts; } q[QMAX]; int nq;
    int eos_sent, ph;   // ph: the height of the last picture, for mavc_bt709 before the caller knows it
    uint8_t *au; size_t aucap;
    int red, red_fmt, rgba;
};

mavc *mavc_new(void) {
    mavc *a = calloc(1, sizeof *a); if (!a) die("movie: AVC decoder allocation failed");
    a->col.matrix = a->col.full = -1; return a;
}
int mavc_bt709(const mavc *a, int h) { int b, f; nx_avc_pick_colour(&a->col, -1, -1, a->ph > 0 ? a->ph : h, &b, &f); return b; }
int mavc_full(const mavc *a) { int b, f; nx_avc_pick_colour(&a->col, -1, -1, 0, &b, &f); return f; }
void mavc_drop(mavc *a) {
    for (int i = 0; i < a->nq; i++) free(a->q[i].nv12);
    a->nq = 0;
    if (a->c) avcodec_flush_buffers(a->c);   // the decoder's own pictures belong to the old position too
    a->eos_sent = 0; a->dirty = 1;           // (the parameter sets go in again with the next access unit: a seek may land in another sequence)
}
void mavc_free(mavc *a) {
    if (!a) return;
    mavc_drop(a); avcodec_free_context(&a->c); av_packet_free(&a->pkt); av_frame_free(&a->fr); free(a->au); free(a);
}
int mavc_queued(const mavc *a) { return a->nq; }
void mavc_set_rgba(mavc *a) { if (a) a->rgba = 1; }   // converted at mavc_take: the decoder stays as it is

static void keep_ps(mavc *a, const uint8_t *nal, size_t n) {
    int t = nal[0] & 31; uint8_t *dst = t == 7 ? a->sps : a->pps; int *dn = t == 7 ? &a->nsps : &a->npps;
    if (n > sizeof a->sps) { if (!a->red++) LOG("[RED] movie: AVC parameter set of %zu bytes, too long", n); return; }
    if ((size_t)*dn == n && !memcmp(dst, nal, n)) return;
    memcpy(dst, nal, n); *dn = (int)n; a->dirty = 1;
    if (t == 7) { int w, h; avc_sps_read(nal, n, &w, &h, &a->col); }
}
// NAL units of p, an Annex B byte stream, as hle_movie_avc.c's each_nal: 0 = p does not begin with a start code (zero bytes before it allowed), and fn saw nothing. Length prefixes
// are not taken as a fallback: a 4-byte length from 256 to 511 begins 00 00 01, so a packet's framing cannot be told from its bytes, and the SDK's demuxer hands over Annex B
static size_t next_sc(const uint8_t *p, size_t n, size_t i) { for (; i + 3 <= n; i++) if (!p[i] && !p[i + 1] && p[i + 2] == 1) return i; return n; }
static int each_nal(const uint8_t *p, size_t n, void (*fn)(void *, const uint8_t *, size_t), void *ctx) {
    size_t s = next_sc(p, n, 0);
    if (s == n) return 0;
    for (size_t i = 0; i < s; i++) if (p[i]) return 0;
    while (s < n) {
        size_t b = s + 3, e = next_sc(p, n, b), end = e;
        while (end > b && !p[end - 1]) end--;
        if (end > b) fn(ctx, p + b, end - b);
        s = e;
    }
    return 1;
}
static void ps_only(void *ctx, const uint8_t *nal, size_t n) { int t = nal[0] & 31; if (t == 7 || t == 8) keep_ps(ctx, nal, n); }
void mavc_param_sets(mavc *a, const uint8_t *p, size_t n) {
    if (!each_nal(p, n, ps_only, a) && !a->red++) LOG("[RED] movie: AVC parameter sets without an Annex B start code (%zu bytes), not taken", n);
}
void mavc_avcc(mavc *a, const uint8_t *p, size_t n) {
    if (n < 7 || p[0] != 1) { if (!a->red++) LOG("[RED] movie: unrecognized avcC record (%zu bytes, version %d)", n, n ? p[0] : -1); return; }
    size_t i = 5;
    for (int set = 0; set < 2 && i < n; set++) {
        int cnt = set ? p[i] : p[i] & 31; i++;
        for (int k = 0; k < cnt && i + 2 <= n; k++) { size_t len = (size_t)p[i] << 8 | p[i + 1]; i += 2; if (len > n - i) return; if (len) keep_ps(a, p + i, len); i += len; }
    }
}

static int open_codec(mavc *a) {
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) { if (!a->red++) LOG("[RED] movie: this libavcodec has no H.264 decoder, no pictures"); return 0; }
    a->c = avcodec_alloc_context3(codec); a->pkt = av_packet_alloc(); a->fr = av_frame_alloc();
    if (!a->c || !a->pkt || !a->fr) die("movie: AVC decoder allocation failed");
    a->c->thread_type = FF_THREAD_SLICE; a->c->thread_count = 4;   // slices only: frame threads would hold each picture back by a frame per thread
    int e = avcodec_open2(a->c, codec, NULL);
    if (e < 0) { if (!a->red++) LOG("[RED] movie: libavcodec does not open its H.264 decoder (%d), no pictures", e); avcodec_free_context(&a->c); return 0; }
    LOG("[movie] AVC: libavcodec %s decoding, profile %d", av_version_info(), a->nsps > 1 ? a->sps[1] : 0);
    return 1;
}
// One decoded picture into the queue as tight NV12 of even size (the last column or row repeated for an odd one)
static void keep_picture(mavc *a, const AVFrame *f) {
    if (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) {
        if (!a->red_fmt++) LOG("[RED] movie: AVC pictures of pixel format %d (not 8-bit 4:2:0), which the host cannot read: no pictures", f->format);
        return;
    }
    int w = f->width, h = f->height, W = (w + 1) & ~1, H = (h + 1) & ~1, cw = (w + 1) / 2, chh = (h + 1) / 2;
    if (w <= 0 || h <= 0) return;
    uint8_t *d = malloc((size_t)W * H * 3 / 2); if (!d) return;
    for (int r = 0; r < H; r++) {
        const uint8_t *s = f->data[0] + (ptrdiff_t)f->linesize[0] * (r < h ? r : h - 1); uint8_t *o = d + (size_t)r * W;
        memcpy(o, s, (size_t)w); if (W > w) o[w] = s[w - 1];
    }
    for (int r = 0; r < H / 2; r++) {
        int sr = r < chh ? r : chh - 1;
        const uint8_t *u = f->data[1] + (ptrdiff_t)f->linesize[1] * sr, *v = f->data[2] + (ptrdiff_t)f->linesize[2] * sr; uint8_t *o = d + (size_t)W * H + (size_t)r * W;
        for (int x = 0; x < W / 2; x++) { int sx = x < cw ? x : cw - 1; o[2 * x] = u[sx]; o[2 * x + 1] = v[sx]; }
    }
    if (a->nq == QMAX) { if (!a->red++) LOG("[RED] movie: AVC picture queue full, dropping the oldest picture"); free(a->q[0].nv12); memmove(a->q, a->q + 1, --a->nq * sizeof a->q[0]); }
    if (!a->ph) LOG("[movie] AVC output: %d×%d, %s %s range (SPS matrix %d range %d)", w, h, mavc_bt709(a, h) ? "BT.709" : "BT.601", mavc_full(a) ? "full" : "limited", a->col.matrix, a->col.full);
    a->ph = h;
    a->q[a->nq].nv12 = d; a->q[a->nq].w = W; a->q[a->nq].h = H; a->q[a->nq].pts = f->pts; a->nq++;
}
static void drain(mavc *a) { while (a->c && avcodec_receive_frame(a->c, a->fr) >= 0) { keep_picture(a, a->fr); av_frame_unref(a->fr); } }

typedef struct { mavc *a; size_t len; int picture; } au_ctx;
static void au_put(au_ctx *c, const uint8_t *nal, size_t n) {
    mavc *a = c->a; size_t need = c->len + 4 + n + AV_INPUT_BUFFER_PADDING_SIZE;
    if (need > a->aucap) { a->aucap = need * 2; a->au = realloc(a->au, a->aucap); if (!a->au) die("movie: AVC buffer allocation failed"); }
    uint8_t *o = a->au + c->len; o[0] = o[1] = o[2] = 0; o[3] = 1; memcpy(o + 4, nal, n); c->len += 4 + n;
}
static void au_add(void *ctx, const uint8_t *nal, size_t n) {   // the access unit in Annex B, without its parameter sets (kept, and sent when they are new)
    au_ctx *c = ctx; int t = nal[0] & 31;
    if (t == 7 || t == 8) { keep_ps(c->a, nal, n); return; }
    if (t == 9) return;
    if (t >= 1 && t <= 5) c->picture = 1;
    au_put(c, nal, n);
}
int mavc_decode(mavc *a, const uint8_t *p, int n, int64_t pts_us) {
    au_ctx c = {a, 0, 0}, body;
    if (n > 0 && !each_nal(p, (size_t)n, ps_only, a)) { if (!a->red++) LOG("[RED] movie: AVC packet without an Annex B start code (%d bytes), not decoded", n); return -1; }
    if (n <= 0) return 0;
    if (!a->nsps || !a->npps) { if (!a->red++) LOG("[RED] movie: AVC has no SPS / PPS, no pictures"); return -1; }
    if (!a->c && !open_codec(a)) return -1;
    if (a->eos_sent) { avcodec_flush_buffers(a->c); a->eos_sent = 0; a->dirty = 1; }   // packets after the end of a stream without a seek: a new stream
    if (a->dirty) { au_put(&c, a->sps, (size_t)a->nsps); au_put(&c, a->pps, (size_t)a->npps); }
    body = c; each_nal(p, (size_t)n, au_add, &body);
    if (body.len == c.len) return 0;   // parameter sets only: they go with the next access unit
    a->dirty = 0;
    memset(a->au + body.len, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    a->pkt->data = a->au; a->pkt->size = (int)body.len; a->pkt->pts = a->pkt->dts = pts_us < 0 ? 0 : pts_us;
    int e = avcodec_send_packet(a->c, a->pkt);
    if (e == AVERROR(EAGAIN)) { drain(a); e = avcodec_send_packet(a->c, a->pkt); }
    if (e < 0) { if (!a->red++) LOG("[RED] movie: libavcodec refuses an AVC access unit of %zu bytes (%d, first case)", body.len, e); return -1; }
    drain(a);
    return 0;
}
int mavc_take(mavc *a, int flush, uint8_t *dst, int w, int h, int64_t *pts_us) {
    if (a->c && !a->nq && flush && !a->eos_sent) { avcodec_send_packet(a->c, NULL); a->eos_sent = 1; drain(a); }   // every picture still inside the decoder comes out
    if (!a->nq) return 0;
    uint8_t *f = a->q[0].nv12; int pw = a->q[0].w, ph = a->q[0].h; if (pts_us) *pts_us = a->q[0].pts;
    memmove(a->q, a->q + 1, --a->nq * sizeof a->q[0]);
    int cw = pw < w ? pw : w, chh = ph < h ? ph : h;
    if (a->rgba) {   // a smaller picture is padded with opaque black, a larger one cropped
        if (cw < w || chh < h) for (size_t i = 0; i < (size_t)w * h; i++) ((uint32_t *)dst)[i] = 0xff000000u;
        uint8_t *rows = malloc((size_t)pw * 4 * chh);
        if (rows) {
            nx_nv12_to_rgba(f, f + (size_t)pw * ph, pw, chh, pw, rows, pw * 4, mavc_bt709(a, ph), mavc_full(a));
            for (int r = 0; r < chh; r++) memcpy(dst + (size_t)r * w * 4, rows + (size_t)r * pw * 4, (size_t)cw * 4);
            free(rows);
        }
    } else {
        if (cw < w || chh < h) { memset(dst, 16, (size_t)w * h); memset(dst + (size_t)w * h, 128, (size_t)w * h / 2); }
        for (int r = 0; r < chh; r++) memcpy(dst + (size_t)r * w, f + (size_t)r * pw, (size_t)cw);
        size_t uvb = (size_t)((cw + 1) & ~1); if (uvb > (size_t)w) uvb = (size_t)w;
        for (int r = 0; r < (chh + 1) / 2 && r < h / 2; r++) memcpy(dst + (size_t)w * h + (size_t)r * w, f + (size_t)pw * ph + (size_t)r * pw, uvb);
    }
    free(f);
    return 1;
}
