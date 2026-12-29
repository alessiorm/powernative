// Draws and dispatches of the Vulkan replay: nvn_mtl.m's draw path on Vulkan. vka_exec.c walks the records; state records land in the queue's vka_dstate (vka_state_op),
// and each draw resolves its program to shaders (vka_shader.c), opens the dynamic-rendering pass of the bound targets if none is open, takes a pipeline keyed on the state
// Vulkan cannot set dynamically here (vka_pso.c), writes set 0 from the binding records (vka_bind.c's walker: push descriptors when they fit, else a set from the submission
// slot's pool), sets the dynamic state and draws. The pass stays open across draws and closes at anything else (vka_rp_end), followed by a full barrier.
// What is not here yet, each logged once: SINT attachments and integer vertex formats (no variants), DrawTexture, line loops and quads through indirect draws,
// texel buffers, viewport swizzles other than a y flip. Transform feedback from the vertex stage is captured (vka_tf.c); from a geometry
// stage, or of an indirect draw, it is not (logged once)
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_quad_strip.h"
#include "vka_tess.h"
#include "vka_psosync.h"
#include "vka_prim_restart.h"
#include "vka_skipwarn.h"
#include "vka_gmem.h"
#include "vka_rt_inputs.h"
#include "vka_color_alias.h"
#include "../nvn/nvn_mtl.h"
#include "../nvn/nvn_cover.h"
#include "../nvn/nvn_dirty.h"
#include "../nvn/nvn_dbnd.h"
#include "../../host/plat/plat.h"
#include "vka_gml.h"
#include "game_profile.h"
#include "vka_memu_abi.h"
#include "vka_prepass.h"
#include "vka_wbfollow.h"
#include "vka_rplist.h"
#include "vka_psogate.h"
#include "vka_vdef.h"
#include "vka_dsplanes.h"
#include "vka_rp_area.h"
#include "vka_fgrules.h"
#include <math.h>
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>

static void dy_forget_ds(void);
static VkCommandBuffer g_cb; static unsigned g_slot; static int g_prof, g_dyn_filter = 1, g_pass_keep = 1, g_vb_filter = 1;   // g_prof: this draw is timed (vka_draw)
uint64_t vka_frame(void);
static int g_prof_all, g_prof_every;   // DM_VK_PROF: every draw timed; the pace line's sample (DM_VK_PACE_PROF): one draw in g_prof_every
static int g_vin_skip = 1;             // DM_VK_VIN_SKIP (vin_build_kept)
static int g_inst_on;   // DM_VK_INSTANCE (the instanced runs below)
static int g_pipe_forget_ds = 1;       // DM_VK_PIPE_FORGET_DS (Qualcomm workaround: re-emit dynamic depth/stencil/vin after pipeline binds)
// The instanced runs' per-instance table is vertex input location 30 at binding 31 (below): valid only on a device whose maxVertexInputAttributes and
// maxVertexInputBindings are above them (Vulkan guarantees 16; Turnip and Qualcomm's driver report 32). Past a limit the driver's behaviour is undefined: DM_VK_INSTANCE
// on a Mali (PanVK) and a PowerVR phone stopped the game with SIGSEGV at the first instanced draw (#59, #228, #321: sig=11 addr=0x40c, the same place in each)
// A device below 31 / 32 (PowerVR, driver 26.1: 16 and 16) takes the table at its last location and binding instead (g_iloc / g_ibind, DM_VK_INST_LOW, read once;
// default on there): a shader that already uses that location is refused by vka_spv_instance, a draw whose streams use that binding starts no run.
// The counting mode (=2) records nothing new and runs on every device
static uint32_t g_iloc = 30, g_ibind = 31;
static int inst_device_ok(void) {
    static int v = -1;
    if (v < 0) {
        uint32_t ma = V.props.limits.maxVertexInputAttributes, mb = V.max_vin_bindings;
        v = ma > 30 && mb > 31;
        if (!v && ma >= 16 && mb >= 16 && VKA_ENV("DM_VK_INST_LOW", 1)) { g_iloc = ma - 1 < 30 ? ma - 1 : 30; g_ibind = mb - 1 < 31 ? mb - 1 : 31; v = 1; }
        if (VKA_ENV("DM_VK_INSTANCE", 0)) {
            if (v) VLOG("instanced runs: the table at vertex input location %u, binding %u (device: %u attributes, %u bindings)", g_iloc, g_ibind, ma, mb);
            else VRED("instanced draws are off: the device allows %u vertex input attributes and %u bindings, the runs need 31 and 32 (DM_VK_INSTANCE)", ma, mb);
        }
    }
    return v;
}
static int g_vattr_clear = 1;   // DM_VK_VATTR_CLEAR: a BindVertexAttribState replaces the whole attribute state, as the Metal backend does (S.nattr = b->n);
                                // 0 = the old merge, where the attributes past its count keep the earlier binds' formats and offsets
uint64_t vka_n_rp;   // render passes the draws opened (vka_exec.c replay statistics)
static uint64_t g_sdc_depth, g_sdc_color, g_sdc_passes;
static uint64_t g_draws, g_skipped, g_dispatches;
static uint64_t g_skip_dev[VKS_N];   // the skips the warning counts by cause (vka_skipwarn.h: the device's, shaders missing from the pack), also counted in g_skipped; read by vka_draw_skips
// The cause of a draw or dispatch skipped for its shaders (resolve's bad): a shader the pack's library does not have (VKA_BAD_MISSING) is the pack's, not the driver's
// What a skipped draw counts for the skipped-work notice (vka_skipwarn.h): a refused shader is the driver's; a shader the pack's library lacks is counted as missing only
// when the run-time layer cannot supply it (DM_VK_LAYER=0 or no layer folder): with the layer on, a missing shader is requested and made while the game runs, so its draws
// are skipped for a while and nobody is told to prepare the game again
int vka_layer_on(void);
#define SKIP_COUNT(bad) do { if (!((bad) & VKA_BAD_MISSING)) g_skip_dev[VKS_SHADER]++; else if (!vka_layer_on()) g_skip_dev[VKS_MISSING]++; } while (0)
static uint32_t g_claim_words;   // the draw's claim words (an upper bound of its primitives): 0 = its geometry shader takes no claim
#define SKIPD(c, ...) do { g_skip_dev[c]++; SKIP(__VA_ARGS__); } while (0)   // (SKIP, counted as a device cause)
#define SKIP(...) do { g_skipped++; static _Atomic int n_; if (atomic_fetch_add(&n_, 1) < 4) VRED(__VA_ARGS__); return; } while (0)

// Whether draws and dispatches run. Without placed guest memory (an emulator's driver) the GPU sees no memory pool, so a game's draws would read nothing and only cost:
// pipeline compiles there take minutes each. Off there by default, on with placed memory; DM_VK_DRAW=0 / 1 overrides, the selftest turns them on for its own memory
static int g_force_draws;
// A game's hook on each draw's vertices (dm/host/android/dbfz_aspect.c sets it): vertex shader key, stream 0's guest address and stride, the index buffer (0: not indexed),
// its type (0 u8, 1 u16, 2 u32; -1 none), base vertex, first vertex of a non-indexed draw, count, and the viewport's size
void (*vka_vertex_hook)(uint64_t vs, uint64_t vb, uint32_t stride, uint64_t ib, int itype, int32_t bv, int32_t first, int32_t count, float vpw, float vph);
// What the hook may ask of the draw instead of rewriting its vertices (memory the game may write again before the GPU reads it): the viewport scaled about a point,
// given as fractions of the viewport from its left and top edges (the draw is squeezed about that point on screen). Reset after each draw
struct vka_vp_adjust { int on; float fx, fy, kx, ky; };   // the same declaration in dm/host/android/dbfz_aspect.c
_Thread_local struct vka_vp_adjust vka_vp_adjust;
void vka_draw_force(int on) { g_force_draws = on; }
static int draws_on(void) {
    int env = VKA_ENV("DM_VK_DRAW", -1); if (env > 0) env = 1;
    int on = g_force_draws || (env >= 0 ? env : (V.placed || V.fd_alias));
    if (!on) VRED_ONCE("draws and dispatches are off (%s): their records are skipped; events, counters and fences still signal", env == 0 ? "DM_VK_DRAW=0" : "no placed guest memory, so the GPU would see no pool; DM_VK_DRAW=1 turns them on");
    return on;
}

// ---------- State ----------
void vka_dstate_reset(vka_dstate *d) {   // NVN's defaults (nvn_mtl.m state_reset)
    memset(d, 0, sizeof *d); d->inited = 1;
    d->patch_size = 3;   // NVN default
    d->ms.enable = 1;
    for (int i = 0; i < 8; i++) d->blend[i] = (blend_st){i, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_EQUATION_ADD, NVN_BLEND_EQUATION_ADD};
    d->color = (color_st){0, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_ALWAYS}; d->chmask.mask = 0xffffffffu;
    d->poly = (poly_st){NVN_FACE_NONE, NVN_FRONT_FACE_CCW, NVN_POLYGON_MODE_FILL, 0};
    d->ds = (ds_st){0, 1, NVN_DEPTH_FUNC_LESS, 0, NVN_STENCIL_FUNC_ALWAYS, NVN_STENCIL_FUNC_ALWAYS, 1, 1, 1, 1, 1, 1};
    d->st_vmask[0] = d->st_vmask[1] = d->st_wmask[0] = d->st_wmask[1] = 0xff; d->dr[1] = 1; d->b.samples = 1;
    d->s_vfmt = vka_stamp(); d->s_vbuf = vka_stamp(); d->s_push = vka_stamp();
    for (int st = 0; st < VKA_NSTAGE; st++) { d->s_ssbo[st] = vka_stamp(); d->s_tex[st] = vka_stamp(); }
}
static _Atomic uint64_t g_stamp;
uint64_t vka_stamp(void) { return atomic_fetch_add_explicit(&g_stamp, 1, memory_order_relaxed) + 1; }
int nvn_dpool_base(const void *pool, int tex);   // hle_nvn.c: where a descriptor pool's IDs start in the host table
// DM_VK_MESH_BIND (live, default 1; 0: as before): hle_nvn.c st_host records NVN2's task and mesh stages' bindings (6, 7) in the tessellation stages' places (3, 4), as
// nvn_mtl.m keeps them; this replay walks task and mesh shaders (mesh pipelines, DM_VK_MESH_EMU, DM_VK_TURF_VS) at 6 / 7, where nothing was ever bound: every storage and
// uniform buffer of those shaders read address 0 (Ocarina's turf: header 0, no blade drawn, bcdec/GRAS-DIAGNOSE-2026-12-09.md). A bind at 3 / 4 is written at 6 / 7 too
// (a program has tessellation or mesh shaders, never both)
static int ms_twin(int st) { return (st == 3 || st == 4) && VKA_ENV("DM_VK_MESH_BIND", 1) ? st + 3 : -1; }
int vka_state_op(vka_dstate *d, uint32_t op, const void *a) {
    if (!d->inited) vka_dstate_reset(d);
    if (op != OP_BIND_UBO && op != OP_BIND_UBO_SMALL) { d->bind_gen++; }
    switch (op) {
    case OP_SET_TEX_POOL: case OP_SET_SAMP_POOL: { int tex = op == OP_SET_TEX_POOL, b = nvn_dpool_base(((const p_set_pool *)a)->pool, tex); if (tex) d->b.tex_base = b; else d->b.samp_base = b;
        for (int st = 0; st < VKA_NSTAGE; st++) d->s_tex[st] = vka_stamp();
        break; }
    case OP_BIND_PROGRAM: { const p_bind_program *b = a; int stages = b->stages;
        if (stages & 0x20) d->cprog = b->prog;
        if ((stages & 0x100) && V.ray_query) d->rt.program = b->prog ? b->prog->serial : 0;
        // A graphics program bound with the vertex bit that has another graphics stage but neither a vertex nor a mesh shader leaves the vertex stage as it was, as the hardware does:
        // Little Busters! Converted Edition makes one program per shader and binds each with every graphics bit (BindProgram(vs, 0x1f), then BindProgram(ps, 0x1f)); the pixel bind
        // replaced the vertex stage and every draw lacked a vertex shader (a black screen). A stage the program lacks is still unbound otherwise (Xenoblade Chronicles 2 binds
        // vertex-only programs with 0x1f after vertex + pixel ones; Mario Kart World and Ocarina of Time bind depth-only task / mesh programs with 0xff / 0xc3). A program with a
        // shader the library lacks binds as it says. After upstream nxnative (PR #3055)
        if (b->prog && (stages & 1)) { unsigned m = vka_prog_stage_mask(b->prog); if ((m & 0x1e) && !(m & (0x81u | VKA_STAGE_UNKNOWN))) stages &= ~1; }
        for (int st = 0; st < VKA_NSTAGE; st++) if (st != 5 && (stages >> st & 1)) d->bst[st] = b->prog;   // NVN binds per stage (nvn_mtl.m bind_stages); 6 / 7: NVN2's task and mesh
        break; }
    case OP_BIND_STATE: {
        const p_bind_state *b = a; blend_st bs;
        switch (b->kind) {
        case 0: memcpy(&bs, b->bytes, sizeof bs); d->blend[bs.target] = bs; break;
        case 1: memcpy(&d->color, b->bytes, sizeof d->color); break;
        case 2: memcpy(&d->chmask, b->bytes, sizeof d->chmask); break;
        case 3: memcpy(&d->ms, b->bytes, sizeof d->ms); break;
        case 4: memcpy(&d->poly, b->bytes, sizeof d->poly); break;
        case 5: memcpy(&d->ds, b->bytes, sizeof d->ds); break;
        case 6: { uint32_t m; memcpy(&m, b->bytes, sizeof m); d->samples_off = ~m & 0xffff; break; }   // SetSampleMask (after Asterwake 2.0.0)
        }
        break; }
    case OP_BIND_VATTR: { const p_bind_vattr *b = a; d->s_vfmt = vka_stamp();
        // The bind replaces the attribute state, as the Metal backend does (S.nattr = b->n): shader inputs past its count read NVN's default attribute (vin_build).
        // Merging kept the attributes past the count from earlier binds, so such an input read another mesh's format and offset from this mesh's stream.
        if (b->first >= 0 && b->first + b->n <= 32) {   // NVN2: 32 attributes
            if (g_vattr_clear) { memset(d->attr, 0, sizeof d->attr); d->nattr = 0; }
            memcpy(&d->attr[b->first], b->st, 4 * (size_t)b->n); if (b->first + b->n > d->nattr) d->nattr = b->first + b->n;
        }
        break; }
    case OP_BIND_VSTREAM: { const p_bind_vstream *b = a; d->s_vfmt = vka_stamp(); if (b->first >= 0 && b->first + b->n <= 16) { memcpy(&d->stream[b->first], b->st, 8 * (size_t)b->n); if (b->first + b->n > d->nstream) d->nstream = b->first + b->n; } break; }
    case OP_BIND_VBUF: case OP_BIND_VBUF1: { p_bind_vbuf tmp; const p_bind_vbuf *b = vbuf_rec(op, a, &tmp); d->s_vbuf = vka_stamp(); if (b->first >= 0 && b->first + b->n <= 16) memcpy(&d->vbuf[b->first], b->r, sizeof *b->r * (size_t)b->n); break; }
    case OP_BIND_UBO: case OP_BIND_UBO_SMALL: { p_bind_buf tmp; const p_bind_buf *b = bind_buf_rec(op, a, &tmp); if (b->stage == 8 && (unsigned)b->index < 16) { d->rt.uniform[b->index][0] = b->addr; d->rt.uniform[b->index][1] = b->size; break; }
        if (b->stage >= 0 && b->stage < VKA_NSTAGE && b->index >= 0 && b->index < 16) for (int s2 = b->stage; s2 >= 0; s2 = s2 == b->stage ? ms_twin(b->stage) : -1) { d->ubo_dirty[s2] |= 1u << b->index; d->b.ubo[s2][b->index] = (vka_range){b->addr, b->size}; } break; }
    case OP_BIND_SSBO: { const p_bind_buf *b = a;
        if (b->stage == 8 && (unsigned)b->index < 16) { d->rt.storage[b->index][0] = b->addr; d->rt.storage[b->index][1] = b->size; break; }
        if (b->stage >= 0 && b->stage < VKA_NSTAGE && b->index >= 0 && b->index < 16) for (int s2 = b->stage; s2 >= 0; s2 = s2 == b->stage ? ms_twin(b->stage) : -1) { d->b.ssbo[s2][b->index] = (vka_range){b->addr, b->size}; d->s_ssbo[s2] = vka_stamp(); } break; }
    case OP_BIND_TEX: case OP_BIND_TEX1: { p_bind_handles t1; const p_bind_handles *b = bind_rec(op, a, &t1);
        if (b->n < 0 || b->n > 32) { VRED_ONCE("texture bind record with count %d: overwritten after recording", b->n); break; }
        uint64_t h[32]; memcpy(h, b->h, 8 * (size_t)b->n);
        if (b->defer && b->src && b->n) {   // BindTexturesDeferred: the handles as memory holds them now (nvn_mtl.m bh_fresh); placed guest memory read directly, else through the fault-safe read
            // src is the game's NVNtextureHandle array (8 bytes a handle, as bh_fresh and the capture read it), of which the GPU takes the low 32 bits (hle_nvn.c bind_handles_chunk).
            // This read used to take 4-byte words, so in a record of more than one handle, handle k was a half of handle k / 2 (a bind of more than 32 handles is split into such records)
            uint64_t w[32];
            // DM_VK_HEAP_DIRECT (live, default 1; 0: as before): handles in the opened part of the game's heap (hle_svc.c dm_guest_heap_readable, no kernel trap) are read
            // directly too. Donkey Kong Bananza's heavy area (simpleperf, 2026-11-16): process_vm_readv from here was 9.2 % of the replay thread, and each such run first
            // missed the segment lookup (~2,900 a frame "in no segment", the table's read lock and a search)
            extern __attribute__((weak)) int dm_guest_heap_readable(uint64_t a, size_t n);
            if (dm_guest_heap_readable && VKA_ENV("DM_VK_HEAP_DIRECT", 1) && dm_guest_heap_readable(b->src, 8 * (size_t)b->n)) { memcpy(w, (const void *)(uintptr_t)b->src, 8 * (size_t)b->n); for (int k = 0; k < b->n; k++) h[k] = (uint32_t)w[k]; }
            else if (vka_addr(b->src, 8u * (uint64_t)b->n, NULL, NULL, NULL)) { memcpy(w, (const void *)(uintptr_t)b->src, 8 * (size_t)b->n); for (int k = 0; k < b->n; k++) h[k] = (uint32_t)w[k]; }
            else if (!plat_mem_read(b->src, w, 8 * (size_t)b->n)) for (int k = 0; k < b->n; k++) h[k] = (uint32_t)w[k];   // one read for the run (they are in the game's heap; profile p2: 3.4 % in process_vm_readv)
            else for (int k = 0; k < b->n; k++) { uint32_t lo; if (!plat_mem_read(b->src + 8u * k, &lo, 4)) h[k] = lo; }   // a run across an unreadable page: handle by handle (its low half)
        }
        if (b->stage == 8 && (unsigned)b->first <= 256u - b->n) memcpy(d->rt.tex + b->first, h, 8u * b->n);
        if (b->stage >= 0 && b->stage < VKA_NSTAGE && b->first >= 0 && b->first + b->n <= VKA_NTEX) for (int s2 = b->stage; s2 >= 0; s2 = s2 == b->stage ? ms_twin(b->stage) : -1) { memcpy(&d->b.tex[s2][b->first], h, 8 * (size_t)b->n); d->s_tex[s2] = vka_stamp(); }
        break; }
    case OP_BIND_SAMP: { const p_bind_handles *b = a;
        if (b->stage == 8 && (unsigned)b->n <= 32 && (unsigned)b->first < 128) {
            unsigned count = b->n < 128 - b->first ? b->n : 128 - b->first;
            memcpy(d->rt.samp + b->first, b->h, 8u * count); break;
        }
        if (b->stage >= 0 && b->stage < VKA_NSTAGE && b->first >= 0 && b->n >= 0 && b->first + b->n <= 128) for (int s2 = b->stage; s2 >= 0; s2 = s2 == b->stage ? ms_twin(b->stage) : -1) { memcpy(&d->b.samp[s2][b->first], b->h, 8 * (size_t)b->n); d->s_tex[s2] = vka_stamp(); } break; }
    case OP_BIND_IMG: { const p_bind_handles *b = a;
        if (b->stage == 8 && (unsigned)b->n <= 32 && (unsigned)b->first < 8) {
            unsigned count = b->n < 8 - b->first ? b->n : 8 - b->first;
            memcpy(d->rt.img + b->first, b->h, 8u * count); break;
        }
        if (b->stage >= 0 && b->stage < VKA_NSTAGE && b->first >= 0 && b->n >= 0 && b->first + b->n <= 32) for (int s2 = b->stage; s2 >= 0; s2 = s2 == b->stage ? ms_twin(b->stage) : -1) { memcpy(&d->b.img[s2][b->first], b->h, 8 * (size_t)b->n); d->s_tex[s2] = vka_stamp(); } break; }
    case OP_STENCIL: { const p_stencil *b = a;
        for (int f = 0; f < 2; f++) if (b->face & (1 << f)) { if (b->which == 0) d->st_vmask[f] = (uint32_t)b->value_mask; else if (b->which == 1) d->st_wmask[f] = (uint32_t)b->mask; else d->st_ref[f] = (uint32_t)b->ref; }
        break; }
    case OP_POLY_OFFSET: d->po = *(const p_poly_offset *)a; break;
    case OP_VIEWPORTS: if (nvn_apply_viewports(d->vp, d->vp_origin, a)) d->has_vp = 1; break;
    case OP_DEPTH_RANGE: { const p_depth_range *b = a; d->dr[0] = b->n; d->dr[1] = b->f; break; }
    case OP_DEPTH_CLAMP: d->depth_clamp = ((const p_depth_clamp *)a)->on; break;
    case OP_DEPTH_BOUNDS: d->dbnd = *(const p_depth_bounds *)a; break;
    case OP_VP_SWIZZLE: nvn_apply_vp_swizzles(d->vp_sw, a); break;
    case OP_BLEND_COLOR: memcpy(d->blend_color, ((const p_blend_color *)a)->rgba, 16); break;
    case OP_ALPHA_REF: d->alpha_ref = ((const p_alpha_ref *)a)->ref; break;
    case OP_PUSH_CONST: { const p_push_const *b = a; if ((uint32_t)b->offset + b->size <= DMSH_PUSH_SIZE) { memcpy(d->b.push[b->compute ? 1 : 0] + b->offset, b->data, b->size); d->s_push = vka_stamp(); } break; }
    case OP_TF_BIND: { const p_tf_bind *b = a; if (b->index >= 0 && b->index < 4) d->tf[b->index] = *b; break; }   // kept for the captures (vka_tf.c)
    case OP_TF_STATE: { const p_tf_state *b = a; d->tf_on = b->what == 0 || b->what == 3; break; }
    case OP_PRIM_RESTART: d->restart = *(const p_prim_restart *)a; break;
    case OP_PATCH_SIZE: d->patch_size = ((const p_patch_size *)a)->size; break;
    case OP_RAST_DISCARD: d->rast_discard = ((const p_rast_discard *)a)->on; break;
    default: return 0;
    }
    return 1;
}

// ---------- Static buffers: zeros, a write sink, the support buffer, absent vertex inputs' defaults ----------
static vka_span g_zero, g_sink, g_support, g_vdef;   // g_vdef: vka_vdef.h (vin_build); g_zero stays all zero for the unbound descriptors and streams
static int statics(void) {
    static int ok = -1; if (ok >= 0) return ok;
    ok = vka_static(65536, V.ub_align > V.sb_align ? V.ub_align : V.sb_align, &g_zero) && vka_static(65536, V.sb_align, &g_sink) && vka_static(VKA_SUPPORT_SIZE, V.ub_align, &g_support) && vka_static(VKA_VDEF_SIZE, 16, &g_vdef);
    if (ok) { memset(g_zero.ptr, 0, 65536); memset(g_sink.ptr, 0, 65536); vka_support_fill(g_support.ptr, VKA_SUPPORT_SIZE); vka_vdef_fill(g_vdef.ptr); }
    return ok;
}

// ---------- Descriptor sets that do not fit a push (per submission slot) ----------
enum { MAXPOOLS = 64 };   // (a slot's pools are made at its first set that does not fit a push)
static VkDescriptorPool g_dp[VKA_NSLOT][MAXPOOLS]; static int g_ndp[VKA_NSLOT], g_cur_dp[VKA_NSLOT];
void vka_dyn_invalidate(void);
static void drv_memo_reset(void);
static void rp_miss_reset(void);   // g_miss, below: a submission's draws start the render-area miss counts again
static uint64_t g_rp_epoch;
static int g_last_ps = -1;
typedef struct {
    int valid, elig, rast_discard, alpha_act, dw_, bar_pending, ub_n;
    uint32_t alpha_ref, samples, base_inst, env_gen;
    uint64_t rp_epoch, tex_epoch, mem_gen, frame, fence, s_push, vtx_pend_src;
    uint64_t tex_u[5], tex_s[5];
    vka_shader *sh[VKA_NSTAGE];
    int n[VKA_NSTAGE], pool[VKA_NSTAGE];
    uint8_t st_bad[VKA_NSTAGE], uses_b0[VKA_NSTAGE], uses_b2[VKA_NSTAGE], uses_push[VKA_NSTAGE];
    uint64_t s_ssbo[VKA_NSTAGE], s_tex[VKA_NSTAGE];
    vka_res r[VKA_NSTAGE][VKA_STAGE_DESCRIPTORS];
} shd_snap_t;
static shd_snap_t g_shd[2];
static int g_shd_idx, g_early_out;
static uint64_t g_eo_hits, g_eo_miss;
void vka_draw_sub_begin(VkCommandBuffer cb, unsigned slot) {
    g_cb = cb; g_slot = slot % VKA_NSLOT; vka_dyn_invalidate();
    g_rp_epoch++; g_shd[0].valid = 0; g_shd[1].valid = 0; vka_tex_rec_begin_draw(0, 0, 0);
    rp_miss_reset();
    { void vka_mem_rec_thread(void); vka_mem_rec_thread(); }   // the address lookups' cache outside TLS for the recording thread (vka_mem.c)
    drv_memo_reset();   // the last submission's scratch spans go with its fence
    g_prof_all = VKA_ENV("DM_VK_PROF", 0) != 0; g_prof = g_prof_all; g_prof_every = VKA_ENV("DM_VK_PACE_LOG", 5000) > 0 ? VKA_ENV("DM_VK_PACE_PROF", 16) : 0; g_dyn_filter = VKA_ENV("DM_VK_DYN_FILTER", !V.qcom_old); g_pass_keep = VKA_ENV("DM_VK_PASS_KEEP", 1); g_vb_filter = VKA_ENV("DM_VK_VB_FILTER", 1); g_inst_on = VKA_ENV("DM_VK_INSTANCE", 0) == 2 ? 2 : inst_device_ok() ? VKA_ENV("DM_VK_INSTANCE", 0) : 0;   // live: from this submission (2: count runs only, see below)
    g_early_out = VKA_ENV("DM_VK_WK_EARLYOUT", 1) != 0;
    g_vin_skip = VKA_ENV("DM_VK_VIN_SKIP", 1);
    g_vattr_clear = VKA_ENV("DM_VK_VATTR_CLEAR", 1);
    g_pipe_forget_ds = VKA_ENV("DM_VK_PIPE_FORGET_DS", V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY) != 0;
    for (int i = 0; i < g_ndp[g_slot]; i++) vk.vkResetDescriptorPool(V.dev, g_dp[g_slot][i], 0);   // the slot's last submission is done (mtl_sub_begin waited for it)
    if (vka_cb_reset_flags() && g_ndp[g_slot] > 1 && vk.vkDestroyDescriptorPool) {   // DM_VK_CB_RELEASE (vka.h): the pools a large submission added go back to the driver
        for (int i = 1; i < g_ndp[g_slot]; i++) vk.vkDestroyDescriptorPool(V.dev, g_dp[g_slot][i], NULL);
        g_ndp[g_slot] = 1;
    }
    g_cur_dp[g_slot] = 0;
    vka_pso_trim();
    vka_pso_save(0);
    static int ph; VkImageView placeholder(uint8_t dim, int storage);
    if (!ph && statics()) {   // the placeholders are made here, outside any pass (their first use records a clear): for a device without null descriptors, and for sets (set_no_nulls)
        ph = 1; static const uint8_t dims[] = {1, 2, 3, 1 | DMSH_VK_DIM_ARRAY, 3 | DMSH_VK_DIM_ARRAY};
        for (size_t i = 0; i < sizeof dims; i++) for (int c = 0; c < 3; c++) placeholder(dims[i] | (c == 1 ? DMSH_VK_DIM_SINT : c == 2 ? DMSH_VK_DIM_UINT : 0), 0);
    }
}
void vka_draw_slot_release(unsigned slot) {
    if (slot >= VKA_NSLOT) return;
    for (int i = 0; i < g_ndp[slot]; i++) { if (g_dp[slot][i] && vk.vkDestroyDescriptorPool) vk.vkDestroyDescriptorPool(V.dev, g_dp[slot][i], NULL); g_dp[slot][i] = VK_NULL_HANDLE; }
    g_ndp[slot] = g_cur_dp[slot] = 0;
}
VkDescriptorSet vka_draw_set_alloc(VkDescriptorSetLayout l) {
    for (;;) {
        int i = g_cur_dp[g_slot];
        if (i == g_ndp[g_slot]) {
            if (i == MAXPOOLS) { VRED_ONCE("descriptor pools exhausted in one submission"); return VK_NULL_HANDLE; }
            VkDescriptorPoolSize ps[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8192}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2048}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8192},
                                         {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1024}, {VK_DESCRIPTOR_TYPE_SAMPLER, 1024}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024},
                                         {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 256}, {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 256}};
            VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1024, .poolSizeCount = sizeof ps / sizeof *ps, .pPoolSizes = ps};
            if (vk.vkCreateDescriptorPool(V.dev, &pi, NULL, &g_dp[g_slot][i])) { VRED_ONCE("descriptor pool not made"); return VK_NULL_HANDLE; }
            g_ndp[g_slot]++;
        }
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_dp[g_slot][i], .descriptorSetCount = 1, .pSetLayouts = &l};
        VkDescriptorSet s; VkResult r = vk.vkAllocateDescriptorSets(V.dev, &ai, &s);
        if (!r) return s;
        if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) { VRED_ONCE("vkAllocateDescriptorSets %d", r); return VK_NULL_HANDLE; }
        g_cur_dp[g_slot]++;
    }
}

// ---------- The render pass ----------
// Render targets by value (rt_same): each attachment's texture serial (0: none; a texture never initialized has no image, vka_tex_get) and view. Each SET_RT record holds
// a fresh tex_t snapshot (hle_nvn.c nvnCommandBufferSetRenderTargets), so the same targets bound again come in other pointers: comparing pointers ended the pass (and did
// the waiting clears outside it) at every repeated SET_RT (ELDEN RING's parallel command buffers each bind the G-buffer again; Splatoon Raiders' ink map occlusion queries)
typedef struct { uint64_t id; uint8_t has_v; view_t v; } rt_att;
typedef struct { uint8_t n; int has; rt_att c[8], d; } rt_key;
static struct {
    int on, classic; VkRect2D area; uint32_t full_w, full_h, layers, samples; int area_cut;   // classic: begun as a VkRenderPass (DM_VK_CLASSIC_RP); area_cut: the DM_VK_RP_AREA mode that narrowed the area (rp_area_fits checks by it)
    int depth_color;   // slot zero is private to the depth-only driver workaround
    int mask_color;    // the same for a pass without colour targets whose pixel shaders discard
    int fragdepth;     // the depth image has been written by such a pass (vka_img)
    uint8_t omitted;   // duplicate slots left empty until a later draw needs them
    uint32_t ncolor; VkFormat cf[8]; uint8_t ckind[8]; VkFormat df, sf;
    vka_img *cim[8], *dim; uint32_t clv[8], cl0[8]; int nci;   // the colour attachments (DM_VK_NANSCAN) and depth attachment
    VkFormat cwf[8]; uint64_t cts[8];                     // each one's format as the pass writes it (its view's) and its texture's serial (vka_rp_att_fmt)
    rt_key rt;                                           // the targets it was opened for (rt_same): a later SET_RT of the same targets keeps it open
    uint32_t cnl[8], dnl; VkExtent2D cext[8], dext;      // each attachment's layers and level size (clears in the pass must cover what they would outside it)
    int swrite;                                          // a draw of the pass wrote memory (storage buffers or images, raw global stores, a geometry shader's claim)
    int bar_pending;                                     // a game barrier came inside the pass and was taken there (vka_rp_game_barrier): the draws after it are checked (bar_hazard)
    int rt_cont, dread;                                  // SET_RT continued the pass; the planes of its depth / stencil attachment draws of the pass sampled (vka_dsplanes.h)
    int zwrote, swrote;                                  // a clear or draw of the pass wrote depth; one wrote stencil (an operation that changes it: vkds_stencil_writes)
    struct { vka_img *im, *sh; uint32_t lv, l0, nl, bw, bh; vka_span tail; } bc[8]; int nbc;   // block-compressed targets drawn through their shadows (bcrt_attach), copied back at the pass end
    uint32_t tm_pend, tm_seen; uint64_t tm_nd[9]; vka_img *tm_im[9];   // DM_VK_TILE_MEM: stores dropped for a discard still to come; discards met in the pass and the draw count then (bit / index i colour i, 8 depth)
} R;
// Inline uniform updates (OP_UPDATE_UB) that came with a render pass open (DM_VK_UB_DEFER, default 1): Vulkan forbids vkCmdCopyBuffer inside a rendering pass, and ending the
// pass for each update split Splatoon Raiders' 6400x6400 ink-map occlusion-query pass 150-1,550 times a frame (7 inline updates per query). While R.on is open, the updates are
// recorded in g_gw at once (vka_tex_gw_update) and coalesced here: draws in the pass whose uniform buffers overlap UB bind a scratch shadow reconstructed by vka_tex_gw_read, a
// draw whose non-UBO buffers overlap UB (or whose UBO has an uncompleted opaque GPU write) ends the pass first (ub_hazard), and vka_rp_end flushes UB to placed guest RAM
enum { UB_MAX = 256 };
static struct {
    int n, m_valid; uint64_t lo, hi, seq, m_seq, m_addr, m_size; vka_span m_span;
    struct { uint64_t dst, n, cap; uint8_t *data; } e[UB_MAX];
} UB;
static int ub_overlaps(uint64_t addr, uint64_t size) {
    uint64_t b = addr + size;
    if (!UB.n || !size || b <= UB.lo || addr >= UB.hi) return 0;
    for (int i = 0; i < UB.n; i++) if (UB.e[i].dst < b && addr < UB.e[i].dst + UB.e[i].n) return 1;
    return 0;
}
static void ub_apply(uint64_t addr, void *out, size_t size) {
    uint64_t b = addr + size;
    if (!UB.n || !size || b <= UB.lo || addr >= UB.hi) return;
    uint8_t *c = out;
    for (int i = 0; i < UB.n; i++) {
        uint64_t lo = UB.e[i].dst > addr ? UB.e[i].dst : addr, hi = UB.e[i].dst + UB.e[i].n < b ? UB.e[i].dst + UB.e[i].n : b;
        if (lo < hi) memcpy(c + (lo - addr), UB.e[i].data + (lo - UB.e[i].dst), (size_t)(hi - lo));
    }
}
static void vka_stage_barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkAccessFlags srcA, VkPipelineStageFlags dst, VkAccessFlags dstA);
static void ub_flush(void) {
    if (!UB.n) return;
    int n = UB.n; UB.n = 0; UB.m_valid = 0;
    g_rp_epoch++;
    uint64_t last_d = 0, last_n = 0;
    // Finish earlier reads and writes before overwriting placed buffer data.
    vka_barrier_stages(g_cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    vka_rw_pre(g_cb);
    int xb = VKA_ENV("DM_VK_XFER_BAR", vka_xfer_bar_def());
    for (int i = 0; i < n; i++) {
        uint64_t dst = UB.e[i].dst, sz = UB.e[i].n; const uint8_t *data = UB.e[i].data;
        for (int j = 0; j < i; j++) if (UB.e[j].dst < dst + sz && dst < UB.e[j].dst + UB.e[j].n) {
            if (xb) vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
            else vka_barrier_stages(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
            break;
        }
        vka_span s; if (!sz || !vka_scratch(sz, 16, &s)) { VRED_ONCE("inline uniform update at %#llx (%llu bytes): no staging memory, the update is lost", (unsigned long long)dst, (unsigned long long)sz); continue; }
        memcpy(s.ptr, data, (size_t)sz);
        for (uint64_t done = 0; done < sz;) {
            VkBuffer b; VkDeviceSize o; uint64_t k = vka_addr_run_need(dst + done, sz - done, &b, &o, "an inline uniform update");
            if (!k) { VRED_ONCE("inline buffer update at %#llx is not in placed guest RAM", (unsigned long long)(dst + done)); break; }
            VkBufferCopy c = {s.off + done, o, k}; vk.vkCmdCopyBuffer(g_cb, s.buf, b, 1, &c); done += k;
        }
        last_d = dst; last_n = sz;
    }
    if (xb) vka_xfer_barrier(g_cb);
    else vka_barrier_stages(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    if (last_n) vka_rw_point(g_cb, 'u', 0, last_n, last_d);
}
// DM_VK_UB_CARRY (live, default 0): the deferred inline uniform updates are not written at the pass end but carried on, coalesced, until a command that may read guest RAM
// otherwise (a dispatch or transfer: vka_ct_hook, a draw whose other buffers meet them: ub_hazard, a direct update, the submission's end). Draws bind them through scratch
// shadows meanwhile (ubo_desc). Each pass end with updates cost a barrier from the passes into the copy (write after read of the uniform buffer): TotK ~40 a frame, ~10 ms GPU
static int ub_carry(void) { return VKA_ENV("DM_VK_UB_CARRY", 0); }
void vka_ub_carry_flush(void) { if (UB.n && !R.on) ub_flush(); }
void vka_ub_flush(void) {
    if (!R.on && UB.n) {
        vka_disp_settle(g_cb);
        ub_flush();
    }
}
static void inst_close(void);
static void pc_flush(void);
int vka_rp_ub_defer(uint64_t dst, uint64_t n, const void *data) {
    if (!g_cb || !n || n > 65536 || !VKA_ENV("DM_VK_UB_DEFER", 1)) return 0;
    if (!R.on && !VKA_ENV("DM_VK_UB_DEFER_OUTSIDE", 1) && !(ub_carry() >= 2 || (UB.n && ub_carry()))) return 0;   // (DM_VK_UB_CARRY carries them on outside a pass too)
    if (!R.on) pc_flush();   // An earlier deferred attachment clear must run before recording these writes.
    for (uint64_t done = 0; done < n;) {
        VkBuffer b; VkDeviceSize o; uint64_t k = vka_addr_run(dst + done, n - done, &b, &o);
        if (!k) return 0;
        done += k;
    }
    int slot = -1;
    for (int i = UB.n - 1; i >= 0; i--) {
        uint64_t lo = UB.e[i].dst, hi = lo + UB.e[i].n;
        if (lo <= dst && dst + n <= hi) { slot = i; break; }
        if (i == UB.n - 1 && hi == dst) { slot = i; break; }
        if (lo < dst + n && dst < hi) break;
    }
    if (slot >= 0) {
        uint64_t need = (dst - UB.e[slot].dst) + n;
        if (need > UB.e[slot].cap) {
            uint64_t nc = need < 256 ? 256 : need * 2; uint8_t *p = realloc(UB.e[slot].data, (size_t)nc);
            if (!p) return 0;
            UB.e[slot].data = p; UB.e[slot].cap = nc;
        }
        memcpy(UB.e[slot].data + (dst - UB.e[slot].dst), data, (size_t)n);
        if (need > UB.e[slot].n) UB.e[slot].n = need;
    } else {
        if (UB.n == UB_MAX) return 0;
        int i = UB.n;
        if (n > UB.e[i].cap) {
            uint64_t nc = n < 256 ? 256 : n * 2; uint8_t *p = realloc(UB.e[i].data, (size_t)nc);
            if (!p) return 0;
            UB.e[i].data = p; UB.e[i].cap = nc;
        }
        memcpy(UB.e[i].data, data, (size_t)n);
        UB.e[i].dst = dst; UB.e[i].n = n;
        if (!UB.n || dst < UB.lo) UB.lo = dst;
        UB.n++;
    }
    if (dst + n > UB.hi) UB.hi = dst + n;
    UB.seq++; UB.m_valid = 0;
    vka_tex_gw_update(dst, n, data);
    { void inst_reset_on_ub(void); inst_reset_on_ub(); }
    return 1;
}
// Clears waiting for the pass of their targets (vka_rp_clear), in order: the next draw over the same targets opens its pass with them (loadOp CLEAR, or vkCmdClearAttachments),
// anything else does them outside a pass first (pc_flush), as before
enum { NPC = 16 };
static struct { int n, rt_cont; rt_key rt; vka_pclear c[NPC]; } PC;   // rt_cont: a SET_RT of the same targets came while they waited (the pass opening with them takes it)
static rt_key g_pe_fl; static uint64_t g_pe_fl_fr = ~0ull;   // the targets whose waiting clears pc_flush last did outside a pass, and the frame (DM_VK_PASS_EVERY_KEY)
static void pc_flush(void) { int n = PC.n; PC.n = 0; PC.rt_cont = 0; if (n) { g_pe_fl = PC.rt; g_pe_fl_fr = vka_frame(); } for (int i = 0; i < n; i++) vka_clear_outside(&PC.c[i]); }
// The same targets: the same textures and the same views of them (field by field: the records' padding is not compared)
static int view_same(const view_t *a, const view_t *b) {
    return a->set_levels == b->set_levels && a->set_layers == b->set_layers && a->set_format == b->set_format && (!a->set_levels || (a->base_level == b->base_level && a->nlevels == b->nlevels)) &&
           (!a->set_layers || (a->min_layer == b->min_layer && a->nlayers == b->nlayers)) && (!a->set_format || a->format == b->format);
}
static rt_att rt_att_of(const tex_t *t, const view_t *v, int has_v) {
    rt_att a = {t ? t->serial : 0, 0, {0}};
    if (a.id && has_v) { a.has_v = 1; a.v = *v; }
    return a;
}
static rt_key rt_key_of(const p_set_rt *rt, int has_rt) {
    rt_key k; memset(&k, 0, sizeof k);
    if (!(k.has = has_rt)) return k;
    k.n = (uint8_t)(rt->n < 0 ? 0 : rt->n > 8 ? 8 : rt->n); k.d = rt_att_of(rt->depth, &rt->dview, rt->has_dview);
    for (int i = 0; i < k.n; i++) k.c[i] = rt_att_of(rt->color[i], &rt->cview[i], rt->has_cview[i]);
    return k;
}
static int att_same(const rt_att *a, const rt_att *b) { return a->id == b->id && a->has_v == b->has_v && (!a->has_v || view_same(&a->v, &b->v)); }
static int rt_key_same(const rt_key *a, const rt_key *b) {
    if (a->has != b->has || a->n != b->n || !att_same(&a->d, &b->d)) return 0;
    for (int i = 0; i < a->n; i++) if (!att_same(&a->c[i], &b->c[i])) return 0;
    return 1;
}
static int rt_same(const p_set_rt *rt, int has_rt, const rt_key *k) { rt_key a = rt_key_of(rt, has_rt); return rt_key_same(&a, k); }
// ---------- Time-sliced passes (DM_VK_PASS_EVERY_KEY) ----------
// DM_VK_PASS_EVERY_KEY=<hex pixel shader key>:<n>[:<phase>][@<w>x<h>][,...] (live, default empty; @: only passes of that target size, for a key also drawn elsewhere): a render pass whose first draw uses that pixel shader is left out whole (its waiting
// clears, load / store, draws) unless the key runs this frame; its targets keep what they last held, untouched, so their layouts and barriers stay as tracked. As
// DM_VK_DISPATCH_EVERY_KEY for draws: slowly changing side results (environment cube and its mip chain, probes). One decision per key a frame, so a chain of passes with one
// key runs or rests together. Without a phase it runs when it last ran n or more frames ago (a pass the game itself draws only every few frames, Ocarina's cube chain one
// frame in 8, is not left out for good); with one, in frames where frame % n == phase (keys spread over frames for an even frame time), and after 2n frames regardless.
// It also runs when its first pass's targets are not those of its last run (another texture, a pooled target), and after another key's pass began over those targets.
// shortcut: the left-out pass ends at a draw over other targets or a new frame; a different pass right after it over the same targets would be left out too
// Across frames the targets are compared by value (pe_id: each texture's storage address, size and format, else its serial, and its view), never by the p_set_rt's
// pointers: those name snapshots inside the game's command record (nvn_obj.h nvn_snap_fields), which the game records over every frame. Before 2026-12-04 rt0 kept those
// pointers, so every frame compared stale memory and every key ran every frame ("ran 300 of 300 frames, skipped 0 passes, 300 runs for new or overwritten targets",
// kennzahlen/logs/0400486024DEC000-20261130-142359.log, all four Ocarina keys): the switch never left anything out. A render pass of another key whose targets' storage
// overlaps the key's targets' storage (a transient target aliased by another texture, any size) marks them overwritten. shortcut: writes by compute, copies and passes without a draw are not seen
enum { PE_N = 8 };
typedef struct { int n; uint64_t c[8], d; uint8_t hc[8], hd; view_t cv[8], dv; uint64_t lo[9], hi[9]; } pe_id;   // targets by value (kept across frames); lo..hi: storage
static uint64_t pe_tex_id(const tex_t *t) {   // storage, size and format; the serial when the storage is not known; 0 = no texture
    if (!t) return 0;
    if (!t->mem) return t->serial ? t->serial ^ UINT64_C(0x8000000000000000) : 1;
    uint64_t h = (uint64_t)(uintptr_t)t->mem;
    h = h * UINT64_C(0x9e3779b97f4a7c15) ^ ((uint64_t)t->d.width << 32 | t->d.height); h = h * UINT64_C(0x9e3779b97f4a7c15) ^ (uint64_t)(uint32_t)t->d.format;
    return h | 2;
}
static void pe_id_of(pe_id *o, const p_set_rt *rt) {
    memset(o, 0, sizeof *o); o->n = rt->n < 8 ? rt->n : 8;
    for (int i = 0; i < o->n; i++) { o->c[i] = pe_tex_id(rt->color[i]); o->hc[i] = rt->color[i] && rt->has_cview[i]; if (o->hc[i]) o->cv[i] = rt->cview[i]; }
    o->d = pe_tex_id(rt->depth); o->hd = rt->depth && rt->has_dview; if (o->hd) o->dv = rt->dview;
    for (int i = 0; i < 9; i++) { const tex_t *t = i < 8 ? (i < o->n ? rt->color[i] : NULL) : rt->depth;
        if (t && t->mem) { o->lo[i] = (uint64_t)(uintptr_t)t->mem; o->hi[i] = o->lo[i] + (t->L.size ? t->L.size : 1); } }
}
static int pe_overlap(const pe_id *a, const pe_id *b) {   // some target storage of a overlaps some of b
    for (int i = 0; i < 9; i++) for (int j = 0; a->hi[i] && j < 9; j++) if (b->hi[j] && a->lo[i] < b->hi[j] && b->lo[j] < a->hi[i]) return 1;
    return 0;
}
static int pe_id_same(const pe_id *a, const pe_id *b) {
    if (a->n != b->n || a->d != b->d || a->hd != b->hd || (a->hd && !view_same(&a->dv, &b->dv))) return 0;
    for (int i = 0; i < a->n; i++) if (a->c[i] != b->c[i] || a->hc[i] != b->hc[i] || (a->hc[i] && !view_same(&a->cv[i], &b->cv[i]))) return 0;
    return 1;
}
static struct { int on, ki; rt_key rt; uint64_t fr; } PE;   // the pass being left out (this frame only)
// Each key keeps up to PE_S target sets of its first pass, each with its own last run (2026-12-04: Ocarina's 128x128 probe and its mip chain change targets every frame,
// ping-pong or rotating, so one remembered set made every frame "other targets": ran 300 of 300, skipped 0, nebel12 C-passevery.log). n now counts per set: a set runs
// when it last ran n or more frames ago, so a pair used in turn needs n 4 to run each every 4th frame (half as often as the game). Log adds "sets k"
enum { PE_S = 8 };
typedef struct { pe_id id; uint64_t last; int dirty; } pe_set;
static struct { uint64_t key, dfr; int run, ns, rr; pe_set s[PE_S]; unsigned ran, frames, passes, draws, fresh, f_first, f_dirty, f_other; } PEK[PE_N];
static int pe_skip(const p_set_rt *rt, int has_rt, uint64_t key) {   // 1 = this draw is not drawn (its pass is left out)
    uint64_t f = vka_frame();
    if (PE.on && (PE.fr != f || !rt_same(rt, has_rt, &PE.rt))) PE.on = 0;
    if (PE.on) { PEK[PE.ki].draws++; return 1; }
    const char *s = VKA_ENV_STR("DM_VK_PASS_EVERY_KEY");
    if (!s || !*s || !has_rt || !key || (R.on && rt_same(rt, has_rt, &R.rt))) return 0;   // only the first draw of a pass decides
    pe_id id; pe_id_of(&id, rt);
    for (int j = 0; j < PE_N && PEK[j].key; j++) if (PEK[j].key != key)
        for (int t = 0; t < PEK[j].ns; t++) if (pe_id_same(&id, &PEK[j].s[t].id) || pe_overlap(&id, &PEK[j].s[t].id)) PEK[j].s[t].dirty = 1;   // another pass writes those targets
    unsigned long n = 0; long ph = -1;
    for (const char *p = s; p && *p;) { char *e; unsigned long long k = strtoull(p, &e, 16); if (e == p) break; unsigned long m = *e == ':' ? strtoul(e + 1, &e, 10) : 2;
        long q = *e == ':' ? strtol(e + 1, &e, 10) : -1;
        unsigned long sw = 0, sh = 0; if (*e == '@') { sw = strtoul(e + 1, &e, 10); if (*e == 'x') sh = strtoul(e + 1, &e, 10); }   // @WxH: only passes of that size (the first colour target's, else depth's)
        const tex_t *t0 = rt->n && rt->color[0] ? rt->color[0] : rt->depth;
        if (k == key && (!sw || (t0 && t0->d.width == sw && t0->d.height == sh))) { n = m; ph = q; break; } p = *e == ',' ? e + 1 : e; }
    if (n < 2) return 0;
    int i = 0;
    while (i < PE_N && PEK[i].key && PEK[i].key != key) i++;
    if (i == PE_N) return 0;
    if (PEK[i].key != key) { memset(&PEK[i], 0, sizeof PEK[i]); PEK[i].key = key; PEK[i].dfr = ~0ull; }
    if (PEK[i].dfr != f) {   // one decision a frame (pe_stats clearing the counts mid-frame does not decide again)
        PEK[i].dfr = f; PEK[i].frames++;
        int t = 0; while (t < PEK[i].ns && !pe_id_same(&id, &PEK[i].s[t].id)) t++;
        int first = !PEK[i].ns, other = !first && t == PEK[i].ns, dirty = t < PEK[i].ns && PEK[i].s[t].dirty, fresh = first || dirty || other;
        if (t == PEK[i].ns) { if (PEK[i].ns < PE_S) PEK[i].ns++; else t = PEK[i].rr++ % PE_S; PEK[i].s[t].id = id; }   // a new set (the oldest slot in turn when full)
        pe_set *st = &PEK[i].s[t];
        PEK[i].run = fresh || (ph < 0 ? f - st->last >= n : (long)(f % n) == ph % (long)n || f - st->last >= 2 * n);
        if (PEK[i].run) { st->last = f; st->dirty = 0; PEK[i].ran++; PEK[i].fresh += fresh;
                          PEK[i].f_first += first; PEK[i].f_dirty += dirty; PEK[i].f_other += other; }
    }
    if (PEK[i].run) return 0;
    if (g_pe_fl_fr == f && rt_same(rt, 1, &g_pe_fl)) return 0;   // its clears were already done outside a pass: left out now, the targets would stay cleared
    if (PC.n && rt_same(rt, 1, &PC.rt)) PC.n = 0;   // its waiting clears go with it
    PE.on = 1; PE.ki = i; PE.rt = rt_key_of(rt, 1); PE.fr = f; PEK[i].passes++; PEK[i].draws++;
    return 1;
}
static void pe_stats(void) {
    for (int i = 0; i < PE_N && PEK[i].key; i++) {
        if (PEK[i].frames) VLOG("pass every: %016llx ran %u of %u frames, skipped %u passes (%u draws), %u runs for new or overwritten targets (first %u, overwritten %u, new target sets %u), sets %d",
                                (unsigned long long)PEK[i].key, PEK[i].ran, PEK[i].frames, PEK[i].passes, PEK[i].draws, PEK[i].fresh, PEK[i].f_first, PEK[i].f_dirty, PEK[i].f_other, PEK[i].ns);
        PEK[i].ran = PEK[i].frames = PEK[i].passes = PEK[i].draws = PEK[i].fresh = PEK[i].f_first = PEK[i].f_dirty = PEK[i].f_other = 0;
    }
}
// ---------- Classic render passes (DM_VK_CLASSIC_RP) ----------
// The game's passes as VkRenderPass objects begun with an imageless VkFramebuffer instead of dynamic rendering. Qualcomm's driver (Adreno 740, 512.863) spends 13 us of
// CPU in a vkCmdBeginRendering + vkCmdEndRendering pair at the least and ~40 us in Donkey Kong Bananza's level (a quarter of the encoder thread, with ~110 passes a frame);
// a render pass with an imageless framebuffer takes ~1.5 us (a Vulkan micro-benchmark on the same device). Render passes and framebuffers are made once per shape and kept (by targets' formats,
// loads and clears; by each attachment's image flags, usage, size and view formats); every attachment stays in GENERAL as before. Pipelines are made against a render
// pass of the same formats (vka_rp_compat: Vulkan's compatibility ignores loads and clears); graphics pipeline libraries take the same render pass (vka_pso.c gpl_link). Restart only
int vka_classic_rp(void) {   // decided once, after the device is made (V.imageless): pipelines and passes must agree for the whole run
    static int on = -1;
    if (on < 0 && V.dev) { const char *e = getenv("DM_VK_CLASSIC_RP"); int want = e && atoi(e) != 0; on = want && V.imageless;
        if (on) VLOG("classic render passes (DM_VK_CLASSIC_RP)"); else if (want) VRED("classic render passes (DM_VK_CLASSIC_RP) need imagelessFramebuffer, which this device lacks: dynamic rendering"); }
    return on > 0;
}
typedef struct { VkFormat cf[8]; uint32_t n; VkFormat ds; uint32_t d, s, samples, clear, dont_care, store_dc; } rpkey;   // clear / dont_care / store_dc: bit i colour i, bit 8 depth, bit 9 stencil
_Static_assert(sizeof(rpkey) <= VKRL_KEYMAX, "rpkey fits the render pass list's key");
// Every shape's render pass is kept for the run (the pipelines made against it hold no reference, but each pass begun with it does until its fence): the list grows, so a
// shape past any cap never makes a new VkRenderPass per pass (the 256-entry array this was did, and leaked one at each). Passes and pipelines take separate objects of
// the same shape (vka_rplist.h: use VKRL_PASS or VKRL_PIPE), so a render pass the driver was given in a pipeline create it refused is never begun; DM_VK_RP_SHARED=1
// (read once) gives pipelines the passes' objects, as before 2026-11-21 (the A/B for Qualcomm's crash in vkCmdBeginRenderPass after refused pipelines)
static vkrl g_rpl; static pthread_mutex_t g_rpmu = PTHREAD_MUTEX_INITIALIZER;
static VkRenderPass rp_obtain(const rpkey *k, int use) {
    pthread_mutex_lock(&g_rpmu);
    VkRenderPass have = (VkRenderPass)vkrl_find(&g_rpl, use, k, sizeof *k);
    if (have) { pthread_mutex_unlock(&g_rpmu); return have; }
    VkAttachmentDescription at[9]; VkAttachmentReference cr[8], dr; uint32_t na = 0;
    VkSampleCountFlagBits sc = (VkSampleCountFlagBits)(k->samples ? k->samples : 1);
    for (uint32_t i = 0; i < k->n; i++) {
        if (k->cf[i] == VK_FORMAT_UNDEFINED) { cr[i] = (VkAttachmentReference){VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL}; continue; }
        VkAttachmentLoadOp lo = k->clear >> i & 1 ? VK_ATTACHMENT_LOAD_OP_CLEAR : k->dont_care >> i & 1 ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD;
        VkAttachmentStoreOp so = k->store_dc >> i & 1 ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
        at[na] = (VkAttachmentDescription){0, k->cf[i], sc, lo, so,
                                           VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
        cr[i] = (VkAttachmentReference){na++, VK_IMAGE_LAYOUT_GENERAL};
    }
    if (k->ds) {
        VkAttachmentStoreOp dso = k->d && (k->store_dc >> 8 & 1) ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
        VkAttachmentStoreOp sso = k->s && (k->store_dc >> 9 & 1) ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
        at[na] = (VkAttachmentDescription){0, k->ds, sc, k->d && (k->clear >> 8 & 1) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, dso,
                                           k->s && (k->clear >> 9 & 1) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, sso, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
        dr = (VkAttachmentReference){na++, VK_IMAGE_LAYOUT_GENERAL};
    }
    VkSubpassDescription sd = {0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, k->n, cr, NULL, k->ds ? &dr : NULL, 0, NULL};
    VkRenderPassCreateInfo ci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = na, .pAttachments = at, .subpassCount = 1, .pSubpasses = &sd};
    VkRenderPass r = VK_NULL_HANDLE; VkResult e = vk.vkCreateRenderPass(V.dev, &ci, NULL, &r);
    if (e) { VRED_ONCE("vkCreateRenderPass %d", e); r = VK_NULL_HANDLE; }
    else {
        if (!vkrl_add(&g_rpl, use, k, sizeof *k, (uint64_t)r)) VRED_ONCE("render pass list: out of memory");
        if ((g_rpl.n & (g_rpl.n - 1)) == 0 && g_rpl.n >= 256) VLOG("classic render passes: %d shapes", g_rpl.n);
    }
    pthread_mutex_unlock(&g_rpmu);
    return r;
}
VkRenderPass vka_rp_compat(const VkFormat *cf, uint32_t n, VkFormat df, VkFormat sf, uint32_t samples) {
    static int shared = -1; if (shared < 0) shared = VKA_ENV("DM_VK_RP_SHARED", 0) != 0;
    rpkey k; memset(&k, 0, sizeof k);
    if (n > 8) n = 8; memcpy(k.cf, cf, n * sizeof *cf); k.n = n; k.ds = df ? df : sf; k.d = df != 0; k.s = sf != 0; k.samples = samples ? samples : 1;
    return rp_obtain(&k, shared ? VKRL_PASS : VKRL_PIPE);
}
// The driver refused a whole graphics pipeline made against rp (vka_pso.c full_pipeline): rp is retired for later pipelines of its shape (vka_rplist.h). One line per
// render pass, the first 16
void vka_rp_refused(VkRenderPass rp, VkResult r) {
    if (!rp) return;
    pthread_mutex_lock(&g_rpmu);
    int first = vkrl_refused(&g_rpl, (uint64_t)rp); vkrl_ent *x = vkrl_of(&g_rpl, (uint64_t)rp); int pipe = x && x->use == VKRL_PIPE; uint32_t nref = g_rpl.refused, nret = g_rpl.retired;
    pthread_mutex_unlock(&g_rpmu);
    static _Atomic int n;
    if (first && atomic_fetch_add(&n, 1) < 16)
        VLOG("classic render passes: a pipeline made against render pass %#llx was refused (%d): %s (%u refusals, %u render passes retired so far)", (unsigned long long)(uint64_t)rp, r,
             pipe ? "that render pass is no longer given to pipelines (passes never begin it)" : "passes begin that render pass (DM_VK_RP_SHARED=1)", nref, nret);
}
// For the crash report (vka_enc.c crash_note, in the signal handler: no lock, read only): what the list knows of a render pass the encoder was beginning
void vka_rp_crash_note(uint64_t rp) {
    const vkrl_ent *x = NULL;
    for (int i = 0; i < g_rpl.n; i++) if (g_rpl.e[i].rp == rp) { x = &g_rpl.e[i]; break; }
    if (!x) { fprintf(stderr, "[dm] fault render pass: %#llx is not in the classic render pass list (%d)\n", (unsigned long long)rp, g_rpl.n); return; }
    const rpkey *k = (const rpkey *)x->key;
    fprintf(stderr, "[dm] fault render pass: %#llx, %s object, %u colour (%d %d %d %d), depth/stencil %d, samples %u, clears %#x; pipelines refused against it %u; in the run %u refused, %u retired\n",
            (unsigned long long)rp, x->use == VKRL_PIPE ? "pipeline" : "pass", k->n, k->cf[0], k->cf[1], k->cf[2], k->cf[3], k->ds, k->samples, k->clear, x->refused, g_rpl.refused, g_rpl.retired);
}
typedef struct { VkImageCreateFlags fl; VkImageUsageFlags u; uint32_t w, h, nl, nvf; VkFormat vf[6]; } fbatt;
typedef struct { VkRenderPass rp; uint32_t w, h, layers, na; fbatt a[9]; } fbkey;
// Imageless framebuffers by shape, kept for the run (they name no image, so an image's end does not end them). An open-addressed table that doubles at half full: with
// classic passes on, every pipeline is made against a VkRenderPass, so a pass that fell back to dynamic rendering for want of a framebuffer would draw with pipelines
// it is not compatible with
typedef struct { fbkey k; VkFramebuffer fb; uint64_t h; int used; } fbent;
static fbent *g_fbc; static uint32_t g_fbcap, g_fbn;
static uint64_t fb_hash(const fbkey *k) { uint64_t h = 1469598103934665603ull; const uint8_t *p = (const uint8_t *)k; for (size_t i = 0; i < sizeof *k; i++) { h ^= p[i]; h *= 1099511628211ull; } return h; }
static int fb_grow(void) {
    uint32_t nc = g_fbcap ? 2 * g_fbcap : 1024; fbent *n = calloc(nc, sizeof *n);
    if (!n) return 0;
    for (uint32_t i = 0; i < g_fbcap; i++) if (g_fbc[i].used) { uint32_t j = (uint32_t)g_fbc[i].h & (nc - 1); while (n[j].used) j = (j + 1) & (nc - 1); n[j] = g_fbc[i]; }
    free(g_fbc); g_fbc = n; g_fbcap = nc;
    if (nc > 1024) VLOG("classic render passes: framebuffer table %u entries", nc);
    return 1;
}
static VkFramebuffer fb_obtain(const fbkey *k) {   // (the recording thread only)
    if (2 * (g_fbn + 1) > g_fbcap && !fb_grow()) { VRED_ONCE("framebuffer table: out of memory"); return VK_NULL_HANDLE; }
    uint64_t h = fb_hash(k); uint32_t i = (uint32_t)h & (g_fbcap - 1);
    for (; g_fbc[i].used; i = (i + 1) & (g_fbcap - 1)) if (g_fbc[i].h == h && !memcmp(&g_fbc[i].k, k, sizeof *k)) return g_fbc[i].fb;
    VkFramebufferAttachmentImageInfo ai[9];
    for (uint32_t a = 0; a < k->na; a++) ai[a] = (VkFramebufferAttachmentImageInfo){VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENT_IMAGE_INFO, NULL, k->a[a].fl, k->a[a].u, k->a[a].w, k->a[a].h, k->a[a].nl, k->a[a].nvf, k->a[a].vf};
    VkFramebufferAttachmentsCreateInfo fa = {VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENTS_CREATE_INFO, NULL, k->na, ai};
    VkFramebufferCreateInfo ci = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .pNext = &fa, .flags = VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT, .renderPass = k->rp, .attachmentCount = k->na,
                                  .width = k->w, .height = k->h, .layers = k->layers};
    VkFramebuffer fb = VK_NULL_HANDLE; VkResult e = vk.vkCreateFramebuffer(V.dev, &ci, NULL, &fb);
    if (e) { VRED_ONCE("vkCreateFramebuffer %d", e); return VK_NULL_HANDLE; }
    g_fbc[i].k = *k; g_fbc[i].h = h; g_fbc[i].fb = fb; g_fbc[i].used = 1; g_fbn++;
    return fb;
}
static fbatt fb_att(const vka_img *im, uint32_t lv, uint32_t nl, VkFormat view) {
    fbatt a; memset(&a, 0, sizeof a);
    a.fl = im->cflags; a.u = im->usage; if (view != im->f.vk && (a.u & VK_IMAGE_USAGE_STORAGE_BIT)) a.u &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT;   // (as vka_view restricts an sRGB view)
    a.w = im->w >> lv ? im->w >> lv : 1; a.h = im->h >> lv ? im->h >> lv : 1; a.nl = nl;
    if (im->nvf) { a.nvf = im->nvf; memcpy(a.vf, im->vf, sizeof a.vf); } else { a.nvf = 1; a.vf[0] = view; }
    return a;
}
static void bcrt_flush(void);   // block-compressed render targets (below)
// DM_VK_PARTLOG: the depth state of the draws into a depth target in the part in progress, logged with the part's end (vka_rp_zstats); DM_VK_ZLOG=1 also logs each draw of a
// depth pass of at least DM_VK_ZLOG_MIN (default 4096) pixels a side and each such pass's begin and end (up to DM_VK_ZLOG_LINES lines, default 30000). For the Turnip LRZ hang
// (docs/reference/rendering.md "Turnip hangs in the first 3D frame of a cold run"): Turnip's LRZ is invalidated for the rest of a pass by a depth compare direction change
// and by depth writes with ALWAYS / NOT_EQUAL, and is affected by clears inside the pass, stencil, depth bias and discard
static struct { uint32_t nd, nt, nw, op[8], flips, naw, ns, nb, nrd, ncl, npb, nlc, nbk, nts; } g_zs;
static int g_zdir, g_zlog_pass; static uint32_t g_zlog_n, g_zpart_d;
// DM_VK_RT_LOG=<w>x<h> (diagnostic, live): every render pass whose render area is that size logs its begin (`rt log pass`: targets, load ops, clear values) and each
// draw in it (`rt log draw`: shaders, primitive, counts, indirect, raster / depth / stencil state, colour masks, blend, alpha test, viewport, scissor); draws a render
// condition skips into targets of that size (`rt log draw … skipped by a render condition`, vka_exec.c) and draws that end early (empty scissor, both faces culled). To
// see why a small pass (Ocarina of Time's 213x120 light-volume tiles) leaves its target as cleared. DM_VK_RT_LOG_LINES (live, default 400): lines in a run, only logged ones count
static uint32_t g_rtl_gen = UINT32_MAX, g_rtl_w, g_rtl_h, g_rtl_d; static int g_rtl_pass; static _Atomic int g_rtl_lines;
static int rtl_size(uint32_t w, uint32_t h) {
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != g_rtl_gen) { g_rtl_gen = g; g_rtl_w = g_rtl_h = 0; char b[64]; unsigned a, c; if (vka_env_str("DM_VK_RT_LOG", b, sizeof b) && sscanf(b, "%ux%u", &a, &c) == 2) { g_rtl_w = a; g_rtl_h = c; } }
    return g_rtl_w && w == g_rtl_w && h == g_rtl_h;
}
static int rtl_room(void) { int lim = VKA_ENV("DM_VK_RT_LOG_LINES", 400), n = atomic_load(&g_rtl_lines); while (n < lim) if (atomic_compare_exchange_weak(&g_rtl_lines, &n, n + 1)) return 1; return 0; }
static uint64_t key_of(const prog_t *p, int st) { vka_progsh ps; return p && vka_prog_shaders(p, &ps) && ps.sh[st] ? ps.sh[st]->key : 0; }   // DM_VK_RT_LOG
// A draw the replay does not record into a DM_VK_RT_LOG pass: why, with the bound programs' keys (vka_exec.c for render conditions)
void vka_rtlog_skip(const p_set_rt *rt, int has_rt, const vka_dstate *d, const char *why) {
    if (!has_rt || !rt) return;
    const tex_t *t = rt->n > 0 && rt->color[0] ? rt->color[0] : rt->depth; if (!t) return;
    if (!rtl_size(t->d.width, t->d.height) || !rtl_room()) return;
    uint64_t vka_frame(void);
    VLOG("rt log draw: frame %llu into %ux%u (colour 0 serial %llu): vertex %016llx mesh %016llx fragment %016llx %s", (unsigned long long)vka_frame(), t->d.width, t->d.height,
         (unsigned long long)t->serial, (unsigned long long)key_of(d->bst[0], 0), (unsigned long long)key_of(d->bst[7], 7), (unsigned long long)key_of(d->bst[1], 1), why);
}
static int zlog_room(void) { static int lim = -1; if (lim < 0) lim = VKA_ENV("DM_VK_ZLOG_LINES", 30000); return g_zlog_n < (uint32_t)lim && (g_zlog_n++, 1); }
void vka_rp_zstats(char *b, size_t n) {
    size_t k = (size_t)snprintf(b, n, "; depth draws %u: test %u write %u ops", g_zs.nd, g_zs.nt, g_zs.nw);
    for (int i = 0; i < 8 && k < n; i++) if (g_zs.op[i]) k += (size_t)snprintf(b + k, n - k, " %d:%u", i, g_zs.op[i]);
    if (k < n) snprintf(b + k, n - k, ", direction flips %u, writes with ALWAYS/NOT_EQUAL %u, stencil %u, bias %u, discard %u, clears in a pass %u, passes begun %u (%u with a depth clear), game barriers kept %u, timestamps in a pass %u",
                        g_zs.flips, g_zs.naw, g_zs.ns, g_zs.nb, g_zs.nrd, g_zs.ncl, g_zs.npb, g_zs.nlc, g_zs.nbk, g_zs.nts);
    memset(&g_zs, 0, sizeof g_zs); g_zpart_d = 0;
}
void vka_rp_note_ts(void) { if (R.on && R.df) g_zs.nts++; if (g_zlog_pass && zlog_room()) VLOG("zlog timestamp inside pass %llu", (unsigned long long)vka_n_rp); }
// Game barriers (OP_BARRIER) that came with a pass open: taken inside it (DM_VK_BAR_KEEP), ended it at once, ended it later at a draw that needed it (bar_hazard)
static uint64_t g_bar_in, g_bar_kept, g_bar_late;
int vka_rp_on(void) { return R.on; }
// Passes reopened over the targets of the pass just ended, by the site that ended it (file and line; "op" and the op that vka_state_op does not take in a pass): logged
// with the barrier counts (vka_rp_bar_stats). On a tiler each such end is a store, a full barrier and a load of every attachment
enum { NWHY = 24 };
// Pass merge (DM_VK_PM_CLEAR, DM_VK_PM_DISPATCH): the census (vka_rp_bar_stats) and the dispatches kept while a pass is open (pmd_flush)
static struct { uint64_t clears, dropped, moved, haz, n_rp0; } g_pmc;
enum { PMD_N = 8, PMD_W = 64 };
static struct { int n, nw, busy; struct { vka_dstate d; p_dispatch dp; } q[PMD_N]; struct { uint64_t a, n; vka_img *im; } w[PMD_W]; } g_pmd;
static void pmd_flush(void);
static int pmd_hazard(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], int mesh, const p_draw *dw, const p_draw_idx *di);
static struct { const char *f; int l; uint32_t n; } g_why[NWHY]; static const char *g_end_f; static int g_end_l;
static VkPipelineStageFlags g_vtx_pend_src; static VkAccessFlags g_vtx_pend_acc;
static vka_img *g_pend_im[64]; static int g_npend_im;
void vka_rp_synced(void) { g_vtx_pend_src = 0; g_vtx_pend_acc = 0; g_npend_im = 0; }
static void pend_im_add(vka_img *im) {
    if (!im || g_npend_im < 0) return;
    for (int i = 0; i < g_npend_im; i++) if (g_pend_im[i] == im) return;
    if (g_npend_im < 64) g_pend_im[g_npend_im++] = im; else g_npend_im = -1;
}
static int pend_im_has(const vka_img *im) {
    if (!im) return 0;
    if (g_npend_im < 0) return 1;
    for (int i = 0; i < g_npend_im; i++) if (g_pend_im[i] == im) return 1;
    return 0;
}
static void vka_stage_barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkAccessFlags srcA, VkPipelineStageFlags dst, VkAccessFlags dstA) {
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, srcA, dstA};
    vk.vkCmdPipelineBarrier(cb, src, dst, 0, 1, &mb, 0, NULL, 0, NULL);
}

int vka_xfer_bar_def(void) { return V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY; }

static VkCommandBuffer g_xb_cb;
static int g_xb_gfx, g_xb_comp, g_xb_any;
static uint64_t g_xb_def, g_xb_gfx_n, g_xb_comp_n, g_xb_xfer_n;

void vka_xfer_barrier(VkCommandBuffer cb) {
    if (VKA_ENV("DM_VK_XFER_BAR", vka_xfer_bar_def()) >= 2) {
        g_xb_cb = cb; g_xb_gfx = 1; g_xb_comp = 1; g_xb_any = 1; g_xb_def++;
        return;
    }
    vka_stage_barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
}

void vka_xfer_flush(VkCommandBuffer cb, int kind) {
    if (kind == 3) {
        if (cb == g_xb_cb) { g_xb_cb = VK_NULL_HANDLE; g_xb_gfx = g_xb_comp = g_xb_any = 0; }
        return;
    }
    if (!cb || cb != g_xb_cb) return;
    if (kind == 0 && g_xb_gfx) {
        g_xb_gfx = 0; g_xb_any = 0; g_xb_gfx_n++;
        vka_stage_barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
                          VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    } else if (kind == 1 && g_xb_comp) {
        g_xb_comp = 0; g_xb_any = 0; g_xb_comp_n++;
        vka_stage_barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                          VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    } else if (kind == 2 && g_xb_any) {
        g_xb_any = 0; g_xb_xfer_n++;
        vka_stage_barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    }
}
// ---------- Deferred pass barrier (DM_VK_PASS_BAR=4, live) ----------
// The pass-end barrier of DM_VK_PASS_BAR=2 is not made at the pass end: the pass's targets (image, levels, layers, guest storage) go into a set W, the levels / layers
// the draws since sample into R, and the barrier is made, once for all of them, before the first command that may depend on them: a draw sampling a part of W (or reading
// through the pool, a buffer texture or storage), a pass whose targets meet W (write after write) or R (write after read), and any command other than the draw path's next
// pass (vka_def_hook from every vkCmd* entry of vka_enc.c that records outside a pass: copies, clears, dispatches, barriers, other passes, the submission's end barrier).
// Tears of the Kingdom's 9-frame spike (2026-11-18, Pixel 10 Pro XL): ~130 passes into the 6 faces of cube maps' levels 64x64 .. 8x8, each with a barrier of its own
// (~0.35 ms each on PowerVR): 76 ms GPU; with none (PASS_BAR=0) 20 ms, but it flickered (the next level reads the one before). Layout GENERAL throughout: memory barriers suffice
typedef struct { VkImage vi; const uint8_t *mem; uint64_t bytes; uint32_t lv0, nlv, l0, nl; } dsub;
enum { NDEF = 256 };
static struct { dsub w[NDEF], r[NDEF]; int nw, nr, ow, orr, allow, w_pool; VkPipelineStageFlags src; VkAccessFlags srcA; uint64_t made, kept; } g_def;
// DM_VK_MIN_VERTS_SCENE (vka_draw): set at each pass begin, 1 in the scene pass (one B10G11R11 colour + D32 depth of the same size, at least 256 wide, as dfog_pass_end)
static int g_mvs_scene; static long long g_mvs_skip, g_mvs_passes; static uint64_t g_mvs_frame;
// DM_VK_MIN_VERTS_SCENE's dropped draws by shader pair, for the log (the pairs to keep with DM_VK_MIN_VERTS_KEEP: Ocarina's far trees went with n=150, 2026-12-04)
typedef struct { uint64_t vs, fs; long long n, nv; } mvs_pair;
static mvs_pair g_mvs_pr[48]; static int g_mvs_npr;
static void mvs_note(uint64_t vs, uint64_t fs, long long nv) {
    for (int i = 0; i < g_mvs_npr; i++) if (g_mvs_pr[i].vs == vs && g_mvs_pr[i].fs == fs) { g_mvs_pr[i].n++; g_mvs_pr[i].nv += nv; return; }
    if (g_mvs_npr < 48) g_mvs_pr[g_mvs_npr++] = (mvs_pair){vs, fs, 1, nv};
}
static void mvs_log(void) {
    char b[900]; size_t bn = 0;
    for (int t = 0; t < 10 && g_mvs_npr; t++) {
        int m = 0; for (int i = 1; i < g_mvs_npr; i++) if (g_mvs_pr[i].n > g_mvs_pr[m].n) m = i;
        if (!g_mvs_pr[m].n) break;
        bn += (size_t)snprintf(b + bn, sizeof b - bn, " vs %016llx fs %016llx: %lld (~%lld verts);", (unsigned long long)g_mvs_pr[m].vs, (unsigned long long)g_mvs_pr[m].fs, g_mvs_pr[m].n, g_mvs_pr[m].nv / g_mvs_pr[m].n);
        g_mvs_pr[m].n = 0; if (bn >= sizeof b - 80) break;
    }
    if (bn) VLOG("min verts scene: most dropped pairs (DM_VK_MIN_VERTS_KEEP=<vs or fs key>,... keeps them):%s", b);
    g_mvs_npr = 0;
}
static int g_rp_open;   // between the draw path's vkCmdBeginRendering / BeginRenderPass and its end: no barrier may be made there
static int def_on(void) { return g_def.nw || g_def.nr || g_def.ow || g_def.orr; }
static int pb_now(void) { return VKA_ENV("DM_VK_PASS_BAR", V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY ? 2 : 1); }
static int def_mode(void) { int pb = pb_now(); return pb == 4 || pb == 6; }
static void dsub_of(dsub *s, const vka_img *im, uint32_t lv0, uint32_t nlv, uint32_t l0, uint32_t nl) {
    *s = (dsub){im->img, im->mem, im->bytes, lv0, nlv, l0, nl};
}
static int rng(uint32_t a0, uint32_t an, uint32_t b0, uint32_t bn) { return (uint64_t)a0 < (uint64_t)b0 + bn && (uint64_t)b0 < (uint64_t)a0 + an; }
static int dsub_meet(const dsub *a, const dsub *b) {
    if (a->vi == b->vi) return rng(a->lv0, a->nlv, b->lv0, b->nlv) && rng(a->l0, a->nl, b->l0, b->nl);
    return a->mem && b->mem && a->mem < b->mem + b->bytes && b->mem < a->mem + a->bytes;   // other images over the same guest storage
}
static int def_meets(const dsub *s, const dsub *set, int n, int over) { if (over) return 1; for (int i = 0; i < n; i++) if (dsub_meet(s, &set[i])) return 1; return 0; }
static void def_add(dsub *set, int *n, int *over, const dsub *s) {
    for (int i = 0; i < *n; i++) if (!memcmp(&set[i], s, sizeof *s)) return;
    if (*n < NDEF) set[(*n)++] = *s; else *over = 1;
}
static void def_flush(void) {   // the deferred barrier, now (never inside a pass)
    if (!def_on()) return;
    VkPipelineStageFlags src = g_def.src | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;   // (the sampling stages: write after read)
    VkAccessFlags srcA = g_def.srcA;
    int ct_split = pb_now() == 6;
    g_def.nw = g_def.nr = g_def.ow = g_def.orr = g_def.w_pool = 0; g_def.src = 0; g_def.srcA = 0; g_def.made++;   // (cleared first: the barrier below comes through vka_def_hook)
    vka_stage_barrier(g_cb, src, srcA,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                      VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | (ct_split ? 0 : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT),
                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | (ct_split ? 0 : VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT));
}
void vka_def_hook(VkCommandBuffer cb) { if (def_on() && cb == g_cb && !g_def.allow && !g_rp_open) def_flush(); }
void vka_def_ct_hook(VkCommandBuffer cb) { if (pb_now() != 6) vka_def_hook(cb); }   // (DM_VK_PASS_BAR=6: g_ct_src already covers compute/transfer via vka_ct_hook; g_def stays for passes)
void vka_def_clear_full(VkCommandBuffer cb) { if (cb == g_cb && pb_now() == 6) { g_def.nw = g_def.nr = g_def.ow = g_def.orr = g_def.w_pool = 0; g_def.src = 0; g_def.srcA = 0; } }
// DM_VK_PASS_BAR=5 (live): as 3, the pass-end barrier waits for the fragment and attachment stages only, and the compute / transfer half comes once, before the next
// dispatch or transfer (vka_enc.c), for every pass ended since. TotK 2026-11-19 live at its fixed spot: 2 = ~27 fps (9-frame spike 65-80 ms GPU), 3 = ~32.5 (45 ms), 0 = ~34:
// on PowerVR a barrier whose second scope holds compute / transfer costs most of it, and a frame has ~200 pass ends but ~21 dispatches
static VkPipelineStageFlags g_ct_src; static VkAccessFlags g_ct_acc;
static const char *const g_ct_kind[13] = {"Dispatch", "DispatchBase", "DispatchIndirect", "CopyBuffer", "UpdateBuffer", "FillBuffer", "CopyBufferToImage",
                                          "CopyImageToBuffer", "CopyImage", "BlitImage", "ResolveImage", "ClearColorImage", "ClearDepthStencilImage"};
static uint64_t g_ind_snaps;   // indirect arguments bound as copies (DM_NVN_WB_COPY, ind_snap)
static uint64_t g_ub_snaps, g_ub_snap_hits, g_ub_snap_xhits, g_ub_snap_bytes, g_ub_snap_ns;   // uniform buffers bound as snapshot copies (DM_VK_UB_SNAP, vka_rp_bar_stats): copies, reused (by a later submission), bytes and ns copying
static uint64_t snap_hash(const uint8_t *p, uint64_t n) { uint64_t h = 1469598103934665603ull, v, i = 0; for (; i + 8 <= n; i += 8) { memcpy(&v, p + i, 8); h = (h ^ v) * 1099511628211ull; } for (; i < n; i++) h = (h ^ p[i]) * 1099511628211ull; return h | 1; }   // (never 0: no hash)
static uint64_t g_vb_snaps, g_vb_snap_hits, g_vb_snap_bytes, g_vb_snap_big, g_vb_snap_gpu;   // DM_VK_VB_SNAP: copies, reused, bytes copied, too large, GPU write pending (in place)
static uint64_t g_sb_snaps, g_sb_snap_bytes, g_sb_snap_big, g_sb_snap_gpu;   // DM_VK_SB_SNAP: copies, bytes copied, too large, GPU write pending (in place)
static uint64_t g_oot_sb_allocs, g_oot_sb_bytes, g_oot_sb_hits, g_oot_sb_miss;   // DM_OOT_OVERLAP: double-buffered GPU shadow SSBO stats
static uint64_t g_ct_n[13], g_ct_seen[13];   // barriers made before each kind of command, and those commands (vka_rp_bar_stats)
// ---------- Depth fog (DM_VK_DEPTH_FOG, live) ----------
// A short draw distance (Ocarina of Time's DM_OOT_DRAW_DISTANCE) ends in a hard edge, and the game's own fogs do not hide it: its ground and model shaders ignore the adhoc
// fog (DM_OOT_FOG_WALL fogged only the sky, 2026-11-23). This fogs the scene from its depth instead: when the scene pass ends (one B10G11R11 colour target at least 256 wide over
// a D32 depth target of its size: Ocarina's 427x240 at graphics scale 2, before its transparent effects, post and HUD) it is remembered, and before the next pass over another
// colour target or the next dispatch one full-viewport triangle (rot.vert + vka_depthfog_spv.h) samples the depth, turns it into view distance with the main camera's planes
// (dm_view_planes, from the game's camera hook; GL or near-0 depth as nvnDeviceSetDepthMode set it, vka_depth_zero) and blends the fog colour over the scene by smoothstep(start, end) of that distance over near..far. Deferred so a
// scene pass reopened over the same targets is fogged once, after its last part. DM_VK_DEPTH_FOG=<1..100>: the fog's opacity at the end (0 or unset: off);
// DM_VK_DEPTH_FOG_START / _END=<0..100>: where it starts and is full, percent of near..far (with the draw distance's cap far = near + the distance; default 50 / 95);
// DM_VK_DEPTH_FOG_RGB=<rrggbb> (default a0a8b0) times DM_VK_DEPTH_FOG_I (default 1; the target holds the scene's linear HDR colour, before tone mapping);
// DM_VK_DEPTH_FOG_SKY=0 leaves the sky (depth at the far plane) unfogged. All read at each fog, live
#include "vka_present_rot.h"
#include "vka_depthfog_spv.h"
#include "vka_nebel_spv.h"
// ---- DM_VK_NEBEL (plan PANORAMA-NEBEL 03.12., Ocarina of Time only; live, default 0): the depth fog's draw with another shader (glsl/vka_nebel.frag) and premultiplied blending:
// ground fog on the world's ground (sprint 2: the average's texel 3, the hollows' level of the land in view) with streaky wisps drifting with the wind, a thin air haze, an irregular edge at D (DM_VK_NEBEL_EDGE percent of the cut) stuck to the world, beyond
// it the world's picture (DM_OOT_PANO) or the sky's colour, sun haze and light shafts toward the sun the average's compute finds in the sky (texel 2, world direction);
// by night the same as a thin moon haze. Implies the day layer's average (DM_VK_DEPTH_FOG_DAY) and, with shafts, the half-size scene copy (DM_VK_DEPTH_FOG_WIND).
// Look switches, all live: DM_VK_NEBEL_RAYS (shaft strength, default 0 since sprint 3: 24 fetches a pixel and the scene copy; 0.9 before), _DAY (air haze cap, percent, 35; 62 before: all turquoise, look test 03.12.) / _NIGHT (cap by night, 42), _EDGE_NOISE (percent of D, 18), _FALLOFF (1/m,
// 0.14), _START (percent of D, 40), _SUN (haze toward the sun, 1.0), _SUN_I (sun intensity, 1.0), _DENS (1.0), _H0 (fog base below the camera, m, 4), _WIND (m/s, 2.5).
static VkPipeline g_nebel_pipe;
static int nebel_on(void) { return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_VK_NEBEL", 0) > 0; }
uint64_t vka_frame(void);
double mtl_gpu_ms(uint64_t f);
#if defined(DM_GAME_MULTI)   // a multi-program profile reads DM_GAME_PROGRAM_ID at run time (dm_game_cur()), not usable in #if; Ocarina is a single program
#define VKA_OOT_BUILD 0
#elif defined(DM_GAME_CATALOG)   // every game in one host: oot_wide.c is in it, the callers ask DM_GAME_PROGRAM_ID at run time
#define VKA_OOT_BUILD 1
#elif DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000)
#define VKA_OOT_BUILD 1
#else
#define VKA_OOT_BUILD 0
#endif
#if VKA_OOT_BUILD
void dm_oot_dyn_dist(float d);
void dm_oot_dyn_lod(float k);
float dm_oot_cut_target(void);
#else
static inline void dm_oot_dyn_dist(float d) { (void)d; }
static inline void dm_oot_dyn_lod(float k) { (void)k; }
static inline float dm_oot_cut_target(void) { return 0.0f; }
#endif
static struct { vka_img *d; uint32_t dlv, w, h; uint64_t frame; } g_dfog;   // the depth being drawn with, held only inside dfog_ndsr_apply (replay thread)
// This frame's passes that qualify (one B10G11R11 colour + D32 depth, >= 256 wide), by serials: several do in Ocarina, and the last of them was not always the scene's
// (the fog came and went frame by frame, 29.11.). dfog_ndsr_apply takes the one whose colour is the image the upscaler reads
static struct { uint64_t cser, dser; const vka_img *dp; uint32_t dlv, w, h; } g_dfog_c[8]; static uint64_t g_dfog_cfr; static int g_dfog_nc, g_dfog_lastc;
static struct { uint64_t serial, frame; const vka_img *p; uint32_t dlv, w, h; } g_dfog_last;   // the last scene depth drawn with, by serial only: no reference outlives the frame (a pool finalize destroys the image whatever its references)
static struct { float dist, ema_ms, cut; uint64_t last_g; int on; } g_dfog_dyn = {150.0f, 0.0f, 0.0f, 0, 0};
static struct { uint32_t fresh, held, old, size, planes, other, redepth, logged, swap, pchg, pblip, pheld, nondsr, samefr, camheld; float bn, bf; } g_dfog_st;   // frames drawn with this frame's depth / a held one, and missed by reason (the "depth fog frames" line)
static uint64_t dfog_root(const vka_img *m) { return m->par ? m->par->serial : m->serial; }
static void dfog_drop(void) { if (g_dfog.d) { vka_tex_drop(g_dfog.d); g_dfog.d = NULL; } }
static int dfog_opacity(void) {
    int op = (int)VKA_ENV("DM_VK_DEPTH_FOG", 0);
    if (op > 0 && op <= 100) return op;
    if (nebel_on()) return 100;
    return (DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_OOT_DYNAMIC_FOG", 0)) ? 100 : 0;
}
static _Atomic uint64_t g_dfog_planes;   // the main camera's near and far planes, two floats (dm_view_planes)
static _Atomic uint32_t g_dfog_pwr;     // writes that changed the planes (two projections writing in turn count every write)
void dm_view_planes(float n, float f) { uint32_t a, b; memcpy(&a, &n, 4); memcpy(&b, &f, 4); uint64_t v = (uint64_t)b << 32 | a;
    if (atomic_exchange_explicit(&g_dfog_planes, v, memory_order_relaxed) != v) atomic_fetch_add_explicit(&g_dfog_pwr, 1, memory_order_relaxed); }
static VkPipeline g_dfog_pipe, g_dfog_cpipe; static VkPipelineLayout g_dfog_lay, g_dfog_clay; static VkDescriptorSetLayout g_dfog_dsl, g_dfog_cdsl; static VkSampler g_dfog_smp, g_dfog_nsmp;
static VkImage g_dfog_nimg, g_dfog_avg; static VkDeviceMemory g_dfog_nmem, g_dfog_avgm; static VkImageView g_dfog_nv, g_dfog_avgv; static int g_dfog_tried, g_dfog_n_up;
static uint64_t g_dfog_n, g_dfog_t0, g_dfog_day_last; static int g_dfog_anim_logged, g_dfog_day_logged;
// DM_VK_DEPTH_FOG_WIND (G3): a half-size RGBA16F copy of the scene, blitted before the fog draw (the draw writes src: no feedback loop), read at binding 3
static struct { VkImage img; VkDeviceMemory mem; VkImageView v; uint32_t w, h; int fmt_ok, logged; } g_dfog_w;
static void dfog_wind_free(void *q) { VkImage *a = q; vk.vkDestroyImageView(V.dev, (VkImageView)(uintptr_t)a[1], NULL); vk.vkDestroyImage(V.dev, a[0], NULL); vk.vkFreeMemory(V.dev, (VkDeviceMemory)(uintptr_t)a[2], NULL); free(q); }
static int dfog_wind_img(uint32_t w, uint32_t h) {   // like nf_mid: the old one goes once the GPU is past it
    if (g_dfog_w.img && g_dfog_w.w == w && g_dfog_w.h == h) return 1;
    if (!g_dfog_w.fmt_ok) {
        VkFormatProperties a, b; vk.vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_B10G11R11_UFLOAT_PACK32, &a); vk.vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_R16G16B16A16_SFLOAT, &b);
        g_dfog_w.fmt_ok = (a.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) && (a.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) &&
                          (b.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) && (b.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? 1 : -1;
        if (g_dfog_w.fmt_ok < 0) VRED("depth fog wind: no linear blit B10G11R11 -> RGBA16F: wind off");
    }
    if (g_dfog_w.fmt_ok < 0) return 0;
    if (g_dfog_w.img) { VkImage *a = malloc(3 * sizeof *a); if (a) { a[0] = g_dfog_w.img; a[1] = (VkImage)(uintptr_t)g_dfog_w.v; a[2] = (VkImage)(uintptr_t)g_dfog_w.mem; vka_after(vka_rp_fence(), dfog_wind_free, a); } }
    g_dfog_w.img = VK_NULL_HANDLE; g_dfog_w.v = VK_NULL_HANDLE; g_dfog_w.mem = VK_NULL_HANDLE; g_dfog_w.w = g_dfog_w.h = 0;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &g_dfog_w.img);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, g_dfog_w.img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &g_dfog_w.mem);
    if (!r) r = vk.vkBindImageMemory(V.dev, g_dfog_w.img, g_dfog_w.mem, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_dfog_w.img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r) r = vk.vkCreateImageView(V.dev, &vi, NULL, &g_dfog_w.v);
    if (r) {   // nothing used yet: freed right away, wind off this frame
        VRED_ONCE("depth fog wind: copy image %ux%u: %d; wind off", w, h, r);
        if (g_dfog_w.v) vk.vkDestroyImageView(V.dev, g_dfog_w.v, NULL);
        if (g_dfog_w.img) vk.vkDestroyImage(V.dev, g_dfog_w.img, NULL);
        if (g_dfog_w.mem) vk.vkFreeMemory(V.dev, g_dfog_w.mem, NULL);
        g_dfog_w.img = VK_NULL_HANDLE; g_dfog_w.v = VK_NULL_HANDLE; g_dfog_w.mem = VK_NULL_HANDLE; return 0;
    }
    vka_img_barrier(g_cb, g_dfog_w.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);   // kept in GENERAL like every game image
    g_dfog_w.w = w; g_dfog_w.h = h; return 1;
}
uint64_t now_ns(void);
static float dfog_h8(int x, int y, uint32_t s) {
    uint32_t v = (uint32_t)(x & 7) * 374761393u + (uint32_t)(y & 7) * 668265263u + s * 1442695041u;
    v = (v ^ (v >> 13)) * 1274126177u;
    return (float)((v ^ (v >> 16)) & 0xffffu) * (1.0f / 65535.0f);
}
// Uploads the 64x64 tileable R8G8_UNORM noise texture and initializes the 1x1 rgba16f avg image once before vkCmdBeginRendering (no render pass open here); returns 0 on failure (caller turns depth fog off).
static int dfog_noise_upload(void) {
    vka_span sp;
    if (!vka_scratch(64 * 64 * 2, 16, &sp)) { VRED("depth fog: noise texture staging failed: off"); return 0; }
    float raw[2][64 * 64];
    for (int ch = 0; ch < 2; ch++) {
        float lo = 1e9f, hi = -1e9f; uint32_t seed = (uint32_t)(ch + 1);
        for (int py = 0; py < 64; py++) {
            int gy = py >> 3; float fy = (py & 7) * (1.0f / 8.0f), ky = fy * fy * (3.0f - 2.0f * fy);
            for (int px = 0; px < 64; px++) {
                int gx = px >> 3; float fx = (px & 7) * (1.0f / 8.0f), kx = fx * fx * (3.0f - 2.0f * fx);
                float a = dfog_h8(gx, gy, seed), b = dfog_h8(gx + 1, gy, seed);
                float c = dfog_h8(gx, gy + 1, seed), d = dfog_h8(gx + 1, gy + 1, seed);
                float v = (a + (b - a) * kx) * (1.0f - ky) + (c + (d - c) * kx) * ky;
                raw[ch][py * 64 + px] = v;
                if (v < lo) lo = v; if (v > hi) hi = v;
            }
        }
        float inv = hi > lo ? 255.0f / (hi - lo) : 0.0f;
        uint8_t *dst = (uint8_t *)sp.ptr;
        for (int i = 0; i < 64 * 64; i++) {
            int q = (int)((raw[ch][i] - lo) * inv + 0.5f);
            dst[i * 2 + ch] = (uint8_t)(q < 0 ? 0 : q > 255 ? 255 : q);
        }
    }
    vka_img_barrier(g_cb, g_dfog_nimg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    VkBufferImageCopy bc = {.bufferOffset = sp.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {64, 64, 1}};
    vk.vkCmdCopyBufferToImage(g_cb, sp.buf, g_dfog_nimg, VK_IMAGE_LAYOUT_GENERAL, 1, &bc);
    vka_img_barrier(g_cb, g_dfog_avg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    VkClearColorValue clr = {.float32 = {0.63f, 0.66f, 0.69f, -1.0f}};   // a < 0 marks first frame for immediate adoption in compute
    VkImageSubresourceRange sr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vk.vkCmdClearColorImage(g_cb, g_dfog_avg, VK_IMAGE_LAYOUT_GENERAL, &clr, 1, &sr);
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    g_dfog_n_up = 1;
    return 1;
}
static VkPipeline dfog_pipeline(void) {
    if (g_dfog_tried) return g_dfog_pipe;
    g_dfog_tried = 1;   // one try: a failure is logged and the fog stays off
    VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_B10G11R11_UFLOAT_PACK32, &fp);
    int blend = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) != 0;
    if (!V.push_desc || !blend) { VRED("depth fog: push descriptors %d, blending into B10G11R11 %d: off", V.push_desc, blend); return VK_NULL_HANDLE; }
    VkDescriptorSetLayoutBinding b[6] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                         {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                         {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                         {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                         {4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},   // DM_OOT_PANO's camera (zeros without it)
                                         {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};   // its picture (the noise without it)
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 6, .pBindings = b};
    VkPushConstantRange pc[2] = {{VK_SHADER_STAGE_VERTEX_BIT, 0, 6 * sizeof(float)}, {VK_SHADER_STAGE_FRAGMENT_BIT, 32, 18 * sizeof(float)}};
    VkDescriptorSetLayoutBinding cb_b[3] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                            {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                            {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo cdl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 3, .pBindings = cb_b};
    VkPushConstantRange cpc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 20 * sizeof(float)};   // alpha n f gl + the camera for the sun and the haze's ground (vka_depthfog_avg2_comp)
    VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_rot_vert, .pCode = vka_rot_vert};
    VkShaderModuleCreateInfo mf = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_depthfog_frag, .pCode = vka_depthfog_frag};
    VkShaderModuleCreateInfo mc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_depthfog_avg2_comp, .pCode = vka_depthfog_avg2_comp};
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    VkSamplerCreateInfo nsi = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT,
                               .addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT, .addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT};
    VkImageCreateInfo nci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8_UNORM, .extent = {64, 64, 1}, .mipLevels = 1, .arrayLayers = 1,
                             .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    // texel 0 the average, texel 1 the pure sky's colour and share (DM_OOT_PANO; read back for its decisions), texel 2 the sun's world direction, texel 3 the haze's ground (DM_VK_NEBEL)
    VkImageCreateInfo aci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT, .extent = {5, 1, 1}, .mipLevels = 1, .arrayLayers = 1,
                             .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT};
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE, cs = VK_NULL_HANDLE; VkResult r;
    if (!(r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_dfog_dsl))) {
        VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dfog_dsl, .pushConstantRangeCount = 2, .pPushConstantRanges = pc};
        r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_dfog_lay);
    }
    if (!r && !(r = vk.vkCreateDescriptorSetLayout(V.dev, &cdl, NULL, &g_dfog_cdsl))) {
        VkPipelineLayoutCreateInfo cli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dfog_cdsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &cpc};
        r = vk.vkCreatePipelineLayout(V.dev, &cli, NULL, &g_dfog_clay);
    }
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &vs);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mf, NULL, &fs);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mc, NULL, &cs);
    if (!r) r = vk.vkCreateSampler(V.dev, &si, NULL, &g_dfog_smp);
    if (!r) r = vk.vkCreateSampler(V.dev, &nsi, NULL, &g_dfog_nsmp);
    if (!r) r = vk.vkCreateImage(V.dev, &nci, NULL, &g_dfog_nimg);
    if (!r) {
        VkMemoryRequirements mr = {0}; vk.vkGetImageMemoryRequirements(V.dev, g_dfog_nimg, &mr);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
        r = ai.memoryTypeIndex == UINT32_MAX ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vk.vkAllocateMemory(V.dev, &ai, NULL, &g_dfog_nmem);
    }
    if (!r) r = vk.vkBindImageMemory(V.dev, g_dfog_nimg, g_dfog_nmem, 0);
    if (!r) {
        VkImageViewCreateInfo nvi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_dfog_nimg, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8_UNORM,
                                     .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        r = vk.vkCreateImageView(V.dev, &nvi, NULL, &g_dfog_nv);
    }
    if (!r) r = vk.vkCreateImage(V.dev, &aci, NULL, &g_dfog_avg);
    if (!r) {
        VkMemoryRequirements mr = {0}; vk.vkGetImageMemoryRequirements(V.dev, g_dfog_avg, &mr);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
        r = ai.memoryTypeIndex == UINT32_MAX ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vk.vkAllocateMemory(V.dev, &ai, NULL, &g_dfog_avgm);
    }
    if (!r) r = vk.vkBindImageMemory(V.dev, g_dfog_avg, g_dfog_avgm, 0);
    if (!r) {
        VkImageViewCreateInfo avi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_dfog_avg, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT,
                                     .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        r = vk.vkCreateImageView(V.dev, &avi, NULL, &g_dfog_avgv);
    }
    if (!r) {
        VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = cs, .pName = "main"}, .layout = g_dfog_clay};
        r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &cpi, NULL, &g_dfog_cpipe);
    }
    if (!r) {
        VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
        VkPipelineDepthStencilStateCreateInfo dss = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState ba = {VK_TRUE, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD,
                                                  VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT};
        VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
        VkFormat cf = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &cf};
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
            .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &dss, .pColorBlendState = &cb, .pDynamicState = &ds, .layout = g_dfog_lay};
        r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &g_dfog_pipe);
        // DM_VK_NEBEL: the same state with its own shader and premultiplied blending (it adds light); a failure leaves the depth fog as it is
        VkShaderModuleCreateInfo mn = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_nebel_frag, .pCode = vka_nebel_frag};
        VkShaderModule ns = VK_NULL_HANDLE; VkResult rn = r ? r : vk.vkCreateShaderModule(V.dev, &mn, NULL, &ns);
        if (!rn) {
            st[1].module = ns; ba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            rn = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &g_nebel_pipe);
            vk.vkDestroyShaderModule(V.dev, ns, NULL);
        }
        if (rn && !r) { VRED("nebel: pipeline %d: off (the depth fog stays)", rn); g_nebel_pipe = VK_NULL_HANDLE; }
    }
    if (vs) vk.vkDestroyShaderModule(V.dev, vs, NULL);
    if (fs) vk.vkDestroyShaderModule(V.dev, fs, NULL);
    if (cs) vk.vkDestroyShaderModule(V.dev, cs, NULL);
    if (r) { VRED("depth fog: pipeline objects %d: off", r); g_dfog_pipe = VK_NULL_HANDLE; }
    return g_dfog_pipe;
}
#include "vka_pano.h"
#include "vka_grass.h"
#include "vka_grass_c.h"   // DM_VK_GRASS_C: the dense meadow, grass b's way with its own state
#include "vka_impostor.h"   // DM_OOT_IMPOSTOR: cards for the rocks DM_OOT_LIFE_CAP takes away
#define rt_same(a, ha, k, ...) rt_same(a, ha, k)   // (vka_fern.h still passes the open pass's has_rt, now in its key)
#include "vka_fern.h"   // DM_VK_FERN_CACHE: the land beyond 200 m kept in a layer, calcView draws it in slices
#undef rt_same
#include "vka_turf.h"   // DM_VK_TURF_VS: the game's own lawn, its mesh stage as a vertex shader
#include "vka_turf_own.h"   // DM_VK_TURF_OWN: 60dd0e6e's blade lists thickened in place
// A percent switch as a fraction: def when unset or outside 0..100
static float dfog_pct(const char *name, int def) {
    const char *e = getenv(name); char *x;
    if (!e || !*e) return def / 100.0f;
    long v = strtol(e, &x, 10);
    return *x || v < 0 || v > 100 ? def / 100.0f : v / 100.0f;
}
// DM_OOT_DYNAMIC_FOG=1 (live, default 0): regulates DM_OOT_DRAW_DISTANCE + fog start/end smoothly with hysteresis toward the GPU time band. Plan PANORAMA-NEBEL (03.12.):
// DM_OOT_DYN_MIN / _MAX=<m> (default 120 / 300; 45 / 150 before: 45 m was too near), DM_OOT_DYN_MS_LO / _HI (default 27 / 29 ms GPU; 29 / 31 before: 30 FPS needs ~27 ms): above the band the distance shrinks,
// below it grows, inside it stays; at most DM_OOT_DYN_RATE m/s (default 5: 10 m per 2 s), slower near the band. The far-plane cut follows in steps of 10 m, never below
// DM_OOT_DYN_CUT_MIN (default 90) and never below the distance; the haze's edge (DM_VK_NEBEL) is a fraction of the cut, so one sees more or less haze, never the edge
static void dfog_dyn_update(void) {
    if (DM_GAME_PROGRAM_ID != UINT64_C(0x0400486024DEC000) || !VKA_ENV("DM_OOT_DYNAMIC_FOG", 0)) {
        if (g_dfog_dyn.on) { g_dfog_dyn.on = 0; dm_oot_dyn_dist(0.0f); dm_oot_dyn_lod(0.0f); }
        return;
    }
    float dmin = (float)VKA_ENVF("DM_OOT_DYN_MIN", 120.0), dmax = (float)VKA_ENVF("DM_OOT_DYN_MAX", 300.0);
    if (!(dmin >= 20.0f)) dmin = 20.0f;
    if (!(dmax > dmin)) dmax = dmin + 10.0f;
    float lo = (float)VKA_ENVF("DM_OOT_DYN_MS_LO", 27.0), hi = (float)VKA_ENVF("DM_OOT_DYN_MS_HI", 29.0), rate = (float)VKA_ENVF("DM_OOT_DYN_RATE", 5.0);
    if (!(hi > lo)) hi = lo + 1.0f;
    static uint64_t last_ns;
    uint64_t now = now_ns();
    if (!g_dfog_dyn.on) {
        g_dfog_dyn.on = 1; last_ns = now;
        double init_d = VKA_ENVF("DM_OOT_DRAW_DISTANCE", dmax);
        g_dfog_dyn.dist = (float)(init_d < dmin ? dmin : init_d > dmax ? dmax : init_d);
    }
    float dt = (float)((now - last_ns) * 1e-9); last_ns = now;
    if (dt > 0.25f) dt = 0.25f;   // a menu or a load is no reason to jump
    uint64_t f = vka_frame();
    for (uint64_t off = 2; off <= 13 && f >= off; off++) {
        uint64_t g = f - off;
        if (g <= g_dfog_dyn.last_g) break;
        if (pano_full_frame(g)) { if (mtl_gpu_ms(g) > 0.0) { g_dfog_dyn.last_g = g; break; } continue; }   // a panorama picture's full-view frame is no load sample
        double gms = mtl_gpu_ms(g);
        if (gms > 0.0) {
            g_dfog_dyn.ema_ms = g_dfog_dyn.ema_ms > 0.0f ? g_dfog_dyn.ema_ms * 0.9f + (float)gms * 0.1f : (float)gms;
            g_dfog_dyn.last_g = g;
            break;
        }
    }
    // DM_OOT_DYN_LOD=1 (live, default 0; sprint 4a, U1): over the band the models' LOD steps down first (DM_OOT_LOD_SCALE 1.0 -> 0.6 -> 0.3, at most one step every
    // DM_OOT_DYN_LOD_HOLD_S, default 2), only then the distance falls; under it the distance comes back first, the LOD steps up once the distance is at its most and the
    // GPU stays DM_OOT_DYN_LOD_UP_MS (default 3) under the band (a step is worth some ms: no ping-pong). Village 03.12.: the distance did nothing at 60 m, LOD 0.3 by
    // hand 40 -> 34.8 ms (mixed with other switches). A step may make pipelines for the coarser meshes once (the first time only; "pipelines up to frame" counts them)
    static const float lod_k[3] = {1.0f, 0.6f, 0.3f}; static int lod_i; static uint64_t lod_ns; static float lod_pushed = -1.0f;
    int dyn_lod = VKA_ENV("DM_OOT_DYN_LOD", 0) != 0, lod_moved = 0;
    float lod_hold = (float)VKA_ENVF("DM_OOT_DYN_LOD_HOLD_S", 2.0), lod_up = (float)VKA_ENVF("DM_OOT_DYN_LOD_UP_MS", 3.0);
    if (!dyn_lod) lod_i = 0;
    else if (g_dfog_dyn.ema_ms > 0.0f && (double)(now - lod_ns) >= lod_hold * 1e9) {
        const char *why = NULL;
        if (g_dfog_dyn.ema_ms > hi && lod_i < 2) { lod_i++; why = "over"; }
        else if (g_dfog_dyn.ema_ms < lo - lod_up && lod_i > 0 && g_dfog_dyn.dist >= dmax) { lod_i--; why = "under"; }
        if (why) { lod_ns = now; lod_moved = 1;
                   VLOG("oot dyn lod: step %d (LOD scale %.1f), GPU %.1f ms %s the band %.0f..%.0f, distance %.0f m", lod_i, lod_k[lod_i], g_dfog_dyn.ema_ms, why, lo, hi, g_dfog_dyn.dist); }
    }
    if (dyn_lod || lod_pushed >= 0.0f) { dm_oot_dyn_lod(dyn_lod ? lod_k[lod_i] : 0.0f); lod_pushed = dyn_lod ? lod_k[lod_i] : -1.0f; }
    if (g_dfog_dyn.ema_ms > 0.0f && !lod_moved) {
        float over = g_dfog_dyn.ema_ms > hi ? g_dfog_dyn.ema_ms - hi : g_dfog_dyn.ema_ms < lo ? g_dfog_dyn.ema_ms - lo : 0.0f;   // ms outside the band
        if (dyn_lod && over > 0.0f && lod_i < 2) over = 0.0f;   // over the band the LOD goes first
        float v = over * 2.0f;   // m/s per ms off
        v = v > rate ? rate : v < -rate ? -rate : v;
        g_dfog_dyn.dist -= v * dt;
        if (g_dfog_dyn.dist < dmin) g_dfog_dyn.dist = dmin;
        if (g_dfog_dyn.dist > dmax) g_dfog_dyn.dist = dmax;
    }
    // The far-plane cut (what the game culls by) is not the fog: at 45 m whole ground pieces near Link went missing (Kokiri, 29.11., the game culls them by bounds past the far
    // plane). It moves only in steps of 10 m, always at or beyond the fog's distance
    float cmin = (float)VKA_ENVF("DM_OOT_DYN_CUT_MIN", 90.0), want = g_dfog_dyn.dist > cmin ? g_dfog_dyn.dist : cmin;
    if (want > dmax) want = dmax;
    if (want > g_dfog_dyn.cut - 5.0f || want < g_dfog_dyn.cut - 15.0f) { float c = ceilf((want + 5.0f) / 10.0f) * 10.0f; g_dfog_dyn.cut = c > dmax ? dmax : c; }
    dm_oot_dyn_dist(g_dfog_dyn.cut);
}
// A 6-hex-digit RGB switch, or def when unset or invalid
static long dfog_rgb(const char *name, long def) {
    const char *s = getenv(name); char *x = NULL; long v = s && strlen(s) == 6 ? strtol(s, &x, 16) : -1;
    return v < 0 || (x && *x) ? def : v;
}
// DM_VK_NEBEL's block (binding 4 from float 24: np, nw, nk, nh; vka_nebel.frag) and, without the panorama, the frame's camera in its first floats; pc: the average's camera.
// 0: no camera for this frame (the depth fog is drawn instead)
static int nebel_fill(float *ub, float *pc, int pmode, float n, float f) {
    pano_cam e; int held;
    if (!pano_cam_hold(vka_present_last_fill(), &e, &held)) return 0;
    g_dfog_st.camheld += (uint32_t)held;
    const float *R = e.c, *U = e.c + 3, *F = e.c + 6, *P = e.c + 9;
    if (!pmode) { float u[13] = {R[0], R[1], R[2], e.c[12], U[0], U[1], U[2], e.c[13], F[0], F[1], F[2], 1.0f, f}; memcpy(ub, u, sizeof u); }
    float c[12] = {R[0], R[1], R[2], e.c[12], U[0], U[1], U[2], e.c[13], F[0], F[1], F[2], 1.0f}; memcpy(pc + 4, c, sizeof c);
    ub[21] = pmode ? 1.0f : 0.0f;   // cn.y: the picture is usable (cn.z, black, from pano_frame)
    static uint64_t last; static float h0, wx, wz;
    uint64_t now = now_ns(); float dt = last && now > last ? (float)((now - last) * 1e-9) : 0.0f; last = now;
    if (dt > 0.5f) dt = 0.5f;
    float hb = P[1] - (float)VKA_ENVF("DM_VK_NEBEL_H0", 4.0);   // only until the average knows the ground (texel 3: the haze lies on the world, sprint 2)
    h0 = dt > 0 && fabsf(hb - h0) < 200.0f ? h0 + (hb - h0) * (dt / 3.0f > 1 ? 1 : dt / 3.0f) : hb;
    float ws = (float)VKA_ENVF("DM_VK_NEBEL_WIND", 2.5); wx = fmodf(wx + ws * 0.8f * dt, 1.0e4f); wz = fmodf(wz + ws * 0.6f * dt, 1.0e4f);
    float cut = f - n, D = (float)VKA_ENVF("DM_VK_NEBEL_EDGE", 82.0) / 100.0f * (g_dfog_dyn.on && g_dfog_dyn.dist + 5.0f < cut ? g_dfog_dyn.dist + 5.0f : cut);   // the regulator's distance moves smoothly, its cut in 10 m steps
    if (D > 1500.0f) D = 1500.0f;   // no draw distance set: haze over the first 1.5 km, the rest as it is
    float en = (float)VKA_ENVF("DM_VK_NEBEL_EDGE_NOISE", 18.0) / 100.0f; en = en < 0 ? 0 : en > 0.25f ? 0.25f : en;
    float v[24] = {P[0], P[1], P[2], D,
                   wx, wz, h0, (float)VKA_ENVF("DM_VK_NEBEL_DENS", 0.7),
                   (float)VKA_ENVF("DM_VK_NEBEL_RAYS", 0.0), (float)VKA_ENVF("DM_VK_NEBEL_DAY", 25.0) / 100.0f, (float)VKA_ENVF("DM_VK_NEBEL_NIGHT", 42.0) / 100.0f, en,
                   (float)VKA_ENVF("DM_VK_NEBEL_FALLOFF", 0.14), (float)VKA_ENVF("DM_VK_NEBEL_START", 40.0) / 100.0f, (float)VKA_ENVF("DM_VK_NEBEL_SUN", 0.4), (float)VKA_ENVF("DM_VK_NEBEL_SUN_I", 0.5)};   // sprint 3 defaults: the live look of the review (dunst-25.png)
    if (v[10] > 0.45f) v[10] = 0.45f;   // night: the world always shows through (user test 03.12.)
    memcpy(ub + 24, v, 16 * sizeof *v);
    pc[16] = P[0]; pc[17] = P[1]; pc[18] = P[2]; pc[19] = D;   // the average's camera position and edge: the haze's ground (texel 3)
    static int logged; if (!logged && (logged = 1)) VLOG("nebel: on (edge %.0f m of the cut %.0f, picture %d, shafts %.2f)", D, cut, pmode, v[8]);
    return 1;
}
static void dfog_ndsr_apply(vka_img *src, uint32_t src_tid) {
    int op = dfog_opacity();
    // DM_VK_DEPTH_FOG_HOLD=<0..30> (default 4): a frame without its own scene depth looks the last one up again by serial, up to this many frames old (0: off that frame, it flickered)
    int hold = VKA_ENV("DM_VK_DEPTH_FOG_HOLD", 4); hold = hold < 0 ? 0 : hold > 30 ? 30 : hold;
    // The depth of the pass that drew src (HOLD=0: the last qualifying pass, the old rule)
    int pick = -1, nc = g_dfog_cfr == vka_frame() ? g_dfog_nc : 0;
    if (hold == 0) pick = nc ? g_dfog_lastc : -1;
    else if (src) for (int i = 0; i < nc; i++) if (g_dfog_c[i].cser == dfog_root(src)) pick = i;
    if (nc && pick < 0 && src && op > 0 && op <= 100) {
        g_dfog_st.other++;
        if (g_dfog_st.logged < 4) {   // what the frame had instead: to tell which pass the upscaler's picture comes from
            g_dfog_st.logged++;
            VLOG("depth fog: no pass drew src serial %llu %ux%u with a D32 depth; this frame's %d: colour/depth serial %llu/%llu %llu/%llu %llu/%llu", (unsigned long long)dfog_root(src), src->w, src->h, nc,
                 (unsigned long long)g_dfog_c[0].cser, (unsigned long long)g_dfog_c[0].dser, nc > 1 ? (unsigned long long)g_dfog_c[1].cser : 0ull, nc > 1 ? (unsigned long long)g_dfog_c[1].dser : 0ull,
                 nc > 2 ? (unsigned long long)g_dfog_c[2].cser : 0ull, nc > 2 ? (unsigned long long)g_dfog_c[2].dser : 0ull);
        }
    }
    dfog_drop();
    vka_img *d = pick >= 0 ? (g_dfog.d = vka_tex_acquire_live(g_dfog_c[pick].dp, g_dfog_c[pick].dser)) : NULL;   // NULL once the image is gone
    if (d) { g_dfog.dlv = g_dfog_c[pick].dlv; g_dfog.w = g_dfog_c[pick].w; g_dfog.h = g_dfog_c[pick].h; g_dfog.frame = vka_frame(); }
    uint64_t age = d ? 0 : ~0ull;
    // DM_VK_DEPTH_FOG_HELD=0 (live, default 1): a frame without its own depth draws no fog instead of an older frame's depth (fog at the wrong place while the camera moves;
    // Kokiri 30.11.: ~8 depths a colour, 6-10 held frames per 600); counted under "missed (no depth)"
    if (age && hold && ((op > 0 && op <= 100) || vka_grass_c_on()) && g_dfog_last.serial && vka_frame() - g_dfog_last.frame <= (uint64_t)hold && VKA_ENV("DM_VK_DEPTH_FOG_HELD", 1)) {
        dfog_drop();
        if ((d = g_dfog.d = vka_tex_acquire_live(g_dfog_last.p, g_dfog_last.serial))) {   // NULL once the image is gone: no fog this frame
            g_dfog.dlv = g_dfog_last.dlv; g_dfog.w = g_dfog_last.w; g_dfog.h = g_dfog_last.h; age = vka_frame() - g_dfog_last.frame;
        }
    }
    if (g_dfog_st.fresh + g_dfog_st.held + g_dfog_st.old + g_dfog_st.size + g_dfog_st.planes >= 600) {
        VLOG("depth fog frames: %u fresh, %u held, missed %u (no depth within %d frames) %u (size) %u (planes); mismatch %u (other pass), %u (second depth on the colour), depth changed %u; cut %.0f m, fog %.0f m; "
             "planes changed %u, one-frame %u (last %.3f..%.1f), held %u, game writes %u; frames without NDSR dispatch %u, game frames sharing a frame number %u; haze camera held %u",
             g_dfog_st.fresh, g_dfog_st.held, g_dfog_st.old, hold, g_dfog_st.size, g_dfog_st.planes, g_dfog_st.other, g_dfog_st.redepth, g_dfog_st.swap, g_dfog_dyn.cut, g_dfog_dyn.dist,
             g_dfog_st.pchg, g_dfog_st.pblip, g_dfog_st.bn, g_dfog_st.bf, g_dfog_st.pheld, atomic_exchange_explicit(&g_dfog_pwr, 0, memory_order_relaxed), g_dfog_st.nondsr, g_dfog_st.samefr, g_dfog_st.camheld);
        uint32_t lg = g_dfog_st.logged; memset(&g_dfog_st, 0, sizeof g_dfog_st); g_dfog_st.logged = lg;
    }
    if (vka_grass_on() && op > 0 && op <= 100 && age <= (uint64_t)hold && d && src && src->w == g_dfog.w && src->h == g_dfog.h && vka_tex_id_vkfmt(src_tid) == VK_FORMAT_B10G11R11_UFLOAT_PACK32)
        vka_grass_draw(src, d, g_dfog.dlv);
    if (vka_grass_b_on() && !age && d && src && src->w == g_dfog.w && src->h == g_dfog.h && src->f.vk == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && (src->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
        vka_tex_id_vkfmt(src_tid) == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && !vka_classic_rp())
        vka_grass_b_draw(src, d, g_dfog.dlv);   // DM_VK_GRASS_B (vka_grass.h): before the haze, which lies over the blades; only this frame's own depth
    if (vka_grass_c_on() && age <= (uint64_t)hold && d && src && src->w == g_dfog.w && src->h == g_dfog.h && src->f.vk == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && (src->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
        vka_tex_id_vkfmt(src_tid) == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && !vka_classic_rp())
        vka_grass_c_draw(src, d, g_dfog.dlv);   // DM_VK_GRASS_C (vka_grass_c.h): as grass b, but also on the held depth (as the haze: no blink)
    if (vka_impostor_on() && !age && d && src && src->w == g_dfog.w && src->h == g_dfog.h && src->f.vk == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && (src->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
        vka_tex_id_vkfmt(src_tid) == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && !vka_classic_rp())
        vka_impostor_draw(src, d, g_dfog.dlv);   // DM_OOT_IMPOSTOR (vka_impostor.h): as grass c
    if (!(op > 0 && op <= 100) && !age && d) { g_dfog_last.serial = d->serial; g_dfog_last.p = d; g_dfog_last.frame = vka_frame(); g_dfog_last.dlv = g_dfog.dlv; g_dfog_last.w = g_dfog.w; g_dfog_last.h = g_dfog.h; }   // (fog off: grass c's held depth still needs the last one)
    if (op <= 0 || op > 100 || !d || age > (uint64_t)hold) { if (op > 0 && op <= 100) g_dfog_st.old++; dfog_drop(); return; }
    if (vka_classic_rp()) { VRED_ONCE("depth fog: classic render pass not supported: off (also DM_VK_NEBEL haze, DM_OOT_PANO picture, DM_OOT_DYNAMIC_FOG edge): switch Game settings > Classic render passes (DM_VK_CLASSIC_RP) off"); dfog_drop(); return; }
    if (!src || src->f.vk != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || !(src->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        vka_tex_id_vkfmt(src_tid) != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || src->w != g_dfog.w || src->h != g_dfog.h) { g_dfog_st.size++; dfog_drop(); return; }
    VkPipeline p = dfog_pipeline();
    if (!p) { dfog_drop(); return; }
    uint64_t pl = atomic_load_explicit(&g_dfog_planes, memory_order_relaxed);
    // The planes are the game thread's newest, not the drawn frame's: a value seen one frame only (A B A) is another projection's or a race (M12/M13 flicker, haze gone for one
    // frame). DM_VK_DEPTH_FOG_PLANES_HOLD=1 (live, default 0): a new value is taken the frame after it first shows, a one-frame value never; the log line counts both ways
    static uint64_t pl_prev, pl_prev2, pl_used, pl_cand;
    if (pl != pl_prev) g_dfog_st.pchg++;
    if (pl == pl_prev2 && pl != pl_prev) { g_dfog_st.pblip++; memcpy(&g_dfog_st.bn, &pl_prev, 4); uint32_t bb = (uint32_t)(pl_prev >> 32); memcpy(&g_dfog_st.bf, &bb, 4); }
    pl_prev2 = pl_prev; pl_prev = pl;
    if (VKA_ENV("DM_VK_DEPTH_FOG_PLANES_HOLD", 0) && pl_used && pl != pl_used && pl != pl_cand) { pl_cand = pl; pl = pl_used; g_dfog_st.pheld++; }
    else { pl_used = pl; pl_cand = 0; }
    uint32_t pa = (uint32_t)pl, pb = (uint32_t)(pl >> 32); float n, f; memcpy(&n, &pa, 4); memcpy(&f, &pb, 4);
    if (!(n > 0 && f > n)) { VRED_ONCE("depth fog: no camera planes from the game (only Ocarina of Time's camera hook gives them): not drawn"); g_dfog_st.planes++; dfog_drop(); return; }
    uint32_t w = src->w, h = src->h;
    VkImageView cv = vka_view(src, src->f.view ? src->f.view : src->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, NULL);
    VkImageView dv = vka_view(d, d->f.view ? d->f.view : d->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, g_dfog.dlv, 1, 0, 1, NULL);
    if (!cv || !dv) { dfog_drop(); return; }
    d->sampled_read = 1; if (d->par) d->par->sampled_read = 1;
    vka_dc_note_read(d, VK_IMAGE_ASPECT_DEPTH_BIT);   // the depth is read after its pass: its store is kept (DM_VK_STORE_DC)
    long rgb = dfog_rgb("DM_VK_DEPTH_FOG_RGB", 0xa0a8b0), hrgb = dfog_rgb("DM_VK_DEPTH_FOG_HORIZON_RGB", 0xc8d8e8);
    int style = VKA_ENV("DM_VK_DEPTH_FOG_STYLE", 0) != 0;
    int anim = VKA_ENVF("DM_VK_DEPTH_FOG_ANIM", 0.0) >= 0.5;
    int nebel = nebel_on() && g_nebel_pipe, day = nebel || VKA_ENVF("DM_VK_DEPTH_FOG_DAY", 0.0) >= 0.5;
    if (day && !(src->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) { VRED_ONCE("depth fog day: src image not sampled: day haze off"); day = nebel = 0; }
    float rays = nebel ? (float)VKA_ENVF("DM_VK_NEBEL_RAYS", 0.0) : 0.0f;
    int wind = day && (VKA_ENVF("DM_VK_DEPTH_FOG_WIND", 0.0) >= 0.5 || rays > 0.0f);   // the shafts read the scene copy too
    if (wind && !(src->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) { VRED_ONCE("depth fog wind: src image not a transfer source: wind off"); wind = 0; }
    // DM_OOT_PANO (vka_pano.h), by day: the frame's own camera and planes (a picture frame decodes its depth with the full far plane fdec); binding 4 holds zeros without it
    float pub[48] = {0}, ppc[20], fdec = f; int pmode = day && pano_on() && (!g_pano.tried || g_pano.ok) ? pano_frame(&n, &f, &fdec, pub, ppc) : 0;
    // DM_OOT_PANO_NIGHT=<1..100> (live; unset/0: off, the picture by day only) at night the picture stays behind the fog, which covers it at most this many percent (cn.x)
    if (pmode) { float pn = VKA_ENVF("DM_OOT_PANO_NIGHT", 0.0) / 100.0f; pub[20] = pn > 0 ? (pn < 1 ? pn : 1) : 0; }
    float pcam[20] = {0};   // the average's camera for the sun (vka_depthfog_avg2_comp): right tan, up aspect, forward known
    if (nebel && !nebel_fill(pub, pcam, pmode, n, f)) { nebel = 0; memset(pub + 24, 0, 24 * sizeof *pub); }
    // DM_OOT_GRASS=3 (vka_grass.h): blades from this frame's depth and a half-size copy of its colour, in the haze's pass; only with the haze (its camera block)
    int gscr = vka_grass_scr_on() && nebel, gcopy = 0;
    if (gscr && !(src->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) { VRED_ONCE("oot grass screen: src image not a transfer source (no colour copy): off"); gscr = 0; }
    vka_span ubs;
    if (!vka_scratch(sizeof pub, V.ub_align, &ubs)) { VRED_ONCE("depth fog: no staging for its camera block: not drawn"); dfog_drop(); return; }
    memcpy(ubs.ptr, pub, sizeof pub);
    float anim_amt = 0.0f, anim_t = 0.0f, day_alpha = 0.06f;
    uint64_t t_now = (anim || day) ? now_ns() : 0;
    if (nebel) { if (!g_dfog_t0) g_dfog_t0 = t_now; anim_t = (float)fmod((double)(t_now - g_dfog_t0) * 1e-9, 4096.0); }   // the wisps' time
    if (anim) {
        anim_amt = (float)VKA_ENVF("DM_VK_DEPTH_FOG_ANIM_AMT", 0.7);
        if (!(anim_amt > 0.0f)) anim_amt = 0.0f;
        else if (anim_amt > 1.0f) anim_amt = 1.0f;
        if (!g_dfog_t0) g_dfog_t0 = t_now;
        anim_t = (float)fmod((double)(t_now - g_dfog_t0) * 1e-9, 4096.0);
        if (anim_amt > 0.0f && !g_dfog_anim_logged) { g_dfog_anim_logged = 1; VLOG("depth fog anim: amt %.2f (night rim, A7 warp)", anim_amt); }
    }
    if (day) {
        if (g_dfog_day_last && t_now > g_dfog_day_last) {
            float dt = (float)((double)(t_now - g_dfog_day_last) * 1e-9);
            day_alpha = dt * 2.0f;
            if (day_alpha < 0.02f) day_alpha = 0.02f;
            else if (day_alpha > 0.25f) day_alpha = 0.25f;
        }
        g_dfog_day_last = t_now;
        if (!g_dfog_day_logged) { g_dfog_day_logged = 1; VLOG("depth fog day: world-colour haze on (1x1 avg compute)"); }
    } else {
        g_dfog_day_last = 0;
    }
    float in = VKA_ENVF("DM_VK_DEPTH_FOG_I", 1.0), s = dfog_pct("DM_VK_DEPTH_FOG_START", 50), e = dfog_pct("DM_VK_DEPTH_FOG_END", 95);
    if (g_dfog_dyn.on) {
        float dmin = (float)VKA_ENVF("DM_OOT_DYN_MIN", 120.0), dmax = (float)VKA_ENVF("DM_OOT_DYN_MAX", 300.0);
        float t = dmax > dmin ? (g_dfog_dyn.dist - dmin) / (dmax - dmin) : 1.0f; t = t < 0 ? 0 : t > 1 ? 1 : t;
        float s_lo = s * 0.5f, e_lo = e < 0.88f ? e : 0.88f;
        s = s_lo + t * (s - s_lo);
        e = e_lo + t * (e - e_lo);
        if (f - n > g_dfog_dyn.dist) { float k = g_dfog_dyn.dist / (f - n); s *= k; e *= k; }   // fractions of the fog's distance, not of the cut beyond it
    }
    if (e <= s) e = s + 0.01f;
    float pv[6] = {1, 0, 0, 1, 0, 0};
    float pf[18] = {(rgb >> 16 & 255) / 255.0f * in, (rgb >> 8 & 255) / 255.0f * in, (rgb & 255) / 255.0f * in, op / 100.0f,
                    (hrgb >> 16 & 255) / 255.0f * in, (hrgb >> 8 & 255) / 255.0f * in, (hrgb & 255) / 255.0f * in, anim_amt,
                    n, f, s, e, (float)VKA_ENV("DM_VK_DEPTH_FOG_SKY", 1), vka_depth_zero() ? 0.0f : 1.0f, (float)style, anim_t, (float)day, 0.0f};   // (the depth's convention: nvnDeviceSetDepthMode)
    vka_disp_settle(g_cb);
    // No render pass is open here (ndsr_bypass runs before vkCmdBeginRendering); upload noise & clear 1x1 avg once and always bind bindings 1+2, else disable depth fog completely.
    if (!g_dfog_n_up && !dfog_noise_upload()) { g_dfog_pipe = VK_NULL_HANDLE; dfog_drop(); return; }
    if (pmode && !pano_init()) { pmode = 0; memset(ubs.ptr, 0, sizeof pub); }
    // DM_VK_DEPTH_FOG_CAP=<1..100> (live; unset/0: off) the fog in front of the cut at most this opaque, full only in the edge band (d 0.93..1): a dark wood counts as night
    // (day share from brightness) and the 45 m fog of DM_OOT_DYNAMIC_FOG became a brown wall (Kokiri, 30.11.); in the camera block's free ck.w (zeros otherwise: as before)
    { float cap = VKA_ENVF("DM_VK_DEPTH_FOG_CAP", 0.0) / 100.0f; ((float *)ubs.ptr)[19] = cap > 0 ? (cap < 1 ? cap : 1) : 0; }
    if (day) {
        if (pmode) pano_gpu_pre();   // last picture's save, a clear or a loaded cell
        // B1: wait for scene colour + depth writes (and any prior fragment read of g_dfog_avg) before compute samples src & depth.
        vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        VkDescriptorImageInfo cii[3] = {{g_dfog_smp, cv, VK_IMAGE_LAYOUT_GENERAL}, {g_dfog_smp, dv, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, g_dfog_avgv, VK_IMAGE_LAYOUT_GENERAL}};
        VkWriteDescriptorSet cwr[3] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &cii[0]},
                                       {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &cii[1]},
                                       {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &cii[2]}};
        float pc_avg[20] = {day_alpha, n, pmode ? fdec : f, vka_depth_zero() ? 0.0f : 1.0f};
        memcpy(pc_avg + 4, pcam + 4, 16 * sizeof *pc_avg);
        // Like nf_pass: vka_dyn_invalidate() at end of this pass clears g_pd[1].n = 0; subsequent game compute dispatches re-bind their own pipeline.
        vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dfog_cpipe);
        vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dfog_clay, 0, 3, cwr);
        vk.vkCmdPushConstants(g_cb, g_dfog_clay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc_avg, pc_avg);
        vk.vkCmdDispatch(g_cb, 1, 1, 1);
        if (pmode) pano_gpu_post(cwr, pmode == 2 ? ppc : NULL, w, h);   // the picture (from the same src and depth), the average's readback
    }
    if ((wind || gscr) && dfog_wind_img((w + 1) / 2, (h + 1) / 2)) {
        // scene colour written (and last frame's fog draw done reading the copy) before the blit; the barrier below makes the copy visible to the fog draw
        vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | (gscr ? VK_PIPELINE_STAGE_VERTEX_SHADER_BIT : 0),
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
        VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)w, (int32_t)h, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)g_dfog_w.w, (int32_t)g_dfog_w.h, 1}}};
        vk.vkCmdBlitImage(g_cb, src->img, VK_IMAGE_LAYOUT_GENERAL, g_dfog_w.img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR);
        gcopy = 1;
        if (wind) pf[17] = 1.0f;   // (the grass alone: the haze does not read the copy)
        if (wind && !g_dfog_w.logged) { g_dfog_w.logged = 1; VLOG("depth fog wind: veil on (copy %ux%u)", g_dfog_w.w, g_dfog_w.h); }
    }
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | (day ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : 0) |
                      (gcopy ? VK_PIPELINE_STAGE_TRANSFER_BIT : 0),
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | (day ? VK_ACCESS_SHADER_WRITE_BIT : 0) | (gcopy ? VK_ACCESS_TRANSFER_WRITE_BIT : 0),
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | (gscr ? VK_PIPELINE_STAGE_VERTEX_SHADER_BIT : 0),
                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    VkRect2D area = {{0, 0}, {w, h}}; VkViewport v = {0, 0, (float)w, (float)h, 0, 1};
    VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = cv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = area, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &a};
    // binding 3 always bound (the noise when there is no copy); the copy goes through the linear repeat sampler, the shader clamps its coordinate
    VkDescriptorImageInfo ii[5] = {{g_dfog_smp, dv, VK_IMAGE_LAYOUT_GENERAL}, {g_dfog_nsmp, g_dfog_nv, VK_IMAGE_LAYOUT_GENERAL}, {g_dfog_smp, g_dfog_avgv, VK_IMAGE_LAYOUT_GENERAL},
                                   {g_dfog_nsmp, pf[17] > 0.5f ? g_dfog_w.v : g_dfog_nv, VK_IMAGE_LAYOUT_GENERAL}, {g_dfog_nsmp, pmode ? g_pano.v : g_dfog_nv, VK_IMAGE_LAYOUT_GENERAL}};
    VkDescriptorBufferInfo ubi = {ubs.buf, ubs.off, sizeof pub};
    VkWriteDescriptorSet wr[6] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[0]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[1]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[2]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 3, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[3]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 4, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &ubi},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 5, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[4]}};
    vk.vkCmdBeginRendering(g_cb, &ri);
    if (gscr) vka_grass_scr_draw(dv, g_dfog_smp, gcopy ? g_dfog_w.v : VK_NULL_HANDLE, g_dfog_nsmp, &ubi, n, pf[13], w, h);   // before the haze: it lies over the blades
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, nebel ? g_nebel_pipe : p);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dfog_lay, 0, 6, wr);
    vk.vkCmdPushConstants(g_cb, g_dfog_lay, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pv, pv);
    vk.vkCmdPushConstants(g_cb, g_dfog_lay, VK_SHADER_STAGE_FRAGMENT_BIT, 32, sizeof pf, pf);
    vk.vkCmdSetViewport(g_cb, 0, 1, &v); vk.vkCmdSetScissor(g_cb, 0, 1, &area);
    vk.vkCmdDraw(g_cb, 3, 1, 0, 0);
    vk.vkCmdEndRendering(g_cb);
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    vka_dyn_invalidate();   // its pipeline replaced the draws' state
    vka_img_written(src);
    if (!g_dfog_n++) VLOG("depth fog (ndsr_bypass): first over tid %u %ux%u (depth serial %llu level %u), planes %.3f..%.1f (%s depth), %d %% from %.0f to %.0f %% of the range, colour %06lx x %.2f",
                          src_tid, w, h, (unsigned long long)d->serial, g_dfog.dlv, n, f, vka_depth_zero() ? "near-0" : "GL", op, s * 100, e * 100, rgb, in);
    if (age) g_dfog_st.held++;
    else { g_dfog_st.fresh++; g_dfog_st.swap += g_dfog_last.serial && g_dfog_last.serial != d->serial; g_dfog_last.serial = d->serial; g_dfog_last.p = d; g_dfog_last.frame = vka_frame(); g_dfog_last.dlv = g_dfog.dlv; g_dfog_last.w = g_dfog.w; g_dfog_last.h = g_dfog.h; }
    dfog_drop();
}
// At a pass's end: the scene pass's D32 depth is held via vka_tex_ref for ndsr_bypass()
static void dfog_pass_end(void) {
    int op = dfog_opacity();
    if ((op <= 0 || op > 100) && !vka_grass_b_on() && !vka_grass_c_on() && !vka_impostor_on()) return;   // (the grass draws only while the fog runs: review 03.12.; DM_VK_GRASS_B needs the scene depth too)
    if (R.ncolor != 1 || R.nci != 1 || !R.cim[0] || !R.dim || R.cf[0] != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || R.df != VK_FORMAT_D32_SFLOAT || R.samples > 1) return;
    vka_img *c = R.cim[0], *d = R.dim; uint32_t w = c->w >> R.clv[0], h = c->h >> R.clv[0], dlv = 0;
    if (!(d->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) { VRED_ONCE("depth fog: the scene's D32 depth is not sampled (format features): no fog"); return; }
    while (dlv + 1 < d->levels && (d->w >> dlv) > w) dlv++;
    if (w < 256 || (d->w >> dlv) != w || (d->h >> dlv) != h) return;   // the scene, not a cube face or a reduction
    if (g_dfog_cfr != vka_frame()) { g_dfog_cfr = vka_frame(); g_dfog_nc = 0; }
    uint64_t cs = dfog_root(c); int i = 0;
    while (i < g_dfog_nc && g_dfog_c[i].cser != cs) i++;
    if (i == (int)(sizeof g_dfog_c / sizeof *g_dfog_c)) return;
    if (i == g_dfog_nc) g_dfog_nc++;
    else if (g_dfog_c[i].dser != d->serial) {   // the same colour drawn again with another depth: the later one is taken, unless the kept one is the depth the fog used the frame
        g_dfog_st.redepth++;                     // before (DM_VK_DEPTH_FOG_STICKY, live, default 1): a single frame took another pass's depth and the haze over far hills was gone (M12, 29.11.)
        if (VKA_ENV("DM_VK_DEPTH_FOG_STICKY", 1) && g_dfog_c[i].dser == g_dfog_last.serial) return;
    }
    g_dfog_c[i].cser = cs; g_dfog_c[i].dser = d->serial; g_dfog_c[i].dp = d; g_dfog_c[i].dlv = dlv; g_dfog_c[i].w = w; g_dfog_c[i].h = h; g_dfog_lastc = i;
}

void vka_ct_hook(VkCommandBuffer cb, int kind) {
    if (kind >= 0 && kind < 13 && cb == g_cb) g_ct_seen[kind]++;
    if (cb != g_cb || g_rp_open) return;
    if (!g_ct_src) {
        vka_ub_carry_flush();
        vka_xfer_flush(cb, kind >= 0 && kind <= 2 ? 1 : 2);
        return;
    }   // (DM_VK_UB_CARRY: nothing since the last barrier into compute / transfer)
    { static int skip = -1; if (skip < 0) skip = VKA_ENV("DM_VK_CT_SKIP", 0); if (kind >= 0 && kind < 13 && (skip >> kind & 1)) { vka_xfer_flush(cb, kind <= 2 ? 1 : 2); return; } }   // (probe: no barrier before these kinds, bit = kind)
    if (kind >= 0 && kind < 13) g_ct_n[kind]++;
    { static int lim = -1; if (lim < 0) lim = VKA_ENV("DM_VK_CT_LOG", 0); if (lim > 0) { lim--; VLOG("ct barrier before %s, frame %llu, pass %llu", kind >= 0 && kind < 13 ? g_ct_kind[kind] : "?", (unsigned long long)vka_frame(), (unsigned long long)vka_n_rp); } }
    VkPipelineStageFlags src = g_ct_src; VkAccessFlags acc = g_ct_acc; g_ct_src = 0; g_ct_acc = 0;
    vka_stage_barrier(g_cb, src, acc, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    vka_ub_carry_flush();   // DM_VK_UB_CARRY: the carried uniform updates now, behind this barrier (their copies come back here with nothing pending)
    vka_xfer_flush(cb, kind >= 0 && kind <= 2 ? 1 : 2);
}
// A pass about to begin over these targets: the deferred barrier first when they meet what it holds back
static void def_pass_begin(void) {
    if (!def_on()) return;
    for (int i = 0; i < R.nci; i++) { if (!R.cim[i]) continue; dsub s; dsub_of(&s, R.cim[i], R.clv[i], 1, R.cl0[i], R.layers ? R.layers : 1);
        if (def_meets(&s, g_def.w, g_def.nw, g_def.ow) || def_meets(&s, g_def.r, g_def.nr, g_def.orr)) { def_flush(); return; } }
    if (R.dim) { dsub s; dsub_of(&s, R.dim, 0, UINT32_MAX, 0, UINT32_MAX);
        if (def_meets(&s, g_def.w, g_def.nw, g_def.ow) || def_meets(&s, g_def.r, g_def.nr, g_def.orr)) { def_flush(); return; } }
    g_def.kept++;
}
static void tm_pass_end(void);   // (DM_VK_TILE_MEM, "Tile memory" below)
void vka_rp_end_at(const char *file, int line) {
    if (PC.n) pc_flush();
    if (!R.on) return;
    g_rp_epoch++;
    g_end_f = file; g_end_l = line;
    if (g_zlog_pass && zlog_room()) VLOG("zlog pass %llu end", (unsigned long long)vka_n_rp);
    g_zlog_pass = 0;
    vka_oq_pass_end();   // an occlusion query active in the pass ends inside it
    if (R.tm_pend || R.tm_seen) tm_pass_end();   // DM_VK_TILE_MEM
    if (R.classic) vk.vkCmdEndRenderPass(g_cb); else vk.vkCmdEndRendering(g_cb);
    g_rp_open = 0;
    if (vka_gp_active && VKA_ENV("DM_VK_GPUPROF_PASS", 0)) vka_gp_mark(g_cb, "pass end", 0);   // DM_VK_GPUPROF_PASS: each render pass its own step (no barrier, a timestamp)
    // DM_VK_PASS_BAR (live): 0 = none (probe), 1 = full ALL_COMMANDS, 3 = as 2 without compute / transfer (probe), 4 = as 2 but deferred ("Deferred pass barrier" above),
    // 5 = as 3 with the compute / transfer half made once before the next dispatch or transfer (vka_ct_hook),
    // 2 = attachment writes -> frag/attachment/compute/transfer (vertex/tess/geom synced lazily when reading a pending target)
    int pb_def = V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY ? 2 : 1;
    int pb = VKA_ENV("DM_VK_PASS_BAR", pb_def);
    if ((pb == 4 || pb == 6) && !R.swrite && !R.nbc && (R.nci || R.df || R.sf)) {
        VkPipelineStageFlags src = (R.nci ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT : 0) | ((R.df || R.sf) ? VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT : 0);
        VkAccessFlags srcA = (R.nci ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : 0) | ((R.df || R.sf) ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0);
        g_def.src |= src; g_def.srcA |= srcA;
        if (pb == 6) { g_ct_src |= src; g_ct_acc |= srcA; }   // (vka_ct_hook covers compute/transfer without flushing graphics passes)
        for (int i = 0; i < R.nci; i++) if (R.cim[i]) { dsub s; dsub_of(&s, R.cim[i], R.clv[i], 1, R.cl0[i], R.layers ? R.layers : 1); def_add(g_def.w, &g_def.nw, &g_def.ow, &s); if (R.cim[i]->in_pool) g_def.w_pool = 1; }
        if (R.dim) { dsub s; dsub_of(&s, R.dim, 0, UINT32_MAX, 0, UINT32_MAX); def_add(g_def.w, &g_def.nw, &g_def.ow, &s); if (R.dim->in_pool) g_def.w_pool = 1; }
        if (R.nci + (R.dim != NULL) == 0) g_def.ow = 1;   // (targets not known: whatever comes next waits)
        vka_gbar_pass_bar(-1);   // (DM_VK_GBAR_PASS: its writes are not synced yet)
        g_vtx_pend_src |= g_def.src; g_vtx_pend_acc |= g_def.srcA;   // vertex-stage reads: as for 2
        for (int i = 0; i < R.nci; i++) pend_im_add(R.cim[i]);
        pend_im_add(R.dim);
    } else if (pb == 1 || (pb >= 2 && (R.swrite || R.nbc))) {
        def_flush();
        if (pb == 1 && !R.nbc) {
            // (BananaNative) Order attachment and graphics shader writes before later work: scoped to the pass's own writes (DM_VK_BAR_SCOPED=0: the full barrier)
            VkPipelineStageFlags src = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            VkAccessFlags acc = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            if (R.df || R.sf) { src |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT; acc |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT; }
            if (R.swrite) { src |= VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT; acc |= VK_ACCESS_SHADER_WRITE_BIT; }
            vka_barrier_stages(g_cb, src, acc, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
        } else vka_barrier(g_cb);
        vka_rp_synced();
    } else if (pb >= 2) {
        def_flush();   // (switched from 4 live: what it held back first)
        VkPipelineStageFlags src = (R.nci ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT : 0) | ((R.df || R.sf) ? VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT : 0);
        VkAccessFlags srcA = (R.nci ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : 0) | ((R.df || R.sf) ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0);
        if (src) {
            // 3 (probe, live): fragment and attachment stages only, compute / transfer readers of the pass's targets left unsynced. Whether TotK's ~130 mip passes a
            // frame cost the barrier's breadth or the dependency itself (2026-11-18: PASS_BAR=0 took its 9-frame spike 76 -> 20 ms GPU but flickered)
            VkPipelineStageFlags dst = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                       VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                                       (pb == 3 || pb == 5 ? 0 : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkAccessFlags dstA = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                                 (pb == 3 || pb == 5 ? 0 : VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
            int gp = pb == 2 && vka_gbar_pass_on();   // DM_VK_GBAR_PASS: this barrier stands in for the game's full one, so shader stores into the targets after it wait too
            if (gp) dstA |= VK_ACCESS_SHADER_WRITE_BIT;
            vka_gbar_pass_bar(pb == 2);
            vka_stage_barrier(g_cb, src, srcA, dst, dstA);
            vka_gbar_pass_bar(0);
            if (pb != 2) vka_gbar_pass_bar(-1);   // (3 / 5: compute and transfer left out)
            if (pb == 5) { g_ct_src |= src; g_ct_acc |= srcA; }   // (vka_ct_hook)
            g_vtx_pend_src |= src; g_vtx_pend_acc |= srcA;   // (pb 4 defers this barrier instead: above)
            for (int i = 0; i < R.nci; i++) pend_im_add(R.cim[i]);
            pend_im_add(R.dim);
        } else {   // (no attachments written: nothing to sync, g_po kept)
            vka_gbar_pass_bar(1);
            vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, 0);
            vka_gbar_pass_bar(0);
        }
    }
    vka_fgui_pass_end(g_cb);   // the pre-UI / UI layer snapshots at their passes' ends (vka_fgui.c)
    vka_xp_ts(g_cb, 1);
    bcrt_flush();        // block-compressed targets drawn through shadows: their blocks back (bcrt_attach)
    if (!ub_carry()) ub_flush();   // inline uniform updates deferred during the pass: copied into placed guest RAM (or carried on: DM_VK_UB_CARRY)
    vka_tf_flush(g_cb);  // what the pass's draws captured by transform feedback: copied into the game's buffers (vka_tf.c)
    R.on = 0; vka_tex_feedback(NULL, NULL, 0);
    vka_crumb(g_cb, CR_PASS_END, (uint64_t)R.area.extent.width << 32 | R.area.extent.height);   // DM_VK_CRUMBS=2
    if (vka_nan_on()) vka_nan_pass(g_cb, R.cim, R.clv, R.cl0, R.nci);
    vka_ctl_pass_end(g_cb, R.cim, R.clv, R.cl0, R.nci);   // "passdump" in the control file
    dfog_pass_end();     // DM_VK_DEPTH_FOG
    pmd_flush();         // DM_VK_PM_DISPATCH: the dispatches kept while it was open
}
// The format colour attachment im of the open pass is written in (its view's: a texture may share an image of another format of the same texel size), and its texture's
// serial; VK_FORMAT_UNDEFINED = not an attachment of the pass (vka_fgui.c)
VkFormat vka_rp_att_fmt(const vka_img *im, uint64_t *tex) {
    for (int i = 0; i < R.nci; i++) if (R.cim[i] == im) { if (tex) *tex = R.cts[i]; return R.cwf[i]; }
    if (tex) *tex = 0;
    return VK_FORMAT_UNDEFINED;
}
static void rt_peek(const char *what, int i, const tex_t *t, const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl);   // DM_VK_TEX_PEEK
static void rt_range(const vka_img *im, const view_t *v, int has_v, uint32_t *lv, uint32_t *l0, uint32_t *nl);
// Block-compressed textures as render targets. A GPU block encoder (agl's BC4 encoder; Ocarina of Time fills a 64x64x64 BC4 volume one depth plane a pass) draws into
// a BC texture through a view in an uncompressed format of the block's size (RGBA16UI for BC4's 8-byte blocks), one texel per 4x4 block: on the Switch the view's texels are
// the texture's blocks. Vulkan attaches no compressed image, so such a pass draws into an uncompressed shadow of blocks x blocks in the view's format (a texture of the
// replay's own, one per format, size and layer count), filled from the texture's level (or its layers, or a 3D texture's depth planes) by a copy before the pass and copied
// back after it (a texel of one is a block of the other). Partial edge blocks transfer through scratch storage so the compressed image region stays inside its mip.
// DM_VK_BC_RT=0: none (the earlier behaviour)
static int bc_fmt(const vka_fmt *f) { return f->bw > 1 || f->bh > 1; }   // (vka_tex.c compressed)
static struct { int fmt; uint32_t w, h, nl; uint16_t go; tex_t t; } g_bcsh[16]; static int g_nbcsh;   // (the recording thread only)
// go: the GOB order of the texture drawn through it (nvn_texdesc.gob_order): the shadow stands for that texture's blocks, so it takes its order
static vka_img *bcrt_shadow(int fmt, uint32_t w, uint32_t h, uint32_t nl, uint16_t go) {
    int k = 0; while (k < g_nbcsh && !(g_bcsh[k].fmt == fmt && g_bcsh[k].w == w && g_bcsh[k].h == h && g_bcsh[k].nl == nl && g_bcsh[k].go == go)) k++;
    if (k == g_nbcsh) {
        if (k == 16) { VRED_ONCE("block-compressed render targets: more than 16 shadow shapes: the rest are not drawn into"); return NULL; }
        tex_t *t = &g_bcsh[k].t; memset(t, 0, sizeof *t);
        t->d.target = nl > 1 ? NVN_TEXTURE_TARGET_2D_ARRAY : NVN_TEXTURE_TARGET_2D; t->d.format = (uint32_t)fmt; t->d.width = w; t->d.height = h; t->d.depth = nl; t->d.levels = 1; t->d.gob_order = go;
        nvn_tex_layout(&t->d, &t->L); t->serial = nvn_new_serial();
        g_bcsh[k].fmt = fmt; g_bcsh[k].w = w; g_bcsh[k].h = h; g_bcsh[k].nl = nl; g_bcsh[k].go = go; g_nbcsh++;
        VLOG("block-compressed render target: a shadow of %ux%u x%u in NVN format %#x (serial %llu)", w, h, nl, (unsigned)fmt, (unsigned long long)t->serial);
    }
    return vka_tex_get(&g_bcsh[k].t, g_cb);   // (looked up each time: the image may have been let go and made again)
}
static VkImageCopy bcrt_region(const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl, uint32_t bw, uint32_t bh, int back) {
    int is3d = im->d.target == NVN_TEXTURE_TARGET_3D;
    VkImageSubresourceLayers bc = {VK_IMAGE_ASPECT_COLOR_BIT, lv, is3d ? 0 : l0, is3d ? 1 : nl}, sh = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, nl};
    VkOffset3D bo = {0, 0, is3d ? (int32_t)l0 : 0}, so = {0, 0, 0};
    // The extent is in the source's texels: the compressed level's size copying in, the shadow's blocks copying back; a 3D texture's depth planes are the shadow's layers
    VkExtent3D ex = back ? (VkExtent3D){bw, bh, is3d ? nl : 1} : (VkExtent3D){bw * im->f.bw, bh * im->f.bh, is3d ? nl : 1};
    return back ? (VkImageCopy){sh, so, bc, bo, ex} : (VkImageCopy){bc, bo, sh, so, ex};
}
static void bcrt_copy(vka_img *im, vka_img *shadow, uint32_t lv, uint32_t l0, uint32_t nl,
                      uint32_t bw, uint32_t bh, vka_span tail, int back) {
    VkImageCopy rc = bcrt_region(im, lv, l0, nl, bw, bh, back);
    if (!tail.buf) {
        vk.vkCmdCopyImage(g_cb, back ? shadow->img : im->img, VK_IMAGE_LAYOUT_GENERAL,
                          back ? im->img : shadow->img, VK_IMAGE_LAYOUT_GENERAL, 1, &rc);
        return;
    }
    VkImageCopy forward = bcrt_region(im, lv, l0, nl, bw, bh, 0);
    VkBufferImageCopy bc = {.bufferOffset = tail.off, .imageSubresource = forward.srcSubresource,
        .imageOffset = forward.srcOffset, .imageExtent = {im->w >> lv ? im->w >> lv : 1, im->h >> lv ? im->h >> lv : 1, forward.extent.depth}};
    VkBufferImageCopy sh = {.bufferOffset = tail.off, .imageSubresource = forward.dstSubresource, .imageExtent = {bw, bh, 1}};
    vk.vkCmdCopyImageToBuffer(g_cb, back ? shadow->img : im->img, VK_IMAGE_LAYOUT_GENERAL, tail.buf, 1, back ? &sh : &bc);
    vka_barrier(g_cb);
    vk.vkCmdCopyBufferToImage(g_cb, tail.buf, back ? im->img : shadow->img, VK_IMAGE_LAYOUT_GENERAL, 1, back ? &bc : &sh);
}
// The shadow's view for colour target i of a pass, or VK_NULL_HANDLE (not this case, or it cannot: logged); *f the view's format, *shp the shadow
static VkImageView bcrt_attach(const p_set_rt *rt, int i, vka_img *im, const vka_fmt *f, uint32_t *w, uint32_t *h, uint32_t *nlo, vka_img **shp) {
    if (!VKA_ENV("DM_VK_BC_RT", 1) || !(rt->has_cview[i] && rt->cview[i].set_format) || !bc_fmt(&im->f) || f->kind >= 3 || bc_fmt(f) || f->bpb != im->f.bpb) return VK_NULL_HANDLE;
    if (vka_bc_shim(im)) { VRED_ONCE("block-compressed render target in BC6H / BC7 under the pvrplaced shim (an RGBA image there, no block copy): not drawn into"); return VK_NULL_HANDLE; }
    uint32_t lv, l0, nl; rt_range(im, &rt->cview[i], rt->has_cview[i], &lv, &l0, &nl);
    if (lv >= im->levels || !nl || R.nbc == 8) return VK_NULL_HANDLE;
    uint32_t mw = im->w >> lv ? im->w >> lv : 1, mh = im->h >> lv ? im->h >> lv : 1;
    uint32_t bw = (mw + im->f.bw - 1) / im->f.bw, bh = (mh + im->f.bh - 1) / im->f.bh;
    vka_span tail = {0};
    if ((mw % im->f.bw || mh % im->f.bh) && !vka_scratch((VkDeviceSize)bw * bh * nl * im->f.bpb, im->f.bpb, &tail)) {
        VRED_ONCE("block-compressed render target: no scratch storage for the partial blocks at level %u", lv);
        return VK_NULL_HANDLE;
    }
    vka_img *sh = bcrt_shadow(rt->cview[i].format, bw, bh, nl, im->d.gob_order);
    if (!sh || !(sh->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) { VRED_ONCE("block-compressed render target: no shadow image of NVN format %#x: not drawn into", rt->cview[i].format); return VK_NULL_HANDLE; }
    if (!vka_tex_own(im, g_cb) || !vka_tex_own(sh, g_cb)) return VK_NULL_HANDLE;
    VkImageView v = vka_view(sh, f->view, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, nl, NULL);
    if (!v) return VK_NULL_HANDLE;
    vka_barrier(g_cb);
    bcrt_copy(im, sh, lv, l0, nl, bw, bh, tail, 0);   // what the texture holds, for a pass that loads it or covers only part of it
    vka_barrier(g_cb);
    R.bc[R.nbc++] = (typeof(R.bc[0])){im, sh, lv, l0, nl, bw, bh, tail};
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOG("block-compressed render target: texture serial %llu (NVN format %#x, %ux%u level %u, layers or planes %u+%u) drawn through a %ux%u shadow in NVN format %#x",
        (unsigned long long)im->serial, im->d.format, mw, mh, lv, l0, nl, bw, bh, rt->cview[i].format);
    *w = bw; *h = bh; *nlo = nl; *shp = sh;
    return v;
}
static void bcrt_flush(void) {   // the shadows' blocks into their textures (after the pass's barrier)
    if (!R.nbc) return;
    for (int k = 0; k < R.nbc; k++) {
        const typeof(R.bc[0]) *a = &R.bc[k];
        bcrt_copy(a->im, a->sh, a->lv, a->l0, a->nl, a->bw, a->bh, a->tail, 1);
        vka_img_written(R.bc[k].im);
    }
    R.nbc = 0; if (VKA_ENV("DM_VK_XFER_BAR", vka_xfer_bar_def())) vka_xfer_barrier(g_cb); else vka_barrier(g_cb);
}
static void rt_range(const vka_img *im, const view_t *v, int has_v, uint32_t *lv, uint32_t *l0, uint32_t *nl) {
    *lv = has_v && v->set_levels ? v->base_level : 0;
    *l0 = has_v && v->set_layers ? v->min_layer : 0;
    if (!vka_img_lv(im, lv)) { *lv = im->levels; *nl = 0; return; }   // a level the image leaves out (a sparse texture's unmapped levels)
    uint32_t all = vka_img_slices(im, *lv);
    *nl = has_v && v->set_layers && v->nlayers ? v->nlayers : all - (*l0 < all ? *l0 : 0);
    if (*l0 + *nl > all) *nl = *l0 < all ? all - *l0 : 0;
}
// Targets a draw or clear did not fit a narrowed area of (vka_rp_area.h vka_rpa_miss): from a set's 2nd miss, it keeps the full area for the rest of the submission (each of the
// ink map's ~600 occlusion queries has its own scissor, so narrowing again would end the pass for every one)
static struct { rt_key k[VKA_RPA_MISS_MAX]; vka_rpa_miss m; } g_miss;
static uint64_t g_rpa_cut, g_rpa_drawend, g_rpa_clearend;   // passes narrowed, ended by a draw outside the area, by a clear outside it (vka_rp_area_stats)
static void rp_miss_reset(void) { vka_rpa_miss_reset(&g_miss.m); }   // a new submission starts the counts again (a later pass on those targets may narrow once more)
static int rp_miss_find(const rt_key *k) { for (int i = 0; i < VKA_RPA_MISS_MAX; i++) if (g_miss.m.n[i] && rt_key_same(&g_miss.k[i], k)) return i; return -1; }
static int rp_miss_held(const p_set_rt *rt, int has_rt) {   // targetless passes are never noted (rp_miss_note), so never held
    if (!has_rt) return 0;
    if (g_miss.m.hold_all) return 1;
    rt_key k = rt_key_of(rt, 1);
    return vka_rpa_miss_held(&g_miss.m, rp_miss_find(&k));
}
static void rp_miss_note(const rt_key *k) {
    if (!k->has) return;
    int slot = rp_miss_find(k), out = vka_rpa_miss_note(&g_miss.m, slot);
    if (out >= 0 && out != slot) g_miss.k[out] = *k;
}
// What a draw can reach (vka_rp_area.h): viewport 0 unless its fragments can spill past it (vp_unbound), and the scissor
static vka_rpa_draw rp_reach(const vka_dstate *d, const p_scissor *sc, int has_sc, int vp_unbound) {
    vka_rpa_draw r = {d->has_vp && !vp_unbound, {d->vp[0][0], d->vp[0][1], d->vp[0][2], d->vp[0][3]}, has_sc, {0, 0, 0, 0}};
    if (has_sc) { r.sc[0] = sc->x; r.sc[1] = sc->y; r.sc[2] = sc->w; r.sc[3] = sc->h; }
    return r;
}
// Whether a draw stays inside a narrowed renderArea (R.area_cut: the DM_VK_RP_AREA mode that narrowed it): a draw outside it ends the pass so the next one opens over its own area
static int rp_area_fits(const p_scissor *sc, int has_sc, const vka_dstate *d, const p_set_rt *rt, int has_rt, int vp_unbound) {
    if (!R.area_cut || d->rast_discard) return 1;
    if (R.area_cut == 1) {   // the scissor alone
        if (!has_sc) return 0;
        int64_t x1 = (int64_t)sc->x + sc->w, y1 = (int64_t)sc->y + sc->h;
        if (x1 > R.full_w) x1 = R.full_w; if (y1 > R.full_h) y1 = R.full_h;
        if (x1 <= (int64_t)R.area.extent.width && y1 <= (int64_t)R.area.extent.height) return 1;
    } else {
        vka_rpa_draw r = rp_reach(d, sc, has_sc, vp_unbound);
        if (vka_rpa_fits(&r, R.full_w, R.full_h, R.area.extent.width, R.area.extent.height)) return 1;
    }
    rt_key k = rt_key_of(rt, rt && has_rt); rp_miss_note(&k); g_rpa_drawend++;
    return 0;
}
static int cpu_read(uint64_t addr, void *out, size_t n);
static struct {
    int valid, prim;
    vka_shader *const *sh;
    const p_draw *dw;
    const p_draw_idx *di;
} g_open_cov;
static uint64_t g_ldc_att;
static uint8_t fmt_ch_mask(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT:
    case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_SNORM: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT:
    case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT: return 0x1;
    case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_SNORM: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8_SINT:
    case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16G16_SNORM: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT:
    case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: return 0x3;
    case VK_FORMAT_R32G32B32_SFLOAT: case VK_FORMAT_R32G32B32_UINT: case VK_FORMAT_R32G32B32_SINT:
    case VK_FORMAT_B5G6R5_UNORM_PACK16: case VK_FORMAT_R5G6B5_UNORM_PACK16:
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32: return 0x7;
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SNORM: case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R16G16B16A16_SNORM: case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R32G32B32A32_SFLOAT: case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT:
    case VK_FORMAT_A4B4G4R4_UNORM_PACK16: case VK_FORMAT_A1B5G5R5_UNORM_PACK16:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_A2B10G10R10_SNORM_PACK32: case VK_FORMAT_A2B10G10R10_UINT_PACK32: case VK_FORMAT_A2B10G10R10_SINT_PACK32: return 0xf;
    default: return 0;
    }
}
static int open_draw_covers(const vka_dstate *d, uint32_t w, uint32_t h, const p_scissor *sc, int has_sc, int has_dp, int has_sp) {
    if (!g_open_cov.valid || !VKA_ENV("DM_VK_LOAD_DONT_CARE", 1)) return 0;
    static int ldc_log = -1, ldc_n = 0; if (ldc_log < 0) ldc_log = VKA_ENV("DM_VK_LDC_LOG", 0);
    #define LDC_FAIL(fmt, ...) do { if (ldc_log && ldc_n < 50) { ldc_n++; VLOG("ldc skip %ux%u: " fmt, w, h, ##__VA_ARGS__); } return 0; } while (0)
    if (!d || d->rast_discard || d->poly.mode != NVN_POLYGON_MODE_FILL || d->ms.a2c || d->color.logic_op != NVN_LOGIC_OP_COPY)
        LDC_FAIL("state disc=%d polymode=%d a2c=%d logic=%d", d ? d->rast_discard : -1, d ? d->poly.mode : -1, d ? d->ms.a2c : -1, d ? d->color.logic_op : -1);
    const vka_shader *vs = g_open_cov.sh[0], *fs = g_open_cov.sh[1];
    if (!vs || !fs || g_open_cov.sh[2] || g_open_cov.sh[3] || g_open_cov.sh[4] || !vs->vs_cov.ok || fs->fs_kill)
        LDC_FAIL("shader vs=%016llx(ok=%d) fs=%016llx(kill=%d) g/t=%d/%d/%d",
                 vs ? (unsigned long long)vs->key : 0ull, vs ? vs->vs_cov.ok : -1,
                 fs ? (unsigned long long)fs->key : 0ull, fs ? fs->fs_kill : -1,
                 g_open_cov.sh[2] != NULL, g_open_cov.sh[3] != NULL, g_open_cov.sh[4] != NULL);
    if ((fs->e->flags & DMSH_VK_F_ALPHA_TEST) && d->color.alpha_func != NVN_ALPHA_FUNC_ALWAYS) LDC_FAIL("alpha_func=%d", d->color.alpha_func);
    if ((has_dp && d->ds.dt && d->ds.df != NVN_DEPTH_FUNC_ALWAYS) || (has_sp && d->ds.st)) LDC_FAIL("ds dp=%d dt=%d df=%d sp=%d st=%d", has_dp, d->ds.dt, d->ds.df, has_sp, d->ds.st);
    int prim = g_open_cov.prim;
    if (prim != NVN_COVER_TRIANGLES && prim != NVN_COVER_TRIANGLE_STRIP) LDC_FAIL("prim=%d", prim);
    const p_draw *dw = g_open_cov.dw; const p_draw_idx *di = g_open_cov.di;
    int n = dw ? dw->count : di->count, inst = dw ? dw->instances : di->instances;
    if (n < 3 || n > 64 || inst < 1 || (dw && dw->first < 0)) LDC_FAIL("n=%d inst=%d", n, inst);
    if (di && (d->restart.on || (di->itype == 0 && !V.idx8))) LDC_FAIL("restart/idx8");
    int isz = di ? (di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4) : 0;
    if (di) { VkBuffer ib; VkDeviceSize io; if (!di->ibuf || !vka_addr(di->ibuf, (uint64_t)isz * (uint64_t)n, &ib, &io, NULL) || (io % (uint64_t)isz)) LDC_FAIL("ibuf"); }
    float vx = d->has_vp ? d->vp[0][0] : 0, vy = d->has_vp ? d->vp[0][1] : 0;
    float vw = d->has_vp ? d->vp[0][2] : (float)w, vh = d->has_vp ? d->vp[0][3] : (float)h;
    uint32_t sw; memcpy(&sw, d->vp_sw[0], 4);
    if (sw != 0 && sw != 0x100) LDC_FAIL("sw=%x", sw);
    int yflip = 0;
    if (vx == 0.f && vy == 0.f && vw == (float)w && vh == (float)h) yflip = 0;
    else if (vx == 0.f && vy == (float)h && vw == (float)w && vh == -(float)h) yflip = 1;
    else LDC_FAIL("vp has=%d %g,%g,%g,%g", d->has_vp, vx, vy, vw, vh);
    const va_st *a = NULL; int nc = 0, half = 0; uint32_t sd = 0; uint64_t base = 0; size_t esz = 0;
    if (vs->vs_cov.attr_mask) {
        uint8_t loc = vs->vs_cov.attr_loc;
        a = loc < 16 && (int)loc < d->nattr ? &d->attr[loc] : NULL;
        if (!a || !a->fmt) LDC_FAIL("attr loc=%u nattr=%d fmt=%#x", loc, d->nattr, a ? a->fmt : 0);
        switch (a->fmt) {
        case NVN_FORMAT_R32F: nc = 1; break; case NVN_FORMAT_RG32F: nc = 2; break; case NVN_FORMAT_RGB32F: nc = 3; break; case NVN_FORMAT_RGBA32F: nc = 4; break;
        case NVN_FORMAT_R16F: nc = 1; half = 1; break; case NVN_FORMAT_RG16F: nc = 2; half = 1; break; case NVN_FORMAT_RGB16F: nc = 3; half = 1; break; case NVN_FORMAT_RGBA16F: nc = 4; half = 1; break;
        default: LDC_FAIL("attr_fmt=%#x", a->fmt);
        }
        uint32_t st = a->stream & 15;
        if (d->stream[st].divisor) LDC_FAIL("divisor");
        sd = d->stream[st].stride; base = d->vbuf[st].address;
        if (!base) LDC_FAIL("vbuf=0");
        esz = (size_t)nc * (half ? 2 : 4);
    }
    float P[64][4]; float z = vka_depth_zero() ? vs->vs_cov.z_vk : vs->vs_cov.z_gl;
    for (int k = 0; k < n; k++) {
        float f[4] = {0};
        if (a) {
            int64_t vi = dw ? (int64_t)dw->first + k : -1;
            if (di) { uint32_t ix = 0; if (!cpu_read(di->ibuf + (uint64_t)k * (uint64_t)isz, &ix, (size_t)isz)) LDC_FAIL("iread"); vi = (int64_t)di->base_vertex + ix; }
            uint32_t st = a->stream & 15;
            if (vi < 0) LDC_FAIL("vneg vi=%lld", (long long)vi);
            if (d->vbuf[st].size && (uint64_t)vi * sd + a->offset + esz > d->vbuf[st].size) {
                if (prim == NVN_COVER_TRIANGLES && k >= 3) { n = k - (k % 3); break; }
                LDC_FAIL("vbounds n=%d k=%d prim=%d vi=%lld sd=%u sz=%llu", n, k, prim, (long long)vi, sd, (unsigned long long)d->vbuf[st].size);
            }
            uint8_t buf[16] = {0};
            if (!cpu_read(base + (uint64_t)vi * sd + a->offset, buf, esz)) LDC_FAIL("vread");
            for (int c = 0; c < nc; c++) {
                if (half) {
                    uint16_t h16; memcpy(&h16, buf + 2 * c, 2);
                    uint32_t sg = (uint32_t)(h16 >> 15) << 31, ex = h16 >> 10 & 31, mn = h16 & 1023, u;
                    u = ex == 0 ? (mn ? 0 : sg) : ex == 31 ? sg | 0x7f800000 | mn << 13 : sg | (ex + 112) << 23 | mn << 13;
                    memcpy(&f[c], &u, 4);
                    if (ex == 0 && mn) f[c] = (sg ? -1.f : 1.f) * (float)mn / 16777216.f;
                } else memcpy(&f[c], buf + 4 * c, 4);
            }
        }
        uint8_t c0 = vs->vs_cov.in_comp[0], c1 = vs->vs_cov.in_comp[1];
        float x0 = (vs->vs_cov.attr_mask & 1) ? vs->vs_cov.mul[0] * (c0 < nc ? f[c0] : 0.f) + vs->vs_cov.add[0] : vs->vs_cov.add[0];
        float y0 = (vs->vs_cov.attr_mask & 2) ? vs->vs_cov.mul[1] * (c1 < nc ? f[c1] : 0.f) + vs->vs_cov.add[1] : vs->vs_cov.add[1];
        P[k][0] = x0; P[k][1] = yflip ? -y0 : y0; P[k][2] = z; P[k][3] = vs->vs_cov.w;
    }
    int front_ccw = (d->poly.front == NVN_FRONT_FACE_CCW) ^ (vka_queue_origin_ll() != 0) ^ (vka_origin_ll() != 0) ^ (sw == 0x100) ^ yflip;
    int scr[4] = {sc ? sc->x : 0, sc ? sc->y : 0, sc ? sc->w : 0, sc ? sc->h : 0};
    float vp4[4] = {0.f, 0.f, (float)w, (float)h};
    int cov = nvn_cover((const float (*)[4])P, n, prim, (int)d->poly.cull, front_ccw, 1, vp4, has_sc, scr, (long)w, (long)h);
    if (!cov) LDC_FAIL("nvn_cover=0 z=%g w=%g p0=(%g,%g) p1=(%g,%g) p2=(%g,%g) cull=%d fccw=%d", z, vs->vs_cov.w, P[0][0], P[0][1], P[1][0], P[1][1], P[2][0], P[2][1], d->poly.cull, front_ccw);
    #undef LDC_FAIL
    return 1;
}
// Tracks cross-frame liveness of depth/stencil (and optional color) attachments for DM_VK_STORE_DC=5/6 (single recording thread).
static uint64_t g_sdc_unexpected;
// The tracker's mode: DM_VK_STORE_DC, or 6 while DM_VK_STORE_DC_SEL bit 4 asks for it (classes chosen in rp_begin)
static int dc_track(void) { int m = VKA_ENV("DM_VK_STORE_DC", 0); return m >= 5 ? m : (VKA_ENV("DM_VK_STORE_DC_SEL", 0) & 16) ? 6 : m; }
static void dc_roll(vka_img *im, uint64_t cf, int rd, int rs, int rc) {
    if (im->dc_frame_cur && im->dc_cur_writes > 0) {
        uint32_t last = im->dc_cur_writes - 1;
        if (rd) {
            if (last < 64) im->dc_cur_req_d |= 1ull << last;
            if (im->dc_cur_tail_disc & 1) { im->dc_cooldown = 16; g_sdc_unexpected++; }
        }
        if (rs) {
            if (last < 64) im->dc_cur_req_s |= 1ull << last;
            if (im->dc_cur_tail_disc & 2) { im->dc_cooldown = 16; g_sdc_unexpected++; }
        }
        if (rc) {
            if (last < 64) im->dc_cur_req_c |= 1ull << last;
            if (im->dc_cur_tail_disc & 4) { im->dc_cooldown = 16; g_sdc_unexpected++; }
        }
        im->dc_prev2_req_d = im->dc_prev_req_d; im->dc_prev2_req_s = im->dc_prev_req_s;
        im->dc_prev2_req_c = im->dc_prev_req_c; im->dc_prev2_writes = im->dc_prev_writes;
        im->dc_prev_req_d = im->dc_cur_req_d;   im->dc_prev_req_s = im->dc_cur_req_s;
        im->dc_prev_req_c = im->dc_cur_req_c;   im->dc_prev_writes = im->dc_cur_writes;
    }
    im->dc_frame_cur = cf;
    im->dc_cur_req_d = im->dc_cur_req_s = im->dc_cur_req_c = 0;
    im->dc_cur_disc_d = im->dc_cur_disc_s = im->dc_cur_disc_c = 0;
    im->dc_cur_writes = 0;
    im->dc_cur_tail_disc = 0;
    if (im->dc_cooldown) im->dc_cooldown--;
}

void vka_dc_note_read(vka_img *im, VkImageAspectFlags asp) {
    if (!im) return;
    int mode = dc_track();
    if (mode < 5) return;
    if (im->par) im = im->par;
    if (im->f.kind < 3 && mode < 6) return;
    uint64_t cf = vka_frame();
    int rd = im->f.kind >= 3 && (asp & VK_IMAGE_ASPECT_DEPTH_BIT) != 0;
    int rs = im->f.kind >= 3 && (asp & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
    int rc = im->f.kind < 3 && (asp & VK_IMAGE_ASPECT_COLOR_BIT) != 0;
    if (im->dc_frame_cur != cf) { dc_roll(im, cf, rd, rs, rc); return; }
    if (!im->dc_cur_writes) return;
    uint32_t w = im->dc_cur_writes - 1;
    if (w >= 64) return;
    if (rd) { im->dc_cur_req_d |= 1ull << w; if (im->dc_cur_disc_d >> w & 1) { im->dc_cooldown = 16; g_sdc_unexpected++; } }
    if (rs) { im->dc_cur_req_s |= 1ull << w; if (im->dc_cur_disc_s >> w & 1) { im->dc_cooldown = 16; g_sdc_unexpected++; } }
    if (rc) { im->dc_cur_req_c |= 1ull << w; if (im->dc_cur_disc_c >> w & 1) { im->dc_cooldown = 16; g_sdc_unexpected++; } }
}

void vka_dc_note_clear(vka_img *im, VkImageAspectFlags asp, int whole) {
    if (!im || dc_track() < 5) return;
    if (!whole) { vka_dc_note_read(im, asp); return; }
    if (im->par) im = im->par;
    if (im->f.kind < 3 && dc_track() < 6) return;
    uint64_t cf = vka_frame();
    if (im->dc_frame_cur != cf) dc_roll(im, cf, 0, 0, 0);
    if (asp & VK_IMAGE_ASPECT_DEPTH_BIT) im->dc_cur_tail_disc &= (uint8_t)~1u;
    if (asp & VK_IMAGE_ASPECT_STENCIL_BIT) im->dc_cur_tail_disc &= (uint8_t)~2u;
    if (asp & VK_IMAGE_ASPECT_COLOR_BIT) im->dc_cur_tail_disc &= (uint8_t)~4u;
}

void vka_dc_pfb_hit(vka_img *im, uint64_t frame) {
    if (!im) return;
    if (im->par) im = im->par;
    im->dc_pfb_read_until = frame + 180;
}

static uint32_t dc_liveness_mask(uint64_t cf, int mode, int n, const VkRenderingAttachmentInfo *ca,
                                 const VkRenderingAttachmentInfo *dp, const VkRenderingAttachmentInfo *sp,
                                 vka_img *const s_im[9], const p_set_rt *rt, int has_rt, int nlate, int area_cut, int nbc, uint32_t allow) {
    uint32_t mask = 0;
    int pfb_on = vka_pfb_layout() != VK_NULL_HANDLE;
    if ((dp || sp) && s_im[8]) {
        vka_img *dim = s_im[8]->par ? s_im[8]->par : s_im[8];
        int rd = dp && (dp->loadOp == VK_ATTACHMENT_LOAD_OP_LOAD || nlate > 0 || area_cut);
        int rs = sp && (sp->loadOp == VK_ATTACHMENT_LOAD_OP_LOAD || nlate > 0 || area_cut);
        if (dim->dc_frame_cur != cf) dc_roll(dim, cf, rd, rs, 0);
        else if (dim->dc_cur_writes > 0) {
            uint32_t prev = dim->dc_cur_writes - 1;
            if (prev < 64) {
                if (rd) { dim->dc_cur_req_d |= 1ull << prev; if (dim->dc_cur_disc_d >> prev & 1) { dim->dc_cooldown = 16; g_sdc_unexpected++; } }
                if (rs) { dim->dc_cur_req_s |= 1ull << prev; if (dim->dc_cur_disc_s >> prev & 1) { dim->dc_cooldown = 16; g_sdc_unexpected++; } }
            }
            dim->dc_cur_tail_disc &= (uint8_t)~3u;
        }
        uint32_t idx = dim->dc_cur_writes++;
        int ok = idx < 64 && !area_cut && !nlate && dim->layers == 1 && dim->levels == 1 && dim->dc_frames >= 4 && dim->dc_cooldown == 0 &&
                 dim->dc_pfb_read_until < cf && (pfb_on || !dim->in_pool) &&
                 dim->dc_prev_writes > 0 && idx < dim->dc_prev_writes && dim->dc_prev_writes == dim->dc_prev2_writes &&
                 dim->dc_prev_req_d == dim->dc_prev2_req_d && dim->dc_prev_req_s == dim->dc_prev2_req_s;
        if (ok) {
            if (dp && (allow >> 8 & 1) && !(dim->dc_prev_req_d >> idx & 1)) {
                mask |= 1u << 8; dim->dc_cur_disc_d |= 1ull << idx;
                if (idx == dim->dc_prev_writes - 1) dim->dc_cur_tail_disc |= 1;
            }
            if (sp && (allow >> 9 & 1) && !(dim->dc_prev_req_s >> idx & 1)) {
                mask |= 1u << 9; dim->dc_cur_disc_s |= 1ull << idx;
                if (idx == dim->dc_prev_writes - 1) dim->dc_cur_tail_disc |= 2;
            }
        }
    }
    if (mode >= 6 && !nbc && has_rt && rt) {
        for (int i = 0; i < n && i < 8; i++) {
            if (!ca[i].imageView || !s_im[i] || !rt->color[i]) continue;
            if (vka_is_window_tex(rt->color[i]->serial)) continue;
            vka_img *cim = s_im[i]->par ? s_im[i]->par : s_im[i];
            if (cim->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) continue;
            int rc = ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD || nlate > 0 || area_cut;
            if (cim->dc_frame_cur != cf) dc_roll(cim, cf, 0, 0, rc);
            else if (cim->dc_cur_writes > 0) {
                uint32_t prev = cim->dc_cur_writes - 1;
                if (prev < 64 && rc) { cim->dc_cur_req_c |= 1ull << prev; if (cim->dc_cur_disc_c >> prev & 1) { cim->dc_cooldown = 16; g_sdc_unexpected++; } }
                cim->dc_cur_tail_disc &= (uint8_t)~4u;
            }
            uint32_t idx = cim->dc_cur_writes++;
            int ok = idx < 64 && !area_cut && !nlate && cim->layers == 1 && cim->levels == 1 && cim->dc_frames >= 4 && cim->dc_cooldown == 0 &&
                     cim->dc_pfb_read_until < cf && (pfb_on || !cim->in_pool) &&
                     cim->dc_prev_writes > 0 && idx < cim->dc_prev_writes && cim->dc_prev_writes == cim->dc_prev2_writes &&
                     cim->dc_prev_req_c == cim->dc_prev2_req_c;
            if (ok && (allow >> i & 1) && !(cim->dc_prev_req_c >> idx & 1)) {
                mask |= 1u << i; cim->dc_cur_disc_c |= 1ull << idx;
                if (idx == cim->dc_prev_writes - 1) cim->dc_cur_tail_disc |= 4;
            }
        }
    }
    return mask;
}

// DM_VK_STORE_DC_SEL (live, default 0; only with DM_VK_STORE_DC=0): STORE_OP_DONT_CARE by attachment class, to bisect DM_VK_STORE_DC=3's gain and its broken picture.
// Classes: a (bit 0) depth/stencil of the other passes (the scene's), b (bit 1) non-swapchain colour, c (bit 2) helpers: MSAA or both sides < 256 (probes, the 199x112
// chain), d (bit 3) depth of a depth-only square pass (shadow maps). Without bit 4 the chosen classes are forced blind (upper bound, breaks what is read later); with
// bit 4 only where the frame tracker (DM_VK_STORE_DC=6's) saw no read of that write in the two frames before (bits 0-3 none: all classes): per attachment and aspect, a write
// whose content no later texture read, copy / blit source or LOAD_OP_LOAD met before its next write (CLEAR / DONT_CARE load) or the next frame. Swapchain images never
static uint64_t g_sel_n[4], g_sel_b[4];
static uint32_t dc_sel_mask(int sel, uint64_t cf, int n, const VkRenderingAttachmentInfo *ca, const VkRenderingAttachmentInfo *dp, const VkRenderingAttachmentInfo *sp,
                            vka_img *const s_im[9], const p_set_rt *rt, int has_rt, int nlate, uint32_t w, uint32_t h, uint32_t samples, int cls[10]) {
    int nc = 0; for (int i = 0; i < n; i++) if (ca[i].imageView) nc++;
    int help = samples > 1 || (w < 256 && h < 256);
    uint32_t want = (sel & 15) ? (uint32_t)sel & 15 : 15, allow = 0;
    for (int i = 0; i < n && i < 8; i++) {
        cls[i] = help ? 2 : 1;
        if (ca[i].imageView && has_rt && rt->color[i] && !vka_is_window_tex(rt->color[i]->serial) && (want >> cls[i] & 1)) allow |= 1u << i;
    }
    cls[8] = cls[9] = help ? 2 : !nc && w == h ? 3 : 0;
    if ((dp || sp) && (want >> cls[8] & 1)) allow |= (dp && !(sel & 32) ? 1u << 8 : 0) | (sp ? 1u << 9 : 0);   // bit 5: the stencil only (depth often read later, stencil rarely)
    if (!(sel & 16)) return allow;
    return dc_liveness_mask(cf, 6, n, ca, dp, sp, s_im, rt, has_rt, nlate, R.area_cut, R.nbc, allow);
}

void vka_rp_area_stats(char *b, size_t n, double frames) {   // with the replay statistics: the passes a frame narrowed by DM_VK_RP_AREA, and those a draw or clear outside the area ended
    static uint64_t c0, d0, k0; b[0] = 0;
    if (frames > 0 && (g_rpa_cut != c0 || g_rpa_drawend != d0 || g_rpa_clearend != k0))
        snprintf(b, n, "render areas (DM_VK_RP_AREA): %.1f passes a frame narrowed, %.1f ended by a draw outside the area, %.1f by a clear outside it",
                 (g_rpa_cut - c0) / frames, (g_rpa_drawend - d0) / frames, (g_rpa_clearend - k0) / frames);
    c0 = g_rpa_cut; d0 = g_rpa_drawend; k0 = g_rpa_clearend;
}
// Whether the pass's draws may be skipped while their pipeline is made in the background (DM_VK_PSO_ASYNC, vka_pso.c vka_pso_redrawn): only when the game drew every one of
// its targets in one of the two frames before (each frame's targets, and those it draws every other frame). A target it draws once and keeps (Unreal Engine 5's colour
// grading table, a 32x32x32 volume CombineLUTs fills when the post-process settings change) lost that draw for good: the tonemapper read zeros and Orbitals' menus were
// black. Such a pass waits for its pipeline, as without DM_VK_PSO_ASYNC. Called after each attachment's vka_img_written: wr_prev is the frame of its write before this one
static void pass_redrawn(vka_img *const *im, int n) {
    uint64_t vka_frame(void);
    uint64_t f = vka_frame(); int ok = 1;
    for (int i = 0; i < n && ok; i++) ok = im[i] && im[i]->wr_prev && f - im[i]->wr_prev <= 2;
    vka_pso_redrawn = ok;
}
// ---------- Tile memory (DM_VK_TILE_MEM, live, default 0) ----------
// Every pass opened LOAD / STORE but for clears and the first-draw cover (DM_VK_LOAD_DONT_CARE); on a tiler each is a full pass of the target through memory. Bit 1: the
// game's own hints. nvnCommandBufferDiscardColor / DiscardDepthStencil (recorded as OP_DISCARD only with this bit, hle_nvn.c) say a target's content is no longer needed: the
// pass that is open over it when the game discards it stores it DONT_CARE (the look-ahead vka_exec_discard_ahead finds the discard before the pass ends and no draw or clear
// over the target after it), and the next pass over that level and those layers loads it DONT_CARE when nothing wrote the image since (vka_img wr_n). Bit 2: the line
// "tile mem: loads X -> Y MiB, stores X -> Y MiB a frame" every 600 frames (X as without this switch, Y as begun; attachments' level size x layers x samples x bytes per
// block), with the game's discard calls a frame (counted with or without bit 1). A pass that ends before the discard it dropped its store for (the look-ahead missed a pass
// end) is counted "mispredicted", logged [RED] and turns bit 1 off for 600 frames: that pass's draws after its end may have read undefined content.
// shortcut: depth stores of targets nothing reads (DM_VK_STORE_DC=5's tracker, measured on Ocarina 23.11.: 6 % of depth passes, no gain) and passes over the same targets
// kept together (pass merge) are not part of this; the load cover is DM_VK_LOAD_DONT_CARE's
static uint64_t g_tm_nd, g_tm_off_until, g_tm_f0, g_tm_d0[2], g_tm_bad;
static double g_tm_ld, g_tm_ld_saved, g_tm_st, g_tm_st_saved;
extern _Atomic uint64_t nvn_discard_calls[2] __attribute__((weak));   // (hle_nvn.c; absent in the graphics unit tests)
static int tm_bits(void) { int b = VKA_ENV("DM_VK_TILE_MEM", 0); if ((b & 1) && vka_frame() < g_tm_off_until) b &= ~1; return b; }
static int tm_marked(const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl) { return im && im->tm_wn && im->tm_wn == im->wr_n + 1 && im->tm_lv == lv && im->tm_l0 == l0 && im->tm_nl == nl; }
// OP_DISCARD over the bound targets rt (index -1: the depth / stencil target)
void vka_tm_discard(const p_set_rt *rt, int32_t index) {
    if (!(tm_bits() & 1) || index >= 8 || (index >= 0 && (index >= rt->n || !rt->color[index])) || (index < 0 && !rt->depth)) return;
    const tex_t *t = index < 0 ? rt->depth : rt->color[index];
    vka_img *im = vka_tex_get(t, g_cb); if (!im) return;
    uint32_t lv, l0, nl; rt_range(im, index < 0 ? &rt->dview : &rt->cview[index], index < 0 ? rt->has_dview : rt->has_cview[index], &lv, &l0, &nl);
    im->tm_wn = im->wr_n + 1; im->tm_lv = lv; im->tm_l0 = l0; im->tm_nl = nl;
    int bit = index < 0 ? 8 : index;
    if (R.on && rt_same(rt, 1, &R.rt)) { R.tm_pend &= ~(1u << bit); R.tm_seen |= 1u << bit; R.tm_nd[bit] = g_tm_nd; R.tm_im[bit] = im; }
}
static void tm_pass_end(void) {   // (vka_rp_end_at, the pass about to end)
    if (R.tm_pend) {
        g_tm_bad++; g_tm_off_until = vka_frame() + 600;
        VRED_ONCE("tile mem: a pass ended before the discard its store was dropped for (mask %#x): DM_VK_TILE_MEM bit 1 off for 600 frames", R.tm_pend);
    }
    for (int b = 0; b < 9; b++) if ((R.tm_seen >> b & 1) && g_tm_nd != R.tm_nd[b]) {   // drawn into after the discard: the content is needed again
        if (R.tm_im[b]) R.tm_im[b]->tm_wn = 0;
    }
    R.tm_pend = R.tm_seen = 0;
}
static void tm_count(int tm, int n, const VkRenderingAttachmentInfo *ca, const VkRenderingAttachmentInfo *dp, const VkRenderingAttachmentInfo *sp, vka_img *const s_im[9],
                     uint32_t ld_tm, uint32_t st_tm) {
    if (!(tm & 2)) return;
    for (int i = 0; i < 9; i++) {
        const VkRenderingAttachmentInfo *a = i < 8 ? (i < n && ca[i].imageView ? &ca[i] : NULL) : dp ? dp : sp;
        if (!a || !s_im[i]) continue;
        VkExtent2D e = i < 8 ? R.cext[i] : R.dext; uint32_t nl = i < 8 ? R.cnl[i] : R.dnl;
        double mb = (double)e.width * e.height * nl * R.samples * (s_im[i]->f.bpb ? s_im[i]->f.bpb : 4) / 1048576.0;
        if (a->loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) g_tm_ld += mb; else if (ld_tm >> i & 1) g_tm_ld_saved += mb;
        int st = a->storeOp == VK_ATTACHMENT_STORE_OP_STORE || (i == 8 && dp && sp && sp->storeOp == VK_ATTACHMENT_STORE_OP_STORE);
        if (st) g_tm_st += mb; else if (st_tm >> i & 1) g_tm_st_saved += mb;
    }
    uint64_t f = vka_frame();
    if (!g_tm_f0) g_tm_f0 = f;
    if (f - g_tm_f0 >= 600) {
        double fr = (double)(f - g_tm_f0); uint64_t dc = &nvn_discard_calls ? nvn_discard_calls[0] : 0, dd = &nvn_discard_calls ? nvn_discard_calls[1] : 0;
        VLOG("tile mem: loads %.1f -> %.1f MiB, stores %.1f -> %.1f MiB a frame (DM_VK_TILE_MEM=%d); the game's discards a frame: colour %.1f, depth / stencil %.1f; %llu mispredicted",
             (g_tm_ld + g_tm_ld_saved) / fr, g_tm_ld / fr, (g_tm_st + g_tm_st_saved) / fr, g_tm_st / fr, tm, (double)(dc - g_tm_d0[0]) / fr, (double)(dd - g_tm_d0[1]) / fr, (unsigned long long)g_tm_bad);
        g_tm_ld = g_tm_ld_saved = g_tm_st = g_tm_st_saved = 0; g_tm_f0 = f; g_tm_d0[0] = dc; g_tm_d0[1] = dd;
    }
}
// ---------- Fragment shading rate by pass (DM_VK_VRS) ----------
// With DM_VK_VRS=1 (restart; vka_dev.c; the default for a game whose profile has vrs_passes) the game's pipelines take the fragment shading rate as dynamic state, and each
// pass sets it as it begins: with DM_VK_VRS_COARSE=1 (live, off; the launcher's Lighter shading), DM_VK_VRS_RATE (live, default 2) pixels a side for a pass whose shape is one of
// DM_VK_VRS_PASSES (live, default the profile's vrs_passes; ',' or ';' between shapes written as the GPU profile prints them without the clears: "c0:97 d:130"
// is colour slot 0 of VkFormat 97 with a depth target of VkFormat 130), one pixel for every other pass. A fragment of 2x2 pixels runs the fragment shader once for the four:
// for passes whose picture varies slowly (lighting, translucency, blurs) at a quarter of their shading work
typedef struct { VkCommandBuffer cb; uint32_t s, att; } vrs_arg;   // att: the rate image replaces the pipeline's rate (DM_VK_VRS_DIST), else it is kept
static void vrs_cmd(const void *a) {
    vrs_arg w; memcpy(&w, a, sizeof w);
    VkExtent2D e = {w.s, w.s}; VkFragmentShadingRateCombinerOpKHR ops[2] = {VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR, w.att ? VK_FRAGMENT_SHADING_RATE_COMBINER_OP_REPLACE_KHR : VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR};
    V.cmd_fsr(w.cb, &e, ops);
}
static struct { uint32_t s, op; } g_vrs_base, g_vrs_cur;   // the open pass's rate and combiner (vrs_pass); what the command buffer has now (s 0: unknown)
static void vrs_set(uint32_t s, uint32_t op) {
    if (s == g_vrs_cur.s && op == g_vrs_cur.op) return;
    g_vrs_cur.s = s; g_vrs_cur.op = op;
    vrs_arg w = {g_cb, s, op}; if (!vka_enc_call(vrs_cmd, &w, sizeof w)) vrs_cmd(&w);
}
static uint64_t g_vrs_n, g_vrs_coarse;   // passes begun, those at a coarser rate (vka_vrs_stats)
static int vrs_listed(const char *list, const char *shape) {   // shape is one of list's entries, ',' or ';' between them (spaces around an entry ignored)
    size_t n = strlen(shape);
    for (const char *p = list; *p;) {
        while (*p == ' ' || *p == ';' || *p == ',') p++;
        const char *e = p; while (*e && *e != ';' && *e != ',') e++;
        const char *t = e; while (t > p && t[-1] == ' ') t--;
        if ((size_t)(t - p) == n && n && !memcmp(p, shape, n)) return 1;
        p = e;
    }
    return 0;
}
static void vrs_pass(const VkRenderingAttachmentInfo *ca, int n, int depth, int att) {
    static uint32_t gen; static char list[512]; static int have;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { gen = g; if (!vka_env_str("DM_VK_VRS_PASSES", list, sizeof list)) snprintf(list, sizeof list, "%s", DM_GAME_VRS_PASSES); have = list[0] != 0; }
    uint32_t s = 1;
    if (have && VKA_ENV("DM_VK_VRS_COARSE", 0)) {
        char shape[128]; size_t bn = 0; shape[0] = 0;
        for (int i = 0; i < n && bn < sizeof shape; i++) if (ca[i].imageView) bn += (size_t)snprintf(shape + bn, sizeof shape - bn, "%sc%d:%d", bn ? " " : "", i, R.cf[i]);
        if (depth && bn < sizeof shape) snprintf(shape + bn, sizeof shape - bn, "%sd:%d", bn ? " " : "", R.df ? R.df : R.sf);
        if (vrs_listed(list, shape)) { int r = VKA_ENV("DM_VK_VRS_RATE", 2); s = r >= 4 ? 4 : r >= 2 ? 2 : 1; if (s > V.vrs_max) s = V.vrs_max; }
    }
    g_vrs_n++; g_vrs_coarse += s > 1;
    g_vrs_base.s = s; g_vrs_base.op = (uint32_t)att; g_vrs_cur.s = 0; vrs_set(s, (uint32_t)att);   // (always set at a pass's begin)
}
void vka_vrs_stats(char *b, size_t n, double frames) {   // with the replay statistics: the passes a frame shaded at a coarser rate
    static uint64_t n0, c0; b[0] = 0;
    if (V.vrs && frames > 0) snprintf(b, n, "fragment shading rate (DM_VK_VRS): %.1f of %.1f passes a frame coarser (DM_VK_VRS_RATE)", (g_vrs_coarse - c0) / frames, (g_vrs_n - n0) / frames);
    n0 = g_vrs_n; c0 = g_vrs_coarse;
}
// ---------- Fragment shading rate by distance (DM_VK_VRS_DIST, Ocarina of Time) ----------
// DM_VK_VRS_DIST=<m> (live; 0 = off; set at start at all, 0 included, it arms the attachment rate: vka_dev.c V.vrs_att, every game pipeline then carries
// RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT): the material pass ("G-Buffer/Licht", the scene-shaped passes - one B10G11R11 colour over a D32 depth of its size, >= 256 wide -
// after the frame's shadow mask, a scene-sized RGBA8 + D32 pass, up to the next pass of another shape) binds a rate image of 8x8-pixel tiles: 2x2 shading where the scene
// was farther than <m> metres in every pixel of the tile and its neighbours, 1x1 elsewhere. The image comes from the previous frame's depth of that pass, made by one compute
// (glsl/vka_vrsdist.comp) at the frame's end next to the depth fog (ndsr_bypass, no pass open: no compute inside the scene, R3), with the camera planes the depth fog uses
// (dm_view_planes). Its draws with blending (the translucent ones of the first Xlu pass, same shape) and those whose viewport differs from the frame the image came from
// (the dynamic resolution moved) keep the pipeline's rate. DM_VK_VRS_DIST_EDGE=<percent> (live, default 100): a tile whose farthest pixel lies more than this beyond its
// nearest stays 1x1 (0: no such test). A line every 300 frames gives the share of 2x2 tiles
#include "vka_vrsdist_spv.h"
static struct {
    uint64_t fr; int mask, open, closed, in;               // this frame's material window; in: the open pass is a material one (2: with the image)
    const vka_img *dp; uint64_t dser, dfr; uint32_t dlv, dw, dh; float vp[2], rvp[2];   // the material depth (by serial) and its draws' viewport; rvp: the image's
    int valid; vka_img *hold;                              // the image holds the last frame-end compute's tiles; hold: that depth, until the next one
    VkImage img; VkDeviceMemory mem; VkImageView v; uint32_t tw, th;
    VkBuffer cbuf; VkDeviceMemory cmem; volatile uint32_t *cnt;
    VkPipeline pipe; VkPipelineLayout lay; VkDescriptorSetLayout dsl; VkSampler smp; int tried;
    uint64_t lfr, tiles, ndisp, nhit, nmiss, ndraw1; uint32_t c0;
} g_vd;
static int vrsd_init(void) {
    if (g_vd.tried) return g_vd.pipe != VK_NULL_HANDLE;
    g_vd.tried = 1;
    VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, VK_FORMAT_R8_UINT, &fp);
    if (!V.push_desc || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR) || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
        VRED("DM_VK_VRS_DIST: push descriptors %d, R8_UINT rate attachment / storage %d / %d: off", V.push_desc,
             !!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR), !!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT));
        return 0;
    }
    VkPhysicalDeviceFragmentShadingRatePropertiesKHR pv = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 pp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &pv}; vk.vkGetPhysicalDeviceProperties2(V.pd, &pp);
    if (pv.minFragmentShadingRateAttachmentTexelSize.width > 8 || pv.minFragmentShadingRateAttachmentTexelSize.height > 8 ||
        pv.maxFragmentShadingRateAttachmentTexelSize.width < 8 || pv.maxFragmentShadingRateAttachmentTexelSize.height < 8) {
        VRED("DM_VK_VRS_DIST: the device's rate texels (%u..%u) take no 8x8: off", pv.minFragmentShadingRateAttachmentTexelSize.width, pv.maxFragmentShadingRateAttachmentTexelSize.width); return 0; }
    VkDescriptorSetLayoutBinding b[3] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                         {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                         {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 3, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 8 * 4};
    VkShaderModuleCreateInfo mc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_vrsdist_comp, .pCode = vka_vrsdist_comp};
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 64, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    VkShaderModule cs = VK_NULL_HANDLE; VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_vd.dsl);
    if (!r) { VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_vd.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
              r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_vd.lay); }
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mc, NULL, &cs);
    if (!r) r = vk.vkCreateSampler(V.dev, &si, NULL, &g_vd.smp);
    if (!r) r = vk.vkCreateBuffer(V.dev, &bi, NULL, &g_vd.cbuf);
    if (!r) {   // the coarse-tile counter, read by the log line (host-visible, coherent)
        VkMemoryRequirements mr = {0}; vk.vkGetBufferMemoryRequirements(V.dev, g_vd.cbuf, &mr);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                   .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
        r = ai.memoryTypeIndex == UINT32_MAX ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vk.vkAllocateMemory(V.dev, &ai, NULL, &g_vd.cmem);
    }
    if (!r) r = vk.vkBindBufferMemory(V.dev, g_vd.cbuf, g_vd.cmem, 0);
    void *m = NULL; if (!r) r = vk.vkMapMemory(V.dev, g_vd.cmem, 0, VK_WHOLE_SIZE, 0, &m);
    if (!r) { g_vd.cnt = m; g_vd.cnt[0] = 0; }
    if (!r) {
        VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = cs, .pName = "main"}, .layout = g_vd.lay};
        r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &cpi, NULL, &g_vd.pipe);
    }
    if (cs) vk.vkDestroyShaderModule(V.dev, cs, NULL);
    if (r) { VRED("DM_VK_VRS_DIST: its compute not made (%d): off", r); g_vd.pipe = VK_NULL_HANDLE; return 0; }
    VLOG("DM_VK_VRS_DIST: rate image of 8x8 tiles from the previous frame's depth, 2x2 beyond DM_VK_VRS_DIST metres in the material pass (live)");
    return 1;
}
static void vrsd_img_free(void *q) { VkImage *a = q; vk.vkDestroyImageView(V.dev, (VkImageView)(uintptr_t)a[1], NULL); vk.vkDestroyImage(V.dev, a[0], NULL); vk.vkFreeMemory(V.dev, (VkDeviceMemory)(uintptr_t)a[2], NULL); free(q); }
static int vrsd_img(uint32_t tw, uint32_t th) {   // the rate image, tw x th texels (made again when the depth's size changes; the old one freed after its last use)
    if (g_vd.img && g_vd.tw == tw && g_vd.th == th) return 1;
    if (g_vd.img) { VkImage *a = malloc(3 * sizeof *a); if (a) { a[0] = g_vd.img; a[1] = (VkImage)(uintptr_t)g_vd.v; a[2] = (VkImage)(uintptr_t)g_vd.mem; vka_after(vka_fence_last() + 1, vrsd_img_free, a); } }
    g_vd.img = VK_NULL_HANDLE; g_vd.v = VK_NULL_HANDLE; g_vd.mem = VK_NULL_HANDLE; g_vd.tw = g_vd.th = 0; g_vd.valid = 0;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8_UINT, .extent = {tw, th, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &g_vd.img);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, g_vd.img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r) r = ai.memoryTypeIndex == UINT32_MAX ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vk.vkAllocateMemory(V.dev, &ai, NULL, &g_vd.mem);
    if (!r) r = vk.vkBindImageMemory(V.dev, g_vd.img, g_vd.mem, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_vd.img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8_UINT, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r) r = vk.vkCreateImageView(V.dev, &vi, NULL, &g_vd.v);
    if (r) {
        VRED_ONCE("DM_VK_VRS_DIST: rate image %ux%u not made (%d)", tw, th, r);
        if (g_vd.v) vk.vkDestroyImageView(V.dev, g_vd.v, NULL);
        if (g_vd.img) vk.vkDestroyImage(V.dev, g_vd.img, NULL);
        if (g_vd.mem) vk.vkFreeMemory(V.dev, g_vd.mem, NULL);
        g_vd.img = VK_NULL_HANDLE; g_vd.v = VK_NULL_HANDLE; g_vd.mem = VK_NULL_HANDLE; return 0;
    }
    vka_img_barrier(g_cb, g_vd.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);   // kept in GENERAL like every game image
    g_vd.tw = tw; g_vd.th = th; return 1;
}
// At a pass's begin, before vkCmdBeginRendering: 1 = the material pass with a valid image (fsa filled, the draws then switch the combiner: vrsd_draw)
static int vrsd_pass_begin(VkRenderingFragmentShadingRateAttachmentInfoKHR *fsa) {
    g_vd.in = 0;
    if (!V.vrs_att || VKA_ENV("DM_VK_VRS_DIST", 0) <= 0) return 0;
    uint64_t f = vka_frame();
    if (f != g_vd.fr) { g_vd.fr = f; g_vd.mask = g_vd.open = g_vd.closed = 0; }
    int shape = 0; uint32_t dlv = 0;
    if (R.ncolor == 1 && R.nci == 1 && R.cim[0] && R.dim && R.df == VK_FORMAT_D32_SFLOAT && R.samples <= 1 && R.layers == 1 &&
        (R.cf[0] == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || R.cf[0] == VK_FORMAT_R8G8B8A8_UNORM)) {   // (as the depth fog's scene pass, dfog_pass_end)
        const vka_img *c = R.cim[0], *d = R.dim; uint32_t cw = c->w >> R.clv[0], ch = c->h >> R.clv[0];
        while (dlv + 1 < d->levels && (d->w >> dlv) > cw) dlv++;
        if (cw >= 256 && (d->w >> dlv) == cw && (d->h >> dlv) == ch) shape = R.cf[0] == VK_FORMAT_R8G8B8A8_UNORM ? 2 : 1;
    }
    if (shape == 2) { g_vd.mask = 1; return 0; }   // the shadow mask: the material pass comes next
    if (shape != 1 || !g_vd.mask || g_vd.closed) { if (g_vd.open) g_vd.closed = 1; return 0; }
    g_vd.open = 1;
    vka_img *d = R.dim;
    if (!(d->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) { VRED_ONCE("DM_VK_VRS_DIST: the material pass's D32 depth is not sampled: off"); return 0; }
    g_vd.dp = d; g_vd.dser = d->serial; g_vd.dlv = dlv; g_vd.dw = d->w >> dlv; g_vd.dh = d->h >> dlv; g_vd.dfr = f;   // for this frame's end
    g_vd.in = 1;   // (its draws give the viewport the next image is made for)
    if (!g_vd.valid || !g_vd.v || g_vd.tw != (g_vd.dw + 7) / 8 || g_vd.th != (g_vd.dh + 7) / 8) { g_vd.nmiss++; return 0; }
    *fsa = (VkRenderingFragmentShadingRateAttachmentInfoKHR){VK_STRUCTURE_TYPE_RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_INFO_KHR, NULL, g_vd.v, VK_IMAGE_LAYOUT_GENERAL, {8, 8}};
    g_vd.in = 2; g_vd.nhit++;
    return 1;
}
// Each draw of such a pass: blended draws and draws over another viewport than the image's keep the pipeline's rate (1x1). Returns the combiner (1: the image's rate,
// 0: the pipeline's), -1 without the image
static int vrsd_draw(const vka_dstate *d) {
    float vw = fabsf(d->vp[0][2]), vh = fabsf(d->vp[0][3]);
    int blend = d->color.blend_en & 1;
    if (!blend) { g_vd.vp[0] = vw; g_vd.vp[1] = vh; }   // the opaque draws' viewport this frame (the next image's)
    if (g_vd.in < 2) return -1;
    int rep = !blend && fabsf(vw - g_vd.rvp[0]) < 0.5f && fabsf(vh - g_vd.rvp[1]) < 0.5f;
    g_vd.ndraw1 += !rep;
    return rep;
}
// ---------- Fragment shading rate by shader (DM_VK_VRS_KEYS) ----------
// DM_VK_VRS_KEYS=<hex key>[,...] (live, default empty) with DM_VK_VRS=1: a draw whose vertex or pixel shader is one of these keys runs at 2x2 (shaders of objects far by
// design, Ocarina's far ground: bcdec/VRS-KEYS-2026-12-09.md), the next draw goes back to its pass's rate. With DM_VK_VRS_DIST's image bound such a draw keeps the
// pipeline's 2x2 (combiner KEEP): the image is only 1x1 or 2x2, so that is the MAX of both without the non-trivial combiner ops. Keys are compared at a pipeline change
// only. A line every 300 frames gives the 2x2 draws a frame
static struct { uint32_t gen, n; uint64_t key[16]; VkPipeline pipe; int hit; uint64_t nd, lfr; } g_vk;
static void vrs_draw(const vka_dstate *d, VkPipeline p, vka_shader *const *sh) {
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != g_vk.gen) {
        g_vk.gen = g; g_vk.n = 0; g_vk.pipe = VK_NULL_HANDLE; char b[512];
        if (vka_env_str("DM_VK_VRS_KEYS", b, sizeof b))
            for (char *q = b; *q && g_vk.n < 16;) { char *e; uint64_t k = strtoull(q, &e, 16); if (e == q) { q++; continue; } if (k) g_vk.key[g_vk.n++] = k; q = e; }
    }
    if (g_vk.n && p != g_vk.pipe) {
        g_vk.pipe = p; g_vk.hit = 0;
        for (uint32_t i = 0; i < g_vk.n; i++) g_vk.hit |= (sh[0] && sh[0]->key == g_vk.key[i]) || (sh[1] && sh[1]->key == g_vk.key[i]);
        uint64_t f = vka_frame();
        if (f - g_vk.lfr >= 300) {
            if (g_vk.lfr) VLOG("VRS by shader (DM_VK_VRS_KEYS, %u keys): %.1f draws a frame at 2x2", g_vk.n, (double)g_vk.nd / (double)(f - g_vk.lfr));
            g_vk.lfr = f; g_vk.nd = 0;
        }
    }
    uint32_t s = g_vrs_base.s, op = g_vrs_base.op;
    if (g_vd.in) { int rep = vrsd_draw(d); if (rep >= 0) { s = 1; op = (uint32_t)rep; } }
    if (g_vk.n && g_vk.hit) { if (s < 2) s = V.vrs_max < 2 ? V.vrs_max : 2; op = 0; g_vk.nd++; }
    vrs_set(s, op);
}
// At the frame's end (ndsr_bypass, no pass open): the next frame's rate image from this frame's material depth
static void vrsd_frame_end(void) {
    if (!V.vrs_att) return;
    uint64_t f = vka_frame();
    if (g_vd.cnt && f - g_vd.lfr >= 300) {
        uint32_t c = g_vd.cnt[0];   // (the GPU's count, up to a frame behind)
        if (g_vd.tiles) VLOG("VRS by distance (DM_VK_VRS_DIST=%d m, edge %d %%): %.1f %% of tiles 2x2 in %llu images; material passes with the image %llu, without %llu; draws kept 1x1 %llu",
                             VKA_ENV("DM_VK_VRS_DIST", 0), VKA_ENV("DM_VK_VRS_DIST_EDGE", 100), 100.0 * (uint32_t)(c - g_vd.c0) / g_vd.tiles, (unsigned long long)g_vd.ndisp,
                             (unsigned long long)g_vd.nhit, (unsigned long long)g_vd.nmiss, (unsigned long long)g_vd.ndraw1);
        g_vd.c0 = c; g_vd.lfr = f; g_vd.tiles = g_vd.ndisp = g_vd.nhit = g_vd.nmiss = g_vd.ndraw1 = 0;
    }
    if (g_vd.hold) { vka_tex_drop(g_vd.hold); g_vd.hold = NULL; }
    int dist = VKA_ENV("DM_VK_VRS_DIST", 0);
    if (dist <= 0 || g_vd.dfr != f || !g_vd.dp) { g_vd.valid = 0; return; }
    uint64_t pl = atomic_load_explicit(&g_dfog_planes, memory_order_relaxed);
    uint32_t pa = (uint32_t)pl, pb = (uint32_t)(pl >> 32); float n, fa; memcpy(&n, &pa, 4); memcpy(&fa, &pb, 4);
    if (!(n > 0 && fa > n)) { VRED_ONCE("DM_VK_VRS_DIST: no camera planes from the game (Ocarina of Time's camera hook): off"); g_vd.valid = 0; return; }
    if (!vrsd_init() || !vrsd_img((g_vd.dw + 7) / 8, (g_vd.dh + 7) / 8)) { g_vd.valid = 0; return; }
    vka_img *d = vka_tex_acquire_live(g_vd.dp, g_vd.dser);   // NULL once the image is gone
    if (!d) { g_vd.valid = 0; return; }
    VkImageView dv = vka_view(d, d->f.view ? d->f.view : d->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, g_vd.dlv, 1, 0, 1, NULL);
    if (!dv) { vka_tex_drop(d); g_vd.valid = 0; return; }
    d->sampled_read = 1; if (d->par) d->par->sampled_read = 1;
    vka_dc_note_read(d, VK_IMAGE_ASPECT_DEPTH_BIT);   // the depth is read after its pass: its store is kept (DM_VK_STORE_DC)
    vka_disp_settle(g_cb);
    // the scene's depth written and the last material pass done reading the rate image, before the compute; after it, the image ready for the next material pass and
    // the depth's next writes (the next frame's pre-pass) after this read
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR,
                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    VkDescriptorImageInfo ii[2] = {{g_vd.smp, dv, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, g_vd.v, VK_IMAGE_LAYOUT_GENERAL}};
    VkDescriptorBufferInfo bi = {g_vd.cbuf, 0, 64};
    VkWriteDescriptorSet wr[3] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[0]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &ii[1]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi}};
    float edge = VKA_ENVF("DM_VK_VRS_DIST_EDGE", 100.0) / 100.0f;
    struct { float n, f, gl, dist, edge; int32_t w, h, pad; } pc = {n, fa, vka_depth_zero() ? 0.0f : 1.0f, (float)dist, edge > 0 ? 1.0f + edge : 0.0f, (int32_t)g_vd.dw, (int32_t)g_vd.dh, 0};
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_vd.pipe);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_vd.lay, 0, 3, wr);
    vk.vkCmdPushConstants(g_cb, g_vd.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vk.vkCmdDispatch(g_cb, g_vd.tw, g_vd.th, 1);
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                      VK_ACCESS_FRAGMENT_SHADING_RATE_ATTACHMENT_READ_BIT_KHR | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    vka_dyn_invalidate();   // (the game's next dispatch binds its own pipeline and descriptors again)
    g_vd.hold = d; g_vd.valid = 1; g_vd.rvp[0] = g_vd.vp[0]; g_vd.rvp[1] = g_vd.vp[1];
    g_vd.tiles += (uint64_t)g_vd.tw * g_vd.th; g_vd.ndisp++;
}
// Opens the pass over the bound targets: 0 = it cannot (no target can be an attachment), logged
static uint8_t draw_rast_colors(const vka_shader *fs, const vka_dstate *d) {
    if (d->rast_discard || !fs || !fs->e) return 0;
    uint8_t writes = 0;
    for (unsigned i = 0; i < 8; i++)
        if ((fs->e->fout_mask >> i & 1) && ((d->chmask.mask >> (4 * i)) & fs->fcomp[i] & 15))
            writes |= 1u << i;
    return writes;
}

static int depth_color_format(VkFormat f) { return f == VK_FORMAT_D16_UNORM || f == VK_FORMAT_D32_SFLOAT; }
// On Qualcomm 512.676 a D16 or D32F pass writing only FragDepth can lose its interpolants.
// Both a live colour output and a writable attachment are needed. Reuse an R8 image
// by size class so changing dynamic resolution does not allocate a new image each frame.
// The replay thread records these passes in order. The image is never sampled.
// The same drivers lose alpha-tested coverage in a pass without colour targets, a
// shadow map's (draw_body's masked depth prepasses): it takes the image as well.
static vka_img *depth_color_image(uint32_t w, uint32_t h) {
    static tex_t targets[16];
    unsigned i = 0;
    while ((1u << i) < w || (1u << i) < h) {
        if (++i == 16) return NULL;
    }
    tex_t *t = &targets[i];
    if (!t->serial) {
        t->d.target = NVN_TEXTURE_TARGET_2D; t->d.format = 0x01;   // R8_UNORM
        t->d.width = t->d.height = 1u << i; t->d.depth = t->d.levels = 1;
        t->d.gob_order = vka_gob_order();
        nvn_tex_layout(&t->d, &t->L);
        t->serial = nvn_new_serial();
    }
    vka_img *im = vka_tex_get(t, g_cb);
    return im && (im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && vka_tex_own(im, g_cb) ? im : NULL;
}

static int mask_color_draw(const vka_shader *fs, const vka_dstate *d) {   // a depth draw whose pixel shader discards and has a colour output to keep alive
    return fs && fs->discards && !fs->depth_color && (fs->e->fout_mask & 1) && (fs->e->fout_types & 3) == DMSH_VK_TYPE_FLOAT && (fs->fcomp[0] & VK_COLOR_COMPONENT_R_BIT) &&
           d->ds.dt && d->ds.dw && !d->rast_discard;
}
static int rp_begin(const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const vka_dstate *d, int vp_unbound, const vka_shader *fs) {
    if (R.on) { if (rp_area_fits(sc, has_sc, d, rt, has_rt, vp_unbound)) return 1; vka_rp_end(); }   // a draw outside a narrowed area ends it (a SET_RT of other targets did already: draw_body)
    if (vka_ind_split()) { void vka_part_split(void); vka_part_split(); }   // DM_VK_IND_PEEK=4: the work before this pass in a part of its own (ind_peek)
    if (PC.n && !rt_same(rt, has_rt, &PC.rt)) pc_flush();                             // clears of other targets: done before
    int same_rt = g_end_f && rt_same(rt, has_rt, &R.rt);
    if (g_end_f && VKA_ENV("DM_VK_PASSEND_LOG", 0))   // (live) every pass end with the targets before and after: why a frame has the passes it has (TotK's 147-pass step, 2026-11-18)
        VLOG("passend frame %llu pass %llu %ux%u ended at %s:%d, next over %s targets: colour %d serial %llu depth %llu -> colour %d serial %llu depth %llu", (unsigned long long)vka_frame(),
             (unsigned long long)vka_n_rp, R.full_w, R.full_h, g_end_f, g_end_l, same_rt ? "the same" : "other", R.rt.n, (unsigned long long)R.rt.c[0].id,
             (unsigned long long)R.rt.d.id, has_rt ? rt->n : 0, has_rt && rt->color[0] ? (unsigned long long)rt->color[0]->serial : 0, has_rt && rt->depth ? (unsigned long long)rt->depth->serial : 0);
    if (same_rt) {   // (R still holds the ended pass's targets)
        int i = 0; while (i < NWHY && g_why[i].f && (g_why[i].l != g_end_l || strcmp(g_why[i].f, g_end_f))) i++;
        if (i < NWHY) { if (!g_why[i].f) { g_why[i].f = g_end_f; g_why[i].l = g_end_l; } g_why[i].n++; }
    }
    g_end_f = NULL;
    VkRenderingAttachmentInfo ca[8], da = {0}, sa; uint32_t w = UINT32_MAX, h = UINT32_MAX, layers = UINT32_MAX, samples = 0;
    int tm = tm_bits(); uint32_t tm_ld = 0;   // DM_VK_TILE_MEM: attachments the game discarded since their last write (load DONT_CARE)
    vka_img *fb_im[9]; uint32_t fb_lv[9]; int nfb = 0;   // the attachments' images and levels (vka_tex_feedback)
    vka_img *s_im[9] = {0}; uint32_t s_lv[9] = {0}, s_nl[9] = {0};   // per colour slot and the depth / stencil target (8): for a classic pass's framebuffer
    memset(&R, 0, sizeof R);
    g_rp_epoch++;
    R.rt = rt_key_of(rt, has_rt);
    int n = has_rt ? (rt->n < 8 ? rt->n : 8) : 0;
    // Even with guest colour targets bound, zero write masks trigger the same
    // driver path. Finish their clears and keep only their bounds for this draw.
    int depth_color = has_rt && rt->depth && fs && fs->depth_color && d->ds.dt && d->ds.dw && !d->rast_discard;
    if (depth_color && n) {
        vka_img *z = vka_tex_get(rt->depth, g_cb);
        if (z && depth_color_format(z->f.vk) && z->samples == 1) {
            uint32_t lv, l0, nl;
            rt_range(z, &rt->dview, rt->has_dview, &lv, &l0, &nl);
            if (nl == 1) {
                if (PC.n) pc_flush();
                for (int i = 0; i < n; i++) if (rt->color[i]) {
                    vka_img *im = vka_tex_get(rt->color[i], g_cb);
                    if (!im) continue;
                    rt_range(im, &rt->cview[i], rt->has_cview[i], &lv, &l0, &nl);
                    if (!nl) continue;
                    uint32_t cw = im->w >> lv, ch = im->h >> lv;
                    if (cw < w) w = cw ? cw : 1;
                    if (ch < h) h = ch ? ch : 1;
                }
                n = 0;
            }
        }
    }
    for (int i = 0; i < n; i++) {
        ca[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        R.cf[i] = VK_FORMAT_UNDEFINED;
        const tex_t *t = rt->color[i]; if (!t) continue;
        vka_img *im = vka_tex_get(t, g_cb); vka_fmt f;
        if (!im || !vka_fmt_of(rt->has_cview[i] && rt->cview[i].set_format ? rt->cview[i].format : t->d.format, &f)) continue;
        if (im->m.z == VKA_ZSHARE_LINEAR && !vka_tex_own(im, g_cb)) continue;   // the linear image has no attachment usage
        if (!(im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || f.kind >= 3) {
            uint32_t bw, bh, bnl; vka_img *sh = NULL; VkImageView bv = f.kind < 3 ? bcrt_attach(rt, i, im, &f, &bw, &bh, &bnl, &sh) : VK_NULL_HANDLE;
            if (bv) {   // a block-compressed texture drawn into through an uncompressed view: its shadow (bcrt_attach)
                ca[i].imageView = bv; R.cf[i] = f.view; R.ckind[i] = f.kind; samples = 1; fb_im[nfb] = sh; fb_lv[nfb++] = 0; s_im[i] = sh; s_lv[i] = 0; s_nl[i] = bnl;
                R.cnl[i] = bnl; R.cext[i] = (VkExtent2D){bw, bh};
                if (bw < w) w = bw; if (bh < h) h = bh; if (bnl < layers) layers = bnl;
                rt_peek("compressed colour", i, t, im, R.bc[R.nbc - 1].lv, R.bc[R.nbc - 1].l0, bnl);
                continue;
            }
            VRED_ONCE("colour target %d (format %#x) cannot be a Vulkan colour attachment: not drawn into", i, t->d.format); rt_peek("refused colour", i, t, im, 0, 0, 0); continue; }
        if (f.rb) VRED_ONCE("colour target %d is RGB5A1 stored as A1R5G5B5 (this driver has no A1B5G5R5): drawn with red and blue exchanged", i);
        if (im->depth > 1 && !(im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) continue;   // its slices are drawn into through 2D-array views (img_create)
        uint32_t lv, l0, nl; rt_range(im, &rt->cview[i], rt->has_cview[i], &lv, &l0, &nl);
        if (lv >= im->levels || !nl) continue;
        if (samples && im->samples != samples) { VRED_ONCE("colour targets of different sample counts"); continue; }
        if (!vka_tex_own(im, g_cb)) continue;
        VkImageView v = vka_view(im, f.view, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, lv, 1, l0, nl, NULL);
        if (!v) continue;
        ca[i].imageView = v; R.cf[i] = f.view; R.ckind[i] = f.kind; samples = im->samples; fb_im[nfb] = im; fb_lv[nfb++] = lv; s_im[i] = im; s_lv[i] = lv; s_nl[i] = nl;
        R.cwf[R.nci] = vkfl_has(&im->fl, im->f.vk, f.view) ? f.view : im->f.vk; R.cts[R.nci] = t->serial;   // (vka_view: a format outside the image's list is viewed in the image's own)
        R.cim[R.nci] = im; R.clv[R.nci] = lv; R.cl0[R.nci++] = l0;
        rt_peek("colour", i, t, im, lv, l0, nl);
        uint32_t lw = im->w >> lv ? im->w >> lv : 1, lh = im->h >> lv ? im->h >> lv : 1;
        R.cnl[i] = nl; R.cext[i] = (VkExtent2D){lw, lh};
        if (lw < w) w = lw; if (lh < h) h = lh; if (nl < layers) layers = nl;
        if ((tm & 1) && tm_marked(im, lv, l0, nl)) tm_ld |= 1u << i;
        vka_img_color_written(im, lv);   // (the level: a block-linear texture's rendered mips are written back into its storage with DM_VK_TILED_WB, vka_tex.c)
    }
    // Breath of the Wild binds duplicate pairs in shrine passes. Forward clears in
    // their original order before deciding which can become load operations.
    uint8_t grouped = 0;
    for (int i = 0; i + 1 < n; i++) if (ca[i].imageView && !(grouped & (1u << i))) {
        uint8_t views = 1u << i;
        for (int j = i + 1; j < n; j++) if (ca[j].imageView == ca[i].imageView) views |= 1u << j;
        if (views == (1u << i)) continue;
        grouped |= views;
        int owner = vka_rp_color_owner(views, draw_rast_colors(fs, d));
        if (owner < 0) continue;
        for (int j = i; j < n; j++) if (j != owner && (views & (1u << j))) {
            for (int k = 0; k < PC.n; k++) if (PC.c[k].ci == j) PC.c[k].ci = owner;
            ca[j].imageView = VK_NULL_HANDLE;
            R.cf[j] = VK_FORMAT_UNDEFINED;
            R.omitted |= 1u << j;
        }
    }
    R.ncolor = (uint32_t)n;
    VkRenderingAttachmentInfo *dp = NULL, *sp = NULL;
    if (has_rt && rt->depth) {
        vka_img *im = vka_tex_get(rt->depth, g_cb);
        if (im && im->f.kind >= 3 && (im->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) && (!samples || im->samples == samples)) {
            uint32_t lv, l0, nl; rt_range(im, &rt->dview, rt->has_dview, &lv, &l0, &nl);
            VkImageView v = lv < im->levels && nl && vka_tex_own(im, g_cb) ? vka_view(im, im->f.vk, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, im->aspect, lv, 1, l0, nl, NULL) : VK_NULL_HANDLE;
            if (v) {
                da = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
                if (im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) { dp = &da; R.df = im->f.vk; }
                if (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) { sp = &da; R.sf = im->f.vk; }
                samples = im->samples; fb_im[nfb] = im; fb_lv[nfb++] = lv; s_im[8] = im; s_lv[8] = lv; s_nl[8] = nl; R.dim = im;
                uint32_t lw = im->w >> lv ? im->w >> lv : 1, lh = im->h >> lv ? im->h >> lv : 1;
                R.dnl = nl; R.dext = (VkExtent2D){lw, lh};
                rt_peek("depth", 0, rt->depth, im, lv, l0, nl);
                if (lw < w) w = lw; if (lh < h) h = lh; if (nl < layers) layers = nl;
                if ((tm & 1) && tm_marked(im, lv, l0, nl)) tm_ld |= 1u << 8;
                vka_img_written(im);
            }
        } else if (im) VRED_ONCE("depth target (format %#x) cannot be a Vulkan depth attachment: drawn without depth", rt->depth->d.format);
    }
    pass_redrawn(fb_im, nfb);
    if (w == UINT32_MAX) {   // no attachment at all (rasterizer discard, or targets Vulkan cannot take): the viewport's size, for side effects
        if (!d->has_vp) { VRED_ONCE("a draw with no render target and no viewport: skipped"); return 0; }
        w = (uint32_t)fabsf(d->vp[0][2]); h = (uint32_t)fabsf(d->vp[0][3]); if (!w) w = 1; if (!h) h = 1; layers = 1;
    }
    R.full_w = w; R.full_h = h; R.area_cut = 0;
    uint32_t aw = w, ah = h;
    // A pass that loads its attachments (no pending clears) over a large target bounds its renderArea to the far corner of what its first draw reaches, so a tiler loads and
    // stores only those pixels (DM_VK_RP_AREA). 1 (default): targets of at least 16M pixels (Splatoon Raiders' 6400x6400 ink map) and a scissor covering at most half of them.
    // 2: targets of at least 1M pixels and viewport 0 intersected with the scissor covering at most three quarters of them (vka_rp_area.h: ELDEN RING's 1152x648 dynamic
    // resolution inside 1920x1080). A later draw or clear outside the area ends the pass; targets with two such misses in a submission keep the whole target for the rest of it
    // DM_VK_RP_AREA_MPX=<n> (live, default 16): mode 1's size floor in millions of pixels (2^20). 3 takes Ocarina of Time's 2560x1440 window texture, whose UI and copy draw
    // into the 1280x720 crop (handheld scale 2): the pass then loads and stores a quarter of it (0.87 ms for 181 draws at every draw distance, 08.12., GPUPROF)
    int mode = VKA_ENV("DM_VK_RP_AREA", 1);
    if (mode > 0 && !PC.n && !d->rast_discard && (uint64_t)w * h >= (mode == 1 ? (uint64_t)VKA_ENV("DM_VK_RP_AREA_MPX", 16) << 20 : 1ull << 20) && !rp_miss_held(rt, has_rt)) {
        if (mode == 1 && has_sc) {
            int64_t x0 = sc->x < 0 ? 0 : sc->x, y0 = sc->y < 0 ? 0 : sc->y, x1 = (int64_t)sc->x + sc->w, y1 = (int64_t)sc->y + sc->h;
            if (x1 > w) x1 = w; if (y1 > h) y1 = h;
            if (x1 > x0 && y1 > y0 && (uint64_t)x1 * y1 * 2 <= (uint64_t)w * h && ((uint32_t)x1 < w || (uint32_t)y1 < h)) {
                aw = (uint32_t)x1; ah = (uint32_t)y1; R.area_cut = 1;
            }
        } else if (mode >= 2) { vka_rpa_draw r = rp_reach(d, sc, has_sc, vp_unbound); if (vka_rpa_cut(&r, w, h, &aw, &ah)) R.area_cut = 2; }
        if (R.area_cut) g_rpa_cut++;
    }
    R.area = (VkRect2D){{0, 0}, {aw, ah}}; R.layers = layers; R.samples = samples ? samples : 1;
    // The pending clears of these targets (PC): loadOp CLEAR when one covers its attachment and the attachment is the render area, else vkCmdClearAttachments once the pass
    // begins when the rectangle is inside the render area and the attachment has the pass's layers, else outside before it begins
    int nlate = 0; vka_pclear *late[NPC];
    unsigned char cleared[NPC] = {0};
    sa = da;
    for (int k = 0; k < PC.n; k++) {
        vka_pclear *c = &PC.c[k]; int ci = c->ci;
        int att = ci >= 0 ? ci < n && ca[ci].imageView && R.cnl[ci] == layers && R.cnl[ci] == c->nl
                          : R.dnl == layers && R.dnl == c->nl && (!(c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) || dp) && (!(c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) || sp);
        VkExtent2D e = ci >= 0 ? (ci < 8 ? R.cext[ci] : (VkExtent2D){0, 0}) : R.dext;
        int whole = att && !c->rc.offset.x && !c->rc.offset.y && c->rc.extent.width == w && c->rc.extent.height == h && e.width == w && e.height == h;
        int inarea = att && (uint32_t)c->rc.offset.x + c->rc.extent.width <= w && (uint32_t)c->rc.offset.y + c->rc.extent.height <= h;
        if (whole && !nlate) {   // (after a late one it would come first: late too)
            if (ci >= 0) { ca[ci].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; ca[ci].clearValue = c->in; }
            else { if (c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) { da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; da.clearValue.depthStencil.depth = c->in.depthStencil.depth; }
                   if (c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) { sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; sa.clearValue.depthStencil.stencil = c->in.depthStencil.stencil; } }
        } else if (inarea) late[nlate++] = c;
        else { vka_clear_outside(c); continue; }
        if (c->whole && c->fmt == c->im->f.vk) cleared[k] = 1;
        if (ci < 0) { if (c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) R.zwrote = 1; if (c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) R.swrote = 1; }   // the pass writes the plane (draw_body's feedback rule)
    }
    if (sp) sp = &sa;
    if ((dp || sp) && VKA_ENV("DM_VK_LRZ_TOUCH", 0)) vka_lrz_touch(g_cb, s_im[8], dp && da.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD);   // Adreno LRZ (vka_tex.c), outside the pass
    #undef INAREA
    #undef WHOLE
    if (VKA_ENV("DM_VK_LDC_LOG", 0) && (R.area_cut || aw != w || ah != h || layers != 1 || R.samples != 1 || R.nbc)) {
        static int oc; if (oc++ < 20) VLOG("ldc outer skip %ux%ux%u area_cut=%d aw=%u ah=%u samp=%u nbc=%d", w, h, layers, R.area_cut, aw, ah, R.samples, R.nbc);
    }
    if (!R.area_cut && aw == w && ah == h && layers == 1 && R.samples == 1 && !R.nbc && open_draw_covers(d, w, h, sc, has_sc, dp != NULL, sp != NULL)) {
        const vka_shader *fs = g_open_cov.sh[1];
        for (int i = 0; i < n; i++) {
            if (!ca[i].imageView || ca[i].loadOp != VK_ATTACHMENT_LOAD_OP_LOAD || R.ckind[i] != 0 || R.cnl[i] != 1 || R.cext[i].width != w || R.cext[i].height != h) continue;
            if ((d->color.blend_en >> i & 1) || !(fs->e->fout_mask >> i & 1)) continue;
            uint8_t fm = fmt_ch_mask(R.cf[i]);
            if (!fm || (((d->chmask.mask >> (4 * i)) & fs->fcomp[i] & fm) != fm)) continue;
            ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            if (g_ldc_att++ == 0)
                VLOG("first-draw full coverage: LOAD_OP_DONT_CARE active (frame %llu, attachment %d %ux%u fmt %d, vs %016llx fs %016llx)",
                     (unsigned long long)vka_frame(), i, w, h, R.cf[i], (unsigned long long)g_open_cov.sh[0]->key, (unsigned long long)fs->key);
        }
    }
    int mask_color = V.qcom_old && has_rt && !rt->n && mask_color_draw(fs, d);
    if ((depth_color || mask_color) && !n && depth_color_format(R.df) && layers == 1 && samples == 1) {
        if (depth_color) R.depth_color = s_im[8]->fragdepth = 1;   // restore guest targets on the next colour draw even if allocation fails
        else R.mask_color = 1;
        vka_img *im = depth_color_image(w, h);
        VkImageView view = im ? vka_view(im, im->f.view, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, NULL) : VK_NULL_HANDLE;
        if (view) {
            ca[0] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view,
                .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE};
            R.ncolor = n = 1; R.cf[0] = im->f.view;
            s_im[0] = im; s_nl[0] = 1;
        } else VRED_ONCE("no colour attachment for the depth-only driver workaround");
    }
    R.fragdepth = dp && s_im[8]->fragdepth;
    vka_tex_feedback(fb_im, fb_lv, nfb);
    uint64_t dc_cf = vka_frame();
    for (int fi = 0; fi < nfb; fi++) if (fb_im[fi] && fb_im[fi]->dc_seen_frame != dc_cf) { fb_im[fi]->dc_seen_frame = dc_cf; if (fb_im[fi]->dc_frames < 255) fb_im[fi]->dc_frames++; }
    uint32_t tm_ldd = 0, tm_st = 0;   // DM_VK_TILE_MEM bit 1: loads and stores dropped for the game's discards
    if (tm & 1) {
        if (R.nbc) tm_ld &= ~0xffu;   // (a block-compressed target's shadow is copied back: kept)
        for (int i = 0; i < n; i++) if ((tm_ld >> i & 1) && ca[i].imageView && ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) { ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; tm_ldd |= 1u << i; }
        if ((tm_ld >> 8 & 1) && (dp || sp) && da.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD && (!sp || sa.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD)) {
            da.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; if (sp) sa.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; tm_ldd |= 1u << 8; }
        tm_st = has_rt ? vka_exec_discard_ahead(rt) : 0;
        if (R.nbc) tm_st &= ~0xffu;
        for (int i = 0; i < n; i++) if ((tm_st >> i & 1) && ca[i].imageView) ca[i].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; else tm_st &= ~(1u << i);
        if ((tm_st >> 8 & 1) && (dp || sp)) { da.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; if (sp) sa.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; } else tm_st &= ~(1u << 8);
        R.tm_pend = tm_st;
    }
    int dc_mode = VKA_ENV("DM_VK_STORE_DC", 0), dc_sel = dc_mode ? 0 : VKA_ENV("DM_VK_STORE_DC_SEL", 0);
    uint32_t dc_mask = dc_mode >= 5 ? dc_liveness_mask(dc_cf, dc_mode, n, ca, dp, sp, s_im, rt, has_rt, nlate, R.area_cut, R.nbc, 0x3ffu) : vka_exec_store_dc(rt, has_rt, w, h);
    int dc_cls[10]; if (dc_sel) dc_mask = dc_sel_mask(dc_sel, dc_cf, n, ca, dp, sp, s_im, rt, has_rt, nlate, w, h, R.samples, dc_cls);
    if (R.nbc) dc_mask &= ~0xffu;
    if (dc_sel && dc_mask) for (int i = 0; i < 10; i++) if ((dc_mask >> i & 1) && (i < 8 ? i < n && ca[i].imageView : i == 8 ? dp != NULL : sp && !(dp && (dc_mask >> 8 & 1)))) {
        const vka_img *im = s_im[i < 8 ? i : 8]; g_sel_n[dc_cls[i]]++; g_sel_b[dc_cls[i]] += (uint64_t)w * h * layers * R.samples * (im ? im->f.bpb : 4); }
    g_sdc_passes++;
    if (dc_mask) {
        for (int i = 0; i < n; i++) if (ca[i].imageView && (dc_mask >> i & 1)) { ca[i].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; g_sdc_color++; }
        if (dp && (dc_mask >> 8 & 1)) { da.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; g_sdc_depth++; }
        if (sp && (dc_mask >> 9 & 1)) { sa.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; if (!(dp && (dc_mask >> 8 & 1))) g_sdc_depth++; }
    }
    if (vka_meminv_on) vka_meminv_pass(w, h, layers, R.samples, n, ca, R.cf, s_im, dp ? dp : sp, R.df ? R.df : R.sf);   // DM_VK_MEM_INVENTORY
    tm_count(tm, n, ca, dp, sp, s_im, tm_ldd, tm_st);
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = R.area, .layerCount = layers, .colorAttachmentCount = (uint32_t)n, .pColorAttachments = ca,
                          .pDepthAttachment = dp, .pStencilAttachment = sp};
    if (vka_gp_active) {   // DM_VK_GPUPROF: what the pass is, for the step it ends
        char b[96]; size_t bn = (size_t)snprintf(b, sizeof b, "%ux%ux%u", w, h, layers);
        for (int i = 0; i < n && bn < sizeof b; i++) if (ca[i].imageView) bn += (size_t)snprintf(b + bn, sizeof b - bn, " c%d:%d%s", i, R.cf[i], ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "C" : ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE ? "D" : "");
        if (dp || sp) snprintf(b + bn, bn < sizeof b ? sizeof b - bn : 0, " d:%d%s", R.df ? R.df : R.sf, (dp ? dp : sp)->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "C" : "");
        vka_gp_pass(b);
    }
    R.classic = 0;
    if (def_mode()) def_pass_begin();   // DM_VK_PASS_BAR=4: the deferred barrier first when these targets meet what it holds back
    g_def.allow = 1;   // (the begin below is this pass's own: vka_def_hook lets it through)
    if (vka_classic_rp()) {   // DM_VK_CLASSIC_RP: the same pass as a VkRenderPass with an imageless framebuffer
        rpkey k; memset(&k, 0, sizeof k); fbkey fk; memset(&fk, 0, sizeof fk);
        VkImageView views[9]; VkClearValue cv[9]; uint32_t na = 0;
        k.n = (uint32_t)n; k.samples = R.samples;
        for (int i = 0; i < n; i++) {
            if (!ca[i].imageView) { k.cf[i] = VK_FORMAT_UNDEFINED; continue; }
            k.cf[i] = R.cf[i];
            if (ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) k.clear |= 1u << i;
            else if (ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE) k.dont_care |= 1u << i;
            if (ca[i].storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE) k.store_dc |= 1u << i;
            fk.a[na] = fb_att(s_im[i], s_lv[i], s_nl[i], R.cf[i]); views[na] = ca[i].imageView; cv[na++] = ca[i].clearValue;
        }
        if (dp || sp) {
            k.ds = R.df ? R.df : R.sf; k.d = dp != NULL; k.s = sp != NULL;
            if (dp && dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) k.clear |= 1u << 8; if (sp && sp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) k.clear |= 1u << 9;
            if (dp && dp->storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE) k.store_dc |= 1u << 8; if (sp && sp->storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE) k.store_dc |= 1u << 9;
            fk.a[na] = fb_att(s_im[8], s_lv[8], s_nl[8], k.ds); views[na] = da.imageView;
            cv[na].depthStencil.depth = da.clearValue.depthStencil.depth; cv[na++].depthStencil.stencil = sa.clearValue.depthStencil.stencil;
        }
        VkRenderPass rp = rp_obtain(&k, VKRL_PASS);
        fk.rp = rp; fk.w = w; fk.h = h; fk.layers = layers; fk.na = na;
        VkFramebuffer fb = rp ? fb_obtain(&fk) : VK_NULL_HANDLE;   // (none only when the driver refused one: the pass falls back to dynamic rendering, logged red)
        if (fb) {
            VkRenderPassAttachmentBeginInfo ab = {VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO, NULL, na, views};
            VkRenderPassBeginInfo rb = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .pNext = na ? &ab : NULL, .renderPass = rp, .framebuffer = fb, .renderArea = R.area, .clearValueCount = na, .pClearValues = cv};
            vk.vkCmdBeginRenderPass(g_cb, &rb, VK_SUBPASS_CONTENTS_INLINE); R.classic = 1;
        }
    }
    if (dp) {   // DM_VK_XP_TS bit 4, narrowed by DM_VK_XP_TS_SEL (experiment): 1 only when the depth image differs from the last depth pass's, 2 only with a depth clear
                // at the begin, 4 only after a depth pass of at least 8192 pixels a side (each set bit must hold)
        static const vka_img *last; static uint32_t lastw; int sel = VKA_ENV("DM_VK_XP_TS_SEL", 0); const vka_img *cur = s_im[8];
        if ((!(sel & 1) || cur != last) && (!(sel & 2) || dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) && (!(sel & 4) || lastw >= 8192)) vka_xp_ts(g_cb, 4);
        last = cur; lastw = w;
    }
    VkRenderingFragmentShadingRateAttachmentInfoKHR fsa; int vatt = vrsd_pass_begin(&fsa);   // DM_VK_VRS_DIST: the material pass's rate image
    if (vatt && R.classic) vatt = 0;
    if (vatt) ri.pNext = &fsa;
    if (!R.classic) vk.vkCmdBeginRendering(g_cb, &ri);
    g_def.allow = 0; g_rp_open = 1;
    if (V.vrs) vrs_pass(ca, n, dp || sp, vatt);   // the pass's fragment shading rate (DM_VK_VRS; vatt: DM_VK_VRS_DIST's rate image bound)
    R.on = 1; vka_n_rp++;
    if (g_dyn_filter == 2) vka_dyn_invalidate();   // DM_VK_DYN_FILTER=2: reset every cached state at each pass (bisect)
    else if (V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY) dy_forget_ds();   // the driver can drop depth and stencil state when rendering begins
    g_zdir = 0;
    if (dp) { g_zs.npb++; if (dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) g_zs.nlc++; for (int k = 0; k < nlate; k++) if (late[k]->asp & VK_IMAGE_ASPECT_DEPTH_BIT) g_zs.ncl++; }
    g_rtl_pass = rtl_size(w, h); g_rtl_d = 0;
    g_mvs_scene = 0;
    { int mv = (int)VKA_ENV("DM_VK_MIN_VERTS_SCENE", 0);
      if (mv > 0 && R.ncolor == 1 && R.nci == 1 && R.cim[0] && R.dim && R.cf[0] == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && R.df == VK_FORMAT_D32_SFLOAT && R.samples <= 1) {
          const vka_img *c = R.cim[0], *dd = R.dim; uint32_t cw = c->w >> R.clv[0], ch = c->h >> R.clv[0], dlv = 0;
          while (dlv + 1 < dd->levels && (dd->w >> dlv) > cw) dlv++;
          g_mvs_scene = cw >= 256 && (dd->w >> dlv) == cw && (dd->h >> dlv) == ch;
          if (g_mvs_scene) {
              g_mvs_passes++; uint64_t f = vka_frame();
              if (f - g_mvs_frame >= 300) { VLOG("min verts scene: n=%d, skipped %lld draws in %lld scene passes", mv, g_mvs_skip, g_mvs_passes); mvs_log(); g_mvs_frame = f; g_mvs_skip = g_mvs_passes = 0; }
          }
      } }
    vka_fgui_pass_begin(n > 0 && has_rt && rt->color[0] ? rt->color[0]->serial : 0, w, h);   // DM_FG_UI_T2T_LOG
    if (g_rtl_pass && rtl_room()) {   // DM_VK_RT_LOG: the pass's targets
        char b[600]; size_t bn = 0;
        for (int i = 0; i < n && bn < sizeof b; i++) if (ca[i].imageView) {
            const VkClearColorValue *c = &ca[i].clearValue.color;
            bn += (size_t)snprintf(b + bn, sizeof b - bn, " c%d serial %llu VkFormat %d %s", i, has_rt && rt->color[i] ? (unsigned long long)rt->color[i]->serial : 0ull, R.cf[i],
                                   ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD");
            if (ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && bn < sizeof b) bn += (size_t)snprintf(b + bn, sizeof b - bn, " (%g %g %g %g / %08x %08x %08x %08x)", c->float32[0], c->float32[1], c->float32[2], c->float32[3],
                                                                                          c->uint32[0], c->uint32[1], c->uint32[2], c->uint32[3]);
        }
        if (dp && bn < sizeof b) bn += (size_t)snprintf(b + bn, sizeof b - bn, " depth serial %llu VkFormat %d %s %g", rt->depth ? (unsigned long long)rt->depth->serial : 0ull, R.df,
                                                      dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD", dp->clearValue.depthStencil.depth);
        if (sp && bn < sizeof b) snprintf(b + bn, sizeof b - bn, " stencil %s %u", sp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD", sp->clearValue.depthStencil.stencil);
        uint64_t vka_frame(void);
        VLOG("rt log pass %llu begin: frame %llu %ux%ux%u, %d late clears:%s", (unsigned long long)vka_n_rp + 1, (unsigned long long)vka_frame(), w, h, layers, nlate, b);
    }
    { static int zl = -1, zmin; if (zl < 0) { zl = VKA_ENV("DM_VK_ZLOG", 0); zmin = VKA_ENV("DM_VK_ZLOG_MIN", 4096); }
      g_zlog_pass = zl && dp && w >= (uint32_t)zmin && h >= (uint32_t)zmin;
      if (g_zlog_pass && zlog_room()) VLOG("zlog pass %llu begin %ux%ux%u depth serial %llu VkFormat %d %s, %d late clears, %d colour targets, stencil %d, %s", (unsigned long long)vka_n_rp, w, h, layers,
                                           (unsigned long long)rt->depth->serial, R.df, dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD", nlate, n, sp != NULL, R.classic ? "render pass" : "dynamic rendering"); }
    for (int k = 0; k < nlate; k++) { VkClearAttachment c = {late[k]->asp, late[k]->ci >= 0 ? (uint32_t)late[k]->ci : 0, late[k]->in}; VkClearRect cr = {late[k]->rc, 0, layers}; vk.vkCmdClearAttachments(g_cb, 1, &c, 1, &cr); }
    for (int k = 0; k < PC.n; k++) if (cleared[k]) {
        const vka_pclear *c = &PC.c[k];
        vka_tex_cleared(c->im, c->asp, c->lv, c->l0, c->nl);
    }
    R.rt_cont = PC.rt_cont; PC.n = 0; PC.rt_cont = 0;   // a SET_RT of these targets after the clears: as one continuing the pass (draw_body)
    return 1;
}
int vka_pass_keep(void) { return g_pass_keep; }
void vka_rp_set_rt(const p_set_rt *rt) {
    if (R.on && rt && rt_same(rt, 1, &R.rt)) R.rt_cont = 1;
    else if (!R.on && PC.n && rt && rt_same(rt, 1, &PC.rt)) PC.rt_cont = 1;
}
// A game barrier (nvnCommandBufferBarrier) with a draw pass open. NVN orders the work before it against the work after it (ORDER_PRIMITIVES / ORDER_FRAGMENTS, the cache
// invalidations); the replay used to end the pass there and record a full barrier, so every barrier between draws into the same targets cost a pass end, a store and a
// load of every attachment on a tiler (the next draw reopens it with LOAD). Inside a pass Vulkan already keeps the attachment writes of draws in rasterization order, so
// what a barrier between two draws of one pass can order is: memory the earlier draws wrote with shader stores (the pass then ends at once, as nvn_mtl.m's OP_BARRIER
// does for a pass with shader writes), and an attachment of the pass that a later draw samples (a feedback read: the pass ends before that draw, bar_hazard). Everything
// else the draws read was written before the pass began, behind the barrier that ended what wrote it. DM_VK_BAR_KEEP=1 takes such barriers inside the pass (live;
// default 0 until phone-checked); the counts are in the replay statistics line either way
int vka_rp_game_barrier(uint32_t bits) {
    (void)bits;
    if (!R.on) return 0;
    g_bar_in++;
    if (R.swrite || !VKA_ENV("DM_VK_BAR_KEEP", 1)) return 0;
    R.bar_pending = 1; g_bar_kept++;
    if (R.df) g_zs.nbk++;
    if (g_zlog_pass && zlog_room()) VLOG("zlog game barrier %#x kept inside pass %llu", bits, (unsigned long long)vka_n_rp);
    return 1;
}
void vka_rp_bar_stats(char *b, size_t n, double frames) {
    static uint64_t i0, k0, l0;
    if (frames > 0 && (g_def.made || g_def.kept)) { VLOG("deferred pass barriers per frame (DM_VK_PASS_BAR=%d): %.1f made, %.1f passes began without one", pb_now(), g_def.made / frames, g_def.kept / frames); g_def.made = g_def.kept = 0; }
    { char t[400]; int k = 0; for (int i = 0; i < 13; i++) if (g_ct_seen[i]) { k += snprintf(t + k, sizeof t - k, " %s %.1f/%.1f", g_ct_kind[i], g_ct_n[i] / frames, g_ct_seen[i] / frames); if (k >= (int)sizeof t) break; }
      if (frames > 0 && k && (pb_now() == 5 || pb_now() == 6)) VLOG("compute / transfer barriers per frame (DM_VK_PASS_BAR=%d), made / commands:%s", pb_now(), t);
      memset(g_ct_n, 0, sizeof g_ct_n); memset(g_ct_seen, 0, sizeof g_ct_seen); }
    { uint64_t gr = 0, gn = 0, gh = 0, gs = 0; vka_tex_gw_snap_stats(&gr, &gn, &gh, &gs);
      if (frames > 0 && g_ub_snaps) { VLOG("uniform buffer snapshots per frame (DM_VK_UB_SNAP / DM_NVN_WB_COPY): %.1f copied (%.0f KB, %.2f ms), %.1f reused (%.1f by a later submission, DM_VK_SNAP_XSUB); gw_read %.0f/f, avg g_ngw %.1f, hits %.1f/f, fast-skip %.1f%% (DM_VK_GW_FAST=%d)",
                                           g_ub_snaps / frames, g_ub_snap_bytes / 1024.0 / frames, g_ub_snap_ns / 1e6 / frames, g_ub_snap_hits / frames, g_ub_snap_xhits / frames,
                                           gr / frames, gr ? (double)gn / (double)gr : 0.0, gh / frames, gr ? 100.0 * (double)gs / (double)gr : 0.0, VKA_ENV("DM_VK_GW_FAST", 0) != 0);
                                      g_ub_snaps = g_ub_snap_hits = g_ub_snap_xhits = g_ub_snap_bytes = g_ub_snap_ns = 0; } }
    if (frames > 0 && (g_sb_snaps || g_sb_snap_big || g_sb_snap_gpu)) { VLOG("read-only storage snapshots per frame (DM_VK_SB_SNAP): %.1f copied (%.0f KB), %.1f too large, %.1f GPU-written: in place", g_sb_snaps / frames, g_sb_snap_bytes / frames / 1024, g_sb_snap_big / frames, g_sb_snap_gpu / frames); g_sb_snaps = g_sb_snap_bytes = g_sb_snap_big = g_sb_snap_gpu = 0; }
    if (frames > 0 && (g_oot_sb_allocs || g_oot_sb_hits || g_oot_sb_miss)) { VLOG("oot shadow ssbo per frame (DM_OOT_OVERLAP): %.1f allocs (%.0f KB), %.1f reader hits, %.1f misses/full", g_oot_sb_allocs / frames, g_oot_sb_bytes / 1024.0 / frames, g_oot_sb_hits / frames, g_oot_sb_miss / frames); g_oot_sb_allocs = g_oot_sb_bytes = g_oot_sb_hits = g_oot_sb_miss = 0; }
    if (frames > 0 && (g_vb_snaps || g_vb_snap_big)) { VLOG("vertex/index snapshots per frame (DM_VK_VB_SNAP): %.1f copied (%.0f KB), %.1f reused, %.1f too large, %.1f GPU-written: in place", g_vb_snaps / frames, g_vb_snap_bytes / frames / 1024, g_vb_snap_hits / frames, g_vb_snap_big / frames, g_vb_snap_gpu / frames);
    if (frames > 0 && g_ind_snaps) { VLOG("indirect argument copies per frame (DM_NVN_WB_COPY): %.1f", g_ind_snaps / frames); g_ind_snaps = 0; }
                                                      g_vb_snaps = g_vb_snap_hits = g_vb_snap_bytes = g_vb_snap_big = g_vb_snap_gpu = 0; }
    if (frames > 0 && g_why[0].f) {
        char w[800]; size_t k = 0; w[0] = 0;
        for (int i = 0; i < NWHY && g_why[i].f && k < sizeof w; i++) k += (size_t)snprintf(w + k, sizeof w - k, " %s:%d %.1f", g_why[i].f, g_why[i].l, g_why[i].n / frames);
        VLOG("passes reopened over the same targets per frame, by what ended the one before:%s", w);
        if (VKA_ENV("DM_VK_PM_CLEAR", 0) || VKA_ENV("DM_VK_PM_DISPATCH", 0))
            VLOG("pass merge: clears kept in pass %.1f, submit splits avoided 0.0 (not built), dispatches moved %.1f (dropped %.1f, ended at a draw %.1f), passes per frame %.1f",
                 g_pmc.clears / frames, g_pmc.moved / frames, g_pmc.dropped / frames, g_pmc.haz / frames, (double)(vka_n_rp - g_pmc.n_rp0) / frames);
        g_pmc.clears = g_pmc.moved = g_pmc.dropped = g_pmc.haz = 0; g_pmc.n_rp0 = vka_n_rp;
        memset(g_why, 0, sizeof g_why);
    }
    if (frames > 0) pe_stats();   // DM_VK_PASS_EVERY_KEY
    if (frames > 0 && (VKA_ENV("DM_VK_STORE_DC", 0) || g_sdc_depth || g_sdc_color || g_sdc_unexpected)) {
        VLOG("store_dc: %llu depth, %llu color discarded / %llu passes (unexpected=%llu)", (unsigned long long)g_sdc_depth, (unsigned long long)g_sdc_color, (unsigned long long)g_sdc_passes, (unsigned long long)g_sdc_unexpected);
    }
    if (frames > 0 && VKA_ENV("DM_VK_STORE_DC_SEL", 0)) {
        VLOG("store_dc_sel=%d over %.0f frames (stores discarded, MB a frame): a scene depth %llu %.1f, b colour %llu %.1f, c helper/MSAA %llu %.1f, d shadow depth %llu %.1f; unexpected=%llu",
             VKA_ENV("DM_VK_STORE_DC_SEL", 0), frames, (unsigned long long)g_sel_n[0], g_sel_b[0] / frames / 1048576.0, (unsigned long long)g_sel_n[1], g_sel_b[1] / frames / 1048576.0,
             (unsigned long long)g_sel_n[2], g_sel_b[2] / frames / 1048576.0, (unsigned long long)g_sel_n[3], g_sel_b[3] / frames / 1048576.0, (unsigned long long)g_sdc_unexpected);
    }
    memset(g_sel_n, 0, sizeof g_sel_n); memset(g_sel_b, 0, sizeof g_sel_b);
    g_sdc_depth = g_sdc_color = g_sdc_passes = g_sdc_unexpected = 0;
    if (frames <= 0 || g_bar_in == i0) { if (n) b[0] = 0; i0 = g_bar_in; k0 = g_bar_kept; l0 = g_bar_late; return; }
    snprintf(b, n, "game barriers inside a draw pass per frame: %.1f, %.1f taken inside it (DM_VK_BAR_KEEP), %.1f of those ended it later at a draw sampling its targets or writing memory",
             (g_bar_in - i0) / frames, (g_bar_kept - k0) / frames, (g_bar_late - l0) / frames);
    i0 = g_bar_in; k0 = g_bar_kept; l0 = g_bar_late;
}
int vka_rp_is_open(void) { return R.on; }
int vka_rp_open_for(const p_set_rt *rt, int has_rt) { return R.on && rt_same(rt, has_rt, &R.rt); }
// The open pass has a depth or stencil attachment; *w, *h: its render area (vka_exec.c chunk_check: a pass ended to split a submission is begun again with LOAD)
int vka_rp_depth(uint32_t *w, uint32_t *h) { if (w) *w = R.area.extent.width; if (h) *h = R.area.extent.height; return R.on && (R.df || R.sf); }
// The draw about to come may start a new part of the submission: no pass is open over its targets and no clear waits for them (an open pass over other targets ends at it anyway)
int vka_rp_split_ok(const p_set_rt *rt, int has_rt) { return R.on ? !rt_same(rt, has_rt, &R.rt) : PC.n ? has_rt && !rt_same(rt, has_rt, &PC.rt) : 1; }
void vka_draw_cb_switch(VkCommandBuffer cb) { g_cb = cb; vka_dyn_invalidate(); }   // the submission goes on in another command buffer (vka_exec.c chunk): its bound state is gone; pending vertex barrier carries across parts in queue order
// Before a clear of these targets records anything (vka_tex_get may record a first upload): a pass over other targets ends, pending clears of other targets are done
// DM_VK_PM_CLEAR (live, default 0): a clear whose target is an attachment of the open pass, bound through other targets (the game binds only that target to clear it), goes
// into the pass (vkCmdClearAttachments) instead of ending it: the scene's pass was reopened with LOAD after such a clear (Ocarina, vka_draw.c prep_clear 1.0 a frame)
static int pm_att(const p_set_rt *rt, int has_rt, int ci) {   // the open pass's attachment the clear's target is: colour index, 8 depth / stencil, -1 none
    if (!R.on || !has_rt || !R.rt.has || !VKA_ENV("DM_VK_PM_CLEAR", 0)) return -1;
    if (ci < 0) { rt_att a = rt_att_of(rt->depth, &rt->dview, rt->has_dview); return a.id && att_same(&a, &R.rt.d) ? 8 : -1; }
    if (ci >= rt->n || ci >= 8 || !rt->color[ci]) return -1;
    rt_att a = rt_att_of(rt->color[ci], &rt->cview[ci], rt->has_cview[ci]);
    for (int j = 0; j < R.rt.n; j++) if (a.id && att_same(&a, &R.rt.c[j])) return j;
    return -1;
}
void vka_rp_prep_clear(const p_set_rt *rt, int has_rt, int ci) {
    if (R.on) { if (!rt_same(rt, has_rt, &R.rt) && pm_att(rt, has_rt, ci) < 0) vka_rp_end(); }
    else if (PC.n && !rt_same(rt, has_rt, &PC.rt)) pc_flush();
}
// A clear of one of the bound targets (colour index ci, or depth / stencil when ci < 0) inside the render pass: an open pass over the same targets takes it as
// vkCmdClearAttachments (rasterization-ordered with its draws), a closed one opens over them with it (loadOp CLEAR). 0 = not here: the caller ends the pass and clears outside.
// rc is in the attachment's level (the scissored part), nl the layers the clear names: they must be the attachment's own, within the render area
int vka_rp_clear(const p_set_rt *rt, int has_rt, const vka_dstate *d, const vka_pclear *c) {
    (void)d;
    if (!g_cb || !has_rt || !draws_on()) return 0;
    if (PE.on && PE.fr == vka_frame() && rt_same(rt, has_rt, &PE.rt)) return 1;   // a clear inside a pass DM_VK_PASS_EVERY_KEY leaves out: left out with it
    int ci = c->ci, pm = 0;   // ci: the pass's attachment
    if (R.on && !rt_same(rt, has_rt, &R.rt)) { int a = pm_att(rt, has_rt, c->ci); if (a < 0) return 0; ci = a == 8 ? -1 : a; pm = 1; }
    if (!R.on) {
        if (PC.n && (!rt_same(rt, has_rt, &PC.rt) || PC.n == NPC)) pc_flush();
        if (!PC.n) PC.rt = rt_key_of(rt, has_rt);
        PC.c[PC.n++] = *c;
        return 1;
    }
    uint32_t nl = c->nl; VkRect2D rc = c->rc;
    if (ci >= 0 ? ci >= 8 || !R.cf[ci] || R.cnl[ci] != nl || nl != R.layers : ((c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) && !R.df) || ((c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) && !R.sf) || R.dnl != nl || nl != R.layers) return 0;
    if ((uint32_t)rc.offset.x + rc.extent.width > R.area.extent.width || (uint32_t)rc.offset.y + rc.extent.height > R.area.extent.height) {
        if (R.area_cut) { rp_miss_note(&R.rt); g_rpa_clearend++; }
        return 0;
    }
    if (ci < 0) {   // a depth / stencil plane draws of the pass sampled: cleared outside, after them (a write after a sample, as draw_body's feedback rule)
        unsigned cw = ((c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) ? VKDS_DEPTH : 0) | ((c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) ? VKDS_STENCIL : 0);
        if (VKA_ENV("DM_VK_ZS_SPLIT", 1) ? vkds_end(0, 0, cw, 0, (unsigned)R.dread) : cw && R.dread) return 0;
        if (cw & VKDS_DEPTH) R.zwrote = 1; if (cw & VKDS_STENCIL) R.swrote = 1;
    }
    VkClearAttachment ca = {c->asp, ci >= 0 ? (uint32_t)ci : 0, c->in}; VkClearRect cr = {rc, 0, nl};
    vka_oq_pass_end();   // a clear adds no samples on NVN: outside any occlusion query (the next draw begins another)
    vk.vkCmdClearAttachments(g_cb, 1, &ca, 1, &cr);
    g_pmc.clears += pm;
    if (c->whole && c->fmt == c->im->f.vk) vka_tex_cleared(c->im, c->asp, c->lv, c->l0, c->nl);
    if (c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) { g_zs.ncl++; if (g_zlog_pass && zlog_room()) VLOG("zlog depth clear inside pass %llu: %.6f at %d,%d %ux%u", (unsigned long long)vka_n_rp, c->in.depthStencil.depth, rc.offset.x, rc.offset.y, rc.extent.width, rc.extent.height); }
    return 1;
}

// ---------- Formats and fixed-function mappings ----------
// NVN vertex formats 0x01-0x30: four rows (1-4 components) of {UNORM8, SNORM8, UINT8, SINT8, FLOAT16, UNORM16, SNORM16, UINT16, SINT16, FLOAT32, UINT32, SINT32}
#define VF(n, s) VK_FORMAT_##n##_##s
static const VkFormat VROW[4][12] = {
    {VF(R8, UNORM), VF(R8, SNORM), VF(R8, UINT), VF(R8, SINT), VF(R16, SFLOAT), VF(R16, UNORM), VF(R16, SNORM), VF(R16, UINT), VF(R16, SINT), VF(R32, SFLOAT), VF(R32, UINT), VF(R32, SINT)},
    {VF(R8G8, UNORM), VF(R8G8, SNORM), VF(R8G8, UINT), VF(R8G8, SINT), VF(R16G16, SFLOAT), VF(R16G16, UNORM), VF(R16G16, SNORM), VF(R16G16, UINT), VF(R16G16, SINT), VF(R32G32, SFLOAT), VF(R32G32, UINT), VF(R32G32, SINT)},
    {VF(R8G8B8, UNORM), VF(R8G8B8, SNORM), VF(R8G8B8, UINT), VF(R8G8B8, SINT), VF(R16G16B16, SFLOAT), VF(R16G16B16, UNORM), VF(R16G16B16, SNORM), VF(R16G16B16, UINT), VF(R16G16B16, SINT), VF(R32G32B32, SFLOAT), VF(R32G32B32, UINT), VF(R32G32B32, SINT)},
    {VF(R8G8B8A8, UNORM), VF(R8G8B8A8, SNORM), VF(R8G8B8A8, UINT), VF(R8G8B8A8, SINT), VF(R16G16B16A16, SFLOAT), VF(R16G16B16A16, UNORM), VF(R16G16B16A16, SNORM), VF(R16G16B16A16, UINT), VF(R16G16B16A16, SINT), VF(R32G32B32A32, SFLOAT), VF(R32G32B32A32, UINT), VF(R32G32B32A32, SINT)},
};
static const VkFormat VSCALED[4][2][2] = {   // [components][8 / 16 bits][unsigned / signed]
    {{VF(R8, USCALED), VF(R8, SSCALED)}, {VF(R16, USCALED), VF(R16, SSCALED)}}, {{VF(R8G8, USCALED), VF(R8G8, SSCALED)}, {VF(R16G16, USCALED), VF(R16G16, SSCALED)}},
    {{VF(R8G8B8, USCALED), VF(R8G8B8, SSCALED)}, {VF(R16G16B16, USCALED), VF(R16G16B16, SSCALED)}}, {{VF(R8G8B8A8, USCALED), VF(R8G8B8A8, SSCALED)}, {VF(R16G16B16A16, USCALED), VF(R16G16B16A16, SSCALED)}}};
#undef VF
// The Vulkan format for NVN vertex format f whose shader input has class want (DMSH_VK_TYPE_*): the format's own when its class matches, else the same layout in that class
// (Vulkan wants the classes equal). An integer format into a float input keeps its own format and *retype says the input's class must change (DMSH_VK_TYPE_SINT / UINT):
// Maxwell's fetch puts the integer's bits in the register the shader bit-casts, so the vertex module is rewritten to declare that input as an integer vector (vka_spvpatch.c).
// VK_FORMAT_UNDEFINED = not mapped
static VkFormat vin_format(int f, int want, int *changed, int *retype) {
    *changed = 0; *retype = 0;
    int n = 0, col = -1;   // row (components) and column of VROW, or a scaled / packed format
    if (f >= 0x01 && f <= 0x30) { n = (f - 1) / 12 + 1; col = (f - 1) % 12; }
    else if (f >= 0x51 && f <= 0x68) {   // integers read as floats (nvn_mtl.m vconv_i2f): USCALED / SSCALED, none for 32 bits
        int i = (f - 0x51) >> 1, sg = (f - 0x51) & 1, bits = 8 << (i % 3); n = i / 3 + 1;
        if (bits < 32 && want == DMSH_VK_TYPE_FLOAT) return VSCALED[n - 1][bits == 16][sg];
        col = bits == 8 ? 2 + sg : bits == 16 ? 7 + sg : 10 + sg; *changed = want == DMSH_VK_TYPE_FLOAT;
        if (want == DMSH_VK_TYPE_FLOAT) return VROW[n - 1][col];
    } else {
        VkFormat p = f == 0x3D ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : f == 0x69 ? VK_FORMAT_A2B10G10R10_SNORM_PACK32 : f == 0x3F ? VK_FORMAT_B10G11R11_UFLOAT_PACK32 : f == 0x9A ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_UNDEFINED;
        if (p && want != DMSH_VK_TYPE_FLOAT) { *changed = 1; return want == DMSH_VK_TYPE_UINT ? VK_FORMAT_R32_UINT : VK_FORMAT_R32_SINT; }
        return p;
    }
    static const uint8_t cls[12] = {0, 0, 2, 1, 0, 0, 0, 2, 1, 0, 2, 1};   // DMSH_VK_TYPE_* of each column
    if (cls[col] == want) return VROW[n - 1][col];
    if (want == DMSH_VK_TYPE_FLOAT && retype) { *retype = cls[col]; return VROW[n - 1][col]; }
    *changed = 1;
    int bits = col < 4 ? 8 : col < 9 ? 16 : 32, sg = col == 1 || col == 3 || col == 6 || col == 8 || col == 11;
    if (want == DMSH_VK_TYPE_FLOAT) return bits < 32 ? VSCALED[n - 1][bits == 16][sg] : VROW[n - 1][9];
    int base = bits == 8 ? 2 : bits == 16 ? 7 : 10;   // the integer of the same width, in the class asked
    return VROW[n - 1][base + (want == DMSH_VK_TYPE_SINT)];
}
static VkBlendFactor bfac(int f) {
    switch (f) {
    case NVN_BLEND_FUNC_ZERO: return VK_BLEND_FACTOR_ZERO; case NVN_BLEND_FUNC_ONE: return VK_BLEND_FACTOR_ONE;
    case NVN_BLEND_FUNC_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case NVN_BLEND_FUNC_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case NVN_BLEND_FUNC_DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case NVN_BLEND_FUNC_DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case NVN_BLEND_FUNC_SRC_ALPHA_SATURATE: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case NVN_BLEND_FUNC_SRC1_COLOR: return VK_BLEND_FACTOR_SRC1_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_SRC1_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case NVN_BLEND_FUNC_SRC1_ALPHA: return VK_BLEND_FACTOR_SRC1_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case NVN_BLEND_FUNC_CONSTANT_COLOR: return VK_BLEND_FACTOR_CONSTANT_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_CONSTANT_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case NVN_BLEND_FUNC_CONSTANT_ALPHA: return VK_BLEND_FACTOR_CONSTANT_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_CONSTANT_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    }
    return VK_BLEND_FACTOR_ONE;
}
static VkBlendOp bop(int e) { return e >= 1 && e <= 5 ? (VkBlendOp)(e - 1) : VK_BLEND_OP_ADD; }
static int is_src1(int f) { return f >= NVN_BLEND_FUNC_SRC1_COLOR && f <= NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA; }
static int zero_src1(int f) { return f == NVN_BLEND_FUNC_SRC1_COLOR || f == NVN_BLEND_FUNC_SRC1_ALPHA ? NVN_BLEND_FUNC_ZERO : f == NVN_BLEND_FUNC_ONE_MINUS_SRC1_COLOR || f == NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA ? NVN_BLEND_FUNC_ONE : f; }
// An advanced blend mode as fixed-function factors where one exists (nvn_mtl.m adv_blend: the Porter-Duff modes with uncorrelated overlap)
static blend_st adv_blend(blend_st b) {
    if (!b.adv) return b;
    enum { Z = NVN_BLEND_FUNC_ZERO, O = NVN_BLEND_FUNC_ONE, SA = NVN_BLEND_FUNC_SRC_ALPHA, ISA = NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA, DA = NVN_BLEND_FUNC_DST_ALPHA, IDA = NVN_BLEND_FUNC_ONE_MINUS_DST_ALPHA };
    static const uint8_t pd[][4] = {
        [NVN_BLEND_ADVANCED_MODE_ZERO] = {Z, Z, Z, Z},        [NVN_BLEND_ADVANCED_MODE_SRC] = {O, Z, O, Z},           [NVN_BLEND_ADVANCED_MODE_DST] = {Z, O, Z, O},
        [NVN_BLEND_ADVANCED_MODE_SRC_OVER] = {O, ISA, O, ISA}, [NVN_BLEND_ADVANCED_MODE_DST_OVER] = {IDA, O, IDA, O},
        [NVN_BLEND_ADVANCED_MODE_SRC_IN] = {DA, Z, DA, Z},     [NVN_BLEND_ADVANCED_MODE_DST_IN] = {Z, SA, Z, SA},
        [NVN_BLEND_ADVANCED_MODE_SRC_OUT] = {IDA, Z, IDA, Z},  [NVN_BLEND_ADVANCED_MODE_DST_OUT] = {Z, ISA, Z, ISA},
        [NVN_BLEND_ADVANCED_MODE_SRC_ATOP] = {DA, ISA, Z, O},  [NVN_BLEND_ADVANCED_MODE_DST_ATOP] = {IDA, SA, O, Z},
        [NVN_BLEND_ADVANCED_MODE_XOR] = {IDA, ISA, IDA, ISA},  [NVN_BLEND_ADVANCED_MODE_PLUS] = {O, O, O, O},
        [NVN_BLEND_ADVANCED_MODE_PLUS_CLAMPED] = {O, O, O, O}, [NVN_BLEND_ADVANCED_MODE_PLUS_CLAMPED_ALPHA] = {O, O, O, O},
    };
    const uint8_t *f = b.adv < sizeof pd / sizeof *pd && pd[b.adv][0] ? pd[b.adv] : NULL;
    if (!f || b.adv_ovl || (b.adv_npm && f[0] != O && f[0] != Z)) { VRED_ONCE("advanced blend mode %#x has no fixed-function equivalent: the state's blend functions are used", (unsigned)b.adv); return b; }
    b.src_rgb = b.adv_npm && f[0] == O ? SA : f[0]; b.dst_rgb = f[1]; b.src_a = f[2]; b.dst_a = f[3];
    b.eq_rgb = b.eq_a = NVN_BLEND_EQUATION_ADD;
    return b;
}
// NVN primitive → Vulkan topology; *expand: 1 quads, 2 line loop, 3 quad strip (indices made on the CPU), 0 none; -1 = not drawable
static VkPrimitiveTopology topology(int prim, int *expand) {
    *expand = 0;
    switch (prim) {
    case NVN_DRAW_PRIMITIVE_POINTS: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case NVN_DRAW_PRIMITIVE_LINES: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case NVN_DRAW_PRIMITIVE_LINE_LOOP: *expand = 2; return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case NVN_DRAW_PRIMITIVE_LINE_STRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case NVN_DRAW_PRIMITIVE_TRIANGLES: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case NVN_DRAW_PRIMITIVE_QUAD_STRIP: *expand = 3; return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_FAN: case NVN_DRAW_PRIMITIVE_POLYGON: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    case NVN_DRAW_PRIMITIVE_QUADS: *expand = 1; return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case NVN_DRAW_PRIMITIVE_LINES_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_LINE_STRIP_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_TRIANGLES_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_PATCHES: return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
    }
    *expand = -1; return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
}
static VkPrimitiveTopology topo_class(VkPrimitiveTopology t) {   // the pipeline's topology: one of each class, the draw sets its own dynamically
    switch (t) {
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: return t;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP: case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST: return t;
    default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

// ---------- Guest memory as descriptors ----------
static int cpu_read(uint64_t addr, void *out, size_t n) {   // guest bytes as the CPU sees them now, overlaid with any inline updates deferred in the open pass
    if (!addr) return 0;
    int ok = vka_addr(addr, n, NULL, NULL, NULL) ? (memcpy(out, (const void *)(uintptr_t)addr, n), 1) : !plat_mem_read(addr, out, n);
    if (ok && UB.n) ub_apply(addr, out, n);
    return ok;
}
static uint64_t g_rd_n;   // rd_cb calls: a stage walk that read guest memory (handles in uniform buffers) is never reused (walk_all, DM_VK_WALK_CACHE)
// (Peanuts Native 0ffe6b5, upstream BananaNative) A uniform word read when the draw's bindings are resolved (vka_walk: a storage buffer's address or a texture handle the
// shader takes from its uniform buffer) is the word as the GPU will see it at the draw: guest RAM with the copies, fills and inline updates recorded before it that the GPU has
// not done (vka_tex_gw_read), then the open pass's deferred updates. cpu_read overlays only the latter, so an update made before a pass break (the 150-draw part split, a
// target change, or every update with DM_VK_UB_DEFER=0) went to the GPU as a copy and the read took the address the memory held before it. Tears of the Kingdom's Depths
// caves (GitHub issue #316) pull each chunk's vertices from a storage buffer at the address in a 0x30-byte record the game writes with nvnCommandBufferUpdateUniformBuffer
// before each draw: a stale address drew another chunk's vertices (stretched slabs, walls gone for a frame). DM_VK_RD_GW=0 (live): the read before this. Default 1 as
// upstream since the 2026-12-09 merge (it was 0 here until a phone A/B)
static int rd_cb(void *ctx, uint64_t addr, void *out, size_t n) {
    (void)ctx; g_rd_n++;
    if (n && VKA_ENV("DM_VK_RD_GW", 1) && vka_addr(addr, n, NULL, NULL, NULL) && vka_tex_gw_read_placed(addr, n, out)) { if (UB.n) ub_apply(addr, out, n); return 1; }   // (placed memory only: inline updates go nowhere else)
    return cpu_read(addr, out, n);
}
int vka_cpu_read(uint64_t addr, void *out, size_t n) { return cpu_read(addr, out, n); }
// DM_VK_TEX_STATS_TABLE (vka_nanscan.c has the format): the bindless textures a draw reads through a record table of handles in a storage buffer, added to ims / bs / ts
// (m used of cap); returns the new count. Words are read as the CPU sees them now (the records are the CPU's). Every texture is scanned once a frame (the draw's own inputs too)
static const vka_res *res_buf(const vka_res *r, int n, int binding) { for (int i = 0; i < n; i++) if (r[i].what == VKA_R_BUF && r[i].binding == binding) return &r[i]; return NULL; }
// A uniform word of the fragment stage: guest memory (VKA_R_BUF) or a driver segment the host fills (VKA_R_DRV, c0 / c2: the words the shader reads, from vka_drv_fill). The
// table's base is c0's storage buffer table, a driver segment, so a VKA_R_BUF-only read never found it. 1 = read, 0 = binding not there (-1 in *why) or word past its end
static int res_word(const vka_bstate *s, const vka_res *r, int n, int binding, int word, uint32_t *v) {
    for (int i = 0; i < n; i++) {
        if (r[i].binding != binding || word < 0) continue;
        if (r[i].what == VKA_R_BUF) return (!r[i].size || (uint64_t)word * 4 + 4 <= r[i].size) && cpu_read(r[i].addr + (uint64_t)word * 4, v, 4);
        if (r[i].what == VKA_R_DRV) {
            static uint8_t seg[DMSH_DRV_SIZE > DMSH_PUSH_SIZE ? DMSH_DRV_SIZE : DMSH_PUSH_SIZE];
            size_t sz = vka_drv_size(r[i].bank); if ((size_t)word * 4 + 4 > sz) return 0;
            vka_drv_fill(s, 1, r[i].bank, 0, seg); memcpy(v, seg + (size_t)word * 4, 4); return 1;
        }
        return 0;
    }
    return 0;
}
static const char *res_what(const vka_res *r, int n, int binding) {   // for the failure line: what the walk found at that binding
    static const char *nm[] = {"null", "buffer", "c1", "support", "driver segment", "texture", "image", "buffer texture", "gmem map", "gmem log", "shared spill"};
    for (int i = 0; i < n; i++) if (r[i].binding == binding) return r[i].what < sizeof nm / sizeof *nm ? nm[r[i].what] : "other";
    return "absent";
}
static int texstats_table(const vka_bstate *s, uint64_t fs, const vka_res *r, int n, vka_img **ims, int *bs, int *ts, int m, int cap) {
    uint64_t vka_frame(void);
    int k0 = 0;   // the draw's own inputs: each texture once a frame (DM_VK_TEX_STATS_DRAWS > 1 scans several draws that share most of them)
    for (int i = 0; i < m; i++) if (vka_texstats_table_new(ts[i])) { ims[k0] = ims[i]; bs[k0] = bs[i]; ts[k0++] = ts[i]; }
    m = k0;
    char e[160]; if (!vka_env_str("DM_VK_TEX_STATS_TABLE", e, sizeof e) || !*e) return m;
    int sb, bu, bw, au, aw, iu, iw[4], ni = 0, off[4], no = 0; char *q = e, *x;
    sb = (int)strtol(q, &x, 10); if (*x != ',') return m; q = x + 1;
    bu = (int)strtol(q, &x, 10); if (*x != ':') return m; bw = (int)strtol(x + 1, &x, 10); if (*x != ',') return m; q = x + 1;
    au = (int)strtol(q, &x, 10); if (*x != ':') return m; aw = (int)strtol(x + 1, &x, 10); if (*x != ',') return m; q = x + 1;
    iu = (int)strtol(q, &x, 10); if (*x != ':') return m;
    do { iw[ni++] = (int)strtol(x + 1, &x, 10); } while (*x == '/' && ni < 4);
    if (*x != ',') return m;
    do { off[no++] = (int)strtol(x + 1, &x, 10); } while (*x == '/' && no < 4);
    const vka_res *t = res_buf(r, n, sb); uint32_t base = 0, bias = 0;
    int okb = res_word(s, r, n, bu, bw, &base), oka = res_word(s, r, n, au, aw, &bias);
    if (!t || !okb || !oka) {
        if (vka_texstats_room()) VLOG("tex stats table: frame %llu fragment %016llx: not readable: storage binding %d %s (%s), base word %d:%d %s (%s), bias word %d:%d %s (%s)", (unsigned long long)vka_frame(), (unsigned long long)fs,
                                      sb, t ? "ok" : "missing", res_what(r, n, sb), bu, bw, okb ? "ok" : "missing", res_what(r, n, bu), au, aw, oka ? "ok" : "missing", res_what(r, n, au));
        return m;
    }
    for (int k = 0; k < ni; k++) {
        uint32_t v = 0; if (!res_word(s, r, n, iu, iw[k], &v)) continue;
        uint64_t rec = (v & 0xC0000000u) == 0x80000000u ? (uint64_t)(((v & 0xFFFFFu) + bias) << 5) : 0, a = t->addr + (base & 63u) + rec;
        uint32_t w[8] = {0}; int ok = cpu_read(a, w, sizeof w);
        char hb[200] = ""; size_t o = 0;
        for (int j = 0; j < no && o < sizeof hb - 48; j++) {
            uint32_t h = 0; if (ok && off[j] >= 0 && off[j] + 4 <= 32) memcpy(&h, (const uint8_t *)w + off[j], 4);
            int tid = (int)(h & 0xFFFFFu), sid = (int)(h >> 20);
            o += (size_t)snprintf(hb + o, sizeof hb - o, "; +%d: handle %#x (texture ID %d sampler %d)", off[j], h, tid, sid);
            if (!tid || m >= cap || !vka_texstats_table_new(tid)) continue;
            ims[m] = vka_tex_id_img(tid, g_cb); bs[m] = 1000 + 100 * k + off[j]; ts[m++] = tid;
            if (vka_texstats_desc_new(fs, bs[m - 1], tid)) { char why[320]; vka_tex_id_desc(tid, why, sizeof why); vka_img *im = ims[m - 1];
                VLOG("tex stats: fragment %016llx table binding %d texture ID %d sampler %d: %s; image inited %d gpu_owned %d track %d", (unsigned long long)fs, bs[m - 1], tid, sid, why, im ? im->inited : -1, im ? im->gpu_owned : -1, im ? im->track : -1); }
        }
        if (vka_texstats_room())
            VLOG("tex stats table: frame %llu fragment %016llx index %d:%d = %#x (%s), bias %#x, base %#x: record %#llx at %#llx%s: %08x %08x %08x %08x %08x %08x %08x %08x%s", (unsigned long long)vka_frame(), (unsigned long long)fs,
                 iu, iw[k], v, (v & 0xC0000000u) == 0x80000000u ? "a record" : "none: record 0", bias, base, (unsigned long long)rec, (unsigned long long)a, ok ? "" : " (not readable)", w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], hb);
    }
    return m;
}
int vka_mesh_on(void) { return V.mesh && !V.memu; }
// An address in a pool no command has placed yet (lazy placement): placed now, then looked up again, as ubo_desc and ssbo_desc do. The game's own NVN commands place an
// index buffer's or a vertex stream's pool when they name it (hle_nvn.c); the frame replay records those draws without them, and skipped 3,989 of Orbitals' 5,436 draws
// for their index buffers
static int addr_need(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o, const char *why) {
    if (vka_gpu_addr(a, n, b, o)) return 1;   // (an address in a sparse pool binds its physical pages)
    if (!a) return 0;
    mtl_pool_need((const void *)(uintptr_t)a, n ? n : 1, why);
    return vka_gpu_addr(a, n, b, o);
}
// A uniform buffer: bound in place when Vulkan's offset alignment allows (and no inline update is deferred over it in the open pass), else a scratch copy
typedef struct { uint64_t lo, hi, gen; VkBuffer buf; } seg_mru;
static inline uint64_t addr_run_mru2(seg_mru mru[32][2], uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off) {
    uint64_t vka_mem_gen(void);
    uint64_t gen = vka_mem_gen();
    seg_mru *set = mru[((uint32_t)((addr >> 14) * 0x9E3779B1u)) & 31u];
    for (int k = 0; k < 2; k++) {
        seg_mru *m = &set[k];
        if (gen == m->gen && m->hi > m->lo && addr >= m->lo && addr < m->hi) {
            *buf = m->buf; *off = addr - m->lo;
            uint64_t n = m->hi - addr;
            if (k) { seg_mru t = set[1]; set[1] = set[0]; set[0] = t; }
            return n > len ? len : n;
        }
    }
    uint64_t full = vka_addr_run(addr, UINT64_MAX, buf, off);
    if (full && vka_mem_gen() == gen) { set[1] = set[0]; set[0] = (seg_mru){addr - *off, addr + full, gen, *buf}; }
    return full > len ? len : full;
}

// DM_NVN_WB_COPY=1 (live, default 0): uniform buffers, read-only storage buffers, vertex streams and index buffers in a hot block (one where DM_NVN_WB=1 held a game write
// for the GPU: DKB rewrites them while the frame before still reads them in place under DM_NVN_SYNC_EARLY) bind a scratch copy as UB_SNAP / SB_SNAP / VB_SNAP do, the
// rest in place. Run DM_NVN_WB=1 (with DM_NVN_WB_PROBE=1) a few seconds first to learn the blocks; a range with an opaque GPU write pending stays in place (vka_tex_gw_read)
static int wb_ring(uint64_t addr, uint64_t len) { return len && VKA_ENV("DM_NVN_WB_RING", 0) > 0 && nvn_dirty_wb_ring_hot((const void *)(uintptr_t)addr, (size_t)len); }   // DM_NVN_WB_RING (nvn_queue.inc)
static int wb_copy(uint64_t addr, uint64_t len) { return len && (VKA_ENV("DM_NVN_WB_COPY", 0) || nvn_dirty_wb_auto(-1)) && (nvn_dirty_wb_hot((const void *)(uintptr_t)addr, (size_t)len) || wb_ring(addr, len)); }   // (DM_NVN_WB_AUTO past its learning too)
// Indirect arguments (draw records, the count of an indirect-count draw, dispatch groups) the GPU reads in place: noted with the barrier (DM_NVN_WB) and, in a hot block
// under DM_NVN_WB_COPY, bound as a scratch copy. DKB's effects (lasers, the "!", sky swirls) went missing for a frame with the rest fixed: their arguments were rewritten
// for the next frame while the frame before still read them (2026-11-23). A range with an opaque GPU write pending stays in place (vka_tex_gw_read)
static int oot_shadow_ind(uint64_t addr, uint64_t n, VkBuffer *b, VkDeviceSize *o);
static void ind_snap(uint64_t addr, uint64_t n, VkBuffer *b, VkDeviceSize *o) {
    if (n && oot_shadow_ind(addr, n, b, o)) return;   // DM_OOT_OVERLAP_IND
    if (!n || !nvn_dirty_wb_active()) return;
    uint64_t vka_sub_n(void); vka_span s;
    if (wb_copy(addr, n) && vka_scratch(n, 16, &s) && vka_tex_gw_read(addr, n, s.ptr)) { *b = s.buf; *o = s.off; g_ind_snaps++; return; }
    nvn_dirty_wb_read_k((const void *)(uintptr_t)addr, (size_t)n, vka_sub_n(), WBK_INDIRECT);
}
static int ubo_desc(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *bi, int *in_place) {
    *in_place = 0;
    if (!size || size > V.ub_range) size = size ? V.ub_range : 65536 < V.ub_range ? 65536 : V.ub_range;
    VkBuffer b; VkDeviceSize o;
    static seg_mru mru[32][2];
    uint64_t run = addr_run_mru2(mru, addr, size, &b, &o);
    // A pool no command has placed yet (lazy placement): placed now, so the shader reads the memory the GPU writes (a copy of the CPU's bytes is stale once GPU work
    // writes it), as ssbo_desc does for a storage buffer
    if (!run && addr) { mtl_pool_need((const void *)(uintptr_t)addr, size, "a uniform buffer"); run = vka_addr_run(addr, size, &b, &o); }
    // DM_VK_UB_SNAP=1 (live, default 1 for TotK, else 0): the buffer binds a scratch copy of its bytes as the GPU will read them here (vka_tex_gw_read), so the game may rewrite it while
    // the GPU still runs the frame (DM_NVN_SYNC_EARLY lets it work one frame ahead: TotK's ground and shadows flickered, 2026-11-19). A range with an opaque GPU write
    // pending binds in place. =2: no reuse (a copy per binding, the first build); =3: invalidate all cached copies on any GPU write (f7462e1b)
    int ov = VKA_ENV("DM_OOT_OVERLAP", 0);
    int snap = run ? VKA_ENV("DM_VK_UB_SNAP", ov || DM_GAME_PROGRAM_ID == UINT64_C(0x0100F2C0115B6000)) : 0, wc = 0;
    if (!snap && run && wb_copy(addr, run < size ? run : size)) snap = wc = 1;   // DM_NVN_WB_COPY
    if (snap) {
        uint64_t vka_tex_gw_seq(void), vka_sub_n(void), now_ns(void);
        // a copy is reused for the same range within a submission while no recorded GPU write overlaps it (TotK: ~5,900 copies a frame without reuse, ~2,035 with global invalidation).
        // DM_VK_SNAP_XSUB=1 (live, default 0; off: DKB 2026-11-24 under WB_AUTO, its checks cost 17-24 ms a frame against 4.5 ms for every copy without it, and after ~3 min DK, plants
        // and ropes flickered black again, gone at 0): later submissions reuse it too, while no GPU write overlaps
        // it, the range's bytes in guest memory still hash as the copy (a game write since makes a new one) and its scratch block can be held (vka_scratch_hold). DKB under WB_COPY
        // took ~3,600 copies a frame, the same ranges again in each of its ~14 submissions (2026-11-23). Only within 32 submissions of the copy (s0): a held block stays out of use
        // that long (copies of data unchanged for many frames would keep their blocks for good). Two-way: slots h and h + 1, the older submission's replaced
        static struct { uint64_t addr, sz, seq, sub, s0, h; vka_span s; } cache[4096];
        uint64_t sz = run < size ? run : size, seq = vka_tex_gw_seq(), sub = vka_sub_n(); vka_span s;
        int xs = VKA_ENV("DM_VK_SNAP_XSUB", 0);
        unsigned h = ((unsigned)(((addr >> 4) ^ sz) * 0x9E3779B1u) >> 20) & ~1u, k = h;
        for (unsigned j = h; j <= (h | 1); j++) { if (cache[j].addr == addr && cache[j].sz == sz) { k = j; break; } if (cache[j].sub < cache[k].sub) k = j; }
        if (cache[k].addr == addr && cache[k].sz == sz && snap != 2) {
            int ok = cache[k].seq == seq || (snap != 3 && vka_tex_gw_clean_since(addr, sz, cache[k].seq));
            int x = ok && cache[k].sub != sub;
            if (x) ok = xs && cache[k].h && sub - cache[k].s0 < 32 && vka_addr(addr, sz, NULL, NULL, NULL) && snap_hash((const uint8_t *)(uintptr_t)addr, sz) == cache[k].h && vka_scratch_hold(&cache[k].s);
            if (ok) {
                cache[k].seq = seq; cache[k].sub = sub; g_ub_snap_hits++; g_ub_snap_xhits += (uint64_t)x;
                *bi = (VkDescriptorBufferInfo){cache[k].s.buf, cache[k].s.off, sz}; return 1;
            }
            cache[k].addr = 0;
        }
        uint64_t t0 = now_ns();
        if (vka_scratch(sz, V.ub_align, &s) && vka_tex_gw_read_placed(addr, sz, s.ptr)) {
            g_ub_snaps++; g_ub_snap_bytes += sz;
            cache[k].addr = addr; cache[k].sz = sz; cache[k].seq = seq; cache[k].sub = cache[k].s0 = sub; cache[k].s = s;
            cache[k].h = xs && vka_addr(addr, sz, NULL, NULL, NULL) ? snap_hash(s.ptr, sz) : 0;   // (of the copy: the game may write the guest bytes meanwhile)
            g_ub_snap_ns += now_ns() - t0;
            *bi = (VkDescriptorBufferInfo){s.buf, s.off, sz}; return 1; }
    }
    if (UB.n && ub_overlaps(addr, run ? run : size)) {
        uint64_t sz = run && run < size ? run : size;
        if (UB.m_valid && UB.m_seq == UB.seq && UB.m_addr == addr && UB.m_size == sz) { *bi = (VkDescriptorBufferInfo){UB.m_span.buf, UB.m_span.off, sz}; return 1; }
        vka_span s; if (!vka_scratch(sz, V.ub_align, &s)) return 0;
        if (!vka_tex_gw_read(addr, sz, s.ptr) && !cpu_read(addr, s.ptr, (size_t)sz)) memset(s.ptr, 0, (size_t)sz);
        UB.m_valid = 1; UB.m_seq = UB.seq; UB.m_addr = addr; UB.m_size = sz; UB.m_span = s;
        *bi = (VkDescriptorBufferInfo){s.buf, s.off, sz}; return 1;
    }
    if (run && !(o % V.ub_align) && !(addr % V.ub_align)) { *bi = (VkDescriptorBufferInfo){b, o, run}; *in_place = 1; return 1; }
    vka_span s; if (!vka_scratch(size, V.ub_align, &s)) return 0;
    if (!cpu_read(addr, s.ptr, size)) { memset(s.ptr, 0, size); VRED_ONCE("uniform buffer at %#llx is not readable: it reads zeros", (unsigned long long)addr); }
    else if (run) VRED_ONCE("uniform buffer at %#llx is not %llu-byte aligned: bound as a copy of the CPU's bytes", (unsigned long long)addr, (unsigned long long)V.ub_align);
    else VRED_ONCE("uniform buffer at %#llx is not in placed guest RAM: bound as a copy of the CPU's bytes", (unsigned long long)addr);
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, size}; return 1;
}
// Echoes of Wisdom's tonemap (fragment cff57133b9f0eaa6) scales the HDR scene by c5[0].x (binding 260, word 0) before its filmic curve. Its rooms reach the tonemap
// 6-10x too dark on the Pixel 10 Pro XL (the cause is still open, ECHOES-LOGS-2026-11-10.md), so that word is multiplied by DM_VK_EOW_EXPOSURE (live, default 6;
// 1 = off) in a copy of the buffer. shortcut: a brightness stand-in for Echoes only, drop it once the lighting is found
static void eow_exposure(uint64_t addr, VkDescriptorBufferInfo *bi) {
    float g = (float)VKA_ENVF("DM_VK_EOW_EXPOSURE", 6.0); vka_span s; float v;
    if (g == 1.0f || bi->range < 4 || !vka_scratch(bi->range, V.ub_align, &s) || !cpu_read(addr, s.ptr, bi->range)) return;
    memcpy(&v, s.ptr, 4); v *= g; memcpy(s.ptr, &v, 4);
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, bi->range};
}
// DM_VK_SB_PEEK=<hex key>[,…] (diagnostic): the storage buffers those shaders may write, as the CPU sees them when the draw or dispatch is recorded and again once its
// submission has completed (vka_draw_peek_commit), to follow sums a shader leaves for the CPU (agl's scene analysis). The first DM_VK_SB_PEEK_LINES (default 200) lines from frame DM_VK_SB_PEEK_FROM (default 0) are logged
typedef struct sb_peek { struct sb_peek *next; uint64_t key, addr, size, frame, fence; int st, binding, flags, n; uint32_t w[64]; } sb_peek;
static sb_peek *g_peek;   // this submission's, handed to the completion at its commit
static _Atomic int g_peek_lines;
static int peek_room(void) {   // counts a line only while below the limit, so a larger DM_VK_SB_PEEK_LINES set later gives room again
    int lim = VKA_ENV("DM_VK_SB_PEEK_LINES", 200), n = atomic_load(&g_peek_lines);
    while (n < lim) if (atomic_compare_exchange_weak(&g_peek_lines, &n, n + 1)) return 1;
    return 0;
}
// DM_VK_SB_PEEK_AT / DM_VK_UB_PEEK_AT=<word>[,<word>…] (live): the first word of each window logged, one line per window (at most 8; default 0)
static int peek_ats(const char *key, int *at) {
    char b[128]; int n = 0;
    if (vka_env_str(key, b, sizeof b)) for (const char *q = b; *q && n < 8;) { char *e; long v = strtol(q, &e, 10); if (e == q) break; at[n++] = v < 0 ? 0 : (int)v; q = *e == ',' ? e + 1 : e; }
    if (!n) at[n++] = 0;
    return n;
}
static void peek_line1(const sb_peek *p, const char *when, uint64_t fence, int at) {
    int nz = 0; for (int i = 0; i < p->n; i++) nz += p->w[i] != 0;
    if (at < 0 || at + 8 > p->n) at = 0;   // the first of the 8 words shown
    const uint32_t *w = p->w + at;
    float f[8] = {0}; memcpy(f, w, sizeof f);
    VLOG("sb peek %s: frame %llu shader %016llx stage %d binding %d flags %#x addr %#llx size %#llx fence %llu: %d of %d words non-zero; words %d-%d %08x %08x %08x %08x %08x %08x %08x %08x (%g %g %g %g %g %g %g %g)", when,
         (unsigned long long)p->frame, (unsigned long long)p->key, p->st, p->binding, p->flags, (unsigned long long)p->addr, (unsigned long long)p->size, (unsigned long long)fence, nz, p->n, at, at + 7,
         w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]);
}
static void peek_line(const sb_peek *p, const char *when, uint64_t fence) {   // one line per DM_VK_SB_PEEK_AT window (the caller counted the first)
    int at[8], n = peek_ats("DM_VK_SB_PEEK_AT", at);
    for (int i = 0; i < n; i++) if (i == 0 || peek_room()) peek_line1(p, when, fence, at[i]); else break;
}
static void peek_done(void *arg) {
    for (sb_peek *p = arg, *nx; p; p = nx) {
        nx = p->next;
        if (cpu_read(p->addr, p->w, (size_t)p->n * 4) && peek_room()) peek_line(p, "done", p->fence);
        free(p);
    }
}
void vka_draw_peek_commit(uint64_t fence) { pano_commit(fence); sb_peek *p = g_peek; g_peek = NULL; for (sb_peek *q = p; q; q = q->next) q->fence = fence; if (p) vka_after(fence, peek_done, p); }
// DM_VK_RANGE_WATCH=<hex addr>[+<hex bytes>] (diagnostic, default 16 bytes, at most 64): who writes those guest bytes, whatever the path (a storage binding, a store through a
// loaded address, a copy, a fill, inline data). In DM_VK_RANGE_WATCH_FRAMES (default 3) frames from DM_VK_RANGE_WATCH_FROM, the GPU copies the range into a slot of its own
// before the submission's first dispatch or transfer (vka_rw_pre) and after each one (vka_rw_point); once the submission is done, every step that changed the bytes is logged with its
// shader key or transfer (`range watch`), then the bytes the CPU reads. Draws are not separated: what a draw writes shows at the next step or the submission's end ('e')
enum { RW_SLOTS = 192, RW_SUBS = 8 };
typedef struct { vka_span s; uint64_t frame, fence; int n, len, busy; uint8_t rec[64]; struct { uint64_t key, a, b; char kind; } ev[RW_SLOTS]; } rw_sub;
static rw_sub g_rws[RW_SUBS], *g_rwc; static _Atomic int g_rw_lines;
static int rw_range(uint64_t *addr, int *len) {
    static uint64_t a; static int n = -1;
    if (n < 0) { const char *q = getenv("DM_VK_RANGE_WATCH"); char *e = NULL; a = q ? strtoull(q, &e, 16) : 0; n = 0;
        if (a) { n = e && *e == '+' ? (int)strtol(e + 1, NULL, 16) : 16; if (n <= 0) n = 16; if (n > 64) n = 64; n = (n + 3) & ~3; } }
    *addr = a; *len = n; return n > 0;
}
static void rw_copy(VkCommandBuffer cb, rw_sub *w, uint64_t addr) {
    VkBuffer b; VkDeviceSize o; if (!vka_addr(addr, (uint64_t)w->len, &b, &o, NULL)) return;
    VkBufferCopy c = {o, w->s.off + (VkDeviceSize)w->n * 64, (VkDeviceSize)w->len}; vk.vkCmdCopyBuffer(cb, b, w->s.buf, 1, &c); vka_barrier(cb);
}
static int rw_on(VkCommandBuffer cb, uint64_t *addr, int *len) {
    uint64_t vka_frame(void);
    if (!cb || !rw_range(addr, len)) return 0;
    uint64_t f = vka_frame(), from = (uint64_t)VKA_ENV("DM_VK_RANGE_WATCH_FROM", 0);
    return f >= from && f < from + (uint64_t)VKA_ENV("DM_VK_RANGE_WATCH_FRAMES", 3);
}
// Before a dispatch or transfer: the submission's first one takes a slot set and copies the bytes before it (slot 0)
void vka_rw_pre(VkCommandBuffer cb) {
    uint64_t addr, vka_frame(void); int len; if (g_rwc || !rw_on(cb, &addr, &len)) return;
    for (int i = 0; i < RW_SUBS && !g_rwc; i++) if (!__atomic_load_n(&g_rws[i].busy, __ATOMIC_ACQUIRE)) g_rwc = &g_rws[i];
    if (!g_rwc) return;   // all in flight: this submission is not followed
    if (!g_rwc->s.ptr && !vka_static((VkDeviceSize)RW_SLOTS * 64, 64, &g_rwc->s)) { g_rwc = NULL; return; }
    g_rwc->busy = 1; g_rwc->n = 0; g_rwc->len = len; g_rwc->frame = vka_frame(); cpu_read(addr, g_rwc->rec, (size_t)len);
    g_rwc->ev[0].kind = 's'; vka_barrier(cb); rw_copy(cb, g_rwc, addr); g_rwc->n = 1;
}
// After a dispatch (kind 'd', key: its shader) or a transfer ('c' copy a -> b, 'f' fill of b, 'u' inline data into b, 't' a texture's bytes written into b) that the replay recorded into cb
void vka_rw_point(VkCommandBuffer cb, char kind, uint64_t key, uint64_t a, uint64_t b) {
    uint64_t addr; int len; if (!g_rwc || !rw_on(cb, &addr, &len) || g_rwc->n >= RW_SLOTS) return;
    g_rwc->ev[g_rwc->n].kind = kind; g_rwc->ev[g_rwc->n].key = key; g_rwc->ev[g_rwc->n].a = a; g_rwc->ev[g_rwc->n].b = b;
    vka_barrier(cb); rw_copy(cb, g_rwc, addr); g_rwc->n++;
}
static void rw_hex(const uint8_t *p, int n, char *o, size_t cap) {
    if (!cap) return;
    size_t pos = 0;
    o[0] = '\0';
    for (int i = 0; i + 4 <= n && pos + 1 < cap; i += 4) {
        uint32_t v;
        memcpy(&v, p + i, 4);
        int wrote = snprintf(o + pos, cap - pos, "%s%08x", i ? " " : "", v);
        if (wrote < 0 || (size_t)wrote >= cap - pos) { o[cap - 1] = '\0'; break; }
        pos += (size_t)wrote;
    }
}
static void rw_done(void *arg) {   // a submission whose bytes no step changed, which the CPU reads as the GPU left them and as it read them when recorded, is not logged
    rw_sub *w = arg; uint64_t addr; int len; rw_range(&addr, &len);
    char h[64 * 9 + 8], h2[64 * 9 + 8], fl[160]; uint8_t now[64];
    int any = 0; for (int i = 1; i < w->n && !any; i++) any = memcmp(w->s.ptr + (size_t)i * 64, w->s.ptr + (size_t)(i - 1) * 64, (size_t)w->len) != 0;
    int rd = cpu_read(addr, now, (size_t)w->len), last = w->n - 1;
    if (!any && rd && !memcmp(now, w->s.ptr + (size_t)last * 64, (size_t)w->len) && !memcmp(now, w->rec, (size_t)w->len)) { __atomic_store_n(&w->busy, 0, __ATOMIC_RELEASE); return; }
    if (atomic_fetch_add(&g_rw_lines, 1) < VKA_ENV("DM_VK_RANGE_WATCH_LINES", 400)) { rw_hex(w->rec, w->len, h, sizeof h); rw_hex(w->s.ptr, w->len, h2, sizeof h2);
        VLOG("range watch: frame %llu fence %llu: %d steps; at recording the CPU read %s, the GPU before the first step %s", (unsigned long long)w->frame, (unsigned long long)w->fence, w->n - 1, h, h2); }
    for (int i = 1; i < w->n; i++) {
        const uint8_t *p = w->s.ptr + (size_t)i * 64, *q = p - 64;
        if (!memcmp(p, q, (size_t)w->len) || atomic_fetch_add(&g_rw_lines, 1) >= VKA_ENV("DM_VK_RANGE_WATCH_LINES", 400)) continue;
        rw_hex(p, w->len, h, sizeof h); fl[0] = 0; for (int j = 0; j < w->len / 4 && j < 8; j++) { float x; memcpy(&x, p + 4 * j, 4); snprintf(fl + strlen(fl), sizeof fl - strlen(fl), "%s%g", j ? " " : "", x); }
        if (w->ev[i].kind == 'd') VLOG("range watch: frame %llu step %d dispatch of %016llx wrote %s (%s)", (unsigned long long)w->frame, i, (unsigned long long)w->ev[i].key, h, fl);
        else if (w->ev[i].kind == 'e') VLOG("range watch: frame %llu step %d the submission's end (draws since the last step) wrote %s (%s)", (unsigned long long)w->frame, i, h, fl);
        else VLOG("range watch: frame %llu step %d %s %#llx -> %#llx wrote %s (%s)", (unsigned long long)w->frame, i, w->ev[i].kind == 'c' ? "copy" : w->ev[i].kind == 'f' ? "fill" : w->ev[i].kind == 'u' ? "inline data" : "texture to buffer",
                  (unsigned long long)w->ev[i].a, (unsigned long long)w->ev[i].b, h, fl);
    }
    if (rd && atomic_fetch_add(&g_rw_lines, 1) < VKA_ENV("DM_VK_RANGE_WATCH_LINES", 400)) { rw_hex(now, w->len, h, sizeof h);
        VLOG("range watch: frame %llu fence %llu done: the CPU reads %s", (unsigned long long)w->frame, (unsigned long long)w->fence, h); }
    __atomic_store_n(&w->busy, 0, __ATOMIC_RELEASE);
}
void vka_rw_commit(uint64_t fence) { rw_sub *w = g_rwc; g_rwc = NULL; if (w) { w->fence = fence; vka_after(fence, rw_done, w); } }
// DM_VK_SB_WATCH=1 with DM_VK_SB_PEEK (diagnostic): the storage buffers the peeked shaders may write are watched, and every other shader's uniform or storage buffer binding
// over one of them is logged once (shader, stage, binding, uniform or storage, its range and whether a uniform buffer is bound in place or as a copy of the CPU's bytes), to
// find who consumes what the peeked shaders leave (agl's scene analysis). Reads through raw global memory or loaded addresses are not seen
static struct { uint64_t key, lo, hi; } g_sbw[64]; static _Atomic int g_nsbw;
static void sb_watch_add(uint64_t key, const vka_res *r) {
    if (!VKA_ENV("DM_VK_SB_WATCH", 0) || !(r->flags & DMSH_VK_BF_RW)) return;
    uint64_t lo = r->addr, hi = r->addr + (r->size ? r->size : 256);
    int n = atomic_load(&g_nsbw); for (int i = 0; i < n; i++) if (g_sbw[i].lo == lo && g_sbw[i].hi == hi) return;
    if (n >= 64) return;
    g_sbw[n].key = key; g_sbw[n].lo = lo; g_sbw[n].hi = hi; atomic_store(&g_nsbw, n + 1);   // (the recording thread only)
    VLOG("sb watch: shader %016llx binding %u writes %#llx-%#llx: watched", (unsigned long long)key, r->binding, (unsigned long long)lo, (unsigned long long)hi);
}
static int tex_peek_new(uint64_t h);
static void sb_watch_use(uint64_t key, int st, const vka_res *r, int storage, const VkDescriptorBufferInfo *bi) {
    int n = atomic_load(&g_nsbw); if (!n) return;
    uint64_t lo = r->addr, hi = r->addr + (r->size ? r->size : 65536);
    for (int i = 0; i < n; i++) {
        if (g_sbw[i].key == key || lo >= g_sbw[i].hi || hi <= g_sbw[i].lo) continue;
        if (!tex_peek_new(~((key * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)r->binding << 48) ^ ((uint64_t)i << 32) ^ ((uint64_t)st << 40) ^ (uint64_t)storage))) continue;
        VkBuffer b; VkDeviceSize o; int inplace = 0;
        if (!storage && bi) inplace = vka_addr_run(r->addr, 1, &b, &o) && bi->buffer == b;
        uint64_t vka_frame(void);
        VLOG("sb watch: frame %llu shader %016llx stage %d binding %u %s %#llx size %#llx flags %#x reads what %016llx writes at %#llx-%#llx", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding,
             storage ? "storage" : inplace ? "uniform (in place)" : "uniform (a copy of the CPU's bytes)", (unsigned long long)r->addr, (unsigned long long)r->size, r->flags,
             (unsigned long long)g_sbw[i].key, (unsigned long long)g_sbw[i].lo, (unsigned long long)g_sbw[i].hi);
    }
}
// DM_VK_GMEM_REACH=<MiB> (diagnostic, with DM_VK_SB_PEEK): each 64-bit word of a peeked buffer's first 32 words that lies in a placed segment is taken as a pointer the
// shader loads (raw global memory, the GMEM_MAP table's search), and that pointer and the given MiB after it (a 64 KiB step) are classified as the table finds them: in no
// segment, by the hint of its 2 MiB chunk, by a search of the whole table, or also by a 6-step search (entries 0..63 only: libraries built before e5c087f6, whose
// simplify_helpers cut the search, docs/reference/shaders.md "Global memory at an address loaded from memory"). Logged as `gmem reach`
static void gmem_reach(uint64_t key, const sb_peek *p) {
    static int span = -1; if (span < 0) span = VKA_ENV("DM_VK_GMEM_REACH", 0);
    if (span <= 0) return;
    static uint64_t lo[DMSH_GMEM_MAP_ENTRIES], hi[DMSH_GMEM_MAP_ENTRIES], bda[DMSH_GMEM_MAP_ENTRIES];
    static uint32_t slot[DMSH_GMEM_MAP_ENTRIES];   // the hint each slot holds as gmem_map writes it: chunk << 13 | entry
    int k = vka_mem_chunks(lo, hi, bda, DMSH_GMEM_MAP_ENTRIES - 1);
    if (k <= 0 || k >= DMSH_GMEM_MAP_ENTRIES) return;
    memset(slot, 0, sizeof slot);
    for (int i = 0; i < k; i++) {
        uint64_t sz = 1ull << DMSH_GMEM_HINT_SHIFT, first = (lo[i] + sz - 1) >> DMSH_GMEM_HINT_SHIFT, last = hi[i] >> DMSH_GMEM_HINT_SHIFT;
        for (uint64_t c = first; c < last && c < (1ull << (32 - 13)); c++) slot[c % DMSH_GMEM_MAP_ENTRIES] = (uint32_t)(c << 13 | (unsigned)(i + 1));
    }
    #define SEG(a, out) do { int l_ = 0, h_ = k - 1; out = -1; while (l_ <= h_) { int m_ = (l_ + h_) / 2; if ((a) < lo[m_]) h_ = m_ - 1; else if ((a) >= hi[m_]) l_ = m_ + 1; else { out = m_; break; } } } while (0)
    for (int w = 0; w + 1 < p->n && w < 32; w += 2) {
        uint64_t ptr = (uint64_t)p->w[w] | (uint64_t)p->w[w + 1] << 32; int s0; SEG(ptr, s0);
        if (s0 < 0) continue;
        int none = 0, hint = 0, srch6 = 0, lost = 0, n = 0, maxe = 0;
        for (uint64_t a = ptr; a < ptr + ((uint64_t)span << 20); a += 1u << 16, n++) {
            int s; SEG(a, s);
            if (s < 0) { none++; continue; }
            uint64_t c = a >> DMSH_GMEM_HINT_SHIFT; uint32_t h = slot[c % DMSH_GMEM_MAP_ENTRIES];
            int e = s + 1; if (e > maxe) maxe = e;
            if ((h & 8191) == (uint32_t)e && (h >> 13) == (uint32_t)c && (a >> 32) < 256) hint++;
            else if (e <= 63) srch6++;
            else lost++;
        }
        VLOG("gmem reach: frame %llu shader %016llx binding %d word %d pointer %#llx: table entry %d of %d (segment %#llx-%#llx); its %d MiB in 64 KiB steps: %d in no segment, %d by the hint, %d by a 6-step search, %d only by the whole-table search (entries up to %d)",
             (unsigned long long)p->frame, (unsigned long long)key, p->binding, w, (unsigned long long)ptr, s0 + 1, k, (unsigned long long)lo[s0], (unsigned long long)hi[s0], span, none, hint, srch6, lost, maxe);
    }
    #undef SEG
}
static void sb_peek_note(uint64_t key, int st, const vka_res *r) {
    static uint64_t keys[64]; static int nk = -1;
    if (nk < 0) { nk = 0; for (const char *q = getenv("DM_VK_SB_PEEK"); q && *q && nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[nk++] = k; q = *e == ',' ? e + 1 : e; } }
    int hit = 0; for (int i = 0; i < nk && !hit; i++) hit = keys[i] == key;
    if (hit) sb_watch_add(key, r);
    if (!hit || atomic_load(&g_peek_lines) >= VKA_ENV("DM_VK_SB_PEEK_LINES", 200)) return;
    uint64_t vka_frame(void);
    if (vka_frame() < (uint64_t)VKA_ENV("DM_VK_SB_PEEK_FROM", 0)) return;   // not yet: the lines are kept for the frames asked for
    sb_peek *p = calloc(1, sizeof *p); if (!p) return;
    p->key = key; p->addr = r->addr; p->size = r->size; p->frame = vka_frame(); p->st = st; p->binding = (int)r->binding; p->flags = (int)r->flags;
    p->n = r->size && r->size < 256 ? (int)(r->size / 4) : 64;
    if (!cpu_read(p->addr, p->w, (size_t)p->n * 4)) { free(p); return; }
    if (peek_room()) { peek_line(p, "recorded", 0); gmem_reach(key, p); }
    p->next = g_peek; g_peek = p;
}
// DM_VK_UB_PEEK=<hex key>[,…] (diagnostic): the uniform buffers (constant buffers) those shaders' draws and dispatches bind from guest memory, as the CPU sees them when
// recorded: 16 words from word DM_VK_UB_PEEK_AT (default 0) as hex and float, to check a pass's parameters (a tone map's curve, a colour matrix). Shares DM_VK_SB_PEEK_FROM / _LINES
static void ub_peek_note(uint64_t key, int st, const vka_res *r) {
    static uint64_t keys[64]; static int nk = -1;
    if (nk < 0) { nk = 0; for (const char *q = getenv("DM_VK_UB_PEEK"); q && *q && nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[nk++] = k; q = *e == ',' ? e + 1 : e; } }
    int hit = 0; for (int i = 0; i < nk && !hit; i++) hit = keys[i] == key;
    uint64_t vka_frame(void);
    if (!hit || vka_frame() < (uint64_t)VKA_ENV("DM_VK_SB_PEEK_FROM", 0) || !peek_room()) return;
    int ats[8], na = peek_ats("DM_VK_UB_PEEK_AT", ats);   // one line per window, each counted
    for (int i = 0; i < na; i++) {
        if (i && !peek_room()) return;
        int at = ats[i];
        uint32_t w[16]; float f[16];
        if (!cpu_read(r->addr + (uint64_t)at * 4, w, sizeof w)) { VLOG("ub peek: frame %llu shader %016llx stage %d binding %u addr %#llx: not readable", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding, (unsigned long long)r->addr); return; }
        memcpy(f, w, sizeof f);
        VLOG("ub peek: frame %llu shader %016llx stage %d binding %u addr %#llx size %#llx words %d-%d %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x"
             " (%g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g)", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding, (unsigned long long)r->addr, (unsigned long long)r->size, at, at + 15,
             w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15],
             f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11], f[12], f[13], f[14], f[15]);
    }
}
// DM_VK_TEX_PEEK=<hex key>[,…] or `all` (diagnostic): each texture and image binding of those shaders' draws and dispatches (texture ID, what it stands for, its storage and its
// image, the view made or none), and the render targets of every pass that opens (rt_peek), to follow which textures share an image (a cube probe's faces and the lighting
// that samples it). The first DM_VK_TEX_PEEK_LINES (default 400) lines from frame DM_VK_TEX_PEEK_FROM (default 0)
static _Atomic int g_tpeek_lines;
static int tex_peek_on(uint64_t key) {
    static uint64_t keys[64]; static int nk = -1, all;
    if (nk < 0) { int n = 0; const char *q = getenv("DM_VK_TEX_PEEK");
        if (q && !strcmp(q, "all")) all = 1;
        else for (; q && *q && n < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[n++] = k; q = *e == ',' ? e + 1 : e; }
        nk = n; }
    if (!all && !nk) return 0;
    int hit = all || !key; for (int i = 0; i < nk && !hit; i++) hit = keys[i] == key;
    uint64_t vka_frame(void);
    return hit && vka_frame() >= (uint64_t)VKA_ENV("DM_VK_TEX_PEEK_FROM", 0) && atomic_load(&g_tpeek_lines) < VKA_ENV("DM_VK_TEX_PEEK_LINES", 400);
}
static int tex_peek_room(void) { return atomic_fetch_add(&g_tpeek_lines, 1) < VKA_ENV("DM_VK_TEX_PEEK_LINES", 400); }
static int tex_peek_new(uint64_t h) {   // a line not logged yet (each binding, texture ID and outcome, each target and range: once a run)
    static _Atomic uint64_t seen[8192]; h |= 1;
    for (uint32_t i = (uint32_t)(h ^ h >> 29) & 8191, n = 0; n < 8192; i = (i + 1) & 8191, n++) {
        uint64_t o = 0; if (atomic_compare_exchange_strong(&seen[i], &o, h)) return 1;
        if (o == h) return 0;
    }
    return 0;
}
static void tex_peek(uint64_t key, int st, const vka_res *r, VkImageView v, int storage) {
    if (!tex_peek_on(key) || !tex_peek_new((key * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)r->binding << 48) ^ ((uint64_t)(uint32_t)r->tid << 8) ^ (uint64_t)(v != 0) ^ ((uint64_t)st << 40)) || !tex_peek_room()) return;
    char why[400]; vka_tex_id_peek(r->tid, why, sizeof why);
    uint64_t vka_frame(void);
    VLOG("tex peek: frame %llu shader %016llx stage %d binding %u shape %#x%s texture ID %d sampler ID %d view %s: %s", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding, r->dim,
         storage ? " (storage)" : "", r->tid, r->sid, v ? "made" : "none", why);
}
static void rt_peek(const char *what, int i, const tex_t *t, const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl) {
    if (!tex_peek_on(0) || !tex_peek_new((t->serial * 0xC2B2AE3D27D4EB4Full) ^ ((uint64_t)lv << 56) ^ ((uint64_t)l0 << 40) ^ ((uint64_t)nl << 24) ^ (uint64_t)(uint8_t)what[0]) || !tex_peek_room()) return;
    uint64_t vka_frame(void);
    VLOG("rt peek: frame %llu %s %d: serial %llu target %d format %#x %ux%ux%u levels %u mem %p; drawn level %u layers %u+%u; image serial %llu mem %p %ux%u layers %u levels %u", (unsigned long long)vka_frame(), what, i,
         (unsigned long long)t->serial, t->d.target, t->d.format, t->d.width, t->d.height, t->d.depth, t->d.levels, (void *)t->mem, lv, l0, nl,
         im ? (unsigned long long)im->serial : 0ULL, im ? (const void *)im->mem : NULL, im ? im->w : 0, im ? im->h : 0, im ? im->layers : 0, im ? im->levels : 0);
}
static int ssbo_desc(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *bi, int *in_place) {
    *in_place = 0;
    VkBuffer b; VkDeviceSize o;
    static seg_mru mru[32][2];
    uint64_t run = addr_run_mru2(mru, addr, size ? size : V.sb_range, &b, &o);
    if (!run) run = vka_gpu_addr_run(addr, size ? size : V.sb_range, &b, &o);   // (an address in a sparse pool binds its physical pages)
    // No NVN command named this address (a storage buffer address read from a uniform buffer word, DMSH_VK_KIND_SBUF_UBO), so nothing placed its pool: placed now, as a
    // command naming it would have (Orbitals keeps per-primitive data in a shader-code pool that only such words reach; unbound, its walls and floors were not drawn)
    if (!run && addr) { mtl_pool_need((const void *)(uintptr_t)addr, size ? size : 1, "a storage buffer address read from a uniform buffer"); run = vka_gpu_addr_run(addr, size ? size : V.sb_range, &b, &o); }
    if (!run) { VRED_ONCE("storage buffer at %#llx is not in placed guest RAM: it is not bound", (unsigned long long)addr); return 0; }
    if (run > V.sb_range) run = V.sb_range;
    *bi = (VkDescriptorBufferInfo){b, o, run}; *in_place = 1; return 1;
}
// Driver segments (c0, c2, the push bank) and raw global memory's table, kept from the last draw of this submission that filled them: a draw whose segment holds the same
// bytes binds the same scratch span (DM_VK_DRV_MEMO, live, default 1). Each draw used to fill a fresh 2.5 KB span per segment it reads (memset and fill into scratch, under
// the scratch lock: ~10 KB of writes a draw, ~80 MB a frame in DKB's level), so no two draws' pushes were ever the same and the push dedupe (push_same) never matched them.
// Graphics stages only: an indirect dispatch's counts are copied into its c0 by the GPU (vka_dispatch). A span lives until the submission's fence (vka_scratch_retire at
// its commit), so the memo is forgotten at each submission's start (vka_draw_sub_begin)
typedef struct { VkBuffer buf; VkDeviceSize off; vka_span first_store_support; } c0_at;
// DM_VK_WPOS_DEPTH: the draw's viewport as ndc = FragCoord.xy * (ax, ay) + (bx, by) for a pixel shader that rebuilds its position (vka_spv_wpos), in its c0 at row
// VKA_WPOS_C0_ROW (drv_seg); zeros for every other draw
static float g_wpos_vp[4];
static struct { int valid; vka_span s; uint64_t k[5]; uint8_t b[DMSH_DRV_SIZE]; } g_dm[VKA_NSTAGE][3];   // k: what the bytes were filled from (drv_key)
static struct { int valid; uint64_t gen; vka_span s; } g_gm;
static struct { int valid; uint32_t ref; vka_span s; } g_sm_ref;   // the support buffer with the alpha test's reference (stage_writes)
static struct { int valid; vka_span s; uint32_t v[VKA_TB_SKIP_BYTES / 4]; } g_tbs[VKA_NSTAGE];   // the elements a stage's texel buffer views start early by, as last bound (tb_skips)
static int g_drv_memo = 1, g_drv_stamp = 1; static uint64_t g_dm_hit, g_dm_miss, g_dm_stamp;
static void drv_memo_reset(void) { for (int st = 0; st < VKA_NSTAGE; st++) for (int b = 0; b < 3; b++) g_dm[st][b].valid = 0; for (int st = 0; st < VKA_NSTAGE; st++) g_tbs[st].valid = 0; g_gm.valid = 0; g_sm_ref.valid = 0; g_drv_memo = VKA_ENV("DM_VK_DRV_MEMO", 1); g_drv_stamp = VKA_ENV("DM_VK_DRV_STAMP", 1); }
// What a graphics stage's segment is filled from (vka_bind.c vka_drv_fill), as stamps and values: c0 from the stage's storage buffers, the base instance and the sample
// count; c2 from the stage's texture, sampler and image handles (and the pools' bases when the shader reads the pools); the push bank from the pushed constants. The same
// key as the memo's: the same bytes, so the draw binds the memo's span without filling the segment and comparing it (DM_VK_DRV_STAMP, live from the next submission,
// default 1; 0: filled and compared every draw, as before). A c2 fill and compare is ~0.3 us a stage on the Mac (its 2.5 KB, 300 handle words)
static void drv_key(const vka_dstate *d, int st, int bi_, int pool, uint64_t k[5]) {
    k[3] = k[4] = 0;
    if (bi_ == 0) { k[0] = d->s_ssbo[st]; k[1] = d->b.base_instance; k[2] = d->b.samples; if (st == 1) { memcpy(&k[3], g_wpos_vp, 16); } }
    else if (bi_ == 1) { k[0] = d->s_tex[st]; k[1] = pool ? (uint64_t)(uint32_t)d->b.tex_base | (uint64_t)(uint32_t)d->b.samp_base << 32 : 0; k[2] = (uint64_t)(pool != 0); }
    else { k[0] = d->s_push; k[1] = k[2] = 0; }
}
static int drv_seg(const vka_dstate *d, int st, int bank, int pool, VkDescriptorBufferInfo *bi, c0_at *c0) {
    size_t sz = vka_drv_size(bank); vka_span s;
    // One memo slot per segment kind: c0, c2 and the push bank. Any other driver bank (an all-zero c17-style read of DMSH_DRV_SIZE bytes) takes the fill below: sharing
    // the push bank's slot, an all-zero push block matched it and the 0x100-byte span was bound with a 0xA00-byte range (other draws' scratch, or past the buffer)
    int bi_ = bank == 0 ? 0 : bank == 2 ? 1 : bank == DMSH_PUSH_BANK ? 2 : -1;
    if (g_drv_memo && bi_ >= 0 && st != 5 && sz <= DMSH_DRV_SIZE) {
        static uint8_t tmp[DMSH_DRV_SIZE];
        typeof(g_dm[0][0]) *m = &g_dm[st][bi_];
        uint64_t key[5]; drv_key(d, st, bi_, pool, key);
        if (g_drv_stamp && m->valid && !memcmp(m->k, key, sizeof key)) { g_dm_hit++; g_dm_stamp++; *bi = (VkDescriptorBufferInfo){m->s.buf, m->s.off, sz}; return 1; }
        vka_drv_fill(&d->b, st, bank, pool, tmp);
        if (bank == 0 && st == 1) memcpy(tmp + 16 * VKA_WPOS_C0_ROW, g_wpos_vp, 16);   // DM_VK_WPOS_DEPTH
        if (m->valid && !memcmp(m->b, tmp, sz)) { memcpy(m->k, key, sizeof key); g_dm_hit++; *bi = (VkDescriptorBufferInfo){m->s.buf, m->s.off, sz}; return 1; }
        if (!vka_scratch(sz, V.ub_align, &s)) return 0;
        memcpy(s.ptr, tmp, sz); memcpy(m->b, tmp, sz); memcpy(m->k, key, sizeof key); m->s = s; m->valid = 1; g_dm_miss++;
        *bi = (VkDescriptorBufferInfo){s.buf, s.off, sz};
        return 1;
    }
    if (!vka_scratch(sz, V.ub_align, &s)) return 0;
    vka_drv_fill(&d->b, st, bank, pool, s.ptr);
    if (bank == 0 && st == 1) memcpy((uint8_t *)s.ptr + 16 * VKA_WPOS_C0_ROW, g_wpos_vp, 16);
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, sz};
    if (bank == 0 && c0) { c0->buf = s.buf; c0->off = s.off; }
    return 1;
}
// The block of the elements a shader's texel buffer views start early by (vka_spvpatch.c vka_spv_tbuf_skip), v by binding % 64: the zero span when every view starts at its
// buffer's first element, the last draw's span when its counts are the same
static int tb_skips(int st, const uint32_t v[VKA_TB_SKIP_BYTES / 4], VkDescriptorBufferInfo *bi) {
    uint32_t any = 0; for (int i = 0; i < VKA_TB_SKIP_BYTES / 4; i++) any |= v[i];
    if (!any) { *bi = (VkDescriptorBufferInfo){g_zero.buf, g_zero.off, VKA_TB_SKIP_BYTES}; return 1; }
    if (!g_drv_memo || !g_tbs[st].valid || memcmp(g_tbs[st].v, v, VKA_TB_SKIP_BYTES)) {
        g_tbs[st].valid = 0;
        if (!vka_scratch(VKA_TB_SKIP_BYTES, V.ub_align, &g_tbs[st].s)) return 0;
        memcpy(g_tbs[st].s.ptr, v, VKA_TB_SKIP_BYTES); memcpy(g_tbs[st].v, v, VKA_TB_SKIP_BYTES); g_tbs[st].valid = 1;
    }
    *bi = (VkDescriptorBufferInfo){g_tbs[st].s.buf, g_tbs[st].s.off, VKA_TB_SKIP_BYTES}; return 1;
}
// Raw global memory's table (dmsh_abi.h DMSH_GMEM_MAP_*): entry 0 empty (its last 8 bytes: the sink, vka_mem_sink), then the placed chunks by address with delta = device address - guest address, unused entries at ~0,
// and the chunks' lookup hints in word 6 (vka_gmem.h)
// (kept while no segment comes or goes: vka_mem_gen, and DM_VK_DRV_MEMO)
uint64_t vka_mem_gen(void);
static int gmem_map(VkDescriptorBufferInfo *bi) {
    static int paged = -1; if (paged < 0) paged = VKA_ENV("DM_SPV_GMPAGE", 0) != 0;   // DM_SPV_GMPAGE (restart): the page map after the table (vka_gmem.h vka_gmem_pages)
    size_t n = paged ? VKA_GMEM_PAGED_BYTES : VKA_GMEM_TAB_BYTES;
    uint64_t gen = vka_mem_gen();
    if (g_drv_memo && g_gm.valid && g_gm.gen == gen) { *bi = (VkDescriptorBufferInfo){g_gm.s.buf, g_gm.s.off, n}; return 1; }
    vka_span s; if (!vka_scratch(n, V.sb_align, &s)) return 0;
    // Made in ordinary memory and copied once: the hints and the page map read back what they wrote, and mapped device memory may be uncached. Kept while the entries stay
    // the same, so a new scratch span costs the copy alone (after Swap2 60dc5a1)
    static uint8_t t[VKA_GMEM_PAGED_BYTES] __attribute__((aligned(64))); static int tk = -1;
    static uint64_t lo[DMSH_GMEM_MAP_ENTRIES], hi[DMSH_GMEM_MAP_ENTRIES], bda[DMSH_GMEM_MAP_ENTRIES];
    static uint64_t nlo[DMSH_GMEM_MAP_ENTRIES], nhi[DMSH_GMEM_MAP_ENTRIES], nbda[DMSH_GMEM_MAP_ENTRIES];
    int k = vka_mem_chunks(nlo, nhi, nbda, DMSH_GMEM_MAP_ENTRIES - 1);
    size_t kb = (size_t)k * sizeof *lo;
    if (k != tk || memcmp(lo, nlo, kb) || memcmp(hi, nhi, kb) || memcmp(bda, nbda, kb)) {
        memcpy(lo, nlo, kb); memcpy(hi, nhi, kb); memcpy(bda, nbda, kb);
        memset(t, 0xff, n); memset(t, 0, DMSH_GMEM_MAP_ENTRY);
        { uint64_t sink = vka_mem_sink(); memcpy(t + 24, &sink, 8); tk = sink ? k : -1; }   // entry 0's last words: where an access in no pool goes (vk_android_spv.py gmem_sink)
        for (int i = 0; i < k && i + 1 < DMSH_GMEM_MAP_ENTRIES; i++) {   // word 7: the span a raw load's check of its last entry reads (vka_gmem.h)
            uint64_t e[4] = {lo[i], hi[i], bda[i] - lo[i], (uint64_t)vka_gmem_span(lo[i], hi[i]) << 32};
            memcpy(t + (size_t)(i + 1) * DMSH_GMEM_MAP_ENTRY, e, sizeof e);
        }
        vka_gmem_hints(t, lo, hi, k);   // the 2 MiB chunks' lookup hints, none at entry 0 (the sink's words: vka_gmem.h)
        if (paged) { int lost = 0, pages = vka_gmem_pages(t, k + 1, &lost);
            static int said; int lvl = k >= 400 ? 4 : k >= 200 ? 3 : k >= 100 ? 2 : k >= 50 ? 1 : 0;
            if (lvl >= said) { said = lvl + 1; VLOG("raw global memory: the page map after the table holds %d pages of %d pieces that no chunk hint names; %d pages left to the search, their word taken (DM_SPV_GMPAGE)", pages, k, lost); } }
    }
    memcpy(s.ptr, t, n);
    g_gm.valid = 1; g_gm.gen = gen; g_gm.s = s;   // (a segment that came between the read of gen and the table: the next draw sees a new gen and builds it again)
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, n}; return 1;
}
// A compute program's shared memory past the device's limit (DMSH_VK_KIND_SHARED_SPILL; Ryujinx StructuredIr/SharedSpillInfo.cs): one buffer for the process
// (DM_VK_SHARED_SPILL_MB, default 16 MiB, at least one slice), reused by every such dispatch: each dispatch ends with a barrier (vka_dispatch), so the next one finds it free.
// A dispatch binds slices for as many workgroups as it has, or as the buffer holds; workgroup w takes slice w mod the slices bound. A dispatch with more workgroups than
// that runs in parts (vkCmdDispatchBase, a barrier between them), each part's linear indices a contiguous run no longer than the slices, so no two workgroups that may run
// at once share a slice. An indirect dispatch's group count is known only on the GPU: it gets the whole buffer (open: correct while no two workgroups the buffer's slice
// count apart run at once, which in-order workgroup launch makes very likely but Vulkan does not promise)
static vka_span g_spill; static VkDeviceSize g_spill_cap, g_spill_range;
static uint32_t spill_bytes(const vka_shader *cs) {
    for (unsigned i = 0; i < cs->e->bind_count; i++) if (cs->b[i].kind == DMSH_VK_KIND_SHARED_SPILL) return cs->b[i].bytes;
    return 0;
}
static int spill_buf(uint32_t slice) {
    static int failed;
    if (!g_spill.buf && !failed) {   // made once, at the first such dispatch (one try: a failure is logged once and their dispatches are skipped)
        VkDeviceSize cap = (VkDeviceSize)VKA_ENV("DM_VK_SHARED_SPILL_MB", 16) << 20, lim = V.props.limits.maxStorageBufferRange;
        if (lim && cap > lim) cap = lim;
        if (cap < (VkDeviceSize)DMSH_VK_SHARED_MAX * 2) cap = (VkDeviceSize)DMSH_VK_SHARED_MAX * 2;   // at least one slice of any program the build moves (they declare under twice the limit)
        if ((lim && cap > lim) || !vka_static(cap, V.sb_align, &g_spill)) { failed = 1; g_spill.buf = VK_NULL_HANDLE; VRED("no shared memory spill buffer of %llu bytes", (unsigned long long)cap); return 0; }
        g_spill_cap = cap;
        VLOG("shared memory spill buffer: %llu KiB (%llu slices of the first program's %u bytes)", (unsigned long long)(cap >> 10), (unsigned long long)(cap / slice), slice);
    }
    return g_spill.buf && g_spill_cap >= slice;
}
static void spill_dispatch(uint32_t x, uint32_t y, uint32_t z, uint64_t ns) {
    int first = 1;
    #define PART(bx, by, bz, cx, cy, cz) do { if (!first) vka_barrier(g_cb); first = 0; vk.vkCmdDispatchBase(g_cb, bx, by, bz, cx, cy, cz); } while (0)
    #define MIN(a, b) ((a) < (b) ? (a) : (b))
    if ((uint64_t)x * y <= ns) { uint32_t c = (uint32_t)(ns / ((uint64_t)x * y)); for (uint32_t z0 = 0; z0 < z; z0 += c) PART(0, 0, z0, x, y, MIN(c, z - z0)); }
    else if (x <= ns) { uint32_t c = (uint32_t)(ns / x); for (uint32_t zz = 0; zz < z; zz++) for (uint32_t y0 = 0; y0 < y; y0 += c) PART(0, y0, zz, x, MIN(c, y - y0), 1); }
    else for (uint32_t zz = 0; zz < z; zz++) for (uint32_t yy = 0; yy < y; yy++) for (uint32_t x0 = 0; x0 < x; x0 += (uint32_t)ns) PART(x0, yy, zz, MIN((uint32_t)ns, x - x0), 1, 1);
    #undef PART
    #undef MIN
}
// A repaired layer stage can write a bitmap while the prepared library still uses page hashes (Banana Native 1555c98c)
static int gmem_log(VkDescriptorBufferInfo *bi, unsigned differs) {
    if (vka_tex_gml_take(bi, differs)) return 1;   // read when the submission is done: the textures over the pages its stores wrote are uploaded again
    size_t n = vka_gml_bytes(differs);   // (none free: a cleared one nobody reads, of the shader's format, vka_gml.h)
    vka_span s; if (!vka_scratch(n, V.sb_align, &s)) return 0;
    memset(s.ptr, 0, n);
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, n}; return 1;
}

int vka_rt_memory(VkDescriptorBufferInfo *map, VkDescriptorBufferInfo *log) {
    return gmem_map(map) && gmem_log(log, vka_shader_lib_differs());
}

// Unbound images on devices without null descriptors use zero views of the requested type.
VkImageView placeholder(uint8_t dim, int storage) {
    static vka_img *images[3][3]; static VkImageView cache[3][7][3];   // shape and numeric class each own their image
    int cls = dim & DMSH_VK_DIM_SINT ? 1 : dim & DMSH_VK_DIM_UINT ? 2 : 0, d = dim & DMSH_VK_DIM_MASK, a = (dim & DMSH_VK_DIM_ARRAY) != 0;
    if ((dim & DMSH_VK_DIM_MS) || d == 0) return VK_NULL_HANDLE;   // 1D shapes: the replay makes no 1D images (vka_tex.c img_create) and the translator declares none
    VkImageViewType vt = d == 0 ? (a ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D) : d == 2 ? VK_IMAGE_VIEW_TYPE_3D : d == 3 ? (a ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE) : a ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    if (cache[storage][vt][cls]) return cache[storage][vt][cls];
    // An integer placeholder has an integer image from its first use. A shared RGBA8 image has only its UNORM / sRGB formats in its format list:
    // SINT / UINT views of it fell back to UNORM ("which its format list does not have: viewed in its own format"). Unbound descriptors read a typed
    // zero without learning formats (rendering.md, Integer unbound-image placeholders using normalized views)
    int shape = d == 2 ? 1 : d == 0 ? 2 : 0;
    vka_img **pim = &images[shape][cls];
    if (!*pim) {   // a texture of our own, made through the same path as the game's (zeroed at first use)
        static const int formats[3] = {NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA8I, NVN_FORMAT_RGBA8UI};
        static tex_t t[3][3]; tex_t *tt = &t[shape][cls]; memset(tt, 0, sizeof *tt);
        tt->d.target = d == 2 ? NVN_TEXTURE_TARGET_3D : d == 0 ? NVN_TEXTURE_TARGET_1D_ARRAY : NVN_TEXTURE_TARGET_CUBEMAP_ARRAY; tt->d.format = formats[cls];
        tt->d.width = 1; tt->d.height = 1; tt->d.depth = d == 2 ? 1 : 6; tt->d.levels = 1; tt->d.flags = NVN_TEXTURE_FLAGS_IMAGE; tt->d.gob_order = vka_gob_order();
        nvn_tex_layout(&tt->d, &tt->L); tt->serial = nvn_new_serial();
        // Cache hits never touch the texture's age. Hold each backing image for
        // the lifetime of these static views so pruning cannot destroy them.
        *pim = vka_tex_ref(vka_tex_get(tt, g_cb));
        if (!*pim) return VK_NULL_HANDLE;
    }
    static const VkFormat f[3] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SINT, VK_FORMAT_R8G8B8A8_UINT};
    uint32_t na = vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY ? 6 : vt == VK_IMAGE_VIEW_TYPE_2D_ARRAY || vt == VK_IMAGE_VIEW_TYPE_1D_ARRAY ? (*pim)->layers : 1;
    (*pim)->sampled_read = 1;
    return cache[storage][vt][cls] = vka_view(*pim, f[cls], vt, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, na, NULL);
}

// Where a draw's CPU time goes: the virtual counter at each phase boundary of vka_draw, in the draws timed (every draw with DM_VK_PROF=1, logged with the replay statistics;
// else one in DM_VK_PACE_PROF for the pace line). Cumulative; each reader keeps its own last reading. g_pt_n: draws timed, g_pt_tot: their whole time
static uint64_t g_pt_last, g_pt[9], g_ps[6], g_pt_n, g_pt_tot; static int g_pt_ph;
// The images+pass+key phase split (timed draws only): walk_all, the early-out scan over the stages, the hazard checks before rp_begin, rp_begin, the pipeline key
static uint64_t g_pi[5], g_pi_last;
#define PI(i) do { if (g_prof) { uint64_t t_ = cntvct(); if ((i) >= 0) g_pi[(i)] += t_ - g_pi_last; g_pi_last = t_; } } while (0)
static inline uint64_t cntvct(void) { uint64_t v; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); return v; }
// ---------- Set 0 from the walk ----------
typedef struct { VkWriteDescriptorSet w[512]; VkDescriptorBufferInfo bi[512]; VkDescriptorImageInfo ii[512]; VkBufferView bv[512]; uint64_t ad[512]; uint8_t dim[512]; uint32_t n; } writes_t;   // ad: a guest buffer's address (0 = other); dim: the shape the shader declares (set_no_nulls)
// Vulkan state caches must distinguish signed zero and preserve NaN payloads. Compare the
// encoded words of the packed state, without converting them to floating point values.
static int state_bits_equal(const void *a, const void *b, size_t bytes) {
    return memcmp(a, b, bytes) == 0;
}
static writes_t g_w;
typedef struct { VkImageView v; int8_t cls; uint8_t dim0; } wk_pre_t;
static struct { wk_pre_t r[VKA_NSTAGE][512]; uint64_t rp_epoch; int active, any_pending, ok; } g_wpre;
// A texture or image read by a shader that declares it in another numeric class (float / uint / sint) than the view the game binds: logged once per shader, stage and binding
// (the first 64), with the texture. Such a binding is read through a view of the shader's class of the same texel size (vka_tex.c class_twin) unless its module is retyped.
// Only mismatches are kept (seen, at most 64), so a lookup walks no more than the ones logged, and nothing is looked up once 64 are logged. The texture's class comes from
// vka_tex_id_class_rec's cache (or have_cls, the class the pre-walk found: >= 0). The table used to take every key, matching ones too: MKW logs no mismatch, so it filled, and
// every key not in it then walked all 4096 slots on each texture binding of each draw, a quarter of the replay thread's CPU on the Thor (simpleperf, race 1, 2 Dec 2026)
static void class_note(const vka_shader *sh, int st, const vka_res *r, int tid, int storage, int have_cls) {
    static uint64_t seen[64]; static int nlog;
    if (nlog >= 64) return;
    int want = r->dim & DMSH_VK_DIM_SINT ? 2 : r->dim & DMSH_VK_DIM_UINT ? 1 : 0;
    int have = have_cls >= 0 ? have_cls : vka_tex_id_class_rec(tid);
    if (have == want) return;
    uint64_t h = sh->key ^ (uint64_t)st << 56 ^ (uint64_t)r->binding << 40 ^ (uint64_t)want << 38;
    for (int i = 0; i < nlog; i++) if (seen[i] == h) return;
    seen[nlog++] = h;
    static const char *cn[3] = {"float", "uint", "sint"}; char why[320]; vka_tex_id_desc(tid, why, sizeof why);
    VLOG("class: shader %016llx stage %d binding %u declares a %s %s, texture ID %d is %s (%s)", (unsigned long long)sh->key, st, r->binding, cn[want], storage ? "image" : "texture", tid, cn[have], why);
}
// DM_VK_RACE=1 (live, diagnostic): uniform and storage buffers bound in place in guest memory are hashed (first and last 256 bytes) when recorded and again on the
// signal thread just before their submission's fence is published done (vka_race_check: the guest's waits on it still block). A change means the CPU rewrote bytes the
// GPU could still read (DM_NVN_SYNC_EARLY lets the game run a frame ahead: DKB's shadows flicker, 2026-11-19). Every 2 s: the counts and the 8 ranges changed most often
typedef struct { uint64_t key, addr; uint32_t size, h; uint8_t st, ub; uint16_t binding; } race_e;
typedef struct race_sub { struct race_sub *next; uint64_t fence; uint32_t n, cap, pos; race_e e[]; } race_sub;   // pos: its fence's place in its frame (fences since the frame's first)
static race_sub *g_race, *g_race_q;   // the submission being recorded; those committed, not yet done
static pthread_mutex_t g_race_mu = PTHREAD_MUTEX_INITIALIZER;
uint64_t now_ns(void), vka_sub_n(void);
// DM_VK_UB_HOT=1 (live, default 0; was 1 for DKB until DM_NVN_SYNC_EARLY went off there again): the uniform bindings the CPU rewrites while the GPU may still read them (DM_NVN_SYNC_EARLY) bind a copy of their bytes as the
// GPU will read them here, as DM_VK_UB_SNAP does for every uniform buffer. Seeded with DKB's list (vka_ubhot_dkb.inc); DM_VK_RACE adds every uniform binding it sees change
// with no GPU write recorded over it. Storage buffers always bind in place: copying them (and uniforms the GPU writes) froze GPU results, DK black (2026-11-19)
static _Atomic uint64_t g_hot[2048];
static _Atomic uint64_t g_hot_n;   // copies bound (logged by the race check)
static uint64_t hot_id(uint64_t key, int st, unsigned binding) { return (key ^ (uint64_t)st << 56 ^ (uint64_t)binding << 40) | 1; }
static int hot_find(uint64_t id, int add) {   // 1 = there (add: 1 = newly added)
    for (unsigned n = 0, s = (unsigned)(id * 0x9e3779b97f4a7c15ull >> 53); n < 2048; n++, s = (s + 1) & 2047) {
        uint64_t v = atomic_load_explicit(&g_hot[s], memory_order_relaxed);
        if (v == id) return !add;
        if (!v) { if (!add) return 0; if (atomic_compare_exchange_strong(&g_hot[s], &v, id)) return 1; if (v == id) return 0; }
    }
    return 0;
}
static void hot_copy(uint64_t key, int st, const vka_res *r, VkDescriptorBufferInfo *bi, int storage, int *in_place) {
    if (storage || !VKA_ENV("DM_VK_UB_HOT", 0) || bi->range < 4 || bi->range > 262144) return;
    static int seeded;
    if (!seeded) {
        seeded = 1;
        static const struct { uint64_t key; int st, binding; } dkb[] = {
#include "vka_ubhot_dkb.inc"
        };
        if (DM_GAME_PROGRAM_ID == UINT64_C(0x040074A01BF12000)) for (size_t i = 0; i < sizeof dkb / sizeof dkb[0]; i++) hot_find(hot_id(dkb[i].key, dkb[i].st, (unsigned)dkb[i].binding), 1);
    }
    if (!hot_find(hot_id(key, st, r->binding), 0)) return;
    VkBuffer b; VkDeviceSize o; vka_span s;
    if (!vka_addr_run(r->addr, 1, &b, &o) || b != bi->buffer || o != bi->offset) return;   // already a copy
    if (vka_scratch(bi->range, storage ? V.sb_align : V.ub_align, &s) && vka_tex_gw_read_placed(r->addr, bi->range, s.ptr)) { atomic_fetch_add_explicit(&g_hot_n, 1, memory_order_relaxed); *bi = (VkDescriptorBufferInfo){s.buf, s.off, bi->range}; *in_place = 0; }
}
// DM_VK_SB_SNAP=<KB> (live, default 0): storage buffers a shader only reads, up to that size (1 = 64 KB), bind a scratch copy of their bytes as the GPU will read them here, so the
// game may rewrite them while the GPU still runs the frame (DM_NVN_SYNC_EARLY: DM_VK_RACE saw Ocarina rewrite ~5,600 read-only storage ranges per 2 s in its last ~3 submissions,
// 2026-11-22). A range with a GPU write pending (vka_tex_gw_read 0) stays in place: copying GPU results froze them (DKB black, 2026-11-19)
static void sb_snap(uint64_t addr, VkDescriptorBufferInfo *bi, int *in_place) {
    int kb = VKA_ENV("DM_VK_SB_SNAP", VKA_ENV("DM_OOT_OVERLAP", 0) ? 64 : 0); VkBuffer b; VkDeviceSize o; vka_span s;   // DM_OOT_OVERLAP: on by default (HUD)
    if (!kb && wb_copy(addr, bi->range)) kb = 64;   // DM_NVN_WB_COPY (up to 64 KB: 1 MB took 156 MB of copies a frame, 1.5 fps)
    // DM_NVN_WB_RING: a range the census barrier saw written while read in place copies up to its limit (DKB 2026-11-25: ~20-27 such storage ranges, 0.5-0.7 MB a frame)
    if (kb == 64 && wb_ring(addr, bi->range)) { int r = VKA_ENV("DM_NVN_WB_RING", 0); kb = r > 1 ? r : 1024; }
    if (!kb || bi->range < 4) return;
    if (bi->range > (VkDeviceSize)(kb == 1 ? 64 : kb) << 10) { g_sb_snap_big++; return; }
    if (VKA_ENV("DM_VK_GW_FAST", 0)) { if (!*in_place) return; }
    else if (!vka_addr_run(addr, 1, &b, &o) || b != bi->buffer || o != bi->offset) return;   // not in place (already a copy)
    // a copy is reused for the same range within a submission while no recorded GPU write overlaps it (as vb_snap): a range bound by many draws is copied once
    uint64_t vka_tex_gw_seq(void); static struct { uint64_t addr, sz, seq, sub; vka_span s; } cache[1024];
    uint64_t seq = vka_tex_gw_seq(), sub = vka_sub_n(); unsigned h = (unsigned)(((addr >> 4) ^ bi->range) * 0x9E3779B1u) >> 22;
    if (cache[h].addr == addr && cache[h].sz == bi->range && cache[h].sub == sub && (cache[h].seq == seq || vka_tex_gw_clean_since(addr, bi->range, cache[h].seq))) {
        cache[h].seq = seq; *bi = (VkDescriptorBufferInfo){cache[h].s.buf, cache[h].s.off, bi->range}; *in_place = 0; return; }
    cache[h].addr = 0;
    if (!vka_scratch(bi->range, V.sb_align, &s)) return;
    if (!vka_tex_gw_read_placed(addr, bi->range, s.ptr)) { g_sb_snap_gpu++; return; }
    g_sb_snaps++; g_sb_snap_bytes += bi->range; *bi = (VkDescriptorBufferInfo){s.buf, s.off, bi->range}; *in_place = 0;
    cache[h].addr = addr; cache[h].sz = bi->range; cache[h].seq = seq; cache[h].sub = sub; cache[h].s = s;
}
static uint32_t race_hash(uint64_t addr, uint32_t size) {
    if (!vka_addr(addr, size, NULL, NULL, NULL)) return 0;
    uint32_t w[128], n = size < 256 ? size / 4 : 64, h = 2166136261u;
    memcpy(w, (const void *)(uintptr_t)addr, n * 4);
    if (size > 256) { memcpy(w + 64, (const void *)(uintptr_t)(addr + size - 256), 256); n = 128; }
    for (uint32_t i = 0; i < n; i++) h = (h ^ w[i]) * 16777619u;
    return h | 1;
}
// kind (race_e.ub): 1 uniform, 0 storage, 2 storage the shader may store into, 4 vertex stream (binding: the stream), 8 index buffer
static const char *race_kind(int ub) { return ub == 1 ? "uniform" : ub == 2 ? "storage rw" : ub == 4 ? "vertex" : ub == 8 ? "index" : "storage"; }
static void race_add(uint64_t key, int st, unsigned binding, uint64_t addr, uint64_t range, VkBuffer buf, VkDeviceSize off, int kind) {
    if (!VKA_ENV("DM_VK_RACE", 0) || range < 4) return;
    VkBuffer b; VkDeviceSize o;
    if (!vka_addr_run(addr, 1, &b, &o) || b != buf || o != off) return;   // a copy: the GPU reads what was recorded
    static struct { uint64_t a, sub; } seen[4096]; uint64_t sub = vka_sub_n();   // each range once a submission
    unsigned k = (unsigned)(((addr >> 4) ^ range) * 0x9E3779B1u) >> 20;
    if (seen[k].a == addr && seen[k].sub == sub) return;
    seen[k].a = addr; seen[k].sub = sub;
    if (!g_race || g_race->n == g_race->cap) {
        uint32_t cap = g_race ? g_race->cap * 2 : 1024; if (cap > 65536) return;
        race_sub *s = realloc(g_race, sizeof *s + cap * sizeof s->e[0]); if (!s) return;
        if (!g_race) s->n = 0;
        s->cap = cap; g_race = s;
    }
    uint32_t sz = range > 0xfffffff0u ? 0xfffffff0u : (uint32_t)range;
    g_race->e[g_race->n++] = (race_e){key, addr, sz, race_hash(addr, sz), (uint8_t)st, (uint8_t)kind, (uint16_t)binding};
}
static void race_note(uint64_t key, int st, const vka_res *r, const VkDescriptorBufferInfo *bi, int storage) {
    race_add(key, st, r->binding, r->addr, bi->range, bi->buffer, bi->offset, !storage ? 1 : (r->flags & DMSH_VK_BF_RW) ? 2 : 0);
}
// 64 KB blocks (nvn_dirty's protection unit on Android) a submission's ranges cover, each once: what a write barrier would protect (all) and fault on (changed, not rw)
static uint32_t race_blocks(uint64_t *set, uint32_t *tag, uint32_t gen, uint64_t addr, uint32_t size) {
    uint32_t added = 0; uint64_t b0 = addr >> 16, b1 = (addr + size - 1) >> 16;
    if (b1 - b0 > 255) b1 = b0 + 255;   // (a stream bound to its segment's end)
    for (uint64_t bk = b0; bk <= b1; bk++)
        for (unsigned n = 0, s = (unsigned)((bk * 0x9e3779b97f4a7c15ull) >> 50); n < 16384; n++, s = (s + 1) & 16383) {
            if (tag[s] != gen) { tag[s] = gen; set[s] = bk; added++; break; }
            if (set[s] == bk) break;
        }
    return added;
}
void vka_race_commit(uint64_t fence) {
    static uint64_t lf, f0; uint64_t fr = vka_frame(); if (fr != lf || fence < f0) { lf = fr; f0 = fence; }
    race_sub *s = g_race; g_race = NULL; if (!s) return;
    pthread_mutex_lock(&g_race_mu); s->fence = fence; s->pos = (uint32_t)(fence - f0); s->next = g_race_q; g_race_q = s; pthread_mutex_unlock(&g_race_mu);
}
void vka_race_check(uint64_t done) {
    static struct { uint64_t key, addr; uint32_t size, n, gw; uint8_t st, ub; uint16_t binding; } top[64];
    static uint64_t subs, ranges, changed, t0, blk_all, blk_chg, by_kind[9], by_pos[64], by_kind_gw[9];
    static uint64_t sa[16384], sc[16384]; static uint32_t ta[16384], tc[16384], gen;
    if (!__atomic_load_n(&g_race_q, __ATOMIC_RELAXED)) return;
    race_sub *run = NULL, *s, **pp = &g_race_q;
    pthread_mutex_lock(&g_race_mu);
    while ((s = *pp)) if (s->fence <= done) { *pp = s->next; s->next = run; run = s; } else pp = &s->next;
    pthread_mutex_unlock(&g_race_mu);
    for (; run; run = s) {
        s = run->next; subs++; ranges += run->n; gen++;
        for (uint32_t i = 0; i < run->n; i++) {
            race_e *e = &run->e[i];
            blk_all += race_blocks(sa, ta, gen, e->addr, e->size);
            if (!e->h || race_hash(e->addr, e->size) == e->h) continue;
            changed++; int j, fr = -1;
            if (e->ub <= 8) by_kind[e->ub]++;
            int gw = !vka_tex_gw_clean_since(e->addr, e->size, 1);   // a GPU write is listed over the range: the change may be the GPU's own, not the CPU's
            if (gw && e->ub <= 8) by_kind_gw[e->ub]++;
            by_pos[run->pos < 63 ? run->pos : 63]++;
            if (e->ub != 2) blk_chg += race_blocks(sc, tc, gen, e->addr, e->size);
            if (e->ub == 1 && vka_tex_gw_clean_since(e->addr, e->size, 1) && hot_find(hot_id(e->key, e->st, e->binding), 1))   // (the done fence's GPU writes are still listed)
                VLOG("race hot: shader %016llx stage %d %s binding %u binds a copy from now on (DM_VK_UB_HOT)", (unsigned long long)e->key, e->st, race_kind(e->ub), e->binding);
            for (j = 0; j < 64; j++) { if (top[j].n && top[j].key == e->key && top[j].addr == e->addr && top[j].binding == e->binding) break; if (!top[j].n && fr < 0) fr = j; }
            if (j < 64) { top[j].n++; top[j].gw += gw; }
            else if (fr >= 0) { top[fr].key = e->key; top[fr].addr = e->addr; top[fr].size = e->size; top[fr].n = 1; top[fr].gw = gw; top[fr].st = e->st; top[fr].ub = e->ub; top[fr].binding = e->binding; }
        }
        free(run);
    }
    uint64_t t = now_ns(); if (!t0) t0 = t;
    if (t - t0 < 2000000000ull) return;
    VLOG("race check: %llu submissions, %llu ranges bound in place, %llu changed before their fence was done; %llu hot copies (DM_VK_UB_HOT)", (unsigned long long)subs, (unsigned long long)ranges, (unsigned long long)changed, (unsigned long long)atomic_exchange(&g_hot_n, 0));
    VLOG("race check: changed by kind: uniform %llu, storage %llu, storage rw %llu, vertex %llu, index %llu; 64 KB blocks a submission (summed): %llu read in place, %llu of them CPU-changed (not rw)",
         (unsigned long long)by_kind[1], (unsigned long long)by_kind[0], (unsigned long long)by_kind[2], (unsigned long long)by_kind[4], (unsigned long long)by_kind[8], (unsigned long long)blk_all, (unsigned long long)blk_chg);
    VLOG("race check: of the changed, with a GPU write listed over the range (may be the GPU's own): uniform %llu, storage %llu, storage rw %llu", (unsigned long long)by_kind_gw[1], (unsigned long long)by_kind_gw[0], (unsigned long long)by_kind_gw[2]);
    { char pb[512]; int o = 0; for (int j = 0; j < 64 && o < 480; j++) if (by_pos[j]) o += snprintf(pb + o, sizeof pb - o, " %d%s:%llu", j, j == 63 ? "+" : "", (unsigned long long)by_pos[j]);
      if (o) VLOG("race check: changed by the submission's place in its frame (fence - the frame's first, compare DM_NVN_EARLY_WAIT_SUB):%s", pb); }
    for (int m = 0; m < 12; m++) {
        int b = -1; for (int j = 0; j < 64; j++) if (top[j].n && (b < 0 || top[j].n > top[b].n)) b = j;
        if (b < 0) break;
        VLOG("race check: %u x (%u GPU-written) shader %016llx stage %d %s binding %u addr %#llx size %#x", top[b].n, top[b].gw, (unsigned long long)top[b].key, top[b].st, race_kind(top[b].ub), top[b].binding, (unsigned long long)top[b].addr, top[b].size);
        top[b].n = 0;
    }
    memset(top, 0, sizeof top); memset(by_kind, 0, sizeof by_kind); memset(by_pos, 0, sizeof by_pos); memset(by_kind_gw, 0, sizeof by_kind_gw); subs = ranges = changed = blk_all = blk_chg = 0; t0 = t;
}
// DM_OOT_OVERLAP=1 (live, default 0): Ocarina's ring writers (compute 50d3050c / 3d0d6d61, binding 7, 0xa000 a frame) store into a shadow slice instead of guest RAM, and
// later vertex/compute readers bind that slice. The game rewrites the ring for frame N+1 (write-barrier faults at +0x9610, 2026-11-22) while the GPU still runs frame N under
// DM_NVN_SYNC_EARLY; the slice holds the CPU's bytes as recorded (memcpy here: no transfer job, no barrier, works inside an open pass) and the GPU's results, isolated from that.
// Only rotating ring ranges: fixed-address rw buffers (0x413eb9d000, 0x4040518600, ...) may carry state from frame to frame and stay in place. =2: every compute rw <= 256 KB (diagnostic).
// Nothing copies back: no vertex/index stream ever read a GPU-written range (race check 2026-11-22: vertex 0, index 0), CPU reads of the ring are not seen (see M38-UEBERLAPPUNG).
#define OOT_SB_SLOTS 3   // frame f's slice is rewritten at f+3; the game has waited for f's fence by f+2 even with SYNC_EARLY
#define OOT_SB_POOL_SZ (2u << 20)   // ~0.4 MB a frame in the start view
#define OOT_SB_MAX_RANGE 262144u
#define OOT_SB_ENT 256
static struct {
    int failed;
    VkBuffer buf[OOT_SB_SLOTS];
    VkDeviceMemory mem[OOT_SB_SLOTS];
    uint8_t *ptr[OOT_SB_SLOTS];
    uint64_t frame[OOT_SB_SLOTS];
    VkDeviceSize used[OOT_SB_SLOTS];
    uint32_t n[OOT_SB_SLOTS];
    struct { uint64_t addr, sz; VkDeviceSize off; } ent[OOT_SB_SLOTS][OOT_SB_ENT];
} g_oot_sb;

static int oot_shadow_init(int slot) {
    if (g_oot_sb.buf[slot]) return 1;
    if (g_oot_sb.failed || !V.dev) return 0;
    VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = OOT_SB_POOL_SZ, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT};
    if (vk.vkCreateBuffer(V.dev, &ci, NULL, &g_oot_sb.buf[slot]) != VK_SUCCESS) { g_oot_sb.failed = 1; return 0; }
    VkMemoryRequirements mr = {0};
    vk.vkGetBufferMemoryRequirements(V.dev, g_oot_sb.buf[slot], &mr);
    uint32_t mt = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mt};
    void *p = NULL;
    if (mt == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &g_oot_sb.mem[slot]) != VK_SUCCESS ||
        vk.vkBindBufferMemory(V.dev, g_oot_sb.buf[slot], g_oot_sb.mem[slot], 0) != VK_SUCCESS ||
        vk.vkMapMemory(V.dev, g_oot_sb.mem[slot], 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) {
        if (g_oot_sb.mem[slot]) vk.vkFreeMemory(V.dev, g_oot_sb.mem[slot], NULL);
        vk.vkDestroyBuffer(V.dev, g_oot_sb.buf[slot], NULL);
        g_oot_sb.mem[slot] = VK_NULL_HANDLE; g_oot_sb.buf[slot] = VK_NULL_HANDLE; g_oot_sb.failed = 1;
        VRED_ONCE("oot shadow ssbo: no host-visible pool, DM_OOT_OVERLAP binds in place");
        return 0;
    }
    g_oot_sb.ptr[slot] = p;
    VLOG("oot shadow ssbo: slot %d, %u MiB host-visible (DM_OOT_OVERLAP)", slot, OOT_SB_POOL_SZ >> 20);
    return 1;
}
// a reader's range inside a shadowed range of slot s: 1 and *bi rebound
static int oot_shadow_find(int s, uint64_t addr, VkDescriptorBufferInfo *bi) {
    for (uint32_t j = 0; j < g_oot_sb.n[s]; j++) {
        uint64_t a = g_oot_sb.ent[s][j].addr, sz = g_oot_sb.ent[s][j].sz;
        if (addr >= a && addr + bi->range <= a + sz) { *bi = (VkDescriptorBufferInfo){g_oot_sb.buf[s], g_oot_sb.ent[s][j].off + (addr - a), bi->range}; return 1; }
    }
    return 0;
}
// a range that crosses a shadowed range of slot s without lying inside it (its bytes are split between the slice and guest RAM)
static int oot_shadow_cross(int s, uint64_t addr, uint64_t n) {
    for (uint32_t j = 0; j < g_oot_sb.n[s]; j++) { uint64_t a = g_oot_sb.ent[s][j].addr, e = a + g_oot_sb.ent[s][j].sz; if (addr < e && addr + n > a && !(addr >= a && addr + n <= e)) return 1; }
    return 0;
}
// DM_OOT_OVERLAP_IND=1 (live, default 1 with DM_OOT_OVERLAP): indirect arguments (draw records, counts, dispatch groups) inside a slice of this frame or the frame before
// are read from the slice: with DM_OOT_OVERLAP_RW the foliage computes (all indirect, README) write their counts into the slice, the GPU read them from guest RAM (grass gone)
static int oot_shadow_ind(uint64_t addr, uint64_t n, VkBuffer *b, VkDeviceSize *o) {
    if (!VKA_ENV("DM_OOT_OVERLAP", 0) || !VKA_ENV("DM_OOT_OVERLAP_SHADOW", 1) || !VKA_ENV("DM_OOT_OVERLAP_IND", 1)) return 0;
    uint64_t f = vka_frame(); int slot = (int)(f % OOT_SB_SLOTS), ps = (int)((f + OOT_SB_SLOTS - 1) % OOT_SB_SLOTS);
    VkDescriptorBufferInfo bi = {VK_NULL_HANDLE, 0, n};
    if ((g_oot_sb.buf[slot] && g_oot_sb.frame[slot] == f && oot_shadow_find(slot, addr, &bi)) || (g_oot_sb.buf[ps] && g_oot_sb.frame[ps] + 1 == f && oot_shadow_find(ps, addr, &bi))) {
        *b = bi.buffer; *o = bi.offset; g_oot_sb_hits++; return 1; }
    return 0;
}
// DM_OOT_OVERLAP_DIAG=1 (live, default 0): every 300 frames up to 24 lines "oot overlap diag": the bindings that meet a shadow slice or carry GPU state from frame to frame, by shader,
// stage and address: kind "reads N-1" (a reader bound the frame before's slice: data shared across the frame boundary), "rw rebound" (DM_OOT_OVERLAP_RW), "CROSSES" (a binding
// part inside a slice: split bytes, a picture-fault candidate), "rw kept" (a storage rw bound in place in this and the frame before: state carried across frames, e.g. exposure)
enum { OD_READ, OD_PREV, OD_RW, OD_CROSS, OD_KEPT, OD_N };
static struct { uint64_t key, addr, last; uint32_t size, n; uint8_t st, kind; } g_od[256]; static uint64_t g_od_f0;
static void od_note(uint64_t key, int st, int kind, uint64_t addr, uint64_t size) {
    if (!VKA_ENV("DM_OOT_OVERLAP_DIAG", 0)) return;
    uint64_t f = vka_frame();
    unsigned h = (unsigned)(((addr >> 4) ^ key ^ ((uint64_t)st << 3 | kind)) * 0x9E3779B1u) >> 24;
    for (unsigned i = 0; i < 8; i++) { unsigned k = (h + i) & 255;
        if (!g_od[k].n || (g_od[k].key == key && g_od[k].addr == addr && g_od[k].st == st && g_od[k].kind == kind)) {
            if (!g_od[k].n) { g_od[k].key = key; g_od[k].addr = addr; g_od[k].st = (uint8_t)st; g_od[k].kind = (uint8_t)kind; g_od[k].size = (uint32_t)size; }
            if (g_od[k].last != f) { g_od[k].n++; g_od[k].last = f; }   // frames it was seen in
            break; } }
    if (!g_od_f0) g_od_f0 = f;
    if (f < g_od_f0 + 300) return;
    static const char *kn[OD_N] = {"reads its frame's slice", "reads N-1", "rw rebound", "CROSSES a slice", "rw kept"};
    int lines = 0;
    for (int kind = OD_N - 1; kind >= 0; kind--) for (int k = 0; k < 256 && lines < 24; k++) if (g_od[k].n && g_od[k].kind == kind && kind != OD_READ) {
        VLOG("oot overlap diag: frames %llu-%llu: %s: shader %016llx stage %d addr %#llx size %#x in %u frames", (unsigned long long)g_od_f0, (unsigned long long)f, kn[kind],
             (unsigned long long)g_od[k].key, g_od[k].st, (unsigned long long)g_od[k].addr, g_od[k].size, g_od[k].n); lines++; }
    memset(g_od, 0, sizeof g_od); g_od_f0 = f;
}
static int oot_shadow_ssbo(uint64_t key, int st, int rw, uint64_t addr, VkDescriptorBufferInfo *bi, int *in_place) {
    int ov = VKA_ENV("DM_OOT_OVERLAP", 0);
    if (!ov || bi->range < 4) return 0;
    if (rw && VKA_ENV("DM_OOT_OVERLAP_DIAG", 0)) {   // "rw kept": the same rw range bound in place in consecutive frames (any key; a shadowed one is rebound below)
        static struct { uint64_t addr, f; } seen[512]; unsigned h = (unsigned)((addr >> 4) * 0x9E3779B1u) >> 23; uint64_t fr = vka_frame();
        if (seen[h].addr == addr && seen[h].f + 1 == fr) od_note(key, st, OD_KEPT, addr, bi->range);
        if (seen[h].addr != addr || seen[h].f != fr) { seen[h].addr = addr; seen[h].f = fr; }
    }
    uint64_t f = vka_frame();
    int slot = (int)(f % OOT_SB_SLOTS), ps = (int)((f + OOT_SB_SLOTS - 1) % OOT_SB_SLOTS);
    if (g_oot_sb.frame[slot] != f) { g_oot_sb.frame[slot] = f; g_oot_sb.used[slot] = 0; g_oot_sb.n[slot] = 0; }
    if (!VKA_ENV("DM_OOT_OVERLAP_SHADOW", 1)) return 0;   // =0: SYNC_EARLY + UB_SNAP only, no slices (bisects the overlap's parts live)
    int ring = st == 5 && rw && (ov != 1 || key == UINT64_C(0x50d3050cfa7cded5) || key == UINT64_C(0x3d0d6d61bb9076e7));
    if (!ring) {
        // any other binding over a slice (this frame's, or the frame before's: a range written in N-1 and read in N): a reader takes the slice's bytes; a writer (DM_OOT_OVERLAP_RW,
        // live, default 1) writes into the slice too. Before 2026-12-14 a non-ring rw binding stayed in guest RAM while every later reader of that range bound the slice, so
        // whatever it wrote (or a reader of guest RAM read) went past the other side: the lawn chain's lists, if they sit in a ring range, read as the snapshot (suspected: grass gone)
        if (rw && !VKA_ENV("DM_OOT_OVERLAP_RW", 1)) return 0;
        int cur = g_oot_sb.buf[slot] && g_oot_sb.frame[slot] == f, prv = g_oot_sb.buf[ps] && g_oot_sb.frame[ps] + 1 == f;
        if (cur && oot_shadow_find(slot, addr, bi)) { *in_place = 0; g_oot_sb_hits++; od_note(key, st, rw ? OD_RW : OD_READ, addr, bi->range); return 1; }
        if (prv && oot_shadow_find(ps, addr, bi)) { *in_place = 0; g_oot_sb_hits++; od_note(key, st, rw ? OD_RW : OD_PREV, addr, bi->range); return 1; }
        if ((cur && oot_shadow_cross(slot, addr, bi->range)) || (prv && oot_shadow_cross(ps, addr, bi->range))) { g_oot_sb_miss++; od_note(key, st, OD_CROSS, addr, bi->range); }
        return 0;
    }
    {
        if (!oot_shadow_init(slot)) return 0;
        if (oot_shadow_find(slot, addr, bi)) { *in_place = 0; return 1; }   // written or read earlier this frame: the same bytes
        VkDeviceSize align = V.sb_align > 16 ? V.sb_align : 16;
        VkDeviceSize off = (g_oot_sb.used[slot] + align - 1) & ~(align - 1);
        if (bi->range > OOT_SB_MAX_RANGE || off + bi->range > OOT_SB_POOL_SZ || g_oot_sb.n[slot] >= OOT_SB_ENT || !vka_addr(addr, bi->range, NULL, NULL, NULL)) { g_oot_sb_miss++; return 0; }
        memcpy(g_oot_sb.ptr[slot] + off, (const void *)(uintptr_t)addr, bi->range);   // the game's bytes for this frame, as recorded
        g_oot_sb.used[slot] = off + bi->range;
        g_oot_sb.ent[slot][g_oot_sb.n[slot]++] = (typeof(g_oot_sb.ent[0][0])){addr, bi->range, off};
        g_oot_sb_allocs++; g_oot_sb_bytes += bi->range;
        *bi = (VkDescriptorBufferInfo){g_oot_sb.buf[slot], off, bi->range};
        *in_place = 0;
        return 1;
    }
}

static vka_res g_res[512];   // the NaN scan's own walk (DM_VK_NANSCAN_FS)
static struct { int tid; vka_img *src, *im; } g_fbs[8]; static int g_nfbs;   // this draw's texture IDs sampled from a feedback snapshot (fb_snap)
// DM_VK_WRITE_MEMO (live, default 1 for Ocarina of Time, else 0): a stage's binding record equal byte for byte to the one at the same place of the last draw with the same
// shader in that stage reuses that draw's descriptor instead of building it again, while nothing it was built from can have changed: the frame, fence, command buffer,
// submission, render pass (g_rp_epoch), texture and placement generations and the switches, the same keys DM_VK_WK_EARLYOUT trusts for a whole draw. Only descriptors
// that depend on nothing else: a uniform buffer bound in place, the shader's c1, a sampled texture or sampler. Off (each draw builds every one)
// while any path that copies, snapshots or follows buffers per binding is on (the overlap shadows, UB/SB snapshots, WB, races, peeks, the memory inventory). Ocarina
// (p21, 14 Dec 2026): set writes 1.61 us a draw of 4.78, and the partial pushes find ~55 % of the descriptors the same as the last push
enum { WM_N = 128 };
typedef struct { vka_res r; VkDescriptorBufferInfo bi; VkDescriptorImageInfo ii; uint8_t ok, img; } wmemo_e;
static struct { const vka_shader *sh; uint64_t key[8]; int n; wmemo_e e[WM_N]; } g_wm[VKA_NSTAGE];
static int g_wm_on; static uint64_t g_wm_key[8], g_wm_hit, g_wm_all;
static int wm_plain(void) {
    if (!VKA_ENV("DM_VK_WRITE_MEMO", DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000))) return 0;
    if (UB.n || g_nfbs || vka_meminv_on || nvn_dirty_wb_active() || nvn_dirty_wb_auto(-1) || atomic_load(&g_nsbw) || DM_GAME_PROGRAM_ID == UINT64_C(0x01008CF01BAAC000)) return 0;   // (Echoes: eow_exposure)
    if (VKA_ENV("DM_OOT_OVERLAP", 0) || VKA_ENV("DM_VK_UB_SNAP", DM_GAME_PROGRAM_ID == UINT64_C(0x0100F2C0115B6000)) || VKA_ENV("DM_NVN_WB_COPY", 0) || VKA_ENV("DM_VK_UB_HOT", 0)
        || VKA_ENV("DM_VK_SB_SNAP", 0) || VKA_ENV("DM_VK_RACE", 0) || VKA_ENV("DM_VK_GW_FAST", 0)) return 0;
    if (VKA_ENV_STR("DM_VK_SB_PEEK") || VKA_ENV_STR("DM_VK_UB_PEEK") || VKA_ENV_STR("DM_VK_TEX_PEEK")) return 0;
    uint64_t vka_frame(void), vka_mem_gen(void);
    uint64_t k[8] = {vka_frame(), vka_fence_last(), (uint64_t)(uintptr_t)g_cb, vka_sub_n(), g_rp_epoch, vka_tex_epoch(), vka_mem_gen(), atomic_load_explicit(&vka_env_gen, memory_order_relaxed)};
    memcpy(g_wm_key, k, sizeof k);
    return 1;
}
static VkViewport draw_viewport(const vka_dstate *d) {
    // Viewport and scissor. The translator writes clip space for Metal (y up, origin upper left): Metal's viewport, flipped for a lower-left window origin as on Metal, then given
    // a negative height, maps it as Metal does (android/SHADERS.md "Depth and Y")
    float vx = d->has_vp ? d->vp[0][0] : 0, vy = d->has_vp ? d->vp[0][1] : 0, vw = d->has_vp ? d->vp[0][2] : (float)R.full_w, vh = d->has_vp ? d->vp[0][3] : (float)R.full_h;
    // The window origin is the one the viewport was recorded with (p_viewports.origin), not the device's now: the replay runs behind the game's thread, which may have
    // switched it since. A capture from before the origin was recorded, and the implicit full-target viewport, take the device's
    if (d->has_vp && d->vp_origin[0] ? d->vp_origin[0] == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT + 1 : vka_origin_ll()) { vy += vh; vh = -vh; }
    { uint32_t sw; memcpy(&sw, d->vp_sw[0], 4);
      if (sw == 0x100) { vy += vh; vh = -vh; }
      else if (sw) VRED_ONCE("viewport swizzle %d,%d,%d,%d not implemented (drawn unswizzled)", d->vp_sw[0][0], d->vp_sw[0][1] ^ 2, d->vp_sw[0][2] ^ 4, d->vp_sw[0][3] ^ 6); }
    float n0 = d->dr[0] < 0 ? 0 : d->dr[0] > 1 ? 1 : d->dr[0], n1 = d->dr[1] < 0 ? 0 : d->dr[1] > 1 ? 1 : d->dr[1];
    if (!vw) vw = 1; if (!vh) vh = 1;
    return (VkViewport){vx, vy + vh, vw, -vh, n0, n1};
}

// One stage's results as descriptor writes. 0 = the draw cannot run (logged)
static int stage_writes(const vka_dstate *d, int st, const vka_shader *sh, const vka_res *r, int n, int pool, c0_at *c0, int depth_copy) {
    uint32_t skip[VKA_TB_SKIP_BYTES / 4]; if (sh->tb_mask) memset(skip, 0, sizeof skip);
    for (int i = 0; i < n; i++) {
        if (g_w.n == 512) { VRED_ONCE("more than 512 descriptors in one draw"); return 0; }
        uint32_t k = g_w.n;
        VkWriteDescriptorSet *w = &g_w.w[k]; VkDescriptorBufferInfo *bi = &g_w.bi[k]; VkDescriptorImageInfo *ii = &g_w.ii[k];
        g_w.ad[k] = r[i].what == VKA_R_BUF ? r[i].addr : 0; g_w.dim[k] = r[i].dim;
        *w = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = r[i].binding, .dstArrayElement = r[i].elem, .descriptorCount = 1, .descriptorType = (VkDescriptorType)r[i].desc};
        wmemo_e *m = g_wm_on && st < VKA_NSTAGE && i < WM_N ? &g_wm[st].e[i] : NULL;   // DM_VK_WRITE_MEMO
        if (m) { g_wm_all++;
            if (i < g_wm[st].n && m->ok && !memcmp(&m->r, &r[i], sizeof r[i])) {
                if (m->img) { *ii = m->ii; w->pImageInfo = ii; } else { *bi = m->bi; w->pBufferInfo = bi; }
                g_wm_hit++; g_w.n++; continue; }
            m->ok = 0; if (g_wm[st].n <= i) g_wm[st].n = i + 1; }
        int ok = 1;
        switch (r[i].desc) {
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: {
            int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            switch (r[i].what) {
            case VKA_R_BUF: { int in_place = 0, shadow = 0;
                ok = storage ? ssbo_desc(r[i].addr, r[i].size, bi, &in_place) : ubo_desc(r[i].addr, r[i].size, bi, &in_place);
                if (ok) {
                    shadow = storage && oot_shadow_ssbo(sh->key, st, (r[i].flags & DMSH_VK_BF_RW) != 0, r[i].addr, bi, &in_place);
                    if (!shadow) {
                        hot_copy(sh->key, st, &r[i], bi, storage, &in_place);
                        if (storage && !(r[i].flags & DMSH_VK_BF_RW)) sb_snap(r[i].addr, bi, &in_place);
                    }
                    race_note(sh->key, st, &r[i], bi, storage);
                }   // DM_OOT_OVERLAP, DM_VK_UB_HOT, DM_VK_SB_SNAP, DM_VK_RACE
                if (ok && nvn_dirty_wb_active() && !(storage && (r[i].flags & DMSH_VK_BF_RW))) {   // DM_NVN_WB: bound in place, read by this submission
                    if (VKA_ENV("DM_VK_GW_FAST", 0)) {
                        if (in_place) nvn_dirty_wb_read_k((const void *)(uintptr_t)r[i].addr, (size_t)bi->range, vka_sub_n(), storage ? WBK_STORAGE : WBK_UNIFORM);
                    } else {
                        VkBuffer wb; VkDeviceSize wo;
                        if (vka_addr_run(r[i].addr, 1, &wb, &wo) && wb == bi->buffer && wo == bi->offset) nvn_dirty_wb_read_k((const void *)(uintptr_t)r[i].addr, (size_t)bi->range, vka_sub_n(), storage ? WBK_STORAGE : WBK_UNIFORM);
                    }
                }
                if (ok && storage && (r[i].flags & DMSH_VK_BF_RW) && !shadow) { extern _Thread_local uint64_t vka_gw_key; vka_gw_key = sh->key; vka_tex_gw_opaque(r[i].addr, bi->range); }   // the shader may store into it
                if (ok && storage) sb_peek_note(sh->key, st, &r[i]);
                if (ok && !storage) ub_peek_note(sh->key, st, &r[i]);
                if (ok && !storage && r[i].binding == 260 && sh->key == UINT64_C(0xcff57133b9f0eaa6) && DM_GAME_PROGRAM_ID == UINT64_C(0x01008CF01BAAC000)) eow_exposure(r[i].addr, bi);
                if (ok) sb_watch_use(sh->key, st, &r[i], storage, bi);
                if (ok && vka_meminv_on) vka_meminv_note(storage ? ((r[i].flags & DMSH_VK_BF_RW) ? MI_RW_SSBO : MI_R_SSBO) : in_place ? MI_R_UB_IN : MI_R_UB_COPY, r[i].addr, bi->range);   // DM_VK_MEM_INVENTORY
                if (m && ok && in_place && !shadow && !storage) { m->r = r[i]; m->bi = *bi; m->img = 0; m->ok = 1; }   // (a copy, or a storage buffer: a sparse pool's pages move without a placement generation, built every draw)
                break; }
            case VKA_R_C1: if (sh->c1_len) { *bi = (VkDescriptorBufferInfo){sh->c1.buf, sh->c1.off, (sh->c1_len + 15) & ~(VkDeviceSize)15}; if (m) { m->r = r[i]; m->bi = *bi; m->img = 0; m->ok = 1; } } else ok = 0; break;
            case VKA_R_SUPPORT:
                if (depth_copy) {
                    VkViewport vp = draw_viewport(d);
                    // the rectangle, then the downsampling vertex shader's own offset in source texels (depth_copy.frag; vk_depth_copy's `down`)
                    float nudge = DM_GAME_DEPTH_COPY_DOWN ? -0.01f : 0.0f, rect[8] = {vp.x, vp.y + vp.height, vp.width, -vp.height, nudge, nudge, 0, 0};
                    vka_span s;
                    if (!vka_scratch(VKA_SUPPORT_SIZE, V.ub_align, &s)) return 0;
                    memcpy(s.ptr, g_support.ptr, VKA_SUPPORT_SIZE);
                    memcpy(s.ptr, rect, sizeof rect);
                    *bi = (VkDescriptorBufferInfo){s.buf, s.off, VKA_SUPPORT_SIZE};
                } else if (st == 1 && (sh->e->flags & DMSH_VK_F_ALPHA_TEST) && d->color.alpha_func && d->color.alpha_func != NVN_ALPHA_FUNC_ALWAYS) {   // word 0: the alpha test's reference
                    vka_span s;
                    if (g_drv_memo && g_sm_ref.valid && state_bits_equal(&g_sm_ref.ref, &d->alpha_ref, sizeof d->alpha_ref)) s = g_sm_ref.s;   // the same reference as the last alpha-tested draw: its copy (DM_VK_DRV_MEMO)
                    else { if (!vka_scratch(VKA_SUPPORT_SIZE, V.ub_align, &s)) return 0;
                           memcpy(s.ptr, g_support.ptr, VKA_SUPPORT_SIZE); memcpy(s.ptr, &d->alpha_ref, 4);
                           g_sm_ref.valid = 1; memcpy(&g_sm_ref.ref, &d->alpha_ref, 4); g_sm_ref.s = s; }
                    *bi = (VkDescriptorBufferInfo){s.buf, s.off, VKA_SUPPORT_SIZE};
                } else if (st == 5 && c0 && c0->first_store_support.buf) {
                    const vka_span *support = &c0->first_store_support;
                    *bi = (VkDescriptorBufferInfo){support->buf, support->off, VKA_SUPPORT_SIZE};
                } else *bi = (VkDescriptorBufferInfo){g_support.buf, g_support.off, VKA_SUPPORT_SIZE};
                break;
            case VKA_R_DRV: { uint64_t td_ = g_prof ? cntvct() : 0;
                if (!drv_seg(d, st, r[i].bank, pool, bi, c0)) return 0;
                if (g_prof) g_ps[3] += cntvct() - td_;
                break; }
            case VKA_R_GMEM_MAP: ok = gmem_map(bi); if (vka_meminv_on) vka_meminv_note(MI_GMEM, sh->key, 0); break;   // (inventory: the shader's key in place of an address)
            case VKA_R_GMEM_LOG: ok = gmem_log(bi, sh->lib->differs); break;
            case VKA_R_SHARED_SPILL: ok = st == 5 && g_spill_range && g_spill.buf; if (ok) *bi = (VkDescriptorBufferInfo){g_spill.buf, g_spill.off, g_spill_range}; break;
            default: ok = 0; break;
            }
            if (!ok) { if (V.null_desc) *bi = (VkDescriptorBufferInfo){VK_NULL_HANDLE, 0, VK_WHOLE_SIZE}; else *bi = (VkDescriptorBufferInfo){storage ? g_sink.buf : g_zero.buf, storage ? g_sink.off : g_zero.off, 65536}; }
            w->pBufferInfo = bi;
            break; }
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: case VK_DESCRIPTOR_TYPE_SAMPLER: case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: {
            int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; uint64_t ti_ = g_prof ? cntvct() : 0;
            int nearest = 0; VkImageView v = VK_NULL_HANDLE; VkSampler s = VK_NULL_HANDLE; VkImageLayout lay = VK_IMAGE_LAYOUT_GENERAL; int via_pre = 0;
            if (r[i].desc != VK_DESCRIPTOR_TYPE_SAMPLER) {
                int tid = r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG ? r[i].tid : 0;
                const wk_pre_t *pre = (g_wpre.ok && st < VKA_NSTAGE) ? &g_wpre.r[st][i] : NULL;
                int pre_cls = (g_wpre.active && st < VKA_NSTAGE) ? g_wpre.r[st][i].cls : -1;
                if (tid && vka_tex_id_is_buffer(tid)) {   // a buffer texture read as an image: its copy (vka_tbuf.c, made in make_images); as a storage image, not done
                    if (!storage) v = vka_tbuf_image_view(tid, r[i].dim);
                    else { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("shader %016llx binding %u: buffer texture ID %d bound as a storage image: not done, it reads and writes nothing", (unsigned long long)sh->key, r[i].binding, tid); }
                    if (!v && !V.null_desc) v = placeholder(r[i].dim, storage);
                    if (!v && !V.null_desc) { VRED_ONCE("an unbound image of shape %#x and no null descriptors: the draw is skipped", r[i].dim); g_skip_dev[VKS_FEATURE]++; return 0; }
                    tid = 0;
                } else if (tid) {
                    if (pre && pre->v && !storage && r[i].what == VKA_R_TEX && r[i].dim == pre->dim0) {
                        v = pre->v; via_pre = 1;
                    } else {
                        v = vka_tex_id_view_samp_rec(tid, storage ? 0 : r[i].sid, g_cb, r[i].dim, wbf_view_of_binding(storage, r[i].flags, DMSH_VK_BF_RW), &lay, &nearest);   // (a shader image only read: not a GPU write)
                        if (g_nfbs && st != 5 && r[i].what == VKA_R_TEX) for (int j = 0; j < g_nfbs; j++) if (g_fbs[j].tid == tid) {   // its feedback snapshot (fb_snap)
                            VkImageView sv = vka_tex_id_view_on(tid, r[i].dim, g_fbs[j].im); if (sv) v = sv; break; }
                    }
                }
                if (tid && v) class_note(sh, st, &r[i], tid, storage, pre_cls);
                if (tid && st == 1) vka_fgui_tex(sh->key, tid);   // the UI composite's layer
                if (tid) tex_peek(sh->key, st, &r[i], v, storage);
                // A 2D texture in a 3D or cube slot: what the game leaves bound where a shader's branch does not sample (DKB's materials keep a 1x1 2D texture in their volume slot 12).
                // It reads as unbound, zeros, as nvn_mtl.m's zero 3D / zero cube fallback does; noted once. Other mismatches are reported
                int dd = r[i].dim & DMSH_VK_DIM_MASK, tt = tid && !v ? vka_tex_id_target(tid) : -1;
                if (tid && !v && (((dd == 2 || dd == 3) && (tt == NVN_TEXTURE_TARGET_2D || tt == NVN_TEXTURE_TARGET_2D_ARRAY)) || (dd == 3 && !vka_tex_id_can_cube(tid)))) {
                    static _Atomic int noted; if (!atomic_exchange(&noted, 1)) { char why[320]; vka_tex_id_desc(tid, why, sizeof why);
                        VLOG("%s binding fallback: shader %016llx binding %u, texture ID %d (%s): it reads as zeros (the shader may leave it unused)", dd == 2 ? "3D" : "cube", (unsigned long long)sh->key, r[i].binding, tid, why); }
                } else if (tid && !v) { static _Atomic int nm; if (atomic_fetch_add(&nm, 1) < 8) { char why[320]; vka_tex_id_desc(tid, why, sizeof why);
                    VRED("shader %016llx binding %u: texture ID %d has no view of shape %#x%s: it reads as unbound (%s)", (unsigned long long)sh->key, r[i].binding, tid, r[i].dim, storage ? " (storage)" : "", why); } }
                if (!v && !V.null_desc) v = placeholder(r[i].dim, storage);
                if (!v && !V.null_desc) { VRED_ONCE("an unbound image of shape %#x and no null descriptors: the draw is skipped", r[i].dim); g_skip_dev[VKS_FEATURE]++; return 0; }
            }
            if (r[i].desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLER) {
                int integer = r[i].desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                            && (r[i].dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT));
                int variant = integer ? 1 : nearest ? 2 : 0;
                s = r[i].sid > 0 ? vka_samp_id_rec(r[i].sid, variant)
                  : r[i].sid == VKA_SID_POOL_ZERO && !variant ? vka_samp_pool_zero() : VK_NULL_HANDLE;
                if (!s) s = vka_samp_default();
            }
            *ii = (VkDescriptorImageInfo){s, v, lay};
            w->pImageInfo = ii; if (g_prof) { g_ps[4] += cntvct() - ti_; g_ps[5]++; }
            // only a view the pre-walk's peek found (its use was noted there, vka_tex_id_peek_rec) or none: a view made here may end the pass or note a feedback read
            if (m && !storage && (r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLER || !r[i].tid || via_pre)) { m->r = r[i]; m->ii = *ii; m->img = 1; m->ok = 1; }
            break; }
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: {   // a buffer texture over guest memory (vka_tbuf.c)
            int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
            VkBufferView bv = (r[i].what == VKA_R_TBUF || r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].tid ? vka_tbuf_view(r[i].tid, storage, r[i].dim & DMSH_VK_DIM_UINT ? 1 : r[i].dim & DMSH_VK_DIM_SINT ? 2 : 0, sh->e->key, st, r[i].binding,
                                sh->tb_mask >> (r[i].binding % DMSH_VK_STAGE_BINDINGS) & 1 ? &skip[r[i].binding % DMSH_VK_STAGE_BINDINGS] : NULL) : VK_NULL_HANDLE;
            if (!bv && sh->tb_mask) skip[r[i].binding % DMSH_VK_STAGE_BINDINGS] = 0;   // (no view: its size is 0, not less)
            if (!bv && !V.null_desc) { VRED_ONCE("an unbound texel buffer and no null descriptors: the draw is skipped"); g_skip_dev[VKS_FEATURE]++; return 0; }
            g_w.bv[k] = bv; w->pTexelBufferView = &g_w.bv[k];
            break; }
        default: VRED_ONCE("descriptor type %u in a binding record", r[i].desc); return 0;
        }
        g_w.n++;
    }
    if (sh->tb_mask) {   // (also when every view starts at its buffer: the layout has the block)
        if (g_w.n == 512) { VRED_ONCE("more than 512 descriptors in one draw"); return 0; }
        uint32_t k = g_w.n; if (!tb_skips(st, skip, &g_w.bi[k])) return 0;
        g_w.ad[k] = 0; g_w.dim[k] = 0; g_w.n++;
        g_w.w[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = VKA_TB_SKIP_BINDING(sh->e->stage), .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &g_w.bi[k]};
    }
    return 1;
}
// Each stage's bindings, walked once a draw or dispatch (walk_all): the images first used are made from them (make_images), then set 0 is written from them (bind_sets)
static struct { int n[VKA_NSTAGE], pool[VKA_NSTAGE]; char why[VKA_NSTAGE][200]; vka_res r[VKA_NSTAGE][VKA_STAGE_DESCRIPTORS]; } g_wk;
// A draw's reads: 1 = it needs the deferred barrier before it (it samples a part of W, or reads what cannot be told apart); the parts it samples go into R
static int def_draw_reads(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {
    int need = 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        if (g_wk.pool[st]) { if (pb_now() != 6 || g_def.w_pool || g_def.ow) need = 1; continue; }
        if (g_wk.n[st] < 0) { need = 1; continue; }
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) {
            if ((r[i].flags & DMSH_VK_BF_RW) || r[i].what == VKA_R_GMEM_LOG || r[i].what == VKA_R_TBUF || (r[i].what == VKA_R_IMG && r[i].tid)) { need = 1; continue; }
            if (r[i].what != VKA_R_TEX || !r[i].tid) continue;
            vka_img *im; dsub s; uint32_t a, n, b, c;
            if (!vka_tex_id_sub(r[i].tid, g_cb, &im, &a, &n, &b, &c)) continue;
            dsub_of(&s, im, a, n, b, c);
            if (!need && def_meets(&s, g_def.w, g_def.nw, g_def.ow)) need = 1;
            def_add(g_def.r, &g_def.nr, &g_def.orr, &s);
        }
    }
    return need && g_def.nw + g_def.ow;
}
// DM_VK_WALK_CACHE (live, default 1; 0 = every draw walks every stage): a stage's walk is kept from the last one of that stage when every input it read is the same: the
// shader, its texture / sampler / image and storage buffer stamps, the pushed constants' stamp, its uniform buffer bindings (compared, they have no stamp), the pools' bases,
// the base instance, the sample count, the dispatch's group counts and DM_VK_TEXU_ELEM. A walk that read guest memory (rd_cb: handles kept in uniform buffers, which the game
// or the GPU can rewrite under the same bindings) is never kept, nor a refused one, nor any while DM_VK_TEX_KILL is set. Donkey Kong Bananza's heavy area (Pixel 10 Pro XL,
// 2026-11-16): walk_all 0.39 us a draw of 2.8, at ~8,400 draws ~3.3 ms a frame on the replay thread, which bounds the frame through the game's wait for the previous frame
typedef struct { const vka_shader *s; const void *e; uint64_t s_ssbo, s_tex, s_push; vka_range ubo[16]; int tex_base, samp_base, texu, ok; uint32_t base_inst, samples, disp[3], nvn2; int n, pool; } wcache_t;
static wcache_t g_wc[VKA_NSTAGE]; static uint64_t g_wc_hit, g_wc_miss;
static vka_res g_wc_r[VKA_NSTAGE][VKA_STAGE_DESCRIPTORS];   // each stage's walk as vka_walk wrote it: the draw path ORs integer DIM bits into g_wk.r afterwards (tex retype, img_retype)
// (BananaNative) A c2 array is a typed view of the full, mixed handle table. Other dimensions have no element in this view.
// Keep their array indices and fill them with the usual null/zero descriptor, without preparing their images.
static void c2a_null(vka_res *rs, int n) {
    for (int i = 0; i < n; i++) {
        vka_res *r = &rs[i];
        if (r->kind == DMSH_VK_KIND_TEX_C2A && r->what == VKA_R_TEX && r->tid &&
            (r->desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || r->desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) &&
            vka_tex_id_3d_mismatch(r->tid, r->dim)) {
            r->what = VKA_R_NULL;
            r->tid = 0;
        }
    }
}
static void walk_all(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE]) {
    uint64_t t0_ = g_prof ? cntvct() : 0;
    g_wpre.active = 0; g_wpre.ok = 0;
    vka_texu_elem = VKA_ENV("DM_VK_TEXU_ELEM", 1);   // see vka_bind.h (live, A/B)
    const char *kl = VKA_ENV_STR("DM_VK_TEX_KILL");
    int wc_on = VKA_ENV("DM_VK_WALK_CACHE", 1) && !(kl && *kl);
    for (int st = 0; st < VKA_NSTAGE; st++) {
        vka_shader *s = sh[st]; wcache_t *c = &g_wc[st]; int ws = vka_turf_wst(st);   // (DM_VK_TURF_VS)
        if (!s) { g_wk.n[st] = 0; g_wk.pool[st] = 0; continue; }
        if (wc_on && (ws == st || ws == 7) && c->ok && c->s == s && c->e == (const void *)s->e && c->s_ssbo == d->s_ssbo[ws] && c->s_tex == d->s_tex[ws] && c->s_push == d->s_push
            && c->texu == vka_texu_elem && c->tex_base == d->b.tex_base && c->samp_base == d->b.samp_base && c->base_inst == d->b.base_instance && c->samples == d->b.samples
            && c->nvn2 == d->b.nvn2 && !memcmp(c->disp, d->b.dispatch, sizeof c->disp) && !memcmp(c->ubo, d->b.ubo[ws], sizeof c->ubo)) {
            g_wc_hit++; g_wk.n[st] = c->n; g_wk.pool[st] = c->pool; if (c->n > 0) memcpy(g_wk.r[st], g_wc_r[st], (size_t)c->n * sizeof(vka_res)); c2a_null(g_wk.r[st], g_wk.n[st]); continue; }
        g_wc_miss++;
        uint64_t rd0 = g_rd_n;
        g_wk.n[st] = 0; g_wk.pool[st] = 0;
        g_wk.n[st] = vka_walk(&d->b, ws, s->e, s->b, s->lib->h->ssbo_align, V.sb_align, rd_cb, NULL, g_wk.r[st], VKA_STAGE_DESCRIPTORS, &g_wk.pool[st], g_wk.why[st], sizeof g_wk.why[st]);
        *c = (wcache_t){s, (const void *)s->e, d->s_ssbo[ws], d->s_tex[ws], d->s_push, {{0}}, d->b.tex_base, d->b.samp_base, vka_texu_elem, g_wk.n[st] >= 0 && g_rd_n == rd0,
                        d->b.base_instance, d->b.samples, {d->b.dispatch[0], d->b.dispatch[1], d->b.dispatch[2]}, d->b.nvn2, g_wk.n[st], g_wk.pool[st]};
        memcpy(c->ubo, d->b.ubo[ws], sizeof c->ubo);
        if ((ws != st && ws != 7) || (st == 0 && g_turf_on && g_turf_vpb == VKA_MODELL_VPB)) c->ok = 0;   // (DM_VK_MODELL_TASKBIND: not kept, its stamps are another stage's; a Model vertex shader also reads the task's c3, VKA_REG_TASK_C3)
        if (c->ok && c->n > 0) memcpy(g_wc_r[st], g_wk.r[st], (size_t)c->n * sizeof(vka_res));
        c2a_null(g_wk.r[st], g_wk.n[st]);   // (after the cache copy: a texture's shape may change while the walk is reused)
        // DM_VK_TEX_KILL=<shader key>:<binding>,...: that texture binding reads as unbound (zeros), live through ctl.txt: which input makes a shader's output wrong
        if (kl && *kl) { char kx[24]; snprintf(kx, sizeof kx, "%016llx:", (unsigned long long)s->key);
            for (const char *p = strstr(kl, kx); p; p = strstr(p + 1, kx)) { unsigned b = (unsigned)atoi(p + 17);
                for (int i = 0; i < g_wk.n[st]; i++) if (g_wk.r[st][i].what == VKA_R_TEX && g_wk.r[st][i].binding == b) g_wk.r[st][i].tid = 0; } }
    }
    if (g_prof) g_ps[0] += cntvct() - t0_;
}
static int shd_stage_same(const shd_snap_t *prev, int st, vka_shader *s, const vka_dstate *d, uint32_t samples, uint64_t t_ep, uint64_t m_gen) {
    if (!prev->valid || prev->sh[st] != s) return 0;
    if (!s) return 1;
    if (st == 1 && (d->rast_discard || prev->rast_discard)) return d->rast_discard == prev->rast_discard;
    if (g_wk.n[st] < 0 || g_wk.n[st] != prev->n[st] || g_wk.pool[st] != 0 || prev->pool[st] != 0) return 0;
    if (t_ep != prev->tex_epoch || m_gen != prev->mem_gen || prev->st_bad[st]) return 0;
    if (prev->uses_b0[st] && (d->s_ssbo[st] != prev->s_ssbo[st] || d->b.base_instance != prev->base_inst || samples != prev->samples)) return 0;
    if (prev->uses_b2[st] && d->s_tex[st] != prev->s_tex[st]) return 0;
    if (prev->uses_push[st] && d->s_push != prev->s_push) return 0;
    if (g_wk.n[st] && memcmp(g_wk.r[st], prev->r[st], (size_t)g_wk.n[st] * sizeof(vka_res))) return 0;
    return 1;
}
// A graphics stage's float textures and images bound to texture views of an integer format (an R16G16_UINT, R32_UINT or RGBA8_UINT view): on the Switch the shader gets the
// integers' bits in its registers; the translator types them float (no shader facts), and a float view of the same size in their place (vka_tex.c class_twin) converts
// them (as half floats, as normalized bytes; an R32 float view may flush denormal or NaN patterns). So the draw's pipeline takes the stage's module with those bindings
// retyped (vka_shader_tex_module, vka_pso.c pstate_fill) and their records ask for views of the integer class. From the walk (walk_all, just before); a stage whose module
// the rewrite refuses keeps the class twins. DM_VK_TEX_RETYPE=0 (live): never, as before
static void tex_masks(vka_shader *const sh[VKA_NSTAGE], uint64_t tu[5], uint64_t ts[5]) {
    if (!VKA_ENV("DM_VK_TEX_RETYPE", 1)) return;
    static const int st_of[] = {0, 1, 2, 3, 4, 6, 7};
    for (size_t j = 0; j < sizeof st_of / sizeof *st_of; j++) {
        int st = st_of[j]; vka_shader *s = sh[st]; if (!s) continue;
        int rg = vka_shader_tex_range(s); if (rg < 0 || rg >= 5) continue;
        vka_res *r = g_wk.r[st]; uint64_t um = 0, sm = 0, fm = 0, lo = (uint64_t)rg * DMSH_VK_STAGE_BINDINGS;
        for (int i = 0; i < g_wk.n[st]; i++) {
            if ((r[i].what != VKA_R_TEX && r[i].what != VKA_R_IMG) || !r[i].tid || (r[i].dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT))) continue;
            if (r[i].desc != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && r[i].desc != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && r[i].desc != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                && r[i].desc != VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && r[i].desc != VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) continue;   // (a buffer texture: its texel buffer view is of its own format, vka_tbuf.c)
            if (r[i].binding < lo || r[i].binding >= lo + 64) continue;
            int c = vka_tex_id_class_rec(r[i].tid); uint64_t bit = 1ull << (r[i].binding - lo);
            if (r[i].elem) fm |= bit;   // (an array binding keeps its float type)
            if (c == 1) um |= bit; else if (c == 2) sm |= bit; else fm |= bit;
        }
        uint64_t mixed = (um & sm) | ((um | sm) & fm); um &= ~mixed; sm &= ~mixed;
        if (!(um | sm)) continue;
        vka_texmod_key tk = {DMSH_VK_MOD_BASE, 0, 0, 0, 0, -1, um, sm, 0, 0};   // (the rewrite's check on the base module; the pipeline's own module is made in pstate_fill)
        if (!vka_shader_tex_module(s, &tk)) continue;
        tu[rg] |= um; ts[rg] |= sm;
        for (int i = 0; i < g_wk.n[st]; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].binding >= lo && r[i].binding < lo + 64 && ((um | sm) >> (r[i].binding - lo) & 1))
            r[i].dim |= um >> (r[i].binding - lo) & 1 ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT;
    }
}
// Writes set 0 from the walk (walk_all, just before) and binds it (and set 1 for shaders that read the pools). c0: where the compute stage's c0 went (an indirect dispatch copies its counts there)
// The last push descriptor set per bind point, as the words that decide it (layout, each write's binding, type and count, each descriptor's info): a draw whose writes
// are the same word for word skips its push (DM_VK_PUSH_DEDUP=0: every draw pushes). Pushed descriptors stay bound across draws and pipeline binds while the layout stays
// the same (Vulkan's pipeline layout compatibility); a new command buffer or a set bound in their place forgets them (vka_dyn_invalidate, bind_sets)
// One layout and count, then four words per write. The source write array bounds both caches.
enum { PUSH_WORDS = 2 + 4 * (sizeof g_w.w / sizeof g_w.w[0]) };
static struct { uint64_t w[2][PUSH_WORDS]; size_t n; int cur; } g_pd[2];   // w: the last push and the one being built, in turn (cur)
static uint64_t g_pd_skip, g_pd_push, g_pd_skip_all, g_pd_push_all, g_pd_delta_w, g_pd_delta_all;
// The replay statistics' line: driver segments bound again (DM_VK_DRV_MEMO) and pushes skipped (DM_VK_PUSH_DEDUP) since the last line
void vka_drv_memo_stats(char *b, size_t n) {
    static uint64_t h0, m0, s0, p0;
    uint64_t h = g_dm_hit - h0, m = g_dm_miss - m0, sk = g_pd_skip_all - s0, pu = g_pd_push_all - p0;
    h0 = g_dm_hit; m0 = g_dm_miss; s0 = g_pd_skip_all; p0 = g_pd_push_all;
    if (!h && !m && !sk && !pu) { if (n) b[0] = 0; return; }
    snprintf(b, n, "descriptors: driver segments %.0f %% the same bytes as the draw before (bound again: DM_VK_DRV_MEMO); push descriptor sets %.0f %% skipped as the same (DM_VK_PUSH_DEDUP); "
             "partial pushes (DM_VK_PUSH_DELTA) wrote %.0f %% of their descriptors; set writes reused %.0f %% of %llu (DM_VK_WRITE_MEMO)", h + m ? 100.0 * h / (double)(h + m) : 0.0, sk + pu ? 100.0 * sk / (double)(sk + pu) : 0.0,
             g_pd_delta_all ? 100.0 * g_pd_delta_w / (double)g_pd_delta_all : 0.0, g_wm_all ? 100.0 * g_wm_hit / (double)g_wm_all : 0.0, (unsigned long long)g_wm_all);
    g_pd_delta_w = g_pd_delta_all = 0; g_wm_hit = g_wm_all = 0;
}
static VkWriteDescriptorSet g_dw[512]; static uint32_t g_dwn;   // the writes that changed (push_same returns 2)
static int push_same(VkPipelineBindPoint bp, VkPipelineLayout layout) {
    int c = bp == VK_PIPELINE_BIND_POINT_COMPUTE;
    int nxt = g_pd[c].cur ^ 1;
    size_t need = 2 + (size_t)g_w.n * 4;
    uint64_t *dst = g_pd[c].w[nxt];
    const uint64_t *old = g_pd[c].w[g_pd[c].cur];
    int can_cmp = g_pd[c].n == need && old[0] == (uint64_t)layout && old[1] == g_w.n;
    int dedup = can_cmp && VKA_ENV("DM_VK_PUSH_DEDUP", 1);
    int delta = can_cmp && VKA_ENV("DM_VK_PUSH_DELTA", 1);
    int same = dedup, ok = delta;
    g_dwn = 0;
    dst[0] = (uint64_t)layout; dst[1] = g_w.n;
    size_t k = 2;
    for (uint32_t i = 0; i < g_w.n; i++) {
        const VkWriteDescriptorSet *w = &g_w.w[i];
        if (w->descriptorCount != 1) return (g_pd[c].n = 0), 0;   // (the walk writes one descriptor per write)
        uint64_t h = (uint64_t)w->dstBinding | (uint64_t)w->dstArrayElement << 16 | (uint64_t)w->descriptorType << 32 | (uint64_t)w->descriptorCount << 48;
        uint64_t a, b, d;
        if (w->pBufferInfo) { a = (uint64_t)w->pBufferInfo->buffer; b = w->pBufferInfo->offset; d = w->pBufferInfo->range; }
        else if (w->pImageInfo) { a = (uint64_t)w->pImageInfo->sampler; b = (uint64_t)w->pImageInfo->imageView; d = w->pImageInfo->imageLayout; }
        else if (w->pTexelBufferView) { a = (uint64_t)*w->pTexelBufferView; b = 0; d = 0; }
        else { a = 1; b = 1; d = 1; }
        dst[k] = h; dst[k + 1] = a; dst[k + 2] = b; dst[k + 3] = d;
        if (same || ok) {
            uint64_t o0 = old[k], o1 = old[k + 1], o2 = old[k + 2], o3 = old[k + 3];
            uint64_t diff = (o0 ^ h) | (o1 ^ a) | (o2 ^ b) | (o3 ^ d);
            if (diff) {
                same = 0;
                if (ok) {
                    if (o0 != h) { ok = 0; g_dwn = 0; }
                    else g_dw[g_dwn++] = *w;
                }
            }
        }
        k += 4;
    }
    if (same) { g_pd_skip++; g_pd_skip_all++; return 1; }
    // DM_VK_PUSH_DELTA=1 (live, default 1): the same layout and the same writes in the same order as the last push, some of them with other descriptors:
    // only those are pushed. Vulkan lets push descriptors be updated incrementally; the others stay as the last push left them (until the set is disturbed: a new command
    // buffer or part, a set bound in its place, which forget g_pd)
    g_pd[c].cur = nxt; g_pd[c].n = need; g_pd_push++; g_pd_push_all++;
    if (ok && g_dwn) { g_pd_delta_w += g_dwn; g_pd_delta_all += g_w.n; return 2; }
    return 0;
}
static int g_sets_dry, g_dry_pool;   // DM_VK_INSTANCE: bind_sets only builds the writes (g_w) when g_sets_dry is set, and sets_push binds them later
// A set written with vkUpdateDescriptorSets (a layout with more descriptors than maxPushDescriptors) gets no null descriptor: an unbound image takes a placeholder (the
// 1x1 zero images of a device without null descriptors, placeholder()), an unbound buffer the zero or sink span. Null descriptors are valid there with robustness2's
// nullDescriptor, but Qualcomm's driver (Adreno 740, 1.3.128 build 69e13475cb) dereferences a null image view or buffer in vkUpdateDescriptorSets (SIGSEGV at 0x48,
// vkUpdateDescriptorSets+376: issue #249, Ocarina of Time in water and at area transitions) and takes the compositor down with it; its push descriptors take the same
// nulls. A workaround for that driver, made for every driver since it is valid everywhere and reads the same zeros: pushed sets keep their null descriptors.
// Texel buffers (bound only as null here) and 1D or multisampled images (no placeholder) stay null. DM_VK_SET_NULLS=1 writes null descriptors into sets as before
static void set_no_nulls(void) {
    static int on = -1; if (on < 0) on = !VKA_ENV("DM_VK_SET_NULLS", 0);
    if (!on || !V.null_desc) return;   // (without null descriptors stage_writes already wrote placeholders)
    VkImageView placeholder(uint8_t dim, int storage);
    for (uint32_t k = 0; k < g_w.n; k++) {
        VkWriteDescriptorSet *w = &g_w.w[k];
        if (w->pImageInfo && w->descriptorType != VK_DESCRIPTOR_TYPE_SAMPLER && !w->pImageInfo->imageView) {
            VkImageView v = placeholder(g_w.dim[k], w->descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
            if (v) { g_w.ii[k].imageView = v; g_w.ii[k].imageLayout = VK_IMAGE_LAYOUT_GENERAL; w->pImageInfo = &g_w.ii[k]; }
        } else if (w->pBufferInfo && !w->pBufferInfo->buffer) {
            int st = w->descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            g_w.bi[k] = (VkDescriptorBufferInfo){st ? g_sink.buf : g_zero.buf, st ? g_sink.off : g_zero.off, 65536}; w->pBufferInfo = &g_w.bi[k];
        }
    }
}
// The writes of g_w bound: pushed (only what changed since the last push) or as a set, and the texture pool set
// What a draw or dispatch that reads the texture pool binds besides set 0 (sets_push; an instanced run's first draw, whose joined draws keep it)
static void sets_pool(const vka_layout *lay, VkPipelineBindPoint bp) {
    vka_tex_pfb_draw();   // (its pool reads are reported: this submission copies the bitmap out, vka_tex.c "Texture pool reads")
    // set 1 the pool, and in the same call set 2 the pool reads' bitmap when they are reported (vka_tex.c "Texture pool reads")
    VkDescriptorSet ps[2] = {vka_bindless_set(), vka_pfb_set()};
    if (ps[0]) vk.vkCmdBindDescriptorSets(g_cb, bp, lay->layout, 1, ps[1] ? 2 : 1, ps, 0, NULL); else VRED_ONCE("a shader reads the texture pool and there is no pool set");
}
static int sets_push(const vka_layout *lay, VkPipelineBindPoint bp, int any_pool) {
    uint64_t t2_ = g_prof ? cntvct() : 0;
    g_last_ps = -1;
    if (lay->push) { int ps = g_w.n ? push_same(bp, lay->layout) : 1;
                     g_last_ps = ps;
                     if (ps == 0) vk.vkCmdPushDescriptorSetKHR(g_cb, bp, lay->layout, 0, g_w.n, g_w.w);
                     else if (ps == 2) vk.vkCmdPushDescriptorSetKHR(g_cb, bp, lay->layout, 0, g_dwn, g_dw); }
    else {
        g_pd[bp == VK_PIPELINE_BIND_POINT_COMPUTE].n = 0;   // set 0 bound as a set: the last push is no longer what the draws see
        VkDescriptorSet set = vka_draw_set_alloc(lay->set0); if (!set) return 0;
        for (uint32_t i = 0; i < g_w.n; i++) g_w.w[i].dstSet = set;
        set_no_nulls();
        if (g_w.n) vk.vkUpdateDescriptorSets(V.dev, g_w.n, g_w.w, 0, NULL);
        vk.vkCmdBindDescriptorSets(g_cb, bp, lay->layout, 0, 1, &set, 0, NULL);
    }
    if (g_prof) g_ps[2] += cntvct() - t2_;
    if (any_pool) sets_pool(lay, bp);
    return 1;
}
static void memu_bind_arena(void);
// DM_VK_UBO_PEEK=<shader key hex>:<bank>:<w0>-<w1>[,<bank>:<w0>-<w1>...] (live, diagnostic): the uniform words of that shader's bank c<bank> (c3.. the game's uniform
// slots, bank - 3; c0 / c2 the driver segments; c1 the shader's own bytes) as the draws bind them, read on the CPU (no GPU work): min / max over the draws of a frame,
// one "ubo peek:" line per bank at most every 300 frames. Up to 64 words in all. Reparsed every 60 frames
static struct { uint64_t key, frame, logged, parsed; int nb, bank[8], w0[8], w1[8], draws; uint32_t lo[64], hi[64]; int have[64]; } g_ubopk;
static void ubo_peek(const vka_bstate *s, vka_shader *const sh[VKA_NSTAGE], int st, const vka_res *r, int n) {
    uint64_t vka_frame(void), f = vka_frame();
    if (f >= g_ubopk.parsed + 60 || !g_ubopk.parsed) {
        g_ubopk.parsed = f ? f : 1; g_ubopk.nb = 0; g_ubopk.key = 0;
        char e[200], *q, *x; if (!vka_env_str("DM_VK_UBO_PEEK", e, sizeof e) || !*e) return;
        g_ubopk.key = strtoull(e, &x, 16); int tot = 0;
        for (q = x; *q == ':' || *q == ','; ) {
            int bk = (int)strtol(q + 1, &x, 10); if (*x != ':') break;
            int a = (int)strtol(x + 1, &x, 10), z = a; if (*x == '-') z = (int)strtol(x + 1, &x, 10);
            if (g_ubopk.nb == 8 || a < 0 || z < a || tot + z - a + 1 > 64) break;
            g_ubopk.bank[g_ubopk.nb] = bk; g_ubopk.w0[g_ubopk.nb] = a; g_ubopk.w1[g_ubopk.nb++] = z; tot += z - a + 1; q = x;
        }
    }
    if (!g_ubopk.nb || !sh[st] || sh[st]->key != g_ubopk.key) return;
    if (f != g_ubopk.frame) {   // a new frame: the last one's line when due, then start again
        if (g_ubopk.draws && f >= g_ubopk.logged + 300) {
            g_ubopk.logged = f;
            for (int k = 0, o = 0; k < g_ubopk.nb; o += g_ubopk.w1[k] - g_ubopk.w0[k] + 1, k++) {
                char line[2048]; size_t m = 0;
                for (int j = g_ubopk.w0[k]; j <= g_ubopk.w1[k] && m < sizeof line - 96; j++) {
                    int i = o + j - g_ubopk.w0[k]; float a, z; memcpy(&a, &g_ubopk.lo[i], 4); memcpy(&z, &g_ubopk.hi[i], 4);
                    if (!g_ubopk.have[i]) m += (size_t)snprintf(line + m, sizeof line - m, " [%d]-", j);
                    else if (g_ubopk.lo[i] == g_ubopk.hi[i]) m += (size_t)snprintf(line + m, sizeof line - m, " [%d]%g(%08x)", j, a, g_ubopk.lo[i]);
                    else m += (size_t)snprintf(line + m, sizeof line - m, " [%d]%g..%g(%08x..%08x)", j, a, z, g_ubopk.lo[i], g_ubopk.hi[i]);
                }
                VLOG("ubo peek: %016llx c%d over %d draws:%s", (unsigned long long)g_ubopk.key, g_ubopk.bank[k], g_ubopk.draws, line);
            }
        }
        g_ubopk.frame = f; g_ubopk.draws = 0; memset(g_ubopk.have, 0, sizeof g_ubopk.have);
    }
    g_ubopk.draws++;
    const dmsh_vk_entry *e = sh[st]->e; const dmsh_vk_bind *bs = sh[st]->b;
    for (int k = 0, o = 0; k < g_ubopk.nb; o += g_ubopk.w1[k] - g_ubopk.w0[k] + 1, k++) {
        int bk = g_ubopk.bank[k], binding = -1;
        for (unsigned i = 0; i < e->bind_count; i++) {
            const dmsh_vk_bind *x = &bs[i];
            if ((x->kind == DMSH_VK_KIND_CBUF && x->reg == bk - 3) || (x->kind == DMSH_VK_KIND_DRVCB && x->reg == bk) || (x->kind == DMSH_VK_KIND_C1 && bk == 1)) { binding = x->binding; break; }
        }
        if (binding < 0) continue;   // (the shader does not read that bank)
        for (int j = g_ubopk.w0[k]; j <= g_ubopk.w1[k]; j++) {
            int i = o + j - g_ubopk.w0[k]; uint32_t v;
            int ok = bk == 1 ? (sh[st]->c1_len >= (VkDeviceSize)j * 4 + 4 && sh[st]->c1.ptr ? (memcpy(&v, sh[st]->c1.ptr + (size_t)j * 4, 4), 1) : 0) : res_word(s, r, n, binding, j, &v);
            if (!ok) continue;
            float fv, lo, hi; memcpy(&fv, &v, 4); memcpy(&lo, &g_ubopk.lo[i], 4); memcpy(&hi, &g_ubopk.hi[i], 4);
            if (!g_ubopk.have[i]) { g_ubopk.lo[i] = g_ubopk.hi[i] = v; g_ubopk.have[i] = 1; continue; }
            if (fv < lo || (fv != fv && v != g_ubopk.lo[i])) g_ubopk.lo[i] = v;
            if (fv > hi) g_ubopk.hi[i] = v;
        }
    }
}
// DM_OOT_LIGHT_CAP (vka_shader.c): the game's per-pixel light limit (word 452 + 1 of the light shaders' uniform block, read on the CPU as the draws bind it) over each frame's
// lit draws, one "oot lights:" line every 300 frames. The limit is what the game allows a pixel, not how many lights its cluster holds (that list is in storage buffer s0)
static struct { uint64_t frame, logged; int draws, mn, mx; double sum; } g_olt;
static void oot_lights(const vka_bstate *s, const vka_shader *sh, const vka_res *r, int n) {
    uint64_t vka_frame(void), f = vka_frame(); uint32_t v;
    if (f != g_olt.frame) {
        int cap = VKA_ENV("DM_OOT_LIGHT_CAP", 0);
        if (g_olt.draws && f >= g_olt.logged + 300) {
            g_olt.logged = f;
            VLOG("oot lights: game limit over %d lit draws a frame: mean %.1f, min %d, max %d lights a pixel; DM_OOT_LIGHT_CAP=%d%s", g_olt.draws, g_olt.sum / g_olt.draws, g_olt.mn, g_olt.mx, cap, cap > 0 && cap < 99 ? " holds it to that (set at start)" : " (no cap)");
        }
        g_olt.frame = f; g_olt.draws = 0; g_olt.sum = 0; g_olt.mn = 1 << 30; g_olt.mx = -(1 << 30);
    }
    if (!res_word(s, r, n, (int)sh->light_bind - 1, 452, &v)) return;
    int l = (int)v + 1;   // (the loop runs min(count, word) + 1 times)
    g_olt.draws++; g_olt.sum += l; if (l < g_olt.mn) g_olt.mn = l; if (l > g_olt.mx) g_olt.mx = l;
}
static int bind_sets(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, VkPipelineBindPoint bp, c0_at *c0) {
    g_w.n = 0;
    int any_pool = 0;
    uint64_t t1_ = g_prof ? cntvct() : 0;
    g_wm_on = wm_plain();   // DM_VK_WRITE_MEMO
    for (int st = 0; st < VKA_NSTAGE; st++) {
        vka_shader *s = sh[st]; if (!s) continue;
        if (st == 1 && d->rast_discard) continue;   // no fragments: its stage's records are not read (the layout keeps them unwritten: partially bound is not needed for push descriptors)
        int n = g_wk.n[st];
        if (g_wm_on) { int ws = vka_turf_wst(st); if (ws < VKA_NSTAGE && (g_wm[ws].sh != s || memcmp(g_wm[ws].key, g_wm_key, sizeof g_wm_key))) { g_wm[ws].sh = s; memcpy(g_wm[ws].key, g_wm_key, sizeof g_wm_key); g_wm[ws].n = 0; } }
        if (n < 0) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 16) VRED("shader %016llx: %s; skipped", (unsigned long long)s->key, g_wk.why[st]); return 0; }
        any_pool |= g_wk.pool[st];
        if (st == 1) ubo_peek(&d->b, sh, st, g_wk.r[st], n);   // DM_VK_UBO_PEEK (one frame compare a draw while unset; reparsed every 60 frames)
        if (st == 1 && s->light_bind) oot_lights(&d->b, s, g_wk.r[st], n);   // DM_OOT_LIGHT_CAP's log (light_bind is only set with it)
        int depth_copy = st == 1 && V.qcom_old && s->key == DM_GAME_DEPTH_COPY_FS &&
                         sh[0] && sh[0]->key == DM_GAME_DEPTH_COPY_VS && !sh[2] && !sh[3] && !sh[4] && (!R.ncolor || R.depth_color) && R.df &&
                         vka_depth_copy_module(s->lib, s->e);
        if (!stage_writes(d, vka_turf_wst(st), s, g_wk.r[st], n, g_wk.pool[st], st == 5 ? c0 : NULL, depth_copy)) return 0;
    }
    if (g_prof) g_ps[1] += cntvct() - t1_;
    if (sh[1] && sh[1]->key == UINT64_C(0x2a712d1a62f11442) && VKA_ENV("DM_VK_TERRAIN_SKIP", 0) == 2) any_pool = 1;   // its counters live after the pool reads' bitmap (set 2)
    if (sh[2] && sh[2]->gs_fx > 0 && bp == VK_PIPELINE_BIND_POINT_GRAPHICS) {   // the claim words, zeroed (vka_spv_gs_claim); bound also when the draw takes no claim (the layout has them)
        if (g_w.n == 512) { VRED_ONCE("more than 512 descriptors in one draw"); return 0; }
        VkDeviceSize n = 4 * (VkDeviceSize)(g_claim_words ? g_claim_words : 1); vka_span cs;
        if (!vka_scratch(n, V.sb_align, &cs)) return 0;
        memset(cs.ptr, 0, (size_t)n);
        uint32_t k = g_w.n++;
        g_w.bi[k] = (VkDescriptorBufferInfo){cs.buf, cs.off, n};
        g_w.w[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = VKA_GS_CLAIM_BINDING, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &g_w.bi[k]};
    }
    if (sh[0] && sh[0]->memu == 2 && bp == VK_PIPELINE_BIND_POINT_GRAPHICS) memu_bind_arena();   // a mesh draw through compute: the arena it draws (vka_memu_draw.inc)
    if (g_sets_dry) { g_dry_pool = any_pool; return 1; }   // DM_VK_INSTANCE: the writes only (sets_push binds them)
    return sets_push(lay, bp, any_pool);
}
// Images first used by a draw (from the walk, walk_all), or remade with storage use (vka_tex.c img_storage_upgrade): dry = only whether there is one
static int make_images(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], int dry) {
    (void)d; int any = 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st]) continue;
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].tid
                                                 && (vka_tex_id_pending_rec(r[i].tid, r[i].dim) || (r[i].what == VKA_R_IMG && vka_tex_id_storage_pending(r[i].tid)))) {   // (an image remade with storage use copies its content: outside the pass)
            any = 1; if (dry) return 1;
            vka_tex_id_view(r[i].tid, g_cb, r[i].dim, wbf_view_of_binding(r[i].what == VKA_R_IMG, r[i].flags, DMSH_VK_BF_RW), NULL);
        }
        for (int i = 0; i < g_wk.n[st]; i++) if (r[i].what == VKA_R_TEX && r[i].tid && vka_tbuf_pending(r[i].tid, r[i].dim)) {   // a buffer texture read as an image: its copy (vka_tbuf.c), outside the pass
            any = 1; if (dry) return 1;
            vka_tbuf_refresh(r[i].tid, r[i].dim, g_cb);
        }
    }
    return any;
}

// The draw writes memory: a storage buffer or image it writes, raw global stores (their write log), a geometry shader's claimed writes (from the walk, walk_all)
static int draw_writes(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {
    if (sh[2] && sh[2]->gs_fx > 0) return 1;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        if (g_wk.n[st] < 0) return 1;   // A failed resource walk may have missed a write.
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) if ((r[i].flags & DMSH_VK_BF_RW) || r[i].what == VKA_R_IMG || r[i].what == VKA_R_GMEM_LOG) return 1;
    }
    return 0;
}
// After a game barrier taken inside the pass (vka_rp_game_barrier): this draw needs the pass ended first when it writes memory (earlier draws of the pass may read what it
// overwrites), reads the texture pool directly (any texture, the pass's targets among them), or samples a texture whose image the pass draws into
static int bar_hazard(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {
    if (draw_writes(sh, d)) return 1;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        if (g_wk.pool[st] || g_wk.n[st] < 0) return 1;
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_TBUF) && r[i].tid && vka_tex_id_in_pass_rec(r[i].tid, r[i].dim)) return 1;
    }
    return 0;
}
static unsigned depth_sampled(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {   // the planes (vka_dsplanes.h) of the pass's depth / stencil attachment the draw samples
    unsigned p = 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st] && p != VKDS_BOTH; i++)
            if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_TBUF) && r[i].tid && vka_tex_id_in_pass_rec(r[i].tid, r[i].dim) == 2) p |= (unsigned)vka_tex_id_ds_planes(r[i].tid);
    }
    return p;
}
static unsigned stencil_writes(const vka_dstate *d) {   // the stencil plane, when this draw's stencil state changes it (vkds_stencil_writes)
    const unsigned ops[6] = {d->ds.fail_f, d->ds.zfail_f, d->ds.zpass_f, d->ds.fail_b, d->ds.zfail_b, d->ds.zpass_b};
    return vkds_stencil_writes(d->ds.st, d->st_wmask[0], d->st_wmask[1], ops, NVN_STENCIL_OP_KEEP);
}
// Whether the draw must not run in the open pass over its targets: SetRenderTargets of the same targets between a depth write and sampling depth (or sampling depth then
// writing it). Depth and stencil are two planes (vka_dsplanes.h): the pass ends only for a plane written and sampled in it, the plane a sample reads coming from its view
// (vka_tex_id_ds_planes), a stencil write only when an operation changes it; a sample after a continuing SET_RT of a plane the pass has not written reads what the pass
// loaded. DM_VK_ZS_SPLIT=0 (live, default 1): one plane for both, any sample after a continuing SET_RT and any depth or stencil write after a sample, as before. *ds: the planes it samples
static int ds_feedback(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d, int dw, int look, unsigned *ds) {   // dw: the draw writes depth; look 0: no draw of the pass samples depth
    *ds = look && (R.rt_cont || R.dread != VKDS_BOTH) ? depth_sampled(sh, d) : 0;
    int hd_ = R.df != VK_FORMAT_UNDEFINED, hs_ = R.sf != VK_FORMAT_UNDEFINED;
    unsigned w = d->rast_discard ? 0 : (hd_ && d->ds.dt && dw ? VKDS_DEPTH : 0) | (hs_ ? stencil_writes(d) : 0);
    int dw_ = !d->rast_discard && ((hd_ && d->ds.dt && dw) || (hs_ && d->ds.st && (d->st_wmask[0] || d->st_wmask[1])));
    return VKA_ENV("DM_VK_ZS_SPLIT", 1) ? vkds_end(R.rt_cont, *ds, w, (R.zwrote ? VKDS_DEPTH : 0) | (R.swrote ? VKDS_STENCIL : 0), (unsigned)R.dread)
                                        : (*ds && R.rt_cont) || (dw_ && R.dread);
}
// When inline updates are deferred in UB: a draw with raw global memory access, or whose storage, vertex, index or indirect buffer overlaps UB, or whose overlapping UBO has an uncompleted opaque GPU write, ends the pass first
static int ub_hazard(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], int mesh, const p_draw *dw, const p_draw_idx *di) {
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        if (g_wk.n[st] < 0) return 1;
        const vka_res *r = g_wk.r[st];
        // Raw global memory (loads or stores through guest addresses, no descriptor: the address table is bound) could read or write the range of a deferred update, which is only
        // in guest RAM at the pass end: its addresses are not known here, so such a draw ends the pass first
        for (int i = 0; i < g_wk.n[st]; i++) if (r[i].what == VKA_R_GMEM_MAP) {
            static int n_gm; if (n_gm++ < 8) VLOG("pass ended: a draw with raw global memory access while inline uniform updates are deferred (%d so far)", n_gm);
            return 1;
        }
        for (int i = 0; i < g_wk.n[st]; i++) {
            if (r[i].what != VKA_R_BUF) continue;
            if (r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
                if (ub_overlaps(r[i].addr, r[i].size ? r[i].size : V.sb_range)) return 1;
            } else if (r[i].desc == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) {
                uint64_t sz = !r[i].size || r[i].size > V.ub_range ? (r[i].size ? V.ub_range : (65536 < V.ub_range ? 65536 : V.ub_range)) : r[i].size;
                if (ub_overlaps(r[i].addr, sz) && !vka_tex_gw_read(r[i].addr, sz, NULL)) return 1;
            }
        }
    }
    if (!mesh) {
        for (int st = 0; st < 16; st++) if (d->vbuf[st].address && ub_overlaps(d->vbuf[st].address, d->vbuf[st].size ? d->vbuf[st].size : 65536)) return 1;
        if (di && di->ibuf) {
            size_t isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
            if (ub_overlaps(di->ibuf, di->ind ? 65536 : isz * (uint64_t)(di->count > 0 ? di->count : 1))) return 1;
        }
    }
    uint64_t ind = dw ? dw->ind : di ? di->ind : 0;
    return ind && ub_overlaps(ind, 20);
}

// Same-pass feedback snapshots (DM_VK_FB_SNAP, live, default 1; 0: sampled in place, as before). A draw that samples the level it draws into (agl's post effect in Captain
// Toad, 54f58a7cab608766: its 1920x1080 RGB10A2 target) reads texels Vulkan leaves undefined; on a tiler whole tiles of them (black 16x16 blocks). As nxnative's feedback
// snapshot: the pass ends, the image is copied from that level on into a snapshot of the same shape, and this draw samples the copy (stage_writes). Snapshots are kept
// for the process's life, one per shape (and per image of one draw), so no command buffer outlives one
enum { NSNAP = 8 };
static struct { vka_img *im; uint64_t used; } g_snap[NSNAP]; static int g_nsnap; static uint64_t g_fb_draw;   // used: the draw that took it last
static vka_img *snap_get(const vka_img *src) {
    for (int i = 0; i < g_nsnap; i++) { const vka_img *s = g_snap[i].im;
        if (g_snap[i].used != g_fb_draw && s->f.vk == src->f.vk && s->d.format == src->d.format && s->d.target == src->d.target && s->w == src->w && s->h == src->h && s->depth == src->depth
            && s->layers == src->layers && s->levels == src->levels && s->samples == src->samples) { g_snap[i].used = g_fb_draw; return g_snap[i].im; } }
    if (g_nsnap == NSNAP) { VRED_ONCE("feedback snapshots: %d shapes in use, a draw of another one samples its target in place", NSNAP); return NULL; }
    static tex_t t[NSNAP]; tex_t *tt = &t[g_nsnap];   // a texture of our own (no storage: zeroed at first use), as the placeholders
    memset(tt, 0, sizeof *tt); tt->d = src->d; tt->d.flags = 0; tt->L = src->L; tt->serial = nvn_new_serial();
    vka_img *s = vka_tex_get(tt, g_cb);
    // a hold for the process's life: BananaNative's image cache (vka_tex_prune_locked) evicts unheld images unused for a while, and g_snap kept the freed pointer (SIGSEGV in vka_view)
    if (s) g_snap[g_nsnap++] = (typeof(g_snap[0])){vka_tex_ref(s), g_fb_draw};
    return s;
}
// Before rp_begin: the draw's sampled textures that start at a level of its targets (the open pass's when it stays open, else the ones rp_begin opens next) are copied, g_fbs
static void fb_snap(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], const p_set_rt *rt, int has_rt) {
    g_nfbs = 0;
    // Off by default for Donkey Kong Bananza: 24 snapshots a frame (each ends the pass: tile flush + copy), 20 -> 24 fps on the Pixel 10 Pro XL without new artifacts.
    // Off for Ocarina of Time on PowerVR: 26 a frame in Link's house split the passes before the main one (122 -> 94 passes), GPU p50 49 -> 46 ms, 17.6 -> 18.5 fps, no artifacts seen (2026-11-11)
    // And for Echoes of Wisdom on PowerVR: 40 a frame in a dungeon reopened the passes, GPU p50/p90 26-28/39-41 -> 19/24 ms, recording 18 -> 12.5 ms, 24 -> 26-27.5 fps, none seen (2026-11-11)
    // And for Tears of the Kingdom on PowerVR: ~40 a frame, GPU of the frames without the 9-frame spike 46 -> 35 ms, 17-19 -> 20-22 fps, picture checked clean (2026-11-18)
    int fb_def = DM_GAME_PROGRAM_ID != UINT64_C(0x040074A01BF12000) && !((DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) || DM_GAME_PROGRAM_ID == UINT64_C(0x01008CF01BAAC000)
                                                                         || DM_GAME_PROGRAM_ID == UINT64_C(0x0100F2C0115B6000))
                                                                        && vka_pvr_tuned());
    if (!has_rt) return;
    // DM_VK_FB_SNAP_KEYS=<key>[,<key>...] (restart): the draws of these shaders get the snapshot while DM_VK_FB_SNAP is off, the one copy a frame where in-place reads
    // show. Default for Donkey Kong Bananza on PowerVR: f9b50f0536b57926, the pixel shader of agl_ndsr.pck's pass after the upscale, which reads the 1280x720 target it
    // draws into; with v0.3.25's translator in place its tiles went to infinity and the bloom behind spread them into black squares (NaN scan 2026-11-16, frames 1333 / 1663
    // pass 62 / 65; gone with DM_VK_FB_SNAP=1, which cost 17 -> 9.5 fps there)
    static uint64_t fk[8]; static int nfk = -1;
    if (nfk < 0) {
        char b[160]; const char *e = vka_env_str("DM_VK_FB_SNAP_KEYS", b, sizeof b) ? b : DM_GAME_PROGRAM_ID == UINT64_C(0x040074A01BF12000) && V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY ? "f9b50f0536b57926" : "";
        nfk = 0; for (const char *p = e; *p && nfk < 8;) { char *x; uint64_t k = strtoull(p, &x, 16); if (x == p) break; fk[nfk++] = k; p = *x == ',' ? x + 1 : x; }
        if (nfk) VLOG("same-pass feedback: %d shader(s) always drawn from a snapshot (DM_VK_FB_SNAP_KEYS, first %016llx)", nfk, (unsigned long long)fk[0]);
    }
    if (!VKA_ENV("DM_VK_FB_SNAP", fb_def)) {
        int hitk = 0;
        for (int st = 0; st < VKA_NSTAGE && !hitk; st++) if (sh[st]) for (int i = 0; i < nfk; i++) if (sh[st]->key == fk[i]) { hitk = 1; break; }
        if (!hitk) return;
    }
    int ids[64], ist[64], n = 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st] && n < 64; i++) if (r[i].what == VKA_R_TEX && r[i].tid) { ids[n] = r[i].tid; ist[n++] = st; }
    }
    if (!n) return;
    vka_img *tim[9], *hit[64]; uint32_t tlv[9], hlv[64]; int nt = -1;   // -1: the open pass's attachments
    if (!R.on || (g_pass_keep && !rt_same(rt, has_rt, &R.rt))) {   // rp_begin opens a pass over rt: its targets (an open one over others ends first, as there)
        if (R.on) vka_rp_end();
        nt = 0; uint32_t lv, l0, nl;
        for (int i = 0; i < rt->n && i < 8; i++) { vka_img *im = rt->color[i] ? vka_tex_get(rt->color[i], g_cb) : NULL;
            if (!im || !(im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) continue;
            rt_range(im, &rt->cview[i], rt->has_cview[i], &lv, &l0, &nl); if (lv < im->levels && nl) { tim[nt] = im; tlv[nt++] = lv; } }
        vka_img *im = rt->depth ? vka_tex_get(rt->depth, g_cb) : NULL;
        if (im && (im->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) { rt_range(im, &rt->dview, rt->has_dview, &lv, &l0, &nl); if (lv < im->levels && nl) { tim[nt] = im; tlv[nt++] = lv; } }
        if (!nt) return;
    }
    if (!vka_tex_ids_feedback(ids, n, nt < 0 ? NULL : tim, tlv, nt < 0 ? 0 : nt, hit, hlv)) return;
    if (R.on) vka_rp_end();   // (its barrier: the pass's writes before the copy)
    g_fb_draw++;
    for (int k = 0; k < n && g_nfbs < 8; k++) {
        vka_img *src = hit[k], *s = NULL; if (!src || src->base || src->rs) continue;   // (not a sparse texture's image)
        for (int j = 0; j < g_nfbs && !s; j++) if (g_fbs[j].src == src) s = g_fbs[j].im;   // the same image under another ID: copied already
        if (!s) {
            if (!(s = snap_get(src))) continue;
            vka_tex_own(s, g_cb);   // (a zero-shared snapshot gets memory of its own before the copy writes it)
            VkImageCopy c[16]; uint32_t nc = 0;
            for (uint32_t l = hlv[k]; l < src->levels && nc < 16; l++) {
                VkImageSubresourceLayers sr = {src->aspect, l, 0, src->layers};
                c[nc++] = (VkImageCopy){sr, {0, 0, 0}, sr, {0, 0, 0}, {src->w >> l ? src->w >> l : 1, src->h >> l ? src->h >> l : 1, src->depth >> l ? src->depth >> l : 1}};
            }
            vka_dc_note_read(src, src->aspect);   // copies prior pass's content before rp_begin advances dc_cur_writes (DM_VK_STORE_DC>=5)
            vk.vkCmdCopyImage(g_cb, src->img, VK_IMAGE_LAYOUT_GENERAL, s->img, VK_IMAGE_LAYOUT_GENERAL, nc, c);
            vka_barrier(g_cb);
            vka_img_written(s);
            static _Atomic int once; if (!atomic_exchange(&once, 1))
                VLOG("same-pass feedback: shader %016llx samples the level %u it draws into (texture ID %d, VkFormat %d, %ux%u): drawn from a snapshot copy (DM_VK_FB_SNAP=0: in place)",
                     (unsigned long long)sh[ist[k]]->key, hlv[k], ids[k], src->f.vk, src->w >> hlv[k], src->h >> hlv[k]);
        }
        g_fbs[g_nfbs++] = (typeof(g_fbs[0])){ids[k], src, s};
    }
}

// ---------- Draws ----------
// A program's shaders by its serial (a program that gets new shaders gets a new serial, hle_nvn.c), remembered for the draws after: the shader table's lock and lookup
// were taken once per stage of every draw
static struct { uint64_t serial; unsigned gen; vka_progsh ps; } g_pm[64];   // gen: vka_layer_gen when made (a program missing a shader is resolved again when the layer grows)
// Ocarina of Time's mesh draws by source (Model / Foliage / AglShader, vka_oot_mesh_cls.h from shader_map.tsv), seen and drawn, per frame: one log line every 5 s
// ("oot mesh draws"), always on for that game, no switch: counting only. Ground holes that come and go with the Model count are skipped mesh draws, else streaming (03.12.)
#include "vka_oot_mesh_cls.h"
static struct { uint64_t serial; int cls; } g_mcls[64];
static uint64_t g_mtally[2][4], g_mt_f0, g_mt_ns;
static int g_mcls_last = 3;   // the class of the mesh draw being made (mesh_tally)
// DM_VK_MODELL_VS: why a Model mesh draw was not drawn, counted per frame into the "model mesh as VS:" line: 1 a refused or missing shader past the take-over (pixel,
// task alone), 2 no workgroups (direct count 0), 3 no vertex shader made, 4 indirect, 5 per-primitive pixel inputs, 6 vegetation cut, 7 DM_VK_MESH_SKIP, 0 other
#define MW(r) ((g_mcls_last == 0 && vka_modell_on()) ? (void)g_turf.mwhy[r]++ : (void)0)
static void mesh_tally(const prog_t *mp, int drawn) {
    if (DM_GAME_PROGRAM_ID != UINT64_C(0x0400486024DEC000) || !mp) return;
    uint64_t sr = mp->serial; int h = (int)((sr ^ sr >> 6) & 63), c = 3;
    if (sr && g_mcls[h].serial == sr) c = g_mcls[h].cls;
    else {
        for (unsigned i = 0; i < 6 && c == 3; i++) {
            uint64_t k = vka_prog_key_at(mp, i); int lo = 0, hi = (int)(sizeof vka_oot_mesh_cls / sizeof *vka_oot_mesh_cls) - 1;
            while (k && lo <= hi) { int m = (lo + hi) / 2; if (vka_oot_mesh_cls[m].key == k) { c = vka_oot_mesh_cls[m].cls; break; } if (vka_oot_mesh_cls[m].key < k) lo = m + 1; else hi = m - 1; }
        }
        if (sr) { g_mcls[h].serial = sr; g_mcls[h].cls = c; }
    }
    g_mtally[drawn][c]++; g_mcls_last = c;
    uint64_t f = vka_frame();
    if (!g_mt_ns) { g_mt_ns = now_ns(); g_mt_f0 = f; }
    else if (f != g_mt_f0 && (f & 15) == 0 && now_ns() - g_mt_ns >= 5000000000ull) {
        double nf = (double)(f - g_mt_f0); const char *nm[4] = {"model", "foliage", "agl", "other"}; char b[256]; int o = 0;
        for (int k = 0; k < 4; k++) o += snprintf(b + o, sizeof b - o, "%s%s %.1f/%.1f skipped %.1f", k ? ", " : "", nm[k], g_mtally[0][k] / nf, g_mtally[1][k] / nf, (g_mtally[0][k] - g_mtally[1][k]) / nf);
        VLOG("oot mesh draws per frame (seen/drawn): %s", b);
        memset(g_mtally, 0, sizeof g_mtally); g_mt_ns = now_ns(); g_mt_f0 = f;
    }
}
// DM_VK_MESH_EMU_FOLIAGE_ONLY=1 (restart; default 0; only with DM_VK_MESH_EMU=1): Ocarina of Time's Foliage mesh draws (class 1 of vka_oot_mesh_cls, by mesh shader) go
// through compute, its Model and AglShader ones stay skipped as without a mesh path. The Model task a5288d0a holds the depth-grid loop behind the 03.12. GPU hang
// (bcdec/MESH-HAENGER-SPUR-2026-12-03.md), the Foliage task 47f9b384 not. The foliage computes run then (DM_VK_FOLIAGE_SKIP defaults to 0 with a mesh path)
static int memu_foliage_only_drop(const vka_shader *ms) {
    static int on = -1; if (on < 0) on = DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_VK_MESH_EMU_FOLIAGE_ONLY", 0) != 0;
    if (!on || !ms) return 0;
    int lo = 0, hi = (int)(sizeof vka_oot_mesh_cls / sizeof *vka_oot_mesh_cls) - 1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (vka_oot_mesh_cls[m].key == ms->key) return vka_oot_mesh_cls[m].cls != 1; if (vka_oot_mesh_cls[m].key < ms->key) lo = m + 1; else hi = m - 1; }
    return 1;   // not in the table: not foliage
}
// DM_VK_MODELL_VS: the first 32 Model mesh shaders (vka_oot_mesh_cls class 0) drawn that glsl/mk_modell.py has not made, each logged once with its count so far:
// add the key to the generator's list (sammel7: one Model draw a frame still skipped where the ground was missing)
static void modell_miss(uint64_t key) {
    static uint64_t seen[32]; static int n;
    int lo = 0, hi = (int)(sizeof vka_oot_mesh_cls / sizeof *vka_oot_mesh_cls) - 1, c = 3;
    while (lo <= hi) { int m = (lo + hi) / 2; if (vka_oot_mesh_cls[m].key == key) { c = vka_oot_mesh_cls[m].cls; break; } if (vka_oot_mesh_cls[m].key < key) lo = m + 1; else hi = m - 1; }
    if (c != 0) return;
    for (int i = 0; i < n; i++) if (seen[i] == key) return;
    if (n >= 32) return;
    seen[n++] = key;
    VRED("model mesh as VS: Model mesh shader %016llx is not in DM_VK_MODELL_VS's table (glsl/mk_modell.py): its draws stay skipped", (unsigned long long)key);
}
// DM_VK_MODELL_DIAG=<n> (live, default 0; diagnostic): every n frames one Model draw taken by DM_VK_MODELL_VS, read on the CPU: its task workgroups and first, the
// task (stage 6) and mesh (stage 7) stages' constant buffers 3 and 4 (uniform slots 0 and 1, c[3 + reg]; until 12.12. slots 3 and 4 were read: banks 6 and 7) (the level of detail reads c3[66] and c4[5].w: the task's, assumed the mesh's), the level of detail
// from each, and the first 12 words of each stage's storage slot 0 (the meshlet header: [4] flags, [5 + lod] the level's end): whether the draw covers its meshlets
static void modell_diag(const vka_dstate *d, const p_draw *dw, uint64_t key) {
    static uint64_t last; int n = VKA_ENV("DM_VK_MODELL_DIAG", 0); uint64_t f = vka_frame();
    if (n <= 0 || (last && f < last + (uint64_t)n)) return;
    last = f;
    uint32_t lod[2] = {99, 99}, h[2][12]; memset(h, 0xff, sizeof h);
    for (int i = 0; i < 2; i++) {
        int st = 6 + i; uint32_t c3x = 0, c3z = 0, c4w = 0;
        if (cpu_read(d->b.ubo[st][0].addr + 66 * 16, &c3x, 4) && cpu_read(d->b.ubo[st][0].addr + 66 * 16 + 8, &c3z, 4) && cpu_read(d->b.ubo[st][1].addr + 5 * 16 + 12, &c4w, 4)) {
            int sh = (int)(c3x << 2) + ((c3z & 1) ? 16 : 0); lod[i] = (c4w >> (sh & 28)) & 15u;
        }
        int hs = i ? (vka_modell_idx(key) >= 0 ? vka_modell_hslot[vka_modell_idx(key)] : 0) : 0;   // (the task's header: slot 0, c0[103]; the mesh's: vka_modell_hslot)
        if (d->b.ssbo[st][hs].addr) cpu_read(d->b.ssbo[st][hs].addr, h[i], sizeof h[i]);
    }
    VLOG("model mesh as VS diag: frame %llu mesh %016llx, %d task workgroups from %d (%d slots); c3 task %#llx mesh %#llx, c4 task %#llx mesh %#llx; level of detail task %u mesh %u; "
         "header task (slot 0) %#llx: %u %u %u %u %u %u %u %u, mesh (its slot) %#llx: %u %u %u %u %u %u %u %u (words 4-11)", (unsigned long long)f, (unsigned long long)key, dw->count, dw->first, dw->count * 32,
         (unsigned long long)d->b.ubo[6][0].addr, (unsigned long long)d->b.ubo[7][0].addr, (unsigned long long)d->b.ubo[6][1].addr, (unsigned long long)d->b.ubo[7][1].addr, lod[0], lod[1],
         (unsigned long long)d->b.ssbo[6][0].addr, h[0][4], h[0][5], h[0][6], h[0][7], h[0][8], h[0][9], h[0][10], h[0][11],
         (unsigned long long)d->b.ssbo[7][vka_modell_idx(key) >= 0 ? vka_modell_hslot[vka_modell_idx(key)] : 0].addr, h[1][4], h[1][5], h[1][6], h[1][7], h[1][8], h[1][9], h[1][10], h[1][11]);
}
// DM_VK_MODELL_CULL: the vertex shader's meshlet test (glsl/mk_modell.py CULL, the same steps) on the CPU, for the log's "meshlets checked / visible" of one frame in 300.
// c3 the task stage's (16384 floats), c4 the first 5 rows of the vertex shader's c4, s0 its storage slot 0 at the header's 64-byte base, o the header's offset there
static uint32_t mc_w(uint64_t s0, int64_t b) { uint32_t w = 0; cpu_read(s0 + (uint64_t)b, &w, 4); return w; }
static float mc_f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t mc_u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float mc_dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static int mc_cell(float f, int n) { int i = isnan(f) ? 0 : f >= 2e9f ? 2000000000 : f <= -2e9f ? -2000000000 : (int)f; return i < 0 ? 0 : i > n - 1 ? n - 1 : i; }
static int modell_cull_vis(const float *c3, const float *c4, uint64_t s0, int64_t o, uint32_t m) {
    uint32_t fl = mc_u(c3[120 * 4]);
    if (mc_u(c3[145 * 4]) & 4) return 1;
    const float *V[3] = {&c3[161 * 4], &c3[162 * 4], &c3[163 * 4]};
    for (int i = 0; i < 3; i++) if (fabsf(mc_dot(V[i], V[i]) - 1.0f) > 0.02f) return 1;
    uint32_t H4 = mc_w(s0, o + 16); float sc = mc_f(mc_w(s0, o + 12)), org[3] = {mc_f(mc_w(s0, o)), mc_f(mc_w(s0, o + 4)), mc_f(mc_w(s0, o + 8))};
    int64_t b = o + (int64_t)(uint32_t)((m * (uint32_t)(__builtin_popcount(H4 & 0x1f000u) + __builtin_popcount(H4 & 0xc00u) + 4)) << 3);
    uint32_t A = mc_w(s0, b + 84), B = mc_w(s0, b + 88), C = mc_w(s0, b + 92), Dw = mc_w(s0, b + 96);
    float q0[3] = {(float)(A & 0x1fffffu), (float)(((A >> 21) | (B << 11)) & 0x1fffffu), (float)((B >> 10) & 0x1fffffu)};
    float q1[3] = {(float)(C & 0x1fffffu), (float)(((C >> 21) | (Dw << 11)) & 0x1fffffu), (float)((Dw >> 10) & 0x1fffffu)}, mn[3], mx[3];
    for (int i = 0; i < 3; i++) { mn[i] = fmaf(sc, q0[i], org[i]); mx[i] = fmaf(q1[i], sc, mn[i]); }
    float M[3][3], T[3], t[3] = {c4[3] + c4[16], c4[7] + c4[17], c4[11] + c4[18]}, p0[3], p1[3], c[3], r2 = 0;
    for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) M[i][j] = V[i][0] * c4[j] + V[i][1] * c4[4 + j] + V[i][2] * c4[8 + j]; T[i] = mc_dot(V[i], t) + V[i][3]; }
    for (int i = 0; i < 3; i++) { p0[i] = mc_dot(M[i], mn) + T[i]; p1[i] = mc_dot(M[i], mx) + T[i]; c[i] = 0.5f * (p0[i] + p1[i]); r2 += (p0[i] - c[i]) * (p0[i] - c[i]); }
    float r = sqrtf(r2);
    if (fl & 2) {   // normal cone
        uint32_t E = mc_w(s0, b + 100);
        float ex = fmaf((float)(E & 255u), 0.00784313772f, -1.0f), ey = fmaf((float)((E >> 8) & 255u), 0.00784313772f, -1.0f), ax = 1.0f - fabsf(ex), n[3] = {ex, ey, ax - fabsf(ey)};
        if (!(ax >= fabsf(ey))) { n[0] = ex >= 0 ? 1.0f - fabsf(ey) : fabsf(ey) - 1.0f; n[1] = ey >= 0 ? ax : -ax; }
        float l = sqrtf(mc_dot(n, n)); for (int i = 0; i < 3; i++) n[i] /= l;
        float nv[3] = {mc_dot(M[0], n), mc_dot(M[1], n), mc_dot(M[2], n)}; l = sqrtf(mc_dot(nv, nv)); for (int i = 0; i < 3; i++) nv[i] /= l;
        float cut = (float)((mc_w(s0, b + 108) >> 10) & 63u) * 0.0158730168f;
        if (c3[170 * 4 + 2] < -0.5f ? mc_dot(c, nv) >= fmaf(sqrtf(mc_dot(c, c)), cut, r) : cut <= -nv[2]) return 0;
    }
    float nr = (fl & 1) ? -10000000.0f : c3[157 * 4], fa = (fl & 64) ? 10000000.0f : c3[157 * 4 + 1];
    if (fl & 4) {   // bounding sphere against near / far and the side planes
        if (nr - r > -c[2] || fa < -c[2] - r) return 0;
        for (int k = 0; k < 4; k++) { const float *P = &c3[(183 + k) * 4]; if (r < mc_dot(P, c) - P[3]) return 0; }
    }
    if ((fl & 16) && -c[2] - r > nr) {   // the coarse depth grid
        int32_t gw = (int32_t)mc_u(c3[193 * 4]), gh = (int32_t)mc_u(c3[193 * 4 + 1]);
        if (gw < 1 || gh < 1 || gw > 256 || gh > 256 || 780 + gw * gh > 16384) return 1;
        float tx = sqrtf(c[0] * c[0] + c[2] * c[2] - r * r), ty = sqrtf(c[1] * c[1] + c[2] * c[2] - r * r), sx = 0.5f * c3[167 * 4], sy = -0.5f * c3[168 * 4 + 1];
        int x0 = mc_cell(fmaf((c[0] * tx + c[2] * r) / (c[0] * r - c[2] * tx), sx, 0.5f) * (float)gw, gw), x1 = mc_cell(fmaf((c[0] * tx - c[2] * r) / (-c[2] * tx - c[0] * r), sx, 0.5f) * (float)gw, gw);
        int y0 = mc_cell(fmaf((c[1] * ty - c[2] * r) / (-c[2] * ty - c[1] * r), sy, 0.5f) * (float)gh, gh), y1 = mc_cell(fmaf((c[1] * ty + c[2] * r) / (c[1] * r - c[2] * ty), sy, 0.5f) * (float)gh, gh);
        if (x0 <= x1 && y0 <= y1 && (x1 - x0 + 1) * (y1 - y0 + 1) > 16) return 1;
        float dd = 0; for (int x = x0; x <= x1; x++) for (int y = y0; y <= y1; y++) { float v = fabsf(c3[780 + y * gw + x]); if (v > dd) dd = v; }
        if (!(dd >= -c[2] - r)) return 0;
    }
    return 1;
}
// One Model draw's meshlets (n slots from firstInstance's slot) counted into g_turf.cull_chk / cull_vis, in the frame the next "model mesh as VS:" line reports only
static void modell_cull_count(const vka_dstate *d, uint32_t n) {
    if (vka_frame() + 1 < g_turf.logged + 300) return;
    static float c3[16384]; float c4[24] = {0};
    int ws = g_turf_src;
    int mi = g_turf_mi; uint64_t a3 = d->b.ubo[6][0].addr, a4 = d->b.ubo[ws][1].addr, sa = d->b.ssbo[ws][ws == 7 && mi >= 0 ? vka_modell_hslot[mi] : 0].addr;
    if (!a3 || !a4 || !sa) return;
    uint64_t sz = d->b.ubo[6][0].size && d->b.ubo[6][0].size < sizeof c3 ? d->b.ubo[6][0].size : sizeof c3;
    memset(c3, 0, sizeof c3);
    if (!cpu_read(a3, c3, (size_t)sz) || !cpu_read(a4, c4, sizeof c4)) return;
    // the header is the shader's storage slot vka_modell_hslot: its 64-byte base and offset, as the shader's h - hb; the level of detail from the task's c3 and c4, as the shader
    uint64_t s0 = sa & ~(uint64_t)63; int64_t o = (int64_t)(sa & 63);
    uint32_t c66[3]; float c4w = c4[5 * 4 + 3]; memcpy(c66, &c3[66 * 4], sizeof c66);
    int sh = (int)(c66[0] << 2) + ((c66[2] & 1) ? 16 : 0); uint32_t lod = (mc_u(c4w) >> (sh & 28)) & 15u;
    uint32_t lw[2] = {lod ? mc_w(s0, o + 16 + (int64_t)lod * 4) : 0, mc_w(s0, o + 20 + (int64_t)lod * 4)};
    if (lw[1] < lw[0]) return;
    uint32_t g0 = g_turf_first & ~VKA_MODELL_CULL_BIT;
    for (uint32_t g = g0; g < g0 + n && g < lw[1] - lw[0]; g++) { g_turf.cull_chk++; g_turf.cull_vis += (uint64_t)modell_cull_vis(c3, c4, s0, o, g + lw[0]); }
}
// One Model draw's meshlet span on the CPU (header at its slot vka_modell_hslot, the level of detail from the task's c3[66] and c4[5].w as the shader): meshlets drawn /
// dropped into the "model mesh as VS:" line. DM_VK_MODELL_TRIM=1 (live, default 1; MODELL_VS only): only the span's slots are instanced (the far levels' draws keep the
// workgroups of level 0: up to half the slots left the shader at once, 378 corners each). Unread (no c3 / c4 / header) = all n
static uint32_t modell_trim(const vka_dstate *d, uint64_t key, uint32_t n) {
    int mi = g_turf_mi = vka_modell_idx(key), trim = VKA_ENV("DM_VK_MODELL_TRIM", 1) == 1;
    if (mi < 0 || (!trim && vka_frame() + 1 < g_turf.logged + 300)) return n;
    uint64_t sa = d->b.ssbo[7][vka_modell_hslot[mi]].addr, a3 = d->b.ubo[6][0].addr, a4 = d->b.ubo[7][1].addr;
    uint32_t c3x = 0, c3z = 0, c4w = 0, w[2] = {0, 0};
    if (!sa || !a3 || !a4 || !cpu_read(a3 + 66 * 16, &c3x, 4) || !cpu_read(a3 + 66 * 16 + 8, &c3z, 4) || !cpu_read(a4 + 5 * 16 + 12, &c4w, 4)) return n;
    int sh = (int)(c3x << 2) + ((c3z & 1) ? 16 : 0); uint32_t lod = (c4w >> (sh & 28)) & 15u;
    if ((lod && !cpu_read(sa + 16 + lod * 4, &w[0], 4)) || !cpu_read(sa + 20 + lod * 4, &w[1], 4) || w[1] < w[0]) return n;
    uint32_t g0 = g_turf_first & ~VKA_MODELL_CULL_BIT, span = w[1] - w[0], k = g0 >= span ? 0 : span - g0 < n ? span - g0 : n;
    g_turf.m_draw += k; g_turf.m_drop += n - k;
    if (!trim) return n;
    uint32_t m = k ? k : 1;   // (one slot that leaves at once: 0 would read as an indirect draw)
    g_turf.m_cut += n - m; return m;
}
static int resolve(const prog_t *p, int st, vka_shader **out, unsigned *bad) {
    *out = NULL; if (!p) return 1;
    vka_progsh ps;
    uint64_t sr = p->serial; typeof(g_pm[0]) *m = &g_pm[(sr ^ sr >> 6) & 63];
    unsigned gen = vka_layer_gen();
    if (sr && m->serial == sr && (m->gen == gen || (!m->ps.uses_layer && !(m->ps.bad & VKA_BAD_MISSING)))) ps = m->ps;
    else { if (!vka_prog_shaders(p, &ps)) return 0; if (sr) { m->serial = sr; m->gen = gen; m->ps = ps; } }
    if (ps.bad & (1u << st | VKA_BAD_MISSING)) { *bad |= 1u << st | (ps.bad & VKA_BAD_MISSING); return 1; }   // (VKA_BAD_MISSING kept: not the device's cause)
    *out = ps.sh[st]; return 1;
}
// Vertex input: an attribute per input location the vertex shader reads (Location = NVN attribute index), each from its stream; an input no attribute feeds reads the
// default buffer (vka_vdef.h, at binding VI.zb with stride 0): (0, 0, 0, 1.0) as raw words when the attribute is absent, zeros when its format is not mapped.
// With VK_EXT_vertex_input_dynamic_state the descriptions are set per draw, else they go into the pipeline key
static struct { VkVertexInputBindingDescription2EXT b[33]; VkVertexInputAttributeDescription2EXT a[32]; uint32_t nb, na, used, zb; int zero; } VI;
static int vi_has_loc(uint32_t loc) { for (uint32_t i = 0; i < VI.na; i++) if (VI.a[i].location == loc) return 1; return 0; }
static uint32_t g_vi_ser;   // raised at each vin_build: VI may have changed
static void vin_build(const vka_dstate *d, const vka_shader *vs, vka_gkey *k) {
    VI.nb = VI.na = VI.used = 0; VI.zero = 0; g_vi_ser++;
    VI.zb = V.max_vin_bindings > 32 ? 31 : V.max_vin_bindings > 16 ? V.max_vin_bindings - 1 : 15;   // the default buffer's binding: past the 16 streams when the device has room
    for (uint32_t loc = 0; loc < 32; loc++) {
        if (!(vs->e->vin_mask >> loc & 1)) continue;
        int want = (int)(vs->e->vin_types >> (2 * loc) & 3), changed = 0, retype = 0;
        const va_st *a = (int)loc < d->nattr ? &d->attr[loc] : NULL;
        VkFormat f = a && a->fmt ? vin_format(a->fmt, want, &changed, &retype) : VK_FORMAT_UNDEFINED;
        if (retype == DMSH_VK_TYPE_UINT) k->vin_u |= 1u << loc; else if (retype == DMSH_VK_TYPE_SINT) k->vin_s |= 1u << loc;
        if (a && a->fmt && !f) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("vertex attribute format %#x is not mapped: the input reads zeros", a->fmt); }   // (absent: (0, 0, 0, 1.0))
        if (changed) { static uint64_t seen[4]; unsigned b = a->fmt & 255; if (!(seen[b >> 6] >> (b & 63) & 1)) { seen[b >> 6] |= 1ull << (b & 63);
            VRED("vertex attribute format %#x feeds a %s input: bound as VkFormat %d of that class (values may differ from Maxwell's fetch)", a->fmt, want == 0 ? "float" : want == 1 ? "sint" : "uint", f); } }
        if (!f) {
            f = want == DMSH_VK_TYPE_UINT ? VK_FORMAT_R32G32B32A32_UINT : want == DMSH_VK_TYPE_SINT ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_SFLOAT;
            // 4 x 32 bits of the input's type: the words unchanged (W = 0x3f800000 for integer inputs too, vka_vdef.h)
            VI.a[VI.na++] = (VkVertexInputAttributeDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, NULL, loc, VI.zb, f, vka_vdef_offset(a ? a->fmt : 0)};
            VI.zero = 1; continue;
        }
        uint32_t st = a->stream & 15;
        VI.a[VI.na++] = (VkVertexInputAttributeDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, NULL, loc, st, f, a->offset};
        VI.used |= 1u << st;
    }
    for (uint32_t st = 0; st < 16; st++) if (VI.used >> st & 1) {
        uint32_t div = d->stream[st].divisor;
        if (div > 1 && !V.divisor) { VRED_ONCE("instance divisor %u and no vertexAttributeInstanceRateDivisor: drawn with divisor 1", div); div = 1; }
        VI.b[VI.nb++] = (VkVertexInputBindingDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, NULL, st, d->stream[st].stride,
                                                               div ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX, div ? div : 1};
    }
    if (VI.zero) VI.b[VI.nb++] = (VkVertexInputBindingDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, NULL, VI.zb, 0, VK_VERTEX_INPUT_RATE_VERTEX, 1};
    if (!V.vin_dyn) {
        k->vin_static = 1;
        for (uint32_t i = 0; i < VI.na; i++) { uint32_t l = VI.a[i].location; k->va[l].fmt = VI.a[i].format; k->va[l].offset = VI.a[i].offset; k->va[l].binding = (uint8_t)VI.a[i].binding; k->va[l].used = 1; }
        for (uint32_t i = 0; i < VI.nb; i++) { uint32_t b = VI.b[i].binding; k->vb[b].stride = VI.b[i].stride; k->vb[b].divisor = VI.b[i].inputRate ? VI.b[i].divisor : 0; k->vb[b].used = 1; }
    }
}
// The vertex buffers the command buffer holds (slot: buffer, offset, size): a draw binds only the slots that changed, consecutive ones in one call. Vulkan keeps vertex
// buffer bindings across pipeline binds and passes for the life of the command buffer; forgotten with the dynamic state (vka_dyn_invalidate: a new command buffer or
// part). Profile p2: vin_bind was 13 % of the replay thread, one vkCmdBindVertexBuffers2 a stream a draw. DM_VK_VB_FILTER=0 (live): every slot every draw
// DM_VK_VB_SNAP=<KB> (live, default 0; 1 = 256 KB): vertex streams and direct draws' index buffers bound in place bind a scratch copy of their bytes as the GPU will read them
// (vka_tex_gw_read), each up to that size, so the game may rewrite them while the GPU still runs the frame (DM_NVN_SYNC_EARLY: Ocarina's HUD glyphs and flashes flickered
// with DM_VK_UB_SNAP alone, 2026-11-21). A range with an opaque GPU write pending binds in place. A copy is reused within a submission while no GPU write overlaps it
static int vb_snap(uint64_t addr, uint64_t sz, VkBuffer *b, VkDeviceSize *o) {
    int kb = VKA_ENV("DM_VK_VB_SNAP", VKA_ENV("DM_OOT_OVERLAP", 0) ? 256 : 0);   // DM_OOT_OVERLAP: HUD vertex streams rewritten for N+1 (flicker)
    if (!kb && wb_copy(addr, sz)) kb = 256;   // DM_NVN_WB_COPY
    if (!kb || !sz) return 0;
    if (sz > (kb == 1 ? 256 : (uint64_t)kb) << 10) { g_vb_snap_big++; return 0; }
    uint64_t vka_tex_gw_seq(void);
    static struct { uint64_t addr, sz, seq, sub; vka_span s; } cache[1024];
    uint64_t seq = vka_tex_gw_seq(), sub = vka_sub_n(); vka_span s;
    unsigned h = (unsigned)(((addr >> 4) ^ sz) * 0x9E3779B1u) >> 22;
    if (cache[h].addr == addr && cache[h].sz == sz && cache[h].sub == sub && (cache[h].seq == seq || vka_tex_gw_clean_since(addr, sz, cache[h].seq))) {
        cache[h].seq = seq; g_vb_snap_hits++; *b = cache[h].s.buf; *o = cache[h].s.off; return 1;
    }
    cache[h].addr = 0;
    if (!vka_scratch(sz, 16, &s)) return 0;
    if (!vka_tex_gw_read(addr, sz, s.ptr)) { g_vb_snap_gpu++; return 0; }
    g_vb_snaps++; g_vb_snap_bytes += sz; cache[h].addr = addr; cache[h].sz = sz; cache[h].seq = seq; cache[h].sub = sub; cache[h].s = s;
    *b = s.buf; *o = s.off; return 1;
}
static uint64_t g_vin_set, g_vin_set_rb, g_ib_binds, g_ib_same;   // vertex input sets (of them only for a pipeline bind), index buffer binds of direct draws (of them into the bound buffer)
static struct { int valid, vin_stale, vin_lost; VkBuffer b[33]; VkDeviceSize o[33], sz[33]; uint32_t vnb, vna; VkVertexInputBindingDescription2EXT vb[33]; VkVertexInputAttributeDescription2EXT va[32]; } VB;
static void vb_set(uint32_t slot, VkBuffer b, VkDeviceSize o, VkDeviceSize sz, uint32_t *n0, uint32_t *nn, VkBuffer *rb, VkDeviceSize *ro, VkDeviceSize *rs) {
    if (slot >= 33) return;
    if (VB.valid && g_vb_filter && VB.b[slot] == b && VB.o[slot] == o && VB.sz[slot] == sz) return;
    VB.b[slot] = b; VB.o[slot] = o; VB.sz[slot] = sz;
    if (*nn && *n0 + *nn != slot) { vk.vkCmdBindVertexBuffers2(g_cb, *n0, *nn, rb, ro, rs, NULL); *nn = 0; }   // a run ends: bound in one call
    if (!*nn) *n0 = slot;
    rb[*nn] = b; ro[*nn] = o; rs[*nn] = sz; (*nn)++;
}
uint64_t nvn_sparse_gen(void);
// Replay thread only. Keep complete bindings, leaving partial and implicit-size
// requests on the usual placement path. Sample generations before any placement.
static uint64_t vertex_run(unsigned st, uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    typedef struct { uint64_t addr, size, sg, vp; VkBuffer buf; VkDeviceSize off; } binding;
    static binding streams[16];
    binding *last = &streams[st];
    uint64_t sg = vka_mem_gen(), vp = nvn_sparse_gen();
    if (size && last->addr == addr && last->size == size && last->sg == sg && last->vp == vp) {
        *buf = last->buf; *off = last->off;
        return size;
    }
    uint64_t len = size ? size : 1ull << 30;
    uint64_t run = vka_gpu_addr_run(addr, len, buf, off);
    if (!run) {
        mtl_pool_need((const void *)(uintptr_t)addr, size ? size : 1, "a vertex stream");
        run = vka_gpu_addr_run(addr, len, buf, off);
    }
    if (size && run == size) *last = (binding){addr, size, sg, vp, *buf, *off};
    return run;
}
static void vin_bind(const vka_dstate *d) {
    if (!VB.valid) memset(&VB, 0, sizeof VB);
    // The vertex input state too only when it changed (it was set every draw: up to 65 descriptions copied into the encoder's ring and the driver), and again after
    // every pipeline bind: Vulkan keeps dynamic vertex input across vkCmdBindPipeline, but drivers have lost it there before (hardening; the buffers stay filtered)
    // DM_VK_VIN_REBIND=0 (live; default 1): Vulkan's rule instead, an unchanged state is not set again after a pipeline bind (all graphics pipelines here have vertex
    // input dynamic); after a mesh pipeline (no vertex input state at all) it is set again either way. Counted either way: g_vin_set, g_vin_set_rb (the pace line)
    if (V.vin_dyn) {
        int eq = VB.valid && g_vb_filter && VB.vnb == VI.nb && VB.vna == VI.na && !memcmp(VB.vb, VI.b, VI.nb * sizeof *VI.b) && !memcmp(VB.va, VI.a, VI.na * sizeof *VI.a);
        int same = eq && (!VB.vin_stale || (!VKA_ENV("DM_VK_VIN_REBIND", 1) && !VB.vin_lost));
        if (!same) { vk.vkCmdSetVertexInputEXT(g_cb, VI.nb, VI.b, VI.na, VI.a); VB.vnb = VI.nb; VB.vna = VI.na; memcpy(VB.vb, VI.b, VI.nb * sizeof *VI.b); memcpy(VB.va, VI.a, VI.na * sizeof *VI.a);
                     g_vin_set++; if (eq) g_vin_set_rb++; }
        VB.vin_stale = 0; VB.vin_lost = 0;
    }
    VkBuffer rb[33]; VkDeviceSize ro[33], rs[33]; uint32_t n0 = 0, nn = 0;
    for (uint32_t st = 0; st < 16; st++) if (VI.used >> st & 1) {   // each stream at its address, as far as it is bound and placed
        VkBuffer b = g_zero.buf; VkDeviceSize o = g_zero.off, sz = 65536;
        uint64_t addr = d->vbuf[st].address, size = d->vbuf[st].size;
        if (addr) { VkBuffer cb, pb; VkDeviceSize co, po; uint64_t run = vertex_run(st, addr, size, &cb, &co), len = size && size < run ? size : run;
                    int placed = run && vka_addr_run(addr, size ? size : 1ull << 30, &pb, &po);   // (else an NVN sparse pool's physical pages: not CPU-readable at addr, no snap or notes)
                    if (placed && size && size <= run && vb_snap(addr, size, &b, &o)) sz = size;   // DM_VK_VB_SNAP
                    else if (run) { b = cb; o = co; sz = run;
                        if (placed) { race_add(0, 0, st, addr, len, cb, co, 4); if (vka_meminv_on) vka_meminv_note(MI_R_VB, addr, len);
                                      if (nvn_dirty_wb_active()) nvn_dirty_wb_read_k((const void *)(uintptr_t)addr, (size_t)len, vka_sub_n(), WBK_VERTEX); } }
                    else VRED_ONCE("vertex stream at %#llx is not in placed guest RAM: it reads zeros", (unsigned long long)addr); }
        vb_set(st, b, o, sz, &n0, &nn, rb, ro, rs);
    }
    if (VI.zero) vb_set(VI.zb, g_vdef.buf, g_vdef.off, VKA_VDEF_SIZE, &n0, &nn, rb, ro, rs);
    if (nn) vk.vkCmdBindVertexBuffers2(g_cb, n0, nn, rb, ro, rs, NULL);
    VB.valid = 1;
}
// The vertex input unchanged since the last draw (DM_VK_VIN_SKIP, live from the next submission, default 1; 0: built and compared every draw, as before). With vertex input
// dynamic state the descriptions (VI) are a function of the vertex shader and the attribute and stream records alone (vin_build), so a draw with the same shader and no
// such record since (d->s_vfmt) keeps VI and the key's retyped inputs (VC). And vin_bind of an unchanged VI, with no vertex buffer record since (d->s_vbuf) and no segment
// come or gone and no sparse mappings changed, into a command buffer that holds what the last vin_bind bound (VB.valid, no pipeline bind since: vin_stale), sets and
// binds nothing (every slot equal to the bound one, DM_VK_VB_FILTER), so it is not run (VBC). Any other vin_bind (an instanced run's) forgets VBC
static uint64_t g_vin_kept, g_vin_built, g_vb_kept, g_vb_bound;
static struct { int valid; const vka_shader *vs; uint64_t s_vfmt; uint32_t vin_u, vin_s; } VC;
static struct { int valid; uint32_t ser; uint64_t s_vbuf, mg, vp; } VBC;
static void vin_build_kept(const vka_dstate *d, const vka_shader *vs, vka_gkey *k) {
    if (g_vin_skip && V.vin_dyn && VC.valid && VC.vs == vs && VC.s_vfmt == d->s_vfmt) { k->vin_u = VC.vin_u; k->vin_s = VC.vin_s; g_vin_kept++; return; }
    vin_build(d, vs, k); g_vin_built++;
    VC.valid = 1; VC.vs = vs; VC.s_vfmt = d->s_vfmt; VC.vin_u = k->vin_u; VC.vin_s = k->vin_s;
}
static void vin_bind_kept(const vka_dstate *d) {
    uint64_t mg = vka_mem_gen(), vp = nvn_sparse_gen();
    if (g_vin_skip && V.vin_dyn && g_vb_filter && VB.valid && (!VB.vin_stale || (!VKA_ENV("DM_VK_VIN_REBIND", 1) && !VB.vin_lost)) && VBC.valid && VBC.ser == g_vi_ser && VBC.s_vbuf == d->s_vbuf && VBC.mg == mg && VBC.vp == vp) { g_vb_kept++; return; }
    vin_bind(d); g_vb_bound++;
    VBC.valid = 1; VBC.ser = g_vi_ser; VBC.s_vbuf = d->s_vbuf; VBC.mg = mg; VBC.vp = vp;
}

// The guest indices of an indexed draw as 32-bit values (the CPU's view): for primitives Vulkan has no topology for and 8-bit indices on a device without them
static uint32_t *read_indices(uint64_t addr, int itype, uint32_t count) {
    size_t isz = itype == 0 ? 1 : itype == 1 ? 2 : 4;
    uint32_t *o = malloc((size_t)count * sizeof *o + 4);
    if (!o) return NULL;
    if (isz == sizeof *o) {
        if (cpu_read(addr, o, isz * count)) return o;
        free(o);
        return NULL;
    }
    void *raw = malloc(isz * count + 4);
    if (!raw || !cpu_read(addr, raw, isz * count)) { free(raw); free(o); return NULL; }
    if (isz == 1) {
        const uint8_t *src = raw;
        for (uint32_t i = 0; i < count; i++) o[i] = src[i];
    } else {
        const uint16_t *src = raw;
        for (uint32_t i = 0; i < count; i++) o[i] = src[i];
    }
    free(raw); return o;
}

// The dynamic state the command buffer holds: each draw sets only what changed (the draw path set some 25 states a draw). Valid from the first draw of a submission until
// something else binds a graphics pipeline with static state (the masked stencil clear: vka_dyn_invalidate) or the submission ends; every graphics pipeline of the draws has
// the same dynamic states (vka_pso.c), so binding one keeps them, except a mesh pipeline, which has no topology or primitive restart (vka_draw resets DY.topo / DY.pr after one)
static struct { int valid, last_mesh; VkPipeline pipe; VkViewport vp; VkRect2D sc; uint32_t cull, ff, topo, dt, dw, dc, dbt, stt, dbe, rd, pr, sop[8], smask[6]; float db[3], bc[4], dbb[2]; } DY;
#define DY_SET(f, val, call) do { if (!DY.valid || !g_dyn_filter || !state_bits_equal(&DY.f, &(val), sizeof DY.f)) { memcpy(&DY.f, &(val), sizeof DY.f); call; } } while (0)
#define DY_SET1(f, val, call) do { uint32_t v_ = (val); if (!DY.valid || !g_dyn_filter || DY.f != v_) { DY.f = v_; call; } } while (0)
// After a graphics pipeline bind the depth, stencil and depth bias states are set again at the draw, whatever the filter remembers (the vertex input state is handled the same way,
// vin_bind). Vulkan keeps dynamic state across a bind of a pipeline that has it dynamic too, but Qualcomm's driver (Adreno 740, V@0676 / driver 0x802a4035) does not keep it
// there: Princess Peach: Showtime!'s shadow cascades (a 4096x2048 D32 pass of alpha-tested draws, then depth-only draws of a pipeline without a fragment shader) hung the
// GPU at the first such frame in every run when the depth-only pipeline's draws took the depth state the filter had skipped; set again after each bind, or with
// DM_VK_DYN_FILTER=0, it did not hang (docs/reference/rendering.md "Dynamic depth state lost at a pipeline bind on Qualcomm's driver"). Which of the states the driver
// drops is not known (each alone was not enough), so all of them; a few calls a pipeline change, on every driver
static void dy_forget_ds(void) {
    if (!VKA_ENV("DM_VK_DY_FORGET", V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY)) return;   // live; default only on Qualcomm's driver, where the loss was seen (not on PowerVR)
    DY.dt = DY.dw = DY.dc = DY.dbt = DY.stt = DY.dbe = ~0u;
    memset(DY.sop, 0xff, sizeof DY.sop); memset(DY.smask, 0xff, sizeof DY.smask); memset(DY.db, 0xff, sizeof DY.db); memset(DY.dbb, 0xff, sizeof DY.dbb);
}
// The index buffer the command buffer holds: bound again only when it changes (DM_VK_VB_FILTER), forgotten with the dynamic state
static struct { int valid; VkBuffer b; VkDeviceSize o; VkIndexType t; } IB;
static void ib_bind(VkBuffer b, VkDeviceSize o, VkIndexType t) {
    if (IB.valid && g_vb_filter && IB.b == b && IB.o == o && IB.t == t) return;
    vk.vkCmdBindIndexBuffer(g_cb, b, o, t); IB.valid = 1; IB.b = b; IB.o = o; IB.t = t;
}
static void inst_reset(void);
void vka_compute_push_invalidate(void) { g_pd[1].n = 0; }
void vka_dyn_invalidate(void) { g_vrs_cur.s = 0; DY.valid = 0; DY.last_mesh = 0; VB.valid = 0; VBC.valid = 0; IB.valid = 0; g_pd[0].n = g_pd[1].n = 0; inst_reset(); }
#define PT(i) do { if (g_prof) { uint64_t t_ = cntvct(); if ((i) > 0 && g_pt_ph == (i) - 1) g_pt[(i) > 0 ? (i) - 1 : 0] += t_ - g_pt_last; g_pt_last = t_; g_pt_ph = (i); } } while (0)
// ---------- Instanced runs (DM_VK_INSTANCE) ----------
// Donkey Kong Bananza draws many objects as runs of draws that repeat one mesh (the same pipeline, index range, base vertex and vertex streams) and differ only in where one
// 256-byte uniform block sits: the object's constants, read by the vertex shader and by the pixel shader through one binding each, moved by the same amount (a third of the
// level's draws, in runs of 32 on average). On an Adreno 740 (AYN Odin 2 Portal) every draw costs the GPU about 1-1.5 us however small, so such a run
// is drawn as one instanced draw: from its second draw on, the shaders are instanced variants (vka_spv_instance: the block read at data[i + d], d per instance
// from a uint vertex input at location 30, passed to the pixel shader as a flat input), the block is bound as a window from the run's first offset, and each further draw
// only writes its d into the run's table (an instance-rate vertex buffer) and raises the instance count of the run's indirect draw, in host-visible memory before the
// submission. A draw joins only when nothing was recorded since the run's last one (the encoder's call count): anything else closes the run and the draw is drawn alone.
// Variants are rewritten from the library's SPIR-V when a run first asks for them; a pair without both is never instanced. DM_VK_INSTANCE=1 turns the runs on (live; off by default)
uint64_t vka_enc_total(void); int vka_enc_on(void);
enum { INST_CAP = 256 };   // (the table's location and binding: g_iloc / g_ibind, inst_device_ok)
typedef struct { uint32_t binding, type; uint64_t a, b, c; } ikw;   // a write as compared: buffer, offset, range / sampler, view, layout
typedef struct {
    int valid; VkPipeline p; VkBuffer ib; VkDeviceSize io; VkIndexType it; uint32_t cnt; int32_t bv; uint64_t mark;
    uint32_t nw; ikw w[64]; uint64_t ad[64];
    uint32_t nb, na, used, zb; int zero; VkVertexInputBindingDescription2EXT b[33]; VkVertexInputAttributeDescription2EXT a[32]; uint64_t va[16], vs[16];
} isnap;
static isnap g_ia;   // the last direct indexed draw drawn alone that a run could start from
#define INST_NONE 0xffffffffu   // a vertex-only run's pixel write (none)
static struct { int open; isnap base; VkPipeline ipipe; uint32_t wv, wp; VkDeviceSize win_v, win_p; uint32_t *args, *table, n; uint64_t mark;
    // the fast join (inst_fast): the moved block's uniform slots and their addresses at the run's first draw, the state generation, the draw's own records
    int pool;   // the run's draws read the texture pool (its sets bound at the first draw)
    int fast, iv, ip; vka_range uv, up; uint32_t gen; uint64_t ibuf; int32_t prim, itype; int has_rt, has_sc; p_set_rt rt; p_scissor sc; } RUN;
static uint64_t g_inst_runs, g_inst_joined, g_inst_falls, g_inst_fast;
// Pipelines whose draws have formed a run, and which blocks moved: a later candidate draw of one starts a run at once instead of at the mesh's second draw
// (DM_VK_INSTANCE_FIRST, live, 1). One that nothing joins is a run of one instance: the same picture through the instanced variant (after asterwake-plus 605bed41)
static struct { VkPipeline p; uint32_t bv, bp; } g_il[256];
static int il_slot(VkPipeline p) { return (int)(((uint64_t)p * 0x9E3779B97F4A7C15ull) >> 56); }
static int g_cnt_join, g_cnt_prev;   // DM_VK_INSTANCE=2: this draw / the last one would have joined a run (counting only)
static int inst_snap(isnap *s, VkPipeline p, VkBuffer ib, VkDeviceSize io, VkIndexType it, const p_draw_idx *di, const vka_dstate *d) {
    if (g_w.n > 64) return s->valid = 0;
    s->p = p; s->ib = ib; s->io = io; s->it = it; s->cnt = (uint32_t)di->count; s->bv = di->base_vertex; s->nw = g_w.n;
    for (uint32_t i = 0; i < g_w.n; i++) {
        const VkWriteDescriptorSet *w = &g_w.w[i]; ikw *k = &s->w[i]; k->binding = w->dstBinding | w->dstArrayElement << 16; k->type = w->descriptorType;
        if (w->pBufferInfo) { k->a = (uint64_t)w->pBufferInfo->buffer; k->b = w->pBufferInfo->offset; k->c = w->pBufferInfo->range; }
        else if (w->pImageInfo) { k->a = (uint64_t)w->pImageInfo->sampler; k->b = (uint64_t)w->pImageInfo->imageView; k->c = w->pImageInfo->imageLayout; }
        else { k->a = w->pTexelBufferView ? (uint64_t)*w->pTexelBufferView : 0; k->b = k->c = 0; }
        s->ad[i] = g_w.ad[i];
    }
    s->nb = VI.nb; s->na = VI.na; s->used = VI.used; s->zb = VI.zb; s->zero = VI.zero;
    memcpy(s->b, VI.b, VI.nb * sizeof *VI.b); memcpy(s->a, VI.a, VI.na * sizeof *VI.a);
    for (int st = 0; st < 16; st++) { s->va[st] = VI.used >> st & 1 ? d->vbuf[st].address : 0; s->vs[st] = VI.used >> st & 1 ? d->vbuf[st].size : 0; }
    return s->valid = 1;
}
// The same draw as snapshot s apart from its descriptors: index range, base vertex, vertex input and streams
static int inst_same_draw(const isnap *s, VkBuffer ib, VkDeviceSize io, VkIndexType it, const p_draw_idx *di, const vka_dstate *d) {
    if (!s->valid || s->ib != ib || s->io != io || s->it != it || s->cnt != (uint32_t)di->count || s->bv != di->base_vertex) return 0;
    if (s->nb != VI.nb || s->na != VI.na || s->used != VI.used || s->zb != VI.zb || s->zero != VI.zero) return 0;
    if (memcmp(s->b, VI.b, VI.nb * sizeof *VI.b) || memcmp(s->a, VI.a, VI.na * sizeof *VI.a)) return 0;
    for (int st = 0; st < 16; st++) if (VI.used >> st & 1 && (s->va[st] != d->vbuf[st].address || s->vs[st] != d->vbuf[st].size)) return 0;
    return 1;
}
// DM_VK_INSTANCE=2 also counts multi-draw candidates (g_mdi_nb): another mesh than snapshot s, drawable from the same bindings by index and vertex offsets alone,
// that is the same index buffer and type at a multiple of the index size, the same vertex input layout, and every stream moved by the same whole number of vertices
// (guest addresses: one VkBuffer assumed, as the placed guest memory is coalesced)
static uint64_t g_mdi_nb;
static int inst_mdi_draw(const isnap *s, VkBuffer ib, VkDeviceSize io, VkIndexType it, const p_draw_idx *di, const vka_dstate *d) {
    if (!s->valid || s->ib != ib || s->it != it) return 0;
    VkDeviceSize isz = it == VK_INDEX_TYPE_UINT8 ? 1 : it == VK_INDEX_TYPE_UINT16 ? 2 : 4;
    if ((io > s->io ? io - s->io : s->io - io) % isz) return 0;
    if (s->nb != VI.nb || s->na != VI.na || s->used != VI.used || s->zb != VI.zb || s->zero != VI.zero) return 0;
    if (memcmp(s->b, VI.b, VI.nb * sizeof *VI.b) || memcmp(s->a, VI.a, VI.na * sizeof *VI.a)) return 0;
    int have = 0; int64_t vd = 0;
    for (int st = 0; st < 16; st++) if (VI.used >> st & 1) {
        int64_t dl = (int64_t)(d->vbuf[st].address - s->va[st]); uint32_t sd = d->stream[st].stride;
        if (!sd) { if (dl) return 0; continue; }
        if (dl % (int64_t)sd) return 0;
        if (have && dl / (int64_t)sd != vd) return 0;
        vd = dl / (int64_t)sd; have = 1;
    }
    return 1;
}
// g_w against snapshot s: 2 = the same but for one vertex uniform write and one pixel uniform write moved by the same amount (*wv, *wp, *delta); 0 = otherwise.
// With want_v / want_p given (a run's moved writes) only those may differ
static int inst_cmp(const isnap *s, uint32_t *wv, uint32_t *wp, int64_t *delta, int fixed) {
    if (g_w.n != s->nw) return 0;
    int nd = 0; uint32_t m[2] = {0, 0};
    for (uint32_t i = 0; i < g_w.n; i++) {
        const VkWriteDescriptorSet *w = &g_w.w[i]; const ikw *k = &s->w[i];
        if ((w->dstBinding | w->dstArrayElement << 16) != k->binding || w->descriptorType != k->type) return 0;
        uint64_t a, b, c;
        if (w->pBufferInfo) { a = (uint64_t)w->pBufferInfo->buffer; b = w->pBufferInfo->offset; c = w->pBufferInfo->range; }
        else if (w->pImageInfo) { a = (uint64_t)w->pImageInfo->sampler; b = (uint64_t)w->pImageInfo->imageView; c = w->pImageInfo->imageLayout; }
        else { a = w->pTexelBufferView ? (uint64_t)*w->pTexelBufferView : 0; b = c = 0; }
        if (a == k->a && b == k->b && c == k->c) continue;
        if (w->descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || a != k->a || c != k->c || nd == 2) return 0;
        m[nd++] = i;
    }
    if (nd == 0 && fixed) { *delta = 0; return 2; }   // the run's base again
    // DM_VK_INSTANCE_VONLY (live, 1): only the vertex stage's block moves and no block of the pixel shader does (depth draws, lit draws whose pixel shader reads no object
    // block): *wp = INST_NONE, the pixel shader stays the base one (after asterwake-plus 605bed41)
    if (nd == 1 && g_w.w[m[0]].dstBinding < DMSH_VK_STAGE_BINDINGS && VKA_ENV("DM_VK_INSTANCE_VONLY", 1)) {
        if (fixed && (m[0] != *wv || *wp != INST_NONE)) return 0;
        *wv = m[0]; *wp = INST_NONE; *delta = (int64_t)g_w.bi[m[0]].offset - (int64_t)s->w[m[0]].b; return 2;
    }
    if (nd != 2) return 0;
    uint32_t v = m[0], f = m[1];
    if (g_w.w[v].dstBinding >= DMSH_VK_STAGE_BINDINGS || g_w.w[f].dstBinding < DMSH_VK_STAGE_FS * DMSH_VK_STAGE_BINDINGS || g_w.w[f].dstBinding >= (DMSH_VK_STAGE_FS + 1) * DMSH_VK_STAGE_BINDINGS) return 0;
    int64_t dv = (int64_t)g_w.bi[v].offset - (int64_t)s->w[v].b, dp = (int64_t)g_w.bi[f].offset - (int64_t)s->w[f].b;
    if (dv != dp) return 0;
    if (fixed && (v != *wv || f != *wp)) return 0;
    *wv = v; *wp = f; *delta = dv; return 2;
}
// The instanced variant of shader s with the block at binding moved (NULL = none: the rewrite refused it)
static vka_shader *inst_variant_make(vka_shader *s, uint32_t binding);
// The frame path and the prewarm threads (instanced variants in the prewarm list: vka_inst_variant) share the cache, so one variant is made once
static pthread_mutex_t g_ivmu = PTHREAD_MUTEX_INITIALIZER;
static vka_shader *inst_variant(vka_shader *s, uint32_t binding) { pthread_mutex_lock(&g_ivmu); vka_shader *v = inst_variant_make(s, binding); pthread_mutex_unlock(&g_ivmu); return v; }
vka_shader *vka_inst_variant(vka_shader *s, uint32_t binding) { return VKA_ENV("DM_VK_INSTANCE", 0) == 1 && inst_device_ok() ? inst_variant(s, binding) : NULL; }
static vka_shader *inst_variant_make(vka_shader *s, uint32_t binding) {
    static struct { uint64_t key; uint32_t binding; vka_shader *v; } cache[128]; static int ncache;
    for (int i = 0; i < ncache; i++) if (cache[i].key == s->key && cache[i].binding == binding) return cache[i].v;
    if (ncache == 128) return NULL;
    vka_shader *v = NULL;
    {   // made from the library's SPIR-V (vka_spv_instance)
        VkShaderModule m = vka_shader_inst_module(s, binding, g_iloc);
        if (m && (v = calloc(1, sizeof *v))) {
            *v = *s; memset(v->mods, 0, sizeof v->mods); v->mods[DMSH_VK_MOD_BASE] = m; v->vin = v->fout = NULL; v->gs_claim = VK_NULL_HANDLE; v->key = s->key ^ VKA_INST_KEY_XOR; v->inst_bind = binding + 1;
            static _Atomic int nm; if (atomic_fetch_add(&nm, 1) < 32) VLOG("instanced runs: variant of %016llx (binding %u) made", (unsigned long long)s->key, binding);
        } else if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
    }
    cache[ncache].key = s->key; cache[ncache].binding = binding; cache[ncache++].v = v;
    return v;
}
static void inst_close(void) { RUN.open = 0; }
void vka_draw_run_break(void) { inst_close(); }
static void inst_reset(void) { RUN.open = 0; g_ia.valid = 0; }
void inst_reset_on_ub(void) { inst_reset(); }
// A draw that joins the open run without its walk: nothing but the run's two uniform slots was bound since the run's last draw, nothing was recorded, the same
// draw record, targets and scissor; the slots moved by one amount inside the windows. Every other draw takes the full path (which may still join)
// Compare only the bindings and views that are present. p_set_rt has padding around pointers.
static int rt_equal(const p_set_rt *a, const p_set_rt *b) {
    if (a->n != b->n || a->depth != b->depth || a->has_dview != b->has_dview) return 0;
    if (a->has_dview && memcmp(&a->dview, &b->dview, sizeof a->dview)) return 0;
    for (int i = 0; i < a->n && i < 8; i++) {
        if (a->color[i] != b->color[i] || a->has_cview[i] != b->has_cview[i]) return 0;
        if (a->has_cview[i] && memcmp(&a->cview[i], &b->cview[i], sizeof a->cview[i])) return 0;
    }
    return 1;
}
static int inst_fast(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw_idx *di) {
    if (d->bind_gen != RUN.gen) return 0;
    if (RUN.n >= INST_CAP) return 0;
    if (vka_enc_total() != RUN.mark) return 0;
    if (di->ind || di->mdi_cnt || di->ibuf != RUN.ibuf || di->count != (int32_t)RUN.base.cnt || di->base_vertex != RUN.base.bv || di->itype != RUN.itype || di->prim != RUN.prim
        || di->instances > 1 || di->base_instance || d->b.base_instance) return 0;
    for (int st = 0; st < VKA_NSTAGE; st++) { uint32_t allow = st == 0 ? 1u << RUN.iv : st == 1 && RUN.ip >= 0 ? 1u << RUN.ip : 0; /* NVN stages: 0 vertex, 1 fragment */ if (d->ubo_dirty[st] & ~allow) return 0; }
    if (has_rt != RUN.has_rt || (has_rt && !rt_equal(rt, &RUN.rt)) || has_sc != RUN.has_sc || (has_sc && memcmp(sc, &RUN.sc, sizeof *sc))) return 0;
    vka_range v = d->b.ubo[0][RUN.iv], f = RUN.ip >= 0 ? d->b.ubo[1][RUN.ip] : RUN.up;   // (a vertex-only run: no pixel slot)
    int64_t dv = (int64_t)v.addr - (int64_t)RUN.uv.addr, dp = RUN.ip >= 0 ? (int64_t)f.addr - (int64_t)RUN.up.addr : dv;
    if (dv != dp || dv < 0 || (dv & 15) || v.size != RUN.uv.size || f.size != RUN.up.size) return 0;
    if ((uint64_t)dv + RUN.base.w[RUN.wv].c > RUN.win_v || (RUN.wp != INST_NONE && (uint64_t)dv + RUN.base.w[RUN.wp].c > RUN.win_p)) return 0;
    RUN.table[RUN.n++] = (uint32_t)(dv / 16); RUN.args[1] = RUN.n;
    memset(d->ubo_dirty, 0, sizeof d->ubo_dirty);
    g_inst_joined++; g_inst_fast++; g_draws++;
    return 1;
}
// After a run's first draw or a full-path join: what inst_fast compares against
static void inst_fast_arm(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw_idx *di, int first) {
    if (first) {
        RUN.fast = 0; RUN.iv = RUN.ip = -1; int vonly = RUN.wp == INST_NONE;
        for (int i = 0; i < 16; i++) { if (RUN.iv < 0 && d->b.ubo[0][i].addr == g_w.ad[RUN.wv]) RUN.iv = i; if (!vonly && RUN.ip < 0 && d->b.ubo[1][i].addr == g_w.ad[RUN.wp]) RUN.ip = i; }
        if (RUN.iv < 0 || !g_w.ad[RUN.wv] || (!vonly && (RUN.ip < 0 || !g_w.ad[RUN.wp]))) {
            static int n; if (n++ < 3) { char b[600]; size_t o = 0; for (int i = 0; i < 16; i++) o += (size_t)snprintf(b + o, sizeof b - o, " %llx/%llx", (unsigned long long)d->b.ubo[0][i].addr, (unsigned long long)d->b.ubo[1][i].addr);
                VLOG("fast join not armed: moved addresses %llx %llx (writes %u %u), slots vs/fs:%s", (unsigned long long)g_w.ad[RUN.wv], vonly ? 0ull : (unsigned long long)g_w.ad[RUN.wp], RUN.wv, RUN.wp, b); }
            return; }
        RUN.uv = d->b.ubo[0][RUN.iv]; RUN.up = vonly ? (vka_range){0} : d->b.ubo[1][RUN.ip];
        RUN.ibuf = di->ibuf; RUN.prim = di->prim; RUN.itype = di->itype;
        RUN.has_rt = has_rt; if (has_rt) RUN.rt = *rt; RUN.has_sc = has_sc; if (has_sc) RUN.sc = *sc;
        RUN.fast = VKA_ENV("DM_VK_INSTANCE_FAST", 1) != 0;
    }
    RUN.gen = d->bind_gen; memset(d->ubo_dirty, 0, sizeof d->ubo_dirty);
}
// The index buffer of a direct indexed draw as the draw would bind it; 0 = not one a run can take
static int inst_ib(const p_draw_idx *di, VkBuffer *ib, VkDeviceSize *io, VkIndexType *it) {
    *it = di->itype == 0 ? VK_INDEX_TYPE_UINT8 : di->itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    size_t isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
    if (*it == VK_INDEX_TYPE_UINT8 && !V.idx8) return 0;
    return di->count > 0 && vka_gpu_addr(di->ibuf, isz * (uint64_t)di->count, ib, io) && !(*io % isz);
}
typedef struct { uint64_t pt[9], ps[6], pi[5], n, tot; } dprof;
static void dprof_take(dprof *last, dprof *d) {   // the timed draws since the reader's last reading
    dprof c; memcpy(c.pt, g_pt, sizeof c.pt); memcpy(c.ps, g_ps, sizeof c.ps); memcpy(c.pi, g_pi, sizeof c.pi); c.n = g_pt_n; c.tot = g_pt_tot;
    for (int i = 0; i < 9; i++) d->pt[i] = c.pt[i] - last->pt[i];
    for (int i = 0; i < 6; i++) d->ps[i] = c.ps[i] - last->ps[i];
    for (int i = 0; i < 5; i++) d->pi[i] = c.pi[i] - last->pi[i];
    d->n = c.n - last->n; d->tot = c.tot - last->tot; *last = c;
}
static double tick_us(void) { uint64_t f; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f)); return 1e6 / (double)f; }
static const char *g_pt_nm[8] = {"resolve", "layout", "images+pass+key", "vertex input", "pipeline", "sets", "vertex buffers+dynamic", "draw"};
void vka_draw_prof(char *b, size_t n, double draws) {
    if (g_inst_on == 2 && draws > 0) {   // the counting mode's result: draw calls a run would save (a chain of N draws: the first alone, then one indirect draw)
        VLOG("instanced runs (count only): %llu draws in %llu chains could be runs, %.1f%% of %.0f draws; %.1f%% fewer draw calls", (unsigned long long)(g_inst_joined + 2 * g_inst_runs),
             (unsigned long long)g_inst_runs, 100.0 * (double)(g_inst_joined + 2 * g_inst_runs) / draws, draws, 100.0 * (double)g_inst_joined / draws);
        VLOG("multi-draw candidates (count only): %llu draws (%.1f%% of %.0f) could join the draw before as another mesh: the same pipeline and descriptors but the moved "
             "object block, index and vertex offsets alone", (unsigned long long)g_mdi_nb, 100.0 * (double)g_mdi_nb / draws, draws);
        g_inst_runs = g_inst_joined = 0; g_mdi_nb = 0;
    }
    static dprof last; dprof d; dprof_take(&last, &d);
    if (!g_prof_all || draws <= 0 || !d.n) { if (n) b[0] = 0; return; }
    double us = tick_us() / (double)d.n;
    const char **nm = g_pt_nm;
    size_t o = 0; for (int i = 0; i < 8 && o < n; i++) o += snprintf(b + o, n - o, "%s%s %.2f", i ? ", " : "", nm[i], d.pt[i] * us);
    if (o < n) o += snprintf(b + o, n - o, "; pushes %.0f%% skipped as the last one", g_pd_skip + g_pd_push ? 100.0 * g_pd_skip / (double)(g_pd_skip + g_pd_push) : 0.0);
    g_pd_skip = g_pd_push = 0;
    if (o < n) o += snprintf(b + o, n - o, "; sets: walk %.2f, writes %.2f (driver segments %.2f, %.1f images %.2f), push %.2f", d.ps[0] * us, d.ps[1] * us, d.ps[3] * us, d.ps[5] / (double)d.n, d.ps[4] * us, d.ps[2] * us);
    if (g_inst_on == 1 && o < n) o += snprintf(b + o, n - o, "; instanced runs %llu (%.1f draws joined each, %.0f%% of them without the walk), %llu fell back to single draws",
                                          (unsigned long long)g_inst_runs, g_inst_runs ? (double)g_inst_joined / (double)g_inst_runs : 0.0,
                                          g_inst_joined ? 100.0 * (double)g_inst_fast / (double)g_inst_joined : 0.0, (unsigned long long)g_inst_falls);
    g_inst_runs = g_inst_joined = g_inst_fast = g_inst_falls = 0;
}

// ---------- PowerVR: geometry shader bypass for culling / index compaction (DM_VK_GS_BYPASS) ----------
// On the PowerVR D-Series (Pixel 10, DXT-48-1536) the geometry stage itself costs about 8x a vertex-only draw (1 M triangles:
// 26.7 ms against 3.3, an empty pass-through geometry shader). Donkey Kong Bananza draws its terrain through one: each chunk's depth
// prepass (direct, indexed) runs 5d537f7630ec3671, which culls triangles and compacts the survivors' indices into memory, adding their
// count to the chunk's indirect record (its first storage buffer); the colour pass then draws each chunk indirectly from that record.
// Here the prepass draws without the geometry shader (every triangle; the tile renderer's hidden surface removal does the culling)
// and remembers the chunk's own index buffer by its record's address; the colour pass's indirect draw from that record draws those
// indices directly. Measured on the Pixel 10 (shim prototype, same scene A/B): 121-128 -> 64-65 ms a frame looking down the mining
// tunnel, and the jagged / fern-like wall artifacts of the compaction path are gone. Default on for Imagination's driver.
static int gsbp_on(void) {
    static int on = -1;
    if (on < 0) {
        on = VKA_ENV("DM_VK_GS_BYPASS", V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY) != 0;
        VLOG("geometry shader bypass (culling / compaction geometry shaders drawn without it, their indirect partners from the full indices): %s",
             on ? "on (DM_VK_GS_BYPASS=0: off)" : "off (DM_VK_GS_BYPASS=1: on)");
    }
    return on;
}
static int gsbp_shader(const vka_shader *s) { return s && s->key == 0x5d537f7630ec3671ull; }   // DKB's terrain culling shader (geo_mesh.tsv)
typedef struct { uint64_t key, frame, ibuf; int32_t count, base_vertex, inst; uint8_t itype; } gsbp_rec;
enum { GSBP_N = 4096 };
static gsbp_rec g_gsbp[GSBP_N];
static uint64_t g_gsbp_noted, g_gsbp_drawn, g_gsbp_missed;
static gsbp_rec *gsbp_slot(uint64_t key, int add) {
    uint32_t h = (uint32_t)((key >> 6) * 0x9E3779B1u) & (GSBP_N - 1);
    for (int i = 0; i < 32; i++, h = (h + 1) & (GSBP_N - 1)) {
        if (g_gsbp[h].key == key) return &g_gsbp[h];
        if (!g_gsbp[h].key) return add ? &g_gsbp[h] : NULL;
    }
    if (!add) return NULL;
    return &g_gsbp[(uint32_t)((key >> 6) * 0x9E3779B1u) & (GSBP_N - 1)];   // full run: the oldest guess is overwritten
}
// The chunk's record: the geometry shader's first writable storage buffer (its count word is what the indirect draw reads)
static int gsbp_record(const vka_dstate *d, const vka_shader *s, uint64_t *key) {
    static vka_res r[64]; char why[64]; int pool = 0;
    int n = vka_walk(&d->b, 2, s->e, s->b, s->lib->h->ssbo_align, V.sb_align, rd_cb, NULL, r, 64, &pool, why, sizeof why);
    int best = -1;
    for (int i = 0; i < n; i++)
        if (r[i].what == VKA_R_BUF && r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && (r[i].flags & DMSH_VK_BF_RW) && r[i].addr && (best < 0 || r[i].binding < r[best].binding)) best = i;
    if (best < 0) return 0;
    *key = r[best].addr & ~63ull;
    return 1;
}
// A generation instead of a frame number: it moves on at the first prepass draw after colour-pass draws, so only the latest prepass
// counts (a chunk it culled whole keeps its record's count 0 and draws nothing, as before); the replay worker is the only caller
static uint64_t g_gsbp_gen = 1; static int g_gsbp_colour;
static void gsbp_note(uint64_t key, const p_draw_idx *di) {
    if (g_gsbp_colour) { g_gsbp_gen++; g_gsbp_colour = 0; }
    gsbp_rec *e = gsbp_slot(key, 1);
    *e = (gsbp_rec){key, g_gsbp_gen, di->ibuf, di->count, di->base_vertex, di->instances > 0 ? di->instances : 1, (uint8_t)di->itype};
    g_gsbp_noted++;
}
static const gsbp_rec *gsbp_find(uint64_t ind) {
    g_gsbp_colour = 1;
    const gsbp_rec *e = gsbp_slot(ind & ~63ull, 0);
    if (!e || e->frame != g_gsbp_gen) { g_gsbp_missed++; return NULL; }
    g_gsbp_drawn++;
    if ((g_gsbp_drawn & 0xffff) == 1) VLOG("geometry shader bypass: %llu prepass draws, %llu indirect draws from their indices, %llu without a prepass this frame (drawn from their record)",
                                           (unsigned long long)g_gsbp_noted, (unsigned long long)g_gsbp_drawn, (unsigned long long)g_gsbp_missed);
    return e;
}

// The pace line's view of the draw path (vka_perf.c pace_tick, on the recording thread): the timed draws' mean per draw (us) and by phase, and the shortcuts' shares.
// *draw_us: the mean whole time of a draw (0: none timed)
void vka_draw_pace(char *b, size_t n, double *draw_us) {
    static dprof last; static uint64_t vk0, vb0, vk1, vb1, dh0, dm0, ds0, eoh0, eom0;
    dprof d; dprof_take(&last, &d);
    uint64_t vk = g_vin_kept - vk0, vb = g_vin_built - vb0, bk = g_vb_kept - vk1, bb = g_vb_bound - vb1, dh = g_dm_hit - dh0, dm = g_dm_miss - dm0, ds = g_dm_stamp - ds0;
    uint64_t eoh = g_eo_hits - eoh0, eom = g_eo_miss - eom0;
    vk0 = g_vin_kept; vb0 = g_vin_built; vk1 = g_vb_kept; vb1 = g_vb_bound; dh0 = g_dm_hit; dm0 = g_dm_miss; ds0 = g_dm_stamp;
    eoh0 = g_eo_hits; eom0 = g_eo_miss;
    *draw_us = 0; if (n) b[0] = 0;
    size_t o = 0;
    if (d.n) {
        double us = tick_us() / (double)d.n; *draw_us = d.tot * us;
        o += (size_t)snprintf(b + o, n - o, "draw path %.2f us a draw (1 in %d timed:", d.tot * us, g_prof_all ? 1 : g_prof_every);
        for (int i = 0; i < 8 && o < n; i++) o += (size_t)snprintf(b + o, n - o, " %s %.2f%s", g_pt_nm[i], d.pt[i] * us, i < 7 ? "," : "");
        if (o < n) o += (size_t)snprintf(b + o, n - o, "; sets: walk %.2f, writes %.2f (%.1f images %.2f, driver segments %.2f), push %.2f)", d.ps[0] * us, d.ps[1] * us, d.ps[5] / (double)d.n, d.ps[4] * us, d.ps[3] * us, d.ps[2] * us);
        if (o < n) o += (size_t)snprintf(b + o, n - o, " (images+pass+key: walk %.2f, early-out scan %.2f, checks %.2f, pass %.2f, key %.2f)", d.pi[0] * us, d.pi[1] * us, d.pi[2] * us, d.pi[3] * us, d.pi[4] * us);
        static uint64_t dr0_; uint64_t ndr_ = g_draws - dr0_; dr0_ = g_draws;
        static unsigned long long rs0_, rl0_, rc0_, rf0_, ro0_, rn0_; unsigned long long rs_, rl_, rc_, rf_, ro_, rn_; int ngw_;   // the fast path's hit rate since the last reading (vka_tex_gw_stats)
        vka_tex_gw_stats(&rs_, &rl_, &rc_, &rf_, &ngw_); vka_tex_gw_stats2(&ro_, &rn_);
        unsigned long long drs_ = rs_ - rs0_, drl_ = rl_ - rl0_, drc_ = rc_ - rc0_, drtot_ = drs_ + drl_ + drc_;
        if (o < n) o += (size_t)snprintf(b + o, n - o, "; gw reads: %.1f a draw (%.0f%% without the lock and the scan, %.1f tries fell back, %d pending writes at most; of the rest %.0f%% overlapped a pending write)",
                                          ndr_ ? (double)drtot_ / (double)ndr_ : 0.0,
                                          drtot_ ? 100.0 * (double)drs_ / (double)drtot_ : 0.0,
                                          ndr_ ? (double)(rf_ - rf0_) / (double)ndr_ : 0.0, ngw_,
                                          ro_ + rn_ > ro0_ + rn0_ ? 100.0 * (double)(ro_ - ro0_) / (double)(ro_ + rn_ - ro0_ - rn0_) : 0.0);
        rs0_ = rs_; rl0_ = rl_; rc0_ = rc_; rf0_ = rf_; ro0_ = ro_; rn0_ = rn_;
    }
    if (o < n) o += (size_t)snprintf(b + o, n - o, "%svertex input kept %.0f %% (DM_VK_VIN_SKIP), vertex buffers kept %.0f %%, driver segments %.0f %% by their inputs (DM_VK_DRV_STAMP) of %.0f %% bound again",
                                      o ? "; " : "", vk + vb ? 100.0 * vk / (double)(vk + vb) : 0.0, bk + bb ? 100.0 * bk / (double)(bk + bb) : 0.0, dh ? 100.0 * ds / (double)dh : 0.0, dh + dm ? 100.0 * dh / (double)(dh + dm) : 0.0);
    { static uint64_t s0, r0, i0, j0; uint64_t vs = g_vin_set - s0, vr = g_vin_set_rb - r0, ib_ = g_ib_binds - i0, is = g_ib_same - j0; s0 = g_vin_set; r0 = g_vin_set_rb; i0 = g_ib_binds; j0 = g_ib_same;
      if (vk + vb && o < n) o += (size_t)snprintf(b + o, n - o, "; vertex input set at %.0f %% of the draws, %.0f %% only for a pipeline bind (DM_VK_VIN_REBIND=%d); index buffer bound at %.0f %%, %.0f %% into the bound buffer (DM_VK_IB_FIRST=%d)",
                                                  100.0 * vs / (double)(vk + vb), 100.0 * vr / (double)(vk + vb), VKA_ENV("DM_VK_VIN_REBIND", 1), 100.0 * ib_ / (double)(vk + vb), 100.0 * is / (double)(vk + vb), VKA_ENV("DM_VK_IB_FIRST", 0)); }
    if ((eoh || eom) && o < n)
        o += (size_t)snprintf(b + o, n - o, "; early-out %.1f%% (%llu/%llu)", 100.0 * (double)eoh / (double)(eoh + eom), (unsigned long long)eoh, (unsigned long long)(eoh + eom));
        { static uint64_t h0, m0; uint64_t h = g_wc_hit - h0, m = g_wc_miss - m0; h0 = g_wc_hit; m0 = g_wc_miss;
          if (h + m && o < n) o += (size_t)snprintf(b + o, n - o, "; stage walks kept %.1f%% (DM_VK_WALK_CACHE)", 100.0 * (double)h / (double)(h + m)); }
}
#include "vka_memu_draw.inc"
static void draw_body(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di);
// A draw, timed when it is DM_VK_PROF's (every draw) or the pace line's sample (one in DM_VK_PACE_PROF, default 16: ten counter reads in a timed draw, none in the others)
// DM_VK_SHADER_STATS=1 (live): draws and vertices per vertex / pixel / geometry shader triple, the top ones logged every 2 s as per-second rates ("shader stats"),
// to find which shaders a slow scene spends its GPU time on. Joined draws of an instanced run (the fast path) count under the run's shaders.
// DM_VK_SKIP_FS=<fragment key>[,...] (live, up to 8): drops all draws of those pixel shaders, to measure their GPU cost; the picture is wrong
typedef struct { uint64_t vs, fs, gs; double draws, verts, joined, ind, inst; } ss_ent;
static ss_ent g_ss[4096]; static int g_ss_n, g_ss_last = -1; static uint64_t g_ss_t0, g_ss_tick;
static uint64_t ss_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static int ss_cmp(const void *a, const void *b) { double x = ((const ss_ent *)a)->verts, y = ((const ss_ent *)b)->verts; return x < y ? 1 : x > y ? -1 : 0; }
static void ss_dump(void) {
    double sec = (double)(ss_now() - g_ss_t0) / 1e9, tv = 0, td = 0; if (sec <= 0) return;
    static ss_ent tmp[4096]; int n = 0;
    for (int i = 0; i < 4096; i++) if (g_ss[i].vs) { tmp[n++] = g_ss[i]; tv += g_ss[i].verts; td += g_ss[i].draws; }
    qsort(tmp, (size_t)n, sizeof *tmp, ss_cmp);
    VLOG("shader stats: %d shader sets, %.0f draws/s, %.1f M vertices/s; top by vertices (draws/s, M vertices/s, vertices a draw, joined runs %%, indirect %%, instances a draw):", n, td / sec, tv / sec / 1e6);
    for (int i = 0; i < n && i < 14; i++) {
        ss_ent *e = &tmp[i];
        VLOG("shader stats: vs %016llx fs %016llx%s: %.0f, %.2f, %.0f, %.0f%%, %.0f%%, %.1f", (unsigned long long)e->vs, (unsigned long long)e->fs, e->gs ? " +gs" : "",
             e->draws / sec, e->verts / sec / 1e6, e->draws ? e->verts / e->draws : 0, e->draws ? 100 * e->joined / e->draws : 0,
             e->draws ? 100 * e->ind / e->draws : 0, e->draws ? e->inst / e->draws : 0);
        if (e->gs) VLOG("shader stats:   (geometry shader %016llx)", (unsigned long long)e->gs);
    }
    memset(g_ss, 0, sizeof g_ss); g_ss_n = 0; g_ss_last = -1; g_ss_t0 = ss_now();
}
static int ss_slot(uint64_t vs, uint64_t fs, uint64_t gs) {
    uint64_t h = (vs * 0x9E3779B97F4A7C15ull) ^ (fs * 0xC2B2AE3D27D4EB4Full) ^ gs; unsigned i = (unsigned)(h >> 52) & 4095;
    for (int k = 0; k < 4096; k++, i = (i + 1) & 4095) {
        if (!g_ss[i].vs) { if (g_ss_n > 3500) return -1; g_ss[i].vs = vs; g_ss[i].fs = fs; g_ss[i].gs = gs; g_ss_n++; return (int)i; }
        if (g_ss[i].vs == vs && g_ss[i].fs == fs && g_ss[i].gs == gs) return (int)i;
    }
    return -1;
}
static void ss_tick(void) { if (!g_ss_t0) g_ss_t0 = ss_now(); if (!(++g_ss_tick & 4095) && ss_now() - g_ss_t0 > 2000000000ull) ss_dump(); }
static int g_ndsr_seen;   // (ndsr_bypass below: 1 once the NDSR bypass ran; read by DM_VK_SMAA_SKIP)
static int skip_fs(uint64_t fs) {
    static _Thread_local uint32_t gen = ~0u; static _Thread_local uint64_t keys[8]; static _Thread_local int nk;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { gen = g; nk = 0; const char *e = VKA_ENV_STR("DM_VK_SKIP_FS"); while (e && *e && nk < 8) { char *end; uint64_t k = strtoull(e, &end, 16); if (end == e) break; keys[nk++] = k; e = *end ? end + 1 : end; } }
    for (int i = 0; i < nk; i++) if (keys[i] == fs) return 1;
    return 0;
}
// DM_VK_BIND_LOG=<hex key>[,…] (live): whether a or b (0: none) is one of its keys. The keys are parsed when a switch changes (vka_env_gen, as skip_fs), not read
// with getenv at every draw and dispatch: that walk of the environment was 5.6 % of the replay thread's CPU in a game of ~4,000 draws a frame with the switch unset
// A new value of the switch (a live `env` line in the game) starts the count of logged draws and dispatches again (g_bind_log_epoch): set it where the scene is, not
// only at the start. DM_VK_BIND_LOG_N=<n> (default 12, up to 400) draws and as many dispatches per value.
static _Atomic uint32_t g_bind_log_epoch;
static int bind_log_take(_Atomic int *nb, uint32_t *ep) {   // one more record under the current value?
    uint32_t e = atomic_load_explicit(&g_bind_log_epoch, memory_order_relaxed);
    if (*ep != e) { *ep = e; atomic_store(nb, 0); }
    int lim = VKA_ENV("DM_VK_BIND_LOG_N", 12); if (lim < 1) lim = 1; if (lim > 400) lim = 400;
    return atomic_fetch_add(nb, 1) < lim;
}
static int bind_log_hit(uint64_t a, uint64_t b) {
    static _Thread_local uint32_t gen = ~0u; static _Thread_local uint64_t keys[64]; static _Thread_local int nk; static _Thread_local char last[512];
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { gen = g; nk = 0; const char *v = VKA_ENV_STR("DM_VK_BIND_LOG");
        if (strncmp(v ? v : "", last, sizeof last - 1)) { snprintf(last, sizeof last, "%s", v ? v : ""); atomic_fetch_add(&g_bind_log_epoch, 1); }
        for (const char *q = v; q && *q && nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[nk++] = k; q = *e == ',' ? e + 1 : e; } }
    for (int i = 0; i < nk; i++) if ((a && keys[i] == a) || (b && keys[i] == b)) return 1;
    return nk ? 0 : -1;  // no filter, trace volumes and scalar textures
}

// Compare registered volume and scalar textures across consecutive replay
// frames. A descriptor can be rebound without changing its texture ID.
// Include all texture shapes for explicitly selected stages.
static void trace_bindings(vka_shader *const *sh, int compute, int selected) {
    int count = VKA_ENV("DM_VK_BIND_FRAMES", 0);
    if (count <= 0) return;
    uint64_t frame = vka_exec_frame();
    int from = VKA_ENV("DM_VK_BIND_FROM", 0);
    if (from < 0 || frame < (uint64_t)from || frame - from >= (uint64_t)count) return;
    typedef struct { uint64_t key, serial; int stage, binding, elem, tid, what; } observation;
    static observation seen[128];
    static uint64_t last = UINT64_MAX;
    static unsigned n;
    if (frame != last) {
        last = frame;
        n = 0;
        VLOG("texture trace frame %llu", (unsigned long long)frame);
    }
    if (!selected || n > 128) return;
    for (int st = compute ? 5 : 0; st < (compute ? 6 : VKA_NSTAGE); st++) {
        if (!sh[st]) continue;
        for (int i = 0; i < g_wk.n[st]; i++) {
            const vka_res *x = &g_wk.r[st][i];
            if (x->what != VKA_R_TEX && x->what != VKA_R_IMG) continue;
            uint32_t shape[3] = {0};
            int all = selected > 0 || (x->dim & DMSH_VK_DIM_MASK) == 2;
            uint64_t serial = vka_tex_trace_id(x->tid, all, shape);
            if (!serial && !all) continue;
            observation obs = {sh[st]->key, serial, st, x->binding, x->elem, x->tid, x->what};
            unsigned j = 0;
            for (; j < n; j++) {
                const observation *v = &seen[j];
                if (v->key == obs.key && v->serial == serial && v->stage == st && v->binding == obs.binding &&
                    v->elem == obs.elem && v->tid == obs.tid && v->what == obs.what) break;
            }
            if (j < n) continue;
            if (n == 128) {
                VLOG("texture trace frame %llu truncated", (unsigned long long)frame);
                n++;
                return;
            }
            seen[n++] = obs;
            VLOG("texture trace frame %llu stage %d shader %016llx binding %u[%u] %s tid %d serial %llu %ux%ux%u",
                 (unsigned long long)frame, st, (unsigned long long)obs.key, x->binding, x->elem,
                 x->what == VKA_R_IMG ? "storage" : "sampled", x->tid, (unsigned long long)serial, shape[0], shape[1], shape[2]);
        }
    }
}

// DM_VK_BISECT=<stage>:<mask hex>:<value hex> (live): drops the draws (stages 0-4) or dispatches (stage 5) whose shader of that stage has
// key & mask == value; a draw without a shader in that stage is kept, and so is one with a geometry shader unless the stage is 2. To find a shader by halving: mask 0 drops every draw that has the stage at all
static int bisect_drop(vka_shader *const *sh) {
    static _Thread_local uint32_t gen = ~0u; static _Thread_local int stage = -1; static _Thread_local uint64_t mask, val; static _Atomic unsigned long long n;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { gen = g; stage = -1; const char *e = VKA_ENV_STR("DM_VK_BISECT"); unsigned long long m = 0, v = 0; int st = -1;
        if (e && sscanf(e, "%d:%llx:%llx", &st, &m, &v) == 3 && st >= 0 && st < VKA_NSTAGE) { stage = st; mask = m; val = v; VLOG("bisect: dropping stage %d shaders with key & %llx == %llx", st, m, v); } }
    if (stage < 0 || !sh[stage]) return 0;
    uint64_t key = sh[stage]->key;
    if ((key & mask) != val) return 0;
    if (stage != 2 && stage < 5 && sh[2]) return 0;   // a draw with a geometry shader is dropped only by a geometry stage bisect
    if (atomic_fetch_add(&n, 1) % 100000 == 0) VLOG("bisect: dropped %llu so far (last %016llx)", (unsigned long long)n + 1, (unsigned long long)key);
    return 1;
}

// DM_VK_IND_PEEK=1 (diagnostic, live): each indirect draw's arguments as guest memory holds them while the draw is recorded (what the GPU wrote last: the previous frame's
// values for arguments the game's compute writes every frame), with the draw's shaders. The first DM_VK_IND_PEEK_LINES (200) lines, and up to 200 more for arguments that
// would draw more than 50 M vertices or 1 M instances (a GPU timeout: Orbitals' first gameplay frames, "gpu timeout" in the kernel log, no shader of its own to blame)
// =2: such a draw is also skipped (returns 1), to tell whether those draws are what the GPU times out on
// =4: what the GPU reads instead of what the CPU sees while recording: each render pass begins a part of its own (vka_part_split), the indirect draws of a part are queued
// here, and before the part goes to the GPU the earlier parts are waited for and the arguments read (vka_ind_check, from vka_exec.c): those that would draw more than
// 50 M vertices or 1 M instances are logged and their instance count set to 0, to show which draws time the GPU out and what they read (slow: a wait for each such part)
// The dispatches' writable storage buffers and buffer textures are kept in a ring (ind_note_dispatch), so a line can name the last ones whose bindings cover the arguments
enum { INDQ = 4096, INDW = 8192 };
static struct { uint64_t a, vs, ps; uint8_t indexed; } g_indq[INDQ]; static int g_nindq;   // (the replay thread)
// With each entry the dispatch's buffer textures (read or written: their IDs), so the line can show what the writer read (ind_inputs)
static struct { uint64_t key, lo, hi, frame; int tid[8]; } g_indw[INDW]; static unsigned g_nindw;
int vka_ind_split(void) { return VKA_ENV("DM_VK_IND_PEEK", 0) == 4; }
static void ind_note_dispatch(uint64_t key, const vka_res *r, int n) {
    if (!vka_ind_split()) return;
    uint64_t vka_frame(void);
    int tids[8] = {0}, nt = 0;
    for (int i = 0; i < n && nt < 8; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_TBUF || r[i].what == VKA_R_IMG) && r[i].tid && vka_tex_id_is_buffer(r[i].tid)) tids[nt++] = r[i].tid;
    for (int i = 0; i < n; i++) {
        uint64_t lo = 0, hi = 0;
        if (!(r[i].flags & DMSH_VK_BF_RW)) continue;
        if (r[i].what == VKA_R_BUF) { lo = r[i].addr; hi = lo + (r[i].size ? r[i].size : 0x10000); }
        else if ((r[i].what == VKA_R_TBUF || r[i].what == VKA_R_IMG) && r[i].tid) { uint32_t el; int fm; if (!vka_tex_id_buffer(r[i].tid, &lo, &el, &fm)) continue; hi = lo + (uint64_t)el * 16; }
        else continue;
        unsigned k = g_nindw++ % INDW; g_indw[k].key = key; g_indw[k].lo = lo; g_indw[k].hi = hi; g_indw[k].frame = vka_frame(); memcpy(g_indw[k].tid, tids, sizeof tids);
    }
}
// The buffer textures of the last dispatch that may have written a: each one's address, its words when it has at most 40, else those over 1,000,000 (at most 8, with their
// index), as the memory holds them now (the GPU work before is done)
static void ind_inputs(uint64_t a) {
    unsigned have = g_nindw < INDW ? g_nindw : INDW;
    for (unsigned j = 1; j <= have; j++) {
        unsigned k = (g_nindw - j) % INDW;
        if (a < g_indw[k].lo || a >= g_indw[k].hi) continue;
        for (int t = 0; t < 8 && g_indw[k].tid[t]; t++) {
            uint64_t ba; uint32_t el; int fm; if (!vka_tex_id_buffer(g_indw[k].tid[t], &ba, &el, &fm)) continue;
            const volatile uint32_t *w = (const volatile uint32_t *)(uintptr_t)ba; char o[700]; size_t u = 0; int m = 0;
            for (uint32_t e = 0; e < el && u < sizeof o - 40; e++) {
                uint32_t v = w[e];
                if (el <= 80) u += (size_t)snprintf(o + u, sizeof o - u, "%s%x", e ? " " : "", v);
                else if (v && m++ < 24) u += (size_t)snprintf(o + u, sizeof o - u, "%s[%u] %x", m > 1 ? ", " : "", e, v);
            }
            if (!u) snprintf(o, sizeof o, "all zero");
            VRED("ind check: its writer %016llx's buffer texture ID %d at %#llx, %u elements, format %#x: %s", (unsigned long long)g_indw[k].key, g_indw[k].tid[t], (unsigned long long)ba, el, fm, o);
        }
        return;
    }
}
static void ind_writers(uint64_t a, char *o, size_t n) {
    size_t u = 0; int m = 0; o[0] = 0;
    unsigned have = g_nindw < INDW ? g_nindw : INDW;
    for (unsigned j = 1; j <= have && m < 4; j++) {
        unsigned k = (g_nindw - j) % INDW;
        if (a < g_indw[k].lo || a >= g_indw[k].hi) continue;
        u += (size_t)snprintf(o + u, u < n ? n - u : 0, "%s%016llx (frame %llu, %#llx+%#llx)", m ? ", " : "", (unsigned long long)g_indw[k].key, (unsigned long long)g_indw[k].frame,
                              (unsigned long long)g_indw[k].lo, (unsigned long long)(g_indw[k].hi - g_indw[k].lo));
        if (u >= n) break;
        m++;
    }
    if (!m) snprintf(o, n, "none of the last %u writable bindings of dispatches covers it", have);
}
void vka_ind_check(void) {
    if (!g_nindq) return;
    vka_enc_sync(); vka_queue_idle();   // the parts before this one, done: compute does not run inside a pass, so the arguments are what the GPU will read
    static _Atomic int lines; uint64_t vka_frame(void);
    for (int i = 0; i < g_nindq; i++) {
        volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)g_indq[i].a; uint32_t cnt = w[0], inst = w[1];
        if (!((uint64_t)cnt * inst > 50000000ull || inst > 1000000u)) continue;
        if (atomic_fetch_add(&lines, 1) < 200) {
            char wr[400]; ind_writers(g_indq[i].a, wr, sizeof wr);
            VRED("ind check: frame %llu %s indirect at %#llx: count %u instances %u first %u %u, as the GPU will read it; vs %016llx ps %016llx: instance count set to 0; "
                 "words before it %08x %08x %08x %08x %08x; dispatches that may have written it, last first: %s",
                 (unsigned long long)vka_frame(), g_indq[i].indexed ? "indexed" : "plain", (unsigned long long)g_indq[i].a, cnt, inst, w[2], w[3],
                 (unsigned long long)g_indq[i].vs, (unsigned long long)g_indq[i].ps, w[-5], w[-4], w[-3], w[-2], w[-1], wr);
            if (atomic_load(&lines) <= 6) ind_inputs(g_indq[i].a);
        }
        w[1] = 0;
    }
    g_nindq = 0;
}
static int ind_peek(vka_shader *const *sh, uint64_t ind, uint64_t mdi, uint32_t mdi_n, uint32_t mdi_st, int indexed) {
    int mode = (int)VKA_ENV("DM_VK_IND_PEEK", 0);
    if (!mode || !ind) return 0;
    if (mode == 4) { if (g_nindq < INDQ) g_indq[g_nindq++] = (typeof(g_indq[0])){ind, sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, (uint8_t)indexed}; return 0; }
    static _Atomic int lines, big_lines;
    const volatile uint32_t *w = (const volatile uint32_t *)(uintptr_t)ind;
    uint32_t cnt = w[0], inst = w[1], n = mdi_n && mdi ? *(const volatile uint32_t *)(uintptr_t)mdi : 1;
    int big = (uint64_t)cnt * inst > 50000000ull || inst > 1000000u || (mdi_n && n > mdi_n);
    if (big && mode == 3) { void vka_capture_trigger(void); vka_capture_trigger(); }   // =3: an @seconds DM_NVN_CAPTURE takes the next frame (vka_capture.c)
    if (big ? atomic_fetch_add(&big_lines, 1) < 200 : atomic_fetch_add(&lines, 1) < VKA_ENV("DM_VK_IND_PEEK_LINES", 200)) {
        uint64_t vka_frame(void);
        VLOG("%sind peek: frame %llu %s indirect at %#llx: count %u instances %u first %u %u (records %u of at most %u, stride %u); vs %016llx ps %016llx%s", big ? "[RED] " : "",
             (unsigned long long)vka_frame(), indexed ? "indexed" : "plain", (unsigned long long)ind, cnt, inst, w[2], w[3], n, mdi_n, mdi_st,
             (unsigned long long)(sh[0] ? sh[0]->key : 0), (unsigned long long)(sh[1] ? sh[1]->key : 0), big && mode == 2 ? " (skipped: DM_VK_IND_PEEK=2)" : "");
    }
    return big && mode == 2;
}
// A rasterizer-discard vertex shader can write positions through raw addresses
// in its uniforms. With no module yet there is no reflection for those stores.
// Snapshot the possible destinations at the missed draw, before updates reuse
// the uniforms. Only an exact address and vertex count identify a dependency.
static rt_inputs rt_missing;

static void rt_vertex_outputs(const vka_dstate *d, unsigned count, int missed) {
    if (!missed) {
        size_t k = 0;
        while (k < rt_missing.n && rt_missing.entries[k].count != count) k++;
        if (k == rt_missing.n) return;
    }
    static uint32_t words[65536 / 4];   // one NVN uniform buffer, replay thread only
    for (unsigned i = 0; i < 16; ++i) {
        vka_range u = d->b.ubo[0][i];
        size_t bytes = u.size < sizeof words ? u.size : sizeof words;
        if (!u.addr || bytes < 8 || !rd_cb(NULL, u.addr, words, bytes)) continue;
        for (size_t j = 0; j + 2 <= bytes / 4; ++j) {
            uint64_t address;
            memcpy(&address, words + j, sizeof address);
            if (!address || (address & 1) || !vka_addr(address, 1, NULL, NULL, NULL)) continue;
            rt_note_input(&rt_missing, address, count, missed);
        }
    }
}

int vka_rt_missing_vertices(uint64_t address, unsigned count) {
    return rt_missing.failed || rt_find_input(&rt_missing, address, count) < rt_missing.n;
}

void vka_draw(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di) {
    static int tick;
    int producer = V.ray_query && d->rast_discard && dw && !dw->ind && dw->count > 0;
    uint64_t before = g_skipped;
    if (!g_prof_all && (g_prof_every <= 0 || ++tick < g_prof_every)) {
        draw_body(d, rt, has_rt, sc, has_sc, dw, di);
    } else {
        tick = 0; g_prof = 1; g_pt_ph = -1;
        uint64_t t0 = cntvct();
        draw_body(d, rt, has_rt, sc, has_sc, dw, di);
        g_pt_tot += cntvct() - t0; g_pt_n++; g_prof = g_prof_all;
    }
    if (producer && (before != g_skipped || rt_missing.n)) rt_vertex_outputs(d, dw->count, before != g_skipped);
}
// Lower vegetation detail removes only the profile's reviewed mesh draws.
static int vegetation_cut(const vka_dstate *d, vka_shader *const *sh) {
    if (!DM_GAME_NMESH_VEGETATION_CUT || VKA_ENV("DM_VK_VEGETATION", 1) || d->tf_on) return 0;
#ifdef DM_GAME_CATALOG
    static const uint64_t keys_all[][DM_WIDTH_MESH_VEGETATION_CUT] = DM_GAME_MESH_VEGETATION_CUT;
    __auto_type keys = keys_all[DM_INDEX_MESH_VEGETATION_CUT];
#else
    static const uint64_t keys[] = DM_GAME_MESH_VEGETATION_CUT;
#endif

    unsigned i = 0;
    while (i < DM_GAME_NMESH_VEGETATION_CUT && keys[i] != sh[7]->key) i++;
    if (i == DM_GAME_NMESH_VEGETATION_CUT) return 0;
    for (int stage = 0; stage < VKA_NSTAGE; stage++) {
        const vka_shader *shader = sh[stage];
        if (!shader) continue;
        for (unsigned j = 0; j < shader->e->bind_count; j++) {
            const dmsh_vk_bind *binding = &shader->b[j];
            if ((binding->flags & (DMSH_VK_BF_RW | DMSH_VK_BF_ATOMIC | DMSH_VK_BF_NOSLOT)) ||
                binding->kind == DMSH_VK_KIND_GMEM_LOG || binding->kind == DMSH_VK_KIND_UNKNOWN)
                return 0;
        }
    }
    static uint64_t omitted;
    if (++omitted == 1 || omitted % 4096 == 0)
        VLOG("lower vegetation detail: %llu mesh draws omitted", (unsigned long long)omitted);
    return 1;
}

// Profile mesh_prepass_cut (<prepass mesh shader key> <colour pass mesh shader key> [<map>] rows). A WORKAROUND for a driver fault, cause open (docs/reference/rendering.md
// "Depth-only mesh prepass drawn as spikes on Qualcomm's driver"): on Qualcomm's driver the depth-only prepass mesh draws of Ocarina of Time's foliage rasterize triangles
// with a corner at a position none of the draw's outputs holds (white spikes; an output dump shows the module computes and stores right), while the colour pass's own
// mesh modules draw the same instances right. The colour pass tests EQUAL against that prepass and has no alpha test of its own: the prepass's pixel shader cuts the
// foliage cards out (alpha against a material threshold), so the depth it writes is the cut-out shape. So a depth-only draw (depth test and write on, no colour channel
// written) of a listed prepass mesh shader is not drawn; what it was drawn with is kept (prepass_note). With a map, the colour pass's draw (its mesh shader, EQUAL) first
// draws that depth itself (prepass_draw): its own mesh module, the prepass's pixel shader with its inputs moved to where the colour mesh module writes the same values
// (vka_shader_remap), the prepass's pixel bindings and depth / stencil / rasterizer state, no colour written; then the colour draw as the game asked. The depth then has
// the cut-out foliage and the colour pass draws only there, as with a working prepass, but into the colour pass's depth target, after the objects drawn between the two
// passes. Without a map, or with no prepass draw kept from this frame or the one before, the colour draw tests LEQUAL instead (the old cut: whole cards, no foliage depth).
// A prepass draw is cut only into a depth image of the shape the pair's colour draws tested EQUAL against within the last few frames (g_pp_dep, vka_prepass.h: by
// shape, since the game initializes its scene depth texture anew each frame): a depth-only draw of the same mesh
// module elsewhere (a shadow map: Ocarina of Time's task-shaded foliage programs serve both) is drawn as the game asks, and so is the first one, before any colour draw
// was seen (its colour draw then keeps EQUAL). The rows come from dm/gfx/tools/mesh_prepass_pairs.py; a depth-only mesh draw followed by an EQUAL colour draw from the
// same indirect record that no row lists gets a [RED] line once per pair (prepass_unlisted), so a missing row shows in a log.
// On Qualcomm's driver (driverID) by default; DM_VK_MESH_PREPASS_SKIP=0 off, =1 on every driver; DM_VK_MESH_PREPASS_DEPTH=0 never the depth draw (the old cut)
typedef struct {
    int pair; uint64_t ind, frame, seq; vka_shader *fs;   // the prepass draw's pair, indirect record (0: direct), frame, order and pixel shader
    vka_range ubo[16], ssbo[16]; uint64_t tex[VKA_NTEX], samp[128], img[32], s_ssbo, s_tex;   // its pixel stage's bindings and their stamps
    int tex_base, samp_base;
    ds_st ds; uint32_t st_vmask[2], st_wmask[2], st_ref[2]; poly_st poly; p_poly_offset po; int depth_clamp; p_depth_bounds dbnd; color_st color; float alpha_ref; ms_st ms; uint32_t samples_off;
} prepass_snap;
static prepass_snap g_pps[32]; static uint64_t g_pps_seq;   // the prepass draws last seen, by pair and indirect record
static vka_shader *g_fs_sub;   // set while prepass_draw draws: the pixel shader in place of the bound one, and no mesh_cut
// The draw's Vulkan viewport. The translator writes clip space for Metal (y up, origin upper left): Metal's viewport, flipped for a lower-left window origin as on Metal, then given
// a negative height, maps it as Metal does (android/SHADERS.md "Depth and Y")
static int g_sub_drawn;        // prepass_draw's draw got as far as its draw command
static int g_pp_side;          // set while prepass_side draws: no mesh_cut
static void prepass_note(const vka_dstate *d, int i, uint64_t ind, vka_shader *fs) {
    uint64_t vka_frame(void);
    prepass_snap *s = &g_pps[0];
    for (int k = 0; k < 32; k++) { prepass_snap *t = &g_pps[k]; if (t->fs && t->pair == i && t->ind == ind) { s = t; break; } if (t->seq < s->seq) s = t; }   // its own slot, else the oldest
    s->pair = i; s->ind = ind; s->frame = vka_frame(); s->seq = ++g_pps_seq; s->fs = fs;
    memcpy(s->ubo, d->b.ubo[1], sizeof s->ubo); memcpy(s->ssbo, d->b.ssbo[1], sizeof s->ssbo); memcpy(s->tex, d->b.tex[1], sizeof s->tex);
    memcpy(s->samp, d->b.samp[1], sizeof s->samp); memcpy(s->img, d->b.img[1], sizeof s->img); s->s_ssbo = d->s_ssbo[1]; s->s_tex = d->s_tex[1];
    s->tex_base = d->b.tex_base; s->samp_base = d->b.samp_base;
    s->ds = d->ds; memcpy(s->st_vmask, d->st_vmask, sizeof s->st_vmask); memcpy(s->st_wmask, d->st_wmask, sizeof s->st_wmask); memcpy(s->st_ref, d->st_ref, sizeof s->st_ref);
    s->poly = d->poly; s->po = d->po; s->depth_clamp = d->depth_clamp; s->dbnd = d->dbnd; s->color = d->color; s->alpha_ref = d->alpha_ref; s->ms = d->ms; s->samples_off = d->samples_off;
}
// The prepass draw of pair i a colour draw takes its depth from: the one of its own indirect record (the game draws both passes of a batch from one record), else the
// pair's latest; from this frame or the one before. NULL: none
static const prepass_snap *prepass_find(int i, uint64_t ind) {
    uint64_t vka_frame(void), f = vka_frame();
    const prepass_snap *own = NULL, *any = NULL;
    for (int k = 0; k < 32; k++) {
        const prepass_snap *t = &g_pps[k];
        if (!t->fs || t->pair != i || f - t->frame > 1) continue;
        if (t->ind == ind && (!own || t->seq > own->seq)) own = t;
        if (!any || t->seq > any->seq) any = t;
    }
    return own ? own : any;
}
// The depth target's identity: its shape (vka_prepass.h; not its texture's Initialize serial, which Ocarina of Time renews every frame); 0: none
static uint64_t depth_id(const p_set_rt *rt, int has_rt) {
    if (!has_rt || !rt || !rt->depth) return 0;
    const tex_t *t = rt->depth; const view_t *v = rt->has_dview ? &rt->dview : NULL;
    return vkpp_depth_shape(v && v->set_format ? v->format : (uint32_t)t->d.format, t->d.width, t->d.height, t->d.depth, (uint32_t)t->d.samples, v && v->set_layers ? v->min_layer : 0);
}
// A depth-only draw: depth test and write on, no colour channel of a bound target written
static int depth_only(const vka_dstate *d, const p_set_rt *rt, int has_rt) {
    if (!d->ds.dt || !d->ds.dw) return 0;
    for (int c = 0; has_rt && rt && c < rt->n && c < 8; c++) if (rt->color[c] && (d->chmask.mask >> 4 * c & 0xf)) return 0;
    return 1;
}
// Pair i's colour draws: the depth images they tested EQUAL against and when; the frame its prepass draw was last cut (vka_prepass.h)
static vkpp_pair g_pp_dep[64];
// Diagnostic (prepass_unlisted): the depth-only mesh draws of the last frames, and the pairs already reported
static struct { uint64_t key, ind, dep, frame, fs; } g_dom[16]; static int g_dom_next;
static uint64_t g_unlisted[64][2]; static int g_unlisted_n;
static int prepass_listed(uint64_t prepass, uint64_t colour) {
#ifdef DM_GAME_CATALOG
    static const uint64_t cut_all[][DM_WIDTH_MESH_PREPASS_CUT][4] = DM_GAME_MESH_PREPASS_CUT;
    __auto_type cut = cut_all[DM_INDEX_MESH_PREPASS_CUT];
#else
    static const uint64_t cut[][4] = DM_GAME_MESH_PREPASS_CUT;
#endif

    for (int i = 0; i < DM_GAME_NMESH_PREPASS_CUT; i++) if (cut[i][0] == prepass && cut[i][1] == colour) return 1;
    return 0;
}
// A depth-only mesh draw is remembered; an EQUAL mesh draw from the indirect record of one in this frame or the one before, into the same depth image, whose pair no row
// lists, gets a [RED] line once per pair: a depth prepass the workaround does not cover (direct draws are not matched: no record ties them)
static void prepass_unlisted(const vka_dstate *d, const p_set_rt *rt, int has_rt, uint64_t key, uint64_t ind, const vka_shader *fs, uint64_t f) {
    uint64_t dep = depth_id(rt, has_rt);
    if (!ind || !dep) return;
    if (depth_only(d, rt, has_rt)) {
        int s = g_dom_next;
        for (int k = 0; k < 16; k++) if (g_dom[k].key == key && g_dom[k].ind == ind) { s = k; break; }
        if (s == g_dom_next) g_dom_next = (g_dom_next + 1) % 16;
        g_dom[s].key = key; g_dom[s].ind = ind; g_dom[s].dep = dep; g_dom[s].frame = f; g_dom[s].fs = fs ? fs->key : 0;
        return;
    }
    if (d->ds.df != NVN_DEPTH_FUNC_EQUAL) return;
    for (int k = 0; k < 16; k++) {
        if (g_dom[k].ind != ind || g_dom[k].dep != dep || f - g_dom[k].frame > 1 || g_dom[k].key == key || prepass_listed(g_dom[k].key, key)) continue;
        int seen = 0;
        for (int j = 0; j < g_unlisted_n; j++) if (g_unlisted[j][0] == g_dom[k].key && g_unlisted[j][1] == key) seen = 1;
        if (seen || g_unlisted_n >= 64) continue;
        g_unlisted[g_unlisted_n][0] = g_dom[k].key; g_unlisted[g_unlisted_n++][1] = key;
        VRED("mesh_prepass_cut: a depth-only draw of mesh %016llx (pixel shader %016llx), then an EQUAL draw of mesh %016llx (pixel shader %016llx) from the same indirect record "
             "and depth image, and no profile row lists the pair: its prepass is drawn as the game asks (dm/gfx/tools/mesh_prepass_pairs.py; rendering.md \"Depth-only mesh "
             "prepass drawn as spikes on Qualcomm's driver\")", (unsigned long long)g_dom[k].key, (unsigned long long)g_dom[k].fs, (unsigned long long)key, fs ? (unsigned long long)fs->key : 0ull);
    }
}
// -1: a prepass draw, not drawn; 1: a colour draw to test LEQUAL for EQUAL; 2 + i: a colour draw that prepass_draw gives its depth first (pair i); 0: neither
static int mesh_cut(const vka_dstate *d, const p_set_rt *rt, int has_rt, uint64_t key, uint64_t ind, vka_shader *fs) {
#ifdef DM_GAME_CATALOG
    static const uint64_t cut_all[][DM_WIDTH_MESH_PREPASS_CUT][4] = DM_GAME_MESH_PREPASS_CUT;
    __auto_type cut = cut_all[DM_INDEX_MESH_PREPASS_CUT];
#else
    static const uint64_t cut[][4] = DM_GAME_MESH_PREPASS_CUT;
#endif

    if (g_fs_sub || g_pp_side) return 0;
    int m = VKA_ENV("DM_VK_MESH_PREPASS_SKIP", -1);
    if (m < 0 ? V.memu || V.driver_id != VK_DRIVER_ID_QUALCOMM_PROPRIETARY : !m) return 0;   // (through compute the driver's mesh stage, whose fault this is, is not used)
    uint64_t vka_frame(void), f = vka_frame() + 1, dep = depth_id(rt, has_rt);
    prepass_unlisted(d, rt, has_rt, key, ind, fs, f);
    for (int i = 0; i < DM_GAME_NMESH_PREPASS_CUT && i < 64; i++) {
        if (key == cut[i][1]) {
            if (d->ds.df != NVN_DEPTH_FUNC_EQUAL) return 0;
            if (!vkpp_colour(&g_pp_dep[i], dep, f)) return 0;   // no prepass draw of the pair cut lately: it was drawn as asked (or not at all), EQUAL as asked
            return cut[i][3] && VKA_ENV("DM_VK_MESH_PREPASS_DEPTH", 1) && prepass_find(i, ind) ? 2 + i : 1;
        }
        if (key != cut[i][0]) continue;
        if (!depth_only(d, rt, has_rt)) return 0;
        // only into a depth image of the shape the pair's colour draws tested EQUAL against in the last 4 frames: a depth-only draw into another (a shadow map) is drawn as asked
        if (!vkpp_prepass(&g_pp_dep[i], dep, f)) return 0;
        if (cut[i][3] && fs) prepass_note(d, i, ind, fs);
        return -1;
    }
    return 0;
}
// The prepass's depth for the colour draw of pair i (mesh_cut): the same draw record with the colour draw's mesh stages and targets, the prepass's pixel shader (moved
// inputs), pixel bindings and depth / stencil / rasterizer state, no colour channel written. 0 = not drawn (the pixel shader refused the move, or the draw stopped
// before its draw command): the caller tests LEQUAL
static int prepass_draw(const vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, int i) {
#ifdef DM_GAME_CATALOG
    static const uint64_t cut_all[][DM_WIDTH_MESH_PREPASS_CUT][4] = DM_GAME_MESH_PREPASS_CUT;
    __auto_type cut = cut_all[DM_INDEX_MESH_PREPASS_CUT];
#else
    static const uint64_t cut[][4] = DM_GAME_MESH_PREPASS_CUT;
#endif

    const prepass_snap *s = prepass_find(i, dw->ind);
    // The borrowed pixel stage and the current mesh stage share the draw's set of descriptor pools.
    if (!s || s->tex_base != d->b.tex_base || s->samp_base != d->b.samp_base) return 0;
    vka_shader *fs = vka_shader_remap(s->fs, cut[i][2]);
    if (!fs) return 0;
    static vka_dstate d2; d2 = *d;
    memcpy(d2.b.ubo[1], s->ubo, sizeof s->ubo); memcpy(d2.b.ssbo[1], s->ssbo, sizeof s->ssbo); memcpy(d2.b.tex[1], s->tex, sizeof s->tex);
    memcpy(d2.b.samp[1], s->samp, sizeof s->samp); memcpy(d2.b.img[1], s->img, sizeof s->img); d2.s_ssbo[1] = s->s_ssbo; d2.s_tex[1] = s->s_tex;
    d2.ds = s->ds; memcpy(d2.st_vmask, s->st_vmask, sizeof d2.st_vmask); memcpy(d2.st_wmask, s->st_wmask, sizeof d2.st_wmask); memcpy(d2.st_ref, s->st_ref, sizeof d2.st_ref);
    d2.poly = s->poly; d2.po = s->po; d2.depth_clamp = s->depth_clamp; d2.dbnd = s->dbnd; d2.color = s->color; d2.alpha_ref = s->alpha_ref; d2.ms = s->ms; d2.samples_off = s->samples_off;
    d2.chmask.mask = 0;
    static _Atomic int logged; if (atomic_fetch_add(&logged, 1) < 4)
        VLOG("mesh_prepass_cut: the depth of prepass %016llx drawn with colour mesh %016llx and pixel shader %016llx (inputs moved), then the colour pass as asked",
             (unsigned long long)cut[i][0], (unsigned long long)cut[i][1], (unsigned long long)s->fs->key);
    g_fs_sub = fs; g_sub_drawn = 0; draw_body(&d2, rt, has_rt, sc, has_sc, dw, NULL); g_fs_sub = NULL;
    return g_sub_drawn;
}
// A task or mesh shader of the draw writes guest memory (vka_prepass.h)
static int mesh_writes(vka_shader *const *sh) {
    for (int st = 6; st <= 7; st++) if (sh[st] && vkpp_binds_write(sh[st]->b, sh[st]->e->bind_count)) return 1;
    return 0;
}
// A cut prepass draw (mesh_cut -1) whose task or mesh shader writes guest memory is still run, with rasterizer discard: its writes happen, nothing is rasterized. Ocarina of
// Time's foliage prepass mesh shaders that write (65a079a285d693a0 and others: an atomic add into a storage buffer per drawn instance) feed what the game draws next; with the
// prepass not run at all, the colour pass of those plants drew nothing (the trees' leaves, flowers and ferns of Kokiri Forest were missing on Qualcomm's driver, 2026-11-12).
// DM_VK_MESH_PREPASS_SIDE=0 (live): not run, as before
static void prepass_side(const vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, vka_shader *const *sh) {
    if (!VKA_ENV("DM_VK_MESH_PREPASS_SIDE", 1) || !mesh_writes(sh)) return;
    static vka_dstate d2; d2 = *d; d2.rast_discard = 1;
    static _Atomic int logged; if (atomic_fetch_add(&logged, 1) < 4)
        VLOG("mesh_prepass_cut: prepass %016llx writes guest memory: run with rasterizer discard, so its writes happen and nothing is rasterized", (unsigned long long)sh[7]->key);
    g_pp_side = 1; draw_body(&d2, rt, has_rt, sc, has_sc, dw, NULL); g_pp_side = 0;
}
// DM_VK_PREPASS_CUT=1 (live, default 0; PowerVR's driver only): mesh_cut's first form for indexed vertex draws, a measurement switch. Ocarina of Time draws its static
// world twice, a depth-only prepass, then the lit pass testing EQUAL with no depth write; a tile renderer removes hidden surfaces itself, so the prepass is mostly geometry
// work twice. A depth-only indexed draw (no colour channel written, depth func LESS / LEQUAL / GREATER / GEQUAL, no stencil test, no discard or alpha test, no stage writing
// memory) into a depth image of the shape EQUAL colour draws tested against in the last frames (vkpp_prepass) is not drawn; its geometry is noted (vkpp_geom_put). An EQUAL
// colour draw of the same geometry then tests the prepass's func with equal allowed (GEQUAL for reversed depth) and writes depth, so the lit pass lays the depth down itself.
// What the prepass's depth fed before the lit pass (a copy agl makes, the ambient occlusion and shadow passes reading it) then sees the cleared depth: open, look at the picture.
// -1: a prepass draw, cut; above 0: the NVN depth func a colour draw tests in place of EQUAL, with depth writes; 0: neither
static vkpp_pair g_vpc_dep; static vkpp_geom g_vpc[VKPP_GEOM_SLOTS]; static uint64_t g_vpc_frame, g_vpc_n[3];   // cut, relaxed, depth-only kept
static uint32_t vtx_cut(const vka_dstate *d, const p_set_rt *rt, int has_rt, const p_draw_idx *di, vka_shader *const *sh) {
    if (!di || g_inst_on || V.driver_id != VK_DRIVER_ID_IMAGINATION_PROPRIETARY || !VKA_ENV("DM_VK_PREPASS_CUT", 0)) return 0;   // (joined instanced draws pass by this)
    uint64_t vka_frame(void), f = vka_frame() + 1, dep = depth_id(rt, has_rt);
    if (f != g_vpc_frame) {
        if (g_vpc_frame && (g_vpc_frame % 120 == 1 || g_vpc_frame < 4))
            VLOG("prepass cut (DM_VK_PREPASS_CUT): frame %llu: %llu depth-only draws not drawn, %llu EQUAL colour draws tested LEQUAL / GEQUAL with depth writes, %llu depth-only draws drawn as asked",
                 (unsigned long long)g_vpc_frame, (unsigned long long)g_vpc_n[0], (unsigned long long)g_vpc_n[1], (unsigned long long)g_vpc_n[2]);
        g_vpc_frame = f; g_vpc_n[0] = g_vpc_n[1] = g_vpc_n[2] = 0;
    }
    if (!dep || !d->ds.dt) return 0;
    uint64_t v[8] = {di->ibuf, (uint64_t)di->itype, (uint64_t)(uint32_t)di->count, (uint64_t)(uint32_t)di->base_vertex, (uint64_t)(uint32_t)di->base_instance,
                     (uint64_t)(uint32_t)di->instances, di->ind, (uint64_t)(uint32_t)di->mdi_i}, key = 0xcbf29ce484222325ull;
    for (int i = 0; i < 8; i++) { key ^= v[i]; key *= 0x100000001b3ull; key ^= key >> 29; }
    key |= 1ull << 63;
    if (d->ds.df == NVN_DEPTH_FUNC_EQUAL) {
        if (!vkpp_colour(&g_vpc_dep, dep, f)) return 0;
        uint32_t r = vkpp_geom_func(g_vpc, key, f);
        if (r) g_vpc_n[1]++;
        return r;
    }
    if (!depth_only(d, rt, has_rt)) return 0;
    int ok = vkpp_relaxed(d->ds.df) && !d->ds.st && !d->rast_discard && !d->tf_on && !d->ms.a2c && !(sh[1] && sh[1]->fs_kill)
          && !(sh[1] && (sh[1]->e->flags & DMSH_VK_F_ALPHA_TEST) && d->color.alpha_func && d->color.alpha_func != NVN_ALPHA_FUNC_ALWAYS);
    for (int st = 0; ok && st < 5; st++) if (sh[st] && vkpp_binds_write(sh[st]->b, sh[st]->e->bind_count)) ok = 0;
    if (!ok || !vkpp_prepass(&g_vpc_dep, dep, f) || !vkpp_geom_put(g_vpc, key, f, d->ds.df)) { g_vpc_n[2]++; return 0; }
    g_vpc_n[0]++;
    return (uint32_t)-1;
}
// Indirect-count multi-draws (nvnCommandBufferMultiDraw*IndirectCount, hle_nvn.c: one record per draw, each naming the whole multi-draw). NVN's GPU reads the count when
// it runs the draws, so it sees what the work before them wrote. The replay used to read the count on the CPU while recording, which is only right when the count's
// producer finished before the replay reached the draws. With GPU waits honoured (vka_qsched.h) it does not: a queue parked at its wait goes on as soon as the producer on
// the other queue is replayed, before the GPU has run it, so the CPU read last time's count while the GPU drew this time's records. Records past this time's count hold
// whatever the memory held (Mario Kart World 1.8.0 on Turnip: the device was lost in its first race 15-22 s in, with waits on only). Now the multi-draw is made at its
// first record with vkCmdDraw*IndirectCount (drawIndirectCount, Vulkan 1.2) and the later records are passed over (vka_exec.c). Where the device lacks it, the records or
// the count lie outside one buffer range, or DM_VK_MDI_GPU=0 (live): the count read on the CPU at replay, as before
int vka_mdi_gpu(int indexed, uint32_t n, uint32_t stride) {
    if (!V.draw_count || !VKA_ENV("DM_VK_MDI_GPU", 1)) return 0;
    if (!n || stride < (indexed ? 20u : 16u) || (stride & 3) || n > V.props.limits.maxDrawIndirectCount) return 0;
    return indexed ? vk.vkCmdDrawIndexedIndirectCount != NULL : vk.vkCmdDrawIndirectCount != NULL;
}
// The multi-draw's records and its count, each in one buffer range: the GPU reads the count and at most n records from them
static int mdi_ranges(uint64_t ind, uint64_t cnt, uint32_t n, uint32_t st, uint32_t rec, VkBuffer *b, VkDeviceSize *o, VkBuffer *cb, VkDeviceSize *co) {
    return vka_gpu_addr(ind, (uint64_t)(n - 1) * st + rec, b, o) && !(*o & 3) && vka_gpu_addr(cnt, 4, cb, co) && !(*co & 3);
}
// They are not: the count as the CPU reads it now (as before), a draw per record below it
static void mdi_cpu(int indexed, uint64_t ind, uint64_t cnt, uint32_t n, uint32_t st) {
    uint32_t c = 0; if (!cpu_read(cnt, &c, 4)) return;
    VRED_ONCE("indirect-count multi-draw whose records or count are not one buffer range each: its count read on the CPU at replay");
    for (uint32_t i = 0; i < c && i < n; i++) {
        VkBuffer b; VkDeviceSize o; if (!vka_gpu_addr(ind + (uint64_t)i * st, indexed ? 20 : 16, &b, &o) || (o & 3)) continue;
        if (indexed) vk.vkCmdDrawIndexedIndirect(g_cb, b, o, 1, 20); else vk.vkCmdDrawIndirect(g_cb, b, o, 1, 16);
    }
}
// Runs of rasterizer-discard draws (vertex shaders that write memory later draws read) in render passes of their own, and a transfer read of what a run wrote where it ends,
// after nx2android's Vulkan backend (Xenoblade Chronicles 3's slivers and grass there). NVN's GPU runs a pass's draws in order; Adreno runs the vertex shaders of a pass's draws
// in its binning pass, so a draw can read vertices an earlier rasterizer-discard draw of the same pass has not written yet; with barriers alone later passes still met
// unwritten data there, and a 4-byte copy of each written buffer at the run's end settled it. Experimental, default off until a game here is shown to need it:
// DM_VK_RD_SPLIT=1 (live) gives runs a pass of their own; DM_VK_RD_TOUCH=1 (live) adds the read
static int g_rd_prev; static uint64_t g_rd_wa[16]; static int g_rd_nwa; static uint64_t g_rd_runs, g_rd_reads;
static void rd_touch(void) {
    VkBuffer seen[16]; int ns = 0;
    for (int i = 0; i < g_rd_nwa; i++) {
        VkBuffer b; VkDeviceSize o; if (!vka_addr(g_rd_wa[i], 4, &b, &o, NULL)) continue;
        int dup = 0; for (int j = 0; j < ns; j++) dup |= seen[j] == b;
        if (dup) continue;
        seen[ns++] = b;
        vka_span s; if (!vka_scratch(4, 4, &s)) return;
        VkBufferCopy r = {o, s.off, 4}; vka_barrier(g_cb); vk.vkCmdCopyBuffer(g_cb, b, s.buf, 1, &r); vka_barrier(g_cb); g_rd_reads++;
    }
}
static void rd_run(const vka_dstate *d) {
    int rd = d->rast_discard;
    if (rd != g_rd_prev && VKA_ENV("DM_VK_RD_SPLIT", 0)) {
        inst_close(); vka_rp_end();
        if (rd && (++g_rd_runs == 1 || g_rd_runs % 4096 == 0)) VLOG("rasterizer-discard runs in passes of their own: %llu runs, %llu buffer reads at their ends", (unsigned long long)g_rd_runs, (unsigned long long)g_rd_reads);
    }
    if (rd) {
        if (!g_rd_prev) g_rd_nwa = 0;
        for (int r = 0; r < 16 && g_rd_nwa < 16; r++) { uint64_t x = d->b.ssbo[0][r].addr; int have = 0; for (int i = 0; i < g_rd_nwa; i++) have |= g_rd_wa[i] == x; if (x && !have) g_rd_wa[g_rd_nwa++] = x; }
    } else if (g_rd_prev && !R.on && VKA_ENV("DM_VK_RD_TOUCH", 0)) rd_touch();
    g_rd_prev = rd;
}
// DM_VK_TURF_DIAG=1 (live, default 0; diagnostic, bcdec/GRAS-DIAGNOSE-2026-12-09.md): why DM_VK_TURF_VS draws no lawn. Every 300 frames one turf draw logs
// (1) where its header and records are: the mesh stage's storage slot 2 (c0 0x790 = the vertex shader's cp_c0[121]: the blade buffer; count at +12), the vertex shader's
//     binding 3 (cp_s0) as walked, the mesh slots 0, 1 and 3, the indirect arguments' address, and which storage slot of 60dd0e6e's last dispatch holds that header;
// (2) after its submission: the 16 header bytes and 3 indirect words as the GPU sees them at this draw (the pass is ended there for the copy, in that frame only);
// (3) at the draw command: DM_VK_TAN_DERIV, the pixel variant, the depth state as set (format, test, write, op; the game's func), colour targets, cull, instances
static struct { uint64_t logged; vka_range cs[16]; int due; uint64_t hdr[4], task, mkey; unsigned hi, nx; uint64_t f85_out, cs_ind; int32_t cs_g[3]; } g_tdg;
// DM_VK_TURF_DIAG: every buffer fill, buffer copy or inline update (vka_exec.c) that writes a turf header a turf draw read (the last four), or copies out of
// 60dd0e6e's lists (its storage slots 2 / 3): the step between the game's turf compute and its draw (bcdec/GRAS-DIAGNOSE-2026-12-09.md); 32 lines a run
void vka_turf_xfer_note(char kind, uint64_t src, uint64_t dst, uint64_t n) {
    if (!VKA_ENV("DM_VK_TURF_DIAG", 0) || g_tdg.nx >= 32) return;
    int hit = -1, from = -1;
    for (int i = 0; i < 4; i++) if (g_tdg.hdr[i] && g_tdg.hdr[i] >= dst && g_tdg.hdr[i] < dst + n) hit = i;
    for (int r = 2; r <= 3; r++) if (src && g_tdg.cs[r].addr && src < g_tdg.cs[r].addr + g_tdg.cs[r].size && src + n > g_tdg.cs[r].addr) from = r;
    if (hit < 0 && from < 0) return;
    g_tdg.nx++;
    VLOG("turf diag: frame %llu: %s %#llx bytes from %#llx to %#llx%s%s (turf header %#llx; 60dd0e6e slot 2 %#llx, 3 %#llx)", (unsigned long long)vka_frame(),
         kind == 'f' ? "buffer fill" : kind == 'u' ? "inline update" : "buffer copy", (unsigned long long)n, (unsigned long long)src, (unsigned long long)dst,
         hit >= 0 ? ", writes a turf header" : "", from >= 0 ? ", reads 60dd0e6e's list" : "", hit >= 0 ? (unsigned long long)g_tdg.hdr[hit] : 0ull,
         (unsigned long long)g_tdg.cs[2].addr, (unsigned long long)g_tdg.cs[3].addr);
}
typedef struct { uint64_t frame; const uint32_t *p; uint64_t ind; int32_t g[3]; } tdg_rb;
static void tdg_rb_log(void *a) {
    tdg_rb *q = a; const uint32_t *w = q->p;
    VLOG("turf diag: frame %llu read on the GPU at the draw: header %08x %08x %08x %08x (blade count %u), indirect arguments %u %u %u%s; 60dd0e6e's lists: slot 2 (3fa631a8, 32 a group) groups %u count %u, slot 3 (edeefae4, 16 a group) groups %u count %u (ffffffff: not read)", (unsigned long long)q->frame,
         w[0], w[1], w[2], w[3], w[3], w[4], w[5], w[6], w[7] ? " (header or arguments not in placed guest RAM: ffffffff = not read)" : "", w[8], w[11], w[12], w[15]);
    VLOG("turf diag: frame %llu one step up: f85fe649's tiles (60dd0e6e's input) groups %u count %u; 60dd0e6e dispatched %s %d %d %d, indirect groups %u %u %u (ffffffff: not read; "
         "tiles 0 = f85fe649 culls all, tiles > 0 and lists 0 = 60dd0e6e culls all)", (unsigned long long)q->frame, w[16], w[19], q->ind ? "indirect" : "direct", q->g[0], q->g[1], q->g[2], w[20], w[21], w[22]);
    // blade height (bcdec/GRAS-HOEHE-1214.md): 60dd0e6e's first 4 records of each list, length +44 and tip direction +48 (wind and cFluidSimulationVelocity push, normalized);
    // up = what edeefae4 makes of it: len/3 x sum of normalize(dir - (0, c, 0)).y, c = 0.116 / 0.360 / 0.604 (its 3 segments); far blades lose up to 1/3 more (c5[24])
    for (int l = 0; l < 2; l++) for (int i = 0; i < 4; i++) {
        const uint32_t *r = w + 32 + 48 * l + 12 * i; if (r[7] == ~0u && r[8] == ~0u) continue;
        float len, d[3], up = 0; memcpy(&len, r + 7, 4); memcpy(d, r + 8, 12);
        static const float c[3] = {0.116241902f, 0.360241890f, 0.604241908f};
        for (int k = 0; k < 3; k++) { float y = d[1] - c[k], n = sqrtf(d[0] * d[0] + y * y + d[2] * d[2]); up += n > 0 ? y / n : 0; }
        VLOG("turf diag: frame %llu blade %s %d: length %.3f tip direction %.3f %.3f %.3f, height after the droop %.3f (%.0f %%)", (unsigned long long)q->frame,
             l ? "slot 3 (edeefae4)" : "slot 2 (3fa631a8)", i, len, d[0], d[1], d[2], len * up / 3, len > 0 ? 100 * up / 3 : 0.0);
    }
    free(q);
}
static void tdg_cs(const vka_dstate *d, const p_dispatch *dp) { memcpy(g_tdg.cs, d->b.ssbo[5], sizeof g_tdg.cs); g_tdg.cs_ind = dp->ind; g_tdg.cs_g[0] = dp->x; g_tdg.cs_g[1] = dp->y; g_tdg.cs_g[2] = dp->z; }   // 60dd0e6e's storage buffers and groups at its dispatch
// f85fe649's storage buffer at a SPIR-V binding (binding 2 + n = cp_sn), by the binding's NVN slot (cp_sn is the translator's numbering, not the slot)
static uint64_t tdg_sb(const vka_dstate *d, const vka_shader *sh, unsigned binding) {
    for (unsigned i = 0; i < sh->e->bind_count; i++) if (sh->b[i].binding == binding && sh->b[i].kind == DMSH_VK_KIND_SBUF && sh->b[i].reg >= 0 && sh->b[i].reg < 16) return d->b.ssbo[5][sh->b[i].reg].addr;
    return 0;
}
static void tdg_cs0_body(const vka_dstate *d, const vka_shader *sh) { g_tdg.f85_out = tdg_sb(d, sh, 6); }   // f85fe649's tile list (cp_s4, binding 6: groups at +0, count at +12), 60dd0e6e's input
// f85fe649 (and 60dd0e6e after it) drop a tile unless one cell of a coarse 32x18 depth grid over the tile's screen rectangle is farther than the tile's nearest view depth
// (f85.dis :1275-1465: floats at its slot 3 + 5488, row stride 32, x 0-31, y 0-17; a tile across the near plane skips the test). A grid of zeros drops every tile but those at the camera.
// DM_VK_TURF_DIAG: every 300 frames the grid as it stands at f85fe649's dispatch (min, max, zero cells). DM_VK_TURF_OCC_PASS=1 (live, default 0, diagnostic only): the grid filled
// with FLT_MAX first, so every tile passes, in f85fe649 and 60dd0e6e alike; the grid's writer is agl_common's d6abafc8 (18x32 lanes, from the depth tcb_8, after the foliage in the frame) or 24f2e2c9
// shortcut: the grid is not restored afterwards (whatever reads it later in the frame sees FLT_MAX too); restore it if the A/B is taken as more than a diagnosis
#define TDG_GRID_OFF 5488u
#define TDG_GRID_N (32u * 18u)
static uint64_t g_tdg_grid_logged, g_tdg_gs[2];   // DM_VK_TURF_GRID_SYNC since the last grid line: written, skipped (a GPU write pending: its own bytes are newer)
typedef struct { uint64_t frame; const float *g; float cpu_min, cpu_max; unsigned cpu_z; float cpu[TDG_GRID_N]; } tdg_gq;
static void tdg_grid_log(void *a) {
    tdg_gq *q = a; const float *g = q->g; float mn = 3.4e38f, mx = -3.4e38f; unsigned z = 0, big = 0, diff = 0;
    for (unsigned i = 0; i < TDG_GRID_N; i++) { float v = g[i]; mn = v < mn ? v : mn; mx = v > mx ? v : mx; z += v == 0; big += v > 1e30f; diff += memcmp(&g[i], &q->cpu[i], 4) != 0; }
    const float *r = g + 9 * 32;
    VLOG("turf diag: frame %llu f85fe649's depth grid (c0[49] = NVN compute storage slot 0, + 5488, 32x18 floats) at its dispatch: min %g max %g, %u of %u cells 0, %u above 1e30; row 9 cells 0/4/8/12/16/20/24/31: %g %g %g %g %g %g %g %g "
         "(cells 0 = every tile dropped but those at the camera); the guest RAM's copy at the dispatch (CPU): min %g max %g, %u cells 0; GPU != CPU in %u cells; DM_VK_TURF_GRID_SYNC=%d: %llu written, %llu skipped (GPU write pending)",
         (unsigned long long)q->frame, mn, mx, z, TDG_GRID_N, big, r[0], r[4], r[8], r[12], r[16], r[20], r[24], r[31], q->cpu_min, q->cpu_max, q->cpu_z, diff,
         (int)VKA_ENV("DM_VK_TURF_GRID_SYNC", 1), (unsigned long long)g_tdg_gs[0], (unsigned long long)g_tdg_gs[1]);
    g_tdg_gs[0] = g_tdg_gs[1] = 0;
    free(q);
}
// DM_VK_TURF_GRID_SYNC=1 (live, default 1; 0 = as before): f85fe649 reads the grid as the GPU should see it here (vka_tex_gw_read: guest RAM with the copies, fills and inline
// updates recorded before it), written into placed guest RAM just before the dispatch. Equal bytes change nothing; a range with a GPU write still pending (d6abafc8, the last
// f85fe649) is left alone, its bytes are newer. (p26: the grid line showed 533 of 576 cells 0 on the GPU and valid depths on the CPU; that GPU copy was read back after a later
// fence, from a scratch block already reused: vka_rec_fence and the static readback below. Whether the GPU really sees zeros is what the line says from p27 on.)
static void tdg_cs0(const vka_dstate *d, const vka_shader *sh) {
    tdg_cs0_body(d, sh);
    uint64_t ga = tdg_sb(d, sh, 5); VkBuffer b; VkDeviceSize o;   // cp_s3: c0[49] in f85fe649 (NVN compute storage slot 0)
    if (!ga || !vka_addr(ga + TDG_GRID_OFF, TDG_GRID_N * 4, &b, &o, NULL) || (o & 3)) return;
    uint64_t f = vka_frame();
    if (VKA_ENV("DM_VK_TURF_DIAG", 0) && (!g_tdg_grid_logged || f >= g_tdg_grid_logged + 300)) {
        static vka_span sp; static int have;   // (a block of its own: a scratch block is reused once its submission is done, before the line is read)
        if (!have) have = vka_static(TDG_GRID_N * 4, 16, &sp) ? 1 : -1;
        tdg_gq *q = have > 0 ? malloc(sizeof *q) : NULL;
        if (q) {
            g_tdg_grid_logged = f; q->frame = f; q->g = (const float *)sp.ptr; q->cpu_min = 3.4e38f; q->cpu_max = -3.4e38f; q->cpu_z = 0;
            if (!cpu_read(ga + TDG_GRID_OFF, q->cpu, sizeof q->cpu)) memset(q->cpu, 0, sizeof q->cpu);
            for (unsigned i = 0; i < TDG_GRID_N; i++) { float v = q->cpu[i]; q->cpu_min = v < q->cpu_min ? v : q->cpu_min; q->cpu_max = v > q->cpu_max ? v : q->cpu_max; q->cpu_z += v == 0; }
            vka_barrier(g_cb); VkBufferCopy c = {o, sp.off, TDG_GRID_N * 4}; vk.vkCmdCopyBuffer(g_cb, b, sp.buf, 1, &c); vka_barrier(g_cb);
            vka_after(vka_rec_fence(), tdg_grid_log, q);   // (this submission's fence: done = the copy is in sp)
        }
    }
    if (VKA_ENV("DM_VK_TURF_OCC_PASS", 0)) { vka_barrier(g_cb); vk.vkCmdFillBuffer(g_cb, b, o, TDG_GRID_N * 4, 0x7f7fffffu); vka_barrier(g_cb); }
    else if (VKA_ENV("DM_VK_TURF_GRID_SYNC", 1)) {
        static uint32_t gw[TDG_GRID_N];
        int k = vka_tex_gw_read_placed(ga + TDG_GRID_OFF, sizeof gw, gw);
        if (k && UB.n) ub_apply(ga + TDG_GRID_OFF, gw, sizeof gw);   // (inline updates still deferred: rd_cb's order)
        if (!k) g_tdg_gs[1]++;
        else { vka_barrier(g_cb); vk.vkCmdUpdateBuffer(g_cb, b, o, sizeof gw, gw); vka_barrier(g_cb); g_tdg_gs[0]++; }
    }
}
static void tdg_draw(const vka_dstate *d, const p_draw *dw) {
    uint64_t f = vka_frame(); g_tdg.due = 0;
    int every = VKA_ENV("DM_VK_TURF_DIAG", 0); if (every == 1) every = 300;   // DM_VK_TURF_DIAG=<n> (n > 1): every n frames, for a lawn that shows only at times
    if (!every || (g_tdg.logged && f < g_tdg.logged + (uint64_t)every)) return;
    g_tdg.logged = f; g_tdg.due = 1;
    const vka_range *ms = d->b.ssbo[7]; uint64_t hdr = ms[2].addr, vb = 0, vsz = 0;
    unsigned hb = VKA_UG_MESH(g_tdg.mkey) ? 4u : g_tdg.mkey == VKA_TURF_MESH ? 3u : 2u;   // the vertex shader's binding over the header (cp_s0): 4 in the undergrowth's, 3 in 4c7d6be5, 2 in the lawn's
    for (int i = 0; i < g_wk.n[0]; i++) if (g_wk.r[0][i].what == VKA_R_BUF && g_wk.r[0][i].binding == hb) { vb = g_wk.r[0][i].addr; vsz = g_wk.r[0][i].size; }
    int cov = -1; for (int r = 0; r < 16 && cov < 0; r++) if (g_tdg.cs[r].addr && hdr >= g_tdg.cs[r].addr && hdr + 16 <= g_tdg.cs[r].addr + g_tdg.cs[r].size) cov = r;
    VLOG("turf diag: frame %llu: mesh %016llx, header (mesh storage slot 2, c0 0x790) %#llx size %#llx; vertex binding %u (cp_s0) %#llx size %#llx, %s the header; mesh slots 0 %#llx 1 %#llx 3 %#llx; "
         "indirect arguments %#llx; 60dd0e6e's storage slot over the header %d (-1: none; its slots 0-3 %#llx %#llx %#llx %#llx); task shader %016llx (dropped), task slots 0-3 %#llx %#llx %#llx %#llx",
         (unsigned long long)f, (unsigned long long)g_tdg.mkey, (unsigned long long)hdr, (unsigned long long)ms[2].size, hb, (unsigned long long)vb, (unsigned long long)vsz,
         vb && hdr >= vb && hdr + 16 <= vb + vsz ? "covers" : "does NOT cover", (unsigned long long)ms[0].addr, (unsigned long long)ms[1].addr, (unsigned long long)ms[3].addr,
         (unsigned long long)dw->ind, cov, (unsigned long long)g_tdg.cs[0].addr, (unsigned long long)g_tdg.cs[1].addr, (unsigned long long)g_tdg.cs[2].addr, (unsigned long long)g_tdg.cs[3].addr,
         (unsigned long long)g_tdg.task, (unsigned long long)d->b.ssbo[6][0].addr, (unsigned long long)d->b.ssbo[6][1].addr, (unsigned long long)d->b.ssbo[6][2].addr, (unsigned long long)d->b.ssbo[6][3].addr);
    vka_span sp; if (!vka_scratch(128 + 384, 4, &sp)) return;
    uint32_t *p = (uint32_t *)sp.ptr; for (int i = 0; i < 128; i++) p[i] = ~0u;
    VkBuffer b; VkDeviceSize o; int miss = 0;
    if (R.on) vka_rp_end();   // (a copy only outside a pass; the draw opens it again)
    vka_barrier(g_cb);
    if (hdr && vka_addr(hdr, 16, &b, &o, NULL) && !(o & 3)) { VkBufferCopy c = {o, sp.off, 16}; vk.vkCmdCopyBuffer(g_cb, b, sp.buf, 1, &c); } else miss = 1;
    if (dw->ind && vka_addr(dw->ind, 12, &b, &o, NULL) && !(o & 3)) { VkBufferCopy c = {o, sp.off + 16, 12}; vk.vkCmdCopyBuffer(g_cb, b, sp.buf, 1, &c); } else miss = 1;
    for (int l = 0; l < 2; l++) {   // 60dd0e6e's list headers (its slots 2 / 3) as they stand at this draw: count at +12
        uint64_t a = g_tdg.cs[2 + l].addr;
        if (a && vka_addr(a, 16, &b, &o, NULL) && !(o & 3)) { VkBufferCopy c = {o, sp.off + 32 + 16 * (VkDeviceSize)l, 16}; vk.vkCmdCopyBuffer(g_cb, b, sp.buf, 1, &c); }
        if (a && vka_addr(a + 16, 192, &b, &o, NULL) && !(o & 3)) { VkBufferCopy c = {o, sp.off + 128 + 192 * (VkDeviceSize)l, 192}; vk.vkCmdCopyBuffer(g_cb, b, sp.buf, 1, &c); }   // its first 4 records
    }
    // one step up: f85fe649's tile list (60dd0e6e's input) and 60dd0e6e's indirect group counts, as they stand at this draw (lawn only at times: which stage is empty)
    if (g_tdg.f85_out && vka_addr(g_tdg.f85_out, 16, &b, &o, NULL) && !(o & 3)) { VkBufferCopy c = {o, sp.off + 64, 16}; vk.vkCmdCopyBuffer(g_cb, b, sp.buf, 1, &c); }
    if (g_tdg.cs_ind && vka_addr(g_tdg.cs_ind, 12, &b, &o, NULL) && !(o & 3)) { VkBufferCopy c = {o, sp.off + 80, 12}; vk.vkCmdCopyBuffer(g_cb, b, sp.buf, 1, &c); }
    p[7] = (uint32_t)miss;
    vka_barrier(g_cb);
    tdg_rb *q = malloc(sizeof *q); if (!q) return;
    q->frame = f; q->p = p; q->ind = g_tdg.cs_ind; memcpy(q->g, g_tdg.cs_g, sizeof q->g); vka_after(vka_rec_fence(), tdg_rb_log, q);   // (the submission's end makes the copy visible to the host, as DM_VK_IND_PEEK)
}
static void draw_body(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di) {
    if ((!dw && !di) || !g_cb || !draws_on() || !statics()) { g_skipped++; return; }
    if (RUN.open && RUN.fast && di && !dw && g_inst_on && inst_fast(d, rt, has_rt, sc, has_sc, di)) {   // DM_VK_INSTANCE: the run's next object, no walk
        if (VKA_ENV("DM_VK_SHADER_STATS", 0) && g_ss_last >= 0) { ss_ent *e = &g_ss[g_ss_last]; e->draws++; e->joined++; e->inst++; e->verts += di->count > 0 ? di->count : 0; ss_tick(); }
        return;
    }
    if (!d->inited) vka_dstate_reset(d);
    uint64_t mdi = dw ? dw->mdi_cnt : di->mdi_cnt; int mdi_i = dw ? dw->mdi_i : di->mdi_i; uint32_t mdi_n = 0, mdi_st = 0;
    if (mdi && vka_mdi_gpu(di != NULL, dw ? dw->mdi_n : di->mdi_n, dw ? dw->mdi_stride : di->mdi_stride)) {   // made whole at its first record, the count read by the GPU
        if (mdi_i) return;   // (vka_exec.c passes the later records over)
        mdi_n = dw ? dw->mdi_n : di->mdi_n; mdi_st = dw ? dw->mdi_stride : di->mdi_stride;
        static _Atomic int logged; if (!atomic_exchange(&logged, 1)) VLOG("indirect-count multi-draws: each made whole at its first record, its count read by the GPU (vkCmdDraw*IndirectCount; DM_VK_MDI_GPU=0: read on the CPU at replay)");
    } else if (mdi) { uint32_t cnt = 0; if (!cpu_read(mdi, &cnt, 4) || (uint32_t)mdi_i >= cnt) { vka_rtlog_skip(rt, has_rt, d, "not drawn: past its multi-draw's count as the CPU reads it"); return; }   // past the multi-draw's count (read now: a count the GPU writes in this submission is not seen)
               VRED_ONCE("indirect-count multi-draws read their count on the CPU at replay (no drawIndirectCount, a stride it does not take, or DM_VK_MDI_GPU=0)"); }
    d->b.base_instance = (uint32_t)(dw ? dw->base_instance : di->base_instance);
    vka_shader *sh[VKA_NSTAGE] = {0}; unsigned bad = 0;
    PT(0);
    // An NVN2 mesh draw (nvnCommandBufferDrawMeshTasks, hle_nvn.c): the task (optional) and mesh shaders of one program, the fragment stage's shader, in a mesh pipeline
    // (vka_pso.c pstate_fill) drawn with vkCmdDrawMeshTasksEXT: no vertex input, primitive type or index buffer
    int mesh = dw && dw->prim == NVN_PRIM_MESH;
    uint32_t turf_n = 0, lawn_args = 0; g_turf_on = 0; g_turf_src = 7; g_lawn_arena = 0;   // DM_VK_TURF_VS: the turf blades to draw as instances (vka_turf.h)
    memu_ent *memu_e = NULL;   // a mesh draw through compute (vka_memu_draw.inc): drawn as a vertex draw of the arena
    int eq_relax = 0;   // mesh_cut: EQUAL drawn as LEQUAL
    uint32_t vpc_df = 0;   // vtx_cut: EQUAL drawn as this func, with depth writes
    const prog_t *mtp = mesh ? (d->bst[7] ? d->bst[7] : d->bst[1]) : NULL;   // the counter's program (the mesh program, else the pixel stage's: it holds the mesh shader then)
    if (mesh) mesh_tally(mtp, 0);
    int turf_take = 0;   // DM_VK_TURF_VS: this draw's refused turf mesh shader is taken over
    uint8_t turf_fsv = 0;   // DM_VK_TURF_DIAG: its pixel variant
    int tfc = 0;   // this draw captures transform feedback (vka_tf.c)
    if (mesh) {
        if (!V.mesh && !V.memu && vka_mesh_vs_on()) { vka_turf_tick(); g_turf.mesh++; }
        if (!V.mesh && !V.memu && vka_grass_mesh_on()) {   // DM_OOT_GRASS=2: the skipped foliage draw's task inputs, logged (vka_grass.h); class as mesh_tally just cached it
            uint64_t sr = mtp ? mtp->serial : 0; int h = (int)((sr ^ sr >> 6) & 63);
            vka_grass_mesh_note(d, dw, sr && g_mcls[h].serial == sr && g_mcls[h].cls == 1);
        }
        if (!V.mesh && !V.memu && !vka_mesh_vs_on()) SKIPD(VKS_MESH, "mesh draw (nvnCommandBufferDrawMeshTasks) on a device without VK_EXT_mesh_shader (or DM_VK_MESH=0): skipped");
        // The program whose task and mesh shaders run: the fragment stage's when it has a mesh shader (a program's stages are bound together), else the one bound at the
        // mesh stage bit. Task and mesh come from the same program (a program's task shader feeds its own mesh shader)
        const prog_t *mp = d->bst[7];
        { vka_shader *m = NULL; unsigned b2 = 0; if (d->bst[1] && d->bst[1] != mp && resolve(d->bst[1], 7, &m, &b2) && (m || (b2 & 1u << 7))) mp = d->bst[1]; }
        if (!resolve(mp, 6, &sh[6], &bad) || !resolve(mp, 7, &sh[7], &bad) || !resolve(d->bst[1], 1, &sh[1], &bad)) SKIP("mesh draw skipped: no shader library");
        // DM_VK_TURF_VS: every task / mesh shader is refused on this device (vka_shader.c refusal), the turf one too; its entry still makes the vertex shader (vka_turf.h)
        if (bad && !(bad & ~(1u << 6 | 1u << 7)) && !V.mesh && !V.memu && vka_mesh_vs_on()) {
            vka_shader *m = vka_prog_refused(mp, 7);
            if (m && !vka_turf_take(m) && vka_modell_on()) modell_miss(m->key);   // DM_VK_MODELL_VS: a Model mesh shader its table lacks, named once
            if (vka_turf_take(m)) { g_tdg.mkey = m->key; if (VKA_ENV("DM_VK_TURF_DIAG", 0)) { vka_shader *t6 = vka_prog_refused(mp, 6); g_tdg.task = t6 ? t6->key : 0; } sh[7] = m; sh[6] = NULL; bad = 0; turf_take = 1; g_turf.ms++; }
        }
        if (bad && vka_modell_on() && g_mcls_last == 0) {   // DM_VK_MODELL_VS: each Model mesh shader whose draw a refused or missing shader drops, named once (12.12.: 14 a frame)
            vka_shader *m7 = vka_prog_refused(mp, 7), *p1 = vka_prog_refused(d->bst[1], 1); uint64_t k = m7 ? m7->key : 0; static uint64_t seen[16]; static int ns; int i = 0;
            while (i < ns && seen[i] != k) i++;
            if (i == ns && ns < 16) { seen[ns++] = k; VRED("model mesh as VS: Model draw (mesh %016llx) not drawn: shader bits %#x refused or missing%s, pixel %016llx", (unsigned long long)k, bad,
                                                           (bad & VKA_BAD_MISSING) ? " (missing from the library)" : "", p1 ? (unsigned long long)p1->key : 0ull); }
        }
        if (bad) { MW(1); g_skipped++; SKIP_COUNT(bad); return; }   // a refused or missing shader (logged when it was made; a missing one is not the device's: vka_skipwarn.h)
        if (!sh[7]) { MW(0); SKIP("mesh draw with no mesh shader bound: skipped"); }
        if (!turf_take && vegetation_cut(d, sh)) { MW(6); return; }   // (DM_VK_TURF_VS asks for the lawn: DM_VK_VEGETATION=0 does not drop it)
        // Diagnostics: DM_VK_MESH_LOG=1 logs each (task, mesh, pixel) shader triple once with its first draw's workgroups; DM_VK_MESH_SKIP=<mesh key>,... skips the mesh
        // draws of those mesh shaders (a wrong mesh draw found by taking draws away in a replay)
        if (VKA_ENV("DM_VK_MESH_LOG", 0)) { static uint64_t seen[256][2]; static int ns; uint64_t a = sh[7]->key, b = sh[1] ? sh[1]->key : 0; int k = 0;
            while (k < ns && !(seen[k][0] == a && seen[k][1] == b)) k++;
            if (k == ns && ns < 256) { seen[ns][0] = a; seen[ns++][1] = b;
                VLOG("mesh draw: task %016llx mesh %016llx pixel %016llx, %s %d workgroups%s", sh[6] ? (unsigned long long)sh[6]->key : 0ull, (unsigned long long)a, (unsigned long long)b,
                     dw->ind ? "indirect" : "direct", dw->count, (sh[7]->e->flags & DMSH_VK_F_MESH_PRIM) ? ", per-primitive outputs" : ""); } }
        { const char *sk = VKA_ENV_STR("DM_VK_MESH_SKIP"); char hex[17]; snprintf(hex, sizeof hex, "%016llx", (unsigned long long)sh[7]->key);
          if (sk && *sk && strstr(sk, hex)) { MW(7); g_skipped++; return; } }
        if (V.memu) { vka_memu_sh *mi = vka_memu_of(sh[7]); if ((mi && vka_memu_model_only(&mi->L)) || memu_foliage_only_drop(sh[7])) { g_skipped++; return; } }   // (DM_VK_MESH_EMU_MODEL_ONLY / _FOLIAGE_ONLY)
        { int c = mesh_cut(d, rt, has_rt, sh[7]->key, dw->ind, sh[1]);   // profile mesh_prepass_cut (a workaround)
          if (c < 0) { prepass_side(d, rt, has_rt, sc, has_sc, dw, sh); g_skipped++; return; }
          eq_relax = c == 1 || (c >= 2 && ((!V.mesh && !V.memu) || !prepass_draw(d, rt, has_rt, sc, has_sc, dw, c - 2))); }   // (no mesh pipeline: DM_VK_TURF_VS draws its own depth)
        if (g_fs_sub) sh[1] = g_fs_sub;   // prepass_draw's depth: the prepass's pixel shader, its inputs moved for this mesh module
        if (d->bst[6] && d->bst[6] != mp) VRED_ONCE("mesh draw: a program bound at the task stage bit apart from the mesh program; drawn with the mesh program's own task shader, if any");
        // A pixel shader with per-primitive inputs reads what its mesh shader writes per primitive (Vulkan matches only equally decorated interfaces). The other way round
        // (a mesh shader with per-primitive outputs, a pixel shader without the decoration: vk_android_build.py leaves a pixel shader also drawn with vertex shaders per
        // vertex) the flags cannot tell whether it reads those locations: a red line
        if (sh[1] && (sh[1]->e->flags & DMSH_VK_F_MESH_PRIM) && !(sh[7]->e->flags & DMSH_VK_F_MESH_PRIM) && (MW(5), 1))
            SKIP("mesh draw: pixel shader %016llx reads per-primitive inputs that mesh shader %016llx does not write: skipped", (unsigned long long)sh[1]->key, (unsigned long long)sh[7]->key);
        if (sh[1] && !(sh[1]->e->flags & DMSH_VK_F_MESH_PRIM) && (sh[7]->e->flags & DMSH_VK_F_MESH_PRIM))
            VRED_ONCE("mesh draw: mesh shader %016llx writes per-primitive outputs and pixel shader %016llx has no per-primitive inputs: any it reads there are undefined", (unsigned long long)sh[7]->key, (unsigned long long)sh[1]->key);
        if (dw->first && !V.memu) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("mesh draw with first workgroup %d (count %d): drawn from 0 (the translated task / mesh shaders read their workgroup index with no base; open)", dw->first, dw->count); }
        if (!dw->ind && dw->count <= 0) { MW(2); return; }
        if (d->tf_on) VRED_ONCE("transform feedback with a mesh draw: drawn without capture");
        if (V.memu) {   // through compute: its mesh work was done before the pass opened; it draws the arena with the mesh shader's vertex shader
            memu_e = memu_find();
            if (!memu_e) { vka_memu_n_skip++; SKIP("mesh draw through compute that the look-ahead did not prepare: skipped"); }
            if (!memu_e->ok) { g_skipped++; g_skip_dev[VKS_SHADER]++; return; }   // (logged where its shaders were refused)
            if (memu_e->ms != sh[7] || memu_e->ts != sh[6]) {   // the look-ahead's state at this draw was not the replay's: its compute work and vertex shader are another program's
                vka_memu_n_skip++;
                SKIP("mesh draw through compute prepared for mesh %016llx, drawn with mesh %016llx (the look-ahead's state differed): skipped", memu_e->ms ? (unsigned long long)memu_e->ms->key : 0ull, (unsigned long long)sh[7]->key);
            }
            sh[0] = memu_e->vs; sh[6] = sh[7] = NULL; mesh = 0;
        } else if (!V.mesh) {   // DM_VK_TURF_VS: only the turf mesh shader, drawn as a vertex shader (vka_turf.h); every other mesh draw skipped as before
            vka_shader *tv = vka_turf_vs(sh[7]);
            if (!tv && (MW(3), 1)) SKIPD(VKS_MESH, "mesh draw (nvnCommandBufferDrawMeshTasks) on a device without VK_EXT_mesh_shader (or DM_VK_MESH=0): skipped");
            turf_n = vka_turf_instances(dw, sh[7]);
            if (turf_n && g_turf_vpb == VKA_MODELL_VPB) {   // DM_VK_MODELL_MASK=<hex> (live, diagnostic; unset = all): bit i of vka_modell_tab's index i drawn, the others skipped (counted
                // as DM_VK_MESH_SKIP): which Model mesh shader draws the wrong far ground (12.12.: holes on the horizon only with MODELL_VS=1). The index list is logged once
                const char *mm = VKA_ENV_STR("DM_VK_MODELL_MASK"); int mi = vka_modell_idx(sh[7]->key);
                static int listed; if (mm && *mm && !listed) { listed = 1; char b[640]; int o = 0; for (int i = 0; i < VKA_MODELL_N && o < (int)sizeof b - 24; i++) o += snprintf(b + o, sizeof b - o, " %d=%08llx", i, (unsigned long long)(vka_modell_tab[i].key >> 32)); VLOG("model mesh as VS: DM_VK_MODELL_MASK index:%s", b); }
                if (mm && *mm && mi >= 0 && !((strtoull(mm, NULL, 16) >> mi) & 1)) { MW(7); g_skipped++; return; }
            }
            if (turf_n && g_turf_vpb == VKA_MODELL_VPB) modell_diag(d, dw, sh[7]->key);   // DM_VK_MODELL_DIAG
            if (turf_n && g_turf_vpb == VKA_MODELL_VPB && d->b.ssbo[6][0].addr && d->b.ssbo[6][0].addr != d->b.ssbo[7][0].addr && VKA_ENV("DM_VK_MODELL_TASKBIND", 0))
                { g_turf_src = 6; g_turf.mtask++; }   // DM_VK_MODELL_TASKBIND (vka_turf.h)
            if (turf_n && g_turf_vpb == VKA_MODELL_VPB) turf_n = modell_trim(d, sh[7]->key, turf_n);   // DM_VK_MODELL_TRIM + the drawn / dropped line
            if (turf_n && g_turf_vpb == VKA_MODELL_VPB && (g_turf_first & VKA_MODELL_CULL_BIT)) modell_cull_count(d, turf_n);   // DM_VK_MODELL_CULL's log counts
            if (turf_n && vka_lawn_kind(sh[7]->key) >= 0) {   // DM_VK_RASEN_CS / DM_VK_UG_CS: finished vertices, if the look-ahead made them
                memu_ent *E = memu_find();
                if (E && E->ok && E->ms == sh[7]) { tv = E->vs; turf_n = E->n; g_turf_first = E->base; g_lawn_arena = 1; lawn_args = E->args; LW.drawn++; } else { int vka_memu_covered(void); LW.fell++; LW.fell_cov += vka_memu_covered() != 0; }
                uint64_t f = vka_frame(); if (!LW.f0) LW.f0 = f;
                else if (f >= LW.f0 + 300) { VLOG("lawn through compute (DM_VK_RASEN_CS): frame %llu: %llu draws from the arena, %llu through the vertex shader (not prepared; %llu of them inside a look-ahead's reach), %llu dispatches",
                                                  (unsigned long long)f, (unsigned long long)LW.drawn, (unsigned long long)LW.fell, (unsigned long long)LW.fell_cov, (unsigned long long)LW.disp); LW.f0 = f; LW.drawn = LW.fell = LW.fell_cov = LW.disp = 0; }
            }
            if (!turf_n && (MW(4), 1)) SKIPD(VKS_MESH, "indirect Model mesh draw (DM_VK_MODELL_VS draws direct ones only): skipped");
            g_turf_on = 1; { uint64_t h = d->b.ssbo[7][2].addr; int k = 0; while (k < 4 && g_tdg.hdr[k] != h) k++; if (h && k == 4) g_tdg.hdr[g_tdg.hi++ & 3] = h; } sh[0] = tv; sh[6] = sh[7] = NULL; mesh = 0;
            if (d->ds.df == NVN_DEPTH_FUNC_EQUAL) vpc_df = NVN_DEPTH_FUNC_LEQUAL;   // its prepass (839241636) is not drawn: the blades write their own depth
        }
        mesh_tally(mtp, 1);   // past every skip of the mesh path
    } else {
        for (int st = 0; st < 5; st++) if (!resolve(d->bst[st], st, &sh[st], &bad)) SKIP("draw skipped: no shader library");
        if (bad) { g_skipped++; SKIP_COUNT(bad); return; }   // a refused or missing shader (logged when it was made; a missing one is not the device's: vka_skipwarn.h)
        if (!sh[0]) SKIP("draw with no vertex shader bound: skipped");
        if (sh[1] && (sh[1]->e->flags & DMSH_VK_F_MESH_PRIM)) SKIP("pixel shader %016llx reads per-primitive mesh outputs and is drawn with a vertex shader: skipped", (unsigned long long)sh[1]->key);
        // Transform feedback is captured where it can be (vka_tf.c): the draw then takes the vertex shader's capture variant. Where it cannot (the reason is logged once
        // there), the draw is made as before: skipped under rasterizer discard, else drawn without capture
        if (d->tf_on && !g_pp_side) { vka_shader *tv = vka_tf_capture(sh, d, dw, di); if (tv) { sh[vka_tf_stage()] = tv; tfc = 1; } }   // (the vertex shader's variant, or the geometry shader's: xfb_gs)
        if (d->rast_discard && d->tf_on && !tfc) SKIP("transform feedback not captured (the reason is logged once, above): the draw is skipped");
        if (d->tf_on && !tfc) VRED_ONCE("transform feedback not captured (the reason is logged once, above): the draw is drawn without capture");
        vpc_df = vtx_cut(d, rt, has_rt, di, sh);   // DM_VK_PREPASS_CUT
        if (vpc_df == (uint32_t)-1) { g_skipped++; return; }
    }
    // DM_VK_DRAW_SKIP_KEY=<pixel shader key>,... (diagnostic, live): the draws of those pixel shaders are not drawn (their pass still opens and clears), to see a pass's share
    // of the picture. Live because a restart cannot reach every place: Ocarina of Time loads a child's field save in Link's house
    // DM_VK_SMAA_SKIP=1 (live, default 0): Ocarina of Time's SMAA edge (0b35a945d761a4c7) and blend-weight (e9e73df1d5aad999) draws (agl_ndsr.pck, SMAA_For_NDSR) are
    // not drawn once the NDSR bypass runs: only the network's input step reads their weights, and its dispatches are skipped (ndsr_key), so the picture is the same.
    // Before the first bypass (title, other games) they draw. The neighbourhood blend (40187744..., the game's own SMAA path, filter_aa) is not touched
    if (g_ndsr_seen && sh[1] && (sh[1]->key == 0x0b35a945d761a4c7ull || sh[1]->key == 0xe9e73df1d5aad999ull) && VKA_ENV("DM_VK_SMAA_SKIP", 0)) { g_skipped++; return; }
    { const char *sk = VKA_ENV_STR("DM_VK_DRAW_SKIP_KEY");
      if (sk && sk[0] && sh[1]) { char hex[17]; snprintf(hex, sizeof hex, "%016llx", (unsigned long long)sh[1]->key); if (strstr(sk, hex)) { g_skipped++; return; } } }
    if (pe_skip(rt, has_rt, sh[1] ? sh[1]->key : 0)) { g_skipped++; return; }   // DM_VK_PASS_EVERY_KEY (above the classic render passes)
    g_tm_nd++;   // (DM_VK_TILE_MEM: a draw after a discard in the same pass)
    // DM_VK_MIN_VERTS=<n> (live, default 0 = off): a direct, depth-tested vertex draw of n vertices or fewer (count Ã instances) is not drawn. PowerVR pays ~11 us of GPU a
    // draw whatever its size (Ocarina of Time, Hyrule Field, 2026-11-23); UI, text and post effects (no depth test) and indirect / mesh draws are never touched. An object's
    // depth prepass and colour draw have the same count, so both go together. shortcut: drops near small parts too; the clean form is "small and far" in the game's culling
    { int mv = (int)VKA_ENV("DM_VK_MIN_VERTS", 0);
      if (mv > 0 && !mesh && d->ds.dt) { int ind = dw ? dw->ind : di->ind; long long nv = (long long)(dw ? dw->count : di->count) * (dw ? dw->instances : di->instances);
          if (!ind && nv > 0 && nv <= mv) { g_skipped++; return; } } }
    // DM_VK_MIN_VERTS_SCENE=<n> (live, default 0 = off): as DM_VK_MIN_VERTS, only in the scene pass (g_mvs_scene), so shadow, probe, post and UI passes keep their small
    // draws (Link's shadow; the global form took it, 2026-11-29). Indexed draws count indices × instances
    if (g_mvs_scene && !mesh && d->ds.dt) { int mv = (int)VKA_ENV("DM_VK_MIN_VERTS_SCENE", 0); uint64_t ind = dw ? dw->ind : di->ind; int in = dw ? dw->instances : di->instances;
        long long nv = (long long)(dw ? dw->count : di->count) * (in > 0 ? in : 1);
        // DM_VK_MIN_VERTS_SCENE_INST=0 (live): instanced draws (in > 1) are kept. DM_VK_MIN_VERTS_KEEP=<vs or fs key>,... (live): those draws are kept (far trees)
        if (mv > 0 && !ind && nv > 0 && nv <= mv && (in <= 1 || VKA_ENV("DM_VK_MIN_VERTS_SCENE_INST", 1))) {
            uint64_t kv = sh[0] ? sh[0]->key : 0, kf = sh[1] ? sh[1]->key : 0; const char *kk = VKA_ENV_STR("DM_VK_MIN_VERTS_KEEP");
            if (kk && kk[0]) { char hv[17], hf[17]; snprintf(hv, sizeof hv, "%016llx", (unsigned long long)kv); snprintf(hf, sizeof hf, "%016llx", (unsigned long long)kf);
                if ((kv && strstr(kk, hv)) || (kf && strstr(kk, hf))) goto mvs_keep; }
            mvs_note(kv, kf, nv); g_mvs_skip++; g_skipped++; return;
        }
      mvs_keep:; }
    if (d->poly.cull == NVN_FACE_FRONT_AND_BACK && !d->rast_discard) { vka_rtlog_skip(rt, has_rt, d, "not drawn: both faces culled"); return; }
    if (!g_pp_side) rd_run(d);   // rasterizer-discard runs (above draw_body)
    int prim = dw ? dw->prim : di->prim, expand = 0;
    VkPrimitiveTopology topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;   // (a mesh pipeline's: every translated mesh shader outputs triangles)
    if (memu_e) topo = memu_e->points ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    else if (!mesh && !turf_n) {
        topo = topology(prim, &expand);
        if (expand < 0) SKIP("primitive type %d not on Vulkan: the draw is skipped", prim);
        if (topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST) {
            if (!V.tess) SKIP("tessellation requires a Vulkan device with tessellationShader");
            if (!sh[3] || !sh[4]) SKIP("tessellation requires both control and evaluation shaders");
            if (d->patch_size < 1 || d->patch_size > 32 ||
                (uint32_t)d->patch_size > V.props.limits.maxTessellationPatchSize)
                SKIP("tessellation: invalid patch size %d", d->patch_size);
        }
    }
    uint64_t ind = memu_e || turf_n ? 0 : dw ? dw->ind : di->ind;
    // Indirect counts can be written on the GPU in this submission. Keep the
    // existing strip approximation until the GPU converter handles pairs.
    if (expand == 3 && ind) { expand = 0; topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; }
    if (di && !ind && gsbp_shader(sh[2]) && gsbp_on()) {   // DM_VK_GS_BYPASS (above vka_draw)
        uint64_t key; if (gsbp_record(d, sh[2], &key)) gsbp_note(key, di);
        sh[2] = NULL;
    }
    // A geometry shader that writes memory makes those writes in the run that claims its primitive (vka_spv_gs_claim): a zeroed word per primitive at VKA_GS_CLAIM_BINDING.
    // Primitive IDs restart with each instance and an indirect draw's count is the GPU's, so those draws take the shader as it is (each run writing)
    g_claim_words = 0;
    if (sh[2] && sh[2]->gs_fx > 0) {
        int inst_n = dw ? dw->instances : di->instances;
        if (!ind && inst_n <= 1) { int32_t c = dw ? dw->count : di->count; g_claim_words = c > 0 ? (uint32_t)c : 1; }
        else VRED_ONCE("geometry shader %016llx writes memory in an %s draw: drawn without the claim, its writes repeated by the device's runs of each primitive", (unsigned long long)sh[2]->key, ind ? "indirect" : "instanced");
    }
    // Quads or a line loop drawn indirectly. A single non-indexed quad draw is converted on the GPU (vka_exec.c qdx: its record read where the GPU draws it).
    // Every other one (indexed quads, a line loop, a multi-draw of quads, or no conversion: DM_VK_QUAD_IND=0) has its indices made on the CPU (below), so its record
    // is read there too, as the game wrote it before the submission (one the GPU writes in this same submission reads stale: a red line once). Fire Emblem: Three
    // Houses' KTGL 2D path draws some frames this way; the draws were skipped
    p_draw dwc; p_draw_idx dic;
    if (expand && ind && !(expand == 1 && dw && !dw->mdi_cnt && vka_qdx_args(ind, NULL, NULL))) {
        if (mdi_n) SKIP("an indirect-count multi-draw of quads or a line loop counted by the GPU: skipped");
        uint32_t r[5] = {0};
        if (!cpu_read(ind, r, di ? 20 : 16)) SKIP("indirect draw of quads or a line loop: its record at %#llx is not readable: skipped", (unsigned long long)ind);
        VRED_ONCE("indirect draws of quads or a line loop read their record on the CPU at replay (first: %u vertices, %u instances)", r[0], r[1]);
        if (dw) { dwc = *dw; dwc.count = (int32_t)r[0]; dwc.instances = (int32_t)r[1]; dwc.first = (int32_t)r[2]; dwc.base_instance = (int32_t)r[3]; dwc.ind = 0; dw = &dwc; }
        else { dic = *di; dic.count = (int32_t)r[0]; dic.instances = (int32_t)r[1]; dic.ibuf += (uint64_t)r[2] * (di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4); dic.base_vertex = (int32_t)r[3]; dic.base_instance = (int32_t)r[4]; dic.ind = 0; di = &dic; }
        d->b.base_instance = (uint32_t)(dw ? dw->base_instance : di->base_instance);
        ind = 0;
    }
    if (!mesh && sh[1] && skip_fs(sh[1]->key)) { g_skipped++; return; }
    if (bisect_drop(sh) || vka_cap_dry()) { g_skipped++; return; }   // (a dry capture: nothing more goes to the GPU, vka_capture.c)
    if (!mesh && VKA_ENV("DM_VK_SHADER_STATS", 0)) {
        int slot = ss_slot(sh[0]->key, sh[1] ? sh[1]->key : 1, sh[2] ? sh[2]->key : 0); g_ss_last = slot;
        if (slot >= 0) { ss_ent *e = &g_ss[slot]; int32_t c = dw ? dw->count : di->count; int inst = dw ? dw->instances : di->instances; if (inst < 1) inst = 1;
                         e->draws++; e->inst += inst; if (ind) e->ind++; else e->verts += (double)(c > 0 ? c : 0) * inst; }
        ss_tick();
    }

    PT(1);
    // The last draw's shaders' layout (layouts live as long as the device): the layout table's lock and hash a draw
    static vka_shader *lsh[VKA_NSTAGE]; static vka_layout llay; static int lok;
    vka_layout lay;
    if (lok && !memcmp(lsh, sh, sizeof lsh)) lay = llay;
    else { lok = 0; if (!vka_layout_of(sh, 0, &lay)) SKIP("draw skipped: no pipeline layout"); memcpy(lsh, sh, sizeof lsh); llay = lay; lok = 1; }
    // Images first used by this draw are made (cleared or uploaded) outside the render pass, then the pass opens over the bound targets
    PT(2); PI(-1);
    walk_all(d, sh);
    PI(0);
    uint64_t cur_frame = vka_frame(), cur_fence = vka_fence_last();
    vka_tex_rec_begin_draw(1, cur_frame, cur_fence);
    int early_out = 0, shd_cand = 0;
    const shd_snap_t *sprev = &g_shd[g_shd_idx];
    shd_snap_t *scur = &g_shd[g_shd_idx ^ 1];
    uint64_t cur_tep = 0, cur_mgen = 0; uint32_t cur_egen = 0, cur_samples = 0;
    int cur_alpha = 0, cur_dw = 0;
    if (g_early_out) {
        cur_tep = vka_tex_epoch(); cur_mgen = vka_mem_gen();
        cur_egen = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
        cur_samples = R.on ? R.samples : d->b.samples;
        cur_alpha = sh[1] && !d->rast_discard && (sh[1]->e->flags & DMSH_VK_F_ALPHA_TEST) && d->color.alpha_func && d->color.alpha_func != NVN_ALPHA_FUNC_ALWAYS;
        cur_dw = !d->rast_discard && ((R.df != VK_FORMAT_UNDEFINED && d->ds.dt && (d->ds.dw || vpc_df)) || (R.sf != VK_FORMAT_UNDEFINED && d->ds.st && (d->st_wmask[0] || d->st_wmask[1])));
        int cur_area_ok = !R.area_cut || d->rast_discard;
        if (!cur_area_ok && has_sc) {
            int64_t x1 = (int64_t)sc->x + sc->w, y1 = (int64_t)sc->y + sc->h;
            if (x1 > R.full_w) x1 = R.full_w; if (y1 > R.full_h) y1 = R.full_h;
            cur_area_ok = x1 <= (int64_t)R.area.extent.width && y1 <= (int64_t)R.area.extent.height;
        }
        if (sprev->valid && sprev->elig && lay.push && !g_inst_on && !(sh[0] && sh[0]->memu == 2) && !(sh[2] && sh[2]->gs_fx > 0) && !g_fs_sub && g_pd[0].n > 0
            && R.on == 1 && g_rp_epoch == sprev->rp_epoch && g_pass_keep && !g_nfbs && !PC.n && cur_area_ok && rt_same(rt, has_rt, &R.rt)
            && !(cur_dw && R.dread) && cur_dw == sprev->dw_
            && g_vtx_pend_src == sprev->vtx_pend_src && R.bar_pending == sprev->bar_pending && !UB.n && !sprev->ub_n
            && cur_tep == sprev->tex_epoch && cur_mgen == sprev->mem_gen && cur_egen == sprev->env_gen
            && cur_frame == sprev->frame && cur_fence == sprev->fence && d->rast_discard == sprev->rast_discard
            && cur_alpha == sprev->alpha_act && (!cur_alpha || !memcmp(&d->alpha_ref, &sprev->alpha_ref, 4))
            && !vka_nan_on() && !(sh[1] && !d->rast_discard && vka_texstats_probe(sh[1]->key))
            && !VKA_ENV_STR("DM_VK_DRAW_WATCH") && !VKA_ENV_STR("DM_VK_BUF_POKE")) {
            early_out = 1;
            for (int st = 0; st < VKA_NSTAGE; st++) {
                if (!shd_stage_same(sprev, st, sh[st], d, cur_samples, cur_tep, cur_mgen)) { early_out = 0; break; }
            }
        }
        if (early_out) {
            g_eo_hits++;
            d->b.samples = R.samples;
            goto eo_after_tex_masks;
        }
        g_eo_miss++;
        shd_cand = lay.push && !g_inst_on && !(sh[0] && sh[0]->memu == 2) && !(sh[2] && sh[2]->gs_fx > 0) && !g_fs_sub
                   && !UB.n && !g_nfbs && !PC.n
                   && g_drv_memo && g_drv_stamp && VKA_ENV("DM_VK_PUSH_DEDUP", 1) && VKA_ENV("DM_VK_TEX_MEMO", 1);
        if (shd_cand) {
            scur->elig = 1; scur->rast_discard = d->rast_discard; scur->alpha_act = cur_alpha;
            memcpy(&scur->alpha_ref, &d->alpha_ref, 4); scur->base_inst = d->b.base_instance; scur->env_gen = cur_egen;
            scur->tex_epoch = cur_tep; scur->mem_gen = cur_mgen; scur->frame = cur_frame; scur->fence = cur_fence; scur->s_push = d->s_push;
        } else scur->elig = 0;
    }
    int any_pending = 0, any_write = (sh[2] && sh[2]->gs_fx > 0);
    int any_bar_haz = any_write, any_depth_pre = 0, vtx_pend_hit = 0;
    uint64_t st_um[VKA_NSTAGE] = {0}, st_sm[VKA_NSTAGE] = {0};
    int tex_retype_on = VKA_ENV("DM_VK_TEX_RETYPE", 1) != 0;
    int tbuf_fast = VKA_ENV("DM_VK_TBUF_FAST", 0) != 0;
    int vtx_check = g_vtx_pend_src != 0;
    uint64_t scan_rp_ep = g_rp_epoch;
    g_wpre.rp_epoch = scan_rp_ep; g_wpre.active = 1; g_wpre.ok = 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        vka_shader *s = sh[st];
        if (shd_cand) {
            scur->sh[st] = s; scur->n[st] = g_wk.n[st]; scur->pool[st] = g_wk.pool[st];
            scur->st_bad[st] = 0; scur->uses_b0[st] = 0; scur->uses_b2[st] = 0; scur->uses_push[st] = 0;
            scur->s_ssbo[st] = d->s_ssbo[st]; scur->s_tex[st] = d->s_tex[st];
        }
        if (!s) continue;
        int n = g_wk.n[st], active_st = !(st == 1 && d->rast_discard);
        if (shd_cand && (n < 0 || g_wk.pool[st])) scur->elig = 0;
        if (active_st && (n < 0 || g_wk.pool[st])) any_bar_haz = 1;
        if (st != 1 && vtx_check && !vtx_pend_hit && (g_wk.pool[st] || n < 0)) vtx_pend_hit = 1;
        if (n <= 0) continue;
        int rg = (tex_retype_on && st != 5) ? vka_shader_tex_range(s) : -1;
        if (rg < 0 || rg >= 5) rg = -1;
        uint64_t um = 0, sm = 0, fm = 0, lo = rg >= 0 ? (uint64_t)rg * DMSH_VK_STAGE_BINDINGS : 0;
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < n; i++) {
            const vka_res *rr = &r[i];
            wk_pre_t *pre = &g_wpre.r[st][i];
            pre->v = VK_NULL_HANDLE; pre->cls = -1; pre->dim0 = rr->dim;
            if (shd_cand) {
                if (rr->what == VKA_R_GMEM_LOG) { scur->st_bad[st] = 1; scur->elig = 0; }
                else if (rr->what == VKA_R_DRV) {
                    if (rr->bank == 0) scur->uses_b0[st] = 1;
                    else if (rr->bank == 2) scur->uses_b2[st] = 1;
                    else if (rr->bank == DMSH_PUSH_BANK) scur->uses_push[st] = 1;
                    else { scur->st_bad[st] = 1; scur->elig = 0; }
                }
            }
            if (active_st && ((rr->flags & DMSH_VK_BF_RW) || rr->what == VKA_R_IMG || rr->what == VKA_R_GMEM_LOG)) {
                any_write = 1; any_bar_haz = 1;
            }
            if (rr->tid && (rr->what == VKA_R_TEX || rr->what == VKA_R_IMG || rr->what == VKA_R_TBUF)) {
                if (rr->what == VKA_R_TEX) {
                    if (!tbuf_fast && !any_pending && vka_tbuf_pending(rr->tid, rr->dim)) any_pending = 1;   // DM_VK_TBUF_FAST=0: check before vmemo peek (as before)
                    VkImageView pv = VK_NULL_HANDLE; vka_img *pim = NULL; int pcls = -1, pip = 0;
                    if (vka_tex_id_peek_rec(rr->tid, rr->dim, &pv, &pcls, &pip, &pim)) {
                        pre->v = pv; pre->cls = (int8_t)pcls;
                        if (active_st && pip) { any_bar_haz = 1; if (pip == 2) any_depth_pre = 1; }
                        if (vtx_check && st != 1 && !vtx_pend_hit && pim && pend_im_has(pim)) vtx_pend_hit = 1;
                        if (rg >= 0 && !(rr->dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT)) && rr->binding >= lo && rr->binding < lo + 64 &&
                            (rr->desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || rr->desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || rr->desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)) {
                            uint64_t bit = 1ull << (rr->binding - lo);
                            if (rr->elem) fm |= bit;
                            if (pcls == 1) um |= bit; else if (pcls == 2) sm |= bit; else fm |= bit;
                        }
                    } else {
                        if (tbuf_fast && !any_pending && vka_tbuf_pending(rr->tid, rr->dim)) any_pending = 1;   // DM_VK_TBUF_FAST=1: buffer textures never land in vmemo; check only on peek miss
                        if (!any_pending && vka_tex_id_pending_rec(rr->tid, rr->dim)) any_pending = 1;
                        if (active_st && (!any_bar_haz || !any_depth_pre)) {
                            int ip = vka_tex_id_in_pass_rec(rr->tid, rr->dim);
                            if (ip) { any_bar_haz = 1; if (ip == 2) any_depth_pre = 1; }
                        }
                        if (vtx_check && st != 1 && !vtx_pend_hit) {
                            vka_img *im = vka_tex_id_img(rr->tid, g_cb);
                            if (im && pend_im_has(im)) vtx_pend_hit = 1;
                        }
                        if (rg >= 0 && !(rr->dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT)) && rr->binding >= lo && rr->binding < lo + 64 &&
                            (rr->desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || rr->desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || rr->desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)) {
                            int c = vka_tex_id_class_rec(rr->tid);
                            pre->cls = (int8_t)c;
                            uint64_t bit = 1ull << (rr->binding - lo);
                            if (rr->elem) fm |= bit;
                            if (c == 1) um |= bit; else if (c == 2) sm |= bit; else fm |= bit;
                        }
                    }
                } else {
                    if (!any_pending && rr->what == VKA_R_IMG && (vka_tex_id_pending_rec(rr->tid, rr->dim) || vka_tex_id_storage_pending(rr->tid))) any_pending = 1;
                    if (active_st && rr->what == VKA_R_TBUF && (!any_bar_haz || !any_depth_pre)) {
                        int ip = vka_tex_id_in_pass_rec(rr->tid, rr->dim);
                        if (ip) { any_bar_haz = 1; if (ip == 2) any_depth_pre = 1; }
                    }
                    if (vtx_check && st != 1 && !vtx_pend_hit) {
                        vka_img *im = vka_tex_id_img(rr->tid, g_cb);
                        if (im && pend_im_has(im)) vtx_pend_hit = 1;
                    }
                    if (rg >= 0 && rr->what == VKA_R_IMG && !(rr->dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT)) && rr->binding >= lo && rr->binding < lo + 64 &&
                        (rr->desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || rr->desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || rr->desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)) {
                        int c = vka_tex_id_class_rec(rr->tid);
                        pre->cls = (int8_t)c;
                        uint64_t bit = 1ull << (rr->binding - lo);
                        if (rr->elem) fm |= bit;
                        if (c == 1) um |= bit; else if (c == 2) sm |= bit; else fm |= bit;
                    }
                }
            }
        }
        if (rg >= 0) {
            uint64_t mixed = (um & sm) | ((um | sm) & fm);
            st_um[st] = um & ~mixed;
            st_sm[st] = sm & ~mixed;
        }
        if (shd_cand && scur->elig) memcpy(scur->r[st], g_wk.r[st], (size_t)n * sizeof(vka_res));
    }
    g_wpre.any_pending = any_pending;
    // DM_VK_DRAW_WATCH=<fragment key>,...: a draw with one of these fragment shaders logs its buffers (b storage, u uniform: guest address and size) and sampled textures (t binding:ID:serial:size:VkFormat), at most 40 lines a switch
    { const char *ww = VKA_ENV_STR("DM_VK_DRAW_WATCH"); static uint32_t wg; static int wn; char kx[17];
      uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed); if (g != wg) { wg = g; wn = 0; }
      if (ww && *ww && sh[1] && wn < 40) { snprintf(kx, sizeof kx, "%016llx", (unsigned long long)sh[1]->key);
          if (strstr(ww, kx)) { char o[1600]; size_t on = 0; o[0] = 0;
              for (int i = 0; i < g_wk.n[1] && on < sizeof o - 60; i++) { const vka_res *r = &g_wk.r[1][i];
                  if (r->what == VKA_R_BUF) on += (size_t)snprintf(o + on, sizeof o - on, " %c%u:%#llx+%#llx", r->desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ? 'b' : 'u', r->binding, (unsigned long long)r->addr, (unsigned long long)r->size);
                  else if (r->what == VKA_R_TEX && r->tid) { vka_img *im = vka_tex_id_img(r->tid, g_cb);   // sampled textures: format and size (a lightmap or probe read wrong shows here)
                      on += (size_t)snprintf(o + on, sizeof o - on, " t%u:%d:s%llu:%ux%u:f%d", r->binding, (int)r->tid, im ? (unsigned long long)im->serial : 0ull, im ? im->w : 0u, im ? im->h : 0u, im ? (int)im->f.vk : 0); } }
              wn++; VLOG("draw watch %s (vertex %016llx):%s", kx, sh[0] ? (unsigned long long)sh[0]->key : 0ull, o); } } }
    // DM_VK_BUF_POKE=<fragment key>:<binding>:<float index>=<value>,... (live): before such a draw that float of the buffer bound there is set in guest memory, which
    // value of a shader's input makes its output wrong (Ocarina's room shader 792f87d4 binding 275: SH, a light colour, a divisor, eight 0.003s). The GPU may write it again
    { const char *pk = VKA_ENV_STR("DM_VK_BUF_POKE"); char kx[20];
      if (pk && *pk && sh[1]) { snprintf(kx, sizeof kx, "%016llx:", (unsigned long long)sh[1]->key);
          for (const char *p = strstr(pk, kx); p; p = strstr(p + 1, kx)) { unsigned b, ix; float v;
              if (sscanf(p + 17, "%u:%u=%f", &b, &ix, &v) != 3) continue;
              for (int i = 0; i < g_wk.n[1]; i++) { const vka_res *r = &g_wk.r[1][i];
                  if (r->what == VKA_R_BUF && r->binding == b && (uint64_t)ix * 4 + 4 <= r->size) { uint64_t a = r->addr + (uint64_t)ix * 4;
                      if (plat_mem_write(a, &v, 4)) memcpy((void *)(uintptr_t)a, &v, 4); } } } } }   // (shim pages refuse process_vm_writev: written in place)
    {   // DM_VK_BIND_LOG: a draw whose vertex or pixel shader is one of those keys logs its stages' bindings too, as a dispatch does (the first 12 draws in all)
        static _Atomic int nb; static uint32_t ep = ~0u; int hit = bind_log_hit(sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0);
        trace_bindings(sh, 0, hit);
        if (hit > 0 && bind_log_take(&nb, &ep))
            for (int st = 0; st < VKA_NSTAGE; st++) if (sh[st]) for (int i = 0; i < g_wk.n[st]; i++) { const vka_res *x = &g_wk.r[st][i]; char why[320] = "";
                if ((x->what == VKA_R_TEX || x->what == VKA_R_IMG) && x->tid) vka_tex_id_desc(x->tid, why, sizeof why);
                VLOG("bindings of draw %016llx stage %d: binding %u elem %u what %u desc %u dim %#x flags %#x tid %d sid %d addr %#llx size %#llx %s", (unsigned long long)sh[st]->key, st,
                     x->binding, x->elem, x->what, x->desc, x->dim, x->flags, x->tid, x->sid, (unsigned long long)x->addr, (unsigned long long)x->size, why); }
    }
    if (g_turf_on) tdg_draw(d, dw);   // DM_VK_TURF_DIAG (before the pass opens: it may end it for its copy)
    PI(1);
    int rp_unchanged = 1;
    if (any_pending) { if (R.on || !VKA_ENV("DM_VK_TBDR_PC", 1)) vka_rp_end(); make_images(d, sh, 0); rp_unchanged = 0; }
    if (R.on && R.omitted && (R.omitted & draw_rast_colors(sh[1], d))) { vka_rp_end(); rp_unchanged = 0; }
    int same = R.on && rt_same(rt, has_rt, &R.rt);
    if (R.on && g_pass_keep && !same) { vka_rp_end(); rp_unchanged = 0; }   // a SET_RT of other targets ends the pass here, before the checks below (its end is no late barrier)
    if (def_mode() && def_draw_reads(sh, d)) { if (R.on) vka_rp_end(); def_flush(); rp_unchanged = 0; }   // DM_VK_PASS_BAR=4: it samples what a deferred barrier holds back
    if (g_vtx_pend_src) {
        int nf_tex = rp_unchanged ? vtx_pend_hit : 0;
        if (!rp_unchanged) {
            for (int st = 0; st < VKA_NSTAGE && !nf_tex; st++) {
                if (st == 1 || !sh[st]) continue;
                if (g_wk.pool[st] || g_wk.n[st] < 0) { nf_tex = 1; break; }
                const vka_res *r = g_wk.r[st];
                for (int i = 0; i < g_wk.n[st]; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_TBUF || r[i].what == VKA_R_IMG) && r[i].tid) {
                    vka_img *im = vka_tex_id_img(r[i].tid, g_cb);
                    if (im && pend_im_has(im)) { nf_tex = 1; break; }
                }
            }
        }
        if (nf_tex) {
            if (R.on) vka_rp_end();
            if (g_vtx_pend_src) {
                vka_stage_barrier(g_cb, g_vtx_pend_src, g_vtx_pend_acc,
                                  VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT |
                                  VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT | VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT,
                                  VK_ACCESS_SHADER_READ_BIT);
                vka_rp_synced();
            }
        }
    }
    if (R.on && g_pmd.n && pmd_hazard(d, sh, mesh, dw, di)) { g_pmc.haz++; vka_rp_end(); }   // DM_VK_PM_DISPATCH: the kept dispatches first
    if (R.on && R.bar_pending && ((rp_unchanged && g_rp_epoch == scan_rp_ep) ? any_bar_haz : bar_hazard(sh, d))) { g_bar_late++; vka_rp_end(); }   // the game barrier taken inside the pass is needed here: the pass ends (its full barrier) first
    if (UB.n && ub_hazard(d, sh, mesh, dw, di)) { if (R.on) vka_rp_end(); if (UB.n) ub_flush(); }   // (UB.n outside a pass only when carried)
    if (R.on && (R.df || R.sf) && same) { unsigned ds;   // (the pass scan's any_depth_pre, when still valid, says no draw of the pass samples depth: no lookup then)
        if (ds_feedback(sh, d, d->ds.dw || vpc_df, !(rp_unchanged && g_rp_epoch == scan_rp_ep && !any_depth_pre), &ds)) vka_rp_end(); else R.dread |= (int)ds; }
    uint64_t tstats = 0;   // DM_VK_TEX_STATS: this draw's fragment shader, its inputs' level 0 scanned and logged
    if (sh[1] && !d->rast_discard && ((vka_nan_on() >= 2 && vka_nan_probe(sh[1]->key)) || (vka_texstats_probe(sh[1]->key) && (tstats = sh[1]->key)))) {   // DM_VK_NANSCAN_FS: this draw's sampled textures, scanned before it
        vka_rp_end();   // (before the lookups: vka_tex_id_img and texstats_table may record a first upload or clear)
        char why[8]; int n = vka_walk(&d->b, 1, sh[1]->e, sh[1]->b, sh[1]->lib->h->ssbo_align, 0, rd_cb, NULL, g_res, 512, NULL, why, sizeof why), m = 0;
        static vka_img *ims[64]; static int bs[64], ts[64];
        for (int i = 0; i < n && m < 64; i++) if (g_res[i].what == VKA_R_TEX && g_res[i].tid) { ims[m] = vka_tex_id_img(g_res[i].tid, g_cb); bs[m] = g_res[i].binding; ts[m++] = g_res[i].tid;
            static _Atomic int nd; if (tstats ? vka_texstats_desc_new(tstats, (int)g_res[i].binding, g_res[i].tid) : atomic_fetch_add(&nd, 1) < 32) { char why[320]; vka_tex_id_desc(g_res[i].tid, why, sizeof why); vka_img *im = ims[m - 1];
                { const char *dd = VKA_ENV_STR("DM_VK_NANSCAN_DUMP"); if (dd && im && (atoi(dd) == 2 || (im->d.format >= 0x79 && im->d.format <= 0x94))) vka_tex_id_dump(g_res[i].tid); }   // =2: every format
                vka_tex_id_check(g_res[i].tid);
                VLOG("%s: fragment %016llx input binding %u dim %#x texture ID %d sampler %d: %s; image inited %d gpu_owned %d track %d", tstats ? "tex stats" : "NaN scan", (unsigned long long)sh[1]->key, g_res[i].binding, g_res[i].dim, g_res[i].tid, g_res[i].sid, why, im ? im->inited : -1, im ? im->gpu_owned : -1, im ? im->track : -1); } }
        if (tstats) m = texstats_table(&d->b, sh[1]->key, g_res, n, ims, bs, ts, m, 64);   // DM_VK_TEX_STATS_TABLE: the record table's bindless textures too
        vka_nan_inputs(g_cb, ims, bs, ts, m, tstats);
    }
    fb_snap(d, sh, rt, has_rt);   // DM_VK_FB_SNAP: a target the draw samples, copied first
    g_open_cov.valid = !mesh && !memu_e && !ind && !expand && !g_fs_sub && !g_claim_words;
    g_open_cov.prim = prim; g_open_cov.sh = sh; g_open_cov.dw = dw; g_open_cov.di = di;
    PI(2);
    if (vka_fern_on()) vka_fern_pre(d, rt, has_rt);   // DM_VK_FERN_CACHE: the far layer at the scene pass's own end (vka_fern.h)
    int vp_unbound = mesh || sh[2] || sh[4] || d->poly.mode != NVN_POLYGON_MODE_FILL || topo_class(topo) != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST || vka_vertex_hook != NULL;   // (the scissor still bounds it)
    // Switch back to the guest attachments before any later colour draw.
    if (R.on && depth_color_format(R.df) && R.layers == 1 && R.samples == 1) {
        int need = sh[1] && sh[1]->depth_color && d->ds.dt && d->ds.dw && !d->rast_discard;
        if (need != R.depth_color) vka_rp_end();
        else if (V.qcom_old && !R.ncolor && !R.mask_color && has_rt && !rt->n && mask_color_draw(sh[1], d)) vka_rp_end();   // the rest of the pass with the target
    }
    int fresh = !R.on;
    int rp_ok = rp_begin(rt, has_rt, sc, has_sc, d, vp_unbound, sh[1]);
    PI(3);
    g_open_cov.valid = 0;
    if (rp_ok && vka_fern_on() && vka_fern_hook(d)) rp_ok = rp_begin(rt, has_rt, sc, has_sc, d, vp_unbound, sh[1]);   // DM_VK_FERN_CACHE: the layer went in before this translucent draw; the pass again
    if (rp_ok && fresh && R.rt_cont && (R.df || R.sf)) {   // it opened with clears a SET_RT of these targets came after: a draw sampling a cleared plane reads them stored, from a pass begun again
        unsigned ds; if (ds_feedback(sh, d, d->ds.dw || vpc_df, 1, &ds)) { vka_rp_end(); rp_ok = rp_begin(rt, has_rt, sc, has_sc, d, vp_unbound, sh[1]); }
    }
    if (!rp_ok) { vka_tex_rec_begin_draw(0, 0, 0); g_wpre.active = 0; g_skipped++; return; }
    if ((R.df || R.sf) && R.dread != VKDS_BOTH && !(rp_unchanged && g_rp_epoch == scan_rp_ep && !any_depth_pre)) R.dread |= (int)depth_sampled(sh, d);
    if (!R.zwrote && !d->rast_discard && R.df && d->ds.dt && (d->ds.dw || vpc_df)) R.zwrote = 1;
    if (!R.swrote && !d->rast_discard && R.sf && stencil_writes(d)) R.swrote = 1;
    if (!R.swrite && any_write) R.swrite = 1;   // (a game barrier in this pass from now on ends it: vka_rp_game_barrier)
    d->b.samples = R.samples;
eo_after_tex_masks:;
    vka_gkey k; memset(&k, 0, V.vin_dyn ? offsetof(vka_gkey, va) : sizeof k);   // (va, vb: only without vertex input dynamic state, vin_build; the pipeline lookup reads no further then)
    k.ncolor = (uint8_t)R.ncolor; k.samples = (uint8_t)R.samples; k.dfmt = R.df; k.sfmt = R.sf;
    if (early_out) {
        memcpy(k.tex_u, sprev->tex_u, sizeof k.tex_u);
        memcpy(k.tex_s, sprev->tex_s, sizeof k.tex_s);
    } else {
        if (tex_retype_on) {
            for (int st = 0; st < VKA_NSTAGE; st++) {
                if (st == 5 || !(st_um[st] | st_sm[st])) continue;
                vka_shader *s = sh[st];
                int rg = vka_shader_tex_range(s);
                if (rg < 0 || rg >= 5) continue;
                vka_texmod_key tk = {DMSH_VK_MOD_BASE, 0, 0, 0, 0, -1, st_um[st], st_sm[st]};
                if (!vka_shader_tex_module(s, &tk)) continue;
                k.tex_u[rg] |= st_um[st]; k.tex_s[rg] |= st_sm[st];
                vka_res *r = g_wk.r[st]; uint64_t lo = (uint64_t)rg * DMSH_VK_STAGE_BINDINGS;
                for (int i = 0; i < g_wk.n[st]; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].binding >= lo && r[i].binding < lo + 64 && ((st_um[st] | st_sm[st]) >> (r[i].binding - lo) & 1))
                    r[i].dim |= st_um[st] >> (r[i].binding - lo) & 1 ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT;
            }
        }
        g_wpre.ok = g_wpre.active && !g_wpre.any_pending && !g_nfbs && g_rp_epoch == g_wpre.rp_epoch;
        if (shd_cand && scur->elig) {
            memcpy(scur->tex_u, k.tex_u, sizeof scur->tex_u);
            memcpy(scur->tex_s, k.tex_s, sizeof scur->tex_s);
        }
    }
    if (g_fs_sub) { int rg = vka_shader_tex_range(g_fs_sub);   // a texture retype starts from the library's module, not the moved inputs: not drawn (the colour draw then tests LEQUAL)
                    if (rg >= 0 && rg < 5 && (k.tex_u[rg] | k.tex_s[rg])) { vka_tex_rec_begin_draw(0, 0, 0); VRED_ONCE("mesh_prepass_cut: the prepass's pixel shader %016llx reads integer textures: its depth not drawn", (unsigned long long)g_fs_sub->key); return; } }
    k.topo = mesh ? 0 : (uint8_t)topo_class(topo);
    k.patch_cp = k.topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST ? (uint8_t)d->patch_size : 0;
    if (k.patch_cp && d->bst[4]) {
        k.tess_mode = (uint8_t)vka_tess_mode(vka_program_tess_decl(d->bst[4], 4),
                                           vka_program_tess_decl(d->bst[3], 3));
    }
    k.poly_mode = (uint8_t)(d->poly.mode == NVN_POLYGON_MODE_LINE && V.fill_lines ? VK_POLYGON_MODE_LINE : d->poly.mode == NVN_POLYGON_MODE_POINT && V.fill_lines ? VK_POLYGON_MODE_POINT : VK_POLYGON_MODE_FILL);
    k.depth_clamp = d->depth_clamp && V.depth_clamp; k.a2c = d->ms.a2c != 0;
    if (k.samples > 1 && k.samples <= 8 && d->ms.enable && (!d->ms.raster_samples || d->ms.raster_samples == k.samples) && (!d->ms.samples || d->ms.samples == k.samples))
        k.samples_off = (uint8_t)(d->samples_off & ((1u << k.samples) - 1));   // (ordinary multisampling only: a later target may use more bits of the same mask)
    if (d->color.logic_op != NVN_LOGIC_OP_COPY && V.logic_op) { k.logic_en = 1; k.logic_op = (uint8_t)d->color.logic_op; }
    k.gl_depth = !vka_depth_zero();
    const vka_shader *fs = d->rast_discard ? NULL : sh[1];
    // A blendable colour 0 can take the library's dual-source module or one made from the base. Integer attachments use the pipeline's retype below.
    int variant = DMSH_VK_MOD_BASE;
    if (fs && !g_fs_sub) {   // (prepass_draw's pixel shader has only its base module, moved inputs; it writes no colour)
        if (R.ncolor && R.cf[0] && R.ckind[0] == 0 && (d->color.blend_en & 1) && V.dual_src) {
            blend_st b0 = adv_blend(d->blend[0]);
            if ((is_src1(b0.src_rgb) || is_src1(b0.dst_rgb) || is_src1(b0.src_a) || is_src1(b0.dst_a)) && vka_shader_has_dual((vka_shader *)fs)) variant = DMSH_VK_MOD_DUAL;
        }
    }
    if (fs && (fs->e->flags & DMSH_VK_F_ALPHA_TEST) && d->color.alpha_func != NVN_ALPHA_FUNC_ALWAYS) k.alpha_func = (uint8_t)d->color.alpha_func;
    // DM_VK_POOL_FB_EARLY_NOWRITE_KEY=<pixel shader key>,... (live while set at start, default unset = off): a listed pixel shader with discards of its own, drawn without depth
    // and stencil writes (the condition cur_dw uses), takes its module's early twin (vka_shader.c pfb_pick kind 4): a hidden fragment is no longer shaded (Ocarina's ground
    // 35a02875 tests EQUAL against the prepass, BODEN-ANALYSE 2026-12-07). Unset: the bit is never set, no pipeline key changes
    { const char *nk = VKA_ENV_STR("DM_VK_POOL_FB_EARLY_NOWRITE_KEY");
      if (nk && nk[0] && fs && !k.a2c && !(R.df != VK_FORMAT_UNDEFINED && d->ds.dt && (d->ds.dw || vpc_df)) && !(R.sf != VK_FORMAT_UNDEFINED && d->ds.st && (d->st_wmask[0] || d->st_wmask[1]))) {
          char hex[17]; snprintf(hex, sizeof hex, "%016llx", (unsigned long long)fs->key); if (strstr(nk, hex)) k.alpha_func |= VKA_AF_EARLY_NW; } }
    // A float output into an integer attachment: the base module with exactly the outputs at the pipeline's UINT / SINT attachments retyped as the integer vectors of their
    // bits (VKA_FS_RETYPE, vka_spv_fout_retype), which is what the hardware writes. DM_VK_FOUT_RETYPE=0: not written (test only)
    // Only a module that was rewritten is used (one the rewrite refuses falls back to the base module, whose float outputs those targets then do not take: written = 0 below).
    // MOD_DUAL is selected only for a float target 0, and its second output belongs to that target's blend.
    if (fs && !g_fs_sub && variant == DMSH_VK_MOD_BASE && VKA_ENV("DM_VK_FOUT_RETYPE", 1)) {
        uint32_t fu = 0, fsm = 0;
        for (uint32_t i = 0; i < R.ncolor; i++) if (R.cf[i] && (R.ckind[i] == 1 || R.ckind[i] == 2) && (fs->e->fout_mask >> i & 1) && (fs->e->fout_types >> (2 * i) & 3) == DMSH_VK_TYPE_FLOAT) { if (R.ckind[i] == 1) fu |= 1u << i; else fsm |= 1u << i; }
        if ((fu | fsm) && vka_shader_fout_retyped((vka_shader *)fs, fu, fsm)) variant = VKA_FS_RETYPE;
    }
    // DM_VK_FLAT_FS=1 (diagnostic, live, default 0; the picture goes flat): a light-pass draw (depth test EQUAL without depth writes, colour 0 written without blending, as
    // Ocarina of Time's light pass after its depth pre-pass) draws with its pixel shader's flat stand-in, which reads all the inputs (so the vertex shader keeps its outputs:
    // the driver drops unread ones) and computes nothing else: an A/B/A shows the light pass's pixel shader cost (spv_flatfs.h, vka_shader_flat_module)
    if (fs && !g_fs_sub && variant == DMSH_VK_MOD_BASE && VKA_ENV("DM_VK_FLAT_FS", 0) && d->ds.dt && !d->ds.dw && d->ds.df == NVN_DEPTH_FUNC_EQUAL && (d->chmask.mask & 0xf)
        && !(d->color.blend_en & 1) && vka_shader_flat_module((vka_shader *)fs)) variant = VKA_FS_FLAT;
    // DM_VK_VARY_TRIM=1 (live, default 0): a base pixel variant takes its own pipeline key, whose vertex / pixel pair has the varyings cut to what the pixel shader reads
    // (vka_pso.c pstate_fill, vka_shader_vary_pair); a pair that cannot be cut keeps its base modules there. Such draws never join DM_VK_INSTANCE runs (default off)
    // DM_VK_TAN_DERIV=1 (live, default 0; 2: the sign negated): as DM_VK_VARY_TRIM=1, and a lit-pass pixel shader with a tangent at location 5 builds its tangent frame from
    // screen derivatives instead (vka_spv_tan_deriv: 4 components a vertex fewer, bcdec/DIAGNOSE-13US-2026-12-04.md); other pairs as DM_VK_VARY_TRIM=1
    // DM_VK_UV_PS=1 (live, default 0): as DM_VK_VARY_TRIM=1 (with DM_VK_TAN_DERIV: as that), and a pixel shader that reads locations 7 / 8 behind a vertex shader that writes
    // them as texture matrix * uv attribute computes them from uv0 itself (vka_spv_uv_ps: 4 components a vertex fewer on Ocarina's 9355b103 / e49b1d30). Only for a draw whose
    // vertex and pixel stage have the same ranges at uniform slots 1 and 2 (c4, c5: the blocks the matrices are in), which the pipeline key then says
    // DM_VK_WPOS_DEPTH=1 (live, default 0): as DM_VK_VARY_TRIM=1 (with DM_VK_TAN_DERIV / DM_VK_UV_PS: as those), and a pixel shader that reads location 3 behind a vertex
    // shader that writes it as L with gl_Position = c3[7, 8, 10] . (c3[0..2] . (L + c4[4], 1), 1) rebuilds L from gl_FragCoord and the viewport (vka_spv_wpos: 3 components a
    // vertex fewer on Ocarina's Model.Product pairs, bcdec/WPOS-DEPTH-1214.md). Only for a draw whose stages have the same ranges at uniform slots 0 and 1 (c3, c4)
    g_wpos_vp[0] = g_wpos_vp[1] = g_wpos_vp[2] = g_wpos_vp[3] = 0;
    if (fs && !g_fs_sub) {
        variant = vka_fs_env_variant(variant, (sh[0] && d->b.ubo[0][1].size && d->b.ubo[0][2].size && !memcmp(&d->b.ubo[0][1], &d->b.ubo[1][1], 2 * sizeof(vka_range)))
                                              | (sh[0] && d->b.ubo[0][0].size && d->b.ubo[0][1].size && !memcmp(&d->b.ubo[0][0], &d->b.ubo[1][0], 2 * sizeof(vka_range))) << 1);
        if (variant >= VKA_FS_WPOS) { VkViewport v = draw_viewport(d);
            g_wpos_vp[0] = 2 / v.width; g_wpos_vp[1] = -1 - 2 * v.x / v.width; g_wpos_vp[2] = 2 / v.height; g_wpos_vp[3] = -1 - 2 * v.y / v.height; }
    }
    // Material resolves select a subset of the screen by stored depth.
    // Early tests cannot commit depth or stencil before a discard. They can
    // change samples-passed counts, so the counted case requires opt-in.
    // DM_VK_EARLY_BOUNDS=0 disables this variant, 1 excludes active queries,
    // 2 also allows counted draws. The module checks its own side effects.
    if (fs && !g_fs_sub && V.depth_bounds && k.dfmt && d->dbnd.on && !d->ds.dw && !d->ds.st &&
        !k.a2c && !k.alpha_func && k.samples == 1 && !(fs->e->flags & DMSH_VK_F_SUBGROUP)) {
        float bounds[2];
        int mode = VKA_ENV("DM_VK_EARLY_BOUNDS", 1);
        k.early_bounds = (mode == 2 || (mode == 1 && !vka_oq_counting())) &&
                         dbnd_resolve(1, d->dbnd.lo, d->dbnd.hi, bounds) == DBND_TEST;
    }
    k.fs_variant = (uint8_t)variant; k.gs_fx = g_claim_words != 0; turf_fsv = k.fs_variant;
    int src1_used = 0;
    for (uint32_t i = 0; i < R.ncolor; i++) {
        k.cfmt[i] = R.cf[i];
        if (R.depth_color) {
            if (fs && fs->depth_color) k.att[i].mask = VK_COLOR_COMPONENT_R_BIT;
            continue;
        }
        if (!R.cf[i] || R.mask_color) continue;
        uint32_t m = d->chmask.mask >> (4 * i) & 0xf;
        // In a dual-source module output 1 feeds target 0's blend, so target 1 keeps its contents.
        int written = fs && (fs->e->fout_mask >> i & 1) && !(variant == DMSH_VK_MOD_DUAL && i == 1);
        int out_cls = !fs ? 0 : (int)(fs->e->fout_types >> (2 * i) & 3);
        int att_cls = R.ckind[i] == 1 ? DMSH_VK_TYPE_UINT : R.ckind[i] == 2 ? DMSH_VK_TYPE_SINT : DMSH_VK_TYPE_FLOAT;
        if (variant == VKA_FS_RETYPE && out_cls == DMSH_VK_TYPE_FLOAT && att_cls != DMSH_VK_TYPE_FLOAT) out_cls = att_cls;   // (retyped in the module: vka_pso.c fout_masks)
        if (written && out_cls != att_cls) {   // Vulkan leaves a class mismatch undefined: leave the target unwritten if its output still has the wrong class
            static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("fragment shader %016llx writes a %s output to a %s target %u: that target is not written", (unsigned long long)fs->key,
                                                                       out_cls == 0 ? "float" : out_cls == 1 ? "sint" : "uint", att_cls == 0 ? "float" : att_cls == 1 ? "sint" : "uint", i);
            written = 0;
        }
        k.att[i].mask = written ? (uint8_t)(m & fs->fcomp[i]) : 0;   // outputs, and components of an output, the shader does not write leave the target as it was (Maxwell writes only the shader's outputs)
        if (written && (d->color.blend_en >> i & 1) && att_cls == DMSH_VK_TYPE_FLOAT) {
            blend_st b = adv_blend(d->blend[i]);
            if (variant != DMSH_VK_MOD_DUAL && (is_src1(b.src_rgb) || is_src1(b.dst_rgb) || is_src1(b.src_a) || is_src1(b.dst_a))) {   // no second source: it reads as zero
                src1_used = 1; b.src_rgb = zero_src1(b.src_rgb); b.dst_rgb = zero_src1(b.dst_rgb); b.src_a = zero_src1(b.src_a); b.dst_a = zero_src1(b.dst_a); }
            k.att[i] = (typeof(k.att[i])){1, (uint8_t)bfac(b.src_rgb), (uint8_t)bfac(b.dst_rgb), (uint8_t)bop(b.eq_rgb), (uint8_t)bfac(b.src_a), (uint8_t)bfac(b.dst_a), (uint8_t)bop(b.eq_a), (uint8_t)m};
        }
    }
    if (src1_used) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4)
        VRED("pixel shader %016llx: a SRC1 blend factor with no dual-source module (%s): the second source reads as zero", (unsigned long long)(fs ? fs->key : 0),
             !V.dual_src ? "the device has no dualSrcBlend" : variant != DMSH_VK_MOD_BASE ? "an integer-output variant"
             : "only target 0 takes a second source, from a pixel shader whose colour outputs are exactly the float outputs 0 and 1"); }

    PI(4);
    PT(3);
    if (!mesh) vin_build_kept(d, sh[0], &k);
    PT(4);
    uint32_t nc_w = 0; int opq_w = 0;
    for (uint32_t i = 0; i < R.ncolor; i++) if (k.cfmt[i] && k.att[i].mask) { nc_w++; if (!k.att[i].en) opq_w = 1; }
    int ds_w = !d->rast_discard && (((R.df != VK_FORMAT_UNDEFINED) && d->ds.dt && d->ds.dw) || ((R.sf != VK_FORMAT_UNDEFINED) && d->ds.st && (d->st_wmask[0] || d->st_wmask[1])));
    int ztest = R.df != VK_FORMAT_UNDEFINED && d->ds.dt && d->ds.df >= NVN_DEPTH_FUNC_NEVER && d->ds.df < NVN_DEPTH_FUNC_ALWAYS;   // (a test that always passes limits nothing)
    int wait_why = vkpg_draw_waits(draw_writes(sh, d), d->rast_discard != 0 || d->tf_on != 0, ds_w, opq_w, ztest, ztest && d->ds.df == NVN_DEPTH_FUNC_EQUAL, nc_w, R.full_w, R.full_h);
    // Older Qualcomm drivers intermittently lose alpha-tested coverage when all
    // colour writes are masked in a depth prepass. Keep one colour output alive
    // without changing the target: alpha on RGB11F, which stores none, or a
    // component the shader writes on RGBA8, blended as zero of it plus the target.
    // A pass without colour targets has one of its own for them (rp_begin).
    if (R.mask_color) k.att[0].mask = mask_color_draw(fs, d) ? VK_COLOR_COMPONENT_R_BIT : 0;
    else if (V.qcom_old && !nc_w && ds_w && d->ds.dt && d->ds.dw && k.ncolor && fs &&
        (fs->e->fout_mask & 1) && (fs->e->fout_types & 3) == DMSH_VK_TYPE_FLOAT) {
        if (k.cfmt[0] == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && (fs->fcomp[0] & VK_COLOR_COMPONENT_A_BIT))
            k.att[0].mask = VK_COLOR_COMPONENT_A_BIT;
        else if (k.cfmt[0] == VK_FORMAT_R8G8B8A8_UNORM && fs->discards && (fs->fcomp[0] & 15))
            k.att[0] = (typeof(k.att[0])){1, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD,
                                          (uint8_t)(fs->fcomp[0] & -fs->fcomp[0])};
    }
    VkPipeline p = vka_gfx_pipeline_wait(sh, &lay, &k, wait_why);
    if (!p && vka_pso_wait) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 64)
        VLOG("draw skipped while its pipeline is made (vertex %016llx fragment %016llx): %ux%u, %u colour target%s written, %s, depth test %d, frame %llu (the first 64 are logged)",
             (unsigned long long)(sh[0] ? sh[0]->key : 0), (unsigned long long)(fs ? fs->key : 0), R.full_w, R.full_h, nc_w, nc_w == 1 ? "" : "s", opq_w ? "opaque" : "blended", d->ds.dt ? (int)d->ds.df : 0,
             (unsigned long long)vka_exec_frame()); }
    if (!p) { vka_tex_rec_begin_draw(0, 0, 0); g_skipped++; if (vks_pipeline_counts(vka_pso_wait)) g_skip_dev[VKS_PIPELINE]++; return; }   // the driver refused it (logged when it was made); one still being made in the background is not the driver's (vka_skipwarn.h)
    // DM_VK_INSTANCE: a direct indexed draw of one instance with only vertex and pixel shaders, their base modules and no retyped inputs may join the open run (its
    // instanced pipeline stays bound) or start one (decided at the sets, below)
    VkBuffer i_ib = VK_NULL_HANDLE; VkDeviceSize i_io = 0; VkIndexType i_it = VK_INDEX_TYPE_UINT16;
    // DM_VK_LIST_RESTART=1 (live; 0: restart enabled for every topology as NVN sets it, a list one without primitiveTopologyListRestart, which the device does not
    // enable): restart only on strips and fans (BananaNative 1a21b22f, Peanuts Native 9c7526fa3); a direct triangle list with restart on is drawn from a compacted copy
    // of its indices (vka_prim_restart.h, BananaNative 404f41ad). 1a21b22f alone would draw a list's restart indices as vertices
    // Since the 2026-12-09 merge the default is 1, upstream BananaNative's behaviour (it has no switch); 0 = the earlier default here
    int lr_on = VKA_ENV("DM_VK_LIST_RESTART", 1) == 1;
    int list_restart = lr_on && !mesh && !memu_e && di && !di->ind && !expand && d->restart.on && topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    int icand = g_inst_on && !list_restart && !mesh && di && !di->ind && !expand && di->instances <= 1 && d->b.base_instance == 0 && sh[1] && !sh[2] && !sh[3] && !sh[4] && !d->rast_discard && !tfc   // (a capture is drawn alone)
                && !(k.vin_u | k.vin_s) && k.fs_variant == DMSH_VK_MOD_BASE && lay.push && vka_enc_on() && inst_ib(di, &i_ib, &i_io, &i_it);
    int ijoin = icand && RUN.open && p == RUN.base.p && DY.valid && DY.pipe == RUN.ipipe && vka_enc_total() == RUN.mark && inst_same_draw(&RUN.base, i_ib, i_io, i_it, di, d);
    if (!ijoin) {
        if (RUN.open) inst_close();
        // Older Qualcomm drivers can lose unchanged vertex uniforms across
        // a graphics pipeline change even when both layouts are identical.
        // Re-send set 0 once, keeping partial pushes on subsequent draws.
        if (V.qcom_old && (!DY.valid || DY.pipe != p)) g_pd[0].n = 0;
        if (!DY.valid || !g_dyn_filter || DY.pipe != p) {
            vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); DY.pipe = p;
            if (g_pipe_forget_ds || mesh || DY.last_mesh) VB.vin_stale = 1;
            if (g_pipe_forget_ds) dy_forget_ds();
            DY.last_mesh = mesh; if (mesh) VB.vin_lost = 1;
        }
    }
    if (vka_nan_on()) vka_nan_draw(mesh ? sh[7]->key : sh[0]->key, fs ? fs->key : 0);
    PT(5);
    int istart = 0; uint32_t i_wv = 0, i_wp = 0; int64_t i_d = 0; vka_span i_ta = {0}, i_aa = {0};
    int il = icand && !ijoin && g_inst_on == 1 && g_il[il_slot(p)].p == p && VKA_ENV("DM_VK_INSTANCE_FIRST", 1) ? il_slot(p) : -1;
    if (ijoin || (icand && (g_ia.valid || il >= 0))) {
        g_sets_dry = 1; int ok = bind_sets(d, sh, &lay, VK_PIPELINE_BIND_POINT_GRAPHICS, NULL); g_sets_dry = 0;
        if (!ok) { vka_tex_rec_begin_draw(0, 0, 0); if (ijoin) inst_close(); g_skipped++; return; }
        if (ijoin) {
            i_wv = RUN.wv; i_wp = RUN.wp;
            ijoin = !g_dry_pool == !RUN.pool && inst_cmp(&RUN.base, &i_wv, &i_wp, &i_d, 1) == 2 && i_d >= 0 && !(i_d & 15) && RUN.n < INST_CAP
                    && (VkDeviceSize)i_d + g_w.bi[i_wv].range <= RUN.win_v && (i_wp == INST_NONE || (VkDeviceSize)i_d + g_w.bi[i_wp].range <= RUN.win_p);
            if (!ijoin) {   // not the run's draw after all: drawn alone with its own pipeline
                inst_close(); g_inst_falls++;
                vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); DY.pipe = p; g_pd[0].n = 0;
                if (g_pipe_forget_ds) { VB.vin_stale = 1; dy_forget_ds(); }
                if (!sets_push(&lay, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dry_pool)) { vka_tex_rec_begin_draw(0, 0, 0); g_skipped++; return; }
            }
        } else {   // a run from the last draw drawn alone: the same draw with the object block moved
            istart = g_ia.valid && p == g_ia.p && DY.pipe == p && vka_enc_total() == g_ia.mark && inst_same_draw(&g_ia, i_ib, i_io, i_it, di, d)
                     && inst_cmp(&g_ia, &i_wv, &i_wp, &i_d, 0) == 2 && !(VI.zero && VI.zb == g_ibind) && !(g_ibind < 16 && (VI.used >> g_ibind & 1)) && !vi_has_loc(g_iloc) && VI.nb < 33 && VI.na < 32;
            if (!istart && il >= 0 && DY.pipe == p && !(VI.zero && VI.zb == g_ibind) && !(g_ibind < 16 && (VI.used >> g_ibind & 1)) && !vi_has_loc(g_iloc) && VI.nb < 33 && VI.na < 32 && g_w.n <= 64) {   // a pipeline that has formed runs: this draw is a run's first instance
                uint32_t fv = INST_NONE, fp = INST_NONE;
                for (uint32_t i = 0; i < g_w.n; i++) if (g_w.w[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && !g_w.w[i].dstArrayElement) {
                    if (g_w.w[i].dstBinding == g_il[il].bv) fv = i; else if (g_il[il].bp != INST_NONE && g_w.w[i].dstBinding == g_il[il].bp) fp = i; }
                if (fv != INST_NONE && (g_il[il].bp == INST_NONE || fp != INST_NONE)) { i_wv = fv; i_wp = fp; i_d = 0; istart = 1; }
            }
            // DM_VK_INSTANCE=2 counts instead: no variant and no instanced pipeline (=1 crashed PowerVR's driver in VertexInputCompileState::CompileUF with the table at location 30 / binding 31, past its limits of 16: now g_iloc / g_ibind), every draw drawn
            // alone. A draw that could start a run from the last one counts as joining it; the chain goes on while the block moves forward (compared with the last draw,
            // not the run's first, and without the 64 KB window or a dynamic state set later: an upper bound on what =1 joins)
            if (g_inst_on == 2) { if (istart && i_d >= 0 && !(i_d & 15)) { g_cnt_join = 1; if (g_cnt_prev) g_inst_joined++; else g_inst_runs++; }
                                  else if (!g_dry_pool && g_ia.valid && p == g_ia.p && DY.pipe == p && vka_enc_total() == g_ia.mark && !inst_same_draw(&g_ia, i_ib, i_io, i_it, di, d) && inst_mdi_draw(&g_ia, i_ib, i_io, i_it, di, d)) {
                                      uint32_t a = UINT32_MAX, b = UINT32_MAX; int64_t dd;
                                      if (inst_cmp(&g_ia, &a, &b, &dd, 0) == 2 || (a = b = UINT32_MAX, inst_cmp(&g_ia, &a, &b, &dd, 1) == 2)) g_mdi_nb++; }
                                  istart = 0; }
            vka_shader *vv = istart ? inst_variant(sh[0], g_w.w[i_wv].dstBinding) : NULL, *vp = !vv ? NULL : i_wp == INST_NONE ? sh[1] : inst_variant(sh[1], g_w.w[i_wp].dstBinding);
            VkPipeline ip = VK_NULL_HANDLE; VkDeviceSize wv = 0, wp = 0;
            if (vp) { vka_shader *ishv[VKA_NSTAGE]; memcpy(ishv, sh, sizeof ishv); ishv[0] = vv; ishv[1] = vp; ip = vka_gfx_pipeline(ishv, &lay, &k); }
            if (ip) {   // the windows: the block's buffer from the run's first offset, up to 64 KB (the translator's data[4096])
                VkBuffer b; VkDeviceSize o; uint64_t r;
                if (g_w.ad[i_wv] && (r = vka_addr_run(g_w.ad[i_wv], 65536, &b, &o)) && b == g_w.bi[i_wv].buffer && o == g_w.bi[i_wv].offset) wv = (r > 65536 ? 65536 : r) & ~(VkDeviceSize)15;
                if (i_wp == INST_NONE) wp = ~(VkDeviceSize)0;
                else if (g_w.ad[i_wp] && (r = vka_addr_run(g_w.ad[i_wp], 65536, &b, &o)) && b == g_w.bi[i_wp].buffer && o == g_w.bi[i_wp].offset) wp = (r > 65536 ? 65536 : r) & ~(VkDeviceSize)15;
                if (wv > V.ub_range) wv = V.ub_range & ~(VkDeviceSize)15; if (i_wp != INST_NONE && wp > V.ub_range) wp = V.ub_range & ~(VkDeviceSize)15;
            }
            istart = ip && wv >= g_w.bi[i_wv].range && (i_wp == INST_NONE || wp >= g_w.bi[i_wp].range) && inst_snap(&RUN.base, p, i_ib, i_io, i_it, di, d)
                     && vka_scratch(4 * INST_CAP, 16, &i_ta) && vka_scratch(20, 4, &i_aa);
            if (istart) {
                vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, ip); DY.pipe = ip;
                if (g_pipe_forget_ds) { VB.vin_stale = 1; dy_forget_ds(); }
                g_w.bi[i_wv].range = wv; if (i_wp != INST_NONE) g_w.bi[i_wp].range = wp;
                vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, lay.layout, 0, g_w.n, g_w.w); g_pd[0].n = 0;
                if (g_dry_pool) sets_pool(&lay, VK_PIPELINE_BIND_POINT_GRAPHICS);
                { int sl = il_slot(p); g_il[sl].p = p; g_il[sl].bv = g_w.w[i_wv].dstBinding; g_il[sl].bp = i_wp == INST_NONE ? INST_NONE : g_w.w[i_wp].dstBinding; }
                RUN.pool = g_dry_pool; RUN.open = 1; RUN.ipipe = ip; RUN.wv = i_wv; RUN.wp = i_wp; RUN.win_v = wv; RUN.win_p = wp; RUN.n = 1;
                RUN.table = (uint32_t *)i_ta.ptr; RUN.args = (uint32_t *)i_aa.ptr; RUN.table[0] = 0;
            } else if (!sets_push(&lay, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dry_pool)) { vka_tex_rec_begin_draw(0, 0, 0); g_skipped++; return; }
        }
    } else if (!early_out && !bind_sets(d, sh, &lay, VK_PIPELINE_BIND_POINT_GRAPHICS, NULL)) { vka_tex_rec_begin_draw(0, 0, 0); g_wpre.active = 0; g_wpre.ok = 0; g_skipped++; return; }
    vka_tex_rec_begin_draw(0, 0, 0);
    g_wpre.active = 0; g_wpre.ok = 0;
    if (g_early_out && !early_out) {
        if (shd_cand && scur->elig && R.on && !g_nfbs && !UB.n && !vka_nan_on()) {
            scur->rp_epoch = g_rp_epoch;
            scur->samples = R.samples;
            scur->bar_pending = R.bar_pending;
            scur->ub_n = UB.n;
            scur->vtx_pend_src = g_vtx_pend_src;
            scur->dw_ = !d->rast_discard && ((R.df != VK_FORMAT_UNDEFINED && d->ds.dt && (d->ds.dw || vpc_df)) || (R.sf != VK_FORMAT_UNDEFINED && d->ds.st && (d->st_wmask[0] || d->st_wmask[1])));
            scur->valid = 1;
            g_shd_idx ^= 1;
        } else {
            g_shd[g_shd_idx].valid = 0;
        }
    }
    PT(6);
    if (!mesh && !ijoin) {
        if (istart) {   // the run's table as an instance-rate input at g_iloc
            VI.b[VI.nb++] = (VkVertexInputBindingDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, NULL, g_ibind, 4, VK_VERTEX_INPUT_RATE_INSTANCE, 1};
            VI.a[VI.na++] = (VkVertexInputAttributeDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, NULL, g_iloc, g_ibind, VK_FORMAT_R32_UINT, 0};
            vin_bind(d); VBC.valid = 0;
            VI.nb--; VI.na--;
            VkDeviceSize tsz = 4 * INST_CAP; vk.vkCmdBindVertexBuffers2(g_cb, g_ibind, 1, &i_ta.buf, &i_ta.off, &tsz, NULL);
            VB.b[g_ibind] = i_ta.buf; VB.o[g_ibind] = i_ta.off; VB.sz[g_ibind] = tsz;
        } else vin_bind_kept(d);
    }

    VkViewport vp = draw_viewport(d);
    DY_SET(vp, vp, vk.vkCmdSetViewport(g_cb, 0, 1, &vp));
    VkRect2D scr = R.area;
    if (has_sc && !d->rast_discard) {
        int64_t x0 = sc->x < 0 ? 0 : sc->x, y0 = sc->y < 0 ? 0 : sc->y, x1 = (int64_t)sc->x + sc->w, y1 = (int64_t)sc->y + sc->h;
        if (x1 > R.area.extent.width) x1 = R.area.extent.width; if (y1 > R.area.extent.height) y1 = R.area.extent.height;
        if (x1 <= x0 || y1 <= y0) { if (g_rtl_pass && rtl_room()) VLOG("rt log draw %u: fragment %016llx not drawn: empty scissor %d,%d %dx%d", g_rtl_d++, (unsigned long long)(sh[1] ? sh[1]->key : 0), sc->x, sc->y, sc->w, sc->h); return; }   // an empty scissor: nothing drawn
        scr = (VkRect2D){{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    }
    { int xs = VKA_ENV("DM_VK_XP_SCISSOR", 0);   // experiment (wrong picture): every draw's scissor cut to xs x xs pixels, to split a pass's GPU time into per-pixel and per-draw work
      if (xs > 0) { if (scr.extent.width > (uint32_t)xs) scr.extent.width = (uint32_t)xs; if (scr.extent.height > (uint32_t)xs) scr.extent.height = (uint32_t)xs; } }
    DY_SET(sc, scr, vk.vkCmdSetScissor(g_cb, 0, 1, &scr));
    // Rasterizer and depth / stencil
    DY_SET1(cull, (uint32_t)(d->poly.cull == NVN_FACE_FRONT ? VK_CULL_MODE_FRONT_BIT : d->poly.cull == NVN_FACE_BACK ? VK_CULL_MODE_BACK_BIT : d->poly.cull == NVN_FACE_FRONT_AND_BACK ? VK_CULL_MODE_FRONT_AND_BACK : VK_CULL_MODE_NONE), vk.vkCmdSetCullMode(g_cb, DY.cull));
    DY_SET1(ff, (uint32_t)((d->poly.front == NVN_FRONT_FACE_CCW) != vka_queue_origin_ll() ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE), vk.vkCmdSetFrontFace(g_cb, DY.ff));   // as nvn_mtl.m's winding
    // A mesh pipeline has no input assembly: the topology and primitive restart are not set for it, and set again at the next draw that has them (its pipeline bind may
    // have left them undefined)
    if (mesh) DY.topo = DY.pr = ~0u;
    else DY_SET1(topo, (uint32_t)(topo), vk.vkCmdSetPrimitiveTopology(g_cb, DY.topo));
    int hd = R.df != VK_FORMAT_UNDEFINED, hs = R.sf != VK_FORMAT_UNDEFINED;
    DY_SET1(dt, (uint32_t)(hd && d->ds.dt), vk.vkCmdSetDepthTestEnable(g_cb, DY.dt));
    // Qualcomm 512.676 culls the next pass on another depth image, as if its depth were near, after draws that test a depth image a shader wrote (FragDepth) without
    // writing it. A draw that passes EQUAL writes the depth already there, so writing it changes nothing in the image and keeps the driver right.
    int eq_write = V.qcom_old && R.fragdepth && d->ds.dt && d->ds.df == NVN_DEPTH_FUNC_EQUAL;
    DY_SET1(dw, (uint32_t)(hd && d->ds.dt && (d->ds.dw || vpc_df || eq_write)), vk.vkCmdSetDepthWriteEnable(g_cb, DY.dw));
    uint32_t dfv = vpc_df ? vpc_df : eq_relax && d->ds.df == NVN_DEPTH_FUNC_EQUAL ? NVN_DEPTH_FUNC_LEQUAL : d->ds.df;   // vtx_cut, mesh_cut
    DY_SET1(dc, (uint32_t)(dfv >= 1 && dfv <= 8 ? (VkCompareOp)(dfv - 1) : VK_COMPARE_OP_ALWAYS), vk.vkCmdSetDepthCompareOp(g_cb, DY.dc));
    if (V.vrs) vrs_draw(d, p, sh);   // the draw's fragment shading rate: DM_VK_VRS_DIST (blended draws keep the pipeline's), DM_VK_VRS_KEYS
    // The depth bounds test (SetDepthBounds): a fragment passes when the depth already stored at its sample lies in [lo, hi]. Bounds no stored depth can meet (min above max,
    // out of range, NaN) go to the GPU as (1, 0), which rejects every fragment as the Switch's GPU does, the pixel shader's side effects included; Vulkan takes bounds in
    // [0, 1] only (no VK_EXT_depth_range_unrestricted). Without a depth attachment there is no stored depth and no test. A device without depthBounds ignores the bounds, as before
    { float bb[2]; int kind = hd && V.depth_bounds ? dbnd_resolve(d->dbnd.on, d->dbnd.lo, d->dbnd.hi, bb) : DBND_OFF;
      if (kind == DBND_EMPTY) { bb[0] = 1; bb[1] = 0; }
      static _Atomic int told_;   // what the game asked for, once, when the device cannot test it
      if (hd && !V.depth_bounds && d->dbnd.on && dbnd_resolve(1, d->dbnd.lo, d->dbnd.hi, (float[2]){0}) != DBND_OFF && !atomic_exchange(&told_, 1))
          VLOG("depth bounds (%g, %g) asked for, but the device has no depthBounds feature: the bounds are ignored", d->dbnd.lo, d->dbnd.hi);
      DY_SET1(dbt, (uint32_t)(kind != DBND_OFF), vk.vkCmdSetDepthBoundsTestEnable(g_cb, DY.dbt));
      if (kind != DBND_OFF) DY_SET(dbb, bb, vk.vkCmdSetDepthBounds(g_cb, bb[0], bb[1])); }
    DY_SET1(stt, (uint32_t)(hs && d->ds.st), vk.vkCmdSetStencilTestEnable(g_cb, DY.stt));
    #define SOP(x) ((x) >= 1 && (x) <= 8 ? (VkStencilOp)((x) - 1) : VK_STENCIL_OP_KEEP)
    #define SCMP(x) ((x) >= 1 && (x) <= 8 ? (VkCompareOp)((x) - 1) : VK_COMPARE_OP_ALWAYS)
    { uint32_t so[8] = {SOP(d->ds.fail_f), SOP(d->ds.zpass_f), SOP(d->ds.zfail_f), SCMP(d->ds.sf_f), SOP(d->ds.fail_b), SOP(d->ds.zpass_b), SOP(d->ds.zfail_b), SCMP(d->ds.sf_b)};
      DY_SET(sop, so, (vk.vkCmdSetStencilOp(g_cb, VK_STENCIL_FACE_FRONT_BIT, so[0], so[1], so[2], so[3]), vk.vkCmdSetStencilOp(g_cb, VK_STENCIL_FACE_BACK_BIT, so[4], so[5], so[6], so[7]))); }
    #undef SOP
    #undef SCMP
    { uint32_t sm[6] = {d->st_vmask[0], d->st_vmask[1], d->st_wmask[0], d->st_wmask[1], d->st_ref[0], d->st_ref[1]};
      DY_SET(smask, sm, (vk.vkCmdSetStencilCompareMask(g_cb, VK_STENCIL_FACE_FRONT_BIT, sm[0]), vk.vkCmdSetStencilCompareMask(g_cb, VK_STENCIL_FACE_BACK_BIT, sm[1]),
                         vk.vkCmdSetStencilWriteMask(g_cb, VK_STENCIL_FACE_FRONT_BIT, sm[2]), vk.vkCmdSetStencilWriteMask(g_cb, VK_STENCIL_FACE_BACK_BIT, sm[3]),
                         vk.vkCmdSetStencilReference(g_cb, VK_STENCIL_FACE_FRONT_BIT, sm[4]), vk.vkCmdSetStencilReference(g_cb, VK_STENCIL_FACE_BACK_BIT, sm[5]))); }
    int bias_bit = d->poly.mode == NVN_POLYGON_MODE_POINT ? NVN_POLYGON_OFFSET_ENABLE_POINT : d->poly.mode == NVN_POLYGON_MODE_LINE ? NVN_POLYGON_OFFSET_ENABLE_LINE : NVN_POLYGON_OFFSET_ENABLE_FILL;
    int bias = (d->poly.offset_en & bias_bit) != 0;
    DY_SET1(dbe, (uint32_t)(bias), vk.vkCmdSetDepthBiasEnable(g_cb, DY.dbe));
    { float db[3] = {bias ? d->po.units : 0, bias && V.depth_bias_clamp ? d->po.clamp : 0, bias ? d->po.factor : 0}; DY_SET(db, db, vk.vkCmdSetDepthBias(g_cb, db[0], db[1], db[2])); }
    DY_SET1(rd, (uint32_t)(d->rast_discard != 0), vk.vkCmdSetRasterizerDiscardEnable(g_cb, DY.rd));
    DY_SET(bc, d->blend_color, vk.vkCmdSetBlendConstants(g_cb, d->blend_color));
    if (!DY.valid) vk.vkCmdSetLineWidth(g_cb, 1.0f);
    // The device does not enable primitive restart for list or patch topologies (DM_VK_LIST_RESTART=0: restart on for every topology, as NVN sets it)
    int strip_or_fan = topo == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP || topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
                    || topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN || topo == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY
                    || topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    int restart = di && d->restart.on && (!lr_on || strip_or_fan);
    if (restart) { uint32_t all = di->itype == 0 ? 0xff : di->itype == 1 ? 0xffff : 0xffffffffu; if (d->restart.index != all) VRED_ONCE("primitive restart index %#x is not the all-ones index Vulkan restarts at", d->restart.index); }
    if (!mesh) DY_SET1(pr, (uint32_t)(restart), vk.vkCmdSetPrimitiveRestartEnable(g_cb, DY.pr));
    DY.valid = 1;
    // A game's vertex hook (NULL unless a game's host code sets it, dm/host/android/dbfz_aspect.c): it may rewrite the draw's vertices in guest memory before the GPU reads them
    if (vka_vertex_hook && !mesh && sh[0] && d->nattr > 0 && !(di && di->ind) && !(dw && dw->ind))
        vka_vertex_hook(sh[0]->key, d->vbuf[0].address, d->stream[0].stride, di ? di->ibuf : 0, di ? (int)di->itype : -1, di ? di->base_vertex : 0, dw ? (int32_t)dw->first : 0,
                        dw ? (int32_t)dw->count : (int32_t)di->count, DY.vp.width, DY.vp.height < 0 ? -DY.vp.height : DY.vp.height);
    if (vka_vp_adjust.on) {   // the hook's viewport for this draw; the next draw sets its own (DY.vp holds what the GPU has)
        VkViewport v2 = DY.vp; float w = v2.width, h = v2.height;
        float left = w < 0 ? v2.x + w : v2.x, top = h < 0 ? v2.y + h : v2.y, cx = left + vka_vp_adjust.fx * fabsf(w), cy = top + vka_vp_adjust.fy * fabsf(h);
        v2.x = cx + (v2.x - cx) * vka_vp_adjust.kx; v2.width = w * vka_vp_adjust.kx;
        v2.y = cy + (v2.y - cy) * vka_vp_adjust.ky; v2.height = h * vka_vp_adjust.ky;
        DY_SET(vp, v2, vk.vkCmdSetViewport(g_cb, 0, 1, &v2));
        vka_vp_adjust.on = 0;
    }
    if (g_rtl_pass && rtl_room()) {   // DM_VK_RT_LOG: the draw's state
        char cm[200]; size_t cn = 0;
        for (uint32_t i = 0; i < R.ncolor && cn < sizeof cm; i++) if (R.cf[i]) cn += (size_t)snprintf(cm + cn, sizeof cm - cn, " c%u mask %x out %x blend %d(%d,%d,%d/%d,%d,%d)", i, k.att[i].mask,
                                                                                          fs ? fs->fcomp[i] : 0, k.att[i].en, k.att[i].src, k.att[i].dst, k.att[i].op, k.att[i].srca, k.att[i].dsta, k.att[i].opa);
        int32_t cnt = dw ? dw->count : di->count, ins = dw ? dw->instances : di->instances;
        VLOG("rt log draw %u: %s %016llx fragment %016llx prim %d count %d instances %d indirect %#llx; cull %u (NVN %d) front %u (NVN %d) depth test %u write %u op %u clamp %u stencil %u discard %u "
             "alpha func %u; vp %g,%g %gx%g %g-%g sc %d,%d %ux%u;%s", g_rtl_d++, mesh ? "mesh" : "vertex", (unsigned long long)(mesh ? (sh[7] ? sh[7]->key : 0) : sh[0] ? sh[0]->key : 0),
             (unsigned long long)(sh[1] ? sh[1]->key : 0), prim, cnt, ins, (unsigned long long)ind, DY.cull, d->poly.cull, DY.ff, d->poly.front, DY.dt, DY.dw, DY.dc, k.depth_clamp, DY.stt, DY.rd,
             k.alpha_func, DY.vp.x, DY.vp.y, DY.vp.width, DY.vp.height, DY.vp.minDepth, DY.vp.maxDepth, DY.sc.offset.x, DY.sc.offset.y, DY.sc.extent.width, DY.sc.extent.height, cm);
        // Attribute 0 (the position, as these volume boxes use it): format, stream, and for a direct draw of 16- or 32-bit floats the extent of the vertices of its first 256 vertices / indices
        if (!mesh && d->nattr > 0 && rtl_room()) {
            va_st a = d->attr[0]; uint32_t sd = a.stream < 16 ? d->stream[a.stream].stride : 0; uint64_t base = a.stream < 16 ? d->vbuf[a.stream].address : 0;
            int nc = a.fmt == NVN_FORMAT_R32F || a.fmt == NVN_FORMAT_R16F ? 1 : a.fmt == NVN_FORMAT_RG32F || a.fmt == NVN_FORMAT_RG16F ? 2 : a.fmt == NVN_FORMAT_RGB32F || a.fmt == NVN_FORMAT_RGB16F ? 3
                   : a.fmt == NVN_FORMAT_RGBA32F || a.fmt == NVN_FORMAT_RGBA16F ? 4 : 0;
            int half = a.fmt == NVN_FORMAT_R16F || a.fmt == NVN_FORMAT_RG16F || a.fmt == NVN_FORMAT_RGB16F || a.fmt == NVN_FORMAT_RGBA16F;
            float mn[4] = {0}, mx[4] = {0}; int nv = 0; uint32_t raw[2][4] = {{0}};
            if (nc && !ind && base) for (int v = 0; v < cnt && v < 256; v++) {
                uint8_t b[16] = {0}; float f[4] = {0}; int64_t vi = dw ? (int64_t)dw->first + v : -1;
                if (di) {   // an indexed draw: the vertex its v-th index names (u8 / u16 / u32 indices)
                    uint32_t ix = 0; int isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
                    if (!di->ibuf || !cpu_read(di->ibuf + (uint64_t)v * isz, &ix, (size_t)isz)) break;
                    vi = (int64_t)di->base_vertex + ix;
                }
                if (vi < 0 || !cpu_read(base + (uint64_t)vi * sd + a.offset, b, (size_t)nc * (half ? 2 : 4))) break;
                if (v < 2) memcpy(raw[v], b, 16);
                for (int c = 0; c < nc; c++) {
                    if (half) { uint16_t h; memcpy(&h, b + 2 * c, 2); uint32_t sg = (uint32_t)(h >> 15) << 31, e = h >> 10 & 31, m = h & 1023, u;
                                u = e == 0 ? (m ? 0 : sg) : e == 31 ? sg | 0x7f800000 | m << 13 : sg | (e + 112) << 23 | m << 13; memcpy(&f[c], &u, 4);
                                if (e == 0 && m) f[c] = (sg ? -1.f : 1.f) * (float)m / 16777216.f; }
                    else memcpy(&f[c], b + 4 * c, 4);
                    if (!nv || f[c] < mn[c]) mn[c] = f[c]; if (!nv || f[c] > mx[c]) mx[c] = f[c];
                }
                nv++;
            }
            VLOG("rt log draw %u vertices: attribute 0 format %#x offset %u stream %u stride %u buffer %#llx size %#llx first %d (-2 - base vertex when indexed); %d vertices read: min %g %g %g %g max %g %g %g %g; raw %08x %08x %08x %08x | %08x %08x %08x %08x",
                 g_rtl_d - 1, a.fmt, a.offset, a.stream, sd, (unsigned long long)base, (unsigned long long)(a.stream < 16 ? d->vbuf[a.stream].size : 0), dw ? dw->first : di ? -2 - di->base_vertex : -1, nv,
                 mn[0], mn[1], mn[2], mn[3], mx[0], mx[1], mx[2], mx[3], raw[0][0], raw[0][1], raw[0][2], raw[0][3], raw[1][0], raw[1][1], raw[1][2], raw[1][3]);
        }
    }
    if (hd) {   // DM_VK_PARTLOG / DM_VK_ZLOG: the draw's depth state (vka_rp_zstats)
        int zt = (int)DY.dt, zw = (int)DY.dw, op = (int)DY.dc & 7, dir = !zt ? 0 : op == VK_COMPARE_OP_LESS || op == VK_COMPARE_OP_LESS_OR_EQUAL ? 1 : op == VK_COMPARE_OP_GREATER || op == VK_COMPARE_OP_GREATER_OR_EQUAL ? 2 : 0;
        g_zs.nd++; g_zs.nt += zt; g_zs.nw += zw; if (zt) g_zs.op[op]++;
        int flip = dir && g_zdir && dir != g_zdir; if (flip) g_zs.flips++; if (dir) g_zdir = dir;
        if (zw && (op == VK_COMPARE_OP_ALWAYS || op == VK_COMPARE_OP_NOT_EQUAL)) g_zs.naw++;
        g_zs.ns += DY.stt != 0; g_zs.nb += DY.dbe != 0; g_zs.nrd += DY.rd != 0;
        if (g_zlog_pass && zlog_room())
            VLOG("zlog draw %u of the part in pass %llu: test %d write %d op %d%s stencil %u bias %u (%g %g %g) discard %u cull %u %s %016llx/%016llx vp %g,%g %gx%g %g-%g sc %d,%d %ux%u", g_zpart_d, (unsigned long long)vka_n_rp,
                 zt, zw, op, flip ? " FLIP" : "", DY.stt, DY.dbe, DY.db[0], DY.db[1], DY.db[2], DY.rd, DY.cull, mesh ? "mesh" : "vertex", (unsigned long long)(mesh ? (sh[7] ? sh[7]->key : 0) : sh[0] ? sh[0]->key : 0),
                 (unsigned long long)(sh[1] ? sh[1]->key : 0), DY.vp.x, DY.vp.y, DY.vp.width, DY.vp.height, DY.vp.minDepth, DY.vp.maxDepth, DY.sc.offset.x, DY.sc.offset.y, DY.sc.extent.width, DY.sc.extent.height);
    }
    g_zpart_d++;
    vka_oq_draw();   // counting samples passed: the pass's first draw (or the first after a report, a reset or a clear) begins an occlusion query

    PT(7);
    if (g_fs_sub) g_sub_drawn = 1;   // (prepass_draw: its depth reached the draw)
    vka_fgui_draw(sh[1] ? sh[1]->key : 0, R.nci ? R.cim[0] : NULL);   // the pre-UI pass and the UI composite (vka_fgui.c)
    vka_fgui_draw_log(mesh ? 0 : sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, R.nci && R.cim[0] ? R.cim[0]->serial : 0);   // DM_FG_UI_T2T_LOG
    // The draw
    uint32_t inst = (uint32_t)((dw ? dw->instances : di->instances) > 0 ? (dw ? dw->instances : di->instances) : 1), binst = d->b.base_instance;
    if (vka_gp_active) vka_gp_note(mesh ? 'm' : 'v', mesh ? sh[7]->key : sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, mesh ? (ind ? 0 : (uint64_t)dw->count) : (uint64_t)(dw ? dw->count : di->count) * inst);
    if (vka_gp_active) vka_gp_draw(mesh ? 'm' : 'v', mesh ? sh[7]->key : sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, (uint32_t)(dw ? dw->count : di->count), inst,
                                   di && !di->ind ? di->itype : -1, di && !di->ind ? di->ibuf : 0);   // DM_VK_GPUPROF_DRAWS (vka_gprof.c)
    // DM_VK_GPUPROF_PSTATS: the draw call inside a pipeline statistics query of the profiled frame (vka_gprof.c)
    #define PSQ(call) do { int q_ = vka_gp_active ? vka_gp_draw_begin(g_cb, sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, (uint32_t)(vp.width < 0 ? -vp.width : vp.width), \
                                                                    (uint32_t)(vp.height < 0 ? -vp.height : vp.height), \
                                                                    di ? di->ibuf : 0, (uint32_t)(di ? di->count : dw->count), di ? di->base_vertex : dw->first, vp.x) : -1; call; vka_gp_draw_end(g_cb, q_); } while (0)
    if (turf_n && g_tdg.due) { g_tdg.due = 0;   // DM_VK_TURF_DIAG (3)
        VLOG("turf diag: frame %llu draw: DM_VK_TAN_DERIV %d, pixel %016llx variant %u (8/9: derived tangent), depth format %u test %u write %u op %u (game's NVN func %u, %s), stencil test %u, "
             "colour targets %u mask %#x, cull %u, %u instances x %u corners", (unsigned long long)vka_frame(), VKA_ENV("DM_VK_TAN_DERIV", 0), sh[1] ? (unsigned long long)sh[1]->key : 0ull, turf_fsv,
             (unsigned)R.df, (unsigned)DY.dt, (unsigned)DY.dw, (unsigned)DY.dc, (unsigned)d->ds.df, vpc_df ? "EQUAL drawn LEQUAL with depth writes" : "as the game", (unsigned)DY.stt, (unsigned)R.ncolor, (unsigned)d->chmask.mask, (unsigned)DY.cull, turf_n, VKA_TURF_VPB); }
    if (turf_n && g_turf_idx >= 2) {   // undergrowth (DM_VK_UG_VS): 6 indices (2 triangles) over 4 vertices; leaf / leaf_near (0,1,2) (0,2,3), stalk (0,1,2) (2,1,3)
        static vka_span ix; static int ixok;
        if (!ixok && vka_static(24, 4, &ix)) { static const uint16_t T[12] = {0, 1, 2, 0, 2, 3, 0, 1, 2, 2, 1, 3}; memcpy(ix.ptr, T, sizeof T); ixok = 1; }
        if (ixok) { ib_bind(ix.buf, ix.off, VK_INDEX_TYPE_UINT16); vk.vkCmdDrawIndexed(g_cb, 6, turf_n, g_turf_idx == 3 ? 6u : 0u, 0, g_turf_first); vka_turf_drawn(dw, turf_n); }
    } else if (turf_n && g_turf_idx) {   // the lawn: 12 indices (glsl/mk_rasen.py's 4 triangles) over 6 vertices
        static vka_span ix; static int ixok;
        if (!ixok && vka_static(24, 4, &ix)) { static const uint16_t T[12] = {0, 1, 2, 1, 3, 4, 1, 4, 2, 3, 5, 4}; memcpy(ix.ptr, T, sizeof T); ixok = 1; }
        if (ixok) { ib_bind(ix.buf, ix.off, VK_INDEX_TYPE_UINT16);
                    if (lawn_args) vk.vkCmdDrawIndexedIndirect(g_cb, LW.buf, (VkDeviceSize)lawn_args * 4, 1, 20);   // DM_VK_RASEN_CS: the list's count, its compute wrote it
                    else vk.vkCmdDrawIndexed(g_cb, 12, turf_n, 0, 0, g_turf_first);
                    vka_turf_drawn(dw, turf_n); }
    } else if (turf_n) { if (lawn_args) vk.vkCmdDrawIndirect(g_cb, LW.buf, (VkDeviceSize)lawn_args * 4, 1, 16); else vk.vkCmdDraw(g_cb, g_turf_vpb, turf_n, 0, g_turf_first); vka_turf_drawn(dw, turf_n); }   // DM_VK_TURF_VS: instance = blade record (firstInstance 0: the shader's record index)
    else if (memu_e) {   // through compute: the record's arguments, which the batch's passes wrote (vka_memu_draw.inc)
        VkDeviceSize ro = MB.rec.off + ((VkDeviceSize)memu_e->rec * VKA_MEMU_REC_WORDS + VKA_MEMU_R_DRAW) * 4;
        if (memu_e->indexed) { ib_bind(MB.arena, 0, VK_INDEX_TYPE_UINT32); vk.vkCmdDrawIndexedIndirect(g_cb, MB.rec.buf, ro, 1, 20); }
        else vk.vkCmdDrawIndirect(g_cb, MB.rec.buf, ro, 1, 16);
    } else if (mesh) {   // count workgroups of the task shader, or of the mesh shader without one (the device's limit per dimension: maxTaskWorkGroupCount / maxMeshWorkGroupCount, 65535 on the Adreno 840)
        if (ind) {
            VkBuffer b; VkDeviceSize o;
            if (!vka_mdx_args(ind, &b, &o)) SKIPD(VKS_GUESTMEM, "indirect mesh draw record at %#llx not in placed guest RAM, or its {count, 1, 1} copy not made: skipped", (unsigned long long)ind);
            if (vk.vkCmdDrawMeshTasksIndirectEXT) vk.vkCmdDrawMeshTasksIndirectEXT(g_cb, b, o, 1, 12);
            else SKIPD(VKS_FEATURE, "vkCmdDrawMeshTasksIndirectEXT not available: skipped");
        } else {
            static uint32_t largest; if ((uint32_t)dw->count > largest) { largest = (uint32_t)dw->count; static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("mesh draw: largest so far %u workgroups (task %016llx mesh %016llx)", largest, sh[6] ? (unsigned long long)sh[6]->key : 0ull, (unsigned long long)sh[7]->key); }
            uint32_t maxg = sh[6] ? V.task_groups : V.mesh_groups;
            if ((uint32_t)dw->count > maxg) SKIPD(VKS_FEATURE, "mesh draw of %d workgroups: more than the device's %u in one dimension; skipped", dw->count, maxg);
            vk.vkCmdDrawMeshTasksEXT(g_cb, (uint32_t)dw->count, 1, 1);
        }
    } else if (expand) {   // quads or a line loop: indirect quads converted by compute (qdx), direct on the CPU
        if (expand == 1 && ind && dw && !dw->mdi_cnt) {
            VkBuffer qb; VkDeviceSize qo; VkBuffer qib = vka_qdx_ib();
            if (!qib || !vka_qdx_args(ind, &qb, &qo)) SKIP("indirect quad draw at %#llx not prepared: skipped", (unsigned long long)ind);
            ib_bind(qib, 0, VK_INDEX_TYPE_UINT32);
            vk.vkCmdDrawIndexedIndirect(g_cb, qb, qo, 1, 20);
        } else {
            int32_t n = dw ? dw->count : di->count;
            if (n <= 0) return;
            uint32_t count = (uint32_t)n, *src = NULL;
            uint32_t nout = expand == 1 ? count / 4 * 6 : expand == 3 ? vka_quad_strip_capacity(count) : count + 1;
            // Reject incomplete or unrepresentable strips before copying the index buffer.
            if (!nout) return;
            if (di && !(src = read_indices(di->ibuf, di->itype, count))) SKIP("indices at %#llx are not readable: the draw is skipped", (unsigned long long)di->ibuf);
            vka_span s;
            if (!vka_scratch(4 * (VkDeviceSize)nout, 4, &s)) { free(src); return; }
            uint32_t *o = (uint32_t *)s.ptr, base = dw ? (uint32_t)dw->first : 0;
            #define IX(i) (src ? src[i] : base + (i))
            if (expand == 1) for (uint32_t q = 0; q < count / 4; q++) { static const uint8_t t[6] = {0, 1, 2, 0, 2, 3}; for (int j = 0; j < 6; j++) o[6 * q + j] = IX(4 * q + t[j]); }
            else if (expand == 3) nout = vka_quad_strip(o, src, base, count, d->restart.on, d->restart.index);
            else { for (uint32_t i = 0; i < count; i++) o[i] = IX(i); o[count] = IX(0); }
            #undef IX
            free(src);
            ib_bind(s.buf, s.off, VK_INDEX_TYPE_UINT32);
            vk.vkCmdDrawIndexed(g_cb, nout, inst, 0, di ? di->base_vertex : 0, binst);
        }
    } else if (dw) {
        if (ind) { VkBuffer b, cb; VkDeviceSize o, co; if (ind_peek(sh, ind, mdi, mdi_n, mdi_st, 0)) { g_skipped++; return; }
                   VRED_ONCE("indirect draws: outside vertex shaders, the driver segment's base instance (c0 + 0x644) reads the record's, not the GPU's");
                   if (mdi_n) { if (mdi_ranges(ind, mdi, mdi_n, mdi_st, 16, &b, &o, &cb, &co)) { ind_snap(ind, (uint64_t)(mdi_n - 1) * mdi_st + 16, &b, &o); ind_snap(mdi, 4, &cb, &co); vk.vkCmdDrawIndirectCount(g_cb, b, o, cb, co, mdi_n, mdi_st); } else mdi_cpu(0, ind, mdi, mdi_n, mdi_st); }
                   else { int bc = vka_tf_bytecount(g_cb, dw->xfb, ind, inst, 0, tfc);   // a DrawTransformFeedback draw at a geometry capture's control + 16: by its byte count, or nothing (vka_tf.c)
                          if (bc < 0) return;
                          if (!bc) {
                              if (!addr_need(ind, 16, &b, &o, "indirect draw arguments") || (o & 3)) SKIPD(VKS_GUESTMEM, "indirect draw arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)ind);
                              if (tfc) vka_tf_begin(g_cb);
                              ind_snap(ind, 16, &b, &o); PSQ(vk.vkCmdDrawIndirect(g_cb, b, o, 1, 16));
                              if (tfc) vka_tf_end(g_cb); } } }
        else {
            if (tfc) vka_tf_begin(g_cb);
            PSQ(vk.vkCmdDraw(g_cb, (uint32_t)dw->count, inst, (uint32_t)dw->first, binst));
            if (tfc) vka_tf_end(g_cb);
        }
    } else if (list_restart) {   // DM_VK_LIST_RESTART (above): the list's complete triangles, restart indices taken out
        if (di->count <= 0) return;
        uint32_t count = (uint32_t)di->count;
        uint32_t max_index = di->itype == 0 ? UINT8_MAX : di->itype == 1 ? UINT16_MAX : UINT32_MAX;
        uint32_t plain_count = vka_tri_list_plain_count(count, d->restart.index, max_index);
        size_t width = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
        VkBuffer ib;
        VkDeviceSize io;
        VkIndexType it = VK_INDEX_TYPE_UINT32;
        if (plain_count && (width != 1 || V.idx8)
            && addr_need(di->ibuf, width * (uint64_t)count, &ib, &io, "an index buffer") && io % width == 0) {
            count = plain_count;
            it = width == 1 ? VK_INDEX_TYPE_UINT8 : VK_INDEX_TYPE_UINT16;
        } else {
            uint32_t *indices = read_indices(di->ibuf, di->itype, count);
            if (!indices) SKIPD(VKS_GUESTMEM, "triangle-list restart indices at %#llx are not readable: skipped", (unsigned long long)di->ibuf);
            count = vka_tri_list_restart(indices, count, d->restart.index);
            if (count) {
                VkDeviceSize bytes = (VkDeviceSize)count * sizeof *indices;
                vka_span scratch;
                if (!vka_scratch(bytes, 4, &scratch)) { free(indices); return; }
                memcpy(scratch.ptr, indices, bytes);
                ib = scratch.buf; io = scratch.off;
            }
            free(indices);
        }
        if (count) {
            ib_bind(ib, io, it);
            if (tfc) vka_tf_begin(g_cb);
            PSQ(vk.vkCmdDrawIndexed(g_cb, count, inst, 0, di->base_vertex, binst));
            if (tfc) vka_tf_end(g_cb);
        }
    } else {
        VkBuffer ib; VkDeviceSize io; VkIndexType it = di->itype == 0 ? VK_INDEX_TYPE_UINT8 : di->itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
        size_t isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
        if (it == VK_INDEX_TYPE_UINT8 && !V.idx8) {   // 8-bit indices on a device without them: widened on the CPU
            if (ind) SKIPD(VKS_FEATURE, "an indirect draw of 8-bit indices on a device without them: skipped");
            uint32_t *src = read_indices(di->ibuf, 0, (uint32_t)di->count); vka_span s;
            if (!src || !vka_scratch(2 * (VkDeviceSize)di->count + 4, 4, &s)) { free(src); SKIP("8-bit indices at %#llx not readable: skipped", (unsigned long long)di->ibuf); }
            for (int i = 0; i < di->count; i++) ((uint16_t *)s.ptr)[i] = (uint16_t)src[i];
            free(src); ib = s.buf; io = s.off; it = VK_INDEX_TYPE_UINT16;
            if (restart) VRED_ONCE("primitive restart with widened 8-bit indices");
        } else if (ijoin) {   // the run's next object: its offset in the table, one more instance; nothing recorded unless something was since the run's last draw
            if (vka_enc_total() == RUN.mark) { RUN.table[RUN.n++] = (uint32_t)(i_d / 16); RUN.args[1] = RUN.n; g_inst_joined++; g_draws++; inst_fast_arm(d, rt, has_rt, sc, has_sc, di, 0); PT(8); return; }
            inst_close(); g_inst_falls++;   // (a dynamic state was set for it): drawn alone after all
            vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); DY.pipe = p; g_pd[0].n = 0;
            if (g_pipe_forget_ds) VB.vin_stale = 1;
            vin_bind(d); VBC.valid = 0;
            if (!sets_push(&lay, VK_PIPELINE_BIND_POINT_GRAPHICS, 0)) { g_skipped++; return; }
            ijoin = 0; ib = i_ib; io = i_io; it = i_it;
        } else if (!addr_need(di->ibuf, ind ? isz : isz * (uint64_t)(di->count > 0 ? di->count : 1), &ib, &io, "an index buffer") || io % isz) SKIPD(VKS_GUESTMEM, "index buffer at %#llx is not in placed guest RAM: skipped", (unsigned long long)di->ibuf);
        VkBuffer pb; VkDeviceSize po;   // DM_VK_VB_SNAP: only indices bound in place (not the widened 8-bit copy)
        int ib_cpu = vka_addr_run(di->ibuf, 1, &pb, &po) != 0;   // 0: an NVN sparse pool's physical pages, not CPU-readable at ibuf
        if (!ind && di->count > 0 && ib_cpu && !(pb == ib && po == io && vb_snap(di->ibuf, isz * (uint64_t)di->count, &ib, &io)))
            { race_add(0, 0, 0, di->ibuf, isz * (uint64_t)di->count, ib, io, 8);   // DM_VK_RACE (only when bound in place)
              if (vka_meminv_on) vka_meminv_note(MI_R_IB, di->ibuf, isz * (uint64_t)di->count);   // DM_VK_MEM_INVENTORY
              if (nvn_dirty_wb_active()) nvn_dirty_wb_read_k((const void *)(uintptr_t)di->ibuf, (size_t)(isz * (uint64_t)di->count), vka_sub_n(), WBK_INDEX); }   // DM_NVN_WB: index buffers read in place too
        const gsbp_rec *gr = ind && !sh[2] && gsbp_on() ? gsbp_find(ind) : NULL;
        if (gr) {   // the chunk's own indices, every triangle (DM_VK_GS_BYPASS)
            VkBuffer gb; VkDeviceSize go; VkIndexType gt = gr->itype == 0 ? VK_INDEX_TYPE_UINT8 : gr->itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
            size_t gsz = gr->itype == 0 ? 1 : gr->itype == 1 ? 2 : 4;
            if ((gt != VK_INDEX_TYPE_UINT8 || V.idx8) && gr->count > 0 && vka_addr(gr->ibuf, gsz * (uint64_t)gr->count, &gb, &go, NULL) && !(go % gsz)) {
                ib_bind(gb, go, gt);
                vk.vkCmdDrawIndexed(g_cb, (uint32_t)gr->count, (uint32_t)gr->inst, 0, gr->base_vertex, binst);
                g_draws++; PT(8); return;
            }
        }
        // DM_VK_IB_FIRST=1 (live; default 0): a direct draw whose indices lie in the bound index buffer past its offset, at a multiple of the index size, keeps the binding
        // and starts at firstIndex instead of binding the buffer again at its own offset. How often that would apply is counted either way (the pace line)
        uint32_t fidx = 0;
        int ib_in = !ind && !istart && IB.valid && g_vb_filter && IB.b == ib && IB.t == it && io >= IB.o && (io - IB.o) % isz == 0 && (io - IB.o) / isz < 0x40000000u;
        if (!ind && !istart && !(IB.valid && g_vb_filter && IB.b == ib && IB.o == io && IB.t == it)) { g_ib_binds++; g_ib_same += ib_in; }
        if (ib_in && VKA_ENV("DM_VK_IB_FIRST", 0)) fidx = (uint32_t)((io - IB.o) / isz);
        else ib_bind(ib, io, it);
        if (ind) { VkBuffer b, cb; VkDeviceSize o, co; if (ind_peek(sh, ind, mdi, mdi_n, mdi_st, 1)) { g_skipped++; return; }
                   if (mdi_n) { if (mdi_ranges(ind, mdi, mdi_n, mdi_st, 20, &b, &o, &cb, &co)) { ind_snap(ind, (uint64_t)(mdi_n - 1) * mdi_st + 20, &b, &o); ind_snap(mdi, 4, &cb, &co); vk.vkCmdDrawIndexedIndirectCount(g_cb, b, o, cb, co, mdi_n, mdi_st); } else mdi_cpu(1, ind, mdi, mdi_n, mdi_st); }
                   else { if (!addr_need(ind, 20, &b, &o, "indirect draw arguments") || (o & 3)) SKIPD(VKS_GUESTMEM, "indirect draw arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)ind);
                          ind_snap(ind, 20, &b, &o); PSQ(vk.vkCmdDrawIndexedIndirect(g_cb, b, o, 1, 20)); } }
        else if (istart) {   // the run's first draw: indirect, its instance count raised by the draws that join
            RUN.args[0] = (uint32_t)di->count; RUN.args[1] = 1; RUN.args[2] = 0; RUN.args[3] = (uint32_t)di->base_vertex; RUN.args[4] = 0;
            vk.vkCmdDrawIndexedIndirect(g_cb, i_aa.buf, i_aa.off, 1, 20); RUN.mark = vka_enc_total(); g_inst_runs++;
            inst_fast_arm(d, rt, has_rt, sc, has_sc, di, 1);
        } else {
            if (tfc) vka_tf_begin(g_cb);
            PSQ(vk.vkCmdDrawIndexed(g_cb, (uint32_t)di->count, inst, fidx, di->base_vertex, binst));
            if (tfc) vka_tf_end(g_cb);
        }
    }
    #undef PSQ
    g_draws++; g_cnt_prev = g_cnt_join; g_cnt_join = 0;
    if (icand && !istart && !RUN.open) { if (inst_snap(&g_ia, p, i_ib, i_io, i_it, di, d)) g_ia.mark = vka_enc_total(); } else g_ia.valid = 0;   // a run may start from this draw
    PT(8);
    vka_ctl_pass_draw(sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0);   // "passdump": the pass's shaders
    { uint64_t vka_frame(void); static uint64_t fr = ~0ull; static int on;   // DM_VK_DRAW_LOG=1 (live): each draw's shaders, colour targets and sampled textures (C/T serial:WxH:VkFormat)
      if (vka_frame() != fr) { fr = vka_frame(); on = (int)VKA_ENV("DM_VK_DRAW_LOG", 0); }
      if (on) { char o[900]; size_t on_ = 0; o[0] = 0; vka_img *m;
          for (int i = 0; i < R.nci && on_ < sizeof o - 60; i++) if (R.cim[i]) on_ += (size_t)snprintf(o + on_, sizeof o - on_, " C%llu:%ux%u:%d", (unsigned long long)R.cim[i]->serial, R.cim[i]->w, R.cim[i]->h, (int)R.cim[i]->f.vk);
          for (int i = 0; i < g_wk.n[1] && on_ < sizeof o - 60; i++) { const vka_res *r = &g_wk.r[1][i];
              if (r->what == VKA_R_TEX && r->tid && (m = vka_tex_id_img(r->tid, g_cb))) on_ += (size_t)snprintf(o + on_, sizeof o - on_, " T%llu:%ux%u:%d", (unsigned long long)m->serial, m->w, m->h, (int)m->f.vk); }
          VLOG("draw vs %016llx fs %016llx:%s", sh[0] ? (unsigned long long)sh[0]->key : 0ull, sh[1] ? (unsigned long long)sh[1]->key : 0ull, o); } }
    if (vka_nan_on() >= 2 && vka_nan_split(R.cim, R.nci)) vka_rp_end();   // DM_VK_NANSCAN=2: a scan inside the game's pass
}

int dm_sdk_ounce(void);
static int g_nvn2 = -1;
void vka_set_nvn2(int on) { g_nvn2 = on != 0; }
int vka_nvn2(void) { if (g_nvn2 < 0) g_nvn2 = dm_sdk_ounce(); return g_nvn2; }   // first called at a dispatch or a capture, after the modules are loaded
// ---------- PowerVR: upscaler network replaced by a linear blit (DM_VK_UPS_BLIT) ----------
// DKB's upscaler network (compute 14a8aaf3e0a9edbd, 27x12 groups) costs ~13 ms a frame on the PowerVR DXT-48-1536. A linear vkCmdBlitImage from the
// scene picture (the largest texture it samples in the storage image's format, smaller than it) into its storage image costs about 1 ms. Measured in the
// pvrplaced shim prototype (Pixel 10 Pro XL, same scene): 16.3 -> 20.7 fps, the picture slightly softer. Default on for Imagination's driver; live switch.
static int ups_blit(vka_shader *cs) {
    int on = VKA_ENV("DM_VK_UPS_BLIT", vka_pvr_tuned()) != 0;
    static int told = -1; if (on != told) { told = on; VLOG("upscaler blit (DKB's upscaler network replaced by a linear blit): %s", on ? "on (DM_VK_UPS_BLIT=0: off)" : "off (DM_VK_UPS_BLIT=1: on)"); }
    if (!on || cs->key != 0x14a8aaf3e0a9edbdull) return 0;
    vka_img *dst = NULL, *src = NULL;
    for (int i = 0; i < g_wk.n[5]; i++) {
        const vka_res *r = &g_wk.r[5][i]; vka_img *m;
        if (r->what == VKA_R_IMG && r->tid && (m = vka_tex_id_img(r->tid, g_cb)) && (!dst || (uint64_t)m->w * m->h > (uint64_t)dst->w * dst->h)) dst = m;
    }
    if (!dst) return 0;
    for (int i = 0; i < g_wk.n[5]; i++) {
        const vka_res *r = &g_wk.r[5][i]; vka_img *m;
        if (r->what == VKA_R_TEX && r->tid && (m = vka_tex_id_img(r->tid, g_cb)) && m != dst && m->f.vk == dst->f.vk && m->w < dst->w && m->h < dst->h &&
            (!src || (uint64_t)m->w * m->h > (uint64_t)src->w * src->h)) src = m;
    }
    if (!src) { VRED_ONCE("upscaler blit: no sampled texture of the target's format %d: the network runs", (int)dst->f.vk); return 0; }
    VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)src->w, (int32_t)src->h, 1}},
                     {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)dst->w, (int32_t)dst->h, 1}}};
    vka_barrier(g_cb);
    vk.vkCmdBlitImage(g_cb, src->img, VK_IMAGE_LAYOUT_GENERAL, dst->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);   // every game image stays in GENERAL
    vka_barrier(g_cb);
    return 1;
}
// ---------- Ocarina of Time's movie network replaced by a linear blit ----------
// agl's upscaler network (the game's 1536x864 scene and its movies to 2560x1440). Movies: 49dff010b9832251 turns the decoded picture into an image, nine programs (DM_VK_CS_SKIP, ~1.2 s a frame on the PowerVR) process it and 4f41ccf24f163e0d
// writes the 2560x1440 result. With the nine skipped, the image the first one wrote is blitted into the last one's storage image instead (DM_VK_MOVIE_BLIT=0: off, black)
// shortcut: assumes the first program's largest storage image holds the picture in a blittable colour format; check its line in the log when a movie looks wrong
static uint32_t g_mov_tid;
static vka_img *largest_storage(void) {
    vka_img *best = NULL, *m;
    for (int i = 0; i < g_wk.n[5]; i++) { const vka_res *r = &g_wk.r[5][i];
        if (r->what == VKA_R_IMG && r->tid && (m = vka_tex_id_img(r->tid, g_cb)) && (!best || (uint64_t)m->w * m->h > (uint64_t)best->w * best->h)) { best = m; } }
    return best;
}
// The network's first program reads the picture it upscales: in the game the 1536x864 scene (agl's upscaler, as in DKB), in a movie the decoded picture. Its largest
// sampled texture is what the last program's target gets instead (in a movie the same image the first program of the movie wrote)
static void movie_input(void) {
    vka_img *best = NULL, *m; uint32_t tid = 0;
    for (int i = 0; i < g_wk.n[5]; i++) { const vka_res *r = &g_wk.r[5][i];
        if (r->what == VKA_R_TEX && r->tid && (m = vka_tex_id_img(r->tid, g_cb)) && (!best || (uint64_t)m->w * m->h > (uint64_t)best->w * best->h)) { best = m; tid = r->tid; } }
    if (tid) g_mov_tid = tid;
}
static int movie_blit(vka_shader *cs) {
    if (cs->key != 0x49dff010b9832251ull && cs->key != 0x4f41ccf24f163e0dull) return 0;
    if (!VKA_ENV("DM_VK_MOVIE_BLIT", 1)) return 0;
    if (cs->key == 0x49dff010b9832251ull) {   // the picture: runs as usual, its image is remembered by texture ID
        g_mov_tid = 0;
        for (int i = 0; i < g_wk.n[5]; i++) { const vka_res *r = &g_wk.r[5][i]; vka_img *m, *b = largest_storage();
            if (r->what == VKA_R_IMG && r->tid && (m = vka_tex_id_img(r->tid, g_cb)) && m == b) { g_mov_tid = r->tid; break; } }
        return 0;
    }
    vka_img *dst = largest_storage(), *src = g_mov_tid ? vka_tex_id_img(g_mov_tid, g_cb) : NULL;
    if (!dst || !src || src == dst) { VRED_ONCE("movie blit: no picture image (%s): the movie stays black", src ? "same as the target" : "the first program wrote none"); return 0; }
    static int told; if (!told++) VLOG("movie blit: picture %ux%u VkFormat %d → target %ux%u VkFormat %d (linear blit in place of the movie network)", src->w, src->h, (int)src->f.vk, dst->w, dst->h, (int)dst->f.vk);
    VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)src->w, (int32_t)src->h, 1}},
                     {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)dst->w, (int32_t)dst->h, 1}}};
    vka_barrier(g_cb);
    vk.vkCmdBlitImage(g_cb, src->img, VK_IMAGE_LAYOUT_GENERAL, dst->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
    vka_barrier(g_cb);
    return 1;
}
// ---------- Ocarina of Time's in-game upscaler bypassed (DM_VK_NDSR_BYPASS), as Lichii's "No sharpening" ----------
// In the game the frame's end runs agl's NDSR networks (shader map: agl_ndsr_vr.pck, agl_ndsr_vr_light.pck; f8965bffbdf51d78, a335c1db6270c355, fa3033d05c0a41d6 seen):
// over 90 ms of GPU a frame on the PowerVR DXT-48-1536, and their packed R32_UINT writes came out black and white. Every dispatch of theirs is skipped (no pipeline made);
// the tonemapped scene (the largest float texture the frame's first NDSR dispatch samples) is copied, or blitted where sizes or formats differ, into each float storage
// image at least its size they would write (the output). Lichii (docs/nx2/oot-network-bypass.md) does the same on its Eden fork.
// shortcut: picks images by size and kind, not by the networks' descriptors; check the "NDSR bypass" log line when the picture is wrong
static int ndsr_key(uint64_t k) {
    static const uint64_t K[] = {0xf8965bffbdf51d78ull, 0xd17eefaff4f0bc23ull, 0xddc1143b7932a93eull, 0x92918e9b7e2f89a4ull, 0x3426ccfe7d691d0full, 0x14c10aa70b81f04eull,
        0xf407ab4429b8eae6ull, 0xcaf3a6e1b2f70605ull, 0x49e67caae643e42aull, 0x3bed6a425f72e4d6ull, 0x7a5a51af95b27ae5ull, 0xc16ce0c879c981a3ull, 0xe30678db92cf66ffull,
        0x4aa7eec58d2fa656ull, 0x45f7364945aff920ull, 0x17c6bd35f159a957ull, 0x57cdcd5913bd385full, 0xe4b49569547e3d47ull, 0xf0c1f33f84b619dcull, 0xaec4dfce7ab3cefaull,
        0x1fdc85178b60f6ceull, 0xa335c1db6270c355ull, 0x9327ea56aafa15b9ull, 0x8df148d58b7cbe8eull, 0x927ceaf3cf1be240ull, 0xfa3033d05c0a41d6ull, 0x48d00da84b3484dfull,
        0xaad7ea7e5c02f41dull, 0x6160882513197af3ull, 0xb106afba1a18faa9ull, 0x2f9bca45ef842a3bull, 0xd8fffc05afaaa981ull, 0x04135bb812a0d66eull, 0x7c511cc23ff85d14ull,
        0xc8b20adc9d4978e0ull, 0xbdb298c6aa71a298ull, 0xd99fbeeb53d38847ull};
    for (size_t i = 0; i < sizeof K / sizeof *K; i++) if (K[i] == k) return 1;
    return 0;
}
// Presents against the bypass (worker thread, J_PRESENT, the same thread as ndsr_bypass). Kokiri M17: before some presents the game makes no NDSR dispatch and shows a
// picture without our depth fog (and without the falling leaves): the flashes (11 of 600 presents). Returns 1 for a present without a bypass after one with: the worker then
// shows the present before again (DM_VK_NDSR_PRESENT_HOLD, vka_worker.c). Only one in a row, so menus and loads (no NDSR at all) show after one present
static uint64_t g_ndsr_bp_n, g_ndsr_pres; static int g_ndsr_seen;
int vka_ndsr_present_note(void) {
    g_ndsr_pres++;   // ndsr_bypass: a new game frame begins after each present
    static uint64_t last_bp, n, nobp; static int prev_bp;
    int bp = g_ndsr_bp_n != last_bp; last_bp = g_ndsr_bp_n;
    if (!g_ndsr_seen) return 0;   // no bypass yet (other games, the title)
    int lone = !bp && prev_bp; prev_bp = bp;
    n++; nobp += !bp;
    if (n % 600 == 0) { VLOG("NDSR bypass presents: %llu of 600 without a bypass before them", (unsigned long long)nobp); nobp = 0; }
    return lone;
}
static int g_nf_quiet;   // ndsr_bypass's calls: no "replaced by" line (sizes alternate every call)
static int ndsr_fsr(int tin, int tout, vka_img *a, vka_img *b, VkFormat fb, int sq, int kernel, const int rc[8]);
static void ndsr_bypass(void) {
    static uint64_t fr = ~0ull, fp = ~0ull; static uint32_t src_tid, out_tid; vka_img *m;
    // The first NDSR dispatch after a present (DM_VK_NDSR_BY_PRESENT=1, live, default 1; 0: the first in a frame number, the old rule). Kokiri (M18, 30.11.): two game frames
    // can share one frame number (and a number then has none); the second one's picture was copied without the depth fog: a flash of the clear world
    int newf = vka_frame() != fr, newp = g_ndsr_pres != fp;
    if (VKA_ENV("DM_VK_NDSR_BY_PRESENT", 1) ? newp : newf) {   // the frame's first NDSR dispatch: its input
        if (newp && !newf) g_dfog_st.samefr++;
        fp = g_ndsr_pres;
        // Frames between two NDSR frames had no bypass, no depth fog: their picture is not ours (Kokiri M15 flash: a frame without fog and without the falling leaves).
        // Short gaps (1..3 frames, in play) are logged with their frame numbers; long ones are menus and loads
        if (fr != ~0ull && vka_frame() > fr + 1) {
            uint64_t gap = vka_frame() - fr - 1; g_dfog_st.nondsr += (uint32_t)gap;
            static int ng; if (gap <= 3 && ng < 40) { ng++; VLOG("NDSR bypass: %llu frame(s) without an NDSR dispatch before frame %llu (at %.2f s)", (unsigned long long)gap, (unsigned long long)vka_frame(), (now_ns() % 1000000000000ull) / 1e9); }
        }
        fr = vka_frame(); src_tid = 0; vka_img *best = NULL;
        for (int i = 0; i < g_wk.n[5]; i++) { const vka_res *r = &g_wk.r[5][i];
            if (r->what == VKA_R_TEX && r->tid && r->tid != out_tid && (m = vka_tex_id_img(r->tid, g_cb)) && !m->f.kind && m->f.bw == 1 &&
                (!best || (uint64_t)m->w * m->h > (uint64_t)best->w * best->h)) { best = m; src_tid = r->tid; } }
        dfog_dyn_update();
        if (best) dfog_ndsr_apply(best, src_tid);
        vrsd_frame_end();   // DM_VK_VRS_DIST: the next frame's rate image
    }
    vka_img *src = src_tid ? vka_tex_id_img(src_tid, g_cb) : NULL, *dst = NULL; uint32_t dtid = 0;
    if (!src) { VRED_ONCE("NDSR bypass: no float texture sampled by the first network dispatch: the picture stays as it is"); return; }
    for (int i = 0; i < g_wk.n[5]; i++) { const vka_res *r = &g_wk.r[5][i];
        if (r->what == VKA_R_IMG && r->tid && (m = vka_tex_id_img(r->tid, g_cb)) && m != src && !m->f.kind && m->f.bw == 1 && m->w >= src->w && m->h >= src->h &&
            (!dst || (uint64_t)m->w * m->h > (uint64_t)dst->w * dst->h)) { dst = m; dtid = r->tid; } }
    if (!dst) return;   // an intermediate (smaller or integer): nothing reads it once the networks are skipped
    out_tid = dtid; g_ndsr_bp_n++; g_ndsr_seen = 1;
    int same = dst->f.vk == src->f.vk && dst->w == src->w && dst->h == src->h;
    {   // every change of the scene size (DRS) or the output, at most once a second (review 08.12.: the first 4 only hid when DRS swallowed a gain)
        static uint32_t lw, lh, lo; static uint64_t lt; uint64_t now = ss_now();
        if ((src->w != lw || src->h != lh || dtid != lo) && now - lt >= 1000000000ull) {
            VLOG("NDSR bypass: scene tid %u %ux%u VkFormat %d → output tid %u %ux%u VkFormat %d (%s)", src_tid, src->w, src->h, (int)src->f.vk, dtid, dst->w, dst->h, (int)dst->f.vk, same ? "copy" : "blit");
            lw = src->w; lh = src->h; lo = dtid; lt = now;
        }
    }
    // DM_VK_BLIT_DRAW=1 (live, default 0): the copy / blit as NDSR FSR's compute pass (kernel 2 nearest = the copy, 1 bilinear = the linear blit) instead of a transfer
    // job (PowerVR: its own job, synced hard between fragment jobs). Only B10G11R11 outputs (ndsr_fsr's store); others and a refusal stay transfers
    static uint64_t bd_f0, bd_n, bd_t; int bd = VKA_ENV("DM_VK_BLIT_DRAW", 0) != 0; bd_t++;
    if (!bd_f0 || vka_frame() < bd_f0) bd_f0 = vka_frame();
    else if (vka_frame() - bd_f0 >= 600) { double fr = (double)(vka_frame() - bd_f0); if (bd) VLOG("NDSR bypass: %.1f of %.1f copies / blits a frame as compute passes (DM_VK_BLIT_DRAW=1)", bd_n / fr, bd_t / fr); bd_f0 = vka_frame(); bd_n = bd_t = 0; }
    if (bd) { const int rc[8] = {0, 0, (int)src->w, (int)src->h, 0, 0, (int)dst->w, (int)dst->h};
              g_nf_quiet = 1; int ok = ndsr_fsr((int)src_tid, (int)dtid, src, dst, dst->f.vk, 0, same ? 2 : 1, rc); g_nf_quiet = 0;
              if (ok) { bd_n++; vka_img_written(dst); return; } }   // (ndsr_fsr has its own barriers before and after)
    vka_barrier(g_cb);
    if (same) { VkImageCopy c = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {src->w, src->h, 1}};
                vk.vkCmdCopyImage(g_cb, src->img, VK_IMAGE_LAYOUT_GENERAL, dst->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c); }
    else { VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)src->w, (int32_t)src->h, 1}},
                            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)dst->w, (int32_t)dst->h, 1}}};
           vk.vkCmdBlitImage(g_cb, src->img, VK_IMAGE_LAYOUT_GENERAL, dst->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR); }
    vka_img_written(dst);
    vka_barrier(g_cb);
}
int vka_is_ndve_key(uint64_t k) {
    switch (k) {
        case 0xc2fc2ddd604c25e7ull: case 0x4f41ccf24f163e0dull: case 0xba079f68ae288dbaull:
        case 0xa8b4fb48fee0ccf8ull: case 0xe2eebd7ba18fe35full: case 0xe6be82d835fbe4d3ull:
        case 0x9442573ee4ace011ull: case 0x0a56002cdc7e1fceull: case 0xd15370a382630d4eull:
        case 0x7f7ff0f36b54d90full: case 0x5a7d69b067a7f011ull: case 0x329e4b0f0b3f2bc6ull:
        case 0x7653fe5f6ef0b2f2ull: case 0xb6e34b46dea44278ull: case 0x3f18f89630c05813ull:
        case 0x539ad3b353758de0ull: case 0xd72077c4b6cc264full: case 0xab9a92b55950ec02ull:
        case 0xc41f451b88a050f6ull: case 0x55ee6dc89a2b64e2ull: case 0x49dff010b9832251ull:
        case 0x8e98d86c0e4a7b53ull:
            return 1;
        default:
            return 0;
    }
}
// A compute shader's float storage images bound to textures viewed in an integer format (Ocarina of Time packs RGB9E5 and R11G11B10 texels into integer bits and stores them
// through R32_UINT texture views, agl_ndsr_vr_light a335c1db6270c355): on the Switch the shader's registers are written as the bound format's integers, bit for bit. The
// translator types such an image float (its format is not in the shader facts), and a float view of the same size in its place (vka_tex.c class_twin) converts the bits as
// floats. So the dispatch uses a pipeline whose module has those images retyped to the texture's class (vka_shader_img_module), and their records ask for views of that class.
// From the walk (walk_all, just before). The dispatch's one pipeline: the retyped one when some image is retyped, else (or when the retyped module cannot be made) the base
// one; VK_NULL_HANDLE while the one it needs is made in the background (vka_pso_wait set: the caller skips the dispatch). Only that pipeline is asked for: until 2026-11-19
// the base pipeline was obtained first and the retyped one after it, so a dispatch with retyped images had its base pipeline made too, never dispatched, and on the
// frame path (DM_VK_CS_ASYNC) its retyped pipeline was queued only once the base one was there: two compiles in a row before a first-use effect showed (Pokemon Pokopia on
// Turnip v32: 4fb03a033366f0b2 1196 ms, then 1183 ms). DM_VK_IMG_RETYPE=0: never retyped (the class twin views, as before)
// Buffer textures bound as texel buffers (vka_tbuf.c) too: their views are of the texture's own format, so a float image over an R32_UINT one read the counts it holds converted
// (Orbitals: Unreal's Niagara draw-argument compute 742f0130cd7af9e4 read a particle count of 75 from its RWBuffer<uint> as 0x37160000, 75 x 2^-23, and wrote that as the
// instance count of an indexed indirect draw: 924 million quads, a GPU timeout seconds into the first area)
static VkPipeline cs_pipe(vka_shader *cs, const vka_layout *lay, int may_skip) {
    uint64_t um = 0, sm = 0, fm = 0; vka_res *r = g_wk.r[5];
    if (VKA_ENV("DM_VK_IMG_RETYPE", 1)) {
        for (int i = 0; i < g_wk.n[5]; i++) {
            int img = r[i].what == VKA_R_IMG && (r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER);
            int tex = r[i].what == VKA_R_TEX && (r[i].desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE
                                                 || r[i].desc == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER);   // (a texture: its fetches and samples)
            if (!(img || tex) || r[i].binding >= 64 || (r[i].dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT))) continue;
            int c = r[i].tid ? vka_tex_id_class_rec(r[i].tid) : 0; uint64_t bit = 1ull << r[i].binding;
            if (r[i].elem) c = 0;   // (an array binding keeps its float type)
            if (c == 1) um |= bit; else if (c == 2) sm |= bit; else fm |= bit;
        }
        uint64_t mixed = (um & sm) | ((um | sm) & fm); um &= ~mixed; sm &= ~mixed;   // (an array binding with elements of more than one class keeps its float type)
    }
    if (um | sm) {
        VkPipeline q = vka_cs_pipeline_img(cs, lay, um, sm, may_skip);
        if (q) {
            for (int i = 0; i < g_wk.n[5]; i++) if ((r[i].what == VKA_R_IMG || r[i].what == VKA_R_TEX) && r[i].binding < 64 && ((um | sm) >> r[i].binding & 1)) r[i].dim |= um >> r[i].binding & 1 ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT;
            return q;
        }
        if (vka_pso_wait) return VK_NULL_HANDLE;   // being made in the background: the dispatch skipped, not run with the base pipeline
    }
    return may_skip ? vka_cs_pipeline_frame(cs, lay) : vka_cs_pipeline(cs, lay);   // (VK_NULL_HANDLE while being made in the background, DM_VK_CS_ASYNC: the dispatch skipped)
}
// ---------- FSR 1 in place of a game's neural upscaler (DM_VK_NDSR) ----------
// AMD's EASU (and RCAS, DM_VK_NDSR_SHARP) as compute passes from the upscaler's input texture to its output image (vka_ndsr_fsr.h, dm/gfx/vk_android/fsr/): edge-adaptive
// instead of the stretch's bilinear blit, for a fraction of the emulated network's GPU time. With RCAS the EASU pass writes the replay's own RGBA16F intermediate image of the
// output's size and RCAS writes the output. The output (B10G11R11) is stored as floats where the format has storage use, else as its packed words through an R32_UINT view
// (Qualcomm's driver: no B10G11R11 storage). sq: the input holds sqrt(colour) (agl's light upscaler): the passes run on it and the last one squares. kernel: 0 EASU (with RCAS),
// 1 a bilinear sample, 2 the nearest texel. 0 = not done (no push descriptors, another output format, no view): the caller blits or lets the network run
#ifdef __ANDROID__
#include <ndsr/vka_ndsr_fsr.h>
#include <ndsr/vka_ndsr_sgsr.h>
#else
#include "vka_ndsr_fsr.h"
#include "vka_ndsr_sgsr.h"
#endif
// The passes' interface (fsr/ndsr_out.h NDSR_ABI), which ndsr_spv.py writes into each generated header (VKA_NDSR_FSR_ABI, VKA_NDSR_SGSR_ABI): 2, the network's rectangles
// (ndsr_rects) and RGBA8 outputs, push constants of NF_PC words; 1 (headers made before it, which have no such define), whole textures and B10G11R11 outputs only, 72
// bytes. The host code takes the headers' interface, so the rectangles and RGBA8 come on together with the passes that read them once the headers are regenerated. Headers
// of two interfaces (one regenerated, the other not) would run passes with push constants of the other size: NDSR_ABI_MIXED, and the stand-ins stay off (the network runs)
#ifndef VKA_NDSR_FSR_ABI
#define VKA_NDSR_FSR_ABI 1
#endif
#ifndef VKA_NDSR_SGSR_ABI
#define VKA_NDSR_SGSR_ABI 1
#endif
#if VKA_NDSR_FSR_ABI != VKA_NDSR_SGSR_ABI
#warning "vka_ndsr_fsr.h and vka_ndsr_sgsr.h are of different interfaces: run dm/gfx/vk_android/ndsr_spv.py to regenerate both; the NDSR stand-ins stay off"
#define NDSR_ABI_MIXED 1
#define NDSR_RECTS 0
#else
#define NDSR_ABI_MIXED 0
#define NDSR_RECTS (VKA_NDSR_FSR_ABI >= 2)
#endif
enum { NF_EASU, NF_EASU_MID, NF_EASU_PACKED, NF_RCAS, NF_RCAS_PACKED, NF_EASU_RGBA8, NF_RCAS_RGBA8, NF_EASU_RGB10, NF_RCAS_RGB10, NF_N };
// The passes' push constants, 24 words: EASU / RCAS: con0..con3 (16), the size of the output rectangle (2), its origin in the output (2), the input rectangle (4, floats:
// origin and size in input texels, inside which every tap stays: fsr/ndsr_crop.h); SGSR: ViewportInfo (4), size (2), origin (2), the input rectangle (4). Interface 1: 18 words
#define NF_PC 24
#define NF_PC_BYTES (NDSR_RECTS ? NF_PC * 4 : 72)
// How the output is stored (ndsr_out.h): floats into B10G11R11, its packed words through an R32_UINT view, or RGBA8; -1: an output no pass can store
enum { NS_FLOAT, NS_PACKED, NS_RGBA8, NS_RGB10, NS_COUNT };
static int ns_store(VkFormat fb) {
    static int st_ok = -1;
#ifdef __ANDROID__
    if (fb == VK_FORMAT_A2B10G10R10_UNORM_PACK32) {
        static int rgb_ok = -1;
        if (rgb_ok < 0) {
            VkFormatProperties fp; VkPhysicalDeviceFeatures pf;
            vk.vkGetPhysicalDeviceFormatProperties(V.pd, fb, &fp);
            vk.vkGetPhysicalDeviceFeatures(V.pd, &pf);
            rgb_ok = pf.shaderStorageImageExtendedFormats && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
        }
        return rgb_ok ? NS_RGB10 : -1;
    }
#endif
    if (fb == VK_FORMAT_R8G8B8A8_UNORM) return NDSR_RECTS ? NS_RGBA8 : -1;   // (storage use is required of RGBA8 by Vulkan; the passes of interface 2)
    if (fb != VK_FORMAT_B10G11R11_UFLOAT_PACK32) return -1;
    if (st_ok < 0) { VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, fb, &fp); st_ok = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
                     VLOG("NDSR FSR: B10G11R11 %s", st_ok ? "has storage use here: stored as floats" : "has no storage use here: stored as packed words through an R32_UINT view"); }
    return st_ok ? NS_FLOAT : NS_PACKED;
}
// The network's rectangles, from its pushed constants (ndsr_iface: the push bank): words 0-3 the input's x0, y0, x1, y1 and words 4-7 the output's, inclusive integers.
// Xenoblade Chronicles X: Definitive Edition: 0 0 959 539 | 0 0 1919 1079, the 1080p crop of its 3840x2160 window texture, which the whole texture's scale stretched over.
// r: input x, y, w, h, output x, y, w, h. Taken when both lie inside their textures, else (and with DM_VK_NDSR_RECT=0, live) the whole textures, as before
static void ndsr_rects(const vka_dstate *d, const vka_img *a, const vka_img *b, int r[8]) {
    int32_t w[8]; memcpy(w, d->b.push[1], sizeof w);
    int ok = w[0] >= 0 && w[1] >= 0 && w[0] <= w[2] && w[1] <= w[3] && (uint32_t)w[2] < a->w && (uint32_t)w[3] < a->h
          && w[4] >= 0 && w[5] >= 0 && w[4] <= w[6] && w[5] <= w[7] && (uint32_t)w[6] < b->w && (uint32_t)w[7] < b->h;
    if (NDSR_RECTS && ok && VKA_ENV("DM_VK_NDSR_RECT", 1)) { r[0] = w[0]; r[1] = w[1]; r[2] = w[2] - w[0] + 1; r[3] = w[3] - w[1] + 1; r[4] = w[4]; r[5] = w[5]; r[6] = w[6] - w[4] + 1; r[7] = w[7] - w[5] + 1; }
    else { r[0] = r[1] = r[4] = r[5] = 0; r[2] = (int)a->w; r[3] = (int)a->h; r[6] = (int)b->w; r[7] = (int)b->h; }
}
static struct { int state; VkDescriptorSetLayout dsl; VkPipelineLayout lay; VkSampler samp; VkPipeline p[NF_N][2][3]; signed char bad[NF_N][2][3];
                VkImage mid; VkDeviceMemory mem; VkImageView mv; uint32_t mw, mh; } g_nf;
static void nf_mid_free(void *p) { VkImage *a = p; vk.vkDestroyImageView(V.dev, (VkImageView)(uintptr_t)a[1], NULL); vk.vkDestroyImage(V.dev, a[0], NULL); vk.vkFreeMemory(V.dev, (VkDeviceMemory)(uintptr_t)a[2], NULL); free(p); }
static int nf_ready(void) {
    if (g_nf.state) return g_nf.state > 0;
    g_nf.state = -1;
    if (!V.push_desc) { VRED("NDSR FSR: no push descriptors: the stretch instead"); return 0; }
    VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 2, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, NF_PC_BYTES};
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f};
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_nf.dsl);
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_nf.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_nf.lay);
    if (!r) r = vk.vkCreateSampler(V.dev, &si, NULL, &g_nf.samp);
    if (r) { VRED("NDSR FSR: layouts %d: the stretch instead", r); return 0; }
    g_nf.state = 1; return 1;
}
static VkPipeline nf_pipe(int which, int sq, int kernel) {   // made at first use, by module, input encoding and kernel (specialization constants 0 and 1)
    VkPipeline *out = &g_nf.p[which][sq][kernel];
    if (*out || g_nf.bad[which][sq][kernel]) return *out;
#define NF_MODULE(name) {vka_ndsr_##name, sizeof vka_ndsr_##name}
    static const struct { const uint32_t *code; size_t size; } modules[NF_N] = {
        NF_MODULE(easu), NF_MODULE(easu_mid), NF_MODULE(easu_packed), NF_MODULE(rcas), NF_MODULE(rcas_packed),
#if NDSR_RECTS
        NF_MODULE(easu_rgba8), NF_MODULE(rcas_rgba8),
#ifdef __ANDROID__
        NF_MODULE(easu_rgb10), NF_MODULE(rcas_rgb10),
#endif
#endif
    };
#undef NF_MODULE
    if (!modules[which].code) return VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = modules[which].size, .pCode = modules[which].code}; VkShaderModule m = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
    uint32_t sv[2] = {(uint32_t)sq, (uint32_t)kernel}; VkSpecializationMapEntry se[2] = {{0, 0, 4}, {1, 4, 4}};   // (RCAS has no constant 1: an entry for an absent ID is allowed)
    VkSpecializationInfo spi = {2, se, sizeof sv, sv};
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                      .module = m, .pName = "main", .pSpecializationInfo = &spi}, .layout = g_nf.lay};
    if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, out);
    if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
    if (r) { *out = VK_NULL_HANDLE; g_nf.bad[which][sq][kernel] = 1; VRED("NDSR FSR: pipeline %d (input %s, kernel %d): %d", which, sq ? "sqrt" : "linear", kernel, r); }
    return *out;
}
static int nf_mid(uint32_t w, uint32_t h) {   // the intermediate image for RCAS (RGBA16F, storage and sampled, kept in GENERAL); the old one goes once the GPU is past it
    if (g_nf.mid && g_nf.mw == w && g_nf.mh == h) return 1;
    if (g_nf.mid) { VkImage *a = malloc(3 * sizeof *a); if (a) { a[0] = g_nf.mid; a[1] = (VkImage)(uintptr_t)g_nf.mv; a[2] = (VkImage)(uintptr_t)g_nf.mem; vka_after(vka_exec_cur_fence(), nf_mid_free, a); } }
    g_nf.mid = VK_NULL_HANDLE; g_nf.mv = VK_NULL_HANDLE; g_nf.mem = VK_NULL_HANDLE; g_nf.mw = g_nf.mh = 0;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &g_nf.mid);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, g_nf.mid, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &g_nf.mem);
    if (!r) r = vk.vkBindImageMemory(V.dev, g_nf.mid, g_nf.mem, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_nf.mid, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r) r = vk.vkCreateImageView(V.dev, &vi, NULL, &g_nf.mv);
    if (r) { VRED_ONCE("NDSR FSR: intermediate image %ux%u: %d; sharpening off", w, h, r); return 0; }
    vka_img_barrier(g_cb, g_nf.mid, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    g_nf.mw = w; g_nf.mh = h; return 1;
}
static uint32_t nf_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void nf_pass(VkPipeline pipe, VkImageView src, VkImageLayout ls, VkImageView dst, VkImageLayout ld, const uint32_t pc[NF_PC], uint32_t w, uint32_t h) {
    VkDescriptorImageInfo ii[2] = {{g_nf.samp, src, ls}, {VK_NULL_HANDLE, dst, ld}};
    VkWriteDescriptorSet wr[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[0]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &ii[1]}};
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_nf.lay, 0, 2, wr);
    vka_compute_push_invalidate();   // the dispatches' last push is no longer bound (another layout disturbs set 0): the next dispatch pushes again (push_same, DM_VK_PUSH_DEDUP)
    vk.vkCmdPushConstants(g_cb, g_nf.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, NF_PC_BYTES, pc);
    vk.vkCmdDispatch(g_cb, (w + 7) / 8, (h + 7) / 8, 1);
}
int vka_ndsr_abi(void) { return NDSR_ABI_MIXED ? 0 : VKA_NDSR_FSR_ABI; }   // the stand-ins' interface in this build, 0 mixed headers (vka_fgui.c fg_ui_src ndsr)
static int ndsr_fsr(int tin, int tout, vka_img *a, vka_img *b, VkFormat fb, int sq, int kernel, const int rc[8]) {   // fb: the output texture's format (vka_tex_id_vkfmt); rc: ndsr_rects
    int ns = ns_store(fb);
    if (!nf_ready() || ns < 0 || !(a->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return 0;
    VkImageLayout la = VK_IMAGE_LAYOUT_GENERAL, lb = VK_IMAGE_LAYOUT_GENERAL;
    VkImageView va = vka_tex_id_view_rec(tin, g_cb, 1, 0, &la);   // dim 1: 2D; sampled
    int packed = ns == NS_PACKED;
    uint32_t ow = (uint32_t)rc[6], oh = (uint32_t)rc[7];
    VkImageView vb = packed ? vka_tex_id_view_bits(tout, g_cb, &lb) : vka_tex_id_view_rec(tout, g_cb, 1, 1, &lb);   // (a storage view: the image gains storage use if it had none)
    if (!va || !vb) { VRED_ONCE("NDSR FSR: no %s view (texture IDs %d -> %d)", va ? "output" : "input", tin, tout); return 0; }
    float sharp = VKA_ENVF("DM_VK_NDSR_SHARP", 0.25);   // RCAS's sharpness in stops (0 = the most, AMD's default 0.25); below 0: no RCAS
    int rcas = kernel == 0 && sharp >= 0 && nf_mid(ow, oh);
    VkPipeline p1 = nf_pipe(rcas ? NF_EASU_MID : ns == NS_RGB10 ? NF_EASU_RGB10 : ns == NS_RGBA8 ? NF_EASU_RGBA8 : packed ? NF_EASU_PACKED : NF_EASU, rcas ? 0 : sq, kernel),
               p2 = rcas ? nf_pipe(ns == NS_RGB10 ? NF_RCAS_RGB10 : ns == NS_RGBA8 ? NF_RCAS_RGBA8 : packed ? NF_RCAS_PACKED : NF_RCAS, sq, 0) : VK_NULL_HANDLE;
    if (!p1 || (rcas && !p2)) return 0;
    float sx = (float)rc[2] / ow, sy = (float)rc[3] / oh, rw = 1.0f / a->w, rh = 1.0f / a->h;
    // AMD's FsrEasuConOffset: the input rectangle (its size the viewport, its origin the offset) of the input texture onto the output rectangle
    float easu[16] = {sx, sy, 0.5f * sx - 0.5f + rc[0], 0.5f * sy - 0.5f + rc[1], rw, rh, rw, -rh, -rw, 2 * rh, rw, 2 * rh, 0, 4 * rh, 0, 0};
    uint32_t pc[NF_PC] = {0}; for (int i = 0; i < 16; i++) pc[i] = nf_bits(easu[i]);
    pc[16] = ow; pc[17] = oh; pc[18] = rcas ? 0 : (uint32_t)rc[4]; pc[19] = rcas ? 0 : (uint32_t)rc[5];
    for (int i = 0; i < 4; i++) pc[20 + i] = nf_bits((float)rc[i]);   // the input rectangle: the bilinear and nearest kernels' origin, and every kernel's taps (ndsr_crop.h)
    vka_barrier(g_cb);
    nf_pass(p1, va, la, rcas ? g_nf.mv : vb, rcas ? VK_IMAGE_LAYOUT_GENERAL : lb, pc, ow, oh);
    if (rcas) {
        vka_barrier(g_cb);
        memset(pc, 0, 64); pc[0] = nf_bits(exp2f(-sharp));   // FsrRcasCon's con0.x (the packed half at word 1 is for the 16-bit path)
        pc[18] = (uint32_t)rc[4]; pc[19] = (uint32_t)rc[5];
        nf_pass(p2, g_nf.mv, VK_IMAGE_LAYOUT_GENERAL, vb, lb, pc, ow, oh);
    }
    vka_barrier(g_cb);
    static uint32_t lw, lh, lo, lk; if (!g_nf_quiet && (a->w != lw || a->h != lh || b->w != lo || (uint32_t)(kernel << 2 | sq << 1 | rcas) != lk)) {   // logged again at every size or mode change
        lw = a->w; lh = a->h; lo = b->w; lk = (uint32_t)(kernel << 2 | sq << 1 | rcas);
        VLOG("NDSR upscaler replaced by %s: %dx%d at %d,%d of %ux%u -> %ux%u at %d,%d of %ux%u, input %s, output %s (DM_VK_NDSR: 0 the game's network, 1 the stretch, 2 FSR 1, 3 nearest)",
             kernel == 1 ? "a bilinear sample" : kernel == 2 ? "the nearest texel" : rcas ? "FSR 1 (EASU + RCAS)" : "FSR 1 (EASU)", rc[2], rc[3], rc[0], rc[1], a->w, a->h, ow, oh, rc[4], rc[5], b->w, b->h,
             sq ? "sqrt(colour), squared at the end" : "linear", ns == NS_RGB10 ? "RGB10A2" : ns == NS_RGBA8 ? "RGBA8" : packed ? "packed words (R32_UINT view)" : "floats"); }
    return 1;
}
// agl's NDSR network by its interface (the upscaler networks of agl_ndsr.pck, agl_ndsr_vr.pck and agl_ndsr_vr_light.pck in every library seen: Donkey Kong Bananza 24,
// Ocarina of Time 52, Mario Kart World 30, Splatoon Raiders 20): HMMA lowered in the module, one combined 2D texture (the input), one written 2D storage image (the output), one
// read-only storage buffer (the weights) and the push bank (the rectangles); nothing else but the support buffer and driver segments. A purely spatial network: no history,
// motion or depth, so a spatial upscaler can take its place
// Whether a network that DM_VK_NDSR can replace has been dispatched in this run (its input and output fit, whatever the mode): the launcher's in-game panel shows its
// Upscaler rows only then (Native.ndsrStatus, nxlaunch.c). 0 = not yet
static _Atomic int g_ndsr_fits;
__attribute__((visibility("default"))) int nxhost_ndsr_status(void) { return atomic_load_explicit(&g_ndsr_fits, memory_order_relaxed); }
static int ndsr_iface(const vka_shader *s) {
    const dmsh_vk_entry *e = s->e;
    if (!e || !s->b || e->stage != DMSH_VK_STAGE_CS || !(e->flags & DMSH_VK_F_HMMA)) return 0;
    int nt = 0, ni = 0, ns = 0, nb = 0;
    for (unsigned i = 0; i < e->bind_count; i++) {
        const dmsh_vk_bind *x = &s->b[i];
        switch (x->kind) {
        case DMSH_VK_KIND_TEX: if (x->desc != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || !x->skind || x->dim != 1 || x->count > 1) return 0; nt++; break;
        case DMSH_VK_KIND_IMG: if (x->desc != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || !(x->flags & DMSH_VK_BF_RW) || (x->flags & DMSH_VK_BF_ATOMIC) || x->dim != 1 || x->count > 1) return 0; ni++; break;
        case DMSH_VK_KIND_SBUF: if (x->flags & DMSH_VK_BF_RW) return 0; ns++; break;
        case DMSH_VK_KIND_DRVCB: if (x->reg == DMSH_PUSH_BANK) nb++; break;
        case DMSH_VK_KIND_SUPPORT: break;
        default: return 0;
        }
    }
    return nt == 1 && ni == 1 && ns == 1 && nb == 1;
}
static int ndsr_known(const vka_shader *s) {
    const dmsh_vk_entry *ce = s->e;
    return s->key == 0x14a8aaf3e0a9edbdull || s->key == 0x9e5597e2fcfc3c2full || s->key == 0x7629d857a0a93833ull || s->key == 0x3b716012fcd10575ull
                  || (ce->local[0] == 128 && ce->local[1] == 1 && ce->local[2] == 1 && ce->shared >= 8000 && ce->shared <= 12000 && (ce->flags & 0x84) == 0x84);
}
int vka_ndsr_candidate(const vka_shader *s) { return ndsr_known(s) || ndsr_iface(s); }
// ---------- SGSR 1 in place of a game's neural upscaler (DM_VK_NDSR=4) ----------
// Qualcomm's Snapdragon Game Super Resolution 1 (vka_ndsr_sgsr.h, dm/gfx/vk_android/sgsr/ndsr_sgsr.comp, BSD-3-Clause): a 12-tap Lanczos-like scale with edge-adaptive
// sharpening in one compute pass, made for Adreno. The same contract as FSR's passes (ndsr_fsr): the layouts, sampler and pass of nf_ready / nf_pass, the stores of
// fsr/ndsr_out.h (B10G11R11 as floats where it has storage use, else packed words through an R32_UINT view), sq squares at the end. 0 = not done: the caller runs FSR 1
static struct { VkPipeline p[NS_COUNT][2][2]; signed char bad[NS_COUNT][2][2]; } g_sg;   // [store (ns_store)][sq][a0]
// a0: the RGBA8 store writes alpha 0 (specialization constant 2, NDSR headers of interface 3: fsr/ndsr_out.h NDSR_ALPHA_SPEC; vka_fgrules.h fgr_ui_alpha decides it)
static int ndsr_sgsr(int tin, int tout, vka_img *a, vka_img *b, VkFormat fb, int sq, const int rc[8], int a0) {   // fb: the output texture's format (vka_tex_id_vkfmt); rc: ndsr_rects
    int ns = ns_store(fb);
    if (!nf_ready() || ns < 0 || !(a->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return 0;
    int packed = ns == NS_PACKED; a0 = a0 && ns == NS_RGBA8 && VKA_NDSR_SGSR_ABI >= 3;
    VkPipeline *pp = &g_sg.p[ns][sq][a0];
    if (!*pp && !g_sg.bad[ns][sq][a0]) {   // made at first use, by store, input encoding (specialization constant 0) and alpha (constant 2)
#ifdef __ANDROID__
        static const uint32_t *const code[NS_COUNT] = {vka_ndsr_sgsr, vka_ndsr_sgsr_packed, vka_ndsr_sgsr_rgba8, vka_ndsr_sgsr_rgb10};
        static const size_t size[NS_COUNT] = {sizeof vka_ndsr_sgsr, sizeof vka_ndsr_sgsr_packed, sizeof vka_ndsr_sgsr_rgba8, sizeof vka_ndsr_sgsr_rgb10};
#elif NDSR_RECTS
        static const uint32_t *const code[NS_COUNT] = {vka_ndsr_sgsr, vka_ndsr_sgsr_packed, vka_ndsr_sgsr_rgba8};
        static const size_t size[NS_COUNT] = {sizeof vka_ndsr_sgsr, sizeof vka_ndsr_sgsr_packed, sizeof vka_ndsr_sgsr_rgba8};
#else   // (no RGBA8 module: ns_store never picks it)
        static const uint32_t *const code[NS_COUNT] = {vka_ndsr_sgsr, vka_ndsr_sgsr_packed, NULL};
        static const size_t size[NS_COUNT] = {sizeof vka_ndsr_sgsr, sizeof vka_ndsr_sgsr_packed, 0};
#endif
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size[ns], .pCode = code[ns]};
        VkShaderModule m = VK_NULL_HANDLE; VkResult r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
        uint32_t sv[2] = {(uint32_t)sq, (uint32_t)a0}; VkSpecializationMapEntry se[2] = {{0, 0, 4}, {2, 4, 4}}; VkSpecializationInfo spi = {a0 ? 2u : 1u, se, a0 ? 8u : 4u, sv};   // (constant 2 only when set: the modules before interface 3 have none)
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                          .module = m, .pName = "main", .pSpecializationInfo = &spi}, .layout = g_nf.lay};
        if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, pp);
        if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
        if (r) { *pp = VK_NULL_HANDLE; g_sg.bad[ns][sq][a0] = 1; VRED("NDSR SGSR: pipeline (%s%s, input %s): %d: FSR 1 instead", ns == NS_RGB10 ? "RGB10A2" : ns == NS_RGBA8 ? "RGBA8" : packed ? "packed" : "floats", a0 ? ", alpha 0" : "", sq ? "sqrt" : "linear", r); }
    }
    if (!*pp) return 0;
    VkImageLayout la = VK_IMAGE_LAYOUT_GENERAL, lb = VK_IMAGE_LAYOUT_GENERAL;
    VkImageView va = vka_tex_id_view_rec(tin, g_cb, 1, 0, &la);   // dim 1: 2D; sampled
    VkImageView vb = packed ? vka_tex_id_view_bits(tout, g_cb, &lb) : vka_tex_id_view_rec(tout, g_cb, 1, 1, &lb);   // (a storage view: the image gains storage use if it had none)
    if (!va || !vb) { VRED_ONCE("NDSR SGSR: no %s view (texture IDs %d -> %d)", va ? "output" : "input", tin, tout); return 0; }
    float vp[4] = {1.0f / a->w, 1.0f / a->h, (float)a->w, (float)a->h};   // SGSR's ViewportInfo (the texture: its texel steps)
    uint32_t pc[NF_PC] = {0}; for (int i = 0; i < 4; i++) pc[i] = nf_bits(vp[i]);
    pc[4] = (uint32_t)rc[6]; pc[5] = (uint32_t)rc[7]; pc[6] = (uint32_t)rc[4]; pc[7] = (uint32_t)rc[5]; for (int i = 0; i < 4; i++) pc[8 + i] = nf_bits((float)rc[i]);
    vka_barrier(g_cb);
    nf_pass(*pp, va, la, vb, lb, pc, (uint32_t)rc[6], (uint32_t)rc[7]);
    vka_barrier(g_cb);
    static uint32_t lw, lh, lo, lk; if (a->w != lw || a->h != lh || b->w != lo || (uint32_t)(a0 << 3 | sq << 2 | ns) != lk) {   // logged again at every size or mode change
        lw = a->w; lh = a->h; lo = b->w; lk = (uint32_t)(a0 << 3 | sq << 2 | ns);
        VLOG("NDSR upscaler replaced by SGSR 1: %dx%d at %d,%d of %ux%u -> %dx%d at %d,%d of %ux%u, input %s, output %s (DM_VK_NDSR: 0 the game's network, 1 the stretch, 2 FSR 1, 3 nearest, 4 SGSR 1)",
             rc[2], rc[3], rc[0], rc[1], a->w, a->h, rc[6], rc[7], rc[4], rc[5], b->w, b->h, sq ? "sqrt(colour), squared at the end" : "linear",
             ns == NS_RGB10 ? "RGB10A2" : ns == NS_RGBA8 ? (a0 ? "RGBA8, alpha 0 (fg_ui_alpha: the HUD's coverage for frame generation's UI layer)" : "RGBA8") : packed ? "packed words (R32_UINT view)" : "floats"); }
    return 1;
}
// ---------- Dispatch order ----------
// NVN orders a dispatch against the work after it only through the game's barriers (nvnCommandBufferBarrier: ORDER_PRIMITIVES, the invalidations), which the replay
// records as full barriers (vka_exec.c OP_BARRIER), or narrower between dispatches (vka_gbar.c). The replay used to record a full barrier after every dispatch as well: consecutive dispatches never overlapped, and
// each paid a barrier of its own on top of the game's. PokÃ©mon Pokopia's dispatches grow over a session (11 a frame at the start, about 1,000 after an hour, with 1.8 full
// barriers each), and on an Adreno 750 with Turnip its GPU time a frame went from 5 ms to 22 ms with the draws the same (docs/reference/rendering.md "A full barrier after
// every dispatch"). So the barrier after a dispatch is left pending and recorded only before other GPU work in the same command buffer (draws, clears, copies, inline
// updates, counters, the submission's end: vka_disp_settle), which the host's own steps may have needed it for; a full barrier recorded meanwhile, the game's included,
// settles it. Kept at once: a dispatch whose shared memory is in the spill buffer (the next one reuses its slices), DM_VK_NANSCAN, DM_VK_DISPATCH_ORDER=1 (live: the barrier after every dispatch, as before)
_Atomic(VkCommandBuffer) vka_disp_pend;
static uint64_t g_disp_settled, g_disp_saved;   // pending barriers recorded later / never needed (the next dispatch, or another barrier, came first): the census line
uint64_t vka_disp_cleared;   // pending barriers a full barrier settled (vka_barrier_at), vka_disp_settle's own included
void vka_disp_settle(VkCommandBuffer cb) {
    if (!cb || atomic_load_explicit(&vka_disp_pend, memory_order_relaxed) != cb) return;
    g_disp_settled++;
    if (VKA_ENV("DM_VK_DISP_BAR", vka_xfer_bar_def())) {
        VkCommandBuffer p = cb;
        if (atomic_compare_exchange_strong(&vka_disp_pend, &p, VK_NULL_HANDLE)) vka_disp_cleared++;
        vka_stage_barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                          VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    } else vka_barrier_stages(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                              VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);   // (clears vka_disp_pend)
}
// The census: dispatches by shader key and the game's call site (p_dispatch.caller, a module offset), so a log says whose work a frame's dispatches are
int vka_mod_off(uint64_t addr, const char **name, uint64_t *off);   // vka_mem.c
enum { DC_N = 256 };
static struct { uint64_t key, caller, n, groups; } g_dc[DC_N]; static uint64_t g_dc_drop, g_dc_frame;
static void disp_count(uint64_t key, uint64_t caller, uint64_t groups) {
    uint64_t h = (key ^ caller * 0x9e3779b97f4a7c15ull) * 0xff51afd7ed558ccdull;
    for (int k = 0; k < DC_N; k++) {
        int i = (int)((h >> 56) + (uint64_t)k) % DC_N;
        if (!g_dc[i].n) { g_dc[i].key = key; g_dc[i].caller = caller; }
        else if (g_dc[i].key != key || g_dc[i].caller != caller) continue;
        g_dc[i].n++; g_dc[i].groups += groups; return;
    }
    g_dc_drop++;
}
void vka_disp_census(uint64_t frame) {
    uint64_t nf = frame > g_dc_frame ? frame - g_dc_frame : 0, all = g_dc_drop; int idx[6], n = 0;
    for (int i = 0; i < DC_N; i++) {
        if (!g_dc[i].n) continue;
        all += g_dc[i].n;
        int j;
        if (n < 6) idx[j = n++] = i; else if (g_dc[i].n > g_dc[idx[5]].n) idx[j = 5] = i; else continue;
        while (j > 0 && g_dc[idx[j - 1]].n < g_dc[idx[j]].n) { int t = idx[j - 1]; idx[j - 1] = idx[j]; idx[j] = t; j--; }
    }
    if (nf && all) {
        char b[900]; size_t o = (size_t)snprintf(b, sizeof b, "dispatches up to frame %llu: %.1f a frame; barriers after them recorded %.1f a frame, not needed %.1f (DM_VK_DISPATCH_ORDER); most:",
                                                 (unsigned long long)frame, all / (double)nf, g_disp_settled / (double)nf,
                                                 (g_disp_saved + (vka_disp_cleared > g_disp_settled ? vka_disp_cleared - g_disp_settled : 0)) / (double)nf);
        for (int k = 0; k < n && o < sizeof b; k++) {
            uint64_t c = g_dc[idx[k]].caller, off = c; const char *mn = "?"; vka_mod_off(c, &mn, &off);
            o += (size_t)snprintf(b + o, sizeof b - o, "%s %016llx from %s+%#llx %.1f a frame (%.0f groups each)", k ? "," : "", (unsigned long long)g_dc[idx[k]].key,
                                  mn, (unsigned long long)off, g_dc[idx[k]].n / (double)nf, g_dc[idx[k]].groups / (double)g_dc[idx[k]].n);
        }
        VLOG("%s", b);
    }
    memset(g_dc, 0, sizeof g_dc); g_dc_drop = 0; g_dc_frame = frame; g_disp_settled = g_disp_saved = vka_disp_cleared = 0;
}
// ---------- Dispatch objects (DM_VK_DISP_OBJ, diagnostic) ----------
// PokÃ©mon Pokopia's compute dispatches grow over a session (dm/games/0400A3A01EE4C000/README.md "Android"): one small chain a frame for every object of its effect system,
// and the number of objects grows. Whether the game keeps objects it should have retired (waiting for something the host answers) or simply has more of them shows in their
// lives: DM_VK_DISP_OBJ=<hex key>[,…] (or 1: every compute shader; restart) takes each dispatch of those shaders as one object's, known by the guest addresses of the
// storage buffers it binds (and, as a second reading, of storage and uniform buffers: a uniform buffer from a ring changes every frame, one of the object's own does not),
// and every DM_VK_DISP_OBJ_EVERY frames (default 600, live) logs per shader (`dispatch objects`) how many objects ran, how many appeared and how many stopped running since
// the last line, their ages, and what the first 8 words of the object's first storage buffer held when its last dispatch was recorded (the CPU's view, which is what the
// GPU left there by then): how many changed since the last line and how many are all zeros, and the oldest object's words. A second line (`dispatch objects: SyncWait`)
// counts the game's nvnSyncWait answers and nvnQueueFinish calls in the same frames (hle_nvn.c nvn_sync_wait_n)
enum { DO_N = 1 << 16, DO_K = 256 };
typedef struct { uint64_t key, id, a0, first, last, nd, nd0; uint32_t w[8], wc[8]; uint8_t used, kind, seen; } dobj;
static dobj *g_do; static uint64_t g_do_keys[64], g_do_frame, g_do_full; static int g_do_nk = -1, g_do_all;
__attribute__((weak)) _Atomic uint64_t nvn_sync_wait_n[5];
uint64_t vka_frame(void);
static int dobj_on(uint64_t key) {
    if (g_do_nk < 0) {
        g_do_nk = 0; const char *q = getenv("DM_VK_DISP_OBJ");
        if (q && !strcmp(q, "1")) g_do_all = 1;
        else for (; q && *q && g_do_nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; g_do_keys[g_do_nk++] = k; q = *e == ',' ? e + 1 : e; }
        if ((g_do_all || g_do_nk) && !(g_do = calloc(DO_N, sizeof *g_do))) { g_do_all = 0; g_do_nk = 0; }
        if (g_do) VLOG("dispatch objects (DM_VK_DISP_OBJ): %s, a line every DM_VK_DISP_OBJ_EVERY frames", g_do_all ? "every compute shader" : "the shaders listed");
    }
    if (!g_do) return 0;
    if (g_do_all) return 1;
    for (int i = 0; i < g_do_nk; i++) if (g_do_keys[i] == key) return 1;
    return 0;
}
static uint64_t do_mix(uint64_t h, uint64_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); return h * 0xff51afd7ed558ccdull; }
static dobj *dobj_slot(dobj *t, uint64_t key, uint64_t id, int kind) {
    uint64_t h = do_mix(do_mix(key, id), (uint64_t)kind);
    for (int k = 0; k < 256; k++) { dobj *o = &t[(h + (uint64_t)k) & (DO_N - 1)]; if (!o->used || (o->key == key && o->id == id && o->kind == kind)) return o; }
    return NULL;
}
static void dobj_note(uint64_t key, const vka_res *r, int n) {
    if (!dobj_on(key)) return;
    uint64_t hs = 1, hu = 1, a0 = 0, f = vka_frame(); int b0 = 1 << 30;
    for (int i = 0; i < n; i++) {
        if (r[i].what != VKA_R_BUF) continue;
        if (r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) { hs = do_mix(do_mix(hs, r[i].addr), r[i].size); if (r[i].binding < b0) { b0 = r[i].binding; a0 = r[i].addr; } }
        else hu = do_mix(hu, r[i].addr);
    }
    for (int kind = 0; kind < 2; kind++) {
        uint64_t id = kind ? do_mix(hs, hu) : hs;
        dobj *o = dobj_slot(g_do, key, id, kind);
        if (!o) { g_do_full++; continue; }
        if (!o->used) { memset(o, 0, sizeof *o); o->used = 1; o->key = key; o->id = id; o->kind = (uint8_t)kind; o->a0 = a0; o->first = f; }
        o->last = f; o->nd++;
        if (!kind && a0 && !cpu_read(a0, o->w, sizeof o->w)) memset(o->w, 0, sizeof o->w);
    }
}
void vka_dobj_census(uint64_t frame) {
    if (!g_do || frame < g_do_frame + (uint64_t)VKA_ENV("DM_VK_DISP_OBJ_EVERY", 600)) return;
    uint64_t ws = g_do_frame, nf = frame - ws;
    static struct { uint64_t key, nd, live[2], born[2], gone[2], age[3], chg, zero; const dobj *old; } k[DO_K]; int nk = 0;
    memset(k, 0, sizeof k);
    for (int i = 0; i < DO_N; i++) {
        dobj *o = &g_do[i]; if (!o->used) continue;
        int j = 0; while (j < nk && k[j].key != o->key) j++;
        if (j == nk) { if (nk == DO_K) continue; k[nk++].key = o->key; }
        int kd = o->kind;
        if (o->last <= ws) { k[j].gone[kd]++; continue; }   // ran in the window before, not in this one
        k[j].live[kd]++; k[j].born[kd] += o->first > ws;
        if (kd) continue;
        k[j].nd += o->nd - o->nd0;
        uint64_t age = frame - o->first; k[j].age[age < 3600 ? 0 : age < 36000 ? 1 : 2]++;
        if (o->seen && memcmp(o->w, o->wc, sizeof o->w)) k[j].chg++;
        int z = 1; for (int w = 0; w < 8; w++) z &= o->w[w] == 0; k[j].zero += z;
        if (!k[j].old || o->first < k[j].old->first) k[j].old = o;
    }
    for (int a = 0; a < 6 && a < nk; a++) {   // the 6 shaders with the most dispatches in the window
        int m = a; for (int b = a + 1; b < nk; b++) if (k[b].nd > k[m].nd) m = b;
        if (m != a) { __typeof__(k[0]) t = k[a]; k[a] = k[m]; k[m] = t; }
        if (!k[a].nd) break;
        const dobj *o = k[a].old;
        VLOG("dispatch objects of %016llx, frames %llu-%llu: %.1f dispatches a frame; by storage buffers %llu objects ran (%llu new, %llu stopped since the last line; %llu under 3,600 frames old, "
             "%llu up to 36,000, %llu older; first words changed since the last line in %llu, all zero in %llu); by storage and uniform buffers %llu ran (%llu new, %llu stopped); "
             "oldest: storage %#llx from frame %llu, %llu dispatches, words %08x %08x %08x %08x %08x %08x %08x %08x",
             (unsigned long long)k[a].key, (unsigned long long)ws, (unsigned long long)frame, k[a].nd / (double)nf, (unsigned long long)k[a].live[0], (unsigned long long)k[a].born[0],
             (unsigned long long)k[a].gone[0], (unsigned long long)k[a].age[0], (unsigned long long)k[a].age[1], (unsigned long long)k[a].age[2], (unsigned long long)k[a].chg,
             (unsigned long long)k[a].zero, (unsigned long long)k[a].live[1], (unsigned long long)k[a].born[1], (unsigned long long)k[a].gone[1],
             (unsigned long long)(o ? o->a0 : 0), (unsigned long long)(o ? o->first : 0), (unsigned long long)(o ? o->nd : 0),
             o ? o->w[0] : 0, o ? o->w[1] : 0, o ? o->w[2] : 0, o ? o->w[3] : 0, o ? o->w[4] : 0, o ? o->w[5] : 0, o ? o->w[6] : 0, o ? o->w[7] : 0);
    }
    static uint64_t s0[5]; uint64_t s[5]; for (int i = 0; i < 5; i++) s[i] = atomic_load_explicit(&nvn_sync_wait_n[i], memory_order_relaxed);
    VLOG("dispatch objects: SyncWait in frames %llu-%llu: %llu already signaled, %llu satisfied after a wait, %llu timed out on a fenced sync, %llu on a sync never fenced; "
         "QueueFinish %llu; %llu objects not kept (table full)", (unsigned long long)ws, (unsigned long long)frame, (unsigned long long)(s[0] - s0[0]), (unsigned long long)(s[1] - s0[1]),
         (unsigned long long)(s[2] - s0[2]), (unsigned long long)(s[3] - s0[3]), (unsigned long long)(s[4] - s0[4]), (unsigned long long)g_do_full);
    memcpy(s0, s, sizeof s0); g_do_full = 0;
    // Objects that did not run in this window are dropped; the rest move into a fresh table (open addressing keeps no holes), their words kept as this line's
    dobj *t = calloc(DO_N, sizeof *t);
    if (!t) { memset(g_do, 0, (size_t)DO_N * sizeof *g_do); g_do_frame = frame; return; }
    for (int i = 0; i < DO_N; i++) {
        dobj *o = &g_do[i]; if (!o->used || o->last <= ws) continue;
        dobj *p = dobj_slot(t, o->key, o->id, o->kind); if (!p) continue;
        *p = *o; p->seen = 1; p->nd0 = o->nd; memcpy(p->wc, o->w, sizeof p->wc);
    }
    free(g_do); g_do = t; g_do_frame = frame;
}
// DM_VK_IND_PEEK=<hex key>,... (live, diagnostic): the group counts an indirect dispatch of those compute programs read, logged once its submission is done (at most 64 lines):
// whether a dispatch the GPU times at milliseconds had any work
typedef struct { uint64_t key; const uint32_t *p; } ind_peek_t;
static void ind_peek_log(void *a) { ind_peek_t *q = a; VLOG("indirect dispatch of %016llx read groups %u x %u x %u", (unsigned long long)q->key, q->p[0], q->p[1], q->p[2]); free(q); }
static void ind_peek_disp(uint64_t key, VkBuffer ib, VkDeviceSize io) {
    const char *k = VKA_ENV_STR("DM_VK_IND_PEEK"); char kx[17]; static _Atomic int n; vka_span sp;
    if (!k || !*k) return; snprintf(kx, sizeof kx, "%016llx", (unsigned long long)key); if (!strstr(k, kx) || atomic_load(&n) >= 64 || !vka_scratch(12, 4, &sp)) return;
    atomic_fetch_add(&n, 1);
    VkBufferCopy c = {io, sp.off, 12}; vk.vkCmdCopyBuffer(g_cb, ib, sp.buf, 1, &c);   // (the submission's end makes it visible to the host)
    ind_peek_t *q = malloc(sizeof *q); if (!q) return; q->key = key; q->p = (const uint32_t *)sp.ptr; vka_after(vka_fence_last() + 1, ind_peek_log, q);
}
// Compute programs vka_dispatch drops without recording anything (also asked with a pass open: DM_VK_PM_DISPATCH bit 1)
static int cs_skip_key(uint64_t key) {
    const char *cs_skip = VKA_ENV_STR("DM_VK_CS_SKIP"); char kx[17];
    if (!cs_skip && DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY)   // DM_VK_CS_SKIP= (empty) runs them
        cs_skip = "ba079f68ae288dba,a8b4fb48fee0ccf8,e2eebd7ba18fe35f,e6be82d835fbe4d3,9442573ee4ace011,0a56002cdc7e1fce,d15370a382630d4e,7f7ff0f36b54d90f,5a7d69b067a7f011,"
                  // and six whose output nothing showed in Link's house: GPU p50 38 -> 35 ms (720p-min), 33 -> 30.7 ms (360p), live A/B 2026-11-19. The volume fog's
                  // STEP 0 9e6b00b050e30801 and STEP 1 739ed28066f58ca3 run again since 2026-12-14: without them STEP 2 had no light to scatter, the field's haze was
                  // gone (only the darkening stayed); user test: haze back with them (house had no fog, so the old A/B could not show it)
                  "1c2548f4c2ad048a,04942f42cae10d0f,e7798c202c2c1c44,eacb0fb5db476ba8,84adcffc236e35a4,c109d8aafce9a7f3";
    if (!cs_skip || !*cs_skip) return 0;
    snprintf(kx, sizeof kx, "%016llx", (unsigned long long)key);
    return strstr(cs_skip, kx) != NULL;
}
// DM_VK_FOLIAGE_SKIP (live): Ocarina of Time's FoliageShader.sharcb compute programs fill the buffers its foliage mesh draws read; with no mesh path (no mesh shaders, no
// compute emulation) those draws are skipped, so their compute is dropped too. Default on for Ocarina on PowerVR without a mesh path: Kokiri Forest from the deck GPU p50
// 84 -> 52 ms, 11 -> 14-15 fps, no difference seen (2026-11-12, live A/B); 0 runs them
// The lawn (DM_VK_TURF_VS / DM_VK_RASEN_VS) needs foliage_draw_list_unified: its list is f85fe649's input (c0[52], count at +12, up to 4096 tiles), and with both variants dropped
// (9bdbca01 by the mobile DM_VK_DISPATCH_SKIP_KEY, 5a2e3705 here) f85fe649 returns at once and the lawn showed only now and then (sammel6, 2026-12-09)
static int lawn_feed(uint64_t key) { return (key == 0x9bdbca01d3ee6022ull || key == 0x5a2e37058f21c8a5ull) && vka_mesh_vs_on() && VKA_ENV("DM_VK_RASEN_FEED", 1); }
// Undergrowth (DM_VK_UG_VS): needs undergrowth STEP 1 (cee08c63 / e6ae3f36) and STEP 0 (9264bdb2 / 34c9cf70) computes when active
static int ug_feed(uint64_t key) {
    return vka_ug_on() && (key == 0xcee08c634ef1f343ull || key == 0xe6ae3f369b866499ull ||
                           key == 0x9264bdb276621de2ull || key == 0x34c9cf70491a9bc5ull);
}
static int foliage_key(uint64_t key) {
    if (lawn_feed(key) || ug_feed(key)) return 0;
    if (DM_GAME_PROGRAM_ID != UINT64_C(0x0400486024DEC000) || !VKA_ENV("DM_VK_FOLIAGE_SKIP", !V.mesh && !V.memu && V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY)) return 0;
    static const uint64_t fol[] = {0x58f47abfa0a84773ull, 0xe855420a39e60874ull, 0x92247831f700213full, 0xcee08c634ef1f343ull, 0x5a2e37058f21c8a5ull, 0x510c344f1b4e4e55ull};
    for (size_t i = 0; i < sizeof fol / sizeof fol[0]; i++) if (key == fol[i]) return 1;
    return 0;
}
// DM_VK_DISPATCH_SKIP_KEY=<hex key>[,...]: the dispatches of those compute shaders are recorded without their vkCmdDispatch (by shader instead of by index).
// DM_VK_DISPATCH_EVERY_KEY=<hex key>:<n>[,...] (live): those compute shaders run only in every n-th frame (default 2), their outputs (volumes, buffers) stay as last written.
// A mobile-port lever, not a diagnostic: Ocarina of Time's agl froxel volumetrics (9ed48d10, 5b2bb092) and environment light (1bba09ec, dc9bb120) cost ~1 ms each a frame
// on the PowerVR (skipped entirely: 23.4 -> 23.9 / 24.0 fps, 2026-11-23); one n for a group keeps its passes in the same frame (frame % n)
static int key_skip_now(uint64_t key, uint64_t fr) {
    int skip = 0;
    if (lawn_feed(key) || ug_feed(key)) return 0;
    const char *sks = VKA_ENV_STR("DM_VK_DISPATCH_SKIP_KEY");
    for (const char *p = sks; !skip && p && *p;) { char *e; unsigned long long k = strtoull(p, &e, 16); if (e == p) break; skip = k == key; p = *e == ',' ? e + 1 : e; }
    const char *eks = VKA_ENV_STR("DM_VK_DISPATCH_EVERY_KEY");
    for (const char *p = eks; !skip && p && *p;) { char *e; unsigned long long k = strtoull(p, &e, 16); if (e == p) break; unsigned long n = *e == ':' ? strtoul(e + 1, &e, 10) : 2;
        if (k == key && n > 1) skip = fr % n != 0; p = *e == ',' ? e + 1 : e; }
    return skip;
}
// ---------- Dispatches with a pass open (DM_VK_PM_DISPATCH, live, default 0) ----------
// A dispatch between draws of one pass ended it, and the next draw reopened the same targets with LOAD (Ocarina's 797x448 scene: 3 a frame, "op:27" in the reopen line).
// Bit 1: a dispatch vka_dispatch drops (the keys above) leaves the pass open. Bit 2: a dispatch that touches no attachment of the pass, no raw global memory, no texture pool,
// nothing to upload first, is kept (its state copied) and recorded right after the pass ends (pmd_flush), in order; the pass ends first at a draw that writes memory or reads
// what a kept dispatch writes (pmd_hazard), and at any op but draws, state, clears and SetRenderTargets (vka_pm_op). Bit 4: kept across game barriers too (else they end it)
static int pmd_hits(uint64_t a, uint64_t n, const vka_img *im) {   // an image, or a buffer range, a kept dispatch writes
    for (int i = 0; i < g_pmd.nw; i++) {
        if (im && g_pmd.w[i].im == im) return 1;
        if (!im && g_pmd.w[i].n && a < g_pmd.w[i].a + g_pmd.w[i].n && g_pmd.w[i].a < a + n) return 1;
    }
    return 0;
}
static int pmd_hazard(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], int mesh, const p_draw *dw, const p_draw_idx *di) {
    if (draw_writes(sh, d)) return 1;   // (a kept dispatch may read what it overwrites)
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st]) continue;
        if (g_wk.n[st] < 0 || g_wk.pool[st]) return 1;
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) {
            if (r[i].what == VKA_R_GMEM_MAP) return 1;
            if (r[i].what == VKA_R_BUF && pmd_hits(r[i].addr, r[i].size ? r[i].size : V.sb_range, NULL)) return 1;
            if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_TBUF || r[i].what == VKA_R_IMG) && r[i].tid) { vka_img *im = vka_tex_id_img(r[i].tid, g_cb); if (im && pmd_hits(0, 0, im)) return 1; }
        }
    }
    if (!mesh) {
        for (int st = 0; st < 16; st++) if (d->vbuf[st].address && pmd_hits(d->vbuf[st].address, d->vbuf[st].size ? d->vbuf[st].size : 65536, NULL)) return 1;
        if (di && di->ibuf && pmd_hits(di->ibuf, 1u << 20, NULL)) return 1;
    }
    uint64_t ind = dw ? dw->ind : di ? di->ind : 0;
    return ind && pmd_hits(ind, 20, NULL);
}
static void pmd_flush(void) {   // (vka_rp_end_at, the pass just ended) the kept dispatches, in order
    if (!g_pmd.n || g_pmd.busy) return;
    int n = g_pmd.n, wn[VKA_NSTAGE], wp[VKA_NSTAGE]; g_pmd.n = 0; g_pmd.nw = 0; g_pmd.busy = 1;
    memcpy(wn, g_wk.n, sizeof wn); memcpy(wp, g_wk.pool, sizeof wp);
    for (int i = 0; i < n; i++) vka_dispatch(&g_pmd.q[i].d, &g_pmd.q[i].dp);
    memcpy(g_wk.n, wn, sizeof wn); memcpy(g_wk.pool, wp, sizeof wp);   // a draw that ended the pass keeps its walk (a dispatch walks stage 5 and zeroes the others' counts)
    g_pmd.busy = 0;
}
// OP_DISPATCH with a pass open (vka_exec.c): 1 = taken here (dropped or kept), the pass stays open; 0 = the pass ends and the dispatch is recorded as before
int vka_pm_dispatch(vka_dstate *d, const p_dispatch *dp) {
    int m = VKA_ENV("DM_VK_PM_DISPATCH", 0);
    if (!m || !R.on || !g_cb || !draws_on() || !statics() || !d->inited || g_pmd.busy) return 0;
    vka_shader *sh[VKA_NSTAGE] = {0}; unsigned bad = 0;
    if (!resolve(d->cprog, 5, &sh[5], &bad) || bad || !sh[5]) return 0;
    uint64_t k = sh[5]->key, vka_frame(void);
    if ((m & 1) && k != 0xba079f68ae288dbaull && (cs_skip_key(k) || foliage_key(k) || key_skip_now(k, vka_frame()))) { g_skipped++; g_pmc.dropped++; return 1; }
    if (!(m & 2) || R.swrite || dp->ind || spill_bytes(sh[5]) || g_pmd.n == PMD_N || ndsr_key(k)) return 0;
    d->b.dispatch[0] = (uint32_t)dp->x; d->b.dispatch[1] = (uint32_t)dp->y; d->b.dispatch[2] = (uint32_t)dp->z; d->b.nvn2 = (uint32_t)vka_nvn2();   // (as vka_dispatch sets them before its walk)
    { int wn[VKA_NSTAGE], wp[VKA_NSTAGE]; memcpy(wn, g_wk.n, sizeof wn); memcpy(wp, g_wk.pool, sizeof wp);
      walk_all(d, sh);   // (stage 5 only: the last draw's walk kept for whatever reuses it)
      for (int st = 0; st < VKA_NSTAGE; st++) if (st != 5) { g_wk.n[st] = wn[st]; g_wk.pool[st] = wp[st]; } }
    if (g_wk.n[5] < 0 || g_wk.pool[5]) return 0;
    int nw = g_pmd.nw;
    for (int i = 0; i < g_wk.n[5]; i++) {
        const vka_res *r = &g_wk.r[5][i];
        if (r->what == VKA_R_GMEM_MAP || r->what == VKA_R_GMEM_LOG || r->what == VKA_R_SHARED_SPILL) return 0;
        if ((r->what == VKA_R_TEX || r->what == VKA_R_TBUF || r->what == VKA_R_IMG) && r->tid) {
            if (vka_tex_id_in_pass_rec(r->tid, r->dim) || vka_tex_id_pending_rec(r->tid, r->dim) || vka_tbuf_pending(r->tid, r->dim) || (r->what == VKA_R_IMG && vka_tex_id_storage_pending(r->tid))) return 0;
            if (r->what == VKA_R_IMG) { vka_img *im = vka_tex_id_img(r->tid, g_cb); if (!im || nw == PMD_W) return 0; g_pmd.w[nw].a = 0; g_pmd.w[nw].n = 0; g_pmd.w[nw++].im = im; }
        }
        if (r->what == VKA_R_BUF && (r->flags & DMSH_VK_BF_RW)) { if (nw == PMD_W) return 0; g_pmd.w[nw].a = r->addr; g_pmd.w[nw].n = r->size ? r->size : V.sb_range; g_pmd.w[nw++].im = NULL; }
    }
    g_pmd.nw = nw; g_pmd.q[g_pmd.n].d = *d; g_pmd.q[g_pmd.n].dp = *dp; g_pmd.n++; g_pmc.moved++;
    return 1;
}
// Every op while dispatches are kept (vka_exec.c exec): one the draws' checks do not cover ends the pass first (its end records them)
void vka_pm_op(uint32_t op) {
    if (!g_pmd.n) return;
    switch (op) {
    case OP_DRAW: case OP_DRAW_IDX: case OP_DISPATCH: case OP_SET_RT: case OP_CLEAR_COLOR: case OP_CLEAR_DS: case OP_SCISSOR: case OP_VIEWPORTS: case OP_DEPTH_RANGE:
    case OP_BIND_PROGRAM: case OP_BIND_STATE: case OP_BIND_VATTR: case OP_BIND_VSTREAM: case OP_BIND_VBUF: case OP_BIND_UBO: case OP_BIND_SSBO: case OP_BIND_TEX: case OP_BIND_SAMP:
    case OP_STENCIL: case OP_POLY_OFFSET: case OP_END: case OP_JUMP: case OP_CALL: case OP_DISCARD: return;
    case OP_BARRIER: if (VKA_ENV("DM_VK_PM_DISPATCH", 0) & 4) return; break;
    default: break;
    }
    vka_rp_end();
}
// 1 when the loader wrote a window_table row's DLSS lever (loader.c dm_window_lever): the game's DLSS output is then not the size its NDSR network was made for, so
// DM_VK_NDSR=0 takes SGSR 1 instead and a network that cannot be replaced says so (once each); none where the loader is not linked
__attribute__((weak)) int dm_window_lever(void) { return 0; }
// The docked spatial-ratio index the loader wrote (loader.c dm_docked_sr_idx, DM_DOCKED_SR_IDX), -1 none: the game then runs the NDSR network of that index, which the
// replacement must take (else one line), and a run with no NDSR network dispatched at all says so once (a missing network leaves the scene black)
__attribute__((weak)) int dm_docked_sr_idx(void) { return -1; }
static _Atomic int g_ndsr_net;   // an NDSR network reached the replacement block in this run
static void dsr_watch(void) {
    static _Atomic int said; static uint64_t first;
    if (atomic_load_explicit(&said, memory_order_relaxed) || atomic_load_explicit(&g_ndsr_net, memory_order_relaxed) || dm_docked_sr_idx() < 0) return;
    uint64_t vka_frame(void); uint64_t f = vka_frame();
    if (!first) { first = f ? f : 1; return; }
    if (f >= first + 1800 && !atomic_exchange(&said, 1))
        VRED("NDSR: docked SR idx %d is written and no NDSR network was dispatched in %llu frames: its network may be missing from the shader library (a black scene; "
             "\"compute shader ... missing\" lines), or the game takes another path", dm_docked_sr_idx(), (unsigned long long)(f - first));
}
typedef struct {
    VkBuffer buf;
    VkDeviceSize off;
    uint32_t value;
} first_store_write;

static unsigned first_store_prepare(const vka_dstate *d, const p_dispatch *dp, const vka_shader *cs,
                                    first_store_write writes[DMSH_VK_FIRST_STORE_MAX], c0_at *c0) {
    unsigned count = cs->e->first_store_count;
    if (!count || dp->ind || dp->x <= 0 || dp->y <= 0 || dp->z <= 0) return 0;
    // The one-dimensional guard proves CTA.x and lane.x only.
    const uint16_t *local = cs->e->local;
    if (local[1] == 1 && local[2] == 1 && (dp->y != 1 || dp->z != 1)) return 0;
    if ((uint64_t)dp->x * local[0] > UINT32_MAX || (uint64_t)dp->y * local[1] > UINT32_MAX ||
        (uint64_t)dp->z * local[2] > UINT32_MAX) return 0;

    const uint8_t *records = vka_shlib_first_stores(cs->lib, cs->e);
    for (unsigned i = 0; i < count; i++) {
        dmsh_vk_first_store store;
        memcpy(&store, records + i * DMSH_VK_FIRST_STORE_SIZE, sizeof store);
        vka_range range = d->b.ssbo[5][store.reg];
        VkDeviceSize offset = (VkDeviceSize)store.word * 4;
        uint64_t align = cs->lib->h->ssbo_align;
        uint64_t bias = align ? range.addr & (align - 1) : 0;
        VkDescriptorBufferInfo dest; int in_place;
        if (!range.addr || (range.addr & 3) || offset + 4 > range.size || range.size > UINT64_MAX - bias ||
            !ssbo_desc(range.addr - bias, range.size + bias, &dest, &in_place) ||
            bias + offset + 4 > dest.range || (dest.offset & 3))
            return 0;
        writes[i] = (first_store_write){dest.buffer, dest.offset + bias + offset, store.value};
    }

    vka_span support;
    if (!vka_scratch(VKA_SUPPORT_SIZE, V.ub_align, &support)) return 0;
    float already_written = 1.0f;
    memcpy(support.ptr, g_support.ptr, VKA_SUPPORT_SIZE);
    memcpy(support.ptr, &already_written, sizeof already_written);
    c0->first_store_support = support;
    return count;
}

static void first_store_record(const first_store_write *writes, unsigned count) {
    if (!count) return;
    vka_barrier_stages(g_cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    for (unsigned i = 0; i < count; i++) {
        if (i) vka_barrier_stages(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        vk.vkCmdUpdateBuffer(g_cb, writes[i].buf, writes[i].off, sizeof writes[i].value, &writes[i].value);
    }
    vka_barrier_stages(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
}

void vka_dispatch(vka_dstate *d, const p_dispatch *dp) {
    if (!g_cb || !draws_on() || !statics()) { g_skipped++; return; }
    if (!d->inited) vka_dstate_reset(d);
    if (vka_fern_on()) vka_fern_disp();   // DM_VK_FERN_CACHE: the far layer before the volume fog (vka_fern.h)
    vka_rp_end();
    dsr_watch();   // (DM_DOCKED_SR_IDX only: a few loads and a return otherwise)
    vka_shader *sh[VKA_NSTAGE] = {0}; unsigned bad = 0;
    if (!resolve(d->cprog, 5, &sh[5], &bad)) SKIP("dispatch skipped: no shader library");
    if (bad) { g_skipped++; SKIP_COUNT(bad); return; }   // (a missing compute shader: logged once per key by vka_shader.c miss_compute; resolved again when the layer grows)
    if (!sh[5]) SKIP("dispatch with no compute shader bound: skipped");
    int turf_cs = vka_turf_cs(sh[5]->key);   // DM_VK_TURF_VS: a turf compute seen (recorded: below)
    if (turf_cs == 1) tdg_cs(d, dp); else if (turf_cs == 0) tdg_cs0(d, sh[5]);   // DM_VK_TURF_DIAG: 60dd0e6e's storage buffers and groups, f85fe649's tile list
    if (dp->ind && sh[5]->empty_compute) {
        static _Atomic int logged;
        if (!atomic_exchange(&logged, 1)) VLOG("indirect dispatch of empty compute shader %016llx elided", (unsigned long long)sh[5]->key);
        vka_barrier(g_cb);
        g_dispatches++;
        return;
    }
    // DM_VK_SKIP_NDVE: off by default on the PowerVR, where the movie network runs through DM_VK_CS_SKIP and movie_blit (49dff010 and 4f41ccf2 are in the NDVE list)
    if (VKA_ENV("DM_VK_SKIP_NDVE", V.driver_id != VK_DRIVER_ID_IMAGINATION_PROPRIETARY) && vka_is_ndve_key(sh[5]->key)) {
        if (vka_nan_on()) vka_tex_watch_dispatch(sh[5]->key);
        vka_barrier(g_cb);
        g_dispatches++;
        return;
    }
    vka_layout lay; if (!vka_layout_of(sh, 1, &lay)) SKIP("dispatch skipped: no pipeline layout");
    // DM_VK_CS_SKIP=<key>,<key>...: compute programs whose dispatches are skipped and whose pipelines are never made. Ocarina of Time's movie network (nine programs,
    // ~1.2 s of GPU a frame on the PowerVR DXT-48-1536, one of them 137 s to compile) shows its movies black with them skipped and keeps the game at its frame rate
    if (ndsr_key(sh[5]->key) && VKA_ENV("DM_VK_NDSR_BYPASS", DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && V.driver_id == VK_DRIVER_ID_IMAGINATION_PROPRIETARY)) {
        walk_all(d, sh); ndsr_bypass(); g_skipped++; return; }
    if (cs_skip_key(sh[5]->key)) { if (sh[5]->key == 0xba079f68ae288dbaull) { walk_all(d, sh); movie_input(); } g_skipped++; return; }
    if (foliage_key(sh[5]->key)) { g_skipped++; return; }
    if (vka_nan_on()) vka_tex_watch_dispatch(sh[5]->key);
    d->b.dispatch[0] = (uint32_t)dp->x; d->b.dispatch[1] = (uint32_t)dp->y; d->b.dispatch[2] = (uint32_t)dp->z; d->b.nvn2 = (uint32_t)vka_nvn2();
    VkBuffer ib = VK_NULL_HANDLE; VkDeviceSize io = 0;
    if (dp->ind && (!addr_need(dp->ind, 12, &ib, &io, "indirect dispatch arguments") || (io & 3))) SKIPD(VKS_GUESTMEM, "indirect dispatch arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)dp->ind);
    uint32_t sb = spill_bytes(sh[5]); uint64_t ns = 0;   // shared memory in the spill buffer: the slices this dispatch binds (spill_buf)
    if (sb) {
        if (!spill_buf(sb)) SKIP("dispatch of %016llx skipped: no shared memory spill buffer of %u bytes", (unsigned long long)sh[5]->key, sb);
        uint64_t cap = g_spill_cap / sb, total = dp->ind ? cap : (uint64_t)(dp->x > 0 ? dp->x : 0) * (uint64_t)(dp->y > 0 ? dp->y : 0) * (uint64_t)(dp->z > 0 ? dp->z : 0);
        ns = total < cap ? total : cap; if (!ns) ns = 1;
        g_spill_range = ns * sb;
        if (dp->ind) VRED_ONCE("indirect dispatch of a program with its shared memory in the spill buffer (%016llx): its %llu slices are shared by workgroups that many apart", (unsigned long long)sh[5]->key, (unsigned long long)ns);
    }
    c0_at c0 = {0};
    walk_all(d, sh);
    VkPipeline p;
    if (g_do_nk || g_do_all) dobj_note(sh[5]->key, g_wk.r[5], g_wk.n[5]);   // DM_VK_DISP_OBJ (g_do_nk -1: not read yet)
    ind_note_dispatch(sh[5]->key, g_wk.r[5], g_wk.n[5]);   // DM_VK_IND_PEEK=4: who may write indirect arguments
    {   // DM_VK_BIND_LOG=<hex key>[,…]: the binding records of those compute shaders' dispatches (the first 12 in all) (what each binding is bound to), to follow a pass's inputs and outputs
        static _Atomic int nb; static uint32_t ep = ~0u; int hit = bind_log_hit(sh[5]->key, 0);
        trace_bindings(sh, 1, hit);
        if (hit > 0 && bind_log_take(&nb, &ep))
            for (int i = 0; i < g_wk.n[5]; i++) { const vka_res *x = &g_wk.r[5][i]; char why[320] = "";
                if ((x->what == VKA_R_TEX || x->what == VKA_R_IMG) && x->tid) vka_tex_id_desc(x->tid, why, sizeof why);
                VLOG("bindings of %016llx: binding %u elem %u what %u desc %u dim %#x flags %#x tid %d sid %d addr %#llx size %#llx %s", (unsigned long long)sh[5]->key, x->binding, x->elem, x->what, x->desc,
                     x->dim, x->flags, x->tid, x->sid, (unsigned long long)x->addr, (unsigned long long)x->size, why); }
    }
    // A game's NDSR upscaler (agl's neural super resolution: the scene's colour to the upscaler's target): its tensor (HMMA) arithmetic has no Adreno equivalent and runs
    // emulated, 5-7.6 ms of the GPU a frame on an Adreno 840 with Qualcomm's driver and 29-36 with Turnip v32 (Ocarina of Time), more the larger its output. DM_VK_NDSR
    // (live; the launcher's Upscaler setting) picks what runs instead: 0 = the game's network, 1 = a linear stretch of its input onto its output, 2 = FSR 1,
    // 3 = the nearest texel, 4 = Qualcomm's SGSR 1 (ndsr_sgsr, the default). Anything that does not fit runs the network.
    // A live mode change takes effect on the next dispatch. Build the network pipeline
    // only when the replacement declines or the player selects the original network.
    // fmt_ok is the device's answer for the formats, the same in every mode. Each change is logged once ("NDSR upscaler: DM_VK_NDSR=..."), and a network that a choice can
    // replace is reported to the launcher (nxhost_ndsr_status), which shows the panel's Upscaler rows only then
    { static int fmt_ok = -1, noted, last = -1; int mode = VKA_ENV("DM_VK_NDSR", 4), on = mode > 0;
      // Every variant of Donkey Kong Bananza's network: the exact 2x one (14a8aaf3e0a9edbd) and the others the game picks at other ratios (9e5597e2fcfc3c2f at 1.833: 27 ms of
      // the GPU at 1080p, a hitch at every step of the dynamic resolution, 2026-11-05), known by their shape: 128-wide workgroups in x, 8-12 KB of shared memory, flags 0x84
      // (seen: 14a8aaf3e0a9edbd 2x, 9e5597e2fcfc3c2f, a9fed0568668bf97, 7629d857a0a93833 at 67 %, 3b716012fcd10575 at 60 %: 9.6-10.9 KB of shared memory)
      int known = ndsr_known(sh[5]);
      // Other games' networks (Ocarina of Time's agl_ndsr_vr_light: fa3033d05c0a41d6, 7c511cc23ff85d14, 5.6 and 5.0 KB of shared memory) by their interface (ndsr_iface), when
      // their input says what it holds: B10G11R11, the colour (agl_ndsr.pck); E5B9G9R9, sqrt(colour) (agl_ndsr_vr_light: its pre-pass a335c1db6270c355 packs sqrt into
      // RGB9E5, and its network writes the colour). Another input (Splatoon Raiders' encoded colour) or output format: the network runs. DM_VK_NDSR_INPUT (live) = linear | sqrt
      // overrides what the input is taken to hold, for every network replaced
      int net = known || ndsr_iface(sh[5]);
      if (net && mode != last) {   // a change of choice: logged once, the blit's line again
        static const char *const name[] = {"the game's network", "a bilinear stretch", "FSR 1", "the nearest texel", "SGSR 1", "the game's network on the NPU"};
        VLOG("NDSR upscaler: DM_VK_NDSR=%d (%s) from network %016llx's next dispatch on%s", mode, mode >= 0 && mode <= 5 ? name[mode] : "the game's network (unknown value)",
             (unsigned long long)sh[5]->key, last < 0 ? "" : " (a live change)");
        last = mode; noted = 0;
      }
      if (net) {
        int tin = 0, tout = 0;
        for (int i = 0; i < g_wk.n[5]; i++) { const vka_res *r = &g_wk.r[5][i];
          if (r->desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && r->tid) tin = r->tid; else if (r->desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && r->tid) tout = r->tid; }
        vka_img *a = tin ? vka_tex_id_img(tin, g_cb) : NULL, *b = tout ? vka_tex_id_img(tout, g_cb) : NULL;
        // The textures' own formats, not their images': an image is shared by the textures of one memory and shape and made in the first one's format (Ocarina of Time's
        // RGB9E5 input lives in a B10G11R11 image, so judged by the image it read as the colour: washed out, over-bright)
        VkFormat fa = tin ? vka_tex_id_vkfmt(tin) : VK_FORMAT_UNDEFINED, fb = tout ? vka_tex_id_vkfmt(tout) : VK_FORMAT_UNDEFINED;
        int sq = -1; char iv[16];
        if (a) sq = fa == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || known ? 0 : fa == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 ? 1 : -1;
        // Storage format alone does not distinguish encoded and linear inputs.
        int rgb10 = 0;
#ifdef __ANDROID__
#ifdef DM_WIDTH_NDSR_INPUT
        static const uint64_t all_inputs[][DM_WIDTH_NDSR_INPUT][2] = DM_GAME_NDSR_INPUT;
        const uint64_t (*inputs)[2] = all_inputs[DM_INDEX_NDSR_INPUT];
#else
        static const uint64_t inputs[][2] = DM_GAME_NDSR_INPUT;
#endif
        for (int i = 0; i < DM_GAME_NNDSR_INPUT; i++) if (inputs[i][0] == sh[5]->key) {
            rgb10 = inputs[i][1] == 1 && fa == VK_FORMAT_A2B10G10R10_UNORM_PACK32 && fb == fa && ns_store(fb) == NS_RGB10;
            int linear = inputs[i][1] == 2 && (fa == VK_FORMAT_R16G16B16A16_SFLOAT || fa == VK_FORMAT_R8G8B8A8_UNORM)
                         && fb == VK_FORMAT_R8G8B8A8_UNORM;
            sq = rgb10 ? 1 : linear ? 0 : -1;
            break;
        }
#endif
        if (vka_env_str("DM_VK_NDSR_INPUT", iv, sizeof iv) > 0 && iv[0]) sq = !strcmp(iv, "sqrt") ? 1 : !strcmp(iv, "linear") ? 0 : sq;
        int fits = a && b && sq >= 0 && a->aspect == VK_IMAGE_ASPECT_COLOR_BIT && b->aspect == VK_IMAGE_ASPECT_COLOR_BIT && a->samples <= 1 && b->samples <= 1
                   && (rgb10 || known || fb == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || (NDSR_RECTS && fb == VK_FORMAT_R8G8B8A8_UNORM));   // (RGBA8: Xenoblade Chronicles X: Definitive Edition's network writes its window texture)
        if (NDSR_ABI_MIXED && fits) { fits = 0; VRED_ONCE("NDSR stand-ins off: vka_ndsr_fsr.h is of interface %d and vka_ndsr_sgsr.h of %d (dm/gfx/vk_android/ndsr_spv.py regenerates both): the network runs",
                                                         VKA_NDSR_FSR_ABI, VKA_NDSR_SGSR_ABI); }
        int rc[8] = {0}; if (fits) ndsr_rects(d, a, b, rc);
        if (fits) atomic_store_explicit(&g_ndsr_fits, 1, memory_order_relaxed);
        if (dm_window_lever()) {   // the window table's DLSS lever (loader.c): the network was made for the game's own ratio
          if (!on && fits) { mode = 4; on = 1; { static _Atomic int lv_; if (!atomic_exchange(&lv_, 1)) VLOG("NDSR upscaler: DM_VK_NDSR=0 asks for the game's network, but the window table's DLSS lever changed its input size: SGSR 1 instead"); } }
          else if (!fits) VRED_ONCE("NDSR network %016llx cannot be replaced (input format %d, output format %d) and runs at the window table's sizes, not the ones it was made for", (unsigned long long)sh[5]->key, fa, fb);
        }
        atomic_store_explicit(&g_ndsr_net, 1, memory_order_relaxed);
        if (dm_docked_sr_idx() >= 0 && on && !fits) {   // the docked index patch (loader.c): the game's network for that index runs emulated instead (slow), once per key
          static uint64_t dseen[16]; int k = 0; for (; k < 16 && dseen[k] && dseen[k] != sh[5]->key; k++) {}
          if (k < 16 && !dseen[k]) { dseen[k] = sh[5]->key; VRED("NDSR network %016llx (docked SR idx %d) cannot be replaced (input %s, format %d, output format %d, known %d): the game's network runs", (unsigned long long)sh[5]->key,
                                                                 dm_docked_sr_idx(), a ? "present" : "none", fa, fb, known); }
        }
        if (!on) goto ndsr_net;   // DM_VK_NDSR=0: the network itself
        if (a && b && !fits) { static uint64_t seen[16]; int k = 0; for (; k < 16 && seen[k] && seen[k] != sh[5]->key; k++) {}
          if (k < 16 && !seen[k]) { seen[k] = sh[5]->key; VLOG("NDSR network %016llx not replaced (DM_VK_NDSR): input format %d, output format %d: the network runs", (unsigned long long)sh[5]->key, fa, fb); } }
        static VkFormat src_fmt, dst_fmt;
        if (fits && a && b && (fmt_ok < 0 || src_fmt != a->f.vk || dst_fmt != b->f.vk)) {
          src_fmt = a->f.vk; dst_fmt = b->f.vk;
          VkFormatProperties fa, fb; vk.vkGetPhysicalDeviceFormatProperties(V.pd, a->f.vk, &fa); vk.vkGetPhysicalDeviceFormatProperties(V.pd, b->f.vk, &fb);
          fmt_ok = (fa.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) && (fa.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)
                && (fb.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT);
          if (!fmt_ok) VRED("NDSR blit: format %d -> %d cannot be blitted with a linear filter on this device: FSR or the network (DM_VK_NDSR)", a->f.vk, b->f.vk);
        }
        if (mode == 5) {   // the game's own network on the phone's NPU (vka_tpu.c), SGSR 1 while it is being made or does not fit
          uint64_t wa = 0; for (int i = 0; i < g_wk.n[5]; i++) if (g_wk.r[5][i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && g_wk.r[5][i].what != VKA_R_TEX) wa = g_wk.r[5][i].addr;
          int ns = fits && sq == 1 ? ns_store(fb) : -1; VkImageLayout la = VK_IMAGE_LAYOUT_GENERAL, lb = VK_IMAGE_LAYOUT_GENERAL;
          if (ns >= 0 && wa && !dp->ind && (a->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) {
            VkImageView va = vka_tex_id_view_rec(tin, g_cb, 1, 0, &la), vb = ns == NS_PACKED ? vka_tex_id_view_bits(tout, g_cb, &lb) : vka_tex_id_view_rec(tout, g_cb, 1, 1, &lb);
            uint32_t c24[32]; memcpy(c24, d->b.push[1], sizeof c24);
            if (va && vb && vka_tpu_ndsr(sh[5]->key, wa, g_cb, va, la, vb, lb, ns, dp->x, dp->y, c24, rc, a->w, a->h)) { vka_fgui_ndsr(g_cb, b, VK_IMAGE_LAYOUT_GENERAL, rc + 4, NDSR_RECTS, 0); g_dispatches++; return; }
          }
          mode = 4;
        }
        // Each stand-in that ran tells frame generation's UI layer (vka_fgui.c, fg_ui_src ndsr: nothing without it) the window rectangle it wrote, the picture without UI
        // fg_ui_alpha 1: SGSR writes the window's alpha 0, decided once here for the frame's snapshot (fgr_ui_alpha: the key, interface 3, the RGBA8 store, the route, frame generation on and available, the UI layer pass)
        int ui_a = 0, ui_r = fits && mode == 4 && vka_fgui_ndsr_route(&ui_a), a0 = ui_r && fgr_ui_alpha(ui_a, VKA_NDSR_SGSR_ABI, ns_store(fb) == NS_RGBA8, ui_r, vka_fg_on(), vka_fgui_ndsr_pass());
        if (fits && mode == 4 && ndsr_sgsr(tin, tout, a, b, fb, sq, rc, a0)) { vka_fgui_ndsr(g_cb, b, VK_IMAGE_LAYOUT_GENERAL, rc + 4, NDSR_RECTS, a0); g_dispatches++; return; }   // SGSR 1, else FSR 1
        if (fits && mode == 4 && ndsr_fsr(tin, tout, a, b, fb, sq, 0, rc)) { vka_fgui_ndsr(g_cb, b, VK_IMAGE_LAYOUT_GENERAL, rc + 4, NDSR_RECTS, 0); g_dispatches++; return; }
        // FSR 1, or for sqrt(colour) every mode (a blit cannot square), as compute passes; then the blit; else the network
        // A blit of part of the input may sample the texels beside it (Vulkan clamps a blit's filter at the image's edges only): the bilinear or nearest pass instead, whose
        // taps stay inside the rectangle. Where that pass cannot run either, the network does: never the blit
        int crop_in = rc[0] || rc[1] || (uint32_t)rc[2] != (a ? a->w : 0) || (uint32_t)rc[3] != (a ? a->h : 0);
        if (fits && (mode == 2 || sq || crop_in) && ndsr_fsr(tin, tout, a, b, fb, sq, mode == 2 ? 0 : mode == 3 ? 2 : 1, rc)) { vka_fgui_ndsr(g_cb, b, VK_IMAGE_LAYOUT_GENERAL, rc + 4, NDSR_RECTS, 0); g_dispatches++; return; }
        if (fits && crop_in) {
          static uint64_t seen[16]; int k = 0; for (; k < 16 && seen[k] && seen[k] != sh[5]->key; k++) {}
          if (k < 16 && !seen[k]) { seen[k] = sh[5]->key; VLOG("NDSR network %016llx: no crop-aware pass ran for its %dx%d at %d,%d of %ux%u input (a blit could sample beside it): the network runs",
                                                             (unsigned long long)sh[5]->key, rc[2], rc[3], rc[0], rc[1], a->w, a->h); }
          goto ndsr_net;
        }
        if (fits && !sq && fmt_ok > 0 && a->f.vk == fa && b->f.vk == fb &&   // (a blit copies the images' own formats: only where they are the textures')
             (a->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) && (b->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
          VkImageLayout la = VK_IMAGE_LAYOUT_GENERAL, lb = VK_IMAGE_LAYOUT_GENERAL;
          vka_tex_id_view_rec(tin, g_cb, 1, 0, &la); vka_tex_id_view_rec(tout, g_cb, 1, 1, &lb);   // dim 1: 2D   // the layouts the images are kept in
          vka_barrier(g_cb);
          VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{rc[0], rc[1], 0}, {rc[0] + rc[2], rc[1] + rc[3], 1}},   // the network's rectangles (ndsr_rects)
                            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{rc[4], rc[5], 0}, {rc[4] + rc[6], rc[5] + rc[7], 1}}};
          vk.vkCmdBlitImage(g_cb, a->img, la, b->img, lb, 1, &bl, mode == 3 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
          vka_barrier(g_cb);
          static uint32_t lw, lh, lo; if (a->w != lw || a->h != lh || b->w != lo) { lw = a->w; lh = a->h; lo = b->w; noted = 0; }   // logged again at every size change
          { static uint64_t seen[16]; int k = 0; for (; k < 16 && seen[k] && seen[k] != sh[5]->key; k++) {} if (k < 16 && !seen[k]) { seen[k] = sh[5]->key; VLOG("NDSR network %016llx replaced by a linear blit (%dx%d at %d,%d of %ux%u -> %dx%d at %d,%d of %ux%u)", (unsigned long long)sh[5]->key, rc[2], rc[3], rc[0], rc[1], a->w, a->h, rc[6], rc[7], rc[4], rc[5], b->w, b->h); } }
          if (noted++ < 1) VLOG("NDSR upscaler replaced by a linear blit: texture %d (%dx%d at %d,%d of %ux%u) -> image %d (%dx%d at %d,%d of %ux%u), layouts %d -> %d (DM_VK_NDSR=0: the network)", tin, rc[2], rc[3], rc[0], rc[1], a->w, a->h, tout, rc[6], rc[7], rc[4], rc[5], b->w, b->h, la, lb);
          vka_fgui_ndsr(g_cb, b, lb, rc + 4, NDSR_RECTS, 0);
          g_dispatches++;
          return;
        }
      } }
  ndsr_net:
    g_wpre.active = 0; g_wpre.ok = 0;
    p = cs_pipe(sh[5], &lay, !vkps_single_buffer_writer(sh[5]->e, sh[5]->b, dp->x, dp->y, dp->z, dp->ind));   // (from the walk: the retyped pipeline or the base one, only the one dispatched)
    if (!p) { g_skipped++; if (vks_pipeline_counts(vka_pso_wait)) g_skip_dev[VKS_PIPELINE]++; return; }
    { int rc = vka_tbuf_recopy();   // DM_VK_TBUF_RECOPY (vka_tbuf.c)
      for (int i = 0; i < g_wk.n[5]; i++) if (g_wk.r[5][i].what == VKA_R_TEX && g_wk.r[5][i].tid && (rc ? vka_tex_id_is_buffer(g_wk.r[5][i].tid) : vka_tbuf_pending(g_wk.r[5][i].tid, g_wk.r[5][i].dim))) {
          if (rc) vka_tbuf_refresh_force(g_wk.r[5][i].tid, g_wk.r[5][i].dim, g_cb);
          else vka_tbuf_refresh(g_wk.r[5][i].tid, g_wk.r[5][i].dim, g_cb);   // buffer textures read as images: their copies (vka_tbuf.c; no pass is open)
      } }
    first_store_write writes[DMSH_VK_FIRST_STORE_MAX];
    unsigned first_count = first_store_prepare(d, dp, sh[5], writes, &c0);
    if (!bind_sets(d, sh, &lay, VK_PIPELINE_BIND_POINT_COMPUTE, &c0)) { g_skipped++; return; }
    if (dp->ind && c0.buf && (sh[5]->cdim || !VKA_ENV("DM_VK_IND_CDIM", 0))) {   // DM_VK_IND_CDIM (live, default 0): skip the c0 count copy and its barriers when the compute shader reads no group count from c0 (spv_cdim.h); otherwise copy into c0 (NVN2 reads at c0 + 4 too)
        // DM_VK_IND_BAR (live, default 2): after the copy, a barrier to the dispatch's reads of c0 only; 1: the full barrier, as before; 0: none (a probe: the dispatch may read
        // old counts). 3: also before the copy, the dispatches before it only to the copy's and the indirect read of the counts, their full barrier left pending ("Dispatch order")
        int ibm = VKA_ENV("DM_VK_IND_BAR", 2);
        if (ibm == 3 && atomic_load_explicit(&vka_disp_pend, memory_order_relaxed) == g_cb) {
            VkMemoryBarrier pb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT};
            vk.vkCmdPipelineBarrier(g_cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0, 1, &pb, 0, NULL, 0, NULL);
        } else vka_disp_settle(g_cb);   // (a copy: after the dispatches before it, as before; "Dispatch order")
        VkBufferCopy c[2] = {{io, c0.off + DMSH_C0_DISPATCH, 12}, {io, c0.off + DMSH_C0_DISPATCH_NVN2, 12}};
        vk.vkCmdCopyBuffer(g_cb, ib, c0.buf, d->b.nvn2 ? 2 : 1, c);
        if (ibm == 3) ibm = 2;
        if (ibm == 1) vka_barrier(g_cb);
        else if (ibm == 2) { VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT};
                             vk.vkCmdPipelineBarrier(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL); }
    }
    if (!dp->ind && (ups_blit(sh[5]) || movie_blit(sh[5]))) { g_dispatches++; return; }
    // DM_VK_DISPATCH_LOG=1: one line per dispatch (its index in the submission's run of dispatches since the last log reset, key, groups, workgroup, shared memory, flags);
    // DM_VK_DISPATCH_SKIP=<from>[,<to>]: dispatches from..to (default: to the end) are recorded without their vkCmdDispatch, to find the one that writes a wrong picture
    uint64_t vka_frame(void); static unsigned long long nd; static uint64_t fr = ~0ull; static int lg; if (vka_frame() != fr) { fr = vka_frame(); lg = (int)VKA_ENV("DM_VK_DISPATCH_LOG", 0); nd = 0; }
    unsigned long long di = nd++; const char *sk = VKA_ENV_STR("DM_VK_DISPATCH_SKIP"); int skip = 0;
    if (sk && *sk) { char *e; unsigned long long a = strtoull(sk, &e, 10), b = *e == ',' ? strtoull(e + 1, NULL, 10) : ~0ull; skip = di >= a && di <= b; }
    if (!skip && VKA_ENV("DM_VK_SKIP_NDVE", V.driver_id != VK_DRIVER_ID_IMAGINATION_PROPRIETARY) && vka_is_ndve_key(sh[5]->key)) skip = 1;
    if (!skip && (bisect_drop(sh) || vka_cap_dry())) skip = 1;
    if (!skip) skip = key_skip_now(sh[5]->key, fr);
    if (lg) VLOG("dispatch %llu: %016llx groups %d,%d,%d%s local %u,%u,%u shared %u flags %#x%s", di, (unsigned long long)sh[5]->key, dp->x, dp->y, dp->z, dp->ind ? " (indirect)" : "",
                 sh[5]->e->local[0], sh[5]->e->local[1], sh[5]->e->local[2], sh[5]->e->shared, sh[5]->e->flags, skip ? " SKIPPED" : "");
    if (lg >= 2) {   // DM_VK_DISPATCH_LOG=2: its images too (texture ID, serial, size, VkFormat; S = written / storage, T = sampled)
        char o[700]; size_t on = 0; o[0] = 0;
        for (int i = 0; i < g_wk.n[5] && on < sizeof o - 80; i++) { const vka_res *r = &g_wk.r[5][i]; vka_img *m;
            if ((r->what == VKA_R_IMG || r->what == VKA_R_TEX) && r->tid && (m = vka_tex_id_img(r->tid, g_cb)))
                on += (size_t)snprintf(o + on, sizeof o - on, " %c%d:%llu:%ux%u:%d", r->what == VKA_R_IMG ? 'S' : 'T', r->tid, (unsigned long long)m->serial, m->w, m->h, (int)m->f.vk);
            else if (r->what == VKA_R_BUF) on += (size_t)snprintf(o + on, sizeof o - on, " %c%u:%#llx+%#llx", r->desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ? 'B' : 'U', r->binding, (unsigned long long)r->addr, (unsigned long long)r->size); }
        VLOG("dispatch %llu images:%s", di, o);
    }
    if (sh[5]->key == UINT64_C(0x47f9b38490dcf9a2)) vka_grass_capture_dispatch(sh[5]->key, g_wk.r[5], g_wk.n[5]);
    if (skip) { vka_barrier(g_cb); g_dispatches++; return; }
    if (vka_gp_active) vka_gp_note('c', sh[5]->key, 0, dp->ind ? 0 : (uint64_t)(dp->x > 0 ? dp->x : 0) * (uint64_t)(dp->y > 0 ? dp->y : 0) * (uint64_t)(dp->z > 0 ? dp->z : 0));
    vka_rw_pre(g_cb);   // DM_VK_RANGE_WATCH
    first_store_record(writes, first_count);
    vka_crumb(g_cb, CR_DISPATCH, sh[5]->key);   // DM_VK_CRUMBS=2
    if (turf_cs >= 0) g_turf.cs_run[turf_cs]++;
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    if (dp->ind) { ind_snap(dp->ind, 12, &ib, &io); vk.vkCmdDispatchIndirect(g_cb, ib, io); ind_peek_disp(sh[5]->key, ib, io); }
    else if (dp->x > 0 && dp->y > 0 && dp->z > 0) {
        if (sb && (uint64_t)dp->x * dp->y * dp->z > ns) spill_dispatch((uint32_t)dp->x, (uint32_t)dp->y, (uint32_t)dp->z, ns);
        else vk.vkCmdDispatch(g_cb, (uint32_t)dp->x, (uint32_t)dp->y, (uint32_t)dp->z);
    }
    disp_count(sh[5]->key, dp->caller, dp->ind ? 0 : (uint64_t)(dp->x > 0 ? dp->x : 0) * (uint64_t)(dp->y > 0 ? dp->y : 0) * (uint64_t)(dp->z > 0 ? dp->z : 0));
    if (sb || vka_nan_on() || VKA_ENV("DM_VK_DISPATCH_ORDER", 0)) vka_barrier(g_cb);   // (a spill: frees the shared memory spill buffer for the next dispatch)
    else {   // "Dispatch order": recorded before the next GPU work that is not a dispatch, unless a barrier comes first
        VkCommandBuffer was = atomic_exchange(&vka_disp_pend, g_cb);
        if (was == g_cb) g_disp_saved++;   // the one the dispatch before this one left: never recorded
    }
    if (turf_cs == 1 && vka_turf_own_on()) vka_turf_own(d);   // DM_VK_TURF_OWN (vka_turf_own.h)
    vka_rw_point(g_cb, 'd', sh[5]->key, 0, 0);
    if (vka_nan_on()) {   // DM_VK_NANSCAN: the storage images this dispatch wrote
        vka_img *ims[32]; int m = 0;
        for (int i = 0; i < g_wk.n[5] && m < 32; i++) if (g_wk.r[5][i].what == VKA_R_IMG && g_wk.r[5][i].tid) ims[m++] = vka_tex_id_img(g_wk.r[5][i].tid, g_cb);
        vka_nan_dispatch(g_cb, sh[5]->key, ims, m);
    }
    g_dispatches++;
}
void vka_draw_stats(uint64_t *draws, uint64_t *skipped, uint64_t *dispatches, uint64_t *pipelines) {
    if (draws) *draws = g_draws; if (skipped) *skipped = g_skipped; if (dispatches) *dispatches = g_dispatches; if (pipelines) *pipelines = 0;
}
// The device-caused skips by cause, the draws and dispatches that ran and every other skip (vka_skipwarn.h), for the skipped-work warning (vka_exec.c mtl_set_frame)
void vka_draw_skips(uint64_t dev[VKS_N], uint64_t *work, uint64_t *other) {
    uint64_t t = 0; for (int i = 0; i < VKS_N; i++) { dev[i] = g_skip_dev[i]; t += dev[i]; }
    *work = g_draws + g_dispatches; *other = g_skipped > t ? g_skipped - t : 0;
}
#endif

// The pixel variant the live switches give a pixel draw of variant v (DM_VK_VARY_TRIM, then DM_VK_TAN_DERIV, then DM_VK_UV_PS where ok bit 0: the draw's stages have the same
// uniform ranges at slots 1 and 2, then DM_VK_WPOS_DEPTH where ok bit 1: the same at slots 0 and 1). The draw path's choice, and the prewarm's test of a record's variant
// (vka_pso.c pw_run_record): a record of another setting is not made
int vka_fs_env_variant(int v, int ok) {
    int uv_ok = ok & 1;
    if (v == DMSH_VK_MOD_BASE && VKA_ENV("DM_VK_VARY_TRIM", 0)) v = VKA_ENV("DM_VK_VARY_TRIM", 0) >= 2 ? VKA_FS_VARYPK : VKA_FS_VARY;   // 2: also packed
    if ((v == DMSH_VK_MOD_BASE || v == VKA_FS_VARY) && VKA_ENV("DM_VK_TAN_DERIV", 0)) v = VKA_ENV("DM_VK_TAN_DERIV", 0) >= 2 ? VKA_FS_TANF : VKA_FS_TAN;
    if (uv_ok && (v == DMSH_VK_MOD_BASE || v == VKA_FS_VARY || v == VKA_FS_TAN || v == VKA_FS_TANF) && VKA_ENV("DM_VK_UV_PS", 0)) v = VKA_FS_UV + (v == VKA_FS_TAN ? 1 : v == VKA_FS_TANF ? 2 : 0);
    if ((ok & 2) && (v == DMSH_VK_MOD_BASE || v == VKA_FS_VARY || v == VKA_FS_TAN || v == VKA_FS_TANF || (v >= VKA_FS_UV && v <= VKA_FS_UV + 2)) && VKA_ENV("DM_VK_WPOS_DEPTH", 0))
        v = VKA_FS_WPOS + (v >= VKA_FS_UV ? 3 + v - VKA_FS_UV : v == VKA_FS_TAN ? 1 : v == VKA_FS_TANF ? 2 : 0);
    return v;
}
