// Shaders of the Vulkan replay: the game's library (android/SHADERS.md), its entries as VkShaderModules, and NVN programs resolved to one shader per stage.
// The library is <pack folder>/shaders/v-<DMSH_VK_CHAIN>/dmsh_vk.lib beside its inputs.tsv (the pack folder is the one the modules came from, dm_module_dir), or the file
// DM_VK_SHLIB names. One whose chain, Vulkan chain or game is not this host's is refused with a [RED] line: the game runs on with no draws. While this version's library is
// not in the pack yet (the app's delta update makes it, android/SHADERS.md#delta-updates), another v-<V>/ of the pack whose header carries this host's DMSH_VK_ABI is played
// instead (the newest): what the replay reads of it is the same; the new library is taken from the next start. Modules are made at a program's first draw (the submit
// thread), not at nvnProgramSetShaders
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_tess.h"
#include "vka_memu_spv.h"
#include "../nvn/nvn_mtl.h"
#include "../nvn/dmsh_chain.h"
#include "../nvn/dmsh_chain_vk.h"
#include "game_profile.h"
#include "vka_spvpatch.h"
#include "spv_gmcache.h"
#include "spv_flatfs.h"   // DM_VK_FLAT_FS: a pixel shader's flat stand-in (vka_shader_flat_module)
#include "spv_gmpage.h"   // DM_SPV_GMPAGE (port of droidnative 6bbfcc20)
#include "spv_cdim.h"
#include "spv_fsum.h"
#include "vka_layerreq.h"
#include "plat/plat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
// DM_VK_SPV_OVERRIDE=<original.spv>=<replacement.spv>[,…] (diagnostic, restart, at most 8 pairs): a library module whose SPIR-V is byte for byte the original is replaced by the
// replacement before every rewrite here, to bisect a shader's arithmetic on the device (an edited spirv-dis / spirv-as of one variant; match by content, so no key is needed)
static struct { uint32_t *o, *n; size_t on, nn; } g_ovr[8]; static int g_novr; static pthread_once_t g_ovr_once = PTHREAD_ONCE_INIT;
static uint32_t *ovr_read(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb"); if (!f) { VRED("DM_VK_SPV_OVERRIDE: %s not readable", path); return NULL; }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET); uint32_t *w = sz >= 20 && sz % 4 == 0 ? malloc((size_t)sz) : NULL;
    if (w && fread(w, 1, (size_t)sz, f) != (size_t)sz) { free(w); w = NULL; }
    fclose(f); if (!w || w[0] != 0x07230203u) { VRED("DM_VK_SPV_OVERRIDE: %s is not SPIR-V", path); free(w); return NULL; }
    *n = (size_t)sz; return w;
}
static void ovr_load(void) {
    char b[2048]; if (!vka_env_str("DM_VK_SPV_OVERRIDE", b, sizeof b) || !*b) return;
    for (char *save = NULL, *pair = strtok_r(b, ",", &save); pair && g_novr < 8; pair = strtok_r(NULL, ",", &save)) {
        char *eq = strchr(pair, '='); if (!eq) continue; *eq = 0;
        size_t on = 0, nn = 0; uint32_t *o = ovr_read(pair, &on), *n = o ? ovr_read(eq + 1, &nn) : NULL;
        if (!n) { free(o); continue; }
        g_ovr[g_novr].o = o; g_ovr[g_novr].on = on; g_ovr[g_novr].n = n; g_ovr[g_novr].nn = nn; g_novr++;
        VLOG("DM_VK_SPV_OVERRIDE: modules equal to %s (%zu bytes) become %s (%zu bytes)", pair, on, eq + 1, nn);
    }
}
// Raw global memory helpers keep their last pool table entry range and delta in private words (spv_gmcache.h). DM_SPV_GMCACHE=0: as translated
static void gmcache_fit(uint32_t **w, size_t *nb) {
    if (!*w || !VKA_ENV("DM_SPV_GMCACHE", 1)) return;
    size_t nw = *nb / 4;
    if (nw < 5 || !spv_gmcache_wanted(*w, nw)) return;
    size_t cap = nw + SPV_GMCACHE_EXTRA(SPV_GMCACHE_MAX);
    uint32_t *s = malloc(4 * (size_t)(*w)[3] * 4), *o = malloc(cap * 4); int why = 0;
    size_t k = s && o ? spv_gmcache_ex(*w, nw, s, o, cap, &why, VKA_ENV("DM_VK_XLATE_GREG", 1) != 0) : 0; free(s);   // DM_VK_XLATE_GREG=0: only modules wholly in form
    if (!k) { free(o); static _Atomic int told; if (why && !atomic_exchange(&told, 1)) VLOG("raw global memory helpers not in the translator form (%d), made as translated (said once)", why); return; }
    static _Atomic int logged; if (!atomic_exchange(&logged, 1)) VLOG("raw global memory helpers keep their last entry range and delta in private words (DM_SPV_GMCACHE=0: as translated)");
    free(*w); *w = o; *nb = k * 4;
}
// Raw global memory helpers look a missed address up in the page map after the pool table (vka_gmem.h vka_gmem_pages) before their 13-step search (spv_gmpage.h; port of
// droidnative 6bbfcc20: Ocarina of Time's compute searched ~150,000 times a frame). DM_SPV_GMPAGE=1 (restart, default 0); vka_draw.c gmem_map adds the map to the table
static void gmpage_fit(uint32_t **w, size_t *nb) {
    if (!*w || !VKA_ENV("DM_SPV_GMPAGE", 0)) return;
    size_t nw = *nb / 4;
    if (nw < 5 || !spv_gmcache_wanted(*w, nw)) return;   // (the same helpers: a module without them is left)
    size_t cap = nw + SPV_GMPAGE_EXTRA(SPV_GMPAGE_MAX);
    uint32_t *s = malloc(2 * (size_t)(*w)[3] * 4), *o = malloc(cap * 4); int why = 0;
    size_t k = s && o ? spv_gmpage(*w, nw, s, o, cap, &why) : 0; free(s);
    if (!k) { free(o); static _Atomic int told; if (why && !atomic_exchange(&told, 1)) VLOG("raw global memory helpers not given the page map (%d), made without it (said once)", why); return; }
    static _Atomic int logged; if (!atomic_exchange(&logged, 1)) VLOG("raw global memory helpers read the page map after the pool table before they search (DM_SPV_GMPAGE)");
    free(*w); *w = o; *nb = k * 4;
}
static uint32_t *spv_get(const vka_shlib *L, const dmsh_vk_module *m, size_t *nb, char *err, size_t errn) {
    size_t n = 0; uint32_t *w = vka_shlib_spirv(L, m, &n, err, errn);
    pthread_once(&g_ovr_once, ovr_load);
    for (int i = 0; w && i < g_novr; i++) if (n == g_ovr[i].on && !memcmp(w, g_ovr[i].o, n)) {
        uint32_t *r = malloc(g_ovr[i].nn); if (!r) break;
        memcpy(r, g_ovr[i].n, g_ovr[i].nn); free(w); w = r; n = g_ovr[i].nn;
        static _Atomic int k; if (atomic_fetch_add(&k, 1) < 16) VLOG("DM_VK_SPV_OVERRIDE: a module of variant %u replaced (pair %d)", m->variant, i);
        break;
    }
    // DM_VK_FRONT_FLIP (restart): 1 = gl_FrontFacing negated, 2 = always front (default for Echoes of Wisdom on PowerVR), 0 = as the driver gives it (vka_spv_front_flip says why)
    int ffm = w ? VKA_ENV("DM_VK_FRONT_FLIP", DM_GAME_PROGRAM_ID == UINT64_C(0x01008CF01BAAC000) && V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY ? 2 : 0) : 0;
    if (ffm == 1 || ffm == 2) {
        size_t on = 0; uint32_t *o = vka_spv_front_flip(w, n / 4, ffm, &on);
        if (o) { free(w); w = o; n = on * 4; static _Atomic int k; if (!atomic_fetch_add(&k, 1)) VLOG("gl_FrontFacing %s in the pixel shaders that read it (DM_VK_FRONT_FLIP=%d)", ffm == 2 ? "always front" : "negated", ffm); }
    }
    // DM_VK_S2F_MASK (restart; default 1 on PowerVR): float(select(b, -1, 0)) as a float select, the driver converts it as +1 (vka_spv_s2f_mask, shirai91/nx2android 0d7c28b)
    if (w && VKA_ENV("DM_VK_S2F_MASK", V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY)) {
        size_t on = 0; uint32_t sites = 0, *o = vka_spv_s2f_mask(w, n / 4, &on, &sites);
        if (o) { free(w); w = o; n = on * 4; static _Atomic uint64_t mods; uint64_t m = atomic_fetch_add(&mods, 1) + 1;
                 if (!(m & (m - 1))) VLOG("float(select(b, -1, 0)) rewritten as a float select in %llu modules (DM_VK_S2F_MASK; this one: %u)", (unsigned long long)m, sites); }
    }
    // DM_VK_DERIV_NATIVE (restart; default 0): the shader's own ddx / ddy, which the translator emits as a subgroup shuffle (lane ^ 1 / ^ 2) and a lane table, made
    // OpDPdxFine / OpDPdyFine (vka_spv_deriv_native, bcdec/DERIV-NATIVE-2026-12-08.md). Before TXD_SWAP so it checks the translator's own output; the two do not meet
    // (TXD_SWAP changes only the Grad operands of samples, this pass only the shuffle call and the FAdd after it)
    if (w && VKA_ENV("DM_VK_DERIV_NATIVE", 0)) {
        size_t on = 0; uint32_t dn = 0, lf = 0, *o = vka_spv_deriv_native(w, n / 4, &on, &dn, &lf);
        if (o) { free(w); w = o; n = on * 4; }
        if (dn || lf) { static _Atomic uint64_t mods, don, lft; uint64_t m = atomic_fetch_add(&mods, 1) + 1, d = atomic_fetch_add(&don, dn) + dn, l = atomic_fetch_add(&lft, lf) + lf;
                        if (!(m & (m - 1))) VLOG("native derivatives: %llu modules, %llu shuffle chains replaced, %llu left (DM_VK_DERIV_NATIVE)", (unsigned long long)m, (unsigned long long)d, (unsigned long long)l); }
    }
    // DM_VK_TXD_SWAP (restart; default 0): TXD's derivative registers are interleaved (dPdx.x, dPdy.x, dPdx.y, dPdy.y), the translator reads them in order; each 2D Grad pair
    // de-interleaved (vka_spv_txd_swap, bcdec/TXD-GRADIENT-2026-12-08.md). Game modules only: the host's own shaders do not come through here
    if (w && VKA_ENV("DM_VK_TXD_SWAP", 0)) {
        size_t on = 0; uint32_t fx = 0, lf = 0, *o = vka_spv_txd_swap(w, n / 4, &on, &fx, &lf);
        if (o) { free(w); w = o; n = on * 4; }
        if (fx || lf) { static _Atomic uint64_t mods, fixd, lft; uint64_t m = atomic_fetch_add(&mods, 1) + 1, f = atomic_fetch_add(&fixd, fx) + fx, l = atomic_fetch_add(&lft, lf) + lf;
                        if (!(m & (m - 1))) VLOG("TXD swap: %llu modules, %llu gradient samples fixed (2D), %llu left (1D/3D/cube) (DM_VK_TXD_SWAP)", (unsigned long long)m, (unsigned long long)f, (unsigned long long)l); }
    }
    // DM_VK_FP16 (restart; experiment, default 0): 1 = pixel shaders' float operations RelaxedPrecision (the driver may run them at 16 bits), 2 = also compute shaders
    int f16 = w ? VKA_ENV("DM_VK_FP16", 0) : 0;
    if (f16 == 1 || f16 == 2) {
        size_t on = 0, cnt = 0; uint32_t *o = vka_spv_relax(w, n / 4, f16, &on, &cnt);
        if (o) { free(w); w = o; n = on * 4; static _Atomic uint64_t mods, ops; uint64_t m = atomic_fetch_add(&mods, 1) + 1, t = atomic_fetch_add(&ops, cnt) + cnt;
                 if (!(m & (m - 1))) VLOG("DM_VK_FP16=%d: %llu modules, %llu float results RelaxedPrecision", f16, (unsigned long long)m, (unsigned long long)t); }
    }
    gmpage_fit(&w, &n);   // before gmcache_fit, as in droidnative (test_spv_gmpage: spv_gmcache still takes the result)
    gmcache_fit(&w, &n);
    if (w && nb) *nb = n;
    return w;
}
// DM_VK_PSO_HASH: each module's SPIR-V hash by handle, for vka_pso.c's per-pipeline fingerprint (are a run's pipelines the same bytes as the last run's)
enum { NMH = 1 << 16 };
static struct { uint64_t m, h; } g_mh[NMH]; static pthread_mutex_t g_mh_mu = PTHREAD_MUTEX_INITIALIZER;
static VkResult mod_create(const VkShaderModuleCreateInfo *ci, VkShaderModule *mod) {
    VkResult r = vk.vkCreateShaderModule(V.dev, ci, NULL, mod);
    if (!r) { uint64_t h = 1469598103934665603ull; const uint8_t *b = (const uint8_t *)ci->pCode; for (size_t i = 0; i < ci->codeSize; i++) h = (h ^ b[i]) * 1099511628211ull;
              uint64_t k = (uint64_t)(uintptr_t)*mod; pthread_mutex_lock(&g_mh_mu);
              for (uint32_t i = (uint32_t)(k * 0x9E3779B97F4A7C15ull >> 48), n = 0; n < NMH; n++, i = (i + 1) & (NMH - 1)) if (!g_mh[i].m || g_mh[i].m == k) { g_mh[i].m = k; g_mh[i].h = h; break; }
              pthread_mutex_unlock(&g_mh_mu); }
    return r;
}
uint64_t vka_module_hash(VkShaderModule mod) {
    uint64_t k = (uint64_t)(uintptr_t)mod, h = 0; pthread_mutex_lock(&g_mh_mu);
    for (uint32_t i = (uint32_t)(k * 0x9E3779B97F4A7C15ull >> 48), n = 0; n < NMH; n++, i = (i + 1) & (NMH - 1)) { if (g_mh[i].m == k) { h = g_mh[i].h; break; } if (!g_mh[i].m) break; }
    pthread_mutex_unlock(&g_mh_mu); return h;
}
#include <sys/stat.h>
#include <time.h>

static vka_shlib g_mod_lib;
static vka_shlib g_sibling_lib[256];
static unsigned g_sibling_count;
static vka_shlib g_lib; static int g_lib_state;   // 0 not tried, 1 loaded, -1 none
static int g_kept;                                  // the library is one a sample kept (sampled-keep.json beside it, lib_load): the layer verifies the shaders played (vka_prog_shaders)
// A retained library can need the current layer even for keys present in both libraries.
static int repair_library(void) { return vka_shlib_may_need_repair(&g_lib, g_kept); }
static int repair_entry(const dmsh_vk_entry *e) {
    return e && vka_repair_mask(&g_lib, g_kept, &e, 1);
}
static int g_lib_empty; static dmsh_vk_header g_lib_empty_h;   // no library in the pack: an empty one played, every shader from the run-time layer (lib_load)
static const char *layer_root(void); static void layer_map(const char *root);
static void layer_drop(void *obj) { vka_shlib_close(obj); free(obj); }
static vka_lylife g_ly = VKA_LYLIFE_INIT(layer_drop);   // the run-time layer's mappings (vka_layerreq.h): the current one, and replaced ones while a lookup still holds them
static _Atomic unsigned g_layer_gen; static time_t g_layer_polled; static struct stat g_layer_stat; static unsigned g_layer_n;
static char g_lib_path[1024];                       // the library loaded (vka_shader_lib_path)
static _Atomic int g_check_due;                     // DM_VK_SHLIB_CHECK: the check is to run (lib_ready)
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

// How each stage runs the subgroup operations of a library built for sg lanes (DMSH_VK_F_SUBGROUP shaders). A module built for 64 lanes splits ballots and shuffles into
// 32-lane halves, so it is right on 32 or 64 lanes; one built for n lanes, on n. Per stage, in this order: no subgroup operations in the stage on this device = rewritten
// as one-invocation subgroups (single_lane); a size the library is right for that the device may vary and lets a pipeline pin (subgroupSizeControl, the stage in
// requiredSubgroupSizeStages) = pinned to it (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo, vka_pso.c); the device's fixed size right for the library = as built;
// otherwise (a wrong or varying size that cannot be pinned) = one-invocation subgroups too. Mesa Turnip on the Adreno 840 reports 128 lanes (64-128) with fragment and
// compute pinnable: before this, every stage ran the 64-lane modules at up to 128 lanes (black cave walls in DKB); now fragment and compute are pinned to 64 and the
// vertex, tessellation and geometry stages run one-lane subgroups, as on Qualcomm's driver (which has none in those stages). DM_VK_SUBGROUP_PIN (restart): 0 = no pinning,
// 1 = every stage the device lets pin (default), any other value = a VkShaderStageFlags mask of the stages that may pin (0x30: fragment and compute)
static uint32_t g_sg_pin[8]; static uint8_t g_sg_one[8];   // by DMSH_VK_STAGE_*
static const uint32_t g_stage_bit[8] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_GEOMETRY_BIT,
                                        VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT, VK_SHADER_STAGE_TASK_BIT_EXT, VK_SHADER_STAGE_MESH_BIT_EXT};
static void sg_plan(unsigned sg) {
    static const char *const nm[8] = {"vertex", "tess control", "tess evaluation", "geometry", "fragment", "compute", "task", "mesh"};
#define SG_OK(n) (sg == 64 ? ((n) == 32 || (n) == 64) : (n) == sg)
    // Echoes of Wisdom: 0 (every stage one lane). Its lit pass ORs each tile's light mask across 32 lanes by shuffles (1..16); pinned at 64 on the Pixel 10 Pro XL's
    // PowerVR the torches lit nothing, one lane lights the room as on the Switch (2026-11-10, ECHOES-LOGS-2026-11-10.md)
    unsigned pin = 0; int pm = VKA_ENV("DM_VK_SUBGROUP_PIN", DM_GAME_PROGRAM_ID == UINT64_C(0x01008CF01BAAC000) ? 0 : 1); uint32_t pin_stages = pm == 1 ? V.subgroup_req_stages : V.subgroup_req_stages & (uint32_t)pm;
    if (V.subgroup_min != V.subgroup_max && pin_stages)
        for (unsigned c = sg; c >= 32 && !pin; c /= 2) if (SG_OK(c) && c >= V.subgroup_min && c <= V.subgroup_max) pin = c;
    // Turnip's geometry stage computes subgroup operations wrong at a pinned 64 (T30, Mesa 26.3: DKB's terrain culling GS 5d537f7630ec3671 left the cave walls black; one-lane
    // subgroups there drew them right, with every other stage pinned). Eden leaves geometry out of Turnip's subgroup stages too. DM_VK_SUBGROUP_GS (restart): 0 = the geometry
    // stage runs one-lane subgroups, 1 = as the device reports; default 0 on VK_DRIVER_ID_MESA_TURNIP, 1 on other drivers
    uint32_t stages = V.subgroup_stages;
    if (!VKA_ENV("DM_VK_SUBGROUP_GS", V.driver_id != VK_DRIVER_ID_MESA_TURNIP)) stages &= ~(uint32_t)VK_SHADER_STAGE_GEOMETRY_BIT;
    char q[256]; size_t qn = 0; q[0] = 0; int one_new = 0;
    for (int i = 0; i < 8; i++) {
        if (i >= DMSH_VK_STAGE_TS && !V.mesh) continue;
        uint32_t b = g_stage_bit[i]; g_sg_pin[i] = 0; g_sg_one[i] = 0;
        if (!(stages & b)) g_sg_one[i] = 1;
        else if (pin && (pin_stages & b)) g_sg_pin[i] = pin;
        else if (!SG_OK(V.subgroup_size) || V.subgroup_min != V.subgroup_max) g_sg_one[i] = 1, one_new = 1;
        qn += (size_t)snprintf(q + qn, sizeof q - qn, "%s%s %s", i ? ", " : "", nm[i], g_sg_one[i] ? "one lane" : g_sg_pin[i] ? (pin == 64 ? "pinned 64" : "pinned 32") : "as built");
        if (qn >= sizeof q) qn = sizeof q - 1;
    }
#undef SG_OK
    VLOG("subgroup shaders (built for %u lanes; the device's %u, %u-%u, pinnable in %#x, pinned in %#x): %s", sg, V.subgroup_size, V.subgroup_min, V.subgroup_max, V.subgroup_req_stages, pin ? pin_stages : 0, q);
    if (one_new) VLOG("subgroup shaders: stages whose subgroup size is wrong for the library or varies unpinned run them as one-invocation subgroups");
}
uint32_t vka_shader_sg_pin(int stage) { return stage >= 0 && stage < 8 ? g_sg_pin[stage] : 0; }

// Compute shaders' subgroup shuffles through workgroup memory (the library's DMSH_VK_MOD_SHUFFLE_LDS modules, vk_android_spv.py shuffle_lds). Turnip has no
// arbitrary-index shuffle instruction: ir3 makes each OpGroupNonUniformShuffle a loop of rotates, one pass per distinct (index - lane) in the subgroup, and the translator's
// LDSM / MOVM gathers take up to 24 (agl's upscaler network in DKB, 14a8aaf3e0a9edbd: 10.7 ms a dispatch on the Adreno 840, 2.0 ms with the module through workgroup
// memory). Qualcomm's driver shuffles natively and runs the base module faster (1.7 ms against 1.9). DM_VK_SHUFFLE_LDS (restart): 1 = those modules, 0 = the base ones;
// 2 = multi-subgroup workgroups except HMMA. Old Qualcomm drivers can spend hundreds of milliseconds on a full-screen tile kernel with native shuffles,
// while their single-subgroup kernels compile faster and HMMA runs faster with native shuffles. Default 1 on Turnip, 2 on old Qualcomm, 0 otherwise. Needs DMSH_VK_SHARED_MAX bytes of shared memory (the library keeps the modules within it).
// Those modules index workgroup memory by SubgroupId * SubgroupSize + lane. A shader whose subgroup operations run as one-invocation subgroups (single_lane) takes the
// base module instead (cs_variant): the rewrite makes SubgroupSize 1 and the lane 0 but leaves SubgroupId, so every invocation of a subgroup would share one slot
static int g_shuffle_lds = -1;
static void shuffle_plan(void) {
    const char *ev = getenv("DM_VK_SHUFFLE_LDS");
    // PowerVR D-Series (Pixel 10, DXT-48-1536): agl's upscaler network 77-81 ms a frame with the instruction, 25-27 ms through workgroup memory
    int want = ev && *ev ? atoi(ev) : V.driver_id == VK_DRIVER_ID_MESA_TURNIP || V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY ? 1 : V.qcom_old ? 2 : 0;
    int fits = V.props.limits.maxComputeSharedMemorySize >= DMSH_VK_SHARED_MAX;
    g_shuffle_lds = !fits || !want ? 0 : want == 2 ? 2 : 1;
    VLOG("compute subgroup shuffles: %s", g_shuffle_lds == 2 ? "through workgroup memory for multi-subgroup kernels except HMMA" : g_shuffle_lds ? "through workgroup memory where the library has the module (DM_VK_SHUFFLE_LDS=0: the instruction)"
         : want ? "the instruction (the device's shared memory is under DMSH_VK_SHARED_MAX)" : "the instruction (DM_VK_SHUFFLE_LDS=1: through workgroup memory)");
}
// DM_VK_ONE_LANE_BASE (restart; default 1): 1 = a one-lane compute shader takes the base module, and single_lane leaves a module that addresses whole subgroups as built;
// 0 = neither (the shuffle module is rewritten like any other)
static int g_one_lane_base = -1;
static int one_lane_base(void) {
    if (g_one_lane_base < 0) { const char *ev = getenv("DM_VK_ONE_LANE_BASE"); g_one_lane_base = !(ev && *ev && !atoi(ev)); }
    return g_one_lane_base;
}
static int one_lane_forced(uint64_t key);
static int runs_one_lane(uint64_t key, int stage) { return stage >= 0 && stage < 8 && (g_sg_one[stage] || one_lane_forced(key)); }   // single_lane rewrites its modules
static int one_lane_pick_base(const vka_shader *s) { return (s->e->flags & DMSH_VK_F_SUBGROUP) && one_lane_base() && runs_one_lane(s->key, s->e->stage); }
// The compute module variant a pipeline of s uses: DMSH_VK_MOD_SHUFFLE_LDS where the device takes it and the shader does not run as one lane, else the base
static int cs_variant(const vka_shader *s) {
    if (g_shuffle_lds < 0) shuffle_plan();
    uint32_t lanes = g_sg_pin[DMSH_VK_STAGE_CS] ? g_sg_pin[DMSH_VK_STAGE_CS] : V.subgroup_size;
    if (!vka_shuffle_wanted(s->e, g_shuffle_lds, lanes) || !vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_SHUFFLE_LDS)) return DMSH_VK_MOD_BASE;
    if (!one_lane_pick_base(s)) return DMSH_VK_MOD_SHUFFLE_LDS;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static uint64_t seen[32]; static int nseen; int fresh = 1;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < nseen; i++) if (seen[i] == s->key) fresh = 0;
    if (fresh && nseen < 32) seen[nseen++] = s->key; else fresh = 0;
    pthread_mutex_unlock(&mu);
    if (fresh) VLOG("shader %016llx: the base module (one-invocation subgroups; DM_VK_ONE_LANE_BASE)", (unsigned long long)s->key);
    return DMSH_VK_MOD_BASE;
}
VkShaderModule vka_shader_cs_module(vka_shader *s) {
    VkShaderModule m = cs_variant(s) == DMSH_VK_MOD_SHUFFLE_LDS ? vka_shader_module(s, DMSH_VK_MOD_SHUFFLE_LDS) : VK_NULL_HANDLE;
    return m ? m : s->mods[DMSH_VK_MOD_BASE];   // (that module not made: logged by vka_shader_module; the base one)
}

