// Xenoblade Chronicles 3 - Nintendo Switch 2 Edition camera and 2D layout viewport callback (android/xc3_wide.c): opt-in and build gates, Hor+ / Vert+ on
// ml::ScnRenderCam::update, secondary camera snapshot and ml::ScnObjCam, centered 2D UI viewports on both screen-target pass slots (sub 0 display FB, sub 1 scene
// color+depth FB) while skipping offscreen UI targets (LR_OFF_RT != 0) and sub > 1, and bindTarget / bindMainTarget -> SetViewport centering. Every case runs in its own process.
#include "../android/xc3_wide.c"
#include <assert.h>
#include <sys/wait.h>
#include <unistd.h>

static module_t test_modules[1];
module_t *g_mod = test_modules;
int g_nmod;
static void (*callbacks[OBS_MAX])(uint64_t *, int);
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) { assert(id > 0 && id < OBS_MAX); callbacks[id] = fn; }

static void setup(int which, double *A, int *on) {   // 0 unset, 1 16:9, 2 other build, 3 21:9, 4 42:19, 5 4:3, 6 1:1, 7 19.5:9
    g_nmod = 1;
    strcpy(g_mod[0].name, "main");
    strcpy(g_mod[0].build_id, which == 2 ? "0000" : XC3_MAIN_300);
    if (which == 0) unsetenv("DM_VK_PICTURE_ASPECT");
    else setenv("DM_VK_PICTURE_ASPECT",
                which == 1 ? "16:9" : which == 4 ? "42:19" : which == 5 ? "4:3" : which == 6 ? "1:1" : which == 7 ? "13:6" : "21:9", 1);
    *A = which == 4 ? 42.0 / 19 : which == 5 ? 4.0 / 3 : which == 6 ? 1.0 : which == 7 ? 13.0 / 6 : 21.0 / 9;
    *on = which >= 3;
}

static void cam_case(int which) {
    double A; int on;
    setup(which, &A, &on);
    uint64_t r[100];
    const float fovy = (float)(40.0 * M_PI / 180.0);
    const float exp_fov = (on && A < K169) ? vertplus_rad(fovy, A) : fovy;

    // Kind 0: ml::ScnRenderCam::update (s4 = aspect, s6 = fovy_rad)
    memset(r, 0, sizeof r);
    *sreg(r, 4) = (float)K169; *sreg(r, 6) = fovy;
    callbacks[OBS_XC3_WIDE](r, 0 << 5);
    assert(fabs(*sreg(r, 4) - (on ? (float)A : (float)K169)) < 1e-5);
    assert(fabs(*sreg(r, 6) - exp_fov) < 1e-5);
    if (on && A < K169) assert(fabs(tan(*sreg(r, 6) * 0.5) * A - tan(fovy * 0.5) * K169) < 1e-4);

    // Kind 0: non-16:9 aspect or invalid fovy untouched
    memset(r, 0, sizeof r);
    *sreg(r, 4) = 1.0f; *sreg(r, 6) = fovy;
    callbacks[OBS_XC3_WIDE](r, 0 << 5);
    assert(*sreg(r, 4) == 1.0f && *sreg(r, 6) == fovy);
    memset(r, 0, sizeof r);
    *sreg(r, 4) = (float)K169; *sreg(r, 6) = 0.0f;
    callbacks[OBS_XC3_WIDE](r, 0 << 5);
    assert(*sreg(r, 4) == (float)K169 && *sreg(r, 6) == 0.0f);

    // Kind 1: secondary camera snapshot (s8 = aspect, s0 = fovy_rad, [x0 + SNAP_ASPECT] = aspect)
    _Alignas(16) unsigned char snap[0x400];
    memset(snap, 0, sizeof snap);
    ws_wrf((uintptr_t)snap + SNAP_ASPECT, (float)K169);
    memset(r, 0, sizeof r);
    r[0] = (uintptr_t)snap; *sreg(r, 8) = (float)K169; *sreg(r, 0) = fovy;
    callbacks[OBS_XC3_WIDE](r, 1 << 5);
    assert(fabs(*sreg(r, 8) - (on ? (float)A : (float)K169)) < 1e-5);
    assert(fabs(ws_rdf((uintptr_t)snap + SNAP_ASPECT) - (on ? (float)A : (float)K169)) < 1e-5);
    assert(fabs(*sreg(r, 0) - exp_fov) < 1e-5);
    // null / unaligned snapshot pointer still updates registers safely
    memset(r, 0, sizeof r); r[0] = 1; *sreg(r, 8) = (float)K169; *sreg(r, 0) = fovy;
    callbacks[OBS_XC3_WIDE](r, 1 << 5);
    assert(fabs(*sreg(r, 8) - (on ? (float)A : (float)K169)) < 1e-5);

    // Kind 2 & 3: ml::ScnObjCam hardcoded 16:9 aspect (w8) and Vert+ fovy (s0)
    memset(r, 0, sizeof r); r[8] = 0x3fe38e39u;
    callbacks[OBS_XC3_WIDE](r, 2 << 5);
    assert((uint32_t)r[8] == (on ? ws_bits((float)A) : 0x3fe38e39u));
    memset(r, 0, sizeof r); r[8] = ws_bits(1.0f);
    callbacks[OBS_XC3_WIDE](r, 2 << 5);
    assert((uint32_t)r[8] == ws_bits(1.0f));
    memset(r, 0, sizeof r); *sreg(r, 0) = fovy;
    callbacks[OBS_XC3_WIDE](r, 3 << 5);
    assert(fabs(*sreg(r, 0) - exp_fov) < 1e-5);
}

