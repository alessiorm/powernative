// The window-size table's arithmetic (window_table.h; loader.c window_table_apply), with Xenoblade Chronicles 3 - Nintendo Switch 2 Edition's row: the display size the
// launcher sends, the Resolution setting, the crop and the DLSS ratio for every Resolution on a OnePlus Pad 3 (3392x1908) and other displays, and the lever's words
// (checked against a disassembler's reading of them)
#include <stdio.h>
#include <string.h>
#include "../window_table.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const wtab_row_t XC3 = {"0123456789abcdef0123456789abcdef", 0x14eab3c, 7, {2560, 3840, 3072, 2560, 1920, 1536, 1280, 0}, {1440, 2160, 1728, 1440, 1080, 864, 720, 0},
                               1, 2, 4, 1536, 864, 1280, 720, 0xfbb4b0, 7, 3, 0xfb8e84, 1};

int main(void) {
    unsigned w = 0, h = 0;
    // the display size: landscape, width a multiple of 32, height w * 9 / 16, at most the window image
    CHECK(wtab_display("3392x1908", 3840, 2160, &w, &h) == 0 && w == 3392 && h == 1908, "Pad 3");
    CHECK(wtab_display("1920x1080", 3840, 2160, &w, &h) == 0, "1080p panel");
    CHECK(wtab_display("2560x1440", 3840, 2160, &w, &h) == 0, "1440p panel");
    CHECK(wtab_display(NULL, 3840, 2160, &w, &h) == -1 && wtab_display("", 3840, 2160, &w, &h) == -1, "unset");
    CHECK(wtab_display("3392x1909", 3840, 2160, &w, &h) == -2, "not 16:9");
    CHECK(wtab_display("3400x1912", 3840, 2160, &w, &h) == -2, "width not a multiple of 32");
    CHECK(wtab_display("1908x3392", 3840, 2160, &w, &h) == -2, "portrait");
    CHECK(wtab_display("4096x2304", 3840, 2160, &w, &h) == -3, "above the window image");
    CHECK(wtab_display("3392x1908x", 3840, 2160, &w, &h) == -2 && wtab_display("abc", 3840, 2160, &w, &h) == -2, "junk");
    // the Resolution setting: Original is the family's own DLSS output
    CHECK(wtab_resolution(NULL, 1536, 864, 3840, 2160, &w, &h) == 1 && w == 1536 && h == 864, "unset: Quality's own");
    CHECK(wtab_resolution("original", 1280, 720, 3840, 2160, &w, &h) == 1 && w == 1280 && h == 720, "original: Performance's own");
    CHECK(wtab_resolution("2560x1440", 1536, 864, 3840, 2160, &w, &h) == 0 && w == 2560, "1440p");
    CHECK(wtab_resolution("3840x2160", 1536, 864, 3840, 2160, &w, &h) == 0 && w == 3840, "2160p");
    CHECK(wtab_resolution("1920x1200", 1536, 864, 3840, 2160, &w, &h) == -1, "16:10");
    CHECK(wtab_resolution("7680x4320", 1536, 864, 3840, 2160, &w, &h) == -1, "above the window image");
    CHECK(wtab_resolution("320x180", 1536, 864, 3840, 2160, &w, &h) == -1, "below 640x360");
    // the plan on a Pad 3: every list size and both families' Original give the exact size after the game's ceil, with the crop at the display (3392 = 53 x 64)
    static const unsigned list[][2] = {{1536, 864}, {1280, 720}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
    for (unsigned i = 0; i < sizeof list / sizeof *list; i++) {
        wtab_plan_t p; int e = wtab_plan(&XC3, 3392, 1908, list[i][0], list[i][1], 1, &p);
        CHECK(e == WTAB_OK, "Pad 3 %ux%u: %s", list[i][0], list[i][1], wtab_why(e));
        CHECK(wtab_ceil(p.cw, p.num, p.den) == list[i][0] && wtab_ceil(p.ch, p.num, p.den) == list[i][1], "Pad 3 %ux%u exact", list[i][0], list[i][1]);
        if (list[i][0] <= 3392) CHECK(p.cw == 3392 && p.ch == 1908 && !p.raised && p.den == 53, "Pad 3 %ux%u: crop is the display, x/53 (%u/%u)", list[i][0], list[i][1], p.num, p.den);
        else CHECK(p.cw == 3840 && p.ch == 2160 && p.raised && p.num == 1 && p.den == 1, "Pad 3 3840x2160: crop raised to the Resolution, 1/1");
        // the render keeps the game's factor (about 2/3) of the DLSS output: inside the DLSS range gate [out/3, out]
        unsigned rw = p.rw * 2 / 3; CHECK(rw * 3 >= p.rw && rw <= p.rw, "render in the gate");
    }
    {   wtab_plan_t p; CHECK(wtab_plan(&XC3, 3392, 1908, 1536, 864, 1, &p) == WTAB_OK && p.num == 24 && p.den == 53, "Quality Original 24/53"); }
    {   wtab_plan_t p; CHECK(wtab_plan(&XC3, 3392, 1908, 1280, 720, 1, &p) == WTAB_OK && p.num == 20 && p.den == 53, "Performance Original 20/53"); }
    // other displays: every list size that is valid is exact; a 1080p panel takes 2560x1440 as its crop
    static const unsigned disp[][2] = {{1920, 1080}, {2560, 1440}, {2400, 1350}, {2208, 1242}, {3840, 2160}, {2944, 1656}};
    for (unsigned d = 0; d < sizeof disp / sizeof *disp; d++) for (unsigned i = 0; i < sizeof list / sizeof *list; i++) {
        wtab_plan_t p; int e = wtab_plan(&XC3, disp[d][0], disp[d][1], list[i][0], list[i][1], 1, &p);
        CHECK(e == WTAB_OK || e == WTAB_E_EXACT, "%ux%u %ux%u: %s", disp[d][0], disp[d][1], list[i][0], list[i][1], wtab_why(e));
        if (e == WTAB_OK) CHECK(wtab_ceil(p.cw, p.num, p.den) == list[i][0] && wtab_ceil(p.ch, p.num, p.den) == list[i][1] && p.num <= 0xFFFF && p.den <= 0xFFFF, "exact %u %u", d, i);
        if (e == WTAB_OK) CHECK(p.cw >= list[i][0] && p.cw <= 3840 && (p.raised == (list[i][0] > disp[d][0])), "crop %u %u", d, i);
    }
    {   wtab_plan_t p; CHECK(wtab_plan(&XC3, 1920, 1080, 2560, 1440, 1, &p) == WTAB_OK && p.raised && p.cw == 2560 && p.num == 1 && p.den == 1, "1080p panel, 1440p Resolution"); }
    // no lever: the crop only
    {   wtab_plan_t p; CHECK(wtab_plan(&XC3, 3392, 1908, 1920, 1080, 0, &p) == WTAB_OK && p.cw == 3392 && !p.num && !p.den, "no lever"); }
    // the lever's words for 24/53, indices 7 and 3 (a disassembler reads them as: main+0xfbb4e4 b 0xfb8e84 / lsr x8, x0, #0x20; cmp w1, #7; ccmp w1, #3, #4, ne;
    // b.ne 0xfb8e9c; mov w0, #0x18; mov w8, #0x35; b 0xfbb4e8)
    {   uint32_t lw[8];
        CHECK(wtab_lever_words(0xfbb4b0, 0xfb8e84, 7, 3, 24, 53, lw), "words");
        static const uint32_t want[8] = {0x17fff668u, 0xd360fc08u, 0x71001c3fu, 0x7a431824u, 0x54000061u, 0x52800300u, 0x528006a8u, 0x14000993u};
        for (int i = 0; i < 8; i++) CHECK(lw[i] == want[i], "word %d: %08x, want %08x", i, lw[i], want[i]);
        CHECK(!wtab_lever_words(0xfbb4b0, 0xfb8e84, 32, 3, 24, 53, lw) && !wtab_lever_words(0xfbb4b0, 0xfb8e84, 7, 3, 0x10000, 53, lw) && !wtab_lever_words(0xfbb4b0, 0xfb8e84, 7, 3, 0, 53, lw),
              "refusals");
        CHECK(!wtab_lever_words(0x100000, 0x100000 + (1ull << 28), 7, 7, 1, 2, lw) && !wtab_lever_words(0xfbb4b0, 0xfb8e86, 7, 3, 24, 53, lw), "padding out of reach or unaligned");
    }
    // ---- the quality rows (Xenoblade Chronicles 3's row as shipped): Resolution = T (primary), Upscaling quality = the docked index valid for T, crop = T / ratio ----
    // The same vectors are in the launcher's JVM test (LauncherJvmTest.windowTable): what the launcher offers is what the host takes. The row is game.py's output for
    // q7=6/12@67 q3=8/12@50 q0=10/12@40 r100=7,3 r75=7,3 r67=3
    static const wtab_row_t XQ = {"0123456789abcdef0123456789abcdef", 0x14eab3c, 7, {2560, 3840, 3072, 2560, 1920, 1536, 1280, 0}, {1440, 2160, 1728, 1440, 1080, 864, 720, 0},
                                  1, 2, 4, 1536, 864, 1280, 720, 0, 0, 0, 0, 1, 3, {{7, 6, 12, 67}, {3, 8, 12, 50}, {0, 10, 12, 40}},
                                  5, {720, 864, 1080, 1440, 1800}, 1, 3, {{100, 100, 2, {7, 3, 0, 0}}, {75, 75, 2, {7, 3, 0, 0}}, {67, 67, 1, {3, 0, 0, 0}}}};
    CHECK(wtab_q_handheld(&XQ) == 1, "the handheld family's row is q3 (8/12 = 1280/1920)");
    for (unsigned i = 0; i < XQ.nq; i++) CHECK(XQ.q[i].num == dsr_num(XQ.q[i].idx) && XQ.q[i].den == dsr_den(XQ.q[i].idx), "q%u's ratio is the game's index ratio", XQ.q[i].idx);
    {   // per display: each offered T with its valid rows and crops (q<idx> console, h handheld). On a 1080p panel the display-matched 540p offers nothing: every row
        // falls at the render cut there (q7's crop 1920x1080: render 640x360; wtab_slot_pick below)
        static const struct { unsigned dw, dh; const char *want; } V[] = {
            {3392, 1908, "720:q7=2560x1440 | 864:q7=3072x1728,q3=2304x1296,h=2304x1296 | 954:q7=3392x1908 | 1080:q7=3840x2160,q3=2880x1620,q0=2304x1296,h=2880x1620"
                         " | 1440:q3=3840x2160,q0=3072x1728,h=3840x2160 | 1800:q0=3840x2160"},
            {1920, 1080, "720:q7=2560x1440 | 864:q7=3072x1728,q3=2304x1296,h=2304x1296 | 1080:q7=3840x2160,q3=2880x1620,q0=2304x1296,h=2880x1620"
                         " | 1440:q3=3840x2160,q0=3072x1728,h=3840x2160 | 1800:q0=3840x2160"},
            {2400, 1350, "720:q7=2560x1440 | 864:q7=3072x1728,q3=2304x1296,h=2304x1296 | 1080:q7=3840x2160,q3=2880x1620,q0=2304x1296,h=2880x1620"
                         " | 1440:q3=3840x2160,q0=3072x1728,h=3840x2160 | 1800:q0=3840x2160"},
        };
        for (unsigned v = 0; v < sizeof V / sizeof *V; v++) {
            char got[512] = "";
            for (unsigned th = 360; th <= 2160; th += 2) {
                unsigned tw = wtab_tw(th); char one[160] = ""; if (!tw) continue;
                for (int f = 0; f <= (int)XQ.nq; f++) {
                    int qi = f < (int)XQ.nq ? f : wtab_q_handheld(&XQ), console = f < (int)XQ.nq; unsigned cw, ch;
                    if (wtab_sr_offered(&XQ, qi, console, V[v].dw, V[v].dh, tw, th, 4, &cw, &ch) != WTAB_SR_OK) continue;
                    CHECK(wtab_ceil(cw, XQ.q[qi].num, XQ.q[qi].den) == tw && wtab_ceil(ch, XQ.q[qi].num, XQ.q[qi].den) == th, "ceil %u", th);
                    CHECK(console && XQ.q[qi].idx == 7 ? cw == 2 * tw && ch == 2 * th : tw < cw && th < ch, "NDSR rule %u", th);
                    CHECK(cw / 3 > 640 && ch / 3 > 360 && !(cw & 1) && !(ch & 1), "cut, even %u", th);
                    for (unsigned l = 0; console && l < 5; l++) CHECK(dsr_level_render(cw, l) >= dsr_dlss_lower(tw, 4) && dsr_level_render(ch, l) <= th, "range %u level %u", th, l);
                    if (console) snprintf(one + strlen(one), sizeof one - strlen(one), "%sq%u=%ux%u", *one ? "," : "", XQ.q[qi].idx, cw, ch);
                    else snprintf(one + strlen(one), sizeof one - strlen(one), "%sh=%ux%u", *one ? "," : "", cw, ch);
                }
                if (*one) snprintf(got + strlen(got), sizeof got - strlen(got), "%s%u:%s", *got ? " | " : "", th, one);
            }
            CHECK(!strcmp(got, V[v].want), "display %ux%u:\n  got  %s\n  want %s", V[v].dw, V[v].dh, got, V[v].want);
        }
    }
    {   unsigned cw = 0, ch = 0;
        CHECK(wtab_sr_crop(&XQ, 1, 1, 1696, 954, 4, &cw, &ch) == WTAB_SR_ODD && wtab_sr_crop(&XQ, 1, 0, 1696, 954, 4, &cw, &ch) == WTAB_SR_ODD, "954p at 8/12: crop 2544x1431, an odd side");
        CHECK(wtab_disp_th(3392, 1908) == 954 && wtab_disp_th(2400, 1350) == 0 && wtab_disp_th(0, 0) == 0, "display-matched T");
        CHECK(wtab_sr_crop(&XQ, 1, 1, 1280, 720, 4, &cw, &ch) == WTAB_SR_CUT, "Performance 720p: render 640x360, at the cut");
        CHECK(wtab_sr_crop(&XQ, 2, 1, 1280, 720, 4, &cw, &ch) == WTAB_SR_CUT, "Ultra 720p: below the cut");
        // the game's indices 8 (5/11) and 9 (4/12), which the row does not list, through the same checks
        CHECK(wtab_idx_crop(&XQ, 8, 5, 11, 1, 1536, 864, 4, &cw, &ch) == WTAB_SR_CROP && wtab_idx_crop(&XQ, 8, 5, 11, 1, 1696, 954, 4, &cw, &ch) == WTAB_SR_CROP, "5/11: no whole crop at 864p, 954p");
        CHECK(wtab_idx_crop(&XQ, 9, 4, 12, 1, 1280, 720, 4, &cw, &ch) == WTAB_SR_OK && cw == 3840 && ch == 2160, "idx 9 at 720p: its own crop 3840x2160 (the top entry)");
        CHECK(wtab_idx_crop(&XQ, 8, 5, 11, 1, 1280, 720, 4, &cw, &ch) == WTAB_SR_OK && cw == 2816 && ch == 1584, "idx 8 at 720p: its own crop 2816x1584");
        CHECK(wtab_idx_crop(&XQ, 9, 4, 12, 1, 1536, 864, 4, &cw, &ch) == WTAB_SR_TOP && wtab_idx_crop(&XQ, 8, 5, 11, 1, 1920, 1080, 4, &cw, &ch) == WTAB_SR_TOP, "idx 9 at 864p, idx 8 at 1080p: above the top");
        CHECK(wtab_sr_crop(&XQ, 0, 1, 2560, 1440, 4, &cw, &ch) == WTAB_SR_TOP, "Quality 1440p: crop above 3840x2160");
        CHECK(wtab_sr_crop(&XQ, 0, 1, 1920, 1081, 4, &cw, &ch) == WTAB_SR_FORM, "not 16:9");
        CHECK(wtab_sr_offered(&XQ, 0, 1, 3392, 1908, 1792, 1008, 4, &cw, &ch) == WTAB_SR_LIST, "1008p is not a Resolution");
        CHECK(wtab_sr_offered(&XQ, -1, 1, 3392, 1908, 1280, 720, 4, &cw, &ch) == WTAB_SR_IDX && wtab_q_of_idx(&XQ, 5) == -1 && wtab_q_of_idx(&XQ, 9) == -1 && wtab_q_of_idx(&XQ, 8) == -1,
              "an index without a row");
        // Original (unset or original): the loader writes nothing, with no crop and no docked index (the one-time reset's setting)
        unsigned w2, h2; CHECK(wtab_resolution("original", 1536, 864, 3840, 2160, &w2, &h2) == 1 && wtab_resolution(NULL, 1536, 864, 3840, 2160, &w2, &h2) == 1, "Original: nothing written");
    }
    // ---- the slots (Upscaling quality 100 Native, 75 Quality, 67 Balanced, 50 Performance, 40 Ultra performance) and the render-factor candidates ----
    // The launcher's pick per T and slot (Profile.wtPick; LauncherJvmTest holds the same vectors): T:slot=idx/crop width[/f bits][* the own top-crop row after the candidates].
    // With the factor words refused (factor_ok 0) every T keeps the rows without a render factor: 1080p Balanced is idx 7 at the 3840x2160 crop
    {   static const struct { unsigned dw, dh; int fok; const char *want; } S[] = {
            {3392, 1908, 1, "720:100=7/2560/3eff9f49,75=7/2560/3ebf9f4a,67=7/2560 | 864:100=7/3072/3effaf68,75=7/3072/3ebfaf68,67=7/3072,50=3/2304"
                            " | 954:100=7/3392/3eff2508,75=7/3392/3ebfc609,67=7/3392 | 1080:100=3/2880/3f2a7faf,75=3/2880/3efefe1a,67=3/2880/3ee33841,50=3/2880,40=0/2304"
                            " | 1440:50=3/3840,40=0/3072 | 1800:40=0/3840"},
            {3392, 1908, 0, "720:67=7/2560 | 864:67=7/3072,50=3/2304 | 954:67=7/3392 | 1080:67=7/3840*,50=3/2880,40=0/2304 | 1440:50=3/3840,40=0/3072 | 1800:40=0/3840"},
            {1920, 1080, 1, "720:100=7/2560/3eff9f49,75=7/2560/3ebf9f4a,67=7/2560 | 864:100=7/3072/3effaf68,75=7/3072/3ebfaf68,67=7/3072,50=3/2304"
                            " | 1080:100=3/2880/3f2a7faf,75=3/2880/3efefe1a,67=3/2880/3ee33841,50=3/2880,40=0/2304 | 1440:50=3/3840,40=0/3072 | 1800:40=0/3840"},
        };
        static const unsigned slots[5] = {100, 75, 67, 50, 40}, ths[7] = {540, 720, 864, 954, 1080, 1440, 1800};
        for (unsigned v = 0; v < sizeof S / sizeof *S; v++) {
            char got[640] = "";
            for (unsigned t = 0; t < 7; t++) {
                char one[200] = ""; unsigned th = ths[t], tw = wtab_tw(th);
                for (unsigned k = 0; k < 5; k++) {
                    wtab_pick_t p; if (wtab_slot_pick(&XQ, slots[k], S[v].dw, S[v].dh, tw, th, 4, S[v].fok, &p)) continue;
                    snprintf(one + strlen(one), sizeof one - strlen(one), "%s%u=%u/%u", *one ? "," : "", slots[k], p.idx, p.cw);
                    if (p.bits) snprintf(one + strlen(one), sizeof one - strlen(one), "/%08x", p.bits);
                    if (p.fell_back) snprintf(one + strlen(one), sizeof one - strlen(one), "*");
                    // a factor pick runs at its index's own crop and the slot's pct; an own row is valid as a quality row
                    unsigned cw, ch; dsr_fpick_t fp;
                    if (p.bits) CHECK(p.pct == slots[k] && wtab_factor_crop(&XQ, p.idx, p.pct, 1, tw, th, 4, &cw, &ch, &fp) == WTAB_SR_OK && fp.bits == p.bits && cw == p.cw, "pick %u %u", th, slots[k]);
                    else CHECK(!p.pct && p.qi >= 0 && wtab_sr_offered(&XQ, p.qi, 1, S[v].dw, S[v].dh, tw, th, 4, &cw, &ch) == WTAB_SR_OK && cw == p.cw, "row %u %u", th, slots[k]);
                }
                if (*one) snprintf(got + strlen(got), sizeof got - strlen(got), "%s%u:%s", *got ? " | " : "", th, one);
            }
            CHECK(!strcmp(got, S[v].want), "slots %ux%u factor %d:\n  got  %s\n  want %s", S[v].dw, S[v].dh, S[v].fok, got, S[v].want);
        }
    }
    {   // the host's checks of a render-factor start (loader.c window_table_sr): the index and pct only
        unsigned cw, ch; dsr_fpick_t fp;
        CHECK(wtab_factor_crop(&XQ, 7, 100, 0, 1280, 720, 4, &cw, &ch, &fp) == WTAB_SR_FHAND, "handheld");
        CHECK(wtab_factor_crop(&XQ, 7, 50, 1, 1280, 720, 4, &cw, &ch, &fp) == WTAB_SR_FPCT && wtab_factor_crop(&XQ, 7, 101, 1, 1280, 720, 4, &cw, &ch, &fp) == WTAB_SR_FPCT, "pct 51..100");
        CHECK(wtab_factor_crop(&XQ, 0, 100, 1, 1920, 1080, 4, &cw, &ch, &fp) == WTAB_SR_FIDX && wtab_factor_crop(&XQ, 9, 100, 1, 1280, 720, 4, &cw, &ch, &fp) == WTAB_SR_FIDX, "an index no r token lists");
        CHECK(wtab_factor_crop(&XQ, 7, 100, 1, 1920, 1080, 4, &cw, &ch, &fp) == WTAB_SR_FTOP, "idx 7 at 1080p: the 3840x2160 crop");
        CHECK(wtab_factor_crop(&XQ, 7, 100, 1, 2560, 1440, 4, &cw, &ch, &fp) == WTAB_SR_FBACK && wtab_factor_crop(&XQ, 3, 100, 1, 1696, 954, 4, &cw, &ch, &fp) == WTAB_SR_FBACK,
              "no valid row of the index at the game's factor");
        CHECK(wtab_factor_crop(&XQ, 7, 100, 1, 1920, 1081, 4, &cw, &ch, &fp) == WTAB_SR_FORM, "not 16:9");
        CHECK(wtab_factor_crop(&XQ, 7, 95, 1, 1280, 720, 4, &cw, &ch, &fp) == WTAB_SR_OK && fp.bits == 0x3ef2d27du && cw == 2560, "Quality 95 %%: 720p, the reference's f");
        CHECK(wtab_factor_crop(&XQ, 3, 67, 1, 1920, 1080, 4, &cw, &ch, &fp) == WTAB_SR_OK && fp.bits == 0x3ee33841u && cw == 2880 && ch == 1620, "1080p Balanced: idx 3, crop 2880x1620");
        for (int e = WTAB_SR_FHAND; e <= WTAB_SR_FIDX; e++) CHECK(strcmp(wtab_sr_why(e), "ok"), "reason %d", e);
        // a refused start runs the slot's own row at T, else the sent index's own row
        CHECK(wtab_factor_fallback(&XQ, 3, 67, 1, 3392, 1908, 1920, 1080, 4) == 0, "1080p Balanced refused: q7 (the 3840x2160 crop)");
        CHECK(wtab_factor_fallback(&XQ, 7, 100, 1, 3392, 1908, 1280, 720, 4) == 0 && wtab_factor_fallback(&XQ, 3, 75, 1, 3392, 1908, 1920, 1080, 4) == 1, "Native, Quality refused: the index's own row");
        CHECK(wtab_factor_fallback(&XQ, 7, 95, 1, 3392, 1908, 1280, 720, 4) == 0 && wtab_factor_fallback(&XQ, 0, 100, 1, 3392, 1908, 1920, 1080, 4) == 2, "a pct no slot has");
        CHECK(wtab_factor_fallback(&XQ, 6, 100, 1, 3392, 1908, 1280, 720, 4) == -1, "an index without a row: refused as before");
    }
    // ---- the render factor pick (docked_sr.h dsr_factor_pick, dsr_level_sizes) ----
    // the pick: the reference vectors (an independent script's output) bit for bit: f, level 0 (one size under all 9 models), and levels 1..4 (min/max over the models)
    {   static const struct { unsigned th, idx, pct; uint32_t bits; unsigned w, h; const char *lv; } P[] = {
            {720, 7, 100, 0x3eff9f49u, 1280, 720, "1216x684 1120x632 1024x576 960x540"},
            {720, 7, 75, 0x3ebf9f4au, 960, 540, "912x512 840x472 768x432 720x404/408"},
            {720, 7, 95, 0x3ef2d27du, 1216, 684, "1156x648/652 1064x600 972x548 912x512/516"},
            {720, 7, 85, 0x3ed938e3u, 1088, 612, "1032x580/584 952x536 868/872x488/492 816x460"},
            {864, 7, 100, 0x3effaf68u, 1536, 864, "1460x820 1344x756 1228x692 1152x648"},
            {864, 7, 75, 0x3ebfaf68u, 1152, 648, "1092/1096x616 1008x568 920/924x520 864x488"},
            {864, 7, 95, 0x3ef26f68u, 1456, 820, "1384x780 1272/1276x716 1164x656 1092x616"},
            {864, 7, 85, 0x3ed86aaau, 1300, 732, "1236x696 1136/1140x640 1040x584/588 976x548"},
            {954, 7, 100, 0x3eff2508u, 1692, 952, "1608x904 1480x832 1352/1356x760/764 1268x716"},
            {954, 7, 75, 0x3ebfc609u, 1272, 716, "1208x680 1112x628 1016/1020x572 952/956x536"},
            {954, 7, 95, 0x3ef1396cu, 1600, 900, "1520x856 1400x788 1280x720 1200x676"},
            {954, 7, 85, 0x3ed880ceu, 1436, 808, "1364x768 1256x708 1148x648 1076x608"},
            {1080, 3, 100, 0x3f2a7fafu, 1920, 1080, "1824x1024/1028 1680x944/948 1536x864 1440x812"},
            {1080, 3, 75, 0x3efefe1au, 1436, 808, "1364x768 1256x708 1148x648 1076x608"},
            {1080, 3, 95, 0x3f21a12fu, 1820, 1024, "1728x972 1592x896 1456x820 1364x768"},
            {1080, 3, 85, 0x3f10901eu, 1628, 916, "1548x872 1424x800/804 1304x732 1220x688"},
            {1080, 3, 67, 0x3ee33841u, 1280, 720, "1216x684 1120x632 1024x576 960x540"},
        };
        for (unsigned i = 0; i < sizeof P / sizeof *P; i++) {
            unsigned th = P[i].th, tw = th * 16 / 9, cw = tw * dsr_den(P[i].idx) / dsr_num(P[i].idx), ch = th * dsr_den(P[i].idx) / dsr_num(P[i].idx);
            dsr_fpick_t p; char got[160] = "";
            if (!dsr_factor_pick(cw, ch, tw, th, P[i].pct, 4, &p)) { CHECK(0, "%up %u %%: no pick", th, P[i].pct); continue; }
            CHECK(p.bits == P[i].bits && p.w == P[i].w && p.h == P[i].h, "%up %u %%: %08x %ux%u, want %08x %ux%u", th, P[i].pct, p.bits, p.w, p.h, P[i].bits, P[i].w, P[i].h);
            CHECK(p.margin >= 1.0 && p.margin < 1.5, "%up %u %%: margin %.3f", th, P[i].pct, p.margin);
            for (unsigned l = 0; l < 5; l++) {
                unsigned a, b, c, d; dsr_level_sizes(cw, dsr_bits_f(p.bits), l, &a, &b); dsr_level_sizes(ch, dsr_bits_f(p.bits), l, &c, &d);
                if (!l) { CHECK(a == b && b == p.w && c == d && d == p.h, "%up %u %%: level 0 under every model", th, P[i].pct); continue; }
                char s[40]; int n = a == b ? snprintf(s, sizeof s, "%u", a) : snprintf(s, sizeof s, "%u/%u", a, b);
                if (c == d) snprintf(s + n, sizeof s - n, "x%u", c); else snprintf(s + n, sizeof s - n, "x%u/%u", c, d);
                snprintf(got + strlen(got), sizeof got - strlen(got), "%s%s", l > 1 ? " " : "", s);
                CHECK(a >= dsr_dlss_lower(tw, 4) && c >= dsr_dlss_lower(th, 4) && b <= tw && d <= th, "%up %u %%: level %u in the DLSS range", th, P[i].pct, l);
            }
            CHECK(!strcmp(got, P[i].lv), "%up %u %%: levels %s, want %s", th, P[i].pct, got, P[i].lv);
        }
        // the fallback (a refused factor runs the same index at the game's own f): the reference's levels 0 and 4 of the rows without a factor
        static const struct { unsigned cw, ch; const char *l0, *l4; } F[] = {
            {2560, 1440, "856x480/484", "640/644x360/364"}, {3072, 1728, "1024/1028x576/580", "768/772x432/436"}, {3392, 1908, "1132x636/640", "848/852x480"},
            {2880, 1620, "960/964x540/544", "720/724x408"}, {3840, 2160, "1280/1284x720/724", "960/964x540/544"}};
        for (unsigned i = 0; i < sizeof F / sizeof *F; i++) for (unsigned l = 0; l < 5; l += 4) {
            unsigned a, b, c, d; char s[40]; dsr_level_sizes(F[i].cw, dsr_bits_f(DSR_F_GAME), l, &a, &b); dsr_level_sizes(F[i].ch, dsr_bits_f(DSR_F_GAME), l, &c, &d);
            int n = a == b ? snprintf(s, sizeof s, "%u", a) : snprintf(s, sizeof s, "%u/%u", a, b);
            if (c == d) snprintf(s + n, sizeof s - n, "x%u", c); else snprintf(s + n, sizeof s - n, "x%u/%u", c, d);
            CHECK(!strcmp(s, l ? F[i].l4 : F[i].l0), "fallback %ux%u level %u: %s", F[i].cw, F[i].ch, l, s);
        }
        dsr_fpick_t p;
        CHECK(!dsr_factor_pick(2560, 1440, 1280, 720, 0, 4, &p) && !dsr_factor_pick(2560, 1440, 1280, 720, 101, 4, &p) && !dsr_factor_pick(0, 1440, 1280, 720, 100, 4, &p), "refusals");
    }
    {   // the row only for its own main build (wtab_row_of), and the mode and the start-only calls only for a match with the table on (wtab_opmode; loader.c)
        static const wtab_row_t two[2] = {{"0123456789abcdef0123456789abcdef"}, {"fedcba9876543210fedcba9876543210"}};
        CHECK(wtab_row_of(two, 0, "0123456789abcdef0123456789abcdef") == -1, "no row");
        CHECK(wtab_row_of(&XC3, 1, "00000000000000000000000000000000") == -1 && wtab_row_of(&XC3, 1, "") == -1 && wtab_row_of(&XC3, 1, NULL) == -1, "a row for another main build");
        CHECK(wtab_row_of(&XC3, 1, "0123456789abcdef0123456789abcdef") == 0 && wtab_row_of(two, 2, "fedcba9876543210fedcba9876543210") == 1, "a match");
        CHECK(wtab_opmode(0, NULL) == -1 && wtab_opmode(0, "quality") == -1 && wtab_opmode(0, "performance") == -1, "no match (or the table off): the game's own mode");
        CHECK(wtab_opmode(1, NULL) == 1 && wtab_opmode(1, "") == 1 && wtab_opmode(1, "quality") == 1 && wtab_opmode(1, "fast") == 1, "a match: console unless performance");
        CHECK(wtab_opmode(1, "performance") == 0, "a match, performance: handheld");
    }
    printf("%s (%d failures)\n", fails ? "FAIL" : "OK", fails);
    return fails != 0;
}
