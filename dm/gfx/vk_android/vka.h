// Internal interface of the NVN → Vulkan replay (dm/gfx/vk_android): the device (vka_dev.c), placed guest memory and pools (vka_mem.c), textures and descriptor tables (vka_tex.c),
// the command replay (vka_exec.c) and the present (vka_present.c). They stand in for nvn_mtl.m behind the mtl_* interface hle_nvn.c calls (nvn_mtl.h, nvn_obj.h).
// Vulkan comes from the headers in dm/third_party (newer than the NDK's 1.3.275: VK_EXT_map_memory_placed, VK_KHR_present_wait2); every entry point is loaded through vkGetInstanceProcAddr
#pragma once
#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan_core.h>
#include <android/native_window.h>
#include <vulkan/vulkan_android.h>
#include <pthread.h>
#include <stdatomic.h>
#include "../nvn/nvn_obj.h"
#include "../../host/dm.h"
#include "vka_fmtlist.h"
#include "vka_soft.h"

#define VLOG(...) LOG("[vk] " __VA_ARGS__)
#define VRED(...) LOG("[RED] vk: " __VA_ARGS__)
#define VRED_ONCE(...) do { static _Atomic int once_; if (!atomic_exchange(&once_, 1)) VRED(__VA_ARGS__); } while (0)

#define VKA_GLOBAL_FNS(X) X(vkCreateInstance) X(vkEnumerateInstanceExtensionProperties) X(vkEnumerateInstanceLayerProperties) X(vkEnumerateInstanceVersion)
#define VKA_INSTANCE_FNS(X) \
    X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceFeatures2) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceImageFormatProperties) X(vkGetPhysicalDeviceImageFormatProperties2) X(vkGetPhysicalDeviceSparseImageFormatProperties) \
    X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceExternalBufferProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) \
    X(vkCreateAndroidSurfaceKHR) X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR)
#define VKA_DEVICE_FNS(X) \
    X(vkCreateAccelerationStructureKHR) X(vkDestroyAccelerationStructureKHR) X(vkGetAccelerationStructureDeviceAddressKHR) \
    X(vkGetAccelerationStructureBuildSizesKHR) X(vkCmdBuildAccelerationStructuresKHR) X(vkCmdCopyAccelerationStructureKHR) \
    X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkQueueBindSparse) X(vkGetImageSparseMemoryRequirements) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkMapMemory2KHR) X(vkUnmapMemory2KHR) X(vkGetMemoryFdKHR) \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkGetBufferDeviceAddress) \
    X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkGetImageMemoryRequirements2) X(vkGetImageSubresourceLayout2EXT) X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) \
    X(vkCreateSampler) X(vkDestroySampler) \
    X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkResetCommandBuffer) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkWaitSemaphores) X(vkGetSemaphoreCounterValue) X(vkSignalSemaphore) \
    X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkResetFences) X(vkGetFenceStatus) \
    X(vkCreateEvent) X(vkDestroyEvent) X(vkSetEvent) X(vkCmdWaitEvents) X(vkDestroyCommandPool) \
    X(vkCmdPipelineBarrier) X(vkCmdCopyBuffer) X(vkCmdUpdateBuffer) X(vkCmdFillBuffer) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) \
    X(vkCmdCopyImage) X(vkCmdBlitImage) X(vkCmdResolveImage) X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) X(vkCmdClearAttachments) \
    X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCreateRenderPass) X(vkCreateFramebuffer) \
    X(vkCreateDescriptorSetLayout) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) \
    X(vkGetRefreshCycleDurationGOOGLE) X(vkGetPastPresentationTimingGOOGLE) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkDestroyDescriptorSetLayout) X(vkDestroyPipeline) X(vkCreatePipelineCache) X(vkGetPipelineCacheData) \
    X(vkCreateGraphicsPipelines) X(vkCreateComputePipelines) X(vkResetDescriptorPool) X(vkCreateBufferView) X(vkDestroyBufferView) \
    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers2) X(vkCmdBindIndexBuffer) \
    X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdDrawIndirect) X(vkCmdDrawIndexedIndirect) X(vkCmdDispatch) X(vkCmdDispatchIndirect) X(vkCmdDispatchBase) \
    X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdSetCullMode) X(vkCmdSetFrontFace) X(vkCmdSetPrimitiveTopology) \
    X(vkCmdSetDepthTestEnable) X(vkCmdSetDepthWriteEnable) X(vkCmdSetDepthCompareOp) X(vkCmdSetDepthBoundsTestEnable) X(vkCmdSetDepthBounds) X(vkCmdSetStencilTestEnable) X(vkCmdSetStencilOp) \
    X(vkCmdSetStencilCompareMask) X(vkCmdSetStencilWriteMask) X(vkCmdSetStencilReference) X(vkCmdSetDepthBias) X(vkCmdSetDepthBiasEnable) \
    X(vkCmdSetRasterizerDiscardEnable) X(vkCmdSetPrimitiveRestartEnable) X(vkCmdSetBlendConstants) X(vkCmdSetLineWidth) \
    X(vkCmdPushDescriptorSetKHR) X(vkCmdSetVertexInputEXT) X(vkCmdPushConstants) X(vkCmdDrawMeshTasksEXT) X(vkCmdDrawMeshTasksIndirectEXT) \
    X(vkCmdDrawIndirectCount) X(vkCmdDrawIndexedIndirectCount) X(vkCmdBeginQuery) X(vkCmdEndQuery) \
    X(vkCmdBindTransformFeedbackBuffersEXT) X(vkCmdBeginTransformFeedbackEXT) X(vkCmdEndTransformFeedbackEXT) X(vkCmdDrawIndirectByteCountEXT)   // transform feedback (vka_tf.c); NULL without the extension
#define VKA_DECL(f) PFN_##f f;
typedef struct { PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr; VKA_GLOBAL_FNS(VKA_DECL) VKA_INSTANCE_FNS(VKA_DECL) VKA_DEVICE_FNS(VKA_DECL) } vka_fns;
extern vka_fns vk;   // a missing optional entry point is NULL

// ---------- Switches read again while the game runs (vka_ctl.c) ----------
// VKA_ENV("DM_VK_<NAME>", def) is a DM_VK_* switch's value as a number (strtod; unset or empty = def), cached per call site: one relaxed load and a compare while nothing changed.
// A live "env KEY=VALUE" control line (android/TESTING.md "Live control") bumps vka_env_gen at a frame boundary and every call site reads its switch again on its next call.
// Read switches through it, not getenv: a switch that cannot change while running (it sizes a device object, a cache) goes into vka_ctl.c's restart-only table
// A call site can run on two threads at once (the game's and the replay worker's): v is atomic (no torn read), and only one thread at a time refreshes a cache, and only to a
// newer generation (vka_env_slow), so a thread that read the value before a change cannot store it over a newer one while gen says current
typedef struct { _Atomic uint32_t gen; _Atomic double v; } vka_envc;
extern _Atomic uint32_t vka_env_gen;
double vka_env_slow(vka_envc *c, const char *key, double def);
static inline double vka_env_c(vka_envc *c, const char *key, double def) {
    return atomic_load_explicit(&c->gen, memory_order_acquire) == atomic_load_explicit(&vka_env_gen, memory_order_relaxed) ? atomic_load_explicit(&c->v, memory_order_relaxed)
                                                                                                                         : vka_env_slow(c, key, def);
}
#define VKA_ENVF(key, def) ({ static vka_envc c_; vka_env_c(&c_, key, def); })
#define VKA_ENV(key, def) ((int)VKA_ENVF(key, def))
// The reset of the replay's own command buffers (submission parts, upload batches): DM_VK_CB_RELEASE=1 (live, off by default; an experiment) hands their memory back to the
// driver at each reset (VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT), and vka_draw.c then keeps one descriptor pool a submission slot. Without it a command buffer and a
// slot's pools keep the most a submission ever took (an area load's), as Vulkan allows: the A/B for docs/reference/memory.md "Heap blocks and driver maps that grow at each
// area change (Android)", whose owner is not proven
static inline VkCommandBufferResetFlags vka_cb_reset_flags(void) { return VKA_ENV("DM_VK_CB_RELEASE", 0) ? VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT : 0; }
int vka_env_str(const char *key, char *out, size_t n);   // a string switch as live control sees it (1 = set); not cached: for switches read rarely
// Each call site uses a fixed key. Keep the copy on the reader's thread until its next refresh.
// Allow room for the launch-time list of 64 shader keys, including separators.
typedef struct { uint32_t gen; int set; char text[1200]; } vka_str_cache;
static inline const char *vka_string(vka_str_cache *cache, const char *key) {
    uint32_t gen = atomic_load(&vka_env_gen);
    if (gen != cache->gen) {
        cache->set = vka_env_str(key, cache->text, sizeof cache->text);
        cache->gen = gen;
    }
    return cache->set ? cache->text : NULL;
}
#define VKA_ENV_STR(key) ({ static _Thread_local vka_str_cache cache_; vka_string(&cache_, key); })

// A thread that calls the driver's shader compiler (vkCreate*Pipelines: prewarm, the asynchronous and optimizer threads, the replay worker) is started with the stack of a
// process's main thread, VKA_COMPILER_STACK: Android's default for a pthread is about 1 MiB, and a compiler that recurses over a long chain of dependent instructions can
// need more. Qualcomm's compiler (driver v863.1, Adreno 740) overflowed a prewarm thread's 1 MiB stack in notllvm-qgl.so while making Pokémon Pokopia's compute pipelines
// (SIGSEGV on the guard page under the stack, 2026-11-18). The pages are only used as far as the stack grows. A stack the system refuses: the default one, as before
enum { VKA_COMPILER_STACK = 8 << 20 };
static inline int vka_compiler_thread(pthread_t *th, void *(*fn)(void *), void *arg) {
    pthread_attr_t a; int r = -1;
    if (!pthread_attr_init(&a)) {
        if (!pthread_attr_setstacksize(&a, VKA_COMPILER_STACK)) r = pthread_create(th, &a, fn, arg);
        pthread_attr_destroy(&a);
    }
    return r ? pthread_create(th, NULL, fn, arg) : 0;
}
void vka_floor_span(uint64_t frame, uint64_t ns);   // vka_exec.c: a submission of frame ended ns after the frame began (the adaptive floor)
void vka_floor_stats(char *b, size_t n);
void vka_floor_commit(int counted);   // DM_VK_GPU_FLOOR_AUTO=2: a submission counted by vka_floor_tail_add handed to the queue / done
void vka_floor_done(int counted);
void vka_gpu_floor(void);               // mtl_sub_begin: DM_VK_GPU_FLOOR's GPU clock floor on the queue (vka_dev.c)
void vka_ctl_sub(void);                 // mtl_sub_begin: live switches queued since the last frame are applied
void vka_ctl_frame(uint64_t f);         // mtl_set_frame: per-frame counters for "capture" and "stats"
void vka_exec_counts(uint64_t *ops, uint64_t *subs, uint64_t *rec_ns);   // vka_exec.c: clears / copies, submissions, recording time so far