const char *vka_shader_lib_path(void) { return g_lib_path; }
static _Atomic int g_direct_images;
int vka_shader_direct_images(void) { return atomic_load_explicit(&g_direct_images, memory_order_acquire); }
unsigned vka_shader_lib_differs(void) { return g_lib_state > 0 ? g_lib.differs : 0; }

// A prepared RomFS mod library uses the same translator answers as the game.
static void mod_lib_load(void) {
    const char *path = getenv("DM_VK_MOD_SHLIB");
    if (!path || !*path) return;
    char err[256] = "";
    if (!vka_shlib_open(&g_mod_lib, path, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, err, sizeof err)) {
        VRED("mod shader library refused: %s", err);
        return;
    }
    if (g_mod_lib.differs != g_lib.differs || g_mod_lib.h->subgroup_size != g_lib.h->subgroup_size ||
        g_mod_lib.h->ssbo_align != g_lib.h->ssbo_align) {
        VRED("mod shader library refused: translator options or ABI differ from the game's");
        vka_shlib_close(&g_mod_lib);
        return;
    }
    VLOG("mod shader library: %u shaders, searched after the game library", g_mod_lib.h->entry_count);
}

static const dmsh_vk_entry *mod_find(uint64_t key) {
    return g_mod_lib.h ? vka_shlib_find(&g_mod_lib, key) : NULL;
}

static void sibling_lib_load(void) {
    for (unsigned i = 0; i < 256; ++i) {
        char env[48], err[256] = "", title[17];
        snprintf(env, sizeof env, "DM_VK_SIBLING_SHLIB_%u", i);
        const char *entry = getenv(env);
        if (!entry || strlen(entry) < 18 || entry[16] != '\t') continue;
        memcpy(title, entry, 16); title[16] = 0;
        char *end;
        uint64_t id = strtoull(title, &end, 16);
        if (end != title + 16 || (id & 0xff) != i || id == DM_GAME_PROGRAM_ID ||
            (id & UINT64_C(0x00ffffffffffff00)) != (DM_GAME_PROGRAM_ID & UINT64_C(0x00ffffffffffff00))) continue;
        vka_shlib *lib = &g_sibling_lib[g_sibling_count];
        if (!vka_shlib_open(lib, entry + 17, DMSH_CHAIN, DMSH_VK_CHAIN, title, DMSH_VK_ABI, err, sizeof err)) {
            VRED("program %u shader library refused: %s", i, err);
            continue;
        }
        if (lib->differs != g_lib.differs || lib->h->subgroup_size != g_lib.h->subgroup_size ||
            lib->h->ssbo_align != g_lib.h->ssbo_align) {
            vka_shlib_close(lib);
            VRED("program %u shader library refused: incompatible translator options", i);
        } else ++g_sibling_count;
    }
}

static const vka_shlib *sibling_find(uint64_t key) {
    for (unsigned i = 0; i < g_sibling_count; ++i)
        if (vka_shlib_find(&g_sibling_lib[i], key)) return &g_sibling_lib[i];
    return NULL;
}

static int lib_load(void) {
    if (g_lib_state) return g_lib_state > 0;
    g_lib_state = -1;
    char path[1024], err[256]; const char *e = getenv("DM_VK_SHLIB"); const char *dir = dm_module_dir(); dir = dir && *dir ? dir : ".";
    if (e && *e) snprintf(path, sizeof path, "%s", e);
    else snprintf(path, sizeof path, "%s/shaders/" DMSH_VK_DIR_PREFIX "%s/" DMSH_VK_LIB_FILE, dir, DMSH_VK_CHAIN);
    int have = !access(path, R_OK) && vka_shlib_open(&g_lib, path, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, err, sizeof err);
    if (!have && !(e && *e)) {   // this version's library not in the pack (yet): the newest other v-<V>/ that this host reads the same (its ABI), else the newest of a compatible older ABI
        char why[256]; snprintf(why, sizeof why, "%s", access(path, R_OK) ? "missing" : err);
        char sd[1024], best[1024] = "", cbest[1024] = "", old[1024] = ""; time_t bt = 0, cbt = 0, ot = 0; snprintf(sd, sizeof sd, "%s/shaders", dir);
        DIR *d = opendir(sd); struct dirent *de;
        while (d && (de = readdir(d))) {
            if (strncmp(de->d_name, DMSH_VK_DIR_PREFIX, strlen(DMSH_VK_DIR_PREFIX))) continue;
            char p[1024]; struct stat st; vka_shlib t; char e2[256];
            if (snprintf(p, sizeof p, "%s/%s/" DMSH_VK_LIB_FILE, sd, de->d_name) >= (int)sizeof p || stat(p, &st) || !strcmp(p, path)) continue;
            if (vka_shlib_open(&t, p, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, e2, sizeof e2)) {
                int compat = t.by_abi == 2; vka_shlib_close(&t);
                if (compat) { if (!*cbest || st.st_mtime > cbt) { snprintf(cbest, sizeof cbest, "%s", p); cbt = st.st_mtime; } }
                else if (!*best || st.st_mtime > bt) { snprintf(best, sizeof best, "%s", p); bt = st.st_mtime; }
                continue;
            }
            // A library made before the abi field (all zero): its ABI is not known, so it is the last resort, played with a warning rather than nothing drawn
            // (the user's choice: never block Play on it; the app suggests one more shader update, after which updates are deltas of the same ABI)
            int legacy = vka_shlib_open(&t, p, NULL, NULL, DM_GAME_ID, NULL, e2, sizeof e2);
            if (legacy) { static const char z[12]; legacy = !memcmp(t.h->abi, z, sizeof z); vka_shlib_close(&t); if (!legacy) snprintf(e2, sizeof e2, "another ABI than this host's %s", DMSH_VK_ABI); }
            if (!legacy) { VLOG("shader library %s not usable here: %s", p, e2); continue; }
            if (!*old || st.st_mtime > ot) { snprintf(old, sizeof old, "%s", p); ot = st.st_mtime; }
        }
        if (d) closedir(d);
        if (!*best && *cbest) snprintf(best, sizeof best, "%s", cbest);   // (an older ABI's library: after every one of the host's own ABI)
        if (*best && vka_shlib_open(&g_lib, best, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, err, sizeof err)) {
            char v[17], a[13]; vka_shlib_str(g_lib.h->vk_chain, v); memcpy(a, g_lib.h->abi, 12); a[12] = 0;
            if (g_lib.by_abi == 2) VLOG("shader library %s: this host's version %s is %s (the app's shader update makes it); playing version %s, of the older ABI %s that this host's %s "
                                        "still plays (vka_abi_compat.h: differences %#x)", path, DMSH_VK_CHAIN, why, v, a, DMSH_VK_ABI, g_lib.differs);
            else VLOG("shader library %s: this host's version %s is %s (the app's shader update makes it); playing version %s, the same ABI %s", path, DMSH_VK_CHAIN, why, v, DMSH_VK_ABI);
            snprintf(path, sizeof path, "%s", best); have = 1;
        } else if (!*best && *old && vka_shlib_open(&g_lib, old, NULL, NULL, DM_GAME_ID, NULL, err, sizeof err)) {
            char v[17]; vka_shlib_str(g_lib.h->vk_chain, v);
            VRED("shader library %s: this host's version %s is %s; playing version %s, made before versioned shader updates (no ABI in its header, this host's is %s): "
                 "it may draw wrong. Update the shaders once in the app; later updates are then partial", path, DMSH_VK_CHAIN, why, v, DMSH_VK_ABI);
            snprintf(path, sizeof path, "%s", old); have = 1;
        } else if (layer_root()) {
            // No library at all, but the run-time layer may make every shader the game asks for (android/SHADERS.md "Shaders the library lacks"): an empty library of this
            // host's header, so every key is a miss (noted, requested, its draws skipped until the layer has it). Its translator answers are the ones this host's tools build
            // the layer with (DMSH_VK_SUBGROUP_SIZE, DMSH_VK_SSBO_ALIGN), so the subgroup plan below is the layer's
            char e2[256];
            if (!vka_shlib_empty(&g_lib, &g_lib_empty_h, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, DMSH_VK_SUBGROUP_SIZE, DMSH_VK_SSBO_ALIGN, e2, sizeof e2)) {
                VRED("no shader library at %s and no empty one made (%s): nothing is drawn", path, e2); return 0; }
            VRED("no shader library at %s (the pack's shaders/" DMSH_VK_DIR_PREFIX "%s: %s) and none of another version with this host's ABI %s: playing with an empty one; the shader "
                 "layer (%s) makes each shader the game asks for while it runs, and the draws and dispatches that need one are skipped until it has it", path, DMSH_VK_CHAIN, why, DMSH_VK_ABI, layer_root());
            g_lib_empty = 1; have = 1;
        } else { VRED("no shader library at %s (the pack's shaders/" DMSH_VK_DIR_PREFIX "%s: %s) and none of another version with this host's ABI %s: nothing is drawn", path, DMSH_VK_CHAIN, why, DMSH_VK_ABI); return 0; }
    }
    if (!have) { VRED("shader library %s refused: %s; nothing is drawn", path, access(path, R_OK) ? "missing" : err); return 0; }
    if (!g_lib_empty) snprintf(g_lib_path, sizeof g_lib_path, "%s", path);   // (empty: none named, vcap_shlib_path)
    if (!g_lib_empty) {   // a library a sample kept (android/SHADERS.md "Sampled keep"): one stat at the load, never in a draw
        char kp[1100]; const char *sl = strrchr(path, '/');
        if (sl && snprintf(kp, sizeof kp, "%.*s/sampled-keep.json", (int)(sl - path), path) < (int)sizeof kp) g_kept = !access(kp, R_OK);
    }
    // The translator's answers in the header against this device: modules built for 64-lane subgroups split ballots and shuffles into 32-lane halves, so they are right on
    // 32 or 64 lanes; storage buffers are bound rounded down to ssbo_align, which the device's alignment must divide (android/SHADERS.md "Translator answers")
    unsigned sg = g_lib.h->subgroup_size ? g_lib.h->subgroup_size : 32, sa = g_lib.h->ssbo_align;
    sg_plan(sg); shuffle_plan();
    if (sa && (sa % V.sb_align)) { VRED("shader library %s refused: built for storage buffers at %u-byte boundaries, the device needs %llu; nothing is drawn", path, sa, (unsigned long long)V.sb_align); vka_shlib_close(&g_lib); return 0; }
    char inputs[17]; vka_shlib_str(g_lib.h->inputs, inputs);
    VLOG("shader library %s: %u shaders, %u modules, %.1f MB (chain %s, Vulkan chain %s, inputs %s; %u-lane subgroups, storage buffers at %u)", g_lib_empty ? "(none: empty, the shader layer only)" : path,
         g_lib.h->entry_count, g_lib.h->mod_count, g_lib.size / 1e6, DMSH_CHAIN, DMSH_VK_CHAIN, inputs, sg, sa ? sa : 1);
    mod_lib_load();
    sibling_lib_load();
    if (VKA_ENV("DM_VK_ZSHARE_LINEAR", 0)) {
        // A private replacement can be bound per draw. The global update-after-bind table cannot be safely republished mid-submission.
        int direct = !g_lib_empty && !g_sibling_count && !VKA_ENV("DM_VK_LAYER", 1) && !layer_root()
                     && !getenv("DM_VK_MOD_SHLIB") && !getenv("DM_VK_SPV_OVERRIDE");
        for (uint32_t i = 0; direct && i < g_lib.h->bind_count; i++)
            if (g_lib.bind[i].set == DMSH_VK_SET_POOL) direct = 0;
        atomic_store_explicit(&g_direct_images, direct, memory_order_release);
        VLOG("linear zero images: %s", direct ? "fixed shader library uses per-draw image bindings" : "disabled (requires one fixed shader library without bindless reads; DM_VK_LAYER=0)");
    }
    g_lib_state = 1;
    if (g_lib_empty || repair_library()) layer_map(layer_root());   // an earlier run's layer at once, not at the first present's poll (the prewarm threads take their shaders from it: vka_shader_by_key)
    const char *ck = getenv("DM_VK_SHLIB_CHECK");
    if (ck && atoi(ck)) atomic_store(&g_check_due, 1);   // (run by lib_ready without g_mu: the check makes shaders, which take it)
    return 1;
}
// lib_load under g_mu, then DM_VK_SHLIB_CHECK's check once the library is in (on the caller's thread, g_mu released). 1 = a library is played
static int lib_ready(void) {
    pthread_mutex_lock(&g_mu); int ok = lib_load(); pthread_mutex_unlock(&g_mu);
    if (ok && atomic_exchange(&g_check_due, 0)) vka_shlib_check_all(&g_lib);
    return ok;
}
// The library played as one number: FNV-1a of its header (chains, game, profile inputs, table sizes, blob size, ABI), which every rebuild or shader update changes. 0 = none.
// With no library (the empty one, every shader from the run-time layer) the empty header is the same in every run, so the layer's header is hashed after it (its inputs
// digest, entry count and blob size change whenever the packer adds or rebuilds a shader); without a layer yet, the empty header alone, as before. The pipeline cache reads
// the id once, when it opens at the start (vka_pso.c pc_open_once, after lib_load mapped an earlier run's layer), and stamps its file with it: a later start whose layer
// changed compares the shaders the stamp lists (vka_pckeep.h vka_pck_decide, by vka_shader_content) instead of reading the file as the same library's, so the pipelines of
// layer entries rebuilt since are counted stale. A layer mapped while the game runs does not change the run's stamp
static uint64_t fnv(const void *p, size_t n, uint64_t h) { const uint8_t *b = p; for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull; return h; }
uint64_t vka_shader_lib_id(void) {
    pthread_mutex_lock(&g_mu);   // (lib_load and layer_map change g_lib and the layer under g_mu)
    uint64_t h = 0;
    if (lib_load()) {
        h = fnv(g_lib.h, sizeof *g_lib.h, 1469598103934665603ull);
        if (g_mod_lib.h) h = fnv(g_mod_lib.h, sizeof *g_mod_lib.h, h);
        for (unsigned i = 0; i < g_sibling_count; ++i)
            h = fnv(g_sibling_lib[i].h, sizeof *g_sibling_lib[i].h, h);
        // Repairs grow while playing. Keep the prepared library as the cache identity so adding one
        // repair does not reread every used module from storage. The next save records its entry hash.
        vka_lyh *LH = g_lib_empty ? vka_ly_get(&g_ly) : NULL;
        if (LH) { const vka_shlib *LY = LH->obj; h = fnv("layer", 5, h); h = fnv(LY->h, sizeof *LY->h, h); }
        vka_ly_put(&g_ly, LH);
        if (!h) h = 1;
    }
    pthread_mutex_unlock(&g_mu);
    return h;
}

// ---------- Static memory: buffers that live as long as the process ----------
typedef struct { VkBuffer buf; VkDeviceMemory mem; uint8_t *ptr; VkDeviceSize size, used; } stblk;
static stblk g_st;
static int static_alloc(VkDeviceSize n, VkDeviceSize align, vka_span *out) {
    if (!align) align = 16;
    VkDeviceSize o = (g_st.used + align - 1) / align * align;
    if (!g_st.buf || o + n > g_st.size) {
        stblk b = {0}; b.size = n > (4u << 20) ? (n + 0xFFFF) & ~(VkDeviceSize)0xFFFF : 4u << 20;
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = b.size, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT};
        VkMemoryRequirements mr; void *p = NULL; uint32_t t = UINT32_MAX;
        if (!vk.vkCreateBuffer(V.dev, &bi, NULL, &b.buf)) {
            vk.vkGetBufferMemoryRequirements(V.dev, b.buf, &mr);
            t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
            VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
            if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &b.mem) || vk.vkBindBufferMemory(V.dev, b.buf, b.mem, 0) || vk.vkMapMemory(V.dev, b.mem, 0, VK_WHOLE_SIZE, 0, &p)) p = NULL;
        }
        if (!p) {
            if (b.buf) vk.vkDestroyBuffer(V.dev, b.buf, NULL);
            if (b.mem) vk.vkFreeMemory(V.dev, b.mem, NULL);
            VRED("static block of %llu bytes not allocated", (unsigned long long)b.size);
            return 0;
        }
        b.ptr = p; g_st = b; o = 0;   // the old block stays (its buffers are still bound by shaders)
    }
    g_st.used = o + n; *out = (vka_span){g_st.buf, g_st.ptr + o, o};
    return 1;
}
int vka_static(VkDeviceSize n, VkDeviceSize align, vka_span *out) {
    pthread_mutex_lock(&g_mu);
    int ok = static_alloc(n, align, out);
    pthread_mutex_unlock(&g_mu);
    return ok;
}

// ---------- Texture pool reads: every module made reports the pool IDs it reads (vka_spv_pool_fb; vka_tex.c "Texture pool reads") ----------
// The hook sits over vkCreateShaderModule, so every module of the library and every variant made from it at pipeline time (vertex inputs, outputs, textures retyped,
// instanced, geometry claim and link, folded constants) carries the code; the replay's own modules read no pool and pass unchanged. A pixel module given
// EarlyFragmentTests (its stores would otherwise move its depth test after shading) gets a twin without them for the pipelines whose tests must stay late: alpha to
// coverage, or the alpha test on when its discard is the module's only one (vka_shader_pfb_pick, vka_pso.c). A module the rewrite refuses is used as it is: its pool
// reads report nothing (counted, logged)
static PFN_vkCreateShaderModule g_csm_next; static PFN_vkDestroyShaderModule g_dsm_next;
typedef struct { VkShaderModule early, late; int kind; } pfb_twin;
static pfb_twin *g_tw; static size_t g_ntw, g_twcap; static pthread_mutex_t g_twmu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_pfb_mods, g_pfb_sites, g_pfb_early, g_pfb_blind, g_pfb_ea_mods, g_pfb_ea_early, g_pfb_ea_late, g_pfb_nw_mods, g_pfb_nw_early, g_pfb_nw_late;
static VkResult VKAPI_CALL csm_pfb(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    unsigned fl = vka_tex_pfb_flags();
    if (fl) { const char *nw = VKA_ENV_STR("DM_VK_POOL_FB_EARLY_NOWRITE_KEY"); if (nw && nw[0]) fl |= VKA_PFB_EARLY_NW; }   // (read when the module is made: a twin needs the list set at start)
    if (!fl || !ci || !ci->pCode || ci->codeSize < 20) return g_csm_next(d, ci, a, m);
    size_t on = 0; int sites = 0, kind = 0; char err[200] = "";
    uint32_t *o = vka_spv_pool_fb(ci->pCode, ci->codeSize / 4, DMSH_VK_SET_POOL, DMSH_VK_POOL_TEX_BINDING, VKA_POOL_FB_SET, VKA_POOL_FB_BINDING, fl, DMSH_VK_SPEC_ALPHA_FUNC, &on, &sites, &kind, err, sizeof err);
    if (!o) {
        if (err[0]) { uint64_t n = atomic_fetch_add(&g_pfb_blind, 1); if (n < 8) VRED("texture pool reads: a module's pool reads report nothing (%s): a texture it alone reads through the pool is not made", err); }
        return g_csm_next(d, ci, a, m);
    }
    VkShaderModuleCreateInfo c2 = *ci; c2.codeSize = on * 4; c2.pCode = o;
    VkResult r = g_csm_next(d, &c2, a, m);
    free(o);
    if (r) return r;
    uint64_t nm = atomic_fetch_add(&g_pfb_mods, 1) + 1; atomic_fetch_add(&g_pfb_sites, (uint64_t)sites);
    if (kind) {   // the twin without EarlyFragmentTests
        atomic_fetch_add(&g_pfb_early, 1); if (kind == 3) atomic_fetch_add(&g_pfb_ea_mods, 1); if (kind == 4) atomic_fetch_add(&g_pfb_nw_mods, 1);
        size_t ln = 0; int ls = 0, lk = 0; uint32_t *l = vka_spv_pool_fb(ci->pCode, ci->codeSize / 4, DMSH_VK_SET_POOL, DMSH_VK_POOL_TEX_BINDING, VKA_POOL_FB_SET, VKA_POOL_FB_BINDING, fl & ~(unsigned)VKA_PFB_EARLY,
                                                            DMSH_VK_SPEC_ALPHA_FUNC, &ln, &ls, &lk, err, sizeof err);
        VkShaderModule lm = VK_NULL_HANDLE;
        if (l) { c2.codeSize = ln * 4; c2.pCode = l; if (g_csm_next(d, &c2, a, &lm)) lm = VK_NULL_HANDLE; free(l); }
        pthread_mutex_lock(&g_twmu);
        if (lm && g_ntw == g_twcap) { size_t nc = g_twcap ? 2 * g_twcap : 256; pfb_twin *n = realloc(g_tw, nc * sizeof *n); if (n) { g_tw = n; g_twcap = nc; } }
        if (lm && g_ntw < g_twcap) { g_tw[g_ntw++] = (pfb_twin){*m, lm, kind}; lm = VK_NULL_HANDLE; }
        pthread_mutex_unlock(&g_twmu);
        if (lm || !l) {   // no twin: the module without the mode serves every pipeline (late tests: correct, slower)
            if (lm) g_dsm_next(d, lm, a);
            g_dsm_next(d, *m, a); *m = VK_NULL_HANDLE;
            uint32_t *w2 = vka_spv_pool_fb(ci->pCode, ci->codeSize / 4, DMSH_VK_SET_POOL, DMSH_VK_POOL_TEX_BINDING, VKA_POOL_FB_SET, VKA_POOL_FB_BINDING, fl & ~(unsigned)VKA_PFB_EARLY, DMSH_VK_SPEC_ALPHA_FUNC, &ln, &ls, &lk, err, sizeof err);
            if (!w2) return g_csm_next(d, ci, a, m);
            c2.codeSize = ln * 4; c2.pCode = w2; r = g_csm_next(d, &c2, a, m); free(w2);
        }
    }
    if (nm == 1 || !(nm & (nm - 1)))
        VLOG("texture pool reads: %llu modules report the pool IDs they read (%llu reads given the code, %llu pixel modules with early depth tests and a twin without, %llu refused; DM_VK_POOL_FB=0 off)",
             (unsigned long long)nm, (unsigned long long)atomic_load(&g_pfb_sites), (unsigned long long)atomic_load(&g_pfb_early), (unsigned long long)atomic_load(&g_pfb_blind));
    return r;
}
static void VKAPI_CALL dsm_pfb(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) {
    VkShaderModule late = VK_NULL_HANDLE;
    if (m) { pthread_mutex_lock(&g_twmu);
             for (size_t i = 0; i < g_ntw; i++) if (g_tw[i].early == m) { late = g_tw[i].late; g_tw[i] = g_tw[--g_ntw]; break; }
             pthread_mutex_unlock(&g_twmu); }
    if (late) g_dsm_next(d, late, a);
    g_dsm_next(d, m, a);
}
void vka_shader_pfb_hook(void) {
    if (!vk.vkCreateShaderModule || vk.vkCreateShaderModule == csm_pfb || !vk.vkDestroyShaderModule) return;
    g_csm_next = vk.vkCreateShaderModule; vk.vkCreateShaderModule = csm_pfb;
    g_dsm_next = vk.vkDestroyShaderModule; vk.vkDestroyShaderModule = dsm_pfb;
}
VkShaderModule vka_shader_pfb_pick(VkShaderModule m, int a2c, int alpha_func) {
    if (!m) return m;
    VkShaderModule r = m;
    pthread_mutex_lock(&g_twmu);
    int af = alpha_func & VKA_AF_FUNC, nw = (alpha_func & VKA_AF_EARLY_NW) != 0, k4 = 0;
    for (size_t i = 0; i < g_ntw; i++) if (g_tw[i].early == m) {
        k4 = g_tw[i].kind == 4;
        if (a2c || (g_tw[i].kind >= 2 && af) || (k4 && !nw)) r = g_tw[i].late;   // kind 4: early only for a listed key's draws without depth and stencil writes
        if (g_tw[i].kind == 3) atomic_fetch_add(r == m ? &g_pfb_ea_early : &g_pfb_ea_late, 1);
        break; }
    pthread_mutex_unlock(&g_twmu);
    if (k4) { uint64_t n = atomic_fetch_add(r == m ? &g_pfb_nw_early : &g_pfb_nw_late, 1) + 1;
              if (r == m && (n == 1 || !(n & (n - 1)))) vka_shader_pfb_stats(); }
    return r;
}
// DM_VK_POOL_FB_EARLY_ALPHA: the pixel modules of several alpha-test discards that got early tests, and their pipelines with them / with the late twin (alpha test on)
void vka_shader_pfb_stats(void) {
    if (atomic_load(&g_pfb_nw_mods))
        VLOG("early depth tests for listed discard shaders (DM_VK_POOL_FB_EARLY_NOWRITE_KEY): %llu pixel modules with a twin; %llu pipelines early (listed, no depth/stencil writes), %llu late",
             (unsigned long long)atomic_load(&g_pfb_nw_mods), (unsigned long long)atomic_load(&g_pfb_nw_early), (unsigned long long)atomic_load(&g_pfb_nw_late));
    if (!atomic_load(&g_pfb_ea_mods)) return;
    VLOG("early tests for alpha-test-only discards (DM_VK_POOL_FB_EARLY_ALPHA): %llu pixel modules with several; %llu pipelines early, %llu late (alpha test on)",
         (unsigned long long)atomic_load(&g_pfb_ea_mods), (unsigned long long)atomic_load(&g_pfb_ea_early), (unsigned long long)atomic_load(&g_pfb_ea_late));
}

