// DM_OOT_IMPOSTOR=1 (live, default 0; Ocarina of Time only): cards for the rocks DM_OOT_LIFE_CAP takes away beyond its distance (bcdec/IMPOSTOR-RING-2026-12-08.md).
// The atlas and the placements come from one file, made on the PC from the game's own models and the Hyrule Field placement (bcdec/assetpipe/impostor_bake.py; rocks and the bare trees of the adult field):
// DM_OOT_IMPOSTOR_FILE (default /sdcard/Android/data/dev.nxnative.android/files/impostor/oot_impostor.atl), read once. No game hook: the rocks are static, so each frame
// the placements between DM_OOT_LIFE_CAP - fade/2 and DM_OOT_IMPOSTOR_FAR (horizontal distance to the camera) in front of the camera go to one instanced draw.
// Drawn in grass c's place (vka_draw.c, the depth fog hook): its own LOAD/STORE pass on the scene's colour (R11G11B10F) and depth, before the haze, which then lies over the
// cards by their depth. No discard, no blending: the outline and the fade through alpha-to-coverage (vka_impostor.frag). Light from the depth fog's average and sun texels.
// Included by vka_draw.c after vka_grass_c.h (pano_cam, g_dfog_planes, g_dfog_avgv).
// Live: DM_OOT_IMPOSTOR_NEAR=<m> (default: DM_OOT_LIFE_CAP; 0 there = no cards), _FADE=<m> (20), _FAR=<m> (1000), _LIGHT=<percent> (160), _SUN=<percent> (100).
// Cost (V): ~550 cards x 4 vertices, ~150 pixels each, one pass load/store: 0.2-0.4 ms. Log every 600 frames: "oot impostor: ...".
#pragma once
#include <stdio.h>
#include "vka_impostor_spv.h"
typedef struct { float x, y, z, yaw, sc, cy, ext; uint32_t t; float rmax; } impo_inst;   // rmax: the game's own display radius x scale (beyond it the game hides the object too)
static struct {
    int tried, ok, up; VkPipeline pipe; VkPipelineLayout lay; VkDescriptorSetLayout dsl; VkSampler smp, nsmp;
    VkImage img; VkDeviceMemory mem; VkImageView view;
    uint32_t ntypes, views, size, ninst; uint8_t *pix; impo_inst *inst;
    uint64_t log_frame; uint32_t frames, drawn, nocam, nofog, cards_max; uint64_t cards_sum;
} g_impo;
static int vka_impostor_on(void) {
    return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_OOT_IMPOSTOR", 0) == 1;
}
static int impo_load(void) {   // the file: 'DMIA', version 3, types, views, size; per type a name and 5 floats; views A then B (RGBA8); placements
    const char *path = getenv("DM_OOT_IMPOSTOR_FILE");
    if (!path || !*path) path = "/sdcard/Android/data/dev.nxnative.android/files/impostor/oot_impostor.atl";
    FILE *f = fopen(path, "rb");
    if (!f) { VRED("oot impostor: %s cannot be read: off", path); return 0; }
    uint32_t h[5] = {0}; int ok = fread(h, 4, 5, f) == 5 && h[0] == 0x41494d44u && h[1] == 3 && h[2] && h[2] <= 64 && h[3] && h[3] <= 64 && h[4] && h[4] <= 128;
    if (ok) {
        g_impo.ntypes = h[2]; g_impo.views = h[3]; g_impo.size = h[4];
        size_t np = (size_t)2 * h[2] * h[3] * h[4] * h[4] * 4;
        g_impo.pix = malloc(np);
        ok = g_impo.pix && fseek(f, (long)h[2] * (48 + 20), SEEK_CUR) == 0 && fread(g_impo.pix, 1, np, f) == np && fread(&g_impo.ninst, 4, 1, f) == 1 && g_impo.ninst && g_impo.ninst <= 65536;
        if (ok) { g_impo.inst = malloc(sizeof(impo_inst) * g_impo.ninst); ok = g_impo.inst && fread(g_impo.inst, sizeof(impo_inst), g_impo.ninst, f) == g_impo.ninst; }
        for (uint32_t i = 0; ok && i < g_impo.ninst; i++) ok = g_impo.inst[i].t < g_impo.ntypes && g_impo.inst[i].ext > 0 && g_impo.inst[i].ext < 200 && g_impo.inst[i].rmax > 0;
    }
    fclose(f);
    if (!ok) { VRED("oot impostor: %s is not an atlas of version 3 (or is cut): off", path); free(g_impo.pix); free(g_impo.inst); g_impo.pix = NULL; g_impo.inst = NULL; return 0; }
    return 1;
}
static int vka_impostor_init(void) {
    if (g_impo.tried) return g_impo.ok;
    g_impo.tried = 1;
    if (!V.push_desc) { VRED("oot impostor: push descriptors not supported: off"); return 0; }
    if (!impo_load()) return 0;
    if (2 * g_impo.ntypes * g_impo.views > V.props.limits.maxImageArrayLayers) { VRED("oot impostor: %u layers > the device's %u: off", 2 * g_impo.ntypes * g_impo.views, V.props.limits.maxImageArrayLayers); return 0; }
    VkDescriptorSetLayoutBinding b[3] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                         {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                         {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 3, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 24 * sizeof(float)};
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.0f};
    VkSamplerCreateInfo nsi = si; nsi.magFilter = nsi.minFilter = VK_FILTER_NEAREST;
    uint32_t layers = 2 * g_impo.ntypes * g_impo.views;
    VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {g_impo.size, g_impo.size, 1}, .mipLevels = 1,
                             .arrayLayers = layers, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_impostor_vert_spv, .pCode = vka_impostor_vert_spv};
    VkShaderModuleCreateInfo mf = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_impostor_frag_spv, .pCode = vka_impostor_frag_spv};
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_impo.dsl);
    if (!r) { VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_impo.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
              r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_impo.lay); }
    if (!r) r = vk.vkCreateSampler(V.dev, &si, NULL, &g_impo.smp);
    if (!r) r = vk.vkCreateSampler(V.dev, &nsi, NULL, &g_impo.nsmp);
    if (!r) r = vk.vkCreateImage(V.dev, &ici, NULL, &g_impo.img);
    if (!r) {
        VkMemoryRequirements mr = {0}; vk.vkGetImageMemoryRequirements(V.dev, g_impo.img, &mr);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
        r = ai.memoryTypeIndex == UINT32_MAX ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vk.vkAllocateMemory(V.dev, &ai, NULL, &g_impo.mem);
    }
    if (!r) r = vk.vkBindImageMemory(V.dev, g_impo.img, g_impo.mem, 0);
    if (!r) {
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_impo.img, .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers}};
        r = vk.vkCreateImageView(V.dev, &vi, NULL, &g_impo.view);
    }
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &vs);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mf, NULL, &fs);
    if (!r) {
        VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
        VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                     .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT, .alphaToCoverageEnable = VK_TRUE};
        VkPipelineDepthStencilStateCreateInfo dss = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE,
                                                     .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL};
        VkPipelineColorBlendAttachmentState ba = {.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT};
        VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
        VkFormat cf = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &cf, .depthAttachmentFormat = VK_FORMAT_D32_SFLOAT};
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
                                           .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &dss, .pColorBlendState = &cb,
                                           .pDynamicState = &ds, .layout = g_impo.lay};
        r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &g_impo.pipe);
    }
    if (vs) vk.vkDestroyShaderModule(V.dev, vs, NULL);
    if (fs) vk.vkDestroyShaderModule(V.dev, fs, NULL);
    if (r) { VRED("oot impostor: setup failed (%d): off", r); return 0; }
    VLOG("oot impostor: on (%u types x %u views of %u^2, %u placements; own pass before the haze)", g_impo.ntypes, g_impo.views, g_impo.size, g_impo.ninst);
    return g_impo.ok = 1;
}
static int impo_upload(void) {   // the atlas into its image, once (the pixels are freed after)
    size_t n = (size_t)2 * g_impo.ntypes * g_impo.views * g_impo.size * g_impo.size * 4;
    vka_span sp;
    if (!vka_scratch(n, 16, &sp)) return 0;
    memcpy(sp.ptr, g_impo.pix, n);
    vka_img_barrier(g_cb, g_impo.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    VkBufferImageCopy bc = {.bufferOffset = sp.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 2 * g_impo.ntypes * g_impo.views}, .imageExtent = {g_impo.size, g_impo.size, 1}};
    vk.vkCmdCopyBufferToImage(g_cb, sp.buf, g_impo.img, VK_IMAGE_LAYOUT_GENERAL, 1, &bc);
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    free(g_impo.pix); g_impo.pix = NULL;
    return g_impo.up = 1;
}
static float impo_env(const char *k, double def, double lo, double hi) { double v = VKA_ENVF(k, def); return (float)(v < lo ? lo : v > hi ? hi : v); }   // live
// No render pass open; src = the scene colour (R11G11B10F), d = its D32 depth at level dlv, same size (checked by the caller)
static void vka_impostor_draw(vka_img *src, vka_img *d, uint32_t dlv) {
    if (!vka_impostor_init()) return;
    uint64_t vf = vka_frame();
    if (vf - g_impo.log_frame >= 600) {
        if (g_impo.frames) VLOG("oot impostor: %u frames, drawn %u, no camera %u, no depth fog %u; cards a frame %.0f (most %u)", g_impo.frames, g_impo.drawn, g_impo.nocam, g_impo.nofog,
                                (double)g_impo.cards_sum / (g_impo.drawn ? g_impo.drawn : 1), g_impo.cards_max);
        g_impo.log_frame = vf; g_impo.frames = g_impo.drawn = g_impo.nocam = g_impo.nofog = g_impo.cards_max = 0; g_impo.cards_sum = 0;
    }
    g_impo.frames++;
    float nearm = impo_env("DM_OOT_IMPOSTOR_NEAR", VKA_ENVF("DM_OOT_LIFE_CAP", 0.0), 0.0, 5000.0);
    if (!(nearm > 0)) return;   // nothing taken away: no cards
    if (!g_dfog_avgv || dfog_opacity() <= 0) {   // the light comes from the depth fog's average: without the fog there is no image (first frame) or only a stale one
        VRED_ONCE("oot impostor: needs the depth fog for its light (DM_VK_NEBEL, DM_VK_DEPTH_FOG or DM_OOT_DYNAMIC_FOG): no cards while it is off");
        g_impo.nofog++; return;
    }
    float fade = impo_env("DM_OOT_IMPOSTOR_FADE", 20.0, 0.0, 200.0), farm = impo_env("DM_OOT_IMPOSTOR_FAR", 1000.0, 50.0, 5000.0);
    uint64_t pl = atomic_load_explicit(&g_dfog_planes, memory_order_relaxed);
    uint32_t pa = (uint32_t)pl, pb = (uint32_t)(pl >> 32); float n, f; memcpy(&n, &pa, 4); memcpy(&f, &pb, 4);
    pano_cam cam;
    if (!(n > 0 && f > n) || !pano_cam_at(vka_present_last_fill(), &cam) || !(cam.c[12] > 0.01f && cam.c[13] > 0.1f)) { g_impo.nocam++; return; }
    const float *R = cam.c, *U = cam.c + 3, *F = cam.c + 6, *P = cam.c + 9;
    // this frame's cards: in the band, in front of the camera (a card's whole width), and nearer than the far plane
    vka_span ib;
    if (!vka_scratch((VkDeviceSize)g_impo.ninst * 32, V.sb_align ? V.sb_align : 16, &ib)) return;
    float *o = (float *)ib.ptr; uint32_t nc = 0;
    float lo = nearm - 0.5f * fade, lim = fminf(farm, f);
    for (uint32_t i = 0; i < g_impo.ninst; i++) {
        const impo_inst *q = &g_impo.inst[i];
        float dx = q->x - P[0], dz = q->z - P[2], dy = q->y + q->cy - P[1], dh = sqrtf(dx * dx + dz * dz);
        if (dh < lo || dh > lim || dh > q->rmax || dx * F[0] + dy * F[1] + dz * F[2] < -q->ext) continue;
        float *w = o + 8 * nc++;
        w[0] = q->x; w[1] = q->y; w[2] = q->z; w[3] = q->yaw; w[4] = q->sc; w[5] = q->cy; w[6] = q->ext; w[7] = (float)q->t;
    }
    if (nc > g_impo.cards_max) g_impo.cards_max = nc;
    if (!nc) return;
    VkImageView cv = vka_view(src, src->f.view ? src->f.view : src->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, NULL);
    VkImageView dv = vka_view(d, d->f.view ? d->f.view : d->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, dlv, 1, 0, 1, NULL);
    if (!cv || !dv) return;
    vka_disp_settle(g_cb);
    if (!g_impo.up && !impo_upload()) return;
    float pc[24] = {R[0], R[1], R[2], cam.c[12], U[0], U[1], U[2], cam.c[13], F[0], F[1], F[2], n, P[0], P[1], P[2], f,
                    nearm, fade, lim, (float)g_impo.views, 16.0f, 20.0f,
                    impo_env("DM_OOT_IMPOSTOR_LIGHT", 160.0, 0.0, 1000.0) / 100.0f, impo_env("DM_OOT_IMPOSTOR_SUN", 100.0, 0.0, 100.0) / 100.0f};
    // the scene's colour and depth written before this pass loads them
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                      VK_ACCESS_SHADER_READ_BIT);
    VkDescriptorImageInfo ii[2] = {{g_impo.smp, g_impo.view, VK_IMAGE_LAYOUT_GENERAL}, {g_impo.nsmp, g_dfog_avgv, VK_IMAGE_LAYOUT_GENERAL}};
    VkDescriptorBufferInfo bi = {ib.buf, ib.off, (VkDeviceSize)nc * 32};
    VkWriteDescriptorSet wr[3] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[0]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[1]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi}};
    uint32_t w = src->w, h = src->h;
    VkRect2D area = {{0, 0}, {w, h}}; VkViewport v = {0, 0, (float)w, (float)h, 0.0f, 1.0f};
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = cv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingAttachmentInfo da = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = area, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca, .pDepthAttachment = &da};
    vk.vkCmdBeginRendering(g_cb, &ri);
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_impo.pipe);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_impo.lay, 0, 3, wr);
    vk.vkCmdSetViewport(g_cb, 0, 1, &v); vk.vkCmdSetScissor(g_cb, 0, 1, &area);
    vk.vkCmdPushConstants(g_cb, g_impo.lay, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, pc);
    vk.vkCmdDraw(g_cb, 4, nc, 0, 0);
    vk.vkCmdEndRendering(g_cb);
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT);
    vka_dyn_invalidate();   // our pipeline replaced the game's bound state
    vka_img_written(src);
    d->sampled_read = 1; if (d->par) d->par->sampled_read = 1;
    vka_dc_note_read(d, VK_IMAGE_ASPECT_DEPTH_BIT);   // the depth is read after its pass: its store is kept
    g_impo.drawn++; g_impo.cards_sum += nc;
}
