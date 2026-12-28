// The neural upscaler's stand-ins keep every tap inside the network's input rectangle (dm/gfx/vk_android/fsr/ndsr_crop.h; vka_draw.c ndsr_rects): a GPU test of the
// passes' own SPIR-V (vka_ndsr_fsr.h, vka_ndsr_sgsr.h) on an Android device's Vulkan driver, outside the replay. The input texture holds a uniform rectangle at a nonzero
// origin (64 of 255) in a contrasting padding (255); each pass scales it 2x into part of an RGBA8 output prefilled with a third value (10), and every output pixel of the
// rectangle must come out 64 (one step of rounding allowed: a quarter of the padding is 112) while every pixel outside it keeps 10. Passes: EASU, the bilinear and nearest
// kernels, EASU into the RGBA16F intermediate then RCAS, and SGSR 1. A control runs the bilinear kernel with the rectangle's size given as the texture's rest, so its clamp
// lets the padding in, and must see it: the padding is visible to the check.
//
// Android only, built with the NDK's clang (no Makefile rule: it needs a device), e.g.
//   clang --target=aarch64-linux-android33 -O1 -I dm/gfx/vk_android -o t_ndsr_crop dm/gfx/tests/t_ndsr_crop.c -ldl
// then pushed and run on the device. It loads the system's libvulkan.so, or with NDSR_TEST_ICD=<path> a Vulkan driver's library directly (Turnip's
// libvulkan_freedreno.so). The headers must be of interface 2 (dm/gfx/vk_android/ndsr_spv.py): with older ones it says so and passes
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan.h>
#include "vka_ndsr_fsr.h"
#include "vka_ndsr_sgsr.h"

#if !defined(VKA_NDSR_FSR_ABI) || !defined(VKA_NDSR_SGSR_ABI) || VKA_NDSR_FSR_ABI < 2 || VKA_NDSR_SGSR_ABI < 2
int main(void) { puts("t_ndsr_crop: the generated headers are not both of interface 2 (no input rectangle): nothing to check; regenerate them with ndsr_spv.py"); return 0; }
#else

#define FNS(X) X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define DFNS(X) X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) \
    X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) \
    X(vkMapMemory) X(vkCreateSampler) X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCreateDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateCommandPool) \
    X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) \
    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdDispatch) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkResetCommandBuffer) \
    X(vkResetDescriptorPool)
#define DECL(n) static PFN_##n n;
FNS(DECL) DFNS(DECL)
static PFN_vkGetInstanceProcAddr gipa;
static VkInstance inst; static VkPhysicalDevice pd; static VkDevice dev; static VkQueue q; static VkCommandBuffer cb; static VkDescriptorPool dpool;
static VkDescriptorSetLayout dsl; static VkPipelineLayout lay; static VkSampler samp;
static int fails;

#define CK(x) do { VkResult r_ = (x); if (r_) { fprintf(stderr, "t_ndsr_crop: %s: %d\n", #x, r_); exit(2); } } while (0)

