// SPDX-License-Identifier: MIT
// Frame generation under the game's UI, and a scene cut guard for it; all off by default (nothing is created, recorded or logged while its switches are unset).
//
// A game that draws its HUD into a layer of its own and puts it over the 3D picture with one full-screen draw gives frame generation a picture without UI: the target of
// the pass before that draw, as it is at the pass's end. Two fragment shader keys name the passes, from the game's profile (game.tsv fg_ui_pre, fg_ui_layer; vka_fgprof.c)
// or the switches, which win:
//   DM_FG_UI_PRE=<hex>  the last pass before the UI composite (its colour target 0, RGBA8, is the picture without UI)
//   DM_FG_UI_COMP=<hex> the UI composite draw (its last sampled texture, RGBA8 of the same size, is the UI layer)
// (Fire Emblem Fortune's Weave: the tonemap pass writes the 8-bit picture, then fragment c478e7c70173f0b8 samples the UI layer and draws it over that picture.)
// Snapshots (a copy of each at its pass's end, into images of our own, a ring of NS frames) are taken while DM_FG_UI_SNAP=1 or DM_FG_UI=layer (live), or the
// motion-vector engine runs (fg_ui_src ndsr: also only while frame generation is on and available, and its UI layer pass is in the build and made). A frame's snapshots belong to the window texture its next pass into a presented window texture writes (FEFW copies the picture into its
// 3840x2160 window texture with fragment 262bfc7f8d45e140): the present's fence is one lower than its frame's tonemap submission, and a fence rule took the frame before.
// vka_framegen.c takes them by the window texture it presents.
//
// DM_FG_UI=layer (live): frame generation reads the picture without UI, and each generated frame gets the UI layer of the game frame it follows (frame C) put over it as the
// game does (by transmittance, the only composite: the layer's alpha is what shows through, linear out = L.rgb + base.rgb * L.a in sRGB; measured on FEFW's snapshots
// against its presented picture, 99.98 % of pixels within 1 LSB). A frame without snapshots (no such passes, another size or format) is generated from the window texture
// as before, and a change between the two is a cut.
// DM_FG_CUT=repeat (live; with the motion-vector engine also the profile's fg_feature cut): a generated frame across a scene cut (a camera jump, a menu or map opening) is
// frame C again instead. On 240x135 luma thumbnails of the two game frames A and C, A warped by C's DLSS motion vectors (none without a DLSS op): cut = (res > DM_FG_CUT_RES
// and median tile correlation < DM_FG_CUT_CORR) or mean |mv| > DM_FG_CUT_MV render pixels or (DM_FG_CUT_DLSS=1 and the DLSS op ran in one of A and C only). The
// profile's values by default (fg_tune cut_res, cut_corr, cut_mv as a fraction of the render width); DM_FG_CUT_DLSS 1. DM_FG_CUT_LOG=<n> logs the first n decisions.
// DM_FG_UI_T2T_LOG=<n> (live) logs the first n texture copies of at least 1280 pixels a side (vka_exec.c copy_t2t) and the passes into the presented window texture.
// The profile's fg_ui_src ndsr (DM_FG_UI_SRC=ndsr|keys, live): a game that draws its HUD straight into its window image after the NDSR upscaler (Xenoblade Chronicles 3 -
// Nintendo Switch 2 Edition) has no pass to name. The picture without UI is then the window rectangle the NDSR stand-in has just written (vka_draw.c calls vka_fgui_ndsr
// at each stand-in's end with the network's own output rectangle; one ring slot a frame, the window texture paired with it there), and the UI layer is derived in frame
// generation's command buffer before its first read (vka_fgui_ndsr_layer, fgui/uidiff.comp): the presented crop against that picture, pixel by pixel on the stored bits
// (vka_fgrules.h). The slot's layer is written once (its ring number, under g_mu, while the slot is pinned). "fg ui diff:" every 10 s: the UI mask's share. It needs the
// NDSR headers of interface 2 or later (the rectangles and the RGBA8 store, ndsr_spv.py): with the committed ones of interface 1, or with the game's own network
// (DM_VK_NDSR=0), there is no snapshot, and each pair shows the game frame again with the reason. A frame whose layer cannot be derived takes the path of a frame without a
// picture without UI (LSFG: the readiness check of vka_fgui_post_can applies as for the keys).
#if defined(__ANDROID__)
#include "vka.h"
#include "vk_android.h"
#if __has_include("vka_fgui_spv.h")   // made by fgui/spv.py, not in git; without it the UI layer and the cut guard are off (post_ready)
#include "vka_fgui_spv.h"
#define FGUI_SPV 1
#else
#define FGUI_SPV 0
#endif
#include "vka_fgpin.h"
#include "vka_gensnap.h"
#include "vka_fgrules.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { NS = FGP_NS, NW = 4, NK = FGP_NK, TW = 240, TH = 135 };
typedef struct { vka_img *im; VkImageView v; } oimg;
static struct { uint64_t fence, frame, n, lay_q; oimg pre, layer; int has_pre, has_layer, ndsr, a0; uint64_t pre_serial, layer_serial; } S[NS];   // ndsr: an NDSR snapshot (fg_ui_src ndsr), a0: written with alpha 0,
                                                                     // lay_q: its layer was derived for ring number lay_q (= n + 1; 0 not yet)
static struct { uint64_t frame, n; oimg mv; uint32_t iw, ih; float s[2]; int ok, rgba; } M[NS];   // the DLSS ops' motion vectors (DM_FG_CUT; rgba: an RGBA16F copy)
static struct { uint64_t serial, pre_q, mv_q, op_q; } Wm[NW]; static unsigned g_wi;   // window texture -> its frame's snapshot (q = ring number + 1; 0 = none)
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_n, g_dn;                 // snapshots / motion vector copies begun (the recording thread writes, the present thread reads under g_mu)
static fgp_state g_pin; static uint64_t g_held_fr;   // the slots frame generation's submissions read (vka_fgpin.h); the last frame that took no copy for it (under g_mu)
static _Atomic unsigned g_npin;            // pins held (g_pin's count, for vka_fgui_pinned without the lock)
static uint64_t g_nlay; static int g_badfmt, g_badfmt_vk;   // layers snapped; the pre-UI target / UI layer refused for its format (1 / 2, until that one passes again) and the VkFormat (vka_fgui_nopre; under g_mu)
static uint64_t g_badfmt_tex, g_badfmt_img;   // the refused one's texture (pre-UI: serial; UI layer: texture ID) and its image's serial (a shared image has another's)
static vka_img *g_pass_c0; static int g_pass_pre, g_pass_comp, g_layer_tid;   // the pass in progress (recording thread)
static VkFormat g_pass_fmt; static uint64_t g_pass_tex;   // the pre-UI target's format as the pass writes it and its texture's serial (vka_draw.c vka_rp_att_fmt)
static _Atomic uint64_t g_win[2];          // the last presented window texture serials (vka_fgui_note_present)

uint64_t vka_frame(void); uint64_t now_ns(void);
VkFormat vka_rp_att_fmt(const vka_img *im, uint64_t *tex);   // vka_draw.c
// The switches, as one snapshot both threads read (vka_gensnap.h): built whole when vka_env_gen moved, and the changes logged once, by the thread that built it. keys()
// is never called under g_mu
typedef struct { uint32_t gen; uint64_t kpre, kcomp; int on, lay, cut, log, ndsr, alpha; } fgui_keys;
static void keys_build(fgui_keys *n, const fgui_keys *was) {
    char b[64]; const vka_fgprof *FP = vka_fgprof_get();
    n->kpre = vka_env_str("DM_FG_UI_PRE", b, sizeof b) ? strtoull(b, NULL, 16) : FP->ui_pre;
    n->kcomp = vka_env_str("DM_FG_UI_COMP", b, sizeof b) ? strtoull(b, NULL, 16) : FP->ui_layer;
    int layer = vka_env_str("DM_FG_UI", b, sizeof b) && !strcmp(b, "layer"), mv = vka_fgmv_wanted();   // (vka_fgmv.c's own snapshot: its lock after keys_mu, never the other way)
    if (mv) layer = 1;   // the motion-vector engine runs on the picture without UI
    n->ndsr = vka_env_str("DM_FG_UI_SRC", b, sizeof b) ? !strcmp(b, "ndsr") : FP->ui_src;   // fg_ui_src ndsr: the snapshots at the NDSR stand-in (the keys are not used)
    n->alpha = VKA_ENV("DM_FG_UI_ALPHA", FP->ui_alpha);   // fg_ui_alpha 1: the UI layer's alpha from the window's (vka_draw.c writes it 0 at SGSR)
    int want = layer || VKA_ENV("DM_FG_UI_SNAP", 0);
    n->on = want && (n->ndsr ? FGUI_SPV : n->kpre && n->kcomp); n->lay = layer && n->on;   // (fg_ui_src ndsr without the UI shaders: no layer pass, nothing taken)
    n->cut = vka_env_str("DM_FG_CUT", b, sizeof b) ? !strcmp(b, "repeat") : mv && (FP->features & VKA_FGF_CUT);
    n->log = VKA_ENV("DM_FG_UI_T2T_LOG", 0);
    if (n->on != was->on || (n->on && n->ndsr != was->ndsr)) {
        if (n->ndsr) VLOG("fg ui: snapshots %s (fg_ui_src ndsr: the window rectangle at the NDSR stand-in, the UI layer by difference; alpha %s)", n->on ? "on" : "off", n->alpha == 1 ? "from the window (fg_ui_alpha 1)" : "opaque");
        else VLOG("fg ui: snapshots %s (pre-UI pass fragment %016llx, UI composite fragment %016llx)", n->on ? "on" : "off", (unsigned long long)n->kpre, (unsigned long long)n->kcomp);
        static int told; if (n->on && n->ndsr && vka_ndsr_abi() < 2 && !told++)   // (decided by the build: without the rectangles no stand-in writes an RGBA8 window)
            VRED("fg ui: fg_ui_src ndsr is off: the NDSR headers are of interface %d, without the network's rectangles (dm/gfx/vk_android/ndsr_spv.py regenerates them)", vka_ndsr_abi());
    }
    if (n->lay != was->lay) VLOG("fg ui: frame generation under the UI %s", n->lay ? "on (DM_FG_UI=layer)" : "off");
    if (n->cut != was->cut) VLOG("fg cut: scene cut guard %s", n->cut ? "on (DM_FG_CUT=repeat or the profile's cut rule)" : "off");
}
VKA_GENSNAP(keys, fgui_keys, keys_build, vka_env_gen)
int vka_fgui_on(void) { return keys()->on; }
int vka_fgui_layer(void) { return keys()->lay; }
int vka_fgui_cut(void) { return keys()->cut; }

