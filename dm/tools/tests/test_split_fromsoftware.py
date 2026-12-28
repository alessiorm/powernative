"""FromSoftware BND4/DCX nesting and executable CGSB shaders. Synthetic inputs only."""
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'gfx/tools'))
_had = os.environ.get('DM_GAME')
os.environ['DM_GAME'] = '0400D1D02399A000'
import shader_split as ss
if _had is None: del os.environ['DM_GAME']
else: os.environ['DM_GAME'] = _had


def cgsb(stage=0, seed=1):
    code = bytearray(0x100)
    struct.pack_into('<I', code, 0, (stage + 1 if stage < 5 else 1) << 10 | 1)
    struct.pack_into('<I', code, 0x80, seed)
    ctl = bytearray(0xe0)
    ctl[:8] = ss.CTL_MAGIC + struct.pack('<I', 0xc9)
    struct.pack_into('<I', ctl, 0x44, len(code))
    ctl[0x56] = stage if stage >= 5 else 0
    head = bytearray(0x58)
    struct.pack_into('<4sIHHIQ', head, 0, b'CGSB', 0x00112233, 1, stage, 0, 0x18)
    struct.pack_into('<4sIQ4Q', head, 0x18, b'NVN ', 1, 0,
                     len(head), len(code), len(head) + len(code), len(ctl))
    return bytes(head + code + ctl), bytes(ctl), bytes(code)


def bnd4(members, fmt=0x74, wide=True):
    """The shared 0x24-byte layout: 0x74/0x54 reversed, 0x2e/0x2a normalized."""
    names = bytearray()
    name_offsets = []
    for name, _ in members:
        name_offsets.append(0x40 + 0x24 * len(members) + len(names))
        names += (name + '\0').encode('utf-16-le' if wide else 'shift-jis')
    head = bytearray(0x40)
    head[:4] = b'BND4'
    head[0x0a] = int(fmt in (0x74, 0x54))
    struct.pack_into('<IQ8sQQ', head, 0x0c, len(members), 0x40, b'10G29R1\0',
                     0x24, 0x40 + 0x24 * len(members) + len(names))
    head[0x30:0x32] = bytes((wide, fmt))
    entries, data = bytearray(), bytearray()
    for i, (_, payload) in enumerate(members):
        off = 0x40 + 0x24 * len(members) + len(names) + len(data)
        entries += struct.pack('<IiQQIII', 0, -1, len(payload), len(payload), off, i, name_offsets[i])
        data += payload
    return bytes(head + entries + names + data)


def dcx(raw, method=b'DFLT'):
    body = zlib.compress(raw) if method == b'DFLT' else b'fake Kraken stream'
    head = bytearray(0x4c)
    head[:4] = b'DCX\0'
    struct.pack_into('>4sII4s4s', head, 0x18, b'DCS\0', len(raw), len(body), b'DCP\0', method)
    head[0x44:0x48] = b'DCA\0'
    struct.pack_into('>I', head, 0x48, 8)
    return bytes(head) + body


class Bnd4(unittest.TestCase):
    def test_formats_and_name_encodings(self):
        for fmt in (0x74, 0x54, 0x2e, 0x2a):
            for wide in (False, True):
                with self.subTest(fmt=hex(fmt), wide=wide):
                    members = [('folder\\first.vpo', b'first'), ('second.ppo', b'second')]
                    self.assertEqual(list(ss.bnd4_members(bnd4(members, fmt, wide), 'bundle')),
                                     [('folder/first.vpo', b'first'), ('second.ppo', b'second')])

    def test_nested_shaderbdle_dflt_and_krak(self):
        vs, vc, vk = cgsb(0)
        ps, pc, pk = cgsb(4)
        for fmt in (0x74, 0x54, 0x2e, 0x2a):
            for method in (b'DFLT', b'KRAK'):
                with self.subTest(fmt=hex(fmt), method=method):
                    raw = bnd4([('material.shaderbdle', bnd4([('a.vpo', vs), ('a.ppo', ps)], fmt))], fmt)
                    found = []
                    with mock.patch.object(ss, 'oodle', return_value=raw) as decode:
                        ss.scan_blob(dcx(raw, method), '/shader/bundle.dcx', found)
                    self.assertEqual(found, [('/shader/bundle.dcx/material.shaderbdle/a.vpo#CGSB', 'vs', vc, vk),
                                             ('/shader/bundle.dcx/material.shaderbdle/a.ppo#CGSB', 'ps', pc, pk)])
                    if method == b'KRAK': decode.assert_called_once_with(b'fake Kraken stream', len(raw))
                    else: decode.assert_not_called()

    def test_bad_layouts_and_member_bounds(self):
        good = bnd4([('a', b'data')])
        for at, fmt, value in ((9, '<B', 1), (0x20, '<Q', 0x20), (0x0c, '<I', 100),
                                (0x40 + 0x10, '<Q', 5), (0x40 + 0x18, '<I', len(good))):
            with self.subTest(at=at):
                bad = bytearray(good)
                struct.pack_into(fmt, bad, at, value)
                with self.assertRaises(SystemExit): list(ss.bnd4_members(bad, 'bad'))

    def test_scan_file_discovers_loose_dcx_by_content(self):
        vs, _, _ = cgsb(0)
        shaders = dcx(bnd4([('a.vpo', vs)], 0x74), b'DFLT')
        asset = dcx(b'MSB ' + bytes(0x200), b'DFLT')
        with tempfile.TemporaryDirectory() as d:
            for rel, blob, n in (('shader/shader.dcx', shaders, 1),
                                 ('shader/gx.shaderbnd.dcx', shaders, 1),
                                 ('map/map.msb.dcx', asset, 0)):
                with self.subTest(rel=rel):
                    f = Path(d) / rel
                    f.parent.mkdir(parents=True, exist_ok=True)
                    f.write_bytes(blob)
                    with mock.patch.object(ss, 'undcx', wraps=ss.undcx) as decode:
                        _, keys, _, extra = ss.scan_file((str(f), rel))
                    self.assertEqual(extra, {})
                    self.assertEqual(len(keys), n)
                    if n:
                        src, st = next(iter(keys.values()))[:2]
                        self.assertEqual((src, st), (f'/{rel}/a.vpo#CGSB', 'vs'))
                    decode.assert_called_once()


