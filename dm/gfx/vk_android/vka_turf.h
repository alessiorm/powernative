// SPDX-License-Identifier: MIT
// DM_VK_TURF_VS=1 (live, default 0; Ocarina of Time Switch 2 only): the game's own lawn (turf) drawn on a device without VK_EXT_mesh_shader. The game's turf compute
// (foliage_mesh_turf 60dd0e6e) writes one 48-byte record per blade after a 16-byte header (count at +12); its colour-pass mesh shader 4c7d6be5 turns 32 records a
// workgroup into 4-5 corners each, then packs them across the lanes (its subgroup ops are only that prefix sum, bcdec/SPIEL-GRAS-AUFBAU-2026-12-08.md section 8).
// Here the mesh stage becomes a vertex shader (glsl/vka_turf.vert): instance = record, vertex = a corner of a fixed triangle list per blade, the same outputs at the
// same locations; the pixel shader, targets and every pipeline state stay the game's. The vertex shader keeps the mesh shader's bindings (derived from its entry with
// the vertex stage), and its resources are walked with the mesh stage's state (vka_turf_wst). Blades culled or past the header's count collapse outside the clip volume.
// The game's density (DM_OOT_TURF_DENSITY, oot_turf.c, read at load) sets how many records there are. Log: "turf vs:" every 300 frames, records drawn a frame.
#ifndef VKA_TURF_H
#define VKA_TURF_H
#define VKA_TURF_MESH UINT64_C(0x4c7d6be5a7717c8d)
#define VKA_TURF_KEY_XOR UINT64_C(0x5455524656533031)   // "TURFVS01": the derived shader's key (no library key)
#define VKA_TURF_MAX 20480u   // the mesh shader's own record limit
#ifndef VKA_TURF_VPB
#define VKA_TURF_VPB 12u      // corners a blade (vka_turf.vert: 4 triangles, a triangle list)
#endif
static int g_turf_on;   // the draw being made is a turf draw through the vertex shader (walk_all / bind_sets read the mesh stage's state for stage 0)
static inline int vka_turf_wst(int st) { return st == 0 && g_turf_on ? 7 : st; }
static int vka_turf_on(void) { return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_VK_TURF_VS", 0) == 1; }

// The vertex shader standing in for mesh shader m (NULL: not the turf mesh shader, or not made: logged once)
static vka_shader *vka_turf_vs(const vka_shader *m) {
    static vka_shader *vs; static int failed;
    if (!m || m->key != VKA_TURF_MESH || failed) return NULL;
    if (vs) return vs;
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_turf_vert_spv, .pCode = vka_turf_vert_spv};
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vk.vkCreateShaderModule(V.dev, &ci, NULL, &mod)) { failed = 1; VRED_ONCE("turf vs: module not made; the turf draws stay skipped"); return NULL; }
    dmsh_vk_entry *e = malloc(sizeof *e); vka_shader *v = calloc(1, sizeof *v);
    if (!e || !v) { free(e); free(v); vk.vkDestroyShaderModule(V.dev, mod, NULL); failed = 1; return NULL; }
    *e = *m->e; e->stage = DMSH_VK_STAGE_VS; e->key = m->key ^ VKA_TURF_KEY_XOR;
    e->flags &= (uint16_t)~DMSH_VK_F_MESH_PRIM;   // (GL_DEPTH kept: vka_pso.c sets dm_gl_depth, constant_id 0, for the last stage before the rasterizer)
    *v = *m; memset(v->mods, 0, sizeof v->mods); v->mods[DMSH_VK_MOD_BASE] = mod;
    v->vin = v->fout = NULL; v->img = NULL; v->tex = NULL; v->gslink = NULL; v->gs_claim = VK_NULL_HANDLE; v->inst_bind = 0; v->frz[0] = v->frz[1] = VK_NULL_HANDLE; v->frz_none = 1;
    v->memu_d = NULL; v->memu = 0; v->e = e; v->key = e->key; v->chash = 0;
    VLOG("turf vs: mesh shader %016llx drawn as vertex shader %016llx, %u corners a blade, %u bindings", (unsigned long long)m->key, (unsigned long long)v->key, VKA_TURF_VPB, e->bind_count);
    return vs = v;
}

// Records drawn: direct draws count 32 a workgroup (the game's own count, rounded up to 32); indirect ones are drawn at the limit (the shader drops past the header)
static struct { uint64_t frame, logged; uint32_t draws, ind; uint64_t rec; } g_turf;
static uint32_t vka_turf_instances(const p_draw *dw) {
    uint64_t f = vka_frame();
    if (f != g_turf.frame) {
        if (g_turf.draws && f >= g_turf.logged + 300) {
            g_turf.logged = f;
            VLOG("turf vs: %u draws a frame, %llu records (blades, up to 31 a draw over), %u indirect at %u", g_turf.draws, (unsigned long long)g_turf.rec, g_turf.ind, VKA_TURF_MAX);
        }
        g_turf.frame = f; g_turf.draws = g_turf.ind = 0; g_turf.rec = 0;
    }
    // shortcut: an indirect draw runs VKA_TURF_MAX instances (cheap early-out each); copy its {count, 1, 1} into a draw record if the log shows indirect turf draws
    uint32_t n = dw->ind ? VKA_TURF_MAX : (uint32_t)dw->count * 32u;
    if (n > VKA_TURF_MAX) n = VKA_TURF_MAX;
    g_turf.draws++; g_turf.ind += dw->ind != 0; if (!dw->ind) g_turf.rec += n;
    return n;
}
#endif
