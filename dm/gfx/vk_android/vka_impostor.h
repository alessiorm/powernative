// DM_OOT_IMPOSTOR=1 (live, default 0; Ocarina of Time only): cards for the rocks and bare trees DM_OOT_LIFE_CAP takes away (bcdec/IMPOSTOR-RING-2026-12-08.md).
// The atlas and the placements come from one file, made on the PC from the game's own models and the Hyrule Field (adult) placement (bcdec/assetpipe/impostor_bake.py):
// DM_OOT_IMPOSTOR_FILE (default /sdcard/Android/data/dev.nxnative.android/files/impostor/oot_impostor.atl), read once.
// Which cards stand: a placement LIFE_CAP checked with its capped radius within DM_OOT_IMPOSTOR_STALE_MS (2000; oot_life.h slot, matched by position, type checked: so no
// card in rooms, the child's field or other maps) and not marked alive, farther than DM_OOT_IMPOSTOR_NEAR (default DM_OOT_LIFE_CAP + 5) dithered over _FADE (10): the
// game creates at the cap and deletes at cap + 10, the card comes in over that band. The slot's times alone do not say the model is gone (the display check is stateless).
// Beyond the game's own display radius x scale no card either.
// Drawn in grass c's place (vka_draw.c, the depth fog hook): its own LOAD/STORE pass on the scene's colour (R11G11B10F) and depth, before the haze, which then lies over the
// cards by their depth. Outline: discard below the dithered coverage (vka_impostor.frag). Light from the depth fog's average and sun texels (without the fog this pass makes that average itself).
// Included by vka_draw.c after vka_grass_c.h (pano_cam, g_dfog_planes, g_dfog_avgv, dfog_opacity).
// Live: DM_OOT_IMPOSTOR_NEAR=<m> (default DM_OOT_LIFE_CAP + 5), _FADE=<m> (10), _FAR=<m> (1000), _LIGHT=<percent> (400: the linear albedo x the horizon average, V), _SUN=<percent> (100), _STALE_MS.
// The rings (DM_OOT_RING_A/_B/_C, oot_ring.h; bcdec/PREACTOR-RINGE-STAND-2026-12-09.md): while any is on, a card stands for each atlas placement whose model calcView's gate
// (oot_cull.c) saw within 0.5 s, coverage oot_ring_alpha() by the horizontal distance from this pass's camera, which it publishes for the gates (oot_ring_cam). The gate hides
// the model in the hiding depth while this pass runs (its heartbeat). Without the depth fog (DM_VK_NEBEL off) the light average is made here (one dispatch).
// Cost (V): <= ~480 cards x 4 vertices, ~100 pixels each, one pass load/store: 0.2-0.4 ms. Log every 600 frames: "oot impostor: ...".
#pragma once
#include <stdio.h>
#include "vka_impostor_spv.h"
#include "../../host/android/oot_life.h"
#include "../../host/android/oot_ring.h"
#include <time.h>
typedef struct { float x, y, z, yaw, sc, cy, ext; uint32_t t; float rmax; } impo_inst;   // rmax: the game's own display radius x scale (beyond it the game hides the object too)
static struct {
    int tried, ok, up; VkPipeline pipe; VkPipelineLayout lay; VkDescriptorSetLayout dsl; VkSampler smp, nsmp;
    VkImage img; VkDeviceMemory mem; VkImageView view;
    uint32_t ntypes, views, size, mips, ninst; size_t npix; uint8_t *pix; impo_inst *inst;
    struct { uint64_t entry; int32_t idx; } match[OOT_LIFE_SLOTS];   // slot -> placement (-1: none in this atlas), redone when the slot's entry changes
    uint64_t log_frame; uint32_t frames, drawn, nocam, nofog, cards_max, nomatch, typemis, ownavg, fresh; uint64_t cards_sum, ring_sum[3];
    oot_ring_cfg rc; uint64_t rc_frame;
    oot_ring_tab_t tab; float *tp; int32_t *thead, *tnext; _Atomic uint64_t *tseen;   // the placements for calcView's ring gate (oot_ring.h), made once after loading
} g_impo;
static void impo_ring_table(void) {   // published once; never freed (the gate may read it any time)
    uint32_t n = g_impo.ninst;
    g_impo.tp = malloc(sizeof(float) * 4 * n); g_impo.thead = malloc(sizeof(int32_t) * OOT_RING_HASH); g_impo.tnext = malloc(sizeof(int32_t) * n);
    g_impo.tseen = calloc(n, sizeof(_Atomic uint64_t));
    if (!g_impo.tp || !g_impo.thead || !g_impo.tnext || !g_impo.tseen) { VRED("oot impostor: no memory for the ring table: rings hide nothing"); return; }
    for (int i = 0; i < OOT_RING_HASH; i++) g_impo.thead[i] = -1;
    for (uint32_t i = 0; i < n; i++) {
        const impo_inst *q = &g_impo.inst[i];
        g_impo.tp[4 * i] = q->x; g_impo.tp[4 * i + 1] = q->y + q->cy; g_impo.tp[4 * i + 2] = q->z; g_impo.tp[4 * i + 3] = q->ext;
        uint32_t b = oot_ring_bucket((int32_t)floorf(q->x / OOT_RING_CELL), (int32_t)floorf(q->z / OOT_RING_CELL));
        g_impo.tnext[i] = g_impo.thead[b]; g_impo.thead[b] = (int32_t)i;
    }
    g_impo.tab = (oot_ring_tab_t){n, g_impo.tp, g_impo.thead, g_impo.tnext, g_impo.tseen};
    atomic_store_explicit(&oot_ring_tab, &g_impo.tab, memory_order_release);
}
static int vka_impostor_on(void) {
    return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_OOT_IMPOSTOR", 0) == 1;
}
static int impo_load(void) {   // the file: 'DMIA', version 4, types, views, size, mips; per type a name and 5 floats; per mip level views A then B (RGBA8, sRGB colour); placements
    const char *path = getenv("DM_OOT_IMPOSTOR_FILE");
    if (!path || !*path) path = "/sdcard/Android/data/dev.nxnative.android/files/impostor/oot_impostor.atl";
    FILE *f = fopen(path, "rb");
    if (!f) { VRED("oot impostor: %s cannot be read: off", path); return 0; }
    uint32_t h[6] = {0}; int ok = fread(h, 4, 6, f) == 6 && h[0] == 0x41494d44u && h[1] == 4 && h[2] && h[2] <= 64 && h[3] && h[3] <= 64 && h[4] && h[4] <= 128 && h[5] && h[5] <= 8 && (h[4] >> (h[5] - 1));
    if (ok) {
        g_impo.ntypes = h[2]; g_impo.views = h[3]; g_impo.size = h[4]; g_impo.mips = h[5];
        size_t np = 0;
        for (uint32_t l = 0; l < h[5]; l++) np += (size_t)2 * h[2] * h[3] * (h[4] >> l) * (h[4] >> l) * 4;
        g_impo.npix = np;
        g_impo.pix = malloc(np);
        ok = g_impo.pix && fseek(f, (long)h[2] * (48 + 20), SEEK_CUR) == 0 && fread(g_impo.pix, 1, np, f) == np && fread(&g_impo.ninst, 4, 1, f) == 1 && g_impo.ninst && g_impo.ninst <= 65536;
        if (ok) { g_impo.inst = malloc(sizeof(impo_inst) * g_impo.ninst); ok = g_impo.inst && fread(g_impo.inst, sizeof(impo_inst), g_impo.ninst, f) == g_impo.ninst; }
        for (uint32_t i = 0; ok && i < g_impo.ninst; i++) ok = g_impo.inst[i].t < g_impo.ntypes && g_impo.inst[i].ext > 0 && g_impo.inst[i].ext < 200 && g_impo.inst[i].rmax > 0;
    }
    fclose(f);
    if (!ok) { VRED("oot impostor: %s is not an atlas of version 4 (or is cut): off", path); free(g_impo.pix); free(g_impo.inst); g_impo.pix = NULL; g_impo.inst = NULL; return 0; }
    return 1;
}
static int vka_impostor_init(void) {
    if (g_impo.tried) return g_impo.ok;
    g_impo.tried = 1;
    if (!V.push_desc) { VRED("oot impostor: push descriptors not supported: off"); return 0; }
    if (!impo_load()) return 0;
    for (int i = 0; i < OOT_LIFE_SLOTS; i++) g_impo.match[i].idx = -1;
    if (2 * g_impo.ntypes * g_impo.views > V.props.limits.maxImageArrayLayers) { VRED("oot impostor: %u layers > the device's %u: off", 2 * g_impo.ntypes * g_impo.views, V.props.limits.maxImageArrayLayers); return 0; }
    VkDescriptorSetLayoutBinding b[3] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                         {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                         {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 3, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 24 * sizeof(float)};
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR, .maxLod = (float)(g_impo.mips - 1)};
    VkSamplerCreateInfo nsi = si; nsi.magFilter = nsi.minFilter = VK_FILTER_NEAREST; nsi.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST; nsi.maxLod = 0.0f;
    uint32_t layers = 2 * g_impo.ntypes * g_impo.views;
    VkImageCreateInfo ici = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {g_impo.size, g_impo.size, 1}, .mipLevels = g_impo.mips,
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
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, g_impo.mips, 0, layers}};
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
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};   // outline by discard (review 08.12.: A2C at one sample is no cheaper on PowerVR)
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
    impo_ring_table();
    VLOG("oot impostor: on (%u types x %u views of %u^2, %u mips, %u placements; cards follow the LIFE_CAP slots, in ring mode the models calcView sees; own pass before the haze)",
         g_impo.ntypes, g_impo.views, g_impo.size, g_impo.mips, g_impo.ninst);
    return g_impo.ok = 1;
}
static int impo_upload(void) {   // the atlas into its image, once (the pixels are freed after)
    size_t n = g_impo.npix;
    vka_span sp;
    if (!vka_scratch(n, 16, &sp)) return 0;
    memcpy(sp.ptr, g_impo.pix, n);
    vka_img_barrier(g_cb, g_impo.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    VkBufferImageCopy bc[8]; VkDeviceSize off = sp.off;
    for (uint32_t l = 0; l < g_impo.mips; l++) {
        uint32_t sz = g_impo.size >> l;
        bc[l] = (VkBufferImageCopy){.bufferOffset = off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 2 * g_impo.ntypes * g_impo.views}, .imageExtent = {sz, sz, 1}};
        off += (VkDeviceSize)2 * g_impo.ntypes * g_impo.views * sz * sz * 4;
    }
    vk.vkCmdCopyBufferToImage(g_cb, sp.buf, g_impo.img, VK_IMAGE_LAYOUT_GENERAL, g_impo.mips, bc);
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
        uint32_t dn = g_impo.drawn ? g_impo.drawn : 1;
        if (g_impo.frames) VLOG("oot impostor: %u frames, drawn %u, no camera %u, no depth fog %u, own light average %u; cards a frame %.0f (most %u; rings A %.0f B %.0f C %.0f); fresh slots %u, without a card %u, type mismatch %u",
                                g_impo.frames, g_impo.drawn, g_impo.nocam, g_impo.nofog, g_impo.ownavg, (double)g_impo.cards_sum / dn, g_impo.cards_max,
                                (double)g_impo.ring_sum[0] / dn, (double)g_impo.ring_sum[1] / dn, (double)g_impo.ring_sum[2] / dn, g_impo.fresh, g_impo.nomatch, g_impo.typemis);
        g_impo.log_frame = vf; g_impo.frames = g_impo.drawn = g_impo.nocam = g_impo.nofog = g_impo.cards_max = g_impo.nomatch = g_impo.typemis = g_impo.ownavg = g_impo.fresh = 0; g_impo.cards_sum = 0;
        memset(g_impo.ring_sum, 0, sizeof g_impo.ring_sum);
    }
    g_impo.frames++;
    if (!g_impo.rc_frame || vf - g_impo.rc_frame >= 15) { oot_ring_read(&g_impo.rc); g_impo.rc_frame = vf; }   // live, about twice a second
    int ring = oot_ring_any(&g_impo.rc);
    float cap = (float)VKA_ENVF("DM_OOT_LIFE_CAP", 0.0);
    if (!ring && !(cap > 0)) return;   // nothing taken away: no cards
    // the slot's times only say LIFE_CAP checks this placement with the capped radius, not that the model is gone (rea-terrain 08.12.: the display check is stateless
    // and may run for shown models too). So the distance decides: created at the cap, deleted at cap + 10 (DeleteRadiusOffset) -> the card dithers in over cap .. cap + 10
    float nearm = impo_env("DM_OOT_IMPOSTOR_NEAR", cap + 5.0, 1.0, 5000.0);
    int op = dfog_opacity(), ownavg = !(op > 0 && op <= 100);   // the fog pass makes the light average; without it this pass makes its own (below)
    if (ownavg) g_impo.nofog++;
    float fade = impo_env("DM_OOT_IMPOSTOR_FADE", 10.0, 0.0, 200.0), farm = impo_env("DM_OOT_IMPOSTOR_FAR", 1000.0, 50.0, 5000.0);
    uint64_t pl = atomic_load_explicit(&g_dfog_planes, memory_order_relaxed);
    uint32_t pa = (uint32_t)pl, pb = (uint32_t)(pl >> 32); float n, f; memcpy(&n, &pa, 4); memcpy(&f, &pb, 4);
    pano_cam cam;
    int held = 0;   // a present without its own camera keeps the one before (as the haze: no blink)
    if (!(n > 0 && f > n) || !pano_cam_hold(vka_present_last_fill(), &cam, &held) || !(cam.c[12] > 0.01f && cam.c[13] > 0.1f)) { g_impo.nocam++; return; }
    if (ownavg && (!dfog_pipeline() || !g_dfog_cpipe || (!g_dfog_n_up && !dfog_noise_upload()) || !g_dfog_avgv)) {
        VRED_ONCE("oot impostor: no light average without the depth fog (its pipeline failed): no cards"); return;
    }
    const float *R = cam.c, *U = cam.c + 3, *F = cam.c + 6, *P = cam.c + 9;
    // this frame's cards: the placements LIFE_CAP holds back right now, in front of the camera (a card's whole width), within the game's radius and the far plane
    vka_span ib;
    if (!vka_scratch((VkDeviceSize)g_impo.ninst * 32, V.sb_align ? V.sb_align : 16, &ib)) return;
    float *o = (float *)ib.ptr; uint32_t nc = 0;
    float lo = nearm - 0.5f * fade, lim = fminf(farm, f);
    (void)held;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec, stale = (uint64_t)impo_env("DM_OOT_IMPOSTOR_STALE_MS", 2000.0, 50.0, 60000.0) * 1000000ull;
    if (ring) {   // publish this camera for the hiding gates (the game camera, not every camera oot_wide.c sees), then the placements whose model calcView saw lately
        uint32_t ca, cb; memcpy(&ca, &P[0], 4); memcpy(&cb, &P[2], 4);
        atomic_store_explicit(&oot_ring_cam, (uint64_t)cb << 32 | ca | (ca | cb ? 0 : 1), memory_order_relaxed);   // never 0 (= none)
        for (uint32_t i = 0; g_impo.tseen && i < g_impo.ninst; i++) {
            uint64_t sn = atomic_load_explicit(&g_impo.tseen[i], memory_order_relaxed);
            if (!sn || (int64_t)(now - sn) > 500000000) continue;
            g_impo.fresh++;
            const impo_inst *q = &g_impo.inst[i];
            float dx = q->x - P[0], dz = q->z - P[2], dy = q->y + q->cy - P[1], dh = sqrtf(dx * dx + dz * dz);
            if (dh > lim || dx * F[0] + dy * F[1] + dz * F[2] < -q->ext) continue;
            float a = oot_ring_alpha(&g_impo.rc, dh);
            if (!(a > 0)) continue;
            int ri = oot_ring_index(&g_impo.rc, dh); g_impo.ring_sum[ri < 0 ? 0 : ri]++;
            float *w = o + 8 * nc++;
            w[0] = q->x; w[1] = q->y; w[2] = q->z; w[3] = q->yaw; w[4] = a; w[5] = q->cy; w[6] = q->ext; w[7] = (float)q->t;
        }
    }
    for (uint32_t k = 0; !ring && k < OOT_LIFE_SLOTS && nc < g_impo.ninst; k++) {
        oot_life_slot_t *sl = &oot_life_slot[k];
        uint64_t e = atomic_load_explicit(&sl->entry, memory_order_acquire);
        if (!e) continue;
        uint64_t cn = atomic_load_explicit(&sl->created_ns, memory_order_acquire), an = atomic_load_explicit(&sl->alive_ns, memory_order_acquire);
        if ((int64_t)(now - cn) > (int64_t)stale || (!ring && cn <= an)) continue;   // not checked lately (another map, a room), or (LIFE_CAP) a real actor stands
        g_impo.fresh++;
        if (g_impo.match[k].entry != e) {   // a new entry in this slot: find its placement once
            float sx = sl->pos[0], sy = sl->pos[1], sz = sl->pos[2]; int32_t best = -1;
            for (uint32_t i = 0; i < g_impo.ninst; i++) {
                const impo_inst *q = &g_impo.inst[i];
                if (fabsf(q->x - sx) < 0.3f && fabsf(q->z - sz) < 0.3f && fabsf(q->y - sy) < 1.0f) { best = (int32_t)i; break; }
            }
            g_impo.match[k].entry = e; g_impo.match[k].idx = best;
        }
        if (g_impo.match[k].idx < 0) { g_impo.nomatch++; atomic_store_explicit(&sl->card, -1, memory_order_release); continue; }
        const impo_inst *q = &g_impo.inst[g_impo.match[k].idx];
        if ((uint32_t)sl->type != q->t) { g_impo.typemis++; atomic_store_explicit(&sl->card, -1, memory_order_release); continue; }
        atomic_store_explicit(&sl->card, 1, memory_order_release);   // the game may hide this one (oot_life.c), the card stands for it
        float dx = q->x - P[0], dz = q->z - P[2], dy = q->y + q->cy - P[1], dh = sqrtf(dx * dx + dz * dz), a;
        if (dh > lim || dx * F[0] + dy * F[1] + dz * F[2] < -q->ext) continue;
        if (ring) a = oot_ring_alpha(&g_impo.rc, dh);   // the rings' own band, the same distance oot_life.c hides by
        else { if (dh < lo || dh > q->rmax) continue; float t = fade > 0.1f ? (dh - lo) / fade : 1.0f; t = t < 0 ? 0 : t > 1 ? 1 : t; a = t * t * (3.0f - 2.0f * t); }
        if (!(a > 0)) continue;
        if (ring) { int ri = oot_ring_index(&g_impo.rc, dh); g_impo.ring_sum[ri < 0 ? 0 : ri]++; }
        float *w = o + 8 * nc++;
        w[0] = q->x; w[1] = q->y; w[2] = q->z; w[3] = q->yaw; w[4] = a; w[5] = q->cy; w[6] = q->ext; w[7] = (float)q->t;
    }
    if (nc > g_impo.cards_max) g_impo.cards_max = nc;
    if (ring) atomic_store_explicit(&oot_ring_pass_ns, now, memory_order_relaxed);   // the pass runs: oot_life.c may hide
    if (!nc) return;
    VkImageView cv = vka_view(src, src->f.view ? src->f.view : src->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, NULL);
    VkImageView dv = vka_view(d, d->f.view ? d->f.view : d->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, dlv, 1, 0, 1, NULL);
    if (!cv || !dv) return;
    vka_disp_settle(g_cb);
    if (!g_impo.up && !impo_upload()) return;
    float pc[24] = {R[0], R[1], R[2], cam.c[12], U[0], U[1], U[2], cam.c[13], F[0], F[1], F[2], n, P[0], P[1], P[2], f,
                    nearm, fade > 0.1f ? fade : 0.1f, lim, (float)g_impo.views, (float)(g_impo.views / 2), 20.0f,
                    impo_env("DM_OOT_IMPOSTOR_LIGHT", 400.0, 0.0, 2000.0) / 100.0f, impo_env("DM_OOT_IMPOSTOR_SUN", 100.0, 0.0, 100.0) / 100.0f};
    if (ownavg) {   // the light average as the fog pass makes it (vka_draw.c, day): horizon texel 0, sun texel 2, from this frame's colour and depth
        vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        VkDescriptorImageInfo cii[3] = {{g_dfog_smp, cv, VK_IMAGE_LAYOUT_GENERAL}, {g_dfog_smp, dv, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, g_dfog_avgv, VK_IMAGE_LAYOUT_GENERAL}};
        VkWriteDescriptorSet cwr[3] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &cii[0]},
                                       {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &cii[1]},
                                       {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &cii[2]}};
        float pa[20] = {0.07f, n, f, vka_depth_zero() ? 0.0f : 1.0f, R[0], R[1], R[2], cam.c[12], U[0], U[1], U[2], cam.c[13], F[0], F[1], F[2], 1.0f, P[0], P[1], P[2], lim};
        vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dfog_cpipe);
        vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dfog_clay, 0, 3, cwr);
        vk.vkCmdPushConstants(g_cb, g_dfog_clay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pa, pa);
        vk.vkCmdDispatch(g_cb, 1, 1, 1);
        vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        g_impo.ownavg++;
    }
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
