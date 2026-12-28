"""uepak.py: shader code archives are decoded one record at a time, with the same offsets, and an archive that is not LZ4 falls back to the Oodle job"""
import io
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'gfx/tools'))
import uepak


def archive(records):
    header = struct.pack('<5I', 2, 0, 0, 0, len(records))
    offset = 0
    entries = bytearray()
    for record in records:
        stored, raw = record[:2]
        frequency = record[2] if len(record) == 3 else 3
        entries.extend(struct.pack('<QIIB', offset, len(stored), len(raw), frequency))
        offset += len(stored)
    return header + entries + struct.pack('<II', 0, 0) + b''.join(record[0] for record in records)


class Decode(unittest.TestCase):
    def test_switch2_tagged_sage_and_ray_hit_group(self):
        import shader_split
        code = bytes(range(128))
        ctl = bytearray(0xd8)
        ctl[:8] = uepak.CTL_NVN2
        ctl[0x56] = 5
        struct.pack_into('<I', ctl, 0x44, len(code))
        sage = b'LSLGSC\0\0' + struct.pack('<I', len(code)) + code + struct.pack('<I', len(ctl)) + ctl
        controls = []
        codes = [b'A' * 16, b'B' * 32]
        for body in codes:
            control = bytearray(0x80)
            control[:8] = uepak.CTL_NVN2
            control[0x56] = 8
            struct.pack_into('<III', control, 0x5c, 8, 0x68, len(body))
            controls.append(bytes(control))
        both = b''.join(controls)
        ray = b'LSLGS1\0\0' + struct.pack('<I', 48) + b''.join(codes) + struct.pack('<I', len(both)) + both
        self.assertEqual(uepak.lslg_rt_records(ray), list(zip(controls, codes)))
        self.assertIsNone(uepak.lslg_rt_records(ray[:-1]))
        found = []
        framed = b''.join(struct.pack('<I', len(record)) + record for record in (ray, sage))
        shader_split.ue_inline_shaders(framed, '/fixture', found)
        collected = shader_split.Shaders()
        with patch.object(shader_split, '_OODLE', object()):
            for label in ('/first', '/second'):
                shader_split.ue_inline_shaders(framed, label, collected)
        self.assertEqual(len(collected), 2)
        self.assertEqual(len(collected.uniq), 1)
        self.assertEqual([row[1:] for row in found], [('cs', bytes(ctl), code)])
        found = shader_split.ue_shaders(archive([(ray, ray, 8), (sage, sage, 5)]), '/archive')
        self.assertEqual([row[1:] for row in found], [('cs', bytes(ctl), code)])
        with self.assertRaisesRegex(SystemExit, 'ray module ranges or frequency'):
            shader_split.ue_shaders(archive([(ray, ray, 6)]), '/archive')

        def inline_table(record, frequency):
            return struct.pack('<I20xII', 1, 1, len(record)) + record + struct.pack('<IB', len(ray), frequency)

        compressed = b'\x8c\x0a' + bytes(8)
        with patch.object(shader_split, 'oodle_supposed', return_value=ray):
            found = []
            shader_split.ue_inline_shaders(inline_table(compressed, 8), '/inline', found)
            self.assertEqual(found, [])
            with self.assertRaisesRegex(SystemExit, 'LSLG ray frequency 6, expected 8'):
                shader_split.ue_inline_shaders(inline_table(compressed, 6), '/inline', found)

        # A table detected by its first Oodle record can also hold stored ray records.
        first = struct.pack('<I', len(compressed)) + compressed + struct.pack('<IB', len(ray), 8)
        second = struct.pack('<I', len(ray)) + ray + struct.pack('<IB', len(ray), 6)
        table = struct.pack('<I40xI', 2, 2) + first + second
        with patch.object(shader_split, 'oodle_supposed', return_value=ray):
            with self.assertRaisesRegex(SystemExit, 'LSLG ray frequency 6, expected 8'):
                shader_split.ue_inline_shaders(table, '/inline', [])

        first = struct.pack('<I', len(compressed)) + compressed + struct.pack('<IB', len(sage), 5)
        stored_sage = struct.pack('<I', len(sage)) + sage + struct.pack('<IB', len(sage), 5)
        table = struct.pack('<I40xI', 2, 2) + first + stored_sage
        with patch.object(shader_split, 'oodle_supposed', return_value=sage):
            found = []
            shader_split.ue_inline_shaders(table, '/inline', found)
            self.assertEqual(len(found), 2)
            with self.assertRaisesRegex(SystemExit, 'a cs shader but has frequency 3'):
                shader_split.ue_inline_shaders(table[:-1] + b'\x03', '/inline', [])

    def test_unscheduled_iostore_files_bypass_loose_shader_scan(self):
        import shader_split
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'sample.utoc').write_bytes(uepak.TOC_MAGIC)
            (root / 'sample_s1.ucas').write_bytes(b'fixtures are never scanned')
            with patch.object(shader_split, 'archive_reader', side_effect=AssertionError('unexpected loose scan')):
                for name in ('sample.utoc', 'sample_s1.ucas'):
                    self.assertEqual(shader_split.scan_file((str(root / name), name)), (name, {}, set(), {}))

    def test_scanner_accepts_lz4_and_game_decoder_records(self):
        import lz4.block
        with patch.dict(os.environ, DM_GAME='01001F5010DFA000'):
            import shader_split
        lz4_raw = b'LSLG' + b'A' * 64
        oodle_raw = b'LSLG' + b'B' * 64
        packed = archive([(lz4.block.compress(lz4_raw, store_size=False), lz4_raw),
                          (b'oodle data', oodle_raw)])
        decode = Mock(return_value=oodle_raw)
        with patch.object(uepak, 'lslg', side_effect=lambda d: ('SP', b'ctl', d)), \
             patch.object(shader_split, 'check', return_value=None):
            records = shader_split.ue_shaders(packed, 'test', decode=decode)
        self.assertEqual(records, [('test#UE0', 'ps', b'ctl', lz4_raw),
                                   ('test#UE1', 'ps', b'ctl', oodle_raw)])
        decode.assert_called_once_with(b'oodle data', len(oodle_raw))

    def test_writes_each_record_before_decoding_the_next(self):
        raws = [b'LSLG-shader-a', b'LSLG-shader-b']
        packed = archive([(b'aa', raws[0]), (b'bbb', raws[1])])
        dest = io.BytesIO()

        def records():
            yield raws[0]
            self.assertTrue(dest.getvalue().endswith(raws[0]))
            yield raws[1]

        uepak.write_decoded_archive(dest, packed, uepak.archive(packed), records())
        self.assertEqual(dest.getvalue(), archive([(r, r) for r in raws]))

    def test_allocation_failure_is_not_an_oodle_request(self):
        try:
            import lz4.block
        except ImportError:
            self.skipTest('no LZ4 module')
        packed = archive([(b'xyz', b'LSLG-shader')])
        meta = uepak.archive(packed)
        with patch.object(lz4.block, 'decompress', side_effect=MemoryError):
            with self.assertRaises(MemoryError):
                uepak.lz4_shaders(packed, meta)
        with patch.object(lz4.block, 'decompress', side_effect=lz4.block.LZ4BlockError):
            self.assertIsNone(uepak.lz4_shaders(packed, meta))


if __name__ == '__main__':
    unittest.main()
