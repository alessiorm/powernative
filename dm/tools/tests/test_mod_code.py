"""Executable mods use the original NSO's build ID, layout and checked segments."""
from pathlib import Path
import tempfile
import unittest

import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_nso import make_nso
import mod_code
import ips
import nso


class CodeMods(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.raw = make_nso((bytes.fromhex('20008052c0035fd6'), b'ro', b'data'), compress=(0, 0, 0))
        self.bid = self.raw[0x40:0x50].hex()

    def patch(self, name, data):
        p = self.root / name
        p.write_bytes(data)
        return p

    def test_instruction(self):
        # mov w0, #1 / ret becomes mov w0, #2 / ret
        change = bytes.fromhex('40008052')
        for path in [
                self.patch(self.bid + '.ips', b'PATCH\0\1\0\0\4' + change + b'EOF'),
                self.patch(self.bid + '.ips32', b'IPS32\0\0\1\0\0\4' + change + b'EEOF'),
                self.patch('a.pchtxt', f'@nsobid-{self.bid}\n@flag offset_shift 0x100\n@disabled\n0 ff\n@enabled\n0 40008052\n@stop'.encode())]:
            out = nso.load(mod_code.patched(self.raw, [path]))
            original = nso.load(self.raw)
            self.assertEqual(out.image, change + original.image[4:])
            self.assertEqual(out.build_id, original.build_id)
            self.assertEqual(out.segments, original.segments)
            self.assertEqual(out.bss, original.bss)
            with self.assertRaisesRegex(ValueError, 'overlapping'):
                mod_code.patched(self.raw, [path, path])

    def test_bounds_and_build(self):
        for row in ['ff aa', '107 aabb', '108 00', 'ffffff 00']:
            p = self.patch('a.pchtxt', f'@nsobid-{self.bid}\n@enabled\n{row}'.encode())
            with self.assertRaisesRegex(ValueError, 'outside'):
                mod_code.patched(self.raw, [p])
        for bad in [b'PATCH', b'IPS32\0', b'PATCH\0\1\0\0\0\0\0aEOF']:
            with self.assertRaises(ips.Error):
                ips.parse(bad)
        self.assertEqual(mod_code.select({'main': self.bid}, self.bid[:16]), 'main')
        for target in ['0', 'f'*16, self.bid[:16]]:
            with self.assertRaises(ValueError):
                mod_code.select({'main': self.bid, 'sdk': self.bid}, target)

    def test_one_target_per_patch(self):
        text = f'@nsobid-{self.bid}\n@enabled\n100 aa\n@nsobid-{"f"*32}\n@enabled\n104 bb'
        path = self.patch('mixed.pchtxt', text.encode())
        with self.assertRaisesRegex(ips.Error, 'multiple module'):
            mod_code.patched(self.raw, [path])
        self.assertEqual(ips.pchtxt_build_id(text.replace('100 aa', '100 aa\n@stop')), self.bid)

    def test_prepare_and_disable(self):
        import contextlib
        import io
        import os
        import struct
        from unittest.mock import patch
        # A tiny NSO with an empty dynamic table.
        text = bytearray(4096)
        struct.pack_into('<I', text, 4, 0x80)
        struct.pack_into('<4s6I', text, 0x80, b'MOD0', 0x1f80, 0x2f80, 0x3f80, 0, 0, 0)
        text[256:264] = bytes.fromhex('20008052c0035fd6')
        segs = (text, bytes(4096), bytes(4096))
        raw = make_nso(segs, compress=(0, 0, 0), bss=4096)
        title = '0100152000022000'
        pack, cache, exe = (self.root / name for name in ('stock', 'cache', 'exe'))
        code = self.root / 'mod/.bn-layers/code'
        rom = code.parent / 'romfs'
        for d in (pack / 'shaders', exe, code / 'patches', rom):
            d.mkdir(parents=True)
        (pack / 'pack.tsv').write_text(f'title_id\t{title}\nmodules\tmain\nbuild\tmain={self.bid}\nversion\t0\n')
        (pack / 'rewrite_main.log').write_text('stock log')
        (pack / 'main.android.key').write_text('input')
        (pack / 'main.patched.bin').write_bytes(b'stock')
        (pack / 'shaders/library').write_bytes(b'shaders')
        (exe / 'main').write_bytes(raw)
        edits = code / 'patches/test.pchtxt'
        edits.write_text(f'@nsobid-{self.bid}\n@enabled\n200 40008052')
        out = cache / 'modules'
        with patch.dict(os.environ, DM_GAME=title), contextlib.redirect_stdout(io.StringIO()), \
                patch.object(mod_code.pack_dump, 'scan', return_value=(0, {}, {})) as scan, \
                patch.object(mod_code.pack_dump, 'selected_program', return_value=(int(title, 16), exe, rom)):
            def prepare():
                mod_code.prepare(self.root, pack, cache, [code])
            prepare()
            prepare()
            scan.assert_called_once()
            self.assertTrue((out / '.bn-code-mods').is_file())
            self.assertEqual((pack / 'rewrite_main.log').read_text(), 'stock log')
            self.assertFalse((out / 'rewrite_main.log').is_symlink())
            self.assertEqual((out / 'main.patched.bin').read_bytes()[256:264], bytes.fromhex('40008052c0035fd6'))
            self.assertEqual((out / 'shaders/library').read_bytes(), b'shaders')
            edits.write_text(f'@nsobid-{self.bid}\n@enabled\n200 60008052')
            prepare()
            self.assertEqual((out / 'main.patched.bin').read_bytes()[256:260], bytes.fromhex('60008052'))
            (out / 'main.changed.tsv').write_text('0xfc\t0x8\n')
            with self.assertRaisesRegex(ValueError, 'conflicts'):
                mod_code.check_rewrites(out, 'main', [edits])
            edits.unlink()
            with self.assertRaisesRegex(ValueError, 'no patch for this build'):
                prepare()
            self.assertEqual((pack / 'main.patched.bin').read_bytes(), b'stock')
            self.assertEqual((exe / 'main').read_bytes(), raw)
            for ext, magic, end, width in [('ips', b'PATCH', b'EOF', 3), ('ips32', b'IPS32', b'EEOF', 4)]:
                bid = raw[0x40:0x60].hex()
                path = code / 'patches' / (bid + '.' + ext)
                path.write_bytes(magic + (0x200).to_bytes(width, 'big') + bytes.fromhex('000440008052') + end)
                prepare()
                wrong = path.rename(path.with_name(bid[:32] + 'ff' * 16 + '.' + ext))
                with self.assertRaisesRegex(ValueError, 'this build'):
                    prepare()
                wrong.unlink()

                # Separate exefs_patches folders can target different words of the same build.
                paths = [code / 'patches/atmosphere/exefs_patches' / label / path.name for label in ('one', 'two')]
                for offset, target in zip((0x200, 0x204), paths):
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_bytes(magic + offset.to_bytes(width, 'big') + bytes.fromhex('000440008052') + end)
                prepare()
                self.assertEqual((out / 'main.patched.bin').read_bytes()[256:264], bytes.fromhex('40008052') * 2)
                paths[1].write_bytes(paths[0].read_bytes())
                with self.assertRaisesRegex(ValueError, 'overlapping'):
                    prepare()
                for target in paths:
                    target.unlink()
