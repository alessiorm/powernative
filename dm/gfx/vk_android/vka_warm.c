// DM_VK_GPU_WARM=<k|auto> (live, default 0 = off): a little GPU work after each game frame (k thousand steps of an ALU loop, or "auto"/"-1" for adaptive control),
// so the GPU's clock governor (precise_ondemand on the Pixel 10 Pro XL) sees the GPU busier and clocks it up. On PowerVR the replay records a frame and the GPU then
// runs it, one after the other: the GPU idles while the next frame is recorded (~60 % busy) and its clock stays low. Donkey Kong Bananza, Unterebene 10, 960x540,
// live A/B/A (2026-11-12, bcdec/BEFUNDE-SWITCH.md): frame generation (GPU work at the same place) raised the game's own rate 25.6/26.7 -> 28.8 fps.
// The work: one dispatch of a dependent ALU chain (no memory traffic) in its own submission right after the present's (vk-present thread), which itself waits for the
// frame's GPU end; so it runs in the GPU's gap while the next frame is recorded and never lengthens the game's wait on its frame.
// In "auto" (or -1) mode, the controller tracks EMA frame interval, GPU busy time (mtl_gpu_ms) and Start->GPU-End span (vka_floor_span_of): if GPU utilization > 85 %
// or the idle gap < 5 ms (GPU-bound, e.g. Ocarina), warm work drops to 0 immediately; otherwise it fills up to 65 % of (gap - 4 ms), capped at 5.5 ms (~122k steps),
// and backs off if a dispatch fence is still busy or Start->GPU-End span spikes without a matching GPU busy increase.
// The span is only logged. The work must stay well under the recording (~16 ms) or it delays the next frame's GPU start.
// DM_VK_GPU_WARM_SLICES=<n> (live, default 1 = the one dispatch above; up to 64): the frame's warm work as n dispatches of an n-th of the steps, each submitted by the
// vk-warm thread when the one before is done. On PowerVR a compute job and vertex/fragment jobs never run at once (Perfetto gpu.renderstages, Donkey Kong Bananza,
// 2026-11-17, bcdec/DKB-GPU-ZAEHLER-2026-11-17.md): auto's one 12-16 ms dispatch kept the next frame's first submissions waiting 6-9 ms on average. With slices at
// most one is queued, so the game's work waits for one slice at most. A new frame's work replaces what is left of the last one's.
// DM_VK_GPU_WARM_MODE=<m> (live, default 0 = as above: submitted after vkQueuePresentKHR). On the one queue that put the warm behind the present copy, whose submission
// waits for the swapchain image (acquire semaphore) and the frame's timeline value, and the next frame's first parts behind the warm: Echoes of Wisdom handheld auto
// 51 vs off 60 fps (start->GPU end 19 vs 12.6 ms), even a fixed 0.9 ms warm (=20) +7 ms a frame; Ocarina auto 18.9 vs off 24.3 fps (2026-11-22/23). So its place costs, not its size.
// 1: the warm goes to the queue before the present copy, once the frame is done on the GPU (the present's prewait): it no longer waits for the display's image.
// 2: as 1, and as slices (DM_VK_GPU_WARM_SLICES, at least 8) of which none is submitted once the replay has handed a submission over since the frame's warm was posted
//    (vka_dev.c vka_hand_ns): the next frame's work waits for one slice at most. Its log line counts slices placed / skipped and the delay they caused.
// The shader (glslc --target-env=vulkan1.1 -O):
//   layout(local_size_x = 64) in; layout(push_constant) uniform P { uint n; } p; layout(std430, binding = 0) writeonly buffer B { float o; } b;
//   void main() { float x = float(gl_LocalInvocationIndex) * 0.001; for (uint i = 0u; i < p.n; i++) x = fma(x, 0.999, 0.25); if (x < -1.0) b.o = x; }
#if defined(__ANDROID__)
#include "vka.h"

