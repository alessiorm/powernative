// SPDX-License-Identifier: GPL-3.0-or-later
// Xenoblade Chronicles 2 - Nintendo Switch 2 Edition, main v1114112 (build ID 8bef68ed1eebc24bf7278040e63b83f6): 3D scene camera and centered 2D layout viewports that follow the picture's shape.
//
// The game draws a 16:9 frame whatever the screen; Game settings > Aspect ratio / Screen shape fit that frame into DM_VK_PICTURE_ASPECT=<w>:<h> (vka_present.c). See wide_shape.h.
// Gate frame (entry.S dm_gate): x0..x30 at r[0..30], q0..q31 at r[32 + 2 * n]; a write to a register takes effect when the gate returns.
//
// Four site kinds across 7 observation gates use OBS_XC2_WIDE (site kind in parameter bits 5 up):
//   kind 0  ml::ScnRenderCam::update (main+0x7b8fec, str s0,[x19,#0x600]): s0 holds freshly computed aspect = w / h right before storing it to [x19,#0x600].
//           When aspect is 16:9 (within 0.01), s0 becomes A (Hor+ when wider, aspect part of Vert+ when narrower).
//   kind 1  ml::ScnRenderCam::update (main+0x7b94c0, str s0,[x19,#0x604]): s0 holds freshly computed fovy_rad = [fw::Camera + 0x1f8] * pi/180 right before storing to [x19,#0x604].
//           When A < 16:9 (Vert+), s0 becomes 2 * ws_vertplus_half(tan(s0 / 2), A), keeping horizontal reach — only if kind 0 just adjusted this same camera (x19) from 16:9 to A
//           (tracked in thread-local t_fov_cam, always cleared on ineligible cameras and consumed by kind 1, so non-16:9 cameras — including square 1.0 cameras under a 1:1 picture —
//           keep their original FOV too).
//           Everything downstream in the 3D renderer (gProj, gInvProj, gViewProj, gScreenToViewPos, gViewFovTan) reads [x19,#0x600] and [x19,#0x604].
//   kind 2  ml::LayoutRenderer SetViewport #1-#3 (main+0x924de4, 0x924e60, 0x924eec; stp s0,s1,[sp,#0x10] before bl #0x8eb180, x0 = sp+8 = {x, y, w, h}, w = s0, h = s1):
//           centers 16:9 screen targets (>= 1279x719) in the middle 16:9 of the picture so 2D UI keeps 1:1 proportions and 3D-to-HUD markers projected by the unchanged 16:9 fw::Camera align.
//   kind 3  ml::LayoutRenderer SetViewport #4-#5 (main+0x925104, 0x9251ec; stp s1,s2,[sp,#0x10] before bl #0x8eb180, x0 = sp+8 = {x, y, w, h}, w = s1, h = s2):
//           same centered 16:9 viewport adjustment for the (s1, s2) register layout.
//
// The picture shape is read once at start (restart to change it, as the launcher does). Not set, invalid, or within 0.02 of 16:9: the game stays as it made it.
#include "wide_shape.h"

#define XC2_MAIN_NSW2 "8bef68ed1eebc24bf7278040e63b83f6"
#define K169 WS_K169
enum { R_Q0 = 32 };

static ws_cfg_t g_cfg = WS_CFG_INIT;
static _Atomic unsigned g_asp_logged, g_fov_logged, g_vp_logged;
static _Thread_local uint64_t t_fov_cam;   // x19 of the camera scn_aspect() just widened/narrowed; always cleared on non-16:9 cameras and consumed by scn_fovy()

static double aspect(void) { return ws_aspect(&g_cfg, XC2_MAIN_NSW2, "xc2"); }
static inline float *sreg(uint64_t *r, int n) { return (float *)(void *)&r[R_Q0 + 2 * n]; }

static float vertplus_rad(float fovy_rad, double a) {
    return (float)(2.0 * ws_vertplus_half((float)tan((double)fovy_rad * 0.5), a));
}

