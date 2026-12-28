// The array layers the resolve after a render pass covers (vka_guest.c rs_after, "Resolve attachments of a pass that draws nothing"). A pass without multiview renders
// the framebuffer's layers: layers 0 .. fb_layers - 1 of each attachment's view, so the resolve covers min(framebuffer layers, colour view layers, resolve view layers)
// from each view's base layer. A pass with multiview (a view mask on its subpass) renders the views whose bits are set, view i at layer i of each attachment's view,
// whatever the framebuffer's layer count (1 there): one range per run of set bits, cut at the smaller view. Layers outside the ranges are not touched.
// Pure arithmetic, free of Vulkan and Android, so the host test (dm/host/tests/t_android_rsrange.c) can check it.
#ifndef VKA_RSRANGE_H
#define VKA_RSRANGE_H
#include <stdint.h>

enum { RSR_MAX = 16 };   // ranges at most (a 32-bit view mask has at most 16 runs of set bits)
typedef struct { uint32_t first, count; } rsr_range;   // layers first .. first + count - 1, counted from each view's base layer

// The ranges for a framebuffer of fb_layers layers, the subpass's view mask (0: no multiview) and the two views' layer counts; returns how many (0: nothing to resolve)
static inline uint32_t rsr_ranges(uint32_t fb_layers, uint32_t view_mask, uint32_t c_layers, uint32_t r_layers, rsr_range out[RSR_MAX]) {
    uint32_t lim = c_layers < r_layers ? c_layers : r_layers, n = 0;
    if (!view_mask) {
        uint32_t k = fb_layers < lim ? fb_layers : lim;
        if (k) { out[0].first = 0; out[0].count = k; n = 1; }
        return n;
    }
    for (uint32_t b = 0; b < 32 && b < lim && n < RSR_MAX;) {
        if (!((view_mask >> b) & 1)) { b++; continue; }
        uint32_t e = b; while (e < 32 && e < lim && ((view_mask >> e) & 1)) e++;
        out[n].first = b; out[n].count = e - b; n++; b = e;
    }
    return n;
}
#endif
