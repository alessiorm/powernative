// Pipelines of the Vulkan replay. The device has no extended dynamic state 3 and no shader objects (android/spike results), so a graphics pipeline is keyed on the state those
// would have made dynamic: attachment formats and sample count, blending and write masks per attachment, logic operation, polygon mode, depth clamp, alpha to coverage, the
// topology class and the depth convention (SpecId 0 on the last pre-raster stage), with vertex input in the key only on a device without VK_EXT_vertex_input_dynamic_state.
// Everything else is dynamic (EDS1 / EDS2): viewport and scissor (one of each), cull mode, front face, topology, depth and stencil tests, depth bias, rasterizer discard,
// primitive restart, blend constants. Pipelines and set layouts live as long as the process; the VkPipelineCache goes to the app's files (DM_TEMP, the game's own temp folder)
// so the next start builds from it. Layouts follow dmsh_abi_vk.h: set 0 the per-draw records of every stage (push descriptors when they fit), set 1 the pools (vka_tex.c)
#if defined(__ANDROID__)
#include <dirent.h>
#include "vka.h"
#include "vka_qsched.h"
#include "vka_shlib.h"
#include "vka_memu_abi.h"
#include "vka_pwlist.h"
#include "vka_pcfile.h"
#include "vka_pwrank.h"
#include "vka_psogate.h"
#include "vka_pwbusy.h"
#include "vk_prewarm_seed.h"   // captured Vulkan pipelines and imported compute keys (dm/games/game.py seed)
#include "../nvn/nvn_mtl.h"
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <malloc.h>
#include <sys/stat.h>
#include <errno.h>
#include <time.h>

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
// Suspend (mtl_drain, the app going to the background): the prewarm and optimizer threads stop between pipelines until the game submits again (vka_pso_pause(0) at the next
// submission), so a backgrounded app does not keep compiling on the CPU for minutes
static _Atomic int g_pso_paused;
void vka_pso_pause(int on) { atomic_store(&g_pso_paused, on != 0); }
static void pause_point(void) { while (atomic_load_explicit(&g_pso_paused, memory_order_relaxed)) usleep(100000); }
// The keys' hash, 8 bytes a step: the draw path hashes a pipeline key (about 1 KB) per draw, and FNV a byte at a time took 1 us of it on the Adreno 840 phone's cores
static inline uint64_t fnv(const void *p, size_t n, uint64_t h) { return vka_pw_fnv(p, n, h); }
_Static_assert(VKA_PW_TOPO_MAX == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST && VKA_PW_POLY_MAX == VK_POLYGON_MODE_POINT && VKA_PW_LOGIC_MAX == VK_LOGIC_OP_SET
               && VKA_PW_BLENDF_MAX == VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA && VKA_PW_BLENDOP_MAX == VK_BLEND_OP_MAX && VKA_PW_FS_VARIANT_MAX == VKA_FS_WPOS + 5 && VKA_PW_FS_FLAT == VKA_FS_FLAT, "vka_pwlist.h bounds");

// Only pin translator conventions encoded in contributed pipeline state.
_Static_assert(DMSH_VK_STAGE_VS == 0 && DMSH_VK_STAGE_GS == 3 && DMSH_VK_STAGE_FS == 4 && DMSH_VK_STAGE_CS == 5 &&
               DMSH_VK_STAGE_BINDINGS == 64 && DMSH_VK_MOD_BASE == 0 && DMSH_VK_MOD_UINT == 1 &&
               DMSH_VK_MOD_UINT_MIXED == 2 && DMSH_VK_MOD_DUAL == 3 && VKA_FS_RETYPE == 4, "review pipeline recipe semantics");

// A small map from a byte key to a value (layouts, pipelines): open addressing on the key's hash, keys copied
typedef struct { uint64_t h; void *key; void *val; uint64_t used:63, prepared:1; } ment;   // library age and first use of a predicted part
typedef struct { ment *e; size_t cap, n, klen; } kmap;
static ment *km_entry(kmap *m, const void *key, uint64_t h) {
    if (!m->cap) return NULL;
    for (size_t i = h & (m->cap - 1);; i = (i + 1) & (m->cap - 1)) { if (!m->e[i].key) return NULL; if (m->e[i].h == h && !memcmp(m->e[i].key, key, m->klen)) return &m->e[i]; }
}
static void *km_get(kmap *m, const void *key, uint64_t h) {
    ment *e = km_entry(m, key, h);
    return e ? e->val : NULL;
}
static int km_put(kmap *m, const void *key, uint64_t h, void *val) {
    void *k = malloc(m->klen);
    if (!k) return 0;
    if (2 * (m->n + 1) > m->cap) {
        size_t nc = m->cap ? 2 * m->cap : 256; ment *n = calloc(nc, sizeof *n);
        if (!n) { free(k); return 0; }
        for (size_t i = 0; i < m->cap; i++) if (m->e[i].key) { size_t j = m->e[i].h & (nc - 1); while (n[j].key) j = (j + 1) & (nc - 1); n[j] = m->e[i]; }
        free(m->e); m->e = n; m->cap = nc;
    }
    size_t j = h & (m->cap - 1); while (m->e[j].key) j = (j + 1) & (m->cap - 1);
    memcpy(k, key, m->klen);
    m->e[j] = (ment){.h = h, .key = k, .val = val}; m->n++;
    return 1;
}
// ---------- Layouts ----------
static VkShaderStageFlags stage_bit(int vks) {
    static const VkShaderStageFlags b[8] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
                                            VK_SHADER_STAGE_GEOMETRY_BIT, VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT, VK_SHADER_STAGE_TASK_BIT_EXT, VK_SHADER_STAGE_MESH_BIT_EXT};
    return vks >= 0 && vks < 8 ? b[vks] : 0;
}
enum { MAXB = 6 * DMSH_VK_STAGE_BINDINGS };   // (task and mesh shaders take the tess control and vertex ranges: dmsh_abi_vk.h)
typedef struct { uint32_t n, pc; struct { uint16_t binding; uint8_t desc, pad; uint16_t count; uint16_t stages; } b[MAXB]; } lkey;   // pc: the push constant's stages (a task / mesh shader's compute form, vka_memu.c)
static kmap g_layouts = {.klen = sizeof(lkey)};
static uint64_t g_nlayouts;

// The layout of a set of shaders, remembered by the shaders themselves: building the bindings key (3 KB) and hashing it was a third of the replay's CPU time at 5,500 draws a frame
typedef struct { vka_shader *sh[VKA_NSTAGE]; uint64_t compute; } skey;
static kmap g_lshort = {.klen = sizeof(skey)};
static int layout_slow(vka_shader *const sh[VKA_NSTAGE], int compute, vka_layout *out);
int vka_layout_of(vka_shader *const sh[VKA_NSTAGE], int compute, vka_layout *out) {
    skey sk; memset(&sk, 0, sizeof sk);
    for (int st = 0; st < VKA_NSTAGE; st++) if ((st == 5) == (compute != 0)) sk.sh[st] = sh[st];
    sk.compute = compute != 0;
    uint64_t h = fnv(&sk, sizeof sk, 1469598103934665603ull);
    pthread_mutex_lock(&g_mu);
    vka_layout *L = km_get(&g_lshort, &sk, h);
    if (L) { *out = *L; pthread_mutex_unlock(&g_mu); return out->layout != VK_NULL_HANDLE; }
    pthread_mutex_unlock(&g_mu);
    memset(out, 0, sizeof *out);
    int ok = layout_slow(sh, compute, out);
    L = malloc(sizeof *L);
    if (!L) return ok;
    *L = *out;
    pthread_mutex_lock(&g_mu);
    if (km_get(&g_lshort, &sk, h) || !km_put(&g_lshort, &sk, h, L)) free(L);
    pthread_mutex_unlock(&g_mu);
    return ok;
}
static int layout_slow(vka_shader *const sh[VKA_NSTAGE], int compute, vka_layout *out) {
    lkey k; memset(&k, 0, sizeof k);
    uint32_t ndesc = 0;
    // DM_VK_FS_SEES_VS=<pixel key>[,...] (restart, default none): behind these pixel shaders the vertex stage's set-0 bindings are visible to the fragment stage too, for a
    // pixel shader replaced by DM_VK_SPV_OVERRIDE that computes what its vertex shader used to pass (bcdec/probe-ps: Ocarina's cliff UVs in the pixel shader, 19f99e92 /
    // a53be6d5 behind dccc90ca). Only the layout changes: the descriptors are the vertex stage's, written as before
    uint16_t vs_also = 0; char fsv[256];
    if (!compute && sh[DMSH_VK_STAGE_FS] && sh[DMSH_VK_STAGE_VS] && vka_env_str("DM_VK_FS_SEES_VS", fsv, sizeof fsv) && *fsv) {
        char kx[20]; snprintf(kx, sizeof kx, "%016llx", (unsigned long long)sh[DMSH_VK_STAGE_FS]->key);
        if (strstr(fsv, kx)) vs_also = (uint16_t)VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    for (int st = 0; st < VKA_NSTAGE; st++) {
        const vka_shader *s = sh[st];
        if (!s || (st == 5) != (compute != 0)) continue;
        for (unsigned i = 0; i < s->e->bind_count; i++) {
            const dmsh_vk_bind *b = &s->b[i];
            if (b->set != DMSH_VK_SET_DRAW || b->kind == DMSH_VK_KIND_TEX_POOL || b->kind == DMSH_VK_KIND_SAMP_POOL) continue;
            if (k.n == MAXB) { VRED_ONCE("more than %d set-0 bindings in one pipeline", MAXB); return 0; }
            k.b[k.n].binding = b->binding; k.b[k.n].desc = b->desc; k.b[k.n].count = b->count ? b->count : 1;
            k.b[k.n].stages = (uint16_t)(stage_bit(s->e->stage) | (s->e->stage == DMSH_VK_STAGE_VS ? vs_also : 0));
            ndesc += k.b[k.n].count; k.n++;
        }
        if (s->memu && k.n + 2 <= MAXB) {   // a task / mesh shader drawn through compute (vka_memu.c): the arena, and for its compute form the records and the push constant
            k.b[k.n].binding = VKA_MEMU_ARENA_BINDING; k.b[k.n].desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; k.b[k.n].count = 1; k.b[k.n].stages = (uint16_t)stage_bit(s->e->stage); ndesc++; k.n++;
            if (s->memu == 1) { k.b[k.n].binding = VKA_MEMU_REC_BINDING; k.b[k.n].desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; k.b[k.n].count = 1; k.b[k.n].stages = (uint16_t)stage_bit(s->e->stage); ndesc++; k.n++;
                                k.pc |= (uint32_t)stage_bit(s->e->stage); }
        }
        if (s->tb_mask && k.n < MAXB) {   // the elements its texel buffer views start early by (vka_spv_tbuf_skip)
            k.b[k.n].binding = VKA_TB_SKIP_BINDING(s->e->stage); k.b[k.n].desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; k.b[k.n].count = 1; k.b[k.n].stages = (uint16_t)stage_bit(s->e->stage); ndesc++; k.n++;
        }
        if (s->gs_fx > 0 && k.n < MAXB) {   // the claim words of a geometry shader that writes memory (vka_spv_gs_claim)
            k.b[k.n].binding = VKA_GS_CLAIM_BINDING; k.b[k.n].desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; k.b[k.n].count = 1; k.b[k.n].stages = (uint16_t)stage_bit(s->e->stage); ndesc++; k.n++;
        }
    }
    // Sorted by binding, so the same set of records gives the same key whatever the order of stages
    for (uint32_t i = 1; i < k.n; i++) for (uint32_t j = i; j > 0 && k.b[j - 1].binding > k.b[j].binding; j--) { typeof(k.b[0]) t = k.b[j]; k.b[j] = k.b[j - 1]; k.b[j - 1] = t; }
    uint64_t h = fnv(&k, sizeof k, 1469598103934665603ull);
    pthread_mutex_lock(&g_mu);
    vka_layout *L = km_get(&g_layouts, &k, h);
    if (L) { *out = *L; pthread_mutex_unlock(&g_mu); return out->layout != VK_NULL_HANDLE; }
    L = calloc(1, sizeof *L);
    VkDescriptorSetLayoutBinding *lb = calloc(k.n ? k.n : 1, sizeof *lb);
    if (!L || !lb || !km_put(&g_layouts, &k, h, L)) {
        free(lb); free(L);
        pthread_mutex_unlock(&g_mu);
        VRED_ONCE("out of host memory while caching a pipeline layout");
        return 0;
    }
    // Qualcomm's driver before 512.800 (Adreno 740, 512.676) corrupts its own heap when a command buffer's push descriptor set layout changes: re-setting up the
    // push state (vkCmdPushDescriptorSetKHR) builds two arrays through one helper that frees the first, which the state keeps, and later pushes write into the
    // freed block (Star Fox's opening: vkEndCommandBuffer, vkResetCommandBuffer or the push itself fault; docs/reference/rendering.md "Pushed descriptors corrupt the driver's heap"). The draws' and dispatches'
    // descriptors go into sets there instead; the replay's own few fixed-layout pushes stay. DM_VK_PUSH_DRAW=0/1 overrides
    L->ndesc = ndesc; L->push = V.push_desc && ndesc <= V.max_push && VKA_ENV("DM_VK_PUSH_DRAW", !V.qcom_old);
    for (uint32_t i = 0; i < k.n; i++) lb[i] = (VkDescriptorSetLayoutBinding){k.b[i].binding, (VkDescriptorType)k.b[i].desc, k.b[i].count, k.b[i].stages, NULL};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = L->push ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0, .bindingCount = k.n, .pBindings = lb};
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &li, NULL, &L->set0);
    free(lb);
    if (!r) {
        // set 1 the pool (bindless tables), set 2 the pool reads' bitmap when they are reported (vka_tex.c "Texture pool reads")
        VkDescriptorSetLayout sets[3] = {L->set0, vka_bindless_layout(), vka_pfb_layout()};
        VkPushConstantRange pr = {(VkShaderStageFlags)k.pc, 0, VKA_MEMU_PUSH_BYTES};
        VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = !sets[1] ? 1 : sets[2] ? 3 : 2, .pSetLayouts = sets, .pushConstantRangeCount = k.pc ? 1 : 0, .pPushConstantRanges = &pr};
        r = vk.vkCreatePipelineLayout(V.dev, &pi, NULL, &L->layout);
    }
    if (r) {
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("pipeline layout of %u bindings (%u descriptors): %d", k.n, ndesc, r);
        if (L->set0) vk.vkDestroyDescriptorSetLayout(V.dev, L->set0, NULL);
        L->set0 = VK_NULL_HANDLE; L->layout = VK_NULL_HANDLE;
    }
    g_nlayouts++;
    *out = *L;
    pthread_mutex_unlock(&g_mu);
    return out->layout != VK_NULL_HANDLE;
}


// ---------- The pipeline cache ----------
// DM_VK_PCACHE (restart): unset = $DM_TEMP/vk_pipelines[-<driver>][-fp0].bin (-fp0 when vka_fp_on: compiled with the host FPCR); a path = that file, as named; 0 = no
// file (the run starts empty and keeps nothing: a cold run). Before 2026-11-03 "0"
// was taken as a file named 0 in the working folder, so a second "cold" run read the first one's pipelines back (stutter-agent cold2gpl: 10 MB read, warm)
// The file is kept for one shader library at a time: its stamp <file>.lib (vka_pckeep.h; written with each save) names the library it was saved with (vka_shader_lib_id) and
// lists the shaders whose pipelines it holds with their entry hashes. A file of another library is read when its shaders are mostly byte for byte the same in this one
// (a restamped library, a delta update): the stale shaders it holds (changed or dropped since) may be at most DM_VK_PCACHE_KEEP percent (restart; default 50; 0 = a file of
// another library is never read) of the live ones, counted over every update the file was carried across; otherwise, or with no stamp, the run starts empty and its first
// save replaces the file. Before 2026-11-08 the file kept the shaders of every library ever played, and a driver that deserializes and uploads every shader of a cache when
// it is opened (Mesa's vk_pipeline_cache_load; Turnip gives each its code and private memory) paid for all of them: Ocarina of Time's 72 MB Turnip cache held 1,791 shaders,
// two of them from libraries before the HMMA spill fix with 80 and 54 KB of private memory a fiber, and opening it committed 5.2 GB of GPU memory, after which the game
// was killed by lmkd at its first 3D frames (docs/reference/memory.md "Pipeline cache of earlier shader libraries"). From then until the stamp listed its shaders, every
// library update started empty, and the first start after one waited minutes for its pipelines (docs/reference/memory.md "A shader library update that threw the
// pipeline cache away")
static uint64_t g_pc_lib;   // the library this run's cache file is stamped with (0: none known; no stamp written)
static vka_pck_stamp g_pck;   // the shaders the file was read with that this library has the same, and the stale estimate (the stamp's; written again with this run's)
static uint64_t pck_hash_of(void *ctx, uint64_t key) { (void)ctx; return vka_shader_content(key); }
// Submissions and ray queries can precede the first pipeline's pc_open barrier. Until the
// opener publishes the cache and its bookkeeping, these callers must not read either.
static _Atomic int g_pc_ready;
static int pc_ready(void) { return atomic_load_explicit(&g_pc_ready, memory_order_acquire); }
static VkPipelineCache g_pc; static char g_pc_path[1024], g_pw_path[1100], g_pw_dir[1100]; static uint64_t g_made, g_saved_at, g_save_ns; static double g_create_ms;
static vka_pcf_disk g_pc_disk = {.path = g_pc_path};   // the cache file and stamp on disk (vka_pcfile.h; protected by g_save_mu after pc_open_once)
// DM_VK_PCACHE_SKIP_UNCHANGED (restart; default 1): a save whose blob is the file already on disk (vkpg_pcache_unchanged) is not written. 0: every
// save writes the blob. The stamp is written when its text changes. DM_VK_PCACHE_SYNC (restart; default 0) 1: every save waits for the storage, as from 2026-12-20 to 2026-12-22
static int pc_skip_on(void) { return VKA_ENV("DM_VK_PCACHE_SKIP_UNCHANGED", 1) != 0; }

// Use the game's pipeline cache for the ray-query kernels too. As with ordinary
// compute pipelines, hold the stats lock only while publishing the counters.
VkResult vka_rt_compile(const VkComputePipelineCreateInfo *info, VkPipeline *out) {
    VkResult r = vk.vkCreateComputePipelines(V.dev, pc_ready() ? g_pc : VK_NULL_HANDLE, 1, info, NULL, out);
    if (!r) {
        pthread_mutex_lock(&g_mu);
        g_made++;
        pthread_mutex_unlock(&g_mu);
    }
    return r;
}

static uint64_t g_rel_pipes, g_rel_back;   // vka_pso_release_unused: pipelines destroyed, made again by a draw (under g_mu)
static uint64_t g_ngfx, g_ncs, g_nfail, g_ncs_over, g_create_ns, g_frame_made;   // all pipelines made (frame path, background and prewarm); g_frame_made / g_create_ns: on the frame path only
static uint64_t g_probe_hit, g_probe_miss, g_probe_miss_ns;          // GPL: the cache-only try before a link (VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT)
static _Atomic uint64_t g_save_ns_total, g_hy_draws, g_pw_wait_ns;
static void rank_load(void);
static void pw_load(int matching_cache); static void pw_start(void); static int pw_save(void); static void unf_load(void);
static void *saver_main(void *a);
static pthread_mutex_t g_save_mu = PTHREAD_MUTEX_INITIALIZER;   // one save at a time (the saver thread, a forced save)
static pthread_mutex_t g_sv_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_sv_cv = PTHREAD_COND_INITIALIZER; static int g_sv_want, g_sv_slow, g_sv_up;
// Optional measurement of whole prewarm requests. Reuse a successful probe directly.
// Driver feedback alone cannot establish that the call avoided compilation.
static int g_pw_probe;
typedef struct { _Atomic unsigned ready, compile, error; _Atomic uint64_t probe_ns, compile_ns; } pw_cost;
static pw_cost g_cost[2];
static void pw_probe_note(int cs, VkResult r, VkResult final_result, uint64_t start, uint64_t probed) {
    pw_cost *c = &g_cost[cs];
    atomic_fetch_add(&c->probe_ns, probed - start);
    if (r == VK_PIPELINE_COMPILE_REQUIRED) {
        atomic_fetch_add(&c->compile, 1);
        atomic_fetch_add(&c->compile_ns, now_ns() - probed);
    } else if (r == VK_SUCCESS) atomic_fetch_add(&c->ready, 1);
    if (final_result != VK_SUCCESS) atomic_fetch_add(&c->error, 1);
}

static void pc_open_once(void) {
    uint64_t open_start = now_ns();
    g_pw_probe = V.cache_ctl && !V.pexec && VKA_ENV("DM_VK_PREWARM_PROBE", 0);
    const char *e = getenv("DM_VK_PCACHE"), *t = getenv("DM_TEMP"), *home = getenv("HOME");
    if (e && !strcmp(e, "0")) g_pc_path[0] = 0;
    else if (e && *e) snprintf(g_pc_path, sizeof g_pc_path, "%s", e);
    else if ((t && *t) || (home && *home)) {   // a custom driver (DM_VK_DRIVER) keeps its own file, so switching drivers leaves the system driver's cache alone
        const char *dt = vka_driver_tag();
        // "-fp0": compiled with the host FPCR (vka_fp_on); the older file holds pipelines compiled with the game's flush-to-zero
        snprintf(g_pc_path, sizeof g_pc_path, "%s/vk_pipelines%s%s%s.bin", t && *t ? t : home, dt ? "-" : "", dt ? dt : "", vka_fp_on() ? "-fp0" : "");
    }
    // The prewarm list (pw_*): the pipeline keys of earlier runs on this driver, a file per driver as the cache (vka_fpenv.h vka_pwlist_name), so a run on one driver
    // can seed a new driver once without merging lists on subsequent starts. DM_VK_PREWARM_FILE overrides; with DM_VK_PCACHE, <that file>.keys
    const char *pf = getenv("DM_VK_PREWARM_FILE");
    g_pw_dir[0] = 0;
    if (pf && *pf) snprintf(g_pw_path, sizeof g_pw_path, "%s", pf);
    else if (e && *e && strcmp(e, "0")) snprintf(g_pw_path, sizeof g_pw_path, "%s.keys", e);
    else if ((t && *t) || (home && *home)) {
        const char *dir = t && *t ? t : home;
        vka_pwlist_name(g_pw_path, sizeof g_pw_path, dir, vka_driver_tag());
        snprintf(g_pw_dir, sizeof g_pw_dir, "%s", dir);
    }
    void *data = NULL; size_t n = 0;
    FILE *f = g_pc_path[0] ? fopen(g_pc_path, "rb") : NULL;
    if (f) {
        fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
        if (sz > 32 && (data = malloc((size_t)sz)) && fread(data, 1, (size_t)sz, f) == (size_t)sz) n = (size_t)sz;
        fclose(f);
        // The header names the device: a cache of another driver is dropped here (the driver would ignore it too)
        uint32_t hl, ver, vendor, devid; uint8_t uuid[VK_UUID_SIZE];
        if (n) { memcpy(&hl, data, 4); memcpy(&ver, (uint8_t *)data + 4, 4); memcpy(&vendor, (uint8_t *)data + 8, 4); memcpy(&devid, (uint8_t *)data + 12, 4); memcpy(uuid, (uint8_t *)data + 16, VK_UUID_SIZE);
                 if (hl < 32 || ver != VK_PIPELINE_CACHE_HEADER_VERSION_ONE || vendor != V.props.vendorID || devid != V.props.deviceID || memcmp(uuid, V.props.pipelineCacheUUID, VK_UUID_SIZE)) { VLOG("pipeline cache %s is another driver's: started empty", g_pc_path); n = 0; } }
    }
    g_pc_lib = g_pc_path[0] ? vka_shader_lib_id() : 0;
    int same_library = 0;
    memset(&g_pck, 0, sizeof g_pck);
    uint64_t hash = 0;
    if (g_pc_path[0]) { char sp[1100]; snprintf(sp, sizeof sp, "%s.lib", g_pc_path); g_pc_disk.unchecked = !access(sp, F_OK); }   // (until it is read below: it may be an older host's)
    if (n) {   // the stamp: the library the file was saved with, the shaders it holds, and which file it belongs to
        char sp[1100]; snprintf(sp, sizeof sp, "%s.lib", g_pc_path);
        char *sb = NULL; long sl = 0; FILE *sf = fopen(sp, "rb"); int there = sf != NULL;
        if (sf) { fseek(sf, 0, SEEK_END); sl = ftell(sf); fseek(sf, 0, SEEK_SET); if (sl > 0 && sl < (64l << 20) && (sb = malloc((size_t)sl)) && fread(sb, 1, (size_t)sl, sf) != (size_t)sl) sl = 0; if (!sb) sl = 0; fclose(sf); }
        hash = vkpg_hash64(data, n);
        int c = there && sl <= 0 ? VKA_PCF_DAMAGED : vka_pcf_check(sb, sl > 0 ? (size_t)sl : 0, n, hash);   // (an empty stamp is a damaged one)
        g_pc_disk.unchecked = c == VKA_PCF_LEGACY;
        vkpg_lib_known(&g_pc_disk.lib, sl > 0 ? sb : NULL, sl > 0 ? (size_t)sl : 0);
        if (c != VKA_PCF_NONE && !vka_pcf_reads(c)) { VLOG("pipeline cache %s (%zu bytes) is not read: %s (a save cut short by a power loss, or a file changed since); started empty, the next save replaces it", g_pc_path, n, vka_pcf_why(c)); n = 0; }
        if (n && g_pc_lib) {
            vka_pck_stamp old; vka_pck_parse(sb ? sb : "", sb ? (size_t)sl : 0, &old);
            int keep = VKA_ENV("DM_VK_PCACHE_KEEP", 50); size_t live, changed; uint64_t dead; uint64_t t0 = now_ns();
            int d = vka_pck_decide(&old, g_pc_lib, keep, pck_hash_of, NULL, &g_pck, &live, &changed, &dead);
            double ms = (now_ns() - t0) / 1e6;
            switch (d) {
            case VKA_PCK_CARRIED:
                VLOG("pipeline cache %s (%zu bytes) is of another shader library: kept, %zu of the %zu shaders it lists are byte for byte the same in this one (%zu changed or dropped: "
                     "their pipelines are made again), %llu stale shaders in the file in all, at most %d%% of the kept ones allowed (DM_VK_PCACHE_KEEP; %.0f ms)", g_pc_path, n, live, old.n, changed,
                     (unsigned long long)dead, keep, ms); break;
            case VKA_PCK_UNVERIFIED:
                VLOG("pipeline cache %s (%zu bytes) is of another shader library: kept, its stamp (an older host's) names one library but lists no shaders; they are counted from this "
                     "run on", g_pc_path, n); break;
            case VKA_PCK_STALE:
                VLOG("pipeline cache %s (%zu bytes) is of another shader library: started empty, %zu of the %zu shaders it lists are the same in this one, %llu stale (changed or "
                     "dropped by this and earlier updates), over DM_VK_PCACHE_KEEP=%d%% of them; the next save replaces it (%.0f ms)", g_pc_path, n, live, old.n,
                     (unsigned long long)(old.dead + changed), keep, ms); n = 0; break;
            case VKA_PCK_OFF:
                VLOG("pipeline cache %s (%zu bytes) is of another shader library: started empty (DM_VK_PCACHE_KEEP=0; the next save replaces it)", g_pc_path, n); n = 0; break;
            case VKA_PCK_NO_STAMP:
                VLOG("pipeline cache %s (%zu bytes) is not stamped with its shader library: started empty (it may hold every library's shaders, which would all be loaded; the next "
                     "save replaces it)", g_pc_path, n); n = 0; break;
            default: break;
            }
            same_library = d == VKA_PCK_SAME;
            if (!vka_pck_reads(d)) vka_pck_free(&g_pck);
            vka_pck_free(&old);
        }
        free(sb);
    }
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = n, .pInitialData = n ? data : NULL};
    uint64_t driver_start = now_ns();
    VkResult r = vk.vkCreatePipelineCache(V.dev, &ci, NULL, &g_pc);
    if (r && n) { ci.initialDataSize = 0; ci.pInitialData = NULL; r = vk.vkCreatePipelineCache(V.dev, &ci, NULL, &g_pc); vka_pck_free(&g_pck); n = 0; }   // (started empty after all)
    if (r) { g_pc = VK_NULL_HANDLE; VRED("vkCreatePipelineCache %d: pipelines are built without a cache", r); }
    else {
        VLOG("pipeline cache %s: %zu bytes read (its stamp lists %zu shaders, %llu stale)", g_pc_path[0] ? g_pc_path : e && !strcmp(e, "0") ? "(none: DM_VK_PCACHE=0)" : "(not kept: no DM_TEMP or HOME)", n,
             g_pck.n, (unsigned long long)g_pck.dead);
        // The file as read, when its header names this device (vendorID, deviceID and pipelineCacheUUID): a first save that would write the same bytes is skipped
        if (n && data && vkpg_pcache_header_ok(data, n, V.props.vendorID, V.props.deviceID, V.props.pipelineCacheUUID))
            vkpg_pcache_mark(&g_pc_disk.kept, n, V.props.vendorID, V.props.deviceID, V.props.pipelineCacheUUID, hash);
    }
    uint64_t driver_end = now_ns();
    free(data);
    unf_load();
    rank_load();
    pw_load(!r && n && same_library);
    VLOG("pipeline cache setup: read and check %.1f ms, driver %.1f ms, prewarm lists and history %.1f ms, compile probe %s",
         (driver_start - open_start) / 1e6, (driver_end - driver_start) / 1e6, (now_ns() - driver_end) / 1e6, g_pw_probe ? "on" : "off");
    pthread_t th;
    if (!pthread_create(&th, NULL, saver_main, NULL)) { pthread_detach(th); g_sv_up = 1; }
    atomic_store_explicit(&g_pc_ready, 1, memory_order_release);
    pw_start();
}
static void pc_open(void) { static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, pc_open_once); }   // (the prewarm threads it starts call it too: they wait for it)
static vkpg_write_ns g_save_t;   // the current save's writes (under g_save_mu)
static int pc_sync_on(void) { return VKA_ENV("DM_VK_PCACHE_SYNC", 0) != 0; }
// len bytes of data to path through tmp, whole or not at all: 1 when path holds them. The stream is closed exactly once (fclose ends it even when it fails, so a second
// fclose on the failure path was undefined), and tmp is removed on any failure; the file path held before stays
static int pc_write_atomic(const char *path, const char *tmp, const void *data, size_t len) {
    return vkpg_write_atomic(path, tmp, data, len, pc_sync_on(), &g_save_t);
}
// The replay thread publishes each distinct graphics key once on its first
// real draw. The saver never holds the graphics map lock. Build time can be
// published later by an asynchronous compiler. No Vulkan handles go to disk.
typedef struct {
    uint64_t hash;
    uint32_t first;
    _Atomic uint32_t frames, blocked_us, skips;
    _Atomic uint32_t *build_us;
    // Published with g_run_n. Only the saver touches the last exported timing.
    uint64_t vs, fs;
    uint8_t state[offsetof(vka_gkey, va)];
    _Atomic(vkpr_sample *) samples;
} rank_use;
// The first sample lives with the pipeline. Bound additional observations
// from eviction churn independently of the number of distinct keys.
static vkpr_sample g_rebuild_samples[VKPR_MAX];
static unsigned g_rebuild_count;   // under g_mu
static rank_use *g_run;
static int g_export_draws;   // immutable after pc_open
static vkpr_file *g_prior;
static _Atomic unsigned g_parts_built, g_parts_used;
static _Atomic int g_pair_probe;
static char g_rank_path[1120];
static _Atomic uint32_t g_run_n, g_early, g_late, g_ready, g_slow;
static _Atomic uint64_t g_blocked_ns;
static _Atomic uint64_t g_rebuild_ns;
static _Atomic uint32_t g_retired, g_rebuilds, g_rebuild_large, g_rebuild_soon, g_rebuild_critical;
static _Atomic uint64_t g_hint;
static _Atomic uint32_t g_followed, g_cs_slow, g_pace_backoffs;
static _Atomic int g_rank_dirty;
uint64_t vka_frame(void);

static void rank_load(void) {
    if (!g_pw_path[0] || !VKA_ENV("DM_VK_PREWARM_LEARN", 1)) return;
    g_run = calloc(VKPR_MAX, sizeof *g_run);
    if (!g_run) return;
    g_export_draws = vkpr_can_export(dm_module_dir());
    snprintf(g_rank_path, sizeof g_rank_path, "%s.rank", g_pw_path);
    FILE *f = fopen(g_rank_path, "rb");
    if (!f) return;
    long len = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    rewind(f);
    vkpr_file *prior = len > 0 && (size_t)len <= vkpr_bytes(VKPR_MAX) ? malloc((size_t)len) : NULL;
    if (prior && fread(prior, 1, (size_t)len, f) == (size_t)len && vkpr_valid(prior, (size_t)len, V.props.pipelineCacheUUID)) {
        g_prior = prior;
    } else {
        free(prior);
        VLOG("prewarm: incompatible or incomplete timing history ignored");
    }
    fclose(f);
}
static uint32_t rank_us(uint64_t ns) { return ns / 1000 > UINT32_MAX ? UINT32_MAX : (uint32_t)(ns / 1000); }
// Keep a bounded, local contribution journal. One line per first use or
// increased stall cost. No driver binaries, shader code, paths or saves.
// The launcher merges matching records only on an explicit export.
static void capture_draws(uint32_t n) {
    const char *dir = getenv("DM_TEMP");
    if (!g_export_draws || !dir || !*dir || !*dm_main_build()) return;
    char path[1152], prev[1160];
    if (snprintf(path, sizeof path, "%s/pipeline-draws.tsv", dir) >= (int)sizeof path) return;
    FILE *f = NULL;
    for (uint32_t i = 0; i < n; ++i) {
        rank_use *u = &g_run[i];
        if (!u->vs) continue;
        uint32_t build, wait;
        vkpr_sample *sample = vkpr_pending(atomic_load(&u->samples), &build, &wait);
        if (!sample) continue;
        if (!f) {
            struct stat st;
            if (!stat(path, &st) && st.st_size >= (8 << 20)) {
                snprintf(prev, sizeof prev, "%s.prev", path);
                if (rename(path, prev)) return;
            }
            f = fopen(path, "a");
            if (!f) return;
            fprintf(f, "\nBNP%d\t%s\t%08x", VKA_RECIPE_VERSION, DM_GAME_ID, vka_pw_layout());
            for (int j = 0; j < g_nmod; j++)
                if (!g_mod[j].nro && g_mod[j].build_id[0]) fprintf(f, "\t%s=%s", g_mod[j].name, g_mod[j].build_id);
            fputc('\n', f);
        }
        // Zero trailing state is implicit. Preserve every other byte.
        size_t end = sizeof u->state;
        while (end && !u->state[end-1]) --end;
        char hex[2 * sizeof u->state + 1];
        const char *digits = "0123456789abcdef";
        for (size_t j = 0; j < end; j++) {
            hex[2*j] = digits[u->state[j] >> 4];
            hex[2*j+1] = digits[u->state[j] & 15];
        }
        hex[2*end] = 0;
        do {
            if (fprintf(f, "draw\t%016llx\t%016llx\t%s\t%u\t%u\t%u\n",
                        (unsigned long long)u->vs, (unsigned long long)u->fs, hex, u->first, build, wait) < 0) {
                fclose(f);
                return;
            }
            sample->saved_build = build;
            sample->saved_wait = wait;
            sample = vkpr_pending(sample->previous, &build, &wait);
        } while (sample);
    }
    if (f) fclose(f);
}

static void rank_save(int force) {
    int dirty = atomic_exchange(&g_rank_dirty, 0);
    uint32_t n = atomic_load(&g_run_n);
    if (!n || (!dirty && !force)) return;
    capture_draws(n);
    vkpr_row *run = malloc(n * sizeof *run);
    vkpr_file *next = malloc(vkpr_bytes(VKPR_MAX));
    int ok = 0;
    if (run && next) {
        for (uint32_t i = 0; i < n; i++) {
            rank_use *u = &g_run[i];
            run[i] = (vkpr_row){u->hash, u->first, atomic_load(&u->frames), atomic_load(u->build_us),
                                atomic_load(&u->blocked_us), atomic_load(&u->skips), 0};
        }
        qsort(run, n, sizeof *run, vkpr_cmp);
        uint32_t count = vkpr_merge(next->rows, g_prior, run, n, vka_frame());
        vkpr_feedback feedback;
        feedback.used = atomic_load(&g_parts_used);
        feedback.built = atomic_load(&g_parts_built);
        // Keep the earlier sample through a short, unused probe. A hit
        // on the probe lets the next start explore more pairs again.
        if (g_pair_probe && feedback.built < 16 && !feedback.used) feedback = vkpr_read_feedback(g_prior);
        vkpr_save_feedback(next, count, V.props.pipelineCacheUUID, feedback);
        char tmp[1140]; snprintf(tmp, sizeof tmp, "%s.tmp", g_rank_path);
        ok = pc_write_atomic(g_rank_path, tmp, next, vkpr_bytes(count));
    }
    if (!ok) { atomic_store(&g_rank_dirty, 1); VRED_ONCE("prewarm: could not save graphics timing history"); }
    free(run); free(next);
}

