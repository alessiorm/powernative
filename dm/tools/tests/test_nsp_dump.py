"""NSP script with a dump folder (scripts/pack_dump.py): the folder's layout is read and packed into what the script's later steps read, and the script asks for no keys.
The run stops at the prerequisite check; no game files, keys or Xcode needed."""
import importlib.util
import io
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import unittest
from unittest import mock

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/tools')); sys.path.insert(0, str(REPO / 'dm/games')); sys.path.insert(0, str(REPO / 'dm/gfx/tools'))
import cnmt, romfs_image
spec = importlib.util.spec_from_file_location('build_ipa_from_nsp', REPO / 'scripts/build_ipa_from_nsp.py')
if spec is None or spec.loader is None: raise ImportError('scripts/build_ipa_from_nsp.py')
nsp = importlib.util.module_from_spec(spec); spec.loader.exec_module(nsp)
pack_dump = nsp.pack_dump

TID = 0x040074A01BF12000   # a game with a profile in dm/games, whose registered version is an update
VER = 458752


def npdm(tid):
    d = bytearray(0x100)
    d[:4] = b'META'
    struct.pack_into('<II', d, 0x70, 0x80, 0x20)
    d[0x80:0x84] = b'ACI0'
    struct.pack_into('<Q', d, 0x90, tid)
    return bytes(d)


def cnmt_record(rid, ver, typ, ext, contents, extdata=b''):   # a content meta record in switchbrew's layout: header, extended header, content infos, extended data, digest
    b = struct.pack('<QIBBHHHB3xI4x', rid, ver, typ, 1, len(ext), len(contents), 0, 0, 0) + ext
    for t, off in contents: b += b'\0' * 0x20 + b'\x11' * 0x10 + (1000).to_bytes(5, 'little') + bytes([1, t, off])
    return b + extdata + b'\0' * 0x20


def version(folder, tid=TID, main=b'code', marker='marker'):
    (folder / 'exefs').mkdir(parents=True); (folder / 'romfs/dir').mkdir(parents=True)
    (folder / 'exefs/main').write_bytes(main)
    (folder / 'exefs/main.npdm').write_bytes(npdm(tid))
    (folder / 'exefs/.listing').write_text('not a module')
    (folder / f'romfs/dir/{marker}').write_text('data')


class Base(unittest.TestCase):
    def setUp(self):
        td = tempfile.TemporaryDirectory(); self.addCleanup(td.cleanup)
        self.dump = Path(td.name).resolve() / 'dump'
        version(self.dump / 'base', marker='old')
        version(self.dump / f'updates/{VER}', main=b'new code', marker='new')
        (self.dump / 'dlc/040074a01bf13001/0/romfs').mkdir(parents=True)
        (self.dump / 'dlc/040074a01bf13001/0/romfs/dlcfile').write_text('dlc')
        (self.dump / 'dlc/.listing').write_text('not a DLC')


