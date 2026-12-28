// Xenoblade Chronicles 2 - Nintendo Switch 2 Edition camera and 2D layout viewport callback (android/xc2_wide.c): opt-in and build gates, Hor+ / Vert+ on
// ml::ScnRenderCam::update (+0x600 aspect, +0x604 fovy_rad), and centered 2D UI viewports on both (s0,s1) and (s1,s2) LayoutRenderer SetViewport sites. Every case runs in its own process.
#include "../android/xc2_wide.c"
#include <assert.h>
#include <sys/wait.h>
#include <unistd.h>

static module_t test_modules[1];
module_t *g_mod = test_modules;
int g_nmod;
static void (*callbacks[OBS_MAX])(uint64_t *, int);
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) { assert(id > 0 && id < OBS_MAX); callbacks[id] = fn; }

static void setup(int which, double *A, int *on) {   // 0 unset, 1 16:9, 2 other build, 3 21:9, 4 42:19, 5 4:3, 6 1:1
    g_nmod = 1;
    strcpy(g_mod[0].name, "main");
    strcpy(g_mod[0].build_id, which == 2 ? "0000" : XC2_MAIN_NSW2);
    if (which == 0) unsetenv("DM_VK_PICTURE_ASPECT");
    else setenv("DM_VK_PICTURE_ASPECT",
                which == 1 ? "16:9" : which == 4 ? "42:19" : which == 5 ? "4:3" : which == 6 ? "1:1" : "21:9", 1);
    *A = which == 4 ? 42.0 / 19 : which == 5 ? 4.0 / 3 : which == 6 ? 1.0 : 21.0 / 9;
    *on = which >= 3;
}

static void cam_case(int which) {
    double A; int on;
    setup(which, &A, &on);
    uint64_t r[100];
    uint8_t cam[0x610];
    memset(cam, 0, sizeof cam);
    const float fovy = (float)(40.0 * M_PI / 180.0);
    const float exp_fov = (on && A < K169) ? vertplus_rad(fovy, A) : fovy;

    // 16:9 camera: kind 0 (aspect store at [x19,#0x600]) followed by kind 1 (fovy_rad store at [x19,#0x604])
    memset(r, 0, sizeof r);
    r[19] = (uintptr_t)cam;
    *sreg(r, 0) = (float)K169;
    callbacks[OBS_XC2_WIDE](r, 0 << 5);
    assert(fabs(*sreg(r, 0) - (on ? (float)A : (float)K169)) < 1e-5);
    ws_wrf((uintptr_t)(cam + 0x600), *sreg(r, 0));   // emulate str s0, [x19, #0x600]

    *sreg(r, 0) = fovy;
    callbacks[OBS_XC2_WIDE](r, 1 << 5);
    assert(fabs(*sreg(r, 0) - exp_fov) < 1e-5);
    if (on && A < K169) assert(fabs(tan(*sreg(r, 0) * 0.5) * A - tan(fovy * 0.5) * K169) < 1e-4);

    // Consecutive square (1.0) camera: both aspect and fovy must stay untouched even when A < 16:9
    memset(cam, 0, sizeof cam);
    memset(r, 0, sizeof r);
    r[19] = (uintptr_t)cam;
    *sreg(r, 0) = 1.0f;
    callbacks[OBS_XC2_WIDE](r, 0 << 5);
    assert(*sreg(r, 0) == 1.0f);
    ws_wrf((uintptr_t)(cam + 0x600), *sreg(r, 0));   // emulate str s0, [x19, #0x600]

    *sreg(r, 0) = fovy;
    callbacks[OBS_XC2_WIDE](r, 1 << 5);
    assert(fabs(*sreg(r, 0) - fovy) < 1e-5);

    // Invalid fovy (on a freshly converted 16:9 camera) and null x19 untouched
    r[19] = (uintptr_t)cam;
    *sreg(r, 0) = (float)K169;
    callbacks[OBS_XC2_WIDE](r, 0 << 5);
    *sreg(r, 0) = 0.0f;
    callbacks[OBS_XC2_WIDE](r, 1 << 5);
    assert(*sreg(r, 0) == 0.0f);
    // Second kind 1 call without a preceding eligible kind 0 (already consumed) stays untouched
    *sreg(r, 0) = fovy;
    callbacks[OBS_XC2_WIDE](r, 1 << 5);
    assert(fabs(*sreg(r, 0) - fovy) < 1e-5);
    r[19] = 0;
    *sreg(r, 0) = fovy;
    callbacks[OBS_XC2_WIDE](r, 1 << 5);
    assert(fabs(*sreg(r, 0) - fovy) < 1e-5);
}

static void ui_case(int which) {
    double A; int on;
    setup(which, &A, &on);
    float vp[4];
    uint64_t r[100];
    const float q = on ? ws_squeeze(A) : 1.0f;

    // Kind 2 (s0,s1) and kind 3 (s1,s2)
    for (int kind = 2; kind <= 3; kind++) {
        int wr = kind == 2 ? 0 : 1, hr = kind == 2 ? 1 : 2;
        vp[0] = 0.0f; vp[1] = 0.0f; vp[2] = 2560.0f; vp[3] = 1440.0f;
        memset(r, 0, sizeof r);
        r[0] = (uintptr_t)vp; *sreg(r, wr) = 2560.0f; *sreg(r, hr) = 1440.0f;
        callbacks[OBS_XC2_WIDE](r, kind << 5);
        if (!on) {
            assert(vp[0] == 0.0f && vp[1] == 0.0f && *sreg(r, wr) == 2560.0f && *sreg(r, hr) == 1440.0f);
        } else if (A > K169) {
            float nw = floorf(2560.0f * q + 0.5f), nx = floorf(2560.0f * (1.0f - q) * 0.5f + 0.5f);
            assert(vp[0] == nx && vp[1] == 0.0f && *sreg(r, wr) == nw && *sreg(r, hr) == 1440.0f);
        } else {
            float nh = floorf(1440.0f * q + 0.5f), ny = floorf(1440.0f * (1.0f - q) * 0.5f + 0.5f);
            assert(vp[0] == 0.0f && vp[1] == ny && *sreg(r, wr) == 2560.0f && *sreg(r, hr) == nh);
        }
        // Small / non-16:9 viewport untouched
        vp[0] = 0.0f; vp[1] = 0.0f;
        memset(r, 0, sizeof r); r[0] = (uintptr_t)vp; *sreg(r, wr) = 512.0f; *sreg(r, hr) = 512.0f;
        callbacks[OBS_XC2_WIDE](r, kind << 5);
        assert(vp[0] == 0.0f && vp[1] == 0.0f && *sreg(r, wr) == 512.0f && *sreg(r, hr) == 512.0f);
    }

    // Negative parameter and null pointer ignored
    memset(r, 0, sizeof r);
    callbacks[OBS_XC2_WIDE](r, -1);
    callbacks[OBS_XC2_WIDE](r, 2 << 5);
    callbacks[OBS_XC2_WIDE](r, 3 << 5);
}

int main(void) {
    for (int i = 0; i < 7; i++) {
        pid_t c = fork(); assert(c >= 0);
        if (!c) { cam_case(i); ui_case(i); _exit(0); }
        int st; assert(waitpid(c, &st, 0) == c);
        if (!WIFEXITED(st) || WEXITSTATUS(st)) { fprintf(stderr, "xc2 wide case %d failed\n", i); return 1; }
    }
    puts("xc2 wide: 7 shape cases (opt-in, build, 21:9, 42:19, 4:3, 1:1) of camera and 2D viewports passed");
    return 0;
}
