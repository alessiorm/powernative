// pctl free communication offline policy (hle_misc.c, from PR #38): the hooks are looked up by their mangled names in the real swforce registrations, so a missing or misspelled
// takeover fails; no guest module, IPC session or system applet exists in this test
#include "../hle_misc.c"
void dm_applet_enter(const char *name) { (void)name; }   // hle_oe.c: the shop and error stand-ins hold the game out of focus
void dm_applet_leave(void) {}
#ifndef __ANDROID__
#include <mach-o/getsect.h>
#endif
#include <sys/stat.h>
#include <unistd.h>

static int unexpected, checks, fails;
void *guest_sym(const char *name) { (void)name; unexpected++; return NULL; }
module_t *module_of(const void *p) { (void)p; unexpected++; return NULL; }
static void *expect_ev, *bound_ev; static int bound_ac = -1, bound_n;
void hle_bind_system_event(void *g, int autoclear) {
    if (expect_ev && g == expect_ev) { bound_ev = g; bound_ac = autoclear; bound_n++; return; }
    (void)g; (void)autoclear; unexpected++;
}
uint32_t dm_sf_host_session(const char *name) { (void)name; unexpected++; return 0; }   // hle_sf.c: the camera library's context (h_cam_Context), not reached here
// hle_fs.c: whether an add-on's DM_AOC_DIR entry opens; here index 2 does not (a .nup without that add-on, a cut-off image), the rest do
static int usable_calls;
int dm_aoc_usable(int index) { usable_calls++; return index != 2; }
// hle_codec_video.c: GameChat's camera images, recorded
static int blanks_live, blank_w, blank_h; static uint32_t blank_next = 0x80000000u;
uint32_t dm_native_image_blank(uint32_t w, uint32_t h) { blanks_live++; blank_w = (int)w; blank_h = (int)h; return ++blank_next; }
void dm_native_image_blank_free(uint32_t handle) { if (handle >> 31) blanks_live--; }
// The big-stack take-overs' stubs (HLE_FORCE_BIG) jump here with the implementation in x16; off a guest stack the real entry calls it straight
__asm__(".text\n.p2align 2\n.globl " PLAT_ASM_SYM(dm_bigstack_enter) "\n" PLAT_ASM_SYM(dm_bigstack_enter) ":\n    br x16\n");
#ifndef __ANDROID__
extern const struct mach_header_64 _mh_execute_header;
#endif
#define CHECK(c, msg) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL: %s\n", msg); } } while (0)
static void *hook(const char *name) {
#ifdef __ANDROID__
    extern const hle_force_ent __start_swforce[], __stop_swforce[];
    const hle_force_ent *e = __start_swforce;
    size_t bytes = (__stop_swforce - e) * sizeof *e;
#else
    unsigned long bytes = 0;
    const hle_force_ent *e = (const hle_force_ent *)getsectiondata(&_mh_execute_header, "__DATA", "swforce", &bytes);
#endif
    void *fn = NULL; unsigned count = 0;
    for (size_t i = 0; e && i < bytes / sizeof *e; i++) {
        if (strcmp(e[i].name, name)) continue;
        count++; fn = (void *)e[i].fn;
        CHECK(e[i].why && e[i].why[0], "takeover has a reason");
    }
    CHECK(count == 1 && fn, name);
    return count == 1 ? fn : NULL;
}
int main(void) {
    // Resolve the exact public SDK symbols: missing the getter let the guest open stpl:u from its input loop even after the Initialize takeover.
    void (*set_features)(uint32_t) = hook("_ZN2nn10streamplay25SetSupportedHidFeatureSetENS_4util10BitFlagSetILi32ENS0_13HidFeatureTagEEE");
    uint32_t (*get_features)(void) = hook("_ZN2nn10streamplay25GetSupportedHidFeatureSetEv");
    if (set_features && get_features) {
        CHECK(get_features() == 0, "no guest HID features configured initially");
        const uint32_t masks[] = {8, 1, 0, 0x80000000u, 0xffffffffu, 0};
        for (size_t i = 0; i < sizeof masks / sizeof *masks; i++) {
            set_features(masks[i]);
            CHECK(get_features() == masks[i], "HID feature mask round-trips, including clearing and high bits");
        }
        CHECK(unexpected == 0, "streamplay feature queries need no guest service or event");
    }
    // bool arguments are widened as hle.h requires (only the low 8 bits count); the returns are bools in w0, not nn::Result
    unsigned (*check)(unsigned) = hook("_ZN2nn4pctl32CheckFreeCommunicationPermissionEb");
    unsigned (*begin)(unsigned) = hook("_ZN2nn4pctl25TryBeginFreeCommunicationEb");
    unsigned (*available)(void) = hook("_ZN2nn4pctl28IsFreeCommunicationAvailableEv");
    void (*end)(void) = hook("_ZN2nn4pctl20EndFreeCommunicationEv");
    unsigned (*stereo)(unsigned) = hook("_ZN2nn4pctl27CheckStereoVisionPermissionEb");
    unsigned (*agc)(const void *) = hook("_ZN2nn4pctl33CheckAgcPermissionUnderMinimumAgeERKNS_7account3UidE");
    const uint64_t agc_uid[2] = {1, 2};
    CHECK(agc(agc_uid) == 0, "a user under the minimum age: not permitted, as the free communication queries answer");
    const unsigned args[] = {0, 1, 0x100, 0x101, ~0u};
    if (available) CHECK(available() == 0, "communication unavailable before any permission query");
    for (size_t i = 0; i < sizeof args / sizeof *args; i++) {
        if (check) CHECK(check(args[i]) == 0, "permission query denies communication, with or without UI");
        if (begin) CHECK(begin(args[i]) == 0, "begin agrees with the permission query");
        if (stereo) CHECK(stereo(args[i]) == 0, "stereoscopic 3D not permitted: no VR display, as pl::BeginVrMode answers");
        if (end) end();
        if (check) CHECK(check(args[i]) == 0, "ending communication does not grant permission");
        if (available) CHECK(available() == 0, "permission queries do not make communication available");
    }
    // GameChat's camera video storage with no camera: blank images of the size, their handles in the 0xe0-byte storage type, released at Finalize; the game's buffer needs a page
    size_t (*lsize)(int, int, int) = hook("_ZN2nn4chat35CalculateLocalCameraVideoBufferSizeEiii");
    void (*linit)(void *, int, int, int, void *, size_t) = hook("_ZN2nn4chat33InitializeLocalCameraVideoStorageEPNS0_20LocalCameraVideoTypeEiiiPvm");
    uint32_t (*limg)(const void *, int) = hook("_ZN2nn4chat25GetLocalCameraImageHandleEPKNS0_20LocalCameraVideoTypeEi");
    void (*lfini)(void *) = hook("_ZN2nn4chat31FinalizeLocalCameraVideoStorageEPNS0_20LocalCameraVideoTypeE");
    void (*rinit)(void *, int, int, int, void *, size_t) = hook("_ZN2nn4chat34InitializeRemoteCameraVideoStorageEPNS0_21RemoteCameraVideoTypeEiiiPvm");
    uint32_t (*rimg)(const void *, int) = hook("_ZN2nn4chat26GetRemoteCameraImageHandleEPKNS0_21RemoteCameraVideoTypeEi");
    void (*rfini)(void *) = hook("_ZN2nn4chat32FinalizeRemoteCameraVideoStorageEPNS0_21RemoteCameraVideoTypeE");
    CHECK(hook("_ZN2nn4chat36CalculateRemoteCameraVideoBufferSizeEiii") && hook("_ZN2nn4chat28AttachToRoomInfoChangedEventEPNS_2os11SystemEventE"), "the other GameChat takeovers");
    if (lsize && linit && limg && lfini && rinit && rimg && rfini) {
        uint8_t local[0xe0 + 16], remote[0xe0];
        memset(local, 0xcc, sizeof local);
        size_t n = lsize(384, 216, 3);
        CHECK(n && n % 0x1000 == 0, "the buffer size is page-aligned, as the SDK checks");
        linit(local, 384, 216, 3, NULL, n);
        CHECK(blanks_live == 3 && blank_w == 384 && blank_h == 216, "three blank images of the size");
        CHECK(limg(local, 0) && limg(local, 2) && limg(local, 0) != limg(local, 2) && !limg(local, 3) && !limg(local, -1), "an image handle for each of the three, none past them");
        CHECK(local[0xe0] == 0xcc, "nothing written past the 0xe0-byte type");
        rinit(remote, 32, 32, 4, NULL, 0x1000);
        CHECK(blanks_live == 7 && rimg(remote, 3) && rimg(remote, 3) != limg(local, 0), "remote images apart from the local ones");
        lfini(local); rfini(remote);
        CHECK(blanks_live == 0 && !limg(local, 0) && !rimg(remote, 0), "Finalize releases the images");
        linit(local, 4000, 216, 3, NULL, n);
        CHECK(blanks_live == 0 && !limg(local, 0), "a size out of the SDK's range makes no image");
    }
    // GameChat's virtual camera window: the host's off-screen native window, not 0 (Star Fox passes it to NVN window creation without checking for 0)
    uint64_t (*vwin)(const void *) = hook("_ZN2nn4chat34GetVirtualCameraNativeWindowHandleEPKNS0_17VirtualCameraTypeE");
    if (vwin) { uint64_t nw = vwin(NULL); CHECK(nw && dm_native_window_offscreen((const void *)(uintptr_t)nw), "the virtual camera's native window is the off-screen one"); }
    int other = 0;
    CHECK(!dm_native_window_offscreen(NULL) && !dm_native_window_offscreen(&other), "display or null native windows are not off-screen");
    // GameChat's local camera mode event and mode query (CameraImageProcessingMode is 1 byte, uint8_t)
    Result (*cam_mode_ev)(void *) = hook("_ZN2nn4chat50AttachToLocalCameraImageProcessingModeChangedEventEPNS_2os11SystemEventE");
    Result (*cam_mode_get)(uint8_t *) = hook("_ZN2nn4chat33GetLocalCameraImageProcessingModeEPNS0_25CameraImageProcessingModeE");
    if (cam_mode_ev) {
        uint8_t ev_storage[0x40] = {0};
        expect_ev = ev_storage; bound_ev = NULL; bound_ac = -1; bound_n = 0;
        CHECK(cam_mode_ev(ev_storage) == RES_OK && bound_n == 1 && bound_ev == ev_storage && bound_ac == 0,
              "local camera mode event binds manual-clear and succeeds");
        expect_ev = NULL;
    }
    if (cam_mode_get) {
        uint8_t mode_buf[4] = {0xaa, 0xbb, 0xcc, 0xdd};
        CHECK(cam_mode_get(mode_buf) == RES_OK && mode_buf[0] == 0 && mode_buf[1] == 0xbb && mode_buf[2] == 0xcc && mode_buf[3] == 0xdd,
              "local camera mode writes 1-byte default without clobbering adjacent bytes");
        CHECK(cam_mode_get(NULL) == RES_OK, "local camera mode tolerates null out pointer");
    }
    // GameChat's local camera zoom, the camera play support applet and the members' audio streams, with no camera and no chat
    Result (*zoom_ev)(void *) = hook("_ZN2nn4chat48AttachToLocalCameraZoomMagnificationChangedEventEPNS_2os11SystemEventE");
    float (*zoom_get)(void) = hook("_ZN2nn4chat31GetLocalCameraZoomMagnificationEv");
    Result (*zoom_set)(float) = hook("_ZN2nn4chat31SetLocalCameraZoomMagnificationEf");
    Result (*play_support)(int, unsigned) = hook("_ZN2nn4chat21ShowCameraPlaySupportENS0_25CameraImageProcessingModeEb");
    Result (*read_audio)(size_t *, void *, size_t, const void *) = hook("_ZN2nn4chat15ReadAudioStreamEPmPvmRKNS_7account23NetworkServiceAccountIdE");
    void (*stop_audio)(const void *) = hook("_ZN2nn4chat24StopAudioStreamRecordingERKNS_7account23NetworkServiceAccountIdE");
    void (*audio_buf_end)(void) = hook("_ZN2nn4chat28DestroyAudioStreamWorkBufferEv");
    if (zoom_ev) {
        uint8_t ev_storage[0x40] = {0};
        expect_ev = ev_storage; bound_ev = NULL; bound_ac = -1; bound_n = 0;
        CHECK(zoom_ev(ev_storage) == RES_OK && bound_n == 1 && bound_ev == ev_storage && bound_ac == 0, "local camera zoom event binds manual-clear and succeeds");
        expect_ev = NULL;
    }
    if (zoom_get && zoom_set) {
        CHECK(zoom_get() == 1.0f, "local camera zoom starts at 1.0");
        CHECK(zoom_set(2.5f) == RES_OK && zoom_get() == 2.5f, "local camera zoom returns what the game set");
        CHECK(zoom_set(1.0f) == RES_OK && zoom_get() == 1.0f, "local camera zoom set back");
    }
    if (play_support) CHECK(play_support(0, 1) == RES_OK, "camera play support applet: not shown, success");
    uint64_t member[2] = {1, 2}; uint8_t audio[64]; size_t got = 99;
    if (read_audio) {
        memset(audio, 0x5a, sizeof audio);
        CHECK(read_audio(&got, audio, sizeof audio, member) == RES_OK && got == 0 && audio[0] == 0x5a && audio[63] == 0x5a, "member audio stream: nothing read, buffer untouched");
        CHECK(read_audio(NULL, audio, sizeof audio, member) == RES_OK, "member audio stream tolerates a null size");
    }
    if (stop_audio) stop_audio(member);
    if (audio_buf_end) audio_buf_end();
    CHECK(unexpected == 0, "no guest symbol lookup or event binding");
    printf("pctl: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