// An image of our own with a view (as vka_framegen.c out_new); 0 on failure
static int oimg_new(oimg *o, uint32_t w, uint32_t h, VkFormat fmt, uint64_t serial) {
    vka_img *im = calloc(1, sizeof *im);
    if (!im) return 0;
    im->serial = serial; im->refs = 1; im->inited = 1; im->gpu_owned = 1;
    im->f = (vka_fmt){fmt, fmt, 0, 0, fmt == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4, 1, 1};
    im->d.target = NVN_TEXTURE_TARGET_2D; im->d.width = w; im->d.height = h;
    im->usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    im->aspect = VK_IMAGE_ASPECT_COLOR_BIT; im->w = w; im->h = h; im->depth = im->layers = im->levels = im->samples = 1;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fmt, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = im->usage};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &im->img);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, im->img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &im->m.dm);
    if (!r) r = vk.vkBindImageMemory(V.dev, im->img, im->m.dm, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = im->img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r) r = vk.vkCreateImageView(V.dev, &vi, NULL, &o->v);
    if (r) { VRED("fg ui: image %ux%u VkFormat %d: %d", w, h, fmt, r); o->v = VK_NULL_HANDLE; vka_tex_drop(im); return 0; }
    o->im = im; return 1;
}
static void oimg_free(oimg *o) { if (o->v) vk.vkDestroyImageView(V.dev, o->v, NULL); if (o->im) vka_tex_drop(o->im); o->v = VK_NULL_HANDLE; o->im = NULL; }
static void general(VkCommandBuffer cb, VkImage img) {   // a new image's layout
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

// The copy of a game image's level 0 / layer 0 into ours (32-bit texels on both sides: a bit copy, also from an sRGB format; or 64-bit texels into the same format)
static int snap(VkCommandBuffer cb, const vka_img *src, oimg *dst, VkFormat fmt, uint64_t serial) {
    int same8 = src && src->f.bpb == 8 && src->f.vk == fmt;   // (64-bit texels into the same format: RGBA16F motion vectors, whose .xy the cut guard reads)
    if (!src || src->aspect != VK_IMAGE_ASPECT_COLOR_BIT || (src->f.bpb != 4 && !same8) || src->f.bw > 1 || src->samples != 1 || !src->img) return 0;
    uint32_t lv = 0; if (!vka_img_lv(src, &lv) || lv) return 0;
    if (dst->im && (dst->im->w != src->w || dst->im->h != src->h || dst->im->f.vk != fmt)) oimg_free(dst);   // (a size change: never of a pinned slot, so no frame generation submission reads it; the replay's own uses are behind its fences)
    if (!dst->im) { if (!oimg_new(dst, src->w, src->h, fmt, serial)) return 0; general(cb, dst->im->img); }
    VkImageCopy c = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {src->w, src->h, 1}};
    vk.vkCmdCopyImage(cb, src->img, VK_IMAGE_LAYOUT_GENERAL, dst->im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    return 1;
}

// The pre-UI and layer formats the composite reads: the format the pass writes / the composite samples, not the image's own. Textures of one storage and shape may
// share an image of another format of the same texel size (vka_tex.c same_shape); its bits are then RGBA8 texels, and snap() copies them as they are
static int rgba8(VkFormat f) { return f == VK_FORMAT_R8G8B8A8_UNORM || f == VK_FORMAT_R8G8B8A8_SRGB; }
// The pre-UI target (1) or the UI layer (2) refused for its format: the reason vka_fgui_nopre gives until that one passes again ([RED] the first 4 times it starts)
static void bad_fmt(int what, VkFormat f, uint64_t tex, uint64_t img) {
    pthread_mutex_lock(&g_mu); int was = g_badfmt; g_badfmt = what; g_badfmt_vk = f; g_badfmt_tex = tex; g_badfmt_img = img; pthread_mutex_unlock(&g_mu);
    static int told[3]; if (was != what && told[what]++ < 4)
        VRED("fg ui: the %s (%s %llu, image serial %llu) is VkFormat %d, not RGBA8: no picture without UI", what == 1 ? "pre-UI target" : "UI layer",
             what == 1 ? "texture serial" : "texture ID", (unsigned long long)tex, (unsigned long long)img, f);
}
static void held_log(const char *what, unsigned k, uint64_t n) {   // a slot frame generation still reads was not rewritten (logged the 1st, 2nd, 4th, 8th ... time)
    if (n & (n - 1)) return;
    VLOG("fg ui: %s slot %u still read by frame generation: no copy this frame (%llu so far; the present runs behind the game)", what, k, (unsigned long long)n);
}
// The recording thread: each draw (vka_draw.c), each texture binding of a fragment shader (vka_draw.c stage_writes), each pass end (vka_draw.c vka_rp_end)
void vka_fgui_draw(uint64_t fkey, vka_img *c0) {
    const fgui_keys *K = keys(); if (!K->on || K->ndsr || !fkey) return;
    if (fkey == K->kpre) { g_pass_pre = 1; g_pass_c0 = c0; g_pass_fmt = c0 ? vka_rp_att_fmt(c0, &g_pass_tex) : VK_FORMAT_UNDEFINED; }
    else if (fkey == K->kcomp) g_pass_comp = 1;
}
void vka_fgui_tex(uint64_t key, int tid) { const fgui_keys *K = keys(); if (K->on && !K->ndsr && key == K->kcomp && tid) g_layer_tid = tid; }
void vka_fgui_pass_end(VkCommandBuffer cb) {
    const fgui_keys *K = keys();
    if (!g_pass_pre && !g_pass_comp) return;
    int pre = g_pass_pre, comp = g_pass_comp; vka_img *c0 = g_pass_c0; VkFormat cf = g_pass_fmt; uint64_t ct = g_pass_tex; g_pass_pre = g_pass_comp = 0; g_pass_c0 = NULL;
    if (!K->on || !cb) return;
    uint64_t fr = vka_frame(), fe = vka_exec_cur_fence();
    if (pre && c0 && !rgba8(cf)) { bad_fmt(1, cf, ct, c0->serial); pre = 0; }   // (a target written in another format would be read as RGBA8: no snapshot)
    if (pre && c0) {   // (a slot frame generation still reads is neither rewritten nor resized: no snapshot this frame, which is then generated from its window texture)
        pthread_mutex_lock(&g_mu); unsigned k = (unsigned)(g_n % NS); int free_ = fgp_may_write(&g_pin, FGP_SNAP, k); uint64_t held = g_pin.held[FGP_SNAP];
        if (free_) { S[k].has_pre = S[k].has_layer = 0; S[k].ndsr = 0; } else g_held_fr = fr;   // (taken as not ready while it is rewritten)
        if (g_badfmt == 1) g_badfmt = 0;
        pthread_mutex_unlock(&g_mu);
        if (!free_) { held_log("snapshot", k, held); pre = 0; }
    }
    if (pre && c0) {
        unsigned k = (unsigned)(g_n % NS);   // (g_n: written by this thread only)
        vka_barrier(cb);
        int ok = snap(cb, c0, &S[k].pre, VK_FORMAT_R8G8B8A8_UNORM, 0xF6100000ull + k);
        vka_barrier(cb);
        pthread_mutex_lock(&g_mu); S[k].fence = fe; S[k].frame = fr; S[k].n = g_n; S[k].has_pre = ok; S[k].pre_serial = c0->serial; g_n++; pthread_mutex_unlock(&g_mu);
        static int told; if (!told && ok) { told = 1; VLOG("fg ui: first pre-UI snapshot: texture serial %llu (image serial %llu) %ux%u VkFormat %d, frame %llu fence %llu", (unsigned long long)ct, (unsigned long long)c0->serial, c0->w, c0->h, cf, (unsigned long long)fr, (unsigned long long)fe); }
        if (!ok) { static int bad; if (!bad++) VRED("fg ui: the pre-UI target (serial %llu, VkFormat %d, %u bytes a texel) cannot be copied: no snapshot", (unsigned long long)c0->serial, c0->f.vk, c0->f.bpb); }
    }
    if (comp) {
        // (the last snapshot, of this frame; a second composite pass in the frame does not rewrite a layer that frame generation reads)
        pthread_mutex_lock(&g_mu); int have = g_n > 0; unsigned k = (unsigned)((g_n + NS - 1) % NS); int same = have && S[k].frame == fr && S[k].has_pre && fgp_may_write(&g_pin, FGP_SNAP, k);
        if (same) S[k].has_layer = 0;
        pthread_mutex_unlock(&g_mu);
        if (!same) return;
        vka_img *L = g_layer_tid ? vka_tex_id_img(g_layer_tid, cb) : NULL;
        VkFormat lf = L ? vka_tex_id_vkfmt(g_layer_tid) : VK_FORMAT_UNDEFINED;   // (the texture's own format, as the composite samples it)
        vka_barrier(cb);
        if (L && !rgba8(lf)) { bad_fmt(2, lf, (uint64_t)g_layer_tid, L->serial); return; }
        int ok = L && L->w == S[k].pre.im->w && L->h == S[k].pre.im->h && snap(cb, L, &S[k].layer, VK_FORMAT_R8G8B8A8_UNORM, 0xF6200000ull + k);
        vka_barrier(cb);
        pthread_mutex_lock(&g_mu); S[k].has_layer = ok; S[k].layer_serial = L ? L->serial : 0; if (ok) g_nlay++; if (g_badfmt == 2) g_badfmt = 0; pthread_mutex_unlock(&g_mu);
        static int told; if (!told && ok) { told = 1; VLOG("fg ui: first UI layer snapshot: serial %llu %ux%u VkFormat %d (texture ID %d), frame %llu fence %llu", (unsigned long long)L->serial, L->w, L->h, lf, g_layer_tid, (unsigned long long)fr, (unsigned long long)fe); }
        if (!ok) { static int bad; if (bad++ < 4) VRED("fg ui: UI layer (texture ID %d, %s) not snapped", g_layer_tid, L ? "other size or format" : "no image"); }
    }
}

// fg_ui_src ndsr, the recording thread: the NDSR stand-in (vka_draw.c) has written rectangle rc (x, y, w, h, the network's own output rectangle) of window image b (layout
// lb). That rectangle is this frame's picture without UI: copied into the ring (one slot a frame: a second stand-in in the frame rewrites the same slot when no submission
// reads it), the slot's layer image made at its size (written later, vka_fgui_ndsr_layer), and the window texture paired with the frame here, as a pass into it would.
// rects: the NDSR headers give the network's rectangles (interface 2 or later); without them rc is the whole texture, not what the network writes, and nothing is taken
static void win_map(uint64_t serial); static void diff_reset(void);
static int diff_ready(void);
// The UI layer pass is there: frame generation's UI shaders in the build and the pass's pipeline made (at the first call; vka_draw.c asks before the stand-in)
int vka_fgui_ndsr_pass(void) { return FGUI_SPV && diff_ready(); }
int vka_fgui_ndsr_route(int *alpha) { const fgui_keys *K = keys(); *alpha = K->alpha; return K->on && K->ndsr && vka_fgui_ndsr_pass(); }   // (vka_draw.c, before the stand-in)
void vka_fgui_ndsr(VkCommandBuffer cb, const vka_img *b, VkImageLayout lb, const int *rc, int rects, int a0) {   // a0: the stand-in wrote alpha 0 (fgr_ui_alpha)
    const fgui_keys *K = keys(); if (!K->on || !K->ndsr || !cb || !b || !b->img || !rc || !vka_fg_on() || !vka_fgui_ndsr_pass()) return;   // (frame generation off or unavailable, or no layer pass: nothing recorded)
    if (!rects) return;   // (headers of interface 1: keys_build said so once)
    uint32_t cw, ch; if (!fgr_snap_rect(b->w, b->h, rc[0], rc[1], rc[2], rc[3], &cw, &ch)) { VRED_ONCE("fg ui: the NDSR stand-in wrote %dx%d at %d,%d: fg_ui_src ndsr takes a rectangle from 0,0 only", rc[2], rc[3], rc[0], rc[1]); return; }
    if (!rgba8(b->f.vk) || b->aspect != VK_IMAGE_ASPECT_COLOR_BIT || b->samples > 1 || !(b->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) { bad_fmt(1, b->f.vk, b->serial, b->serial); return; }
    uint64_t fr = vka_frame(), fe = vka_exec_cur_fence();
    pthread_mutex_lock(&g_mu);
    unsigned last = (unsigned)((g_n + NS - 1) % NS); int again = g_n > 0 && S[last].ndsr && S[last].frame == fr;   // (the frame's slot already: rewritten in place)
    unsigned k = again ? last : (unsigned)(g_n % NS); int free_ = fgp_may_write(&g_pin, FGP_SNAP, k); uint64_t held = g_pin.held[FGP_SNAP];
    if (free_) { S[k].has_pre = S[k].has_layer = 0; S[k].lay_q = 0; S[k].ndsr = 0; } else g_held_fr = fr;
    if (g_badfmt == 1) g_badfmt = 0;
    pthread_mutex_unlock(&g_mu);
    if (!free_) { held_log("snapshot", k, held); return; }
    int ok = 1;
    if (S[k].pre.im && (S[k].pre.im->w != cw || S[k].pre.im->h != ch)) oimg_free(&S[k].pre);   // (a size change: never of a pinned slot)
    if (S[k].layer.im && (S[k].layer.im->w != cw || S[k].layer.im->h != ch)) oimg_free(&S[k].layer);
    if (!S[k].pre.im) { ok = oimg_new(&S[k].pre, cw, ch, VK_FORMAT_R8G8B8A8_UNORM, 0xF6100000ull + k); if (ok) general(cb, S[k].pre.im->img); }
    if (ok && !S[k].layer.im) { ok = oimg_new(&S[k].layer, cw, ch, VK_FORMAT_R8G8B8A8_UNORM, 0xF6200000ull + k); if (ok) general(cb, S[k].layer.im->img); }
    if (ok) {
        vka_barrier(cb);
        VkImageCopy c = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {cw, ch, 1}};   // (the rectangle from 0,0: a bit copy, RGBA8)
        vk.vkCmdCopyImage(cb, b->img, lb, S[k].pre.im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        vka_barrier(cb);
    }
    pthread_mutex_lock(&g_mu);
    S[k].fence = fe; S[k].frame = fr; S[k].has_pre = ok; S[k].ndsr = ok; S[k].a0 = ok && a0; S[k].pre_serial = b->serial; S[k].layer_serial = 0;   // (a0: one answer for the frame's layer)
    if (!again) { S[k].n = g_n; g_n++; }
    pthread_mutex_unlock(&g_mu);
    if (ok) win_map(b->serial);
    static int told; if (!told && ok) { told = 1; VLOG("fg ui: first NDSR pre-UI snapshot: window serial %llu (%ux%u VkFormat %d), rectangle %ux%u from 0,0, frame %llu fence %llu", (unsigned long long)b->serial, b->w, b->h, b->f.vk, cw, ch, (unsigned long long)fr, (unsigned long long)fe); }
    if (!ok) { static int bad; if (!bad++) VRED("fg ui: NDSR snapshot images of %ux%u could not be made: no picture without UI", cw, ch); }
}

// The DLSS op (vka_exec.c, FSR 3.1 path): its motion vectors (RG16F, raw * scale = render pixels) for the cut guard
void vka_fgui_dlss(VkCommandBuffer cb, vka_img *m, int iw, int ih, const float *scale) {
    const fgui_keys *K = keys(); if (!K->cut || !m || !cb) return;
    int kind = fgr_mv_kind(m->f.vk);   // (vka_fgrules.h: 1 RG16F, 2 RGBA16F)
    if (!kind) { VRED_ONCE("fg cut: motion vectors in VkFormat %d, not RG16F or RGBA16F: the cut guard runs without them", m->f.vk); return; }
    uint64_t fr = vka_frame();
    pthread_mutex_lock(&g_mu); unsigned k = (unsigned)(g_dn % NS); int free_ = fgp_may_write(&g_pin, FGP_MV, k); uint64_t held = g_pin.held[FGP_MV]; if (free_) M[k].ok = 0; pthread_mutex_unlock(&g_mu);
    if (!free_) { held_log("motion vector", k, held); return; }   // (a slot frame generation still reads: no copy this frame)
    vka_barrier(cb);
    int ok = snap(cb, m, &M[k].mv, kind == 2 ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R16G16_SFLOAT, 0xF6300000ull + k);
    { static int told; if (ok && kind == 2 && !told++) VLOG("fg cut: motion vectors RGBA16F (VkFormat %d): copied as they are, the cut guard reads their .xy", m->f.vk); }
    vka_barrier(cb);
    pthread_mutex_lock(&g_mu);
    M[k].n = g_dn; M[k].frame = fr; M[k].ok = ok; M[k].rgba = kind == 2; g_dn++;
    M[k].iw = iw > 0 && (uint32_t)iw <= m->w ? (uint32_t)iw : m->w; M[k].ih = ih > 0 && (uint32_t)ih <= m->h ? (uint32_t)ih : m->h;
    M[k].s[0] = scale && scale[0] ? scale[0] : 1; M[k].s[1] = scale && scale[1] ? scale[1] : 1;
    pthread_mutex_unlock(&g_mu);
}

// A pass into a presented window texture (vka_draw.c): that texture shows this frame, so this frame's snapshots go with it
static void win_map(uint64_t serial) {
    uint64_t fr = vka_frame(), pq = 0, mq = 0;
    pthread_mutex_lock(&g_mu);
    for (uint64_t q = g_n; q > 0 && q + NS > g_n + 1; q--) { unsigned k = (unsigned)((q - 1) % NS); if (S[k].n == q - 1 && S[k].has_pre && S[k].frame == fr) { pq = q; break; } }
    for (uint64_t q = g_dn; q > 0 && q + NS > g_dn + 1; q--) { unsigned k = (unsigned)((q - 1) % NS); if (M[k].n == q - 1 && M[k].ok && M[k].frame == fr) { mq = q; break; } }
    unsigned i = 0; while (i < NW && Wm[i].serial != serial) i++;
    if (i == NW) i = g_wi++ % NW;
    Wm[i].serial = serial; Wm[i].pre_q = pq; Wm[i].mv_q = mq; Wm[i].op_q = vka_fgmv_op_q(fr);   // the frame's op pass (vka_fgmv.c)
    pthread_mutex_unlock(&g_mu);
    static int told; if (!told && (pq || mq)) { told = 1; VLOG("fg ui: window texture serial %llu written in frame %llu: snapshot %llu, motion vectors %llu", (unsigned long long)serial, (unsigned long long)fr, (unsigned long long)pq, (unsigned long long)mq); }
}

// The present thread: the snapshots of the frame that wrote this window texture, pinned for frame generation's command slot fk: the recording thread neither rewrites
// nor resizes them until vka_fgui_unpin(fk) (after that slot's fence). Returns whether there is any
int vka_fgui_take(uint64_t serial, vka_fgui_frame *u, unsigned fk) {
    memset(u, 0, sizeof *u);
    const fgui_keys *K = keys(); if (!K->on && !K->cut) return 0;
    const int ndsr = K->on && K->ndsr;
    pthread_mutex_lock(&g_mu);
    for (unsigned i = 0; i < NW; i++) {
        if (Wm[i].serial != serial || !serial) continue;
        uint64_t q = Wm[i].pre_q;
        if (q && q + NS > g_n + 1) {   // (not the oldest slot: the recording thread may be rewriting it)
            unsigned k = (unsigned)((q - 1) % NS);
            if (S[k].n == q - 1 && S[k].has_pre && (S[k].has_layer || (ndsr && S[k].ndsr)) && fgp_pin(&g_pin, fk, FGP_SNAP, k)) {   // (an NDSR snapshot: its layer is written before its first read)
                u->pre = S[k].pre.im->img; u->layer = S[k].layer.im->img; u->pre_v = S[k].pre.v; u->layer_v = S[k].layer.v; u->w = S[k].pre.im->w; u->h = S[k].pre.im->h;
                u->sfence = S[k].fence; u->pre_serial = S[k].pre_serial; u->layer_serial = S[k].layer_serial; u->pre_q = q; u->has_ui = 1;
            }
        }
        u->op_q = Wm[i].op_q;
        q = Wm[i].mv_q;
        if (q && q + NS > g_dn + 1) {
            unsigned k = (unsigned)((q - 1) % NS);
            if (M[k].n == q - 1 && M[k].ok && fgp_pin(&g_pin, fk, FGP_MV, k)) { u->mv_v = M[k].mv.v; u->mw = M[k].iw; u->mh = M[k].ih; u->mvs[0] = M[k].s[0]; u->mvs[1] = M[k].s[1]; u->has_mv = 1; u->mv_rgba = M[k].rgba; }
        }
        break;
    }
    atomic_store(&g_npin, fgp_pinned(&g_pin));
    pthread_mutex_unlock(&g_mu);
    return u->has_ui || u->has_mv || u->op_q;
}
// Frame generation's command slot fk is done (its fence; or it never went to the queue): the snapshots it read may be rewritten. A second call releases nothing
void vka_fgui_unpin(unsigned fk) { pthread_mutex_lock(&g_mu); fgp_unpin(&g_pin, fk); atomic_store(&g_npin, fgp_pinned(&g_pin)); pthread_mutex_unlock(&g_mu); }
unsigned vka_fgui_pinned(void) { return atomic_load_explicit(&g_npin, memory_order_relaxed); }   // pins held (vka_framegen.c polls its fences only then)

// The present thread (vka_fgmv.c, a snapshot read in place again by a later submission): pin the pre-UI snapshot of ring number q (vka_fgui_frame pre_q) and its UI layer
// for frame generation's command slot fk while the ring still holds them with margin slots before the recording thread comes back to them (margin 1: vka_fgui_take's
// test). 0: gone, being rewritten, or fk's pin list is full. The slot is named by its ring number, not by its image (a driver may reuse a destroyed image's handle)
int vka_fgui_pin_q(unsigned fk, uint64_t q, unsigned margin) {
    int ok = 0; const fgui_keys *K = keys(); const int ndsr = K->on && K->ndsr;   // (keys() before the lock)
    pthread_mutex_lock(&g_mu);
    unsigned k = q ? fgp_slot(q) : 0;
    if (fgp_live(q, g_n, margin) && S[k].n == q - 1 && S[k].has_pre && (S[k].has_layer || (ndsr && S[k].ndsr && S[k].lay_q == q))) ok = fgp_pin(&g_pin, fk, FGP_SNAP, k);   // (ndsr: only once its layer is written)
    atomic_store(&g_npin, fgp_pinned(&g_pin));
    pthread_mutex_unlock(&g_mu);
    return ok;
}

// Why this frame has no picture without UI for the motion-vector engine (its status reason; the present thread): w x h the window crop it would replace
static char g_ndsr_why[160];   // fg_ui_src ndsr: why the last frame's layer was not derived (under g_mu; "" none)
void vka_fgui_nopre(const vka_fgui_frame *u, uint32_t w, uint32_t h, char *b, size_t n) {
    const fgui_keys *K = keys();
    if (K->ndsr) {   // fg_ui_src ndsr: the NDSR stand-in's snapshots
        pthread_mutex_lock(&g_mu); uint64_t np = g_n, hf = g_held_fr; int bad = g_badfmt, bad_vk = g_badfmt_vk; char why[160]; memcpy(why, g_ndsr_why, sizeof why); pthread_mutex_unlock(&g_mu);
        unsigned long long fr = (unsigned long long)vka_frame();
        if (vka_ndsr_abi() < 2) snprintf(b, n, "the NDSR headers are of interface %d, without the network's rectangles (fg_ui_src ndsr; ndsr_spv.py regenerates them)", vka_ndsr_abi());
        else if (!vka_fgui_ndsr_pass()) snprintf(b, n, "%s", FGUI_SPV ? "the UI layer pass could not be made (fg_ui_src ndsr)" : "frame generation's UI shaders are not in this build (fg_ui_src ndsr; fgui/spv.py)");
        else if (bad == 1) snprintf(b, n, "the window image the NDSR stand-in wrote is VkFormat %d, not RGBA8 (fg_ui_src ndsr)", bad_vk);
        else if (!np) snprintf(b, n, "no NDSR stand-in wrote the window in %llu frames (fg_ui_src ndsr: the game's network runs with DM_VK_NDSR=0, or the network is not replaced)", fr);
        else if (why[0]) snprintf(b, n, "%s (fg_ui_src ndsr)", why);
        else if (u && u->has_ui && (u->w != w || u->h != h)) snprintf(b, n, "it is %ux%u, the window's picture %ux%u (fg_ui_src ndsr)", u->w, u->h, w, h);
        else if (!(u && u->has_ui) && hf && fr - hf <= 2) snprintf(b, n, "%s", "its snapshot slot was still read by frame generation (the present runs behind the game)");
        else snprintf(b, n, "%s", u && u->has_ui ? "the window's picture is cropped at an offset (fg_ui_src ndsr)" : "no NDSR snapshot for this frame's window texture (fg_ui_src ndsr)");
        return;
    }
    if (!K->kpre || !K->kcomp) { snprintf(b, n, "%s", "the game's profile names no pre-UI pass and UI layer (fg_ui_pre, fg_ui_layer; DM_FG_UI_PRE, DM_FG_UI_COMP)"); return; }
    pthread_mutex_lock(&g_mu); uint64_t np = g_n, nl = g_nlay, hf = g_held_fr, bad_t = g_badfmt_tex, bad_i = g_badfmt_img; int bad = g_badfmt, bad_vk = g_badfmt_vk; pthread_mutex_unlock(&g_mu);
    unsigned long long fr = (unsigned long long)vka_frame();
    if (bad) snprintf(b, n, "the %s (%s %llu, image serial %llu) is VkFormat %d, not RGBA8", bad == 1 ? "pre-UI target" : "UI layer", bad == 1 ? "texture serial" : "texture ID",
                      (unsigned long long)bad_t, (unsigned long long)bad_i, bad_vk);
    else if (!np) snprintf(b, n, "the pre-UI pass key %016llx never matched in %llu frames", (unsigned long long)K->kpre, fr);
    else if (!nl) snprintf(b, n, "the UI composite key %016llx never matched in %llu frames", (unsigned long long)K->kcomp, fr);
    else if (u && u->has_ui && (u->w != w || u->h != h)) snprintf(b, n, "it is %ux%u, the window's picture %ux%u", u->w, u->h, w, h);
    else if (!(u && u->has_ui) && hf && fr - hf <= 2) snprintf(b, n, "%s", "its snapshot slot was still read by frame generation (the present runs behind the game)");
    else snprintf(b, n, "%s", u && u->has_ui ? "the window's picture is cropped at an offset" : "no snapshot for this frame's window texture");
}

// ---------- The cut guard and the UI over the generated frames (compute, after the chain's generation; vka_framegen.c) ----------
enum { OFF_TILE = 259328, OFF_RES = 264704, BUF_SIZE = 264768 };   // thumbnails 2 x 240 x 135 floats, tiles 144 x 9, result 6 (256-aligned)
static struct {
    int state, mv_ok; VkDescriptorSetLayout dsl; VkPipelineLayout lay; VkPipeline p[4];   // thumb, tile, decide, out
    struct { VkBuffer b, hb; VkDeviceMemory m, hm; float *map; int used, flags, ts, fill; uint64_t count; } k[NK];   // b: device local (the passes), hb: the result for the CPU; fill: its first clear not yet recorded
    PFN_vkCmdWriteTimestamp wr; PFN_vkCmdResetQueryPool rs; PFN_vkGetQueryPoolResults get; VkQueryPool qp; int tq; double tick, tsum[4], tt0; uint32_t tn;   // DM_VK_FG_GPUTIME: the passes' GPU time
    struct { VkImage img; VkImageView v; } iv[4]; unsigned ivn;
    oimg dmv; int dmv_new; uint64_t n, cuts, forced, logged;   // dmv_new: the stand-in's first layout not yet recorded
    int t16st, use16; VkPipeline p16;   // the tile pass for RGBA16F motion vectors (tile.comp -DMV_RGBA16F; made at its first use): state, whether this check uses it
    int failed;   // a composite or its readiness check failed: no picture without UI for LSFG until the chain is made again (vka_fgui_post_reset)
    VkDescriptorSetLayout tdsl; VkPipelineLayout tlay; VkPipeline tp; VkSampler ls;   // thumb2.comp (16 bilinear taps a thumb pixel)
    int th_ok, th_k; uint64_t th_count; uint32_t th_w, th_h;   // C's thumbnail of the last cut check: the next pair's A (slot th_k, count th_count, picture size)
} P;
typedef struct { uint32_t W, H, off, bw, bh, st; } pct;   // st: thumb2.comp's tap step (2: 16 taps a block, 4: 4)
typedef struct { uint32_t W, H, iw, ih; float mvx, mvy, t_res, t_corr, t_mv; uint32_t flags; } pcon;

static int post_ready(void) {
    if (P.state) return P.state > 0;
    P.state = -1;
#if !FGUI_SPV   // a build without the generated header: nothing is made
    VRED("fg ui: the shaders are not in this build (vka_fgui_spv.h, made by fgui/spv.py): frame generation under the UI and the cut guard are off");
    return 0;
#else
    if (!V.push_desc || !vk.vkCmdPushDescriptorSetKHR) { VRED("fg ui: no push descriptors: frame generation under the UI and the cut guard are off"); return 0; }
    VkDescriptorSetLayoutBinding b[8];
    for (uint32_t i = 0; i < 8; i++) b[i] = (VkDescriptorSetLayoutBinding){i, i == 2 || i == 4 || i == 6 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 8, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pcon)};
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &P.dsl);
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &P.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &P.lay);
    const uint32_t *code[4] = {vka_fgui_thumb_spv, vka_fgui_tile_spv, vka_fgui_decide_spv, vka_fgui_out_spv};
    size_t size[4] = {sizeof vka_fgui_thumb_spv, sizeof vka_fgui_tile_spv, sizeof vka_fgui_decide_spv, sizeof vka_fgui_out_spv};
    for (int k = 0; k < 4 && !r; k++) {
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size[k], .pCode = code[k]}; VkShaderModule m = VK_NULL_HANDLE;
        r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}, .layout = P.lay};
        if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &P.p[k]);
        if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
    }
    {   // the thumbnail of one picture by bilinear taps (thumb2.comp)
        VkDescriptorSetLayoutBinding tb[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
        VkDescriptorSetLayoutCreateInfo tl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 2, .pBindings = tb};
        VkPushConstantRange tpc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pct)};
        if (!r) r = vk.vkCreateDescriptorSetLayout(V.dev, &tl, NULL, &P.tdsl);
        VkPipelineLayoutCreateInfo tli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &P.tdsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &tpc};
        if (!r) r = vk.vkCreatePipelineLayout(V.dev, &tli, NULL, &P.tlay);
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_fgui_thumb2_spv, .pCode = vka_fgui_thumb2_spv}; VkShaderModule m = VK_NULL_HANDLE;
        if (!r) r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}, .layout = P.tlay};
        if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &P.tp);
        if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxAnisotropy = 1};
        if (!r) r = vk.vkCreateSampler(V.dev, &si, NULL, &P.ls);
    }
    if (r) { VRED("fg ui: pipelines %d: frame generation under the UI and the cut guard are off", r); return 0; }
    VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_R16G16_SFLOAT, &fp);
    P.mv_ok = !!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
    vk.vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_R8G8B8A8_UNORM, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) { VRED("fg ui: RGBA8 is no storage image here: off"); return 0; }
    VLOG("fg ui: UI layer / cut guard pipelines ready%s", P.mv_ok ? "" : " (RG16F is no storage image here: the cut guard runs without motion vectors)");
    P.state = 1; return 1;