static const uint32_t SPV_WARM[] = {
    0x07230203, 0x00010300, 0x000d000a, 0x0000003b, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e,
    0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0006000f, 0x00000005, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000b, 0x00060010, 0x00000004,
    0x00000011, 0x00000040, 0x00000001, 0x00000001, 0x00040047, 0x0000000b, 0x0000000b, 0x0000001d, 0x00050048, 0x00000019, 0x00000000, 0x00000023,
    0x00000000, 0x00030047, 0x00000019, 0x00000002, 0x00040048, 0x0000002f, 0x00000000, 0x00000019, 0x00050048, 0x0000002f, 0x00000000, 0x00000023,
    0x00000000, 0x00030047, 0x0000002f, 0x00000002, 0x00040047, 0x00000031, 0x00000022, 0x00000000, 0x00040047, 0x00000031, 0x00000021, 0x00000000,
    0x00040047, 0x00000038, 0x0000000b, 0x00000019, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020,
    0x00040015, 0x00000009, 0x00000020, 0x00000000, 0x00040020, 0x0000000a, 0x00000001, 0x00000009, 0x0004003b, 0x0000000a, 0x0000000b, 0x00000001,
    0x0004002b, 0x00000006, 0x0000000e, 0x3a83126f, 0x0004002b, 0x00000009, 0x00000012, 0x00000000, 0x0003001e, 0x00000019, 0x00000009, 0x00040020,
    0x0000001a, 0x00000009, 0x00000019, 0x0004003b, 0x0000001a, 0x0000001b, 0x00000009, 0x00040015, 0x0000001c, 0x00000020, 0x00000001, 0x0004002b,
    0x0000001c, 0x0000001d, 0x00000000, 0x00040020, 0x0000001e, 0x00000009, 0x00000009, 0x00020014, 0x00000021, 0x0004002b, 0x00000006, 0x00000024,
    0x3f7fbe77, 0x0004002b, 0x00000006, 0x00000025, 0x3e800000, 0x0004002b, 0x0000001c, 0x00000028, 0x00000001, 0x0004002b, 0x00000006, 0x0000002b,
    0xbf800000, 0x0003001e, 0x0000002f, 0x00000006, 0x00040020, 0x00000030, 0x0000000c, 0x0000002f, 0x0004003b, 0x00000030, 0x00000031, 0x0000000c,
    0x00040020, 0x00000033, 0x0000000c, 0x00000006, 0x00040017, 0x00000035, 0x00000009, 0x00000003, 0x0004002b, 0x00000009, 0x00000036, 0x00000040,
    0x0004002b, 0x00000009, 0x00000037, 0x00000001, 0x0006002c, 0x00000035, 0x00000038, 0x00000036, 0x00000037, 0x00000037, 0x00050036, 0x00000002,
    0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003d, 0x00000009, 0x0000000c, 0x0000000b, 0x00040070, 0x00000006, 0x0000000d,
    0x0000000c, 0x00050085, 0x00000006, 0x0000000f, 0x0000000d, 0x0000000e, 0x000200f9, 0x00000013, 0x000200f8, 0x00000013, 0x000700f5, 0x00000006,
    0x0000003a, 0x0000000f, 0x00000005, 0x00000026, 0x00000014, 0x000700f5, 0x00000009, 0x00000039, 0x00000012, 0x00000005, 0x00000029, 0x00000014,
    0x00050041, 0x0000001e, 0x0000001f, 0x0000001b, 0x0000001d, 0x0004003d, 0x00000009, 0x00000020, 0x0000001f, 0x000500b0, 0x00000021, 0x00000022,
    0x00000039, 0x00000020, 0x000400f6, 0x00000015, 0x00000014, 0x00000000, 0x000400fa, 0x00000022, 0x00000014, 0x00000015, 0x000200f8, 0x00000014,
    0x0008000c, 0x00000006, 0x00000026, 0x00000001, 0x00000032, 0x0000003a, 0x00000024, 0x00000025, 0x00050080, 0x00000009, 0x00000029, 0x00000039,
    0x00000028, 0x000200f9, 0x00000013, 0x000200f8, 0x00000015, 0x000500b8, 0x00000021, 0x0000002c, 0x0000003a, 0x0000002b, 0x000300f7, 0x0000002e,
    0x00000000, 0x000400fa, 0x0000002c, 0x0000002d, 0x0000002e, 0x000200f8, 0x0000002d, 0x00050041, 0x00000033, 0x00000034, 0x00000031, 0x0000001d,
    0x0003003e, 0x00000034, 0x0000003a, 0x000200f9, 0x0000002e, 0x000200f8, 0x0000002e, 0x000100fd, 0x00010038,
};
enum { WN = 4, WGROUPS = 32 };
static struct {
    int state;   // 0 not tried, 1 ready, -1 failed
    VkDescriptorSetLayout dsl; VkPipelineLayout lay; VkPipeline p; VkBuffer buf; VkDeviceMemory mem; VkQueryPool qp; VkCommandPool pool;
    VkCommandBuffer cb[WN]; VkFence f[WN]; int used[WN]; unsigned k; uint32_t n; uint64_t calls; double us_sum; int us_n;
    PFN_vkCmdResetQueryPool reset; PFN_vkCmdWriteTimestamp ts; PFN_vkGetQueryPoolResults get;
    uint64_t last_ns, last_g, auto_ticks;
    double ema_frame_ms, ema_gpu_ms, ema_span_ms, prev_span_ms, prev_gpu_ms, last_util, last_gap_ms;
    int cur_k, cooldown, auto_active;
} W;

