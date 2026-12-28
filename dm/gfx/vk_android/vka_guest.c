// Guest Vulkan on the device's Vulkan (docs/reference/rendering.md "Guest Vulkan passed through to the device's driver"): for games that render with Vulkan
// themselves instead of NVN (Super Mario 3D All-Stars' Super Mario 64 and Super Mario Sunshine, Super Mario Galaxy, Hades, Minecraft, Re:ZERO). The game imports
// the vk* entry points from the SDK's Vulkan loader (subsdk0), which the host does not load; they bind to the functions here through the host's import table
// (hle.h swhle), as on the Mac (dm/gfx/vk/hle_vk.m, Vulkan on Metal). Here they go to the phone's own driver, the device the NVN replay made (vka_dev.c), so the
// game's ARM64 code calls the driver as a native Android app would:
//   · one physical device shaped like the Switch's Tegra X1 where the game reads its identity (vendor, name, API 1.1, one queue family with 16 queues), and the
//     phone's own where a value is a promise the driver must keep (limits, alignments, formats, features masked to what the Tegra has);
//   · the game's VkInstance, VkPhysicalDevice, VkDevice and every VkQueue are the replay's (V.inst, V.pd, V.dev, V.q): the game's handles are real driver handles, so
//     most calls go straight to the driver through a three-instruction trampoline (GVT) that only clears the allocator argument (the driver never calls the game's
//     allocation callbacks);
//   · memory: the Tegra's three memory types (device local, host visible, host cached) stand for three of the phone's, and memory requirements are translated;
//   · the WSI is the host's: the nn::vi surface is a token, a swapchain's images are images made here (vka_img), and a present hands the image to the replay's present
//     thread (vka_present.c vka_present_guest) as the NVN window texture is: the same scaling, rotation, overlay and pacing;
//   · queue submissions take the replay's queue lock (V.qmu), and a present signals the replay's timeline (V.tl) with a fence of its ledger, which the present waits for;
//   · what the Switch's driver lets pass and the phone's does not is fixed on the way: attachments opened or stored with DONT_CARE keep their contents (NVIDIA's driver
//     does not discard), descriptor sets freed after their pool was reset or destroyed, a swapchain's images destroyed by the game, ArrayStride on struct members (Hagi).
// The functions that call into the driver's compiler or wait run on the thread's big host stack (hle_bigstack.c): a game thread's stack may be small.
// Switches: DM_VK_GUEST_LOG=1 logs object creation; DM_VK_GUEST_KEEP=0 leaves DONT_CARE attachments to the driver.
#include "vka.h"
#include "vka_rsrange.h"
#include "vka_uaspace.h"
#include "vka_pdtab.h"
#include "../../host/hle.h"
#include <vulkan/vulkan_vi.h>
#include <string.h>
#include <time.h>
#if __has_include("game_profile.h")
#include "game_profile.h"
#endif
// The fixes below that only some games need are on where the game's profile names them (game.tsv guest_vk; dm/games/game.py), off for every other game; each has a
// DM_VK_GUEST_* switch that overrides the profile (read once)
#ifndef DM_GAME_GVK_MAILBOX
#define DM_GAME_GVK_MAILBOX 0
#endif
#ifndef DM_GAME_GVK_RESOLVE_AGAIN
#define DM_GAME_GVK_RESOLVE_AGAIN 0
#endif
#ifndef DM_GAME_GVK_ALIGN_UPLOADS
#define DM_GAME_GVK_ALIGN_UPLOADS 0
#endif
#ifndef DM_GAME_GVK_PCACHE
#define DM_GAME_GVK_PCACHE 0
#endif
#ifndef DM_GAME_GVK_PDEDUP
#define DM_GAME_GVK_PDEDUP 0
#endif
#ifndef DM_GAME_GVK_HIGH_RATE
#define DM_GAME_GVK_HIGH_RATE 0
#endif

void mtl_present_progress(uint64_t *queued, uint64_t *done);
void mtl_present_wait_until(uint64_t ticket, uint64_t deadline);
void mtl_present_wait(uint64_t ticket);   // vka_present.c
int mtl_fps_target(void);                 // vka_present.c: 60, or DM_FPS
void dm_vi_layer_crop(int c[4]);          // hle_vi.c: x, y, w, h the game last cropped its layer to (all 0 = none)

#define GLOG(...) LOG("[gvk] " __VA_ARGS__)
#define GRED(...) LOG("[RED] gvk: " __VA_ARGS__)
#define GRED_ONCE(...) do { static _Atomic int once_; if (!atomic_exchange(&once_, 1)) GRED(__VA_ARGS__); } while (0)
static int g_log;
#define OLOG(...) do { if (g_log) GLOG(__VA_ARGS__); } while (0)

// GV: one Vulkan function implemented here, checked against its PFN_ type and registered in the host's import table under its own name
#define GV(name, ret, ...)                                                                       \
    static ret h_##name(__VA_ARGS__);                                                            \
    static const PFN_##name chk_##name __attribute__((unused)) = h_##name;                       \
    PLAT_TABLE(swhle) static const hle_ent gve_##name = {#name, (void *)h_##name};               \
    static ret h_##name(__VA_ARGS__)
// GVB: the same, run on the thread's big host stack (hle_bigstack.c; register arguments only, at most 8)
#define GVB(name, ret, ...)                                                                      \
    static ret h_##name(__VA_ARGS__) __attribute__((used));                                      \
    static const PFN_##name chk_##name __attribute__((unused)) = h_##name;                       \
    extern const char h_##name##_bs[];                                                           \
    __asm__(".text\n.p2align 2\n.globl " PLAT_ASM_SYM(h_##name##_bs) "\n" PLAT_ASM_HIDDEN " " PLAT_ASM_SYM(h_##name##_bs) "\n" PLAT_ASM_SYM(h_##name##_bs) ":\n" \
            "    adrp x16, " PLAT_ASM_PAGE(h_##name) "\n    add x16, x16, " PLAT_ASM_PAGEOFF(h_##name) "\n    b " PLAT_ASM_SYM(dm_bigstack_enter) "\n"); \
    PLAT_TABLE(swhle) static const hle_ent gve_##name = {#name, (void *)(uintptr_t)h_##name##_bs}; \
    static ret h_##name(__VA_ARGS__)

// GVT: a function passed to the driver unchanged but for the allocator argument: the trampoline loads the driver's entry point from its slot (filled when the device
// is up), clears register x<z> (the VkAllocationCallbacks pointer; -1: none) and jumps there, so every argument, those on the stack too, reaches the driver as the
// game passed it. A call before the slot is filled ends in gv_unbound with the function's name (a red line, the call returns 0)
#define GV_Z_NONE ""
#define GV_Z1 "    mov x1, xzr\n"
#define GV_Z2 "    mov x2, xzr\n"
#define GV_Z3 "    mov x3, xzr\n"
#define GV_Z4 "    mov x4, xzr\n"
#define GVT(name, z)                                                                             \
    __attribute__((visibility("hidden"), used)) void *gvs_##name;                                \
    __attribute__((visibility("hidden"), used)) const char gvn_##name[] = #name;                 \
    extern const char gvt_##name[];                                                              \
    __asm__(".text\n.p2align 2\n.globl " PLAT_ASM_SYM(gvt_##name) "\n" PLAT_ASM_HIDDEN " " PLAT_ASM_SYM(gvt_##name) "\n" PLAT_ASM_SYM(gvt_##name) ":\n" \
            "    adrp x16, " PLAT_ASM_PAGE(gvs_##name) "\n    ldr x16, [x16, " PLAT_ASM_PAGEOFF(gvs_##name) "]\n" z \
            "    cbz x16, 1f\n    br x16\n1:\n    adrp x0, " PLAT_ASM_PAGE(gvn_##name) "\n    add x0, x0, " PLAT_ASM_PAGEOFF(gvn_##name) "\n    b " PLAT_ASM_SYM(gv_unbound) "\n"); \
    PLAT_TABLE(swhle) static const hle_ent gve_##name = {#name, (void *)(uintptr_t)gvt_##name};

// The driver call a game thread is in, for a crash inside the driver (gv_fault: one line in the crash report). GV_IN at the top of a function here
static __thread const char *gv_cur;
static void gv_out(const char **p) { gv_cur = *p; }
#define GV_IN(name) const char *gv_prev_ __attribute__((cleanup(gv_out))) = gv_cur; gv_cur = name
static int gv_fault(void *addr, int is_write, void *uc) {
    (void)uc; if (gv_cur) LOG("[gvk] fault at %p (%s) inside %s, called by the game", addr, is_write ? "write" : "read", gv_cur);
    return 0;
}
__attribute__((visibility("hidden"), used)) uint64_t gv_unbound(const char *name);
__attribute__((visibility("hidden"), used)) uint64_t gv_unbound(const char *name) {
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) GRED("%s called before the device was made (or the driver has no such entry point): returns 0", name);
    return 0;
}

// The functions that go to the driver unchanged (X(name, allocator register)). Instance-level ones (I) are filled from V.inst, the others from V.dev
#define GV_PASS_I(X) \
    X(vkGetPhysicalDeviceSparseImageFormatProperties, GV_Z_NONE) X(vkGetPhysicalDeviceSparseImageFormatProperties2, GV_Z_NONE) \
    X(vkGetPhysicalDeviceExternalBufferProperties, GV_Z_NONE) X(vkGetPhysicalDeviceExternalSemaphoreProperties, GV_Z_NONE) X(vkGetPhysicalDeviceExternalFenceProperties, GV_Z_NONE)
#define GV_PASS_D(X) \
    X(vkFlushMappedMemoryRanges, GV_Z_NONE) X(vkInvalidateMappedMemoryRanges, GV_Z_NONE) \
    X(vkGetDeviceMemoryCommitment, GV_Z_NONE) \
    X(vkCreateBuffer, GV_Z2) X(vkDestroyBuffer, GV_Z2) X(vkBindBufferMemory, GV_Z_NONE) X(vkBindBufferMemory2, GV_Z_NONE) \
    X(vkCreateBufferView, GV_Z2) X(vkDestroyBufferView, GV_Z2) \
    \
    X(vkGetImageSparseMemoryRequirements, GV_Z_NONE) X(vkGetImageSparseMemoryRequirements2, GV_Z_NONE) \
    X(vkDestroyImageView, GV_Z2) X(vkCreateSampler, GV_Z2) X(vkDestroySampler, GV_Z2) \
    X(vkCreateSamplerYcbcrConversion, GV_Z2) X(vkDestroySamplerYcbcrConversion, GV_Z2) \
    X(vkCreateDescriptorSetLayout, GV_Z2) X(vkDestroyDescriptorSetLayout, GV_Z2) X(vkGetDescriptorSetLayoutSupport, GV_Z_NONE) \
    X(vkUpdateDescriptorSets, GV_Z_NONE) X(vkCreateDescriptorUpdateTemplate, GV_Z2) X(vkDestroyDescriptorUpdateTemplate, GV_Z2) X(vkUpdateDescriptorSetWithTemplate, GV_Z_NONE) \
    X(vkCreatePipelineLayout, GV_Z2) X(vkDestroyPipelineLayout, GV_Z2) X(vkGetRenderAreaGranularity, GV_Z_NONE) \
    X(vkCreateFramebuffer, GV_Z2) X(vkDestroyFramebuffer, GV_Z2) \
    X(vkCreatePipelineCache, GV_Z2) X(vkDestroyPipelineCache, GV_Z2) X(vkGetPipelineCacheData, GV_Z_NONE) X(vkMergePipelineCaches, GV_Z_NONE) X(vkDestroyPipeline, GV_Z2) \
    X(vkCreateCommandPool, GV_Z2) X(vkDestroyCommandPool, GV_Z2) X(vkResetCommandPool, GV_Z_NONE) X(vkTrimCommandPool, GV_Z_NONE) \
    X(vkAllocateCommandBuffers, GV_Z_NONE) X(vkFreeCommandBuffers, GV_Z_NONE) X(vkResetCommandBuffer, GV_Z_NONE) \
    X(vkCreateEvent, GV_Z2) X(vkDestroyEvent, GV_Z2) X(vkGetEventStatus, GV_Z_NONE) X(vkSetEvent, GV_Z_NONE) X(vkResetEvent, GV_Z_NONE) \
    X(vkCreateFence, GV_Z2) X(vkDestroyFence, GV_Z2) X(vkResetFences, GV_Z_NONE) X(vkGetFenceStatus, GV_Z_NONE) \
    X(vkCreateSemaphore, GV_Z2) X(vkDestroySemaphore, GV_Z2) X(vkGetSemaphoreCounterValue, GV_Z_NONE) X(vkSignalSemaphore, GV_Z_NONE) \
    X(vkGetBufferDeviceAddress, GV_Z_NONE) X(vkGetBufferOpaqueCaptureAddress, GV_Z_NONE) X(vkGetDeviceMemoryOpaqueCaptureAddress, GV_Z_NONE) \
    X(vkCmdBindPipeline, GV_Z_NONE) X(vkCmdSetViewport, GV_Z_NONE) X(vkCmdSetScissor, GV_Z_NONE) X(vkCmdSetLineWidth, GV_Z_NONE) X(vkCmdSetDepthBias, GV_Z_NONE) \
    X(vkCmdSetBlendConstants, GV_Z_NONE) X(vkCmdSetDepthBounds, GV_Z_NONE) X(vkCmdSetStencilCompareMask, GV_Z_NONE) X(vkCmdSetStencilWriteMask, GV_Z_NONE) \
    X(vkCmdSetStencilReference, GV_Z_NONE) X(vkCmdBindDescriptorSets, GV_Z_NONE) X(vkCmdBindIndexBuffer, GV_Z_NONE) X(vkCmdBindVertexBuffers, GV_Z_NONE) \
    X(vkCmdDraw, GV_Z_NONE) X(vkCmdDrawIndexed, GV_Z_NONE) X(vkCmdDrawIndirect, GV_Z_NONE) X(vkCmdDrawIndexedIndirect, GV_Z_NONE) \
    X(vkCmdDrawIndirectCount, GV_Z_NONE) X(vkCmdDrawIndexedIndirectCount, GV_Z_NONE) \
    X(vkCmdDispatch, GV_Z_NONE) X(vkCmdDispatchIndirect, GV_Z_NONE) X(vkCmdDispatchBase, GV_Z_NONE) X(vkCmdSetDeviceMask, GV_Z_NONE) \
    \
    \
    X(vkCmdClearAttachments, GV_Z_NONE) X(vkCmdSetEvent, GV_Z_NONE) X(vkCmdResetEvent, GV_Z_NONE) X(vkCmdWaitEvents, GV_Z_NONE) \
    X(vkCmdPipelineBarrier2, GV_Z_NONE) \
    X(vkCmdWriteTimestamp, GV_Z_NONE) X(vkCmdPushConstants, GV_Z_NONE) \
    X(vkCmdExecuteCommands, GV_Z_NONE) \
    X(vkCmdBeginRenderPass2, GV_Z_NONE) X(vkCmdNextSubpass2, GV_Z_NONE) X(vkCmdEndRenderPass2, GV_Z_NONE)
#define GV_TRAMP(name, z) GVT(name, z)
GV_PASS_I(GV_TRAMP)
GV_PASS_D(GV_TRAMP)

// ---------- The driver's entry points the functions here call ----------
#define GV_REAL_D(X) \
    X(vkQueueSubmit) X(vkQueueSubmit2) X(vkQueueWaitIdle) X(vkQueueBindSparse) X(vkAllocateMemory) X(vkGetBufferMemoryRequirements) X(vkGetBufferMemoryRequirements2) \
    X(vkGetImageMemoryRequirements) X(vkGetImageMemoryRequirements2) X(vkCreateImage) X(vkDestroyImage) X(vkCreateRenderPass) X(vkCreateRenderPass2) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) X(vkFreeDescriptorSets) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateGraphicsPipelines) X(vkCreateComputePipelines) X(vkWaitForFences) X(vkWaitSemaphores) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) X(vkMapMemory) X(vkUnmapMemory) X(vkFreeMemory) X(vkBindImageMemory) X(vkBindImageMemory2) X(vkGetImageSubresourceLayout) X(vkCreateImageView) X(vkCreateFramebuffer) X(vkDestroyRenderPass) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdNextSubpass) X(vkCmdCopyBuffer) X(vkCmdCopyImage) X(vkCmdBlitImage) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdUpdateBuffer) X(vkCmdFillBuffer) X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) X(vkCmdResolveImage) X(vkResetCommandBuffer) X(vkCmdBeginQuery) X(vkCmdEndQuery) X(vkCmdResetQueryPool) X(vkResetQueryPool) X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkCmdCopyQueryPoolResults) X(vkGetQueryPoolResults)
#define GV_DECL(f) PFN_##f f;
static struct { GV_REAL_D(GV_DECL) } R;

static void ua_slots(void);    // ("Buffer-to-image copies": the driver's functions that make the upload space, set before any command buffer is recorded)
static void cbs_slots(void);   // ("Buffer-to-image copies": command buffers' upload space back when they are freed or their pool reset or destroyed)
static void pd_slots(void);    // ("Pipelines made again": vkDestroyPipeline and vkDestroyPipelineLayout through the dedup table)
static void rs_slots(void);    // ("Render passes": the framebuffers' and views' slots through the functions that note and forget them)
static int g_rs_on;   // the resolve after a render pass is on for this game (set once, in gv_up)
static int g_ua_on;   // the aligned uploads are on for this game (set once, in gv_up)
static int g_pc_on;   // the host's pipeline cache is on for this game (set once, in gv_up)
static _Atomic int g_up;   // 1 the device is up and the slots are filled, -1 no device
static pthread_mutex_t g_up_mu = PTHREAD_MUTEX_INITIALIZER;
static int gv_up(void) {
    int s = atomic_load_explicit(&g_up, memory_order_acquire);
    if (s) return s > 0;
    pthread_mutex_lock(&g_up_mu);
    if (!atomic_load(&g_up)) {
        g_log = VKA_ENV("DM_VK_GUEST_LOG", 0);
        int ok = vka_init();
        if (ok) {
#define FILL_I(name, z) gvs_##name = (void *)vk.vkGetInstanceProcAddr(V.inst, #name);
#define FILL_D(name, z) gvs_##name = (void *)vk.vkGetDeviceProcAddr(V.dev, #name);
#define FILL_R(name) R.name = (PFN_##name)vk.vkGetDeviceProcAddr(V.dev, #name);
            GV_PASS_I(FILL_I) GV_PASS_D(FILL_D) GV_REAL_D(FILL_R)
#undef FILL_I
#undef FILL_D
#undef FILL_R
            g_rs_on = VKA_ENV("DM_VK_GUEST_RESOLVE", DM_GAME_GVK_RESOLVE_AGAIN) != 0;
            g_ua_on = VKA_ENV("DM_VK_GUEST_ALIGN_UPLOADS", DM_GAME_GVK_ALIGN_UPLOADS) != 0;
            g_pc_on = VKA_ENV("DM_VK_GUEST_PCACHE", DM_GAME_GVK_PCACHE) != 0;
            rs_slots();
            ua_slots();
            cbs_slots();
            pd_slots();
            dm_fault_hook_register(gv_fault);
            if (V.qf != 0) GRED("the device's graphics queue family is %u, not 0: the game's queue family indices (0) are not translated", V.qf);
        }
        atomic_store_explicit(&g_up, ok ? 1 : -1, memory_order_release);
        GLOG("guest Vulkan on %s: %s", V.props.deviceName, ok ? "the device is up, the game's calls go to its driver" : "no Vulkan device: the game's calls fail");
    }
    pthread_mutex_unlock(&g_up_mu);
    return atomic_load(&g_up) > 0;
}

// ---------- Small tables ----------
// An open-addressing set of 64-bit keys with a value (0 is never a key); under the caller's lock
typedef struct { uint64_t *k, *v; uint32_t cap, n, dead; } gv_map;
static uint64_t gv_hash(uint64_t k) { k ^= k >> 33; k *= 0xff51afd7ed558ccdull; k ^= k >> 33; return k; }
static int gv_map_find(const gv_map *m, uint64_t k) {
    if (!m->cap) return -1;
    for (uint32_t i = (uint32_t)gv_hash(k) & (m->cap - 1);; i = (i + 1) & (m->cap - 1)) {
        if (m->k[i] == k) return (int)i;
        if (!m->k[i]) return -1;
    }
}
static void gv_map_put(gv_map *m, uint64_t k, uint64_t v);
static void gv_map_grow(gv_map *m) {
    gv_map o = *m; m->cap = o.cap ? o.cap * 2 : 256; m->n = m->dead = 0;
    if ((o.n - o.dead) * 4 < o.cap && o.cap) m->cap = o.cap;   // mostly tombstones: rebuild at the same size
    m->k = calloc(m->cap, 8); m->v = calloc(m->cap, 8);
    for (uint32_t i = 0; i < o.cap; i++) if (o.k[i] && o.k[i] != ~0ull) gv_map_put(m, o.k[i], o.v[i]);
    free(o.k); free(o.v);
}
static void gv_map_put(gv_map *m, uint64_t k, uint64_t v) {
    int f = gv_map_find(m, k); if (f >= 0) { m->v[f] = v; return; }
    if ((m->n + 1) * 4 > m->cap * 3) gv_map_grow(m);
    for (uint32_t i = (uint32_t)gv_hash(k) & (m->cap - 1);; i = (i + 1) & (m->cap - 1))
        if (!m->k[i]) { m->k[i] = k; m->v[i] = v; m->n++; return; }
}
static void gv_map_del(gv_map *m, uint64_t k) { int f = gv_map_find(m, k); if (f >= 0) { m->k[f] = ~0ull; m->v[f] = 0; m->dead++; } }

