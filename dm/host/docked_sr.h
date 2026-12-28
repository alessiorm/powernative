// The docked chain's ratio arithmetic for the window table (window_table.h, loader.c window_table_sr) and the docked spatial-ratio index and render factor patches
// (loader.c docked_sr_apply, render_factor_apply; env DM_DOCKED_SR_IDX, DM_DOCKED_RENDER_PCT): pure checks and arithmetic, so that the unit tests (tests/t_docked_sr.c,
// tests/t_window_table.c) cover every choice without a game.
// Xenoblade Chronicles 3 - Nintendo Switch 2 Edition sizes its docked chain by a ratio index into its NDSR network data: DLSS output = ceil(crop x num / den)
// (main+0xfbb4b0: (num * w + den - 1) / den per side, signed 32-bit), then the NDSR spatial pass from that output to the crop. Docked (Boost) it always takes index 7
// (6/12: DLSS output crop / 2, spatial x2): `mov w8, #7` at main+0xfcc894 (the DRS controller's init) and main+0xfcca04 (its update for upscaler modes other than 3), both
// stored to the controller's +0x4c, which main+0xfccd30 hands to the DLSS sizing call and to +0x1910 (the NDSR dispatch's index, main+0x1074edc). A second sizing call
// (main+0x108138c) takes main+0x14edd88[DRS level] = {7, 8, 8, 8, 8, 9} (stored to +0x192c, the second NDSR dispatch's index through main+0xff1a20) or `mov w8, #7` at
// main+0x1081384.
// The patch moves them together: the three `mov w8, #7` to N and the table to {N, N+1 (at most 9) x4, 9} (a DRS level above 0 keeps a smaller ratio, never a larger
// one). The render (DLSS input) stays the game's own: crop / 3 down to crop / 4 by DRS level, whatever the index.
// The handheld family (upscaler mode 3, index 3) is not touched, and nothing is written in handheld mode (these sites are shared by every mode). Every word is checked
// before any is written. Specific to this one main build (DSR_ROWS) until a profile row carries the sites
#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>

#define DSR_NIDX 10
#define DSR_GAME_IDX 7
// The ratios the game's NDSR data answers for indices 0..9 (read on a phone from main+0x11be300's results; the data is the game's ndsr.pck, not main)
static inline unsigned dsr_num(unsigned i) { static const unsigned n[DSR_NIDX] = {10, 8, 8, 8, 6, 7, 6, 6, 5, 4}; return i < DSR_NIDX ? n[i] : 0; }
static inline unsigned dsr_den(unsigned i) { static const unsigned d[DSR_NIDX] = {12, 10, 11, 12, 10, 12, 11, 12, 11, 12}; return i < DSR_NIDX ? d[i] : 0; }
// The game's ceil (main+0xfbb4b0)
static inline unsigned dsr_ceil(unsigned base, unsigned num, unsigned den) { return den ? (unsigned)(((uint64_t)base * num + den - 1) / den) : 0; }

typedef struct {
    const char *build;     // main build ID (32 hex)
    uint64_t site[3];      // main+site: `mov w8, #7` (0x528000e8), each feeding one consumer of the docked index
    uint64_t table;        // main+table: 6 x u32 {7, 8, 8, 8, 8, 9}, the second sizing call's index by DRS level (read-only data)
    uint64_t factor;       // main+factor: mov w8, #0xaac1; movk w8, #0x3eaa, lsl #16 (the render factor 1/3, stored to +0x1928 when the upscaler mode becomes 1); 0 none
} dsr_row_t;
#define DSR_ROWS {{"d93b70bcb9347c11c815f29b6f18bda0", {0xfcc894, 0xfcca04, 0x1081384}, 0x14edd88, 0x108c538}}
enum { DSR_MOV_W8 = 0x528000e8u, DSR_NTAB = 6 };
static inline uint32_t dsr_table_own(unsigned i) { static const uint32_t t[DSR_NTAB] = {7, 8, 8, 8, 8, 9}; return i < DSR_NTAB ? t[i] : 0; }

// DM_DOCKED_SR_IDX: unset, empty or 7 = the game's own index (-1: nothing written); 0..9 the index (returned); -2 anything else
static inline int dsr_parse_idx(const char *e) {
    if (!e || !*e) return -1;
    if (e[0] < '0' || e[0] > '9' || e[1]) return -2;
    return e[0] - '0' == DSR_GAME_IDX ? -1 : e[0] - '0';
}
// movz with its immediate replaced (the register and the rest kept)
static inline uint32_t dsr_mov(uint32_t word, unsigned n) { return (word & ~(0xFFFFu << 5)) | ((n & 0xFFFFu) << 5); }
// The table for index n: [0] = n, [1..4] = n + 1 (at most 9), [5] = 9
static inline void dsr_table(unsigned n, uint32_t t[DSR_NTAB]) {
    unsigned d = n + 1 < DSR_NIDX - 1 ? n + 1 : DSR_NIDX - 1;
    t[0] = n; for (int i = 1; i < 5; i++) t[i] = d; t[5] = DSR_NIDX - 1;
}
// The check before any write: the three site words and the table as the game ships them. 0 when all match, else which one does not: 1..3 a site, 4 + i table
// word i
static inline int dsr_check(const uint32_t site[3], const uint32_t tab[DSR_NTAB]) {
    for (int i = 0; i < 3; i++) if (site[i] != DSR_MOV_W8) return 1 + i;
    for (unsigned i = 0; i < DSR_NTAB; i++) if (tab[i] != dsr_table_own(i)) return 4 + (int)i;
    return 0;
}

