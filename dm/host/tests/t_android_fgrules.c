// The motion-vector frame generator's input rules (dm/gfx/vk_android/vka_fgrules.h, with vka_updepth.h; used by vka_fgmv.c and vka_fgui.c):
// 1. The op flags gate: every reversed-Z call (flag 8 set; Fire Emblem Fortune's Weave's 0xa / 0x2000000a / 0xb) is taken exactly when the old rule
//    (flags & 0xE) == 0xA took it; a forward-Z call (Xenoblade Chronicles 3 - Nintendo Switch 2 Edition's 0x3) with low-res unjittered vectors is taken too;
//    jittered or full-resolution vectors are refused under both conventions.
// 2. The motion vector formats: RG16F and RGBA16F, nothing else.
// 3. The depth flip per call (upd_forward, upd_flip with DM_FG_MV_DEPTH): a reversed-Z call without the switch is never flipped (the path before this change).
// 4. The window rectangle of a picture without UI (fg_ui_src ndsr): from 0,0, clamped to the image, empty or offset refused.
// 5. The UI layer rule (fgui/uidiff.comp) under the composite (fgmv/resolve.comp: out = enc(dec(L.rgb) + dec(G) * L.a), stored as 8 bits): at G = the game frame's
//    picture the frame comes back, for all 256 codes of a channel: bit for bit with the opaque layer, within one code with the window's alpha (fg_ui_alpha 1, the
//    rounding and the cap of uidiff.comp's fractional layer).
// 6. The alpha gate: every combination of its six inputs (the UI layer pass among them); only all of them turn the window's alpha 0 on.
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include "../../gfx/vk_android/vka_fgrules.h"
#include "../../gfx/vk_android/vka_updepth.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static float dec(float c) { return c >= 0.04045f ? powf((c + 0.055f) / 1.055f, 2.4f) : c / 12.92f; }
static float enc(float l) { l = l < 0 ? 0 : l > 1 ? 1 : l; return l >= 0.0031308f ? 1.055f * powf(l, 1.0f / 2.4f) - 0.055f : l * 12.92f; }
static uint32_t ch8(uint32_t px, int i) { return (px >> (8 * i)) & 0xFFu; }
static uint32_t q8(float v) { return (uint32_t)lrintf((v < 0 ? 0 : v > 1 ? 1 : v) * 255.0f); }
// The composite of a layer pixel over a picture pixel, as the resolve does it (UNORM 8-bit load and store, round to nearest)
static uint32_t composite(uint32_t L, uint32_t G) {
    float a = (float)ch8(L, 3) / 255.0f; uint32_t o = 0xFF000000u;
    for (int i = 0; i < 3; i++) o |= q8(enc(dec((float)ch8(L, i) / 255.0f) + dec((float)ch8(G, i) / 255.0f) * a)) << (8 * i);
    return o;
}
// uidiff.comp's fractional layer (mode 1): om = 1 - the window's alpha, capped (rounded down to 8 bits) so no channel of f - om p is below 0; L = (enc(f - om p), om)
static uint32_t frac_layer(uint32_t F, uint32_t P) {
    float om = (float)(255u - ch8(F, 3)) / 255.0f, mn = 1.0f;
    for (int i = 0; i < 3; i++) { float fl = dec(ch8(F, i) / 255.0f), pl = dec(ch8(P, i) / 255.0f); float r = pl > 0 ? fl / pl : 1.0f; if (r < mn) mn = r; }
    float cap = floorf(255.0f * mn) / 255.0f; if (om > cap) om = cap;
    uint32_t o = q8(om) << 24;
    for (int i = 0; i < 3; i++) { float v = dec(ch8(F, i) / 255.0f) - om * dec(ch8(P, i) / 255.0f); o |= q8(enc(v < 0 ? 0 : v)) << (8 * i); }
    return o;
}

