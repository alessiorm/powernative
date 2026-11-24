"""dm/gfx/vk_android/ (port of droidnative 6bbfcc20 dm/android/) spv_fsum.h (the translator's float atomic adds to a fixed word, compare-and-swap loops, summed across the subgroup first and made by one invocation), built for
the PC and run on compute shaders assembled with the NDK's spirv-as in the translator's form (InstEmitMemory.EmitAtomicAddF32, DebugMode locals and SSA values); spirv-val
checks each result. Loops on a computed element or whose result is read later are left. Skipped without the NDK.
With DM_SPV_DIR=<a game's packed spv folder>, also run over every module there with a compare-and-swap in a loop: each result must pass spirv-val."""
import ctypes
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from spv_ndk import NDK, HOST, EXE, REPO   # noqa: E402

FORM, ROOM = 1, 2   # spv_fsum.h's reasons
ENV = {0x10300: 'vulkan1.1', 0x10400: 'vulkan1.1spv1.4', 0x10500: 'vulkan1.2', 0x10600: 'vulkan1.3'}


def cs(words=(0,), debug=True, index=None, use_after=False, value_int=False):
    """A compute shader that adds a float value to storage words (constant elements `words`, or element `index`, an id) through the translator's loop: load the word,
    FAdd, OpAtomicCompareExchange, again while the word changed. debug: every value through a Function local, as DebugMode writes it; use_after: the loop's result
    (the word before the add) stored after the loop; value_int: the value an int bitcast to float in the loop, as some shaders have it"""
    out = []
    pre = ['%v = OpConvertUToF %float %x']
    if debug: pre += ['OpStore %lv %v']
    if value_int:
        pre = ['%vi = OpBitcast %int %x'] + (['OpStore %lvi %vi'] if debug else [])
    body_end = []
    for n, w in enumerate(words):
        el = index or f'%i{w}'
        comp = []
        if index == 'c0':   # the address from a local stored before the loop, the base from the uniform block c0 (64-byte aligned binding), through a once-stored local
            el = f'%ix{n}'
            comp = [f'%ad{n} = OpLoad %int %laddr', f'%cc{n} = OpAccessChain %puu %cbuf %i0 %i49', f'%cv{n} = OpLoad %uint %cc{n}', f'%ci{n} = OpBitcast %int %cv{n}',
                    f'%cm{n} = OpBitwiseAnd %int %ci{n} %in64', f'%df{n} = OpISub %int %ad{n} %cm{n}', f'%sh{n} = OpShiftRightLogical %int %df{n} %i2',
                    f'OpStore %lix{n} %sh{n}', f'%ix{n} = OpLoad %int %lix{n}']
        out += [f'OpBranch %h{n}', f'%h{n} = OpLabel', f'OpLoopMerge %m{n} %c{n} None', f'OpBranch %b{n}', f'%b{n} = OpLabel', *comp,
                f'%p{n} = OpAccessChain %psu %buf %i0 {el}', f'%o{n} = OpLoad %uint %p{n}', f'%of{n} = OpBitcast %float %o{n}']
        if debug: out += [f'OpStore %lo{n} %of{n}', f'%oa{n} = OpLoad %float %lo{n}']
        old = f'%oa{n}' if debug else f'%of{n}'
        if value_int:
            out += [f'%vl{n} = OpLoad %int %lvi' if debug else f'%vl{n} = OpCopyObject %int %vi', f'%va{n} = OpBitcast %float %vl{n}']
        else:
            out += [f'%va{n} = OpLoad %float %lv'] if debug else []
        val = f'%va{n}' if (debug or value_int) else '%v'
        out += [f'%s{n} = OpFAdd %float {old} {val}']
        if debug: out += [f'OpStore %ls{n} %s{n}', f'%sa{n} = OpLoad %float %ls{n}']
        snew = f'%sa{n}' if debug else f'%s{n}'
        out += [f'%q{n} = OpAccessChain %psu %buf %i0 {el}', f'%nu{n} = OpBitcast %uint {snew}', f'%ou{n} = OpBitcast %uint {old}',
                f'%r{n} = OpAtomicCompareExchange %uint %q{n} %u1 %u0 %u0 %nu{n} %ou{n}']
        if debug: out += [f'OpStore %lr{n} %r{n}', f'%ra{n} = OpLoad %uint %lr{n}']
        res = f'%ra{n}' if debug else f'%r{n}'
        out += [f'%ne{n} = OpINotEqual %bool {res} %ou{n}', f'OpBranch %c{n}', f'%c{n} = OpLabel', f'OpBranchConditional %ne{n} %h{n} %m{n}', f'%m{n} = OpLabel']
        if use_after: body_end += [f'%pa{n} = OpAccessChain %psu %buf %i0 %i9', f'OpStore %pa{n} {"%ra" if debug else "%r"}{n}' if not debug else f'%rz{n} = OpLoad %uint %lr{n}', *( [f'OpStore %pa{n} %rz{n}'] if debug else [])]
    locs = ['%lv = OpVariable %pff Function', '%lvi = OpVariable %pfi Function', '%laddr = OpVariable %pfi Function'] + [f'%lix{n} = OpVariable %pfi Function' for n in range(len(words))] + [f'%l{t}{n} = OpVariable {ty} Function' for n in range(len(words)) for t, ty in (('o', '%pff'), ('s', '%pff'), ('r', '%pfu'))]
    if not debug: locs = [x for x in locs if '%laddr' in x or '%lix' in x]
    return f'''OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main" %lid
OpExecutionMode %main LocalSize 64 1 1
OpDecorate %lid BuiltIn LocalInvocationId
OpDecorate %ra_t ArrayStride 4
OpMemberDecorate %bb 0 Offset 0
OpDecorate %bb Block
OpDecorate %buf DescriptorSet 0
OpDecorate %buf Binding 3
OpDecorate %cra ArrayStride 16
OpMemberDecorate %cbb 0 Offset 0
OpDecorate %cbb Block
OpDecorate %cbuf DescriptorSet 0
OpDecorate %cbuf Binding 4
%void = OpTypeVoid
%fn = OpTypeFunction %void
%uint = OpTypeInt 32 0
%int = OpTypeInt 32 1
%float = OpTypeFloat 32
%bool = OpTypeBool
%v3uint = OpTypeVector %uint 3
%ra_t = OpTypeRuntimeArray %uint
%bb = OpTypeStruct %ra_t
%pbb = OpTypePointer StorageBuffer %bb
%psu = OpTypePointer StorageBuffer %uint
%buf = OpVariable %pbb StorageBuffer
%pv3 = OpTypePointer Input %v3uint
%lid = OpVariable %pv3 Input
%pff = OpTypePointer Function %float
%pfu = OpTypePointer Function %uint
%pfi = OpTypePointer Function %int
%i0 = OpConstant %int 0
%i1 = OpConstant %int 1
%i2 = OpConstant %int 2
%i3 = OpConstant %int 3
%i9 = OpConstant %int 9
%u0 = OpConstant %uint 0
%u1 = OpConstant %uint 1
%u64 = OpConstant %uint 64
%i49 = OpConstant %int 49
%in64 = OpConstant %int -64
%cra = OpTypeArray %uint %u64
%cbb = OpTypeStruct %cra
%pcbb = OpTypePointer Uniform %cbb
%puu = OpTypePointer Uniform %uint
%cbuf = OpVariable %pcbb Uniform
%main = OpFunction %void None %fn
%ml = OpLabel
{chr(10).join(locs)}
%lvv = OpLoad %v3uint %lid
%x = OpCompositeExtract %uint %lvv 0
%xi = OpBitcast %int %x
OpStore %laddr %i9
{chr(10).join(pre)}
{chr(10).join(out)}
{chr(10).join(body_end)}
OpReturn
OpFunctionEnd
'''