// ---------- Pipelines made again: one driver pipeline per content (dedup) ----------
// Mewgenics (SDL's GPU layer under its OGLtoSDL draw path) looks its pipelines up by a key that hashes object addresses, misses at some screens every frame and makes the
// same pipeline again (about 3 a frame at a battle prompt), never destroying one: with the host's pipeline cache each call no longer compiles, but it is still a driver
// call and a new driver object each time (resident memory grew ~6 MB a minute). A vkCreateGraphicsPipelines whose create info is equal in content to one made before
// gets that pipeline back; each handle counts the game's references and goes to the driver's vkDestroyPipeline at the last one. The key is the create info serialized
// field by field (state Vulkan ignores is not read: tessellation without tessellation stages, viewport/multisample/depth/blend under rasterizer discard, dynamic
// viewports/scissors, depth state without a depth attachment, blend state without colour attachments), with the render pass by its content (SDL makes a render pass
// for each pipeline and destroys it: handles come back for other passes; a pipeline is valid with any compatible pass, and equal content is compatible), and the shader
// modules and layout by handle (an entry goes from the lookup when one of them is destroyed). A hit is confirmed by comparing the whole key. A create this does not
// understand (several at once, derivative or unknown flags, an unknown pNext structure, an unexpected shape) is made as the game asked and counted.
// On where the profile says so (guest_vk pdedup: Mewgenics); DM_VK_GUEST_PDEDUP=0/1 overrides (read once, at device creation). DM_VK_GUEST_LOG=1 logs the counts every 60 s
enum { PDR_COUNT, PDR_FLAGS, PDR_PNEXT, PDR_RP, PDR_SHAPE, PDR_CAP, PDR_MEM, PDR_N };
static const char *const pd_rname[PDR_N] = {"several", "flags", "pNext", "render pass", "shape", "table full", "memory"};
enum { PD_MAXSUB = 32 };
typedef struct { uint8_t *p; size_t n, cap; int bad; } pd_buf;   // bad: 0 or PDR_* + 1
static void pd_put(pd_buf *b, const void *v, size_t n) {
    if (b->bad || !n) return;
    if (b->n + n > b->cap) { size_t c = b->cap ? b->cap * 2 : 1024; while (c < b->n + n) c *= 2; uint8_t *q = realloc(b->p, c); if (!q) { b->bad = PDR_MEM + 1; return; } b->p = q; b->cap = c; }
    memcpy(b->p + b->n, v, n); b->n += n;
}
static void pd_u32(pd_buf *b, uint32_t v) { pd_put(b, &v, 4); }
static void pd_u64(pd_buf *b, uint64_t v) { pd_put(b, &v, 8); }
#define PD_FAIL(b, r) do { if (!(b)->bad) (b)->bad = (r) + 1; return; } while (0)
// A render pass's content (what was asked of vkCreateRenderPass / 2), and per subpass whether it has a depth/stencil attachment and how many colour attachments
typedef struct { int nodedup; uint32_t nsub; uint8_t ds[PD_MAXSUB], nc[PD_MAXSUB], cu[PD_MAXSUB]; size_t n; uint8_t b[]; } pd_rp;
static int g_pd_on;
static pthread_mutex_t g_pd_mu = PTHREAD_MUTEX_INITIALIZER;   // the render passes
static gv_map g_pd_rps;   // render pass → pd_rp (malloc'd)
// The table (vka_pdtab.h, its own lock): entries by key, each pipeline's references, and the entries that name each module and layout, so a module's or layout's
// destroy looks only at the entries that name it (not at every chain, under the lock, at each destroy)
static pdt g_pdt; static int g_pdt_up;
static _Atomic uint64_t g_pd_c[8], g_pd_pass[PDR_N];   // creates, hits, misses, races, dropped entries, driver destroys, modules made, modules destroyed
static PFN_vkDestroyPipeline pd_real_destroy; static PFN_vkDestroyPipelineLayout pd_real_dlayout;
static uint64_t pd_hash(const uint8_t *p, size_t n) {
    uint64_t h = 0x9e3779b97f4a7c15ull ^ n; size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, p + i, 8); h = (h ^ gv_hash(w ^ (uint64_t)i)) * 0xbf58476d1ce4e5b9ull; h ^= h >> 31; }
    uint64_t w = 0; memcpy(&w, p + i, n - i); h = (h ^ gv_hash(w ^ 0x94d049bb133111ebull)) * 0xbf58476d1ce4e5b9ull;
    return gv_hash(h ^ h >> 29);
}
static uint8_t pd_used(uint32_t n, const void *refs, size_t stride) {   // colour attachments in use (blend state is ignored without one); attachment is each ref's first member
    uint32_t u = 0; for (uint32_t i = 0; refs && i < n && i < 64; i++) { uint32_t a; memcpy(&a, (const uint8_t *)refs + i * stride + (stride == sizeof(VkAttachmentReference) ? 0 : offsetof(VkAttachmentReference2, attachment)), 4); u += a != VK_ATTACHMENT_UNUSED; }
    return (uint8_t)u;
}
static void pd_rp_att(pd_buf *b, uint32_t n, const VkAttachmentReference *r) {
    pd_u32(b, n); if (n && !r) PD_FAIL(b, PDR_SHAPE);
    if (n > 64) PD_FAIL(b, PDR_SHAPE);
    pd_put(b, r, n * sizeof *r);
}
static void pd_rp_ser1(pd_buf *b, const VkRenderPassCreateInfo *ci, pd_rp *o) {
    if (ci->pNext) PD_FAIL(b, PDR_PNEXT);
    pd_u32(b, 1); pd_u32(b, ci->flags); pd_u32(b, ci->attachmentCount);
    if (ci->attachmentCount > 64 || (ci->attachmentCount && !ci->pAttachments) || ci->subpassCount > PD_MAXSUB || !ci->subpassCount || !ci->pSubpasses || ci->dependencyCount > 256
        || (ci->dependencyCount && !ci->pDependencies)) PD_FAIL(b, PDR_SHAPE);
    pd_put(b, ci->pAttachments, ci->attachmentCount * sizeof *ci->pAttachments);
    pd_u32(b, ci->subpassCount); o->nsub = ci->subpassCount;
    for (uint32_t i = 0; i < ci->subpassCount; i++) {
        const VkSubpassDescription *s = &ci->pSubpasses[i];
        pd_u32(b, s->flags); pd_u32(b, s->pipelineBindPoint);
        pd_rp_att(b, s->inputAttachmentCount, s->pInputAttachments);
        pd_rp_att(b, s->colorAttachmentCount, s->pColorAttachments);
        pd_u32(b, !!s->pResolveAttachments); if (s->pResolveAttachments) pd_rp_att(b, s->colorAttachmentCount, s->pResolveAttachments);
        pd_u32(b, !!s->pDepthStencilAttachment); if (s->pDepthStencilAttachment) pd_put(b, s->pDepthStencilAttachment, sizeof *s->pDepthStencilAttachment);
        pd_u32(b, s->preserveAttachmentCount); if (s->preserveAttachmentCount > 64 || (s->preserveAttachmentCount && !s->pPreserveAttachments)) PD_FAIL(b, PDR_SHAPE);
        pd_put(b, s->pPreserveAttachments, s->preserveAttachmentCount * 4);
        o->ds[i] = s->pDepthStencilAttachment && s->pDepthStencilAttachment->attachment != VK_ATTACHMENT_UNUSED; o->nc[i] = (uint8_t)s->colorAttachmentCount; o->cu[i] = pd_used(s->colorAttachmentCount, s->pColorAttachments, sizeof *s->pColorAttachments) != 0;
    }
    pd_u32(b, ci->dependencyCount); pd_put(b, ci->pDependencies, ci->dependencyCount * sizeof *ci->pDependencies);
}
static void pd_rp_ref2(pd_buf *b, uint32_t n, const VkAttachmentReference2 *r) {
    pd_u32(b, n); if (n > 64 || (n && !r)) PD_FAIL(b, PDR_SHAPE);
    for (uint32_t i = 0; i < n; i++) { if (r[i].pNext) PD_FAIL(b, PDR_PNEXT); pd_u32(b, r[i].attachment); pd_u32(b, r[i].layout); pd_u32(b, r[i].aspectMask); }
}
static void pd_rp_ser2(pd_buf *b, const VkRenderPassCreateInfo2 *ci, pd_rp *o) {
    if (ci->pNext) PD_FAIL(b, PDR_PNEXT);
    pd_u32(b, 2); pd_u32(b, ci->flags); pd_u32(b, ci->attachmentCount);
    if (ci->attachmentCount > 64 || (ci->attachmentCount && !ci->pAttachments) || ci->subpassCount > PD_MAXSUB || !ci->subpassCount || !ci->pSubpasses || ci->dependencyCount > 256
        || (ci->dependencyCount && !ci->pDependencies) || ci->correlatedViewMaskCount > 32 || (ci->correlatedViewMaskCount && !ci->pCorrelatedViewMasks)) PD_FAIL(b, PDR_SHAPE);
    for (uint32_t i = 0; i < ci->attachmentCount; i++) {
        const VkAttachmentDescription2 *a = &ci->pAttachments[i]; if (a->pNext) PD_FAIL(b, PDR_PNEXT);
        uint32_t v[9] = {a->flags, a->format, a->samples, a->loadOp, a->storeOp, a->stencilLoadOp, a->stencilStoreOp, a->initialLayout, a->finalLayout}; pd_put(b, v, sizeof v);
    }
    pd_u32(b, ci->subpassCount); o->nsub = ci->subpassCount;
    for (uint32_t i = 0; i < ci->subpassCount; i++) {
        const VkSubpassDescription2 *s = &ci->pSubpasses[i]; if (s->pNext) PD_FAIL(b, PDR_PNEXT);
        pd_u32(b, s->flags); pd_u32(b, s->pipelineBindPoint); pd_u32(b, s->viewMask);
        pd_rp_ref2(b, s->inputAttachmentCount, s->pInputAttachments);
        pd_rp_ref2(b, s->colorAttachmentCount, s->pColorAttachments);
        pd_u32(b, !!s->pResolveAttachments); if (s->pResolveAttachments) pd_rp_ref2(b, s->colorAttachmentCount, s->pResolveAttachments);
        pd_u32(b, !!s->pDepthStencilAttachment); if (s->pDepthStencilAttachment) pd_rp_ref2(b, 1, s->pDepthStencilAttachment);
        pd_u32(b, s->preserveAttachmentCount); if (s->preserveAttachmentCount > 64 || (s->preserveAttachmentCount && !s->pPreserveAttachments)) PD_FAIL(b, PDR_SHAPE);
        pd_put(b, s->pPreserveAttachments, s->preserveAttachmentCount * 4);
        o->ds[i] = s->pDepthStencilAttachment && s->pDepthStencilAttachment->attachment != VK_ATTACHMENT_UNUSED; o->nc[i] = (uint8_t)s->colorAttachmentCount; o->cu[i] = pd_used(s->colorAttachmentCount, s->pColorAttachments, sizeof *s->pColorAttachments) != 0;
    }
    pd_u32(b, ci->dependencyCount);
    for (uint32_t i = 0; i < ci->dependencyCount; i++) {
        const VkSubpassDependency2 *d = &ci->pDependencies[i]; if (d->pNext) PD_FAIL(b, PDR_PNEXT);
        uint32_t v[8] = {d->srcSubpass, d->dstSubpass, d->srcStageMask, d->dstStageMask, d->srcAccessMask, d->dstAccessMask, d->dependencyFlags, (uint32_t)d->viewOffset}; pd_put(b, v, sizeof v);
    }
    pd_u32(b, ci->correlatedViewMaskCount); pd_put(b, ci->pCorrelatedViewMasks, ci->correlatedViewMaskCount * 4);
}
static _Atomic uint64_t g_pd_rpn[3];   // render passes recorded, of them without dedup, forgotten
static void pd_rp_note(VkRenderPass rp, const VkRenderPassCreateInfo *c1, const VkRenderPassCreateInfo2 *c2) {   // after the driver made rp
    if (!g_pd_on || !rp) return;
    pd_buf b = {0}; pd_rp tmp = {0};
    if (c1) pd_rp_ser1(&b, c1, &tmp); else pd_rp_ser2(&b, c2, &tmp);
    pd_rp *o = malloc(sizeof *o + (b.bad ? 0 : b.n));
    if (o) { *o = tmp; o->nodedup = b.bad != 0; o->n = b.bad ? 0 : b.n; if (o->n) memcpy(o->b, b.p, o->n); }
    free(b.p);
    atomic_fetch_add(&g_pd_rpn[0], 1); if (!o || o->nodedup) atomic_fetch_add(&g_pd_rpn[1], 1);
    pthread_mutex_lock(&g_pd_mu); int f = gv_map_find(&g_pd_rps, (uint64_t)(uintptr_t)rp); void *old = f >= 0 ? (void *)(uintptr_t)g_pd_rps.v[f] : NULL;
    if (o) gv_map_put(&g_pd_rps, (uint64_t)(uintptr_t)rp, (uint64_t)(uintptr_t)o); else gv_map_del(&g_pd_rps, (uint64_t)(uintptr_t)rp);
    pthread_mutex_unlock(&g_pd_mu); free(old);
}
static void pd_rp_forget(VkRenderPass rp) {   // vkDestroyRenderPass: the record only; the pipelines made with the pass stay in the table (keyed by its content)
    if (!g_pd_on || !rp) return;
    pthread_mutex_lock(&g_pd_mu); int f = gv_map_find(&g_pd_rps, (uint64_t)(uintptr_t)rp); void *old = f >= 0 ? (void *)(uintptr_t)g_pd_rps.v[f] : NULL;
    if (f >= 0) gv_map_del(&g_pd_rps, (uint64_t)(uintptr_t)rp);
    pthread_mutex_unlock(&g_pd_mu); free(old);
    if (old) atomic_fetch_add(&g_pd_rpn[2], 1);
}
// A graphics pipeline's key (b), and the modules and layout it names (e); b->bad says why the create is not deduplicated
static void pd_key(const VkGraphicsPipelineCreateInfo *ci, pd_buf *b, pdt_names *e) {
    if (ci->sType != VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO) PD_FAIL(b, PDR_SHAPE);
    if (ci->flags & ~(VkPipelineCreateFlags)VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT) PD_FAIL(b, PDR_FLAGS);   // derivatives and every other flag: made as asked
    for (const VkBaseInStructure *s = ci->pNext; s; s = s->pNext)
        if (!(s->sType == VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO && ci->renderPass)) PD_FAIL(b, PDR_PNEXT);   // (ignored with a render pass)
    if (!ci->renderPass || !ci->layout) PD_FAIL(b, !ci->renderPass ? PDR_RP : PDR_SHAPE);
    pd_u32(b, 0x50444b31); pd_u32(b, ci->flags);
    // the render pass by content
    pthread_mutex_lock(&g_pd_mu);
    int f = gv_map_find(&g_pd_rps, (uint64_t)(uintptr_t)ci->renderPass); const pd_rp *rp = f >= 0 ? (const pd_rp *)(uintptr_t)g_pd_rps.v[f] : NULL;
    int ok = rp && !rp->nodedup && ci->subpass < rp->nsub; int ds = ok && rp->ds[ci->subpass]; uint32_t nc = ok ? rp->nc[ci->subpass] : 0; int cu = ok && rp->cu[ci->subpass];
    if (ok) { pd_u64(b, rp->n); pd_put(b, rp->b, rp->n); }
    pthread_mutex_unlock(&g_pd_mu);
    if (!ok) PD_FAIL(b, PDR_RP);
    pd_u32(b, ci->subpass); pd_u64(b, (uint64_t)(uintptr_t)ci->layout); e->layout = (uint64_t)(uintptr_t)ci->layout;
    pd_u64(b, (uint64_t)(uintptr_t)ci->basePipelineHandle); pd_u32(b, (uint32_t)ci->basePipelineIndex);
    // stages
    if (!ci->stageCount || ci->stageCount > 5 || !ci->pStages) PD_FAIL(b, PDR_SHAPE);
    VkShaderStageFlags all = 0; pd_u32(b, ci->stageCount);
    for (uint32_t i = 0; i < ci->stageCount; i++) {
        const VkPipelineShaderStageCreateInfo *s = &ci->pStages[i];
        if (s->pNext) PD_FAIL(b, PDR_PNEXT);
        if (!s->module || !s->pName) PD_FAIL(b, PDR_SHAPE);
        size_t ln = strnlen(s->pName, 257); if (ln > 256) PD_FAIL(b, PDR_SHAPE);
        all |= s->stage; e->mod[e->nmod++] = (uint64_t)(uintptr_t)s->module;
        pd_u32(b, s->flags); pd_u32(b, s->stage); pd_u64(b, (uint64_t)(uintptr_t)s->module); pd_u32(b, (uint32_t)ln); pd_put(b, s->pName, ln);
        const VkSpecializationInfo *sp = s->pSpecializationInfo; pd_u32(b, !!sp);
        if (sp) {
            if (sp->mapEntryCount > 256 || sp->dataSize > 65536 || (sp->mapEntryCount && !sp->pMapEntries) || (sp->dataSize && !sp->pData)) PD_FAIL(b, PDR_SHAPE);
            pd_u32(b, sp->mapEntryCount);
            for (uint32_t k = 0; k < sp->mapEntryCount; k++) { pd_u32(b, sp->pMapEntries[k].constantID); pd_u32(b, sp->pMapEntries[k].offset); pd_u64(b, sp->pMapEntries[k].size); }
            pd_u64(b, sp->dataSize); pd_put(b, sp->pData, sp->dataSize);
        }
    }
    if (!(all & VK_SHADER_STAGE_VERTEX_BIT)) PD_FAIL(b, PDR_SHAPE);
    int tess = (all & (VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT | VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT)) != 0;
    // vertex input
    const VkPipelineVertexInputStateCreateInfo *vi = ci->pVertexInputState;
    if (!vi || vi->vertexBindingDescriptionCount > 32 || vi->vertexAttributeDescriptionCount > 64 || (vi->vertexBindingDescriptionCount && !vi->pVertexBindingDescriptions)
        || (vi->vertexAttributeDescriptionCount && !vi->pVertexAttributeDescriptions)) PD_FAIL(b, PDR_SHAPE);
    pd_u32(b, vi->flags); pd_u32(b, vi->vertexBindingDescriptionCount); pd_put(b, vi->pVertexBindingDescriptions, vi->vertexBindingDescriptionCount * sizeof *vi->pVertexBindingDescriptions);
    pd_u32(b, vi->vertexAttributeDescriptionCount); pd_put(b, vi->pVertexAttributeDescriptions, vi->vertexAttributeDescriptionCount * sizeof *vi->pVertexAttributeDescriptions);
    for (const VkBaseInStructure *s = vi->pNext; s; s = s->pNext) {
        if (s->sType != VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT) PD_FAIL(b, PDR_PNEXT);
        const VkPipelineVertexInputDivisorStateCreateInfoEXT *dv = (const void *)s;
        if (dv->vertexBindingDivisorCount > 32 || (dv->vertexBindingDivisorCount && !dv->pVertexBindingDivisors)) PD_FAIL(b, PDR_SHAPE);
        pd_u32(b, s->sType); pd_u32(b, dv->vertexBindingDivisorCount); pd_put(b, dv->pVertexBindingDivisors, dv->vertexBindingDivisorCount * sizeof *dv->pVertexBindingDivisors);
    }
    // input assembly, tessellation (only with its stages)
    const VkPipelineInputAssemblyStateCreateInfo *ia = ci->pInputAssemblyState;
    if (!ia) PD_FAIL(b, PDR_SHAPE);
    if (ia->pNext) PD_FAIL(b, PDR_PNEXT);
    pd_u32(b, ia->flags); pd_u32(b, ia->topology); pd_u32(b, ia->primitiveRestartEnable);
    if (tess) { const VkPipelineTessellationStateCreateInfo *ts = ci->pTessellationState;
                if (!ts) PD_FAIL(b, PDR_SHAPE);
                if (ts->pNext) PD_FAIL(b, PDR_PNEXT);
                pd_u32(b, ts->flags); pd_u32(b, ts->patchControlPoints); }
    // dynamic states (Vulkan 1.0's only)
    uint32_t dyn = 0; const VkPipelineDynamicStateCreateInfo *dy = ci->pDynamicState;
    if (dy) {
        if (dy->pNext) PD_FAIL(b, PDR_PNEXT);
        if (dy->dynamicStateCount > 32 || (dy->dynamicStateCount && !dy->pDynamicStates)) PD_FAIL(b, PDR_SHAPE);
        pd_u32(b, dy->flags); pd_u32(b, dy->dynamicStateCount);
        for (uint32_t i = 0; i < dy->dynamicStateCount; i++) { VkDynamicState v = dy->pDynamicStates[i]; if ((uint32_t)v > VK_DYNAMIC_STATE_STENCIL_REFERENCE) PD_FAIL(b, PDR_SHAPE); dyn |= 1u << v; pd_u32(b, v); }
    } else pd_u32(b, ~0u);
    // rasterization
    const VkPipelineRasterizationStateCreateInfo *rs = ci->pRasterizationState;
    if (!rs) PD_FAIL(b, PDR_SHAPE);
    { uint32_t v[7] = {rs->flags, rs->depthClampEnable, rs->rasterizerDiscardEnable, rs->polygonMode, rs->cullMode, rs->frontFace, rs->depthBiasEnable}; pd_put(b, v, sizeof v);
      float fl[4] = {rs->depthBiasConstantFactor, rs->depthBiasClamp, rs->depthBiasSlopeFactor, rs->lineWidth}; pd_put(b, fl, sizeof fl); }
    for (const VkBaseInStructure *s = rs->pNext; s; s = s->pNext) {
        if (s->sType != VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT) PD_FAIL(b, PDR_PNEXT);
        const VkPipelineRasterizationDepthClipStateCreateInfoEXT *dc = (const void *)s; pd_u32(b, s->sType); pd_u32(b, dc->flags); pd_u32(b, dc->depthClipEnable);
    }
    if (rs->rasterizerDiscardEnable) return;   // (the rest is ignored)
    // viewport (the counts; viewports and scissors only when not dynamic)
    const VkPipelineViewportStateCreateInfo *vp = ci->pViewportState;
    if (!vp) PD_FAIL(b, PDR_SHAPE);
    if (vp->pNext) PD_FAIL(b, PDR_PNEXT);
    int dvp = (dyn >> VK_DYNAMIC_STATE_VIEWPORT) & 1, dsc = (dyn >> VK_DYNAMIC_STATE_SCISSOR) & 1;
    if (vp->viewportCount > 16 || vp->scissorCount > 16 || (!dvp && vp->viewportCount && !vp->pViewports) || (!dsc && vp->scissorCount && !vp->pScissors)) PD_FAIL(b, PDR_SHAPE);
    pd_u32(b, vp->flags); pd_u32(b, vp->viewportCount); pd_u32(b, vp->scissorCount);
    if (!dvp) pd_put(b, vp->pViewports, vp->viewportCount * sizeof *vp->pViewports);
    if (!dsc) pd_put(b, vp->pScissors, vp->scissorCount * sizeof *vp->pScissors);
    // multisample (with the sample mask's words)
    const VkPipelineMultisampleStateCreateInfo *ms = ci->pMultisampleState;
    if (!ms) PD_FAIL(b, PDR_SHAPE);
    if (ms->pNext) PD_FAIL(b, PDR_PNEXT);
    uint32_t smp = ms->rasterizationSamples; if (!smp || smp > 64 || (smp & (smp - 1))) PD_FAIL(b, PDR_SHAPE);
    { uint32_t v[5] = {ms->flags, smp, ms->sampleShadingEnable, ms->alphaToCoverageEnable, ms->alphaToOneEnable}; pd_put(b, v, sizeof v); pd_put(b, &ms->minSampleShading, 4); }
    pd_u32(b, !!ms->pSampleMask); if (ms->pSampleMask) pd_put(b, ms->pSampleMask, (smp + 31) / 32 * 4);
    // depth/stencil (only with a depth/stencil attachment in the subpass)
    if (ds) {
        const VkPipelineDepthStencilStateCreateInfo *dss = ci->pDepthStencilState;
        if (!dss) PD_FAIL(b, PDR_SHAPE);
        if (dss->pNext) PD_FAIL(b, PDR_PNEXT);
        uint32_t v[6] = {dss->flags, dss->depthTestEnable, dss->depthWriteEnable, dss->depthCompareOp, dss->depthBoundsTestEnable, dss->stencilTestEnable}; pd_put(b, v, sizeof v);
        pd_put(b, &dss->front, sizeof dss->front); pd_put(b, &dss->back, sizeof dss->back); pd_put(b, &dss->minDepthBounds, 4); pd_put(b, &dss->maxDepthBounds, 4);
    }
    // colour blend (only with colour attachments in use in the subpass)
    if (cu) {
        const VkPipelineColorBlendStateCreateInfo *cb = ci->pColorBlendState;
        if (!cb) PD_FAIL(b, PDR_SHAPE);
        if (cb->pNext) PD_FAIL(b, PDR_PNEXT);
        if (cb->attachmentCount != nc || !cb->pAttachments) PD_FAIL(b, PDR_SHAPE);
        pd_u32(b, cb->flags); pd_u32(b, cb->logicOpEnable); pd_u32(b, cb->logicOp); pd_u32(b, cb->attachmentCount); pd_put(b, cb->pAttachments, cb->attachmentCount * sizeof *cb->pAttachments);
        if (!((dyn >> VK_DYNAMIC_STATE_BLEND_CONSTANTS) & 1)) pd_put(b, cb->blendConstants, sizeof cb->blendConstants);
    }
}
// Entries that name a destroyed module (what = PDT_MOD) or layout (PDT_LAYOUT) leave the lookup, before the driver's destroy (the handle may come back for other code)
static void pd_drop(uint64_t key, int what) {
    if (!g_pd_on || !g_pdt_up) return;
    uint64_t n = pdt_drop(&g_pdt, key, what);
    if (n) atomic_fetch_add(&g_pd_c[4], n);
}
static void pd_destroy_w(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) {   // vkDestroyPipeline's slot: the driver's at the game's last reference
    (void)a; if (!p) return;
    int r = pdt_release(&g_pdt, (uint64_t)(uintptr_t)p);
    if (!r) return;   // still referenced
    if (r > 0) atomic_fetch_add(&g_pd_c[5], 1);   // (r < 0: not one of the table's)
    pd_real_destroy(d, p, NULL);
}
static void pd_dlayout_w(VkDevice d, VkPipelineLayout l, const VkAllocationCallbacks *a) {   // vkDestroyPipelineLayout's slot
    (void)a; if (l) pd_drop((uint64_t)(uintptr_t)l, PDT_LAYOUT);
    pd_real_dlayout(d, l, NULL);
}
static void pd_slots(void) {
    g_pd_on = VKA_ENV("DM_VK_GUEST_PDEDUP", DM_GAME_GVK_PDEDUP) != 0;
    if (g_pd_on && gvs_vkDestroyPipeline && gvs_vkDestroyPipelineLayout && !pdt_init(&g_pdt)) { g_pdt_up = 1;
        pd_real_destroy = (PFN_vkDestroyPipeline)gvs_vkDestroyPipeline; pd_real_dlayout = (PFN_vkDestroyPipelineLayout)gvs_vkDestroyPipelineLayout;
        gvs_vkDestroyPipeline = (void *)pd_destroy_w; gvs_vkDestroyPipelineLayout = (void *)pd_dlayout_w;
    } else g_pd_on = 0;
    GLOG("graphics pipelines equal in content to one made before: %s (DM_VK_GUEST_PDEDUP)", g_pd_on ? "the game gets that one back" : "made again, as the game asks");
}
static void pd_log(void) {
    static _Atomic uint64_t last; uint64_t now = now_ns(), l = atomic_load(&last);
    if (!g_log || now - l < 60000000000ull || !atomic_compare_exchange_strong(&last, &l, now)) return;
    pthread_mutex_lock(&g_pdt.mu); uint32_t ents = g_pdt.n; uint64_t live = g_pdt.live; pthread_mutex_unlock(&g_pdt.mu);
    char why[160]; size_t o = 0; why[0] = 0;
    for (int i = 0; i < PDR_N; i++) o += (size_t)snprintf(why + o, sizeof why - o, "%s%s %llu", i ? ", " : "", pd_rname[i], (unsigned long long)atomic_load(&g_pd_pass[i]));
    GLOG("pipeline dedup: %llu creates, %llu hits, %llu misses, %llu races; made as asked: %s; %u entries, %llu pipelines held, %llu destroyed at the last reference, %llu entries dropped; "
         "modules made %llu, destroyed %llu; render passes recorded %llu (%llu without dedup), forgotten %llu",
         (unsigned long long)atomic_load(&g_pd_c[0]), (unsigned long long)atomic_load(&g_pd_c[1]), (unsigned long long)atomic_load(&g_pd_c[2]), (unsigned long long)atomic_load(&g_pd_c[3]),
         why, ents, (unsigned long long)live, (unsigned long long)atomic_load(&g_pd_c[5]), (unsigned long long)atomic_load(&g_pd_c[4]),
         (unsigned long long)atomic_load(&g_pd_c[6]), (unsigned long long)atomic_load(&g_pd_c[7]),
         (unsigned long long)atomic_load(&g_pd_rpn[0]), (unsigned long long)atomic_load(&g_pd_rpn[1]), (unsigned long long)atomic_load(&g_pd_rpn[2]));
}