// ---------- Device (vka_dev.c) ----------
typedef struct {
    VkInstance inst; VkPhysicalDevice pd; VkDevice dev; VkQueue q; uint32_t qf;
    VkPhysicalDeviceProperties props; VkPhysicalDeviceMemoryProperties memp;
    int placed, placed_range, unmap_reserve, fd_alias, bda, uab, display_timing, has_android_surface;
    int ray_query, rt_store;
    uint32_t as_scratch_alignment;
    int int64;   // shaderInt64: 64-bit integers in shaders (vka_shader.c lib_words rewrites the modules that use them only for buffer addresses when the device has none)
    int clip_distance;  // shaderClipDistance for the vertex shader of a mesh drawn through compute
    int sampled_nonuniform;  // shaderSampledImageArrayNonUniformIndexing
    uint32_t tb_test; uint8_t tb_skip;   // DM_VK_TBUF_ALIGN; 1 = the device takes no texel buffer view at every multiple of a texel (vka_tbuf.c vka_tbuf_init)
    uint32_t tb_align_u, tb_align_s; uint8_t tb_single_u, tb_single_s;   // Vulkan 1.3 texel buffer offset alignment, uniform / storage (vka_tbuf.c vka_tbuf_view)
    int mem_budget, img_comp;                       // VK_EXT_memory_budget (the texture cache's limit reads the image heap's budget and usage, vka_tex.c, vka_texlimit.h), VK_EXT_image_compression_control
    int cal_ts;                                     // VK_KHR / EXT_calibrated_timestamps: GPU timestamps can be put on the host clock (vka_exec.c DM_VK_TSCAL, vka_gprof.c timeline)
    void *perf_hint;                                // vkQueueSetPerfHintQCOM (VK_QCOM_queue_perf_hint), NULL without it: vka_gpu_floor
    // The draw path's device facts: push descriptors (and how many a set may hold), vertex input dynamic state, robustness2's null descriptors, 8-bit indices,
    // instance-rate divisors, logic operations, dual-source blending, geometry and tessellation stages, depth clamp, fill mode lines, wide lines
    int imageless;   // imagelessFramebuffer (Vulkan 1.2): classic render passes need it (DM_VK_CLASSIC_RP)
    int minmax;      // samplerFilterMinmax (Vulkan 1.2): NVN's min / max sampler reduction (vka_tex.c sampler_of)
    int draw_count;                                 // drawIndirectCount (Vulkan 1.2): an indirect-count multi-draw's count read by the GPU (vka_draw.c vka_mdi_gpu)
    int demote;                                     // shaderDemoteToHelperInvocation (Vulkan 1.3): early discards made demotions (vka_shader.c kill_demote)
    int push_desc, vin_dyn, null_desc, idx8, divisor, logic_op, dual_src, geom, tess, depth_clamp, pexec, fill_lines, depth_bias_clamp, multi_vp, a2c;
    int depth_bounds;   // depthBounds: NVN's depth bounds test (nvnCommandBufferSetDepthBounds, vka_draw.c); without it the bounds are ignored, as before
    int vstores, fstores;   // vertexPipelineStoresAndAtomics, fragmentStoresAndAtomics: texture-use feedback of the pool (vka_tex.c "Texture pool reads") writes from those stages
    // NVN2 task and mesh programs (VK_EXT_mesh_shader: mesh = meshShader, task = taskShader too; DM_VK_MESH=0 leaves it off): their shaders are refused without it (vka_shader.c refusal)
    // and their draws skipped. mesh_inv / task_inv: the largest workgroup (maxMeshWorkGroupInvocations / maxTaskWorkGroupInvocations); mesh_out_v / mesh_out_p: the most vertices /
    // primitives a mesh workgroup may output; task_payload: maxTaskPayloadSize; task_groups / mesh_groups: maxTaskWorkGroupCount[0] / maxMeshWorkGroupCount[0] (a draw's count)
    int mesh, task; uint32_t mesh_inv, task_inv, mesh_out_v, mesh_out_p, task_payload, task_groups, mesh_groups;
    // memu: NVN2 task and mesh draws drawn through compute (vka_memu.c): by default where the device lacks meshShader or taskShader, DM_VK_MESH_EMU=1 on any device, =0
    // never (restart). cs_groups: maxComputeWorkGroupCount[0]
    int memu; uint32_t cs_groups;
    int image_compression_control;                 // VK_EXT_image_compression_control for Turnip mixed-format storage images
    int xfb;                                        // VK_EXT_transform_feedback is on (DM_VK_XFB=0 leaves it off): NVN transform feedback is captured (vka_tf.c)
    int cache_ctl;                                  // pipelineCreationCacheControl (core 1.3): a pipeline may be asked for with FAIL_ON_PIPELINE_COMPILE_REQUIRED (vka_pso.c cs_obtain's cache-only try)
    // DM_VK_VRS=1 (restart) and the device's pipeline fragment shading rate (VK_KHR_fragment_shading_rate): the game's pipelines take the rate as dynamic state and each pass
    // sets it (vka_draw.c vrs_pass); vrs_max: the largest side of a fragment (maxFragmentSize)
    int vrs; uint32_t vrs_max; PFN_vkCmdSetFragmentShadingRateKHR cmd_fsr;
    int vrs_att;                                    // DM_VK_VRS_DIST set at start (any value) with DM_VK_VRS: the attachment rate is on and every game pipeline takes a rate image (vka_draw.c vrsd_*)
    int gpl;                                        // graphics pipeline libraries with fast linking (VK_EXT_graphics_pipeline_library): a pipeline the cache lacks is linked from stage libraries at once, the optimized one made in the background (vka_pso.c)
    uint32_t max_push, max_vin_bindings, subgroup_size, subgroup_min, subgroup_max, subgroup_stages, subgroup_ops;   // subgroup_stages / subgroup_ops: VkShaderStageFlags and VkSubgroupFeatureFlags
    uint32_t subgroup_req_stages;                   // VkShaderStageFlags a pipeline may pin the subgroup size in (requiredSubgroupSizeStages; 0 without subgroupSizeControl)
    // The driver (VkPhysicalDeviceDriverProperties.driverID: VK_DRIVER_ID_QUALCOMM_PROPRIETARY, VK_DRIVER_ID_MESA_TURNIP, ...). A per-driver default keys on this and on
    // feature queries, never on the driver's name; each such default keeps its DM_VK_* switch (android/README.md "Custom GPU drivers")
    int driver_id;
    int bc_native;   // PowerVR: the block formats the driver has itself, the rest are the shim's RGBA images (vka_bc_shim)
    int qcom_old;                                   // Qualcomm's own driver before 512.800 (512.676 on the Adreno 740): per-driver defaults key on it (vka_dev.c DM_VK_VIN_DYN, vka_pso.c DM_VK_PREWARM)
    VkDeviceSize ub_align, sb_align, ub_range, sb_range;
    VkDeviceSize placed_align, max_alloc;
    uint32_t guest_type, local_type, upload_type;   // guest RAM (DEVICE_LOCAL|HOST_VISIBLE|HOST_COHERENT|HOST_CACHED, or the nearest), images, upload arenas
    VkSemaphore tl;                                 // the timeline: value n = submission n has completed
    pthread_mutex_t qmu;                            // the queue is shared by the submit and present threads
    int sparse_bind;                                // sparse binding and 2D residency on the queue, any block shape (vka_tex.c pad_sparse)
    int sparse_res;                                 // sparse residency images can be made (vka_sparse.c): binding on the queue, 2D residency, standard block shape, strict non-resident reads
    uint64_t tl_queued;                             // the highest timeline value a vkQueueSubmit so far signals (under qmu): what a later submission on the queue may wait for
    int tl_host;                                    // the GPU signals no timeline: submissions get fences and the host signals their values (vka_dev.c "Host-signalled timelines")
} vka_dev;
extern vka_dev V;
#ifndef DM_GAME_VRS_PASSES
#define DM_GAME_VRS_PASSES ""   // the game profile's vrs_passes (vka_draw.c vrs_pass): none in a header made before the key
#endif
// Custom GPU drivers (vka_driver.c): DM_VK_DRIVER=<folder with meta.json, or a .so> loads that driver through libadrenotools (restart only); unset, empty or "system" = the
// system libvulkan.so. vka_driver_open returns the libvulkan handle (NULL = use the system one); vka_driver_tag is a file-name-safe name of the custom driver in use, NULL for the system's
void *vka_driver_open(void);
const char *vka_driver_tag(void);
// The system's Vulkan loader, opened when no custom driver is (vka_dev.c, vka_readiness.c): libvulkan.so on Android (the NDK's name); libvulkan.so.1 on Linux,
// the loader's soname, since a desktop distribution has libvulkan.so only with its -dev package
#ifdef NX_LINUX
#define VKA_SYSTEM_LOADER "libvulkan.so.1"
#else
#define VKA_SYSTEM_LOADER "libvulkan.so"
#endif
int vka_init(void);   // 1 = the device is up (idempotent, any thread); 0 = no Vulkan: every op logs and does nothing
#include "vka_fpenv.h"   // only for VKA_PCACHE_GEN / vka_pcache_name (vka_capture.c, vka_driver.c, vka_replay.c); the FPCR switch is ours below
int vka_guest_high_rate(void);   // a Vulkan game's frame limit above 60 is on: guest_vk high_rate, or DM_VK_GUEST_HIGH_RATE (vka_guest.c, read once)
int vka_ok(void);
// The host's FPCR (0) on this thread unless DM_VK_HOST_FPCR=0 (restart; default on for Ocarina of Time and Echoes of Wisdom); returns the FPCR it had, for
// vka_fp_back. The game's threads run with flush-to-zero, and threads made from them inherit it (vka_dev.c)
uint64_t vka_fp_host(const char *who); void vka_fp_back(uint64_t was); int vka_fp_on(void);
uint32_t vka_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid);
VkResult vka_submit(VkCommandBuffer cb, uint64_t signal, uint32_t nwait, const VkSemaphore *wait, const uint64_t *wait_vals, const VkPipelineStageFlags *stages, VkSemaphore bin_signal);
VkResult vka_submit_fence(VkCommandBuffer cb, uint64_t signal, VkFence fence, uint64_t gate);   // (vka_exec.c: an unsignalled commit's own fence; gate: the gate value it waits for, 0 = none)
void vka_submit_drain(void);   // DM_VK_SUBMIT_THREAD: wait until the queued submissions are made (vka_dev.c)
// Gates (vka_dev.c): the GPU waits for an event word the CPU sets (vka_qsched.h "Waits for the CPU"). vka_gate_add: a gate on word w (the NVN predicate mode / value) for the
// submission of fence, returns the gate semaphore value the replay's next submission waits for (0: none made, park instead); park_ns: its time (0: none).
// vka_gate_poll: open the gates that hold now (in order; any thread: nvnEventSignal calls it). vka_gate_cpu_wait: a CPU thread is about to wait for fence: the gates
// before it open (the GPU would wait for that thread). vka_gate_banned: w's gate ran out of time (park it instead). *ev: the gate's host event (VK_NULL_HANDLE: none), set
// when the gate opens; the gated work waits for it with the host's writes in its scope (vka_exec.c vka_rp_gate), destroyed once fence is done
VkSemaphore vka_gate_sem(void);
VkSemaphore vka_gate_wait_sem(uint64_t gate);   // the semaphore a part gated by gate waits for (vka_dev.c; DM_VK_GATE_INSTREAM: none)
extern _Atomic uint64_t vka_gate_evrec[64];   // vka_exec.c vka_rp_gate: gates whose part begins with their event wait (DM_VK_GATE_INSTREAM)
uint64_t vka_gate_add(volatile uint32_t *w, uint32_t mode, uint32_t value, uint64_t fence, uint64_t park_ns, VkEvent *ev);
void vka_gate_poll(void);
void vka_gate_cpu_wait(uint64_t fence);
int vka_gate_banned(const volatile uint32_t *w);
void vka_gate_host_stall(int on);   // 1 / 0 around the host's own long work on the present path (the game's thread waits behind it): the gates' time stands still
void vka_gate_stats(uint64_t *n_word, uint64_t *n_cpu, uint64_t *n_time, uint64_t *wait_ns);   // cumulative: opened by their word, by a CPU wait, by their time; time armed
int vka_gate_pending(void); int vka_gate_drain_until(uint64_t deadline_ns);   // gates not yet opened; wait until none is, or now_ns() reaches the deadline (the present on a driver that holds submissions back behind a gate: vka_dev.c)
void vka_signal_failed(uint64_t signal);   // a failed submission's timeline value could not be signalled in queue order: declared a hang (upstream d00ccdb92)
void vka_device_lost(const char *what);   // a call returned VK_ERROR_DEVICE_LOST: the GPU hang is declared now (vka_dev.c)
VkResult vka_host_signal(VkSemaphore s, uint64_t v);   // the host's own signal of a timeline value (a failed submission's), in step with host-signalled timelines (vka_dev.c)

// The fence ledger: fence n is "done" once the GPU passed it and its CPU-side effects (events, counters) have run
uint64_t vka_fence_next(void);                      // reserve the next fence value (submit thread)
uint64_t vka_exec_frame(void);   // replay thread only, frame of the submission being recorded
uint64_t vka_exec_cur_fence(void);   // replay thread only, the submission being recorded
uint64_t vka_fence_last(void);                      // the last fence reserved (its submission may still be recording on another thread)
uint64_t vka_rec_fence(void);                       // the fence of the submission being recorded (the worker reserves fences ahead: vka_fence_last() + 1 can be a later one)
uint64_t vka_fence_use(void); void vka_fence_inline(int recording);   // vka_fence_last, plus the submission this thread records inline (DM_VK_WORKER=0): what a resource used now must outlive
uint64_t vka_fence_queued(void);                    // the last fence handed to the queue: the most a submission (the present's) may wait for without a wait-before-signal on its own queue
// The replay (vka_exec.c), entered by the replay worker (vka_worker.c) or inline by the mtl_* calls of the submitting thread
void vka_rp_sub_begin(void);
void vka_rp_sub_xqueue(uint64_t serial);
uint32_t vka_rp_sub_draws(void);
void vka_rp_sub_cont(int on);   // the next vka_rp_sub_begin goes on with a submission cut at a GPU wait (vka_worker.c): its texture work was done at its first part
void vka_rp_exec(const uint8_t *handle, uint64_t fence);   // fence: the submission's, reserved before it (0 = taken at its commit)
uint64_t vka_rp_sub_commit(uint64_t reserved);
void vka_rp_queue_activate(uint64_t serial);
void vka_rp_queue_forget(uint64_t serial);
void vka_rp_prog_forget(const prog_t *p);   // a finalized program leaves every queue's bindings (replay thread)
void vka_rp_set_queue_origin(int on);
int vka_worker_on(void);                              // DM_VK_WORKER (default 1): submissions are replayed on the replay worker thread
uint64_t vka_present_reserve(void);
uint64_t vka_present_fill(uint64_t tk, const tex_t *t, double period_s, const int crop[4], int origin_ll, uint64_t frame);   // frame: vka_frame() when the game presented
int vka_is_window_tex(uint64_t serial);               // 1 = NVN window / swapchain texture (vka_present.c)
uint64_t vka_hang_ns(void);                         // how long a fence may make no progress before it is a hang (DM_VK_HANG_S, default 6 s)
int vka_hung(void);
void vka_ind_check(void); int vka_ind_split(void);   // DM_VK_IND_PEEK=4 (vka_draw.c): a part's indirect arguments checked as the GPU will read them; passes in parts of their own
int vka_cap_dry(void);   // a dry capture is under way (vka_capture.c DM_NVN_CAPTURE_DRY): nothing more of the game's goes to the GPU
int vka_queue_idle(void);                          // vkQueueWaitIdle bounded by the hang time (0 = not idle: hung or timed out)                                 // 1 = a GPU hang was declared (vka_dev.c): nothing more is submitted, waits return at once
void vka_fence_post(uint64_t fence, void *ops, int n, void (*run)(void *ops, int n));   // effects run by the completion thread when fence completes
uint64_t vka_done(void);
void vka_fence_cpu(uint64_t fence, void *ops, int n, void (*run)(void *ops, int n));   // no GPU behind it (no device, a failed submit): the effects run now and fence is done
int vka_wait_done(uint64_t fence, uint64_t timeout_ns);
uint64_t vka_rp_fence(void);                        // vka_exec.c: the fence of the submission being recorded (the recording thread)
extern _Atomic uint64_t vka_recording_fence;   // the submission the replay records now, 0 none (vka_dev.c wait_done)
int vka_wait_sync(uint64_t fence, uint64_t timeout_ns);   // vka_dev.c: the game's nvnSyncWait (mtl_wait): a gate at its fence is not opened for it
int vka_worker_cpu_wait(uint64_t fence, int own);    // vka_worker.c: a CPU thread is about to block on fence (parked queues and gates that hold it back go on once the worker is stuck)
void vka_worker_cpu_wait_end(int was);      // ... and is no longer blocked (was: what vka_worker_cpu_wait returned)
uint64_t vka_worker_cpu_blocked(void);       // the highest fence CPU threads block on now (0: none)
uint64_t vka_worker_cpu_blocked_gate(void);  // the same for the gates: the game's own sync waits count one fence back
void vka_present_settle(void);              // vka_present.c: the presents filled so far handed to the queue before the replay makes a gate
int vka_worker_wait_recorded(uint64_t fence);   // waits until vk-replay has finished recording fence (not for the GPU); bounded by vka_hang_ns()
// The GPU-wait trace (vka_worker.c, DM_VK_QS_TRACE): the last events of the queue scheduler and the submissions, printed when a GPU hang is declared
enum { QT_SUB = 1, QT_PARK, QT_PASS, QT_RELEASE, QT_GATE, QT_FORCE, QT_SIGNAL, QT_COMMIT, QT_PART, QT_LAND, QT_PRESENT, QT_CPU_WAIT, QT_SUBMIT_ERR, QT_SLOT, QT_GATE_OPEN, QT_GATE_SUB };
void vka_tex_slot_counts(uint64_t *writes, uint64_t *changes);   // vka_tex.c: pool table slot writes, and of them changes of a slot's view
void vka_qtrace(int kind, uint64_t q, uint64_t fence, uint64_t x, uint32_t a, uint32_t b, uint32_t c, uint32_t d, const volatile void *w);
int vka_qtrace_on(void);
void vka_qtrace_dump(int hang);   // hang: from the hang report; 0: asked for (DM_VK_QS_TRACE_DUMP)
// GPU breadcrumbs (vka_exec.c, DM_VK_CRUMBS): the GPU writes a number into host memory at each point; after a lost device the last number written says how far it got
#include "vka_crumbs.h"   // CR_*, CRP_*
void vka_crumb(VkCommandBuffer cb, int kind, uint64_t key);
void vka_crumb_present_ctx(uint64_t ticket, uint64_t frame, uint64_t fence);   // the present thread: the present about to be recorded (its ticket, the game's frame, its picture's submission)
void vka_crumb_present(VkCommandBuffer cb, int pos, const char *stage);   // DM_VK_CRUMBS>=1: a crumb in the present's own lane (CRP_START, CRP_STAGE, CRP_END); outside a render pass
int vka_crumbs_level(void);
void vka_after(uint64_t fence, void (*fn)(void *), void *arg);   // deferred destruction: fn(arg) once fence is done
void vka_retire(uint64_t fence, void (*fn)(void *), void *arg);   // the same for a dead graphics object, whose free may run on a thread of its own (vka_reap.h)