#endif
}
// All or nothing: the buffer is made in locals and given to the caller only when it is bound (and mapped). After a failure, what was made is destroyed and the
// caller's handles stay as they were (null), so a later try starts again from the start and no pass records against an unbound buffer
static int buf_new(VkDeviceSize size, VkMemoryPropertyFlags want, VkBufferUsageFlags use, VkBuffer *b, VkDeviceMemory *m, void **map) {
    VkBuffer nb = VK_NULL_HANDLE; VkDeviceMemory nm = VK_NULL_HANDLE; void *p = NULL; int made_b = 0, made_m = 0;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = use};
    VkResult r = vk.vkCreateBuffer(V.dev, &bi, NULL, &nb); made_b = !r;
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetBufferMemoryRequirements(V.dev, nb, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, want, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) { r = vk.vkAllocateMemory(V.dev, &ai, NULL, &nm); made_m = !r; }
    if (!r) r = vk.vkBindBufferMemory(V.dev, nb, nm, 0);
    if (!r && map) r = vk.vkMapMemory(V.dev, nm, 0, VK_WHOLE_SIZE, 0, &p);
    if (r) {   // (nothing was recorded against these yet)
        VRED_ONCE("fg ui: buffer: %d", r);
        if (made_b) vk.vkDestroyBuffer(V.dev, nb, NULL);
        if (made_m) vk.vkFreeMemory(V.dev, nm, NULL);
        return 0;
    }
    *b = nb; *m = nm; if (map) *map = p;
    return 1;
}
// The passes' buffer in device memory (with a host-visible one the cut guard took 3.6 ms a frame on the test tablet), the result copied into a small host-visible one for the log
// Made without recording (vka_fgui_post_can before the input is chosen); its first clear is recorded at its first use (buf_ready)
static int buf_alloc(unsigned k) {
    if (P.k[k].map) return 1;
    void *p = NULL;
    if (!P.k[k].b && !buf_new(BUF_SIZE, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &P.k[k].b, &P.k[k].m, NULL)) return 0;
    if (!buf_new(256, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &P.k[k].hb, &P.k[k].hm, &p)) return 0;
    memset(p, 0, 256); P.k[k].map = p; P.k[k].fill = 1;
    return 1;
}
static int buf_ready(unsigned k, VkCommandBuffer cb) {
    if (!buf_alloc(k)) return 0;
    if (P.k[k].fill) { P.k[k].fill = 0; vk.vkCmdFillBuffer(cb, P.k[k].b, 0, BUF_SIZE, 0); vka_barrier(cb); }
    return 1;
}
static int ts_ready(void) {   // the queue's timestamp bits, once
    if (P.tq) return P.tq > 0;
    P.tq = -1;
    P.wr = (PFN_vkCmdWriteTimestamp)vk.vkGetDeviceProcAddr(V.dev, "vkCmdWriteTimestamp"); P.rs = (PFN_vkCmdResetQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCmdResetQueryPool");
    P.get = (PFN_vkGetQueryPoolResults)vk.vkGetDeviceProcAddr(V.dev, "vkGetQueryPoolResults");
    PFN_vkCreateQueryPool create = (PFN_vkCreateQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCreateQueryPool");
    VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = NK * 5};
    if (!P.wr || !P.rs || !P.get || !create || create(V.dev, &ci, NULL, &P.qp) || V.props.limits.timestampPeriod <= 0) return 0;
    P.tick = V.props.limits.timestampPeriod; P.tq = 1; return 1;
}
static void ts(VkCommandBuffer cb, unsigned k, int i) { if (P.k[k].ts) P.wr(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, P.qp, k * 5 + (uint32_t)i); }   // (each after a barrier: the work before it is done)
// The chain's inputs (RGBA8 UNORM, storage); a pre-UI snapshot read in place (vka_fgmv.c vka_fgmv_direct): its own view, only while it is pinned (the pin count is
// tested before the slot's image is looked at: the recording thread may be rewriting an unpinned slot)
static VkImageView view_of(VkImage img) {
    VkImageView sv = VK_NULL_HANDLE;
    pthread_mutex_lock(&g_mu); for (unsigned k = 0; k < NS; k++) if (g_pin.pins[FGP_SNAP][k] && S[k].has_pre && S[k].pre.im && S[k].pre.im->img == img) sv = S[k].pre.v; pthread_mutex_unlock(&g_mu);
    if (sv) return sv;
    for (unsigned i = 0; i < P.ivn; i++) if (P.iv[i].img == img) return P.iv[i].v;
    if (P.ivn == 4) return VK_NULL_HANDLE;
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView v = VK_NULL_HANDLE;
    if (vk.vkCreateImageView(V.dev, &vi, NULL, &v)) return VK_NULL_HANDLE;
    P.iv[P.ivn].img = img; P.iv[P.ivn].v = v; P.ivn++;
    return v;
}
// The chain is gone (vka_framegen.c teardown, after the queue went idle and the done submissions' pins went): the views of its inputs, and any pin left
void vka_fgui_post_reset(void) {
    vka_fg_unpin_done();   // (the queue is idle: every done submission's pins go first; vka_fgmv.c's teardown comes here too)
    pthread_mutex_lock(&g_mu); unsigned n = fgp_unpin_all(&g_pin); atomic_store(&g_npin, 0u); pthread_mutex_unlock(&g_mu);
    if (n) VRED("fg ui: %u snapshot pin(s) still held when frame generation stopped: released", n);
    for (unsigned i = 0; i < P.ivn; i++) vk.vkDestroyImageView(V.dev, P.iv[i].v, NULL);
    P.ivn = 0; P.th_ok = 0; P.failed = 0;
    diff_reset();
}
VkImageView vka_fgui_view(VkImage img) { return img ? view_of(img) : VK_NULL_HANDLE; }   // a view of an input (storage and sampled; vka_fgmv.c)

// The tile pass for RGBA16F motion vectors (the present thread, at its first use; P.lay's layout): 0 when it cannot be made (the check then runs without the vectors)
static int tile16_ready(void) {
    if (P.t16st) return P.t16st > 0;
    P.t16st = -1;
#if FGUI_SPV
    VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_R16G16B16A16_SFLOAT, &fp);
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_fgui_tile16_spv, .pCode = vka_fgui_tile16_spv}; VkShaderModule m = VK_NULL_HANDLE;
    VkResult r = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) ? vk.vkCreateShaderModule(V.dev, &mi, NULL, &m) : VK_ERROR_FORMAT_NOT_SUPPORTED;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}, .layout = P.lay};
    if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &P.p16);
    if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
    if (!r) { P.t16st = 1; return 1; }
    P.p16 = VK_NULL_HANDLE;
    VRED("fg cut: the tile pass for RGBA16F motion vectors could not be made (%d): the cut guard runs without them", r);