// ---------- Shaders by key ----------
// By key and library; a shader of the run-time layer by key and entry hash under g_ly_tag instead: it keeps its own copy of the entry (vka_shlib_extract), so a new layer
// whose entry for the key is byte for byte the same finds the same shader (its modules and pipelines are not made again) and the replaced layer's mapping can go
typedef struct { uint64_t key; vka_shader *sh; const vka_shlib *lib; uint64_t ch; } shent;
static shent *g_sh; static size_t g_shcap, g_shn;
static const vka_shlib g_ly_tag;   // (never read: the layer's shaders' lib in the table)
static size_t hslot(uint64_t k, size_t cap) { return (size_t)((k * 0x9E3779B97F4A7C15ull) >> 17) & (cap - 1); }
static shent *sh_find(uint64_t key, const vka_shlib *L, uint64_t ch) {
    if (!g_shcap) return NULL;
    for (size_t i = hslot(key, g_shcap);; i = (i + 1) & (g_shcap - 1)) { if (!g_sh[i].sh) return NULL; if (g_sh[i].key == key && g_sh[i].lib == L && g_sh[i].ch == ch) return &g_sh[i]; }
}
static int sh_put(uint64_t key, const vka_shlib *L, uint64_t ch, vka_shader *s) {
    if (2 * (g_shn + 1) > g_shcap) {
        size_t nc = g_shcap ? 2 * g_shcap : 1024; shent *n = calloc(nc, sizeof *n);
        if (!n) return 0;
        for (size_t i = 0; i < g_shcap; i++) if (g_sh[i].sh) { size_t j = hslot(g_sh[i].key, nc); while (n[j].sh) j = (j + 1) & (nc - 1); n[j] = g_sh[i]; }
        free(g_sh); g_sh = n; g_shcap = nc;
    }
    size_t j = hslot(key, g_shcap); while (g_sh[j].sh) j = (j + 1) & (g_shcap - 1);
    g_sh[j] = (shent){key, s, L, ch}; g_shn++;
    return 1;
}

