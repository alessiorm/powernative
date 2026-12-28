"""Provisional memory layouts must leave room for the game's initial heap."""
import hashlib
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zlib
from unittest import mock

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/games'))
import profile_guess as pg


class HeapCheckAddressSpace(unittest.TestCase):
    """No heap and the alias region nearly full within seconds: StandardAllocator's region (pool − used) leaves Unity's own regions no room. The heap check shrinks that region with
    stdalloc_cap and keeps the hardware pool, which the game reads as its memory (Pokémon Friends picks its Low graphics at 2048 MB or less, issue #2830)"""
    FULL = '>>> nnMain\n[dm] [mem] alias region mapped up to +4.26 GB (alias region 4.38 GB)\n'

    def signals(self, log=FULL, **keys):
        keys = {'mem_reserve': '0x140000000', 'mem_alias': '0x118000000', 'mem_stack': '0x10000000', 'app_pool': '0xCD500000', 'sys_resource': '0x3000000', **keys}
        return pg.heap_signals(log, type('Profile', (), {'get': staticmethod(lambda k, d='': keys.get(k, d))}))

    def test_a_full_alias_region_caps_standardallocator_and_keeps_the_pool(self):   # AI: THE SOMNIUM FILES - nirvanA Initiative: +4.26 GB of 4.38 in 5 s with the hardware pool
        sig = self.signals()
        self.assertEqual(set(sig), {'stdalloc_cap'})   # no app_pool: the game reads the hardware's 3.2 GB, above Pokémon Friends' 2048 MB
        self.assertEqual(int(sig['stdalloc_cap'][0], 0), 0x40000000)
        self.assertNotIn('\n', sig['stdalloc_cap'][1])

    def test_room_left_sets_nothing(self):
        self.assertEqual(self.signals('>>> nnMain\n[dm] [mem] alias region mapped up to +3.50 GB (alias region 4.38 GB)\n'), {})

    def test_a_heap_or_no_system_resource_sets_nothing(self):
        self.assertEqual(self.signals(self.FULL + '[dm] [mem] heap 0.12 GB\n'), {})
        self.assertEqual(self.signals(sys_resource='0x0'), {})

    def test_a_profile_that_already_limits_standardallocator_is_kept(self):
        self.assertEqual(self.signals(stdalloc_cap='0x60000000'), {})   # Sonic Superstars' hand-set 1.5 GB
        self.assertEqual(self.signals(app_pool='0x40000000'), {})       # a profile from the heap check's earlier rule, which set a 1 GB pool


class GlslSources(unittest.TestCase):
    def test_language_preamble_is_not_a_shader(self):
        self.assertEqual(pg.glsl_sources(b'#version 450 core\n#define float4 vec4\n\0void main() {}\0'), 0)

    def test_complete_embedded_sources(self):
        image = b'#version 450\nvoid main() {}\0#version 450\nvoid main (void) {}\0'
        self.assertEqual(pg.glsl_sources(image), 2)

    def test_only_text_files_count_as_glsl_sources(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d); (root / 'shaders').mkdir()
            (root / 'shaders/sprite.vert').write_bytes(b'#version 450\n\tvoid main() {}\r\n')
            (root / 'shaders/sprite.FRAG').write_bytes('// café\nvoid main() {}\n'.encode())
            (root / 'shaders/sprite.txt').write_bytes(b'void main() {}\n')   # not a shader file by its name
            (root / 'shaders/cipher.vert').write_bytes(hashlib.sha256(b'ciphertext').digest() * 128)   # Skyward Sword HD's Dummy.vert: encrypted, read only on a cache miss
            (root / 'shaders/empty.frag').write_bytes(b'')
            self.assertEqual(pg.romfs_glsl_files(root), 2)