def ops(data):
    w = struct.unpack('<%dI' % (len(data) // 4), data); i = 5; out = []
    while i < len(w): n = w[i] >> 16; out.append((w[i] & 0xffff, w[i + 1:i + n])); i += max(n, 1)
    return out


@unittest.skipIf(NDK is None, 'no Android NDK')
class SpvFsum(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        assert NDK is not None
        cls.tmp = Path(tempfile.mkdtemp())
        tools = NDK / 'shader-tools' / HOST; cls.spv_as, cls.spv_val = tools / f'spirv-as{EXE}', tools / f'spirv-val{EXE}'
        cls.bin = NDK / 'toolchains/llvm/prebuilt' / HOST / 'bin'
        src = cls.tmp / 't.c'
        export = '__declspec(dllexport)' if os.name == 'nt' else '__attribute__((visibility("default")))'
        src.write_text(f'#include "spv_fsum.h"\n{export} size_t run(const uint32_t *w, size_t n, uint32_t *sc, uint32_t *o, size_t cap, int *why) {{ return spv_fsum(w, n, sc, o, cap, why); }}\n'
                       f'{export} int wanted(const uint32_t *w, size_t n) {{ return spv_fsum_wanted(w, n); }}\n')
        env = dict(os.environ, MSYS_NO_PATHCONV='1')
        if os.name == 'nt':   # no C library: a DLL linked by lld alone
            subprocess.run([cls.bin / 'clang.exe', '--target=x86_64-pc-windows-msvc', '-ffreestanding', '-nostdlib', '-mno-stack-arg-probe', '-O1', '-Wall', '-Werror', '-I', REPO / 'dm/gfx/vk_android', '-c', src,
                            '-o', cls.tmp / 't.obj'], check=True)
            subprocess.run([cls.bin / 'ld.lld.exe', '-flavor', 'link', '-dll', '-noentry', f'-out:{cls.tmp / "t.dll"}', str(cls.tmp / 't.obj')], check=True, env=env)
            cls.lib = ctypes.CDLL(str(cls.tmp / 't.dll'))
        else:   # the system's clang, as test_spv_limits.py explains
            cc = ['xcrun', 'clang'] if sys.platform == 'darwin' else [shutil.which('clang') or cls.bin / 'clang']
            subprocess.run([*cc, '-shared', '-fPIC', '-O1', '-Wall', '-Wextra', '-Werror', '-I', REPO / 'dm/gfx/vk_android', src, '-o', cls.tmp / 't.so'], check=True)
            cls.lib = ctypes.CDLL(str(cls.tmp / 't.so'))
        cls.lib.run.restype = ctypes.c_size_t; cls.lib.run.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p]
        cls.lib.wanted.argtypes = [ctypes.c_void_p, ctypes.c_size_t]

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, ignore_errors=True)

    def asm(self, text, name, env='vulkan1.1'):
        (self.tmp / f'{name}.spvasm').write_text(text)
        subprocess.run([self.spv_as, '--target-env', env, self.tmp / f'{name}.spvasm', '-o', self.tmp / f'{name}.spv'], check=True)
        return (self.tmp / f'{name}.spv').read_bytes()

    def valid(self, data, name, env='vulkan1.1'):
        (self.tmp / f'{name}.out.spv').write_bytes(data)
        r = subprocess.run([self.spv_val, '--target-env', env, self.tmp / f'{name}.out.spv'], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def run_on(self, data, cap=None):
        n = len(data) // 4; w = (ctypes.c_uint32 * n).from_buffer_copy(data); cap = cap or 2 * n + 4096; o = (ctypes.c_uint32 * cap)()
        sc = (ctypes.c_uint32 * (4 * struct.unpack_from('<I', data, 12)[0]))(); why = ctypes.c_int(-1)
        k = self.lib.run(w, n, sc, o, cap, ctypes.byref(why))
        return (bytes(o)[:4 * k] if k else None), why.value

    def check(self, text, name, loops, env='vulkan1.1'):
        data = self.asm(text, name, env)
        self.assertTrue(self.lib.wanted((ctypes.c_uint32 * (len(data) // 4)).from_buffer_copy(data), len(data) // 4))
        out, why = self.run_on(data); self.assertIsNotNone(out, why); assert out is not None
        self.valid(out, name, env)
        o = ops(out)
        caps = {x[0] for op, x in o if op == 17}; self.assertTrue({61, 63} <= caps)
        sums = [x for op, x in o if op == 350]; els = [x for op, x in o if op == 333]
        self.assertEqual((len(sums), len(els)), (loops, loops))
        self.assertTrue(all(x[3] == 0 for x in sums))   # Reduce
        adds = [x for op, x in o if op == 129]; self.assertEqual(sorted(x[3] if x[3] in {s[1] for s in sums} else x[2] for x in adds), sorted(s[1] for s in sums))   # each add takes a sum
        # each loop entered on its election: a selection whose condition is the elect, whose merge is the loop's old merge; the loop merges into a new block that goes there
        conds = [x for op, x in o if op == 250 and x[0] in {e[1] for e in els}]; self.assertEqual(len(conds), loops)
        lms = [x for op, x in o if op == 246]
        for x in lms:
            j = next(i for i, (op, y) in enumerate(o) if op == 248 and y[0] == x[0])
            self.assertEqual(o[j + 1][0], 249)   # the new merge block: a branch on
        self.assertEqual(len([x for op, x in o if op == 230]), loops)   # the compare-and-swaps stay
        # each loop reads the word once before it (into a new local) and starts each retry from what its compare-and-swap found
        oi = ops(data); before = {x[1] for op, x in oi if op == 59 and x[2] == 7}
        new = {x[1] for op, x in o if op == 59 and x[2] == 7} - before; self.assertEqual(len(new), loops)
        cas = {x[1] for op, x in o if op == 230}
        self.assertEqual(len({x[0] for op, x in o if op == 62 and x[0] in new and x[1] in cas}), loops)
        self.assertEqual(len([x for op, x in o if op == 61 and x[2] in new]), loops)   # the loop's load of the word, now of the local
        return o

    def test_debug_form(self): self.check(cs(), 'dbg', 1)

    def test_ssa_form(self): self.check(cs(debug=False), 'ssa', 1)

    def test_chained_loops(self): self.check(cs(words=(0, 1, 2, 3)), 'four', 4)   # one loop's merge is the next one's preheader

    def test_int_value(self): self.check(cs(value_int=True), 'ival', 1)

    def test_spirv_14(self): self.check(cs().replace('"main" %lid', '"main" %lid %buf'), 'v14', 1, 'vulkan1.1spv1.4')

    def guarded(self, text, name):   # a computed word: the sum only where OpGroupNonUniformAllEqual holds; else every invocation its own loop with its own value
        data = self.asm(text, name); out, why = self.run_on(data); self.assertIsNotNone(out, why); assert out is not None
        self.valid(out, name); o = ops(out)
        self.assertIn(62, {x[0] for op, x in o if op == 17})   # GroupNonUniformVote
        ae = [x for op, x in o if op == 336]; self.assertEqual(len(ae), 1)
        nae = [x for op, x in o if op == 168 and x[2] == ae[0][1]]; run = [x for op, x in o if op == 166 and nae and x[3] == nae[0][1]]; self.assertEqual(len(run), 1)
        self.assertEqual(len([x for op, x in o if op == 250 and x[0] == run[0][1]]), 1)   # the loop entered on elected-or-not-all-equal
        sel = [x for op, x in o if op == 169 and x[2] == ae[0][1]]; self.assertEqual(len(sel), 1)
        self.assertTrue(any(op == 129 and sel[0][1] in x[2:4] for op, x in o))   # the add takes the selected value
        self.assertEqual(len([x for op, x in o if op == 230]), 1)
        return o, ae[0]

    def test_computed_element_guarded(self):   # each invocation may add to another word: the sum only when all reach the same one
        self.guarded(cs(index='%xi'), 'idx')

    def test_c0_base_index(self):   # Ocarina's form on our host: (address - (c0 & -64)) >> 2 computed in the loop through locals, copied before it for the check
        o, ae = self.guarded(cs(index='c0'), 'c0idx')
        pre = [op for op, x in o]
        self.assertGreaterEqual(pre.count(199), 2)   # the BitwiseAnd: the loop's and its copy before the loop
        self.assertGreaterEqual(pre.count(130), 2)   # the ISub likewise

    def test_c0_base_index_ssa(self): self.guarded(cs(index='c0', debug=False), 'c0ssa')

    def test_storage_buffer_index_left(self):   # an index read from the storage buffer itself: the loop may change it, left
        text = cs(index='c0').replace('%cc0 = OpAccessChain %puu %cbuf %i0 %i49', '%cc0 = OpAccessChain %psu %buf %i0 %i49').replace('%cv0 = OpLoad %uint %cc0', '%cv0 = OpLoad %uint %cc0')
        out, why = self.run_on(self.asm(text, 'sbidx')); self.assertIsNone(out); self.assertEqual(why, FORM)

    def test_result_used_left(self):   # an ATOM whose value before the add is read after the loop
        out, why = self.run_on(self.asm(cs(use_after=True), 'use')); self.assertIsNone(out); self.assertEqual(why, FORM)

    def test_room(self):
        data = self.asm(cs(), 'room'); out, why = self.run_on(data, cap=len(data) // 4 + 4); self.assertIsNone(out); self.assertEqual(why, ROOM)

    @unittest.skipUnless(os.environ.get('DM_SPV_DIR'), 'DM_SPV_DIR (a game\'s packed spv folder) not set')
    def test_game_modules(self):
        d = Path(os.environ['DM_SPV_DIR']); n = done = 0; bad = []
        for p in sorted(d.glob('*.spv')):
            data = p.read_bytes()
            if len(data) < 20 or not self.lib.wanted((ctypes.c_uint32 * (len(data) // 4)).from_buffer_copy(data), len(data) // 4): continue
            n += 1; out, why = self.run_on(data)
            if out is None: continue
            done += 1; (self.tmp / 'g.spv').write_bytes(out)
            r = subprocess.run([self.spv_val, '--target-env', ENV.get(struct.unpack_from('<I', data, 4)[0], 'vulkan1.1'), self.tmp / 'g.spv'], capture_output=True, text=True)
            if r.returncode: bad.append(f'{p.name}: {(r.stdout + r.stderr).strip()[:200]}')
        print(f'\n{n} modules with a compare-and-swap and a loop in {d}: {done} rewritten, invalid {len(bad)}')
        self.assertFalse(bad, '\n'.join(bad[:10]))


if __name__ == '__main__':
    unittest.main()
