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

static int vka_grass_on(void) {
    return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_OOT_GRASS", 0) > 0;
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