// The cache and the prewarm list to their files. vkGetPipelineCacheData runs without g_mu (the cache is internally synchronized): holding it there kept the replay thread's
// pipeline lookups waiting for a 17 MB copy once a minute
static _Atomic int g_sv_hurry;     // forced saves waiting for g_save_mu: a paced write in progress ends without more rests
static _Atomic int g_sv_gap_s;     // seconds the next periodic save keeps from the last, after a paced write that took long (vkpg_pace_gap_s)
static int sv_wait_s(int s) { int g = atomic_load(&g_sv_gap_s); return s > g ? s : g; }
// paced: from the saver thread during play, the cache written in pieces with rests (DM_VK_PCACHE_PACE)
static void save_now(int paced, int force) {
    vkpg_pace pace = {.pct = paced ? VKA_ENV("DM_VK_PCACHE_PACE", 25) : 0, .hurry = &g_sv_hurry};
    g_pc_disk.pace = pace.pct > 0 && pace.pct < 100 ? &pace : NULL;
    uint64_t t = now_ns();
    uint64_t made = __atomic_load_n(&g_made, __ATOMIC_RELAXED);
    size_t n = 0; void *d = NULL; uint64_t t_get = 0, t_hash = 0; memset(&g_save_t, 0, sizeof g_save_t);
    if (g_pc && g_pc_path[0] && made != __atomic_load_n(&g_saved_at, __ATOMIC_RELAXED)) {
        {
            // The cache grows between the size query and the copy while prewarm and optimizer threads add pipelines: the copy then answers VK_INCOMPLETE with a partial
            // blob. Tried up to 3 times with a quarter more room; only a complete copy (VK_SUCCESS) is written
            VkResult gr = VK_INCOMPLETE;
            for (int tr = 0; tr < 3 && gr == VK_INCOMPLETE; tr++) {
                size_t q = 0; if (vk.vkGetPipelineCacheData(V.dev, g_pc, &q, NULL) || !q) { gr = VK_ERROR_UNKNOWN; break; }
                n = q + q / 4; free(d); d = malloc(n); if (!d) { gr = VK_ERROR_OUT_OF_HOST_MEMORY; break; }
                gr = vk.vkGetPipelineCacheData(V.dev, g_pc, &n, d);
            }
            if (gr != VK_SUCCESS) { free(d); d = NULL; n = 0; static _Atomic int k; if (atomic_fetch_add(&k, 1) < 4) VRED("pipeline cache not saved: vkGetPipelineCacheData %d after 3 tries (pipelines being added meanwhile); the next save tries again", (int)gr); }
            t_get = now_ns() - t;
            if (d) {
                // The stamp first, then the blob (vka_pcfile.h): the stamp lists the shaders the file was read with that this library keeps, and those this run made. A blob that
                // did not change is not written again (DM_VK_PCACHE_SKIP_UNCHANGED), and its stamp only when its text differs: such a run can still learn shader keys
                uint64_t h0 = now_ns(); vkpg_pcache_stamp dev = {0};
                vkpg_pcache_mark(&dev, n, V.props.vendorID, V.props.deviceID, V.props.pipelineCacheUUID, vkpg_hash64(d, n)); t_hash = now_ns() - h0;
                size_t nr = 0, tl = 0; vka_pck_ent *run = g_pc_lib ? vka_shader_made(&nr) : NULL;
                char *txt = g_pc_lib ? vka_pck_format(g_pc_lib, g_pck.dead, g_pck.ent, g_pck.n, run, nr, &tl) : NULL; free(run);
                int r = vka_pcf_save(&g_pc_disk, txt, tl, d, &dev, !pc_skip_on(), pc_sync_on(), &g_save_t);
                free(txt);
                if (r & VKA_PCF_FAILED) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 2) VRED("pipeline cache not written to %s: the file there stays, the next save tries again", g_pc_path); }
                else __atomic_store_n(&g_saved_at, made, __ATOMIC_RELAXED);
                if (r & VKA_PCF_UNCHANGED)
                    VLOG("pipeline cache: save skipped (the %zu-byte blob matches the size, device and hash of the one last read or written, %llu pipelines made this run)%s", n, (unsigned long long)made,
                         r & VKA_PCF_WROTE_STAMP ? "; its stamp written" : "");
                if (!(r & VKA_PCF_WROTE)) { free(d); d = NULL; n = 0; }
            }
        }
    }
    int keys = pw_save();
    rank_save(force);
    g_pc_disk.pace = NULL;
    atomic_store(&g_sv_gap_s, vkpg_pace_gap_s(g_save_t.paced));
    uint64_t dt = now_ns() - t - g_save_t.paced; atomic_fetch_add(&g_save_ns_total, dt);
    if (d || keys > 0) VLOG("pipeline cache: %zu bytes written to %s (%llu pipelines made this run), prewarm list %d keys, %.0f ms (on the saver thread; extract %.0f, hash %.0f, write %.0f, sync %.0f) + %.0f paced", n, g_pc_path[0] ? g_pc_path : "(none)",
                            (unsigned long long)made, keys, dt / 1e6, t_get / 1e6, t_hash / 1e6, g_save_t.write / 1e6, g_save_t.sync / 1e6, g_save_t.paced / 1e6);
    free(d);
}
static void *saver_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-pcache"); vka_fp_host("vk-pcache");
    for (;;) {
        pthread_mutex_lock(&g_sv_mu);
        for (;;) {
            while (!g_sv_want) pthread_cond_wait(&g_sv_cv, &g_sv_mu);
            uint64_t wns = vkpg_save_wait_ns(now_ns(), __atomic_load_n(&g_save_ns, __ATOMIC_RELAXED), g_sv_slow,
                                             sv_wait_s(VKA_ENV("DM_VK_PCACHE_SAVE_SLOW_S", 3)), sv_wait_s(VKA_ENV("DM_VK_PCACHE_SAVE_S", 20)));
            if (!wns) break;
            struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
            uint64_t ns = (uint64_t)ts.tv_nsec + wns;
            ts.tv_sec += (time_t)(ns / 1000000000ull); ts.tv_nsec = (long)(ns % 1000000000ull);
            pthread_cond_timedwait(&g_sv_cv, &g_sv_mu, &ts);
        }
        g_sv_want = 0; g_sv_slow = 0;
        __atomic_store_n(&g_save_ns, now_ns(), __ATOMIC_RELAXED);
        pthread_mutex_unlock(&g_sv_mu);
        pthread_mutex_lock(&g_save_mu);
        save_now(1, 0);
        __atomic_store_n(&g_save_ns, now_ns(), __ATOMIC_RELAXED);
        pthread_mutex_unlock(&g_save_mu);
    }
    return NULL;
}
// From the replay thread at each submission, and after a pipeline that took over 1 s on the frame path or in the background (a cold first 3D frame is one submission of a
// minute or more of pipelines, and a run stopped in it saved none of them, so every run started cold again: Ocarina of Time, 2026-11-08): a save is due DM_VK_PCACHE_SAVE_S
// seconds (default 20) after the last one when pipelines were made since; it runs on the saver thread. force 1 (the end of the run, the shader library check): now, on the
// caller's thread. force 2 (a pipeline that took over 1 s): due DM_VK_PCACHE_SAVE_SLOW_S (default 3) after the last save, on the saver thread; when requested during the
// debounce window, the saver thread waits for the remainder of the window and then saves instead of dropping the request
void vka_pso_save(int force) {
    if (!pc_ready() || !g_pc) return;
    uint64_t t = now_ns();
    if (force != 1) {
        if (!atomic_load_explicit(&g_rank_dirty, memory_order_relaxed) && __atomic_load_n(&g_made, __ATOMIC_RELAXED) == __atomic_load_n(&g_saved_at, __ATOMIC_RELAXED)) return;
        int slow_s = sv_wait_s(VKA_ENV("DM_VK_PCACHE_SAVE_SLOW_S", 3)), norm_s = sv_wait_s(VKA_ENV("DM_VK_PCACHE_SAVE_S", 20));
        uint64_t last = __atomic_load_n(&g_save_ns, __ATOMIC_RELAXED);
        if (g_sv_up) {
            if (force != 2 && vkpg_save_wait_ns(t, last, 0, slow_s, norm_s) > 0) return;
            pthread_mutex_lock(&g_sv_mu);
            g_sv_want = 1; if (force == 2) g_sv_slow = 1;
            pthread_cond_signal(&g_sv_cv);
            pthread_mutex_unlock(&g_sv_mu);
            return;
        }
        if (vkpg_save_wait_ns(t, last, force == 2, slow_s, norm_s) > 0) return;
    }
    __atomic_store_n(&g_save_ns, t, __ATOMIC_RELAXED);
    atomic_fetch_add(&g_sv_hurry, 1); pthread_mutex_lock(&g_save_mu); atomic_fetch_sub(&g_sv_hurry, 1);
    save_now(0, force == 1); __atomic_store_n(&g_save_ns, now_ns(), __ATOMIC_RELAXED); pthread_mutex_unlock(&g_save_mu);
}
static _Atomic uint64_t g_ca_made, g_ca_ns, g_ca_waits;   // DM_VK_CS_AHEAD (below)
void vka_gpl_line(char *out, size_t n);
void vka_pso_async_line(char *out, size_t n);
void mtl_pso_line(char *out, size_t n) {
    if (!n) return;
    uint32_t seen = atomic_load(&g_run_n);
    if (seen) VLOG("prewarm graphics: %u prepared, %u ready at first use, %u in progress, %u distinct requests, %.1f ms in lookups >=1 ms, %u lookups >=16 ms",
                   atomic_load(&g_ready), atomic_load(&g_early), atomic_load(&g_late), seen,
                   atomic_load(&g_blocked_ns) / 1e6, atomic_load(&g_slow));
    if (V.qcom_old && atomic_load(&g_retired))
        VLOG("graphics retirement: %u retired, %u demanded again, %u large, %u within 8 frames, %u retired below reserve, %.1f ms rebuilding",
             atomic_load(&g_retired), atomic_load(&g_rebuilds), atomic_load(&g_rebuild_large),
             atomic_load(&g_rebuild_soon), atomic_load(&g_rebuild_critical), atomic_load(&g_rebuild_ns) / 1e6);
    if (seen) VLOG("prewarm scheduling: %u predicted picks, %u cadence backoffs, %u compute lookups >=16 ms",
                   atomic_load(&g_followed), atomic_load(&g_pace_backoffs), atomic_load(&g_cs_slow));
    int k = snprintf(out, n, "%llu graphics + %llu compute pipelines (%llu failed, %llu compute (program, layout) pairs not made for shared memory, %llu on the frame path), %llu set layouts, %.0f ms creating", (unsigned long long)g_ngfx, (unsigned long long)g_ncs,
                     (unsigned long long)g_nfail, (unsigned long long)g_ncs_over, (unsigned long long)g_frame_made, (unsigned long long)g_nlayouts, g_create_ms);
    if (k > 0 && (size_t)k < n && atomic_load(&g_ca_made)) k += snprintf(out + k, n - (size_t)k, "; compute programs ahead (DM_VK_CS_AHEAD): %llu fetched, %.2f ms each, %llu waited for at their dispatch",
                     (unsigned long long)atomic_load(&g_ca_made), atomic_load(&g_ca_ns) / 1e6 / (double)atomic_load(&g_ca_made), (unsigned long long)atomic_load(&g_ca_waits));
    if (V.gpl && k > 0 && (size_t)k + 3 < n) { memcpy(out + k, "; ", 3); vka_gpl_line(out + k + 2, n - (size_t)k - 2); }
    size_t o = strlen(out); char a[1024]; vka_pso_async_line(a, sizeof a);   // (the asynchronous summary is 500-700 characters: 200 cut it off)
    if (a[0] && o + 2 < n) snprintf(out + o, n - o, "; %s", a);
}

// The long-frame log's counters (hle_nvn.c): pipelines made on the frame path and the time it took, cumulative (it takes each frame's difference). Background and prewarm
// pipelines are not the frame's. Shader modules are made with the shader (vka_shader_make), not counted here
void mtl_create_stats(uint64_t *lib, uint64_t *pso) { pthread_mutex_lock(&g_mu); if (lib) *lib = 0; if (pso) *pso = g_frame_made; pthread_mutex_unlock(&g_mu); }
void mtl_create_ns(uint64_t *lib_ns, uint64_t *pso_ns) { pthread_mutex_lock(&g_mu); if (lib_ns) *lib_ns = 0; if (pso_ns) *pso_ns = g_create_ns; pthread_mutex_unlock(&g_mu); }
// "draws with a hybrid pipeline" of the [longframe] line: on Android, draws recorded with a fast-linked GPL pipeline (before its optimized one took its place); made = pipelines
// linked. (The Mac's hybrid pipelines are its pulling stand-ins; this stub returned 0 on Android until 2026-11-03, whatever GPL did)
static uint64_t g_nlinked_pub;
void mtl_hybrid_stats(uint64_t *draws, uint64_t *made, uint64_t *none) { if (draws) *draws = atomic_load(&g_hy_draws); if (made) *made = __atomic_load_n(&g_nlinked_pub, __ATOMIC_RELAXED); if (none) *none = 0; }
// Pipeline-side attribution for the [longframe] line (vka_extra.c): the saver's time, the frame path's waits for a prewarm thread making the same pipeline
void vka_pso_waits(uint64_t *save_ns, uint64_t *pw_wait_ns) { if (save_ns) *save_ns = atomic_load(&g_save_ns_total); if (pw_wait_ns) *pw_wait_ns = atomic_load(&g_pw_wait_ns); }

// ---------- Graphics pipelines ----------
// The map's value: the pipeline (VK_NULL_HANDLE = failed, its draws skipped), whether it is a fast-linked one, and whether a thread is still making it (busy: the frame path
// waits for that thread instead of making it a second time). p and linked change in place when the optimized pipeline replaces the linked one
typedef struct gval {
    VkPipeline p;
    _Atomic uint64_t used;
    uint64_t created, retired_at;
    uint64_t last_fence;   // replay thread only, old Qualcomm graphics handles
    uint8_t linked, busy, pw, waited, evicted, optimizing, drawn, released;
    uint8_t large, slow, reused, critical, small;
    uint8_t ahead, absent;   // compute (DM_VK_CS_AHEAD): being fetched from the driver's cache now; the cache lacks it and nothing has made it
    pid_t tid;
    rank_use *activity;   // replay thread only, assigned on the first real request
    uint64_t last_frame, request_start;
    int late, rebuilt;
    _Atomic uint32_t build_us;
    vkpr_sample first_sample, *sample;
} gval;   // pw, tid: a prewarm thread is making it (busy), that thread (busy_wait); waited: a draw already waited for it
// drawn: a draw obtained it (gfx_obtain without prewarm); released: vka_pso_release_unused destroyed its pipeline (never bound), the next draw makes it again from the cache
static _Atomic uint64_t g_pso_epoch, g_gfx_keys;
typedef struct { vka_shader *sh[VKA_NSTAGE]; VkPipelineLayout layout; vka_gkey k; } gkey_full;   // (sh[5], compute, stays NULL)
static kmap g_gfx = {.klen = sizeof(gkey_full)};
static pthread_cond_t g_busy_cv = PTHREAD_COND_INITIALIZER;
// The create info of a graphics pipeline, built in place (its members point at one another): the whole pipeline and each stage library take their parts from it
typedef struct {
    VkPipelineShaderStageCreateInfo ss[5]; uint32_t ns; VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rsg[5];
    VkBool32 gl_true; uint32_t afunc; VkSpecializationMapEntry me, ae; VkSpecializationInfo spec, aspec;
    VkVertexInputBindingDescription vb[33]; VkVertexInputAttributeDescription va[32]; VkVertexInputBindingDivisorDescription vd[33];
    VkPipelineVertexInputDivisorStateCreateInfo vds; VkPipelineVertexInputStateCreateInfo vi; VkPipelineInputAssemblyStateCreateInfo ia; VkPipelineTessellationStateCreateInfo ts; VkPipelineTessellationDomainOriginStateCreateInfo tdo;
    VkPipelineViewportStateCreateInfo vp; VkPipelineRasterizationStateCreateInfo rs; VkPipelineMultisampleStateCreateInfo ms; VkSampleMask sample_mask; VkPipelineDepthStencilStateCreateInfo ds;
    VkPipelineColorBlendAttachmentState cb[8]; VkPipelineColorBlendStateCreateInfo bs; VkDynamicState dyn[24]; VkPipelineDynamicStateCreateInfo dy;
    VkFormat cf[8]; VkPipelineRenderingCreateInfo ri; VkGraphicsPipelineCreateInfo ci; int tess, mesh;   // mesh: a task / mesh pipeline (pstate_fill)
    VkDescriptorSetLayout set0;   // the layout's set 0 (the library probe's independent-sets layout)
    vka_shader *sh[VKA_NSTAGE];
} pstate;

// A VkFormat's class for colour outputs: 1 UINT, 2 SINT, 0 the rest (float, normalized, scaled)
static int vkf_int_class(uint32_t f) {
    static const uint16_t u[] = {13, 20, 27, 34, 41, 48, 55, 62, 68, 74, 81, 88, 95, 98, 101, 104, 107, 110, 113, 116, 119};
    for (size_t i = 0; i < sizeof u / sizeof *u; i++) { if (f == u[i]) return 1; if (f == u[i] + 1u) return 2; }
    return 0;
}
// VKA_FS_RETYPE: the pixel shader's float outputs (fout_types) that it writes (fout_mask) into UINT / SINT attachments of the key: retyped in its module (vka_shader_fout_module)
static void fout_masks(const vka_shader *fs, const vka_gkey *k, uint32_t *um, uint32_t *sm) {
    *um = *sm = 0;
    for (uint32_t i = 0; i < k->ncolor && i < 8; i++) {
        int c = vkf_int_class(k->cfmt[i]);
        if (c && (fs->e->fout_mask >> i & 1) && (fs->e->fout_types >> (2 * i) & 3) == DMSH_VK_TYPE_FLOAT) { if (c == 1) *um |= 1u << i; else *sm |= 1u << i; }
    }
}
// 0 = a stage's module is missing (logged by vka_shader_module)
static int pstate_fill(pstate *P, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k) {
    memset(P, 0, sizeof *P);
    memcpy(P->sh, sh, sizeof P->sh);
    if (k->topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST) {
        if (!V.tess || !k->patch_cp || k->patch_cp > V.props.limits.maxTessellationPatchSize || !sh[3] || !sh[4]) return 0;
        // Older ABI-compatible libraries can still run ordinary draws. Their domain modules used default execution modes.
        if (!sh[4]->lib || sh[4]->lib->by_abi) {
            VRED_ONCE("tessellation needs a domain shader built for the current Vulkan shader chain");
            return 0;
        }
    }
    // Stages: vertex, tess control, tess evaluation, geometry, fragment; the GL depth constant on the last of the first four. A mesh pipeline (NVN2 task and mesh programs,
    // nvnCommandBufferDrawMeshTasks): task (optional), mesh, fragment, the GL depth constant on the mesh stage; it has no vertex input or input assembly state
    static const int ovtx[5] = {0, 3, 4, 2, 1}, omesh[5] = {6, 7, 1, -1, -1};
    const int mesh = sh[7] != NULL, *order = mesh ? omesh : ovtx, nord = mesh ? 3 : 5;
    int last_pre = -1;
    for (int i = 0; i < nord - 1; i++) if (sh[order[i]]) last_pre = order[i];
    P->gl_true = VK_TRUE; P->me = (VkSpecializationMapEntry){DMSH_VK_SPEC_GL_DEPTH, 0, sizeof(VkBool32)}; P->spec = (VkSpecializationInfo){1, &P->me, sizeof P->gl_true, &P->gl_true};
    const int afn = k->alpha_func & VKA_AF_FUNC;   // (the bit above it: VKA_AF_EARLY_NW, vka_shader_pfb_pick)
    if (afn && afn != 8) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("pipeline with the NVN alpha test on: function %d (DM_VK_ALPHA_STRIP drops it)", afn); }
    P->afunc = (uint32_t)afn; P->ae = (VkSpecializationMapEntry){DMSH_VK_SPEC_ALPHA_FUNC, 0, sizeof(uint32_t)};   // the alpha test's function on an F_ALPHA_TEST pixel shader
    P->aspec = (VkSpecializationInfo){1, &P->ae, sizeof P->afunc, &P->afunc};
    // DM_VK_VARY_TRIM (live, default 0; vka_draw.c sets the key's VKA_FS_VARY): a plain vertex + pixel pipeline takes the pair's modules with the varyings cut (vka_shader_vary_pair). Only library shaders
    // (no remap / derived key), no vertex retype, no texture retype, no pool-feedback twin, base pixel variant: each stage then uses exactly the base module the cut replaces
    VkShaderModule vary_vs = VK_NULL_HANDLE, vary_fs = VK_NULL_HANDLE;
    if (!mesh && sh[0] && sh[1] && !sh[2] && !sh[3] && !sh[4] && k->fs_variant >= VKA_FS_VARY && k->fs_variant <= VKA_FS_WPOS + 5 && !(k->vin_u | k->vin_s)
        && sh[0]->key == sh[0]->e->key && sh[1]->key == sh[1]->e->key) {
        int ok = 1;
        for (int st = 0; st < 2; st++) { int rg = vka_shader_tex_range(sh[st]); if (rg >= 0 && rg < 5 && (k->tex_u[rg] | k->tex_s[rg])) ok = 0; }
        if (k->early_bounds) ok = 0;   // (its module is made from the base one, vka_shader_tex_module)
        VkShaderModule fb = ok ? vka_shader_module(sh[1], DMSH_VK_MOD_BASE) : VK_NULL_HANDLE;
        int fv = k->fs_variant, x = fv >= VKA_FS_WPOS ? (fv - VKA_FS_WPOS) % 3 : fv >= VKA_FS_UV ? fv - VKA_FS_UV : fv == VKA_FS_TAN ? 1 : fv == VKA_FS_TANF ? 2 : 0;   // x: 1 TAN, 2 TANF
        int mode = (fv == VKA_FS_VARYPK) | (x == 1 ? 2 : x == 2 ? 6 : 0) | ((fv >= VKA_FS_UV && fv < VKA_FS_WPOS) || fv >= VKA_FS_WPOS + 3 ? 8 : 0) | (fv >= VKA_FS_WPOS ? 16 : 0);   // DM_VK_UV_PS, DM_VK_WPOS_DEPTH
        if (fb && vka_shader_pfb_pick(fb, k->a2c, k->alpha_func) == fb) vka_shader_vary_pair(sh[0], sh[1], mode, &vary_vs, &vary_fs);
    }
    for (int i = 0; i < nord; i++) {
        vka_shader *s = sh[order[i]]; if (!s) continue;
        int fs = order[i] == 1, gl = k->gl_depth && order[i] == last_pre && (s->e->flags & DMSH_VK_F_GL_DEPTH);
        uint32_t fu = 0, fsm = 0; if (fs && k->fs_variant == VKA_FS_RETYPE) fout_masks(s, k, &fu, &fsm);
        VkShaderModule mod = order[i] == 0 && (k->vin_u | k->vin_s) ? vka_shader_vin_module(s, k->vin_u, k->vin_s) : order[i] == 2 && k->gs_fx ? vka_shader_gs_module(s)
                           : fs && k->fs_variant == VKA_FS_FLAT ? vka_shader_flat_module(s)   // DM_VK_FLAT_FS
                           : fs && k->fs_variant >= VKA_FS_VARY && k->fs_variant <= VKA_FS_WPOS + 5 ? vka_shader_module(s, DMSH_VK_MOD_BASE)   // DM_VK_VARY_TRIM (the pair's below)
                           : fs && k->fs_variant == VKA_FS_RETYPE ? (fu | fsm ? vka_shader_fout_module(s, fu, fsm) : vka_shader_module(s, DMSH_VK_MOD_BASE))
                           : vka_shader_module(s, fs ? k->fs_variant : DMSH_VK_MOD_BASE);
        if (mod && order[i] == 0 && vary_vs) mod = vary_vs;   // DM_VK_VARY_TRIM
        if (mod && fs && vary_fs) mod = vary_fs;
        // A shader with no guest colour outputs only gets this mask for the private attachment.
        if (fs && s->depth_color && k->ncolor == 1 && k->cfmt[0] == VK_FORMAT_R8_UNORM && k->att[0].mask)
            mod = s->depth_color;
        if (!mod && order[i] == 2 && k->gs_fx) mod = vka_shader_module(s, DMSH_VK_MOD_BASE);   // no module with the claim (logged): the shader as it is
        if (mod && order[i] == 2 && sh[1]) {   // the pixel shader's inputs the geometry shader does not write, added (vka_shader_gs_link_module); none: the module above
            VkShaderModule lm = vka_shader_gs_link_module(s, sh[0], sh[1], k->gs_fx && mod == vka_shader_gs_module(s));
            if (lm) mod = lm;
        }
        if (!mod) return 0;
        // A task or mesh module that reads its subgroup lanes, with its specialization constants folded in instead of VkSpecializationInfo (vka_shader_spec_module)
        VkShaderModule frz = order[i] >= 6 ? vka_shader_spec_module(s, gl) : VK_NULL_HANDLE;
        if (frz) mod = frz;
        // Float textures and images bound to integer texture views (vka_draw.c tex_masks): the module above with them retyped (vka_shader_tex_module); not with the geometry claim
        int rg = vka_shader_tex_range(s);
        unsigned tess_mode = order[i] == 4 ? k->tess_mode : 0;
        unsigned early_bounds = fs && k->early_bounds;
        if (rg >= 0 && rg < 5 && ((k->tex_u[rg] | k->tex_s[rg]) || tess_mode || early_bounds) && !(fs && k->fs_variant == VKA_FS_FLAT)) {   // (the flat stand-in samples nothing)
            vka_texmod_key tk = {fs ? (k->fs_variant == VKA_FS_RETYPE || k->fs_variant >= VKA_FS_VARY ? DMSH_VK_MOD_BASE : k->fs_variant) : DMSH_VK_MOD_BASE, order[i] == 0 ? k->vin_u : 0, order[i] == 0 ? k->vin_s : 0,
                                 fu, fsm, frz ? gl : -1, k->tex_u[rg], k->tex_s[rg], tess_mode, early_bounds};
            VkShaderModule t = order[i] == 2 && k->gs_fx ? VK_NULL_HANDLE : vka_shader_tex_module(s, &tk);
            if (!t && tess_mode && (tk.tex_u | tk.tex_s)) {
                tk.tex_u = tk.tex_s = 0;
                t = vka_shader_tex_module(s, &tk);
            }
            if (t) mod = t;
            else if (tess_mode) return 0;
            else if (tk.tex_u | tk.tex_s) VRED_ONCE("%016llx: a stage module with its textures retyped was not made: its integer texture views are read as floats", (unsigned long long)s->key);
        }
        // A pixel module that reports its pool reads was given early depth tests where they give the late ones' result; alpha to coverage, or its alpha test on, takes the
        // twin without them (vka_shader.c "Texture pool reads")
        if (fs) mod = vka_shader_pfb_pick(mod, k->a2c, k->alpha_func);
        uint32_t n = P->ns++;
        P->ss[n] = (VkPipelineShaderStageCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = (VkShaderStageFlagBits)stage_bit(s->e->stage), .module = mod, .pName = "main",
                                                    .pSpecializationInfo = frz ? NULL : gl ? &P->spec : fs && P->afunc && (s->e->flags & DMSH_VK_F_ALPHA_TEST) ? &P->aspec : NULL};
        uint32_t pin = (s->e->flags & DMSH_VK_F_SUBGROUP) ? vka_shader_sg_pin(s->e->stage) : 0;   // subgroup shaders of a stage whose size the device varies: pinned to the library's (vka_shader_sg_pin)
        if (pin) { P->rsg[n] = (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, .requiredSubgroupSize = pin};
                   P->ss[n].pNext = &P->rsg[n]; }
    }
    uint32_t nvb = 0, nva = 0, nvd = 0;
    if (k->vin_static) {
        for (uint32_t i = 0; i < 32; i++) if (k->va[i].used) P->va[nva++] = (VkVertexInputAttributeDescription){i, k->va[i].binding, (VkFormat)k->va[i].fmt, k->va[i].offset};
        for (uint32_t i = 0; i < 33; i++) if (k->vb[i].used) {
            P->vb[nvb++] = (VkVertexInputBindingDescription){i, k->vb[i].stride, k->vb[i].divisor ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
            if (k->vb[i].divisor > 1) P->vd[nvd++] = (VkVertexInputBindingDivisorDescription){i, k->vb[i].divisor};
        }
    }
    P->vds = (VkPipelineVertexInputDivisorStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO, .vertexBindingDivisorCount = nvd, .pVertexBindingDivisors = P->vd};
    P->vi = (VkPipelineVertexInputStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .pNext = nvd ? &P->vds : NULL, .vertexBindingDescriptionCount = nvb, .pVertexBindingDescriptions = P->vb,
                                                   .vertexAttributeDescriptionCount = nva, .pVertexAttributeDescriptions = P->va};
    P->ia = (VkPipelineInputAssemblyStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = (VkPrimitiveTopology)k->topo};
    // The translated domain shaders take OpenGL's tessellation coordinates (Ryujinx's Vulkan backend draws them with a lower-left domain
    // origin): with Vulkan's default, upper-left, the vertex order the module declares (the control section's, vk_android_build.py tess_modes_set) comes out reversed
    P->tdo = (VkPipelineTessellationDomainOriginStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_DOMAIN_ORIGIN_STATE_CREATE_INFO, .domainOrigin = VK_TESSELLATION_DOMAIN_ORIGIN_LOWER_LEFT};
    P->ts = (VkPipelineTessellationStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, .pNext = &P->tdo, .patchControlPoints = k->patch_cp};
    P->vp = (VkPipelineViewportStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};   // one viewport, as nvn_mtl.m draws
    P->rs = (VkPipelineRasterizationStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .depthClampEnable = k->depth_clamp && V.depth_clamp,
        .polygonMode = (VkPolygonMode)k->poly_mode, .lineWidth = 1.0f};
    P->ms = (VkPipelineMultisampleStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = (VkSampleCountFlagBits)(k->samples ? k->samples : 1), .alphaToCoverageEnable = k->a2c};
    if (k->samples_off) { P->sample_mask = ~(VkSampleMask)k->samples_off; P->ms.pSampleMask = &P->sample_mask; }
    P->ds = (VkPipelineDepthStencilStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .maxDepthBounds = 1.0f};
    for (int i = 0; i < k->ncolor; i++)
        P->cb[i] = (VkPipelineColorBlendAttachmentState){k->att[i].en, (VkBlendFactor)k->att[i].src, (VkBlendFactor)k->att[i].dst, (VkBlendOp)k->att[i].op,
                                                          (VkBlendFactor)k->att[i].srca, (VkBlendFactor)k->att[i].dsta, (VkBlendOp)k->att[i].opa, k->att[i].mask};
    P->bs = (VkPipelineColorBlendStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .logicOpEnable = k->logic_en, .logicOp = (VkLogicOp)k->logic_op, .attachmentCount = k->ncolor, .pAttachments = P->cb};
    static const VkDynamicState base[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE,
        VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE,
        VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
        VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        VK_DYNAMIC_STATE_LINE_WIDTH};
    uint32_t nd = 0;
    for (size_t i = 0; i < sizeof base / sizeof *base; i++)   // (a mesh pipeline may not name the primitive topology or restart: it has no input assembly)
        if (!mesh || (base[i] != VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY && base[i] != VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE)) P->dyn[nd++] = base[i];
    if (!k->vin_static && !mesh) P->dyn[nd++] = VK_DYNAMIC_STATE_VERTEX_INPUT_EXT;
    if (V.depth_bounds) P->dyn[nd++] = VK_DYNAMIC_STATE_DEPTH_BOUNDS;   // NVN's SetDepthBounds, set at the draw (vka_draw.c); the pipeline's own (0, 1) otherwise
    if (V.vrs) P->dyn[nd++] = VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR;   // DM_VK_VRS: each pass sets it (vka_draw.c vrs_pass)
    P->dy = (VkPipelineDynamicStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = nd, .pDynamicStates = P->dyn};
    for (int i = 0; i < k->ncolor; i++) P->cf[i] = (VkFormat)k->cfmt[i];
    P->ri = (VkPipelineRenderingCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = k->ncolor, .pColorAttachmentFormats = P->cf,
                                            .depthAttachmentFormat = (VkFormat)k->dfmt, .stencilAttachmentFormat = (VkFormat)k->sfmt};
    P->tess = !mesh && (sh[3] || sh[4]); P->mesh = mesh;
    P->ci = (VkGraphicsPipelineCreateInfo){VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = vka_classic_rp() ? P->ri.pNext : &P->ri, .stageCount = P->ns, .pStages = P->ss, .pVertexInputState = mesh ? NULL : &P->vi,
        .pInputAssemblyState = mesh ? NULL : &P->ia,
        .pTessellationState = P->tess ? &P->ts : NULL, .pViewportState = &P->vp, .pRasterizationState = &P->rs, .pMultisampleState = &P->ms, .pDepthStencilState = &P->ds, .pColorBlendState = &P->bs,
        .pDynamicState = &P->dy, .layout = lay->layout, .flags = V.vrs_att && !vka_classic_rp() ? VK_PIPELINE_CREATE_RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR : 0};   // DM_VK_VRS_DIST: the material pass binds a rate image
    if (vka_classic_rp()) { P->ci.renderPass = vka_rp_compat(P->cf, k->ncolor, (VkFormat)k->dfmt, (VkFormat)k->sfmt, k->samples); P->ci.subpass = 0; }   // DM_VK_CLASSIC_RP
    P->set0 = lay->set0;
    return 1;
}
static const char *stage_name(VkShaderStageFlagBits b) { return b == VK_SHADER_STAGE_VERTEX_BIT ? "vertex" : b == VK_SHADER_STAGE_FRAGMENT_BIT ? "fragment" : b == VK_SHADER_STAGE_GEOMETRY_BIT ? "geometry"
                                                              : b == VK_SHADER_STAGE_TASK_BIT_EXT ? "task" : b == VK_SHADER_STAGE_MESH_BIT_EXT ? "mesh" : "tessellation"; }
