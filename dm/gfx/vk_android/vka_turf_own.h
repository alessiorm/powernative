// DM_VK_TURF_OWN=1 (live, default 0; Ocarina of Time only): a denser lawn from the game's own blades. Right after the turf compute 60dd0e6e (STEP1) our compute
// (glsl/vka_turf_own.comp) appends DM_VK_TURF_OWN_K - 1 copies (live, default 3 = 3x the blades) of each record of its two lists (storage slot 2 = far, 3fa631a8;
// slot 3 = near, edeefae4), each copy's foot moved by up to DM_VK_TURF_OWN_R cm (live, default 25) in x/z by a hash of the source foot (stable from frame to
// frame); length, tip, colour as the source. Count (+12) and groups (+0) raised, at most DM_VK_TURF_OWN_CAP blades a list (live, default 40000: 60dd0e6e's far
// list held up to 40,400 in the field, so the game's buffer holds that many; its real size is not known). The lawn draw (DM_VK_RASEN_VS / _CS) reads the count.
// Not yet: the game's own culling for the copies (a copy stands where its source passed); the copies on a slope float or sink by up to r x slope.
#pragma once
#include "vka_turf_own_spv.h"
static struct { int tried, ok; VkPipeline pipe; VkPipelineLayout lay; VkDescriptorSetLayout dsl; uint64_t runs; } g_to;
static int vka_turf_own_on(void) { return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_VK_TURF_OWN", 0) == 1; }
static int turf_own_init(void) {
    if (g_to.tried) return g_to.ok;
    g_to.tried = 1;
    if (!V.push_desc) { VRED("turf own: push descriptors not supported: off"); return 0; }
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 1, .pBindings = &b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 6 * sizeof(uint32_t)};
    VkShaderModuleCreateInfo mc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_turf_own_comp_spv, .pCode = vka_turf_own_comp_spv};
    VkShaderModule cs = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_to.dsl);
    if (!r) { VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_to.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
              r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_to.lay); }
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mc, NULL, &cs);
    if (!r) { VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                                 .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = cs, .pName = "main"}, .layout = g_to.lay};
              r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &cpi, NULL, &g_to.pipe); }
    if (cs) vk.vkDestroyShaderModule(V.dev, cs, NULL);
    if (r) { VRED("turf own: pipeline not made (%d): off", (int)r); return 0; }
    VLOG("turf own (DM_VK_TURF_OWN): on");
    return g_to.ok = 1;
}
// after 60dd0e6e's dispatch: its storage slots 2 and 3 as bound there
static void vka_turf_own(const vka_dstate *d) {
    if (!turf_own_init()) return;
    uint32_t k = (uint32_t)VKA_ENV("DM_VK_TURF_OWN_K", 3), cap = (uint32_t)VKA_ENV("DM_VK_TURF_OWN_CAP", 40000);
    if (k < 2) return;
    if (k > 8) k = 8;
    if (cap > VKA_RASEN_LIMIT) cap = VKA_RASEN_LIMIT;
    float rr = (float)VKA_ENV("DM_VK_TURF_OWN_R", 25) / 100.0f;
    VkDeviceSize al = V.props.limits.minStorageBufferOffsetAlignment ? V.props.limits.minStorageBufferOffsetAlignment : 256;
    int any = 0;
    for (int l = 0; l < 2; l++) {
        uint64_t a = d->b.ssbo[5][2 + l].addr; VkBuffer b; VkDeviceSize o;
        if (!a || !vka_addr(a, 16 + 48 * (uint64_t)cap, &b, &o, NULL) || (o & 3)) continue;
        if (!any) { vka_barrier(g_cb); vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_to.pipe); any = 1; }
        VkDeviceSize o0 = o & ~(al - 1);
        VkDescriptorBufferInfo bi = {b, o0, (o - o0) + 16 + 48 * (VkDeviceSize)cap};
        VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi};
        vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_to.lay, 0, 1, &wr);
        uint32_t pc[6] = {(uint32_t)((o - o0) / 4), cap, k, 0, l ? 16u : 32u, 0}; memcpy(&pc[5], &rr, 4);
        vk.vkCmdPushConstants(g_cb, g_to.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
        vk.vkCmdDispatch(g_cb, (cap + 63) / 64, 1, 1);
        vka_barrier(g_cb);
        pc[3] = 1; vk.vkCmdPushConstants(g_cb, g_to.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
        vk.vkCmdDispatch(g_cb, 1, 1, 1);
        float ls = (float)VKA_ENV("DM_VK_TURF_OWN_LEN", 100) / 100.0f;   // live, % of the game's blade length
        if (ls != 1.0f) {
            vka_barrier(g_cb);
            pc[3] = 2; memcpy(&pc[5], &ls, 4); vk.vkCmdPushConstants(g_cb, g_to.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
            vk.vkCmdDispatch(g_cb, (cap + 63) / 64, 1, 1);
        }
    }
    if (!any) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 2) VRED("turf own: 60dd0e6e's lists not in placed guest RAM for %u blades: not thickened", cap); return; }
    vka_barrier(g_cb);
    vka_dyn_invalidate();   // our pipeline replaced the game's bound compute state
    if (++g_to.runs % 600 == 1) VLOG("turf own: %llu runs, k %u, r %.2f m, cap %u", (unsigned long long)g_to.runs, k, rr, cap);
}
