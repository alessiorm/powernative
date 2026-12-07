// vka_spv_s2f_mask: float(select(b, -1, 0)) becomes select(b, -1.0, 0.0), the float constants added before the first function (port of shirai91/nx2android 0d7c28b)
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "../vk_android/vka_spvpatch.h"
#define OP(n, op) ((n) << 16 | (op))
int main(void) {
    const uint32_t m[] = {0x07230203, 0x10000, 0, 13, 0,
        OP(4, 21), 1, 32, 1, OP(3, 22), 2, 32, OP(2, 20), 3,               // int, float, bool
        OP(4, 43), 1, 4, 0xFFFFFFFFu, OP(4, 43), 1, 5, 0, OP(3, 41), 3, 6,  // -1, 0, true
        OP(2, 19), 7, OP(3, 33), 8, 7,                                       // void, void()
        OP(5, 54), 7, 9, 0, 8, OP(2, 248), 10,
        OP(6, 169), 1, 11, 6, 4, 5, OP(4, 111), 2, 12, 11,                   // select(true, -1, 0), float of it
        OP(1, 253), OP(1, 56)};
    size_t nw = sizeof m / 4, on = 0; uint32_t sites = 0;
    uint32_t *o = vka_spv_s2f_mask(m, nw, &on, &sites);
    assert(o && sites == 1 && on == nw + 8 + 2 && o[3] == 15);
    const uint32_t consts[] = {OP(4, 43), 2, 13, 0xBF800000u, OP(4, 43), 2, 14, 0}, sel[] = {OP(6, 169), 2, 12, 6, 13, 14};
    size_t f = 30;   // where OpFunction was
    for (size_t i = 0; i < 8; i++) assert(o[f + i] == consts[i]);
    for (size_t i = 0; i < 6; i++) assert(o[f + 8 + 5 + 2 + 6 + i] == sel[i]);
    free(o);
    uint32_t plain[sizeof m / 4]; for (size_t i = 0; i < nw; i++) plain[i] = m[i];
    plain[nw - 6] = OP(4, 112);   // a ConvertUToF is left alone
    assert(!vka_spv_s2f_mask(plain, nw, &on, &sites));
    puts("t_vka_s2f ok");
    return 0;
}
