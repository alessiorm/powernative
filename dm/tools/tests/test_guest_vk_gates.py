"""The guest Vulkan layer's per-game fixes (dm/gfx/vk_android/vka_guest.c) are on only where a profile's guest_vk names them: game.py emits DM_GAME_GVK_<WORD> 0 / 1
for every profile and refuses unknown words, each switch's default is its macro (no literal, no title ID), and with a word off the layer's calls go to the driver
as the game made them (each gate returns before the fix's own work). Reads the sources; no compiler, driver or device."""
from pathlib import Path
import sys
import unittest

REPO = Path(__file__).resolve().parents[3]
SOURCE = REPO / 'dm/gfx/vk_android/vka_guest.c'
sys.path.insert(0, str(REPO / 'dm/games'))
import game  # noqa: E402

WORDS = ('mailbox', 'resolve_again', 'align_uploads', 'pcache', 'pdedup', 'high_rate')
SWITCHES = (('MAILBOX', 'MAILBOX'), ('RESOLVE', 'RESOLVE_AGAIN'), ('ALIGN_UPLOADS', 'ALIGN_UPLOADS'), ('PCACHE', 'PCACHE'), ('PDEDUP', 'PDEDUP'), ('HIGH_RATE', 'HIGH_RATE'))   # (switch DM_VK_GUEST_<name>, its default DM_GAME_GVK_<macro>)


