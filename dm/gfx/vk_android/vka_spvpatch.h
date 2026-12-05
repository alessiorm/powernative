// SPIR-V rewrites made by the replay at pipeline time (vka_spvpatch.c). Plain C, no Vulkan
#pragma once
#include <stddef.h>
#include <stdint.h>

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
// A pixel shader's colour outputs: the components each location's stores can write (bit c of comp[loc]), for the colour write mask: 0, or -1 when the module is not read
int vka_spv_fout_comps(const uint32_t *w, size_t nw, uint8_t comp[8]);
// Texture-use feedback for the texture pool (vka_spvpatch.c vka_spv_pool_fb): before each read of the pool (a one-index access chain into the sampled-image array at set
// `set` binding `tex_binding`) the module sets bit (id & 31) of word id >> 5 of a storage buffer at set `fb_set` binding `fb_binding`, id the index's low 20 bits: an atomic
// OR when a load finds the bit clear. flags: VKA_PFB_VTX_STORES (the device has vertexPipelineStoresAndAtomics: vertex, tessellation and geometry modules may take it),
// VKA_PFB_EARLY (a pixel shader whose tests can give the same result early gets EarlyFragmentTests: its stores would otherwise move its depth test after shading).
// alpha_spec: the SpecId of the alpha test's function (DMSH_VK_SPEC_ALPHA_FUNC). A malloc'd copy (*out_nw words; *sites the reads given code; *early 0 no mode added,
// 1 added and right for every pipeline without alpha to coverage, 2 added and right only with the alpha test off too); NULL with err empty when the module reads no pool,
// NULL with the reason in err when it cannot take the code (the module is then used as it is: its pool reads report nothing)
enum { VKA_PFB_VTX_STORES = 1, VKA_PFB_EARLY = 2 };
uint32_t *vka_spv_pool_fb(const uint32_t *w, size_t nw, uint32_t set, uint32_t tex_binding, uint32_t fb_set, uint32_t fb_binding, unsigned flags, uint32_t alpha_spec, size_t *out_nw, int *sites, int *early, char *err, size_t errn);
// A pixel shader's user inputs moved to other locations, or made constant, for another earlier stage than its own (vka_spvpatch.c vka_spv_input_remap): the input at location
// L < 16 moves to nibble L of map, or with nibble 0xf becomes a Private (0, 0, 0, 1). A malloc'd copy (*out_nw words; *moved / *consts the original locations of each kind);
// NULL with err empty when nothing changes, NULL with the reason in err when it cannot be made
uint32_t *vka_spv_input_remap(const uint32_t *w, size_t nw, uint64_t map, size_t *out_nw, uint32_t *moved, uint32_t *consts, char *err, size_t errn);
// A module whose only 64-bit integers make physical-storage-buffer pointers from two 32-bit words, rewritten without them for a device that has no shaderInt64 (SPIR-V 1.5:
// OpBitcast from the vector to the pointer). NULL with *changed 0: nothing to do or not this case (the module as it is)
uint32_t *vka_spv_no_int64(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn);
int vka_spv_declares_int64(const uint32_t *w, size_t nw);   // 1 = the module declares the Int64 capability

// preserve the rounding of arithmetic feeding a translated FragDepth store. NULL if no decorations are needed.
uint32_t *vka_spv_precise_depth(const uint32_t *words, size_t count, size_t *out_count);
// A pixel shader's subgroup shuffles within the reader's quad read through quad operations, in which helper invocations take part (vka_spvpatch.c vka_spv_quad_shuffle):
// a malloc'd copy (*out_nw words, *changed 1); NULL with err empty when there is nothing to do, NULL with the reason in err when it cannot be made
uint32_t *vka_spv_quad_shuffle(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn);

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
