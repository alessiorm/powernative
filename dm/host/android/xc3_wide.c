// SPDX-License-Identifier: GPL-3.0-or-later
// Xenoblade Chronicles 3 - Nintendo Switch 2 Edition, main v786432 / 3.0.0 (build ID d93b70bcb9347c11c815f29b6f18bda0): 3D cameras and centered 2D layout viewports that follow the picture's shape.
//
// The game draws a 16:9 frame whatever the screen; Game settings > Aspect ratio / Screen shape fit that frame into DM_VK_PICTURE_ASPECT=<w>:<h> (vka_present.c). See wide_shape.h.
// Gate frame (entry.S dm_gate): x0..x30 at r[0..30], q0..q31 at r[32 + 2 * n]; a write to a register takes effect when the gate returns.
//
// Ten site kinds across 17 observation gates use OBS_XC3_WIDE (site kind in parameter bits 5 up):
//   kind 0  ml::ScnRenderCam::update (main+0xfccfb4, ldr s31,[x19]): s4 holds freshly computed aspect = w / h, s6 holds freshly computed fovy in radians (from fw::Camera +0x1f8).
//           Wider than 16:9 (Hor+): s4 becomes A; vertical FOV stays. Narrower (Vert+): s4 becomes A and s6 becomes 2 * ws_vertplus_half(tan(s6 / 2), A), keeping horizontal reach.
//           Everything downstream in the 3D renderer (gProj, gInvProj, gViewProj, gScreenToViewPos, gViewFovTan, frustum culling 0xfcb6c0) derives from s4 and s6.
//   kind 1  Secondary render camera snapshot (main+0xfdaf18, str s0,[x0,#0x3cc]): s8 holds aspect (already stored at [x0,#0x3c8]) and s0 holds fovy in radians.
//   kind 2/3  ml::ScnObjCam setup (main+0x127a780 / main+0x127a7a8): hardcoded 16:9 aspect in w8 -> A, and fovy_rad in s0 -> Vert+ when narrower.
//   kind 4/5  ml::LayoutRenderer SetViewport sites (five `stp s0,s1,[sp,#0x10]` before `bl #0xfbbaa0`, which calls SetViewport and SetScissor with x0 = sp+8 = {x, y, w, h}):
//             keeps the 1920x1080 2D UI layer centered in the middle 16:9 of the screen target. [x19,#0x784] is the pass slot set by ml::LayoutRenderer::begin (main+0x1174e20):
//             slot 0 is the final display framebuffer pass (main+0x1149960, no depth) and slot 1 is the scene colour+depth framebuffer pass (main+0x11498b0), both full-screen targets
//             indexing scr_w/scr_h at +0x7b8/+0x7c4; slots > 1 and offscreen UI render targets ([x19,#0x438] != 0) are untouched. Leaving fw::Camera at 16:9 means world-to-screen
//             markers projected by fw::Camera into the 16:9 UI canvas map back through the squeezed viewport to the exact 3D world positions.
//   kind 6/7/8/9  ml::LayoutRenderer::bindTarget (main+0x1175060..0x1175100) and bindMainTarget (main+0x1175b60) -> SetViewport (main+0xfbbabc): keeps the centered 16:9 viewport
//             when SetRenderTargets resets viewport/scissor on a screen target (offscreen UI targets where [x0,#0x438] != 0 and MRT-only binds are untouched).
//
// The picture shape is read once at start (restart to change it, as the launcher does). Not set, invalid, or within 0.02 of 16:9: the game stays as it made it.
#include "wide_shape.h"

#define XC3_MAIN_300 "d93b70bcb9347c11c815f29b6f18bda0"
#define K169 WS_K169
enum { R_Q0 = 32, SNAP_ASPECT = 0x3c8, LR_OFF_RT = 0x438, LR_MRT = 0x540, LR_SUBRT = 0x784, LR_SCR_W = 0x7b8, LR_SCR_H = 0x7c4, LR_MRT_ONLY = 0xc28 };

static ws_cfg_t g_cfg = WS_CFG_INIT;
static _Atomic unsigned g_scn_logged, g_vp_logged, g_bind_logged;
static _Thread_local int t_ui_bind;

static double aspect(void) { return ws_aspect(&g_cfg, XC3_MAIN_300, "xc3"); }
static inline float *sreg(uint64_t *r, int n) { return (float *)(void *)&r[R_Q0 + 2 * n]; }

static float vertplus_rad(float fovy_rad, double a) {
    return (float)(2.0 * ws_vertplus_half((float)tan((double)fovy_rad * 0.5), a));
}

