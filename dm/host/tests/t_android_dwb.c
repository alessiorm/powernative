// Which textures the GPU drew are written back into their guest storage (dm/gfx/vk_android/vka_dwb.h): small mip-chained ones drawn in one frame, two frames later, only into
// storage that is still zero or holds their own last write-back, word by word against a guest write in between (TotK's grass tiles: CPU copies of drawn tiles were all zero)
#include <stdio.h>
#include "../../gfx/vk_android/vka_dwb.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    CHECK(dwb_noted(209000, 9, 1, 1, 1), "a 260x260 RG8 tile with nine levels was not noted");
    CHECK(!dwb_noted(209000, 1, 1, 1, 1), "a texture without mips (a frame's render target) was noted");
    CHECK(!dwb_noted(8u << 20, 9, 1, 1, 1), "a large texture was noted");
    CHECK(!dwb_noted(209000, 9, 6, 1, 1), "a layered texture was noted");
    CHECK(!dwb_noted(209000, 9, 1, 1, 0), "a texture whose image texels are not its storage's (depth, mapped format) was noted");
    CHECK(!dwb_noted(0, 9, 1, 1, 1), "a texture without storage was noted");

    CHECK(dwb_due(100, 100, 0, 0, 0) == DWB_WAIT, "written back in the frame it was drawn");
    CHECK(dwb_due(101, 100, 0, 0, 0) == DWB_WAIT, "written back one frame after the drawing");
    CHECK(dwb_due(102, 100, 0, 0, 0) == DWB_NOW, "not written back two frames after the drawing");
    CHECK(dwb_due(500, 100, 0, 0, 0) == DWB_NOW, "not written back long after the drawing");
    CHECK(dwb_due(102, 100, 99, 0, 0) == DWB_NEVER, "a texture drawn in two frames (a render target in use) was written back");
    CHECK(dwb_due(102, 100, 0, 100, 0) == DWB_NEVER, "written back twice for one drawing");
    CHECK(dwb_due(102, 100, 0, 0, 100) == DWB_NEVER, "written back over storage another image drew in the same frame");
    CHECK(dwb_due(102, 100, 0, 0, 101) == DWB_NEVER, "written back over storage another image drew since");
    CHECK(dwb_due(102, 100, 0, 0, 99) == DWB_NOW, "an older drawing of another image over the storage stopped the write-back");
    CHECK(dwb_due(102, 0, 0, 0, 0) == DWB_NEVER, "a texture never drawn was written back");

    uint8_t z[24] = {0}, a[24], b[24];
    for (int i = 0; i < 24; i++) { a[i] = (uint8_t)(i + 1); b[i] = (uint8_t)(0x80 + i); }
    CHECK(dwb_may_write(z, 24, 0), "zero storage refused");
    CHECK(!dwb_may_write(a, 24, 0), "storage the CPU wrote taken over");
    CHECK(dwb_may_write(a, 24, dwb_hash(a, 24)), "the texture's own last write-back refused");
    CHECK(!dwb_may_write(b, 24, dwb_hash(a, 24)), "storage the CPU wrote after the last write-back taken over");
    CHECK(dwb_hash(z, 0) != 0, "a hash of 0 (stands for none)");

    _Alignas(8) uint8_t dst[24] = {0};
    dst[9] = 0x55;   // a guest write into word 1 after the check
    size_t left = dwb_cas_write(dst, z, a, 24);
    CHECK(left == 1, "words left to the guest: %zu, want 1", left);
    CHECK(!memcmp(dst, a, 8) && !memcmp(dst + 16, a + 16, 8), "texels not written where the storage still held zero");
    CHECK(dst[9] == 0x55 && dst[8] == 0, "a guest write in between overwritten");
    if (fails) { printf("%d failures\n", fails); return 1; }
    printf("t_android_dwb: ok\n");
    return 0;
}