// Host-visible scratch memory for one submission (uploads, deswizzled texels, readbacks); valid until the submission's fence
typedef struct { VkBuffer buf; uint8_t *ptr; VkDeviceSize off; uint64_t gen; } vka_span;   // gen: the use of its scratch block (vka_scratch_hold), 0 outside vka_scratch
int vka_scratch(VkDeviceSize n, VkDeviceSize align, vka_span *out);
int vka_scratch_hold(const vka_span *s);           // a span of an earlier submission used again: 1 = its block still holds it and now retires with the submission being recorded
typedef struct {
    uint64_t program, scene[32], tex[256], samp[128], img[8];
    uint64_t uniform[16][2], storage[16][2];
} vka_rt_state;
int vka_rt_missing_vertices(uint64_t address, unsigned count);
void vka_rt_retire(uint64_t fence);
void vka_rt_report(uint32_t *words, uint64_t tag);
void vka_scratch_retire(uint64_t fence);            // everything handed out since the last call belongs to fence
// Upload batches (vka_dev.c): a new image's first content recorded into a command buffer of its own, whose staging retires on its own completion. Replay thread only.
// vka_up_begin: the open batch (begun when none; NULL = none, record into the submission), and vka_scratch on this thread takes the batch's staging until vka_up_end.
// vka_up_point: in an upload's loop, cb itself, or, when cb is the batch and its staging has passed the batch budget, the batch sent and the next one (NULL: none could
// be begun, the upload stops). vka_up_cur: after such a loop, the open batch when cb was a batch. vka_up_flush: the open batch to the queue (before every part or
// submission the replay hands to the queue)
extern _Thread_local int vka_scr_up;
int vka_up_on(void);
VkCommandBuffer vka_up_begin(void);
void vka_up_end(void);
VkCommandBuffer vka_up_point(VkCommandBuffer cb);
VkCommandBuffer vka_up_cur(VkCommandBuffer cb);
void vka_up_flush(void);
void vka_up_throttle(void);                         // waits while more than DM_VK_UPLOAD_INFLIGHT_MB of batch staging is in flight (no lock held)
void vka_up_stats(uint64_t *batches, uint64_t *waits, double *wait_ms);
// DM_VK_ASYNC_BC (vka_dev.c "Async BC6H/BC7 first uploads"): vka_abc_begin = the open async batch (NULL: none, upload as before), its scratch on this thread until
// vka_abc_end; vka_abc_add names an image it fills; vka_abc_pump ends it and queues the decoded ones (all with force). All under vka_tex.c's table lock
extern _Atomic int vka_abc_live;
int vka_abc_on(void);
VkCommandBuffer vka_abc_begin(void);
void vka_abc_end(void);
void vka_abc_add(void *im);
int vka_abc_pump(int force, void (*done)(void **ims, int n, int forced));
void vka_tex_abc_frame(void);   // vka_tex.c: at every frame start (mtl_set_frame)
VkCommandBuffer vka_rp_cb(void);                    // the replay's command buffer being recorded (vka_exec.c; NULL: none)
// One "memory" line each time the replay's own memory (placed pools, images, scratch) has taken DM_VK_MEMLOG MiB more (allocations counted, frees not) (default 512, 0: none) since the last one: where the memory
// went in a game that the system stops before its first frame (Mario Kart World 1.8.0 on a 16 GB phone). Values read without the owners' locks (a log line, called under them)
void vka_mem_grew(uint64_t bytes);
uint64_t vka_scratch_bytes(uint32_t *blocks);
uint64_t vka_mem_placed_nolock(void);
uint64_t vka_tex_mem_nolock(int *n);

// Sparse residency images (vka_sparse.c): memory only behind the 64 KB tiles a sparse pool's texture has mapped
typedef struct vks_img vks_img;
int vks_on(void);                                   // the device can (V.sparse_res) and DM_VK_SPARSE_RES is not 0
int vks_va_take(uint64_t bytes);                    // sparse address space for an image of that virtual size: 1 = taken
void vks_va_give(uint64_t bytes);
uint64_t vks_va_free(void);                         // sparse address space free now (a texture left at a coarser level tries a finer one once more is free than when it failed)
vks_img *vks_new(VkImage img, uint32_t type, uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, uint32_t tw, uint32_t th, uint32_t tiled);   // NULL: make it dense
int vks_tile(vks_img *s, uint32_t lv, uint32_t ly, uint32_t tx, uint32_t ty, int want);   // bind / unbind one tile of image level lv: 1 = bound now
int vks_tile_bound(vks_img *s, uint32_t lv, uint32_t ly, uint32_t tx, uint32_t ty);
uint32_t vks_tiled(const vks_img *s);               // image levels bound tile by tile (the later ones are bound whole)
uint64_t vks_img_bytes(vks_img *s);
void vks_free(vks_img *s);                          // img_destroy, before vkDestroyImage
void vks_queue_locked(uint32_t *nw, VkSemaphore *ws, uint64_t *wv, VkPipelineStageFlags *wst);   // before a vkQueueSubmit of the replay or an upload batch, under V.qmu
void vks_stats(char *b, size_t n);
uint64_t vks_bytes_nolock(void);

// ---------- Guest memory (vka_mem.c) ----------
// Guest RAM is anonymous memory; each NVN memory pool becomes placed Vulkan memory at its own address when it is made (mtl_pool_add) and anonymous again when it goes (mtl_pool_del):
// the CPU and GPU see the same bytes. A placed range is a segment with one VkBuffer over it
int vka_addr(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off, VkDeviceAddress *bda);   // 1 = [addr, addr + len) lies in one placed segment
int vka_mem_release(uintptr_t lo, uintptr_t hi);    // the host gives [lo, hi) back: segments there are given back first; 0 = the host releases the range itself
uint64_t vka_addr_run(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off);   // bytes from addr (at most len) in the segment that holds addr, 0 = none
uint64_t vka_addr_run_need(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off, const char *why);   // GPU run including sparse mappings and lazy placement (mtl_pool_need)
// GPU-only lookups also resolve NVN virtual pools; their virtual addresses are still inaccessible to the CPU.
uint64_t vka_gpu_addr_run(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off);
int vka_gpu_addr(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off);
extern _Atomic uint32_t vka_seg_gen;   // vka_mem.c: bumped when a segment's buffer is destroyed (views over segment buffers are made again)
void vka_mem_join_due(void);   // the replay thread at a submission's start: joins the parts of pools placed by parts that a range given to the GPU lies across (vka_mem.c)
int vka_pool_bda(uint64_t addr, VkDeviceAddress *bda);   // the device address of a pool byte (the table the binding side reads)
void *vka_mem_mapped(size_t n);   // no placed maps: a mapped allocation as a segment where the driver maps it (the selftest on an emulator)
int vka_mem_chunks(uint64_t *lo, uint64_t *hi, uint64_t *bda, int max);   // the placed segments by address (guest range and device address); the count
uint64_t vka_mem_sink(void);   // raw global memory's sink for accesses in no pool (entry 0 of its table); 0 if none
uint64_t vka_mem_placed_bytes(uint64_t *peak);     // bytes of placed Vulkan memory now (and the peak)

