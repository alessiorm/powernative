// Portable regression for vka_tex.c's view_of and vka_tex_id_can_cube layer ranges.
#include <stdio.h>
#include "../../gfx/vk_android/vka_cubeview.h"

int main(void) {
    const struct {
        const char *name;
        uint32_t layers;
        int target, set_layers;
        uint32_t first, count, a0, na;
    } cases[] = {
        {"Elden Ring 128x128x6, cube view 0+1", 6, 8, 1, 0, 1, 0, 6},
        {"second cube", 12, 8, 1, 1, 1, 6, 6},
        {"last two cubes", 24, 9, 1, 2, 2, 12, 12},
        {"one cube in an array", 6, 9, 1, 0, 1, 0, 6},
        {"cube count greater than six", 42, 8, 1, 0, 7, 0, 42},
        {"array count greater than six", 48, 9, 1, 1, 7, 6, 42},
        {"six faces stay faces", 36, 8, 1, 0, 6, 0, 6},
        {"twelve faces stay faces", 72, 9, 1, 0, 12, 0, 12},
        {"face offset stays a face offset", 72, 9, 1, 6, 6, 6, 6},
        {"zero means all remaining faces", 12, 8, 1, 0, 0, 0, 12},
        {"zero after a face offset", 12, 9, 1, 6, 0, 6, 6},
        {"zero does not make the base a cube index", 12, 9, 1, 1, 0, 1, 11},
        {"no layer range", 12, 8, 0, 1, 1, 0, 12},
        {"2D array stays in faces", 12, 4, 1, 1, 1, 1, 1},
        {"2D stays in faces", 6, 1, 1, 0, 1, 0, 1},
        {"too few image faces", 5, 8, 1, 0, 1, 0, 1},
        {"converted range does not fit", 12, 9, 1, 2, 1, 2, 1},
        {"oversized count is clipped, not converted", 6, 8, 1, 0, 7, 0, 6},
        {"base at end", 6, 8, 1, 6, 1, 6, 0},
        {"zero at end", 6, 8, 1, 6, 0, 6, 0},
        {"base past end", 6, 8, 1, 7, 1, 7, 0},
        {"zero past end", 6, 8, 1, 7, 0, 7, 0},
        {"empty image", 0, 8, 1, 0, 1, 0, 0},
        {"addition overflow", UINT32_MAX, 9, 1, UINT32_MAX, 1, UINT32_MAX, 0},
        {"multiplication overflow", UINT32_MAX, 9, 1, 0, 715827883, 0, 715827883},
        {"largest fitting cube range", UINT32_MAX, 9, 1, 715827881, 1, 4294967286u, 6},
    };
    unsigned fails = 0;
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        uint32_t a0, na;
        vka_tex_view_layers(cases[i].layers, cases[i].target, cases[i].set_layers, cases[i].first, cases[i].count, &a0, &na);
        if (a0 != cases[i].a0 || na != cases[i].na) {
            printf("FAIL %s: got %u+%u, expected %u+%u\n", cases[i].name, a0, na, cases[i].a0, cases[i].na);
            fails++;
        }
    }
    printf("t_android_cubeview: %s (%zu cases)\n", fails ? "FAILED" : "ok", sizeof cases / sizeof *cases);
    return fails != 0;
}