class Npdm(unittest.TestCase):
    def npdm(self, flags):
        d = bytearray(0x80); d[:4] = b'META'; d[0xc] = flags
        p = Path(self.tmp.name) / 'main.npdm'; p.write_bytes(d); return p

    def setUp(self):
        import tempfile
        self.tmp = tempfile.TemporaryDirectory(); self.addCleanup(self.tmp.cleanup)

    def test_64bit_flag(self):
        self.assertTrue(pg.aarch64(self.npdm(0x3f)))   # 64-bit, 39-bit address space

    def test_32bit_program(self):
        self.assertFalse(pg.aarch64(self.npdm(0x04)))   # Pikmin 3 Deluxe: 32-bit, no reserved region

    def test_no_npdm(self):
        self.assertTrue(pg.aarch64(Path(self.tmp.name) / 'missing.npdm'))


class UnrealMemory(unittest.TestCase):
    def test_initial_heap_fits_beside_the_engine_region(self):
        facts = {
            'mods': {'main': {'imports': {'nvnBootstrapLoader', pg.HEAP_API}, 'bss': 0, 'far': False}},
            'romfs': {'root': set(), 'exts': {'.pak': 1}},
            'sysres': 40 * pg.MiB,
            'main_markers': {'Unreal 4'},
        }
        keys = pg.guess(facts, hooks=set())
        reserve, alias, stack = (int(keys[k][0], 0) for k in ('mem_reserve', 'mem_alias', 'mem_stack'))
        self.assertGreaterEqual(alias, 64 * 1024**3)
        # mem_init puts the modules before the alias region, then stacks and the heap.
        heap = reserve - 0x10000000 - alias - stack
        self.assertGreaterEqual(heap, 128 * pg.MiB)


class ModulesLeftOut(unittest.TestCase):
    """main_modules and nro_modules: which modules a list leaves out are needed, read from each module's symbols (a symbol: (name, defined, bind))"""
    def setUp(self):
        td = tempfile.TemporaryDirectory(); self.addCleanup(td.cleanup)
        self.dir = Path(td.name)
        self.syms = {}
        for cm in (mock.patch.object(pg, 'nso', lambda p: (self.syms[Path(p).name][0], '', [], 0)), mock.patch.object(pg.nso_syms, 'dynsyms', lambda img: next((s for i, s in self.syms.values() if i == img), []))):
            cm.start(); self.addCleanup(cm.stop)

    def module(self, name, imports=(), exports=(), comp=b''):
        self.syms[name] = (name.encode() + b'\0' + comp, [(s, False, 1) for s in imports] + [(s, True, 1) for s in exports])
        (self.dir / name).write_bytes(b'NSO0')

    def test_a_module_main_imports_from_is_added(self):   # Absolum 1.2.1: the movie module moved to subsdk0
        self.module('main', ['_ZN5movie9ExtractorC1Ev', 'nvnBootstrapLoader'])
        self.module('sdk', exports=['nvnBootstrapLoader'])
        self.module('subsdk0', exports=['_ZN5movie9ExtractorC1Ev'], comp=b'NintendoSDK_movie-20_5_29')
        self.assertEqual(pg.main_modules(self.dir, ['main', 'sdk'], hooks=set()), {'subsdk0': 'NintendoSDK_movie'})
        self.assertEqual(pg.main_modules(self.dir, ['main', 'subsdk0', 'sdk'], hooks=set()), {})   # listed already

    def test_what_is_supplied_adds_nothing(self):
        self.module('main', ['f', 'g'])
        self.module('sdk', exports=['f'])
        self.module('subsdk0', exports=['f', 'g'], comp=b'NintendoSDK_movie-20_5_29')
        self.assertEqual(pg.main_modules(self.dir, ['main', 'sdk'], hooks={'g'}), {})   # sdk has f, the host g (GLSLC and nn::pcm under Super Mario Galaxy 2)

    def test_gpu_drivers_and_rtld_stay_out(self):
        self.module('main', ['eglGetDisplay', 'rtld_f'])
        self.module('rtld', exports=['rtld_f'])
        self.module('sdk')
        self.module('subsdk1', exports=['eglGetDisplay'], comp=b'NintendoSDK_OpenGL-20_5_29')
        self.assertEqual(pg.main_modules(self.dir, ['main', 'sdk'], hooks=set()), {})

    def test_no_other_module_reads_nothing(self):   # the common case: a profile that lists every module, read no further than the first bytes
        (self.dir / 'main').write_bytes(b'NSO0'); (self.dir / 'main.npdm').write_bytes(b'META')
        self.assertEqual(pg.main_modules(self.dir, ['main'], hooks=set()), {})

    def test_nro_modules_still_adds_what_an_nro_imports(self):   # Portal's video_nx.nro and the movie module; a symbol another NRO defines needs nothing
        self.module('main'); self.module('sdk')
        self.module('subsdk2', exports=['m'], comp=b'NintendoSDK_movie-20_5_29')
        self.module('subsdk3', exports=['n'], comp=b'NintendoSDK_movie-20_5_29')
        for name, syms in (('a.nro', [('m', False, 1), ('n', False, 1)]), ('b.nro', [('n', True, 1)])):
            self.syms[name] = (name.encode(), syms); (self.dir / name).write_bytes(name.encode())
        nros = {n: self.dir / n for n in ('a.nro', 'b.nro')}
        self.assertEqual(pg.nro_modules(self.dir, nros, ['main', 'sdk'], hooks=set()), {'subsdk2': 'NintendoSDK_movie'})


