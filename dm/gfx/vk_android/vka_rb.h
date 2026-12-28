// RGB5A1 without its own Vulkan format. NVN's RGB5A1 keeps red in bits 0-4 (VK_FORMAT_A1B5G5R5_UNORM_PACK16, which came with VK_KHR_maintenance5); older drivers do not know it
// and report no features for it. VK_FORMAT_A1R5G5B5_UNORM_PACK16, which every Vulkan driver samples, has the same bits with red and blue exchanged: the image takes that format
// (vka_fmt.rb) and its sampled views and clear colours exchange the two channels back. Pure, for t_android_rb.c (Swap2 35f458a)
#pragma once
#include <stdint.h>
#include <vulkan/vulkan_core.h>
static inline VkComponentSwizzle vka_rb_one(VkComponentSwizzle s, VkComponentSwizzle own) {
    if (s == VK_COMPONENT_SWIZZLE_IDENTITY) s = own;
    return s == VK_COMPONENT_SWIZZLE_R ? VK_COMPONENT_SWIZZLE_B : s == VK_COMPONENT_SWIZZLE_B ? VK_COMPONENT_SWIZZLE_R : s;
}
static inline VkComponentMapping vka_rb_swizzle(VkComponentMapping m) {
    return (VkComponentMapping){vka_rb_one(m.r, VK_COMPONENT_SWIZZLE_R), vka_rb_one(m.g, VK_COMPONENT_SWIZZLE_G), vka_rb_one(m.b, VK_COMPONENT_SWIZZLE_B), vka_rb_one(m.a, VK_COMPONENT_SWIZZLE_A)};
}