// Kind 0: ml::ScnRenderCam::update (main+0x7b8fec) — s0 = aspect = w / h (about to be stored to [x19,#0x600])
static void scn_aspect(uint64_t *r) {
    double a = aspect();
    uint64_t cam = r[19];
    t_fov_cam = 0;
    if (!a) return;
    float *s0 = sreg(r, 0);
    float asp = *s0;
    if (!ws_close_to(asp, K169, 0.01)) return;
    if (atomic_fetch_add_explicit(&g_asp_logged, 1, memory_order_relaxed) == 0)
        LOG("xc2 wide: ScnRenderCam aspect %.4f -> %.4f (%s)", asp, a, a > K169 ? "Hor+" : "Vert+");
    *s0 = (float)a;
    t_fov_cam = cam;
}

// Kind 1: ml::ScnRenderCam::update (main+0x7b94c0) — s0 = fovy_rad (about to be stored to [x19,#0x604])
static void scn_fovy(uint64_t *r) {
    uint64_t cam = r[19];
    int ok = cam && cam == t_fov_cam;
    t_fov_cam = 0;
    double a = aspect();
    if (!ok || !(a > 0 && a < K169)) return;
    float *s0 = sreg(r, 0);
    float fov = *s0;
    if (!(fov > 0.01f && fov < 3.0f)) return;
    float nfov = vertplus_rad(fov, a);
    if (atomic_fetch_add_explicit(&g_fov_logged, 1, memory_order_relaxed) == 0)
        LOG("xc2 wide: ScnRenderCam fovy %.2f -> %.2f deg (Vert+)", fov * 57.29578, nfov * 57.29578);
    *s0 = nfov;
}

// Kinds 2 & 3: ml::LayoutRenderer SetViewport before bl #0x8eb180 (x0 = sp+8 = {x, y, w, h})
static void ui_viewport(uint64_t *r, int w_reg, int h_reg) {
    double a = aspect();
    uint64_t vp = r[0];
    if (!a || !vp || (vp & 3)) return;
    float *sw_r = sreg(r, w_reg), *sh_r = sreg(r, h_reg);
    float vw = *sw_r, vh = *sh_r;
    if (!(vw >= 1279.0f && vh >= 719.0f) || !ws_close_to((double)vw / vh, K169, 0.01)) return;
    float vx = ws_rdf(vp), vy = ws_rdf(vp + 4);
    float q = ws_squeeze(a);
    if (a > K169) {
        float margin = vw * (1.0f - q) * 0.5f;
        float nx = floorf(margin + vx * q + 0.5f);
        float nw = floorf(vw * q + 0.5f);
        ws_wrf(vp, nx);
        *sw_r = nw;
        if (atomic_fetch_add_explicit(&g_vp_logged, 1, memory_order_relaxed) == 0)
            LOG("xc2 wide: 2D UI viewport (%.0f,%.0f %.0fx%.0f) -> (%.0f,%.0f %.0fx%.0f) centered in middle 16:9",
                vx, vy, vw, vh, nx, vy, nw, vh);
    } else {
        float margin = vh * (1.0f - q) * 0.5f;
        float ny = floorf(margin + vy * q + 0.5f);
        float nh = floorf(vh * q + 0.5f);
        ws_wrf(vp + 4, ny);
        *sh_r = nh;
        if (atomic_fetch_add_explicit(&g_vp_logged, 1, memory_order_relaxed) == 0)
            LOG("xc2 wide: 2D UI viewport (%.0f,%.0f %.0fx%.0f) -> (%.0f,%.0f %.0fx%.0f) centered in middle 16:9",
                vx, vy, vw, vh, vx, ny, vw, nh);
    }
}

static void xc2_wide_gate(uint64_t *r, int param) {
    if (param < 0) return;
    switch (param >> 5) {
    case 0: scn_aspect(r); break;
    case 1: scn_fovy(r); break;
    case 2: ui_viewport(r, 0, 1); break;
    case 3: ui_viewport(r, 1, 2); break;
    }
}

__attribute__((constructor)) static void xc2_wide_attach(void) { gate_obs_set(OBS_XC2_WIDE, xc2_wide_gate); }
