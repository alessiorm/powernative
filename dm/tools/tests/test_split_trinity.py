"""Trinity planning and split work on a seekable entry without materializing it."""
import io
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'gfx/tools'))
with mock.patch.dict(os.environ, {'DM_GAME': '0100F43008C44000'}):
    import shader_split as ss
import romfs


class SeekableEntry(io.BytesIO):
    def read(self, size=-1):
        if size < 0:
            raise AssertionError('the archive must be read by range')
        return super().read(size)


class Trinity(unittest.TestCase):
    def test_planner_and_split_use_the_archive_stream(self):
        archive = bytearray(320)
        archive[:8] = ss.ONEPACK
        struct.pack_into('<QI', archive, 8, 16, 24)
        struct.pack_into('<4H', archive, 24, 8, 8, 0, 4)
        struct.pack_into('<iI', archive, 40, 16, 20)
        struct.pack_into('<IQ', archive, 64, 1, 128)
        struct.pack_into('<I', archive, 128, 32)
        struct.pack_into('<4H', archive, 144, 8, 12, 4, 8)
        struct.pack_into('<iII', archive, 160, 16, 28, 40)
        struct.pack_into('<IQ', archive, 192, 1, 0x1234)
        struct.pack_into('<II', archive, 208, 1, 44)
        struct.pack_into('<7H', archive, 240, 14, 20, 0, 4, 0, 8, 16)
        struct.pack_into('<ib3xQI', archive, 256, 16, 3, 5, 28)
        struct.pack_into('<I3s', archive, 300, 3, b'zip')

        index = bytearray(208)
        struct.pack_into('<I', index, 0, 32)
        struct.pack_into('<6H', index, 16, 12, 20, 4, 8, 12, 16)
        struct.pack_into('<i4I', index, 32, 16, 28, 40, 52, 64)
        struct.pack_into('<IQ', index, 64, 1, 0x1234)
        struct.pack_into('<II', index, 80, 1, 76)
        struct.pack_into('<II', index, 96, 1, 76)
        struct.pack_into('<II', index, 112, 1, 76)
        struct.pack_into('<I4s', index, 160, 4, b'pack')
        struct.pack_into('<HH', index, 168, 4, 4)
        struct.pack_into('<i', index, 176, 8)
        struct.pack_into('<HHH', index, 184, 6, 12, 4)
        struct.pack_into('<iQ', index, 192, 8, len(archive))

        path, rel = 'data.trpfs', 'arc/data.trpfs'
        def open_entry(name, mode):
            return SeekableEntry(archive) if name == path else io.BytesIO(index)

        with mock.patch.object(ss, 'open', side_effect=open_entry), mock.patch.object(romfs, 'open', side_effect=open_entry), mock.patch.object(ss.os.path, 'exists', return_value=True):
            jobs, taken = ss.trpfs_jobs([(path, rel)])
            self.assertEqual(taken, {path, 'data.trpfd'})
            self.assertEqual(jobs, [(path, rel, ((128, 'pack'),))])
            # A different version's pack is absent. The unlisted 'pack' need not be decoded.
            with mock.patch.object(ss, 'version_sources', return_value={rel + '#removed.trpak#1234': True}) as sources:
                filtered, _ = ss.trpfs_jobs([(path, rel)], targeted=True, version='v2')
                sources.assert_called_once_with('v2')
                self.assertEqual(filtered, [])
            with mock.patch.object(ss, 'version_sources', return_value={rel + '#pack#1234': True, rel + '#removed': True}):
                self.assertEqual(ss.trpfs_jobs([(path, rel)], targeted=True, version='v2')[0], jobs)
            out = []
            with mock.patch.object(ss, 'oodle', return_value=b'shade') as decode, mock.patch.object(ss, 'scan_blob') as scan:
                ss.trinity_shaders(*jobs[0], out)
            decode.assert_called_once_with(b'zip', 5)
            scan.assert_called_once_with(b'shade', '/arc/data.trpfs#pack#0000000000001234', out)

    def test_a_pack_is_named_by_its_name_hash_without_reading_it(self):
        self.assertEqual(ss.trinity_hash(b''), 0xcbf29ce484222645)
        archive = bytearray(b'\xff' * 320)   # the first pack's own bytes are not a table: a read there fails
        archive[:128] = ss.ONEPACK + bytes(120)
        struct.pack_into('<QI', archive, 8, 16, 24)
        struct.pack_into('<4H', archive, 24, 8, 12, 4, 8)
        struct.pack_into('<iII', archive, 40, 16, 20, 48)
        struct.pack_into('<IQQ', archive, 64, 2, ss.trinity_hash(b'known'), 0x77)   # the second's hash is of no name: its first file's hash names it
        struct.pack_into('<IQQ', archive, 96, 2, 128, 200)
        struct.pack_into('<I', archive, 200, 32)
        struct.pack_into('<4H', archive, 216, 8, 12, 4, 8)
        struct.pack_into('<iI', archive, 232, 16, 28)
        struct.pack_into('<IQ', archive, 264, 1, 0x1234)
        index = bytearray(224)
        struct.pack_into('<I', index, 0, 32)
        struct.pack_into('<6H', index, 16, 12, 20, 4, 8, 12, 16)
        struct.pack_into('<i4I', index, 32, 16, 28, 40, 52, 64)
        struct.pack_into('<IQ', index, 64, 1, 0x1234)
        struct.pack_into('<III', index, 80, 2, 76, 120)
        struct.pack_into('<II', index, 96, 1, 76)
        struct.pack_into('<III', index, 112, 2, 76, 72)
        struct.pack_into('<I4s', index, 160, 4, b'pack')
        struct.pack_into('<HH', index, 168, 4, 4)
        struct.pack_into('<i', index, 176, 8)
        struct.pack_into('<HHH', index, 184, 6, 12, 4)
        struct.pack_into('<iQ', index, 192, 8, 100)
        struct.pack_into('<I5s', index, 208, 5, b'known')
        path, rel = 'data.trpfs', 'arc/data.trpfs'
        def open_entry(name, mode): return SeekableEntry(archive) if name == path else io.BytesIO(index)
        with mock.patch.object(ss, 'open', side_effect=open_entry), mock.patch.object(romfs, 'open', side_effect=open_entry), mock.patch.object(ss.os.path, 'exists', return_value=True):
            jobs, _ = ss.trpfs_jobs([(path, rel)])
        self.assertEqual([pack for _, _, packs in jobs for pack in packs], [(128, 'known'), (200, 'pack')])

    def test_read_checks_the_extent_before_reading(self):
        with SeekableEntry(ss.ONEPACK) as entry:
            reader = romfs.ArchiveReader(entry)
            with mock.patch.object(entry, 'read', side_effect=AssertionError('out-of-range read')):
                with self.assertRaisesRegex(struct.error, 'exceeds the file'):
                    reader.read(4, 2**32 - 1)

    def test_single_frame_entry_keeps_one_spool_across_batches(self):
        with tempfile.TemporaryFile() as backing:
            backing.write(ss.ONEPACK)
            backing.flush()
            with mock.patch.object(romfs, 'sequential_archive', return_value=True), mock.patch.object(romfs, 'open', return_value=backing) as opener:
                with romfs.archive_reads():
                    for offset, size, expected in ((0, 8, ss.ONEPACK), (1, 3, b'NEP')):
                        with romfs.archive_reader('entry') as reader:
                            self.assertEqual(reader.read(offset, size), expected)
                        self.assertFalse(backing.closed)
                    opener.assert_called_once_with('entry', 'rb')
                self.assertTrue(backing.closed)

    def test_linkdata_batches_never_stage_a_noncontiguous_nx_entry(self):
        import nx
        from test_nx import nx_dump, write_nx
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            dump = root / 'Game'
            nx_dump(dump)
            romfs_path = dump / 'base/romfs'
            (romfs_path / 'DATA1.bin').write_bytes(b'Z' * (3 * 65536) + b'end')
            (romfs_path / 'DATA0.bin').write_bytes(struct.pack('<8Q', 0, 4, 4, 0, 65536, 4, 4, 0))
            archive = write_nx(dump, root / 'test.nx', '--codec', 'raw', '--chunk-log2', '16')
            path = f'{archive}:base/romfs/DATA1.bin'
            with romfs.open(path, 'rb', buffering=0) as f:
                self.assertIsNone(f.contiguous())
            out = []
            with mock.patch.object(nx._Stream, 'fileno', side_effect=AssertionError('staged the archive')), mock.patch.object(ss, 'kt_shaders') as parse:
                for i in range(2):
                    ss.linkdata_shaders(path, 'DATA1.bin', (i, i + 1), out)
            self.assertEqual(parse.call_args_list, [mock.call(b'ZZZZ', '/DATA1.bin#0', out), mock.call(b'ZZZZ', '/DATA1.bin#1', out)])


if __name__ == '__main__':
    unittest.main()