static uint32_t memtype(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    fprintf(stderr, "t_ndsr_crop: no memory type %#x\n", want); exit(2);
}
typedef struct { VkImage img; VkDeviceMemory mem; VkImageView view; uint32_t w, h; } image;
static image mkimage(VkFormat f, uint32_t w, uint32_t h, VkImageUsageFlags use) {
    image i = {.w = w, .h = h};
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = use | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    CK(vkCreateImage(dev, &ci, NULL, &i.img));
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev, i.img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = memtype(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    CK(vkAllocateMemory(dev, &ai, NULL, &i.mem)); CK(vkBindImageMemory(dev, i.img, i.mem, 0));
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = i.img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = f, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    CK(vkCreateImageView(dev, &vi, NULL, &i.view));
    return i;
}
typedef struct { VkBuffer buf; VkDeviceMemory mem; uint8_t *p; } hbuf;
static hbuf mkbuf(VkDeviceSize n) {
    hbuf b;
    VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    CK(vkCreateBuffer(dev, &ci, NULL, &b.buf));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, b.buf, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                               .memoryTypeIndex = memtype(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    CK(vkAllocateMemory(dev, &ai, NULL, &b.mem)); CK(vkBindBufferMemory(dev, b.buf, b.mem, 0)); CK(vkMapMemory(dev, b.mem, 0, VK_WHOLE_SIZE, 0, (void **)&b.p));
    return b;
}
static void begin(void) { VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; CK(vkResetCommandBuffer(cb, 0)); CK(vkBeginCommandBuffer(cb, &bi)); }
static void barrier(void) {
    VkMemoryBarrier m = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &m, 0, NULL, 0, NULL);
}
static void to_general(VkImage img) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}
static void submit(void) {
    CK(vkEndCommandBuffer(cb));
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    CK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE)); CK(vkQueueWaitIdle(q));
}
static VkPipeline mkpipe(const uint32_t *code, size_t size, int kernel) {
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code}; VkShaderModule m;
    CK(vkCreateShaderModule(dev, &mi, NULL, &m));
    uint32_t sv[2] = {0, (uint32_t)kernel}; VkSpecializationMapEntry se[2] = {{0, 0, 4}, {1, 4, 4}}; VkSpecializationInfo spi = {2, se, sizeof sv, sv};
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                      .module = m, .pName = "main", .pSpecializationInfo = &spi}, .layout = lay};
    VkPipeline p; CK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &p));
    vkDestroyShaderModule(dev, m, NULL);
    return p;
}
static void pass(VkPipeline p, VkImageView src, VkImageView dst, const uint32_t pc[24], uint32_t w, uint32_t h) {
    VkDescriptorSet set; VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dpool, .descriptorSetCount = 1, .pSetLayouts = &dsl};
    CK(vkAllocateDescriptorSets(dev, &ai, &set));
    VkDescriptorImageInfo ii[2] = {{samp, src, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, dst, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet wr[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[0]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &ii[1]}};
    vkUpdateDescriptorSets(dev, 2, wr, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, lay, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cb, lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, 24 * 4, pc);
    vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1);
    barrier();
}
static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

// The scene: a 40x30 input with a 16x12 rectangle of 64 at (6, 4) in padding of 255; a 64x48 output of 10 whose 32x24 rectangle at (5, 3) the passes write
enum { IW = 40, IH = 30, RX = 6, RY = 4, RW = 16, RH = 12, OW = 64, OH = 48, OX = 5, OY = 3, OWR = 32, OHR = 24, IN = 64, PAD = 255, BG = 10 };
static image in, out, mid; static hbuf up, down;

static void reset_out(void) {
    begin();
    memset(up.p, BG, OW * OH * 4);
    VkBufferImageCopy c = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {OW, OH, 1}};
    vkCmdCopyBufferToImage(cb, up.buf, out.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    barrier();
}
// Ends the command buffer, reads the output back and checks it; expect_bleed: the control, which must see the padding
static void check(const char *name, int expect_bleed) {
    VkBufferImageCopy c = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {OW, OH, 1}};
    vkCmdCopyImageToBuffer(cb, out.img, VK_IMAGE_LAYOUT_GENERAL, down.buf, 1, &c);
    submit();
    int bad = 0, bleed = 0, first = -1; uint32_t fx = 0, fy = 0;
    for (uint32_t y = 0; y < OH; y++) for (uint32_t x = 0; x < OW; x++) {
        const uint8_t *p = down.p + (y * OW + x) * 4;
        int inside = x >= OX && x < OX + OWR && y >= OY && y < OY + OHR;
        for (int k = 0; k < 3; k++) {
            int v = p[k], ok = inside ? abs(v - IN) <= 1 : v == BG;
            if (inside && v > IN + 1) bleed++;
            if (!ok) { if (!bad++) { first = v; fx = x; fy = y; } }
        }
    }
    vkResetDescriptorPool(dev, dpool, 0);
    if (expect_bleed) {
        if (!bleed) { fails++; printf("FAIL %s: the padding never reached the output: the check cannot see it\n", name); }
        else printf("ok   %s: the padding reaches %d channel values when the rectangle's clamp is too wide\n", name, bleed);
    } else if (bad) { fails++; printf("FAIL %s: %d channel values wrong, the first %d at %u,%u (%s; the rectangle holds %d, the padding %d)\n", name, bad, first, fx, fy,
                                     fx >= OX && fx < OX + OWR && fy >= OY && fy < OY + OHR ? "inside the output rectangle" : "outside it", IN, PAD); }
    else printf("ok   %s\n", name);
}
static void fsr_pc(uint32_t pc[24], const float rect[4]) {   // vka_draw.c ndsr_fsr: AMD's FsrEasuConOffset, then the output rectangle and the input rectangle
    float sx = (float)RW / OWR, sy = (float)RH / OHR, rw = 1.0f / IW, rh = 1.0f / IH;
    float easu[16] = {sx, sy, 0.5f * sx - 0.5f + RX, 0.5f * sy - 0.5f + RY, rw, rh, rw, -rh, -rw, 2 * rh, rw, 2 * rh, 0, 4 * rh, 0, 0};
    memset(pc, 0, 24 * 4); for (int i = 0; i < 16; i++) pc[i] = fb(easu[i]);
    pc[16] = OWR; pc[17] = OHR; pc[18] = OX; pc[19] = OY; for (int i = 0; i < 4; i++) pc[20 + i] = fb(rect[i]);
}

