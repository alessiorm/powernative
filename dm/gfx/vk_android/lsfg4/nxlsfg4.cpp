// SPDX-License-Identifier: GPL-3.0-only
// See nxlsfg4.h. LSFG4-VK calls Vulkan by its global names; here those names are this file's own pointers, loaded from the replay's device, so its sources stay unchanged
#define VK_NO_PROTOTYPES 1
#include "nxlsfg4.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>

#define INSTANCE_FNS(X) \
    X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceFeatures2) X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceQueueFamilyProperties)
#define DEVICE_FNS(X) \
    X(vkAllocateCommandBuffers) X(vkAllocateDescriptorSets) X(vkAllocateMemory) X(vkBeginCommandBuffer) X(vkBindBufferMemory) X(vkBindImageMemory) X(vkCmdBindDescriptorSets) \
    X(vkCmdBindPipeline) X(vkCmdClearColorImage) X(vkCmdDispatch) X(vkCmdPipelineBarrier) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkCreateBuffer) X(vkCreateCommandPool) \
    X(vkCreateDescriptorPool) X(vkCreateDescriptorSetLayout) X(vkCreateFence) X(vkCreateImageView) X(vkCreatePipelineLayout) X(vkCreateQueryPool) X(vkCreateSampler) \
    X(vkCreateShaderModule) X(vkDestroyBuffer) X(vkDestroyCommandPool) X(vkDestroyDescriptorPool) X(vkDestroyDescriptorSetLayout) X(vkDestroyFence) X(vkDestroyImage) \
    X(vkDestroyImageView) X(vkDestroyPipeline) X(vkDestroyPipelineLayout) X(vkDestroyQueryPool) X(vkDestroySampler) X(vkDestroyShaderModule) X(vkEndCommandBuffer) X(vkFreeMemory) \
    X(vkGetBufferMemoryRequirements) X(vkGetImageMemoryRequirements) X(vkGetQueryPoolResults) X(vkMapMemory) X(vkQueueSubmit) X(vkUnmapMemory) X(vkUpdateDescriptorSets) \
    X(vkWaitForFences)
#define DECL(f) static PFN_##f f;
INSTANCE_FNS(DECL) DEVICE_FNS(DECL)
#undef DECL
static PFN_vkCreateImage real_create_image;
static PFN_vkCreateComputePipelines real_create_pipelines;
static VkPipelineCache g_cache;
static VkExtent2D g_probe;   // images of this size can be copied from (nxlsfg4_probe): the library makes none so

enum { TIMED_FRAME = 120 };
static VkResult VKAPI_CALL vkCreateImage(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *out) {
    VkImageCreateInfo c = *ci;
    if (c.format == VK_FORMAT_R8G8B8A8_UNORM && c.extent.width == g_probe.width && c.extent.height == g_probe.height) c.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    return real_create_image(d, &c, a, out);
}
static VkResult VKAPI_CALL vkCreateComputePipelines(VkDevice d, VkPipelineCache, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *out) {
    return real_create_pipelines(d, g_cache, n, ci, a, out);
}

#include "session.cpp"   // LSFG4-VK's; the executor under its Session is used directly: the pacer picks the number of generated frames frame by frame, a Session's is fixed

struct nxlsfg4 {
    std::unique_ptr<fg4::Executor> e;
    int probe = -1, bank = 1;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueryPool timer = VK_NULL_HANDLE;
    uint32_t frames = 0; bool timed = false;
    ~nxlsfg4() { if (timer) vkDestroyQueryPool(dev, timer, nullptr); }
};

static bool load(const nxlsfg4_info &i) {
    bool ok = true;
#define LOAD(f) ok &= (f = (PFN_##f)i.gipa(i.inst, #f)) != nullptr;
    INSTANCE_FNS(LOAD)
#undef LOAD
#define LOAD(f) ok &= (f = (PFN_##f)i.gdpa(i.dev, #f)) != nullptr;
    DEVICE_FNS(LOAD)
#undef LOAD
    ok &= (real_create_image = (PFN_vkCreateImage)i.gdpa(i.dev, "vkCreateImage")) != nullptr;
    ok &= (real_create_pipelines = (PFN_vkCreateComputePipelines)i.gdpa(i.dev, "vkCreateComputePipelines")) != nullptr;
    g_cache = i.cache;
    return ok;
}

