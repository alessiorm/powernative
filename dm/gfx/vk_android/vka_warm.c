// DM_VK_GPU_WARM=<k> (live, default 0 = off): a little GPU work after each game frame (k thousand steps of an ALU loop), so the GPU's clock governor (precise_ondemand on the Pixel 10 Pro XL) sees the GPU
// busier and clocks it up. On PowerVR the replay records a frame and the GPU then runs it, one after the other: the GPU idles while the next frame is recorded (~60 % busy)
// and its clock stays low. Donkey Kong Bananza, Unterebene 10, 960x540, live A/B/A (2026-11-12, bcdec/BEFUNDE-SWITCH.md): frame generation (GPU work at the same
// place) raised the game's own rate 25.6/26.7 -> 28.8 fps.
// The work: one dispatch of a dependent ALU chain (no memory traffic) in its own submission right after the present's (vk-present thread), which itself waits for the
// frame's GPU end; so it runs in the GPU's gap while the next frame is recorded and never lengthens the game's wait on its frame. A fixed amount of work, not a time:
// the first version aimed at a length in us from two timestamps, but on PowerVR their span includes the wait behind the present's copy (4-5 ms with 64 loop steps), so
// the loop shrank to nothing at 2000/4000 us and grew to 111k-333k steps at 8000 (+2.9 fps, GPU busy 25.0 -> 20.7 ms, the GPU at 1094 MHz 72 % against ~30 %).
// The span is only logged. The work must stay well under the recording (~16 ms) or it delays the next frame's GPU start.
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

void vka_warm_frame(void) {   // the present thread, after a game frame's present
    int kilo = VKA_ENV("DM_VK_GPU_WARM", 0);
    if (kilo <= 0 || W.state < 0 || (!W.state && !warm_init())) return;
    W.n = (uint32_t)(kilo > 5000 ? 5000 : kilo) * 1000u;
    unsigned k = W.k % WN;
    if (vk.vkGetFenceStatus(V.dev, W.f[k]) != VK_SUCCESS) return;   // that slot's dispatch still runs: skip this frame rather than wait on the present thread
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
    VkResult r = vka_hung() ? VK_ERROR_DEVICE_LOST : vk.vkQueueSubmit(V.q, 1, &si, W.f[k]);
    pthread_mutex_unlock(&V.qmu);
    if (r) { VRED("GPU warm: submit %d: off", r); W.state = -1; return; }
    W.used[k] = 1;
    if (++W.calls % 300 == 1 || W.calls < 4)
        VLOG("GPU warm (DM_VK_GPU_WARM=%d: %u loop steps): dispatch %llu, its span %.0f us on average (with the wait behind the present)", kilo, W.n, (unsigned long long)W.calls, W.us_n ? W.us_sum / W.us_n : 0.0);
    if (W.calls % 300 == 0) { W.us_sum = 0; W.us_n = 0; }
}
#endif
