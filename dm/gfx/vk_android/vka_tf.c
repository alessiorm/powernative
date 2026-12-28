// NVN transform feedback on the Vulkan replay (Pokemon Legends: Arceus skins its people and Pokemon this way: a vertex shader writes the skinned vertices
// into buffers under rasterizer discard, and the character draws read those buffers as vertex streams; without the capture they drew nothing).
//
// How it reaches the replay: nvnCommandBufferBindTransformFeedbackBuffer(s) record OP_TF_BIND (the four buffers, kept in the queue's vka_dstate), Begin / End / Pause /
// Resume record OP_TF_STATE (with the game's 32-byte control buffer), and a draw while feedback is on captures. What is captured is not in the commands: the vertex
// shader's control section declares it, and that section is only valid inside nvnProgramSetShaders, so its layout is noted there by shader key (nvn_tf_ctl_note).
//
// The capture is VK_EXT_transform_feedback's, as in nx2android's Vulkan backend. The shader library's modules carry no capture, so a capturing draw draws with a
// variant of its vertex shader (a shader of another key, like the instanced variants: neither the pipeline table nor the prewarm list takes it for the library's) whose
// modules get the Xfb decorations when they are made (vka_tf_spv.c vka_spv_xfb through vka_shader.c prep_words). No library is built again and no pipeline key changes.
// The draw captures into staging memory of the replay's own, and when the pass ends (vka_rp_end; an End or Pause ends it) the bytes are copied into the game's
// buffers: the game's memory pools need no transform feedback usage, so their buffers are made as before. The bytes written are counted here (vertices x stride, as
// nvn_mtl.m's tf_prepare does on the GPU): only direct draws of point, line or triangle lists from the vertex stage are captured. At End / Pause the counts go into the
// control buffer in nvn_feedback.h's form, which nvnCommandBufferDrawTransformFeedback's indirect draw reads (hle_nvn.c).
// Whatever cannot be captured (no extension, DM_VK_XFB=0, a layout or module the rewrite does not take, another kind of draw) logs its reason once and the draw is made
// as before this file: skipped under rasterizer discard, else drawn without capture
//
// Geometry captures (the profile's xfb_gs; DM_VK_XFB_GS=0 / 1 overrides it): a geometry shader that writes the feedback (Xenoblade Chronicles 3 - Nintendo Switch 2
// Edition's GPU particles: a geometry shader emits each particle's state as a point, and the next frame's update and the particle draws read them back with
// nvnCommandBufferDrawTransformFeedback). Its layout is in its NVN2 control section (vka_tf_spv.c), read only with xfb_gs on. A geometry shader may emit any number of
// vertices, so the CPU cannot count them: each control buffer gets a slot of its own, with staging of the bound buffers' size and four GPU byte counters. The first
// capture after the control's Begin starts at 0, each later one appends from the counters (a pass is ended between two of them, so the counters' writes are ordered
// before the next read); at End / Pause the staging is copied into the game's buffers and the counters into the control buffer's byte offsets, and a
// DrawTransformFeedback of that control draws by the counter (vkCmdDrawIndirectByteCountEXT); when its last End / Pause had no geometry capture since its Begin (a
// vertex-only capture reusing the control, say), the draw reads the control buffer's record, as for a control with no slot. An End / Pause goes by the capture in
// effect (the Begin / Resume, or a Pause not yet ended or resumed), not by the state its control buffer kept: it copies back the slot that capture's geometry captures
// went into (after a Resume, the resumed control's slot), kept under the End's control, and clears a slot that control kept from an earlier capture (the two slots
// swap controls); with no capture in effect an End copies back only a slot with captures not yet ended (vka_tf_gs_end_slot). There is no Resume for them in this
// version. The copy back at End /
// Pause is a compute pass (xfb/xfb_copy.comp) that writes only the bytes below the GPU byte counter, so every byte past what the captures since the Begin wrote stays
// the game's own; a capture whose bound range is not wholly in placed guest RAM is refused. The pass's SPIR-V (vka_xfb_copy_spv.h) is made by xfb/spv.py and not kept in
// the tree: without it geometry captures are off, as before them. A slot keeps its staging; a staging buffer replaced by a larger one is destroyed once the fence of
// the last submission that used it is done (stamped at that submission's commit, vka_tf_commit); a slot idle for VKA_TF_GS_IDLE frames whose fence is done may be
// given to another control buffer; all staging together stays within VKA_TF_GS_BUDGET (vka_tf.h)
#if defined(__ANDROID__)
#include "vka_tf.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if __has_include("game_profile.h")
#include "game_profile.h"
#endif
#ifndef DM_GAME_XFB_GS
#define DM_GAME_XFB_GS 0   // (game.tsv xfb_gs)
#endif
#if __has_include("vka_xfb_copy_spv.h")
#include "vka_xfb_copy_spv.h"   // SPV_XFB_COPY: xfb/xfb_copy.comp, made by dm/gfx/vk_android/xfb/spv.py (not in the tree)
#define XFB_COPY_SPV 1
#else
#define XFB_COPY_SPV 0
#endif
uint64_t vka_frame(void);   // (vka_exec.c)

#define VKA_TF_KEY_XOR 0x5846425f43415054ull   // a capture variant's key: its base shader's key XOR this
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
// Capture layouts by library key, noted at nvnProgramSetShaders (the game's threads); st: 1 read, -1 a form not known
typedef struct { uint64_t key; int st; vka_tf_layout L; } lay_ent;
static lay_ent *g_lay; static int g_nlay, g_clay;
// The variants made, by base shader (v NULL: refused, logged); the replay thread makes them, a module-making thread reads L by v's key (vka_tf_prep)
enum { NVAR = 256 };
static struct { vka_shader *s, *v; vka_tf_layout L; int gs; _Atomic int bad; } g_var[NVAR]; static _Atomic int g_nvar;   // bad: a geometry variant's module was not made to capture (vka_tf_prep)
static uint32_t g_max_loc, g_max_stride, g_max_bufs; static VkDeviceSize g_max_size;
static uint32_t g_max_loc_gs, g_max_total_gs; static int g_tf_draw;