// Pipelines being made now (whole pipelines, any thread): the watchdog's dump names them (vka_pso_wait_dump), so a stop inside the driver's compiler says which shaders
// (a frame-pointer backtrace ends in the stripped driver). Slots are claimed with a compare-and-swap; a build that finds none full is simply not listed
enum { NBUILD = 16 };
static struct { _Atomic pid_t tid; _Atomic int pw; _Atomic uint64_t t0, vs, fs; const char *_Atomic what; } g_build[NBUILD];
static __thread int t_pw;   // this thread is a prewarm thread (pw_run_record): its builds are marked pw in g_build
static void vka_pso_wait_dump(void) {
    uint64_t t = now_ns(); int n = 0;
    for (int i = 0; i < NBUILD; i++) { pid_t id = atomic_load(&g_build[i].tid); if (!id) continue; n++;
        fprintf(stderr, "[dm] [vk] %s being made by thread %d for %.1f s: shaders %016llx %016llx\n", atomic_load(&g_build[i].what), (int)id, (t - atomic_load(&g_build[i].t0)) / 1e9,
                (unsigned long long)atomic_load(&g_build[i].vs), (unsigned long long)atomic_load(&g_build[i].fs)); }
    if (!n) fprintf(stderr, "[dm] [vk] no pipeline being made\n");
}
void crash_set_wait_dump(void (*fn)(void));
static void build_reg(void) { crash_set_wait_dump(vka_pso_wait_dump); }
static int build_begin(const char *what, uint64_t vs, uint64_t fs) {
    static pthread_once_t o = PTHREAD_ONCE_INIT; pthread_once(&o, build_reg);
    for (int i = 0; i < NBUILD; i++) { pid_t z = 0; if (atomic_compare_exchange_strong(&g_build[i].tid, &z, -1)) {
        atomic_store(&g_build[i].what, what); atomic_store(&g_build[i].pw, t_pw); atomic_store(&g_build[i].vs, vs); atomic_store(&g_build[i].fs, fs); atomic_store(&g_build[i].t0, now_ns()); atomic_store(&g_build[i].tid, gettid()); return i; } }
    return -1;
}
// Shaders (pre-rasterization or compute keys) whose build took DM_VK_PREWARM_HEAVY_MS or more on this driver, kept beside its pipeline cache (<cache file>.heavy, a hex key
// a line, appended as they are found). Turnip compiles some of them again every run, cache hit or not (Ocarina of Time: vertex b1f06157308e3b22 8.6-18 s in each of four
// runs), and prewarm threads that start them in the same second all pass the age check of pw_heavy_hold: three at once took 58,619 maps of 65,530. A known one is held
// from its start
enum { NHEAVY = 1024 };
static uint64_t g_heavy[NHEAVY]; static _Atomic int g_heavy_n; static char g_heavy_path[1100]; static pthread_mutex_t g_heavy_mu = PTHREAD_MUTEX_INITIALIZER;
static int heavy_has(uint64_t k) { int n = atomic_load(&g_heavy_n); for (int i = 0; i < n; i++) if (g_heavy[i] == k) return 1; return 0; }
static void heavy_add(uint64_t k, int save) {
    pthread_mutex_lock(&g_heavy_mu);
    int n = atomic_load(&g_heavy_n);
    if (k && n < NHEAVY && !heavy_has(k)) {
        g_heavy[n] = k; atomic_store(&g_heavy_n, n + 1);
        if (!g_heavy_path[0] && g_pc_path[0]) snprintf(g_heavy_path, sizeof g_heavy_path, "%s.heavy", g_pc_path);
        FILE *f = save && g_heavy_path[0] ? fopen(g_heavy_path, "a") : NULL;
        if (f) { fprintf(f, "%016llx\n", (unsigned long long)k); fclose(f); }
    }
    pthread_mutex_unlock(&g_heavy_mu);
}
static void heavy_load(void) {
    if (!g_pc_path[0]) return;
    pthread_mutex_lock(&g_heavy_mu); snprintf(g_heavy_path, sizeof g_heavy_path, "%s.heavy", g_pc_path); pthread_mutex_unlock(&g_heavy_mu);
    FILE *f = fopen(g_heavy_path, "r"); if (!f) return;
    char ln[64]; while (fgets(ln, sizeof ln, f)) { uint64_t k = strtoull(ln, NULL, 16); if (k) heavy_add(k, 0); }
    fclose(f);
    VLOG("long compiles: %d shaders of earlier runs on this driver (%s): prewarm makes them one at a time (DM_VK_PREWARM_HEAVY_MS)", atomic_load(&g_heavy_n), g_heavy_path);
}
// Speculative compiles that did not finish (vka_pwbusy.h): while a prewarm key or an optimizer's twin builds, its shader key is in <cache file>.busy; a key still there at
// the next start was building when the process ended, and joins <cache file>.unfinished, which prewarm and the optimizer leave out on this driver (a workaround for a
// driver compiler that runs away on one shader: Pokopia's af8f64d9f5542ef2, 60-77 s and the process's memory maps on Qualcomm's). A build of it that finishes on any path
// takes it off the list (build_end)
static vkpb_set g_unf; static char g_busy_path[1100], g_unf_path[1100]; static pthread_mutex_t g_unf_mu = PTHREAD_MUTEX_INITIALIZER; static _Atomic int g_unf_n;
static _Atomic uint32_t g_pw_unf;   // prewarm keys left out for it this run
static void unf_write(const char *path, const vkpb_set *s) {   // caller holds g_unf_mu; a temporary file renamed over it, so a crash mid-write leaves the old one
    if (!path[0]) return;
    char b[VKPB_MAX * 17 + 1], tmp[1200]; size_t n = vkpb_format(s, b, sizeof b);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w"); if (!f) return;
    if (fwrite(b, 1, n, f) != n) { fclose(f); unlink(tmp); return; }
    if (fclose(f) || rename(tmp, path)) unlink(tmp);
}
static int unf_read(const char *path, vkpb_set *s) {
    FILE *f = fopen(path, "r"); if (!f) return 0;
    char b[VKPB_MAX * 17 + 64]; size_t n = fread(b, 1, sizeof b, f); fclose(f);
    return vkpb_parse(s, b, n);
}
static int unf_has(uint64_t k) { if (!k || !atomic_load(&g_unf_n)) return 0; pthread_mutex_lock(&g_unf_mu); int r = vkpb_has(&g_unf, k); pthread_mutex_unlock(&g_unf_mu); return r; }
static void unf_load(void) {   // once, at the pipeline cache's opening (pc_open_once), before the prewarm threads start
    if (!g_pc_path[0]) return;
    pthread_mutex_lock(&g_unf_mu);
    snprintf(g_busy_path, sizeof g_busy_path, "%s.busy", g_pc_path); snprintf(g_unf_path, sizeof g_unf_path, "%s.unfinished", g_pc_path);
    unf_read(g_unf_path, &g_unf);
    vkpb_set busy; memset(&busy, 0, sizeof busy); unf_read(g_busy_path, &busy);
    int added = vkpb_carry(&g_unf, &busy);
    for (int i = 0; i < busy.n; i++)
        VRED("pipeline compile of shader %016llx was still running when the process ended (an earlier run on this driver): prewarm and the optimizer leave it out from now "
             "on (%s); a draw that needs it still has it made", (unsigned long long)busy.k[i], g_unf_path);
    if (added) unf_write(g_unf_path, &g_unf);
    if (busy.n) unlink(g_busy_path);
    atomic_store(&g_unf_n, g_unf.n);
    if (g_unf.n && !added) VLOG("speculative compiles left out: %d shaders whose compile did not finish in an earlier run on this driver (%s)", g_unf.n, g_unf_path);
    pthread_mutex_unlock(&g_unf_mu);
}
// Creating, renaming and unlinking a file for every pipeline can dominate a
// cache hit on removable storage. Keep one descriptor for this cache's lifetime.
// As before, publish before invoking the driver and clear only after return.
static void spec_change(uint64_t k, int begin) {
    static vkpb_slots slots;
    static int fd = -1, fallback;
    if (!k || !g_busy_path[0]) return;
    pthread_mutex_lock(&g_unf_mu);
    int i = vkpb_change(&slots, k, begin);
    if (i >= 0) {
        if (!fallback && fd < 0) {
            // Previous contents have already been read by unf_load.
            fd = open(g_busy_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
        }
        if (fallback || !vkpb_write_slot(fd, i, slots.key[i])) {
            if (fd >= 0) { close(fd); fd = -1; }
            fallback = 1;
            vkpb_set busy = {0};
            for (int j = 0; j < VKPB_MAX; j++) vkpb_add(&busy, slots.key[j]);
            if (busy.n) unf_write(g_busy_path, &busy);
            else unlink(g_busy_path);
        }
    }
    pthread_mutex_unlock(&g_unf_mu);
}
static void spec_begin(uint64_t k) { spec_change(k, 1); }
static void spec_end(uint64_t k) { spec_change(k, 0); }
static void unf_done(uint64_t k) {   // a build of shader k returned (build_end): off the unfinished list
    if (!k || !atomic_load(&g_unf_n)) return;
    pthread_mutex_lock(&g_unf_mu);
    if (vkpb_del(&g_unf, k)) {
        atomic_store(&g_unf_n, g_unf.n); unf_write(g_unf_path, &g_unf);
        VLOG("pipeline compile of shader %016llx finished this time: no longer left out of prewarm (%s)", (unsigned long long)k, g_unf_path);
    }
    pthread_mutex_unlock(&g_unf_mu);
}
static void build_end(int i) {
    if (i < 0) return;
    uint64_t vs = atomic_load(&g_build[i].vs), fs = atomic_load(&g_build[i].fs), age = now_ns() - atomic_load(&g_build[i].t0);
    const char *what = atomic_load(&g_build[i].what);
    atomic_store(&g_build[i].tid, 0);
    int ms = VKA_ENV("DM_VK_PREWARM_HEAVY_MS", 1000);
    uint64_t k = vs ? vs : fs;
    unf_done(k);
    if (k && ms > 0 && age >= (uint64_t)ms * 1000000ull && !heavy_has(k)) {
        heavy_add(k, 1);
        VLOG("long compile: %s of shader %016llx took %.1f s: remembered (%s), compiles hold for such shaders", what, (unsigned long long)k, age / 1e9, g_heavy_path[0] ? g_heavy_path : "this run only");
    }
}
// The same list in the log, with each thread's name (the memory maps thread's histogram, vka_mem.c maps_hist_log, DM_VK_MAPS_HIST): which compiles run while the maps
// outside the guest block climb
void vka_pso_builds_log(void) {
    uint64_t t = now_ns(); int n = 0;
    for (int i = 0; i < NBUILD; i++) {
        pid_t id = atomic_load(&g_build[i].tid); if (id <= 0) continue;
        char path[64], comm[32] = "?"; snprintf(path, sizeof path, "/proc/self/task/%d/comm", (int)id);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { ssize_t k = read(fd, comm, sizeof comm - 1); close(fd); if (k > 0) { comm[k] = 0; if (comm[k - 1] == '\n') comm[k - 1] = 0; } }
        VLOG("  being made now: %s by thread %d '%s' for %.1f s (shaders %016llx %016llx)", atomic_load(&g_build[i].what), (int)id, comm,
             (t - atomic_load(&g_build[i].t0)) / 1e9, (unsigned long long)atomic_load(&g_build[i].vs), (unsigned long long)atomic_load(&g_build[i].fs));
        n++;
    }
    if (!n) VLOG("  being made now: no pipeline");
}
// DM_VK_PSO_STATS=1 (restart, diagnostic): every whole pipeline is made with the driver's statistics captured (VK_KHR_pipeline_executable_properties) and logs one
// `pso stats` line a stage: the shaders' keys, then each statistic the driver reports (Turnip: instructions, nops, registers, max waves, sync stalls...); with
// DM_VK_PSO_ISA=<dir> (files the app can write) each stage's internal representations (Turnip: NIR and the ir3 disassembly) go to <dir>/<vertex>_<fragment>_<stage>.txt.
// Read with the pipeline cache off (DM_VK_PCACHE=0) and the libraries off (DM_VK_GPL=0): a cached or linked pipeline has no statistics
static void pso_stats(VkPipeline p, vka_shader *const sh[VKA_NSTAGE], int mesh) {
    static PFN_vkGetPipelineExecutablePropertiesKHR gp; static PFN_vkGetPipelineExecutableStatisticsKHR gs; static PFN_vkGetPipelineExecutableInternalRepresentationsKHR gi;
    if (!gp) { gp = (PFN_vkGetPipelineExecutablePropertiesKHR)vk.vkGetDeviceProcAddr(V.dev, "vkGetPipelineExecutablePropertiesKHR");
               gs = (PFN_vkGetPipelineExecutableStatisticsKHR)vk.vkGetDeviceProcAddr(V.dev, "vkGetPipelineExecutableStatisticsKHR");
               gi = (PFN_vkGetPipelineExecutableInternalRepresentationsKHR)vk.vkGetDeviceProcAddr(V.dev, "vkGetPipelineExecutableInternalRepresentationsKHR"); }
    if (!gp || !gs) return;
    const vka_shader *pre = mesh ? sh[7] : sh[0];
    unsigned long long vk_ = pre ? (unsigned long long)pre->key : 0, fk = sh[1] ? (unsigned long long)sh[1]->key : 0;
    VkPipelineInfoKHR pi = {VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, .pipeline = p};
    VkPipelineExecutablePropertiesKHR ep[8]; uint32_t ne = 8;
    for (uint32_t i = 0; i < 8; i++) ep[i] = (VkPipelineExecutablePropertiesKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR};
    if (gp(V.dev, &pi, &ne, ep) < 0) return;
    char isa_dir[256]; int isa = vka_env_str("DM_VK_PSO_ISA", isa_dir, sizeof isa_dir) && isa_dir[0] && strcmp(isa_dir, "1");
    for (uint32_t e = 0; e < ne; e++) {
        VkPipelineExecutableInfoKHR ei = {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, .pipeline = p, .executableIndex = e};
        VkPipelineExecutableStatisticKHR st[48]; uint32_t ns = 48;
        for (uint32_t i = 0; i < 48; i++) st[i] = (VkPipelineExecutableStatisticKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR};
        char line[1600]; size_t o = (size_t)snprintf(line, sizeof line, "pso stats %016llx/%016llx %s:", vk_, fk, ep[e].name);
        if (gs(V.dev, &ei, &ns, st) >= 0)
            for (uint32_t i = 0; i < ns && o < sizeof line; i++) {
                const VkPipelineExecutableStatisticKHR *s = &st[i];
                if (s->format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR) o += (size_t)snprintf(line + o, sizeof line - o, " %s=%g;", s->name, s->value.f64);
                else if (s->format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR) o += (size_t)snprintf(line + o, sizeof line - o, " %s=%u;", s->name, s->value.b32);
                else o += (size_t)snprintf(line + o, sizeof line - o, " %s=%llu;", s->name, (unsigned long long)s->value.u64);
            }
        VLOG("%s", line);
        if (isa && gi) {   // the representations: sizes first, then the text
            VkPipelineExecutableInternalRepresentationKHR ir[4]; uint32_t nr = 4;
            for (uint32_t i = 0; i < 4; i++) ir[i] = (VkPipelineExecutableInternalRepresentationKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR};
            if (gi(V.dev, &ei, &nr, ir) < 0) continue;
            for (uint32_t i = 0; i < nr; i++) ir[i].pData = ir[i].dataSize ? malloc(ir[i].dataSize) : NULL;
            if (gi(V.dev, &ei, &nr, ir) >= 0) {
                char path[400]; snprintf(path, sizeof path, "%s/%016llx_%016llx_%u.txt", isa_dir, vk_, fk, e);
                FILE *f = fopen(path, "w");
                if (f) { for (uint32_t i = 0; i < nr; i++) if (ir[i].pData) fprintf(f, "==== %s: %s\n%.*s\n", ir[i].name, ir[i].description, (int)ir[i].dataSize, (const char *)ir[i].pData); fclose(f); }
            }
            for (uint32_t i = 0; i < nr; i++) free(ir[i].pData);
        }
    }
}
// The whole pipeline (optimized), with creation feedback (core in 1.3) for the line of a slow one: whether the pipeline cache had it and each stage's share. how: NULL = on the
// frame path (counted as the frame's), else where it was made (" in the background", " (prewarm)")
static VkPipeline full_pipeline(pstate *P, vka_shader *const sh[VKA_NSTAGE], const char *how) {
    VkPipelineCreationFeedback fb_all = {0}, fb_st[5]; memset(fb_st, 0, sizeof fb_st);
    VkPipelineCreationFeedbackCreateInfo fbi = {VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO, .pNext = P->ci.pNext, .pPipelineCreationFeedback = &fb_all,
                                                .pipelineStageCreationFeedbackCount = P->ns, .pPipelineStageCreationFeedbacks = fb_st};
    P->ci.pNext = &fbi;
    uint64_t t0 = now_ns();
    VkPipeline p = VK_NULL_HANDLE;
    const vka_shader *pre0 = P->mesh ? sh[7] : sh[0];
    int bslot = build_begin("whole graphics pipeline", pre0 ? pre0->key : 0, sh[1] ? sh[1]->key : 0);
    VkPipelineCreateFlags flags0 = P->ci.flags;
    if (V.pexec) P->ci.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR | VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR;
    int probe = g_pw_probe && t_pw;
    if (probe) P->ci.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    VkResult r = vk.vkCreateGraphicsPipelines(V.dev, g_pc, 1, &P->ci, NULL, &p);
    if (probe) {
        uint64_t t = now_ns();
        VkResult first = r;
        if (r == VK_PIPELINE_COMPILE_REQUIRED) {
            P->ci.flags = flags0;
            r = vk.vkCreateGraphicsPipelines(V.dev, g_pc, 1, &P->ci, NULL, &p);
        }
        pw_probe_note(0, first, r, t0, t);
    }
    P->ci.flags = flags0;
    build_end(bslot);
    if (!r && V.pexec) pso_stats(p, sh, P->mesh);
    P->ci.pNext = fbi.pNext;
    uint64_t dns = now_ns() - t0; double ms_ = dns / 1e6;
    pthread_mutex_lock(&g_mu);
    if (r) { p = VK_NULL_HANDLE; g_nfail++; } else { g_ngfx++; g_made++; if (!how) g_frame_made++; }
    g_create_ms += ms_; if (!how) g_create_ns += dns;   // made in the background or by prewarm: not the frame's time
    pthread_mutex_unlock(&g_mu);
    if (r < 0) vka_rp_refused(P->ci.renderPass, r);   // classic render passes: that render pass is given to no later pipeline (VK_NULL_HANDLE with dynamic rendering: nothing)
    if ((!how || strcmp(how, " (prewarm)")) && !r && ms_ > 1000) vka_pso_save(2);   // a slow one on the frame path or in the background: saved within seconds, not at the 20 s periodic save (see vka_pso_save)
    const vka_shader *pre = P->mesh ? sh[7] : sh[0];   // the vertex shader, or a mesh pipeline's mesh shader
    if (VKA_ENV("DM_VK_PSO_HASH", 0)) {   // what the driver hashes, part by part: two runs' lines for the same shaders show which part moves between runs
        uint64_t vka_module_hash(VkShaderModule mod); static _Atomic int nh; char mh[100]; size_t o = 0; mh[0] = 0;
        for (uint32_t i = 0; i < P->ns && o < sizeof mh; i++) o += (size_t)snprintf(mh + o, sizeof mh - o, " %016llx", (unsigned long long)vka_module_hash(P->ss[i].module));
        uint64_t hs = fnv(P->va, sizeof P->va, fnv(P->vb, sizeof P->vb, fnv(&P->ia.topology, 4, fnv(&P->rs.depthClampEnable, sizeof P->rs - offsetof(VkPipelineRasterizationStateCreateInfo, flags), 1469598103934665603ull))));
        uint64_t hb = fnv(P->cb, sizeof P->cb, fnv(&P->bs.flags, sizeof P->bs - offsetof(VkPipelineColorBlendStateCreateInfo, flags) - sizeof(void *) - 4 * sizeof(float), fnv(P->dyn, P->dy.dynamicStateCount * sizeof *P->dyn, 1469598103934665603ull)));
        uint64_t hr = fnv(P->cf, P->ri.colorAttachmentCount * sizeof *P->cf, fnv(&P->ri.depthAttachmentFormat, 8, fnv(&P->ms.rasterizationSamples, 4, fnv(&P->ms.alphaToCoverageEnable, 4, 1469598103934665603ull))));
        uint64_t hp = 1469598103934665603ull; for (uint32_t i = 0; i < P->ns; i++) { const VkSpecializationInfo *sp = P->ss[i].pSpecializationInfo; if (sp) hp = fnv(sp->pData, sp->dataSize, fnv(&sp->pMapEntries[0], sizeof sp->pMapEntries[0], hp));
                                                                                 if (P->ss[i].pNext) hp = fnv(&((const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *)P->ss[i].pNext)->requiredSubgroupSize, 4, hp); }
        if (atomic_fetch_add(&nh, 1) < 3000) VLOG("pso hash vs %016llx fs %016llx: modules%s; vtx/raster %016llx blend/dyn %016llx targets %016llx spec %016llx flags %#x nvi %u/%u", pre ? (unsigned long long)pre->key : 0ull,
                                              sh[1] ? (unsigned long long)sh[1]->key : 0ull, mh, (unsigned long long)hs, (unsigned long long)hb, (unsigned long long)hr, (unsigned long long)hp, (unsigned)P->ci.flags, P->vi.vertexAttributeDescriptionCount, P->vi.vertexBindingDescriptionCount);
    }
    if (r) {   // every stage named: a geometry or tessellation shader in the pipeline is as likely to be the one the driver's compiler refused (DKB's terrain pipeline, 2026-11-07)
        static _Atomic int n;
        if (atomic_fetch_add(&n, 1) < 16) {
            char mid[96]; size_t o = 0; mid[0] = 0;
            if (!P->mesh && sh[3]) o += (size_t)snprintf(mid + o, sizeof mid - o, " tess control %016llx", (unsigned long long)sh[3]->key);
            if (!P->mesh && sh[4] && o < sizeof mid) o += (size_t)snprintf(mid + o, sizeof mid - o, " tess evaluation %016llx", (unsigned long long)sh[4]->key);
            if (!P->mesh && sh[2] && o < sizeof mid) o += (size_t)snprintf(mid + o, sizeof mid - o, " geometry %016llx", (unsigned long long)sh[2]->key);
            VRED("graphics pipeline (%s %016llx%s fragment %016llx, %u colour targets, topology %u): %d; its draws are skipped", P->mesh ? "mesh" : "vertex",
                 pre ? (unsigned long long)pre->key : 0ull, mid, sh[1] ? (unsigned long long)sh[1]->key : 0ull, P->ri.colorAttachmentCount, P->mesh ? 0u : P->ia.topology, r);
        }
    }
    else if (P->mesh) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32) VLOG("mesh pipeline: task %016llx mesh %016llx fragment %016llx, %.1f ms%s", sh[6] ? (unsigned long long)sh[6]->key : 0ull,
                                                                                      (unsigned long long)sh[7]->key, sh[1] ? (unsigned long long)sh[1]->key : 0ull, ms_, how ? how : ""); }
    else if (ms_ > 50) {
        static _Atomic int n;
        if (atomic_fetch_add(&n, 1) < 200) {
            // Turnip da3f9ea9b1 can leave application_cache_hit true on the first
            // failed stage lookup. Report its flag literally, without inferring stage reuse.
            char st[160]; size_t o = 0; st[0] = 0;
            for (uint32_t i = 0; i < P->ns && o < sizeof st; i++)
                o += (size_t)snprintf(st + o, sizeof st - o, "%s%s %.0f ms%s", i ? ", " : "", stage_name(P->ss[i].stage), (fb_st[i].flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT) ? fb_st[i].duration / 1e6 : -1.0,
                                      (fb_st[i].flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) ? " (cached)" : "");
            VLOG("graphics pipeline (%s %016llx fragment %016llx) took %.0f ms%s (pipeline cache %s; %s)", P->mesh ? "mesh" : "vertex", pre ? (unsigned long long)pre->key : 0ull, sh[1] ? (unsigned long long)sh[1]->key : 0ull, ms_, how ? how : "",
                 !(fb_all.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT) ? "?" : (fb_all.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) ? "hit flag set" : "hit flag clear", st[0] ? st : "no stage times");
        }
    }
    return p;
}

// ---------- Graphics pipeline libraries (VK_EXT_graphics_pipeline_library, V.gpl) ----------
// Making a pipeline the cache lacks took 60-160 ms on the Adreno 840's own driver (500 ms at the phone's 1 GHz thermal cap), on the replay thread in the middle of a frame:
// the frame's GPU work waited for the rest of its recording, and the game's frame-rate controller, which times frame start to GPU end, dropped to 20 fps for a moment.
// With libraries the pipeline is linked without optimization from four parts, each kept by its own key: vertex input, the pre-rasterization shaders, the fragment shader
// and the fragment output. Parts recur far more than whole pipelines (a fragment shader with many vertex shaders, the same targets and blending), so a miss usually compiles
// one stage, or none. The optimized whole pipeline is then made on a background thread (into the pipeline cache) and takes the linked one's place in the map; draws recorded
// before that keep the linked one, which stays alive with the process like every pipeline here.
// Found 2026-11-03 (stutter-agent cold2gpl / cold3gpl / gpl-2335 logs): Qualcomm's Adreno 840 driver (build 718a07726a) refused EVERY pre-rasterization library with
// VK_ERROR_UNKNOWN (-13), 0 made in any run: no pipeline was ever linked, each miss paid a vertex-input library, a refused library and then the whole pipeline on the frame
// path (cold3gpl 70 ms a pipeline against 59 without GPL). The first refusal now runs a probe (pre_probe): the same library made with one thing changed at a time, each
// result logged; a change that makes it is adopted for the run (g_pre_adapt), and with none, GPL turns itself off after DM_VK_GPL_GIVEUP refusals (default 3) with no
// pre-rasterization library made, so a miss costs the whole pipeline only
enum { L_VI, L_PRE, L_FS, L_FO, L_PREFS, NLIB };
typedef struct { uint8_t topo; uint32_t vin_static; uint8_t va[sizeof(((vka_gkey *)0)->va)], vb[sizeof(((vka_gkey *)0)->vb)]; } vikey;
// rp: with classic render passes (DM_VK_CLASSIC_RP) the shader parts are made against the pipeline's render pass (vka_rp_compat), which must be the same for every part
// of one link; the fragment output's key holds the formats and samples that pick it
typedef struct { VkShaderModule mod[4]; VkShaderStageFlagBits stage[4]; uint32_t pin[4]; uint8_t gl[4]; VkPipelineLayout layout; VkRenderPass rp; uint8_t depth_clamp, poly_mode, tess, vin_static; } prekey;
typedef struct { VkShaderModule mod; uint32_t pin, afunc; VkPipelineLayout layout; VkRenderPass rp; uint8_t samples, a2c, vin_static, samples_off; } fskey;
typedef struct { uint32_t cfmt[8], dfmt, sfmt; uint8_t ncolor, samples, a2c, logic_en, logic_op, vin_static, att[8][8], samples_off; } fokey;
typedef struct { prekey pre; fskey fs; } prefskey;
static kmap g_lib[NLIB] = {{.klen = sizeof(vikey)}, {.klen = sizeof(prekey)}, {.klen = sizeof(fskey)}, {.klen = sizeof(fokey)}, {.klen = sizeof(prefskey)}};
static uint64_t g_nlib[NLIB], g_nlinked, g_nopt; static double g_lib_ms, g_link_ms;
static const char *const g_lib_name[NLIB] = {"vertex input", "pre-rasterization", "fragment shader", "fragment output", "pre-rasterization + fragment shader"};
enum { A_NOCACHE = 1, A_RETAIN = 2, A_NORI = 4, A_COMBINED = 8 };
static unsigned g_pre_adapt; static int g_pre_probed, g_pre_refused; static _Atomic int g_gpl_off;
// With classic render passes (DM_VK_CLASSIC_RP) too: until 2026-11-11 they turned the libraries off, so every pipeline the cache lacked was made whole and optimized, and
// the asynchronous threads (DM_VK_PSO_ASYNC), meant to link, compiled whole pipelines instead (Turnip on the Adreno 840: 0.2-3.8 s each in Ocarina of Time's market,
// a backlog of 431 that drained for minutes). The libraries take the pipeline's render pass instead (gpl_link)
static int gpl_on(void) { return V.gpl && !atomic_load(&g_gpl_off); }
// A library's map value: the library, LIB_REFUSED (the driver refused it: the whole pipeline is made instead) or LIB_BUSY (a thread is making it). Several threads link
// (the replay thread, the DM_VK_PSO_ASYNC threads) and often miss the same part at once (one fragment shader under many vertex shaders): the first claims the key with
// LIB_BUSY and makes it, the others wait for it on g_lib_cv instead of compiling it again (each copy a slow compile, a second map entry and a leaked library). A thread
// holds at most one claim and gives it up before it asks for its next part, so the waits cannot form a cycle
#define LIB_REFUSED ((void *)(uintptr_t)1)
#define LIB_BUSY ((void *)(uintptr_t)2)
static unsigned g_gpl_linkers;   // protected by g_mu, includes users of already-built libraries
static pthread_cond_t g_lib_cv = PTHREAD_COND_INITIALIZER;
static __thread unsigned t_lib_misses;
static __thread int t_parts;   // building only the shader libraries from a profile pair
static __thread int t_peek;    // with t_parts, 1: only look whether the shader libraries are made; 2: one is not (parts_made)

static VkPipeline lib_make(int kind, const void *key, size_t klen, VkGraphicsPipelineCreateInfo *ci, VkGraphicsPipelineLibraryFlagsEXT part, int *refused, uint64_t vs, uint64_t fs) {
    uint64_t h = fnv(key, klen, 1469598103934665603ull);
    if (t_peek) {
        pthread_mutex_lock(&g_mu); void *v = km_get(&g_lib[kind], key, h); pthread_mutex_unlock(&g_mu);
        if (!v || v == LIB_BUSY || v == LIB_REFUSED) { t_peek = 2; return VK_NULL_HANDLE; }
        return (VkPipeline)v;
    }
    pthread_mutex_lock(&g_mu);
    ment *e;
    while ((e = km_entry(&g_lib[kind], key, h)) && e->val == LIB_BUSY) pthread_cond_wait(&g_lib_cv, &g_mu);
    void *hit = e ? e->val : NULL;
    if (e) {
        e->used = atomic_load_explicit(&g_pso_epoch, memory_order_relaxed);
        if (!hit) e->val = LIB_BUSY;
        else if (!t_parts && e->prepared) { e->prepared = 0; g_parts_used++; atomic_store(&g_rank_dirty, 1); }
    } else if (!km_put(&g_lib[kind], key, h, LIB_BUSY)) {
        pthread_mutex_unlock(&g_mu);
        VRED_ONCE("out of host memory while caching a graphics pipeline library");
        return VK_NULL_HANDLE;
    }
    pthread_mutex_unlock(&g_mu);
    if (hit) return hit == LIB_REFUSED ? VK_NULL_HANDLE : (VkPipeline)hit;
    t_lib_misses |= 1u << kind;
    int shp = kind == L_PRE || kind == L_PREFS;
    VkGraphicsPipelineLibraryCreateInfoEXT li = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT, .pNext = shp && (g_pre_adapt & A_NORI) ? NULL : ci->pNext, .flags = part};
    ci->pNext = &li; ci->flags |= VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | (g_pre_adapt & A_RETAIN ? VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT : 0)
                               | (V.vrs_att && !vka_classic_rp() ? VK_PIPELINE_CREATE_RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR : 0);   // DM_VK_VRS_DIST (as pstate_fill)
    uint64_t t0 = now_ns();
    int bs = build_begin(g_lib_name[kind], vs, fs);
    VkPipeline p = VK_NULL_HANDLE; VkResult r = vk.vkCreateGraphicsPipelines(V.dev, shp && (g_pre_adapt & A_NOCACHE) ? VK_NULL_HANDLE : g_pc, 1, ci, NULL, &p);
    build_end(bs);
    ci->pNext = li.pNext;
    double ms_ = (now_ns() - t0) / 1e6;
    pthread_mutex_lock(&g_mu);
    if (r) p = VK_NULL_HANDLE; else { g_nlib[kind]++; if (t_parts) atomic_fetch_add(&g_parts_built, 1); }
    g_lib_ms += ms_;
    e = km_entry(&g_lib[kind], key, h);   // (gone if an adaptation emptied the map while it was made)
    if (e) {
        e->val = p ? (void *)p : t_parts ? NULL : LIB_REFUSED;
        e->used = atomic_load_explicit(&g_pso_epoch, memory_order_relaxed);
        e->prepared = p && t_parts;
    }
    pthread_cond_broadcast(&g_lib_cv);
    pthread_mutex_unlock(&g_mu);
    if (r && t_parts) return VK_NULL_HANDLE;   // leave a real draw free to try its usual fallback
    if (r) { if (refused) *refused = r; static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("graphics pipeline library (%s): %d; the whole pipeline is made instead", g_lib_name[kind], r); }
    else if (ms_ > 50) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 100) VLOG("graphics pipeline library (%s) took %.0f ms", g_lib_name[kind], ms_); }
    return p;
}
// Each library names only the dynamic states of its own part (the Adreno 840's driver refused a pre-rasterization library given the whole list, VK_ERROR_UNKNOWN);
// the link takes them from the libraries
static int dyn_part(VkDynamicState d) {
    switch (d) {
    case VK_DYNAMIC_STATE_VERTEX_INPUT_EXT: case VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY: case VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE: return L_VI;
    case VK_DYNAMIC_STATE_VIEWPORT: case VK_DYNAMIC_STATE_SCISSOR: case VK_DYNAMIC_STATE_LINE_WIDTH: case VK_DYNAMIC_STATE_DEPTH_BIAS: case VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE:
    case VK_DYNAMIC_STATE_CULL_MODE: case VK_DYNAMIC_STATE_FRONT_FACE: case VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE: return L_PRE;
    case VK_DYNAMIC_STATE_BLEND_CONSTANTS: return L_FO;
    default: return L_FS;   // depth and stencil tests, depth bounds
    }
}
static void dyn_of(const pstate *P, int part, VkDynamicState *out, VkPipelineDynamicStateCreateInfo *dy) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < P->dy.dynamicStateCount; i++) {
        int d = dyn_part(P->dyn[i]), both = P->dyn[i] == VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR;   // (the shading rate is state of both the pre-rasterization and the fragment shader parts)
        if (d == part || (both && part == L_PRE) || (part == L_PREFS && (d == L_PRE || d == L_FS))) out[n++] = P->dyn[i];
    }
    *dy = (VkPipelineDynamicStateCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = n, .pDynamicStates = out};
}
// One try of the probe: the library made (and destroyed), its result
static VkResult try_lib(VkGraphicsPipelineCreateInfo ci, VkGraphicsPipelineLibraryFlagsEXT part, VkPipelineCache pc, VkPipelineCreateFlags extra) {
    VkGraphicsPipelineLibraryCreateInfoEXT li = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT, .pNext = ci.pNext, .flags = part};
    ci.pNext = &li; ci.flags |= VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | extra;
    int bs = build_begin("linked graphics pipeline", 0, 0);
    VkPipeline p = VK_NULL_HANDLE; VkResult r = vk.vkCreateGraphicsPipelines(V.dev, pc, 1, &ci, NULL, &p);
    build_end(bs);
    if (!r && p) vk.vkDestroyPipeline(V.dev, p, NULL);
    return r;
}
// The probe at the first refused pre-rasterization library (once a run): the same library with one thing changed at a time, then all the simplifications together. Logged as one
// line; returns the adaptation to use from now on (0 = none of the adoptable ones made it)
static unsigned pre_probe(const VkGraphicsPipelineCreateInfo *ci0, const pstate *P, const VkPipelineShaderStageCreateInfo *pre, uint32_t npre, const VkPipelineShaderStageCreateInfo *fs, VkResult first) {
    char line[900]; size_t o = 0; line[0] = 0;
#define NOTE(name, r) do { if (o < sizeof line) o += (size_t)snprintf(line + o, sizeof line - o, "%s%s %s", o ? ", " : "", name, (r) ? "refused" : "made"); \
                           if ((r) && o < sizeof line) o += (size_t)snprintf(line + o, sizeof line - o, " (%d)", (int)(r)); } while (0)
    VkPipelineCreateFlags RET = VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT;
    VkResult r_same = try_lib(*ci0, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, 0); NOTE("again as made", r_same);
    VkResult r_nc = try_lib(*ci0, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, VK_NULL_HANDLE, 0); NOTE("no pipeline cache", r_nc);
    VkResult r_ret = try_lib(*ci0, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, RET); NOTE("RETAIN_LINK_TIME_OPTIMIZATION_INFO", r_ret);
    VkGraphicsPipelineCreateInfo c = *ci0; c.pNext = NULL;
    VkResult r_nori = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, 0); NOTE("no VkPipelineRenderingCreateInfo", r_nori);
    VkViewport vp0 = {0, 0, 64, 64, 0, 1}; VkRect2D sc0 = {{0, 0}, {64, 64}};
    VkPipelineViewportStateCreateInfo vps = P->vp; vps.pViewports = &vp0; vps.pScissors = &sc0;
    c = *ci0; c.pViewportState = &vps; c.pDynamicState = NULL;
    VkResult r_nodyn = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, 0); NOTE("no dynamic state", r_nodyn);
    VkPipelineShaderStageCreateInfo st[4]; int pinned = 0;
    for (uint32_t i = 0; i < npre; i++) { st[i] = pre[i]; st[i].pSpecializationInfo = NULL; }
    c = *ci0; c.pStages = st;
    VkResult r_nospec = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, 0); NOTE("no specialization constants", r_nospec);
    for (uint32_t i = 0; i < npre; i++) { st[i] = pre[i]; if (st[i].pNext) pinned = 1; st[i].pNext = NULL; }
    if (pinned) { VkResult r = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, 0); NOTE("no subgroup size pins", r); }
    if (npre > 1) { c = *ci0; c.stageCount = 1; c.pStages = pre; c.pTessellationState = NULL; VkResult r = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, 0); NOTE("first stage only", r); }
    {   // The pipeline layout with independent sets (diagnostic: a pipeline of such a layout binds only with it, not adopted)
        VkDescriptorSetLayout sets[3] = {P->set0, vka_bindless_layout(), vka_pfb_layout()}; VkPipelineLayout il = VK_NULL_HANDLE;
        VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .flags = VK_PIPELINE_LAYOUT_CREATE_INDEPENDENT_SETS_BIT_EXT, .setLayoutCount = !sets[1] ? 1 : sets[2] ? 3 : 2, .pSetLayouts = sets};
        if (P->set0 && !vk.vkCreatePipelineLayout(V.dev, &pi, NULL, &il)) { c = *ci0; c.layout = il; VkResult r = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, g_pc, 0); NOTE("independent-sets layout", r); vk.vkDestroyPipelineLayout(V.dev, il, NULL); }
    }
    VkResult r_comb = VK_ERROR_UNKNOWN;
    {   // Pre-rasterization and the fragment shader in one library
        VkPipelineShaderStageCreateInfo both[5]; uint32_t nb = 0; for (uint32_t i = 0; i < npre; i++) both[nb++] = pre[i]; if (fs) both[nb++] = *fs;
        VkDynamicState dl[24]; VkPipelineDynamicStateCreateInfo dy; dyn_of(P, L_PREFS, dl, &dy);
        c = *ci0; c.stageCount = nb; c.pStages = both; c.pMultisampleState = &P->ms; c.pDepthStencilState = &P->ds; c.pDynamicState = &dy;
        r_comb = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT | VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT, g_pc, 0); NOTE("with the fragment shader", r_comb);
        c.pDynamicState = NULL; c.pViewportState = &vps;
        VkResult r = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT | VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT, g_pc, 0); NOTE("with the fragment shader, no dynamic state", r);
    }
    {   // Everything at once: no cache, no rendering info, no dynamic state, no specialization constants, no pins, the first stage only
        VkPipelineShaderStageCreateInfo s1 = pre[0]; s1.pSpecializationInfo = NULL; s1.pNext = NULL;
        c = *ci0; c.pNext = NULL; c.pViewportState = &vps; c.pDynamicState = NULL; c.stageCount = 1; c.pStages = &s1; c.pTessellationState = NULL;
        VkResult r = try_lib(c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, VK_NULL_HANDLE, RET); NOTE("all simplified", r);
    }
