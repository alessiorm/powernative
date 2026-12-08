// PowerVR-conformant instanced grass renderer for Ocarina of Time (DM_OOT_GRASS=1, live, default 0):
// 1 instanced vkCmdDraw (4 vertices per blade, 2 opaque triangles, no compute shader, no discard) fed from cp_s2 (binding=69)
// captured at compute dispatch 47f9b38490dcf9a2. Included by vka_draw.c right after vka_pano.h.
// Review 03.12. (now Claude's): drawn only in the frame whose dispatch filled cp_s2 (older entries were ghost blades), only while the depth fog's pass runs anyway
// (no extra graphics / compute switch with the fog off), never from an offset off minStorageBufferOffsetAlignment; dispatch hits per frame and the buffer's valid
// entries are logged. The blades write depth and the pass stores it: the haze after it reads that depth (and later game passes may too).
// shortcut: the count is the buffer's size / 32 (no counter of the game's is known); the vertex shader drops NaN / zero entries; take the game's count once the dump shows it
#include "vka_grass_spv.h"

static int cpu_read(uint64_t addr, void *out, size_t n);
static int ssbo_desc(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *bi, int *in_place);

static struct {
    int tried;
    VkPipeline pipe;
    VkPipelineLayout lay;
    VkDescriptorSetLayout dsl;
    uint64_t s2_addr, s2_size, s2_frame;
    float m[12];
    int has_m;
    float cpos[3];
    int has_cpos;
    int dump_tries, dumped;
    int first_logged;
    float dyn_scale;
    uint64_t dyn_frame;
    uint64_t t0;
    uint64_t hit_frame; uint32_t hits_now, hits_max, multi_frames, frames, stale; uint64_t log_frame;   // dispatch hits per frame (several grass fields overwriting?)
} g_grass = { .dyn_scale = 1.0f };

// RE 03.12. (Claude): 47f9b384 is the TASK shader of the foliage mesh draws (shader_map.tsv: Foliage.Product.110 ts), never a compute dispatch, so the capture below
// never ran on a device without mesh shaders; and its cp_s2 (binding 69) is the translator's guest-address -> device-address table (function %60: binary search over
// 8192 x 32-byte ranges, then OpConvertUToPtr), not blades. DM_OOT_GRASS=2 logs the real chain instead (vka_grass_mesh_note below).
static int vka_grass_on(void) {
    return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_OOT_GRASS", 0) == 1;
}
static int vka_grass_mesh_on(void) {
    return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_OOT_GRASS", 0) == 2;
}
static int vka_grass_scr_on(void) {
    return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_OOT_GRASS", 0) == 3;
}

// DM_OOT_GRASS=3 (live, default 0): grass placed from the frame itself, without the game's list (user test 03.12.: "dass das Gras wenigstens erscheint"). Drawn inside
// DM_VK_NEBEL's own pass (no render pass of its own), before the haze, so the haze lies over it: one instanced vkCmdDraw, 3 vertices a blade, one instance a cell of a
// world-fixed 0.35 m grid within 18 m of the camera (~10.6k cells). glsl/vka_grass_scr.vert finds the ground on the cell's vertical line in the scene depth and grows a
// blade only where it is visible and the half-size scene copy is grass green; the fragment shader hides it where the scene is nearer (alpha, no discard).
// shortcut: blades found are not counted (the GPU decides; a counter needs vertex stores), the log gives cells and frames; count them if the review needs density numbers
// DM_OOT_GRASS_CELL=<m> (live, default 0.35, 0.12..1) cell size: half the size = four times the blades (user test 03.12.: "zu undicht"); DM_OOT_GRASS_RADIUS=<m> (live, default 18, 6..40)
static float gscr_clamp(double v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : (float)v; }
#define GSCR_CELL gscr_clamp(VKA_ENVF("DM_OOT_GRASS_CELL", 0.35), 0.12f, 1.0f)
#define GSCR_RADIUS gscr_clamp(VKA_ENVF("DM_OOT_GRASS_RADIUS", 18.0), 6.0f, 40.0f)
static struct { int tried; VkPipeline pipe; VkPipelineLayout lay; VkDescriptorSetLayout dsl; uint64_t t0, log_frame; uint32_t drawn, nocopy, frames; } g_gscr;
static VkPipeline vka_grass_scr_pipeline(void) {
    if (g_gscr.tried) return g_gscr.pipe;
    g_gscr.tried = 1;
    VkDescriptorSetLayoutBinding b[3] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                         {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL},
                                         {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 3, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 6 * sizeof(float)};
    VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_grass_scr_vert_spv, .pCode = vka_grass_scr_vert_spv};
    VkShaderModuleCreateInfo mf = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_grass_scr_frag_spv, .pCode = vka_grass_scr_frag_spv};
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_gscr.dsl);
    if (!r) { VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_gscr.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
              r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_gscr.lay); }
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &vs);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mf, NULL, &fs);
    if (!r) {
        VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                     .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
        VkPipelineDepthStencilStateCreateInfo dss = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState ba = {.blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA, .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                                  .colorBlendOp = VK_BLEND_OP_ADD, .srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .alphaBlendOp = VK_BLEND_OP_ADD,
                                                  .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT};
        VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
        VkFormat cf = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &cf};   // the haze's pass: colour only
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
                                           .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &dss, .pColorBlendState = &cb,
                                           .pDynamicState = &ds, .layout = g_gscr.lay};
        r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &g_gscr.pipe);
    }
    if (vs) vk.vkDestroyShaderModule(V.dev, vs, NULL);
    if (fs) vk.vkDestroyShaderModule(V.dev, fs, NULL);
    if (r) { VRED("oot grass screen: pipeline creation failed (%d): off", r); g_gscr.pipe = VK_NULL_HANDLE; }
    else VLOG("oot grass screen: on (cells %.2f m within %.0f m, from the frame's depth and colour)", GSCR_CELL, GSCR_RADIUS);
    return g_gscr.pipe;
}
// Inside the haze's open pass (colour only, viewport w x h), before its own draw: depth and copy views with their samplers, the haze's camera block, its planes.
// copy 0: no scene copy this frame (counted, nothing drawn)
static void vka_grass_scr_draw(VkImageView dv, VkSampler dsmp, VkImageView copy, VkSampler csmp, const VkDescriptorBufferInfo *ubi, float n, float gl, uint32_t w, uint32_t h) {
    uint64_t vf = vka_frame();
    g_gscr.frames++;
    uint32_t side = (uint32_t)ceilf(2.0f * GSCR_RADIUS / GSCR_CELL);
    if (vf >= g_gscr.log_frame + 600) {
        if (g_gscr.log_frame) VLOG("oot grass screen: up to %u blades (cells %u x %u of %.2f m, radius %.0f m) drawn in %u of %u haze frames, %u without the scene copy",
                                   side * side, side, side, GSCR_CELL, GSCR_RADIUS, g_gscr.drawn, g_gscr.frames, g_gscr.nocopy);
        g_gscr.log_frame = vf; g_gscr.drawn = g_gscr.nocopy = g_gscr.frames = 0;
    }
    if (!copy) { g_gscr.nocopy++; return; }
    VkPipeline pipe = vka_grass_scr_pipeline();
    if (!pipe) return;
    uint64_t t_now = now_ns(); if (!g_gscr.t0) g_gscr.t0 = t_now;
    float pc[6] = {n, gl, (float)fmod((double)(t_now - g_gscr.t0) * 1e-9, 4096.0), GSCR_CELL, GSCR_RADIUS, (float)side};
    VkDescriptorImageInfo ii[2] = {{dsmp, dv, VK_IMAGE_LAYOUT_GENERAL}, {csmp, copy, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet wr[3] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[0]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[1]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = ubi}};
    VkRect2D area = {{0, 0}, {w, h}}; VkViewport v = {0, 0, (float)w, (float)h, 0, 1};
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_gscr.lay, 0, 3, wr);
    vk.vkCmdPushConstants(g_cb, g_gscr.lay, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, pc);
    vk.vkCmdSetViewport(g_cb, 0, 1, &v); vk.vkCmdSetScissor(g_cb, 0, 1, &area);
    vk.vkCmdDraw(g_cb, 3, side * side, 0, 0);
    g_gscr.drawn++;
}

