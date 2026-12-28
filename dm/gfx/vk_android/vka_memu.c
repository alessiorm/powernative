// SPDX-FileCopyrightText: Copyright 2026 Hokkaido contributors (the compute mesh emulation: pavelgajdo/Hokkaido #569 per-submission arena, #642 descriptor budget)
// SPDX-FileCopyrightText: Copyright 2026 Banana Native (this port)
// SPDX-License-Identifier: GPL-3.0-or-later
//
// NVN2 task and mesh draws through compute (docs/reference/rendering.md "Mesh draws through compute"), the Vulkan side that is not a draw: each task / mesh shader's
// compute form and vertex shader (made from the library's own modules by vka_memu_spv.c, as derived shaders with keys of their own, so the pipeline cache and the
// prewarm list keep them), the arena the converted modules write into (device-local, shared by ordered batches), and the
// helper passes (memu/memu_setup.comp, memu/memu_dist.comp). The batches of a pass's draws are vka_draw.c's (vka_memu_draw.inc); the look-ahead that finds them is
// vka_exec.c's memu_scan. GPL-3.0-or-later: see vka_memu_abi.h.
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_memu.h"
#include "vka_memu_abi.h"
#include "vka_memu_order.h"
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
        if (d->L.clip_count && !V.clip_distance) { snprintf(err, sizeof err, "the device lacks shaderClipDistance"); d->state = -1; }
        else if (d->L.clip_count > V.props.limits.maxClipDistances || d->L.clip_count > V.props.limits.maxCombinedClipAndCullDistances) {
            snprintf(err, sizeof err, "the device cannot export %u clip distances", d->L.clip_count);
            d->state = -1;
        }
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
// Every batch starts with the full MEMU_SETUP barrier on V.q, including the first
// batch of a new submission. All reads of the previous batch finish before reuse.
// Only feedback must survive to the fence. Reserve the whole budget for generated counts, because
// a GPU-generated dispatch can exceed a smaller buffer before any feedback arrives.
enum { NARENA = 6 };
typedef struct { VkBuffer buf; VkDeviceMemory mem; uint32_t words; } output;
typedef struct { VkBuffer ctl; VkDeviceMemory cmem; volatile uint32_t *cp; uint32_t words; uint64_t fence, frame; int used; } arena;
static output *g_output;
static int g_batch_limit = VKA_MEMU_ORDER_MAX;
// The most mesh draws a batch takes (vka_exec.c): 128, fewer after a batch outgrew the arena (vka_memu_next_limit). DM_VK_MESH_EMU_BATCH=<n> (live) fixes it instead
int vka_memu_batch_limit(void) {
    int f = VKA_ENV("DM_VK_MESH_EMU_BATCH", 0);
    return f > 0 ? f < VKA_MEMU_ORDER_MAX ? f : VKA_MEMU_ORDER_MAX : g_batch_limit;
}
static arena g_ar[NARENA]; static int g_cur = -1;
static void output_free(void *arg) {
    output *a = arg;
    if (a->buf) vk.vkDestroyBuffer(V.dev, a->buf, NULL);
    if (a->mem) vk.vkFreeMemory(V.dev, a->mem, NULL);
    free(a);
}
static output *output_make(uint32_t words) {
    output *a = calloc(1, sizeof *a);
    if (!a) return NULL;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = (VkDeviceSize)words * 4, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &a->buf)) { free(a); return NULL; }
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, a->buf, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0); if (t == UINT32_MAX) t = vka_mem_type(mr.memoryTypeBits, 0, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &a->mem)) {
        a->mem = VK_NULL_HANDLE;
        output_free(a);
        return NULL;
    }
    if (vk.vkBindBufferMemory(V.dev, a->buf, a->mem, 0)) {
        output_free(a);
        return NULL;
    }
    a->words = words;
    vka_mem_grew(mr.size);
    return a;
}
// A refused allocation says nothing about the next submission. Avoid repeating
// it for every batch while recording this one, but still allow smaller growth.
static uint32_t g_failed_words;
static int output_prepare(uint32_t bound, uint32_t limit) {
    if (g_output && g_output->words <= limit && (bound <= g_output->words || g_output->words == limit)) return 1;
    uint32_t want = vka_memu_reserve(bound, limit);
    if (g_failed_words && want >= g_failed_words) return g_output != NULL;
    output *next = output_make(want);
    if (!next) g_failed_words = want;
    // Preserve mesh rendering on devices that cannot allocate the full range.
    // A small direct draw may already have allocated less than the old
    // initial capacity when the first GPU-generated batch arrives.
    if (!next && want > (16u << 18) && (!g_output || g_output->words < (16u << 18)))
        next = output_make(16u << 18);
    if (!next && !g_output) return 0;
    if (next) {
        // Inline replay reserves its fence only at commit. Earlier batches in
        // this command buffer can still reference the old output.
        if (g_output) vka_after(vka_exec_cur_fence(), output_free, g_output);
        g_output = next;
    }
    VLOG("mesh draws through compute: shared output %.1f MiB, requested %.1f MiB",
         g_output->words / 262144.0, want / 262144.0);
    return 1;
}
static int control_make(arena *a) {
    VkMemoryRequirements mr;
    uint32_t t;
    VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 64, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (vk.vkCreateBuffer(V.dev, &ci, NULL, &a->ctl)) { a->ctl = VK_NULL_HANDLE; return 0; }
    vk.vkGetBufferMemoryRequirements(V.dev, a->ctl, &mr);
    t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ci2 = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t}; void *p = NULL;
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ci2, NULL, &a->cmem)) {
        vk.vkDestroyBuffer(V.dev, a->ctl, NULL);
        a->ctl = VK_NULL_HANDLE;
        return 0;
    }
    if (vk.vkBindBufferMemory(V.dev, a->ctl, a->cmem, 0) ||
        vk.vkMapMemory(V.dev, a->cmem, 0, VK_WHOLE_SIZE, 0, &p)) {
        vk.vkDestroyBuffer(V.dev, a->ctl, NULL);
        vk.vkFreeMemory(V.dev, a->cmem, NULL);
        a->ctl = VK_NULL_HANDLE;
        return 0;
    }
    a->cp = p; a->cp[VKA_MEMU_CTL_CAP] = a->cp[VKA_MEMU_CTL_OVERFLOW] = a->cp[VKA_MEMU_CTL_ASKED] = 0;
    return 1;
}
int vka_memu_arena(VkCommandBuffer cb, uint32_t bound, VkBuffer *buf, VkBuffer *ctl, uint32_t *cap) {
    static uint32_t limit_words;
    if (g_cur < 0) limit_words = vka_memu_words(VKA_ENV("DM_VK_MESH_EMU_MB", 256), V.props.limits.maxStorageBufferRange);
    if (!output_prepare(bound, limit_words)) {
        VRED_ONCE("mesh draws through compute: no output buffer, skipping mesh draws");
        return 0;
    }
    uint32_t capacity = g_output->words < limit_words ? g_output->words : limit_words;
    if (g_cur < 0) {
        uint64_t done = vka_done(); int k = -1;
        for (int i = 0; i < NARENA && k < 0; i++) if (g_ar[i].ctl && !g_ar[i].used && g_ar[i].fence <= done) k = i;
        for (int i = 0; i < NARENA && k < 0; i++) if (!g_ar[i].ctl) k = i;
        if (k < 0) {
            // Every control buffer is still in flight: wait for the earliest one whose fence is already on the queue (never an unsignalled parked commit, which this thread would release later)
            uint64_t queued = vka_fence_queued(), best_f = UINT64_MAX; int best = -1;
            for (int i = 0; i < NARENA; i++) if (g_ar[i].ctl && !g_ar[i].used && g_ar[i].fence <= queued && g_ar[i].fence < best_f) { best_f = g_ar[i].fence; best = i; }
            if (best >= 0 && vka_wait_done(best_f, vka_hang_ns())) k = best;
        }
        if (k < 0) { VRED_ONCE("mesh draws through compute: more than %d submissions in flight with them; the draws of this one are skipped", NARENA); return 0; }
        arena *a = &g_ar[k];
        if (!a->ctl && !control_make(a)) {
            VRED_ONCE("mesh draws through compute: no control buffer, skipping mesh draws");
            return 0;
        }
        static uint32_t peak;
        uint32_t asked = a->cp[VKA_MEMU_CTL_ASKED];
        if (asked > peak) {
            if (!peak || (asked >> 18) != (peak >> 18))
                VLOG("mesh peak at replay frame %llu: %s%.2f MiB requested, %.2f MiB reserved",
                     (unsigned long long)a->frame, asked == UINT32_MAX ? "at least " : "", asked / 262144.0, a->words / 262144.0);
            peak = asked;
        }
        // A later batch can grow the output and hide a loss at an earlier capacity.
        uint32_t lost_at = a->cp[VKA_MEMU_CTL_CAP];
        if (lost_at) {
            static unsigned reports;
            if (reports++ < 32) {
                uint32_t kind = a->cp[VKA_MEMU_CTL_KIND];
                VLOG("mesh overflow at replay frame %llu, fence %llu: %u draws, %s at word %u, %u groups x %u words, capacity %u words",
                     (unsigned long long)a->frame, (unsigned long long)a->fence, a->cp[VKA_MEMU_CTL_BATCH],
                     kind == 1 ? "task payload" : kind == 2 ? "task-generated mesh" : "mesh",
                     a->cp[VKA_MEMU_CTL_BASE], a->cp[VKA_MEMU_CTL_GROUPS], a->cp[VKA_MEMU_CTL_STRIDE], lost_at);
            }
            int limit = vka_memu_next_limit(g_batch_limit, a->cp[VKA_MEMU_CTL_OVERFLOW]);
            if (lost_at + (vka_memu_spv_safe ? 1u : 0u) >= capacity && limit < g_batch_limit) {
                VLOG("mesh draws through compute: %u draws exceeded the %u MiB arena, limiting batches to %d draws",
                     ~a->cp[VKA_MEMU_CTL_OVERFLOW], lost_at >> 18, limit);
                g_batch_limit = limit;
            }
            VRED_ONCE("mesh draws through compute: a batch exceeded the %.1f MiB arena: some mesh workgroups were not drawn", lost_at / 262144.0);
        }
        a->frame = vka_exec_frame();
        a->used = 1; g_cur = k;
        vk.vkCmdFillBuffer(cb, a->ctl, 0, 64, 0);   // (outside a pass; the batch's barrier after it)
    }
    arena *a = &g_ar[g_cur]; a->words = capacity; *buf = g_output->buf; *ctl = a->ctl; *cap = a->words;
    return 1;
}
void vka_memu_retire(uint64_t fence) {
    g_failed_words = 0;
    if (g_cur >= 0) { g_ar[g_cur].fence = fence; g_ar[g_cur].used = 0; g_cur = -1; }
}

// ---------- The helper passes ----------
int vka_memu_helpers(VkPipeline *setup, VkPipeline *dist, VkPipelineLayout *layout, VkDescriptorSetLayout *set_layout) {
    static VkDescriptorSetLayout sl; static int state, push; static VkPipeline ps, pd; static VkPipelineLayout pl;
    if (!state) {
        state = -1;
        VkDescriptorSetLayoutBinding b[3]; for (uint32_t i = 0; i < 3; i++) b[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
        // Match the draw layouts. On Qualcomm 512.676 pushed helper bindings
        // can read unrelated words for the record or task counts.
        push = V.push_desc && V.max_push >= 3 && VKA_ENV("DM_VK_PUSH_DRAW", !V.qcom_old);
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = push ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0, .bindingCount = 3, .pBindings = b};
        VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
        if (vk.vkCreateDescriptorSetLayout(V.dev, &li, NULL, &sl)) { VRED("mesh draws through compute: cannot create the helper descriptor layout; the mesh draws are skipped"); return 0; }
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
    *setup = ps; *dist = pd; *layout = pl; *set_layout = push ? VK_NULL_HANDLE : sl; return 1;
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
