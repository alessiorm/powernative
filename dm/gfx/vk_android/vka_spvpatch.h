// SPIR-V rewrites made by the replay at pipeline time (vka_spvpatch.c). Plain C, no Vulkan
#pragma once
#include <stddef.h>
#include <stdint.h>
// Adds the locations and number classes of fixed-size vertex input arrays (older libraries recorded only the first location)
void vka_spv_vin_arrays(const uint32_t *w, size_t nw, uint32_t *mask, uint64_t *types);

// Match an image-array index loaded from a fixed byte offset of a compute uniform slot exposed as an SSBO.
// When scalar is set, replace a proven single-element access with a scalar descriptor.
int vka_spv_uniform_image(uint32_t *w, size_t nw, unsigned image_binding, unsigned driver_binding,
                          unsigned buffer_binding, unsigned driver_row, unsigned align, unsigned count, int scalar, unsigned *offset);
// Mark dynamic reads of sampled-image/sampler arrays of set 0 selected by binding_bits.
uint32_t *vka_spv_sampled_nonuniform(const uint32_t *w, size_t nw, uint64_t binding_bits, size_t *out_nw);
// The vertex module w (nw words) with the vec4 float Input variables at the locations of umask retyped as uvec4 and those of smask as ivec4, every load of them bit-cast back
// to float: the shader then sees the integer register bits Maxwell's fetch gives an integer format. A malloc'd copy (*out_nw words), or NULL with the reason in err
uint32_t *vka_spv_vin_retype(const uint32_t *w, size_t nw, uint32_t umask, uint32_t smask, size_t *out_nw, char *err, size_t errn);
// Subgroup operations and built-ins rewritten as subgroups of one invocation, for a stage the device runs none in (vka_spvpatch.c). A malloc'd copy (*out_nw words,
// *changed = 1), NULL with err empty when the module has none, NULL with the reason in err when it cannot be rewritten
uint32_t *vka_spv_subgroup_single(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn);
// 1 when module w (nw words) decorates BuiltIn SubgroupId or NumSubgroups: it addresses whole subgroups, which vka_spv_subgroup_single leaves as the device has them
int vka_spv_subgroup_rows(const uint32_t *w, size_t nw);
// A geometry shader's memory writes, counted (the return; -1 with err on failure) and, with out and a count above 0, the module with each of them made only by the run of
// the shader that first claims its primitive in the storage buffer at set 0 binding (zeroed for each draw, a word per primitive), malloc'd (*out_nw words): vka_spvpatch.c
int vka_spv_gs_claim(const uint32_t *w, size_t nw, uint32_t binding, uint32_t **out, size_t *out_nw, char *err, size_t errn);
// A pixel shader's float colour outputs at the locations of umask / smask as unsigned / signed integers of their bits (each store bit-cast), for integer attachments: malloc'd
// (*out_nw words), NULL with the reason in err (vka_spvpatch.c)
uint32_t *vka_spv_fout_retype(const uint32_t *w, size_t nw, uint32_t umask, uint32_t smask, size_t *out_nw, char *err, size_t errn);
// A pixel shader's colour output 0 times k in its RGB (each store multiplied): a diagnosis / workaround switch (DM_VK_FS_SCALE). malloc'd (*out_nw words), NULL with the reason in err
uint32_t *vka_spv_fout_scale(const uint32_t *w, size_t nw, float k, size_t *out_nw, char *err, size_t errn);
// gl_FrontFacing at every load negated (front 1) or true (front 2) (a malloc'd copy, *out_nw words); NULL when the module does not read it
uint32_t *vka_spv_front_flip(const uint32_t *w, size_t nw, int front, size_t *out_nw);
// float(select(b, -1, 0)) conversions made float selects of -1.0 / 0.0 (PowerVR converts them as +1): malloc'd (*out_nw words, *sites rewritten), NULL when none (vka_spvpatch.c)
uint32_t *vka_spv_s2f_mask(const uint32_t *w, size_t nw, size_t *out_nw, uint32_t *sites);
// TXD's Grad pairs of 2-vectors de-interleaved (dPdx' = (dPdx.x, dPdy.x), dPdy' = (dPdx.y, dPdy.y)): malloc'd (*out_nw words, *fixed samples; *left: 1D / 3D / cube
// pairs not touched), NULL when none was fixed (vka_spvpatch.c, DM_VK_TXD_SWAP)
uint32_t *vka_spv_txd_swap(const uint32_t *w, size_t nw, size_t *out_nw, uint32_t *fixed, uint32_t *left);
// A pixel shader's own fine derivatives (SHFL.BFLY lane ^ 1 / ^ 2 + FSWZADD as the translator emits them) made OpDPdxFine / OpDPdyFine where the checks hold: malloc'd
// (*out_nw words, *done chains replaced; *left: chains not touched), NULL when none was replaced (vka_spvpatch.c, DM_VK_DERIV_NATIVE)
uint32_t *vka_spv_deriv_native(const uint32_t *w, size_t nw, size_t *out_nw, uint32_t *done, uint32_t *left);
// A pixel shader whose colour outputs are exactly locations 0 and 1 with output 1 moved to Location 0 Index 1, the second blend source of a pipeline whose target 0 blends with
// a SRC1 factor (dual-source blending, DMSH_VK_MOD_DUAL): malloc'd (*out_nw words), NULL with the reason in err (vka_spvpatch.c)
uint32_t *vka_spv_dual_source(const uint32_t *w, size_t nw, size_t *out_nw, char *err, size_t errn);
// A compute-like module's specialization constants made plain constants, SpecId spec_id taking value, when it reads a subgroup lane built-in (Qualcomm's driver reads the
// lane as 0 in such a module that has any specialization constant): malloc'd (*out_nw words), NULL when there is nothing to do or it cannot (vka_spvpatch.c)
uint32_t *vka_spv_spec_freeze(const uint32_t *w, size_t nw, uint32_t spec_id, uint32_t value, size_t *out_nw);
// The module's float storage images of unknown format at set 0 bindings base + n (n in umask / smask) as images of uint / int sampled type, each read and written texel
// bit-cast, for integer textures bound to them (a formatted surface access moves register bits the texture's format reads): malloc'd (*out_nw words), NULL with the reason in err
uint32_t *vka_spv_img_retype(const uint32_t *w, size_t nw, uint32_t base, uint64_t umask, uint64_t smask, size_t *out_nw, char *err, size_t errn);
// An instanced variant of a vertex or pixel shader: reads of the uniform block at `binding` moved by a per-instance offset (a uint vertex input at `loc`, passed flat to
// the pixel shader), malloc'd (*out_nw words), NULL with the reason in err (vka_spvpatch.c)
uint32_t *vka_spv_instance(const uint32_t *w, size_t nw, uint32_t binding, uint32_t loc, size_t *out_nw, char *err, size_t errn);
// A geometry shader with outputs added for the pixel shader's inputs it does not write, each copied from the vertex shader's output at the same location for the vertex
// emitted (or null when the vertex shader has none): the passthrough copies a shader translated alone lacks (vka_spvpatch.c). A malloc'd copy (*out_nw words; *copied /
// *nulled the locations added); NULL with err empty when the pixel shader reads nothing more, NULL with the reason in err when it cannot be made
uint32_t *vka_spv_gs_link(const uint32_t *gw, size_t gn, const uint32_t *vw, size_t vn, const uint32_t *fw, size_t fn, uint32_t *copied, uint32_t *nulled, size_t *out_nw, char *err, size_t errn);
// A geometry shader that may emit nothing for a primitive made to emit one degenerate primitive instead (Adreno's binning pass; vka_spvpatch.c). NULL with err empty: nothing to do
uint32_t *vka_spv_gs_fill(const uint32_t *w, size_t nw, size_t *out_nw, char *err, size_t errn);
// True when the sole compute entry point immediately returns.
int vka_spv_compute_empty(const uint32_t *w, size_t nw);
// A pixel shader's colour outputs: the components each location's stores can write (bit c of comp[loc]), for the colour write mask: 0, or -1 when the module is not read
int vka_spv_fout_comps(const uint32_t *w, size_t nw, uint8_t comp[8]);
// Read-only single-sample depth bounds without occlusion counting. Returns
// a module with EarlyFragmentTests, or NULL to retain the original module.
uint32_t *vka_spv_early_bounds(const uint32_t *w, size_t nw, size_t *out_nw);

