// SPDX-FileCopyrightText: Copyright 2026 Hokkaido contributors (the compute mesh emulation: pavelgajdo/Hokkaido #569 per-submission arena, #642 descriptor budget)
// SPDX-FileCopyrightText: Copyright 2026 Banana Native (this port)
// SPDX-License-Identifier: GPL-3.0-or-later
//
// NVN2 task and mesh draws through compute (docs/reference/rendering.md "Mesh draws through compute"), the Vulkan side that is not a draw: each task / mesh shader's
// compute form and vertex shader (made from the library's own modules by vka_memu_spv.c, as derived shaders with keys of their own, so the pipeline cache and the
// prewarm list keep them), the arena the converted modules write into (device-local, one per submission in flight, grown when a submission asked for more), and the
// helper passes (memu/memu_setup.comp, memu/memu_dist.comp). The batches of a pass's draws are vka_draw.c's (vka_memu_draw.inc); the look-ahead that finds them is
// vka_exec.c's memu_scan. GPL-3.0-or-later: see vka_memu_abi.h.
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_memu.h"
#include "vka_memu_abi.h"
#include "vka_memu_helpers_spv.h"
#include "vka_spvpatch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint64_t vka_memu_n_batches, vka_memu_n_draws, vka_memu_n_splits, vka_memu_n_skip;
uint64_t vka_memu_key_salt;   // vka_dev.c, with vka_memu_spv_safe
// DM_VK_MESH_EMU_MODEL_ONLY=1 (restart; default 0): only the model meshlets go through compute (32 invocations, 64 vertices, 126 triangles: Ocarina of Time's 387
// Model mesh shaders, none of its Foliage or AglShader ones: bcdec/meshwelt/inventur.tsv); the other mesh draws are skipped before the look-ahead gives them compute work
int vka_memu_model_only(const vka_memu_layout *L) {
    static int on = -1; if (on < 0) on = VKA_ENV("DM_VK_MESH_EMU_MODEL_ONLY", 0) != 0;
    return on && !(L->max_v == 64 && L->max_p == 126 && L->threads == 32);
}
// DM_VK_MESH_EMU_FOLIAGE_MB=<MiB> (live; default 0: none): the most arena one batch's foliage mesh draws take, together (every mesh layout but the model meshlets of
// vka_memu_model_only: Ocarina of Time's Foliage and AglShader mesh shaders). A draw past it gets what is left, then none (memu_common.glsl place): grass thins out
// instead of taking the arena from the rest. At most the arena less one word. 0 = no limit, as before
uint32_t vka_memu_foliage_words(const vka_memu_layout *L, uint32_t cap) {
    if (L->max_v == 64 && L->max_p == 126 && L->threads == 32) return 0;
    uint64_t w = (uint64_t)VKA_ENV("DM_VK_MESH_EMU_FOLIAGE_MB", 0) << 18;
    return !w ? 0 : w < cap ? (uint32_t)w : cap > 1 ? cap - 1 : 1;
}
extern uint64_t vka_memu_n_cross, vka_memu_n_dropped, vka_memu_n_nbar;   // vka_memu_draw.inc
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_half_bcast = -1; static pthread_once_t g_half_bcast_once = PTHREAD_ONCE_INIT;   // set once (vka_memu_cs_of runs on several pipeline threads)
static const char *stage_name(int st) { return st == DMSH_VK_STAGE_TS ? "task" : "mesh"; }
_Static_assert(VKA_HB_BALLOT_BIT == VK_SUBGROUP_FEATURE_BALLOT_BIT && VKA_HB_COMPUTE_BIT == VK_SHADER_STAGE_COMPUTE_BIT, "vka_half_bcast_in bits");
// The subgroup size to rewrite compute form w (nw words, entry flags) for (vka_half_bcast_size): the size its pipeline is guaranteed to run at, 0 when there is none or
// the device has no ballot class in compute (its shuffles are then kept, and the first form with shuffles of each reason says why)
static uint32_t half_bcast_sg(uint16_t flags, const uint32_t *w, size_t nw) {
    vka_half_bcast_in in = {.entry_subgroup = (flags & DMSH_VK_F_SUBGROUP) != 0, .pin = vka_shader_sg_pin(DMSH_VK_STAGE_CS), .size = V.subgroup_size, .min = V.subgroup_min,
                            .max = V.subgroup_max, .ops = V.subgroup_ops, .stages = V.subgroup_stages};
    const char *why = "";
    uint32_t sg = vka_half_bcast_size(&in, &why);
    int nshuf = 0;
    if (!sg) for (size_t i = 5; i < nw && w[i] >> 16; i += w[i] >> 16) nshuf += (w[i] & 0xffff) == 345;   // OpGroupNonUniformShuffle
    if (nshuf) {
        static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static const char *said[4]; int fresh = 1;   // (one line for each reason: vka_half_bcast_size has four)
        pthread_mutex_lock(&mu);
        for (int i = 0; i < 4; i++) { if (said[i] == why) { fresh = 0; break; } if (!said[i]) { said[i] = why; break; } }
        pthread_mutex_unlock(&mu);
        if (fresh) VLOG("memu half-subgroup shuffles not rewritten: %s (SubgroupSize=%u, min=%u, max=%u, compute pin %u, the form %s DMSH_VK_F_SUBGROUP, operations %#x)", why,
                        V.subgroup_size, V.subgroup_min, V.subgroup_max, in.pin, in.entry_subgroup ? "has" : "has no", V.subgroup_ops);
    }
    return sg;
}
static void half_bcast_plan(void) {
    const char *ev = getenv("DM_VK_HALF_BCAST");
    g_half_bcast = ev && *ev ? atoi(ev) != 0 : V.driver_id == VK_DRIVER_ID_MESA_TURNIP;
    VLOG("memu half-subgroup shuffles: %s (SubgroupSize=%u, min=%u, max=%u)",
         g_half_bcast ? "constant-lane broadcast + select (DM_VK_HALF_BCAST=0: shuffle)" : "the shuffle instruction (DM_VK_HALF_BCAST=1: broadcast + select)",
         V.subgroup_size, V.subgroup_min, V.subgroup_max);
}