#undef NOTE
    unsigned a = !r_same ? 0 : !r_nc ? A_NOCACHE : !r_ret ? A_RETAIN : !r_nori ? A_NORI : !r_comb ? A_COMBINED : 0;
    VLOG("graphics pipeline library probe (pre-rasterization refused with %d; vertex %s, %u stage%s): %s; %s", first, npre ? stage_name(pre[0].stage) : "-", npre, npre == 1 ? "" : "s", line,
         !r_same ? "the second try made it (a transient refusal)" : a == A_NOCACHE ? "adopted: libraries without the pipeline cache" : a == A_RETAIN ? "adopted: RETAIN_LINK_TIME_OPTIMIZATION_INFO"
         : a == A_NORI ? "adopted: no VkPipelineRenderingCreateInfo" : a == A_COMBINED ? "adopted: one library for pre-rasterization and the fragment shader" : "nothing adoptable");
    return a;
}
// The parts of P, each made once; then the link. VK_NULL_HANDLE = a part failed (the caller makes the whole pipeline)
static VkPipeline gpl_link_parts(pstate *P, const vka_gkey *k) {
    const vka_shader *pre0 = P->mesh ? P->sh[7] : P->sh[0];
    uint64_t vs_key = pre0 ? pre0->key : 0;
    uint64_t fs_key = P->sh[1] ? P->sh[1]->key : 0;
    VkDynamicState dl[NLIB][24]; VkPipelineDynamicStateCreateInfo dy[NLIB];
    for (int i = 0; i < NLIB; i++) dyn_of(P, i, dl[i], &dy[i]);
    VkPipeline part[4]; uint32_t nparts = 0;
    if (!t_parts) {   vikey key; memset(&key, 0, sizeof key); key.topo = k->topo; key.vin_static = k->vin_static;
        if (k->vin_static) { memcpy(key.va, k->va, sizeof key.va); memcpy(key.vb, k->vb, sizeof key.vb); }
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pVertexInputState = &P->vi, .pInputAssemblyState = &P->ia, .pDynamicState = &dy[L_VI]};
        if (!(part[nparts++] = lib_make(L_VI, &key, sizeof key, &ci, VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT, NULL, 0, 0))) return VK_NULL_HANDLE; }
    VkPipelineShaderStageCreateInfo pre[4], *fs = NULL; uint32_t npre = 0;
    for (uint32_t i = 0; i < P->ns; i++) { if (P->ss[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT) fs = &P->ss[i]; else if (npre < 4) pre[npre++] = P->ss[i]; }
    VkPipelineRenderingCreateInfo ri0 = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};   // the shader parts take only the view mask (0); the formats are the output's
    prekey pk; memset(&pk, 0, sizeof pk);
    for (uint32_t i = 0; i < npre; i++) { pk.mod[i] = pre[i].module; pk.stage[i] = pre[i].stage; pk.gl[i] = pre[i].pSpecializationInfo != NULL;
                                          pk.pin[i] = pre[i].pNext ? ((const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *)pre[i].pNext)->requiredSubgroupSize : 0; }
    VkRenderPass rp = P->ci.renderPass;   // (VK_NULL_HANDLE with dynamic rendering; pstate_fill sets it for classic render passes)
    pk.layout = P->ci.layout; pk.rp = rp; pk.depth_clamp = (uint8_t)P->rs.depthClampEnable; pk.poly_mode = (uint8_t)P->rs.polygonMode; pk.tess = k->patch_cp; pk.vin_static = (uint8_t)k->vin_static;
    fskey fk; memset(&fk, 0, sizeof fk);
    if (fs) { fk.mod = fs->module; fk.afunc = fs->pSpecializationInfo ? P->afunc : 0; fk.pin = fs->pNext ? ((const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *)fs->pNext)->requiredSubgroupSize : 0; }
    fk.layout = P->ci.layout; fk.rp = rp; fk.samples = (uint8_t)P->ms.rasterizationSamples; fk.a2c = (uint8_t)P->ms.alphaToCoverageEnable; fk.vin_static = (uint8_t)k->vin_static; fk.samples_off = k->samples_off;
    if (g_pre_adapt & A_COMBINED) {
        prefskey key; memset(&key, 0, sizeof key); key.pre = pk; key.fs = fk;
        VkPipelineShaderStageCreateInfo both[5]; uint32_t nb = 0; for (uint32_t i = 0; i < npre; i++) both[nb++] = pre[i]; if (fs) both[nb++] = *fs;
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri0, .stageCount = nb, .pStages = both, .pTessellationState = P->tess ? &P->ts : NULL,
                                           .pViewportState = &P->vp, .pRasterizationState = &P->rs, .pMultisampleState = &P->ms, .pDepthStencilState = &P->ds, .pDynamicState = &dy[L_PREFS], .layout = P->ci.layout,
                                           .renderPass = rp};
        if (!(part[nparts++] = lib_make(L_PREFS, &key, sizeof key, &ci, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT | VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT, NULL, vs_key, fs_key))) return VK_NULL_HANDLE;
    } else {
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri0, .stageCount = npre, .pStages = pre, .pTessellationState = P->tess ? &P->ts : NULL,
                                           .pViewportState = &P->vp, .pRasterizationState = &P->rs, .pDynamicState = &dy[L_PRE], .layout = P->ci.layout, .renderPass = rp};
        int refused = 0;
        VkGraphicsPipelineCreateInfo ci_probe = ci;   // (lib_make chains its own structure onto ci and restores it)
        if (!(part[nparts++] = lib_make(L_PRE, &pk, sizeof pk, &ci, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT, &refused, vs_key, 0))) {
            if (refused && !__atomic_load_n(&g_nlib[L_PRE], __ATOMIC_RELAXED)) {
                int first = 0;
                pthread_mutex_lock(&g_mu); int nref = ++g_pre_refused; if (!g_pre_probed) { g_pre_probed = 1; first = 1; } pthread_mutex_unlock(&g_mu);
                // DM_VK_GPL_PROBE=1 (default 0 since 2026-11-03): the probe makes ~11-13 libraries synchronously on the replay thread, a 1-6 s hitch in the middle of a frame at
                // every run's first refusal; it is a one-off diagnostic run (android/STUTTER-TEST.md step 1), not something every run should pay for
                if (first && VKA_ENV("DM_VK_GPL_PROBE", 0)) {
                    unsigned a = pre_probe(&ci_probe, P, pre, npre, fs, (VkResult)refused);
                    if (a) { pthread_mutex_lock(&g_mu); g_pre_adapt = a; for (int i = L_PRE; i < NLIB; i += L_PREFS - L_PRE) { free(g_lib[i].e); g_lib[i].e = NULL; g_lib[i].cap = g_lib[i].n = 0; } pthread_mutex_unlock(&g_mu); }   // (the refused pre-rasterization entries: tried again with the adaptation)
                }
                int giveup = VKA_ENV("DM_VK_GPL_GIVEUP", 3);
                if (!g_pre_adapt && giveup > 0 && nref >= giveup && !atomic_exchange(&g_gpl_off, 1))
                    VLOG("graphics pipeline libraries: off for this run: %d pre-rasterization libraries refused and none made (the probe found nothing to adopt); a pipeline the cache lacks is made whole (DM_VK_GPL_GIVEUP=0 keeps trying)", nref);
            }
            return VK_NULL_HANDLE;
        }
        VkGraphicsPipelineCreateInfo cf = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri0, .stageCount = fs ? 1 : 0, .pStages = fs, .pMultisampleState = &P->ms,
                                           .pDepthStencilState = &P->ds, .pDynamicState = &dy[L_FS], .layout = P->ci.layout, .renderPass = rp};
        if (!(part[nparts++] = lib_make(L_FS, &fk, sizeof fk, &cf, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT, NULL, 0, fs_key))) return VK_NULL_HANDLE;
    }
    if (t_parts) return VK_NULL_HANDLE;   // no attachment state, link or pipeline record for a prediction
    {   fokey key; memset(&key, 0, sizeof key);
        memcpy(key.cfmt, k->cfmt, sizeof key.cfmt); key.dfmt = k->dfmt; key.sfmt = k->sfmt; key.ncolor = k->ncolor; key.samples = (uint8_t)P->ms.rasterizationSamples; key.a2c = k->a2c;
        key.logic_en = k->logic_en; key.logic_op = k->logic_op; key.vin_static = (uint8_t)k->vin_static; memcpy(key.att, k->att, sizeof key.att); key.samples_off = k->samples_off;
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &P->ri, .pMultisampleState = &P->ms, .pColorBlendState = &P->bs, .pDynamicState = &dy[L_FO],
                                           .renderPass = rp};   // (with a render pass the formats come from it; P->ri is then ignored)
        if (!(part[nparts++] = lib_make(L_FO, &key, sizeof key, &ci, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT, NULL, 0, 0))) return VK_NULL_HANDLE; }
    VkPipelineLibraryCreateInfoKHR libs = {VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR, .libraryCount = nparts, .pLibraries = part};
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &libs, .layout = P->ci.layout, .renderPass = rp, .flags = P->ci.flags & VK_PIPELINE_CREATE_RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR};   // no LINK_TIME_OPTIMIZATION: the fast link
    uint64_t t0 = now_ns();
    int bs = build_begin("graphics pipeline (no cache)", vs_key, fs_key);
    VkPipeline p = VK_NULL_HANDLE; VkResult r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &p);
    build_end(bs);
    pthread_mutex_lock(&g_mu); g_link_ms += (now_ns() - t0) / 1e6; if (!r) { g_nlinked++; __atomic_store_n(&g_nlinked_pub, g_nlinked, __ATOMIC_RELAXED); } pthread_mutex_unlock(&g_mu);
    if (r) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("graphics pipeline link: %d; the whole pipeline is made instead", r); return VK_NULL_HANDLE; }
    return p;
}

// 1 = both shader libraries of P are made: joining it compiles no shader
static int parts_made(pstate *P, const vka_gkey *k) {
    t_parts = 1; t_peek = 1; gpl_link_parts(P, k);
    int ok = t_peek == 1; t_parts = 0; t_peek = 0;
    return ok;
}
static VkPipeline gpl_link(pstate *P, const vka_gkey *k) {
    pthread_mutex_lock(&g_mu);
    g_gpl_linkers++;
    pthread_mutex_unlock(&g_mu);
    VkPipeline p = gpl_link_parts(P, k);
    pthread_mutex_lock(&g_mu);
    g_gpl_linkers--;
    pthread_mutex_unlock(&g_mu);
    return p;
}

// DM_VK_PREWARM_OVERLAP=1: every background compile on its own, ungated (the default on drivers other than Turnip before 2026-11-11); default 0: the gate below
static int pso_overlap(void) { return VKA_ENV("DM_VK_PREWARM_OVERLAP", 0) != 0; }
static int pso_heavy_ms(void) { return VKA_ENV("DM_VK_PREWARM_HEAVY_MS", 1000); }
static uint64_t pso_heavy_ns(void) { int ms = pso_heavy_ms(); return ms > 0 ? (uint64_t)ms * 1000000ull : 0; }

// Whether a pipeline thread holds its next compile: while a build anywhere in the process (frame path, asynchronous, prewarm) has run for heavy_ns or more, or while
// another build of the same pre-rasterization or compute shader (key) runs. check_heavy 1: also hold while another .heavy shader builds; 2 (prewarm compute under
// DM_VK_PREWARM_HEAVY_LANES, which governs heavy compute among the prewarm threads): only while a .heavy shader builds outside prewarm (frame path, asynchronous,
// optimizer), whose compiles the lanes do not count, so a known-long prewarm compile still never overlaps a known-long one there.
static int pw_heavy_hold(uint64_t key, uint64_t heavy_ns, int check_heavy) {
    uint64_t t = now_ns(); int mine = check_heavy && key && heavy_has(key);
    for (int i = 0; i < NBUILD; i++) {
        if (atomic_load(&g_build[i].tid) <= 0) continue;
        uint64_t vs = atomic_load(&g_build[i].vs);
        uint64_t fs = atomic_load(&g_build[i].fs);
        int other = mine && !(check_heavy == 2 && atomic_load(&g_build[i].pw));
        if (t - atomic_load(&g_build[i].t0) >= heavy_ns || (key && (vs == key || fs == key)) || (other && ((vs && heavy_has(vs)) || (fs && heavy_has(fs))))) return 1;
    }
    return 0;
}
// The background compiles' gate (vka_psogate.h): the asynchronous threads' compiles (draws wait for them) first, the optimizer's and prewarm's after them, as many at once
// as MemAvailable and the memory maps' headroom allow (DM_VK_PSO_SLOTS at most, default 4; 1 on Turnip, gate_cap), a shader known to compile long (.heavy) alone. It replaced one mutex
// (g_pw_one) that on Turnip ran every background compile one at a time in whatever order the threads reached it: with Ocarina of Time's market, 431 pipelines that
// draws waited for queued behind 751 prewarm keys, and after them still drained at one pipeline at a time with 1.7 GB of memory and half the maps budget free.
// The memory and maps it reads are refreshed at most every 500 ms, by the thread that finds them stale, outside the gate's lock (/proc/self/maps takes milliseconds)
static uint64_t mem_avail_mb(void);
int plat_maps_count(int *max);
static pthread_mutex_t g_gate_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_gate_cv = PTHREAD_COND_INITIALIZER;
static vkpg_state g_gate; static _Atomic int g_gate_slots = 1, g_gate_slots_logged, g_gate_maps = -1, g_gate_mx; static _Atomic uint64_t g_gate_spec_held; static _Atomic uint64_t g_gate_t, g_gate_frame_wait_ns, g_gate_spec_wait_ns;
// DM_VK_PSO_SLOTS's default: 1 on Turnip (driverID), 4 elsewhere (vka_psogate.h vkpg_cap_default)
// RAM saver Strong (DM_VK_RAM_SAVER=2) keeps it at 1 everywhere: each compile in the driver holds tens to hundreds of MiB while it runs
// Only raise the cap while replay waits. Turnip lost the device with
// concurrent background builds during play (docs/reference/rendering.md).
static _Atomic int g_prep;
static _Atomic uint64_t g_pressure_until, g_audio_until;
uint64_t dm_audio_starved(void) __attribute__((weak));
static int gate_cap(void) {
    int strong = VKA_ENV("DM_VK_RAM_SAVER", 0) >= 2;
    int play = VKA_ENV("DM_VK_PSO_SLOTS", strong ? 1 : vkpg_cap_default(V.driver_id == VK_DRIVER_ID_MESA_TURNIP));
    return vkpg_prepare_cap(play > 0 ? play : 1, atomic_load(&g_prep), strong, VKA_ENV("DM_VK_PREPARE_SLOTS", VKPG_CAP));
}
static int gate_slots(void) {
    uint64_t t = now_ns(), last = atomic_load(&g_gate_t);
    if ((!last || t - last >= 500000000ull) && atomic_compare_exchange_strong(&g_gate_t, &last, t)) {
        int mx = 0, maps = plat_maps_count(&mx);
        uint64_t av = mem_avail_mb();
        int cap = gate_cap(), n = vkpg_slots(av, maps, mx, cap), was = atomic_exchange(&g_gate_slots, n);
        atomic_store(&g_gate_maps, maps); atomic_store(&g_gate_mx, mx);
        if ((n != was || !last) && atomic_fetch_add(&g_gate_slots_logged, 1) < 32)
            VLOG("background pipeline compiles: %d at once (was %d): MemAvailable %llu MiB, memory maps %d of %d (DM_VK_PSO_SLOTS at most %d%s)", n, was, (unsigned long long)av, maps, mx,
                 cap, atomic_load(&g_prep) && VKA_ENV("DM_VK_RAM_SAVER", 0) < 2 ? ", DM_VK_PREPARE_SLOTS while the boot hold runs" : getenv("DM_VK_PSO_SLOTS") ? "" : VKA_ENV("DM_VK_RAM_SAVER", 0) >= 2 ? ", 1 by default with RAM saver Strong" : V.driver_id == VK_DRIVER_ID_MESA_TURNIP ? ", 1 on Turnip during play" : "");
    }
    return atomic_load(&g_gate_slots);
}
// Each prewarm thread samples outside the gate lock, including after a long
// wait. Lasting pressure ends the queue for all of them together, so no worker
// waits for an abandoned lane.
static _Atomic int g_pw_pressure;
static unsigned g_pw_reserve;
static int pw_memory_slots(int slots) {
    if (atomic_load(&g_pw_pressure)) return 0;
    if (!g_pw_reserve) return slots;
    static _Thread_local uint64_t sampled, available;
    uint64_t now = now_ns();
    if (!sampled || now - sampled >= 50000000ull) {
        available = mem_avail_mb();
        sampled = now;
    }
    return vkpg_prewarm_slots(available, g_pw_reserve, slots);
}
static void prep_end(const char *why);
static _Atomic uint64_t g_pw_low_t0, g_pw_memwait_ns;   // since when no prewarm compile has room (0 = one has), the time the threads waited for it
// Wait outside the gate, with the record kept, until a prewarm compile has room. Returns 0 once the queue has ended.
static int pw_memory_wait(void) {
    static _Atomic int logged;
    uint64_t start = 0;
    while (!pw_memory_slots(1) && !atomic_load(&g_pw_pressure)) {
        uint64_t now = now_ns(), low = 0;
        if (!start) start = now;
        if (atomic_compare_exchange_strong(&g_pw_low_t0, &low, now)) {
            low = now;
            if (atomic_fetch_add(&logged, 1) < 8) VLOG("prewarm: waiting for memory, %llu MiB available", (unsigned long long)mem_avail_mb());
        }
        int step = vkpg_low_step(now > low ? now - low : 0);
        if (step == VKPG_LOW_END) {
            if (!atomic_exchange(&g_pw_pressure, 1)) VLOG("prewarm: ended, no memory for a compile in %.0f s (%llu MiB available)", (now - low) / 1e9, (unsigned long long)mem_avail_mb());
            break;
        }
        if (step == VKPG_LOW_RELEASE && atomic_load(&g_prep)) prep_end("memory reserve");
        usleep(250000); pause_point();
        if (now_ns() - now > 1000000000ull) atomic_store(&g_pw_low_t0, 0);   // the app was in the background meanwhile: that time says nothing about the memory
    }
    if (start) atomic_fetch_add(&g_pw_memwait_ns, now_ns() - start);
    if (atomic_load(&g_pw_pressure)) return 0;
    atomic_store(&g_pw_low_t0, 0);
    return 1;
}

// frame: a compile a draw waits for (an asynchronous thread's); heavy: its shader is in the .heavy list. Returns a gate_leave token, -1 for overlap or -2 for a
// prewarm compile without memory (pw_memory_wait) or, with try_only, without a slot
static int gate_enter_mode(int frame, int heavy, int try_only) {
    if (pso_overlap()) return t_pw && !frame && !pw_memory_slots(1) ? -2 : -1;
    uint64_t t0 = now_ns(); int waited = 0, stopped = 0;
    for (;;) {
        int slots = gate_slots();   // (outside the lock: a refresh reads /proc/self/maps)
        if (t_pw && !frame) { slots = pw_memory_slots(slots); stopped = slots == 0; }
        pthread_mutex_lock(&g_gate_mu);
        if (stopped) break;
        // A sample taken before Skip can still contain the higher startup cap.
        int cap = gate_cap();
        if (slots > cap) slots = cap;
        slots = vkpg_pressure_slots(slots, frame, atomic_load(&g_prep), now_ns(), atomic_load(&g_pressure_until));
        vkpg_state o = g_gate;   // the others: this thread's own wait left out
        if (waited) { if (frame) { if (heavy) o.frame_heavy_wait--; else o.frame_wait--; } else { if (heavy) o.spec_heavy_wait--; else o.spec_wait--; } }
        // a speculative compile waits while the maps are over vkpg_spec_ok's share (the count is the slots' own, read every 0.5 s); the frame's never does
        int held = !frame && !vkpg_spec_ok(atomic_load(&g_gate_maps), atomic_load(&g_gate_mx), VKA_ENV("DM_VK_SPEC_MAPS_PCT", VKPG_SPEC_PCT));
        // Driver mappings can persist until gameplay retires resources.
        // With no compiler left to free them, waiting here would stall boot.
        if (held && !g_gate.busy && atomic_load(&g_prep)) {
            pthread_mutex_unlock(&g_gate_mu);
            prep_end("memory map limit");
            continue;
        }
        if (try_only && (held || !vkpg_may_enter(&o, slots, frame, heavy))) {
            pthread_mutex_unlock(&g_gate_mu);
            return -2;
        }
        if (held && !atomic_exchange(&g_gate_spec_held, 1))
            VLOG("speculative pipeline compiles (prewarm, optimizer) wait: memory maps %d of %d (from %d %% of vm.max_map_count; the driver's compiles leave maps behind), the frame's compiles go on",
                 atomic_load(&g_gate_maps), atomic_load(&g_gate_mx), VKA_ENV("DM_VK_SPEC_MAPS_PCT", VKPG_SPEC_PCT));
        if (!held && vkpg_may_enter(&o, slots, frame, heavy)) break;   // (with the lock held)
        if (!waited) { waited = 1; if (frame) { if (heavy) g_gate.frame_heavy_wait++; else g_gate.frame_wait++; } else { if (heavy) g_gate.spec_heavy_wait++; else g_gate.spec_wait++; } }
        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 250000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(&g_gate_cv, &g_gate_mu, &ts);   // (timed: memory freed elsewhere raises the slots without a gate_leave)
        pthread_mutex_unlock(&g_gate_mu);
        pause_point();
    }
    if (waited) { if (frame) { if (heavy) g_gate.frame_heavy_wait--; else g_gate.frame_wait--; } else { if (heavy) g_gate.spec_heavy_wait--; else g_gate.spec_wait--; } }
    if (stopped) {
        pthread_cond_broadcast(&g_gate_cv);
        pthread_mutex_unlock(&g_gate_mu);
        return -2;
    }
    g_gate.busy++; if (heavy) g_gate.heavy_busy++;
    pthread_mutex_unlock(&g_gate_mu);
    if (waited) atomic_fetch_add(frame ? &g_gate_frame_wait_ns : &g_gate_spec_wait_ns, now_ns() - t0);
    return heavy ? 1 : 0;
}
static int gate_enter(int frame, int heavy) { return gate_enter_mode(frame, heavy, 0); }
static void gate_leave(int tok) {
    if (tok < 0) return;
    pthread_mutex_lock(&g_gate_mu);
    g_gate.busy--; if (tok) g_gate.heavy_busy--;
    pthread_cond_broadcast(&g_gate_cv);
    pthread_mutex_unlock(&g_gate_mu);
}
// A job's shaders against the .heavy list: its pre-rasterization (or compute) shader or its fragment shader
static int gate_heavy(const vka_shader *pre, const vka_shader *fs) { return (pre && heavy_has(pre->key)) || (fs && heavy_has(fs->key)); }
// The hold of pw_heavy_hold inside the gate: another build of the same shader (the driver would compile it twice), or a known long one outside the gate (the frame
// path's own compute and mesh pipelines). Its age clause (any build past DM_VK_PREWARM_HEAVY_MS) is the ungated threads' only: in the gate the slots already follow
// memory and the maps, and the age clause made every slot wait for any 1 s compile (most of the market's whole pipelines on Turnip took 1-3 s). The time held, ns
static uint64_t gate_hold(int tok, uint64_t key, int check_heavy) {
    uint64_t h = pso_heavy_ns(), t0 = 0;
    if (!h) return 0;
    if (tok >= 0 || !check_heavy) h = UINT64_MAX;
    while (pw_heavy_hold(key, h, check_heavy)) { if (!t0) t0 = now_ns(); usleep(50000); pause_point(); }
    return t0 ? now_ns() - t0 : 0;
}

// The background thread that makes the optimized pipelines, one after another, oldest first; each takes its linked pipeline's place in its map entry
typedef struct opt_job { struct opt_job *next; gval *g; vka_shader *sh[VKA_NSTAGE]; vka_layout lay; vka_gkey k; } opt_job;
static opt_job *g_opt_head, **g_opt_tail = &g_opt_head; static pthread_mutex_t g_opt_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_opt_cv = PTHREAD_COND_INITIALIZER;
static uint64_t g_opt_waiting;
static void destroy_linked_pipeline(void *arg) {
    vk.vkDestroyPipeline(V.dev, (VkPipeline)(uintptr_t)arg, NULL);
}
// Even on a one-slot driver the optimizer can yield to replay and exact
// prewarm. The linked handle remains usable. Wait outside the admission queue
// so a heavy optimizer job cannot block other jobs while it yields.
static void yield_pressure(uint64_t until) {
    if (!until || atomic_load(&g_prep)) return;
    uint64_t now = now_ns();
    if (now >= until) return;
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    uint64_t end = deadline.tv_nsec + (until - now);
    deadline.tv_sec += end / 1000000000;
    deadline.tv_nsec = end % 1000000000;
    pthread_mutex_lock(&g_gate_mu);
    // Keep the original deadline even if new stalls extend the pressure period.
    while (now_ns() < until && !atomic_load(&g_prep))
        if (pthread_cond_timedwait(&g_gate_cv, &g_gate_mu, &deadline)) break;
    pthread_mutex_unlock(&g_gate_mu);
}
static void *opt_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-psopt"); vka_fp_host("vk-psopt");
    // Under the game's threads, as the prewarm and asynchronous threads: nothing waits for an optimized pipeline (its linked one draws meanwhile). Before 2026-11-10 it kept
    // the priority of the thread that queued its first job: nice 10 when that was an asynchronous thread, but the replay thread's -8 without DM_VK_PSO_ASYNC (the default),
    // so every optimized compile (60-130 ms each on Turnip) competed with the recording and the game's threads for a core
    setpriority(PRIO_PROCESS, 0, 10);
    for (;;) {
        pause_point();
        pthread_mutex_lock(&g_opt_mu);
        while (!g_opt_head) pthread_cond_wait(&g_opt_cv, &g_opt_mu);
        opt_job *j = g_opt_head; g_opt_head = j->next; if (!g_opt_head) g_opt_tail = &g_opt_head;
        pthread_mutex_unlock(&g_opt_mu);
        const vka_shader *pre = j->sh[7] ? j->sh[7] : j->sh[0];
        uint64_t key = pre ? pre->key : (j->sh[1] ? j->sh[1]->key : 0);
        int left = unf_has(key);   // its compile did not finish in an earlier run (unf_load): the linked pipeline stays
        if (!left) yield_pressure(atomic_load(&g_pressure_until));
        int tok = left ? -1 : gate_enter(0, gate_heavy(pre, j->sh[1]));   // speculative: its linked pipeline draws meanwhile
        if (!left) gate_hold(tok, key, 1);
        pstate *P = left ? NULL : malloc(sizeof *P);
        if (P) spec_begin(key);
        VkPipeline p = P && pstate_fill(P, j->sh, &j->lay, &j->k) ? full_pipeline(P, j->sh, " in the background") : VK_NULL_HANDLE;
        if (P) spec_end(key);
        if (!left) gate_leave(tok);
        pthread_mutex_lock(&g_mu);
        VkPipeline old = VK_NULL_HANDLE;
        if (p) {
            old = __atomic_exchange_n(&j->g->p, p, __ATOMIC_ACQ_REL);
            __atomic_store_n(&j->g->linked, 0, __ATOMIC_RELEASE); g_nopt++;
        }
        j->g->optimizing = 0;
        g_opt_waiting--;
        pthread_mutex_unlock(&g_mu);
        // A recorder that had read the old handle already reserved its submission fence.
        if (old) vka_after(vka_fence_last(), destroy_linked_pipeline, (void *)(uintptr_t)old);
        free(P); free(j);
    }
    return NULL;
}
static int g_opt_started;
static void opt_start(void) {
    pthread_t th;
    g_opt_started = !vka_compiler_thread(&th, opt_main, NULL);
    if (g_opt_started) pthread_detach(th);
    else VRED("pipeline optimizer thread not started: linked pipelines stay");
}
static void opt_queue(gval *g, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, opt_start);
    opt_job *j = g_opt_started ? malloc(sizeof *j) : NULL;
    if (!j) {
        pthread_mutex_lock(&g_mu);
        g->optimizing = 0;
        pthread_mutex_unlock(&g_mu);
        return;
    }
    j->next = NULL; j->g = g; memcpy(j->sh, sh, sizeof j->sh); j->lay = *lay; j->k = *k;
    pthread_mutex_lock(&g_mu); g_opt_waiting++; pthread_mutex_unlock(&g_mu);
    pthread_mutex_lock(&g_opt_mu); *g_opt_tail = j; g_opt_tail = &j->next; pthread_cond_signal(&g_opt_cv); pthread_mutex_unlock(&g_opt_mu);
}
void vka_gpl_line(char *out, size_t n) {
    pthread_mutex_lock(&g_mu);
    if (n) snprintf(out, n, "libraries %llu vertex input / %llu pre-rasterization / %llu fragment shader / %llu fragment output / %llu combined, %.0f ms; %llu linked (%.1f ms), %llu optimized in the background, %llu waiting; "
                    "cache-only tries %llu hit / %llu missed (%.0f ms in the misses), prepared shader parts used %u/%u%s",
                    (unsigned long long)g_nlib[L_VI], (unsigned long long)g_nlib[L_PRE], (unsigned long long)g_nlib[L_FS], (unsigned long long)g_nlib[L_FO], (unsigned long long)g_nlib[L_PREFS], g_lib_ms,
                    (unsigned long long)g_nlinked, g_link_ms, (unsigned long long)g_nopt, (unsigned long long)g_opt_waiting, (unsigned long long)g_probe_hit, (unsigned long long)g_probe_miss,
                    g_probe_miss_ns / 1e6, g_parts_used, atomic_load(&g_parts_built), atomic_load(&g_gpl_off) ? "; OFF for this run (pre-rasterization refused)" : "");
    pthread_mutex_unlock(&g_mu);
}

// ---------- The prewarm list (2026-11-03) ----------
// The pipeline keys a run made on its frame path, kept beside the pipeline cache, one list per driver (vk_pipelines-<driver>.keys, vka_fpenv.h vka_pwlist_name) and made again by DM_VK_PREWARM background threads (default 2, nice 10)
// as soon as the next run makes its first pipeline: by the time the game reaches a scene, the pipelines it needs are in the map, and the frame path neither compiles nor
// even reads the cache for them. With the driver's pipeline cache warm each costs 1-4 ms on a background core; with it cold (a new driver) each is a compile, still off the
// frame path. A key names shaders by their library key and the state bytes (vka_gkey), not driver code, so one list serves every driver and survives a shader library
// change (a shader that is no longer in the library drops its records). Records whose shaders are missing are dropped at the next save; the list keeps at most
// DM_VK_PREWARM_KEEP records (default 16384), and a run makes at most DM_VK_PREWARM_MAX of them (default 8192): about 1 KB of host memory each, plus the driver's pipeline
// inst[0] / inst[1]: an instanced run's pipeline (vka_draw.c): its vertex / pixel shader is the variant of key[0] / key[1] for the uniform block in slot inst - 1 of the shader's
// own binding range (binding stage * DMSH_VK_STAGE_BINDINGS + slot; 0: the shader itself).
// Older lists have zeros there; an older build reading a newer list makes the plain pipeline of such a record, which is harmless
// The records' format, their check and the layout fingerprint: vka_pwlist.h
static pthread_mutex_t g_pw_mu = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *g_pw_buf; static size_t g_pw_len, g_pw_cap; static uint32_t g_pw_n; static int g_pw_dirty;   // every record (loaded, then new), under g_pw_mu
static uint64_t *g_pw_set; static size_t g_pw_setcap, g_pw_setn;   // their hashes
static uint8_t *g_pw_load; static size_t g_pw_load_len; static uint32_t g_pw_load_n;   // the loaded records, read by the prewarm threads (not changed after pw_load)
static _Atomic uint32_t g_pw_next, g_pw_next_mesh, g_pw_tix, g_pw_done, g_pw_made, g_pw_had, g_pw_bad, g_pw_deferred; static int g_pw_threads; static uint64_t g_pw_t0; static uint32_t g_pw_seed_n;
static size_t pw_size(const pwrec *r) { return vka_pw_size(r); }
static int pw_set_add(uint64_t h) {   // 1 = new
    if (!h) h = 1;
    if (2 * (g_pw_setn + 1) > g_pw_setcap) {
        size_t nc = g_pw_setcap ? 2 * g_pw_setcap : 1024; uint64_t *n = calloc(nc, sizeof *n); if (!n) return 0;
        for (size_t i = 0; i < g_pw_setcap; i++) if (g_pw_set[i]) { size_t j = g_pw_set[i] & (nc - 1); while (n[j]) j = (j + 1) & (nc - 1); n[j] = g_pw_set[i]; }
        free(g_pw_set); g_pw_set = n; g_pw_setcap = nc;
    }
    size_t j = h & (g_pw_setcap - 1);
    for (; g_pw_set[j]; j = (j + 1) & (g_pw_setcap - 1)) if (g_pw_set[j] == h) return 0;
    g_pw_set[j] = h; g_pw_setn++; return 1;
}
// Every record is kept in memory for the run (the loaded ones first, then the new ones); DM_VK_PREWARM_KEEP applies when the list is written (pw_save keeps the newest).
// The cap was checked here against the count including the loaded records, so a list that had reached it took no new key ever again: it froze
static int pw_append(const pwrec *r, const void *kb, uint64_t hash) {   // caller holds g_pw_mu
    size_t sz = pw_size(r);
    if (g_pw_len + sz > g_pw_cap) { size_t nc = g_pw_cap ? 2 * g_pw_cap : 65536; while (nc < g_pw_len + sz) nc *= 2; uint8_t *n = realloc(g_pw_buf, nc); if (!n) return 0; g_pw_buf = n; g_pw_cap = nc; }
    // Publish the hash and count only once the record has storage.
    if (!pw_set_add(hash)) return 0;
    memcpy(g_pw_buf + g_pw_len, r, sizeof *r); memset(g_pw_buf + g_pw_len + sizeof *r, 0, sz - sizeof *r); memcpy(g_pw_buf + g_pw_len + sizeof *r, kb, r->klen);
    g_pw_len += sz; g_pw_n++; return 1;
}
// A graphics pipeline's stages as a record's five slots (vka_pwlist.h): a vertex pipeline's are its first five, a mesh pipeline's mesh, fragment and task
static void pw_slots(vka_shader *const sh[VKA_NSTAGE], vka_shader *s5[5], int *kind) {
    if (sh[7]) { *kind = VKA_PW_MESH; s5[0] = sh[7]; s5[1] = sh[1]; s5[2] = sh[6]; s5[3] = s5[4] = NULL; }
    else { *kind = VKA_PW_GFX; for (int i = 0; i < 5; i++) s5[i] = sh[i]; }
}
// A pipeline the frame path made: into the list unless it is there. sh: the record's five slots (vertex: sh[0..4]; mesh: mesh, fragment, task; compute: the shader)
static int pw_identity(int kind, vka_shader *const sh[5], uint32_t klen, pwrec *out) {
    pwrec r; memset(&r, 0, sizeof r); r.kind = (uint8_t)kind; r.klen = klen;
    for (int i = 0; i < 5; i++) {   // an instanced variant: its base key and its binding, so the next run makes it ahead too (its pipeline was a frame-path hitch every run)
        if (!vka_shader_is_variant(sh[i])) { r.key[i] = sh[i] ? sh[i]->key : 0; continue; }
        uint32_t lo = sh[i]->e->stage * DMSH_VK_STAGE_BINDINGS, b = sh[i]->inst_bind - 1;
        if (kind != VKA_PW_GFX || i > 1 || !sh[i]->inst_bind || b < lo || b - lo >= DMSH_VK_STAGE_BINDINGS) return 0;
        r.key[i] = sh[i]->e->key; r.inst[i] = (uint8_t)(b - lo + 1);
    }
    *out = r;
    return 1;
}
static void pw_note(int kind, vka_shader *const sh[5], const void *kb, uint32_t klen) {
    pwrec r;
    if (!g_pw_path[0] || !pw_identity(kind, sh, klen, &r)) return;
    uint64_t h = vka_pw_hash(&r, kb);
    pthread_mutex_lock(&g_pw_mu);
    if (pw_append(&r, kb, h)) g_pw_dirty = 1;
    pthread_mutex_unlock(&g_pw_mu);
}
// A compute pipeline the frame path made: its record, with the retype masks as key bytes when its images are retyped (vka_pwlist.h VKA_PW_CS_MASKS), so the next run's
// prewarm makes the module its dispatches use, not the base one they do not
static void pw_note_cs(vka_shader *cs, uint64_t umask, uint64_t smask) {
    vka_shader *s5[5] = {cs, NULL, NULL, NULL, NULL}; uint64_t m[2] = {umask, smask};
    if (umask | smask) pw_note(VKA_PW_CS, s5, m, VKA_PW_CS_MASKS); else pw_note(VKA_PW_CS, s5, "", 0);
}
// The records of one list into the run's (caller holds g_pw_mu), those already there skipped: the count taken, *skipped those with impossible values. -1 = not read (*why)
static int pw_take(const uint8_t *d, size_t len, uint32_t *skipped, const char **why) {
    size_t o; uint32_t want, n = 0, took = 0; int e = vka_pw_header(d, len, &o, &want);
    if (e) { *why = e == VKA_PW_LAYOUT ? "another key layout (an older or newer host)" : e == VKA_PW_FORMAT ? "another format" : e == VKA_PW_DAMAGED ? "damaged (its contents do not match its checksum)" : "too short"; return -1; }
    pwrec r; const uint8_t *kb; int ok;
    while (n < want && vka_pw_next(d, len, &o, &r, &kb, &ok)) {
        n++;
        if (!ok) { (*skipped)++; continue; }
        r.bad = 0;
        took += pw_append(&r, kb, vka_pw_hash(&r, kb));
    }
    return (int)took;
}
// The game's lists beside own (in its folder, DM_TEMP): every vk_pipelines*.keys there but own, one per driver met. A game draws the same on every driver, so a driver
// takes the others' keys too and a scene played on another driver is made ahead instead of first met on the frame path (Ocarina's Zora's River on a driver new to it:
// 62 pipelines first met, 50 of them known on another driver; Asterwake 44db8023). The compiled pipelines stay the driver's own. The next path into out, 0 at the end
static int game_list_next(DIR **dd, const char *own, char *out, size_t n) {
    const char *slash = strrchr(own, '/'), *t = getenv("DM_TEMP");
    if (!slash || !g_pw_dir[0] || !t || !*t) return 0;   // only the default names in DM_TEMP, the game's own folder
    int dl = (int)(slash - own);
    if (!*dd) { char dir[1100]; snprintf(dir, sizeof dir, "%.*s", dl, own); if (!(*dd = opendir(dir))) return 0; }
    for (struct dirent *de; (de = readdir(*dd)); ) {
        size_t l = strlen(de->d_name);
        if (strncmp(de->d_name, "vk_pipelines", 12) || l < 5 || strcmp(de->d_name + l - 5, ".keys")) continue;
        if (snprintf(out, n, "%.*s/%s", dl, own, de->d_name) >= (int)n || !strcmp(out, own)) continue;
        return 1;
    }
    closedir(*dd); *dd = NULL;
    return 0;
}
// Keep speculative records out of the persistent history until the game requests them.
static size_t g_pw_history_len, g_pw_import_start;
static unsigned g_repeat_keys, g_repeat_own;   // published before the single repeat-start worker
static int g_repeat_cache;
static int pw_in_history(const pwrec *r, const void *kb) {   // under g_pw_mu
    if (!g_pw_setcap) return 0;
    uint64_t h = vka_pw_hash(r, kb);
    if (!h) h = 1;
    size_t j = h & (g_pw_setcap - 1);
    while (g_pw_set[j] && g_pw_set[j] != h) j = (j + 1) & (g_pw_setcap - 1);
    return g_pw_set[j] != 0;
}