// DM_OOT_GRASS=2 (default 0, log only, nothing drawn): the foliage mesh draws that a device without mesh shaders skips, with the inputs task 47f9b384 reads
// (SPIR-V 03.12.): cp_c0 = the task stage's cbuf 0 (ubo[6][0]), rows 103 / 104 / 105 hold the guest addresses of cp_s1 / cp_s0 / cp_s3; cp_s0 = a list, u32 per
// workgroup at +64 + 4 * WorkgroupId; cp_s1's first 8 bytes = a 64-bit pointer P; the task reads the u32 at P + 4 * (list entry + 8) through raw global memory and
// splits it (>> 8, & 0xff); cp_s3 +160 / +180; cp_c3 = cbuf 3, rows 157, 161-163 (a 3x4 matrix). The task is found by the programs' library keys (no shader module:
// nothing has to resolve on a device without mesh shaders), the cbufs are read from the bound ranges (no walk). Every way out logs once (review nebel5 03.12.: the
// first version said nothing). One summary line every 600 frames, two dumps of the chain (first draw with the task, then >= 1800 frames later: does the list change?).
// Words are read as the CPU sees them at record time: what the GPU writes this frame (the FoliageShader compute, dropped by DM_VK_FOLIAGE_SKIP) is not in them yet
static struct { uint64_t frame, log_frame, dump_frame; uint32_t draws, fol, task, direct_wg, ind, frames, draws_tot, max_draws, fol_tot, task_tot; int dumps, sets; uint64_t set[8][2]; } g_gmesh;
static uint32_t gm_hash(const uint32_t *w, int n) { uint32_t h = 2166136261u; for (int i = 0; i < n; i++) h = (h ^ w[i]) * 16777619u; return h; }
static int gm_cb(const vka_dstate *d, int st, int reg, int row, void *out, size_t n) {   // bytes of a bound cbuf of a stage, inside its range
    const vka_range *u = &d->b.ubo[st][reg];
    if (!u->addr || (u->size && (uint64_t)row * 16 + n > u->size)) return 0;
    return cpu_read(u->addr + (uint64_t)row * 16, out, n);
}
static int gm_has_key(const prog_t *p, uint64_t k) { for (unsigned i = 0; p && i < 6; i++) if (vka_prog_key_at(p, i) == k) return 1; return 0; }
static void vka_grass_mesh_note(const vka_dstate *d, const p_draw *dw, int foliage) {
    uint64_t vf = vka_frame();
    if (g_gmesh.frame != vf) {
        if (g_gmesh.frame) { g_gmesh.frames++; g_gmesh.draws_tot += g_gmesh.draws; g_gmesh.fol_tot += g_gmesh.fol; g_gmesh.task_tot += g_gmesh.task; if (g_gmesh.task > g_gmesh.max_draws) g_gmesh.max_draws = g_gmesh.task; }
        g_gmesh.frame = vf; g_gmesh.draws = g_gmesh.fol = g_gmesh.task = 0;
    }
    g_gmesh.draws++; if (foliage) g_gmesh.fol++;
    static _Atomic int hello; if (!atomic_exchange(&hello, 1)) VLOG("oot grass mesh: on (DM_OOT_GRASS=2), first skipped mesh draw seen (foliage %d)", foliage);
    const uint64_t TK = UINT64_C(0x47f9b38490dcf9a2);
    const prog_t *task_p = gm_has_key(d->bst[7], TK) ? d->bst[7] : gm_has_key(d->bst[1], TK) ? d->bst[1] : gm_has_key(d->bst[6], TK) ? d->bst[6] : NULL;
    int sum = vf >= g_gmesh.log_frame + 600 && g_gmesh.frames;
    if (sum) {
        uint32_t c104[4] = {0}, s0[48] = {0};
        int ok_s0 = gm_cb(d, 6, 0, 104, c104, 16) && cpu_read(c104[0] | (uint64_t)c104[1] << 32, s0, sizeof s0);
        VLOG("oot grass mesh: per frame %.1f skipped mesh draws, %.1f foliage, %.1f with task 47f9b384 (at most %u); %u direct workgroups, %u indirect draws in %u frames; list %s hash %08x (FOLIAGE_SKIP %d)",
             (double)g_gmesh.draws_tot / g_gmesh.frames, (double)g_gmesh.fol_tot / g_gmesh.frames, (double)g_gmesh.task_tot / g_gmesh.frames, g_gmesh.max_draws,
             g_gmesh.direct_wg, g_gmesh.ind, g_gmesh.frames, ok_s0 ? "read" : "not read here", ok_s0 ? gm_hash(s0, 48) : 0,
             (int)VKA_ENV("DM_VK_FOLIAGE_SKIP", !V.mesh && !V.memu && V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY));
        g_gmesh.log_frame = vf; g_gmesh.frames = g_gmesh.draws_tot = g_gmesh.fol_tot = g_gmesh.task_tot = g_gmesh.max_draws = g_gmesh.direct_wg = g_gmesh.ind = 0;
    }
    if (!task_p) {
        if (foliage && g_gmesh.sets < 8) {   // a foliage draw without that task: its programs' keys, once per pair of programs
            uint64_t a = d->bst[7] ? d->bst[7]->serial : 0, b = d->bst[1] ? d->bst[1]->serial : 0; int k = 0;
            while (k < g_gmesh.sets && !(g_gmesh.set[k][0] == a && g_gmesh.set[k][1] == b)) k++;
            if (k == g_gmesh.sets) {
                g_gmesh.set[g_gmesh.sets][0] = a; g_gmesh.set[g_gmesh.sets++][1] = b;
                char o[400]; int on = 0; const prog_t *ps[3] = {d->bst[7], d->bst[1], d->bst[6]}; const char *pn[3] = {"mesh", "pixel", "task"};
                for (int j = 0; j < 3; j++) { on += snprintf(o + on, sizeof o - on, " %s-bit:", pn[j]); for (unsigned i = 0; ps[j] && i < 6 && on < (int)sizeof o - 24; i++) { uint64_t key = vka_prog_key_at(ps[j], i); if (key) on += snprintf(o + on, sizeof o - on, " %016llx", (unsigned long long)key); } }
                VRED("oot grass mesh: foliage mesh draw without task 47f9b384, program keys%s", o);
            }
        } else if (!foliage) VRED_ONCE("oot grass mesh: skipped mesh draws seen, none of them foliage yet (the dump waits for task 47f9b384)");
        return;
    }
    g_gmesh.task++;
    if (dw->ind) g_gmesh.ind++; else if (dw->count > 0) g_gmesh.direct_wg += (uint32_t)dw->count;
    int dump = g_gmesh.dumps == 0 || (g_gmesh.dumps == 1 && vf >= g_gmesh.dump_frame + 1800);
    if (!dump) return;
    g_gmesh.dumps++; g_gmesh.dump_frame = vf;
    uint32_t ia[3] = {0}; int ok_ia = dw->ind && cpu_read(dw->ind, ia, sizeof ia);
    VLOG("oot grass mesh dump %d (frame %llu): task 47f9b384 in the %s-bit program, %s %d workgroups%s (indirect %u,%u,%u); task cbufs 0 %#llx+%#llx, 3 %#llx+%#llx, 4 %#llx+%#llx",
         g_gmesh.dumps, (unsigned long long)vf, task_p == d->bst[7] ? "mesh" : task_p == d->bst[1] ? "pixel" : "task", dw->ind ? "indirect" : "direct", dw->count,
         ok_ia || !dw->ind ? "" : " (indirect args not readable)", ia[0], ia[1], ia[2],
         (unsigned long long)d->b.ubo[6][0].addr, (unsigned long long)d->b.ubo[6][0].size, (unsigned long long)d->b.ubo[6][3].addr, (unsigned long long)d->b.ubo[6][3].size,
         (unsigned long long)d->b.ubo[6][4].addr, (unsigned long long)d->b.ubo[6][4].size);
    uint32_t c103[4] = {0}, c104[4] = {0}, c105[4] = {0}, s0[16 + 32] = {0};
    int ok103 = gm_cb(d, 6, 0, 103, c103, 16), ok104 = gm_cb(d, 6, 0, 104, c104, 16), ok105 = gm_cb(d, 6, 0, 105, c105, 16);
    if (!ok103 && !ok104 && !ok105) {   // the task stage's cbuf 0 not bound / not readable: what the mesh stage has, for comparison
        VRED_ONCE("oot grass mesh: task stage cbuf 0 rows 103-105 not readable (ubo[6][0] %#llx+%#llx; mesh stage ubo[7][0] %#llx+%#llx)",
                  (unsigned long long)d->b.ubo[6][0].addr, (unsigned long long)d->b.ubo[6][0].size, (unsigned long long)d->b.ubo[7][0].addr, (unsigned long long)d->b.ubo[7][0].size);
        return;
    }
    int ok_s0 = ok104 && cpu_read(c104[0] | (uint64_t)c104[1] << 32, s0, sizeof s0);   // header + the first 32 list entries
    VLOG("oot grass mesh   c0[103] %s %08x %08x %08x %08x  c0[104] %s %08x %08x %08x %08x  c0[105] %s %08x %08x %08x %08x", ok103 ? "" : "(unread)", c103[0], c103[1], c103[2], c103[3],
         ok104 ? "" : "(unread)", c104[0], c104[1], c104[2], c104[3], ok105 ? "" : "(unread)", c105[0], c105[1], c105[2], c105[3]);
    if (ok_s0)
        for (int i = 0; i < 48; i += 8)
            VLOG("oot grass mesh   s0 +%3d: %08x %08x %08x %08x %08x %08x %08x %08x", i * 4, s0[i], s0[i + 1], s0[i + 2], s0[i + 3], s0[i + 4], s0[i + 5], s0[i + 6], s0[i + 7]);
    else VRED_ONCE("oot grass mesh: list cp_s0 at %#llx not readable", (unsigned long long)(c104[0] | (uint64_t)c104[1] << 32));
    uint32_t pp[2] = {0};
    if (ok103 && cpu_read(c103[0] | (uint64_t)c103[1] << 32, pp, sizeof pp)) {
        uint64_t P = pp[0] | (uint64_t)pp[1] << 32; uint32_t h[16];
        VLOG("oot grass mesh   s1 pointer P %#llx", (unsigned long long)P);
        if (P && cpu_read(P, h, sizeof h))
            VLOG("oot grass mesh   P +0: %08x %08x %08x %08x %08x %08x %08x %08x | %08x %08x %08x %08x %08x %08x %08x %08x",
                 h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7], h[8], h[9], h[10], h[11], h[12], h[13], h[14], h[15]);
        else VRED_ONCE("oot grass mesh: pointer P %#llx not readable", (unsigned long long)P);
        // the word the task reads for each of the first list entries (only entries the draw's workgroups reach, at most 8 of the 32 read)
        uint32_t nwg = dw->ind ? (ok_ia ? ia[0] : 0) : (dw->count > 0 ? (uint32_t)dw->count : 0);
        for (uint32_t w = 0; ok_s0 && P && w < 8 && w < nwg; w++) {
            uint32_t e = s0[16 + w], v = 0;
            if (cpu_read(P + 4 * ((uint64_t)e + 8), &v, 4)) VLOG("oot grass mesh   wg %u: list %u -> word %08x (hi24 %u, lo8 %u)", w, e, v, v >> 8, v & 0xff);
            else VLOG("oot grass mesh   wg %u: list %u -> P + 4 * %u not readable", w, e, e + 8);
        }
    } else VRED_ONCE("oot grass mesh: cp_s1 at %#llx not readable", (unsigned long long)(c103[0] | (uint64_t)c103[1] << 32));
    uint32_t s3[8];
    if (ok105 && cpu_read((c105[0] | (uint64_t)c105[1] << 32) + 160, s3, sizeof s3))
        VLOG("oot grass mesh   s3 +160: %08x %08x %08x %08x %08x %08x %08x %08x", s3[0], s3[1], s3[2], s3[3], s3[4], s3[5], s3[6], s3[7]);
    float m[16];
    if (gm_cb(d, 6, 3, 157, m, 16) && gm_cb(d, 6, 3, 161, m + 4, 48))
        VLOG("oot grass mesh   c3[157] %.3f %.3f %.3f %.3f  c3[161..163] [%.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f]",
             m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
    else VRED_ONCE("oot grass mesh: task cbuf 3 rows 157-163 not readable (ubo[6][3] %#llx+%#llx)", (unsigned long long)d->b.ubo[6][3].addr, (unsigned long long)d->b.ubo[6][3].size);
}

