// SPDX-License-Identifier: MIT
// DM_VK_TURF_VS=1 (live, default 0; Ocarina of Time Switch 2 only): the game's own lawn (turf) drawn on a device without VK_EXT_mesh_shader. The game's turf compute
// (foliage_mesh_turf 60dd0e6e) writes one 48-byte record per blade after a 16-byte header (count at +12); its colour-pass mesh shader 4c7d6be5 turns 32 records a
// workgroup into 4-5 corners each, then packs them across the lanes (its subgroup ops are only that prefix sum, bcdec/SPIEL-GRAS-AUFBAU-2026-12-08.md section 8).
// Here the mesh stage becomes a vertex shader (glsl/vka_turf.vert): instance = record, vertex = a corner of a fixed triangle list per blade, the same outputs at the
// same locations; the pixel shader, targets and every pipeline state stay the game's. The vertex shader keeps the mesh shader's bindings (derived from its entry with
// the vertex stage), and its resources are walked with the mesh stage's state (vka_turf_wst). Blades culled or past the header's count collapse outside the clip volume.
// The game's density (DM_OOT_TURF_DENSITY, oot_turf.c, read at load) sets how many records there are. Log: "turf vs:" every 300 frames, a count per step.
// The mesh shader is refused on a device without mesh shading (vka_shader.c refusal): its entry is taken from the refused shader (vka_prog_refused), and the lower
// vegetation detail cut (DM_VK_VEGETATION=0, game.tsv mesh_vegetation_cut) does not drop these draws.
#ifndef VKA_TURF_H
#define VKA_TURF_H
#define VKA_TURF_MESH UINT64_C(0x4c7d6be5a7717c8d)
// DM_VK_RASEN_VS=1 (live, default 0; Ocarina of Time Switch 2 only): the real lawn. 4c7d6be5 above reads the leaf list (limit 20480, written by foliage_mesh_leaf
// STEP 1 e855420a / 58f47abf); the lawn's colour-pass mesh shader is edeefae4 (Foliage.Product.110 BNSH@0x216000 var0), which reads foliage_mesh_turf 60dd0e6e's list
// (c0[121], count at +12, record i at +16 + 48 i, limit 138240, 16 blades a workgroup, 2 lanes a blade: bcdec/GRAS-DIAGNOSE-2026-12-09.md). Its vertex shader
// (glsl/vka_rasen.vert, made by glsl/mk_rasen.py from the mesh shader's own GLSL) runs one lane per corner: 6 vertices, 4 triangles a blade, the same 12-corner
// triangle list as the turf one. DM_VK_RASEN_MAX (live, default VKA_RASEN_MAX_DEF, at most 138240) caps the blades drawn (instances): the GPU cost is per instance.
// 60dd0e6e sorts the blades into two lists by distance (c3[21].z): its storage slot 2 (32 a workgroup) is drawn by 3fa631a8 (BNSH@0x238000 var0, one lane and one
// triangle a blade, glsl/vka_rasen_a.vert), its slot 3 (16 a workgroup) by edeefae4: both taken over with DM_VK_RASEN_VS=1. Each hands blades off to a small list of
// 128 (its storage cp_s1, c0[122]); here that list answers "full", so every blade is drawn where it is. Not yet: the depth / shadow variants a934ed1a / a667b8bb.
#define VKA_RASEN_MESH UINT64_C(0xedeefae4c37b0257)
#define VKA_RASEN_A_MESH UINT64_C(0x3fa631a86435d3e8)
#define VKA_RASEN_LIMIT 138240u
// DM_VK_RASEN_MAX's default: 60dd0e6e's far list (3fa631a8) held 12,000-40,400 blades in the field (sammel6 turf diag), 16384 cut whole tiles off it (patchy, sparse grass)
#define VKA_RASEN_MAX_DEF 49152
#include "vka_rasen_spv.h"
// DM_VK_UG_VS=1 (live, default 0; Ocarina of Time Switch 2 only): undergrowth leaf colour-pass mesh shader fed302d791a4ba43 as a vertex shader
// (glsl/vka_ug_leaf.vert, made by glsl/mk_rasen.py ... leaf). Reads B51 c0[51]/cp_s0 (count at +12, 64-byte records at +1519712, cap 225280);
// 4 vertices and 2 triangles (0,1,2) (0,2,3) per leaf. DM_VK_UG_MAX (live, default 16384, at most 225280) caps instances per draw.
#define VKA_UG_LEAF_MESH UINT64_C(0xfed302d791a4ba43)
#define VKA_UG_LEAF_LIMIT 225280u
// Also leaf_near ecead5cd0569091f (glsl/vka_ug_leafnear.vert: B51 list @614496, count at +76, 1024 entries, the same records and corners as leaf) and stalk
// 604134a5262ff670 (glsl/vka_ug_stalk.vert: B52, count at +12, cap at +48, 48-byte records at +327744 one a lane, no list; 4 vertices, triangles (0,1,2) (2,1,3))
#define VKA_UG_NEAR_MESH UINT64_C(0xecead5cd0569091f)
#define VKA_UG_NEAR_LIMIT 1024u
#define VKA_UG_STALK_MESH UINT64_C(0x604134a5262ff670)
#define VKA_UG_STALK_LIMIT 40960u
#define VKA_UG_MESH(k) ((k) == VKA_UG_LEAF_MESH || (k) == VKA_UG_NEAR_MESH || (k) == VKA_UG_STALK_MESH)
#include "vka_ug_spv.h"
// DM_VK_MODELL_VS=1 (live, default 0 until checked on the device; Ocarina of Time Switch 2 only): the Model.Product.110 mesh shaders (the ground, walls, rocks: skipped
// mesh draws left holes where the sky shows) drawn as vertex shaders, without their task a5288d0a (its depth-grid culling loop hung the GPU, 03.12.). The 26 seen on
// the Pixel (vka_modell_tab, glsl/mk_modell.py, bcdec/MODELL-MESH-VS-2026-12-10.md): instance = meshlet slot (task workgroup x 32 + lane), the draw's level of detail
// chosen as the task does, no culling; vertex = corner of one of a meshlet's 126 triangles (378 corners), each running the mesh body twice (triangle lane, vertex lane).
// Direct draws only (an indirect one stays skipped, counted). Log: "model mesh as VS:" with the turf line
#include "vka_modell_spv.h"
#define VKA_MODELL_VPB 378u   // corners a meshlet: 126 triangles
// DM_VK_MODELL_CULL=1 (live, default 0; with DM_VK_MODELL_VS=1): each meshlet slot first runs the task a5288d0a's own meshlet tests (normal cone, bounding sphere against the
// frustum, its coarse depth grid at most 16 cells: glsl/mk_modell.py CULL, bcdec/MODELL-MESH-VS-2026-12-10.md "Culling"); a culled meshlet's corners leave the clip volume
// before the mesh body runs. Told to the shader by bit 30 of firstInstance. The shader reads the task stage's c3 at binding VKA_MODELL_T3 (vka_bind.h VKA_REG_TASK_C3).
// Log: "model mesh as VS:" adds "cull: meshlets checked / visible" of one frame, redone on the CPU (the GPU's answer is not read back)
#define VKA_MODELL_CULL_BIT 0x40000000u
#define VKA_MODELL_T3 63u   // the vertex stage's last binding (DMSH_VK_STAGE_BINDINGS 64): no Model mesh shader binds past 9
#define VKA_MODELL_N ((int)(sizeof vka_modell_tab / sizeof *vka_modell_tab))
// The storage slot of each Model mesh shader's meshlet header (vka_modell_tab's order): its c0 word 119 + slot (DMSH_C0_SSBO_MS 0x770 + 0x10 slot), the "int h" of
// glsl/modell/<key>.vert. Not always slot 0: modell_diag read slot 0 until 14.12., so 1c0981be & co. looked stale and DM_VK_MODELL_TASKBIND was built on that
static const uint8_t vka_modell_hslot[] = {2,2,1,1,1,1,2,1,2,0,1,2,1,1,2,0,1,2,1,2,1,1,0,2,2,1,2,0,1,1};
_Static_assert(sizeof vka_modell_hslot == sizeof vka_modell_tab / sizeof *vka_modell_tab, "vka_modell_hslot: one a table entry");
static int vka_modell_on(void) { return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_VK_MODELL_VS", 0) == 1; }
static int vka_modell_idx(uint64_t key) {   // index in vka_modell_tab, -1: not a Model mesh shader made here
    int lo = 0, hi = VKA_MODELL_N - 1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (vka_modell_tab[m].key == key) return m; if (vka_modell_tab[m].key < key) lo = m + 1; else hi = m - 1; }
    return -1;
}
#define VKA_TURF_KEY_XOR UINT64_C(0x5455524656533031)   // "TURFVS01": the derived shader's key (no library key)
#define VKA_TURF_MAX 20480u   // the mesh shader's own record limit
#ifndef VKA_TURF_VPB
#define VKA_TURF_VPB 12u      // corners a blade (vka_turf.vert: 4 triangles, a triangle list)
#endif
static int g_turf_on;
static uint32_t g_turf_vpb = VKA_TURF_VPB;   // corners a blade of the draw being made (3fa631a8: 3)   // the draw being made is a turf draw through the vertex shader (walk_all / bind_sets read the mesh stage's state for stage 0)
// DM_VK_MODELL_TASKBIND=1 (live, default 0 since 14.12.; MODELL_VS only): a Model draw whose mesh-stage storage slot 0 is not its task stage's reads the task stage's state.
// WRONG premise: 1c0981be / 65d281ec keep their header at mesh slot 2 (c0[121], vka_modell_hslot), slot 0 is another buffer. With the task's state the vertex shader got
// the task's c0 (its storage table at 0x670, so c0[119..121] read 0), the task's storage slots 1-2, c5 / c6 and textures: garbage header and vertices, the red, holed
// horizon of 13.12. (28-49 of 48-70 Model draws a frame took this path, p7-1213 log). Counted as "task bindings" in the "model mesh as VS:" line
static int g_turf_src = 7;
static inline int vka_turf_wst(int st) { return st == 0 && g_turf_on ? g_turf_src : st; }
static int vka_turf_on(void) { return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_VK_TURF_VS", 0) == 1; }
static int vka_rasen_on(void) { return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_VK_RASEN_VS", 0) == 1; }
static int vka_ug_on(void) { return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_VK_UG_VS", 0) == 1; }
static int vka_mesh_vs_on(void) { return vka_turf_on() || vka_rasen_on() || vka_ug_on() || vka_modell_on(); }   // a mesh shader of these may be taken over: mesh draws are not skipped up front
// The mesh shader m is one this run draws as a vertex shader
static int vka_turf_take(const vka_shader *m) { return m && ((m->key == VKA_TURF_MESH && vka_turf_on()) || ((m->key == VKA_RASEN_MESH || m->key == VKA_RASEN_A_MESH) && vka_rasen_on())
                                                    || (VKA_UG_MESH(m->key) && vka_ug_on()) || (vka_modell_on() && vka_modell_idx(m->key) >= 0)); }

// The vertex shader standing in for mesh shader m (NULL: not the turf mesh shader, or not made: logged once)
static vka_shader *vka_turf_vs(const vka_shader *m) {
    static vka_shader *vss[6 + VKA_MODELL_N]; static int fails[6 + VKA_MODELL_N];
    if (!vka_turf_take(m)) return NULL;
    int mi = vka_modell_idx(m->key);
    int ra = mi >= 0 ? 6 + mi : m->key == VKA_RASEN_MESH ? 1 : m->key == VKA_RASEN_A_MESH ? 2 : m->key == VKA_UG_LEAF_MESH ? 3 : m->key == VKA_UG_NEAR_MESH ? 4 : m->key == VKA_UG_STALK_MESH ? 5 : 0;
    vka_shader **vsp = &vss[ra]; int *failp = &fails[ra];
#define vs (*vsp)
#define failed (*failp)
    if (failed) return NULL;
    if (vs) return vs;
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                   .codeSize = mi >= 0 ? vka_modell_tab[mi].size : ra == 5 ? sizeof vka_ug_stalk_vert_spv : ra == 4 ? sizeof vka_ug_leafnear_vert_spv : ra == 3 ? sizeof vka_ug_leaf_vert_spv : ra == 2 ? sizeof vka_rasen_a_vert_spv : ra ? sizeof vka_rasen_vert_spv : sizeof vka_turf_vert_spv,
                                   .pCode = mi >= 0 ? vka_modell_tab[mi].spv : ra == 5 ? vka_ug_stalk_vert_spv : ra == 4 ? vka_ug_leafnear_vert_spv : ra == 3 ? vka_ug_leaf_vert_spv : ra == 2 ? vka_rasen_a_vert_spv : ra ? vka_rasen_vert_spv : vka_turf_vert_spv};
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod)) { failed = 1; VRED_ONCE("turf vs: module not made; the turf draws stay skipped"); return NULL; }
    dmsh_vk_entry *e = malloc(sizeof *e); vka_shader *v = calloc(1, sizeof *v);
    if (!e || !v) { free(e); free(v); vk.vkDestroyShaderModule(V.dev, mod, NULL); failed = 1; return NULL; }
    *e = *m->e; e->stage = DMSH_VK_STAGE_VS; e->key = m->key ^ VKA_TURF_KEY_XOR;
    dmsh_vk_bind *xb = NULL;
    if (mi >= 0 && (xb = malloc(((size_t)e->bind_count + 1) * sizeof *xb))) {   // DM_VK_MODELL_CULL: the task stage's c3, a binding more (always: one layout, the switch stays live)
        if (e->bind_count) memcpy(xb, m->b, (size_t)e->bind_count * sizeof *xb);
        xb[e->bind_count] = (dmsh_vk_bind){.kind = DMSH_VK_KIND_CBUF, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .binding = VKA_MODELL_T3, .count = 1, .reg = VKA_REG_TASK_C3, .soff = 0xFFFF};
        e->bind_count++;
    } else if (mi >= 0) { free(e); free(v); vk.vkDestroyShaderModule(V.dev, mod, NULL); failed = 1; return NULL; }
    e->flags &= (uint16_t)~DMSH_VK_F_MESH_PRIM;   // (GL_DEPTH kept: vka_pso.c sets dm_gl_depth, constant_id 0, for the last stage before the rasterizer)
    *v = *m; memset(v->mods, 0, sizeof v->mods); v->mods[DMSH_VK_MOD_BASE] = mod;
    v->vin = v->fout = NULL; v->img = NULL; v->tex = NULL; v->gslink = NULL; v->gs_claim = VK_NULL_HANDLE; v->inst_bind = 0; v->frz[0] = v->frz[1] = VK_NULL_HANDLE; v->frz_none = 1;
    v->memu_d = NULL; v->memu = 0; v->e = e; v->key = e->key; v->chash = 0; v->bad = 0;   // (m is refused on this device: vka_prog_refused)
    if (xb) v->b = xb;
    if (e->c1_len && !v->c1_len) {   // a refused shader gets no c1 bytes (vka_shader.c make_new): made here for the vertex shader
        if (!vka_static(e->c1_len, V.ub_align, &v->c1)) { free(e); free(v); vk.vkDestroyShaderModule(V.dev, mod, NULL); failed = 1; VRED_ONCE("turf vs: no static memory for the c1 bytes; the turf draws stay skipped"); return NULL; }
        memcpy(v->c1.ptr, vka_shlib_c1(m->lib, m->e), e->c1_len); v->c1_len = e->c1_len;
    }
    VLOG("turf vs: mesh shader %016llx drawn as vertex shader %016llx, %u corners a %s, %u bindings", (unsigned long long)m->key, (unsigned long long)v->key,
         mi >= 0 ? VKA_MODELL_VPB : ra >= 3 ? 6u : ra == 2 ? 3u : VKA_TURF_VPB, mi >= 0 ? "meshlet (Model)" : ra == 5 ? "stalk" : ra >= 3 ? "leaf" : "blade", e->bind_count);
    return vs = v;
#undef vs
#undef failed
}

