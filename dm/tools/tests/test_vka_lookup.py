"""Exercise the Android segment lookup without a Vulkan device."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class SegmentCache(unittest.TestCase):
    def test_hits_aliases_and_generation(self):
        src = (Path(__file__).resolve().parents[2] / "gfx/vk_android/vka_mem.c").read_text()
        search = src[src.index("static int sg_find"):src.index("static int sg_room")]
        cache = src[src.index("enum { NLC ="):src.index("int vka_addr(")]
        cache = "#define sg_find(a) (searches++, sg_find(a))\n" + cache
        chunks = src[src.index("int vka_mem_chunks("):src.index("// ---------- Pools")]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "lookup"
            subprocess.run(["cc", "-std=gnu11", "-pthread", "-x", "c", "-", "-o", exe],
                           input=PRELUDE + search + cache + chunks + CASES, text=True, check=True)
            subprocess.run([exe], check=True)


PRELUDE = """
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef struct { uintptr_t lo, hi, bda; } seg_t;
static seg_t g_sg[1024];
static int g_nsg;
static _Atomic uint64_t g_sg_gen, g_lkw_rec_ns, g_lkw_oth_ns;
static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
#define mono_ns() 0
#define VKA_ENV(k,d) (d)
#define __builtin_thread_pointer() ((void *)&g_rw)
static int searches, walks, fail_growth;
#define DMSH_GMEM_MAP_ENTRIES 8192
#define VRED_ONCE(...) ((void)0)
static uint64_t vka_mem_gen(void) { return g_sg_gen; }
#define pthread_rwlock_rdlock(p) (walks++, pthread_rwlock_rdlock(p))
#define realloc(p, n) (fail_growth ? NULL : realloc(p, n))
"""

CASES = """
static void check(void) {
    seg_t tmp;
    uintptr_t block = 1u << 16;
    g_nsg = NLC;
    for (int i = 0; i < NLC; i++)
        g_sg[i] = (seg_t){i * block, (i + 1) * block};
    g_sg_gen++;
    for (int pass = 0; pass < 2; pass++) {
        searches = 0;
        for (int i = 0; i < NLC; i++) {
            const seg_t *s = lookup(i * block + 1, &tmp);
            assert(s && s->lo == i * block);
        }
        assert(searches == (pass ? 0 : NLC));
    }

    uintptr_t alias = NLC * block;
    g_nsg = 2;
    g_sg[1] = (seg_t){alias, alias + 32};
    g_sg_gen++;
    searches = 0;
    for (int i = 0; i < 2; i++) {
        assert(lookup(0, &tmp)->lo == 0);
        assert(lookup(alias + 31, &tmp)->lo == alias);
        assert(!lookup(alias + 32, &tmp));
    }
    assert(searches == 3);
    g_sg[1].lo += 32;
    g_sg[1].hi += 32;
    g_sg_gen++;
    assert(!lookup(alias, &tmp));
    assert(lookup(alias + 32, &tmp)->lo == alias + 32);
}
int main(void) {
    check();
    vka_mem_rec_thread();
    check();
    uint64_t lo[3], hi[3], bda[3];
    g_nsg = 3;
    g_sg[0] = (seg_t){0, 4, 17};
    g_sg[1] = (seg_t){4, 8, 0};
    g_sg[2] = (seg_t){8, 12, 19};
    g_sg_gen++;
    walks = 0;
    assert(vka_mem_chunks(lo, hi, bda, 1) == 1 && bda[0] == 17);
    bda[0] = 0;
    assert(vka_mem_chunks(lo, hi, bda, 1) == 1 && bda[0] == 17 && walks == 1);
    fail_growth = 1;
    assert(vka_mem_chunks(lo, hi, bda, 3) == 2 && bda[1] == 19);
    fail_growth = 0;
    assert(vka_mem_chunks(lo, hi, bda, 3) == 2 && walks == 3);
    lo[1] = hi[1] = bda[1] = 0;
    assert(vka_mem_chunks(lo, hi, bda, 3) == 2 && walks == 3);
    assert(lo[1] == 8 && hi[1] == 12 && bda[1] == 19);
    g_sg[2].bda = 23; g_sg_gen++;
    assert(vka_mem_chunks(lo, hi, bda, 3) == 2 && bda[1] == 23 && walks == 4);
    g_rlc_tp = NULL;
    assert(vka_mem_chunks(lo, hi, bda, 3) == 2 && walks == 5);
    free(t_lc);
}
"""