// ---------- Instance ----------
static VkResult fill_names(const char *const *names, uint32_t n, uint32_t *count, VkExtensionProperties *p) {
    if (!p) { *count = n; return VK_SUCCESS; }
    uint32_t k = *count < n ? *count : n;
    for (uint32_t i = 0; i < k; i++) { memset(&p[i], 0, sizeof p[i]); strncpy(p[i].extensionName, names[i], sizeof p[i].extensionName - 1); p[i].specVersion = 1; }
    *count = k; return k < n ? VK_INCOMPLETE : VK_SUCCESS;
}
static const char *const g_inst_ext[] = {"VK_KHR_surface", "VK_NN_vi_surface", "VK_KHR_get_physical_device_properties2", "VK_KHR_get_surface_capabilities2", "VK_EXT_debug_report"};
// The device extensions of the Switch's driver that games were seen to use; all are core in Vulkan 1.1, which the phone's device has
static const char *const g_dev_ext[] = {"VK_KHR_swapchain", "VK_KHR_descriptor_update_template", "VK_KHR_maintenance1", "VK_KHR_get_memory_requirements2",
                                        "VK_KHR_dedicated_allocation", "VK_KHR_bind_memory2"};
static void join_names(char *out, size_t n, const char *const *names, uint32_t count) {
    out[0] = 0; size_t o = 0;
    for (uint32_t i = 0; i < count && o + 2 < n; i++) o += (size_t)snprintf(out + o, n - o, "%s%s", i ? " " : "", names[i]);
    if (!count) snprintf(out, n, "none");
}

GV(vkEnumerateInstanceVersion, VkResult, uint32_t *v) { *v = VK_API_VERSION_1_1; return VK_SUCCESS; }
GV(vkEnumerateInstanceLayerProperties, VkResult, uint32_t *n, VkLayerProperties *p) { (void)p; *n = 0; return VK_SUCCESS; }
GV(vkEnumerateInstanceExtensionProperties, VkResult, const char *layer, uint32_t *n, VkExtensionProperties *p) {
    if (layer) { *n = 0; return VK_ERROR_LAYER_NOT_PRESENT; }
    return fill_names(g_inst_ext, sizeof g_inst_ext / sizeof *g_inst_ext, n, p);
}
GVB(vkCreateInstance, VkResult, const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a, VkInstance *out) {
    (void)a;
    const VkApplicationInfo *ai = ci->pApplicationInfo; char ext[512];
    join_names(ext, sizeof ext, ci->ppEnabledExtensionNames, ci->enabledExtensionCount);
    GLOG("CreateInstance: application %s, engine %s, API %u.%u; extensions %s; %u layers", ai && ai->pApplicationName ? ai->pApplicationName : "-",
         ai && ai->pEngineName ? ai->pEngineName : "-", ai ? VK_API_VERSION_MAJOR(ai->apiVersion) : 0, ai ? VK_API_VERSION_MINOR(ai->apiVersion) : 0, ext, ci->enabledLayerCount);
    if (!gv_up()) return VK_ERROR_INITIALIZATION_FAILED;
    *out = V.inst; return VK_SUCCESS;
}
GV(vkDestroyInstance, void, VkInstance i, const VkAllocationCallbacks *a) { (void)i; (void)a; }   // the replay's instance stays
// VK_EXT_debug_report: a game that enabled it calls its functions without checking the lookup (Super Mario 64 called the null pointer). Nothing is reported: the
// callback object is a token that is never called
GV(vkCreateDebugReportCallbackEXT, VkResult, VkInstance i, const VkDebugReportCallbackCreateInfoEXT *ci, const VkAllocationCallbacks *a, VkDebugReportCallbackEXT *out) {
    (void)i; (void)ci; (void)a; static _Atomic uint64_t next; *out = (VkDebugReportCallbackEXT)(uintptr_t)(0x1000 + atomic_fetch_add(&next, 1) + 1); return VK_SUCCESS;
}
GV(vkDestroyDebugReportCallbackEXT, void, VkInstance i, VkDebugReportCallbackEXT cb, const VkAllocationCallbacks *a) { (void)i; (void)cb; (void)a; }
GV(vkDebugReportMessageEXT, void, VkInstance i, VkDebugReportFlagsEXT f, VkDebugReportObjectTypeEXT t, uint64_t o, size_t loc, int32_t code, const char *layer, const char *msg) {
    (void)i; (void)f; (void)t; (void)o; (void)loc; (void)code; GLOG("debug report from the game: %s: %s", layer ? layer : "-", msg ? msg : "-");
}

// ---------- Physical device ----------
GV(vkEnumeratePhysicalDevices, VkResult, VkInstance i, uint32_t *n, VkPhysicalDevice *p) {
    (void)i; if (!gv_up()) { *n = 0; return VK_ERROR_INITIALIZATION_FAILED; }
    if (!p) { *n = 1; return VK_SUCCESS; }
    if (!*n) return VK_INCOMPLETE;
    *n = 1; p[0] = V.pd; return VK_SUCCESS;
}
// The game reads the Tegra X1's identity under NVIDIA's Switch driver; the limits are the phone's, which its driver keeps, except that an alignment is never finer than
// the Tegra's (a game may lay out its buffers by the Switch's value)
static void pdev_props(VkPhysicalDeviceProperties *p) {
    VkPhysicalDeviceProperties r = V.props;
    p->apiVersion = VK_API_VERSION_1_1; p->driverVersion = VK_MAKE_API_VERSION(0, 1, 0, 0); p->vendorID = 0x10de; p->deviceID = 0x92ba;
    p->deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU; memset(p->deviceName, 0, sizeof p->deviceName); snprintf(p->deviceName, sizeof p->deviceName, "NVIDIA Tegra X1 (nvgpu)");
    memcpy(p->pipelineCacheUUID, r.pipelineCacheUUID, sizeof p->pipelineCacheUUID);
    p->limits = r.limits; p->sparseProperties = r.sparseProperties;
    VkPhysicalDeviceLimits *l = &p->limits;
#define AT_LEAST(f, v) if (l->f < (v)) l->f = (v)
    AT_LEAST(minUniformBufferOffsetAlignment, 256); AT_LEAST(minStorageBufferOffsetAlignment, 256); AT_LEAST(minTexelBufferOffsetAlignment, 256);
    AT_LEAST(optimalBufferCopyOffsetAlignment, 256); AT_LEAST(optimalBufferCopyRowPitchAlignment, 256); AT_LEAST(nonCoherentAtomSize, 64);
    AT_LEAST(minMemoryMapAlignment, 64); AT_LEAST(bufferImageGranularity, 1024);
#undef AT_LEAST
}
// The Tegra's features (as upstream's layer reports them, plus what NVIDIA's driver has that the phone may have too), each only where the phone has it
static void pdev_feats(VkPhysicalDeviceFeatures *f) {
    VkPhysicalDeviceFeatures r; vk.vkGetPhysicalDeviceFeatures(V.pd, &r);
    VkPhysicalDeviceFeatures t; memset(&t, 0, sizeof t);
    t.robustBufferAccess = t.fullDrawIndexUint32 = t.imageCubeArray = t.independentBlend = t.geometryShader = t.tessellationShader = t.sampleRateShading = t.dualSrcBlend = 1;
    t.logicOp = t.multiDrawIndirect = t.drawIndirectFirstInstance = t.depthClamp = t.depthBiasClamp = t.fillModeNonSolid = t.depthBounds = t.wideLines = t.largePoints = 1;
    t.alphaToOne = t.multiViewport = t.samplerAnisotropy = t.textureCompressionETC2 = t.textureCompressionASTC_LDR = t.textureCompressionBC = t.occlusionQueryPrecise = 1;
    t.pipelineStatisticsQuery = t.vertexPipelineStoresAndAtomics = t.fragmentStoresAndAtomics = t.shaderTessellationAndGeometryPointSize = t.shaderImageGatherExtended = 1;
    t.shaderStorageImageExtendedFormats = t.shaderStorageImageMultisample = t.shaderStorageImageReadWithoutFormat = t.shaderStorageImageWriteWithoutFormat = 1;
    t.shaderUniformBufferArrayDynamicIndexing = t.shaderSampledImageArrayDynamicIndexing = t.shaderStorageBufferArrayDynamicIndexing = t.shaderStorageImageArrayDynamicIndexing = 1;
    t.shaderClipDistance = t.shaderCullDistance = t.shaderFloat64 = t.shaderInt64 = t.shaderInt16 = t.shaderResourceResidency = t.shaderResourceMinLod = 1;
    t.variableMultisampleRate = t.inheritedQueries = 1;
    const VkBool32 *a = (const VkBool32 *)&r, *b = (const VkBool32 *)&t; VkBool32 *o = (VkBool32 *)f;
    for (size_t i = 0; i < sizeof *f / sizeof(VkBool32); i++) o[i] = a[i] && b[i];
}
// Memory: the Tegra's three types on one heap, each standing for a type of the phone's (g_gtype); a resource's memoryTypeBits are translated through it
static uint32_t g_gtype[3];
static VkPhysicalDeviceMemoryProperties g_gmem;
static void mem_model(void) {
    static int done; if (done) return; done = 1;
    const VkMemoryPropertyFlags DL = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, HV = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, HC = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, CA = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    const VkMemoryPropertyFlags BAD = VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;
    uint32_t t0 = vka_mem_type(~0u, DL, HV | BAD); if (t0 == UINT32_MAX) t0 = vka_mem_type(~0u, DL, BAD);
    uint32_t t1 = vka_mem_type(~0u, DL | HV | HC, CA | BAD); if (t1 == UINT32_MAX) t1 = vka_mem_type(~0u, HV | HC, CA | BAD); if (t1 == UINT32_MAX) t1 = vka_mem_type(~0u, HV | HC, BAD);
    uint32_t t2 = vka_mem_type(~0u, DL | HV | HC | CA, BAD); if (t2 == UINT32_MAX) t2 = vka_mem_type(~0u, HV | HC | CA, BAD); if (t2 == UINT32_MAX) t2 = t1;
    if (t0 == UINT32_MAX) t0 = t1 != UINT32_MAX ? t1 : 0;
    if (t1 == UINT32_MAX) { GRED("the device has no host-visible coherent memory type: the game's mapped memory is not coherent"); t1 = t2 = t0; }
    g_gtype[0] = t0; g_gtype[1] = t1; g_gtype[2] = t2;
    memset(&g_gmem, 0, sizeof g_gmem);
    g_gmem.memoryTypeCount = 3;
    g_gmem.memoryTypes[0] = (VkMemoryType){DL, 0}; g_gmem.memoryTypes[1] = (VkMemoryType){DL | HV | HC, 0}; g_gmem.memoryTypes[2] = (VkMemoryType){DL | HV | HC | CA, 0};
    VkDeviceSize heap = V.memp.memoryHeaps[V.memp.memoryTypes[t0].heapIndex].size;
    g_gmem.memoryHeapCount = 1; g_gmem.memoryHeaps[0] = (VkMemoryHeap){heap, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
    GLOG("memory types: the Tegra's device local, host visible and host cached types are the device's %u (%#x), %u (%#x) and %u (%#x); one heap of %llu MiB",
         t0, V.memp.memoryTypes[t0].propertyFlags, t1, V.memp.memoryTypes[t1].propertyFlags, t2, V.memp.memoryTypes[t2].propertyFlags, (unsigned long long)(heap >> 20));
}
static uint32_t bits_g(uint32_t real) {   // a resource's memory types as the Tegra's
    uint32_t g = 0; for (int i = 0; i < 3; i++) if (real >> g_gtype[i] & 1) g |= 1u << i;
    if (!g && real) GRED_ONCE("a resource can live in none of the memory types the Tegra's stand for (device types %#x): reported as type 0", real);
    return g ? g : 1;
}
GV(vkGetPhysicalDeviceProperties, void, VkPhysicalDevice pd, VkPhysicalDeviceProperties *p) { (void)pd; pdev_props(p); }
GV(vkGetPhysicalDeviceProperties2, void, VkPhysicalDevice pd, VkPhysicalDeviceProperties2 *p) {
    (void)pd; vk.vkGetPhysicalDeviceProperties2(V.pd, p);   // the chained structures from the driver
    pdev_props(&p->properties);
}
GV(vkGetPhysicalDeviceFeatures, void, VkPhysicalDevice pd, VkPhysicalDeviceFeatures *f) { (void)pd; pdev_feats(f); }
GV(vkGetPhysicalDeviceFeatures2, void, VkPhysicalDevice pd, VkPhysicalDeviceFeatures2 *f) { (void)pd; vk.vkGetPhysicalDeviceFeatures2(V.pd, f); pdev_feats(&f->features); }
GV(vkGetPhysicalDeviceMemoryProperties, void, VkPhysicalDevice pd, VkPhysicalDeviceMemoryProperties *m) { (void)pd; mem_model(); *m = g_gmem; }
GV(vkGetPhysicalDeviceMemoryProperties2, void, VkPhysicalDevice pd, VkPhysicalDeviceMemoryProperties2 *m) { (void)pd; mem_model(); m->memoryProperties = g_gmem; }
static void qfam(VkQueueFamilyProperties *p) {
    uint32_t nq = 0; vk.vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &nq, NULL);
    VkQueueFamilyProperties q[8]; if (nq > 8) nq = 8; vk.vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &nq, q);
    *p = V.qf < nq ? q[V.qf] : (VkQueueFamilyProperties){0};
    p->queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT; p->queueCount = 16;   // every VkQueue of the game is the replay's one queue
}
GV(vkGetPhysicalDeviceQueueFamilyProperties, void, VkPhysicalDevice pd, uint32_t *n, VkQueueFamilyProperties *p) {
    (void)pd; if (!p) { *n = 1; return; }
    if (!*n) return;
    *n = 1; qfam(&p[0]);
}
GV(vkGetPhysicalDeviceQueueFamilyProperties2, void, VkPhysicalDevice pd, uint32_t *n, VkQueueFamilyProperties2 *p) {
    (void)pd; if (!p) { *n = 1; return; }
    if (!*n) return;
    *n = 1; qfam(&p[0].queueFamilyProperties);
}
GV(vkGetPhysicalDeviceFormatProperties, void, VkPhysicalDevice pd, VkFormat format, VkFormatProperties *p) {
    (void)pd; vk.vkGetPhysicalDeviceFormatProperties(V.pd, format, p);
    if (format == VK_FORMAT_R4G4_UNORM_PACK8 && !(p->linearTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {   // a linear R4G4 image gets a twin (vkCreateImage)
        VkFormatProperties q; vk.vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_R4G4B4A4_UNORM_PACK16, &q);
        p->linearTilingFeatures = q.linearTilingFeatures & (VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
    }
}
GV(vkGetPhysicalDeviceFormatProperties2, void, VkPhysicalDevice pd, VkFormat format, VkFormatProperties2 *p) {
    (void)pd; PFN_vkGetPhysicalDeviceFormatProperties2 f = (PFN_vkGetPhysicalDeviceFormatProperties2)vk.vkGetInstanceProcAddr(V.inst, "vkGetPhysicalDeviceFormatProperties2");
    if (f) f(V.pd, format, p); else vk.vkGetPhysicalDeviceFormatProperties(V.pd, format, &p->formatProperties);
}
GV(vkGetPhysicalDeviceImageFormatProperties, VkResult, VkPhysicalDevice pd, VkFormat format, VkImageType type, VkImageTiling tiling, VkImageUsageFlags usage,
   VkImageCreateFlags flags, VkImageFormatProperties *p) {
    (void)pd; return vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, format, type, tiling, usage, flags, p);
}
GV(vkGetPhysicalDeviceImageFormatProperties2, VkResult, VkPhysicalDevice pd, const VkPhysicalDeviceImageFormatInfo2 *i, VkImageFormatProperties2 *p) {
    (void)pd; PFN_vkGetPhysicalDeviceImageFormatProperties2 f = (PFN_vkGetPhysicalDeviceImageFormatProperties2)vk.vkGetInstanceProcAddr(V.inst, "vkGetPhysicalDeviceImageFormatProperties2");
    if (f) return f(V.pd, i, p);
    return vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, i->format, i->type, i->tiling, i->usage, i->flags, &p->imageFormatProperties);
}

// ---------- Surface (nn::vi's layer) ----------
typedef struct { void *win; } gv_surf;
static VkExtent2D surf_ext(void) {
    int w, h;
    dm_vi_resolution(1, &w, &h);
    return (VkExtent2D){(uint32_t)w, (uint32_t)h};
}
GV(vkCreateViSurfaceNN, VkResult, VkInstance i, const VkViSurfaceCreateInfoNN *ci, const VkAllocationCallbacks *a, VkSurfaceKHR *out) {
    (void)i; (void)a; gv_surf *s = calloc(1, sizeof *s); if (!s) return VK_ERROR_OUT_OF_HOST_MEMORY;
    s->win = ci->window; *out = (VkSurfaceKHR)(uintptr_t)s;
    GLOG("CreateViSurfaceNN window %p", ci->window); return VK_SUCCESS;
}
GV(vkDestroySurfaceKHR, void, VkInstance i, VkSurfaceKHR s, const VkAllocationCallbacks *a) { (void)i; (void)a; free((void *)(uintptr_t)s); }
GV(vkGetPhysicalDeviceSurfaceSupportKHR, VkResult, VkPhysicalDevice pd, uint32_t fam, VkSurfaceKHR s, VkBool32 *ok) { (void)pd; (void)s; *ok = fam == 0; return VK_SUCCESS; }
GV(vkGetPhysicalDeviceSurfaceCapabilitiesKHR, VkResult, VkPhysicalDevice pd, VkSurfaceKHR s, VkSurfaceCapabilitiesKHR *c) {
    (void)pd; (void)s; memset(c, 0, sizeof *c);
    c->minImageCount = 2; c->maxImageCount = 4; c->currentExtent = surf_ext(); c->minImageExtent = (VkExtent2D){1, 1}; c->maxImageExtent = c->currentExtent.width > 1920 ? c->currentExtent : (VkExtent2D){1920, 1080};
    // INHERIT as well: Super Mario Galaxy creates its swapchain with preTransform INHERIT and asserts when the surface does not list it (the present rotates by itself)
    c->maxImageArrayLayers = 1; c->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR; c->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    c->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR | VK_SURFACE_TRANSFORM_INHERIT_BIT_KHR;
    c->supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    return VK_SUCCESS;
}
GV(vkGetPhysicalDeviceSurfaceCapabilities2KHR, VkResult, VkPhysicalDevice pd, const VkPhysicalDeviceSurfaceInfo2KHR *s, VkSurfaceCapabilities2KHR *c) {
    return h_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, s->surface, &c->surfaceCapabilities);
}
static const VkSurfaceFormatKHR surface_formats[] = {
    {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}, {VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
    {VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}, {VK_FORMAT_R8G8B8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}
};
GV(vkGetPhysicalDeviceSurfaceFormatsKHR, VkResult, VkPhysicalDevice pd, VkSurfaceKHR s, uint32_t *n, VkSurfaceFormatKHR *f) {
    (void)pd; (void)s;
    const uint32_t k = sizeof surface_formats / sizeof *surface_formats;
    if (!f) { *n = k; return VK_SUCCESS; }
    uint32_t m = *n < k ? *n : k; memcpy(f, surface_formats, m * sizeof *f); *n = m; return m < k ? VK_INCOMPLETE : VK_SUCCESS;
}
GV(vkGetPhysicalDeviceSurfaceFormats2KHR, VkResult, VkPhysicalDevice pd, const VkPhysicalDeviceSurfaceInfo2KHR *s, uint32_t *n, VkSurfaceFormat2KHR *f) {
    VkSurfaceFormatKHR formats[sizeof surface_formats / sizeof *surface_formats];
    if (f && *n > sizeof formats / sizeof *formats) *n = sizeof formats / sizeof *formats;
    VkResult result = h_vkGetPhysicalDeviceSurfaceFormatsKHR(pd, s->surface, n, f ? formats : NULL);
    if (f) for (uint32_t i = 0; i < *n; i++) f[i].surfaceFormat = formats[i];
    return result;
}
// MAILBOX as well, for a game whose profile asks for it (guest_vk mailbox; DM_VK_GUEST_MAILBOX=0/1 overrides, read once): Mewgenics (SDL3's GPU API) asks for it and
// aborts when the surface does not list it. The mode a swapchain asks for is only logged: every guest frame goes through the host's present thread and its FIFO pacing
// (vka_present.c). Without it the surface lists FIFO alone
static const VkPresentModeKHR present_modes[] = {VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_MAILBOX_KHR};
GV(vkGetPhysicalDeviceSurfacePresentModesKHR, VkResult, VkPhysicalDevice pd, VkSurfaceKHR s, uint32_t *n, VkPresentModeKHR *m) {
    (void)pd; (void)s;
    static int mb = -1; if (mb < 0) mb = VKA_ENV("DM_VK_GUEST_MAILBOX", DM_GAME_GVK_MAILBOX) != 0;
    const uint32_t k = mb ? 2 : 1;
    if (!m) { *n = k; return VK_SUCCESS; }
    uint32_t c = *n < k ? *n : k; memcpy(m, present_modes, c * sizeof *m); *n = c; return c < k ? VK_INCOMPLETE : VK_SUCCESS;
}

// ---------- Device and queues ----------
GV(vkEnumerateDeviceLayerProperties, VkResult, VkPhysicalDevice pd, uint32_t *n, VkLayerProperties *p) { (void)pd; (void)p; *n = 0; return VK_SUCCESS; }
GV(vkEnumerateDeviceExtensionProperties, VkResult, VkPhysicalDevice pd, const char *layer, uint32_t *n, VkExtensionProperties *p) {
    (void)pd; if (layer) { *n = 0; return VK_ERROR_LAYER_NOT_PRESENT; }
    return fill_names(g_dev_ext, sizeof g_dev_ext / sizeof *g_dev_ext, n, p);
}
// The device the game asks for is the replay's, which has every feature the phone has enabled (vka_dev.c): what the game enables is logged, and a Tegra feature the
// phone lacks is said once
GVB(vkCreateDevice, VkResult, VkPhysicalDevice pd, const VkDeviceCreateInfo *ci, const VkAllocationCallbacks *a, VkDevice *out) {
    (void)pd; (void)a;
    if (!gv_up()) return VK_ERROR_INITIALIZATION_FAILED;
    mem_model();
    char ext[512]; join_names(ext, sizeof ext, ci->ppEnabledExtensionNames, ci->enabledExtensionCount);
    uint32_t nq = 0; for (uint32_t i = 0; i < ci->queueCreateInfoCount; i++) nq += ci->pQueueCreateInfos[i].queueCount;
    const VkPhysicalDeviceFeatures *want = ci->pEnabledFeatures;
    for (const VkBaseInStructure *s = ci->pNext; s && !want; s = s->pNext) if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) want = &((const VkPhysicalDeviceFeatures2 *)s)->features;
    char miss[256] = ""; size_t mn = 0;
    if (want) {
        VkPhysicalDeviceFeatures r; vk.vkGetPhysicalDeviceFeatures(V.pd, &r);
        const VkBool32 *w = (const VkBool32 *)want, *h = (const VkBool32 *)&r;
        for (size_t i = 0; i < sizeof r / sizeof(VkBool32) && mn + 8 < sizeof miss; i++) if (w[i] && !h[i]) mn += (size_t)snprintf(miss + mn, sizeof miss - mn, " %zu", i);
    }
    GLOG("CreateDevice: %u queues; extensions %s; features the device lacks (VkPhysicalDeviceFeatures member index):%s", nq, ext, mn ? miss : " none");
    *out = V.dev; return VK_SUCCESS;
}
GV(vkDestroyDevice, void, VkDevice d, const VkAllocationCallbacks *a) { (void)d; (void)a; if (g_pd_on && g_pdt_up) { uint64_t n = pdt_drop_all(&g_pdt); if (n) atomic_fetch_add(&g_pd_c[4], n); } }   // the replay's device stays (the present keeps using it)
GV(vkGetDeviceQueue, void, VkDevice d, uint32_t fam, uint32_t idx, VkQueue *q) { (void)d; (void)fam; (void)idx; *q = V.q; }
GV(vkGetDeviceQueue2, void, VkDevice d, const VkDeviceQueueInfo2 *i, VkQueue *q) { (void)d; *q = i->flags ? VK_NULL_HANDLE : V.q; }   // (no protected queues)