// Geometry captures (and the NVN2 layouts they need). Without the copy pass's SPIR-V they are off, whatever the key: the game's draws are made as without the key
static int gs_on(void) {
    int key = VKA_ENV("DM_VK_XFB_GS", DM_GAME_XFB_GS) != 0;
#if !XFB_COPY_SPV
    if (key) VRED_ONCE("transform feedback (xfb_gs): the shaders are not in this build (vka_xfb_copy_spv.h, made by dm/gfx/vk_android/xfb/spv.py): geometry captures off");
#endif
    return vka_tf_gs_on(key, XFB_COPY_SPV);
}
// An NVN2 section's capture range: read only with xfb_gs on, and only within the section's own length (u32 at +0x98, or at +0x30: Donkey Kong Bananza's files hold it
// there; the smaller when both are plausible). The first 0xd8 bytes are read as hle_nvn.c's key does; the rest through the guest memory reader
static void nvn2_note(uint64_t key, const uint8_t *c) {
    if (!gs_on()) return;
    uint32_t a, e, l98, l30; memcpy(&a, c + 0xc4, 4); memcpy(&e, c + 0xc8, 4);
    if (a == e) return;   // (no capture: almost every shader)
    memcpy(&l98, c + 0x98, 4); memcpy(&l30, c + 0x30, 4);
    uint32_t n = l98 >= 0xd0 && l98 <= 0x400 ? l98 : 0xd8;
    if (l30 >= 0xd0 && l30 <= 0x400 && l30 < n) n = l30;
    lay_ent en; en.key = key; memset(&en.L, 0, sizeof en.L);
    static uint8_t buf[0x400];   // (the game's threads: under g_mu)
    pthread_mutex_lock(&g_mu);
    if (e > n || a > e) en.st = -1;
    else { memcpy(buf, c, 0xd8); en.st = e <= 0xd8 || !plat_mem_read((uint64_t)(uintptr_t)c + 0xd8, buf + 0xd8, e - 0xd8) ? vka_tf_layout_read(buf, e, &en.L) : -1; }
    int i = 0, added = 0; while (i < g_nlay && g_lay[i].key != en.key) i++;
    if (i == g_nlay && g_nlay < 16384) {
        if (g_nlay == g_clay) { int cc = g_clay ? 2 * g_clay : 64; lay_ent *nn = realloc(g_lay, (size_t)cc * sizeof *nn); if (nn) { g_lay = nn; g_clay = cc; } }
        if (g_nlay < g_clay) { g_lay[g_nlay++] = en; added = 1; }
    }
    pthread_mutex_unlock(&g_mu);
    if (added) VLOG("transform feedback: shader %016llx: NVN2 capture section [%#x, %#x) of %#x: %s", (unsigned long long)key, a, e, n, en.st > 0 ? "read" : "a form not known");
}
void nvn_tf_ctl_note(const uint8_t key[8], const void *control) {   // hle_nvn.c, for each stage of a program whose key was made (the section is readable for 0x760 bytes there)
    { const uint8_t *c = control; uint32_t magic, ver; memcpy(&magic, c, 4); memcpy(&ver, c + 4, 4);
      if (magic == 0x98761234u && ver == 0xc9) { nvn2_note(vka_shlib_key(key), c); return; } }   // (an NVN2 section: read only with xfb_gs, above)
    lay_ent e; e.st = vka_tf_layout_read(control, 0x760, &e.L);
    if (!e.st) return;
    e.key = vka_shlib_key(key);
    pthread_mutex_lock(&g_mu);
    int i = 0; while (i < g_nlay && g_lay[i].key != e.key) i++;
    if (i == g_nlay && g_nlay < 16384) {
        if (g_nlay == g_clay) { int c = g_clay ? 2 * g_clay : 64; lay_ent *n = realloc(g_lay, (size_t)c * sizeof *n); if (n) { g_lay = n; g_clay = c; } }
        if (g_nlay < g_clay) g_lay[g_nlay++] = e;
    }
    pthread_mutex_unlock(&g_mu);
}
static void caps(void) {
    if (g_max_loc) return;
    VkPhysicalDeviceTransformFeedbackPropertiesEXT tp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &tp};
    vk.vkGetPhysicalDeviceProperties2(V.pd, &p2);
    g_max_bufs = tp.maxTransformFeedbackBuffers; g_max_stride = tp.maxTransformFeedbackBufferDataStride; g_max_size = tp.maxTransformFeedbackBufferSize;
    uint32_t l = p2.properties.limits.maxVertexOutputComponents / 4; g_max_loc = l < 1 ? 1 : l > 32 ? 32 : l;
    uint32_t lg = p2.properties.limits.maxGeometryOutputComponents / 4; g_max_loc_gs = lg < 1 ? 1 : lg > 32 ? 32 : lg;
    g_max_total_gs = p2.properties.limits.maxGeometryTotalOutputComponents; g_tf_draw = tp.transformFeedbackDraw && vk.vkCmdDrawIndirectByteCountEXT;
    VLOG("transform feedback: VK_EXT_transform_feedback, %u buffers of at most %llu bytes, stride at most %u, %u vertex output locations", g_max_bufs, (unsigned long long)g_max_size, g_max_stride, g_max_loc);
    if (gs_on()) VLOG("transform feedback: geometry captures on (xfb_gs / DM_VK_XFB_GS): %u geometry output locations, %u total output components, draws by byte count %s",
                      g_max_loc_gs, g_max_total_gs, g_tf_draw ? "yes" : "NO (geometry captures refused)");
}
// The capture variant of vertex shader s (or geometry shader s, gs) and its layout; NULL = it cannot capture (logged when first asked)
static vka_shader *variant(vka_shader *s, int gs, const vka_tf_layout **L, int *vi) {
    int nv = atomic_load(&g_nvar);
    for (int i = 0; i < nv; i++) if (g_var[i].s == s) { *L = &g_var[i].L; *vi = i; return gs && atomic_load(&g_var[i].bad) ? NULL : g_var[i].v; }
    if (nv == NVAR) { VRED_ONCE("transform feedback: more than %d capturing vertex shaders: the rest are not captured", NVAR); return NULL; }
    caps();
    vka_shader *v = NULL; vka_tf_layout lay = {0}; int st = 0; char err[256] = "";   // (lay is kept with a refused shader too: never left unset)
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < g_nlay; i++) if (g_lay[i].key == s->key) { st = g_lay[i].st; lay = g_lay[i].L; break; }
    pthread_mutex_unlock(&g_mu);
    if (!st) snprintf(err, sizeof err, "no capture layout was noted for it (its control section declares none, or its program came from a capture file)");
    else if (st < 0) snprintf(err, sizeof err, "its control section's capture layout has a form not known");
    else if (vka_shader_is_variant(s) || (s->e->flags & DMSH_VK_F_SUBGROUP)) snprintf(err, sizeof err, "it is a variant already, or has subgroup operations");
    else if (gs && s->gs_fx > 0) snprintf(err, sizeof err, "it writes memory (%d writes under a claim)", s->gs_fx);
    else if (gs && VKA_ENV("DM_VK_GS_FILL", V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY)) snprintf(err, sizeof err, "its empty runs are filled with a degenerate primitive (DM_VK_GS_FILL), which a capture would write");
    else {
        for (uint32_t b = 0; b < 4 && !err[0]; b++) if (lay.stride[b] && (b >= g_max_bufs || lay.stride[b] > g_max_stride))
            snprintf(err, sizeof err, "buffer %u of stride %u is past the device's %u buffers of stride %u", b, lay.stride[b], g_max_bufs, g_max_stride);
        size_t nb = 0, on = 0; uint32_t *w = err[0] ? NULL : vka_shader_memu_words(s, &nb, err, sizeof err);   // (the base module's words, as the library has them)
        uint32_t *o = !w ? NULL : gs ? vka_spv_xfb_gs(w, nb / 4, &lay, g_max_loc_gs, g_max_total_gs, &on, err, sizeof err)
                                     : vka_spv_xfb(w, nb / 4, &lay, g_max_loc, &on, err, sizeof err);   // tried here, so a draw only takes a variant whose modules will capture
        int ok = o != NULL; free(w); free(o);
        if (ok && (v = calloc(1, sizeof *v))) {
            *v = *s; memset(v->mods, 0, sizeof v->mods); memset(v->frz, 0, sizeof v->frz); v->vin = v->fout = NULL; v->img = NULL; v->tex = NULL; v->gslink = NULL;
            v->gs_claim = VK_NULL_HANDLE; v->memu_d = NULL; v->key = s->key ^ VKA_TF_KEY_XOR;
        } else if (ok) snprintf(err, sizeof err, "no memory");
    }
    const char *sn = gs ? "geometry" : "vertex";
    if (v) VLOG("transform feedback: %s shader %016llx captures %u + %u + %u + %u outputs into buffers of stride %u / %u / %u / %u", sn, (unsigned long long)s->key,
                lay.n[0], lay.n[1], lay.n[2], lay.n[3], lay.stride[0], lay.stride[1], lay.stride[2], lay.stride[3]);
    else VRED("transform feedback: %s shader %016llx is not captured: %s", sn, (unsigned long long)s->key, err);
    pthread_mutex_lock(&g_mu);
    g_var[nv].s = s; g_var[nv].v = v; g_var[nv].L = lay; g_var[nv].gs = gs; atomic_store(&g_var[nv].bad, 0); atomic_store(&g_nvar, nv + 1);
    pthread_mutex_unlock(&g_mu);
    *L = &g_var[nv].L; *vi = nv;
    return v;
}
void vka_tf_prep(uint64_t key, uint32_t **w, size_t *nb) {
    int nv = atomic_load(&g_nvar), i = 0;
    if (!nv) return;   // (no capture variant was made: every game without transform feedback)
    while (i < nv && !(g_var[i].v && g_var[i].v->key == key)) i++;
    if (i == nv) return;
    size_t on = 0; char err[256];
    uint32_t *o = g_var[i].gs ? vka_spv_xfb_gs(*w, *nb / 4, &g_var[i].L, g_max_loc_gs, g_max_total_gs, &on, err, sizeof err)
                              : vka_spv_xfb(*w, *nb / 4, &g_var[i].L, g_max_loc, &on, err, sizeof err);
    if (!o) {   // (it was, when the variant was made). A geometry variant is not captured from then on: its draws begin no capture (vka_tf_begin)
        if (g_var[i].gs) atomic_store(&g_var[i].bad, 1);
        VRED("transform feedback: module of %s shader %016llx not made to capture: %s", g_var[i].gs ? "geometry" : "vertex", (unsigned long long)(key ^ VKA_TF_KEY_XOR), err); return; }
    free(*w); *w = o; *nb = on * 4;
}