// DM_VK_RASEN_CS=1 (restart, default 0; with DM_VK_RASEN_VS=1): the lawn's mesh body runs once a lane in a compute shader before the render pass opens
// (glsl/vka_rasen_cs.comp, made by mk_rasen.py; vka_memu_draw.inc lawn_batch, in vka_exec.c's look-ahead), its vertices to an arena of VKA_LAWN_SLOTS slots of
// DM_VK_RASEN_MAX blades (read at the first lawn draw); the draw then reads finished vertices (glsl/vka_rasen_cs.vert), indirect: the compute writes its instance
// count = min(the list's count, DM_VK_RASEN_MAX now) after the slots, so only the game's blades are drawn. A lawn draw the look-ahead did not prepare takes the
// vertex shader path (DM_VK_RASEN_VS) as before
#define VKA_LAWN_SLOTS 2u   // (a near and a far lawn draw a pass fit in one: 132 + 66 words a blade; 2 x 49152 x 528 bytes = 52 MB)
#define VKA_LAWN_KEY_CS UINT64_C(0x4c41574e43533031)   // "LAWNCS01"
#define VKA_LAWN_KEY_VS UINT64_C(0x4c41574e56533031)   // "LAWNVS01"
static int vka_rasen_cs_on(void) { static int on = -1; if (on < 0) on = DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_VK_RASEN_CS", 0) == 1; return on && vka_rasen_on(); }
// DM_VK_UG_CS=1 (restart, default 0; with DM_VK_UG_VS=1): the undergrowth (leaf, leaf_near, stalk) the same way: its mesh body once a record in a compute shader before
// the pass (glsl/vka_ug_*_cs.comp, mk_rasen.py), 4 corners a record to the lawn's arena, then glsl/vka_ug_*_cs.vert reads them (the VS path ran the body once a corner, 4x)
static int vka_ug_cs_on(void) { static int on = -1; if (on < 0) on = DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_VK_UG_CS", 0) == 1; return on && vka_ug_on(); }
// The arena form of mesh shader key: 0 lawn edeefae4, 1 lawn 3fa631a8, 2 leaf, 3 leaf_near, 4 stalk; -1 none (or its switch off)
static int vka_lawn_kind(uint64_t k) {
    if (vka_rasen_cs_on() && (k == VKA_RASEN_MESH || k == VKA_RASEN_A_MESH)) return k == VKA_RASEN_A_MESH;
    if (vka_ug_cs_on() && VKA_UG_MESH(k)) return k == VKA_UG_LEAF_MESH ? 2 : k == VKA_UG_NEAR_MESH ? 3 : 4;
    return -1;
}
static vka_shader *lawn_derive(const vka_shader *m, dmsh_vk_entry *e, VkShaderModule mod, uint8_t kind) {
    vka_shader *v = calloc(1, sizeof *v); if (!v) return NULL;
    *v = *m; memset(v->mods, 0, sizeof v->mods); v->mods[DMSH_VK_MOD_BASE] = mod;
    v->vin = v->fout = NULL; v->img = NULL; v->tex = NULL; v->gslink = NULL; v->gs_claim = VK_NULL_HANDLE; v->inst_bind = 0; v->frz[0] = v->frz[1] = VK_NULL_HANDLE; v->frz_none = 1;
    v->memu_d = NULL; v->memu = kind; v->e = e; v->key = e->key; v->chash = 0; v->bad = 0;
    if (kind == 2) { v->b = NULL; v->c1_len = 0; }
    else if (e->c1_len && !v->c1_len) {   // (a refused shader has no c1 bytes: made here, as vka_turf_vs)
        if (!vka_static(e->c1_len, V.ub_align, &v->c1)) { free(v); return NULL; }
        memcpy(v->c1.ptr, vka_shlib_c1(m->lib, m->e), e->c1_len); v->c1_len = e->c1_len;
    }
    return v;
}
// The compute form (memu 1: the arena and the push constant in its layout, vka_pso.c) and the arena's vertex shader (memu 2) of lawn mesh shader m; 0 = not made
// DM_VK_RASEN_GREG (live, default 1): the lawn's compute with the global-memory helpers' cached table entry in registers (glsl/vka_rasen_cs2.comp, mk_rasen.py gm_regs:
// the same words, no table load on a hit; forms 5 / 6); 0: the compute as before (forms 0 / 1)
static int vka_lawn_forms(const vka_shader *m, vka_shader **cs, vka_shader **vs) {
    static vka_shader *c[7], *v[7]; static int fail[7];
    static const struct { const uint32_t *c, *v; size_t cn, vn; } T[7] = {
        {vka_rasen_cs_comp_spv, vka_rasen_cs_vert_spv, sizeof vka_rasen_cs_comp_spv, sizeof vka_rasen_cs_vert_spv},
        {vka_rasen_a_cs_comp_spv, vka_rasen_a_cs_vert_spv, sizeof vka_rasen_a_cs_comp_spv, sizeof vka_rasen_a_cs_vert_spv},
        {vka_ug_leaf_cs_comp_spv, vka_ug_leaf_cs_vert_spv, sizeof vka_ug_leaf_cs_comp_spv, sizeof vka_ug_leaf_cs_vert_spv},
        {vka_ug_leafnear_cs_comp_spv, vka_ug_leafnear_cs_vert_spv, sizeof vka_ug_leafnear_cs_comp_spv, sizeof vka_ug_leafnear_cs_vert_spv},
        {vka_ug_stalk_cs_comp_spv, vka_ug_stalk_cs_vert_spv, sizeof vka_ug_stalk_cs_comp_spv, sizeof vka_ug_stalk_cs_vert_spv},
        {vka_rasen_cs2_comp_spv, vka_rasen_cs_vert_spv, sizeof vka_rasen_cs2_comp_spv, sizeof vka_rasen_cs_vert_spv},
        {vka_rasen_a_cs2_comp_spv, vka_rasen_a_cs_vert_spv, sizeof vka_rasen_a_cs2_comp_spv, sizeof vka_rasen_a_cs_vert_spv}};
    int a = vka_lawn_kind(m->key);
    if (a >= 0 && a < 2 && VKA_ENV("DM_VK_RASEN_GREG", 1)) a += 5;
    if (a < 0 || fail[a]) return 0;
    if (!c[a]) {
        VkShaderModuleCreateInfo cc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = T[a].cn, .pCode = T[a].c};
        VkShaderModuleCreateInfo vc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = T[a].vn, .pCode = T[a].v};
        VkShaderModule cm = VK_NULL_HANDLE, vm = VK_NULL_HANDLE;
        dmsh_vk_entry *ce = malloc(sizeof *ce), *ve = malloc(sizeof *ve);
        if (!ce || !ve || vk.vkCreateShaderModule(V.dev, &cc, NULL, &cm) || vk.vkCreateShaderModule(V.dev, &vc, NULL, &vm)) goto bad;
        *ce = *m->e; ce->stage = DMSH_VK_STAGE_CS; ce->key = m->key ^ VKA_LAWN_KEY_CS ^ (a >= 5 ? 0x100 : 0); ce->flags &= (uint16_t)~(DMSH_VK_F_MESH_PRIM | DMSH_VK_F_GL_DEPTH | DMSH_VK_F_SUBGROUP);
        ce->local[0] = 64; ce->local[1] = ce->local[2] = 1; ce->shared = 0;
        *ve = *m->e; ve->stage = DMSH_VK_STAGE_VS; ve->key = m->key ^ VKA_LAWN_KEY_VS ^ (a >= 5 ? 0x100 : 0); ve->flags &= (uint16_t)~(DMSH_VK_F_MESH_PRIM | DMSH_VK_F_SUBGROUP);   // (GL_DEPTH kept: dm_gl_depth)
        ve->bind_count = 0; ve->c1_len = 0; ve->vin_mask = 0; ve->vin_types = 0;
        vka_shader *cv = lawn_derive(m, ce, cm, 1), *vv = cv ? lawn_derive(m, ve, vm, 2) : NULL;
        if (!cv || !vv) { free(cv); goto bad; }
        c[a] = cv; v[a] = vv;
        VLOG("lawn through compute (DM_VK_RASEN_CS): mesh shader %016llx: compute %016llx, vertex shader %016llx, %u bindings", (unsigned long long)m->key, (unsigned long long)ce->key, (unsigned long long)ve->key, ce->bind_count);
        goto done;
    bad:
        fail[a] = 1; free(ce); free(ve);
        if (cm) vk.vkDestroyShaderModule(V.dev, cm, NULL);
        if (vm) vk.vkDestroyShaderModule(V.dev, vm, NULL);
        VRED_ONCE("lawn through compute (DM_VK_RASEN_CS): shaders not made; the lawn takes the vertex shader path");
        return 0;
    }
done:
    *cs = c[a]; *vs = v[a]; return 1;
}