static int warm_init(void) {   // the present thread, at first use
    W.state = -1;
    if (!V.push_desc || V.props.limits.timestampPeriod <= 0) { VRED("GPU warm: needs push descriptors and timestamps: off"); return 0; }
    W.reset = (PFN_vkCmdResetQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCmdResetQueryPool"); W.ts = (PFN_vkCmdWriteTimestamp)vk.vkGetDeviceProcAddr(V.dev, "vkCmdWriteTimestamp");
    W.get = (PFN_vkGetQueryPoolResults)vk.vkGetDeviceProcAddr(V.dev, "vkGetQueryPoolResults");
    PFN_vkCreateQueryPool cq = (PFN_vkCreateQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCreateQueryPool");
    if (!W.reset || !W.ts || !W.get || !cq) { VRED("GPU warm: no query functions: off"); return 0; }
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 1, .pBindings = &b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4};
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &W.dsl);
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &W.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &W.lay);
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof SPV_WARM, .pCode = SPV_WARM}; VkShaderModule m = VK_NULL_HANDLE;
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                      .module = m, .pName = "main"}, .layout = W.lay};
    if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &W.p);
    if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 256, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    if (!r) r = vk.vkCreateBuffer(V.dev, &bi, NULL, &W.buf);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetBufferMemoryRequirements(V.dev, W.buf, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &W.mem);
    if (!r) r = vk.vkBindBufferMemory(V.dev, W.buf, W.mem, 0);
    VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 * WN};
    if (!r) r = cq(V.dev, &qi, NULL, &W.qp);
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf};
    if (!r) r = vk.vkCreateCommandPool(V.dev, &pi, NULL, &W.pool);
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = W.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = WN};
    if (!r) r = vk.vkAllocateCommandBuffers(V.dev, &cai, W.cb);
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    for (int i = 0; i < WN && !r; i++) r = vk.vkCreateFence(V.dev, &fi, NULL, &W.f[i]);
    if (r) { VRED("GPU warm: setup %d: off", r); return 0; }
    W.n = 4096; W.state = 1; return 1;
}

uint64_t vka_frame(void);
double mtl_gpu_ms(uint64_t f);
uint64_t vka_floor_span_of(uint64_t frame);
uint64_t now_ns(void);

static int warm_parse_mode(int *is_auto) {
    char buf[32];
    if (!vka_env_str("DM_VK_GPU_WARM", buf, sizeof buf) || !buf[0]) { *is_auto = 0; return 0; }
    if (!strcmp(buf, "auto") || !strcmp(buf, "AUTO")) { *is_auto = 1; return -1; }
    int v = atoi(buf);
    if (v < 0) { *is_auto = 1; return -1; }
    *is_auto = 0;
    return v;
}

int vka_warm_mode(void) {   // DM_VK_GPU_WARM_MODE: defaults to 2 (yield slices before present copy) for auto so warm never blocks the next frame, else 0
    char buf[32];
    if (vka_env_str("DM_VK_GPU_WARM_MODE", buf, sizeof buf) && buf[0]) return atoi(buf);
    int is_auto = 0;
    warm_parse_mode(&is_auto);
    return is_auto ? 2 : 0;
}