// The docked crop by graphics scale with the window table off (the game's own table, the Boost entries): 0 3840x2160, 1 3072x1728, 2 2560x1440
static inline int dsr_boost_crop(int scale, unsigned *w, unsigned *h) {
    static const unsigned cw[3] = {3840, 3072, 2560}, ch[3] = {2160, 1728, 1440};
    if (scale < 0 || scale > 2) return 0;
    *w = cw[scale]; *h = ch[scale]; return 1;
}
// The render (DLSS input) the game picks in docked mode at DRS level 0..4: crop x 0.3333 (upscaler mode 1, +0x1928) x 0.75 x {1.3333, 1.2667, 1.1667, 1.0667, 1.0}
// (main+0x14ed08c), i.e. crop / 3 down to crop / 4; approximate to a pixel (the game's own rounding of these floats is not read)
static inline unsigned dsr_level_render(unsigned crop, unsigned level) {
    static const double f[5] = {1.3333333730697632, 1.2666666507720947, 1.1666666269302368, 1.0666667222976685, 1.0};
    return level < 5 ? (unsigned)(crop * (1.0 / 3.0) * 0.75 * f[level] + 0.5) : 0;
}
// The smallest DLSS input the host's range answers (nvn_dlss_range.h): ceil(out / lower_div); 0 without a range
static inline unsigned dsr_dlss_lower(unsigned out, int lower_div) { return lower_div > 0 ? (out + (unsigned)lower_div - 1) / (unsigned)lower_div : 0; }