// Kind 0: ml::ScnRenderCam::update (main+0xfccfb4) — s4 = aspect, s6 = fovy (radians)
static void scn_cam(uint64_t *r) {
    double a = aspect();
    if (!a) return;
    float *s4 = sreg(r, 4), *s6 = sreg(r, 6);
    float asp = *s4, fov = *s6;
    if (!ws_close_to(asp, K169, 0.01) || !(fov > 0.01f && fov < 3.0f)) return;
    float nfov = a < K169 ? vertplus_rad(fov, a) : fov;
    if (atomic_fetch_add_explicit(&g_scn_logged, 1, memory_order_relaxed) == 0)
        LOG("xc3 wide: ScnRenderCam aspect %.4f -> %.4f, fovy %.2f -> %.2f deg (%s)",
            asp, a, fov * 57.29578, nfov * 57.29578, a > K169 ? "Hor+" : "Vert+");
    *s4 = (float)a;
    *s6 = nfov;
}

// Kind 1: secondary render camera snapshot (main+0xfdaf18) — s8 = aspect (already at [x0+0x3c8]), s0 = fovy (radians)
static void snap_cam(uint64_t *r) {
    double a = aspect();
    if (!a) return;
    float *s8 = sreg(r, 8), *s0 = sreg(r, 0);
    float asp = *s8, fov = *s0;
    if (!ws_close_to(asp, K169, 0.01) || !(fov > 0.01f && fov < 3.0f)) return;
    *s8 = (float)a;
    uint64_t dst = r[0];
    if (dst && !(dst & 3)) ws_wrf(dst + SNAP_ASPECT, (float)a);
    if (a < K169) *s0 = vertplus_rad(fov, a);
}

// Kind 2: ml::ScnObjCam hardcoded 16:9 aspect store (str w8, [sp, #0x28])
static void obj_aspect(uint64_t *r) {
    double a = aspect();
    if (!a) return;
    if ((uint32_t)r[8] == 0x3fe38e39u) r[8] = ws_bits((float)a);
}

// Kind 3: ml::ScnObjCam Vert+ fovy_rad store (str s0, [sp, #0x24])
static void obj_fovy(uint64_t *r) {
    double a = aspect();
    if (!(a > 0 && a < K169)) return;
    float *s0 = sreg(r, 0);
    float fov = *s0;
    if (!(fov > 0.01f && fov < 3.0f)) return;
    *s0 = vertplus_rad(fov, a);
}

// Round the origin once, before the squeezed extent loses its fractional part.
// A target bind is a full-screen layout with zero offset.
static float ui_origin(float screen, float offset, float q) {
    return floorf(screen * (1.0f - q) * 0.5f + offset * q + 0.5f);
}

// Kinds 4 & 5: ml::LayoutRenderer SetViewport (stp s0, s1, [sp, #0x10] before bl #0xfbbaa0; x0 = sp+8 = {x, y, w, h})
static void ui_viewport(uint64_t *r, int has_lr) {
    double a = aspect();
    uint64_t vp = r[0];
    if (!a || !vp || (vp & 3)) return;
    float *s0 = sreg(r, 0), *s1 = sreg(r, 1);
    float vw = *s0, vh = *s1;
    if (!(vw > 0.0f && vh > 0.0f)) return;
    float sw = vw, sh = vh;
    if (has_lr) {
        uint64_t lr = r[19];
        if (!lr || (lr & 3)) return;
        uint64_t off_rt = 0;
        memcpy(&off_rt, (const void *)(uintptr_t)(lr + LR_OFF_RT), 8);
        if (off_rt) return;
        uint8_t sub = *(const uint8_t *)(uintptr_t)(lr + LR_SUBRT);
        if (sub > 1) return;
        sw = ws_rdf(lr + LR_SCR_W + 4u * sub);
        sh = ws_rdf(lr + LR_SCR_H + 4u * sub);
        if (!(sw >= 1279.0f && sh >= 719.0f) || !ws_close_to((double)sw / sh, K169, 0.01)) return;
    } else {
        if (!(vw >= 1279.0f && vh >= 719.0f) || !ws_close_to((double)vw / vh, K169, 0.01)) return;
    }
    float vx = ws_rdf(vp), vy = ws_rdf(vp + 4);
    float q = ws_squeeze(a);
    if (a > K169) {
        float nx = ui_origin(sw, vx, q);
        float nw = floorf(vw * q + 0.5f);
        ws_wrf(vp, nx);
        *s0 = nw;
        if (atomic_fetch_add_explicit(&g_vp_logged, 1, memory_order_relaxed) == 0)
            LOG("xc3 wide: 2D UI viewport (%.0f,%.0f %.0fx%.0f) -> (%.0f,%.0f %.0fx%.0f) centered in middle 16:9",
                vx, vy, vw, vh, nx, vy, nw, vh);
    } else {
        float ny = ui_origin(sh, vy, q);
        float nh = floorf(vh * q + 0.5f);
        ws_wrf(vp + 4, ny);
        *s1 = nh;
        if (atomic_fetch_add_explicit(&g_vp_logged, 1, memory_order_relaxed) == 0)
            LOG("xc3 wide: 2D UI viewport (%.0f,%.0f %.0fx%.0f) -> (%.0f,%.0f %.0fx%.0f) centered in middle 16:9",
                vx, vy, vw, vh, vx, ny, vw, nh);
    }
}

