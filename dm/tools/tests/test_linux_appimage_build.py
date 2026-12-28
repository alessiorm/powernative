#!/usr/bin/env python3
"""linux/appimage/build-appimage.sh stops when a step fails instead of going on with what an earlier run left: a host in linux/build/catalog (other games, other
source) when the host build fails, an AppImage of the same version when appimagetool fails.
The real script runs in a stand-in tree with such a file already there."""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
if sys.platform != 'linux': raise unittest.SkipTest('a Linux tool')
GAME = '0400C3F00006E000'
SCRIPT = (REPO / 'linux/appimage/build-appimage.sh').read_text()


class FailedHostBuild(unittest.TestCase):
    def test_an_earlier_host_is_not_packed(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            (root / 'linux/appimage').mkdir(parents=True); (root / 'linux/build/catalog').mkdir(parents=True)
            shutil.copy(REPO / 'linux/appimage/build-appimage.sh', root / 'linux/appimage/build-appimage.sh')
            (root / 'linux/build/catalog/nxhost').write_text('an earlier build\n')
            build = root / 'linux/build.sh'; build.write_text('#!/bin/sh\necho "the host build failed"\nexit 1\n'); build.chmod(0o755)
            r = subprocess.run(['sh', str(root / 'linux/appimage/build-appimage.sh'), GAME], capture_output=True, text=True, timeout=60)
            self.assertNotEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('the host build failed', r.stdout)   # the build's own words reach the caller
            out = root / 'linux/build/appimage'
            self.assertFalse((out / 'AppDir/usr/bin/nxhost').exists())
            self.assertEqual(list(out.glob('*.AppImage')), [])


class Appimagetool(unittest.TestCase):
    """The script up to appimagetool, in a tree with the files it copies and stand-ins for the programs it runs: the host build, rsvg-convert, the fonts' Python, and
    sha256sum, which answers the pin written in a stand-in download (so nothing is downloaded)"""
    def run_script(self, tool):
        with tempfile.TemporaryDirectory() as d:
            root, bin_ = Path(d) / 'tree', Path(d) / 'bin'; bin_.mkdir()
            for sub in ('linux/appimage', 'linux/tools', 'dm/third_party/fonts'): shutil.copytree(REPO / sub, root / sub)
            for f in ('linux/README.md', 'dm/gfx/vk_android/vka_known_transitions.tsv'):
                (root / f).parent.mkdir(parents=True, exist_ok=True); shutil.copy(REPO / f, root / f)
            def program(path, text): path.parent.mkdir(parents=True, exist_ok=True); path.write_text('#!/bin/sh\n' + text); path.chmod(0o755)
            program(root / 'linux/build.sh', 'mkdir -p "$(dirname "$0")/build/catalog" && echo host > "$(dirname "$0")/build/catalog/nxhost"\n')
            (root / 'linux/build/sdl3/out/lib').mkdir(parents=True); (root / 'linux/build/sdl3/out/lib/libSDL3.so.0').write_text('SDL3\n')
            tools = root / 'linux/build/appimage/tools'
            program(tools / 'pyenv/bin/python', 'exit 0\n')
            program(bin_ / 'rsvg-convert', 'while [ $# -gt 1 ]; do shift; done; : > "$1"\n')
            program(bin_ / 'sha256sum', "sed -n 's/^# pin //p'\n")
            pin = dict(re.findall(r'^(\w+)=(\S+)', SCRIPT, re.M))   # the script's pins: APPIMAGETOOL_VERSION, RUNTIME_SHA256, ...
            program(tools / f'appimagetool-{pin["APPIMAGETOOL_VERSION"]}', f'# pin {pin["APPIMAGETOOL_SHA256"]}\n{tool}')
            (tools / f'runtime-aarch64-{pin["RUNTIME_VERSION"]}').write_text(f'# pin {pin["RUNTIME_SHA256"]}\n')
            image = root / 'linux/build/appimage/BananaNative-dev-aarch64.AppImage'; image.write_text('an earlier image\n')
            r = subprocess.run(['sh', str(root / 'linux/appimage/build-appimage.sh'), GAME], capture_output=True, text=True, timeout=60,
                               env={**os.environ, 'PATH': f'{bin_}:{os.environ["PATH"]}', 'NX_NO_FFMPEG': '1', 'GIT_CEILING_DIRECTORIES': d})
            return r, image.read_text(), sorted(p.name for p in image.parent.glob('*.AppImage*'))

    def test_a_failure_does_not_pass_an_earlier_image_for_a_new_one(self):
        r, image, names = self.run_script('echo "appimagetool: no space left"\nexit 1\n')
        self.assertNotEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('appimagetool: no space left', r.stdout)   # the tool's own words reach the caller
        self.assertEqual((image, names), ('an earlier image\n', ['BananaNative-dev-aarch64.AppImage']))   # (kept as it was, and nothing half written beside it)

    def test_a_new_image_replaces_the_earlier_one(self):
        r, image, names = self.run_script('for a; do o=$a; done; echo "a new image" > "$o"\n')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual((image, names), ('a new image\n', ['BananaNative-dev-aarch64.AppImage']))


if __name__ == '__main__':
    unittest.main()
