// The depth convention FSR 3.1 takes a DLSS call's depth in (dm/gfx/vk_android/vka_updepth.h; vka_fsr3.c P_ZFLIP): the call's flags (DepthInverted clear = forward Z;
// a zero-initialised record is reversed Z), DM_VK_FSR3_DEPTH over them, the flip shader in the build or not (vka_fsr3_zflip_spv.h, FSR3_ZFLIP_SPV), and a pipeline or
// image that could not be made. A reversed-Z call never touches the flip; a forward-Z call whose flip cannot run is not upscaled by FSR 3.1 (the caller's fallback); a
// failed pipeline is not tried again, a failed image not again at the same size
#include <stdio.h>
#include "../../gfx/vk_android/vka_updepth.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { int pipe_ok, img_ok, pipe_calls, img_calls; uint32_t img_w, img_h; } mock;
static int mk_pipe(void *c) { mock *m = c; m->pipe_calls++; return m->pipe_ok; }
static int mk_img(void *c, uint32_t w, uint32_t h) { mock *m = c; m->img_calls++; m->img_w = w; m->img_h = h; return m->img_ok; }

// A record as vka_exec.c's dlss_eval fills it: zero, then depth_forward from the flags (vka_exec.c, vka_fsr3.c read only this field)
typedef struct { unsigned reset, depth_forward; } rec;

static const char *const envs[] = {NULL, "", "auto", "forward", "reversed", "Forward", "1"};

