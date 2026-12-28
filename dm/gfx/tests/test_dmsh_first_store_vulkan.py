"""Vulkan first-invocation stores keep a shader fallback and report host writes."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_dmsh_maxwell_fmz import EXIT, PT, RZ, code, op, opcodes, sts


def preamble(shift=5, compare=5, live_uniform=False):
    # One workgroup dimension. Only CTA 0, lane 0 can take @!P0.
    cta = op(0xf0c8, 48) | 0x25 << 20 | 1
    tid = op(0xf0c8, 48) | 0x21 << 20 | 2
    cta_scaled = op(0x3848, 48, rd=3, a=1) | shift << 20
    neg_tid = op(0x5c10, 48, rd=4, a=2, b=RZ) | 1 << 49
    test = 0x5b60 << 48 | compare << 49 | PT << 39 | 3 << 20 | PT << 16 | 4 << 8 | PT
    base_low = op(0x4c10, 48, rd=10, a=RZ) | (0x310 // 4) << 20 | 1 << 47
    base_high = op(0x4c10, 48, rd=11, a=RZ) | (0x314 // 4) << 20 | 1 << 43
    reset = 0xeed8 << 48 | 4 << 48 | 1 << 45 | 4 << 20 | 8 << 16 | 10 << 8 | RZ
    if live_uniform:
        # LDC R12, c[3][R2 + 4] before the reset. At invocation zero this can
        # alias the storage word the reset writes. Keep the read in the shader.
        load = op(0xef94, 48, rd=12, a=2) | 3 << 36 | 4 << 20
        return code(cta, tid, cta_scaled, neg_tid, test, base_low, base_high,
                    load, reset, sts(12, 0), sts(12, 4), EXIT)
    return code(cta, tid, cta_scaled, neg_tid, test, base_low, base_high, reset, sts(3, 0), EXIT)


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class FirstStoreVulkan(unittest.TestCase):
    def translate(self, shader, enabled):
        with tempfile.TemporaryDirectory(prefix='first-store-vulkan-') as tmp:
            work = Path(tmp)
            (work / 'k.bin').write_bytes(shader)
            job = dict(key='k', stage='cs', arch='sm50', code=str(work / 'k.bin'), tex={}, img={},
                       attr={}, fout={}, local=[32, 1, 1], shared=0x1000, ssbo_align=64, first_store=enabled)
            (work / 'jobs.json').write_text(json.dumps([job]), encoding='utf-8')
            result = subprocess.run([os.environ['DMSH_TEST_XLATE'], str(work / 'jobs.json'), tmp],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            if validator := shutil.which('spirv-val'):
                check = subprocess.run([validator, '--target-env', 'vulkan1.3', str(work / 'k.spv')],
                                       capture_output=True, text=True)
                self.assertEqual(check.returncode, 0, check.stdout + check.stderr)
            return json.loads((work / 'k.res.json').read_text(encoding='utf-8')), list(opcodes((work / 'k.spv').read_bytes()))

    def test_recognised_store_is_reported_and_preserved_in_spirv(self):
        ordinary, base_ops = self.translate(preamble(), False)
        enabled, new_ops = self.translate(preamble(), True)
        self.assertNotIn('first_store', ordinary)
        self.assertEqual(enabled.get('first_store'), [{'reg': 0, 'word': 1, 'value': 0}])
        self.assertEqual(new_ops.count(62), base_ops.count(62))  # OpStore
        self.assertGreater(new_ops.count(167), base_ops.count(167))  # OpLogicalAnd guards the original stores

    def test_wrong_workgroup_shift_or_guard_is_unchanged(self):
        for shader in (preamble(shift=4), preamble(compare=2)):
            ordinary, base_ops = self.translate(shader, False)
            enabled, new_ops = self.translate(shader, True)
            self.assertNotIn('first_store', ordinary)
            self.assertNotIn('first_store', enabled)
            self.assertEqual(new_ops, base_ops)

    def test_guest_uniform_read_before_store_keeps_the_shader_path(self):
        shader = preamble(live_uniform=True)
        ordinary, base_ops = self.translate(shader, False)
        enabled, new_ops = self.translate(shader, True)
        self.assertIn(3, [b['slot'] for b in ordinary['cbufs']])
        self.assertNotIn('first_store', enabled)
        self.assertEqual(new_ops, base_ops)
