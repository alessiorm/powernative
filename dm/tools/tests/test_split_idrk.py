"""IDRK containers (Koei Tecmo): the windowed, threaded chunk reader gives what a plain loop over the chunks gives, on whole and damaged entries."""

import contextlib
import io
import random
import struct
import tempfile
import unittest
import zlib
from pathlib import Path
from unittest import mock

from dm.tools.tests.test_split_gzip import fz, ss
from romfs import ArchiveReader


def plain(d, a, b, new, undo):
    """The format, one chunk at a time"""
    out = []
    while a + 4 <= b:
        cs = struct.unpack_from('<H' if new else '<I', d, a)[0]
        a += 10 if new else 4
        if not cs: break
        out.append(undo(d[a:a + cs]))
        a += cs
    return b''.join(out)


def entry(rng, new, pack, chunks):
    out, body = bytearray(), []
    for _ in range(chunks):
        raw = rng.randbytes(rng.randint(1, 60)) * rng.randint(1, 200)
        raw = raw[:0x4000]
        stream = pack(raw)
        out += (struct.pack('<H', len(stream)) + bytes(8) if new else struct.pack('<I', len(stream))) + stream
        body.append(raw)
    return bytes(out), b''.join(body)


class IdrkChunks(unittest.TestCase):
    FORMS = [(0x100000, False), (0x400000, True), (0x500000, True)]

    def codecs(self, flags):
        if flags != 0x500000: return zlib.compress, zlib.decompress
        try: import lz4.block
        except ImportError: self.skipTest('no lz4')
        return (lambda r: lz4.block.compress(r, store_size=False)), (lambda c: lz4.block.decompress(c, uncompressed_size=0x4000))

    def test_every_window_gives_the_plain_loops_bytes(self):
        rng = random.Random(7)
        for flags, new in self.FORMS:
            with self.subTest(flags=hex(flags)):
                pack, undo = self.codecs(flags)
                for ended in (True, False):
                    data, body = entry(rng, new, pack, 40)
                    lead, tail = rng.randbytes(33), rng.randbytes(500)
                    d = lead + data + (bytes(4) if ended else b'') + tail
                    a, b = len(lead), len(lead) + len(data) + (4 if ended else 0)
                    self.assertEqual(plain(d, a, b, new, undo), body)
                    for window in (1, 5, 64, 999, 1 << 20):
                        for source in (d, ArchiveReader(io.BytesIO(d))):
                            with mock.patch.object(ss, 'INFLATE_WINDOW', window):
                                self.assertEqual(ss.idrk_data(source, a, b, flags), body)
                                sink = io.BytesIO()
                                self.assertIsNone(ss.idrk_data(source, a, b, flags, sink=sink))
                                self.assertEqual(sink.getvalue(), body)
                    self.assertEqual(ss.idrk_data(ArchiveReader(io.BytesIO(d)), a, b, flags, 4), body[:4])

    def test_a_large_entry_goes_through_the_threads_in_order(self):
        rng = random.Random(8)
        body = [rng.randbytes(0x4000) for _ in range(150)]
        data = b''.join(struct.pack('<I', len(z)) + z for z in map(zlib.compress, body))
        self.assertGreater(len(data), 1 << 20)
        with mock.patch.object(ss, 'INFLATE_J', 4), mock.patch.object(ss, 'INFLATE_WINDOW', 700_000):
            self.assertEqual(ss.idrk_data(ArchiveReader(io.BytesIO(data)), 0, len(data), 0x100000), b''.join(body))
            broken = bytearray(data); broken[len(data) // 2:len(data) // 2 + 64] = bytes(64)
            with self.assertRaises((zlib.error, struct.error)):
                ss.idrk_data(ArchiveReader(io.BytesIO(bytes(broken))), 0, len(data), 0x100000)

    def test_compressible_chunks_are_spooled_in_bounded_writes(self):
        raw = bytes(0x4000)
        z = zlib.compress(raw)
        chunk = struct.pack('<I', len(z)) + z
        for workers in (1, 4):
            writes = []
            class Sink:
                def write(self, data): writes.append(len(data))
            # Force the threaded path with a stored window containing many small chunks.
            data = chunk * 256 + bytes(1 << 20)
            with mock.patch.object(ss, 'INFLATE_J', workers):
                ss.idrk_data(data, 0, len(data), 0x100000, sink=Sink())
            self.assertEqual(sum(writes), len(raw) * 256)
            self.assertLessEqual(max(writes), 512 << 10)

    def test_chunk_cannot_read_the_next_entry_or_exceed_the_format_limit(self):
        for size in (0x4000, 0x4001):
            z = zlib.compress(bytes(size))
            data = struct.pack('<I', len(z)) + z
            with self.assertRaises(zlib.error):
                ss.idrk_data(data, 0, len(data) - int(size == 0x4000), 0x100000)

    def test_a_cut_entry_is_an_error(self):
        data, _ = entry(random.Random(9), False, zlib.compress, 5)
        cut = ArchiveReader(io.BytesIO(data[:-3]))
        with self.assertRaises(zlib.error): ss.idrk_data(cut, 0, len(data), 0x100000)

    def test_stored_and_empty(self):
        d = b'xx0123456789'
        self.assertEqual(ss.idrk_data(d, 2, 12, 0), b'0123456789')
        self.assertEqual(ss.idrk_data(d, 2, 12, 0, 4), b'0123')
        self.assertEqual(ss.idrk_data(bytes(4), 0, 4, 0x100000), b'')
        self.assertEqual(ss.idrk_data(bytes(4), 0, 4, 0x100000, 4), b'')


class IdrkRanges(unittest.TestCase):
    """A large file cut into ranges of entries (idrk_jobs) gives the whole file's shaders, sources and order"""
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp()); self.addCleanup(lambda: __import__('shutil').rmtree(self.tmp))
        rng = random.Random(4); out = bytearray(b'PDRK0000' + struct.pack('<Q', 0x10)); self.at = []
        for i in range(23):
            code = struct.pack('<I', i // 2)   # every shader twice: the first copy's place counts
            shader = fz.glslc([(ctl, area[:-4] + code) for ctl, area in (fz.VS, fz.PS)]) if i % 3 else None
            data = b'_S2G3000' + bytes(8) + shader if shader else b'_OTHER__' + rng.randbytes(300)
            stored = struct.pack('<I', len(z := zlib.compress(data))) + z + bytes(4)
            out += bytes(rng.choice((0, 16, 4096)))
            self.at.append(len(out))
            out += b'IDRK0000' + struct.pack('<QQQIIII', 0x38 + len(stored), len(stored), len(data), 0, i, 0x7bcd279f, 0x100000) + bytes(8) + stored
        self.file = self.tmp / 'x.fdata'; self.file.write_bytes(out)
        self.other = self.tmp / 'a.bin'; self.other.write_bytes(b'other')
        self.files = [(str(self.other), 'a.bin'), (str(self.file), 'x.fdata'), (str(self.other), 'z.bin')]

    def jobs(self, part):
        with mock.patch.object(ss, 'IDRK_PART', part): return ss.idrk_jobs(self.files)

    def test_ranges_give_the_whole_files_result(self):
        whole = ss.scan_file(self.files[1])
        self.assertGreater(len(whole[1]), 10)
        for part in (1, 700, 3000):
            jobs = self.jobs(part)
            self.assertEqual((jobs[0], jobs[-1]), (self.files[0], self.files[2]))   # the ranges stand where the file stood
            ranges = [j[2] for j in jobs[1:-1]]
            self.assertGreater(len(ranges), 2)
            self.assertEqual((ranges[0][1], ranges[-1][2]), (0, self.file.stat().st_size))
            self.assertEqual([r[2] for r in ranges[:-1]], [r[1] for r in ranges[1:]])
            results = [ss.scan_file(j) for j in jobs[1:-1]]
            keys, pairs, _ = ss.merge_results(results)
            want, want_pairs, _ = ss.merge_results([whole])
            self.assertEqual((list(keys.items()), pairs), (list(want.items()), want_pairs))
        with mock.patch.object(ss, 'IDRK_PART', 700), contextlib.redirect_stdout(io.StringIO()):   # through the pool: a range is a batch of its own
            jobs = ss.idrk_jobs(self.files); ex = ss.InProcess(lambda: None, ())
            with mock.patch.object(ss, 'scan_batch', wraps=ss.scan_batch) as batches: got = ss.pooled(ex, jobs, len(jobs), chunk=16)
            self.assertEqual([len(c.args[0]) for c in batches.call_args_list], [1] * len(jobs))
            self.assertEqual(got[1:-1], [ss.scan_file(j) for j in jobs[1:-1]])

    def test_read_error_discards_partial_ranges_and_keeps_other_files(self):
        read = ArchiveReader.read
        for error in (OSError, ss.nup.Error):
            def fail_late(reader, offset, size):
                if offset >= self.at[9]: raise error('archive read failed')
                return read(reader, offset, size)
            with self.subTest(error=error), mock.patch.object(ArchiveReader, 'read', fail_late):
                self.assertEqual(self.jobs(700), self.files)
                with contextlib.redirect_stdout(io.StringIO()):
                    results = ss.scan_batch(self.files)
                self.assertEqual(results[1][3][0], 'unreadable')
                self.assertIn('archive read failed', results[1][3][1])
                self.assertEqual(results[2][3], {})

    def test_file_missing_at_planning_stays_a_scan_job(self):
        self.file.unlink()
        self.assertEqual(self.jobs(700), self.files)

    def test_small_other_and_damaged_files_stay_whole(self):
        self.assertEqual(self.jobs(1 << 20), self.files)
        self.other.write_bytes(bytes(5000)); self.assertEqual(self.jobs(1)[0], self.files[0])
        raw = bytearray(self.file.read_bytes()); struct.pack_into('<Q', raw, self.at[9] + 8, 1); self.file.write_bytes(raw)
        self.assertEqual(self.jobs(700), self.files)
        with contextlib.redirect_stdout(io.StringIO()): self.assertEqual(ss.scan_file(self.files[1])[3][0], 'unreadable')


class RecordProblem(unittest.TestCase):
    def test_as_the_built_record_reads(self):
        magic, sep = ss.CTL_MAGIC, b'BTCDBTCD'
        ctl = magic + bytes(100)
        for code in (b'code' * 40, b'co' + magic + b'de', b'co' + sep, sep[4:] + b'x', magic[1:] + b'y', b''):
            for c in (ctl, ctl + sep, ctl + magic, b'none' + bytes(40)):
                rec = ss.package_record(c, code)
                want = 'magic' if rec.find(magic) != 0x38 + len(code) else 'separator' if rec.count(sep) != 1 else None
                got = ss.record_problem(c, code)
                self.assertEqual(want, got and ('magic' if 'magic' in got else 'separator'))


class ArchiveFind(unittest.TestCase):
    def test_finds_what_bytes_find_does_across_steps(self):
        rng = random.Random(3)
        data = bytearray(3 << 20)
        for at in (0, 4094, 4096, 12287, 70000, (1 << 20) - 3, (2 << 20) + 5, len(data) - 8): data[at:at + 8] = b'IDRK0000'
        data = bytes(data); d = ArchiveReader(io.BytesIO(data))
        for start in [0, 1, 4090, 4095, 4097, 12288, len(data) - 8, len(data) - 7] + [rng.randrange(len(data)) for _ in range(30)]:
            for end in (None, start + 4100, len(data) - 1):
                self.assertEqual(d.find(b'IDRK0000', start, end), data.find(b'IDRK0000', start, end), (start, end))


if __name__ == '__main__': unittest.main()