// ---------- Textures (vka_tex.c) ----------
typedef struct {
    VkFormat vk;           // the image's own format (8-bit sRGB formats are stored as their UNORM twin: the present and copies move raw bytes, views add the sRGB decode)
    VkFormat view;         // the format views and clears use
    uint8_t kind;          // 0 float / unorm / snorm, 1 uint, 2 sint, 3 depth, 4 stencil, 5 depth-stencil
    uint8_t srgb;          // stored as UNORM, cleared with an sRGB-encoded colour
    uint8_t bpb, bw, bh;
    uint8_t rb;            // red and blue exchanged against the game's layout (vka_rb.h): sampled views and clear colours exchange them back
} vka_fmt;
int vka_fmt_of(int nvn_format, vka_fmt *f);         // 0 = no Vulkan format (logged once per format)
// An image's memory (vka_imgmem.c): space in a shared block (blk, at off, units of 256 bytes) or a dedicated allocation (blk NULL, off 0); size = its memory requirements' size
// Zero-shared memory is freed with its last image.
enum { VKA_ZSHARE_OPTIMAL = 1, VKA_ZSHARE_LINEAR };
typedef struct { VkDeviceMemory dm; uint64_t off, size; void *blk; uint32_t units; int z; } vka_imem;
VkResult vka_imem_bind(VkImage img, uint32_t type, const VkMemoryRequirements *mr, vka_imem *m);   // allocated and bound, or the error with nothing allocated
VkResult vka_imem_bind_zero(VkImage img, uint32_t type, const VkMemoryRequirements *mr, const void *key, uint32_t klen, vka_imem *m, int *fresh);   // bound to the zeroed allocation of its key (vka_zshare.h)
VkResult vka_imem_bind_linear_zero(VkImage img, vka_imem *m, uint64_t *fresh_bytes);
uint64_t vka_imem_zbytes(void); uint64_t vka_imem_zbytes_nolock(void);   // bytes of the zero-shared allocations
void vka_imem_zowned(void);   // a zero-shared image got memory of its own (vka_tex.c img_own): counted for the stats line
void vka_imem_free(vka_imem *m);   // after vkDestroyImage, once the GPU is done with the image
void vka_imem_stats(char *b, size_t n);
uint64_t vka_imem_allocations(void);   // VkDeviceMemory objects the images hold (blocks + dedicated)
typedef struct vka_img {
    uint64_t serial; const uint8_t *mem; nvn_texdesc d; nvn_texlayout L;
    VkImage img; vka_imem m; vka_fmt f; VkImageUsageFlags usage; VkImageAspectFlags aspect;
    uint32_t w, h, depth, layers, levels, samples; uint64_t bytes;
    VkImageCreateFlags cflags; uint32_t nvf; VkFormat vf[6];   // as created: flags and the view format list (none: nvf 0), for imageless framebuffers (DM_VK_CLASSIC_RP)
    int refs, inited, gpu_owned, cpu_dirty;
    int abc;                 // DM_VK_ASYNC_BC: grey until its async batch goes to the queue (vka_dev.c "Async BC6H/BC7 first uploads")
    uint32_t gpu_lv;         // the levels the GPU wrote, bit i image level i (vka_img_written_lv; 0 = not known, as all): the others follow the CPU's writes (vka_wbfollow.h wbf_cpu_levels)
    int is_video;
    int pool_read;           // made for a read through the texture pool (write_tex PFB_WANT): the prune keeps it DM_VK_POOL_KEEP frames past its last read
    uint64_t vchk; uint32_t vstride; int vin;   // vka_tex_prepare: whether its storage lies in a video pool (stride vstride), as of the pools' generation vchk
    uint64_t last_frame;
    uint64_t wr_frame, wr_prev;   // the frame of its last GPU write, and the frame of the write before that frame (vka_img_written): vka_draw.c pass_redrawn
    uint32_t wr_n;                // GPU writes counted (vka_img_written)
    uint32_t tm_wn, tm_lv, tm_l0, tm_nl;   // DM_VK_TILE_MEM: the game discarded level tm_lv, layers tm_l0 + tm_nl while wr_n was tm_wn - 1 (0: none; vka_draw.c "Tile memory")
    uint64_t pool_frame;     // the last prune that found a live texture pool slot naming it (vka_tex_prune_locked): shaders may read it through the pool, so it is in use
    uint64_t last_fence;
    int no_storage;          // remaking it with storage use was refused (img_storage_upgrade): not tried again
    int holds;               // references taken from outside the recording thread (vka_tex_acquire / vka_tex_ref: the present, frame generation, capture), which read img unlocked: the image is not remade while held (img_storage_upgrade)
    // Content from guest storage (vka_tex.c storage_mode): track = re-uploaded when the CPU writes its pages (write-protected after each upload, nvn_dirty.c),
    // stamp = the dirty-page generation taken before the last upload, span = the tracked pool range that holds the storage
    int track, wb_pending; uint64_t stamp; const void *span;
    int wb_gob;              // the queued copy-back is a block-linear one of one GOB (decided when it was queued, img_wb_kind: vka_tex_writeback copies it so even if DM_VK_TILED_WB changed since)
    uint64_t wb_fence;       // the fence of the submission that holds the last copy of its GPU content back into its storage (vka_tex_writeback; 0: none): vka_wbfollow.h
    int wbf_waiting;         // the prepare's last scan found it waiting for that copy-back; a scan that only runs for waiting images visits just these (wbf_visit)
    uint32_t tiled_wb_levels;   // render-written mips pending block-linear write-back (vka_tex.c tiled_wb_record, DM_VK_TILED_WB)
    int wt;                  // the game writes it through WriteTexels (vka_tex.c mtl_tex_write_region): never tracked again
    uint64_t edge_h[2]; int edged;
    uint64_t hash;           // DM_VK_NANSCAN: a hash of the storage at the last upload (vka_tex_id_check)
    uint64_t gw_seen; int from_mem; uint64_t head, up_fence; uint8_t *snap;   // head, up_fence: DM_VK_NANSCAN's storage watch   // the newest GPU write into guest memory its last upload included (vka_tex.c gw_t); content from guest storage (ST_TRACK / ST_FILL)
    // In a sparse virtual pool (hle_nvn.c nvn_sparse_*): the storage is read through the pool's 4 KB page table, never at mem (unmapped pages there are inaccessible);
    // vtrack = re-uploaded when a mapping in its range or a physical page behind it changes, vgen = the page table's generation at the last upload
    const void *vpool; int vtrack; uint64_t vgen;
    int vbind;               // a GPU-written sparse texture's residency image (vka_tex.c sparse_gpu): its tiles follow the mappings (sparse_bind), nothing uploaded
    // base: the texture's finer levels left out of the image (vka_tex.c sparse_base): image level 0 is the texture's level base, made only of the levels where pages are mapped.
    // Texture levels in views, render targets and copies go through vka_img_lv
    // vmin: the texture level its sampled views start at (vka_tex.c sparse_base: the finest level from which every level is wholly mapped)
    uint32_t base, vmin;
    // A level child (vka_tex.c level_child): a texture whose storage is levels lvk.. of par's (nvn_tex_level_of), seen through par's image: its VkImage, geometry and levels are
    // par's, its texture level j is the image's level j + lvk (vka_img_lv, view_of), and it has no memory or upload of its own. nkids: a parent's live children (it is kept and not remade)
    struct vka_img *par; uint32_t lvk, nkids;
    // A sparse residency image (vka_sparse.c): memory only behind its mapped 64 KB tiles (rs_tw x rs_th texels), va bytes of the sparse address space; bfloor: the finest level it
    // may start at (levels left out to fit the address space, vka_tex.c img_create), a hint kept while vks_va_free() is less than bneed (the address space the next finer start asked for when it did not fit)
    struct vks_img *rs; uint32_t rs_tw, rs_th, bfloor; uint64_t va, bneed;
    void *views;             // the image views made of it (vka_view)
    vkfl fl;                 // its format list (vka_fmtlist.h, vka_tex.c img_create): the formats its views may take besides its own; taken whole when the image is remade in place
    uint8_t mode;            // its content at first use (vka_tex.c ST_ZERO / ST_FILL / ST_TRACK)
    uint8_t fragdepth;       // a depth image a pass writing only FragDepth wrote on an older Qualcomm driver (vka_draw.c depth_color): EQUAL draws write it too
    uint8_t pool_fit;        // its memory requirements fit its storage in the pool (vka_tex_alias_stats): type, size and alignment
    // pool: the texture's pool at the image's creation, pgen its Initialize serial then (hle_nvn.c nvn_pool_live; 0: none or not live); pfin: nvn_pool_fin at the last check;
    // pdead: that pool was finalized since (vka_tex.c img_pool_dead): its storage is not read again
    const void *pool; uint64_t pgen, pfin; int pdead;
    int superseded;   // a GPU-written image covered by a later full clear (DM_VK_IMG_SUPERSEDE, vka_tex.c): evictable as if uploadable
    uint8_t dcap;            // a sparse texture's dense image whose finer levels DM_VK_SPARSE_DENSE_MB left out (vka_tex.c dense_floor)
    VkDeviceMemory pad_mem;  // pad_sparse: the memory behind the tiles inside its extent (its own; freed with it)
    struct vka_img *zold;    // the zero-shared image it left while a holder had it (vka_tex.c img_own): destroyed once holds drop to 0
    // Large images (DM_VK_BIGIMG_MB, vka_tex.c "Large images"): draws that bound it for sampling, other textures found over its storage (the first serials)
    uint32_t nsamp, novl; uint64_t ovl[4];
    // A soft texture's image (vka_soft.h, profile tex_soft): base 1, its finest level left out; soft_saved: the storage bytes that level takes (the stats' soft line)
    uint8_t soft; uint64_t soft_saved;
    // The texture cache's own bookkeeping (vka_tex.c "Live images"): its place in the live list + 1 (0: not in it), the next live image in its storage address's chain,
    // and the video pool registrations count (dm_codec_video_epoch) at which it was last checked for lying in a video pool
    int live_ix; struct vka_img *mnext; uint64_t vep;
    uint8_t in_pool, sampled_read, dc_frames;
    uint8_t pool_named;      // a sampled pool slot was written with a view of it: parts in flight may read it through the pool until that slot is written again (zomb_keep_locked)
    uint64_t first_fence;    // the fence of the part that holds its first content (img_first_use; 0: none yet): slot_late_locked
    uint64_t dc_seen_frame;
    uint64_t dc_frame_cur, dc_pfb_read_until;
    uint64_t dc_cur_req_d, dc_cur_req_s, dc_prev_req_d, dc_prev_req_s, dc_prev2_req_d, dc_prev2_req_s;
    uint64_t dc_cur_req_c, dc_prev_req_c, dc_prev2_req_c;
    uint64_t dc_cur_disc_d, dc_cur_disc_s, dc_cur_disc_c;
    uint32_t dc_cur_writes, dc_prev_writes, dc_prev2_writes;
    uint8_t dc_cur_tail_disc, dc_cooldown;
    uint32_t smap_n;   // its entries in the serial map (vka_smap.h: vksm_del_im stops after them), under g_tmu
} vka_img;
// Texture level lv as a level of im (a sparse or soft texture's image starts at level im->base): 0 when the image does not hold it
static inline int vka_img_lv(const vka_img *im, uint32_t *lv) { if (!vksoft_lv(im->base, im->levels - im->lvk, lv)) return 0; *lv += im->lvk; return 1; }   // (a level child's: + lvk)
// The layers a render target view of level lv can name: a 3D texture's slices at that level (drawn into through 2D / 2D-array views, VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT), else the array layers
// BC6H / BC7 on Imagination's driver exist only through the pvrplaced shim, as RGBA images (bcdec/pvrplaced): only vkCmdCopyBufferToImage into them is decoded there. A block
// copy through a buffer (vkCmdCopyImageToBuffer) reads RGBA texels (4x / 8x a block's bytes) into block-sized scratch, and the shim decodes that buffer on the CPU at submit, before the GPU wrote it
static inline int vka_bc_shim(const vka_img *im) {   // V.bc_native: what the driver itself has (the shim says so, PVRPLACED_BC_NATIVE: bit 0 BC7, bit 1 BC6H)
    VkFormat f = im->f.vk;
    int bit = f == VK_FORMAT_BC6H_UFLOAT_BLOCK || f == VK_FORMAT_BC6H_SFLOAT_BLOCK ? 2 : f == VK_FORMAT_BC7_UNORM_BLOCK || f == VK_FORMAT_BC7_SRGB_BLOCK ? 1 : 0;
    return bit && V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY && !(V.bc_native & bit);
}
// The speed defaults measured on the Pixel 10 (PowerVR D-Series DXT-48-1536) hold on that GPU only; another PowerVR takes the general ones. Defaults that work around
// the PowerVR driver keep to its driver ID
#define VKA_PVR_DXT48 0x71061212u
static inline int vka_pvr_tuned(void) { return V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY && V.props.deviceID == VKA_PVR_DXT48; }
static inline uint32_t vka_img_slices(const vka_img *im, uint32_t lv) { return im->d.target == NVN_TEXTURE_TARGET_3D ? (im->depth >> lv ? im->depth >> lv : 1) : im->layers; }
vka_img *vka_tex_get(const tex_t *t, VkCommandBuffer cb);   // the texture's image, made (and filled from guest memory, or cleared) on first use in cb; NULL = no image
uint64_t vka_tex_mem(int *n, uint64_t *gpu_written);   // bytes of image memory now: n images, of which gpu_written bytes the GPU wrote (the rest copies pool storage)
void vka_tex_alias_stats(char *b, size_t n);        // image bytes by content (cleared, filled once, tracked) and how many of them could live on their pool storage
void vka_tex_cache_stats(char *b, size_t n);        // the texture cache's limit, images, working set, MemAvailable, PSI and reserve, and the images it made and evicted (vka_texlimit.h)
vka_img *vka_tex_acquire_live(const vka_img *im, uint64_t serial);   // as vka_tex_acquire, for an image seen earlier by pointer: NULL unless it is still live with that serial
vka_img *vka_tex_acquire(uint64_t serial);          // a reference that keeps the image alive (the present thread), dropped with vka_tex_drop
void vka_tex_drop(vka_img *im);
int vka_tex_live_refs(vka_img **out, int max);       // references to every live image (the replayer's --dump-gpu), each dropped with vka_tex_drop
vka_img *vka_tex_ref(vka_img *im);                  // one more reference to im (dropped with vka_tex_drop)
void vka_tex_drop_pool(const void *pool);            // drop all images belonging to a finalized memory pool
// The GPU writes im (render target, clear, copy destination, storage image): its content is the GPU's from now on (no re-upload from storage), and a linear texture's level 0
// is copied back into its storage when the submission ends (vka_tex_writeback), where the CPU reads it as it would on the Switch
void vka_img_written_at(vka_img *im, int color_level, const char *file, int line);
int vka_pso_release_unused(int max);   // vka_pso.c: unused prewarmed graphics pipelines destroyed under memory pressure (DM_VK_PIPE_RELEASE); the number
extern int vka_pso_redrawn;   // the open pass's targets were all drawn in the two frames before (vka_draw.c pass_redrawn): its draws may be skipped for a pipeline made in the background (vka_pso.c)
#define vka_img_written(im) vka_img_written_at(im, -1, __FILE_NAME__, __LINE__)   // (the site is logged for a large image's first write, DM_VK_BIGIMG_MB)
#define vka_img_color_written(im, lv) vka_img_written_at(im, (int)(lv), __FILE_NAME__, __LINE__)   // a colour attachment's level (DM_VK_TILED_WB)
void vka_img_written_lv_at(vka_img *im, uint32_t lv, int color_level, const char *file, int line);
#define vka_img_written_lv(im, lv) vka_img_written_lv_at(im, lv, -1, __FILE_NAME__, __LINE__)   // the GPU wrote only those image levels (a copy into one)
// Before a write is recorded into im (an attachment, a clear, a copy destination, a storage image): a zero-shared image gets memory of its own, cleared (vka_tex.c img_own).
// Call it before taking a view of im for the write. Any thread that records (takes the table lock); no render pass may be open in cb unless upload batches are on
int vka_tex_own(vka_img *im, VkCommandBuffer cb);  // 0 if allocating private writable backing failed
void vka_lrz_touch(VkCommandBuffer cb, vka_img *cur, int loads);   // Adreno LRZ across depth buffers, before a pass with depth image cur (vka_tex.c, DM_VK_LRZ_TOUCH; no pass open in cb)
// Before a copy out of im, or into its texture level dst_level (-1: a copy out of it): a soft texture (vka_soft.h) the game copies from, or into at its finest level, is made
// whole again from its storage and stays whole (vka_tex.c soft_harden). Any thread that records; no render pass may be open in cb unless upload batches are on
void vka_tex_soft_copy(vka_img *im, int dst_level, VkCommandBuffer cb);
void vka_tex_soft_stats(char *b, size_t n);          // soft textures now: how many, the storage bytes their finest levels take, and how many went whole
void vka_tex_big_stats(char *b, size_t n);           // the largest images the GPU has not written, with what sampled them and what lies over their storage (DM_VK_BIGIMG_MB)
void vka_tex_kind_log(void);                          // log lines: the live images by content and by why the cache keeps them, and the largest (the ctl stats)
int vka_rp_is_open(void);                            // a render pass is open in the replay's command buffer (vka_draw.c)
int vka_tex_writeback(VkCommandBuffer cb);   // mtl_sub_commit, after the last pass; 1: it recorded a copy-back
void vka_sync_diag_wb(uint64_t bytes);        // vka_exec.c: DM_VK_SYNC_DIAG=1 writeback counter
// Texture pool reads (vka_tex.c, DM_VK_POOL_FB): the texture IDs shaders read through the pool, reported by the GPU, so their images are made and kept while read
// The bitmap, a storage buffer of 2^20 bits, in a set of its own after the pool's: on Qualcomm's driver a storage buffer in the pool's set, after its 2^20 sampled images,
// is never written (docs/reference/rendering.md "Texture pool reads report nothing on Qualcomm's driver")
#define VKA_POOL_FB_SET 2
#define VKA_POOL_FB_BINDING 0
VkDescriptorSetLayout vka_pfb_layout(void);   // the bitmap's set layout (set VKA_POOL_FB_SET of every pipeline layout), VK_NULL_HANDLE when pool reads are not reported
#define VKA_PFB_CNT_WORD (1u << 15)        // DM_VK_TERRAIN_SKIP=2: the ground shader's counters, 32 x 9 words after the bitmap (vka_spv_sample_reuse), never cleared
VkDescriptorSet vka_pfb_set(void);            // the bitmap's set, bound with the pool's set (vka_draw.c sets_push)
void vka_tex_load_views(void);                // before replay threads start
unsigned vka_tex_pfb_flags(void);              // 0: off; else the VKA_PFB_* flags of vka_spv_pool_fb for every module made (vka_shader.c's vkCreateShaderModule hook)
void vka_tex_pfb_draw(void);                   // the draw or dispatch being recorded reads the pool (vka_draw.c): this submission copies the bitmap out
void vka_tex_pfb_commit(VkCommandBuffer cb, uint64_t fence);   // the submission's end (vka_exec.c): the bitmap copied to a host slot and cleared
VkImageView vka_view(vka_img *im, VkFormat fmt, VkImageViewType type, VkImageAspectFlags aspect, uint32_t level, uint32_t nlevels, uint32_t layer, uint32_t nlayers, const VkComponentMapping *swz);
int vka_tex_prepare(VkCommandBuffer cb, uint64_t fence);   // at submit begin: dirty CPU textures re-uploaded, registered descriptors written (1 = GPU commands recorded)
void vka_tex_uploads(VkCommandBuffer cb);
VkDescriptorSet vka_bindless_set(void);
void vka_bindless_init(void);                // once in device init, before any pipeline layout
VkDescriptorSetLayout vka_bindless_layout(void);
void vka_barrier_at(VkCommandBuffer cb, const char *file, int line);   // a full memory barrier (the replay orders every transfer op after the previous one)
void vka_barrier_dst_at(VkCommandBuffer cb, VkPipelineStageFlags dst, const char *file, int line);   // the same, waited for by the stages dst only (DM_VK_SUB_BAR)
int vka_xfer_bar_def(void);
void vka_xfer_barrier(VkCommandBuffer cb);
void vka_xfer_flush(VkCommandBuffer cb, int kind);   // DM_VK_XFER_BAR=2: 0 = pass, 1 = dispatch, 2 = transfer, 3 = full/commit
void vka_xfer_flush(VkCommandBuffer cb, int kind);   // DM_VK_XFER_BAR=2: 0 = pass, 1 = dispatch, 2 = transfer, 3 = full/commit
void vka_xp_ts(VkCommandBuffer cb, int site);   // DM_VK_XP_TS experiment (vka_tex.c)
int vka_bar_scoped(void);
void vka_barrier_stages_at(VkCommandBuffer cb, VkPipelineStageFlags src, VkAccessFlags src_acc, VkPipelineStageFlags dst, VkAccessFlags dst_acc, const char *file, int line);
#define vka_barrier_stages(cb, s, sa, d, da) vka_barrier_stages_at(cb, s, sa, d, da, __FILE_NAME__, __LINE__)
#define vka_barrier(cb) vka_barrier_at(cb, __FILE_NAME__, __LINE__)   // the site names the step that ends there in DM_VK_GPUPROF's report (vka_gprof.c)
// The barrier a dispatch leaves pending (vka_draw.c vka_dispatch, "Dispatch order"): NVN orders one dispatch against the next only through the game's own barriers, so the
// replay records the barrier after a dispatch only before other GPU work in the same command buffer (vka_disp_settle). Any full barrier recorded into it meanwhile settles it
extern _Atomic(VkCommandBuffer) vka_disp_pend;
void vka_disp_settle(VkCommandBuffer cb);
void vka_disp_census(uint64_t frame);   // the dispatches since the last call by shader and call site, one log line (vka_exec.c's statistics, every 1,800 frames)
void vka_dobj_census(uint64_t frame);   // DM_VK_DISP_OBJ: the dispatch objects line(s), every DM_VK_DISP_OBJ_EVERY frames (vka_draw.c)
// DM_VK_GPUPROF (vka_gprof.c): GPU timestamps between the steps of a profiled frame
extern int vka_gp_active;
int vka_gp_split(void);   // DM_VK_GPUPROF_SPLIT of the frame being profiled, 0 when none is
void vka_gp_mark(VkCommandBuffer cb, const char *file, int line);
void vka_gp_calib_init(int khr);       // VK_KHR (1) / EXT (0) calibrated timestamps enabled: DM_VK_GPUPROF puts its timestamps on the host clock (vka_gprof.c)
void vka_gp_submitted(VkCommandBuffer cb);   // a command buffer reached vkQueueSubmit (vka_dev.c submit_now): the profiled frame's part submit time
void vka_gp_pass(const char *desc);
void vka_gp_note(char k, uint64_t key, uint64_t pkey, uint64_t work);   // DM_VK_GPUPROF: a draw ('v' / 'm') or dispatch ('c') in the open step
void vka_gp_draw(char k, uint64_t key, uint64_t pkey, uint32_t cnt, uint32_t inst, int itype, uint64_t ib);   // DM_VK_GPUPROF_DRAWS: one draw of the profiled frame (itype -1: no index hash)
int vka_gp_draw_begin(VkCommandBuffer cb, uint64_t vs, uint64_t fs, uint32_t w, uint32_t h, uint64_t ib, uint32_t cnt, int32_t bv, float vx);   // DM_VK_GPUPROF_PSTATS: a draw call's pipeline statistics query (-1 = none)
void vka_gp_draw_end(VkCommandBuffer cb, int q);
void vka_gp_part(VkCommandBuffer cb);
void vka_gp_sub_begin(VkCommandBuffer cb, uint64_t frame);
void vka_gp_commit(VkCommandBuffer cb, uint64_t fence);
void vka_gp_sub_frame(uint64_t f);
void vka_img_barrier(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to);
// NVN2's DLSS stand-in upscalers (vka_dlss.c): mode 2 = FSR 1 with the jitter taken out, 3 = Snapdragon GSR2 3-pass; writes the output rectangle of d (level dl) from
// the input rectangle of s (level sl), outside any render pass. Returns the mode done (3, or 2 when GSR2 lacks depth / motion), 0 = not done (the caller blits).
// sfmt: the input texture's view format (an sRGB texture's decodes; its image may be shared with the UNORM twin); enc: the output texture is sRGB (stored as its UNORM
// twin), so the result is written sRGB-encoded
int vka_dlss_fsr3(VkCommandBuffer cb, vka_img *src, VkFormat sfmt, vka_img *dst, int enc, vka_img *depth, vka_img *motion, const p_dlss_t2t *o);   // vka_fsr3.c: FSR 3.1 for DM_VK_DLSS=4; 0 = not done (the caller falls back to FSR 1)
int vka_dlss_run(VkCommandBuffer cb, const p_dlss *o, int mode, vka_img *s, uint32_t sl, VkFormat sfmt, int sx, int sy, int iw, int ih, vka_img *d, uint32_t dl, int enc, int dx, int dy, int ow, int oh);
// vka_fgtime.c: GPU time of frame generation and the presents (DM_VK_FG_GPUTIME); off by default
void vka_fgt_fg_begin(VkCommandBuffer cb, unsigned k); void vka_fgt_fg_mark(VkCommandBuffer cb, unsigned k, int which); void vka_fgt_fg_end(VkCommandBuffer cb, unsigned k, int ng); void vka_fgt_fg_done(unsigned k);
void vka_fgt_pr_begin(VkCommandBuffer cb, unsigned k, int gen); void vka_fgt_pr_end(VkCommandBuffer cb, unsigned k); void vka_fgt_pr_done(unsigned k);
// vka_fgui.c
int vka_fgui_on(void); void vka_fgui_draw(uint64_t fkey, vka_img *c0); void vka_fgui_tex(uint64_t key, int tid); void vka_fgui_pass_end(VkCommandBuffer cb);
typedef struct { VkImage pre, layer; VkImageView pre_v, layer_v, mv_v; uint32_t w, h, mw, mh; float mvs[2]; uint64_t sfence, pre_serial, layer_serial, op_q, pre_q; int has_ui, has_mv, mv_rgba; } vka_fgui_frame;   // mv_rgba: mv_v is RGBA16F (.xy)
int vka_fgui_pin_q(unsigned fk, uint64_t q, unsigned margin); void vka_fg_unpin_done(void);   // a snapshot read in place again (vka_fgmv.c); the done submissions' pins (vka_framegen.c)
int vka_fgui_take(uint64_t serial, vka_fgui_frame *u, unsigned fk); void vka_fgui_unpin(unsigned fk); unsigned vka_fgui_pinned(void); int vka_fgui_layer(void); int vka_fgui_cut(void); void vka_fgui_dlss(VkCommandBuffer cb, vka_img *m, int iw, int ih, const float *scale);
int vka_fgui_post(VkCommandBuffer cb, unsigned k, VkImage a, VkImage c, const VkImageView *gen, size_t ng, uint32_t w, uint32_t h, const vka_fgui_frame *u, int layer, int force, int dlss_change, uint64_t count);
int vka_fgui_post_can(unsigned k, VkImage a, VkImage c);   // before LSFG's input is chosen: the composite after the generated frames can run (vka_fgpost.h)
void vka_fgui_post_done(unsigned k); void vka_fgui_post_reset(void);
void vka_fgui_note_present(uint64_t serial); void vka_fgui_t2t(const vka_img *s, const vka_img *d, int sx, int sy, int dx, int dy, int w, int h, uint32_t flags, const char *path);
void vka_fgui_pass_begin(uint64_t c0_serial, uint32_t w, uint32_t h); void vka_fgui_draw_log(uint64_t vkey, uint64_t fkey, uint64_t c0_serial);
int vka_fgui_cutpass(VkCommandBuffer cb, unsigned k, VkImage a, VkImage c, uint32_t w, uint32_t h, const vka_fgui_frame *u, int dlss_change, uint64_t count, VkBuffer *rb, VkDeviceSize *roff);
void vka_fgui_ndsr(VkCommandBuffer cb, const vka_img *b, VkImageLayout lb, const int *rc, int rects, int a0);   // fg_ui_src ndsr: the NDSR stand-in wrote rectangle rc (x, y, w, h) of the window b (vka_draw.c), alpha 0 if a0
int vka_fgui_ndsr_pass(void);   // fg_ui_src ndsr: the UI layer pass is there (frame generation's UI shaders in the build, the pipeline made)
int vka_fgui_ndsr_route(int *alpha); int vka_fg_on(void);   // fg_ui_src ndsr on with its layer pass (vka_fgui.c), *alpha its fg_ui_alpha; frame generation switched on and available (vka_framegen.c)
int vka_fgui_ndsr_layer(VkCommandBuffer cb, unsigned fk, const vka_img *win, int cx, int cy, int cw, int ch, vka_fgui_frame *u);   // fg_ui_src ndsr: C's UI layer before its first read (vka_framegen.c)
void vka_fgui_ndsr_unsent(unsigned fk);   // fg_ui_src ndsr: command slot fk was never submitted (vka_framegen.c)
int vka_ndsr_abi(void);   // vka_draw.c: the NDSR stand-ins' interface in this build (fsr/ndsr_out.h NDSR_ABI; 1 the committed headers, 0 mixed)
VkImageView vka_fgui_view(VkImage img);
// vka_fgmv.c, the motion-vector frame generator (DM_FG_ENGINE=mv)
int vka_fgmv_wanted(void); int vka_fgmv_engine(void); void vka_fgmv_op(VkCommandBuffer cb, const p_dlss *o); uint64_t vka_fgmv_op_q(uint64_t frame);
int vka_fgmv_setup(uint32_t w, uint32_t h); void vka_fgmv_teardown(void); VkImage vka_fgmv_input(uint64_t count); vka_img *vka_fgmv_out(int g); VkImageView *vka_fgmv_out_views(void);
int vka_fgmv_gen(VkCommandBuffer cb, unsigned k, uint64_t count, size_t ng, const vka_fgui_frame *u, int use_pre, uint64_t opq_a, int pre_a, int force, int dch);
void vka_fgmv_done(unsigned k); void vka_fgmv_replay_poll(void); void vka_fgmv_unpin(unsigned fk, int all); unsigned vka_fgmv_pinned(void);
int vka_fgmv_status(char *b, size_t n);   // the last pair: 0 generated, else why the game frame was shown again (b: the reason)
void vka_fgui_nopre(const vka_fgui_frame *u, uint32_t w, uint32_t h, char *b, size_t n);   // why a frame has no picture without UI
// vka_fgprof.c: the frame generator's per-game profile (game.tsv fg_* rows over the core defaults) and the engine choice
typedef struct { int mv; uint64_t ui_pre, ui_layer; unsigned features; double ratio, tol, edge, cut_res, cut_corr, cut_mv; int fill, soft, uisr, uissupr, uisinteg, uispass, uisguard;
                 int ui_src, ui_alpha; } vka_fgprof;   // ui_src: fg_ui_src ndsr, ui_alpha: fg_ui_alpha (vka_fgui.c)