#endif
    return 0;
}
static void push(VkCommandBuffer cb, int pi, unsigned k, VkImageView a, VkImageView c, VkImageView mv, VkImageView gen, VkImageView layer, const pcon *pc) {
    VkDescriptorImageInfo im[5] = {{VK_NULL_HANDLE, a, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, c, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, mv, VK_IMAGE_LAYOUT_GENERAL},
                                   {VK_NULL_HANDLE, gen, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, layer, VK_IMAGE_LAYOUT_GENERAL}};
    VkDescriptorBufferInfo bu[3] = {{P.k[k].b, 0, OFF_TILE}, {P.k[k].b, OFF_TILE, OFF_RES - OFF_TILE}, {P.k[k].b, OFF_RES, BUF_SIZE - OFF_RES}};
    VkWriteDescriptorSet wr[8]; static const int imi[8] = {0, 1, -1, 2, -1, 3, -1, 4}, bui[8] = {-1, -1, 0, -1, 1, -1, 2, -1};
    for (uint32_t i = 0; i < 8; i++) {
        wr[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = i, .descriptorCount = 1,
            .descriptorType = bui[i] >= 0 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
        if (bui[i] >= 0) wr[i].pBufferInfo = &bu[bui[i]]; else wr[i].pImageInfo = &im[imi[i]];
    }
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pi == 1 && P.use16 ? P.p16 : P.p[pi]);   // (the tile pass is the only one that reads the vectors)
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, P.lay, 0, 8, wr);
    vk.vkCmdPushConstants(cb, P.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof *pc, pc);
}

