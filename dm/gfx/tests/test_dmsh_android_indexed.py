"""Indexed fragment input locations and interpolation modes in Vulkan SPIR-V."""
import os
import struct
import unittest

from test_dmsh_android_inputs import instructions, physical_vertex_pair, translate


RZ, PT = 255, 7
AMPERE_CTL = 0x000fea0000000000 << 64


def maxwell_pack(words):
    nop = 0x50b0000000070f00
    sched = 0x001f8000fc0007e0
    return b''.join(struct.pack('<4Q', sched, *(tuple(words[i:i + 3]) + (nop, nop))[:3])
                    for i in range(0, len(words), 3))


def maxwell_mov_c(rd, bank, word_offset):
    return 0x4c98000000000000 | (0xf << 39) | (bank << 34) | (word_offset << 20) | (PT << 16) | rd


def maxwell_ipa(rd, imm10, *, ra=RZ, rb=RZ, idx=False, op=0):
    return (0xe000000000000000 | (op << 54) | (int(idx) << 38) | (imm10 << 28)
            | (rb << 20) | (PT << 16) | (ra << 8) | rd)


def maxwell_mufu_rcp(rd, ra):
    return 0x5080000000000000 | (4 << 20) | (PT << 16) | (ra << 8) | rd


def maxwell_fragment(imap_bytes, *, indexed=True):
    """Maxwell pixel shader (0x50 SPH + code):
      R0 = IPA.MUL a[0x80], (1 / FragCoord.w)   (loc0.x, perspective-corrected when loc0 is perspective)
      R1 = IPA.PASS a[0x90]                     (loc1.x)
      R2 = IPA.PASS a[0xa0]                     (loc2.x)
      R3 = IPA.IDX a[R4] (R4 = c[3][0])         (dynamic indexed read when indexed=True, else direct loc0.x)
    """
    header = bytearray(0x50)
    struct.pack_into('<I', header, 0, 2 | (3 << 5) | (5 << 10))
    for loc, val in imap_bytes.items():
        header[0x18 + loc] = val
    struct.pack_into('<I', header, 18 * 4, 0xf)   # OmapTargets: RT0 RGBA
    body = [
        maxwell_ipa(10, 0x7c),                    # R10 = FragCoord.w (1/w)
        maxwell_mufu_rcp(10, 10),                 # R10 = w
        maxwell_ipa(0, 0x80, rb=10, op=1),        # R0 = loc0.x * FragCoord.w * w
        maxwell_ipa(1, 0x90),                     # R1 = loc1.x
        maxwell_ipa(2, 0xa0),                     # R2 = loc2.x
    ]
    if indexed:
        body += [
            maxwell_mov_c(4, 3, 0),               # R4 = c[3][0]
            maxwell_ipa(3, 0, ra=4, idx=True),    # R3 = a[R4] * FragCoord.w
        ]
    else:
        body += [maxwell_ipa(3, 0x80)]
    body += [0xe30000000007000f]                  # EXIT
    return bytes(header) + maxwell_pack(body)


def ampere_inst(op, rd=RZ, ra=RZ, fields=()):
    v = op | (PT << 12) | (rd << 16) | (ra << 24)
    for bit, width, val in fields:
        v |= (val & ((1 << width) - 1)) << bit
    v |= AMPERE_CTL
    return struct.pack('<QQ', v & ((1 << 64) - 1), v >> 64)


