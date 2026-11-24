"""dm/gfx/vk_android/spv_flatfs.h (DM_VK_FLAT_FS: a pixel shader stood in for by a flat one that still reads all its inputs), built for the PC with the NDK's clang and run
on a module assembled with its spirv-as; spirv-val checks the result. The flat module keeps every user input with its Location, Component and interpolation, loads each,
writes colour 0, and refuses inputs of other types and a module without a vec4 colour 0. With DM_SPV_DIR=<a folder of .spv pixel shaders>, also every module there."""
import ctypes
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from spv_ndk import NDK, HOST, EXE, REPO   # noqa: E402

FS = '''OpCapability Shader
%glsl = OpExtInstImport "GLSL.std.450"
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %a %b %c %d %e %fc %o0 %o1
OpExecutionMode %main OriginUpperLeft
OpDecorate %a Location 0
OpDecorate %b Location 1
OpDecorate %b NoPerspective
OpDecorate %c Location 2
OpDecorate %c Flat
OpDecorate %d Location 3
OpDecorate %d Component 1
OpDecorate %d Flat
OpDecorate %e Location 4
OpDecorate %e Centroid
OpDecorate %fc BuiltIn FragCoord
OpDecorate %o0 Location 0
OpDecorate %o1 Location 1
%void = OpTypeVoid
%fn = OpTypeFunction %void
%f = OpTypeFloat 32
%i = OpTypeInt 32 1
%u = OpTypeInt 32 0
%v4 = OpTypeVector %f 4
%v2 = OpTypeVector %f 2
%u3 = OpTypeVector %u 3
%pv4 = OpTypePointer Input %v4
%pv2 = OpTypePointer Input %v2
%pi = OpTypePointer Input %i
%pu3 = OpTypePointer Input %u3
%pf = OpTypePointer Input %f
%ov4 = OpTypePointer Output %v4
%a = OpVariable %pv4 Input
%b = OpVariable %pv2 Input
%c = OpVariable %pi Input
%d = OpVariable %pu3 Input
%e = OpVariable %pf Input
%fc = OpVariable %pv4 Input
%o0 = OpVariable %ov4 Output
%o1 = OpVariable %ov4 Output
%main = OpFunction %void None %fn
%l = OpLabel
%x = OpLoad %v4 %a
OpStore %o0 %x
OpStore %o1 %x
OpReturn
OpFunctionEnd
'''


