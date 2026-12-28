"""Synthetic Unity NVN2 programs cover the extended stage table and shader pairing."""
import struct
import unittest

import test_unity_pairs as unity_pairs

key, shader_object, split = unity_pairs.key, unity_pairs.shader_object, unity_pairs.split


def shader(stage):
    ctl, code = bytearray(0x80), bytearray(0x80)
    ctl[:8] = split.CTL_MAGIC + b'\xc9\0\0\0'
    struct.pack_into('<I', ctl, 0x44, len(code))
    if stage == 'cs':
        ctl[0x56] = 5
    else:
        struct.pack_into('<I', code, 0, (split.STAGES.index(stage) + 1) << 10 | 1)
    return stage, bytes(ctl), bytes(code)


def program(*slots, padding=0):
    header = [0] * 9 + [-1] * 9 + [0] * 19
    payload = bytearray(padding)
    for slot, (_, ctl, code) in slots:
        header[9 + slot] = len(payload)
        header[18 + slot] = len(ctl)
        header[27 + slot] = len(code)
        payload.extend(ctl + code)
    return struct.pack('<37i', *header) + payload


class UnityNvn2Tests(unittest.TestCase):
    def test_graphics_pair_uses_native_stages_across_extended_slots(self):
        vertex, pixel = shader('vs'), shader('ps')
        blob = program((2, pixel), (8, vertex))
        pairs, found = unity_pairs.UnityPassPairsTests().read(shader_object(), [(27, 0, blob)])
        self.assertEqual(pairs | split.var_pairs(found), {(key(vertex), key(pixel))})
        self.assertEqual([entry[1] for entry in found], ['ps', 'vs'])

    def test_compute_reads_ninth_slot(self):
        compute = shader('cs')
        self.assertEqual(split.unity_program(program((8, compute)), 'fixture', nvn2=True), [compute])

    def test_detects_nvn2_compute_after_padding(self):
        compute = shader('cs')
        blob = program((8, compute), padding=16)
        self.assertTrue(split.unity_has_nvn2_header(blob))
        self.assertEqual(split.unity_program(blob, 'fixture', 'cs', nvn2=True), [compute])
        self.assertFalse(split.unity_has_nvn2_header(bytes(0x100)))

    def test_rejects_truncated_stage_block(self):
        with self.assertRaisesRegex(SystemExit, 'stage 8 block out of bounds'):
            split.unity_program(program((8, shader('cs')))[:-1], 'fixture', nvn2=True)