static int warm_auto_update(void) {
    uint64_t t = now_ns();
    if (W.last_ns) {
        double dt_ms = (double)(t - W.last_ns) / 1e6;
        if (dt_ms < 4.0) dt_ms = 4.0;
        if (dt_ms > 200.0) dt_ms = 200.0;
        W.ema_frame_ms = W.ema_frame_ms > 0.0 ? W.ema_frame_ms * 0.875 + dt_ms * 0.125 : dt_ms;
    }
    W.last_ns = t;

    uint64_t f = vka_frame();
    for (uint64_t off = 2; off <= 13 && f >= off; off++) {
        uint64_t g = f - off;
        if (g <= W.last_g) break;
        double gpu_ms = mtl_gpu_ms(g);
        if (gpu_ms > 0.0) {
            uint64_t span_ns = vka_floor_span_of(g);
            double span_ms = span_ns ? (double)span_ns / 1e6 : 0.0;
            W.prev_gpu_ms = W.ema_gpu_ms;
            W.prev_span_ms = W.ema_span_ms;
            W.ema_gpu_ms = W.ema_gpu_ms > 0.0 ? W.ema_gpu_ms * 0.75 + gpu_ms * 0.25 : gpu_ms;
            if (span_ms > 0.0)
                W.ema_span_ms = W.ema_span_ms > 0.0 ? W.ema_span_ms * 0.75 + span_ms * 0.25 : span_ms;
            W.last_g = g;
            break;
        }
    }

    if (W.ema_frame_ms <= 0.0 || W.ema_gpu_ms <= 0.0) {
        W.cur_k = 0;
        W.last_util = 0.0;
        W.last_gap_ms = 0.0;
        return 0;
    }

    double util = W.ema_gpu_ms / W.ema_frame_ms;
    double gap_ms = W.ema_frame_ms - W.ema_gpu_ms;
    W.last_util = util;
    W.last_gap_ms = gap_ms;

    int target_k = 0;
    int push = 0;
    if (util <= 0.85 && gap_ms >= 5.0) {
        push = (W.ema_span_ms > 32.5 && gap_ms >= 12.0) || (W.ema_frame_ms > 38.0 && gap_ms >= 16.0);
        double scale = push ? 0.78 : 0.65, cap_ms = push ? 13.5 : 5.5;
        int cap_k = push ? 300 : 150;
        double target_warm_ms = (gap_ms - 4.0) * scale;
        if (target_warm_ms > cap_ms) target_warm_ms = cap_ms;
        if (target_warm_ms > 0.0) {
            target_k = (int)(target_warm_ms * (100.0 / 4.5));
            if (target_k > cap_k) target_k = cap_k;
        }
    }

    if (target_k == 0) {
        W.cur_k = 0;
        return 0;
    }
    if (W.cooldown > 0) {
        W.cooldown--;
    } else if (W.cur_k > 0 && W.prev_span_ms > 0.0 && W.ema_span_ms > W.prev_span_ms + 3.0 && W.ema_gpu_ms <= W.prev_gpu_ms + 1.5) {
        W.cur_k = (W.cur_k * 3) / 4;
        W.cooldown = 10;
    } else {
        int diff = target_k - W.cur_k;
        if (diff > 15) diff = 15;
        if (diff < -25) diff = -25;
        W.cur_k += diff;
    }
    if (W.cur_k < 0) W.cur_k = 0;
    return W.cur_k;
}