static const char *stage_name(int s) { static const char *n[] = {"vertex", "tess control", "tess evaluation", "geometry", "fragment", "compute", "task", "mesh"}; return s >= 0 && s < 8 ? n[s] : "?"; }
// What the replay cannot run yet, decided once per shader: refused shaders keep their entry, so the draws that use them are skipped and counted
static const char *refusal(const vka_shlib *L, const dmsh_vk_entry *e) {
    if (e->flags & (DMSH_VK_F_NV_PASSTHROUGH | DMSH_VK_F_NV_VIEWPORT)) return "NV-only geometry passthrough / viewport mask (a library built before the gs_passthrough answer)";
    if (e->flags & DMSH_VK_F_INTERLOCK) return "fragment shader interlock";
    if (e->stage == DMSH_VK_STAGE_GS && !V.geom) return "a geometry shader on a device without geometryShader";
    if ((e->stage == DMSH_VK_STAGE_TCS || e->stage == DMSH_VK_STAGE_TES) && !V.tess) return "a tessellation shader on a device without tessellationShader";
    // NVN2 task and mesh programs, and the pixel shaders that read their per-primitive outputs (valid only in a mesh pipeline): only with VK_EXT_mesh_shader (vka_dev.c)
    if ((e->stage == DMSH_VK_STAGE_TS || e->stage == DMSH_VK_STAGE_MS || (e->flags & DMSH_VK_F_MESH_PRIM)) && !V.mesh && !V.memu) return "a task / mesh shader (or a pixel shader of their per-primitive outputs) on a device without VK_EXT_mesh_shader (or DM_VK_MESH=0)";
    if (e->stage == DMSH_VK_STAGE_TS && !V.task && !V.memu) return "a task shader on a device with mesh shaders but without taskShader";
    if (e->stage == DMSH_VK_STAGE_TS || e->stage == DMSH_VK_STAGE_MS) {   // the workgroup (the entry's local) within the device's limit
        uint64_t inv = (uint64_t)e->local[0] * e->local[1] * e->local[2];
        if (!inv || inv > (V.memu ? V.props.limits.maxComputeWorkGroupInvocations : e->stage == DMSH_VK_STAGE_TS ? V.task_inv : V.mesh_inv)) return "a task / mesh workgroup larger than the device's (maxTaskWorkGroupInvocations / maxMeshWorkGroupInvocations)";
    }
    const dmsh_vk_bind *b = vka_shlib_binds(L, e);
    for (unsigned i = 0; i < e->bind_count; i++) if (b[i].kind == DMSH_VK_KIND_UNKNOWN) return "a binding the build could not place";
    return NULL;
}
// A module of a stage sg_plan runs as one lane (no subgroup operations there on this device, or a subgroup size the library is not right for that cannot be pinned) has them
// rewritten as subgroups of one invocation (vka_spv_subgroup_single; Qualcomm's Adreno 840 driver has them in fragment, compute, task and mesh shaders, not in the vertex pipeline's). Logged once per shader key; a module that cannot be rewritten is used as it is, with a red line
// Profile subgroup_one_lane (a workaround for Qualcomm's own driver): these shaders take the rewrite even where the device has the operations at the library's size, by
// default on VK_DRIVER_ID_QUALCOMM_PROPRIETARY only, the driver the failure was seen on. Fire Emblem Fortune's Weave's light grid (compute 35d12d6f98fa05e2, 30x17x16
// workgroups of 256: Maxwell warp OR-reductions as constant-lane shuffles, some in a branch only the reducing lane takes) lost the device at its first dispatch on the
// Adreno 830's stock 512.800.77 driver (vkQueueSubmit -4); as one invocation each lane ORs its share into the shared words atomically, the same union. That holds for its
// base module (native shuffles); its shuffle-through-memory module addresses whole subgroups, so it takes the base one (cs_variant). Other drivers (Turnip) run it as built.
// DM_VK_ONE_LANE (restart; read once): 0 = the profile's keys off; 1 = the profile's keys on any driver; <key>[,<key>...] = those keys too, on any driver (where the profile's keys
// are off, those keys only); 1,<key>[,<key>...] = both
static uint64_t g_one_env[16]; static int g_one_nenv, g_one_mode;   // g_one_mode: 0 = the profile's keys by driver, 1 = on, -1 = off
static void one_lane_env(void) {
    const char *q = getenv("DM_VK_ONE_LANE");
    if (q && !strcmp(q, "0")) g_one_mode = -1;
    else {
        if (q && q[0] == '1' && (!q[1] || q[1] == ',')) g_one_mode = 1, q += q[1] ? 2 : 1;
        for (; q && *q && g_one_nenv < 16;) { char *e; uint64_t v = strtoull(q, &e, 16); if (e == q) break; if (v) g_one_env[g_one_nenv++] = v; q = *e ? e + 1 : e; }
    }
    int on = g_one_mode > 0 || (!g_one_mode && V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY);
    if (DM_GAME_NSUBGROUP_ONE_LANE) VLOG("profile subgroup_one_lane (%d shader key%s): %s%s", DM_GAME_NSUBGROUP_ONE_LANE, DM_GAME_NSUBGROUP_ONE_LANE == 1 ? "" : "s",
                                         g_one_mode < 0 ? "off (DM_VK_ONE_LANE=0)" : g_one_mode > 0 ? "on (DM_VK_ONE_LANE=1)" : on ? "on (Qualcomm's driver; DM_VK_ONE_LANE=0: off)" : "off (this driver; DM_VK_ONE_LANE=1: on)",
                                         g_one_nenv ? ", plus DM_VK_ONE_LANE's keys" : "");
    else if (g_one_nenv) VLOG("subgroup_one_lane: %d shader key%s from DM_VK_ONE_LANE", g_one_nenv, g_one_nenv == 1 ? "" : "s");
}
static int one_lane_forced(uint64_t key) {
#ifdef DM_GAME_CATALOG
    static const uint64_t prof_all[][DM_WIDTH_SUBGROUP_ONE_LANE] = DM_GAME_SUBGROUP_ONE_LANE;
    __auto_type prof = prof_all[DM_INDEX_SUBGROUP_ONE_LANE];
#else
    static const uint64_t prof[] = DM_GAME_SUBGROUP_ONE_LANE;
#endif
 static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, one_lane_env);
    for (int i = 0; i < g_one_nenv; i++) if (g_one_env[i] == key) return 1;
    if (g_one_mode > 0 || (!g_one_mode && V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY))
        for (int i = 0; i < DM_GAME_NSUBGROUP_ONE_LANE; i++) if (prof[i] == key) return 1;
    return 0;
}
static int quad_reads(void) {   // a pixel shader's shuffles within the quad are read through quad operations (quad_shuffle)
    static int on = -1; if (on < 0) on = VKA_ENV("DM_VK_QUAD_SHUFFLE", 1) != 0;
    return on && (V.subgroup_ops & VK_SUBGROUP_FEATURE_QUAD_BIT) && (V.subgroup_stages & VK_SHADER_STAGE_FRAGMENT_BIT);
}
static void single_lane(uint64_t key, int stage, uint32_t **w, size_t *nb) {
    if (!runs_one_lane(key, stage)) return;   // sg_plan, or the profile's subgroup_one_lane
    int forced = one_lane_forced(key);
    // A pixel shader whose subgroup operations only fetch values from other lanes (Maxwell's derivatives) is right at any size of 32 lanes or more: one-lane subgroups would
    // make each of its derivatives 0, and Qualcomm 512.676 refuses the pipeline of such a module (Tears of the Kingdom's decal shader 47c130d66c3c7d98). quad_shuffle reads them
    if (!forced && stage == DMSH_VK_STAGE_FS && quad_reads() && V.subgroup_min >= 32 && vka_spv_only_shuffles(*w, *nb / 4)) return;
    if (forced) VLOG("shader %016llx: subgroup operations as one-invocation subgroups (profile subgroup_one_lane / DM_VK_ONE_LANE)", (unsigned long long)key);
    // A module that addresses whole subgroups (SubgroupId, NumSubgroups: the shuffle-through-memory modules' rows) is wrong as one-invocation subgroups, which leave those
    // built-ins as the device has them: used as built, with a red line (cs_variant keeps one-lane compute shaders off those modules)
    if (one_lane_base() && vka_spv_subgroup_rows(*w, *nb / 4)) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("shader %016llx: subgroup operations not rewritten as one-invocation subgroups: it addresses whole subgroups (SubgroupId / NumSubgroups); used as built", (unsigned long long)key); return; }
    // A task or mesh workgroup uses its subgroup operations across the workgroup (output counts, compaction): one-lane subgroups give it wrong results. The Adreno 840's
    // driver has them in both stages at its fixed 64 (subgroupSupportedStages 0xf0), so this is a device the library was not made for
    if (stage >= DMSH_VK_STAGE_TS) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("%s shader %016llx: its subgroup operations run as one lane (the device's subgroups in this stage do not fit the library): its output is likely wrong", stage == DMSH_VK_STAGE_TS ? "task" : "mesh", (unsigned long long)key); }
    size_t on = 0; int ch = 0; char e[256] = ""; uint32_t *o = vka_spv_subgroup_single(*w, *nb / 4, &on, &ch, e, sizeof e);
    if (!o) { if (e[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("shader %016llx: subgroup operations in a stage without them not rewritten: %s", (unsigned long long)key, e); } return; }
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("shader %016llx: subgroup operations rewritten as one-invocation subgroups (%s)", (unsigned long long)key,
                                                            forced ? "profile subgroup_one_lane / DM_VK_ONE_LANE" : stage == DMSH_VK_STAGE_GS && V.driver_id == VK_DRIVER_ID_MESA_TURNIP ? "Turnip's geometry stage (DM_VK_SUBGROUP_GS)" : V.subgroup_stages & g_stage_bit[stage] ? "the device's subgroup size in this stage is not the library's and cannot be pinned" : "the device has none in this stage");
    free(*w); *w = o; *nb = on * 4;
}
// A geometry shader that may emit nothing for a primitive emits a degenerate one instead (vka_spv_gs_fill: Qualcomm's driver stops the GPU when the binning and rendering
// passes of Adreno's tiled rendering disagree on what such a shader emitted). DM_VK_GS_FILL: 1 on Qualcomm's driver, 0 elsewhere (Turnip untested); 0 / 1 to choose. Logged
// once per shader for the first few
static void gs_fill(uint64_t key, int stage, uint32_t **w, size_t *nb) {
    if (stage != DMSH_VK_STAGE_GS) return;
    if (!VKA_ENV("DM_VK_GS_FILL", V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY)) return;
    size_t on = 0; char e[256] = ""; uint32_t *o = vka_spv_gs_fill(*w, *nb / 4, &on, e, sizeof e);
    if (!o) { if (e[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("geometry shader %016llx: not made to emit a primitive when it emits none: %s", (unsigned long long)key, e); } return; }
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("geometry shader %016llx: emits a degenerate primitive where it would emit none (DM_VK_GS_FILL)", (unsigned long long)key);
    free(*w); *w = o; *nb = on * 4;
}
// Float atomic add compare-and-swap loops on a fixed word summed across the subgroup first (spv_fsum.h; DM_SPV_FSUM=1, restart, default off)
static void fsum_fit(uint64_t key, int stage, uint32_t **w, size_t *nb) {
    if (!*w || stage != DMSH_VK_STAGE_CS || runs_one_lane(key, stage)) return;
    if (!VKA_ENV("DM_SPV_FSUM", 0)) return;   // (default off until measured on the PowerVR: A/B/A gate >= 1 ms GPU)
    if (!(V.subgroup_stages & VK_SHADER_STAGE_COMPUTE_BIT) ||
        (V.subgroup_ops & (VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_VOTE_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT)) != (VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_VOTE_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT))   // (vote: the all-equal check of a computed word)
        return;
    size_t nw = *nb / 4;
    if (nw < 5 || !spv_fsum_wanted(*w, nw)) return;
    size_t cap = nw + SPV_FSUM_EXTRA(SPV_FSUM_MAX);
    uint32_t *s = malloc(4 * (size_t)(*w)[3] * 4), *o = malloc(cap * 4); int why = 0;
    size_t k = s && o ? spv_fsum(*w, nw, s, o, cap, &why) : 0; free(s);
    if (!k) { free(o); return; }
    static _Atomic int logged;
    if (!atomic_exchange(&logged, 1)) VLOG("float atomic adds to a fixed word are summed across the subgroup, one invocation of it adding (DM_SPV_FSUM unset or 0: each its own compare-and-swap loop). First: %016llx", (unsigned long long)key);
    free(*w); *w = o; *nb = k * 4;
}
// A pixel shader's shuffles within the quad (Maxwell's derivatives) read through quad operations, in which helper invocations take part (vka_spv_quad_shuffle). After
// single_lane, which leaves no shuffle where the stage runs as one lane (but in a pixel shader with nothing else). DM_VK_QUAD_SHUFFLE=0 (restart): as built. Logged for the first few shaders
static void quad_shuffle(uint64_t key, int stage, uint32_t **w, size_t *nb) {
    if (stage != DMSH_VK_STAGE_FS || !quad_reads()) return;
    size_t on_ = 0; int ch = 0; char e[256] = ""; uint32_t *o = vka_spv_quad_shuffle(*w, *nb / 4, &on_, &ch, e, sizeof e);
    if (!o) { if (e[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("pixel shader %016llx: shuffles within the quad not read through quad operations: %s", (unsigned long long)key, e); } return; }
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("pixel shader %016llx: shuffles within the quad read through quad operations (helper invocations take part; DM_VK_QUAD_SHUFFLE=0: as built)", (unsigned long long)key);
    free(*w); *w = o; *nb = on_ * 4;
}
// DM_OOT_VOLFOG_NOCULL=1 (read when a module is made, so set before the start; default 0): Ocarina's volume fog (AglShader volume_fog STEP=0 USE_OCCLUSION_CULLING=1,
// 9e6b00b0 / bcb82bfa) tests each froxel against the scene depth (three samples of a 2D depth texture, NMax) and writes a hidden one as no fog (media 0, mask 1/255,
// which STEP 2 9ed48d10 reads as "culled" and zeroes). On the port the fog is all but invisible (bcdec/DUNST-FEHLT-2026-12-09.md): that branch is taken as never
// hidden, so every froxel gets its fog. Found by content: the one conditional branch whose false block builds the culled mask (1/255, 0, 0, 0); else untouched
static void volfog_nocull(uint64_t key, uint32_t *w, size_t nb) {
    if (key != UINT64_C(0x9e6b00b050e30801) && key != UINT64_C(0xbcb82bfa39eaca53)) return;
    if (!VKA_ENV("DM_OOT_VOLFOG_NOCULL", 0)) return;
    size_t nw = nb / 4, i;
    uint32_t bound = nw >= 5 ? w[3] : 0, tru = 0, hit = 0, nhit = 0, blk = 0;
    if (!bound || bound > (1u << 24)) return;
    uint8_t *f = calloc(bound, 1);   // bit 1 float type, 2 constant 1/255, 4 constant 0, 8 a culled block
    if (!f) return;
    for (i = 5; i < nw && w[i] >> 16; i += w[i] >> 16) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (i + n > nw) break;
        if (op == 22 && n == 3 && w[i + 2] == 32 && w[i + 1] < bound) f[w[i + 1]] |= 1;
        if (op == 43 && n == 4 && w[i + 1] < bound && (f[w[i + 1]] & 1) && w[i + 2] < bound) f[w[i + 2]] |= w[i + 3] == 0x3B808081u ? 2 : w[i + 3] == 0 ? 4 : 0;
        if (op == 41 && n == 3 && !tru) tru = w[i + 2];
        if (op == 248 && n == 2) blk = w[i + 1];
        if (op == 80 && n == 7 && blk < bound && w[i + 3] < bound && (f[w[i + 3]] & 2) && w[i + 4] < bound && (f[w[i + 4]] & 4) &&
            w[i + 5] < bound && (f[w[i + 5]] & 4) && w[i + 6] < bound && (f[w[i + 6]] & 4)) f[blk] |= 8;
    }
    for (i = 5; i < nw && w[i] >> 16; i += w[i] >> 16) {
        uint32_t n = w[i] >> 16;
        if (i + n > nw) break;
        if ((w[i] & 0xffff) == 250 && n >= 4 && w[i + 3] < bound && (f[w[i + 3]] & 8) && w[i + 2] < bound && !(f[w[i + 2]] & 8)) { hit = (uint32_t)i; nhit++; }
    }
    free(f);
    if (nhit == 1 && tru) w[hit + 1] = tru;
    VLOG("volume fog %016llx: %s (DM_OOT_VOLFOG_NOCULL)", (unsigned long long)key, nhit == 1 && tru ? "froxels never culled by the scene depth" : "occlusion branch not found, made as translated");
}
// DM_OOT_VOLFOG_DENSITY=<factor> (read when a module is made, so set before the start; empty, 0 or 1 off; 2026-12-14, approved to the GPU side): Ocarina's volume fog
// STEP 3 (5b2bb0924ecc403b, the froxel integration) gets its slice thickness  dz = exp2(a) + -exp2(b)  times the factor: extinction and in-scatter both grow with dz, so
// the medium is that much denser. The game's own density never arrives through ResEnvPalette (bcdec/ROADMAP-OCARINA-2026-12-12.md P6). The FAdd gets a new id and an
// OpFMul by the constant takes the old one, so every user is scaled. Found by content (the one FAdd of exp2 and a negated exp2, through the function's variables);
// prototype bcdec/dunst-gpu/dichte_proto.py, spirv-val clean
static void volfog_density_spv(uint64_t key, uint32_t **wp, size_t *nb) {
    if (key != UINT64_C(0x5b2bb0924ecc403b)) return;
    const char *e = VKA_ENV_STR("DM_OOT_VOLFOG_DENSITY");
    char *end = NULL; double k = e && *e ? strtod(e, &end) : 0;
    if (!e || !*e || !end || *end || !(k > 0) || k == 1.0 || k > 64) return;
    uint32_t *w = *wp; size_t nw = *nb / 4, i;
    uint32_t bound = nw >= 5 ? w[3] : 0, ext = 0, fty = 0;
    if (!bound || bound > (1u << 22)) return;
    uint32_t *val = calloc(bound, 4), *ld = calloc(bound, 4);   // val: a variable's stored value; ld: a load's variable
    uint8_t *f = calloc(bound, 1);                                // bit 1 exp2 result, 2 negated exp2
    size_t hit = 0, nhit = 0, fn = 0;
    if (!val || !ld || !f) { free(val); free(ld); free(f); return; }
    #define SRC(x) ((x) < bound && ld[x] && ld[x] < bound && val[ld[x]] ? val[ld[x]] : (x))
    for (i = 5; i < nw && w[i] >> 16; i += w[i] >> 16) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (i + n > nw) break;
        if (op == 11 && n >= 5 && !memcmp(&w[i + 2], "GLSL.std.450", 12)) ext = w[i + 1];
        if (op == 22 && n == 3 && w[i + 2] == 32 && !fty) fty = w[i + 1];
        if (op == 54 && !fn) fn = i;
        if (op == 61 && n == 4 && w[i + 2] < bound) ld[w[i + 2]] = w[i + 3];
        if (op == 62 && n == 3 && w[i + 1] < bound) val[w[i + 1]] = w[i + 2];
        if (op == 12 && n == 6 && ext && w[i + 3] == ext && w[i + 4] == 29 && w[i + 2] < bound) f[w[i + 2]] |= 1;   // Exp2
        if (op == 127 && n == 4 && w[i + 2] < bound) { uint32_t s = SRC(w[i + 3]); if (s < bound && (f[s] & 1)) f[w[i + 2]] |= 2; }
        if (op == 129 && n == 5) {
            uint32_t a = SRC(w[i + 3]), b = SRC(w[i + 4]);
            if (a < bound && b < bound && (((f[a] & 2) && (f[b] & 1)) || ((f[b] & 2) && (f[a] & 1)))) { hit = i; nhit++; }
        }
    }
    #undef SRC
    free(val); free(ld); free(f);
    if (nhit != 1 || !fty || !fn || hit < fn) { VLOG("volume fog %016llx: slice thickness not found (%zu), made as translated (DM_OOT_VOLFOG_DENSITY)", (unsigned long long)key, nhit); return; }
    uint32_t *o = malloc((nw + 9) * 4);
    if (!o) return;
    float kf = (float)k; uint32_t kb; memcpy(&kb, &kf, 4);
    uint32_t old = w[hit + 2];
    memcpy(o, w, fn * 4);                                                   // up to the first function
    size_t j = fn;
    o[j++] = 4u << 16 | 43; o[j++] = fty; o[j++] = bound + 1; o[j++] = kb;   // OpConstant float k
    memcpy(o + j, w + fn, (hit + 5 - fn) * 4); o[j + (hit - fn) + 2] = bound; j += hit + 5 - fn;   // the FAdd, its result renamed
    o[j++] = 5u << 16 | 133; o[j++] = w[hit + 1]; o[j++] = old; o[j++] = bound; o[j++] = bound + 1;   // OpFMul under the old id
    memcpy(o + j, w + hit + 5, (nw - hit - 5) * 4); j += nw - hit - 5;
    o[3] = bound + 2;
    free(*wp); *wp = o; *nb = j * 4;
    VLOG("volume fog %016llx: slice thickness x%g, the fog that much denser (DM_OOT_VOLFOG_DENSITY)", (unsigned long long)key, k);
}
// DM_OOT_VOLFOG_SUNLIT=1 (read when a module is made, so set before the start; default 0; 2026-12-14): Ocarina's volume fog STEP 2 (9ed48d1011f1b48b) takes its two
// sun-shadow lookups (textureGrad on the cascade array with compare, OpImageSampleDref*Lod) as fully lit (1.0). With the density raised the fog only darkened
// (extinction without in-scatter, user test: darker and more lens flare), so the sun's in-scatter is suspected black here. Same size: OpCopyObject of the float
// constant 1.0 plus OpNop words. The haze loses only its shadow shafts; prototype bcdec/dunst-gpu/schatten_proto.py, spirv-val clean
static void volfog_sunlit(uint64_t key, uint32_t *w, size_t nb) {
    if (key != UINT64_C(0x9ed48d1011f1b48b) || !VKA_ENV("DM_OOT_VOLFOG_SUNLIT", 0)) return;
    size_t nw = nb / 4, i; uint32_t fty = 0, one = 0, hits = 0;
    for (i = 5; i < nw && w[i] >> 16; i += w[i] >> 16) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (i + n > nw) break;
        if (op == 22 && n == 3 && w[i + 2] == 32 && !fty) fty = w[i + 1];
        if (op == 43 && n == 4 && fty && w[i + 1] == fty && w[i + 3] == 0x3f800000u && !one) one = w[i + 2];
        if ((op == 89 || op == 90) && n >= 5 && fty && one && w[i + 1] == fty) {
            w[i] = 4u << 16 | 83; w[i + 3] = one;                          // OpCopyObject float 1.0 (type, result kept)
            for (uint32_t k = 4; k < n; k++) w[i + k] = 1u << 16;          // OpNop
            hits++;
        }
    }
    VLOG("volume fog %016llx: %u sun-shadow lookups taken as lit (DM_OOT_VOLFOG_SUNLIT)", (unsigned long long)key, hits);
}
// DM_OOT_VOLFOG_NOHIST=1 (read when a module is made; default 0; 2026-12-14): volume fog STEP 2 (9ed48d1011f1b48b) mixes its in-scatter 80 % toward last frame's
// volume (texelFetch on binding 16, scaled by cp_c5[31].w), extinction without that scale. If that history is black in the port, in-scatter keeps ~20 % while the
// darkening stays: the tester's "darker, more lens flare". The one fetch on binding 16 becomes vec4(0) (OpCompositeConstruct, same size), so the game's own
// "no history yet" branch runs. Prototype bcdec/dunst-gpu/hist_proto.py, spirv-val clean
static void volfog_nohist(uint64_t key, uint32_t *w, size_t nb) {
    if (key != UINT64_C(0x9ed48d1011f1b48b) || !VKA_ENV("DM_OOT_VOLFOG_NOHIST", 0)) return;
    size_t nw = nb / 4, i, hit = 0; uint32_t fty = 0, v4 = 0, zero = 0, var = 0, nhit = 0, bound = nw >= 5 ? w[3] : 0;
    if (!bound || bound > (1u << 22)) return;
    uint8_t *mk = calloc(bound, 1);
    if (!mk) return;
    for (i = 5; i < nw && w[i] >> 16; i += w[i] >> 16) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (i + n > nw) break;
        if (op == 71 && n == 4 && w[i + 2] == 33 && w[i + 3] == 16) var = w[i + 1];
        if (op == 22 && n == 3 && w[i + 2] == 32 && !fty) fty = w[i + 1];
        if (op == 23 && n == 4 && fty && w[i + 2] == fty && w[i + 3] == 4 && !v4) v4 = w[i + 1];
        if (op == 43 && n == 4 && fty && w[i + 1] == fty && w[i + 3] == 0 && !zero) zero = w[i + 2];
        if (op == 61 && n >= 4 && var && w[i + 3] == var && w[i + 2] < bound) mk[w[i + 2]] = 1;
        if (op == 100 && n == 4 && w[i + 3] < bound && mk[w[i + 3]] && w[i + 2] < bound) mk[w[i + 2]] = 1;
        if (op == 95 && n >= 7 && w[i + 3] < bound && mk[w[i + 3]]) { hit = i; nhit++; }
    }
    free(mk);
    if (nhit != 1 || !zero || !v4 || w[hit + 1] != v4) { VLOG("volume fog %016llx: history fetch not found (%u), shader left as it is", (unsigned long long)key, nhit); return; }
    uint32_t n = w[hit] >> 16;
    w[hit] = 7u << 16 | 80; w[hit + 3] = w[hit + 4] = w[hit + 5] = w[hit + 6] = zero;    // OpCompositeConstruct vec4(0), type and result kept
    for (uint32_t k = 7; k < n; k++) w[hit + k] = 1u << 16;
    VLOG("volume fog %016llx: history volume read as empty (DM_OOT_VOLFOG_NOHIST)", (unsigned long long)key);
}
// A pixel shader's early discards ahead of implicit derivatives made demotions to a helper invocation (vka_spv_kill_demote: implicit derivatives across a diverged OpKill
// quad are undefined in SPIR-V, and both Turnip and Qualcomm read stale or wrong values from the discarded lane; Metal's discard_fragment() preserves helper lanes). Done in
// lib_words, so every variant and retype has it. Latched at device init (V.demote; DM_VK_KILL_DEMOTE=0, restart: as built). Logged for the first few shaders
static void kill_demote(uint64_t key, uint32_t **w, size_t *nb) {
    if (!V.demote) return;
    size_t on_ = 0; int ch = 0; char e[256] = ""; uint32_t *o = vka_spv_kill_demote(*w, *nb / 4, &on_, &ch, e, sizeof e);
    if (!o) { if (e[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("pixel shader %016llx: early discards not made demotions: %s", (unsigned long long)key, e); } return; }
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("pixel shader %016llx: %d early discard%s ahead of implicit derivatives made demotion%s to a helper invocation (DM_VK_KILL_DEMOTE=0: as built)",
                                                            (unsigned long long)key, ch, ch == 1 ? "" : "s", ch == 1 ? "" : "s");
    free(*w); *w = o; *nb = on_ * 4;
}
// The library's words for a module, made ready for this device: subgroups of one lane where the stage has none (single_lane), quad shuffles of a pixel shader (quad_shuffle),
// float atomic add sum (fsum_fit), a geometry shader's empty runs filled (gs_fill)
static void prep_words(const dmsh_vk_entry *e, uint64_t key, uint32_t **w, size_t *nb) {
    if (*w && e->stage == DMSH_VK_STAGE_CS) volfog_nocull(key, *w, *nb);
    if (*w && e->stage == DMSH_VK_STAGE_CS) volfog_density_spv(key, w, nb);
    if (*w && e->stage == DMSH_VK_STAGE_CS) volfog_sunlit(key, *w, *nb);
    if (*w && e->stage == DMSH_VK_STAGE_CS) volfog_nohist(key, *w, *nb);
    if (e->stage == DMSH_VK_STAGE_FS && VKA_ENV("DM_VK_PRECISE_DEPTH", DM_GAME_PRECISE_DEPTH)) {   // a pixel shader's arithmetic into FragDepth keeps its rounding (vka_spv_precise_depth, upstream a15d676b: TotK's D16
        size_t count = 0;                                                     // material class met by an equal-depth lighting pass). The profile's precise_depth (TotK on), set before the start
        uint32_t *precise = vka_spv_precise_depth(*w, *nb / sizeof **w, &count);   // (modules already made keep their words)
        if (precise) {
            static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOG("pixel shader %016llx: depth arithmetic kept precise, %zu words added (DM_VK_PRECISE_DEPTH)", (unsigned long long)key, count - *nb / sizeof **w);
            free(*w); *w = precise; *nb = count * sizeof **w;
        }
    }
    // DM_VK_ALPHA_STRIP=1 (read when a module is made, so set before the start; default 0): a pixel shader's alpha test discards removed (vka_spv_fs_strip_alpha_kill).
    // An experiment: pipelines that turn the NVN alpha test on lose it (vka_pso.c logs the first ones)
    if (e->stage == DMSH_VK_STAGE_FS && (e->flags & DMSH_VK_F_ALPHA_TEST) && VKA_ENV("DM_VK_ALPHA_STRIP", 0) && vka_spv_fs_strip_alpha_kill(*w, *nb / sizeof **w)) {
        static _Atomic uint64_t n; uint64_t c = atomic_fetch_add(&n, 1) + 1; if (c == 1 || c == 100 || c == 1000 || c == 5000) VLOG("pixel shaders with the alpha test's discard removed (DM_VK_ALPHA_STRIP): %llu, latest %016llx", (unsigned long long)c, (unsigned long long)key); }
    // DM_VK_TERRAIN_FAST=N (diagnostic, read when a module is made; default 0): Ocarina's ground shader's special path (material coordinates 0, id 160) taken when a
    // splat value > N/100 (shader: 0.502), N >= 100 always (vka_spv_terrain_fast). Changes the image: no performance lever. shortcut: one key only, extend when other ground shaders show up in the GPU profile
    int tf = key == UINT64_C(0x2a712d1a62f11442) ? VKA_ENV("DM_VK_TERRAIN_FAST", 0) : 0;
    if (tf > 0) {
        size_t n = 0; uint32_t *t = vka_spv_terrain_fast(*w, *nb / sizeof **w, tf >= 100 ? -1.0f : tf / 100.0f, &n);
        static _Atomic uint64_t c; uint64_t k = t ? atomic_fetch_add(&c, 1) + 1 : atomic_load(&c);
        VLOG("terrain fast: %016llx %s (DM_VK_TERRAIN_FAST=%d), %llu modules rewritten", (unsigned long long)key, t ? "one-material threshold lowered" : "pattern not found", tf, (unsigned long long)k);
        if (t) { free(*w); *w = t; *nb = n * sizeof **w; }
    }
    // DM_VK_TERRAIN_SKIP=1 (read when a module is made; default 0): in the ground shader a Grad sample with the same inputs as material 1's reuses its result
    // instead of sampling again (vka_spv_sample_reuse, bit-exact). =2 also counts how often (atomic adds after the pool reads' bitmap, logged by vka_tex.c every
    // 300 frames; a diagnostic, needs DM_VK_POOL_FB). shortcut: one key only, like DM_VK_TERRAIN_FAST
    int ts = key == UINT64_C(0x2a712d1a62f11442) ? VKA_ENV("DM_VK_TERRAIN_SKIP", 0) : 0;
    if (ts) {
        int cnt = ts == 2 && vka_pfb_layout() != VK_NULL_HANDLE;
        if (ts == 2 && !cnt) VLOG("terrain fast: DM_VK_TERRAIN_SKIP=2 needs the pool reads' bitmap (DM_VK_POOL_FB): not counted");
        size_t n = 0; int sites = 0; uint32_t *t = vka_spv_sample_reuse(*w, *nb / sizeof **w, cnt ? VKA_POOL_FB_SET : UINT32_MAX, VKA_POOL_FB_BINDING, VKA_PFB_CNT_WORD, &n, &sites);
        static _Atomic uint64_t c; uint64_t k = t ? atomic_fetch_add(&c, 1) + 1 : atomic_load(&c);
        VLOG("terrain fast: %016llx %d Grad samples reuse an equal earlier one (DM_VK_TERRAIN_SKIP=%d%s), %llu modules rewritten", (unsigned long long)key, sites, ts, cnt ? ", counted" : "", (unsigned long long)k);
        if (t) { free(*w); *w = t; *nb = n * sizeof **w; }
    }
    // DM_OOT_LIGHT_CAP=N (read when a module is made, so set before the start; default 0 = off, >= 99 only logs): a pixel shader's per-pixel light loop runs at most N lights
    // of its cluster's list (vka_spv_light_cap; Ocarina: word 452 of the uniform block, fp_c6 in TerrainGround). Which lights go depends on the game's list order. The
    // "oot lights:" line (vka_draw.c) shows the game's limit per frame
    int lc = e->stage == DMSH_VK_STAGE_FS ? VKA_ENV("DM_OOT_LIGHT_CAP", 0) : 0;
    // DM_OOT_SUN_ONLY=1 (M34, read when a module is made; default 0): the costliest lit model pixel shaders (Model.Product.110, gprof 01.12.) light only with the sun
    // (cap 1, the loop folded away); torches, Navi and lanterns go on them. Only these keys, so no recompile storm like DM_OOT_LIGHT_CAP. Link (7d5f72d617cb0dc7) stays lit
    if (!lc && e->stage == DMSH_VK_STAGE_FS && VKA_ENV("DM_OOT_SUN_ONLY", 0)) {
        static const uint64_t sun[] = { 0xe49b1d302b2d7664, 0x1e4d2630d24846d0, 0xa53be6d5a5584838, 0x08bb124dec302ceb, 0x7c40f6d5009d6b8a,
                                        0xf2ea38def967e793, 0x15a2acad05b5b9d2, 0xf14f0f8863871723 };
        for (size_t i = 0; i < sizeof sun / sizeof *sun; i++) if (key == sun[i]) lc = 1;
    }
    if (lc > 0 && lc < 99) {
        size_t n = 0; uint32_t lb; uint32_t *t = vka_spv_light_cap(*w, *nb / sizeof **w, lc, &n, &lb);
        if (t) { free(*w); *w = t; *nb = n * sizeof **w;
            static _Atomic uint64_t c; uint64_t k = atomic_fetch_add(&c, 1) + 1;
            if (k <= 4 || k == 50 || k == 200 || k == 1000) VLOG("light cap: %016llx held to %d lights a pixel (DM_OOT_LIGHT_CAP / DM_OOT_SUN_ONLY), %llu modules rewritten", (unsigned long long)key, lc, (unsigned long long)k); }
    }
    if (e->flags & DMSH_VK_F_SUBGROUP) { single_lane(key, e->stage, w, nb); quad_shuffle(key, e->stage, w, nb); }
    fsum_fit(key, e->stage, w, nb);
    gs_fill(key, e->stage, w, nb);
    vka_tf_prep(key, w, nb);   // a transform feedback capture variant's words get their capture (vka_tf.c; a key of no variant, every library key among them: untouched)
}
// A library module's words. With the mesh draws drawn through compute (V.memu, vka_memu.c), a pixel shader of per-primitive inputs is only ever drawn behind the generated
// vertex shader: every module of it is made from its words with those inputs flat (vka_memu_fs_flat), so the variants and retypes made from them are too; likewise a
// pixel shader's early discards made demotions (kill_demote)
// The profile identifies a depth-only fragment shader whose entire operation
// is a 2D sample at location 0. Check the descriptor ABI on older libraries too.
int vka_depth_copy_module(const vka_shlib *lib, const dmsh_vk_entry *e) {
    if (!V.qcom_old || !DM_GAME_DEPTH_COPY_FS || !e || e->key != DM_GAME_DEPTH_COPY_FS ||
        e->stage != DMSH_VK_STAGE_FS || e->bind_count != 2) return 0;
    const dmsh_vk_bind *b = vka_shlib_binds(lib, e);
    return b && !b[0].set && !b[1].set && b[0].count == 1 && b[1].count == 1 &&
           b[0].binding == 256 && b[0].kind == DMSH_VK_KIND_SUPPORT && b[0].desc == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
           b[1].binding == 257 && b[1].kind == DMSH_VK_KIND_TEX && b[1].desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
}

static uint32_t *lib_words(const vka_shlib *L, const dmsh_vk_entry *e, const dmsh_vk_module *m, size_t *nb, char *err, size_t errn) {
    if (vka_depth_copy_module(L, e)) {
        static const uint32_t code[] =
#include "depth_copy_words.h"
        ;
        uint32_t *copy = malloc(sizeof code);
        if (!copy) { snprintf(err, errn, "out of memory for depth copy shader"); return NULL; }
        memcpy(copy, code, sizeof code);
        *nb = sizeof code;
        VLOG("depth copy %016llx: viewport coordinates for the screen triangle", (unsigned long long)e->key);
        return copy;
    }
    uint32_t *w = spv_get(L, m, nb, err, errn);   // (ours: DM_VK_SPV_OVERRIDE, DM_VK_FRONT_FLIP)
    if (w && e && e->stage == DMSH_VK_STAGE_CS) {
        uint64_t indexed = 0;
        const dmsh_vk_bind *bind = vka_shlib_binds(L, e);
        for (unsigned i = 0; i < e->bind_count; i++) {
            const dmsh_vk_bind *b = &bind[i];
            if (b->set == DMSH_VK_SET_DRAW && b->count > 1 && b->binding < 64 &&
                ((b->kind == DMSH_VK_KIND_TEX_C2A && (b->desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || b->desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)) ||
                 (b->kind == DMSH_VK_KIND_SAMP_C2A && b->desc == VK_DESCRIPTOR_TYPE_SAMPLER))) indexed |= UINT64_C(1) << b->binding;
        }
        size_t out_nw;
        uint32_t *fixed = vka_spv_sampled_nonuniform(w, *nb / 4, indexed, &out_nw);
        if (fixed) {
            free(w);
            if (!V.sampled_nonuniform) {
                free(fixed);
                snprintf(err, errn, "shader %016llx: indexed texture handles require shaderSampledImageArrayNonUniformIndexing", (unsigned long long)e->key);
                return NULL;
            }
            w = fixed;
            *nb = out_nw * 4;
        }
    }
    if (w && V.memu && e && e->stage == DMSH_VK_STAGE_FS && (e->flags & DMSH_VK_F_MESH_PRIM)) {
        size_t on = 0; char e2[160]; uint32_t *o = vka_memu_fs_flat(w, *nb / 4, &on, e2, sizeof e2);
        if (o) { free(w); w = o; *nb = on * 4; }
        else if (e2[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("pixel shader %016llx: per-primitive inputs not made flat (%s): its pipelines are refused", (unsigned long long)e->key, e2); }
    }
    // A device without 64-bit integers in shaders (Qualcomm's driver on the Adreno 740): a module that declares them only to make buffer pointers from two 32-bit words is
    // rewritten without them (vka_spv_no_int64), else the driver refuses every pipeline of it (-13). Every variant and retype is made from these words, so they have it too
    if (w && !V.int64 && vka_spv_declares_int64(w, *nb / 4)) {
        size_t on = 0; int changed = 0; char e2[160]; uint32_t *o = vka_spv_no_int64(w, *nb / 4, &on, &changed, e2, sizeof e2);
        unsigned long long key = e ? (unsigned long long)e->key : 0;
        if (o) {
            free(w); w = o; *nb = on * 4;
            static _Atomic int n; if (!atomic_fetch_add(&n, 1)) VLOG("shaderInt64: none on this device: modules that use 64-bit integers only for buffer addresses are made without them, as SPIR-V 1.5 (the first: %016llx)", key);
        } else { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("shader %016llx: uses 64-bit integers %s and the device has no shaderInt64: its pipelines are refused", key, e2[0] ? e2 : "beyond buffer addresses"); }
    }
    if (w && e && e->stage == DMSH_VK_STAGE_CS && V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY && *nb >= 256*1024) {
        size_t on = 0;
        uint32_t *flat = vka_spv_local_selects(w, *nb / 4, &on);
        if (flat) {
            VLOG("compute %016llx: flattened local selections (%zu to %zu words)", (unsigned long long)e->key, *nb / 4, on);
            free(w); w = flat; *nb = on * 4;
        }
    }
    if (w && e && e->stage == DMSH_VK_STAGE_CS && e->shared) {
        size_t on = 0;
        uint32_t *fixed = vka_spv_reduction_barriers(w, *nb / 4, &on);
        if (fixed) {
            free(w); w = fixed; *nb = on * 4;
        }
    }
    if (w && e && e->stage == DMSH_VK_STAGE_FS) kill_demote(e->key, &w, nb);   // early discards ahead of implicit derivatives made demotions, in every module of a pixel shader
    if (w && e && vka_tbuf_mask(e, vka_shlib_binds(L, e))) {   // texel buffers read past the elements their views start early by, in every module of the shader (vka_tbuf.c vka_tbuf_view)
        size_t on = 0; char e2[160] = ""; uint32_t *o = NULL;
        if (vka_spv_tbuf_skip(w, *nb / 4, VKA_TB_SKIP_BINDING(e->stage), &o, &on, e2, sizeof e2) < 0) {
            vka_tbuf_refuse(e->key);
            static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("shader %016llx: its texel buffers cannot start before the game's (%s): one between two aligned offsets is not bound", (unsigned long long)e->key, e2);
        } else if (o) { free(w); w = o; *nb = on * 4; }
    }
    return w;
}
// Whether compute shader e may read its group counts from its c0 bank (spv_cdim.h): 0 only when it binds no c0 or reads neither count element
static uint8_t cs_cdim(const vka_shlib *L, const dmsh_vk_entry *e, const uint32_t *w, size_t nw) {
    if (!L || !e || !w || nw < 5 || !w[3]) return 1;
    const dmsh_vk_bind *b = vka_shlib_binds(L, e);
    uint32_t bind = UINT32_MAX;
    for (unsigned i = 0; i < e->bind_count; i++)
        if (b[i].kind == DMSH_VK_KIND_DRVCB && b[i].reg == 0) { bind = b[i].binding; break; }
    if (bind == UINT32_MAX) return 0;
    uint32_t *sc = malloc((size_t)w[3] * sizeof *sc); if (!sc) return 1;
    int r = spv_cdim_read(w, nw, bind, sc); free(sc);
    return (uint8_t)(r != 0);
}
static void resolve_uniform_images(vka_shader *s, uint32_t *w, size_t nw, int only_lower);
static VkShaderModule spv_module_(const vka_shlib *L, const dmsh_vk_entry *e, const dmsh_vk_module *m, uint64_t key, const char **why, char *err, size_t errn, uint8_t *fcomp, uint8_t *fs_kill, vka_vs_cover *vs_cov, uint8_t *cdim, uint32_t *light_bind, dmsh_vk_entry *vin, vka_shader *compute, VkShaderModule *depth_color, uint8_t *discards) {
    size_t nb = 0; uint32_t *w = lib_words(L, e, m, &nb, err, errn);
    if (!w) { *why = err; return VK_NULL_HANDLE; }
    if (compute) resolve_uniform_images(compute, w, nb / 4, 0);
    if (fcomp && vka_spv_fout_comps(w, nb / 4, fcomp)) memset(fcomp, 0xf, 8);   // a pixel shader's output components (the colour write mask: vka_draw.c)
    if (fs_kill) *fs_kill = (uint8_t)(vka_spv_fs_may_discard(w, nb / 4) != 0);
    if (vs_cov) vka_spv_vs_cover(w, nb / 4, vs_cov);
    if (vin) {   // a vertex shader's array inputs, all their locations (older libraries recorded only the first)
        vka_spv_vin_arrays(w, nb / 4, &vin->vin_mask, &vin->vin_types);
        if (vin->vin_mask != e->vin_mask || vin->vin_types != e->vin_types)
            VLOG("shader %016llx: recovered vertex input array locations (%#x -> %#x)", (unsigned long long)key, e->vin_mask, vin->vin_mask);
    }
    if (cdim) *cdim = cs_cdim(L, e, w, nb / 4);
    if (light_bind && VKA_ENV("DM_OOT_LIGHT_CAP", 0) > 0) { size_t n; uint32_t lb; vka_spv_light_cap(w, nb / 4, 0, &n, &lb); *light_bind = lb + 1; }   // (before prep_words patches it; UINT32_MAX + 1 = 0: none)
    if (discards) *discards = (uint8_t)vka_spv_discards(w, nb / 4);
    prep_words(e, key, &w, &nb);
    // DM_VK_FS_SCALE=<pixel key>:<factor>,... (read when the module is made: the env file): its colour output 0 times the factor (vka_spv_fout_scale), a workaround switch
    const char *fsc = e->stage == DMSH_VK_STAGE_FS ? VKA_ENV_STR("DM_VK_FS_SCALE") : NULL; char kx[20];
    if (fsc && *fsc) { snprintf(kx, sizeof kx, "%016llx:", (unsigned long long)key); const char *p = strstr(fsc, kx);
        if (p) { float f = strtof(p + 17, NULL); size_t on = 0; char e2[200] = ""; uint32_t *o = vka_spv_fout_scale(w, nb / 4, f, &on, e2, sizeof e2);
            if (o) { free(w); w = o; nb = on * 4; VLOG("pixel shader %016llx (variant %u): colour output 0 scaled by %g (DM_VK_FS_SCALE)", (unsigned long long)key, m->variant, f); }
            else VRED("pixel shader %016llx: DM_VK_FS_SCALE not applied: %s", (unsigned long long)key, e2); } }
    if (depth_color) {
        size_t count;
        uint32_t *aux = vka_spv_depth_color(w, nb / 4, &count);
        if (aux) {
            VkShaderModuleCreateInfo info = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = count * 4, .pCode = aux};
            if (vk.vkCreateShaderModule(V.dev, &info, NULL, depth_color)) {
                *depth_color = VK_NULL_HANDLE;
                VRED_ONCE("could not create the depth-only colour variant");
            }
            free(aux);
        }
    }
    if (compute && e->mod_count == 1) compute->empty_compute = vka_spv_compute_empty(w, nb / 4);
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nb, .pCode = w};
    VkShaderModule mod = VK_NULL_HANDLE; VkResult r = mod_create(&ci, &mod);
    free(w);
    if (r) { snprintf(err, errn, "vkCreateShaderModule %d (variant %u of %016llx)", r, m->variant, (unsigned long long)key); *why = err; return VK_NULL_HANDLE; }
    return mod;
}
static VkShaderModule spv_module(const vka_shlib *L, const dmsh_vk_entry *e, const dmsh_vk_module *m, uint64_t key, const char **why, char *err, size_t errn) { return spv_module_(L, e, m, key, why, err, errn, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL); }
// An instanced variant (vka_draw.c's instanced runs): the base module with the uniform block at `binding` read at data[i + d] (vka_spv_instance), made from the
// library's SPIR-V; the caller caches it. VK_NULL_HANDLE (the reason logged a few times) when the shader cannot take it
VkShaderModule vka_shader_inst_module(vka_shader *s, uint32_t binding, uint32_t loc) {
    char err[256]; const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
    if (!w) return VK_NULL_HANDLE;
    prep_words(s->e, s->key, &w, &nb);
    size_t on = 0; uint32_t *o = vka_spv_instance(w, nb / 4, binding, loc, &on, err, sizeof err);
    free(w);
    if (!o) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VLOG("instanced runs: shader %016llx (binding %u) takes no variant: %s", (unsigned long long)s->key, binding, err); return VK_NULL_HANDLE; }
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
    VkShaderModule mod = VK_NULL_HANDLE; VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod);
    free(o);
    if (r) { VRED("instanced runs: variant of %016llx (binding %u): vkCreateShaderModule %d", (unsigned long long)s->key, binding, r); return VK_NULL_HANDLE; }
    return mod;
}
// A pixel shader drawn behind another mesh module than its own (vka_draw.c mesh_cut's depth draw): its base module with the inputs moved or made constant by map
// (vka_spv_input_remap), as a shader of its own (another key, so neither the pipeline table nor the prewarm list takes it for the library's shader). Made once per
// (shader, map); NULL when the rewrite refuses it (logged)
vka_shader *vka_shader_remap(vka_shader *s, uint64_t map) {
    static struct { vka_shader *s, *v; uint64_t map; } cache[32]; static int ncache; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    if (!s || s->e->stage != DMSH_VK_STAGE_FS) return NULL;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < ncache; i++) if (cache[i].s == s && cache[i].map == map) { vka_shader *v = cache[i].v; pthread_mutex_unlock(&mu); return v; }
    vka_shader *v = NULL; char err[256] = ""; uint32_t mv = 0, cs = 0;
    const dmsh_vk_module *m = ncache < 32 ? vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE) : NULL;
    size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
    if (w && (s->e->flags & DMSH_VK_F_SUBGROUP)) single_lane(s->key, s->e->stage, &w, &nb);
    size_t on = 0; uint32_t *o = w ? vka_spv_input_remap(w, nb / 4, map, &on, &mv, &cs, err, sizeof err) : NULL;
    free(w);
    VkShaderModule mod = VK_NULL_HANDLE;
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o}; VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod);
             if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } }
    free(o);
    if (mod && (v = calloc(1, sizeof *v))) {
        *v = *s; memset(v->mods, 0, sizeof v->mods); v->mods[DMSH_VK_MOD_BASE] = mod;
        v->vin = v->fout = NULL; v->img = NULL; v->tex = NULL; v->gslink = NULL; v->gs_claim = VK_NULL_HANDLE; v->inst_bind = 0;
        v->key = s->key ^ 0x52454d41505f5053ull ^ map * 0x9E3779B97F4A7C15ull;   // ("REMAP_PS"): no library key
        VLOG("pixel shader %016llx for another mesh module: inputs at locations %#x moved, at %#x made (0, 0, 0, 1) (map %016llx)", (unsigned long long)s->key, mv, cs, (unsigned long long)map);
    } else {
        if (mod) vk.vkDestroyShaderModule(V.dev, mod, NULL);
        VRED("pixel shader %016llx: its inputs not moved for another mesh module (map %016llx): %s", (unsigned long long)s->key, (unsigned long long)map, err[0] ? err : ncache >= 32 ? "too many such shaders" : "nothing to move");
    }
    if (ncache < 32) { cache[ncache].s = s; cache[ncache].map = map; cache[ncache++].v = v; }
    pthread_mutex_unlock(&mu);
    return v;
}
// The dual-source module (DMSH_VK_MOD_DUAL) of a pixel shader the library has none of: one whose colour outputs are exactly the float outputs 0 and 1 (the rewrite checks
// the module itself), made from its base module (vka_spv_dual_source)
static int dual_made_here(const vka_shader *s) {
    return s->e && s->e->stage == DMSH_VK_STAGE_FS && s->e->fout_mask == 3 && (s->e->fout_types & 0xf) == (DMSH_VK_TYPE_FLOAT | DMSH_VK_TYPE_FLOAT << 2)
        && !vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_DUAL) && vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
}
// A module's words: the library's module of that variant, or the dual-source one made from the base module (dual_made_here)
static uint32_t *variant_words(const vka_shader *s, int variant, size_t *nb, char *err, size_t errn) {
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, variant);
    if (m) return lib_words(s->lib, s->e, m, nb, err, errn);
    if (variant != DMSH_VK_MOD_DUAL || !dual_made_here(s)) { snprintf(err, errn, "no module of variant %d", variant); return NULL; }
    uint32_t *w = lib_words(s->lib, s->e, vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE), nb, err, errn);
    size_t on = 0; uint32_t *o = w ? vka_spv_dual_source(w, *nb / 4, &on, err, errn) : NULL;
    free(w); if (o) *nb = on * 4;
    return o;
}
VkShaderModule vka_shader_module(vka_shader *s, int variant) {
    if (variant < 0 || variant > DMSH_VK_MOD_SHUFFLE_LDS) return VK_NULL_HANDLE;
    if (s->mods[variant]) return s->mods[variant];
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, variant);
    if (!m && !(variant == DMSH_VK_MOD_DUAL && !s->no_dual && dual_made_here(s))) return VK_NULL_HANDLE;
    const char *why = NULL; char err[256] = "";
    VkShaderModule mod = VK_NULL_HANDLE;
    if (m) mod = spv_module(s->lib, s->e, m, s->key, &why, err, sizeof err);
    else {   // (the dual-source module made here: a refusal is remembered, so the draw asks once)
        size_t nb = 0; uint32_t *w = variant_words(s, variant, &nb, err, sizeof err);
        if (w) { prep_words(s->e, s->key, &w, &nb);
                 VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nb, .pCode = w};
                 VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } }
        free(w);
        if (!mod) { pthread_mutex_lock(&g_mu); s->no_dual = 1; pthread_mutex_unlock(&g_mu);
                    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("pixel shader %016llx: no dual-source module (%s); its SRC1 blend factors read zero", (unsigned long long)s->key, err);
                    return VK_NULL_HANDLE; }
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("pixel shader %016llx: dual-source module made from its base module (output 1 at Location 0 Index 1)", (unsigned long long)s->key);
    }
    if (!mod) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("shader %016llx variant %d: %s", (unsigned long long)s->key, variant, why); return VK_NULL_HANDLE; }
    pthread_mutex_lock(&g_mu);
    if (s->mods[variant]) { pthread_mutex_unlock(&g_mu); vk.vkDestroyShaderModule(V.dev, mod, NULL); return s->mods[variant]; }
    s->mods[variant] = mod;
    pthread_mutex_unlock(&g_mu);
    return mod;
}
int vka_shader_has_dual(vka_shader *s) {
    if (!s || !s->e || s->e->stage != DMSH_VK_STAGE_FS) return 0;
    if (vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_DUAL)) return 1;
    return !s->no_dual && dual_made_here(s) && vka_shader_module(s, DMSH_VK_MOD_DUAL) != VK_NULL_HANDLE;
}
// A geometry shader that writes memory, with those writes made by one run per primitive (vka_spv_gs_claim: the Adreno 840 runs a geometry shader several times for each
// primitive, each run writing memory). out NULL: only counts them. Made from the base module after the one-invocation subgroup rewrite
static int gs_words(vka_shader *s, uint32_t **out, size_t *on, char *err, size_t errn) {
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, errn) : NULL;
    if (!w) return -1;
    prep_words(s->e, s->key, &w, &nb);
    int r = vka_spv_gs_claim(w, nb / 4, VKA_GS_CLAIM_BINDING, out, on, err, errn);
    free(w); return r;
}
VkShaderModule vka_shader_gs_module(vka_shader *s) {
    if (s->gs_fx <= 0) return VK_NULL_HANDLE;
    if (s->gs_claim) return s->gs_claim;
    uint32_t *o = NULL; size_t on = 0; char err[256] = ""; VkShaderModule mod = VK_NULL_HANDLE;
    if (gs_words(s, &o, &on, err, sizeof err) > 0 && o) {
        VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
        VkResult r = mod_create(&ci, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; }
    }
    free(o);
    if (!mod) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("geometry shader %016llx: module with the claim not made: %s", (unsigned long long)s->key, err); return VK_NULL_HANDLE; }
    pthread_mutex_lock(&g_mu);
    if (s->gs_claim) { pthread_mutex_unlock(&g_mu); vk.vkDestroyShaderModule(V.dev, mod, NULL); return s->gs_claim; }
    s->gs_claim = mod;
    pthread_mutex_unlock(&g_mu);
    return mod;
}
// A task or mesh shader's base module with its specialization constants made plain constants, the GL depth one (DMSH_VK_SPEC_GL_DEPTH) set to gl, when it reads a subgroup
// lane built-in (vka_spv_spec_freeze: Qualcomm's driver reads the lane as 0 in a compute or mesh module with any specialization constant, and the translated mesh code takes
// its vertex and primitive slots from the lane). Made once per value; VK_NULL_HANDLE: the module needs none, its pipelines take the base module and VkSpecializationInfo
// On by default (DM_VK_SPEC_FOLD=0 turns it off). Right lanes once made the plane stores of the translator's mesh code (a chain of per-component stores into the output
// arrays at a lane-derived vertex) run Qualcomm's compiler out of memory; the translator now stores them into a workgroup copy written to the outputs once (docs/reference/shaders.md,
// "Mesh plane stores into outputs exhaust Qualcomm's compiler"), which needs a library of that chain
VkShaderModule vka_shader_spec_module(vka_shader *s, int gl) {
    if (!VKA_ENV("DM_VK_SPEC_FOLD", 1)) return VK_NULL_HANDLE;
    gl = gl != 0;
    pthread_mutex_lock(&g_mu); VkShaderModule have = s->frz[gl]; int none = s->frz_none; pthread_mutex_unlock(&g_mu);
    if (have || none) return have;
    char err[256] = ""; VkShaderModule mod = VK_NULL_HANDLE;
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
    if (w) prep_words(s->e, s->key, &w, &nb);
    size_t on = 0; uint32_t *o = w ? vka_spv_spec_freeze(w, nb / 4, DMSH_VK_SPEC_GL_DEPTH, (uint32_t)gl, &on) : NULL;
    free(w);
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
             VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod); free(o);
             if (r) { mod = VK_NULL_HANDLE; static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("%s shader %016llx: module with its specialization constants folded not made (vkCreateShaderModule %d): its subgroup lanes read 0 on Qualcomm's driver", stage_name(s->e->stage), (unsigned long long)s->key, r); }
             else { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOG("%s shader %016llx: specialization constants folded into the module (GL depth %d), so its subgroup lanes read right", stage_name(s->e->stage), (unsigned long long)s->key, gl); } }
    pthread_mutex_lock(&g_mu);
    if (!mod) s->frz_none = 1;
    else if (s->frz[gl]) { VkShaderModule had = s->frz[gl]; pthread_mutex_unlock(&g_mu); vk.vkDestroyShaderModule(V.dev, mod, NULL); return had; }
    else s->frz[gl] = mod;
    pthread_mutex_unlock(&g_mu);
    return mod;
}