int main(void) {
    int bad;
    // The flags: DepthInverted (8) set = reversed Z, clear = forward Z (0x3: forward; 0x4a: reversed)
    CHECK(upd_forward(0x3) == 1, "flags 0x3 (DepthInverted clear) are not forward Z");
    CHECK(upd_forward(0x4a) == 0, "flags 0x4a (DepthInverted set) are not reversed Z");
    CHECK(upd_forward(0x8) == 0 && upd_forward(0xffffffffu) == 0 && upd_forward(0xfffffff7u) == 1, "only flag 8 decides");
    {   rec r = {0};   // zero-initialised: reversed Z, so the depth is taken as it is and nothing of the flip is made
        mock m = {1, 1, 0, 0, 0, 0}; upd_mem mem = {0};
        int flip = upd_flip(NULL, (int)r.depth_forward, &bad);
        CHECK(!flip && !bad, "a zero-initialised record flips");
        CHECK(upd_plan(&mem, flip, 1, 1280, 720, mk_pipe, mk_img, &m) == UPD_ASIS && !m.pipe_calls && !m.img_calls, "a zero-initialised record touched the flip");
        CHECK(upd_plan(&mem, flip, 0, 1280, 720, mk_pipe, mk_img, &m) == UPD_ASIS, "a zero-initialised record falls back without the shader");
    }
    // DM_VK_FSR3_DEPTH: unset and auto follow the call, forward always flips, reversed never; another value counts as auto and is reported (the values are case-sensitive)
    for (int fwd = 0; fwd < 2; fwd++) {
        CHECK(upd_flip(NULL, fwd, &bad) == fwd && !bad, "unset (NULL) does not follow the call (forward %d)", fwd);
        CHECK(upd_flip("", fwd, &bad) == fwd && !bad, "unset (\"\") does not follow the call (forward %d)", fwd);
        CHECK(upd_flip("auto", fwd, &bad) == fwd && !bad, "auto does not follow the call (forward %d)", fwd);
        CHECK(upd_flip("forward", fwd, &bad) == 1 && !bad, "forward did not flip (forward %d)", fwd);
        CHECK(upd_flip("reversed", fwd, &bad) == 0 && !bad, "reversed flipped (forward %d)", fwd);
        CHECK(upd_flip("1", fwd, &bad) == fwd && bad, "another value is not auto, or not reported (forward %d)", fwd);
        CHECK(upd_flip("Forward", fwd, &bad) == fwd && bad, "the values are not case-sensitive (forward %d)", fwd);
    }
    // Every flags x override x shader x pipeline x image case: a call that is not flipped is as it is and never calls a builder; a flipped one without the shader, the
    // pipeline or the image falls back (< 0), with the builders called only as far as needed
    static const uint32_t flags[] = {0x3, 0x4a, 0x0, 0x8};
    for (size_t fi = 0; fi < sizeof flags / sizeof *flags; fi++)
        for (size_t ei = 0; ei < sizeof envs / sizeof *envs; ei++)
            for (int shader = 0; shader < 2; shader++)
                for (int pok = 0; pok < 2; pok++)
                    for (int iok = 0; iok < 2; iok++) {
                        rec r = {0}; r.depth_forward = (unsigned)upd_forward(flags[fi]);
                        int flip = upd_flip(envs[ei], (int)r.depth_forward, &bad);
                        int want_flip = envs[ei] && !strcmp(envs[ei], "forward") ? 1 : envs[ei] && !strcmp(envs[ei], "reversed") ? 0 : !(flags[fi] & 8);
                        CHECK(flip == want_flip, "flags %#x, DM_VK_FSR3_DEPTH=%s: flip %d", flags[fi], envs[ei] ? envs[ei] : "(unset)", flip);
                        mock m = {pok, iok, 0, 0, 0, 0}; upd_mem mem = {0};
                        int plan = upd_plan(&mem, flip, shader, 960, 540, mk_pipe, mk_img, &m);
                        int want = !flip ? UPD_ASIS : !shader ? UPD_NO_SHADER : !pok ? UPD_NO_PIPELINE : !iok ? UPD_NO_IMAGE : UPD_FLIP;
                        CHECK(plan == want, "flags %#x, DM_VK_FSR3_DEPTH=%s, shader %d, pipeline %d, image %d: plan %d, not %d", flags[fi], envs[ei] ? envs[ei] : "(unset)",
                              shader, pok, iok, plan, want);
                        CHECK(m.pipe_calls == (flip && shader), "flags %#x, env %s, shader %d: the pipeline was tried %d times", flags[fi], envs[ei] ? envs[ei] : "(unset)", shader, m.pipe_calls);
                        CHECK(m.img_calls == (flip && shader && pok), "flags %#x, env %s, shader %d, pipeline %d: the image was tried %d times", flags[fi], envs[ei] ? envs[ei] : "(unset)",
                              shader, pok, m.img_calls);
                        CHECK(!m.img_calls || (m.img_w == 960 && m.img_h == 540), "the image is not of render size");
                    }
    {   // A failed pipeline: never tried again, and reversed-Z calls after it are as they are (FSR 3.1 stays for them)
        mock m = {0, 1, 0, 0, 0, 0}; upd_mem mem = {0};
        for (int i = 0; i < 5; i++) CHECK(upd_plan(&mem, 1, 1, 960, 540, mk_pipe, mk_img, &m) == UPD_NO_PIPELINE, "a forward-Z call after a failed pipeline does not fall back");
        CHECK(m.pipe_calls == 1 && m.img_calls == 0, "a failed pipeline was tried %d times (image %d)", m.pipe_calls, m.img_calls);
        m.pipe_ok = 1;
        CHECK(upd_plan(&mem, 1, 1, 960, 540, mk_pipe, mk_img, &m) == UPD_NO_PIPELINE && m.pipe_calls == 1, "a failed pipeline was tried again");
        CHECK(upd_plan(&mem, 0, 1, 960, 540, mk_pipe, mk_img, &m) == UPD_ASIS, "a reversed-Z call falls back after a failed pipeline");
    }
    {   // A failed image: not tried again at that size, tried again at another; the pipeline is made once
        mock m = {1, 0, 0, 0, 0, 0}; upd_mem mem = {0};
        CHECK(upd_plan(&mem, 1, 1, 960, 540, mk_pipe, mk_img, &m) == UPD_NO_IMAGE && m.img_calls == 1, "a failed image does not fall back");
        CHECK(upd_plan(&mem, 1, 1, 960, 540, mk_pipe, mk_img, &m) == UPD_NO_IMAGE && m.img_calls == 1, "a failed image was tried again at the same size");
        CHECK(upd_plan(&mem, 0, 1, 960, 540, mk_pipe, mk_img, &m) == UPD_ASIS && m.img_calls == 1, "a reversed-Z call falls back or tries the image after a failed image");
        m.img_ok = 1;
        CHECK(upd_plan(&mem, 1, 1, 1280, 720, mk_pipe, mk_img, &m) == UPD_FLIP && m.img_calls == 2 && m.img_w == 1280 && m.img_h == 720, "a new size's image was not tried");
        CHECK(upd_plan(&mem, 1, 1, 1280, 720, mk_pipe, mk_img, &m) == UPD_FLIP && m.img_calls == 3, "the image is not asked for at each forward-Z call (the builder keeps it)");
        CHECK(m.pipe_calls == 1, "the pipeline was made %d times", m.pipe_calls);
        CHECK(upd_plan(&mem, 1, 1, 960, 540, mk_pipe, mk_img, &m) == UPD_NO_IMAGE && m.img_calls == 3, "the failed size was tried again after another size");
    }
    {   // Without the shader: forward-Z calls fall back every time, reversed-Z calls are as they are; no builder runs
        mock m = {1, 1, 0, 0, 0, 0}; upd_mem mem = {0};
        for (int i = 0; i < 3; i++) {
            CHECK(upd_plan(&mem, 1, 0, 960, 540, mk_pipe, mk_img, &m) == UPD_NO_SHADER, "a forward-Z call without the shader does not fall back");
            CHECK(upd_plan(&mem, 0, 0, 960, 540, mk_pipe, mk_img, &m) == UPD_ASIS, "a reversed-Z call without the shader is not as it is");
        }
        CHECK(!m.pipe_calls && !m.img_calls, "a builder ran without the shader");
    }
    printf("%s: %s\n", __FILE__, fails ? "FAILED" : "ok");
    return fails != 0;
}