class Switch2(unittest.TestCase):
    FACTS = {'mods': {'main': {'imports': {pg.HEAP_API}, 'bss': 0, 'far': False}}, 'romfs': {'root': set(), 'exts': {}}, 'sysres': 0}

    def test_pool(self):   # Donkey Kong Bananza's profile: a 9 GB pool, and a heap region that holds it
        keys = pg.guess(dict(self.FACTS, ounce=True), hooks=set())
        self.assertEqual((keys['app_pool'][0], keys['mem_reserve'][0]), ('0x240000000', '0x270000000'))
        self.assertEqual(pg.guess(self.FACTS, hooks=set())['app_pool'][0], '0xCD500000')

    def test_sdk_variant(self):   # nnSdk-Generic_22_2_0 (Fire Emblem Fortune's Weave)
        self.assertEqual(pg.SDK_VERSION.findall(b'NintendoSdk_nnSdk-Generic_22_2_0\0NintendoSDK_nnSdk-16_2_0\0'), [b'22_2_0', b'16_2_0'])



    def test_ounce_in_subsdk(self):   # nnSdk packaged as subsdk0 (Hogwarts Legacy Switch 2)
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            (root / 'main').write_bytes(b'NSO0')
            (root / 'subsdk0').write_bytes(b'NSO0')
            manifest = root / 'romfs_manifest.tsv'
            manifest.write_text('# Empty RomFS\n')
            imgs = {'main': b'', 'subsdk0': b'NintendoSdk_nnSdk-Generic_20_5_7\0spec: Ounce\0'}
            with (mock.patch.object(pg, 'nso', side_effect=lambda p: (imgs[Path(p).name], '', [0, 0, 0], 0)),
                  mock.patch.object(pg.nso_syms, 'dynsyms', return_value=[])):
                facts = pg.facts_of(root, manifest)
            self.assertTrue(facts['ounce'])
            self.assertEqual(pg.guess(facts, hooks=set())['app_pool'][0], '0x240000000')

