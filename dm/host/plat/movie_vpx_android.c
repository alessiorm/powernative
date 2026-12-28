// VP8 / VP9 for the nn::codec decoders (hle_movie_vpxhw.h) on the phone's hardware decoder: AMediaCodec "video/x-vnd.on2.vp9" / "video/x-vnd.on2.vp8", ByteBuffer output asked as
// NV12 and read through the output format's stride, slice height and crop (android/av_android.h), copied out as the I420 the codec's pools keep. libvpx on the CPU could not keep
// up with Xenoblade Chronicles X's 3840x2160 VP9 movies (2 threads: 20 s of pictures in 24-27 s; 6 threads with row multithreading kept up with the phone's big cores busy); the
// hardware decoder (Qualcomm's c2.qti.vp9.decoder) costs the CPU nothing. Only a hardware decoder is taken: Android's own software ones (c2.android.*, OMX.google.*) are libvpx.
// MediaCodec gives a picture some packets after its packet: each picture carries its packet's time (the input's presentation time), the end of a stream drains them all.
// The decoder is configured from the size Initialize gave (the stream's own comes in its first output format), with no codec-specific data: VP8 and VP9 carry everything
// in their key frames
#include "../dm.h"
#include "../hle_movie_vpxhw.h"
#include "../android/av_android.h"
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <stdatomic.h>
#ifndef NX_LINUX
#include <android/api-level.h>
#endif

#define QMAX 24          // pictures taken from the decoder and not yet given
#define PENDING_MAX 8    // packets sent since the last picture came out before a send waits for one
#define STALL 48         // packets sent in a row with no picture out (after the waits) at which the decoder is taken as failed
struct mvhw {
    AMediaCodec *c; char name[64]; int vp9, w, h;
    nx_yuv_layout L; int cs, full;   // what the output holds: its layout, and the colour space (vpx_color_space_t) and range it reports
    struct { vpx_image_t *img; int64_t ts; } q[QMAX]; int nq;
    int pending, eos_sent, eos_done;   // pending: packets sent since the last picture came out (not packets less pictures: a VP9 frame that is not shown gives none)
    const char *fail; long fail_code; int red; uint64_t pkts;   // pkts: packets of the stream (DM_CODEC_VPX_HW_FAIL)
};
static _Atomic int g_nohw;   // per codec bit (1 VP8, 2 VP9): the phone's decoder is a software one (libvpx decodes for the rest of the session)
static int soft_name(const char *n) { return !strncmp(n, "c2.android.", 11) || !strncmp(n, "OMX.google.", 11) || strstr(n, ".sw.") || strstr(n, "libvpx"); }
static int hw_on(void) { const char *e = getenv("DM_CODEC_VPX_HW"); return !(e && *e == '0'); }
const char *mvhw_name(const mvhw *m) { return m ? m->name : "libvpx"; }