class Scan(Base):
    def test_layout(self):
        self.assertEqual(pack_dump.scan(self.dump), (TID, {VER: self.dump / f'updates/{VER}'}, {TID + 0x1001: self.dump / 'dlc/040074a01bf13001/0/romfs'}))

    def test_complete_switch_2_update_selects_its_program(self):
        base = 0x0100000012340000
        edition = base + (3 << 56)
        (self.dump / 'base/exefs/main.npdm').write_bytes(npdm(base))
        update = self.dump / f'updates/{VER}'
        (update / 'exefs/main.npdm').write_bytes(npdm(edition))
        vers = {VER: update}
        self.assertEqual(pack_dump.selected_program(self.dump, base, vers, VER),
                         (edition, update / 'exefs', update / 'romfs'))
        self.assertEqual(pack_dump.selected_program(self.dump, base, vers, 0)[0], base)
        shutil.rmtree(update / 'romfs')
        with self.assertRaisesRegex(pack_dump.Error, 'complete Switch 2 update'):
            pack_dump.selected_program(self.dump, base, vers, VER)

    def test_base_alone(self):
        d = self.dump.parent / 'alone'; version(d / 'base')
        self.assertEqual(pack_dump.scan(d), (TID, {}, {}))

    def test_update_romfs_alone(self):   # the update's RomFS is whole, so a dump may leave the base's out; only packing the base itself then fails
        d = self.dump.parent / 'slim'; version(d / 'base'); version(d / f'updates/{VER}', main=b'new code', marker='new')
        shutil.rmtree(d / 'base/romfs')
        self.assertTrue(pack_dump.is_dump(d))
        self.assertEqual(pack_dump.scan(d), (TID, {VER: d / f'updates/{VER}'}, {}))
        with self.assertRaisesRegex(pack_dump.Error, 'no exefs/main'): pack_dump.pack_version(d / 'base', TID, d / 'out', say=lambda s: None)
        shutil.rmtree(d / f'updates/{VER}/romfs')
        self.assertFalse(pack_dump.is_dump(d))

    def test_update_alone(self):   # an update's folder is the whole game, so a dump may have no base/ (Fire Emblem Fortune's Weave)
        d = self.dump.parent / 'update'; version(d / f'updates/{VER}')
        self.assertTrue(nsp.dump_folder(d))
        self.assertEqual(pack_dump.scan(d), (TID, {VER: d / f'updates/{VER}'}, {}))
        app, fam = nsp.scan_dump(d)
        self.assertIsNone(fam['base'])
        self.assertEqual(nsp.nsp_versions(fam), {f'v{VER}': d / f'updates/{VER}'})

    def test_title_id_of_the_newest_whole_update(self):
        d = self.dump.parent / 'updates2'; version(d / f'updates/{VER}'); (d / f'updates/{VER + 1}/romfs').mkdir(parents=True)
        self.assertEqual(pack_dump.scan(d)[0], TID)

    def test_flat_folder_is_the_base_game(self):   # exefs/ and romfs/ directly in the folder, as nup extract writes them (issue #1265)
        d = self.dump.parent / 'flat'; version(d)
        self.assertTrue(nsp.dump_folder(d))
        self.assertEqual(pack_dump.scan(d), (TID, {}, {}))
        app, fam = nsp.scan_dump(d)
        self.assertEqual((app, fam['base']), (TID, d))
        self.assertEqual(nsp.nsp_versions(fam), {'v0': None})
        (d / 'base/exefs').mkdir(parents=True); (d / 'base/romfs').mkdir(); (d / 'base/exefs/main.npdm').write_bytes(npdm(TID + 0x2000))
        self.assertEqual(pack_dump.scan(d)[0], TID + 0x2000)   # base/ wins

    def test_ouncecake_dlc(self):   # OunceCake's DLC layout: <version>/base/program/<index>/romfs and its data patches' updates/<version>/...; the newest patch is the patched tree
        d = self.dump / 'dlc/040074a01bf13002/0'
        for p in ('base/program/0/romfs', 'updates/65536/program/0/romfs', 'updates/131072/program/0/romfs', 'base/program/0/meta'): (d / p).mkdir(parents=True)
        self.assertEqual(pack_dump.scan(self.dump)[2][TID + 0x1002], d / 'updates/131072/program/0/romfs')
        shutil.rmtree(d / 'updates')
        self.assertEqual(pack_dump.scan(self.dump)[2][TID + 0x1002], d / 'base/program/0/romfs')
        shutil.rmtree(d / 'base/program/0/romfs'); (d / 'base/program/0/data/romfs').mkdir(parents=True)   # a program and a data content at one index
        self.assertEqual(pack_dump.scan(self.dump)[2][TID + 0x1002], d / 'base/program/0/data/romfs')
        (d / 'base/program/1/romfs').mkdir(parents=True)
        with self.assertRaisesRegex(pack_dump.Error, 'expected one RomFS folder'): pack_dump.scan(self.dump)

    def test_ouncecake_game(self):   # OunceCake's unflattened layout: each version's package at program/0/; a Switch 2 Edition's program/1 is not program 0's
        d = self.dump.parent / 'ounce'
        version(d / 'base/program/0', marker='old')
        version(d / f'updates/{VER}/program/0', main=b'new code', marker='new')
        version(d / f'updates/{VER}/program/1', tid=TID + 0x1, main=b'switch 2 code')
        (d / f'updates/{VER}/program/0/control').mkdir()
        self.assertTrue(nsp.dump_folder(d))
        app, vers, _ = pack_dump.scan(d)
        self.assertEqual((app, vers), (TID, {VER: d / f'updates/{VER}/program/0'}))
        self.assertEqual(pack_dump.version_dir(d, vers, 0), d / 'base/program/0')
        self.assertEqual(pack_dump.version_part(d, vers, VER, 'exefs'), d / f'updates/{VER}/program/0/exefs')
        shutil.rmtree(d / f'updates/{VER}/program/0/romfs')   # an update without a RomFS of its own: the base's
        self.assertEqual(pack_dump.version_part(d, vers, VER, 'romfs'), d / 'base/program/0/romfs')
        e = self.dump.parent / 'ounce-data'; version(e / 'base/program/0/program')   # a program and a data content at one index
        self.assertEqual(pack_dump.scan(e)[0], TID)
        self.assertEqual(pack_dump.base_dir(e), e / 'base/program/0/program')

    def test_program_1(self):   # a Switch 2 Edition's program 1 (pack_dump.program_dir): the newest version that has it, its own ID; the add-ons stay the application's
        d = self.dump.parent / 'edition'
        version(d / 'base/program/0', marker='old')
        version(d / f'updates/{VER}/program/0', main=b'new code', marker='new')
        self.assertIsNone(pack_dump.program_dir(d, 1))
        version(d / 'updates/65536/program/1', tid=TID + 1, main=b'older switch 2 code')
        version(d / f'updates/{VER}/program/1', tid=TID + 1, main=b'switch 2 code')
        self.assertEqual(pack_dump.program_dir(d, 1), (VER, d / f'updates/{VER}/program/1'))
        self.assertEqual(pack_dump.program_id(pack_dump.program_dir(d, 1)[1] / 'exefs/main.npdm'), TID + 1)
        self.assertEqual(pack_dump.scan(d)[0], TID)   # the dump is still the game's (program 0)
        f = self.dump.parent / 'edition-flat'   # the flattened layout: program 0 in the version folder, program 1 at program1/
        version(f / 'base'); version(f / f'updates/{VER}', main=b'new code'); version(f / f'updates/{VER}/program1', tid=TID + 1, main=b'switch 2 code')
        self.assertEqual(pack_dump.program_dir(f, 1), (VER, f / f'updates/{VER}/program1'))
        self.assertEqual(pack_dump.scan(f)[1], {VER: f / f'updates/{VER}'})
        z = self.dump.parent / 'edition-zeros'; version(z / 'base'); version(z / 'base/program01', tid=TID + 1)   # leading zeros, in the base
        self.assertEqual(pack_dump.program_dir(z, 1), (0, z / 'base/program01'))
        y = self.dump.parent / 'edition-yoink'   # Yoink's: program 1 at switch2/base/ and switch2/updates/<version>/, flattened
        version(y / 'base'); version(y / f'updates/{VER}', main=b'new code')
        version(y / 'switch2/base', tid=TID + 1); version(y / f'switch2/updates/{VER}', tid=TID + 1, main=b'switch 2 code')
        self.assertEqual(pack_dump.program_dir(y, 1), (VER, y / f'switch2/updates/{VER}'))
        self.assertIsNone(pack_dump.program_dir(y, 2))

    def test_program_1_splits_the_addons(self):   # BananaNative #356: a program n > 0 keeps its shaders in the application's add-ons, also when base/ is the program itself
        self.assertEqual(pack_dump.split_addons(*pack_dump.scan(self.dump)[::2]), [])   # program 0: the game alone
        d = self.dump.parent / 'edition-as-base'   # program 1's exefs in base/, program 0's RomFS beside it, the application's add-on under dlc/
        version(d / 'base', tid=TID + 1)
        (d / 'dlc/040074a01bf13001/0/romfs').mkdir(parents=True)
        app, _, dlc = pack_dump.scan(d)
        self.assertEqual((app, dlc), (TID + 1, {TID + 0x1001: d / 'dlc/040074a01bf13001/0/romfs'}))
        self.assertEqual(pack_dump.dlc_index(TID + 0x1001, app), 1)
        self.assertEqual(pack_dump.split_addons(app, dlc), [d / 'dlc/040074a01bf13001/0/romfs'])
        with mock.patch.dict('os.environ', DM_GAME=f'{TID:016X}'): import shader_split   # it loads a profile on import
        with mock.patch('builtins.print'):
            self.assertEqual(shader_split.dump_addons(str(d)), [str(d / 'dlc/040074a01bf13001/0/romfs')])   # the phone's split (DM_SPLIT_DUMP)
            self.assertEqual(shader_split.dump_addons(str(self.dump)), [])
        self.assertEqual(shader_split.dump_addons(''), [])

    def test_split_finds_pack_dump_on_its_own(self):   # BananaNative #400/#403: the phone's split has only its own folder's relatives on sys.path; 'No module named pack_dump'
        with mock.patch.dict('os.environ', DM_GAME=f'{TID:016X}'): import shader_split
        keep = [p for p in sys.path if Path(p or '.').resolve() != REPO / 'scripts']
        mods = {k: v for k, v in sys.modules.items() if k != 'pack_dump'}
        with mock.patch.object(sys, 'path', keep), mock.patch.dict(sys.modules, mods, clear=True), mock.patch('builtins.print'):
            self.assertEqual(shader_split.dump_addons(str(self.dump)), [])

    def test_yoink_data_patch(self):   # Yoink files an add-on's data patch as its own dlc/<data patch ID>/<version>/ (ID + 0x800): its RomFS, the patched tree, is the add-on's
        (self.dump / 'dlc/040074a01bf13801/131072/romfs').mkdir(parents=True)
        (self.dump / 'addons/040074a01bf13002/0/romfs').mkdir(parents=True)   # add-ons under addons/ too
        dlc = pack_dump.scan(self.dump)[2]
        self.assertEqual(dlc, {TID + 0x1001: self.dump / 'dlc/040074a01bf13801/131072/romfs', TID + 0x1002: self.dump / 'addons/040074a01bf13002/0/romfs'})
        self.assertEqual(pack_dump.dlc_index(0x010074A01BF13001, TID + 1), 1)   # an add-on keeps the application's 01… and relates to it without the program index
        self.assertEqual(pack_dump.dlc_index(TID + 0x1002, TID), 2)

    def test_content_meta_records(self):   # the records in meta/ (the layout of Super Mario Bros. Wonder's add-on and data patch records): checked, and their version needs read
        d = self.dump / 'dlc/040074a01bf13002/0'
        (d / 'base/program/0/romfs').mkdir(parents=True); (d / 'updates/131072/program/0/romfs').mkdir(parents=True)
        def put(path, rec): (d / path).mkdir(parents=True, exist_ok=True); (d / path / 'r.cnmt').write_bytes(rec)
        put('base/program/0/meta', cnmt_record(TID + 0x1002, 0, 0x82, struct.pack('<QIB3xQ', TID, 196608, 0, TID + 0x1802), [(2, 0)]))
        put('updates/131072/program/0/meta', cnmt_record(TID + 0x1802, 131072, 0x84, struct.pack('<QQII8x', TID + 0x1002, TID, VER, 0), [(2, 0), (6, 0)]))
        rom = pack_dump.scan(self.dump)[2][TID + 0x1002]
        self.assertEqual(rom, d / 'updates/131072/program/0/romfs')
        self.assertEqual(pack_dump.dlc_required_version(rom), VER)   # the data patch's need, the package the RomFS came from
        self.assertEqual(pack_dump.dlc_required_version(d / 'base/program/0/romfs'), 196608)
        r = cnmt.read(d / 'base/program/0/meta/r.cnmt')
        self.assertEqual((r.id, r.type, r.application_id, r.data_patch_id, r.contents), (TID + 0x1002, cnmt.ADDON, TID, TID + 0x1802, [(2, 0, 1000)]))
        put('updates/131072/program/0/meta', cnmt_record(TID + 0x1803, 131072, 0x84, struct.pack('<QQII8x', TID + 0x1003, TID, VER, 0), []))   # another add-on's
        with self.assertRaisesRegex(pack_dump.Error, 'data patch 040074A01BF13803 of add-on 040074A01BF13003'): pack_dump.scan(self.dump)
        put('base/program/0/meta', cnmt_record(TID + 0x1009, 0, 0x82, struct.pack('<QIB3xQ', TID, 0, 0, 0), []))
        with self.assertRaisesRegex(pack_dump.Error, 'add-on 040074A01BF13009, the folder is 040074A01BF13002'): pack_dump.scan(self.dump)
        (d / 'base/program/0/meta/r.cnmt').write_bytes(b'\0' * 0x10)
        with self.assertRaisesRegex(pack_dump.Error, 'shorter than a content meta header'): pack_dump.scan(self.dump)

    def test_dlc_highest_version(self):   # the console keeps one version of an add-on installed: of several version folders the highest is read
        d = self.dump / 'dlc/040074a01bf13003'
        for p in ('0/base/program/0/romfs', '65536/base/program/0/romfs', '65536/updates/131072/program/0/romfs', '9/romfs'): (d / p).mkdir(parents=True)
        self.assertEqual(pack_dump.scan(self.dump)[2][TID + 0x1003], d / '65536/updates/131072/program/0/romfs')

    def test_refuses(self):
        (self.dump / 'dlc/0100000000000000/romfs').mkdir(parents=True)
        with self.assertRaisesRegex(pack_dump.Error, 'is not a DLC of'): pack_dump.scan(self.dump)
        d = self.dump.parent / 'patch'; version(d / 'base', tid=TID + 0x800)
        with self.assertRaisesRegex(pack_dump.Error, 'not a base title ID'): pack_dump.scan(d)
        with self.assertRaisesRegex(pack_dump.Error, 'no base/exefs'): pack_dump.scan(self.dump.parent)

    def test_packages_win_over_the_layout(self):
        self.assertTrue(nsp.dump_folder(self.dump))
        (self.dump / 'game.nsp').write_bytes(b'x')
        self.assertFalse(nsp.dump_folder(self.dump))

    def test_appledouble_is_no_package(self):
        (self.dump / '._game.nsp').write_bytes(b'x')
        self.assertTrue(nsp.dump_folder(self.dump))


