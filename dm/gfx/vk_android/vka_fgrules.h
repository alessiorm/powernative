// SPDX-License-Identifier: MIT
// The motion-vector frame generator's input rules (vka_fgmv.c, vka_fgui.c): which DLSS op records it takes and how it reads their depth and motion vectors. Pure
// arithmetic, no Vulkan (dm/host/tests/t_android_fgrules.c).
//
// Depth convention: the engine's passes take reversed Z (near 1, far 0). Each DLSS call says its own convention in NGX's flag 8 (DepthInverted, vka_updepth.h
// upd_forward), as FSR 3.1 reads it (vka_exec.c dlss_eval). A forward-Z call's depth is flipped (z' = 1 - z, fgmv/zflip.comp) into an R32F image the op pass reads
// instead; a reversed-Z call takes the path it always took. DM_FG_MV_DEPTH=auto|forward|reversed (live, vka_updepth.h upd_flip, as DM_VK_FSR3_DEPTH) overrides the
// convention for the flip only. The op must have low-resolution motion vectors (2) and must not be jittered (4); HDR (1) and the bits above 8 are not looked at.
#pragma once
#include <stdint.h>

// The op record's flags: low-res motion vectors set, jittered clear, either depth convention. A reversed-Z call (8 set) is taken exactly when it was before
// ((flags & 0xE) == 0xA)
static inline int fgr_flags_ok(uint32_t flags) { return (flags & 0x6u) == 0x2u; }

// The motion vector texture's format (a VkFormat's value): 1 RG16F (R16G16_SFLOAT, 83), 2 RGBA16F (R16G16B16A16_SFLOAT, 97; its .xy are the vectors), 0 not taken
enum { FGR_RG16F = 83, FGR_RGBA16F = 97 };
static inline int fgr_mv_kind(int vkfmt) { return vkfmt == FGR_RG16F ? 1 : vkfmt == FGR_RGBA16F ? 2 : 0; }

// The UI layer from the NDSR upscaler's output (fg_ui_src ndsr, vka_fgui.c). The picture without UI is the window rectangle the NDSR stand-in has just written (vka_draw.c
// ndsr_rects, the network's own output rectangle: x, y, w x h of an img_w x img_h window image). Taken from 0,0 only (the present's crop starts there), clamped to the
// image: *cw x *ch. 0: nothing to copy
static inline int fgr_snap_rect(uint32_t img_w, uint32_t img_h, int x, int y, int w, int h, uint32_t *cw, uint32_t *ch) {
    if (x || y || w <= 0 || h <= 0 || !img_w || !img_h) { *cw = *ch = 0; return 0; }
    *cw = (uint32_t)w < img_w ? (uint32_t)w : img_w; *ch = (uint32_t)h < img_h ? (uint32_t)h : img_h;
    return 1;
}

// The UI layer per pixel from the post-UI picture F and the pre-UI snapshot P of one game frame (fgui/uidiff.comp, opaque mode), on the stored bits: F's RGB equal to P's,
// the layer is (0, 0, 0, 1) (the picture shows through); else (F's RGB, 0) (opaque UI). Under the composite out = L.rgb + G.rgb * L.a (in linear light) that gives F where
// the mask is set and the generated picture G elsewhere, so at G = P the frame comes back as it was. Pixels as 0xAABBGGRR (RGBA8)
static inline uint32_t fgr_ui_layer(uint32_t f, uint32_t p) { return (f & 0xFFFFFFu) == (p & 0xFFFFFFu) ? 0xFF000000u : (f & 0xFFFFFFu); }

// fg_ui_alpha 1: the UI layer's alpha from the window's own alpha (the HUD's coverage). It needs all of: the switch or the profile asks for it (want), the NDSR headers of
// interface 3 or later (abi: their alpha constant, fsr/ndsr_out.h), the SGSR stand-in's RGBA8 store ran for this frame (rgba8), the NDSR route is on (route: fg_ui_src ndsr
// with frame generation under the UI), frame generation is switched on and available (fg) and the UI layer pass is there (pass: frame generation's UI shaders are
// in the build and the pass's pipeline is made; without it nobody reads the alpha). The stand-in writes alpha 0 then, the layer pass reads the coverage there; one answer per frame,
// decided at the stand-in and kept with the frame's snapshot. Any of them missing: alpha 1 and the opaque layer, as without the key
static inline int fgr_ui_alpha(int want, int abi, int rgba8, int route, int fg, int pass) { return want == 1 && abi >= 3 && rgba8 && route && fg && pass; }