// ---------- Memory ----------
GVB(vkAllocateMemory, VkResult, VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *out) {
    GV_IN("vkAllocateMemory");
    (void)d; (void)a; mem_model();
    VkMemoryAllocateInfo c = *ai;
    if (ai->memoryTypeIndex >= 3) { GRED("vkAllocateMemory: memory type %u of 3", ai->memoryTypeIndex); return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    c.memoryTypeIndex = g_gtype[ai->memoryTypeIndex];
    VkResult r = R.vkAllocateMemory(V.dev, &c, NULL, out);
    if (r) GRED("vkAllocateMemory of %llu bytes (type %u, the device's %u): %d", (unsigned long long)ai->allocationSize, ai->memoryTypeIndex, c.memoryTypeIndex, r);
    else OLOG("memory %#llx: %llu bytes, type %u", (unsigned long long)(uintptr_t)*out, (unsigned long long)ai->allocationSize, ai->memoryTypeIndex);
    return r;
}
static void dedicated_req(void *pn) {   // a dedicated allocation is never required (the Switch's driver asks for none)
    for (VkBaseOutStructure *s = pn; s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS) { VkMemoryDedicatedRequirements *m = (void *)s; m->prefersDedicatedAllocation = m->requiresDedicatedAllocation = VK_FALSE; }
}
GV(vkGetBufferMemoryRequirements, void, VkDevice d, VkBuffer b, VkMemoryRequirements *m) {
    (void)d; mem_model(); R.vkGetBufferMemoryRequirements(V.dev, b, m); m->memoryTypeBits = bits_g(m->memoryTypeBits);
}
GV(vkGetBufferMemoryRequirements2, void, VkDevice d, const VkBufferMemoryRequirementsInfo2 *i, VkMemoryRequirements2 *m) {
    (void)d; mem_model(); R.vkGetBufferMemoryRequirements2(V.dev, i, m); m->memoryRequirements.memoryTypeBits = bits_g(m->memoryRequirements.memoryTypeBits);
}
static int twin_req(VkImage im, VkMemoryRequirements *m);   // (the twins, below)
GV(vkGetImageMemoryRequirements, void, VkDevice d, VkImage im, VkMemoryRequirements *m) {
    (void)d; mem_model(); if (twin_req(im, m)) return;
    R.vkGetImageMemoryRequirements(V.dev, im, m); m->memoryTypeBits = bits_g(m->memoryTypeBits);
}
GV(vkGetImageMemoryRequirements2, void, VkDevice d, const VkImageMemoryRequirementsInfo2 *i, VkMemoryRequirements2 *m) {
    (void)d; mem_model(); if (twin_req(i->image, &m->memoryRequirements)) { dedicated_req(m->pNext); return; }
    R.vkGetImageMemoryRequirements2(V.dev, i, m); m->memoryRequirements.memoryTypeBits = bits_g(m->memoryRequirements.memoryTypeBits);
    dedicated_req(m->pNext);
}

// ---------- Images ----------
static pthread_mutex_t g_obj_mu = PTHREAD_MUTEX_INITIALIZER;   // the tables below
static gv_map g_swapimg;   // the images of the swapchains (value: 1)
// What the resolve after a render pass needs (rs_after, "Render passes"): each image's usage, each view's image and subresource, each framebuffer's views, each render
// pass's resolve pairs, kept only while the resolve is on (g_rs_on; each image's format while the aligned uploads are, g_ua_on). An entry goes when the game destroys its object, before the driver's destroy (a handle the driver
// then hands out again is noted anew), so a game that makes and destroys views and framebuffers all the time does not grow the tables
typedef struct { VkImage img; uint32_t mip, layer, layers; } rs_view;
typedef struct { uint32_t n, layers; VkImageView v[16]; } rs_fb;   // (layers: the framebuffer's own layer count)
typedef struct { uint32_t n, vmask; struct { uint32_t c, r; VkImageLayout cl, rl; } p[8]; } rs_rp;   // (vmask: the subpass's view mask, 0 without multiview)
static gv_map g_imgu;   // image → its usage
static gv_map g_imgf;   // image → its format (uploads: "Buffer-to-image copies")
static gv_map g_rsview, g_rsfb, g_rsrp;   // view → rs_view, framebuffer → rs_fb, render pass → rs_rp (malloc'd)
static void rs_put(gv_map *m, uint64_t k, void *p) {
    pthread_mutex_lock(&g_obj_mu); int f = gv_map_find(m, k); void *old = f >= 0 ? (void *)(uintptr_t)m->v[f] : NULL;
    if (p) gv_map_put(m, k, (uint64_t)(uintptr_t)p); else gv_map_del(m, k);
    pthread_mutex_unlock(&g_obj_mu); free(old);
}
// Formats the Switch's driver takes and the phone's may not (optional in Vulkan: three-component and scaled vertex formats, packed 4- and 5-bit texture formats):
// each format used in a way the device does not support is named once, with what it lacks
static void fmt_check(VkFormat f, int vertex, VkImageTiling tiling, VkImageUsageFlags usage) {
    enum { NFC = 64 }; static _Atomic uint64_t seen[NFC];   // (format, use) pairs already said
    VkFormatProperties p; vk.vkGetPhysicalDeviceFormatProperties(V.pd, f, &p);
    VkFormatFeatureFlags have = vertex ? p.bufferFeatures : tiling == VK_IMAGE_TILING_LINEAR ? p.linearTilingFeatures : p.optimalTilingFeatures, need = 0;
    if (vertex) need = VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT;
    else {
        if (usage & VK_IMAGE_USAGE_SAMPLED_BIT) need |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        if (usage & VK_IMAGE_USAGE_STORAGE_BIT) need |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
        if (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) need |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
        if (usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) need |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    }
    VkFormatFeatureFlags miss = need & ~have; if (!miss) return;
    uint64_t key = (uint64_t)f << 8 | (vertex ? 1 : 2 + tiling);
    for (int i = 0; i < NFC; i++) { uint64_t s = atomic_load(&seen[i]); if (s == key) return; if (!s) { uint64_t z = 0; if (atomic_compare_exchange_strong(&seen[i], &z, key)) break; if (atomic_load(&seen[i]) == key) return; } }
    GRED("format %d %s: the device lacks format features %#x (has %#x)", f, vertex ? "as a vertex attribute" : tiling == VK_IMAGE_TILING_LINEAR ? "in a linear image" : "in an optimal image", miss, have);
}
// ---------- Formats the device cannot sample: a twin image (R4G4) ----------
// VK_FORMAT_R4G4_UNORM_PACK8 is optional, and Qualcomm's driver on the Adreno 740 has no use of it at all; Super Mario 64 keeps N64 textures in linear R4G4 images the CPU writes
// (upstream's reference, "Packed 16-bit and 8-bit formats"). Such an image is made as an R4G4B4A4_UNORM_PACK16 twin with memory of its own: the game sees the 1-byte layout it
// asked for (requirements, subresource layout) and binds its memory as the twin's source; before each submission every twin whose source bytes changed since its last unpack
// is unpacked into it (r and g from the high and low nibble; views read b 0 and a 1). Only linear, single-level, single-layer 2D images the CPU writes
typedef struct twin { struct twin *next; VkImage img; VkDeviceMemory own; uint8_t *dst; VkDeviceSize dpitch, spitch; uint32_t w, h; VkDeviceMemory src; VkDeviceSize soff; uint64_t hash; int unpacked; } twin;
static twin *g_twins; static pthread_mutex_t g_twin_mu = PTHREAD_MUTEX_INITIALIZER;
static gv_map g_map;   // device memory → the address the game mapped it at, minus the map offset (its byte 0)
static twin *twin_of(VkImage im) { pthread_mutex_lock(&g_twin_mu); twin *t = g_twins; while (t && t->img != im) t = t->next; pthread_mutex_unlock(&g_twin_mu); return t; }
static int needs_twin(const VkImageCreateInfo *ci) {
    if (ci->format != VK_FORMAT_R4G4_UNORM_PACK8) return 0;
    VkFormatProperties p; vk.vkGetPhysicalDeviceFormatProperties(V.pd, ci->format, &p);
    return !((ci->tiling == VK_IMAGE_TILING_LINEAR ? p.linearTilingFeatures : p.optimalTilingFeatures) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
}
static VkResult twin_make(const VkImageCreateInfo *ci, VkImage *out) {
    if (ci->tiling != VK_IMAGE_TILING_LINEAR || ci->imageType != VK_IMAGE_TYPE_2D || ci->mipLevels != 1 || ci->arrayLayers != 1) {
        GRED("format R4G4 (the device has none) in a %s image of %u levels, %u layers: only linear single-level 2D images get a twin", ci->tiling == VK_IMAGE_TILING_LINEAR ? "linear" : "optimal", ci->mipLevels, ci->arrayLayers);
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    }
    twin *t = calloc(1, sizeof *t); if (!t) return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkImageCreateInfo c = *ci; c.format = VK_FORMAT_R4G4B4A4_UNORM_PACK16; c.flags &= ~VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT; c.pNext = NULL; c.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    VkResult r = R.vkCreateImage(V.dev, &c, NULL, &t->img);
    VkMemoryRequirements mr = {0}; if (!r) R.vkGetImageMemoryRequirements(V.dev, t->img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = R.vkAllocateMemory(V.dev, &ai, NULL, &t->own);
    if (!r) r = R.vkBindImageMemory(V.dev, t->img, t->own, 0);
    void *p = NULL; if (!r) r = R.vkMapMemory(V.dev, t->own, 0, VK_WHOLE_SIZE, 0, &p);
    if (r) { GRED("R4G4 twin %ux%u: %d", ci->extent.width, ci->extent.height, r); if (t->img) R.vkDestroyImage(V.dev, t->img, NULL); if (t->own) R.vkFreeMemory(V.dev, t->own, NULL); free(t); return r; }
    VkImageSubresource sub = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0}; VkSubresourceLayout lay; R.vkGetImageSubresourceLayout(V.dev, t->img, &sub, &lay);
    t->dst = (uint8_t *)p + lay.offset; t->dpitch = lay.rowPitch; t->w = ci->extent.width; t->h = ci->extent.height;
    t->spitch = (t->w + 63) & ~(VkDeviceSize)63;   // the game's 1-byte rows (what vkGetImageSubresourceLayout reports to it)
    pthread_mutex_lock(&g_twin_mu); t->next = g_twins; g_twins = t; pthread_mutex_unlock(&g_twin_mu);
    static _Atomic int told; if (atomic_fetch_add(&told, 1) < 3) GLOG("R4G4 image %ux%u (the device has no R4G4): an R4G4B4A4 twin, unpacked from the game's bytes before each submission that follows a change", t->w, t->h);
    *out = t->img; return VK_SUCCESS;
}
static void twin_sync(void) {   // before a submission (the twins' images are read by the GPU only after it)
    pthread_mutex_lock(&g_twin_mu);
    for (twin *t = g_twins; t; t = t->next) {
        if (!t->src) continue;
        pthread_mutex_lock(&g_obj_mu); int k = gv_map_find(&g_map, (uint64_t)(uintptr_t)t->src); const uint8_t *base = k >= 0 ? (const uint8_t *)(uintptr_t)g_map.v[k] : NULL; pthread_mutex_unlock(&g_obj_mu);
        if (!base) continue;
        const uint8_t *s = base + t->soff; uint64_t h = 1469598103934665603ull;
        for (uint32_t y = 0; y < t->h; y++) for (uint32_t x = 0; x < t->w; x++) h = (h ^ s[y * t->spitch + x]) * 1099511628211ull;
        if (t->unpacked && h == t->hash) continue;
        for (uint32_t y = 0; y < t->h; y++) {
            const uint8_t *sr = s + y * t->spitch; uint16_t *dr = (uint16_t *)(t->dst + y * t->dpitch);
            for (uint32_t x = 0; x < t->w; x++) dr[x] = (uint16_t)((sr[x] & 0xf0) << 8 | (sr[x] & 0x0f) << 8 | 0x000f);   // R4G4: r bits 7-4, g 3-0 → R4G4B4A4: r 15-12, g 11-8, a 3-0
        }
        t->hash = h; t->unpacked = 1;
    }
    pthread_mutex_unlock(&g_twin_mu);
}
static int twin_req(VkImage im, VkMemoryRequirements *m) {   // a twin's source: the game's 1-byte rows in host-visible memory (the Tegra's types 1 and 2)
    twin *t = twin_of(im); if (!t) return 0;
    m->size = t->spitch * t->h; m->alignment = 256; m->memoryTypeBits = 0x6; return 1;
}
GVB(vkCreateImage, VkResult, VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *out) {
    GV_IN("vkCreateImage");
    (void)d; (void)a;
    if (needs_twin(ci)) return twin_make(ci, out);
    fmt_check(ci->format, 0, ci->tiling, ci->usage);
    VkResult r = R.vkCreateImage(V.dev, ci, NULL, out);
    if (r) {
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16)
            GRED("vkCreateImage %ux%ux%u format %d type %d tiling %d usage %#x flags %#x levels %u layers %u samples %d: %d", ci->extent.width, ci->extent.height, ci->extent.depth,
                 ci->format, ci->imageType, ci->tiling, ci->usage, ci->flags, ci->mipLevels, ci->arrayLayers, ci->samples, r);
    } else { OLOG("image %#llx: %ux%ux%u format %d tiling %d usage %#x", (unsigned long long)(uintptr_t)*out, ci->extent.width, ci->extent.height, ci->extent.depth, ci->format, ci->tiling, ci->usage);
             if (g_rs_on || g_ua_on) { pthread_mutex_lock(&g_obj_mu); if (g_rs_on) gv_map_put(&g_imgu, (uint64_t)(uintptr_t)*out, ci->usage);
                                       if (g_ua_on) gv_map_put(&g_imgf, (uint64_t)(uintptr_t)*out, (uint64_t)ci->format); pthread_mutex_unlock(&g_obj_mu); } }
    return r;
}
// A swapchain's images belong to it: a game that destroys them (Super Mario 64 on its way back to the launcher) is ignored, as the Switch's driver ignores it
GV(vkDestroyImage, void, VkDevice d, VkImage im, const VkAllocationCallbacks *a) {
    (void)d; (void)a; if (!im) return;
    pthread_mutex_lock(&g_obj_mu); int swap = gv_map_find(&g_swapimg, (uint64_t)(uintptr_t)im) >= 0; pthread_mutex_unlock(&g_obj_mu);
    if (swap) { GRED_ONCE("the game destroys an image of its swapchain: left to the swapchain"); return; }
    if (g_rs_on || g_ua_on) { pthread_mutex_lock(&g_obj_mu); if (g_rs_on) gv_map_del(&g_imgu, (uint64_t)(uintptr_t)im); if (g_ua_on) gv_map_del(&g_imgf, (uint64_t)(uintptr_t)im);
                              pthread_mutex_unlock(&g_obj_mu); }
    pthread_mutex_lock(&g_twin_mu); twin **pp = &g_twins; while (*pp && (*pp)->img != im) pp = &(*pp)->next; twin *tw = *pp; if (tw) *pp = tw->next; pthread_mutex_unlock(&g_twin_mu);
    R.vkDestroyImage(V.dev, im, NULL);
    if (tw) { R.vkFreeMemory(V.dev, tw->own, NULL); free(tw); }
}

GV(vkBindImageMemory, VkResult, VkDevice d, VkImage im, VkDeviceMemory m, VkDeviceSize off) {
    (void)d; twin *t = twin_of(im); if (t) { t->src = m; t->soff = off; t->unpacked = 0; return VK_SUCCESS; }
    return R.vkBindImageMemory(V.dev, im, m, off);
}
GV(vkBindImageMemory2, VkResult, VkDevice d, uint32_t n, const VkBindImageMemoryInfo *bi) {
    (void)d; VkBindImageMemoryInfo keep[32]; uint32_t nk = 0; VkResult r = VK_SUCCESS;
    for (uint32_t i = 0; i < n; i++) {
        twin *t = twin_of(bi[i].image); if (t) { t->src = bi[i].memory; t->soff = bi[i].memoryOffset; t->unpacked = 0; continue; }
        keep[nk++] = bi[i];
        if (nk == 32) { r = R.vkBindImageMemory2(V.dev, nk, keep); nk = 0; if (r) return r; }
    }
    return nk ? R.vkBindImageMemory2(V.dev, nk, keep) : r;
}
GV(vkGetImageSubresourceLayout, void, VkDevice d, VkImage im, const VkImageSubresource *s, VkSubresourceLayout *l) {
    (void)d; twin *t = twin_of(im);
    if (t) { l->offset = 0; l->rowPitch = t->spitch; l->size = t->spitch * t->h; l->arrayPitch = l->depthPitch = l->size; return; }
    R.vkGetImageSubresourceLayout(V.dev, im, s, l);
}
static VkComponentSwizzle swz_of(VkComponentSwizzle s, VkComponentSwizzle self, const VkComponentSwizzle base[4]) {   // a view swizzle composed over the twin's (r, g, 0, 1)
    if (s == VK_COMPONENT_SWIZZLE_IDENTITY) s = self;
    return s >= VK_COMPONENT_SWIZZLE_R && s <= VK_COMPONENT_SWIZZLE_A ? base[s - VK_COMPONENT_SWIZZLE_R] : s;
}
GV(vkCreateImageView, VkResult, VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *out) {
    (void)d; (void)a;
    if (ci->format == VK_FORMAT_R4G4_UNORM_PACK8 && twin_of(ci->image)) {
        static const VkComponentSwizzle base[4] = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE};
        VkImageViewCreateInfo c = *ci; c.format = VK_FORMAT_R4G4B4A4_UNORM_PACK16;
        c.components.r = swz_of(ci->components.r, VK_COMPONENT_SWIZZLE_R, base); c.components.g = swz_of(ci->components.g, VK_COMPONENT_SWIZZLE_G, base);
        c.components.b = swz_of(ci->components.b, VK_COMPONENT_SWIZZLE_B, base); c.components.a = swz_of(ci->components.a, VK_COMPONENT_SWIZZLE_A, base);
        return R.vkCreateImageView(V.dev, &c, NULL, out);
    }
    if (!g_rs_on) return R.vkCreateImageView(V.dev, ci, NULL, out);
    VkResult r = R.vkCreateImageView(V.dev, ci, NULL, out);
    if (!r) { rs_view *v = malloc(sizeof *v);
              if (v) { v->img = ci->image; v->mip = ci->subresourceRange.baseMipLevel; v->layer = ci->subresourceRange.baseArrayLayer;
                       v->layers = ci->subresourceRange.layerCount == VK_REMAINING_ARRAY_LAYERS ? 1 : ci->subresourceRange.layerCount; rs_put(&g_rsview, (uint64_t)(uintptr_t)*out, v); } }
    return r;
}
// Mapped memory: where the game mapped each allocation (the twins read their source through it)
GV(vkMapMemory, VkResult, VkDevice d, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize size, VkMemoryMapFlags f, void **pp) {
    (void)d; VkResult r = R.vkMapMemory(V.dev, m, off, size, f, pp);
    if (!r && *pp) { pthread_mutex_lock(&g_obj_mu); gv_map_put(&g_map, (uint64_t)(uintptr_t)m, (uint64_t)(uintptr_t)*pp - off); pthread_mutex_unlock(&g_obj_mu); }
    return r;
}
GV(vkUnmapMemory, void, VkDevice d, VkDeviceMemory m) {
    (void)d; pthread_mutex_lock(&g_obj_mu); gv_map_del(&g_map, (uint64_t)(uintptr_t)m); pthread_mutex_unlock(&g_obj_mu);
    R.vkUnmapMemory(V.dev, m);
}
GV(vkFreeMemory, void, VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) {
    (void)d; (void)a; if (!m) return;
    pthread_mutex_lock(&g_obj_mu); gv_map_del(&g_map, (uint64_t)(uintptr_t)m); pthread_mutex_unlock(&g_obj_mu);
    pthread_mutex_lock(&g_twin_mu); for (twin *t = g_twins; t; t = t->next) if (t->src == m) t->src = VK_NULL_HANDLE; pthread_mutex_unlock(&g_twin_mu);
    R.vkFreeMemory(V.dev, m, NULL);
}