sys.path.insert(0, str(REPO / 'scripts'))
import dump_layout, nup_pack


class Layout(Base):
    """scripts/dump_layout.py: a flattened dump (a Switch 2 Edition's program1/, control/, a flattened add-on) moved into the console's layout and back"""
    def setUp(self):
        super().setUp()
        version(self.dump / f'updates/{VER}/program1', tid=TID + 1, main=b'switch 2 code')
        (self.dump / f'updates/{VER}/control').mkdir(); (self.dump / f'updates/{VER}/control/control.nacp').write_bytes(b'nacp')
        (self.dump / '.listing').write_text('ftp listing')
        self.files = sorted(p.relative_to(self.dump).as_posix() for p in self.dump.rglob('*') if p.is_file())

    def run_layout(self, *opts):
        with mock.patch('builtins.print'): return dump_layout.main([str(self.dump), *opts])

    def test_moves_and_undo(self):
        before = pack_dump.scan(self.dump)
        self.assertEqual(self.run_layout(), 0)   # a listing only
        self.assertTrue((self.dump / 'base/exefs').is_dir())
        self.assertEqual(self.run_layout('--apply'), 0)
        for p in ('base/program/0/exefs/main', 'base/program/0/romfs/dir/old', f'updates/{VER}/program/0/exefs/main', f'updates/{VER}/program/0/control/control.nacp',
                  f'updates/{VER}/program/1/exefs/main', 'dlc/040074a01bf13001/0/base/program/0/romfs/dlcfile', '.listing'):
            self.assertTrue((self.dump / p).is_file(), p)
        self.assertFalse((self.dump / 'base/exefs').exists() or (self.dump / f'updates/{VER}/program1').exists())
        app, vers, dlc = pack_dump.scan(self.dump)
        self.assertEqual((app, sorted(vers), sorted(dlc)), (before[0], sorted(before[1]), sorted(before[2])))
        self.assertEqual(vers[VER], self.dump / f'updates/{VER}/program/0')
        self.assertEqual(dump_layout.plan(self.dump), [])   # already in it
        self.assertEqual(self.run_layout('--undo'), 0)
        self.assertEqual(sorted(p.relative_to(self.dump).as_posix() for p in self.dump.rglob('*') if p.is_file()), self.files)   # every file back, the log gone
        self.assertFalse((self.dump / 'base/program').exists())

    def test_both_layouts_refused(self):
        (self.dump / 'base/program/0/exefs').mkdir(parents=True)
        with self.assertRaisesRegex(dump_layout.Error, 'both layouts'): dump_layout.plan(self.dump)

    def test_yoink(self):   # Yoink's: program 1 at switch2/updates/<version>/, a data patch as dlc/<data patch ID>/<version>/, an add-on under addons/
        shutil.rmtree(self.dump / f'updates/{VER}/program1')
        version(self.dump / f'switch2/updates/{VER}', tid=TID + 1, main=b'switch 2 code')
        (self.dump / 'dlc/040074a01bf13801/131072/romfs').mkdir(parents=True); (self.dump / 'dlc/040074a01bf13801/131072/romfs/patched').write_text('p')
        (self.dump / 'addons/040074a01bf13002/0/romfs').mkdir(parents=True); (self.dump / 'addons/040074a01bf13002/0/romfs/f').write_text('a')
        before = dump_layout.read(self.dump)
        self.assertEqual(before[3][0], VER)   # program 1 found in switch2/
        self.assertEqual(self.run_layout('--apply'), 0)
        for p in (f'updates/{VER}/program/1/exefs/main', 'dlc/040074a01bf13001/0/updates/131072/program/0/romfs/patched',
                  'dlc/040074a01bf13001/0/base/program/0/romfs/dlcfile', 'dlc/040074a01bf13002/0/base/program/0/romfs/f'):
            self.assertTrue((self.dump / p).is_file(), p)
        self.assertFalse((self.dump / 'switch2').exists() or (self.dump / 'addons').exists() or (self.dump / 'dlc/040074a01bf13801').exists())
        self.assertEqual(dump_layout.read(self.dump), before)
        self.assertEqual(self.run_layout('--undo'), 0)
        self.assertTrue((self.dump / f'switch2/updates/{VER}/exefs/main').is_file() and (self.dump / 'dlc/040074a01bf13801/131072/romfs/patched').is_file())

    def test_one_version_folder(self):   # exefs/, romfs/ and program1/ in the dump folder itself: the base
        d = self.dump.parent / 'one'; version(d); version(d / 'program1', tid=TID + 1)
        with mock.patch('builtins.print'): self.assertEqual(dump_layout.main([str(d), '--apply']), 0)
        self.assertTrue((d / 'base/program/0/exefs/main').is_file() and (d / 'base/program/1/exefs/main').is_file())
        self.assertEqual(pack_dump.program_dir(d, 1), (0, d / 'base/program/1'))
        self.assertEqual(pack_dump.scan(d)[0], TID)

    def test_nup_writer_reads_both(self):   # dm/tools/nup_pack.py finds the same packages in either layout
        def packages():
            return [(k, t, v, sorted(c.name for c in r.kids)) for k, t, v, _, r in nup_pack.discover(str(self.dump), ('base', 'update', 'addon'))]
        flat = packages()
        self.run_layout('--apply')
        self.assertEqual(packages(), flat)
        self.assertEqual([p[3] for p in flat], [[b'exefs', b'romfs']] * 2 + [[b'romfs']])