static void pw_compute_imports(void) {
    // The generator orders Android first-launch keys before the rest of the manifest.
    size_t count = dm_vk_prewarm_compute_count;
    if (!count || !VKA_ENV("DM_VK_PREWARM_COMPUTE_SEED", 1)) return;
    if (dm_vk_compute_builds[0]) {
        size_t i = 0;
        while (dm_vk_compute_builds[i] && strcmp(dm_main_build(), dm_vk_compute_builds[i])) i++;
        if (!dm_vk_compute_builds[i]) { VLOG("prewarm compute seed: main build does not match"); return; }
    }
    uint32_t max = (uint32_t)VKA_ENV("DM_VK_PREWARM_MAX", 8192);
    if (g_pw_load_n >= max) return;
    uint8_t *queue = realloc(g_pw_load, g_pw_load_len + count * sizeof(pwrec));
    if (!queue) return;
    g_pw_load = queue;
    uint32_t added = 0, first = 0, missing = 0;
    for (size_t i = 0; i < count && g_pw_load_n < max; i++) {
        uint64_t key = dm_vk_prewarm_compute[i];
        pwrec r = {.kind = VKA_PW_CS, .key = {key}};
        if (pw_in_history(&r, "")) continue;
        if (!vka_shader_lib_has(key)) { missing++; continue; }
        memcpy(queue + g_pw_load_len, &r, sizeof r);
        g_pw_load_len += sizeof r;
        g_pw_load_n++;
        added++;
        if (i < dm_vk_compute_first) first++;
    }
    g_pw_seed_n += added;
    VLOG("prewarm compute seed: %u added (%u first-launch), %u absent from the Vulkan shader library", added, first, missing);
}

#ifdef DM_VK_BUILD_RECIPES
static void pw_build_recipes(void) {
    if (!dm_vk_recipes_len) return;
    for (size_t i = 0; i < dm_vk_recipe_module_count; i++) {
        int j = 0;
        while (j < g_nmod && strcmp(g_mod[j].name, dm_vk_recipe_modules[i].name)) j++;
        if (j == g_nmod || strcmp(g_mod[j].build_id, dm_vk_recipe_modules[i].id)) {
            VLOG("prewarm recipes: %s build does not match", dm_vk_recipe_modules[i].name);
            return;
        }
    }
    size_t off;
    uint32_t count;
    if (vka_pw_header(dm_vk_recipes, dm_vk_recipes_len, &off, &count)) {
        VRED("prewarm recipes: incompatible Vulkan pipeline layout");
        return;
    }
    uint8_t *queue = realloc(g_pw_load, g_pw_load_len + dm_vk_recipes_len);
    if (!queue) return;
    g_pw_load = queue;
    uint32_t added = 0, incompatible = 0;
    for (uint32_t i = 0; i < count; i++) {
        pwrec r;
        const uint8_t *kb;
        int ok;
        size_t start = off;
        if (!vka_pw_next(dm_vk_recipes, dm_vk_recipes_len, &off, &r, &kb, &ok)) break;
        if (!ok) continue;
        if (r.kind == VKA_PW_GFX) {
            if (kb[offsetof(vka_gkey, vin_static)] != !V.vin_dyn) continue;
            if (r.key[2] && !V.geom) continue;
        }
        if (pw_in_history(&r, kb)) continue;
        static const int stages[] = {DMSH_VK_STAGE_VS, DMSH_VK_STAGE_FS, DMSH_VK_STAGE_GS, DMSH_VK_STAGE_TCS, DMSH_VK_STAGE_TES};
        int stage = 0;
        for (; stage < 5; stage++) {
            int expected = r.kind == VKA_PW_CS ? DMSH_VK_STAGE_CS : stages[stage];
            if (r.key[stage] && vka_shader_lib_stage(r.key[stage]) != expected) break;
        }
        if (stage < 5) { incompatible++; continue; }
        memcpy(g_pw_load + g_pw_load_len, dm_vk_recipes + start, off - start);
        g_pw_load_len += off - start;
        added++;
    }
    g_pw_seed_n += added;
    g_pw_load_n += added;
    if (incompatible) VLOG("prewarm recipes: %u skipped for missing shaders or changed stages", incompatible);
    VLOG("prewarm recipes: %u of %u added for this build", added, count);
}
#endif

// The run's list: this device's own (<cache>.keys, the keys of its earlier runs, in the order they were first made), then the profile's seed list for those it lacks
// (vka_pwlist.h; DM_VK_PREWARM_SEED=0 leaves it out). On a first start the seed is the whole list: the prewarm threads make the pipelines the game's first scenes need
// while the game plays its logos and menus, where before every one was made on the frame path at the first 3D frame (Ocarina of Time: 128 pipelines, 79 s)
static void pw_load(int matching_cache) {
    if (!g_pw_path[0]) return;
    uint32_t skipped = 0; const char *why = NULL; int own = -1, seed = -1;
    FILE *f = fopen(g_pw_path, "rb");
    int own_file = f != NULL;
    // A driver swap used to leave the boot hold empty on games without a bundled seed.
    // pw_run_record checks shader availability, mesh mode and vertex input against the current device.
    if (!f && errno == ENOENT && g_pw_dir[0]) {
        char source[sizeof g_pw_path];
        if (!vka_pwlist_recent(source, sizeof source, g_pw_dir, g_pw_path))
            snprintf(source, sizeof source, "%s/" VKA_PWLIST_SHARED, g_pw_dir);
        if ((f = fopen(source, "rb"))) {
            VLOG("prewarm list %s: starting from %s", g_pw_path, source);
            g_pw_dirty = 1;
        }
    }
    uint8_t *d = NULL; long sz = 0;
    if (f) { fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET); d = sz > 0 ? malloc((size_t)sz) : NULL; if (d && fread(d, 1, (size_t)sz, f) != (size_t)sz) { free(d); d = NULL; } fclose(f); }
    pthread_mutex_lock(&g_pw_mu);
    if (!f) VLOG("prewarm list %s: none yet (written as this run makes pipelines)", g_pw_path);
    else if ((own = d ? pw_take(d, (size_t)sz, &skipped, &why) : -1) < 0) { VLOG("prewarm list %s: %s, not used (rewritten as this run makes pipelines)", g_pw_path, d ? why : "unreadable"); g_pw_dirty = 1; }
    if (skipped) { VLOG("prewarm list %s: %u records with impossible values skipped (dropped at the next save)", g_pw_path, skipped); g_pw_dirty = 1; }
    free(d);
    int others = 0;   // the game's lists of its other drivers (game_list_next; DM_VK_PREWARM_OTHERS=0 leaves them out)
    if (VKA_ENV("DM_VK_PREWARM_OTHERS", 1)) {
        DIR *dd = NULL; char p[1200];
        while (game_list_next(&dd, g_pw_path, p, sizeof p)) {
            FILE *of = fopen(p, "rb"); if (!of) continue;
            fseek(of, 0, SEEK_END); long on = ftell(of); fseek(of, 0, SEEK_SET);
            uint8_t *od = on > 0 ? malloc((size_t)on) : NULL;
            if (od && fread(od, 1, (size_t)on, of) == (size_t)on) { uint32_t sk = 0; const char *ow = NULL; int tk = pw_take(od, (size_t)on, &sk, &ow); if (tk > 0) others += tk; }
            free(od); fclose(of);
        }
        if (others) g_pw_dirty = 1;
    }
    if (dm_vk_prewarm_seed_len && VKA_ENV("DM_VK_PREWARM_SEED", 1)) {
        uint32_t sk = 0; const char *sw = NULL;
        seed = pw_take(dm_vk_prewarm_seed, dm_vk_prewarm_seed_len, &sk, &sw);
        if (seed < 0) VRED("prewarm seed of the profile (vk_prewarm.bin, %u bytes): %s, not used: dm/tools/vk_prewarm.py makes it again from a run of this host", (unsigned)dm_vk_prewarm_seed_len, sw);
        else { g_pw_seed_n = (uint32_t)seed; if (seed) g_pw_dirty = 1; }   // (kept in this device's list from now on: the next save writes them)
    }
    g_pw_load = malloc(g_pw_len ? g_pw_len : 1);
    if (g_pw_load) {
        if (g_pw_len) memcpy(g_pw_load, g_pw_buf, g_pw_len);
        g_pw_history_len = g_pw_load_len = g_pw_len;
        g_pw_load_n = g_pw_n;
        if (VKA_ENV("DM_VK_PREWARM_SEED", 1) && VKA_ENV("DM_VK_PREWARM", V.qcom_old ? 0 : 4) > 0) {
#ifdef DM_VK_BUILD_RECIPES
            pw_build_recipes();
#endif
            g_pw_import_start = g_pw_load_len;
            pw_compute_imports();
        }
    }
    pthread_mutex_unlock(&g_pw_mu);
    // A driver swap can borrow another driver's history. Only this driver's own
    // records and an accepted cache for this library qualify as a repeat start.
    char workers[64];
    if (V.qcom_old && own_file && own > 0 && !vka_env_str("DM_VK_PREWARM", workers, sizeof workers)) {
        g_repeat_own = own;
        g_repeat_keys = vkpg_repeat_keys(matching_cache, own, mem_avail_mb());
        unsigned max = (unsigned)VKA_ENV("DM_VK_PREWARM_MAX", 8192);
        if (max < g_repeat_keys) g_repeat_keys = max;
    }
    g_repeat_cache = matching_cache && own_file && own > 0;
    VLOG("prewarm list %s: %u pipeline keys (%d of earlier runs on this device, %d from the game's lists of other drivers, %u more from the profile's seed lists%s)", g_pw_path, g_pw_load_n, own > 0 ? own : 0, others, g_pw_seed_n,
         !(g_pw_seed_n || dm_vk_prewarm_seed_len || dm_vk_prewarm_compute_count || dm_vk_graphics_count) ? ": the profile has none" : !g_pw_seed_n && seed < 0 ? ": none added" : "");
}
static int pw_save(void) {   // the saver thread or a forced save: the list when it changed; -1 = not written
    if (!g_pw_path[0]) return 0;
    pthread_mutex_lock(&g_pw_mu);
    if (!g_pw_dirty) { pthread_mutex_unlock(&g_pw_mu); return 0; }
    // Records the prewarm threads found broken (a shader not in the library any more) are left out
    size_t len = 0; uint32_t n = 0; uint8_t *out = malloc(sizeof(pwhdr2) + g_pw_len);
    if (!out) { pthread_mutex_unlock(&g_pw_mu); return -1; }
    // At most DM_VK_PREWARM_KEEP records, the newest: the oldest loaded ones go first (a key no run has needed for a while)
    uint32_t good = 0; for (size_t o = 0; o < g_pw_len;) { pwrec r; memcpy(&r, g_pw_buf + o, sizeof r); if (!r.bad) good++; o += pw_size(&r); }
    int keep = VKA_ENV("DM_VK_PREWARM_KEEP", 16384); uint32_t drop = keep > 0 && good > (uint32_t)keep ? good - (uint32_t)keep : 0;
    for (size_t o = 0; o < g_pw_len;) { pwrec r; memcpy(&r, g_pw_buf + o, sizeof r); size_t sz = pw_size(&r);
        if (!r.bad) { if (drop) drop--; else { memcpy(out + sizeof(pwhdr2) + len, g_pw_buf + o, sz); len += sz; n++; } } o += sz; }
    g_pw_dirty = 0;
    pthread_mutex_unlock(&g_pw_mu);
    pwhdr2 h; memset(&h, 0, sizeof h); memcpy(h.magic, VKA_PW_MAGIC2, 8); h.gkey_size = sizeof(vka_gkey); h.n = n; h.layout = vka_pw_layout(); memcpy(out, &h, sizeof h);
    h.sum = vka_pw_sum(out, sizeof h + len); memcpy(out, &h, sizeof h);
    char tmp[1200]; snprintf(tmp, sizeof tmp, "%s.tmp", g_pw_path);
    int ok = pc_write_atomic(g_pw_path, tmp, out, sizeof h + len);
    if (!ok) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 2) VRED("prewarm list not written to %s", g_pw_path); pthread_mutex_lock(&g_pw_mu); g_pw_dirty = 1; pthread_mutex_unlock(&g_pw_mu); }
    free(out);
    return ok ? (int)n : -1;
}
static void pw_mark_bad(size_t off) {   // the record at off of the loaded list: dropped at the next save (the loaded records are the first ones of g_pw_buf, in the same order)
    if (off >= g_pw_history_len) return;   // never mark a later frame-path record at a transient recipe's offset
    pthread_mutex_lock(&g_pw_mu);
    if (off + sizeof(pwrec) <= g_pw_len) { g_pw_buf[off + offsetof(pwrec, bad)] = 1; g_pw_dirty = 1; }
    pthread_mutex_unlock(&g_pw_mu);
}
// Why a pipeline the frame path made was not made ahead (the first DM_VK_PREWARM_WHY of them, 64; 0 = none): the loaded list's records with the same shaders, and the
// fields in which the nearest of them differs from the key asked for. "no record with these shaders" = new to the list (an area or effect no earlier run reached: prewarm
// cannot help, only GPL or a faster compile); fields named = the list held a pipeline of the same shaders in another state (a state the key keeps that earlier runs did
// not meet, or a field the key should not keep because the pipeline does not depend on it)
// where: " on the frame path", or " in the background" for an asynchronous one (DM_VK_PSO_ASYNC; ms then counts from the miss)
static void pw_explain(int kind, vka_shader *const sh[5], const vka_gkey *k, uint32_t klen, double ms, int linked, const char *where) {
    static _Atomic int nlog; int lim = VKA_ENV("DM_VK_PREWARM_WHY", 64);
    if (!g_pw_load || atomic_load(&nlog) >= lim || atomic_fetch_add(&nlog, 1) >= lim) return;
    static const struct { const char *name; size_t lo, hi; } F[] = {
        {"colour formats", offsetof(vka_gkey, cfmt), offsetof(vka_gkey, dfmt)}, {"depth format", offsetof(vka_gkey, dfmt), offsetof(vka_gkey, sfmt)},
        {"stencil format", offsetof(vka_gkey, sfmt), offsetof(vka_gkey, ncolor)}, {"colour count", offsetof(vka_gkey, ncolor), offsetof(vka_gkey, samples)},
        {"samples", offsetof(vka_gkey, samples), offsetof(vka_gkey, topo)}, {"topology", offsetof(vka_gkey, topo), offsetof(vka_gkey, poly_mode)},
        {"polygon mode", offsetof(vka_gkey, poly_mode), offsetof(vka_gkey, depth_clamp)}, {"depth clamp", offsetof(vka_gkey, depth_clamp), offsetof(vka_gkey, a2c)},
        {"alpha to coverage", offsetof(vka_gkey, a2c), offsetof(vka_gkey, logic_en)}, {"logic op", offsetof(vka_gkey, logic_en), offsetof(vka_gkey, gl_depth)},
        {"GL depth", offsetof(vka_gkey, gl_depth), offsetof(vka_gkey, fs_variant)}, {"fragment variant", offsetof(vka_gkey, fs_variant), offsetof(vka_gkey, alpha_func)},
        {"alpha func", offsetof(vka_gkey, alpha_func), offsetof(vka_gkey, gs_fx)}, {"geometry claim", offsetof(vka_gkey, gs_fx), offsetof(vka_gkey, vin_u)},
        {"vertex input retype", offsetof(vka_gkey, vin_u), offsetof(vka_gkey, tex_u)}, {"texture retype", offsetof(vka_gkey, tex_u), offsetof(vka_gkey, att)}, {"blend", offsetof(vka_gkey, att), offsetof(vka_gkey, vin_static)},
        {"static vertex input", offsetof(vka_gkey, vin_static), sizeof(vka_gkey)}};
    enum { NF = sizeof F / sizeof F[0] };
    uint64_t want[5]; for (int i = 0; i < 5; i++) want[i] = sh[i] ? sh[i]->key : 0;
    int same_sh = 0, best = -1; unsigned bestmask = 0;
    for (size_t o = 0; o + sizeof(pwrec) <= g_pw_load_len;) {
        pwrec r; memcpy(&r, g_pw_load + o, sizeof r); const uint8_t *kb = g_pw_load + o + sizeof r; o += pw_size(&r);
        if (r.kind != kind || memcmp(r.key, want, sizeof want)) continue;
        same_sh++;
        vka_gkey rk; memset(&rk, 0, sizeof rk); memcpy(&rk, kb, r.klen < sizeof rk ? r.klen : sizeof rk);
        const uint8_t *a = (const uint8_t *)&rk, *b = (const uint8_t *)k; int nd = 0; unsigned mask = 0;
        for (int f = 0; f < NF; f++) { size_t hi = F[f].hi < klen ? F[f].hi : klen; if (F[f].lo < hi && memcmp(a + F[f].lo, b + F[f].lo, hi - F[f].lo)) { nd++; mask |= 1u << f; } }
        if (best < 0 || nd < best) { best = nd; bestmask = mask; }
    }
    char d[256] = ""; size_t q = 0;
    for (int f = 0; f < NF && q < sizeof d; f++) if (bestmask >> f & 1) q += (size_t)snprintf(d + q, sizeof d - q, "%s%s", q ? ", " : "", F[f].name);
    if (!same_sh) VLOG("pipeline made%s (%.1f ms%s), not in the prewarm list: no record with these shaders (%s %016llx fs %016llx; first met in this run)", where,
                       ms, linked ? ", linked" : "", kind == VKA_PW_MESH ? "mesh" : "vs", (unsigned long long)want[0], (unsigned long long)want[1]);
    else VLOG("pipeline made%s (%.1f ms%s), not in the prewarm list: %d records with these shaders, the nearest differs in %s", where,
              ms, linked ? ", linked" : "", same_sh, d[0] ? d : "nothing: the same key (the prewarm threads had not reached it yet)");
}
static gval *gfx_obtain(const gkey_full *fk, uint64_t h, size_t len, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int prewarm, int wait_why, int *made);
static VkPipeline cs_obtain(vka_shader *cs, const vka_layout *lay, int prewarm, int *made, uint64_t umask, uint64_t smask, int frame);
// MemAvailable in MiB (/proc/meminfo; 0 = not known)
static uint64_t mem_avail_mb(void) {
    FILE *f = fopen("/proc/meminfo", "r"); char line[128]; uint64_t kb = 0;
    while (f && fgets(line, sizeof line, f)) if (!strncmp(line, "MemAvailable:", 13)) { kb = strtoull(line + 13, NULL, 10); break; }
    if (f) fclose(f);
    return kb >> 10;
}
static _Atomic uint64_t g_pw_heavywait_ns;
static int g_pw_order, g_pw_heavy_lanes;
static vkpo_queue g_pw_q;
static pthread_mutex_t g_pw_qmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_pw_qcv = PTHREAD_COND_INITIALIZER;
static int pw_is_heavy_cb(void *ctx, uint64_t key) { (void)ctx; return key && heavy_has(key); }
// A record of a run that drew mesh draws through compute (vka_memu.c): a compute form or a vertex shader of a task / mesh shader, whose keys are no library keys
static int pw_memu_rec(const pwrec *r) {
    if (r->kind == VKA_PW_MESH) return 0;
    for (int s = 0; s < (r->kind == VKA_PW_CS ? 1 : 5); s++) if (r->key[s] && vka_shader_memu_key(r->key[s])) return 1;
    return 0;
}
// A shader key of the record that the library does not have (vka_shader_absent), else 0: a record of an earlier game or shader library version. An older list's
// instanced variant is not one (dropped quietly below, bad = 2)
static uint64_t pw_absent_key(const pwrec *r) {
    int n = r->kind == VKA_PW_CS ? 1 : r->kind == VKA_PW_MESH ? 3 : 5;
    for (int s = 0; s < n; s++) if (r->key[s] && !(r->kind == VKA_PW_GFX && vka_shader_variant_key(r->key[s])) && vka_shader_absent(r->key[s])) return r->key[s];
    return 0;
}
static _Atomic uint32_t g_pw_pending_layer;
static _Atomic uint32_t g_pw_stale;   // records dropped by pw_absent_key (their lines: the first 8)
// Build one record at byte offset off in g_pw_load. order: DM_VK_PREWARM_ORDER active (heavy-compute lane handles compute gating; vkpo_compiling marks compile start).
// Each worker has a unique record offset. The last worker collects only
// completed, compatible base states before trying the Metal predictions.
static vkpr_pair *g_covered;
static _Atomic uint32_t g_covered_n;
static void pw_run_record(size_t off, int order, int me) {
    t_pw = 1;
    pwrec r; memcpy(&r, g_pw_load + off, sizeof r);
    const uint8_t *kb = g_pw_load + off + sizeof r;
    vka_shader *sh[VKA_NSTAGE]; memset(sh, 0, sizeof sh); int bad = !vka_pw_rec_ok(&r, kb); uint64_t stale;
    if (bad) {}
    else if (!vkpr_compatible(&r, kb, !V.vin_dyn, V.memu)) return;
    else if (!V.memu && pw_memu_rec(&r)) return;   // (mesh draws native here: a run through compute's compute forms and vertex pipelines are not made, the record kept)
    else if ((stale = pw_absent_key(&r)) != 0) {   // never asked of vka_shader_by_key: its [RED] is for a draw that cannot be drawn, and no draw asked
        bad = 4;
        if (atomic_fetch_add(&g_pw_stale, 1) < 8) VLOG("prewarm: a record of an earlier run names shader %016llx, which this shader library does not have (a list of an earlier game or "
                                                        "shader library version): dropped from the list, nothing drawn is affected", (unsigned long long)stale);
    }
    if (!bad && r.kind == VKA_PW_GFX)
        for (int s = 0; s < 5; s++) if (r.key[s] && vka_shader_variant_key(r.key[s])) bad = 2;   // an older list's instanced variant
    if (!bad) {
        unsigned count = r.kind == VKA_PW_CS ? 1 : r.kind == VKA_PW_MESH ? 3 : 5;
        int ready = vka_shader_prewarm(r.key, count, sh);
        // Keep pending records. The history hash would prevent a repaired draw from adding them again this run.
        if (ready < 0) { atomic_fetch_add(&g_pw_pending_layer, 1); return; }
        if (!ready) bad = 1;
    }
    if (!bad && r.kind == VKA_PW_CS) {
        sh[5] = sh[0]; sh[0] = NULL;
        int mode = VKA_ENV("DM_VK_NDSR", 4);
        if (!sh[5] || sh[5]->e->stage != DMSH_VK_STAGE_CS) bad = 1;
        else if (mode > 0 && mode <= 4 && vka_ndsr_candidate(sh[5])) {
            // Only dispatch sees the actual image formats. Keep the key for native mode.
            atomic_fetch_add(&g_pw_deferred, 1);
            return;
        }
    }
    else if (!bad && r.kind == VKA_PW_MESH) {   // record order is mesh, fragment, task
        sh[7] = sh[0]; sh[6] = sh[2]; sh[0] = sh[2] = NULL;
        if (!sh[7] || !sh[1]) bad = 1;
    }
    else if (!bad) {
        // A mesh shader's generated vertex shader with a pixel shader whose inputs it does not write: no draw pairs them, so a record of an older host (before
        // 73ed0b5c a draw met twice in a look-ahead took its first meeting's vertex shader: docs/reference/rendering.md "Mesh draws through compute matched to the
        // wrong meeting of a record"), which Qualcomm's driver refuses with -13 at every start. Dropped
        if (!bad && sh[0] && sh[0]->memu == 2 && !vka_memu_vs_feeds(sh[0], sh[1])) {
            bad = 3; static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOG("prewarm: record of vertex %016llx and pixel %016llx dropped: the mesh shader's vertex shader does not write the pixel shader's inputs (a record of an older host)",
                                                                            (unsigned long long)sh[0]->key, (unsigned long long)sh[1]->key);
        }
    }
    vka_layout lay;
    if (!bad && !vka_layout_of(sh, r.kind == VKA_PW_CS, &lay)) bad = 1;
    int skip = 0;   // an instanced run's pipeline with instancing off: not made, kept in the list
    for (int s = 0; s < 2 && !bad && !skip && r.kind == VKA_PW_GFX; s++) if (r.inst[s] && !(sh[s] = vka_inst_variant(sh[s], sh[s]->e->stage * DMSH_VK_STAGE_BINDINGS + r.inst[s] - 1u))) skip = 1;
    if (skip) return;
    // A trimmed or derived-tangent pixel variant (DM_VK_VARY_TRIM / TAN_DERIV / UV_PS, 6..12) of another setting than now: no draw of this run uses it; not made, kept in the list
    // (before 09.12. such records were refused as impossible, so every TAN_DERIV pipeline compiled again in every run: Ocarina's camera pans hitched at each new area)
    if (!bad && r.kind == VKA_PW_GFX) {
        int v = kb[offsetof(vka_gkey, fs_variant)];
        if (v >= VKA_FS_VARY && v != vka_fs_env_variant(DMSH_VK_MOD_BASE, 0) && v != vka_fs_env_variant(DMSH_VK_MOD_BASE, 1) && v != vka_fs_env_variant(DMSH_VK_MOD_BASE, 2)
            && v != vka_fs_env_variant(DMSH_VK_MOD_BASE, 3)) return;
    }
    int tok = -1; uint64_t key = 0;
    if (!bad) {   // through the gate after the frame's compiles (gate_enter), then held while another build of this shader runs (gate_hold)
        const vka_shader *pre = r.kind == VKA_PW_CS ? sh[5] : r.kind == VKA_PW_MESH ? sh[7] : sh[0];
        key = pre ? pre->key : 0;
        if (unf_has(key)) {   // its compile did not finish in an earlier run on this driver (unf_load): left out, the record kept
            if (atomic_fetch_add(&g_pw_unf, 1) < 4) VLOG("prewarm leaves out %s pipeline of shader %016llx: its compile did not finish in an earlier run on this driver",
                                                          r.kind == VKA_PW_CS ? "a compute" : r.kind == VKA_PW_MESH ? "a mesh" : "a graphics", (unsigned long long)key);
            return;
        }
        int cs_lane = order && r.kind == VKA_PW_CS;
        // Yield before admission, without occupying a compiler slot. This
        // also works on single-slot drivers. Replay can claim this key.
        yield_pressure(atomic_load(&g_audio_until));
        for (;;) {   // (a wait in the gate or the hold can outlast the memory it was admitted with)
            if (!pw_memory_wait()) return;
            tok = gate_enter(0, cs_lane ? 0 : gate_heavy(pre, r.kind == VKA_PW_CS ? NULL : sh[1]));
            if (tok == -2) continue;
            atomic_fetch_add(&g_pw_heavywait_ns, gate_hold(tok, key, cs_lane ? 2 : 1));
            if (pw_memory_slots(1)) break;
            gate_leave(tok);
        }
        if (order) { pthread_mutex_lock(&g_pw_qmu); vkpo_compiling(&g_pw_q, me, now_ns()); pthread_mutex_unlock(&g_pw_qmu); }
        spec_begin(key);
    }
    int made = 0;
    if (bad) { atomic_fetch_add(&g_pw_bad, 1); pw_mark_bad(off); }
    else if (r.kind == VKA_PW_CS) {   // (with its retype masks: the module its dispatches use)
        uint64_t m[2] = {0, 0}; if (r.klen == VKA_PW_CS_MASKS) memcpy(m, kb, sizeof m);
        cs_obtain(sh[5], &lay, 1, &made, m[0], m[1], 0);
    }
    else {
        vka_gkey k; memset(&k, 0, sizeof k); memcpy(&k, kb, r.klen < sizeof k ? r.klen : sizeof k);
        gkey_full fk; memset(&fk, 0, sizeof fk); memcpy(fk.sh, sh, sizeof fk.sh); fk.layout = lay.layout; fk.k = k;
        size_t len = k.vin_static ? sizeof fk : offsetof(gkey_full, k.va);
        gval *g = gfx_obtain(&fk, fnv(&fk, len, 1469598103934665603ull), len, sh, &lay, &k, 1, 0, &made);
        if (g_covered && g && __atomic_load_n(&g->p, __ATOMIC_ACQUIRE) && vkpr_base(&r, &k, !vka_depth_zero())) {
            uint32_t i = atomic_fetch_add(&g_covered_n, 1);
            g_covered[i] = (vkpr_pair){r.key[0], r.key[1], k.samples | k.a2c << 4};
        }
    }
    if (!bad) spec_end(key);
    gate_leave(tok);
    if (made) atomic_fetch_add(&g_pw_made, 1); else if (!bad) atomic_fetch_add(&g_pw_had, 1);
    // During the boot hold the replay thread is waiting, so the workers also request periodic cache saves.
    if (made && atomic_load(&g_prep)) vka_pso_save(0);
}

// ---------- The boot hold (DM_VK_PREPARE) ----------
// DM_VK_PREPARE (restart; default 1; 0 off): the prewarm list (the device's keys and the profile's seed) is made before the game goes on. The prewarm threads start with
// the game's first memory pool (vka_pso_ahead), seconds before its first pipeline: Mario Kart 8 Deluxe 3.9 s and Breath of the Wild 4.6 s on the Adreno 740, in which
// the cores had little to do, and until 2026-12-25 nothing was made. The hold begins with the first pipeline the game needs (its first logo, before any 3D frame), when
// the threads are not done by then: the frame path's pipeline call waits in
// prep_wait (the replay thread holds no pipeline lock there, and the game waits for its frame) until the last prewarm thread is done, the player skips
// (nxhost_pso_prepare_skip), or an explicit DM_VK_PREPARE_MAX_S passes. The gate admits up to DM_VK_PREPARE_SLOTS compiles at once. With the
// pipeline cache warm a key costs milliseconds and the hold is over in a second or two; the launcher shows its screen only from DM_VK_PREPARE_SHOW_MS (1000) into the
// hold (nxhost_pso_prepare_status). Without the hold the keys were made beside the game: on Turnip, one compile at a time, a cold Donkey Kong Bananza reached its
// level about 50 s in with most of its 1,875 keys still to make, and the level's first frame made 85 pipelines on the frame path (3.3-5.0 s)
static _Atomic uint32_t g_pair_tried;
static _Atomic uint32_t g_pw_finished;   // completed records, including skips, for the compilation screen
static pthread_mutex_t g_prep_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_prep_cv = PTHREAD_COND_INITIALIZER;
static _Atomic uint64_t g_prep_t0, g_prep_t1;   // the hold: from the first frame that waits (0: none did) to its end. g_prep itself is on from the prewarm threads' start
static int g_prep_ran;   // written before g_prep, by pw_start
// pw_start runs once in pc_open_once. Sample time before reading the bounds
// so a concurrent start or finish cannot move this clock backwards.
uint64_t vka_pso_active_ns(void) {
    uint64_t now = now_ns();
    uint64_t start = atomic_load(&g_prep_t0);
    return qs_active_ns(now, start, atomic_load(&g_prep_t1));
}
// Metal captures predict reusable shader parts only. A complete device pipeline
// already covers its pair, and its real Vulkan state takes priority over guesses.
static uint32_t g_pair_limit, g_pw_filtered;
static int g_pair_ms;
// The pass over the profile's pairs, by every prewarm worker together. The last one to finish the exact queue opens it (parts_open: the queue tells which pairs are
// covered), the others wait for that, and all take the next pair of one table; the last one to leave ends the hold (pw_main). Until 2026-12-25 the last worker made the
// parts alone while the others had left: 38 parts in the 3 s of a cold start (Star Fox, Turnip on the Adreno 740), with four compile slots open and one in use
static struct { uint64_t start, end; int automatic, open; } g_parts;   // written under g_pw_qmu before open
static _Atomic uint32_t g_parts_next, g_parts_claimed, g_parts_covered, g_parts_left;
static void parts_open(void) {   // under g_pw_qmu
    g_parts.open = 1;
    if (!g_pair_limit || !atomic_load(&g_prep) || atomic_load(&g_pw_pressure)) return;
    uint64_t start = now_ns();
    char override[32];
    int budget = g_pair_ms;
    g_parts.automatic = !vka_env_str("DM_VK_PREWARM_GRAPHICS_MS", override, sizeof override);
    if (g_parts.automatic)
        budget = vkpr_remaining_ms(budget, (start - g_pw_t0) / 1000000);
    if (!budget && !(g_parts.automatic && !atomic_load(&g_prep_t0))) return;   // (nobody waits yet: the pairs may take the rest of the game's boot)
    g_parts.start = start; g_parts.end = start + (uint64_t)budget * 1000000;
    uint32_t n = atomic_load(&g_covered_n);
    if (n) qsort(g_covered, n, sizeof *g_covered, vkpr_pair_cmp);
}
static int parts_time(void) { return vkpr_parts_time(g_parts.automatic, atomic_load(&g_prep_t0) != 0, now_ns(), g_parts.end); }
// A slot for one pair. Another worker's compile can hold the last slot (or a known long one all of them): tried again while a compile runs that will free it. With none
// running the refusal is the maps' or the memory's, which nothing here frees: -2
static int parts_gate(int heavy) {
    for (;;) {
        int tok = gate_enter_mode(0, heavy, 1);
        if (tok != -2 || !atomic_load(&g_prep) || !parts_time() || !pw_memory_slots(1)) return tok;
        pthread_mutex_lock(&g_gate_mu);
        int busy = g_gate.busy;
        pthread_mutex_unlock(&g_gate_mu);
        if (!busy) return gate_enter_mode(0, heavy, 1);   // (it may have ended between the two)
        usleep(2000);
        pause_point();
    }
}
static void pw_shader_parts(void) {
    uint64_t start = g_parts.start, end = g_parts.end;
    if (!end) return;
    uint32_t n = atomic_load(&g_covered_n);
    t_pw = 1;
    for (;;) {
        pause_point();
        if (!atomic_load(&g_prep) || !gpl_on() ||
            !vkpr_parts_next(g_parts.automatic, atomic_load(&g_prep_t0) != 0, now_ns(), start, end, atomic_load(&g_pair_tried), (uint32_t)g_pw_threads)) break;
        size_t i = atomic_fetch_add(&g_parts_next, 1);
        if (i >= dm_vk_graphics_count || atomic_load(&g_parts_claimed) >= g_pair_limit) break;
        const unsigned char *p = dm_vk_graphics + 17 * i;
        vkpr_pair pair = {0}; memcpy(&pair, p, 17);
        if (n && bsearch(&pair, g_covered, n, sizeof pair, vkpr_pair_cmp)) { atomic_fetch_add(&g_parts_covered, 1); continue; }
        if (!vka_shader_lib_has(pair.vs) || !vka_shader_lib_has(pair.fs) || unf_has(pair.vs) || unf_has(pair.fs)) continue;
        vka_gkey k = {.samples = p[16] & 15, .a2c = p[16] >> 4, .vin_static = !V.vin_dyn, .gl_depth = !vka_depth_zero()};
        if (!(V.props.limits.framebufferColorSampleCounts & k.samples)) continue;
        uint64_t avail = mem_avail_mb();
        if (avail && avail < g_pw_reserve) break;   // (a guess, not a recorded draw: never below the reserve)
        vka_shader *sh[VKA_NSTAGE] = {0};
        if (vka_shader_prewarm((uint64_t[]){pair.vs, pair.fs}, 2, sh) <= 0) continue;
        if (!sh[0] || !sh[1] || sh[0]->e->stage != DMSH_VK_STAGE_VS || sh[1]->e->stage != DMSH_VK_STAGE_FS) continue;
        vka_layout lay;
        if (!vka_layout_of(sh, 0, &lay)) continue;
        // The prewarm workers own the remaining boot hold. Never wait for
        // a speculative slot at the map limit or start more work after Skip.
        if (atomic_fetch_add(&g_parts_claimed, 1) >= g_pair_limit) break;
        int tok = parts_gate(gate_heavy(sh[0], sh[1]));
        if (tok == -2) break;
        gate_hold(tok, pair.vs, 1);
        if (atomic_load(&g_prep) && parts_time() && pw_memory_slots(1)) {
            spec_begin(pair.vs);
            pstate *state = malloc(sizeof *state);
            if (state && pstate_fill(state, sh, &lay, &k)) {
                t_parts = 1;
                gpl_link(state, &k);
                t_parts = 0;
            }
            free(state);
            spec_end(pair.vs);
            atomic_fetch_add(&g_pair_tried, 1);
        }
        gate_leave(tok);
    }
}

