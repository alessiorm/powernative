// A window-size table the host rewrites at load (profile key window_table, loader.c window_table_apply; README.md window_table): the row type and the size arithmetic, pure
// functions so that the unit test (tests/t_window_table.c) checks every choice without a game.
// Xenoblade Chronicles 3 - Nintendo Switch 2 Edition picks its window crop (3D + UI) from a static table of 7 sizes in main by performance mode and graphics scale, and
// derives everything else from the crop: its DLSS output is ceil(crop x num / den) with num/den from its NDSR network data (main+0xfbb4b0). The host writes the display's
// 16:9 size into the two entries the game starts with (the Quality and the Performance family), so the spatial NDSR pass ends at the display's size; and it can make the
// DLSS output the Resolution setting: a branch right after the ratio fetch answers the row's DLSS indices with the host's num/den (the setting's size over the crop), every
// other index with the game's own. Start-only, as the pool-bound settings of other games are.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "docked_sr.h"

#define WTAB_MAX 8   // table entries (game.py checks the count)
#define WTAB_NQ 8    // quality rows
#define WTAB_NF 4    // render-factor slots (r tokens)
#define WTAB_NFC 4   // candidates per render-factor slot
#define WTAB_NT 8    // Resolution heights
typedef struct {
    const char *build;              // main build ID (32 hex)
    uint64_t off;                   // main+off: n x (u32 w, u32 h), read-only data
    unsigned n;                     // entries
    unsigned w[WTAB_MAX], h[WTAB_MAX];   // the game's own sizes (checked before any write)
    unsigned top;                   // the entry of the game's largest window (its window image): never written, the largest crop
    unsigned kq, kp;                // the entries the Quality (Boost, console) and the Performance (Normal, handheld) family start with: written
    unsigned oqw, oqh, opw, oph;    // the game's own DLSS output of each family: what Resolution Original keeps
    uint64_t dfn;                   // main+dfn: the DLSS ratio function (0: no DLSS lever, the DLSS output stays crop x the game's ratio)
    unsigned di1, di2;              // the ratio indices answered with the Resolution (the same twice for one)
    uint64_t dpad;                  // main+dpad: 7 words of zero padding between two functions, for the lever's branch
    int def_on;                     // on without DM_WINDOW_TABLE
    // The quality rows (game.tsv res=<heights> q<idx>=<num>/<den>; 0 rows: the form above, crop = display). With them Resolution = the DLSS output T (a height of res, or
    // the display-matched one) is the primary setting and Upscaling quality = the docked ratio index (docked_sr.h; DM_DOCKED_SR_IDX) offers only the rows valid for T; the
    // crop is T / ratio, written into the started family's entry only. The handheld family takes the row whose ratio is its own (the Performance entry's DLSS output over its crop).
    // slot: the Upscaling quality the row is offered as (the render in percent of T: 67 Balanced, 50 Performance, 40 Ultra performance; 0 none, the form without slots)
    unsigned nq;
    struct { unsigned idx, num, den, slot; } q[WTAB_NQ];
    unsigned nt, t[WTAB_NT];        // the Resolution heights, ascending
    int disp;                       // 1: also offer T = the display's 16:9 size / 2 (the crop of the game's own docked ratio is then the display) where it is exact
    // The render-factor slots (game.tsv r<slot>=<idx>,…[%<pct>]): slot S rendered at pct % of T (default S) through the render factor (docked_sr.h dsr_factor_pick;
    // DM_DOCKED_RENDER_PCT), with the docked indices tried in order; the crop is that index's own (T / its ratio), never the top entry (wtab_factor_crop)
    unsigned nf;
    struct { unsigned slot, pct, n, idx[WTAB_NFC]; } fr[WTAB_NF];
} wtab_row_t;

