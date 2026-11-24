// DM_VK_MDI_STAT (gfx/vk_android/vka_mdistat.h): the gap before each draw and the run lengths by pass size. Equal binds change nothing; an index buffer at another offset
// of the same buffer keeps the run "as they are"; a push of descriptors that moves only a uniform buffer's offset keeps the "only UBO offsets" run; another texture keeps only
// the "any per-draw data" run; a pipeline change ends all three.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define ENC_FNS(X) X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdBeginRendering) X(vkCmdBeginRenderPass) X(vkCmdEndRendering) X(vkCmdEndRenderPass) \
    X(vkCmdPushConstants) X(vkCmdPushDescriptorSetKHR) X(vkCmdBindIndexBuffer) X(vkCmdBindVertexBuffers2) X(vkCmdBindPipeline)
#define ENC_ID(f) E_##f,
enum { E_WRAP = 0, E_CALL, ENC_FNS(ENC_ID) E_N };
#define ENC_NAME(f) #f,
static const char *const g_enc_name[E_N] = {"wrap", "call", ENC_FNS(ENC_NAME)};
static uint64_t g_frame = 1;
uint64_t vka_frame(void) { return g_frame; }
#define VKA_ENV(k, d) 3
static char g_last[4][1200]; static int g_nl;
#define VLOG(...) do { snprintf(g_last[g_nl++ & 3], sizeof g_last[0], __VA_ARGS__); puts(g_last[(g_nl - 1) & 3]); } while (0)
static int is_img(VkDescriptorType t) { return t == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; }
static int is_texel(VkDescriptorType t) { return t == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER; }
#include "../../gfx/vk_android/vka_mdistat.h"

static void cmd(uint32_t id, int same) { g_ms_same = same; mdi_note(id); }
static void draw(void) { cmd(E_vkCmdDraw, -1); }
static void push(VkBuffer ub, VkDeviceSize off, VkImageView tex) {
    VkDescriptorBufferInfo bi = {ub, off, 256}; VkDescriptorImageInfo ii = {VK_NULL_HANDLE, tex, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi},
                                 {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii}};
    cmd(E_vkCmdPushDescriptorSetKHR, ms_push(0, 2, w));
}

int main(void) {
    VkBuffer ub = (VkBuffer)(uintptr_t)0x100, ib = (VkBuffer)(uintptr_t)0x200, ib2 = (VkBuffer)(uintptr_t)0x300;
    VkImageView t1 = (VkImageView)(uintptr_t)0x10, t2 = (VkImageView)(uintptr_t)0x20; VkPipeline p1 = (VkPipeline)(uintptr_t)0x1, p2 = (VkPipeline)(uintptr_t)0x2;
    for (int fr = 0; fr < 3; fr++) {   // three equal frames: the lines come at the fourth frame's first command
        g_frame = 10 + (uint64_t)fr; cmd(E_vkCmdEndRendering, -1);   // (the first command of frame 10 turns it on)
        ms_pass_begin(427, 240); cmd(E_vkCmdBeginRendering, -1);
        cmd(E_vkCmdBindPipeline, ms_pipe(VK_PIPELINE_BIND_POINT_GRAPHICS, p1)); push(ub, 0, t1); cmd(E_vkCmdBindIndexBuffer, ms_ib(ib, 0, VK_INDEX_TYPE_UINT16)); draw();   // A1
        cmd(E_vkCmdBindPipeline, ms_pipe(VK_PIPELINE_BIND_POINT_GRAPHICS, p1)); cmd(E_vkCmdBindIndexBuffer, ms_ib(ib, 512, VK_INDEX_TYPE_UINT16)); draw();   // A2: nothing (same pipeline, IB offset)
        push(ub, 256, t1); draw();   // A3: only a UBO offset
        push(ub, 256, t2); draw();   // A4: another texture
        cmd(E_vkCmdBindPipeline, ms_pipe(VK_PIPELINE_BIND_POINT_GRAPHICS, p2)); draw();   // A5: other
        cmd(E_vkCmdBindIndexBuffer, ms_ib(ib2, 0, VK_INDEX_TYPE_UINT16)); draw();   // A6: other (another buffer)
        cmd(E_vkCmdEndRendering, -1);
    }
    g_frame = 13; cmd(E_vkCmdBeginRendering, -1);
    assert(g_nl == 2);
    const char *a = g_last[0], *b = g_last[1];
    // 15 draws after a draw: 3 nothing, 0 pc, 3 UBO offsets, 3 other resources, 6 other
    assert(strstr(a, "6 draws a frame") && strstr(a, "nothing 20.0 %") && strstr(a, "only push constants 0.0 %") && strstr(a, "only uniform buffer offsets 20.0 %"));
    assert(strstr(a, "push descriptors of other buffers or textures 20.0 %") && strstr(a, "other 40.0 %") && strstr(a, "BindPipeline 20.0 %") && strstr(a, "BindIndexBuffer 20.0 %"));
    // runs a pass: as they are {A1 A2} {A3} {A4} {A5} {A6}; only UBO offsets {A1 A2 A3} {A4} {A5} {A6}; any per-draw data {A1..A4} {A5} {A6}
    assert(strstr(b, "427x240 passes (1.0 a frame, 6 draws a frame)"));
    assert(strstr(b, "as they are 66.7/33.3/0.0/0.0/0.0/0.0 % (2+: 33.3 %)"));
    assert(strstr(b, "only UBO offsets 50.0/0.0/50.0/0.0/0.0/0.0 % (2+: 50.0 %)"));
    assert(strstr(b, "any per-draw data 33.3/0.0/66.7/0.0/0.0/0.0 % (2+: 66.7 %)"));
    puts("t_mdi_stat: ok");
    return 0;
}