enum { VKA_FGF_UIFLOW = 1, VKA_FGF_UIGATE = 2, VKA_FGF_STATIC = 4, VKA_FGF_STATICZ = 8, VKA_FGF_BOTHFAR = 16, VKA_FGF_DITHER = 32, VKA_FGF_CUT = 64, VKA_FGF_UIPICK = 128, VKA_FGF_UICONS = 256,
       VKA_FGF_UISMALL = 512, VKA_FGF_UICAP = 1024, VKA_FGF_UISPLIT = 2048, VKA_FGF_STFIX = 4096,
       VKA_FGF_BOTHU = 8192, VKA_FGF_ONESPILL = 16384 };
const vka_fgprof *vka_fgprof_get(void); int vka_fgprof_engine(int *from_env), vka_fgprof_fallback(void);   // fallback: Native FG picked, LSFG runs (no fg_mv row)
int vka_dlss_scale(VkCommandBuffer cb, VkImageView in, int sx, int sy, int iw, int ih, uint32_t tw, uint32_t th, vka_img *d, uint32_t dl, int dx, int dy, int ow, int oh, int enc);   // a scaled copy, sRGB-encoded with enc
int vka_dlss_scale_alpha(VkCommandBuffer cb, VkImageView in, int sx, int sy, int iw, int ih, uint32_t tw, uint32_t th, VkImageView alpha_in, float jx, float jy, int aw, int ah, uint32_t atw, uint32_t ath, vka_img *d, uint32_t dl, int dx, int dy, int ow, int oh, int enc);
float vka_dlss_range(uint32_t flags, float ldr);   // the scale for a colour the game does not call HDR (vka_dlss.c), 0 for HDR
static inline float vka_dlss_pre(const p_dlss *o) { return o->pre_exposure > 0 && o->pre_exposure < 1e6f ? o->pre_exposure : 1; }   // what the game multiplied the colour by
int vka_dlss_ready(void);   // the stand-in's pipelines are made (vka_dlss_scale can run)
void vka_present_display_size(int *w, int *h);   // the display the user sees (display-oriented; 0 before the first swapchain), vka_present.c
// The control line "screenshot" (vka_ctl.c): the present copies the window texture's crop into its command buffer, then hands the texels to the PNG writer once that submission is done
void vka_ctl_shot_record(VkCommandBuffer cb, vka_img *im, VkFormat fmt, int cx, int cy, int cw, int ch);
void vka_ctl_shot_done(VkFence fence);
void vka_ctl_pass_draw(uint64_t vs, uint64_t fs);   // "passdump": a draw in the open pass
void vka_ctl_pass_end(VkCommandBuffer cb, vka_img *const *cim, const uint32_t *clv, const uint32_t *cl0, int n);   // "passdump": the pass's colour attachments copied out (vka_ctl.c)
int vka_png_rgb(const char *path, const uint8_t *rgb, int w, int h);   // vka_ctl.c: an RGB8 picture to a PNG on the caller's thread
const char *vka_ctl_dir(void);                                         // vka_ctl.c: the folder of DM_CTL's file
int vka_swap_rb(void);

VkImageView vka_tex_id_view(int id, VkCommandBuffer cb, uint8_t dim, int storage, VkImageLayout *layout);   // texture ID id as a view of shape dim (DMSH_VK_DIM_*); VK_NULL_HANDLE = none fits
// (storage: 0 sampled, else VKA_VIEW_* of vka_wbfollow.h: VKA_VIEW_STORAGE a storage view the GPU writes, with VKA_VIEW_RO one the shader only reads)
uint64_t vka_tex_trace_id(int id, int all, uint32_t shape[3]);
void vka_tex_id_desc(int id, char *b, size_t n);   // texture ID id described for a [RED] line
void vka_tex_id_peek(int id, char *b, size_t n);   // the same with its storage address and its image's (DM_VK_TEX_PEEK)
void vka_tex_feedback(vka_img *const *ims, const uint32_t *levels, int n);   // the open pass's attachments and their levels (n 0: none), for vka_tex_id_view
int vka_tex_id_in_pass(int id);   // texture ID id's image is an attachment of the open pass (1 = colour, 2 = depth / stencil, 0 = neither)
int vka_tex_id_in_pass_rec(int id, uint8_t dim);
int vka_tex_ids_feedback(const int *ids, int n, vka_img *const *ims, const uint32_t *lvs, int nt, vka_img **hit, uint32_t *hlv);   // IDs whose views start at a level drawn into (ims NULL: the open pass's)
VkImageView vka_tex_id_view_on(int id, uint8_t dim, vka_img *im);   // texture ID id's sampled view over im (a feedback snapshot of its image's shape)
int vka_tex_id_ds_planes(int id);   // vka_tex.c: the plane (vka_dsplanes.h) a texture ID of a depth / stencil image reads
int vka_tex_id_target(int id);                      // the NVN target texture ID id stands for (its view's), -1 = not registered
int vka_tex_id_3d_mismatch(int id, uint8_t dim);
int vka_tex_id_can_cube(int id);                    // 1 when texture ID id's image (or registration) can form a Vulkan cube / cube-array view
int vka_tex_id_buffer(int id, uint64_t *addr, uint32_t *elems, int *format);   // a buffer texture: its storage's guest address, elements and NVN format; 0 = not one
int vka_tex_id_is_buffer(int id);                   // texture ID id was registered as a buffer texture (no lock)
// ---------- Buffer textures (vka_tbuf.c) ----------
VkBufferView vka_tbuf_view(int id, int storage, int want, uint64_t shader, int stage, unsigned binding, uint32_t *skip);   // a texel buffer view over buffer texture id's guest memory, in the shader's class (want: 0 float, 1 uint,
// *skip: the elements the view starts before the buffer texture, which the shader leaves out (NULL: the shader takes none, such a buffer texture is not bound)
void vka_tbuf_init(void);                                   // vka_dev.c, once the device's limits are read: V.tb_skip
void vka_tbuf_refuse(uint64_t key);                         // a module of shader key could not be made to leave elements out (vka_spv_tbuf_skip): its views never start early
                                                              // 2 sint); VK_NULL_HANDLE = none (logged)