class AddressRegions(unittest.TestCase):
    """region_findings: the host's region table (DM_REGIONS) of a run with a Switch-sized alias region against the profile's alias region"""
    SYMS = {'_ZN2nn3mem17StandardAllocator10InitializeEPvmb': (0x1000, 0x100), '_ZN2nn2os21AllocateAddressRegionEPmm': (0x2000, 0x40)}
    HEAD = '# alias region 0x1000000000; offset\tsize\twho\tmapped\tfirst opened\tend\tvia\n'

    def test_demangle(self):
        self.assertEqual(pg.demangle('_ZN2nn3mem17StandardAllocator10InitializeEPvmb'), 'nn::mem::StandardAllocator::Initialize')
        self.assertEqual(pg.demangle('memcpy'), 'memcpy')

    def test_fits(self):
        t = self.HEAD + '0x4000000\t0x100000000\tmain+0x10\t0x60000000\t0\t0x100000000\t0x1010\n0x104000000\t0x1000000\tmain+0x20\t0\t-\t-\t0x2010\n'
        f = pg.region_findings(t, 0x118000000, self.SYMS)
        self.assertEqual(len(f), 2, f)   # the 16 MB region is under the 256 MB listed, but counts for the reach
        self.assertIn('through nn::mem::StandardAllocator::Initialize', f[0][1])
        self.assertEqual(f[1], (False, "in its first 15 s in nnMain the game's regions reach alias +4.08 GB, within the profile's 4.38 GB alias region (what it takes later in play is not measured here)"))
        self.assertIn('returning to main+0x10', f[0][1])

    def test_standard_allocator_regions_the_host_caps(self):
        # alone: the host's cap makes it fit (not red); with 1.5 GB of regions made after it (Absolum's .NET garbage collector): red, with the stdalloc_cap value that leaves them room
        alone = self.HEAD + '0x4000000\t0x300000000\tmain+0x10\t0x60000000\t0\t0x300000000\t0x1010\n'
        f = pg.region_findings(alone, 0x110000000, self.SYMS)
        self.assertFalse(any(red for red, _ in f), f)
        self.assertIn('on the iPhone layout the host gives it 3.94 GB', f[0][1])
        self.assertIn('only by StandardAllocator regions, which the host makes fit', f[-1][1])
        later = alone + '0x304000000\t0x60000000\tmain+0x40\t0x40000000\t0\t0x60000000\t0x2010\n'
        red, text = pg.region_findings(later, 0x118000000, self.SYMS)[-1]
        self.assertTrue(red)
        # the value leaves them room and the host's own 256 MB for what the run did not see: 4.38 - 0.06 - 1.5 - 0.25 GB (Absolum: 2.56 GB, between the 2.5 and 2.72 GB that both play)
        self.assertIn('the regions made after the one returning to main+0x10 take 1.50 GB, more than the 0.25 GB the host leaves them: stdalloc_cap 0xa4000000 (2.56 GB)', text)
        self.assertNotIn('main+0x40 takes', text)   # it fits once the region before it is capped
        self.assertEqual(pg.stdalloc_cap_needed(pg.region_rows(later, self.SYMS), 0x118000000), 0xa4000000)
        self.assertIsNone(pg.stdalloc_cap_needed(pg.region_rows(alone, self.SYMS), 0x110000000))   # the host's own cap does

    def test_the_profiles_stdalloc_cap(self):
        later = (self.HEAD + '0x4000000\t0xa00000000\tmain+0x10\t0x60000000\t0\t0xa00000000\t0x1010\n'
                 '0xa04000000\t0x60000000\tmain+0x40\t0x40000000\t0\t0x60000000\t0x2010\n')
        f = pg.region_findings(later, 0x118000000, self.SYMS, cap=0xa0000000)   # Absolum's 2.5 GB
        self.assertFalse(any(red for red, _ in f), f)
        self.assertIn("the profile's stdalloc_cap gives it 2.50 GB, which leaves the 1.50 GB of regions made after it room", f[0][1])
        red, text = pg.region_findings(later, 0x118000000, self.SYMS, cap=0xc0000000)[-1]
        self.assertTrue(red); self.assertIn("the profile's stdalloc_cap 0xc0000000 leaves the 1.50 GB of regions made after the one returning to main+0x10 too little room: stdalloc_cap 0xa4000000", text)

    def test_no_room_at_all(self):
        t = (self.HEAD + '0x4000000\t0x300000000\tmain+0x10\t0x60000000\t0\t0x300000000\t0x1010\n'
             '0x304000000\t0xe0000000\tmain+0x40\t0\t-\t-\t0x2010\n')
        red, text = pg.region_findings(t, 0x118000000, self.SYMS)[-1]
        self.assertTrue(red); self.assertIn('take 3.50 GB, which leaves it no room', text)
        self.assertIsNone(pg.stdalloc_cap_needed(pg.region_rows(t, self.SYMS), 0x118000000))

    def test_a_region_too_big_by_itself(self):
        # the game's own allocator through AllocateAddressRegion (Smash's engine): red, and it does not count as room the StandardAllocator region must leave
        t = (self.HEAD + '0x4000000\t0x300000000\tmain+0x10\t0x60000000\t0\t0x300000000\t0x1010\n'
             '0x304000000\t0xf80000000\tmain+0x30\t0x70000000\t0\t0xf7f210000\t0x2010\n')
        red, text = pg.region_findings(t, 0x118000000, self.SYMS)[-1]
        self.assertTrue(red and text.startswith('in its first 15 s in nnMain'), text)
        self.assertIn('the request returning to main+0x30 takes 62.00 GB through nn::os::AllocateAddressRegion: a smaller one works only if its allocator places nothing by fixed offsets', text)
        self.assertNotIn('stdalloc_cap', text)

    def test_together_too_big(self):
        t = self.HEAD + '0x4000000\t0xc0000000\tmain+0x30\t0\t-\t-\t0x2010\n0xc4000000\t0x80000000\tmain+0x50\t0\t-\t-\t0x2010\n'
        red, text = pg.region_findings(t, 0x118000000, self.SYMS)[-1]
        self.assertTrue(red); self.assertIn('no single region is too big, but together they need more room', text)

    def test_no_table(self):
        self.assertEqual(pg.region_findings('', 0x118000000), [])