static void ui_case(int which) {
    double A; int on;
    setup(which, &A, &on);
    _Alignas(16) unsigned char lr[0xd00];
    float vp[4];
    uint64_t r[100];
    const float q = on ? ws_squeeze(A) : 1.0f;

    // Rounding the extent before computing the margin used to shift these binds by one pixel.
    if (which == 3 || which == 6 || which == 7) {
        float w = which == 3 ? 2304 : which == 6 ? 2880 : 1920;
        float h = w * 9 / 16;
        float layout[4] = {0, 0, w, h}, bound[4] = {0, 0, w, h};
        memset(r, 0, sizeof r);
        r[0] = (uintptr_t)layout;
        *sreg(r, 0) = w; *sreg(r, 1) = h;
        callbacks[OBS_XC3_WIDE](r, 5 << 5);
        layout[2] = *sreg(r, 0); layout[3] = *sreg(r, 1);
        memset(lr, 0, sizeof lr);
        r[0] = (uintptr_t)lr;
        callbacks[OBS_XC3_WIDE](r, 9 << 5);
        r[0] = (uintptr_t)bound;
        callbacks[OBS_XC3_WIDE](r, 8 << 5);
        int axis = which == 6;
        assert(layout[axis] == (which == 3 ? 274 : which == 6 ? 354 : 172));
        for (int i = 0; i < 4; i++) assert(layout[i] == bound[i]);
    }

    // Kind 4: both screen-target pass slots (sub 0 display FB 2560x1440, sub 1 scene color+depth FB 1920x1080), full and sub-viewport
    const float sizes[2][2] = {{2560.0f, 1440.0f}, {1920.0f, 1080.0f}};
    for (int sub = 0; sub <= 1; sub++) {
        memset(lr, 0, sizeof lr);
        lr[LR_SUBRT] = (uint8_t)sub;
        ws_wrf((uintptr_t)lr + LR_SCR_W + 4u * (unsigned)sub, sizes[sub][0]);
        ws_wrf((uintptr_t)lr + LR_SCR_H + 4u * (unsigned)sub, sizes[sub][1]);
        const float sw = sizes[sub][0], sh = sizes[sub][1];
        const float rects[2][4] = {{0.0f, 0.0f, sw, sh}, {100.0f, 50.0f, 640.0f, 360.0f}};
        for (int k = 0; k < 2; k++) {
            memcpy(vp, rects[k], sizeof vp);
            memset(r, 0, sizeof r);
            r[0] = (uintptr_t)vp; r[19] = (uintptr_t)lr;
            *sreg(r, 0) = rects[k][2]; *sreg(r, 1) = rects[k][3];
            callbacks[OBS_XC3_WIDE](r, 4 << 5);
            if (!on) {
                assert(vp[0] == rects[k][0] && vp[1] == rects[k][1] && *sreg(r, 0) == rects[k][2] && *sreg(r, 1) == rects[k][3]);
            } else if (A > K169) {
                float exp_x = floorf(sw * (1.0f - q) * 0.5f + rects[k][0] * q + 0.5f);
                float exp_w = floorf(rects[k][2] * q + 0.5f);
                assert(vp[0] == exp_x && vp[1] == rects[k][1] && *sreg(r, 0) == exp_w && *sreg(r, 1) == rects[k][3]);
            } else {
                float exp_y = floorf(sh * (1.0f - q) * 0.5f + rects[k][1] * q + 0.5f);
                float exp_h = floorf(rects[k][3] * q + 0.5f);
                assert(vp[0] == rects[k][0] && vp[1] == exp_y && *sreg(r, 0) == rects[k][2] && *sreg(r, 1) == exp_h);
            }
        }
        // Offscreen UI render target bound (LR_OFF_RT != 0): untouched on both sub 0 and sub 1
        uint64_t off_rt = 0x10000;
        memcpy(lr + LR_OFF_RT, &off_rt, 8);
        vp[0] = 0.0f; vp[1] = 0.0f; vp[2] = sw; vp[3] = sh;
        memset(r, 0, sizeof r); r[0] = (uintptr_t)vp; r[19] = (uintptr_t)lr;
        *sreg(r, 0) = sw; *sreg(r, 1) = sh;
        callbacks[OBS_XC3_WIDE](r, 4 << 5);
        assert(vp[0] == 0.0f && vp[1] == 0.0f && *sreg(r, 0) == sw && *sreg(r, 1) == sh);
    }

    // Kind 4: slot > 1 untouched
    memset(lr, 0, sizeof lr);
    lr[LR_SUBRT] = 2;
    ws_wrf((uintptr_t)lr + LR_SCR_W + 8u, 1920.0f);
    ws_wrf((uintptr_t)lr + LR_SCR_H + 8u, 1080.0f);
    vp[0] = 0.0f; vp[1] = 0.0f;
    memset(r, 0, sizeof r); r[0] = (uintptr_t)vp; r[19] = (uintptr_t)lr;
    *sreg(r, 0) = 1920.0f; *sreg(r, 1) = 1080.0f;
    callbacks[OBS_XC3_WIDE](r, 4 << 5);
    assert(vp[0] == 0.0f && vp[1] == 0.0f && *sreg(r, 0) == 1920.0f && *sreg(r, 1) == 1080.0f);

    // Kind 5: has_lr = 0 centers 16:9 >= 1280x720 and leaves small / non-16:9 viewports untouched
    vp[0] = 0.0f; vp[1] = 0.0f;
    memset(r, 0, sizeof r); r[0] = (uintptr_t)vp; *sreg(r, 0) = 1920.0f; *sreg(r, 1) = 1080.0f;
    callbacks[OBS_XC3_WIDE](r, 5 << 5);
    if (!on) assert(vp[0] == 0.0f && vp[1] == 0.0f && *sreg(r, 0) == 1920.0f && *sreg(r, 1) == 1080.0f);
    else if (A > K169) assert(vp[0] > 0.0f && *sreg(r, 0) < 1920.0f && vp[1] == 0.0f && *sreg(r, 1) == 1080.0f);
    else assert(vp[1] > 0.0f && *sreg(r, 1) < 1080.0f && vp[0] == 0.0f && *sreg(r, 0) == 1920.0f);

    vp[0] = 0.0f; vp[1] = 0.0f;
    memset(r, 0, sizeof r); r[0] = (uintptr_t)vp; *sreg(r, 0) = 512.0f; *sreg(r, 1) = 512.0f;
    callbacks[OBS_XC3_WIDE](r, 5 << 5);
    assert(vp[0] == 0.0f && vp[1] == 0.0f && *sreg(r, 0) == 512.0f && *sreg(r, 1) == 512.0f);

    // Kinds 6/7/8: bindTarget entry -> SetViewport centers, exit clears; MRT-only bind does not center
    memset(lr, 0, sizeof lr);
    memset(r, 0, sizeof r); r[0] = (uintptr_t)lr;
    callbacks[OBS_XC3_WIDE](r, 6 << 5);
    vp[0] = 0.0f; vp[1] = 0.0f; vp[2] = 2560.0f; vp[3] = 1440.0f;
    memset(r, 0, sizeof r); r[0] = (uintptr_t)vp;
    callbacks[OBS_XC3_WIDE](r, 8 << 5);
    if (!on) assert(vp[0] == 0.0f && vp[1] == 0.0f && vp[2] == 2560.0f && vp[3] == 1440.0f);
    else if (A > K169) {
        float nw = floorf(2560.0f * q + 0.5f), nx = floorf(1280.0f * (1.0f - q) + 0.5f);
        assert(vp[0] == nx && vp[1] == 0.0f && vp[2] == nw && vp[3] == 1440.0f);
    } else {
        float nh = floorf(1440.0f * q + 0.5f), ny = floorf(720.0f * (1.0f - q) + 0.5f);
        assert(vp[0] == 0.0f && vp[1] == ny && vp[2] == 2560.0f && vp[3] == nh);
    }
    callbacks[OBS_XC3_WIDE](r, 7 << 5);   // exit clears thread-local flag
    vp[0] = 0.0f; vp[1] = 0.0f; vp[2] = 2560.0f; vp[3] = 1440.0f;
    callbacks[OBS_XC3_WIDE](r, 8 << 5);
    assert(vp[0] == 0.0f && vp[1] == 0.0f && vp[2] == 2560.0f && vp[3] == 1440.0f);

    uint64_t mrt = 0x20000;
    memcpy(lr + LR_MRT, &mrt, 8);
    lr[LR_MRT_ONLY] = 1;
    memset(r, 0, sizeof r); r[0] = (uintptr_t)lr;
    callbacks[OBS_XC3_WIDE](r, 6 << 5);
    vp[0] = 0.0f; vp[1] = 0.0f; vp[2] = 2560.0f; vp[3] = 1440.0f;
    memset(r, 0, sizeof r); r[0] = (uintptr_t)vp;
    callbacks[OBS_XC3_WIDE](r, 8 << 5);
    assert(vp[0] == 0.0f && vp[1] == 0.0f && vp[2] == 2560.0f && vp[3] == 1440.0f);

    // Kind 9 -> 8: bindMainTarget tail-call is one-shot when LR_OFF_RT == 0, and skipped when LR_OFF_RT != 0
    memset(lr, 0, sizeof lr);
    memset(r, 0, sizeof r); r[0] = (uintptr_t)lr;
    callbacks[OBS_XC3_WIDE](r, 9 << 5);
    vp[0] = 0.0f; vp[1] = 0.0f; vp[2] = 2560.0f; vp[3] = 1440.0f;
    memset(r, 0, sizeof r); r[0] = (uintptr_t)vp;
    callbacks[OBS_XC3_WIDE](r, 8 << 5);
    if (!on) assert(vp[0] == 0.0f && vp[1] == 0.0f && vp[2] == 2560.0f && vp[3] == 1440.0f);
    else if (A > K169) assert(vp[0] > 0.0f && vp[2] < 2560.0f);
    else assert(vp[1] > 0.0f && vp[3] < 1440.0f);
    // Second call after one-shot consumption must remain untouched
    vp[0] = 0.0f; vp[1] = 0.0f; vp[2] = 2560.0f; vp[3] = 1440.0f;
    callbacks[OBS_XC3_WIDE](r, 8 << 5);
    assert(vp[0] == 0.0f && vp[1] == 0.0f && vp[2] == 2560.0f && vp[3] == 1440.0f);

    uint64_t off_rt = 0x30000;
    memcpy(lr + LR_OFF_RT, &off_rt, 8);
    memset(r, 0, sizeof r); r[0] = (uintptr_t)lr;
    callbacks[OBS_XC3_WIDE](r, 9 << 5);
    vp[0] = 0.0f; vp[1] = 0.0f; vp[2] = 2560.0f; vp[3] = 1440.0f;
    memset(r, 0, sizeof r); r[0] = (uintptr_t)vp;
    callbacks[OBS_XC3_WIDE](r, 8 << 5);
    assert(vp[0] == 0.0f && vp[1] == 0.0f && vp[2] == 2560.0f && vp[3] == 1440.0f);

    // Kind 6 -> 8 with LR_OFF_RT != 0 (0x1174fd0 restores [x19,#0x530] via bindTarget before clearing LR_OFF_RT at 0x1175000): centers
    memset(lr, 0, sizeof lr);
    memcpy(lr + LR_OFF_RT, &off_rt, 8);
    memset(r, 0, sizeof r); r[0] = (uintptr_t)lr;
    callbacks[OBS_XC3_WIDE](r, 6 << 5);
    vp[0] = 0.0f; vp[1] = 0.0f; vp[2] = 1920.0f; vp[3] = 1080.0f;
    memset(r, 0, sizeof r); r[0] = (uintptr_t)vp;
    callbacks[OBS_XC3_WIDE](r, 8 << 5);
    if (!on) assert(vp[0] == 0.0f && vp[1] == 0.0f && vp[2] == 1920.0f && vp[3] == 1080.0f);
    else if (A > K169) assert(vp[0] > 0.0f && vp[2] < 1920.0f && vp[1] == 0.0f && vp[3] == 1080.0f);
    else assert(vp[1] > 0.0f && vp[3] < 1080.0f && vp[0] == 0.0f && vp[2] == 1920.0f);

    // Kind 6 -> 9 -> 8 with LR_OFF_RT != 0: ui_bind_tail explicitly clears any prior t_ui_bind so SetViewport stays untouched
    memset(r, 0, sizeof r); r[0] = (uintptr_t)lr;
    callbacks[OBS_XC3_WIDE](r, 9 << 5);
    vp[0] = 0.0f; vp[1] = 0.0f; vp[2] = 1920.0f; vp[3] = 1080.0f;
    memset(r, 0, sizeof r); r[0] = (uintptr_t)vp;
    callbacks[OBS_XC3_WIDE](r, 8 << 5);
    assert(vp[0] == 0.0f && vp[1] == 0.0f && vp[2] == 1920.0f && vp[3] == 1080.0f);

    // Negative parameter and null pointers ignored
    memset(r, 0, sizeof r);
    callbacks[OBS_XC3_WIDE](r, -1);
    callbacks[OBS_XC3_WIDE](r, 4 << 5);
    callbacks[OBS_XC3_WIDE](r, 6 << 5);
    callbacks[OBS_XC3_WIDE](r, 8 << 5);
    callbacks[OBS_XC3_WIDE](r, 9 << 5);
}

int main(void) {
    for (int i = 0; i < 8; i++) {
        pid_t c = fork(); assert(c >= 0);
        if (!c) { cam_case(i); ui_case(i); _exit(0); }
        int st; assert(waitpid(c, &st, 0) == c);
        if (!WIFEXITED(st) || WEXITSTATUS(st)) { fprintf(stderr, "xc3 wide case %d failed\n", i); return 1; }
    }
    puts("xc3 wide: 8 shape cases (opt-in, build, 21:9, 42:19, 4:3, 1:1, 19.5:9) of cameras, 2D viewports and target binds passed");
    return 0;
}