// ---------- Staging memory: what a pass's draws capture, until the pass ends ----------
enum { NCHUNK = 16, NPEND = 64 };
static struct { VkBuffer buf; VkDeviceMemory mem; VkDeviceSize size, used; } g_ch[NCHUNK]; static int g_nch;
static struct { int ch; VkDeviceSize off, len; uint64_t dst; } g_pend[NPEND]; static int g_npend;
static int stage_fits(VkDeviceSize n) { for (int i = 0; i < g_nch; i++) if (g_ch[i].size - g_ch[i].used >= n) return i; return -1; }
static int buf_make(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *pbuf, VkDeviceMemory *pmem) {   // device-local when it can; 0 = none made
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage};
    VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE;
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &buf)) return 0;
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, buf, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0); if (t == UINT32_MAX) t = vka_mem_type(mr.memoryTypeBits, 0, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &mem) || vk.vkBindBufferMemory(V.dev, buf, mem, 0)) {
        if (mem) vk.vkFreeMemory(V.dev, mem, NULL);
        vk.vkDestroyBuffer(V.dev, buf, NULL); return 0; }
    vka_mem_grew(mr.size);
    *pbuf = buf; *pmem = mem; return 1;
}
static int stage_get(VkDeviceSize n) {   // the chunk with n bytes free at its `used`, made when none has them; -1 = none
    int i = stage_fits(n);
    if (i >= 0 || g_nch == NCHUNK) return i;
    VkDeviceSize size = n > (4u << 20) ? (n + 0xffff) & ~(VkDeviceSize)0xffff : 4u << 20;
    VkBuffer buf; VkDeviceMemory mem;
    if (!buf_make(size, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &buf, &mem)) return -1;
    g_ch[g_nch].buf = buf; g_ch[g_nch].mem = mem; g_ch[g_nch].size = size; g_ch[g_nch].used = 0;
    VLOG("transform feedback: %llu KiB of staging memory (chunk %d)", (unsigned long long)(size >> 10), g_nch + 1);
    return g_nch++;
}

// ---------- Geometry captures: a slot per control buffer (the replay thread) ----------
enum { NSLOT = 64, NKLOG = 64 };
// bc: its captures since the Begin and how its last End / Pause went, which decide its control's DrawTransformFeedback (vka_tf_gs_bc); open: captures since a Begin
// not yet ended; used: named by commands since the last commit; fence: the last commit fence of a submission that named it (0 = none yet); last: the frame of its last use
typedef struct { uint64_t ctl, dst[4]; VkBuffer stg[4]; VkDeviceMemory mem[4]; VkDeviceSize size[4], cap[4]; uint16_t stride[4]; uint32_t mask; vka_tf_gs_bc bc; int noresume, open, used;
                 uint64_t fence, last; } gs_slot;