int main(void) {
    const char *icd = getenv("NDSR_TEST_ICD");
    void *lib = dlopen(icd && *icd ? icd : "libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) { fprintf(stderr, "t_ndsr_crop: %s\n", dlerror()); return 2; }
    if (icd && *icd) {   // a driver's library loaded directly: a loader ICD's entry point, else an Android HAL module's (HMI, as Turnip's Android builds have)
        VkResult (*neg)(uint32_t *) = (VkResult (*)(uint32_t *))dlsym(lib, "vk_icdNegotiateLoaderICDInterfaceVersion");
        uint32_t v = 5; if (neg) neg(&v);
        gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
        // hardware/hardware.h and hwvulkan.h, 64-bit: hw_module_t (tag, versions, id, name, author, methods, dso, reserved), hw_device_t (tag, version, module,
        // reserved[12], close), hwvulkan_device_t (common, EnumerateInstanceExtensionProperties, CreateInstance, GetInstanceProcAddr); the device is "vk0"
        struct hw_module { uint32_t tag; uint16_t mv, hv; const char *id, *name, *author; struct { int (*open)(const struct hw_module *, const char *, void **); } *methods; };
        struct hw_vk_device { uint32_t tag, version; void *module; uint64_t reserved[12]; int (*close)(void *); void *enumerate, *create; PFN_vkGetInstanceProcAddr gipa; };
        struct hw_module *hmi = gipa ? NULL : dlsym(lib, "HMI"); struct hw_vk_device *hd = NULL;
        if (hmi && hmi->methods && !hmi->methods->open(hmi, "vk0", (void **)&hd) && hd) gipa = hd->gipa;
    } else gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    if (!gipa) { fputs("t_ndsr_crop: no vkGetInstanceProcAddr\n", stderr); return 2; }
    PFN_vkCreateInstance ci_ = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "t_ndsr_crop", .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    CK(ci_(&ici, NULL, &inst));
#define LI(n) n = (PFN_##n)gipa(inst, #n); if (!n) { fprintf(stderr, "t_ndsr_crop: no %s\n", #n); return 2; }
    FNS(LI)
    uint32_t n = 1; vkEnumeratePhysicalDevices(inst, &n, &pd); if (!n) { fputs("t_ndsr_crop: no GPU\n", stderr); return 2; }
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(pd, &pp);
    uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
    VkQueueFamilyProperties qf[16]; if (nq > 16) nq = 16; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    uint32_t fam = 0; while (fam < nq && !(qf[fam].queueFlags & VK_QUEUE_COMPUTE_BIT)) fam++;
    float prio = 1; VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = fam, .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi};
    CK(vkCreateDevice(pd, &dci, NULL, &dev));
#define LD(n) n = (PFN_##n)vkGetDeviceProcAddr(dev, #n); if (!n) { fprintf(stderr, "t_ndsr_crop: no %s\n", #n); return 2; }
    DFNS(LD)
    printf("t_ndsr_crop: %s (driver %#x), interface %d\n", pp.deviceName, pp.driverVersion, VKA_NDSR_FSR_ABI);
    vkGetDeviceQueue(dev, fam, 0, &q);
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = fam}; VkCommandPool cp;
    CK(vkCreateCommandPool(dev, &cpi, NULL, &cp));
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    CK(vkAllocateCommandBuffers(dev, &cai, &cb));
    // vka_draw.c nf_ready's layout and sampler, with a plain descriptor set in place of the push descriptor
    VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = b};
    CK(vkCreateDescriptorSetLayout(dev, &dl, NULL, &dsl));
    VkPushConstantRange pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 24 * 4};
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr};
    CK(vkCreatePipelineLayout(dev, &pli, NULL, &lay));
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f};
    CK(vkCreateSampler(dev, &si, NULL, &samp));
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 8}};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 8, .poolSizeCount = 2, .pPoolSizes = ps};
    CK(vkCreateDescriptorPool(dev, &dpi, NULL, &dpool));

    in = mkimage(VK_FORMAT_R8G8B8A8_UNORM, IW, IH, VK_IMAGE_USAGE_SAMPLED_BIT);
    out = mkimage(VK_FORMAT_R8G8B8A8_UNORM, OW, OH, VK_IMAGE_USAGE_STORAGE_BIT);
    mid = mkimage(VK_FORMAT_R16G16B16A16_SFLOAT, OWR, OHR, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);   // (vka_draw.c nf_mid: the output rectangle's size)
    up = mkbuf(OW * OH * 4); down = mkbuf(OW * OH * 4);
    begin(); to_general(in.img); to_general(out.img); to_general(mid.img);
    for (uint32_t y = 0; y < IH; y++) for (uint32_t x = 0; x < IW; x++) {
        int inside = x >= RX && x < RX + RW && y >= RY && y < RY + RH; uint8_t *p = up.p + (y * IW + x) * 4;
        p[0] = p[1] = p[2] = inside ? IN : PAD; p[3] = 255;
    }
    VkBufferImageCopy c = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {IW, IH, 1}};
    vkCmdCopyBufferToImage(cb, up.buf, in.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    submit();

    const float rect[4] = {RX, RY, RW, RH}, wide[4] = {RX, RY, IW - RX, IH - RY};
    uint32_t pc[24];
    static const char *const kname[3] = {"FSR 1 EASU", "the bilinear kernel", "the nearest kernel"};
    for (int k = 0; k < 3; k++) {
        VkPipeline p = mkpipe(vka_ndsr_easu_rgba8, sizeof vka_ndsr_easu_rgba8, k);
        reset_out(); fsr_pc(pc, rect); pass(p, in.view, out.view, pc, OWR, OHR); check(kname[k], 0);
        if (k == 1) { reset_out(); fsr_pc(pc, wide); pass(p, in.view, out.view, pc, OWR, OHR); check("control: the bilinear kernel with too wide a rectangle", 1); }
        vkDestroyPipeline(dev, p, NULL);
    }
    {   // EASU into the intermediate at its origin, then RCAS into the output rectangle (vka_draw.c ndsr_fsr with DM_VK_NDSR_SHARP)
        VkPipeline e = mkpipe(vka_ndsr_easu_mid, sizeof vka_ndsr_easu_mid, 0), r = mkpipe(vka_ndsr_rcas_rgba8, sizeof vka_ndsr_rcas_rgba8, 0);
        reset_out(); fsr_pc(pc, rect); pc[18] = pc[19] = 0; pass(e, in.view, mid.view, pc, OWR, OHR);
        memset(pc, 0, 16 * 4); pc[0] = fb(exp2f(-0.25f)); pc[18] = OX; pc[19] = OY; pass(r, mid.view, out.view, pc, OWR, OHR); check("FSR 1 EASU + RCAS", 0);
        vkDestroyPipeline(dev, e, NULL); vkDestroyPipeline(dev, r, NULL);
    }
    {   // SGSR 1 (vka_draw.c ndsr_sgsr): ViewportInfo of the texture, the output rectangle, the input rectangle
        VkPipeline s = mkpipe(vka_ndsr_sgsr_rgba8, sizeof vka_ndsr_sgsr_rgba8, 0);
        memset(pc, 0, sizeof pc); pc[0] = fb(1.0f / IW); pc[1] = fb(1.0f / IH); pc[2] = fb(IW); pc[3] = fb(IH);
        pc[4] = OWR; pc[5] = OHR; pc[6] = OX; pc[7] = OY; for (int i = 0; i < 4; i++) pc[8 + i] = fb(rect[i]);
        reset_out(); pass(s, in.view, out.view, pc, OWR, OHR); check("SGSR 1", 0);
        vkDestroyPipeline(dev, s, NULL);
    }
    printf("t_ndsr_crop: %s\n", fails ? "FAILED" : "passed");
    return fails ? 1 : 0;
}
#endif