class EmbeddedCgsb(unittest.TestCase):
    def test_every_stage_and_exact_container_bounds(self):
        shaders = [cgsb(i, i + 1) for i in range(8)]
        blob, expected = b'prefix', []
        for i, (data, ctl, code) in enumerate(shaders):
            expected.append((f'main#CGSB@{len(blob):#x}#CGSB', ss.CGSB_STAGE[i], ctl, code))
            blob += data + b'padding'
        blob += bytes(1 << 20)
        with mock.patch.object(ss, 'cgsb_shaders', wraps=ss.cgsb_shaders) as parse:
            self.assertEqual(ss.cgsb_scan(blob, 'main'), expected)
        self.assertEqual([len(c.args[0]) for c in parse.call_args_list], [len(s[0]) for s in shaders])

    def test_skips_false_headers_and_out_of_bounds_spans(self):
        good, ctl, code = cgsb()
        bads = [('magic-only', b'CGSB' + bytes(0x54))]
        for at, value in ((0x10, 0x20), (0x18, 0), (0x28, 0), (0x28, 2**64 - 1),
                          (0x30, 0), (0x30, 2**64 - 1), (0x38, 0), (0x38, 2**64 - 1),
                          (0x40, 2**64 - 1), (0x40, 0)):
            bad = bytearray(good)
            struct.pack_into('<Q', bad, at, value)
            bads.append((f'{at:#x}={value:#x}', bytes(bad)))
        for case, bad in bads:
            with self.subTest(case=case):
                # The valid shader after a rejected candidate must still be found.
                offset = len(bad) + 32
                self.assertEqual(ss.cgsb_scan(bad + bytes(32) + good, 'main'),
                                 [(f'main#CGSB@{offset:#x}#CGSB', 'vs', ctl, code)])
        self.assertEqual(ss.cgsb_scan(good[:0x57], 'main'), [])
        self.assertEqual(ss.cgsb_scan(good[:-1], 'main'), [])

    def test_skips_candidates_that_fail_validation(self):
        good, ctl, code = cgsb()
        for case, at, fmt, value in (('stage mismatch', 0x0a, '<H', 4),
                                     ('unsupported stage', 0x0a, '<H', 9),
                                     ('control magic', 0x158, '<I', 0),
                                     ('control version', 0x158 + 4, '<I', 0xc8),
                                     ('SPH stage', 0x58, '<I', 0),
                                     ('control code length', 0x158 + 0x44, '<I', 1)):
            with self.subTest(case=case):
                bad = bytearray(good)
                struct.pack_into(fmt, bad, at, value)
                bad = bytes(bad)
                self.assertEqual(ss.cgsb_scan(bad, 'main'), [])
                self.assertEqual(ss.cgsb_scan(bad + bytes(32) + good, 'main'),
                                 [(f'main#CGSB@{len(bad) + 32:#x}#CGSB', 'vs', ctl, code)])
                # A standalone CGSB entry stays strict.
                with self.assertRaises(SystemExit): ss.cgsb_shaders(bad, 'entry')
                with self.assertRaises(SystemExit): ss.scan_blob(bad, '/entry', [])

    def test_standalone_entry_bounds_are_strict(self):
        good, _, _ = cgsb()
        no_nvn = bytearray(good)
        no_nvn[0x18:0x1c] = b'NVM '
        bads = [('truncated', good[:0x57]), ('no NVN block', bytes(no_nvn))]
        for case, at in (('code span', 0x30), ('control span', 0x40)):
            bad = bytearray(good)
            struct.pack_into('<Q', bad, at, len(good))
            bads.append((case, bytes(bad)))
        for case, bad in bads:
            with self.subTest(case=case):
                with self.assertRaises(SystemExit): ss.cgsb_shaders(bad, 'entry')


if __name__ == '__main__':
    unittest.main()