static uint32_t prep_total(void) { uint32_t mx = (uint32_t)VKA_ENV("DM_VK_PREWARM_MAX", 8192); uint32_t n = g_pw_load_n - g_pw_filtered; return n < mx ? n : mx; }
// The guest clock stands still while the hold runs (hle_os.c reason 3, the host's prepare step; upstream nxnative 8d888054f): the game's frame waits in the replay, but its
// other threads go on, and one that bounds its wait for the render thread by the frame's budget (nn::os::GetSystemTick) skipped hundreds of frames over a long prepare
// and moved on to tearing down what frame 1 still drew (Vanillaware's frame loop: 13 Sentinels: Aegis Rim, a SIGSEGV on the Mac). Guest reads of the clock wait until the
// hold ends. Weak: the unit tests that link this file have no guest clock
void guest_clock_freeze_for(int reason, int on) __attribute__((weak));
static void prep_clock(int on) { if (guest_clock_freeze_for && VKA_ENV("DM_VK_PREPARE_CLOCK", 1)) guest_clock_freeze_for(3, on); }
static void prep_end(const char *why) {
    pthread_mutex_lock(&g_prep_mu);
    int was = atomic_exchange(&g_prep, 0);
    uint64_t held = atomic_load(&g_prep_t0), end = now_ns();
    if (was && held) atomic_store(&g_prep_t1, end);
    pthread_cond_broadcast(&g_prep_cv);
    pthread_mutex_unlock(&g_prep_mu);
    if (!was) return;
    if (held) prep_clock(0);
    atomic_store(&g_gate_t, 0);   // the slots read again at the next compile: gate_cap's own from now on
    VLOG("prepare: the game goes on (%s) after %.1f s, the preparation took %.1f s: %u of %u pipeline keys finished, %u new pipeline requests, %u reused in this process, %u dropped, %u shader pairs tried",
         why, held ? (end - held) / 1e9 : 0.0, (end - g_pw_t0) / 1e9, (unsigned)atomic_load(&g_pw_finished), prep_total(), (unsigned)atomic_load(&g_pw_made), (unsigned)atomic_load(&g_pw_had), (unsigned)atomic_load(&g_pw_bad), atomic_load(&g_pair_tried));
}
// The frame path's pipeline calls (vka_gfx_pipeline, vka_cs_pipeline*): wait while the hold runs. The prewarm threads make their keys through gfx_obtain and cs_obtain,
// never through these, so they are not held
static void prep_wait(void) {
    // The only hold, from the first frame that needs a pipeline while the
    // prewarm threads work. Each replay thread crosses the barrier once,
    // including when Skip raced with pc_open.
    static _Thread_local int opened;
    if (opened) return;
    opened = 1;
    pc_open();
    int seconds = VKA_ENV("DM_VK_PREPARE_MAX_S", 0);
    pthread_mutex_lock(&g_prep_mu);
    static int first;   // (one replay thread is enough to say when)
    if (!first && g_prep_ran) { first = 1; VLOG("prepare: the game's first pipeline came %.1f s after the preparation began", (now_ns() - g_pw_t0) / 1e9); }
    if (atomic_load(&g_prep) && !atomic_load(&g_prep_t0)) { atomic_store(&g_prep_t0, now_ns()); prep_clock(1); }
    int expired = 0;
    while (atomic_load(&g_prep)) {
        if (seconds <= 0) {
            pthread_cond_wait(&g_prep_cv, &g_prep_mu);
            continue;
        }
        if (now_ns() - g_prep_t0 >= (uint64_t)seconds * 1000000000ull) {
            expired = 1;
            break;
        }
        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_sec++;
        pthread_cond_timedwait(&g_prep_cv, &g_prep_mu, &ts);
    }
    pthread_mutex_unlock(&g_prep_mu);
    if (expired) prep_end("DM_VK_PREPARE_MAX_S passed");
    // Vulkan cannot cancel an in-flight compile. Drain excess slots on
    // replay, never on the UI thread that requested Skip.
    if (g_prep_ran && V.driver_id == VK_DRIVER_ID_MESA_TURNIP) {
        pthread_mutex_lock(&g_gate_mu);
        int cap = gate_cap();
        while (g_gate.busy > cap) pthread_cond_wait(&g_gate_cv, &g_gate_mu);
        pthread_mutex_unlock(&g_gate_mu);
    }
}
// For the launcher (Native.prepareStatus, PrepareScreen): "<finished> <total> <seconds left or -1>" while the hold runs and has run DM_VK_PREPARE_SHOW_MS, else ""
__attribute__((visibility("default"))) void nxhost_pso_prepare_status(char *buf, size_t n) {
    if (!n) return;
    buf[0] = 0;
    uint64_t held = atomic_load(&g_prep_t0), now = now_ns();
    if (!atomic_load(&g_prep) || !held || now <= held) return;   // (before the hold nobody waits: the game's own start screen stays)
    double s = (now - held) / 1e9, work = (now - g_pw_t0) / 1e9;
    if (s * 1000.0 < VKA_ENV("DM_VK_PREPARE_SHOW_MS", 1000)) return;
    // Optional shader pairs use leftover time and may never run. Including
    // their budget in a known queue inflated both its count and its ETA.
    uint32_t tot = prep_total(), done = atomic_load(&g_pw_finished);
    if (!tot) { tot = g_pair_limit; done = atomic_load(&g_pair_tried); }
    if (done > tot) done = tot;
    int eta = done == tot ? 0 : done >= 16 ? (int)(work * (tot - done) / done + 0.5) : -1;   // (from the rate so far; the slow kinds come first, so it falls faster than it counts)
    int lim = VKA_ENV("DM_VK_PREPARE_MAX_S", 0), left = lim > s ? lim - (int)s : 0;
    if (lim > 0 && eta > left) eta = left;   // (the hold ends there and the rest is made beside the game)
    snprintf(buf, n, "%u %u %d", (unsigned)done, (unsigned)tot, eta);
}
__attribute__((visibility("default"))) void nxhost_pso_prepare_skip(void) { prep_end("the player skipped the rest"); }

static void *pw_main(void *a) {
    // Publish the final worker count before workers start processing records.
    pthread_mutex_lock(&g_pw_qmu);
    pthread_mutex_unlock(&g_pw_qmu);
    (void)a; pthread_setname_np(pthread_self(), "vk-prewarm"); vka_fp_host("vk-prewarm");
    setpriority(PRIO_PROCESS, 0, 10);   // this thread (Linux: per-thread nice), under the game's threads
    uint32_t max = (uint32_t)VKA_ENV("DM_VK_PREWARM_MAX", 8192);
    uint32_t n = g_pw_load_n, nm = 0, me = atomic_fetch_add(&g_pw_tix, 1);
    size_t *offs = NULL;
    if (g_repeat_keys) {
        // Spend the memory budget on compatible local graphics handles only.
        vkpo_queue local = {0};
        n = 0;
        offs = malloc(g_repeat_keys * sizeof *offs);
        if (offs && vkpo_init(&local, g_pw_load, g_repeat_own, g_repeat_keys, 1, 1, 0)) {
            vkpr_filter(&local, g_pw_load, !V.vin_dyn, V.memu);
            if (VKA_ENV("DM_VK_PREWARM_ORDER", 1)) vkpr_order(&local, g_pw_load, g_prior);
            for (uint32_t j = local.nm; j < local.n && n < g_repeat_keys; j++)
                if (local.items[j].kind == VKA_PW_GFX) offs[n++] = local.items[j].off;
            vkpo_free(&local);
        }
    } else if (!g_pw_order) {
        offs = malloc((n ? n : 1) * sizeof *offs);
        if (offs) { static const uint8_t rank[3] = {VKA_PW_MESH, VKA_PW_CS, VKA_PW_GFX}; uint32_t i = 0;
            for (int k = 0; k < 3; k++) for (size_t o = 0, j = 0; j < n; j++) { pwrec r; memcpy(&r, g_pw_load + o, sizeof r); if (r.kind == rank[k] || (k == 2 && r.kind > VKA_PW_MESH)) offs[i++] = o; o += pw_size(&r); }
            for (uint32_t j = 0; j < n; j++) { pwrec r; memcpy(&r, g_pw_load + offs[j], sizeof r); if (r.kind != VKA_PW_MESH) break; nm++; } }
    }
    // Without memory for a compile each thread waits with its record (pw_memory_wait). Lasting pressure ends the queue: the remaining keys stay in the list
    // and are made on demand.
    // Each build goes through the gate (gate_enter: the frame's compiles first, as many at once as memory allows, a known long one alone) and holds while another build
    // of the same shader runs (gate_hold); with DM_VK_PREWARM_OVERLAP=1 each thread builds on its own and holds while any long compile runs (DM_VK_PREWARM_HEAVY_MS)
    uint64_t repeat_start = now_ns();
    for (;;) {
        pause_point();
        if (g_repeat_keys) {
            // Auto has a single background worker and no startup hold.
            // Bound its speculative work by measured throughput as well as RAM.
            if (!vkpr_fits(now_ns() - repeat_start, 3000000000ull, atomic_load(&g_pw_finished), 1)) break;
            uint64_t avail = mem_avail_mb();
            if (avail < g_pw_reserve || avail < VKPG_REPEAT_RESERVE_MB + VKPG_REPEAT_KEY_MB) break;
        }
        if (atomic_load(&g_pw_pressure)) break;
        size_t off = 0;
        if (!g_pw_order) {
            uint32_t i = me == 0 ? atomic_fetch_add(&g_pw_next_mesh, 1) : nm;   // the mesh thread: the next mesh record while there is one
            if (i >= nm) { uint32_t q = atomic_fetch_add(&g_pw_next, 1); i = nm + q; }
            if (!offs || i >= n || i >= max) break;
            off = offs[i];
        } else {
            uint32_t i = me == 0 ? atomic_fetch_add(&g_pw_next_mesh, 1) : g_pw_q.nm;
            if (i < g_pw_q.nm && i < g_pw_q.limit) {
                off = g_pw_q.items[i].off;
            } else {
                int got = 0;
                pthread_mutex_lock(&g_pw_qmu);
                for (;;) {
                    if (atomic_load(&g_pw_pressure)) break;
                    int wait = 0;
                    static vkpr_cursor cursor;
                    if (vkpr_follow(&g_pw_q, &cursor, vkpr_scene(atomic_load(&g_hint), (uint32_t)vka_frame()), (int)me, &i)) {
                        atomic_fetch_add(&g_followed, 1);
                        off = g_pw_q.items[i].off;
                        got = 1;
                        break;
                    }
                    if (vkpo_pick(&g_pw_q, (int)me, now_ns(), pw_is_heavy_cb, NULL, &i, &wait)) { off = g_pw_q.items[i].off; got = 1; break; }
                    if (!wait) break;
                    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 250000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
                    pthread_cond_timedwait(&g_pw_qcv, &g_pw_qmu, &ts);
                    pthread_mutex_unlock(&g_pw_qmu);
                    pause_point();
                    pthread_mutex_lock(&g_pw_qmu);
                }
                pthread_mutex_unlock(&g_pw_qmu);
                if (!got) break;
            }
        }
        pw_run_record(off, g_pw_order, (int)me);
        atomic_fetch_add(&g_pw_finished, 1);
        if (g_pw_order) { pthread_mutex_lock(&g_pw_qmu); vkpo_done(&g_pw_q, (int)me); pthread_cond_broadcast(&g_pw_qcv); pthread_mutex_unlock(&g_pw_qmu); }
        setpriority(PRIO_PROCESS, 0, 10);   // back under the game's threads if a waiting frame path raised it (busy_wait)
    }
    free(offs);
    pthread_mutex_lock(&g_pw_qmu);
    if (atomic_fetch_add(&g_pw_done, 1) + 1 == (uint32_t)g_pw_threads) {
        if (g_pw_order) vkpo_free(&g_pw_q);
        parts_open();
        pthread_cond_broadcast(&g_pw_qcv);
    } else while (g_pair_limit && !g_parts.open) pthread_cond_wait(&g_pw_qcv, &g_pw_qmu);
    pthread_mutex_unlock(&g_pw_qmu);
    pw_shader_parts();
    if (atomic_fetch_add(&g_parts_left, 1) + 1 == (uint32_t)g_pw_threads) {
        if (g_parts.end)
            VLOG("graphics library preparation: %u pairs tried, %u already covered, %u parts built in %.0f ms on %d threads", (unsigned)atomic_load(&g_pair_tried),
                 (unsigned)atomic_load(&g_parts_covered), (unsigned)atomic_load(&g_parts_built), (now_ns() - g_parts.start) / 1e6, g_pw_threads);
        if (g_pw_probe) for (int i = 0; i < 2; i++) {
            pw_cost *c = &g_cost[i];
            VLOG("prewarm probe %s: %u ready, %u compile required, %u errors, worker time %.1f ms probing, %.1f ms compiling",
                 i ? "compute" : "graphics", atomic_load(&c->ready), atomic_load(&c->compile), atomic_load(&c->error),
                 atomic_load(&c->probe_ns) / 1e6, atomic_load(&c->compile_ns) / 1e6);
        }
        free(g_covered); g_covered = NULL;
        prep_end(atomic_load(&g_pw_pressure) ? "memory reserve" : "startup queue finished");
        if (VKA_ENV("DM_VK_PCACHE_SAVE_PREWARM", 1) && atomic_load(&g_pw_made) > 0 &&
            __atomic_load_n(&g_made, __ATOMIC_RELAXED) != __atomic_load_n(&g_saved_at, __ATOMIC_RELAXED)) {
            VLOG("prewarm: saving pipeline cache (%u pipelines made)", (unsigned)atomic_load(&g_pw_made));
            vka_pso_save(2);
        }
        if (atomic_load(&g_pw_pending_layer)) VLOG("prewarm: %u records kept pending shader translation", atomic_load(&g_pw_pending_layer));
        if (atomic_load(&g_pw_deferred)) VLOG("prewarm: %u possible upscaler pipelines deferred to dispatch", atomic_load(&g_pw_deferred));
        VLOG("prewarm: %u of %u pipeline keys in %.1f s on %d threads: %u new pipeline requests, %u reused in this process, %u dropped (shaders no longer in the library, another device's keys); the frame path waited %.0f ms for them; "
             "threads waited %.1f s for memory (DM_VK_PREWARM_MEM_MB), %.1f s for a long compile (DM_VK_PREWARM_HEAVY_MS); %u left out (a compile that did not finish before)",
             (unsigned)(atomic_load(&g_pw_made) + atomic_load(&g_pw_had) + atomic_load(&g_pw_bad)), n - g_pw_filtered, (now_ns() - g_pw_t0) / 1e9, g_pw_threads, (unsigned)atomic_load(&g_pw_made),
             (unsigned)atomic_load(&g_pw_had), (unsigned)atomic_load(&g_pw_bad), atomic_load(&g_pw_wait_ns) / 1e6, atomic_load(&g_pw_memwait_ns) / 1e9,
             atomic_load(&g_pw_heavywait_ns) / 1e9, (unsigned)atomic_load(&g_pw_unf));
        { int ok = 0;   // the compiler's freed heap back to the system (scudo keeps it otherwise; ~100 MiB on the PowerVR after a cold prewarm, 02.12.)
#if defined(M_PURGE_ALL)
          ok = mallopt(M_PURGE_ALL, 0);
#elif defined(M_PURGE)
          ok = mallopt(M_PURGE, 0);
#endif
          VLOG("prewarm: freed heap given back to the system (mallopt purge): %s", ok ? "done" : "not available"); }
        vka_pso_save(1);   // at once: a run stopped soon after a long prewarm (a cold cache took 97 s on the PowerVR) otherwise kept only the last 20 s save, and the next start compiled again
    }
    return NULL;
}
// DM_VK_PREWARM threads (default 4, at most 4; 2 before 2026-11-08). With the pipeline cache warm a key costs a few milliseconds (297 in 0.1 s on 2 threads); with it
// cold each is a compile of 60-100 ms, some vertex and mesh ones 2-9 s on Qualcomm's compiler, and Ocarina of Time's title scene alone needs about 130, so the list is
// done before the game's first 3D frame only on more threads. They run at nice 10, under the game's threads.
// Older Qualcomm drivers retain large allocations per pipeline. A matching
// cache can prepare a bounded set of local graphics records. Explicit worker counts keep their meaning.
static void pw_start(void) {
    int reserve = VKA_ENV("DM_VK_PREWARM_MEM_MB", VKPG_MEM_FREE_MB);
    g_pw_reserve = reserve > 0 ? (unsigned)reserve : 0;
    int nt = VKA_ENV("DM_VK_PREWARM", V.qcom_old ? (g_repeat_keys ? 1 : 0) : 4);
    if (nt > 0 && dm_vk_graphics_count && g_pw_load && !V.qcom_old && !g_repeat_keys && gpl_on() && !vka_classic_rp() &&
        VKA_ENV("DM_VK_PREWARM_SEED", 1) && VKA_ENV("DM_VK_PREPARE", 1)) {
        int limit = VKA_ENV("DM_VK_PREWARM_GRAPHICS", 256);
        int max = VKA_ENV("DM_VK_PREWARM_MAX", 8192);
        g_pair_ms = VKA_ENV("DM_VK_PREWARM_GRAPHICS_MS", 3000);
        if (limit > 0 && g_pair_ms > 0 && max > 0 && (unsigned)max > g_pw_load_n) {
            g_pair_limit = (unsigned)limit < dm_vk_graphics_count ? (unsigned)limit : (unsigned)dm_vk_graphics_count;
            if (g_pair_limit > max - g_pw_load_n) g_pair_limit = max - g_pw_load_n;
        }
    }
    if (nt <= 0 || (!g_pw_load_n && !g_pair_limit)) {
        if (g_pw_load_n) VLOG("prewarm: off (%s): %u keys not made ahead", getenv("DM_VK_PREWARM") ? "DM_VK_PREWARM=0" : "no eligible repeat budget", g_pw_load_n);
        return;
    }
    if (g_pair_limit && g_pw_load_n) {
        g_covered = calloc(g_pw_load_n, sizeof *g_covered);
        if (!g_covered) g_pair_limit = 0;
    }
    if (!g_pw_load_n) nt = 1;   // shader-only preparation has one worker
    if (nt > 4) nt = 4;
    heavy_load();   // the shaders earlier runs found long on this driver (build_end)
    g_pw_order = g_pw_load_n && !g_repeat_keys && VKA_ENV("DM_VK_PREWARM_ORDER", 1) != 0;
    g_pw_heavy_lanes = VKA_ENV("DM_VK_PREWARM_HEAVY_LANES", 1);
    if (g_pw_heavy_lanes < 1) g_pw_heavy_lanes = 1;
    if (g_pw_order) {
        uint32_t max = (uint32_t)VKA_ENV("DM_VK_PREWARM_MAX", 8192);
        if (!vkpo_init(&g_pw_q, g_pw_load, g_pw_load_n, max, 1, g_pw_heavy_lanes, pso_heavy_ns())) {   // no memory for the queue: the list's own order
            VRED("prewarm order: no memory for the queue of %u keys; prewarm keeps the list's order", g_pw_load_n); g_pw_order = 0;
        } else {
            g_pw_filtered = vkpr_filter(&g_pw_q, g_pw_load, !V.vin_dyn, V.memu);
            if (g_pw_filtered) VLOG("prewarm: %u records for other vertex input or mesh modes left out before scheduling", g_pw_filtered);
            uint32_t matched = vkpr_order(&g_pw_q, g_pw_load, g_prior);
            if (g_pw_import_start && g_pw_import_start < g_pw_load_len && !VKA_ENV("DM_VK_CS_ASYNC", 0))
                vkpo_imports(&g_pw_q, g_pw_import_start);
            if (g_prior) {
                if (g_repeat_cache && g_pair_limit) {
                    int budget = vkpr_prediction_ms(matched, g_prior->header.n);
                    vkpr_feedback feedback = vkpr_read_feedback(g_prior);
                    if (vkpr_low_reuse(feedback, matched, g_prior->header.n)) {
                        char override[32];
                        g_pair_probe = 1;
                        budget = feedback.used ? 300 : 75;
                        if (!vka_env_str("DM_VK_PREWARM_GRAPHICS", override, sizeof override) && g_pair_limit > 16)
                            g_pair_limit = 16;
                    }
                    g_pair_ms = VKA_ENV("DM_VK_PREWARM_GRAPHICS_MS", budget);
                }
                VLOG("prewarm: %u exact graphics records ranked from %u previous observations, prediction budget %d ms",
                     matched, g_prior->header.n, g_pair_limit ? g_pair_ms : 0);
            }
        }
    }
    pthread_mutex_lock(&g_pw_qmu);
    g_pw_t0 = now_ns(); g_pw_threads = 0;
    if (!g_repeat_keys && VKA_ENV("DM_VK_PREPARE", 1)) { g_prep_ran = 1; atomic_store(&g_gate_t, 0); atomic_store(&g_prep, 1); }   // (the hold itself: prep_wait)
    // The thread refreshing the gate publishes its timestamp before reading
    // /proc. Sample before workers race to admit the first job, or another
    // worker can compile against the initial unknown map count.
    if (!pso_overlap()) gate_slots();
    for (int i = 0; i < nt; i++) { pthread_t th; if (!vka_compiler_thread(&th, pw_main, NULL)) { pthread_detach(th); g_pw_threads++; } }
    if (!g_pw_threads && g_pw_order) vkpo_free(&g_pw_q);
    pthread_mutex_unlock(&g_pw_qmu);
    if (!g_pw_threads) { free(g_covered); g_covered = NULL; prep_end("no prewarm thread left to wait for"); }
    if (g_repeat_keys) VLOG("prewarm: repeat cache, up to %u compatible local graphics records, one worker, %u MiB reserve", g_repeat_keys, VKPG_REPEAT_RESERVE_MB);
    else if (g_pw_order) VLOG("prewarm: %u pipeline keys of earlier runs made ahead on %d background threads (graphics first, %d heavy compute lane%s; DM_VK_PREWARM=0 off, DM_VK_PREWARM_ORDER=0 off)",
                         g_pw_load_n, g_pw_threads, g_pw_heavy_lanes, g_pw_heavy_lanes == 1 ? "" : "s");
    else VLOG("prewarm: %u pipeline keys of earlier runs made ahead on %d background threads (DM_VK_PREWARM=0 off)", g_pw_load_n, g_pw_threads);
}
// The game's first memory pool: the device is there and its modules are loaded, but the first pipeline is seconds away. The prewarm threads start now, on a thread of
// their own (the pipeline cache and the shader library are read first). Not on Qualcomm drivers that prewarm nothing by default, nor without the hold (DM_VK_PREPARE=0)
static void *ahead_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-ahead"); vka_fp_host("vk-ahead");
    pc_open();
    return NULL;
}
void vka_pso_ahead(void) {
    static _Atomic int once;
    if (atomic_load(&once) || !vka_ok() || atomic_exchange(&once, 1)) return;
    if (V.qcom_old || !VKA_ENV("DM_VK_PREPARE_AHEAD", 1) || !VKA_ENV("DM_VK_PREPARE", 1) || VKA_ENV("DM_VK_PREWARM", 4) <= 0) return;
    pthread_t th;
    if (!vka_compiler_thread(&th, ahead_main, NULL)) pthread_detach(th);   // (else the first pipeline starts them, as before)
}