// The thumbnails. C's always (16 bilinear taps a thumb pixel when the picture is a whole number of even blocks, else thumb.comp's box;
// 4 taps a block when its sides are multiples of 4);
// A's is C's of the check before when that was the frame before at the same size (copied from its slot), else made again
static void thumbs(VkCommandBuffer cb, unsigned k, VkImageView av, VkImageView cv, VkImageView mvv, VkImageView gv, VkImageView lv, const pcon *pc, uint64_t count) {
    uint32_t bw = pc->W / TW, bh = pc->H / TH;
    int taps = P.tp && bw >= 2 && bh >= 2 && !(bw & 1) && !(bh & 1) && bw * TW == pc->W && bh * TH == pc->H;
    uint32_t st = !(bw & 3) && !(bh & 3) ? 4 : 2;
    int cached = taps && P.th_ok && P.th_count + 1 == count && (unsigned)P.th_k != k && P.th_w == pc->W && P.th_h == pc->H;
    if (!taps) { push(cb, 0, k, av, cv, mvv, gv, lv, pc); vk.vkCmdDispatch(cb, TW, TH, 1); }
    else {
        if (cached) { VkBufferCopy bc = {TW * TH * 4, 0, TW * TH * 4}; vk.vkCmdCopyBuffer(cb, P.k[P.th_k].b, P.k[k].b, 1, &bc); }
        for (int side = cached ? 1 : 0; side < 2; side++) {
            VkDescriptorImageInfo ii = {P.ls, side ? cv : av, VK_IMAGE_LAYOUT_GENERAL}; VkDescriptorBufferInfo bi = {P.k[k].b, 0, OFF_TILE};
            VkWriteDescriptorSet w2[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii},
                                          {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi}};
            pct tc = {pc->W, pc->H, side ? TW * TH : 0, bw, bh, st};
            vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, P.tp);
            vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, P.tlay, 0, 2, w2);
            vk.vkCmdPushConstants(cb, P.tlay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof tc, &tc);
            vk.vkCmdDispatch(cb, (TW + 15) / 16, (TH + 15) / 16, 1);
        }
    }
    P.th_ok = 1; P.th_k = (int)k; P.th_count = count; P.th_w = pc->W; P.th_h = pc->H;
}
static void cut_passes(VkCommandBuffer cb, unsigned k, VkImageView av, VkImageView cv, VkImageView mvv, VkImageView gv, VkImageView lv, const pcon *pc, uint64_t count) {
    thumbs(cb, k, av, cv, mvv, gv, lv, pc, count); vka_barrier(cb); ts(cb, k, 1);
    push(cb, 1, k, av, cv, mvv, gv, lv, pc); vk.vkCmdDispatch(cb, 16, 9, 1); vka_barrier(cb); ts(cb, k, 2);
    push(cb, 2, k, av, cv, mvv, gv, lv, pc); vk.vkCmdDispatch(cb, 1, 1, 1); vka_barrier(cb); ts(cb, k, 3);
    VkBufferCopy bc = {OFF_RES, 0, 32}; vk.vkCmdCopyBuffer(cb, P.k[k].b, P.k[k].hb, 1, &bc);
}
// The motion vector stand-in and the push constants (both callers)
static int prep(VkCommandBuffer cb, const fgui_keys *K, const vka_fgui_frame *u, uint32_t w, uint32_t h, int lay, int force, int dlss_change, int *cut, VkImageView *mvv, pcon *pc) {
    *cut = K->cut && P.mv_ok; int have_mv = *cut && u && u->has_mv && (!u->mv_rgba || tile16_ready());
    P.use16 = have_mv && u->mv_rgba;   // (RGBA16F vectors: the tile pass of their format)
    if (K->cut && !P.mv_ok) { VRED_ONCE("fg cut: no RG16F storage image: the cut guard is off"); }
    *mvv = have_mv ? u->mv_v : VK_NULL_HANDLE;
    if (*cut && !have_mv) {   // a 1x1 stand-in (not read without the flag)
        if (!P.dmv.im) { if (!oimg_new(&P.dmv, 1, 1, VK_FORMAT_R16G16_SFLOAT, 0xF6400000ull)) return 0; P.dmv_new = 1; }
        if (P.dmv_new) { P.dmv_new = 0; general(cb, P.dmv.im->img); }
        *mvv = P.dmv.v;
    }
    const vka_fgprof *FP = vka_fgprof_get(); double cmv = VKA_ENVF("DM_FG_CUT_MV", -1);   // DM_FG_CUT_MV in render px; else the profile's fraction of the render width
    *pc = (pcon){w, h, have_mv ? u->mw : 1, have_mv ? u->mh : 1, have_mv ? u->mvs[0] : 1, have_mv ? u->mvs[1] : 1,
               (float)VKA_ENVF("DM_FG_CUT_RES", FP->cut_res), (float)VKA_ENVF("DM_FG_CUT_CORR", FP->cut_corr), cmv >= 0 ? (float)cmv : (float)(FP->cut_mv * (have_mv ? u->mw : 1)),
               (have_mv ? 1u : 0u) | (dlss_change ? 2u : 0u) | (*cut ? 4u : 0u) | (lay ? 8u : 0u) | (VKA_ENV("DM_FG_CUT_DLSS", 1) ? 16u : 0u) | (force ? 32u : 0u)};
    return 1;
}