class Ue3OodlePackages(unittest.TestCase):
    @staticmethod
    def pkg(blocks, block=0x40, wide=False):
        raw = sum(u for _, u in blocks)
        comp = sum(len(s) for s, _ in blocks)
        head = (pg.UE3_TAG + bytes(4) if wide else pg.UE3_TAG) + struct.pack('<QQQ' if wide else '<III', block, comp, raw)
        table = b''.join(struct.pack('<QQ' if wide else '<II', len(s), u) for s, u in blocks)
        return pg.UE3_TAG + struct.pack('<HH', 864, 0x80e3) + b'summary.' + head + table + b''.join(s for s, _ in blocks)

    def test_detects_narrow_and_wide_oodle_chunks(self):
        for wide in (False, True):
            with self.subTest(wide=wide):
                self.assertTrue(pg.ue3_oodle_package(self.pkg([(b'\x8c\x0a' + b'x' * 10, 0x40), (b'\x8c\x0a' + b'y' * 10, 0x20)], wide=wide)))
                z = zlib.compressobj(wbits=10)
                zblk = z.compress(b'TweakvarMap' * 8) + z.flush()
                self.assertFalse(pg.ue3_oodle_package(self.pkg([(zblk, 88)], block=512, wide=wide)))
                # A stored uncompressed block whose first byte happens to be 0x8c is not Oodle.
                self.assertFalse(pg.ue3_oodle_package(self.pkg([(b'\x8c' + b'raw' * 5, 16)], wide=wide)))

    def test_rejects_non_ue3_and_truncated_headers(self):
        self.assertFalse(pg.ue3_oodle_package(pg.UE3_TAG + b'\0'))
        self.assertFalse(pg.ue3_oodle_package(pg.UE3_TAG + struct.pack('<i', -7)))
        self.assertFalse(pg.ue3_oodle_package(pg.UE3_TAG + struct.pack('<HH', 864, 0) + pg.UE3_TAG + bytes(4) + struct.pack('<QQQ', 0, 0, 0)))
        self.assertFalse(pg.ue3_oodle_package(pg.UE3_TAG + struct.pack('<HH', 864, 0) + pg.UE3_TAG + bytes(4) + struct.pack('<QQQ', 0x40, 0, 0)))
        wide = self.pkg([(b'\x8c\x0a' + b'x' * 10, 0x40)], wide=True)
        self.assertFalse(pg.ue3_oodle_package(wide[:28]))


class HeaderReads(unittest.TestCase):
    def test_short_reads_and_eof(self):
        class ShortStream:
            def __init__(self, data): self._d = data; self._i = 0
            def read(self, n):
                chunk = self._d[self._i:self._i + min(n, 3)]
                self._i += len(chunk)
                return chunk
        self.assertEqual(pg._read_exact(ShortStream(b'0123456789abcdef'), 10), b'0123456789')
        self.assertEqual(pg._read_exact(ShortStream(b'short'), 32), b'short')
        self.assertEqual(pg._read_exact(ShortStream(b''), 32), b'')