static void vka_grass_capture_dispatch(uint64_t key, const vka_res *res, int nres) {
    if (key != UINT64_C(0x47f9b38490dcf9a2) || !vka_grass_on()) return;
    uint64_t vf = vka_frame();
    if (g_grass.hit_frame != vf) {
        if (g_grass.hit_frame) { g_grass.frames++; if (g_grass.hits_now > 1) g_grass.multi_frames++; if (g_grass.hits_now > g_grass.hits_max) g_grass.hits_max = g_grass.hits_now; }
        g_grass.hit_frame = vf; g_grass.hits_now = 0;
        if (vf >= g_grass.log_frame + 600) {
            if (g_grass.log_frame) VLOG("oot grass: dispatch 47f9b384 in %u frames, %u of them more than once (at most %u a frame); %u draws skipped (no dispatch that frame)",
                                        g_grass.frames, g_grass.multi_frames, g_grass.hits_max, g_grass.stale);
            g_grass.log_frame = vf; g_grass.frames = g_grass.multi_frames = g_grass.hits_max = g_grass.stale = 0;
        }
    }
    g_grass.hits_now++;
    for (int i = 0; i < nres; i++) {
        const vka_res *r = &res[i];
        if (r->what != VKA_R_BUF || !r->addr) continue;
        if (r->binding == 69 && r->desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
            g_grass.s2_addr = r->addr;
            g_grass.s2_size = r->size;
            g_grass.s2_frame = vka_frame();
        } else if (r->binding == 66 && r->desc == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) {
            if (!r->size || r->size >= 0xa40) {
                float m[12];
                if (cpu_read(r->addr + 0xa10, m, sizeof m)) {
                    int ok = 1;
                    for (int k = 0; k < 12; k++) if (!isfinite(m[k])) ok = 0;
                    float r0 = m[0] * m[0] + m[1] * m[1] + m[2] * m[2];
                    if (ok && r0 > 1e-6f) {
                        memcpy(g_grass.m, m, sizeof m);
                        g_grass.has_m = 1;
                    }
                }
            }
        } else if (r->binding == 71 && r->desc == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) {
            if (!r->size || r->size >= 0x4c) {
                float cp[3];
                if (cpu_read(r->addr + 0x40, cp, sizeof cp) && isfinite(cp[0]) && isfinite(cp[1]) && isfinite(cp[2])) {
                    memcpy(g_grass.cpos, cp, sizeof cp);
                    g_grass.has_cpos = 1;
                }
            }
        }
    }

    if (g_grass.s2_addr && !g_grass.dumped && g_grass.dump_tries < 4) {
        g_grass.dump_tries++;
        uint32_t n = 10;
        if (g_grass.s2_size && g_grass.s2_size / 32 < n) n = (uint32_t)(g_grass.s2_size / 32);
        if (n > 0) {
            uint32_t u[10 * 8];
            if (cpu_read(g_grass.s2_addr, u, (size_t)n * 32)) {
                g_grass.dumped = 1;
                VLOG("oot grass: cp_s2 dump (%u entries, addr %#llx, size %#llx, cp_c3 %s)",
                     n, (unsigned long long)g_grass.s2_addr, (unsigned long long)g_grass.s2_size,
                     g_grass.has_m ? "ok" : "identity");
                if (g_grass.has_m) {
                    VLOG("oot grass cp_c3[+0xa10]: [%.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f]",
                         g_grass.m[0], g_grass.m[1], g_grass.m[2], g_grass.m[3],
                         g_grass.m[4], g_grass.m[5], g_grass.m[6], g_grass.m[7],
                         g_grass.m[8], g_grass.m[9], g_grass.m[10], g_grass.m[11]);
                }
                for (uint32_t i = 0; i < n; i++) {
                    float f[8];
                    memcpy(f, &u[i * 8], sizeof f);
                    VLOG("oot grass cp_s2[%u]: f=(%.3f, %.3f, %.3f, %.3f | %.3f, %.3f, %.3f, %.3f) u=(%08x %08x %08x %08x | %08x %08x %08x %08x)",
                         i, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7],
                         u[i * 8 + 0], u[i * 8 + 1], u[i * 8 + 2], u[i * 8 + 3],
                         u[i * 8 + 4], u[i * 8 + 5], u[i * 8 + 6], u[i * 8 + 7]);
                }
                // the whole buffer: how many entries hold a position (not NaN / zero), and the last ones (is there a live count, or old blades behind it?)
                uint64_t nb = g_grass.s2_size ? g_grass.s2_size : 0; if (nb > (4u << 20)) nb = 4u << 20;
                uint32_t *all = nb >= 32 ? malloc((size_t)nb) : NULL;
                if (all && cpu_read(g_grass.s2_addr, all, (size_t)nb)) {
                    uint32_t ne = (uint32_t)(nb / 32), valid = 0, last_valid = 0;
                    for (uint32_t i = 0; i < ne; i++) { float p[3]; memcpy(p, &all[i * 8], sizeof p);
                        if (isfinite(p[0]) && isfinite(p[1]) && isfinite(p[2]) && p[0] * p[0] + p[1] * p[1] + p[2] * p[2] >= 1e-6f) { valid++; last_valid = i; } }
                    VLOG("oot grass: cp_s2 holds %u entries, %u with a position, the last at %u", ne, valid, last_valid);
                    for (uint32_t i = ne > 4 ? ne - 4 : 0; i < ne; i++)
                        VLOG("oot grass cp_s2[%u] (end): u=(%08x %08x %08x %08x | %08x %08x %08x %08x)", i, all[i * 8], all[i * 8 + 1], all[i * 8 + 2], all[i * 8 + 3], all[i * 8 + 4], all[i * 8 + 5], all[i * 8 + 6], all[i * 8 + 7]);
                }
                free(all);
            } else if (g_grass.dump_tries == 4) {
                VLOG("oot grass: cp_s2 at %#llx not CPU-readable after 4 tries (bound on GPU only)",
                     (unsigned long long)g_grass.s2_addr);
            }
        }
    }
}

