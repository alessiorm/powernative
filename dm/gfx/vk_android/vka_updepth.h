// The depth convention FSR 3.1 takes the game's depth in (vka_fsr3.c P_ZFLIP, DM_VK_FSR3_DEPTH). Its shaders are built for reversed Z, so a forward-Z depth is flipped
// (1 - z, fsr/fsr3_zflip.comp) into an R32F image of render size that the passes read instead. Each DLSS call says its convention: NGX's feature flag 8 (DepthInverted)
// set = reversed Z, clear = forward Z (vka_exec.c dlss_eval sets p_dlss_t2t.depth_forward from it, so a zero-initialised record is reversed Z, the behaviour without the
// flip). The flip's pipeline is made at the first call that needs it and its image at the first such call of each size; a reversed-Z call never touches either. A
// forward-Z call whose flip cannot run (no shader header, a pipeline or an image that could not be made) is not upscaled by FSR 3.1: vka_dlss_fsr3 returns 0 and the
// caller's fallback runs. Pure, so dm/host/tests/t_android_updepth.c checks every choice
#pragma once
#include <stdint.h>
#include <string.h>

#define UPD_NGX_DEPTH_INVERTED 8u   // NGX's DLSS feature flag DepthInverted

// flags: the DLSS call's NGX feature flags. 1 = its depth is forward Z (DepthInverted clear)
static inline int upd_forward(uint32_t flags) { return !(flags & UPD_NGX_DEPTH_INVERTED); }

// e: DM_VK_FSR3_DEPTH (NULL or "" = unset, as auto); fwd: the call's depth is forward Z. 1 = flip, 0 = as it is; *bad = 1 for a value that is none of auto, forward and
// reversed (then auto). forward and reversed name the game's depth convention, whatever the call says
static inline int upd_flip(const char *e, int fwd, int *bad) {
    *bad = 0;
    if (!e || !*e || !strcmp(e, "auto")) return !!fwd;
    if (!strcmp(e, "forward")) return 1;
    if (!strcmp(e, "reversed")) return 0;
    *bad = 1;
    return !!fwd;
}

// What a call does with its depth: as it is, flipped, or (a flip that cannot run) not upscaled by FSR 3.1
enum { UPD_ASIS = 0, UPD_FLIP = 1, UPD_NO_SHADER = -1, UPD_NO_PIPELINE = -2, UPD_NO_IMAGE = -3 };
// What failed before, kept between calls: the pipeline for good, the image for its size
typedef struct { int pipe; uint32_t img_fail_w, img_fail_h; int img_failed; } upd_mem;   // pipe: 0 not tried, 1 made, -1 failed
// flip: upd_flip's answer; shader: the flip's SPIR-V is built in (vka_fsr3_zflip_spv.h); w, h: the render size. mkpipe makes the pipeline (1 = made), mkimg makes or keeps
// the image for w x h (1 = there). Neither runs for a call that is not flipped, mkpipe at most once, mkimg not again for a size whose image failed
static inline int upd_plan(upd_mem *m, int flip, int shader, uint32_t w, uint32_t h, int (*mkpipe)(void *), int (*mkimg)(void *, uint32_t, uint32_t), void *ctx) {
    if (!flip) return UPD_ASIS;
    if (!shader) return UPD_NO_SHADER;
    if (!m->pipe) m->pipe = mkpipe(ctx) ? 1 : -1;
    if (m->pipe < 0) return UPD_NO_PIPELINE;
    if (m->img_failed && m->img_fail_w == w && m->img_fail_h == h) return UPD_NO_IMAGE;
    if (!mkimg(ctx, w, h)) { m->img_failed = 1; m->img_fail_w = w; m->img_fail_h = h; return UPD_NO_IMAGE; }
    return UPD_FLIP;
}