def words(data): return struct.unpack('<%dI' % (len(data) // 4), data)


def ops(data):   # [(opcode, operands)]
    w = words(data); i = 5; r = []
    while i < len(w):
        n = w[i] >> 16; r.append((w[i] & 0xffff, w[i + 1:i + n])); i += n
    return r


@unittest.skipIf(NDK is None, 'no Android NDK')
class SpvFlatFs(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        assert NDK is not None
        cls.tmp = Path(tempfile.mkdtemp()); tools = NDK / 'shader-tools' / HOST; b = NDK / 'toolchains/llvm/prebuilt' / HOST / 'bin'
        cls.spv_as, cls.spv_val = tools / f'spirv-as{EXE}', tools / f'spirv-val{EXE}'
        export = '__declspec(dllexport)' if os.name == 'nt' else '__attribute__((visibility("default")))'
        src = cls.tmp / 't.c'
        src.write_text(f'#include "spv_flatfs.h"\n{export} size_t run(const uint32_t *w, size_t n, uint32_t *sc, uint32_t *o, size_t cap, int *why) {{ return spv_flatfs(w, n, sc, o, cap, why); }}\n')
        inc = ['-I', REPO / 'dm/gfx/vk_android']
        if os.name == 'nt':
            subprocess.run([b / 'clang.exe', '--target=x86_64-pc-windows-msvc', '-ffreestanding', '-nostdlib', '-O1', '-Wall', '-Werror', *inc, '-c', src, '-o', cls.tmp / 't.obj'], check=True)
            subprocess.run([b / 'ld.lld.exe', '-flavor', 'link', '-dll', '-noentry', f'-out:{cls.tmp / "t.dll"}', str(cls.tmp / 't.obj')], check=True)
            cls.lib = ctypes.CDLL(str(cls.tmp / 't.dll'))
        else:
            subprocess.run([b / 'clang', '-shared', '-fPIC', '-O1', '-Wall', '-Werror', *inc, src, '-o', cls.tmp / 't.so'], check=True)
            cls.lib = ctypes.CDLL(str(cls.tmp / 't.so'))
        cls.lib.run.restype = ctypes.c_size_t

    def asm(self, text, name):
        (self.tmp / f'{name}.spvasm').write_text(text)
        subprocess.run([self.spv_as, '--target-env', 'vulkan1.1', self.tmp / f'{name}.spvasm', '-o', self.tmp / f'{name}.spv'], check=True)
        return (self.tmp / f'{name}.spv').read_bytes()

    def run_on(self, data, cap=4096):
        w = words(data); n = len(w)
        W = (ctypes.c_uint32 * n)(*w); S = (ctypes.c_uint32 * (4 * w[3]))(); O = (ctypes.c_uint32 * cap)(); why = ctypes.c_int()
        k = self.lib.run(W, n, S, O, cap, ctypes.byref(why))
        return (bytes(O)[:4 * k] if k else None), why.value

    def valid(self, out, env='vulkan1.1'):
        (self.tmp / 'o.spv').write_bytes(out)
        r = subprocess.run([self.spv_val, '--target-env', env, self.tmp / 'o.spv'], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_reads_every_input(self):
        out, why = self.run_on(self.asm(FS, 'fs')); self.assertEqual(why, 0); self.valid(out)
        o = ops(out)
        locs = {x[0]: x[2] for op, x in o if op == 71 and x[1] == 30}
        inputs = [x[1] for op, x in o if op == 59 and x[2] == 1]
        self.assertEqual(sorted(locs[v] for v in inputs), [0, 1, 2, 3, 4])   # the five user inputs, not FragCoord
        loads = {x[2] for op, x in o if op == 61}; self.assertEqual(loads, set(inputs))   # each loaded
        decs = {(x[0], x[1]) for op, x in o if op == 71 and len(x) == 2}
        by_loc = {locs[v]: v for v in inputs}
        self.assertIn((by_loc[1], 13), decs); self.assertIn((by_loc[2], 14), decs); self.assertIn((by_loc[3], 14), decs); self.assertIn((by_loc[4], 16), decs)
        self.assertIn((by_loc[3], 31, 1), {tuple(x) for op, x in o if op == 71 and len(x) == 3})   # Component 1 kept
        self.assertEqual(sum(1 for op, x in o if op == 129), 4 + 2 + 1 + 3 + 1)   # every component added
        self.assertEqual([op for op, x in o if op in (180, 169)], [180, 169])   # then compared with a value it never takes, the colour chosen by it

    def test_refuses_matrix_input(self):
        text = FS.replace('%v2 = OpTypeVector %f 2', '%v2 = OpTypeVector %f 2\n%m2 = OpTypeMatrix %v2 2\n%pm = OpTypePointer Input %m2').replace('%b = OpVariable %pv2 Input', '%b = OpVariable %pm Input')
        out, why = self.run_on(self.asm(text, 'mat')); self.assertIsNone(out); self.assertEqual(why, 2)

    def test_refuses_without_colour0_vec4(self):
        text = FS.replace('OpDecorate %o0 Location 0', 'OpDecorate %o0 Location 2')
        out, why = self.run_on(self.asm(text, 'noc0')); self.assertIsNone(out); self.assertEqual(why, 2)

    def test_room(self):
        out, why = self.run_on(self.asm(FS, 'room'), cap=40); self.assertIsNone(out); self.assertEqual(why, 3)

    def test_ocarina_light_shaders(self):   # the light pass's pixel shaders kept beside this tree (switch-dumps/ocarina-work/lichtpass), when present
        d = REPO.parent / 'switch-dumps' / 'ocarina-work' / 'lichtpass'
        files = [p for p in sorted(d.glob('ps_*.spv')) if '.vary' not in p.name] if d.is_dir() else []
        if os.environ.get('DM_SPV_DIR'): files += sorted(Path(os.environ['DM_SPV_DIR']).glob('*.spv'))
        if not files: self.skipTest('no light pass pixel shaders beside the tree')
        done = 0
        for p in files:
            data = p.read_bytes(); w = words(data)
            if w[0] != 0x07230203: continue
            out, why = self.run_on(data, cap=8192)
            if out is None: continue
            self.valid(out, 'vulkan1.1spv1.4' if w[1] >= 0x10400 else 'vulkan1.1'); done += 1
        self.assertGreater(done, 0)


if __name__ == '__main__':
    unittest.main()
