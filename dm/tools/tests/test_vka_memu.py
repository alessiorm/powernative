"""Mesh draws through compute (dm/gfx/vk_android/vka_memu*.c; docs/reference/rendering.md "Mesh draws through compute"): the generated headers are what their sources give
(the helper passes' SPIR-V from memu/*.comp, the test fixtures from dm/host/tests/memu/*.spvasm; skipped without glslangValidator / spirv-as), the record words the C header and
the GLSL passes share are one set, and the switches are documented. The SPIR-V conversion itself is checked by dm/host/tests t_android_memu."""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
import unittest

REPO = Path(__file__).resolve().parents[3]
VKA = REPO / 'dm/gfx/vk_android'


class Memu(unittest.TestCase):
    def regen(self, script, out):
        with tempfile.TemporaryDirectory() as td:
            copy = Path(td) / 'before.h'
            shutil.copy(out, copy)
            try:
                subprocess.run([sys.executable, str(script)], check=True, capture_output=True)
                self.assertEqual(out.read_text(), copy.read_text(), '%s is not what %s makes: run it and commit the header' % (out.name, script.name))
            finally:
                shutil.copy(copy, out)

    @unittest.skipUnless(shutil.which('glslangValidator') and shutil.which('spirv-val'), 'needs glslangValidator and spirv-val')
    def test_helper_header_current(self):
        self.regen(VKA / 'memu/spv.py', VKA / 'vka_memu_helpers_spv.h')

    @unittest.skipUnless(shutil.which('spirv-as') and shutil.which('spirv-val'), 'needs spirv-as and spirv-val')
    def test_fixture_header_current(self):
        self.regen(REPO / 'dm/host/tests/memu/gen.py', REPO / 'dm/host/tests/memu/memu_fixtures.h')

    def test_record_words(self):
        # Every record word has its own index below the record size, and the GLSL passes use only names the header defines
        abi = dict(re.findall(r'^#define (VKA_MEMU_\w+) (\d+)', (VKA / 'vka_memu_abi.h').read_text(), re.M))
        words = {k: int(v) for k, v in abi.items() if k.startswith('VKA_MEMU_R_')}
        size = int(abi['VKA_MEMU_REC_WORDS'])
        spans = {'VKA_MEMU_R_TASK_X': 3, 'VKA_MEMU_R_MESH_X': 3, 'VKA_MEMU_R_DRAW': 5}
        taken = {}
        for k, v in words.items():
            for w in range(v, v + spans.get(k, 1)):
                self.assertLess(w, size, k)
                self.assertNotIn(w, taken, '%s overlaps %s' % (k, taken.get(w)))
                taken[w] = k
        for src in (VKA / 'memu').glob('*'):
            if src.suffix in ('.comp', '.glsl'):
                for name in re.findall(r'VKA_MEMU_\w+', src.read_text()):
                    self.assertIn(name, abi, '%s uses %s' % (src.name, name))

    @unittest.skipUnless(shutil.which('c++'), 'needs a C++ compiler')
    def test_batch_allocations(self):
        # Exercise the helper source directly, with serial equivalents of the GPU
        # atomics. SPIR-V validation cannot tell whether two draw ranges overlap.
        src = (VKA / 'memu/memu_common.glsl').read_text()
        body = src[src.index('uint allocGroups('):].replace('inout uint ', 'uint &')
        setup = (VKA / 'memu/memu_setup.comp').read_text().split('void main()', 1)[1]
        dist = (VKA / 'memu/memu_dist.comp').read_text().split('void main()', 1)[1]
        harness = r"""
#include "vka_memu_abi.h"
#include <algorithm>
#include <cassert>
using std::min;
using std::max;
using uint = unsigned;
struct { uint first, n, cap; } pc = {0, 2, 36};
uint r[4 * VKA_MEMU_REC_WORDS], ctl[16];
uint atomicAdd(uint &u, uint v) { uint old = u; u += v; return old; }
void atomicMax(uint &u, uint v) { u = max(u, v); }
uint atomicCompSwap(uint &u, uint cmp, uint v) { uint old = u; if (old == cmp) u = v; return old; }
struct { uint x; } gl_GlobalInvocationID, gl_WorkGroupID, gl_LocalInvocationID;
uint s[64], a[36];
void barrier() {}
""" + body + "void setup()" + setup + "void dist()" + dist + r"""
int main() {
    // A task that could not be recorded must neither reserve payload space
    // nor distribute counts left over from the previous batch.
    r[VKA_MEMU_R_FLAGS] = VKA_MEMU_F_TASK | VKA_MEMU_F_SKIP;
    r[VKA_MEMU_R_COUNT] = 4;
    r[VKA_MEMU_R_WANT] = 77;
    setup();
    assert(!r[VKA_MEMU_R_CURSOR] && !r[VKA_MEMU_R_NTASK]);
    dist();
    assert(r[VKA_MEMU_R_WANT] == 77);
    // A task payload, then an indexed draw whose vertices and indices fit exactly.
    uint tasks = 1;
    assert(allocGroups(tasks, 5, 1, 1) == 0);
    r[VKA_MEMU_R_FLAGS] = VKA_MEMU_F_INDEXED;
    r[VKA_MEMU_R_VW] = 4;
    r[VKA_MEMU_R_VSTRIDE] = 8;
    r[VKA_MEMU_R_PSTRIDE] = 6;
    r[VKA_MEMU_R_DRAWV] = 6;
    place(0, 2);
    assert(r[VKA_MEMU_R_TOTAL] == 2 && r[VKA_MEMU_R_VBASE] == 8);
    assert(r[VKA_MEMU_R_PBASE] == 24 && r[VKA_MEMU_R_DRAW] == 12);
    assert(ctl[VKA_MEMU_CTL_ASKED] == 36 && ctl[VKA_MEMU_CTL_OVERFLOW] == 0);
    // A fresh batch keeps submission feedback and has the entire arena again.
    pc.first = 2;
    uint base = pc.first * VKA_MEMU_REC_WORDS;
    r[base + VKA_MEMU_R_FLAGS] = VKA_MEMU_F_INTERLEAVED;
    r[base + VKA_MEMU_R_VSTRIDE] = 12;
    r[base + VKA_MEMU_R_MAXV] = 2;
    r[base + VKA_MEMU_R_VW] = 4;
    place(base, 4);
    assert(r[base + VKA_MEMU_R_TOTAL] == 3 && r[base + VKA_MEMU_R_PBASE] == 8);
    assert(ctl[VKA_MEMU_CTL_ASKED] == 48 && ctl[VKA_MEMU_CTL_OVERFLOW] == ~2u);
    assert(ctl[VKA_MEMU_CTL_CAP] == 36 && ctl[VKA_MEMU_CTL_BASE] == 0);
    assert(ctl[VKA_MEMU_CTL_GROUPS] == 4 && ctl[VKA_MEMU_CTL_STRIDE] == 12);
    // A large count must never wrap and let later work overwrite earlier output.
    uint n = ~0u;
    allocGroups(n, 12, 12, 2);
    assert(!n && ctl[VKA_MEMU_CTL_ASKED] == ~0u);
    n = 1;
    allocGroups(n, 4, 4, 0);
    assert(!n);
    assert(ctl[VKA_MEMU_CTL_GROUPS] == 4 && ctl[VKA_MEMU_CTL_KIND] == 0);
}
"""
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'alloc'
            subprocess.run(['c++', '-std=c++17', '-I', str(VKA), '-x', 'c++', '-', '-o', str(exe)],
                           input=harness, text=True, check=True)
            subprocess.run([str(exe)], check=True)

    @unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
    def test_batch_lifetime(self):
        # Run the recording code with a fake allocator and feedback arriving
        # during setup. Neither a Vulkan device nor a real memory shortage is needed.
        arena = (VKA / 'vka_memu.c').read_text()
        replay = (VKA / 'vka_exec.c').read_text()
        prepare = arena[arena.index('static uint32_t g_failed_words;'):arena.index('static int control_make')]
        retire = arena[arena.index('void vka_memu_retire'):arena.index('// ---------- The helper passes')]
        scan = replay[replay.index('static void memu_scan('):replay.index('static void memu_before_draw')]
        harness = r"""
#include <assert.h>
#include <stddef.h>
#include "vka_memu_order.h"
#include "vka_retire.h"
#define VLOG(...) ((void)0)
typedef struct { uint32_t words; } output;
static output pool[8], *g_output;
static struct { uint64_t fence; int used; } g_ar[1];
static int g_cur = -1, allocations;
static uint32_t available;
static uint64_t reserved, retired;
static uint64_t vka_fence_last(void) { return 7; }
static uint64_t vka_exec_cur_fence(void) { return vka_retire_at(reserved, vka_fence_last); }
static void output_free(void *p) { (void)p; }
static void vka_after(uint64_t f, void (*fn)(void *), void *p) {
    assert(p == g_output && fn == output_free);
    retired = f;
}
static output *output_make(uint32_t words) {
    assert(++allocations < 8);
    if (words > available) return NULL;
    pool[allocations].words = words;
    return &pool[allocations];
}
enum { MEMU_BEGIN, MEMU_ADD, MEMU_SETUP, MEMU_TASK, MEMU_DIST, MEMU_MESH, MEMU_END };
static struct { int rc_skip; } S;
static int g_memu_cover, limit = 128, counts[7];
static int vka_memu_batch_limit(void) { return limit; }
static int memu_walk(const uint8_t *p, int phase, int max) {
    if (phase < 0) return 1;
    return counts[phase] = max < 8 ? max : 8;
}
static void vka_memu_batch(int phase, void *d, void *dw, void *p, int i, int bars) {
    if (phase == MEMU_SETUP) limit = vka_memu_next_limit(limit, ~8u);
}
""" + prepare + retire + scan + r"""
int main(void) {
    const uint32_t mib = 1u << 18, budget = 128 * mib;
    available = 16 * mib;
    assert(output_prepare(mib, budget));
    assert(output_prepare(UINT32_MAX, budget));
    assert(g_output->words == available && retired == 8 && allocations == 3);
    available = budget;
    assert(output_prepare(UINT32_MAX, budget) && allocations == 3);
    assert(output_prepare(32 * mib, budget) && g_output->words == 32 * mib);
    vka_memu_retire(8);
    reserved = 12;
    assert(output_prepare(UINT32_MAX, budget));
    assert(g_output->words == budget && retired == 12 && allocations == 5);
    memu_scan(NULL);
    assert(limit == 4 && counts[MEMU_ADD] == 8 && counts[MEMU_TASK] == 8 && counts[MEMU_MESH] == 8);
    memu_scan(NULL);
    assert(counts[MEMU_ADD] == 4 && counts[MEMU_TASK] == 4 && counts[MEMU_MESH] == 4);
}
"""
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'lifetime'
            subprocess.run(['cc', '-std=c11', '-I', str(VKA), '-x', 'c', '-', '-o', str(exe)],
                           input=harness, text=True, check=True)
            subprocess.run([str(exe)], check=True)

    def test_switches_documented(self):
        env = (REPO / 'docs/env_switches.tsv').read_text()
        for name in ('DM_VK_MESH_EMU', 'DM_VK_MESH_EMU_MB', 'DM_VK_MESH_EMU_BATCH'):
            self.assertRegex(env, r'(?m)^%s\t' % name)


if __name__ == '__main__':
    unittest.main()