// ---------- Shaders ----------
static VkShaderModule make_module(const uint32_t *w, size_t n) {
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = n * 4, .pCode = w};
    VkShaderModule m = VK_NULL_HANDLE; if (vk.vkCreateShaderModule(V.dev, &ci, NULL, &m)) m = VK_NULL_HANDLE;
    return m;
}
vka_memu_sh *vka_memu_of(vka_shader *s) {
    if (!s || !s->e || (s->e->stage != DMSH_VK_STAGE_TS && s->e->stage != DMSH_VK_STAGE_MS)) return NULL;
    pthread_mutex_lock(&g_mu);
    vka_memu_sh *d = s->memu_d;
    if (d) { pthread_mutex_unlock(&g_mu); return d->state > 0 ? d : NULL; }
    d = calloc(1, sizeof *d); char err[256] = ""; size_t nb = 0;
    uint32_t *w = vka_shader_memu_words(s, &nb, err, sizeof err);
    if (w && vka_memu_layout_of(w, nb / 4, &d->L, err, sizeof err)) {
        d->state = 1;
        // The storage buffers its stage binds and the emulation's two, within the device's limit for one compute stage (Hokkaido #642). And its workgroup
        for (unsigned i = 0; i < s->e->bind_count; i++) if (s->b[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) d->nsb += s->b[i].count ? s->b[i].count : 1;
        d->nsb += 2;
        if (d->nsb > V.props.limits.maxPerStageDescriptorStorageBuffers) { snprintf(err, sizeof err, "%u storage buffers with the arena and the records, the device's compute stage takes %u", d->nsb, V.props.limits.maxPerStageDescriptorStorageBuffers); d->state = -1; }
        if (d->L.threads > V.props.limits.maxComputeWorkGroupInvocations) { snprintf(err, sizeof err, "a workgroup of %u invocations", d->L.threads); d->state = -1; }
        d->ce = *s->e; d->ce.stage = DMSH_VK_STAGE_CS; d->ce.key = s->key ^ VKA_MEMU_KEY_CS;
        memset(&d->ve, 0, sizeof d->ve); d->ve.key = s->key ^ VKA_MEMU_KEY_VS; d->ve.stage = DMSH_VK_STAGE_VS;
    } else d->state = -1;
    free(w);
    if (d->state < 0) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VRED("%s shader %016llx is not drawn through compute: %s; its draws are skipped", stage_name(s->e->stage), (unsigned long long)s->key, err); }
    else { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOG("%s shader %016llx through compute: %u x %u x %u invocations%s", stage_name(s->e->stage), (unsigned long long)s->key, d->L.local[0], d->L.local[1], d->L.local[2],
                                                                     d->L.task ? "" : d->L.indexed ? ", indexed triangles" : d->L.points ? ", points" : ", triangles with per-primitive values"); }
    s->memu_d = d;
    pthread_mutex_unlock(&g_mu);
    return d->state > 0 ? d : NULL;
}
// A derived shader: s's fields, its own entry, key and module (vka_shader_remap's form)
static vka_shader *derive(vka_shader *s, const dmsh_vk_entry *e, VkShaderModule mod, uint8_t kind) {
    vka_shader *v = calloc(1, sizeof *v);
    *v = *s; memset(v->mods, 0, sizeof v->mods); v->mods[DMSH_VK_MOD_BASE] = mod;
    v->vin = v->fout = NULL; v->img = NULL; v->tex = NULL; v->gslink = NULL; v->gs_claim = VK_NULL_HANDLE; v->inst_bind = 0; v->frz[0] = v->frz[1] = VK_NULL_HANDLE; v->frz_none = 1;
    v->memu_d = NULL; v->memu = kind; v->e = e; v->key = e->key; v->chash = 0;
    if (kind == 2) { v->b = NULL; v->c1_len = 0; }
    return v;
}
vka_shader *vka_memu_cs_of(vka_shader *s, int gl) {
    vka_memu_sh *d = vka_memu_of(s); if (!d) return NULL;
    gl = gl && (s->e->flags & DMSH_VK_F_GL_DEPTH) ? 1 : 0;
    pthread_mutex_lock(&g_mu); vka_shader *have = d->cs[gl]; pthread_mutex_unlock(&g_mu);
    if (have) return have;
    char err[256] = ""; size_t nb = 0, fn = 0, on = 0;
    uint32_t *w = vka_shader_memu_words(s, &nb, err, sizeof err);
    uint32_t *fz = w ? vka_spv_spec_freeze(w, nb / 4, DMSH_VK_SPEC_GL_DEPTH, (uint32_t)gl, &fn) : NULL;   // (folded: Qualcomm's lanes read 0 in a compute module with a specialization constant)
    uint32_t *o = w ? vka_memu_cs(fz ? fz : w, fz ? fn : nb / 4, &on, err, sizeof err) : NULL;
    pthread_once(&g_half_bcast_once, half_bcast_plan);
    if (o && g_half_bcast) {
        size_t hn = 0; int nrew = 0; char herr[160] = "";
        uint32_t sg = half_bcast_sg(d->ce.flags, o, on);   // (the entry made below takes d->ce's flags: its pipeline pins the size when they have DMSH_VK_F_SUBGROUP)
        uint32_t *h = sg ? vka_spv_half_bcast(o, on, sg, &hn, &nrew, herr, sizeof herr) : NULL;
        if (h) {
            free(o); o = h; on = hn;
            VLOG("%s shader %016llx: rewrote %d half-subgroup shuffle%s to broadcast+select (sg=%u)",
                 stage_name(s->e->stage), (unsigned long long)s->key, nrew, nrew == 1 ? "" : "s", sg);
        } else if (herr[0]) {
            VRED_ONCE("%s shader %016llx: half-subgroup broadcast rewrite failed (%s); keeping shuffle",
                      stage_name(s->e->stage), (unsigned long long)s->key, herr);
        }
    }
    VkShaderModule mod = o ? make_module(o, on) : VK_NULL_HANDLE;
    free(w); free(fz); free(o);
    if (!mod) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VRED("%s shader %016llx: its compute form not made (%s); its draws are skipped", stage_name(s->e->stage), (unsigned long long)s->key, err[0] ? err : "vkCreateShaderModule failed"); return NULL; }
    if (err[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VLOG("%s shader %016llx, its compute form: %s", stage_name(s->e->stage), (unsigned long long)s->key, err); }
    dmsh_vk_entry *e = malloc(sizeof *e); *e = d->ce; e->key = s->key ^ VKA_MEMU_KEY_CS ^ (gl ? VKA_MEMU_KEY_GL : 0);
    e->flags &= (uint16_t)~DMSH_VK_F_GL_DEPTH;   // (the depth convention is in the module)
    vka_shader *v = derive(s, e, mod, 1);
    pthread_mutex_lock(&g_mu);
    if (d->cs[gl]) { vka_shader *h = d->cs[gl]; pthread_mutex_unlock(&g_mu); vk.vkDestroyShaderModule(V.dev, mod, NULL); free(v); free(e); return h; }
    d->cs[gl] = v; pthread_mutex_unlock(&g_mu);
    return v;
}
vka_shader *vka_memu_vs_of(vka_shader *s) {
    vka_memu_sh *d = vka_memu_of(s); if (!d || d->L.task) return NULL;
    pthread_mutex_lock(&g_mu); vka_shader *have = d->vs; pthread_mutex_unlock(&g_mu);
    if (have) return have;
    char err[256] = ""; size_t on = 0;
    uint32_t *o = vka_memu_vs(&d->L, &on, err, sizeof err);
    VkShaderModule mod = o ? make_module(o, on) : VK_NULL_HANDLE; free(o);
    if (!mod) { VRED_ONCE("mesh shader %016llx: the vertex shader of its output not made (%s); its draws are skipped", (unsigned long long)s->key, err[0] ? err : "vkCreateShaderModule failed"); return NULL; }
    vka_shader *v = derive(s, &d->ve, mod, 2);
    memset(v->fcomp, 0xf, sizeof v->fcomp);
    pthread_mutex_lock(&g_mu);
    if (d->vs) { vka_shader *h = d->vs; pthread_mutex_unlock(&g_mu); vk.vkDestroyShaderModule(V.dev, mod, NULL); free(v); return h; }
    d->vs = v; pthread_mutex_unlock(&g_mu);
    return v;
}
vka_shader *vka_memu_by_key(uint64_t key) {
    const uint64_t tag[3] = {VKA_MEMU_KEY_CS, VKA_MEMU_KEY_CS ^ VKA_MEMU_KEY_GL, VKA_MEMU_KEY_VS};
    for (int i = 0; i < 3; i++) {
        uint64_t k = key ^ tag[i];
        if (!vka_shader_lib_has(k)) continue;
        vka_shader *s = vka_shader_by_key(k); if (!s || !s->e || s->e->stage < DMSH_VK_STAGE_TS) continue;
        return i < 2 ? vka_memu_cs_of(s, i == 1) : vka_memu_vs_of(s);
    }
    return NULL;
}