mvhw *mvhw_open(int vp9, int w, int h) {
    int bit = vp9 ? 2 : 1;
    if (!hw_on() || (atomic_load(&g_nohw) & bit) || w <= 0 || h <= 0) return NULL;
    const char *mime = vp9 ? "video/x-vnd.on2.vp9" : "video/x-vnd.on2.vp8";
    AMediaCodec *c = AMediaCodec_createDecoderByType(mime);
    if (!c) { static int k; if (!k++) LOG("[codec] MediaCodec gave no %s decoder: libvpx decodes", vp9 ? "VP9" : "VP8"); return NULL; }   // none, or none free now: the next stream asks again
    char *nm = NULL, name[64]; AMediaCodec_getName(c, &nm); snprintf(name, sizeof name, "%s", nm ? nm : "MediaCodec"); if (nm) AMediaCodec_releaseName(c, nm);
    if (soft_name(name)) {
        LOG("[codec] the phone's %s decoder is %s, a software one: libvpx decodes", vp9 ? "VP9" : "VP8", name);
        AMediaCodec_delete(c); atomic_fetch_or(&g_nohw, bit); return NULL;
    }
    AMediaFormat *f = AMediaFormat_new();
    AMediaFormat_setString(f, AMEDIAFORMAT_KEY_MIME, mime);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_WIDTH, w); AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_HEIGHT, h);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_COLOR_FORMAT, 21);   // COLOR_FormatYUV420SemiPlanar: NV12 in the ByteBuffer
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_MAX_INPUT_SIZE, w * h * 3 / 4 > (1 << 20) ? w * h * 3 / 4 : 1 << 20);   // (a key frame of a 4K stream stays well under 6 MB)
    AMediaFormat_setInt32(f, "priority", 0);   // real time: the decoder runs at the clocks a playing movie needs
    media_status_t st = AMediaCodec_configure(c, f, NULL, NULL, 0);
    AMediaFormat_delete(f);
    if (st == AMEDIA_OK) st = AMediaCodec_start(c);
    if (st != AMEDIA_OK) { LOG("[RED] nn::codec: %s refuses a %dx%d %s stream (%d): libvpx decodes it", name, w, h, vp9 ? "VP9" : "VP8", (int)st); AMediaCodec_delete(c); return NULL; }
    mvhw *m = calloc(1, sizeof *m); if (!m) die("nn::codec: hardware decoder allocation failed");
    m->c = c; m->vp9 = vp9; m->w = w; m->h = h; snprintf(m->name, sizeof m->name, "%s", name);
    m->L = (nx_yuv_layout){NXYUV_NV12, w, h, 0, 0, w, h}; m->cs = VPX_CS_UNKNOWN; m->full = 0;
    LOG("[codec] %s (hardware) decoding %dx%d %s", name, w, h, vp9 ? "VP9" : "VP8");
    return m;
}
static void q_clear(mvhw *m) { for (int i = 0; i < m->nq; i++) vpx_img_free(m->q[i].img); m->nq = 0; }
void mvhw_free(mvhw *m) { if (!m) return; q_clear(m); if (m->c) { AMediaCodec_stop(m->c); AMediaCodec_delete(m->c); } free(m); }
// DM_CODEC_VPX_HW_FAIL=flush (a diagnostic): every flush is taken as refused (flush_codec), to check the way a refused one goes
static int fail_flush(void) { const char *e = getenv("DM_CODEC_VPX_HW_FAIL"); return e && !strcmp(e, "flush"); }
// A refused flush leaves MediaCodec's state unknown (packets and pictures of the old stream may still be inside): the decoder is taken as failed, not reused
static int flush_codec(mvhw *m) {
    media_status_t st = fail_flush() ? AMEDIA_ERROR_UNKNOWN : AMediaCodec_flush(m->c);
    if (st == AMEDIA_OK) return 0;
    if (!m->fail) { m->fail = "flush returned an error"; m->fail_code = st; }
    return -1;
}
int mvhw_flush(mvhw *m) {
    if (!m) return 0;
    q_clear(m);
    m->pending = m->eos_sent = m->eos_done = 0; m->pkts = 0;
    return m->fail || flush_codec(m) < 0 ? -1 : 0;
}
static void out_format(mvhw *m) {
    AMediaFormat *f = AMediaCodec_getOutputFormat(m->c); int32_t v, w = m->L.cw, h = m->L.ch, stride, slice, cf = 21;
    AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_WIDTH, &w); AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_HEIGHT, &h);
    AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_COLOR_FORMAT, &cf);
    if (!AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_STRIDE, &stride) || stride < w) stride = w;
    if (!AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_SLICE_HEIGHT, &slice) || slice < h) slice = h;
    int32_t l = 0, t = 0, r = w - 1, b = h - 1;
    if (!AMediaFormat_getRect(f, AMEDIAFORMAT_KEY_DISPLAY_CROP, &l, &t, &r, &b)) {
        AMediaFormat_getInt32(f, "crop-left", &l); AMediaFormat_getInt32(f, "crop-top", &t); AMediaFormat_getInt32(f, "crop-right", &r); AMediaFormat_getInt32(f, "crop-bottom", &b);
    }
    if (l < 0 || t < 0 || r < l || b < t || r >= stride || b >= slice) { l = t = 0; r = w - 1; b = h - 1; }
    m->L = (nx_yuv_layout){nx_yuv_kind(cf), stride, slice, l, t, r - l + 1, b - t + 1};
    // The colour the decoder reports (color-standard 1 BT.709, 2 / 4 BT.601; color-range 1 full); unreported, md_rgba's rule for an undeclared VP9 stream decides
    m->cs = AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_COLOR_STANDARD, &v) ? (v == 1 ? VPX_CS_BT_709 : v == 2 || v == 4 ? VPX_CS_BT_601 : VPX_CS_UNKNOWN) : VPX_CS_UNKNOWN;
    m->full = AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_COLOR_RANGE, &v) && v == 1;
    AMediaFormat_delete(f);
    if (m->L.kind == NXYUV_NONE && !m->fail) { m->fail = "an output colour format the host cannot read"; m->fail_code = cf; }
    LOG("[codec] %s output: %dx%d (crop %d,%d %dx%d), stride %d, slice height %d, colour format %#x, colour space %d, %s range", m->name, w, h, l, t, m->L.cw, m->L.ch, stride, slice, cf,
        m->cs, m->full ? "full" : "limited");
}
// The cropped picture of a MediaCodec buffer as an I420 vpx_image_t (one copy; the chroma of NV12 / NV21 split into its planes)
static vpx_image_t *to_i420(mvhw *m, const uint8_t *p, size_t n) {
    nx_yuv_layout L = m->L;
    if (n < nx_yuv_bytes(&L) && L.slice > L.ct + L.ch) L.slice = L.ct + L.ch;   // a decoder whose slice height overstates its buffer: the picture's own height
    if (L.kind == NXYUV_NONE || L.stride < L.cl + L.cw || L.slice < L.ct + L.ch || n < nx_yuv_bytes(&L)) { if (!m->fail) { m->fail = "a picture smaller than its output format"; m->fail_code = (long)n; } return NULL; }
    // A chroma row of NV12 / NV21 reads 2 * ceil(cw / 2) bytes from 2 * (cl / 2): with an odd stride and an odd crop that is a byte past the row, and on the last row past what
    // nx_yuv_bytes counted (the maintainer's 3x2 picture, stride 3, 9 bytes)
    if (L.kind != NXYUV_I420 && 2 * (L.cl / 2) + 2 * ((L.cw + 1) / 2) > L.stride) { if (!m->fail) { m->fail = "a chroma row wider than the output stride"; m->fail_code = L.stride; } return NULL; }
    vpx_image_t *im = vpx_img_alloc(NULL, VPX_IMG_FMT_I420, (unsigned)L.cw, (unsigned)L.ch, 1); if (!im) return NULL;
    im->cs = (vpx_color_space_t)m->cs; im->range = m->full ? VPX_CR_FULL_RANGE : VPX_CR_STUDIO_RANGE;
    for (int r = 0; r < L.ch; r++) memcpy(im->planes[0] + (size_t)r * im->stride[0], p + (size_t)(L.ct + r) * L.stride + L.cl, (size_t)L.cw);
    size_t yb = (size_t)L.stride * L.slice; int c0 = L.cl / 2, r0 = L.ct / 2, cols = (L.cw + 1) / 2, rows = (L.ch + 1) / 2, maxr = (L.slice + 1) / 2 - 1;
    for (int r = 0; r < rows; r++) {
        int sr = r0 + r; if (sr > maxr) sr = maxr;
        uint8_t *u = im->planes[1] + (size_t)r * im->stride[1], *v = im->planes[2] + (size_t)r * im->stride[2];
        if (L.kind == NXYUV_I420) {
            int cs = (L.stride + 1) / 2;
            memcpy(u, p + yb + (size_t)sr * cs + c0, (size_t)cols); memcpy(v, p + yb + (size_t)((L.slice + 1) / 2) * cs + (size_t)sr * cs + c0, (size_t)cols);
        } else {
            const uint8_t *s = p + yb + (size_t)sr * L.stride + 2 * c0; int ui = L.kind == NXYUV_NV21, vi = !ui;
            for (int c = 0; c < cols; c++) { u[c] = s[2 * c + ui]; v[c] = s[2 * c + vi]; }
        }
    }
    return im;
}
// An output buffer's picture: info->size bytes from the pointer returned, or NULL when there is none. Up to API 35, AMediaCodec_getOutputBuffer returns the buffer's data
// already at its offset, and neither info->offset nor the size it returns is defined there: the picture is info->size bytes from that pointer (to_i420 checks they hold a
// whole picture of the output format). From API 36 it returns the buffer's start and its capacity, and the picture is at info->offset. The aarch64 Linux host
// (linux/host, NX_LINUX) has no API level: its AMediaCodec_createDecoderByType (linux/shim/shim_media.c) gives NULL, so no decoder opens there (mvhw_open) and nothing reaches
// this; the API 36 reading, checked against the capacity, only stands in for the build
static const uint8_t *out_data(const uint8_t *b, size_t sz, const AMediaCodecBufferInfo *info) {
#ifdef NX_LINUX
    const int api = 36;
#else
    static int api;
    if (!api) api = android_get_device_api_level();
#endif
    if (!b || info->size <= 0) return NULL;
    if (api <= 35) return b;
    return info->offset >= 0 && (size_t)info->offset + (size_t)info->size <= sz ? b + info->offset : NULL;
}
static void drain(mvhw *m, int64_t wait_us) {
    // Its queue full, the rest wait inside MediaCodec (the caller takes every picture after each packet: hle_codec_video.c cv_decode1); the oldest was dropped, a picture lost
    // with no fallback
    while (m->c && !m->fail && m->nq < QMAX) {
        AMediaCodecBufferInfo info; ssize_t i = AMediaCodec_dequeueOutputBuffer(m->c, &info, wait_us);
        if (i == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) { out_format(m); continue; }
        if (i == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
        if (nx_mc_failed((long)i)) { m->fail = "dequeueOutputBuffer returned an error"; m->fail_code = (long)i; return; }
        if (i < 0) return;
        wait_us = 0;
        size_t sz = 0; uint8_t *b = AMediaCodec_getOutputBuffer(m->c, (size_t)i, &sz);
        int eos = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
        if (info.size > 0 || !eos) {   // a picture (an empty buffer is only the end of the stream's marker)
            const uint8_t *p = out_data(b, sz, &info);
            vpx_image_t *im = p ? to_i420(m, p, (size_t)info.size) : NULL;
            if (!im) {   // an unusable picture: libvpx decodes the stream from its last key frame (failed), rather than the game missing it
                if (!m->fail) { m->fail = !p ? "an output buffer outside what MediaCodec gave" : "a picture that could not be copied"; m->fail_code = info.size; }
                AMediaCodec_releaseOutputBuffer(m->c, (size_t)i, false);
                return;
            }
            m->q[m->nq].img = im; m->q[m->nq].ts = (int64_t)info.presentationTimeUs * 1000; m->nq++;
            m->pending = 0;
        }
        if (eos) m->eos_done = 1;
        AMediaCodec_releaseOutputBuffer(m->c, (size_t)i, false);
        if (m->eos_done) return;
    }
}
static ssize_t input_slot(mvhw *m) {   // an input buffer, taking pictures out meanwhile (a full decoder frees inputs only when its outputs are taken); about a second at most
    for (int k = 0; k < 50 && !m->fail; k++) {
        ssize_t i = AMediaCodec_dequeueInputBuffer(m->c, 10000);
        if (i >= 0) return i;
        if (nx_mc_failed((long)i)) { m->fail = "dequeueInputBuffer returned an error"; m->fail_code = (long)i; return -1; }
        drain(m, 10000);
    }
    if (!m->fail) { m->fail = "no input buffer for a second"; m->fail_code = m->pending; }
    return -1;
}
static int failed(mvhw *m) {
    if (!m->fail) return 0;
    if (m->red++ < 1) LOG("[RED] nn::codec: %s failed (%s, %ld): libvpx decodes the stream from its last key frame", m->name, m->fail, m->fail_code);
    return 1;
}
// DM_CODEC_VPX_HW_FAIL=<n> (a diagnostic, off): the hardware decoder is taken as failed at the n-th packet of each stream, to check the way back to libvpx on a phone whose decoder
// works; =key<n>: at the first key frame from the n-th packet, before it goes in (pictures of the group before it are then still inside: hle_codec_video.c cv_keep_packet)
static uint64_t fail_at(int *key) { const char *e = getenv("DM_CODEC_VPX_HW_FAIL"); *key = e && !strncmp(e, "key", 3); return e && *e ? strtoull(e + (*key ? 3 : 0), NULL, 10) : 0; }
int mvhw_send(mvhw *m, const uint8_t *p, size_t n, int64_t ts_ns, int key) {
    if (failed(m)) return -1;
    if (!n) return 0;
    int fk; uint64_t at = fail_at(&fk); m->pkts++;
    if (at && (fk ? key && m->pkts >= at : m->pkts == at)) { m->fail = "DM_CODEC_VPX_HW_FAIL"; m->fail_code = (long)m->pkts; return failed(m) ? -1 : 0; }
    if (m->eos_sent) {   // packets after an end of stream without a Flush: a new stream (a refused flush: libvpx decodes it, from this key frame)
        if (flush_codec(m) < 0) return failed(m) ? -1 : 0;
        m->pending = m->eos_sent = m->eos_done = 0;
    }
    ssize_t i = input_slot(m);
    if (i >= 0) {
        size_t cap = 0; uint8_t *b = AMediaCodec_getInputBuffer(m->c, (size_t)i, &cap);
        if (!b || n > cap) { AMediaCodec_queueInputBuffer(m->c, (size_t)i, 0, 0, 0, 0); m->fail = "a packet larger than the input buffer"; m->fail_code = (long)n; }
        else {
            memcpy(b, p, n);
            media_status_t st = AMediaCodec_queueInputBuffer(m->c, (size_t)i, 0, n, (uint64_t)(ts_ns < 0 ? 0 : ts_ns / 1000), 0);
            if (st != AMEDIA_OK) { m->fail = "queueInputBuffer returned an error"; m->fail_code = st; }
            else {
                m->pending++;
                drain(m, m->nq ? 0 : 4000);
                for (int k = 0; k < 10 && m->pending > PENDING_MAX && !m->nq && !m->fail; k++) drain(m, 20000);
                if (!m->fail && m->pending >= STALL) { m->fail = "no picture out"; m->fail_code = m->pending; }
            }
        }
    }
    return failed(m) ? -1 : 0;
}
int mvhw_take(mvhw *m, int eos, vpx_image_t **img, int64_t *ts_ns) {
    if (failed(m)) return -1;
    drain(m, 0);
    // The end of the stream: every picture still inside comes out. Its submission refused, or no end of stream back within a second with no picture meanwhile, is a failure
    // (libvpx then decodes from the last key frame): taken as sent and returning no picture, the caller ended the stream with pictures still inside
    if (!m->nq && eos && !m->eos_done) {
        if (!m->eos_sent) {
            ssize_t i = input_slot(m);   // (none for a second: failed already)
            if (i >= 0) {
                media_status_t st = AMediaCodec_queueInputBuffer(m->c, (size_t)i, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                if (st == AMEDIA_OK) m->eos_sent = 1; else if (!m->fail) { m->fail = "queueInputBuffer returned an error for the end of the stream"; m->fail_code = st; }
            }
        }
        for (int k = 0; k < 50 && !m->eos_done && !m->nq && !m->fail; k++) drain(m, 20000);
        if (!m->eos_done && !m->nq && !m->fail) { m->fail = "no end of stream back for a second"; m->fail_code = m->pending; }
    }
    if (failed(m)) return -1;
    if (!m->nq) return 0;
    *img = m->q[0].img; *ts_ns = m->q[0].ts; memmove(m->q, m->q + 1, (size_t)--m->nq * sizeof m->q[0]);
    return 1;
}