// ---------- Graphics pipelines: the lookup ----------
// The entry of a key, made by this thread when no one has it (made = 1). A key another thread is making (busy): the frame path waits for it (the time goes to the [longframe]
// line's prewarm wait), a prewarm thread goes on to its next key
// The frame path waits for another thread making the same key (caller holds g_mu). A prewarm thread runs at nice 10, under the game's threads, so the frame waited for a
// low-priority build (a priority inversion, worse than making it itself): that thread is raised to the waiter's priority for the rest of its build (pw_main puts itself back
// at nice 10 before its next key)
static void busy_wait(gval *g) {
    uint64_t t0 = now_ns();
    if (g->tid > 0) { errno = 0; int me = getpriority(PRIO_PROCESS, 0); if (!(me == -1 && errno)) setpriority(PRIO_PROCESS, (id_t)g->tid, me); }   // (an asynchronous thread's too: as_main sets tid)
    while (g->busy) pthread_cond_wait(&g_busy_cv, &g_mu);
    atomic_fetch_add(&g_pw_wait_ns, now_ns() - t0);
}
// DM_VK_PSO_ASYNC=N (restart; default 0 = off): a stopgap for frame-path pipelines on slow compilers (Turnip on the Adreno 740 made Donkey Kong Bananza's fragment shader
// libraries in 77-213 ms, 96 pipelines and 13.7 s of frame waits in 40 s of wall punching). The frame path still makes the cache-only try (a fraction of a millisecond when
// the pipeline cache has it); on a miss the entry is made on one of N background threads (at most 4) and its draws are skipped until it is there, as Eden's asynchronous
// shaders do. A skipped draw is missing from that frame only where the game draws its targets again every frame; a pass into a target the game drew in neither of the two
// frames before (one it draws once and keeps: Unreal Engine 5's colour grading volume, whose skipped draw left Orbitals' menus black) waits for its pipeline instead
// (vka_pso_redrawn, vka_draw.c pass_redrawn; counted as "waited"). Mesh pipelines are still made on the frame path; compute pipelines go through the same queue
// (DM_VK_CS_ASYNC, cs_obtain). Open: the cause, slow library compiles on Turnip, is not addressed. cs: a compute job (sh[5] its shader, g an entry of g_cs; len, k unused)
int vka_pso_redrawn = 1;
static _Atomic uint64_t g_as_joined;   // draws joined from shader parts already made (DM_VK_PSO_JOIN)
static _Atomic uint64_t g_as_kept;   // frame-path builds for passes whose targets are not drawn every frame
typedef struct as_job { struct as_job *next; gval *g; size_t len; vka_shader *sh[VKA_NSTAGE]; vka_layout lay; vka_gkey k; uint64_t t0, cost; int cs, wait; uint64_t umask, smask; } as_job;   // umask, smask: a compute job's retyped images (cs_obtain); wait: a required draw needs it
static as_job *g_as_head, **g_as_tail = &g_as_head; static pthread_mutex_t g_as_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_as_cv = PTHREAD_COND_INITIALIZER;
static _Atomic uint64_t g_as_queued, g_as_made, g_as_skips, g_as_ns, g_as_lat_max_ns; static _Atomic int g_as_depth, g_as_depth_max;
static _Atomic int g_csw_busy, g_psow_busy;   // compiles a dispatch (DM_VK_CS_WAIT_MS, csw_wait) or a draw (DM_VK_PSO_WAIT_MS, psow_wait) waits for, on their own threads
static _Atomic uint64_t g_csw_n, g_csw_late, g_csw_ns;   // dispatches that waited, those whose pipeline was not made in time, the frame's time waiting
static _Atomic uint64_t g_gw_n, g_gw_late, g_gw_ns;   // draws that waited for their background pipeline (DM_VK_PSO_WAIT_MS, gfx_wait), those still skipped, the time
static _Atomic uint64_t g_psow_n, g_psow_late, g_psow_ns;   // graphics pipelines a draw waited for, those not made in time, the frame's time waiting
// The frame's wait budget (DM_VK_PSO_WAIT_FRAME_MS, live, 100; 0 = none; vkpg_wait_budget): 100 ms kept Fast Fusion's race-open frame at stock (1.12 s against 1.09 s;
// 0 waited up to 209-224 ms a frame) and Ocarina of Time's fresh-cache pace (38-40 ms a frame), Odin 3, Qualcomm's driver, 2026-11-24. The frame (vka_frame) the waits are counted for, their time in it, the most one frame waited,
// and the draws that would have waited but found the frame's budget spent (skipped, their pipeline queued)
static pthread_mutex_t g_fw_mu = PTHREAD_MUTEX_INITIALIZER; static uint64_t g_fw_frame, g_fw_ns, g_fw_max_ns, g_fw_cut;
uint64_t vka_frame(void);
static uint64_t gfx_clock(void) {
    return V.qcom_old ? vka_exec_frame() : atomic_load_explicit(&g_pso_epoch, memory_order_relaxed);
}
static int psow_budget(int wms) {
    pthread_mutex_lock(&g_fw_mu);
    uint64_t f = vka_frame(); if (f != g_fw_frame) { g_fw_frame = f; g_fw_ns = 0; }
    int ms = vkpg_wait_budget(g_fw_ns, VKA_ENV("DM_VK_PSO_WAIT_FRAME_MS", 100), wms);
    if (!ms && wms > 0) g_fw_cut++;
    pthread_mutex_unlock(&g_fw_mu);
    return ms;
}
static void psow_spent(uint64_t dt) {
    pthread_mutex_lock(&g_fw_mu);
    uint64_t f = vka_frame(); if (f != g_fw_frame) { g_fw_frame = f; g_fw_ns = 0; }
    g_fw_ns += dt; if (g_fw_ns > g_fw_max_ns) g_fw_max_ns = g_fw_ns;
    pthread_mutex_unlock(&g_fw_mu);
}
static _Atomic uint64_t g_warm_t0, g_warm_n0, g_warm_late0, g_warm_ns0, g_warm_skip0;
static void warm_tick(uint64_t t) {
    uint64_t t0 = atomic_load_explicit(&g_warm_t0, memory_order_relaxed);
    if (!t0) {
        uint64_t z = 0;
        if (atomic_compare_exchange_strong(&g_warm_t0, &z, t)) {
            atomic_store(&g_warm_n0, atomic_load(&g_psow_n)); atomic_store(&g_warm_late0, atomic_load(&g_psow_late));
            atomic_store(&g_warm_ns0, atomic_load(&g_psow_ns)); atomic_store(&g_warm_skip0, atomic_load(&g_as_skips));
        }
        return;
    }
    if (t - t0 < 1000000000ull || !atomic_compare_exchange_strong(&g_warm_t0, &t0, t)) return;
    uint64_t wn = atomic_load(&g_psow_n), wl = atomic_load(&g_psow_late), wns = atomic_load(&g_psow_ns), sk = atomic_load(&g_as_skips);
    uint64_t dn = wn - atomic_exchange(&g_warm_n0, wn), dl = wl - atomic_exchange(&g_warm_late0, wl);
    uint64_t dns = wns - atomic_exchange(&g_warm_ns0, wns), dsk = sk - atomic_exchange(&g_warm_skip0, sk);
    if (dn || dsk)
        VLOG("pipeline warmup (last %.1f s): %llu pipelines waited (%llu made in time, %llu timed out, %.0f ms waiting), %llu draws skipped waiting (%d queued in background)",
             (t - t0) / 1e9, (unsigned long long)dn, (unsigned long long)(dn >= dl ? dn - dl : 0), (unsigned long long)dl, dns / 1e6,
             (unsigned long long)dsk, atomic_load(&g_as_depth));
}
// The queue's order (vka_psogate.h vkpg_take_oldest): the job of least predicted cost first, the oldest in its turn. DM_VK_PSO_ORDER=0 (restart): arrival order, as
// before 2026-11-11. DM_VK_PSO_FAIR_MS (restart, 2000; 0 never): how long the oldest job waits before it takes turns with the cheapest. Under g_as_mu: g_as_credit (ns)
static int g_as_order = -1; static uint64_t g_as_fair_ns; static int64_t g_as_credit; static uint64_t g_as_cheap_n, g_as_old_n, g_as_lat_cheap_ns, g_as_lat_old_ns;
// A job's predicted cost: the SPIR-V bytes of its stages (a library part's compile on Turnip grew with them: ~25-170 ms under 70 KB, 1.6-3.8 s for the market's
// shaders of 88-130 KB), a shader in the .heavy list (it took DM_VK_PREWARM_HEAVY_MS or more before) counted as 64 MiB more, so after every unknown one
static uint64_t as_cost(vka_shader *const sh[VKA_NSTAGE]) {
    uint64_t c = 0;
    for (int i = 0; i < VKA_NSTAGE; i++) {   // every stage: a mesh pipeline's task and mesh shaders (6, 7) too
        const vka_shader *s = sh[i]; if (!s) continue;
        const dmsh_vk_module *m = s->lib && s->e ? vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE) : NULL;
        c += m ? m->size : 65536;
        if (heavy_has(s->key)) c += 64ull << 20;
    }
    return c;
}
static void gfx_build(gval *g, size_t len, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int prewarm, int async, uint64_t t_make);
static void cs_build(gval *g, vka_shader *cs, const vka_layout *lay, VkShaderModule csm, uint64_t umask, uint64_t smask, int prewarm, int async);
static void *as_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-psoasync"); vka_fp_host("vk-psoasync");
    setpriority(PRIO_PROCESS, 0, 10);   // under the game's threads, as the prewarm threads: no frame waits for these builds (their draws are skipped instead)
    for (;;) {
        pause_point();
        pthread_mutex_lock(&g_as_mu);
        while (!g_as_head) pthread_cond_wait(&g_as_cv, &g_as_mu);
        // Required draws' jobs (wait = 1) before disposable ones; within that tier, the oldest in its turn, else the cheapest (first of least cost: arrival order among equals)
        int want_w = 0;
        for (as_job *q = g_as_head; q; q = q->next) if (q->wait) { want_w = 1; break; }
        as_job **pp = &g_as_head;
        if (want_w) while (*pp && !(*pp)->wait) pp = &(*pp)->next;
        as_job **tier_head = pp; int oldest = 1;
        if (g_as_order && *tier_head && !vkpg_take_oldest(now_ns() - (*tier_head)->t0, g_as_fair_ns, g_as_credit)) {
            for (as_job **q = tier_head; *q; q = &(*q)->next) if ((!want_w || (*q)->wait) && (*q)->cost < (*pp)->cost) pp = q;
            oldest = pp == tier_head;   // (the cheapest is the oldest in its tier: counted as an oldest pick)
        }
        as_job *j = *pp; *pp = j->next;
        if (g_as_tail == &j->next) g_as_tail = pp;
        pthread_mutex_unlock(&g_as_mu);
        const vka_shader *pre = j->cs ? j->sh[5] : j->sh[7] ? j->sh[7] : j->sh[0];
        uint64_t key = pre ? pre->key : (j->sh[1] ? j->sh[1]->key : 0);
        int tok = gate_enter(1, gate_heavy(pre, j->cs ? NULL : j->sh[1]));   // the frame's: its draws (dispatches) are skipped until it is made, so it goes before the speculative ones
        gate_hold(tok, key, 1);
        uint64_t t0 = now_ns();
        setpriority(PRIO_PROCESS, 0, 10);   // back under the game's threads if a waiting draw raised it (gfx_wait)
        if (!j->cs) { pthread_mutex_lock(&g_mu); j->g->tid = gettid(); pthread_mutex_unlock(&g_mu); }   // (for gfx_wait; pw stays 0, so busy_wait leaves it)
        if (j->cs) cs_build(j->g, j->sh[5], &j->lay, j->umask | j->smask ? vka_shader_img_module(j->sh[5], j->umask, j->smask) : vka_shader_cs_module(j->sh[5]), j->umask, j->smask, 0, 1);
        else gfx_build(j->g, j->len, j->sh, &j->lay, &j->k, 0, 1, j->t0);
        gate_leave(tok);
        uint64_t t1 = now_ns(), lat = t1 - j->t0, cur = atomic_load(&g_as_lat_max_ns);
        while (lat > cur && !atomic_compare_exchange_weak(&g_as_lat_max_ns, &cur, lat)) {}
        pthread_mutex_lock(&g_as_mu);
        if (oldest) { g_as_credit -= (int64_t)(t1 - t0); g_as_old_n++; g_as_lat_old_ns += lat; } else { g_as_credit += (int64_t)(t1 - t0); g_as_cheap_n++; g_as_lat_cheap_ns += lat; }
        if (g_as_credit > (int64_t)g_as_fair_ns) g_as_credit = (int64_t)g_as_fair_ns;   // (cheap time saved up while nothing was old does not buy a run of oldest picks later)
        pthread_mutex_unlock(&g_as_mu);
        atomic_fetch_add(&g_as_ns, t1 - t0); atomic_fetch_add(&g_as_made, 1); atomic_fetch_sub(&g_as_depth, 1);
        free(j);
    }
    return NULL;
}
static int g_as_n;
static void as_start(void) {
    int v = VKA_ENV("DM_VK_PSO_ASYNC", 0); v = v < 0 ? 0 : v > 4 ? 4 : v;
    g_as_order = VKA_ENV("DM_VK_PSO_ORDER", 1) != 0; { int f = VKA_ENV("DM_VK_PSO_FAIR_MS", 2000); g_as_fair_ns = f > 0 ? (uint64_t)f * 1000000ull : (uint64_t)INT64_MAX; }   // (0: the oldest never takes a turn)
    for (int i = 0; i < v; i++) { pthread_t th; if (!vka_compiler_thread(&th, as_main, NULL)) { pthread_detach(th); g_as_n++; } }
    if (v) VLOG("asynchronous pipelines: %d of %d background threads (DM_VK_PSO_ASYNC): a pipeline the cache lacks is made off the frame path and its draws are skipped until then", g_as_n, v);
}
static int as_threads(void) { static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, as_start); return g_as_n; }
// DM_VK_PSO_STEAL (default 1; 0 = wait as before): a frame path that must have a pipeline an asynchronous job of an earlier draw holds (busy from as_queue on) takes the job
// out of the queue when no thread has started it and makes it itself. Before, busy_wait waited for the whole queue ahead of it at nice 10 with no priority raise: Ocarina
// sammel5 (09.12.) froze 2-12 s six times (replay recording = whole frame, waited for prewarm 1.8-12.1 s; the prewarm was long done, the queue held 1-6 s compute compiles).
// Caller holds g_mu (g_mu before g_as_mu: as_main never takes g_mu with g_as_mu held). A job already running is waited for, its thread raised (busy_wait)
static as_job *as_steal(gval *g) {
    if (!VKA_ENV("DM_VK_PSO_STEAL", 1)) return NULL;
    pthread_mutex_lock(&g_as_mu);
    as_job **pp = &g_as_head;
    while (*pp && (*pp)->g != g) pp = &(*pp)->next;
    as_job *j = *pp;
    if (j) { *pp = j->next; if (g_as_tail == &j->next) g_as_tail = pp; }
    pthread_mutex_unlock(&g_as_mu);
    if (j) { atomic_fetch_sub(&g_as_depth, 1); static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("asynchronous pipeline job taken back onto the frame path: a draw or dispatch must have it and no thread had started it (DM_VK_PSO_STEAL)"); }
    return j;
}
static void as_queue(gval *g, size_t len, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, uint64_t t0, int wait) {
    as_job *j = malloc(sizeof *j);
    if (!j) { gfx_build(g, len, sh, lay, k, 0, 0, t0); return; }
    j->next = NULL; j->g = g; j->len = len; memcpy(j->sh, sh, sizeof j->sh); j->lay = *lay; j->k = *k; j->t0 = t0; j->cost = as_cost(sh); j->cs = 0; j->wait = wait != 0;
    int d = atomic_fetch_add(&g_as_depth, 1) + 1, m = atomic_load(&g_as_depth_max);
    while (d > m && !atomic_compare_exchange_weak(&g_as_depth_max, &m, d)) {}
    atomic_fetch_add(&g_as_queued, 1);
    pthread_mutex_lock(&g_as_mu); *g_as_tail = j; g_as_tail = &j->next; pthread_cond_signal(&g_as_cv); pthread_mutex_unlock(&g_as_mu);
}
// DM_VK_PSO_WAIT_MS (live; default 200, 0 on Imagination's driver; 0 = no wait: every missing graphics pipeline is queued and its draws skipped, as before): with DM_VK_PSO_ASYNC, a draw whose
// outputs later passes or frames depend on (vkpg_draw_waits: shader memory writes, rasterizer discard, depth/stencil writes, multiple colour targets, small offscreen
// targets, opaque colour writes, layers without a depth test) waits up to this long for its pipeline before it is skipped. On a fresh pipeline cache, skipping the lit opaque geometry in Ocarina of
// Time's main pass left the full-screen sky and fog exposed as a white veil for ~20-30 s while ~200 graphics pipelines drained through the background threads (50-185 ms
// each on Qualcomm's compiler, plus a few 1.4-2.2 s ones). Up to gate_slots() waited compiles may be in flight at once (one on Turnip or with RAM saver Strong, up to 4
// elsewhere), so a multi-second compile that times out and finishes in the background does not keep the normal 50-185 ms ones after it from waiting. Logged once per
// pipeline when a draw waits instead of skipping, plus a per-second summary line while warming (warm_tick)
typedef struct { gval *g; size_t len; vka_shader *sh[VKA_NSTAGE]; vka_layout lay; vka_gkey k; uint64_t t_make; int late; _Atomic int refs; } psow_job;
static void psow_put(psow_job *j) { if (atomic_fetch_sub(&j->refs, 1) == 1) free(j); }
static void *psow_main(void *a) {
    psow_job *j = a;
    pthread_setname_np(pthread_self(), "vk-psowait"); vka_fp_host("vk-psowait");
    gfx_build(j->g, j->len, j->sh, &j->lay, &j->k, 0, 1, j->t_make);   // (async: its time is not counted twice in g_create_ns; psow_wait counts the wait)
    pthread_mutex_lock(&g_mu); int late = j->late; pthread_mutex_unlock(&g_mu);
    if (late) atomic_fetch_sub(&g_psow_busy, 1);
    psow_put(j);
    return NULL;
}
static void psow_log(vka_shader *const sh[VKA_NSTAGE], int wait_why, int done, uint64_t dt_ns, int ms) {
    const vka_shader *pre = sh[7] ? sh[7] : sh[0];
    uint64_t vk = pre ? pre->key : 0, fk = sh[1] ? sh[1]->key : 0;
    if (done)
        VLOG("graphics pipeline (%s %016llx fragment %016llx) made in %.0f ms while its draw waited (%s; DM_VK_PSO_WAIT_MS)",
             sh[7] ? "mesh" : "vertex", (unsigned long long)vk, (unsigned long long)fk, dt_ns / 1e6, vkpg_wait_why(wait_why));
    else
        VLOG("graphics pipeline (%s %016llx fragment %016llx) not made in %d ms while its draw waited (%s; DM_VK_PSO_WAIT_MS): its draws are skipped until it is",
             sh[7] ? "mesh" : "vertex", (unsigned long long)vk, (unsigned long long)fk, ms, vkpg_wait_why(wait_why));
    warm_tick(now_ns());
}
static int psow_wait(gval *g, size_t len, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, uint64_t t_make, int ms, int wait_why) {
    int cur = atomic_load(&g_psow_busy);
    for (;;) {
        int cap = gate_slots();
        if (cur >= cap) return -1;
        if (atomic_compare_exchange_weak(&g_psow_busy, &cur, cur + 1)) break;
    }
    psow_job *j = malloc(sizeof *j);
    if (!j) { atomic_fetch_sub(&g_psow_busy, 1); return -1; }
    j->g = g; j->len = len; memcpy(j->sh, sh, sizeof j->sh); j->lay = *lay; j->k = *k; j->t_make = t_make; j->late = 0; j->refs = 2;
    uint64_t t0 = now_ns();
    pthread_t th;
    if (vka_compiler_thread(&th, psow_main, j)) { free(j); atomic_fetch_sub(&g_psow_busy, 1); return -1; }
    pthread_detach(th);
    struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
    uint64_t ns = (uint64_t)dl.tv_nsec + (uint64_t)ms * 1000000ull;
    dl.tv_sec += (time_t)(ns / 1000000000ull); dl.tv_nsec = (long)(ns % 1000000000ull);
    pthread_mutex_lock(&g_mu);
    while (__atomic_load_n(&g->busy, __ATOMIC_ACQUIRE)) if (pthread_cond_timedwait(&g_busy_cv, &g_mu, &dl)) break;
    int done = !__atomic_load_n(&g->busy, __ATOMIC_ACQUIRE);
    if (!done) j->late = 1;
    uint64_t dt = now_ns() - t0;
    g_create_ns += dt;
    pthread_mutex_unlock(&g_mu);
    if (done) atomic_fetch_sub(&g_psow_busy, 1);
    psow_put(j);
    atomic_fetch_add(&g_psow_n, 1); atomic_fetch_add(&g_psow_ns, dt); psow_spent(dt);
    if (!done) atomic_fetch_add(&g_psow_late, 1);
    psow_log(sh, wait_why, done, dt, ms);
    return done;
}
void vka_pso_async_line(char *out, size_t n) {
    if (!n) return;
    out[0] = 0;
    if (as_threads() <= 0) return;
    pthread_mutex_lock(&g_as_mu);
    uint64_t cn = g_as_cheap_n, on = g_as_old_n; double cl = cn ? g_as_lat_cheap_ns / 1e6 / cn : 0.0, ol = on ? g_as_lat_old_ns / 1e6 / on : 0.0;
    pthread_mutex_unlock(&g_as_mu);
    pthread_mutex_lock(&g_fw_mu); double fwmax = g_fw_max_ns / 1e6; unsigned long long fwcut = (unsigned long long)g_fw_cut; pthread_mutex_unlock(&g_fw_mu);
    snprintf(out, n, "asynchronous: %llu queued, %llu made (%.0f ms in all, longest wait from the miss %.0f ms), deepest queue %d, draws skipped waiting %llu (%llu draws waited up to DM_VK_PSO_WAIT_MS, %llu of them skipped after all, %.0f ms in all), "
             "%llu made on the frame path for targets not drawn every frame; "
             "background compiles %d at once (%s), their gate held the frame's %.0f ms and the speculative ones %.0f ms; "
             "taken %s: %llu cheapest (mean wait %.0f ms), %llu oldest (mean wait %.0f ms); "
             "graphics draws that waited for their pipeline %llu, %llu of them not made in time, %.0f ms in all (DM_VK_PSO_WAIT_MS), at most %.0f ms in one frame, %llu skipped for the frame's budget (DM_VK_PSO_WAIT_FRAME_MS); "
             "compute dispatches that waited for their pipeline %llu, %llu of them not made in time, %.0f ms in all (DM_VK_CS_WAIT_MS); %llu draws joined at once from parts already made (DM_VK_PSO_JOIN)",
             (unsigned long long)atomic_load(&g_as_queued), (unsigned long long)atomic_load(&g_as_made), atomic_load(&g_as_ns) / 1e6, atomic_load(&g_as_lat_max_ns) / 1e6,
             atomic_load(&g_as_depth_max), (unsigned long long)atomic_load(&g_as_skips),
             (unsigned long long)atomic_load(&g_gw_n), (unsigned long long)atomic_load(&g_gw_late), atomic_load(&g_gw_ns) / 1e6, (unsigned long long)atomic_load(&g_as_kept), atomic_load(&g_gate_slots), pso_overlap() ? "ungated: DM_VK_PREWARM_OVERLAP=1" : "by memory, DM_VK_PSO_SLOTS",
             atomic_load(&g_gate_frame_wait_ns) / 1e6, atomic_load(&g_gate_spec_wait_ns) / 1e6,
             g_as_order ? "least cost first, the oldest in turn (DM_VK_PSO_ORDER)" : "in arrival order (DM_VK_PSO_ORDER=0)",
             (unsigned long long)cn, cl, (unsigned long long)on, ol,
             (unsigned long long)atomic_load(&g_psow_n), (unsigned long long)atomic_load(&g_psow_late), atomic_load(&g_psow_ns) / 1e6, fwmax, fwcut,
             (unsigned long long)atomic_load(&g_csw_n), (unsigned long long)atomic_load(&g_csw_late), atomic_load(&g_csw_ns) / 1e6, (unsigned long long)atomic_load(&g_as_joined));
}
static int gfx_must_wait(int wait_why) {
    return !vka_pso_redrawn || (wait_why && !VKA_ENV("DM_VK_PSO_DROP", 0));
}
static gval *gfx_obtain(const gkey_full *fk, uint64_t h, size_t len, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int prewarm, int wait_why, int *made) {
    *made = 0;
    int async = !prewarm && !sh[7] && as_threads() > 0, kept = async && !vka_pso_redrawn;
    if (async && gfx_must_wait(wait_why)) async = 0;   // (upstream) a pass the game keeps, or a draw with a reason to wait unless DM_VK_PSO_DROP=1: made at once
    int wms = async && wait_why ? VKA_ENV("DM_VK_PSO_WAIT_MS", vka_pvr_tuned() ? 0 : 200) : 0;   // 0 on PowerVR: a stalled draw would add to the hitches when turning (merge 01.12., unmeasured there)
    // M41 DM_VK_PSO_WAIT_SCENE_MS (live, default 150; 0 = only DM_VK_PSO_WAIT_MS): a draw that writes the opaque scene (several colour targets = the G-buffer, depth/stencil,
    // opaque colour) waits at least this long, within the frame budget (DM_VK_PSO_WAIT_FRAME_MS): skipped, it leaves a hole in the ground showing sky or fog until its
    // pipeline is made (Ocarina M40 02.12.: G-buffer pipelines d9fa65f9/876321da/aef871df not made in 30 ms, 250 draws skipped; holes that come and go). A one-off wait beats a hole
    if (async && (wait_why == VKPG_WAIT_MRT || wait_why == VKPG_WAIT_DS || wait_why == VKPG_WAIT_OPAQUE)) { int sw = VKA_ENV("DM_VK_PSO_WAIT_SCENE_MS", 150); if (sw > wms) wms = sw; }
    pthread_mutex_lock(&g_mu);
    gval *g = km_get(&g_gfx, fk, h);
    if (g && g->released) {   // (vka_pso_release_unused) prewarm leaves it; a draw makes it again here, on the frame path: the pipeline cache holds it, a fraction of a millisecond
        if (prewarm) { pthread_mutex_unlock(&g_mu); return NULL; }
        g->released = 0; g->drawn = 1; atomic_store_explicit(&g->used, gfx_clock(), memory_order_relaxed); g->busy = 1; g->pw = 0; g->tid = 0; g_rel_back++;
        pthread_mutex_unlock(&g_mu);
        gfx_build(g, len, sh, lay, k, 0, 0, now_ns());
        *made = 1;
        return g;
    }
    if (g && !prewarm) g->drawn = 1;
    // A pressure eviction must not turn a previously ready draw into a skipped draw.
    if (g && g->evicted && !prewarm) g->rebuilt = 1;
    if (g && g->evicted && V.qcom_old && !prewarm) {
        async = 0;
        atomic_fetch_add(&g_rebuilds, 1);
        if (g->large) atomic_fetch_add(&g_rebuild_large, 1);
        if (g->critical) atomic_fetch_add(&g_rebuild_critical, 1);
        if (vkpg_pipeline_age(gfx_clock(), g->retired_at, 1) <= 8) atomic_fetch_add(&g_rebuild_soon, 1);
    }
    if (g && g->evicted && prewarm) { pthread_mutex_unlock(&g_mu); return NULL; }
    if (g && !g->evicted) {
        if (!prewarm && g->busy) {
            g->request_start = now_ns();
            if (g->pw && !g->activity) g->late = 1;
        }
        if (g->busy && prewarm) { pthread_mutex_unlock(&g_mu); return NULL; }
        if (g->busy && kept) atomic_fetch_add(&g_as_kept, 1);
        if (g->busy && async) {
            if (wms > 0 && !g->waited && atomic_load(&g_psow_busy) < gate_slots() && (wms = psow_budget(wms)) > 0) {
                __atomic_store_n(&g->waited, 1, __ATOMIC_RELEASE);
                if (g->pw && g->tid > 0) { errno = 0; int me = getpriority(PRIO_PROCESS, 0); if (!(me == -1 && errno)) setpriority(PRIO_PROCESS, (id_t)g->tid, me); }
                uint64_t t0 = now_ns();
                struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
                uint64_t ns = (uint64_t)dl.tv_nsec + (uint64_t)wms * 1000000ull;
                dl.tv_sec += (time_t)(ns / 1000000000ull); dl.tv_nsec = (long)(ns % 1000000000ull);
                while (__atomic_load_n(&g->busy, __ATOMIC_ACQUIRE)) if (pthread_cond_timedwait(&g_busy_cv, &g_mu, &dl)) break;
                int done = !__atomic_load_n(&g->busy, __ATOMIC_ACQUIRE);
                uint64_t dt = now_ns() - t0;
                g_create_ns += dt;
                if (g->pw) atomic_fetch_add(&g_pw_wait_ns, dt);
                pthread_mutex_unlock(&g_mu);
                atomic_fetch_add(&g_psow_n, 1); atomic_fetch_add(&g_psow_ns, dt); psow_spent(dt);
                if (!done) atomic_fetch_add(&g_psow_late, 1);
                psow_log(sh, wait_why, done, dt, wms);
                return g;
            }
            pthread_mutex_unlock(&g_mu);
            return g;
        }
        as_job *j = g->busy && !g->pw ? as_steal(g) : NULL;
        if (j) { pthread_mutex_unlock(&g_mu); gfx_build(g, j->len, j->sh, &j->lay, &j->k, 0, 0, j->t0); free(j); *made = 1; return g; }
        if (g->busy) busy_wait(g);
        pthread_mutex_unlock(&g_mu);
        return g;
    }
    if (!g) {
        g = calloc(1, sizeof *g);
        if (!g || !km_put(&g_gfx, fk, h, g)) {
            free(g); pthread_mutex_unlock(&g_mu);
            VRED_ONCE("out of host memory while caching a graphics pipeline");
            return NULL;
        }
        if (V.qcom_old) atomic_fetch_add_explicit(&g_gfx_keys, 1, memory_order_relaxed);
    }
    if (g_export_draws) {
        if (!g->evicted) g->sample = &g->first_sample;
        else if (g_rebuild_count < VKPR_MAX) {
            vkpr_sample *next = &g_rebuild_samples[g_rebuild_count++];
            next->previous = g->sample;
            g->sample = next;
        } else g->sample = NULL;
    }
    // A worker can be recording an earlier frame than the producer.
    // Only the replay thread has a submission frame.
    g->created = prewarm && V.qcom_old ? vka_frame() : gfx_clock();
    atomic_store_explicit(&g->used, g->created, memory_order_relaxed);
    __atomic_store_n(&g->evicted, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g->busy, 1, __ATOMIC_RELEASE); g->released = 0; g->drawn = (uint8_t)(prewarm == 0); g->pw = (uint8_t)(prewarm != 0); g->waited = (uint8_t)(wms > 0); g->tid = prewarm ? gettid() : 0;
    pthread_mutex_unlock(&g_mu);
    uint64_t t_make = now_ns();
    if (!prewarm) g->request_start = t_make;
    if (async) {
        pc_open();
        VkPipeline p = VK_NULL_HANDLE; int join = 0;
        pstate *P = malloc(sizeof *P);
        if (P && gpl_on() && pstate_fill(P, sh, lay, k)) {   // (the cache-only try needs pipelineCreationCacheControl, which GPL is on with)
            P->ci.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
            uint64_t t0 = now_ns();
            VkResult r = vk.vkCreateGraphicsPipelines(V.dev, g_pc, 1, &P->ci, NULL, &p);
            uint64_t dns = now_ns() - t0;
            if (r != VK_SUCCESS) p = VK_NULL_HANDLE;
            if (r < 0) vka_rp_refused(P->ci.renderPass, r);   // (a refusal, not VK_PIPELINE_COMPILE_REQUIRED)
            pthread_mutex_lock(&g_mu);
            if (p) { g_ngfx++; g_made++; g_frame_made++; g_probe_hit++; g_create_ms += dns / 1e6; } else { g_probe_miss++; g_probe_miss_ns += dns; }
            g_create_ns += dns;
            pthread_mutex_unlock(&g_mu);
            // DM_VK_PSO_JOIN (live, 1; after Asterwake 2.0.0): both shader parts were made this run for another state (blending, target format), so the draw is joined now, not skipped
            join = !p && VKA_ENV("DM_VK_PSO_JOIN", 1) && parts_made(P, k);
        }
        free(P);
        if (join) { atomic_fetch_add(&g_as_joined, 1); gfx_build(g, len, sh, lay, k, 0, 2, t_make); *made = 1; return g; }
        if (p) {
            pw_note(VKA_PW_GFX, sh, k, (uint32_t)(len - offsetof(gkey_full, k))); pw_explain(VKA_PW_GFX, sh, k, (uint32_t)(len - offsetof(gkey_full, k)), (now_ns() - t_make) / 1e6, 0, " on the frame path");
            pthread_mutex_lock(&g_mu); __atomic_store_n(&g->p, p, __ATOMIC_RELEASE); __atomic_store_n(&g->busy, 0, __ATOMIC_RELEASE); pthread_cond_broadcast(&g_busy_cv); pthread_mutex_unlock(&g_mu);
            *made = 1;
            return g;
        }
        if (wms > 0 && (wms = psow_budget(wms)) > 0 && psow_wait(g, len, sh, lay, k, t_make, wms, wait_why) >= 0) {
            *made = 1;
            return g;
        }
        as_queue(g, len, sh, lay, k, t_make, wait_why != 0);
        *made = 1;
        return g;
    }
    if (kept) atomic_fetch_add(&g_as_kept, 1);
    gfx_build(g, len, sh, lay, k, prewarm, 0, t_make);
    // Evicted handles on these drivers always rebuild synchronously, even
    // when the user has disabled the device-local timing history.
    if (!prewarm && V.qcom_old && g->rebuilt) atomic_fetch_add(&g_rebuild_ns, now_ns() - t_make);
    *made = 1;
    return g;
}
// KGSL reports process totals, so concurrent allocations can skew this
// estimate. Use it only as a preference between idle handles. Some devices
// do not expose this counter to applications.
static uint64_t kgsl_allocated(void) {
    static _Atomic int unavailable;
    if (atomic_load_explicit(&unavailable, memory_order_relaxed)) return 0;
    char path[96], value[48];
    snprintf(path, sizeof path, "/sys/class/kgsl/kgsl/proc/%d/kernel", (int)getpid());
    FILE *f = fopen(path, "r");
    if (!f) { atomic_store_explicit(&unavailable, 1, memory_order_relaxed); return 0; }
    uint64_t bytes = fgets(value, sizeof value, f) ? strtoull(value, NULL, 10) : 0;
    fclose(f);
    return bytes;
}

// A new entry g (busy) made and published. async: a frame-path miss made on a background thread (as_main): linked from parts like the frame path, its time not the frame's;
// 2: the same on the frame path (DM_VK_PSO_JOIN: the cache-only try has just missed)
static void gfx_build(gval *g, size_t len, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int prewarm, int async, uint64_t t_make) {
    pc_open();
    int kind = VKA_PW_GFX; vka_shader *s5[5] = {0};
    if (!prewarm) { pw_slots(sh, s5, &kind); pw_note(kind, s5, k, (uint32_t)(len - offsetof(gkey_full, k))); }   // (noted before full_pipeline's slow-compile save, as cs_build does)
    VkPipeline p = VK_NULL_HANDLE; int linked = 0;
    uint64_t before = V.qcom_old ? kgsl_allocated() : 0;
    uint64_t started = now_ns();
    pstate *P = malloc(sizeof *P);
    if (P && pstate_fill(P, sh, lay, k)) {   // (else logged by vka_shader_module)
        if (async && gpl_on() && !P->mesh) {
            uint64_t t1 = now_ns();
            p = gpl_link(P, k);
            if (p) { uint64_t d = now_ns() - t1; linked = 1; pthread_mutex_lock(&g_mu); g_ngfx++; g_create_ms += d / 1e6; if (async == 2) { g_frame_made++; g_create_ns += d; } pthread_mutex_unlock(&g_mu); }
        }
        else if (!prewarm && !async && gpl_on() && !P->mesh) {   // (a mesh pipeline is made whole: the libraries here are cut for vertex input pipelines)
            // The pipeline cache may already hold the optimized one (made in an earlier run): then it is made at once (a fraction of a millisecond), else linked from parts
            P->ci.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
            uint64_t t0 = now_ns();
            int bs = build_begin("graphics pipeline (cache probe)", 0, 0);
            VkResult r = vk.vkCreateGraphicsPipelines(V.dev, g_pc, 1, &P->ci, NULL, &p);
            build_end(bs);
            P->ci.flags &= ~VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
            if (r < 0) vka_rp_refused(P->ci.renderPass, r);   // (a refusal, not VK_PIPELINE_COMPILE_REQUIRED)
            uint64_t dns = now_ns() - t0;
            if (r == VK_SUCCESS && p) { pthread_mutex_lock(&g_mu); g_ngfx++; g_made++; g_frame_made++; g_probe_hit++; g_create_ms += dns / 1e6; g_create_ns += dns; pthread_mutex_unlock(&g_mu); }
            else {
                // A miss that took long: the driver compiled before answering COMPILE_REQUIRED (the try then costs a compile and saves nothing)
                pthread_mutex_lock(&g_mu); g_probe_miss++; g_probe_miss_ns += dns; g_create_ns += dns; pthread_mutex_unlock(&g_mu);
                p = VK_NULL_HANDLE;
                uint64_t t1 = now_ns();
                p = gpl_link(P, k);
                if (p) { uint64_t d2 = now_ns() - t1; linked = 1; pthread_mutex_lock(&g_mu); g_ngfx++; g_frame_made++; g_create_ms += d2 / 1e6; g_create_ns += d2; pthread_mutex_unlock(&g_mu); }
                else { uint64_t d2 = now_ns() - t1; pthread_mutex_lock(&g_mu); g_create_ns += d2; pthread_mutex_unlock(&g_mu); }   // the refused parts' time is the frame's too
            }
        }
        if (!p && !linked) p = full_pipeline(P, sh, prewarm ? " (prewarm)" : async == 1 ? " in the background (asynchronous)" : NULL);
    }
    if (p) {
        // One builder per entry. A cheap cache rebuild must not erase the
        // earlier cold compile before the rank snapshot reaches disk.
        uint32_t duration = rank_us(now_ns() - started);
        atomic_store(&g->build_us, vkpr_max(atomic_load(&g->build_us), duration));
        if (g->sample) atomic_store(&g->sample->build, duration);
        if (prewarm) atomic_fetch_add(&g_ready, 1);
        else if (async && g_run) atomic_store(&g_rank_dirty, 1);
    }
    if (V.qcom_old) {
        g->slow = atomic_load(&g->build_us) >= 4000;
        uint64_t after = before ? kgsl_allocated() : 0;
        int grew = after > before && after - before >= (16u << 20);
        g->large |= grew;
        g->small = before && after >= before && after - before < (1u << 20);
        static _Atomic unsigned logged;
        int limit = VKA_ENV("DM_VK_PREWARM_WHY", 64);
        if (grew && limit > 0 && atomic_fetch_add(&logged, 1) < (unsigned)limit)
            VLOG("pipeline allocation: %llu KiB frame %llu VS %016llx FS %016llx state %016llx",
                 (unsigned long long)((after - before) >> 10), (unsigned long long)vka_frame(),
                 (unsigned long long)(sh[0] ? sh[0]->key : 0), (unsigned long long)(sh[1] ? sh[1]->key : 0),
                 (unsigned long long)fnv(k, len - offsetof(gkey_full, k), 1469598103934665603ull));
    }
    free(P);
    if (!prewarm) pw_explain(kind, s5, k, (uint32_t)(len - offsetof(gkey_full, k)), (now_ns() - t_make) / 1e6, linked, async == 1 ? " in the background" : " on the frame path");
    pthread_mutex_lock(&g_mu);
    g->optimizing = (uint8_t)linked;
    __atomic_store_n(&g->linked, (uint8_t)linked, __ATOMIC_RELEASE); __atomic_store_n(&g->p, p, __ATOMIC_RELEASE); __atomic_store_n(&g->busy, 0, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&g_busy_cv);
    pthread_mutex_unlock(&g_mu);
    if (linked) opt_queue(g, sh, lay, k);
}
_Thread_local int vka_pso_wait;   // set by the pipeline calls of a draw or dispatch: the NULL they return is a pipeline still being made on the asynchronous threads (not a refusal), vka.h
// Single replay thread, like the last-key shortcut below. Registration costs
// one stable-key hash per pipeline. Repeated draws touch no map or mutex.
static void rank_request(gval *g, vka_shader *const sh[VKA_NSTAGE], const vka_gkey *k,
                         size_t len, int made) {
    if (!g || !g_run || (g->activity && !g->request_start)) return;
    uint64_t elapsed = g->request_start ? now_ns() - g->request_start : 0;
    g->request_start = 0;
    if (!g->activity) {
        uint32_t i = atomic_load_explicit(&g_run_n, memory_order_relaxed);
        if (i == VKPR_MAX) return;
        pwrec r; int kind; vka_shader *s5[5];
        pw_slots(sh, s5, &kind);
        if (!pw_identity(kind, s5, (uint32_t)(len - offsetof(gkey_full, k)), &r)) return;
        rank_use *u = &g_run[i];
        u->hash = vka_pw_hash(&r, k);
        if (g_export_draws && kind == VKA_PW_GFX && r.klen == sizeof u->state && !k->vin_static &&
            !r.inst[0] && !r.inst[1] && r.key[1] && !r.key[2] && !r.key[3] && !r.key[4]) {
            u->vs = r.key[0];
            u->fs = r.key[1];
            memcpy(u->state, k, sizeof u->state);
        }
        u->first = (uint32_t)vka_exec_frame();
        if (g_prior && kind == VKA_PW_GFX) {
            const vkpr_row *row = vkpr_find(g_prior, u->hash);
            if (row && !row->age && row->first != UINT32_MAX) atomic_store(&g_hint, ((uint64_t)u->first << 32) | (row->first + 1));
        }
        u->build_us = &g->build_us;
        g->last_frame = u->first;
        atomic_store(&u->frames, 1);
        g->activity = u;
        if (g->late) atomic_fetch_add(&g_late, 1);
        else if (!made && g->pw && __atomic_load_n(&g->p, __ATOMIC_ACQUIRE)) atomic_fetch_add(&g_early, 1);
        atomic_store(&g_run_n, i + 1);
        atomic_store(&g_rank_dirty, 1);
    }
    if (g->sample && g->activity->vs) {
        uint32_t wait = elapsed >= 1000000 ? rank_us(elapsed) : 0;
        if (wait > atomic_load(&g->sample->wait)) atomic_store(&g->sample->wait, wait);
        atomic_store(&g->activity->samples, g->sample);
        atomic_store(&g_rank_dirty, 1);
    }
    if (elapsed >= 1000000) {
        atomic_fetch_add(&g_blocked_ns, elapsed);
        if (elapsed >= 16000000) {
            uint32_t count = atomic_fetch_add(&g_slow, 1);
            if ((int)count < VKA_ENV("DM_VK_PREWARM_WHY", 64)) {
                pwrec r; int kind; vka_shader *s5[5];
                pw_slots(sh, s5, &kind);
                if (pw_identity(kind, s5, (uint32_t)(len - offsetof(gkey_full, k)), &r)) {
                    const char *why = g->rebuilt ? "evicted" : !made ? (g->pw ? "waiting for prewarm" : "waiting for async") :
                        vkpr_reason(g_pw_load, g_pw_load_len, &r, k);
                    VLOG("pipeline stall frame %llu: graphics %.1f ms, %s, shaders %016llx %016llx, new libraries 0x%x",
                         (unsigned long long)vka_exec_frame(), elapsed / 1e6, why, (unsigned long long)r.key[0],
                         (unsigned long long)r.key[1], t_lib_misses);
                }
            }
        }
        uint32_t us = rank_us(elapsed);
        if (us > atomic_load(&g->activity->blocked_us)) {
            atomic_store(&g->activity->blocked_us, us);
            atomic_store(&g_rank_dirty, 1);
        }
    }
}
static void trim_pipelines(kmap *, int, uint64_t, unsigned, unsigned, const char *, uint64_t);
// A scene can allocate several GiB before the next frame boundary. Only the
// recording thread trims. Keep this frame and retire older uses at their fences.
static void gfx_burst_trim(void) {
    static uint64_t checked;
    uint64_t total = atomic_load_explicit(&g_gfx_keys, memory_order_relaxed);
    if (total - checked < 8) return;
    checked = total;
    if (VKA_ENV("DM_VK_GFX_CACHE_MAX", -1) >= 0) return;
    uint64_t available = mem_avail_mb();
    if (available && available < VKPG_REPEAT_RESERVE_MB)
        trim_pipelines(&g_gfx, VKPG_GFX_PRESSURE_TARGET, vka_exec_frame(), 1, 1, "graphics", available);
}
// DM_VK_PSO_WAIT_MS=<ms> (live; default 0 = skipped at once, as before): a draw whose pipeline is being made in the background (DM_VK_PSO_ASYNC) waits for it, at most
// this long in all per frame and thread, before its draws are skipped. Ocarina of Time on PowerVR (2026-11-29): skipped wall and floor draws let the sky show through for
// up to ~1 s when turning; most background builds took 1-30 ms, the long waits came from the queue (one slot with RAM saver Strong). 1 = made in time
uint64_t vka_frame(void);
static int gfx_wait(gval *g, long ms) {
    static _Thread_local uint64_t fr = UINT64_MAX, left_ns;
    uint64_t f = vka_frame(); if (f != fr) { fr = f; left_ns = (uint64_t)ms * 1000000ull; }
    if (!left_ns) return 0;
    uint64_t t0 = now_ns(); struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_sec += (time_t)(left_ns / 1000000000ull); dl.tv_nsec += (long)(left_ns % 1000000000ull); if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&g_mu);
    // The builder runs at nice 10 (as_main): raised to this thread's priority while it is waited for, as busy_wait does; as_main puts itself back before its next job
    if (g->busy && g->tid > 0) { errno = 0; int me = getpriority(PRIO_PROCESS, 0); if (!(me == -1 && errno)) setpriority(PRIO_PROCESS, (id_t)g->tid, me); }
    while (__atomic_load_n(&g->busy, __ATOMIC_ACQUIRE)) if (pthread_cond_timedwait(&g_busy_cv, &g_mu, &dl) == ETIMEDOUT) break;
    int ok = !g->busy;
    pthread_mutex_unlock(&g_mu);
    uint64_t d = now_ns() - t0; left_ns = d < left_ns ? left_ns - d : 0;
    atomic_fetch_add(&g_gw_n, 1); atomic_fetch_add(&g_gw_ns, d); if (!ok) atomic_fetch_add(&g_gw_late, 1);
    return ok;
}
static inline VkPipeline gval_use(gval *g) {
    vka_pso_wait = 0;
    if (!g) return VK_NULL_HANDLE;
    if (V.qcom_old) {
        uint64_t fence = vka_exec_cur_fence();
        if (g->last_fence && fence != g->last_fence) g->reused = 1;
        if (fence > g->last_fence) g->last_fence = fence;
    }
    if (g->activity) {
        uint64_t frame = vka_exec_frame();
        if (frame != g->last_frame) {
            g->last_frame = frame;
            // Priority counts up to 300 distinct frames per key. A scene can
            // reuse only existing pipelines between two periodic saves.
            uint32_t seen = atomic_fetch_add_explicit(&g->activity->frames, 1, memory_order_relaxed);
            if (seen < 300 && !(seen & (seen - 1))) atomic_store(&g_rank_dirty, 1);
        }
    }
    uint64_t epoch = gfx_clock();
    if (atomic_load_explicit(&g->used, memory_order_relaxed) != epoch) atomic_store_explicit(&g->used, epoch, memory_order_relaxed);
    if (__atomic_load_n(&g->linked, __ATOMIC_ACQUIRE)) atomic_fetch_add_explicit(&g_hy_draws, 1, memory_order_relaxed);
    VkPipeline p = __atomic_load_n(&g->p, __ATOMIC_ACQUIRE);
    if (!p && __atomic_load_n(&g->busy, __ATOMIC_ACQUIRE)) {
        long ms = VKA_ENV("DM_VK_PSO_WAIT_MS", 0);
        if (ms > 0 && gfx_wait(g, ms)) p = __atomic_load_n(&g->p, __ATOMIC_ACQUIRE);
        else { atomic_fetch_add_explicit(&g_as_skips, 1, memory_order_relaxed); vka_pso_wait = 1; if (g->activity) atomic_fetch_add(&g->activity->skips, 1); warm_tick(now_ns()); }
    }
    return p;
}
VkPipeline vka_gfx_pipeline_wait(vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int wait_why) {
    static gkey_full fk, last; static gval *last_g;
    prep_wait();   // (the boot hold: one atomic load when it is not running)
    // With vertex input dynamic state the key's static vertex input (va, vb: two thirds of it) stays zero: only what comes before it is hashed and compared with the
    // previous draw's key (draws in a row often share their pipeline). The entry's pipeline is read at each draw: the optimized one replaces a linked one in place
    size_t len = k->vin_static ? sizeof fk : offsetof(gkey_full, k.va);
    // DM_VK_PSO_FAST (live, default 1; 0: as before): the previous draw's key is compared in place (shaders, layout, key) before the full key is cleared and built.
    // Donkey Kong Bananza's heavy area (simpleperf, 2026-11-16): this function's memset / memcpy / memcmp were ~29 % of the replay thread's memcmp and memmove (~2 % of it)
    if (last_g && VKA_ENV("DM_VK_PSO_FAST", 1) && !memcmp(last.sh, sh, sizeof last.sh) && last.layout == lay->layout && !memcmp(&last.k, k, len - offsetof(gkey_full, k)))
        return gval_use(last_g);
    memset(&fk, 0, len);   // (the rest stays zero: vin_static is the device's, the same for every key)
    memcpy(fk.sh, sh, sizeof fk.sh); fk.layout = lay->layout; memcpy(&fk.k, k, len - offsetof(gkey_full, k));
    if (last_g && !__atomic_load_n(&last_g->evicted, __ATOMIC_ACQUIRE) && !memcmp(&fk, &last, len) &&
        !(__atomic_load_n(&last_g->busy, __ATOMIC_ACQUIRE) &&
          (gfx_must_wait(wait_why) || (wait_why && !__atomic_load_n(&last_g->waited, __ATOMIC_ACQUIRE)))))
        return gval_use(last_g);
    int made;
    t_lib_misses = 0;
    gval *g = gfx_obtain(&fk, fnv(&fk, len, 1469598103934665603ull), len, sh, lay, k, 0, wait_why, &made);
    rank_request(g, sh, k, len, made);
    if (V.qcom_old && made) gfx_burst_trim();
    memcpy(&last, &fk, len); last_g = g;
    return gval_use(g);
}
VkPipeline vka_gfx_pipeline(vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k) { return vka_gfx_pipeline_wait(sh, lay, k, 0); }

// DM_VK_PIPE_RELEASE (live, default 1; 0 off): under memory pressure (vka_mem.c fb_watch, DM_MEM_FILEBACK_AVAIL_MB) graphics pipelines that prewarm made and no draw has
// obtained are destroyed, at most max at a time; their map entries stay (released) and a draw that needs one later makes it again from the pipeline cache (gfx_obtain).
// Never bound, so no command buffer refers to them. Why: Ocarina of Time on the PowerVR (merge build, 02.12.) kept ~3100 pipelines and ~1.5 GB in the driver's heap, half
// of it in zram, while the game's own memory (what turning the camera reads) was swapped out. After NX2navi's pipe_release (docs/releases/v0.10.0.md)
int vka_pso_release_unused(int max) {
    if (!VKA_ENV("DM_VK_PIPE_RELEASE", 1) || max <= 0) return 0;
    VkPipeline *dead = malloc((size_t)max * sizeof *dead); if (!dead) return 0;
    int n = 0;
    pthread_mutex_lock(&g_mu);
    for (size_t i = 0; i < g_gfx.cap && n < max; i++) {
        gval *g = g_gfx.e[i].key ? g_gfx.e[i].val : NULL;
        if (!g || g->drawn || g->busy || g->linked || g->released || g->evicted || !g->p) continue;
        dead[n++] = g->p; g->p = VK_NULL_HANDLE; g->released = 1;
    }
    g_ngfx -= (uint64_t)n; g_rel_pipes += (uint64_t)n;
    uint64_t tot = g_rel_pipes, back = g_rel_back;
    pthread_mutex_unlock(&g_mu);
    for (int i = 0; i < n; i++) vk.vkDestroyPipeline(V.dev, dead[i], NULL);
    free(dead);
    if (n) { static _Atomic int nl; int c = atomic_fetch_add(&nl, 1); if (c < 16 || !(c & 15)) VLOG("pipe release: %d unused prewarmed pipelines destroyed (%llu in all, %llu made again by a draw since; DM_VK_PIPE_RELEASE=0 off)", n, (unsigned long long)tot, (unsigned long long)back); }
    return n;
}

