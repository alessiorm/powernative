// The depth-image rule of the profile key mesh_prepass_cut (vka_draw.c mesh_cut; docs/reference/rendering.md "Depth-only mesh prepass drawn as spikes on Qualcomm's
// driver"): a depth-only draw of a listed prepass mesh shader is cut only into a depth image of the kind its pair's colour draws tested EQUAL against in the last frames,
// so a shadow draw of the same program is drawn as asked. Pure C, no Vulkan: the unit test dm/host/tests/t_android_prepass.c checks it.
//
// The depth image is told by its shape (format, size, layers, samples, the view's layer and format), not by its texture's Initialize serial: Ocarina of Time initializes
// its scene depth texture anew every frame (a 1440x810 D32 target: serials 13120, 13275, 13312, 13346, ... in frames 764-767), so its colour draws of one frame never
// named the image its prepass draws of the next one used, and no prepass draw was cut (2026-11-12). The shadow images differ in format and size from the scene's depth.
#pragma once
#include <stdint.h>
#include "../nvn/dmsh_abi_vk.h"

// A depth target's identity: a hash of its shape; never 0 (0: no depth target)
static inline uint64_t vkpp_depth_shape(uint32_t format, uint32_t w, uint32_t h, uint32_t depth, uint32_t samples, uint32_t layer) {
    uint64_t x = 0xcbf29ce484222325ull;
    const uint32_t v[6] = {format, w, h, depth, samples > 1 ? samples : 1, layer};
    for (int i = 0; i < 6; i++) { x ^= v[i]; x *= 0x100000001b3ull; x ^= x >> 29; }
    return x | 1ull << 63;
}

enum { VKPP_SLOTS = 4, VKPP_SEEN_FRAMES = 4 };
// A pair's state: the depth images its colour draws tested EQUAL against and the frame each was last seen; the frame its prepass draw was last cut (frames counted from 1)
typedef struct { uint64_t dep[VKPP_SLOTS], seen[VKPP_SLOTS], cut; } vkpp_pair;

// A colour draw of the pair, testing EQUAL against depth image dep in frame f: noted. 1: a prepass draw of the pair was cut in this frame or the one before (the colour
// draw then needs that depth: drawn by prepass_draw, else LEQUAL); 0: none was (the prepass was drawn as the game asked, or not at all): EQUAL as asked
static inline int vkpp_colour(vkpp_pair *p, uint64_t dep, uint64_t f) {
    int s = 0;
    for (int k = 0; k < VKPP_SLOTS; k++) {
        if (p->dep[k] == dep) { s = k; break; }
        if (p->seen[k] < p->seen[s]) s = k;   // else the slot seen longest ago
    }
    p->dep[s] = dep; p->seen[s] = f;
    return p->cut && f - p->cut <= 1;
}
// A depth-only draw of the pair's prepass mesh shader into depth image dep in frame f: 1 = cut it (the pair's colour draws tested EQUAL against an image of that shape
// within the last VKPP_SEEN_FRAMES frames), noted as cut; 0 = draw it as asked (another image: a shadow map; or no colour draw seen yet)
static inline int vkpp_prepass(vkpp_pair *p, uint64_t dep, uint64_t f) {
    if (!dep) return 0;
    for (int k = 0; k < VKPP_SLOTS; k++)
        if (p->seen[k] && p->dep[k] == dep && f - p->seen[k] <= VKPP_SEEN_FRAMES) { p->cut = f; return 1; }
    return 0;
}

// A shader's bindings write guest memory: a binding it writes or does atomics on, or one whose slot or kind the library could not tell. A cut prepass draw whose task or
// mesh shader writes is still run with rasterizer discard (vka_draw.c prepass_side), so what it writes for the draws after it is there
static inline int vkpp_binds_write(const dmsh_vk_bind *b, unsigned n) {
    for (unsigned j = 0; b && j < n; j++)
        if ((b[j].flags & (DMSH_VK_BF_RW | DMSH_VK_BF_ATOMIC | DMSH_VK_BF_NOSLOT)) || b[j].kind == DMSH_VK_KIND_GMEM_LOG || b[j].kind == DMSH_VK_KIND_UNKNOWN) return 1;
    return 0;
}

// DM_VK_PREPASS_CUT (vka_draw.c vtx_cut): the vertex-draw form of the cut. The cut depth-only prepass draws of a frame, by geometry (index buffer, counts, indirect
// record), so that only the colour draws whose own prepass draw was cut leave EQUAL; a colour draw whose prepass was drawn (a pixel shader that discards) keeps EQUAL and
// its cut-out. The NVN depth funcs (nvn.h): LESS 2, EQUAL 3, LEQUAL 4, GREATER 5, GEQUAL 7
enum { VKPP_GEOM_SLOTS = 4096, VKPP_GEOM_PROBE = 8 };
typedef struct { uint64_t key, frame; uint32_t func; } vkpp_geom;
// The func a colour draw tests in place of EQUAL after a prepass of func df was cut: equal allowed, the direction kept (reversed depth: GEQUAL); 0: a func not cut
static inline uint32_t vkpp_relaxed(uint32_t df) { return df == 2 || df == 4 ? 4 : df == 5 || df == 7 ? 7 : 0; }
// A cut prepass draw of geometry key (never 0) in frame f, depth func df: noted. 0: no slot free (the draw is then drawn as asked, so no colour draw waits for it)
static inline int vkpp_geom_put(vkpp_geom *t, uint64_t key, uint64_t f, uint32_t df) {
    uint32_t h = (uint32_t)(key ^ key >> 32) % VKPP_GEOM_SLOTS; vkpp_geom *free_ = 0;
    for (int k = 0; k < VKPP_GEOM_PROBE; k++) {
        vkpp_geom *e = &t[(h + k) % VKPP_GEOM_SLOTS];
        if (e->key == key) { e->frame = f; e->func = vkpp_relaxed(df); return 1; }
        if (!free_ && (!e->key || f - e->frame > 1)) free_ = e;
    }
    if (!free_) return 0;
    free_->key = key; free_->frame = f; free_->func = vkpp_relaxed(df);
    return 1;
}
// The func a colour draw of geometry key tests in frame f in place of EQUAL: its prepass draw's, relaxed, when that was cut in this frame or the one before; 0: EQUAL as asked
static inline uint32_t vkpp_geom_func(const vkpp_geom *t, uint64_t key, uint64_t f) {
    uint32_t h = (uint32_t)(key ^ key >> 32) % VKPP_GEOM_SLOTS;
    for (int k = 0; k < VKPP_GEOM_PROBE; k++) { const vkpp_geom *e = &t[(h + k) % VKPP_GEOM_SLOTS]; if (e->key == key && f - e->frame <= 1) return e->func; }
    return 0;
}
