"""Run Android replay's range decisions against synthetic page and Vulkan segment boundaries."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

VK = Path(__file__).resolve().parents[2] / 'gfx/vk_android'


def function(file, signature):
    source = (VK / file).read_text()
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 2] + '\n'


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class Transfers(unittest.TestCase):
    def test_runs(self):
        source = """
#include <stdint.h>
#include <stddef.h>
static int owner, walks;
static _Atomic(void *) g_rlc_tp = &owner;
#define __builtin_thread_pointer() ((void *)&owner)
static uint64_t sg = 1, vp = 1;
static uint64_t vka_mem_gen(void) { return sg; }
static uint64_t nvn_sparse_gen(void) { return vp; }
#include <stdatomic.h>
#include <assert.h>
typedef uint64_t VkBuffer, VkDeviceSize;
#define VLOG(...) ((void)0)
static uint64_t pages[4] = {4, 6, 8, 10};
static int placed[12], placements;
static void mtl_pool_need(const void *p, uint64_t n, const char *why) {
    placements++;
    unsigned page = (uintptr_t)p / 4096;
    if (page >= 4 && page < 12) placed[page] = 1;
}
static uint64_t nvn_sparse_run(uint64_t a, uint64_t n, uint64_t *p) {
    walks++;
    unsigned page = a / 4096;
    if (page >= 4 || !pages[page]) return 0;
    *p = pages[page] * 4096 + a % 4096;
    uint64_t left = 4096 - a % 4096;
    return n < left ? n : left;
}
static uint64_t vka_addr_run(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o) {
    if (a >= 12*4096 || !placed[a/4096]) return 0;
    *b = a / 2048;
    *o = a % 2048;
    return n < 2048 - *o ? n : 2048 - *o;
}
"""
        source += function('vka_mem.c', 'static __attribute__((noinline)) uint64_t gpu_addr_run(')
        for sig in ('uint64_t vka_gpu_addr_run(', 'int vka_gpu_addr(', 'uint64_t vka_addr_run_need('):
            source += function('vka_mem.c', sig)
        source += function('vka_draw.c', 'static uint64_t vertex_run(')
        source += function('vka_draw.c', 'static int mdi_ranges(')
        source += """
int main(void) {
    VkBuffer b, c;
    VkDeviceSize o, p;
    assert(vka_addr_run_need(4092, 32, &b, &o, "src") == 4 && b == 9 && o == 2044);
    assert(vka_addr_run_need(4096, 28, &b, &o, "src") == 28 && b == 12 && o == 0);
    assert(vka_addr_run_need(2044, 16, &b, &o, "dst") == 4);
    placements = 0;
    assert(vka_gpu_addr_run(128, 1920, &b, &o) == 1920 && b == 8 && o == 128);
    assert(placements == 0);
    // Both halves are resident but the two buffers may need a join.
    assert(vka_gpu_addr_run(128, 3968, &b, &o) == 1920 && b == 8 && o == 128);
    assert(placements == 1);
    assert(!mdi_ranges(4092, 8192, 1, 16, 16, &b, &o, &c, &p));
    assert(mdi_ranges(4096, 8192, 2, 16, 16, &b, &o, &c, &p) && b == 12 && c == 16);
    walks = 0;
    for (int i = 0; i < 2; i++)
        assert(vka_gpu_addr_run(4096, 48, &b, &o) == 48 && b == 12);
    assert(walks == 1);
    sg++;
    assert(vka_gpu_addr_run(4096, 48, &b, &o) == 48 && walks == 2);
    g_rlc_tp = NULL;
    assert(vka_gpu_addr_run(4096, 48, &b, &o) == 48 && walks == 3);
    g_rlc_tp = &owner;
    pages[1] = 7; vp++;
    assert(vka_gpu_addr_run(4096, 48, &b, &o) == 48 && b == 14);
    assert(vka_addr_run_need(4096, 16, &b, &o, "remap") == 16 && b == 14);
    g_rlc_tp = NULL;
    walks = 0;
    for (int i = 0; i < 2; i++)
        assert(vertex_run(15, 4096, 48, &b, &o) == 48 && b == 14);
    assert(walks == 1);
    pages[1] = 6; vp++;
    assert(vertex_run(15, 4096, 48, &b, &o) == 48 && b == 12);
    sg++;
    assert(vertex_run(15, 4096, 48, &b, &o) == 48 && walks == 3);
    assert(vertex_run(15, 4096, 0, &b, &o) == 2048);
    assert(vertex_run(15, 4096, 4096, &b, &o) == 2048);
    assert(vertex_run(15, 4096, 4096, &b, &o) == 2048 && walks == 6);
    pages[1] = 0; vp++;
    assert(!vka_addr_run_need(4096, 16, &b, &o, "hole"));
    assert(vka_addr_run_need(11*4096, 16, &b, &o, "lazy") == 16 && b == 22);
}
"""
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'transfer'
            subprocess.run(['cc', '-std=c11', '-x', 'c', '-', '-o', exe], input=source, text=True, check=True)
            subprocess.run([exe], check=True)
