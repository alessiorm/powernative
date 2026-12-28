"""Exercise the production present slot with a mock Vulkan queue and fence."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


def run_c(case, code):
    """Compile C `code` against the tree's Vulkan headers and run it: its asserts are the test."""
    with tempfile.TemporaryDirectory() as td:
        exe = Path(td) / 'present'
        compiled = subprocess.run(['cc', '-std=gnu11', '-Wall', '-Werror', '-I', str(ROOT / 'dm/third_party/vulkan-headers/include'),
                                   '-x', 'c', '-', '-o', str(exe), '-pthread'], input=code, capture_output=True, text=True)
        case.assertEqual(compiled.returncode, 0, compiled.stderr)
        ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
        case.assertEqual(ran.returncode, 0, ran.stderr)


class PresentSubmission(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_failed_submission_frees_its_slot(self):
        # A failed submission leaves frame k's fence reset: the next wait for slot k must not spin on it, and the acquired image and semaphore are rebuilt
        src = (ROOT / 'dm/gfx/vk_android/vka_present.c').read_text(encoding='utf-8')
        one = src.index('static int present_one(')
        wait = src.index('    if (!g_fr[k].acq) {', one)
        wait = src[wait:src.index('    if (g_fr[k].held)', wait)]
        tail = src.index('    g_fr[k].held = im;', one)
        tail = src[tail:src.index('    if (pr == VK_ERROR_OUT_OF_DATE_KHR)', tail)]
        code = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <vulkan/vulkan_core.h>
static struct { VkFence fence; VkSemaphore acq; void *held; int submitted, stale_acq; } g_fr[1];
static struct { VkDevice dev; } V;
static int fail_create, fail_wait;
static int signalled = 1, waits, swaps = 1, lost, sems = 1, made = 1;
static int vka_hung(void) { return lost; }
static int g_recreate, fail_idle;
static VkResult wait_fences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t t) {
    (void)d; (void)n; (void)f; (void)all; (void)t; assert(++waits < 100); if (fail_wait) return VK_ERROR_OUT_OF_HOST_MEMORY; return signalled ? VK_SUCCESS : VK_TIMEOUT;
}
static void destroy_sem(VkDevice d, VkSemaphore s, const VkAllocationCallbacks *a) { (void)d; (void)a; assert(s == g_fr[0].acq); sems--; }
static VkResult create_sem(VkDevice d, const VkSemaphoreCreateInfo *ci, const VkAllocationCallbacks *a, VkSemaphore *s) {
    (void)d; (void)ci; (void)a; if (fail_create) return VK_ERROR_OUT_OF_HOST_MEMORY; sems++; *s = (VkSemaphore)(uintptr_t)++made; return VK_SUCCESS;
}
static struct { PFN_vkWaitForFences vkWaitForFences; PFN_vkDestroySemaphore vkDestroySemaphore; PFN_vkCreateSemaphore vkCreateSemaphore; } vk = {wait_fences, destroy_sem, create_sem};
#define VRED(...) ((void)0)
#define vka_ctl_shot_done(f) ((void)0)
#define vka_fgt_pr_done(k) ((void)0)
#define vka_tex_drop(im) ((void)0)
#define VRED_ONCE(...) ((void)0)
#define vka_device_lost(what) (lost = 1)
static int swap_destroy(int surface_too) {
    (void)surface_too;
    if (fail_idle) return 0;
    swaps = 0;
    if (g_fr[0].stale_acq) {
        destroy_sem(V.dev, g_fr[0].acq, NULL);
        g_fr[0].acq = VK_NULL_HANDLE;
        g_fr[0].stale_acq = 0;
    }
    return 1;
}
static int present(VkResult submit) {
    unsigned k = 0; void *im = 0;
''' + wait + r'''
    signalled = 0;   // vkResetFences
    VkResult r = submit, pr = r;
    if (!r) signalled = 1;   // the GPU finishes the submission
''' + tail + r'''
    return 1;
}
int main(void) {
    g_fr[0].acq = (VkSemaphore)(uintptr_t)1;
    assert(present(VK_SUCCESS) && swaps && sems == 1);
    fail_idle = 1;
    assert(!present(VK_ERROR_OUT_OF_DEVICE_MEMORY));
    assert(g_recreate && swaps && sems && g_fr[0].stale_acq);
    fail_idle = 0;
    assert(swap_destroy(0));
    assert(!swaps && !sems && !g_fr[0].acq && waits == 1);
    waits = 0; swaps = 1; fail_create = 1;
    assert(!present(VK_SUCCESS) && !g_fr[0].acq && !waits);
    fail_create = 0;
    assert(present(VK_SUCCESS) && !waits);   // the unsignalled fence is not waited for (before the fix: wait_fences' assert, the endless wait)
    assert(sems == 1 && g_fr[0].acq == (VkSemaphore)(uintptr_t)2);   // the failed present gave its image back and replaced the semaphore
    fail_wait = 1;
    assert(!present(VK_SUCCESS) && g_fr[0].submitted && waits == 1);
    fail_wait = 0;
    assert(!present(VK_ERROR_DEVICE_LOST) && lost && swaps);       // a lost device keeps the swapchain: nothing more is presented
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'present'
            compiled = subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', '-I', str(ROOT / 'dm/third_party/vulkan-headers/include'),
                                       '-x', 'c', '-', '-o', str(exe)], input=code, capture_output=True, text=True)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
            self.assertEqual(ran.returncode, 0, ran.stderr)


