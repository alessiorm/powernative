// AAC with SBR (HE-AAC): how many samples a packet gives, from the track's rate and its AudioSpecificConfig. An AAC-LC packet gives 1024 per channel; with SBR 2048 at twice the
// core's rate. The configuration may name SBR itself (object type 5 or 29) or not (implicit: object type 2 with the core's rate, the SBR data only in the packets), and then
// the track's rate tells: twice the core's is the SBR rate, and the core's own rate means the core alone, played as an AAC-LC track. The size GetOutputBufferSize answers,
// md_aac's limit (hle_movie.c) and libavcodec's configuration (plat/aac_ffmpeg.c) all come from here, so a decoder never gives more than is taken
#pragma once
#include <stdint.h>
#include <string.h>

static const int aac_rates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
static inline int aac_rate_index(int rate) { for (int i = 0; i < 13; i++) if (aac_rates[i] == rate) return i; return -1; }
static inline int aac_sbr(int rate, const uint8_t *asc, int n) {   // 1: each packet gives 2048 samples per channel
    if (!asc || n < 1) return 0;
    int type = asc[0] >> 3; if (type == 5 || type == 29) return 1;
    if (type != 2 || n < 2) return 0;
    int fi = (asc[0] & 7) << 1 | asc[1] >> 7;
    return fi < 13 && rate == 2 * aac_rates[fi] && aac_rate_index(rate) >= 0;
}
static inline int aac_packet_samples(int rate, const uint8_t *asc, int n) { return aac_sbr(rate, asc, n) ? 2048 : 1024; }
// asc (n bytes, room for 5) made to say what aac_sbr answers, with the backward compatible extension (ISO/IEC 14496-3 1.6.5: 0x2b7, object type 5, sbrPresentFlag, its rate):
// without it a decoder looks for SBR in the packets. The new length; n when the configuration names SBR itself or is not a plain AAC-LC one (then left as it is)
static inline int aac_asc_name_sbr(uint8_t *asc, int n, int rate) {
    if (n < 2 || asc[0] >> 3 != 2 || ((asc[0] & 7) << 1 | asc[1] >> 7) >= 13 || !(asc[1] >> 3 & 15) || (asc[1] & 3)) return n;   // (a channel layout or core coder delay follows)
    asc[2] = 0x56; asc[3] = 0xe5; asc[4] = aac_sbr(rate, asc, 2) ? (uint8_t)(0x80 | aac_rate_index(rate) << 3) : 0;
    return 5;
}