class Pack(Base):
    def out(self): return self.dump / 'out'

    def test_update_packed_on_its_own(self):
        pack_dump.pack_version(self.dump / f'updates/{VER}', TID, self.out(), say=lambda s: None)
        self.assertEqual((self.out() / 'ExeFS/main').read_bytes(), b'new code')
        self.assertFalse((self.out() / 'ExeFS/.listing').exists())
        names = romfs_image.read_index(self.out() / 'RomFS.img')
        self.assertIn('dir/new', names)
        self.assertNotIn('dir/old', names)   # an update's RomFS is the patched tree, never laid over the base

    def test_other_title_refused(self):
        with self.assertRaisesRegex(pack_dump.Error, 'the base is'): pack_dump.pack_version(self.dump / f'updates/{VER}', TID + 0x2000, self.out(), say=lambda s: None)

    def test_repeat_keeps_what_is_unchanged(self):
        src = self.dump / f'updates/{VER}'
        pack_dump.pack_version(src, TID, self.out(), say=lambda s: None)
        main, img = self.out() / 'ExeFS/main', self.out() / 'RomFS.img'
        before = main.stat().st_ino, img.stat().st_mtime_ns
        pack_dump.pack_version(src, TID, self.out(), say=lambda s: None)
        self.assertEqual((main.stat().st_ino, img.stat().st_mtime_ns), before)
        (src / 'exefs/main').write_bytes(b'patched code')
        pack_dump.pack_version(src, TID, self.out(), say=lambda s: None)
        self.assertEqual(main.read_bytes(), b'patched code')

    def test_dlc_images_follow_the_folder(self):
        aoc = self.out() / 'aoc'
        aoc.mkdir(parents=True); (aoc / '7.img').write_bytes(b'gone'); (aoc / '7.img.inputs.json').write_text('{}')
        _, _, dlc = pack_dump.scan(self.dump)
        pack_dump.pack_dlc(TID, dlc, aoc, say=lambda s: None)
        self.assertEqual(sorted(p.name for p in aoc.iterdir()), ['1.img', '1.img.inputs.json'])
        self.assertIn('dlcfile', romfs_image.read_index(aoc / '1.img'))