// The display's size as the launcher sends it (DM_WINDOW_DISPLAY=<w>x<h>: landscape, the width a multiple of 32, the height w * 9 / 16): 0 and the size when valid and at most
// max_w x max_h, -1 when unset, -2 when not a size of that form, -3 when larger than max
static inline int wtab_display(const char *e, unsigned max_w, unsigned max_h, unsigned *w, unsigned *h) {
    unsigned a, b; char x;
    if (!e || !*e) return -1;
    if (sscanf(e, "%ux%u%c", &a, &b, &x) != 2 || !a || !b || a % 32 || a * 9 != b * 16) return -2;
    if (a > max_w || b > max_h) return -3;
    *w = a; *h = b; return 0;
}
// The Resolution setting (DM_WINDOW_SIZE): unset, empty or "original" the family's own DLSS output (returns 1); else a 16:9 size with even sides from 640x360 up to
// max_w x max_h (returns 0); -1 for anything else
static inline int wtab_resolution(const char *e, unsigned own_w, unsigned own_h, unsigned max_w, unsigned max_h, unsigned *w, unsigned *h) {
    unsigned a, b; char x;
    if (!e || !*e || !strcmp(e, "original")) { *w = own_w; *h = own_h; return 1; }
    if (sscanf(e, "%ux%u%c", &a, &b, &x) != 2 || a < 640 || b < 360 || (a & 1) || (b & 1) || (uint64_t)a * 9 != (uint64_t)b * 16 || a > max_w || b > max_h) return -1;
    *w = a; *h = b; return 0;
}
// The profile's row for a main build, -1 without one (loader.c window_table_apply, wtab_takes_size)
static inline int wtab_row_of(const wtab_row_t *rows, int n, const char *build) {
    for (int i = 0; i < n; i++) if (rows[i].build && rows[i].build[0] && build && !strcmp(rows[i].build, build)) return i;
    return -1;
}
// The operation mode a window_table game starts in (loader.c dm_window_table_opmode, hle_oe.c dm_opmode): -1 unless this main build matched a row and the table is on
// (matched 0: nothing changes, and the in-game panel's live calls work as without a row); else 1 console (DM_GFX_QUALITY quality, unset or another value), 0 handheld
// (performance)
static inline int wtab_opmode(int matched, const char *gfxq) { return !matched ? -1 : !(gfxq && !strcmp(gfxq, "performance")); }
static inline unsigned wtab_gcd(unsigned a, unsigned b) { while (b) { unsigned t = a % b; a = b; b = t; } return a; }
// The game's ratio arithmetic (main+0xfbb4b0): ceil(base * num / den) in 32-bit signed
static inline unsigned wtab_ceil(unsigned base, unsigned num, unsigned den) { return (unsigned)(((uint64_t)base * num + den - 1) / den); }

typedef struct {
    unsigned cw, ch;        // the crop written into both families' entries
    unsigned rw, rh;        // the DLSS output (the Resolution setting)
    unsigned num, den;      // the ratio the DLSS index answers (reduced); 0 without a DLSS lever
    int raised;             // 1 when the Resolution is larger than the display, so the crop is the Resolution (the present scales it down to the display)
} wtab_plan_t;
// The plan for a display size and a Resolution: the crop is the display's size, or the Resolution when that is larger (at most the table's top); the ratio gives the
// Resolution exactly for both sides after the game's ceil, and fits the 16 bits of a movz. 0 when valid, else a negative reason (WTAB_E_*)
enum { WTAB_OK = 0, WTAB_E_TOP = -1, WTAB_E_RATIO = -2, WTAB_E_EXACT = -3 };
static inline const char *wtab_why(int e) {
    return e == WTAB_E_TOP ? "larger than the game's largest window" : e == WTAB_E_RATIO ? "no 16-bit ratio" : e == WTAB_E_EXACT ? "the game's ceil does not give it exactly" : "ok";
}
static inline int wtab_plan(const wtab_row_t *r, unsigned dw, unsigned dh, unsigned rw, unsigned rh, int lever, wtab_plan_t *p) {
    memset(p, 0, sizeof *p);
    unsigned tw = r->w[r->top], th = r->h[r->top];
    p->cw = dw; p->ch = dh;
    if (rw > dw || rh > dh) { p->cw = rw; p->ch = rh; p->raised = 1; }
    if (p->cw > tw || p->ch > th) return WTAB_E_TOP;
    p->rw = rw; p->rh = rh;
    if (!lever) return WTAB_OK;
    unsigned g = wtab_gcd(rw, p->cw), num = rw / g, den = p->cw / g;
    if (!num || num > 0xFFFF || den > 0xFFFF) return WTAB_E_RATIO;
    if (wtab_ceil(p->cw, num, den) != rw || wtab_ceil(p->ch, num, den) != rh) return WTAB_E_EXACT;
    p->num = num; p->den = den;
    return WTAB_OK;
}