// A geometry shader's module for one vertex / pixel pair: outputs added for the pixel inputs it does not write (vka_spv_gs_link: the passthrough copies a geometry shader
// translated alone lacks; Qualcomm's driver refuses such a pipeline with -13). Made once per pair (and claim choice), kept for the process. VK_NULL_HANDLE: nothing to add, or
// not made (logged): the caller's module as before
struct vka_gslink { struct vka_gslink *next; const vka_shader *vs, *fs; int claim; VkShaderModule mod; };
static uint32_t *base_words(vka_shader *s, size_t *nb, char *err, size_t errn) {
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    return m ? lib_words(s->lib, s->e, m, nb, err, errn) : NULL;
}
VkShaderModule vka_shader_gs_link_module(vka_shader *gs, vka_shader *vs, vka_shader *fs, int claim) {
    if (!gs || !vs || !fs || !VKA_ENV("DM_VK_GS_LINK", 1)) return VK_NULL_HANDLE;
    pthread_mutex_lock(&g_mu);
    for (struct vka_gslink *l = gs->gslink; l; l = l->next) if (l->vs == vs && l->fs == fs && l->claim == claim) { VkShaderModule m = l->mod; pthread_mutex_unlock(&g_mu); return m; }
    pthread_mutex_unlock(&g_mu);
    char err[256] = ""; size_t gn = 0, vn = 0, fn = 0, on = 0; uint32_t *g = NULL, *o = NULL, copied = 0, nulled = 0; VkShaderModule mod = VK_NULL_HANDLE;
    if (claim) { if (gs_words(gs, &g, &gn, err, sizeof err) <= 0) { free(g); g = NULL; } }   // (gn in words)
    else if ((g = base_words(gs, &gn, err, sizeof err))) { prep_words(gs->e, gs->key, &g, &gn); gn /= 4; }
    uint32_t *v = g ? base_words(vs, &vn, err, sizeof err) : NULL, *f = v ? base_words(fs, &fn, err, sizeof err) : NULL;
    if (f) o = vka_spv_gs_link(g, gn, v, vn / 4, f, fn / 4, &copied, &nulled, &on, err, sizeof err);
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
             VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } }
    free(g); free(v); free(f); free(o);
    if (mod) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VLOG("geometry shader %016llx: outputs added for pixel shader %016llx's inputs it does not write: locations %#x copied from vertex shader %016llx, %#x null (vka_spv_gs_link)",
                                                                       (unsigned long long)gs->key, (unsigned long long)fs->key, copied, (unsigned long long)vs->key, nulled); }
    else if (err[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("geometry shader %016llx with pixel shader %016llx: inputs it does not write not added (%s); a driver may refuse the pipeline", (unsigned long long)gs->key, (unsigned long long)fs->key, err); }
    pthread_mutex_lock(&g_mu);
    for (struct vka_gslink *l = gs->gslink; l; l = l->next) if (l->vs == vs && l->fs == fs && l->claim == claim) {
        VkShaderModule had = l->mod; pthread_mutex_unlock(&g_mu); if (mod && mod != had) vk.vkDestroyShaderModule(V.dev, mod, NULL); return had; }
    struct vka_gslink *l = malloc(sizeof *l);
    if (l) { *l = (struct vka_gslink){gs->gslink, vs, fs, claim, mod}; gs->gslink = l; }
    pthread_mutex_unlock(&g_mu);
    if (!l && mod) { vk.vkDestroyShaderModule(V.dev, mod, NULL); return VK_NULL_HANDLE; }
    return mod;
}
// DM_VK_VARY_TRIM=1 (live, default 0; =2 also packs them into fewer locations, vka_spv_vary_pack): a vertex / pixel pair's modules with the varyings cut to the components the pixel shader reads (vka_spv_vary_fs / _vs:
// Ocarina's lit pass writes 31.7 components a vertex and reads 19.1, bcdec/LICHT-DRAWS-2026-12-03.md). Both made from the base words, once per pair, kept for the process.
// *vm / *fm VK_NULL_HANDLE: that stage keeps its base module (a cut pixel module is valid behind an uncut vertex module, never the reverse: vm only comes with fm)
struct vka_varypair { struct vka_varypair *next; uint64_t vs, fs; int pack; VkShaderModule vm, fm; };
static struct vka_varypair *g_vary; static pthread_mutex_t g_varymu = PTHREAD_MUTEX_INITIALIZER;
// mode: bit 0 pack (DM_VK_VARY_TRIM=2), bit 1 the tangent frame from derivatives first (DM_VK_TAN_DERIV, vka_spv_tan_deriv), bit 2 its sign negated,
// bit 3 locations 7 / 8 computed from uv0 first (DM_VK_UV_PS, vka_spv_uv_ps; vka_draw.c saw the stages' uniform slots 1 and 2 bound alike),
// bit 4 location 3 rebuilt from gl_FragCoord (DM_VK_WPOS_DEPTH, vka_spv_wpos; slots 0 and 1 bound alike)
void vka_shader_vary_pair(vka_shader *vs, vka_shader *fs, int mode, VkShaderModule *vm, VkShaderModule *fm) {
    int pack = mode & 1;
    *vm = *fm = VK_NULL_HANDLE;
    pthread_mutex_lock(&g_varymu);
    for (struct vka_varypair *p = g_vary; p; p = p->next) if (p->vs == vs->key && p->fs == fs->key && p->pack == mode) { *vm = p->vm; *fm = p->fm; pthread_mutex_unlock(&g_varymu); return; }
    pthread_mutex_unlock(&g_varymu);
    char err[256] = ""; size_t vn = 0, fn = 0, fon = 0, von = 0; uint32_t fcut = 0, vcut = 0, *vo = NULL;
    uint32_t *v = base_words(vs, &vn, err, sizeof err), *f = v ? base_words(fs, &fn, err, sizeof err) : NULL;
    if (v) prep_words(vs->e, vs->key, &v, &vn);
    if (f) prep_words(fs->e, fs->key, &f, &fn);
    int tan = 0;
    if (f && (mode & 2)) { size_t tn = 0; char terr[160] = ""; uint32_t *t = vka_spv_tan_deriv(f, fn / 4, (mode & 4) != 0, &tn, terr, sizeof terr);
        static _Atomic uint64_t ntan, nno;
        if (t) { free(f); f = t; fn = tn * 4; tan = 1; uint64_t c = atomic_fetch_add(&ntan, 1) + 1;
                 if (c <= 8 || c % 100 == 0) VLOG("tangent from derivatives (DM_VK_TAN_DERIV=%d): pixel %016llx reads locations 4 and 5 no more; %llu pixel shaders", mode & 4 ? 2 : 1, (unsigned long long)fs->key, (unsigned long long)c); }
        else if (atomic_fetch_add(&nno, 1) < 8) VLOG("tangent from derivatives: pixel %016llx kept: %s", (unsigned long long)fs->key, terr); }
    if (f && (mode & 8)) { size_t un = 0; char uerr[160] = ""; uint32_t vb[2] = {~0u, ~0u}, fb[2] = {~0u, ~0u}, ul = 0;   // the stages' bindings of uniform slots 1 and 2
        for (unsigned i = 0; i < vs->e->bind_count; i++) if (vs->b[i].kind == DMSH_VK_KIND_CBUF && (vs->b[i].reg == 1 || vs->b[i].reg == 2)) vb[vs->b[i].reg - 1] = vs->b[i].binding;
        for (unsigned i = 0; i < fs->e->bind_count; i++) if (fs->b[i].kind == DMSH_VK_KIND_CBUF && (fs->b[i].reg == 1 || fs->b[i].reg == 2)) fb[fs->b[i].reg - 1] = fs->b[i].binding;
        uint32_t *u = vka_spv_uv_ps(v, vn / 4, f, fn / 4, vb, fb, 2, &ul, &un, uerr, sizeof uerr);
        static _Atomic uint64_t nuv, nkeep;
        if (u) { free(f); f = u; fn = un * 4; tan = 1; uint64_t c = atomic_fetch_add(&nuv, 1) + 1;
                 if (c <= 8 || c % 10 == 0) VLOG("texture coordinates in the pixel shader (DM_VK_UV_PS=1): pixel %016llx behind vertex %016llx reads locations %#x no more; %llu pairs", (unsigned long long)fs->key, (unsigned long long)vs->key, ul, (unsigned long long)c); }
        else if (atomic_fetch_add(&nkeep, 1) < 8) VLOG("texture coordinates in the pixel shader: pixel %016llx behind vertex %016llx kept: %s", (unsigned long long)fs->key, (unsigned long long)vs->key, uerr); }
    if (f && (mode & 16)) { size_t wn = 0; char werr[160] = ""; uint32_t vb[2] = {~0u, ~0u}, fb[3] = {~0u, ~0u, ~0u}, *u = NULL;   // c3, c4 (and the pixel stage's c0) bindings
        for (unsigned i = 0; i < vs->e->bind_count; i++) if (vs->b[i].kind == DMSH_VK_KIND_CBUF && (vs->b[i].reg == 0 || vs->b[i].reg == 1)) vb[vs->b[i].reg] = vs->b[i].binding;
        for (unsigned i = 0; i < fs->e->bind_count; i++) { if (fs->b[i].kind == DMSH_VK_KIND_CBUF && (fs->b[i].reg == 0 || fs->b[i].reg == 1)) fb[fs->b[i].reg] = fs->b[i].binding;
                                                          if (fs->b[i].kind == DMSH_VK_KIND_DRVCB && fs->b[i].reg == 0) fb[2] = fs->b[i].binding; }
        if (vb[0] == ~0u || vb[1] == ~0u || fb[0] == ~0u || fb[1] == ~0u || fb[2] == ~0u) snprintf(werr, sizeof werr, "c3, c4 or the pixel c0 not bound");
        else u = vka_spv_wpos(v, vn / 4, f, fn / 4, vb, fb, &wn, werr, sizeof werr);
        static _Atomic uint64_t nwp, nwk;
        if (u) { free(f); f = u; fn = wn * 4; tan = 1; uint64_t c = atomic_fetch_add(&nwp, 1) + 1;
                 if (c <= 8 || c % 10 == 0) VLOG("position from depth (DM_VK_WPOS_DEPTH=1): pixel %016llx behind vertex %016llx reads location 3 no more; %llu pairs", (unsigned long long)fs->key, (unsigned long long)vs->key, (unsigned long long)c); }
        else if (atomic_fetch_add(&nwk, 1) < 8) VLOG("position from depth: pixel %016llx behind vertex %016llx kept: %s", (unsigned long long)fs->key, (unsigned long long)vs->key, werr); }
    uint32_t *fo = f ? vka_spv_vary_fs(f, fn / 4, &fcut, &fon, err, sizeof err) : NULL;
    if (!fo && tan) { fo = f; fon = fn / 4; f = NULL; err[0] = 0; }   // nothing to cut: the derived-tangent module as it is
    if (fo) vo = vka_spv_vary_vs(v, vn / 4, fo, fon, &vcut, &von, err, sizeof err);
    uint32_t lb = 0, la = 0;   // DM_VK_VARY_TRIM=2: the pixel inputs' locations before / after packing
    if (fo && pack) { uint32_t *pv = NULL, *pf = NULL; size_t pvn = 0, pfn = 0;
        if (vka_spv_vary_pack(vo ? vo : v, vo ? von : vn / 4, fo, fon, &pv, &pvn, &pf, &pfn, &lb, &la)) { free(vo); free(fo); vo = pv; von = pvn; fo = pf; fon = pfn; } }
    VkShaderModule a = VK_NULL_HANDLE, b = VK_NULL_HANDLE;
    if (fo) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = fon * 4, .pCode = fo}; if (mod_create(&ci, &b)) b = VK_NULL_HANDLE; }
    if (vo && b) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = von * 4, .pCode = vo}; if (mod_create(&ci, &a)) a = VK_NULL_HANDLE; }
    if (la && b && !a) { vk.vkDestroyShaderModule(V.dev, b, NULL); b = VK_NULL_HANDLE; snprintf(err, sizeof err, "packed vertex module not made"); }   // packed: the pixel module needs its vertex twin
    free(v); free(f); free(fo); free(vo);
    static _Atomic uint64_t npair, ncomp, nloc; uint64_t c = b ? atomic_fetch_add(&npair, 1) + 1 : 0;
    if (la) atomic_fetch_add(&nloc, lb - la);
    if (a) atomic_fetch_add(&ncomp, (uint64_t)__builtin_popcount(vcut));
    if (c && (c <= 8 || c == 50 || c == 200 || c % 500 == 0))
        VLOG("varyings cut (DM_VK_VARY_TRIM=%d): pixel %016llx inputs %#x narrowed, vertex %016llx outputs %#x, locations %u -> %u; %llu pairs, %llu vertex outputs narrowed, %llu locations saved",
             pack ? 2 : 1, (unsigned long long)fs->key, fcut, (unsigned long long)vs->key, vcut, lb, la ? la : lb, (unsigned long long)c, (unsigned long long)atomic_load(&ncomp), (unsigned long long)atomic_load(&nloc));
    else if (!b && err[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("varyings of %016llx / %016llx not cut: %s", (unsigned long long)vs->key, (unsigned long long)fs->key, err); }
    pthread_mutex_lock(&g_varymu);
    for (struct vka_varypair *p = g_vary; p; p = p->next) if (p->vs == vs->key && p->fs == fs->key && p->pack == mode) {   // another thread made it first: its modules win (ours never left here)
        *vm = p->vm; *fm = p->fm; pthread_mutex_unlock(&g_varymu);
        if (a) vk.vkDestroyShaderModule(V.dev, a, NULL);
        if (b) vk.vkDestroyShaderModule(V.dev, b, NULL);
        return; }
    struct vka_varypair *p = malloc(sizeof *p);
    if (p) { *p = (struct vka_varypair){g_vary, vs->key, fs->key, mode, a, b}; g_vary = p; }
    pthread_mutex_unlock(&g_varymu);
    *vm = a; *fm = b;
}
// The base vertex module with the inputs of umask / smask retyped (vka_spvpatch.c): made once per pair of masks, kept for the process like the base module
struct vka_vinmod { struct vka_vinmod *next; uint32_t u, s; VkShaderModule mod; };
VkShaderModule vka_shader_vin_module(vka_shader *s, uint32_t umask, uint32_t smask) {
    pthread_mutex_lock(&g_mu);
    for (struct vka_vinmod *v = s->vin; v; v = v->next) if (v->u == umask && v->s == smask) { VkShaderModule m = v->mod; pthread_mutex_unlock(&g_mu); return m; }
    pthread_mutex_unlock(&g_mu);
    VkShaderModule mod = VK_NULL_HANDLE; char err[256] = ""; int own = 0;   // own: made here (the base module of the fallback is the shader's, never destroyed)
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
    if (w) prep_words(s->e, s->key, &w, &nb);
    size_t on = 0; uint32_t *o = w ? vka_spv_vin_retype(w, nb / 4, umask, smask, &on, err, sizeof err) : NULL;
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
             VkResult r = mod_create(&ci, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } else own = 1; }
    free(w); free(o);
    if (!mod) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("vertex shader %016llx: inputs %#x (uint) / %#x (int) not retyped: %s; the base module reads them as floats", (unsigned long long)s->key, umask, smask, err);
                mod = vka_shader_module(s, DMSH_VK_MOD_BASE); }
    // Two threads (the frame path and a prewarm or optimizer thread) may have made it at once: the first one in the list wins, the other's module is destroyed
    pthread_mutex_lock(&g_mu);
    for (struct vka_vinmod *o = s->vin; o; o = o->next) if (o->u == umask && o->s == smask) {
        VkShaderModule w = o->mod; pthread_mutex_unlock(&g_mu);
        if (own && mod != w) vk.vkDestroyShaderModule(V.dev, mod, NULL);   // (no pipeline was made from it: it never left this function)
        return w; }
    struct vka_vinmod *v = malloc(sizeof *v); *v = (struct vka_vinmod){s->vin, umask, smask, mod}; s->vin = v;
    pthread_mutex_unlock(&g_mu);
    return mod;
}
// The base pixel module with the float outputs of umask / smask retyped for integer attachments (vka_spvpatch.c vka_spv_fout_retype): made once per pair of masks, as the vertex ones
// DM_VK_FLAT_FS (vka_draw.c): the pixel shader's flat stand-in (spv_flatfs.h): its every input read and summed into colour 0, nothing else; made once, kept in s->fout
// under the masks ~0 / ~0 (no retype pair is ever those). VK_NULL_HANDLE when the shader's inputs or outputs don't fit (the draw keeps its own module)
VkShaderModule vka_shader_flat_module(vka_shader *s) {
    pthread_mutex_lock(&g_mu);
    for (struct vka_vinmod *v = s->fout; v; v = v->next) if (v->u == ~0u && v->s == ~0u) { VkShaderModule m = v->mod; pthread_mutex_unlock(&g_mu); return m; }
    pthread_mutex_unlock(&g_mu);
    VkShaderModule mod = VK_NULL_HANDLE; char err[256] = ""; int why = 0;
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
    if (w) prep_words(s->e, s->key, &w, &nb);
    size_t cap = 4096; uint32_t *sc = w ? malloc(4 * (size_t)w[3] * 4) : NULL, *o = sc ? malloc(cap * 4) : NULL;
    size_t on = o ? spv_flatfs(w, nb / 4, sc, o, cap, &why) : 0;
    if (on) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
              if (mod_create(&ci, &mod)) mod = VK_NULL_HANDLE; }
    free(w); free(sc); free(o);
    { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("pixel shader %016llx: %s (DM_VK_FLAT_FS)", (unsigned long long)s->key, mod ? "a flat stand-in that reads all its inputs" : why ? "no flat stand-in: inputs or colour 0 of another form" : "no flat stand-in: no module"); }
    pthread_mutex_lock(&g_mu);
    for (struct vka_vinmod *x = s->fout; x; x = x->next) if (x->u == ~0u && x->s == ~0u) {
        VkShaderModule had = x->mod; pthread_mutex_unlock(&g_mu);
        if (mod && mod != had) vk.vkDestroyShaderModule(V.dev, mod, NULL);
        return had; }
    struct vka_vinmod *v = malloc(sizeof *v);
    if (v) { *v = (struct vka_vinmod){s->fout, ~0u, ~0u, mod}; s->fout = v; }
    pthread_mutex_unlock(&g_mu);
    return mod;
}
VkShaderModule vka_shader_fout_module(vka_shader *s, uint32_t umask, uint32_t smask) {
    pthread_mutex_lock(&g_mu);
    for (struct vka_vinmod *v = s->fout; v; v = v->next) if (v->u == umask && v->s == smask) { VkShaderModule m = v->mod; pthread_mutex_unlock(&g_mu); return m; }
    pthread_mutex_unlock(&g_mu);
    VkShaderModule mod = VK_NULL_HANDLE; char err[256] = ""; int own = 0;
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
    if (w) prep_words(s->e, s->key, &w, &nb);
    size_t on = 0; uint32_t *o = w ? vka_spv_fout_retype(w, nb / 4, umask, smask, &on, err, sizeof err) : NULL;
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
             VkResult r = mod_create(&ci, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } else own = 1; }
    free(w); free(o);
    if (!mod) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("pixel shader %016llx: outputs %#x (uint) / %#x (int) not retyped for their integer targets: %s; the base module, whose float outputs those targets do not take", (unsigned long long)s->key, umask, smask, err);
                mod = vka_shader_module(s, DMSH_VK_MOD_BASE); }
    else { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("pixel shader %016llx: float outputs %#x (uint) / %#x (int) retyped for their integer targets (their bits written as they are)", (unsigned long long)s->key, umask, smask); }
    pthread_mutex_lock(&g_mu);
    for (struct vka_vinmod *x = s->fout; x; x = x->next) if (x->u == umask && x->s == smask) {
        VkShaderModule had = x->mod; pthread_mutex_unlock(&g_mu);
        if (own && mod != had) vk.vkDestroyShaderModule(V.dev, mod, NULL);
        return had; }
    struct vka_vinmod *v = malloc(sizeof *v);
    if (v) { *v = (struct vka_vinmod){s->fout, umask, smask, mod}; s->fout = v; }
    pthread_mutex_unlock(&g_mu);
    return mod;
}
// A compute module with the float storage images at bindings of umask / smask retyped as uint / int images (vka_spvpatch.c vka_spv_img_retype), for integer textures bound
// there: made once per pair of masks from the module the pipeline would use (cs_variant, as vka_shader_cs_module). VK_NULL_HANDLE when it cannot be made (logged): the caller
// keeps the base pipeline, whose bound views read the bits as floats (vka_tex.c class_twin)
struct vka_imgmod { struct vka_imgmod *next; uint64_t u, s; VkShaderModule mod; };
VkShaderModule vka_shader_img_module(vka_shader *s, uint64_t umask, uint64_t smask) {
    pthread_mutex_lock(&g_mu);
    for (struct vka_imgmod *v = s->img; v; v = v->next) if (v->u == umask && v->s == smask) { VkShaderModule m = v->mod; pthread_mutex_unlock(&g_mu); return m; }
    pthread_mutex_unlock(&g_mu);
    VkShaderModule mod = VK_NULL_HANDLE; char err[256] = "";
    int var = cs_variant(s);
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, var);
    size_t nb = 0; uint32_t *w = m ? lib_words(s->lib, s->e, m, &nb, err, sizeof err) : NULL;
    if (w && s->resolved_binds) resolve_uniform_images(s, w, nb / 4, 1);
    if (w) prep_words(s->e, s->key, &w, &nb);
    size_t on = 0; uint32_t *o = w ? vka_spv_img_retype(w, nb / 4, 0, umask, smask, &on, err, sizeof err) : NULL;   // (compute: stage 0's binding range)
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
             VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } }
    free(w); free(o);
    { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) {
        if (mod) VLOG("compute shader %016llx: images and textures at bindings %#llx (uint) / %#llx (int) retyped for the integer textures bound there (their bits read and written as they are)",
                      (unsigned long long)s->key, (unsigned long long)umask, (unsigned long long)smask);
        else VRED("compute shader %016llx: images and textures at bindings %#llx (uint) / %#llx (int) not retyped for their integer textures: %s; the base module, which reads them as floats",
                  (unsigned long long)s->key, (unsigned long long)umask, (unsigned long long)smask, err); } }
    pthread_mutex_lock(&g_mu);
    for (struct vka_imgmod *x = s->img; x; x = x->next) if (x->u == umask && x->s == smask) {
        VkShaderModule had = x->mod; pthread_mutex_unlock(&g_mu);
        if (mod && mod != had) vk.vkDestroyShaderModule(V.dev, mod, NULL);
        return had; }
    struct vka_imgmod *v = malloc(sizeof *v);
    if (v) { *v = (struct vka_imgmod){s->img, umask, smask, mod}; s->img = v; }
    pthread_mutex_unlock(&g_mu);
    return mod;
}
// A graphics stage's module with its float textures and images at the bindings of tex_u / tex_s (of its binding range) retyped as uint / int (vka_spv_img_retype), for
// integer texture views bound there (an R16G16_UINT, R32_UINT or RGBA8_UINT view: the hardware hands the shader their integer bits, and a float view of the same size,
// class_twin, converts them). Made on top of what the pipeline would use: the library variant, the vertex input or pixel output retype, the folded specialization constants.
// Made once per key; VK_NULL_HANDLE when it cannot be made (logged once per shader): the caller keeps the module without it
// Vulkan takes the merged NVN2 tessellator modes from the evaluation module.
uint16_t vka_program_tess_decl(const prog_t *p, unsigned stage) {
    if (!p) return 0;
    // nvn_prog_ctl takes the shader's position in the program, not its NVN stage: a vertex + hull + domain + pixel program has no position 4 (after VorteX-AsterWake 295a0840)
    unsigned at = stage; vka_progsh ps;
    if (stage < VKA_NSTAGE && VKA_ENV("DM_VK_TESS_FIX", 1) && vka_prog_shaders(p, &ps) && ps.sh[stage] && ps.sh[stage]->e)
        for (unsigned i = 0; i < p->nstage && i < 6; i++) { uint8_t md[8]; if (prog_key(p, i, md) && vka_shlib_key(md) == ps.sh[stage]->e->key) { at = i; break; } }
    const uint8_t *ctl = nvn_prog_ctl(p, at);
    return ctl ? vka_tess_decl(ctl) : nvn_prog_replay_tess(p, stage);
}
static int tess_words(uint32_t **words, size_t *bytes, unsigned mode) {
    size_t count = *bytes / sizeof(uint32_t), end_modes = 0, point = 0;
    uint32_t *w = *words, entry = 0;
    if (!mode || !vka_tess_mode_valid(mode) || count < 5 || *bytes % sizeof *w) return 0;
    unsigned primitive = 0, spacing = 0, order = 0;
    for (size_t i = 5; i < count;) {
        unsigned n = w[i] >> 16, op = w[i] & 0xffff;
        if (!n || n > count - i) return 0;
        if (op == 15 && n >= 4 && w[i + 1] == 2) entry = w[i + 2];   // OpEntryPoint TessellationEvaluation
        if (op == 16 && n >= 3 && w[i + 1] == entry && entry) {
            unsigned execution_mode = w[i + 2];
            end_modes = i + n;
            if (execution_mode == 22 || execution_mode == 24 || execution_mode == 25) {
                if (n != 3 || primitive++) return 0;
                w[i + 2] = (const unsigned[]){22, 24, 25}[mode & VKA_TESS_PRIMITIVE];
            } else if (execution_mode >= 1 && execution_mode <= 3) {
                if (n != 3 || spacing++) return 0;
                w[i + 2] = mode & 4 ? 2 : mode & 16 ? 3 : 1;
            } else if (execution_mode == 4 || execution_mode == 5) {
                if (n != 3 || order++) return 0;
                w[i + 2] = mode & VKA_TESS_CW ? 4 : 5;
            } else if (execution_mode == 10) {
                if (n != 3 || point) return 0;
                point = i;
            }
        }
        i += n;
    }
    if (!primitive || !spacing || !order) return 0;
    if (point && !(mode & VKA_TESS_POINT)) {
        memmove(w + point, w + point + 3, (count - point - 3) * sizeof *w);
        *bytes -= 3 * sizeof *w;
    } else if (!point && (mode & VKA_TESS_POINT)) {
        w = realloc(w, *bytes + 3 * sizeof *w);
        if (!w) return 0;
        memmove(w + end_modes + 3, w + end_modes, (count - end_modes) * sizeof *w);
        w[end_modes] = 3u << 16 | 16;
        w[end_modes + 1] = entry;
        w[end_modes + 2] = 10;
        *words = w;
        *bytes += 3 * sizeof *w;
    }
    return 1;
}
struct vka_texmod { struct vka_texmod *next; vka_texmod_key k; VkShaderModule mod; };
int vka_shader_tex_range(const vka_shader *s) {
    int st = s->e->stage;
    return st == DMSH_VK_STAGE_TS ? DMSH_VK_STAGE_TCS : st == DMSH_VK_STAGE_MS || st == DMSH_VK_STAGE_CS ? DMSH_VK_STAGE_VS : st;
}
VkShaderModule vka_shader_tex_module(vka_shader *s, const vka_texmod_key *key) {
    vka_texmod_key k; memset(&k, 0, sizeof k); k.variant = key->variant; k.vin_u = key->vin_u; k.vin_s = key->vin_s; k.fout_u = key->fout_u; k.fout_s = key->fout_s;
    k.frz = key->frz; k.tex_u = key->tex_u; k.tex_s = key->tex_s; k.tess_mode = key->tess_mode; k.early_bounds = key->early_bounds;
    pthread_mutex_lock(&g_mu);
    for (struct vka_texmod *v = s->tex; v; v = v->next) if (!memcmp(&v->k, &k, sizeof k)) { VkShaderModule m = v->mod; pthread_mutex_unlock(&g_mu); return m; }
    pthread_mutex_unlock(&g_mu);
    VkShaderModule mod = VK_NULL_HANDLE; char err[256] = "";
    size_t nb = 0; uint32_t *w = variant_words(s, k.variant, &nb, err, sizeof err);   // (MOD_DUAL: the library's, or made from the base module)
    if (w) prep_words(s->e, s->key, &w, &nb);
    size_t on = 0; uint32_t *o;
    if (w && (k.vin_u | k.vin_s)) { o = vka_spv_vin_retype(w, nb / 4, k.vin_u, k.vin_s, &on, err, sizeof err); free(w); w = o; nb = on * 4; }
    if (w && (k.fout_u | k.fout_s)) { o = vka_spv_fout_retype(w, nb / 4, k.fout_u, k.fout_s, &on, err, sizeof err); free(w); w = o; nb = on * 4; }
    if (w && k.frz >= 0) { o = vka_spv_spec_freeze(w, nb / 4, DMSH_VK_SPEC_GL_DEPTH, (uint32_t)k.frz, &on); if (o) { free(w); w = o; nb = on * 4; } }
    if (w && k.early_bounds) {
        o = vka_spv_early_bounds(w, nb / 4, &on);
        if (o) { free(w); w = o; nb = on * 4; }
    }
    if (w && k.tess_mode && !tess_words(&w, &nb, k.tess_mode)) {
        free(w); w = NULL;
        snprintf(err, sizeof err, "invalid tessellation evaluation module or allocation failure");
    }
    if (w && (k.tex_u | k.tex_s)) {
        o = vka_spv_img_retype(w, nb / 4, (uint32_t)vka_shader_tex_range(s) * DMSH_VK_STAGE_BINDINGS, k.tex_u, k.tex_s, &on, err, sizeof err);
    } else {
        o = w; w = NULL; on = nb / 4;
    }
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
             VkResult r = vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } }
    free(w); free(o);
    if (k.tess_mode && !mod)
        VRED_ONCE("%016llx: tessellation evaluation module not made: %s", (unsigned long long)s->key, err);
    if (k.tex_u | k.tex_s) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32) {
        if (mod) VLOG("%s shader %016llx: textures at bindings %#llx (uint) / %#llx (int) of its range retyped for the integer texture views bound there (variant %d; their bits read as they are)",
                      stage_name(s->e->stage), (unsigned long long)s->key, (unsigned long long)k.tex_u, (unsigned long long)k.tex_s, k.variant);
        else VRED("%s shader %016llx: textures at bindings %#llx (uint) / %#llx (int) not retyped for their integer texture views: %s; read through float views of the same size, which convert them",
                  stage_name(s->e->stage), (unsigned long long)s->key, (unsigned long long)k.tex_u, (unsigned long long)k.tex_s, err); } }
    pthread_mutex_lock(&g_mu);
    for (struct vka_texmod *x = s->tex; x; x = x->next) if (!memcmp(&x->k, &k, sizeof k)) {
        VkShaderModule had = x->mod; pthread_mutex_unlock(&g_mu);
        if (mod && mod != had) vk.vkDestroyShaderModule(V.dev, mod, NULL);
        return had; }
    struct vka_texmod *v = malloc(sizeof *v);
    if (v) { v->next = s->tex; v->k = k; v->mod = mod; s->tex = v; }
    pthread_mutex_unlock(&g_mu);
    return mod;
}
int vka_shader_fout_retyped(vka_shader *s, uint32_t umask, uint32_t smask) {
    VkShaderModule m = vka_shader_fout_module(s, umask, smask);
    return m && m != vka_shader_module(s, DMSH_VK_MOD_BASE);
}
// An older library can leave a storage image array without handles even when its index is constant across the dispatch.
static void resolve_uniform_images(vka_shader *s, uint32_t *w, size_t nw, int only_lower) {
    unsigned n = s->e->bind_count, driver = UINT32_MAX;
    const dmsh_vk_bind *binds = vka_shlib_binds(s->lib, s->e);
    for (unsigned i = 0; i < n; i++) if (binds[i].kind == DMSH_VK_KIND_DRVCB && !binds[i].reg) driver = binds[i].binding;
    if (driver == UINT32_MAX) return;
    for (unsigned i = 0; i < n; i++) {
        const dmsh_vk_bind *im = &binds[i];
        int texel = im->desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
        if (im->kind != DMSH_VK_KIND_IMG || !(im->flags & DMSH_VK_BF_NOSLOT) || im->count < 2 ||
            (!texel && im->desc != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)) continue;
        if (only_lower && !(s->b[i].flags & VKA_IMAGE_UNIFORM_INDEX)) continue;
        for (unsigned j = 0; j < n; j++) {
            const dmsh_vk_bind *buf = &binds[j]; unsigned off;
            if (buf->kind != DMSH_VK_KIND_UBO_PTR || buf->reg < 0 || buf->reg >= DMSH_C0_CS_UBO_SLOTS || buf->count != 1 || (buf->flags & DMSH_VK_BF_RW)) continue;
            unsigned row = DMSH_C0_CS_UBO / DMSH_C0_ROW + (unsigned)buf->reg;
            if (!s->resolved_binds) {
                s->resolved_binds = malloc(n * sizeof *s->resolved_binds);
                if (!s->resolved_binds) return;
                memcpy(s->resolved_binds, s->b, n * sizeof *s->resolved_binds);
            }
            if (!vka_spv_uniform_image(w, nw, im->binding, driver, buf->binding, row, s->lib->h->ssbo_align, im->count, texel, &off)) continue;
            if (only_lower) break;
            dmsh_vk_bind *b = &s->resolved_binds[i];
            b->kind = DMSH_VK_KIND_IMG_UBO; b->reg = buf->reg; b->off = off;
            if (texel) b->count = 1;
            b->flags = (b->flags & ~DMSH_VK_BF_NOSLOT) | DMSH_VK_BF_RW | VKA_IMAGE_UNIFORM_INDEX;
            VLOG("shader %016llx binding %u: storage %s handle in uniform slot %d at byte %u", (unsigned long long)s->key, b->binding, texel ? "texel buffer" : "image", b->reg, off);
            break;
        }
    }
    if (!only_lower && s->resolved_binds) s->b = s->resolved_binds;
}
// A new shader of key from L (not in the table yet)
static vka_shader *make_new(const vka_shlib *L, uint64_t key) {
    const dmsh_vk_entry *e = vka_shlib_find(L, key);
    size_t vin_bytes = e && e->stage == DMSH_VK_STAGE_VS ? sizeof *e : 0;   // a vertex shader's own copy of its entry, its array inputs completed (spv_module_ vin)
    vka_shader *s = calloc(1, sizeof *s + vin_bytes); if (!s) return NULL;
    dmsh_vk_entry *vin = vin_bytes ? memcpy(s + 1, e, vin_bytes) : NULL;
    s->key = key; s->lib = L;
    const char *why = NULL; char err[256] = "";
    if (!e) why = "not in the shader library";
    else {
        s->e = vin ? vin : e; s->b = vka_shlib_binds(L, e); s->chash = vka_shlib_entry_hash(L, e);   // (the hash: the library's bytes)
        s->tb_mask = vka_tbuf_mask(e, s->b);
        why = refusal(L, e);
        const dmsh_vk_module *m = why ? NULL : vka_shlib_module(L, e, DMSH_VK_MOD_BASE);
        if (!why && !m) why = "no base module";
        vka_shader *compute = e->stage == DMSH_VK_STAGE_CS && !vka_shlib_module(L, e, DMSH_VK_MOD_SHUFFLE_LDS) ? s : NULL;
        // A compute pipeline uses one variant for the life of this device. Creating the base first
        // made the driver retain both large modules for every prewarmed shuffle kernel. Build the
        // selected variant directly, retaining the usual base fallback if the driver refuses it.
        if (m && e->stage == DMSH_VK_STAGE_CS && cs_variant(s) == DMSH_VK_MOD_SHUFFLE_LDS &&
            vka_shader_module(s, DMSH_VK_MOD_SHUFFLE_LDS)) m = NULL;
        memset(s->fcomp, 0xf, sizeof s->fcomp);
        s->fs_kill = 1; s->cdim = 1; memset(&s->vs_cov, 0, sizeof s->vs_cov);
        if (m && V.memu && (e->stage == DMSH_VK_STAGE_TS || e->stage == DMSH_VK_STAGE_MS)) {}   // drawn through compute: its converted modules are made at its first draw (vka_memu.c)
        else if (m) s->mods[DMSH_VK_MOD_BASE] = spv_module_(L, e, m, key, &why, err, sizeof err, e->stage == DMSH_VK_STAGE_FS && VKA_ENV("DM_VK_FOUT_COMPS", 1) ? s->fcomp : NULL, e->stage == DMSH_VK_STAGE_FS ? &s->fs_kill : NULL, e->stage == DMSH_VK_STAGE_VS ? &s->vs_cov : NULL, e->stage == DMSH_VK_STAGE_CS ? &s->cdim : NULL, e->stage == DMSH_VK_STAGE_FS ? &s->light_bind : NULL, vin, compute,
                V.qcom_old && e->stage == DMSH_VK_STAGE_FS && !e->fout_mask && !vka_depth_copy_module(L, e) ? &s->depth_color : NULL,
                V.qcom_old && e->stage == DMSH_VK_STAGE_FS ? &s->discards : NULL);
        if (!why && e->stage == DMSH_VK_STAGE_GS && VKA_ENV("DM_VK_GS_CLAIM", 1)) {   // memory writes: made once per primitive (vka_spv_gs_claim)
            char e2[256] = ""; s->gs_fx = gs_words(s, NULL, NULL, e2, sizeof e2);
            if (s->gs_fx < 0) VRED("geometry shader %016llx: memory writes not put under a claim (%s): drawn as it is, its writes repeated by the device's runs of each primitive", (unsigned long long)key, e2);
            else if (s->gs_fx) VLOG("geometry shader %016llx: %d memory writes, made by one run per primitive (a claim word per primitive at set 0 binding %d)", (unsigned long long)key, s->gs_fx, VKA_GS_CLAIM_BINDING);
        }
    }
    if (why) {
        s->bad = 1;
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 64) VRED("shader %016llx (%s): %s; its draws are skipped", (unsigned long long)key, e ? stage_name(e->stage) : "?", why);
    }
    return s;
}
// Before publication only the base or the selected compute variant can exist.
static void discard_initial_modules(vka_shader *s) {
    for (unsigned i = 0; i < sizeof s->mods / sizeof s->mods[0]; i++) if (s->mods[i]) {
        vk.vkDestroyShaderModule(V.dev, s->mods[i], NULL);
        s->mods[i] = VK_NULL_HANDLE;
    }
}
// s into the table under (key, tag, ch), unless another thread put one there meanwhile: then s is undone and that one returned. own: s's own library (a layer shader's), freed with s
static vka_shader *sh_settle(uint64_t key, const vka_shlib *tag, uint64_t ch, vka_shader *s, vka_shlib *own) {
    pthread_mutex_lock(&g_mu);
    shent *h = sh_find(key, tag, ch);
    if (h || !sh_put(key, tag, ch, s)) {
        vka_shader *existing = h ? h->sh : NULL;
        pthread_mutex_unlock(&g_mu);
        discard_initial_modules(s);
        if (s->depth_color) vk.vkDestroyShaderModule(V.dev, s->depth_color, NULL);
        free(s->resolved_binds);
        free(s);
        if (own) { vka_shlib_close(own); free(own); }
        if (!existing) VRED_ONCE("out of host memory while caching a shader");
        return existing && !existing->bad ? existing : NULL;
    }
    uint32_t c1_size = s->bad ? 0 : vka_shlib_c1_size(s->e);
    if (c1_size) {
        if (static_alloc(c1_size, V.ub_align, &s->c1)) {
            s->c1_len = c1_size;
            memcpy(s->c1.ptr, vka_shlib_c1(s->lib, s->e), s->c1_len);
        } else {
            s->bad = 1;
            if (s->depth_color) { vk.vkDestroyShaderModule(V.dev, s->depth_color, NULL); s->depth_color = VK_NULL_HANDLE; }
            discard_initial_modules(s);
        }
    }
    pthread_mutex_unlock(&g_mu);
    return s->bad ? NULL : s;
}
vka_shader *vka_shader_make(const vka_shlib *L, uint64_t key) {
    pthread_mutex_lock(&g_mu);
    shent *h = sh_find(key, L, 0);
    if (h) { vka_shader *s = h->sh; pthread_mutex_unlock(&g_mu); return s->bad ? NULL : s; }
    pthread_mutex_unlock(&g_mu);
    vka_shader *s = make_new(L, key);
    return s ? sh_settle(key, L, 0, s, NULL) : NULL;
}
// A shader of the run-time layer LY (held by the caller: vka_ly_get): found by key and entry hash, else made from a copy of its entry, so it never points into LY.
// NULL = LY lacks key, the copy failed (logged), or the shader is refused
static vka_shader *layer_make(const vka_shlib *LY, uint64_t key) {
    const dmsh_vk_entry *e = vka_shlib_find(LY, key);
    if (!e) return NULL;
    uint64_t ch = vka_shlib_entry_hash(LY, e);
    pthread_mutex_lock(&g_mu);
    shent *h = sh_find(key, &g_ly_tag, ch);
    if (h) { vka_shader *s = h->sh; pthread_mutex_unlock(&g_mu); return s->bad ? NULL : s; }
    pthread_mutex_unlock(&g_mu);
    char err[256]; vka_shlib *own = calloc(1, sizeof *own);
    if (!own || !vka_shlib_extract(own, LY, e, err, sizeof err)) {
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("shader %016llx of the shader layer not copied (%s): its draws are skipped", (unsigned long long)key, own ? err : "out of memory");
        free(own); return NULL;
    }
    vka_shader *s = make_new(own, key);
    if (!s) { vka_shlib_close(own); free(own); return NULL; }
    return sh_settle(key, &g_ly_tag, ch, s, own);
}

