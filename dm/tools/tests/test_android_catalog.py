"""One native catalog per APK and lossless shader table transport."""
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
APP = ROOT / 'android/app'
HOST = ROOT / 'android/host'
GAMES = next(line.split('=', 1)[1].split(',') for line in (APP / 'gradle.properties').read_text().splitlines() if line.startswith('nxGames='))


class Catalog(unittest.TestCase):
    def test_readmes(self):
        for path in (ROOT / 'README.md', ROOT / '.github/README.md'):
            visible, rest = path.read_text(encoding='utf-8').split('<details>', 1)
            for section, prefix in ((visible, '04'), (rest.split('</details>')[0], '01')):
                ids = re.findall(r'dm/games/([0-9A-F]{16})/README.md', section)
                self.assertCountEqual(ids, [g for g in GAMES if g.startswith(prefix)])

    @unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
    def test_selection(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            subprocess.run([sys.executable, HOST / 'catalog.py', ','.join(GAMES), d], check=True)
            test = root / 'check.c'
            recipes = [g for g in GAMES if (ROOT / 'dm/games' / g / 'vk_prewarm.tsv').is_file()]
            expected = ' || '.join(f'!strcmp(DM_GAME_ID, "{g}")' for g in recipes) or '0'
            test.write_text(r'''
#include <assert.h>
#include "catalog.c"
#include "vk_prewarm_seed.h"
int main(void) {
    assert(!nxhost_select("missing", 0));
    for (size_t i = 0; i < sizeof catalog / sizeof *catalog; i++) {
        dm_selected = NULL; // model a fresh game process
        const dm_profile_t *row = &catalog[i];
        assert(nxhost_select(row->title, row->program));
        assert(dm_selected == row);
        assert(!strcmp(dm_catalog_program(row->program), DM_GAME_NAME));
        assert(!nxhost_select(row->title, -1));
        if (strcmp(row->title, catalog[0].title)) assert(!nxhost_select(catalog[0].title, 0));
        assert(dm_selected == row);
        const char *modules[] = DM_GAME_MODULES;
        assert(DM_GAME_NMOD && modules[DM_GAME_NMOD - 1]);
        const struct { const char *build, *version; } versions[] = {DM_GAME_DISPLAY_VERSIONS};
        assert(versions[0].build && versions[0].version);
        if (!strcmp(DM_GAME_ID, "0400C3F00006E000")) assert(!strcmp(versions[1].version, "1.9.0"));
        if (!row->multi) assert(!dm_catalog_program(1));
        assert(dm_vk_prewarm_seed && dm_vk_prewarm_compute && dm_vk_graphics);
        for (size_t j = 0; j < dm_vk_graphics_count; ++j) {
            unsigned sample = dm_vk_graphics[17*j+16] & 15;
            assert(sample && !(sample & (sample-1)));
        }
        assert(dm_vk_compute_first <= dm_vk_prewarm_compute_count);
        assert(dm_vk_compute_builds);
#ifdef DM_VK_BUILD_RECIPES
        int recipes = EXPECT_RECIPES;
        assert(!!dm_vk_recipes_len == recipes && !!dm_vk_recipes == recipes);
        assert(!!dm_vk_recipe_module_count == recipes && !!dm_vk_recipe_modules == recipes);
#endif
    }
}
'''.replace('EXPECT_RECIPES', expected))
            subprocess.run(['cc', '-std=c11', '-Werror', '-I', HOST, '-I', d, test, '-o', root / 'check'], check=True)
            subprocess.run([root / 'check'], check=True)

    def test_key_one_profile_sets(self):   # a profile macro only some profiles write takes the host's default in the others' rows (catalog.py defaults)
        with tempfile.TemporaryDirectory() as d:
            subprocess.run([sys.executable, HOST / 'catalog.py', '040074F013262001,0400486024DEC000', d], check=True)   # xfb_gs on / no row
            head = (Path(d) / 'game_profile.h').read_text(encoding='utf-8')
            self.assertIn('#define DM_GAME_XFB_GS (dm_selected->p_xfb_gs)', head)
            for m in ('FG_MV', 'FG_UI_SRC', 'FG_UI_ALPHA'):   # Native FG's rows: XC3 writes them, OoT takes vka_fgprof.c's defaults
                self.assertIn(f'#define DM_GAME_{m} (dm_selected->p_{m.lower()})', head)
            rows = re.findall(r'^    \{"([0-9A-F]{16})".*\},$', (Path(d) / 'catalog.inc').read_text(encoding='utf-8'), re.M)
            self.assertEqual(rows, ['040074F013262001', '0400486024DEC000'])

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'needs a JDK')
    def test_table_round_trip(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            src, dst = root / 'source.zip', root / 'tools.zip'
            with zipfile.ZipFile(src, 'w') as archive:
                prefix = 'dm/games/01004D300C5AE000/'
                rows = [f'x.bin\t{i}\tvertex\t{i:016x}\t{"a" * 300}/{i}\n' for i in (0, 1, 200)]
                archive.writestr(prefix + 'shader_map.tsv', '# test\r\n' + ''.join(rows) + 'no newline')
                archive.writestr(prefix + 'shader_pairs.tsv', '0123456789abcdef\t0123456789abcdef\n')
                archive.writestr('other', 'ordinary')
            subprocess.run([sys.executable, APP / 'tools/compact_profiles.py', src, dst], check=True)
            test = root / 'Check.java'
            test.write_text('''
package dev.nxnative.android;
import java.io.*;
import java.util.*;
import java.util.zip.*;
class Check {
    public static void main(String[] args) throws IOException {
        try (ZipFile src = new ZipFile(args[0]); ZipInputStream in = new ZipInputStream(new FileInputStream(args[1]))) {
            int n = 0;
            for (ZipEntry e; (e = in.getNextEntry()) != null; n++) {
                String name = e.getName();
                ByteArrayOutputStream out = new ByteArrayOutputStream();
                if (name.endsWith(".bnt")) ProfileTables.restore(in, out);
                else in.transferTo(out);
                try (InputStream ref = src.getInputStream(src.getEntry(name.replace(".bnt", "")))) {
                    if (!Arrays.equals(ref.readAllBytes(), out.toByteArray())) throw new AssertionError(name);
                }
            }
            if (n != src.size()) throw new AssertionError();
        }
    }
}
''')
            subprocess.run(['javac', '-d', d, APP / 'src/main/java/dev/nxnative/android/ProfileTables.java', test], check=True)
            subprocess.run(['java', '-cp', d, 'dev.nxnative.android.Check', src, dst], check=True)