// The DLSS lever's words. The function computes ceil(base * w0 / w8) after `lsr x8, x0, #32` (dfn+0x34) has split the fetched num | den << 32; the fetch (a bl, which
// stays as it is) leaves w1 = the index. That word becomes a b to 7 words of padding: lsr x8, x0, #32; cmp w1, #di1; ccmp w1, #di2, #4, ne; b.ne +3; movz w0, #num;
// movz w8, #den; b dfn+0x38. Every other index keeps the game's ratio; the getter and its other callers (the init loops) are untouched. Each word is checked before any
// is written: the split must be the lsr, the padding zero
enum { WTAB_SPLIT = 0x34, WTAB_LSR = 0xd360fc08u };
static inline uint32_t wtab_b(uint64_t from, uint64_t to) { return 0x14000000u | (uint32_t)(((int64_t)(to - from) >> 2) & 0x3FFFFFF); }
// Fills w[0] (the split's new word) and w[1..7] (the padding) ; 0 when an index, a size or a branch does not encode
static inline int wtab_lever_words(uint64_t dfn, uint64_t pad, unsigned di1, unsigned di2, unsigned num, unsigned den, uint32_t w[8]) {
    uint64_t at = dfn + WTAB_SPLIT;
    int64_t d1 = (int64_t)(pad - at), d2 = (int64_t)(at + 4 - (pad + 24));
    if (di1 > 31 || di2 > 31 || !num || !den || num > 0xFFFF || den > 0xFFFF || (pad & 3)) return 0;
    if (d1 < -(1ll << 27) || d1 >= (1ll << 27) || d2 < -(1ll << 27) || d2 >= (1ll << 27)) return 0;
    w[0] = wtab_b(at, pad);                                 // b pad
    w[1] = WTAB_LSR;                                        // lsr x8, x0, #32 (the word replaced)
    w[2] = 0x7100003Fu | (di1 << 10);                       // cmp w1, #di1
    w[3] = 0x7A401824u | (di2 << 16);                       // ccmp w1, #di2, #4, ne (Z when either)
    w[4] = 0x54000061u;                                     // b.ne +3 (to the b back)
    w[5] = 0x52800000u | (num << 5);                        // movz w0, #num
    w[6] = 0x52800008u | (den << 5);                        // movz w8, #den
    w[7] = wtab_b(pad + 24, at + 4);                        // b dfn+0x38
    return 1;
}

// ---- The quality rows (nq > 0): Resolution = T, Upscaling quality = the docked ratio index, crop = T / ratio ----
// Every check below is the same in the launcher (Profile.wtCrop; the JVM test holds the same vectors), so the launcher never offers a pair the host refuses
enum { WTAB_SR_OK = 0, WTAB_SR_FORM = -10, WTAB_SR_LIST = -11, WTAB_SR_CROP = -12, WTAB_SR_TOP = -13, WTAB_SR_CEIL = -14, WTAB_SR_NDSR = -15, WTAB_SR_RANGE = -16, WTAB_SR_IDX = -17, WTAB_SR_CUT = -18, WTAB_SR_ODD = -19,
       WTAB_SR_FIDX = -20, WTAB_SR_FPCT = -21, WTAB_SR_FTOP = -22, WTAB_SR_FPICK = -23, WTAB_SR_FBACK = -24, WTAB_SR_FHAND = -25 };