// After the generated frames are written (and a barrier): the cut guard on A / C and the UI layer of C over each generated frame. a / c: the chain's inputs of the
// two game frames; layer: put C's UI layer over them; force: repeat C (the input changed between pre-UI and post-UI); dlss_change: DLSS ran in one of A, C only
// A composite or its readiness check failed: LSFG's input is the picture with UI until the chain is made again (vka_fgui_post_reset); one line a chain
static int post_failed(const char *why) {
    if (!P.failed) VRED("fg ui: %s: the generated frames that need C's UI layer or a repeat of C are not shown, and LSFG reads the picture with UI until the chain is made again", why);
    P.failed = 1; return 0;
}
// Before LSFG's input is chosen (vka_framegen.c): everything vka_fgui_post can fail on, made now with nothing recorded: the pipelines, slot k's buffers, the views of the
// chain's inputs a / c and the cut guard's stand-in. 0 (also after a failure, until the chain is made again): the composite cannot run, LSFG reads the picture with UI
int vka_fgui_post_can(unsigned k, VkImage a, VkImage c) {
    if (P.failed) return 0;
    if (!post_ready()) return post_failed("the composite's pipelines are missing");
    if (!buf_alloc(k % NK)) return post_failed("the composite's buffers could not be made");
    if (!view_of(a) || !view_of(c)) return post_failed("views of the chain's inputs could not be made");
    if (keys()->cut && P.mv_ok && !P.dmv.im) { if (!oimg_new(&P.dmv, 1, 1, VK_FORMAT_R16G16_SFLOAT, 0xF6400000ull)) return post_failed("the cut guard's stand-in image could not be made"); P.dmv_new = 1; }
    return 1;
}
int vka_fgui_post(VkCommandBuffer cb, unsigned k, VkImage a, VkImage c, const VkImageView *gen, size_t ng, uint32_t w, uint32_t h, const vka_fgui_frame *u, int layer, int force, int dlss_change, uint64_t count) {
    const fgui_keys *K = keys();
    if (!ng) return 0;
    if (!post_ready()) return post_failed("the composite's pipelines are missing");
    k %= NK; if (!buf_ready(k, cb)) return post_failed("the composite's buffers could not be made");
    VkImageView av = view_of(a), cv = view_of(c);
    if (!av || !cv) return post_failed("views of the chain's inputs could not be made");
    int lay = layer && u && u->has_ui, cut; VkImageView mvv; pcon pc;
    if (!prep(cb, K, u, w, h, lay, force, dlss_change, &cut, &mvv, &pc)) return post_failed("the cut guard's stand-in image could not be made");
    VkImageView lv = lay ? u->layer_v : cv;
    if (!cut) mvv = lv;
    P.k[k].ts = VKA_ENVF("DM_VK_FG_GPUTIME", 0) > 0 && ts_ready();
    if (P.k[k].ts) { P.rs(cb, P.qp, k * 5, 5); ts(cb, k, 0); }   // (no cut passes: binding 3 is not read; any valid view of a storage image does not do for RG16F, so the out pass gets one of its own kind)
    if (cut) cut_passes(cb, k, av, cv, mvv, gen[0], lv, &pc, count);
    else if (P.k[k].ts) { ts(cb, k, 1); ts(cb, k, 2); ts(cb, k, 3); }
    for (size_t g = 0; g < ng; g++) { push(cb, 3, k, av, cv, mvv, gen[g], lv, &pc); vk.vkCmdDispatch(cb, (w + 15) / 16, (h + 15) / 16, 1); }
    vka_barrier(cb); ts(cb, k, 4);
    P.k[k].used = 1; P.k[k].flags = (int)pc.flags; P.k[k].count = count;
    return 1;
}
// The cut guard alone (DM_FG_CUT=repeat) for vka_fgmv.c: its decision stays in the slot's buffer (*rb at *roff: rs[0] > 0.5 = cut) for the resolve.
// 0: no check
int vka_fgui_cutpass(VkCommandBuffer cb, unsigned k, VkImage a, VkImage c, uint32_t w, uint32_t h, const vka_fgui_frame *u, int dlss_change, uint64_t count, VkBuffer *rb, VkDeviceSize *roff) {
    const fgui_keys *K = keys();
    if (!K->cut || !post_ready()) return 0;
    k %= NK; if (!buf_ready(k, cb)) return 0;
    VkImageView av = view_of(a), cv = view_of(c);
    if (!av || !cv) { VRED_ONCE("fg cut: views of the inputs: off"); return 0; }
    int cut; VkImageView mvv; pcon pc;
    if (!prep(cb, K, u, w, h, 0, 0, dlss_change, &cut, &mvv, &pc) || !cut) return 0;
    P.k[k].ts = VKA_ENVF("DM_VK_FG_GPUTIME", 0) > 0 && ts_ready();
    if (P.k[k].ts) { P.rs(cb, P.qp, k * 5, 5); vka_barrier(cb); ts(cb, k, 0); }
    cut_passes(cb, k, av, cv, mvv, cv, cv, &pc, count);
    ts(cb, k, 4);
    P.k[k].used = 1; P.k[k].flags = (int)pc.flags; P.k[k].count = count;
    *rb = P.k[k].b; *roff = OFF_RES;
    return 1;
}
// ---------- fg_ui_src ndsr: the UI layer by difference (fgui/uidiff.comp; the present thread, in frame generation's command buffer) ----------
// Its own layout and pipeline, made at the first use (a failure: those frames have no picture without UI, nothing else changes); the counters per command slot in a small
// host-visible buffer, read after the slot's fence (vka_fgui_post_done). The window's crop is first copied bit for bit into the slot's layer image (no view of the
// game's image: its format may be sRGB), which the pass then rewrites in place
static struct {
    int st; VkDescriptorSetLayout dsl; VkPipelineLayout lay; VkPipeline p; VkBuffer b; VkDeviceMemory m; volatile uint32_t *map; int used[NK]; unsigned wk[NK]; uint64_t wq[NK];
    uint64_t n, over50; double sum, mx, t0, am, at, ao, an; int told;
} D;
static int diff_make(void);
static int diff_ready(void) {   // (two threads ask: the recording one through vka_fgui_ndsr_pass, the present one)
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static _Atomic int st;
    int s = atomic_load(&st); if (s) return s > 0;
    pthread_mutex_lock(&mu); if (!(s = atomic_load(&st))) atomic_store(&st, s = diff_make() ? 1 : -1); pthread_mutex_unlock(&mu);
    return s > 0;
}
static int diff_make(void) {
    if (D.st) return D.st > 0;
    D.st = -1;
#if FGUI_SPV
    VkDescriptorSetLayoutBinding b[3];
    for (uint32_t i = 0; i < 3; i++) b[i] = (VkDescriptorSetLayoutBinding){i, i == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 3, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkResult r = !V.push_desc || !vk.vkCmdPushDescriptorSetKHR ? VK_ERROR_FEATURE_NOT_PRESENT : vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &D.dsl);
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &D.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &D.lay);
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_fgui_uidiff_spv, .pCode = vka_fgui_uidiff_spv}; VkShaderModule m = VK_NULL_HANDLE;
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}, .layout = D.lay};
    if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &D.p);
    if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
    void *map = NULL;
    if (!r && !buf_new(NK * 16, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &D.b, &D.m, &map)) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) { memset(map, 0, NK * 16); D.map = map; D.st = 1; return 1; }
    if (D.p) vk.vkDestroyPipeline(V.dev, D.p, NULL);
    if (D.lay) vk.vkDestroyPipelineLayout(V.dev, D.lay, NULL);
    if (D.dsl) vk.vkDestroyDescriptorSetLayout(V.dev, D.dsl, NULL);
    D.p = VK_NULL_HANDLE; D.lay = VK_NULL_HANDLE; D.dsl = VK_NULL_HANDLE;
    VRED("fg ui: the UI layer pass (fgui/uidiff.comp) could not be made (%d): fg_ui_src ndsr has no picture without UI", r);