static gs_slot g_slot[NSLOT]; static int g_nslot;
static VkBuffer g_cnt; static VkDeviceMemory g_cnt_mem; static int g_cnt_failed;   // NSLOT x 16 bytes: four byte counters a slot
static uint64_t g_cur_ctl; static int g_cur_open, g_cur_paused, g_cur_slot = -1;   // the control buffer of the Begin / Resume in effect, a Pause of it not yet ended or resumed, and the slot its captures went into (-1: none yet)
static int g_cnt_dirty;   // an End wrote counters since the last barrier: a later read is ordered by ending the pass (vka_tf_flush's barrier)
static struct { int on, slot, var; uint32_t nb; uint64_t key; char line[512]; } G;   // the geometry capture of the draw being made; line: its shader's first-capture line, logged once the capture is made
static int g_stage;
static uint64_t g_gs_cap, g_gs_skip, g_gs_drawn, g_gs_bc, g_gs_bc_none, g_gs_copy, g_gs_retired, g_gs_evicted, g_gs_over;   // geometry captures made, refused draws (skipped / drawn without capture), byte-count draws, those drawn as nothing (their copy back dropped), copy-back dispatches, staging buffers destroyed, slots given to another control, budget refusals
static uint64_t g_gs_held;   // staging bytes held by the slots and not yet destroyed (the retired ones included): within VKA_TF_GS_BUDGET
// Staging buffers replaced by larger ones: destroyed once their fence is done (fence 0: named by the submission being recorded, stamped at its commit)
typedef struct { VkBuffer buf; VkDeviceMemory mem; VkDeviceSize bytes; uint64_t fence; } gs_ret;
static gs_ret *g_ret; static int g_nret, g_cret;
static struct { uint64_t key; uint32_t done; } g_klog[NKLOG]; static int g_nklog;
int vka_tf_stage(void) { return g_stage; }
static int slot_find(uint64_t ctl) { for (int i = 0; i < g_nslot; i++) if (g_slot[i].ctl == ctl) return i; return -1; }
static int slot_bc(uint64_t ctl) { int k = slot_find(ctl); return k >= 0 && vka_tf_gs_bc_pick(&g_slot[k].bc, g_slot[k].mask) ? k : -1; }   // the slot a DrawTransformFeedback of ctl is drawn (or skipped) by
static void slot_use(gs_slot *s) { s->used = 1; s->last = vka_frame(); }
// One line per geometry shader the first time it is captured, and the first time it is refused (a reason of its own once more): the draw's facts
static void gs_log(const vka_shader *gs, const vka_shader *vs, int cap, int why_id, const char *why, const vka_dstate *d, const p_draw *dw, const p_draw_idx *di) {
    int i = 0; while (i < g_nklog && g_klog[i].key != gs->key) i++;
    if (i == g_nklog) { if (g_nklog == NKLOG) return; g_klog[g_nklog].key = gs->key; g_klog[g_nklog++].done = 0; }
    uint32_t bit = cap ? 1u : 2u << (why_id & 15);
    if (g_klog[i].done & bit) return;
    if (!cap) g_klog[i].done |= bit;   // (a capture's bit: set when it is made)
    uint64_t ind = dw ? dw->ind : di->ind; int prim = dw ? dw->prim : di->prim;
    char line[512];
    snprintf(line, sizeof line, "transform feedback: geometry shader %016llx (vertex %016llx) %s%s: %s %s draw%s, primitive %d, %d vertices x %d instances, rasterizer discard %d, buffers %llu / %llu / %llu / %llu bytes",
             (unsigned long long)gs->key, (unsigned long long)(vs ? vs->key : 0), cap ? "captured" : "refused: ", cap ? "" : why, ind ? "indirect" : "direct", di ? "indexed" : "plain",
             !ind ? "" : dw && dw->xfb && ind >= 16 && slot_bc(ind - 16) >= 0 ? " (by a geometry capture's control)" : " (not a geometry capture's control)",
             prim, dw ? dw->count : di->count, dw ? dw->instances : di->instances, d->rast_discard,
             (unsigned long long)d->tf[0].size, (unsigned long long)d->tf[1].size, (unsigned long long)d->tf[2].size, (unsigned long long)d->tf[3].size);
    if (cap) snprintf(G.line, sizeof G.line, "%s", line); else VRED("%s", line);   // (a capture's line: when it is made, vka_tf_end)
}
// The copy pass (xfb/xfb_copy.comp): made at the first geometry capture; a failure is kept (geometry captures are then refused)
static struct { int state; VkDescriptorSetLayout dsl; VkPipelineLayout lay; VkPipeline p; char why[96]; } C;
static int copy_ready(void) {
    if (C.state) return C.state > 0;
    C.state = -1;
    if (!XFB_COPY_SPV) { snprintf(C.why, sizeof C.why, "not in this build"); return 0; }
    if (!V.push_desc) { snprintf(C.why, sizeof C.why, "no push descriptors"); return 0; }
    VkDescriptorSetLayoutBinding b[3];
    for (uint32_t i = 0; i < 3; i++) b[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 3, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 20};
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &C.dsl);
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &C.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &C.lay);
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
#if XFB_COPY_SPV
    mi.codeSize = sizeof SPV_XFB_COPY; mi.pCode = SPV_XFB_COPY;
