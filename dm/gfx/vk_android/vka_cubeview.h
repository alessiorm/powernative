// Sampled NVN cube-view layer range normalization (shared by vka_tex.c view_of and vka_tex_id_can_cube).
// Plain C with no Vulkan so dm/host/tests/t_android_cubeview.c compiles on any host.
// On NVN, cube and cube-array texture views may count their layer range in cubes (1 cube = 6 faces)
// rather than faces (Pokemon Sword, ELDEN RING Tarnished Edition's IBL cubemap views 0+1 on 128x128x6).
#ifndef VKA_CUBEVIEW_H
#define VKA_CUBEVIEW_H
#include <stdint.h>
#include "../nvn/include/nvn.h"

static inline void vka_tex_view_layers(uint32_t layers, int target, int set_layers, uint32_t first, uint32_t count, uint32_t *a0, uint32_t *na) {
    *a0 = set_layers ? first : 0;
    *na = set_layers && count ? count : (*a0 < layers ? layers - *a0 : 0);
    // Like nvn_mtl.m tex_by_id: cube views can count cubes rather than faces. Resolve
    // count 0 (remaining faces) first, and convert only when the entire range fits.
    // Widen before adding and multiplying so an invalid range cannot wrap into a fit.
    if (set_layers && (target == NVN_TEXTURE_TARGET_CUBEMAP || target == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY) &&
        *na % 6 && ((uint64_t)*a0 + *na) * 6 <= layers) {
        *a0 *= 6; *na *= 6;
    }
    uint32_t remaining = *a0 < layers ? layers - *a0 : 0;
    if (*na > remaining) *na = remaining;
}
#endif