int vka_tbuf_pending(int id, uint8_t dim);           // buffer texture id read as an image of shape dim needs its copy refreshed (outside a render pass: vka_tbuf_refresh)
void vka_tbuf_refresh(int id, uint8_t dim, VkCommandBuffer cb);   // copies buffer texture id's guest memory into its image (outside a render pass)
VkImageView vka_tbuf_image_view(int id, uint8_t dim);   // that image's view (after vka_tbuf_refresh); VK_NULL_HANDLE = none
void vka_tbuf_wrote(uint64_t addr, uint64_t n);     // GPU work that writes guest memory [addr, addr+n) was recorded (vka_tex.c gw_add): images of buffer textures over it are copied again at their next use
int vka_tex_id_pending(int id);                     // texture ID id is registered and its image is not made yet (its first use records commands)
void vka_tbuf_frame(uint64_t f);                    // frame f begins (vka_exec.c mtl_set_frame): every 60 frames the images of buffer textures unread for 300 go, and the longest unread over a limit
int vka_tbuf_recopy(void); void vka_tbuf_refresh_force(int id, uint8_t dim, VkCommandBuffer cb);   // DM_VK_TBUF_RECOPY: each dispatch copies again (diagnostic)
VkImageView vka_tex_id_view_rec(int id, VkCommandBuffer cb, uint8_t dim, int storage, VkImageLayout *layout);   // the same on the recording thread, through a memo (DM_VK_TEX_MEMO)
VkImageView vka_tex_id_view_samp_rec(int id, int sid, VkCommandBuffer cb, uint8_t dim, int storage, VkImageLayout *layout, int *nearest);   // the same through sampler ID sid (0: not known), whose pinned level a view of the pass's own target follows (vka_tex.c fb_view_levels)
VkFormat vka_tex_id_vkfmt(int id);   // the format texture ID id is viewed in, not its (possibly shared) image's (vka_tex.c)
VkImageView vka_tex_id_view_bits(int id, VkCommandBuffer cb, VkImageLayout *layout);   // a storage view of its image as R32_UINT (4-byte texels), not written into the bindless table (vka_tex.c)
int vka_tex_id_pending_rec(int id, uint8_t dim);
int vka_tex_id_storage_pending(int id);            // texture ID id's image exists without storage use and would be remade with it at its next storage binding (a draw ends its pass first)
int vka_tex_id_class(int id);                       // the numeric class of texture ID id's view format: 1 uint, 2 sint, 0 other
int vka_tex_id_class_rec(int id);                   // the same, memoized for the recording thread (by the ID's registration version)
uint64_t vka_tex_epoch(void);                       // bumped whenever any texture/sampler version or g_tgen changes
void vka_tex_rec_begin_draw(int active, uint64_t frame, uint64_t fence);   // cache frame/fence for recording-thread view memo hits within a draw
int vka_tex_id_peek_rec(int id, uint8_t dim, VkImageView *vo, int *clso, int *in_pass_o, vka_img **imo);   // single memo probe: 1 = cached hit (pending 0), outputs in_pass, class, image, and view (if !in_pass)
VkSampler vka_samp_id_rec(int id, int variant);    // 0 original, 1 integer, 2 non-filterable float
VkSampler vka_samp_id(int id);                      // sampler ID id; VK_NULL_HANDLE = not registered
VkSampler vka_samp_default(void);                   // the sampler an unbound sampler slot reads with (nearest, clamp to edge)
VkSampler vka_samp_pool_zero(void);                 // a sampler pool's slot 0, as the NVN driver fills it (linear, base level, clamp to edge)

// ---------- Shaders (vka_shader.c) ----------
// The game's Vulkan shader library, <pack>/shaders/v-<DMSH_VK_CHAIN>/dmsh_vk.lib (DM_VK_SHLIB overrides the path), loaded at the first program the replay resolves.
// A shader is one library entry with its module made; it lives as long as the process
#include "vka_shlib.h"
#include "vka_bind.h"
#include "vka_memu.h"
#include "vka_spvpatch.h"
uint64_t vka_tbuf_mask(const dmsh_vk_entry *e, const dmsh_vk_bind *b);   // vka_shader.tb_mask of a library entry with bindings b (0 where the device needs none)
typedef struct vka_shader {
    uint64_t key; const dmsh_vk_entry *e; const dmsh_vk_bind *b;
    dmsh_vk_bind *resolved_binds;       // replay-derived bindings when the library holds an unresolved image array
    const vka_shlib *lib;               // the library the entry is in (its header's translator answers; its other modules)
    VkShaderModule mods[5];             // by DMSH_VK_MOD_* variant, made when a pipeline first asks (the base or selected compute variant when the shader is made; MOD_DUAL from the base when the library has none)
    int no_dual;                        // a pixel shader whose dual-source module could not be made from its base module (vka_shader_has_dual asks once)
    struct vka_vinmod *vin;             // vertex modules with integer-fed inputs retyped, by masks (vka_shader_vin_module)
    struct vka_vinmod *fout;            // pixel modules with float outputs retyped for integer targets, by masks (vka_shader_fout_module)
    vka_span c1; VkDeviceSize c1_len;   // the c1 bytes in static memory (none when c1_len is 0)
    int bad;                            // refused: no module, an unknown binding, an NV-only capability (logged once with its key)
    int gs_fx;                          // a geometry shader's memory writes (vka_spv_gs_claim): above 0, its draws bind a claim buffer at VKA_GS_CLAIM_BINDING
    uint64_t tb_mask;                   // where V.tb_skip: its texel buffer bindings (bit binding % 64) whose views may start early (vka_tbuf_mask): above 0, its draws bind VKA_TB_SKIP_BINDING
    VkShaderModule gs_claim;            // its module with those writes under the per-primitive claim, made when a pipeline first asks
    VkShaderModule frz[2]; int frz_none;   // a task / mesh module with its specialization constants folded, by GL depth (vka_shader_spec_module); frz_none: it needs none
    struct vka_imgmod *img;             // compute modules with float storage images retyped for integer textures, by masks (vka_shader_img_module)
    struct vka_texmod *tex;             // stage modules with float textures and images retyped for integer textures (vka_shader_tex_module)
    uint32_t inst_bind;                 // an instanced variant: the uniform binding it was made for + 1 (the prewarm list records it with the base key)
    struct vka_gslink *gslink;          // a geometry shader's modules with outputs added for a pixel shader's inputs, by vertex / pixel pair (vka_shader_gs_link_module)
    VkShaderModule depth_color;         // FragDepth mirrored to a throwaway colour target on older Qualcomm drivers
    uint8_t discards;                   // a pixel shader that can discard, on older Qualcomm drivers (vka_draw.c: its depth passes keep a colour output)
    uint8_t fcomp[8];                   // a pixel shader: the components of each colour output its module can write (vka_spv_fout_comps), for the write mask; all 0xf when not read
    uint8_t fs_kill;                    // a pixel shader: 1 if it may discard/demote/terminate or replace depth/sampleMask (vka_spv_fs_may_discard)
    uint32_t light_bind;                // a pixel shader with a per-pixel light loop: the uniform binding + 1 of its limit word 452 (vka_spv_light_cap; only with DM_OOT_LIGHT_CAP set)
    uint8_t cdim;                       // a compute shader: 1 if it may read its dispatch group counts from its c0 bank (spv_cdim.h, DM_VK_IND_CDIM)
    vka_vs_cover vs_cov;                // a vertex shader: proven affine gl_Position coverage summary (vka_spv_vs_cover)
    struct vka_memu_sh *memu_d;         // a task / mesh shader drawn through compute: its layout and compute / vertex forms (vka_memu.c), made at its first draw
    uint8_t empty_compute;              // its sole compute module immediately returns
    uint8_t memu;                       // such a form itself: 1 a task / mesh shader as compute (the arena, records and push constant in its layout), 2 a generated vertex shader (the arena)
    uint64_t chash;                     // its library entry's hash (vka_shlib_entry_hash), for the pipeline cache's stamp (vka_pso.c); 0 = not in the library
} vka_shader;
// An instanced variant's key (vka_draw.c's instanced runs): its base shader's key XOR this. It is no key of the shader library, and the variant depends on the uniform
// binding it was made for, which a pipeline key does not record: the prewarm list records the base key and the binding instead (pwrec.inst)
#define VKA_INST_KEY_XOR 0x494e5354494e5354ull
static inline int vka_shader_is_variant(const vka_shader *s) { return s && s->e && s->key != s->e->key; }
vka_shader *vka_inst_variant(vka_shader *s, uint32_t binding);   // the instanced variant of s for that binding (vka_draw.c), for the prewarm threads; NULL with DM_VK_INSTANCE off
int vka_shader_variant_key(uint64_t key);   // 1 when a key is no library key but an instanced variant's (an older prewarm list's record), without a red line
typedef struct { vka_shader *sh[VKA_NSTAGE]; unsigned bad; int uses_layer; } vka_progsh;   // by NVN stage; bad: refused stages or VKA_BAD_MISSING
#define VKA_BAD_MISSING (1u << VKA_NSTAGE)   // vka_progsh.bad: a stage's shader is not in the library (its NVN stage unknown)
int vka_prog_shaders(const prog_t *p, vka_progsh *out);      // 1 = resolved (stages the program lacks are NULL); 0 = no library or no program
void vka_turf_xfer_note(char kind, uint64_t src, uint64_t dst, uint64_t n);   // DM_VK_TURF_DIAG: a fill / copy / inline update into a turf header (vka_draw.c)
vka_shader *vka_prog_refused(const prog_t *p, int st);       // the shader of NVN stage st of p, also a refused one (DM_VK_TURF_VS, vka_turf.h); NULL: none
#define VKA_STAGE_UNKNOWN (1u << VKA_NSTAGE)                   // vka_prog_stage_mask: a stage whose shader the library lacks (its NVN stage unknown)
uint64_t vka_prog_key_at(const prog_t *p, unsigned i);        // the library key of the program's i-th shader (0: none), no module made
unsigned vka_prog_stage_mask(const prog_t *p);               // bit = an NVN stage the program has a shader for, without making a module
unsigned vka_layer_gen(void);   // raised when the run-time shader layer changes or its failed requests must be retried
void vka_layer_poll(void);    // once a second from the present path: maps a layer the packer made (cheap: one stat a second)
void vka_prog_put(uint64_t serial, const vka_progsh *ps);   // a program made by the host itself (the selftest), by serial
int vka_depth_copy_module(const vka_shlib *lib, const dmsh_vk_entry *e);
vka_shader *vka_shader_make(const vka_shlib *L, uint64_t key);
const char *vka_shader_lib_path(void);   // the library file loaded ("" before or without one): this version's, or an older one of the same ABI or of a compatible older one (vka_abi_compat.h)
int vka_shader_direct_images(void);     // a fixed shader library without reads through the bindless image table
uint64_t vka_shader_lib_id(void);        // the library played, as a hash of its header (loaded first if needed); 0 = none (the pipeline cache file's stamp, vka_pso.c)
#include "vka_pckeep.h"
uint64_t vka_shader_content(uint64_t key);           // key's entry in the game's library as a hash of its bytes (vka_shlib_entry_hash), 0 = not there (the cache stamp, vka_pckeep.h)
vka_pck_ent *vka_shader_made(size_t *n);             // the game library's shaders this run made, with their entry hashes (malloc'd; the cache stamp)
unsigned vka_shader_lib_differs(void);   // what the loaded library's modules do otherwise than this host's ABI (vka_abi_compat.h VKA_ABI_*; 0 = nothing, or none loaded yet)
int vka_shader_lib_stage(uint64_t key);     // -1 when absent
int vka_shader_lib_has(uint64_t key);       // key is an entry of the game's library
int vka_shader_absent(uint64_t key);        // no shader of key can be made this run (a library is there and lacks it): a prewarm record of an earlier version
int vka_shader_memu_key(uint64_t key);      // key is no library entry but a task / mesh shader's compute form or vertex shader (vka_memu.h VKA_MEMU_KEY_*: a run through compute)
uint32_t *vka_shader_memu_words(vka_shader *s, size_t *nb, char *err, size_t errn);   // a task / mesh shader's words for its compute form (vka_memu.c), malloc'd
int vka_ndsr_candidate(const vka_shader *s);
int vka_shader_prewarm(const uint64_t *keys, unsigned count, vka_shader **out);   // nonzero keys in record order, 1 ready, 0 refused, -1 awaiting layer
vka_shader *vka_shader_by_key(uint64_t key);   // the game library's shader of key (the library loaded first if needed); NULL = not there or refused
VkShaderModule vka_shader_module(vka_shader *s, int variant);
int vka_shader_has_dual(vka_shader *s);   // 1 when the pixel shader has a dual-source module (DMSH_VK_MOD_DUAL): the library's, or one made from its base module (vka_spv_dual_source; made here)
vka_shader *vka_shader_remap(vka_shader *s, uint64_t map);   // a pixel shader with its inputs moved / made constant for another mesh module (vka_spv_input_remap), NULL = refused
void vka_shader_pfb_hook(void);               // vka_dev.c, once the device's functions are loaded: modules made from then on report their pool reads (vka_tex_pfb_flags)
void vka_shader_pfb_stats(void);              // vka_worker.c every 600 presents: the DM_VK_POOL_FB_EARLY_ALPHA counters (nothing while none)
VkShaderModule vka_shader_pfb_pick(VkShaderModule m, int a2c, int alpha_func);   // a pixel module given early tests, or its twin without them for a pipeline that needs late ones
// vka_gkey.alpha_func | VKA_AF_EARLY_NW: a listed pixel shader (DM_VK_POOL_FB_EARLY_NOWRITE_KEY) drawn without depth and stencil writes, which may take the early twin of a module
// with discards of its own (kind 4). Set only while the list is set, so no other pipeline key changes; the function itself is alpha_func & VKA_AF_FUNC
enum { VKA_AF_FUNC = 0x7f, VKA_AF_EARLY_NW = 0x80 };
uint32_t vka_shader_sg_pin(int stage);              // DMSH_VK_STAGE_*: the subgroup size its subgroup shaders' pipelines require (vka_shader.c sg_plan), 0 = none
VkShaderModule vka_shader_cs_module(vka_shader *s);  // a compute shader's module: its DMSH_VK_MOD_SHUFFLE_LDS one where the device takes it (vka_shader.c shuffle_plan) and the shader does not run as one-invocation subgroups, else the base
VkShaderModule vka_shader_spec_module(vka_shader *s, int gl);   // a task / mesh module with its specialization constants folded (GL depth = gl), VK_NULL_HANDLE = not needed
VkShaderModule vka_shader_img_module(vka_shader *s, uint64_t umask, uint64_t smask);   // a compute module with the float storage images at bindings umask / smask as uint / int (vka_spv_img_retype); VK_NULL_HANDLE = cannot
VkShaderModule vka_shader_inst_module(vka_shader *s, uint32_t binding, uint32_t loc);   // an instanced variant of the base module (vka_spv_instance), made each call
VkShaderModule vka_shader_gs_module(vka_shader *s);   // a geometry shader's module with its memory writes made once per primitive (vka_spv_gs_claim)
VkShaderModule vka_shader_gs_link_module(vka_shader *gs, vka_shader *vs, vka_shader *fs, int claim);   // with the pixel inputs it does not write added (VK_NULL_HANDLE: none to add)
void vka_shader_vary_pair(vka_shader *vs, vka_shader *fs, int mode, VkShaderModule *vm, VkShaderModule *fm);   // DM_VK_VARY_TRIM: the pair's modules with the varyings cut (VK_NULL_HANDLE: the base one)
#define VKA_TB_SKIP_BINDING(stage) (5 * DMSH_VK_STAGE_BINDINGS + (stage))   // set 0: the elements a shader's texel buffer views start early by (vka_spv_tbuf_skip), by DMSH_VK_STAGE_*; past the stages' ranges
#define VKA_TB_SKIP_BYTES 256   // (its block: uvec4 skip[16])
#define VKA_GS_CLAIM_BINDING (DMSH_VK_STAGE_GS * DMSH_VK_STAGE_BINDINGS + DMSH_VK_STAGE_BINDINGS - 1)   // set 0: the claim words of such a shader (the stage's last binding)
VkShaderModule vka_shader_fout_module(vka_shader *s, uint32_t umask, uint32_t smask);
VkShaderModule vka_shader_flat_module(vka_shader *s);   // DM_VK_FLAT_FS: a flat pixel module reading all the inputs (spv_flatfs.h), made once; VK_NULL_HANDLE when refused
typedef struct { int variant; uint32_t vin_u, vin_s, fout_u, fout_s; int frz; uint64_t tex_u, tex_s; unsigned tess_mode, early_bounds; } vka_texmod_key;   // variant: DMSH_VK_MOD_*; frz: -1 or the folded GL depth
uint16_t vka_program_tess_decl(const prog_t *p, unsigned stage);
VkShaderModule vka_shader_tex_module(vka_shader *s, const vka_texmod_key *k);   // that stage module (vin / fout retypes, the fold) with its textures at tex_u / tex_s retyped; VK_NULL_HANDLE = refused (logged)
int vka_shader_tex_range(const vka_shader *s);   // the stage's binding range (set 0 bindings range * DMSH_VK_STAGE_BINDINGS + n)
int vka_shader_fout_retyped(vka_shader *s, uint32_t umask, uint32_t smask);   // 1 when that module is a rewritten one (not the base module it falls back to)   // the base pixel module with those float outputs as uint / int vectors of their bits (vka_spv_fout_retype), made once per masks
int vka_fs_env_variant(int v, int ok);   // vka_draw.c: the pixel variant DM_VK_VARY_TRIM / DM_VK_TAN_DERIV / DM_VK_UV_PS / DM_VK_WPOS_DEPTH give a draw of variant v
#define VKA_FS_WPOS 13                   // vka_gkey.fs_variant 13..18: DM_VK_WPOS_DEPTH=1 (live): as VKA_FS_VARY / TAN / TANF (+0..2), with DM_VK_UV_PS (+3..5), and the pixel shader rebuilds location 3 from gl_FragCoord (vka_spv_wpos); the draw's stages have the same uniform ranges at slots 0 and 1
#define VKA_WPOS_C0_ROW 159              // the pixel stage c0 row with DM_VK_WPOS_DEPTH's viewport (the same define in vka_spvpatch.h)
#define VKA_FS_UV 10                     // vka_gkey.fs_variant 10 / 11 / 12: DM_VK_UV_PS=1 (live): as VKA_FS_VARY / VKA_FS_TAN / VKA_FS_TANF, and the pixel shader computes locations 7 / 8 from uv0 (vka_spv_uv_ps); the draw's stages have the same uniform ranges at slots 1 and 2
#define VKA_FS_TANF 9                    // vka_gkey.fs_variant: DM_VK_TAN_DERIV=2: as VKA_FS_TAN, the derived tangent's sign negated
#define VKA_FS_TAN 8                     // vka_gkey.fs_variant: DM_VK_TAN_DERIV=1 (live): as VKA_FS_VARY, the pixel shader's tangent frame from screen derivatives (vka_spv_tan_deriv); prewarmed while the switch is as when the record was made
#define VKA_FS_VARYPK 7                  // vka_gkey.fs_variant: DM_VK_VARY_TRIM=2: as VKA_FS_VARY, the cut varyings also packed into fewer locations (vka_spv_vary_pack)
#define VKA_FS_VARY 6                    // vka_gkey.fs_variant: DM_VK_VARY_TRIM (live): the base pixel module, or the pair's with its varyings cut (vka_pso.c, vka_shader_vary_pair); in the prewarm list, made while the switches give that variant (vka_fs_env_variant)
#define VKA_FS_FLAT 5                    // vka_gkey.fs_variant: the flat pixel module of DM_VK_FLAT_FS (spv_flatfs.h, vka_shader_flat_module); never in the prewarm list (VKA_PW_FS_VARIANT_MAX)
#define VKA_FS_RETYPE 4                  // vka_gkey.fs_variant beyond the library's pixel DMSH_VK_MOD_* (4 is DMSH_VK_MOD_SHUFFLE_LDS of compute modules, never a pixel variant): the base pixel module with its float outputs at integer attachments retyped (vka_pso.c fout_masks)
VkShaderModule vka_shader_vin_module(vka_shader *s, uint32_t umask, uint32_t smask);   // the base module with those float inputs as uvec4 / ivec4 (vka_spv_vin_retype), made once per masks   // the module of that variant (DMSH_VK_MOD_*), made on first use; VK_NULL_HANDLE = the entry has none   // the shader of key in library L (the game's, or the selftest's own); NULL = not there or refused
int vka_shlib_check_all(const vka_shlib *L);   // every module and compute pipeline of L made (DM_VK_SHLIB_CHECK=1): the failures
int vka_static(VkDeviceSize n, VkDeviceSize align, vka_span *out);   // host-visible memory for the process's life (c1 bytes, the support and zero buffers)

