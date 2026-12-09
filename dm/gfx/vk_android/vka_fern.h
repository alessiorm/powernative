// DM_VK_FERN_CACHE=1 (live, default 0; Ocarina of Time only): the far cache (bcdec/FERN-CACHE-2026-12-09.md). calcView (oot_cull.c, oot_fern.h) lets a model wholly beyond
// DM_VK_FERN_CACHE_DIST (220 m) draw only in its slice (1 of S a frame), in the edge band or in a full frame; this keeps what was drawn from D - DM_VK_FERN_CACHE_BAND
// (40 m) on (the soft band: models there are drawn every frame, so the cached land meets them without a seam):
// where the scene pass ends after its EQUAL draws (the material pass done; the Xlu block's first pass goes to other targets: no split of our own, see vka_fern_pre)
//   1. a compute (glsl/vka_fern.comp, two dispatches, no transfer clears) merges this frame's pixels beyond D with the old layer's samples carried to this frame's camera by their world position
//      (atomicMin on the view distance: the nearest wins, at equal distance this frame's), age +1 a frame, older than 2 x S dropped; mode 3 counts gaps;
//   2. one triangle (vka_fern_put.frag) puts the layer into the scene's colour and depth (LESS: what is nearer stays; a gap takes the farthest of >= 5 of 8 neighbours);
// then the pass goes on: the translucent draws, the fogs, bloom and the tone map see the whole far land. Full frames (calcView slices nothing for ~0.1 s): the camera
// jumped (> 20 m, an area change), the projection changed, it turned more than ~80 % of the edge band in a frame, or (DM_VK_FERN_CACHE_HOLES=<per mille>, default 1)
// the hole edges of three frames before passed twice their running average plus that share of the pixels (default 1 per mille; the skyline's edge is always
// in the average: land the layer lost, e.g. revealed behind a near hill while riding,
// is drawn again by calcView for ~0.1 s instead of staying a hole; 0 = off).
// S: DM_VK_FERN_CACHE_SLICES=<1..64> fixed (4 / 8 / 16 for the review, live), 0 (default) automatic: at most one step a second along 4 / 8 / 16 by this layer's own
// measures only (no tie to DRS or the upscaler, both may be off): the GPU frame time of the last second (vka_exec.c mtl_gpu_ms) under DM_VK_FERN_CACHE_GPU_LO (29.5 ms)
// -> fewer slices (fresher), over _GPU_HI (32.0) -> more; and the camera's speed caps it: over _FAST (8 m/s) 4, over _MOVE (3 m/s) 8. A line a second while automatic
// ("far cache auto: ..."). The layer has the scene's own size: no scaling of its own, DRS on or off alike.
// Edge look, both in the put pass (no pass of their own), default off: DM_VK_FERN_KANTE_DUNST=<0..0.6> haze in the band (DM_VK_NEBEL's look, needs the depth fog's light
// average: DM_VK_NEBEL or DM_VK_DEPTH_FOG_DAY, else no haze), DM_VK_FERN_KANTE_FLIMMERN=<pixels> heat shimmer in the band (slow, world-anchored noise).
// Layer: two RGBA16F + R32F pairs (ping-pong) and two R32UI key images at the scene's size, ~16.6 MB at 960x540. Log every 600 frames (DM_VK_FERN_CACHE_LOG=1): "far cache: ...".
// Included by vka_draw.c after vka_impostor.h (pano_cam, g_dfog_planes).
#pragma once
#include "vka_fern_spv.h"
#include "../../host/android/oot_fern.h"
static struct {
    int tried, ok; VkSampler smp; VkPipeline cpipe, gpipe; VkPipelineLayout clay, glay; VkDescriptorSetLayout cdsl, gdsl;
    VkImage img[6]; VkDeviceMemory mem[6]; VkImageView view[6]; uint32_t w, h; int cur, kcur, valid;   // img: col0, dep0, col1, dep1, key0, key1 (this frame's / the next's)
    VkBuffer cbuf; VkDeviceMemory cmem; uint32_t *cnt;   // counters, 4 slots of 4 (one a frame, read three frames later)
    pano_cam cam; uint64_t cam_ns; uint64_t eq_frame, done_frame; vka_img *sc_c, *sc_d; uint32_t sc_lv; uint8_t holes_slot[4];
    uint64_t n_natural, n_split, n_late, tries, nosize; float hema;   // hema: the hole edges' running average (the skyline is always some)   // where the layer went in: at the scene pass's own end, by ending it before a translucent draw; EQUAL draws after it
    uint64_t frames, full_jump, full_turn, full_holes, nocam, sum_fresh, sum_carried, sum_fill, sum_edge; uint32_t s_now;
    int lvl; uint64_t auto_ns, auto_fr; double gsum, step_sum, dt_sum; uint32_t gn;   // the automatic S: level in 4 / 8 / 16, last step, the second's GPU times and camera path
} g_fern;
static int vka_fern_on(void) { return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_VK_FERN_CACHE", 0) == 1; }
static void fern_free(void *q) {
    uintptr_t *a = q;
    for (int i = 0; i < 6; i++) { vk.vkDestroyImageView(V.dev, (VkImageView)a[3 * i + 1], NULL); vk.vkDestroyImage(V.dev, (VkImage)a[3 * i], NULL); vk.vkFreeMemory(V.dev, (VkDeviceMemory)a[3 * i + 2], NULL); }
    free(q);
}
static int fern_images(uint32_t w, uint32_t h) {   // (again when the scene's size changes; the old ones go after the last submission)
    if (g_fern.img[0] && g_fern.w == w && g_fern.h == h) return 1;
    if (g_fern.img[0]) {
        uintptr_t *a = malloc(18 * sizeof *a);
        if (a) { for (int i = 0; i < 6; i++) { a[3 * i] = (uintptr_t)g_fern.img[i]; a[3 * i + 1] = (uintptr_t)g_fern.view[i]; a[3 * i + 2] = (uintptr_t)g_fern.mem[i]; } vka_after(vka_fence_last() + 1, fern_free, a); }
        memset(g_fern.img, 0, sizeof g_fern.img); memset(g_fern.view, 0, sizeof g_fern.view); memset(g_fern.mem, 0, sizeof g_fern.mem);
    }
    static const VkFormat fm[6] = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_UINT, VK_FORMAT_R32_UINT};
    VkResult r = VK_SUCCESS;
    for (int i = 0; i < 6 && !r; i++) {
        VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fm[i], .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                                 .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        r = vk.vkCreateImage(V.dev, &ici, NULL, &g_fern.img[i]);
        if (!r) {
            VkMemoryRequirements mr = {0}; vk.vkGetImageMemoryRequirements(V.dev, g_fern.img[i], &mr);
            VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
            r = ai.memoryTypeIndex == UINT32_MAX ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vk.vkAllocateMemory(V.dev, &ai, NULL, &g_fern.mem[i]);
        }
        if (!r) r = vk.vkBindImageMemory(V.dev, g_fern.img[i], g_fern.mem[i], 0);
        if (!r) {
            VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_fern.img[i], .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fm[i],
                                        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
            r = vk.vkCreateImageView(V.dev, &vi, NULL, &g_fern.view[i]);
        }
    }
    if (r) { VRED("far cache: layer %ux%u not made (%d): off", w, h, r); return 0; }
    g_fern.w = w; g_fern.h = h; g_fern.valid = 0;
    VkClearColorValue z = {{0}}, ones = {.uint32 = {0xffffffffu, 0, 0, 0}};   // (only here: later the dispatches keep the layer and the keys clean themselves)
    VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    for (int i = 0; i < 6; i++) {
        vka_img_barrier(g_cb, g_fern.img[i], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        vk.vkCmdClearColorImage(g_cb, g_fern.img[i], VK_IMAGE_LAYOUT_GENERAL, i < 4 ? &z : &ones, 1, &rg);
    }
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    VLOG("far cache: layer %ux%u (two RGBA16F + R32F, two R32UI)", w, h);
    return 1;
}
static int fern_init(void) {
    if (g_fern.tried) return g_fern.ok;
    g_fern.tried = 1;
    if (!V.push_desc) { VRED("far cache: push descriptors not supported: off"); return 0; }
    VkDescriptorSetLayoutBinding cb[10] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {4, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {5, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {6, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {9, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutBinding gb[5] = {{4, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}, {5, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                          {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}, {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                          {9, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo cl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 10, .pBindings = cb};
    VkDescriptorSetLayoutCreateInfo gl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 5, .pBindings = gb};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4};
    VkShaderModuleCreateInfo mc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_fern_comp_spv, .pCode = vka_fern_comp_spv};
    VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_fern_vert_spv, .pCode = vka_fern_vert_spv};
    VkShaderModuleCreateInfo mf = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_fern_frag_spv, .pCode = vka_fern_frag_spv};
    VkShaderModule cs = VK_NULL_HANDLE, vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.0f};
    VkResult r = vk.vkCreateSampler(V.dev, &si, NULL, &g_fern.smp);
    if (!r) r = vk.vkCreateDescriptorSetLayout(V.dev, &cl, NULL, &g_fern.cdsl);
    if (!r) r = vk.vkCreateDescriptorSetLayout(V.dev, &gl, NULL, &g_fern.gdsl);
    if (!r) { VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_fern.cdsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
              r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_fern.clay); }
    if (!r) { VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_fern.gdsl};
              r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_fern.glay); }
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mc, NULL, &cs);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &vs);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mf, NULL, &fs);
    if (!r) {
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = cs, .pName = "main"},
                                          .layout = g_fern.clay};
        r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_fern.cpipe);
    }
    if (!r) {
        VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1.0f};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
        VkPipelineDepthStencilStateCreateInfo dss = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_ALWAYS};   // (the shader compares: it knows this frame's distance)
        VkPipelineColorBlendAttachmentState ba = {.blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_ONE, .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorBlendOp = VK_BLEND_OP_ADD,
                                                  .srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .alphaBlendOp = VK_BLEND_OP_ADD,
                                                  .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT};
        VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
        VkFormat cf = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &cf, .depthAttachmentFormat = VK_FORMAT_D32_SFLOAT};
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
                                           .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &dss, .pColorBlendState = &cbs,
                                           .pDynamicState = &ds, .layout = g_fern.glay};
        r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &g_fern.gpipe);
    }
    if (!r) {   // the counters: host-visible, read three frames later (a diagnostic and the hole rule: a torn value only mistimes one full frame)
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 64, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        r = vk.vkCreateBuffer(V.dev, &bi, NULL, &g_fern.cbuf);
        VkMemoryRequirements mr = {0}; if (!r) vk.vkGetBufferMemoryRequirements(V.dev, g_fern.cbuf, &mr);
        uint32_t t = r ? UINT32_MAX : vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
        if (!r && t == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
        if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &g_fern.cmem);
        if (!r) r = vk.vkBindBufferMemory(V.dev, g_fern.cbuf, g_fern.cmem, 0);
        void *m = NULL; if (!r) r = vk.vkMapMemory(V.dev, g_fern.cmem, 0, VK_WHOLE_SIZE, 0, &m);
        if (!r) { g_fern.cnt = m; memset(m, 0, 64); }
    }
    if (cs) vk.vkDestroyShaderModule(V.dev, cs, NULL);
    if (vs) vk.vkDestroyShaderModule(V.dev, vs, NULL);
    if (fs) vk.vkDestroyShaderModule(V.dev, fs, NULL);
    if (r) { VRED("far cache: setup failed (%d): off", r); return 0; }
    VLOG("far cache: on (calcView slices the land beyond DM_VK_FERN_CACHE_DIST, this layer keeps it; before the scene's translucent draws)");
    return g_fern.ok = 1;
}
static int fern_scene(void) {   // the open pass is the scene's: one B10G11R11 colour over a D32 depth of its size, >= 256 wide
    if (!R.on || R.ncolor != 1 || R.nci != 1 || !R.cim[0] || !R.dim || R.cf[0] != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || R.df != VK_FORMAT_D32_SFLOAT || R.samples > 1) return 0;
    uint32_t w = R.cim[0]->w >> R.clv[0];
    return w >= 256 && (R.dim->w == w || (R.dim->w >> 1) == w);
}
static float fern_env(const char *k, double def, double lo, double hi) { double v = VKA_ENVF(k, def); return (float)(v < lo ? lo : v > hi ? hi : v); }   // live
static void fern_run(vka_img *src, uint32_t clv, vka_img *d) {
    uint32_t w = src->w >> clv, h = src->h >> clv, dlv = 0;
    while (dlv + 1 < d->levels && (d->w >> dlv) > w) dlv++;
    if (++g_fern.tries >= 600) {   // a line also while the layer never runs (sammel5 acceptance 09.12.: "on", then silence: no camera)
        if (g_fern.frames == 0) VRED("far cache: 600 tries, the layer never ran: no camera %llu (oot_wide.c cam_read), depth not the scene's size or not sampled %llu",
                                     (unsigned long long)g_fern.nocam, (unsigned long long)g_fern.nosize);
        g_fern.tries = 0; if (g_fern.frames == 0) g_fern.nocam = g_fern.nosize = 0;
    }
    if ((d->w >> dlv) != w || (d->h >> dlv) != h || !(d->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) { g_fern.nosize++; return; }
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    uint64_t pl = atomic_load_explicit(&g_dfog_planes, memory_order_relaxed);
    uint32_t pa = (uint32_t)pl, pb = (uint32_t)(pl >> 32); float n, f; memcpy(&n, &pa, 4); memcpy(&f, &pb, 4);
    pano_cam cam; int held = 0;
    if (!(n > 0 && f > n) || !pano_cam_hold(vka_present_last_fill(), &cam, &held) || !(cam.c[12] > 0.01f && cam.c[13] > 0.1f)) { g_fern.nocam++; return; }
    if (!fern_images(w, h)) return;
    float D = fern_env("DM_VK_FERN_CACHE_DIST", 220.0, 50.0, 5000.0), edge = fern_env("DM_VK_FERN_CACHE_EDGE", 12.0, 0.0, 50.0) / 100.0f;
    float B0 = D - fern_env("DM_VK_FERN_CACHE_BAND", 40.0, 0.0, 200.0); if (B0 < 20.0f) B0 = 20.0f;
    uint32_t S0 = (uint32_t)fern_env("DM_VK_FERN_CACHE_SLICES", 0.0, 0.0, 64.0);   // 0: automatic
    // full frames and S from the camera's step since the layer's last frame
    int usable = g_fern.valid;
    const float *C = cam.c, *O = g_fern.cam.c;
    if (usable) {
        float dx = C[9] - O[9], dy = C[10] - O[10], dz = C[11] - O[11], step = sqrtf(dx * dx + dy * dy + dz * dz), dt = (float)(now - g_fern.cam_ns) * 1e-9f;
        float cosf_ = C[6] * O[6] + C[7] * O[7] + C[8] * O[8], turn = acosf(cosf_ > 1 ? 1 : cosf_ < -1 ? -1 : cosf_);
        float allow = 0.8f * edge * atanf(C[12] * C[13]);   // the edge band's share of the half width, as an angle
        if (step > 20.0f || dt > 0.5f || fabsf(C[12] - O[12]) > 0.01f * O[12] || fabsf(C[13] - O[13]) > 0.01f * O[13]) { usable = 0; g_fern.full_jump++; atomic_store_explicit(&oot_fern_full_until_ns, now + 150000000ull, memory_order_relaxed); }
        else if (turn > allow) { g_fern.full_turn++; atomic_store_explicit(&oot_fern_full_until_ns, now + 100000000ull, memory_order_relaxed); }
        if (usable) { g_fern.step_sum += step; g_fern.dt_sum += dt; }
    } else atomic_store_explicit(&oot_fern_full_until_ns, now + 150000000ull, memory_order_relaxed);
    { double gm = mtl_gpu_ms(vka_frame() - 8); if (gm > 0 && gm < 200) { g_fern.gsum += gm; g_fern.gn++; } }   // (8 frames on its time is in)
    static const uint32_t LV[3] = {4, 8, 16};
    if (S0) g_fern.s_now = S0;
    else {
        if (!g_fern.auto_ns) { g_fern.auto_ns = now; g_fern.lvl = 2; g_fern.s_now = 16; }
        if (now - g_fern.auto_ns >= 1000000000ull) {   // one step a second at most
            double gpu = g_fern.gn ? g_fern.gsum / g_fern.gn : -1, sp = g_fern.dt_sum > 0.05 ? g_fern.step_sum / g_fern.dt_sum : 0;
            float lo = fern_env("DM_VK_FERN_CACHE_GPU_LO", 29.5, 5.0, 100.0), hi = fern_env("DM_VK_FERN_CACHE_GPU_HI", 32.0, 5.0, 100.0);
            if (gpu > 0 && gpu < lo && g_fern.lvl > 0) g_fern.lvl--;
            else if (gpu > hi && g_fern.lvl < 2) g_fern.lvl++;
            int cap = sp > fern_env("DM_VK_FERN_CACHE_FAST", 8.0, 0.5, 100.0) ? 0 : sp > fern_env("DM_VK_FERN_CACHE_MOVE", 3.0, 0.1, 100.0) ? 1 : 2;
            g_fern.s_now = LV[g_fern.lvl < cap ? g_fern.lvl : cap];
            VLOG("far cache auto: GPU %.1f ms (%u frames), camera %.1f m/s -> S %u (level %u, motion cap %u)", gpu, g_fern.gn, sp, g_fern.s_now, LV[g_fern.lvl], LV[cap]);
            g_fern.auto_ns = now; g_fern.gsum = g_fern.step_sum = g_fern.dt_sum = 0; g_fern.gn = 0;
        }
    }
    // the hole rule, from the counters of three frames before
    uint64_t fr = vka_frame(); uint32_t *rd = g_fern.cnt + 4 * ((fr + 1) & 3);
    if (fr >= 3) {
        g_fern.sum_fresh += rd[0]; g_fern.sum_carried += rd[1]; g_fern.sum_fill += rd[2]; g_fern.sum_edge += rd[3];
        float hp = fern_env("DM_VK_FERN_CACHE_HOLES", 1.0, 0.0, 1000.0);
        if (g_fern.holes_slot[(fr + 1) & 3]) {   // a jump over twice the running average plus the share: land lost (the skyline's edge pixels are in the average)
            float hv = (float)rd[3];
            if (hp > 0 && g_fern.hema > 0 && hv > 2.0f * g_fern.hema + hp / 1000.0f * w * h) { g_fern.full_holes++; atomic_store_explicit(&oot_fern_full_until_ns, now + 100000000ull, memory_order_relaxed); }
            else g_fern.hema = g_fern.hema > 0 ? 0.95f * g_fern.hema + 0.05f * hv : hv;
        }
    }
    memset(rd, 0, 16);   // (host-coherent; this slot is the next frame's: no transfer fill on the GPU)
    uint32_t slot = (uint32_t)(fr & 3);
    int holes = (fr & 31) == 0 || fern_env("DM_VK_FERN_CACHE_HOLES", 1.0, 0.0, 1000.0) > 0;   // the gap count: a third dispatch (every frame while the hole rule is on)
    g_fern.holes_slot[slot] = (uint8_t)holes;
    // parameters
    vka_span pb_;
    if (!vka_scratch(192, V.sb_align ? V.sb_align : 16, &pb_)) return;
    float *pp = (float *)pb_.ptr;
    const float *Oc = usable ? O : C;
    float oc[16] = {Oc[0], Oc[1], Oc[2], Oc[12], Oc[3], Oc[4], Oc[5], Oc[13], Oc[6], Oc[7], Oc[8], n, Oc[9], Oc[10], Oc[11], f};
    float nc[16] = {C[0], C[1], C[2], C[12], C[3], C[4], C[5], C[13], C[6], C[7], C[8], n, C[9], C[10], C[11], f};
    memcpy(pp, oc, 64); memcpy(pp + 16, nc, 64);
    pp[32] = D; pp[33] = 2.0f * (float)g_fern.s_now + 1.0f; pp[34] = usable ? 1.0f : 0.0f; pp[35] = (float)w;
    pp[36] = (float)h; pp[37] = B0; pp[38] = fern_env("DM_VK_FERN_KANTE_DUNST", 0.0, 0.0, 0.6); pp[39] = fern_env("DM_VK_FERN_KANTE_FLIMMERN", 0.0, 0.0, 6.0);
    pp[40] = (float)((now / 1000000ull) % 3600000ull) * 1e-3f; pp[41] = g_dfog_avgv ? 1.0f : 0.0f; pp[42] = pp[43] = 0;
    VkImageView cv = vka_view(src, src->f.view ? src->f.view : src->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, clv, 1, 0, 1, NULL);
    VkImageView dv = vka_view(d, d->f.view ? d->f.view : d->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, dlv, 1, 0, 1, NULL);
    if (!cv || !dv) return;
    vka_disp_settle(g_cb);
    int o = g_fern.cur, nw = o ^ 1;   // old pair o, new pair nw
    int kc = g_fern.kcur;   // this frame's key image 4 + kc (reset by the frame before), the next one's 4 + (kc ^ 1)
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    VkDescriptorImageInfo ii[8] = {{g_fern.smp, cv, VK_IMAGE_LAYOUT_GENERAL}, {g_fern.smp, dv, VK_IMAGE_LAYOUT_GENERAL},
                                   {VK_NULL_HANDLE, g_fern.view[2 * o], VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, g_fern.view[2 * o + 1], VK_IMAGE_LAYOUT_GENERAL},
                                   {VK_NULL_HANDLE, g_fern.view[2 * nw], VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, g_fern.view[2 * nw + 1], VK_IMAGE_LAYOUT_GENERAL},
                                   {VK_NULL_HANDLE, g_fern.view[4 + kc], VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, g_fern.view[4 + (kc ^ 1)], VK_IMAGE_LAYOUT_GENERAL}};
    VkDescriptorBufferInfo bp = {pb_.buf, pb_.off, 176}, bc = {g_fern.cbuf, 16 * slot, 16};
    VkWriteDescriptorSet wr[10];
    for (int i = 0; i < 10; i++) {
        wr[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = (uint32_t)i, .descriptorCount = 1,
                                       .descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : i < 7 || i == 9 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
        if (i < 7) wr[i].pImageInfo = &ii[i]; else if (i == 9) wr[i].pImageInfo = &ii[7]; else wr[i].pBufferInfo = i == 7 ? &bp : &bc;
    }
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_fern.cpipe);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_fern.clay, 0, 10, wr);
    for (int mode = 1; mode <= (holes ? 3 : 2); mode++) {
        vk.vkCmdPushConstants(g_cb, g_fern.clay, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &mode);
        vk.vkCmdDispatch(g_cb, (w + 7) / 8, (h + 7) / 8, 1);
        vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    }
    // the layer into the scene
    VkDescriptorImageInfo av = {g_fern.smp, g_dfog_avgv ? g_dfog_avgv : cv, VK_IMAGE_LAYOUT_GENERAL};   // (no average: any sampled view, the shader does not read it)
    VkWriteDescriptorSet gw[5] = {wr[4], wr[5], wr[3], wr[7], {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 9, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &av}};
    VkRect2D area = {{0, 0}, {w, h}}; VkViewport v = {0, 0, (float)w, (float)h, 0.0f, 1.0f};
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = cv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingAttachmentInfo da = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = area, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca, .pDepthAttachment = &da};
    vk.vkCmdBeginRendering(g_cb, &ri);
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_fern.gpipe);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_fern.glay, 0, 5, gw);
    vk.vkCmdSetViewport(g_cb, 0, 1, &v); vk.vkCmdSetScissor(g_cb, 0, 1, &area);
    vk.vkCmdDraw(g_cb, 3, 1, 0, 0);
    vk.vkCmdEndRendering(g_cb);
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT);
    vka_dyn_invalidate();   // our pipelines replaced the game's bound state
    vka_img_written(src);
    d->sampled_read = 1; if (d->par) d->par->sampled_read = 1;
    vka_dc_note_read(d, VK_IMAGE_ASPECT_DEPTH_BIT);
    // this frame's camera for the next; the slice and the heartbeat for calcView
    g_fern.cam = cam; g_fern.cam_ns = now; g_fern.cur = nw; g_fern.kcur = kc ^ 1; g_fern.valid = 1;
    float asp = (float)w / (float)h; uint32_t ab; memcpy(&ab, &asp, 4);
    atomic_store_explicit(&oot_fern_aspect_bits, ab, memory_order_relaxed);
    atomic_store_explicit(&oot_fern_s, g_fern.s_now, memory_order_relaxed);
    atomic_fetch_add_explicit(&oot_fern_frame, 1, memory_order_relaxed);
    atomic_store_explicit(&oot_fern_alive_ns, now, memory_order_relaxed);
    if (++g_fern.frames >= 600) {
        if (VKA_ENV("DM_VK_FERN_CACHE_LOG", 1)) {
            VLOG("far cache: in at the scene pass's own end %llu, by a split %llu, EQUAL draws after it %llu", (unsigned long long)g_fern.n_natural, (unsigned long long)g_fern.n_split, (unsigned long long)g_fern.n_late);
            VLOG("far cache: %llu frames, S now %u; full frames for a jump %llu, a turn %llu, holes %llu; no camera %llu; per frame pixels drawn now %llu, carried %llu, gaps filled %llu, hole edges %llu (gaps counted every 32nd frame: x 32)",
                 (unsigned long long)g_fern.frames, g_fern.s_now, (unsigned long long)g_fern.full_jump, (unsigned long long)g_fern.full_turn, (unsigned long long)g_fern.full_holes,
                 (unsigned long long)g_fern.nocam, (unsigned long long)(g_fern.sum_fresh / g_fern.frames), (unsigned long long)(g_fern.sum_carried / g_fern.frames),
                 (unsigned long long)(g_fern.sum_fill / g_fern.frames), (unsigned long long)(g_fern.sum_edge / g_fern.frames));
        }
        g_fern.n_natural = g_fern.n_split = g_fern.n_late = 0;
        g_fern.frames = g_fern.full_jump = g_fern.full_turn = g_fern.full_holes = g_fern.nocam = g_fern.sum_fresh = g_fern.sum_carried = g_fern.sum_fill = g_fern.sum_edge = 0;
    }
}
// draw_body, before the draw's pass is opened (vka_fern_pre) and right after (vka_fern_hook). The material pass is known by its EQUAL draws on the scene's targets.
// The layer goes in where the scene pass ends anyway: the first dispatch after the material pass (the volume fog's froxels #110-113, so their composite sees
// the far depth: vka_fern_disp), the first draw after it that goes to other targets (the Xlu block starts with the half-size
// reduced-buffer quads, bcdec/RENDERGRAPH-2026-12-09.md #117) or comes after the pass was closed by other work: no split, the pass stored its targets already.
// Only when a blended draw reaches the still open scene pass is it ended for the layer (a split; counted).
// calcView slices only while the layer was put in: every try clears the heartbeat first, only a finished fern_run sets it again; a frame that passed without the layer
// (no insertion point found: fern_missed) clears it too. So a failing layer costs at most the frame calcView had already cut for, never a hole that stays.
static void fern_missed(uint64_t fr) { if (g_fern.done_frame && fr > g_fern.done_frame + 1) atomic_store_explicit(&oot_fern_alive_ns, 0, memory_order_relaxed); }
static void fern_go(uint64_t fr, vka_img *c, uint32_t clv, vka_img *dp) {
    g_fern.done_frame = fr;
    atomic_store_explicit(&oot_fern_alive_ns, 0, memory_order_relaxed);
    if (!fern_init() || vka_classic_rp()) return;
    if (R.on) vka_rp_end();
    fern_run(c, clv, dp);
}
static void vka_fern_pre(const vka_dstate *d, const p_set_rt *rt, int has_rt) {
    uint64_t fr = vka_frame();
    fern_missed(fr);
    int eq = d->ds.dt && d->ds.df == NVN_DEPTH_FUNC_EQUAL;
    if (g_fern.done_frame == fr) { if (eq && R.on && fern_scene()) g_fern.n_late++; return; }
    if (R.on && fern_scene()) {
        if (eq) { g_fern.eq_frame = fr; g_fern.sc_c = R.cim[0]; g_fern.sc_lv = R.clv[0]; g_fern.sc_d = R.dim; return; }
        if (g_fern.eq_frame == fr && !rt_same(rt, has_rt, &R.rt, R.has_rt)) { g_fern.n_natural++; fern_go(fr, R.cim[0], R.clv[0], R.dim); }   // rp_begin would end it now
        return;
    }
    if (!R.on && g_fern.eq_frame == fr && g_fern.sc_c && !eq) { g_fern.n_natural++; fern_go(fr, g_fern.sc_c, g_fern.sc_lv, g_fern.sc_d); }   // closed by other work since
}
static void vka_fern_disp(void) {   // vka_dispatch, before it ends the open pass: the first dispatch after the material pass (the volume fog's froxels, before their
    uint64_t fr = vka_frame();         // composite reads the depth) gets the layer's depth and colour in front of it
    fern_missed(fr);
    if (g_fern.done_frame == fr || g_fern.eq_frame != fr) return;
    if (R.on && fern_scene()) { g_fern.n_natural++; fern_go(fr, R.cim[0], R.clv[0], R.dim); }
    else if (!R.on && g_fern.sc_c) { g_fern.n_natural++; fern_go(fr, g_fern.sc_c, g_fern.sc_lv, g_fern.sc_d); }
}
static int vka_fern_hook(const vka_dstate *d) {
    uint64_t fr = vka_frame();
    if (g_fern.done_frame == fr || g_fern.eq_frame != fr || !(d->color.blend_en & 1) || !fern_scene()) return 0;
    g_fern.n_split++;
    fern_go(fr, R.cim[0], R.clv[0], R.dim);
    return 1;
}