// One line every 300 frames while DM_VK_TURF_VS=1, a count per step, so one run shows where the lawn stops (bcdec/TURF-VS-0HALME-2026-12-09.md): the turf computes
// f85fe649 (list) / 60dd0e6e (placement) seen and recorded (the rest dropped by a skip list), mesh draws seen, turf mesh draws taken over (4c7d6be5, refused on this
// device), vertex draws made and blade records drawn. Ticked by mesh draws and the turf computes: no line at all = neither reaches the replay
#define VKA_TURF_CS0 UINT64_C(0xf85fe64924e7e6f5)
#define VKA_TURF_CS1 UINT64_C(0x60dd0e6eac91f712)
static struct { uint64_t frame, logged, rec; uint32_t cs_seen[2], cs_run[2], mesh, ms, draws, ind, rasen, ug[3], modell, modell_ind, mwhy[8], mtask; uint64_t modell_ml, m_draw, m_drop, m_cut, cull_chk, cull_vis; } g_turf;
static void vka_turf_tick(void) {
    uint64_t f = vka_frame();
    if (f == g_turf.frame) return;
    if (f >= g_turf.logged + 300) {
        g_turf.logged = f;
        VLOG("turf vs: frame %llu: compute f85fe649 %u seen / %u recorded, 60dd0e6e %u / %u; mesh draws %u, turf mesh draws taken %u; vertex draws %u (%u indirect at %u), blade records %llu; lawn (edeefae4 / 3fa631a8, DM_VK_RASEN_VS) draws %u at most %d blades",
             (unsigned long long)g_turf.frame, g_turf.cs_seen[0], g_turf.cs_run[0], g_turf.cs_seen[1], g_turf.cs_run[1], g_turf.mesh, g_turf.ms, g_turf.draws, g_turf.ind, VKA_TURF_MAX,
             (unsigned long long)g_turf.rec, g_turf.rasen, VKA_ENV("DM_VK_RASEN_MAX", VKA_RASEN_MAX_DEF));
        if (vka_ug_on()) VLOG("undergrowth vs (DM_VK_UG_VS): frame %llu: leaf (fed302d7) draws %u, leaf_near (ecead5cd) draws %u, stalk (604134a5) draws %u, at most %d records a draw",
                              (unsigned long long)g_turf.frame, g_turf.ug[0], g_turf.ug[1], g_turf.ug[2], VKA_ENV("DM_VK_UG_MAX", 16384));
        if (vka_modell_on()) VLOG("model mesh as VS: frame %llu: %u drawn (%u with task bindings), %llu meshlet slots, %u indirect left skipped (DM_VK_MODELL_VS, %d mesh shaders); not drawn: "
                                  "%u refused shader (pixel / task), %u no workgroups, %u no vertex shader, %u indirect, %u per-primitive, %u vegetation cut, %u DM_VK_MESH_SKIP, %u other",
                                  (unsigned long long)g_turf.frame, g_turf.modell, g_turf.mtask, (unsigned long long)g_turf.modell_ml, g_turf.modell_ind, VKA_MODELL_N,
                                  g_turf.mwhy[1], g_turf.mwhy[2], g_turf.mwhy[3], g_turf.mwhy[4], g_turf.mwhy[5], g_turf.mwhy[6], g_turf.mwhy[7], g_turf.mwhy[0]);
        if (vka_modell_on())
            VLOG("model mesh as VS: frame %llu: meshlets drawn %llu / dropped %llu (slots past the level of detail's span, read on the CPU; DM_VK_MODELL_TRIM=%d: %llu not instanced), corners %llu",
                 (unsigned long long)g_turf.frame, (unsigned long long)g_turf.m_draw, (unsigned long long)g_turf.m_drop, VKA_ENV("DM_VK_MODELL_TRIM", 1),
                 (unsigned long long)g_turf.m_cut, (unsigned long long)g_turf.m_draw * VKA_MODELL_VPB);
        if (vka_modell_on() && VKA_ENV("DM_VK_MODELL_CULL", 0) == 1)
            VLOG("model mesh as VS: frame %llu: cull (DM_VK_MODELL_CULL): meshlets checked %llu / visible %llu (%.0f %% drawn; the task's tests redone on the CPU)", (unsigned long long)g_turf.frame,
                 (unsigned long long)g_turf.cull_chk, (unsigned long long)g_turf.cull_vis, g_turf.cull_chk ? 100.0 * (double)g_turf.cull_vis / (double)g_turf.cull_chk : 0.0);
    }
    uint64_t lg = g_turf.logged; memset(&g_turf, 0, sizeof g_turf); g_turf.frame = f; g_turf.logged = lg;
}
// The turf compute index of a dispatch's key (0, 1), counted as seen; -1: another, or DM_VK_TURF_VS off
static int vka_turf_cs(uint64_t key) {
    int i = key == VKA_TURF_CS0 ? 0 : key == VKA_TURF_CS1 ? 1 : -1;
    if (i < 0 || !vka_mesh_vs_on()) return -1;
    vka_turf_tick(); g_turf.cs_seen[i]++;
    return i;
}
// Records to draw: direct draws 32 a workgroup (the game's own count, rounded up to 32); indirect ones at the limit (the shader drops past the header)
// shortcut: an indirect draw runs VKA_TURF_MAX instances (cheap early-out each); copy its {count, 1, 1} into a draw record if the log shows indirect turf draws
static int g_turf_idx;   // DM_VK_RASEN_VS edeefae4: drawn indexed, 12 indices over the blade's 6 vertices (each vertex shaded once, not once a corner)
static int g_turf_mi = -1;   // vka_modell_tab index of the Model draw being made (modell_trim)
static uint32_t g_turf_first;   // firstInstance of the draw being made (Model: the first task workgroup x 32)
static uint32_t vka_turf_instances(const p_draw *dw, const vka_shader *m) {
    g_turf_vpb = VKA_TURF_VPB; g_turf_first = 0; g_turf_idx = 0;
    if (m && vka_modell_idx(m->key) >= 0) {   // DM_VK_MODELL_VS: 32 meshlet slots a task workgroup; 0 = not drawn (indirect)
        if (dw->ind) { g_turf.modell_ind++; return 0; }
        g_turf_vpb = VKA_MODELL_VPB; g_turf_first = dw->first > 0 ? (uint32_t)dw->first * 32u : 0u;
        if (VKA_ENV("DM_VK_MODELL_CULL", 0) == 1) g_turf_first |= VKA_MODELL_CULL_BIT;   // (the shader masks it off its slot)
        g_turf.modell++; g_turf.modell_ml += (uint64_t)dw->count * 32u; return (uint32_t)dw->count * 32u;
    }
    if (m && (m->key == VKA_RASEN_MESH || m->key == VKA_RASEN_A_MESH)) {   // DM_VK_RASEN_VS: 16 (edeefae4) / 32 (3fa631a8) blades a workgroup; the cap is live
        int a = m->key == VKA_RASEN_A_MESH; if (a) g_turf_vpb = 3; else g_turf_idx = 1;
        uint32_t cap = (uint32_t)VKA_ENV("DM_VK_RASEN_MAX", VKA_RASEN_MAX_DEF); if (cap > VKA_RASEN_LIMIT) cap = VKA_RASEN_LIMIT;
        uint32_t n = dw->ind ? cap : (uint32_t)dw->count * (a ? 32u : 16u); g_turf.rasen++; return n > cap ? cap : n;
    }
    if (m && VKA_UG_MESH(m->key)) {   // DM_VK_UG_VS: 32 records a workgroup, indexed 6 indices over 4 vertices (stalk: its own order, g_turf_idx 3); the cap is live
        int u = m->key == VKA_UG_LEAF_MESH ? 0 : m->key == VKA_UG_NEAR_MESH ? 1 : 2;
        uint32_t lim = u == 0 ? VKA_UG_LEAF_LIMIT : u == 1 ? VKA_UG_NEAR_LIMIT : VKA_UG_STALK_LIMIT;
        g_turf_idx = u == 2 ? 3 : 2;
        uint32_t cap = (uint32_t)VKA_ENV("DM_VK_UG_MAX", 16384); if (cap > lim) cap = lim;
        uint32_t n = dw->ind ? cap : (uint32_t)dw->count * 32u; g_turf.ug[u]++; return n > cap ? cap : n;
    }
    uint32_t n = dw->ind ? VKA_TURF_MAX : (uint32_t)dw->count * 32u; return n > VKA_TURF_MAX ? VKA_TURF_MAX : n;
}
static void vka_turf_drawn(const p_draw *dw, uint32_t n) { g_turf.draws++; g_turf.ind += dw->ind != 0; if (!dw->ind) g_turf.rec += n; }
#endif
