"""The Linux host's AAC decoder gives, for each packet, what the movie player takes: also with SBR its configuration does not name.

FFmpeg gives 2048 samples per channel for such a packet; hle_movie.c took 1024 and the rest piled up. dm/host/tests/t_aac_ffmpeg.c
drives dm/host/plat/aac_ffmpeg.c with packets of its own on this computer's libavcodec, with ASan and UBSan.
"""
import shutil, subprocess, tempfile, unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
CC = shutil.which('clang') or shutil.which('cc') or ''
LIBS = ['libavcodec', 'libavutil']
DM_H = '''#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define LOG(...) (fprintf(stderr, __VA_ARGS__), fputc('\\n', stderr))
'''


def flags():
    """The compiler and linker flags of libavcodec, none when it (or pkg-config) is not here."""
    if not CC or not shutil.which('pkg-config'):
        return []
    r = subprocess.run(['pkg-config', '--cflags', '--libs', *LIBS], capture_output=True, text=True)
    return r.stdout.split() if r.returncode == 0 else []


@unittest.skipUnless(flags(), 'needs a C compiler and libavcodec with its headers (pkg-config)')
class LinuxAac(unittest.TestCase):
    def test_packets_give_what_the_player_takes(self):
        with tempfile.TemporaryDirectory(prefix='nx-aac-') as tmp:
            # a stand-in tree: the real files with a dm.h of its own (the host's needs a game's generated headers and an arm64 system)
            host = Path(tmp)
            for name in ('plat/aac_ffmpeg.c', 'aac_asc.h', 'android/aac_android.h', 'android/av_android.h', 'tests/t_aac_ffmpeg.c'):
                (host / name).parent.mkdir(exist_ok=True)
                shutil.copy(ROOT / 'dm/host' / name, host / name)
            (host / 'dm.h').write_text(DM_H)
            exe = host / 't_aac_ffmpeg'
            r = subprocess.run([CC, '-O1', '-g', '-Wall', '-Wno-unused-function', '-fsanitize=address,undefined', '-o', str(exe),
                                't_aac_ffmpeg.c', *flags(), '-lm'], cwd=host / 'tests', capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_the_player_uses_the_same_size(self):
        # the output size it reports and the limit it decodes with
        text = (ROOT / 'dm/host/hle_movie.c').read_text()
        self.assertEqual(text.count('md_aac_samples(d) * d->ch'), 2)
        self.assertIn('return aac_packet_samples(d->rate, d->vhdr[0], d->vhdr_n[0]);', text)


if __name__ == '__main__':
    unittest.main()