class Stop(Exception): pass


class Main(Base):
    def run_main(self, *opts):
        args = nsp.parse_args([str(self.dump), *opts])
        seen, said = {}, []
        def stop(env, *a): seen.update(env); raise Stop()
        with mock.patch.object(nsp, 'find_repo', return_value=REPO), mock.patch.object(nsp, 'configure_dotnet'), mock.patch.object(nsp, 'WORK_DIR', ''), mock.patch.object(nsp, 'PROD_KEYS', ''), \
             mock.patch.object(nsp, 'check_prereqs', side_effect=stop), mock.patch.object(nsp, 'say', side_effect=said.append), \
             mock.patch.object(nsp, 'ask', side_effect=AssertionError('asked for something')), mock.patch.object(nsp, 'package_reader', side_effect=AssertionError('read a package')):
            with self.assertRaises(Stop): nsp.main(args)
        return Path(seen['DM_ROOT']), said

    def test_needs_no_keys_and_builds_beside_the_dump(self):
        work, said = self.run_main()
        self.assertEqual(work, self.dump / f'{TID:016X}_build')
        self.assertTrue(any(s.startswith('a dump folder: ') for s in said), said)

    def test_title_id_must_match(self):
        with mock.patch.object(nsp, 'find_repo', return_value=REPO), mock.patch.object(nsp, 'configure_dotnet'), self.assertRaisesRegex(nsp.BuildError, 'which holds'):
            nsp.main(nsp.parse_args([str(self.dump), '--title-id', '0100000000010000']))

    def surveyed(self, d):   # the real survey on a dump with no profile: this NPDM is a 32-bit program's, which stops it right after the code modules and the manifest
        with mock.patch.object(nsp, 'find_repo', return_value=REPO), mock.patch.object(nsp, 'configure_dotnet'), mock.patch.object(nsp, 'WORK_DIR', ''), mock.patch.object(nsp, 'PROD_KEYS', ''), \
             mock.patch.object(nsp, 'check_capstone'), mock.patch.object(nsp.shutil, 'which', return_value='/usr/bin/dotnet'), mock.patch.object(nsp, 'say'), \
             mock.patch.object(nsp, 'build_nx_extract', side_effect=AssertionError('built nx_extract')), mock.patch.object(nsp, 'ask', side_effect=AssertionError('asked for something')), \
             self.assertRaisesRegex(nsp.BuildError, rf'{d.name} \(0400000000000000\) is a 32-bit'):
            nsp.main(nsp.parse_args([str(d)]))
        self.assertTrue((d / '0400000000000000_survey/extract/ExeFS/main').is_file())

    def test_no_profile_surveyed(self):   # it used to stop: the survey read NSPs only. The folder names the game, as a dump has no control data
        d = self.dump.parent / 'unknown'; version(d / 'base', tid=0x0400000000000000); self.surveyed(d)

    def test_update_alone_surveyed(self):
        d = self.dump.parent / 'update'; version(d / f'updates/{VER}', tid=0x0400000000000000); self.surveyed(d)

    def test_flat_folder_surveyed(self):
        d = self.dump.parent / 'flat'; version(d, tid=0x0400000000000000); self.surveyed(d)