int vka_memu_vs_feeds(vka_shader *vs, vka_shader *fs) {
    if (!vs || vs->memu != 2 || !fs || !fs->e || fs->e->stage != DMSH_VK_STAGE_FS) return 1;
    vka_shader *ms = vka_shader_by_key(vs->key ^ VKA_MEMU_KEY_VS); vka_memu_sh *d = ms ? vka_memu_of(ms) : NULL;
    if (!d) return 1;
    char err[128]; size_t nb = 0; uint64_t in = 0;
    uint32_t *w = vka_shader_memu_words(fs, &nb, err, sizeof err);   // (the pixel shader's base words; their inputs are every module's)
    int known = w && vka_memu_fs_input_locs(w, nb / 4, &in);
    free(w);
    return !known || !(in & ~vka_memu_vs_locs(&d->L));
}

// ---------- The arena ----------
// One per submission in flight: taken at the submission's first emulated batch (its counter cleared in the command buffer), given the submission's fence at its commit
// (vka_memu_retire), free again once that fence is done. Each batch hands it out from its start (vka_memu_draw.inc memu_restart, DM_VK_MESH_EMU_RESET), so it holds the
// largest batch, not the whole submission. Its control words are host-visible: before reuse, the most a batch of the last submission asked for is read, and an arena
// that was too small is made again larger (to DM_VK_MESH_EMU_MB, default 256 MiB, and the device's maxStorageBufferRange, 128 MiB on Turnip; it starts at 16 MiB)
enum { NARENA = 6 };
// The most mesh draws a batch takes (vka_exec.c memu_walk; at most VKA_MEMU_ORDER_MAX, 128). One batch's output can still pass the arena's limit (a Hyrule Field
// batch of Ocarina of Time asked 128.5 MiB on Turnip, whose maxStorageBufferRange is 128 MiB): when a batch of the last submission asked for more than the arena
// at its limit, the next batches take half as many draws (down to 8) for the rest of the run: on the phone, when the size went back up after a few seconds the
// same Hyrule Field batches outgrew it again, and in another run batches of 16 draws still asked 128.4 MiB. DM_VK_MESH_EMU_BATCH=<n> (live) fixes it instead
static _Atomic int g_bcap = 128;
int vka_memu_batch_cap(void) {
    int f = VKA_ENV("DM_VK_MESH_EMU_BATCH", 0);
    if (f > 0) return f < 128 ? f : 128;
    return atomic_load_explicit(&g_bcap, memory_order_relaxed);
}
static void bcap_after(uint64_t asked, uint32_t maxw, int used) {   // the largest batch of a submission that ended (made with batches of at most used draws), against the arena's limit (words)
    if (asked <= maxw) return;
    // Halved from the size that submission was made with, not from the current one: the submissions still in flight when the first overflow is read
    // were made with the old size and report the same overflow (the phone: four in two seconds took 128 down to 8)
    int n = used / 2 > 8 ? used / 2 : 8;
    if (n < atomic_load_explicit(&g_bcap, memory_order_relaxed)) { atomic_store(&g_bcap, n);
        VLOG("mesh draws through compute: a batch of at most %d draws asked for %.1f MiB, more than the arena's %u MiB: batches take at most %d draws now, for the rest of the run (DM_VK_MESH_EMU_BATCH)", used, asked / 262144.0, maxw >> 18, n); }
}
typedef struct { VkBuffer buf, ctl; VkDeviceMemory mem, cmem; volatile uint32_t *cp; uint32_t words; uint64_t fence; int used, bcap; } arena;   // bcap: the batch size its submission was made with
static arena g_ar[NARENA]; static int g_cur = -1;
static void arena_free(arena *a) {
    if (a->buf) { vk.vkDestroyBuffer(V.dev, a->buf, NULL); vk.vkFreeMemory(V.dev, a->mem, NULL); }
    a->buf = VK_NULL_HANDLE; a->mem = VK_NULL_HANDLE; a->words = 0;
}
static int arena_make(arena *a, uint32_t words) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = (VkDeviceSize)words * 4, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &a->buf)) { a->buf = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, a->buf, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0); if (t == UINT32_MAX) t = vka_mem_type(mr.memoryTypeBits, 0, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &a->mem) || vk.vkBindBufferMemory(V.dev, a->buf, a->mem, 0)) {
        if (a->mem) vk.vkFreeMemory(V.dev, a->mem, NULL); vk.vkDestroyBuffer(V.dev, a->buf, NULL); a->buf = VK_NULL_HANDLE; a->mem = VK_NULL_HANDLE; return 0; }
    a->words = words; vka_mem_grew(mr.size);
    if (!a->ctl) {
        VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 64, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        if (vk.vkCreateBuffer(V.dev, &ci, NULL, &a->ctl)) { a->ctl = VK_NULL_HANDLE; arena_free(a); return 0; }
        vk.vkGetBufferMemoryRequirements(V.dev, a->ctl, &mr);
        t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
        VkMemoryAllocateInfo ci2 = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t}; void *p = NULL;
        if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ci2, NULL, &a->cmem) || vk.vkBindBufferMemory(V.dev, a->ctl, a->cmem, 0) || vk.vkMapMemory(V.dev, a->cmem, 0, VK_WHOLE_SIZE, 0, &p)) {
            if (a->cmem) vk.vkFreeMemory(V.dev, a->cmem, NULL); vk.vkDestroyBuffer(V.dev, a->ctl, NULL); a->ctl = VK_NULL_HANDLE; a->cmem = VK_NULL_HANDLE; arena_free(a); return 0; }
        a->cp = p; a->cp[VKA_MEMU_CTL_COUNTER] = a->cp[VKA_MEMU_CTL_ASKED] = 0;
    }
    return 1;
}
int vka_memu_arena(VkCommandBuffer cb, VkBuffer *buf, VkBuffer *ctl, uint32_t *cap) {
    int fresh = 0;
    if (g_cur < 0) {
        uint64_t done = vka_done(); int k = -1;
        for (int i = 0; i < NARENA && k < 0; i++) if (g_ar[i].buf && !g_ar[i].used && g_ar[i].fence <= done) k = i;
        for (int i = 0; i < NARENA && k < 0; i++) if (!g_ar[i].buf) k = i;
        if (k < 0) { VRED_ONCE("mesh draws through compute: more than %d submissions in flight with them; the draws of this one are skipped", NARENA); return 0; }
        arena *a = &g_ar[k];
        uint32_t maxw = (uint32_t)((uint64_t)VKA_ENV("DM_VK_MESH_EMU_MB", 256) << 18), want = 4u << 20;   // (words: 16 MiB to start)
        uint32_t rng = V.props.limits.maxStorageBufferRange / 4, byrng = rng && maxw > rng; if (byrng) maxw = rng;   // (bound whole as a storage buffer)
        if (maxw < want) want = maxw;
        if (a->buf && a->cp) bcap_after(a->cp[VKA_MEMU_CTL_ASKED], maxw, a->bcap ? a->bcap : 128);   // (the submission that used this arena last is done: its fence was reached)
        if (a->buf && a->cp && a->cp[VKA_MEMU_CTL_ASKED] > a->words && a->words < maxw) {   // the last submission asked for more: larger, up to the limit
            uint64_t asked = a->cp[VKA_MEMU_CTL_ASKED], w = a->words; while (w < asked && w < maxw) w *= 2; if (w > maxw) w = maxw;
            VLOG("mesh draws through compute: a batch asked for %.1f MiB of arena, it had %.1f: now %.1f MiB (at most %u MiB: %s)", asked / 262144.0, a->words / 262144.0, w / 262144.0, maxw >> 18,
                 byrng ? "the device's maxStorageBufferRange" : "DM_VK_MESH_EMU_MB");
            arena_free(a); want = (uint32_t)w;
        } else if (a->buf && a->cp && a->cp[VKA_MEMU_CTL_ASKED] > a->words) VRED_ONCE("mesh draws through compute: a batch asked for %.1f MiB of arena, more than %u MiB (%s): some mesh workgroups were not drawn",
                                                                                    a->cp[VKA_MEMU_CTL_ASKED] / 262144.0, maxw >> 18, byrng ? "the device's maxStorageBufferRange" : "DM_VK_MESH_EMU_MB");
        else if (a->buf) want = a->words;
        if (!a->buf && !arena_make(a, want)) { VRED_ONCE("mesh draws through compute: no arena of %.0f MiB; the mesh draws are skipped", want / 262144.0); return 0; }
        a->used = 1; g_cur = k; fresh = 1; a->bcap = vka_memu_batch_cap();
        vk.vkCmdFillBuffer(cb, a->ctl, 0, 64, 0);   // (outside a pass; the batch's barrier after it)
    }
    arena *a = &g_ar[g_cur]; *buf = a->buf; *ctl = a->ctl; *cap = a->words;
    return fresh ? 2 : 1;
}
void vka_memu_retire(uint64_t fence) { if (g_cur >= 0) { g_ar[g_cur].fence = fence; g_ar[g_cur].used = 0; g_cur = -1; } }