// A shader of the game's library by key, the library loaded if it is not yet (the prewarm threads, vka_pso.c); NULL = no library, not in it, or refused
int vka_shader_variant_key(uint64_t key) {
    int ok = lib_ready();
    if (!ok || vka_shlib_find(&g_lib, key) || mod_find(key) || sibling_find(key)) return 0;
    uint64_t base = key ^ VKA_INST_KEY_XOR;
    return vka_shlib_find(&g_lib, base) || mod_find(base) || sibling_find(base);
}
// Match vka_prog_shaders: when one stage needs repair, prefer the layer for the entire
// program. Its vertex outputs can be padded specifically for the repaired pixel shader.
// Keep one mapping for the lookup so a publication cannot split a pair across generations.
int vka_shader_prewarm(const uint64_t *keys, unsigned count, vka_shader **out) {
    if (!lib_ready() || count > 5) return 0;
    const dmsh_vk_entry *entries[5] = {0};
    for (unsigned i = 0; i < count; ++i) if (keys[i]) entries[i] = vka_shlib_find(&g_lib, keys[i]);
    unsigned required = vka_repair_mask(&g_lib, g_kept, entries, count);
    vka_lyh *lh = (required || g_lib_empty || g_kept) ? vka_ly_get(&g_ly) : NULL;
    const vka_shlib *layer = lh ? lh->obj : NULL;
    for (unsigned i = 0; i < count; ++i) {
        if ((required & (1u << i)) && (!layer || !vka_shlib_find(layer, keys[i]))) {
            vka_ly_put(&g_ly, lh);
            return -1;
        }
    }
    int result = 1;
    for (unsigned i = 0; i < count; ++i) {
        uint64_t key = keys[i];
        if (!key) continue;
        vka_shader *s = NULL;
        if (layer && vka_shlib_find(layer, key)) s = layer_make(layer, key);
        else if (entries[i]) s = vka_shader_make(&g_lib, key);
        else if (mod_find(key)) s = vka_shader_make(&g_mod_lib, key);
        else {
            const vka_shlib *sibling = sibling_find(key);
            if (sibling) s = vka_shader_make(sibling, key);
            else if (V.memu) s = vka_memu_by_key(key);
            if (!s && g_lib_empty) { result = -1; break; }
        }
        if (!s) { result = 0; break; }
        out[i] = s;
    }
    vka_ly_put(&g_ly, lh);
    return result;
}
vka_shader *vka_shader_by_key(uint64_t key) {
    vka_shader *s = NULL;
    return vka_shader_prewarm(&key, 1, &s) > 0 ? s : NULL;
}
int vka_shader_lib_stage(uint64_t key) {
    if (!lib_ready()) return -1;
    const dmsh_vk_entry *e = vka_shlib_find(&g_lib, key);
    if (!e) e = mod_find(key);
    if (!e) {
        const vka_shlib *lib = sibling_find(key);
        if (lib) e = vka_shlib_find(lib, key);
    }
    return e ? (int)e->stage : -1;
}
int vka_shader_lib_has(uint64_t key) { return vka_shader_lib_stage(key) >= 0; }
// key names no shader this run can make: a library is there and neither it nor its module and sibling libraries have key, and key is no compute or vertex form of a
// task / mesh shader drawn through compute. With no library (g_lib_empty) every shader comes from the run-time layer, which may still gain it: never absent then.
// The prewarm threads ask before vka_shader_by_key, so a record of an earlier game or shader library version is dropped with a line saying so, instead of make_new's
// [RED] "its draws are skipped", which is for a draw (Pokemon Pokopia's first start after its 3.0.0 update: four 2.0.1 keys of the list read as skipped draws)
int vka_shader_absent(uint64_t key) {
    if (!lib_ready() || g_lib_empty) return 0;
    if (vka_shlib_find(&g_lib, key) || mod_find(key) || sibling_find(key)) return 0;
    return !(V.memu && vka_shader_memu_key(key));
}
int vka_shader_memu_key(uint64_t key) {
    int ok = lib_ready();
    if (!ok || vka_shlib_find(&g_lib, key)) return 0;
    const uint64_t tag[3] = {VKA_MEMU_KEY_CS, VKA_MEMU_KEY_CS ^ VKA_MEMU_KEY_GL, VKA_MEMU_KEY_VS};
    for (int i = 0; i < 3; i++) {
        uint64_t base = key ^ tag[i];
        const dmsh_vk_entry *e = vka_shlib_find(&g_lib, base);
        if (!e) e = mod_find(base);
        if (!e) {
            const vka_shlib *lib = sibling_find(base);
            if (lib) e = vka_shlib_find(lib, base);
        }
        if (e && (e->stage == DMSH_VK_STAGE_TS || e->stage == DMSH_VK_STAGE_MS)) return 1;
    }
    return 0;
}
// The pipeline cache's stamp (vka_pso.c, vka_pckeep.h): key's entry in the game's library as a hash of its bytes (vka_shlib_entry_hash); with no library (the empty one),
// its entry in the run-time layer mapped now (lib_load maps an earlier run's before the cache opens). 0 = not there, or no library. A retained library's oversized stages also use the layer's hash
uint64_t vka_shader_content(uint64_t key) {
    int ok = lib_ready();
    const dmsh_vk_entry *e = ok ? vka_shlib_find(&g_lib, key) : NULL;
    if (!ok) return 0;
    if (e) {
        if (!repair_entry(e)) return vka_shlib_entry_hash(&g_lib, e);
    } else {
        if ((e = mod_find(key))) return vka_shlib_entry_hash(&g_mod_lib, e);
        const vka_shlib *sibling = sibling_find(key);
        if (sibling) return vka_shlib_entry_hash(sibling, vka_shlib_find(sibling, key));
        if (!g_lib_empty) return 0;
    }
    vka_lyh *LH = vka_ly_get(&g_ly); const vka_shlib *LY = LH ? LH->obj : NULL;
    e = LY ? vka_shlib_find(LY, key) : NULL;
    uint64_t h = e ? vka_shlib_entry_hash(LY, e) : 0;
    vka_ly_put(&g_ly, LH);
    return h;
}
// The shaders of the game's library this run made (refused ones and instanced variants left out), and the layer entries needed for absent libraries or repairs, with
// their entry hashes: malloc'd, *n of them (NULL, 0 = none). A key the layer rebuilt during the run may be listed twice, once per entry made
vka_pck_ent *vka_shader_made(size_t *n) {
    *n = 0;
    pthread_mutex_lock(&g_mu);
    vka_pck_ent *out = g_lib_state > 0 && g_shn ? malloc(g_shn * sizeof *out) : NULL;
    for (size_t i = 0; out && i < g_shcap; i++) {
        const shent *h = &g_sh[i];
        if (!h->sh || h->sh->bad || !h->sh->e || h->sh->e->key != h->key || !h->sh->chash) continue;
        if (h->lib == &g_ly_tag) {
            if (!g_lib_empty && !repair_entry(vka_shlib_find(&g_lib, h->key))) continue;
        } else if (h->lib != &g_lib || repair_entry(h->sh->e)) continue;
        out[(*n)++] = (vka_pck_ent){h->key, h->sh->chash};
    }
    pthread_mutex_unlock(&g_mu);
    return out;
}