#define WTAB_CUT_W 640   // the render cut: the largest render (DRS level 0, crop / 3) must be larger than 640x360
#define WTAB_CUT_H 360
static inline const char *wtab_sr_why(int e) {
    return e == WTAB_SR_FORM ? "not a 16:9 size with even sides from 640x360" : e == WTAB_SR_LIST ? "not a Resolution of this Upscaling quality" : e == WTAB_SR_CROP ? "the crop T / ratio is not whole"
         : e == WTAB_SR_TOP ? "the crop is larger than the game's largest window" : e == WTAB_SR_CEIL ? "the game's ceil does not give T back" : e == WTAB_SR_NDSR ? "the NDSR dispatch rule fails (idx 7: an exact half; else T < crop)"
         : e == WTAB_SR_RANGE ? "a DRS level renders outside the DLSS range" : e == WTAB_SR_IDX ? "no quality row for this docked index"
         : e == WTAB_SR_CUT ? "the render (crop / 3) is not above 640x360" : e == WTAB_SR_ODD ? "the crop has an odd side"
         : e == WTAB_SR_FIDX ? "the docked index is no render-factor candidate of the profile" : e == WTAB_SR_FPCT ? "the render percent is not 51 to 100"
         : e == WTAB_SR_FTOP ? "the index's crop is the game's largest window" : e == WTAB_SR_FPICK ? "no factor gives one render size under every rounding inside the DLSS range"
         : e == WTAB_SR_FBACK ? "the index at the game's own factor is not valid there (no fallback)" : e == WTAB_SR_FHAND ? "a handheld start" : "ok";
}
// T for a height: 16:9 with even sides, at least 640x360 (wtab_resolution's form); 0 when not
static inline unsigned wtab_tw(unsigned th) { return th >= 360 && th % 9 == 0 && (th * 16 / 9) % 2 == 0 && th % 2 == 0 ? th * 16 / 9 : 0; }
// The display-matched T: half the display's 16:9 size (DM_WINDOW_DISPLAY), 0 when that is not a T
static inline unsigned wtab_disp_th(unsigned dw, unsigned dh) { return dw && dh && dw % 2 == 0 && dh % 2 == 0 && wtab_tw(dh / 2) == dw / 2 ? dh / 2 : 0; }
// The quality row of a docked index, -1 none
static inline int wtab_q_of_idx(const wtab_row_t *r, unsigned idx) { for (unsigned i = 0; i < r->nq; i++) if (r->q[i].idx == idx) return (int)i; return -1; }
// The handheld family's row: the one whose ratio is the Performance entry's own DLSS output over its crop (2/3), -1 none
static inline int wtab_q_handheld(const wtab_row_t *r) {
    for (unsigned i = 0; i < r->nq; i++) if ((uint64_t)r->opw * r->q[i].den == (uint64_t)r->w[r->kp] * r->q[i].num && (uint64_t)r->oph * r->q[i].den == (uint64_t)r->h[r->kp] * r->q[i].num) return (int)i;
    return -1;
}
// The crop for T at quality row qi, every check: whole crop with even sides, at most the top entry, the game's ceil gives T back, the NDSR dispatch rule (main+0x1074ee8: idx 7 an exact half,
// any other idx T < crop; handheld: the family's own idx 3, T < crop), the render cut (crop / 3 above 640x360), and docked, the DLSS range at DRS levels 0..4 (render crop / 3 .. / 4 between ceil(T / lower_div) and T;
// lower_div 0: no range). 0 and the crop when valid
static inline int wtab_idx_crop(const wtab_row_t *r, unsigned idx, unsigned num, unsigned den, int console, unsigned tw, unsigned th, int lower_div, unsigned *cw, unsigned *ch);
static inline int wtab_sr_crop(const wtab_row_t *r, int qi, int console, unsigned tw, unsigned th, int lower_div, unsigned *cw, unsigned *ch) {
    if (qi < 0 || (unsigned)qi >= r->nq) return WTAB_SR_IDX;
    return wtab_idx_crop(r, r->q[qi].idx, r->q[qi].num, r->q[qi].den, console, tw, th, lower_div, cw, ch);
}
// The same checks for docked index idx at ratio num / den (a quality row's, or the game's own for a render-factor candidate)
static inline int wtab_idx_crop(const wtab_row_t *r, unsigned idx, unsigned num, unsigned den, int console, unsigned tw, unsigned th, int lower_div, unsigned *cw, unsigned *ch) {
    if (!tw || wtab_tw(th) != tw) return WTAB_SR_FORM;
    if (!num || !den || ((uint64_t)tw * den) % num || ((uint64_t)th * den) % num) return WTAB_SR_CROP;
    unsigned w = (unsigned)((uint64_t)tw * den / num), h = (unsigned)((uint64_t)th * den / num);
    if (w > r->w[r->top] || h > r->h[r->top]) return WTAB_SR_TOP;
    if ((w & 1) || (h & 1)) return WTAB_SR_ODD;
    if (w / 3 <= WTAB_CUT_W || h / 3 <= WTAB_CUT_H) return WTAB_SR_CUT;
    if (wtab_ceil(w, num, den) != tw || wtab_ceil(h, num, den) != th) return WTAB_SR_CEIL;
    if (console && idx == 7 ? (tw * 2 != w || th * 2 != h) : (tw >= w || th >= h)) return WTAB_SR_NDSR;
    if (console && lower_div > 0) for (unsigned l = 0; l < 5; l++) {
        unsigned rw = dsr_level_render(w, l), rh = dsr_level_render(h, l);
        if (rw < dsr_dlss_lower(tw, lower_div) || rh < dsr_dlss_lower(th, lower_div) || rw > tw || rh > th) return WTAB_SR_RANGE;
    }
    *cw = w; *ch = h; return WTAB_SR_OK;
}
// Whether the launcher offers T with row qi: a Resolution height (res), or the display-matched T (disp), and every check of wtab_sr_crop. 0 and the crop when offered
static inline int wtab_sr_offered(const wtab_row_t *r, int qi, int console, unsigned dw, unsigned dh, unsigned tw, unsigned th, int lower_div, unsigned *cw, unsigned *ch) {
    if (qi < 0 || (unsigned)qi >= r->nq) return WTAB_SR_IDX;
    int in = r->disp && th && th == wtab_disp_th(dw, dh);
    for (unsigned i = 0; i < r->nt; i++) in |= r->t[i] == th;
    if (!in) return WTAB_SR_LIST;
    return wtab_sr_crop(r, qi, console, tw, th, lower_div, cw, ch);
}