// Texture-use feedback for the texture pool (vka_spvpatch.c vka_spv_pool_fb): before each read of the pool (a one-index access chain into the sampled-image array at set
// `set` binding `tex_binding`) the module sets bit (id & 31) of word id >> 5 of a storage buffer at set `fb_set` binding `fb_binding`, id the index's low 20 bits: an atomic
// OR when a load finds the bit clear. flags: VKA_PFB_VTX_STORES (the device has vertexPipelineStoresAndAtomics: vertex, tessellation and geometry modules may take it),
// VKA_PFB_EARLY (a pixel shader whose tests can give the same result early gets EarlyFragmentTests: its stores would otherwise move its depth test after shading).
// alpha_spec: the SpecId of the alpha test's function (DMSH_VK_SPEC_ALPHA_FUNC). A malloc'd copy (*out_nw words; *sites the reads given code; *early 0 no mode added,
// 1 added and right for every pipeline without alpha to coverage, 2 added and right only with the alpha test off too); NULL with err empty when the module reads no pool,
// NULL with the reason in err when it cannot take the code (the module is then used as it is: its pool reads report nothing)
// VKA_PFB_EARLY_ALPHA (DM_VK_POOL_FB_EARLY_ALPHA): *early 3 too, like 2 for a module whose several discards are all the alpha test's (one per return, vka_spv_fs_may_discard 0)
// VKA_PFB_EARLY_NW (DM_VK_POOL_FB_EARLY_NOWRITE_KEY set): *early 4 for a module with discards of its own (no export, no other store), right only for a pipeline that
// writes neither depth nor stencil (its early twin is then taken only for the listed keys' draws, vka_draw.c VKA_AF_EARLY_NW)
enum { VKA_PFB_VTX_STORES = 1, VKA_PFB_EARLY = 2, VKA_PFB_EARLY_ALPHA = 4, VKA_PFB_EARLY_NW = 8 };
uint32_t *vka_spv_pool_fb(const uint32_t *w, size_t nw, uint32_t set, uint32_t tex_binding, uint32_t fb_set, uint32_t fb_binding, unsigned flags, uint32_t alpha_spec, size_t *out_nw, int *sites, int *early, char *err, size_t errn);
// A pixel shader's user inputs moved to other locations, or made constant, for another earlier stage than its own (vka_spvpatch.c vka_spv_input_remap): the input at location
// L < 16 moves to nibble L of map, or with nibble 0xf becomes a Private (0, 0, 0, 1). A malloc'd copy (*out_nw words; *moved / *consts the original locations of each kind);
// NULL with err empty when nothing changes, NULL with the reason in err when it cannot be made
uint32_t *vka_spv_input_remap(const uint32_t *w, size_t nw, uint64_t map, size_t *out_nw, uint32_t *moved, uint32_t *consts, char *err, size_t errn);
// 1 when a pixel module may discard/demote/terminate fragments, write sample mask, or replace depth; 0 when guaranteed not to drop fragments or write depth/sampleMask.
int vka_spv_fs_may_discard(const uint32_t *w, size_t nw);
int vka_spv_fs_strip_alpha_kill(uint32_t *w, size_t nw);   // DM_VK_ALPHA_STRIP: the alpha test's discards made returns, in place; 1 when changed
// Affine full-coverage position summary of a vertex shader (built once when the base module loads, vka_spvpatch.c): when ok, gl_Position.xy = mul[c] * attr[in_comp[c]] + add[c]
// (or constant when (attr_mask & (1<<c)) == 0) for vertex input location attr_loc, and z_vk / z_gl / w are constants (w > 0). Zero false positives: any branch, indirect load or
// unknown instruction leaves ok = 0.
typedef struct {
    uint8_t ok, attr_loc, attr_mask, in_comp[2], gl_depth_branch;
    float mul[2], add[2], z_vk, z_gl, w;
} vka_vs_cover;
void vka_spv_vs_cover(const uint32_t *w, size_t nw, vka_vs_cover *out);
// DM_VK_FP16: every float operation's result in a pixel (stages 1) or pixel / compute (2) module decorated RelaxedPrecision: malloc'd (*out_nw words, *count results), NULL
// when there is nothing to do (vka_spvpatch.c)
// NoContraction on the arithmetic feeding a FragDepth store (DM_VK_PRECISE_DEPTH, vka_shader.c prep_words). NULL if no decorations are needed
uint32_t *vka_spv_precise_depth(const uint32_t *words, size_t count, size_t *out_count);
uint32_t *vka_spv_relax(const uint32_t *w, size_t nw, int stages, size_t *out_nw, size_t *count);
// DM_VK_TERRAIN_FAST: the ground shader's one-material threshold (0.50186) replaced by thr (vka_shader.c prep_words). NULL if the pattern is absent
uint32_t *vka_spv_terrain_fast(const uint32_t *w, size_t nw, float thr, size_t *out_nw);
// DM_VK_TERRAIN_SKIP: Grad samples with the same image variable, coordinate and gradients as an earlier one in the block reuse its result (bit-exact). NULL: none
// cnt_set != UINT32_MAX: also counts per site the samples still taken (DM_VK_TERRAIN_SKIP=2, vka_spvpatch.c)
uint32_t *vka_spv_sample_reuse(const uint32_t *w, size_t nw, uint32_t cnt_set, uint32_t cnt_binding, uint32_t cnt_base, size_t *out_nw, int *count);
// DM_OOT_LIGHT_CAP: the per-pixel light loop `min(count, c[452]) + 1` of Ocarina's lit pixel shaders held to `cap` lights (vka_spvpatch.c). *binding: the uniform block
// with word 452 (UINT32_MAX: no such loop); cap <= 0 only finds it. NULL if nothing is rewritten
uint32_t *vka_spv_light_cap(const uint32_t *w, size_t nw, int cap, size_t *out_nw, uint32_t *binding);
// A module whose only 64-bit integers make physical-storage-buffer pointers from two 32-bit words, rewritten without them for a device that has no shaderInt64 (SPIR-V 1.5:
// OpBitcast from the vector to the pointer). NULL with *changed 0: nothing to do or not this case (the module as it is)
uint32_t *vka_spv_no_int64(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn);
int vka_spv_discards(const uint32_t *w, size_t nw);   // 1 = a pixel shader that can discard a pixel (OpKill, OpTerminateInvocation or a demotion)
int vka_spv_declares_int64(const uint32_t *w, size_t nw);   // 1 = the module declares the Int64 capability
// DM_VK_VARY_TRIM (restart, default 0): varyings cut to what the pixel shader reads (vka_spvpatch.c vary_cut). vka_spv_vary_fs: a pixel shader's vector inputs narrowed to
// 1 + the highest component it reads (valid with any earlier stage: an input may have fewer components than the output). vka_spv_vary_vs: a vertex shader's outputs narrowed to
// the widths of the pixel shader fw's inputs at the same locations (for that pair only). malloc'd (*out_nw words; *cut the locations narrowed); NULL with err empty: nothing to cut
uint32_t *vka_spv_vary_fs(const uint32_t *w, size_t nw, uint32_t *cut, size_t *out_nw, char *err, size_t errn);
uint32_t *vka_spv_vary_vs(const uint32_t *vw, size_t vn, const uint32_t *fw, size_t fn, uint32_t *cut, size_t *out_nw, char *err, size_t errn);
// DM_VK_VARY_TRIM=2: a pair's (cut) varyings packed into fewer locations, the same plan in both modules (vka_spvpatch.c). 1 with *vo / *fo malloc'd and *before / *after the pixel
// inputs' locations; 0 when nothing is saved or the pair has a form it leaves
int vka_spv_vary_pack(const uint32_t *vw, size_t vn, const uint32_t *fw, size_t fn, uint32_t **vo, size_t *von, uint32_t **fo, size_t *fon, uint32_t *before, uint32_t *after);
// DM_VK_TAN_DERIV (live, default 0; vka_spvpatch.c): a pixel shader of Ocarina's lit pass layout (vec4 inputs 2 normal, 3 position, 4.x tangent sign, 5 tangent, 6 uv0) with its
// tangent frame built from screen derivatives, locations 4 and 5 no longer read. NULL (err says why) for any other layout. flip: the sign negated
uint32_t *vka_spv_tan_deriv(const uint32_t *w, size_t nw, int flip, size_t *out_nw, char *err, size_t errn);
// DM_VK_UV_PS (live, default 0; vka_spvpatch.c): a pixel shader that reads locations 7 and / or 8 (.xy) beside uv0 at location 6, behind a vertex shader vw whose main is one
// block (helper functions after it allowed) and writes all three as matrix * attribute + offset, each optionally times a float, from uniform blocks both stages bind (vbind[k] / fbind[k]: the same block's set 0 binding
// in each stage, nbind <= 8; the caller knows the stages have the same range bound): 7 / 8 computed in the pixel shader from location 6, no longer inputs (*locs: their mask).
// NULL (err says why) for anything else
uint32_t *vka_spv_uv_ps(const uint32_t *vw, size_t vn, const uint32_t *fw, size_t fn, const uint32_t *vbind, const uint32_t *fbind, int nbind, uint32_t *locs, size_t *out_nw, char *err, size_t errn);
// DM_VK_WPOS_DEPTH (live, default 0; vka_spvpatch.c): a pixel shader that reads location 3 (.xyz) behind a vertex shader whose main is one block and writes it as L and
// gl_Position as c3[7 / 8 / 10] . (c3[0..2] . (L + c4[4], 1), 1) (uniform slots 0 = c3, 1 = c4; vbind / fbind[0..1] their set 0 bindings, fbind[2] the pixel stage's c0):
// L computed in the pixel shader from gl_FragCoord and the viewport the replay keeps at c0 row VKA_WPOS_C0_ROW (ndc = FragCoord.xy * (ax, ay) + (bx, by)), location 3 no
// longer an input. NULL (err says why) for anything else
#define VKA_WPOS_C0_ROW 159   // c0 0x9F0, the driver segment's last row (DMSH_DRV_SIZE 0xA00; NVN's tables end at 0x870)
uint32_t *vka_spv_wpos(const uint32_t *vw, size_t vn, const uint32_t *fw, size_t fn, const uint32_t vbind[2], const uint32_t fbind[3], size_t *out_nw, char *err, size_t errn);

