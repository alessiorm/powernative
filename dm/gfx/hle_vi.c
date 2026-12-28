// nn::vi (display layer): on a real device, the vi service is used to open the display, create a layer and get the native window handle; the handle is passed to NVN's window builder.
// Host: returns host static objects; when hooking up Metal, the native window corresponds to the front end's CAMetalLayer (front_metal_layer()).
#include "../host/hle.h"
#include <stdatomic.h>

static struct { uint32_t magic; } g_display = {0x50534944}, g_layer = {0x5259414c};
static struct { uint32_t magic; void *layer; } g_native = {0x4e49574e, 0};

HLE_FORCE("_ZN2nn2vi10InitializeEv", "display service init; the host has no vi service", void, h_vi_Init, void) {}
// The Switch 2 SDKs' variant with low frame rate compensation for a variable refresh rate display: nn::vi::Initialize's work through vi2::InitializeWithVrrLfcEnabled, whose
// VRR hooks ask the graphics system's user session, which the host never opens (Resident Evil 4 v131072, SDK 21.4.3: main+0xb180288 → sdk+0x5d8cf0, a null read in SdkMutexType::Lock;
// Nintendo Switch 2 Welcome Tour, SDK 20.5.29, at boot). The host has no vi service and no VRR display (QueryDisplayVrrSupported below): the same as nn::vi::Initialize
HLE_FORCE("_ZN2nn2vi27InitializeWithVrrLfcEnabledEv", "display service init with VRR low frame rate compensation; the host has no vi service", void, h_vi_InitVrrLfc, void) {}
HLE_FORCE("_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", "open default display; the host returns a static object", Result, h_vi_OpenDisp, void **out) {
    *out = &g_display; return RES_OK;
}
// A display returned by ListDisplays can also be opened by name. The SDK's OpenDisplay still reaches the absent vi service even though Initialize is taken over
// (Alien: Isolation, SDK 8.2.0: null read at sdk+0x3b65e4). Share the default display object with OpenDefaultDisplay.
HLE_FORCE("_ZN2nn2vi11OpenDisplayEPPNS0_7DisplayEPKc", "open the named Default display; the host has no vi service", Result, h_vi_OpenNamedDisp, void **out, const char *name) {
    if (!name || strcmp(name, "Default")) return RES_FAIL;
    return h_vi_OpenDisp(out);
}
HLE_FORCE("_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", "create layer; the host returns a static object", Result, h_vi_CreateLayer, void **out, void *disp) {
    (void)disp; *out = &g_layer; return RES_OK;
}
// The overload with the layer's size (SDL3's Switch video driver, Absolum: 1920x1080 docked); the SDK's version calls through the vi service object the host never made (SIGSEGV at +0xe4).
// An NVN or Vulkan window's textures decide what is presented; an EGL window surface takes the layer's size (dm/gfx/gl/hle_gl.m: Digimon Story Cyber Sleuth sizes its layer
// itself and draws into the surface at that size)
// The present shows the picture in the layer's shape (nvn_mtl.m present_shape)
void mtl_present_layer(uint32_t w, uint32_t h);
static _Atomic uint32_t g_layer_wh;   // w | h << 16 of the last sized CreateLayer, 0 = none
void dm_vi_layer_size(int *w, int *h) { uint32_t v = g_layer_wh; *w = (int)(v & 0xffff); *h = (int)(v >> 16); }
HLE_FORCE("_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayEii", "create layer of a given size; the host returns a static object", Result, h_vi_CreateLayerWH, void **out, void *disp, int w, int h) {
    (void)disp; LOG("vi::CreateLayer %dx%d", w, h); *out = &g_layer;
    if (w > 0 && h > 0 && w < 0x10000 && h < 0x10000) { g_layer_wh = (uint32_t)w | (uint32_t)h << 16; mtl_present_layer((uint32_t)w, (uint32_t)h); }
    return RES_OK;
}
// SDK 22's overload with a LayerCreationSettings, which its constructor LayerCreationSettings(int w, int h) fills as {w, h, 2} (sdk+0x4526a0 in EA SPORTS FC 27; the SDK's own
// constructor runs). The SDK's CreateLayer goes to am::GetSelfController(), which the host never made (SIGSEGV at the load from it, sdk+0x44ea94)
HLE_FORCE("_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayEPKNS0_21LayerCreationSettingsE", "create layer from creation settings (SDK 22); the host returns a static object",
          Result, h_vi_CreateLayerSettings, void **out, void *disp, const int32_t *settings) {
    return h_vi_CreateLayerWH(out, disp, settings ? settings[0] : 0, settings ? settings[1] : 0);
}
HLE_FORCE("_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", "native window handle, passed to the NVN window builder; the host returns a static object", Result, h_vi_GetNative, void **out, void *layer) {
    (void)layer; *out = &g_native; return RES_OK;
}
// Link's Awakening also crops its layer and tears the display down on exit; the SDK's versions dereference the vi service objects the host never made (SetLayerCrop: SIGSEGV at +0x64).
// The crop is kept for the present: the Vulkan present (hle_vk.m), where Super Mario Galaxy keeps a 1920x1080 swapchain in handheld mode, draws into its top-left 1280x720 and
// crops the layer to that every frame; and the NVN present when the game sets no window crop of its own (nvnWindowSetCrop; present_crop in hle_nvn.c), where Link's Awakening
// draws 1280x720 into its 1920x1080 window textures in handheld mode and crops the layer to that. It only picks texels: the present stretches them to the layer's shape, as the
// Switch's compositor does (nvn_mtl.m present_shape). Logged only when it changes
static _Atomic uint64_t g_crop;   // x | y << 16 | w << 32 | h << 48, 0 = none
void dm_vi_layer_crop(int c[4]) { uint64_t v = g_crop; c[0] = (int)(v & 0xffff); c[1] = (int)(v >> 16 & 0xffff); c[2] = (int)(v >> 32 & 0xffff); c[3] = (int)(v >> 48); }
HLE_FORCE("_ZN2nn2vi12SetLayerCropEPNS0_5LayerEiiii", "layer crop; the host records it and the present crops by it", Result, h_vi_SetCrop, void *layer, int x, int y, int w, int h) {
    (void)layer;
    uint64_t v = x < 0 || y < 0 || w <= 0 || h <= 0 || x > 0xffff || y > 0xffff || w > 0xffff || h > 0xffff ? 0 : (uint64_t)x | (uint64_t)y << 16 | (uint64_t)w << 32 | (uint64_t)h << 48;
    if (atomic_exchange(&g_crop, v) != v) LOG("vi::SetLayerCrop %d,%d %dx%d", x, y, w, h);
    return RES_OK;
}
// Super Mario Odyssey sets its layer's scaling mode; the SDK's version uses the vi service objects the host never made
HLE_FORCE("_ZN2nn2vi19SetLayerScalingModeEPNS0_5LayerENS0_11ScalingModeE", "layer scaling mode; the host present does its own scaling", Result, h_vi_SetScaling, void *layer, int mode) {
    (void)layer; LOG("vi::SetLayerScalingMode %d (ignored)", mode); return RES_OK;
}
// Unreal Engine paces its frames by the layer's frame number (Octopath Traveler 0, main+0x10140e8); the SDK's versions read the Android surface of the vi service the host never made
// (SIGSEGV in android::Surface::getQueuedFrameNumber). The host's frame number is the count of frames the game has presented
uint64_t dm_nvn_frame_count(void);
HLE_FORCE("_ZN2nn2vi20GetLatestFrameNumberEPmPKNS0_5LayerE", "the layer's latest frame number: the frames presented so far", Result, h_vi_FrameNo, uint64_t *out, const void *layer) {
    (void)layer; *out = dm_nvn_frame_count(); return RES_OK;
}
// The layer's frame history: the last 8 frames presented, newest first, each with whether it reached the screen. Unreal Engine 5's Switch RHI tracks its flips by it: its
// "Viewport Thread" waits for each vsync, asks how many entries there are (a null buffer: the SDK answers 8, the history's size), reads them and takes the first one shown as the
// latest flip, which completes the frame-end fences that wait for the swap chain (r.GTSyncType 2). With no history no flip ever came, and the first FlushRenderingCommands, which
// waits for every fence (FFrameEndSync), waited for ever after the opening logo: nothing was presented again (Orbitals on Android: 7 frames, then only the audio thread).
// FrameInfo is 40 bytes, as the SDK's ListFrameHistory fills it from the compositor's records: status (2 shown with a present time, 1 queued and not shown yet), frame number (the
// numbering of GetLatestFrameNumber), the queue tick and the present tick twice; newest first. A frame is shown once the present has handed it on (mtl_present_progress: the Metal
// present queue, nvn_mtl.m; the Vulkan present thread, vka_present.c). Each entry carries its own frame's present ticket, the one mtl_present returned for it (dm_vi_frame_ticket);
// a present with no window texture has none (ticket 0) and counts as handed on. A Switch's compositor shows every frame it is handed, in order, so a frame the system dropped
// (presented time -1: the Mac never put the drawable on screen; on Android no surface, the app in the background, or an acquire that failed) still counts as shown: listed as
// queued, the newest ones stayed so for ever when the game presented nothing more until their flip came (Orbitals on the Mac, main+0x1540460: its FFrameEndSync waited for the
// flip of a dropped frame until Unreal aborted, "GameThread timed out waiting for …").
// Its present time is the presented time when the present reports one (Metal's drawable; Vulkan's display timing, which reports a frame a few presents late, or without display
// timing the time vkQueuePresentKHR returned). Else (headless, before the report arrives, or dropped), when the host pacer drives a vsync grid, it is the first tick of that grid at
// or after both its present and the end of its GPU work, latched once reached so a frame never reverts to queued or shifts its flip tick: a game that times its frames by these flips
// (Star Fox's throttle, docs/reference/frame-rate.md "A frame throttle steered by the layer's flips") sees a fixed vsync grid, as on the Switch, instead of the time of its own
// first read. Without a pacer grid (DM_DETCLOCK, the Mac's display-link pacing, or unpaced presents) the time it was first seen handed on stays. After upstream nxnative
// (Minecraft Dungeons II, Orbitals, Star Fox)
#define VFH 8
typedef struct { uint64_t frame, ticket, queued_ns, seen_ns, at, grid, tick, vsync_ns; uint8_t queued, enqueued; } vfh_ent;   // at, grid, tick, vsync_ns: present, pacer vsync, one vsync,
                                                                                                                             // latched flip (now_ns clock, ns); queued: the game's present recorded it; enqueued: its ticket is known
