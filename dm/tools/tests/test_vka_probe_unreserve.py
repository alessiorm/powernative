"""The guest-buffer remap probe (dm/gfx/vk_android/vka_remap_probe.h) with a mock driver: the span it hands to the driver as the placed address is not its own any more,
whether the placed map succeeds or fails. A mapping another thread was given there in the meantime survives the probe's cleanup; the rest of the reservation is released
(docs/reference/memory.md, A test map's reservation unmapped over another thread's mapping). Needs a C compiler; no driver, no game inputs."""
import shutil
import subprocess
import tempfile
from pathlib import Path
import unittest

REPO = Path(__file__).resolve().parents[3]
CC = shutil.which('cc') or shutil.which('clang') or shutil.which('gcc')

SRC = r'''
#include <vulkan/vulkan_core.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
typedef struct { PFN_vkCreateBuffer vkCreateBuffer; PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements; PFN_vkAllocateMemory vkAllocateMemory;
                 PFN_vkBindBufferMemory vkBindBufferMemory; PFN_vkMapMemory vkMapMemory; PFN_vkUnmapMemory vkUnmapMemory; PFN_vkMapMemory2KHR vkMapMemory2KHR;
                 PFN_vkUnmapMemory2KHR vkUnmapMemory2KHR; PFN_vkDestroyBuffer vkDestroyBuffer; PFN_vkFreeMemory vkFreeMemory; } vka_fns;
static VkBufferUsageFlags vka_guest_usage(int bda) { (void)bda; return VK_BUFFER_USAGE_STORAGE_BUFFER_BIT; }
static uintptr_t res_lo, res_hi;               // the probe's reservation, recorded from its own mmap
static struct { uintptr_t lo, hi; } unmapped[8]; static int n_unmapped;   // the probe's munmap calls
static void *record_mmap(void *a, size_t n, int prot, int fl, int fd, off_t o) {
    void *p = mmap(a, n, prot, fl, fd, o);
    if (prot == PROT_NONE && p != MAP_FAILED) { res_lo = (uintptr_t)p; res_hi = (uintptr_t)p + n; }
    return p;
}
static int record_munmap(void *a, size_t n) {
    if (n_unmapped < 8) { unmapped[n_unmapped].lo = (uintptr_t)a; unmapped[n_unmapped].hi = (uintptr_t)a + n; n_unmapped++; }
    return munmap(a, n);
}
#define mmap(a, b, c, d, e, f) record_mmap(a, b, c, d, e, f)
#define munmap(a, b) record_munmap(a, b)
#include "vka_remap_probe.h"
#undef mmap
#undef munmap

#define SIZE 65536
static unsigned char store[SIZE];             // the allocation's bytes, as an ordinary map shows them
static void *placed_at; static int fail_map;   // where the placed map went; 1: the placed map fails after dropping the range
static void *other;                            // what "another thread" was given in the hole

static void other_thread_takes(void *at) {     // another thread's mmap(NULL) given the hole: here at that exact address (MAP_FIXED: the test runs on one thread, the hole is free)
    other = mmap(at, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (other != at) { printf("FAIL could not take the hole (%p, %s)\n", other, strerror(errno)); other = NULL; return; }
    memset(other, 0x5a, SIZE);
}
static VKAPI_ATTR VkResult VKAPI_CALL cb(VkDevice d, const VkBufferCreateInfo *i, const VkAllocationCallbacks *a, VkBuffer *b) { (void)d; (void)i; (void)a; *b = (VkBuffer)(uintptr_t)1; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL req(VkDevice d, VkBuffer b, VkMemoryRequirements *r) { (void)d; (void)b; r->size = SIZE; r->alignment = 4096; r->memoryTypeBits = 1; }
static VKAPI_ATTR VkResult VKAPI_CALL alloc(VkDevice d, const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *a, VkDeviceMemory *m) { (void)d; (void)i; (void)a; *m = (VkDeviceMemory)(uintptr_t)2; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL bind(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) { (void)d; (void)b; (void)m; (void)o; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL map(VkDevice d, VkDeviceMemory m, VkDeviceSize o, VkDeviceSize s, VkMemoryMapFlags f, void **p) { (void)d; (void)m; (void)o; (void)s; (void)f; *p = store; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL unmap(VkDevice d, VkDeviceMemory m) { (void)d; (void)m; }
static VKAPI_ATTR VkResult VKAPI_CALL map2(VkDevice d, const VkMemoryMapInfoKHR *i, void **p) {
    (void)d; const VkMemoryMapPlacedInfoEXT *pi = i->pNext; void *at = pi->pPlacedAddress;
    if (fail_map) {   // a MAP_FIXED that fails after the kernel dropped the old mapping, and the hole is given away before the probe cleans up
        munmap(at, SIZE); other_thread_takes(at); return VK_ERROR_MEMORY_MAP_FAILED;
    }
    void *q = mmap(at, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (q != at) return VK_ERROR_MEMORY_MAP_FAILED;
    memcpy(q, store, SIZE); placed_at = q; *p = q; return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL unmap2(VkDevice d, const VkMemoryUnmapInfoKHR *i) {
    (void)d; (void)i; memcpy(store, placed_at, SIZE);
    munmap(placed_at, SIZE); other_thread_takes(placed_at);   // (without VK_MEMORY_UNMAP_RESERVE_BIT_EXT the range is free, and given away)
    return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL dbuf(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) { (void)d; (void)b; (void)a; }
static VKAPI_ATTR void VKAPI_CALL dmem(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) { (void)d; (void)m; (void)a; }

// bytes of [lo, hi) the probe's munmap calls covered
static uintptr_t unmapped_in(uintptr_t lo, uintptr_t hi) {
    uintptr_t n = 0;
    for (int i = 0; i < n_unmapped; i++) {
        uintptr_t a = unmapped[i].lo > lo ? unmapped[i].lo : lo, b = unmapped[i].hi < hi ? unmapped[i].hi : hi;
        if (a < b) n += b - a;
    }
    return n;
}

static int run(int fail) {
    vka_fns f = {cb, req, alloc, bind, map, unmap, map2, unmap2, dbuf, dmem};
    fail_map = fail; other = NULL; placed_at = NULL; res_lo = res_hi = 0; n_unmapped = 0;
    char why[160]; int ok = vka_guest_remap_probe(&f, (VkDevice)(uintptr_t)3, 0, 0, 1 << 20, why, sizeof why);
    printf("%s: %s\n", fail ? "failed map" : "placed map", why);
    if (ok != !fail) { printf("FAIL probe result %d\n", ok); return 1; }
    if (!other) { printf("FAIL nothing took the hole\n"); return 1; }
    uintptr_t o = (uintptr_t)other;
    if (res_hi - res_lo != SIZE + (1u << 20) || o < res_lo || o + SIZE > res_hi) {   // (the buffer's size plus the alignment, around the placed address)
        printf("FAIL the probe's reservation was not recorded (%#lx-%#lx)\n", (unsigned long)res_lo, (unsigned long)res_hi); return 1;
    }
    // the other thread's mapping is left alone, the rest of the reservation is released (the span is page-aligned, so no rounding)
    if (unmapped_in(o, o + SIZE)) { printf("FAIL the other thread's mapping at %p was unmapped by the probe\n", other); return 1; }
    if (((volatile unsigned char *)other)[0] != 0x5a || ((volatile unsigned char *)other)[SIZE - 1] != 0x5a) { printf("FAIL the other thread's mapping lost its bytes\n"); return 1; }
    munmap(other, SIZE);
    uintptr_t below = unmapped_in(res_lo, o), above = unmapped_in(o + SIZE, res_hi);
    if (below != o - res_lo || above != res_hi - o - SIZE) {
        printf("FAIL reservation left mapped (%#lx of %#lx bytes below, %#lx of %#lx above)\n", (unsigned long)below, (unsigned long)(o - res_lo), (unsigned long)above, (unsigned long)(res_hi - o - SIZE));
        return 1;
    }
    return 0;
}
int main(void) { int bad = run(0) | run(1); puts(bad ? "FAIL" : "PASS"); return bad; }
'''


VK_INCLUDE = REPO / 'dm/third_party/vulkan-headers/include'


@unittest.skipUnless(CC, 'needs a C compiler')
class ProbeUnreserve(unittest.TestCase):
    def test_hole_given_away_survives(self):
        cc = CC
        assert cc is not None
        with tempfile.TemporaryDirectory() as td:
            c, exe = Path(td) / 't.c', Path(td) / 't'
            c.write_text(SRC)
            inc = ['-I', str(REPO / 'dm/gfx/vk_android'), '-I', str(VK_INCLUDE)]
            b = subprocess.run([cc, '-std=gnu11', '-Wall', '-Werror', *inc, str(c), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(b.returncode, 0, b.stdout + b.stderr)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('PASS', r.stdout)


if __name__ == '__main__':
    unittest.main()