static VkPipeline vka_grass_pipeline(void) {
    if (g_grass.tried) return g_grass.pipe;
    g_grass.tried = 1;
    if (!V.push_desc) { VRED("oot grass: push descriptors not supported: off"); return VK_NULL_HANDLE; }
    VkDescriptorSetLayoutBinding b[2] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL},
    };
    VkDescriptorSetLayoutCreateInfo dl = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,
        .bindingCount = 2,
        .pBindings = b,
    };
    VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT, 0, 16 * sizeof(float)};
    VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_grass_vert_spv, .pCode = vka_grass_vert_spv};
    VkShaderModuleCreateInfo mf = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_grass_frag_spv, .pCode = vka_grass_frag_spv};
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_grass.dsl);
    if (!r) {
        VkPipelineLayoutCreateInfo li = {
            VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1,
            .pSetLayouts = &g_grass.dsl,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &pc,
        };
        r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_grass.lay);
    }
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &vs);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mf, NULL, &fs);
    if (!r) {
        VkPipelineShaderStageCreateInfo st[2] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"},
        };
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
        VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
        VkPipelineRasterizationStateCreateInfo rs = {
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode = VK_CULL_MODE_NONE,
            .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
            .lineWidth = 1.0f,
        };
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
        VkPipelineDepthStencilStateCreateInfo dss = {
            VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
            .depthTestEnable = VK_TRUE,
            .depthWriteEnable = VK_TRUE,
            .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL,
        };
        VkPipelineColorBlendAttachmentState ba = {
            .blendEnable = VK_FALSE,
            .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
        };
        VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
        VkFormat cf = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        VkPipelineRenderingCreateInfo rci = {
            VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .colorAttachmentCount = 1,
            .pColorAttachmentFormats = &cf,
            .depthAttachmentFormat = VK_FORMAT_D32_SFLOAT,
        };
        VkGraphicsPipelineCreateInfo gi = {
            VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext = &rci,
            .stageCount = 2,
            .pStages = st,
            .pVertexInputState = &vi,
            .pInputAssemblyState = &ia,
            .pViewportState = &vp,
            .pRasterizationState = &rs,
            .pMultisampleState = &ms,
            .pDepthStencilState = &dss,
            .pColorBlendState = &cb,
            .pDynamicState = &ds,
            .layout = g_grass.lay,
        };
        r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &g_grass.pipe);
    }
    if (vs) vk.vkDestroyShaderModule(V.dev, vs, NULL);
    if (fs) vk.vkDestroyShaderModule(V.dev, fs, NULL);
    if (r) { VRED("oot grass: pipeline creation failed (%d): off", r); g_grass.pipe = VK_NULL_HANDLE; }
    return g_grass.pipe;
}