class DynamicVulkan(unittest.TestCase):
    def test_direct_vulkan_loader_with_egl_is_vulkan_not_gl(self):
        egl_loader = {'vkGetInstanceProcAddr', 'eglCreateWindowSurface'}
        base = b'\0vkCreateInstance\0vkCreateDevice\0'
        for draw in pg.VK_DRAW_CMDS:
            with self.subTest(draw=draw):
                img = base + b'vkCreateGraphicsPipelines\0' + draw
                self.assertTrue(pg.named_vulkan(img, egl_loader))
                self.assertTrue(pg.named_vulkan(img, egl_loader | {pg.RO_LOOKUP}))
        # MARVEL Cosmic Invasion: imports vkGetInstanceProcAddr, EGL, and nn::ro::LookupSymbol (for its EOS NRO).
        mci_imports = egl_loader | {pg.RO_LOOKUP}
        mci_src = pg.shader_sources(mci_imports, 0, [], 0, 0, gl_names=2, vk_named=True)
        self.assertEqual(mci_src['graphics'][0], 'vulkan')
        self.assertIn('vkGetInstanceProcAddr', mci_src['graphics'][1])
        self.assertNotIn('nn::ro', mci_src['graphics'][1])
        self.assertTrue(mci_src['vk_capture'][0])
        # Balatro control: unused SDL loader with EGL names no pipeline+draw pair and stays on OpenGL.
        for non_renderer in (b'\0vkGetInstanceProcAddr\0', base, base + b'vkCreateGraphicsPipelines\0', base + b'vkCmdDraw\0'):
            with self.subTest(non_renderer=non_renderer):
                self.assertFalse(pg.named_vulkan(non_renderer, egl_loader))
        self.assertEqual(pg.shader_sources(egl_loader, 0, [], 0, 0, gl_names=2, vk_named=False)['graphics'][0], 'gl')
        # RenderDragon through nn::ro (Minecraft) still requires the vkGetInstanceProcAddr string and reports nn::ro.
        self.assertTrue(pg.named_vulkan(b'\0vkGetInstanceProcAddr' + base, {pg.RO_LOOKUP}))
        self.assertFalse(pg.named_vulkan(base, {pg.RO_LOOKUP}))
        self.assertIn('nn::ro::LookupSymbol', pg.shader_sources({pg.RO_LOOKUP}, 0, [], 1, 0, vk_named=True)['graphics'][1])
        # Static Vulkan imports stay on the vk-count path, and NVN in main or NROs keeps precedence over named Vulkan.
        full = base + b'vkCreateGraphicsPipelines\0vkCmdDrawIndexed\0'
        self.assertFalse(pg.named_vulkan(full, egl_loader | {'vkQueueSubmit'}))
        self.assertEqual(pg.shader_sources(egl_loader, 0, [], 0, 0, gl_names=2, vk_named=True, nro_imports=frozenset({'nvnBootstrapLoader'}))['graphics'][0], 'nvn')
        self.assertEqual(pg.shader_sources(egl_loader | {'nvnBootstrapLoader'}, 0, [], 0, 0, gl_names=2, vk_named=True)['graphics'][0], 'gl')

    def test_build_sources_skips_vk_scan_when_nvn_is_imported(self):
        img = b'\0vkCreateInstance\0vkCreateDevice\0vkCreateGraphicsPipelines\0vkCmdDraw\0glShaderSource\0'
        imports = [('nvnBootstrapLoader', False, 1), ('eglCreateWindowSurface', False, 1), ('vkGetInstanceProcAddr', False, 1)]
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            exefs, romfs = root / 'ExeFS', root / 'RomFS'
            exefs.mkdir(); romfs.mkdir()
            (exefs / 'main').write_bytes(b'NSO0')
            with (mock.patch.object(pg, 'nso', return_value=(img, '', [0, 0, 0], 0)),
                  mock.patch.object(pg.nso_syms, 'dynsyms', return_value=imports),
                  mock.patch.dict(sys.modules, {'vk_shaders': None})):
                src = pg.build_sources(exefs, romfs, ['main'])
            self.assertEqual(src['graphics'][0], 'gl')


if __name__ == '__main__':
    unittest.main()