int main(void) {
    // 1. the flags gate, over the low byte and a few high bits
    for (uint32_t hi = 0; hi < 4; hi++)
        for (uint32_t lo = 0; lo < 256; lo++) {
            uint32_t f = lo | hi << 25;
            int old = (f & 0xEu) == 0xAu;
            if (f & 8u) CHECK(fgr_flags_ok(f) == old, "reversed-Z flags %#x: %d, the old rule %d", f, fgr_flags_ok(f), old);
            else CHECK(fgr_flags_ok(f) == ((f & 6u) == 2u), "forward-Z flags %#x", f);
        }
    static const uint32_t fefw[] = {0xa, 0x2000000a, 0xb, 0x2000000b};
    for (unsigned i = 0; i < sizeof fefw / sizeof *fefw; i++) CHECK(fgr_flags_ok(fefw[i]) && !upd_forward(fefw[i]), "reversed-Z %#x", fefw[i]);
    CHECK(fgr_flags_ok(0x3) && upd_forward(0x3), "the forward-Z call 0x3 refused");
    CHECK(!fgr_flags_ok(0x7) && !fgr_flags_ok(0xe) && !fgr_flags_ok(0x8) && !fgr_flags_ok(0x1), "jittered or full-resolution vectors taken");
    // 2. motion formats
    CHECK(fgr_mv_kind(83) == 1 && fgr_mv_kind(97) == 2 && !fgr_mv_kind(0) && !fgr_mv_kind(76) && !fgr_mv_kind(103) && !fgr_mv_kind(109), "motion formats");
    // 3. the flip per call, with and without DM_FG_MV_DEPTH
    int bad;
    CHECK(!upd_flip(NULL, upd_forward(0x2000000a), &bad) && !bad, "reversed-Z, no switch: flipped");
    CHECK(!upd_flip("", upd_forward(0xa), &bad) && !upd_flip("auto", upd_forward(0xa), &bad), "reversed-Z, auto: flipped");
    CHECK(upd_flip(NULL, upd_forward(0x3), &bad) && !bad, "forward-Z, no switch: not flipped");
    CHECK(!upd_flip("reversed", upd_forward(0x3), &bad) && upd_flip("forward", upd_forward(0xa), &bad), "the switch does not override");
    CHECK(upd_flip("bogus", upd_forward(0x3), &bad) && bad, "a bad value is not auto");
    // 4. the snapshot rectangle (the network's output rectangle)
    uint32_t cw, chh;
    CHECK(fgr_snap_rect(3840, 2160, 0, 0, 2880, 1620, &cw, &chh) && cw == 2880 && chh == 1620, "console crop");
    CHECK(fgr_snap_rect(3840, 2160, 0, 0, 1920, 1080, &cw, &chh) && cw == 1920 && chh == 1080, "handheld crop");
    CHECK(fgr_snap_rect(1920, 1080, 0, 0, 3072, 1728, &cw, &chh) && cw == 1920 && chh == 1080, "clamped");
    CHECK(!fgr_snap_rect(3840, 2160, 8, 0, 1920, 1080, &cw, &chh) && !fgr_snap_rect(3840, 2160, 0, 0, 0, 1080, &cw, &chh) && !fgr_snap_rect(0, 0, 0, 0, 1, 1, &cw, &chh), "offset or empty taken");
    // 5. the layer rule under the composite: every code of each channel as P (= the picture under the UI) and as F (with UI)
    bad = 0; int badf = 0;
    for (uint32_t c = 0; c < 256; c++) {
        uint32_t P = 0xFF000000u | c | ((255 - c) << 8) | ((c * 7 & 255) << 16);
        uint32_t F = 0x80000000u | ((c * 13 + 5) & 255) | (c << 8) | (((c + 128) & 255) << 16);
        uint32_t Lp = fgr_ui_layer(P, P), Lf = fgr_ui_layer(F, P);
        if (Lp != 0xFF000000u) bad++;
        if ((composite(Lp, P) & 0xFFFFFFu) != (P & 0xFFFFFFu)) bad++;   // no UI: the game frame's own pixel
        if ((composite(Lf, P) & 0xFFFFFFu) != (F & 0xFFFFFFu)) bad++;   // UI: the post-UI pixel, whatever the picture under it
        if ((composite(Lf, 0xFF000000u | (c * 31 & 255) * 0x010101u) & 0xFFFFFFu) != (F & 0xFFFFFFu)) bad++;   // UI over a generated picture: still the UI pixel
        for (uint32_t a = 0; a < 256; a += 17) {   // fractional: the window's alpha a over P, a still frame (G = P) gives F within 1 code
            uint32_t Fa = (F & 0xFFFFFFu) | a << 24, L = frac_layer(Fa, P), o = composite(L, P);
            for (int i = 0; i < 3; i++) { int d = (int)ch8(o, i) - (int)ch8(Fa, i); if (d > 1 || d < -1) { badf++; break; } }
        }
    }
    CHECK(!bad, "layer rule / composite round trip: %d of 1024 checks wrong", bad);
    CHECK(!badf, "fractional layer: %d still frames off by more than 1 code", badf);
    CHECK(fgr_ui_layer(0x00102030u, 0xFF102030u) == 0xFF000000u, "alpha is not compared");
    CHECK(fgr_ui_layer(0xFF102031u, 0xFF102030u) == 0x00102031u, "one bit of difference is UI");
    // 6. the alpha gate
    for (int m = 0; m < 128; m++) {
        int want = m & 1 ? 1 : (m & 32 ? 2 : 0), abi = m & 2 ? 3 : 2, r8 = !!(m & 4), route = !!(m & 8), fg = !!(m & 16), pass = !!(m & 64);
        CHECK(fgr_ui_alpha(want, abi, r8, route, fg, pass) == (want == 1 && abi == 3 && r8 && route && fg && pass), "alpha gate %d", m);
    }
    CHECK(!fgr_ui_alpha(1, 1, 1, 1, 1, 1) && !fgr_ui_alpha(1, 3, 1, 1, 0, 1) && fgr_ui_alpha(1, 4, 1, 1, 1, 1), "alpha gate: interface 1, FG off, interface 4");
    CHECK(!fgr_ui_alpha(1, 3, 1, 1, 1, 0), "alpha gate: alpha 0 without the UI layer pass (a build without frame generation's UI shaders)");
    if (fails) { printf("t_android_fgrules: %d failures\n", fails); return 1; }
    printf("t_android_fgrules: ok\n");
    return 0;
}
