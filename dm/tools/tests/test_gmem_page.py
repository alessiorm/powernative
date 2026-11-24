"""dm/gfx/vk_android/vka_gmem.h's page map (DM_SPV_GMPAGE, port of droidnative 6bbfcc20 gmem_table.h): built for the PC with the NDK's clang as a DLL / shared object
and driven through ctypes, as dm/host/tests/t_android_gmem.c does on the device. Pieces smaller than a 2 MiB chunk and not page-aligned get page words; through the page map
every address finds the entry the 13-step search finds, partial pages and gaps included, and most addresses are answered by the map. Skipped without the NDK."""
import ctypes
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from spv_ndk import NDK, HOST, REPO   # noqa: E402

ENTRIES, ENTRY, HINT_SHIFT, INDEX_BITS, PAGE_SHIFT, PAGE_BITS = 8192, 32, 21, 13, 12, 18
TAB = ENTRIES * ENTRY
PAGED = TAB + (4 << PAGE_BITS)
SRC = r'''#include <stddef.h>
#include <stdint.h>
void *memset(void *d, int c, size_t n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, size_t n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }
#include "vka_gmem.h"
EXPORT void hints(uint8_t *t, const uint64_t *lo, const uint64_t *hi, int k) { vka_gmem_hints(t, lo, hi, k); }
EXPORT int pages(uint8_t *t, int e, int *lost) { return vka_gmem_pages(t, e, lost); }
EXPORT uint32_t find(const uint8_t *t, uint64_t a, int paged) { uint32_t last = 0; return vka_gmem_find(t, a, &last, paged); }
'''


@unittest.skipIf(NDK is None, 'no Android NDK')
class GmemPage(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        assert NDK is not None
        cls.tmp = Path(tempfile.mkdtemp()); b = NDK / 'toolchains/llvm/prebuilt' / HOST / 'bin'
        src = cls.tmp / 't.c'
        export = '__declspec(dllexport)' if os.name == 'nt' else '__attribute__((visibility("default")))'
        src.write_text(SRC.replace('EXPORT', export))
        (cls.tmp / 'string.h').write_text('#include <stddef.h>\nvoid *memset(void *, int, size_t);\nvoid *memcpy(void *, const void *, size_t);\n')   # (no C library)
        inc = ['-I', cls.tmp, '-I', REPO / 'dm/gfx/vk_android', '-I', REPO / 'dm/gfx/nvn']
        if os.name == 'nt':
            subprocess.run([b / 'clang.exe', '--target=x86_64-pc-windows-msvc', '-ffreestanding', '-fno-builtin', '-nostdlib', '-O1', '-Wall', '-Werror', *inc, '-c', src,
                            '-o', cls.tmp / 't.obj'], check=True)
            subprocess.run([b / 'ld.lld.exe', '-flavor', 'link', '-dll', '-noentry', f'-out:{cls.tmp / "t.dll"}', str(cls.tmp / 't.obj')], check=True)
            cls.lib = ctypes.CDLL(str(cls.tmp / 't.dll'))
        else:
            subprocess.run([b / 'clang', '-shared', '-fPIC', '-O1', '-Wall', '-Werror', *inc, src, '-o', cls.tmp / 't.so'], check=True)
            cls.lib = ctypes.CDLL(str(cls.tmp / 't.so'))
        cls.lib.find.restype = ctypes.c_uint32; cls.lib.find.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.c_int]
        cls.lib.pages.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.POINTER(ctypes.c_int)]
        cls.lib.hints.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int]

    def table(self, lo, hi):   # as vka_draw.c gmem_map makes it: entry 0 empty, the pieces, unused entries all ones, the hints, then the page map
        t = (ctypes.c_uint8 * PAGED)(); ctypes.memset(t, 0xff, TAB); ctypes.memset(t, 0, ENTRY)
        for i, (a, b) in enumerate(zip(lo, hi)):
            e = (ctypes.c_uint64 * 4)(a, b, 0x1000, 0); ctypes.memmove(ctypes.addressof(t) + (i + 1) * ENTRY, e, 32)
        L, H = (ctypes.c_uint64 * len(lo))(*lo), (ctypes.c_uint64 * len(hi))(*hi)
        self.lib.hints(t, L, H, len(lo))
        lost = ctypes.c_int(); n = self.lib.pages(t, len(lo) + 1, ctypes.byref(lost))
        return t, n, lost.value

    def test_small_pieces(self):
        lo, hi, at = [], [], 0x200000000 + 0x800
        for i in range(300):
            lo.append(at); hi.append(at + (64 << 10) * (1 + i % 20)); at = hi[-1] + 0x3000 + (i % 7) * 0x1000
        big = (at + (4 << 20)) & ~((2 << 20) - 1); lo.append(big); hi.append(big + (6 << 20))   # a 6 MiB piece: its whole chunks by hint
        t, n, lost = self.table(lo, hi)
        self.assertGreater(n, 0)
        pm = (ctypes.c_uint32 * (1 << PAGE_BITS)).from_buffer(t, TAB)
        by_page = total = 0
        for i, (a0, a1) in enumerate(zip(lo, hi)):
            for a in range(a0, a1, 0x3ffd):
                e0, e1 = self.lib.find(t, a, 0), self.lib.find(t, a, 1)
                self.assertEqual((e0, e1), (i + 1, i + 1), hex(a))
                pw = pm[(a >> PAGE_SHIFT) & ((1 << PAGE_BITS) - 1)]
                by_page += (pw & (ENTRIES - 1)) == i + 1 and pw >> INDEX_BITS == (a >> PAGE_SHIFT) >> PAGE_BITS; total += 1
            if i + 1 < len(lo) and hi[i] != lo[i + 1]: self.assertEqual(self.lib.find(t, hi[i], 1), 0, f'gap after piece {i}')
        self.assertGreater(by_page, total // 2)
        self.assertEqual(self.lib.find(t, big + (3 << 20), 1), len(lo))

    def test_page_word_is_the_patchers(self):   # spv_gmpage.h reads the map at word 65536 of the table buffer
        self.assertEqual(TAB // 4, 65536)


if __name__ == '__main__':
    unittest.main()