// A copy that also writes FragDepth to location 0, or NULL for shaders outside the depth-only case.
uint32_t *vka_spv_depth_color(const uint32_t *words, size_t count, size_t *out_count);
// Preserve the rounding of arithmetic feeding a translated FragDepth store. NULL if no decorations are needed.
uint32_t *vka_spv_precise_depth(const uint32_t *words, size_t count, size_t *out_count);
// A pixel shader's subgroup shuffles within the reader's quad read through quad operations, in which helper invocations take part (vka_spvpatch.c vka_spv_quad_shuffle):
// a malloc'd copy (*out_nw words, *changed 1); NULL with err empty when there is nothing to do, NULL with the reason in err when it cannot be made
uint32_t *vka_spv_quad_shuffle(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn);
// 1 = the module's subgroup operations are shuffles only and it reads no subgroup built-in but its lane: right at any subgroup size of 32 lanes or more
int vka_spv_only_shuffles(const uint32_t *w, size_t nw);
// A pixel shader's early discards ahead of implicit derivatives (an OpKill block of a selection whose other branch reaches them) made demotions to a helper invocation, which
// stays in its quad for the survivors' derivatives as Metal's discard_fragment does (vka_spvpatch.c vka_spv_kill_demote): a malloc'd copy (*out_nw words, *changed the sites
// rewritten); NULL with err empty when there is nothing to do, NULL with the reason in err when the module cannot be read. Idempotent
uint32_t *vka_spv_kill_demote(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn);

