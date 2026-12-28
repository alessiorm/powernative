"""Run both frame generation slot waits with scripted Vulkan results."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


@unittest.skipUnless(shutil.which("cc"), "needs a C compiler")
class FrameWait(unittest.TestCase):
    def test_wait(self):
        src = (Path(__file__).resolve().parents[2] / "gfx/vk_android/vka_framegen.c").read_text()
        start = src.index("static int fg_slot_ready(")
        helper = src[start:src.index("\n}", start) + 2]
        code = PRELUDE + helper
        for slot in "FN":
            start = src.index(f"    if (!fg_slot_ready({slot}.fr[k].fence))")
            end = src.index("\n", src.index(f"{slot}.fi++;", start))
            code += f"\nstatic int step_{slot}(int im) {{ unsigned k = {slot}.fi % 2;\n"
            code += src[start:end] + "\n    return 1;\n}\n"
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "wait"
            subprocess.run(["cc", "-std=c11", "-x", "c", "-", "-o", exe],
                           input=code + CASES, text=True, check=True)
            subprocess.run([exe], check=True)


PRELUDE = """
#include <assert.h>
typedef int VkResult, VkFence;
enum { VK_SUCCESS, VK_TRUE, VK_TIMEOUT, VK_ERROR_DEVICE_LOST };
static int hung, calls, drops, result[4];
static struct { int fi; struct { VkFence fence; } fr[2]; } F, N;
static int vka_hung(void) { return hung; }
static void vka_device_lost(const char *msg) { hung = 1; }
static void vka_tex_drop(int im) { assert(im == 7); drops++; }
#define VRED_ONCE(...) ((void)0)
static int wait_fence(int dev, int n, const int *f, int all, unsigned long long ns) {
    assert(*f == 42 && n == 1 && all && ns == 100000000);
    return result[calls++];
}
static struct { int dev; } V;
static struct { int (*vkWaitForFences)(int,int,const int*,int,unsigned long long); } vk = {wait_fence};
"""

CASES = """
int main(void) {
    F.fr[0].fence = N.fr[0].fence = 42;
    result[0] = VK_TIMEOUT; result[1] = -1; result[2] = VK_SUCCESS;
    result[3] = VK_ERROR_DEVICE_LOST;
    assert(!step_F(7) && calls == 2 && drops == 1 && !F.fi);
    assert(step_F(7) && calls == 3 && drops == 1 && F.fi == 1);
    assert(!step_N(7) && hung && drops == 2 && !N.fi);
    assert(!step_N(7) && calls == 4 && drops == 3 && !N.fi);
}
"""
