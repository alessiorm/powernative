"""Exercise the actual frame-boundary writer and per-thread reader with a launch default."""
import subprocess
import tempfile
import unittest
from pathlib import Path

VK = Path(__file__).resolve().parents[2] / "gfx/vk_android"


class LiveSettings(unittest.TestCase):
    def test_apply_and_clear(self):
        header = (VK / "vka.h").read_text()
        ctl = (VK / "vka_ctl.c").read_text()
        code = """
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include <pthread.h>
#include <assert.h>
#define VLOG(...) ((void)0)
#define VRED(...) ((void)0)
#define nxhost_framegen_set(...) ((void)0)
#define nxhost_framegen_quality(...) ((void)0)
uint64_t vka_frame(void) { return 1; }
"""
        code += header[header.index("typedef struct { _Atomic uint32_t gen;"):header.index("static inline VkCommandBufferResetFlags")]
        code += header[header.index("int vka_env_str("):header.index("\n", header.index("#define VKA_ENV_STR"))]
        code += "\n" + ctl[ctl.index("_Atomic uint32_t vka_env_gen"):ctl.index("void vka_ctl_sub(")]
        code += """
#define KEY "DM_VK_SWAP_RB"
static const char *read_key(void) { return VKA_ENV_STR(KEY); }
static int number(void) { return VKA_ENV(KEY, 9); }
static void *change(void *arg) {
    dm_gfx_ctl_env(KEY, "2");
    apply();
    assert(!strcmp(read_key(), "2"));
    return NULL;
}
int main(void) {
    setenv(KEY, "1", 1);
    const char *old = read_key();
    assert(number() == 1);
    pthread_t writer;
    assert(!pthread_create(&writer, NULL, change, NULL));
    assert(!pthread_join(writer, NULL));
    assert(!strcmp(old, "1"));
    assert(!strcmp(read_key(), "2") && number() == 2);
    assert(!strcmp(getenv(KEY), "1"));
    dm_gfx_ctl_env(KEY, "");
    assert(!strcmp(read_key(), "2"));
    apply();
    assert(!read_key() && number() == 9);
    assert(!strcmp(getenv(KEY), "1"));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "settings"
            subprocess.run(["cc", "-std=gnu11", "-pthread", "-x", "c", "-", "-o", exe],
                           input=code, text=True, check=True, timeout=30)
            subprocess.run([exe], check=True, timeout=30)