class CompilingScreen(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_a_failed_step_stops_the_screen(self):
        # The compiling-shaders screen (NX_LINUX) as it is in the file, one Vulkan call failing at a time: nothing invalid is submitted, no fence that was reset and
        # not submitted is waited for, the swapchain of an image that never reached present is replaced, and a lost device is declared
        src = (ROOT / 'dm/gfx/vk_android/vka_present.c').read_text(encoding='utf-8')
        at = src.index('static struct { VkCommandPool pool; VkCommandBuffer cb; VkFence fence;')
        run_c(self, HOLD_MOCK + src[at:src.index('\n#endif', at)] + HOLD_MAIN)


HOLD_MOCK = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
enum { WAIT, RESET_FENCE, RESET_CB, BEGIN, END, SUBMIT, PRESENT, ACQUIRE, STEPS };
static int calls[STEPS], fail_at = -1, lost, fail_idle, signalled, recording, recorded, picture = 1, over, swaps_made, objects;
static VkResult fail_with;
static VkResult step(int s) { calls[s]++; return s == fail_at ? fail_with : VK_SUCCESS; }
static struct { VkDevice dev; VkQueue q; uint32_t qf; pthread_mutex_t qmu; } V = {.qmu = PTHREAD_MUTEX_INITIALIZER};
static VkSurfaceKHR g_surf = (VkSurfaceKHR)1; static VkSwapchainKHR g_swap; static int g_recreate, g_pre; static VkExtent2D g_ext = {64, 64};
static VkFormat g_swap_fmt = VK_FORMAT_R8G8B8A8_UNORM; static VkImage g_simg[1]; static VkSemaphore g_sdone[1]; static uint8_t mem[64 * 64 * 4];
#define VRED(...) ((void)0)
#define VLOG(...) ((void)0)
#define rot_rotates(p) (p)
#define vka_mem_type(bits, want, avoid) 0u
#define vka_img_barrier(...) ((void)0)
static void suboptimal(void) {}
static int vka_hung(void) { return lost; }
static void vka_device_lost(const char *what) { (void)what; lost = 1; }
static int vka_queue_idle(void) { return !lost && !fail_idle; }   // the queue's own wait: it does not look at the screen's fence
static int swap_destroy(int surface_too) { (void)surface_too; if (!vka_queue_idle()) return 0; g_swap = VK_NULL_HANDLE; return 1; }
static int swap_create(void) { assert(!g_swap); g_swap = (VkSwapchainKHR)1; g_recreate = 0; swaps_made++; return 1; }
static int nx_linux_hold_over(void) { return over; }
static int nx_linux_hold_picture(void *dst, size_t cap, int *w, int *h, uint64_t *gen) {
    *w = *h = 0; if (*gen == (uint64_t)picture) return 0;
    *w = *h = 8; if (!dst) return 0;
    assert(cap >= 8 * 8 * 4); memset(dst, 1, 8 * 8 * 4); *gen = (uint64_t)picture; return 1;
}
static VkResult wait_fences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t t) { VkResult r = step(WAIT); assert(calls[WAIT] < 100); return r ? r : signalled ? VK_SUCCESS : VK_TIMEOUT; }
static VkResult reset_fences(VkDevice d, uint32_t n, const VkFence *f) { VkResult r = step(RESET_FENCE); if (!r) signalled = 0; return r; }
static VkResult reset_cb(VkCommandBuffer c, VkCommandBufferResetFlags f) { recorded = 0; return step(RESET_CB); }
static VkResult begin(VkCommandBuffer c, const VkCommandBufferBeginInfo *i) { VkResult r = step(BEGIN); recording = !r; return r; }
static VkResult end(VkCommandBuffer c) { assert(recording); recording = 0; VkResult r = step(END); recorded = !r; return r; }
static void clear(VkCommandBuffer c, VkImage i, VkImageLayout l, const VkClearColorValue *v, uint32_t n, const VkImageSubresourceRange *r) { assert(recording); }
static void copy(VkCommandBuffer c, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r) { assert(recording); }
static VkResult submit(VkQueue q, uint32_t n, const VkSubmitInfo *i, VkFence f) { assert(recorded && !signalled); VkResult r = step(SUBMIT); if (!r) signalled = 1; return r; }
static VkResult present(VkQueue q, const VkPresentInfoKHR *i) { return step(PRESENT); }
static VkResult acquire(VkDevice d, VkSwapchainKHR s, uint64_t t, VkSemaphore a, VkFence f, uint32_t *i) { assert(s); *i = 0; return step(ACQUIRE); }
#define MAKE(name, info, type) static VkResult name(VkDevice d, const info *i, const VkAllocationCallbacks *a, type *o) { objects++; *o = (type)(uintptr_t)1; return VK_SUCCESS; }
#define FREE(name, type) static void name(VkDevice d, type o, const VkAllocationCallbacks *a) { assert(o); objects--; }
MAKE(new_pool, VkCommandPoolCreateInfo, VkCommandPool) MAKE(new_sem, VkSemaphoreCreateInfo, VkSemaphore) MAKE(new_buf, VkBufferCreateInfo, VkBuffer) MAKE(new_mem, VkMemoryAllocateInfo, VkDeviceMemory)
FREE(del_pool, VkCommandPool) FREE(del_sem, VkSemaphore) FREE(del_buf, VkBuffer) FREE(del_mem, VkDeviceMemory) FREE(del_fence, VkFence)
static VkResult new_fence(VkDevice d, const VkFenceCreateInfo *i, const VkAllocationCallbacks *a, VkFence *o) { objects++; signalled = 1; *o = (VkFence)(uintptr_t)1; return VK_SUCCESS; }
static VkResult new_cb(VkDevice d, const VkCommandBufferAllocateInfo *i, VkCommandBuffer *o) { *o = (VkCommandBuffer)(uintptr_t)1; return VK_SUCCESS; }
static void needs(VkDevice d, VkBuffer b, VkMemoryRequirements *m) { m->size = sizeof mem; m->memoryTypeBits = 1; }
static VkResult bind(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) { return VK_SUCCESS; }
static VkResult map(VkDevice d, VkDeviceMemory m, VkDeviceSize o, VkDeviceSize s, VkMemoryMapFlags f, void **p) { *p = mem; return VK_SUCCESS; }
#define F(name) PFN_##name name
static struct { F(vkWaitForFences); F(vkResetFences); F(vkResetCommandBuffer); F(vkBeginCommandBuffer); F(vkEndCommandBuffer); F(vkCmdClearColorImage); F(vkCmdCopyBufferToImage); F(vkQueueSubmit);
    F(vkQueuePresentKHR); F(vkAcquireNextImageKHR); F(vkCreateCommandPool); F(vkCreateFence); F(vkCreateSemaphore); F(vkAllocateCommandBuffers); F(vkCreateBuffer); F(vkGetBufferMemoryRequirements);
    F(vkAllocateMemory); F(vkBindBufferMemory); F(vkMapMemory); F(vkDestroyBuffer); F(vkFreeMemory); F(vkDestroySemaphore); F(vkDestroyFence); F(vkDestroyCommandPool);
} vk = {wait_fences, reset_fences, reset_cb, begin, end, clear, copy, submit, present, acquire, new_pool, new_fence, new_sem, new_cb, new_buf, needs, new_mem, bind, map, del_buf, del_mem, del_sem, del_fence, del_pool};
'''

HOLD_MAIN = r'''
static void start(void) {   // one picture shown and done: the state each case fails from
    memset(&g_hold, 0, sizeof g_hold); memset(calls, 0, sizeof calls); fail_at = -1; lost = fail_idle = g_recreate = objects = swaps_made = 0; picture = 1; g_swap = VK_NULL_HANDLE;
    hold_show(); assert(calls[SUBMIT] == 1 && calls[PRESENT] == 1 && g_hold.sent && !g_hold.bad && !calls[WAIT]);
    memset(calls, 0, sizeof calls); picture = 2;
}
int main(void) {
    start(); hold_show(); assert(calls[WAIT] == 1 && calls[SUBMIT] == 1 && !g_hold.bad && swaps_made == 1);
    hold_show(); assert(calls[SUBMIT] == 1);   // nothing new to show
    hold_free(); assert(!objects && g_hold.bad);
    const VkResult errors[] = {VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_DEVICE_LOST};
    for (int e = 0; e < 2; e++) for (int s = RESET_FENCE; s <= SUBMIT; s++) {
        start(); fail_at = s; fail_with = errors[e]; hold_show();
        assert(calls[s] == 1 && calls[SUBMIT] == (s == SUBMIT) && !calls[PRESENT]);   // the steps after it are skipped
        assert(g_hold.bad && !g_hold.sent && g_recreate && lost == (errors[e] == VK_ERROR_DEVICE_LOST));
        int waits = calls[WAIT], acquires = calls[ACQUIRE]; fail_at = -1; picture = 3;
        hold_show(); assert(calls[ACQUIRE] == acquires);   // the screen stays off
        assert(hold_wait()); hold_free(); assert(calls[WAIT] == waits);   // and nobody waits for the fence
        assert(lost ? objects > 0 : !objects);   // a lost device keeps them: the GPU may still read
    }
    for (int e = 0; e < 2; e++) {   // a fence wait that fails does not mean the copy is done
        start(); fail_at = WAIT; fail_with = errors[e]; hold_show();
        assert(calls[WAIT] == 1 && !calls[ACQUIRE] && !calls[RESET_FENCE] && g_hold.bad && g_hold.sent && lost == e);
    }
    start(); fail_idle = 1; g_recreate = 1; hold_show(); assert(swaps_made == 1 && !calls[ACQUIRE]);   // the old swapchain could not go: no new one
    fail_idle = 0; hold_show(); assert(swaps_made == 2 && calls[SUBMIT] == 1);
    start(); fail_at = ACQUIRE; fail_with = VK_ERROR_DEVICE_LOST; hold_show(); assert(lost && !calls[RESET_FENCE]);
    return 0;
}
'''
