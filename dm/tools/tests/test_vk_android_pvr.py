"""The PowerVR path (dm/gfx/tools/vk_android_pvr.py): pvr_lean's rewrites keep the module valid, take only the translator's exact shapes, and keep
FlushDenormal's results exact (compares of the flushed value rewritten, its other uses untouched). The spirv-val check needs SPIRV-Tools."""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
import unittest

TOOLS = Path(__file__).resolve().parents[3] / 'dm/gfx/tools'
sys.path.insert(0, str(TOOLS))
import vk_android_spv as spv   # noqa: E402
import vk_android_pvr as pvr   # noqa: E402

# FMNMX against 0 with the OR folded (a << 1 == 0 ? 0 : max(0, a)), FSETP .FTZ's flush of a (used as a value: stays) and of b (only compared: < 0 and the mirrored unordered == 0, rewritten), FMNMX's signed-zero minimum,
# FMUL.RZ.FTZ's rounding and its flush, and a look-alike select that must stay
LEAN_PS = '''OpCapability Shader
%glsl = OpExtInstImport "GLSL.std.450"
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %in %out
OpExecutionMode %main OriginUpperLeft
OpDecorate %in Location 0
OpDecorate %out Location 0
%void = OpTypeVoid
%fn = OpTypeFunction %void
%float = OpTypeFloat 32
%uint = OpTypeInt 32 0
%int = OpTypeInt 32 1
%bool = OpTypeBool
%v4float = OpTypeVector %float 4
%pin = OpTypePointer Input %v4float
%pout = OpTypePointer Output %v4float
%in = OpVariable %pin Input
%out = OpVariable %pout Output
%f0 = OpConstant %float 0
%f2 = OpConstant %float 2
%fmin = OpConstant %float 1.17549435e-38
%i0 = OpConstant %int 0
%i1 = OpConstant %int 1
%iabs = OpConstant %int 2147483647
%isign = OpConstant %int -2147483648
%u7f7f = OpConstant %uint 2139095039
%u008 = OpConstant %uint 8388608
%main = OpFunction %void None %fn
%l = OpLabel
%v = OpLoad %v4float %in
%a = OpCompositeExtract %float %v 0
%ab = OpBitcast %int %a
%b = OpCompositeExtract %float %v 1
%fa = OpExtInst %float %glsl FAbs %a
%lt = OpFOrdLessThan %bool %fa %fmin
%fl = OpSelect %float %lt %f0 %a
%fb = OpExtInst %float %glsl FAbs %b
%ltb = OpFOrdLessThan %bool %fb %fmin
%flb = OpSelect %float %ltb %f0 %b
%c1 = OpFOrdLessThan %bool %flb %f0
%c2 = OpFUnordEqual %bool %f0 %flb
%c3 = OpFOrdGreaterThan %bool %flb %f2
%c4 = OpIsNan %bool %flb
%c14 = OpLogicalOr %bool %c1 %c4
%c12 = OpLogicalOr %bool %c14 %c2
%c = OpLogicalOr %bool %c12 %c3
%cs = OpSelect %float %c %a %b
%x0 = OpFAdd %float %fl %cs
%xs = OpShiftLeftLogical %int %ab %i1
%xz = OpIEqual %bool %xs %i0
%mx = OpExtInst %float %glsl FMax %f0 %a
%mxb = OpBitcast %int %mx
%mxs = OpSelect %int %xz %i0 %mxb
%mxf = OpBitcast %float %mxs
%x = OpFAdd %float %x0 %mxf
%bb = OpBitcast %int %b
%or = OpBitwiseOr %int %ab %bb
%sh = OpShiftLeftLogical %int %or %i1
%bz = OpIEqual %bool %sh %i0
%mn = OpExtInst %float %glsl NMin %a %b
%orf = OpBitcast %float %or
%min = OpSelect %float %bz %orf %mn
%p = OpFMul %float %a %b
%pb = OpBitcast %int %p
%pa = OpBitwiseAnd %int %pb %iabs
%pm = OpISub %int %pa %i1
%pmu = OpBitcast %uint %pm
%ok = OpULessThan %bool %pmu %u7f7f
%dn = OpISub %int %pb %i1
%rz = OpSelect %int %ok %dn %pb
%ra = OpBitwiseAnd %int %rz %iabs
%rau = OpBitcast %uint %ra
%tiny = OpULessThan %bool %rau %u008
%rs = OpBitwiseAnd %int %rz %isign
%ft = OpSelect %int %tiny %rs %rz
%res = OpBitcast %float %ft
%keep = OpSelect %int %bz %dn %pb
%kf = OpBitcast %float %keep
%o = OpCompositeConstruct %v4float %x %min %res %kf
OpStore %out %o
OpReturn
OpFunctionEnd
'''