// ---------- Render passes ----------
// NVIDIA's Switch driver keeps an attachment's contents when a pass opens it with LOAD_OP_DONT_CARE or ends it with STORE_OP_DONT_CARE (it discards nothing: upstream's
// reference, "Attachments opened with LOAD_OP_DONT_CARE"), and games draw over what such a pass left (Re:ZERO's post chain). A tiler's driver would start the tile
// memory undefined and drop what was drawn: LOAD and STORE instead. DM_VK_GUEST_KEEP=0 leaves them as the game made them
static int keep_on(void) { return VKA_ENV("DM_VK_GUEST_KEEP", 1) != 0; }
// Transfer commands inside a render pass (docs/reference/rendering.md "Copies inside a render pass"): Hagi copies from its EFB with vkCmdCopyImage between
// vkCmdBeginRenderPass and vkCmdEndRenderPass, which NVIDIA's driver runs in order; Vulkan allows no transfer command there, and a tiler running the pass in its tile
// memory copies what the image held before the pass (Qualcomm's driver drew the EFB-copy effects of Super Mario Sunshine over Mario and Peach). Such a command ends the
// pass, runs after a full barrier, and the pass goes on in a render pass of its own that loads every attachment from the layout the first one left it in (made with
// each single-subpass render pass: compatible with its framebuffers). DM_VK_GUEST_SPLIT=0 leaves the commands where the game put them
static gv_map g_rp_resume;   // render pass → its resume pass
static void rp_resume_make(VkRenderPass rp, const VkRenderPassCreateInfo *ci, const VkAttachmentDescription *at) {
    if (ci->subpassCount != 1 || !ci->attachmentCount || ci->attachmentCount > 16) return;
    VkAttachmentDescription a[16];
    for (uint32_t i = 0; i < ci->attachmentCount; i++) { a[i] = at[i]; a[i].loadOp = a[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD; a[i].initialLayout = a[i].finalLayout;
        if (a[i].initialLayout == VK_IMAGE_LAYOUT_UNDEFINED || a[i].initialLayout == VK_IMAGE_LAYOUT_PREINITIALIZED) a[i].initialLayout = VK_IMAGE_LAYOUT_GENERAL; }
    VkRenderPassCreateInfo c = *ci; c.pAttachments = a;
    VkRenderPass r = VK_NULL_HANDLE;
    if (!R.vkCreateRenderPass(V.dev, &c, NULL, &r)) { pthread_mutex_lock(&g_obj_mu); gv_map_put(&g_rp_resume, (uint64_t)(uintptr_t)rp, (uint64_t)(uintptr_t)r); pthread_mutex_unlock(&g_obj_mu); }
}
// The resolve pairs of a one-subpass render pass (a multisampled colour attachment and its resolve attachment), with the layouts the pass leaves them in
static uint32_t rs_pairs(const VkRenderPassCreateInfo *ci, rs_rp *o) {
    o->n = 0;
    if (!g_rs_on || ci->subpassCount != 1 || !ci->pSubpasses[0].pResolveAttachments) return 0;   // (off: no pairs, the pass made exactly as before)
    const VkSubpassDescription *sp = ci->pSubpasses;
    o->vmask = 0;   // multiview: the views the subpass renders (VkRenderPassMultiviewCreateInfo), each at its own layer
    for (const VkBaseInStructure *x = ci->pNext; x; x = x->pNext)
        if (x->sType == VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO) { const VkRenderPassMultiviewCreateInfo *mv = (const void *)x; if (mv->subpassCount && mv->pViewMasks) o->vmask = mv->pViewMasks[0]; }
    for (uint32_t i = 0; i < sp->colorAttachmentCount && o->n < 8; i++) {
        uint32_t c = sp->pColorAttachments[i].attachment, r = sp->pResolveAttachments[i].attachment;
        if (c >= ci->attachmentCount || r >= ci->attachmentCount || ci->pAttachments[c].samples == VK_SAMPLE_COUNT_1_BIT) continue;   // (also VK_ATTACHMENT_UNUSED)
        o->p[o->n].c = c; o->p[o->n].r = r; o->p[o->n].cl = ci->pAttachments[c].finalLayout; o->p[o->n].rl = ci->pAttachments[r].finalLayout; o->n++;
    }
    return o->n;
}
static void rs_note(VkRenderPass rp, const rs_rp *pr) { if (!g_rs_on) return; rs_rp *k = pr->n ? malloc(sizeof *k) : NULL; if (k) *k = *pr; rs_put(&g_rsrp, (uint64_t)(uintptr_t)rp, k); }
static VkResult rp_create1(VkDevice d, const VkRenderPassCreateInfo *ci, const VkAllocationCallbacks *a, VkRenderPass *out) {
    GV_IN("vkCreateRenderPass");
    (void)d; (void)a;
    rs_rp pr; uint32_t nres = rs_pairs(ci, &pr); int keep = keep_on();
    if ((!keep && !nres) || !ci->attachmentCount) { VkResult r0 = R.vkCreateRenderPass(V.dev, ci, NULL, out); if (!r0) { rp_resume_make(*out, ci, ci->pAttachments); rs_note(*out, &pr); } return r0; }
    VkAttachmentDescription at[16], *p = ci->attachmentCount <= 16 ? at : malloc(ci->attachmentCount * sizeof *p);
    if (!p) return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (uint32_t i = 0; i < ci->attachmentCount; i++) {
        p[i] = ci->pAttachments[i];
        if (!keep) continue;
        if (p[i].loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE) p[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        if (p[i].stencilLoadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE) p[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        if (p[i].storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE) p[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        if (p[i].stencilStoreOp == VK_ATTACHMENT_STORE_OP_DONT_CARE) p[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    for (uint32_t k = 0; k < nres; k++) p[pr.p[k].c].storeOp = VK_ATTACHMENT_STORE_OP_STORE;   // (the resolve after the pass reads the multisampled attachment)
    VkRenderPassCreateInfo c = *ci; c.pAttachments = p;
    VkResult r = R.vkCreateRenderPass(V.dev, &c, NULL, out);
    if (!r) { rp_resume_make(*out, &c, p); rs_note(*out, &pr); }
    if (p != at) free(p);
    return r;
}
static VkResult rp_create2(VkDevice d, const VkRenderPassCreateInfo2 *ci, const VkAllocationCallbacks *a, VkRenderPass *out) {
    (void)d; (void)a;
    if (!R.vkCreateRenderPass2) return VK_ERROR_EXTENSION_NOT_PRESENT;
    if (!keep_on() || !ci->attachmentCount) return R.vkCreateRenderPass2(V.dev, ci, NULL, out);
    VkAttachmentDescription2 at[16], *p = ci->attachmentCount <= 16 ? at : malloc(ci->attachmentCount * sizeof *p);
    if (!p) return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (uint32_t i = 0; i < ci->attachmentCount; i++) {
        p[i] = ci->pAttachments[i];
        if (p[i].loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE) p[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        if (p[i].stencilLoadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE) p[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        if (p[i].storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE) p[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        if (p[i].stencilStoreOp == VK_ATTACHMENT_STORE_OP_DONT_CARE) p[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    VkRenderPassCreateInfo2 c = *ci; c.pAttachments = p;
    VkResult r = R.vkCreateRenderPass2(V.dev, &c, NULL, out);
    if (p != at) free(p);
    return r;
}

// Each render pass's content as the game asked for it, for the pipeline dedup's key ("Pipelines made again")
GVB(vkCreateRenderPass, VkResult, VkDevice d, const VkRenderPassCreateInfo *ci, const VkAllocationCallbacks *a, VkRenderPass *out) {
    VkResult r = rp_create1(d, ci, a, out); if (!r) pd_rp_note(*out, ci, NULL); return r;
}
GVB(vkCreateRenderPass2, VkResult, VkDevice d, const VkRenderPassCreateInfo2 *ci, const VkAllocationCallbacks *a, VkRenderPass *out) {
    VkResult r = rp_create2(d, ci, a, out); if (!r) pd_rp_note(*out, NULL, ci); return r;
}
GV(vkDestroyRenderPass, void, VkDevice d, VkRenderPass rp, const VkAllocationCallbacks *a) {
    (void)d; (void)a; if (!rp) return;
    pd_rp_forget(rp);
    pthread_mutex_lock(&g_obj_mu); int k = gv_map_find(&g_rp_resume, (uint64_t)(uintptr_t)rp); VkRenderPass r = k >= 0 ? (VkRenderPass)(uintptr_t)g_rp_resume.v[k] : VK_NULL_HANDLE; if (k >= 0) gv_map_del(&g_rp_resume, (uint64_t)(uintptr_t)rp); pthread_mutex_unlock(&g_obj_mu);
    if (g_rs_on) rs_put(&g_rsrp, (uint64_t)(uintptr_t)rp, NULL);
    if (r) R.vkDestroyRenderPass(V.dev, r, NULL);   // (a command buffer that used it may not be submitted again once its pass is gone: Vulkan's rule for the game's pass too)
    R.vkDestroyRenderPass(V.dev, rp, NULL);
}
// Per command buffer: the open pass, for the transfer commands inside one (a buffer is recorded by one thread at a time)
typedef struct { VkRenderPass rp, resume; VkFramebuffer fb; VkRect2D area; VkSubpassContents contents; uint32_t subpass; int open, rec; uint64_t begins; VkCommandBuffer late; int late_open, late_ready;
                 uas_chunk *ua; VkCommandPool pool; } cb_pass;   // (ua: the buffer's aligned upload space, "Buffer-to-image copies"; pool: the one it came from)
static gv_map g_cbp;   // command buffer → cb_pass (malloc'd, kept for the buffer's life)
static _Atomic uint64_t g_split_n;
static cb_pass *cbp(VkCommandBuffer cb, int make) {
    pthread_mutex_lock(&g_obj_mu); int k = gv_map_find(&g_cbp, (uint64_t)(uintptr_t)cb); cb_pass *s = k >= 0 ? (cb_pass *)(uintptr_t)g_cbp.v[k] : NULL;
    if (!s && make && (s = calloc(1, sizeof *s))) gv_map_put(&g_cbp, (uint64_t)(uintptr_t)cb, (uint64_t)(uintptr_t)s);
    pthread_mutex_unlock(&g_obj_mu); return s;
}
// Commands recorded after vkEndCommandBuffer: Super Mario 64 records a layout barrier for a texture the CPU just wrote (PREINITIALIZED -> SHADER_READ_ONLY) into a command
// buffer it has already ended. NVIDIA's driver appends it (Turnip lets it pass too); Qualcomm's dereferenced null (SIGSEGV in its vkCmdPipelineBarrier at boot). Vulkan cannot
// append to an ended buffer: such a command goes into a side buffer of the host's, which is submitted right after that buffer the next time it goes to the queue (vkQueueSubmit),
// and is reset when the game begins its buffer again
static VkCommandPool g_late_pool; static pthread_mutex_t g_late_mu = PTHREAD_MUTEX_INITIALIZER;   // (the side buffers' pool: recording into any of them takes the lock)
static int late_any;   // a side buffer was ever opened (the submissions then look for theirs)
static VkCommandBuffer late_open(cb_pass *s) {   // with g_late_mu held
    if (!g_late_pool) { VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf};
                        if (R.vkCreateCommandPool(V.dev, &pi, NULL, &g_late_pool)) return VK_NULL_HANDLE; }
    if (!s->late) { VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g_late_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
                    if (R.vkAllocateCommandBuffers(V.dev, &ai, &s->late)) { s->late = VK_NULL_HANDLE; return VK_NULL_HANDLE; } }
    if (!s->late_open) { VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
                         if (s->late_ready) R.vkResetCommandBuffer(s->late, 0); s->late_ready = 0;
                         if (R.vkBeginCommandBuffer(s->late, &bi)) return VK_NULL_HANDLE; s->late_open = 1; }
    return s->late;
}
static void ua_release(cb_pass *s);   // ("Buffer-to-image copies")
GV(vkBeginCommandBuffer, VkResult, VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi) {
    cb_pass *s = cbp(cb, 1);
    if (s) { s->open = 0; s->rec = 1; s->begins++; if (s->ua) ua_release(s);
             if (s->late && (s->late_open || s->late_ready)) { pthread_mutex_lock(&g_late_mu); if (s->late_open) R.vkEndCommandBuffer(s->late); R.vkResetCommandBuffer(s->late, 0); s->late_open = s->late_ready = 0; pthread_mutex_unlock(&g_late_mu); } }
    return R.vkBeginCommandBuffer(cb, bi);
}
GV(vkEndCommandBuffer, VkResult, VkCommandBuffer cb) { cb_pass *s = cbp(cb, 0); if (s) s->rec = 0; return R.vkEndCommandBuffer(cb); }
GV(vkCmdBeginRenderPass, void, VkCommandBuffer cb, const VkRenderPassBeginInfo *bi, VkSubpassContents c) {
    cb_pass *s = cbp(cb, 1);
    if (s) { s->rp = bi->renderPass; s->fb = bi->framebuffer; s->area = bi->renderArea; s->contents = c; s->subpass = 0; s->open = 1;
             pthread_mutex_lock(&g_obj_mu); int k = gv_map_find(&g_rp_resume, (uint64_t)(uintptr_t)bi->renderPass); s->resume = k >= 0 ? (VkRenderPass)(uintptr_t)g_rp_resume.v[k] : VK_NULL_HANDLE; pthread_mutex_unlock(&g_obj_mu); }
    R.vkCmdBeginRenderPass(cb, bi, c);
}
GV(vkCmdNextSubpass, void, VkCommandBuffer cb, VkSubpassContents c) { cb_pass *s = cbp(cb, 0); if (s) s->subpass++; R.vkCmdNextSubpass(cb, c); }
// Resolve attachments: Qualcomm's driver leaves a pass's resolve attachments as they were when the pass draws nothing. SDL's GPU layer resolves a multisampled target
// with such a pass (colour LOAD, a resolve attachment, no draw): Mewgenics resolves its 4x scene that way, and every frame came out black but for the cursor drawn after
// it. Once a pass with resolve attachments ends, each pair is resolved again with vkCmdResolveImage over the render area and the layers the pass rendered (where the driver
// did resolve, the same result).
// On where the profile says so (guest_vk resolve_again: Mewgenics); DM_VK_GUEST_RESOLVE=0/1 overrides (read once): off, render passes, views and framebuffers go to the
// driver as the game made them and nothing is noted
static _Atomic uint64_t g_rs_n;
static VkResult rs_fb_create(VkDevice d, const VkFramebufferCreateInfo *ci, const VkAllocationCallbacks *a, VkFramebuffer *out) {
    (void)d; (void)a; VkResult r = R.vkCreateFramebuffer(V.dev, ci, NULL, out);
    if (!r) { rs_fb *f = NULL;
              if (!(ci->flags & VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT) && ci->attachmentCount <= 16 && (f = malloc(sizeof *f))) { f->n = ci->attachmentCount; f->layers = ci->layers; memcpy(f->v, ci->pAttachments, f->n * sizeof f->v[0]); }
              rs_put(&g_rsfb, (uint64_t)(uintptr_t)*out, f); }
    return r;
}
// vkDestroyFramebuffer's and vkDestroyImageView's slots: the record goes, then the driver's own entry point (the trampoline has cleared the allocator)
static PFN_vkDestroyFramebuffer rs_dfb; static PFN_vkDestroyImageView rs_dview;
static void rs_fb_destroy(VkDevice d, VkFramebuffer f, const VkAllocationCallbacks *a) { if (f) rs_put(&g_rsfb, (uint64_t)(uintptr_t)f, NULL); rs_dfb(d, f, a); }
static void rs_view_destroy(VkDevice d, VkImageView v, const VkAllocationCallbacks *a) { if (v) rs_put(&g_rsview, (uint64_t)(uintptr_t)v, NULL); rs_dview(d, v, a); }
static void rs_slots(void) {
    if (!g_rs_on) return;
    if (gvs_vkCreateFramebuffer) gvs_vkCreateFramebuffer = (void *)rs_fb_create;   // (its trampoline goes through the function that notes the views: same arguments)
    if (gvs_vkDestroyFramebuffer) { rs_dfb = (PFN_vkDestroyFramebuffer)gvs_vkDestroyFramebuffer; gvs_vkDestroyFramebuffer = (void *)rs_fb_destroy; }
    if (gvs_vkDestroyImageView) { rs_dview = (PFN_vkDestroyImageView)gvs_vkDestroyImageView; gvs_vkDestroyImageView = (void *)rs_view_destroy; }
}
static void rs_after(VkCommandBuffer cb, const cb_pass *s) {
    rs_rp pr; rs_fb fb; pr.n = 0; pr.vmask = 0; fb.n = 0; fb.layers = 0;
    pthread_mutex_lock(&g_obj_mu);
    int k = gv_map_find(&g_rsrp, (uint64_t)(uintptr_t)s->rp), f = k >= 0 ? gv_map_find(&g_rsfb, (uint64_t)(uintptr_t)s->fb) : -1;
    if (k >= 0 && f >= 0) { pr = *(const rs_rp *)(uintptr_t)g_rsrp.v[k]; fb = *(const rs_fb *)(uintptr_t)g_rsfb.v[f]; }
    pthread_mutex_unlock(&g_obj_mu);
    if (k >= 0 && f < 0) GRED_ONCE("a render pass with resolve attachments began with a framebuffer made without its views (imageless?): not resolved after it");
    for (uint32_t i = 0; i < pr.n; i++) {
        if (pr.p[i].c >= fb.n || pr.p[i].r >= fb.n) continue;
        rs_view vc, vr; uint64_t uc = 0, ur = 0; int ok = 0;
        pthread_mutex_lock(&g_obj_mu);
        int a = gv_map_find(&g_rsview, (uint64_t)(uintptr_t)fb.v[pr.p[i].c]), b = gv_map_find(&g_rsview, (uint64_t)(uintptr_t)fb.v[pr.p[i].r]);
        if (a >= 0 && b >= 0) { vc = *(const rs_view *)(uintptr_t)g_rsview.v[a]; vr = *(const rs_view *)(uintptr_t)g_rsview.v[b];
                                int x = gv_map_find(&g_imgu, (uint64_t)(uintptr_t)vc.img), y = gv_map_find(&g_imgu, (uint64_t)(uintptr_t)vr.img);
                                if (x >= 0 && y >= 0) { uc = g_imgu.v[x]; ur = g_imgu.v[y]; ok = 1; } }
        pthread_mutex_unlock(&g_obj_mu);
        if (!ok) { GRED_ONCE("a resolve attachment's view or image is not known here: not resolved after its pass"); continue; }
        if (!(uc & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || !(ur & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) { GRED_ONCE("a resolve pair without transfer usage (%#llx, %#llx): not resolved after its pass", (unsigned long long)uc, (unsigned long long)ur); continue; }
        VkImageLayout cl = pr.p[i].cl, rl = pr.p[i].rl;
        if (cl == VK_IMAGE_LAYOUT_UNDEFINED || rl == VK_IMAGE_LAYOUT_UNDEFINED || cl == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR || rl == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {
            GRED_ONCE("a resolve pair left in layouts %d/%d: not resolved after its pass", cl, rl); continue; }
        // the layers the pass rendered (vka_rsrange.h): the framebuffer's layer count, or with multiview the views of the mask, cut at the smaller view; the others are not touched
        rsr_range rg_l[RSR_MAX]; uint32_t nr = rsr_ranges(fb.layers, pr.vmask, vc.layers, vr.layers, rg_l);
        if (!nr) continue;
        VkImageMemoryBarrier ib[2 * RSR_MAX]; VkImageResolve rg[RSR_MAX];
        for (uint32_t j = 0; j < nr; j++) {
            ib[2 * j] = (VkImageMemoryBarrier){VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT, .oldLayout = cl,
                .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = vc.img,
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, vc.mip, 1, vc.layer + rg_l[j].first, rg_l[j].count}};
            ib[2 * j + 1] = (VkImageMemoryBarrier){VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = rl,
                .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = vr.img,
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, vr.mip, 1, vr.layer + rg_l[j].first, rg_l[j].count}};
            rg[j] = (VkImageResolve){.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, vc.mip, vc.layer + rg_l[j].first, rg_l[j].count}, .srcOffset = {s->area.offset.x, s->area.offset.y, 0},
                                     .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, vr.mip, vr.layer + rg_l[j].first, rg_l[j].count}, .dstOffset = {s->area.offset.x, s->area.offset.y, 0},
                                     .extent = {s->area.extent.width, s->area.extent.height, 1}};
        }
        R.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2 * nr, ib);
        R.vkCmdResolveImage(cb, vc.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vr.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, nr, rg);
        for (uint32_t j = 0; j < 2 * nr; j++) {
            ib[j].srcAccessMask = j & 1 ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT; ib[j].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
            ib[j].oldLayout = ib[j].newLayout; ib[j].newLayout = j & 1 ? rl : cl;
        }
        R.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 2 * nr, ib);
        uint64_t n = atomic_fetch_add(&g_rs_n, 1) + 1;
        if (n == 1 || n == 1000 || n == 100000) GLOG("resolve attachments resolved again after their pass: %llu so far (%ux%u)", (unsigned long long)n, s->area.extent.width, s->area.extent.height);
    }
}
GV(vkCmdEndRenderPass, void, VkCommandBuffer cb) { cb_pass *s = cbp(cb, 0); if (s) s->open = 0; R.vkCmdEndRenderPass(cb); if (g_rs_on && s && s->rp && s->fb) rs_after(cb, s); }
static void full_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    R.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}
// Before a transfer command: the open pass ended (1: resume after it with split_after). 0: no pass open, or one that cannot be split (the command stays inside it)
static cb_pass *split_before(VkCommandBuffer cb) {
    cb_pass *s = cbp(cb, 0);
    if (!s || !s->open) return NULL;
    if (!s->resume || s->subpass || s->contents != VK_SUBPASS_CONTENTS_INLINE || !VKA_ENV("DM_VK_GUEST_SPLIT", 1)) { GRED_ONCE("a transfer command inside a render pass that cannot be split (subpass %u, contents %d): left inside it", s->subpass, s->contents); return NULL; }
    R.vkCmdEndRenderPass(cb); full_barrier(cb);
    uint64_t n = atomic_fetch_add(&g_split_n, 1) + 1; if (n == 1 || n == 1000 || n == 100000) GLOG("transfer commands inside a render pass: %llu so far, each run between the pass and its resumption", (unsigned long long)n);
    return s;
}
static void split_after(VkCommandBuffer cb, cb_pass *s) {
    if (!s) return;
    full_barrier(cb);
    VkRenderPassBeginInfo bi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = s->resume, .framebuffer = s->fb, .renderArea = s->area};
    R.vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
}
#define SPLIT(call) do { cb_pass *s_ = split_before(cb); call; split_after(cb, s_); } while (0)
GV(vkCmdCopyBuffer, void, VkCommandBuffer cb, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *r) { SPLIT(R.vkCmdCopyBuffer(cb, s, d, n, r)); }
GV(vkCmdCopyImage, void, VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *r) { SPLIT(R.vkCmdCopyImage(cb, s, sl, d, dl, n, r)); }
GV(vkCmdBlitImage, void, VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageBlit *r, VkFilter f) { SPLIT(R.vkCmdBlitImage(cb, s, sl, d, dl, n, r, f)); }
// Buffer-to-image copies: Vulkan requires a copy's bufferOffset to be a multiple of the format's texel block size (16 bytes for BC3). Mewgenics packs its uploads into
// one staging buffer with no alignment, so a BC3 upload often starts 8 bytes off; NVIDIA's driver copies it as asked, Qualcomm's garbled the texture (backgrounds and
// the battle board in noise). Such a region is first copied (vkCmdCopyBuffer, which has no alignment rule) into upload space of the host's on a 256-byte offset, its
// pitches kept, and goes to the image from there. The space belongs to the command buffer and is reused once the game begins that buffer again (it has finished then:
// Vulkan's rule for a vkBeginCommandBuffer). On where the profile says so (guest_vk align_uploads: Mewgenics);
// DM_VK_GUEST_ALIGN_UPLOADS=0/1 overrides (read once): off, such copies go as the game made them
// The space's chunks, free list and figures (vka_uaspace.h): every chunk made (live), the high-water mark of that, and the idle ones on the free list. Idle space beyond
// UA_IDLE_MAX is given back to the driver at the next submission (a chunk is idle only once the buffer it served can no longer be pending: begun again, freed, or its
// pool reset or destroyed, all of which Vulkan allows only then). DM_VK_GUEST_LOG=1 logs the figures every 60 s
static uas_pool g_uas = UAS_POOL_INIT;
static _Atomic uint64_t g_ua_n;
#define UA_IDLE_MAX ((uint64_t)32 << 20)
static _Atomic uint64_t g_cbs_n[3];   // buffers freed, pools reset, pools destroyed (the 60 s line)
static void ua_release(cb_pass *s) { uas_release(&g_uas, &s->ua); }
// The driver's functions that make a chunk: loaded all together in gv_up, before g_up lets any command buffer record (a recording thread that loaded them itself let
// another see vkCreateBuffer set and vkBindBufferMemory not yet, and send its upload unaligned). Not all there: no upload space, uploads go as the game made them
static PFN_vkCreateBuffer ua_cbuf; static PFN_vkBindBufferMemory ua_bind; static PFN_vkDestroyBuffer ua_dbuf;
static int ua_make(void *ctx, uint64_t sz, uas_chunk *c) {   // big stack (the copy's trampoline)
    (void)ctx; VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sz, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkMemoryRequirements mr; VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    if (ua_cbuf(V.dev, &bi, NULL, &b)) return 1;
    R.vkGetBufferMemoryRequirements(V.dev, b, &mr); ai.allocationSize = mr.size; ai.memoryTypeIndex = g_gtype[0];
    if (R.vkAllocateMemory(V.dev, &ai, NULL, &m)) { ua_dbuf(V.dev, b, NULL); GRED_ONCE("no memory for aligned upload space: a misaligned upload goes as the game made it"); return 1; }
    if (ua_bind(V.dev, b, m, 0)) { ua_dbuf(V.dev, b, NULL); R.vkFreeMemory(V.dev, m, NULL); return 1; }
    c->buf = (uint64_t)(uintptr_t)b; c->mem = (uint64_t)(uintptr_t)m; return 0;
}
static void ua_unmake(void *ctx, uas_chunk *c) { (void)ctx; ua_dbuf(V.dev, (VkBuffer)(uintptr_t)c->buf, NULL); R.vkFreeMemory(V.dev, (VkDeviceMemory)(uintptr_t)c->mem, NULL); }
static void ua_slots(void) {   // gv_up, with g_ua_on set and g_up not yet published
    if (!g_ua_on) return;
    ua_cbuf = (PFN_vkCreateBuffer)vk.vkGetDeviceProcAddr(V.dev, "vkCreateBuffer"); ua_bind = (PFN_vkBindBufferMemory)vk.vkGetDeviceProcAddr(V.dev, "vkBindBufferMemory");
    ua_dbuf = (PFN_vkDestroyBuffer)vk.vkGetDeviceProcAddr(V.dev, "vkDestroyBuffer");
    if (ua_cbuf && ua_bind && ua_dbuf) uas_set(&g_uas, &(uas_fns){ua_make, ua_unmake, NULL});
    else GRED("the driver's vkCreateBuffer, vkBindBufferMemory or vkDestroyBuffer is missing: no aligned upload space, uploads go as the game made them");
}
static void ua_trim(void) {   // big stack (vkQueueSubmit): idle chunks beyond UA_IDLE_MAX go back to the driver, largest first; and the 60 s log line
    static uint64_t last; uint64_t now = now_ns();
    uas_unmake(&g_uas, uas_trim(&g_uas, UA_IDLE_MAX));
    pthread_mutex_lock(&g_uas.mu); uint64_t live = g_uas.live, hw = g_uas.hw, idle = g_uas.idle, trims = g_uas.trims; pthread_mutex_unlock(&g_uas.mu);
    if (g_log && hw && now - last >= 60000000000ull) { last = now;
        GLOG("aligned upload space: %llu KiB held (%llu KiB idle), high-water %llu KiB, %llu chunks given back, %llu uploads realigned so far; command buffers freed %llu, "
             "pools reset %llu, destroyed %llu", (unsigned long long)(live >> 10), (unsigned long long)(idle >> 10), (unsigned long long)(hw >> 10), (unsigned long long)trims,
             (unsigned long long)atomic_load(&g_ua_n), (unsigned long long)atomic_load(&g_cbs_n[0]), (unsigned long long)atomic_load(&g_cbs_n[1]), (unsigned long long)atomic_load(&g_cbs_n[2])); }
}
// A format's texel block: bytes, and its width and height in texels (1x1 for the uncompressed formats); bytes 0 for the formats not checked here (passed as they are)
static uint32_t ua_block(VkFormat f, uint32_t *bw, uint32_t *bh) {
    *bw = *bh = 1;
    if ((f >= VK_FORMAT_R4G4B4A4_UNORM_PACK16 && f <= VK_FORMAT_A1R5G5B5_UNORM_PACK16) || (f >= VK_FORMAT_R8G8_UNORM && f <= VK_FORMAT_R8G8_SRGB) ||
        (f >= VK_FORMAT_R16_UNORM && f <= VK_FORMAT_R16_SFLOAT)) return 2;
    if ((f >= VK_FORMAT_R8G8B8A8_UNORM && f <= VK_FORMAT_A2B10G10R10_SINT_PACK32) || (f >= VK_FORMAT_R16G16_UNORM && f <= VK_FORMAT_R16G16_SFLOAT) ||
        (f >= VK_FORMAT_R32_UINT && f <= VK_FORMAT_R32_SFLOAT) || f == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || f == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32) return 4;
    if ((f >= VK_FORMAT_R16G16B16A16_UNORM && f <= VK_FORMAT_R16G16B16A16_SFLOAT) || (f >= VK_FORMAT_R32G32_UINT && f <= VK_FORMAT_R32G32_SFLOAT) ||
        (f >= VK_FORMAT_R64_UINT && f <= VK_FORMAT_R64_SFLOAT)) return 8;
    if ((f >= VK_FORMAT_R32G32B32A32_UINT && f <= VK_FORMAT_R32G32B32A32_SFLOAT) || (f >= VK_FORMAT_R64G64_UINT && f <= VK_FORMAT_R64G64_SFLOAT)) return 16;
    if (f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_EAC_R11G11_SNORM_BLOCK) {   // BC, ETC2 and EAC: 4x4 blocks of 8 or 16 bytes
        *bw = *bh = 4;
        return (f <= VK_FORMAT_BC1_RGBA_SRGB_BLOCK || f == VK_FORMAT_BC4_UNORM_BLOCK || f == VK_FORMAT_BC4_SNORM_BLOCK ||
                (f >= VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK && f <= VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK) || f == VK_FORMAT_EAC_R11_UNORM_BLOCK || f == VK_FORMAT_EAC_R11_SNORM_BLOCK) ? 8 : 16;
    }
    if (f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK) {   // ASTC: 16 bytes, the block's size by format (UNORM and SRGB pairs)
        static const unsigned char d[14][2] = {{4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6}, {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12}};
        int i = (f - VK_FORMAT_ASTC_4x4_UNORM_BLOCK) / 2; *bw = d[i][0]; *bh = d[i][1]; return 16;
    }
    return 0;
}
static uas_chunk *ua_get(cb_pass *s, VkDeviceSize need) { return uas_get(&g_uas, &s->ua, need); }   // space for need bytes on a 256-byte offset, in one of the buffer's chunks (big stack: may make one)
static int ua_copy(VkCommandBuffer cb, VkBuffer src, VkImage d, VkImageLayout dl, uint32_t n, const VkBufferImageCopy *r) {   // 1 when done here
    if (!g_ua_on || !n) return 0;
    pthread_mutex_lock(&g_obj_mu); int k = gv_map_find(&g_imgf, (uint64_t)(uintptr_t)d); VkFormat f = k >= 0 ? (VkFormat)g_imgf.v[k] : VK_FORMAT_UNDEFINED; pthread_mutex_unlock(&g_obj_mu);
    uint32_t bw, bh, bs = ua_block(f, &bw, &bh), mis = 0;
    if (!bs) return 0;
    for (uint32_t i = 0; i < n; i++) mis |= (r[i].bufferOffset % bs) != 0;
    if (!mis) return 0;
    cb_pass *s = cbp(cb, 1); if (!s) return 0;
    VkBufferImageCopy ro[8], *o = n <= 8 ? ro : malloc(n * sizeof *o); VkBufferCopy bo[8], *bc = n <= 8 ? bo : malloc(n * sizeof *bc);
    VkDeviceSize need = 0; int done = 0;
    if (o && bc) {
        for (uint32_t i = 0; i < n; i++) {   // the region's bytes: whole pitches up to its last row of blocks, which ends at the region's own width
            uint32_t w = r[i].imageExtent.width, h = r[i].imageExtent.height, L = r[i].imageSubresource.layerCount * r[i].imageExtent.depth;
            uint32_t rl = r[i].bufferRowLength ? r[i].bufferRowLength : w, ih = r[i].bufferImageHeight ? r[i].bufferImageHeight : h;
            VkDeviceSize pitch = (VkDeviceSize)((rl + bw - 1) / bw) * bs, rows = (VkDeviceSize)(L ? L - 1 : 0) * ((ih + bh - 1) / bh) + (h + bh - 1) / bh;
            bc[i].srcOffset = r[i].bufferOffset; bc[i].size = rows ? (rows - 1) * pitch + (VkDeviceSize)((w + bw - 1) / bw) * bs : 0; need += 256 + bc[i].size;
        }
        uas_chunk *c = ua_get(s, need);
        if (c) {
            VkDeviceSize at = c->used;
            for (uint32_t i = 0; i < n; i++) { at = (at + 255) & ~(VkDeviceSize)255; o[i] = r[i]; o[i].bufferOffset = at; bc[i].dstOffset = at; at += bc[i].size; }
            c->used = at;
            VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
            R.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
            R.vkCmdCopyBuffer(cb, src, (VkBuffer)(uintptr_t)c->buf, n, bc);
            mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            R.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
            R.vkCmdCopyBufferToImage(cb, (VkBuffer)(uintptr_t)c->buf, d, dl, n, o);
            uint64_t q = atomic_fetch_add(&g_ua_n, 1) + 1;
            if (q == 1 || q == 1000 || q == 100000) GLOG("uploads whose buffer offset breaks Vulkan's alignment rule (format %d, offset %llu), copied to an aligned place first: %llu so far",
                                                         f, (unsigned long long)r[0].bufferOffset, (unsigned long long)q);
            done = 1;
        }
    }
    if (o != ro) free(o);
    if (bc != bo) free(bc);
    return done;
}
GVB(vkCmdCopyBufferToImage, void, VkCommandBuffer cb, VkBuffer s, VkImage d, VkImageLayout dl, uint32_t n, const VkBufferImageCopy *r) { SPLIT(if (!ua_copy(cb, s, d, dl, n, r)) R.vkCmdCopyBufferToImage(cb, s, d, dl, n, r)); }
// A command buffer's upload space also comes back when the game frees the buffer or resets or destroys its pool (none of its buffers may be pending then). The four
// trampolines' slots point at these (same arguments; the trampoline has cleared the allocator), which call the driver's own entry point
static PFN_vkAllocateCommandBuffers cbs_alloc; static PFN_vkFreeCommandBuffers cbs_free; static PFN_vkResetCommandPool cbs_reset; static PFN_vkDestroyCommandPool cbs_destroy;
static VkResult cbs_alloc_w(VkDevice d, const VkCommandBufferAllocateInfo *ai, VkCommandBuffer *out) {
    VkResult r = cbs_alloc(d, ai, out);
    if (!r) for (uint32_t i = 0; i < ai->commandBufferCount; i++) { cb_pass *s = cbp(out[i], 1); if (s) s->pool = ai->commandPool; }
    return r;
}
static void cbs_drop(cb_pass *s) { if (s->ua) ua_release(s); if (!s->late) free(s); }   // (a buffer with a side buffer keeps its record: the side buffer stays, as before)
static void cbs_free_w(VkDevice d, VkCommandPool p, uint32_t n, const VkCommandBuffer *cb) {
    atomic_fetch_add(&g_cbs_n[0], n);
    for (uint32_t i = 0; i < n; i++) {
        if (!cb[i]) continue;
        pthread_mutex_lock(&g_obj_mu); int k = gv_map_find(&g_cbp, (uint64_t)(uintptr_t)cb[i]); cb_pass *s = k >= 0 ? (cb_pass *)(uintptr_t)g_cbp.v[k] : NULL;
        if (s && !s->late) gv_map_del(&g_cbp, (uint64_t)(uintptr_t)cb[i]); pthread_mutex_unlock(&g_obj_mu);
        if (s) cbs_drop(s);
    }
    cbs_free(d, p, n, cb);
}
static void cbs_pool(VkCommandPool p, int gone) {   // every buffer of pool p gives its space back (gone: and its record goes); the space goes back with the table's lock released
    cb_pass *one[64], **v = one; uint32_t n = 0, cap = 64;
    pthread_mutex_lock(&g_obj_mu);
    for (uint32_t i = 0; i < g_cbp.cap; i++) {
        uint64_t key = g_cbp.k[i]; if (!key || key == ~0ull) continue;
        cb_pass *s = (cb_pass *)(uintptr_t)g_cbp.v[i]; if (!s || s->pool != p) continue;
        if (n == cap) { cb_pass **w = malloc(2 * cap * sizeof *w); if (!w) break; memcpy(w, v, n * sizeof *w); if (v != one) free(v); v = w; cap *= 2; }
        if (gone && !s->late) { g_cbp.k[i] = ~0ull; g_cbp.v[i] = 0; g_cbp.dead++; }
        v[n++] = s;
    }
    pthread_mutex_unlock(&g_obj_mu);
    for (uint32_t i = 0; i < n; i++) { if (gone) cbs_drop(v[i]); else if (v[i]->ua) ua_release(v[i]); }
    if (v != one) free(v);
}
static VkResult cbs_reset_w(VkDevice d, VkCommandPool p, VkCommandPoolResetFlags f) { atomic_fetch_add(&g_cbs_n[1], 1); if (p) cbs_pool(p, 0); return cbs_reset(d, p, f); }
static void cbs_destroy_w(VkDevice d, VkCommandPool p, const VkAllocationCallbacks *a) { atomic_fetch_add(&g_cbs_n[2], 1); if (p) cbs_pool(p, 1); cbs_destroy(d, p, a); }
static void cbs_slots(void) {
    if (!VKA_ENV("DM_VK_GUEST_CB_RECLAIM", g_ua_on)) return;   // (the space it gives back is the aligned uploads': on whenever they are, gv_up sets g_ua_on first)
    if (!gvs_vkAllocateCommandBuffers || !gvs_vkFreeCommandBuffers || !gvs_vkResetCommandPool || !gvs_vkDestroyCommandPool) return;
    cbs_alloc = (PFN_vkAllocateCommandBuffers)gvs_vkAllocateCommandBuffers; cbs_free = (PFN_vkFreeCommandBuffers)gvs_vkFreeCommandBuffers;
    cbs_reset = (PFN_vkResetCommandPool)gvs_vkResetCommandPool; cbs_destroy = (PFN_vkDestroyCommandPool)gvs_vkDestroyCommandPool;
    gvs_vkAllocateCommandBuffers = (void *)cbs_alloc_w; gvs_vkFreeCommandBuffers = (void *)cbs_free_w;
    gvs_vkResetCommandPool = (void *)cbs_reset_w; gvs_vkDestroyCommandPool = (void *)cbs_destroy_w;
}
GV(vkCmdCopyImageToBuffer, void, VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkBuffer d, uint32_t n, const VkBufferImageCopy *r) { SPLIT(R.vkCmdCopyImageToBuffer(cb, s, sl, d, n, r)); }
GV(vkCmdUpdateBuffer, void, VkCommandBuffer cb, VkBuffer d, VkDeviceSize off, VkDeviceSize n, const void *data) { SPLIT(R.vkCmdUpdateBuffer(cb, d, off, n, data)); }
GV(vkCmdFillBuffer, void, VkCommandBuffer cb, VkBuffer d, VkDeviceSize off, VkDeviceSize n, uint32_t v) { SPLIT(R.vkCmdFillBuffer(cb, d, off, n, v)); }
GV(vkCmdClearColorImage, void, VkCommandBuffer cb, VkImage im, VkImageLayout l, const VkClearColorValue *c, uint32_t n, const VkImageSubresourceRange *r) { SPLIT(R.vkCmdClearColorImage(cb, im, l, c, n, r)); }
GV(vkCmdClearDepthStencilImage, void, VkCommandBuffer cb, VkImage im, VkImageLayout l, const VkClearDepthStencilValue *c, uint32_t n, const VkImageSubresourceRange *r) { SPLIT(R.vkCmdClearDepthStencilImage(cb, im, l, c, n, r)); }
GV(vkCmdResolveImage, void, VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageResolve *r) { SPLIT(R.vkCmdResolveImage(cb, s, sl, d, dl, n, r)); }

GV(vkCmdPipelineBarrier, void, VkCommandBuffer cb, VkPipelineStageFlags ss, VkPipelineStageFlags ds, VkDependencyFlags df, uint32_t nm, const VkMemoryBarrier *mb,
   uint32_t nb, const VkBufferMemoryBarrier *bb, uint32_t ni, const VkImageMemoryBarrier *ib) {
    GV_IN("vkCmdPipelineBarrier");
    { cb_pass *s = cbp(cb, 0);
      if (s && !s->rec && s->begins) {
          GRED_ONCE("the game records commands into a command buffer it has ended (vkCmdPipelineBarrier): they run right after it, from a buffer of the host's");
          late_any = 1; pthread_mutex_lock(&g_late_mu); VkCommandBuffer l = late_open(s); if (l) R.vkCmdPipelineBarrier(l, ss, ds, df, nm, mb, nb, bb, ni, ib); pthread_mutex_unlock(&g_late_mu);
          return;
      } }
    R.vkCmdPipelineBarrier(cb, ss, ds, df, nm, mb, nb, bb, ni, ib);
}

// ---------- Descriptor pools and sets ----------
// A game frees descriptor sets whose pool it already reset or destroyed (Super Mario 64 as it leaves); the Switch's driver lets it pass, the phone's would free memory
// it no longer owns. Each pool has a generation (bumped by a reset); a set remembers its pool's and is freed only while both still hold
static gv_map g_pool, g_set;   // pool → generation; set → pool
static gv_map g_setgen;        // set → its pool's generation at allocation
GV(vkCreateDescriptorPool, VkResult, VkDevice d, const VkDescriptorPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorPool *out) {
    (void)d; (void)a; VkResult r = R.vkCreateDescriptorPool(V.dev, ci, NULL, out);
    if (!r) { pthread_mutex_lock(&g_obj_mu); gv_map_put(&g_pool, (uint64_t)(uintptr_t)*out, 1); pthread_mutex_unlock(&g_obj_mu); }
    return r;
}
GV(vkDestroyDescriptorPool, void, VkDevice d, VkDescriptorPool p, const VkAllocationCallbacks *a) {
    (void)d; (void)a; if (!p) return;
    pthread_mutex_lock(&g_obj_mu); gv_map_del(&g_pool, (uint64_t)(uintptr_t)p); pthread_mutex_unlock(&g_obj_mu);
    R.vkDestroyDescriptorPool(V.dev, p, NULL);
}
GV(vkResetDescriptorPool, VkResult, VkDevice d, VkDescriptorPool p, VkDescriptorPoolResetFlags f) {
    GV_IN("vkResetDescriptorPool");
    (void)d; pthread_mutex_lock(&g_obj_mu); int k = gv_map_find(&g_pool, (uint64_t)(uintptr_t)p); if (k >= 0) g_pool.v[k]++; pthread_mutex_unlock(&g_obj_mu);
    return R.vkResetDescriptorPool(V.dev, p, f);
}
GV(vkAllocateDescriptorSets, VkResult, VkDevice d, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *out) {
    GV_IN("vkAllocateDescriptorSets");
    (void)d; VkResult r = R.vkAllocateDescriptorSets(V.dev, ai, out);
    if (!r) {
        pthread_mutex_lock(&g_obj_mu);
        int k = gv_map_find(&g_pool, (uint64_t)(uintptr_t)ai->descriptorPool); uint64_t gen = k >= 0 ? g_pool.v[k] : 0;
        for (uint32_t i = 0; i < ai->descriptorSetCount; i++) { gv_map_put(&g_set, (uint64_t)(uintptr_t)out[i], (uint64_t)(uintptr_t)ai->descriptorPool); gv_map_put(&g_setgen, (uint64_t)(uintptr_t)out[i], gen); }
        pthread_mutex_unlock(&g_obj_mu);
    }
    return r;
}
GV(vkFreeDescriptorSets, VkResult, VkDevice d, VkDescriptorPool p, uint32_t n, const VkDescriptorSet *sets) {
    GV_IN("vkFreeDescriptorSets");
    (void)d; VkDescriptorSet keep[64]; uint32_t nk = 0, gone = 0; VkResult r = VK_SUCCESS;
    pthread_mutex_lock(&g_obj_mu);
    int pk = gv_map_find(&g_pool, (uint64_t)(uintptr_t)p); uint64_t gen = pk >= 0 ? g_pool.v[pk] : 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t s = (uint64_t)(uintptr_t)sets[i]; if (!s) continue;
        int k = gv_map_find(&g_set, s), kg = gv_map_find(&g_setgen, s);
        int live = pk >= 0 && k >= 0 && g_set.v[k] == (uint64_t)(uintptr_t)p && kg >= 0 && g_setgen.v[kg] == gen;
        if (k >= 0) gv_map_del(&g_set, s);
        if (kg >= 0) gv_map_del(&g_setgen, s);
        if (!live) { gone++; continue; }
        keep[nk++] = sets[i];
        if (nk == 64) { pthread_mutex_unlock(&g_obj_mu); r = R.vkFreeDescriptorSets(V.dev, p, nk, keep); pthread_mutex_lock(&g_obj_mu); nk = 0; }
    }
    pthread_mutex_unlock(&g_obj_mu);
    if (nk) r = R.vkFreeDescriptorSets(V.dev, p, nk, keep);
    if (gone) GRED_ONCE("the game frees descriptor sets whose pool it reset or destroyed (%u): ignored, as the Switch's driver does", gone);
    return r;
}

// ---------- Shaders and pipelines ----------
// Scaled vertex formats the device cannot fetch (vka_guest_vin.c): a vertex module's code is kept while the module lives, so a pipeline that feeds one of its inputs in
// such a format gets a copy whose input reads the integer format and converts it
uint32_t *vkg_spv_scaled(const uint32_t *w, size_t n, const uint8_t conv[32], size_t *out_n, char *why, size_t wn);   // vka_guest_vin.c
uint32_t *vkg_spv_nonuniform(const uint32_t *w, size_t n, size_t *out_n, unsigned *kinds, char *why, size_t wn);   // vka_guest_vin.c
uint32_t *vkg_spv_dual(const uint32_t *w, size_t n, size_t *out_n, char *why, size_t wn);   // vka_guest_vin.c
uint32_t *vkg_spv_strides(const uint32_t *w, size_t n, size_t *out_n);   // vka_guest_vin.c
// The device's non-uniform descriptor indexing (bits as vkg_spv_nonuniform's kinds; the replay's device enables every feature it has, vka_dev.c)
static unsigned nu_have(void) {
    static int v = -1;
    if (v < 0) {
        VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f12};
        vk.vkGetPhysicalDeviceFeatures2(V.pd, &f2);
        v = (f12.shaderUniformBufferArrayNonUniformIndexing ? 1 : 0) | (f12.shaderStorageBufferArrayNonUniformIndexing ? 2 : 0) | (f12.shaderSampledImageArrayNonUniformIndexing ? 4 : 0) |
            (f12.shaderStorageImageArrayNonUniformIndexing ? 8 : 0);
        GLOG("non-uniform descriptor indexing on this device: uniform buffers %d, storage buffers %d, sampled images %d, storage images %d", v & 1, v >> 1 & 1, v >> 2 & 1, v >> 3 & 1);
    }
    return (unsigned)v;
}
static int g_vin_scaled = -1;   // 1: the device fetches every scaled format the check found (nothing kept), 0: some it cannot
static int scaled_of(VkFormat f, VkFormat *ifmt) {   // 1 USCALED, 2 SSCALED (*ifmt: its UINT / SINT twin, two values on in every group), 0 neither
    static const VkFormat us[] = {VK_FORMAT_R8_USCALED, VK_FORMAT_R8G8_USCALED, VK_FORMAT_R8G8B8_USCALED, VK_FORMAT_B8G8R8_USCALED, VK_FORMAT_R8G8B8A8_USCALED,
        VK_FORMAT_B8G8R8A8_USCALED, VK_FORMAT_A8B8G8R8_USCALED_PACK32, VK_FORMAT_A2R10G10B10_USCALED_PACK32, VK_FORMAT_A2B10G10R10_USCALED_PACK32, VK_FORMAT_R16_USCALED,
        VK_FORMAT_R16G16_USCALED, VK_FORMAT_R16G16B16_USCALED, VK_FORMAT_R16G16B16A16_USCALED};
    for (size_t i = 0; i < sizeof us / sizeof *us; i++) {
        if (f == us[i]) { *ifmt = (VkFormat)(f + 2); return 1; }
        if (f == us[i] + 1) { *ifmt = (VkFormat)(f + 2); return 2; }
    }
    return 0;
}
static int vtx_ok(VkFormat f) { VkFormatProperties p; vk.vkGetPhysicalDeviceFormatProperties(V.pd, f, &p); return (p.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) != 0; }
static int vin_scaled_needed(void) {
    if (g_vin_scaled < 0) {
        int all = 1; VkFormat i;
        for (int f = VK_FORMAT_R8_USCALED; f <= VK_FORMAT_R16G16B16A16_SSCALED; f++) if (scaled_of((VkFormat)f, &i) && !vtx_ok((VkFormat)f)) all = 0;
        g_vin_scaled = all;
        GLOG("scaled vertex formats: %s", all ? "the device fetches them" : "the device lacks some: attributes in them are fed as integers and converted in the vertex shader");
    }
    return !g_vin_scaled;
}
static gv_map g_vcode;   // vertex and fragment modules → their code (malloc'd: u64 word count, then the words): the rewrites per pipeline start from it
static int has_entry(const uint32_t *w, size_t n, uint32_t model) {   // an entry point of that execution model (0 vertex, 4 fragment)
    for (size_t i = 5; i < n && (w[i] >> 16);) { if ((w[i] & 0xffff) == 15 && (w[i] >> 16) >= 3 && w[i + 1] == model) return 1; if ((w[i] & 0xffff) == 54) break; i += w[i] >> 16; }
    return 0;
}
GVB(vkCreateShaderModule, VkResult, VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *out) {
    GV_IN("vkCreateShaderModule");
    (void)d; (void)a;
    size_t nn = 0; uint32_t *fixed = vkg_spv_strides(ci->pCode, ci->codeSize / 4, &nn);
    VkShaderModuleCreateInfo c = *ci; if (fixed) { c.pCode = fixed; c.codeSize = nn * 4; GRED_ONCE("SPIR-V with ArrayStride on struct members (the Switch's driver takes it): the strides copied onto the array types"); }
    {   // descriptor arrays indexed per invocation: declared NonUniform (vka_guest_vin.c)
        size_t nu_n = 0; unsigned kinds = 0; char why[96];
        uint32_t *nu = vkg_spv_nonuniform(c.pCode, c.codeSize / 4, &nu_n, &kinds, why, sizeof why);
        if (nu && (kinds & ~nu_have())) { GRED_ONCE("a shader indexes descriptor arrays per invocation (kinds %#x) where the device cannot (%#x): left as made", kinds, nu_have()); free(nu); nu = NULL; }
        if (nu) { free(fixed); fixed = nu; c.pCode = nu; c.codeSize = nu_n * 4; static _Atomic int told; if (!atomic_exchange(&told, 1)) GLOG("descriptor arrays indexed per invocation (kinds %#x): the accesses decorated NonUniform (and every such shader from now on)", kinds); }
        else if (why[0]) GRED_ONCE("non-uniform descriptor indexing not declared: %s", why);
    }
    { static const char *cap; static int capn; if (!capn) { cap = getenv("DM_VK_GUEST_CAPTURE"); capn = 1; }   // DM_VK_GUEST_CAPTURE=<folder>: every module the game makes, as <hash>.spv
      if (cap && *cap) { uint64_t h = 1469598103934665603ull; const uint8_t *b = (const uint8_t *)c.pCode; for (size_t i = 0; i < c.codeSize; i++) h = (h ^ b[i]) * 1099511628211ull;
          char p[600]; snprintf(p, sizeof p, "%s/%016llx.spv", cap, (unsigned long long)h); FILE *fo = fopen(p, "wb"); if (fo) { fwrite(c.pCode, 1, c.codeSize, fo); fclose(fo); } } }
    uint64_t f = vka_fp_host(NULL); VkResult r = R.vkCreateShaderModule(V.dev, &c, NULL, out); vka_fp_back(f);
    if (!r && ((vin_scaled_needed() && has_entry(c.pCode, c.codeSize / 4, 0)) || (V.dual_src && has_entry(c.pCode, c.codeSize / 4, 4)))) {
        uint64_t *keep = malloc(8 + c.codeSize);
        if (keep) { keep[0] = c.codeSize / 4; memcpy(keep + 1, c.pCode, c.codeSize); pthread_mutex_lock(&g_obj_mu); gv_map_put(&g_vcode, (uint64_t)(uintptr_t)*out, (uint64_t)(uintptr_t)keep); pthread_mutex_unlock(&g_obj_mu); }
    }
    free(fixed);
    static _Atomic uint64_t nmod; uint64_t k = atomic_fetch_add(&nmod, 1) + 1; if (!r && g_pd_on) atomic_fetch_add(&g_pd_c[6], 1);
    if (r) GRED("vkCreateShaderModule (%zu bytes): %d", ci->codeSize, r);
    else if (k == 1 || !(k & (k - 1))) GLOG("shader modules so far: %llu", (unsigned long long)k);
    return r;
}
GV(vkDestroyShaderModule, void, VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) {
    (void)d; (void)a; if (!m) return;
    pthread_mutex_lock(&g_obj_mu); int k = gv_map_find(&g_vcode, (uint64_t)(uintptr_t)m); void *keep = k >= 0 ? (void *)(uintptr_t)g_vcode.v[k] : NULL; if (k >= 0) gv_map_del(&g_vcode, (uint64_t)(uintptr_t)m); pthread_mutex_unlock(&g_obj_mu);
    free(keep); if (g_pd_on) atomic_fetch_add(&g_pd_c[7], 1); pd_drop((uint64_t)(uintptr_t)m, PDT_MOD);   // (entries that name it leave the lookup: the handle may come back for other code)
    R.vkDestroyShaderModule(V.dev, m, NULL);
}
// A pipeline whose vertex input has a scaled format the device cannot fetch: the copies it is made from (its stage array, vertex input state, attributes) and the
// rewritten vertex module, destroyed once the pipeline is made. 0 = nothing to change (or the rewrite failed: said once, the pipeline made as the game asked)
typedef struct { VkPipelineShaderStageCreateInfo st[8]; VkPipelineVertexInputStateCreateInfo vi; VkVertexInputAttributeDescription at[32]; VkShaderModule mod, fmod; } vin_fix;
static int pso_fix_scaled(VkGraphicsPipelineCreateInfo *ci, vin_fix *fx) {
    const VkPipelineVertexInputStateCreateInfo *vi = ci->pVertexInputState;
    if (!vi || !vi->vertexAttributeDescriptionCount || vi->vertexAttributeDescriptionCount > 32 || ci->stageCount > 8 || !vin_scaled_needed()) return 0;
    uint8_t conv[32] = {0}; int any = 0; VkFormat ifmt[32];
    for (uint32_t j = 0; j < vi->vertexAttributeDescriptionCount; j++) {
        const VkVertexInputAttributeDescription *d = &vi->pVertexAttributeDescriptions[j];
        int s = d->location < 32 ? scaled_of(d->format, &ifmt[j]) : 0;
        if (s && !vtx_ok(d->format)) { if (!vtx_ok(ifmt[j])) { GRED_ONCE("vertex format %d: neither it nor its integer twin %d can be fetched here", d->format, ifmt[j]); return 0; } conv[d->location] = (uint8_t)s; any = 1; }
    }
    if (!any) return 0;
    int vs = -1; for (uint32_t k = 0; k < ci->stageCount; k++) if (ci->pStages[k].stage == VK_SHADER_STAGE_VERTEX_BIT) vs = (int)k;
    if (vs < 0) return 0;
    pthread_mutex_lock(&g_obj_mu); int k = gv_map_find(&g_vcode, (uint64_t)(uintptr_t)ci->pStages[vs].module); const uint64_t *keep = k >= 0 ? (const uint64_t *)(uintptr_t)g_vcode.v[k] : NULL; pthread_mutex_unlock(&g_obj_mu);
    if (!keep) { GRED_ONCE("a pipeline feeds a scaled vertex format the device lacks, and its vertex module's code was not kept: drawn as made"); return 0; }
    char why[128]; size_t nn = 0; uint32_t *code = vkg_spv_scaled((const uint32_t *)(keep + 1), (size_t)keep[0], conv, &nn, why, sizeof why);
    if (!code) { if (why[0]) GRED_ONCE("scaled vertex input not rewritten: %s (drawn as made)", why); return 0; }
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nn * 4, .pCode = code};
    uint64_t f = vka_fp_host(NULL); VkResult r = R.vkCreateShaderModule(V.dev, &mi, NULL, &fx->mod); vka_fp_back(f);
    free(code);
    if (r) { GRED_ONCE("scaled vertex input: the rewritten module was refused: %d (drawn as made)", r); return 0; }
    memcpy(fx->st, ci->pStages, ci->stageCount * sizeof *fx->st); fx->st[vs].module = fx->mod; ci->pStages = fx->st;
    fx->vi = *vi; memcpy(fx->at, vi->pVertexAttributeDescriptions, vi->vertexAttributeDescriptionCount * sizeof *fx->at); fx->vi.pVertexAttributeDescriptions = fx->at;
    for (uint32_t j = 0; j < vi->vertexAttributeDescriptionCount; j++) if (fx->at[j].location < 32 && conv[fx->at[j].location]) fx->at[j].format = ifmt[j];
    ci->pVertexInputState = &fx->vi;
    static _Atomic int told; if (!atomic_exchange(&told, 1)) GLOG("scaled vertex input: a pipeline's scaled attributes fed as integers and converted in its vertex shader (and every such pipeline from now on)");
    return 1;
}
// Query ranges past the pool: Hagi resets its occlusion pool from the query in use to the pool's end, and when its index wraps it asks for a count of -2169 (first 0,
// count 0xfffff787 of a 2,176-query pool, Super Mario Sunshine at Delfino Airstrip). NVIDIA's driver ignores queries outside the pool; Qualcomm's wrote past its query
// memory (SIGSEGV in vulkan.adreno.so in vkCmdResetQueryPool, ~20 s into play). Queries outside a pool do not exist: every range is cut to the pool, a query outside it skipped
static gv_map g_qpool;   // query pool → its query count
static uint32_t qpool_n(VkQueryPool p) { pthread_mutex_lock(&g_obj_mu); int k = gv_map_find(&g_qpool, (uint64_t)(uintptr_t)p); uint32_t n = k >= 0 ? (uint32_t)g_qpool.v[k] : UINT32_MAX; pthread_mutex_unlock(&g_obj_mu); return n; }
static int qrange(VkQueryPool p, uint32_t *first, uint32_t *n, const char *who) {   // 0: nothing of the range is in the pool
    uint32_t size = qpool_n(p); if (size == UINT32_MAX) return 1;
    uint64_t end = (uint64_t)*first + *n;
    if (*first < size && end <= size) return 1;
    static _Atomic int told; if (atomic_fetch_add(&told, 1) < 4) GRED("%s: queries %u + %u of a pool of %u (the Switch's driver ignores those outside the pool): cut to the pool", who, *first, *n, size);
    if (*first >= size) return 0;
    *n = size - *first; return 1;
}
GV(vkCreateQueryPool, VkResult, VkDevice d, const VkQueryPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkQueryPool *out) {
    (void)d; (void)a; VkResult r = R.vkCreateQueryPool(V.dev, ci, NULL, out);
    if (!r) { pthread_mutex_lock(&g_obj_mu); gv_map_put(&g_qpool, (uint64_t)(uintptr_t)*out, ci->queryCount); pthread_mutex_unlock(&g_obj_mu); }
    OLOG("query pool %#llx: type %d, %u queries: %d", (unsigned long long)(uintptr_t)*out, ci->queryType, ci->queryCount, r);
    return r;
}
GV(vkDestroyQueryPool, void, VkDevice d, VkQueryPool p, const VkAllocationCallbacks *a) {
    (void)d; (void)a; if (!p) return;
    pthread_mutex_lock(&g_obj_mu); gv_map_del(&g_qpool, (uint64_t)(uintptr_t)p); pthread_mutex_unlock(&g_obj_mu);
    R.vkDestroyQueryPool(V.dev, p, NULL);
}
GV(vkCmdResetQueryPool, void, VkCommandBuffer cb, VkQueryPool p, uint32_t first, uint32_t n) {
    GV_IN("vkCmdResetQueryPool"); if (qrange(p, &first, &n, "vkCmdResetQueryPool") && n) R.vkCmdResetQueryPool(cb, p, first, n);
}
GV(vkResetQueryPool, void, VkDevice d, VkQueryPool p, uint32_t first, uint32_t n) {
    (void)d; if (qrange(p, &first, &n, "vkResetQueryPool") && n) R.vkResetQueryPool(V.dev, p, first, n);
}
GV(vkCmdBeginQuery, void, VkCommandBuffer cb, VkQueryPool p, uint32_t q, VkQueryControlFlags f) {
    GV_IN("vkCmdBeginQuery"); uint32_t one = 1; if (qrange(p, &q, &one, "vkCmdBeginQuery")) R.vkCmdBeginQuery(cb, p, q, f);
}
GV(vkCmdEndQuery, void, VkCommandBuffer cb, VkQueryPool p, uint32_t q) {
    GV_IN("vkCmdEndQuery"); uint32_t one = 1; if (qrange(p, &q, &one, "vkCmdEndQuery")) R.vkCmdEndQuery(cb, p, q);
}
GV(vkCmdCopyQueryPoolResults, void, VkCommandBuffer cb, VkQueryPool p, uint32_t first, uint32_t n, VkBuffer b, VkDeviceSize off, VkDeviceSize stride, VkQueryResultFlags f) {
    if (qrange(p, &first, &n, "vkCmdCopyQueryPoolResults") && n) R.vkCmdCopyQueryPoolResults(cb, p, first, n, b, off, stride, f);
}
GV(vkGetQueryPoolResults, VkResult, VkDevice d, VkQueryPool p, uint32_t first, uint32_t n, size_t size, void *data, VkDeviceSize stride, VkQueryResultFlags f) {
    (void)d; if (!qrange(p, &first, &n, "vkGetQueryPoolResults") || !n) return VK_SUCCESS;
    return R.vkGetQueryPoolResults(V.dev, p, first, n, size, data, stride, f);
}
static int src1(VkBlendFactor f) { return f >= VK_BLEND_FACTOR_SRC1_COLOR && f <= VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA; }
// A pipeline that blends with SRC1 whose fragment module writes source 1 at location 1 (vkg_spv_dual): a copy with it at Location 0 Index 1
static void pso_fix_dual(VkGraphicsPipelineCreateInfo *ci, vin_fix *fx) {
    const VkPipelineColorBlendStateCreateInfo *cb = ci->pColorBlendState;
    if (!V.dual_src || !cb || !cb->attachmentCount || ci->stageCount > 8) return;
    const VkPipelineColorBlendAttachmentState *a = &cb->pAttachments[0];
    if (!a->blendEnable || !(src1(a->srcColorBlendFactor) || src1(a->dstColorBlendFactor) || src1(a->srcAlphaBlendFactor) || src1(a->dstAlphaBlendFactor))) return;
    int fs = -1; for (uint32_t k = 0; k < ci->stageCount; k++) if (ci->pStages[k].stage == VK_SHADER_STAGE_FRAGMENT_BIT) fs = (int)k;
    if (fs < 0) return;
    pthread_mutex_lock(&g_obj_mu); int k = gv_map_find(&g_vcode, (uint64_t)(uintptr_t)ci->pStages[fs].module); const uint64_t *keep = k >= 0 ? (const uint64_t *)(uintptr_t)g_vcode.v[k] : NULL; pthread_mutex_unlock(&g_obj_mu);
    if (!keep) return;
    char why[96]; size_t nn = 0; uint32_t *code = vkg_spv_dual((const uint32_t *)(keep + 1), (size_t)keep[0], &nn, why, sizeof why);
    if (!code) { if (why[0]) GRED_ONCE("dual-source blending not rewritten: %s", why); return; }
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nn * 4, .pCode = code};
    uint64_t f = vka_fp_host(NULL); VkResult r = R.vkCreateShaderModule(V.dev, &mi, NULL, &fx->fmod); vka_fp_back(f);
    free(code);
    if (r) { GRED_ONCE("dual-source blending: the rewritten module was refused: %d", r); fx->fmod = VK_NULL_HANDLE; return; }
    if (ci->pStages != fx->st) { memcpy(fx->st, ci->pStages, ci->stageCount * sizeof *fx->st); ci->pStages = fx->st; }
    fx->st[fs].module = fx->fmod;
    static _Atomic int told; if (!atomic_exchange(&told, 1)) GLOG("dual-source blending: a fragment shader's source 1 at location 1 moved to location 0 index 1 (and every such pipeline from now on)");
}
// A pipeline with a logic op where the device has none: drawn without it, said once (Hagi makes a dozen VK_LOGIC_OP_INVERT pipelines at boot)
static int pso_fix_logic(VkGraphicsPipelineCreateInfo *ci, VkPipelineColorBlendStateCreateInfo *cb) {
    if (V.logic_op || !ci->pColorBlendState || !ci->pColorBlendState->logicOpEnable) return 0;
    *cb = *ci->pColorBlendState; cb->logicOpEnable = VK_FALSE; ci->pColorBlendState = cb;
    GRED_ONCE("a pipeline with logic op %d: the device has no logic ops, drawn without", cb->logicOp);
    return 1;
}
// Pipelines made without a pipeline cache: Mewgenics (SDL's GPU layer, which passes none) makes the same few pipelines again every frame at some screens (about 3 a
// frame at a battle prompt). The Switch's driver finds them again cheaply; Qualcomm's compiled each one anew, a whole core for the game's main thread (its shader
// compiler 70 % of the thread). Such a call takes a pipeline cache of the host's (made once, kept for the process), from which the driver gives back a pipeline it
// has made before. On where the profile says so (guest_vk pcache: Mewgenics); DM_VK_GUEST_PCACHE=0/1 overrides (read once): off, the calls go as the game made them
static VkPipelineCache pso_cache(VkPipelineCache c) {
    static int made; static VkPipelineCache g; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    if (c || !g_pc_on) return c;   // (off: the call as the game made it)
    pthread_mutex_lock(&mu);   // (a pipeline costs far more than the lock)
    if (!made) { made = 1;
                 VkPipelineCacheCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
                 if (gvs_vkCreatePipelineCache && ((PFN_vkCreatePipelineCache)gvs_vkCreatePipelineCache)(V.dev, &pi, NULL, &g) == VK_SUCCESS) GLOG("pipelines made without a pipeline cache: they go through one of the host's");
                 else { g = VK_NULL_HANDLE; GRED("no pipeline cache of the host's: pipelines made without one are made as the game asks"); } }
    c = g; pthread_mutex_unlock(&mu);
    return c;
}
static VkResult pso_make(VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, VkPipeline *out) {
    GV_IN("vkCreateGraphicsPipelines");
    c = pso_cache(c);
    VkGraphicsPipelineCreateInfo *cc = malloc(n * sizeof *cc); VkPipelineColorBlendStateCreateInfo *cbs = malloc(n * sizeof *cbs); vin_fix *fx = calloc(n, sizeof *fx);
    if (cc && cbs && fx) {
        memcpy(cc, ci, n * sizeof *cc);
        for (uint32_t j = 0; j < n; j++) { pso_fix_logic(&cc[j], &cbs[j]); pso_fix_scaled(&cc[j], &fx[j]); pso_fix_dual(&cc[j], &fx[j]); }
        ci = cc;
    }
    for (uint32_t i = 0; i < n; i++) { const VkPipelineVertexInputStateCreateInfo *vi = ci[i].pVertexInputState;
        for (uint32_t j = 0; vi && j < vi->vertexAttributeDescriptionCount; j++) fmt_check(vi->pVertexAttributeDescriptions[j].format, 1, 0, 0); }
    uint64_t f = vka_fp_host(NULL); VkResult r = R.vkCreateGraphicsPipelines(V.dev, c, n, ci, NULL, out); vka_fp_back(f);
    if (fx) for (uint32_t j = 0; j < n; j++) { if (fx[j].mod) R.vkDestroyShaderModule(V.dev, fx[j].mod, NULL); if (fx[j].fmod) R.vkDestroyShaderModule(V.dev, fx[j].fmod, NULL); }   // (a pipeline does not need its modules once made)
    free(cc); free(cbs); free(fx);
    static _Atomic uint64_t npso; uint64_t k = atomic_fetch_add(&npso, n) + n;
    if (r) { static _Atomic int nr; if (atomic_fetch_add(&nr, 1) < 16) GRED("vkCreateGraphicsPipelines (%u): %d", n, r); }
    else if (k <= n || !(k & (k - 1)) || (k & ~(k - 1)) < n) OLOG("graphics pipelines so far: %llu", (unsigned long long)k);
    return r;
}
// The driver's create of a miss (pdt_create, the table's lock released) and its destroy of one another thread made first
typedef struct { VkPipelineCache c; const VkGraphicsPipelineCreateInfo *ci; uint64_t h; size_t n; const pdt_names *nm; } pd_mk;
static int pd_make(void *ctx, uint64_t *p) {
    const pd_mk *m = ctx; VkPipeline q = VK_NULL_HANDLE;
    OLOG("pipeline dedup miss: key %016llx, %zu bytes, layout %#llx, modules %#llx %#llx", (unsigned long long)m->h, m->n, (unsigned long long)m->nm->layout,
         (unsigned long long)m->nm->mod[0], (unsigned long long)m->nm->mod[1]);
    VkResult r = pso_make(m->c, 1, m->ci, &q); *p = (uint64_t)(uintptr_t)q; return (int)r;
}
static void pd_unmake(void *ctx, uint64_t p) { (void)ctx; pd_real_destroy(V.dev, (VkPipeline)(uintptr_t)p, NULL); }
// The game's call: through the dedup table when it is on and the create is one it understands ("Pipelines made again"), else made as asked
GVB(vkCreateGraphicsPipelines, VkResult, VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *out) {
    (void)d; (void)a;
    if (!g_pd_on) return pso_make(c, n, ci, out);
    atomic_fetch_add(&g_pd_c[0], n);
    pd_buf b = {0}; pdt_names tmp = {0};
    if (n != 1) b.bad = PDR_COUNT + 1; else pd_key(ci, &b, &tmp);
    if (b.bad) { atomic_fetch_add(&g_pd_pass[b.bad - 1], n); free(b.p); VkResult r = pso_make(c, n, ci, out); pd_log(); return r; }
    uint64_t h = pd_hash(b.p, b.n);
    // the table's entry, else made with the lock released and put in the table (another thread may have put the same key meanwhile: that one is kept, this one destroyed)
    pd_mk m = {c, ci, h, b.n, &tmp}; uint64_t p = 0; int r = 0;
    int st = pdt_create(&g_pdt, h, b.p, b.n, &tmp, pd_make, pd_unmake, &m, &p, &r);
    free(b.p); *out = (VkPipeline)(uintptr_t)p;
    atomic_fetch_add(&g_pd_c[st == PDT_HIT ? 1 : 2], 1);   // (a miss also when the driver failed it)
    if (st == PDT_FAIL) { pd_log(); return (VkResult)r; }
    if (st == PDT_RACE) atomic_fetch_add(&g_pd_c[3], 1);
    if (st == PDT_FULL || st == PDT_NOMEM) atomic_fetch_add(&g_pd_pass[st == PDT_FULL ? PDR_CAP : PDR_MEM], 1);   // full: made as asked from now on, the entries there kept
    pd_log(); return VK_SUCCESS;
}
GVB(vkCreateComputePipelines, VkResult, VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *out) {
    GV_IN("vkCreateComputePipelines");
    (void)d; (void)a; c = pso_cache(c);
    uint64_t f = vka_fp_host(NULL); VkResult r = R.vkCreateComputePipelines(V.dev, c, n, ci, NULL, out); vka_fp_back(f);
    if (r) { static _Atomic int nr; if (atomic_fetch_add(&nr, 1) < 16) GRED("vkCreateComputePipelines (%u): %d", n, r); }
    return r;
}

// ---------- Queues ----------
// The game's queues are the replay's one queue, which the present thread and the replay also submit to: every call takes its lock
static uint64_t g_nsubmit;
// The submissions with the side buffers of their command buffers right after each (sv: the copies, freed by the caller); 0 = none to add
static int late_splice(uint32_t n, const VkSubmitInfo *si, VkSubmitInfo **sv, VkCommandBuffer **cbv) {
    uint32_t total = 0, add = 0;
    for (uint32_t i = 0; i < n; i++) for (uint32_t k = 0; k < si[i].commandBufferCount; k++) { total++; cb_pass *s = cbp(si[i].pCommandBuffers[k], 0); if (s && (s->late_open || s->late_ready)) add++; }
    if (!add) return 0;
    VkSubmitInfo *c = malloc(n * sizeof *c); VkCommandBuffer *b = malloc((total + add) * sizeof *b);
    if (!c || !b) { free(c); free(b); return 0; }
    uint32_t o = 0;
    pthread_mutex_lock(&g_late_mu);
    for (uint32_t i = 0; i < n; i++) {
        c[i] = si[i]; c[i].pCommandBuffers = b + o;
        for (uint32_t k = 0; k < si[i].commandBufferCount; k++) {
            b[o++] = si[i].pCommandBuffers[k];
            cb_pass *s = cbp(si[i].pCommandBuffers[k], 0);
            if (s && s->late_open) { R.vkEndCommandBuffer(s->late); s->late_open = 0; s->late_ready = 1; b[o++] = s->late; }   // (once: a later submission of the same buffer without a new begin does not take it again)
        }
        c[i].commandBufferCount = (uint32_t)(b + o - c[i].pCommandBuffers);
    }
    pthread_mutex_unlock(&g_late_mu);
    *sv = c; *cbv = b; return 1;
}
GVB(vkQueueSubmit, VkResult, VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f) {
    GV_IN("vkQueueSubmit"); twin_sync(); if (g_ua_on) ua_trim();
    VkSubmitInfo *sv = NULL; VkCommandBuffer *cbv = NULL;
    if (late_any && late_splice(n, si, &sv, &cbv)) si = sv;
    (void)q; dm_gfx_enter();
    pthread_mutex_lock(&V.qmu);
    VkResult r = vka_hung() ? VK_ERROR_DEVICE_LOST : R.vkQueueSubmit(V.q, n, si, f);
    g_nsubmit++;
    pthread_mutex_unlock(&V.qmu);
    free(sv); free(cbv);
    dm_gfx_leave();
    if (r == VK_ERROR_DEVICE_LOST) vka_device_lost("the game's vkQueueSubmit");
    else if (r) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) GRED("vkQueueSubmit (%u batches): %d", n, r); }
    return r;
}
GVB(vkQueueSubmit2, VkResult, VkQueue q, uint32_t n, const VkSubmitInfo2 *si, VkFence f) {
    GV_IN("vkQueueSubmit2");
    (void)q; if (!R.vkQueueSubmit2) return VK_ERROR_EXTENSION_NOT_PRESENT;
    dm_gfx_enter(); pthread_mutex_lock(&V.qmu);
    VkResult r = vka_hung() ? VK_ERROR_DEVICE_LOST : R.vkQueueSubmit2(V.q, n, si, f); g_nsubmit++;
    pthread_mutex_unlock(&V.qmu); dm_gfx_leave();
    if (r == VK_ERROR_DEVICE_LOST) vka_device_lost("the game's vkQueueSubmit2");
    return r;
}
GVB(vkQueueBindSparse, VkResult, VkQueue q, uint32_t n, const VkBindSparseInfo *bi, VkFence f) {
    (void)q; pthread_mutex_lock(&V.qmu); VkResult r = R.vkQueueBindSparse(V.q, n, bi, f); pthread_mutex_unlock(&V.qmu); return r;
}
GVB(vkQueueWaitIdle, VkResult, VkQueue q) {
    GV_IN("vkQueueWaitIdle");
    (void)q; if (vka_hung()) return VK_ERROR_DEVICE_LOST;
    pthread_mutex_lock(&V.qmu); VkResult r = R.vkQueueWaitIdle(V.q); pthread_mutex_unlock(&V.qmu); return r;
}
GVB(vkDeviceWaitIdle, VkResult, VkDevice d) { (void)d; return h_vkQueueWaitIdle(V.q); }
GVB(vkWaitForFences, VkResult, VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t timeout) {
    GV_IN("vkWaitForFences");
    (void)d; if (vka_hung()) return VK_ERROR_DEVICE_LOST;
    return R.vkWaitForFences(V.dev, n, f, all, timeout);
}
GVB(vkWaitSemaphores, VkResult, VkDevice d, const VkSemaphoreWaitInfo *wi, uint64_t timeout) {
    (void)d; if (vka_hung()) return VK_ERROR_DEVICE_LOST;
    return R.vkWaitSemaphores(V.dev, wi, timeout);
}