// ---------- Compute pipelines ----------
typedef struct { vka_shader *cs; VkPipelineLayout layout; uint64_t umask, smask; } ckey;   // masks: storage images retyped for integer textures (vka_shader_img_module)
static kmap g_cs = {.klen = sizeof(ckey)};
// DM_VK_CS_ASYNC (live; default 0, effective only with DM_VK_PSO_ASYNC threads): a compute pipeline a dispatch needs and the map lacks is made on the
// asynchronous threads (as_main, the graphics misses' queue and its order: least predicted cost first, a .heavy shader last, DM_VK_PSO_ORDER), its dispatches skipped until
// it is there, as the graphics misses' draws are (unless it is made within DM_VK_CS_WAIT_MS, csw_wait below). With pipelineCreationCacheControl the frame path first asks the pipeline cache alone (FAIL_ON_PIPELINE_COMPILE_REQUIRED):
// a pipeline an earlier run made costs no skip. Until 2026-11-15 compute pipelines were always made on the frame path: Ocarina of Time's effect shaders (3,587 compute
// programs in cs_effect.bin, too many to prewarm them all) took 3.5-4.4 s each on Qualcomm's driver the first time an effect appeared (9e52219432f52a98, the Deku Seed
// shot: a 3.7 s frame mid-play). A skipped dispatch leaves its outputs as they were: a particle effect is missing or frozen for those frames; work the game keeps (a
// buffer written once, indirect arguments) stays stale until dispatched again. Pipelines with retyped images (umask / smask, vka_draw.c cs_pipe) go the same way: their
// dispatches are skipped until they are made, never run with the base pipeline (which would read the integer texels as floats). Until 2026-11-18 they were made on the
// frame path, and the base pipeline that prewarm or this queue had made was never dispatched: Pokémon Pokopia's particle and light compute shaders (6bef3d23a8ddeafd,
// af8f64d9f5542ef2 and others, 1-2.5 s each on Turnip) froze the game for about 5 s twice in its first minutes, every run (their records now carry the masks: pw_note_cs)
static int cs_async_on(void) { return VKA_ENV("DM_VK_CS_ASYNC", 0) && as_threads() > 0; }
static void cs_queue(gval *g, vka_shader *cs, const vka_layout *lay, VkShaderModule csm, uint64_t umask, uint64_t smask) {
    as_job *j = calloc(1, sizeof *j);
    if (!j) { cs_build(g, cs, lay, csm, umask, smask, 0, 0); return; }
    j->g = g; j->sh[5] = cs; j->lay = *lay; j->t0 = now_ns(); j->cost = as_cost(j->sh); j->cs = 1; j->umask = umask; j->smask = smask;
    int d = atomic_fetch_add(&g_as_depth, 1) + 1, m = atomic_load(&g_as_depth_max);
    while (d > m && !atomic_compare_exchange_weak(&g_as_depth_max, &m, d)) {}
    atomic_fetch_add(&g_as_queued, 1);
    pthread_mutex_lock(&g_as_mu); *g_as_tail = j; g_as_tail = &j->next; pthread_cond_signal(&g_as_cv); pthread_mutex_unlock(&g_as_mu);
}
// DM_VK_CS_BUSY_WAIT_MS (live; default 0 = skipped at once): a frame dispatch whose compute pipeline is being made in the background waits for it this long before it
// is skipped. It was DM_VK_CS_WAIT_MS with 5000 on PowerVR: PowerVR's compiler (libusc) spent minutes on one of Ocarina of Time's title-movie compute programs
// (e6be82d835fbe4d3), and most finished within the wait. Since the first dispatch waits csw_wait's 150 ms (DM_VK_CS_WAIT_MS) and its compile goes on beside, the
// next dispatch of the same pipeline found it busy and waited up to 5 s in a running frame: Donkey Kong Bananza, entering an area, a 4,509 ms frame for
// 9e5597e2fcfc3c2f (4,654 ms to make; 2026-11-25). Now those dispatches are skipped until it is made: an effect may be missing or frozen for those frames.
// With g_mu held; 1 = made (g->p, possibly VK_NULL_HANDLE when it failed), 0 = timed out
static int cs_wait_locked(gval *g, vka_shader *cs) {
    long wait_ms = VKA_ENV("DM_VK_CS_BUSY_WAIT_MS", 0);
    if (wait_ms <= 0) return !g->busy;
    struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_sec += wait_ms / 1000; dl.tv_nsec += (wait_ms % 1000) * 1000000L; if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }
    while (__atomic_load_n(&g->busy, __ATOMIC_ACQUIRE)) if (pthread_cond_timedwait(&g_busy_cv, &g_mu, &dl) == ETIMEDOUT) break;
    if (!g->busy) return 1;
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VRED("compute pipeline %016llx not made after %ld ms: made in the background, its dispatches skipped until then", (unsigned long long)cs->key, wait_ms);
    return 0;
}
// DM_VK_CS_WAIT_MS (live; default 150; 0 = no wait: the dispatch is skipped at once, as before 2026-11-19): with DM_VK_CS_ASYNC, a dispatch whose compute
// pipeline neither the map nor the pipeline cache has waits up to this long for it before it is skipped. A skipped dispatch is lost for good when the game keeps what it
// wrote: Fire Emblem Fortune's Weave does compute work once as a scene loads, and on a cold start (no pipeline cache) the first dialogue scene's sky stayed black, with the
// far hills and trees, until a restart with the cache warm (Thor, Turnip, 2026-11-18; DM_VK_CS_ASYNC=0 drew it right in the same cold start). The compiles there took
// 50-70 ms, while the slow ones the queue is for take seconds (Ocarina of Time's effects 3.5-4.4 s on Qualcomm's driver, Pokopia's 1-2.5 s on Turnip): those still cost
// the frame no more than the wait, then their dispatches are skipped until made, as before. The compile starts at once on a thread of its own, outside the queue and the gate
// (a queued job could wait behind a graphics compile of seconds on Turnip's one slot): the same one-beside-the-background compiles that compute misses on the frame path
// were before 2026-11-15. One at a time: while one runs past its wait, a further miss goes to the queue and its dispatches are skipped
// late: set under g_mu by a waiter that gave up while g was still busy (the thread then frees the slot); refs: the waiter's and the thread's
typedef struct { gval *g; vka_shader *cs; vka_layout lay; VkShaderModule csm; uint64_t umask, smask; int late; _Atomic int refs; } csw_job;
static void csw_put(csw_job *j) { if (atomic_fetch_sub(&j->refs, 1) == 1) free(j); }
static void *csw_main(void *a) {
    csw_job *j = a;
    pthread_setname_np(pthread_self(), "vk-cswait"); vka_fp_host("vk-cswait");
    cs_build(j->g, j->cs, &j->lay, j->csm, j->umask, j->smask, 0, 1);   // (async: its time is not the frame's; the wait counts it, csw_wait)
    // The slot is freed by whoever learns last that the compile is over: a waiter that saw g made frees it at once, so its next miss can start a compile (until
    // 2026-11-19's phone run this thread freed it after publishing g, and a miss right after an in-time compile found the slot taken and was skipped); a waiter that gave
    // up (late, set under g_mu before this publish could take it) leaves it to this thread
    pthread_mutex_lock(&g_mu); int late = j->late; pthread_mutex_unlock(&g_mu);
    if (late) atomic_store(&g_csw_busy, 0);
    csw_put(j);
    return NULL;
}
// The compile of g (busy, just put in the map) on its own thread, and the wait of up to ms for it: 1 made (or refused) in time, 0 still being made (the dispatch is
// skipped), -1 not started (another waited compile still runs, or no thread): the caller queues it
static int csw_wait(gval *g, vka_shader *cs, const vka_layout *lay, VkShaderModule csm, uint64_t umask, uint64_t smask, int ms) {
    int z = 0;
    if (!atomic_compare_exchange_strong(&g_csw_busy, &z, 1)) return -1;
    csw_job *j = malloc(sizeof *j);
    if (!j) { atomic_store(&g_csw_busy, 0); return -1; }
    *j = (csw_job){g, cs, *lay, csm, umask, smask, 0, 2};
    uint64_t t0 = now_ns();
    pthread_t th;
    if (vka_compiler_thread(&th, csw_main, j)) { free(j); atomic_store(&g_csw_busy, 0); return -1; }
    pthread_detach(th);
    struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
    uint64_t ns = (uint64_t)dl.tv_nsec + (uint64_t)ms * 1000000ull;
    dl.tv_sec += (time_t)(ns / 1000000000ull); dl.tv_nsec = (long)(ns % 1000000000ull);
    pthread_mutex_lock(&g_mu);
    while (__atomic_load_n(&g->busy, __ATOMIC_ACQUIRE)) if (pthread_cond_timedwait(&g_busy_cv, &g_mu, &dl)) break;
    int done = !__atomic_load_n(&g->busy, __ATOMIC_ACQUIRE);
    if (!done) j->late = 1;   // (under g_mu: the thread reads it after it publishes g)
    uint64_t dt = now_ns() - t0;
    g_create_ns += dt;   // (the frame's time: the [longframe] line's pipelines)
    pthread_mutex_unlock(&g_mu);
    if (done) atomic_store(&g_csw_busy, 0);
    csw_put(j);
    atomic_fetch_add(&g_csw_n, 1); atomic_fetch_add(&g_csw_ns, dt);
    if (done) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VLOG("compute pipeline %016llx made in %.0f ms while its dispatch waited (DM_VK_CS_WAIT_MS)", (unsigned long long)cs->key, dt / 1e6); }
    else {
        atomic_fetch_add(&g_csw_late, 1);
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VLOG("compute pipeline %016llx not made in %d ms (DM_VK_CS_WAIT_MS): its dispatches are skipped until it is", (unsigned long long)cs->key, ms);
    }
    return done;
}
// ---------- Compute programs fetched before their first dispatch (DM_VK_CS_AHEAD, after Asterwake 2.0.0 vka_csahead.inc) ----------
// A recorded compute pipeline the prewarm did not get to is fetched from the driver's cache at its first dispatch, on the replay thread, which then may wait for storage
// (Kirby Air Riders on Turnip there: 4.3 ms each, 39 in one frame). The game binds the program (nvnCommandBufferBindProgram) before the replay reaches the command buffer:
// DM_VK_CS_AHEAD=<n> threads (restart, 3; 0 off) make its pipeline then, from the cache alone. Nothing is compiled here: one the cache lacks is left to its dispatch
// (absent), and one being fetched is waited for (cs_obtain, ahead). Task and mesh shaders' compute forms are not fetched
enum { CA_QUEUE = 4096, CA_SLOW_MISS_NS = 20000000 };
static pthread_mutex_t g_ca_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_ca_cv = PTHREAD_COND_INITIALIZER;
static uint64_t g_ca_q[CA_QUEUE]; static uint32_t g_ca_head, g_ca_tail; static int g_ca_threads = -1;   // under g_ca_mu
static _Atomic int g_ca_off;
static void ca_one(uint64_t key) {
    vka_shader *cs = vka_shader_by_key(key); if (!cs || !cs->e || cs->e->stage != DMSH_VK_STAGE_CS) return;
    if (VKA_ENV("DM_VK_SKIP_NDVE", V.driver_id != VK_DRIVER_ID_IMAGINATION_PROPRIETARY) && vka_is_ndve_key(cs->key)) return;
    uint32_t smax = V.props.limits.maxComputeSharedMemorySize; if (smax && cs->e->shared > smax) return;   // (cs_build's to refuse, with its line)
    vka_shader *sh[VKA_NSTAGE] = {[5] = cs}; vka_layout lay; if (!vka_layout_of(sh, 1, &lay)) return;
    VkShaderModule csm = vka_shader_cs_module(cs); if (!csm) return;
    ckey k; memset(&k, 0, sizeof k); k.cs = cs; k.layout = lay.layout;
    uint64_t h = fnv(&k, sizeof k, 1469598103934665603ull);
    pc_open();
    pthread_mutex_lock(&g_mu);
    gval *g = km_get(&g_cs, &k, h) ? NULL : calloc(1, sizeof *g);
    if (g) {
        g->busy = 1; g->pw = 1; g->ahead = 1; g->tid = gettid(); atomic_store_explicit(&g->used, atomic_load_explicit(&g_pso_epoch, memory_order_relaxed), memory_order_relaxed);
        if (!km_put(&g_cs, &k, h, g)) { free(g); g = NULL; }
    }
    pthread_mutex_unlock(&g_mu);
    if (!g) return;
    uint32_t pin = (cs->e->flags & DMSH_VK_F_SUBGROUP) ? vka_shader_sg_pin(DMSH_VK_STAGE_CS) : 0;
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rsg = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, .requiredSubgroupSize = pin};
    int spill = 0; for (unsigned i = 0; i < cs->e->bind_count; i++) if (cs->b[i].kind == DMSH_VK_KIND_SHARED_SPILL) spill = 1;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .flags = (spill ? VK_PIPELINE_CREATE_DISPATCH_BASE_BIT : 0) | VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT,
        .layout = lay.layout, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .pNext = pin ? &rsg : NULL, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = csm, .pName = "main"}};
    VkPipeline p = VK_NULL_HANDLE; uint64_t t0 = now_ns();
    if (vk.vkCreateComputePipelines(V.dev, g_pc, 1, &ci, NULL, &p) != VK_SUCCESS) p = VK_NULL_HANDLE;
    uint64_t ns = now_ns() - t0;
    pthread_mutex_lock(&g_mu);
    if (p) { g_ncs++; g_made++; g_create_ms += ns / 1e6; g->p = p; } else g->absent = 1;
    g->ahead = 0; g->tid = 0; g->busy = 0; pthread_cond_broadcast(&g_busy_cv);
    pthread_mutex_unlock(&g_mu);
    if (p) { atomic_fetch_add(&g_ca_made, 1); atomic_fetch_add(&g_ca_ns, ns); pw_note_cs(cs, 0, 0); }
    else if (ns > CA_SLOW_MISS_NS && !atomic_exchange(&g_ca_off, 1)) VLOG("compute programs ahead: off for this run, the driver took %.0f ms to say that its cache lacks one", ns / 1e6);
}
static void *ca_main(void *a) {
    (void)a;
    pthread_setname_np(pthread_self(), "vk-csahead"); vka_fp_host("vk-csahead"); setpriority(PRIO_PROCESS, 0, 0);   // (not the game thread's it was started from: the replay may wait for this one)
    while (!vka_ok()) usleep(200000);
    if (!V.cache_ctl) atomic_store(&g_ca_off, 1);   // (the driver cannot be asked for its cache alone)
    for (;;) {
        pause_point();
        pthread_mutex_lock(&g_ca_mu);
        while (g_ca_head == g_ca_tail) pthread_cond_wait(&g_ca_cv, &g_ca_mu);
        uint64_t key = g_ca_q[g_ca_head++ % CA_QUEUE];
        pthread_mutex_unlock(&g_ca_mu);
        if (!atomic_load(&g_ca_off)) ca_one(key);
    }
    return NULL;
}
// nvnCommandBufferBindProgram with a compute program, on the game's thread: its first bind queues its shader. By its serial, in a table that may forget (two serials of
// one slot): asked again, a shader whose pipeline is there costs its thread a lookup. A full queue leaves it to its dispatch
void mtl_prog_bound(const prog_t *p) {
    enum { SEEN = 1 << 14 }; static _Atomic uint64_t seen[SEEN];
    uint64_t s = p->serial; _Atomic uint64_t *e = &seen[s % SEEN]; uint8_t md[8];
    if (!s || atomic_load_explicit(e, memory_order_relaxed) == s || atomic_load_explicit(&g_ca_off, memory_order_relaxed)) return;
    atomic_store_explicit(e, s, memory_order_relaxed);
    if (!nvn_prog_key_ready(p, 0, md)) return;   // (a compute program has one shader)
    pthread_mutex_lock(&g_ca_mu);
    if (g_ca_threads < 0) {
        int n = VKA_ENV("DM_VK_CS_AHEAD", 3); g_ca_threads = 0;
        for (int i = 0; i < n && i < 8; i++) { pthread_t th; if (!vka_compiler_thread(&th, ca_main, NULL)) { pthread_detach(th); g_ca_threads++; } }
        if (!g_ca_threads) atomic_store(&g_ca_off, 1);
    }
    if (g_ca_threads > 0 && g_ca_tail - g_ca_head < CA_QUEUE) { g_ca_q[g_ca_tail++ % CA_QUEUE] = vka_shlib_key(md); pthread_cond_signal(&g_ca_cv); }
    pthread_mutex_unlock(&g_ca_mu);
}

static VkPipeline cs_obtain(vka_shader *cs, const vka_layout *lay, int prewarm, int *made, uint64_t umask, uint64_t smask, int frame) {
    *made = 0; vka_pso_wait = 0;
    if (VKA_ENV("DM_VK_SKIP_NDVE", V.driver_id != VK_DRIVER_ID_IMAGINATION_PROPRIETARY) && vka_is_ndve_key(cs->key)) return VK_NULL_HANDLE;
    VkShaderModule csm = umask | smask ? vka_shader_img_module(cs, umask, smask) : vka_shader_cs_module(cs);
    if (!csm) return VK_NULL_HANDLE;   // (a retyped module that cannot be made: the caller takes the base pipeline)
    ckey k; memset(&k, 0, sizeof k); k.cs = cs; k.layout = lay->layout; k.umask = umask; k.smask = smask;
    uint64_t h = fnv(&k, sizeof k, 1469598103934665603ull);
    int async = frame && !prewarm && cs_async_on();
    pthread_mutex_lock(&g_mu);
    gval *g = km_get(&g_cs, &k, h);
    if (g && g->ahead) { atomic_fetch_add(&g_ca_waits, 1); busy_wait(g); }
    if (g && g->evicted && prewarm) { pthread_mutex_unlock(&g_mu); return VK_NULL_HANDLE; }
    if (g && !g->evicted && !g->absent) {
        if (g->busy && async && cs_wait_locked(g, cs)) { VkPipeline p = g->p; pthread_mutex_unlock(&g_mu); return p; }
        if (g->busy && (prewarm || async)) {   // (a frame dispatch: skipped while another thread makes it)
            pthread_mutex_unlock(&g_mu);
            if (async) { atomic_fetch_add_explicit(&g_as_skips, 1, memory_order_relaxed); vka_pso_wait = 1; }
            return VK_NULL_HANDLE;
        }
        as_job *j = g->busy && !g->pw ? as_steal(g) : NULL;
        if (j) {
            pthread_mutex_unlock(&g_mu);
            cs_build(g, j->sh[5], &j->lay, j->umask | j->smask ? vka_shader_img_module(j->sh[5], j->umask, j->smask) : vka_shader_cs_module(j->sh[5]), j->umask, j->smask, 0, 0);
            free(j); pthread_mutex_lock(&g_mu);
        }
        if (g->busy) busy_wait(g);
        if (!prewarm) atomic_store_explicit(&g->used, atomic_load_explicit(&g_pso_epoch, memory_order_relaxed), memory_order_relaxed);
        VkPipeline p = g->p; pthread_mutex_unlock(&g_mu); return p;
    }
    if (!g) {
        g = calloc(1, sizeof *g);
        if (!g || !km_put(&g_cs, &k, h, g)) {
            free(g); pthread_mutex_unlock(&g_mu);
            VRED_ONCE("out of host memory while caching a compute pipeline");
            return VK_NULL_HANDLE;
        }
    }
    atomic_store_explicit(&g->used, atomic_load_explicit(&g_pso_epoch, memory_order_relaxed), memory_order_relaxed);
    g->evicted = 0; g->absent = 0;
    g->busy = 1; g->pw = (uint8_t)(prewarm != 0); g->tid = prewarm ? gettid() : 0;
    pthread_mutex_unlock(&g_mu);
    *made = 1;
    if (async) {
        pc_open();
        uint32_t smax = V.props.limits.maxComputeSharedMemorySize;
        if (V.cache_ctl && !(smax && cs->e->shared > smax)) {   // the cache-only try (one over the shared memory limit: cs_build says why it is not made)
            uint32_t pin = (cs->e->flags & DMSH_VK_F_SUBGROUP) ? vka_shader_sg_pin(DMSH_VK_STAGE_CS) : 0;
            VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rsg = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, .requiredSubgroupSize = pin};
            int spill = 0; for (unsigned i = 0; i < cs->e->bind_count; i++) if (cs->b[i].kind == DMSH_VK_KIND_SHARED_SPILL) spill = 1;
            VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .flags = (spill ? VK_PIPELINE_CREATE_DISPATCH_BASE_BIT : 0) | VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT,
                .layout = lay->layout, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .pNext = pin ? &rsg : NULL, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = csm, .pName = "main"}};
            VkPipeline p = VK_NULL_HANDLE; uint64_t t0 = now_ns();
            VkResult r = vk.vkCreateComputePipelines(V.dev, g_pc, 1, &ci, NULL, &p);
            uint64_t dns = now_ns() - t0;
            if (r != VK_SUCCESS) p = VK_NULL_HANDLE;
            pthread_mutex_lock(&g_mu);
            g_create_ns += dns;
            if (p) { g_ncs++; g_made++; g_frame_made++; g_probe_hit++; g_create_ms += dns / 1e6; g->p = p; g->busy = 0; pthread_cond_broadcast(&g_busy_cv); }
            else { g_probe_miss++; g_probe_miss_ns += dns; }
            pthread_mutex_unlock(&g_mu);
            if (p) { pw_note_cs(cs, umask, smask); return p; }
        }
        int wms = VKA_ENV("DM_VK_CS_WAIT_MS", 150);
        int w = wms > 0 ? csw_wait(g, cs, lay, csm, umask, smask, wms) : -1;
        if (w > 0) return __atomic_load_n(&g->p, __ATOMIC_ACQUIRE);   // (made in time; NULL: refused, cs_build logged it)
        if (w == 0) { atomic_fetch_add_explicit(&g_as_skips, 1, memory_order_relaxed); vka_pso_wait = 1; return VK_NULL_HANDLE; }   // still being made on its thread
        cs_queue(g, cs, lay, csm, umask, smask);
        atomic_fetch_add_explicit(&g_as_skips, 1, memory_order_relaxed); vka_pso_wait = 1;
        return VK_NULL_HANDLE;
    }
    cs_build(g, cs, lay, csm, umask, smask, prewarm, 0);
    return __atomic_load_n(&g->p, __ATOMIC_ACQUIRE);
}
// A new compute entry g (busy) made and published. async: a frame-path miss made on an asynchronous thread (cs_queue), its time not the frame's
static void cs_build(gval *g, vka_shader *cs, const vka_layout *lay, VkShaderModule csm, uint64_t umask, uint64_t smask, int prewarm, int async) {
    pc_open();
    uint64_t t0 = now_ns();
    uint32_t pin = (cs->e->flags & DMSH_VK_F_SUBGROUP) ? vka_shader_sg_pin(DMSH_VK_STAGE_CS) : 0;
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rsg = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, .requiredSubgroupSize = pin};
    int spill = 0;   // shared memory in the spill buffer (vka_draw.c spill_dispatch): dispatched in parts with a base workgroup
    for (unsigned i = 0; i < cs->e->bind_count; i++) if (cs->b[i].kind == DMSH_VK_KIND_SHARED_SPILL) spill = 1;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .flags = spill ? VK_PIPELINE_CREATE_DISPATCH_BASE_BIT : 0, .layout = lay->layout,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .pNext = pin ? &rsg : NULL, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = csm, .pName = "main"}};
    VkPipeline p = VK_NULL_HANDLE; VkResult r; int over = 0;
    // Shared memory past the device's limit is invalid usage (the driver may refuse, crash or run it with less). The translator keeps a program's shared memory past
    // DMSH_VK_SHARED_MAX in a storage buffer (DMSH_VK_KIND_SHARED_SPILL), and e->shared is then what stays in workgroup memory; a program still over this device's
    // limit (a library built before the spill, or a device under DMSH_VK_SHARED_MAX) is not made and its dispatches are skipped. docs/reference/shaders.md "Compute
    // programs over the device's shared memory". DM_VK_CS_SHARED_OVER=1 makes them anyway (an A/B: what the driver does with them)
    uint32_t smax = V.props.limits.maxComputeSharedMemorySize;
    if (smax && cs->e->shared > smax && !VKA_ENV("DM_VK_CS_SHARED_OVER", 0)) {
        r = VK_ERROR_FEATURE_NOT_PRESENT; over = 1;
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VRED("compute program %016llx takes %u bytes of shared memory, the device at most %u: not made, its dispatches are skipped (the first 16 are logged; the count is in the pipeline line)", (unsigned long long)cs->key, cs->e->shared, smax);
    } else if (!csm) { r = VK_ERROR_INITIALIZATION_FAILED; }
    else {
        int bs = build_begin("compute pipeline", cs->key, 0);
        if (g_pw_probe && prewarm) ci.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
        r = vk.vkCreateComputePipelines(V.dev, g_pc, 1, &ci, NULL, &p);
        if (g_pw_probe && prewarm) {
            uint64_t t = now_ns();
            VkResult first = r;
            if (r == VK_PIPELINE_COMPILE_REQUIRED) {
                ci.flags &= ~VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
                r = vk.vkCreateComputePipelines(V.dev, g_pc, 1, &ci, NULL, &p);
            }
            pw_probe_note(1, first, r, t0, t);
        }
        build_end(bs);
    }
    pthread_mutex_lock(&g_mu);
    if (over) { p = VK_NULL_HANDLE; g_ncs_over++; } else if (r) { p = VK_NULL_HANDLE; g_nfail++; } else { g_ncs++; g_made++; if (!prewarm && !async) g_frame_made++; }
    { uint64_t dns = now_ns() - t0; g_create_ms += dns / 1e6; if (!prewarm && !async) g_create_ns += dns; }
    __atomic_store_n(&g->p, p, __ATOMIC_RELEASE); __atomic_store_n(&g->busy, 0, __ATOMIC_RELEASE); pthread_cond_broadcast(&g_busy_cv);
    pthread_mutex_unlock(&g_mu);
    if (r && !over) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VRED("compute pipeline %016llx: %d; its dispatches are skipped", (unsigned long long)cs->key, r); }
    { double ms_ = (now_ns() - t0) / 1e6; static _Atomic int n; if (!r && ms_ > 50 && atomic_fetch_add(&n, 1) < 200) VLOG("compute pipeline %016llx took %.0f ms%s", (unsigned long long)cs->key, ms_, prewarm ? " (prewarm)" : async ? " in the background (asynchronous)" : "");
      // (noted before the save, so the save that follows a long one has its key: until 2026-11-15 the save came first and the key waited for the next one)
      if (!prewarm && !over) pw_note_cs(cs, umask, smask);   // (one not made stays out of the prewarm list)
      if (!prewarm && !r && ms_ > 1000) vka_pso_save(2); }
}
static VkPipeline cs_request(vka_shader *cs, const vka_layout *lay, uint64_t umask, uint64_t smask, int frame) {
    int made;
    prep_wait();
    uint64_t start = g_run ? now_ns() : 0;
    VkPipeline p = cs_obtain(cs, lay, 0, &made, umask, smask, frame);
    uint64_t dt = start ? now_ns() - start : 0;
    if (dt >= 16000000 && (int)atomic_fetch_add(&g_cs_slow, 1) < VKA_ENV("DM_VK_PREWARM_WHY", 64)) {
        uint64_t masks[2] = {umask, smask};
        pwrec r = {.kind = VKA_PW_CS, .key = {cs->key}, .klen = (umask | smask) ? VKA_PW_CS_MASKS : 0};
        VLOG("pipeline stall frame %llu: compute %.1f ms, %s, shader %016llx",
             (unsigned long long)vka_exec_frame(), dt / 1e6,
             made ? vkpr_reason(g_pw_load, g_pw_load_len, &r, masks) : "existing entry or module",
             (unsigned long long)cs->key);
    }
    return p;
}
VkPipeline vka_cs_pipeline(vka_shader *cs, const vka_layout *lay) { return cs_request(cs, lay, 0, 0, 0); }
VkPipeline vka_cs_pipeline_frame(vka_shader *cs, const vka_layout *lay) { return cs_request(cs, lay, 0, 0, 1); }
VkPipeline vka_cs_pipeline_img(vka_shader *cs, const vka_layout *lay, uint64_t umask, uint64_t smask, int may_skip) { return cs_request(cs, lay, umask, smask, may_skip); }

enum { TRIM_BATCH = 128, TRIM_AGES = 32 };
static size_t trim_target(size_t live, int limit, const size_t *aged, unsigned min_age, unsigned *cutoff) {
    size_t target = live > (size_t)limit ? live - (size_t)limit : 0;
    if (target > TRIM_BATCH) target = TRIM_BATCH;
    *cutoff = TRIM_AGES - 1;
    size_t eligible = aged[*cutoff];
    while (*cutoff > min_age && eligible < target) eligible += aged[--*cutoff];
    return target < eligible ? target : eligible;
}
static void retire_pipelines(const VkPipeline *retired, const uint64_t *uses, size_t count, size_t live, const char *type, int limit) {
    if (!count) return;
    // Later lookups build a new handle. Where the exact
    // last use is known, unrelated reserved submissions need not hold it alive.
    uint64_t fence = vka_fence_last();
    for (size_t i = 0; i < count; i++) vka_after(uses && uses[i] ? uses[i] : fence, destroy_linked_pipeline, (void *)(uintptr_t)retired[i]);
    VLOG("pipeline cache trim: %zu idle %s pipelines retired (%zu live before trim, target %d)", count, type, live, limit);
}
static unsigned age_bucket(uint64_t age) { return age < TRIM_AGES ? (unsigned)age : TRIM_AGES - 1; }

static uint64_t pipeline_rank(gval *g, uint64_t now, unsigned interval, unsigned keep, int pressure,
                              uint64_t available, size_t *fresh, uint64_t done, unsigned *pending) {
    uint64_t used = atomic_load_explicit(&g->used, memory_order_relaxed);
    uint64_t age = vkpg_pipeline_age(now, used, interval);
    if (pressure && (vkpg_keep_fresh(age, g->created, used, available) ||
                     vkpg_keep_rebuilt(age, g->rebuilt, available) ||
                     age < vkpg_reuse_window(available, g->large, g->slow, g->reused, g->rebuilt, g->small))) return 0;
    if (pressure && keep == 1 && vkpg_pending_use(age, g->last_fence, done)) {
        (*pending)++;
        return 0;
    }
    if (pressure && age == 1 && g->large && g->created == used && keep == 1) {
        if (!*fresh) return 0;
        (*fresh)--;
    }
    return pressure ? vkpg_retire_rank(age, keep, g->large, g->slow, g->reused) : age;
}

static void trim_pipelines(kmap *map, int limit, uint64_t epoch, unsigned interval, unsigned min_age, const char *type, uint64_t available) {
    if (limit <= 0) return;
    VkPipeline retired[TRIM_BATCH];
    size_t nr = 0, live = 0;
    pthread_mutex_lock(&g_mu);
    uint64_t uses[TRIM_BATCH];
    int track = V.qcom_old && map == &g_gfx;
    int pressure = track && interval == 1;
    // Use the same completed fence in both passes over the map.
    uint64_t done = pressure ? vka_done() : 0;
    unsigned pending = 0, ignored = 0;
    if (map->n > (size_t)limit) {
        size_t aged[TRIM_AGES] = {0};
        // Apply the same quota in map order to both the histogram and selection.
        size_t fresh = vkpg_fresh_quota(available, TRIM_BATCH);
        // Keep the most recent work, and never evict a
        // linked pipeline while the optimizer may still replace it.
        for (size_t i = 0; i < map->cap; i++) {
            gval *g = map->e[i].val;
            if (!g || !g->p) continue;
            live++;
            if (g->busy || g->optimizing) continue;
            uint64_t age = pipeline_rank(g, epoch, interval, min_age, pressure, available, &fresh, done, &pending);
            aged[age_bucket(age)]++;
        }
        if (live > (size_t)limit) {
            unsigned age_cutoff;
            size_t target = trim_target(live, limit, aged, min_age, &age_cutoff);
            // Reserve room for every handle ranked above the cutoff even
            // when the map happens to visit ties first.
            fresh = vkpg_fresh_quota(available, TRIM_BATCH);
            size_t ties = target;
            if (pressure) for (unsigned j = age_cutoff + 1; j < TRIM_AGES; j++) ties -= aged[j];
            for (size_t i = 0; i < map->cap && nr < target; i++) {
                gval *g = map->e[i].val;
                if (!g || !g->p || g->busy || g->optimizing) continue;
                unsigned rank = age_bucket(pipeline_rank(g, epoch, interval, min_age, pressure, available, &fresh, done, &ignored));
                if (rank < age_cutoff) continue;
                if (pressure && rank == age_cutoff) {
                    if (!ties) continue;
                    ties--;
                }
                if (track) {
                    uses[nr] = g->last_fence;
                    g->retired_at = epoch;
                    g->critical = pressure && available < VKPG_MEM_FREE_MB;
                    atomic_fetch_add(&g_retired, 1);
                }
                retired[nr++] = __atomic_exchange_n(&g->p, VK_NULL_HANDLE, __ATOMIC_ACQ_REL);
                __atomic_store_n(&g->linked, 0, __ATOMIC_RELEASE);
                __atomic_store_n(&g->evicted, 1, __ATOMIC_RELEASE);
            }
        }
    }
    pthread_mutex_unlock(&g_mu);
    if (pressure && (nr || pending)) {
        static unsigned reports;
        int log_limit = VKA_ENV("DM_VK_PREWARM_WHY", 64);
        if (log_limit > 0 && reports++ < (unsigned)log_limit)
            VLOG("graphics pressure frame %llu: %zu retired of %zu live at %llu MiB available, keep %u, %u still in flight",
                 (unsigned long long)epoch, nr, live, (unsigned long long)available, min_age, pending);
    }
    retire_pipelines(retired, track ? uses : NULL, nr, live, type, limit);
}

static int live_library(const ment *e) {
    return e->val && e->val != LIB_BUSY && e->val != LIB_REFUSED;
}
static void trim_libraries(int limit, uint64_t epoch) {
    if (limit <= 0 || !V.gpl) return;
    VkPipeline retired[TRIM_BATCH];
    size_t nr = 0, live = 0, aged[TRIM_AGES] = {0};
    pthread_mutex_lock(&g_mu);
    // A linker may already have taken a library from the map and still need it.
    if (g_gpl_linkers) { pthread_mutex_unlock(&g_mu); return; }
    for (int l = 0; l < NLIB; l++) for (size_t i = 0; i < g_lib[l].cap; i++) {
        ment *e = &g_lib[l].e[i];
        if (live_library(e)) { live++; aged[age_bucket(epoch - e->used)]++; }
    }
    unsigned age_cutoff;
    size_t target = trim_target(live, limit, aged, 2, &age_cutoff);
    for (int l = 0; l < NLIB && nr < target; l++) for (size_t i = 0; i < g_lib[l].cap && nr < target; i++) {
        ment *e = &g_lib[l].e[i];
        if (live_library(e) && epoch - e->used >= age_cutoff) {
            retired[nr++] = (VkPipeline)e->val;
            e->val = NULL;   // keep the key's slot for the next link
        }
    }
    pthread_mutex_unlock(&g_mu);
    retire_pipelines(retired, NULL, nr, live, "library", limit);
}

void vka_pso_trim(void) {
    if (!pc_ready()) return;
    static uint64_t previous;
    uint64_t frame = V.qcom_old ? vka_exec_frame() : vka_frame();
    static uint64_t checked, keys, last_growth;
    if (frame == checked) return;
    checked = frame;
    if (g_run) {
        static uint64_t audio;
        static uint32_t slow;
        uint64_t under = dm_audio_starved ? dm_audio_starved() : 0;
        uint32_t stalls = atomic_load(&g_slow) + atomic_load(&g_cs_slow);
        static unsigned audio_reports;
        int log_limit = under != audio ? VKA_ENV("DM_VK_PREWARM_WHY", 64) : 0;
        if (log_limit > 0 && audio_reports < (unsigned)log_limit) {
            audio_reports++;
            VLOG("audio underruns at replay frame %llu: %llu since previous check, %u slow lookups, preparation %d",
                 (unsigned long long)vka_exec_frame(), (unsigned long long)(under - audio),
                 stalls - slow, atomic_load(&g_prep));
        }
        static vkpr_pace pace;
        uint64_t now = now_ns();
        int lag = vkpr_lag(&pace, now);
        if (lag && now >= atomic_load(&g_pressure_until)) atomic_fetch_add(&g_pace_backoffs, 1);
        if (lag || stalls != slow || under - audio >= 2)
            atomic_store(&g_pressure_until, now + 500000000ull);
        if (under - audio >= 2 && !atomic_load(&g_prep))
            atomic_store(&g_audio_until, now + 50000000ull);
        audio = under;
        slow = stalls;
    }
    int limit = VKA_ENV("DM_VK_GFX_CACHE_MAX", -1);
    // Older Qualcomm drivers can retain 24 MiB or more per graphics handle.
    // Check during a burst and for the next two frames as those handles age.
    // Count distinct keys so rebuilding evictions cannot trigger another burst.
    int pressure = 0;
    if (V.qcom_old) {
        uint64_t total = atomic_load_explicit(&g_gfx_keys, memory_order_relaxed);
        uint64_t added = total - keys;
        keys = total;
        if (added) last_growth = frame;
        if (limit < 0 && (frame - last_growth <= 2 || frame - previous >= 30)) {
            uint64_t available = mem_avail_mb();
            pressure = vkpg_gfx_pressure(available);
            if (pressure) trim_pipelines(&g_gfx, VKPG_GFX_PRESSURE_TARGET, frame, 1, vkpg_gfx_keep_frames(added), "graphics", available);
        }
    }
    if (frame - previous < 30) return;
    previous = frame;
    uint64_t epoch = atomic_fetch_add_explicit(&g_pso_epoch, 1, memory_order_relaxed) + 1;
    int saver = VKA_ENV("DM_VK_RAM_SAVER", 0);
    if (!pressure) trim_pipelines(&g_gfx, limit < 0 ? (saver ? 1536 : 4096) : limit,
                                  V.qcom_old ? frame : epoch, V.qcom_old ? 30 : 1, 2, "graphics", 0);
    trim_pipelines(&g_cs, VKA_ENV("DM_VK_CS_CACHE_MAX", saver ? 384 : 1024), epoch, 1, 2, "compute", 0);
    trim_libraries(VKA_ENV("DM_VK_GPL_CACHE_MAX", saver ? 1024 : 3072), epoch);
}
#endif
