// AAC for the movie decoder (android/aac_android.h) where the system gives no decoder of its own (the Linux host: linux/host/CMakeLists.txt, NX_FFMPEG): FFmpeg's libavcodec, its
// "aac" decoder, from the same build as movie_avc_ffmpeg.c's. The interface is the one android/aac_android.c gives on MediaCodec: raw AAC frames with the AudioSpecificConfig from
// Configure, or an AAC-LC one made from the track's rate and channels. libavcodec gives each frame's samples with the frame itself, as float planes in the same channel order as MediaCodec's
// (front left, right, centre, LFE, back left, right)
#include "../dm.h"
#include "../android/aac_android.h"
#include "../android/av_android.h"
#include "../aac_asc.h"
#include <libavcodec/avcodec.h>
#include <libavutil/mem.h>
#include <math.h>

struct maac { AVCodecContext *c; AVPacket *pkt; AVFrame *fr; int ch, rate, och; int16_t *fifo; size_t fn, fcap; uint8_t *in; size_t incap; int red, red_rate, red_fmt, per; };   // per: the most samples per channel a packet may give

maac *maac_new(int *rate, int *ch, const uint8_t *asc_in, int an) {
    uint8_t asc[64]; if (an < 0 || an > (int)sizeof asc) an = 0;
    if (an) memcpy(asc, asc_in, (size_t)an);
    if (an >= 2) {   // sampling frequency index and channel configuration, as aac_android.c reads them
        int fi = (asc[0] & 7) << 1 | asc[1] >> 7, cc = asc[1] >> 3 & 15;
        if (fi < 13 && *rate <= 0) *rate = aac_rates[fi];
        if (cc && cc < 8 && *ch <= 0) *ch = cc == 7 ? 8 : cc;
    }
    if (*rate <= 0) *rate = 48000;
    if (*ch <= 0) *ch = 2;
    if (!an) {
        int fi = aac_rate_index(*rate), cc = *ch == 8 ? 7 : *ch; if (fi < 0) fi = 3;
        asc[0] = (uint8_t)(2 << 3 | fi >> 1); asc[1] = (uint8_t)((fi & 1) << 7 | (cc & 15) << 3); an = 2;
    }
    int per = aac_packet_samples(*rate, asc, an); an = aac_asc_name_sbr(asc, an, *rate);
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_AAC);
    if (!codec) { LOG("[RED] movie: this libavcodec has no AAC decoder, outputting silence"); return NULL; }
    maac *m = calloc(1, sizeof *m); if (!m) return NULL;
    m->c = avcodec_alloc_context3(codec); m->pkt = av_packet_alloc(); m->fr = av_frame_alloc();
    if (!m->c || !m->pkt || !m->fr || !(m->c->extradata = av_mallocz((size_t)an + AV_INPUT_BUFFER_PADDING_SIZE))) { maac_free(m); return NULL; }
    memcpy(m->c->extradata, asc, (size_t)an); m->c->extradata_size = an; m->c->sample_rate = *rate;
    int e = avcodec_open2(m->c, codec, NULL);
    if (e < 0) { LOG("[RED] movie: libavcodec refuses the AAC configuration (%d; %d channels %d Hz), outputting silence", e, *ch, *rate); maac_free(m); return NULL; }
    m->ch = m->och = *ch; m->rate = *rate; m->per = per;
    LOG("[movie] AAC: libavcodec %s, %d channels %d Hz, AudioSpecificConfig %d bytes (object type %d), %d samples a packet", av_version_info(), *ch, *rate, an, asc[0] >> 3, per);
    return m;
}
void maac_free(maac *m) { if (!m) return; avcodec_free_context(&m->c); av_packet_free(&m->pkt); av_frame_free(&m->fr); free(m->fifo); free(m->in); free(m); }

static void keep(maac *m, const AVFrame *f) {   // one decoded frame into the FIFO as PCM16, in the track's channel count
    int och = f->ch_layout.nb_channels; size_t frames = f->nb_samples > 0 ? (size_t)f->nb_samples : 0;
    if (!frames || och <= 0) return;
    if (f->format != AV_SAMPLE_FMT_FLTP || och > RS_MAXCH) { if (!m->red_fmt++) LOG("[RED] movie: AAC samples of format %d, %d channels, which the host cannot read: silence", f->format, och); return; }
    // More than the caller takes per packet would pile up in the FIFO and play ever later (SBR in a stream whose configuration aac_asc.h cannot name it in)
    if (frames > (size_t)m->per) { if (!m->red_rate++) LOG("[RED] movie: an AAC packet gives %zu samples at %d Hz, %d expected (%d Hz track): this stream is not supported, silence", frames, f->sample_rate, m->per, m->rate); return; }
    if (f->sample_rate != m->rate && !m->red_rate++) LOG("[RED] movie: the AAC decoder outputs %d Hz for a %d Hz track (SBR); played as it comes", f->sample_rate, m->rate);
    if (och != m->och) { m->och = och; if (och != m->ch) LOG("[movie] AAC: the decoder outputs %d channels for a %d-channel track: mapped", och, m->ch); }
    size_t need = m->fn + frames * (size_t)(och > m->ch ? och : m->ch);
    if (need > m->fcap) { int16_t *p = realloc(m->fifo, need * sizeof *p); if (!p) return; m->fifo = p; m->fcap = need; }
    int16_t *o = m->fifo + m->fn;
    for (int c = 0; c < och; c++) {
        const float *s = (const float *)f->extended_data[c];
        for (size_t i = 0; i < frames; i++) { float v = s[i] * 32768.f; o[i * (size_t)och + (size_t)c] = (int16_t)(v >= 32767.f ? 32767 : v > -32768.f ? lrintf(v) : -32768); }   // (a NaN: -32768)
    }
    if (och != m->ch) ch_map(o, och, o, m->ch, frames);   // in place: the FIFO has room for the larger layout
    m->fn += frames * (size_t)m->ch;
}
int maac_decode(maac *m, const uint8_t *p, int n, int64_t pts_us, int16_t *out, int max_vals) {
    if (n > 0) {
        size_t need = (size_t)n + AV_INPUT_BUFFER_PADDING_SIZE;   // (libavcodec reads past the packet's end)
        if (need > m->incap) { uint8_t *b = realloc(m->in, need * 2); if (!b) return 0; m->in = b; m->incap = need * 2; }
        memcpy(m->in, p, (size_t)n); memset(m->in + n, 0, AV_INPUT_BUFFER_PADDING_SIZE);
        m->pkt->data = m->in; m->pkt->size = n; m->pkt->pts = m->pkt->dts = pts_us < 0 ? 0 : pts_us;
        int e = avcodec_send_packet(m->c, m->pkt), r = 0;
        while (e >= 0 && (r = avcodec_receive_frame(m->c, m->fr)) >= 0) { keep(m, m->fr); av_frame_unref(m->fr); }
        if (e >= 0 && r != AVERROR(EAGAIN)) e = r;
        if (e < 0 && !m->red++) LOG("[RED] movie: libavcodec does not decode an AAC frame of %d bytes (%d, first case)", n, e);
    }
    size_t v = m->fn < (size_t)max_vals ? m->fn : (size_t)max_vals;
    v -= v % (size_t)m->ch;
    if (!v) return 0;
    memcpy(out, m->fifo, v * sizeof *out);
    m->fn -= v; if (m->fn) memmove(m->fifo, m->fifo + v, m->fn * sizeof *m->fifo);
    return (int)v;
}