@unittest.skipUnless(shutil.which('spirv-as') and shutil.which('spirv-val'), 'SPIRV-Tools not installed')
class PvrLean(unittest.TestCase):
    def module(self, text):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / 'a.spvasm').write_text(text)
            subprocess.run(['spirv-as', '--target-env', 'spv1.3', str(Path(d) / 'a.spvasm'), '-o', str(Path(d) / 'a.spv')], check=True)
            return spv.Module((Path(d) / 'a.spv').read_bytes())

    def valid(self, m):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'b.spv'; p.write_bytes(m.data())
            r = subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', str(p)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            return subprocess.run(['spirv-dis', str(p)], capture_output=True, text=True).stdout if shutil.which('spirv-dis') else ''

    def test_pvr_lean(self):
        m = self.module(LEAN_PS)
        self.assertEqual(pvr.pvr_lean(m), 8)   # the minimum, max(0, a)'s folded form, the rounding and its flush; b's three compares and its isnan. a's flush and the look-alike stay
        text = self.valid(m)
        if text:
            sel = {x[2] for x in m.ins if x[0] & 0xffff == spv.OP_SELECT}
            self.assertFalse([x for x in m.ins if 180 <= x[0] & 0xffff <= 191 and sel & set(x[3:])])   # no compare reads a flush any more
            self.assertRegex(text, r'OpFOrdLessThanEqual %bool %27 %float_n1_17549435en38')   # flush(b) < 0 → b <= -2^-126
            self.assertRegex(text, r'OpFUnordLessThan %bool %31 %float_1_17549435en38')   # 0 == flush(b), unordered → |b| < 2^-126, unordered
            self.assertRegex(text, r'OpFOrdGreaterThan %bool %27 %float_2')   # flush(b) > 2 → b > 2
            self.assertNotIn('OpULessThan', text)
            self.assertIn('NMin', text)
            self.assertEqual(text.count('OpISub'), 1)   # the look-alike's r - 1
        self.assertEqual(pvr.pvr_lean(m), 0)

    def test_rules_one_by_one(self):
        counts = {r: pvr.pvr_lean(self.module(LEAN_PS), {r}) for r in pvr.RULES}
        self.assertEqual(counts, {'round': 1, 'flush': 1, 'ftzcmp': 4, 'minmax': 2})   # together the 8 of test_pvr_lean
        self.assertEqual(pvr.rules_of('1'), set(pvr.RULES)); self.assertEqual(pvr.rules_of('0'), set()); self.assertEqual(pvr.rules_of('round, minmax'), {'round', 'minmax'})
        self.assertRaises(ValueError, pvr.rules_of, 'rund')

    def test_ftzvar_opt_in(self):
        """flush(a) > flush(b)-style compares of two variables: untouched by 1 (exact rules only), both operands unflushed with ftzvar"""
        text = LEAN_PS.replace('%c3 = OpFOrdGreaterThan %bool %flb %f2', '%c3 = OpFOrdGreaterThan %bool %flb %fl')
        self.assertEqual(pvr.rules_of('1'), set(pvr.RULES)); self.assertEqual(pvr.rules_of('1,ftzvar'), set(pvr.RULES) | {'ftzvar'})
        m = self.module(text); pvr.pvr_lean(m, pvr.rules_of('1'))
        sel = {x[2] for x in m.ins if x[0] & 0xffff == spv.OP_SELECT}
        self.assertTrue([x for x in m.ins if x[0] & 0xffff == 186 and sel & set(x[3:])])   # the variable compare still reads the flushes
        m = self.module(text); pvr.pvr_lean(m, pvr.rules_of('1,ftzvar')); self.valid(m)
        sel = {x[2] for x in m.ins if x[0] & 0xffff == spv.OP_SELECT}
        self.assertFalse([x for x in m.ins if 180 <= x[0] & 0xffff <= 191 and sel & set(x[3:])])

    def test_ftz_vs_zero_exact(self):
        """FTZ_VS_ZERO against flush itself, on zeros, denormals, normals, infinities and NaN of both signs"""
        import math, struct
        f = lambda bits: struct.unpack('<f', struct.pack('<I', bits))[0]
        minn, nminn = f(pvr.MINN), f(pvr.NEG_MINN)
        vals = [f(b) for b in (0, 0x80000000, 1, 0x80000001, 0x007fffff, 0x807fffff, 0x00800000, 0x80800000, 0x3f800000, 0xbf800000, 0x7f800000, 0xff800000, 0x7fc00000)]
        cmp = [lambda a, b: a == b, lambda a, b: a != b, lambda a, b: a < b, lambda a, b: a > b, lambda a, b: a <= b, lambda a, b: a >= b]
        for k, (kind, on_abs, bound) in pvr.FTZ_VS_ZERO.items():
            for unord in (0, 1):
                for v in vals:
                    fl = 0.0 if abs(v) < minn else v
                    want = (math.isnan(fl) and bool(unord)) or (not math.isnan(fl) and cmp[k](fl, 0.0))
                    x = abs(v) if on_abs else v
                    got = (math.isnan(x) and bool(unord)) or (not math.isnan(x) and cmp[kind](x, minn if bound == pvr.MINN else nminn))
                    self.assertEqual(got, want, (k, unord, v))
                    self.assertEqual(cmp[pvr.MIRROR[k]](fl, 0.0) if not math.isnan(fl) else True, cmp[k](0.0, fl) if not math.isnan(fl) else True)


if __name__ == '__main__':
    unittest.main()