static void vka_grass_draw(vka_img *src, vka_img *d, uint32_t dlv) {
    if (!vka_grass_on() || vka_classic_rp() || !src || !d) return;
    if (src->f.vk != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || !(src->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) return;
    if (d->f.vk != VK_FORMAT_D32_SFLOAT || !(d->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) return;
    if ((d->w >> dlv) != src->w || (d->h >> dlv) != src->h) return;

    uint64_t vf = vka_frame();
    if (!g_grass.s2_addr) return;
    if (g_grass.s2_frame != vf) { g_grass.stale++; return; }   // only this frame's blades (up to 4 frames old ones were ghosts, review 03.12.)

    int env_max = (int)VKA_ENV("DM_OOT_GRASS_MAX", 16000);
    if (env_max <= 0) return;

    if (g_grass.dyn_frame != vf) {
        g_grass.dyn_frame = vf;
        if (g_dfog_dyn.on && g_dfog_dyn.ema_ms > 29.0f) {
            g_grass.dyn_scale -= 0.05f;
            if (g_grass.dyn_scale < 0.25f) g_grass.dyn_scale = 0.25f;
        } else if (g_dfog_dyn.on && g_dfog_dyn.ema_ms > 0.0f && g_dfog_dyn.ema_ms < 27.0f) {
            g_grass.dyn_scale += 0.02f;
            if (g_grass.dyn_scale > 1.0f) g_grass.dyn_scale = 1.0f;
        } else if (!g_dfog_dyn.on) {
            g_grass.dyn_scale = 1.0f;
        }
    }
    uint32_t max_blades = (uint32_t)((float)env_max * g_grass.dyn_scale);
    if (max_blades < 1) max_blades = 1;

    VkDescriptorBufferInfo s2_bi = {0};
    int in_place = 0;
    if (!ssbo_desc(g_grass.s2_addr, g_grass.s2_size, &s2_bi, &in_place)) return;
    if (s2_bi.offset & (V.sb_align - 1)) { VRED_ONCE("oot grass: cp_s2 at offset %#llx is not %llu-byte aligned (minStorageBufferOffsetAlignment): not drawn", (unsigned long long)s2_bi.offset, (unsigned long long)V.sb_align); return; }
    uint64_t avail_bytes = g_grass.s2_size && g_grass.s2_size < s2_bi.range ? g_grass.s2_size : s2_bi.range;
    uint32_t raw_count = (uint32_t)(avail_bytes / 32);
    if (!raw_count) return;
    uint32_t count = raw_count < max_blades ? raw_count : max_blades;

    pano_cam cam;
    if (!pano_cam_at(vka_present_last_fill(), &cam)) return;
    const float *R = cam.c, *U = cam.c + 3, *F = cam.c + 6, *P = cam.c + 9;
    float tn = cam.c[12], asp = cam.c[13], n = cam.c[14], f = cam.c[15];
    if (!(tn > 0.01f && asp > 0.1f && n > 0.0f && f > n)) return;

    VkPipeline pipe = vka_grass_pipeline();
    if (!pipe) return;

    VkImageView cv = vka_view(src, src->f.view ? src->f.view : src->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, NULL);
    VkImageView dv = vka_view(d, d->f.view ? d->f.view : d->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, dlv, 1, 0, 1, NULL);
    if (!cv || !dv) return;

    // Column-major view-projection matrix matching oot_wide.c / vka_pano_spv.h camera convention
    float sx = 1.0f / (tn * asp), sy = -1.0f / tn, sz = f / (f - n), tz = -(f * n) / (f - n);
    float rp = R[0] * P[0] + R[1] * P[1] + R[2] * P[2];
    float up = U[0] * P[0] + U[1] * P[1] + U[2] * P[2];
    float fp = F[0] * P[0] + F[1] * P[1] + F[2] * P[2];
    float vp[16] = {
        R[0] * sx, U[0] * sy, F[0] * sz, F[0],
        R[1] * sx, U[1] * sy, F[1] * sz, F[1],
        R[2] * sx, U[2] * sy, F[2] * sz, F[2],
        -rp * sx,  -up * sy,  -fp * sz + tz, -fp,
    };

    uint64_t t_now = now_ns();
    if (!g_grass.t0) g_grass.t0 = t_now;
    float time_s = (float)fmod((double)(t_now - g_grass.t0) * 1e-9, 4096.0);

    // Time-of-day tint from g_pano.sky (populated when DM_VK_DEPTH_FOG_DAY=1), else warm daylight
    float tr = 1.0f, tg = 0.96f, tb = 0.85f;
    if (g_pano.sky[4] > 0.001f || g_pano.sky[5] > 0.001f || g_pano.sky[6] > 0.001f) {
        float sr = g_pano.sky[4], sg = g_pano.sky[5], sb = g_pano.sky[6];
        float lum = 0.2126f * sr + 0.7152f * sg + 0.0722f * sb;
        float day_f = pano_smooth(0.12f, 0.45f, g_pano.sky[3]);
        float scale = (0.35f + 0.65f * day_f) / (lum > 0.20f ? lum : 0.20f);
        tr = sr * scale; tg = sg * scale; tb = sb * scale;
        tr = tr < 0.18f ? 0.18f : tr > 1.35f ? 1.35f : tr;
        tg = tg < 0.22f ? 0.22f : tg > 1.25f ? 1.25f : tg;
        tb = tb < 0.15f ? 0.15f : tb > 1.20f ? 1.20f : tb;
    }

    float gp[20] = {
        g_grass.has_m ? g_grass.m[0] : 1.0f, g_grass.has_m ? g_grass.m[1] : 0.0f, g_grass.has_m ? g_grass.m[2] : 0.0f, g_grass.has_m ? g_grass.m[3] : 0.0f,
        g_grass.has_m ? g_grass.m[4] : 0.0f, g_grass.has_m ? g_grass.m[5] : 1.0f, g_grass.has_m ? g_grass.m[6] : 0.0f, g_grass.has_m ? g_grass.m[7] : 0.0f,
        g_grass.has_m ? g_grass.m[8] : 0.0f, g_grass.has_m ? g_grass.m[9] : 0.0f, g_grass.has_m ? g_grass.m[10] : 1.0f, g_grass.has_m ? g_grass.m[11] : 0.0f,
        P[0], P[1], P[2], time_s,
        tr, tg, tb, 35.0f,
    };
    vka_span ubs;
    if (!vka_scratch(sizeof gp, V.ub_align, &ubs)) return;
    memcpy(ubs.ptr, gp, sizeof gp);

    VkDescriptorBufferInfo ubo_bi = {ubs.buf, ubs.off, sizeof gp};
    VkWriteDescriptorSet wr[2] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &s2_bi},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &ubo_bi},
    };

    vka_disp_settle(g_cb);
    vka_stage_barrier(g_cb,
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

    VkRect2D area = {{0, 0}, {src->w, src->h}};
    VkViewport v = {0, 0, (float)src->w, (float)src->h, 0.0f, 1.0f};
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = cv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingAttachmentInfo da = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = area, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca, .pDepthAttachment = &da};

    vk.vkCmdBeginRendering(g_cb, &ri);
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_grass.lay, 0, 2, wr);
    vk.vkCmdPushConstants(g_cb, g_grass.lay, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof vp, vp);
    vk.vkCmdSetViewport(g_cb, 0, 1, &v);
    vk.vkCmdSetScissor(g_cb, 0, 1, &area);
    vk.vkCmdDraw(g_cb, 4, count, 0, 0);
    vk.vkCmdEndRendering(g_cb);

    vka_stage_barrier(g_cb,
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    vka_dyn_invalidate();
    vka_img_written(src);
    vka_dc_note_read(d, VK_IMAGE_ASPECT_DEPTH_BIT);

    if (!g_grass.first_logged) {
        g_grass.first_logged = 1;
        VLOG("oot grass: first draw %u blades (%u raw in cp_s2, scale %.2f) on %ux%u",
             count, raw_count, g_grass.dyn_scale, src->w, src->h);
    }
}