class Survey(Base):
    def test_files_as_the_manifest_pass_leaves_them(self):
        src = self.dump.parent / 'v'; version(src, marker='a.bin')
        nro = b'\0' * 16 + b'NRO0' + b'x' * 300
        (src / 'romfs/nro').mkdir(); (src / 'romfs/nro/m.NRO').write_bytes(nro)
        out = self.dump.parent / 'out'
        self.assertEqual(nsp.survey_dump(src, out), 2)
        self.assertEqual((out / 'ExeFS/main').read_bytes(), b'code')
        self.assertFalse((out / 'ExeFS/.listing').exists())
        rows = (out / 'romfs_manifest.tsv').read_text().splitlines()
        self.assertEqual(rows[0], nsp.MANIFEST_HEAD.rstrip('\n'))
        self.assertEqual(sorted(rows[1:]), sorted([f'/dir/a.bin\t4\t{b"data".hex()}', f'/nro/m.NRO\t{len(nro)}\t{nro[:32].hex()}']))
        self.assertEqual((out / 'romfs_nro/nro/m.NRO').read_bytes(), nro)

    def test_a_version_without_code_or_romfs_stops(self):
        src = self.dump.parent / 'v'; (src / 'romfs').mkdir(parents=True)
        with self.assertRaisesRegex(nsp.BuildError, 'no exefs/main.npdm and romfs'): nsp.survey_dump(src, self.dump.parent / 'out')

    def test_same_build_reads_main_from_the_folders(self):   # a known build under another title ID: the newest update's main, then the base game's; an update with no code is passed over
        def nso(bid): return b'NSO0' + bytes(0x3c) + bytes.fromhex(bid) + bytes(0x50)
        d = self.dump.parent / 'alias'; version(d / 'base', main=nso('ab' * 16)); version(d / f'updates/{VER}', main=nso('cd' * 16))
        app, fam = nsp.scan_dump(d)
        seen, prof = [], mock.Mock(id='P', builds=lambda: {'v0': {'main': 'ab' * 16}})
        games = mock.Mock(by_build=lambda bid: seen.append(bid) or (prof if bid == 'ab' * 16 else None))
        with mock.patch.dict(sys.modules, {'game': games}), mock.patch.object(nsp, 'PROG', mock.Mock()), mock.patch.object(nsp, 'build_nx_extract', side_effect=AssertionError('built nx_extract')):
            self.assertEqual(nsp.same_build(d, app, fam, None, REPO, {}), (prof, 'v0', 'ab' * 16))
            self.assertEqual(seen, ['cd' * 16, 'ab' * 16])
            shutil.rmtree(d / f'updates/{VER}/exefs'); seen.clear()
            self.assertEqual(nsp.same_build(d, app, fam, None, REPO, {}), (prof, 'v0', 'ab' * 16))
            self.assertEqual(seen, ['ab' * 16])