// ---- The render factor (loader.c render_factor_apply; env DM_DOCKED_RENDER_PCT) ----
// Docked, the game stores its render factor 1/3 (0x3eaaaac1) to +0x1928 once, when the upscaler mode becomes 1 at start (main+0x108c538: mov w8, #0xaac1; movk w8, #0x3eaa,
// lsl #16; str w8, [x19, #0x1928]); its DRS controller (main+0xfcc90c) and a scaled view size (main+0xfed308) read that word every frame. So the render at DRS level L is
// crop x f x 0.75 x {1.3333, 1.2667, 1.1667, 1.0667, 1.0}[L] (main+0x14ed08c). The two words take another f's halves; nothing else is written. Handheld never runs that
// store. The game's rounding of the product is not read (trunc then a multiple of 4 fits the logs), so f is chosen so that level 0's size is the same under every model
// (trunc, round or ceil, then up to a multiple of 4; the product in double and in two float32 orders): dsr_factor_pick
enum { DSR_F_MOVZ = 0x52955828u, DSR_F_MOVK = 0x72a7d548u };
#define DSR_F_GAME 0x3eaaaac1u
// The check before the write: 0 when both words are the game's, else 1 or 2 (the word that is not)
static inline int dsr_factor_check(uint32_t w0, uint32_t w1) { return w0 != DSR_F_MOVZ ? 1 : w1 != DSR_F_MOVK ? 2 : 0; }
// The two words for the factor's bits (low half in the movz, high half in the movk)
static inline void dsr_factor_words(uint32_t bits, uint32_t w[2]) { w[0] = dsr_mov(DSR_F_MOVZ, bits & 0xFFFFu); w[1] = dsr_mov(DSR_F_MOVK, bits >> 16); }
// DM_DOCKED_RENDER_PCT: unset or empty -1 (nothing written); 0 the kill switch; 1..100 the render in percent of T (a start takes 51..100); -2 anything else
static inline int dsr_parse_pct(const char *e) {
    if (!e || !*e) return -1;
    int v = 0;
    for (const char *c = e; *c; c++) { if (*c < '0' || *c > '9' || c - e > 2) return -2; v = v * 10 + (*c - '0'); }
    return v <= 100 ? v : -2;
}
static inline float dsr_bits_f(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static inline uint32_t dsr_f_bits(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
static inline double dsr_level_f(unsigned level) { static const double f[5] = {1.3333333730697632, 1.2666666507720947, 1.1666666269302368, 1.0666667222976685, 1.0}; return level < 5 ? f[level] : 0; }
static inline long long dsr_c4(long long n) { return n >= 0 ? (n + 3) / 4 * 4 : -((-n) / 4 * 4); }
// The render side for crop side c at factor f, DRS level L, under the 9 models: the smallest and the largest. Each product is its own statement and FP contraction is off,
// so the arithmetic is the reference's (game.py wt_level_sizes, the launcher's Profile.wtLevelSizes) bit for bit
static inline void dsr_level_sizes(unsigned c, float f, unsigned level, unsigned *mn, unsigned *mx) {
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif
    double F = dsr_level_f(level), x[3];
    double a = (double)c * (double)f; a = a * 0.75; x[0] = a * F;                                                       // double
    float b = (float)((double)c * (double)f); b = (float)((double)b * 0.75); x[1] = (double)(float)((double)b * F);   // float32 (c f) 0.75 F
    float k = (float)((double)f * 0.75); k = (float)((double)k * F); x[2] = (double)(float)((double)c * (double)k);   // float32 c (f 0.75 F)
    long long lo = 0, hi = 0;
    for (int i = 0; i < 3; i++) {
        double h = x[i] + 0.5;
        long long g[3] = {(long long)floor(x[i]), (long long)floor(h), (long long)ceil(x[i])};
        for (int j = 0; j < 3; j++) { long long v = dsr_c4(g[j]); if (!i && !j) lo = hi = v; if (v < lo) lo = v; if (v > hi) hi = v; }
    }
    *mn = (unsigned)lo; *mx = (unsigned)hi;
}
typedef struct { uint32_t bits; unsigned w, h; double margin; } dsr_fpick_t;
// The factor for a crop cw x ch and T = tw x th at pct %: the largest W (a multiple of 4, at most T x pct / 100, five tries) with a size at level 0 that every model
// gives, the factor centred in its band [X - 3 + m, X - m] per side, the best margin m first (1, 0.5, 0.25 px); every level 0..4 under every model inside
// [ceil(T / lower_div), T] (lower_div 0: at most T). 1 and the pick, 0 when none
static inline int dsr_factor_pick(unsigned cw, unsigned ch, unsigned tw, unsigned th, unsigned pct, int lower_div, dsr_fpick_t *o) {
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif
    if (!cw || !ch || !tw || !th || !pct || pct > 100) return 0;
    static const double ms[3] = {1.0, 0.5, 0.25};
    double k0 = (double)cw * 0.75; k0 = k0 * dsr_level_f(0);
    double asp = (double)ch / (double)cw;
    unsigned lw = lower_div > 0 ? (tw + (unsigned)lower_div - 1) / (unsigned)lower_div : 0, lh = lower_div > 0 ? (th + (unsigned)lower_div - 1) / (unsigned)lower_div : 0;
    for (int mi = 0; mi < 3; mi++) {
        double m = ms[mi];
        long long W0 = 4 * (long long)(((unsigned long long)tw * pct) / 400);
        for (long long W = W0; W > W0 - 20; W -= 4) {
            double wlo = (double)W - 3.0; wlo = wlo + m; double whi = (double)W - m;
            double t = whi * asp; t = t + 3.0;
            long long hs = 4 * (long long)(th / 4), hc = dsr_c4((long long)ceil(t));
            if (hc < hs) hs = hc;
            double u = wlo * asp; long long hstop = (long long)u - 4;
            double lo = 0, hi = 0; long long H = 0; int found = 0;
            for (H = hs; H > hstop; H -= 4) {
                double a = (double)H - 3.0; a = a + m; a = a / asp; double b = (double)H - m; b = b / asp;
                lo = wlo > a ? wlo : a; hi = whi < b ? whi : b;
                if (lo <= hi) { found = 1; break; }
            }
            if (!found) continue;
            double mid = lo + hi; mid = mid / 2; mid = mid / k0;
            float f = (float)mid;
            unsigned a0, a1, b0, b1; int ok = 1;
            dsr_level_sizes(cw, f, 0, &a0, &a1); dsr_level_sizes(ch, f, 0, &b0, &b1);
            if (a0 != W || a1 != W || b0 != H || b1 != H) continue;
            for (unsigned l = 0; l < 5 && ok; l++) {
                dsr_level_sizes(cw, f, l, &a0, &a1); dsr_level_sizes(ch, f, l, &b0, &b1);
                if (a1 > tw || b1 > th || a0 < lw || b0 < lh) ok = 0;
            }
            if (!ok) continue;
            double xw = (double)cw * (double)f; xw = xw * 0.75; xw = xw * dsr_level_f(0);
            double xh = (double)ch * (double)f; xh = xh * 0.75; xh = xh * dsr_level_f(0);
            double mg = xw - (double)(W - 3);
            if ((double)W - xw < mg) mg = (double)W - xw;
            if (xh - (double)(H - 3) < mg) mg = xh - (double)(H - 3);
            if ((double)H - xh < mg) mg = (double)H - xh;
            o->bits = dsr_f_bits(f); o->w = (unsigned)W; o->h = (unsigned)H; o->margin = mg;
            return 1;
        }
    }
    return 0;
}
