// The layers the resolve after a render pass covers (dm/gfx/vk_android/vka_rsrange.h): the framebuffer's layer count, or the view mask with multiview, cut at the
// smaller view. Each case resolves made-up 4-layer images over the computed ranges, as vkCmdResolveImage would, and checks that the layers outside keep their pixels.
// A host test of the computed range: no GPU and no driver run here.
#include <stdio.h>
#include <string.h>
#include "../../gfx/vk_android/vka_rsrange.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

enum { L = 8 };   // layers of each made-up image
// One pixel per layer: the multisampled image holds 100 + layer, the resolve target 7 (its original content); a resolve copies the layers of the ranges, from each view's base
static void resolve(const rsr_range *r, uint32_t n, uint32_t cbase, uint32_t rbase, const int *ms, int *dst) {
    for (uint32_t i = 0; i < n; i++) for (uint32_t k = 0; k < r[i].count; k++) dst[rbase + r[i].first + k] = ms[cbase + r[i].first + k];
}
// Which layers of the target were written (bit per layer), after a resolve with these inputs
static uint32_t written(uint32_t fb_layers, uint32_t mask, uint32_t c_layers, uint32_t r_layers, uint32_t cbase, uint32_t rbase) {
    int ms[L], dst[L]; for (int i = 0; i < L; i++) { ms[i] = 100 + i; dst[i] = 7; }
    rsr_range r[RSR_MAX]; uint32_t n = rsr_ranges(fb_layers, mask, c_layers, r_layers, r), bits = 0;
    resolve(r, n, cbase, rbase, ms, dst);
    for (int i = 0; i < L; i++) {
        if (dst[i] != 7) { bits |= 1u << i; CHECK(dst[i] == ms[cbase + i - rbase], "layer %d holds %d, not the multisampled layer %u", i, dst[i], cbase + i - rbase); }
    }
    return bits;
}

int main(void) {
    // the reviewer's case: a 1-layer framebuffer with two 4-layer views resolves layer 0 alone; layers 1..3 keep their pixels
    CHECK(written(1, 0, 4, 4, 0, 0) == 0x1, "1-layer framebuffer, 4-layer views: %#x", written(1, 0, 4, 4, 0, 0));
    // the same with views from base layer 2 of 8-layer images: layer 2 alone, its neighbours 1 and 3 untouched
    CHECK(written(1, 0, 4, 4, 2, 2) == 0x4, "views from layer 2: %#x", written(1, 0, 4, 4, 2, 2));
    // a 2-layer framebuffer, 4-layer views: layers 0 and 1
    CHECK(written(2, 0, 4, 4, 0, 0) == 0x3, "2-layer framebuffer: %#x", written(2, 0, 4, 4, 0, 0));
    // the framebuffer's layers, cut at the smaller view (a 3-layer colour view and a 2-layer resolve view)
    CHECK(written(4, 0, 3, 2, 0, 0) == 0x3, "smaller view: %#x", written(4, 0, 3, 2, 0, 0));
    // a 4-layer framebuffer with 4-layer views: all four
    CHECK(written(4, 0, 4, 4, 0, 0) == 0xf, "4 layers: %#x", written(4, 0, 4, 4, 0, 0));
    // multiview: the views of the mask, whatever the framebuffer's layer count (1); mask 0b0101 resolves layers 0 and 2, layers 1 and 3 keep their pixels
    CHECK(written(1, 0x5, 4, 4, 0, 0) == 0x5, "view mask 0b0101: %#x", written(1, 0x5, 4, 4, 0, 0));
    { rsr_range r[RSR_MAX]; uint32_t n = rsr_ranges(1, 0x5, 4, 4, r);
      CHECK(n == 2 && r[0].first == 0 && r[0].count == 1 && r[1].first == 2 && r[1].count == 1, "two ranges of one layer: %u", n); }
    // multiview, two views at layers 1 and 2: one range of two layers; layers 0 and 3 untouched
    { rsr_range r[RSR_MAX]; uint32_t n = rsr_ranges(1, 0x6, 4, 4, r);
      CHECK(n == 1 && r[0].first == 1 && r[0].count == 2, "one range of two layers: %u", n);
      CHECK(written(1, 0x6, 4, 4, 0, 0) == 0x6, "view mask 0b0110: %#x", written(1, 0x6, 4, 4, 0, 0)); }
    // multiview, views beyond the smaller view are cut (mask 0b1111, 2-layer resolve view)
    CHECK(written(1, 0xf, 4, 2, 0, 0) == 0x3, "mask cut at the smaller view: %#x", written(1, 0xf, 4, 2, 0, 0));
    // the most ranges a mask gives (every other bit of 32): 16, and none past the views' layers
    { rsr_range r[RSR_MAX]; uint32_t n = rsr_ranges(1, 0x55555555u, 64, 64, r);
      CHECK(n == RSR_MAX && r[15].first == 30 && r[15].count == 1, "16 ranges: %u", n); }
    // nothing to resolve: a 0-layer view or framebuffer
    { rsr_range r[RSR_MAX]; CHECK(rsr_ranges(0, 0, 4, 4, r) == 0 && rsr_ranges(1, 0, 0, 4, r) == 0 && rsr_ranges(1, 0x1, 4, 0, r) == 0, "0 layers: no range"); }
    if (fails) { printf("t_android_rsrange: %d failures\n", fails); return 1; }
    printf("t_android_rsrange: ok\n");
    return 0;
}