// ---------- The helper passes ----------
int vka_memu_helpers(VkPipeline *setup, VkPipeline *dist, VkPipelineLayout *layout) {
    static int state; static VkPipeline ps, pd; static VkPipelineLayout pl;
    if (!state) {
        state = -1;
        VkDescriptorSetLayoutBinding b[3]; for (uint32_t i = 0; i < 3; i++) b[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 3, .pBindings = b};
        VkDescriptorSetLayout sl; VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
        if (!V.push_desc || vk.vkCreateDescriptorSetLayout(V.dev, &li, NULL, &sl)) { VRED("mesh draws through compute: no push descriptors for the helper passes; the mesh draws are skipped"); return 0; }
        VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &sl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
        if (vk.vkCreatePipelineLayout(V.dev, &pi, NULL, &pl)) return 0;
        const uint32_t *code[2] = {SPV_MEMU_SETUP, SPV_MEMU_DIST}; size_t len[2] = {sizeof SPV_MEMU_SETUP, sizeof SPV_MEMU_DIST}; VkPipeline *out[2] = {&ps, &pd};
        for (int i = 0; i < 2; i++) {
            VkShaderModule m = make_module(code[i], len[i] / 4); if (!m) return 0;
            VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pl, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}};
            VkResult r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, out[i]); vk.vkDestroyShaderModule(V.dev, m, NULL);
            if (r) { VRED("mesh draws through compute: helper pipeline %d: %d", i, r); return 0; }
        }
        state = 1;
    }
    if (state < 0) return 0;
    *setup = ps; *dist = pd; *layout = pl; return 1;
}
void vka_memu_stats(char *b, size_t n) {
    static uint64_t b0, d0, s0, k0, c0, x0, r0;
    uint64_t nb = vka_memu_n_batches - b0, nd = vka_memu_n_draws - d0, ns = vka_memu_n_splits - s0, nk = vka_memu_n_skip - k0, nc = vka_memu_n_cross - c0, nx = vka_memu_n_dropped - x0;
    uint64_t nr = vka_memu_n_nbar - r0;
    b0 = vka_memu_n_batches; d0 = vka_memu_n_draws; s0 = vka_memu_n_splits; k0 = vka_memu_n_skip; c0 = vka_memu_n_cross; x0 = vka_memu_n_dropped; r0 = vka_memu_n_nbar;
    if (!nb && !nd) { if (n) b[0] = 0; return; }
    snprintf(b, n, "mesh draws through compute: %llu draws in %llu batches (%.1f a batch), %llu render passes split for one, %llu not prepared; %llu draws prepared past a game barrier "
             "(DM_VK_MESH_EMU_BAR), %llu of them dropped at a barrier that ended the pass; %llu compute barriers besides one full barrier a batch", (unsigned long long)nd, (unsigned long long)nb,
             nb ? (double)nd / (double)nb : 0.0, (unsigned long long)ns, (unsigned long long)nk, (unsigned long long)nc, (unsigned long long)nx, (unsigned long long)nr);
}
#endif
