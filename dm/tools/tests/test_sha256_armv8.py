"""The phone packer's SHA-256 block function (android/ondevice/sha256_armv8.c, linked into CPython's _sha2 module by android/ondevice/build.sh): the CPU's instructions and the
plain C for a CPU without them give hashlib's digests."""
import ctypes
import hashlib
import os
import platform
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

SRC = Path(__file__).resolve().parents[3] / 'android/ondevice/sha256_armv8.c'
START = (0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19)
CC = os.environ.get('CC') or shutil.which('clang')


@unittest.skipUnless(CC and platform.machine() in ('arm64', 'aarch64'), 'needs clang on an ARM64 machine')
class Sha256(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(); cls.addClassCleanup(cls.tmp.cleanup)
        d = Path(cls.tmp.name); (d / 'python_hacl_namespaces.h').write_text('')   # CPython's header only renames the function
        subprocess.run([CC, '-shared', '-fPIC', '-O3', '-Wall', '-Werror', '-DSHA256_TEST', f'-I{d}', '-o', str(d / 'sha.so'), str(SRC)], check=True)
        lib = ctypes.CDLL(str(d / 'sha.so'))
        cls.cpu = staticmethod(lambda n, b, st: lib.Hacl_Hash_SHA2_sha256_update_nblocks(ctypes.c_uint32(n * 64), b, st))
        cls.plain = staticmethod(lambda n, b, st: lib.sha256_blocks_c(ctypes.c_uint32(n), b, st))

    def digest(self, blocks, data, cut):
        """SHA-256 of data, its whole blocks given in two calls"""
        end = data + b'\x80' + bytes(-(len(data) + 9) % 64) + struct.pack('>Q', 8 * len(data)); n = len(end) // 64; k = min(cut, n)
        st = (ctypes.c_uint32 * 8)(*START)
        blocks(k, end[:64 * k], st); blocks(n - k, end[64 * k:], st)
        return struct.pack('>8I', *st)

    def test_both_block_functions_give_hashlibs_digest(self):
        raw = os.urandom(70_000)
        for n in (0, 1, 55, 56, 63, 64, 65, 119, 120, 127, 128, 1000, 4096, 65_537, 70_000):
            for cut in (0, 1, 2, 500):
                want = hashlib.sha256(raw[:n]).digest()
                self.assertEqual(self.digest(self.cpu, raw[:n], cut), want, (n, cut))
                self.assertEqual(self.digest(self.plain, raw[:n], cut), want, (n, cut))

    def test_an_unaligned_input(self):
        raw = os.urandom(6401); buf = ctypes.create_string_buffer(raw)
        for off in (1, 3, 7):
            st, ref = (ctypes.c_uint32 * 8)(*START), (ctypes.c_uint32 * 8)(*START)
            self.cpu(90, ctypes.byref(buf, off), st); self.plain(90, raw[off:], ref)
            self.assertEqual(list(st), list(ref))


if __name__ == '__main__': unittest.main()