class Container(Base):
    """A .nx file of the dump (dm/tools/nx_pack.py) stands for the folder: its packages are read in place, and what the script writes goes beside the file"""
    def setUp(self):
        super().setUp()
        import subprocess
        (self.dump / f'updates/{VER}/romfs/nro').mkdir(); (self.dump / f'updates/{VER}/romfs/nro/m.nro').write_bytes(b'nro')
        self.box = self.dump.parent / 'box'; self.box.mkdir(); self.nx = self.box / 'game.nx'
        r = subprocess.run([sys.executable, str(REPO / 'dm/tools/nx_pack.py'), str(self.dump), str(self.nx), '--codec', 'raw'], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_builds_beside_the_file(self):
        seen, said = {}, []
        def stop(env, *a): seen.update(env); raise Stop()
        with mock.patch.object(nsp, 'find_repo', return_value=REPO), mock.patch.object(nsp, 'configure_dotnet'), mock.patch.object(nsp, 'WORK_DIR', ''), \
             mock.patch.object(nsp, 'check_prereqs', side_effect=stop), mock.patch.object(nsp, 'say', side_effect=said.append), \
             mock.patch.object(nsp, 'ask', side_effect=AssertionError('asked for something')):
            with self.assertRaises(Stop): nsp.main(nsp.parse_args([str(self.nx)]))
        self.assertEqual(Path(seen['DM_ROOT']), self.box / f'{TID:016X}_build')
        self.assertTrue(any(s.startswith(f'game.nx: {TID:016X}, 1 update(s)') for s in said), said)

    def test_build_id_lookup_reads_a_module_of_the_file(self):   # same_build, the first step for a game no profile has
        _, fam = nsp.scan_dump(self.nx)
        main = pack_dump.version_part(self.nx, dict(fam['updates']), VER, 'exefs') / 'main'
        self.assertEqual(nsp.build_id(main), (self.dump / f'updates/{VER}/exefs/main').read_bytes()[0x40:0x50].hex())
        with mock.patch.object(nsp, 'PROG', mock.Mock()): self.assertIsNone(nsp.same_build(self.nx, TID, fam))

    def test_survey_reads_the_file_and_writes_beside_it(self):
        _, fam = nsp.scan_dump(self.nx)
        import nacp, profile_guess
        with mock.patch.object(nsp, 'pg', profile_guess, create=True), mock.patch.object(nsp, 'nacp', nacp, create=True), mock.patch.object(nsp, 'say'), \
             mock.patch.object(nsp, 'PROG', mock.Mock()), mock.patch.object(nsp, 'check_aarch64'), mock.patch.object(profile_guess, 'facts_of', side_effect=Stop()):
            with self.assertRaises(Stop): nsp.survey(self.nx, TID, fam, REPO, sys.executable, {})
        ex = self.box / f'{TID:016X}_survey/extract'
        self.assertEqual((ex / 'ExeFS/main').read_bytes(), b'new code')
        rows = sorted(l.split('\t')[:2] for l in (ex / 'romfs_manifest.tsv').read_text().splitlines() if not l.startswith('#'))
        self.assertEqual(rows, [['/dir/new', '4'], ['/nro/m.nro', '3']])
        self.assertEqual((ex / 'romfs_nro/nro/m.nro').read_bytes(), b'nro')

    def test_another_file_is_refused(self):
        f = self.box / 'notes.txt'; f.write_text('x')
        with mock.patch.object(nsp, 'find_repo', return_value=REPO), mock.patch.object(nsp, 'configure_dotnet'), self.assertRaisesRegex(nsp.BuildError, 'not a dump folder'):
            nsp.main(nsp.parse_args([str(f)]))


if __name__ == '__main__':
    unittest.main()
