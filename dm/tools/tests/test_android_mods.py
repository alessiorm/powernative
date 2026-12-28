"""Mods (android/app/.../Mods.java: the data mods' folders, the zip import and the RomFS overlay line) on the JVM, and the launcher wiring: the profile key, the row, the picker result, the start's overlay."""
import shutil
import sys
import zipfile
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
SRC = REPO / 'android/app/src/main/java/dev/nxnative/android'
TEST = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/ModsJvmTest.java'
GRADLE = REPO / 'android/app/build.gradle'


class Mods(unittest.TestCase):
    def test_data_package(self):
        with tempfile.TemporaryDirectory() as tmp:
            src, dst = Path(tmp) / 'omega.zip', Path(tmp) / 'output'
            with zipfile.ZipFile(src, 'w') as archive:
                for path in ('romfs/Course/a', 'romfs/UI/cmn/menu.sarc', 'exefs/main', '0100000000010000/romfs/Kart/b'):
                    archive.writestr('release/' + path, b'fixture')
            subprocess.run([sys.executable, REPO / 'scripts/mod_data.py', '--game', '0100152000022000',
                            '--recipe', 'omega', src, dst], check=True, capture_output=True)
            with zipfile.ZipFile(dst / 'omega-01.zip') as archive:
                self.assertEqual(archive.namelist(), ['romfs/.omega-data', 'romfs/Course/a'])
                self.assertEqual(archive.read('romfs/Course/a'), b'fixture')

    def test_wiring(self):
        self.assertIn("modsOf(g)", GRADLE.read_text(encoding='utf-8'))
        self.assertIn('p.mods = c.length > 31', (SRC / 'Profile.java').read_text(encoding='utf-8'))
        self.assertIn('ModsUi.row(a, g, ModsUi.used(a, id) ? options::add : row -> rare.accept(GAME, row), again)', (SRC / 'GameSettings.java').read_text(encoding='utf-8'), 'every game; under More until it has one')
        self.assertIn('ModsUi.documentResult(this, request, data.getData())', (SRC / 'MainActivity.java').read_text(encoding='utf-8'))
        launch = (SRC / 'GameActivity.java').read_text(encoding='utf-8')
        service = (REPO / 'android/app/src/ondevice/java/dev/nxnative/android/LayerService.java').read_text()
        receiver = launch.split('if (modShadersDialog != dialog', 1)[1].split('modShaderOverlay = overlay', 1)[0]
        self.assertLess(receiver.index('status == LayerService.MOD_PROGRESS'), receiver.index('if (code)'))
        self.assertIn('return;', receiver.split('bar.setProgress(percent)', 1)[1].split('if (code)', 1)[0])
        self.assertIn('reply.send(MOD_PROGRESS, data)', service)
        self.assertIn('result.putBoolean(MOD_SHADER_FAILED, shaders)', service)
        self.assertIn('data.getBoolean(LayerService.MOD_SHADER_FAILED)', launch)
        self.assertIn('Mods.Layers modLayers = ModsUi.layers(this, id, pack.builds);', launch)
        self.assertIn('Mods.addTo(env, mods);', launch)
        self.assertIn('modLayers.addDlc(env);', launch)
        self.assertLess(launch.index('prepareModShaders(id, packDir, game, ModsUi.layers(this, id, pack.builds))'), launch.index('Native.start(args,'))
        self.assertIn('mods.equals(modShaderOverlay)', launch)
        self.assertIn('DM_VK_MOD_SHLIB=', launch)
        self.assertIn('\nmods\t1\n', (REPO / 'dm/games/0100152000022000/game.tsv').read_text(encoding='utf-8'))
        self.assertIn('\nmods\t1\n', (REPO / 'dm/games/0400A3A01EE4C000/game.tsv').read_text(encoding='utf-8'))

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
    def test_jvm(self):
        with tempfile.TemporaryDirectory(prefix='mods_') as tmp:
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', tmp, *(str(SRC / (name + '.java')) for name in ('Mods', 'ModProgress', 'ModPort', 'Sarc', 'Msbt', 'Bntx', 'ModArchive', 'Zstd')), str(TEST)], check=True, capture_output=True, text=True)
            r = subprocess.run(['java', '-cp', tmp, 'dev.nxnative.android.ModsJvmTest', str(REPO / 'dm/games')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