// The vk-warm thread (DM_VK_GPU_WARM_SLICES > 1): its own command pool, buffer and fence (the present thread keeps W.pool)
static struct { pthread_mutex_t mu; pthread_cond_t cv; int started; uint64_t gen, post_ns; uint32_t n; int ns, yield; } S = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER};
static void *slice_main(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk-warm");
    VkCommandPool pool = VK_NULL_HANDLE; VkCommandBuffer cb = VK_NULL_HANDLE; VkFence f = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf};
    VkResult r = vk.vkCreateCommandPool(V.dev, &pi, NULL, &pool);
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    if (!r) r = vk.vkAllocateCommandBuffers(V.dev, &cai, &cb);
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (!r) r = vk.vkCreateFence(V.dev, &fi, NULL, &f);
    if (r) { VRED("GPU warm slices: setup %d: off", r); W.state = -1; return NULL; }
    uint64_t gen = 0, frames = 0, done = 0, cut = 0, skip = 0, hit = 0, d_sum = 0, d_max = 0;   // skip/hit/d_*: DM_VK_GPU_WARM_MODE=2 (yield)
    uint64_t vka_hand_ns(void);
    for (;;) {
        pthread_mutex_lock(&S.mu);
        while (S.gen == gen) pthread_cond_wait(&S.cv, &S.mu);
        gen = S.gen; uint32_t n = S.n; int ns = S.ns, yield = S.yield; uint64_t post = S.post_ns;
        pthread_mutex_unlock(&S.mu);
        int s = 0;
        for (; s < ns && !r; s++) {
            if (yield && vka_hand_ns() > post) { skip += (uint64_t)(ns - s); break; }   // the game's next work is handed over: no slice in front of it
            VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            vk.vkBeginCommandBuffer(cb, &bi);
            vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, W.p);
            VkDescriptorBufferInfo dbi = {W.buf, 0, VK_WHOLE_SIZE};
            VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi};
            vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, W.lay, 0, 1, &wr);
            vk.vkCmdPushConstants(cb, W.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &n);
            vk.vkCmdDispatch(cb, WGROUPS, 1, 1);
            vk.vkEndCommandBuffer(cb);
            VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
            pthread_mutex_lock(&V.qmu);
            { void vka_gp_foreign(const char *); vka_gp_foreign("GPU warm"); }   // (DM_VK_GPUPROF timeline)
            uint64_t t_sub = now_ns();
            r = vka_hung() ? VK_ERROR_DEVICE_LOST : vk.vkQueueSubmit(V.q, 1, &si, f);
            pthread_mutex_unlock(&V.qmu);
            if (r) break;
            while ((r = vk.vkWaitForFences(V.dev, 1, &f, VK_TRUE, 500000000ull)) == VK_TIMEOUT && !vka_hung()) {}   // (the command buffer and the fence are free again only then)
            if (!r) r = vk.vkResetFences(V.dev, 1, &f);
            done++;
            { uint64_t h = vka_hand_ns(), td = now_ns();   // work handed over while this slice was queued or ran waited for it at most this long (CPU-seen fence end)
              if (yield && h > t_sub && td > h) { hit++; d_sum += td - h; if (td - h > d_max) d_max = td - h; } }
            pthread_mutex_lock(&S.mu); int newer = S.gen != gen; pthread_mutex_unlock(&S.mu);
            if (newer) { cut += (uint64_t)(ns - s - 1); break; }   // the next frame's work is here: what is left of this one's is dropped
        }
        if (r) { VRED("GPU warm slices: %d: off", r); W.state = -1; return NULL; }
        if (++frames % 300 == 1) VLOG("GPU warm slices (DM_VK_GPU_WARM_SLICES=%d, %u steps each, mode %d): frame %llu, %llu slices done, %llu dropped for a newer frame, "
                                      "%llu skipped for the game's work, %llu ran into it (delay %.2f ms on average, %.2f at most) so far",
                                      ns, n, yield ? 2 : vka_warm_mode(), (unsigned long long)frames, (unsigned long long)done, (unsigned long long)cut,
                                      (unsigned long long)skip, (unsigned long long)hit, hit ? d_sum / 1e6 / hit : 0.0, d_max / 1e6);
    }
}
static int slices_post(uint32_t n, int ns, int yield) {   // the present thread; 0: no thread (the one dispatch instead)
    pthread_mutex_lock(&S.mu);
    if (!S.started) { pthread_t th; if (pthread_create(&th, NULL, slice_main, NULL)) { pthread_mutex_unlock(&S.mu); VRED_ONCE("GPU warm slices: no thread: one dispatch"); return 0; } pthread_detach(th); S.started = 1; }
    S.n = n / (uint32_t)ns; S.ns = ns; S.yield = yield; S.post_ns = now_ns(); S.gen++;
    pthread_cond_signal(&S.cv);
    pthread_mutex_unlock(&S.mu);
    return 1;
}

