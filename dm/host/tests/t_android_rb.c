// RGB5A1 held as A1R5G5B5 (dm/gfx/vk_android/vka_rb.h): a sampled view gives the game's channels back whatever swizzle it asks for
#include <assert.h>
#include <stdio.h>
#include "../../gfx/vk_android/vka_rb.h"
static float pick(VkComponentSwizzle s, const float c[4], int own) {
    switch (s) {
    case VK_COMPONENT_SWIZZLE_IDENTITY: return c[own]; case VK_COMPONENT_SWIZZLE_ZERO: return 0; case VK_COMPONENT_SWIZZLE_ONE: return 1;
    default: return c[s - VK_COMPONENT_SWIZZLE_R];
    }
}
int main(void) {
    int n = 0;
    for (unsigned px = 0; px < 0x10000; px += 0x137) {
        float game[4] = {px & 31, px >> 5 & 31, px >> 10 & 31, px >> 15};          // the game's layout: red in bits 0-4
        float host[4] = {px >> 10 & 31, px >> 5 & 31, px & 31, px >> 15};          // what A1R5G5B5 reads from the same bits
        for (int k = 0; k < 7 * 7 * 7 * 7; k++) {
            VkComponentMapping m = {k % 7, k / 7 % 7, k / 49 % 7, k / 343}, r = vka_rb_swizzle(m);
            VkComponentSwizzle a[4] = {m.r, m.g, m.b, m.a}, b[4] = {r.r, r.g, r.b, r.a};
            for (int c = 0; c < 4; c++) { assert(pick(a[c], game, c) == pick(b[c], host, c)); n++; }
        }
    }
    printf("RGB5A1 as A1R5G5B5: %d channel reads: PASS\n", n);
}