// ---------- Swapchains and presents ----------
// A swapchain's images are made here as vka_img (the present shows them as it shows the NVN window texture). An image goes round GENERAL (where the present reads it)
// → PRESENT_SRC (acquired: the game's first barrier may take it from PRESENT_SRC or UNDEFINED) → the game's drawing → PRESENT_SRC (presented) → GENERAL: two command
// buffers per image do the transitions, recorded once
enum { GV_NSWAP = 4 };
typedef struct {
    uint32_t n, next, w, h; VkFormat fmt;
    vka_img *im[GV_NSWAP]; VkCommandBuffer acq[GV_NSWAP], hand[GV_NSWAP]; uint64_t ticket[GV_NSWAP];
    VkCommandPool pool;
    uint64_t next_acq;
    unsigned char acquired[GV_NSWAP];
} gv_swap;
static VkFormat unorm_twin(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    default: return f;
    }
}
static VkFormat srgb_twin(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_SRGB;
    case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_SRGB;
    case VK_FORMAT_A8B8G8R8_UNORM_PACK32: return VK_FORMAT_A8B8G8R8_SRGB_PACK32;
    default: return VK_FORMAT_UNDEFINED;
    }
}
static void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    R.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}
static VkCommandBuffer record(VkCommandPool pool, VkImage img, VkImageLayout from, VkImageLayout to, VkCommandBufferUsageFlags use) {
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cb = VK_NULL_HANDLE;
    if (R.vkAllocateCommandBuffers(V.dev, &ai, &cb)) return VK_NULL_HANDLE;
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = use};
    R.vkBeginCommandBuffer(cb, &bi); barrier(cb, img, from, to); R.vkEndCommandBuffer(cb);
    return cb;
}
static vka_img *swap_img(const VkSwapchainCreateInfoKHR *ci, uint32_t k) {
    VkFormat fmt = unorm_twin(ci->imageFormat), srgb = srgb_twin(fmt);
    vka_img *im = calloc(1, sizeof *im);
    if (!im) return NULL;
    im->serial = 0xF7000000ull + k; im->refs = 1; im->inited = 1; im->gpu_owned = 1;
    im->f = (vka_fmt){fmt, fmt, 0, 0, 4, 1, 1};
    im->d.target = NVN_TEXTURE_TARGET_2D; im->d.width = ci->imageExtent.width; im->d.height = ci->imageExtent.height;
    VkImageUsageFlags use = ci->imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkImageCreateFlags fl = srgb ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
    VkImageFormatProperties ifp;
    if ((use & VK_IMAGE_USAGE_STORAGE_BIT) && vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, fmt, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, use, fl, &ifp)) {
        GRED_ONCE("swapchain format %d cannot be a storage image here: made without storage use", ci->imageFormat); use &= ~VK_IMAGE_USAGE_STORAGE_BIT; }
    im->usage = use; im->aspect = VK_IMAGE_ASPECT_COLOR_BIT; im->w = ci->imageExtent.width; im->h = ci->imageExtent.height; im->depth = im->layers = im->levels = im->samples = 1;
    VkFormat vf[2] = {fmt, srgb}; VkImageFormatListCreateInfo fli = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, .viewFormatCount = 2, .pViewFormats = vf};
    VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = srgb ? &fli : NULL, .flags = fl, .imageType = VK_IMAGE_TYPE_2D, .format = fmt,
        .extent = {im->w, im->h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = use};
    VkResult r = R.vkCreateImage(V.dev, &ic, NULL, &im->img);
    VkMemoryRequirements mr = {0}; if (!r) R.vkGetImageMemoryRequirements(V.dev, im->img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = R.vkAllocateMemory(V.dev, &ai, NULL, &im->m.dm);   // its own allocation (size 0 in vka_imem: not in the image memory stats)
    if (!r) r = vk.vkBindImageMemory(V.dev, im->img, im->m.dm, 0);
    if (r) { GRED("swapchain image %ux%u format %d: %d", im->w, im->h, ci->imageFormat, r); vka_tex_drop(im); return NULL; }
    return im;
}
static void swap_free(gv_swap *sc) {
    for (uint32_t i = 0; i < sc->n; i++) if (sc->ticket[i]) mtl_present_wait(sc->ticket[i]);   // the present thread has handed its last copy of each to the queue
    h_vkQueueWaitIdle(V.q);   // ... and the queue has run them, and the transitions (their command buffers go with the pool)
    pthread_mutex_lock(&g_obj_mu);
    for (uint32_t i = 0; i < sc->n; i++) if (sc->im[i]) gv_map_del(&g_swapimg, (uint64_t)(uintptr_t)sc->im[i]->img);
    pthread_mutex_unlock(&g_obj_mu);
    for (uint32_t i = 0; i < sc->n; i++) vka_tex_drop(sc->im[i]);   // destroyed once the fences that used them are done (vka_tex.c unref_locked)
    if (sc->pool) R.vkDestroyCommandPool(V.dev, sc->pool, NULL);
    free(sc);
}
GVB(vkCreateSwapchainKHR, VkResult, VkDevice d, const VkSwapchainCreateInfoKHR *ci, const VkAllocationCallbacks *a, VkSwapchainKHR *out) {
    GV_IN("vkCreateSwapchainKHR");
    (void)d; (void)a; if (!gv_up()) return VK_ERROR_INITIALIZATION_FAILED;
    gv_swap *sc = calloc(1, sizeof *sc); if (!sc) return VK_ERROR_OUT_OF_HOST_MEMORY;
    sc->n = ci->minImageCount < 2 ? 2 : ci->minImageCount > GV_NSWAP ? GV_NSWAP : ci->minImageCount;
    sc->w = ci->imageExtent.width; sc->h = ci->imageExtent.height; sc->fmt = ci->imageFormat;
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = V.qf};
    if (R.vkCreateCommandPool(V.dev, &pi, NULL, &sc->pool)) { free(sc); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    VkCommandBuffer init[GV_NSWAP] = {0};
    for (uint32_t i = 0; i < sc->n; i++) {
        if (!(sc->im[i] = swap_img(ci, i))) { sc->n = i; swap_free(sc); return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
        VkImage img = sc->im[i]->img;
        init[i] = record(sc->pool, img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
        sc->acq[i] = record(sc->pool, img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT);
        sc->hand[i] = record(sc->pool, img, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_GENERAL, VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT);
        if (!init[i] || !sc->acq[i] || !sc->hand[i]) { sc->n = i + 1; swap_free(sc); return VK_ERROR_OUT_OF_HOST_MEMORY; }
        pthread_mutex_lock(&g_obj_mu); gv_map_put(&g_swapimg, (uint64_t)(uintptr_t)img, 1); pthread_mutex_unlock(&g_obj_mu);
    }
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = sc->n, .pCommandBuffers = init};
    pthread_mutex_lock(&V.qmu); VkResult r = R.vkQueueSubmit(V.q, 1, &si, VK_NULL_HANDLE); pthread_mutex_unlock(&V.qmu);
    if (r) GRED("swapchain: the images' first transition: %d", r);
    GLOG("swapchain %ux%u format %d, %u images (at least %u asked for), usage %#x, present mode %d, transform %#x", sc->w, sc->h, ci->imageFormat, sc->n, ci->minImageCount,
         ci->imageUsage, ci->presentMode, ci->preTransform);
    *out = (VkSwapchainKHR)(uintptr_t)sc; return VK_SUCCESS;
}
GVB(vkDestroySwapchainKHR, void, VkDevice d, VkSwapchainKHR s, const VkAllocationCallbacks *a) { (void)d; (void)a; if (s) swap_free((gv_swap *)(uintptr_t)s); }
GV(vkGetSwapchainImagesKHR, VkResult, VkDevice d, VkSwapchainKHR s, uint32_t *n, VkImage *out) {
    (void)d; gv_swap *sc = (gv_swap *)(uintptr_t)s;
    if (!out) { *n = sc->n; return VK_SUCCESS; }
    uint32_t k = *n < sc->n ? *n : sc->n; for (uint32_t i = 0; i < k; i++) out[i] = sc->im[i]->img;
    *n = k; return k < sc->n ? VK_INCOMPLETE : VK_SUCCESS;
}
// Ownership and pacing are protected by the same lock as present submission.
static pthread_mutex_t g_pres_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_swap_cv;
static pthread_once_t g_swap_once = PTHREAD_ONCE_INIT;

static void swap_wait_init(void) {
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&g_swap_cv, &attr);
    pthread_condattr_destroy(&attr);
}