void vka_warm_frame(void) {   // the present thread: after a game frame's present (DM_VK_GPU_WARM_MODE=0) or before its copy (1, 2)
    int is_auto = 0;
    int kilo = warm_parse_mode(&is_auto);
    if (!is_auto) {
        W.cur_k = 0; W.cooldown = 0; W.auto_ticks = 0; W.auto_active = 0;
        if (kilo <= 0) return;
    } else {
        kilo = warm_auto_update();
        W.auto_ticks++;
        int active = kilo > 0;
        if (!active) {
            if (W.auto_ticks % 300 == 1 || W.auto_active)
                VLOG("GPU warm (DM_VK_GPU_WARM=auto): paused (k=0, frame %.1f ms, gpu %.1f ms, util %.0f%%, gap %.1f ms)",
                     W.ema_frame_ms, W.ema_gpu_ms, W.last_util * 100.0, W.last_gap_ms);
            W.auto_active = 0;
            return;
        }
        W.auto_active = 1;
    }
    if (W.state < 0 || (!W.state && !warm_init())) return;
    W.n = (uint32_t)(kilo > 5000 ? 5000 : kilo) * 1000u;
    int ns = VKA_ENV("DM_VK_GPU_WARM_SLICES", 1), yield = vka_warm_mode() >= 2;
    if (yield && ns < 8) ns = 8;
    if (ns > 1 && slices_post(W.n, ns > 64 ? 64 : ns, yield)) return;
    unsigned k = W.k % WN;
    if (vk.vkGetFenceStatus(V.dev, W.f[k]) != VK_SUCCESS) {   // that slot's dispatch still runs: skip this frame rather than wait on the present thread
        if (is_auto) { W.cur_k /= 2; W.cooldown = 15; }
        return;
    }
    W.k++;
    if (W.used[k]) {   // its last dispatch is done: its span for the log (an upper bound: it includes waiting behind the present's copy)
        uint64_t t[2] = {0, 0};
        if (!W.get(V.dev, W.qp, 2 * k, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) && t[1] > t[0]) { W.us_sum += (t[1] - t[0]) * (double)V.props.limits.timestampPeriod / 1000.0; W.us_n++; }
    }
    VkCommandBuffer cb = W.cb[k];
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vk.vkBeginCommandBuffer(cb, &bi);
    W.reset(cb, W.qp, 2 * k, 2);
    W.ts(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, W.qp, 2 * k);
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, W.p);
    VkDescriptorBufferInfo dbi = {W.buf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi};
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, W.lay, 0, 1, &wr);
    vk.vkCmdPushConstants(cb, W.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &W.n);
    vk.vkCmdDispatch(cb, WGROUPS, 1, 1);
    W.ts(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, W.qp, 2 * k + 1);
    vk.vkEndCommandBuffer(cb);
    vk.vkResetFences(V.dev, 1, &W.f[k]);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    pthread_mutex_lock(&V.qmu);
    { void vka_gp_foreign(const char *); vka_gp_foreign("GPU warm"); }   // (DM_VK_GPUPROF timeline)
    VkResult r = vka_hung() ? VK_ERROR_DEVICE_LOST : vk.vkQueueSubmit(V.q, 1, &si, W.f[k]);
    pthread_mutex_unlock(&V.qmu);
    if (r) { VRED("GPU warm: submit %d: off", r); W.state = -1; return; }
    W.used[k] = 1;
    if (++W.calls % 300 == 1 || W.calls < 4) {
        if (is_auto)
            VLOG("GPU warm (DM_VK_GPU_WARM=auto: k=%d / %u steps, frame %.1f ms, gpu %.1f ms, util %.0f%%, gap %.1f ms, span %.1f ms): dispatch %llu, its span %.0f us on average (with the wait behind the present)",
                 kilo, W.n, W.ema_frame_ms, W.ema_gpu_ms, W.last_util * 100.0, W.last_gap_ms, W.ema_span_ms, (unsigned long long)W.calls, W.us_n ? W.us_sum / W.us_n : 0.0);
        else
            VLOG("GPU warm (DM_VK_GPU_WARM=%d: %u loop steps): dispatch %llu, its span %.0f us on average (with the wait behind the present)", kilo, W.n, (unsigned long long)W.calls, W.us_n ? W.us_sum / W.us_n : 0.0);
    }
    if (W.calls % 300 == 0) { W.us_sum = 0; W.us_n = 0; }
}
#endif
