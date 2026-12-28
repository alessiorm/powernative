// The docked spatial-ratio index (docked_sr.h; loader.c docked_sr_apply), with Xenoblade Chronicles 3 - Nintendo Switch 2 Edition's sites: the env parse, the word-shape
// check before any write, the new words and table, and the sizes (the game's ceil, the Boost crops, the DLSS input by DRS level against the DLSS range); the render
// factor's words and DM_DOCKED_RENDER_PCT (the factor pick's reference vectors are in t_window_table.c)
#include <stdio.h>
#include "../docked_sr.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    // env: unset / empty / 7 = nothing written; 0..9 otherwise; junk refused
    CHECK(dsr_parse_idx(NULL) == -1 && dsr_parse_idx("") == -1 && dsr_parse_idx("7") == -1, "own");
    for (int i = 0; i < 10; i++) { char s[2] = {(char)('0' + i), 0}; if (i != 7) CHECK(dsr_parse_idx(s) == i, "idx %d", i); }
    CHECK(dsr_parse_idx("10") == -2 && dsr_parse_idx("-1") == -2 && dsr_parse_idx("a") == -2 && dsr_parse_idx("0 ") == -2, "junk");
    // the words: mov w8, #7 (0x528000e8) -> mov w8, #N (capstone: 0x52800008 mov w8, #0; 0x528000c8 mov w8, #6)
    CHECK(dsr_mov(DSR_MOV_W8, 0) == 0x52800008u && dsr_mov(DSR_MOV_W8, 6) == 0x528000c8u && dsr_mov(DSR_MOV_W8, 7) == DSR_MOV_W8 && dsr_mov(DSR_MOV_W8, 9) == 0x52800128u, "w8");
    // the table: [0] = N, [1..4] = min(N + 1, 9), [5] = 9; a DRS level above 0 never gets a larger ratio (a higher index is a smaller ratio)
    uint32_t t[DSR_NTAB];
    dsr_table(0, t); CHECK(t[0] == 0 && t[1] == 1 && t[4] == 1 && t[5] == 9, "table 0");
    dsr_table(7, t); for (unsigned i = 0; i < DSR_NTAB; i++) CHECK(t[i] == dsr_table_own(i), "table 7 = the game's own at %u", i);
    dsr_table(9, t); CHECK(t[0] == 9 && t[1] == 9 && t[5] == 9, "table 9");
    for (unsigned n = 0; n < DSR_NIDX; n++) { dsr_table(n, t);
        for (unsigned i = 1; i < DSR_NTAB; i++) CHECK((double)dsr_num(t[i]) / dsr_den(t[i]) <= (double)dsr_num(n) / dsr_den(n), "idx %u level %u: not a larger ratio", n, i); }
    for (unsigned i = 1; i < DSR_NIDX; i++) CHECK(dsr_num(i) * dsr_den(i - 1) < dsr_num(i - 1) * dsr_den(i), "ratios fall with the index (%u)", i);
    // the check: the shipped words pass; any one word off is named
    uint32_t s[3] = {DSR_MOV_W8, DSR_MOV_W8, DSR_MOV_W8}, own[DSR_NTAB];
    for (unsigned i = 0; i < DSR_NTAB; i++) own[i] = dsr_table_own(i);
    CHECK(dsr_check(s, own) == 0, "shipped");
    s[1] = 0x52800008u; CHECK(dsr_check(s, own) == 2, "site 2 already written"); s[1] = DSR_MOV_W8;
    own[5] = 8; CHECK(dsr_check(s, own) == 9, "table word 5"); own[5] = 9;
    own[0] = 0; CHECK(dsr_check(s, own) == 4, "table word 0"); own[0] = 7;
    // the row: one build, the sites as read in the game's main
    static const dsr_row_t rows[] = DSR_ROWS;
    CHECK(sizeof rows / sizeof *rows == 1 && rows[0].site[0] == 0xfcc894 && rows[0].site[1] == 0xfcca04 && rows[0].site[2] == 0x1081384 && rows[0].table == 0x14edd88, "row");
    // the sizes: exact pairs with the game's ceil
    unsigned w = 0, h = 0;
    CHECK(dsr_boost_crop(0, &w, &h) && w == 3840 && h == 2160, "scale 0");
    CHECK(dsr_boost_crop(1, &w, &h) && w == 3072 && h == 1728, "scale 1");
    CHECK(dsr_boost_crop(2, &w, &h) && w == 2560 && h == 1440 && !dsr_boost_crop(3, &w, &h), "scale 2");
    static const unsigned pair[][6] = {{3, 3072, 1728, 2048, 1152, 0}, {0, 3072, 1728, 2560, 1440, 0}, {0, 3840, 2160, 3200, 1800, 0}, {5, 3072, 1728, 1792, 1008, 0},
                                       {3, 2880, 1620, 1920, 1080, 0}, {7, 3392, 1908, 1696, 954, 0}, {7, 3072, 1728, 1536, 864, 0}, {7, 3840, 2160, 1920, 1080, 0}};
    for (unsigned i = 0; i < sizeof pair / sizeof *pair; i++) {
        unsigned n = pair[i][0], ow = dsr_ceil(pair[i][1], dsr_num(n), dsr_den(n)), oh = dsr_ceil(pair[i][2], dsr_num(n), dsr_den(n));
        CHECK(ow == pair[i][3] && oh == pair[i][4], "idx %u at %ux%u: %ux%u", n, pair[i][1], pair[i][2], ow, oh);
    }
    CHECK(dsr_ceil(3072, 8, 11) == 2235 && dsr_ceil(1728, 8, 11) == 1257, "idx 2 at 3072: odd sides from the game's ceil");
    // the DLSS input by DRS level: crop / 3 .. crop / 4
    CHECK(dsr_level_render(3840, 0) == 1280 && dsr_level_render(2160, 0) == 720 && dsr_level_render(3840, 4) == 960 && dsr_level_render(2160, 4) == 540, "render 3840");
    CHECK(dsr_level_render(3072, 0) == 1024 && dsr_level_render(1728, 4) == 432 && dsr_level_render(3840, 5) == 0, "render 3072");
    // idx 0 at 3840 (out 3200x1800): range 3 1 starts at 1067x600, so levels 3-4 (1024, 960) fall below; range 4 1 (800x450) holds every level
    CHECK(dsr_dlss_lower(3200, 3) == 1067 && dsr_dlss_lower(1800, 3) == 600 && dsr_dlss_lower(3200, 4) == 800 && dsr_dlss_lower(3200, 0) == 0, "range");
    CHECK(dsr_level_render(3840, 2) >= 1067 && dsr_level_render(3840, 3) < 1067, "idx 0 at 3840, range 3: level 2 holds, level 3 below");
    // idx 7 (the game's own) at every crop: every level holds with range 3 1
    for (int sc = 0; sc < 3; sc++) { dsr_boost_crop(sc, &w, &h); unsigned ow = dsr_ceil(w, 6, 12);
        for (unsigned l = 0; l < 5; l++) CHECK(dsr_level_render(w, l) >= dsr_dlss_lower(ow, 3), "idx 7 scale %d level %u", sc, l); }
    // ---- the render factor (main+0x108c538: movz w8, #0xaac1; movk w8, #0x3eaa, lsl #16 -> f 0x3eaaaac1, about 1/3) ----
    CHECK(rows[0].factor == 0x108c538, "factor site");
    CHECK(dsr_f_bits(1.0f / 3.0f) == 0x3eaaaaabu && DSR_F_GAME == 0x3eaaaac1u, "the game's f is 1/3 to 5e-6, not the nearest float");
    {   uint32_t fw[2];
        dsr_factor_words(DSR_F_GAME, fw); CHECK(fw[0] == DSR_F_MOVZ && fw[1] == DSR_F_MOVK, "the game's bits give the game's words");
        // capstone: 0x5293e928 movz w8, #0x9f49; 0x72a7dfe8 movk w8, #0x3eff, lsl #16
        dsr_factor_words(0x3eff9f49u, fw); CHECK(fw[0] == 0x5293e928u && fw[1] == 0x72a7dfe8u, "720p Native words %08x %08x", fw[0], fw[1]);
        CHECK(dsr_factor_check(DSR_F_MOVZ, DSR_F_MOVK) == 0 && dsr_factor_check(0x5293e928u, DSR_F_MOVK) == 1 && dsr_factor_check(DSR_F_MOVZ, 0x72a7dfe8u) == 2, "word check");
    }
    // DM_DOCKED_RENDER_PCT
    CHECK(dsr_parse_pct(NULL) == -1 && dsr_parse_pct("") == -1, "unset");
    CHECK(dsr_parse_pct("0") == 0 && dsr_parse_pct("51") == 51 && dsr_parse_pct("100") == 100 && dsr_parse_pct("075") == 75, "values");
    CHECK(dsr_parse_pct("101") == -2 && dsr_parse_pct("1000") == -2 && dsr_parse_pct("-5") == -2 && dsr_parse_pct("75 ") == -2 && dsr_parse_pct("x") == -2, "junk");
    if (fails) { printf("t_docked_sr: %d failed\n", fails); return 1; }
    printf("t_docked_sr: ok\n");
    return 0;
}