static std::vector<uint8_t> read_dll(const char *path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    const std::streamoff n = f ? std::streamoff(f.tellg()) : 0;
    std::vector<uint8_t> dll(n > 0 && uint64_t(n) <= ff4::maxFileBytes ? size_t(n) : 0);
    f.seekg(0);
    if (dll.empty() || !f.read((char *)dll.data(), n)) throw std::runtime_error("Lossless.dll cannot be read");
    return dll;
}
int nxlsfg4_accepts(const char *path) {
    try { return ff4::accepts(read_dll(path)); } catch (const std::exception &) { return 0; }
}
nxlsfg4 *nxlsfg4_new(const nxlsfg4_info *i, char *err, int errn) {
    try {
        if (!load(*i)) throw std::runtime_error("a Vulkan function is missing");
        if (!ff4::supports(i->pd)) throw std::runtime_error("the GPU lacks a feature LSFG 4.0 needs");
        const auto dll = read_dll(i->dll);
        if (!ff4::accepts(dll)) throw std::runtime_error("this Lossless.dll has no LSFG 4.0 model this build knows (Lossless Scaling 3.3 is needed)");
        const float least = 129.0f / (float)std::min(i->ext.width, i->ext.height);   // the model needs 128 pixels on the short side
        auto s = std::make_unique<nxlsfg4>();
        ff4::Device d{i->pd, i->dev};
        d.pyramidMode = i->tiled ? ff4::PyramidMode::tiled : ff4::PyramidMode::automatic;   // (without a queue to measure on: the DLL's own where the GPU can run it)
        d.probeQueue = i->queue; d.probeFamily = i->family;
        VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(i->pd, &props);
        d.mixedWeightDots = i->fp16 && props.vendorID != 0x1010 && ff4::supportsMixedPrecision(i->pd);   // PowerVR (Pixel 10, driver 26.1): 96 ms with, 65 without at 2404x1080
        s->e = std::make_unique<fg4::Executor>(d, fg4::Extent{(int)i->ext.width, (int)i->ext.height}, std::min(1.0f, std::max(i->flow, least)), true);
        s->probe = s->e->graph.pyramid[2].raw;   // the flow input at a quarter of its size
        const auto pe = s->e->graph.images[s->probe].size;
        g_probe = {(uint32_t)pe.w, (uint32_t)pe.h};
        s->e->init(dll, i->in, std::vector<VkImage>(i->outs, i->outs + i->gens), 0, i->in2);
        s->dev = i->dev;
        const VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, 2, 0};
        if (vkCreateQueryPool(i->dev, &qi, nullptr, &s->timer) != VK_SUCCESS) s->timer = VK_NULL_HANDLE;   // (only the diagnostic is off)
        return s.release();
    } catch (const std::exception &e) { snprintf(err, (size_t)errn, "%s", e.what()); }
    return nullptr;
}
void nxlsfg4_free(nxlsfg4 *s) { delete s; }
int nxlsfg4_record(nxlsfg4 *s, VkCommandBuffer cb, int seed, uint32_t ngen, int second) {
    try {
        s->bank ^= 1;
        const bool timed = s->timer && !seed && ngen && ++s->frames == TIMED_FRAME;
        if (timed) {
            vkCmdResetQueryPool(cb, s->timer, 0, 2);
            vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, s->timer, 0);
        }
        s->e->run(cb, s->bank, seed != 0, seed ? 1 : ngen + 1, second != 0);
        if (timed) { vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, s->timer, 1); s->timed = true; }
        return 1;
    } catch (const std::exception &) { return 0; }
}
int nxlsfg4_timing(nxlsfg4 *s, char *out, int n) {
    if (!s->timed) return 0;
    s->timed = false;
    uint64_t t[2];
    if (vkGetQueryPoolResults(s->dev, s->timer, 0, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return 0;
    const fg4::Plan &g = s->e->graph;   // (no times per pass: PowerVR books them all on the first one)
    snprintf(out, (size_t)n, "%.1f ms, %zu passes in %d stages, flow %dx%d, first pass %s (probe %.0f/%.0f us), fp16 %d", double(t[1] - t[0]) * s->e->props.limits.timestampPeriod / 1e6,
             g.steps.size(), (int)std::count(g.barrier.begin(), g.barrier.end(), 1), g.flow.w, g.flow.h, s->e->tiled ? "tiled" : "original", s->e->originalUs, s->e->tiledUs, (int)s->e->gpu.mixedWeightDots);
    return 1;
}
VkImage nxlsfg4_probe(const nxlsfg4 *s, VkExtent2D *ext) {
    const auto pe = s->e->graph.images[s->probe].size;
    *ext = {(uint32_t)pe.w, (uint32_t)pe.h};
    return s->e->images[s->probe].image;
}
uint64_t nxlsfg4_bytes(const nxlsfg4 *s) { return s->e->allocated; }