// Kind 6: ml::LayoutRenderer::bindTarget entry (main+0x1175060, x0 = LayoutRenderer).
// bindTarget (0x1175050..0x117510c) never reads LR_OFF_RT (+0x438): unless LR_MRT != 0 && LR_MRT_ONLY == 1 it always binds the main screen target [x19,#0x530]
// (and caller 0x1174fd0 calls bl 0x1175050 at 0x1174fe8 to restore [x19,#0x530] before clearing LR_OFF_RT at 0x1175000). Offscreen targets are bound directly at
// 0x1175110..0x117519c without calling bindTarget, so LR_OFF_RT must not suppress centering here.
static void ui_bind_in(uint64_t *r) {
    if (!aspect()) return;
    uint64_t lr = r[0];
    if (!lr || (lr & 3)) return;
    uint64_t mrt = 0;
    memcpy(&mrt, (void *)(uintptr_t)(lr + LR_MRT), 8);
    uint8_t mrt_only = *(const uint8_t *)(uintptr_t)(lr + LR_MRT_ONLY);
    t_ui_bind = (!mrt || mrt_only != 1) ? 1 : 0;
}

// Kind 9: ml::LayoutRenderer::bindMainTarget tail-call (main+0x1175b60, x0 = LayoutRenderer).
// Selects [x0,#0x530] when LR_OFF_RT == 0 or LR_OFF_RT otherwise (`csel x0, x10, x9, eq` at 0x1175b70); explicitly clears t_ui_bind when LR_OFF_RT != 0.
static void ui_bind_tail(uint64_t *r) {
    if (!aspect()) return;
    uint64_t lr = r[0];
    if (!lr || (lr & 3)) return;
    uint64_t off_rt = 0;
    memcpy(&off_rt, (void *)(uintptr_t)(lr + LR_OFF_RT), 8);
    t_ui_bind = off_rt ? 0 : 2;   // one-shot on screen target; explicitly clear for offscreen target
}

// Kind 8: SetViewport (main+0xfbbabc, ldp s0, s1, [x0]): squeezes {x, y, w, h} at [x0] when called from LayoutRenderer target bind
static void set_vp_in_bind(uint64_t *r) {
    int mode = t_ui_bind;
    if (!mode) return;
    if (mode == 2) t_ui_bind = 0;
    double a = aspect();
    uint64_t vp = r[0];
    if (!a || !vp || (vp & 3)) return;
    float vx = ws_rdf(vp), vy = ws_rdf(vp + 4), vw = ws_rdf(vp + 8), vh = ws_rdf(vp + 12);
    if (vx != 0.0f || vy != 0.0f || !(vw >= 1279.0f && vh >= 719.0f) || !ws_close_to((double)vw / vh, K169, 0.01)) return;
    float q = ws_squeeze(a);
    if (a > K169) {
        float nw = floorf(vw * q + 0.5f);
        float nx = ui_origin(vw, 0.0f, q);
        ws_wrf(vp, nx);
        ws_wrf(vp + 8, nw);
        if (atomic_fetch_add_explicit(&g_bind_logged, 1, memory_order_relaxed) == 0)
            LOG("xc3 wide: bindTarget UI viewport (%.0fx%.0f) -> (%.0f,0 %.0fx%.0f) centered in middle 16:9", vw, vh, nx, nw, vh);
    } else {
        float nh = floorf(vh * q + 0.5f);
        float ny = ui_origin(vh, 0.0f, q);
        ws_wrf(vp + 4, ny);
        ws_wrf(vp + 12, nh);
        if (atomic_fetch_add_explicit(&g_bind_logged, 1, memory_order_relaxed) == 0)
            LOG("xc3 wide: bindTarget UI viewport (%.0fx%.0f) -> (0,%.0f %.0fx%.0f) centered in middle 16:9", vw, vh, ny, vw, nh);
    }
}

static void xc3_wide_gate(uint64_t *r, int param) {
    if (param < 0) return;
    switch (param >> 5) {
    case 0: scn_cam(r); break;
    case 1: snap_cam(r); break;
    case 2: obj_aspect(r); break;
    case 3: obj_fovy(r); break;
    case 4: ui_viewport(r, 1); break;
    case 5: ui_viewport(r, 0); break;
    case 6: ui_bind_in(r); break;
    case 7: t_ui_bind = 0; break;
    case 8: set_vp_in_bind(r); break;
    case 9: ui_bind_tail(r); break;
    }
}

__attribute__((constructor)) static void xc3_wide_attach(void) { gate_obs_set(OBS_XC3_WIDE, xc3_wide_gate); }