static vfh_ent g_vfh[VFH]; static pthread_mutex_t g_vfh_mu = PTHREAD_MUTEX_INITIALIZER;
void mtl_present_progress(uint64_t *queued, uint64_t *done);   // nvn_mtl.m, vka_present.c
double mtl_presented_time(uint64_t n);                         // the now_ns clock in seconds, 0 not yet, -1 dropped (nvn_mtl.m, vka_present.c)
int mtl_gpu_done(uint64_t f, uint64_t *t1);                    // 1 the frame's GPU work completed (its end on the now_ns clock in *t1, 0 if not known), 0 running, -1 no record (nvn_mtl.m, vka_exec.c)
void dm_vi_frame_queued(uint64_t frame, uint64_t at, uint64_t grid, uint64_t tick) {   // hle_nvn.c, at each present the game queues: frame = GetLatestFrameNumber's count with it;
    pthread_mutex_lock(&g_vfh_mu);                                                      // at, grid, tick: the present time, the pacer's vsync for it and one vsync (0 0 0: no pacer grid)
    vfh_ent *e = &g_vfh[frame % VFH];
    uint64_t tk = e->frame == frame && e->enqueued ? e->ticket : 0;
    uint8_t enq = e->frame == frame ? e->enqueued : 0;
    *e = (vfh_ent){frame, tk, guest_ns(), 0, at, grid, tick, 0, 1, enq};
    pthread_mutex_unlock(&g_vfh_mu);
}
// The frame's present ticket (hle_nvn.c, from mtl_present's return; 0 when nothing was presented), before or after dm_vi_frame_queued: either order is kept, and a ticket for a frame
// whose slot already holds a newer one is dropped. Upstream binds it in its asynchronous queue worker; here mtl_present reserves the ticket on the game's thread (vka_present_reserve)
void dm_vi_frame_ticket(uint64_t frame, uint64_t ticket) {
    pthread_mutex_lock(&g_vfh_mu);
    vfh_ent *e = &g_vfh[frame % VFH];
    if (e->frame == frame) { e->ticket = ticket; e->enqueued = 1; }
    else if (e->frame < frame) *e = (vfh_ent){frame, ticket, 0, 0, 0, 0, 0, 0, 0, 1};
    pthread_mutex_unlock(&g_vfh_mu);
}
// The vsync a display would show the frame at (now_ns clock): 1 with it, 0 not yet (its GPU work still running, or that vsync still to come), -1 no pacer grid. Once reached,
// e->vsync_ns latches the flip time so later reads stay monotonic. The frame's GPU work is tagged with the frame count before its present (mtl_set_frame after each present),
// one less than its number here
static int vfh_vsync(vfh_ent *e, uint64_t hnow, uint64_t *at) {
    if (e->vsync_ns) { *at = e->vsync_ns; return 1; }
    if (!e->grid || !e->tick) return -1;
    uint64_t ready = e->at, end = 0; int g = mtl_gpu_done(e->frame - 1, &end);
    if (!g) return 0;
    if (g > 0 && end > ready) ready = end;
    uint64_t t = ready <= e->grid ? e->grid : e->grid + (ready - e->grid + e->tick - 1) / e->tick * e->tick;
    if (t > hnow) return 0;
    e->vsync_ns = t; *at = t; return 1;
}
static uint64_t vfh_ticks(uint64_t ns) { return dm_sdk_ounce() ? ns / 32 : ns * 12 / 625; }   // as guest_ticks (hle_os.c)
HLE_FORCE("_ZN2nn2vi16ListFrameHistoryEPNS0_9FrameInfoEiPKNS0_5LayerE", "the layer's frame history: the last 8 presents, newest first, shown once the present handed them on", int, h_vi_FrameHist, void *out, int n, const void *layer) {
    (void)layer;
    if (!out || n <= 0) return VFH;
    uint64_t q, d; mtl_present_progress(&q, &d); (void)q;
    uint64_t gnow = guest_ns(), hnow = now_ns(), latest = dm_nvn_frame_count();
    int k = 0;
    pthread_mutex_lock(&g_vfh_mu);
    for (uint64_t f = latest; f > 0 && latest - f < VFH && k < n; f--) {
        vfh_ent *e = &g_vfh[f % VFH]; if (e->frame != f || !e->queued) continue;
        uint64_t *o = (uint64_t *)out + 5 * k++, shown = 0;
        int handed = e->enqueued && e->ticket <= d;
        double pt = handed && e->ticket ? mtl_presented_time(e->ticket) : 0;
        if (pt > 0) { uint64_t ago = hnow > (uint64_t)(pt * 1e9) ? hnow - (uint64_t)(pt * 1e9) : 0; shown = gnow > ago ? gnow - ago : 1; }
        else if (handed) {
            uint64_t vs; int v = vfh_vsync(e, hnow, &vs);
            if (v > 0) { uint64_t ago = hnow > vs ? hnow - vs : 0; shown = gnow > ago ? gnow - ago : 1; }
            else if (v < 0) { if (!e->seen_ns) e->seen_ns = gnow; shown = e->seen_ns; }
        }
        o[0] = shown ? 2 : 1; o[1] = f; o[2] = vfh_ticks(e->queued_ns); o[3] = o[4] = shown ? vfh_ticks(shown) : 0;
    }
    pthread_mutex_unlock(&g_vfh_mu);
    static int once; if (k && !once++) LOG("vi::ListFrameHistory: %d of the last %d presents returned (up to frame %llu, the present at %llu)", k, VFH, (unsigned long long)latest, (unsigned long long)d);
    return k;
}
// Rhythm Heaven Groove (SDK 21) asks for the built-in panel's identity at start (main+0xa9a4); the SDK's version calls through the vi service object the host never made (SIGSEGV at +0x20).
//   The game reads a u32 kind and, when it is 2 or more, 0x14 more bytes that it hands on; any other answer makes it hand on zeros. The host has no panel: an all-zero identifier, kind 0
HLE_FORCE("_ZN2nn2vi32GetDefaultDisplayPanelIdentifierEPNS0_15PanelIdentifierE", "built-in panel identity; the host has no panel: all zero", Result, h_vi_PanelId, void *out) {
    memset(out, 0, 0x18); return RES_OK;
}
// Preserve the title's render configuration, then use the selected console tier or the existing 4K default.
#ifndef DM_TEST_VI_RENDER
__attribute__((weak)) int dm_render_max_res(void) { return -1; }
#endif
static const uint32_t vi_tiers[][2] = {{1280, 720}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
// DM_DISPLAY_RES=auto: the smallest tier that covers a 16:9 picture on the phone's screen (DM_PANEL_SIZE, the launcher's display size, long x short side), as a Switch 2 docked to a TV of that size
// would report; 2160p when the size is unknown. A game that sizes its render target from this tier renders no more pixels than the screen shows (Star Fox: 1536x864 upscaled
// to 3072x1728 for a 2160p tier, then shown on a 1080p panel; 768x432 for the 1080p tier)
static _Atomic int live_panel_tier = -1;
static uint32_t vi_size_tier(unsigned w, unsigned h) {
    if (h > w) { unsigned t = w; w = h; h = t; }
    unsigned shown = h < w * 9 / 16 ? h : w * 9 / 16;
    for (uint32_t i = 0; i < 3; i++) if (vi_tiers[i][1] >= shown) return i;
    return 3;
}
__attribute__((weak)) int front_display_pixels(int *w, int *h) { (void)w; (void)h; return 0; }   // front_mac.m, front_ios.m: no DM_PANEL_SIZE there, the largest tier the display holds
static uint32_t vi_panel_tier(void) {
    int live = atomic_load(&live_panel_tier);
    if (live >= 0) return (uint32_t)live;
    unsigned w = 0, h = 0;
    const char *p = getenv("DM_PANEL_SIZE");
    if (!p || sscanf(p, "%ux%u", &w, &h) != 2 || !w || !h) {
        int fw = 0, fh = 0; if (!front_display_pixels(&fw, &fh)) return 3;
        if (fw < fh) { int t = fw; fw = fh; fh = t; }
        uint32_t r = 0; for (uint32_t i = 0; i < 4; i++) if (fw >= (int)vi_tiers[i][0] && fh >= (int)vi_tiers[i][1]) r = i;
        return r;
    }
    return vi_size_tier(w, h);
}
static uint32_t vi_max_tier(void) {
    int tier = dm_render_max_res();
    if (tier >= 0 && (unsigned)tier < sizeof vi_tiers / sizeof vi_tiers[0]) return (uint32_t)tier;
    if (dm_opmode() != 1) return 1;
    const char *e = getenv("DM_DISPLAY_RES");
    if (!e || !*e || !strcmp(e, "auto")) return vi_panel_tier();
    static const char *const names[] = {"720", "1080", "1440", "2160"};
    for (uint32_t i = 0; i < sizeof names / sizeof names[0]; i++) if (!strcmp(e, names[i])) return i;
    static atomic_int warned;
    if (!atomic_exchange(&warned, 1)) LOG("[RED] DM_DISPLAY_RES: expected auto, 720, 1080, 1440 or 2160; using 2160p");
    return 3;
}

// Publish the new tier before notifying the game. A mode change already signals
// the resolution event and updates the controller. A monitor resize only needs the event.
__attribute__((visibility("default"))) void nxhost_display_changed(int w, int h, int mode) {
    if (w <= 0 || h <= 0) return;
    uint32_t old = vi_max_tier();
    atomic_store(&live_panel_tier, (int)vi_size_tier((unsigned)w, (unsigned)h));
    if ((mode == 0 || mode == 1) && mode != dm_opmode()) dm_set_opmode(mode);
    else if (old != vi_max_tier()) dm_display_resolution_changed();
    LOG("vi: active display %dx%d, operation mode %d, tier %u", w, h, dm_opmode(), vi_max_tier());
}

// The Switch 2 Vulkan surface follows the handheld panel or the docked TV tier.
// oe still reports the standard handheld application resolution on both systems.
void dm_vi_resolution(int vulkan, int *w, int *h) {
    int docked = dm_opmode() == 1;
    unsigned tier = dm_sdk_ounce() ? (docked ? vi_max_tier() : (unsigned)!!vulkan) : (unsigned)docked;
    if (w) *w = (int)vi_tiers[tier][0];
    if (h) *h = (int)vi_tiers[tier][1];
}

// The Great Ace Attorney Chronicles (SDK 10) lists up to 10 displays before opening the default one (main+0x808f08) and does not read the list. DisplayInfo is 0x60 bytes:
//   name[0x40], bool has a layer limit at +0x40, then u64 layer count limit, largest layer width and height. One display, "Default", as Horizon lists for an application
HLE_FORCE("_ZN2nn2vi12ListDisplaysEPNS0_11DisplayInfoEi", "list displays; the host has one, \"Default\"", int, h_vi_ListDisp, void *out, int n) {
    if (n <= 0 || !out) return 0;
    uint8_t *p = out; memset(p, 0, 0x60); memcpy(p, "Default", sizeof "Default");
    uint32_t tier = dm_sdk_ounce() ? vi_max_tier() : 1;
    p[0x40] = 1; uint64_t lim[3] = {1, vi_tiers[tier][0], vi_tiers[tier][1]}; memcpy(p + 0x48, lim, sizeof lim);
    return 1;
}
HLE_FORCE("_ZN2nn2vi12DestroyLayerEPNS0_5LayerE", "destroy layer; host static object", void, h_vi_DestroyLayer, void *layer) { (void)layer; }
HLE_FORCE("_ZN2nn2vi12CloseDisplayEPNS0_7DisplayE", "close display; host static object", void, h_vi_CloseDisp, void *disp) { (void)disp; }
HLE_FORCE("_ZN2nn2vi8FinalizeEv", "display service shutdown; the host has no vi service", void, h_vi_Fini, void) {}

// ---------- Switch 2 SDKs: HDR, VRR and extended swap intervals ----------
// The SDK's versions check the display against its own default display object and forward the layer to vi2, whose layer object the host never made (Donkey Kong Bananza: a call
// through null from SetLayerNextHdrContentGamutMetadata, main+0x2036f4). The host's output is SDR: no HDR output, and the layer metadata has
// nothing to apply to. HdrOutputFormat 0 is SDR; paper white is the BT.2408 reference, 203 nits, read only when HDR is on
HLE_FORCE("_ZN2nn2vi21QueryDisplayHdrStatusEPbPNS0_15HdrOutputFormatEPtPKNS0_7DisplayE", "display HDR status: SDR output (the host presents SDR)", Result, h_vi_HdrStatus,
          uint8_t *on, uint32_t *fmt, uint16_t *peak, const void *disp) {
    (void)disp; if (on) *on = 0; if (fmt) *fmt = 0; if (peak) *peak = 0; return RES_OK; }
HLE_FORCE("_ZN2nn2vi25QueryDisplayHdrPaperWhiteEPtPKNS0_7DisplayE", "display HDR paper white: 203 nits (BT.2408); HDR is off", Result, h_vi_PaperWhite, uint16_t *nits, const void *disp) {
    (void)disp; if (nits) *nits = 203; return RES_OK; }
// The largest buffer the display takes: BufferMaxResolution 0 is 1280x720, 1 1920x1080, 2 2560x1440, 3 3840x2160 (Fire Emblem Fortune's Weave's tables, main+0x1abc2c0 and +0x1abc050). The SDK's version
// reads the service the host does not serve and left 0, so the game chose 720p output, its DLSS input 640x360, even docked. A Switch 2 drives a 4K TV docked and has a 1080p screen
// A game with a render_cfg row (dm/host/hle_render.c): the level that holds the player's output, at least the graphics quality's minimum. Weak default for builds without it
HLE_FORCE("_ZN2nn2vi31QueryDisplayBufferMaxResolutionEPNS0_19BufferMaxResolutionEPKNS0_7DisplayE", "the display's largest buffer: render_cfg, the handheld screen or the console's DM_DISPLAY_RES tier", Result, h_vi_MaxRes, uint32_t *res, const void *disp) {
    (void)disp; if (res) *res = vi_max_tier(); return RES_OK; }
__attribute__((weak)) int nvn_extended_pacing_available(void) { return 0; }
__attribute__((weak)) void nvn_extended_pacing_set(int fps) { (void)fps; }
HLE_FORCE("_ZN2nn2vi24QueryDisplayVrrSupportedEPbPKNS0_7DisplayE", "display VRR: the host has no verified panel VRR capability", Result, h_vi_VrrSupported, uint8_t *on, const void *disp) {
    (void)disp; if (on) *on = 0; return RES_OK; }
HLE_FORCE("_ZN2nn2vi23SetDisplayVrrCapabilityEPNS0_7DisplayEb", "display VRR capability: disabling clears the extended interval", Result, h_vi_SetVrr, void *disp, unsigned on) {
    (void)disp; if (!(on & 0xff)) nvn_extended_pacing_set(0); return RES_OK; }
// The extended swap interval expresses a presentation rate as (1, fps).
HLE_FORCE("_ZN2nn2vi28SetLayerExtendedSwapIntervalEPNS0_5LayerEii", "layer extended swap interval", Result, h_vi_ExtSwap,
          void *layer, int a, int b) {
    (void)layer;
    if (a == 1 && b > 0 && b <= 120 && nvn_extended_pacing_available()) nvn_extended_pacing_set(b);
    else nvn_extended_pacing_set(0);
    return RES_OK; }
HLE_FORCE("_ZN2nn2vi30ClearLayerExtendedSwapIntervalEPNS0_5LayerE", "layer extended swap interval cleared", Result, h_vi_ExtSwapClear, void *layer) {
    (void)layer; nvn_extended_pacing_set(0); return RES_OK; }
HLE_FORCE("_ZN2nn2vi35SetLayerNextHdrContentGamutMetadataEPNS0_5LayerENS0_15HdrContentGamutE", "layer HDR metadata: SDR output, nothing to apply", Result, h_vi_HdrGamut, void *layer, int g) {
    (void)layer; (void)g; return RES_OK; }
HLE_FORCE("_ZN2nn2vi39SetLayerNextHdrToSdrToneMappingMetadataEPNS0_5LayerENS0_14HdrToneMappingE", "layer HDR metadata: SDR output, nothing to apply", Result, h_vi_HdrToneMap, void *layer, int m) {
    (void)layer; (void)m; return RES_OK; }
HLE_FORCE("_ZN2nn2vi52SetLayerNextHdrExtendedContentLuminanceRangeMetadataEPNS0_5LayerEtt", "layer HDR metadata: SDR output, nothing to apply", Result, h_vi_HdrExtLum,
          void *layer, uint32_t lo, uint32_t hi) { (void)layer; (void)lo; (void)hi; return RES_OK; }
HLE_FORCE("_ZN2nn2vi52SetLayerNextHdrStandardContentLuminanceRangeMetadataEPNS0_5LayerEtt", "layer HDR metadata: SDR output, nothing to apply", Result, h_vi_HdrStdLum,
          void *layer, uint32_t lo, uint32_t hi) { (void)layer; (void)lo; (void)hi; return RES_OK; }
// The rest of SDK 22's layer HDR metadata calls (the Bezier tone curve and the clears): the SDK forwards them through a table its graphics system fills, which is null on the host, so
// unanswered they call through null (Mario Kart World 1.8.0 sets the curve every frame, by pull request #1116)
HLE_FORCE("_ZN2nn2vi39SetLayerNextHdrAdjustableBezierMetadataEPNS0_5LayerEfff", "layer HDR metadata: SDR output, nothing to apply", Result, h_vi_HdrBezier,
          void *layer, float a, float b, float c) { (void)layer; (void)a; (void)b; (void)c; return RES_OK; }
HLE_FORCE("_ZN2nn2vi41ClearLayerNextHdrAdjustableBezierMetadataEPNS0_5LayerE", "layer HDR metadata cleared: SDR output", Result, h_vi_HdrBezierClear, void *layer) { (void)layer; return RES_OK; }
HLE_FORCE("_ZN2nn2vi37ClearLayerNextHdrContentGamutMetadataEPNS0_5LayerE", "layer HDR metadata cleared: SDR output", Result, h_vi_HdrGamutClear, void *layer) { (void)layer; return RES_OK; }
HLE_FORCE("_ZN2nn2vi41ClearLayerNextHdrToSdrToneMappingMetadataEPNS0_5LayerE", "layer HDR metadata cleared: SDR output", Result, h_vi_HdrToneMapClear, void *layer) { (void)layer; return RES_OK; }