#endif
    return 0;
}
static void diff_reset(void) { memset(D.used, 0, sizeof D.used); }   // (frame generation stopped, the queue idle: vka_fgui_post_reset)
// fg_ui_src ndsr, frame generation's command buffer for command slot fk, after vka_fgui_take (C's slot pinned): C's UI layer from its window image win (the crop cx, cy,
// cw x ch: the snapshot's rectangle from 0,0, so no offset and the same size) and its picture without UI, unless written already. 0: no layer (u->has_ui cleared: the
// pair has no picture without UI, the reason in vka_fgui_nopre); 1 otherwise
int vka_fgui_ndsr_layer(VkCommandBuffer cb, unsigned fk, const vka_img *win, int cx, int cy, int cw, int ch, vka_fgui_frame *u) {
    const fgui_keys *K = keys(); if (!K->on || !K->ndsr || !u || !u->has_ui || !cb) return 1;
    unsigned k = fgp_slot(u->pre_q); fk %= NK;
    pthread_mutex_lock(&g_mu); int done = S[k].lay_q == u->pre_q || !S[k].ndsr; uint32_t mode = (uint32_t)S[k].a0; pthread_mutex_unlock(&g_mu);   // mode 1: the window's alpha (fg_ui_alpha)   // (written; or the keys' slot, its layer snapped)
    if (done) return 1;
    char why[160] = "";
    if (!win || !win->img) snprintf(why, sizeof why, "%s", "no window image");
    else if (win->f.bpb != 4 || win->f.bw > 1 || win->samples != 1 || win->aspect != VK_IMAGE_ASPECT_COLOR_BIT || !(win->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
        snprintf(why, sizeof why, "the window image (VkFormat %d, %u bytes a texel, usage %#x) cannot be copied bit for bit: the UI layer cannot be derived", win->f.vk, win->f.bpb, win->usage);
    else if (cx || cy || (uint32_t)cw != u->w || (uint32_t)ch != u->h)
        snprintf(why, sizeof why, "the window's crop (%dx%d at %d,%d) is not the NDSR snapshot's rectangle (%ux%u from 0,0)", cw, ch, cx, cy, u->w, u->h);
    else if (!u->layer) snprintf(why, sizeof why, "%s", "no layer image");
    else if (!diff_ready()) snprintf(why, sizeof why, "%s", "the UI layer pass could not be made");
    pthread_mutex_lock(&g_mu); memcpy(g_ndsr_why, why, sizeof why); pthread_mutex_unlock(&g_mu);
    if (why[0]) { static int told; if (told++ < 4) VRED("fg ui: no UI layer for fg_ui_src ndsr: %s", why); u->has_ui = 0; return 0; }
    vk.vkCmdFillBuffer(cb, D.b, (VkDeviceSize)fk * 16, 16, 0);
    vka_barrier(cb);   // (the game's last writes into the window image, the slot's earlier readers of the layer image, the counters' clear)
    VkImageCopy c = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {u->w, u->h, 1}};   // (32-bit texels both: a bit copy)
    vk.vkCmdCopyImage(cb, win->img, VK_IMAGE_LAYOUT_GENERAL, u->layer, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    vka_barrier(cb);
    VkDescriptorImageInfo ii[2] = {{VK_NULL_HANDLE, u->layer_v, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, u->pre_v, VK_IMAGE_LAYOUT_GENERAL}};
    VkDescriptorBufferInfo bi = {D.b, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet wr[3];
    for (uint32_t i = 0; i < 3; i++) {
        wr[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = i, .descriptorCount = 1, .descriptorType = i == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
        if (i == 2) wr[i].pBufferInfo = &bi; else wr[i].pImageInfo = &ii[i];
    }
    struct { int w, h; uint32_t off, mode; } pc = {(int)u->w, (int)u->h, fk * 4, mode};
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, D.p);
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, D.lay, 0, 3, wr);
    vk.vkCmdPushConstants(cb, D.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vk.vkCmdDispatch(cb, (u->w + 15) / 16, (u->h + 15) / 16, 1);
    VkMemoryBarrier hb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, NULL, 0, NULL);
    vka_barrier(cb);   // (the layer before its readers in this command buffer)
    D.used[fk] = 1; D.wk[fk] = k; D.wq[fk] = u->pre_q;
    pthread_mutex_lock(&g_mu); S[k].lay_q = u->pre_q; pthread_mutex_unlock(&g_mu);
    if (!D.told) { D.told = 1; VLOG("fg ui: first UI layer by difference (fg_ui_src ndsr): window serial %llu VkFormat %d, %ux%u from 0,0 (snapshot of serial %llu), alpha %s", (unsigned long long)win->serial, win->f.vk, u->w, u->h, (unsigned long long)u->pre_serial, mode ? "from the window (fg_ui_alpha 1)" : "opaque"); }
    return 1;
}
// Command slot fk never went to the queue (vka_framegen.c, a failed submission; before vka_fgui_unpin): a layer it recorded was not written, so its slot is not marked
void vka_fgui_ndsr_unsent(unsigned fk) {
    fk %= NK; if (!D.used[fk]) return;
    D.used[fk] = 0;
    pthread_mutex_lock(&g_mu); if (S[D.wk[fk]].lay_q == D.wq[fk]) S[D.wk[fk]].lay_q = 0; pthread_mutex_unlock(&g_mu);
}
// After command slot k's fence: its counters into the 10 s window, "fg ui diff:" (the UI mask's share of the picture, and where the window's alpha is below 1)
static void diff_done(unsigned k) {
    if (!D.used[k] || !D.map) return;
    D.used[k] = 0;
    uint32_t m = D.map[k * 4], n = D.map[k * 4 + 1], a = D.map[k * 4 + 2], o = D.map[k * 4 + 3];
    if (!n) return;
    double pct = 100.0 * m / n; D.n++; D.sum += pct; if (pct > D.mx) D.mx = pct; if (pct > 50) D.over50++;
    D.am += a; D.at += m; D.ao += o; D.an += n - m;
    double now = (double)now_ns() / 1e9; if (!D.t0) D.t0 = now;
    if (now - D.t0 < 10.0) return;
    VLOG("fg ui diff: %llu frames, UI mask mean %.2f %% max %.2f %%, frames over 50 %% %llu; window alpha < 1 in %.2f %% of mask px, %.2f %% outside (fg_ui_src ndsr)",
         (unsigned long long)D.n, D.sum / D.n, D.mx, (unsigned long long)D.over50, D.at ? 100.0 * D.am / D.at : 0.0, D.an ? 100.0 * D.ao / D.an : 0.0);
    D.n = D.over50 = 0; D.sum = D.mx = D.am = D.at = D.ao = D.an = 0; D.t0 = now;
}

// Its submission is done (vka_framegen.c, after its fence): the decision, logged (DM_FG_CUT_LOG) and counted
void vka_fgui_post_done(unsigned k) {
    k %= NK; vka_fgui_unpin(k);
    diff_done(k);   // (fg_ui_src ndsr: the UI layer's counters)   // (its snapshots too, if the fence poll at the frame's start has not released them yet)
    if (!P.k[k].used) return;
    P.k[k].used = 0;
    if (P.k[k].ts) {   // DM_VK_FG_GPUTIME: thumbnails, tiles, decision, output (the UI and the repeat), one "fg ui gpu:" line every 10 s
        uint64_t v[5]; P.k[k].ts = 0;
        if (!P.get(V.dev, P.qp, k * 5, 5, sizeof v, v, 8, VK_QUERY_RESULT_64_BIT)) { for (int i = 0; i < 4; i++) P.tsum[i] += (double)(v[i + 1] - v[i]) * P.tick / 1e6; P.tn++; }
        double now = (double)now_ns() / 1e9; if (!P.tt0) P.tt0 = now;
        if (now - P.tt0 >= 10 && P.tn) { VLOG("fg ui gpu: %u frames, mean ms: thumbnails %.3f, tiles %.3f, decision %.3f, output %.3f (total %.3f)", P.tn, P.tsum[0] / P.tn, P.tsum[1] / P.tn, P.tsum[2] / P.tn, P.tsum[3] / P.tn,
                                         (P.tsum[0] + P.tsum[1] + P.tsum[2] + P.tsum[3]) / P.tn); memset(P.tsum, 0, sizeof P.tsum); P.tn = 0; P.tt0 = now; }
    }
    int f = P.k[k].flags; if (!(f & 36)) return;
    const float *rs = P.k[k].map;
    int cut = (f & 32) || ((f & 4) && rs[0] > 0.5f);
    P.n++; if (cut) P.cuts++; if (f & 32) P.forced++;
    int nlog = VKA_ENV("DM_FG_CUT_LOG", 0);
    if ((f & 4) && P.logged < (uint64_t)nlog) { P.logged++;
        VLOG("fg cut: frame %llu %s res %.2f corr %.3f mvmean %.1f tiles %.0f mv %d dlss change %d ui %d", (unsigned long long)P.k[k].count, cut ? (f & 32 ? "REPEAT (forced)" : "REPEAT") : "generated",
             rs[1], rs[2], rs[3], rs[4], f & 1, (f >> 1) & 1, (f >> 3) & 1); }
    if (P.n % 900 == 0) VLOG("fg cut: %llu frames checked, %llu repeated (%llu forced by a change between pre-UI and post-UI input)", (unsigned long long)P.n, (unsigned long long)P.cuts, (unsigned long long)P.forced);
}

// Logs (DM_FG_UI_T2T_LOG): what writes the presented window texture
void vka_fgui_note_present(uint64_t serial) { if (atomic_load(&g_win[0]) != serial) { atomic_store(&g_win[1], atomic_load(&g_win[0])); atomic_store(&g_win[0], serial); } }
static _Atomic int g_logged;
static int log_room(int max) { int n = atomic_load(&g_logged); while (n < max) if (atomic_compare_exchange_weak(&g_logged, &n, n + 1)) return 1; return 0; }
void vka_fgui_t2t(const vka_img *s, const vka_img *d, int sx, int sy, int dx, int dy, int w, int h, uint32_t flags, const char *path) {
    const fgui_keys *K = keys();
    if (!K->log || !s || !d || (s->w < 1280 && d->w < 1280) || !log_room(K->log)) return;
    uint64_t w0 = atomic_load(&g_win[0]), w1 = atomic_load(&g_win[1]);
    VLOG("fg ui t2t: frame %llu serial %llu (%ux%u VkFormat %d) %d,%d -> serial %llu (%ux%u VkFormat %d) %d,%d size %dx%d flags %#x %s%s", (unsigned long long)vka_frame(), (unsigned long long)s->serial, s->w, s->h, s->f.vk, sx, sy,
         (unsigned long long)d->serial, d->w, d->h, d->f.vk, dx, dy, w, h, flags, path, d->serial == w0 || d->serial == w1 ? " [into a presented window texture]" : "");
}
void vka_fgui_pass_begin(uint64_t c0_serial, uint32_t w, uint32_t h) {
    const fgui_keys *K = keys();
    if (!c0_serial || (!K->log && !K->on && !K->cut)) return;
    uint64_t w0 = atomic_load(&g_win[0]), w1 = atomic_load(&g_win[1]);
    if (c0_serial != w0 && c0_serial != w1) return;
    if (K->on || K->cut) win_map(c0_serial);
    if (K->log && log_room(K->log)) VLOG("fg ui pass: frame %llu pass %ux%u into presented window texture serial %llu", (unsigned long long)vka_frame(), w, h, (unsigned long long)c0_serial);
}
void vka_fgui_draw_log(uint64_t vkey, uint64_t fkey, uint64_t c0_serial) {
    const fgui_keys *K = keys();
    if (!K->log || !c0_serial) return;
    uint64_t w0 = atomic_load(&g_win[0]), w1 = atomic_load(&g_win[1]);
    if ((c0_serial == w0 || c0_serial == w1) && log_room(K->log)) VLOG("fg ui draw: frame %llu into presented window texture serial %llu: vertex %016llx fragment %016llx", (unsigned long long)vka_frame(), (unsigned long long)c0_serial, (unsigned long long)vkey, (unsigned long long)fkey);
}
#endif
