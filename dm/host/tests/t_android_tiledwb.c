// The profile's block-linear write-back target (dm/gfx/vk_android/vka_twbtgt.h; vka_tex.c twb_tgt_kind, game.tsv tiled_wb_target): only the exact size, NVN format and
// texture flags match, only with DM_VK_TILED_WB_TARGET on, and only a render into an untracked, plain 2D texture with storage in a live pool the CPU can read is written
// back. Xenoblade Chronicles 3 - Nintendo Switch 2 Edition's save thumbnail (320x180, format 0x25, flags 0x4) stayed black without it: the CPU read zeros from the pool
#include <stdio.h>
#include "../../gfx/vk_android/vka_twbtgt.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    const vka_twb_tgt xc3 = {320, 180, 0x25, 0x4}, none = {0, 0, 0, 0};   // the save thumbnail; a profile without the row
    // A render into level 0 of an untracked 320x180 target in a live pool the CPU reads (the thumbnail as the game draws it)
    const vka_twb_tgt_in t = {.push_desc = 1, .color_level = 0, .has_mem = 1, .samples = 1, .layers = 1, .target_2d = 1, .whole = 1, .fmt_ok = 1, .pool_live = 1};
    CHECK(vka_twb_tgt_shape(&xc3, 1, 320, 180, 0x25, 0x4) && vka_twb_tgt_hit(&t), "the target (320x180 0x25 flags 0x4, an untracked render) was not matched");
    // The shape: that exact size, format and flags
    CHECK(!vka_twb_tgt_shape(&xc3, 1, 321, 180, 0x25, 0x4) && !vka_twb_tgt_shape(&xc3, 1, 320, 181, 0x25, 0x4) && !vka_twb_tgt_shape(&xc3, 1, 640, 360, 0x25, 0x4)
          && !vka_twb_tgt_shape(&xc3, 1, 180, 320, 0x25, 0x4), "a near size matched");
    CHECK(!vka_twb_tgt_shape(&xc3, 1, 320, 180, 0x26, 0x4) && !vka_twb_tgt_shape(&xc3, 1, 320, 180, 0x1, 0x4), "another format matched");
    CHECK(!vka_twb_tgt_shape(&xc3, 1, 320, 180, 0x25, 0xc) && !vka_twb_tgt_shape(&xc3, 1, 320, 180, 0x25, 0x0) && !vka_twb_tgt_shape(&xc3, 1, 320, 180, 0x25, 0x5)
          && !vka_twb_tgt_shape(&xc3, 1, 320, 180, 0x25, 0x8), "other texture flags matched (flags 0xc are the save list's slot pictures, filled from the files)");
    CHECK(!vka_twb_tgt_shape(&xc3, 0, 320, 180, 0x25, 0x4), "DM_VK_TILED_WB_TARGET=0 matched");
    CHECK(!vka_twb_tgt_shape(&none, 1, 320, 180, 0x25, 0x4) && !vka_twb_tgt_shape(&none, 1, 0, 0, 0, 0), "a profile without tiled_wb_target matched");
    // The rest of the rule
    vka_twb_tgt_in x;
    x = t; x.track = 1;          CHECK(!vka_twb_tgt_hit(&x), "a tracked target was taken (DM_VK_TILED_WB's rule)");
    x = t; x.color_level = -1;   CHECK(!vka_twb_tgt_hit(&x), "a clear / copy / shader image write into the target was taken (the thumbnail's write is a render)");
    x = t; x.color_level = 32;   CHECK(!vka_twb_tgt_hit(&x), "a render into level 32 was taken");
    x = t; x.color_level = 3;    CHECK(vka_twb_tgt_hit(&x), "a render into level 3 was refused");
    x = t; x.push_desc = 0;      CHECK(!vka_twb_tgt_hit(&x), "taken without push descriptors");
    x = t; x.child = 1;          CHECK(!vka_twb_tgt_hit(&x), "a level child was taken (its parent takes the write)");
    x = t; x.pool_no_cpu = 1;    CHECK(!vka_twb_tgt_hit(&x), "a CPU_NO_ACCESS pool was taken");
    x = t; x.pool_virtual = 1;   CHECK(!vka_twb_tgt_hit(&x), "a virtual pool was taken");
    x = t; x.pool_sparse = 1;    CHECK(!vka_twb_tgt_hit(&x), "a sparse pool was taken");
    x = t; x.pool_live = 0;      CHECK(!vka_twb_tgt_hit(&x), "a finalized pool was taken");
    x = t; x.has_mem = 0;        CHECK(!vka_twb_tgt_hit(&x), "a texture without storage was taken");
    x = t; x.samples = 4;        CHECK(!vka_twb_tgt_hit(&x), "an MSAA texture was taken");
    x = t; x.layers = 2;         CHECK(!vka_twb_tgt_hit(&x), "a layered texture was taken");
    x = t; x.target_2d = 0;      CHECK(!vka_twb_tgt_hit(&x), "a texture other than 2D was taken");
    x = t; x.whole = 0;          CHECK(!vka_twb_tgt_hit(&x), "an image of another size than its texture was taken");
    x = t; x.fmt_ok = 0;         CHECK(!vka_twb_tgt_hit(&x), "a block-compressed or odd-sized format was taken");
    x = t; x.linear = 1;         CHECK(!vka_twb_tgt_hit(&x), "a linear texture was taken");
    x = t; x.sparse = 1;         CHECK(!vka_twb_tgt_hit(&x), "a sparse texture was taken");
    printf("%s: %s\n", __FILE__, fails ? "FAILED" : "ok");
    return fails != 0;
}