// A frame limit above the host's rate, for a game whose profile asks (guest_vk high_rate; DM_VK_GUEST_HIGH_RATE=0/1 overrides, read once): the acquire and the present
// follow the limit (DM_FPS_LIMIT at start, the launcher's in-game panel while the game runs: read at each call), up to 240 fps, where mtl_fps_target() (60) is otherwise
// the most a limit can leave. The present's period then asks the window for that rate (vka_present.c frame_rate) and holds each image for it. The launcher offers rates
// up to the display's fastest mode only. Returns 0 (the host's rate, as before) without the word or with a limit at or below base. A game that counts every frame as a
// fixed step of game time runs faster at a higher rate, so the word is a profile's, never on for every game.
// vka_guest_high_rate: whether the word (or its switch) is on, the one answer for the layer and for host code that follows the game's rate
int vka_guest_high_rate(void) { static int on = -1; if (on < 0) on = VKA_ENV("DM_VK_GUEST_HIGH_RATE", DM_GAME_GVK_HIGH_RATE) != 0; return on; }
static int hr_fps(int base) {
    if (!vka_guest_high_rate()) return 0;
    int nxhost_fps_limit_get(void) __attribute__((weak));
    int lim = nxhost_fps_limit_get ? nxhost_fps_limit_get() : 0, r = lim > base ? (lim > 240 ? 240 : lim) : 0;
    static _Atomic int said = -1;
    if (atomic_exchange(&said, r) != r) GLOG("guest frame rate %d fps (%s; guest_vk high_rate)", r ? r : base, r ? "the frame limit" : "the host's");
    return r;
}