// DM_VK_GRASS_B=1 (live, default 0; Ocarina of Time only): grass variant b of bcdec/GRAS-WEG1-ENTWURF-2026-12-08.md, without the game's list and without mesh shaders.
// Where the depth fog would run (before the in-game upscaler, ndsr_bypass): the frame's scene colour and its D32 depth are final there, no render pass is open.
//  1. compute vka_grass_b.comp: 64 x 64 world-fixed cells of 0.75 m (centre 10 m ahead of the camera, circle 24 m), each cell's ground found in the depth (height on
//     slopes by search), kept on visible, upward, grass-green ground; one tuft a cell into a near (< 12 m, 8 blades) or far list (4 blades); counts by atomicAdd
//     into the two indirect commands' instanceCount (written by the CPU into this frame's scratch, so nothing to clear on the GPU)
//  2. its own LOAD/STORE pass on the scene colour + depth (depth test and write), two vkCmdDrawIndirect, vertex count fixed (8 or 4 blades x 7 strip vertices - 2)
// The blade colour is the ground's colour at its foot from the scene (the game's light and shadow: day, night, forest), darker at the foot.
// Hang safety: fixed loops, one tuft a cell (neither list can pass 4096), no data-dependent vertex count. No subgroup operations.
// Log every 600 frames: tufts and blades a frame (read back 8 frames late from a small ring), frames drawn / skipped and why.
// The line also says why cells end (range, view, no crossing, edge/sky, normal, not green, too short; summed a workgroup at a time) and the best green score a
// non-green cell had. DM_VK_GRASS_B_GREEN=<-100..100> (live, default -10): the score g'/r' - 1 in percent a cell needs, its colour divided by the mean of 64 taps of the
// lower screen first (white balance: the evening's gold and the night's blue fall out; the absolute test kept 0.2 % of the field's ground at evening, this one ~20 %, PC check
// on the 08.12. screenshots, bcdec/EFFEKT-PAKET-2026-12-08.md). Bluer than green (water, sky) never.
// DM_VK_GRASS_B_TIME=1 (live, default 0): GPU timestamps around compute + pass in the log line. Timestamps disturb the tiler: frame rates from such runs do not count.
// shortcut: the pass is its own (draft fallback, ~0.2 ms) instead of appended to pass 144; the colour already has the game's fog over far ground (blades within 24 m)
#define GB_CELLS 4096u
static struct {
    int tried, ok; VkPipeline cpipe, gpipe; VkPipelineLayout lay; VkDescriptorSetLayout dsl; VkSampler smp;
    VkBuffer rb; VkDeviceMemory rm; uint32_t *rp;   // readback ring: 8 slots x 64 bytes (the two indirect commands, the reasons, the best green)
    VkQueryPool qp; PFN_vkCmdResetQueryPool qreset; PFN_vkCmdWriteTimestamp qwrite; PFN_vkGetQueryPoolResults qget; double tick;
    uint8_t slot_used[8], slot_timed[8];
    uint64_t t0, log_frame; uint32_t frames, drawn, nocam, noplanes, cnt_n; uint64_t near_sum, far_sum, why[7]; uint32_t max_t, green_best; double ms_sum, ms_max; uint32_t ms_n;
} g_gb;
static int vka_grass_b_on(void) {
    return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_VK_GRASS_B", 0) == 1;
}
static int vka_grass_b_init(void) {
    if (g_gb.tried) return g_gb.ok;
    g_gb.tried = 1;
    if (!V.push_desc) { VRED("oot grass b: push descriptors not supported: off"); return 0; }
    VkShaderStageFlags all = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSetLayoutBinding b[4] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                         {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                         {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, all, NULL},
                                         {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 4, .pBindings = b};
    VkPushConstantRange pc = {all, 0, 28 * sizeof(float)};
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.0f};
    VkShaderModuleCreateInfo mc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_grass_b_comp_spv, .pCode = vka_grass_b_comp_spv};
    VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_grass_b_vert_spv, .pCode = vka_grass_b_vert_spv};
    VkShaderModuleCreateInfo mf = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_grass_b_frag_spv, .pCode = vka_grass_b_frag_spv};
    VkShaderModule cs = VK_NULL_HANDLE, vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_gb.dsl);
    if (!r) { VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_gb.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
              r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_gb.lay); }
    if (!r) r = vk.vkCreateSampler(V.dev, &si, NULL, &g_gb.smp);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mc, NULL, &cs);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &vs);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mf, NULL, &fs);
    if (!r) {
        VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                           .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = cs, .pName = "main"}, .layout = g_gb.lay};
        r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &cpi, NULL, &g_gb.cpipe);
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
                                           .pDynamicState = &ds, .layout = g_gb.lay};
        r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &g_gb.gpipe);
    }
    if (cs) vk.vkDestroyShaderModule(V.dev, cs, NULL);
    if (vs) vk.vkDestroyShaderModule(V.dev, vs, NULL);
    if (fs) vk.vkDestroyShaderModule(V.dev, fs, NULL);
    if (!r) {   // the readback ring (host visible, the count copied into it by the GPU)
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 8 * 64, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        r = vk.vkCreateBuffer(V.dev, &bi, NULL, &g_gb.rb);
        VkMemoryRequirements mr = {0};
        if (!r) vk.vkGetBufferMemoryRequirements(V.dev, g_gb.rb, &mr);
        uint32_t t = r ? UINT32_MAX : vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
        if (!r && t == UINT32_MAX) t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
        if (!r) r = t == UINT32_MAX ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vk.vkAllocateMemory(V.dev, &ai, NULL, &g_gb.rm);
        if (!r) r = vk.vkBindBufferMemory(V.dev, g_gb.rb, g_gb.rm, 0);
        if (!r) r = vk.vkMapMemory(V.dev, g_gb.rm, 0, VK_WHOLE_SIZE, 0, (void **)&g_gb.rp);
    }
    if (!r) {   // timestamps (optional: DM_VK_GRASS_B_TIME)
        PFN_vkCreateQueryPool create = (PFN_vkCreateQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCreateQueryPool");
        g_gb.qreset = (PFN_vkCmdResetQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCmdResetQueryPool");
        g_gb.qwrite = (PFN_vkCmdWriteTimestamp)vk.vkGetDeviceProcAddr(V.dev, "vkCmdWriteTimestamp");
        g_gb.qget = (PFN_vkGetQueryPoolResults)vk.vkGetDeviceProcAddr(V.dev, "vkGetQueryPoolResults");
        VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 16};
        double vka_ts_tick_ns(void); g_gb.tick = vka_ts_tick_ns(); if (!(g_gb.tick > 0)) g_gb.tick = V.props.limits.timestampPeriod;
        if (!create || !g_gb.qreset || !g_gb.qwrite || !g_gb.qget || !(g_gb.tick > 0) || create(V.dev, &qi, NULL, &g_gb.qp)) g_gb.qp = VK_NULL_HANDLE;
    }
    if (r) { VRED("oot grass b: setup failed (%d): off", r); return 0; }
    VLOG("oot grass b: on (64x64 cells of 0.75 m, near 8 / far 4 blades a tuft, own pass before the upscaler%s)", g_gb.qp ? "" : "; no timestamps");
    return g_gb.ok = 1;
}
static float gb_green(void) { double v = VKA_ENVF("DM_VK_GRASS_B_GREEN", -10.0); return (float)(v < -100 ? -100 : v > 100 ? 100 : v) / 100.0f; }
static void vka_grass_b_log(uint64_t vf) {
    uint32_t s = (uint32_t)(vf & 7);
    if (g_gb.slot_used[s] && g_gb.rp) {   // this slot's counts are 8 frames old: done
        const uint32_t *q = g_gb.rp + s * 16; uint32_t nn = q[1], nf = q[5];
        if (nn <= GB_CELLS && nf <= GB_CELLS) { g_gb.near_sum += nn; g_gb.far_sum += nf; g_gb.cnt_n++; if (nn + nf > g_gb.max_t) g_gb.max_t = nn + nf;
            for (int i = 0; i < 7; i++) g_gb.why[i] += q[8 + i];
            if (q[15] > g_gb.green_best) g_gb.green_best = q[15]; }
        g_gb.slot_used[s] = 0;
    }
    if (g_gb.slot_timed[s] && g_gb.qp) {
        uint64_t t[2];
        if (!g_gb.qget(V.dev, g_gb.qp, 2 * s, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) && t[1] > t[0]) {
            double ms = (double)(t[1] - t[0]) * g_gb.tick / 1e6; g_gb.ms_sum += ms; g_gb.ms_n++; if (ms > g_gb.ms_max) g_gb.ms_max = ms; }
        g_gb.slot_timed[s] = 0;
    }
    g_gb.frames++;
    if (vf < g_gb.log_frame + 600) return;
    if (g_gb.log_frame) {
        double cn = g_gb.cnt_n ? (double)g_gb.cnt_n : 1.0, tn = g_gb.near_sum / cn, tf = g_gb.far_sum / cn;
        char tm[96] = "";
        if (g_gb.ms_n) snprintf(tm, sizeof tm, "; GPU %.2f ms on average (%.2f at most, %u frames timed: rates of this run do not count)", g_gb.ms_sum / g_gb.ms_n, g_gb.ms_max, g_gb.ms_n);
        VLOG("oot grass b: %.0f blades a frame (tufts %.0f near, %.0f far; at most %u tufts), drawn in %u of %u frames, skipped %u (no camera) %u (no planes)%s; "
             "cells a frame ending: range %.0f, view %.0f, no crossing %.0f, edge/sky %.0f, normal %.0f, not green %.0f (best score %.2f, needs %.2f), short %.0f",
             tn * 8 + tf * 4, tn, tf, g_gb.max_t, g_gb.drawn, g_gb.frames, g_gb.nocam, g_gb.noplanes, tm, g_gb.why[0] / cn, g_gb.why[1] / cn, g_gb.why[2] / cn,
             g_gb.why[3] / cn, g_gb.why[4] / cn, g_gb.why[5] / cn, g_gb.green_best ? g_gb.green_best / 1000.0 - 1.0 : -1.0, gb_green(), g_gb.why[6] / cn);
    }
    g_gb.log_frame = vf; g_gb.frames = g_gb.drawn = g_gb.nocam = g_gb.noplanes = g_gb.cnt_n = g_gb.max_t = g_gb.ms_n = 0;
    g_gb.near_sum = g_gb.far_sum = 0; g_gb.ms_sum = g_gb.ms_max = 0; memset(g_gb.why, 0, sizeof g_gb.why); g_gb.green_best = 0;
}
// No render pass open; src = the scene colour (R11G11B10F), d = its D32 depth at level dlv, same size (checked by the caller)
static void vka_grass_b_draw(vka_img *src, vka_img *d, uint32_t dlv) {
    if (!vka_grass_b_init()) return;
    uint64_t vf = vka_frame();
    vka_grass_b_log(vf);
    uint64_t pl = atomic_load_explicit(&g_dfog_planes, memory_order_relaxed);
    uint32_t pa = (uint32_t)pl, pb = (uint32_t)(pl >> 32); float n, f; memcpy(&n, &pa, 4); memcpy(&f, &pb, 4);
    if (!(n > 0 && f > n)) { g_gb.noplanes++; return; }
    pano_cam cam;
    if (!pano_cam_at(vka_present_last_fill(), &cam)) { g_gb.nocam++; return; }
    const float *R = cam.c, *U = cam.c + 3, *F = cam.c + 6, *P = cam.c + 9;
    if (!(cam.c[12] > 0.01f && cam.c[13] > 0.1f)) { g_gb.nocam++; return; }
    VkImageView cv = vka_view(src, src->f.view ? src->f.view : src->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, NULL);
    VkImageView dv = vka_view(d, d->f.view ? d->f.view : d->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, dlv, 1, 0, 1, NULL);
    if (!cv || !dv || !(src->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || !(d->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) { VRED_ONCE("oot grass b: scene colour or depth not sampled: off"); return; }
    // this frame's tufts (2 x 4096 x 32 bytes) and the two indirect commands, in the frame's scratch (host written: nothing to clear on the GPU)
    vka_span ts, cs;
    VkDeviceSize al = V.sb_align ? V.sb_align : 16;
    if (!vka_scratch(2 * GB_CELLS * 32, al, &ts) || !vka_scratch(64, al, &cs)) return;
    uint32_t c0[16] = {8 * 7 - 2, 0, 0, 0, 4 * 7 - 2, 0, 0, 0};
    memcpy(cs.ptr, c0, sizeof c0);
    uint64_t t_now = now_ns(); if (!g_gb.t0) g_gb.t0 = t_now;
    float fl = sqrtf(F[0] * F[0] + F[2] * F[2]); float fx = fl > 1e-3f ? F[0] / fl : 0, fz = fl > 1e-3f ? F[2] / fl : 0;
    float pc[28] = {R[0], R[1], R[2], cam.c[12], U[0], U[1], U[2], cam.c[13], F[0], F[1], F[2], n, P[0], P[1], P[2], f,
                    0.75f, 24.0f, 12.0f, (float)fmod((double)(t_now - g_gb.t0) * 1e-9, 4096.0), P[0] + fx * 10.0f, P[2] + fz * 10.0f, 0.0f, 8.0f, gb_green(), 0, 0, 0};
    VkShaderStageFlags all = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorImageInfo ii[2] = {{g_gb.smp, dv, VK_IMAGE_LAYOUT_GENERAL}, {g_gb.smp, cv, VK_IMAGE_LAYOUT_GENERAL}};
    VkDescriptorBufferInfo tb = {ts.buf, ts.off, 2 * GB_CELLS * 32}, cb = {cs.buf, cs.off, 64};
    VkWriteDescriptorSet wr[4] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[0]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[1]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 3, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &tb},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 4, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &cb}};
    uint32_t s = (uint32_t)(vf & 7);
    int timed = g_gb.qp && VKA_ENV("DM_VK_GRASS_B_TIME", 0) == 1;
    vka_disp_settle(g_cb);
    if (timed) { g_gb.qreset(g_cb, g_gb.qp, 2 * s, 2); g_gb.qwrite(g_cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_gb.qp, 2 * s); }
    // the scene's colour and depth written before the compute reads them
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_gb.cpipe);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_gb.lay, 0, 4, wr);
    vk.vkCmdPushConstants(g_cb, g_gb.lay, all, 0, sizeof pc, pc);
    vk.vkCmdDispatch(g_cb, GB_CELLS / 64, 1, 1);
    // the tufts and counts written before the indirect draws, the vertex shader and the readback copy read them; the compute's reads done before the pass writes
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                      VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    VkBufferCopy bc = {cs.off, (VkDeviceSize)s * 64, 64};
    vk.vkCmdCopyBuffer(g_cb, cs.buf, g_gb.rb, 1, &bc);
    g_gb.slot_used[s] = 1;
    uint32_t w = src->w, h = src->h;
    VkRect2D area = {{0, 0}, {w, h}}; VkViewport v = {0, 0, (float)w, (float)h, 0.0f, 1.0f};
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = cv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingAttachmentInfo da = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = area, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca, .pDepthAttachment = &da};
    vk.vkCmdBeginRendering(g_cb, &ri);
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_gb.gpipe);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_gb.lay, 0, 4, wr);
    vk.vkCmdSetViewport(g_cb, 0, 1, &v); vk.vkCmdSetScissor(g_cb, 0, 1, &area);
    vk.vkCmdPushConstants(g_cb, g_gb.lay, all, 0, sizeof pc, pc);
    vk.vkCmdDrawIndirect(g_cb, cs.buf, cs.off, 1, 16);   // near: 8 blades a tuft
    pc[22] = (float)GB_CELLS; pc[23] = 4.0f;
    vk.vkCmdPushConstants(g_cb, g_gb.lay, all, 0, sizeof pc, pc);
    vk.vkCmdDrawIndirect(g_cb, cs.buf, cs.off + 16, 1, 16);   // far: 4 blades a tuft
    vk.vkCmdEndRendering(g_cb);
    if (timed) { g_gb.qwrite(g_cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_gb.qp, 2 * s + 1); g_gb.slot_timed[s] = 1; }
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
    g_gb.drawn++;
}