// ---------- Pipelines (vka_pso.c) ----------
#include "vka_gkey.h"   // vka_gkey: what a graphics pipeline is made from beyond its shaders and layout (Vulkan-free: the prewarm list's unit test reads it)
typedef struct { VkPipelineLayout layout; VkDescriptorSetLayout set0; int push; uint32_t ndesc; } vka_layout;
int vka_layout_of(vka_shader *const sh[VKA_NSTAGE], int compute, vka_layout *out);   // the set-0 layout of these stages' records with the pools' set 1
VkPipeline vka_gfx_pipeline(vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k);
VkPipeline vka_gfx_pipeline_wait(vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int wait_why);
extern _Thread_local int vka_pso_wait;   // after vka_gfx_pipeline / vka_cs_pipeline_frame returned NULL: 1 when the pipeline is still being made in the background (the draw waits, no failure), 0 when it was refused
VkPipeline vka_cs_pipeline(vka_shader *cs, const vka_layout *lay);
VkPipeline vka_cs_pipeline_frame(vka_shader *cs, const vka_layout *lay);   // a dispatch's: VK_NULL_HANDLE while the asynchronous threads make it (DM_VK_CS_ASYNC), the dispatch then skipped
VkPipeline vka_cs_pipeline_img(vka_shader *cs, const vka_layout *lay, uint64_t umask, uint64_t smask, int may_skip);   // with vka_shader_img_module's module; VK_NULL_HANDLE = none (then the base one)
VkResult vka_rt_compile(const VkComputePipelineCreateInfo *info, VkPipeline *out);
void vka_pso_ahead(void);             // the game's first memory pool: start the pipeline preparation while it boots
uint64_t vka_pso_active_ns(void);     // monotonic time excluding the one startup preparation hold
void vka_pso_save(int force);         // the VkPipelineCache and the prewarm list to the app's files (DM_TEMP): due DM_VK_PCACHE_SAVE_S after the last save, on the saver thread; force 1 = now, on the caller's; 2 = after a slow pipeline (due DM_VK_PCACHE_SAVE_SLOW_S)
void vka_pso_waits(uint64_t *save_ns, uint64_t *pw_wait_ns);   // cumulative: time saving the cache (saver thread), the frame path's waits for a prewarm thread making the same pipeline
double vka_gpu_span_ms(uint64_t f);   // frame f's submissions from first part's start to last part's end (vka_exec.c); -1 = not in yet

// ---------- Draws and dispatches (vka_draw.c) ----------
// The NVN state a queue keeps between submissions, as nvn_mtl.m's S (state_reset gives NVN's defaults)
typedef struct {
    vka_bstate b;
    vka_rt_state rt;
    const prog_t *bst[VKA_NSTAGE], *cprog;   // the program bound per graphics stage (NVN stage bits; [5] unused, [6] / [7] NVN2's task and mesh bits), the compute program
    blend_st blend[8]; color_st color; chmask_st chmask; ms_st ms; poly_st poly; ds_st ds;
    uint32_t samples_off;   // the samples SetSampleMask leaves out (kept apart from BindMultisampleState)
    va_st attr[32]; int nattr; vs_st stream[16]; int nstream; NVNbufferRange vbuf[16];
    uint32_t st_vmask[2], st_wmask[2], st_ref[2];
    p_poly_offset po; float vp[16][4]; float dr[2]; int has_vp, depth_clamp; uint8_t vp_sw[16][4];
    p_depth_bounds dbnd;               // SetDepthBounds as the game passed it (resolved at the draw: nvn_dbnd.h)
    uint8_t vp_origin[16];             // per viewport: the recording device's window origin, 1 + NVNwindowOriginMode (p_viewports.origin), 0 = the device origin now
    float blend_color[4], alpha_ref;
    p_prim_restart restart; int rast_discard, tf_on;
    int patch_size;
    p_tf_bind tf[4];                   // the transform feedback buffers bound (OP_TF_BIND), for vka_tf.c's captures
    int inited;
    uint32_t bind_gen;                 // raised by every state record but a uniform buffer bind (vka_draw.c's instanced runs: a draw that joins without its walk)
    uint32_t ubo_dirty[VKA_NSTAGE];    // uniform buffer slots bound since the open run's last draw, a bit per slot
    // Stamps (vka_stamp: unique across every queue's state) of what a state record last changed, so a draw can tell an input it derived from is unchanged without comparing
    // it: the vertex attribute formats and streams, the vertex buffers, each stage's storage buffers, its texture / sampler / image handles, the pushed constants
    uint64_t s_vfmt, s_vbuf, s_ssbo[VKA_NSTAGE], s_tex[VKA_NSTAGE], s_push;
} vka_dstate;
void vka_rt_exec(VkCommandBuffer cb, unsigned op, const void *payload, size_t bytes, vka_dstate *state);
int vka_rt_memory(VkDescriptorBufferInfo *map, VkDescriptorBufferInfo *log);
VkImageView placeholder(uint8_t dim, int storage);
uint64_t vka_stamp(void);   // a new stamp, never 0 and never given twice
void vka_dstate_reset(vka_dstate *d);
int vka_classic_rp(void);   // DM_VK_CLASSIC_RP: the game's passes as VkRenderPasses with imageless framebuffers (vka_draw.c)
VkRenderPass vka_rp_compat(const VkFormat *cf, uint32_t n, VkFormat df, VkFormat sf, uint32_t samples);   // a render pass pipelines of those targets are made against
void vka_rp_refused(VkRenderPass rp, VkResult r);   // the driver refused a whole pipeline made against rp: not given to later pipelines (vka_rplist.h)
void vka_rp_crash_note(uint64_t rp);   // the crash report's line on a render pass being begun (signal handler)
int vka_state_op(vka_dstate *d, uint32_t op, const void *a);   // 1 = a state record, taken
// The submission slots (vka_exec.c mtl_sub_begin): each has a command pool and buffers, its timestamp queries and its descriptor pools (vka_draw.c), and is reused only once
// its last submission is done, so a frame with more submissions than slots waits for its own earlier ones on the GPU (Elden Ring: ~24 a frame against 8 slots before 2026-12-12,
// 13-23 ms a frame in the slot wait). VKA_NSLOT is the most; the slots in use grow from 8 as a frame waits for its own and shrink when idle (vka_subslot.h), up to DM_VK_SUB_SLOTS
#include "vka_subslot.h"
enum { VKA_NSLOT = VKSS_MAX };
// The render pass the draws of a submission go into: opened at a draw, closed by anything that is not a draw or state (vka_rp_end), and by a new SET_RT
void vka_draw_sub_begin(VkCommandBuffer cb, unsigned slot);    // the slot's per-draw descriptor sets are free again (its last fence is done)
VkDescriptorSet vka_draw_set_alloc(VkDescriptorSetLayout layout);   // valid until this submission slot is reset
void vka_draw_slot_release(unsigned slot);   // the slot is given back (its last fence is done): its descriptor pools are destroyed
void vka_hostmem_cmdbuf_gone(int64_t n);     // command buffers freed with a retired slot's command pool (vka_hostmem.c VKO_CMDBUF)
void vka_pso_trim(void);   // called by the replay thread between submissions
void vka_rp_end_at(const char *file, int line);
#define vka_rp_end() vka_rp_end_at(__FILE_NAME__, __LINE__)   // the site is counted when the next pass reopens the same targets (vka_rp_bar_stats)
int vka_rp_split_ok(const p_set_rt *rt, int has_rt);
void vka_draw_cb_switch(VkCommandBuffer cb);
void vka_compute_push_invalidate(void);
int vka_tpu_ndsr(uint64_t key, uint64_t weights, VkCommandBuffer cb, VkImageView in, VkImageLayout li, VkImageView out, VkImageLayout lo, int store, uint32_t gx, uint32_t gy,
                 const uint32_t c24[32], const int rc[8], uint32_t iw, uint32_t ih);   // agl's NDSR network on the phone's NPU (vka_tpu.c); 0: not done this frame