GVB(vkAcquireNextImageKHR, VkResult, VkDevice d, VkSwapchainKHR s, uint64_t timeout, VkSemaphore sem, VkFence f, uint32_t *idx) {
    GV_IN("vkAcquireNextImageKHR");
    (void)d;
    gv_swap *sc = (gv_swap *)(uintptr_t)s;
    int fps = mtl_fps_target();
    int nxhost_fps_limit_get(void) __attribute__((weak));
    if (nxhost_fps_limit_get) {
        int lim = nxhost_fps_limit_get();
        if (lim > 0 && lim < fps) fps = lim;
    }
    { int hr = hr_fps(mtl_fps_target()); if (hr) fps = hr; }
    uint64_t period = 1000000000ull / (uint64_t)(fps > 0 ? fps : 60);
    uint64_t start = now_ns();
    uint64_t deadline = timeout > UINT64_MAX - start ? UINT64_MAX : start + timeout;
    pthread_once(&g_swap_once, swap_wait_init);
    pthread_mutex_lock(&g_pres_mu);
    for (;;) {
        uint64_t now = now_ns(), done, pending = 0;
        if (vka_hung()) { pthread_mutex_unlock(&g_pres_mu); return VK_ERROR_DEVICE_LOST; }
        mtl_present_progress(NULL, &done);
        if (sc->next_acq > now + 2 * period) sc->next_acq = now;
        uint32_t i = sc->n;
        for (uint32_t k = 0; k < sc->n; k++) {
            uint32_t slot = (sc->next + k) % sc->n;
            if (sc->acquired[slot]) continue;
            uint64_t ticket = sc->ticket[slot];
            if (ticket <= done) { i = slot; break; }
            if (!pending || ticket < pending) pending = ticket;
        }
        if (i < sc->n && sc->next_acq <= now && (!timeout || now <= deadline)) {
            VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &sc->acq[i],
                               .signalSemaphoreCount = sem ? 1 : 0, .pSignalSemaphores = &sem};
            pthread_mutex_lock(&V.qmu);
            VkResult r = R.vkQueueSubmit(V.q, 1, &si, f);
            pthread_mutex_unlock(&V.qmu);
            if (r == VK_SUCCESS) {
                sc->acquired[i] = 1;
                sc->next = (i + 1) % sc->n;
                sc->next_acq = sc->next_acq && now - sc->next_acq < period ? sc->next_acq + period : now + period;
                *idx = i;
            }
            pthread_mutex_unlock(&g_pres_mu);
            return r;
        }
        if (!timeout || now >= deadline) {
            pthread_mutex_unlock(&g_pres_mu);
            return timeout ? VK_TIMEOUT : VK_NOT_READY;
        }
        if (i == sc->n && pending) {
            pthread_mutex_unlock(&g_pres_mu);
            mtl_present_wait_until(pending, deadline);
            pthread_mutex_lock(&g_pres_mu);
        } else {
            uint64_t wake = i < sc->n && sc->next_acq < deadline ? sc->next_acq : deadline;
            if (wake == UINT64_MAX) pthread_cond_wait(&g_swap_cv, &g_pres_mu);
            else {
                struct timespec ts = {(time_t)(wake / 1000000000ull), (long)(wake % 1000000000ull)};
                pthread_cond_timedwait(&g_swap_cv, &g_pres_mu, &ts);
            }
        }
    }
}
uint64_t vka_present_guest(vka_img *im, double period_s, const int crop[4], uint64_t fence);   // vka_present.c
static uint64_t g_frames;
GVB(vkQueuePresentKHR, VkResult, VkQueue q, const VkPresentInfoKHR *pi) {
    GV_IN("vkQueuePresentKHR");
    (void)q; dm_gfx_enter();
    int crop[4]; dm_vi_layer_crop(crop);   // the vi layer crop (hle_vi.c): Super Mario Galaxy shows the top-left 1280x720 of its 1920x1080 swapchain in handheld mode
    int hr = hr_fps(mtl_fps_target());
    double period = 1.0 / (hr ? hr : mtl_fps_target());
    VkResult res = VK_SUCCESS;
    pthread_once(&g_swap_once, swap_wait_init);
    pthread_mutex_lock(&g_pres_mu);
    for (uint32_t i = 0; i < pi->swapchainCount; i++) {
        gv_swap *sc = (gv_swap *)(uintptr_t)pi->pSwapchains[i]; uint32_t k = pi->pImageIndices[i];
        if (k >= sc->n || !sc->acquired[k]) {
            if (pi->pResults) pi->pResults[i] = VK_ERROR_OUT_OF_DATE_KHR;
            if (res == VK_SUCCESS) res = VK_ERROR_OUT_OF_DATE_KHR;
            continue;
        }
        uint32_t nw = i ? 0 : pi->waitSemaphoreCount; VkSemaphore ws[8]; uint64_t wv[8] = {0}; VkPipelineStageFlags st[8];
        if (nw > 8) { GRED_ONCE("a present waits for %u semaphores: 8 taken", nw); nw = 8; }
        for (uint32_t j = 0; j < nw; j++) { ws[j] = pi->pWaitSemaphores[j]; st[j] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT; }
        uint64_t fence = vka_fence_next();
        VkResult r = vka_submit(sc->hand[k], fence, nw, ws, wv, st, VK_NULL_HANDLE);
        if (r) { GRED_ONCE("vkQueuePresentKHR: the hand-over's submission: %d", r); vka_host_signal(V.tl, fence); vka_fence_cpu(fence, NULL, 0, NULL); }
        else vka_fence_post(fence, NULL, 0, NULL);
        int fit = crop[2] > 0 && crop[3] > 0 && (uint32_t)(crop[0] + crop[2]) <= sc->w && (uint32_t)(crop[1] + crop[3]) <= sc->h;
        if (r == VK_SUCCESS) {
            sc->ticket[k] = vka_present_guest(sc->im[k], period, fit ? crop : NULL, fence);
            sc->acquired[k] = 0;
            pthread_cond_broadcast(&g_swap_cv);
        }
        if (pi->pResults) pi->pResults[i] = r;
        if (r == VK_ERROR_DEVICE_LOST || (r && res == VK_SUCCESS)) res = r;
    }
    pthread_mutex_unlock(&g_pres_mu);
    dm_gfx_leave();
    uint64_t fr = ++g_frames;
    if (fr <= 3 || fr % 600 == 0) GLOG("frame %llu presented (%llu submissions so far)", (unsigned long long)fr, (unsigned long long)g_nsubmit);
    return res;
}

// ---------- Function lookup ----------
// A name the table here has (a name ending in KHR also without it: extensions promoted to core); otherwise the driver's own entry point for a device function the
// game's real handles can call, logged once by name
static void *gv_lookup(const char *name, int device) {
    (void)device;
    if (!name || strncmp(name, "vk", 2)) return NULL;
    static const hle_ent *sec; static unsigned long sz;
    if (!sec) sec = (const hle_ent *)plat_table("swhle", &sz);
    void *fn = NULL; size_t n = strlen(name);
    for (int pass = 0; pass < 2 && !fn; pass++) {
        size_t len = pass ? n - 3 : n;
        if (pass && (n < 4 || strcmp(name + n - 3, "KHR"))) break;
        for (unsigned long i = 0; sec && i < sz / sizeof *sec && !fn; i++) if (!strncmp(sec[i].name, name, len) && !sec[i].name[len]) fn = sec[i].fn;
    }
    const char *how = fn ? "host" : NULL;
    if (!fn && gv_up()) { fn = (void *)vk.vkGetDeviceProcAddr(V.dev, name); if (!fn) fn = (void *)vk.vkGetInstanceProcAddr(V.inst, name); how = fn ? "the driver's own" : "none (null)"; }
    static const char *seen[512]; static int nseen; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    int known = 0; for (int i = 0; i < nseen; i++) if (!strcmp(seen[i], name)) { known = 1; break; }
    if (!known && nseen < 512) { seen[nseen++] = strdup(name); if (!fn || strcmp(how, "host")) GLOG("lookup %s: %s", name, how ? how : "none (null)"); else OLOG("lookup %s: host", name); }
    pthread_mutex_unlock(&mu);
    return fn;
}
GV(vkGetInstanceProcAddr, PFN_vkVoidFunction, VkInstance i, const char *name) { (void)i; return (PFN_vkVoidFunction)gv_lookup(name, 0); }
GV(vkGetDeviceProcAddr, PFN_vkVoidFunction, VkDevice d, const char *name) { (void)d; return (PFN_vkVoidFunction)gv_lookup(name, 1); }

// The host has a guest Vulkan layer (main.c lets a game that imports Vulkan run)
int dm_guest_vk_available(void) { return 1; }
