"""Translate Maxwell .FMZ instruction forms and verify the zero-factor path in SPIR-V."""
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

PT, RZ = 7, 255
SCHED = 0x001f8000fc0007e0

NOP = 0x50b0000000070f00

EXIT = 0xe30000000007000f

SR_TID_X = 0x21

def op(top, shift, **fields):
    bit = dict(rd=0, a=8, b=20, guard=16)
    v = top << shift | PT << 16
    for k, value in fields.items(): v |= value << bit[k]
    return v

def s2r_tid(rd): return op(0xf0c8, 48) | SR_TID_X << 20 | rd

def sts(rd, offset): return op(0xef58, 48, rd=rd, a=RZ) | 4 << 48 | offset << 20

def code(*insts):
    out = b''
    for k in range(0, len(insts), 3):
        out += struct.pack('<4Q', SCHED, *(tuple(insts[k:k + 3]) + (NOP, NOP))[:3])
    return out

TWO = 0x40000000

def imm20_bits(f32_bits):
    imm20 = (f32_bits >> 12) & 0xFFFFF
    return (imm20 & 0x7FFFF) << 20 | ((imm20 >> 19) & 1) << 56

FTZ, FMZ = 1, 2
RN = 0


def fmul_r(rd, a, b, mode=FMZ, scale=0, rnd=RN):
    return op(0xB8D, 51, rd=rd, a=a, b=b) | rnd << 39 | scale << 41 | mode << 44

def fmul_i(rd, a, f32_bits, mode=FMZ, scale=0, rnd=RN):
    return op(0x1C, 57, rd=rd, a=a) | 0xD << 51 | imm20_bits(f32_bits) | rnd << 39 | scale << 41 | mode << 44

def fmul_c(rd, a, slot, word, mode=FMZ, scale=0, rnd=RN):
    return op(0x98D, 51, rd=rd, a=a) | slot << 34 | word << 20 | rnd << 39 | scale << 41 | mode << 44

def fmul32i(rd, a, imm, mode=FMZ):
    return op(0x1E, 56, rd=rd, a=a) | (imm & 0xFFFFFFFF) << 20 | mode << 53

def ffma_r(rd, a, b, c, mode=FMZ, rnd=RN):
    return op(0xB3, 55, rd=rd, a=a, b=b) | c << 39 | rnd << 51 | mode << 53

def ffma_i(rd, a, f32_bits, c, mode=FMZ, rnd=RN):
    return op(0x19, 57, rd=rd, a=a) | 1 << 55 | imm20_bits(f32_bits) | c << 39 | rnd << 51 | mode << 53

def ffma_c(rd, a, slot, word, c, mode=FMZ, rnd=RN):
    return op(0x93, 55, rd=rd, a=a) | slot << 34 | word << 20 | c << 39 | rnd << 51 | mode << 53

def ffma_rc(rd, a, b, slot, word, mode=FMZ, rnd=RN):
    return op(0xA3, 55, rd=rd, a=a) | slot << 34 | word << 20 | b << 39 | rnd << 51 | mode << 53

def ffma32i(rd, a, imm, mode=FMZ):
    return op(0x3, 58, rd=rd, a=a) | (imm & 0xFFFFFFFF) << 20 | mode << 53

def opcodes(spv):
    words = struct.unpack(f'<{len(spv) // 4}I', spv)
    offset = 5
    while offset < len(words):
        word = words[offset]
        yield word & 0xFFFF
        offset += word >> 16


def translate(test, binary, **options):
    with tempfile.TemporaryDirectory(prefix='dmsh-spv-') as temporary:
        work = Path(temporary)
        code_file = work / 'k.bin'
        code_file.write_bytes(binary)
        job = dict(key='k', stage='cs', arch='sm50', code=str(code_file), tex={}, img={},
                   attr={}, fout={}, local=[32, 1, 1], shared=0x1000, debug=True)
        job.update(options)
        jobs = work / 'jobs.json'
        jobs.write_text(json.dumps([job]), encoding='utf-8')
        result = subprocess.run([os.environ['DMSH_TEST_XLATE'], str(jobs), temporary], capture_output=True, text=True)
        test.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        output = work / 'k.spv'
        test.assertTrue(output.is_file(), result.stdout + result.stderr)
        if validator := shutil.which('spirv-val'):
            result = subprocess.run([validator, '--target-env', 'vulkan1.2', str(output)], capture_output=True, text=True)
            test.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return output.read_bytes()


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class MaxwellMultiplyFmz(unittest.TestCase):
    def instructions(self, instruction):
        return list(opcodes(translate(self, code(s2r_tid(1), s2r_tid(2), s2r_tid(3), instruction, sts(3, 8), EXIT))))

    def test_fmul_and_ffma_forms(self):
        forms = (
            (fmul_r, (3, 1, 2), 2), (fmul_i, (3, 1, TWO), 1),
            (fmul_c, (3, 1, 3, 4), 2), (fmul32i, (3, 1, TWO), 1),
            (ffma_r, (3, 1, 2, 3), 2), (ffma_i, (3, 1, TWO, 3), 1),
            (ffma_c, (3, 1, 3, 4, 3), 2), (ffma_rc, (3, 1, 2, 3, 4), 2),
            (ffma32i, (3, 1, TWO), 1),
        )
        for form, args, expected in forms:
            with self.subTest(form=form.__name__):
                fmz = self.instructions(form(*args, mode=FMZ))
                ftz = self.instructions(form(*args, mode=FTZ))
                self.assertEqual(fmz.count(180) - ftz.count(180), expected)  # OpFOrdEqual
                self.assertGreater(fmz.count(169), ftz.count(169))  # OpSelect