#endif
    VkShaderModule m = VK_NULL_HANDLE;
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                      .module = m, .pName = "main"}, .layout = C.lay};
    if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &C.p);
    if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
    if (r) { snprintf(C.why, sizeof C.why, "its pipeline was not made (%d)", r); return 0; }
    C.state = 1;
    VLOG("transform feedback: geometry captures' copy pass made (copies only the bytes below the GPU byte count)");
    return 1;
}
// The bound range [addr, addr + size) run by run as the copy pass takes it: 0 = all of it, else vka_tf_gs_run_check's reason (4: a run past the storage-buffer range)
static int gs_runs_ok(uint64_t addr, uint64_t size, uint64_t *at) {
    for (uint64_t done = 0; done < size;) {
        VkBuffer gb; VkDeviceSize o; uint64_t n = vka_addr_run(addr + done, size - done, &gb, &o), bo, bl, w;
        int why = vka_tf_gs_run_check(done, n, size, o);
        if (!why && !vka_tf_gs_window(o, n, V.sb_align, V.sb_range, &bo, &bl, &w)) why = 4;
        if (why) { *at = addr + done; return why; }
        done += n;
    }
    return 0;
}
static const char *const k_run_why[] = {"", "is not wholly in placed guest RAM", "is not word-aligned in its guest buffer", "is split inside a word", "has a part past the storage-buffer range"};
// Staging buffers retired: the done ones destroyed (the replay thread: at commit, and before a budget refusal)
static void gs_reap(void) {
    uint64_t dn = vka_done(); int j = 0;
    for (int i = 0; i < g_nret; i++) {
        if (!vka_tf_gs_done(g_ret[i].fence, dn)) { g_ret[j++] = g_ret[i]; continue; }
        vk.vkDestroyBuffer(V.dev, g_ret[i].buf, NULL); vk.vkFreeMemory(V.dev, g_ret[i].mem, NULL);
        g_gs_held -= g_ret[i].bytes; g_gs_retired++;
    }
    g_nret = j;
}
static int gs_retire(VkBuffer b, VkDeviceMemory m, VkDeviceSize bytes, uint64_t fence) {   // 0 = no host memory for the list (the buffer is then kept: never freed early)
    if (g_nret == g_cret) { int c = g_cret ? 2 * g_cret : 16; gs_ret *n = realloc(g_ret, (size_t)c * sizeof *n); if (!n) return 0; g_ret = n; g_cret = c; }
    g_ret[g_nret++] = (gs_ret){b, m, bytes, fence};
    return 1;
}
void vka_tf_commit(uint64_t fence) {   // vka_exec.c sub_commit: what the submission named is stamped with its fence; staging retired and done is destroyed
    if (!g_nslot && !g_nret) return;   // (every game without geometry captures)
    for (int i = 0; i < g_nslot; i++) if (g_slot[i].used) { g_slot[i].fence = vka_tf_gs_stamp(g_slot[i].fence, fence); g_slot[i].used = 0; }
    for (int i = 0; i < g_nret; i++) if (!g_ret[i].fence) g_ret[i].fence = fence;
    gs_reap();
}
// A slot for another control buffer when all are taken: an idle one (vka_tf_gs_evict_pick), its staging kept for the new control (its fence is done). -1 = none
static int gs_evict(void) {
    vka_tf_gs_age a[NSLOT];
    for (int i = 0; i < g_nslot; i++) a[i] = (vka_tf_gs_age){g_slot[i].open, g_slot[i].used, g_slot[i].fence, g_slot[i].last};
    int k = vka_tf_gs_evict_pick(a, g_nslot, vka_done(), vka_frame(), VKA_TF_GS_IDLE);
    if (k < 0) return -1;
    gs_slot *s = &g_slot[k], keep = *s;
    memset(s, 0, sizeof *s);
    memcpy(s->stg, keep.stg, sizeof s->stg); memcpy(s->mem, keep.mem, sizeof s->mem); memcpy(s->cap, keep.cap, sizeof s->cap); s->fence = keep.fence;
    if (g_cur_slot == k) g_cur_slot = -1;
    g_gs_evicted++;
    VLOG("transform feedback: geometry capture slot %d: control %#llx idle since frame %llu, given to another control buffer", k, (unsigned long long)keep.ctl, (unsigned long long)keep.last);
    return k;
}
static vka_shader *gs_capture(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d, const p_draw *dw, const p_draw_idx *di) {
    #define GREF(id, ...) do { snprintf(why, sizeof why, __VA_ARGS__); gs_log(sh[2], sh[0], 0, id, why, d, dw, di); return NULL; } while (0)
    char why[256]; caps();
    int prim = dw ? dw->prim : di->prim;
    if (!g_tf_draw) GREF(0, "the device has no draws by byte count (transformFeedbackDraw)");
    if (dw ? dw->mdi_cnt : di->mdi_cnt) GREF(1, "a multi-draw");
    if (di && di->ind) GREF(1, "an indexed indirect draw");
    if (prim == NVN_DRAW_PRIMITIVE_LINE_LOOP || prim == NVN_DRAW_PRIMITIVE_QUADS || prim == NVN_DRAW_PRIMITIVE_QUAD_STRIP || prim == NVN_DRAW_PRIMITIVE_POLYGON || prim > 0xd)
        GREF(2, "primitive type %d", prim);
    if (!g_cur_open || !g_cur_ctl) GREF(3, "no Begin with a control buffer is in effect");
    if (!copy_ready()) GREF(12, "no copy pass for its bytes (%s)", C.why);
    int k = slot_find(g_cur_ctl);
    if (k >= 0 && g_slot[k].noresume) GREF(4, "a capture after a Resume (not done for geometry shaders in this version)");
    const vka_tf_layout *L; int vi = -1; vka_shader *v = variant(sh[2], 1, &L, &vi);
    if (!v) GREF(5, "its module is not made to capture (logged above)");
    uint32_t mask = 0;
    for (int b = 0; b < 4; b++) if (L->stride[b]) {
        if (!d->tf[b].addr || !d->tf[b].size) GREF(6, "buffer %d is not bound", b);
        if (d->tf[b].size > VKA_TF_GS_BUF_MAX || d->tf[b].size > g_max_size) GREF(7, "buffer %d of %llu bytes is past the %llu bytes of staging a geometry capture takes", b, (unsigned long long)d->tf[b].size, (unsigned long long)VKA_TF_GS_BUF_MAX);
        if (L->stride[b] & 3) GREF(13, "buffer %d's stride %u is not whole words", b, L->stride[b]);
        uint64_t at = 0; int rw = gs_runs_ok(d->tf[b].addr, d->tf[b].size, &at);
        if (rw) GREF(14, "buffer %d [%#llx, +%llu) %s at %#llx", b, (unsigned long long)d->tf[b].addr, (unsigned long long)d->tf[b].size, k_run_why[rw], (unsigned long long)at);
        mask |= 1u << b;
    }
    if (!g_cnt && !g_cnt_failed && !buf_make(NSLOT * 16, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &g_cnt, &g_cnt_mem)) g_cnt_failed = 1;
    if (!g_cnt) GREF(8, "no memory for the byte counters");
    if (k >= 0 && g_slot[k].bc.ncap) {   // (appending: the same buffers as this Begin's first capture)
        gs_slot *s = &g_slot[k];
        for (int b = 0; b < 4; b++) if ((mask >> b & 1) && (s->dst[b] != d->tf[b].addr || s->size[b] != d->tf[b].size || s->stride[b] != L->stride[b]))
            GREF(10, "buffer %d is not the one this control's earlier captures since its Begin wrote", b);
        if (mask != s->mask) GREF(10, "buffers other than this control's earlier captures since its Begin");
    }
    if (k < 0) {
        if (g_nslot < NSLOT) { k = g_nslot++; memset(&g_slot[k], 0, sizeof g_slot[k]); }
        else if ((k = gs_evict()) < 0) GREF(9, "more than %d control buffers of geometry captures, none idle", NSLOT);
        g_slot[k].ctl = g_cur_ctl;
        slot_use(&g_slot[k]);   // (stamped at the next commit, so even a slot refused below can be given away later)
    }
    gs_slot *s = &g_slot[k];
    VkDeviceSize grow = 0;   // the staging this capture adds (against the slot's own: a slot given away keeps its staging)
    for (int b = 0; b < 4; b++) if (mask >> b & 1) { VkDeviceSize need = (d->tf[b].size + 255) & ~(VkDeviceSize)255; if (s->cap[b] < need) grow += need; }
    if (grow && !vka_tf_gs_budget_ok(g_gs_held, grow, VKA_TF_GS_BUDGET)) {
        gs_reap();
        if (!vka_tf_gs_budget_ok(g_gs_held, grow, VKA_TF_GS_BUDGET)) { g_gs_over++;
            GREF(15, "staging budget of %llu MiB reached (%llu KiB held, of them %d buffers retiring; %llu KiB more needed)", (unsigned long long)(VKA_TF_GS_BUDGET >> 20),
                 (unsigned long long)(g_gs_held >> 10), g_nret, (unsigned long long)(grow >> 10)); }
    }
    for (int b = 0; b < 4; b++) if (mask >> b & 1) {
        VkDeviceSize need = (d->tf[b].size + 255) & ~(VkDeviceSize)255;
        if (s->cap[b] < need) {
            VkBuffer nb; VkDeviceMemory nm;
            if (!buf_make(need, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &nb, &nm))
                GREF(11, "no staging memory of %llu bytes", (unsigned long long)need);
            // The smaller staging is retired, not freed: commands recorded and not yet done may still name it. Destroyed once the fence of the last submission that
            // named it is done (that of the submission being recorded when this one named it: stamped at its commit)
            if (s->stg[b] && !gs_retire(s->stg[b], s->mem[b], s->cap[b], vka_tf_gs_retire_fence(s->used, s->fence)))
                VRED_ONCE("transform feedback: no host memory to retire a geometry capture's staging: it is kept");
            s->stg[b] = nb; s->mem[b] = nm; s->cap[b] = need; g_gs_held += need; slot_use(s);
            VLOG("transform feedback: geometry capture slot %d (control %#llx): %llu KiB of staging for buffer %d (%llu KiB held in all)", k, (unsigned long long)s->ctl,
                 (unsigned long long)(need >> 10), b, (unsigned long long)(g_gs_held >> 10));
        }
        s->dst[b] = d->tf[b].addr; s->size[b] = d->tf[b].size; s->stride[b] = L->stride[b];
    }
    s->mask = mask;
    if (g_cnt_dirty && s->bc.ncap) vka_rp_end();   // an earlier capture's counters are read by this one: ordered by the pass's end (vka_tf_flush)
    G.on = 1; G.slot = k; G.var = vi; G.key = sh[2]->key; G.nb = 32 - (uint32_t)__builtin_clz(mask); G.line[0] = 0;
    gs_log(sh[2], sh[0], 1, 0, "", d, dw, di);
    return v;
    #undef GREF
}

// ---------- The capture state (the replay thread) ----------
static uint64_t g_off[4]; static uint32_t g_verts; static int g_seq;   // bytes written into each buffer and vertices captured since Begin; g_seq: something was since the last End / Pause
static struct { uint64_t ctl, off[4]; uint32_t verts; } g_saved[16]; static unsigned g_nsaved;   // what an End / Pause left, by control buffer, for a Resume
static struct { int on, ch; uint32_t verts, mask; VkDeviceSize off[4], len[4], end; uint64_t dst[4], key; } A;   // the capture of the draw being made
static uint64_t g_ncap, g_ncopied;