// 1 when T (height th) is a Resolution of the row: a res height, or the display-matched one (disp)
static inline int wtab_t_listed(const wtab_row_t *r, unsigned dw, unsigned dh, unsigned th) {
    int in = r->disp && th && th == wtab_disp_th(dw, dh);
    for (unsigned i = 0; i < r->nt; i++) in |= r->t[i] == th;
    return in;
}

// ---- The render-factor candidates (r tokens; docked_sr.h dsr_factor_pick; loader.c window_table_sr) ----
// Whether docked index idx at pct % of T is a render-factor start: console, pct 51..100, idx listed in some r token, its crop (T / the game's ratio for idx) passes every
// check of wtab_idx_crop at the game's own factor (so a refused factor falls back to a valid row: the same index at 1/3) and is not the top entry, and a factor gives one
// render size under every model with every DRS level inside the DLSS range. The host has only the index and pct, so the slot does not enter. 0, the crop and the pick when valid
static inline int wtab_factor_listed(const wtab_row_t *r, unsigned idx) {
    for (unsigned i = 0; i < r->nf && i < WTAB_NF; i++) for (unsigned j = 0; j < r->fr[i].n && j < WTAB_NFC; j++) if (r->fr[i].idx[j] == idx) return 1;
    return 0;
}
static inline int wtab_factor_crop(const wtab_row_t *r, unsigned idx, unsigned pct, int console, unsigned tw, unsigned th, int lower_div, unsigned *cw, unsigned *ch, dsr_fpick_t *fp) {
    if (!console) return WTAB_SR_FHAND;
    if (pct < 51 || pct > 100) return WTAB_SR_FPCT;
    if (idx >= DSR_NIDX || !wtab_factor_listed(r, idx)) return WTAB_SR_FIDX;
    unsigned w = 0, h = 0;
    int e = wtab_idx_crop(r, idx, dsr_num(idx), dsr_den(idx), console, tw, th, lower_div, &w, &h);
    if (e != WTAB_SR_OK) return e == WTAB_SR_FORM ? e : WTAB_SR_FBACK;
    if (w >= r->w[r->top] || h >= r->h[r->top]) return WTAB_SR_FTOP;
    if (!dsr_factor_pick(w, h, tw, th, pct, lower_div, fp)) return WTAB_SR_FPICK;
    *cw = w; *ch = h; return WTAB_SR_OK;
}
// The row a refused render-factor start runs (loader.c): an offered quality row whose slot is pct, valid at T; else the sent index's own row. The quality row
// position, or -1 (then the start is refused as before: the game's own sizes)
static inline int wtab_factor_fallback(const wtab_row_t *r, unsigned idx, unsigned pct, int console, unsigned dw, unsigned dh, unsigned tw, unsigned th, int lower_div) {
    unsigned cw, ch;
    for (unsigned i = 0; console && pct && i < r->nq; i++)
        if (r->q[i].slot == pct && wtab_sr_offered(r, (int)i, console, dw, dh, tw, th, lower_div, &cw, &ch) == WTAB_SR_OK) return (int)i;
    return wtab_q_of_idx(r, idx);
}
// The launcher's pick for a slot at T, console (Profile.wtPick holds the same order; the JVM test the same vectors): 1. the slot's own quality row unless its crop is the top
// entry; 2. the slot's render-factor candidates in order (factor_ok 0: the factor words did not check, none); 3. the own row at the top crop. -1 when the
// slot has nothing valid at T. *out: idx, bits (0 = the game's own factor), crop, pct (0 = own row), fell_back (the own top-crop row after factor candidates)
typedef struct { unsigned idx, cw, ch, pct; uint32_t bits; int qi, fell_back; } wtab_pick_t;
static inline int wtab_slot_pick(const wtab_row_t *r, unsigned slot, unsigned dw, unsigned dh, unsigned tw, unsigned th, int lower_div, int factor_ok, wtab_pick_t *out) {
    memset(out, 0, sizeof *out); out->qi = -1;
    if (!wtab_t_listed(r, dw, dh, th)) return -1;
    int own = -1, has_f = 0; unsigned cw = 0, ch = 0;
    for (unsigned i = 0; i < r->nq; i++) if (r->q[i].slot == slot) { own = (int)i; break; }
    int own_ok = own >= 0 && wtab_sr_crop(r, own, 1, tw, th, lower_div, &cw, &ch) == WTAB_SR_OK;
    if (own_ok && cw < r->w[r->top] && ch < r->h[r->top]) { out->idx = r->q[own].idx; out->cw = cw; out->ch = ch; out->qi = own; return 0; }
    for (unsigned i = 0; i < r->nf && i < WTAB_NF; i++) if (r->fr[i].slot == slot) {
        has_f = 1;
        for (unsigned j = 0; factor_ok && j < r->fr[i].n && j < WTAB_NFC; j++) {
            unsigned w, h; dsr_fpick_t fp;
            if (wtab_factor_crop(r, r->fr[i].idx[j], r->fr[i].pct, 1, tw, th, lower_div, &w, &h, &fp) != WTAB_SR_OK) continue;
            out->idx = r->fr[i].idx[j]; out->cw = w; out->ch = h; out->pct = r->fr[i].pct; out->bits = fp.bits; return 0;
        }
    }
    if (own_ok) { out->idx = r->q[own].idx; out->cw = cw; out->ch = ch; out->qi = own; out->fell_back = has_f; return 0; }
    return -1;
}