// Shuffles of lane k of the reader's 32-lane half ((SubgroupLocalInvocationId & ~31) | k, k < 32) as constant-lane broadcasts and a select, for subgroup size
// sg_size 32, 64 or 128 (vka_spvpatch.c vka_spv_half_bcast): a malloc'd copy (*out_nw words, *rewritten the shuffles rewritten); NULL with err empty when there is
// nothing to do, NULL with the reason in err when it cannot be made
uint32_t *vka_spv_half_bcast(const uint32_t *w, size_t nw, uint32_t sg_size, size_t *out_nw, int *rewritten, char *err, size_t errn);
// The subgroup size vka_spv_half_bcast is to rewrite a compute module for, when the size its pipeline runs at is guaranteed (vka_spvpatch.c vka_half_bcast_size), from
// plain values (no Vulkan header; vka_memu.c checks the bits against it): 0 with the reason in *why when it is not, or the device cannot run the broadcasts
enum { VKA_HB_BALLOT_BIT = 0x8, VKA_HB_COMPUTE_BIT = 0x20 };   // VK_SUBGROUP_FEATURE_BALLOT_BIT (OpGroupNonUniformBroadcast is in that class), VK_SHADER_STAGE_COMPUTE_BIT
typedef struct {
    int entry_subgroup;       // the compute form's entry has DMSH_VK_F_SUBGROUP: its pipeline then requires the stage's pin (vka_pso.c cs_build)
    uint32_t pin;             // the compute stage's pin, vka_shader_sg_pin(DMSH_VK_STAGE_CS), 0 = none
    uint32_t size, min, max;  // the device's subgroupSize, minSubgroupSize, maxSubgroupSize (V.subgroup_size, subgroup_min, subgroup_max)
    uint32_t ops, stages;     // subgroupSupportedOperations, subgroupSupportedStages (V.subgroup_ops, subgroup_stages)
} vka_half_bcast_in;
uint32_t vka_half_bcast_size(const vka_half_bcast_in *in, const char **why);

// Turn if-blocks that only assign one value into OpSelect (huge compute shaders on older Qualcomm drivers).
uint32_t *vka_spv_local_selects(const uint32_t *w, size_t nw, size_t *out_nw);
// Keep retired lanes at workgroup barriers in a straight-line compute reduction.
uint32_t *vka_spv_reduction_barriers(const uint32_t *w, size_t nw, size_t *out_nw);

// The module's set 0 texel buffers read, written and measured past the elements their views start early by, a count per binding in the uniform block uvec4[16] at set 0
// `binding` (the word of buffer binding b at b % 64): the accesses rewritten (*out malloc'd, *out_nw words), 0 with *out NULL when there is none, -1 with the reason in err
int vka_spv_tbuf_skip(const uint32_t *w, size_t nw, uint32_t binding, uint32_t **out, size_t *out_nw, char *err, size_t errn);