// Every shader of a library through the device's compiler: each module made, each stage's set-0 layout made, each compute shader's pipeline built (graphics pipelines need
// a pair and state, so vertex and pixel shaders stop at the module and layout). DM_VK_SHLIB_CHECK=1 runs it when the game's library loads; the selftest runs it on DM_VK_SHLIB.
// Returns the number of failures; one log line per failure kind and a summary
int vka_shlib_check_all(const vka_shlib *L) {
    unsigned n = L->h->entry_count, made = 0, refused = 0, nolayout = 0, cs = 0, csfail = 0; uint64_t t0 = now_ns();
    for (unsigned i = 0; i < n; i++) {
        const dmsh_vk_entry *e = &L->ent[i];
        vka_shader *s = vka_shader_make(L, e->key);
        if (!s) { refused++; continue; }
        made++;
        if (s->mods[DMSH_VK_MOD_SHUFFLE_LDS] && !vka_shader_module(s, DMSH_VK_MOD_BASE)) nolayout++;
        for (int v = 1; v <= DMSH_VK_MOD_SHUFFLE_LDS; v++)   // the variants through the compiler too (counted as failures); not the shuffle module of a one-lane shader (cs_variant)
            if (vka_shlib_module(L, e, v) && !(v == DMSH_VK_MOD_SHUFFLE_LDS && e->stage == DMSH_VK_STAGE_CS && one_lane_pick_base(s)) && !vka_shader_module(s, v)) nolayout++;
        vka_shader *sh[VKA_NSTAGE] = {0}; int st = vka_nvn_stage(e->stage); if (st < 0) { nolayout++; continue; } sh[st] = s;
        vka_layout lay;
        if (!vka_layout_of(sh, st == 5, &lay)) { nolayout++; continue; }
        if (st == 5) { uint64_t t = now_ns(); cs++; if (!vka_cs_pipeline(s, &lay)) csfail++;
                       if (cs <= 3 || cs % 25 == 0) VLOG("shader library check: compute pipeline %u (%016llx) %.0f ms; %u / %u shaders", cs, (unsigned long long)e->key, (now_ns() - t) / 1e6, i + 1, n); }
        if ((i + 1) % 2000 == 0) VLOG("shader library check: %u / %u shaders, %.1f s", i + 1, n, (now_ns() - t0) / 1e9);
    }
    VLOG("shader library check: %u shaders, %u modules made, %u refused, %u without a layout, %u compute pipelines (%u failed), %.1f s",
         n, made, refused, nolayout, cs, csfail, (now_ns() - t0) / 1e9);
    vka_pso_save(1);
    return (int)(nolayout + csfail);
}

// ---------- Programs ----------
// By serial (a new serial at every nvnProgramSetShaders; mtl_prog_release drops it): the program's stage keys resolved to shaders, each at the NVN stage its entry names
typedef struct { uint64_t serial; vka_progsh ps; } prent;
static prent *g_pr; static size_t g_prcap, g_prn, g_prused;
static prent *pr_find(uint64_t s) {
    if (!g_prcap) return NULL;
    for (size_t i = hslot(s, g_prcap);; i = (i + 1) & (g_prcap - 1)) { if (!g_pr[i].serial) return NULL; if (g_pr[i].serial == s) return &g_pr[i]; }
}
static void pr_put(uint64_t s, const vka_progsh *ps) {
    prent *e = pr_find(s); if (e) { e->ps = *ps; return; }
    if (2 * (g_prused + 1) > g_prcap) {
        size_t nc = !g_prcap ? 1024 : 2 * (g_prn + 1) > g_prcap ? 2 * g_prcap : g_prcap;
        prent *n = calloc(nc, sizeof *n);
        if (!n) return;
        for (size_t i = 0; i < g_prcap; i++) if (g_pr[i].serial && g_pr[i].serial != ~0ull) { size_t j = hslot(g_pr[i].serial, nc); while (n[j].serial) j = (j + 1) & (nc - 1); n[j] = g_pr[i]; }
        free(g_pr); g_pr = n; g_prcap = nc; g_prused = g_prn;
    }
    size_t j = hslot(s, g_prcap); while (g_pr[j].serial && g_pr[j].serial != ~0ull) j = (j + 1) & (g_prcap - 1);
    if (!g_pr[j].serial) g_prused++;
    g_prn++;
    g_pr[j] = (prent){s, *ps};
}
void vka_prog_put(uint64_t serial, const vka_progsh *ps) { pthread_mutex_lock(&g_mu); pr_put(serial, ps); pthread_mutex_unlock(&g_mu); }
void mtl_prog_release(prog_t *p) {
    if (!p || !p->serial) return;
    pthread_mutex_lock(&g_mu); prent *e = pr_find(p->serial); if (e) { e->serial = ~0ull; g_prn--; } pthread_mutex_unlock(&g_mu);
}
void mtl_prog_prefetch(const prog_t *p) { (void)p; }   // modules are made at the program's first draw (vka_prog_shaders)

static int mem_read(uint64_t addr, void *out, size_t n) {
    if (vka_addr(addr, n, NULL, NULL, NULL)) { memcpy(out, (const void *)(uintptr_t)addr, n); return 1; }
    return !plat_mem_read(addr, out, n);
}

// A shader the library lacks, noted once per key: one `[shaders-missing] <key><TAB><stage>` log line (the game's log carries it, so a log attached to an issue carries the list)
// and a row of $DM_TEMP/missing_shaders.tsv (rows key<TAB>stage, as shader_seen.tsv; kept across runs, each key once). The stage is read from the shader as shader_split.py
// does (nvn2_stage, sph_stage; "?" when the code cannot be read): NVN2 control +0x56 says compute / task / mesh, else the code's SPH type; a Maxwell compute area has a header.
// Nothing leaves the phone: the file is the player's to attach (android/SHADERS.md "Shaders the library lacks")
static const char *miss_stage(const prog_t *p, unsigned i) {
    const uint8_t *c = nvn_prog_ctl(p, i);   // (the guest's section is valid only inside nvnProgramSetShaders: the host's copy of an NVN2 one)
    if (!c) return "?";
    static const char *by[8] = {NULL, NULL, NULL, NULL, NULL, "compute", "task", "mesh"}; uint8_t b = c[0x56];
    if (b < 8 && by[b]) return by[b];
    uint8_t w[4];
    if (!p->sd[i].data || !mem_read(p->sd[i].data, w, 4)) return "?";   // NVN2: the SPH's word 0 starts the code area
    uint32_t sw; memcpy(&sw, w, 4);
    unsigned ty = sw >> 10 & 0xf;
    if (ty == 0 && (sw & 0x1f) == 1) return "vertex";
    static const char *g[6] = {NULL, "vertex", "hull", "domain", "geometry", "pixel"};
    return ty < 6 && g[ty] ? g[ty] : "?";
}
#define PROG_CTL_LEN_HOST 0xd8   // (hle_nvn.c PROG_CTL_LEN)
#define MISS_CAP 16384   // keys noted per run (open addressing, power of two, twice the keys)
static uint64_t g_miss[2 * MISS_CAP]; static unsigned g_miss_n; static int g_miss_init; static char g_miss_path[1024];
static unsigned miss_slot(uint64_t k) { return (unsigned)((k * 0x9E3779B97F4A7C15ull) >> 40) & (2 * MISS_CAP - 1); }
static int miss_add(uint64_t k) {   // 1 = new
    unsigned i = miss_slot(k); while (g_miss[i]) { if (g_miss[i] == k) return 0; i = (i + 1) & (2 * MISS_CAP - 1); }
    if (g_miss_n >= MISS_CAP) return 0;
    g_miss[i] = k; g_miss_n++; return 1;
}
static int miss_note(const prog_t *p, unsigned i, uint64_t key) {   // 1 = a key not noted before
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    if (!key) return 0;   // (0 is the empty slot)
    int isnew;
    pthread_mutex_lock(&mu);
    if (!g_miss_init) {   // the file's rows from earlier runs count as noted (no second row), and are not logged again
        g_miss_init = 1; const char *t = getenv("DM_TEMP");
        if (t && *t) { snprintf(g_miss_path, sizeof g_miss_path, "%s/missing_shaders.tsv", t);
            FILE *f = fopen(g_miss_path, "r"); char ln[128];
            while (f && fgets(ln, sizeof ln, f)) { if (ln[0] == '#' || strlen(ln) < 16) continue; char *e; uint64_t k = strtoull(ln, &e, 16); if (e == ln + 16 && k) miss_add(k); }
            if (f) fclose(f); }
    }
    if ((isnew = miss_add(key))) {
        const char *st = miss_stage(p, i);
        LOG("[shaders-missing] %016llx\t%s", (unsigned long long)key, st);
        if (g_miss_path[0]) {
            int fresh = access(g_miss_path, F_OK); FILE *f = fopen(g_miss_path, "a");
            if (f) { if (fresh) fputs("# Shaders this game asked for that its shader library lacks (rows key<TAB>stage, as shader_seen.tsv). Attach this file to an issue: it is only ever sent by you.\n", f);
                     fprintf(f, "%016llx\t%s\n", (unsigned long long)key, st); fclose(f); }
        }
    }
    pthread_mutex_unlock(&mu);
    return isnew;
}

