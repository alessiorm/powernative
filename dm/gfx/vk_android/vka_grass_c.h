// DM_VK_GRASS_C=1 (live, default 0; Ocarina of Time only): grass variant c, the dense stylised meadow (bcdec/GRAS-C-BUILD-2026-12-08.md). Grass b's way (vka_grass.h), its own
// shaders and state, so b stays as it is; with both on, both draw. Included by vka_draw.c after vka_grass.h (pano_cam, g_dfog_planes, now_ns).
//  1. compute vka_grass_c.comp: 96 x 96 world-fixed cells of 0.4 m (centre 13 m ahead of the camera, to 20 m from it), the ground found in the depth as in b; far cells thin
//     out from 12 m (LOD); green test white-balanced as in b, 4 taps, default threshold -0.15 and doubtful ground gets shorter grass instead of none; the tuft's colour is
//     stylised in the compute (a meadow green under the frame's light colour at the ground's own brightness) plus a flower colour
//  2. its own LOAD/STORE pass, three vkCmdDrawIndirect: near (< 8 m) 12 leaf blades a tuft (8 broad short, 4 tall), far 5 (3 + 2, wider), outer 8 (2.2x wide,
//     0.8x high); 9 strip vertices a blade. A second compute dispatch fills the outer list from a grid of 1.2 m (16 m to DM_VK_GRASS_C_REACH)
// Measured 08.12. (fine grid only): +0.4 ms, 7919 blades. With the outer ring (V): + ~1200 tufts x 70 vertices x 5 ns = ~0.4 ms + raster; compute
// and pass ~0.3 ms: ~1-1.3 ms in all (V), budget 2.5 ms. Hang safety as b: fixed loops, one tuft a cell, fixed vertex count. No subgroup operations, no discard, no blending.
// Log every 600 frames: "oot grass c: <blades> a frame (tufts near, far) ... cells a frame ending: ..." as b's line.
// Live, in percent unless said: DM_VK_GRASS_C_REACH=<m> (default 45, < 24 no outer ring), _FOOT (the foot's brightness, 25), _LEAN (rosette, 90), _BUSH (share of
// bush tufts, 2), _SAT (the stylised colour's share against the ground's, 80).
// DM_VK_GRASS_C_FAR=<2..7> (live, default 7 since v6: a closed cover): far blades a tuft, 5 saves ~30 % of the far vertices (below 7 a small step at 8 m).
// DM_VK_GRASS_C_GREEN=<-100..100> (live, default -15): the white-balanced score g'/r' - 1 in percent a cell needs. DM_VK_GRASS_C_TIME=1: GPU timestamps (disturb the tiler).
#pragma once
#define GC_CELLS 9216u
#define GC_NEAR 2048u
#define GC_TUFT 48u
static struct {
    int tried, ok; VkPipeline cpipe, gpipe; VkPipelineLayout lay; VkDescriptorSetLayout dsl; VkSampler smp;
    VkBuffer rb; VkDeviceMemory rm; uint32_t *rp;   // readback ring: 8 slots x 128 bytes (the three indirect commands, the reasons, the best green)
    VkBuffer mb; VkDeviceMemory mm; void *mp; float lastp[3]; int haslast;   // the cells' memory across frames (vka_grass_c.comp Mem): 2 x 9216 x 64 bytes, zeroed once
    VkQueryPool qp; PFN_vkCmdResetQueryPool qreset; PFN_vkCmdWriteTimestamp qwrite; PFN_vkGetQueryPoolResults qget; double tick;
    uint8_t slot_used[8], slot_timed[8];
    uint64_t t0, log_frame; uint64_t far_blades; uint32_t frames, drawn, nocam, noplanes, cnt_n; uint64_t near_sum, far_sum, outer_sum, why[7]; uint32_t max_t, green_best; double ms_sum, ms_max; uint32_t ms_n;
} g_gc;
static int vka_grass_c_on(void) {
    return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_VK_GRASS_C", 0) == 1;
}
static VkResult gc_hostbuf(VkDeviceSize size, VkBufferUsageFlags use, VkBuffer *b, VkDeviceMemory *m, void **p) {   // host visible, mapped for good
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = use};
    VkResult r = vk.vkCreateBuffer(V.dev, &bi, NULL, b);
    VkMemoryRequirements mr = {0};
    if (!r) vk.vkGetBufferMemoryRequirements(V.dev, *b, &mr);
    uint32_t t = r ? UINT32_MAX : vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
    if (!r && t == UINT32_MAX) t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (!r) r = t == UINT32_MAX ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vk.vkAllocateMemory(V.dev, &ai, NULL, m);
    if (!r) r = vk.vkBindBufferMemory(V.dev, *b, *m, 0);
    if (!r) r = vk.vkMapMemory(V.dev, *m, 0, VK_WHOLE_SIZE, 0, p);
    return r;
}
static int vka_grass_c_init(void) {
    if (g_gc.tried) return g_gc.ok;
    g_gc.tried = 1;
    if (!V.push_desc) { VRED("oot grass c: push descriptors not supported: off"); return 0; }
    VkShaderStageFlags all = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSetLayoutBinding b[6] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                         {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                         {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, all, NULL},
                                         {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                         {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, all, NULL},
                                         {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};   // the depth fog's average: the sun (texel 2)
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 6, .pBindings = b};
    VkPushConstantRange pc = {all, 0, 32 * sizeof(float)};
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.0f};
    VkShaderModuleCreateInfo mc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_grass_c_comp_spv, .pCode = vka_grass_c_comp_spv};
    VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_grass_c_vert_spv, .pCode = vka_grass_c_vert_spv};
    VkShaderModuleCreateInfo mf = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_grass_c_frag_spv, .pCode = vka_grass_c_frag_spv};
    VkShaderModule cs = VK_NULL_HANDLE, vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_gc.dsl);
    if (!r) { VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_gc.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
              r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_gc.lay); }
    if (!r) r = vk.vkCreateSampler(V.dev, &si, NULL, &g_gc.smp);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mc, NULL, &cs);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &vs);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mf, NULL, &fs);
    if (!r) {
        VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                           .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = cs, .pName = "main"}, .layout = g_gc.lay};
        r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &cpi, NULL, &g_gc.cpipe);
    }
    if (!r) {
        VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
        VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                     .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
        VkPipelineDepthStencilStateCreateInfo dss = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE,
                                                     .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL};
        VkPipelineColorBlendAttachmentState ba = {.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT};
        VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
        VkFormat cf = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &cf, .depthAttachmentFormat = VK_FORMAT_D32_SFLOAT};
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
                                           .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &dss, .pColorBlendState = &cb,
                                           .pDynamicState = &ds, .layout = g_gc.lay};
        r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &g_gc.gpipe);
    }
    if (cs) vk.vkDestroyShaderModule(V.dev, cs, NULL);
    if (vs) vk.vkDestroyShaderModule(V.dev, vs, NULL);
    if (fs) vk.vkDestroyShaderModule(V.dev, fs, NULL);
    if (!r) r = gc_hostbuf(8 * 128, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &g_gc.rb, &g_gc.rm, (void **)&g_gc.rp);   // the readback ring (the GPU copies the counts into it)
    if (!r) r = gc_hostbuf((2 * GC_CELLS + 1) * 64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &g_gc.mb, &g_gc.mm, &g_gc.mp);
    if (!r) memset(g_gc.mp, 0, (2 * GC_CELLS + 1) * 64);   // (key.w 0: no cell remembered yet)
    if (!r) {   // timestamps (optional: DM_VK_GRASS_C_TIME)
        PFN_vkCreateQueryPool create = (PFN_vkCreateQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCreateQueryPool");
        g_gc.qreset = (PFN_vkCmdResetQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCmdResetQueryPool");
        g_gc.qwrite = (PFN_vkCmdWriteTimestamp)vk.vkGetDeviceProcAddr(V.dev, "vkCmdWriteTimestamp");
        g_gc.qget = (PFN_vkGetQueryPoolResults)vk.vkGetDeviceProcAddr(V.dev, "vkGetQueryPoolResults");
        VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 16};
        double vka_ts_tick_ns(void); g_gc.tick = vka_ts_tick_ns(); if (!(g_gc.tick > 0)) g_gc.tick = V.props.limits.timestampPeriod;
        if (!create || !g_gc.qreset || !g_gc.qwrite || !g_gc.qget || !(g_gc.tick > 0) || create(V.dev, &qi, NULL, &g_gc.qp)) g_gc.qp = VK_NULL_HANDLE;
    }
    if (r) { VRED("oot grass c: setup failed (%d): off", r); return 0; }
    VLOG("oot grass c: on (96x96 cells of 0.4 m to 20 m: near 12 / far 5 leaf blades a tuft; 96x96 of 1.2 m from 16 m to DM_VK_GRASS_C_REACH: 8; own pass before the upscaler%s)", g_gc.qp ? "" : "; no timestamps");
    return g_gc.ok = 1;
}
static float gc_pct(const char *k, double def, double lo, double hi) { double v = VKA_ENVF(k, def); return (float)(v < lo ? lo : v > hi ? hi : v) / 100.0f; }   // live, in percent
static int gc_far(void) { int v = VKA_ENV("DM_VK_GRASS_C_FAR", 7); return v < 2 ? 2 : v > 7 ? 7 : v; }   // far blades a tuft (live, 2..7, default 7)
static float gc_green(void) { double v = VKA_ENVF("DM_VK_GRASS_C_GREEN", -15.0); return (float)(v < -100 ? -100 : v > 100 ? 100 : v) / 100.0f; }
static void vka_grass_c_log(uint64_t vf) {
    uint32_t s = (uint32_t)(vf & 7);
    if (g_gc.slot_used[s] && g_gc.rp) {   // this slot's counts are 8 frames old: done
        const uint32_t *q = g_gc.rp + s * 32; uint32_t nn = q[1], nf = q[5], no = q[9];
        if (nn <= GC_NEAR && nf <= GC_CELLS && no <= GC_CELLS) { g_gc.near_sum += nn; g_gc.far_sum += nf; g_gc.outer_sum += no; g_gc.far_blades += (uint64_t)nf * (q[4] + 2) / 9;
            g_gc.cnt_n++; if (nn + nf + no > g_gc.max_t) g_gc.max_t = nn + nf + no;
            for (int i = 0; i < 7; i++) g_gc.why[i] += q[12 + i];
            if (q[19] > g_gc.green_best) g_gc.green_best = q[19]; }
        g_gc.slot_used[s] = 0;
    }
    if (g_gc.slot_timed[s] && g_gc.qp) {
        uint64_t t[2];
        if (!g_gc.qget(V.dev, g_gc.qp, 2 * s, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) && t[1] > t[0]) {
            double ms = (double)(t[1] - t[0]) * g_gc.tick / 1e6; g_gc.ms_sum += ms; g_gc.ms_n++; if (ms > g_gc.ms_max) g_gc.ms_max = ms; }
        g_gc.slot_timed[s] = 0;
    }
    g_gc.frames++;
    if (vf < g_gc.log_frame + 600) return;
    if (g_gc.log_frame) {
        double cn = g_gc.cnt_n ? (double)g_gc.cnt_n : 1.0, tn = g_gc.near_sum / cn, tf = g_gc.far_sum / cn, to = g_gc.outer_sum / cn;
        char tm[96] = "";
        if (g_gc.ms_n) snprintf(tm, sizeof tm, "; GPU %.2f ms on average (%.2f at most, %u frames timed: rates of this run do not count)", g_gc.ms_sum / g_gc.ms_n, g_gc.ms_max, g_gc.ms_n);
        VLOG("oot grass c: %.0f blades a frame (tufts %.0f near, %.0f far, %.0f outer; at most %u tufts), drawn in %u of %u frames, skipped %u (no camera) %u (no planes)%s; "
             "cells a frame ending: range/LOD %.0f, view %.0f, no crossing %.0f, edge/sky %.0f, normal %.0f, not green %.0f (best score %.2f, needs %.2f), short %.0f",
             tn * 12 + g_gc.far_blades / cn + to * 8, tn, tf, to, g_gc.max_t, g_gc.drawn, g_gc.frames, g_gc.nocam, g_gc.noplanes, tm, g_gc.why[0] / cn, g_gc.why[1] / cn, g_gc.why[2] / cn,
             g_gc.why[3] / cn, g_gc.why[4] / cn, g_gc.why[5] / cn, g_gc.green_best ? g_gc.green_best / 1000.0 - 1.0 : -1.0, gc_green(), g_gc.why[6] / cn);
    }
    g_gc.log_frame = vf; g_gc.frames = g_gc.drawn = g_gc.nocam = g_gc.noplanes = g_gc.cnt_n = g_gc.max_t = g_gc.ms_n = 0;
    g_gc.near_sum = g_gc.far_sum = g_gc.outer_sum = g_gc.far_blades = 0; g_gc.ms_sum = g_gc.ms_max = 0; memset(g_gc.why, 0, sizeof g_gc.why); g_gc.green_best = 0;
}
// No render pass open; src = the scene colour (R11G11B10F), d = its D32 depth at level dlv, same size (checked by the caller)
static void vka_grass_c_draw(vka_img *src, vka_img *d, uint32_t dlv) {
    if (!vka_grass_c_init()) return;
    uint64_t vf = vka_frame();
    vka_grass_c_log(vf);
    // the camera held over a present without its own update, as the haze (pano_cam_hold; acceptance v3: grass gone 1-18 frames in 600, "no camera"); near and far from
    // that camera entry, the depth fog's planes only without one (the planes are the game thread's newest, not the drawn frame's)
    pano_cam cam; int held;
    if (!pano_cam_hold(vka_present_last_fill(), &cam, &held)) { g_gc.nocam++; return; }
    float n = cam.c[14], f = cam.c[15];
    if (!(n > 0 && f > n)) {
        uint64_t pl = atomic_load_explicit(&g_dfog_planes, memory_order_relaxed);
        uint32_t pa = (uint32_t)pl, pb = (uint32_t)(pl >> 32); memcpy(&n, &pa, 4); memcpy(&f, &pb, 4);
    }
    if (!(n > 0 && f > n)) { g_gc.noplanes++; return; }
    const float *R = cam.c, *U = cam.c + 3, *F = cam.c + 6, *P = cam.c + 9;
    if (!(cam.c[12] > 0.01f && cam.c[13] > 0.1f)) { g_gc.nocam++; return; }
    VkImageView cv = vka_view(src, src->f.view ? src->f.view : src->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, NULL);
    VkImageView dv = vka_view(d, d->f.view ? d->f.view : d->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, dlv, 1, 0, 1, NULL);
    if (!cv || !dv || !(src->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || !(d->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) { VRED_ONCE("oot grass c: scene colour or depth not sampled: off"); return; }
    // this frame's tufts ((2048 + 2 x 9216) x 48 bytes) and the three indirect commands, in the frame's scratch (host written: nothing to clear on the GPU)
    vka_span ts, cs;
    VkDeviceSize al = V.sb_align ? V.sb_align : 16, tsz = (VkDeviceSize)(GC_NEAR + 2 * GC_CELLS) * GC_TUFT;
    if (!vka_scratch(tsz, al, &ts) || !vka_scratch(128, al, &cs)) return;
    int nfar = gc_far();
    uint32_t c0[32] = {16 * 9 - 2, 0, 0, 0, (uint32_t)nfar * 9 - 2, 0, 0, 0, 8 * 9 - 2, 0, 0, 0};
    memcpy(cs.ptr, c0, sizeof c0);
    uint64_t t_now = now_ns(); if (!g_gc.t0) g_gc.t0 = t_now;
    float fl = sqrtf(F[0] * F[0] + F[2] * F[2]); float fx = fl > 1e-3f ? F[0] / fl : 0, fz = fl > 1e-3f ? F[2] / fl : 0;
    float pc[32] = {R[0], R[1], R[2], cam.c[12], U[0], U[1], U[2], cam.c[13], F[0], F[1], F[2], n, P[0], P[1], P[2], f,
                    0.4f, 20.0f, 8.0f, (float)fmod((double)(t_now - g_gc.t0) * 1e-9, 4096.0), P[0] + fx * 13.0f, P[2] + fz * 13.0f, 0.0f, 12.0f, gc_green(), 12.0f, 0, 0,
                    0.0f, 16.0f, gc_pct("DM_VK_GRASS_C_BUSH", 2, 0, 20), gc_pct("DM_VK_GRASS_C_SAT", 80, 0, 100)};   // ex: fine grid; bushes, stylised share (compute)
    pc[26] = gc_pct("DM_VK_GRASS_C_FOOT", 25, 0, 100); pc[27] = gc_pct("DM_VK_GRASS_C_LEAN", 90, 0, 200);
    float reach = (float)VKA_ENVF("DM_VK_GRASS_C_REACH", 45.0); reach = reach < 24.0f ? 0.0f : reach > 80.0f ? 80.0f : reach;   // the outer ring's far edge (m), < 24: none
    VkShaderStageFlags all = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT;
    // the sun from the depth fog's average (written by last frame's fog compute; none before the fog ran: the scene colour stands in, ctr.z 0 says so)
    VkDescriptorImageInfo ii[3] = {{g_gc.smp, dv, VK_IMAGE_LAYOUT_GENERAL}, {g_gc.smp, cv, VK_IMAGE_LAYOUT_GENERAL}, {g_gc.smp, g_dfog_avgv ? g_dfog_avgv : cv, VK_IMAGE_LAYOUT_GENERAL}};
    pc[22] = g_dfog_avgv ? 1.0f : 0.0f;   // ctr.z in the compute (the draws' base instance later)
    VkDescriptorBufferInfo tb = {ts.buf, ts.off, tsz}, cb = {cs.buf, cs.off, 128}, mbi = {g_gc.mb, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet wr[6] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[0]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[1]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 3, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &tb},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 4, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &cb},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 5, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &mbi},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 6, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[2]}};
    uint32_t s = (uint32_t)(vf & 7);
    int timed = g_gc.qp && VKA_ENV("DM_VK_GRASS_C_TIME", 0) == 1;
    vka_disp_settle(g_cb);
    if (timed) { g_gc.qreset(g_cb, g_gc.qp, 2 * s, 2); g_gc.qwrite(g_cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_gc.qp, 2 * s); }
    // a camera jump (> 20 m in a frame: a door, a warp, another area): the cells' memory and the white balance forgotten
    float jx = P[0] - g_gc.lastp[0], jy = P[1] - g_gc.lastp[1], jz = P[2] - g_gc.lastp[2];
    if (g_gc.haslast && jx * jx + jy * jy + jz * jz > 400.0f) {
        vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        vk.vkCmdFillBuffer(g_cb, g_gc.mb, 0, VK_WHOLE_SIZE, 0);
        vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    }
    g_gc.lastp[0] = P[0]; g_gc.lastp[1] = P[1]; g_gc.lastp[2] = P[2]; g_gc.haslast = 1;
    // the scene's colour and depth written before the compute reads them
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_gc.cpipe);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_gc.lay, 0, 6, wr);
    vk.vkCmdPushConstants(g_cb, g_gc.lay, all, 0, sizeof pc, pc);
    vk.vkCmdDispatch(g_cb, GC_CELLS / 64, 1, 1);
    if (reach > 0) {   // the outer grid: its own tufts and counter, so no barrier between the two; its circle from ~5 m behind the camera to reach ahead
        float po[32]; memcpy(po, pc, sizeof po);
        po[16] = 1.2f; po[17] = (reach + 5.0f) * 0.5f; po[20] = P[0] + fx * (reach - 5.0f) * 0.5f; po[21] = P[2] + fz * (reach - 5.0f) * 0.5f; po[28] = 1.0f;
        vk.vkCmdPushConstants(g_cb, g_gc.lay, all, 0, sizeof po, po);
        vk.vkCmdDispatch(g_cb, GC_CELLS / 64, 1, 1);
    }
    // the tufts and counts written before the indirect draws, the vertex shader and the readback copy read them; the compute's reads done before the pass writes
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                      VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    VkBufferCopy bc = {cs.off, (VkDeviceSize)s * 128, 128};
    vk.vkCmdCopyBuffer(g_cb, cs.buf, g_gc.rb, 1, &bc);
    g_gc.slot_used[s] = 1;
    uint32_t w = src->w, h = src->h;
    VkRect2D area = {{0, 0}, {w, h}}; VkViewport v = {0, 0, (float)w, (float)h, 0.0f, 1.0f};
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = cv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingAttachmentInfo da = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = area, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca, .pDepthAttachment = &da};
    vk.vkCmdBeginRendering(g_cb, &ri);
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_gc.gpipe);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_gc.lay, 0, 6, wr);
    vk.vkCmdSetViewport(g_cb, 0, 1, &v); vk.vkCmdSetScissor(g_cb, 0, 1, &area);
    pc[22] = 0.0f; pc[23] = 16.0f; pc[30] = 0.26f; pc[31] = 1.0f;   // the near draw: base 0, 16 blades a tuft; ex.zw: spread, width
    vk.vkCmdPushConstants(g_cb, g_gc.lay, all, 0, sizeof pc, pc);
    vk.vkCmdDrawIndirect(g_cb, cs.buf, cs.off, 1, 16);   // near: 12 blades a tuft
    pc[22] = (float)GC_NEAR; pc[23] = (float)nfar; pc[31] = 1.35f;
    vk.vkCmdPushConstants(g_cb, g_gc.lay, all, 0, sizeof pc, pc);
    vk.vkCmdDrawIndirect(g_cb, cs.buf, cs.off + 16, 1, 16);   // far: DM_VK_GRASS_C_FAR blades a tuft (the last 2 tall)
    pc[22] = (float)(GC_NEAR + GC_CELLS); pc[23] = 8.0f; pc[30] = 0.8f; pc[31] = 2.2f;
    vk.vkCmdPushConstants(g_cb, g_gc.lay, all, 0, sizeof pc, pc);
    vk.vkCmdDrawIndirect(g_cb, cs.buf, cs.off + 32, 1, 16);   // outer: 8 wide blades a tuft of 1.2 m
    vk.vkCmdEndRendering(g_cb);
    if (timed) { g_gc.qwrite(g_cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_gc.qp, 2 * s + 1); g_gc.slot_timed[s] = 1; }
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT);   // (host: the readback ring)
    vka_dyn_invalidate();   // our pipelines replaced the game's bound state (graphics and compute)
    vka_img_written(src);
    d->sampled_read = 1; if (d->par) d->par->sampled_read = 1;
    vka_dc_note_read(d, VK_IMAGE_ASPECT_DEPTH_BIT);   // the depth is read after its pass: its store is kept
    g_gc.drawn++;
}
