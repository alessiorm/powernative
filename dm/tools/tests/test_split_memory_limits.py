"""Synthetic zstd and LZ4 streams exercise size prefixes and split expansion limits."""
import contextlib
import io
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

PACKER = Path(__file__).resolve().parents[2] / "gfx/tools"
sys.path.insert(0, str(PACKER))
GAME = '0100BA0003EEA000'   # shader_split loads a profile at import; any game's will do
_had = os.environ.get('DM_GAME'); os.environ['DM_GAME'] = GAME
import shader_split as ss  # noqa: E402
if _had is None: del os.environ['DM_GAME']
else: os.environ['DM_GAME'] = _had

MiB = 1 << 20


def zeros_frame(n, size_flag=True):
    """One zstd frame of n zero bytes, made a MiB at a time (never held whole); size_flag False leaves the decoded size out of the header"""
    z = ss.zstd_mod()
    c = z.ZstdCompressor(options={z.CompressionParameter.content_size_flag: int(size_flag)})
    out = [c.compress(bytes(MiB)) for _ in range(n // MiB)]
    return b''.join(out) + c.compress(bytes(n % MiB)) + c.flush()


def lz4_zeros_frame(n):
    import lz4.frame
    c = lz4.frame.LZ4FrameCompressor(); out = [c.begin()]
    out += [c.compress(bytes(MiB)) for _ in range(n // MiB)]
    return b''.join(out) + c.flush()


# a child Python: decodes one file through shader_split with a 1 MiB GZIP_FLOOR, prints the result's length (or the red line) and how far its peak RSS grew
CHILD = r'''
import resource, sys
sys.path.insert(0, sys.argv[1]); import shader_split as ss
ss.GZIP_FLOOR = 1 << 20
kind, path = sys.argv[2], sys.argv[3]
d = open(path, 'rb').read()
before = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
try:
    r = ss.unzs(path) if kind == 'unzs' else ss.unsized(d, '/bomb.cmp')
    res = f'len {len(r)} same {r is d}'
except SystemExit as e: res = str(e.code)
after = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
print('RESULT', res)
print('GROWTH', (after - before) // (1048576 if sys.platform == 'darwin' else 1024))
'''


def child(kind, data):
    with tempfile.TemporaryDirectory() as t:
        p = Path(t) / 'bomb'; p.write_bytes(data)
        r = subprocess.run([sys.executable, '-c', CHILD, str(PACKER), kind, str(p)], capture_output=True, text=True, env=dict(os.environ, DM_GAME=GAME))
    lines = dict(line.split(' ', 1) for line in r.stdout.splitlines() if line.startswith(('RESULT', 'GROWTH')))
    return lines.get('RESULT', r.stdout + r.stderr), int(lines.get('GROWTH', 1 << 30)), r.stdout


class Bombs(unittest.TestCase):
    BOMB = 256 * MiB

    def test_zstd_bomb_refused_by_unzs(self):
        data = zeros_frame(self.BOMB); self.assertLess(len(data), 64 << 10)
        res, growth, _ = child('unzs', data)
        self.assertLess(growth, 64, 'peak RSS grew by MiB')
        self.assertIn('/bomb: zstd stream expands beyond its 0x100000 byte budget', res)

    def test_zstd_bomb_refused_by_unsized(self):
        data = struct.pack('<I', 1000) + zeros_frame(self.BOMB, size_flag=False)
        res, growth, out = child('unsized', data)
        self.assertLess(growth, 64, 'peak RSS grew by MiB')
        self.assertEqual(res, 'len %d same True' % len(data))
        self.assertIn('the size prefix says 1000 bytes, the frame holds more', out)

    def test_lz4_bomb_refused_by_unsized(self):
        data = struct.pack('<I', 1000) + lz4_zeros_frame(self.BOMB)
        self.assertIsNone(ss.frame_size(data[4:]))
        res, growth, out = child('unsized', data)
        self.assertLess(growth, 64, 'peak RSS grew by MiB')
        self.assertEqual(res, 'len %d same True' % len(data))
        self.assertIn('the size prefix says 1000 bytes, the frame holds more', out)

class LegalStreams(unittest.TestCase):
    def unzs(self, data):
        with tempfile.TemporaryDirectory() as t:
            p = Path(t) / 'f.zs'; p.write_bytes(data)
            return ss.unzs(str(p))

    def test_multi_frame_and_skippable_frames(self):
        z = ss.zstd_mod(); skip = struct.pack('<II', 0x184D2A50, 5) + b'hello'
        data = skip + z.compress(b'BNSH' * 1000) + skip + z.compress(bytes(range(256)) * 300) + z.compress(b'')
        self.assertEqual(self.unzs(data), z.decompress(data))
        self.assertEqual(self.unzs(data), b'BNSH' * 1000 + bytes(range(256)) * 300)

    def test_many_frames_across_input_slices(self):
        # zstd_bounded feeds the decoder ZSTD_STEP bytes at a time and starts each frame where the last one ended: 64 frames, with slices that end inside frames
        z = ss.zstd_mod(); bodies = [bytes([i]) * (i * 997 + 1) + bytes(range(256)) * (i % 5) for i in range(64)]
        data = b''.join(z.compress(b, level=i % 4 + 1) for i, b in enumerate(bodies))
        for step in (ss.ZSTD_STEP, 1, 7, 1000, len(data) - 1, len(data)):
            with self.subTest(step=step), mock.patch.object(ss, 'ZSTD_STEP', step):
                self.assertEqual(self.unzs(data), b''.join(bodies))
                with self.assertRaises(z.ZstdError): self.unzs(data[:-1])
                self.assertEqual(ss.zstd_bounded(data, len(b''.join(bodies)) - 1, None), b''.join(bodies))   # one byte over: limit + 1 bytes back

    def test_exact_budget_and_one_byte_more(self):
        with mock.patch.object(ss, 'GZIP_FLOOR', MiB):
            self.assertEqual(self.unzs(zeros_frame(MiB)), bytes(MiB))
            with self.assertRaises(SystemExit) as e: self.unzs(zeros_frame(MiB - 10) + zeros_frame(11))
            self.assertIn('expands beyond its 0x100000 byte budget', str(e.exception.code))

    def test_truncated_frame_raises(self):
        z = ss.zstd_mod(); data = z.compress(bytes(range(256)) * 300)
        with self.assertRaises(z.ZstdError): self.unzs(data[:-5])
        with self.assertRaises(z.ZstdError): self.unzs(data + data[:-5])

    def test_dictionary_frames(self):
        z = ss.zstd_mod()
        samples = [b'shader %d: BNSH program %d with uniforms %s' % (i, i * 7, b'x' * (i % 13)) for i in range(2000)]
        zd = z.train_dict(samples, 4096); body = b''.join(samples[:50])
        data = z.compress(body, zstd_dict=zd) + z.compress(body[::-1], zstd_dict=zd)
        self.assertEqual(ss.zs_dict_id(data), zd.dict_id)
        with mock.patch.object(ss, 'ZDICTS', {zd.dict_id: zd.dict_content}), mock.patch.object(ss, '_ZD', {}):
            self.assertEqual(self.unzs(data), body + body[::-1])
            sized = struct.pack('<I', len(body)) + z.compress(body, zstd_dict=zd)
            with contextlib.redirect_stdout(io.StringIO()) as log: self.assertEqual(ss.unsized(sized, '/d.cmp'), body)
            self.assertEqual(log.getvalue(), '')

    def test_spool_and_cli_limit(self):
        data = zeros_frame(MiB + 1)
        with tempfile.TemporaryDirectory() as t, mock.patch.object(ss, 'GZIP_FLOOR', MiB):
            p = Path(t) / 'stream.zs'
            p.write_bytes(data)
            with self.assertRaisesRegex(SystemExit, 'byte budget'):
                with ss.scan_input(str(p), p.name, data[:16]):
                    self.fail('oversized input reached the scanner')
            if ss._ZSTD_CMD:
                with self.assertRaisesRegex(SystemExit, 'byte budget'):
                    ss.cli_zstd(io.BytesIO(data), io.BytesIO(), p, MiB)
