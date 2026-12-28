"""linux/build-ffmpeg.sh names its output only when both libraries are there.

The script printed the out folder and ended with 0 whenever the build command did, also with a library missing: only the `done`
file was left out, and linux/build.sh went on to a link that could not work. The real script runs here in a stand-in tree whose
linux/common.sh gives it a build (nx_run) that makes what the test asks for.
"""
import hashlib, os, shutil, subprocess, tempfile, unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
VER = '0.0.0'
DECODERS = 'h264-aac'   # build-ffmpeg.sh's DEC, as its folder is named


@unittest.skipUnless(shutil.which('sha256sum'), 'the script checks its archive with sha256sum')
class FfmpegBuild(unittest.TestCase):
    def run_script(self, made, earlier=()):
        """The script's (exit status, stdout, key folder) with a build that makes the libraries named in `made`. `earlier`: decoder names of complete builds already there."""
        tmp = Path(tempfile.mkdtemp(prefix='nx-ffmpeg-')); self.addCleanup(shutil.rmtree, tmp, True)
        (tmp / 'linux/build/ffmpeg').mkdir(parents=True)
        shutil.copy(ROOT / 'linux/build-ffmpeg.sh', tmp / 'linux/build-ffmpeg.sh')
        archive = tmp / f'linux/build/ffmpeg/ffmpeg-{VER}.tar.xz'; archive.write_bytes(b'not an archive: nothing unpacks it here')
        sha = hashlib.sha256(archive.read_bytes()).hexdigest()
        key = tmp / f'linux/build/ffmpeg/{VER}-{sha[:12]}-{DECODERS}'
        for dec in earlier:
            old = tmp / f'linux/build/ffmpeg/{VER}-{sha[:12]}{dec}'; (old / 'out/lib').mkdir(parents=True); (old / 'done').touch()
        touch = ' '.join(f"'{key}/out/lib/{name}'" for name in made)
        (tmp / 'linux/common.sh').write_text(f"nx_run() {{ mkdir -p '{key}/out/lib'; for f in {touch}; do : > \"$f\"; done; }}\n")
        r = subprocess.run(['sh', str(tmp / 'linux/build-ffmpeg.sh')], capture_output=True, text=True,
                           env={**os.environ, 'FFMPEG_VER': VER, 'FFMPEG_SHA256': sha})
        return r, key

    def test_both_libraries(self):
        r, key = self.run_script(['libavcodec.a', 'libavutil.a'])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.strip(), f'linux/build/ffmpeg/{key.name}/out')
        self.assertTrue((key / 'done').is_file())

    def test_another_decoder_list_builds_afresh(self):
        # a complete build with H.264 alone (its folder had no decoders in its name) must not stand in for one with AAC
        r, key = self.run_script(['libavcodec.a', 'libavutil.a'], earlier=['', '-h264'])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.strip(), f'linux/build/ffmpeg/{key.name}/out')
        self.assertTrue((key / 'out/lib/libavcodec.a').is_file())

    def test_a_library_missing(self):
        for made, missing in ((['libavcodec.a'], 'libavutil.a'), (['libavutil.a'], 'libavcodec.a'), ([], 'libavcodec.a')):
            with self.subTest(made=made):
                r, key = self.run_script(made)
                self.assertNotEqual(r.returncode, 0)
                self.assertEqual(r.stdout, '', 'no out folder is named for linux/build.sh to link from')
                self.assertIn(f'[RED] linux/build/ffmpeg/{key.name}/out/lib/{missing} is missing', r.stderr)
                self.assertFalse((key / 'done').exists())


if __name__ == '__main__':
    unittest.main()