vka_shader *vka_tf_capture(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d, const p_draw *dw, const p_draw_idx *di) {
    A.on = 0; G.on = 0; g_stage = 0;
    if (!V.xfb) { VRED_ONCE("transform feedback: VK_EXT_transform_feedback is not on (the device lacks it, or DM_VK_XFB=0): not captured"); return NULL; }
    if (sh[0] && sh[2] && !sh[3] && !sh[4] && gs_on()) {
        vka_shader *v = gs_capture(sh, d, dw, di);
        if (v) g_stage = 2; else if (d->rast_discard) g_gs_skip++; else g_gs_drawn++;   // (a capture is counted when it is made: vka_tf_end)
        return v;
    }
    if (!sh[0] || sh[2] || sh[3] || sh[4]) { VRED_ONCE("transform feedback from a geometry or tessellation stage: not captured"); return NULL; }
    int prim = dw ? dw->prim : di->prim, pv = prim == NVN_DRAW_PRIMITIVE_POINTS ? 1 : prim == NVN_DRAW_PRIMITIVE_LINES ? 2 : prim == NVN_DRAW_PRIMITIVE_TRIANGLES ? 3 : 0;
    if (!pv || (dw ? dw->ind || dw->mdi_cnt : di->ind || di->mdi_cnt)) {
        VRED_ONCE("transform feedback with an indirect draw, or of a primitive type other than point, line or triangle lists (type %d): not captured", prim); return NULL; }
    int32_t cnt = dw ? dw->count : di->count, ins = dw ? dw->instances : di->instances;
    if (cnt < pv) return NULL;
    uint64_t n = (uint64_t)(cnt - cnt % pv) * (uint64_t)(ins > 1 ? ins : 1);   // vertices a capture of lists writes
    const vka_tf_layout *L; int vi; vka_shader *v = variant(sh[0], 0, &L, &vi);
    if (!v) return NULL;
    if (g_nslot && g_cur_open) { int k = slot_find(g_cur_ctl); if (k >= 0 && g_slot[k].noresume)
        VRED_ONCE("transform feedback: a vertex capture after a Resume of control %#llx, which has geometry captures since its Begin: its End copies the geometry bytes again, "
                  "the vertex record replaces the byte offsets and the draw keeps the geometry byte count", (unsigned long long)g_cur_ctl); }
    for (int b = 0; b < 4; b++) if (L->stride[b]) {
        if (!d->tf[b].addr || !d->tf[b].size) { VRED_ONCE("transform feedback: buffer %d of vertex shader %016llx is not bound: not captured", b, (unsigned long long)sh[0]->key); return NULL; }
        uint64_t room = d->tf[b].size > g_off[b] ? (d->tf[b].size - g_off[b]) / L->stride[b] : 0;
        if (room < n) n = room;
    }
    n -= n % (unsigned)pv;   // (whole primitives: a primitive that does not fit is not written)
    if (!n || n > UINT32_MAX) { VRED_ONCE("transform feedback: a capture whose buffers are full (or of more than 2^32 vertices): nothing is written"); return NULL; }
    VkDeviceSize total = 0, longest = 0;
    for (int b = 0; b < 4; b++) { A.len[b] = n * L->stride[b]; A.off[b] = total; total += (A.len[b] + 15) & ~(VkDeviceSize)15; if (A.len[b] > longest) longest = A.len[b]; }
    if (longest > g_max_size) { VRED_ONCE("transform feedback: a capture of %llu bytes into one buffer, the device takes %llu: not captured", (unsigned long long)longest, (unsigned long long)g_max_size); return NULL; }
    // Staging memory is free again once the pass that captured into it has ended (vka_tf_flush): end it when this capture does not fit behind the earlier ones
    if (g_npend && (stage_fits(total) < 0 || g_npend + 4 > NPEND)) vka_rp_end();
    A.ch = stage_get(total);
    if (A.ch < 0) { VRED_ONCE("transform feedback: no staging memory for a capture of %llu bytes: not captured", (unsigned long long)total); return NULL; }
    A.mask = 0;
    for (int b = 0; b < 4; b++) if (L->stride[b]) { A.mask |= 1u << b; A.off[b] += g_ch[A.ch].used; A.dst[b] = d->tf[b].addr + g_off[b]; }
    A.end = g_ch[A.ch].used + total; A.verts = (uint32_t)n; A.key = sh[0]->key; A.on = 1;
    return v;
}
typedef struct { VkCommandBuffer cb; VkBuffer buf; uint32_t mask; VkDeviceSize off[4], len[4]; } begin_arg;
static void begin_run(const void *a) {   // (on the encoder thread when it is on: in order with the calls before)
    begin_arg g; memcpy(&g, a, sizeof g);
    for (uint32_t b = 0; b < 4; b++) if (g.mask >> b & 1) vk.vkCmdBindTransformFeedbackBuffersEXT(g.cb, b, 1, &g.buf, &g.off[b], &g.len[b]);
    vk.vkCmdBeginTransformFeedbackEXT(g.cb, 0, 0, NULL, NULL);
}
static void end_run(const void *a) { VkCommandBuffer cb; memcpy(&cb, a, sizeof cb); vk.vkCmdEndTransformFeedbackEXT(cb, 0, 0, NULL, NULL); }
// A geometry capture's begin / end: its slot's staging bound from offset 0, the counters read at the begin when an earlier capture since Begin wrote them, written at the end
typedef struct { VkCommandBuffer cb; VkBuffer stg[4], cnt; VkDeviceSize size[4], coff[4]; uint32_t mask, nb; int end, resume; } gs_arg;
static void gs_run(const void *a) {
    gs_arg g; memcpy(&g, a, sizeof g);
    VkBuffer cb4[4]; VkDeviceSize co4[4];
    for (uint32_t b = 0; b < g.nb; b++) { cb4[b] = g.mask >> b & 1 ? g.cnt : VK_NULL_HANDLE; co4[b] = g.coff[b]; }
    if (g.end) { vk.vkCmdEndTransformFeedbackEXT(g.cb, 0, g.nb, cb4, co4); return; }
    for (uint32_t b = 0; b < 4; b++) if (g.mask >> b & 1) { VkDeviceSize z = 0; vk.vkCmdBindTransformFeedbackBuffersEXT(g.cb, b, 1, &g.stg[b], &z, &g.size[b]); }
    if (g.resume) vk.vkCmdBeginTransformFeedbackEXT(g.cb, 0, g.nb, cb4, co4); else vk.vkCmdBeginTransformFeedbackEXT(g.cb, 0, 0, NULL, NULL);
}
static void gs_call(VkCommandBuffer cb, int end) {
    gs_slot *s = &g_slot[G.slot];
    slot_use(s);
    gs_arg g = {cb, {0}, g_cnt, {0}, {0}, s->mask, G.nb, end, s->bc.ncap > 0};
    for (int b = 0; b < 4; b++) { g.stg[b] = s->stg[b]; g.size[b] = s->size[b]; g.coff[b] = (VkDeviceSize)G.slot * 16 + 4 * (VkDeviceSize)b; }
    if (!vka_enc_call(gs_run, &g, sizeof g)) gs_run(&g);
}
void vka_tf_begin(VkCommandBuffer cb) {
    if (G.on == 1) { if (G.var >= 0 && atomic_load(&g_var[G.var].bad)) { G.on = 0; return; } gs_call(cb, 0); G.on = 2; return; }   // (a module not made to capture: no capture begun)
    if (!A.on) return;
    begin_arg g = {cb, g_ch[A.ch].buf, A.mask}; memcpy(g.off, A.off, sizeof g.off); memcpy(g.len, A.len, sizeof g.len);
    if (!vka_enc_call(begin_run, &g, sizeof g)) begin_run(&g);
    A.on = 2;
}
void vka_tf_end(VkCommandBuffer cb) {
    if (G.on == 2) {
        gs_call(cb, 1); vka_tf_gs_bc_capture(&g_slot[G.slot].bc); g_slot[G.slot].open = 1; g_cnt_dirty = 1; G.on = 0; g_gs_cap++; g_cur_slot = G.slot;
        if (G.line[0]) { VLOG("%s", G.line); G.line[0] = 0; for (int i = 0; i < g_nklog; i++) if (g_klog[i].key == G.key) g_klog[i].done |= 1; }
        if (++g_ncap <= 4 || g_ncap % 16384 == 0)
            VLOG("transform feedback: capture %llu: geometry shader %016llx into slot %d (control %#llx), capture %d since its Begin", (unsigned long long)g_ncap, (unsigned long long)G.key, G.slot, (unsigned long long)g_slot[G.slot].ctl, g_slot[G.slot].bc.ncap);
        return;
    }
    if (A.on != 2) return;
    if (!vka_enc_call(end_run, &cb, sizeof cb)) end_run(&cb);
    if (g_ch[A.ch].used < A.end) g_ch[A.ch].used = A.end;
    for (int b = 0; b < 4; b++) if (A.mask >> b & 1) {
        if (g_npend < NPEND) { g_pend[g_npend].ch = A.ch; g_pend[g_npend].off = A.off[b]; g_pend[g_npend].len = A.len[b]; g_pend[g_npend++].dst = A.dst[b]; }
        g_off[b] += A.len[b];
    }
    g_verts += A.verts; g_seq = 1; A.on = 0;
    if (++g_ncap <= 4 || g_ncap % 16384 == 0)
        VLOG("transform feedback: capture %llu: %u vertices of vertex shader %016llx (%llu ranges copied into the game's buffers so far)", (unsigned long long)g_ncap, A.verts, (unsigned long long)A.key, (unsigned long long)g_ncopied);
}
typedef struct { VkCommandBuffer cb; uint32_t inst, first, stride; VkBuffer cnt; VkDeviceSize off; } bc_arg;
static void bc_run(const void *a) { bc_arg g; memcpy(&g, a, sizeof g); vk.vkCmdDrawIndirectByteCountEXT(g.cb, g.inst, g.first, g.cnt, g.off, 0, g.stride); }
int vka_tf_bytecount(VkCommandBuffer cb, int xfb, uint64_t ind, uint32_t inst, uint32_t first_inst, int tfc) {
    uint64_t ctl;
    if (!g_nslot || !vka_tf_bc_ctl(xfb, ind, &ctl)) return 0;
    int k = slot_find(ctl);
    if (k < 0) return 0;
    gs_slot *s = &g_slot[k];
    int pick = vka_tf_gs_bc_pick(&s->bc, s->mask);
    if (!pick) return 0;   // no geometry capture since that control's Begin: the draw reads the control buffer's record, as for a control with no slot
    s->last = vka_frame();
    if (pick < 0) { g_gs_bc_none++; A.on = 0; G.on = 0; return -1; }   // that control's geometry bytes were not copied back: no vertices
    int b = __builtin_ctz(s->mask);   // (the vertices: the first captured buffer's bytes / its stride)
    bc_arg g = {cb, inst, first_inst, s->stride[b], g_cnt, (VkDeviceSize)k * 16 + 4 * (VkDeviceSize)b};
    slot_use(s);
    if (tfc) vka_tf_begin(cb);
    if (!vka_enc_call(bc_run, &g, sizeof g)) bc_run(&g);
    if (tfc) vka_tf_end(cb);
    g_gs_bc++;
    return 1;
}
void vka_tf_flush(VkCommandBuffer cb) {
    if (g_cnt_dirty) { vka_barrier(cb); g_cnt_dirty = 0; }   // geometry captures' counters before the next capture reads them
    if (!g_npend) return;
    for (int i = 0; i < g_npend; i++) {
        for (uint64_t done = 0; done < g_pend[i].len;) {
            VkBuffer b; VkDeviceSize o; uint64_t k = vka_addr_run(g_pend[i].dst + done, g_pend[i].len - done, &b, &o);
            if (!k) { VRED_ONCE("transform feedback: buffer at %#llx is not in placed guest RAM: its capture is dropped", (unsigned long long)(g_pend[i].dst + done)); break; }
            VkBufferCopy c = {g_pend[i].off + done, o, k}; vk.vkCmdCopyBuffer(cb, g_ch[g_pend[i].ch].buf, b, 1, &c); done += k;
        }
        g_ncopied++;
    }
    vka_barrier(cb);   // the copies before whatever reads the buffers next
    g_npend = 0;
    for (int i = 0; i < g_nch; i++) g_ch[i].used = 0;
}
// End / Pause of a control with geometry captures since its Begin: the bytes the captures wrote (below the GPU byte counter) into the game's buffers by the copy pass,
// the counters into the control buffer's byte offsets, and the draw arguments after them as 0 vertices, 1 instance (the replayed DrawTransformFeedback of this
// control draws by the counter instead: vka_tf_bytecount). The bound range is walked again first: a part no longer placed drops the whole copy (0, logged once)
typedef struct { uint32_t cnt_word, size, run_base, run_len, dst_word; } copy_pc;   // (xfb_copy.comp's push constants)
static int gs_state_end(gs_slot *s, int k, VkCommandBuffer cb) {
    for (int b = 0; b < 4; b++) if (s->mask >> b & 1) {
        uint64_t at = 0; int rw = gs_runs_ok(s->dst[b], s->size[b], &at);
        if (rw) { VRED_ONCE("transform feedback: geometry capture buffer [%#llx, +%llu) %s at %#llx at its End: the capture is dropped", (unsigned long long)s->dst[b],
                            (unsigned long long)s->size[b], k_run_why[rw], (unsigned long long)at); return 0; }
    }
    vka_rp_end();
    vka_barrier(cb);   // the capture's writes and its counters before the copies (a full barrier: it also settles a dispatch's pending one, vka_draw.c "Dispatch order")
    slot_use(s);
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, C.p);
    for (int b = 0; b < 4; b++) if (s->mask >> b & 1)
        for (uint64_t done = 0; done < s->size[b];) {
            VkBuffer gb; VkDeviceSize o; uint64_t n = vka_addr_run(s->dst[b] + done, s->size[b] - done, &gb, &o), first, bytes;
            for (uint32_t i = 0; vka_tf_gs_part(n, V.cs_groups, i, &first, &bytes); i++) {
                uint64_t bo = 0, bl = 0, w = 0; vka_tf_gs_window(o + first, bytes, V.sb_align, V.sb_range, &bo, &bl, &w);   // (checked by gs_runs_ok)
                VkDescriptorBufferInfo bi[3] = {{g_cnt, 0, VK_WHOLE_SIZE}, {s->stg[b], 0, VK_WHOLE_SIZE}, {gb, bo, bl}};
                VkWriteDescriptorSet wr[3];
                for (uint32_t j = 0; j < 3; j++) wr[j] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = j, .descriptorCount = 1,
                                                                                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[j]};
                copy_pc pc = {(uint32_t)k * 4 + (uint32_t)b, (uint32_t)s->size[b], (uint32_t)(done + first), (uint32_t)bytes, (uint32_t)w};
                vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, C.lay, 0, 3, wr);
                vk.vkCmdPushConstants(cb, C.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
                vk.vkCmdDispatch(cb, (uint32_t)(((bytes + 3) / 4 + 63) / 64), 1, 1);
                g_gs_copy++;
            }
            done += n;
        }
    vka_compute_push_invalidate();   // the replay's dispatches push their descriptors again (another layout disturbed set 0)
    vka_barrier(cb);   // the copies before the control buffer's
    VkBuffer cbuf; VkDeviceSize co; vka_span sp;
    if (s->ctl && vka_addr_run(s->ctl, 32, &cbuf, &co) >= 32 && vka_scratch(16, 16, &sp)) {
        VkBufferCopy c = {(VkDeviceSize)k * 16, co, 16}; vk.vkCmdCopyBuffer(cb, g_cnt, cbuf, 1, &c);
        uint32_t st[4]; vka_tf_gs_args(st); memcpy(sp.ptr, st, 16);
        VkBufferCopy c2 = {sp.off, co + 16, 16}; vk.vkCmdCopyBuffer(cb, sp.buf, cbuf, 1, &c2);
    }
    vka_barrier(cb);   // before whatever reads the buffers, the control buffer or the counters next
    g_cnt_dirty = 0;
    return 1;
}
void vka_tf_state(const p_tf_state *s, VkCommandBuffer cb) {
    if (g_nslot || gs_on()) {   // geometry captures' slots (a game without them: nothing here)
        int k = slot_find(s->ctl);
        if (s->what == 0) { g_cur_ctl = s->ctl; g_cur_open = 1; g_cur_paused = 0; g_cur_slot = -1; if (k >= 0) { vka_tf_gs_bc_begin(&g_slot[k].bc); g_slot[k].noresume = 0; g_slot[k].last = vka_frame(); } }
        else if (s->what == 3) { g_cur_ctl = s->ctl; g_cur_open = 1; g_cur_paused = 0; g_cur_slot = vka_tf_gs_resume_slot(k, k >= 0 ? g_slot[k].bc.ncap : 0); if (g_cur_slot >= 0) g_slot[k].noresume = 1; }
        else {   // End / Pause: the slot this Begin's captures went into, kept under the control buffer the End names (the one DrawTransformFeedback reads)
            int clear, j = vka_tf_gs_end_slot(g_cur_open, g_cur_paused, g_cur_slot, k, k >= 0 && g_slot[k].open, &clear);
            if (clear) {   // the End's control kept an earlier capture's slot: its draw now reads what this End writes (a vertex record, or the 0 vertices a geometry End wrote)
                gs_slot *d = &g_slot[k];
                if (d->open && d->bc.ncap) VRED_ONCE("transform feedback: an End / Pause of control %#llx while another capture is in effect: that control's %d geometry captures not yet ended are dropped",
                                                     (unsigned long long)s->ctl, d->bc.ncap);
                vka_tf_gs_bc_clear(&d->bc); d->noresume = 0; d->open = 0;
                if (j >= 0) d->ctl = g_slot[j].ctl;   // (the capture in effect's slot is kept under this control below: the two slots swap controls, so none is left without one)
            }
            if (j >= 0 && s->ctl && g_slot[j].ctl != s->ctl) {
                VRED_ONCE("transform feedback: an End / Pause names control %#llx, its Begin %#llx: the geometry capture is kept under the End's", (unsigned long long)s->ctl, (unsigned long long)g_slot[j].ctl);
                g_slot[j].ctl = s->ctl;
            }
            vka_tf_gs_stopped(s->what == 2, &g_cur_open, &g_cur_paused, &g_cur_slot);   // (a Pause keeps its capture in effect, its slot, for the Resume or End that follows)
            if (j >= 0) {   // (with no command buffer the counters are kept as they are, as before)
                gs_slot *e = &g_slot[j];
                e->open = 0;
                vka_tf_gs_bc_end(&e->bc, e->bc.ncap && cb ? gs_state_end(e, j, cb) : -1);   // (a copy dropped: its DrawTransformFeedback draws nothing)
            }
        }
    }
    if (s->what == 0) { memset(g_off, 0, sizeof g_off); g_verts = 0; g_seq = 0; return; }   // Begin: each buffer written from its start
    if (s->what == 3) {   // Resume: on from where the End / Pause into this control buffer left
        for (unsigned i = 0; i < 16; i++) if (g_saved[i].ctl == s->ctl && s->ctl) { memcpy(g_off, g_saved[i].off, sizeof g_off); g_verts = g_saved[i].verts; break; }
        return;
    }
    if (!g_seq) return;   // End / Pause with nothing captured since: as before this file
    g_seq = 0;
    unsigned k = 0; while (k < 16 && g_saved[k].ctl != s->ctl) k++;
    if (k == 16) k = g_nsaved++ % 16;
    g_saved[k].ctl = s->ctl; memcpy(g_saved[k].off, g_off, sizeof g_off); g_saved[k].verts = g_verts;
    if (!cb) return;
    vka_rp_end();   // what was captured is read next (as vertex streams): the pass ends and its captures are copied (vka_tf_flush)
    // The control buffer as nvn_feedback.h has it: four byte offsets, then the arguments of the draw DrawTransformFeedback makes (vertices, 1 instance, first 0, base 0)
    VkBuffer b; VkDeviceSize o; vka_span sp;
    if (!s->ctl || vka_addr_run(s->ctl, 32, &b, &o) < 32 || !vka_scratch(32, 16, &sp)) return;
    // (When geometry captures share this Begin, their End wrote the byte counters here first: this record replaces those offsets too, and the draw still goes by the
    // geometry counter, vka_tf_bytecount)
    uint32_t st[8]; vka_tf_vs_record(g_off, g_verts, st);
    memcpy(sp.ptr, st, 32);
    VkBufferCopy c = {sp.off, o, 32}; vk.vkCmdCopyBuffer(cb, sp.buf, b, 1, &c);
    vka_barrier(cb);
}
void vka_tf_stats(uint64_t frame) {
    static uint64_t c0, s0, d0, b0, n0, p0, o0;
    if (g_gs_cap == c0 && g_gs_skip == s0 && g_gs_drawn == d0 && g_gs_bc == b0 && g_gs_bc_none == n0 && g_gs_copy == p0 && g_gs_over == o0) return;   // (nothing since the last line: every game without geometry captures)
    VLOG("transform feedback (geometry) up to frame %llu: captured %llu, refused %llu skipped / %llu drawn without capture, byte-count draws %llu, drawn as nothing %llu (copy back dropped), "
         "copy dispatches %llu; %d control slots, %llu KiB staging held (%d buffers retiring, %llu destroyed), %llu slots given to another control, %llu refused past the budget",
         (unsigned long long)frame, (unsigned long long)(g_gs_cap - c0), (unsigned long long)(g_gs_skip - s0), (unsigned long long)(g_gs_drawn - d0), (unsigned long long)(g_gs_bc - b0),
         (unsigned long long)(g_gs_bc_none - n0), (unsigned long long)(g_gs_copy - p0), g_nslot, (unsigned long long)(g_gs_held >> 10), g_nret, (unsigned long long)g_gs_retired,
         (unsigned long long)g_gs_evicted, (unsigned long long)g_gs_over);
    c0 = g_gs_cap; s0 = g_gs_skip; d0 = g_gs_drawn; b0 = g_gs_bc; n0 = g_gs_bc_none; p0 = g_gs_copy; o0 = g_gs_over;
}
#endif