def ampere_fragment(imap_bytes, *, indexed=True):
    """Ampere (sm86) pixel shader (0x80 SPH + code):
      R0 = IPA a[0x80] * (1 / IPA a[0x7c])      (loc0.x)
      R1 = IPA a[0x90]                          (loc1.x)
      R2 = IPA a[0xa0]                          (loc2.x)
      R3 = IPA.IDX a[UR4 + 0] (UR4 = c[3][0])   (dynamic indexed read when indexed=True)
    """
    header = bytearray(0x80)
    struct.pack_into('<I', header, 0, 2 | (4 << 5) | (5 << 10))
    for loc, val in imap_bytes.items():
        header[0x18 + loc] = val
    struct.pack_into('<I', header, 18 * 4, 0xf)
    # R10 = IPA a[0x7c] (1/w), R10 = MUFU.RCP R10 (op 0x308, func 4 at 74..78), R0 = FMUL R0, R10 (op 0x220)
    code = [
        ampere_inst(0x326, rd=10, fields=((64, 8, 0x7c >> 2),)),
        ampere_inst(0x308, rd=10, fields=((32, 8, 10), (74, 4, 4))),
        ampere_inst(0x326, rd=0, fields=((64, 8, 0x80 >> 2),)),
        ampere_inst(0x220, rd=0, ra=0, fields=((32, 8, 10), (84, 3, 4))),
        ampere_inst(0x326, rd=1, fields=((64, 8, 0x90 >> 2),)),
        ampere_inst(0x326, rd=2, fields=((64, 8, 0xa0 >> 2),)),
    ]
    if indexed:
        code += [
            # ULDC UR4, c[3][0] (op 0xab9, rd=4, bank=3 at 54..58, offset=0 at 38..53, size=4 at 73..75)
            ampere_inst(0xab9, rd=4, fields=((38, 16, 0), (54, 5, 3), (73, 3, 4))),
            # IPA.IDX R3, a[UR4 + 0] (op 0x526, URa=4 at 24..29)
            ampere_inst(0x526, rd=3, ra=4, fields=((64, 8, 0),)),
        ]
    else:
        code += [ampere_inst(0x326, rd=3, fields=((64, 8, 0x80 >> 2),))]
    code += [ampere_inst(0x94d, fields=((87, 3, PT),))]
    return bytes(header) + b''.join(code)


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class IndexedInputs(unittest.TestCase):
    def shader(self, arch, fragment, indexed):
        code = fragment({0: 0xaa, 1: 0x01, 2: 0xff}, indexed=indexed)
        return list(instructions(translate(self, code, arch=arch, stage='ps', subgroup_size=64,
                                           ssbo_align=64, gs_passthrough=False)))

    def test_indexed_producer_interface(self):
        vertex = list(instructions(translate(self, physical_vertex_pair(), stage='vs', arch='sm86',
                                             subgroup_size=64, ssbo_align=64, gs_passthrough=False)))

        def interface(ops, storage):
            variables = {a[1]: a[0] for op, a in ops if op == 59 and a[2] == storage}
            pointers = {a[0]: a[2] for op, a in ops if op == 32}
            vectors = {a[0]: a[2] for op, a in ops if op == 23}
            return sorted((a[2], vectors.get(pointers[variables[a[0]]]))
                          for op, a in ops if op == 71 and a[1] == 30 and a[0] in variables)

        outputs = interface(vertex, 3)
        self.assertEqual(outputs, [(i, 4) for i in range(16)])
        self.assertEqual(sum(op == 251 for op, _ in vertex), 2)
        for arch, fragment in [('sm50', maxwell_fragment), ('sm86', ampere_fragment)]:
            self.assertEqual(interface(self.shader(arch, fragment, True), 1), outputs)

    def test_interpolation(self):
        for arch, fragment in [('sm50', maxwell_fragment), ('sm86', ampere_fragment)]:
            with self.subTest(arch=arch):
                ops = self.shader(arch, fragment, True)
                inputs = {a[1] for op, a in ops if op == 59 and a[2] == 1}
                locations = {a[2]: a[0] for op, a in ops if op == 71 and a[1] == 30 and a[0] in inputs}
                self.assertEqual(set(locations), set(range(16)))
                modes = {(a[0], a[1]) for op, a in ops if op == 71 and a[1] in (13, 14)}
                self.assertIn((locations[1], 14), modes)  # Flat
                self.assertIn((locations[2], 13), modes)  # NoPerspective
                self.assertFalse(any(var == locations[0] for var, mode in modes))
                self.assertIn(251, dict(ops))  # OpSwitch

    def test_direct(self):
        for arch, fragment in [('sm50', maxwell_fragment), ('sm86', ampere_fragment)]:
            with self.subTest(arch=arch):
                self.assertNotIn(251, dict(self.shader(arch, fragment, False)))
