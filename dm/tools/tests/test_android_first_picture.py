"""Exercise the Android present counter without a device or Vulkan driver."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


class FirstPicture(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
    def test_only_a_successful_game_present_releases_loading(self):
        vk = Path(__file__).resolve().parents[2] / 'gfx/vk_android'
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            shutil.copy(vk / 'vka_fps.c', work)
            (work / 'vka.h').write_text('''
#include <stdint.h>
#include <stdatomic.h>
#define VLOG(...) ((void)0)
static uint64_t clock_ns = 1;
uint64_t now_ns(void) { return clock_ns; }
uint64_t vka_frame(void) { return 0; }
double mtl_gpu_ms(uint64_t f) { return -1; }
''')
            (work / 'test.c').write_text('''
#include <assert.h>
#include "vka_fps.c"
int main(void) {
    float fps[2];
    assert(!nxhost_has_picture());
    vka_fps_note(0, 0);
    vka_fps_note(1, 1);
    assert(!nxhost_has_picture());
    vka_fps_note(1, 0);
    assert(nxhost_has_picture() && !nxhost_fps(fps, 2));
    clock_ns += 1000000000;
    vka_fps_note(1, 0);
    assert(nxhost_fps(fps, 2));
    clock_ns += 3000000000ULL;
    vka_fps_note(0, 0);
    assert(!nxhost_fps(fps, 2) && nxhost_has_picture());
}
''')
            subprocess.run(['cc', '-std=c11', '-D__ANDROID__', '-I', str(vk),
                            'test.c', '-o', 'test'], cwd=work, check=True)
            subprocess.run(['./test'], cwd=work, check=True)
