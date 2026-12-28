#!/usr/bin/env python3
"""NVN2 compute local memory sizing (ctl +0x68 -> dmsh_xlate job lmem)."""
import ast
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1] / 'tools'
sys.path.insert(0, str(TOOLS))
import dmsh_ampere  # noqa: E402
import dmsh_chain  # noqa: E402

XLATE = os.environ.get('DMSH_TEST_XLATE') or str(TOOLS / 'dmsh_xlate_bin/dmsh_xlate')

EXIT = (0x000fea0003800000, 0x000000000000794d)
MOV_R3_C4 = (0x000fe20000000f00, 0x0100000000037a02)   # R3 = c4[0]
STL_R3 = (0x000fe2000000083f, 0x00000003ff007387)      # STL.U32 [RZ + URZ + 0], R3
LDL_R4 = (0x000fe20000000800, 0x0000003fff047983)      # LDL.U32 R4, [RZ + URZ + 0]
SUATOM_R4 = (0x002ea200001ee000, 0x00000c04030c7593)   # SUATOM.ADD.U32 R12, [R3], R4


def inst(hi, lo):
    return struct.pack('<QQ', lo, hi)


class LocalMemoryHelpers(unittest.TestCase):
    def test_compute_local_memory(self):
        ctl = bytearray(0xe0)
        struct.pack_into('<I', ctl, 0x68, 4752)
        self.assertEqual(dmsh_ampere.compute_local_memory(bytes(ctl)), 4752)
        struct.pack_into('<I', ctl, 0x68, 0)
        self.assertEqual(dmsh_ampere.compute_local_memory(bytes(ctl)), 0)
        self.assertEqual(dmsh_ampere.compute_local_memory(bytes(0x68)), 0)


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE') or
                     dmsh_chain.xlate_source_sha() in Path(dmsh_chain.LOCK).read_text(),
                     'set DMSH_TEST_XLATE to a translator built from this source')
class LocalMemoryTranslate(unittest.TestCase):
    CODE = inst(*MOV_R3_C4) + inst(*STL_R3) + inst(*LDL_R4) + inst(*SUATOM_R4) + inst(*EXIT)

    def translate_lmem_words(self, lmem):
        with tempfile.TemporaryDirectory(prefix='cs_lmem_') as d:
            work = Path(d)
            (work / 'k.bin').write_bytes(self.CODE)
            job = dict(
                key='k', stage='cs', arch='sm86', code=str(work / 'k.bin'),
                tex={}, img={}, attr={}, fout={}, local=[32, 1, 1],
                debug=True, ssbo_align=256, nvn2_cs=[0, 0, 3, 0x40, 0, 0, 0],
            )
            if lmem is not None:
                job['lmem'] = lmem
            (work / 'jobs.json').write_text(json.dumps([job]))
            r = subprocess.run([XLATE, str(work / 'jobs.json'), d], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue((work / 'k.spv').exists(), r.stdout + r.stderr)
            # Follow OpVariable (Private) through its pointer and array types to the length constant.
            data = (work / 'k.spv').read_bytes()
            words = struct.unpack(f'<{len(data) // 4}I', data)
            constants, arrays, pointers, private = {}, {}, {}, []
            i = 5
            while i < len(words):
                n, op = words[i] >> 16, words[i] & 0xffff
                self.assertGreater(n, 0)
                if op == 43:
                    constants[words[i+2]] = words[i+3]
                elif op == 28:
                    arrays[words[i+1]] = words[i+3]
                elif op == 32:
                    pointers[words[i+1]] = words[i+3]
                elif op == 59 and words[i+3] == 6:
                    private.append(words[i+1])
                i += n
            lengths = [constants[arrays[pointers[t]]] for t in private if pointers[t] in arrays]
            self.assertEqual(len(lengths), 1)
            return lengths[0]

    def test_lmem_80(self):
        self.assertEqual(self.translate_lmem_words(80), 20)

    def test_lmem_4752(self):
        self.assertEqual(self.translate_lmem_words(4752), 1188)

    def test_lmem_zero_uses_default_4096(self):
        self.assertEqual(self.translate_lmem_words(0), 1024)

    def test_lmem_omitted_uses_default_4096(self):
        self.assertEqual(self.translate_lmem_words(None), 1024)


def _lift_job_for():
    path = TOOLS / 'dmsh_build.py'
    nodes = [n for n in ast.parse(path.read_text()).body if isinstance(n, ast.FunctionDef) and n.name == 'job_for']
    scope = {
        'struct': struct, 'os': os, 'dmsh_ampere': dmsh_ampere,
        'FACTS': {}, 'early_fragment_tests': lambda ctl, code: False,
        'tf_layout': lambda key, ctl: None, 'vertex_ab': lambda key, code, ctl: None,
        'unity_acescc_lut': lambda code: code,
    }
    exec(compile(ast.Module(body=nodes, type_ignores=[]), str(path), 'exec'), scope)
    return scope['job_for']


class JobForLocalMemory(unittest.TestCase):
    job_for = staticmethod(_lift_job_for())

    def _run_job_for(self, stage, code, ctl):
        with tempfile.TemporaryDirectory(prefix='job_lmem_') as d:
            return self.job_for('k', f'{stage}_other.bin', bytes(0x38) + code + ctl, d)[0]

    def _nvn2_ctl(self, stage_byte, code_len, lmem=0):
        ctl = bytearray(0xe0)
        struct.pack_into('<II', ctl, 0, 0x98761234, 0xc9)
        struct.pack_into('<III', ctl, 0x38, code_len, code_len, code_len)
        ctl[0x56] = stage_byte
        if stage_byte == 5:
            struct.pack_into('<I', ctl, 0x68, lmem)

        return bytes(ctl)

    def test_nvn2_cs_passes_nonzero_lmem(self):
        code = inst(*EXIT)
        job = self._run_job_for('cs', code, self._nvn2_ctl(5, len(code), lmem=4752))
        self.assertEqual(job.get('lmem'), 4752)
        job_zero = self._run_job_for('cs', code, self._nvn2_ctl(5, len(code), lmem=0))
        self.assertNotIn('lmem', job_zero)

    def test_nvn1_cs_omits_lmem(self):
        ctl = bytearray(0x880)
        struct.pack_into('<II', ctl, 0, 0x98761234, 1)
        code = bytes(0x20)
        struct.pack_into('<2I', ctl, 0x700, len(code), len(code))
        job = self._run_job_for('cs', code, bytes(ctl))
        self.assertNotIn('lmem', job)


if __name__ == '__main__':
    unittest.main()