// ---- The run-time layer (android/SHADERS.md "Shaders the library lacks"): a second, small library of the shaders the game asked for and the prepared one lacks, made while
// the game runs by the app's packer (dm/gfx/tools/shader_layer.py) in $DM_TEMP/shader_layer/. Requests: for a program with a shader the library lacks, each stage's control section
// (nvn_prog_ctl) and code as req/<key>.ctl and .code (.ctl last: it says the pair is whole), and the program's (vertex, pixel) pairs as req/pairs.tsv. The layer is
// lib/v-<DMSH_VK_CHAIN>/dmsh_vk.lib, polled once a second (vka_layer_poll, from the present path). A new layer is a new mapping; the one it replaces is unmapped as soon as
// no lookup holds it (g_ly, vka_layerreq.h), which frees the disk space of the file the packer replaced: a shader made from a layer keeps a copy of its entry (layer_make,
// vka_shlib_extract) and is found again by key and entry hash, so a rebuilt layer whose entry is unchanged gives the same shader, modules and pipelines. DM_VK_LAYER=0:
// neither requests nor layer; the draws of a missing shader stay skipped. The prepared library is never changed. Programs that need a repair prefer the layer.
// DM_VK_LAYER_DROP=<n> (a test): the prepared library is taken to lack the keys whose value mod 1000 is below n, so the layer's whole path runs on a game that lacks nothing
static const dmsh_vk_entry *main_find(uint64_t key) {
    static int drop = -1; if (drop < 0) { const char *e = getenv("DM_VK_LAYER_DROP"); drop = e ? atoi(e) : 0; }
    const dmsh_vk_entry *en = vka_shlib_find(&g_lib, key);
    return en && drop > 0 && (int)(key % 1000) < drop ? NULL : en;
}
// DM_VK_LAYER_DIR=<folder> (restart): the layer's folder instead of $DM_TEMP/shader_layer (the launcher may keep it in the pack, past the game's temp files being cleared)
static const char *layer_root(void) {
    static char root[1024]; static int init;
    if (!init) { init = 1; vka_layer_root_of(root, sizeof root, getenv("DM_VK_LAYER_DIR"), getenv("DM_TEMP"), VKA_ENV("DM_VK_LAYER", 1) != 0); }
    return root[0] ? root : NULL;
}
unsigned vka_layer_gen(void) { return atomic_load(&g_layer_gen); }
int vka_layer_on(void) { return layer_root() != NULL; }   // the run-time layer can supply missing shaders (the skipped-work notice counts them only when it cannot: vka_draw.c SKIP_COUNT)
// The requests (vka_layerreq.h): each key once a run (g_req) and each (vertex, pixel) pair once (g_pairs), the stages' control sections and code copied here and written
// by the writer thread, so the program's first draw (the submit thread) does no file work. A key or pair is marked when its request is queued and unmarked when the writer
// could not write it (req_unwritten: the disk full, the folder removed by Storage while the game runs); a request the queue refuses (full: 256 requests or 64 MB waiting)
// leaves its keys and pairs unmarked. Either way the programs that lack a shader are resolved again (req_retry: at the next poll once the queue has room after a refusal;
// after a write failure 1 s later, the wait doubling up to 64 s while writes keep failing), so they ask again. g_req holds VKA_KEYSET_CAP keys: past that a key is not
// marked, and a stage whose request file is there already is not copied again (one stat)
static vka_keyset g_req, g_pairs; static pthread_mutex_t g_req_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_req_refused, g_req_failed; static time_t g_req_retry_at; static int g_req_wait = 1; static unsigned long long g_req_written;
static void req_unwritten(void *ctx, int pair, uint64_t a, uint64_t b, int err) {
    (void)ctx;
    pthread_mutex_lock(&g_req_mu); vka_keyset_del(pair ? &g_pairs : &g_req, pair ? vka_lreq_pair_id(a, b) : a); pthread_mutex_unlock(&g_req_mu);
    atomic_store(&g_req_failed, 1);
    static _Atomic unsigned n; unsigned k = atomic_fetch_add(&n, 1);
    if (k < 16) {
        if (pair) VRED("shader layer request pair %016llx %016llx not written: %s (asked again later)", (unsigned long long)a, (unsigned long long)b, strerror(err));
        else VRED("shader layer request %016llx not written: %s (asked again later)", (unsigned long long)a, strerror(err));
    } else if (k == 16) VRED("shader layer requests: more not written, not logged");
}
static vka_lrq g_lrq = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .idle = PTHREAD_COND_INITIALIZER, .max_n = 256, .max_bytes = 64u << 20, .unwritten = req_unwritten};
// A program that lacks a shader or takes one from the layer (LY: held by the caller, or NULL): each of its stages the layer lacks (not asked for this run yet), and its pairs
static void layer_request(const prog_t *p, const vka_shlib *LY) {
    const char *root = layer_root(); if (!root) return;
    vka_lreq *r = calloc(1, sizeof *r); if (!r) return;
    uint64_t kk[6] = {0}; const char *st[6] = {0};
    pthread_mutex_lock(&g_req_mu);
    for (unsigned i = 0; i < p->nstage && i < 6; i++) {
        const uint8_t *ctl = nvn_prog_ctl(p, i); uint8_t md[8]; uint32_t nctl = 0, ncode = 0;
        if (!ctl || !prog_key(p, i, md)) continue;
        kk[i] = vka_shlib_key(md); st[i] = miss_stage(p, i);
        if ((LY && vka_shlib_find(LY, kk[i])) || vka_keyset_has(&g_req, kk[i])) continue;
        if (g_req.n >= VKA_KEYSET_CAP) {   // (not marked any more: the request file says it was asked for)
            VRED_ONCE("shader layer: %u shaders asked for this run, more than the key set holds; a request on disk is not copied again (one stat a stage)", g_req.n);
            char f[1200]; snprintf(f, sizeof f, "%s/req/%016llx.ctl", root, (unsigned long long)kk[i]);
            if (!access(f, F_OK)) continue;
        }
        nvn_ctl_lens(ctl, &nctl, &ncode);
        if (!p->sd[i].data || !ncode || ncode >= (1u << 24)) continue;
        void *code = malloc(ncode); if (!code) continue;
        if (mem_read(p->sd[i].data, code, ncode)) vka_lreq_add(r, kk[i], ctl, PROG_CTL_LEN_HOST, code, ncode);
        free(code);
    }
    for (unsigned a = 0; a < 6; a++) for (unsigned b = 0; b < 6; b++)   // (pairs already recorded this run: not again)
        if (kk[a] && kk[b] && st[a] && st[b] && !strcmp(st[a], "vertex") && !strcmp(st[b], "pixel") && !vka_keyset_has(&g_pairs, vka_lreq_pair_id(kk[a], kk[b]))) vka_lreq_pair(r, kk[a], kk[b]);
    uint64_t ks[VKA_LREQ_STAGES], pv[VKA_LREQ_STAGES * VKA_LREQ_STAGES], pp[VKA_LREQ_STAGES * VKA_LREQ_STAGES]; unsigned nk = r->ns, np = r->np;
    for (unsigned i = 0; i < nk; i++) ks[i] = r->st[i].key;
    for (unsigned i = 0; i < np; i++) { pv[i] = r->pr[i].vs; pp[i] = r->pr[i].ps; }
    if ((nk || np) && vka_lrq_push(&g_lrq, root, r)) {   // (r is the writer's now)
        for (unsigned i = 0; i < nk; i++) vka_keyset_add(&g_req, ks[i]);
        for (unsigned i = 0; i < np; i++) vka_keyset_add(&g_pairs, vka_lreq_pair_id(pv[i], pp[i]));
        r = NULL;
    } else if (nk || np) {
        atomic_store(&g_req_refused, 1);
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("shader layer: the request queue is full; the program's %u shaders and %u pairs are asked for again once it has room", nk, np);
    }
    pthread_mutex_unlock(&g_req_mu);
    vka_lreq_free(r);
}
// A layer replacement or a failed shader or pair request can affect an already-resolved program. g_mu held.
static void layer_stale(void) {
    for (size_t i = 0; i < g_prcap; i++) {
        prent *e = &g_pr[i];
        if (!e->serial || e->serial == ~0ull) continue;
        if ((e->ps.bad & VKA_BAD_MISSING) || e->ps.uses_layer) { e->serial = ~0ull; g_prn--; }
    }
    atomic_fetch_add(&g_layer_gen, 1);
}
// A layer file that changed, mapped as a new layer; the programs whose draws were skipped for a missing shader are resolved again. g_mu held (or lib_load's first call).
// A layer built for other translator answers than the main library's (its subgroup size: sg_plan ran for the main one's), or for storage buffers this device cannot bind, is refused
static void layer_map(const char *root) {
    if (!root || g_lib_state <= 0) return;
    char path[1200]; struct stat sb;
    snprintf(path, sizeof path, "%s/lib/" DMSH_VK_DIR_PREFIX "%s/" DMSH_VK_LIB_FILE, root, DMSH_VK_CHAIN);
    if (stat(path, &sb) || (sb.st_dev == g_layer_stat.st_dev && sb.st_ino == g_layer_stat.st_ino &&
        sb.st_mtim.tv_sec == g_layer_stat.st_mtim.tv_sec && sb.st_mtim.tv_nsec == g_layer_stat.st_mtim.tv_nsec && sb.st_size == g_layer_stat.st_size)) return;
    vka_shlib *n = calloc(1, sizeof *n); char err[256];
    if (n && vka_shlib_open(n, path, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, err, sizeof err)) {
        unsigned lsg = n->h->subgroup_size ? n->h->subgroup_size : 32, msg = g_lib.h->subgroup_size ? g_lib.h->subgroup_size : 32, lsa = n->h->ssbo_align;
        if (lsg != msg || (lsa && (lsa % V.sb_align))) {
            VRED("shader layer %s not used: built for %u-lane subgroups and storage buffers at %u, the shader library for %u-lane subgroups, the device's storage buffers at %llu",
                 path, lsg, lsa ? lsa : 1, msg, (unsigned long long)V.sb_align);
            vka_shlib_close(n); free(n); return;
        }
        unsigned cnt = n->h->entry_count;
        if (!vka_ly_set(&g_ly, n)) { VRED("shader layer %s not used: out of memory", path); vka_shlib_close(n); free(n); return; }
        g_layer_stat = sb;
        g_layer_n = cnt;
        layer_stale();
        pthread_mutex_lock(&g_ly.mu); unsigned live = g_ly.live; unsigned long long dropped = g_ly.dropped; pthread_mutex_unlock(&g_ly.mu);
        VLOG("shader layer %s: %u shaders (layer-dependent programs resolve again; %u layer mapping%s, %llu replaced ones unmapped)", path, g_layer_n,
             live, live == 1 ? "" : "s", dropped);
    } else { VRED("shader layer %s not used: %s", path, n ? err : "out of memory"); free(n); }
}
// Requests the queue refused or the writer could not write are asked for again (see g_req). g_mu held
static void req_retry(time_t now) {
    unsigned long long w = vka_lrq_written(&g_lrq);
    if (w != g_req_written) { g_req_written = w; g_req_wait = 1; }   // (writes go through again: no more waiting)
    int want = 0;
    if (atomic_load(&g_req_refused) && vka_lrq_room(&g_lrq)) { atomic_store(&g_req_refused, 0); want = 1; }
    if (atomic_load(&g_req_failed)) {
        if (!g_req_retry_at) g_req_retry_at = now + g_req_wait;
        else if (now >= g_req_retry_at) { atomic_store(&g_req_failed, 0); g_req_retry_at = 0; want = 1; if (g_req_wait < 64) g_req_wait *= 2; }
    }
    if (want) layer_stale();
}
// Once a second (the present path)
void vka_layer_poll(void) {
    const char *root = layer_root(); if (!root) return;
    time_t now = time(NULL); if (now == g_layer_polled) return;
    pthread_mutex_lock(&g_mu);
    g_layer_polled = now;
    layer_map(root);
    if (g_lib_state > 0) req_retry(now);
    pthread_mutex_unlock(&g_mu);
}

// A missing compute shader skips its dispatches, whose results later work may read (a wrong picture until the layer has it, never a wait: vka_dispatch returns at once).
// A line for each of the first 32 keys a run, then one at every 1,000th
static void miss_compute(const prog_t *p, unsigned i, uint64_t key) {
    static vka_keyset seen; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static unsigned nkeys;
    pthread_mutex_lock(&mu); int fresh = vka_keyset_add(&seen, key) == 1; pthread_mutex_unlock(&mu);
    if (!fresh || strcmp(miss_stage(p, i), "compute")) return;
    pthread_mutex_lock(&mu); unsigned k = ++nkeys; pthread_mutex_unlock(&mu);
    if (k > 32) { if (k % 1000 == 0) VRED("compute shaders missing: %u this run (their dispatches skipped; the first 32 logged by key)", k); return; }
    if (layer_root()) VRED("compute shader %016llx missing: its dispatch is skipped until the shader layer has it%s", (unsigned long long)key, k == 32 ? " (the last one logged by key)" : "");
    else VRED("compute shader %016llx missing: its dispatch is skipped (no shader layer: DM_VK_LAYER=0, or neither DM_VK_LAYER_DIR nor DM_TEMP)%s", (unsigned long long)key, k == 32 ? " (the last one logged by key)" : "");
}
int vka_prog_shaders(const prog_t *p, vka_progsh *out) {
    memset(out, 0, sizeof *out);
    if (!p || !p->serial) return 0;
    pthread_mutex_lock(&g_mu); prent *e = pr_find(p->serial); if (e) *out = e->ps; pthread_mutex_unlock(&g_mu);
    if (e) return 1;
    int ok = lib_ready();
    if (!ok) return 0;
    // A program with a shader the prepared library lacks takes its other stages from the layer too, where the layer has them: the layer built the program's vertex shader padded for
    // the program's pixel shader (the requests carry the pairs), which the prepared library's own vertex shader is not. The layer is held (g_ly) while it is looked up in
    // A kept library (g_kept): every program takes the layer's entry of a stage when the layer has one, and asks for the stages it lacks, so the launcher's verify step translates the
    // shaders played, in the background, and compares them with the kept entries; a differing one is then the layer's. Once for a program (cached below), not per draw
    unsigned generation = atomic_load(&g_layer_gen);
    vka_lyh *LH = vka_ly_get(&g_ly); const vka_shlib *LY = LH ? LH->obj : NULL; int ly = g_kept && (LY || layer_root()) ? 1 : 0, missing = 0;
    // An older library can be ABI-compatible but contain descriptor arrays
    // the walker cannot bind. Request the whole program so the current layer
    // can lower those arrays to pool reads and match vertex and pixel stages.
    for (unsigned i = 0; !ly && i < p->nstage && i < 6; i++) {
        uint8_t md[8]; if (!prog_key(p, i, md)) continue;
        uint64_t k = vka_shlib_key(md);
        const dmsh_vk_entry *en = main_find(k);
        if (!en) ly = !mod_find(k);
        else if (repair_entry(en) && layer_root()) ly = 1;
    }
    for (unsigned i = 0; i < p->nstage && i < 6; i++) {   // (a program has at most 6 shaders: hle_nvn.c nvnProgramSetShaders)
        uint8_t md[8];
        if (!prog_key(p, i, md)) continue;
        uint64_t key = vka_shlib_key(md);
        const dmsh_vk_entry *en = ly && LY ? vka_shlib_find(LY, key) : NULL; const vka_shlib *L = LY;
        if (!en) {
            en = main_find(key); L = &g_lib;
            // Do not compile a module we already know cannot be bound while its replacement is pending.
            if (ly && repair_entry(en)) { out->bad |= VKA_BAD_MISSING; missing = 1; continue; }
        }
        if (!en) { en = mod_find(key); L = &g_mod_lib; }
        if (!en) {
            const vka_shlib *sibling = sibling_find(key);
            if (sibling) { en = vka_shlib_find(sibling, key); L = sibling; }
        }
        if (!en) {
            out->bad |= VKA_BAD_MISSING; missing = 1;
            miss_note(p, i, key);
            miss_compute(p, i, key);
            static _Atomic int n;
            if (atomic_fetch_add(&n, 1) < 32)
                VRED("shader %016llx (program stage %u) is not in the shader library", (unsigned long long)key, i);
            static const char *shd; static int shd_init;
            if (!shd_init) { shd = getenv("DM_NVN_SHDUMP"); shd_init = 1; if (shd && *shd) mkdir(shd, 0777); }
            if (shd && p->sd[i].control) {
                char path[1024]; FILE *f; uint32_t ncode = 0, nctl = 0;
                nvn_ctl_lens(p->sd[i].control, &nctl, &ncode);
                if (nctl == 0x48) nctl = 0xd8;
                snprintf(path, sizeof path, "%s/%016llx.ctl", shd, (unsigned long long)key);
                if ((f = fopen(path, "wb"))) { fwrite(p->sd[i].control, 1, nctl, f); fclose(f); }
                snprintf(path, sizeof path, "%s/%016llx.code", shd, (unsigned long long)key);
                if (p->sd[i].data && ncode && ncode < (1u << 24)) {
                    void *code = malloc(ncode);
                    if (code && mem_read(p->sd[i].data, code, ncode)) {
                        if ((f = fopen(path, "wb"))) { fwrite(code, 1, ncode, f); fclose(f); }
                    }
                    free(code);
                }
            }
            continue;
        }
        int st = vka_nvn_stage(en->stage);
        if (st < 0) { out->bad |= VKA_BAD_MISSING; continue; }   // (vka_shlib_open refuses a stage past DMSH_VK_STAGE_MS)
        if (out->sh[st]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("program serial %llu has two %s shaders (%016llx, %016llx): the second is used", (unsigned long long)p->serial, stage_name(en->stage), (unsigned long long)out->sh[st]->key, (unsigned long long)key); }
        out->sh[st] = L == LY ? layer_make(LY, key) : vka_shader_make(L, key);
        if (!out->sh[st]) out->bad |= 1u << st;
    }
    // Once for the program, when it lacks a shader or takes one from the layer: the stages the layer lacks and its pairs (a vertex shader of the layer is padded for the
    // pixel shaders it is paired with, so a new pairing of shaders asked for before is recorded too)
    out->uses_layer = ly;
    if (missing || ly) layer_request(p, LY);
    vka_ly_put(&g_ly, LH);
    pthread_mutex_lock(&g_mu);
    if (generation == atomic_load(&g_layer_gen)) pr_put(p->serial, out);
    pthread_mutex_unlock(&g_mu);
    return 1;
}
// The shader of NVN stage st of p even when it is refused (NULL: none, or not made yet): DM_VK_TURF_VS (vka_turf.h) makes its vertex shader from the refused turf mesh
// shader's entry and bindings. shortcut: hash lookups per call (turf mesh draws only); cache by program serial if it shows in a profile
vka_shader *vka_prog_refused(const prog_t *p, int st) {
    if (!p || !p->serial) return NULL;
    for (unsigned i = 0; i < p->nstage && i < 6; i++) {
        uint8_t md[8]; if (!prog_key(p, i, md)) continue;
        uint64_t key = vka_shlib_key(md); vka_shader *s = NULL;
        pthread_mutex_lock(&g_mu);
        if (g_shcap) for (size_t j = hslot(key, g_shcap); g_sh[j].sh; j = (j + 1) & (g_shcap - 1))
            if (g_sh[j].key == key && g_sh[j].sh->e && vka_nvn_stage(g_sh[j].sh->e->stage) == st) { s = g_sh[j].sh; break; }
        pthread_mutex_unlock(&g_mu);
        if (s) return s;
    }
    return NULL;
}
// Lock-leaf query (only g_pr cache under g_mu; g_mu never takes g_sub_mu or vka_mem locks):
// returns 1 if all active stages of p are cached and known, filling rw_mask[0..7] with RW/atomic SSBO slots.
int vka_prog_rw_ssbo_mask(const prog_t *p, uint16_t rw_mask[8]) {
    memset(rw_mask, 0, 8 * sizeof rw_mask[0]);
    if (!p || !p->serial) return 0;
    vka_progsh ps = {0};
    pthread_mutex_lock(&g_mu);
    const prent *e = pr_find(p->serial);
    if (e) ps = e->ps;
    pthread_mutex_unlock(&g_mu);
    if (!e || (ps.bad & VKA_BAD_MISSING)) return 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        const vka_shader *s = ps.sh[st];
        if (!s) continue;
        if (s->bad || !s->e || !s->b) return 0;
        for (unsigned j = 0; j < s->e->bind_count; j++) {
            const dmsh_vk_bind *b = &s->b[j];
            if (b->kind != DMSH_VK_KIND_SBUF || !(b->flags & (DMSH_VK_BF_RW | DMSH_VK_BF_ATOMIC))) continue;
            unsigned cnt = b->count ? b->count : 1;
            if ((b->flags & DMSH_VK_BF_NOSLOT) || b->reg < 0 || (unsigned)b->reg + cnt > 16) return 0;
            for (unsigned c = 0; c < cnt; c++)
                rw_mask[st] |= (uint16_t)(1u << ((unsigned)b->reg + c));
        }
    }
    return 1;
}
// The NVN stages a program has shaders for, without making a module (vka_draw.c's program bind asks at every bind): from the program's resolved shaders when it has been
// drawn with, else from the prepared library's entries. A stage whose shader the library lacks sets VKA_STAGE_UNKNOWN (its stage is not known here); a mask with it is not
// kept, so the program is asked again once the layer may have the shader. Kept per thread by serial (a new serial at every nvnProgramSetShaders)
// The library key of a program's i-th shader (0: none), without making a module (vka_draw.c's mesh-skip counter)
uint64_t vka_prog_key_at(const prog_t *p, unsigned i) { uint8_t md[8]; return p && i < p->nstage && i < 6 && prog_key(p, i, md) ? vka_shlib_key(md) : 0; }
unsigned vka_prog_stage_mask(const prog_t *p) {
    if (!p || !p->serial) return p ? VKA_STAGE_UNKNOWN : 0;
    static __thread struct { uint64_t serial; unsigned mask; } cache[256];
    unsigned h = (unsigned)(p->serial * 0x9E3779B97F4A7C15ull >> 56);
    if (cache[h].serial == p->serial) return cache[h].mask;
    unsigned m = 0;
    pthread_mutex_lock(&g_mu); prent *e = pr_find(p->serial); vka_progsh ps; if (e) ps = e->ps; pthread_mutex_unlock(&g_mu);
    if (e && !(ps.bad & VKA_BAD_MISSING)) {
        for (int st = 0; st < VKA_NSTAGE; st++) if (ps.sh[st] || (ps.bad >> st & 1)) m |= 1u << st;   // (a refused shader still names its stage)
    } else if (lib_ready()) {
        for (unsigned i = 0; i < p->nstage && i < 6; i++) {
            uint8_t md[8]; const dmsh_vk_entry *en = NULL;
            if (prog_key(p, i, md)) {
                uint64_t key = vka_shlib_key(md);
                en = main_find(key);
                if (!en) en = mod_find(key);
            }
            int st = en ? vka_nvn_stage(en->stage) : -1;
            m |= st >= 0 ? 1u << st : VKA_STAGE_UNKNOWN;
        }
    } else m = VKA_STAGE_UNKNOWN;
    if (!(m & VKA_STAGE_UNKNOWN)) { cache[h].serial = p->serial; cache[h].mask = m; }
    return m;
}
// A task / mesh shader's base words for its compute form (vka_memu.c): the library's module, with the one-invocation subgroup rewrite where the device's compute stage
// needs it (sg_plan's compute row, not the mesh stage's). malloc'd
uint32_t *vka_shader_memu_words(vka_shader *s, size_t *nb, char *err, size_t errn) {
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    uint32_t *w = m ? lib_words(s->lib, s->e, m, nb, err, errn) : NULL;
    if (!m) snprintf(err, errn, "no base module");
    if (w && (s->e->flags & DMSH_VK_F_SUBGROUP)) single_lane(s->key, DMSH_VK_STAGE_CS, &w, nb);
    return w;
}
#endif
