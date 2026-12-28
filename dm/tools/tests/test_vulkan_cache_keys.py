"""Check the replay's cache keys and the largest supported push without a Vulkan driver."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

DM = Path(__file__).resolve().parents[2]


class VulkanCacheKeys(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cc"), "C compiler required")
    def test_push_and_state(self):
        draw = (DM / "gfx/vk_android/vka_draw.c").read_text()
        tex = (DM / "gfx/vk_android/vka_tex.c").read_text()

        def function(src, name):
            start = src.index("static int " + name + "(")
            return src[start:src.index("\n}", start) + 2] + "\n"

        code = """
#include <assert.h>
#include <vulkan/vulkan_core.h>
#include "nvn_obj.h"
#define VKA_ENV(key, fallback) 1
"""
        code += draw[draw.index("typedef struct { VkWriteDescriptorSet w["):draw.index("static writes_t g_w;") + len("static writes_t g_w;")] + "\n"
        code += draw[draw.index("enum { PUSH_WORDS"):draw.index("// The replay statistics' line: driver segments")]
        code += draw[draw.index("static VkWriteDescriptorSet g_dw["):draw.index("static int push_same(")]
        code += function(draw, "push_same") + function(draw, "rt_equal") + function(tex, "sampler_equal")
        code += """
int main(void) {
    VkPipelineBindPoint bp = VK_PIPELINE_BIND_POINT_GRAPHICS;
    VkPipelineLayout layout = (VkPipelineLayout)(uintptr_t)1;
    g_w.n = sizeof g_w.w / sizeof g_w.w[0];
    for (unsigned i = 0; i < g_w.n; ++i) {
        g_w.w[i].dstBinding = i;
        g_w.w[i].descriptorCount = 1;
        g_w.w[i].pBufferInfo = &g_w.bi[i];
    }
    assert(push_same(bp, layout) == 0);
    assert(push_same(bp, layout) == 1);
    g_w.bi[g_w.n - 1].offset = 64;
    assert(push_same(bp, layout) == 2 && g_dwn == 1 && g_dw[0].dstBinding == g_w.n - 1);
    assert(push_same(VK_PIPELINE_BIND_POINT_COMPUTE, layout) == 0);
    assert(push_same(bp, layout) == 1);
    p_set_rt a = {.n = 1}, b = a;
    b.cview[0].format = 1;
    assert(rt_equal(&a, &b));
    a.has_cview[0] = b.has_cview[0] = 1;
    assert(!rt_equal(&a, &b));
    samp_par x = {0}, y = x;
    assert(sampler_equal(&x, &y));
    y.border[3] = -0.0f;
    assert(!sampler_equal(&x, &y));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "cache_keys"
            subprocess.run(["cc", "-std=gnu11", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            "-I", DM / "third_party/vulkan-headers/include", "-I", DM / "gfx/nvn",
                            "-I", DM / "gfx/nvn/include", "-x", "c", "-", "-o", exe],
                           input=code, text=True, check=True, timeout=60)
            subprocess.run([exe], check=True, timeout=30)