void vka_dyn_invalidate(void);                       // the draws' dynamic state is set again in full at the next draw (another pipeline was bound)
int vka_pass_keep(void);                             // DM_VK_PASS_KEEP=0: a SET_RT ends the pass, as before
void vka_rp_set_rt(const p_set_rt *rt);              // OP_SET_RT while a pass stays open: notes a continuation of the same targets
void vka_ub_flush(void);
int vka_rp_ub_defer(uint64_t dst, uint64_t n, const void *data);   // OP_UPDATE_UB while a pass is open: 1 = kept for the pass's UBOs and flushed at vka_rp_end
int vka_rp_open_for(const p_set_rt *rt, int has_rt);   // a pass is open over these targets
int vka_rp_on(void);                                 // a pass is open
int vka_mesh_on(void);                               // VK_EXT_mesh_shader is on (and its draws are not drawn through compute)
int vka_cpu_read(uint64_t addr, void *out, size_t n);   // guest bytes as the CPU sees them now (1 = read)
int vka_mdi_gpu(int indexed, uint32_t n, uint32_t stride);   // 1 = an indirect-count multi-draw of n records stride bytes apart is made whole at its first record, its count read by the GPU (vka_draw.c)
int vka_mdx_args(uint64_t ind, VkBuffer *b, VkDeviceSize *o);   // an indirect mesh draw's {x, y, z} arguments: its record's {count, 1, 1} copy (vka_exec.c)
int vka_qdx_args(uint64_t ind, VkBuffer *b, VkDeviceSize *o);   // an indirect quad draw's converted VkDrawIndexedIndirectCommand copy (vka_exec.c)
VkBuffer vka_qdx_ib(void);                                      // shared quad index buffer {4q+0, 4q+1, 4q+2, 4q+0, 4q+2, 4q+3} (vka_exec.c)
int vka_rp_depth(uint32_t *w, uint32_t *h);   // the open pass has a depth / stencil attachment (*w, *h: its render area)
void vka_rp_zstats(char *b, size_t n);   // DM_VK_PARTLOG: the depth state of the part's draws into depth targets, then reset (vka_draw.c)
void vka_rp_note_ts(void);                 // a timestamp recorded (inside the open pass or not: counted when one is open)
int vka_rp_game_barrier(uint32_t bits);                // a game barrier (OP_BARRIER): 1 = taken inside the open pass (DM_VK_BAR_KEEP), 0 = the caller ends the pass and records a full barrier
void vka_rp_bar_stats(char *b, size_t n, double frames);
uint32_t vka_exec_store_dc(const p_set_rt *rt, int has_rt, uint32_t w, uint32_t h);
uint32_t vka_exec_discard_ahead(const p_set_rt *rt);    // DM_VK_TILE_MEM bit 1: the pass's attachments the game discards before it ends (vka_exec.c)
void vka_tm_discard(const p_set_rt *rt, int32_t index);   // OP_DISCARD (vka_draw.c "Tile memory")
void vka_dc_note_read(vka_img *im, VkImageAspectFlags asp);
void vka_dc_note_clear(vka_img *im, VkImageAspectFlags asp, int whole);
void vka_dc_pfb_hit(vka_img *im, uint64_t frame);
void vka_rp_synced(void);                            // a full barrier ran outside vka_rp_end (no pending pass writes await vertex stages)
void vka_rp_prep_clear(const p_set_rt *rt, int has_rt, int ci); // before a clear of these targets (ci: colour index, -1 depth / stencil): a pass or pending clears of other targets end (DM_VK_PM_CLEAR: not a pass the target is an attachment of)
// A clear of a bound target: everything the clear outside a pass needs (vka_clear_outside, vka_exec.c), and the value for the attachment inside one
typedef struct { int ci; vka_img *im; VkFormat fmt; VkImageAspectFlags asp; uint32_t lv, l0, nl; VkRect2D rc; int whole; VkClearValue out, in; } vka_pclear;
void vka_tex_cleared(vka_img *im, VkImageAspectFlags aspects, uint32_t level, uint32_t layer, uint32_t layers);
void vka_clear_outside(const vka_pclear *c);         // the clear on the image, outside any pass, then a barrier
// A clear of bound target c->ci (< 0: depth / stencil) into the render pass over those targets: an open one takes it as vkCmdClearAttachments; with none open it waits for
// the next draw's pass (loadOp CLEAR), or is done outside when anything else comes first (vka_rp_end). 0 = not taken: the caller ends the pass and clears outside
int vka_rp_clear(const p_set_rt *rt, int has_rt, const vka_dstate *d, const vka_pclear *c);
void vka_draw(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di);
void vka_dispatch(vka_dstate *d, const p_dispatch *dp);
int vka_pm_dispatch(vka_dstate *d, const p_dispatch *dp);   // DM_VK_PM_DISPATCH: a dispatch with a pass open taken without ending it (1)
void vka_pm_op(uint32_t op);   // every op while such dispatches are kept: one their checks do not cover ends the pass first
// Whether the game is a Switch 2 one (NVN2: its compute reads the group counts at c0 + DMSH_C0_DISPATCH_NVN2): dm_sdk_ounce() unless set (the replayer sets it from the capture)
int vka_nvn2(void);
void vka_set_nvn2(int on);
// The GOB order (nvn_texdesc.gob_order, nvn_deswizzle.h) of a texture the replay makes itself with no game texture to take it from: the order nvnTextureInitialize gives a texture
// whose builder names no device (hle_nvn.c), the Switch 2's for an NVN2 game and the X1's otherwise. A texture made from a game's one takes that texture's order instead
static inline uint16_t vka_gob_order(void) { return (uint16_t)(vka_nvn2() != 0); }
void vka_draw_force(int on);   // draws on whatever the memory (the selftest, whose memory may be a mapped allocation)
// DM_VK_NANSCAN (vka_nanscan.c): NaN / infinite texels in each pass's float attachments, logged with the pass's shaders
int vka_nan_on(void);
// The command encoder thread (vka_enc.c, DM_VK_ENC): the replay thread's vkCmd* calls into its command buffer, made on a thread of their own
void vka_enc_install(void);                 // vka_dev.c: the vk table's vkCmd* entries go through the encoder
// The game's barriers between compute dispatches (vka_gbar.c): a compute-to-compute barrier instead of a full one where only dispatches follow (DM_VK_BAR_NARROW)
void vka_gbar_install(void);                // vka_dev.c, after vka_enc_install: the vk table's work commands go through it
void vka_gbar_cb(VkCommandBuffer cb);       // the replay's command buffer (a submission's, or a part's)
void vka_gbar_settle(VkCommandBuffer cb);   // before it ends: what is pending, recorded
int vka_gbar_game(VkCommandBuffer cb, uint32_t bits);   // a game barrier outside a draw pass: 1 = taken, 0 = record the full barrier
void vka_gbar_stats(char *b, size_t n, double frames);
void vka_gbar_pass_bar(int on);             // DM_VK_GBAR_PASS: vka_rp_end's attachment barrier (1/0 around it), or its writes left unsynced (-1)
int vka_gbar_pass_on(void);
int vka_gbar_pass_only(VkCommandBuffer cb); // a game barrier outside a pass after synced draw passes only: 1 = dropped
// DM_VK_SUB_BAR (vka_exec.c vka_rp_sub_begin): the submission's start barrier left the vertex stages out; the first pass begin or indirect dispatch recorded into the replay's
// command buffer (vka_gbar.c) first records a barrier from these stages (0 = none owed) to the vertex / indirect stages. A full barrier recorded meanwhile clears it
extern VkPipelineStageFlags vka_sub_vtx_src;
extern uint64_t vka_sub_vtx_made;
void vka_gbar_known(VkCommandBuffer cb);   // a barrier that orders everything before it (but what vka_sub_vtx_src owes): what came before is known
void vka_enc_start(VkCommandBuffer cb);     // after vkBeginCommandBuffer on the replay thread: its calls into cb are deferred (when DM_VK_ENC is on)
void vka_enc_stop(void);                    // before vkEndCommandBuffer / a submit / a pool use: every deferred call made, none deferred from now on
void vka_enc_sync(void);                    // every deferred call made (a direct call that must land in order follows)
int vka_enc_on(void);
int vka_enc_call(void (*fn)(const void *), const void *arg, size_t n);   // fn on the encoder thread in order (1), or 0: encoder off
int vka_enc_part(void (*sub)(const void *), const void *sa, void (*beg)(const void *), const void *ba, size_t n, VkCommandBuffer next);   // a part ends: its submit, then recording goes on in next (0: encoder off)
int vka_enc_part_ring(void);                 // the encoder the next part goes to (its command pool), DM_VK_ENC2
void vka_enc_stats(char *b, size_t n, double frames);   // the replay statistics' line (empty when unused)
int vka_nan_split(vka_img *const *ims, int n);
int vka_nan_probe(uint64_t fs);
void vka_nan_inputs(VkCommandBuffer cb, vka_img *const *ims, const int *binds, const int *tids, int n, uint64_t stats);   // stats: DM_VK_TEX_STATS's fragment shader (level 0 scanned, every input logged), 0 = NaN scan
void vka_rtlog_skip(const p_set_rt *rt, int has_rt, const vka_dstate *d, const char *why);   // DM_VK_RT_LOG: a draw not recorded into a logged pass
int vka_texstats_on(void);   // DM_VK_TEX_STATS (live) is set: the encoder thread stays off
int vka_texstats_probe(uint64_t fs);   // 1 = scan this draw's inputs (DM_VK_TEX_STATS)
int vka_texstats_room(void);   // 1 = a `tex stats:` value line may be logged (counts it)
int vka_texstats_desc_new(uint64_t fs, int bind, int tid);   // 1 = log this input's description (first time for this value of DM_VK_TEX_STATS)
int vka_texstats_table_new(int tid);   // 1 = scan this texture (DM_VK_TEX_STATS): not yet scanned this frame
vka_img *vka_tex_id_img(int id, VkCommandBuffer cb);
int vka_tex_id_sub(int id, VkCommandBuffer cb, vka_img **im, uint32_t *lv0, uint32_t *nlv, uint32_t *l0, uint32_t *nl);   // DM_VK_PASS_BAR=4: the image and levels / layers a texture ID samples
void vka_def_hook(VkCommandBuffer cb);   // DM_VK_PASS_BAR=4/6 (vka_draw.c): a deferred pass-end barrier made before a command other than the next pass (vka_enc.c)
void vka_def_ct_hook(VkCommandBuffer cb);   // DM_VK_PASS_BAR=4/6: before dispatch/transfer (6 leaves g_def intact for passes, vka_ct_hook handles compute/transfer)
void vka_def_clear_full(VkCommandBuffer cb);   // DM_VK_PASS_BAR=6: a full barrier already syncs pending passes
void vka_ct_hook(VkCommandBuffer cb, int kind);    // DM_VK_PASS_BAR=5 (vka_draw.c): the pass ends' compute / transfer barrier before a dispatch or transfer (vka_enc.c)
void vka_ub_carry_flush(void);   // DM_VK_UB_CARRY (vka_draw.c): inline uniform updates carried past their pass, into guest RAM now (no pass open)
void vka_tex_id_dump(int id);
void vka_tex_id_check(int id);                      // DM_VK_NANSCAN: has texture ID id's storage changed since its upload, and does the tracker know
// GPU writes into guest memory, as recorded (vka_tex.c gw_t): textures over them are uploaded with their bytes, or again once they are done
void vka_tex_gw_copy(uint64_t src, uint64_t dst, uint64_t n);
void vka_tex_gw_fill(uint64_t dst, uint64_t n, uint32_t value);
void vka_tex_gw_update(uint64_t dst, uint64_t n, const void *data);
void vka_tex_gw_opaque(uint64_t dst, uint64_t n);   // bytes the host does not know at recording (shader stores, texture → buffer copies)
int vka_tex_gw_read(uint64_t addr, uint64_t n, void *out);   // [addr, addr + n) as the GPU sees it now (guest RAM + pending gw_t writes); out NULL = only whether known (no opaque write)
int vka_tex_gw_read_placed(uint64_t addr, uint64_t n, void *out);   // same as vka_tex_gw_read when caller already proved [addr, addr + n) is in placed guest RAM
void vka_tex_gw_snap_stats(uint64_t *reads, uint64_t *ngw_sum, uint64_t *hits, uint64_t *fast_skip);   // gw_read stats since last call (vka_draw.c uniform buffer snapshots)
int vka_tex_gw_clean_since(uint64_t addr, uint64_t n, uint64_t seq);   // 1 = no GPU write recorded since seq = vka_tex_gw_seq() overlaps [addr, addr + n)
int vka_tex_gml_take(VkDescriptorBufferInfo *bi, unsigned differs);  // a raw global memory write log for one draw or dispatch, read when its submission is done (0 = none free)
void vka_tex_gw_commit(uint64_t fence);
void vka_tex_gw_stats(unsigned long long *skip, unsigned long long *lskip, unsigned long long *scan, unsigned long long *fail, int *ngw_max);   // vka_tex_gw_read's interval test: lock-free skips, locked skips (refilter or DM_VK_RD_GWLOC=0), reads that scanned, fallback tries with the test on, longest pending list
void vka_tex_gw_stats2(unsigned long long *over, unsigned long long *none);   // of the reads that scanned: one whose range a pending write overlaps, one that found no pending write over it
void vka_tex_watch_dispatch(uint64_t key);         // DM_VK_NANSCAN: compute shaders by submission, for the storage watch             // the writes recorded since the last commit belong to this submission
void vka_nan_draw(uint64_t vs, uint64_t fs);
void vka_nan_pass(VkCommandBuffer cb, vka_img *const *ims, const uint32_t *lvs, const uint32_t *l0s, int n);
void vka_draw_peek_commit(uint64_t fence);   // vka_draw.c, DM_VK_SB_PEEK: the storage buffers this submission's draws and dispatches named, logged again at that fence
void vka_rw_pre(VkCommandBuffer cb);         // vka_draw.c, DM_VK_RANGE_WATCH: before a dispatch or transfer (the submission's first takes the bytes before it)
void vka_rw_point(VkCommandBuffer cb, char kind, uint64_t key, uint64_t a, uint64_t b);   // after one: the watched bytes copied for the log
void vka_rw_commit(uint64_t fence);          // the submission's copies, logged once fence is done
void vka_nan_dispatch(VkCommandBuffer cb, uint64_t key, vka_img *const *ims, int n);   // after a dispatch (its writes made visible): its float storage images, as a pass's attachments
void vka_nan_commit(uint64_t fence);
void vka_draw_stats(uint64_t *draws, uint64_t *skipped, uint64_t *dispatches, uint64_t *pipelines);
void vka_draw_run_break(void);   // an instanced run (DM_VK_INSTANCE) is not extended past this point (an occlusion query boundary)
int vka_oq_counting(void);
void vka_oq_draw(void);          // vka_exec.c Occlusion queries: a draw about to be recorded in the open pass (begins a query while counting)
void vka_oq_pass_end(void);      // the open pass ends, or a clear is recorded inside it: its query ends
int vka_is_ndve_key(uint64_t k);

// ---------- Present (vka_present.c) ----------
int vka_origin_ll(void);
int vka_queue_origin_ll(void);   // the submitting queue's raster origin (nvnQueueBuilder flags): the winding flips with it
int vka_depth_zero(void);        // nvnDeviceSetDepthMode NEAR_IS_ZERO (else GL's near = -w)
void vka_present_init(void);
// The overlay's counts (vka_fps.c): each image the present thread handed to the swapchain (shown), the game's own or a generated one; frame generation's state
void vka_fps_note(int shown, int generated);
void vka_fps_fg(int state, int mult);
// Frame generation (vka_framegen.c; LSFG in lsfg/, GPL-3.0-or-later): for the game frame about to be presented (its window texture, crop, period, timeline value and NVN format), the images
// to present before it (gen, at most VKA_FG_MAX, the present takes its own references), how long each image of this frame should stay (hold, seconds; 0 = the game's period)
// and the output period for the window's frame rate (0 = frame generation off). Present thread only
enum { VKA_FG_MAX = 3 };
int vka_fg_frame(uint64_t serial, const int *crop, double period, uint64_t fence, int format, vka_img **gen, double *hold, double *out_period, double game_t, double acquire_wait, double game_wait);   // game_t: when the frame had every submission on the queue (seconds, CLOCK_MONOTONIC; 0 = unknown)
// DM_LSFG_FRAG (vka_framegen.c): generated frame src is drawn by the present with the generate pass's set. base (DM_LSFG_TILES; VK_NULL_HANDLE: none): the game frame
// (the chain's input, RGBA8, GENERAL) drawn first, then the generate pass only over the n rectangles r {x, y, w, h} in src's pixels. 0: src is not left to the present
typedef struct { VkDescriptorSet set; VkImageView base; int n; const int (*r)[4]; } vka_fg_draw;
int vka_fg_frag_set(const vka_img *src, vka_fg_draw *out);
void vka_present_picture_size(int cw, int ch, int *pw, int *ph);   // vka_present.c: the size in swapchain pixels a crop is shown at, 0 x 0 without a swapchain (present thread)
uint64_t vka_refresh_ns(void);   // vka_present.c: the panel's refresh period in ns from display timing, 0 when not known (present thread)
// vka_meminv.c (DM_VK_MEM_INVENTORY): one frame's GPU accesses to guest memory and its render passes, logged. Callers test vka_meminv_on first
enum { MI_W_COPY, MI_W_FILL, MI_W_UPDATE, MI_W_OPAQUE, MI_R_UB_IN, MI_R_UB_COPY, MI_R_SSBO, MI_RW_SSBO, MI_R_VB, MI_R_IB, MI_GMEM, MI_N };   // (MI_W_* in vka_tex.c gw_add's order)
extern _Atomic int vka_meminv_on;
void vka_meminv_note(int kind, uint64_t addr, uint64_t n);
void vka_meminv_pass(uint32_t w, uint32_t h, uint32_t layers, uint32_t samples, int n, const VkRenderingAttachmentInfo *ca, const VkFormat *cf, vka_img *const *im,
                     const VkRenderingAttachmentInfo *ds, VkFormat df);
void vka_meminv_frame(uint64_t f);
#include "vka_tf.h"   // NVN transform feedback (vka_tf.c)