def between(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


class GuestVkGates(unittest.TestCase):
    def setUp(self):
        self.src = SOURCE.read_text(encoding='utf-8')

    def test_words(self):
        self.assertEqual(game.GUEST_VK, WORDS)

    def test_headers(self):   # each profile's macros are its own guest_vk words
        for g in game.all_games():
            h = game.header(g)
            have = g.words('guest_vk', '') or []
            for w in WORDS:
                self.assertIn(f'#define DM_GAME_GVK_{w.upper()} {int(w in have)}', h, g.id)

    def with_words(self, words):   # a profile with no guest_vk of its own, given these words
        g = next(x for x in game.all_games() if not x.words('guest_vk', '') and not x.get('programs', ''))
        get = g.get
        g.get = lambda k, d=None: words if k == 'guest_vk' else get(k, d)
        self.addCleanup(lambda: g.__dict__.pop('get', None))
        return g

    def test_words_on_a_made_up_profile(self):
        h = game.header_one(self.with_words('mailbox pcache high_rate'))
        for w in WORDS:
            self.assertIn(f'#define DM_GAME_GVK_{w.upper()} {int(w in ("mailbox", "pcache", "high_rate"))}', h)

    def test_unknown_or_repeated_word(self):
        for bad in ('mailbox resolve', 'mailbox mailbox'):
            with self.assertRaises(SystemExit): game.header_one(self.with_words(bad))

    def test_defaults(self):
        s = self.src
        for w in WORDS:
            self.assertIn(f'#ifndef DM_GAME_GVK_{w.upper()}\n#define DM_GAME_GVK_{w.upper()} 0\n#endif', s)
        for name, macro in SWITCHES:
            self.assertEqual(s.count(f'VKA_ENV("DM_VK_GUEST_{name}", '), 1, name)
            self.assertIn(f'VKA_ENV("DM_VK_GUEST_{name}", DM_GAME_GVK_{macro})', s)

    def test_mailbox_off(self):   # FIFO alone
        self.assertIn('const uint32_t k = mb ? 2 : 1;', between(self.src, 'GV(vkGetPhysicalDeviceSurfacePresentModesKHR', '\n}\n'))

    def test_resolve_off(self):   # no pairs (the render pass as before), nothing noted, swapped or looked up
        s = self.src
        up = between(s, 'static int gv_up(void) {', '// ---------- Small tables')
        self.assertLess(up.index('g_rs_on = VKA_ENV('), up.index('rs_slots();'))
        self.assertNotIn('rs_fb_create', up)
        self.assertIn('if (!g_rs_on) return;', between(s, 'static void rs_slots(void) {', '\n}\n'))
        self.assertIn('if (!g_rs_on || ci->subpassCount != 1', between(s, 'static uint32_t rs_pairs(', '\n}\n'))
        self.assertIn('static void rs_note(VkRenderPass rp, const rs_rp *pr) { if (!g_rs_on) return;', s)
        self.assertIn('if (!g_rs_on) return R.vkCreateImageView(V.dev, ci, NULL, out);', s)
        self.assertIn('if (g_rs_on && s && s->rp && s->fb) rs_after(cb, s);', s)
        self.assertIn('if (g_rs_on) rs_put(&g_rsrp,', between(s, 'GV(vkDestroyRenderPass,', '\n}\n'))
        self.assertIn('if (g_rs_on) gv_map_put(&g_imgu', between(s, 'GVB(vkCreateImage,', '\n}\n'))

    def test_records_go_with_their_objects(self):   # an image's, a view's and a framebuffer's records go when the game destroys it, before the driver's destroy
        s = self.src
        di = between(s, 'GV(vkDestroyImage,', '\n}\n')
        self.assertLess(di.index('if (g_rs_on) gv_map_del(&g_imgu, (uint64_t)(uintptr_t)im);'), di.index('R.vkDestroyImage('))
        self.assertLess(di.index('gv_map_del(&g_imgf, (uint64_t)(uintptr_t)im);'), di.index('R.vkDestroyImage('))
        self.assertLess(di.index('if (swap)'), di.index('gv_map_del(&g_imgu'))   # (a swapchain's image keeps everything)
        self.assertIn('static void rs_fb_destroy(VkDevice d, VkFramebuffer f, const VkAllocationCallbacks *a) { if (f) rs_put(&g_rsfb, (uint64_t)(uintptr_t)f, NULL); rs_dfb(d, f, a); }', s)
        self.assertIn('static void rs_view_destroy(VkDevice d, VkImageView v, const VkAllocationCallbacks *a) { if (v) rs_put(&g_rsview, (uint64_t)(uintptr_t)v, NULL); rs_dview(d, v, a); }', s)
        sl = between(s, 'static void rs_slots(void) {', '\n}\n')
        self.assertLess(sl.index('if (!g_rs_on) return;'), sl.index('gvs_vkDestroyFramebuffer'))
        self.assertIn('rs_dfb = (PFN_vkDestroyFramebuffer)gvs_vkDestroyFramebuffer; gvs_vkDestroyFramebuffer = (void *)rs_fb_destroy;', sl)
        self.assertIn('rs_dview = (PFN_vkDestroyImageView)gvs_vkDestroyImageView; gvs_vkDestroyImageView = (void *)rs_view_destroy;', sl)
        passd = between(s, '#define GV_PASS_D(X)', '#define GV_TRAMP')   # (trampolines whose slots these replace)
        self.assertIn('X(vkDestroyImageView, GV_Z2)', passd)
        self.assertIn('X(vkDestroyFramebuffer, GV_Z2)', passd)
        dr = between(s, 'GV(vkDestroyRenderPass,', '\n}\n')
        self.assertLess(dr.index('rs_put(&g_rsrp, (uint64_t)(uintptr_t)rp, NULL)'), dr.index('R.vkDestroyRenderPass(V.dev, rp, NULL)'))

    def test_align_uploads_off(self):   # no format recorded, no copy looked at, no space trimmed, no command buffer wrapper
        s = self.src
        img = between(s, 'GVB(vkCreateImage,', '\n}\n')
        self.assertIn('if (g_rs_on || g_ua_on) {', img)
        self.assertIn('if (g_ua_on) gv_map_put(&g_imgf', img)
        self.assertIn('if (g_ua_on) gv_map_del(&g_imgf', between(s, 'GV(vkDestroyImage,', '\n}\n'))
        self.assertIn('if (!g_ua_on || !n) return 0;', between(s, 'static int ua_copy(', '\n}\n'))
        self.assertIn('if (g_ua_on) ua_trim();', between(s, 'GVB(vkQueueSubmit,', '\n}\n'))
        self.assertTrue(between(s, 'static void cbs_slots(void) {', '\n}\n').split('\n')[1].lstrip().startswith('if (!VKA_ENV("DM_VK_GUEST_CB_RECLAIM", g_ua_on)) return;'),
                        'the reclaim follows the aligned uploads as they are, also when DM_VK_GUEST_ALIGN_UPLOADS turned them on')
        up = s[s.index('g_ua_on = VKA_ENV("DM_VK_GUEST_ALIGN_UPLOADS"'):]
        self.assertLess(up.index('g_ua_on = '), up.index('cbs_slots();'))
        self.assertEqual(s.count('VKA_ENV("DM_VK_GUEST_CB_RECLAIM", '), 1)

    def test_upload_space_functions_set_before_recording(self):   # the driver's functions for the upload space: all set in gv_up before g_up is published, none on the recording path
        s = self.src
        up = between(s, 'static int gv_up(void) {', '// ---------- Small tables')
        self.assertLess(up.index('g_ua_on = VKA_ENV('), up.index('ua_slots();'))
        self.assertLess(up.index('ua_slots();'), up.index('atomic_store_explicit(&g_up,'))
        sl = between(s, 'static void ua_slots(void) {', '\n}\n')
        self.assertLess(sl.index('if (!g_ua_on) return;'), sl.index('vkGetDeviceProcAddr'))
        self.assertIn('if (ua_cbuf && ua_bind && ua_dbuf) uas_set(&g_uas,', sl)
        self.assertEqual(s.count('"vkCreateBuffer"'), 1)   # loaded in ua_slots alone
        for f in ('static uas_chunk *ua_get(', 'static int ua_copy(', 'static int ua_make(', 'static void ua_trim(void) {'):
            self.assertNotIn('vkGetDeviceProcAddr', between(s, f, '\n}\n'), f)

    def test_pcache_off(self):   # the game's cache (or none) before any lock
        pc = between(self.src, 'static VkPipelineCache pso_cache(VkPipelineCache c) {', '\n}\n')
        self.assertLess(pc.index('if (c || !g_pc_on) return c;'), pc.index('pthread_mutex_lock'))

    def test_pdedup_off(self):   # no title ID; straight to the driver, nothing counted
        s = self.src
        self.assertNotIn('DM_GAME_PROGRAM_ID', s)
        self.assertIn('if (!g_pd_on) return pso_make(c, n, ci, out);', s)
        for f in ('static void pd_rp_note(', 'static void pd_rp_forget(', 'static void pd_drop('):
            self.assertIn('if (!g_pd_on', between(s, f, '\n}\n'))
        self.assertIn('if (!r && g_pd_on) atomic_fetch_add(&g_pd_c[6], 1);', s)
        self.assertIn('if (g_pd_on) atomic_fetch_add(&g_pd_c[7], 1);', s)

    def test_pdedup_entries_go_before_the_driver_destroys(self):   # a module's or layout's entries leave the lookup before the driver's destroy (its handle may come back)
        s = self.src
        dm = between(s, 'GV(vkDestroyShaderModule,', '\n}\n')
        self.assertLess(dm.index('pd_drop((uint64_t)(uintptr_t)m, PDT_MOD);'), dm.index('R.vkDestroyShaderModule('))
        dl = between(s, 'static void pd_dlayout_w(', '\n}\n')
        self.assertLess(dl.index('pd_drop((uint64_t)(uintptr_t)l, PDT_LAYOUT);'), dl.index('pd_real_dlayout('))
        dp = between(s, 'static void pd_destroy_w(', '\n}\n')
        self.assertLess(dp.index('pdt_release(&g_pdt,'), dp.index('pd_real_destroy('))
        self.assertNotIn('PD_NB', s)   # (no scan of every chain: the table's index, vka_pdtab.h)

    def test_high_rate_off(self):   # the host's rate as before: the acquire's min(mtl_fps_target(), limit), the present's 1 / mtl_fps_target()
        s = self.src
        hr = between(s, 'static int hr_fps(int base) {', '\n}\n')
        self.assertLess(hr.index('if (!vka_guest_high_rate()) return 0;'), hr.index('nxhost_fps_limit_get'))
        self.assertIn('r = lim > base ?', hr)   # a limit at or below the host's rate: 0 as well
        acq = between(s, 'GVB(vkAcquireNextImageKHR,', '\n}\n')
        old = 'int fps = mtl_fps_target();\n    int nxhost_fps_limit_get(void) __attribute__((weak));\n    if (nxhost_fps_limit_get) {\n        int lim = nxhost_fps_limit_get();\n        if (lim > 0 && lim < fps) fps = lim;\n    }\n'
        self.assertIn(old + '    { int hr = hr_fps(mtl_fps_target()); if (hr) fps = hr; }\n    uint64_t period = 1000000000ull / (uint64_t)(fps > 0 ? fps : 60);', acq)
        pres = between(s, 'GVB(vkQueuePresentKHR,', '\n}\n')
        self.assertIn('int hr = hr_fps(mtl_fps_target());\n    double period = 1.0 / (hr ? hr : mtl_fps_target());', pres)
        self.assertEqual(s.count('hr_fps('), 3)   # its definition, the acquire, the present


if __name__ == '__main__':
    unittest.main()
