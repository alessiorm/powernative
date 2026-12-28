// NVN textures as Vulkan images, and the texture / sampler pools as update-after-bind descriptor arrays.
// An image lives in its own device memory, not over the pool: Vulkan's optimal tiling is not the Tegra block-linear layout. A texture the CPU filled (packaged data, WriteTexels,
// a CPU write the dirty tracker saw: mtl_tex_cpu_written) is deswizzled from its pool storage (nvn_tex.c layout, tex/nvn_deswizzle.c) into scratch memory and copied in;
// every other texture starts cleared to zero and is GPU content from then on (render targets, copy destinations), as nvn_mtl.m's private textures are.
// Images are found by the texture's serial (the game copies texture objects by value). A texture over the same storage and shape as a live one shares its image, so a clear through
// one object and a present through another meet. Every image stays in VK_IMAGE_LAYOUT_GENERAL after its first use: no layout tracking until the draw path needs it
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_rb.h"
#include "vka_cubeview.h"
#include "vka_texcontent.h"
#include "vka_poolslot.h"
#include "vka_dsplanes.h"
#include "../nvn/nvn_mtl.h"
#include "../tex/nvn_deswizzle.h"
#include "../nvn/dmsh_abi_vk.h"
#include "../nvn/nvn_dirty.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "vka_zshare.h"
#include "vka_gml.h"
#include "vka_texlimit.h"
#include "vka_prunebatch.h"
#include "vka_lowram.h"
#include "vka_spvpatch.h"
#include "game_profile.h"
#ifndef DM_GAME_LOW_RAM_TEX_SOFT
#define DM_GAME_LOW_RAM_TEX_SOFT 0
#endif
#ifndef DM_GAME_LOW_RAM_ADDR_NOPLACE
#define DM_GAME_LOW_RAM_ADDR_NOPLACE 0   // (an older header)
#endif
#include "vka_texown.h"
// PowerVR before driver 26.1@6967606 (Pixel 10 Pro XL): with the pool reads (and no eager images) Ocarina of Time's house had pink walls and white fog under memory
// pressure (RAM low, the game swapped out), cause not isolated; there every registered texture is made eagerly (DM_VK_EAGER_TEX default 1) and the reports are off
// (DM_VK_POOL_FB default 0). From 26.1 the reports work (bcdec/fbcheck: every bit arrives; the house right with 2,214 images, 4.1 GB, against 6,096 and 5.9 GB eager)
#define PVR_NO_POOL_FB (V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY && V.props.driverVersion < 6967606)
#include "vka_wbfollow.h"
#include "vka_twbtgt.h"   // the profile's write-back target (twb_tgt_kind)
#include "vka_block_linear_spv.h"   // the block-linear write-back shader (tiled_wb_record)
#include "../nvn/nvn_tex.h"

__attribute__((weak)) int dm_codec_is_video_mem(const void *mem, uint64_t size, uint32_t *stride) { (void)mem; (void)size; (void)stride; return 0; }
__attribute__((weak)) uint64_t dm_codec_video_gen(const void *mem) { (void)mem; return 0; }
__attribute__((weak)) uint64_t dm_codec_pools_gen(void) { return 0; }
__attribute__((weak)) uint64_t dm_codec_video_epoch(void) { return 1; }    // (no codec: no video pool, ever)
__attribute__((weak)) uint64_t dm_codec_video_writes(void) { return 0; }
__attribute__((weak)) int dm_movie_playing(void) { return 0; }
uint64_t vka_frame(void);

// ---------- Formats ----------
typedef struct { VkFormat vk; uint8_t kind, srgb; } fmt_ent;
static fmt_ent fmt_ent_of(int f) {
#define C(v) (fmt_ent){VK_FORMAT_##v, 0, 0}
#define U(v) (fmt_ent){VK_FORMAT_##v, 1, 0}
#define S(v) (fmt_ent){VK_FORMAT_##v, 2, 0}
#define SRGB(v) (fmt_ent){VK_FORMAT_##v, 0, 1}
    if (f >= 0x79 && f <= 0x86) return (fmt_ent){(VkFormat)(VK_FORMAT_ASTC_4x4_UNORM_BLOCK + 2 * (f - 0x79)), 0, 0};   // the 14 ASTC block sizes are in the same order in both enums
    if (f >= 0x87 && f <= 0x94) return (fmt_ent){(VkFormat)(VK_FORMAT_ASTC_4x4_UNORM_BLOCK + 2 * (f - 0x87)), 0, 1};
    switch (f) {
    case 0x01: case 0x51: case 0x52: return f == 0x01 ? C(R8_UNORM) : f == 0x51 ? U(R8_UINT) : S(R8_SINT);
    case 0x02: return C(R8_SNORM); case 0x03: return U(R8_UINT); case 0x04: return S(R8_SINT);
    case 0x05: return C(R16_SFLOAT); case 0x06: return C(R16_UNORM); case 0x07: return C(R16_SNORM); case 0x08: case 0x53: return U(R16_UINT); case 0x09: case 0x54: return S(R16_SINT);
    case 0x0A: return C(R32_SFLOAT); case 0x0B: case 0x55: return U(R32_UINT); case 0x0C: case 0x56: return S(R32_SINT);
    case 0x0D: return C(R8G8_UNORM); case 0x0E: return C(R8G8_SNORM); case 0x0F: case 0x57: return U(R8G8_UINT); case 0x10: case 0x58: return S(R8G8_SINT);
    case 0x11: return C(R16G16_SFLOAT); case 0x12: return C(R16G16_UNORM); case 0x13: return C(R16G16_SNORM); case 0x14: case 0x59: return U(R16G16_UINT); case 0x15: case 0x5A: return S(R16G16_SINT);
    case 0x16: return C(R32G32_SFLOAT); case 0x17: case 0x5B: return U(R32G32_UINT); case 0x18: case 0x5C: return S(R32G32_SINT);
    case 0x22: return C(R32G32B32_SFLOAT); case 0x23: case 0x61: return U(R32G32B32_UINT); case 0x24: case 0x62: return S(R32G32B32_SINT);
    case 0x25: case 0x6D: return C(R8G8B8A8_UNORM); case 0x26: case 0x6E: return C(R8G8B8A8_SNORM); case 0x27: case 0x6F: case 0x63: return U(R8G8B8A8_UINT); case 0x28: case 0x70: case 0x64: return S(R8G8B8A8_SINT);
    case 0x29: case 0x71: return C(R16G16B16A16_SFLOAT); case 0x2A: case 0x72: return C(R16G16B16A16_UNORM); case 0x2B: case 0x73: return C(R16G16B16A16_SNORM);
    case 0x2C: case 0x74: case 0x65: return U(R16G16B16A16_UINT); case 0x2D: case 0x75: case 0x66: return S(R16G16B16A16_SINT);
    case 0x2E: case 0x76: return C(R32G32B32A32_SFLOAT); case 0x2F: case 0x77: case 0x67: return U(R32G32B32A32_UINT); case 0x30: case 0x78: case 0x68: return S(R32G32B32A32_SINT);
    case 0x31: return (fmt_ent){VK_FORMAT_S8_UINT, 4, 0};
    case 0x32: return (fmt_ent){VK_FORMAT_D16_UNORM, 3, 0};
    case 0x33: return (fmt_ent){VK_FORMAT_X8_D24_UNORM_PACK32, 3, 0};
    case 0x34: return (fmt_ent){VK_FORMAT_D32_SFLOAT, 3, 0};
    case 0x35: return (fmt_ent){VK_FORMAT_D24_UNORM_S8_UINT, 5, 0};
    case 0x36: return (fmt_ent){VK_FORMAT_D32_SFLOAT_S8_UINT, 5, 0};
    case 0x37: case 0x38: return SRGB(R8G8B8A8_UNORM);
    case 0x39: return C(A4B4G4R4_UNORM_PACK16);   // Maxwell's packed formats start with R in the low bits
    case 0x3A: case 0x3B: return C(A1B5G5R5_UNORM_PACK16);
    case 0x3C: return C(B5G6R5_UNORM_PACK16); case 0x95: return C(R5G6B5_UNORM_PACK16);
    case 0x3D: return C(A2B10G10R10_UNORM_PACK32); case 0x3E: case 0x6B: return U(A2B10G10R10_UINT_PACK32); case 0x69: return C(A2B10G10R10_SNORM_PACK32); case 0x6A: case 0x6C: return S(A2B10G10R10_SINT_PACK32);
    case 0x3F: return C(B10G11R11_UFLOAT_PACK32); case 0x40: return C(E5B9G9R9_UFLOAT_PACK32);
    case 0x41: return C(BC1_RGB_UNORM_BLOCK); case 0x42: return C(BC1_RGBA_UNORM_BLOCK); case 0x43: return C(BC2_UNORM_BLOCK); case 0x44: return C(BC3_UNORM_BLOCK);
    case 0x45: return SRGB(BC1_RGB_UNORM_BLOCK); case 0x46: return SRGB(BC1_RGBA_UNORM_BLOCK); case 0x47: return SRGB(BC2_UNORM_BLOCK); case 0x48: return SRGB(BC3_UNORM_BLOCK);
    case 0x49: return C(BC4_UNORM_BLOCK); case 0x4A: return C(BC4_SNORM_BLOCK); case 0x4B: return C(BC5_UNORM_BLOCK); case 0x4C: return C(BC5_SNORM_BLOCK);
    case 0x4D: return C(BC7_UNORM_BLOCK); case 0x4E: return SRGB(BC7_UNORM_BLOCK); case 0x4F: return C(BC6H_SFLOAT_BLOCK); case 0x50: return C(BC6H_UFLOAT_BLOCK);
    case 0x99: case 0x9A: return C(B8G8R8A8_UNORM); case 0x9B: case 0x9C: return SRGB(B8G8R8A8_UNORM);
    }
#undef C
#undef U
#undef S
#undef SRGB
    return (fmt_ent){VK_FORMAT_UNDEFINED, 0, 0};
}
static VkFormat srgb_twin(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_SRGB; case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_SRGB;
    case VK_FORMAT_BC1_RGB_UNORM_BLOCK: return VK_FORMAT_BC1_RGB_SRGB_BLOCK; case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case VK_FORMAT_BC2_UNORM_BLOCK: return VK_FORMAT_BC2_SRGB_BLOCK; case VK_FORMAT_BC3_UNORM_BLOCK: return VK_FORMAT_BC3_SRGB_BLOCK; case VK_FORMAT_BC7_UNORM_BLOCK: return VK_FORMAT_BC7_SRGB_BLOCK;
    default: return f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK ? (VkFormat)(f + 1) : f;
    }
}
static VkFormat raw_unorm_twin(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    default: return f;
    }
}
static VkFormatFeatureFlags feats(VkFormat f) {
    static struct { VkFormat f; VkFormatFeatureFlags ff; } cache[128]; static int n; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < n; i++) if (cache[i].f == f) { VkFormatFeatureFlags ff = cache[i].ff; pthread_mutex_unlock(&mu); return ff; }
    VkFormatProperties p; vk.vkGetPhysicalDeviceFormatProperties(V.pd, f, &p);
    if (n < 128) cache[n++].f = f, cache[n - 1].ff = p.optimalTilingFeatures;
    pthread_mutex_unlock(&mu);
    return p.optimalTilingFeatures;
}
static int fmt_of_slow(int nf, vka_fmt *o);
// By NVN format, answered once (the draws ask for every target and texture view: ~3% of the replay thread in format lookups and the feature cache's lock)
int vka_fmt_of(int nf, vka_fmt *o) {
    static _Atomic uint8_t st[512]; static vka_fmt memo[512];   // st: 0 unknown, 1 has a format (memo), 2 none
    if (nf >= 0 && nf < 512) {
        int k = atomic_load_explicit(&st[nf], memory_order_acquire);
        if (k == 1) { *o = memo[nf]; return 1; }
        if (k == 2) return 0;
        vka_fmt f; int ok = fmt_of_slow(nf, &f);
        if (ok) { memo[nf] = f; *o = f; }
        atomic_store_explicit(&st[nf], ok ? 1 : 2, memory_order_release);
        return ok;
    }
    return fmt_of_slow(nf, o);
}
static int fmt_of_slow(int nf, vka_fmt *o) {
    fmt_ent e = fmt_ent_of(nf); int bw, bh, bpb = nvn_fmt_bpb(nf, &bw, &bh);
    if (e.vk == VK_FORMAT_D24_UNORM_S8_UINT && !(feats(e.vk) & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) e.vk = VK_FORMAT_D32_SFLOAT_S8_UINT;
    if (e.vk == VK_FORMAT_X8_D24_UNORM_PACK32 && !(feats(e.vk) & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) e.vk = VK_FORMAT_D32_SFLOAT;
    int rb = 0;   // (vka_rb.h; Swap2 35f458a)
    if (e.vk == VK_FORMAT_A1B5G5R5_UNORM_PACK16 && !(feats(e.vk) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) && (feats(VK_FORMAT_A1R5G5B5_UNORM_PACK16) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
        static _Atomic int told; if (!atomic_exchange(&told, 1)) VLOG("RGB5A1 textures: this driver has no A1B5G5R5 format: A1R5G5B5 with red and blue exchanged in the views");
        e.vk = VK_FORMAT_A1R5G5B5_UNORM_PACK16; rb = 1;
    }
    if (e.vk == VK_FORMAT_UNDEFINED || !bpb || !(feats(e.vk) & (VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))) {
        static uint64_t logged[4]; unsigned b = (unsigned)nf & 255;
        if (!(__atomic_fetch_or(&logged[b >> 6], 1ull << (b & 63), __ATOMIC_RELAXED) >> (b & 63) & 1)) VRED("NVN format %#x has no Vulkan format on this device (VkFormat %d)", nf, e.vk);
        return 0;
    }
    *o = (vka_fmt){e.vk, e.srgb ? srgb_twin(e.vk) : e.vk, e.kind, e.srgb, (uint8_t)bpb, (uint8_t)bw, (uint8_t)bh, (uint8_t)rb};
    return 1;
}
static VkImageAspectFlags aspect_of(int kind) { return kind == 3 ? VK_IMAGE_ASPECT_DEPTH_BIT : kind == 4 ? VK_IMAGE_ASPECT_STENCIL_BIT : kind == 5 ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT; }
static int compressed(const vka_fmt *f) { return f->bw > 1 || f->bh > 1; }
static VkDeviceSize copy_scratch_align(const vka_fmt *f) {
    // Keep staging 16-byte aligned and satisfy the copy's texel-block
    // alignment, including 12-byte RGB32 texels.
    unsigned bpb = f->bpb;
    unsigned power_of_two = bpb & (0u - bpb);
    if (!power_of_two) return 16;
    return power_of_two < 16 ? (16 / power_of_two) * bpb : bpb;
}

uint64_t vka_n_bar;    // full barriers recorded (vka_exec.c replay statistics)
uint64_t vka_n_sbar;   // scoped barriers recorded (vka_exec.c replay statistics)
// DM_VK_XP_TS=mask (experiment, live): a bottom-of-pipe timestamp (Turnip: a wait for idle) at chosen sites, to find which one the Turnip LRZ hang needs
// (docs/reference/rendering.md "Turnip hangs in the first 3D frame of a cold run"): 1 after a pass end's barrier, 2 at an upload batch's end, 4 before a depth pass begins,
// 8 after every other full barrier
void vka_xp_ts(VkCommandBuffer cb, int site) {
    static PFN_vkCmdWriteTimestamp wr; static PFN_vkCmdResetQueryPool rs; static VkQueryPool qp; static int ok = -1; static _Atomic uint32_t qi;
    if (!(VKA_ENV("DM_VK_XP_TS", 0) & site) || !cb) return;
    if (ok < 0) {
        ok = 0; wr = (PFN_vkCmdWriteTimestamp)vk.vkGetDeviceProcAddr(V.dev, "vkCmdWriteTimestamp"); rs = (PFN_vkCmdResetQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCmdResetQueryPool");
        PFN_vkCreateQueryPool cr = (PFN_vkCreateQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCreateQueryPool");
        VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 4096};
        if (wr && rs && cr && !cr(V.dev, &ci, NULL, &qp)) ok = 1; else VRED("DM_VK_XP_TS: no timestamp query pool");
    }
    if (!ok) return;
    uint32_t q = atomic_fetch_add(&qi, 1) % 4096;
    if (cb == vka_rp_cb()) vka_enc_sync();
    rs(cb, qp, q, 1); wr(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, q);
}
void vka_barrier_at(VkCommandBuffer cb, const char *file, int line) { vka_barrier_dst_at(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, file, line); }
void vka_barrier_dst_at(VkCommandBuffer cb, VkPipelineStageFlags dst, const char *file, int line) {
    vka_n_bar++;
    vka_xfer_flush(cb, 3);
    vka_def_clear_full(cb);
    { extern uint64_t vka_disp_cleared; VkCommandBuffer p = cb; if (cb && atomic_compare_exchange_strong(&vka_disp_pend, &p, VK_NULL_HANDLE)) vka_disp_cleared++; }   // this barrier also orders the dispatches before it (vka_disp_settle)
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, dst, 0, 1, &mb, 0, NULL, 0, NULL);
    if (vka_gp_active) vka_gp_mark(cb, file, line);
    vka_xp_ts(cb, 8);
}
int vka_bar_scoped(void) { return VKA_ENV("DM_VK_BAR_SCOPED", 1) != 0; }
void vka_barrier_stages_at(VkCommandBuffer cb, VkPipelineStageFlags src, VkAccessFlags src_acc, VkPipelineStageFlags dst, VkAccessFlags dst_acc, const char *file, int line) {
    if (!vka_bar_scoped()) { vka_barrier_at(cb, file, line); return; }
    vka_n_sbar++;
    if ((src & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) && (src_acc & VK_ACCESS_SHADER_WRITE_BIT) &&
        dst == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT && (dst_acc & (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT)) == (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT)) {
        extern uint64_t vka_disp_cleared; VkCommandBuffer p = cb;
        if (cb && atomic_compare_exchange_strong(&vka_disp_pend, &p, VK_NULL_HANDLE)) vka_disp_cleared++;
    }
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = src_acc, .dstAccessMask = dst_acc};
    vk.vkCmdPipelineBarrier(cb, src, dst, 0, 1, &mb, 0, NULL, 0, NULL);
    if (vka_gp_active) vka_gp_mark(cb, file, line);
    vka_xp_ts(cb, 8);
}
void vka_img_barrier(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
        .subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

// ---------- Images by serial ----------
typedef struct view_ent { struct view_ent *next; VkImageView v; VkFormat f; VkImageViewType t; VkImageAspectFlags asp; uint32_t l0, nl, a0, na; VkComponentMapping swz; } view_ent;
#define VKA_SMAP_IM vka_img
#include "vka_smap.h"
static vksm g_smap;   // (under g_tmu) texture serial -> image; the entry's im NULL = a texture that has no image (format refused)
static vka_img **g_live; static int g_nlive, g_livecap; static uint64_t g_live_gen;   // g_live_gen: raised when an image joins or leaves g_live (vka_tex_prepare's sorted list)
// Live images (2026-11-10): the list (g_live), each image's place in it and chains by storage address (vka_livemap.h). A new texture looked for an image of its storage and
// shape (vka_tex_get, same_shape) and for a GPU-written image over its storage (gpu_image_over) by walking every live image, and an image that went was looked for in the list
// the same way: Mario Kart World's race starts make 750-1,100 textures in one frame beside 2,600 live images, 2-6 million image reads, in frames where the replay thread
// spent 160-217 ms of its own CPU time (phone, Adreno 840 at a heat-capped 2.2 GHz; the walks' share was not measured: the [longframe] line's "new images" says it now)
#define VKA_LIVE_T vka_img
#include "vka_livemap.h"
static vkl_index g_lvx;   // (under g_tmu)
static void live_add(vka_img *im) { if (vkl_add(&g_live, &g_nlive, &g_livecap, &g_lvx, im)) g_live_gen++; }   // caller holds g_tmu
static void live_del(vka_img *im) { if (vkl_del(g_live, &g_nlive, &g_lvx, im)) g_live_gen++; }                // caller holds g_tmu; nothing when im is not live
static vka_img *live_first(const uint8_t *mem, int *k) { return vkl_first(g_live, g_nlive, &g_lvx, mem, k); }   // the live images whose storage starts at mem: the first, then live_next
static vka_img *live_next(const vka_img *im, const uint8_t *mem, int *k) { return vkl_next(g_live, g_nlive, &g_lvx, im, mem, k); }
static vksm g_cpuw;   // (under g_tmu) serials the CPU wrote before their image existed (a set: vksm with no images)
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_img_bytes;
// Since start, for the diagnostics (`ctl stats`, the `image cache pressure` line): what the cache made and what it took back. An eviction a scene undoes by asking for the same
// texture again is the cost the whole limit exists to weigh, so both sides are counted
static uint64_t g_img_made_n, g_img_made_b, g_img_evict_n, g_img_evict_b;
// The images made since the last ctl stats, by storage and shape (diagnostic, printed with the ctl stats: made_log): which images a scene makes again and again. One key is
// one storage address with one shape and format, so a key made more than once is a texture made again (after an eviction, a pool slot rewritten or a view change)
enum { MADE_N = 2048 };
typedef struct { uint64_t mem, b; uint32_t w, h, ly, lv, fmt, fl, n; } made_ent;
static made_ent g_made[MADE_N]; static int g_made_used, g_made_drop; static pthread_mutex_t g_made_mu = PTHREAD_MUTEX_INITIALIZER;
static void made_note(uint64_t mem, uint32_t w, uint32_t h, uint32_t ly, uint32_t lv, uint32_t fmt, uint32_t fl, uint64_t bytes) {
    uint64_t k = mem * 0x9E3779B97F4A7C15ull ^ ((uint64_t)w << 32 | h) ^ ((uint64_t)fmt << 16) ^ ly ^ ((uint64_t)lv << 8);
    pthread_mutex_lock(&g_made_mu);
    for (int i = 0; i < MADE_N; i++) {
        made_ent *e = &g_made[(k + (uint64_t)i) & (MADE_N - 1)];
        if (!e->n) {
            if (g_made_used >= MADE_N * 3 / 4) { g_made_drop++; break; }
            e->mem = mem; e->w = w; e->h = h; e->ly = ly; e->lv = lv; e->fmt = fmt; e->fl = fl; e->n = 1; e->b = bytes; g_made_used++; break;
        }
        if (e->mem == mem && e->w == w && e->h == h && e->ly == ly && e->lv == lv && e->fmt == fmt) { e->n++; e->b += bytes; break; }
    }
    pthread_mutex_unlock(&g_made_mu);
}
static void made_log(void) {
    pthread_mutex_lock(&g_made_mu);
    enum { TOPM = 12 }; made_ent top[TOPM]; int nt = 0;
    uint64_t all_n = 0, all_b = 0, rep_k = 0, rep_n = 0, rep_b = 0;
    for (int i = 0; i < MADE_N; i++) {
        made_ent *e = &g_made[i];
        if (!e->n) continue;
        all_n += e->n; all_b += e->b;
        if (e->n > 1) { rep_k++; rep_n += e->n; rep_b += e->b; }
        int j = nt < TOPM ? nt++ : TOPM;
        if (j == TOPM) { if (e->b <= top[TOPM - 1].b) continue; j = TOPM - 1; }
        while (j > 0 && top[j - 1].b < e->b) { top[j] = top[j - 1]; j--; }
        top[j] = *e;
    }
    VLOG("ctl: images made since the last stats: %llu (%.0f MiB) over %d storage+shape keys%s; made more than once: %llu keys, %llu images (%.0f MiB)",
         (unsigned long long)all_n, all_b / 1048576.0, g_made_used, g_made_drop ? " (table full: some not counted)" : "", (unsigned long long)rep_k, (unsigned long long)rep_n, rep_b / 1048576.0);
    for (int i = 0; i < nt; i++)
        VLOG("ctl: made %d: %ux%u layers %u levels %u format %#x flags %#x storage %#llx: %u times, %.1f MiB", i + 1, top[i].w, top[i].h, top[i].ly, top[i].lv, top[i].fmt, top[i].fl,
             (unsigned long long)top[i].mem, top[i].n, top[i].b / 1048576.0);
    memset(g_made, 0, sizeof g_made); g_made_used = 0; g_made_drop = 0;
    pthread_mutex_unlock(&g_made_mu);
}
static vksoft_set g_soft_hard; static uint64_t g_soft_n, g_soft_bytes, g_soft_made, g_soft_whole;   // (under g_tmu) soft textures ("Soft textures" below): live, the storage bytes left out, made, made whole
static int g_zwant;   // (under g_tmu) img_create_ may make a zero-shared image: vka_tex_get's new image whose content is ST_ZERO ("Zero-shared images" below)

// The images' memory for the stats line: all of it, and the part whose content the GPU wrote (render targets, copy and storage destinations); the rest was filled from the
// texture's storage in guest memory, which stays in its memory pool, so those bytes are held twice
uint64_t vka_tex_mem_nolock(int *n) { if (n) *n = g_nlive; return g_img_bytes + vka_imem_zbytes_nolock(); }   // (zero-shared allocations counted once each)
uint64_t vka_tex_mem(int *n, uint64_t *gpu_written) {
    pthread_mutex_lock(&g_tmu); uint64_t all = g_img_bytes + vka_imem_zbytes(), gw = 0;
    for (int i = 0; i < g_nlive; i++) if (g_live[i]->gpu_owned) gw += g_live[i]->bytes;
    if (n) *n = g_nlive; if (gpu_written) *gpu_written = gw;
    pthread_mutex_unlock(&g_tmu); return all;
}
// The images' bytes by where their content came from, and the part whose memory requirements would let it live on its texture's storage in the pool (the memory type the
// pools use, a size within the storage, the storage's offset aligned as the image needs): what binding images onto pool memory could give back. Only measured: an image over
// its storage would overwrite the guest's block-linear bytes with the driver's layout, so a texture the CPU rewrites in part (streamed mip levels) would re-upload garbage;
// only content no CPU write follows is a candidate (docs/reference/rendering.md "Images filled from pool storage hold texture bytes twice on the Vulkan replay")
void vka_tex_alias_stats(char *b, size_t n) {
    uint64_t by[3][2] = {{0}}, gw = 0; int cnt[3] = {0};
    pthread_mutex_lock(&g_tmu);
    for (int i = 0; i < g_nlive; i++) { const vka_img *im = g_live[i]; if (im->gpu_owned) { gw += im->bytes; continue; }
        int m = im->mode < 3 ? im->mode : 0; by[m][0] += im->bytes; cnt[m]++; if (im->pool_fit) by[m][1] += im->bytes; }
    pthread_mutex_unlock(&g_tmu);
    snprintf(b, n, "images not GPU-written: cleared %.0f MB (%d, %.0f MB would fit their storage), filled once %.0f MB (%d, %.0f MB fit), tracked %.0f MB (%d, %.0f MB fit); GPU-written %.0f MB",
             by[0][0] / 1e6, cnt[0], by[0][1] / 1e6, by[1][0] / 1e6, cnt[1], by[1][1] / 1e6, by[2][0] / 1e6, cnt[2], by[2][1] / 1e6, gw / 1e6);
}
static _Atomic uint32_t g_tgen, *g_tver, *g_sver;   // the recording thread's view memo: see unref_locked
static _Atomic uint64_t g_tex_epoch;
static int g_rec_active;
static uint64_t g_rec_frame, g_rec_fence;
uint64_t vka_tex_epoch(void) { return atomic_load_explicit(&g_tex_epoch, memory_order_acquire); }
void vka_tex_rec_begin_draw(int active, uint64_t frame, uint64_t fence) { g_rec_active = active; g_rec_frame = frame; g_rec_fence = fence; }
static inline void tex_epoch_bump(void) { atomic_fetch_add_explicit(&g_tex_epoch, 1, memory_order_release); }
static _Thread_local uint64_t g_tex_fence;   // fence of the submission resolving descriptor views
static void touch_fence_locked(vka_img *im) {
    uint64_t fence = vka_fence_use();
    if (fence < g_tex_fence) fence = g_tex_fence;
    if (im->last_fence < fence) im->last_fence = fence;
}
static _Atomic uint8_t *g_tisbuf;                   // per texture ID: registered as a buffer texture (vka_tex_id_is_buffer)
static _Atomic int g_tisbuf_any;                    // 1 once any buffer texture is registered (fast-path skip when none)
static uint64_t g_tex_writes;   // (under g_tmu) every write to g_smap and of a registered ID's serial (treg): the prune's one registry pass checks that only the evicted images' own entries went (vka_prunebatch.h)
static smap_ent *map_get(uint64_t s) { return vksm_get(&g_smap, s); }
static void map_put(uint64_t s, vka_img *im) { g_tex_writes++; vksm_put(&g_smap, s, im); }   // (no memory for a new key: the texture has no entry, so its next lookup makes its image again; the old image goes when its refs do)
static void map_del(uint64_t s) { if (vksm_del(&g_smap, s)) { g_tex_writes++; atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release); tex_epoch_bump(); } }   // a tombstone (never a valid serial)
static void map_del_im(vka_img *im) { if (im && vksm_del_im(&g_smap, im)) { g_tex_writes++; atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release); tex_epoch_bump(); } }
static int cpuw_take(uint64_t s, int add) {   // add: insert; else: remove and say whether it was there
    if (add) { vksm_put(&g_cpuw, s, NULL); return 0; }
    return vksm_del(&g_cpuw, s);
}

// ---------- Compressed images on PowerVR: only the tiles inside the extent get memory (DM_VK_PAD_SPARSE) ----------
// The PowerVR D-Series driver lays an ASTC image out on a block grid padded to powers of two: a 1365x1365 x90 ASTC 8x8 array asks for 120 MB for 53.8 MB of blocks
// (x2.23), a 6144x6144 ASTC 5x5 for 85.3 MB for 30.8 MB (x2.78); flags, usage and the format list change nothing, and linear tiling has no ASTC (bcdec/texmemcheck.c,
// 09.11.2026). As a sparse residency image the padding is address space only: binding the 4 KB pages of the tiles that overlap each level and the mip tails costs x1.17
// and x1.02. Ocarina of Time's Kokiri Forest took the game to 13 GB and the low-memory killer. The binds go to the queue at once and are waited for (a new image: nothing
// on the queue uses it yet). Only images worth it: DM_VK_PAD_SPARSE_KB (128) or more, at least 1.3 times their blocks (most of a game's textures are under 4 MiB)
static int pad_sparse(vka_img *im, const VkImageCreateInfo *ci0, const vka_fmt *f, VkDeviceSize dense) {
    // Driver 26.1@6967606 (Pixel 10 Pro XL, November 2026 update; its driverVersion is the build number) breaks sparse residency for block-compressed formats: bytes
    // copied into an ASTC 4x4 or 8x8 sparse image come back wrong past its first tiles, bound tile by tile, in block units or one bind a level alike, while RGBA8 /
    // RGBA16F sparse images and dense ASTC images round-trip (bcdec/sparsecheck.c). Ocarina of Time's title logo came out magenta and its lightmaps white fog.
    // A driver bug: the padding stays dense there (more memory). shortcut: gated by build number, a probe at device creation would follow a fixed driver by itself
    int pvr_pad = V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY && V.props.driverVersion < 6967606;
    if (!V.sparse_bind || !VKA_ENV("DM_VK_PAD_SPARSE", pvr_pad)) return 0;
    if (!compressed(f) || ci0->imageType != VK_IMAGE_TYPE_2D || ci0->samples != VK_SAMPLE_COUNT_1_BIT || dense < (VkDeviceSize)VKA_ENV("DM_VK_PAD_SPARSE_KB", 128) * 1024 || !f->bpb) return 0;
    if (ci0->flags & (VK_IMAGE_CREATE_ALIAS_BIT | VK_IMAGE_CREATE_SPARSE_BINDING_BIT)) return 0;
    double tight = 0;
    for (uint32_t l = 0; l < ci0->mipLevels; l++) { uint32_t lw = ci0->extent.width >> l, lh = ci0->extent.height >> l; lw = lw ? lw : 1; lh = lh ? lh : 1;
        tight += (double)((lw + f->bw - 1) / f->bw) * ((lh + f->bh - 1) / f->bh) * f->bpb; }
    tight *= ci0->arrayLayers;
    if ((double)dense < tight * 1.3) return 0;
    VkImageCreateInfo ci = *ci0; ci.flags |= VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT;
    VkImageFormatProperties ip;
    if (vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, ci.format, ci.imageType, ci.tiling, ci.usage, ci.flags, &ip)) return 0;
    VkImage img; if (vk.vkCreateImage(V.dev, &ci, NULL, &img)) return 0;
    VkMemoryRequirements mr; vk.vkGetImageMemoryRequirements(V.dev, img, &mr);
    uint32_t nr = 0; vk.vkGetImageSparseMemoryRequirements(V.dev, img, &nr, NULL);
    VkSparseImageMemoryRequirements rq[4]; if (nr > 4) nr = 4; vk.vkGetImageSparseMemoryRequirements(V.dev, img, &nr, rq);
    int k = -1; for (uint32_t i = 0; i < nr; i++) if (rq[i].formatProperties.aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) k = (int)i;
    VkDeviceSize page = mr.alignment;
    if (k < 0 || !page) { vk.vkDestroyImage(V.dev, img, NULL); return 0; }
    VkExtent3D g = rq[k].formatProperties.imageGranularity; uint32_t first = rq[k].imageMipTailFirstLod; if (first > ci.mipLevels) first = ci.mipLevels;
    int single = (rq[k].formatProperties.flags & VK_SPARSE_IMAGE_FORMAT_SINGLE_MIPTAIL_BIT) != 0;
    uint64_t ntile = 0;
    for (uint32_t l = 0; l < first; l++) { uint32_t lw = ci.extent.width >> l, lh = ci.extent.height >> l; lw = lw ? lw : 1; lh = lh ? lh : 1;
        ntile += (uint64_t)((lw + g.width - 1) / g.width) * ((lh + g.height - 1) / g.height); }
    ntile *= ci.arrayLayers;
    uint32_t ntail = first < ci.mipLevels && rq[k].imageMipTailSize ? (single ? 1 : ci.arrayLayers) : 0;
    VkDeviceSize tailsz = (rq[k].imageMipTailSize + page - 1) / page * page, total = ntile * page + ntail * tailsz;
    uint32_t mt = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (!g.width || !g.height || (double)total > (double)dense * 0.85 || mt == UINT32_MAX || ntile > 4000000) { vk.vkDestroyImage(V.dev, img, NULL); return 0; }
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = total, .memoryTypeIndex = mt};
    VkDeviceMemory dm; if (vk.vkAllocateMemory(V.dev, &ai, NULL, &dm)) { vk.vkDestroyImage(V.dev, img, NULL); return 0; }
    VkSparseImageMemoryBind *b = malloc((size_t)ntile * sizeof *b); VkSparseMemoryBind *tb = ntail ? malloc(ntail * sizeof *tb) : NULL;
    if (!b || (ntail && !tb)) { free(b); free(tb); vk.vkFreeMemory(V.dev, dm, NULL); vk.vkDestroyImage(V.dev, img, NULL); return 0; }
    uint64_t n = 0; VkDeviceSize off = 0;
    for (uint32_t ly = 0; ly < ci.arrayLayers; ly++)
        for (uint32_t l = 0; l < first; l++) { uint32_t lw = ci.extent.width >> l, lh = ci.extent.height >> l; lw = lw ? lw : 1; lh = lh ? lh : 1;
            for (uint32_t y = 0; y < lh; y += g.height) for (uint32_t x = 0; x < lw; x += g.width, n++, off += page)
                b[n] = (VkSparseImageMemoryBind){{VK_IMAGE_ASPECT_COLOR_BIT, l, ly}, {(int32_t)x, (int32_t)y, 0},
                    {x + g.width <= lw ? g.width : lw - x, y + g.height <= lh ? g.height : lh - y, 1}, dm, off, 0}; }
    for (uint32_t i = 0; i < ntail; i++, off += tailsz)
        tb[i] = (VkSparseMemoryBind){rq[k].imageMipTailOffset + i * rq[k].imageMipTailStride, rq[k].imageMipTailSize, dm, off, 0};
    VkSparseImageMemoryBindInfo ib = {img, (uint32_t)ntile, b}; VkSparseImageOpaqueMemoryBindInfo ob = {img, ntail, tb};
    VkBindSparseInfo bi = {VK_STRUCTURE_TYPE_BIND_SPARSE_INFO, .imageOpaqueBindCount = ntail ? 1 : 0, .pImageOpaqueBinds = &ob, .imageBindCount = 1, .pImageBinds = &ib};
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VkFence fe; VkResult r = vk.vkCreateFence(V.dev, &fi, NULL, &fe);
    { void vka_gp_foreign(const char *); vka_gp_foreign("sparse bind"); }   // (DM_VK_GPUPROF timeline)
    if (!r) { vka_submit_drain(); pthread_mutex_lock(&V.qmu); r = vk.vkQueueBindSparse(V.q, 1, &bi, fe); pthread_mutex_unlock(&V.qmu);
              if (!r) r = vk.vkWaitForFences(V.dev, 1, &fe, VK_TRUE, 2000000000ull); vk.vkDestroyFence(V.dev, fe, NULL); }
    free(b); free(tb);
    if (r) { static _Atomic int nr_; if (atomic_fetch_add(&nr_, 1) < 4) VRED("padded image as sparse: bind %d, the dense image instead", r);
             vk.vkFreeMemory(V.dev, dm, NULL); vk.vkDestroyImage(V.dev, img, NULL); return 0; }
    vk.vkDestroyImage(V.dev, im->img, NULL);   // the dense one: no memory bound to it yet
    im->img = img; im->pad_mem = dm; im->bytes = total;
    static _Atomic uint64_t saved; uint64_t sv = atomic_fetch_add(&saved, dense - total) + (dense - total);
    static _Atomic int nl; int c = atomic_fetch_add(&nl, 1);
    if (c < 8 || c % 200 == 0) VLOG("padded image as sparse: %ux%u x%u levels %u VkFormat %d: %.1f MiB bound instead of %.1f (blocks %.1f); %.0f MiB saved so far (%d images)",
                                     ci.extent.width, ci.extent.height, ci.arrayLayers, ci.mipLevels, (int)ci.format, total / 1048576.0, dense / 1048576.0, tight / 1048576.0, sv / 1048576.0, c + 1);
    return 1;
}

// DM_VK_IMG_CHURN=n (live, diagnostic): the next n images made and destroyed, one line each (which images a scene makes and lets go again, frame after frame)
static void churn_log(char what, const vka_img *im) {
    static int last; static _Atomic int left; int n = VKA_ENV("DM_VK_IMG_CHURN", 0); if (n != last) { last = n; atomic_store(&left, n); }
    if (n <= 0 || atomic_fetch_sub(&left, 1) <= 0) return;
    uint64_t vka_frame(void);
    VLOG("image %s: serial %llu %ux%u layers %u levels %u format %#x %.2f MiB at %p mode %d gpu_owned %d zero-shared %d, frame %llu", what == '+' ? "made" : "destroyed", (unsigned long long)im->serial,
         im->w, im->h, im->layers, im->levels, im->d.format, im->bytes / 1048576.0, (const void *)im->mem, im->mode, im->gpu_owned, im->m.z != 0, (unsigned long long)vka_frame());
}
static void img_destroy(void *arg) {
    vka_img *im = arg;
    if (im->par) {   // a level child: its views only (the image and its memory are its parent's)
        for (view_ent *v = im->views, *n; v; v = n) { n = v->next; vk.vkDestroyImageView(V.dev, v->v, NULL); free(v); }
        free(im->snap); free(im); return; }
    churn_log('-', im);
    if (im->zold) { img_destroy(im->zold); im->zold = NULL; }   // (the zero-shared image it left: no holder is left either)
    for (view_ent *v = im->views, *n; v; v = n) { n = v->next; vk.vkDestroyImageView(V.dev, v->v, NULL); free(v); }
    if (im->rs) { vks_free(im->rs); vks_va_give(im->va); }   // (its binds dropped or run first)
    if (im->img) vk.vkDestroyImage(V.dev, im->img, NULL);
    if (im->pad_mem) vk.vkFreeMemory(V.dev, im->pad_mem, NULL);   // (img_destroy runs after the GPU is done: vka_after)
    vka_imem_free(&im->m);   // after the image: its run or allocation (vka_after: the GPU is done with it)
    free(im->snap); free(im);
}
static inline void im_unhold_locked(vka_img *im) {
    if (!im) return;
    if (im->holds > 0) im->holds--;
    if (!im->holds && im->zold) {
        vka_retire(vka_fence_last() + 1, img_destroy, im->zold);
        im->zold = NULL;
    }
}
#define VIEWS(im) (*(view_ent **)&(im)->views)

// The recording thread's memo of texture ID -> view (vka_tex_id_view_rec) and sampler ID -> sampler (vka_samp_id_rec): an entry holds while the ID was not registered
// again (g_tver / g_sver, per ID) and no texture mapping was dropped or image let go since (g_tgen). It saves the table lock and the lookups 3-4 times a texture binding
static vka_img *g_big[64]; static int g_nbig;   // large images (DM_VK_BIGIMG_MB), for the storage overlap check (big_note)
static vka_img *g_lrz_prev;   // the depth image of the last pass that had one (vka_lrz_touch), under g_tmu
// Parked images (DM_VK_IMG_PARK=<frames>, live): an image whose last texture object was finalized waits that many frames, unmapped but live, before it
// goes, and a texture object made over the same storage and shape in that time takes it again (vka_tex_get's live_first walk) instead of a new image. Ocarina of Time
// finalizes and makes again its half- and quarter-resolution targets' texture objects: one 960x540 target was made 118 times in 30 s, and 1.5-3 GiB of images were made
// per 30 s, most of them made before. Only the Finalize path parks (g_park_ok); an eviction, a pool's drop or the expiry lets the image go at once
enum { PARK_N = 256 };
static struct { vka_img *im; uint64_t frame; int frame_only; } g_park[PARK_N];
static int g_npark, g_park_ok; static uint64_t g_park_n, g_park_revived, g_park_expired;   // (under g_tmu)
static uint64_t g_sup_n, g_sup_ev;   // DM_VK_IMG_SUPERSEDE: GPU-written images marked superseded, and evicted so (under g_tmu)
static int park_frames(const vka_img *im, int configured) {
    // The guest pool keeps its bytes after Finalize. Keep GPU-written images briefly so a new object for the same storage can still sample them.
    return configured >= 0 ? configured : im->gpu_owned && im->mem ? 2 : 0;
}
static int park_add(vka_img *im) {
    int configured = VKA_ENV("DM_VK_IMG_PARK", -1);
    if (!park_frames(im, configured) || g_npark >= PARK_N) return 0;
    uint64_t frame = vka_frame();
    // A resolution change can retire a full set of targets while the replay still reads this frame's draws.
    // Keep the 32-entry reuse budget across frames. Beyond it, retain only GPU storage touched in the current
    // frame, until the next frame's first prune. Otherwise a later sample can recreate the same target empty.
    int frame_only = configured < 0 && g_npark >= 32;
    if (frame_only && (!frame || im->last_frame != frame)) return 0;
    g_park[g_npark].frame_only = frame_only;
    // The parking list takes the texture reference as it stands. A concurrent view keeps its own reference.
    g_park[g_npark].im = im; g_park[g_npark].frame = frame; g_npark++; g_park_n++; return 1;
}
static int park_del(vka_img *im) { for (int i = 0; i < g_npark; i++) if (g_park[i].im == im) { g_park[i] = g_park[--g_npark]; return 1; } return 0; }
static void abc_settle_locked(void);
// An image a pool slot named, let go: parts on the GPU and those recorded until that slot is written again read it through the slot. It is kept (DM_VK_POOL_SWAP_LATE,
// live, default 1) ZOMB_FRAMES frames, or until a put-off slot write that names it is done (slot_late_locked, zomb_poll_locked); it is out of the maps and the live list
// at once. Ocarina of Time re-registers its baked-lighting atlases under the same IDs: without this, black or neon lighting for a frame (Zora's Domain; Asterwake 7e0ee4bb).
// Caller holds g_tmu; 1 = kept
enum { ZOMB_FRAMES = 3, LATE_FRAMES = 4 };
typedef struct { vka_img *im; uint64_t frame; } zomb_t;
static zomb_t *g_zomb; static int g_nzomb, g_zombcap; static uint64_t g_zomb_n;
static int zomb_keep_locked(vka_img *im) {
    if (!im->pool_named || !VKA_ENV("DM_VK_POOL_SWAP_LATE", 1)) return 0;
    if (g_nzomb == g_zombcap) { int n = g_zombcap ? g_zombcap * 2 : 256; zomb_t *a = realloc(g_zomb, (size_t)n * sizeof *a); if (!a) return 0; g_zomb = a; g_zombcap = n; }
    g_zomb[g_nzomb++] = (zomb_t){im, vka_frame()}; g_zomb_n++;
    return 1;
}
static void unref_locked(vka_img *im) {
    atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release); tex_epoch_bump();
    if (im->abc && im->refs <= im->holds + 1) { abc_settle_locked(); im->last_fence = vka_fence_last() + 1; }   // DM_VK_ASYNC_BC: its batch to the queue before the image goes (or is parked)
    // Finalize may run while the recording thread holds a view. Transfer the last texture reference before dropping it,
    // or release_view_locked will destroy the GPU content when it drops the temporary hold. Other serials still own their references.
    if (g_park_ok && !im->smap_n && im->refs == im->holds + 1 && !im->par && !im->nkids && !im->is_video && park_add(im)) return;
    if (--im->refs) return;
    if (g_lrz_prev == im) g_lrz_prev = NULL;   // (vka_lrz_touch)
    map_del_im(im);
    if (im->par) {   // a level child: destroyed after its last use, then its reference on the parent let go (the parent's image outlives the child's views' use)
        vka_img *p = im->par; uint64_t f = im->last_fence ? im->last_fence : (vka_fence_last() + 1);
        p->nkids--; if (f > p->last_fence) p->last_fence = f;
        vka_retire(f, img_destroy, im);
        unref_locked(p); return; }
    live_del(im);
    for (int i = 0; i < g_nbig; i++) if (g_big[i] == im) { g_big[i] = g_big[--g_nbig]; break; }
    g_img_bytes -= im->bytes;
    if (im->soft) { g_soft_n--; g_soft_bytes -= im->soft_saved; }
    if (zomb_keep_locked(im)) return;
    uint64_t f = im->last_fence ? im->last_fence : (vka_fence_last() + 1);
    vka_retire(f, img_destroy, im);
}
static void park_expire(uint64_t cur) {   // caller holds g_tmu: parked images past DM_VK_IMG_PARK frames (all of them once it is 0) go
    int configured = VKA_ENV("DM_VK_IMG_PARK", -1);
    for (int i = 0; i < g_npark; ) {
        vka_img *im = g_park[i].im;
        if ((g_park[i].frame_only && cur != g_park[i].frame) || cur - g_park[i].frame >= (uint64_t)park_frames(im, configured)) { g_park[i] = g_park[--g_npark]; g_park_expired++; unref_locked(im); }
        else i++;
    }
}

// Textures of one memory and shape share an image (one storage, many texture objects: a clear through one and a present through another meet), and so do ones of another
// uncompressed colour format of the same texel size whose formats (storage and view) the image's format list takes: they see the image through views in their own format.
// A texture whose format the list lacks gets its own image of its format, and the pair is learned (Learned view formats, below), so the images made from then on, and in
// the next runs from their first use, take it and are shared. Shared without the format, its views fell back to the image's format (vka_view): DKB's R11G11B10 HDR target
// over an RGBA8 texture's memory was drawn and sampled as RGBA8 UNORM, and a colour attachment view in another format than the pipeline's rendering format breaks a valid
// usage rule. The split loses a bit-for-bit reinterpretation between the two formats through the memory in that run, which the format list never allowed anyway; it stays
// for the run without DM_TEMP's file, once the table is full, or under DM_VK_VIEW_LEARN=0. Not compressed textures of another format: a view takes only a format of the image's own compatibility class (BC1 and BC4 blocks have one size, as BC3, BC5, BC7 and ASTC 4x4 blocks have, but no view
// reinterprets one as the other), and view learning takes uncompressed pairs only, so a BC4 texture over a BC1 image's memory was sampled through the BC1 view: garbage.
// Such a texture gets its own image, filled from its own storage; what it loses is GPU content passing between the two through the memory, which compressed textures
// (never render targets) do not have
static int img_lists(const vka_img *a, VkFormat v) {   // the image's format list takes views in v (img_create)
    return vkfl_has(&a->fl, a->f.vk, v);
}
static int vl_learn(VkFormat a, VkFormat b, uint32_t w, uint32_t h);
static pthread_mutex_t g_vlmu;
static int same_shape(const vka_img *a, const tex_t *t, const vka_fmt *f, int learn) {   // learn = 0: a diagnostic's question (vka_cap_shared), nothing learned or logged
    if (a->mem != t->mem || a->d.target != t->d.target || a->d.width != t->d.width || a->d.height != t->d.height || a->d.depth != t->d.depth || a->d.levels != t->d.levels || a->d.samples != t->d.samples) return 0;
    if (a->f.vk == f->vk) return 1;
    if (!(a->f.kind <= 2 && f->kind <= 2 && a->f.bpb == f->bpb && !compressed(&a->f) && !compressed(f))) return 0;
    int lv = img_lists(a, f->vk), lw = img_lists(a, f->view);
    if (lv && lw) return 1;
    if (!learn) return 0;
    pthread_mutex_lock(&g_vlmu);   // (under g_tmu: the order vka_view takes them in)
    uint32_t hv = (f->vk == VK_FORMAT_R32_UINT || f->vk == VK_FORMAT_R32_SINT) ? 0 : 1;
    uint32_t hw = (f->view == VK_FORMAT_R32_UINT || f->view == VK_FORMAT_R32_SINT) ? 0 : 1;
    int l1 = !lv && vl_learn(a->f.vk, f->vk, 0, hv);
    int l2 = !lw && f->view != f->vk && vl_learn(a->f.vk, f->view, 0, hw);
    int learned = l1 || l2;
    pthread_mutex_unlock(&g_vlmu);
    static struct { VkFormat a, b; } seen[16]; static int ns; int k = 0;   // (under g_tmu)
    while (k < ns && !(seen[k].a == a->f.vk && seen[k].b == f->vk)) k++;
    if (k == ns && ns < 16) { seen[ns].a = a->f.vk; seen[ns++].b = f->vk;
        VLOG("textures of VkFormat %d and %d over the same memory (%ux%u): separate images, the first's format list cannot take the second%s", a->f.vk, f->vk, a->w, a->h,
             learned ? " (learned: images of the first format and this size made from now on, and in the next runs, take it and are shared)" : ""); }
    return 0;
}

// ---------- Learned view formats ----------
// Textures of one memory and shape share one image (same_shape) when the image's format list takes their formats: content passes between them through it, whatever the
// operation (draws, copies, clears, presents, write-back). Images keep Adreno's compression with a short format list (own format, sRGB twin) instead of a bare
// MUTABLE_FORMAT, and an image cannot take a new format once made, so the formats are learned: a texture of another format over the memory (same_shape), or a view asked
// in a format outside the list (vka_view: a texture view's own format), records the pair (image format, other format, size), and every image made from then on with that
// format and size takes the other format in its list (MUTABLE_FORMAT; that image loses UBWC). The pairs are kept in $DM_TEMP/vk_view_formats.txt, so the next run makes
// the image right from its first use. Meanwhile the texture gets its own image (same_shape), and a view keeps the fallback to the image's own format ([RED]) for the life
// of an image made before the pair was learned (its views are in use; replacing it would mean rebinding every view and descriptor); so it stays in a run without DM_TEMP,
// once the table is full (64 pairs) or with 4 formats learned for that image format and size (VL_PER_IMAGE).
// A pair is taken (learned, or read from the file) only when both formats are uncompressed colour formats (the image's kind 0, the view's also uint / sint) of one texel size: a format list may hold only formats
// compatible with the image's, and a bad pair in the file (an older build's, a hand edit) would break that rule on every image of its format in every run. The file is
// written whole (a temporary file renamed over it), so a run that ends while writing leaves the old one. DM_VK_VIEW_LEARN=0: nothing learned or read (views in the image's
// own format, as before)
typedef struct { VkFormat a, b; uint32_t w, h; } vlearn;
enum { NVL = 64 };
static vlearn g_vl[NVL]; static unsigned g_nvl; static char g_vl_path[1024]; static pthread_mutex_t g_vlmu = PTHREAD_MUTEX_INITIALIZER;
enum { VL_PER_IMAGE = VKFL_MAX };   // learned formats one image takes at most (vka_img.fl.x)   // under g_vlmu
static int vl_bytes(VkFormat v) {   // bytes per texel of an uncompressed colour (kind 0..2) format of the textures (an image's own format or its sRGB view format), else 0
    for (int nf = 1; nf < 0x100; nf++) {
        fmt_ent e = fmt_ent_of(nf); int bw = 0, bh = 0, bpb;
        if (e.vk == VK_FORMAT_UNDEFINED || !(e.vk == v || (e.srgb && srgb_twin(e.vk) == v) || raw_unorm_twin(e.vk) == v)) continue;
        return e.kind <= 2 && (bpb = nvn_fmt_bpb(nf, &bw, &bh)) && bw == 1 && bh == 1 ? bpb : 0;
    }
    return 0;
}
// The view format may be a uint / sint one of the texel size (Vulkan's compatibility classes for uncompressed colour formats are by size): Ocarina of Time's compute
// writes its 1440x810 B10G11R11 and RGBA8 scene targets through R32_UINT views; refused, its 3D world stayed black on the PowerVR (09.11.2026)
static int vl_pair_ok(VkFormat a, VkFormat b) { int n = vl_bytes(a); return n && a != b && n == vl_bytes(b); }
static void vl_save(void) {   // caller holds g_vlmu
    if (!g_vl_path[0]) return;
    char tmp[1100]; snprintf(tmp, sizeof tmp, "%s.%d.tmp", g_vl_path, (int)getpid());
    FILE *f = fopen(tmp, "we"); if (!f) { VRED("learned view formats: cannot write %s (errno %d): the pairs learned now are not kept", tmp, errno); return; }
    for (unsigned i = 0; i < g_nvl; i++) fprintf(f, "%u %u %u %u\n", (unsigned)g_vl[i].a, (unsigned)g_vl[i].b, g_vl[i].w, g_vl[i].h);
    int bad = fflush(f) != 0 || ferror(f); bad |= fclose(f) != 0;
    if (bad || rename(tmp, g_vl_path)) { VRED("learned view formats: cannot write %s (errno %d): the pairs learned now are not kept", g_vl_path, errno); unlink(tmp); }
}
// Read the persistent table during device setup, before texture users can hold either lock.
void vka_tex_load_views(void) {
    const char *t = getenv("DM_TEMP"); if (!t || !*t) return;
    snprintf(g_vl_path, sizeof g_vl_path, "%s/vk_view_formats.txt", t);
    FILE *f = fopen(g_vl_path, "re"); if (!f) return;
    char ln[128]; int dropped = 0;
    while (g_nvl < NVL && fgets(ln, sizeof ln, f)) {
        unsigned a, b, w, h; char more;
        // (0, 0) = image-intent all sizes (R32_UINT); (0, 1) = any image all sizes; (w>0, h>0) = exact size
        if (sscanf(ln, "%u %u %u %u %c", &a, &b, &w, &h, &more) != 4 || (!w && h > 1) || (w && !h) || !vl_pair_ok((VkFormat)a, (VkFormat)b)) { dropped++; continue; }
        int dup = 0, same = 0;
        for (unsigned i = 0; i < g_nvl; i++) { dup |= g_vl[i].a == (VkFormat)a && g_vl[i].b == (VkFormat)b && g_vl[i].w == w && g_vl[i].h == h; same += g_vl[i].a == (VkFormat)a && g_vl[i].w == w && g_vl[i].h == h; }
        if (dup || same >= VL_PER_IMAGE) { dropped++; continue; }
        g_vl[g_nvl++] = (vlearn){(VkFormat)a, (VkFormat)b, w, h};
    }
    fclose(f);
    if (g_nvl || dropped) {
        char pairs[768] = ""; size_t po = 0;
        for (unsigned i = 0; i < g_nvl && po + 28 < sizeof pairs; i++)
            po += (size_t)snprintf(pairs + po, sizeof pairs - po, "%s%u->%u(%ux%u)", i ? " " : ": ", (unsigned)g_vl[i].a, (unsigned)g_vl[i].b, g_vl[i].w, g_vl[i].h);
        if (g_nvl && po + 28 >= sizeof pairs) snprintf(pairs + po, sizeof pairs - po, " ...");
        VLOG("learned view formats %s: %u pairs%s (images of those formats and sizes take the second format in their format list)%s", g_vl_path, g_nvl, pairs,
             dropped ? "; dropped lines that are not a pair of uncompressed colour formats of one texel size, duplicates and those past 4 for one format and size (the file is written again without them)" : "");
    }
    if (dropped) vl_save();
}
// img: the texture has image intent (NVN_TEXTURE_FLAGS_IMAGE, or bound to an image slot): it also takes the pairs learned from shader-image views, which are kept for every
// size (w = h = 0 in the table). Those come from a texture view in another format of the same texel size that a compute pass binds as a storage image (Ocarina of Time binds
// its RGBA8, R11G11B10 and RGB9E5 targets as r32ui images for atomics and packed writes), and dynamic resolution gives the target a new size every few frames: a pair keyed
// by the size missed at each one, and the pass read and wrote through the target's own format (or nothing)
static int vl_formats(VkFormat a, uint32_t w, uint32_t h, int img, VkFormat *out, int max) {   // caller holds g_vlmu
    if (!VKA_ENV("DM_VK_VIEW_LEARN", 1)) return 0;
    int n = 0;
    for (unsigned i = 0; i < g_nvl && n < max; i++) if (g_vl[i].a == a && ((g_vl[i].w == w && g_vl[i].h == h) || (img && !g_vl[i].w && !g_vl[i].h) || (!g_vl[i].w && g_vl[i].h == 1))) { int dup = 0; for (int k = 0; k < n; k++) dup |= out[k] == g_vl[i].b; if (!dup) out[n++] = g_vl[i].b; }   // (vl_learn and vl_load keep at most VL_PER_IMAGE a format and size)
    return n;
}
static int vl_learn(VkFormat a, VkFormat b, uint32_t w, uint32_t h) {   // caller holds g_vlmu; 1 = new
    if (!VKA_ENV("DM_VK_VIEW_LEARN", 1) || !vl_pair_ok(a, b)) return 0;
    int same = 0;
    for (unsigned i = 0; i < g_nvl; i++) { if (g_vl[i].a == a && g_vl[i].b == b && g_vl[i].w == w && g_vl[i].h == h) return 0; same += g_vl[i].a == a && g_vl[i].w == w && g_vl[i].h == h; }
    if (g_nvl == NVL || same >= VL_PER_IMAGE) {
        static int nr; if (nr++ < 4) VRED("learned view formats: VkFormat %d as a view of VkFormat %d (%ux%u) not learned: %s", b, a, w, h, same >= VL_PER_IMAGE ? "that image format and size has 4 already" : "the table is full (64 pairs)");
        return 0;
    }
    g_vl[g_nvl++] = (vlearn){a, b, w, h};
    vl_save();
    return 1;
}

static VkImageViewType view_type(int target, uint32_t layers) {
    switch (target) {
    case NVN_TEXTURE_TARGET_1D: return VK_IMAGE_VIEW_TYPE_2D; case NVN_TEXTURE_TARGET_1D_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;   // one-row 2D images (img_create)
    case NVN_TEXTURE_TARGET_3D: return VK_IMAGE_VIEW_TYPE_3D;
    case NVN_TEXTURE_TARGET_2D_ARRAY: case NVN_TEXTURE_TARGET_2D_MULTISAMPLE_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case NVN_TEXTURE_TARGET_CUBEMAP: return layers >= 6 ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case NVN_TEXTURE_TARGET_CUBEMAP_ARRAY: return layers >= 12 ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    default: return VK_IMAGE_VIEW_TYPE_2D;
    }
}

uint64_t nvn_pool_live(const void *pool, unsigned *flags, int *sparse); int nvn_pool_registration_live(const tex_t *t, uint64_t gen); void nvn_pool_use(int on);   // hle_nvn.c: the replay reads a texture's pool only through it (the game may have finalized it)
uint64_t nvn_pool_fin(void);
static int pool_sparse(const void *pool) { int sp = 0; return pool && nvn_pool_live(pool, NULL, &sp) && sp; }
static unsigned pool_flags(const void *pool) { unsigned f = 0; nvn_pool_live(pool, &f, NULL); return f; }
uint64_t nvn_sparse_gen(void); uint64_t nvn_sparse_copy(const void *pool, void *dst, uint64_t a, uint64_t n);   // hle_nvn.c: sparse virtual pools
int nvn_sparse_since(const void *pool, uint64_t a, uint64_t n, uint64_t gen, uint64_t stamp); void nvn_sparse_protect(const void *pool, uint64_t a, uint64_t n);
int nvn_sparse_any(const void *pool, uint64_t a, uint64_t n); int nvn_sparse_mapped(const void *pool, uint64_t a, uint64_t n);
static void upload(vka_img *im, const tex_t *t, VkCommandBuffer cb);
static uint64_t g_rows_up;   // bytes of partial row re-uploads (upload_rows_tracked)

// ---------- Sparse textures: images of their mapped levels ----------
// A sampled texture of a sparse virtual pool holds what the physical pages mapped behind it hold (hle_nvn.c), and games map only part of it: Mario Kart World's 8192x8192 x 68-layer
// ASTC 8x8 arrays (1.45 GB each, 12 levels) have 25 to 130 MB mapped at the title, its levels from 2048 or 1024 texels down; 45 such textures were 8.8 GB uploaded in one frame
// ("Sparse texture arrays made at their full size" in docs/reference/nvn-objects.md). Vulkan's answer, sparse residency, does not fit them on the Adreno 840: its 3 GiB of sparse
// address space is under the 6.8 GB these textures span. So the image holds only the levels where pages are mapped: image level 0 is the texture's finest level with a mapped
// page in any layer (base), the finer ones are left out. A view or a target of a left-out level starts at the image's level 0 (the finest data there is). Sampling with an
// implicit level of detail picks the same texels as with the whole chain (normalized coordinates on an image 2^base times smaller: the level of detail is base lower, which is
// the level the image numbers from 0), except that the levels finer than base read base; an explicit level of detail, a texel fetch with a level or a size query sees the image's
// numbering (open, nvn-objects.md). Each level and layer is uploaded from the page table only when its pages or mappings change, unmapped pages as zero texels; when a finer level
// is mapped the image is made again with it (rebase), and when the finest mapped level becomes two or more levels coarser it is made again without the finer ones, which frees them.
// DM_VK_SPARSE_LEVELS=0 makes every sparse texture at its full size (the earlier behaviour)
static int sparse_sampled(const tex_t *t, const vka_fmt *f) {   // a sparse pool's texture whose content is its storage (storage_mode ST_SPARSE)
    const nvn_texdesc *d = &t->d;
    return t->mem && t->pool && pool_sparse(t->pool) && d->samples <= 1 && f->kind < 3 && d->target != NVN_TEXTURE_TARGET_BUFFER
        && !(d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_IMAGE));
}
// A sparse pool's SPARSE texture whose content is the GPU's (a render target or shader image: COMPRESSIBLE or IMAGE, which sparse_sampled leaves out): on the Switch only
// its mapped 64 KB pages have memory. Mario Kart World 1.8.0 makes ten of them after its first frames (16384x16384 R8, 8192x8192 RG16 / R16 terrain render targets, kartnative's
// note: 8-26 MB mapped each), 3.4 GB as dense images. A residency image from level 0 (the game renders into it), its tiles bound behind the mapped pages and nothing uploaded (sparse_bind)
static int sparse_gpu(const tex_t *t, const vka_fmt *f) {
    const nvn_texdesc *d = &t->d;
    return t->mem && t->pool && (d->flags & NVN_TEXTURE_FLAGS_SPARSE) && (d->flags & (NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_IMAGE)) && pool_sparse(t->pool) && d->samples <= 1
        && f->kind < 3 && (d->target == NVN_TEXTURE_TARGET_2D || d->target == NVN_TEXTURE_TARGET_2D_ARRAY) && !(d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET));
}
static int sparse_levels_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("DM_VK_SPARSE_LEVELS"); on = !e || atoi(e) != 0; } return on; }
static void sub_range(const nvn_texdesc *d, const nvn_texlayout *L, uint32_t lv, uint32_t ly, uint64_t *off, uint64_t *len) {   // level lv of layer ly in the storage
    uint32_t n = d->levels ? d->levels : 1;
    uint64_t o = nvn_tex_level_offset(d, lv), e = lv + 1 < n ? nvn_tex_level_offset(d, lv + 1) : L->layer_size;
    *off = (uint64_t)ly * L->layer_size + o; *len = e > o ? e - o : 0;
}
// The finest level with a mapped page in any layer (the image's base); the coarsest level when nothing is mapped. 3D textures keep every level (their depth halves with the level too).
// *vmin: the finest level from which every level of every layer is wholly mapped (the coarsest when none is), where views start (nvn_mtl.m sparse_view: the translator drops
// TEX's level-of-detail clamp and residency predicate, so a game that clamps its samples to the mapped levels would read the unmapped tiles of a partly mapped level as zeros)
static uint32_t sparse_base(const void *pool, const uint8_t *mem, const nvn_texdesc *d, const nvn_texlayout *L, uint32_t *vmin) {
    uint32_t n = d->levels ? d->levels : 1, layers = L->layers ? L->layers : 1, b = n - 1, r = n;
    if (vmin) *vmin = 0;
    if (d->target == NVN_TEXTURE_TARGET_3D || !sparse_levels_on()) return 0;
    for (uint32_t lv = 0; lv + 1 < n && b == n - 1; lv++)
        for (uint32_t ly = 0; ly < layers; ly++) { uint64_t o, l; sub_range(d, L, lv, ly, &o, &l); if (l && nvn_sparse_any(pool, (uint64_t)(uintptr_t)mem + o, l)) { b = lv; break; } }
    for (int full = 1; r > b && full; ) {
        for (uint32_t ly = 0; ly < layers && full; ly++) { uint64_t o, l; sub_range(d, L, r - 1, ly, &o, &l); full = !l || nvn_sparse_mapped(pool, (uint64_t)(uintptr_t)mem + o, l); }
        if (full) r--;
    }
    if (vmin) *vmin = r < n ? r : n - 1;
    return b;
}
// A sparse residency image (vka_sparse.c) instead of a dense one: a sampled sparse pool texture, 2D or 2D array, single-sampled, with NVN tiled levels from base on, whose dense
// image from base would take DM_VK_SPARSE_RES_MB (default 32) or more; or a GPU-written one (sparse_gpu) from level 0. Smaller ones stay dense (the tiles' bookkeeping and binds cost more than they save)
static int res_candidate(const tex_t *t, const vka_fmt *f, uint32_t base) {
    const nvn_texdesc *d = &t->d; uint32_t tw, th, td;
    if (!vks_on() || !(sparse_sampled(t, f) || (base == 0 && sparse_gpu(t, f))) || (d->target != NVN_TEXTURE_TARGET_2D && d->target != NVN_TEXTURE_TARGET_2D_ARRAY) || d->samples > 1) return 0;
    if (nvn_tex_sparse_tiles(d, &tw, &th, &td) <= (int)base || td != 1) return 0;
    uint64_t lo = nvn_tex_level_offset(d, base), ly = t->L.layer_size > lo ? t->L.layer_size - lo : 0;
    return (double)ly * (t->L.layers ? t->L.layers : 1) >= VKA_ENVF("DM_VK_SPARSE_RES_MB", 32.0) * 1048576.0;
}
static vka_img *img_create_(const tex_t *t, const vka_fmt *f, uint32_t base, int res, int *why, uint64_t *need);
// A sparse texture with no residency image (its format has no sparse residency, or the residency image was refused) is a dense image from base: Mario Kart World's 8192x8192 x68
// terrain arrays are 1.45 GB of ASTC 8x8 and 6.08 GB of BC6H each that way, of which the game maps 3-12%. The Adreno 840 gives sparse residency to no block-compressed format
// (probe 2026-11-03: vkGetPhysicalDeviceSparseImageFormatProperties returns no properties for any BC, ETC2 or ASTC format, with any usage, flags or format list; RGBA8 and
// RGBA16F have 128x128 / 128x64 tiles), and an uncompressed residency image would take 16x (ASTC 8x8 to RGBA8) or 8x (BC6H to RGBA16F) the bytes of each mapped tile and more
// sparse address space than the device has (4 GiB). So a dense image of a sparse texture starts at the finest level from base whose levels take at most DM_VK_SPARSE_DENSE_MB
// (default 128; NVN storage bytes, which the Vulkan image's size is close to; 0: no cap): its finer levels are left out and sampled from that level, as for the address space (bfloor). A platform limit, logged
static uint64_t dense_bytes(const nvn_texdesc *d, const nvn_texlayout *L, uint32_t b) {
    uint64_t lo = nvn_tex_level_offset(d, b); return (L->layer_size > lo ? L->layer_size - lo : 0) * (L->layers ? L->layers : 1);
}
static uint32_t dense_floor(const nvn_texdesc *d, const nvn_texlayout *L, uint32_t b) {
    double cap = VKA_ENVF("DM_VK_SPARSE_DENSE_MB", 128.0) * 1048576.0; uint32_t n = d->levels ? d->levels : 1;
    if (cap <= 0 || d->target == NVN_TEXTURE_TARGET_3D || !sparse_levels_on()) return b;
    while (b + 1 < n && (double)dense_bytes(d, L, b) > cap) b++;
    return b;
}
// The image of texture t from level base: a sparse residency image when it is one (res_candidate). One that does not fit the sparse address space starts at a coarser level
// (bfloor: its finer levels are left out, sampled from the coarser one; a platform limit, logged), down to where it is no candidate any more, then dense from there
static vka_img *img_create(const tex_t *t, const vka_fmt *f, uint32_t base) {
    uint32_t b = base; uint64_t need = 0; int wlast = 0;   // (the address space the last finer level asked for and did not get: once that much is free, a finer start is tried again, sparse_refresh)
    for (; res_candidate(t, f, b); b++) {
        int why = 0; vka_img *im = img_create_(t, f, b, 1, &why, &need); wlast = why;
        if (im) {
            im->bfloor = b > base ? b : 0; im->bneed = need;   // (0: nothing left out; a later rebase may go finer)
            if (b > base) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) { char st[256]; vks_stats(st, sizeof st);
                VRED("sparse texture serial %llu %ux%u layers %u format %#x: levels %u-%u left out, the sparse address space is full (%s)", (unsigned long long)t->serial, t->d.width, t->d.height,
                     im->layers, t->d.format, base, b - 1, st); } }
            churn_log('+', im); return im;
        }
        if (why != 1 || !sparse_sampled(t, f)) { b = base; break; }   // refused for another reason (3: the format has no sparse residency at this shape), or a GPU-written one (drawn into at level 0: no coarser start): dense from base
    }
    uint32_t bd = sparse_sampled(t, f) ? dense_floor(&t->d, &t->L, b) : b;   // (at most DM_VK_SPARSE_DENSE_MB from there)
    if (bd > b) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16)
        VRED("sparse texture serial %llu %ux%u layers %u format %#x: no residency image; dense from level %u (levels %u-%u left out: %.0f MiB from level %u, %.0f MiB from level %u, DM_VK_SPARSE_DENSE_MB)",
             (unsigned long long)t->serial, t->d.width, t->d.height, t->L.layers, t->d.format, bd, b, bd - 1, dense_bytes(&t->d, &t->L, b) / 1048576.0, b, dense_bytes(&t->d, &t->L, bd) / 1048576.0, bd); }
    int capped = bd > b; b = bd;
    vka_img *im = img_create_(t, f, b, 0, NULL, NULL);
    // dcap only when residency is not to be tried again (a transient refusal, 2, retries it at the next finer start: sparse_refresh does not clamp it)
    if (im) { im->bfloor = b > base ? b : 0; im->bneed = need; im->dcap = (uint8_t)(capped && wlast != 2); }
    if (im && b > base && !capped) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16)
        VRED("sparse texture serial %llu %ux%u format %#x: dense from level %u (levels %u-%u left out: the sparse address space is full)", (unsigned long long)t->serial, t->d.width, t->d.height, t->d.format, b, base, b - 1); }
    if (im) churn_log('+', im);
    return im;
}
static int img_linear_zero(vka_img *im, VkImageCreateInfo ci, const uint32_t *formats, uint32_t nformats) {
    // Start with large sparse color targets in the tested UNORM formats.
    unsigned excluded = NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_DISPLAY;
    if (!g_zwant || !vka_shader_direct_images() || !VKA_ENV("DM_VK_ZSHARE", 1) || !im->vpool || im->is_video || im->fl.any ||
        im->d.target != NVN_TEXTURE_TARGET_2D || !(im->d.flags & NVN_TEXTURE_FLAGS_SPARSE) || (im->d.flags & excluded) ||
        im->base || im->layers != 1 || im->samples != 1 || im->L.size < (128ull << 20) ||
        (ci.format != VK_FORMAT_R8_UNORM && ci.format != VK_FORMAT_R16_UNORM && ci.format != VK_FORMAT_R16G16_UNORM)) return 0;
    VkFormatFeatureFlags sampled = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    VkFormatFeatureFlags source = sampled | VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    VkFormatProperties p;
    vk.vkGetPhysicalDeviceFormatProperties(V.pd, ci.format, &p);
    source |= p.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_MINMAX_BIT;
    if ((p.linearTilingFeatures & source) != source) return 0;
    for (uint32_t i = 0; i < nformats; i++) {
        vk.vkGetPhysicalDeviceFormatProperties(V.pd, (VkFormat)formats[i], &p);
        VkFormatFeatureFlags view = sampled | (p.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_MINMAX_BIT);
        if ((p.linearTilingFeatures & view) != view) return 0;
    }
    ci.flags |= VK_IMAGE_CREATE_ALIAS_BIT;
    ci.tiling = VK_IMAGE_TILING_LINEAR;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ci.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    VkImageFormatProperties lim;
    if (vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, ci.format, ci.imageType, ci.tiling, ci.usage, ci.flags, &lim) ||
        im->w > lim.maxExtent.width || im->h > lim.maxExtent.height || im->levels > lim.maxMipLevels) return 0;
    if (vk.vkCreateImage(V.dev, &ci, NULL, &im->img)) return 0;
    uint64_t fresh = 0;
    if (vka_imem_bind_linear_zero(im->img, &im->m, &fresh)) {
        vk.vkDestroyImage(V.dev, im->img, NULL);
        im->img = VK_NULL_HANDLE;
        return 0;
    }
    im->usage = ci.usage;
    im->cflags = ci.flags;
    if (fresh) vka_mem_grew(fresh);
    g_img_made_n++;
    g_img_made_b += fresh;
    made_note((uint64_t)(uintptr_t)im->mem, im->w, im->h, im->layers, im->levels, im->d.format, im->d.flags, im->m.size);
    static _Atomic int logged;
    if (atomic_fetch_add(&logged, 1) < 32)
        VLOG("linear zero image: serial %llu %ux%u format %d, %u mips, %.2f MiB requirements, %.2f MiB newly allocated",
             (unsigned long long)im->serial, im->w, im->h, ci.format, im->levels, im->m.size / 1048576.0, fresh / 1048576.0);
    return 1;
}
// res: a sparse residency image; *why (with res, on NULL): 1 = the sparse address space is full, 2 = refused otherwise (a dense one may be made), 3 = the format has no sparse
// residency at this shape (a dense one may be made)
static vka_img *img_create_(const tex_t *t, const vka_fmt *f, uint32_t base, int res, int *why, uint64_t *need) {
    const nvn_texdesc *d = &t->d;
    if (d->target == NVN_TEXTURE_TARGET_BUFFER) { VRED_ONCE("texture buffers are not images yet (first: serial %llu)", (unsigned long long)t->serial); return NULL; }
    vka_img *im = calloc(1, sizeof *im);
    if (!im) {
        if (why) *why = 2;
        VRED_ONCE("out of host memory while creating texture serial %llu", (unsigned long long)t->serial);
        return NULL;
    }
    im->serial = t->serial; im->mem = t->mem; im->d = *d; im->L = t->L; im->f = *f; im->refs = 1;
    im->last_frame = vka_frame();
    im->last_fence = vka_fence_use();
    int is3d = d->target == NVN_TEXTURE_TARGET_3D, is1d = d->target == NVN_TEXTURE_TARGET_1D || d->target == NVN_TEXTURE_TARGET_1D_ARRAY;
    im->w = d->width ? d->width : 1; im->h = is1d ? 1 : d->height ? d->height : 1; im->depth = is3d ? (d->depth ? d->depth : 1) : 1;
    uint32_t vstride = 0;
    int is_vid = dm_codec_is_video_mem(im->mem, im->L.size, &vstride);
    if (is_vid) {
        im->is_video = 1;
        im->d.flags |= NVN_TEXTURE_FLAGS_LINEAR;
        if (!im->d.stride) im->d.stride = vstride ? vstride : 7680;
        VLOG("video texture serial %llu %ux%u: mem=%p size=%llu is_vid=%d vstride=%u flags=%#x",
             (unsigned long long)im->serial, im->w, im->h, (const void *)im->mem, (unsigned long long)im->L.size, is_vid, im->d.stride, im->d.flags);
    }
    if (t->pool && pool_sparse(t->pool)) im->vpool = t->pool;
    im->pool = t->pool; im->pfin = nvn_pool_fin(); im->pgen = nvn_pool_live(t->pool, NULL, NULL);   // (the count first: a pool event in between is seen at the next check)
    // 1D and 1D-array textures are one-row 2D / 2D-array images, as nvn_mtl.m makes them: the translator declares every such read as a 2D one (no Dim1D in any DKB module),
    // and Vulkan has no 2D view of a 1D image, so a 1D image read as unbound
    im->layers = is3d ? 1 : t->L.layers ? t->L.layers : 1; im->levels = d->levels ? d->levels : 1; im->samples = d->samples > 1 ? (uint32_t)d->samples : 1;
    if (base >= im->levels || is3d) base = 0;
    im->base = base; im->levels -= base; im->w = im->w >> base ? im->w >> base : 1; im->h = im->h >> base ? im->h >> base : 1;
    im->aspect = aspect_of(f->kind);
    VkFormatFeatureFlags ff = feats(f->vk);
    VkImageUsageFlags u = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (ff & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) u |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if ((ff & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) && !compressed(f)) u |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (ff & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) u |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if ((ff & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) && (d->flags & NVN_TEXTURE_FLAGS_IMAGE)) u |= VK_IMAGE_USAGE_STORAGE_BIT;
    // Views in another format: only an 8-bit / BC / ASTC UNORM image as its sRGB twin (NVN sRGB formats are stored as UNORM, and UNORM textures have sRGB views; the
    // only reinterpretation DKB's level makes). A two-entry format list instead of a bare MUTABLE_FORMAT keeps Adreno's UBWC compression on the image; every other image
    // takes views of its own format only
    // DM_VK_UBWC=0: every colour image MUTABLE_FORMAT without a list, as before (any view format; no UBWC on Adreno)
    int is_pvr = V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY;
    int ubwc = VKA_ENV("DM_VK_UBWC", !is_pvr);   // currently 0 by default on PowerVR until A/B confirms 1 (note: comp=0 is DEFAULT/TFBC allowed, comp=0x4 is DISABLED; bare MUTABLE_FORMAT forces comp=0x4 on all colour RTs)
      // live: images made from now on; DM_VK_UBWC=1 restores format lists on PowerVR
    VkFormat alt = f->kind == 0 && srgb_twin(f->vk) != f->vk ? srgb_twin(f->vk) :
                   f->kind == 0 && raw_unorm_twin(f->vk) != f->vk ? raw_unorm_twin(f->vk) : VK_FORMAT_UNDEFINED;
    im->fl = (vkfl){0};
    if (ubwc && f->kind <= 2) { VkFormat x[VKFL_MAX]; pthread_mutex_lock(&g_vlmu); im->fl.nx = vl_formats(f->vk, im->w, im->h, (d->flags & NVN_TEXTURE_FLAGS_IMAGE) != 0, x, VL_PER_IMAGE); pthread_mutex_unlock(&g_vlmu); for (int k = 0; k < im->fl.nx; k++) im->fl.x[k] = (uint32_t)x[k]; }   // learned view formats
    if (ubwc) im->fl.alt = (uint32_t)alt; else im->fl.any = f->kind <= 2;
    uint32_t fls[2 + VKFL_MAX]; int nfl = ubwc ? vkfl_entries(&im->fl, (uint32_t)f->vk, fls) : 0;   // (own format first, no UNDEFINED entry)
    VkImageFormatListCreateInfo fli = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, .viewFormatCount = (uint32_t)nfl, .pViewFormats = (const VkFormat *)fls};
    VkImageCreateFlags fl = nfl || im->fl.any ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
    // A texture with image intent whose own format has no storage use (RGB9E5, R11G11B10 on some drivers) but a listed view format has (R32_UINT): storage use through
    // that view (EXTENDED_USAGE); views in formats without it leave storage out (vka_view)
    if (!(u & VK_IMAGE_USAGE_STORAGE_BIT) && (d->flags & NVN_TEXTURE_FLAGS_IMAGE) && ubwc && f->kind <= 2)
        for (int k = 0; k < im->fl.nx; k++) if (feats((VkFormat)im->fl.x[k]) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) { u |= VK_IMAGE_USAGE_STORAGE_BIT; fl |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT; break; }
    if (!res && !is3d && !is1d && im->w == im->h && im->layers >= 6 && im->layers % 6 == 0 && im->samples == 1) fl |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    uint32_t rtw = 0, rth = 0, rtd = 0; int ntl = res ? nvn_tex_sparse_tiles(d, &rtw, &rth, &rtd) : 0;
    if (res) {   // the format takes sparse residency at this shape, with the usage it would have (storage use dropped: sampled sparse textures have none)
        VkImageFormatProperties sp = {0}; uint32_t nsp = 0;
        VkImageCreateFlags sfl = fl | VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT;
        int gpu = !sparse_sampled(t, f);   // (sparse_gpu: drawn into, so its attachment and storage use stay, or no residency image)
        if (!gpu) u &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT;
        VkResult r1 = vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, f->vk, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, u, sfl, &sp), r2 = r1;
        if (r1 && !gpu) { u &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; r2 = vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, f->vk, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, u, sfl, &sp); }
        if (!r2 && sp.maxArrayLayers >= im->layers && sp.maxMipLevels >= im->levels)
            vk.vkGetPhysicalDeviceSparseImageFormatProperties(V.pd, f->vk, VK_IMAGE_TYPE_2D, VK_SAMPLE_COUNT_1_BIT, u, VK_IMAGE_TILING_OPTIMAL, &nsp, NULL);
        if (!nsp || ntl <= (int)base) {   // logged once per VkFormat (up to 8 formats), with what refused it
            static _Atomic int seen[8]; int k = 0; for (; k < 8; k++) { int e = 0; if (atomic_compare_exchange_strong(&seen[k], &e, (int)f->vk) || e == (int)f->vk) break; }
            static _Atomic int logged[8]; if (k < 8 && !atomic_exchange(&logged[k], 1))
                VRED("VkFormat %d (serial %llu): no sparse residency at %ux%u x%u levels %u: format query %d/%d (layers %u levels %u), %u sparse format properties, usage %#x, flags %#x%s, NVN tiled levels %d from %u: dense images instead",
                     f->vk, (unsigned long long)t->serial, im->w, im->h, im->layers, im->levels, r1, r2, sp.maxArrayLayers, sp.maxMipLevels, nsp, u, sfl, nfl ? " (format list)" : "", ntl, base);
            *why = 3; free(im); return NULL; }
        fl = sfl;
    }
    // A 3D texture is drawn into slice by slice (NVN render target views of its slices, or all of them layered): 2D / 2D-array views of slices need this (Vulkan 1.1 maintenance1)
    if (is3d && (u & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) fl |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    // Zero-shared images (below): a large GPU-content image the caller makes (g_zwant: vka_tex_get, its content ST_ZERO) is made to alias the zeroed memory of its create info
    int zs = g_zwant && VKA_ENV("DM_VK_ZSHARE", 1) && vkz_candidate(t->L.size, (uint64_t)(VKA_ENVF("DM_VK_ZSHARE_MB", 4.0) * 1048576.0),
                                                                    vkz_max(f->kind >= 3, V.driver_id == VK_DRIVER_ID_MESA_TURNIP, (int64_t)VKA_ENVF("DM_VK_ZSHARE_MAX_MB", -1.0)), res, im->samples, is3d, compressed(f),
                                                                    (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_DISPLAY)) != 0);
    if (zs) fl |= VK_IMAGE_CREATE_ALIAS_BIT;
    VkImageType it = is3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    VkImageFormatProperties ip;
    for (int k = 0; k < 3 && vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, f->vk, it, VK_IMAGE_TILING_OPTIMAL, u, fl, &ip); k++)
        u &= k == 0 ? ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT : ~(VkImageUsageFlags)(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    im->usage = u; im->cflags = fl; im->nvf = (uint32_t)nfl; memcpy(im->vf, fls, sizeof im->vf);   // (fls: 2 + VKFL_MAX entries, as vf)
    int tfbc = V.img_comp ? (int)VKA_ENV("DM_VK_TFBC", is_pvr ? 1 : -1) : -1;
    VkImageCompressionControlEXT icc = {VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT, .pNext = nfl ? &fli : NULL,
        .flags = tfbc == 0 ? VK_IMAGE_COMPRESSION_DISABLED_EXT : tfbc == 2 ? VK_IMAGE_COMPRESSION_FIXED_RATE_DEFAULT_EXT : VK_IMAGE_COMPRESSION_DEFAULT_EXT};
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = tfbc >= 0 ? (const void *)&icc : (nfl ? (const void *)&fli : NULL), .flags = fl, .imageType = it, .format = f->vk, .extent = {im->w, im->h, im->depth}, .mipLevels = im->levels,
        .arrayLayers = im->layers, .samples = (VkSampleCountFlagBits)im->samples, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = u, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    if (!res && img_linear_zero(im, ci, fls, (uint32_t)nfl)) return im;
    // Some Turnip builds choose compression from the base format alone. An RGB9E5 view cannot
    // decode UBWC blocks written through R32_UINT. Keep the view list in the creation chain.
    _Static_assert(VKFL_RGB9E5 == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 && VKFL_R32_UINT == VK_FORMAT_R32_UINT, "vka_fmtlist.h packed views");
    VkImageCompressionControlEXT compression = {VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT,
        .pNext = (void *)ci.pNext, .flags = VK_IMAGE_COMPRESSION_DISABLED_EXT};
    // Driver workaround: the Turnip-only feature also covers sampled D16 depth arrays (docs/reference/rendering.md).
    _Static_assert(VKFL_D16 == VK_FORMAT_D16_UNORM && VKFL_USAGE_SAMPLED == VK_IMAGE_USAGE_SAMPLED_BIT &&
                   VKFL_USAGE_DEPTH == VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, "vka_fmtlist.h depth arrays");
    if (V.image_compression_control && (vkfl_rgb9e5_storage(&im->fl, f->vk, u) ||
        vkfl_turnip_depth_array(V.props.deviceID, f->vk, im->layers, u))) ci.pNext = &compression;
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &im->img);
    if (r && res) { VRED_ONCE("sparse residency image of serial %llu: vkCreateImage %d: dense images instead", (unsigned long long)t->serial, r); *why = 2; free(im); return NULL; }
    if (r) { VRED("texture serial %llu %ux%ux%u format %#x (VkFormat %d) levels %u layers %u samples %u: vkCreateImage %d", (unsigned long long)t->serial, im->w, im->h, im->depth, d->format, f->vk, im->levels, im->layers, im->samples, r); free(im); return NULL; }
    VkMemoryRequirements mr; vk.vkGetImageMemoryRequirements(V.dev, im->img, &mr);
    if (V.img_comp && vk.vkGetImageSubresourceLayout2EXT && !res && (u & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) && VKA_ENV("DM_VK_TFBC_LOG", 0)) {
        VkImageCompressionPropertiesEXT icp = {VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_PROPERTIES_EXT};
        VkSubresourceLayout2 sl = {VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2, .pNext = &icp};
        VkImageSubresource2 sr = {VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2, .imageSubresource = {(im->aspect & VK_IMAGE_ASPECT_COLOR_BIT) ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0}};
        vk.vkGetImageSubresourceLayout2EXT(V.dev, im->img, &sr, &sl);
        VLOG("tfbc rt serial %llu %ux%u fmt=%d mut=%d nfl=%d tfbc=%d: comp=%#x fixed=%#x size=%llu", (unsigned long long)t->serial, im->w, im->h, f->vk, !!(fl & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT), nfl, tfbc, icp.imageCompressionFlags, icp.imageCompressionFixedRateFlags, (unsigned long long)mr.size);
    }
    uint32_t mt = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0); if (mt == UINT32_MAX) mt = vka_mem_type(mr.memoryTypeBits, 0, 0);
    if (res) {   // no memory of its own: tiles bound as the page table maps them (vks_tile), the rest now (vks_new)
        int ok = mt != UINT32_MAX && mr.alignment && 0x10000 % mr.alignment == 0;
        if (ok && !vks_va_take(mr.size)) { vk.vkDestroyImage(V.dev, im->img, NULL); free(im); *why = 1; *need = mr.size; return NULL; }
        if (ok && !(im->rs = vks_new(im->img, mt, im->w, im->h, im->levels, im->layers, rtw, rth, (uint32_t)ntl - base))) { vks_va_give(mr.size); ok = 0; }
        else if (!ok) VRED_ONCE("sparse residency image of serial %llu: memory alignment %llu, type %u: dense images instead", (unsigned long long)t->serial, (unsigned long long)mr.alignment, mt);
        if (!ok) { vk.vkDestroyImage(V.dev, im->img, NULL); free(im); *why = 2; return NULL; }
        im->va = mr.size; im->rs_tw = rtw; im->rs_th = rth; im->bytes = 0;
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32) { char st[256]; vks_stats(st, sizeof st);
            VLOG("sparse residency image: serial %llu %ux%u layers %u levels %u+%u format %#x, tiles %ux%u, %u levels by tile, %.0f MiB of address space (%s)", (unsigned long long)t->serial, im->w, im->h,
                 im->layers, base, im->levels, d->format, rtw, rth, vks_tiled(im->rs), mr.size / 1048576.0, st); }
        return im;
    }
    if (!zs && !res && pad_sparse(im, &ci, f, mr.size)) { g_img_bytes += im->bytes; vka_mem_grew(im->bytes); return im; }
    int fresh = 0;
    if (zs && mt != UINT32_MAX) {   // the key: the whole create info (ALIAS_BIT in its flags), the format list, the memory type and requirements (images that may alias consistently)
        struct { VkImageCreateFlags fl; VkFormat f; VkImageType it; uint32_t w, h, dp, lv, ly, sm; VkImageUsageFlags u; uint32_t mt, nfl; int tfbc; VkFormat fls[6]; VkDeviceSize size, al; } k;
        memset(&k, 0, sizeof k);
        k.fl = fl; k.f = f->vk; k.it = it; k.w = im->w; k.h = im->h; k.dp = im->depth; k.lv = im->levels; k.ly = im->layers; k.sm = im->samples; k.u = u; k.mt = mt; k.tfbc = tfbc; k.size = mr.size; k.al = mr.alignment;
        if (nfl) { k.nfl = (uint32_t)nfl; memcpy(k.fls, fls, (size_t)nfl * sizeof *fls); }
        if ((r = vka_imem_bind_zero(im->img, mt, &mr, &k, (uint32_t)sizeof k, &im->m, &fresh))) zs = 0;   // (refused: the image's own memory, as before)
        else if (!im->m.z) zs = 0;   // (the table had no room: the allocation is its own)
    } else zs = 0;
    if (!im->m.dm && (r = vka_imem_bind(im->img, mt, &mr, &im->m))) {   // a run of a shared block, or a dedicated allocation (vka_imgmem.c)
        VRED("texture serial %llu: %llu bytes of image memory not allocated (%d; %.0f MiB in %d images, %llu image allocations, at most %u allocations)", (unsigned long long)t->serial,
             (unsigned long long)mr.size, r, g_img_bytes / 1048576.0, g_nlive, (unsigned long long)vka_imem_allocations(), V.props.limits.maxMemoryAllocationCount);
        vk.vkDestroyImage(V.dev, im->img, NULL); free(im); return NULL;
    }
    if (zs) {   // its bytes are the shared allocation's, counted once (vka_tex_mem)
        im->bytes = 0; if (fresh) vka_mem_grew(mr.size);
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32)
            VLOG("zero-shared image: texture serial %llu %ux%u layers %u levels %u format %#x flags %#x: %.1f MiB of zeroed memory %s (memory of its own at its first write)", (unsigned long long)t->serial,
                 im->w, im->h, im->layers, im->levels, d->format, d->flags, mr.size / 1048576.0, fresh ? "made for its create info" : "shared with images of the same create info");
    } else { im->bytes = mr.size; g_img_bytes += mr.size; vka_mem_grew(mr.size); }
    g_img_made_n++; g_img_made_b += im->bytes ? im->bytes : fresh ? mr.size : 0;   // (a zero-shared image's bytes are the shared allocation's: counted once, when it is made)
    made_note((uint64_t)(uintptr_t)t->mem, im->w, im->h, im->layers, im->levels, d->format, d->flags, mr.size);
    if (mr.size >= (VkDeviceSize)(VKA_ENVF("DM_VK_BIGIMG_MB", 64.0) * 1048576.0)) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32)   // large images, for memory walls
        VLOG("large image: texture serial %llu %ux%ux%u layers %u levels %u (base %u) samples %u format %#x target %d flags %#x: %.1f MiB of image memory (storage %.1f MiB at %p, pool flags %#x)",
             (unsigned long long)t->serial, im->w, im->h, im->depth, im->layers, im->levels, im->base, im->samples, t->d.format, t->d.target, t->d.flags, mr.size / 1048576.0,
             t->L.size / 1048576.0, (void *)t->mem, pool_flags(t->pool)); }
    { VkBuffer sb; VkDeviceSize so;   // could the image be bound on its storage's own pool memory (HANDOFF "pool-aliased images")? Measured only (vka_tex_alias_stats)
      im->pool_fit = t->mem && V.guest_type < 32 && (mr.memoryTypeBits >> V.guest_type & 1) && mr.size <= t->L.size && vka_addr((uintptr_t)t->mem, t->L.size ? t->L.size : 1, &sb, &so, NULL)
                     && mr.alignment && so % mr.alignment == 0; }
    if ((u & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) && im->w >= 1024 && im->levels == 1 && im->layers == 1) { static int n; if (n++ < 6)   // UBWC shows as room for its metadata
        VLOG("target %ux%u VkFormat %d%s: %llu bytes (%.2f a texel)", im->w, im->h, f->vk, nfl ? " (format list)" : fl ? " (mutable)" : "", (unsigned long long)mr.size, (double)mr.size / ((double)im->w * im->h)); }
    return im;
}

// Where a new image's content comes from (nvn_mtl.m tex_mtl_, tex_from_storage, tex_cpu_content, tex_init_fill, tex_linear). On the Switch a texture is its storage: the GPU reads
// what the pool holds, whoever wrote it. The replay keeps images in memory of their own, so content the CPU put into the storage is copied in:
//   ST_TRACK: uploaded now and again whenever the CPU writes its pages (write-protected after each upload, nvn_dirty.c; vka_tex_prepare re-uploads at the next submission):
//     a packaged layout (BNTX assets: the game loads the file into the pool and sets the layout; only compressed formats used to be uploaded, so every uncompressed asset
//     texture, font sheets among them, read zeros: Donkey Kong Bananza's menus had their panels but no text), CPU-written ones (WriteTexels, packaged data), linear textures in a
//     pool the CPU can write (Metal makes those on the pool buffer itself: SMBW's glyph cache, rasterized into an R8 linear texture by the CPU), and block-compressed textures
//     (the GPU cannot render into them), their storage still all zero too: Unreal streams one in by making it, copying its small levels into it on the GPU and reading its
//     large ones from disk into the storage afterwards (Orbitals: made as a zero image, those levels never reached it)
//   ST_FILL: uploaded once: what a CPU_NO_ACCESS or CPU_UNCACHED pool, or a range the CPU flushed before the first use, holds (the CPU cannot or did not say it would write it again)
//   ST_ZERO: GPU content (render targets, copy destinations): cleared
// The GPU writing an image (gpu_owned) ends its tracking, as on Metal: its content is the GPU's from then on; except in the levels a copy into it left alone (vka_img.gpu_lv,
// vka_wbfollow.h wbf_cpu_levels). DM_VK_TEX_TRACK=0 uploads ST_TRACK textures once (no write protection)
enum { ST_ZERO, ST_FILL, ST_TRACK, ST_SPARSE };
int nvn_flushed(const void *p, uint64_t n);   // hle_nvn.c
static int mem_any(const uint8_t *p, uint64_t n) { uint64_t i = 0, v; for (; i + 8 <= n; i += 8) { memcpy(&v, p + i, 8); if (v) return 1; } for (; i < n; i++) if (p[i]) return 1; return 0; }
static uint64_t g_st_up[4], g_reup;
// Time and bytes of uploads from guest memory (deswizzle / row copy into scratch and the copy commands), on the replay thread: the [longframe] line's "texture uploads ... MB / ms"
// (hle_nvn.c mtl_upload_ns_take, mtl_upload_bytes; stubs that said 0 until 2026-11-03)
static _Atomic uint64_t g_up_ns, g_up_bytes;
uint64_t mtl_upload_ns_take(void) { return atomic_exchange(&g_up_ns, 0); }
uint64_t mtl_upload_bytes(void) { return atomic_load(&g_up_bytes); }
// New images (vka_tex_get: the search for one to share, the cache's prune, the image, its memory and its first content, the uploads above included), cumulative: the
// [longframe] line's "new images" (vka_perf.c mtl_frame_extra), which tells a frame of many first texture uses from one of slow uploads
static _Atomic uint64_t g_new_ns, g_new_n;
void vka_tex_new_stats(uint64_t *n, uint64_t *ns) { *n = atomic_load_explicit(&g_new_n, memory_order_relaxed); *ns = atomic_load_explicit(&g_new_ns, memory_order_relaxed); }
// mem_any over guest storage: pages the guest has not mapped are skipped (inaccessible; they read as zeros: unmapped_content)
static int mem_any_mapped(const uint8_t *c, const tex_t *t) {
    if (c != t->mem || !dm_guest_unmapped((uintptr_t)c, t->L.size)) return mem_any(c, t->L.size);
    for (uintptr_t p = (uintptr_t)c, e = p + t->L.size; p < e; ) {
        uintptr_t q = (p & ~(uintptr_t)0xFFF) + 0x1000; if (q > e) q = e;
        uint8_t pg[0x1000];   // copied, not read in place: the guest may unmap the page after the check (dm_guest_read_mapped)
        if (!dm_guest_unmapped(p, 1) && (dm_guest_read_mapped(pg, p, q - p), mem_any(pg, q - p))) return 1;
        p = q;
    }
    return 0;
}
// Switch 2 (NVN2) memory is coherent: the driver's FlushMappedRange / FlushTexels are bare returns, so the GPU reads what the CPU stored, flushed or not. A texture whose first
// use is a sample (a texture ID written into the sampled table: write_tex / id_view, g_first_sampled) that the GPU has not written holds what its storage holds, whatever its
// format. So on NVN2 an uncompressed texture in a pool the CPU can write is taken from its storage (tracked: re-uploaded when the CPU writes its pages, flushed or uncached pools
// too) when its first use is a sample, unless an image the GPU drew into already lies over the same storage (a render target sampled through another texture object keeps the GPU's
// content; one drawn only later is not seen here, and its draw ends the tracking: gpu_owned). Storage still all zero is tracked too: a later texture object of the same shape over a
// reused slot shares this image (same_shape) and never has a first use of its own, so the CPU's later fill must reach it through the tracking. The sampled table's descriptors are
// written for every dirty registered ID at each submission (vka_tex_prepare → write_tex), so a render target registered for sampling counts as sampled first when its draw comes later:
// its stale storage is uploaded (what the Switch shows too) until its first draw makes it GPU content.
// Mario Kart World stores its terrain tiles (260x260 R16 height, RG8 material, RGBA8 and R11G11B10F colour, 68x68 RGBA16; MINIMAL_LAYOUT, one CPU_CACHED | GPU_CACHED pool,
// flags 0x24) into reused slots before nvnTextureInitialize and never flushes them: as zero images its ground beside the roads came out flat and untextured. A texture first used
// as an attachment, a copy destination or a shader image stays GPU content. The rule and the finding follow kartnative (pahorema/kartnative, MIT: "Switch 2: uncompressed storage
// the CPU wrote before a texture's first sample", nvn_mtl.m tex_cpu_content). DM_VK_STORAGE_FIRST_USE=0 turns it off (to measure it)
static _Thread_local int g_first_sampled;
static int img_pool_dead(vka_img *im);
static int gpu_image_over(const uint8_t *mem) {   // caller holds g_tmu; images of finalized pools do not count (a new pool may lie at the same address)
    int k; for (vka_img *im = mem ? live_first(mem, &k) : NULL; im; im = live_next(im, mem, &k)) if (im->mem == mem && im->gpu_owned && !img_pool_dead(im)) return 1;
    return 0;
}
static int storage_sampled_content(const tex_t *t, const vka_fmt *f, unsigned pf, int sampled, const uint8_t *content) {
    if (!VKA_ENV("DM_VK_STORAGE_FIRST_USE", 1) || !t->pool) return 0;
    int nvn2 = vka_nvn2();
    if (!vka_tc_sampled_content(nvn2, t->d.flags, pf, t->has_layout, compressed(f), f->kind, sampled, 1) || gpu_image_over(t->mem)) return 0;
    return nvn2 || mem_any_mapped(content, t);
}
static uint64_t g_storage_first[2];
static int storage_mode(const tex_t *t, const uint8_t *c, const vka_fmt *f, int cpuw, int sampled) {   // c: the storage's content as the GPU will see it (t->mem or gw_content's copy)
    const nvn_texdesc *d = &t->d;
    if (!t->mem || d->samples > 1 || f->kind >= 3 || d->target == NVN_TEXTURE_TARGET_BUFFER) return ST_ZERO;
    // A sparse virtual pool's texture (nvn_mtl.m tex_from_storage): a sampled one holds what the CPU wrote into the physical pages mapped behind it (streamed textures), read
    // through the page table and uploaded again when its mappings or those pages change (ST_SPARSE); render targets and images are GPU content. Its address is reserved, inaccessible
    // memory where nothing is mapped (no host alias on Android), so mem_any and the other checks below must not read it
    int sp = 0; unsigned pf = 0; if (t->pool && !nvn_pool_live(t->pool, &pf, &sp)) return ST_ZERO;   // a finalized pool: its memory may be unmapped (treg_dead)
    if (sp) return sparse_sampled(t, f) ? ST_SPARSE : ST_ZERO;
    int linear = (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0, comp = compressed(f);
    int is_vid = t->mem && dm_codec_is_video_mem(t->mem, t->L.size, NULL);
    int want = ST_ZERO;
    if (cpuw || t->has_layout) want = ST_TRACK;
    else if (linear && t->pool) want = ST_TRACK;
    else if (is_vid) want = ST_TRACK;
    else if (comp && !(d->flags & (NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_SPARSE))) want = ST_TRACK;   // (all zero too: see above)
    // SPARSE selects the texture's byte layout in an ordinary pool too, not only in a virtual one (nvn_mtl.m tex_from_storage): a block-compressed texture with it in a pool the CPU
    // can write is filled through that pool, possibly after the texture is made (Bloodstained: Ritual of the Night's ASTC portraits stayed zero, magenta, on the Mac). Tracked from its
    // first use even while its storage is still empty, so the first CPU writes and later level uploads reach the image (docs/reference/nvn-objects.md)
    else if (comp && t->pool && (d->flags & NVN_TEXTURE_FLAGS_SPARSE) && !(d->flags & (NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_COMPRESSIBLE))
             && !(pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL)) && d->target != NVN_TEXTURE_TARGET_1D_ARRAY) {
        want = ST_TRACK;
        static _Atomic uint64_t nsl; uint64_t k = atomic_fetch_add(&nsl, 1);
        if (k < 4) VLOG("texture serial %llu %ux%ux%u format %#x pool flags %#x: sparse layout in an ordinary pool, block-compressed: tracked from its storage (%llu so far)",
                        (unsigned long long)t->serial, d->width, d->height, d->depth, d->format, pf, (unsigned long long)k + 1);
    }
    else if (storage_sampled_content(t, f, pf, sampled, c)) {
        int any = mem_any_mapped(c, t); uint64_t k = g_storage_first[!any]++; want = ST_TRACK;
        if (any && k < 4) VLOG("texture serial %llu %ux%ux%u format %#x pool flags %#x: written by the CPU before its first use, a sample: uploaded from its storage, re-uploaded when it changes (%llu so far, %llu more with empty storage)",
                               (unsigned long long)t->serial, d->width, d->height, d->depth, d->format, pf, (unsigned long long)k + 1, (unsigned long long)g_storage_first[1]);
    }
    else if (DM_GAME_TEX_DIRTY_UPLOAD && sampled && !(d->flags & (NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_SPARSE))
             && !(pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL))) want = ST_TRACK;
    else if (!(d->flags & NVN_TEXTURE_FLAGS_COMPRESSIBLE) && t->pool && ((pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED)) || nvn_flushed(t->mem, t->L.size))
             && mem_any_mapped(c, t)) want = ST_FILL;
    // No later CPU writes to follow: a pool the CPU cannot access, a virtual pool (its pages are not the storage's), storage outside every tracked pool, or tracking off
    int trk = VKA_ENV("DM_VK_TEX_TRACK", 1) != 0;   // live: textures made from now on
    if (want == ST_TRACK && !is_vid && (!trk || (pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL)) || !nvn_dirty_span(t->mem, t->L.size))) want = ST_FILL;
    // Diagnostic DM_VK_ZEROLOG=<n>: the first n textures made as zero images whose storage holds data (virtual pools left out: their range may be reserved, inaccessible memory) (what they are, and whether their first use was a sample)
    { int zl = VKA_ENV("DM_VK_ZEROLOG", 0); static _Atomic int nz;
      if (zl > 0 && want == ST_ZERO && !(pf & NVN_MEMORY_POOL_FLAGS_VIRTUAL) && atomic_load(&nz) < zl && mem_any_mapped(c, t) && atomic_fetch_add(&nz, 1) < zl)
          VLOG("zero image over data: serial %llu %ux%ux%u levels %u format %#x target %d flags %#x pool flags %#x layout %d sampled %d cpuw %d gpu over %d",
               (unsigned long long)t->serial, d->width, d->height, d->depth, d->levels, d->format, d->target, d->flags, pf, t->has_layout, sampled, cpuw, gpu_image_over(t->mem)); }
    return want;
}
static uint64_t mem_hash(const uint8_t *p, uint64_t n) { uint64_t h = 1469598103934665603ull, v; uint64_t i = 0; for (; i + 8 <= n; i += 8) { memcpy(&v, p + i, 8); h = (h ^ v) * 1099511628211ull; } for (; i < n; i++) h = (h ^ p[i]) * 1099511628211ull; return h; }
// GPU writes into guest memory. On the Switch a texture is its storage, so a copy, fill or inline update into that memory (or a shader's store into a storage buffer over it)
// changes what the texture reads from then on, in GPU order. Here a texture is an image of its own, which the CPU uploads from the storage when the replay records its first use
// (or again after a CPU write the dirty tracker saw). A GPU write is not a CPU write: it does not fault, and the CPU sees its bytes only when the submission holding it completes.
// Donkey Kong Bananza streams textures that way (a buffer copy into the pool, then the first draw with the texture, in the same submission): the image got the bytes the storage held
// before the copy (an earlier texture's or zeros; ASTC blocks of another block size or all zero decode to NaN on the Adreno 840, so its lamps, rocks and signs rendered as black
// cores with white bloom), and kept them, since no fault ever came. So each GPU write is kept here, in recording order (seq), with its submission's fence:
//   - an upload reads the storage as the GPU will see it at that point: the copies, fills and inline updates not yet done are applied over a copy of the storage (gw_content);
//   - once a write's fence is done, the images over its range whose upload did not include it (gw_seen) are uploaded again (vka_tex_prepare): writes whose bytes the host cannot
//     know at recording (shader stores, texture → buffer copies), and images first used before the write
// Images whose content is the GPU's (gpu_owned: render targets, copy destinations) keep it, as for CPU writes
#include "vka_gw_index.h"
static gw_index g_gwix = {.spans = {.shift = 12, .max_cells = 64}};
static gw_t *g_gw; static int g_ngw, g_gwcap; static uint64_t g_gwseq = 1, g_gw_over, g_gw_late;
// Lock-free seqlock + min/max + 256-bit 64 KiB-block bloom summary of g_gw (DM_VK_GW_FAST=1, live, default 0).
// Updated ONLY under g_tmu before inserting an entry (or after pruning completed entries): an odd epoch or changed epoch forces the lock, so false-negatives are impossible.
static _Atomic uint64_t g_gw_ep, g_gw_lo = UINT64_MAX, g_gw_hi = 0, g_gw_bloom[4];
static _Atomic int g_gw_n;
static _Atomic uint64_t g_gw_stat_reads, g_gw_stat_ngw_sum, g_gw_stat_hits, g_gw_stat_fast_skip;
static inline uint32_t gw_bhash(uint64_t blk) { return (uint32_t)((blk * 0x9e3779b97f4a7c15ull) >> 56); }
static void gw_summary_note_locked(uint64_t a, uint64_t b, int n) {
    atomic_fetch_add_explicit(&g_gw_ep, 1, memory_order_release);
    atomic_thread_fence(memory_order_acq_rel);
    atomic_store_explicit(&g_gw_n, n, memory_order_relaxed);
    if (a < b) {
        uint64_t lo = atomic_load_explicit(&g_gw_lo, memory_order_relaxed), hi = atomic_load_explicit(&g_gw_hi, memory_order_relaxed);
        if (a < lo) atomic_store_explicit(&g_gw_lo, a, memory_order_relaxed);
        if (b > hi) atomic_store_explicit(&g_gw_hi, b, memory_order_relaxed);
        uint64_t b0 = a >> 16, b1 = (b - 1) >> 16;
        if (b1 - b0 > 63) { for (int i = 0; i < 4; i++) atomic_store_explicit(&g_gw_bloom[i], ~0ull, memory_order_relaxed); }
        else for (uint64_t bk = b0; bk <= b1; bk++) {
            uint32_t h = gw_bhash(bk);
            uint64_t v = atomic_load_explicit(&g_gw_bloom[h >> 6], memory_order_relaxed);
            atomic_store_explicit(&g_gw_bloom[h >> 6], v | (1ull << (h & 63)), memory_order_relaxed);
        }
    }
    atomic_fetch_add_explicit(&g_gw_ep, 1, memory_order_release);
}
static void gw_summary_rebuild_locked(void) {
    atomic_fetch_add_explicit(&g_gw_ep, 1, memory_order_release);
    atomic_thread_fence(memory_order_acq_rel);
    uint64_t lo = UINT64_MAX, hi = 0, bl[4] = {0, 0, 0, 0};
    for (int i = 0; i < g_ngw; i++) {
        uint64_t a = g_gw[i].lo, b = g_gw[i].hi; if (a >= b) continue;
        if (a < lo) lo = a;
        if (b > hi) hi = b;
        uint64_t b0 = a >> 16, b1 = (b - 1) >> 16;
        if (b1 - b0 > 63) { bl[0] = bl[1] = bl[2] = bl[3] = ~0ull; }
        else for (uint64_t bk = b0; bk <= b1; bk++) { uint32_t h = gw_bhash(bk); bl[h >> 6] |= 1ull << (h & 63); }
    }
    atomic_store_explicit(&g_gw_n, g_ngw, memory_order_relaxed);
    atomic_store_explicit(&g_gw_lo, lo, memory_order_relaxed);
    atomic_store_explicit(&g_gw_hi, hi, memory_order_relaxed);
    for (int i = 0; i < 4; i++) atomic_store_explicit(&g_gw_bloom[i], bl[i], memory_order_relaxed);
    atomic_fetch_add_explicit(&g_gw_ep, 1, memory_order_release);
}
static int gw_may_overlap_fast(uint64_t addr, uint64_t n) {   // 0 = guaranteed no overlap with any entry in g_gw; 1 = may overlap or writer active
    if (!n) return 0;
    uint64_t b = addr + n; if (b < addr) return 1;
    uint64_t ep0 = atomic_load_explicit(&g_gw_ep, memory_order_acquire);
    if (ep0 & 1) return 1;
    int ngw = atomic_load_explicit(&g_gw_n, memory_order_relaxed), hit = 0;
    if (ngw > 0) {
        uint64_t lo = atomic_load_explicit(&g_gw_lo, memory_order_relaxed), hi = atomic_load_explicit(&g_gw_hi, memory_order_relaxed);
        if (b > lo && addr < hi) {
            uint64_t b0 = addr >> 16, b1 = (b - 1) >> 16;
            if (b1 - b0 > 63) hit = 1;
            else for (uint64_t bk = b0; bk <= b1; bk++) {
                uint32_t h = gw_bhash(bk);
                if ((atomic_load_explicit(&g_gw_bloom[h >> 6], memory_order_relaxed) >> (h & 63)) & 1ull) { hit = 1; break; }
            }
        }
    }
    atomic_thread_fence(memory_order_acquire);
    if (atomic_load_explicit(&g_gw_ep, memory_order_acquire) != ep0) return 1;
    return hit;
}
void vka_tex_gw_snap_stats(uint64_t *reads, uint64_t *ngw_sum, uint64_t *hits, uint64_t *fast_skip) {
    if (reads) *reads = atomic_exchange_explicit(&g_gw_stat_reads, 0, memory_order_relaxed);
    if (ngw_sum) *ngw_sum = atomic_exchange_explicit(&g_gw_stat_ngw_sum, 0, memory_order_relaxed);
    if (hits) *hits = atomic_exchange_explicit(&g_gw_stat_hits, 0, memory_order_relaxed);
    if (fast_skip) *fast_skip = atomic_exchange_explicit(&g_gw_stat_fast_skip, 0, memory_order_relaxed);
}
uint64_t vka_tex_gw_seq(void) { return g_gwseq; }   // grows with every recorded GPU write (DM_VK_UB_SNAP's copies stay valid while it holds)
// 1 = no GPU write recorded since seq = vka_tex_gw_seq() overlaps [addr, addr + n) (DM_VK_UB_SNAP's cached copy of the range still holds what the GPU will read)
int vka_tex_gw_clean_since(uint64_t addr, uint64_t n, uint64_t seq) {
    if (!n) return 1;
    if (VKA_ENV("DM_VK_GW_FAST", 0) && !gw_may_overlap_fast(addr, n)) return 1;
    uint64_t b = addr + n;
    pthread_mutex_lock(&g_tmu);   // (g_gwseq too: DM_VK_RACE calls this from the completion thread, review 2026-11-19)
    int ok = 1;
    if (seq >= g_gwseq) { pthread_mutex_unlock(&g_tmu); return 1; }
    for (int i = g_ngw - 1; i >= 0 && g_gw[i].seq >= seq; i--)
        if (g_gw[i].lo < b && addr < g_gw[i].hi) { ok = 0; break; }
    pthread_mutex_unlock(&g_tmu);
    return ok;
}
// The pending writes (not done yet: every entry left by the last prepare's compaction, and each one recorded since) as intervals sorted by their start, each carrying the highest
// end of any interval that starts at or before it, so that a read can prove in one binary search that no pending write reaches it and needs neither the lock nor the scan.
// Coarser sets do not do it: with a whole-space box [lo, hi), with 64 MiB regions, and with a 64 KiB page bloom, every read of this game still took the scan (measured: 0 %
// passed) although none of the reads that scanned overlapped a pending write (measured: 0 %) - the sets held the writes whose fence had been done since the last prepare, and
// one of those (a heap-sized copy or fill) covers the range the uniform words are read from. So the set drops an interval as soon as its fence is done (gw_ivl_refilter, once a
// frame at most, from the read that sees the set's highest fence done), exactly as the scan does.
// Replay-owned: the set is written (gw_pending_add, gw_pending_reset, gw_ivl_refilter) and probed without g_tmu (vka_tex_gw_read) only on the thread that owns the replay and
// walks g_gw; that ownership is what serializes its plain writes (memmove, qsort, the header fields) against the probe, not g_tmu or a publication protocol. g_tmu serializes
// g_gw against the other threads that record, and the slow paths (refilter and scan) take it as well. Any change that lets another thread probe or write the set has to
// publish a snapshot a concurrent reader can walk, or take g_tmu on both sides. An interval whose fence was not known when it was recorded (0, set at the commit) stays until
// the next prepare rebuilds the set, which only sends more reads to the scan, never fewer than the scan would decide. (DM_VK_RD_GWBOX=0, live, for A/B: always scan.)
typedef struct { uint64_t lo, hi, fence, himax; } gw_ivl;   // a pending write's start, end and fence, and the highest end of any pending write that starts at or before it
// The set is a fixed array and never a grown one: the probe above walks it by index, so a grown or reallocated array would move it under that walk. A frame with more pending
// writes than this marks the set full, and the reads take the scan until the next prepare rebuilds it: the scan is the right answer either way, and a game with that many
// pending writes had only the scan before the set existed
enum { GW_IVL_MAX = 2048 };
static gw_ivl g_gw_ivl[GW_IVL_MAX]; static int g_gw_nivl; static int g_gw_ivl_full; static uint64_t g_gw_ivl_fmax;   // all four: replay-owned, see above
static _Atomic unsigned long long g_gw_rskip, g_gw_rlskip, g_gw_rscan, g_gw_rfail;   // reads the interval set cleared lock-free, reads cleared after taking g_tmu, reads that scanned, fallback tries with the test on (pace line)
static _Atomic unsigned long long g_gw_rover, g_gw_rnone;              // of the reads that scanned: one whose range a pending write overlaps, one that found no pending write over it
static _Atomic int g_gw_ngw_max;   // the longest pending list seen: written under g_tmu (gw_ngw_note), sampled relaxed by the pace line from another thread
static inline uint64_t gw_ivl_lo(int i) { return g_gw_ivl[i].lo; }
static inline uint64_t gw_ivl_himax(int i) { return g_gw_ivl[i].himax; }
static inline uint64_t gw_ivl_fmax(void) { return g_gw_ivl_fmax; }
static inline uint64_t gw_ivl_done(void) { return gw_ivl_fmax(); }   // vka_done() the set was last made exact for; a later one may drop more intervals
static inline int gw_ivl_n(void) { return g_gw_nivl; }
static void gw_ngw_note(int n) {   // (g_tmu held by the caller) raise the high-water mark with a relaxed atomic store: the stats read it from a thread that does not hold g_tmu
    if (n > atomic_load_explicit(&g_gw_ngw_max, memory_order_relaxed)) atomic_store_explicit(&g_gw_ngw_max, n, memory_order_relaxed);
}
static int gw_ivl_cmp(const void *a, const void *b) {
    uint64_t x = ((const gw_ivl *)a)->lo, y = ((const gw_ivl *)b)->lo;
    return x < y ? -1 : x > y ? 1 : 0;
}
static void gw_ivl_ends(void) {   // (g_tmu held) the running highest end over the intervals as they are now
    uint64_t h = 0;
    for (int j = 0; j < g_gw_nivl; j++) { if (g_gw_ivl[j].hi > h) h = g_gw_ivl[j].hi; g_gw_ivl[j].himax = h; }
}
static int gw_ivl_overlaps_locked(uint64_t addr, uint64_t n) {   // (g_tmu held)
    int cnt = g_gw_nivl;
    if (!cnt || g_gw_ivl[0].lo >= addr + n) return 0;
    int lo = 0, hi = cnt;
    while (hi - lo > 1) { int mid = (lo + hi) / 2; if (g_gw_ivl[mid].lo < addr + n) lo = mid; else hi = mid; }
    return g_gw_ivl[lo].himax > addr;
}
static void gw_ivl_insert(const gw_t *w) {   // (g_tmu held, replay-owning thread)
    if (g_gw_ivl_full || g_gw_nivl >= GW_IVL_MAX) { g_gw_ivl_full = 1; return; }   // more pending writes than the set holds: this frame's reads scan
    int i = g_gw_nivl;
    if (i > 0 && g_gw_ivl[i - 1].lo > w->lo) {
        int lo = 0, hi = i;
        while (lo < hi) { int mid = (lo + hi) / 2; if (g_gw_ivl[mid].lo <= w->lo) lo = mid + 1; else hi = mid; }
        i = lo;
        memmove(&g_gw_ivl[i + 1], &g_gw_ivl[i], (size_t)(g_gw_nivl - i) * sizeof *g_gw_ivl);
    }
    // The running max only rises for the entries after the new one, and only up to the first that already covers it: a full re-walk here made a frame's
    // insertions quadratic (the case the set exists for is the one that records many of them).
    uint64_t prev = i > 0 ? g_gw_ivl[i - 1].himax : 0;
    uint64_t hl = w->hi > prev ? w->hi : prev;
    g_gw_ivl[i] = (gw_ivl){w->lo, w->hi, w->fence, hl}; g_gw_nivl++;
    for (int j = i + 1; j < g_gw_nivl && g_gw_ivl[j].himax < hl; j++) g_gw_ivl[j].himax = hl;
}
static void gw_ivl_refilter(void) {   // (g_tmu held, replay-owning thread) drop what the scan would skip: an interval whose fence is done
    uint64_t done = vka_done(); int k = 0;
    for (int i = 0; i < g_gw_nivl; i++) if (!(g_gw_ivl[i].fence && g_gw_ivl[i].fence <= done)) g_gw_ivl[k++] = g_gw_ivl[i];
    g_gw_nivl = k; gw_ivl_ends();
    g_gw_ivl_fmax = done;   // (the set is exact for this value of vka_done(); a later one may drop more)
}
static void gw_pending_add(const gw_t *w) {
    gw_ngw_note(g_ngw);
    if (!VKA_ENV("DM_VK_RD_GWBOX", 1)) {
        if (!g_gw_ivl_full) { g_gw_nivl = 0; g_gw_ivl_full = 1; }
        return;
    }
    if (w->fence && w->fence <= vka_done()) return;
    if (g_gw_ivl_full) return;
    gw_ivl_insert(w);
}
static void gw_pending_reset(void) {   // the entries a compaction kept are the pending ones (called with g_tmu held, replay-owning thread)
    uint64_t done = vka_done();
    int k = 0, full = 0;
    for (int i = 0; i < g_ngw; i++) {
        const gw_t *w = &g_gw[i];
        if (w->fence && w->fence <= done) continue;   // filter completed writes before filling the index
        if (k >= GW_IVL_MAX) { full = 1; break; }
        g_gw_ivl[k++] = (gw_ivl){w->lo, w->hi, w->fence, 0};
    }
    if (full) {
        g_gw_nivl = 0;
        g_gw_ivl_full = 1;
    } else {
        if (k > 1) qsort(g_gw_ivl, (size_t)k, sizeof *g_gw_ivl, gw_ivl_cmp);
        g_gw_nivl = k;
        gw_ivl_ends();
        g_gw_ivl_full = 0;
    }
    g_gw_ivl_fmax = done;
    gw_ngw_note(g_ngw);
}
static void gw_pending_rebuild(void) {
    gw_ngw_note(g_ngw);
    if (!VKA_ENV("DM_VK_RD_GWBOX", 1)) {
        if (!g_gw_ivl_full) { g_gw_nivl = 0; g_gw_ivl_full = 1; }
        return;
    }
    gw_pending_reset();
}
void vka_tex_gw_stats(unsigned long long *skip, unsigned long long *lskip, unsigned long long *scan, unsigned long long *fail, int *ngw_max) {   // sampled from the presenting thread while another records: relaxed atomic loads
    *skip = atomic_load_explicit(&g_gw_rskip, memory_order_relaxed); *lskip = atomic_load_explicit(&g_gw_rlskip, memory_order_relaxed);
    *scan = atomic_load_explicit(&g_gw_rscan, memory_order_relaxed); *fail = atomic_load_explicit(&g_gw_rfail, memory_order_relaxed);
    *ngw_max = atomic_load_explicit(&g_gw_ngw_max, memory_order_relaxed);
}
void vka_tex_gw_stats2(unsigned long long *over, unsigned long long *none) {
    *over = atomic_load_explicit(&g_gw_rover, memory_order_relaxed); *none = atomic_load_explicit(&g_gw_rnone, memory_order_relaxed);
}
static void gw_grow(void) {
    if (g_ngw < 0 || g_ngw > g_gwcap) die("invalid pending texture write count");
    if (g_ngw < g_gwcap) return;
    if (g_gwcap > INT32_MAX / 2) die("too many pending texture writes");
    int capacity = g_gwcap ? 2 * g_gwcap : 256;
    gw_t *grown = realloc(g_gw, (size_t)capacity * sizeof *grown);
    if (!grown) die("cannot allocate pending texture writes");
    g_gw = grown; g_gwcap = capacity;
}
static void gw_add(int kind, uint64_t dst, uint64_t n, uint64_t src, uint32_t value, const void *data) {
    if (!n) return;
    if (vka_meminv_on) vka_meminv_note(MI_W_COPY + kind, dst, n);   // DM_VK_MEM_INVENTORY (GW_* order)
    vka_tbuf_wrote(dst, n);   // (images of buffer textures over it are copied again at their next use)
    pthread_mutex_lock(&g_tmu);
    gw_grow();
    if (kind == GW_OPAQUE) {
        // A copy can still depend on the older opaque store. Moving it
        // past the copy would make the source look CPU-readable.
        for (int i = g_ngw - 1; i >= 0 && i >= g_ngw - GW_MOVABLE && !g_gw[i].fence; i--) {
            if (g_gw[i].kind == GW_COPY) break;
            if (g_gw[i].kind != GW_OPAQUE || g_gw[i].lo != dst || g_gw[i].hi != dst + n) continue;
            gw_t w = g_gw[i];
            memmove(&g_gw[i], &g_gw[i + 1], (size_t)(g_ngw - 1 - i) * sizeof *g_gw);
            w.seq = g_gwseq++;
            g_gw[g_ngw - 1] = w;
            pthread_mutex_unlock(&g_tmu);
            return;
        }
    }
    if (kind == GW_UPDATE)   // the same inline update range again in this submission (Splatoon Raiders' 1,550 occlusion queries: 11,010 updates to 7 ranges): overwrite in place
        for (int i = g_ngw - 1; i >= 0 && i >= g_ngw - GW_MOVABLE && !g_gw[i].fence; i--) {
            if (g_gw[i].kind == GW_COPY) break;
            if (g_gw[i].kind == GW_UPDATE && g_gw[i].lo == dst && g_gw[i].hi == dst + n && g_gw[i].data) {
                memcpy(g_gw[i].data, data, (size_t)n);
                gw_t w = g_gw[i]; memmove(&g_gw[i], &g_gw[i + 1], (size_t)(g_ngw - 1 - i) * sizeof *g_gw); w.seq = g_gwseq++; g_gw[g_ngw - 1] = w;
                pthread_mutex_unlock(&g_tmu); return;
            }
            if (g_gw[i].lo < dst + n && dst < g_gw[i].hi) break;
        }
    uint8_t *cp = NULL; if (kind == GW_UPDATE && (cp = malloc(n))) memcpy(cp, data, n); else if (kind == GW_UPDATE) kind = GW_OPAQUE;
    gw_summary_note_locked(dst, dst + n, g_ngw + 1);
    g_gw[g_ngw++] = (gw_t){dst, dst + n, src, g_gwseq++, 0, (uint32_t)kind, value, cp};
    gw_pending_add(&g_gw[g_ngw - 1]);
    pthread_mutex_unlock(&g_tmu);
}
void vka_tex_gw_copy(uint64_t src, uint64_t dst, uint64_t n) { gw_add(GW_COPY, dst, n, src, 0, NULL); uint64_t vka_sub_n(void); nvn_dirty_wb_gpuwrite((const void *)(uintptr_t)dst, (size_t)n, vka_sub_n(), 0xC0B5000000000000ull); }   // (DM_NVN_WB=2/3 tags: C0B5 copy, C0B6 fill, C0B7 inline update)
void vka_tex_gw_fill(uint64_t dst, uint64_t n, uint32_t value) { gw_add(GW_FILL, dst, n, 0, value, NULL); uint64_t vka_sub_n(void); nvn_dirty_wb_gpuwrite((const void *)(uintptr_t)dst, (size_t)n, vka_sub_n(), 0xC0B6000000000000ull); }
void vka_tex_gw_update(uint64_t dst, uint64_t n, const void *data) { gw_add(GW_UPDATE, dst, n, 0, 0, data); uint64_t vka_sub_n(void); nvn_dirty_wb_gpuwrite((const void *)(uintptr_t)dst, (size_t)n, vka_sub_n(), 0xC0B7000000000000ull); }
_Thread_local uint64_t vka_gw_key;   // the shader (or a tag) of the GPU write noted next (DM_NVN_WB=2/3, nvn_dirty_wb_gpuwrite)
void vka_tex_gw_opaque(uint64_t dst, uint64_t n) { gw_add(GW_OPAQUE, dst, n, 0, 0, NULL); uint64_t vka_sub_n(void); nvn_dirty_wb_gpuwrite((const void *)(uintptr_t)dst, (size_t)n, vka_sub_n(), vka_gw_key); }
// Stores through raw global memory (an address the shader loaded: dmsh_abi.h DMSH_GMEM_LOG_*) land where only the GPU knows: each draw or dispatch with such stores gets a write
// log of its own, read once its submission is done; its pools (or, in an older ABI's page-hash log, its pages) become writes of unknown bytes, done (the images over them are
// uploaded again). The log's format is the playing library's (vka_gml.h, vka_shader_lib_differs): each buffer holds either, each log is bound at its format's size
enum { GML_N = 256 };
static struct { vka_span s; uint64_t fence; int used; unsigned differs; } g_gml[GML_N]; static int g_gml_init; static uint64_t g_gml_pages, g_gml_full, g_gml_none;
int vka_tex_gml_take(VkDescriptorBufferInfo *bi) {   // 0 = no log free (the caller binds an unread one)
    unsigned differs = vka_shader_lib_differs(); uint32_t n = vka_gml_bytes(differs);
    pthread_mutex_lock(&g_tmu);
    if (!g_gml_init) { g_gml_init = 1; for (int i = 0; i < GML_N; i++) if (!vka_static(VKA_GML_MAX_BYTES, V.sb_align, &g_gml[i].s)) break; }
    for (int i = 0; i < GML_N; i++) if (!g_gml[i].used && g_gml[i].s.ptr) {
        g_gml[i].used = 1; g_gml[i].fence = 0; g_gml[i].differs = differs; memset(g_gml[i].s.ptr, 0, n);
        *bi = (VkDescriptorBufferInfo){g_gml[i].s.buf, g_gml[i].s.off, n}; pthread_mutex_unlock(&g_tmu); return 1; }
    g_gml_none++; pthread_mutex_unlock(&g_tmu);
    VRED_ONCE("more than %d raw global memory write logs in flight: stores of later draws are not followed into textures", GML_N);
    return 0;
}
static int img_by_mem(const void *a, const void *b) { uintptr_t x = (uintptr_t)(*(vka_img *const *)a)->mem, y = (uintptr_t)(*(vka_img *const *)b)->mem; return x < y ? -1 : x > y; }
typedef struct { uint64_t fence, lo[DMSH_GMEM_MAP_ENTRIES], hi[DMSH_GMEM_MAP_ENTRIES], bda[DMSH_GMEM_MAP_ENTRIES]; int nchunks; } gml_ctx;
static void gml_entry(void *arg, int k) {   // the bitmap: table entry k (1 + the chunk's index, as gmem_map numbers them) was written through
    gml_ctx *c = arg;
    if (c->nchunks < 0) c->nchunks = vka_mem_chunks(c->lo, c->hi, c->bda, DMSH_GMEM_MAP_ENTRIES - 1);
    if (k - 1 >= c->nchunks) return;
    uint64_t a = c->lo[k - 1], b = c->hi[k - 1];
    for (int j = g_ngw - 1; j >= 0 && j >= g_ngw - 32; j--) if (g_gw[j].kind == GW_OPAQUE && g_gw[j].lo <= a && g_gw[j].hi >= b) return;
    gw_grow(); gw_summary_note_locked(a, b, g_ngw + 1); g_gw[g_ngw++] = (gw_t){a, b, 0, g_gwseq++, c->fence, GW_OPAQUE, 0, NULL}; g_gml_pages += (b - a) >> 12;
}
static void gml_page(void *arg, uint64_t a) {   // the page-hash set of an older ABI: the 4 KiB page at a was written
    gml_ctx *c = arg;
    gw_grow(); gw_summary_note_locked(a, a + 4096, g_ngw + 1); g_gw[g_ngw++] = (gw_t){a, a + 4096, 0, g_gwseq++, c->fence, GW_OPAQUE, 0, NULL}; g_gml_pages++;
}
static void gml_poll(void) {   // caller holds g_tmu
    uint64_t done = vka_done();
    static gml_ctx c; c.nchunks = -1;   // (the chunks are read once a poll, at the first entry: gmem_map's numbering of this moment)
    for (int i = 0; i < GML_N; i++) {
        if (!g_gml[i].used || !g_gml[i].fence || g_gml[i].fence > done) continue;
        c.fence = g_gml[i].fence;
        int full = vka_gml_walk((const uint32_t *)g_gml[i].s.ptr, g_gml[i].differs, gml_entry, gml_page, &c); g_gml_full += full;
        if (full) VRED_ONCE("a raw global memory write log ran out of slots: some stores are not followed into textures");
        g_gml[i].used = 0;
    }
}
// DM_VK_NANSCAN storage watch: the first 64 bytes of every tracked texture's storage, checked at each submission; a change the dirty tracker did not see (no CPU fault) is logged
// with the compute shaders the submissions since its upload dispatched (a GPU writer)
enum { WD_N = 4096 }; static struct { uint64_t fence, key; } g_wd[WD_N]; static uint64_t g_nwd;
void vka_tex_watch_dispatch(uint64_t key) {
    uint64_t f = vka_fence_last() + 1;
    for (uint64_t i = g_nwd > 64 ? g_nwd - 64 : 0; i < g_nwd; i++) if (g_wd[i % WD_N].fence == f && g_wd[i % WD_N].key == key) return;
    g_wd[g_nwd % WD_N].fence = f; g_wd[g_nwd % WD_N].key = key; g_nwd++;
}
uint64_t vka_frame(void);
// The GPU's view of the same bytes: copied out of the pool's buffer in this submission, compared with what the CPU reads once it is done
typedef struct { vka_span s; const uint8_t *mem; uint64_t serial; } gv_t;
static void gview_report(void *arg) {
    gv_t *g = arg; char a[40], b[40]; for (int j = 0; j < 16; j++) { snprintf(a + 2 * j, 3, "%02x", g->s.ptr[j]); snprintf(b + 2 * j, 3, "%02x", g->mem[j]); }
    char sd[400]; void vka_mem_describe(uint64_t, char *, size_t); vka_mem_describe((uint64_t)(uintptr_t)g->mem, sd, sizeof sd);
    char mp_[200] = ""; { FILE *f = fopen("/proc/self/maps", "re"); char ln[512]; uintptr_t ad = (uintptr_t)g->mem;
        while (f && fgets(ln, sizeof ln, f)) { unsigned long lo, hi; if (sscanf(ln, "%lx-%lx", &lo, &hi) == 2 && ad >= lo && ad < hi) { ln[strcspn(ln, "\n")] = 0; snprintf(mp_, sizeof mp_, "%.120s", ln); break; } } if (f) fclose(f); }
    VLOG("NaN scan: watch: serial %llu at %p: the GPU reads %s, the CPU reads %s (%s); %s; maps %s", (unsigned long long)g->serial, (const void *)g->mem, a, b, memcmp(g->s.ptr, g->mem, 256) ? "DIFFERENT memory" : "the same", sd, mp_);
}
static void gview(VkCommandBuffer cb, const vka_img *im) {
    static gv_t g[16]; static int n; if (n >= 16 || !cb) return;
    VkBuffer b; VkDeviceSize o; if (!vka_addr((uint64_t)(uintptr_t)im->mem, 256, &b, &o, NULL)) return;
    gv_t *x = &g[n]; if (!vka_static(256, 16, &x->s)) return; n++;
    x->mem = im->mem; x->serial = im->serial;
    vka_barrier(cb); VkBufferCopy c = {o, x->s.off, 256}; vk.vkCmdCopyBuffer(cb, b, x->s.buf, 1, &c); vka_barrier(cb);
    vka_after(vka_fence_last() + 1, gview_report, x);
}
// DM_VK_NANSCAN: placed memory against mprotect, once. Six 4 KB pages of a placed pool: each written by the CPU, some protected read-only and back as the dirty tracker
// does, then copied by the GPU into a buffer; when the submission is done the GPU's bytes are compared with what the CPU reads
static uint8_t *g_pt; static vka_span g_pt_out;
static void ptest_report(void *arg) {
    (void)arg; static const char *what[6] = {"written, untouched", "written, then read-only, then read-write", "written, then read-only (still read-only)", "read-only then read-write, then written",
                                             "written, read-only, read-write, written again", "written, read-only and back 64 times"};
    for (int p = 0; p < 6; p++) { const uint8_t *c = g_pt + 4096 * p, *g = g_pt_out.ptr + 4096 * p; int d = 0; for (int i = 0; i < 4096; i++) d += c[i] != g[i];
        VLOG("NaN scan: placed memory test: page %d (%s): %d of 4096 bytes differ between the CPU (%02x%02x%02x%02x) and the GPU (%02x%02x%02x%02x)", p, what[p], d, c[0], c[1], c[2], c[3], g[0], g[1], g[2], g[3]); }
}
// The test's pool is placed before the texture lock is taken (vka_tex_prepare): a placement swaps the pages under the dirty tracker, which must not wait for that lock.
// Before, the pool was only added, and pools are placed when the GPU is first given them, so the test always logged "not placed"
static uint8_t *g_pt_m;
static void ptest_place(void) {
    static int done; if (done) return; done = 1;
    uint8_t *m = mmap(NULL, 1 << 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (m == MAP_FAILED) return;
    memset(m, 0x11, 1 << 16);
    mtl_pool_add(m, 1 << 16); mtl_pool_need(m, 1 << 16, "the NaN scan's placed memory test");   // as the selftest places its pool
    g_pt_m = m;
}
static void ptest(VkCommandBuffer cb) {
    static int done; if (done || !cb || !g_pt_m) return; done = 1;
    uint8_t *m = g_pt_m;
    VkBuffer b; VkDeviceSize o; if (!vka_addr((uint64_t)(uintptr_t)m, 6 * 4096, &b, &o, NULL) || !vka_static(6 * 4096, 16, &g_pt_out)) { VLOG("NaN scan: placed memory test: not placed"); return; }
    g_pt = m; uint8_t *P[6]; for (int i = 0; i < 6; i++) P[i] = m + 4096 * i;
    memset(P[0], 0xa0, 4096);
    memset(P[1], 0xa1, 4096); mprotect(P[1], 4096, PROT_READ); mprotect(P[1], 4096, PROT_READ | PROT_WRITE);
    memset(P[2], 0xa2, 4096); mprotect(P[2], 4096, PROT_READ);
    mprotect(P[3], 4096, PROT_READ); mprotect(P[3], 4096, PROT_READ | PROT_WRITE); memset(P[3], 0xa3, 4096);
    memset(P[4], 0x44, 4096); mprotect(P[4], 4096, PROT_READ); mprotect(P[4], 4096, PROT_READ | PROT_WRITE); memset(P[4], 0xa4, 4096);
    memset(P[5], 0xa5, 4096); for (int k = 0; k < 64; k++) { mprotect(P[5], 4096, PROT_READ); mprotect(P[5], 4096, PROT_READ | PROT_WRITE); }
    vka_barrier(cb); VkBufferCopy c = {o, g_pt_out.off, 6 * 4096}; vk.vkCmdCopyBuffer(cb, b, g_pt_out.buf, 1, &c); vka_barrier(cb);
    vka_after(vka_fence_last() + 1, ptest_report, NULL);
}
// An image whose texture's pool was finalized since the image was made (or is another pool now): the game may have unmapped its storage, so it is not read again (re-uploads,
// scans); the image keeps its content. Caller holds g_tmu and nvn_pool_use from this check until it is done reading the storage. Cheap: the table is looked up only when a
// pool was finalized since the image's last check
static int img_pool_dead(vka_img *im) {
    if (im->pdead) return 1;
    if (!im->pool || !im->pgen) return 0;
    uint64_t f = nvn_pool_fin(); if (f == im->pfin) return 0;
    im->pfin = f;
    if (nvn_pool_live(im->pool, NULL, NULL) == im->pgen) return 0;
    im->pdead = 1; im->track = 0;   // (vtrack stays: view_of's level cut follows it; every loop that refreshes checks pdead first)
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("texture serial %llu (storage %p): its pool %p was finalized: its image keeps its content, its storage is not read again", (unsigned long long)im->serial, (void *)im->mem, im->pool);
    return 1;
}
static void watch_scan(VkCommandBuffer cb) {   // caller holds g_tmu and nvn_pool_use
    ptest(cb);
    static int nlog;
    if (nlog >= 24) return;
    for (int i = 0; i < g_nlive && nlog < 24; i++) {
        vka_img *im = g_live[i];
        if (!im->track || im->gpu_owned || !im->mem || !im->up_fence || img_pool_dead(im)) continue;
        uint64_t h = mem_hash(im->mem, im->L.size < 64 ? im->L.size : 64);
        if (h == im->head) continue;
        im->head = h;
        if (nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp)) continue;   // a CPU write the tracker saw
        char keys[300] = ""; size_t o = 0; int nk = 0;
        for (uint64_t j = g_nwd > WD_N ? g_nwd - WD_N : 0; j < g_nwd && nk < 12; j++) if (g_wd[j % WD_N].fence >= im->up_fence) { o += (size_t)snprintf(keys + o, sizeof keys - o, " %016llx@%llu", (unsigned long long)g_wd[j % WD_N].key, (unsigned long long)g_wd[j % WD_N].fence); nk++; }
        nlog++;
        char why[600], mp_[160] = ""; nvn_dirty_debug(im->span, im->mem, im->L.size, im->stamp, why, sizeof why);
        { FILE *f = fopen("/proc/self/maps", "re"); char ln[512]; uintptr_t a = (uintptr_t)im->mem; int nv = 0;
          while (f && fgets(ln, sizeof ln, f)) { nv++; unsigned long lo, hi; if (!mp_[0] && sscanf(ln, "%lx-%lx", &lo, &hi) == 2 && a >= lo && a < hi) { ln[strcspn(ln, "\n")] = 0; snprintf(mp_, sizeof mp_, "%.100s", ln); } }
          if (f) fclose(f); size_t k = strlen(mp_); snprintf(mp_ + k, sizeof mp_ - k, " (%d mappings)", nv); }
        char df[200] = ""; if (im->snap) { size_t n = im->L.size < 256 ? im->L.size : 256, k = 0; while (k < n && im->snap[k] == im->mem[k]) k++; k &= ~(size_t)15;
            size_t o = (size_t)snprintf(df, sizeof df, "first change at +%#zx: ", k); for (size_t j = k; j < k + 16 && j < n; j++) o += (size_t)snprintf(df + o, sizeof df - o, "%02x", im->snap[j]);
            o += (size_t)snprintf(df + o, sizeof df - o, " -> "); for (size_t j = k; j < k + 16 && j < n; j++) o += (size_t)snprintf(df + o, sizeof df - o, "%02x", im->mem[j]);
            memcpy(im->snap, im->mem, n); }
        VLOG("NaN scan: watch: %s; frame %llu", df, (unsigned long long)vka_frame());
        gview(cb, im);
        VLOG("NaN scan: watch: storage of texture serial %llu (%p+%#llx, format %#x %ux%u) changed with no CPU fault; uploaded in submission %llu, now %llu done / %llu recorded; compute since:%s; %s; maps: %s",
             (unsigned long long)im->serial, (const void *)im->mem, (unsigned long long)im->L.size, im->d.format, im->w, im->h, (unsigned long long)im->up_fence, (unsigned long long)vka_done(), (unsigned long long)vka_fence_last(), keys, why, mp_);
    }
}
void vka_tex_gw_commit(uint64_t fence) {   // the writes recorded since the last commit belong to this submission
    pthread_mutex_lock(&g_tmu);
    for (int i = g_ngw - 1; i >= 0 && !g_gw[i].fence; i--) g_gw[i].fence = fence;
    for (int i = 0; i < GML_N; i++) if (g_gml[i].used && !g_gml[i].fence) g_gml[i].fence = fence;
    pthread_mutex_unlock(&g_tmu);
}
// The storage [mem, mem + n) as the GPU sees it after the writes recorded so far: NULL = memory as it is (no pending write over it), else a malloc'd copy with the pending writes
// applied in order. *seen = the newest write the content includes with every older one (the writes not done and not applied, opaque ones, cap it). Caller holds g_tmu
static uint8_t *gw_content(const uint8_t *mem, uint64_t n, uint64_t *seen) {
    uint64_t a = (uint64_t)(uintptr_t)mem, b = a + n, done = vka_done(), cap = g_gwseq - 1; uint8_t *c = NULL;
    for (int i = gw_first(&g_gwix, g_gw, g_ngw, a, b); i < g_ngw; i = gw_next(&g_gwix, i)) {
        gw_t *w = &g_gw[i];
        if (w->fence && w->fence <= done) continue;   // landed: memory has it
        if (w->hi <= a || w->lo >= b) continue;
        if (w->kind == GW_OPAQUE) { if (w->seq - 1 < cap) cap = w->seq - 1; continue; }
        if (!c) { if (!(c = malloc(n))) { cap = 0; break; } dm_guest_read_mapped(c, (uintptr_t)mem, n); }
        uint64_t lo = w->lo > a ? w->lo : a, hi = w->hi < b ? w->hi : b;
        if (w->kind == GW_FILL) { for (uint64_t k = lo; k < hi; k++) { uint32_t v = w->value; c[k - a] = ((const uint8_t *)&v)[(k - w->lo) & 3]; } }
        else if (w->kind == GW_UPDATE) memcpy(c + (lo - a), w->data + (lo - w->lo), hi - lo);
        else {   // a copy: its source as the GPU will read it, which an earlier pending write over the source would change (then the write lands later: re-uploaded)
            for (int j = 0; j < i; j++) { const gw_t *x = &g_gw[j]; if ((!x->fence || x->fence > done) && x->lo < w->src + (hi - w->lo) && x->hi > w->src + (lo - w->lo)) { if (w->seq - 1 < cap) cap = w->seq - 1; break; } }
            dm_guest_read_mapped(c + (lo - a), (uintptr_t)(w->src + (lo - w->lo)), (size_t)(hi - lo));
        }
    }
    *seen = cap;
    return c;
}
// Guest range [addr, addr + n) as the GPU sees it after the writes recorded so far (for a uniform buffer shadowed in scratch while inline updates are deferred in an open pass):
// 1 = known and written to out (or, when out is NULL, known without reading), 0 = unknown bytes. Placed uniform words can follow pending copies. Larger reads and feasibility probes reject pending copy sources.
//
// This runs for every uniform word a draw's bindings resolve (vka_draw.c rd_cb), so the parts of it that cost nothing when there is nothing to find are kept off the common
// path, each behind its own switch (live, for A/B, DM_VK_RD_GW*):
//   DM_VK_RD_GWBOX=1 (default): the sorted set of live write extents decides first: a range that none of them covers needs neither the lock nor the scan. The probe is
//                                lock-free, not thread-free: it reads the replay-owned set on the thread that owns it (see the note above g_gw_ivl)
//   DM_VK_RD_GWADDR=1 (default): for callers that already proved placement (vka_tex_gw_read_placed, i.e. rd_cb), skip the second vka_addr (a rwlock and a binary search);
//                                vka_tex_gw_read always checks placement so unplaced/partially-unmapped ranges still fall back to dm_guest_read_mapped
//   DM_VK_RD_GWLOC=1 (default): the lock is taken only for refilter or scan (at 0, g_tmu is taken on every read, scan or not)
static int gw_read(uint64_t addr, uint64_t n, void *out, int placed) {
    if (!n) return 1;
    int fast = VKA_ENV("DM_VK_GW_FAST", 0) != 0;
    atomic_fetch_add_explicit(&g_gw_stat_reads, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_gw_stat_ngw_sum, (uint64_t)atomic_load_explicit(&g_gw_n, memory_order_relaxed), memory_order_relaxed);
    // (VKA_ENV caches per call site and re-reads when a live control line bumps the generation: each of these is one load and a compare)
    int box = VKA_ENV("DM_VK_RD_GWBOX", 1) != 0, a2 = placed && VKA_ENV("DM_VK_RD_GWADDR", 1) != 0, loc = VKA_ENV("DM_VK_RD_GWLOC", 1) != 0;
    if (out) {
        if (a2 || (fast && placed) || vka_addr(addr, n, NULL, NULL, NULL)) memcpy(out, (const void *)(uintptr_t)addr, (size_t)n);
        else dm_guest_read_mapped(out, (uintptr_t)addr, (size_t)n);
    } else if (!a2 && !(fast && placed) && !vka_addr(addr, n, NULL, NULL, NULL) && dm_guest_unmapped((uintptr_t)addr, n)) return 0;
    if (fast && !gw_may_overlap_fast(addr, n)) {
        atomic_fetch_add_explicit(&g_gw_stat_fast_skip, 1, memory_order_relaxed);
        return 1;
    }
    int held = 0;
    if (!loc) { pthread_mutex_lock(&g_tmu); held = 1; }
    if (box) {   // the interval set, replay-owned: the probe below and the writers above run on the same thread, so plain reads see whole entries
        if (held) {
            if (!g_gw_ivl_full) {
                int hit = gw_ivl_overlaps_locked(addr, n);
                if (hit && g_gw_ivl_fmax < vka_done()) {
                    gw_ivl_refilter();
                    hit = gw_ivl_overlaps_locked(addr, n);
                }
                if (!hit) { pthread_mutex_unlock(&g_tmu); atomic_fetch_add_explicit(&g_gw_rlskip, 1, memory_order_relaxed); return 1; }
            }
        } else {
            int cnt = gw_ivl_n(); int hit = 0;
            int known = !g_gw_ivl_full;   // a set that overflowed does not describe this frame: the scan decides
            if (known && cnt && gw_ivl_lo(0) < addr + n) {   // the last interval that starts before the read ends; nothing pending reaches the read unless that interval's running highest end does
                int lo = 0, hi = cnt; while (hi - lo > 1) { int mid = (lo + hi) / 2; if (gw_ivl_lo(mid) < addr + n) lo = mid; else hi = mid; }
                hit = gw_ivl_himax(lo) > addr;
                if (hit && gw_ivl_done() < vka_done()) {
                    pthread_mutex_lock(&g_tmu); held = 1;
                    if (g_gw_ivl_fmax < vka_done()) gw_ivl_refilter();
                    if (!g_gw_ivl_full && !gw_ivl_overlaps_locked(addr, n)) {
                        pthread_mutex_unlock(&g_tmu); atomic_fetch_add_explicit(&g_gw_rlskip, 1, memory_order_relaxed); return 1;
                    }
                    hit = 1;   // still pending after the refilter: the scan decides (with g_tmu held, as held says)
                }
            }
            if (known && !hit) { atomic_fetch_add_explicit(&g_gw_rskip, 1, memory_order_relaxed); return 1; }   // no pending write can overlap: the memory itself
        }
        atomic_fetch_add_explicit(&g_gw_rfail, 1, memory_order_relaxed);
    }
    atomic_fetch_add_explicit(&g_gw_rscan, 1, memory_order_relaxed);
    if (!held) pthread_mutex_lock(&g_tmu);
    if (box) {
        static _Atomic int nd; int k = atomic_fetch_add(&nd, 1); if (k < 8) VLOG("gw read %#llx +%#llx: %d pending intervals in the set; nearest below [%#llx, %#llx) fence %llu, above [%#llx, %#llx) fence %llu; vka_done %llu, highest fence in the set %llu",
              (unsigned long long)addr, (unsigned long long)n, g_gw_nivl, (unsigned long long)(g_gw_nivl ? g_gw_ivl[0].lo : 0), (unsigned long long)(g_gw_nivl ? g_gw_ivl[0].hi : 0), (unsigned long long)(g_gw_nivl ? g_gw_ivl[0].fence : 0),
              (unsigned long long)(g_gw_nivl ? g_gw_ivl[g_gw_nivl - 1].lo : 0), (unsigned long long)(g_gw_nivl ? g_gw_ivl[g_gw_nivl - 1].hi : 0), (unsigned long long)(g_gw_nivl ? g_gw_ivl[g_gw_nivl - 1].fence : 0),
              (unsigned long long)vka_done(), (unsigned long long)g_gw_ivl_fmax); (void)k;
    }
    uint64_t a = addr, b = a + n, done = vka_done(); uint8_t *c = out; int ok = 1, over = 0;
    for (int i = gw_first(&g_gwix, g_gw, g_ngw, a, b); i < g_ngw; i = gw_next(&g_gwix, i)) {
        const gw_t *w = &g_gw[i];
        if (w->fence && w->fence <= done) continue;
        if (w->hi <= a || w->lo >= b) continue;
        over = 1;
        // A later copy can overwrite even an opaque store. Resolve the
        // whole placed word from its newest writers, as of this binding.
        // Leave whole-buffer shadows and feasibility probes conservative.
        if (placed && c && n <= sizeof(uint64_t) && (w->kind == GW_COPY || w->kind == GW_OPAQUE)) {
            ok = gw_copy_word(g_gw, g_ngw, done, a, n, c, dm_guest_read_mapped);
            break;
        }
        if (w->kind == GW_OPAQUE) { ok = 0; break; }
        uint64_t lo = w->lo > a ? w->lo : a, hi = w->hi < b ? w->hi : b;
        if (w->kind == GW_COPY) {
            for (int j = 0; j < i; j++) {
                const gw_t *x = &g_gw[j];
                if ((!x->fence || x->fence > done) && x->lo < w->src + (hi - w->lo) && x->hi > w->src + (lo - w->lo)) { ok = 0; break; }
            }
            if (!ok) break;
            if (c) dm_guest_read_mapped(c + (lo - a), (uintptr_t)(w->src + (lo - w->lo)), (size_t)(hi - lo));
        } else if (c && w->kind == GW_FILL) {
            for (uint64_t k = lo; k < hi; k++) { uint32_t v = w->value; c[k - a] = ((const uint8_t *)&v)[(k - w->lo) & 3]; }
        } else if (c && w->kind == GW_UPDATE) {
            memcpy(c + (lo - a), w->data + (lo - w->lo), (size_t)(hi - lo));
        }
    }
    pthread_mutex_unlock(&g_tmu);
    if (over) atomic_fetch_add_explicit(&g_gw_stat_hits, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(over ? &g_gw_rover : &g_gw_rnone, 1, memory_order_relaxed);
    return ok;
}
int vka_tex_gw_read(uint64_t addr, uint64_t n, void *out) { return gw_read(addr, n, out, 0); }
int vka_tex_gw_read_placed(uint64_t addr, uint64_t n, void *out) { return gw_read(addr, n, out, 1); }
// Storage the guest has not mapped (all or part of it): its content as zeros, in a copy (NULL: all mapped). A memory pool is placed memory only once the GPU gets an address
// in it (vka_mem.c mtl_pool_need); before, placing mapped the whole pool read-write, and Mario Kart World 1.8.0 uploads a texture of a CPU_NO_ACCESS pool whose pages its
// SDK has not mapped (SIGSEGV in the deswizzle at 0x4074003000, phone m22)
static uint8_t *unmapped_content(const tex_t *t) {
    uint64_t u = dm_guest_unmapped((uintptr_t)t->mem, t->L.size); if (!u) return NULL;
    uint8_t *c = malloc(t->L.size); if (!c) return NULL;
    dm_guest_read_mapped(c, (uintptr_t)t->mem, t->L.size);
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("texture serial %llu: %llu of its %llu storage pages at %p are not mapped by the guest: read as zeros", (unsigned long long)t->serial,
                                                              (unsigned long long)u, (unsigned long long)((t->L.size + 4095) >> 12), (const void *)t->mem);
    return c;
}
static uint64_t ft_hash(uintptr_t lo, uintptr_t hi) {
    const uint8_t *p = (const uint8_t *)lo; size_t n = hi - lo, i = 0; uint64_t h = 0x9e3779b97f4a7c15ull ^ n, w;
    for (; i + 8 <= n; i += 8) { memcpy(&w, p + i, 8); h ^= w * 0x87c37b91114253d5ull; h = ((h << 31) | (h >> 33)) * 0x4cf5ad432745937full; }
    for (; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h ^ (h >> 29);
}
static void img_edges_take(vka_img *im) {
    if (!im) return;
    im->edged = 0;
    if (im->vpool || !im->span || !im->mem) return;
    // a write while the upload helpers ran already spoils this baseline (Asterwake 2b8bc30b)
    if (nvn_dirty_now() != im->stamp && nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp)) return;
    if (dm_guest_unmapped((uintptr_t)im->mem, im->L.size)) return;   // the edges are read in place: a page the guest has not mapped would fault
    uintptr_t pg = nvn_dirty_block_bytes(); if (!pg) pg = (uintptr_t)getpagesize();
    uintptr_t r[2][2], ia, ie;
    uintptr_t a = (uintptr_t)im->mem, e = a + im->L.size;
    ia = (a + pg - 1) & ~(pg - 1); ie = e & ~(pg - 1);
    if (ie <= ia) { r[0][0] = a; r[0][1] = e; r[1][0] = r[1][1] = 0; }
    else { r[0][0] = a; r[0][1] = ia; r[1][0] = ie; r[1][1] = e; }
    for (int i = 0; i < 2; i++) im->edge_h[i] = r[i][1] > r[i][0] ? ft_hash(r[i][0], r[i][1]) : 0;
    im->edged = !nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp);
}
static int img_edges_clean(vka_img *im) {
    if (!im || !im->edged || im->vpool || !im->span || !im->mem) return 0;
    if (dm_guest_unmapped((uintptr_t)im->mem, im->L.size)) return 0;
    uintptr_t pg = nvn_dirty_block_bytes(); if (!pg) pg = (uintptr_t)getpagesize();
    uintptr_t r[2][2], ia, ie;
    uintptr_t a = (uintptr_t)im->mem, e = a + im->L.size;
    ia = (a + pg - 1) & ~(pg - 1); ie = e & ~(pg - 1);
    if (ie <= ia) { r[0][0] = a; r[0][1] = e; r[1][0] = r[1][1] = 0; ia = ie = 0; }
    else { r[0][0] = a; r[0][1] = ia; r[1][0] = ie; r[1][1] = e; }
    uint64_t st = nvn_dirty_now();
    nvn_dirty_protect(im->mem, im->L.size);
    int in_dirty = (ie > ia && nvn_dirty_since_span(im->span, (const void *)ia, ie - ia, im->stamp));
    int h0_bad = (r[0][1] > r[0][0] && ft_hash(r[0][0], r[0][1]) != im->edge_h[0]);
    int h1_bad = (r[1][1] > r[1][0] && ft_hash(r[1][0], r[1][1]) != im->edge_h[1]);
    if (in_dirty || h0_bad || h1_bad) return 0;
    // the old hashes just matched: keep them, and move the stamp only if no write raced the comparison (re-hashing here could bake a half-written edge in)
    if (nvn_dirty_since_span(im->span, im->mem, im->L.size, st)) return 0;
    im->stamp = st;
    static uint64_t g_edge_skips;
    if (++g_edge_skips <= 8) VLOG("texture serial %llu %ux%u format %#x: only shared pages written beside it, re-upload skipped (%llu so far)",
                                  (unsigned long long)im->serial, im->w, im->h, im->d.format, (unsigned long long)g_edge_skips);
    return 1;
}
static void upload_tracked(vka_img *im, const tex_t *t, VkCommandBuffer cb) {   // stamp, protect, then read (nvn_mtl.m pkg_upload): a write during the copy is seen at the next check
    im->stamp = nvn_dirty_now(); nvn_dirty_protect(t->mem, t->L.size);
    img_edges_take(im);
    if (vka_nan_on()) im->hash = mem_hash(t->mem, t->L.size);
    uint8_t *c = im->vpool ? NULL : gw_content(t->mem, t->L.size, &im->gw_seen);   // (a sparse pool's storage is read through its page table: upload_)
    if (!c && !im->vpool) c = unmapped_content(t);
    if (c) { tex_t tc = *t; tc.mem = c; upload(im, &tc, cb); free(c); g_gw_over++; } else upload(im, t, cb);
    if (vka_nan_on()) { im->head = mem_hash(t->mem, t->L.size < 64 ? t->L.size : 64); im->up_fence = vka_fence_last() + 1;
        if (!im->snap) im->snap = malloc(256); if (im->snap) memcpy(im->snap, t->mem, t->L.size < 256 ? t->L.size : 256); }
}
static void upload_fill(vka_img *im, const tex_t *t, VkCommandBuffer cb) {   // the same without tracking (ST_FILL)
    uint8_t *c = im->vpool ? NULL : gw_content(t->mem, t->L.size, &im->gw_seen);
    if (!c && !im->vpool) c = unmapped_content(t);
    if (c) { tex_t tc = *t; tc.mem = c; upload(im, &tc, cb); free(c); g_gw_over++; } else upload(im, t, cb);
}
// A linear 2D texture of one level and layer whose pages the CPU wrote between byte lo and hi of its storage: only those rows again (Donkey Kong Bananza's glyph cache,
// 1024x8192 R8: the whole 8 MB was deswizzled and copied each time a glyph was rasterized into it). 0 = not such a texture (the caller uploads all of it)
static int upload_rows_tracked(vka_img *im, const tex_t *t, VkCommandBuffer cb, size_t lo, size_t hi) {
    const nvn_texdesc *d = &t->d; const vka_fmt *f = &im->f;
    if (!(im->is_video || (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET))) || im->levels > 1 || im->layers > 1 || im->depth > 1 || f->kind >= 3) return 0;
    uint32_t bx = (im->w + f->bw - 1) / f->bw, by = (im->h + f->bh - 1) / f->bh; size_t pitch = (size_t)bx * f->bpb, st = im->d.stride ? im->d.stride : nvn_tex_linear_stride(d, &im->L, pitch);
    if (st < pitch) return 0;
    uint32_t r0 = (uint32_t)(lo / st), r1 = (uint32_t)((hi + st - 1) / st); if (r1 > by) r1 = by;
    if (r0 >= r1) r0 = 0, r1 = by;
    im->stamp = nvn_dirty_now(); nvn_dirty_protect(t->mem, t->L.size);   // stamp, protect, then read (upload_tracked)
    img_edges_take(im);
    vka_span s; if (!vka_scratch(pitch * (r1 - r0), copy_scratch_align(f), &s)) return 1;
    for (uint32_t y = r0; y < r1; y++) memcpy(s.ptr + (size_t)(y - r0) * pitch, t->mem + (size_t)y * st, pitch);
    uint32_t y0 = r0 * f->bh, y1 = r1 * f->bh > im->h ? im->h : r1 * f->bh;
    VkBufferImageCopy c = {s.off, bx * f->bw, (r1 - r0) * f->bh, {im->aspect, 0, 0, 1}, {0, (int32_t)y0, 0}, {im->w, y1 - y0, 1}};
    vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    g_rows_up += pitch * (r1 - r0);
    return 1;
}
// A dense block-linear 2D texture whose pages the CPU wrote since im->stamp (old): only the bands (one row of GOB blocks, one range of the storage) with a written page
// (within lo..hi) are deswizzled and copied, runs of them through scratch memory, as upload_sparse_parts does. Splatoon Raiders keeps an 8192x8192 BC5 texture (85.3 MiB with its levels)
// in memory beside data the CPU writes every frame: the whole texture was deswizzled and copied 9-10 times a frame (850 MB, 255 ms) for a few 64 KiB blocks. DM_VK_BANDS=0 = whole
// texture again. skip: image levels left out (bit i: level i), whatever their pages (the GPU's levels of a texture it wrote in part: wbf_cpu_levels); then a small texture too.
// 0 = not such a texture, or content the GPU has pending writes over (the caller uploads all of it, unless levels are skipped)
static int upload_bands_tracked(vka_img *im, const tex_t *t, VkCommandBuffer cb, size_t lo, size_t hi, uint64_t old, uint32_t skip) {
    const nvn_texdesc *d = &t->d; const vka_fmt *f = &im->f;
    if ((!skip && !VKA_ENV("DM_VK_BANDS", 1)) || im->vpool || im->m.z || im->is_video || vka_nan_on() || f->kind >= 3 || d->target == NVN_TEXTURE_TARGET_3D || im->depth > 1 ||
        (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) || (im->L.size < (1u << 20) && !skip)) return 0;
    uint64_t seen; uint8_t *c = gw_content(t->mem, t->L.size, &seen);
    if (c) { free(c); return 0; }
    if ((c = unmapped_content(t))) { free(c); return 0; }
    im->gw_seen = seen;
    im->stamp = nvn_dirty_now(); nvn_dirty_protect(t->mem, t->L.size);   // stamp, protect, then read (upload_tracked)
    img_edges_take(im);
    uint64_t up = 0;
    uint8_t *bst = NULL; uint32_t bst_cap = 0;
    for (uint32_t lv = 0; lv < im->levels; lv++) {
        if (lv < 32 && (skip >> lv & 1)) continue;
        uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1;
        uint32_t bx = (w + f->bw - 1) / f->bw, by = (h + f->bh - 1) / f->bh; size_t pitch = (size_t)bx * f->bpb;
        uint32_t tl = lv + im->base;   // (the texture's level: image level lv is texture level lv + base, a soft texture's)
        uint32_t band_rows = by; uint64_t band_bytes = 0;
        if (nvn_deswizzle_block_rows(d, tl) != (int)by || nvn_deswizzle_bands(d, tl, &band_rows, &band_bytes)) band_rows = by, band_bytes = 0;
        for (uint32_t ly = 0; ly < im->layers; ly++) {
            uint64_t off, len; sub_range(d, &im->L, tl, ly, &off, &len);
            if (!len || off + len <= lo || off >= hi) continue;
            uint32_t nb = band_bytes ? (by + band_rows - 1) / band_rows : 1;
            if (bst_cap < nb) { free(bst); bst_cap = nb; if (!(bst = malloc(bst_cap))) { bst_cap = 0; return 0; } }
            int any = 0;
            for (uint32_t k = 0; k < nb; k++) {
                uint64_t bo = band_bytes ? (uint64_t)k * band_bytes : 0, bl = band_bytes ? (bo < len ? (len - bo < band_bytes ? len - bo : band_bytes) : 0) : len;
                if (!bl || off + bo + bl <= lo || off + bo >= hi) { bst[k] = 0; continue; }
                bst[k] = nvn_dirty_since_span(im->span, t->mem + off + bo, bl, old); any |= bst[k];
            }
            if (!any) continue;
            for (uint32_t k = 0, k1; k < nb; k = k1) {
                k1 = k + 1;
                if (!bst[k]) continue;
                size_t maxrun = 16u << 20; if (maxrun < (size_t)band_rows * pitch) maxrun = (size_t)band_rows * pitch;
                while (k1 < nb && (size_t)(k1 + 1 - k) * band_rows * pitch <= maxrun && bst[k1]) k1++;
                if (!band_bytes) k1 = nb;
                uint32_t y0 = k * band_rows, y1 = k1 * band_rows < by ? k1 * band_rows : by;
                size_t sz = (size_t)(y1 - y0) * pitch;
                vka_span s; if (!vka_scratch(sz, copy_scratch_align(f), &s)) { free(bst); return 0; }
                if (nvn_deswizzle_rows(d, tl, ly, t->mem, s.ptr - (size_t)y0 * pitch, pitch, y0, y1)) {
                    VRED_ONCE("texture serial %llu format %#x target %d: no CPU deswizzle", (unsigned long long)t->serial, d->format, d->target); free(bst); return 0; }
                uint32_t py0 = y0 * f->bh, py1 = y1 * f->bh > h ? h : y1 * f->bh;
                VkBufferImageCopy cp = {s.off, bx * f->bw, (y1 - y0) * f->bh, {im->aspect, lv, ly, 1}, {0, (int32_t)py0, 0}, {w, py1 - py0, 1}};
                vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);
                up += sz;
                if (!(cb = vka_up_point(cb))) { free(bst); return 0; }
            }
        }
    }
    free(bst);
    atomic_fetch_add_explicit(&g_up_bytes, up, memory_order_relaxed);
    return 1;
}
// A zero texel block: zeros, except ASTC, whose all-zero block is a reserved mode (the error colour): a void-extent block of colour (0, 0, 0, 0) there
static int is_astc(VkFormat v) { return v >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && v <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK; }
static const uint8_t k_astc_zero[16] = {0xFC, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static void astc_zero_blocks(uint8_t *p, size_t n) {   // the zeros of unmapped pages, as zero texels
    for (size_t i = 0; i + 16 <= n; i += 16) { uint64_t a, b; memcpy(&a, p + i, 8); memcpy(&b, p + i + 8, 8); if (!(a | b)) memcpy(p + i, k_astc_zero, 16); }
}
// Zero texels without staging: a buffer of zero blocks (first half) and of ASTC's zero blocks (second half), the source of every unmapped part of a sparse texture
enum { ZHALF = 2 << 20 };
static VkBuffer g_zbuf; static int g_zstate;   // 0 not tried, 1 made, -1 failed
static int zero_src(void) {
    if (g_zstate) return g_zstate > 0;
    g_zstate = -1;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 2 * ZHALF, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    VkBuffer b; VkDeviceMemory m = VK_NULL_HANDLE; void *p = NULL;
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &b)) return 0;
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, b, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &m) || vk.vkBindBufferMemory(V.dev, b, m, 0) || vk.vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, &p)) {
        VRED("zero texel buffer not made: unmapped parts of sparse textures go through scratch memory"); if (m) vk.vkFreeMemory(V.dev, m, NULL); vk.vkDestroyBuffer(V.dev, b, NULL); return 0; }
    memset(p, 0, ZHALF);
    for (size_t k = 0; k < ZHALF; k += 16) memcpy((uint8_t *)p + ZHALF + k, k_astc_zero, 16);
    vk.vkUnmapMemory(V.dev, m);
    g_zbuf = b; g_zstate = 1; return 1;
}
// Block rows [y0, y1) of image level i, layer ly (w x h texels, bx blocks a row, pitch bytes a row) as zero texels from the zero buffer: 0 = not done (no buffer, or a row wider
// than it), the caller zeroes them through scratch memory
static int zero_rows(vka_img *im, VkCommandBuffer cb, uint32_t i, uint32_t ly, uint32_t w, uint32_t h, uint32_t bx, size_t pitch, uint32_t y0, uint32_t y1) {
    const vka_fmt *f = &im->f; uint32_t per = (uint32_t)(ZHALF / pitch);
    if (!per || !zero_src()) return 0;
    VkBufferImageCopy rg[64]; uint32_t n = 0;
    for (uint32_t y = y0; y < y1; y += per) {
        uint32_t ye = y + per < y1 ? y + per : y1, py0 = y * f->bh, py1 = ye * f->bh > h ? h : ye * f->bh;
        rg[n++] = (VkBufferImageCopy){is_astc(f->vk) ? ZHALF : 0, bx * f->bw, 0, {im->aspect, i, ly, 1}, {0, (int32_t)py0, 0}, {w, py1 - py0, 1}};
        if (n == 64) { vk.vkCmdCopyBufferToImage(cb, g_zbuf, im->img, VK_IMAGE_LAYOUT_GENERAL, n, rg); n = 0; }
    }
    if (n) vk.vkCmdCopyBufferToImage(cb, g_zbuf, im->img, VK_IMAGE_LAYOUT_GENERAL, n, rg);
    return 1;
}
// Tiles across image level i of a sparse residency image (its tile width in texels from the format's granularity)
static uint32_t rs_ntx(const vka_img *im, uint32_t i) { uint32_t w = im->w >> i ? im->w >> i : 1; return (w + im->rs_tw - 1) / im->rs_tw; }
// Image level i is bound tile by tile, and its bands are its rows of 64 KB tiles (one band = one tile high, tiles across x 64 KB): 1. A tiled level whose bands are not that
// shape (never seen) has all its tiles bound and is uploaded as a dense one
static int res_level(vka_img *im, uint32_t i, uint32_t band_rows, uint64_t band_bytes) {
    if (!im->rs || i >= vks_tiled(im->rs)) return 0;
    uint32_t ntx = rs_ntx(im, i), h = im->h >> i ? im->h >> i : 1, nty = (h + im->rs_th - 1) / im->rs_th;
    if (band_rows * im->f.bh == im->rs_th && band_bytes == (uint64_t)ntx * 0x10000) return 1;
    VRED_ONCE("sparse texture serial %llu level %u: bands of %u block rows / %llu bytes are not rows of %ux%u tiles: the level is bound whole", (unsigned long long)im->serial, i + im->base,
              band_rows, (unsigned long long)band_bytes, im->rs_tw, im->rs_th);
    for (uint32_t ly = 0; ly < im->layers; ly++) for (uint32_t ty = 0; ty < nty; ty++) for (uint32_t tx = 0; tx < ntx; tx++) vks_tile(im->rs, i, ly, tx, ty, 1);
    return 0;
}
// The bound tiles of bands [k, k1) of image level i, layer ly from staging s (rows from block row y0 at pitch): one copy region per run of bound tiles in a band
static void copy_bound(vka_img *im, VkCommandBuffer cb, const vka_span *s, uint32_t i, uint32_t ly, uint32_t w, uint32_t h, size_t pitch, uint32_t band_rows, uint32_t k, uint32_t k1, uint32_t y0) {
    const vka_fmt *f = &im->f; uint32_t ntx = rs_ntx(im, i), bx = (w + f->bw - 1) / f->bw;
    VkBufferImageCopy rg[32]; uint32_t n = 0;
    for (uint32_t kk = k; kk < k1; kk++) {
        uint32_t r0 = kk * band_rows, py0 = r0 * f->bh; if (py0 >= h) break;
        uint32_t py1 = (r0 + band_rows) * f->bh > h ? h : (r0 + band_rows) * f->bh;
        for (uint32_t tx = 0, t1; tx < ntx; tx = t1 + 1) {
            for (t1 = tx; t1 < ntx && vks_tile_bound(im->rs, i, ly, t1, kk); t1++) {}
            if (t1 == tx) continue;
            uint32_t px0 = tx * im->rs_tw, px1 = t1 * im->rs_tw > w ? w : t1 * im->rs_tw;
            rg[n++] = (VkBufferImageCopy){s->off + (VkDeviceSize)(r0 - y0) * pitch + (VkDeviceSize)(px0 / f->bw) * f->bpb, bx * f->bw, (py1 - py0 + f->bh - 1) / f->bh * f->bh,
                                          {im->aspect, i, ly, 1}, {(int32_t)px0, (int32_t)py0, 0}, {px1 - px0, py1 - py0, 1}};
            if (n == 32) { vk.vkCmdCopyBufferToImage(cb, s->buf, im->img, VK_IMAGE_LAYOUT_GENERAL, n, rg); n = 0; }
        }
    }
    if (n) vk.vkCmdCopyBufferToImage(cb, s->buf, im->img, VK_IMAGE_LAYOUT_GENERAL, n, rg);
}
// Levels and layers of a sparse texture's image whose pages or mappings changed since (gen, stamp), or all of them, gathered from the page table and deswizzled by bands:
// a band is one row of GOB blocks (8 << block height block rows), which is one range of the storage. Bands with nothing mapped are zero texels from the zero buffer, bands that
// did not change (all = 0) are left alone, and runs of mapped bands go through scratch memory of at most 16 MiB a run, gathered from the page table (unmapped pages of a
// band as zero texels): the staging is about what is mapped, never a whole level (Mario Kart World 1.8.0's 6144x6144 RGBA8 array levels, 144 MiB each, have about half of
// their pages mapped at boot, and its 8192x8192 x68 arrays' levels a few MiB in all). 3D textures go by whole levels, as before. Each run is a point where the upload
// batch may go to the queue (vka_up_point)
static void upload_sparse_parts(vka_img *im, VkCommandBuffer cb, uint64_t gen, uint64_t stamp, int all, int bind_only) {
    const nvn_texdesc *d = &im->d; const vka_fmt *f = &im->f; uint64_t mem = (uint64_t)(uintptr_t)im->mem;
    uint8_t *part = NULL, *bst = NULL; uint64_t cap = 0, up = 0, mapped = 0, zeroed = 0; unsigned nsub = 0, nzero = 0; uint32_t bst_cap = 0;
    int is3d = d->target == NVN_TEXTURE_TARGET_3D;
    for (uint32_t i = 0; i < im->levels && cb; i++) {
        uint32_t lv = i + im->base, w = im->w >> i ? im->w >> i : 1, h = im->h >> i ? im->h >> i : 1;
        uint32_t bx = (w + f->bw - 1) / f->bw, by = (h + f->bh - 1) / f->bh;
        size_t pitch = (size_t)bx * f->bpb;
        // Bands: block rows and storage bytes of each (a 3D level: one band of all of it)
        uint32_t band_rows = by; uint64_t band_bytes = 0;
        if (is3d || nvn_deswizzle_block_rows(d, lv) != (int)by || nvn_deswizzle_bands(d, lv, &band_rows, &band_bytes)) band_rows = by, band_bytes = 0;
        for (uint32_t ly = 0; ly < im->layers && cb; ly++) {
            uint64_t off, len; sub_range(d, &im->L, lv, ly, &off, &len);
            if (!len || (!all && !nvn_sparse_since(im->vpool, mem + off, len, gen, stamp))) continue;
            uint32_t nb = band_bytes ? (by + band_rows - 1) / band_rows : 1;
            // Band k: 0 = left alone, 1 = zero texels, 2 = from the page table
            #define BAND_OFF(k) ((uint64_t)(k) * band_bytes)
            #define BAND_LEN(k) (band_bytes ? (BAND_OFF(k) < len ? (len - BAND_OFF(k) < band_bytes ? len - BAND_OFF(k) : band_bytes) : 0) : len)
            // (a band is redone only when it changed: unmapped since the last upload counts, so a run never mixes changed and unchanged bands)
            #define BAND_CHANGED(k) (all || nvn_sparse_since(im->vpool, mem + off + BAND_OFF(k), BAND_LEN(k), gen, stamp))
            #define BAND_STATE(k) (!BAND_LEN(k) ? all : !BAND_CHANGED(k) ? 0 : nvn_sparse_any(im->vpool, mem + off + BAND_OFF(k), BAND_LEN(k)) ? 2 : 1)
            int any = 0;
            // A sparse residency image's tiled level (vka_sparse.c): a band is one row of 64 KB tiles. Each changed tile is bound when a page of it is mapped and unbound when
            // none is; a band with a bound tile is gathered (2) and only its bound tiles copied, the rest is left alone (0: unbound tiles read 0, no zero texels)
            int rt = res_level(im, i, band_rows, band_bytes);
            if (bind_only && !rt) continue;   // (a GPU-written image's levels past the tiled ones are bound whole, vks_new; their content is the GPU's)
            if (bst_cap < nb) { free(bst); bst_cap = nb; if (!(bst = malloc(bst_cap))) { bst_cap = 0; VRED("sparse texture serial %llu: band states not allocated", (unsigned long long)im->serial); goto out; } }
            for (uint32_t k = 0; k < nb; k++) {
                if (!rt) { bst[k] = (uint8_t)BAND_STATE(k); continue; }
                int b2 = 0;
                if (BAND_CHANGED(k)) for (uint32_t tx = 0; tx < rs_ntx(im, i); tx++) {
                    uint64_t po = off + BAND_OFF(k) + (uint64_t)tx * 0x10000;
                    b2 |= vks_tile(im->rs, i, ly, tx, k, po < off + len && nvn_sparse_any(im->vpool, mem + po, 0x10000));
                }
                bst[k] = b2 ? 2 : 0;
            }
            if (bind_only) continue;
            for (uint32_t k = 0, k1; k < nb && cb; k = k1) {
                int st = bst[k]; k1 = k + 1;
                size_t maxrun = 16u << 20; if (maxrun < (size_t)band_rows * pitch) maxrun = (size_t)band_rows * pitch;
                while (k1 < nb && (size_t)(k1 + 1 - k) * band_rows * pitch <= maxrun && bst[k1] == st) k1++;
                if (!band_bytes) k1 = nb;
                uint32_t y0 = k * band_rows, y1 = k1 * band_rows < by ? k1 * band_rows : by;
                if (!st) continue;
                any = 1;
                size_t sz = (size_t)(y1 - y0) * pitch * (is3d ? (im->depth >> i ? im->depth >> i : 1) : 1);
                if (st == 1 && !is3d && zero_rows(im, cb, i, ly, w, h, bx, pitch, y0, y1)) { zeroed += sz; continue; }
                vka_span s; if (!vka_scratch(sz, copy_scratch_align(f), &s)) { VRED("sparse texture serial %llu: no scratch memory for level %u layer %u (%zu bytes)", (unsigned long long)im->serial, lv, ly, sz); goto out; }
                if (st == 1) { if (is_astc(f->vk)) for (size_t q = 0; q + 16 <= sz; q += 16) memcpy(s.ptr + q, k_astc_zero, 16); else memset(s.ptr, 0, sz); zeroed += sz; }
                else {
                    uint64_t so = off + BAND_OFF(k), sl = band_bytes ? BAND_OFF(k1) - BAND_OFF(k) : len;
                    if (so + sl > off + len) sl = off + len - so;
                    if (sl > cap) { free(part); cap = sl; if (!(part = malloc(cap))) { VRED("sparse texture serial %llu: copy of %llu bytes not allocated", (unsigned long long)im->serial, (unsigned long long)sl); goto out; } }
                    mapped += sl - nvn_sparse_copy(im->vpool, part, mem + so, sl);
                    if (is_astc(f->vk)) astc_zero_blocks(part, sl);
                    // the deswizzler reads level lv of layer ly at its offset in the whole storage, and writes row y at y * pitch: part holds just this run's bytes
                    if (nvn_deswizzle_rows(d, lv, ly, (const uint8_t *)((uintptr_t)part - (uintptr_t)so), s.ptr - (size_t)y0 * pitch, pitch, y0, y1)) {
                        VRED_ONCE("texture serial %llu format %#x target %d: no CPU deswizzle", (unsigned long long)im->serial, d->format, d->target); goto out; }
                    up += sz;
                }
                uint32_t py0 = y0 * f->bh, py1 = y1 * f->bh > h ? h : y1 * f->bh;
                uint32_t dz = is3d ? (im->depth >> i ? im->depth >> i : 1) : 1;
                VkBufferImageCopy c = {s.off, bx * f->bw, (y1 - y0) * f->bh, {im->aspect, i, ly, 1}, {0, (int32_t)py0, 0}, {w, py1 - py0, dz}};
                if (rt) copy_bound(im, cb, &s, i, ly, w, h, pitch, band_rows, k, k1, y0);   // only the bound tiles (an unbound one takes no write)
                else vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
                cb = vka_up_point(cb);
            }
            #undef BAND_STATE
            #undef BAND_CHANGED
            #undef BAND_LEN
            #undef BAND_OFF
            nsub += any; if (any && !nvn_sparse_any(im->vpool, mem + off, len)) nzero++;
        }
    }
out:
    free(part); free(bst);
    static _Atomic int nl; if (nsub && atomic_fetch_add(&nl, 1) < 64)
        VLOG("sparse texture serial %llu %ux%u layers %u levels %u+%u of %u format %#x: %u levels x layers uploaded (%u with nothing mapped), %.1f MiB through staging, %.1f MiB of zero texels, %.1f MiB of pages mapped behind them%s",
             (unsigned long long)im->serial, im->d.width, im->d.height, im->layers, im->base, im->levels, im->base + im->levels, d->format, nsub, nzero, up / 1048576.0, zeroed / 1048576.0, mapped / 1048576.0, all ? "" : " (changed since the last upload)");
}
static void upload_sparse(vka_img *im, VkCommandBuffer cb, int all) {   // generation and stamp, protect the physical pages behind it, then read (nvn_mtl.m pkg_upload)
    uint64_t gen = im->vgen, stamp = im->stamp;
    im->vgen = nvn_sparse_gen(); im->stamp = nvn_dirty_now(); nvn_sparse_protect(im->vpool, (uint64_t)(uintptr_t)im->mem, im->L.size);
    upload_sparse_parts(im, cb, gen, stamp, all, 0);
}
// A GPU-written sparse texture's residency image (sparse_gpu): its tiles bound where pages are mapped and unbound where none is, nothing read (all: every tile; else those whose
// mappings changed since). Open: a tile bound again starts with what its memory slot held (the Switch keeps the physical page's content), not cleared
static void sparse_bind(vka_img *im, VkCommandBuffer cb, int all) {
    uint64_t gen = im->vgen, stamp = im->stamp;
    im->vgen = nvn_sparse_gen(); im->stamp = nvn_dirty_now();
    upload_sparse_parts(im, cb, gen, stamp, all, 1);
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 24)
        VLOG("sparse GPU-written texture serial %llu %ux%u layers %u levels %u format %#x: tiles bound %s, %.1f MiB bound of %.1f MiB of address space", (unsigned long long)im->serial, im->w, im->h, im->layers,
             im->levels, im->d.format, all ? "at its first use" : "again (its mappings changed)", vks_img_bytes(im->rs) / 1048576.0, im->va / 1048576.0);
}
static void dirty(int **list, int *n, int *cap, uint8_t **flag, int nslots, int id);
static int *g_tdirty, g_ntd, g_tdcap; static uint8_t *g_tdflag;
typedef struct { tex_t t; view_t v; uint8_t has_v, img; uint64_t pgen; } treg_ent;   // pgen: the texture's pool's Initialize serial at registration (nvn_pool_live)
#include "vka_treg.h"
static int g_gpu_end;   // highest representable Vulkan pool slot registered, plus one
// The image made again from texture level base (caller holds g_tmu): the old image, its memory and views go when the GPU is done with them, and the texture IDs that name it
// are written again at this submission (vka_tex_prepare); then everything is uploaded
static uint64_t g_rebase;
static unsigned redirty_ids(vka_img *im) {   // the texture IDs registered with im's texture, written again at this submission (caller holds g_tmu)
    if (!im->smap_n) return 0;
    smap_ent *only = vksm_single(&g_smap, im);
    unsigned nid = 0;
    for (int i = 0; i < g_ntreg; i++) {
        const treg_ent *t = treg_at(i); int id = treg_id(i);
        if (!t->t.serial || id >= TREG_GPU) continue;
        if (only && t->t.serial != only->serial) continue;
        smap_ent *e = only ? only : map_get(t->t.serial);
        if (e && e->im == im) { dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, TREG_GPU, id); nid++; }
    }
    return nid;
}
static int img_rebase(vka_img *im, uint32_t base, VkCommandBuffer cb) {
    tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem; t.pool = (pool_t *)im->vpool;   // (the pool: a sparse residency image again)
    if (im->usage & VK_IMAGE_USAGE_STORAGE_BIT) t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;   // (made with storage use, or upgraded to it: its storage use and learned formats stay)
    vka_img *n = img_create(&t, &im->f, base);
    if (!n) return 0;
    // Going finer but the address space (which still counts this image's own) did not take it: the image stays as it is, rather than one at a coarser level or dense
    // (and a sparse image is not swapped for a dense one from a finer level: a large memory jump when only the residency image was refused)
    if ((base < im->base && (n->base >= im->base || (im->rs && !n->rs))) || (n->base == im->base && n->levels == im->levels && !!n->rs == !!im->rs)) {
        int floored = base < im->base;
        uint64_t need = n->bneed > im->va ? n->bneed : im->va + 1;   // (a start finer than im->base asks for more than im itself: n's ask may be of a coarser level)
        if (n->dcap) im->dcap = 1;   // (its dense images are capped: sparse_refresh does not make this one again)
        g_img_bytes -= n->bytes; img_destroy(n);
        if (floored) { im->bfloor = im->base; im->bneed = need; }   // (tried again once what the finer level asked for is free)
        return 0;
    }
    vka_img *old = calloc(1, sizeof *old);
    if (!old) { g_img_bytes -= n->bytes; img_destroy(n); return 0; }
    old->img = im->img; old->m = im->m; old->views = im->views; old->rs = im->rs; old->va = im->va;
    uint32_t ob = im->base, ol = im->levels; uint64_t obytes = im->bytes;
    g_img_bytes -= im->bytes;
    im->img = n->img; im->m = n->m; im->views = NULL; im->usage = n->usage; im->cflags = n->cflags; im->nvf = n->nvf; memcpy(im->vf, n->vf, sizeof im->vf); im->w = n->w; im->h = n->h; im->levels = n->levels; im->base = n->base; im->bytes = n->bytes; im->fl = n->fl;
    im->rs = n->rs; im->va = n->va; im->rs_tw = n->rs_tw; im->rs_th = n->rs_th; im->bfloor = n->bfloor; im->bneed = n->bneed; im->dcap = n->dcap;   // (old's address space, still counted, goes back
                                                                                                                           // at its img_destroy: a finer start is tried again once enough is free)
    free(n);
    vka_retire(vka_fence_last() + 1, img_destroy, old);
    vka_img_barrier(cb, im->img, im->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    unsigned nid = redirty_ids(im);
    if (g_rebase++ < 32) VLOG("sparse texture serial %llu %ux%u format %#x: levels %u+%u → %u+%u (%.1f → %.1f MiB of image memory, %u texture IDs written again)", (unsigned long long)im->serial, im->d.width, im->d.height,
                              im->d.format, ob, ol, im->base, im->levels, obytes / 1048576.0, im->bytes / 1048576.0, nid);
    return 1;
}
// A sparse texture whose pages or mappings changed: its finest mapped level moved finer, or two or more levels coarser, → made again; else the changed parts uploaded
static void sparse_refresh(vka_img *im, VkCommandBuffer cb) {
    uint32_t vmin, b = sparse_base(im->vpool, im->mem, &im->d, &im->L, &vmin);
    if (b < im->bfloor && vks_va_free() < im->bneed) b = im->bfloor;   // (levels left out for the sparse address space; tried again once what the finer level asked for is free: a
                                                                          // rebase counts the old image's address space until it goes, vka_after, and a finer start must fit beside the current image)
    if (im->dcap && !im->rs) { uint32_t bd = dense_floor(&im->d, &im->L, b); if (bd > b) b = bd; }   // (a dense image under DM_VK_SPARSE_DENSE_MB: no rebase to a start the cap moves back)
    if (vmin != im->vmin) {   // the views start elsewhere: the texture IDs that name it are written again
        if (g_rebase < 32) VLOG("sparse texture serial %llu %ux%u format %#x: sampled from level %u (was %u)", (unsigned long long)im->serial, im->d.width, im->d.height, im->d.format, vmin, im->vmin);
        im->vmin = vmin; redirty_ids(im);
    }
    // A new image (rebase): its barrier and its whole upload in the upload batch when cb is the replay's (nothing recorded before reads the new image)
    if (im->d.target != NVN_TEXTURE_TARGET_3D && (b < im->base || b >= im->base + 2)) {
        VkCommandBuffer ucb = cb && cb == vka_rp_cb() && vka_up_on() ? vka_up_begin() : VK_NULL_HANDLE;
        int made = img_rebase(im, b, ucb ? ucb : cb);
        if (made) upload_sparse(im, ucb ? ucb : cb, 1);
        if (ucb) vka_up_end();
        if (made) return;
    }
    upload_sparse(im, cb, 0);
}
// ---------- Large images (diagnostic, DM_VK_BIGIMG_MB) ----------
// For each image of at least DM_VK_BIGIMG_MB (default 64; memrun-style runs set 16): its first GPU write (vka_img_written_at: frame and site), the draws that bound it for sampling
// (id_view), and the other textures found over its storage (a texture of the same storage and shape shares the image, same_shape; one of another shape or format gets an image
// of its own, so content drawn through one is not in the other). The ctl stats add the largest ones the GPU has not written (vka_tex_big_stats). Caller holds g_tmu
static uint64_t big_min(void) { double mb = VKA_ENVF("DM_VK_BIGIMG_MB", 64.0); return mb > 0 ? (uint64_t)(mb * 1048576.0) : UINT64_MAX; }
static int ranges_meet(const uint8_t *a, uint64_t an, const uint8_t *b, uint64_t bn) { return a && b && a < b + bn && b < a + an; }
static void ovl_add(vka_img *big, uint64_t serial) { if (big->novl < 4) big->ovl[big->novl] = serial; big->novl++; }
static void big_note(vka_img *im, const tex_t *t) {   // a new image of texture t
    uint64_t mn = big_min(); static _Atomic int nl;
    if (!t->mem || mn == UINT64_MAX) return;
    for (int i = 0; i < g_nbig; i++) { vka_img *b = g_big[i];
        if (b == im || !ranges_meet(b->mem, b->L.size, t->mem, t->L.size)) continue;
        ovl_add(b, t->serial);
        if (atomic_fetch_add(&nl, 1) < 32) VLOG("large image serial %llu (%ux%u format %#x, storage %p+%#llx): texture serial %llu %ux%ux%u layers %u format %#x flags %#x target %d over its storage (%p+%#llx), an image of its own%s",
            (unsigned long long)b->serial, b->w, b->h, b->d.format, (const void *)b->mem, (unsigned long long)b->L.size, (unsigned long long)t->serial, t->d.width, t->d.height, t->d.depth, t->L.layers,
            t->d.format, t->d.flags, t->d.target, (const void *)t->mem, (unsigned long long)t->L.size, im->m.z ? " (zero-shared)" : ""); }
    if (im->m.size < mn) return;
    for (int i = 0; i < g_nlive; i++) { vka_img *o = g_live[i];
        if (o == im || !ranges_meet(o->mem, o->L.size, t->mem, t->L.size)) continue;
        ovl_add(im, o->serial);
        if (atomic_fetch_add(&nl, 1) < 32) VLOG("large image serial %llu (%ux%u format %#x, storage %p+%#llx): made over the storage of texture serial %llu %ux%u format %#x flags %#x (%p+%#llx, %s)",
            (unsigned long long)im->serial, im->w, im->h, im->d.format, (const void *)t->mem, (unsigned long long)t->L.size, (unsigned long long)o->serial, o->w, o->h, o->d.format, o->d.flags,
            (const void *)o->mem, (unsigned long long)o->L.size, o->gpu_owned ? "GPU-written" : "not GPU-written"); }
    if (g_nbig < 64) g_big[g_nbig++] = im;
}
static void big_share(vka_img *im, const tex_t *t) {   // texture t shares im (same storage and shape)
    if (im->m.size < big_min() || t->serial == im->serial) return;
    ovl_add(im, t->serial);
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VLOG("large image serial %llu (%ux%u format %#x): texture serial %llu (format %#x) of the same storage and shape shares it", (unsigned long long)im->serial,
                                                                  im->w, im->h, im->d.format, (unsigned long long)t->serial, t->d.format);
}
void vka_tex_big_stats(char *b, size_t n) {
    uint64_t mn = big_min(); if (n) b[0] = 0;
    if (mn == UINT64_MAX || !n) return;
    pthread_mutex_lock(&g_tmu);
    vka_img *top[8]; int nt = 0, all = 0;
    for (int i = 0; i < g_nlive; i++) { vka_img *im = g_live[i];
        if (im->gpu_owned || im->mode != ST_ZERO || im->from_mem || im->m.size < mn) continue;
        all++;
        int k = nt < 8 ? nt++ : 8; if (k == 8) { if (im->m.size <= top[7]->m.size) continue; k = 7; }
        while (k > 0 && top[k - 1]->m.size < im->m.size) { top[k] = top[k - 1]; k--; }
        top[k] = im; }
    size_t l = (size_t)snprintf(b, n, "large images the GPU has not written: %d", all);
    for (int i = 0; i < nt && l < n; i++) { vka_img *im = top[i];
        l += (size_t)snprintf(b + l, n - l, "; serial %llu %ux%u format %#x %.0f MiB%s, sampled by %u draws, %d refs, %u other textures over its storage", (unsigned long long)im->serial, im->w, im->h, im->d.format,
                              im->m.size / 1048576.0, im->m.z ? " zero-shared" : "", im->nsamp, im->refs, im->novl);
        for (uint32_t k = 0; k < im->novl && k < 4 && l < n; k++) { smap_ent *e = map_get(im->ovl[k]);
            l += (size_t)snprintf(b + l, n - l, "%s%llu%s", k ? " " : " (", (unsigned long long)im->ovl[k], !e || !e->im ? "?" : e->im == im ? "=" : e->im->gpu_owned ? "W" : "-"); }
        if (im->novl && l < n) l += (size_t)snprintf(b + l, n - l, ")"); }
    pthread_mutex_unlock(&g_tmu);
}

// ---------- Zero-shared images ----------
// A large image whose content is the GPU's (ST_ZERO: render targets, copy destinations, shader images) holds zeros until the GPU first writes it, and many engines make such
// targets long before they draw into them, or never: Mario Kart World 1.8.0 keeps four 16384² R8 terrain targets (341 MiB each, flags SPARSE | COMPRESSIBLE, no sparse
// residency for 8-bit formats on the Adreno 840) and about 300 MB of other cleared images that its scene never writes. On the Switch such a texture costs only its pool
// storage. So a new image of at least DM_VK_ZSHARE_MB (default 4; NVN storage bytes) that is dense, single-sampled, not 3D, not block-compressed, not linear and not a display
// texture, made with ST_ZERO content, is created with VK_IMAGE_CREATE_ALIAS_BIT and bound at offset 0 of one zeroed allocation per identical create info (vka_imgmem.c
// vka_imem_bind_zero; Vulkan's "Memory Aliasing": images of identical create info with ALIAS_BIT bound at the same offset read the memory alike). Each image's first use clears
// it to zero behind a full barrier as before (zeros onto zeros, which also sets that image's layout and the driver's compression metadata). Before its first write (vka_tex_own:
// an attachment at render-pass begin, a clear, a copy or blit destination, a buffer-to-image copy, a shader image, a CPU re-upload) it gets memory of its own (img_own): a new
// image of the same texture, cleared to zero in the upload batch (nothing recorded before reads it), swapped in place as img_storage_upgrade does (every serial and view that
// shares it follows; the recording memo and the texture IDs that name it are made again), the old one destroyed after the submission, or once its holders let it go.
// A write that comes without it is logged [RED] (vka_img_written_at). DM_VK_ZSHARE=0 (live: images made from then on): every image has memory of its own, as before
static uint64_t g_zown;
// A depth / stencil image's first content (its zero clear at its first use, img_first_use, or with the memory of its own a zero-shared one gets, img_own) is recorded into
// the submission being recorded when no pass is open there, not into the upload batch: a clear has no staging for the batch to retire. On Turnip (Adreno 840, Mainline
// Turnip v32) a depth image first cleared in the upload batch (another command buffer, earlier on the queue) and then cleared and drawn into with LRZ by a pass right after a
// pass over another depth target lost the device (docs/reference/rendering.md "Turnip hangs in the first 3D frame of a cold run"); with the clear in the pass's own command
// buffer it did not. No valid-usage rule of ours was found broken (queue order, a full barrier at the batch's end), so this is a workaround for the driver, whose cause is
// open; it holds for every driver. DM_VK_DS_FIRST_HERE=0 (live): through the upload batch, as before
static int ds_here(const vka_img *im, VkCommandBuffer cb) { return im->f.kind >= 3 && cb && cb == vka_rp_cb() && !vka_rp_is_open() && VKA_ENV("DM_VK_DS_FIRST_HERE", 1); }
static int img_own(vka_img *im, VkCommandBuffer cb) {   // caller holds g_tmu; 1 = im has memory of its own
    if (!im->m.z) return 1;
    tex_t t = {0}; t.serial = im->serial; t.mem = (uint8_t *)im->mem; t.d = im->d; t.L = im->L;
    if (im->usage & VK_IMAGE_USAGE_STORAGE_BIT) t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;   // (made with storage use, or upgraded to it)
    VkCommandBuffer ucb = !vka_scr_up && !ds_here(im, cb) && cb && cb == vka_rp_cb() && vka_up_on() ? vka_up_begin() : VK_NULL_HANDLE, rc = ucb ? ucb : cb;
    vka_img *n = rc ? img_create(&t, &im->f, im->base) : NULL;   // (g_zwant is 0: memory of its own)
    if (!n) { if (ucb) vka_up_end();
        static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("zero-shared image serial %llu %ux%u format %#x: could not make writable backing (%.0f MiB%s)", (unsigned long long)im->serial,
                                                                      im->w, im->h, im->d.format, im->m.size / 1048576.0, rc ? "" : ", no command buffer");
        return 0; }
    vka_img_barrier(rc, n->img, n->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    VkImageSubresourceRange rg = {n->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    if (n->f.kind >= 3) { VkClearDepthStencilValue z = {0, 0}; vk.vkCmdClearDepthStencilImage(rc, n->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg); }
    else { VkClearColorValue z = {{0}}; vk.vkCmdClearColorImage(rc, n->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg); }
    vka_barrier(rc);
    if (ucb) vka_up_end();
    n->inited = 1;
    VkImage oi = im->img; vka_imem om = im->m; void *ov = im->views;
    im->img = n->img; im->m = n->m; im->views = NULL; im->usage = n->usage; im->bytes = n->bytes; im->fl = n->fl;
    im->cflags = n->cflags; im->nvf = n->nvf; memcpy(im->vf, n->vf, sizeof im->vf);
    n->img = oi; n->m = om; n->views = ov; n->bytes = 0;
    if (im->holds) { n->zold = im->zold; im->zold = n; }   // (a holder may read im->img unlocked: the old image stays until it lets go, vka_tex_drop)
    else vka_retire(vka_fence_last() + 1, img_destroy, n);   // (after the submission being recorded, which may hold commands that read it)
    atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release); tex_epoch_bump();
    unsigned nid = redirty_ids(im);
    vka_imem_zowned();
    if (g_zown++ < 16) VLOG("%s image serial %llu %ux%u layers %u format %#x: memory of its own at its first write (%.1f MiB, frame %llu, %u texture IDs written again)", om.z == VKA_ZSHARE_LINEAR ? "linear zero" : "zero-shared", (unsigned long long)im->serial,
                            im->w, im->h, im->layers, im->d.format, im->bytes / 1048576.0, (unsigned long long)vka_frame(), nid);
    return 1;
}
int vka_tex_own(vka_img *im, VkCommandBuffer cb) {
    if (!im || !im->m.z) return 1;   // (m.z changes on the recording thread only)
    if (!vka_up_on() && cb && cb == vka_rp_cb() && vka_rp_is_open()) vka_rp_end();   // (no upload batch: the clear goes into cb, outside a pass)
    pthread_mutex_lock(&g_tmu);
    int ok = img_own(im, cb);
    pthread_mutex_unlock(&g_tmu);
    return ok;
}

// Adreno's low-resolution depth (LRZ) across depth buffers, after nx2android's Vulkan backend: its driver applied the LRZ of the depth buffer used before in the binning of
// later passes on other depth images and culled whole triangles (Xenoblade Chronicles 3's cloud dome, 13 Sentinels' checkerboard of stale bins there). A transfer write into
// the image a pass switches away from drops it; a one-texel read before a pass that loads its depth drops a stale one of its own. vka_draw.c rp_begin calls this before a
// pass with a depth image when DM_VK_LRZ_TOUCH=1 (experimental, live, default 0: no game here is shown to need it yet). The image switched away from is kept to this
// submission (its last fence), so the copy never meets a freed image
static void lrz_copy(VkCommandBuffer cb, vka_img *im, int write) {
    if (!im || !im->img || !(im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || im->samples > 1) return;   // (a multisampled image cannot be copied to a buffer)
    vka_span s; if (!vka_scratch(16, 16, &s)) return;
    VkBufferImageCopy c = {s.off, 0, 0, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, {0, 0, 0}, {1, 1, 1}};
    vka_barrier(cb); vk.vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, s.buf, 1, &c); vka_barrier(cb);
    if (write) { vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c); vka_barrier(cb); }   // the same texel back: unchanged
}
void vka_lrz_touch(VkCommandBuffer cb, vka_img *cur, int loads) {
    vka_img *prev = NULL;
    pthread_mutex_lock(&g_tmu);
    if (g_lrz_prev && g_lrz_prev != cur) { prev = g_lrz_prev; uint64_t f = vka_fence_last() + 1; if (prev->last_fence < f) prev->last_fence = f; }
    g_lrz_prev = cur;
    pthread_mutex_unlock(&g_tmu);
    if (prev) lrz_copy(cb, prev, 1);
    if (loads) lrz_copy(cb, cur, 0);
}

// ---------- Soft textures (vka_soft.h; profile tex_soft) ----------
// How many of the finest levels a soft texture leaves out: DM_VK_TEX_SOFT_LEVELS (live, 1 by default, 2 with RAM saver Strong, DM_VK_RAM_SAVER=2; 1 to 3), leaving at least two levels. Each level out quarters what
// is left: 1 keeps a quarter of the texture, 2 a sixteenth. For a game whose textures in use alone overrun memory (Mario Kart World on a 12 GB device: 3.9 GB of images in use)
static uint32_t soft_levels(uint32_t levels) {
    uint32_t n = (uint32_t)VKA_ENV("DM_VK_TEX_SOFT_LEVELS", VKA_ENV("DM_VK_RAM_SAVER", 0) >= 2 ? 2 : 1); if (n < 1) n = 1; if (n > 3) n = 3;
    return levels > 2 && n > levels - 2 ? levels - 2 : n;
}
static uint32_t d_levels_of(const tex_t *t) { return t->d.levels ? (uint32_t)t->d.levels : 1; }
// A large block-compressed texture from the game's files (vksoft_candidate, with content from its storage: ST_TRACK / ST_FILL) is an image from texture level 1 (img_create's
// base, the mechanism a sparse texture's left-out levels use): uploads deswizzle texture level image level + base (upload_, upload_mt), views, render targets and copies map
// texture levels through vka_img_lv / vksoft_view, and a view of level 0 starts at level 1 while a copy of level 0 is skipped. What the game sees differently: softer texels
// where level 0 would be sampled, and a size query, an explicit level of detail or a texel fetch with a level in a shader sees the image's numbering (one level lower, half
// the size), as for sparse textures. A copy out of a soft texture, or into its level 0, makes it whole first (soft_harden: a new image from level 0, uploaded from its
// storage, swapped in place as img_own does), and its storage stays whole for every texture made over it from then on. Ported from plumber-racer-2 (MIT, copyright seedds:
// nvn_mtl.m tex_soft, tex_soft_level, soft_harden). Not ported: tex_soft_release / soft_sweep, which give the guest pages only level 0 holds back to the system. On Android
// a texture's pool is placed Vulkan memory once the GPU has an address in it (vka_mem.c): one VkDeviceMemory, committed when allocated, mapped at the pool's address, so
// dropping those pages (madvise) frees nothing; releasing them would take splitting the pool's allocation (open). DM_VK_TEX_SOFT=0 / 1 overrides the profile (live: images made from then on)
static int soft_on(void) {
    // RAM saver (DM_VK_RAM_SAVER) turns it on for a game whose profile does not forbid it (ram_saver_soft off); DM_VK_TEX_SOFT=0 / 1 still wins
    int profile = DM_GAME_TEX_SOFT || (DM_GAME_LOW_RAM_TEX_SOFT && vka_low_ram());
    int on = VKA_ENV("DM_VK_TEX_SOFT", profile || (DM_GAME_RAM_SAVER_SOFT && VKA_ENV("DM_VK_RAM_SAVER", 0))) != 0;
    static _Atomic int logged; if (on && !atomic_exchange(&logged, 1)) VLOG("soft textures: large block-compressed textures from the game's files kept without their finest level (profile tex_soft; DM_VK_TEX_SOFT=0 turns it off)");
    return on;
}
static int soft_want(const tex_t *t, const vka_fmt *f, int mode) {   // caller holds g_tmu
    if (mode != ST_TRACK && mode != ST_FILL) return 0;
    const nvn_texdesc *d = &t->d;
    vksoft_tex c = {(uint32_t)d->width, (uint32_t)d->height, (uint32_t)d->levels, d->samples > 1 ? (uint32_t)d->samples : 1, f->bw, t->has_layout, t->mem != NULL,
                    d->target == NVN_TEXTURE_TARGET_2D || d->target == NVN_TEXTURE_TARGET_2D_ARRAY, t->pool && pool_sparse(t->pool),
                    (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0};
    return f->kind < 3 && vksoft_candidate(&c) && !vksoft_has(&g_soft_hard, (uint64_t)(uintptr_t)t->mem) && soft_on();
}
static void soft_line(char *b, size_t n) {   // caller holds g_tmu
    snprintf(b, n, "soft textures: %llu now without their finest level, %.1f MiB of storage left out of their images (%llu made, %llu made whole again: the game copied from them)",
             (unsigned long long)g_soft_n, g_soft_bytes / 1048576.0, (unsigned long long)g_soft_made, (unsigned long long)g_soft_whole);
}
static void soft_note(vka_img *im, const tex_t *t) {   // a new soft image (caller holds g_tmu)
    if (!im->base) return;   // (img_create_ starts it at 0 when it could not; DM_VK_TEX_SOFT_LEVELS may start it at 2 or 3)
    im->soft = 1; im->soft_saved = vksoft_saved(nvn_tex_level_offset(&t->d, im->base ? im->base : 1), im->layers);
    g_soft_n++; g_soft_bytes += im->soft_saved; g_soft_made++;
    if (g_soft_made <= 4) VLOG("soft texture serial %llu %ux%u layers %u levels %u format %#x: an image of its levels %u-%u (%.1f MiB of storage left out)", (unsigned long long)t->serial,
                               t->d.width, t->d.height, im->layers, t->d.levels, t->d.format, im->base, t->d.levels - 1, im->soft_saved / 1048576.0);
    if (!(g_soft_made & (g_soft_made - 1)) || !(g_soft_made % 1024)) { char b[300]; soft_line(b, sizeof b); VLOG("%s", b); }   // (1, 2, 4, ... and every 1024th; the ctl stats print it too)
}
void vka_tex_soft_stats(char *b, size_t n) { pthread_mutex_lock(&g_tmu); soft_line(b, n); pthread_mutex_unlock(&g_tmu); }

// ---------- Where the image memory goes (diagnostic, the ctl stats) ----------
// The live images by content and by why the cache keeps them (vktl_evictable's reasons), and the largest ones: for a game whose images in use overrun memory (Mario Kart World,
// 3.9 GB on a 12 GB device) this says which lever helps - smaller texture assets (soft textures, compressed or resized), render targets (resolution), or images kept by a rule
static uint64_t g_gpu_evicted;   // GPU-written images the prune took (each made again empty if the game uses it)
static int g_psi_shrink;    // the pressure policy is pressed past its shrink mark at the last update: GPU-written images may go too (vktl_evictable)
static int g_img_pinned;    // DM_VK_IMG_LIMIT_MB is set: the pinned limit replaces the policy's rule, its working set and its guard (vktl_ws_active)
// The texture cache's switches (vka_texlimit.h): DM_VK_IMG_RESERVE_MB picks the RAM reserve's rule, DM_VK_IMG_PSI the pressure policy, and the three marks its thresholds
static vktl_cfg img_cfg(void) {
    vktl_cfg c = vktl_cfg_default();
    c.mb = VKA_ENV("DM_VK_IMG_RESERVE_MB", 0);
    c.psi = VKA_ENV("DM_VK_IMG_PSI", 1);
    c.hold = VKA_ENVF("DM_VK_IMG_PSI_HOLD", VKTL_PSI_HOLD);
    c.ease = VKA_ENVF("DM_VK_IMG_PSI_EASE", VKTL_PSI_EASE);
    c.shrink = VKA_ENVF("DM_VK_IMG_PSI_SHRINK", VKTL_PSI_SHRINK);
    c.saver = VKA_ENV("DM_VK_RAM_SAVER", 0);
    c.deficit = VKA_ENV("DM_VK_IMG_DEFICIT", 1);
    return vktl_cfg_check(c);   // (vktl_cfg_check: a hold mark at or under the ease mark flaps, so the defaults fill in for it)
}
enum { IK_GPU, IK_ZERO_SHARED, IK_BC, IK_RAW, IK_SPARSE, IK_CLEARED, IK_N };
static const char *const ik_name[IK_N] = {"GPU-written", "zero-shared, not yet written", "from storage, block-compressed", "from storage, uncompressed", "sparse", "cleared, never written"};
enum { IR_HELD, IR_NEW, IR_FENCE, IR_RECENT, IR_WS, IR_GPU_GRACE, IR_EVICTABLE, IR_N };
static const char *const ir_name[IR_N] = {"held", "never used", "GPU not done", "used in the last 2 frames", "in the working set", "GPU-written, kept", "evictable"};
static int img_kind(const vka_img *im) {
    if (im->gpu_owned) return IK_GPU;
    if (im->m.z) return IK_ZERO_SHARED;
    if (im->mode == ST_SPARSE || im->rs) return IK_SPARSE;
    if (im->mode == ST_TRACK || im->mode == ST_FILL) return im->f.bw > 1 ? IK_BC : IK_RAW;
    return IK_CLEARED;
}
// Whether the prune would skip this image for the working set, with the switches in force: what makes IR_WS (vktl_skip_ws, the same predicate the prune loop calls)
static int ws_kept(uint64_t cur, uint64_t last) { vktl_cfg c = img_cfg(); return vktl_skip_ws(&c, g_img_pinned > 0, cur, last); }
// DM_VK_IMG_GPU_REDRAWN (live, default 1): only GPU-written images the game draws again before reading may go under pressure (vktl_gpu_redrawn); 0 = any, as before
// A level child is drawn through its parent: the parent's writes, the child's own reads
static int gpu_redrawn(const vka_img *im) { const vka_img *w = im->par ? im->par : im;
    return !VKA_ENV("DM_VK_IMG_GPU_REDRAWN", 1) || vktl_gpu_redrawn(im->last_frame, w->wr_frame, w->wr_prev, VKTL_KEEP_FRAMES); }
static int img_keep_reason(const vka_img *im, uint64_t cur, uint64_t done, int ws) {   // ws: vktl_skip_ws says this image is the working set
    if (im->holds) return IR_HELD;
    if (!im->last_frame || cur <= im->last_frame) return IR_NEW;
    if (im->last_fence && done < im->last_fence) return IR_FENCE;
    uint64_t age = cur - im->last_frame;
    if (age < VKTL_KEEP_FRAMES) return IR_RECENT;
    if (ws) return IR_WS;
    if (im->gpu_owned && !(g_psi_shrink && age >= VKTL_GPU_FRAMES && gpu_redrawn(im))) return IR_GPU_GRACE;
    return IR_EVICTABLE;
}
void vka_tex_kind_log(void) {
    pthread_mutex_lock(&g_tmu);
    uint64_t cur = vka_frame(), done = vka_done(), kb[IK_N] = {0}, rb[IR_N] = {0}, kr[IK_N][IR_N] = {{0}}, soft_b = 0, bc_big = 0;
    int kn[IK_N] = {0}, rn[IR_N] = {0}, soft_n = 0;
    enum { TOP = 16 }; vka_img *top[TOP]; int nt = 0;
    for (int i = 0; i < g_nlive; i++) {
        vka_img *im = g_live[i]; int k = img_kind(im), r = img_keep_reason(im, cur, done, ws_kept(cur, im->last_frame));
        kb[k] += im->bytes; kn[k]++; rb[r] += im->bytes; rn[r]++; kr[k][r] += im->bytes;
        if (im->soft) { soft_n++; soft_b += im->bytes; } else if (k == IK_BC && im->bytes >= 4 * 1048576ull) bc_big += im->bytes;
        int j = nt < TOP ? nt++ : TOP; if (j == TOP) { if (im->bytes <= top[TOP - 1]->bytes) continue; j = TOP - 1; }
        while (j > 0 && top[j - 1]->bytes < im->bytes) { top[j] = top[j - 1]; j--; }
        top[j] = im;
    }
    char b[1600]; size_t l = (size_t)snprintf(b, sizeof b, "ctl: images by content, frame %llu:", (unsigned long long)cur);
    for (int k = 0; k < IK_N && l < sizeof b; k++) {
        if (!kn[k]) continue;
        l += (size_t)snprintf(b + l, sizeof b - l, " %s %.0f MiB (%d;", ik_name[k], kb[k] / 1048576.0, kn[k]);
        for (int r = 0; r < IR_N && l < sizeof b; r++) if (kr[k][r]) l += (size_t)snprintf(b + l, sizeof b - l, " %s %.0f", ir_name[r], kr[k][r] / 1048576.0);
        if (l < sizeof b) l += (size_t)snprintf(b + l, sizeof b - l, ");");
    }
    VLOG("%s", b);
    l = (size_t)snprintf(b, sizeof b, "ctl: images by why they stay:");
    for (int r = 0; r < IR_N && l < sizeof b; r++) l += (size_t)snprintf(b + l, sizeof b - l, " %s %.0f MiB (%d);", ir_name[r], rb[r] / 1048576.0, rn[r]);
    if (l < sizeof b) snprintf(b + l, sizeof b - l, " soft textures %.0f MiB (%d); block-compressed from storage, 4 MiB or more and not soft, %.0f MiB", soft_b / 1048576.0, soft_n, bc_big / 1048576.0);
    VLOG("%s", b);
    for (int i = 0; i < nt; i++) {
        vka_img *im = top[i];
        VLOG("ctl: image %d: serial %llu %ux%ux%u layers %u levels %u (from %u) format %#x vk %d samples %u, %.1f MiB, %s, %s (last used %lld frames ago), %d holds, sampled by %u draws%s%s",
             i + 1, (unsigned long long)im->serial, im->w, im->h, im->depth, im->layers, im->levels, im->base, im->d.format, (int)im->f.vk, im->samples, im->bytes / 1048576.0,
             ik_name[img_kind(im)], ir_name[img_keep_reason(im, cur, done, ws_kept(cur, im->last_frame))], im->last_frame ? (long long)(cur - im->last_frame) : -1LL, im->holds, im->nsamp,
             im->soft ? ", soft" : "", im->is_video ? ", video" : "");
    }
    VLOG("ctl: parked images (DM_VK_IMG_PARK %d, -1 keeps GPU-written storage for two frames): %d now, %llu parked, %llu taken again by a new texture object, %llu let go; superseded GPU-written images (DM_VK_IMG_SUPERSEDE %d): %llu marked, %llu evicted", VKA_ENV("DM_VK_IMG_PARK", -1), g_npark,
         (unsigned long long)g_park_n, (unsigned long long)g_park_revived, (unsigned long long)g_park_expired, VKA_ENV("DM_VK_IMG_SUPERSEDE", 0), (unsigned long long)g_sup_n, (unsigned long long)g_sup_ev);
    pthread_mutex_unlock(&g_tmu);
    made_log();
}
// The image of a soft texture made again from level 0 and uploaded whole from its storage, swapped in place (every serial and view that shares it follows; the texture IDs
// that name it are written again); the old image goes after the submission being recorded, or once its holders let it go. Caller holds nvn_pool_use and g_tmu; 1 = whole
static int soft_harden(vka_img *im, VkCommandBuffer cb, const char *why) {
    if (!im->soft) return 1;
    vksoft_add(&g_soft_hard, (uint64_t)(uintptr_t)im->mem);   // (textures made over this storage from now on are whole)
    if (img_pool_dead(im)) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 4) VRED("soft texture serial %llu %ux%u format %#x: %s, but its pool was finalized: its finest level cannot be read again (that copy of it is skipped)",
                                                                                   (unsigned long long)im->serial, im->d.width, im->d.height, im->d.format, why); return 0; }
    tex_t t = {0}; t.serial = im->serial; t.mem = (uint8_t *)im->mem; t.d = im->d; t.L = im->L;
    VkCommandBuffer ucb = !vka_scr_up && cb && cb == vka_rp_cb() && vka_up_on() ? vka_up_begin() : VK_NULL_HANDLE, rc = ucb ? ucb : cb;
    vka_img *n = rc ? img_create(&t, &im->f, 0) : NULL;
    if (!n) { if (ucb) vka_up_end();
        static _Atomic int k; if (atomic_fetch_add(&k, 1) < 4) VRED("soft texture serial %llu %ux%u format %#x: %s, but no whole image was made%s: its finest level stays out (that copy of it is skipped)",
                                                                  (unsigned long long)im->serial, im->d.width, im->d.height, im->d.format, why, rc ? "" : " (no command buffer)");
        return 0; }
    if (im->gpu_owned) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 4) VRED("soft texture serial %llu: %s after the GPU wrote it: made whole from its storage, which does not hold those writes (open)", (unsigned long long)im->serial, why); }
    VkImage oi = im->img; vka_imem om = im->m; void *ov = im->views; uint64_t ob = im->bytes; uint32_t ow = im->w, oh = im->h;
    im->img = n->img; im->m = n->m; im->views = NULL; im->usage = n->usage; im->bytes = n->bytes; im->w = n->w; im->h = n->h; im->levels = n->levels; im->base = 0;
    im->cflags = n->cflags; im->nvf = n->nvf; memcpy(im->vf, n->vf, sizeof im->vf); im->fl = n->fl; im->pool_fit = n->pool_fit;   // (the new image's format list, as img_storage_upgrade takes it)
    n->img = oi; n->m = om; n->views = ov; n->bytes = 0; g_img_bytes -= ob;
    if (im->holds) { n->zold = im->zold; im->zold = n; }   // (a holder may read im->img unlocked: the old image stays until it lets go, vka_tex_drop)
    else vka_retire(vka_fence_last() + 1, img_destroy, n);   // (after the submission being recorded, which may hold commands that read it)
    im->soft = 0; g_soft_n--; g_soft_bytes -= im->soft_saved; g_soft_whole++;
    atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release); tex_epoch_bump();
    unsigned nid = redirty_ids(im);
    vka_img_barrier(rc, im->img, im->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    if (im->track) upload_tracked(im, &t, rc); else upload_fill(im, &t, rc);
    VkCommandBuffer ec = vka_up_cur(rc); if (ec) vka_barrier(ec);
    if (ucb) { vka_up_point(vka_up_cur(ucb)); vka_up_end(); }
    if (g_soft_whole <= 4 || !(g_soft_whole & (g_soft_whole - 1)))
        VLOG("soft texture serial %llu %ux%u layers %u format %#x: %s: made whole (%ux%u → %ux%u, %.1f → %.1f MiB, %u texture IDs written again; %llu so far)", (unsigned long long)im->serial,
             im->d.width, im->d.height, im->layers, im->d.format, why, ow, oh, im->w, im->h, ob / 1048576.0, im->bytes / 1048576.0, nid, (unsigned long long)g_soft_whole);
    return 1;
}
void vka_tex_soft_copy(vka_img *im, int dst_level, VkCommandBuffer cb) {
    if (!im || !im->soft || dst_level > 0) return;   // (soft changes on the recording thread only; a copy into level 1 or coarser goes into the image's levels: vka_img_lv)
    if (!vka_up_on() && cb && cb == vka_rp_cb() && vka_rp_is_open()) vka_rp_end();   // (no upload batch: the upload goes into cb, outside a pass)
    nvn_pool_use(1); pthread_mutex_lock(&g_tmu);   // (the upload reads guest storage: no pool is finalized under it; taken before g_tmu, as vka_tex_prepare does)
    soft_harden(im, cb, dst_level < 0 ? "the game copies from it" : "the game copies into its finest level");
    pthread_mutex_unlock(&g_tmu); nvn_pool_use(0);
}

// The content a new image of t starts with (storage_mode), decided before the image is made (vka_tex_get: a zero-shared image is made only for ST_ZERO)

static vka_img *g_bc_sync[64];
static int g_nbc_sync;
static int bc_cancel_locked(vka_img *im) {   // caller holds g_tmu: the entries' references, which vka_tex_drop_pool gives back
    int n = 0;
    for (int i = 0; i < g_nbc_sync; i++) if (g_bc_sync[i] == im) { g_bc_sync[i] = NULL; n++; }
    return n;
}
static int bc_alias_match(const vka_img *src, const vka_img *dst) {
    if (!src || !dst || src == dst || !src->mem || src->mem != dst->mem) return 0;
    if (compressed(&src->f) || !compressed(&dst->f) || src->f.bpb != dst->f.bpb) return 0;
    // BC6H / BC7 are RGBA images under the pvrplaced shim (it decodes only vkCmdCopyBufferToImage uploads): a GPU copy of blocks into them is not a block copy there
    if (dst->f.vk == VK_FORMAT_BC6H_UFLOAT_BLOCK || dst->f.vk == VK_FORMAT_BC6H_SFLOAT_BLOCK || dst->f.vk == VK_FORMAT_BC7_UNORM_BLOCK || dst->f.vk == VK_FORMAT_BC7_SRGB_BLOCK) return 0;
    if (src->levels != dst->levels || src->layers != dst->layers) return 0;
    uint32_t bw = (dst->w + dst->f.bw - 1) / dst->f.bw, bh = (dst->h + dst->f.bh - 1) / dst->f.bh;
    return src->w == bw && src->h == bh;
}
static void bc_sync_queue_locked(vka_img *src) {
    if (!src || compressed(&src->f) || !src->mem) return;
    if (g_nbc_sync >= 64) { static _Atomic int full; if (!atomic_exchange(&full, 1)) VRED("bc alias sync: more than 64 images wait for a copy into their block-compressed alias; the rest are skipped until the queue drains"); return; }
    int has_dst = 0, lk;
    for (vka_img *o = live_first(src->mem, &lk); o; o = live_next(o, src->mem, &lk))
        if (bc_alias_match(src, o)) { has_dst = 1; break; }
    if (!has_dst) return;
    for (int i = 0; i < g_nbc_sync; i++) if (g_bc_sync[i] == src) return;
    src->refs++;
    g_bc_sync[g_nbc_sync++] = src;
}
// The storage of a texture about to get its first image from it, read ahead (MADV_WILLNEED) before the image is made and the deswizzle reads it: a file-backed pool's page
// the kernel dropped (DM_MEM_FILEBACK) was read back from flash by the deswizzle's faults one window at a time, behind the game's own loading (Ocarina of Time: 75% of
// the replay thread's major faults; Asterwake c1069451, aad31c76). Asked in 128 KiB pieces by a thread of its own (vk-ahead), so the replay thread never waits for it.
// A layered texture is asked layer by layer from its first uploaded level (its skipped levels are in every layer). A hint: more than RA_N waiting are dropped.
// DM_VK_TEX_WILLNEED=0 (live): not asked
enum { RA_N = 256 };
static struct { pthread_mutex_t mu; pthread_cond_t cv; struct { uintptr_t a, e, step; uint32_t n; } q[RA_N]; unsigned at, n; int up; uintptr_t pg; } g_ra = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER};
static void *ra_main(void *x) {
    (void)x; pthread_setname_np(pthread_self(), "vk-ahead");
    enum { PIECE = 128 << 10 };
    const uintptr_t pg = g_ra.pg;   // (set before the thread is made)
    for (;;) {
        pthread_mutex_lock(&g_ra.mu); while (!g_ra.n) pthread_cond_wait(&g_ra.cv, &g_ra.mu);
        uintptr_t a0 = g_ra.q[g_ra.at].a, e0 = g_ra.q[g_ra.at].e, step = g_ra.q[g_ra.at].step; uint32_t n = g_ra.q[g_ra.at].n; g_ra.at = (g_ra.at + 1) % RA_N; g_ra.n--;
        pthread_mutex_unlock(&g_ra.mu);
        for (uint32_t i = 0; i < n; i++) {
            uintptr_t a = (a0 + i * step) & ~(pg - 1), e = (e0 + i * step + pg - 1) & ~(pg - 1);
            for (; a < e; a += PIECE) madvise((void *)a, e - a < PIECE ? e - a : PIECE, MADV_WILLNEED);   // (the reads are queued, not waited for)
        }
    }
    return NULL;
}
static void src_willneed(const tex_t *t, uint64_t from) {
    if (!t->mem || from >= t->L.size || (t->pool && pool_sparse(t->pool)) || !VKA_ENV("DM_VK_TEX_WILLNEED", 1)) return;   // (a sparse pool's storage is read through its page table)
    uint64_t ls = t->L.layer_size, end = t->L.size, step = 0; uint32_t n = 1;
    if (from && ls && ls < t->L.size) { n = (uint32_t)(t->L.size / ls); end = step = ls; }   // layered, levels skipped: each layer's own
    pthread_mutex_lock(&g_ra.mu);
    if (!g_ra.pg) g_ra.pg = (uintptr_t)sysconf(_SC_PAGESIZE);
    if (!g_ra.up) { pthread_t th; g_ra.up = !pthread_create(&th, NULL, ra_main, NULL); if (g_ra.up) pthread_detach(th); }
    if (g_ra.up && g_ra.n < RA_N) {
        unsigned k = (g_ra.at + g_ra.n++) % RA_N;
        g_ra.q[k].a = (uintptr_t)t->mem + from; g_ra.q[k].e = (uintptr_t)t->mem + end; g_ra.q[k].step = (uintptr_t)step; g_ra.q[k].n = n; pthread_cond_signal(&g_ra.cv);
    }
    pthread_mutex_unlock(&g_ra.mu);
}
static int first_mode(const tex_t *t, const vka_fmt *f, int cpu) {
    int samples = t->d.samples > 1 ? t->d.samples : 1, vpool = t->pool && pool_sparse(t->pool);
    uint64_t seen; uint8_t *c = samples == 1 && t->mem && !vpool ? gw_content(t->mem, t->L.size, &seen) : NULL;   // the content the mode's "holds data" checks look at
    int mode = samples == 1 ? storage_mode(t, c ? c : t->mem, f, cpu, g_first_sampled) : ST_ZERO;
    free(c);
    return mode;
}
// Guest copy release, probe (DM_TEX_RELEASE_PROBE, default 1; 0 off; logs only, changes nothing): Ocarina's profile asks for tex_release 2 (nxnative family, Metal only:
// nvn_mtl.m rel_mode gives the guest pages of a texture uploaded once back to the system, kid-with-sword-remake Kokiri 7.07 -> 5.2 GB). Before porting it to the replay this
// counts what it could give back here: whole pages of textures uploaded once (ST_FILL), by pool kind (CPU_NO_ACCESS: level 1; CPU-visible: level 2). Logged every 512th
static _Atomic uint64_t g_relp_n, g_relp_b[2];
static void rel_probe(const tex_t *t) {
    static int on = -1; if (on < 0) on = VKA_ENV("DM_TEX_RELEASE_PROBE", 1) != 0;
    if (!on || !t->mem || !t->pool || !t->L.size || t->d.samples > 1) return;
    unsigned pf = 0; int sp = 0; if (!nvn_pool_live(t->pool, &pf, &sp) || sp || (pf & NVN_MEMORY_POOL_FLAGS_VIRTUAL)) return;
    uintptr_t pg = (uintptr_t)getpagesize(), lo = ((uintptr_t)t->mem + pg - 1) & ~(pg - 1), hi = ((uintptr_t)t->mem + t->L.size) & ~(pg - 1);
    if (hi <= lo) return;
    int na = (pf & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) != 0;
    uint64_t b = atomic_fetch_add(&g_relp_b[na], hi - lo) + (hi - lo), n = atomic_fetch_add(&g_relp_n, 1) + 1;
    if (n <= 2 || !(n & 511)) VLOG("tex release probe: %llu textures uploaded once, %.1f MiB of whole pages in CPU_NO_ACCESS pools (level 1) and %.1f MiB in CPU-visible ones (level 2) could be given back (DM_TEX_RELEASE_PROBE=0 off)",
                                   (unsigned long long)n, (na ? b : atomic_load(&g_relp_b[1])) / 1048576.0, (na ? atomic_load(&g_relp_b[0]) : b) / 1048576.0);
}
static void img_first_use(vka_img *im, const tex_t *t, VkCommandBuffer cb, int mode) {
    if (im->m.z == VKA_ZSHARE_LINEAR) {
        // The global dependency orders earlier reads and layout transitions through all aliases of the backing.
        vka_barrier(cb);
        VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT, .oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = im->img,
            .subresourceRange = {im->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        vka_barrier(cb);
        im->inited = 1;
        im->mode = ST_ZERO;
        g_st_up[ST_ZERO]++;
        return;
    }
    vka_img_barrier(cb, im->img, im->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    im->inited = 1; im->first_fence = vka_rp_fence();   // (its first content is recorded below, into this part or an upload batch sent before it)
    if (mode != ST_ZERO) im->from_mem = 1;
    im->mode = (uint8_t)mode;
    if (im->rs && mode == ST_ZERO && sparse_gpu(t, &im->f)) { im->vbind = 1; sparse_bind(im, cb, 1); }   // (a GPU-written sparse texture: its tiles bound before the clear below)
    // (an upload into the upload batch may send it and go on in the next one: vka_up_cur is where it ended; NULL: none could be begun after a GPU hang)
    if (mode == ST_TRACK) { im->track = 1; im->span = nvn_dirty_span(t->mem, t->L.size); upload_tracked(im, t, cb); g_st_up[mode]++; if ((cb = vka_up_cur(cb))) vka_barrier(cb); return; }
    if (mode == ST_SPARSE) { im->vtrack = 1; upload_sparse(im, cb, 1); g_st_up[mode]++; if ((cb = vka_up_cur(cb))) vka_barrier(cb); return; }
    if (mode == ST_FILL) { upload_fill(im, t, cb); rel_probe(t); g_st_up[mode]++; if ((cb = vka_up_cur(cb))) vka_barrier(cb); return; }   // the copy before the draw or copy that reads it
    g_st_up[ST_ZERO]++;
    VkImageSubresourceRange rg = {im->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    if (im->f.kind >= 3) { VkClearDepthStencilValue z = {0, 0}; vk.vkCmdClearDepthStencilImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg); }
    else if (!compressed(&im->f)) { VkClearColorValue z = {{0}}; vk.vkCmdClearColorImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg); }
    else if (t->mem) { im->from_mem = 1; upload_fill(im, t, cb); cb = vka_up_cur(cb); }   // a compressed texture with no data yet: its storage (zeros) is a valid block pattern; Vulkan cannot clear it
    if (cb) vka_barrier(cb);
}

static int wb_cancel_locked(vka_img *im);    // (below, with the copy-back queue)
static void img_let_go_locked(vka_img *im) {   // an eviction after its map entries are gone: its queued copy-back cancelled (the forced count would leave the list holding a freed image), off the parking list, then the image goes
    wb_cancel_locked(im);
    park_del(im);
    im->refs = 1;
    unref_locked(im);
}
static void img_evict_locked(vka_img *im) {
    if (!im) return;
    redirty_ids(im);
    map_del_im(im);
    img_let_go_locked(im);
}
// The texture cache's limit (vka_texlimit.h): measured from the device every 60 frames (15 under memory pressure), or DM_VK_IMG_LIMIT_MB. Images over it are evicted least recently
// used first, never one used in this frame or the last, and never one of the working set (the scene's own images, which evicting only makes the next frames upload again); a working
// set larger than the limit stays (logged), as uploading it again every frame costs far more than the memory
static uint64_t g_img_lim, g_lim_frame, g_prune_dry, g_img_ws;   // g_img_ws: the working set at the last limit update (vktl_in ws_bytes)
static vktl_psi g_psi;   // the pressure policy across updates (vktl_psi_update: hysteresis, so a spike does not flap the limit)
static uint64_t meminfo_kb(const char *buf, const char *key) { const char *p = strstr(buf, key); return p ? strtoull(p + strlen(key), NULL, 10) : 0; }
// /proc/pressure/memory: the share of the last 10 s that some (full: every) task stalled on memory, in percent (-1 = not known). Android's lmkd decides by these, not by MemAvailable
static void psi_read(double *some, double *full) {   // either may be NULL
    if (some) *some = -1;
    if (full) *full = -1;
    int fd = open("/proc/pressure/memory", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    char b[256]; ssize_t n = read(fd, b, sizeof b - 1); close(fd);
    if (n <= 0) return;
    b[n] = 0;
    double sv = vktl_psi_field(b, VKTL_PSI_SOME), fv = vktl_psi_field(b, VKTL_PSI_FULL);
    if (some && sv >= 0.0) *some = sv;
    if (full && fv >= 0.0) *full = fv;
}
// The bytes of the images used in the last VKTL_WS_FRAMES frames: what the scene is drawing with, which evicting only makes it upload them again (vktl_pressure_limit)
static uint64_t img_ws_bytes(uint64_t cur_frame) {   // caller holds g_tmu
    if (!cur_frame) return 0;
    uint64_t ws = 0;
    for (int i = 0; i < g_nlive; i++) {
        const vka_img *im = g_live[i];
        if (im->last_frame && cur_frame >= im->last_frame && cur_frame - im->last_frame <= VKTL_WS_FRAMES) ws += im->bytes;
    }
    return ws;
}
// The profile's low-RAM keys (vka_lowram.h): decided once, from MemTotal, which does not change. One line says whether they apply, for a profile that sets them
int vka_low_ram(void) {
    static _Atomic int on = -1;
    int r = atomic_load(&on);
    if (r >= 0) return r;
    int has = DM_GAME_LOW_RAM_PLACE_PART_MB || DM_GAME_LOW_RAM_IMG_CACHE_MAX_MB || DM_GAME_LOW_RAM_APP_POOL_MB || DM_GAME_LOW_RAM_ADDR_NOPLACE || DM_GAME_LOW_RAM_TEX_SOFT, force = VKA_ENV("DM_VK_LOW_RAM", -1);
    uint64_t total = 0;
    if (has) {
        int fd = open("/proc/meminfo", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { char buf[2048]; ssize_t n = read(fd, buf, sizeof buf - 1); close(fd); if (n > 0) { buf[n] = 0; total = meminfo_kb(buf, "MemTotal:") << 10; } }
    }
    r = vklr_applies(has, total, force);
    int exp = -1;
    if (atomic_compare_exchange_strong(&on, &exp, r) && has)
        VLOG("low-RAM profile keys %s: MemTotal %.0f MiB%s (placed parts from %d MiB, image cache at most %d MiB, reported memory total %d MiB%s; DM_VK_LOW_RAM=0 / 1 overrides)", r ? "apply" : "do not apply",
             total / 1048576.0, force >= 0 ? (force ? ", DM_VK_LOW_RAM=1" : ", DM_VK_LOW_RAM=0") : total && total <= VKLR_MEM_TOTAL_MAX ? ", 12 GiB or less" : ", over 12 GiB",
             DM_GAME_LOW_RAM_PLACE_PART_MB, DM_GAME_LOW_RAM_IMG_CACHE_MAX_MB, DM_GAME_LOW_RAM_APP_POOL_MB, DM_GAME_LOW_RAM_ADDR_NOPLACE ? ", pools placed by parts not placed whole for their address" : "");
    return atomic_load(&on);
}
int vka_low_ram_place_part_mb(void) { return DM_GAME_LOW_RAM_PLACE_PART_MB && vka_low_ram() ? DM_GAME_LOW_RAM_PLACE_PART_MB : 0; }
// Read by hle_svc.c at the SDK's start, before the Vulkan device: vka_low_ram needs only /proc/meminfo, the switches (vka_ctl.c, getenv until the control thread sets one) and LOG
int vka_low_ram_app_pool_mb(void) { return DM_GAME_LOW_RAM_APP_POOL_MB && vka_low_ram() ? DM_GAME_LOW_RAM_APP_POOL_MB : 0; }
// The `image cache pressure` line (DM_VK_IMG_DIAG seconds, 0 = off): the numbers the eviction policy decides on, and what it has cost so far. The `ctl stats` line prints the same
// state on demand, so a run needs this only to see it over time
static void img_diag(const vktl_in *in, uint64_t lim, uint64_t imgs, const vktl_cfg *c, int pressed) {   // caller holds g_tmu
    double secs = VKA_ENVF("DM_VK_IMG_DIAG", 0.0);
    if (secs <= 0) return;
    static uint64_t next; static uint64_t last_n, last_b, last_en, last_eb;
    uint64_t now = now_ns();
    if (now < next) return;
    next = now + (uint64_t)(secs * 1e9);
    double full = -1; if (c->psi) { double some = in->psi_some10; psi_read(&some, &full); }
    VLOG("image cache pressure: limit %.0f MiB, images %.0f MiB (working set %.0f MiB in %d frames), MemAvailable %.0f MiB of %.0f MiB (reserve %.0f), PSI some avg10 %.1f %% / full %.1f %%; %s; since the last line made %llu images (%.0f MiB), evicted %llu (%.0f MiB)",
         lim / 1048576.0, imgs / 1048576.0, in->ws_bytes / 1048576.0, VKTL_WS_FRAMES, in->mem_avail / 1048576.0, in->mem_total / 1048576.0, vktl_reserve(in->mem_total, c, pressed) / 1048576.0,
         in->psi_some10 < 0 ? 0 : in->psi_some10, full < 0 ? 0 : full, !c->psi ? "pressure term off (DM_VK_IMG_PSI=0)" : pressed ? "under memory pressure: an eighth of RAM reserved, what is not the working set given back from the shrink mark" : "no memory pressure: the RAM rule",
         (unsigned long long)(g_img_made_n - last_n), (g_img_made_b - last_b) / 1048576.0, (unsigned long long)(g_img_evict_n - last_en), (g_img_evict_b - last_eb) / 1048576.0);
    last_n = g_img_made_n; last_b = g_img_made_b; last_en = g_img_evict_n; last_eb = g_img_evict_b;
}
void vka_tex_cache_stats(char *b, size_t n) {   // the `ctl stats` line's texture-cache state (vka_ctl.c): the same numbers as img_diag, plus the counters since start
    vktl_cfg c = img_cfg();
    pthread_mutex_lock(&g_tmu);
    vktl_in in = {.img_bytes = g_img_bytes + vka_imem_zbytes(), .ws_bytes = g_img_ws};
    int fd = open("/proc/meminfo", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { char buf[2048]; ssize_t r = read(fd, buf, sizeof buf - 1); close(fd);
                   if (r > 0) { buf[r] = 0; in.mem_total = meminfo_kb(buf, "MemTotal:") << 10; in.mem_avail = meminfo_kb(buf, "MemAvailable:") << 10; } }
    double full = -1; if (c.psi) psi_read(&in.psi_some10, &full);
    int pressed = g_psi.pressed;
    snprintf(b, n, "texture cache: limit %.0f MiB, images %.0f MiB in %d (working set %.0f MiB), MemAvailable %.0f of %.0f MiB (reserve %.0f, %s), PSI some avg10 %.1f %% / full %.1f %% (%s); made %llu images (%.0f MiB), evicted %llu (%.0f MiB)",
             g_img_lim / 1048576.0, in.img_bytes / 1048576.0, g_nlive, g_img_ws / 1048576.0, in.mem_avail / 1048576.0, in.mem_total / 1048576.0,
             vktl_reserve(in.mem_total, &c, pressed) / 1048576.0, c.mb > 0 ? "DM_VK_IMG_RESERVE_MB" : !c.psi ? "an eighth: no pressure term" : pressed ? "an eighth: under pressure" : "a 32nd: no pressure",
             in.psi_some10 < 0 ? 0 : in.psi_some10, full < 0 ? 0 : full, c.psi == 0 ? "pressure term off" : pressed ? "pressed" : "the RAM rule",
             (unsigned long long)g_img_made_n, g_img_made_b / 1048576.0, (unsigned long long)g_img_evict_n, g_img_evict_b / 1048576.0);
    pthread_mutex_unlock(&g_tmu);
}
static void img_limit_update(uint64_t cur_frame) {   // caller holds g_tmu
    vktl_cfg cfg = img_cfg();
    int env = VKA_ENV("DM_VK_IMG_LIMIT_MB", 0);
    g_img_pinned = env > 0;
    // DM_VK_IMG_UPDATE_MS=<ms> (live, default 0 = off): also measured again once that much time went by, whatever the frame count (60 frames at 9 fps are 6.6 s, in which a
    // scene that makes 170 MiB of images a second ran MemAvailable down before the limit and the GPU-written gate saw it)
    static uint64_t lim_ns; int ums = VKA_ENV("DM_VK_IMG_UPDATE_MS", 0); uint64_t tnow = ums > 0 ? now_ns() : 0;
    if (g_img_lim && cur_frame < g_lim_frame + (g_psi.pressed ? 15 : 60) && !(ums > 0 && tnow - lim_ns >= (uint64_t)ums * 1000000ull)) return;
    g_lim_frame = cur_frame; lim_ns = tnow;
    uint64_t imgs = g_img_bytes + vka_imem_zbytes();
    vktl_in in = {.img_bytes = imgs, .psi_some10 = -1};
    if (env <= 0) {
        int fd = open("/proc/meminfo", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { char buf[2048]; ssize_t n = read(fd, buf, sizeof buf - 1); close(fd);
                       if (n > 0) { buf[n] = 0; in.mem_total = meminfo_kb(buf, "MemTotal:") << 10; in.mem_avail = meminfo_kb(buf, "MemAvailable:") << 10; } }
        // Memory pressure (vktl_pressure_limit): /proc/pressure/memory, read before the limit so the reserve rule and the pressure term decide on the same state
        if (cfg.psi) psi_read(&in.psi_some10, NULL);
        uint32_t heap = V.local_type < V.memp.memoryTypeCount ? V.memp.memoryTypes[V.local_type].heapIndex : 0;
        if (heap < V.memp.memoryHeapCount) in.heap_size = V.memp.memoryHeaps[heap].size;
        static PFN_vkGetPhysicalDeviceMemoryProperties2 gmp2;
        if (V.mem_budget && !gmp2) gmp2 = (PFN_vkGetPhysicalDeviceMemoryProperties2)vk.vkGetInstanceProcAddr(V.inst, "vkGetPhysicalDeviceMemoryProperties2");
        if (V.mem_budget && gmp2 && heap < VK_MAX_MEMORY_HEAPS) {
            VkPhysicalDeviceMemoryBudgetPropertiesEXT bp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
            VkPhysicalDeviceMemoryProperties2 mp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, .pNext = &bp};
            gmp2(V.pd, &mp); in.heap_budget = bp.heapBudget[heap]; in.heap_usage = bp.heapUsage[heap];
        }
        in.ws_bytes = img_ws_bytes(cur_frame);
    }
    if (env > 0) g_psi.pressed = 0;   // (DM_VK_IMG_LIMIT_MB replaces the limit: pressure is not measured, so its state must not stay pressed: 15-frame updates, no margin)
    int was = g_psi.pressed, pressed = env <= 0 ? vktl_psi_update(&g_psi, &cfg, in.psi_some10, in.mem_total, in.mem_avail) : 0;
    uint64_t lim = env > 0 ? (uint64_t)env << 20 : vktl_limit(&in, &cfg, pressed), old = g_img_lim;
    // DM_VK_IMG_HOLD=1 (live, default 0 = off): while MemAvailable is under the reserve the limit does not rise above the last one (never under the working set). The
    // shortfall rule takes half of what MemAvailable lacks off the cache's own bytes, so a cache that grew by a scene's load grew its limit with it: Ocarina of Time at Lon Lon
    // Ranch made 1 GiB of images in 10 s, the limit went 988 -> 1418 MiB with images at 1675 and a working set of 716, 72 MiB was evicted, and lmkd ended the game
    if (env <= 0 && VKA_ENV("DM_VK_IMG_HOLD", 0) && old && in.mem_avail && in.mem_avail < vktl_reserve(in.mem_total, &cfg, pressed) && lim > old) {
        uint64_t held = old > in.ws_bytes ? old : in.ws_bytes;
        if (held < lim) lim = held;
    }
    // The profile's low-RAM ceiling (low_ram_img_cache_max_mb, vka_lowram.h): on top of the measured limit, which still acts below it; DM_VK_IMG_LIMIT_MB replaces both
    uint64_t measured = lim, ceil_mb = env <= 0 && DM_GAME_LOW_RAM_IMG_CACHE_MAX_MB && vka_low_ram() ? DM_GAME_LOW_RAM_IMG_CACHE_MAX_MB : 0;
    lim = vklr_ceiling(lim, ceil_mb << 20);
    // The state vktl_pressure_limit gives RAM back in, and so the one vktl_evictable may take a GPU-written image in: the policy's own shrink mark, not a literal. With the
    // pressure term off there is no such state, so the gate stays shut, as the build before this rule had it
    // DM_VK_IMG_GPU_AVAIL_MB (live, default 0 = off): MemAvailable under that many MiB opens the gate as well (vktl_gpu_gate)
    int ga = VKA_ENV("DM_VK_IMG_GPU_AVAIL_MB", 0), gate_was = g_psi_shrink;
    uint64_t gpu_avail = ga > 0 ? (uint64_t)ga << 20 : 0;
    g_psi_shrink = env <= 0 && vktl_gpu_gate(&cfg, pressed, in.psi_some10, in.mem_avail, gpu_avail);
    if (g_psi_shrink != gate_was) {
        static _Atomic int ngt;
        if (atomic_fetch_add(&ngt, 1) < 512) VLOG("image cache: GPU-written images %s (MemAvailable %.0f MiB, DM_VK_IMG_GPU_AVAIL_MB %d, PSI some avg10 %.1f %%, %llu GPU-written evicted so far)",
                                                 g_psi_shrink ? "may go after 120 unused frames" : "kept again", in.mem_avail / 1048576.0, ga, in.psi_some10 < 0 ? 0 : in.psi_some10, (unsigned long long)g_gpu_evicted);
    }
    if (pressed != was) {
        static _Atomic int np;
        if (atomic_fetch_add(&np, 1) < 32) VLOG("image cache: memory pressure %.1f %% (some avg10): %s, limit %llu MiB, images %.0f MiB (working set %.0f MiB, MemAvailable %.0f MiB, reserve %.0f MiB)", in.psi_some10 < 0 ? 0 : in.psi_some10,
                                                 pressed ? (in.psi_some10 >= cfg.shrink ? "shrinking" : "holding") : "eased, the RAM rule again", (unsigned long long)(lim >> 20), imgs / 1048576.0,
                                                 in.ws_bytes / 1048576.0, in.mem_avail / 1048576.0, vktl_reserve(in.mem_total, &cfg, pressed) / 1048576.0);
    }
    g_img_lim = lim; g_img_ws = in.ws_bytes;
    uint64_t d = lim > old ? lim - old : old - lim;
    static _Atomic int nl;
    if ((!old || d >= 512 * VKTL_MIB) && atomic_fetch_add(&nl, 1) < 16) {
        if (env > 0) VLOG("image cache limit %llu MiB (DM_VK_IMG_LIMIT_MB; images %.0f MiB)", (unsigned long long)(lim >> 20), imgs / 1048576.0);
        else if (lim < measured) VLOG("image cache limit %llu MiB: the profile's ceiling on a low-RAM device (low_ram_img_cache_max_mb; measured %llu MiB): images %.0f MiB, MemTotal %.0f MiB, MemAvailable %.0f MiB",
                                      (unsigned long long)(lim >> 20), (unsigned long long)(measured >> 20), imgs / 1048576.0, in.mem_total / 1048576.0, in.mem_avail / 1048576.0);
        else VLOG("image cache limit %llu MiB: images %.0f MiB, MemTotal %.0f MiB, MemAvailable %.0f MiB (reserve %.0f), image heap %.0f MiB, budget %.0f MiB, usage %.0f MiB%s",
                  (unsigned long long)(lim >> 20), imgs / 1048576.0, in.mem_total / 1048576.0, in.mem_avail / 1048576.0, vktl_reserve(in.mem_total, &cfg, pressed) / 1048576.0,
                  in.heap_size / 1048576.0, in.heap_budget / 1048576.0, in.heap_usage / 1048576.0, V.mem_budget ? "" : " (no VK_EXT_memory_budget)");
    }
    img_diag(&in, lim, imgs, &cfg, pressed);
}
typedef struct { vka_img *im; uint64_t last; int gpu; } prune_ent;
static int prune_cmp(const void *a, const void *b) { const prune_ent *x = a, *y = b; return vktl_order(x->gpu, x->last, y->gpu, y->last); }
// Age-out (DM_VK_IMG_AGE=<frames>, live, default 0 = off): at most every 60 frames, images unused for that many frames go whatever memory is left, so the
// cache does not carry the areas the player left until an area change pushes it over (Ocarina of Time on an Odin 2: ~800 MiB outside the working set at each area
// change, #438). Only images the prune could take and that can be uploaded again: never a GPU-written one (it would come back empty), a held one, a playing video's,
// one whose submission is not done, or a level child's parent
static void img_age_out(uint64_t cur_frame) {
    int age = VKA_ENV("DM_VK_IMG_AGE", 0); static uint64_t last; static prune_ent *c; static int ccap;
    if (age <= 0 || cur_frame - last < 60) return;
    last = cur_frame;
    if (!g_nlive) return;
    if (!c || ccap < g_nlive) {
        if (g_nlive > INT32_MAX - 256) return;
        int capacity = g_nlive + 256;
        prune_ent *grown = realloc(c, (size_t)capacity * sizeof *c);
        if (!grown) { VRED_ONCE("texture aging: cannot allocate eviction candidates"); return; }
        c = grown; ccap = capacity;
    }
    uint64_t done_fence = vka_done(); int video = dm_movie_playing(), nc = 0;
    for (int i = 0; i < g_nlive; i++) {
        vka_img *im = g_live[i];
        if (im->nkids || im->gpu_owned || !im->last_frame || cur_frame - im->last_frame < (uint64_t)age) continue;
        if (vktl_evictable(cur_frame, im->last_frame, im->holds, 0, im->is_video && video, im->last_fence && done_fence < im->last_fence, 0)) c[nc++] = (prune_ent){im, im->last_frame, 0};
    }
    if (!nc) return;
    uint64_t freed = 0;
    for (int k = 0; k < nc; k++) { uint64_t before = g_img_bytes + vka_imem_zbytes(); img_evict_locked(c[k].im); uint64_t after = g_img_bytes + vka_imem_zbytes(); freed += before > after ? before - after : 0; }
    g_img_evict_n += (uint64_t)nc; g_img_evict_b += freed;
    static _Atomic int n;
    if (atomic_fetch_add(&n, 1) < 128) VLOG("image cache age-out: evicted %d images unused for %d+ frames (%.1f MiB freed, %d live remaining, %.1f MiB; DM_VK_IMG_AGE)", nc, age, freed / 1048576.0, g_nlive, (g_img_bytes + vka_imem_zbytes()) / 1048576.0);
}
// DM_VK_PRUNE_BATCH_CHECK=1 (live, default 0; a debugging switch, it costs the per-image passes again): each prune made the batch way also finds, at each of its evictions, the
// texture IDs the per-image way would write (the registry pass of redirty_ids on the map as it is then, without writing them), and compares the two sets: a [RED] line with
// the first IDs that differ. Both sets come from the same evictions, so it compares the bookkeeping, not two runs that evicted other images
typedef struct { int *v; int n, cap, bad; } prune_ids;
static void prune_ids_add(prune_ids *l, int id) {
    if (l->bad) return;
    if (l->n == INT_MAX) { l->bad = 1; return; }   // (bounded by the registry's size; never reached)
    if (!vkpb_room(l->cap, l->n + 1)) { int *q = vkpb_grow(l->v, &l->cap, l->n + 1, sizeof *l->v); if (!q) { l->bad = 1; return; } l->v = q; }
    l->v[l->n++] = id;
}
static void prune_redirty(int id, void *ctx) { dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, TREG_GPU, id); if (ctx) prune_ids_add(ctx, id); }
static void prune_check_ref(vka_img *im, prune_ids *ref) {   // the IDs redirty_ids(im) would write now (caller holds g_tmu)
    for (int i = 0; i < g_ntreg; i++) {
        const treg_ent *te = treg_at(i); int id = treg_id(i);
        if (!te->t.serial || id >= TREG_GPU) continue;
        smap_ent *e = map_get(te->t.serial);
        if (e && e->im == im) prune_ids_add(ref, id);
    }
}
static void vka_tex_prune_locked(void) {
    uint64_t cur_frame = vka_frame();
    if (!cur_frame) return;
    park_expire(cur_frame);
    vktl_cfg cfg = img_cfg();
    img_limit_update(cur_frame);
    img_age_out(cur_frame);
    int pressed = g_psi.pressed;
    uint64_t limit_bytes = g_img_lim, total_bytes = g_img_bytes + vka_imem_zbytes();
    // DM_VK_PRUNE_MS=<ms> (0, the default: all at once): the most replay-thread time a frame gives to evictions. A prune takes the cache from its limit down a sixteenth,
    // about 900 images in Mario Kart World at a 2300 MiB limit, and that took 0.8-1.2 s in one frame on Turnip (Adreno 740; each race lap met one). With a budget the
    // evictions go on in the next frames (g_prune_more) until the target is reached; the cache is over its limit by what was made meanwhile
    static uint64_t prune_frame, prune_ns; static int g_prune_more;
    uint64_t budget_ns = (uint64_t)VKA_ENV("DM_VK_PRUNE_MS", 0) * 1000000ull, t_prune = 0;
    if (!budget_ns) g_prune_more = 0;
    if (!vktl_prune_due(total_bytes, limit_bytes, vktl_target(limit_bytes, g_img_ws, &cfg, pressed), g_prune_more)) { g_prune_more = 0; return; }
    if (g_prune_dry == cur_frame) return;   // (dry: this frame had nothing to evict; a miss after it finds nothing new)
    if (budget_ns) {
        if (prune_frame != cur_frame) { prune_frame = cur_frame; prune_ns = 0; }
        if (prune_ns >= budget_ns) return;
        t_prune = now_ns();
    }
    uint64_t t_pass = now_ns();   // (this prune call's time, for its log line: candidates, their order, the pass, the evictions and the texture IDs; with DM_VK_PRUNE_MS one frame's slice)
    static prune_ent *c; static int ccap; int nc = 0;
    if (!vkpb_room(ccap, g_nlive)) {   // (without memory, c and ccap as they were: only the first ccap live images are candidates this time; the old realloc lost c)
        prune_ent *q = vkpb_grow(c, &ccap, g_nlive, sizeof *c);
        if (q) c = q; else VRED_ONCE("image cache prune: no memory for %d candidates: only the first %d live images are candidates", g_nlive, ccap);
    }
    uint64_t done_fence = vka_done(); int video = dm_movie_playing();
    // A texture a shader reads only through the pool (a bindless handle from a record in a storage buffer: Ocarina of Time's lightmaps) is never bound by a draw,
    // so its last_frame does not move: evicting it rewrote its slot (redirty_ids), write_tex made it again at the next submission, and the cache evicted and
    // remade thousands of images a second (Turnip under 1 fps, a crash in Qualcomm's driver). An image a live pool slot names is in use: it stays, and a working
    // set over the limit is kept (logged below). Only with DM_VK_EAGER_TEX=1 (default 0): without it no image is made for a slot alone, so nothing to keep
    int pool_keep = VKA_ENV("DM_VK_EAGER_TEX", PVR_NO_POOL_FB), npool = 0;
    int pool_keep_frames = VKA_ENV("DM_VK_POOL_KEEP", 900);
    if (pool_keep)
        for (int id = 0; id < g_ntreg; id++) {
            const treg_ent *te = treg_at(id);
            if (!te->t.serial || (te->t.pool && te->pgen && !nvn_pool_registration_live(&te->t, te->pgen))) continue;   // (a finalized pool's slot has the null view: treg_dead)
            smap_ent *se = map_get(te->t.serial);
            if (se && se->im && se->im->pool_frame != cur_frame) { se->im->pool_frame = cur_frame; npool++; }
        }
    uint64_t gpu_kept = 0; int ngpu_kept = 0;
    // The shipped pressure policy (DM_VK_IMG_PSI=1) also keeps the working set out of the candidates: the target is never under it, but the array order is the LRU order and
    // a GPU-only image is protected for 120 frames, so the oldest candidate can be one the scene used 3 frames ago (and g_img_ws is up to 60 frames stale). With the pressure
    // term off (DM_VK_IMG_PSI=0) there is none of that: the cache is the build before this rule. A pinned limit replaces the rule, and this guard with it
    int pinned = g_img_pinned > 0;
    int supersede = VKA_ENV("DM_VK_IMG_SUPERSEDE", 0);
    for (int i = 0; i < g_nlive; i++) {
        vka_img *im = g_live[i];
        if (pool_keep && im->pool_frame == cur_frame) continue;
        // A pool-read image (lightmaps, Link's gear) has no draw that binds it: evicted after 9 frames unseen, its slot reads zeros until the next readback remakes it
        // (Ocarina 14.12.: 87 of 144 made again, gear white for seconds). Kept DM_VK_POOL_KEEP frames (default 900, 0 = off) past its last read unless memory is pressed
        if (im->pool_read && cur_frame - im->last_frame < (uint64_t)(g_psi_shrink && pool_keep_frames > 60 ? 60 : pool_keep_frames)) continue;   // pressed: 60 frames (p16: the gear went white under pressure)
        if (im->nkids) continue;   // (a level child's parent: its children see its image)
        if (vktl_skip_ws(&cfg, pinned, cur_frame, im->last_frame)) continue;
        int gpu = vktl_protect_gpu(im->gpu_owned, supersede, im->superseded, cur_frame, im->last_frame);   // (DM_VK_IMG_SUPERSEDE: a superseded one goes like an uploadable image)
        if (gpu && !gpu_redrawn(im)) { gpu_kept += im->bytes; ngpu_kept++; continue; }   // (its content is nowhere else: vktl_gpu_redrawn)
        if (vktl_evictable(cur_frame, im->last_frame, im->holds, gpu, im->is_video && video, im->last_fence && done_fence < im->last_fence, g_psi_shrink)) {
            if (nc < ccap) c[nc++] = (prune_ent){im, im->last_frame, gpu}; }
        else if (im->gpu_owned) { gpu_kept += im->bytes; ngpu_kept++; }
    }
    if (nc > 1) qsort(c, (size_t)nc, sizeof *c, prune_cmp);
    uint64_t target = vktl_target(limit_bytes, g_img_ws, &cfg, pressed), bytes_freed = 0; int pruned = 0;
    // An eviction is whole images, so one of them can cross what the target respects: refused when what would be left is under what the policy keeps. A zero-shared image
    // (im->bytes 0, its bytes the shared allocation's, counted once in total_bytes and released with the last image of its create info) is not predicted here: it is never
    // in the working set either (that exclusion ran above), and the working set is what this guard protects. The prerequisite is vktl_sub's: a lone image is the whole cache
    uint64_t last_age = 0;
    int cut = 0;
    // The evicted images' texture IDs are written again (redirty_ids), and finding them is a pass over the whole registry. One pass per evicted image (Mario Kart World: hundreds
    // of images a prune, a registry of tens of thousands of IDs) made each prune cost images x registry. DM_VK_PRUNE_BATCH=1 (default, live): one pass before the evictions
    // finds the IDs of every candidate, and those whose image went are written again after them (vka_prunebatch.h): the same IDs, at the same submission. 0: a pass per image.
    // Why the sets are the same, and the check that falls back to a pass per image when a map write other than an evicted image's own removal happens: vka_prunebatch.h.
    // All of it, from the registry pass to vkpb_finish, runs in this one hold of g_tmu, which the drain of g_tdirty (vka_tex_prepare) also takes
    static vkpb pb; static prune_ids chk_ref, chk_got;
    int want = VKA_ENV("DM_VK_PRUNE_BATCH", 1) != 0 && nc > 1 && total_bytes > target, batch = 0, nid = 0;
    if (want && vkpb_begin(&pb, nc)) {
        for (int k = 0; k < nc; k++) vkpb_cand(&pb, c[k].im);
        vkpb_seal(&pb, g_tex_writes);   // (the count before the pass; checked after it)
        for (int i = 0; i < g_ntreg && vkpb_ok(&pb); i++) {   // (the IDs redirty_ids visits: registered, below TREG_GPU)
            const treg_ent *te = treg_at(i); int id = treg_id(i);
            if (!te->t.serial || id >= TREG_GPU) continue;
            smap_ent *e = map_get(te->t.serial);
            if (e && e->im) vkpb_note(&pb, id, e->im);
        }
        batch = vkpb_ok(&pb) && pb.writes == g_tex_writes;
    }
    if (want && !batch)   // (a pass per image, as before; the first such prune is logged)
        VRED_ONCE("image cache prune: %s: this prune finds its texture IDs per image (DM_VK_PRUNE_BATCH)",
                  vkpb_ok(&pb) ? "the texture map or registry changed during the registry pass" : "no memory for the one registry pass");
    int check = batch && VKA_ENV("DM_VK_PRUNE_BATCH_CHECK", 0);
    if (check) { chk_ref.n = chk_got.n = 0; chk_ref.bad = chk_got.bad = 0; }
    for (int k = 0; k < nc && total_bytes > target; k++) {
        if (budget_ns && vktl_budget_spent(budget_ns, k, prune_ns + (now_ns() - t_prune))) { cut = 1; break; }
        if (vktl_guard_ws(&cfg, pinned, total_bytes, (uint64_t)c[k].im->bytes, g_img_ws)) continue;
        uint64_t before = g_img_bytes + vka_imem_zbytes();
        if (c[k].gpu) {   // (only under hard memory pressure or low MemAvailable, vktl_gpu_gate: the image comes back empty, so say so)
            g_gpu_evicted++;
            static _Atomic int ng;
            if (atomic_fetch_add(&ng, 1) < 8) VRED("image cache: GPU-written image serial %llu %ux%u format %#x evicted under memory pressure: it is made again empty when the game uses it",
                                                   (unsigned long long)c[k].im->serial, c[k].im->w, c[k].im->h, c[k].im->d.format);
        }
        if (supersede && c[k].im->superseded) g_sup_ev++;
        if (batch && vkpb_evict(&pb, c[k].im, g_tex_writes)) {   // (its texture IDs: vkpb_finish below)
            if (check) prune_check_ref(c[k].im, &chk_ref);
            map_del_im(c[k].im); vkpb_owned(&pb, g_tex_writes);   // (its own entries: the one map write the batch accounts for)
            img_let_go_locked(c[k].im);
        } else {
            if (batch && pb.closed && pb.why) {   // (not expected: vka_prunebatch.h shows the eviction makes no other map write; the per-image way from here, logged)
                static _Atomic int nr; if (atomic_fetch_add(&nr, 1) < 8)
                    VRED("image cache prune: %s before evicting serial %llu: it and the rest of this prune write their texture IDs per image (DM_VK_PRUNE_BATCH)",
                         pb.why == VKPB_MAP_WRITE ? "the texture map or registry changed other than by the evicted images' own entries" : pb.why == VKPB_NOT_CAND ? "an image that is not a candidate"
                                                                                                                                  : "no room left to note the eviction",
                         (unsigned long long)c[k].im->serial);
                pb.why = 0;
            }
            img_evict_locked(c[k].im);
        }
        uint64_t after = g_img_bytes + vka_imem_zbytes(), b = before > after ? before - after : 0;
        pruned++; bytes_freed += b; total_bytes = after; last_age = cur_frame - c[k].last;   // (skipped candidates break the array's order: not c[pruned - 1])
    }
    if (batch && !pb.closed && pb.writes != g_tex_writes) {   // (the last eviction's own drop wrote the map: the IDs are right, but say so)
        static _Atomic int nr; if (atomic_fetch_add(&nr, 1) < 8) VRED("image cache prune: the texture map or registry changed other than by the evicted images' own entries during the last eviction (DM_VK_PRUNE_BATCH)");
    }
    if (batch) nid = vkpb_finish(&pb, prune_redirty, check ? &chk_got : NULL);
    if (check) {
        static _Atomic int nl;
        int only_b = -1, only_p = -1, d = chk_ref.bad || chk_got.bad ? -1 : vkpb_set_diff(chk_got.v, chk_got.n, chk_ref.v, chk_ref.n, &only_b, &only_p);
        if (d < 0) VRED_ONCE("image cache prune: no memory for DM_VK_PRUNE_BATCH_CHECK's lists: not compared");
        else if (d) VRED("image cache prune: the one registry pass wrote other texture IDs than the per-image way for the same %d evictions: %d differ (first only in the pass: %d, first only per image: %d; DM_VK_PRUNE_BATCH_CHECK)",
                         pb.ngone, d, only_b, only_p);
        else if (atomic_fetch_add(&nl, 1) < 16) VLOG("image cache prune: the one registry pass wrote the same %d texture IDs as the per-image way for its %d evictions (DM_VK_PRUNE_BATCH_CHECK)", nid, pb.ngone);
    }
    double pass_ms = (now_ns() - t_pass) / 1e6;
    if (budget_ns) { prune_ns += now_ns() - t_prune; g_prune_more = cut; }
    g_img_evict_n += (uint64_t)pruned; g_img_evict_b += bytes_freed;
    if (pruned) {
        static _Atomic int n; static int was_cut;   // (a prune spread over frames is one line, its first)
        int quiet = was_cut; was_cut = cut;
        char how[96];
        if (batch) snprintf(how, sizeof how, "one registry pass, %d texture IDs written again%s", nid, pb.closed ? ", then a registry pass per image" : "");
        else snprintf(how, sizeof how, "a registry pass per image");
        if (!quiet && atomic_fetch_add(&n, 1) < 128)
            VLOG("image cache pruned: evicted %d images unused for %llu+ frames (%.1f MiB freed, %d live remaining, %.1f MiB, limit %.0f MiB) in %.1f ms (%s; DM_VK_PRUNE_BATCH)%s",
                 pruned, (unsigned long long)last_age, bytes_freed / 1048576.0, g_nlive, total_bytes / 1048576.0, limit_bytes / 1048576.0, pass_ms, how,
                 cut ? "; the frame's budget is spent, the rest in the next frames (DM_VK_PRUNE_MS)" : "");
    }
    if (total_bytes > limit_bytes && !cut) {   // what is left is in use: kept over the limit (logged when the excess first appears and each time it grows by 256 MiB)
        g_prune_dry = cur_frame;
        static uint64_t logged; static _Atomic int n;
        if (total_bytes >= logged + 256 * VKTL_MIB && atomic_fetch_add(&n, 1) < 8) {
            logged = total_bytes;
            VLOG("image cache over its limit: %.0f MiB of images, limit %.0f MiB; the rest was used in the last %d frames, is held, is named by a texture pool slot (%d images) or is GPU-written (%d images, %.0f MiB: its content cannot be uploaded again), so it stays",
                 total_bytes / 1048576.0, limit_bytes / 1048576.0, VKTL_KEEP_FRAMES, npool, ngpu_kept, gpu_kept / 1048576.0);
        }
    }
}

// ---------- Level children ----------
// On the Switch textures over the same pool memory are one storage. A texture whose storage is levels k.. of a live image's (nvn_tex_level_of: the same format and the same
// layout level by level) is a child of that image: par's VkImage seen from level k, not an image of its own. Mario Tennis Fever draws its far shadows through a 3584x3584 depth
// texture over level 1 of its 7168x7168 shadow map and samples the map: made an image of its own, the far shadows never reached the map (a tree's shadow half drawn).
// The parent is looked for where its level k would put it (nvn_tex_parent_off, k 1-4), among the live images of that storage address. Only a parent made first, of one layer and
// one sample, not sparse, soft, zero-shared, video or a child itself; it is not evicted while it has children and neither is remade (img_storage_upgrade). Caller holds g_tmu
static vka_img *level_child(const tex_t *t, const vka_fmt *f) {
    if (!t->mem || t->d.target != NVN_TEXTURE_TARGET_2D || !VKA_ENV("DM_VK_LEVEL_SHARE", 1)) return NULL;
    uint32_t cn = t->d.levels ? t->d.levels : 1;
    for (unsigned k = 1; k <= 4; k++) {
        uint64_t off = nvn_tex_parent_off(&t->d, k);
        if (!off || off > (uintptr_t)t->mem) continue;
        const uint8_t *pm = t->mem - off; int lk; unsigned kk = 0;
        for (vka_img *p = live_first(pm, &lk); p; p = live_next(p, pm, &lk)) {
            if (p->par || p->base || p->rs || p->soft || p->m.z || p->is_video || p->pdead || img_pool_dead(p) || p->f.vk != f->vk || p->layers != 1 || p->samples != 1 ||
                k + cn > p->levels || !nvn_tex_level_of(&p->d, &t->d, off, &kk) || kk != k) continue;
            vka_img *c = calloc(1, sizeof *c);
            if (!c) return NULL;
            c->serial = t->serial; c->mem = t->mem; c->d = t->d; c->L = t->L;
            c->img = p->img; c->f = p->f; c->usage = p->usage; c->aspect = p->aspect; c->cflags = p->cflags; c->nvf = p->nvf; memcpy(c->vf, p->vf, sizeof c->vf); c->fl = p->fl;
            c->w = p->w; c->h = p->h; c->depth = p->depth; c->layers = p->layers; c->levels = p->levels; c->samples = p->samples;
            c->refs = 1; c->inited = 1; c->gpu_owned = p->gpu_owned; c->mode = p->mode; c->pool = p->pool; c->pgen = p->pgen; c->pfin = p->pfin;
            c->par = p; c->lvk = k; p->refs++; p->nkids++;
            static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16)
                VLOG("texture serial %llu %ux%u format %#x (%u levels) over level %u of serial %llu's storage (%ux%u, %u levels): that level of its image, not an image of its own (DM_VK_LEVEL_SHARE=0: its own)",
                     (unsigned long long)t->serial, t->d.width, t->d.height, t->d.format, cn, k, (unsigned long long)p->serial, p->w, p->h, p->levels);
            return c;
        }
    }
    return NULL;
}

// M37 DM_VK_UPLOAD_BUDGET_MS=<ms> (live, default 0 = off): a frame's time for making sampled asset textures (image + first upload). Once a frame has spent it, a new
// texture first used by a sample (g_first_sampled) whose content comes from its storage (ST_FILL / ST_TRACK) and that is no render target, depth, storage image, video,
// linear, sparse or multisampled texture is not made in that frame: vka_tex_get answers NULL, the binding reads 0 (the null view, as a texture of a finalized pool), and
// the next binding or pool read asks again. The first texture of a frame always goes, so every one is made within a few frames. Why: Ocarina's world entry made
// 1,345-1,447 images (565-589 MB) in 3-4 frames, single frames 0.9-1.1 s (bcdec/T2-LADEHAENGER-OCARINA-2026-12-02.md, event A). Risk: textures pop in a few frames
// late after a scene change (dark or missing meanwhile). Logged every 2 s while it defers: deferred, made, the most a frame spent
static uint64_t g_bud_frame, g_bud_ns, g_bud_def, g_bud_made, g_bud_worst, g_bud_log;   // (under g_tmu)
static int budget_defer_locked(const tex_t *t, const vka_fmt *f, int mode, int *counted) {
    *counted = 0;
    int ms = VKA_ENV("DM_VK_UPLOAD_BUDGET_MS", 0);
    if (ms <= 0 || !g_first_sampled || (mode != ST_FILL && mode != ST_TRACK) || f->kind >= 3 || t->d.samples > 1 ||
        (t->d.flags & (NVN_TEXTURE_FLAGS_DISPLAY | NVN_TEXTURE_FLAGS_VIDEO_DECODE | NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_LINEAR |
                       NVN_TEXTURE_FLAGS_SPARSE | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET))) return 0;
    uint64_t fr = vka_frame(), now = now_ns();
    if (fr != g_bud_frame) { if (g_bud_ns > g_bud_worst) g_bud_worst = g_bud_ns; g_bud_frame = fr; g_bud_ns = 0; }
    if (g_bud_def && now - g_bud_log >= 2000000000ull) {
        VLOG("upload budget (DM_VK_UPLOAD_BUDGET_MS=%d): %llu texture uses deferred, %llu textures made under it, the most a frame spent %.1f ms (2 s)", ms,
             (unsigned long long)g_bud_def, (unsigned long long)g_bud_made, g_bud_worst / 1e6);
        g_bud_def = g_bud_made = g_bud_worst = 0;
    }
    if (now - g_bud_log >= 2000000000ull) g_bud_log = now;
    if (g_bud_ns >= (uint64_t)ms * 1000000ull) { g_bud_def++; return 1; }
    *counted = 1; g_bud_made++;
    return 0;
}
// DM_VK_ASYNC_BC (vka_dev.c "Async BC6H/BC7 first uploads"): a new BC6H/BC7 texture of at least DM_VK_ASYNC_BC_KB (live, default 256) whose content comes from its
// storage untracked (ST_FILL), only sampled (no render target, depth, storage image, video, linear, sparse, soft, zero-shared, level child, multisampled) and alone on
// its storage, is cleared grey (0.5, alpha 0) in the upload batch and filled through the async batch: the shim decodes it on its own thread, the frame does not wait.
// Any other upload into it, or its release, queues the batch first (abc_settle_locked: the shim then finishes the decode in that submit, as before)
static uint64_t g_abc_q, g_abc_qb, g_abc_prom, g_abc_forced, g_abc_binds, g_abc_settles, g_abc_log;   // (under g_tmu)
static int abc_fmt(VkFormat f) { return f == VK_FORMAT_BC6H_UFLOAT_BLOCK || f == VK_FORMAT_BC6H_SFLOAT_BLOCK || f == VK_FORMAT_BC7_UNORM_BLOCK || f == VK_FORMAT_BC7_SRGB_BLOCK; }
static int abc_want(const vka_img *im, const tex_t *t, int mode, uint32_t base, int soft) {
    if (mode != ST_FILL || base || soft || !g_first_sampled || !abc_fmt(im->f.vk) || im->f.kind >= 3 || im->samples > 1 || im->is_video || im->rs || im->par || im->m.z || im->vpool ||
        (t->d.flags & (NVN_TEXTURE_FLAGS_DISPLAY | NVN_TEXTURE_FLAGS_VIDEO_DECODE | NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_LINEAR |
                       NVN_TEXTURE_FLAGS_SPARSE | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) || im->bytes < (uint64_t)VKA_ENV("DM_VK_ASYNC_BC_KB", 256) * 1024 || !vka_abc_on()) return 0;
    int lk; for (vka_img *o = im->mem ? live_first(im->mem, &lk) : NULL; o; o = live_next(o, im->mem, &lk)) if (o != im) return 0;   // (alone on its storage)
    return 1;
}
static void abc_first_use(vka_img *im, const tex_t *t, VkCommandBuffer ucb) {
    VkCommandBuffer acb = vka_abc_begin();
    vka_scr_up = 1;   // (vka_abc_begin took this thread's scratch: the upload batch's until the copies below)
    vka_img_barrier(ucb, im->img, im->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    im->inited = 1; im->from_mem = 1; im->mode = ST_FILL;
    if (!acb) { upload_fill(im, t, ucb); rel_probe(t); g_st_up[ST_FILL]++; if ((ucb = vka_up_cur(ucb))) vka_barrier(ucb); return; }   // (no free batch: as img_first_use)
    // The shim made it an RGBA image (R8G8B8A8 for BC7, R16G16B16A16_SFLOAT for BC6H), which can be cleared
    VkClearColorValue grey = {.float32 = {0.5f, 0.5f, 0.5f, 0.0f}};
    VkImageSubresourceRange rg = {im->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    vk.vkCmdClearColorImage(ucb, im->img, VK_IMAGE_LAYOUT_GENERAL, &grey, 1, &rg);
    vka_barrier(ucb);
    vka_scr_up = 2;
    upload_fill(im, t, acb); rel_probe(t); g_st_up[ST_FILL]++;
    vka_abc_end(); vka_scr_up = 1;   // (back to the upload batch, as the caller left it)
    im->abc = 1; vka_abc_add(im); g_abc_q++; g_abc_qb += im->bytes;
}
static void abc_done(void **ims, int n, int forced) { for (int i = 0; i < n; i++) ((vka_img *)ims[i])->abc = 0; g_abc_prom += n; if (forced) g_abc_forced += n; }
static void abc_settle_locked(void) { g_abc_settles++; vka_abc_pump(1, abc_done); }
void vka_tex_abc_frame(void) {
    pthread_mutex_lock(&g_tmu);
    vka_abc_pump(!vka_abc_on(), abc_done);   // (switched off live: what is left goes now)
    uint64_t now = now_ns();
    if (g_abc_q + g_abc_prom && now - g_abc_log >= 2000000000ull) {
        g_abc_log = now;
        VLOG("async bc: queued %llu (%.1f MB), promoted %llu (%llu forced: DM_VK_ASYNC_BC_MS or settles %llu), placeholder binds %llu (2 s)", (unsigned long long)g_abc_q, g_abc_qb / 1e6,
             (unsigned long long)g_abc_prom, (unsigned long long)g_abc_forced, (unsigned long long)g_abc_settles, (unsigned long long)g_abc_binds);
        g_abc_q = g_abc_qb = g_abc_prom = g_abc_forced = g_abc_binds = g_abc_settles = 0;
    }
    pthread_mutex_unlock(&g_tmu);
}

static void hold_view_locked(vka_img *im, uint64_t fence) {
    im->refs++;
    im->holds++;
    if (im->last_fence < fence) im->last_fence = fence;
}
// A descriptor must take its hold in the same critical section that finds or makes the image. Finalize on the game
// thread can remove the serial as soon as g_tmu is released, even while the replay is still recording that draw.
static vka_img *tex_get(const tex_t *t, VkCommandBuffer cb, uint64_t view_fence) {
    if (!t || !t->serial || !vka_ok()) return NULL;
    pthread_mutex_lock(&g_tmu);
    smap_ent *e = map_get(t->serial);
    if (e) {
        vka_img *im = e->im;
        if (im) { im->last_frame = vka_frame(); touch_fence_locked(im); if (im->abc) g_abc_binds++; }
        uint64_t vep = im && !im->is_video && im->mem ? dm_codec_video_epoch() : 0;
        if (vep && im->vep != vep) {   // (checked again only after a video pool came or went: "Live images" above)
            uint32_t vs = 0; im->vep = vep;
            if (dm_codec_is_video_mem(im->mem, im->L.size, &vs)) {
                im->is_video = 1;
                im->d.flags |= NVN_TEXTURE_FLAGS_LINEAR;
                if (!im->d.stride) im->d.stride = vs ? vs : 7680;
                im->track = 1;
                im->gpu_owned = 0; im->gpu_lv = 0;
                for (int id = 0; id < g_ntreg; id++) {
                    treg_ent *te = treg_at(id);
                    if (te->t.serial == t->serial) {
                        te->t.d.flags |= NVN_TEXTURE_FLAGS_LINEAR;
                        if (!te->t.d.stride) te->t.d.stride = im->d.stride;
                    }
                }
                VLOG("texture serial %llu: late video pool detection, marked linear (stride %u)", (unsigned long long)im->serial, im->d.stride);
            }
        }
        if (im && view_fence) hold_view_locked(im, view_fence);
        pthread_mutex_unlock(&g_tmu);
        return im;
    }
    tex_t t_mod = *t;
    uint32_t vs = 0;
    if (dm_codec_is_video_mem(t->mem, t->L.size, &vs)) {
        t_mod.d.flags |= NVN_TEXTURE_FLAGS_LINEAR;
        if (!t_mod.d.stride) t_mod.d.stride = vs ? vs : 7680;
        t = &t_mod;
    }
    vka_fmt f; vka_img *im = NULL; int throttle = 0;
    if (vka_fmt_of(t->d.format, &f)) {
        // An image whose pool was finalized (img_pool_dead) holds that pool's content. One the GPU drew is taken over by a new texture of the same storage and shape (the GPU
        // draws it again, and a large depth buffer is not made twice), but not one whose content came from the storage: the new pool's storage is the new texture's content,
        // and its pages were never protected for that image, so its tracking would not see the CPU's writes there and it kept the old pool's texels (tiles of the scene
        // before; docs/reference/nvn-objects.md "An image of a finalized pool taken over with its old content")
        int lk; for (vka_img *o = t->mem ? live_first(t->mem, &lk) : NULL; o && !im; o = live_next(o, t->mem, &lk)) if (same_shape(o, t, &f, 1) && !(o->base && sparse_gpu(t, &f)) && (!img_pool_dead(o) || o->gpu_owned)) {
            im = o;
            if (park_del(im)) g_park_revived++;   // the parking reference becomes the new texture's reference
            else im->refs++;
            int revived = im->pdead;
            if (revived) {
                im->pdead = 0; im->track = (im->mode == ST_TRACK);
                im->serial = t->serial;
            }
            if (t->pool && (im->pool != t->pool || revived)) { uint64_t fin = nvn_pool_fin(), g = nvn_pool_live(t->pool, NULL, NULL); if (g) { im->pool = t->pool; im->pfin = fin; im->pgen = g; } } }
        if (!im) im = level_child(t, &f);   // (a texture over mip levels of a live image: that image)
        if (im && !im->par) big_share(im, t);   // (another texture object of the same storage and shape: DM_VK_BIGIMG_MB diagnostic)
        uint32_t vmin = 0, base = sparse_sampled(t, &f) ? sparse_base(t->pool, t->mem, &t->d, &t->L, &vmin) : 0;
        int mode = 0;
        int soft = 0, bud = 0;
        uint64_t t_new = 0;
        if (!im) {
            t_new = now_ns();
            vka_tex_prune_locked();
            int cw = cpuw_take(t->serial, 0);
            mode = first_mode(t, &f, cw);
            if (budget_defer_locked(t, &f, mode, &bud)) { if (cw) cpuw_take(t->serial, 1); pthread_mutex_unlock(&g_tmu); return NULL; }   // (M37: not made in this frame, its CPU-write mark kept; no entry, so the next use asks again)
            soft = !base && soft_want(t, &f, mode);
            if (mode == ST_TRACK || mode == ST_FILL) src_willneed(t, nvn_tex_level_offset(&t->d, soft ? soft_levels(d_levels_of(t)) : base));   // (read while the image is made)
            g_zwant = mode == ST_ZERO && !(t->d.flags & NVN_TEXTURE_FLAGS_IMAGE);   // (size: vkz_candidate)
            im = img_create(t, &f, soft ? soft_levels(d_levels_of(t)) : base);
            g_zwant = 0;
            if (im && soft) soft_note(im, t);   // (a soft texture: from level 1, "Soft textures" above)
        }
        if (im && !im->inited) {
            im->vmin = vmin;
            live_add(im);
            if (compressed(&im->f) && im->mem) {
                int lk_bc; for (vka_img *o = live_first(im->mem, &lk_bc); o; o = live_next(o, im->mem, &lk_bc))
                    if (o->gpu_owned && bc_alias_match(o, im)) bc_sync_queue_locked(o);
            }
            big_note(im, t);
            // Its first content through the upload batch when cb is the replay's (vka_dev.c "Upload batches"): staging that retires on the batch's own completion
            VkCommandBuffer ucb = !ds_here(im, cb) && cb && cb == vka_rp_cb() && vka_up_on() ? vka_up_begin() : VK_NULL_HANDLE;
            if (ucb && abc_want(im, t, mode, base, soft)) abc_first_use(im, t, ucb);   // DM_VK_ASYNC_BC: grey now, its content through the async batch
            else img_first_use(im, t, ucb ? ucb : cb, mode);
            if (ucb) { vka_up_point(vka_up_cur(ucb)); vka_up_end(); }   // (an upload of many pieces, upload_mt, checks the batch budget only here)
            throttle = ucb != VK_NULL_HANDLE;
        }
        if (t_new) { uint64_t dt = now_ns() - t_new; atomic_fetch_add_explicit(&g_new_ns, dt, memory_order_relaxed); atomic_fetch_add_explicit(&g_new_n, 1, memory_order_relaxed); if (bud) g_bud_ns += dt; }
    }
    if (im) { im->last_frame = vka_frame(); touch_fence_locked(im); }
    map_put(t->serial, im);
    if (im && view_fence) hold_view_locked(im, view_fence);
    pthread_mutex_unlock(&g_tmu);
    if (throttle) vka_up_throttle();
    return im;
}
// The depth fog's scene depth: an image keeps the serial of the texture it was made for, and that texture's entry can go while other textures over the same storage keep the
// image (Ocarina, M9 29.11.: by serial it was found in the first frames only, then the fog was off in every frame). Looked for among the live images, the serial guarding a reused address
vka_img *vka_tex_acquire_live(const vka_img *p, uint64_t serial) {
    vka_img *im = NULL; pthread_mutex_lock(&g_tmu);
    for (int i = 0; p && i < g_nlive; i++) if (g_live[i] == p) { if (p->serial == serial) im = g_live[i]; break; }
    if (!im) { smap_ent *e = map_get(serial); im = e ? e->im : NULL; }
    if (im) { im->refs++; im->holds++; im->last_frame = vka_frame(); touch_fence_locked(im); }
    pthread_mutex_unlock(&g_tmu); return im;
}
vka_img *vka_tex_get(const tex_t *t, VkCommandBuffer cb) { return tex_get(t, cb, 0); }
vka_img *vka_tex_acquire(uint64_t serial) {
    pthread_mutex_lock(&g_tmu); smap_ent *e = map_get(serial); vka_img *im = e ? e->im : NULL; if (im) { im->refs++; im->holds++; im->last_frame = vka_frame(); touch_fence_locked(im); } pthread_mutex_unlock(&g_tmu); return im;
}
// References to the live images (at most max), for the replayer's dumps; each dropped with vka_tex_drop. Returns how many were taken
int vka_tex_live_refs(vka_img **out, int max) {
    pthread_mutex_lock(&g_tmu); int n = 0;
    for (int i = 0; i < g_nlive && n < max; i++) { vka_img *im = g_live[i]; im->refs++; im->holds++; out[n++] = im; }
    pthread_mutex_unlock(&g_tmu); return n;
}
// (an image made by its holder, frame generation's outputs, starts with a reference and no hold: its last drop finds holds at 0)
void vka_tex_drop(vka_img *im) {
    if (!im) return;
    pthread_mutex_lock(&g_tmu);
    im_unhold_locked(im);
    unref_locked(im);
    pthread_mutex_unlock(&g_tmu);
}
vka_img *vka_tex_ref(vka_img *im) { if (im) { pthread_mutex_lock(&g_tmu); im->refs++; im->holds++; touch_fence_locked(im); pthread_mutex_unlock(&g_tmu); } return im; }
static int wb_cancel_locked(vka_img *im);   // (below, with the copy-back queue)
void vka_tex_drop_pool(const void *pool) {
    if (!pool) return;
    pthread_mutex_lock(&g_tmu);
    int ndrop = 0;
    uint64_t bytes_dropped = 0;
    // Each texture entry (serial → image) holds one reference, which mtl_tex_release gives back at the texture's Finalize; a finalized pool's textures may never be
    // finalized, so their entries go here with their references. The others are holders' (the replay, its descriptors, pending uploads and writebacks): they give them
    // back themselves, and the image goes with the last one. Setting refs to 1 here freed images those holders still dropped later, and their unref wrote into the freed
    // block, by then another allocation of the process (Orbitals on Android: the host's arrays and the game's objects corrupted, malloc_debug free_track: a write at +232)
    for (int i = 0; i < g_nlive; ) {
        vka_img *im = g_live[i];
        if (im->pool != pool) { i++; continue; }
        // Give back the references from the serial map, the copy-back and alias sync queues, and the parking list.
        int n = vksm_del_im(&g_smap, im);
        if (n) { g_tex_writes++; atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release); tex_epoch_bump(); }
        n += wb_cancel_locked(im) + bc_cancel_locked(im) + park_del(im);
        if (!n) { i++; continue; }
        ndrop++;
        int last = im->refs <= n;
        if (last) bytes_dropped += im->m.size;
        while (n-- > 0 && im->refs > 0) unref_locked(im);
        if (!last) i++;   // (the last reference took it out of g_live: index i holds the next one)
    }
    pthread_mutex_unlock(&g_tmu);
    if (ndrop) {
        VLOG("finalized pool %p: evicted %d images (%.1f MiB freed)", pool, ndrop, bytes_dropped / 1048576.0);
    }
}

static _Thread_local int t_view_strict;   // set by id_view's class reinterpretation: a format outside the image's list gives NULL (after it is learned) instead of the image's own format, whose class the shader does not read
VkImageView vka_view(vka_img *im, VkFormat fmt, VkImageViewType type, VkImageAspectFlags asp, uint32_t level, uint32_t nlevels, uint32_t layer, uint32_t nlayers, const VkComponentMapping *swz) {
    VkComponentMapping id = {0}; if (!swz) swz = &id;
    pthread_mutex_lock(&g_tmu);
    int listed = img_lists(im, fmt) || fmt == raw_unorm_twin(im->f.vk);
    if (!listed) {   // a format outside the image's format list (img_create): its own format instead; the pair is learned for the images made from now on (Learned view formats)
        int learned = 0;   // (only uncompressed colour formats of one texel size: vl_learn checks the pair)
        uint32_t lh = (fmt == VK_FORMAT_R32_UINT || fmt == VK_FORMAT_R32_SINT || fmt == VK_FORMAT_R32G32_UINT || fmt == VK_FORMAT_R32G32_SINT || fmt == VK_FORMAT_R32G32B32A32_UINT || fmt == VK_FORMAT_R32G32B32A32_SINT) ? 0 : 1;
        if (im->f.kind <= 2 && !compressed(&im->f)) { pthread_mutex_lock(&g_vlmu); learned = vl_learn(im->f.vk, fmt, 0, lh); pthread_mutex_unlock(&g_vlmu); }
        if (learned)
            VLOG("image VkFormat %d (NVN %#x, %ux%u) asked for a view as VkFormat %d, which its format list does not have: viewed in its own format; learned (images of this format and size made from now on, and in the next runs, take it)", im->f.vk, im->d.format, im->w, im->h, fmt);
        else { static struct { VkFormat a, b; } seen[32]; static int ns; int k = 0;
            while (k < ns && !(seen[k].a == im->f.vk && seen[k].b == fmt)) k++;
            if (k == ns && ns < 32) { seen[ns].a = im->f.vk; seen[ns++].b = fmt;
                VRED("image VkFormat %d (NVN %#x, %ux%u) asked for a view as VkFormat %d, which its format list does not have: viewed in its own format%s", im->f.vk, im->d.format, im->w, im->h, fmt,
                     VKA_ENV("DM_VK_VIEW_LEARN", 1) ? " (an image made before the pair was learned, or the table is full)" : " (DM_VK_VIEW_LEARN=0)"); } }
        if (t_view_strict) { pthread_mutex_unlock(&g_tmu); return VK_NULL_HANDLE; }
        fmt = im->f.vk;
    }
    // Moved to the front when found: an image shared by many textures (one storage, many views) has a long list, and the draws ask for the same few views again and again
    for (view_ent **pv = &VIEWS(im), *v; (v = *pv); pv = &v->next)
        if (v->f == fmt && v->t == type && v->asp == asp && v->l0 == level && v->nl == nlevels && v->a0 == layer && v->na == nlayers && !memcmp(&v->swz, swz, sizeof *swz)) {
            if (pv != &VIEWS(im)) { *pv = v->next; v->next = VIEWS(im); VIEWS(im) = v; }
            pthread_mutex_unlock(&g_tmu); return v->v; }
    // A view in a format without storage use (an sRGB twin, or the image's own format when its storage use comes through a listed format: EXTENDED_USAGE, img_create)
    // leaves storage out; a view in another format that has it (R32_UINT over RGB9E5, R11G11B10 or RGBA8, bound as a shader image) keeps it (vka_fmtlist.h vkfl_view_usage)
    _Static_assert(VKFL_USAGE_STORAGE == VK_IMAGE_USAGE_STORAGE_BIT && VKFL_FEAT_STORAGE_IMAGE == VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, "vka_fmtlist.h usage bits");
    VkImageViewUsageCreateInfo vu = {VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, .usage = vkfl_view_usage(im->usage, feats(fmt))};
    VkImageViewCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .pNext = vu.usage != im->usage ? &vu : NULL, .image = im->img, .viewType = type, .format = fmt, .components = *swz, .subresourceRange = {asp, level, nlevels, layer, nlayers}};
    VkImageView view = VK_NULL_HANDLE; VkResult r = vk.vkCreateImageView(V.dev, &ci, NULL, &view);
    if (r) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("image view of serial %llu format %d type %d levels %u+%u layers %u+%u: %d", (unsigned long long)im->serial, fmt, type, level, nlevels, layer, nlayers, r); }
    else { view_ent *v = malloc(sizeof *v); *v = (view_ent){VIEWS(im), view, fmt, type, asp, level, nlevels, layer, nlayers, *swz}; VIEWS(im) = v; }
    pthread_mutex_unlock(&g_tmu);
    return view;
}

// Guest storage → image: every level and layer deswizzled (block-linear) or copied by rows (LINEAR, pitch d.stride) into scratch memory, then one copy per piece
static void upload_(vka_img *im, const tex_t *t, VkCommandBuffer cb, uint64_t *nbytes);
// Large block-linear uploads deswizzled on several threads (DM_VK_UPLOAD_MT, live: helper threads, default 3, 0 = on the calling thread only): a texture's pieces (each level
// and layer) are cut into runs of block rows (nvn_deswizzle_rows, at least ~64 KB each) that the helpers and the calling thread take in turn; the copies are recorded after
// all of them, in the same order as before. Only uploads of at least DM_VK_UPLOAD_MT_MIN bytes (default 256 KB): the first uploads of a level's textures came in loading
// frames, 1-93 textures a frame, all deswizzled on the replay thread one after another
typedef struct { const nvn_texdesc *d; const uint8_t *src; uint8_t *dst; size_t pitch; uint32_t lv, ly, y0, y1; _Atomic int *bad; } up_part;   // bad: its piece's flag
// A part is claimed by compare-and-swap on next while next < n: a helper that wakes late, or comes back from the last batch, can only claim a part of the batch being set up
// once it is complete (p, then next = 0, then n; n = 0 between batches)
static struct { pthread_mutex_t mu; pthread_cond_t cv, done_cv; _Atomic(up_part *) p; _Atomic uint32_t n, next, done; _Atomic int fail; uint64_t gen; int nth; } UP = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER};
static pthread_mutex_t g_up_one = PTHREAD_MUTEX_INITIALIZER;   // one parallel upload at a time (another thread's upload runs on its own thread)
static void up_run(void) {   // take parts until none is left
    for (;;) {
        uint32_t i = atomic_load(&UP.next), n = atomic_load(&UP.n);
        if (i >= n) return;
        if (!atomic_compare_exchange_weak(&UP.next, &i, i + 1)) continue;
        up_part *q = &atomic_load(&UP.p)[i];
        if (nvn_deswizzle_rows(q->d, q->lv, q->ly, q->src, q->dst, q->pitch, q->y0, q->y1)) { atomic_store(&UP.fail, 1); atomic_store(q->bad, 1); }
        if (atomic_fetch_add(&UP.done, 1) + 1 == n) { pthread_mutex_lock(&UP.mu); pthread_cond_broadcast(&UP.done_cv); pthread_mutex_unlock(&UP.mu); }
    }
}
static void *up_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-upload"); vka_fp_host("vk-upload");
    uint64_t seen = 0;
    for (;;) {
        pthread_mutex_lock(&UP.mu); while (UP.gen == seen) pthread_cond_wait(&UP.cv, &UP.mu); seen = UP.gen; pthread_mutex_unlock(&UP.mu);
        up_run();
    }
    return NULL;
}
// 1 = done in parallel (fail: a piece could not be deswizzled); 0 = not here (the caller does it piece by piece)
static int up_parallel(up_part *p, uint32_t n, int *fail) {
    int want = VKA_ENV("DM_VK_UPLOAD_MT", 3); if (want <= 0 || n < 2) return 0;
    if (want > 6) want = 6;
    if (pthread_mutex_trylock(&g_up_one)) return 0;
    while (UP.nth < want) { pthread_t th; if (pthread_create(&th, NULL, up_main, NULL)) break; pthread_detach(th); UP.nth++; }
    if (!UP.nth) { pthread_mutex_unlock(&g_up_one); return 0; }
    pthread_mutex_lock(&UP.mu);
    atomic_store(&UP.fail, 0); atomic_store(&UP.done, 0); atomic_store(&UP.p, p); atomic_store(&UP.next, 0); atomic_store(&UP.n, n); UP.gen++;
    pthread_cond_broadcast(&UP.cv);
    pthread_mutex_unlock(&UP.mu);
    up_run();   // this thread takes parts too
    pthread_mutex_lock(&UP.mu); while (atomic_load(&UP.done) < n) pthread_cond_wait(&UP.done_cv, &UP.mu); atomic_store(&UP.n, 0); pthread_mutex_unlock(&UP.mu);
    *fail = atomic_load(&UP.fail);
    pthread_mutex_unlock(&g_up_one);
    return 1;
}
// The block-linear pieces of a texture of at least DM_VK_UPLOAD_MT_MIN bytes, deswizzled in parallel into their scratch spans and copied; 0 = not taken (the serial path does it)
static int upload_mt(vka_img *im, const tex_t *t, VkCommandBuffer cb, uint64_t *nbytes) {
    const nvn_texdesc *d = &t->d; const vka_fmt *f = &im->f;
    int is3d = d->target == NVN_TEXTURE_TARGET_3D;
    if (vka_nan_on() || im->is_video || (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) || f->kind >= 3) return 0;
    uint64_t total = 0; uint32_t npieces = im->levels * im->layers;
    for (uint32_t lv = 0; lv < im->levels; lv++) {
        uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1, z = is3d ? (im->depth >> lv ? im->depth >> lv : 1) : 1;
        total += (uint64_t)((w + f->bw - 1) / f->bw) * f->bpb * ((h + f->bh - 1) / f->bh) * z * im->layers;
    }
    int minb = VKA_ENV("DM_VK_UPLOAD_MT_MIN", 256 << 10);
    if (total < (uint64_t)(minb > 0 ? minb : 1) || npieces > 4096 || VKA_ENV("DM_VK_UPLOAD_MT", 3) <= 0) return 0;
    typedef struct { vka_span s; uint32_t lv, ly, w, h, z, bx, by; size_t pitch; _Atomic int bad; } piece_t;
    piece_t *pc = malloc(npieces * sizeof *pc); up_part *parts = NULL; uint32_t np = 0, cap = 0;
    if (!pc) return 0;
    uint32_t k = 0;
    for (uint32_t lv = 0; lv < im->levels; lv++) {
        uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1, z = is3d ? (im->depth >> lv ? im->depth >> lv : 1) : 1;
        uint32_t bx = (w + f->bw - 1) / f->bw, by = (h + f->bh - 1) / f->bh; size_t pitch = (size_t)bx * f->bpb, piece = pitch * by * z;
        int rows = nvn_deswizzle_block_rows(d, lv + im->base);   // (the texture's level: image level lv is texture level lv + base, a soft texture's)
        if (rows < 0 || (uint32_t)rows != by) { free(pc); free(parts); return 0; }   // (a shape the serial path reports)
        for (uint32_t ly = 0; ly < im->layers; ly++, k++) {
            piece_t *q = &pc[k]; *q = (piece_t){{0}, lv, ly, w, h, z, bx, by, pitch, 0};
            if (!vka_scratch(piece, copy_scratch_align(f), &q->s)) goto cut;   // (no scratch: as the serial path, the pieces before it are uploaded)
            // Runs of block rows of at least ~64 KB (all slices of a 3D level in each)
            uint32_t per = (uint32_t)((65536 + pitch * z - 1) / (pitch * z)); if (!per) per = 1;
            for (uint32_t y = 0; y < by; y += per) {
                if (np == cap) { cap = cap ? cap * 2 : 64; up_part *n2 = realloc(parts, cap * sizeof *parts); if (!n2) { free(pc); free(parts); return 0; } parts = n2; }
                parts[np++] = (up_part){d, t->mem, q->s.ptr, pitch, lv + im->base, ly, y, y + per < by ? y + per : by, &q->bad};
            }
        }
    }
cut:;
    int fail = 0;
    if (!up_parallel(parts, np, &fail)) { for (uint32_t i = 0; i < np; i++) if (nvn_deswizzle_rows(parts[i].d, parts[i].lv, parts[i].ly, parts[i].src, parts[i].dst, parts[i].pitch, parts[i].y0, parts[i].y1)) { fail = 1; *parts[i].bad = 1; } }
    free(parts);
    // A piece that could not be deswizzled ends the upload there, as on the serial path: the pieces before it are copied, it and those after it are not
    if (fail) VRED_ONCE("texture serial %llu format %#x target %d: no CPU deswizzle", (unsigned long long)t->serial, d->format, d->target);
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < k; i++) {
        piece_t *q = &pc[i];
        if (atomic_load(&q->bad)) break;
        VkBufferImageCopy c = {q->s.off, q->bx * f->bw, q->by * f->bh, {im->aspect, q->lv, q->ly, 1}, {0, 0, 0}, {q->w, q->h, q->z}};
        vk.vkCmdCopyBufferToImage(cb, q->s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        bytes += q->pitch * q->by * q->z;
    }
    free(pc);
    *nbytes = bytes;
    return 1;
}
static int img_own(vka_img *im, VkCommandBuffer cb);
static void abc_settle_locked(void);
static void upload(vka_img *im, const tex_t *t, VkCommandBuffer cb) {   // (callers hold g_tmu)
    if (im->abc && vka_scr_up != 2) abc_settle_locked();   // DM_VK_ASYNC_BC: its first content to the queue before this one
    if (!img_own(im, cb)) return;   // memory of its own before the upload
    uint64_t t0 = now_ns(), nb = 0; upload_(im, t, cb, &nb);
    atomic_fetch_add_explicit(&g_up_ns, now_ns() - t0, memory_order_relaxed); atomic_fetch_add_explicit(&g_up_bytes, nb, memory_order_relaxed);
}
static void upload_(vka_img *im, const tex_t *t, VkCommandBuffer cb, uint64_t *nbytes) {
    if (!im->vpool && upload_mt(im, t, cb, nbytes)) return;   // (a sparse pool's storage is read through its page table below, never at its address)
    const nvn_texdesc *d = &t->d; const vka_fmt *f = &im->f;
    int linear = im->is_video || (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)), is3d = d->target == NVN_TEXTURE_TARGET_3D;
    if (f->kind >= 3) { VRED_ONCE("depth / stencil textures are not uploaded from guest memory yet (format %#x)", d->format); return; }
    if (linear && (im->levels > 1 || im->layers > 1 || is3d)) { VRED_ONCE("linear texture with levels or layers (format %#x %ux%u): only level 0 uploaded", d->format, d->width, d->height); }
    uint64_t bytes = 0;
    // A sparse pool's texture: gathered from its page table by bands, unmapped ones as zero texels (until 2026-11-03 a copy of its whole range was made first)
    if (im->vpool) { if (!im->vbind) upload_sparse_parts(im, cb, 0, 0, 1, 0); return; }   // (a GPU-written one's content is the GPU's: sparse_bind)
    uint8_t *part = NULL; const uint8_t *src = t->mem;
    for (uint32_t lv = 0; lv < (linear ? 1 : im->levels); lv++) {
        uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1, z = is3d ? (im->depth >> lv ? im->depth >> lv : 1) : 1;
        uint32_t bx = (w + f->bw - 1) / f->bw, by = (h + f->bh - 1) / f->bh;
        size_t pitch = (size_t)bx * f->bpb, piece = pitch * by * z;
        for (uint32_t ly = 0; ly < (linear ? 1 : im->layers); ly++) {
            vka_span s; if (!vka_scratch(piece, copy_scratch_align(f), &s)) { free(part); return; }
            if (linear) {
                size_t st = im->d.stride ? im->d.stride : nvn_tex_linear_stride(d, &im->L, pitch);
                if (st < pitch) { free(part); return; }
                for (uint32_t y = 0; y < by; y++) memcpy(s.ptr + y * pitch, src + y * st, pitch);
            }
            else if (nvn_deswizzle(d, lv + im->base, ly, src, s.ptr, pitch)) { VRED_ONCE("texture serial %llu format %#x target %d: no CPU deswizzle", (unsigned long long)t->serial, d->format, d->target); free(part); return; }   // (image level lv is texture level lv + base: a soft texture's; a sparse pool's go above)
            if (d->format >= 0x79 && d->format <= 0x94 && vka_nan_on()) {   // DM_VK_NANSCAN: all-zero blocks of ASTC textures (an all-zero ASTC block is an error block)
                uint64_t zb = 0, nb = piece / 16; for (uint64_t k = 0; k < nb; k++) if (!mem_any(s.ptr + 16 * k, 16)) zb++;
                const char *dm = VKA_ENV_STR("DM_VK_NANSCAN_DUMP"); static _Atomic int nd;   // <format>x<w>: level 0 of such textures written to DM_TEMP (diagnostic, at most 64)
                if (dm && lv == 0 && ly == 0 && (int)strtol(dm, NULL, 16) == d->format && (uint32_t)atoi(strchr(dm, 'x') ? strchr(dm, 'x') + 1 : "0") == im->w && atomic_fetch_add(&nd, 1) < 64) {
                    char fn[512]; snprintf(fn, sizeof fn, "%s/nan-%llu-%#x-%ux%u.blk", getenv("DM_TEMP") ? getenv("DM_TEMP") : "/data/local/tmp", (unsigned long long)t->serial, d->format, w, h);
                    FILE *fo = fopen(fn, "wb"); if (fo) { fwrite(s.ptr, 1, piece, fo); fclose(fo); VLOG("NaN scan: level 0 of serial %llu written to %s", (unsigned long long)t->serial, fn); }
                }
                static _Atomic int nz; if (zb && atomic_fetch_add(&nz, 1) < 64) VLOG("NaN scan: upload of serial %llu format %#x level %u layer %u: %llu of %llu blocks all zero (storage %p)", (unsigned long long)t->serial, d->format, lv, ly, (unsigned long long)zb, (unsigned long long)nb, (const void *)t->mem);
            }
            VkBufferImageCopy c = {s.off, bx * f->bw, by * f->bh, {im->aspect, lv, ly, 1}, {0, 0, 0}, {w, h, z}};
            vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
            bytes += piece;
            if (!(cb = vka_up_point(cb))) { free(part); *nbytes = bytes; return; }
        }
    }
    free(part);
    *nbytes = bytes;
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOG("texture serial %llu %ux%u format %#x: %llu bytes uploaded from guest memory", (unsigned long long)t->serial, im->w, im->h, d->format, (unsigned long long)bytes);
}

// The object each serial was initialized in (vka_texown.h): a Finalize of a copy of a texture object whose original lives on ends nothing
static nvn_hmap g_tex_own;   // serial -> the texture object nvnTextureInitialize ran on (g_tmu)
static int tex_obj_holds(uintptr_t obj, uint64_t serial) {   // read through the guest's mappings: the game may have freed and unmapped the object
    tex_t seen; dm_guest_read_mapped(&seen, obj, sizeof seen);
    return seen.magic == MAGIC('T', 'E', 'X', 0) && seen.serial == serial;
}
void mtl_tex_init(const tex_t *t) { if (!t || !t->serial) return; pthread_mutex_lock(&g_tmu); vto_own(&g_tex_own, t->serial, t); pthread_mutex_unlock(&g_tmu); }
int mtl_tex_release(tex_t *t) {
    pthread_mutex_lock(&g_tmu);
    if (!vto_release(&g_tex_own, t->serial, t, tex_obj_holds)) {
        static _Atomic uint64_t n; uint64_t k = atomic_fetch_add(&n, 1) + 1;
        if (k <= 4 || !(k & (k - 1))) VLOG("texture serial %llu: Finalize of a copy of its texture object, the original still holds it: its image stays (%llu so far)", (unsigned long long)t->serial, (unsigned long long)k);
        pthread_mutex_unlock(&g_tmu); return 0;
    }
    smap_ent *e = map_get(t->serial); vka_img *im = e ? e->im : NULL;
    if (e) map_del(t->serial);
    cpuw_take(t->serial, 0);
    if (im) { g_park_ok = 1; unref_locked(im); g_park_ok = 0; }   // (DM_VK_IMG_PARK: the image may wait for a texture object of the same storage and shape)
    pthread_mutex_unlock(&g_tmu);
    return 1;
}
// Textures the GPU wrote in this submission whose content is copied back into their storage. Metal makes a linear texture on the pool buffer, so what the GPU renders there
// is in guest memory for the CPU to read (agl reads small linear render targets back on the CPU, such as a 1x1 R16F one in Donkey Kong Bananza's level); here the image is
// copied back into the storage. On the Switch every texture is memory the CPU can map, block-linear ones too: Xenoblade Chronicles X: Definitive Edition's engine measures
// the scene's brightness into 1x1 block-linear render targets (written by compute stores, flags IMAGE | COMPRESSIBLE) and reads them on the CPU to set the exposure, which
// read zeros (a dark scene: the highest exposure, the picture blown out to white). The render-written mips below (tiled_wb_kind) take neither stores nor those flags, and
// are on only for a profile with tiled_wb; a block-linear texture whose one level fits one GOB (64 bytes by 8 rows) is copied back after any GPU write as a linear one is, which costs as little
// (img_wb_gob). DM_VK_TILED_WB=0 (live) leaves those out too: read when a write queues the copy-back, whose kind (im->wb_gob) the copy then keeps, so a switch
// while one is queued never sends a block-linear texture through the linear copy
static vka_img **g_wb; static int g_nwb, g_wbcap;
// DM_VK_TILED_WB (live): 1 the render-written mips (tiled_wb_kind) and the one-GOB textures (img_wb_gob), 2 only the one-GOB ones, 0 neither. Unset: 1 with the profile's
// tiled_wb, else 2
#ifndef DM_GAME_TILED_WB
#define DM_GAME_TILED_WB 0   // (game.tsv tiled_wb)
#endif
static int tiled_wb_mode(void) { return VKA_ENV("DM_VK_TILED_WB", DM_GAME_TILED_WB ? 1 : 2); }
// A block-linear colour texture whose only level fits one GOB: its layout (nvn_deswizzle_geom: row bytes, block rows, the level's start, the tile height and depth), else 0.
// 2D, one layer, single-sample, plain texels whose size divides 16 bytes (each 16-byte piece of a GOB is contiguous in memory, in either GOB order: nvn_bl_offset).
// Not in a pool the CPU cannot access (CPU_NO_ACCESS): the CPU never reads it, so nothing is copied back (Ocarina of Time's 1x1 RGBA32F targets)
static int img_wb_linear(const vka_img *im) { return (im->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0; }
static int img_wb_gob(const vka_img *im, uint32_t *row_bytes, uint32_t *rows, uint64_t *base, unsigned *th, unsigned *td) {
    if (img_wb_linear(im) || im->d.target != NVN_TEXTURE_TARGET_2D || (im->d.levels ? im->d.levels : 1) != 1 || im->layers > 1) return 0;
    if (im->pool && (pool_flags(im->pool) & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS)) return 0;
    uint32_t slices, bpb;
    if (nvn_deswizzle_geom(&im->d, 0, 0, row_bytes, rows, &slices, base, th, td, &bpb) || slices != 1 || !bpb || 16 % bpb || bpb != im->f.bpb) return 0;
    return *row_bytes <= 64 && *rows <= 8;
}
// A texture whose GPU writes are copied back into its storage (vka_tex_writeback), single-sample colour of plain texels: 1 a linear one, 2 a block-linear one of one GOB
// (unless DM_VK_TILED_WB=0), else 0
static int img_wb_kind(const vka_img *im) {
    uint32_t rb, rows; uint64_t base; unsigned th, td;
    if (!im->mem || im->samples != 1 || im->f.kind >= 3 || im->f.bw != 1) return 0;
    if (img_wb_linear(im)) return 1;
    return tiled_wb_mode() != 0 && img_wb_gob(im, &rb, &rows, &base, &th, &td) ? 2 : 0;
}
// Render-written mips of storage-backed 2D block-linear textures, copied back into their storage (tiled_wb_record). Packing on the GPU keeps
// the pool bytes in queue order and makes them visible to guest CPU fence waiters.
static void wb_queue_locked(vka_img *im) {
    if (im->wb_pending) return;
    if (g_nwb == g_wbcap) {
        int cap = g_wbcap ? 2 * g_wbcap : 32;
        vka_img **queue = realloc(g_wb, (size_t)cap * sizeof *queue);
        if (!queue) return;
        g_wb = queue;
        g_wbcap = cap;
    }
    im->wb_pending = 1;
    im->refs++;
    g_wb[g_nwb++] = im;
}

static int wb_cancel_locked(vka_img *im) {   // the queue's reference, which vka_tex_drop_pool gives back (1, or 0 when none was queued)
    if (!im->wb_pending) return 0;
    int n = 0;
    for (int i = 0; i < g_nwb; i++) {
        if (g_wb[i] != im) continue;
        // Leave the other writes in recording order
        g_wb[i] = NULL;
        n = 1;
        break;
    }
    im->wb_pending = 0;
    im->tiled_wb_levels = 0;
    im->wb_gob = 0;
    return n;
}

static int tiled_wb_kind(const vka_img *im) {
    unsigned pf;
    int sparse;
    unsigned flags = im->d.flags;
    return im->track && im->mem && im->samples == 1 && im->layers == 1
        && im->d.target == NVN_TEXTURE_TARGET_2D && im->w == im->d.width && im->h == im->d.height
        && im->f.kind < 3 && im->f.bw == 1 && im->f.bh == 1
        && im->f.bpb && !(im->f.bpb & (im->f.bpb - 1))
        && !(flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET
                      | NVN_TEXTURE_FLAGS_SPARSE | NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_IMAGE))
        && im->pgen && nvn_pool_live(im->pool, &pf, &sparse) == im->pgen
        && !sparse && !(pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL));
}

// The profile's write-back target (game.tsv tiled_wb_target; vka_twbtgt.h): DM_VK_TILED_WB_TARGET (live) 0 off, 1 on (the default with the row); without the row nothing
// matches, nothing is read and nothing is logged. Logged at the first GPU write of a target-sized texture and on a change
#ifndef DM_GAME_TWB_TARGET_W
#define DM_GAME_TWB_TARGET_W 0
#define DM_GAME_TWB_TARGET_H 0
#define DM_GAME_TWB_TARGET_FORMAT 0
#define DM_GAME_TWB_TARGET_FLAGS 0
#endif
static vka_twb_tgt twb_tgt_row(void) {   // the Android catalog's profile macros are runtime values: no static initializer
    return (vka_twb_tgt){DM_GAME_TWB_TARGET_W, DM_GAME_TWB_TARGET_H, DM_GAME_TWB_TARGET_FORMAT, DM_GAME_TWB_TARGET_FLAGS};
}
static int twb_tgt_on(void) {
    static _Atomic int told = -1;
    const vka_twb_tgt t = twb_tgt_row();
    int m = VKA_ENV("DM_VK_TILED_WB_TARGET", t.w ? 1 : 0) > 0;
    if (atomic_load_explicit(&told, memory_order_relaxed) != m && atomic_exchange(&told, m) != m)
        VLOG("twb: thumbnail target write-back %s (%ux%u fmt %#x, texture flags %#x, untracked render targets in pools the CPU can read; the profile's tiled_wb_target, "
             "DM_VK_TILED_WB_TARGET=%d)", m ? "on" : "off", t.w, t.h, t.format, t.flags, m);
    return m;
}
// im is the profile's target and a render into its level color_level may be written back (also checked again when the write-back is recorded, with level 0). The size and
// format first: any other texture costs two compares, and a profile without the row one
static int twb_tgt_kind(const vka_img *im, int color_level) {
    const vka_twb_tgt t = twb_tgt_row();
    if (!t.w || im->w != t.w || im->h != t.h || (uint32_t)im->d.format != t.format) return 0;
    if (!vka_twb_tgt_shape(&t, twb_tgt_on(), im->w, im->h, (uint32_t)im->d.format, im->d.flags)) return 0;
    unsigned flags = im->d.flags, pf = 0;
    int sparse = 0, live = im->pgen && nvn_pool_live(im->pool, &pf, &sparse) == im->pgen;
    const vka_twb_tgt_in in = {V.push_desc != 0, color_level, im->par != NULL, im->track != 0, im->mem != NULL, im->samples, im->layers,
        im->d.target == NVN_TEXTURE_TARGET_2D, im->w == im->d.width && im->h == im->d.height,
        im->f.kind < 3 && im->f.bw == 1 && im->f.bh == 1 && im->f.bpb && !(im->f.bpb & (im->f.bpb - 1)),
        (flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0, (flags & NVN_TEXTURE_FLAGS_SPARSE) != 0,
        live, live && sparse, live && (pf & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS), live && (pf & NVN_MEMORY_POOL_FLAGS_VIRTUAL)};
    return vka_twb_tgt_hit(&in);
}

static VkPipeline g_tiled_wb_pipe;
static VkPipelineLayout g_tiled_wb_layout;
static int tiled_wb_pipeline(void) {
    static int attempted;
    if (attempted) return g_tiled_wb_pipe != VK_NULL_HANDLE;
    attempted = 1;
    VkDescriptorSetLayoutBinding bindings[2] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
    };
    VkDescriptorSetLayoutCreateInfo di = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,
        .bindingCount = 2, .pBindings = bindings};
    VkDescriptorSetLayout set;
    if (vk.vkCreateDescriptorSetLayout(V.dev, &di, NULL, &set)) return 0;
    VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 9 * sizeof(uint32_t)};
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &set, .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    VkResult rc = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_tiled_wb_layout);
    vk.vkDestroyDescriptorSetLayout(V.dev, set, NULL);
    if (rc) return 0;
    VkShaderModuleCreateInfo si = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof SPV_BLOCK_LINEAR, .pCode = SPV_BLOCK_LINEAR};
    VkShaderModule module;
    rc = vk.vkCreateShaderModule(V.dev, &si, NULL, &module);
    if (rc) {
        vk.vkDestroyPipelineLayout(V.dev, g_tiled_wb_layout, NULL);
        g_tiled_wb_layout = VK_NULL_HANDLE;
        return 0;
    }
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                  .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main"},
        .layout = g_tiled_wb_layout};
    rc = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_tiled_wb_pipe);
    vk.vkDestroyShaderModule(V.dev, module, NULL);
    if (rc) {
        g_tiled_wb_pipe = VK_NULL_HANDLE;
        vk.vkDestroyPipelineLayout(V.dev, g_tiled_wb_layout, NULL);
        g_tiled_wb_layout = VK_NULL_HANDLE;
    }
    return rc == VK_SUCCESS;
}

static int tiled_wb_record(VkCommandBuffer cb, vka_img *im, uint32_t levels) {
    int tgt = twb_tgt_kind(im, 0);   // the profile's target (any DM_VK_TILED_WB mode)
    if (!(tiled_wb_kind(im) || tgt) || !tiled_wb_pipeline()) return 0;
    VkDeviceSize align = V.props.limits.minStorageBufferOffsetAlignment;
    VkDeviceSize dst_off;
    VkBuffer dst;
    if (!vka_addr((uintptr_t)im->mem, im->L.size, &dst, &dst_off, NULL) || dst_off % 4) {
        static _Atomic unsigned misses;
        if (atomic_fetch_add(&misses, 1) < 8)
            VLOG("block-linear texture %ux%u format %#x: no placed storage at %p", im->w, im->h, im->d.format, im->mem);
        return 0;
    }
    VkDeviceSize dst_base = dst_off / align * align;
    VkDeviceSize dst_bytes = dst_off - dst_base + im->L.size;
    if (dst_bytes > V.props.limits.maxStorageBufferRange) return 0;

    VkBufferImageCopy copies[32];
    uint32_t geometry[32][9], count = 0;
    VkDeviceSize size = 0;
    for (uint32_t lv = 0; lv < im->levels && lv < 32; lv++) {
        if (!(levels & (UINT32_C(1) << lv))) continue;
        uint32_t row, rows, slices, bpb;
        uint64_t base;
        unsigned th, td;
        if (nvn_deswizzle_geom(&im->d, lv, 0, &row, &rows, &slices, &base, &th, &td, &bpb)
            || td || slices != 1 || bpb != im->f.bpb || base % 4) return 0;
        uint32_t gobs = nvn_tex_level_gobs(&im->d, lv);
        uint64_t bytes = (uint64_t)gobs * ((rows + (8u << th) - 1) >> (3 + th)) * (512u << th);
        if (!gobs || base + bytes > im->L.size
            || (bytes / 4 + 63) / 64 > V.props.limits.maxComputeWorkGroupCount[0]) return 0;
        uint32_t pitch = (row + 3) & ~3u;
        size = (size + 15) & ~(VkDeviceSize)15;
        copies[count] = (VkBufferImageCopy){size, pitch / bpb, 0,
            {VK_IMAGE_ASPECT_COLOR_BIT, lv, 0, 1}, {0, 0, 0}, {row / bpb, rows, 1}};
        uint32_t g[] = {size / 4, (dst_off - dst_base + base) / 4, row, pitch / 4, rows,
                        gobs, th, bytes / 4, (uint32_t)nvn_gob_order(&im->d)};
        memcpy(geometry[count++], g, sizeof g);
        size += (VkDeviceSize)pitch * rows;
    }
    vka_span staging;
    if (!count || size > V.props.limits.maxStorageBufferRange
        || !vka_scratch(size, align > 16 ? align : 16, &staging)) return 0;
    for (uint32_t i = 0; i < count; i++) copies[i].bufferOffset += staging.off;

    vka_barrier(cb);
    vk.vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, staging.buf, count, copies);
    VkMemoryBarrier barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                            0, 1, &barrier, 0, NULL, 0, NULL);
    VkDescriptorBufferInfo buffers[2] = {{staging.buf, staging.off, size}, {dst, dst_base, dst_bytes}};
    VkWriteDescriptorSet writes[2];
    for (uint32_t i = 0; i < 2; i++)
        writes[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = i,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffers[i]};
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_tiled_wb_pipe);
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_tiled_wb_layout, 0, 2, writes);
    for (uint32_t i = 0; i < count; i++) {
        vk.vkCmdPushConstants(cb, g_tiled_wb_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof geometry[i], geometry[i]);
        vk.vkCmdDispatch(cb, (geometry[i][7] + 63) / 64, 1, 1);
    }
    if (tgt) {   // the profile's target: its first write-back and every 256th logged
        static _Atomic unsigned total;
        unsigned t = atomic_fetch_add(&total, 1) + 1;
        if (t == 1 || !(t & 255))
            VLOG("twb target: %s write-back%s: serial %llu %ux%u fmt %#x texture flags %#x mips %#x, %llu bytes at %p, frame %llu", t == 1 ? "first" : "a", t == 1 ? "" : " (every 256th)",
                 (unsigned long long)im->serial, im->w, im->h, im->d.format, im->d.flags, levels, (unsigned long long)im->L.size, im->mem, (unsigned long long)vka_frame());
    }
    static _Atomic unsigned logs;
    unsigned n = atomic_fetch_add(&logs, 1);
    if (n < 16 || !(n & 255))
        VLOG("block-linear write-back #%u serial %llu %ux%u format %#x mips %#x at %p",
             n + 1, (unsigned long long)im->serial, im->w, im->h, im->d.format, levels, im->mem);
    return 1;
}

// A whole clear still leaves padding untouched. Only count the contiguous
// bytes it writes at the beginning of a plain block-linear 2D image.
static uint64_t cleared_bytes(const vka_img *im) {
    if (im->par || im->base || im->levels != 1 || im->layers != 1 || im->samples != 1 ||
        im->d.target != NVN_TEXTURE_TARGET_2D || im->w != im->d.width || im->h != im->d.height ||
        im->f.bw != 1 || im->f.bh != 1 || img_wb_linear(im) ||
        (im->d.flags & (NVN_TEXTURE_FLAGS_SPARSE | NVN_TEXTURE_FLAGS_COMPRESSIBLE))) return 0;
    uint32_t row, rows, slices, bpb;
    uint64_t base;
    unsigned th, td;
    if (nvn_deswizzle_geom(&im->d, 0, 0, &row, &rows, &slices, &base, &th, &td, &bpb) ||
        base || td || slices != 1 || bpb != im->f.bpb || rows != im->h || row != (uint64_t)im->w * bpb) return 0;
    uint64_t bytes = vktl_clear_bytes(row, rows, nvn_tex_level_gobs(&im->d, 0), th);
    return bytes <= im->L.size ? bytes : 0;
}

// Creation establishes no contents. Mark older writers only after recording
// a clear of every aspect. A later write to the original revokes the mark.
void vka_tex_cleared(vka_img *im, VkImageAspectFlags aspects, uint32_t level, uint32_t layer, uint32_t layers) {
    if (!VKA_ENV("DM_VK_IMG_SUPERSEDE", 0) || level || layer || layers != 1 || aspects != im->aspect) return;
    pthread_mutex_lock(&g_tmu);
    uint64_t bytes = im->mem && im->pool && !im->is_video ? cleared_bytes(im) : 0;
    if (bytes) {
        int sparse = 0, k;
        unsigned flags = 0;
        uint64_t gen = nvn_pool_live(im->pool, &flags, &sparse);
        if (gen && gen == im->pgen && !sparse && !(flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL)) {
            for (vka_img *o = live_first(im->mem, &k); o; o = live_next(o, im->mem, &k)) {
                if (o == im || o->pool != im->pool || o->is_video || !o->gpu_owned || o->superseded || o->par || o->holds ||
                    o->d.format != im->d.format || (o->d.width == im->d.width && o->d.height == im->d.height) ||
                    !vktl_covered(o->L.size, bytes, o->pgen, gen)) continue;
                o->superseded = 1;
                g_sup_n++;
            }
        }
    }
    pthread_mutex_unlock(&g_tmu);
}

void vka_img_written_at(vka_img *im, int color_level, const char *file, int line) { vka_img_written_lv_at(im, ~0u, color_level, file, line); }
void vka_img_written_lv_at(vka_img *im, uint32_t lv, int color_level, const char *file, int line) {
    if (!im) return;
    if (im->par) {   // a level child's write is its parent's (its level j is the parent's j + lvk)
        vka_img_written_lv_at(im->par, lv == ~0u || im->lvk >= 32 ? ~0u : lv << im->lvk, color_level >= 0 ? color_level + (int)im->lvk : -1, file, line);
        color_level = -1;   // the Vulkan subresource belongs to the parent
    }
    if (im->is_video) return;
    pthread_mutex_lock(&g_tmu);
    // A zero-shared image must have memory of its own before any write (vka_tex_own at the write's site): this one did not, so every image sharing its memory sees the write
    if (im->m.z) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("zero-shared image serial %llu %ux%u format %#x written at %s:%d without memory of its own (a write path without vka_tex_own): the images that share its memory see the write",
                                                                            (unsigned long long)im->serial, im->w, im->h, im->d.format, file, line); }
    if (!im->gpu_owned && im->m.size >= big_min()) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 64)   // large images: the first GPU write (DM_VK_BIGIMG_MB)
        VLOG("large image serial %llu %ux%u layers %u format %#x (%.1f MiB): first GPU write at frame %llu (%s:%d), sampled by %u draws before, %u other textures over its storage", (unsigned long long)im->serial,
             im->w, im->h, im->layers, im->d.format, im->m.size / 1048576.0, (unsigned long long)vka_frame(), file, line, im->nsamp, im->novl); }
    im->superseded = 0;
    im->gpu_owned = 1; im->gpu_lv |= lv;
    im->wb_fence = wbf_fence_after_write(im->wb_fence);   // the last copy-back no longer holds the image, queued again below or not (vka_wbfollow.h)
    { uint64_t f = vka_frame(); if (im->wr_frame != f) { im->wr_prev = im->wr_frame; im->wr_frame = f; } }   // (vka_draw.c pass_redrawn)
    im->wr_n++;   // (a discard before this write no longer holds: vka_draw.c "Tile memory")
    touch_fence_locked(im);
    bc_sync_queue_locked(im);
    const void *place = NULL; uint64_t place_len = 0;
    int wbk = img_wb_kind(im);
    if (wbk) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32)   // which GPU writes a copied-back texture takes (the copy-back covers the whole image)
        VLOG("%s texture serial %llu %ux%u format %#x pool flags %#x: GPU write at frame %llu (%s:%d)%s", wbk == 1 ? "linear" : "block-linear",
             (unsigned long long)im->serial, im->w, im->h, im->d.format, im->pool ? pool_flags(im->pool) : 0, (unsigned long long)vka_frame(), file, line, im->wb_pending ? ", a copy-back already queued" : ""); }
    if (wbk) {   // a whole-image copy-back of the kind found now (im->wb_gob), or below the render-written mips of a block-linear texture
        if (!im->wb_pending) { wb_queue_locked(im); if (im->wb_pending) im->wb_gob = wbk == 2; }
        if (wbk == 2) { place = im->mem; place_len = im->L.size > 512 ? im->L.size : 512; }
    }
    else if (color_level >= 0 && color_level < 32 && V.push_desc
             && ((tiled_wb_mode() == 1 && tiled_wb_kind(im))   // only for a profile with tiled_wb (Tears of the Kingdom's terrain tiles), or with DM_VK_TILED_WB=1
                 || twb_tgt_kind(im, color_level))) {                  // the profile's target (tiled_wb_target, DM_VK_TILED_WB_TARGET), whatever DM_VK_TILED_WB is
        wb_queue_locked(im);
        if (im->wb_pending) im->tiled_wb_levels |= UINT32_C(1) << color_level;
    }
    pthread_mutex_unlock(&g_tmu);
    // The copy-back writes the storage on the GPU, so it must be placed memory. A linear texture asks when it is made (hle_nvn.c nvnTextureInitialize); a small block-linear one
    // here, at its first GPU write: most are never written, and an ask can place 16 MiB or a whole pool. Without g_tmu: placing takes vka_mem.c's locks
    if (place) mtl_pool_need(place, place_len, "a block-linear texture's copy-back");
}
int vka_tex_writeback(VkCommandBuffer cb) {
    pthread_mutex_lock(&g_tmu);
    int any = 0;
    for (int i = 0; i < g_nwb; i++) {
        vka_img *im = g_wb[i];
        if (!im) continue;   // cancelled (wb_cancel_locked)
        im->wb_pending = 0;
        if (im->tiled_wb_levels) {   // block-linear mips: packed by tiled_wb_record
            if (tiled_wb_record(cb, im, im->tiled_wb_levels)) any = 0;   // its compute pass wrote guest storage: a later linear copy-back takes its own barrier
            else VRED_ONCE("block-linear texture serial %llu %ux%u format %#x: rendered mips %#x not written back into its storage: the CPU reads what it held",
                           (unsigned long long)im->serial, im->w, im->h, im->d.format, im->tiled_wb_levels);
            im->tiled_wb_levels = 0;
            im->wb_gob = 0;
            unref_locked(im);
            continue;
        }
        uint32_t bpb = im->f.bpb, h = im->h; size_t row = nvn_tex_linear_stride(&im->d, &im->L, (size_t)im->w * bpb);
        VkBuffer b; VkDeviceSize o;
        uint32_t trb, trows; uint64_t tbase; unsigned th, td;
        int gob = im->wb_gob; im->wb_gob = 0;   // the kind decided when the copy-back was queued, whatever DM_VK_TILED_WB says now
        if (gob || !img_wb_linear(im)) {   // block-linear, one GOB: each 16-byte piece of each block row to its place (nvn_bl_offset, the texture's GOB order). Never the linear copy
            if (!gob || !img_wb_gob(im, &trb, &trows, &tbase, &th, &td)) {
                VRED_ONCE("block-linear texture serial %llu %ux%u format %#x queued for a copy-back of no known kind: not copied, the CPU reads what its storage held", (unsigned long long)im->serial, im->w, im->h, im->d.format);
                unref_locked(im); continue; }
            const char *no = im->pgen && nvn_pool_live(im->pool, NULL, NULL) != im->pgen ? "its pool is gone" :
                             !vka_addr((uint64_t)(uintptr_t)im->mem, tbase + 512, &b, &o, NULL) ? "not in placed memory" : o % 16 ? "not aligned to 16 bytes" : NULL;
            if (no) {
                VRED_ONCE("block-linear texture serial %llu (format %#x, pool flags %#x) cannot be copied back into its storage (%s): the CPU reads what it held", (unsigned long long)im->serial, im->d.format,
                          im->pool ? pool_flags(im->pool) : 0, no); unref_locked(im); continue; }
            VkBufferImageCopy c[32]; uint32_t n = 0;
            for (uint32_t y = 0; y < trows && y < h; y++)
                for (uint32_t x = 0; x < trb && x < im->w * bpb; x += 16) {
                    uint32_t bytes = trb - x < 16 ? trb - x : 16; if (bytes > im->w * bpb - x) bytes = im->w * bpb - x;
                    c[n++] = (VkBufferImageCopy){o + tbase + nvn_bl_offset(x, y, 0, trb, trows, th, td, nvn_gob_order(&im->d)), 0, 0, {im->aspect, 0, 0, 1}, {(int32_t)(x / bpb), (int32_t)y, 0}, {bytes / bpb, 1, 1}};
                }
            if (!any) { vka_barrier(cb); any = 1; }
            vk.vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, b, n, c);
            im->wb_fence = vka_fence_use();
            static _Atomic int nt; if (atomic_fetch_add(&nt, 1) < 4) VLOG("block-linear texture serial %llu %ux%u format %#x: the GPU's content copied back into its storage (%u pieces)", (unsigned long long)im->serial, im->w, im->h, im->d.format, n);
            unref_locked(im);
            continue;
        }
        if ((im->pgen && nvn_pool_live(im->pool, NULL, NULL) != im->pgen) || row % bpb || row < (size_t)im->w * bpb || !vka_addr((uint64_t)(uintptr_t)im->mem, (uint64_t)row * (h - 1) + (uint64_t)im->w * bpb, &b, &o, NULL) || o % (bpb % 4 ? 4 * bpb : bpb)) {
            VRED_ONCE("linear texture serial %llu (format %#x, row %zu) cannot be copied back into its storage: the CPU reads what it held", (unsigned long long)im->serial, im->d.format, row); unref_locked(im); continue; }
        if (!any) { vka_barrier(cb); any = 1; }
        VkBufferImageCopy c = {o, (uint32_t)(row / bpb), h, {im->aspect, 0, 0, 1}, {0, 0, 0}, {im->w, h, 1}};
        vk.vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &c);
        uint64_t wb_bytes = (uint64_t)row * (h - 1) + (uint64_t)im->w * bpb;
        { uint64_t vka_sub_n(void); nvn_dirty_wb_gpuwrite(im->mem, (size_t)wb_bytes, vka_sub_n(), 0xC0B4000000000000ull | im->serial); }   // DM_NVN_WB=2/3: a copy-back (tag C0B4, its serial)
        vka_sync_diag_wb(wb_bytes);
        im->wb_fence = vka_fence_use();   // (the submission this copy is recorded in, as vka_img_written's last_fence: vka_wbfollow.h)
        { static int wbl_last = -1, wbl_n = 0; int wbl = VKA_ENV("DM_VK_WB_LOG", 0);
          if (wbl != wbl_last) { wbl_last = wbl; wbl_n = 0; }
          if (wbl > 0 && wbl_n < 32) { wbl_n++;
              VLOG("tex_wb: frame %llu serial %llu %ux%u nvn=%#x vk=%d bytes=%llu mem=%p",
                   (unsigned long long)vka_frame(), (unsigned long long)im->serial, im->w, h, im->d.format, im->f.vk, (unsigned long long)wb_bytes, (const void *)im->mem); } }
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOG("linear texture serial %llu %ux%u format %#x: the GPU's content copied back into its storage", (unsigned long long)im->serial, im->w, h, im->d.format);
        unref_locked(im);
    }
    g_nwb = 0;
    pthread_mutex_unlock(&g_tmu);
    return any;
}
int mtl_tex_gpu_owned(uint64_t serial) {   // hle_nvn.c nvn_ft_poll: the GPU has written the image (render target, copy or clear destination)
    pthread_mutex_lock(&g_tmu); smap_ent *e = map_get(serial); int r = e && e->im && (e->im->gpu_owned || (e->im->par && e->im->par->gpu_owned)); pthread_mutex_unlock(&g_tmu); return r;
}
unsigned mtl_cpu_tex_count(void) {   // live images whose content follows their storage
    pthread_mutex_lock(&g_tmu); unsigned n = 0; for (int i = 0; i < g_nlive; i++) n += g_live[i]->track && !g_live[i]->gpu_owned; pthread_mutex_unlock(&g_tmu); return n;
}
void mtl_pkg_stats(uint64_t *uploads, uint64_t *reuploads) { if (uploads) *uploads = g_st_up[ST_TRACK] + g_st_up[ST_FILL] + g_st_up[ST_SPARSE]; if (reuploads) *reuploads = g_reup; }
// The CPU wrote the texture's storage: uploaded at its first use, or again at the next submission unless the GPU has written it since (then the GPU's content wins)
static uint64_t *g_redo; static int g_nredo, g_redocap;
static void redo_add_locked(vka_img *im) {   // (g_tmu held) its guest storage holds a write the next prepare must read again
    if (im && im->par) im = im->par;   // (a level child's storage is its parent's: the parent is uploaded)
    if (!im || im->gpu_owned || im->cpu_dirty) return;
    im->cpu_dirty = 1;
    if (g_nredo == g_redocap) { g_redocap = g_redocap ? g_redocap * 2 : 64; g_redo = realloc(g_redo, (size_t)g_redocap * sizeof *g_redo); }
    g_redo[g_nredo++] = im->serial;
}
void mtl_tex_cpu_written(const tex_t *t) {
    pthread_mutex_lock(&g_tmu);
    smap_ent *e = map_get(t->serial);
    if (!e) cpuw_take(t->serial, 1);
    else redo_add_locked(e->im);
    pthread_mutex_unlock(&g_tmu);
}

typedef struct {
    vka_img *im;
    uint32_t level, layer;
    int32_t x, y, z;
    uint32_t w, h;
    uint8_t *data;
    size_t size;
    int copied;   // the drain recorded its copy (two copies over the same texels need a barrier between them)
} tex_region_write_t;
// Whether a region copy already recorded in this prepare writes texels this one also writes: the copies must then be separated by a barrier, since a write-after-write hazard
// between two transfer commands has no order of its own (a tile baked twice in one frame must keep the game's order)
static int reg_write_overlap(const tex_region_write_t *a, const tex_region_write_t *b) {
    if (!a->copied || a->im != b->im || a->level != b->level || a->layer != b->layer || a->z != b->z) return 0;
    return a->x < b->x + (int32_t)b->w && b->x < a->x + (int32_t)a->w && a->y < b->y + (int32_t)b->h && b->y < a->y + (int32_t)a->h;
}
static tex_region_write_t *g_reg_writes;
static int g_nreg_writes, g_reg_writes_cap;

void mtl_tex_write_region(const tex_t *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, const uint8_t *src, size_t row, size_t img) {
    if (!t || !r || !src) return;
    pthread_mutex_lock(&g_tmu);
    smap_ent *e = map_get(t->serial);
    vka_img *im = e ? e->im : NULL;
    if (!im) {
        cpuw_take(t->serial, 1);
        pthread_mutex_unlock(&g_tmu);
        return;
    }
    if (img_pool_dead(im)) {
        pthread_mutex_unlock(&g_tmu);
        return;
    }
    int volume = t->d.target == NVN_TEXTURE_TARGET_3D;
    if (volume && !im->gpu_owned) {   // a volume the CPU owns is uploaded again from its storage, as before
        redo_add_locked(im);
        pthread_mutex_unlock(&g_tmu);
        return;
    }
    // Explicit WriteTexels updates the named region even when earlier GPU draws filled
    // this image. Keep the other GPU-written texels and avoid a whole-storage re-upload.
    if (!im->gpu_owned) {
        if (im->track || im->mode == ST_TRACK) { im->track = 0; im->mode = ST_FILL; }
        im->wt = 1;
    }
    const vka_fmt *f = &im->f;
    int nz = r->depth ? r->depth : 1;
    // The raw guest bytes are only the image's texels when no conversion lies between them (depth/stencil, video, a mapped format: the whole-image upload handles those),
    // and only valid Vulkan usage inside the image: otherwise the storage holds the write and the next prepare reads all of it
    uint32_t lw = level < 32 && im->w >> level ? im->w >> level : 1, lh = level < 32 && im->h >> level ? im->h >> level : 1;
    // (an image from a finer texture level, a soft or sparse texture's: im->base, its levels are not the texture's; the whole re-upload maps them)
    if (f->kind >= 3 || im->m.z || im->is_video || im->base || level >= im->levels || level >= 32 || r->zoffset < 0 || nz < 0 || (volume && (im->par || layer0)) ||
        (uint64_t)layer0 + (unsigned)r->zoffset + (unsigned)nz > (volume ? (im->d.depth >> level ? im->d.depth >> level : 1) : im->layers) ||
        r->xoffset < 0 || r->yoffset < 0 || r->width <= 0 || r->height <= 0 ||
        (uint64_t)r->xoffset + (uint64_t)r->width > lw || (uint64_t)r->yoffset + (uint64_t)r->height > lh ||
        // Vulkan allows partial blocks only at the far edge of a mip.
        r->xoffset % f->bw || r->yoffset % f->bh ||
        (r->width % f->bw && (uint64_t)r->xoffset + r->width != lw) ||
        (r->height % f->bh && (uint64_t)r->yoffset + r->height != lh)) {
        if (im->gpu_owned) VRED_ONCE("WriteTexels: this GPU-written image cannot accept a region copy");
        else redo_add_locked(im);
        pthread_mutex_unlock(&g_tmu);
        return;
    }
    uint32_t bx = (r->width + f->bw - 1) / f->bw;
    uint32_t by = (r->height + f->bh - 1) / f->bh;
    size_t row_bytes = (size_t)bx * f->bpb;
    size_t slice_bytes = row_bytes * by;
    size_t src_row = row ? row : row_bytes;
    size_t src_img = img ? img : src_row * by;
    if (!slice_bytes) {
        pthread_mutex_unlock(&g_tmu);
        return;
    }
    for (int z = 0; z < nz; z++) {
        uint8_t *data = malloc(slice_bytes);
        if (!data) {
            // the storage holds the write; the next prepare re-reads all of it. Slices queued before this one stay queued: they are copied first and the re-upload follows
            // in the same order, so the image ends with the storage's content either way
            redo_add_locked(im);
            break;
        }
        for (uint32_t y = 0; y < by; y++) {
            memcpy(data + (size_t)y * row_bytes,
                   src + (size_t)z * src_img + (size_t)y * src_row,
                   row_bytes);
        }
        if (g_nreg_writes == g_reg_writes_cap) {
            g_reg_writes_cap = g_reg_writes_cap ? g_reg_writes_cap * 2 : 32;
            g_reg_writes = realloc(g_reg_writes, (size_t)g_reg_writes_cap * sizeof *g_reg_writes);
        }
        g_reg_writes[g_nreg_writes++] = (tex_region_write_t){
            .im = im,
            .level = level,
            .layer = volume ? 0 : layer0 + (unsigned)(r->zoffset + z),
            .x = r->xoffset,
            .y = r->yoffset,
            .z = volume ? r->zoffset + z : 0,
            .w = (uint32_t)r->width,
            .h = (uint32_t)r->height,
            .data = data,
            .size = slice_bytes,
        };
        im->refs++;
    }
    pthread_mutex_unlock(&g_tmu);
}

// ---------- Descriptor tables ----------
// One update-after-bind set: binding 0 the texture pool (sampled images, up to 2^20), 1 the sampler pool (up to 4096), 2 images (storage). A registration writes its slot at the next
// submission. Nothing draws yet, so no command buffer holds the set while it is written
static samp_par *g_sreg; static int g_nsreg;
static int *g_sdirty; static int g_nsd, g_sdcap;
static uint8_t *g_sdflag;
static VkDescriptorSetLayout g_dsl; static VkDescriptorPool g_dpool; static VkDescriptorSet g_set;
static uint32_t g_ntex_slots, g_nsamp_slots, g_nimg_slots;
typedef struct { samp_par p; VkSampler s[3]; int amax; } samp_ent; static samp_ent *g_samp; static int g_nsamp;
static VkSampler (*g_sres)[3]; static int g_nsres;   // the sampler of each registered ID, found once per registration (sampler_of searches every distinct sampler)
static VkImageView g_null_view;

// ---------- Pool-read prewarm list (DM_VK_POOL_PREWARM) ----------
// DM_VK_POOL_PREWARM (live, default 1; 0 off): a texture whose image a pool read made (PFB_WANT below) is kept in $DM_TEMP/tex_poolreads.keys (at most PPW_MAX keys, the
// least recently used go first); in the next run write_tex makes such a texture's image at its slot's first write, as DM_VK_EAGER_TEX would for every texture, instead of
// the null view (matte dark or light patches) until the GPU reports the read after each full reload. Like the pipeline prewarm list (vka_pso.c pw_*), only the keys.
// The key is the texture's shape (target, format, size, levels) and its storage's first PPW_HEAD bytes, not its address: the guest block sits at a fixed base
// (plat_android.c plat_mem_reserve), but where the game's allocator puts a texture in it follows the load order of its streaming threads, while the bytes come from its files.
// No key: storage still all zeros there (not loaded yet, or written only by the GPU) and a sparse pool's (read through its page table)
enum { PPW_MAX = 512, PPW_HEAD = 256 };
static uint64_t g_ppw[PPW_MAX], g_ppw_made; static int g_nppw, g_ppw_loaded, g_ppw_dirty; static char g_ppw_path[1024];   // (under g_ppwmu) oldest first
static pthread_mutex_t g_ppwmu = PTHREAD_MUTEX_INITIALIZER;   // a leaf lock (taken under g_tmu or alone)
static uint64_t ppw_key(const tex_t *t) {   // caller holds nvn_pool_use; 0 = no key
    if (!t->mem || (t->pool && pool_sparse(t->pool))) return 0;
    uint8_t b[PPW_HEAD]; size_t n = t->L.size < PPW_HEAD ? (size_t)t->L.size : PPW_HEAD; uint8_t any = 0;
    dm_guest_read_mapped(b, (uintptr_t)t->mem, n);
    for (size_t i = 0; i < n; i++) any |= b[i];
    if (!any) return 0;
    uint32_t s[6] = {(uint32_t)t->d.target, (uint32_t)t->d.format, t->d.width, t->d.height, t->d.depth, t->d.levels};
    uint64_t h = mem_hash((const uint8_t *)s, sizeof s) ^ mem_hash(b, n) * 31;
    return h ? h : 1;
}
static void ppw_load(void) {   // caller holds g_ppwmu
    if (g_ppw_loaded) return; g_ppw_loaded = 1;
    const char *t = getenv("DM_TEMP"); if (!t || !*t) return;
    snprintf(g_ppw_path, sizeof g_ppw_path, "%s/tex_poolreads.keys", t);
    FILE *f = fopen(g_ppw_path, "re"); if (!f) return;
    char ln[64]; unsigned long long k;
    while (g_nppw < PPW_MAX && fgets(ln, sizeof ln, f)) if (sscanf(ln, "%llx", &k) == 1 && k) g_ppw[g_nppw++] = k;
    fclose(f);
    VLOG("pool prewarm: %d textures read through the pool in earlier runs (%s): their images are made at their slots' first write (DM_VK_POOL_PREWARM=0 off)", g_nppw, g_ppw_path);
}
static void ppw_save(void) {   // caller holds g_ppwmu; written whole through a temporary file (as vl_save)
    if (!g_ppw_dirty || !g_ppw_path[0]) return; g_ppw_dirty = 0;
    char tmp[1100]; snprintf(tmp, sizeof tmp, "%s.%d.tmp", g_ppw_path, (int)getpid());
    FILE *f = fopen(tmp, "we"); if (!f) { VRED("pool prewarm: cannot write %s (errno %d)", tmp, errno); return; }
    for (int i = 0; i < g_nppw; i++) fprintf(f, "%016llx\n", (unsigned long long)g_ppw[i]);
    int bad = fflush(f) != 0 || ferror(f); bad |= fclose(f) != 0;
    if (bad || rename(tmp, g_ppw_path)) { VRED("pool prewarm: cannot write %s (errno %d)", g_ppw_path, errno); unlink(tmp); }
}
static int ppw_any(void) { pthread_mutex_lock(&g_ppwmu); ppw_load(); int n = g_nppw; pthread_mutex_unlock(&g_ppwmu); return n; }
// 1 = key k is listed; a listed key (or, with add, a new one) becomes the newest, the oldest dropped when full. Caller holds g_ppwmu
static int ppw_touch(uint64_t k, int add) {
    ppw_load();
    int i = 0; while (i < g_nppw && g_ppw[i] != k) i++;
    int had = i < g_nppw;
    if (!had && !add) return 0;
    if (had && i == g_nppw - 1) return 1;
    if (!had && g_nppw == PPW_MAX) i = 0;   // (drop the oldest)
    if (had || g_nppw == PPW_MAX) { memmove(g_ppw + i, g_ppw + i + 1, (size_t)(g_nppw - i - 1) * sizeof *g_ppw); g_nppw--; }
    g_ppw[g_nppw++] = k; g_ppw_dirty = 1;
    return had;
}

// ---------- Texture pool reads (DM_VK_POOL_FB) ----------
// A shader whose texture handle the translator could not trace to a slot reads the pool (set 1 binding 0) at an ID the host never sees: agl / gsys lit materials read their
// lightmaps from handles in material records in a storage buffer. A pool slot names only an image already made (write_tex), and no draw binds those textures, so they were
// never made (Ocarina of Time's black walls in Link's house); making an image for every registered texture instead (DM_VK_EAGER_TEX=1) made 6,000 images, 3-4.5 GiB, and
// Android's low-memory killer closed the game (issue #97). Here the GPU reports the IDs it reads: every module made carries vka_spv_pool_fb's code (vka_shader.c hook), which
// sets bit id of a 2^20-bit bitmap (set VKA_POOL_FB_SET binding VKA_POOL_FB_BINDING, a set of its own) before each pool read. Each submission with a draw or dispatch that reads the pool ends with the
// bitmap's first ceil(registered IDs / 8) bytes copied into a host-visible ring slot and then, behind a barrier, the bitmap cleared (vka_tex_pfb_commit); the next vka_tex_prepare after that
// submission's fence takes the slot (pfb_consume_locked). An ID read whose slot holds the null view is written again at this submission with its image made (PFB_WANT:
// write_tex makes it, as a draw's first use would); an ID read whose slot names its image stamps that image used (last_frame, last_fence), so the image cache's LRU prune
// treats pool reads as uses. An image no longer read goes as any other; its slot gets the null view, and a later read makes it again (one frame of the null view). A
// texture first read through the pool reads 0 for the frame that reports it. Memory: the bitmap 128 KiB and the ring 8 x 128 KiB of host-visible memory, a byte per ID.
// The bitmap has a set of its own, bound with the pool's set in one call: in the pool's set (as binding 3 after its 2^20 sampled images, 2^12 samplers and 2^16 storage
// images) Qualcomm's driver never wrote it (0x8034a02c: no bit in 3,602 readbacks; the probe pfbbisect: not written beside 2^20 sampled images, written beside 2^19 or
// fewer, and written in another set), while Turnip did.
// DM_VK_POOL_FB (restart): 1 (default) on, 0 off (the pool's reads name only images made otherwise, as 0.2.2-0.2.7); DM_VK_POOL_FB_EARLY=0: no pixel module gets early
// depth tests (each one that reads the pool then runs its tests after shading). Needs fragmentStoresAndAtomics and update-after-bind storage buffers beyond set 0's
// (a vertex-pipeline module also vertexPipelineStoresAndAtomics, else it reports nothing). Idea and bitmap layout after Anka Native's texture-use feedback (MIT, copyright 2026
// seedds and 2026 EddizEge), which needs a library built with it; here no library change
enum { PFB_BYTES = 1 << 17, PFB_CNT_BYTES = 32 * 9 * 4, PFB_RING = 8, PFB_WANT = 1, PFB_NULL = 2, PFB_MADE = 4 };
static _Atomic int g_pfb = -1;   // -1 not decided; 0 off; 1 on (the bitmap and the ring made)
static vka_span g_pfb_map, g_pfb_ring;
static VkDescriptorSetLayout g_pfb_dsl; static VkDescriptorPool g_pfb_dpool; static VkDescriptorSet g_pfb_set;   // the bitmap's set (made in bindless_init)
static struct { uint64_t fence; uint32_t n; int busy; } g_pfb_r[PFB_RING];   // (under g_tmu)
static _Atomic int g_pfb_any;   // the submission being recorded has a draw or dispatch that reads the pool
static uint8_t *g_pfb_st;   // (under g_tmu) per texture ID: PFB_WANT, PFB_NULL (its slot was last written with the null view)
static uint64_t g_pfb_nrb, g_pfb_skip, g_pfb_hits, g_pfb_wants, g_pfb_made, g_pfb_made_b, g_pfb_again, g_pfb_logged;   // (under g_tmu)
// DM_VK_POOL_FB_DL=1 (restart, default 0; PowerVR, bcdec/FUND-GPU-AUSLASTUNG-2026-11-30.md "Umbau POOL_FB"): the bitmap in device-local memory without HOST_VISIBLE
// (the host never touches it: it reads the ring) and cleared only every DM_VK_POOL_FB_CLEAR_EVERY=<n> pool-reading submissions (0, the default: once a frame) instead of
// at every one. The bits stay set in between, so a shader's test finds its bit set and skips the atomicOr. Every submission still copies the bitmap to a ring slot (no
// ID lost, none later than before), behind one shader-write -> copy barrier; the fill and its two barriers come only with a clear. The host skips the bits a slot of the
// same clear epoch already gave (g_pfb_seen), so a sticky bitmap costs no extra pfb_hit calls.
static int g_pfb_dl, g_pfb_every, g_pfb_zeroed; static uint64_t g_pfb_ep, g_pfb_since, g_pfb_cfr, g_pfb_clears, g_pfb_lfr, g_pfb_lcl;   // (g_pfb_ep.. under g_tmu)
static uint64_t g_pfb_rep[PFB_RING], g_pfb_seen_ep = UINT64_MAX; static uint32_t *g_pfb_seen;   // (under g_tmu) each slot's clear epoch; the bits taken in epoch g_pfb_seen_ep
static int pfb_dl_alloc(vka_span *out) {   // a device-local storage buffer of PFB_BYTES, never mapped (zeroed by the first commit)
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = PFB_BYTES + PFB_CNT_BYTES, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; VkMemoryRequirements mr;
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &b)) return 0;
    vk.vkGetBufferMemoryRequirements(V.dev, b, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)};
    if (ai.memoryTypeIndex == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &m) || vk.vkBindBufferMemory(V.dev, b, m, 0)) {
        if (m) vk.vkFreeMemory(V.dev, m, NULL); vk.vkDestroyBuffer(V.dev, b, NULL); return 0; }
    *out = (vka_span){b, NULL, 0, 0};
    return 1;
}
static int pfb_avail(void) {
    int v = atomic_load(&g_pfb);
    if (v >= 0) return v;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    if ((v = atomic_load(&g_pfb)) >= 0) { pthread_mutex_unlock(&mu); return v; }
    v = VKA_ENV("DM_VK_POOL_FB", !PVR_NO_POOL_FB) != 0 && V.dev && V.uab;
    if (v && !V.fstores) { VRED("texture pool reads: the device has no fragmentStoresAndAtomics: pool reads are not reported (a texture read only through the pool is not made)"); v = 0; }
    if (v) {
        VkPhysicalDeviceVulkan12Properties p12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12}; vk.vkGetPhysicalDeviceProperties2(V.pd, &p2);
        if (p12.maxPerStageDescriptorUpdateAfterBindStorageBuffers <= DMSH_VK_STAGE_BINDINGS || p12.maxDescriptorSetUpdateAfterBindStorageBuffers <= DMSH_VK_STAGE_BINDINGS) {
            VRED("texture pool reads: %u / %u update-after-bind storage buffers a stage / a layout leave no room beside set 0's: pool reads are not reported",
                 p12.maxPerStageDescriptorUpdateAfterBindStorageBuffers, p12.maxDescriptorSetUpdateAfterBindStorageBuffers); v = 0; }
        else if (V.props.limits.maxBoundDescriptorSets <= VKA_POOL_FB_SET) { VRED("texture pool reads: %u descriptor sets a pipeline: no room for the bitmap's set; pool reads are not reported", V.props.limits.maxBoundDescriptorSets); v = 0; }
    }
    if (v) {
        VkDeviceSize al = V.sb_align > 256 ? V.sb_align : 256;
        uint8_t *st = calloc(1u << 20, 1);
        if (VKA_ENV("DM_VK_POOL_FB_DL", 0)) {
            int every = VKA_ENV("DM_VK_POOL_FB_CLEAR_EVERY", 0);
            if (!(g_pfb_seen = calloc(PFB_BYTES / 4, 4)) || !pfb_dl_alloc(&g_pfb_map)) { free(g_pfb_seen); g_pfb_seen = NULL; VRED("texture pool reads: no device-local bitmap: host-visible as before (DM_VK_POOL_FB_DL)"); }
            else { g_pfb_dl = 1; g_pfb_every = every < 0 ? 0 : every;
                if (g_pfb_every) VLOG("pool feedback: bitmap device-local, cleared every %d submissions (was every submission)", g_pfb_every);
                else VLOG("pool feedback: bitmap device-local, cleared once a frame (was every submission)"); }
        }
        if (!st || (!g_pfb_dl && !vka_static(PFB_BYTES + PFB_CNT_BYTES, al, &g_pfb_map)) || !vka_static((VkDeviceSize)PFB_BYTES * PFB_RING, al, &g_pfb_ring)) { free(st); VRED("texture pool reads: no memory for the bitmap: not reported"); v = 0; }
        else {
            if (!g_pfb_dl) memset(g_pfb_map.ptr, 0, PFB_BYTES + PFB_CNT_BYTES);   // (with POOL_FB_DL the TERRAIN_SKIP=2 counters are not readable by the CPU)
            memset(g_pfb_ring.ptr, 0, (size_t)PFB_BYTES * PFB_RING); g_pfb_st = st;
            // The bitmap's set (set VKA_POOL_FB_SET of every pipeline layout), written once: made here, at device init, before any module or pipeline layout
            VkDescriptorSetLayoutBinding fb = {VKA_POOL_FB_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, NULL};
            VkDescriptorSetLayoutCreateInfo fli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &fb};
            VkDescriptorPoolSize fps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
            VkDescriptorPoolCreateInfo fpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &fps};
            VkDescriptorSetAllocateInfo fai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorSetCount = 1, .pSetLayouts = &g_pfb_dsl};
            VkResult r;
            if ((r = vk.vkCreateDescriptorSetLayout(V.dev, &fli, NULL, &g_pfb_dsl)) || (r = vk.vkCreateDescriptorPool(V.dev, &fpi, NULL, &g_pfb_dpool)) ||
                ((fai.descriptorPool = g_pfb_dpool), (r = vk.vkAllocateDescriptorSets(V.dev, &fai, &g_pfb_set)))) {
                VRED("texture pool reads: the bitmap's descriptor set: %d; pool reads are not reported", r); g_pfb_set = VK_NULL_HANDLE; v = 0;
            } else {
                VkDescriptorBufferInfo bi = {g_pfb_map.buf, g_pfb_map.off, PFB_BYTES + PFB_CNT_BYTES};   // (the counters after the bitmap: VKA_PFB_CNT_WORD)
                VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_pfb_set, .dstBinding = VKA_POOL_FB_BINDING, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi};
                vk.vkUpdateDescriptorSets(V.dev, 1, &w, 0, NULL);
            }
        }
        if (v) VLOG("texture pool reads: the GPU reports the texture IDs shaders read through the pool (a bitmap in descriptor set %d); their images are made when read and kept while read (DM_VK_POOL_FB=0 off)", VKA_POOL_FB_SET);
    }
    atomic_store(&g_pfb, v);
    pthread_mutex_unlock(&mu);
    return v;
}
unsigned vka_tex_pfb_flags(void) {
    if (!pfb_avail()) return 0;
    return (V.vstores ? VKA_PFB_VTX_STORES : 0u) | (VKA_ENV("DM_VK_POOL_FB_EARLY", 1) ? VKA_PFB_EARLY : 0u) | (VKA_ENV("DM_VK_POOL_FB_EARLY_ALPHA", 0) ? VKA_PFB_EARLY_ALPHA : 0u);
}
void vka_tex_pfb_draw(void) { if (atomic_load_explicit(&g_pfb, memory_order_relaxed) > 0) atomic_store_explicit(&g_pfb_any, 1, memory_order_relaxed); }
void vka_tex_pfb_commit(VkCommandBuffer cb, uint64_t fence) {
    if (!cb || atomic_load(&g_pfb) <= 0 || !atomic_exchange(&g_pfb_any, 0)) return;
    pthread_mutex_lock(&g_tmu);
    uint32_t n = (uint32_t)(((uint64_t)g_gpu_end + 31) / 32 * 4), k = PFB_RING; if (n > PFB_BYTES) n = PFB_BYTES;
    for (uint32_t i = 0; i < PFB_RING && k == PFB_RING; i++) if (!g_pfb_r[i].busy) k = i;
    if (!n || k == PFB_RING) { g_pfb_skip++; atomic_store(&g_pfb_any, 1); pthread_mutex_unlock(&g_tmu); return; }   // (every slot waiting: the bits stay for the next submission's copy)
    if (g_pfb_dl) {
        uint64_t fr = vka_frame();
        int zero = !g_pfb_zeroed, clear = zero || (g_pfb_every ? ++g_pfb_since >= (uint64_t)g_pfb_every : fr != g_pfb_cfr);
        if (!zero) { g_pfb_r[k].fence = fence; g_pfb_r[k].n = n; g_pfb_r[k].busy = 1; g_pfb_rep[k] = g_pfb_ep; }
        if (clear) { g_pfb_ep++; g_pfb_since = 0; g_pfb_cfr = fr; g_pfb_clears++; g_pfb_zeroed = 1; }
        if (fr >= g_pfb_lfr + 600) {
            if (g_pfb_lfr) VLOG("pool feedback: %.2f bitmap clears a frame (device-local bitmap, DM_VK_POOL_FB_CLEAR_EVERY=%d)", (double)(g_pfb_clears - g_pfb_lcl) / (double)(fr - g_pfb_lfr), g_pfb_every);
            g_pfb_lfr = fr; g_pfb_lcl = g_pfb_clears; }
        pthread_mutex_unlock(&g_tmu);
        // shortcut: the first commit only zeroes the uninitialised bitmap; that submission's reads are reported by the next frame's (a texture is read each frame it is drawn)
        if (!zero) {
            VkMemoryBarrier w2c = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};   // (write: a fill after the copy)
            vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &w2c, 0, NULL, 0, NULL);
            VkBufferCopy c = {g_pfb_map.off, g_pfb_ring.off + (VkDeviceSize)k * PFB_BYTES, n}; vk.vkCmdCopyBuffer(cb, g_pfb_map.buf, g_pfb_ring.buf, 1, &c);
        }
        if (clear) {   // (a later shader's atomicOr before the copy only sets a bit early: no barrier copy -> shader without a fill)
            VkMemoryBarrier r2w = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT};
            vk.vkCmdPipelineBarrier(cb, zero ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &r2w, 0, NULL, 0, NULL);
            vk.vkCmdFillBuffer(cb, g_pfb_map.buf, g_pfb_map.off, PFB_BYTES, 0);
            VkMemoryBarrier f2s = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT};
            vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &f2s, 0, NULL, 0, NULL);
        } else {   // the ring slot to the host only: nothing on the GPU waits for it
            VkMemoryBarrier c2h = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
            vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &c2h, 0, NULL, 0, NULL);
        }
        return;
    }
    g_pfb_r[k].fence = fence; g_pfb_r[k].n = n; g_pfb_r[k].busy = 1;
    pthread_mutex_unlock(&g_tmu);
    VkMemoryBarrier b0 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b0, 0, NULL, 0, NULL);
    VkBufferCopy c = {g_pfb_map.off, g_pfb_ring.off + (VkDeviceSize)k * PFB_BYTES, n}; vk.vkCmdCopyBuffer(cb, g_pfb_map.buf, g_pfb_ring.buf, 1, &c);
    // The fill writes what the copy reads (a write-after-read hazard): without this barrier Vulkan lets the two transfers run in any order (a spec fix; Qualcomm's driver
    // reading no IDs has another cause, docs/reference/rendering.md "Texture pool reads report nothing on Qualcomm's driver")
    VkMemoryBarrier bm = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &bm, 0, NULL, 0, NULL);
    vk.vkCmdFillBuffer(cb, g_pfb_map.buf, g_pfb_map.off, PFB_BYTES, 0);
    VkMemoryBarrier b1 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b1, 0, NULL, 0, NULL);
}
static void dirty(int **list, int *n, int *cap, uint8_t **flag, int nslots, int id);
// Texture ID id was read through the pool (caller holds g_tmu)
static void pfb_hit(int id, uint64_t frame, uint64_t fence) {
    if (id <= 0 || (uint32_t)id >= g_ntex_slots) return;
    const treg_ent *e = treg_lookup(id);
    if (!e->t.serial || e->img || (e->t.pool && e->pgen && !nvn_pool_registration_live(&e->t, e->pgen))) return;   // (a storage image's ID is another table; a finalized pool's: null)
    g_pfb_hits++;
    smap_ent *se = map_get(e->t.serial); vka_img *im = se ? se->im : NULL;
    if (im) { if (im->last_frame < frame) im->last_frame = frame; if (im->last_fence < fence) im->last_fence = fence; vka_dc_pfb_hit(im, frame); }
    if (im && !(g_pfb_st[id] & PFB_NULL)) return;   // (its slot names its image)
    if (!(g_pfb_st[id] & PFB_WANT)) {
        g_pfb_st[id] |= PFB_WANT; g_pfb_wants++;
        vka_fmt rf; if (!se && vka_fmt_of(e->t.d.format, &rf)) src_willneed(&e->t, nvn_tex_level_offset(&e->t.d, soft_want(&e->t, &rf, ST_TRACK) ? soft_levels(d_levels_of(&e->t)) : 0));   // (the next prepare makes it: its storage read ahead now)
    }
    dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id);
}
// DM_VK_POOL_EAGER=1 (experimental, live, default 0). A texture read only through the pool reads black from the submission whose shader set its bit until the prepare that
// finds that submission's fence done: however many submissions the CPU recorded past it before the GPU caught up, up to the readback ring's depth (PFB_RING) on a loading
// spike. With it on, the prepare waits (at most the hang time) for the oldest readback still out instead of only taking those already done, so the image is made about one
// submission after its first pool read. Off by default: the wait stalls the recording thread, on frames that are already long, and it has not been measured on a device
// (after nx2android's Vulkan backend)
// DM_VK_TERRAIN_SKIP=2: the ground shader's counters (vka_spv_sample_reuse), summed over their 32 words; every 300 frames the shares since the last line
static void terrain_counts_log(uint64_t frame) {
    static uint64_t last_frame, last[9];
    if (VKA_ENV("DM_VK_TERRAIN_SKIP", 0) != 2 || frame < last_frame + 300) return;
    const volatile uint32_t *c = (const volatile uint32_t *)(g_pfb_map.ptr + PFB_BYTES);
    uint64_t now[9] = {0}, d[9];
    for (int k = 0; k < 9; k++) { for (int j = 0; j < 32; j++) now[k] += c[k * 32 + j]; d[k] = now[k] - last[k]; last[k] = now[k]; }   // (32-bit words: a wrap shows as one odd line)
    uint64_t frames = last_frame ? frame - last_frame : 0; last_frame = frame;
    if (!d[0]) { VLOG("terrain fast: no ground shader pixel counted in %llu frames (DM_VK_TERRAIN_SKIP=2)", (unsigned long long)frames); return; }
    double r[4], all = 0;
    for (int k = 0; k < 4; k++) { r[k] = 100.0 * (1.0 - (double)d[k + 1] / (double)d[0]); all += r[k] / 4; }
    VLOG("terrain fast: material 1 reused in %.1f %% of the material 2/3 samples (tcb_8 m2 %.1f, m3 %.1f, tcb_A m2 %.1f, m3 %.1f %%), %.0f ground pixels a frame over %llu frames (DM_VK_TERRAIN_SKIP=2, the adds cost: no FPS)",
         all, r[0], r[1], r[2], r[3], frames ? (double)d[0] / (double)frames : 0.0, (unsigned long long)frames);
}
static void pfb_consume_locked(void) {
    if (atomic_load(&g_pfb) <= 0) return;
    terrain_counts_log(vka_frame());
    if (VKA_ENV("DM_VK_POOL_EAGER", 0)) {
        uint64_t oldest = UINT64_MAX;
        for (int k = 0; k < PFB_RING; k++) if (g_pfb_r[k].busy && g_pfb_r[k].fence < oldest) oldest = g_pfb_r[k].fence;
        if (oldest != UINT64_MAX && oldest > vka_done() && oldest <= vka_fence_queued()) {   // (only a submission already queued)
            pthread_mutex_unlock(&g_tmu); vka_wait_done(oldest, vka_hang_ns()); pthread_mutex_lock(&g_tmu); }
    }
    uint64_t done = vka_done(), frame = vka_frame(), fence = vka_fence_last();
    for (int k = 0; k < PFB_RING; k++) {
        if (!g_pfb_r[k].busy || g_pfb_r[k].fence > done) continue;
        const uint32_t *wd = (const uint32_t *)(g_pfb_ring.ptr + (size_t)k * PFB_BYTES);
        int dd = 0;   // DM_VK_POOL_FB_DL: skip bits an earlier slot of the same clear epoch gave (an older epoch's slot taken late is read whole: pfb_hit repeats harmlessly)
        if (g_pfb_dl) {
            if (g_pfb_seen_ep == UINT64_MAX || g_pfb_rep[k] > g_pfb_seen_ep) { memset(g_pfb_seen, 0, PFB_BYTES); g_pfb_seen_ep = g_pfb_rep[k]; }
            dd = g_pfb_rep[k] == g_pfb_seen_ep;
        }
        for (uint32_t i = 0, nw = g_pfb_r[k].n / 4; i < nw; i++) {
            uint32_t x = wd[i]; if (dd) { x &= ~g_pfb_seen[i]; g_pfb_seen[i] |= x; }
            for (; x; x &= x - 1) pfb_hit((int)(i * 32 + (uint32_t)__builtin_ctz(x)), frame, fence);
        }
        g_pfb_r[k].busy = 0; g_pfb_nrb++;
    }
    if (g_pfb_nrb >= g_pfb_logged + 1800 || (g_pfb_nrb && !g_pfb_logged)) {
        g_pfb_logged = g_pfb_nrb;
        VLOG("texture pool reads: %llu readbacks (%llu put off, every slot waiting), %llu IDs read in them, %llu slots made for a read (%llu images made, %.1f MiB, %llu of them for an ID made before: evicted and read again)",
             (unsigned long long)g_pfb_nrb, (unsigned long long)g_pfb_skip, (unsigned long long)g_pfb_hits, (unsigned long long)g_pfb_wants, (unsigned long long)g_pfb_made, g_pfb_made_b / 1048576.0, (unsigned long long)g_pfb_again);
        pthread_mutex_lock(&g_ppwmu);   // the prewarm list to its file with each of these lines (every 1,800 readbacks)
        if (g_ppw_loaded) VLOG("pool prewarm: %llu images made ahead from the list, %d keys listed (DM_VK_POOL_PREWARM)", (unsigned long long)g_ppw_made, g_nppw);
        ppw_save();
        pthread_mutex_unlock(&g_ppwmu);
    }
}

void vka_bindless_init(void) {
    if (!V.uab) { VRED("no update-after-bind descriptor indexing: the texture and sampler pools have no tables"); return; }
    VkPhysicalDeviceVulkan12Properties p12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12}; vk.vkGetPhysicalDeviceProperties2(V.pd, &p2);
#define MIN(a, b) ((a) < (b) ? (a) : (b))
    // Every pipeline layout holds this set beside set 0, whose combined image samplers and storage images count against the same limits: RESERVE of each is left to set 0
    // (a stage's set-0 range is DMSH_VK_STAGE_BINDINGS bindings; 5 graphics stages)
    enum { RESERVE = 5 * DMSH_VK_STAGE_BINDINGS };
#define HEAD(lim) ((lim) > 2 * RESERVE ? (lim) - RESERVE : (lim) / 2)
    g_ntex_slots = MIN(1u << 20, HEAD(MIN(p12.maxDescriptorSetUpdateAfterBindSampledImages, p12.maxPerStageDescriptorUpdateAfterBindSampledImages)));
    // The sampler table holds every pool's span, not one: a game whose command buffers bind more than one sampler pool gets each later pool its own base above the first
    // (hle_nvn.c dpool_add), and the registrations take 4 pools of 4096 (mtl_reg_samp). Fire Emblem: Three Houses: a 3,856-entry scene pool and a 4,096-entry UI pool
    // overflowed a 4096-entry table at ID 4352. DM_VK_SAMP_SLOTS=4096: the one-pool table, for comparison
    g_nsamp_slots = MIN((uint32_t)VKA_ENV("DM_VK_SAMP_SLOTS", 4096 * 4), HEAD(MIN(p12.maxDescriptorSetUpdateAfterBindSamplers, p12.maxPerStageDescriptorUpdateAfterBindSamplers)));
    g_nimg_slots = MIN(1u << 16, HEAD(MIN(p12.maxDescriptorSetUpdateAfterBindStorageImages, p12.maxPerStageDescriptorUpdateAfterBindStorageImages)));
#undef HEAD
#undef MIN
    VkDescriptorSetLayoutBinding b[4] = {{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, g_ntex_slots, VK_SHADER_STAGE_ALL, NULL}, {1, VK_DESCRIPTOR_TYPE_SAMPLER, g_nsamp_slots, VK_SHADER_STAGE_ALL, NULL},
                                         {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, g_nimg_slots, VK_SHADER_STAGE_ALL, NULL}};
    VkDescriptorBindingFlags bf = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT, bfs[4] = {bf, bf, bf, 0};
    VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, g_ntex_slots}, {VK_DESCRIPTOR_TYPE_SAMPLER, g_nsamp_slots}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, g_nimg_slots}};
    uint32_t nb = g_nimg_slots ? 3 : 2;
    int pfb = pfb_avail();   // (the pool reads' bitmap has a set of its own, made with it: "Texture pool reads")
    VkDescriptorSetLayoutBindingFlagsCreateInfo bfi = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, .bindingCount = nb, .pBindingFlags = bfs};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .pNext = &bfi, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT, .bindingCount = nb, .pBindings = b};
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT, .maxSets = 1, .poolSizeCount = nb, .pPoolSizes = ps};
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorSetCount = 1, .pSetLayouts = &g_dsl};
    VkResult r;
    if ((r = vk.vkCreateDescriptorSetLayout(V.dev, &li, NULL, &g_dsl)) || (r = vk.vkCreateDescriptorPool(V.dev, &pi, NULL, &g_dpool)) || ((ai.descriptorPool = g_dpool), (r = vk.vkAllocateDescriptorSets(V.dev, &ai, &g_set)))) {
        VRED("bindless set (%u textures, %u samplers, %u images): %d", g_ntex_slots, g_nsamp_slots, g_nimg_slots, r); g_set = VK_NULL_HANDLE; return; }
    VLOG("bindless tables: %u textures, %u samplers, %u images (update after bind)%s", g_ntex_slots, g_nsamp_slots, g_nimg_slots, pfb ? "; the pool reads' bitmap in a set of its own" : "");
}
VkDescriptorSet vka_bindless_set(void) { return g_set; }
VkDescriptorSetLayout vka_bindless_layout(void) { return g_dsl; }
VkDescriptorSetLayout vka_pfb_layout(void) { return atomic_load(&g_pfb) > 0 ? g_pfb_dsl : VK_NULL_HANDLE; }
VkDescriptorSet vka_pfb_set(void) { return atomic_load(&g_pfb) > 0 ? g_pfb_set : VK_NULL_HANDLE; }

static void dirty(int **list, int *n, int *cap, uint8_t **flag, int nslots, int id) {
    if ((unsigned)id >= (unsigned)nslots) die("invalid dirty descriptor index %d of %d", id, nslots);
    if (!*flag) *flag = calloc((size_t)nslots, 1);
    if (!*flag) die("cannot allocate dirty descriptor flags");
    if ((*flag)[id]) return;
    (*flag)[id] = 1;
    if (*n == *cap) { *cap = *cap ? *cap * 2 : 256; *list = realloc(*list, (size_t)*cap * sizeof **list); }
    if (!*list) die("cannot allocate dirty descriptor list");
    (*list)[(*n)++] = id;
}
static void treg(int id, const tex_t *t, const view_t *v, int img) {
    if (id <= 0) return;
    pthread_mutex_lock(&g_tmu);
    treg_ent *e = treg_add(id);
    if (!e) { pthread_mutex_unlock(&g_tmu); VRED_ONCE("cannot allocate texture registration %d", id); return; }
    e->t = *t; e->has_v = v != NULL; if (v) e->v = *v; e->img = (uint8_t)img; e->pgen = nvn_pool_live(t->pool, NULL, NULL);
    g_tex_writes++;   // (an ID's serial: the prune's one registry pass checks it, vka_prunebatch.h)
    if (id >= TREG_GPU) { pthread_mutex_unlock(&g_tmu); return; }
    if (g_gpu_end <= id) g_gpu_end = id + 1;
    dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id);
    if (!g_tver) g_tver = calloc(1 << 20, sizeof *g_tver);
    if (g_tver) atomic_fetch_add_explicit(&g_tver[id], 1, memory_order_release);
    tex_epoch_bump();
    int is_buf = (v && v->set_target ? v->target : t->d.target) == NVN_TEXTURE_TARGET_BUFFER;
    if (!g_tisbuf) g_tisbuf = calloc(1 << 20, 1);
    if (g_tisbuf) atomic_store_explicit(&g_tisbuf[id], is_buf, memory_order_release);
    if (is_buf) atomic_store_explicit(&g_tisbuf_any, 1, memory_order_release);
    pthread_mutex_unlock(&g_tmu);
}
int vka_tex_id_is_buffer(int id) {   // (no lock: the draw path asks it for every texture binding)
    if (VKA_ENV("DM_VK_TBUF_FAST", 0) && !atomic_load_explicit(&g_tisbuf_any, memory_order_acquire)) return 0;
    if (id >= TREG_GPU) {
        pthread_mutex_lock(&g_tmu);
        const treg_ent *e = treg_lookup(id);
        int isbuf = e->t.serial && (e->has_v && e->v.set_target ? e->v.target : e->t.d.target) == NVN_TEXTURE_TARGET_BUFFER;
        pthread_mutex_unlock(&g_tmu);
        return isbuf;
    }
    return id > 0 && id < (1 << 20) && g_tisbuf && atomic_load_explicit(&g_tisbuf[id], memory_order_acquire);
}
void mtl_reg_tex(int id, const tex_t *t, const view_t *v) { treg(id, t, v, 0); }
void mtl_reg_image(int id, const tex_t *t, const view_t *v) { treg(id, t, v, 1); }
void mtl_reg_samp(int id, const samp_par *p) {
    if (id < 0 || id >= 4096 * 4) return;
    pthread_mutex_lock(&g_tmu);
    if (id >= g_nsreg) { int n = g_nsreg ? g_nsreg : 256; while (n <= id) n *= 2; g_sreg = realloc(g_sreg, (size_t)n * sizeof *g_sreg); memset(g_sreg + g_nsreg, 0, (size_t)(n - g_nsreg) * sizeof *g_sreg); g_nsreg = n; }
    if (id < g_nsres) g_sres[id][0] = g_sres[id][1] = g_sres[id][2] = VK_NULL_HANDLE;
    g_sreg[id] = *p; dirty(&g_sdirty, &g_nsd, &g_sdcap, &g_sdflag, 4096 * 4, id);
    if (!g_sver) g_sver = calloc(4096 * 4, sizeof *g_sver);
    if (g_sver) atomic_fetch_add_explicit(&g_sver[id], 1, memory_order_release);
    tex_epoch_bump();
    pthread_mutex_unlock(&g_tmu);
}
void mtl_set_tex_pool_n(int n) { (void)n; }

static VkSamplerAddressMode wrap(int w) {
    switch (w) {
    case NVN_WRAP_MODE_REPEAT: return VK_SAMPLER_ADDRESS_MODE_REPEAT; case NVN_WRAP_MODE_MIRRORED_REPEAT: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case NVN_WRAP_MODE_CLAMP_TO_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case NVN_WRAP_MODE_MIRROR_CLAMP: case NVN_WRAP_MODE_MIRROR_CLAMP_TO_EDGE: case NVN_WRAP_MODE_MIRROR_CLAMP_TO_BORDER: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}
// Maxwell clamps with max(minLod, min(maxLod, lod)). Vulkan requires an ordered range.
static void sampler_lod(const samp_par *p, float *lo, float *hi) {
    *lo = isnan(p->lod_min) ? 0.0f : p->lod_min;
    *hi = p->lod_max > *lo ? p->lod_max : *lo;
}
// All eight enum bytes and eight float words are significant, including signed zeros.
static int sampler_equal(const samp_par *a, const samp_par *b) {
    _Static_assert(sizeof(samp_par) == 8 + 8 * sizeof(float), "packed sampler key");
    uint32_t ka[10], kb[10];
    memcpy(ka, a, sizeof ka); memcpy(kb, b, sizeof kb);
    return !memcmp(ka, kb, sizeof ka);
}
static VkSampler sampler_of(const samp_par *p, int variant) {   // (called under g_tmu)
    // DM_VK_ANISO_MAX=<n> caps the game's anisotropic filtering at n (0 = the game's own): on PowerVR anisotropic is the costliest filter (Imagination, PowerVR Graphics
    // Recommendations, texture-sampling.html). Part of the cache key, so a live change makes new samplers (vka_tex_prepare re-registers every sampler ID)
    int amax = VKA_ENV("DM_VK_ANISO_MAX", 0);
    int i = 0;
    for (; i < g_nsamp; i++) if (g_samp[i].amax == amax && sampler_equal(&g_samp[i].p, p)) break;
    if (i < g_nsamp && g_samp[i].s[variant]) return g_samp[i].s[variant];
    if (i == g_nsamp && g_nsamp >= (int)g_nsamp_slots) { VRED_ONCE("more than %u distinct samplers", g_nsamp_slots); return VK_NULL_HANDLE; }
    int mip = p->minf >= NVN_MIN_FILTER_NEAREST_MIPMAP_NEAREST;
    float lod_min, lod_max; sampler_lod(p, &lod_min, &lod_max);
    float aniso = p->aniso > 1 ? (p->aniso < V.props.limits.maxSamplerAnisotropy ? p->aniso : V.props.limits.maxSamplerAnisotropy) : 1;
    if (amax > 0 && aniso > amax) {
        static unsigned capped; unsigned k = ++capped, lv[5] = {0};   // the registered sampler IDs by the game's level (1x 2x 4x 8x 16x): does the game filter anisotropically at all
        if (k <= 1 || !(k & (k - 1))) { for (int id = 1; id < g_nsreg && g_sver; id++) if (atomic_load_explicit(&g_sver[id], memory_order_relaxed)) { float a = g_sreg[id].aniso; lv[a >= 16 ? 4 : a >= 8 ? 3 : a >= 4 ? 2 : a >= 2 ? 1 : 0]++; }
                                        VLOG("sampler anisotropy %gx capped to %dx (DM_VK_ANISO_MAX; %u capped so far); sampler IDs by the game's level: 1x %u, 2x %u, 4x %u, 8x %u, 16x %u", aniso, amax, k, lv[0], lv[1], lv[2], lv[3], lv[4]); }
        aniso = (float)amax;
    }
    float bias = p->lod_bias, bl = V.props.limits.maxSamplerLodBias; if (bias > bl) bias = bl; if (bias < -bl) bias = -bl;
    int white = p->border[0] > 0.5f && p->border[3] > 0.5f, opaque = p->border[3] > 0.5f;
    VkSamplerCreateInfo ci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = p->magf == NVN_MAG_FILTER_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .minFilter = p->minf == NVN_MIN_FILTER_LINEAR || p->minf == NVN_MIN_FILTER_LINEAR_MIPMAP_NEAREST || p->minf == NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .mipmapMode = p->minf == NVN_MIN_FILTER_NEAREST_MIPMAP_LINEAR || p->minf == NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = wrap(p->ws), .addressModeV = wrap(p->wt), .addressModeW = wrap(p->wr), .mipLodBias = bias,
        .anisotropyEnable = aniso > 1, .maxAnisotropy = aniso, .compareEnable = p->cmp_mode == NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE,
        .compareOp = p->cmp_func >= 1 && p->cmp_func <= 8 ? (VkCompareOp)(p->cmp_func - 1) : VK_COMPARE_OP_NEVER,
        .minLod = lod_min, .maxLod = mip ? lod_max : (lod_min < 0.25f ? 0.25f : lod_min),
        .borderColor = white ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : opaque ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK};
    // Reduction: a filtered sample takes the min or max of the texels it covers instead of their weighted average (NVN 1 min, 2 max: Vulkan's own numbers).
    // samplerFilterMinmax guarantees it for the depth formats and R32_SFLOAT among others (Vulkan 1.2, "Required Format Support"), the formats depth pyramids use
    VkSamplerReductionModeCreateInfo red = {VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO, .reductionMode = (VkSamplerReductionMode)p->reduction};
    if (p->reduction == 1 || p->reduction == 2) {
        if (V.minmax) ci.pNext = &red;
        else VRED_ONCE("sampler reduction mode %d not applied: the device has no samplerFilterMinmax", p->reduction);
    } else if (p->reduction) VRED_ONCE("sampler reduction mode %d not applied: not an NVN reduction mode", p->reduction);
    // A non-filterable float view still needs float borders and the original
    // address modes. Comparison and min/max reduction have separate rules.
    if (variant == 2 && !ci.compareEnable && !ci.pNext) {
        ci.magFilter = ci.minFilter = VK_FILTER_NEAREST;
        ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        ci.anisotropyEnable = VK_FALSE;
    }
    if (variant == 1) {   // Integer image views cannot use linear filtering. Keep the sampler's addressing and LOD range.
        ci.magFilter = ci.minFilter = VK_FILTER_NEAREST;
        ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        ci.anisotropyEnable = ci.compareEnable = VK_FALSE;
        ci.borderColor = white ? VK_BORDER_COLOR_INT_OPAQUE_WHITE : opaque ? VK_BORDER_COLOR_INT_OPAQUE_BLACK : VK_BORDER_COLOR_INT_TRANSPARENT_BLACK;
        ci.pNext = NULL;
    }
    VkSampler s = VK_NULL_HANDLE;
    if (vk.vkCreateSampler(V.dev, &ci, NULL, &s)) return VK_NULL_HANDLE;
    if (i == g_nsamp) {
        g_samp = realloc(g_samp, (size_t)(g_nsamp + 1) * sizeof *g_samp);
        g_samp[g_nsamp++] = (samp_ent){.p = *p, .amax = amax};
    }
    g_samp[i].s[variant] = s;
    return s;
}
static VkComponentSwizzle swz1(int n) { return n >= 0 && n <= 5 ? (VkComponentSwizzle)(n + 1) : VK_COMPONENT_SWIZZLE_IDENTITY; }   // NVN ZERO ONE R G B A = Vulkan's minus 1

// The view a registered texture ID stands for: its view_t (levels, layers, format, target, swizzle, depth-stencil mode) over the texture's image. vt: the view type, or -1 for
// the registration's own target; storage: a storage image view (no sRGB decode, no swizzle)
// The attachments of the open render pass (vka_draw.c rp_begin): a sampled view of the same image whose levels start below an attached level and include it is cut to the
// levels below (nvn_mtl.m fb_prepare, "Mip-chain pass sampling the level it renders" in docs/reference/rendering.md). DKB fills its environment cube's mip chain level by level,
// each drawn from the one above through a view of the whole chain; sampling the attached level is a feedback loop Vulkan leaves undefined (on Adreno: NaN texels, which bloom
// spread into white blotches and black speckles over the whole level)
static vka_img *g_fb_im[9]; static uint32_t g_fb_lv[9]; static int g_nfb;
void vka_tex_feedback(vka_img *const *ims, const uint32_t *levels, int n) { g_nfb = n > 9 ? 9 : n; for (int i = 0; i < g_nfb; i++) { g_fb_im[i] = ims[i]; g_fb_lv[i] = levels[i]; } }
// a mip-chain pass whose sampler pins one level samples that level alone (nxnative's fb_pinned_level, nvn_mtl.m; "Upsample pass reading
// the level above the one it renders" in docs/reference/rendering.md). The cut above assumes the pass downsamples. An upsample pass renders level n and reads level n + 1,
// chosen by its sampler's LOD clamp (n + 1..n + 1); in the view of the levels below n Vulkan clamps that read to level n - 1, a sharper level, and the chain adds it back up:
// Breath of the Wild's Sheikah glow came out blocky. Peanuts Native issue #170
// The level a sampler lets a draw read, counted from the view's base, or -1: with a mip filter, a minimum and maximum LOD that are the same whole number pin every fetch to
// that level, whatever LOD the shader asks for (bias and anisotropy too: Vulkan clamps after them)
static int fb_samp_pin(const samp_par *p) {
    float lo, hi; sampler_lod(p, &lo, &hi);
    if (p->minf < NVN_MIN_FILTER_NEAREST_MIPMAP_NEAREST || lo != hi || !(lo >= 0.0f && lo <= 15.0f) || lo != (float)(int)lo) return -1;
    return (int)lo;
}
// The levels *l0, *nl (image levels) of a sampled view of a pass's own target, against its attached level att. pin: fb_samp_pin of the draw's sampler, or -1.
// A pinned level other than att (a view's last one when pin is past it, where the sampler's clamp ends): that level alone, on either side of att. Otherwise, a view
// starting below att: the levels below it. A view leaving att out, a single-level view and a view starting at att itself are left as they are (0); 1 = pinned, 2 = cut below
static int fb_view_levels(uint32_t *l0, uint32_t *nl, uint32_t att, int pin) {
    if (att < *l0 || att - *l0 >= *nl || *nl < 2) return 0;
    if (pin >= 0) { uint32_t lv = *l0 + ((uint32_t)pin < *nl ? (uint32_t)pin : *nl - 1); if (lv != att) { *l0 = lv; *nl = 1; return 1; } }
    if (att > *l0) { *nl = att - *l0; return 2; }
    return 0;
}
// The sampler a sampled view is read through (vka_tex_id_view_samp_rec; 0 = not known), on the recording thread
static _Thread_local int t_view_sid;
static int fb_pin_of(int sid) {
    if (sid <= 0 || !VKA_ENV("DM_VK_FB_PIN", 1)) return -1;
    pthread_mutex_lock(&g_tmu); int pin = sid < g_nsreg ? fb_samp_pin(&g_sreg[sid]) : -1; pthread_mutex_unlock(&g_tmu);
    return pin;
}
static VkImageView view_of(const treg_ent *e, vka_img *im, int vt_want, int storage, VkFormat ovr) {
    vka_fmt f; const view_t *v = e->has_v ? &e->v : NULL;
    if (!vka_fmt_of(v && v->set_format ? v->format : e->t.d.format, &f)) f = im->f;
    uint32_t tl = im->base + im->levels - im->lvk, l0 = v && v->set_levels ? v->base_level : 0, nl = v && v->set_levels && v->nlevels ? v->nlevels : tl > l0 ? tl - l0 : 1;
    if (im->vtrack && !storage && l0 < im->vmin) { uint32_t cut = im->vmin - l0; nl = nl > cut ? nl - cut : 1; l0 = im->vmin; }   // a sparse texture: from its wholly mapped levels
    vksoft_view(im->base, &l0, &nl);   // texture levels → the image's (a sparse texture's left-out levels, a soft texture's level 0)
    l0 += im->lvk;   // (a level child: from its parent's level lvk)
    uint32_t a0, na;
    vka_tex_view_layers(im->layers, v && v->set_target ? v->target : e->t.d.target, v && v->set_layers, v ? v->min_layer : 0, v ? v->nlayers : 0, &a0, &na);
    if (im->d.target == NVN_TEXTURE_TARGET_3D) { a0 = 0; na = 1; }   // a 3D texture's view range names slices (a render target view's), which a 3D view does not take
    if (l0 >= im->levels || a0 >= im->layers) return VK_NULL_HANDLE;
    if (l0 + nl > im->levels) nl = im->levels - l0;
    // the pinned level alone, else the levels below (fb_view_levels; upstream cut to the levels below only)
    if (vt_want >= 0 && !storage) for (int i = 0, pin = -2; i < g_nfb; i++) if (g_fb_im[i] == im) {
        uint32_t ol0 = l0, onl = nl;
        if (pin == -2) pin = fb_pin_of(t_view_sid);   // (once a view, and only for a pass's own target)
        int how = fb_view_levels(&l0, &nl, g_fb_lv[i], pin);
        if (how == 1) { static _Atomic int n; if (!atomic_exchange(&n, 1)) VLOG("a pass samples the texture it renders (serial %llu level %u) through levels %u+%u, its sampler pinned to level %u: sampled through that level alone", (unsigned long long)im->serial, g_fb_lv[i], ol0, onl, l0); }
        if (how == 2) { static _Atomic int n; if (!atomic_exchange(&n, 1)) VLOG("a pass samples the texture it renders (serial %llu level %u) through levels %u+%u: sampled through the levels below it", (unsigned long long)im->serial, g_fb_lv[i], ol0, onl); }
    }
    int tgt = v && v->set_target ? v->target : e->t.d.target;
    VkComponentMapping m = {0};
    if (storage) nl = 1;
    else if (v && v->set_swizzle) m = (VkComponentMapping){swz1(v->swz[0]), swz1(v->swz[1]), swz1(v->swz[2]), swz1(v->swz[3])};
    else if (e->t.set_swz) m = (VkComponentMapping){swz1(e->t.swz & 7), swz1(e->t.swz >> 3 & 7), swz1(e->t.swz >> 6 & 7), swz1(e->t.swz >> 9 & 7)};
    else { int fmt = v && v->set_format ? v->format : e->t.d.format; if (fmt == 0x37 || fmt == 0x6D || fmt == 0x6E || fmt == 0x6F || fmt == 0x70 || (fmt >= 0x71 && fmt <= 0x78) || fmt == 0x99 || fmt == 0x9B) m.a = VK_COMPONENT_SWIZZLE_ONE; }
    if (f.rb && !storage) m = vka_rb_swizzle(m);
    VkImageViewType vt = vt_want >= 0 ? (VkImageViewType)vt_want : view_type(tgt, na);
    // What the image's type lets the view be (img_create: 3D for a 3D target, 1D for the 1D targets, cube-compatible for square 2D images of whole cubes)
    int img3d = im->d.target == NVN_TEXTURE_TARGET_3D;
    if ((vt == VK_IMAGE_VIEW_TYPE_3D) != img3d || vt == VK_IMAGE_VIEW_TYPE_1D || vt == VK_IMAGE_VIEW_TYPE_1D_ARRAY) return VK_NULL_HANDLE;   // no 1D images (img_create)
    if (vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) {
        if (im->w != im->h || im->layers < 6 || im->layers % 6 || im->samples > 1 || na < 6) return VK_NULL_HANDLE;
        if (vt == VK_IMAGE_VIEW_TYPE_CUBE) na = 6; else na -= na % 6;
    } else if (vt == VK_IMAGE_VIEW_TYPE_1D || vt == VK_IMAGE_VIEW_TYPE_2D) na = 1;
    else if (vt == VK_IMAGE_VIEW_TYPE_3D) { a0 = 0; na = 1; }
    VkImageAspectFlags asp = im->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : e->t.stencil || (v && v->set_dsmode && v->dsmode) ? VK_IMAGE_ASPECT_STENCIL_BIT : im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_STENCIL_BIT;
    im->sampled_read = 1; if (im->par) im->par->sampled_read = 1;
    return vka_view(im, ovr ? ovr : e->img || storage ? f.vk : f.view, vt, asp, l0, nl, a0, na, storage ? NULL : &m);
}

// DM_VK_IMG_UPGRADE=0: no image intent from a binding: made and kept without storage use, the binding reads as unbound (as before); live
// need: the view format the binding asks for (UNDEFINED: the image's own); storage use through it counts (img_create: EXTENDED_USAGE)
static int storage_able(const vka_img *im, VkFormat need) {
    return !im->no_storage && !im->rs && VKA_ENV("DM_VK_IMG_UPGRADE", 1) && im->aspect == VK_IMAGE_ASPECT_COLOR_BIT &&
           ((feats(im->f.vk) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) || (need && (feats(need) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)));
}
// A texture made without NVN's IMAGE flag and then bound to a shader image slot (nvn_mtl.m image_prepare: the binding is the image intent; some engines register a texture with
// RegisterTexture and use its handle in an image slot). Its image was made without storage use (img_create), so the shader's writes went nowhere and what read the texture
// afterwards saw what was there before: DKB's opening area drew purple (a compute pass writing a 1536x864 R11G11B10 target). The image is remade with storage use, its content
// copied, and swapped in place, so every serial and view that shares it follows; the old image goes once the submissions that may use it complete. Not while a thread outside
// recording holds it (the present reads img unlocked): that binding stays unbound and the next one tries again. Caller holds g_tmu; no render pass open in cb
// need: a view format the binding asks for (a texture view in another format of the same texel size, bound as a shader image): an image whose format list lacks it is remade
// the same way, once the pair is learned (img_view_learn), so the view sees the image's bits in that format instead of reading as unbound
static int img_storage_upgrade(vka_img *im, VkCommandBuffer cb, VkFormat need) {
    int listed = !need || img_lists(im, need);
    if ((im->usage & VK_IMAGE_USAGE_STORAGE_BIT) && listed) return 1;
    if (im->par || im->nkids) { VRED_ONCE("texture serial %llu: a level child or its parent bound as a shader image needs remaking with storage use, which they do not take (vka_tex.c level_child): the binding reads as unbound", (unsigned long long)im->serial); return 0; }
    if (!cb || !storage_able(im, need) || im->holds > 1) return 0;
    tex_t t = {0}; t.serial = im->serial; t.mem = (uint8_t *)im->mem; t.d = im->d; t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE; t.L = im->L;
    vka_img *n = img_create(&t, &im->f, im->base);
    if (!n) return 0;
    if (need && !img_lists(n, need)) {   // the pair is not in the table (full, or DM_VK_VIEW_LEARN=0): the image stays as it is
        g_img_bytes -= n->bytes; img_destroy(n); return 0; }
    if (!(n->usage & VK_IMAGE_USAGE_STORAGE_BIT)) {   // the format's image limits refuse storage at this shape
        VRED("texture serial %llu %ux%u VkFormat %d: bound as a shader image, but the driver has no storage use for it at this shape: its writes go nowhere", (unsigned long long)im->serial, im->w, im->h, im->f.vk);
        g_img_bytes -= n->bytes; img_destroy(n); im->no_storage = 1; return 0; }
    vka_img_barrier(cb, n->img, im->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    VkImageCopy c[16]; uint32_t nc = 0;
    for (uint32_t lv = 0; lv < im->levels && nc < 16; lv++) {
        VkImageSubresourceLayers sr = {im->aspect, lv, 0, im->layers};
        c[nc++] = (VkImageCopy){sr, {0, 0, 0}, sr, {0, 0, 0}, {im->w >> lv ? im->w >> lv : 1, im->h >> lv ? im->h >> lv : 1, im->depth >> lv ? im->depth >> lv : 1}};
    }
    vk.vkCmdCopyImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, n->img, VK_IMAGE_LAYOUT_GENERAL, nc, c);
    vka_barrier(cb);
    VkImage oi = im->img; vka_imem od = im->m; void *ov = im->views; uint64_t ob = im->bytes;
    im->img = n->img; im->m = n->m; im->views = NULL; im->usage = n->usage; im->cflags = n->cflags; im->nvf = n->nvf; memcpy(im->vf, n->vf, sizeof im->vf); im->bytes = n->bytes; im->fl = n->fl;   // (the new image's list whole: its learned formats too, need among them)
    n->img = oi; n->m = od; n->views = ov; n->bytes = ob; g_img_bytes -= ob;
    if (im->holds) { n->zold = im->zold; im->zold = n; }
    else vka_retire(vka_fence_last() + 1, img_destroy, n);
    // Views made of the old image are gone with it: the recording memo (g_tgen) and the registered pool slots that name the image are made again
    atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release); tex_epoch_bump();
    int named = (int)redirty_ids(im);
    static _Atomic int k; if (atomic_fetch_add(&k, 1) < 16)
        VLOG("texture serial %llu %ux%u format %#x (VkFormat %d) flags %#x: bound as a shader image %s, remade with storage use%s (content copied, %d texture IDs rewritten)",
             (unsigned long long)im->serial, im->w, im->h, im->d.format, im->f.vk, im->d.flags, listed ? "without the image flag" : "through a view in another format", listed ? "" : " and that format in its list", named);
    return 1;
}

// A shader-image binding's view format need, when it is another uncompressed format of im's texel size that im's format list lacks: the pair is learned for every size of
// image-intent textures (vl_formats), and need is returned for the caller to remake im with it (img_storage_upgrade). UNDEFINED: none needed, or the pair cannot be listed
static VkFormat img_view_learn_fmt(VkFormat need, vka_img *im) {
    if (!need || need == im->f.vk || im->f.kind > 2 || compressed(&im->f)) return VK_FORMAT_UNDEFINED;
    pthread_mutex_lock(&g_tmu); int listed = img_lists(im, need); pthread_mutex_unlock(&g_tmu);
    if (listed) return VK_FORMAT_UNDEFINED;
    pthread_mutex_lock(&g_vlmu);
    int ok = vl_pair_ok(im->f.vk, need);
    if (ok && vl_learn(im->f.vk, need, 0, 0))
        VLOG("image VkFormat %d (NVN %#x, %ux%u) bound as a shader image through a view as VkFormat %d: learned for image-intent textures of that format at every size", im->f.vk, im->d.format, im->w, im->h, need);
    pthread_mutex_unlock(&g_vlmu);
    return ok ? need : VK_FORMAT_UNDEFINED;
}
static vka_fmt view_fmt(const treg_ent *e, const vka_img *im) {   // the format texture e is viewed in: its texture view's, else its own
    vka_fmt f; const view_t *v = e->has_v ? &e->v : NULL;
    if (!vka_fmt_of(v && v->set_format ? v->format : e->t.d.format, &f)) f = im->f;
    return f;
}
static VkFormat img_view_learn(const treg_ent *e, vka_img *im) { return img_view_learn_fmt(view_fmt(e, im).vk, im); }

// A texture whose pool was finalized since it was registered, and not initialized again over the same bytes, is not made or read: the game may have unmapped its
// storage and the pool object (Mario Kart World on the phone, m22 / m23). Its ID gets the null view: sampling a texture of a finalized pool is undefined in NVN, and an ID
// registered again is dirty again. pgen 0: its pool was not live at the registration (registered before the pool's Initialize, or after its Finalize): not dead by this
// test, but storage_mode makes it zero texels while the pool is not live. The caller holds nvn_pool_use from this check until the image is made and uploaded
static int treg_dead(int id, const treg_ent *e) {
    int dead = e->t.pool && e->pgen && !nvn_pool_registration_live(&e->t, e->pgen);
    if (dead) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("texture ID %d (serial %llu, storage %p): its pool %p was finalized after the registration: null view", id, (unsigned long long)e->t.serial, (void *)e->t.mem, (const void *)e->t.pool); }
    return dead;
}
static void release_view_locked(vka_img *im) {
    if (!im) return;
    im_unhold_locked(im);
    if (im->refs > 1) im->refs--;
    else unref_locked(im);
}
// Ocarina's baked lighting: single-mip BC5 maps and three-layer BC6H/BC7 arrays of varying sizes. DM_VK_OOT_LIGHT_ATLAS_PREFETCH=1 (live, default 0) prepares them when their
// sampled pool slots are written, so indirect reads have an image at the first use
static int oot_light_atlas(const treg_ent *e) {
    const nvn_texdesc *d = &e->t.d;
    if (e->img || !e->t.mem || (d->flags && d->flags != NVN_TEXTURE_FLAGS_IMAGE) || d->levels != 1 || d->samples > 1) return 0;
    if (d->format == NVN_FORMAT_RGTC2_UNORM && d->target == NVN_TEXTURE_TARGET_2D && d->depth == 1) return 1;
    return d->target == NVN_TEXTURE_TARGET_2D_ARRAY && d->depth == 3 && (d->format == NVN_FORMAT_BPTC_UFLOAT || d->format == NVN_FORMAT_BPTC_UNORM);
}
static void write_tex(int id, VkCommandBuffer cb, uint64_t fence, VkWriteDescriptorSet *w, VkDescriptorImageInfo *ii, uint64_t *serial, int *did_gpu) {   // caller holds g_tmu; it is let go while the image is made. serial: the image's (0: the null view)
    treg_ent ent = *treg_lookup(id), *e = &ent;
    if (e->img && VKA_ENV("DM_VK_IMG_UPGRADE", 1)) e->t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;   // an image registration is image intent (nvn_mtl.m image_prepare), with or without the texture's IMAGE flag
    // DM_VK_EAGER_TEX=1: the slot's image is made here (and uploaded) when it is not made yet. A texture a shader reads only through the pool (a bindless handle from a
    // record in a storage buffer, as agl / gsys lit materials read their lightmaps) has no other first use, and a slot written while its image is not made stays the null
    // view (reads 0) until something rewrites it (Ocarina of Time's lightmaps: black walls in Link's house). Default 0, only an image already made is named: making one for
    // every registered texture made an image of every texture the game holds in its pools, kept while the pool lives (vka_tex_prune_locked), on top of the pools themselves:
    // Ocarina of Time 6,000 images and 3.1-3.6 GiB of them in Link's house instead of 1,400 and 1.6 GiB, up to 4.5 GiB on a roam, and Android's low-memory killer closed it
    // (docs/reference/rendering.md "Textures read only through the pool were never made", issue #97). Open: make such a texture at its first read through the pool
    // A slot the GPU read through the pool while it held the null view (PFB_WANT, "Texture pool reads") is made here as a first use: the image the read asked for
    int want = g_pfb_st && (g_pfb_st[id] & PFB_WANT), eager = want || VKA_ENV("DM_VK_EAGER_TEX", PVR_NO_POOL_FB);
    if (!eager && !strcmp(DM_GAME_ID, "0400486024DEC000") && VKA_ENV("DM_VK_OOT_LIGHT_ATLAS_PREFETCH", 0) && oot_light_atlas(e)) eager = 1;
    if (want) g_pfb_st[id] &= (uint8_t)~PFB_WANT;
    // DM_VK_POOL_PREWARM: a slot whose image is not made yet looks its texture up in the list of earlier runs' pool reads; a pool read's texture is added (ppw_*)
    smap_ent *pse = e->t.serial ? map_get(e->t.serial) : NULL;
    int ppw = g_pfb_st && !e->img && VKA_ENV("DM_VK_POOL_PREWARM", 1), pre = ppw && !eager && e->t.serial && !(pse && pse->im) && ppw_any();
    vka_img *im = NULL;
    if (eager || pre) {
        pthread_mutex_unlock(&g_tmu);
        nvn_pool_use(1);
        int dead = treg_dead(id, e);
        uint64_t k = ppw && (want || pre) && !dead ? ppw_key(&e->t) : 0;
        if (k) { pthread_mutex_lock(&g_ppwmu); if (ppw_touch(k, want) && pre) { eager = 1; g_ppw_made++; } pthread_mutex_unlock(&g_ppwmu); }
        if (eager) {
            g_first_sampled = !e->img;   // (a texture ID in the sampled table: a first use here is a sample, storage_sampled_content / nvn2_sampled_content)
            im = dead ? NULL : tex_get(&e->t, cb, fence ? fence : vka_fence_last() + 1);
            if (im && did_gpu) *did_gpu = 1;
            g_first_sampled = 0;
        }
        nvn_pool_use(0);
    } else {
        smap_ent *entry = e->t.serial ? map_get(e->t.serial) : NULL;
        im = entry ? entry->im : NULL;
        if (im) hold_view_locked(im, fence);
        pthread_mutex_unlock(&g_tmu);
    }
    // (img_storage_upgrade runs without nvn_pool_use: it copies image to image and never reads the storage)
    int own = im && e->img && im->m.z, writable = !e->img || vka_tex_own(im, cb);   // (shaders write it: memory of its own first)
    if (own && did_gpu) *did_gpu = 1;
    if (im && e->img && writable && !(im->usage & VK_IMAGE_USAGE_STORAGE_BIT)) { pthread_mutex_lock(&g_tmu); img_storage_upgrade(im, cb, VK_FORMAT_UNDEFINED); pthread_mutex_unlock(&g_tmu); if (did_gpu) *did_gpu = 1; }
    if (im && e->img && writable) { VkFormat need = img_view_learn(e, im); if (need) { pthread_mutex_lock(&g_tmu); img_storage_upgrade(im, cb, need); pthread_mutex_unlock(&g_tmu); if (did_gpu) *did_gpu = 1; } }
    VkImageView view = (im && writable && !treg_dead(id, e)) ? view_of(e, im, -1, 0, VK_FORMAT_UNDEFINED) : VK_NULL_HANDLE;
    if (!view) view = g_null_view;
    *serial = view != g_null_view && im ? im->serial : 0;
    pthread_mutex_lock(&g_tmu);
    if (g_pfb_st && !e->img) {   // (whether the slot holds the null view: a pool read of it asks for its image, pfb_hit)
        if (view == g_null_view) g_pfb_st[id] |= PFB_NULL; else g_pfb_st[id] &= (uint8_t)~PFB_NULL;
        if (want && im) { im->pool_read = 1; g_pfb_made++; g_pfb_made_b += im->bytes; if (g_pfb_st[id] & PFB_MADE) g_pfb_again++; g_pfb_st[id] |= PFB_MADE; }   // (again: an ID whose image a read made before, evicted since)
    }
    if (im && view != g_null_view) im->pool_named = 1;   // (a storage slot too: slots_clear_locked)
    if (im && e->img && writable) { pthread_mutex_unlock(&g_tmu); vka_img_written(im); pthread_mutex_lock(&g_tmu); }   // an image registration: shaders write it (vka_tex_id_view)
    release_view_locked(im);
    *ii = (VkDescriptorImageInfo){VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    *w = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_set, .dstBinding = e->img ? 2 : 0, .dstArrayElement = (uint32_t)id, .descriptorCount = 1,
                                .descriptorType = e->img ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = ii};
}

// ---------- What each slot of the pool tables holds ----------
// The pool tables (set 1: the sampled table, binding 0, and the image table, binding 2) are one update-after-bind set that every command buffer in flight reads.
// UPDATE_UNUSED_WHILE_PENDING lets a slot be written while command buffers are pending only when none of them uses it; a shader that reads texture ID i through the pool
// (a bindless handle from memory: GPU-driven materials) uses slot i, and the host cannot know which IDs a pending part reads. Until 2026-11-10 every direct binding of a
// texture (id_view, at each draw or dispatch that named it) wrote its slot with the view in that binding's shape and class: a compute pass that binds a texture as a
// storage image in another format, or a shader that samples it as another type, wrote another view into the slot than a draw before it, and back again at the next
// binding of the first kind, while the parts recorded before were already on the GPU reading that slot. With GPU waits on, Mario Kart World 1.8.0's frames alternate
// between queue 1's render parts and queue 6's compute parts up to six times, each handed to the queue as soon as it is recorded (the GPU idles, so it runs each part
// while the next one, of the other queue, is recorded and rewrites the slots the running one reads). Now a slot holds one view: the texture's own (its registration's
// type, format and range: what write_tex writes at a submission's start), written only when it changes (a first image, an image made again); a binding's own view goes
// only into that draw's descriptors. g_sv: the view each slot was last written with and its image's serial (under g_tmu; a view handle may be reused once its image is
// gone, a serial never is). DM_VK_POOL_SLOT_BIND=1 (live) writes the binding's view as before
static vkps g_sv[3];   // bindings 0 (sampled) and 2 (images) (vka_poolslot.h)
static uint64_t g_slot_bindw;   // slots written with a binding's own view (DM_VK_POOL_SLOT_BIND=1)
void vka_tex_slot_counts(uint64_t *writes, uint64_t *changes) { pthread_mutex_lock(&g_tmu); *writes = g_sv[0].writes + g_sv[2].writes; *changes = g_sv[0].changes + g_sv[2].changes; pthread_mutex_unlock(&g_tmu); }
// Slot id of binding b will hold v: 1 = write it (another view than it holds, or not known yet), 0 = it holds v already. why: 1 a binding, 2 a submission's start
static int slot_put_locked(int b, int id, VkImageView v, uint64_t serial, int why) {
    if (b < 0 || b > 2 || id <= 0 || !v) return v != VK_NULL_HANDLE;
    const void *old = NULL;
    if (!vkps_put(&g_sv[b], (uint32_t)id, (const void *)v, serial, &old)) return 0;
    if (old) vka_qtrace(QT_SLOT, (uint64_t)why, 0, (uint64_t)(uintptr_t)old, (uint32_t)b, (uint32_t)id, 0, 0, (const volatile void *)v);
    return 1;
}
// A slot that names an image and gets another one whose first content is not on the GPU yet (DM_VK_POOL_SWAP_LATE, live, default 1; Asterwake 7e0ee4bb, a9b4e681,
// 8676f59e). Every part on the GPU reads the pool set when it runs, so a part recorded before the one that holds the new image's first content samples it unwritten:
// black, neon or missing lighting for a frame (Ocarina of Time's baked-lighting atlases in Zora's Domain, re-registered every 14-18 frames). The prepare leaves such a slot
// on the image it names (kept alive: zomb_keep_locked) and marks the ID dirty again until those parts are done, at most LATE_FRAMES frames; nothing waits.
// The old image is looked for in the map, among the zombies, and (DM_VK_POOL_SWAP_LATE_LIVE, live, default 1) among the live pool-named images: a re-registration lets
// the old serial's map entry go while the image lives on. Caller holds g_tmu. 0 = write now, 1 = put off (caller re-dirties), 2 = put off earlier in this prepare.
// shortcut: 64 IDs at a time, more are written at once; raise it if a game moves more textures in one frame
static struct { int id; uint64_t old, ser, frame, prep; } g_late[64]; static int g_nlate; static uint64_t g_late_n, g_late_gaveup, g_prep_n;
static int slot_late_locked(int id, uint64_t serial) {
    int k = 0; while (k < g_nlate && g_late[k].id != id) k++;
    if (k < g_nlate && g_late[k].prep == g_prep_n) return 2;
    uint64_t old = vkps_serial(&g_sv[0], (uint32_t)id), done = vka_done(), fr = vka_frame();
    smap_ent *se = map_get(serial); vka_img *im = se ? se->im : NULL;
    int late = im && vkps_late(old, serial, im->first_fence, done), on = VKA_ENV("DM_VK_POOL_SWAP_LATE", 1) != 0;
    if (late && on && k == g_nlate) {   // only when the old image is still there to read and has the new one's shape (else the ID went to another texture: written at once)
        vka_img *o = NULL; smap_ent *os = map_get(old); if (os) o = os->im;
        for (int z = 0; !o && z < g_nzomb; z++) if (g_zomb[z].im->serial == old) o = g_zomb[z].im;
        int live_scan = VKA_ENV("DM_VK_POOL_SWAP_LATE_LIVE", 1);
        for (int i = 0; !o && live_scan && i < g_nlive; i++) if (g_live[i]->serial == old && g_live[i]->pool_named && !g_live[i]->par) o = g_live[i];
        int same = o && o->d.format == im->d.format && o->d.target == im->d.target && o->d.width == im->d.width && o->d.height == im->d.height &&
                   o->d.depth == im->d.depth && o->d.levels == im->d.levels && !img_pool_dead(o);
        if (!same) return 0;
    }
    if (k < g_nlate) {   // put off at an earlier prepare
        if (g_late[k].ser != serial) { g_late[k].ser = serial; g_late[k].frame = fr; }   // (registered again meanwhile: the wait is for this image's content now)
        if (late && on && fr < g_late[k].frame + LATE_FRAMES) { g_late[k].prep = g_prep_n; return 1; }
        if (late) g_late_gaveup++;
        g_late[k] = g_late[--g_nlate];
        return 0;
    }
    if (!late || !on || g_nlate >= 64) return 0;
    g_late[g_nlate].id = id; g_late[g_nlate].old = old; g_late[g_nlate].ser = serial; g_late[g_nlate].frame = fr; g_late[g_nlate++].prep = g_prep_n;
    uint64_t n = ++g_late_n;
    if (n <= 4 || !(n & (n - 1))) VLOG("pool slot %d: a new image (serial %llu, %ux%u format %#x) replaces serial %llu while fences %llu to %llu are not done: written once they are (%llu so far, %llu written after %d frames anyway; %llu images kept past their release; DM_VK_POOL_SWAP_LATE=0 writes at once)",
                                       id, (unsigned long long)serial, im->w, im->h, im->d.format, (unsigned long long)old, (unsigned long long)(done + 1), (unsigned long long)(im->first_fence - 1), (unsigned long long)n, (unsigned long long)g_late_gaveup, LATE_FRAMES, (unsigned long long)g_zomb_n);
    return 1;
}
// The slots that still name a view of an image destroyed now get the null descriptor (DM_VK_POOL_REL_NULL, live, default 1; Asterwake 2.0.0 slots_clear_locked): kept,
// they named freed memory, and a pool read of one lost the device on a GPU whose reads of unmapped memory fault (Mali-G715). The image stayed ZOMB_FRAMES past its release,
// so a slot written meanwhile names another view and is left alone. Not on Qualcomm's own driver, which crashes on null image views. v: the dying images' views, sorted here
static int view_cmp(const void *a, const void *b) { uintptr_t x = *(const uintptr_t *)a, y = *(const uintptr_t *)b; return x < y ? -1 : x > y; }
static void slots_clear_locked(uintptr_t *v, int n) {
    static uint64_t total[3]; static const VkDescriptorImageInfo none = {.imageLayout = VK_IMAGE_LAYOUT_GENERAL};
    enum { BATCH = 64 }; VkWriteDescriptorSet w[BATCH]; int nw = 0; uint64_t before = total[0] + total[2], seen = 0;
    #define VBIT(p) (1ull << ((((p) >> 4) * 0x9E3779B97F4A7C15ull) >> 58))
    for (int i = 0; i < n; i++) seen |= VBIT(v[i]);   // (most slots are passed over by this alone)
    qsort(v, (size_t)n, sizeof *v, view_cmp);
    for (int b = 0; b <= 2; b += 2) for (uint32_t id = 1; id < g_sv[b].n; id++) {
        uintptr_t s = (uintptr_t)g_sv[b].e[id].v;
        if (!s || !(seen & VBIT(s)) || !bsearch(&s, v, (size_t)n, sizeof *v, view_cmp)) continue;
        vkps_clear(&g_sv[b], id); total[b]++;
        const treg_ent *te = !b && g_pfb_st ? treg_lookup((int)id) : NULL; if (te && !te->img) g_pfb_st[id] |= PFB_NULL;   // (a read of it asks for the image)
        w[nw++] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_set, .dstBinding = (uint32_t)b, .dstArrayElement = id, .descriptorCount = 1,
                                         .descriptorType = b ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &none};
        if (nw == BATCH) { vk.vkUpdateDescriptorSets(V.dev, (uint32_t)nw, w, 0, NULL); nw = 0; }
    }
    #undef VBIT
    if (nw) vk.vkUpdateDescriptorSets(V.dev, (uint32_t)nw, w, 0, NULL);
    uint64_t now = total[0] + total[2];
    if (now != before && (now <= 4 || (now ^ before) > before)) VLOG("pool slots of destroyed images: null descriptors written (%llu sampled, %llu storage so far; DM_VK_POOL_REL_NULL=0 leaves them)", (unsigned long long)total[0], (unsigned long long)total[2]);
}
// The images kept past their release whose frames are over and whose slot no put-off write waits on: destroyed once the parts recorded so far are done
static void zomb_poll_locked(void) {
    uint64_t fr = vka_frame();
    static uintptr_t *gv; static int gvcap; int ngv = 0;   // the views of the images let go here (slots_clear_locked)
    int clear = g_set && V.null_desc && V.driver_id != VK_DRIVER_ID_QUALCOMM_PROPRIETARY && VKA_ENV("DM_VK_POOL_REL_NULL", 1);
    for (int i = 0; i < g_nzomb;) {
        vka_img *im = g_zomb[i].im; int held = fr < g_zomb[i].frame + ZOMB_FRAMES;
        for (int k = 0; k < g_nlate && !held; k++) held = g_late[k].old == im->serial;
        if (held) { i++; continue; }
        if (clear) for (view_ent *e = im->views; e; e = e->next) {
            if (ngv == gvcap) { int n = gvcap ? gvcap * 2 : 256; uintptr_t *a = realloc(gv, (size_t)n * sizeof *a); if (!a) break; gv = a; gvcap = n; }
            gv[ngv++] = (uintptr_t)e->v;
        }
        uint64_t f = vka_fence_last() + 1; if (f < im->last_fence) f = im->last_fence;
        vka_retire(f, img_destroy, im);
        g_zomb[i] = g_zomb[--g_nzomb];
    }
    if (ngv) slots_clear_locked(gv, ngv);
}
// ---------- Per-draw lookups (vka_draw.c) ----------
// A shader's binding names the shape it samples (dim: SPIR-V Dim, array, multisample, sampled type): the view is made in that shape when the image allows it, else none
static int dim_view_type(uint8_t dim) {
    int a = (dim & DMSH_VK_DIM_ARRAY) != 0;
    switch (dim & DMSH_VK_DIM_MASK) {
    case 0: return a ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
    case 1: return a ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    case 2: return VK_IMAGE_VIEW_TYPE_3D;
    case 3: return a ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
    default: return -1;
    }
}
static VkImageView id_view(int id, VkCommandBuffer cb, uint8_t dim, int storage, vka_img **imo, VkFormat force, int *clso, int *nearest);
VkImageView vka_tex_id_view(int id, VkCommandBuffer cb, uint8_t dim, int storage, VkImageLayout *layout) {
    if (layout) *layout = VK_IMAGE_LAYOUT_GENERAL;
    return id_view(id, cb, dim, storage, NULL, VK_FORMAT_UNDEFINED, NULL, NULL);
}
static int in_fb(const vka_img *im) { for (int i = 0; i < g_nfb; i++) if (g_fb_im[i] == im) return 1; return 0; }   // (a view of a pass's own target is cut to its other levels: view_of)
// Texture ID id stands for an image the open pass draws into (any level): 1 = colour attachment, 2 = depth / stencil attachment, 0 = neither. A draw sampling it after a
// game barrier inside the pass (or sampling depth after SetRenderTargets continued the pass) needs the pass ended first (vka_draw.c). An ID whose image is not made yet is
// not one (the pass's attachments were made when it opened; make_images ends the pass for a new one anyway)
int vka_tex_id_in_pass(int id) {
    if (!g_nfb || id <= 0) return 0;
    pthread_mutex_lock(&g_tmu);
    int r = 0;
    const treg_ent *te = treg_lookup(id);
    if (te->t.serial) { smap_ent *e = map_get(te->t.serial); if (e && e->im && in_fb(e->im)) r = e->im->f.kind >= 3 ? 2 : 1; }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
// Same-pass feedback (vka_draw.c fb_snap): of the n texture IDs ids, each whose sampled view starts at a level the draw renders (images ims at levels lvs, nt of them; ims NULL:
// the open pass's attachments) gets that image in hit[k] and the level in hlv[k], else NULL; the count. A view starting below the attached level is cut by view_of instead
int vka_tex_ids_feedback(const int *ids, int n, vka_img *const *ims, const uint32_t *lvs, int nt, vka_img **hit, uint32_t *hlv) {
    if (!ims) { ims = g_fb_im; lvs = g_fb_lv; nt = g_nfb; }
    int c = 0;
    pthread_mutex_lock(&g_tmu);
    for (int k = 0; k < n; k++) {
        hit[k] = NULL; int id = ids[k];
        const treg_ent *e = id > 0 ? treg_lookup(id) : NULL; smap_ent *s = e && e->t.serial ? map_get(e->t.serial) : NULL;
        if (!s || !s->im) continue;
        vka_img *im = s->im;
        uint32_t l0 = e->has_v && e->v.set_levels ? e->v.base_level : 0;
        if (im->vtrack && l0 < im->vmin) l0 = im->vmin;
        l0 = l0 < im->base ? 0 : l0 - im->base;   // (as view_of)
        for (int i = 0; i < nt; i++) if (ims[i] == im && lvs[i] == l0) { hit[k] = im; hlv[k] = l0; c++; break; }
    }
    pthread_mutex_unlock(&g_tmu);
    return c;
}
// Texture ID id's sampled view of shape dim over im instead of its own image (a feedback snapshot of the same shape); VK_NULL_HANDLE = none
VkImageView vka_tex_id_view_on(int id, uint8_t dim, vka_img *im) {
    pthread_mutex_lock(&g_tmu);
    if (id <= 0 || !treg_lookup(id)->t.serial) { pthread_mutex_unlock(&g_tmu); return VK_NULL_HANDLE; }
    treg_ent e = *treg_lookup(id);
    pthread_mutex_unlock(&g_tmu);
    int vt = dim_view_type(dim);
    if (vt < 0) return VK_NULL_HANDLE;
    vka_dc_note_read(im, im->aspect);
    return view_of(&e, im, vt, 0, VK_FORMAT_UNDEFINED);
}
// The plane a texture ID of a depth / stencil image reads, as view_of picks its view's aspect: VKDS_STENCIL for a stencil-mode texture or view or an image without depth,
// else VKDS_DEPTH; VKDS_BOTH when not known (vka_draw.c's pass feedback rule, vka_dsplanes.h)
int vka_tex_id_ds_planes(int id) {
    int r = VKDS_BOTH;
    pthread_mutex_lock(&g_tmu);
    const treg_ent *e = treg_lookup(id);
    if (e->t.serial) {
        smap_ent *s = map_get(e->t.serial);
        if (s && s->im && s->im->aspect != VK_IMAGE_ASPECT_COLOR_BIT)
            r = e->t.stencil || (e->has_v && e->v.set_dsmode && e->v.dsmode) || !(s->im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VKDS_STENCIL : VKDS_DEPTH;
    }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
typedef struct { int id; uint8_t dim, cls; uint32_t ver, gen; vka_img *im; VkImageView v; uint64_t fence; int nearest; } vmemo;   // cls: the view class (ours); fence: the submission the memo was borrowed for (upstream)
static vmemo g_vm[2048]; static struct { int id; uint32_t ver; VkSampler s; } g_sm[3][512];
static inline vmemo *vm_slot(int id, uint8_t dim) { return &g_vm[((unsigned)id * 7u + dim) & 2047]; }
static inline int vm_hit(const vmemo *m, int id, uint8_t dim) {
    return m->id == id && m->dim == dim && g_tver && m->ver == atomic_load_explicit(&g_tver[id], memory_order_acquire) && m->gen == atomic_load_explicit(&g_tgen, memory_order_acquire) && !in_fb(m->im);
}
int vka_tex_id_in_pass_rec(int id, uint8_t dim) {
    if (!g_nfb || id <= 0) return 0;
    if (id < (1 << 20) && VKA_ENV("DM_VK_TEX_MEMO", 1)) {
        const vmemo *m = vm_slot(id, dim);
        if (m->id == id && m->dim == dim && g_tver && m->ver == atomic_load_explicit(&g_tver[id], memory_order_acquire) && m->gen == atomic_load_explicit(&g_tgen, memory_order_acquire) && m->im)
            return in_fb(m->im) ? (m->im->f.kind >= 3 ? 2 : 1) : 0;
    }
    return vka_tex_id_in_pass(id);
}
// vka_tex_id_view for the recording thread (one thread at a time: the replay worker, or the submitting thread inline), with the memo; storage images take the full path
static VkImageView view_rec(int id, VkCommandBuffer cb, uint8_t dim, int storage, VkImageLayout *layout, int *nearest) {
    if (layout) *layout = VK_IMAGE_LAYOUT_GENERAL;
    if (storage || id <= 0 || id >= (1 << 20) || !VKA_ENV("DM_VK_TEX_MEMO", 1)) return id_view(id, cb, dim, storage, NULL, VK_FORMAT_UNDEFINED, NULL, nearest);
    vmemo *m = vm_slot(id, dim);
    if (vm_hit(m, id, dim)) {
        m->im->sampled_read = 1; if (m->im->par) m->im->par->sampled_read = 1;
        vka_dc_note_read(m->im, m->im->aspect);
        if (g_tex_fence && m->fence == g_tex_fence) { *nearest = m->nearest; return m->v; }
        // The previous fence may already have retired the image. Recheck
        // the memo under the lock before borrowing it for a new submission.
        pthread_mutex_lock(&g_tmu);
        if (vm_hit(m, id, dim)) {
            uint64_t f = g_rec_active ? g_rec_frame : vka_frame();
            if (m->im->last_frame != f) m->im->last_frame = f;
            uint64_t fence = g_tex_fence ? g_tex_fence : vka_fence_last() + 1;
            if (g_rec_active && g_rec_fence > fence) fence = g_rec_fence;
            if (m->im->last_fence < fence) m->im->last_fence = fence;
            m->fence = fence;
            pthread_mutex_unlock(&g_tmu);
            *nearest = m->nearest; return m->v;
        }
        pthread_mutex_unlock(&g_tmu);
    }
    uint32_t gen = atomic_load_explicit(&g_tgen, memory_order_acquire), ver = g_tver ? atomic_load_explicit(&g_tver[id], memory_order_acquire) : 0;
    vka_img *im = NULL; int cls = 0; VkImageView v = id_view(id, cb, dim, 0, &im, VK_FORMAT_UNDEFINED, &cls, nearest);
    if (im) {
        vka_dc_note_read(im, im->aspect);   // (the memo's hit notes it too: a miss was not seen by the DM_VK_STORE_DC tracker)
        uint64_t f = g_rec_active ? g_rec_frame : vka_frame(), fn = g_rec_active ? g_rec_fence : vka_fence_use();
        if (im->last_frame != f) im->last_frame = f;
        if (im->last_fence < fn) im->last_fence = fn;   // (only raised: the fence holds the image for the submissions using it)
    }
    if (v && im && g_tver && !in_fb(im)) *m = (vmemo){id, dim, (uint8_t)cls, ver, gen, im, v, g_tex_fence, *nearest};
    return v;
}
VkImageView vka_tex_id_view_rec(int id, VkCommandBuffer cb, uint8_t dim, int storage, VkImageLayout *layout) {
    int nearest = 0; return view_rec(id, cb, dim, storage, layout, &nearest);
}
// the same read through sampler ID sid (0: not known), whose pinned level a view of the open pass's own target follows (fb_view_levels).
// Such a view is never memoized (above), so the memo needs no sampler
VkImageView vka_tex_id_view_samp_rec(int id, int sid, VkCommandBuffer cb, uint8_t dim, int storage, VkImageLayout *layout, int *nearest) {
    t_view_sid = sid; VkImageView v = view_rec(id, cb, dim, storage, layout, nearest); t_view_sid = 0;
    return v;
}
int vka_tex_id_pending_rec(int id, uint8_t dim) {   // 0 at once when the memo holds the ID (its image was made)
    if (id > 0 && id < (1 << 20) && VKA_ENV("DM_VK_TEX_MEMO", 1) && vm_hit(vm_slot(id, dim), id, dim)) return 0;
    return vka_tex_id_pending(id);
}
int vka_tex_id_peek_rec(int id, uint8_t dim, VkImageView *vo, int *clso, int *in_pass_o, vka_img **imo) {
    if (id <= 0 || id >= (1 << 20) || !g_tver || !VKA_ENV("DM_VK_TEX_MEMO", 1)) return 0;
    vmemo *m = vm_slot(id, dim);
    if (m->id != id || m->dim != dim || !m->im || !m->v || m->nearest ||   // nearest: the sampler must change too, the full path does it
        m->ver != atomic_load_explicit(&g_tver[id], memory_order_acquire) ||
        m->gen != atomic_load_explicit(&g_tgen, memory_order_acquire))
        return 0;
    int ip = g_nfb && in_fb(m->im) ? (m->im->f.kind >= 3 ? 2 : 1) : 0;
    *in_pass_o = ip;
    *clso = m->cls;
    if (imo) *imo = m->im;
    if (!ip) {
        m->im->sampled_read = 1; if (m->im->par) m->im->par->sampled_read = 1;
        vka_dc_note_read(m->im, m->im->aspect);
        uint64_t f = g_rec_active ? g_rec_frame : vka_frame(), fn = g_rec_active ? g_rec_fence : vka_fence_use();
        if (m->im->last_frame != f) m->im->last_frame = f;
        if (m->im->last_fence < fn) m->im->last_fence = fn;   // (only raised, as above)
        *vo = m->v;
    } else {
        *vo = VK_NULL_HANDLE;
    }
    return 1;
}
static VkSampler samp_id(int id, int variant);
VkSampler vka_samp_id_rec(int id, int variant) {
    if (id <= 0 || id >= 4096 * 4 || !g_sver || !VKA_ENV("DM_VK_TEX_MEMO", 1)) return samp_id(id, variant);
    uint32_t ver = atomic_load_explicit(&g_sver[id], memory_order_acquire);
    typeof(g_sm[0][0]) *m = &g_sm[variant][id & 511];
    if (m->id == id && m->ver == ver && m->s) return m->s;
    VkSampler sp = samp_id(id, variant);
    m->id = id; m->ver = ver; m->s = sp;
    return sp;
}
// The format of the same texel size and channel layout in numeric class cls (0 float / unorm, 1 uint, 2 sint) for a view that reads a texture as another class, else UNDEFINED
static VkFormat class_twin(VkFormat v, int cls) {
    static const struct { VkFormat f[3]; } t[] = {
        {{VK_FORMAT_R8_UNORM, VK_FORMAT_R8_UINT, VK_FORMAT_R8_SINT}}, {{VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8_SINT}},
        {{VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_SINT}},
        {{VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16_UINT, VK_FORMAT_R16_SINT}}, {{VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16_SINT}},
        {{VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_SINT}},
        {{VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT}}, {{VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32_SINT}},
        {{VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT}},
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) for (int c = 0; c < 3; c++) if (t[i].f[c] == v) return t[i].f[cls];
    if (v == VK_FORMAT_R16_UNORM || v == VK_FORMAT_R16_SNORM) return cls == 1 ? VK_FORMAT_R16_UINT : cls == 2 ? VK_FORMAT_R16_SINT : VK_FORMAT_UNDEFINED;
    if (v == VK_FORMAT_R16G16_UNORM || v == VK_FORMAT_R16G16_SNORM) return cls == 1 ? VK_FORMAT_R16G16_UINT : cls == 2 ? VK_FORMAT_R16G16_SINT : VK_FORMAT_UNDEFINED;
    return VK_FORMAT_UNDEFINED;
}
// The Vulkan format texture ID id is viewed in (its texture view's, else its own), UNDEFINED for none. Not its image's: textures of one memory and shape share an image made in
// the first one's format, so an image's own format can be another texture's (Ocarina of Time's RGB9E5 upscaler input lives in a B10G11R11 image; vka_draw.c NDSR)
VkFormat vka_tex_id_vkfmt(int id) {
    pthread_mutex_lock(&g_tmu);
    VkFormat r = VK_FORMAT_UNDEFINED;
    const treg_ent *e = treg_lookup(id);
    if (id > 0 && e->t.serial) {
        vka_fmt f;
        if (vka_fmt_of(e->has_v && e->v.set_format ? e->v.format : e->t.d.format, &f)) r = f.vk;
    }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
// The numeric class of the format texture ID id is viewed in (its texture view's, else its own): 1 uint, 2 sint, 0 float / normalized / depth / none. A compute shader's float
// storage image bound to an integer one is retyped (vka_draw.c img_masks, vka_shader_img_module) instead of reading it through a float view of the same size (class_twin)
int vka_tex_id_class(int id) {
    pthread_mutex_lock(&g_tmu);
    int r = 0;
    const treg_ent *e = treg_lookup(id);
    if (id > 0 && e->t.serial) {
        vka_fmt f;
        if (vka_fmt_of(e->has_v && e->v.set_format ? e->v.format : e->t.d.format, &f)) r = f.kind == 1 ? 1 : f.kind == 2 ? 2 : 0;
    }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
// vka_tex_id_class for the recording thread: a memo by ID, valid while the ID was not registered again (its version: the class is its registration's format); the draws ask it for each texture they bind (vka_draw.c tex_masks, img_retype)
int vka_tex_id_class_rec(int id) {
    static struct { int id; uint32_t ver; int cls; } m[2048];
    if (id <= 0 || id >= (1 << 20) || !g_tver) return vka_tex_id_class(id);
    uint32_t ver = atomic_load_explicit(&g_tver[id], memory_order_acquire);
    typeof(m[0]) *e = &m[(unsigned)id & 2047];
    if (e->id == id && e->ver == ver) return e->cls;
    int c = vka_tex_id_class(id);
    e->id = id; e->ver = ver; e->cls = c;
    return c;
}
// The replay's own storage view of texture ID id's image as R32_UINT, its texels' 32-bit words (a 4-byte colour format without storage use of its own: B10G11R11 on
// Qualcomm's driver), for a host pass that packs the texels itself (vka_draw.c ndsr_fsr). The image's format list learns R32_UINT (remade once, as for a game's own R32_UINT
// view); the bindless table is not written. VK_NULL_HANDLE when the format is not of 4-byte texels or the view cannot be made
VkImageView vka_tex_id_view_bits(int id, VkCommandBuffer cb, VkImageLayout *layout) {
    if (layout) *layout = VK_IMAGE_LAYOUT_GENERAL;
    return id_view(id, cb, 1, 1, NULL, VK_FORMAT_R32_UINT, NULL, NULL);   // (dim 1: 2D)
}
static VkImageView id_view(int id, VkCommandBuffer cb, uint8_t dim, int storage, vka_img **imo, VkFormat force, int *clso, int *nearest) {
    int writes = wbf_view_writes(storage); storage &= VKA_VIEW_STORAGE;   // (VKA_VIEW_RO: a shader image the shader only reads)
    pthread_mutex_lock(&g_tmu);
    const treg_ent *te = treg_lookup(id);
    if (id <= 0 || !te->t.serial) { pthread_mutex_unlock(&g_tmu); return VK_NULL_HANDLE; }
    treg_ent e = *te, e0 = e;   // (e0: the registration as it is, for the slot's own view)
    if (storage && VKA_ENV("DM_VK_IMG_UPGRADE", 1)) e.t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;   // bound to an image slot: image intent (img_storage_upgrade)
    pthread_mutex_unlock(&g_tmu);
    nvn_pool_use(1);
    g_first_sampled = !storage;
    uint64_t fence = g_tex_fence ? g_tex_fence : vka_fence_last() + 1;
    vka_img *im = treg_dead(id, &e) ? NULL : tex_get(&e.t, cb, fence);
    g_first_sampled = 0;
    nvn_pool_use(0);
    if (!im) return VK_NULL_HANDLE;
    int vt = dim_view_type(dim);
    if (vt < 0 || (((dim & DMSH_VK_DIM_MS) != 0) != (im->samples > 1))) goto unbound;
    // The sampled type must be the view format's class (float / sint / uint): another class is undefined in Vulkan. The view's, not the image's: a texture view may name
    // another format of the same texel size (Ocarina of Time binds RGBA8, R11G11B10 and RGB9E5 targets as r32ui shader images). Judged by the image's format, an RGBA8
    // target's r32ui binding was given an RGBA8_UINT view (no atomics, not the shader's declared format) and an RGB9E5 one nothing
    vka_fmt vf = view_fmt(&e, im);
    int want = dim & DMSH_VK_DIM_SINT ? 2 : dim & DMSH_VK_DIM_UINT ? 1 : 0, have = vf.kind == 1 ? 1 : vf.kind == 2 ? 2 : 0;
    if (clso) *clso = have;
    VkFormat ovr = VK_FORMAT_UNDEFINED;
    // A shader image written through a float declaration over an integer texture (Ocarina of Time's 1/4-size R16G16_UINT target, f8965bffbdf51d78): the Mac's Metal binds
    // it as it is and the store keeps its bits; refused here it read as unbound, and the frame's exposure went white. DM_VK_STORAGE_ANYCLASS=0: the class twin below instead
    if (force) {   // (vka_tex_id_view_bits: a colour format of 4-byte texels)
        if (vf.bw != 1 || vf.bh != 1 || vf.bpb != 4 || im->aspect != VK_IMAGE_ASPECT_COLOR_BIT) goto unbound;
        ovr = force;
    } else if (want != have && !(vf.kind >= 3 && want == 0) && !(storage && vf.kind <= 2 && VKA_ENV("DM_VK_STORAGE_ANYCLASS", 1))) {
        // Another class (a compute pass reading a UINT texture as float, or the reverse: Ocarina of Time's UI pass, R16G16_UINT): a view in the same-size format of the shader's
        // class when the image's format list takes it (learned on first use: vka_view, then the next images of this format and size are made with it). Not the bits' own class
        // otherwise: that reads as unbound
        ovr = class_twin(vf.vk, want);
        if (!ovr || vf.kind > 2) goto unbound;
    }
    VkFormat need = storage ? img_view_learn_fmt(ovr ? ovr : vf.vk, im) : VK_FORMAT_UNDEFINED;   // (a storage view in a format the image's list lacks: learned, the image remade below)
    if (storage && !vka_tex_own(im, cb)) goto unbound;
    if (!storage && im->m.size >= big_min()) { pthread_mutex_lock(&g_tmu); im->nsamp++; pthread_mutex_unlock(&g_tmu); }   // (DM_VK_BIGIMG_MB: bound for sampling)
    if (storage && (!(im->usage & VK_IMAGE_USAGE_STORAGE_BIT) || need)) { pthread_mutex_lock(&g_tmu); int ok = img_storage_upgrade(im, cb, need); pthread_mutex_unlock(&g_tmu); if (!ok && !(im->usage & VK_IMAGE_USAGE_STORAGE_BIT)) goto unbound; }
    // Bound as a shader image the shader writes (the binding's DMSH_VK_BF_RW, or a host pass's output): the GPU writes it (nvn_mtl.m mtl_tex_gpu_owned: ShaderWrite usage), so
    // its storage is no longer its content. Without this a CPU write near a tracked image's pages re-uploaded stale storage over what a compute pass wrote (DKB's 1x1 R16F
    // texture, re-uploaded in the level). A shader image only read is not a write (vka_wbfollow.h wbf_view_writes: Mario Tennis Fever's glyph cache)
    if (writes && !im->is_video) vka_img_written(im);
    if (!storage && !(im->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) goto unbound;
    if (imo) *imo = im;
    // Strict (unbound rather than the image's own format) for a class reinterpretation, and for a shader image in another format than the image's: the shader declares
    // its image format, and the image's own bits in another one are not what it reads or writes
    VkImageView vw; t_view_strict = ovr != VK_FORMAT_UNDEFINED || (storage && vf.vk != im->f.vk); vw = view_of(&e, im, vt, storage, ovr); t_view_strict = 0;
    // The pool table's slot: the texture's own view ("What each slot of the pool tables holds"), written only when it changes
    VkImageView sv = VK_NULL_HANDLE; int bind_view = VKA_ENV("DM_VK_POOL_SLOT_BIND", 0) != 0;
    if (g_set && vw && !force && id > 0 && id < (int)(e0.img ? g_nimg_slots : g_ntex_slots)) sv = bind_view ? vw : treg_dead(id, &e0) ? VK_NULL_HANDLE : view_of(&e0, im, -1, 0, VK_FORMAT_UNDEFINED);
    pthread_mutex_lock(&g_tmu);
    // Resolve the actual view after format reinterpretation and fallback.
    if (nearest && vw && !storage)
        for (view_ent *ve = VIEWS(im); ve; ve = ve->next)
            if (ve->v == vw) {
                *nearest = !(feats(ve->f) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
                break;
            }
    int put = sv && slot_put_locked(e0.img ? 2 : 0, id, sv, im->serial, 1);
    if (put && !e0.img && g_pfb_st && sv != g_null_view) g_pfb_st[id] &= (uint8_t)~PFB_NULL;
    if (put && !e0.img && sv != g_null_view) { im->in_pool = 1; im->pool_named = 1; if (im->par) im->par->in_pool = 1; }
    if (bind_view && sv) g_slot_bindw++;
    release_view_locked(im);
    pthread_mutex_unlock(&g_tmu);
    if (put) {
        VkDescriptorImageInfo di = {VK_NULL_HANDLE, sv, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_set, .dstBinding = e0.img ? 2 : 0, .dstArrayElement = (uint32_t)id, .descriptorCount = 1,
                                   .descriptorType = e0.img ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &di};
        vk.vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);
    }
    if (vw) vka_dc_note_read(im, im->aspect);
    return vw;
unbound:
    pthread_mutex_lock(&g_tmu);
    release_view_locked(im);
    pthread_mutex_unlock(&g_tmu);
    return VK_NULL_HANDLE;
}
vka_img *vka_tex_id_img(int id, VkCommandBuffer cb) {   // the image of texture ID id (DM_VK_NANSCAN), NULL = none
    pthread_mutex_lock(&g_tmu);
    const treg_ent *te = treg_lookup(id);
    if (id <= 0 || !te->t.serial) { pthread_mutex_unlock(&g_tmu); return NULL; }
    treg_ent e = *te;
    pthread_mutex_unlock(&g_tmu);
    nvn_pool_use(1); vka_img *im = treg_dead(id, &e) ? NULL : vka_tex_get(&e.t, cb); nvn_pool_use(0);
    return im;
}
// DM_VK_PASS_BAR=4 (vka_draw.c "Deferred pass barrier"): texture ID id's image and the image levels / layers its view covers (all of them without a view); 0 = no image
int vka_tex_id_sub(int id, VkCommandBuffer cb, vka_img **im, uint32_t *lv0, uint32_t *nlv, uint32_t *l0, uint32_t *nl) {
    pthread_mutex_lock(&g_tmu);
    if (id <= 0 || !treg_lookup(id)->t.serial) { pthread_mutex_unlock(&g_tmu); return 0; }
    treg_ent e = *treg_lookup(id);
    pthread_mutex_unlock(&g_tmu);
    nvn_pool_use(1); vka_img *m = treg_dead(id, &e) ? NULL : vka_tex_get(&e.t, cb); nvn_pool_use(0);
    if (!m) return 0;
    uint32_t a = 0; *nlv = *nl = UINT32_MAX; *l0 = 0;
    if (e.has_v && e.v.set_levels) { a = e.v.base_level; if (e.v.nlevels) *nlv = e.v.nlevels; }
    if (e.has_v && e.v.set_layers) { *l0 = e.v.min_layer; if (e.v.nlayers) *nl = e.v.nlayers; }
    if (!vka_img_lv(m, &a)) { a = 0; *nlv = UINT32_MAX; }   // (a level the image leaves out: all of them, to be safe)
    *im = m; *lv0 = a; return 1;
}
// DM_VK_NANSCAN_DUMP: level 0 of texture ID id as its storage holds it now (deswizzled), written to DM_TEMP as nan-now-<serial>.blk
void vka_tex_id_dump(int id) {   // DM_VK_NANSCAN_DUMP=2: every level too (nan-now-<serial>-l<level>.blk), deswizzled as uploads do
    pthread_mutex_lock(&g_tmu);
    const treg_ent *te = treg_lookup(id);
    if (id <= 0 || !te->t.serial) { pthread_mutex_unlock(&g_tmu); return; }
    treg_ent e = *te;
    pthread_mutex_unlock(&g_tmu);
    vka_fmt f; if (!e.t.mem || !vka_fmt_of(e.t.d.format, &f)) return;
    const char *dd = getenv("DM_VK_NANSCAN_DUMP"); unsigned nl = dd && atoi(dd) == 2 && e.t.d.levels > 1 ? e.t.d.levels : 1;
    for (unsigned lv = 0; lv < nl; lv++) {
        uint32_t w = e.t.d.width >> lv, h = e.t.d.height >> lv; if (!w) w = 1; if (!h) h = 1;
        uint32_t bx = (w + f.bw - 1) / f.bw, by = (h + f.bh - 1) / f.bh; size_t pitch = (size_t)bx * f.bpb, n = pitch * by;
        uint8_t *buf = malloc(n); if (!buf) return;
        nvn_pool_use(1); int bad = treg_dead(id, &e) || (e.t.pool && !nvn_pool_live(e.t.pool, NULL, NULL)) || nvn_deswizzle(&e.t.d, lv, 0, e.t.mem, buf, pitch); nvn_pool_use(0);   // (a finalized pool's storage is not read)
        if (!bad) {
            char fn[512], sfx[16] = ""; if (lv) snprintf(sfx, sizeof sfx, "-l%u", lv);
            snprintf(fn, sizeof fn, "%s/nan-now-%llu%s.blk", getenv("DM_TEMP") ? getenv("DM_TEMP") : "/data/local/tmp", (unsigned long long)e.t.serial, sfx);
            FILE *fo = fopen(fn, "wb"); if (fo) { fwrite(buf, 1, n, fo); fclose(fo); if (!lv) VLOG("NaN scan: texture ID %d serial %llu storage %p (pool flags %#x, layout %d): level 0 as it is now written to %s", id, (unsigned long long)e.t.serial, (void *)e.t.mem, pool_flags(e.t.pool), e.t.has_layout, fn); }
        }
        free(buf);
    }
}
// DM_VK_NANSCAN: texture ID id's storage now against its last upload: changed with the tracker's knowledge (re-uploaded at the next submission) or without it (a missed write)
void vka_tex_id_check(int id) {
    nvn_pool_use(1); pthread_mutex_lock(&g_tmu);
    const treg_ent *te = treg_lookup(id);
    if (id <= 0 || !te->t.serial) { pthread_mutex_unlock(&g_tmu); nvn_pool_use(0); return; }
    smap_ent *e = map_get(te->t.serial); vka_img *im = e ? e->im : NULL;
    if (im && im->track && !im->gpu_owned && im->mem && im->hash && !img_pool_dead(im)) {
        uint64_t h = mem_hash(im->mem, im->L.size); int dirty = nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp);
        static _Atomic int n; if (h != im->hash && atomic_fetch_add(&n, 1) < 32) { char why[600]; nvn_dirty_debug(im->span, im->mem, im->L.size, im->stamp, why, sizeof why);
            uint64_t serial = im->serial, size = im->L.size;
            const void *mem = im->mem;
            pthread_mutex_unlock(&g_tmu); nvn_pool_use(0);
            {   // the mapping's protection as the kernel has it (diagnostic)
                FILE *f = fopen("/proc/self/maps", "re"); char ln[512]; uintptr_t a = (uintptr_t)mem;
                while (f && fgets(ln, sizeof ln, f)) { unsigned long lo, hi; if (sscanf(ln, "%lx-%lx", &lo, &hi) == 2 && a >= lo && a < hi) { size_t k = strlen(why); ln[strcspn(ln, "\n")] = 0; snprintf(why + k, sizeof why - k, "; maps: %s", ln); break; } }
                if (f) fclose(f);
            }
            VLOG("NaN scan: texture ID %d serial %llu storage %p+%#llx changed since its upload; the dirty tracker %s: %s", id, (unsigned long long)serial, mem, (unsigned long long)size, dirty ? "knows (re-upload pending)" : "MISSED it", why);
            return;
        }
    }
    pthread_mutex_unlock(&g_tmu); nvn_pool_use(0);
}
// Copy metadata under the registry lock. Following descriptors must not
// instantiate images, change layouts or retain a pointer after unlocking.
uint64_t vka_tex_trace_id(int id, int all, uint32_t shape[3]) {
    if (id <= 0) return 0;
    pthread_mutex_lock(&g_tmu);
    const treg_ent *e = treg_lookup(id);
    uint64_t serial = e->t.serial;
    if (serial) {
        shape[0] = e->t.d.width;
        shape[1] = e->t.d.height;
        shape[2] = e->t.d.depth;
        // Depth also counts array layers. The shader dimension identifies volumes.
        if (!all && (shape[0] != 1 || shape[1] != 1)) serial = 0;
    }
    pthread_mutex_unlock(&g_tmu);
    return serial;
}
// What texture ID id is, for a report: its texture, the registration's view and the image (or why there is none)
void vka_tex_id_desc(int id, char *b, size_t n) {
    pthread_mutex_lock(&g_tmu);
    const treg_ent *te = treg_lookup(id);
    if (id <= 0 || !te->t.serial) { snprintf(b, n, "not registered"); pthread_mutex_unlock(&g_tmu); return; }
    treg_ent e = *te; smap_ent *m = map_get(e.t.serial); vka_img *im = m ? m->im : NULL;
    pthread_mutex_unlock(&g_tmu);
    const view_t *v = e.has_v ? &e.v : NULL;
    const char *c = "01RGBA??"; unsigned ts = e.t.swz;   // the channel mapping the shader sees (view_of: the view's, else the texture's; '-' not set: identity)
    char sw[16]; if (v && v->set_swizzle) snprintf(sw, sizeof sw, "view %c%c%c%c", c[v->swz[0] & 7], c[v->swz[1] & 7], c[v->swz[2] & 7], c[v->swz[3] & 7]);
    else if (e.t.set_swz) snprintf(sw, sizeof sw, "tex %c%c%c%c", c[ts & 7], c[ts >> 3 & 7], c[ts >> 6 & 7], c[ts >> 9 & 7]); else snprintf(sw, sizeof sw, "-");
    snprintf(b, n, "serial %llu target %d format %#x %ux%ux%u levels %u flags %#x%s; view target %d layers %u+%u format %#x; swizzle %s; image %s %ux%ux%u layers %u usage %#x",
             (unsigned long long)e.t.serial, e.t.d.target, e.t.d.format, e.t.d.width, e.t.d.height, e.t.d.depth, e.t.d.levels, e.t.d.flags, e.img ? " (image slot)" : "",
             v && v->set_target ? v->target : -1, v && v->set_layers ? v->min_layer : 0, v && v->set_layers ? v->nlayers : 0, v && v->set_format ? v->format : 0, sw,
             im ? "made" : m ? "refused" : "not made", im ? im->w : 0, im ? im->h : 0, im ? im->depth : 0, im ? im->layers : 0, im ? im->usage : 0);
}
// DM_VK_TEX_PEEK (vka_draw.c): a texture ID and what it stands for, with the guest storage and the image, to tell which textures share an image
void vka_tex_id_peek(int id, char *b, size_t n) {
    pthread_mutex_lock(&g_tmu);
    const treg_ent *te = treg_lookup(id);
    if (id <= 0 || !te->t.serial) { snprintf(b, n, "not registered"); pthread_mutex_unlock(&g_tmu); return; }
    treg_ent e = *te; smap_ent *m = map_get(e.t.serial); vka_img *im = m ? m->im : NULL;
    uint64_t ims = im ? im->serial : 0; const void *imm = im ? im->mem : NULL; uint32_t iw = im ? im->w : 0, ih = im ? im->h : 0, il = im ? im->layers : 0, iv = im ? im->levels : 0; int fv = im ? (int)im->f.vk : 0;
    pthread_mutex_unlock(&g_tmu);
    const view_t *v = e.has_v ? &e.v : NULL;
    snprintf(b, n, "serial %llu target %d format %#x %ux%ux%u levels %u mem %p; view target %d levels %u+%u layers %u+%u; image %s serial %llu mem %p %ux%u layers %u levels %u vk %d",
             (unsigned long long)e.t.serial, e.t.d.target, e.t.d.format, e.t.d.width, e.t.d.height, e.t.d.depth, e.t.d.levels, (void *)e.t.mem,
             v && v->set_target ? v->target : -1, v && v->set_levels ? v->base_level : 0, v && v->set_levels ? v->nlevels : 0, v && v->set_layers ? v->min_layer : 0, v && v->set_layers ? v->nlayers : 0,
             im ? "made" : m ? "refused" : "not made", (unsigned long long)ims, imm, iw, ih, il, iv, fv);
}
int vka_tex_id_target(int id) {
    pthread_mutex_lock(&g_tmu);
    const treg_ent *te = treg_lookup(id);
    int t = id > 0 && te->t.serial ? (te->has_v && te->v.set_target ? te->v.target : te->t.d.target) : -1;
    pthread_mutex_unlock(&g_tmu);
    return t;
}
// Like view_of: the underlying image's dimensionality decides, even when the registration supplies an explicit target.
int vka_tex_id_3d_mismatch(int id, uint8_t dim) {
    pthread_mutex_lock(&g_tmu);
    const treg_ent *e = treg_lookup(id);
    int mismatch = e->t.serial && ((e->t.d.target == NVN_TEXTURE_TARGET_3D) != ((dim & DMSH_VK_DIM_MASK) == 2));
    pthread_mutex_unlock(&g_tmu);
    return mismatch;
}
// 1 when texture ID id's image (or registration) can form a Vulkan cube / cube-array view (square, 6+ layers a multiple of 6, 1 sample, view layers >= 6); 0 otherwise
int vka_tex_id_can_cube(int id) {
    pthread_mutex_lock(&g_tmu);
    int ok = 1;
    const treg_ent *e = treg_lookup(id);
    if (id > 0 && e->t.serial) {
        smap_ent *m = map_get(e->t.serial); const vka_img *im = m ? m->im : NULL;
        uint32_t w = im ? im->w : e->t.d.width, h = im ? im->h : e->t.d.height;
        uint32_t layers = im ? im->layers : (e->t.d.target == NVN_TEXTURE_TARGET_CUBEMAP ? 6 : e->t.d.target == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY || e->t.d.target == NVN_TEXTURE_TARGET_2D_ARRAY ? e->t.d.depth : 1);
        uint32_t samples = im ? im->samples : e->t.d.samples;
        const view_t *v = e->has_v ? &e->v : NULL;
        int target = v && v->set_target ? v->target : e->t.d.target;
        uint32_t a0, na;
        vka_tex_view_layers(layers, target, v && v->set_layers, v ? v->min_layer : 0, v ? v->nlayers : 0, &a0, &na);
        if (im && im->d.target == NVN_TEXTURE_TARGET_3D) na = 1;
        ok = w == h && layers >= 6 && !(layers % 6) && samples <= 1 && na >= 6;
    }
    pthread_mutex_unlock(&g_tmu);
    return ok;
}
// A buffer texture (NVN_TEXTURE_TARGET_BUFFER, as the texture or its view names it) of texture ID id: its storage's guest address, its element count and its NVN format (the
// view's when it sets one). 0 = not a live buffer texture (vka_tbuf.c, which binds them: images are not made of them, img_create_)
int vka_tex_id_buffer(int id, uint64_t *addr, uint32_t *elems, int *format) {
    pthread_mutex_lock(&g_tmu);
    int r = 0;
    const treg_ent *e = treg_lookup(id);
    if (id > 0 && e->t.serial) {
        int target = e->has_v && e->v.set_target ? e->v.target : e->t.d.target;
        if (target == NVN_TEXTURE_TARGET_BUFFER && e->t.mem && !treg_dead(id, e)) {
            *addr = (uint64_t)(uintptr_t)e->t.mem; *elems = e->t.d.width; *format = e->has_v && e->v.set_format ? e->v.format : e->t.d.format; r = 1;
        }
    }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
int vka_tex_id_storage_pending(int id) {
    pthread_mutex_lock(&g_tmu);
    const treg_ent *te = treg_lookup(id);
    smap_ent *e = id > 0 && te->t.serial ? map_get(te->t.serial) : NULL;
    int r = e && e->im && ((!(e->im->usage & VK_IMAGE_USAGE_STORAGE_BIT) && storage_able(e->im, VK_FORMAT_UNDEFINED) && !e->im->holds) || e->im->m.z);   // (a zero-shared image gets memory of its own: outside the pass too)
    pthread_mutex_unlock(&g_tmu);
    return r;
}
int vka_tex_id_pending(int id) {
    pthread_mutex_lock(&g_tmu);
    const treg_ent *te = treg_lookup(id);
    int r = id > 0 && te->t.serial && (te->t.d.target != NVN_TEXTURE_TARGET_BUFFER || !VKA_ENV("DM_VK_TBUF", 1)) && !map_get(te->t.serial);   // (a buffer texture never gets an image here: vka_tbuf.c)
    pthread_mutex_unlock(&g_tmu);
    return r;
}
static VkSampler samp_id(int id, int variant) {
    pthread_mutex_lock(&g_tmu);
    VkSampler s = VK_NULL_HANDLE;
    if (id > 0 && id < g_nsreg) {
        if (id >= g_nsres) { int n = g_nsreg; g_sres = realloc(g_sres, (size_t)n * sizeof *g_sres); memset(g_sres + g_nsres, 0, (size_t)(n - g_nsres) * sizeof *g_sres); g_nsres = n; }
        if (!(s = g_sres[id][variant])) s = g_sres[id][variant] = sampler_of(&g_sreg[id], variant);
    }
    pthread_mutex_unlock(&g_tmu);
    return s;
}
VkSampler vka_samp_default(void) {
    static VkSampler s;
    if (!s) { VkSamplerCreateInfo ci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                         .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f};
              vk.vkCreateSampler(V.dev, &ci, NULL, &s); }
    return s;
}
// Slot 0 of every sampler pool, which the NVN driver fills itself (NVN SDKs 11.4.3 / 15.3.0, NVN2 SDK 20.5.19): linear minification and magnification, no mipmaps (the base
// level), clamp to edge. A handle that names a texture and sampler 0 samples with it (vka_bind.c, VKA_SID_POOL_ZERO). After upstream nxnative (#3049)
VkSampler vka_samp_pool_zero(void) {
    static VkSampler s;
    if (!s) { VkSamplerCreateInfo ci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                                         .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                         .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f};
              vk.vkCreateSampler(V.dev, &ci, NULL, &s); }
    return s;
}

// DM_VK_TEXPREP_PROF=1 (live, off): where vka_tex_prepare's time goes, every 1000 calls: Ocarina of Time spends 22 ms a frame here on the Pixel 10 Pro XL with no uploads
static uint64_t g_tp[6], g_tp_n, g_tp_ids, g_tp_t; static int g_tp_on;
#define TP(i) do { if (g_tp_on) { uint64_t t_ = now_ns(); g_tp[i] += t_ - g_tp_t; g_tp_t = t_; } } while (0)
int vka_tex_prepare(VkCommandBuffer cb, uint64_t fence) {
    g_tex_fence = fence;
    if ((g_tp_on = VKA_ENV("DM_VK_TEXPREP_PROF", 0) != 0)) g_tp_t = now_ns();
    if (vka_nan_on()) ptest_place();
    nvn_pool_use(1);   // the re-uploads below read guest storage: no pool is finalized (and unmapped) under them. Taken before g_tmu, as write_tex does
    pthread_mutex_lock(&g_tmu);
    TP(0);
    static int amax_was; int amax = VKA_ENV("DM_VK_ANISO_MAX", 0);
    if (amax != amax_was && g_sver) {   // a live DM_VK_ANISO_MAX change: every registered sampler ID written again (the set is update-after-bind), as mtl_reg_samp does
        amax_was = amax;
        for (int id = 0; id < g_nsreg && id < 4096 * 4; id++) if (atomic_load_explicit(&g_sver[id], memory_order_relaxed)) {
            if (id < g_nsres) g_sres[id][0] = g_sres[id][1] = g_sres[id][2] = VK_NULL_HANDLE;
            dirty(&g_sdirty, &g_nsd, &g_sdcap, &g_sdflag, 4096 * 4, id); atomic_fetch_add_explicit(&g_sver[id], 1, memory_order_release);
        }
        tex_epoch_bump();
    }
    pfb_consume_locked();   // the texture IDs read through the pool in submissions done: their images stamped used, null slots written again with their images ("Texture pool reads")
    vka_tex_prune_locked();   // (the limit measured again every 60 frames; nothing to do under it)
    if (g_nbc_sync) {
        // each queued image is copied once and leaves the queue; its next GPU write queues it again (vka_img_written_at), so an unchanged pool is not copied every frame
        int any_bc = 0;
        for (int i = 0; i < g_nbc_sync; i++) {
            vka_img *src = g_bc_sync[i];
            if (!src) continue;   // cancelled by bc_cancel_locked (its pool was dropped)
            if (src->inited && !img_pool_dead(src) && src->mem) {
                int lk_bc; for (vka_img *dst = live_first(src->mem, &lk_bc); dst; dst = live_next(dst, src->mem, &lk_bc)) {
                    if (!dst->inited || img_pool_dead(dst) || !bc_alias_match(src, dst)) continue;
                    if (!any_bc) { vka_barrier(cb); any_bc = 1; }
                    // every mip (bc_alias_match requires the same count): level l of the uncompressed image holds one texel per block of the alias's level l
                    VkImageCopy reg[16]; uint32_t nreg = 0;
                    for (uint32_t l = 0; l < src->levels && nreg < 16; l++) {
                        uint32_t sw = src->w >> l ? src->w >> l : 1, sh = src->h >> l ? src->h >> l : 1, dw = dst->w >> l ? dst->w >> l : 1, dh = dst->h >> l ? dst->h >> l : 1;
                        if (sw != (dw + dst->f.bw - 1) / dst->f.bw || sh != (dh + dst->f.bh - 1) / dst->f.bh) break;   // the block grid stops lining up: copy no further level
                        reg[nreg++] = (VkImageCopy){ {src->aspect, l, 0, src->layers}, {0, 0, 0}, {dst->aspect, l, 0, dst->layers}, {0, 0, 0}, {sw, sh, 1} };
                    }
                    if (nreg) vk.vkCmdCopyImage(cb, src->img, VK_IMAGE_LAYOUT_GENERAL, dst->img, VK_IMAGE_LAYOUT_GENERAL, nreg, reg);
                    if (nreg) dst->superseded = 0;
                    dst->gpu_owned = 1;
                    static _Atomic int n_bc;
                    if (atomic_fetch_add(&n_bc, 1) < 8)
                        VLOG("bc alias sync: src serial=%llu (%ux%u fmt=%d) -> dst serial=%llu (%ux%u fmt=%d) mem=%p",
                             (unsigned long long)src->serial, src->w, src->h, src->f.vk,
                             (unsigned long long)dst->serial, dst->w, dst->h, dst->f.vk, (const void *)src->mem);
                }
            }
            unref_locked(src);   // copied (or its alias is gone): out of the queue
        }
        if (any_bc) vka_barrier(cb);
        g_nbc_sync = 0;
    }
    TP(1);
    int n_up = 0, did_gpu = 0, redo_pending = 0;
    for (int i = 0; i < g_nredo; i++) {   // CPU writes to textures that already have an image (WriteTexels): from now on they follow their storage
        smap_ent *e = map_get(g_redo[i]); vka_img *im = e ? e->im : NULL;
        if (!im || !im->cpu_dirty) continue;
        if (!im->gpu_owned && !img_pool_dead(im) && !img_own(im, cb)) {
            g_redo[redo_pending++] = g_redo[i];
            continue;
        }
        im->cpu_dirty = 0;
        if (im->gpu_owned || img_pool_dead(im)) continue;
        tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem;
        nvn_tex_layout(&t.d, &t.L);
        if (im->vtrack) { sparse_refresh(im, cb); g_reup++; n_up++; continue; }
        if (!im->wt && !im->track && (im->span = nvn_dirty_span(t.mem, t.L.size))) im->track = 1;
        if (im->track) upload_tracked(im, &t, cb); else upload_fill(im, &t, cb);
        g_reup++; n_up++;
    }
    g_nredo = redo_pending;
    int any_rw = 0;
    if (n_up) did_gpu = 1;
    if (n_up && g_nreg_writes) vka_barrier(cb);   // the whole-image uploads above before the region copies below, which may write the same texels
    int completed = 0;
    for (; completed < g_nreg_writes; completed++) {
        int i = completed;
        tex_region_write_t *w = &g_reg_writes[i];
        vka_img *im = w->im;
        if (!img_pool_dead(im)) {
            vka_span s;
            if (vka_scratch(w->size, copy_scratch_align(&im->f), &s)) {
                for (int j = 0; j < i; j++) if (reg_write_overlap(&g_reg_writes[j], w)) { vka_barrier(cb); break; }
                memcpy(s.ptr, w->data, w->size);
                VkBufferImageCopy c = {
                    .bufferOffset = s.off,
                    .bufferRowLength = 0,
                    .bufferImageHeight = 0,
                    .imageSubresource = {
                        .aspectMask = im->aspect,
                        .mipLevel = w->level,
                        .baseArrayLayer = w->layer,
                        .layerCount = 1,
                    },
                    .imageOffset = {w->x, w->y, w->z},
                    .imageExtent = {w->w, w->h, 1},
                };
                vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
                w->copied = 1;
                any_rw = 1;
                atomic_fetch_add_explicit(&g_up_bytes, w->size, memory_order_relaxed);
                g_reup++;
                static int n_rw_log;
                if (n_rw_log++ < 16) VLOG("region write serial %llu: %ux%u at [%d,%d] level %u layer %u (%zu bytes copied to image)",
                                         (unsigned long long)im->serial, w->w, w->h, w->x, w->y, w->level, w->layer, w->size);
            } else {
                // Keep the remaining region copies in order so overlapping writes reach the
                // image in the order the game issued them when staging space becomes available.
                VRED_ONCE("WriteTexels: no staging memory for a region copy, keeping pending writes");
                break;
            }
        }
        free(w->data);
        unref_locked(im);
    }
    g_nreg_writes -= completed;
    if (completed && g_nreg_writes)
        memmove(g_reg_writes, g_reg_writes + completed, (size_t)g_nreg_writes * sizeof *g_reg_writes);
    if (any_rw) { vka_barrier(cb); did_gpu = 0; }
    TP(2);
    // GPU writes whose submission is done: the images over them that did not get their bytes are uploaded again (see gw_t above)
    gml_poll();
    if (vka_nan_on()) { watch_scan(cb); did_gpu = 1; }
    static uint64_t nprep, kinds[4], ntake; nprep++;
    if (vka_nan_on()) { for (int i = 0; i < g_ngw; i++) if (g_gw[i].fence && g_gw[i].fence <= vka_done()) kinds[g_gw[i].kind]++;
        if (nprep % 600 == 0) VLOG("NaN scan: GPU writes into guest memory done so far: %llu copies, %llu fills, %llu inline updates, %llu stores / texture → buffer copies (%llu pages from raw global memory logs, %llu logs full, %llu without a log); textures re-uploaded after them %llu", (unsigned long long)kinds[0], (unsigned long long)kinds[1], (unsigned long long)kinds[2], (unsigned long long)kinds[3], (unsigned long long)g_gml_pages, (unsigned long long)g_gml_full, (unsigned long long)g_gml_none, (unsigned long long)g_gw_late); }
    (void)ntake;
    if (g_ngw) {   // (gw_pending_rebuild below rebuilds the interval set of the pending writes for vka_tex_gw_read; g_tmu held)
        // The images whose content comes from their storage, by start address, searched for each done write (hundreds a frame, thousands of images). The live images with
        // storage are kept sorted by address while none joins or leaves (g_live_gen; an image's storage address never changes): each submission with a done write sorted
        // all of them again (DM_VK_GW_SORT_KEEP, live, default 1; 0: filtered and sorted at each, as before). Which of them take part (from_mem, gpu_owned, vpool, a dead
        // pool can change) is checked at each use, and the scan's reach (maxsz) is the largest of those that take part, as before; images at one address keep an order qsort
        // does not promise either way
        static vka_img **by; static int bycap, nall; static uint64_t by_gen = ~0ull; int nby = 0; uint64_t maxsz = 0, done = vka_done(); int k = 0, any = 0;
        int keep = VKA_ENV("DM_VK_GW_SORT_KEEP", 1) != 0;
        #define GW_TAKES(im) ((im)->from_mem && !(im)->gpu_owned && (im)->mem && !(im)->vpool && !img_pool_dead(im))
        for (int i = 0; i < g_ngw && !any; i++) any = g_gw[i].fence && g_gw[i].fence <= done;
        if (any) {
            if (bycap < g_nlive) { bycap = g_nlive + 256; by = realloc(by, (size_t)bycap * sizeof *by); by_gen = ~0ull; }
            if (keep) {
                if (by_gen != g_live_gen) { nall = 0; for (int j = 0; j < g_nlive; j++) if (g_live[j]->mem) by[nall++] = g_live[j]; qsort(by, (size_t)nall, sizeof *by, img_by_mem); by_gen = g_live_gen; }
                nby = nall; for (int j = 0; j < nby; j++) if (GW_TAKES(by[j]) && by[j]->L.size > maxsz) maxsz = by[j]->L.size;
            } else {
                by_gen = ~0ull;
                for (int j = 0; j < g_nlive; j++) { vka_img *im = g_live[j]; if (GW_TAKES(im)) { by[nby++] = im; if (im->L.size > maxsz) maxsz = im->L.size; } }
                qsort(by, (size_t)nby, sizeof *by, img_by_mem);
            }
        }
        for (int i = 0; i < g_ngw; i++) {
            gw_t *w = &g_gw[i];
            if (!w->fence || w->fence > done) { g_gw[k++] = *w; continue; }
            int lo = 0, hi = nby;   // the first image starting at or after the write's end
            while (lo < hi) { int m = (lo + hi) / 2; if ((uint64_t)(uintptr_t)by[m]->mem < w->hi) lo = m + 1; else hi = m; }
            for (int j = lo - 1; j >= 0 && (uint64_t)(uintptr_t)by[j]->mem + maxsz > w->lo; j--) {
                vka_img *im = by[j]; uint64_t a = (uint64_t)(uintptr_t)im->mem;
                if (w->lo >= a + im->L.size || im->gw_seen >= w->seq || im->gpu_owned) continue;
                if (keep && !GW_TAKES(im)) continue;
                tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem;
                if (im->track) upload_tracked(im, &t, cb); else upload_fill(im, &t, cb);
                did_gpu = 1;
                g_gw_late++; if (g_gw_late <= 8 || !(g_gw_late & (g_gw_late - 1))) VLOG("textures re-uploaded after a GPU write into their storage: %llu (uploads that applied pending GPU writes: %llu; pages raw global memory stores wrote: %llu)", (unsigned long long)g_gw_late, (unsigned long long)g_gw_over, (unsigned long long)g_gml_pages);
                if (g_gw_late <= 8) VLOG("texture serial %llu %ux%u format %#x: a GPU write into its storage (%s %#llx+%#llx) is done, re-uploaded", (unsigned long long)im->serial, im->w, im->h, im->d.format,
                                          w->kind == GW_COPY ? "copy" : w->kind == GW_FILL ? "fill" : w->kind == GW_UPDATE ? "inline update" : "store", (unsigned long long)w->lo, (unsigned long long)(w->hi - w->lo));
            }
            free(w->data);
        }
        #undef GW_TAKES
        if (k != g_ngw) gw_index_reset(&g_gwix);
        g_ngw = k;
        gw_summary_rebuild_locked();
    }
    gw_pending_rebuild();   // the interval set again, for the entries the compaction kept
    TP(3);
    // Tracked images whose pages the CPU wrote since their last upload (a write to a protected page moves the dirty clock, so nothing is scanned while it stands still)
    // Sparse pools' textures also when a mapping request came since (the page table's generation moved)
    // Video pictures: the scan below runs when a picture was written into a video pool or a pool came or went since the last one (before 2026-11-10 every live image
    // was asked dm_codec_is_video_mem, a lock and 64 slots, at every submission to find that out, and again in the scan: "Live images" above); an image is asked again
    // only after a pool came or went (vka_img.vep). The counts are read before the scan, so a picture written during it moves them for the next submission
    static uint64_t seen, vseen, vw_seen, ve_seen; uint64_t now = nvn_dirty_now(), vnow = nvn_sparse_gen(), vw = dm_codec_video_writes(), ve = dm_codec_video_epoch();
    int vid_new = vw != vw_seen || ve != ve_seen;
    static int g_wbf_wait; static uint64_t g_wbf_up, g_wbf_waits, g_lvf_up; int g_wbf_on = VKA_ENV("DM_VK_WB_FOLLOW", 1) != 0; uint64_t done = vka_done();   // g_wbf_wait: a GPU-written linear texture waited for its copy-back in the last scan
    int full_scan = now != seen || vnow != vseen || vid_new;   // (else the scan runs only for the images that waited for a copy-back: vka_wbfollow.h wbf_visit)
    if (full_scan || g_wbf_wait) {
        seen = now; vseen = vnow; vw_seen = vw; ve_seen = ve; g_wbf_wait = 0;
        for (int i = 0; i < g_nlive; i++) {
            vka_img *im = g_live[i];
            if (!wbf_visit(full_scan, im->wbf_waiting)) continue;
            im->wbf_waiting = 0;   // (set again below while it still waits)
            if (img_pool_dead(im)) continue;
            if (!im->is_video && im->mem && im->vep != ve) {
                uint32_t vs = 0; im->vep = ve;
                if (dm_codec_is_video_mem(im->mem, im->L.size, &vs)) {
                    im->is_video = 1;
                    im->d.flags |= NVN_TEXTURE_FLAGS_LINEAR;
                    if (!im->d.stride) im->d.stride = vs;
                    im->track = 1;
                    im->gpu_owned = 0; im->gpu_lv = 0;
                    for (int id = 0; id < g_ntreg; id++) {
                        treg_ent *te = treg_at(id);
                        if (te->t.serial == im->serial) {
                            te->t.d.flags |= NVN_TEXTURE_FLAGS_LINEAR;
                            if (!te->t.d.stride) te->t.d.stride = vs;
                        }
                    }
                    VLOG("texture serial %llu: late video pool detection in prepare, marked linear (stride %u)", (unsigned long long)im->serial, vs);
                }
            }
            if (im->is_video && im->mem) {
                uint64_t vg = dm_codec_video_gen(im->mem);
                if (vg != im->vgen) {
                    im->vgen = vg;
                    tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem;
                    upload(im, &t, cb);
                    did_gpu = 1;
                    g_reup++;
                    continue;
                }
            }
            if (im->vbind && im->mem) { if (nvn_sparse_since(im->vpool, (uint64_t)(uintptr_t)im->mem, im->L.size, im->vgen, im->stamp)) { sparse_bind(im, cb, 0); did_gpu = 1; } continue; }   // (GPU-written: binds only)
            if (im->vtrack && !im->gpu_owned && im->mem) {
                if (!nvn_sparse_since(im->vpool, (uint64_t)(uintptr_t)im->mem, im->L.size, im->vgen, im->stamp)) continue;
                sparse_refresh(im, cb);
                did_gpu = 1;
                if (g_reup++ < 8) VLOG("sparse texture serial %llu %ux%u format %#x: its mappings or pages changed, re-uploaded", (unsigned long long)im->serial, im->w, im->h, im->d.format);
                continue;
            }
            if (!im->track || !im->mem) continue;
            // A GPU-written image's content is the GPU's, except a linear one's once its copy-back has run: then the CPU's later writes to the storage are uploaded (vka_wbfollow.h:
            // Mario Tennis Fever clears its 8192x2048 R8 glyph cache on the GPU and rasterizes glyphs into it on the CPU; skipped, every text box was blank). While the copy-back
            // is queued or on the GPU the image waits, and the scan runs again at the next prepare even if the CPU writes nothing more (g_wbf_wait).
            // A block-linear one follows it in the levels the GPU did not write (cpu_lv: wbf_cpu_levels), through their written bands only
            uint32_t cpu_lv = 0;
            if (!wbf_follows(im->gpu_owned, img_wb_kind(im) && g_wbf_on, im->wb_pending, im->wb_fence, done)) {
                if (g_wbf_on && im->gpu_owned && img_wb_kind(im) && (im->wb_pending || done < im->wb_fence)) { g_wbf_wait = 1; im->wbf_waiting = 1; g_wbf_waits++; }
                if (!g_wbf_on || img_wb_kind(im) || !(cpu_lv = wbf_cpu_levels(im->gpu_owned, im->gpu_lv, im->levels))) continue;
            }
            int wbf = im->gpu_owned && !cpu_lv;   // (counted below once its pages were found written: DM_VK_WB_FOLLOW's line)
            uint64_t size = im->L.size;
            if (!im->span) im->span = nvn_dirty_span(im->mem, size);
            if (!nvn_dirty_since_span(im->span, im->mem, size, im->stamp)) continue;
            if (img_edges_clean(im)) continue;
            size_t lo, hi;
            if (!nvn_dirty_bounds_since(im->span, im->mem, size, im->stamp, &lo, &hi)) continue;
            if (!img_own(im, cb)) { g_wbf_wait = 1; im->wbf_waiting = 1; continue; }
            tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem;
            if (wbf) { uint64_t k = ++g_wbf_up; if (k <= 4 || !(k & (k - 1))) VLOG("texture serial %llu %ux%u format %#x: the CPU wrote it after its copy-back, its written part uploaded (%llu so far; %llu scans waited for a copy-back; DM_VK_WB_FOLLOW=0 turns this off)",
                                                                         (unsigned long long)im->serial, im->w, im->h, im->d.format, (unsigned long long)k, (unsigned long long)g_wbf_waits); }
            if (cpu_lv) {   // never the whole texture: its other levels are the GPU's (a pending GPU write over the storage: tried again at the next prepare)
                if (upload_bands_tracked(im, &t, cb, lo, hi, im->stamp, ~cpu_lv)) { did_gpu = 1; uint64_t k = ++g_lvf_up; if (k <= 4 || !(k & (k - 1)))
                    VLOG("texture serial %llu %ux%u format %#x: the CPU wrote levels the GPU did not (GPU-written levels %#x of %u): their written bands uploaded (%llu so far; DM_VK_WB_FOLLOW=0 turns this off)",
                         (unsigned long long)im->serial, im->w, im->h, im->d.format, im->gpu_lv, im->levels, (unsigned long long)k); }
                continue;
            }
            int rows = VKA_ENV("DM_VK_ROWS", 1);
            if (rows && upload_rows_tracked(im, &t, cb, lo, hi)) { did_gpu = 1; continue; }
            if (upload_bands_tracked(im, &t, cb, lo, hi, im->stamp, 0)) { did_gpu = 1; if (g_reup++ < 8) VLOG("texture serial %llu %ux%u format %#x: the bands of its storage that changed re-uploaded", (unsigned long long)im->serial, im->w, im->h, im->d.format); continue; }
            upload_tracked(im, &t, cb);
            did_gpu = 1;
            if (g_reup++ < 8) VLOG("texture serial %llu %ux%u format %#x flags %#x target %d: its storage changed, re-uploaded", (unsigned long long)im->serial, im->w, im->h, im->d.format, im->d.flags, im->d.target);
        }
    }
    #undef IN_VIDEO
    TP(4); g_tp_ids += (uint64_t)g_ntd;
    nvn_pool_use(0);   // (write_tex takes it again for each ID, after letting g_tmu go: never twice on one thread)
    if (!g_set) { g_ntd = g_nsd = 0; if (g_tdflag) memset(g_tdflag, 0, 1 << 20); if (g_sdflag) memset(g_sdflag, 0, 4096 * 4); pthread_mutex_unlock(&g_tmu); return did_gpu; }
    enum { BATCH = 64 }; VkWriteDescriptorSet w[BATCH]; VkDescriptorImageInfo ii[BATCH]; int nw = 0;
    int late[64], nlate = 0; g_prep_n++;   // (slot_late_locked: at most 64 put off at a time)
    for (int k = 0; k < g_ntd; k++) {
        int id = g_tdirty[k]; g_tdflag[id] = 0;
        if (id >= (int)(treg_lookup(id)->img ? g_nimg_slots : g_ntex_slots)) { VRED_ONCE("texture ID %d beyond the table", id); continue; }
        uint64_t ser = 0; write_tex(id, cb, fence, &w[nw], &ii[nw], &ser, &did_gpu);
        if (!w[nw].dstBinding && ser) { int l = slot_late_locked(id, ser); if (l == 1 && nlate < 64) late[nlate++] = id; if (l) continue; }   // (its slot keeps the image it names until a later prepare)
        if (w[nw].pImageInfo->imageView && slot_put_locked((int)w[nw].dstBinding, id, w[nw].pImageInfo->imageView, ser, 2)) nw++;   // (a slot that holds that view already: not written again)
        if (nw == BATCH) { vk.vkUpdateDescriptorSets(V.dev, (uint32_t)nw, w, 0, NULL); nw = 0; }
    }
    g_ntd = 0;
    for (int k = 0; k < nlate; k++) dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, TREG_GPU, late[k]);
    zomb_poll_locked();
    for (int k = 0; k < g_nsd; k++) {
        int id = g_sdirty[k]; g_sdflag[id] = 0;
        if (id >= (int)g_nsamp_slots) { VRED_ONCE("sampler ID %d beyond the table (%u)", id, g_nsamp_slots); continue; }
        VkSampler s = sampler_of(&g_sreg[id], 0); if (!s) continue;
        ii[nw] = (VkDescriptorImageInfo){s, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        w[nw] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_set, .dstBinding = 1, .dstArrayElement = (uint32_t)id, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .pImageInfo = &ii[nw]};
        if (++nw == BATCH) { vk.vkUpdateDescriptorSets(V.dev, (uint32_t)nw, w, 0, NULL); nw = 0; }
    }
    g_nsd = 0;
    if (nw) vk.vkUpdateDescriptorSets(V.dev, (uint32_t)nw, w, 0, NULL);
    TP(5);
    if (g_tp_on && ++g_tp_n == 1000) {
        VLOG("texture prepare per call (us): lock %.0f, prune %.0f, CPU and region writes %.0f, GPU-write scan %.0f, live images %.0f (%d), descriptor writes %.0f (%.1f texture IDs)",
             g_tp[0] / 1e6, g_tp[1] / 1e6, g_tp[2] / 1e6, g_tp[3] / 1e6, g_tp[4] / 1e6, g_nlive, g_tp[5] / 1e6, g_tp_ids / 1000.0);
        memset(g_tp, 0, sizeof g_tp); g_tp_n = g_tp_ids = 0;
    }
    pthread_mutex_unlock(&g_tmu);
    return did_gpu;
}

// ---------- The frame capture (vka_capture.c, DM_NVN_CAPTURE) and its replayer (vka_replay.c) ----------
// Read under the texture lock: a registry entry (0 = none registered at id; *n = the table's size), a sampler entry, whether the CPU wrote a serial before its image existed,
// and an image a texture would share at its first use (same storage and shape: vka_tex_get), with a reference the caller drops (vka_tex_drop)
int vka_cap_treg(int index, tex_t *t, view_t *v, uint8_t *has_v, uint8_t *img, int *n, int *host_id) {
    pthread_mutex_lock(&g_tmu);
    if (n) *n = g_ntreg;
    if (host_id && index >= 0 && index < g_ntreg) *host_id = treg_id(index);
    const treg_ent *te = index >= 0 && index < g_ntreg ? treg_at(index) : NULL;
    int ok = te && te->t.serial;
    if (ok) { *t = te->t; *v = te->v; *has_v = te->has_v; *img = te->img; }
    pthread_mutex_unlock(&g_tmu);
    return ok;
}
int vka_cap_sreg(int id, samp_par *p, int *n) {
    static const samp_par zero;
    pthread_mutex_lock(&g_tmu);
    if (n) *n = g_nsreg;
    int ok = id >= 0 && id < g_nsreg && !sampler_equal(&g_sreg[id], &zero);
    if (ok) *p = g_sreg[id];
    pthread_mutex_unlock(&g_tmu);
    return ok;
}
int vka_cap_cpuw(uint64_t serial) {
    pthread_mutex_lock(&g_tmu);
    int r = vksm_get(&g_cpuw, serial) != NULL;
    pthread_mutex_unlock(&g_tmu);
    return r;
}
vka_img *vka_cap_shared(const tex_t *t) {
    vka_fmt f; vka_img *im = NULL;
    if (!t || !t->mem || !vka_fmt_of(t->d.format, &f)) return NULL;
    pthread_mutex_lock(&g_tmu);
    for (int i = 0; i < g_nlive && !im; i++) if (same_shape(g_live[i], t, &f, 0)) { im = g_live[i]; im->refs++; }
    pthread_mutex_unlock(&g_tmu);
    return im;
}
// ---------- CPU texel reads (nvnTextureReadTexels; the Mac's is mtl_read_texels in nvn_mtl.m) ----------
// The game reads a texture's texels into its own memory. Two sources:
// - the GPU never wrote it: its guest storage holds the content, read (and de-swizzled) there;
// - the GPU wrote it (render target, copy destination, shader image): copied back from its Vulkan image.
// Android used to leave the destination unwritten: Pokémon Pokopia's sky was black (it reads back a GPU-written 30x16 texture). DM_VK_READTEXELS=0: the old behaviour
static pthread_mutex_t g_rtmu = PTHREAD_MUTEX_INITIALIZER;
static VkCommandPool g_rtpool; static VkCommandBuffer g_rtcb; static VkFence g_rtfe; static VkBuffer g_rtbuf; static VkDeviceMemory g_rtmem; static void *g_rtmap; static VkDeviceSize g_rtsize;
static int rt_buf(VkDeviceSize n) {   // the host-visible buffer the GPU copies into, grown to n bytes (under g_rtmu)
    if (g_rtsize >= n) return 1;
    if (g_rtbuf) { vk.vkDestroyBuffer(V.dev, g_rtbuf, NULL); vk.vkFreeMemory(V.dev, g_rtmem, NULL); g_rtbuf = VK_NULL_HANDLE; g_rtmem = VK_NULL_HANDLE; g_rtsize = 0; }
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &g_rtbuf)) { g_rtbuf = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, g_rtbuf, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
    if (t == UINT32_MAX) t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &g_rtmem) || vk.vkBindBufferMemory(V.dev, g_rtbuf, g_rtmem, 0) || vk.vkMapMemory(V.dev, g_rtmem, 0, VK_WHOLE_SIZE, 0, &g_rtmap)) {
        if (g_rtmem) vk.vkFreeMemory(V.dev, g_rtmem, NULL);
        vk.vkDestroyBuffer(V.dev, g_rtbuf, NULL); g_rtbuf = VK_NULL_HANDLE; g_rtmem = VK_NULL_HANDLE; return 0;
    }
    g_rtsize = n; return 1;
}
// Copies region r of the image's level / layers into dst: one copy submitted once the queue is idle (so the GPU's writes are done), then waited for. 0 = not done
static int rt_gpu(vka_img *im, unsigned level, unsigned layer0, const NVNcopyRegion *r, uint8_t *dst, size_t row, size_t img, size_t wb, size_t hb, int nz) {
    uint32_t lv = level;
    if (!vka_img_lv(im, &lv) || im->samples > 1 || (im->aspect & ~(VkImageAspectFlags)VK_IMAGE_ASPECT_COLOR_BIT)) return 0;
    int bw, bh, gbpb = nvn_fmt_bpb(im->d.format, &bw, &bh);
    if (gbpb != im->f.bpb || bw != im->f.bw || bh != im->f.bh) return 0;   // the image is not in the guest's bytes (a substituted format)
    int is3d = im->d.target == NVN_TEXTURE_TARGET_3D;
    VkDeviceSize n = (VkDeviceSize)wb * hb * nz;
    pthread_mutex_lock(&g_rtmu);
    int ok = 0;
    if (!g_rtpool) { VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf};
                     if (vk.vkCreateCommandPool(V.dev, &pi, NULL, &g_rtpool)) g_rtpool = VK_NULL_HANDLE; }
    if (g_rtpool && !g_rtcb) { VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g_rtpool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
                               if (vk.vkAllocateCommandBuffers(V.dev, &ai, &g_rtcb)) g_rtcb = VK_NULL_HANDLE; }
    if (!g_rtfe) { VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; if (vk.vkCreateFence(V.dev, &fi, NULL, &g_rtfe)) g_rtfe = VK_NULL_HANDLE; }
    VkCommandBuffer cb = g_rtcb; VkFence fe = g_rtfe;
    if (cb && fe && rt_buf(n) && vka_queue_idle()) {
        if (!vk.vkResetCommandBuffer(cb, 0) && !vk.vkResetFences(V.dev, 1, &fe)) {
            VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            vk.vkBeginCommandBuffer(cb, &bi);
            VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
            vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
            VkBufferImageCopy c[64]; int nc = 0;
            for (int z = 0; z < nz && nc < 64; z++) {
                uint32_t sl = is3d ? 0 : layer0 + (uint32_t)r->zoffset + (uint32_t)z;
                if (!is3d && sl >= im->layers) break;
                c[nc++] = (VkBufferImageCopy){(VkDeviceSize)z * wb * hb, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, lv, sl, 1},
                                              {r->xoffset, r->yoffset, is3d ? r->zoffset + z : 0}, {(uint32_t)r->width, (uint32_t)(r->height > 0 ? r->height : 1), 1}};
            }
            if (nc) vk.vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, g_rtbuf, (uint32_t)nc, c);
            VkMemoryBarrier hb_ = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
            vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb_, 0, NULL, 0, NULL);
            vk.vkEndCommandBuffer(cb);
            VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
            { void vka_gp_foreign(const char *); vka_gp_foreign("target readback"); }   // (DM_VK_GPUPROF timeline)
            pthread_mutex_lock(&V.qmu); VkResult sr = vk.vkQueueSubmit(V.q, 1, &si, fe); pthread_mutex_unlock(&V.qmu);
            if (nc == nz && !sr && !vk.vkWaitForFences(V.dev, 1, &fe, VK_TRUE, vka_hang_ns())) {
                for (int z = 0; z < nz; z++) for (size_t y = 0; y < hb; y++) memcpy(dst + z * img + y * row, (uint8_t *)g_rtmap + ((size_t)z * hb + y) * wb, wb);
                ok = 1;
            }
        }
    }
    pthread_mutex_unlock(&g_rtmu);
    return ok;
}
// The WriteTexels boxes still queued for im that a read of region r touches, copied before the GPU is read (a prepare may drain the queue meanwhile), then laid over the
// rows read, in call order: the image itself gets them at the next submission only (Asterwake 2.0.0 reg_read_end)
static tex_region_write_t *reg_pending(const vka_img *im, unsigned level, int *n) {
    tex_region_write_t *a = NULL; *n = 0;
    pthread_mutex_lock(&g_tmu);
    for (int i = 0; i < g_nreg_writes; i++) {
        const tex_region_write_t *w = &g_reg_writes[i];
        if (w->im != im || w->level != level) continue;
        tex_region_write_t *p = realloc(a, (size_t)(*n + 1) * sizeof *a); uint8_t *d = p ? malloc(w->size) : NULL; if (p) a = p;
        if (!d) { VRED_ONCE("ReadTexels: no memory for the writes queued since the last submission: read without them"); break; }
        memcpy(d, w->data, w->size); a[*n] = *w; a[(*n)++].data = d;
    }
    pthread_mutex_unlock(&g_tmu);
    return a;
}
static void reg_apply(tex_region_write_t *a, int n, const vka_img *im, unsigned first, int nz, const NVNcopyRegion *r, uint8_t *dst, size_t row, size_t img) {   // dst NULL: only freed
    int bw = im->f.bw, bh = im->f.bh, bpb = im->f.bpb, vol = im->d.target == NVN_TEXTURE_TARGET_3D;   // (in blocks: both boxes start on block corners)
    int x = r->xoffset / bw, y = r->yoffset / bh, x1 = x + (r->width + bw - 1) / bw, y1 = y + ((r->height > 0 ? r->height : 1) + bh - 1) / bh;
    for (int i = 0; i < n; i++) {
        const tex_region_write_t *w = &a[i]; unsigned sl = vol ? (unsigned)w->z : w->layer;
        int wx = w->x / bw, wy = w->y / bh, wn = ((int)w->w + bw - 1) / bw, wm = ((int)w->h + bh - 1) / bh;
        int a0 = x > wx ? x : wx, a1 = x1 < wx + wn ? x1 : wx + wn, b0 = y > wy ? y : wy, b1 = y1 < wy + wm ? y1 : wy + wm;
        if (dst && sl >= first && sl < first + (unsigned)nz && a0 < a1) for (int j = b0; j < b1; j++)
            memcpy(dst + (sl - first) * img + (size_t)(j - y) * row + (size_t)(a0 - x) * bpb, w->data + ((size_t)(j - wy) * wn + (a0 - wx)) * bpb, (size_t)(a1 - a0) * bpb);
        free(w->data);
    }
    free(a);
}
// A linear texture whose copy-back has run: its storage holds the GPU's result plus what the CPU wrote since, so a read takes it (Asterwake 2.0.0 rt_pin_linear; the image
// alone lost the CPU's rows). 1 = the pool is held (nvn_pool_use) until the caller has copied the rows
static int rt_pin_linear(vka_img *im, const tex_t *t) {
    if (!(t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) || !t->pool || !t->mem || t->d.target != NVN_TEXTURE_TARGET_2D || !VKA_ENV("DM_VK_WB_FOLLOW", 1)) return 0;
    nvn_pool_use(1);
    unsigned pf = 0; int sp = 0; uint64_t gen = nvn_pool_live(t->pool, &pf, &sp);
    pthread_mutex_lock(&g_tmu);
    int ok = gen && !sp && !(pf & (NVN_MEMORY_POOL_FLAGS_VIRTUAL | NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS)) && im->serial == t->serial && im->mem == t->mem && im->pool == t->pool && im->pgen == gen &&
             im->d.format == t->d.format && im->d.width == t->d.width && im->d.height == t->d.height && im->levels == 1 && im->layers == 1 && !im->par && !im->is_video &&
             img_wb_kind(im) == 1 && wbf_follows(1, 1, im->wb_pending, im->wb_fence, vka_done());
    pthread_mutex_unlock(&g_tmu);
    if (!ok) nvn_pool_use(0);
    return ok;
}
// (hle_nvn.c read_texels: the game has waited for the GPU, as NVN requires; row and img are dst's pitches)
void mtl_read_texels(const tex_t *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, uint8_t *dst, size_t row, size_t img) {
    if (!t || !r || !dst || !VKA_ENV("DM_VK_READTEXELS", 1)) return;
    int bw, bh, bpb = nvn_fmt_bpb(t->d.format, &bw, &bh);
    int nz = r->depth > 0 ? r->depth : 1, is3d = t->d.target == NVN_TEXTURE_TARGET_3D;
    if (!bpb || r->width <= 0) return;
    int rh = r->height > 0 ? r->height : 1;
    size_t wb = ((size_t)r->width + bw - 1) / bw * bpb, hb = ((size_t)rh + bh - 1) / bh, x0 = (size_t)(r->xoffset / bw) * bpb, y0 = (size_t)r->yoffset / bh;
    if (level >= 32 || level >= t->d.levels) return;
    uint32_t lw = t->d.width >> level ? t->d.width >> level : 1, lh = t->d.height >> level ? t->d.height >> level : 1, lz = is3d ? (t->d.depth >> level ? t->d.depth >> level : 1) : 1;
    size_t lp = ((size_t)lw + bw - 1) / bw * bpb, lr = ((size_t)lh + bh - 1) / bh;
    // The region in whole blocks must lie inside the level, its depth or the texture's layers (as WriteTexels); summed in 64 bits, so a huge size cannot wrap. Outside: zeros
    int inside = r->xoffset >= 0 && r->yoffset >= 0 && r->zoffset >= 0 && r->height >= 0 && r->depth >= 0 &&
                 (uint64_t)r->xoffset / bw + ((uint64_t)r->width + bw - 1) / bw <= lp / bpb && (uint64_t)r->yoffset / bh + ((uint64_t)rh + bh - 1) / bh <= lr &&
                 (is3d ? (uint64_t)r->zoffset + nz <= lz : (uint64_t)layer0 + r->zoffset + nz <= t->L.layers);
    vka_img *im = inside && vka_ok() ? vka_tex_acquire(t->serial) : NULL;
    int gpu = im && im->gpu_owned, done = 0; const char *how = "storage";
    int pinned = gpu && !level && !layer0 && !r->zoffset && nz == 1 && rt_pin_linear(im, t);
    // Vulkan's copy takes offsets on block corners and an extent of whole blocks or one reaching the level's edge, no larger than the level in texels; else the storage is read
    if (gpu && !pinned && !(r->xoffset % bw) && !(r->yoffset % bh) && (!(r->width % bw) || (uint64_t)r->xoffset + r->width >= lw) && (!(rh % bh) || (uint64_t)r->yoffset + rh >= lh)) {
        NVNcopyRegion g = *r;
        if ((uint64_t)g.xoffset + g.width > lw) g.width = (int)(lw - (uint32_t)g.xoffset);
        g.height = (uint64_t)g.yoffset + rh > lh ? (int)(lh - (uint32_t)g.yoffset) : rh;
        int np; tex_region_write_t *pw = reg_pending(im, level, &np);
        done = rt_gpu(im, level, layer0, &g, dst, row, img, wb, hb, nz);
        reg_apply(pw, np, im, (is3d ? 0 : layer0) + (unsigned)r->zoffset, nz, &g, done ? dst : NULL, row, img);
    }
    if (gpu && !pinned) how = done ? "image (GPU-written)" : "storage (the GPU-written image could not be copied back)";
    if (!done && inside && t->mem) {   // from guest storage
        const uint8_t *mem = t->mem; uint8_t *part = NULL;
        if (t->pool && pool_sparse(t->pool)) {   // through the page table, unmapped pages as 0 (the range itself may be inaccessible)
            if ((part = malloc(t->L.size ? t->L.size : 1))) { nvn_sparse_copy(t->pool, part, (uint64_t)(uintptr_t)t->mem, t->L.size); mem = part; }
            else mem = NULL;
        }
        if (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) {   // rows at the texture's pitch (level 0, as the uploads take it)
            size_t pitch = nvn_tex_linear_stride(&t->d, &t->L, lp);
            if (mem && level == 0 && !is3d && pitch >= lp) {
                for (int z = 0; z < nz; z++) { uint64_t lo = (uint64_t)(layer0 + r->zoffset + z) * t->L.layer_size;
                    for (size_t y = 0; y < hb; y++) { uint64_t so = lo + (y0 + y) * pitch + x0; if (so + wb <= t->L.size) memcpy(dst + z * img + y * row, mem + so, wb); else memset(dst + z * img + y * row, 0, wb); } }
                done = 1;
            }
        } else if (mem) {   // block-linear: the whole level de-swizzled, then the region's rows copied
            uint8_t *lin = lp <= SIZE_MAX / lr / lz ? malloc(lp * lr * lz) : NULL; done = lin != NULL;
            for (int z = 0; z < nz && lin; z++) {
                unsigned layer = is3d ? 0 : layer0 + (unsigned)r->zoffset + (unsigned)z;
                if ((is3d && z == 0) || !is3d) if (nvn_deswizzle(&t->d, level, layer, mem, lin, lp)) { done = 0; break; }
                const uint8_t *src = lin + (is3d ? ((size_t)r->zoffset + z) * lp * lr : 0);
                for (size_t y = 0; y < hb && y0 + y < lr; y++) memcpy(dst + z * img + y * row, src + (y0 + y) * lp + x0, wb);
            }
            free(lin);
        }
        free(part);
    }
    if (pinned) nvn_pool_use(0);
    if (!done) memset(dst, 0, img * (size_t)(nz - 1) + row * (hb - 1) + wb);   // zeros rather than whatever dst held
    static _Atomic int nl; if (atomic_fetch_add(&nl, 1) < 8)
        VLOG("%sReadTexels: texture serial %llu %ux%ux%u target %d format %#x flags %#x level %u layer %u, region %d,%d,%d %dx%dx%d: read from its %s%s", done ? "" : "[RED] ",
             (unsigned long long)t->serial, t->d.width, t->d.height, t->d.depth, t->d.target, t->d.format, t->d.flags, level, layer0, r->xoffset, r->yoffset, r->zoffset, r->width, r->height, r->depth,
             done ? how : "nothing readable", done ? "" : ": zeros");
    if (im) vka_tex_drop(im);
}
#endif
