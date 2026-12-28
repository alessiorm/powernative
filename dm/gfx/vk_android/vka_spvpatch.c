// SPIR-V rewrites the replay makes at pipeline time (plain C, no Vulkan: unit-tested on the Mac by dm/host/tests/t_android_spvpatch.c).
//
// vka_spv_vin_retype: vertex inputs fed integer formats. The translator declares every vertex input a vec4 of floats (the library's vin_types say float for all of
// Donkey Kong Bananza's 65,846 inputs) and a shader that uses one as integer bits bit-casts it. On Maxwell an attribute of an integer format (UINT8 … SINT32) puts the
// integer, widened by its own sign, into the 32-bit register the shader reads, so those bits are what the bit-cast must see (bone indices, packed data). Vulkan gives a float
// input only a float, normalized or scaled format, and a USCALED stand-in hands the shader the bits of 5.0 instead of 5. So for a pipeline whose integer attributes feed float
// inputs, the vertex module is rewritten: those inputs become uvec4 / ivec4 (Input variables of the integer vector type), and each load of one, or of a component through an
// access chain, is followed by an OpBitcast back to the float type the body expects. The bits are then Maxwell's, and the attribute keeps its own integer format.
// nvn_mtl.m reaches the same bits by converting such attributes on the CPU into float32 bits (vconv_int); the Apple chain's dmsh_vin is the reverse case (integer inputs fed float formats).
#include "vka_spvpatch.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

enum { OpExtInstImport = 11, OpExtInst = 12, OpName = 5, OpMemberName = 6, OpEntryPoint = 15, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypePointer = 32, OpFunction = 54,
       OpVariable = 59, OpLoad = 61, OpAccessChain = 65, OpInBoundsAccessChain = 66, OpDecorate = 71, OpMemberDecorate = 72, OpBitcast = 124,
       OpDecorateId = 332, OpDecorateString = 5632, OpMemberDecorateString = 5633 };
enum { DecLocation = 30, SCInput = 1 };
enum { OpConstantFalse = 42, OpSpecConstantTrue = 48, OpSpecConstantFalse = 49, OpSpecConstant = 50, OpSpecConstantComposite = 51, OpSpecConstantOp = 52, DecSpecId = 1 };

typedef struct { uint32_t *w; size_t n, cap; } vec_t;
static int put(vec_t *v, uint32_t x) {
    if (v->n == v->cap) { size_t c = v->cap ? 2 * v->cap : 4096; uint32_t *p = realloc(v->w, c * 4); if (!p) return 0; v->w = p; v->cap = c; }
    v->w[v->n++] = x; return 1;
}
static int put_n(vec_t *v, const uint32_t *x, size_t n) { for (size_t i = 0; i < n; i++) if (!put(v, x[i])) return 0; return 1; }

uint32_t *vka_spv_vin_retype(const uint32_t *w, size_t nw, uint32_t umask, uint32_t smask, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *cls = NULL; vec_t o = {0};   // cls[id]: 0 untouched, 1 a retyped input or a chain into one, as uint, 2 as int (bit 4: the id is a pointer to a vec4)
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if (!(cls = calloc(bound, 4))) { snprintf(err, errn, "out of memory"); return NULL; }
    if ((umask | smask) == 0 || (umask & smask)) FAIL("no input, or an input both uint and int");
    // Pass 1: locations, the types, the Input variables
    uint32_t *loc = calloc(bound, 4); if (!loc) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, t_u32 = 0, t_i32 = 0, t_v4f = 0, t_v4u = 0, t_v4i = 0, p_in_v4f = 0;
    uint32_t p_in[2][2] = {{0}};   // [uint/int][scalar/vec4] Input pointers that exist
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { free(loc); FAIL("bad instruction at word %zu", i); }
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound) loc[w[i + 1]] = w[i + 3];
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32) t_f32 = w[i + 1];
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) { if (w[i + 3]) t_i32 = w[i + 1]; else t_u32 = w[i + 1]; }
        else if (op == OpTypeVector && len >= 4 && w[i + 3] == 4) {
            if (w[i + 2] == t_f32 && t_f32) t_v4f = w[i + 1]; else if (w[i + 2] == t_u32 && t_u32) t_v4u = w[i + 1]; else if (w[i + 2] == t_i32 && t_i32) t_v4i = w[i + 1]; }
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCInput) {
            uint32_t t = w[i + 3];
            if (t == t_v4f && t) p_in_v4f = w[i + 1];
            for (int c = 0; c < 2; c++) { if (t == (c ? t_i32 : t_u32) && t) p_in[c][0] = w[i + 1]; if (t == (c ? t_v4i : t_v4u) && t) p_in[c][1] = w[i + 1]; }
        }
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    if (!t_f32 || !t_v4f || !p_in_v4f) { free(loc); FAIL("no vec4 float input type"); }
    // New ids for the types the module lacks
    uint32_t nb = bound;
    int need_c[2] = {(umask != 0), (smask != 0)};
    uint32_t t_s[2] = {t_u32, t_i32}, t_v[2] = {t_v4u, t_v4i};
    uint32_t mk_s[2] = {0}, mk_v[2] = {0}, mk_p[2][2] = {{0}};
    for (int c = 0; c < 2; c++) if (need_c[c]) {
        if (!t_s[c]) t_s[c] = mk_s[c] = nb++;
        if (!t_v[c]) t_v[c] = mk_v[c] = nb++;
        if (!p_in[c][0]) p_in[c][0] = mk_p[c][0] = nb++;
        if (!p_in[c][1]) p_in[c][1] = mk_p[c][1] = nb++;
    }
    // The input variables to retype: Location in a mask, type pointer-to-vec4-float
    uint32_t moved[32]; int nmoved = 0, found = 0;
    for (size_t i = 5; i < first_fn;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpVariable && len >= 4 && w[i + 3] == SCInput && w[i + 2] < bound && w[i + 1] == p_in_v4f) {
            uint32_t id = w[i + 2], l = loc[id];
            if (l < 32 && ((umask | smask) >> l & 1)) { cls[id] = (umask >> l & 1 ? 1 : 2) | 16; if (nmoved < 32) moved[nmoved++] = id; found |= 1u << l; }
        }
        i += len;
    }
    free(loc);
    if ((uint32_t)found != (umask | smask)) FAIL("inputs %#x are not vec4 float Input variables", (umask | smask) & ~(uint32_t)found);
    // Pass 2: copy, retyping. The globals up to the first function, minus the moved variables; then the new types and the variables; then the functions
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            for (int c = 0; c < 2; c++) if (need_c[c]) {
                if (mk_s[c]) { uint32_t x[4] = {4u << 16 | OpTypeInt, mk_s[c], 32, (uint32_t)c}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_v[c]) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_v[c], t_s[c], 4}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_p[c][0]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_p[c][0], SCInput, t_s[c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_p[c][1]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_p[c][1], SCInput, t_v[c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int k = 0; k < nmoved; k++) { uint32_t x[4] = {4u << 16 | OpVariable, p_in[(cls[moved[k]] & 3) - 1][1], moved[k], SCInput}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
        }
        if (op == OpVariable && len >= 4 && w[i + 2] < bound && cls[w[i + 2]] && i < first_fn) { i += len; continue; }   // re-emitted above
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            int c = (cls[w[i + 3]] & 3) - 1; uint32_t rt = w[i + 1], r = w[i + 2];
            // The chain's result: a component (pointer to float) or the vector itself (no index)
            if (r >= bound) FAIL("bad id");
            int vec = len == 4;
            if (!vec && len != 5) FAIL("an access chain of %u indexes into a retyped input", len - 4);
            (void)rt;
            cls[r] = (uint32_t)(c + 1) | (vec ? 16 : 0);
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = p_in[c][vec];
            i += len; continue;
        }
        if (op == OpLoad && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            int c = (cls[w[i + 3]] & 3) - 1, vec = (cls[w[i + 3]] & 16) != 0;
            uint32_t ft = w[i + 1], r = w[i + 2], tmp = nb++;
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = vec ? t_v[c] : t_s[c]; o.w[o.n - len + 2] = tmp;
            uint32_t x[4] = {4u << 16 | OpBitcast, ft, r, tmp}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            i += len; continue;
        }
        // Any other use of a retyped variable or chain (a call argument, a copy): not understood, refused. Debug names, decorations and the entry point's interface are fine
        if (op != OpName && op != OpMemberName && op != OpEntryPoint && op != OpDecorate && op != OpMemberDecorate && op != OpDecorateId && op != OpDecorateString && op != OpMemberDecorateString
            && i >= first_fn)
            for (uint32_t k = 1; k < len; k++) if (!(op == OpExtInst && k == 4) && w[i + k] < bound && cls[w[i + k]] && op != OpVariable) FAIL("opcode %u uses a retyped input (id %u)", op, w[i + k]);
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(cls);
    *out_nw = o.n; return o.w;
fail:
    free(cls); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_subgroup_single: subgroup operations in a stage the device has none for. The Adreno 840 lists subgroup operations for the fragment and compute stages only
// (VkPhysicalDeviceSubgroupProperties::supportedStages 0xf0), and the translator emits them wherever the Maxwell code votes or shuffles: in Donkey Kong Bananza four geometry
// shaders (the terrain's culling shader 5d537f7630ec3671 among them) count each warp's surviving triangles with a ballot, let one lane add them to the chunk's indirect draw
// record and hand the base to the others with a shuffle. The driver takes the module and gives no meaningful lanes, so triangles were dropped or written over each other:
// black holes in the cave walls. Rewritten as subgroups of one invocation, which every warp-level algorithm must already handle (a warp with one active lane): the
// invocation's id is 0, the subgroup size 1, a ballot is its predicate in bit 0, the equal / less-or-equal / greater-or-equal masks are bit 0, the less / greater masks 0,
// a shuffle or broadcast returns its own value, all / any return the predicate, all-equal and elect true. Ballot counts, finds and inverse ballots are refused (none met)
enum { OpTypeBool = 20, OpConstantTrue = 41, OpConstant = 43, OpConstantComposite = 44, OpCompositeConstruct = 80, OpCopyObject = 83, OpSelect = 169,
       OpGNUElect = 333, OpGNUAll = 334, OpGNUAny = 335, OpGNUAllEqual = 336, OpGNUBroadcast = 337, OpGNUBroadcastFirst = 338, OpGNUBallot = 339,
       OpGNUShuffle = 345, OpGNUShuffleXor = 346, OpGNUShuffleUp = 347, OpGNUShuffleDown = 348 };
enum { DecBuiltIn = 11, BISubgroupSize = 36, BISubgroupLocalInvocationId = 41, BIEq = 4416, BIGe = 4417, BIGt = 4418, BILe = 4419, BILt = 4420 };
static int bi_kind(uint32_t b) {   // 1 = value 0 (id, lt, gt), 2 = value 1 (size, eq, le, ge), 0 = not a subgroup built-in
    switch (b) { case BISubgroupLocalInvocationId: case BILt: case BIGt: return 1; case BISubgroupSize: case BIEq: case BILe: case BIGe: return 2; default: return 0; }
}
int vka_spv_subgroup_rows(const uint32_t *w, size_t nw) {
    enum { BINumSubgroups = 38, BISubgroupId = 40 };
    if (nw < 5 || w[0] != 0x07230203) return 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) return 0;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && (w[i + 3] == BINumSubgroups || w[i + 3] == BISubgroupId)) return 1;
        if (op == OpFunction) return 0;   // decorations come before the functions
        i += len;
    }
    return 0;
}
uint32_t *vka_spv_subgroup_single(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint8_t *bi = NULL, *chain = NULL; int32_t *cval = NULL; vec_t o = {0}; *changed = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3], nb = bound;
    bi = calloc(bound, 1); chain = calloc(bound, 1); cval = malloc((size_t)bound * 4);
    if (!bi || !chain || !cval) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) cval[i] = -1;
    uint32_t t_u32 = 0, t_v4u = 0, t_bool = 0; size_t first_fn = nw; int any = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 1] < bound && bi_kind(w[i + 3])) bi[w[i + 1]] = (uint8_t)bi_kind(w[i + 3]) | (w[i + 3] >= BIEq ? 4 : 0);   // bit 2: a vec4 mask
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32 && !w[i + 3]) t_u32 = w[i + 1];
        else if (op == OpTypeBool && len >= 2) t_bool = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 3] == 4 && w[i + 2] == t_u32 && t_u32) t_v4u = w[i + 1];
        else if (op == OpConstant && len >= 4 && w[i + 2] < bound) cval[w[i + 2]] = (int32_t)w[i + 3];
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        else if (op >= OpGNUElect && op <= OpGNUShuffleDown) any = 1;
        i += len;
    }
    for (uint32_t i = 0; i < bound && !any; i++) any = bi[i] != 0;
    if (!any) { free(bi); free(chain); free(cval); return NULL; }   // nothing to do
    if (!t_u32) FAIL("no 32-bit unsigned type");
    uint32_t mk_v4 = t_v4u ? 0 : nb++, mk_bool = t_bool ? 0 : nb++; if (!t_v4u) t_v4u = mk_v4; if (!t_bool) t_bool = mk_bool;
    uint32_t c0 = nb++, c1 = nb++, cv0 = nb++, cv1 = nb++, ctrue = nb++;   // uint 0, uint 1, uvec4(0), uvec4(1, 0, 0, 0), true
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            if (mk_bool) { uint32_t x[2] = {2u << 16 | OpTypeBool, mk_bool}; if (!put_n(&o, x, 2)) FAIL("out of memory"); }
            if (mk_v4) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_v4, t_u32, 4}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            uint32_t x[] = {4u << 16 | OpConstant, t_u32, c0, 0, 4u << 16 | OpConstant, t_u32, c1, 1, 7u << 16 | OpConstantComposite, t_v4u, cv0, c0, c0, c0, c0,
                            7u << 16 | OpConstantComposite, t_v4u, cv1, c1, c0, c0, c0, 3u << 16 | OpConstantTrue, t_bool, ctrue};
            if (!put_n(&o, x, sizeof x / 4)) FAIL("out of memory");
        }
        if (i >= first_fn) {
            if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && bi[w[i + 3]]) {   // a component of a mask
                if (len != 5 || w[i + 4] >= bound || cval[w[i + 4]] < 0) FAIL("an access chain into a subgroup mask with a non-constant index");
                int k = bi[w[i + 3]] & 3; chain[w[i + 2]] = (uint8_t)(k == 2 && cval[w[i + 4]] == 0 ? 2 : 1);   // bit 0 only for eq / le / ge
                i += len; continue;   // dropped: its loads become constants
            }
            if (op == OpLoad && len >= 4 && w[i + 3] < bound && (bi[w[i + 3]] || chain[w[i + 3]])) {
                uint32_t v = chain[w[i + 3]] ? (chain[w[i + 3]] == 2 ? c1 : c0) : (bi[w[i + 3]] & 4) ? ((bi[w[i + 3]] & 3) == 2 ? cv1 : cv0) : ((bi[w[i + 3]] & 3) == 2 ? c1 : c0);
                uint32_t x[4] = {4u << 16 | OpCopyObject, w[i + 1], w[i + 2], v}; if (!put_n(&o, x, 4)) FAIL("out of memory");
                i += len; *changed = 1; continue;
            }
            if (op >= OpGNUElect && op <= OpGNUShuffleDown) {
                uint32_t rt = w[i + 1], r = w[i + 2], v;
                switch (op) {
                case OpGNUElect: case OpGNUAllEqual: v = ctrue; break;
                case OpGNUAll: case OpGNUAny: case OpGNUBroadcast: case OpGNUBroadcastFirst: case OpGNUShuffle: case OpGNUShuffleXor: case OpGNUShuffleUp: case OpGNUShuffleDown:
                    if (len < 5) FAIL("short subgroup instruction %u", op);
                    v = w[i + 4]; break;
                case OpGNUBallot: {
                    if (len < 5 || rt != t_v4u) FAIL("a ballot of an unexpected type");
                    uint32_t tmp = nb++;
                    uint32_t x[] = {6u << 16 | OpSelect, t_u32, tmp, w[i + 4], c1, c0, 7u << 16 | OpCompositeConstruct, t_v4u, r, tmp, c0, c0, c0};
                    if (!put_n(&o, x, sizeof x / 4)) FAIL("out of memory");
                    i += len; *changed = 1; continue; }
                default: FAIL("subgroup instruction %u not rewritten", op);
                }
                uint32_t x[4] = {4u << 16 | OpCopyObject, rt, r, v}; if (!put_n(&o, x, 4)) FAIL("out of memory");
                i += len; *changed = 1; continue;
            }
        }
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(bi); free(chain); free(cval);
    *out_nw = o.n; return o.w;
fail:
    free(bi); free(chain); free(cval); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_gs_claim: a geometry shader that writes memory, made to write it once per primitive. The Adreno 840 runs a geometry shader several times for each primitive (three
// times for a triangle in and three vertices out, counted with an atomic add per gl_PrimitiveIDIn), each run executing the whole body: whatever the shader writes to memory
// is written that many times. Donkey Kong Bananza's terrain culling shader 5d537f7630ec3671 added each surviving triangle 3 times to its chunk's indirect draw record and wrote
// its indices 3 times, past the chunk's index buffer into the next chunk's: black holes in the cave walls. Vulkan says nothing of how many times a geometry shader runs, so the
// module claims its primitive first: one word per primitive in a storage buffer the replay binds at set 0 binding `binding` (VKA_GS_CLAIM_BINDING, zeroed for each draw), set by an atomic exchange
// at gl_PrimitiveIDIn; only the run that finds it 0 writes memory. Every store and copy into Uniform / StorageBuffer / PhysicalStorageBuffer / Image memory, image write and
// atomic is put under that condition (its block split around it); the other runs see an atomic's result as the memory's value (a compare-exchange its comparator, so a
// compare-exchange loop ends). What the shader emits is left alone: every run emits as before. Returns the count of memory writes (0: nothing to do, *out NULL), -1 with err
// on failure; with out and a count above 0, the rewritten module (malloc'd, *out_nw words)
enum { OpUndef = 1, OpExecutionMode = 16, OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypeForwardPointer = 39,
       OpFunctionEnd = 56, OpFunctionParameter = 55, OpImageTexelPointer = 60, OpStore = 62, OpCopyMemory = 63, OpCopyMemorySized = 64, OpPtrAccessChain = 67,
       OpInBoundsPtrAccessChain = 70, OpImageWrite = 99, OpConvertUToPtr = 120, OpIEqual = 170, OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248,
       OpBranch = 249, OpBranchConditional = 250, OpSwitch = 251, OpKill = 252, OpReturn = 253, OpReturnValue = 254, OpUnreachable = 255, OpTerminateInvocation = 4416,
       OpAtomicStore = 228, OpAtomicExchange = 229, OpAtomicCompareExchange = 230, OpAtomicCompareExchangeWeak = 231, OpAtomicXor = 242,
       OpAtomicFMinEXT = 5614, OpAtomicFMaxEXT = 5615, OpAtomicFAddEXT = 6035, OpDecorationGroup = 73, OpGroupDecorate = 74, OpGroupMemberDecorate = 75 };
enum { SCUniform = 2, SCPrivate = 6, SCImage = 11, SCStorageBuffer = 12, SCPhysicalStorageBuffer = 5349, DecBufferBlock = 3, DecArrayStride = 6, DecOffset = 35,
       DecBinding = 33, DecDescriptorSet = 34, BIPrimitiveId = 7 };
static int sc_mem(uint32_t sc) { return sc == SCUniform || sc == SCImage || sc == SCStorageBuffer || sc == SCPhysicalStorageBuffer; }

// A single GLCompute entry point whose only block immediately returns.
int vka_spv_compute_empty(const uint32_t *w, size_t nw) {
    enum { OpNop = 0, OpLine = 8, OpNoLine = 317, ModelCompute = 5 };
    if (nw < 5 || w[0] != 0x07230203) return 0;
    uint32_t entry = 0;
    unsigned body = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        if (!len || len > nw - i) return 0;
        if (op == OpEntryPoint) {
            if (entry || body || len < 4 || w[i + 1] != ModelCompute || !w[i + 2] || w[i + 2] >= w[3]) return 0;
            entry = w[i + 2];
        } else if (op == OpFunction) {
            if (body || !entry || len != 5 || w[i + 2] != entry) return 0;
            body = 1;
        } else if ((op == OpLine && len == 4) || ((op == OpNoLine || op == OpNop) && len == 1)) {
            // Debug locations and padding do not execute.
        } else if (body) {
            if (body == 1 && op == OpLabel && len == 2) body++;
            else if (body == 2 && op == OpReturn && len == 1) body++;
            else if (body == 3 && op == OpFunctionEnd && len == 1) body++;
            else return 0;
        }
        i += len;
    }
    return body == 4;
}

static int is_term(uint32_t op) { return op == OpBranch || op == OpBranchConditional || op == OpSwitch || op == OpKill || op == OpReturn || op == OpReturnValue || op == OpUnreachable || op == OpTerminateInvocation; }
static int is_annot(uint32_t op) { return op == OpDecorate || op == OpMemberDecorate || op == OpDecorationGroup || op == OpGroupDecorate || op == OpGroupMemberDecorate || op == OpDecorateId || op == OpDecorateString || op == OpMemberDecorateString; }
// One pass of the rewrite, run twice: the first records in rec where each split block of the input ends, the second gives that to the phis (last) that name such a block
// as their parent (the new ids are the same in both passes)
static int claim_pass(const uint32_t *w, size_t nw, uint32_t binding, const uint32_t *last, uint32_t *rec, vec_t *o, int *found, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t bound = w[3], nb = bound;
    // From SPIR-V 1.4 (a module vka_spv_no_int64 moved to 1.5) the claim buffer is a Block in the StorageBuffer class (BufferBlock is gone) and the entry point lists it and the
    // guard variable (every global it uses); before, a BufferBlock in the Uniform class
    const int v14 = w[1] >= 0x10400; const uint32_t scb = v14 ? SCStorageBuffer : SCUniform, blk = v14 ? 2u /* Block */ : DecBufferBlock;
    uint32_t *psc = calloc(bound, 4), *ty = calloc(bound, 4);   // psc[pointer type]: storage class + 1; ty[id]: the type of a pointer-valued id
    if (!psc || !ty) FAIL("out of memory");
    uint32_t t_bool = 0, t_u32 = 0, t_i32 = 0, p_in_i32 = 0, p_priv_bool = 0, p_uni_u32 = 0, main_fn = 0, prim_var = 0;
    size_t first_fn = nw, first_annot = nw, ep_at = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if ((op == OpTypePointer || op == OpTypeForwardPointer) && len >= 3 && w[i + 1] < bound) psc[w[i + 1]] = w[i + 2] + 1;
        if (op == OpTypePointer && len >= 4) {
            if (w[i + 2] == SCInput && w[i + 3] && w[i + 3] == t_i32) p_in_i32 = w[i + 1];
            if (w[i + 2] == SCPrivate && w[i + 3] && w[i + 3] == t_bool) p_priv_bool = w[i + 1];
            if (w[i + 2] == scb && w[i + 3] && w[i + 3] == t_u32) p_uni_u32 = w[i + 1];
        }
        else if ((op == OpVariable || op == OpAccessChain || op == OpInBoundsAccessChain || op == OpPtrAccessChain || op == OpInBoundsPtrAccessChain || op == OpConvertUToPtr ||
                  op == OpBitcast || op == OpCopyObject || op == OpImageTexelPointer || op == OpFunctionParameter) && len >= 3 && w[i + 2] < bound) ty[w[i + 2]] = w[i + 1];
        if (op == OpTypeBool) t_bool = w[i + 1];
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) { if (w[i + 3]) t_i32 = w[i + 1]; else t_u32 = w[i + 1]; }
        else if (op == OpEntryPoint && len >= 3) { if (main_fn) FAIL("more than one entry point"); main_fn = w[i + 2]; ep_at = i; }
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BIPrimitiveId) prim_var = w[i + 1];
        else if (op == OpExecutionMode && len >= 4 && w[i + 2] == 0 && w[i + 3] > 1) FAIL("%u invocations a primitive: they would share its claim", w[i + 3]);   // Invocations
        if (is_annot(op) && first_annot == nw) first_annot = i;
        if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    if (!main_fn || first_fn == nw || !t_u32) FAIL("no entry point, function or 32-bit unsigned type");
    if (first_annot > first_fn) first_annot = first_fn;
    if (prim_var && (!p_in_i32 || ty[prim_var] != p_in_i32)) FAIL("a PrimitiveId input that is not a 32-bit int");
    // New ids: types missing, the claim buffer's types and variable, the constants, the guard variable
    uint32_t mk_bool = t_bool ? 0 : nb++, mk_i32 = t_i32 ? 0 : nb++; if (!t_bool) t_bool = mk_bool; if (!t_i32) t_i32 = mk_i32;
    uint32_t mk_pin = p_in_i32 && !mk_i32 ? 0 : nb++, mk_ppb = p_priv_bool && !mk_bool ? 0 : nb++, mk_pu = p_uni_u32 ? 0 : nb++;
    if (mk_pin) p_in_i32 = mk_pin; if (mk_ppb) p_priv_bool = mk_ppb; if (mk_pu) p_uni_u32 = mk_pu;
    uint32_t mk_prim = prim_var ? 0 : nb++; if (!prim_var) prim_var = mk_prim;
    uint32_t rta = nb++, st = nb++, pst = nb++, cvar = nb++, c0 = nb++, c1 = nb++, gvar = nb++;
    if (!put_n(o, w, 5)) FAIL("out of memory");
    uint32_t cur = 0, cur_orig = 0; int in_fn = 0, in_main_entry = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == ep_at) {   // the PrimitiveId input joins the interface, and from 1.4 the claim buffer and the guard
            size_t at = o->n;
            if (!put_n(o, in, len) || (mk_prim && !put(o, prim_var)) || (v14 && (!put(o, cvar) || !put(o, gvar)))) FAIL("out of memory");
            o->w[at] = (uint32_t)(o->n - at) << 16 | OpEntryPoint; i += len; continue;
        }
        if (i == first_annot) {
            uint32_t x[] = {4u << 16 | OpDecorate, rta, DecArrayStride, 4, 3u << 16 | OpDecorate, st, blk, 5u << 16 | OpMemberDecorate, st, 0, DecOffset, 0,
                            4u << 16 | OpDecorate, cvar, DecDescriptorSet, 0, 4u << 16 | OpDecorate, cvar, DecBinding, binding};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
            if (mk_prim) { uint32_t y[] = {4u << 16 | OpDecorate, mk_prim, DecBuiltIn, BIPrimitiveId}; if (!put_n(o, y, 4)) FAIL("out of memory"); }
        }
        if (i == first_fn) {
            if (mk_bool) { uint32_t x[] = {2u << 16 | OpTypeBool, mk_bool}; if (!put_n(o, x, 2)) FAIL("out of memory"); }
            if (mk_i32) { uint32_t x[] = {4u << 16 | OpTypeInt, mk_i32, 32, 1}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            if (mk_pin) { uint32_t x[] = {4u << 16 | OpTypePointer, mk_pin, SCInput, t_i32}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            if (mk_ppb) { uint32_t x[] = {4u << 16 | OpTypePointer, mk_ppb, SCPrivate, t_bool}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            if (mk_pu) { uint32_t x[] = {4u << 16 | OpTypePointer, mk_pu, scb, t_u32}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            if (mk_prim) { uint32_t x[] = {4u << 16 | OpVariable, p_in_i32, mk_prim, SCInput}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            uint32_t x[] = {3u << 16 | OpTypeRuntimeArray, rta, t_u32, 3u << 16 | OpTypeStruct, st, rta, 4u << 16 | OpTypePointer, pst, scb, st,
                            4u << 16 | OpVariable, pst, cvar, scb, 4u << 16 | OpConstant, t_u32, c0, 0, 4u << 16 | OpConstant, t_u32, c1, 1,
                            4u << 16 | OpVariable, p_priv_bool, gvar, SCPrivate};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
        }
        if (op == OpFunction) { in_fn = 1; in_main_entry = w[i + 2] == main_fn ? 1 : 0; }
        else if (op == OpFunctionEnd) in_fn = 0;
        if (op == OpLabel) { cur = cur_orig = w[i + 1]; if (!put_n(o, in, len)) FAIL("out of memory"); i += len; continue; }
        if (in_main_entry == 1 && op != OpVariable && cur) {   // the claim, after the entry block's variables
            uint32_t pid = nb++, ptr = nb++, old = nb++, first = nb++;
            uint32_t x[] = {4u << 16 | OpLoad, t_i32, pid, prim_var, 6u << 16 | OpAccessChain, p_uni_u32, ptr, cvar, c0, pid,
                            7u << 16 | OpAtomicExchange, t_u32, old, ptr, c1, c0, c1, 5u << 16 | OpIEqual, t_bool, first, old, c0, 3u << 16 | OpStore, gvar, first};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
            in_main_entry = 2;
        }
        if (op == OpPhi && last) {   // a parent block that was split ends in its last piece
            if (!put_n(o, in, 3)) FAIL("out of memory");
            for (uint32_t k = 3; k + 1 < len; k += 2) { uint32_t par = in[k + 1]; if (!put(o, in[k]) || !put(o, par < bound && last[par] ? last[par] : par)) FAIL("out of memory"); }
            i += len; continue;
        }
        #define SC(id) ((id) < bound && ty[id] < bound && psc[ty[id]] ? psc[ty[id]] - 1 : 0u)
        int drop = 0, atomic = 0;
        if (in_fn && (op == OpStore || op == OpCopyMemory || op == OpCopyMemorySized || op == OpAtomicStore) && len >= 2 && sc_mem(SC(in[1]))) drop = 1;
        else if (in_fn && op == OpImageWrite) drop = 1;
        else if (in_fn && ((op >= OpAtomicExchange && op <= OpAtomicXor) || op == OpAtomicFMinEXT || op == OpAtomicFMaxEXT || op == OpAtomicFAddEXT) && len >= 4 && sc_mem(SC(in[3]))) atomic = 1;
        if (drop || atomic) {
            (*found)++;
            for (size_t j = i; j < nw;) { uint32_t oj = w[j] & 0xffff; if (oj == OpLoopMerge) FAIL("a memory write in a loop header block"); if (is_term(oj)) break; j += w[j] >> 16; }
            uint32_t g = nb++, a = nb++, l = nb++, fb = 0;
            if (atomic) {
                uint32_t sc = SC(in[3]);
                if ((op == OpAtomicCompareExchange || op == OpAtomicCompareExchangeWeak) && len >= 9) fb = in[8];
                else { fb = nb++;
                    if (sc == SCImage) { uint32_t x[] = {3u << 16 | OpUndef, in[1], fb}; if (!put_n(o, x, 3)) FAIL("out of memory"); }
                    else if (sc == SCPhysicalStorageBuffer) { uint32_t x[] = {6u << 16 | OpLoad, in[1], fb, in[3], 2, 4}; if (!put_n(o, x, 6)) FAIL("out of memory"); }   // Aligned 4
                    else { uint32_t x[] = {4u << 16 | OpLoad, in[1], fb, in[3]}; if (!put_n(o, x, 4)) FAIL("out of memory"); } }
            }
            uint32_t x[] = {4u << 16 | OpLoad, t_bool, g, gvar, 3u << 16 | OpSelectionMerge, l, 0, 4u << 16 | OpBranchConditional, g, a, l, 2u << 16 | OpLabel, a};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
            if (atomic) { uint32_t r = in[2]; if (!put(o, in[0]) || !put(o, in[1]) || !put(o, nb) || !put_n(o, in + 3, len - 3)) FAIL("out of memory");
                uint32_t ra = nb++, y[] = {2u << 16 | OpBranch, l, 2u << 16 | OpLabel, l, 7u << 16 | OpPhi, in[1], r, ra, a, fb, cur};
                if (!put_n(o, y, sizeof y / 4)) FAIL("out of memory"); }
            else { if (!put_n(o, in, len)) FAIL("out of memory"); uint32_t y[] = {2u << 16 | OpBranch, l, 2u << 16 | OpLabel, l}; if (!put_n(o, y, 4)) FAIL("out of memory"); }
            cur = l; if (rec && cur_orig < bound) rec[cur_orig] = l;
            i += len; continue;
        }
        #undef SC
        if (!put_n(o, in, len)) FAIL("out of memory");
        i += len;
    }
    o->w[3] = nb;
    free(psc); free(ty);
    return 0;
fail:
    free(psc); free(ty);
    return -1;
#undef FAIL
}
int vka_spv_gs_claim(const uint32_t *w, size_t nw, uint32_t binding, uint32_t **out, size_t *out_nw, char *err, size_t errn) {
    if (out) *out = NULL;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return -1; }
    uint32_t *rec = calloc(w[3], 4); vec_t o = {0}; int found = 0;
    if (!rec) { snprintf(err, errn, "out of memory"); return -1; }
    if (claim_pass(w, nw, binding, NULL, rec, &o, &found, err, errn)) { free(rec); free(o.w); return -1; }
    if (found && out) {
        free(o.w); o = (vec_t){0}; int f2 = 0;
        if (claim_pass(w, nw, binding, rec, NULL, &o, &f2, err, errn)) { free(rec); free(o.w); return -1; }
        *out = o.w; *out_nw = o.n; o.w = NULL;
    }
    free(rec); free(o.w);
    return found;
}

// vka_spv_fout_retype: float colour outputs drawn into integer targets. On Maxwell / Ampere a colour output is a 32-bit register per component and the target's format decides
// how its bits are read: a pixel shader the translator types as float (its outputs computed with float instructions, or moved through float registers) still writes the bits
// it holds into a UINT / SINT target. Vulkan leaves a float output to an integer attachment undefined, and which outputs meet integer attachments is the pipeline's, not
// something the shader's code tells (the library's MOD_UINT / MOD_UINT_MIXED guesses are no longer built or taken). So for a pipeline where a float output meets an integer attachment, the module's
// Output variables at those locations (a float or a float vector) become the unsigned / signed integer type of as many components, each store into one (whole, or a component
// through an access chain) stores the OpBitcast of its value, and each load of one is bit-cast back. The bits reach the target unchanged, as on the Switch.
// Mario Kart World's fragment dcb0504c844f1ecc (DrivePassShaderDefault, paired with task-less mesh programs: by their shape ShadingRateWrite) writes its UINT target 0 this way
enum { SCOutput = 3 };
uint32_t *vka_spv_fout_retype(const uint32_t *w, size_t nw, uint32_t umask, uint32_t smask, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *cls = NULL, *loc = NULL, *ty = NULL; vec_t o = {0};   // cls[id]: 1 uint / 2 int, bit 4 the whole variable (else a component chain); ty: for each float type id its components (1..4), 0 none
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if ((umask | smask) == 0 || (umask & smask)) { snprintf(err, errn, "no output, or an output both uint and int"); return NULL; }
    if (!(cls = calloc(bound, 4)) || !(loc = calloc(bound, 4)) || !(ty = calloc(bound, 4))) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, t_int[2] = {0}, t_ivec[2][5] = {{0}}, p_out_int[2][5] = {{0}};   // [uint/int][components]; the existing types
    uint32_t *ptee = calloc(bound, 4); if (!ptee) FAIL("out of memory");                // Output pointer type → its pointee
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { free(ptee); FAIL("bad instruction at word %zu", i); }
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound) loc[w[i + 1]] = w[i + 3];
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; }
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) t_int[w[i + 3] ? 1 : 0] = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 3] >= 2 && w[i + 3] <= 4 && w[i + 1] < bound) {
            if (w[i + 2] == t_f32 && t_f32) ty[w[i + 1]] = w[i + 3];
            for (int c = 0; c < 2; c++) if (w[i + 2] == t_int[c] && t_int[c]) t_ivec[c][w[i + 3]] = w[i + 1];
        }
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCOutput && w[i + 1] < bound) {
            ptee[w[i + 1]] = w[i + 3];
            for (int c = 0; c < 2; c++) { if (w[i + 3] == t_int[c] && t_int[c]) p_out_int[c][1] = w[i + 1]; for (int n = 2; n <= 4; n++) if (w[i + 3] == t_ivec[c][n] && t_ivec[c][n]) p_out_int[c][n] = w[i + 1]; }
        }
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    for (int c = 0; c < 2; c++) t_ivec[c][1] = t_int[c];
    // The output variables to retype: Location in a mask, a pointer to a float or float vector
    uint32_t moved[32], mcomp[32]; int nmoved = 0; uint32_t found = 0, need[2] = {0};   // need[c]: bit n = the integer type of n components (and its pointers) is used
    for (size_t i = 5; i < first_fn;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpVariable && len >= 4 && w[i + 3] == SCOutput && w[i + 1] < bound && w[i + 2] < bound) {
            uint32_t id = w[i + 2], l = loc[id], pt = ptee[w[i + 1]], n = pt < bound ? ty[pt] : 0;
            if (l < 32 && ((umask | smask) >> l & 1)) {
                if (!n) { free(ptee); FAIL("output %u is not a float or float vector", l); }
                if (len > 4) { free(ptee); FAIL("output %u has an initializer", l); }   // (the translator emits none; re-emitted without it, unwritten components would change)
                if (nmoved == 32) { free(ptee); FAIL("too many outputs"); }
                int c = umask >> l & 1 ? 0 : 1;
                cls[id] = (uint32_t)(c + 1) | 16; mcomp[nmoved] = n; moved[nmoved++] = id;
                found |= 1u << l; need[c] |= 1u << n | 2u;   // (the scalar for component chains)
            }
        }
        i += len;
    }
    free(ptee);
    if (found != (umask | smask)) FAIL("outputs %#x are not float Output variables", (umask | smask) & ~found);
    // New ids for the types the module lacks
    uint32_t nb = bound, mk_t[2][5] = {{0}}, mk_p[2][5] = {{0}};
    for (int c = 0; c < 2; c++) for (int n = 1; n <= 4; n++) if (need[c] >> n & 1) {
        if (!t_ivec[c][n]) t_ivec[c][n] = mk_t[c][n] = nb++;
        if (!p_out_int[c][n]) p_out_int[c][n] = mk_p[c][n] = nb++;
    }
    if ((need[0] && !t_ivec[0][1]) || (need[1] && !t_ivec[1][1])) FAIL("no scalar type");
    // Pass 2: copy, retyping (the new types and the moved variables go right before the first function, as in vka_spv_vin_retype)
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            for (int c = 0; c < 2; c++) {
                if (mk_t[c][1]) { uint32_t x[4] = {4u << 16 | OpTypeInt, mk_t[c][1], 32, (uint32_t)c}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                for (int n = 2; n <= 4; n++) if (mk_t[c][n]) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_t[c][n], t_ivec[c][1], (uint32_t)n}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                for (int n = 1; n <= 4; n++) if (mk_p[c][n]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_p[c][n], SCOutput, t_ivec[c][n]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int k = 0; k < nmoved; k++) { uint32_t x[4] = {4u << 16 | OpVariable, p_out_int[(cls[moved[k]] & 3) - 1][mcomp[k]], moved[k], SCOutput}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
        }
        if (op == OpVariable && len >= 4 && w[i + 2] < bound && cls[w[i + 2]] && i < first_fn) { i += len; continue; }   // re-emitted above
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            int c = (cls[w[i + 3]] & 3) - 1; uint32_t r = w[i + 2];
            if (r >= bound) FAIL("bad id");
            if (len != 5 || !(cls[w[i + 3]] & 16)) FAIL("an access chain of %u indexes into a retyped output", len - 4);
            cls[r] = (uint32_t)(c + 1);   // a component: pointer to the integer scalar
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = p_out_int[c][1];
            i += len; continue;
        }
        if (op == OpStore && len >= 3 && w[i + 1] < bound && cls[w[i + 1]]) {
            uint32_t p = w[i + 1], c = (cls[p] & 3) - 1, n = 1;
            if (cls[p] & 16) { for (int k = 0; k < nmoved; k++) if (moved[k] == p) n = mcomp[k]; }
            uint32_t tmp = nb++;
            uint32_t x[4] = {4u << 16 | OpBitcast, t_ivec[c][n], tmp, w[i + 2]}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 2] = tmp;
            i += len; continue;
        }
        if (op == OpLoad && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            uint32_t p = w[i + 3], c = (cls[p] & 3) - 1, n = 1, ft = w[i + 1], r = w[i + 2], tmp = nb++;
            if (cls[p] & 16) { for (int k = 0; k < nmoved; k++) if (moved[k] == p) n = mcomp[k]; }
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = t_ivec[c][n]; o.w[o.n - len + 2] = tmp;
            uint32_t x[4] = {4u << 16 | OpBitcast, ft, r, tmp}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            i += len; continue;
        }
        if (op != OpName && op != OpMemberName && op != OpEntryPoint && op != OpDecorate && op != OpMemberDecorate && op != OpDecorateId && op != OpDecorateString && op != OpMemberDecorateString
            && i >= first_fn)
            for (uint32_t k = 1; k < len; k++) if (!(op == OpExtInst && k == 4) && w[i + k] < bound && cls[w[i + k]]) FAIL("opcode %u uses a retyped output (id %u)", op, w[i + k]);
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(cls); free(loc); free(ty);
    *out_nw = o.n; return o.w;
fail:
    free(cls); free(loc); free(ty); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_fout_scale: a pixel shader's colour output at location 0 multiplied by k in its first three components (alpha kept), each store (whole, or a component through an
// access chain with a constant index) storing the product. A diagnosis and workaround switch (DM_VK_FS_SCALE), not a translation fix: Ocarina of Time's static room geometry
// (792f87d4fb3b972d) and its probe capture (5490496d71e49df2) come out about 3,000x brighter than Link and the props on the PowerVR
enum { OpFMul = 133 };
uint32_t *vka_spv_fout_scale(const uint32_t *w, size_t nw, float k, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *loc = NULL, *cval = NULL, *comp = NULL; vec_t o = {0};
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3], t_f32 = 0, t_v4 = 0, v_out = 0, out_pt = 0; size_t first_fn = nw;
    if (!(loc = calloc(bound, 4)) || !(cval = calloc(bound, 4)) || !(comp = calloc(bound, 4))) FAIL("out of memory");
    uint32_t *ptee = calloc(bound, 4); if (!ptee) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) { loc[i] = ~0u; cval[i] = ~0u; comp[i] = ~0u; }
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { free(ptee); FAIL("bad instruction at word %zu", i); }
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound) loc[w[i + 1]] = w[i + 3];
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32) t_f32 = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && t_f32 && w[i + 2] == t_f32 && w[i + 3] == 4) t_v4 = w[i + 1];
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCOutput && w[i + 1] < bound) ptee[w[i + 1]] = w[i + 3];
        else if (op == OpConstant && len == 4 && w[i + 2] < bound) cval[w[i + 2]] = w[i + 3];
        else if (op == OpVariable && len >= 4 && w[i + 3] == SCOutput && w[i + 2] < bound && w[i + 1] < bound && loc[w[i + 2]] == 0 && i < first_fn) { v_out = w[i + 2]; out_pt = ptee[w[i + 1]]; }
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    free(ptee);
    if (!v_out || !t_f32) FAIL("no float colour output at location 0");
    if (out_pt != t_v4 && out_pt != t_f32) FAIL("output 0 is not a float or vec4");
    uint32_t nb = bound, c_k = nb++, c_one = nb++, c_vec = out_pt == t_v4 ? nb++ : 0, kb; memcpy(&kb, &k, 4);
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    int stores = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            uint32_t a[4] = {4u << 16 | OpConstant, t_f32, c_k, kb}, b[4] = {4u << 16 | OpConstant, t_f32, c_one, 0x3f800000u};
            if (!put_n(&o, a, 4) || !put_n(&o, b, 4)) FAIL("out of memory");
            if (c_vec) { uint32_t c[7] = {7u << 16 | OpConstantComposite, t_v4, c_vec, c_k, c_k, c_k, c_one}; if (!put_n(&o, c, 7)) FAIL("out of memory"); }
        }
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len == 5 && w[i + 3] == v_out && w[i + 2] < bound && w[i + 4] < bound) comp[w[i + 2]] = cval[w[i + 4]];
        if (op == OpStore && len >= 3 && w[i + 1] < bound && (w[i + 1] == v_out || comp[w[i + 1]] < 3)) {
            uint32_t tmp = nb++, x[5] = {5u << 16 | OpFMul, w[i + 1] == v_out ? out_pt : t_f32, tmp, w[i + 2], w[i + 1] == v_out ? (c_vec ? c_vec : c_k) : c_k};
            if (!put_n(&o, x, 5) || !put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 2] = tmp; stores++;
            i += len; continue;
        }
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    if (!stores) FAIL("no store to output 0");
    o.w[3] = nb;
    free(loc); free(cval); free(comp);
    *out_nw = o.n; return o.w;
fail:
    free(loc); free(cval); free(comp); free(o.w);
    return NULL;
#undef FAIL
}
// vka_spv_front_flip: every load of the FrontFacing built-in followed by an instruction that takes the load's place: front = 1 its negation (OpLogicalNot), front = 2
// always true (OpLogicalEqual of the load with itself). A workaround (DM_VK_FRONT_FLIP, vka_shader.c): on the Pixel 10 Pro XL's PowerVR, Echoes of Wisdom's two-sided
// plant shader 18f502fa68a85a3a turned its normals away from the light for the faces back culling keeps and lit the plants white; its face sign forced to front drew them
// green and lit, its gl_FrontFacing negated did not (2026-11-10)
enum { OpLogicalEqual = 164, OpLogicalNot = 168, BIFrontFacing = 17 };
uint32_t *vka_spv_front_flip(const uint32_t *w, size_t nw, int front, size_t *out_nw) {
    if (nw < 5 || w[0] != 0x07230203) return NULL;
    uint32_t ff = 0, nb = w[3]; vec_t o = {0};
    for (size_t i = 5; i < nw;) { uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (!len || i + len > nw) return NULL;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BIFrontFacing) ff = w[i + 1];
        i += len; }
    if (!ff || !put_n(&o, w, 5)) return NULL;
    int loads = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpLoad && len >= 4 && w[i + 3] == ff) {
            uint32_t tmp = nb++, x[9] = {4u << 16 | OpLoad, w[i + 1], tmp, ff, front == 2 ? 5u << 16 | OpLogicalEqual : 4u << 16 | OpLogicalNot, w[i + 1], w[i + 2], tmp, tmp};
            if (!put_n(&o, x, front == 2 ? 9 : 8)) { free(o.w); return NULL; }
            loads++;
        } else if (!put_n(&o, w + i, len)) { free(o.w); return NULL; }
        i += len;
    }
    if (!loads) { free(o.w); return NULL; }
    o.w[3] = nb; *out_nw = o.n; return o.w;
}
// vka_spv_dual_source: dual-source blending. NVN, as Maxwell, takes a pixel shader's output 1 as target 0's second blend source when target 0 blends with a SRC1 factor; the
// translator declares it an ordinary output at Location 1, and Vulkan reads the second source only from Location 0 Index 1. So for such a pipeline, a shader whose colour
// outputs are exactly locations 0 and 1 gets output 1 at Location 0 with Index 1 (the body is unchanged). The library built this module (MOD_DUAL) only for the shaders a
// profile listed (dual_want.tsv), which were never all of them; made here for any shader it applies to, it costs the library nothing (a quarter of Mario Kart World's library
// if built for every such shader)
enum { DecIndex = 32 };
uint32_t *vka_spv_dual_source(const uint32_t *w, size_t nw, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *loc = NULL; uint8_t *out = NULL; vec_t o = {0};
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if (!(loc = calloc(bound, 4)) || !(out = calloc(bound, 1))) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound) loc[w[i + 1]] = w[i + 3];
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecIndex && w[i + 1] < bound && w[i + 3]) FAIL("an output already has Index %u", w[i + 3]);
        else if (op == OpVariable && len >= 4 && w[i + 3] == SCOutput && w[i + 2] < bound && first_fn == nw) out[w[i + 2]] = 1;
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    uint32_t one = 0, seen = 0;   // seen: bit l = an Output variable at Location l (built-ins have none)
    for (uint32_t id = 0; id < bound; id++) if (out[id] && loc[id] != ~0u) {
        if (loc[id] >= 32 || (seen >> loc[id] & 1)) FAIL("output location %u", loc[id]);
        seen |= 1u << loc[id]; if (loc[id] == 1) one = id;
    }
    if (seen != 3) FAIL("colour outputs %#x, not exactly locations 0 and 1", seen);
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!put_n(&o, w + i, len)) FAIL("out of memory");
        if (op == OpDecorate && len >= 4 && w[i + 1] == one && w[i + 2] == DecLocation) {
            o.w[o.n - 1] = 0;
            uint32_t x[4] = {4u << 16 | OpDecorate, one, DecIndex, 1}; if (!put_n(&o, x, 4)) FAIL("out of memory");
        }
        i += len;
    }
    free(loc); free(out);
    *out_nw = o.n; return o.w;
fail:
    free(loc); free(out); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_spec_freeze: Qualcomm's Adreno 840 driver (Vulkan 1.4, driver 2150932524) reads SubgroupLocalInvocationId as 0 in every invocation of a compute or mesh shader
// whose module has a specialization constant (any SpecId, used or not, with or without VkSpecializationInfo), and the subgroup masks derived from it (Eq/Ge/Gt/Le/Lt) as
// those of lane 0; the subgroup operations themselves (shuffle, ballot, scans) still use the real lanes, and pixel shaders are not affected. Such a module with its
// specialization constants made plain constants reads its lanes right: SpecId spec_id takes value (a bool one: nonzero is true), the others keep their defaults, and the SpecId
// decorations are dropped. A malloc'd copy (*out_nw words); NULL when the module reads no lane built-in or has no SpecId (nothing to do), or has a specialization constant
// composite or operation (not folded here)
uint32_t *vka_spv_spec_freeze(const uint32_t *w, size_t nw, uint32_t spec_id, uint32_t value, size_t *out_nw) {
    if (nw < 5 || w[0] != 0x07230203) return NULL;
    enum { MAXSPEC = 16 }; uint32_t sid[MAXSPEC], sval[MAXSPEC]; int ns = 0, lane = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) return NULL;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecSpecId) { if (ns == MAXSPEC) return NULL; sid[ns] = w[i + 1]; sval[ns++] = w[i + 3]; }
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && (w[i + 3] == BISubgroupLocalInvocationId || (w[i + 3] >= BIEq && w[i + 3] <= BILt))) lane = 1;
        else if (op == OpSpecConstantComposite || op == OpSpecConstantOp) return NULL;
        i += len;
    }
    if (!lane || !ns) return NULL;
    uint32_t *o = malloc(nw * 4); if (!o) return NULL;
    size_t n = 0; memcpy(o, w, 5 * 4); n = 5;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecSpecId) { i += len; continue; }
        memcpy(o + n, w + i, len * 4);
        if ((op == OpSpecConstantTrue || op == OpSpecConstantFalse || op == OpSpecConstant) && len >= 3) {
            int k = 0; while (k < ns && sid[k] != w[i + 2]) k++;
            int mine = k < ns && sval[k] == spec_id;
            if (op == OpSpecConstant) { o[n] = len << 16 | OpConstant; if (mine && len == 4) o[n + 3] = value; }
            else o[n] = len << 16 | (mine ? (value ? OpConstantTrue : OpConstantFalse) : op == OpSpecConstantTrue ? OpConstantTrue : OpConstantFalse);
        }
        n += len; i += len;
    }
    *out_nw = n; return o;
}

// vka_spv_img_retype: shader images and textures the translator types as float, bound to textures of an integer format. On Maxwell / Ampere a formatted surface access
// (SULD.P / SUST.P) and a texture fetch move 32-bit registers, and the bound texture's format decides how their bits are read and written: a float typed shader that packs RGB9E5
// or R11G11B10 texels into integer bits and stores them through an R32_UINT texture view writes those bits (Ocarina of Time's agl_ndsr_vr_light compute shader a335c1db6270c355),
// and one that samples an R16G16_UINT, R32_UINT or RGBA8_UINT view gets the integers in its registers. The translator knows an image's format and a texture's class only from
// the shader facts, and without them (no PC pairing) it declares every formatted image a float image of unknown format and every texture a float texture. Vulkan leaves another
// class than the view's undefined, and a float view of the same size in its place (vka_tex.c class_twin) converts: an R16G16 or R8G8B8A8 one as floats or normalized values,
// and even an R32 float view may flush the bits that make a denormal or NaN. So for a pipeline that binds integer textures there, the module's UniformConstant image and
// sampled image variables at set 0 bindings base + n (n in umask / smask) become images of uint / int sampled type, each read, fetch, sample or gather is bit-cast back to
// the float vector the body expects and each texel written is the bit-cast of its float vector: the bits pass unchanged, as on the Switch. Taken: non-arrayed bindings of an
// unknown-format float storage image, a float sampled image or a combined float image and sampler (not a depth image); any other use of them (a depth comparison, a sparse
// read, an atomic through a texel pointer, a copy, a call argument) refuses the module
enum { OpConstantNull = 46, OpTypeImage = 25, OpTypeSampledImage = 27, OpSampledImage = 86, OpImageSampleImplicitLod = 87, OpImageSampleExplicitLod = 88,
       OpImageSampleProjImplicitLod = 91, OpImageSampleProjExplicitLod = 92, OpImageFetch = 95, OpImageGather = 96, OpImageRead = 98, OpImage = 100,
       OpImageQuerySizeLod = 103, OpImageQuerySize = 104, OpImageQueryLod = 105, OpImageQueryLevels = 106, OpImageQuerySamples = 107, SCUniformConstant = 0 };
static int texel_read_op(uint32_t op) {   // a read whose result is the texel vector (operand 3 the image or sampled image)
    return op == OpImageSampleImplicitLod || op == OpImageSampleExplicitLod || op == OpImageSampleProjImplicitLod || op == OpImageSampleProjExplicitLod
        || op == OpImageFetch || op == OpImageGather || op == OpImageRead;
}
uint32_t *vka_spv_img_retype(const uint32_t *w, size_t nw, uint32_t base, uint64_t umask, uint64_t smask, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *cls = NULL, *bind = NULL, *set = NULL, *ty = NULL, *rt = NULL, *ptee = NULL, *si_of = NULL, *limg = NULL; vec_t o = {0};
    // cls[id]: 1 uint / 2 int (bit 4: a retyped variable, else a loaded image; bit 5: a sampled image); ty[id]: components of a float scalar / vector type; rt[id]: an id's
    // result type; si_of[id]: the image type of sampled image type id
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if ((umask | smask) == 0 || (umask & smask)) { snprintf(err, errn, "no image, or an image both uint and int"); return NULL; }
    if (!(cls = calloc(bound, 4)) || !(bind = calloc(bound, 4)) || !(set = calloc(bound, 4)) || !(ty = calloc(bound, 4)) || !(rt = calloc(bound, 4)) || !(ptee = calloc(bound, 4))
        || !(si_of = calloc(bound, 4)) || !(limg = calloc(bound, 4))) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) bind[i] = set[i] = ~0u;
    enum { MAXIMG = 16 };
    struct { uint32_t f[8]; } img[MAXIMG]; uint32_t img_id[MAXIMG]; int nimg = 0;   // every OpTypeImage: its 8 operand words after the result (sampled type .. format)
    uint32_t t_f32 = 0, t_int[2] = {0}, t_ivec[2][5] = {{0}};
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpDecorate && len >= 4 && w[i + 1] < bound) { if (w[i + 2] == DecBinding) bind[w[i + 1]] = w[i + 3]; else if (w[i + 2] == DecDescriptorSet) set[w[i + 1]] = w[i + 3]; }
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; }
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) t_int[w[i + 3] ? 1 : 0] = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 3] >= 2 && w[i + 3] <= 4 && w[i + 1] < bound) {
            if (w[i + 2] == t_f32 && t_f32) ty[w[i + 1]] = w[i + 3];
            for (int c = 0; c < 2; c++) if (w[i + 2] == t_int[c] && t_int[c]) t_ivec[c][w[i + 3]] = w[i + 1];
        }
        else if (op == OpTypeImage && len >= 9 && w[i + 1] < bound) { if (nimg == MAXIMG) FAIL("more than %d image types", MAXIMG); img_id[nimg] = w[i + 1]; memset(img[nimg].f, 0, 32); memcpy(img[nimg].f, w + i + 2, 7 * 4); nimg++; }
        else if (op == OpTypeSampledImage && len >= 3 && w[i + 1] < bound) si_of[w[i + 1]] = w[i + 2];
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCUniformConstant && w[i + 1] < bound) ptee[w[i + 1]] = w[i + 3];
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        if ((i >= first_fn || op == OpConstant || op == OpConstantComposite || op == OpConstantNull || op == OpUndef) && len >= 3 && w[i + 1] < bound && w[i + 2] < bound
            && op != OpStore && op != OpImageWrite && op != OpDecorate && op != OpName && op != OpFunction) rt[w[i + 2]] = w[i + 1];
        i += len;
    }
    for (int c = 0; c < 2; c++) t_ivec[c][1] = t_int[c];
    // The variables to retype: set 0, binding base + n of a mask, a pointer to a float, non-arrayed, unknown-format storage image (Sampled 2), a float sampled image (Sampled 1)
    // or a sampled image type of one (a combined image and sampler)
    enum { MAXV = 64 };
    uint32_t vid[MAXV], vimg[MAXV]; int nv = 0; uint64_t found = 0;
    for (size_t i = 5; i < first_fn;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpVariable && len >= 4 && w[i + 3] == SCUniformConstant && w[i + 2] < bound && w[i + 1] < bound) {
            uint32_t id = w[i + 2], b = bind[id];
            if (set[id] == 0 && b >= base && b - base < 64 && ((umask | smask) >> (b - base) & 1)) {
                uint32_t pt = ptee[w[i + 1]]; int comb = 0;
                if (pt && pt < bound && si_of[pt]) { pt = si_of[pt]; comb = 1; }
                int k = 0; while (k < nimg && img_id[k] != pt) k++;
                if (k == nimg) FAIL("binding %u is not an image (or an array of them)", b);
                const uint32_t *f = img[k].f;   // sampled type, dim, depth, arrayed, ms, sampled, format
                int storage = f[5] == 2 && f[6] == 0 && !comb, sampled = f[5] == 1 && f[2] != 1;
                if (f[0] != t_f32 || !(storage || sampled)) FAIL("binding %u is not a float storage image of unknown format or a float texture", b);
                if (nv == MAXV) FAIL("too many images");
                int c = umask >> (b - base) & 1 ? 0 : 1;
                cls[id] = (uint32_t)(c + 1) | 16 | (comb ? 32 : 0); vid[nv] = id; vimg[nv++] = (uint32_t)k;
                found |= 1ull << (b - base);
            }
        }
        i += len;
    }
    if (found != (umask | smask)) FAIL("bindings %#llx are not image or texture variables", (unsigned long long)((umask | smask) & ~found));
    // New ids: the integer scalar / vector types the module lacks, an integer twin of each image type taken (or the existing one), its sampled image type (for a texture),
    // and pointers to them
    uint32_t nb = bound, mk_t[2][5] = {{0}}, need[2] = {0};
    for (int k = 0; k < nv; k++) need[(cls[vid[k]] & 3) - 1] = 1;
    for (int c = 0; c < 2; c++) if (need[c]) for (int n = 1; n <= 4; n++) if (!t_ivec[c][n]) t_ivec[c][n] = mk_t[c][n] = nb++;
    uint32_t twin[MAXIMG][2] = {{0}}, mk_twin[MAXIMG][2] = {{0}}, ptwin[MAXIMG][2] = {{0}}, mk_ptwin[MAXIMG][2] = {{0}};
    uint32_t stwin[MAXIMG][2] = {{0}}, mk_stwin[MAXIMG][2] = {{0}}, pstwin[MAXIMG][2] = {{0}}, mk_pstwin[MAXIMG][2] = {{0}};
    for (int k = 0; k < nv; k++) {
        int c = (cls[vid[k]] & 3) - 1, m = (int)vimg[k], comb = (cls[vid[k]] & 32) != 0;
        if (!twin[m][c]) {
            for (int j = 0; j < nimg; j++) if (img[j].f[0] == t_int[c] && t_int[c] && !memcmp(img[j].f + 1, img[m].f + 1, 6 * 4)) twin[m][c] = img_id[j];
            if (!twin[m][c]) twin[m][c] = mk_twin[m][c] = nb++;
            if (img[m].f[5] == 1) {   // a texture: its sampled image type (OpSampledImage of a separate one makes it too)
                for (uint32_t x = 0; x < bound && !mk_twin[m][c] && !stwin[m][c]; x++) if (si_of[x] == twin[m][c]) stwin[m][c] = x;
                if (!stwin[m][c]) stwin[m][c] = mk_stwin[m][c] = nb++;
            }
        }
        uint32_t (*pt)[2] = comb ? pstwin : ptwin, (*mk)[2] = comb ? mk_pstwin : mk_ptwin, pointee = comb ? stwin[m][c] : twin[m][c];
        if (pt[m][c]) continue;
        for (uint32_t p = 0; p < bound && !pt[m][c]; p++) if (ptee[p] == pointee && pointee < bound) pt[m][c] = p;
        if (!pt[m][c]) pt[m][c] = mk[m][c] = nb++;
    }
    // Pass 2: copy, retyping (the new types and the moved variables go right before the first function)
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            for (int c = 0; c < 2; c++) {
                if (mk_t[c][1]) { uint32_t x[4] = {4u << 16 | OpTypeInt, mk_t[c][1], 32, (uint32_t)c}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                for (int n = 2; n <= 4; n++) if (mk_t[c][n]) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_t[c][n], t_ivec[c][1], (uint32_t)n}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int m = 0; m < nimg; m++) for (int c = 0; c < 2; c++) {
                if (mk_twin[m][c]) { uint32_t x[9] = {9u << 16 | OpTypeImage, mk_twin[m][c], t_ivec[c][1]}; memcpy(x + 3, img[m].f + 1, 6 * 4); if (!put_n(&o, x, 9)) FAIL("out of memory"); }
                if (mk_stwin[m][c]) { uint32_t x[3] = {3u << 16 | OpTypeSampledImage, mk_stwin[m][c], twin[m][c]}; if (!put_n(&o, x, 3)) FAIL("out of memory"); }
                if (mk_ptwin[m][c]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_ptwin[m][c], SCUniformConstant, twin[m][c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_pstwin[m][c]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_pstwin[m][c], SCUniformConstant, stwin[m][c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int k = 0; k < nv; k++) { int c = (cls[vid[k]] & 3) - 1; uint32_t x[4] = {4u << 16 | OpVariable, cls[vid[k]] & 32 ? pstwin[vimg[k]][c] : ptwin[vimg[k]][c], vid[k], SCUniformConstant};
                                           if (!put_n(&o, x, 4)) FAIL("out of memory"); }
        }
        if (op == OpVariable && len >= 4 && w[i + 2] < bound && cls[w[i + 2]] && i < first_fn) { i += len; continue; }   // re-emitted above
        if (op == OpLoad && len >= 4 && w[i + 3] < bound && (cls[w[i + 3]] & 16) && w[i + 2] < bound) {
            uint32_t v = w[i + 3], c = (cls[v] & 3) - 1; int k = 0; while (vid[k] != v) k++;
            cls[w[i + 2]] = (c + 1) | (cls[v] & 32); limg[w[i + 2]] = vimg[k] + 1;
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = cls[v] & 32 ? stwin[vimg[k]][c] : twin[vimg[k]][c];
            i += len; continue;
        }
        if ((op == OpSampledImage || op == OpImage) && len >= 4 && w[i + 3] < bound && cls[w[i + 3]] && w[i + 2] < bound) {   // a texture and a sampler combined, or the image of a combined one
            uint32_t x3 = w[i + 3], c = (cls[x3] & 3) - 1, m = limg[x3] - 1;
            if (!limg[x3] || (op == OpSampledImage) == ((cls[x3] & 32) != 0)) FAIL("opcode %u on a retyped image of the other kind (id %u)", op, x3);
            if (op == OpSampledImage && !stwin[m][c]) FAIL("a storage image combined with a sampler (id %u)", x3);
            cls[w[i + 2]] = (c + 1) | (op == OpSampledImage ? 32 : 0); limg[w[i + 2]] = m + 1;
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = op == OpSampledImage ? stwin[m][c] : twin[m][c];
            i += len; continue;
        }
        if (texel_read_op(op) && len >= 5 && w[i + 3] < bound && cls[w[i + 3]]) {
            uint32_t c = (cls[w[i + 3]] & 3) - 1, ft = w[i + 1], r = w[i + 2], n = ft < bound ? ty[ft] : 0, tmp = nb++;
            if (!n) FAIL("a read of a retyped image into a non-float type %u", ft);
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = t_ivec[c][n]; o.w[o.n - len + 2] = tmp;
            uint32_t x[4] = {4u << 16 | OpBitcast, ft, r, tmp}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            i += len; continue;
        }
        if (op == OpImageWrite && len >= 4 && w[i + 1] < bound && cls[w[i + 1]]) {
            uint32_t c = (cls[w[i + 1]] & 3) - 1, tx = w[i + 3], ft = tx < bound ? rt[tx] : 0, n = ft && ft < bound ? ty[ft] : 0, tmp = nb++;
            if (!n) FAIL("a write of a non-float texel (id %u) into a retyped image", tx);
            uint32_t x[4] = {4u << 16 | OpBitcast, t_ivec[c][n], tmp, tx}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 3] = tmp;
            i += len; continue;
        }
        int query = op == OpImageQuerySize || op == OpImageQuerySizeLod || op == OpImageQueryLevels || op == OpImageQuerySamples || op == OpImageQueryLod;   // (the image operand only: their results are integers, or the LOD)
        if (!query && op != OpName && op != OpMemberName && op != OpEntryPoint && op != OpDecorate && op != OpMemberDecorate && op != OpDecorateId && op != OpDecorateString
            && op != OpMemberDecorateString && i >= first_fn)
            for (uint32_t k = 1; k < len; k++) if (!(op == OpExtInst && k == 4) && w[i + k] < bound && cls[w[i + k]]) FAIL("opcode %u uses a retyped image (id %u)", op, w[i + k]);
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(cls); free(bind); free(set); free(ty); free(rt); free(ptee); free(si_of); free(limg);
    *out_nw = o.n; return o.w;
fail:
    free(cls); free(bind); free(set); free(ty); free(rt); free(ptee); free(si_of); free(limg); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_instance: an instanced variant of a vertex or pixel shader (vka_draw.c's instanced runs, DM_VK_INSTANCE). Draws that repeat one mesh with only one uniform
// block's offset changed become one instanced draw: every read of the block at `binding` (the translator's vec4 data[4096] constant buffer) goes to data[i + d],
// d (vec4 units) a uint vertex input at location `loc`, fed per instance by the replay, and passed on as a flat uint output at the same location; in the pixel shader a
// flat uint input at `loc`. Checked against a Python reference built on SPIRV-Tools (for Donkey Kong Bananza's 14 most used
// pairs both give the same module byte for byte once reassembled, and spirv-val accepts it), made at pipeline time. Where a read of the block could not be moved (a chain with one index, a load of the whole
// block, the block handed to a function) this refuses the shader instead
enum { OpTypeVoid = 19, OpTypeForwardPointerX = 39, OpFunctionCall = 57, OpIAdd = 128, DecFlat = 14, BIInstanceIndex = 43 };
static int no_result(uint32_t op) {   // function-body instructions without a result type (the rest carry [type, result] in words 1-2)
    return op == OpStore || op == OpBranch || op == OpBranchConditional || op == OpSwitch || op == OpReturn || op == OpReturnValue || op == OpKill || op == OpUnreachable
        || op == OpSelectionMerge || op == OpLoopMerge || op == OpLabel || op == OpCopyMemory || op == OpCopyMemorySized || op == OpImageWrite || op == OpAtomicStore
        || op == OpTerminateInvocation || op == OpFunctionEnd || op == 224 || op == 225 || op == 8 || op == 317 || op == 5380 || op == 218 || op == 219;
}
uint32_t *vka_spv_instance(const uint32_t *w, size_t nw, uint32_t binding, uint32_t loc, size_t *out_nw, char *err, size_t errn) {
#undef FAIL
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *type_of = NULL; vec_t o = {0};
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if (!(type_of = calloc(bound, 4))) { snprintf(err, errn, "out of memory"); return NULL; }
    // Pass 1: the stage and entry point, the block's variable, the int types, the places the additions go, the result type of every value an index can be
    int model = -1; uint32_t entry = 0, var = 0, t_u = 0, t_s = 0;
    size_t first_type = 0, first_dec = 0, first_fn = 0, last_gvar = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpEntryPoint && model < 0 && len >= 3) { model = (int)w[i + 1]; entry = w[i + 2]; }
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBinding && w[i + 3] == binding) var = w[i + 1];
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 3] == loc) FAIL("location %u is taken", loc);
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BIInstanceIndex) FAIL("the shader reads its instance index");
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) { if (w[i + 3] && !t_s) t_s = w[i + 1]; else if (!w[i + 3] && !t_u) t_u = w[i + 1]; }
        if (op == OpDecorate && !first_dec) first_dec = i;
        if (op >= OpTypeVoid && op < OpTypeForwardPointerX && !first_type) first_type = i;
        if (op == OpFunction && !first_fn) first_fn = i;
        if (op == OpVariable && !first_fn) last_gvar = i;
        if ((op == OpConstant || op == OpSpecConstant) && len >= 3 && w[i + 2] < bound) type_of[w[i + 2]] = w[i + 1];
        else if (first_fn && op != OpFunction && !no_result(op) && len >= 3 && w[i + 2] < bound) type_of[w[i + 2]] = w[i + 1];
        i += len;
    }
    if (model != 0 && model != 4) FAIL("only vertex and pixel shaders (execution model %d)", model);
    if (!var) FAIL("no variable at binding %u", binding);
    if (!first_type || !first_dec || !first_fn || !last_gvar) FAIL("no types, decorations, functions or global variables");
    // New ids in the tool's order: uint (when missing), the Input pointer, the input; for a vertex shader the Output pointer and the output
    uint32_t nid = bound, u_new = 0;
    if (!t_u) t_u = u_new = nid++;
    uint32_t p_in = nid++, v_in = nid++, p_out = 0, v_out = 0;
    if (model == 0) { p_out = nid++; v_out = nid++; }
    // Pass 2: the module with the additions; per function the input loaded once (after the entry block's variables) and every chain into the block moved by it
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    int in_fn = 0, need_load = 0; uint32_t fn = 0, ld = 0, ldi = 0, moved = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (i == first_dec) {
            uint32_t d[] = {4u << 16 | OpDecorate, v_in, DecLocation, loc, 3u << 16 | OpDecorate, v_in, DecFlat};
            if (model == 0) { uint32_t dv[] = {4u << 16 | OpDecorate, v_in, DecLocation, loc, 4u << 16 | OpDecorate, v_out, DecLocation, loc, 3u << 16 | OpDecorate, v_out, DecFlat};
                              if (!put_n(&o, dv, 11)) FAIL("out of memory"); }
            else if (!put_n(&o, d, 7)) FAIL("out of memory");
        }
        if (op == OpFunction) { in_fn = 1; fn = w[i + 2]; need_load = 0; if (!put_n(&o, w + i, len)) FAIL("out of memory"); i += len; continue; }
        if (op == OpLabel && in_fn && !need_load && !ld) { need_load = 1; if (!put_n(&o, w + i, len)) FAIL("out of memory"); i += len; continue; }
        if (in_fn && need_load == 1 && op != OpVariable) {   // the entry block's loads, after its variables
            ld = nid++; ldi = t_s ? nid++ : 0;
            uint32_t l[] = {4u << 16 | OpLoad, t_u, ld, v_in}; if (!put_n(&o, l, 4)) FAIL("out of memory");
            if (ldi) { uint32_t b[] = {4u << 16 | OpBitcast, t_s, ldi, ld}; if (!put_n(&o, b, 4)) FAIL("out of memory"); }
            if (v_out && fn == entry) { uint32_t s[] = {3u << 16 | OpStore, v_out, ld}; if (!put_n(&o, s, 3)) FAIL("out of memory"); }
            need_load = 2;
        }
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] == var) {
            if (len < 6) FAIL("a chain into the block with one index");
            uint32_t idx = w[i + 5], it = idx < bound ? type_of[idx] : 0, add = nid++;
            if (it != t_u && !(it == t_s && t_s)) FAIL("an index of a type other than a 32-bit int");
            uint32_t a[] = {5u << 16 | OpIAdd, it, add, idx, it == t_u ? ld : ldi}; if (!put_n(&o, a, 5)) FAIL("out of memory");
            size_t at = o.n; if (!put_n(&o, w + i, len)) FAIL("out of memory");
            o.w[at + 5] = add; moved++; i += len; continue;
        }
        if ((op == OpLoad && len >= 4 && w[i + 3] == var) || (op == OpStore && len >= 3 && w[i + 1] == var) || (op == OpCopyObject && len >= 4 && w[i + 3] == var)
            || ((op == OpPtrAccessChain || op == OpInBoundsPtrAccessChain) && len >= 4 && w[i + 3] == var)) FAIL("the block used other than through chains");
        if (op == OpFunctionCall) for (uint32_t k = 4; k < len; k++) if (w[i + k] == var) FAIL("the block handed to a function");
        if (op == OpFunctionEnd) { in_fn = 0; ld = ldi = 0; }
        if (op == OpEntryPoint) {   // the interface gets the new variables
            size_t at = o.n; if (!put_n(&o, w + i, len) || !put(&o, v_in) || (v_out && !put(&o, v_out))) FAIL("out of memory");
            o.w[at] = (len + 1 + (v_out != 0)) << 16 | OpEntryPoint; i += len; continue;
        }
        if (!put_n(&o, w + i, len)) FAIL("out of memory");
        if (i == first_type) {
            if (u_new) { uint32_t t[] = {4u << 16 | OpTypeInt, u_new, 32, 0}; if (!put_n(&o, t, 4)) FAIL("out of memory"); }
            uint32_t p[] = {4u << 16 | OpTypePointer, p_in, SCInput, t_u}; if (!put_n(&o, p, 4)) FAIL("out of memory");
            if (p_out) { uint32_t q[] = {4u << 16 | OpTypePointer, p_out, SCOutput, t_u}; if (!put_n(&o, q, 4)) FAIL("out of memory"); }
        }
        if (i == last_gvar) {
            uint32_t v[] = {4u << 16 | OpVariable, p_in, v_in, SCInput}; if (!put_n(&o, v, 4)) FAIL("out of memory");
            if (v_out) { uint32_t x[] = {4u << 16 | OpVariable, p_out, v_out, SCOutput}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
        }
        i += len;
    }
    if (!moved) FAIL("no reads of the block");
    o.w[3] = nid;
    free(type_of); *out_nw = o.n; return o.w;
fail:
    free(type_of); free(o.w); return NULL;
#undef FAIL
}

// vka_spv_gs_link: the pixel shader's inputs a geometry shader does not write. A passthrough geometry shader (SPH word 0 bit 24) hands the rasterizer its input primitive
// with every vertex attribute as the vertex shader wrote it; the device has no SPV_NV_geometry_shader_passthrough, so the translator emits the vertices itself
// (EmitterContext gs_passthrough false) and copies the attributes the next stage reads, which it learns only from a linked pixel shader (AttributeUsage.PassthroughAttributes,
// set by TranslatorContext.SetNextStage). The library translates each shader alone, so those copies are missing: DKB's terrain culling geometry shader 5d537f7630ec3671
// writes only gl_Position while the ground's pixel shader 7f7781d3621f0ce6 reads location 19. Turnip links that (the input reads undefined values); Qualcomm's Adreno
// driver (build 718a07726a) refuses the whole pipeline with VK_ERROR_UNKNOWN (-13), so the breakable ground was never drawn. Here, at pipeline time, where the three modules
// are known: each scalar or vector pixel input (32-bit float, int or uint) at a location the geometry shader has no output for gets an output, written before every
// OpEmitVertex from the vertex shader's output at that location for the vertex being emitted (the gl_in index of that vertex's position read, as the translator writes it
// right before; else vertex 0), or a null value when the vertex shader does not write that location either (undefined on the hardware too). *copied / *nulled: the locations.
// NULL with err empty: nothing to add
enum { OpTypeArrayL = 28, OpConstantNullL = 46, OpEmitVertexL = 218, OpEmitStreamVertexL = 220, OpMemberDecorateL = 72, BIPositionL = 0, DecComponentL = 2 };
typedef struct { const uint32_t *w; size_t n; uint32_t bound, *op, *a1, *a2, *a3; } spvmod_t;   // per id declared before the first function: its opcode and operands (smod_open)
static int smod_open(spvmod_t *m, const uint32_t *w, size_t n) {
    memset(m, 0, sizeof *m); m->w = w; m->n = n;
    if (n < 5 || w[0] != 0x07230203) return 0;
    m->bound = w[3];
    if (!(m->op = calloc(m->bound, 4)) || !(m->a1 = calloc(m->bound, 4)) || !(m->a2 = calloc(m->bound, 4)) || !(m->a3 = calloc(m->bound, 4))) return 0;
    for (size_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n) return 0;
        if (op == OpFunction) break;
        // a type: its operands after the result; a variable or constant: its type, then the operands after the result (storage class; value)
        uint32_t r = 0, a[3] = {0};
        if (len >= 2 && (op == OpTypeFloat || op == OpTypeInt || op == OpTypeVector || op == OpTypePointer || op == OpTypeArrayL || op == OpTypeStruct)) {
            r = w[i + 1]; for (int k = 0; k < 3; k++) a[k] = 2u + k < len ? w[i + 2 + k] : 0; }
        else if ((op == OpVariable || op == OpConstant) && len >= 4) { r = w[i + 2]; a[0] = w[i + 1]; a[1] = w[i + 3]; a[2] = len > 4 ? w[i + 4] : 0; }
        if (r && r < m->bound) { m->op[r] = op; m->a1[r] = a[0]; m->a2[r] = a[1]; m->a3[r] = a[2]; }
        i += len;
    }
    return 1;
}
static void smod_close(spvmod_t *m) { free(m->op); free(m->a1); free(m->a2); free(m->a3); }
// A type's signature: kind (1 float, 2 int, 3 uint, all 32-bit) << 4 | components; 0 = not a 32-bit scalar or vector
static uint32_t smod_sig(const spvmod_t *m, uint32_t t) {
    if (t >= m->bound) return 0;
    uint32_t n = 1;
    if (m->op[t] == OpTypeVector) { n = m->a2[t]; t = m->a1[t]; if (t >= m->bound || n < 2 || n > 4) return 0; }
    if (m->op[t] == OpTypeFloat && m->a1[t] == 32) return 1u << 4 | n;
    if (m->op[t] == OpTypeInt && m->a1[t] == 32) return (m->a2[t] ? 2u : 3u) << 4 | n;
    return 0;
}
// The locations and number classes (0 float, 1 sint, 2 uint) of fixed-size vertex input arrays, added to *mask / *types: libraries translated before 1.0.3 recorded only an
// array's first location, so its other elements were never bound (Metroid Prime 4's instance transforms)
void vka_spv_vin_arrays(const uint32_t *w, size_t nw, uint32_t *mask, uint64_t *types) {
    spvmod_t m;
    if (nw < 5 || w[3] > 0x3fffff) return;   // SPIR-V ID bound limit
    if (!smod_open(&m, w, nw)) { smod_close(&m); return; }
    for (size_t i = 5; i < nw; i += w[i] >> 16) {   // (smod_open checked every length up to the first function)
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpFunction) break;
        if (op != OpDecorate || len != 4 || w[i + 2] != DecLocation) continue;
        uint32_t var = w[i + 1], loc = w[i + 3];
        if (var >= m.bound || loc >= 32 || m.op[var] != OpVariable || m.a2[var] != SCInput) continue;
        uint32_t ptr = m.a1[var];
        if (ptr >= m.bound || m.op[ptr] != OpTypePointer) continue;
        uint32_t type = m.a2[ptr];
        if (type >= m.bound || m.op[type] != OpTypeArrayL) continue;
        uint32_t count = 1;
        for (unsigned depth = 0; type < m.bound && m.op[type] == OpTypeArrayL; depth++) {
            uint32_t length = m.a2[type];
            if (depth == 32 || length >= m.bound || m.op[length] != OpConstant) break;
            uint32_t n = m.a2[length];
            if (!n || n > (32 - loc) / count) break;
            count *= n;
            type = m.a1[type];
        }
        uint32_t sig = smod_sig(&m, type);
        if (!sig) continue;
        uint64_t kind = (sig >> 4) - 1;
        for (uint32_t l = loc; l < loc + count; l++) { *mask |= 1u << l; *types = (*types & ~(3ull << (2 * l))) | (kind << (2 * l)); }
    }
    smod_close(&m);
}
// The user Input or Output variables (sc) by Location: sig[loc] their type's signature (0 none, 0xff a location whose variable has another type or a Component)
static void smod_io(const spvmod_t *m, uint32_t sc, uint8_t sig[32]) {
    memset(sig, 0, 32);
    uint8_t *comp = calloc(m->bound, 1); uint32_t *loc = malloc(m->bound * 4); if (!comp || !loc) { free(comp); free(loc); return; }
    for (uint32_t i = 0; i < m->bound; i++) loc[i] = ~0u;
    for (size_t i = 5; i < m->n;) {
        uint32_t op = m->w[i] & 0xffff, len = m->w[i] >> 16;
        if (op == OpFunction) break;
        if (op == OpDecorate && len >= 4 && m->w[i + 1] < m->bound) { if (m->w[i + 2] == DecLocation) loc[m->w[i + 1]] = m->w[i + 3]; else if (m->w[i + 2] == DecComponentL) comp[m->w[i + 1]] = 1; }
        i += len;
    }
    for (uint32_t v = 0; v < m->bound; v++) {
        if (m->op[v] != OpVariable || m->a2[v] != sc || loc[v] >= 32) continue;
        uint32_t pt = m->a1[v], s = pt < m->bound && m->op[pt] == OpTypePointer ? smod_sig(m, m->a2[pt]) : 0;
        sig[loc[v]] = comp[v] || !s ? 0xff : (uint8_t)s;
    }
    free(comp); free(loc);
}
uint32_t *vka_spv_gs_link(const uint32_t *gw, size_t gn, const uint32_t *vw, size_t vn, const uint32_t *fw, size_t fn, uint32_t *copied, uint32_t *nulled, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    spvmod_t G, Vm, F; vec_t o = {0}, decl = {0}, annot = {0}; uint8_t *isconst = NULL;   // isconst: 2 a Position block, then 1 an integer constant
    *copied = *nulled = 0; err[0] = 0;
    int okg = smod_open(&G, gw, gn), okv = smod_open(&Vm, vw, vn), okf = smod_open(&F, fw, fn);
    if (!okg || !okv || !okf) FAIL("not SPIR-V (%s)", !okg ? "geometry" : !okv ? "vertex" : "pixel");
    uint8_t fin[32], vout[32], gout[32]; smod_io(&F, SCInput, fin); smod_io(&Vm, SCOutput, vout); smod_io(&G, SCOutput, gout);
    uint32_t need = 0;
    for (int l = 0; l < 32; l++) if (fin[l] && fin[l] != 0xff && !gout[l]) need |= 1u << l;
    if (!need) goto none;
    // gl_in: the Input array of a block whose member 0 is BuiltIn Position; its length; constant ids (indexes taken from its access chains)
    uint32_t glin = 0, nvert = 0, ep_at = 0, first_fn = 0, first_annot = 0;
    if (!(isconst = calloc(G.bound, 1))) FAIL("out of memory");   // first: the blocks with a Position member 0 (gl_PerVertex in and out), then the integer constants
    for (size_t i = 5; i < gn;) {
        uint32_t op = gw[i] & 0xffff, len = gw[i] >> 16;
        if (op == OpFunction) { first_fn = (uint32_t)i; break; }
        if (op == OpEntryPoint) ep_at = (uint32_t)i;
        if (is_annot(op) && !first_annot) first_annot = (uint32_t)i;
        if (op == OpMemberDecorateL && len >= 5 && gw[i + 2] == 0 && gw[i + 3] == DecBuiltIn && gw[i + 4] == BIPositionL && gw[i + 1] < G.bound) isconst[gw[i + 1]] = 2;
        i += len;
    }
    if (!first_fn || !ep_at || !first_annot) FAIL("no function, entry point or decoration");
    for (uint32_t v = 0; v < G.bound; v++) {
        if (G.op[v] != OpVariable || G.a2[v] != SCInput) continue;
        uint32_t pt = G.a1[v], at = pt < G.bound ? G.a2[pt] : 0;
        if (at < G.bound && G.op[at] == OpTypeArrayL && G.a1[at] < G.bound && isconst[G.a1[at]] == 2 && G.a2[at] < G.bound && G.op[G.a2[at]] == OpConstant) { glin = v; nvert = G.a2[G.a2[at]]; }
    }
    if (!glin || !nvert || nvert > 6) FAIL("no gl_in array");
    for (uint32_t v = 0; v < G.bound; v++) isconst[v] = G.op[v] == OpConstant && G.a1[v] < G.bound && G.op[G.a1[v]] == OpTypeInt;
    // Types: reused when the module has them (a second declaration of a scalar, vector or pointer type is invalid), else declared before the first function
    uint32_t nb = G.bound;
    #define FIND(cond) ({ uint32_t _r = 0; for (uint32_t _t = 1; _t < G.bound && !_r; _t++) if (cond) _r = _t; _r; })
    uint32_t sc_t[4] = {0}, vec_t_[4][5] = {{0}};
    uint32_t mkp_sc[64], mkp_pt[64], mkp_id[64]; int nmkp = 0;   // pointer types made here
    uint32_t outv[32] = {0}, inv[32] = {0}, pin[32] = {0}, nul[32] = {0}, ty[32] = {0};
    for (int l = 0; l < 32; l++) if (need >> l & 1) {
        uint32_t s = fin[l], k = s >> 4, n = s & 15;
        if (!sc_t[k]) {
            sc_t[k] = k == 1 ? FIND(G.op[_t] == OpTypeFloat && G.a1[_t] == 32) : FIND(G.op[_t] == OpTypeInt && G.a1[_t] == 32 && G.a2[_t] == (k == 2));
            if (!sc_t[k]) { sc_t[k] = nb++; uint32_t x[4] = {(k == 1 ? 3u : 4u) << 16 | (k == 1 ? OpTypeFloat : OpTypeInt), sc_t[k], 32, k == 2}; if (!put_n(&decl, x, k == 1 ? 3 : 4)) FAIL("out of memory"); }
        }
        uint32_t t = sc_t[k];
        if (n > 1) {
            if (!vec_t_[k][n]) { vec_t_[k][n] = FIND(G.op[_t] == OpTypeVector && G.a1[_t] == sc_t[k] && G.a2[_t] == n);
                                 if (!vec_t_[k][n]) { vec_t_[k][n] = nb++; uint32_t x[4] = {4u << 16 | OpTypeVector, vec_t_[k][n], sc_t[k], n}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); } }
            t = vec_t_[k][n];
        }
        ty[l] = t;
        for (int pass = 0; pass < 2; pass++) {   // the Output pointer, then (a copy) the Input pointer to the same type
            uint32_t sc = pass ? SCInput : SCOutput;
            if (pass && vout[l] != s) break;
            uint32_t p = FIND(G.op[_t] == OpTypePointer && G.a1[_t] == sc && G.a2[_t] == t);
            for (int q = 0; q < nmkp && !p; q++) if (mkp_sc[q] == sc && mkp_pt[q] == t) p = mkp_id[q];
            if (!p) { if (nmkp == 64) FAIL("too many types"); p = nb++; mkp_sc[nmkp] = sc; mkp_pt[nmkp] = t; mkp_id[nmkp++] = p; uint32_t x[4] = {4u << 16 | OpTypePointer, p, sc, t}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
            if (!pass) { outv[l] = nb++; uint32_t x[4] = {4u << 16 | OpVariable, p, outv[l], SCOutput}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
            else pin[l] = p;
        }
        uint32_t d[4] = {4u << 16 | OpDecorate, outv[l], DecLocation, (uint32_t)l}; if (!put_n(&annot, d, 4)) FAIL("out of memory");
        if (pin[l]) {   // uint length, the array type, its Input pointer, the variable
            uint32_t u = FIND(G.op[_t] == OpTypeInt && G.a1[_t] == 32 && G.a2[_t] == 0);
            if (!u) { if (!sc_t[3]) { sc_t[3] = nb++; uint32_t x[4] = {4u << 16 | OpTypeInt, sc_t[3], 32, 0}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); } u = sc_t[3]; }
            uint32_t len_c = nb++, arr = nb++, parr = nb++; inv[l] = nb++;
            uint32_t x[] = {4u << 16 | OpConstant, u, len_c, nvert, 4u << 16 | OpTypeArrayL, arr, t, len_c, 4u << 16 | OpTypePointer, parr, SCInput, arr, 4u << 16 | OpVariable, parr, inv[l], SCInput};
            if (!put_n(&decl, x, sizeof x / 4)) FAIL("out of memory");
            uint32_t y[4] = {4u << 16 | OpDecorate, inv[l], DecLocation, (uint32_t)l}; if (!put_n(&annot, y, 4)) FAIL("out of memory");
            *copied |= 1u << l;
        } else { nul[l] = nb++; uint32_t x[3] = {3u << 16 | OpConstantNullL, t, nul[l]}; if (!put_n(&decl, x, 3)) FAIL("out of memory"); *nulled |= 1u << l; }
    }
    #undef FIND
    uint32_t zero = 0;   // vertex 0 when no gl_in read names the vertex: a uint constant
    { uint32_t u = sc_t[3]; if (!u) for (uint32_t t = 1; t < G.bound && !u; t++) if (G.op[t] == OpTypeInt && G.a1[t] == 32 && G.a2[t] == 0) u = t;
      if (!u) { u = sc_t[3] = nb++; uint32_t x[4] = {4u << 16 | OpTypeInt, u, 32, 0}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
      zero = nb++; uint32_t x[4] = {4u << 16 | OpConstant, u, zero, 0}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
    // Copy: annotations before the first one, declarations before the first function, the entry point's interface grown, the copies before each vertex emitted
    if (!put_n(&o, gw, 5)) FAIL("out of memory");
    uint32_t vtx = zero;
    for (size_t i = 5; i < gn;) {
        uint32_t op = gw[i] & 0xffff, len = gw[i] >> 16; const uint32_t *in = gw + i;
        if (i == first_annot && !put_n(&o, annot.w, annot.n)) FAIL("out of memory");
        if (i == first_fn && !put_n(&o, decl.w, decl.n)) FAIL("out of memory");
        if (i == ep_at) {
            size_t at = o.n; if (!put_n(&o, in, len)) FAIL("out of memory");
            for (int l = 0; l < 32; l++) { if (outv[l] && !put(&o, outv[l])) FAIL("out of memory"); if (inv[l] && !put(&o, inv[l])) FAIL("out of memory"); }
            o.w[at] = (uint32_t)(o.n - at) << 16 | OpEntryPoint; i += len; continue;
        }
        if (op == OpFunction) vtx = zero;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 5 && gw[i + 3] == glin && gw[i + 4] < G.bound && isconst[gw[i + 4]]) vtx = gw[i + 4];
        if (op == OpEmitVertexL || op == OpEmitStreamVertexL)
            for (int l = 0; l < 32; l++) {
                if (!outv[l]) continue;
                uint32_t val = nul[l];
                if (inv[l]) { uint32_t p = nb++; val = nb++; uint32_t x[] = {5u << 16 | OpAccessChain, pin[l], p, inv[l], vtx, 4u << 16 | OpLoad, ty[l], val, p}; if (!put_n(&o, x, 9)) FAIL("out of memory"); }
                uint32_t s[3] = {3u << 16 | OpStore, outv[l], val}; if (!put_n(&o, s, 3)) FAIL("out of memory");
            }
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    smod_close(&G); smod_close(&Vm); smod_close(&F); free(decl.w); free(annot.w); free(isconst);
    *out_nw = o.n; return o.w;
none:
fail:
    smod_close(&G); smod_close(&Vm); smod_close(&F); free(decl.w); free(annot.w); free(isconst); free(o.w);
    *copied = *nulled = 0;
    return NULL;
#undef FAIL
}

// vka_spv_gs_fill: a geometry shader that may end without emitting anything is made to emit one degenerate primitive instead (its vertices all at (0, 0, 0, -1), outside
// the clip volume), so every input primitive has the same output count. Adreno renders in tiles: a binning pass runs the vertex and geometry stages to sort the primitives
// into screen tiles, and the rendering pass runs them again. A geometry shader that decides by a float test whether to emit (Donkey Kong Bananza's terrain culling
// shader 5d537f7630ec3671 emits only front-facing, on-screen triangles that cover a pixel) can decide differently in the two passes for a triangle on the edge; with the
// camera inside the ground there are many, and Qualcomm's driver then draws stray triangles and stops the GPU for good (kgsl "possible gpu syncpoint deadlock", a fence never
// reached). The same shader emitting every triangle, or deciding by an exact test, does not; with a degenerate primitive in place of none it does not either (2026-11-08,
// Odin 2 Portal, Adreno 740). Taken: one Geometry entry point, a strip or point output whose OutputVertices holds one primitive, every OpEmitVertex / OpEndPrimitive in the
// entry function (no streams), gl_Position as member 0 of an Output block or a BuiltIn Position Output variable, a vec4 of 32-bit floats. A Private flag cleared at the
// start of the entry function and set after each OpEmitVertex; before each OpReturn of the entry function, when it is still clear, the degenerate primitive is emitted
// (the other outputs as they are: the primitive covers nothing). NULL with err empty: nothing to do (not such a shader); with err: not rewritten
uint32_t *vka_spv_gs_fill(const uint32_t *w, size_t nw, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    enum { ModeOutputVertices = 26, ModeOutputPoints = 27, ModeOutputLineStrip = 28, ModeOutputTriangleStrip = 29, ExecGeometry = 3,
           OpEndPrimitiveF = 219, OpEndStreamPrimitiveF = 221, OpLineF = 8, OpNoLineF = 317 };
    spvmod_t G; vec_t o = {0}, decl = {0}; uint8_t *posblk = NULL;
    err[0] = 0;
    if (!smod_open(&G, w, nw)) FAIL("not SPIR-V");
    uint32_t ep = 0, ep_at = 0, neps = 0, nv = 0, maxv = 0, first_fn = 0, t_bool = 0, posvar_direct = 0;
    if (!(posblk = calloc(G.bound, 1))) FAIL("out of memory");   // 1: a struct whose member 0 is BuiltIn Position; 2: a variable decorated BuiltIn Position
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpFunction) { first_fn = (uint32_t)i; break; }
        if (op == OpEntryPoint && len >= 3) { neps++; if (w[i + 1] == ExecGeometry) { ep = w[i + 2]; ep_at = (uint32_t)i; } }
        if (op == OpExecutionMode && len >= 3 && w[i + 1] == ep) {
            uint32_t m = w[i + 2];
            if (m == ModeOutputVertices && len >= 4) maxv = w[i + 3];
            else if (m == ModeOutputPoints) nv = 1; else if (m == ModeOutputLineStrip) nv = 2; else if (m == ModeOutputTriangleStrip) nv = 3;
        }
        if (op == OpMemberDecorateL && len >= 5 && w[i + 2] == 0 && w[i + 3] == DecBuiltIn && w[i + 4] == BIPositionL && w[i + 1] < G.bound) posblk[w[i + 1]] = 1;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BIPositionL && w[i + 1] < G.bound) posblk[w[i + 1]] = 2;
        if (op == OpTypeBool && len >= 2) t_bool = w[i + 1];
        i += len;
    }
    if (!ep || neps != 1 || !nv || maxv < nv || !first_fn) goto none;
    // The emits: all in the entry function, none to a stream
    uint32_t fn = 0, nemit = 0;
    for (size_t i = first_fn; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction length");
        if (op == OpFunction && len >= 3) fn = w[i + 2];
        if (op == OpEmitStreamVertexL || op == OpEndStreamPrimitiveF) goto none;
        if (op == OpEmitVertexL || op == OpEndPrimitiveF) { if (fn != ep) goto none; nemit += op == OpEmitVertexL; }
        i += len;
    }
    if (!nemit) goto none;
    // gl_Position: an Output variable of a block with member 0 Position (a chain to member 0), or one decorated Position itself
    uint32_t posvar = 0, v4 = 0;
    for (uint32_t v = 1; v < G.bound && !posvar; v++) {
        if (G.op[v] != OpVariable || G.a2[v] != SCOutput || G.a1[v] >= G.bound) continue;
        uint32_t t = G.a2[G.a1[v]];
        if (t < G.bound && G.op[t] == OpTypeStruct && posblk[t] == 1) { posvar = v; v4 = G.a1[t]; }
        else if (posblk[v] == 2) { posvar = v; posvar_direct = 1; v4 = t; }
    }
    if (!posvar || v4 >= G.bound || G.op[v4] != OpTypeVector || G.a2[v4] != 4) goto none;
    uint32_t t_f = G.a1[v4];
    if (t_f >= G.bound || G.op[t_f] != OpTypeFloat || G.a1[t_f] != 32) goto none;
    // Declarations (types reused when the module has them: a second scalar, vector or pointer type of the same kind is invalid), before the first function
    uint32_t nb = G.bound;
    #define FIND(cond) ({ uint32_t _r = 0; for (uint32_t _t = 1; _t < G.bound && !_r; _t++) if (cond) _r = _t; _r; })
    uint32_t t_u = FIND(G.op[_t] == OpTypeInt && G.a1[_t] == 32 && G.a2[_t] == 0);
    if (!t_u) { t_u = nb++; uint32_t x[4] = {4u << 16 | OpTypeInt, t_u, 32, 0}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
    if (!t_bool) { t_bool = nb++; uint32_t x[2] = {2u << 16 | OpTypeBool, t_bool}; if (!put_n(&decl, x, 2)) FAIL("out of memory"); }
    uint32_t p_priv = FIND(G.op[_t] == OpTypePointer && G.a1[_t] == SCPrivate && G.a2[_t] == t_u);
    if (!p_priv) { p_priv = nb++; uint32_t x[4] = {4u << 16 | OpTypePointer, p_priv, SCPrivate, t_u}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
    uint32_t p_out = 0;
    if (!posvar_direct) { p_out = FIND(G.op[_t] == OpTypePointer && G.a1[_t] == SCOutput && G.a2[_t] == v4);
                          if (!p_out) { p_out = nb++; uint32_t x[4] = {4u << 16 | OpTypePointer, p_out, SCOutput, v4}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); } }
    #undef FIND
    uint32_t u0 = nb++, u1 = nb++, f0 = nb++, fm1 = nb++, dead = nb++, flag = nb++;
    { uint32_t x[] = {4u << 16 | OpConstant, t_u, u0, 0, 4u << 16 | OpConstant, t_u, u1, 1, 4u << 16 | OpConstant, t_f, f0, 0, 4u << 16 | OpConstant, t_f, fm1, 0xbf800000u,
                      7u << 16 | OpConstantComposite, v4, dead, f0, f0, f0, fm1, 4u << 16 | OpVariable, p_priv, flag, SCPrivate};
      if (!put_n(&decl, x, sizeof x / 4)) FAIL("out of memory"); }
    // Copy: the flag in the entry point's interface from SPIR-V 1.4 (every global there), the declarations before the first function, the entry function rewritten
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    int in_ep = 0, cleared = 0, nret = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn && !put_n(&o, decl.w, decl.n)) FAIL("out of memory");
        if (i == ep_at && w[1] >= 0x10400) {
            size_t at = o.n; if (!put_n(&o, in, len) || !put(&o, flag)) FAIL("out of memory");
            o.w[at] = (uint32_t)(o.n - at) << 16 | OpEntryPoint; i += len; continue;
        }
        if (op == OpFunction && len >= 3) { in_ep = w[i + 2] == ep; cleared = 0; }
        if (in_ep && !cleared && op != OpFunction && op != OpFunctionParameter && op != OpLabel && op != OpVariable && op != OpLineF && op != OpNoLineF) {
            uint32_t x[3] = {3u << 16 | OpStore, flag, u0}; if (!put_n(&o, x, 3)) FAIL("out of memory"); cleared = 1;
        }
        if (in_ep && op == OpReturn) {
            uint32_t ld = nb++, z = nb++, fill = nb++, merge = nb++;
            uint32_t x[] = {4u << 16 | OpLoad, t_u, ld, flag, 5u << 16 | OpIEqual, t_bool, z, ld, u0, 3u << 16 | OpSelectionMerge, merge, 0,
                            4u << 16 | OpBranchConditional, z, fill, merge, 2u << 16 | OpLabel, fill};
            if (!put_n(&o, x, sizeof x / 4)) FAIL("out of memory");
            for (uint32_t k = 0; k < nv; k++) {
                uint32_t dst = posvar;
                if (!posvar_direct) { dst = nb++; uint32_t c[5] = {5u << 16 | OpAccessChain, p_out, dst, posvar, u0}; if (!put_n(&o, c, 5)) FAIL("out of memory"); }
                uint32_t st[4] = {3u << 16 | OpStore, dst, dead, 1u << 16 | OpEmitVertexL}; if (!put_n(&o, st, 4)) FAIL("out of memory");
            }
            uint32_t y[] = {1u << 16 | OpEndPrimitiveF, 2u << 16 | OpBranch, merge, 2u << 16 | OpLabel, merge};
            if (!put_n(&o, y, sizeof y / 4)) FAIL("out of memory");
            nret++;
        }
        if (!put_n(&o, in, len)) FAIL("out of memory");
        if (in_ep && op == OpEmitVertexL) { uint32_t x[3] = {3u << 16 | OpStore, flag, u1}; if (!put_n(&o, x, 3)) FAIL("out of memory"); }
        i += len;
    }
    if (!nret) FAIL("no OpReturn in the entry function");
    o.w[3] = nb;
    smod_close(&G); free(decl.w); free(posblk);
    *out_nw = o.n; return o.w;
none:
fail:
    smod_close(&G); free(decl.w); free(posblk); free(o.w);
    return NULL;
#undef FAIL
}

// A pixel shader's colour outputs by location: the components it can write (bit c of comp[loc], loc < 8), for the colour write mask (vka_draw.c). A whole-variable store
// writes all of the variable's components, a chain with a constant index its component, any other use of the variable (a chain with a variable index, a copy, a call) all
// of them; a component the variable does not have (a vec3 output at an RGBA target) is never written. 0 = done; -1 when the module is not read (outputs split by Component
// decorations, not SPIR-V): the caller then masks nothing more than before
int vka_spv_fout_comps(const uint32_t *w, size_t nw, uint8_t comp[8]) {
    enum { DecComponent = 2 };
    memset(comp, 0, 8);
    if (nw < 5 || w[0] != 0x07230203) return -1;
    uint32_t bound = w[3];
    uint32_t *loc = calloc(bound, 4), *ty = calloc(bound, 4), *ptee = calloc(bound, 4), *cval = calloc(bound, 4); uint8_t *isc = calloc(bound, 1), *var = calloc(bound, 1);
    int rc = -1;
    if (!loc || !ty || !ptee || !cval || !isc || !var) goto out;
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, ncomp_of[8] = {0}, var_of[8] = {0};
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) goto out;
        if (op == OpDecorate && len >= 4 && w[i + 1] < bound) { if (w[i + 2] == DecLocation) loc[w[i + 1]] = w[i + 3]; else if (w[i + 2] == DecComponent) goto out; }
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; }
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32 && w[i + 1] < bound) ty[w[i + 1]] = 1;   // (an integer output: its components count the same)
        else if (op == OpTypeVector && len >= 4 && w[i + 2] < bound && ty[w[i + 2]] && w[i + 1] < bound) ty[w[i + 1]] = w[i + 3];
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCOutput && w[i + 1] < bound) ptee[w[i + 1]] = w[i + 3];
        else if (op == OpConstant && len >= 4 && w[i + 2] < bound) { isc[w[i + 2]] = 1; cval[w[i + 2]] = w[i + 3]; }
        else if (op == OpVariable && len >= 4 && w[i + 3] == SCOutput && w[i + 1] < bound && w[i + 2] < bound) {
            uint32_t id = w[i + 2], l = loc[id], pt = ptee[w[i + 1]], n = pt < bound ? ty[pt] : 0;
            if (l < 8 && n >= 1 && n <= 4) { var[id] = 1; var_of[l] = id; ncomp_of[l] = n; if (len > 4) comp[l] = (uint8_t)((1u << n) - 1); }   // (an initializer writes them all)
        }
        i += len;
    }
    (void)t_f32;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op != OpVariable && op != OpDecorate && op != OpName && op != OpEntryPoint && op != OpLoad && op != OpConstant && op > 17) {   // (not the literals of debug, mode and constant instructions)
            int chain = (op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 5;
            for (uint32_t k = 1; k < len; k++) {
                uint32_t id = w[i + k]; if (id >= bound || !var[id]) continue;
                uint32_t l = loc[id], all = (1u << ncomp_of[l]) - 1;
                if (chain && k == 3) { uint32_t x = w[i + 4]; comp[l] |= (uint8_t)(x < bound && isc[x] && cval[x] < ncomp_of[l] ? 1u << cval[x] : all); }
                else comp[l] |= (uint8_t)all;
            }
        }
        i += len;
    }
    (void)var_of;
    rc = 0;
out:
    free(loc); free(ty); free(ptee); free(cval); free(isc); free(var);
    return rc;
}

// vka_spv_pool_fb: texture-use feedback for the texture pool. A shader whose texture handle the translator could not trace to a slot reads the NVN texture pool, the
// update-after-bind sampled-image array at set 1 binding 0 (dmsh_abi_vk.h DMSH_VK_POOL_TEX_BINDING), at the handle's texture ID: agl / gsys lit materials read their
// lightmaps that way, from a handle in a material record in a storage buffer. The host cannot see those IDs (no draw binds them), so it could only make an image for every
// registered texture (DM_VK_EAGER_TEX=1: Ocarina of Time's 6,000 images, issue #97) or for none (the lightmaps read 0: black walls). With this rewrite the GPU says which:
// before each access chain into the pool it loads word id >> 5 of a storage buffer (set `fb_set` binding `fb_binding`, a Block of uint words) and, when bit id & 31 is
// clear, sets it with an atomic OR; vka_tex.c reads the bits back after each submission and makes the images of the IDs read. The same index read again in the same block
// gets no second test. In a loop header block (whose first instructions must stay the header's) the atomic OR is done without the test. The idea and the bitmap's layout
// follow Anka Native's texture-use feedback (MIT, copyright 2026 seedds and 2026 EddizEge: vk_android_spv.py tex_feedback), which rewrites the library's modules at build time; here
// the replay rewrites them at pipeline time, so no library changes. A pixel shader with a store loses its early depth test (its stores must not happen for fragments the
// test would kill): VKA_PFB_EARLY adds EarlyFragmentTests where that gives the same result, which the module decides here (no discard, demote or terminate, no depth, sample
// mask or stencil export, no other memory write; or one discard, the alpha test's under the alpha_spec constant, which the pipeline turns off) except for alpha to coverage
// and the alpha test, which the pipeline decides (vka_tex.c vka_tex_pfb_module gives a pipeline that needs late tests the module without the mode)
enum { PF_BitwiseAnd = 199, PF_ShiftRightLogical = 194, PF_ShiftLeftLogical = 196, PF_AtomicOr = 241, PF_Demote = 5380, PF_EarlyFragmentTests = 9, PF_DepthReplacing = 12,
       PF_BISampleMask = 20, PF_BIFragDepth = 22, PF_BIStencilRef = 5014, PF_Fragment = 4, PF_GLCompute = 5 };
// Word k of an instruction of opcode op (length len) is a literal, not an id, in the instructions a function body has that carry literals among ids (others: none)
static int pf_lit(uint32_t op, uint32_t k) {
    switch (op) {
    case OpExtInst: return k == 4;
    case OpLoad: return k >= 4;
    case OpStore: return k >= 3;
    case 79: return k >= 5;                         // OpVectorShuffle: its components
    case 81: return k >= 4;                         // OpCompositeExtract: its indices
    case 82: return k >= 5;                         // OpCompositeInsert
    case OpSelectionMerge: return k == 2;
    case OpLoopMerge: return k >= 3;
    case OpBranchConditional: return k >= 4;        // branch weights
    case OpSwitch: return k >= 3 && !((k - 3) & 1);
    case 87: case 88: case 91: case 92: case 95: case 98: return k == 5;   // image operands' mask (the operands after it are ids)
    case 89: case 90: case 93: case 94: case 96: case 97: return k == 6;
    default: return 0;
    }
}
static int pf_mem_write(uint32_t op) { return op == OpStore || op == OpCopyMemory || op == OpCopyMemorySized || (op >= 228 && op <= 242) || op == 5614 || op == 5615 || op == 6035; }
static int fs_discard(const uint32_t *w, size_t nw, uint32_t *mut);
static int kd_unsafe(uint32_t op);
static int pf_pass(const uint32_t *w, size_t nw, uint32_t set, uint32_t tex_binding, uint32_t fb_set, uint32_t fb_binding, unsigned flags, uint32_t alpha_spec, const uint32_t *last, uint32_t *rec, vec_t *o,
                   int *sites, int *early, size_t *bounds_ep, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t bound = w[3], nb = bound;
    uint32_t *psc = calloc(bound, 4), *rt = calloc(bound, 4), *dset = malloc(bound * 4), *dbind = malloc(bound * 4), *ity = calloc(bound, 4), *bi = calloc(bound, 4), *vsc = calloc(bound, 4);
    uint8_t *pool = calloc(bound, 1);
    if (!psc || !rt || !dset || !dbind || !ity || !bi || !vsc || !pool) FAIL("out of memory");
    memset(dset, 0xff, bound * 4); memset(dbind, 0xff, bound * 4);
    uint32_t t_u32 = 0, t_bool = 0, p_uni_u32 = 0, model = UINT32_MAX;
    const uint32_t scb = w[1] >= 0x10300 ? SCStorageBuffer : SCUniform, blk = w[1] >= 0x10300 ? 2u : DecBufferBlock;   // (1.3 on: StorageBuffer and Block; before: Uniform and BufferBlock)
    int vtx = 0, kill = 0, mem_writes = 0, has_early = 0, depth_mode = 0, nsites = 0, aspec = 0;
    size_t first_fn = nw, first_annot = nw, last_ep = nw;
    for (size_t i = 5; i < nw;) {   // what the rewrite needs: types, the pool's variables, the sites, and whether a pixel shader's tests can run early
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        // An early depth failure changes helper lanes and subgroup participation.
        // Leave these shaders, member built-ins and multiple entry points alone.
        if (bounds_ep && (kd_unsafe(op) || op == 5381 /* OpIsHelperInvocationEXT */ ||
            (op == OpDecorate && len >= 4 && w[i+2] == DecBuiltIn && w[i+3] == 23 /* HelperInvocation */) ||
            (op == OpMemberDecorate && len >= 5 && w[i+3] == DecBuiltIn) ||
            (op == OpEntryPoint && last_ep != nw))) goto fail;
        if (op == OpEntryPoint && len >= 3) { last_ep = i; if (model == UINT32_MAX) model = w[i + 1]; else if (model != w[i + 1]) FAIL("entry points of two execution models"); if (w[i + 1] >= 1 && w[i + 1] <= 3) vtx = 1; if (w[i + 1] == 0) vtx = 1; }
        else if (op == OpExecutionMode && len >= 3) { if (w[i + 2] == PF_EarlyFragmentTests) has_early = 1; if (w[i + 2] == PF_DepthReplacing || (w[i + 2] >= 14 && w[i + 2] <= 16)) depth_mode = 1; }
        else if (op == OpDecorate && len >= 4 && w[i + 1] < bound) {
            if (w[i + 2] == DecDescriptorSet) dset[w[i + 1]] = w[i + 3];
            else if (w[i + 2] == DecBinding) dbind[w[i + 1]] = w[i + 3];
            else if (w[i + 2] == DecBuiltIn) bi[w[i + 1]] = w[i + 3] + 1;
            else if (w[i + 2] == DecSpecId && w[i + 3] == alpha_spec) aspec = 1;
        }
        else if (op == OpTypeInt && len >= 4 && w[i + 1] < bound) { ity[w[i + 1]] = w[i + 2] | (w[i + 3] ? 0x100u : 0); if (w[i + 2] == 32 && !w[i + 3] && !t_u32) t_u32 = w[i + 1]; }
        else if (op == OpTypeBool && len >= 2 && !t_bool) t_bool = w[i + 1];
        else if ((op == OpTypePointer || op == OpTypeForwardPointer) && len >= 3 && w[i + 1] < bound) {
            psc[w[i + 1]] = w[i + 2] + 1;
            if (op == OpTypePointer && len >= 4 && w[i + 2] == scb && w[i + 3] && w[i + 3] == t_u32 && !p_uni_u32) p_uni_u32 = w[i + 1];
        }
        else if (op == OpVariable && len >= 4 && w[i + 2] < bound) { rt[w[i + 2]] = w[i + 1]; vsc[w[i + 2]] = w[i + 3] + 1; if (dset[w[i + 2]] == set && dbind[w[i + 2]] == tex_binding) pool[w[i + 2]] = 1; }
        else if ((op == OpConstant || op == OpSpecConstant || op == OpConstantNull || op == OpUndef) && len >= 3 && w[i + 2] < bound) rt[w[i + 2]] = w[i + 1];
        if (is_annot(op) && first_annot == nw) first_annot = i;
        if (op == OpFunction && first_fn == nw) first_fn = i;
        if (first_fn < nw) {   // a function's body
            if (op == OpKill || op == OpTerminateInvocation || op == PF_Demote) kill++;
            if (op == OpImageWrite) mem_writes = 1;
            else if (pf_mem_write(op) && len >= 2) { uint32_t p = op == OpStore || op == OpCopyMemory || op == OpCopyMemorySized || op == 228 ? w[i + 1] : len >= 4 ? w[i + 3] : 0;
                uint32_t sc = p < bound && rt[p] < bound && psc[rt[p]] ? psc[rt[p]] - 1 : SCUniform;   // (a pointer of unknown class: counted as memory)
                if (sc_mem(sc)) mem_writes = 1; }
            if (!no_result(op) && op != OpLabel && op != OpFunction && len >= 3 && w[i + 2] < bound) rt[w[i + 2]] = w[i + 1];
            else if (op == OpFunction && len >= 3 && w[i + 2] < bound) rt[w[i + 2]] = w[i + 1];
            int site = (op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && pool[w[i + 3]];
            if (site) {
                if (len != 5) FAIL("a texture pool access chain with %u indices", len - 4);
                uint32_t x = w[i + 4], t = x < bound ? rt[x] : 0;
                if (!t || t >= bound || (ity[t] & 0xff) != 32) FAIL("a texture pool index that is not a 32-bit integer");
                nsites++;
            }
            for (uint32_t k = 1; k < len; k++) if (w[i + k] < bound && pool[w[i + k]] && !(site && k == 3) && !pf_lit(op, k)) FAIL("the texture pool used by opcode %u, not a one-index access chain", op);
        }
        i += len;
    }
    if (!nsites && !bounds_ep) { free(psc); free(rt); free(dset); free(dbind); free(ity); free(bi); free(vsc); free(pool); return 0; }
    if (model == UINT32_MAX || first_fn == nw) FAIL("no entry point or function");
    if (vtx && !(flags & VKA_PFB_VTX_STORES)) FAIL("a vertex-pipeline stage on a device without vertexPipelineStoresAndAtomics");
    int exports = depth_mode;
    for (uint32_t id = 1; id < bound; id++) if (bi[id] && vsc[id] == SCOutput + 1 && (bi[id] - 1 == PF_BIFragDepth || bi[id] - 1 == PF_BISampleMask || bi[id] - 1 == PF_BIStencilRef)) exports = 1;
    if (bounds_ep) {
        if (model == PF_Fragment && !has_early && !exports && !mem_writes && !nsites && kill)
            *bounds_ep = last_ep;
        goto done;
    }
    // Early tests give the result late ones do: kind 1 always, kind 2 when the alpha test is off (its one discard, under the alpha_spec constant, the only one), 0 never
    int kind = model != PF_Fragment || has_early || exports || mem_writes ? 0 : !kill ? 1 : kill == 1 && aspec ? 2
             : aspec && (flags & VKA_PFB_EARLY_ALPHA) && !fs_discard(w, nw, NULL) ? 3   // 3: several discards, each the alpha test's (Ocarina's Link shader 7d5f72d6: two)
             : (flags & VKA_PFB_EARLY_NW) ? 4 : 0;   // 4: discards of the game's own: early only without depth and stencil writes (Ocarina's ground 35a02875, BODEN-ANALYSE 2026-12-07)
    int add_early = (flags & VKA_PFB_EARLY) && kind;
    if (first_annot > first_fn) first_annot = first_fn;
    // New ids, in the same order in both passes: missing types, the buffer's types and variable, the constants; then each site's
    uint32_t mk_u32 = t_u32 ? 0 : nb++, mk_bool = t_bool ? 0 : nb++; if (!t_u32) t_u32 = mk_u32; if (!t_bool) t_bool = mk_bool;
    uint32_t mk_pu = p_uni_u32 && !mk_u32 ? 0 : nb++; if (mk_pu) p_uni_u32 = mk_pu;
    uint32_t rta = nb++, st = nb++, pst = nb++, fbv = nb++, c0 = nb++, c1 = nb++, c5 = nb++, c31 = nb++, cmask = nb++;
    if (!put_n(o, w, 5)) FAIL("out of memory");
    uint32_t cur = 0, cur_orig = 0, done[16]; int ndone = 0, in_fn = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (op == OpEntryPoint && w[1] >= 0x10400) {   // SPIR-V 1.4 on: every global variable the entry point uses is in its interface
            if (!put(o, (len + 1) << 16 | OpEntryPoint) || !put_n(o, in + 1, len - 1) || !put(o, fbv)) FAIL("out of memory");
            if (i == last_ep && add_early) { uint32_t x[] = {3u << 16 | OpExecutionMode, in[2], PF_EarlyFragmentTests}; if (!put_n(o, x, 3)) FAIL("out of memory"); }
            i += len; continue;
        }
        if (i == first_annot) {
            uint32_t x[] = {4u << 16 | OpDecorate, rta, DecArrayStride, 4, 3u << 16 | OpDecorate, st, blk, 5u << 16 | OpMemberDecorate, st, 0, DecOffset, 0,
                            4u << 16 | OpDecorate, fbv, DecDescriptorSet, fb_set, 4u << 16 | OpDecorate, fbv, DecBinding, fb_binding};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
        }
        if (i == first_fn) {
            if (mk_u32) { uint32_t x[] = {4u << 16 | OpTypeInt, mk_u32, 32, 0}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            if (mk_bool) { uint32_t x[] = {2u << 16 | OpTypeBool, mk_bool}; if (!put_n(o, x, 2)) FAIL("out of memory"); }
            if (mk_pu) { uint32_t x[] = {4u << 16 | OpTypePointer, mk_pu, scb, t_u32}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            uint32_t x[] = {3u << 16 | OpTypeRuntimeArray, rta, t_u32, 3u << 16 | OpTypeStruct, st, rta, 4u << 16 | OpTypePointer, pst, scb, st,
                            4u << 16 | OpVariable, pst, fbv, scb, 4u << 16 | OpConstant, t_u32, c0, 0, 4u << 16 | OpConstant, t_u32, c1, 1,
                            4u << 16 | OpConstant, t_u32, c5, 5, 4u << 16 | OpConstant, t_u32, c31, 31, 4u << 16 | OpConstant, t_u32, cmask, 0xFFFFFu};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
        }
        if (op == OpFunction) in_fn = 1;
        else if (op == OpFunctionEnd) in_fn = 0;
        if (op == OpEntryPoint && i == last_ep && add_early) {   // (before 1.4: the mode after the last entry point)
            if (!put_n(o, in, len)) FAIL("out of memory");
            uint32_t x[] = {3u << 16 | OpExecutionMode, in[2], PF_EarlyFragmentTests}; if (!put_n(o, x, 3)) FAIL("out of memory");
            i += len; continue;
        }
        if (op == OpLabel) { cur = cur_orig = in[1]; ndone = 0; if (!put_n(o, in, len)) FAIL("out of memory"); i += len; continue; }
        if (op == OpPhi && last) {   // a parent block that was split ends in its last piece
            if (!put_n(o, in, 3)) FAIL("out of memory");
            for (uint32_t k = 3; k + 1 < len; k += 2) { uint32_t par = in[k + 1]; if (!put(o, in[k]) || !put(o, par < bound && last[par] ? last[par] : par)) FAIL("out of memory"); }
            i += len; continue;
        }
        if (in_fn && (op == OpAccessChain || op == OpInBoundsAccessChain) && len == 5 && in[3] < bound && pool[in[3]]) {
            uint32_t x = in[4]; int seen = 0;
            for (int k = 0; k < ndone; k++) if (done[k] == x) seen = 1;
            if (!seen) {
                if (ndone < 16) done[ndone++] = x;
                (*sites)++;
                int header = 0;
                for (size_t j = i; j < nw;) { uint32_t oj = w[j] & 0xffff; if (oj == OpLoopMerge) header = 1; if (is_term(oj)) break; j += w[j] >> 16; }
                uint32_t iu = x;
                if (rt[x] != t_u32) { iu = nb++; uint32_t y[] = {4u << 16 | OpBitcast, t_u32, iu, x}; if (!put_n(o, y, 4)) FAIL("out of memory"); }
                uint32_t m = nb++, wi = nb++, bt = nb++, bit = nb++, p = nb++;
                uint32_t y[] = {5u << 16 | PF_BitwiseAnd, t_u32, m, iu, cmask, 5u << 16 | PF_ShiftRightLogical, t_u32, wi, m, c5, 5u << 16 | PF_BitwiseAnd, t_u32, bt, m, c31,
                                5u << 16 | PF_ShiftLeftLogical, t_u32, bit, c1, bt, 6u << 16 | OpAccessChain, p_uni_u32, p, fbv, c0, wi};
                if (!put_n(o, y, sizeof y / 4)) FAIL("out of memory");
                if (header) { uint32_t r = nb++, z[] = {7u << 16 | PF_AtomicOr, t_u32, r, p, c1, c0, bit}; if (!put_n(o, z, 7)) FAIL("out of memory"); }   // (scope Device, semantics None)
                else {
                    uint32_t old = nb++, has = nb++, clr = nb++, a = nb++, l = nb++, r = nb++;
                    uint32_t z[] = {4u << 16 | OpLoad, t_u32, old, p, 5u << 16 | PF_BitwiseAnd, t_u32, has, old, bit, 5u << 16 | OpIEqual, t_bool, clr, has, c0,
                                    3u << 16 | OpSelectionMerge, l, 0, 4u << 16 | OpBranchConditional, clr, a, l, 2u << 16 | OpLabel, a,
                                    7u << 16 | PF_AtomicOr, t_u32, r, p, c1, c0, bit, 2u << 16 | OpBranch, l, 2u << 16 | OpLabel, l};
                    if (!put_n(o, z, sizeof z / 4)) FAIL("out of memory");
                    cur = l; if (rec && cur_orig < bound) rec[cur_orig] = l;
                }
            }
        }
        if (!put_n(o, in, len)) FAIL("out of memory");
        i += len;
    }
    (void)cur;
    o->w[3] = nb;
    if (early) *early = add_early ? kind : 0;
done:
    free(psc); free(rt); free(dset); free(dbind); free(ity); free(bi); free(vsc); free(pool);
    return 1;
fail:
    free(psc); free(rt); free(dset); free(dbind); free(ity); free(bi); free(vsc); free(pool);
    return -1;
#undef FAIL
}
// Reuse the pool feedback analysis without injecting any reporting stores.
uint32_t *vka_spv_early_bounds(const uint32_t *w, size_t nw, size_t *out_nw) {
    *out_nw = 0;
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > 0x400000) return NULL;
    size_t ep = nw;
    pf_pass(w, nw, 1, 0, 0, 0, 0, 0, NULL, NULL, NULL, NULL, NULL, &ep, NULL, 0);
    if (ep == nw) return NULL;
    size_t at = ep + (w[ep] >> 16);
    uint32_t *o = malloc((nw + 3) * sizeof *o);
    if (!o) return NULL;
    memcpy(o, w, at * sizeof *o);
    o[at] = (3u << 16) | OpExecutionMode;
    o[at + 1] = w[ep + 2];
    o[at + 2] = PF_EarlyFragmentTests;
    memcpy(o + at + 3, w + at, (nw - at) * sizeof *o);
    *out_nw = nw + 3;
    return o;
}

uint32_t *vka_spv_pool_fb(const uint32_t *w, size_t nw, uint32_t set, uint32_t tex_binding, uint32_t fb_set, uint32_t fb_binding, unsigned flags, uint32_t alpha_spec, size_t *out_nw, int *sites, int *early, char *err, size_t errn) {
    int s0 = 0, e0 = 0; if (!sites) sites = &s0; if (!early) early = &e0;
    *sites = 0; *early = 0; if (errn) err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t *rec = calloc(w[3], 4); vec_t o = {0};
    if (!rec) { snprintf(err, errn, "out of memory"); return NULL; }
    int r = pf_pass(w, nw, set, tex_binding, fb_set, fb_binding, flags, alpha_spec, NULL, rec, &o, sites, early, NULL, err, errn);
    if (r <= 0) { free(rec); free(o.w); *sites = 0; return NULL; }   // (0: no pool read, err empty)
    free(o.w); o = (vec_t){0}; *sites = 0;
    r = pf_pass(w, nw, set, tex_binding, fb_set, fb_binding, flags, alpha_spec, rec, NULL, &o, sites, early, NULL, err, errn);
    free(rec);
    if (r <= 0) { free(o.w); *sites = 0; return NULL; }
    *out_nw = o.n;
    return o.w;
}

// vka_spv_input_remap: a pixel shader drawn behind another stage than the one it was made for. A depth-only prepass whose own mesh modules Qualcomm's driver draws wrong
// is drawn with its colour pass's mesh module instead (vka_draw.c mesh_cut, profile mesh_prepass_cut): that module writes the values the prepass's pixel shader reads at
// other locations, and some not at all. So each user Input variable at location L (L < 16) moves to location (map >> 4L) & 0xf, or, where that nibble is 0xf, becomes a
// Private vec4 holding (0, 0, 0, 1): what Maxwell reads for a generic attribute no earlier stage writes, and what a vertex shader's padded outputs give (vk_android_spv.py
// init_outputs). Its decorations go, and before SPIR-V 1.4 it leaves the entry point's interface; access chains into it are retyped as Private pointers
uint32_t *vka_spv_input_remap(const uint32_t *w, size_t nw, uint64_t map, size_t *out_nw, uint32_t *moved, uint32_t *consts, char *err, size_t errn) {
    *moved = *consts = 0; if (errn) err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3], ver = w[1];
    uint32_t *loc = calloc(bound, 4), *ptr_sc = calloc(bound, 4), *ptr_to = calloc(bound, 4), *var_ty = calloc(bound, 4);
    uint8_t *kind = calloc(bound, 1);   // 1 an Input variable with a location, 2 a built-in, 4 a constant input (or a pointer into one), 8 a moved input
    vec_t o = {0}; char *e = err;
    if (!loc || !ptr_sc || !ptr_to || !var_ty || !kind) { snprintf(e, errn, "out of memory"); goto fail; }
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, t_v4f = 0;
    for (size_t i = 5; i < nw;) {   // pass 1: types, Input variables, their locations
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { snprintf(e, errn, "bad instruction at word %zu", i); goto fail; }
        if (op == OpDecorate && len >= 4 && w[i + 1] < bound) { if (w[i + 2] == DecLocation) loc[w[i + 1]] = w[i + 3]; else if (w[i + 2] == 11) kind[w[i + 1]] |= 2; }
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && !t_f32) t_f32 = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 2] == t_f32 && t_f32 && w[i + 3] == 4 && !t_v4f) t_v4f = w[i + 1];
        else if (op == OpTypePointer && len >= 4 && w[i + 1] < bound) { ptr_sc[w[i + 1]] = w[i + 2]; ptr_to[w[i + 1]] = w[i + 3]; }
        else if (op == OpVariable && len >= 4 && w[i + 2] < bound && w[i + 3] == SCInput) var_ty[w[i + 2]] = w[i + 1];
        i += len;
    }
    uint16_t taken = 0;
    for (uint32_t v = 0; v < bound; v++) {
        if (!var_ty[v] || (kind[v] & 2)) continue;
        if (loc[v] >= 16) { snprintf(e, errn, "input %u at location %u (%s)", v, loc[v], loc[v] == ~0u ? "none" : "past 15"); goto fail; }
        uint32_t to = (uint32_t)(map >> (4 * loc[v])) & 0xf;
        if (to == 0xf) {
            if (ptr_to[var_ty[v]] != t_v4f || !t_v4f) { snprintf(e, errn, "input at location %u is not a float vec4", loc[v]); goto fail; }
            kind[v] |= 4; (*consts) |= 1u << loc[v];
        } else {
            if (taken >> to & 1) { snprintf(e, errn, "two inputs moved to location %u", to); goto fail; }
            taken |= (uint16_t)(1u << to);
            if (to != loc[v]) { kind[v] |= 8; (*moved) |= 1u << loc[v]; loc[v] = to; }
        }
    }
    if (!*consts && !*moved) { e[0] = 0; goto fail; }
    // Pass 2: pointers derived from a constant input (access chains into it), and refusals: a pointer to it stored, copied, passed or selected
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && (kind[w[i + 3]] & 4)) {
            if (ptr_sc[w[i + 1]] != SCInput) { snprintf(e, errn, "access chain %u into a constant input with a pointer of another storage class", w[i + 2]); goto fail; }
            kind[w[i + 2]] |= 4;
            continue;
        }
        uint32_t from = op == 62 /*OpStore*/ || op == 63 /*OpCopyMemory*/ ? 1 : op == 57 /*OpFunctionCall*/ ? 4 : op == 83 /*OpCopyObject*/ || op == 67 /*OpPtrAccessChain*/ ? 3
                      : op == 245 /*OpPhi*/ || op == 169 /*OpSelect*/ ? 3 : 0;
        for (uint32_t k = from; from && k < len; k++) if (w[i + k] < bound && (kind[w[i + k]] & 4)) { snprintf(e, errn, "a constant input's pointer used by opcode %u", op); goto fail; }
    }
    // New ids: a Private pointer per pointee a constant input or a chain into one has, the constants 0.0, 1.0 and (0, 0, 0, 1)
    uint32_t nb = bound, priv_of[8][2], npriv = 0;   // [pointee, Private pointer]
    for (uint32_t v = 0; v < bound; v++) {
        if (!(kind[v] & 4)) continue;
        if (!var_ty[v] || (kind[v] & 2)) continue;
        uint32_t pt = ptr_to[var_ty[v]]; int f = 0; for (uint32_t k = 0; k < npriv; k++) f |= priv_of[k][0] == pt;
        if (!f) { if (npriv == 8) { snprintf(e, errn, "too many pointee types"); goto fail; } priv_of[npriv][0] = pt; priv_of[npriv++][1] = nb++; }
    }
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && w[i + 2] < bound && (kind[w[i + 2]] & 4)) {
            uint32_t pt = ptr_to[w[i + 1]]; int f = 0;
            for (uint32_t k = 0; k < npriv; k++) f |= priv_of[k][0] == pt;
            if (!f) { if (npriv == 8) { snprintf(e, errn, "too many pointee types"); goto fail; } priv_of[npriv][0] = pt; priv_of[npriv++][1] = nb++; }
        }
    }
    uint32_t c0 = 0, c1 = 0, cc = 0;
    if (*consts) { c0 = nb++; c1 = nb++; cc = nb++; }
    // Pass 3: the module
    put_n(&o, w, 5); o.w[3] = nb;
    int decl_done = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpEntryPoint && ver < 0x00010400) {
            size_t at = o.n; if (!put(&o, 0)) goto oom;
            uint32_t k = 3; while (k < len && (w[i + k] & 0xff000000u) && (w[i + k] & 0xff) && (w[i + k] >> 8 & 0xff) && (w[i + k] >> 16 & 0xff)) k++;   // the name's words (a word with a zero byte ends it)
            k++; if (k > len) k = len;
            for (uint32_t j = 1; j < k; j++) if (!put(&o, w[i + j])) goto oom;
            for (uint32_t j = k; j < len; j++) if (!(w[i + j] < bound && (kind[w[i + j]] & 4) && var_ty[w[i + j]])) { if (!put(&o, w[i + j])) goto oom; }
            o.w[at] = (uint32_t)(o.n - at) << 16 | OpEntryPoint;
        } else if ((op == OpDecorate || op == OpDecorateId || op == OpDecorateString) && len >= 3 && w[i + 1] < bound && (kind[w[i + 1]] & 4) && var_ty[w[i + 1]]) {
            /* dropped: a Private variable takes no interface decoration */
        } else if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound && (kind[w[i + 1]] & 8)) {
            if (!put_n(&o, w + i, 3) || !put(&o, loc[w[i + 1]])) goto oom;
        } else if (op == OpVariable && len >= 4 && w[i + 2] < bound && (kind[w[i + 2]] & 4) && var_ty[w[i + 2]]) {
            if (!decl_done) {   // the new types and constants, before the first constant input (its pointee types are declared before it)
                for (uint32_t k = 0; k < npriv; k++) { uint32_t x[] = {4u << 16 | OpTypePointer, priv_of[k][1], SCPrivate, priv_of[k][0]}; if (!put_n(&o, x, 4)) goto oom; }
                uint32_t x[] = {4u << 16 | OpConstant, t_f32, c0, 0, 4u << 16 | OpConstant, t_f32, c1, 0x3f800000u, 7u << 16 | OpConstantComposite, t_v4f, cc, c0, c0, c0, c1};
                if (!put_n(&o, x, sizeof x / 4)) goto oom;
                decl_done = 1;
            }
            uint32_t pp = 0; for (uint32_t k = 0; k < npriv; k++) if (priv_of[k][0] == ptr_to[w[i + 1]]) pp = priv_of[k][1];
            uint32_t x[] = {5u << 16 | OpVariable, pp, w[i + 2], SCPrivate, cc};
            if (!put_n(&o, x, 5)) goto oom;
        } else if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 2] < bound && (kind[w[i + 2]] & 4)) {
            uint32_t pp = 0; for (uint32_t k = 0; k < npriv; k++) if (priv_of[k][0] == ptr_to[w[i + 1]]) pp = priv_of[k][1];
            if (!put(&o, w[i]) || !put(&o, pp) || !put_n(&o, w + i + 2, len - 2)) goto oom;
        } else if (!put_n(&o, w + i, len)) goto oom;
        i += len;
    }
    free(loc); free(ptr_sc); free(ptr_to); free(var_ty); free(kind);
    *out_nw = o.n;
    return o.w;
oom:
    snprintf(e, errn, "out of memory");
fail:
    free(loc); free(ptr_sc); free(ptr_to); free(var_ty); free(kind); free(o.w);
    return NULL;
}

static int fs_discard(const uint32_t *w, size_t nw, uint32_t *mut);
int vka_spv_fs_may_discard(const uint32_t *w, size_t nw) { return fs_discard(w, nw, NULL); }
// vka_spv_fs_strip_alpha_kill (DM_VK_ALPHA_STRIP): a pixel shader whose only discards are the alpha test's (each in a block reached only when the alpha_spec comparison
// chain says kill) has them made returns, in place (OpKill and OpReturn are one word each; only in a function returning void). 1 when it changed the module. The question it
// answers: whether PowerVR treats every such module as punch-through (no hidden surface removal) though the specialization constant leaves the test off
int vka_spv_fs_strip_alpha_kill(uint32_t *w, size_t nw) { return fs_discard(w, nw, w) == 2; }
static int fs_discard(const uint32_t *w, size_t nw, uint32_t *mut) {
    if (!w || nw < 5 || w[0] != 0x07230203) return 1;
    enum {
        OpTypeInt = 21, OpConstTrue = 41, OpConst = 43, OpDecorate = 71, OpMemberDecorate = 72,
        OpExecMode = 16, OpSelect = 169, OpIEqual = 170, OpLabel = 248, OpBranch = 249,
        OpBrCond = 250, OpSwitch = 251, OpKill = 252, OpTerminate = 4416, DecBuiltIn = 11, DecSpecId = 1, OpTypeVoid = 19, OpFunction = 54, OpRet = 253
    };
    uint32_t bound = w[3], alpha_spec = 0, nkill = 0, t_void = 0, fn_void = 0; size_t kill_at[16];
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) return 1;
        if (op == PF_Demote || op == OpTerminate) return 1;
        if (op == OpKill) nkill++;
        if (op == OpExecMode && len >= 3 && (w[i + 2] == PF_DepthReplacing || (w[i + 2] >= 14 && w[i + 2] <= 16))) return 1;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && (w[i + 3] == PF_BISampleMask || w[i + 3] == PF_BIFragDepth)) return 1;
        if (op == OpMemberDecorate && len >= 5 && w[i + 3] == DecBuiltIn && (w[i + 4] == PF_BISampleMask || w[i + 4] == PF_BIFragDepth)) return 1;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecSpecId && w[i + 3] == 1 && w[i + 1] < bound) alpha_spec = w[i + 1];
        i += len;
    }
    if (!nkill) return 0;
    if (!alpha_spec || bound > 65536 || nkill > 16) return 1;
    uint8_t *tag = calloc(bound, 1);   // 1:int, 2:nz_const, 4:true, 8:alpha_cmp, 16:alpha_pass, 32:alpha_dead
    uint16_t *preds = calloc(bound, 2);
    if (!tag || !preds) { free(tag); free(preds); return 1; }
    uint32_t kill_lbls[16], nk = 0, cur_lbl = 0, kill_void = 1;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpTypeVoid && len >= 2) t_void = w[i + 1];
        else if (op == OpFunction && len >= 5) fn_void = w[i + 1] == t_void;
        if (op == OpTypeInt && len >= 4 && w[i + 1] < bound) tag[w[i + 1]] |= 1;
        else if (op == OpConstTrue && len >= 3 && w[i + 2] < bound) tag[w[i + 2]] |= 4 | 16;
        else if (op == OpConst && len >= 4 && w[i + 1] < bound && (tag[w[i + 1]] & 1) && w[i + 2] < bound && w[i + 3] != 0) tag[w[i + 2]] |= 2;
        else if (op == OpIEqual && len >= 5 && w[i + 2] < bound && w[i + 3] < bound && w[i + 4] < bound) {
            if ((w[i + 3] == alpha_spec && (tag[w[i + 4]] & 2)) || (w[i + 4] == alpha_spec && (tag[w[i + 3]] & 2)))
                tag[w[i + 2]] |= 8;
        } else if (op == OpSelect && len >= 6 && w[i + 2] < bound && w[i + 3] < bound && w[i + 5] < bound) {
            if ((tag[w[i + 3]] & 8) && (tag[w[i + 5]] & 16)) tag[w[i + 2]] |= 16;
        } else if (op == OpLabel && len >= 2 && w[i + 1] < bound) cur_lbl = w[i + 1];
        else if (op == OpBranch && len >= 2 && w[i + 1] < bound) { if (preds[w[i + 1]] < 65000) preds[w[i + 1]]++; }
        else if (op == OpBrCond && len >= 4 && w[i + 1] < bound && w[i + 2] < bound && w[i + 3] < bound) {
            if (preds[w[i + 2]] < 65000) preds[w[i + 2]]++;
            if (preds[w[i + 3]] < 65000) preds[w[i + 3]]++;
            if (tag[w[i + 1]] & 16) tag[w[i + 3]] |= 32;
        } else if (op == OpSwitch && len >= 3) {
            if (w[i + 2] < bound && preds[w[i + 2]] < 65000) preds[w[i + 2]] += 2;
        } else if (op == OpKill) {
            if (!cur_lbl || nk >= 16) { free(tag); free(preds); return 1; }
            kill_at[nk] = i; kill_void &= fn_void != 0; kill_lbls[nk++] = cur_lbl;
        }
        i += len;
    }
    int may = 0;
    for (uint32_t k = 0; k < nk; k++) {
        uint32_t l = kill_lbls[k];
        if (!(tag[l] & 32) || preds[l] != 1) { may = 1; break; }
    }
    if (!may && mut && nk && kill_void) { for (uint32_t k = 0; k < nk; k++) mut[kill_at[k]] = 1u << 16 | OpRet; may = 2; }   // (vka_spv_fs_strip_alpha_kill)
    free(tag); free(preds);
    return may;
}

typedef enum {
    SE_NONE = 0, SE_CONST, SE_AFFINE, SE_SPEC_GLD, SE_SELECT_Z,
    SE_PTR_FUNC, SE_PTR_IN, SE_PTR_IN_COMP, SE_PTR_POS, SE_PTR_POS_COMP
} se_kind;
typedef struct {
    uint8_t kind, loc, comp;
    float mul, add, alt;
} s_expr;

static int se_eval_affine(const s_expr *e, int op, const s_expr *b, s_expr *out) {
    if (e->kind != SE_CONST && e->kind != SE_AFFINE) return 0;
    if (b && b->kind != SE_CONST && b->kind != SE_AFFINE) return 0;
    *out = *e;
    if (op == 127) { out->mul = -e->mul; out->add = -e->add; return 1; }   // OpFNegate
    if (op == 129) {   // OpFAdd
        if (e->kind == SE_CONST && b->kind == SE_CONST) { out->add = e->add + b->add; return 1; }
        if (b->kind == SE_CONST) { out->add += b->add; return 1; }
        if (e->kind == SE_CONST) { *out = *b; out->add += e->add; return 1; }
        if (e->loc == b->loc && e->comp == b->comp) { out->mul += b->mul; out->add += b->add; return 1; }
        return 0;
    }
    if (op == 131) {   // OpFSub
        if (b->kind == SE_CONST) { out->add -= b->add; return 1; }
        if (e->kind == SE_CONST) { *out = *b; out->mul = -b->mul; out->add = e->add - b->add; return 1; }
        if (e->loc == b->loc && e->comp == b->comp) { out->mul -= b->mul; out->add -= b->add; return 1; }
        return 0;
    }
    if (op == 133) {   // OpFMul
        if (b->kind == SE_CONST) { out->mul *= b->add; out->add *= b->add; return 1; }
        if (e->kind == SE_CONST) { *out = *b; out->mul *= e->add; out->add *= e->add; return 1; }
    }
    return 0;
}

void vka_spv_vs_cover(const uint32_t *w, size_t nw, vka_vs_cover *out) {
    memset(out, 0, sizeof *out);
    if (!w || nw < 5 || w[0] != 0x07230203) return;
    enum {
        OpTypeVoid = 19, OpTypeBool = 20, OpTypeStruct = 30, OpTypeFun = 33, OpConst = 43, OpConstComp = 44,
        OpStore = 62, OpVecShuf = 79, OpCompCtor = 80, OpCompExt = 81, OpCompIns = 82, OpCopyObj = 83,
        OpFNeg = 127, OpFAdd = 129, OpFSub = 131, OpFMul = 133, OpVecMulS = 142, OpSelect = 169,
        OpLabel = 248, OpReturn = 253, OpFunEnd = 56, SCFunc = 7, DecBuiltIn = 11
    };
    uint32_t bound = w[3]; if (bound > 65536) return;
    uint32_t *loc = malloc(bound * 4), *spec = malloc(bound * 4), *cint = calloc(bound, 4), *ty = calloc(bound, 4);
    uint8_t *is_int = calloc(bound, 1), *is_blk = calloc(bound, 1);
    s_expr *vec = calloc((size_t)bound * 4, sizeof *vec), *fval = calloc((size_t)bound * 4, sizeof *fval);
    uint8_t *vlen = calloc(bound, 1);
    if (!loc || !spec || !cint || !ty || !is_int || !is_blk || !vec || !fval || !vlen) goto cleanup;
    for (uint32_t i = 0; i < bound; i++) loc[i] = spec[i] = ~0u;
    uint32_t t_f32 = 0, t_v4f = 0, pos_struct = ~0u, pos_member = ~0u, pos_var = 0;
    size_t ep_at = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) goto cleanup;
        if (op == OpEntryPoint && len >= 3 && w[i + 1] == 0) ep_at = w[i + 2];
        else if (op == OpDecorate && len >= 4 && w[i + 1] < bound) {
            if (w[i + 2] == DecLocation) loc[w[i + 1]] = w[i + 3];
            else if (w[i + 2] == DecSpecId) spec[w[i + 1]] = w[i + 3];
        } else if (op == OpMemberDecorate && len >= 5 && w[i + 3] == DecBuiltIn && w[i + 4] == 0 && w[i + 1] < bound) {
            pos_struct = w[i + 1]; pos_member = w[i + 2];
        } else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; }
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32 && w[i + 1] < bound) { is_int[w[i + 1]] = 1; }
        else if (op == OpTypeVector && len >= 4 && w[i + 2] < bound && w[i + 1] < bound && w[i + 2] == t_f32) {
            ty[w[i + 1]] = w[i + 3]; if (w[i + 3] == 4) t_v4f = w[i + 1];
        } else if (op == OpTypePointer && len >= 4 && w[i + 1] < bound) {
            ty[w[i + 1]] = w[i + 3]; if (w[i + 3] == pos_struct && pos_struct != ~0u) is_blk[w[i + 1]] = 1;
        } else if (op == OpConst && len >= 4 && w[i + 1] < bound && w[i + 2] < bound) {
            if (w[i + 1] == t_f32) { float fv; memcpy(&fv, &w[i + 3], 4); vec[w[i + 2] * 4] = (s_expr){SE_CONST, 0, 0, 0.0f, fv, fv}; vlen[w[i + 2]] = 1; }
            else if (is_int[w[i + 1]]) { is_int[w[i + 2]] = 2; cint[w[i + 2]] = w[i + 3]; }
        } else if ((op == OpSpecConstantFalse || op == OpSpecConstantTrue) && len >= 3 && w[i + 2] < bound && spec[w[i + 2]] == 0) {
            vec[w[i + 2] * 4].kind = SE_SPEC_GLD; vlen[w[i + 2]] = 1;
        } else if (op == OpConstComp && len >= 4 && w[i + 2] < bound && w[i + 1] < bound && ty[w[i + 1]] >= 2 && ty[w[i + 1]] <= 4) {
            uint32_t k = ty[w[i + 1]]; vlen[w[i + 2]] = (uint8_t)k;
            for (uint32_t c = 0; c < k && 3 + c < len; c++) { uint32_t e = w[i + 3 + c]; if (e < bound) vec[w[i + 2] * 4 + c] = vec[e * 4]; }
        } else if (op == OpVariable && len >= 4 && w[i + 1] < bound && w[i + 2] < bound) {
            uint32_t id = w[i + 2], pty = w[i + 1], sc = w[i + 3];
            if (sc == SCInput && loc[id] < 16) {
                uint32_t pt = ty[pty]; uint8_t n = pt < bound && ty[pt] ? (uint8_t)ty[pt] : 4;
                vec[id * 4] = (s_expr){SE_PTR_IN, (uint8_t)loc[id], n > 4 ? 4 : n, 1.0f, 0.0f, 0.0f}; vlen[id] = 1;
            } else if (sc == 3 /* Output */ && ((pty < bound && is_blk[pty]) || ty[pty] == pos_struct)) {
                pos_var = id; vec[id * 4] = (s_expr){SE_PTR_POS, 0, 0, 0, 0, 0}; vlen[id] = 1;
            }
        }
        i += len;
    }
    if (!t_f32 || !t_v4f || !pos_var || !ep_at) goto cleanup;
    s_expr pos[4] = {0}; int labels = 0, in_ep = 0, ok_fn = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpFunction && len >= 3) { in_ep = (w[i + 2] == ep_at); if (in_ep) ok_fn = 1; }
        else if (op == OpFunEnd) in_ep = 0;
        else if (in_ep) {
            if (op == OpLabel) { if (++labels > 1) goto cleanup; }
            else if (op == OpReturn) {}
            else if ((op >= 245 && op <= 252) || op == 57 || op == 4416 || op == 5380) goto cleanup;   // branches, switch, calls, kill/demote
            else if (op == OpVariable && len >= 4 && w[i + 3] == SCFunc && w[i + 2] < bound) {
                uint32_t id = w[i + 2], pt = w[i + 1] < bound ? ty[w[i + 1]] : 0;
                uint8_t k = pt < bound && ty[pt] >= 1 && ty[pt] <= 4 ? (uint8_t)ty[pt] : 1;
                vec[id * 4].kind = SE_PTR_FUNC; vec[id * 4].comp = k; vlen[id] = k;
            } else if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 5 && w[i + 2] < bound && w[i + 3] < bound) {
                uint32_t id = w[i + 2], base = w[i + 3]; s_expr be = vec[base * 4];
                if (be.kind == SE_PTR_IN && len == 5 && w[i + 4] < bound && is_int[w[i + 4]] == 2 && cint[w[i + 4]] < 4) {
                    vec[id * 4] = (s_expr){SE_PTR_IN_COMP, be.loc, (uint8_t)cint[w[i + 4]], 1.0f, 0.0f, 0.0f}; vlen[id] = 1;
                } else if (be.kind == SE_PTR_POS && w[i + 4] < bound && is_int[w[i + 4]] == 2 && cint[w[i + 4]] == pos_member) {
                    if (len == 5) { vec[id * 4] = (s_expr){SE_PTR_POS, 0, 4, 0, 0, 0}; vlen[id] = 1; }
                    else if (len == 6 && w[i + 5] < bound && is_int[w[i + 5]] == 2 && cint[w[i + 5]] < 4) {
                        vec[id * 4] = (s_expr){SE_PTR_POS_COMP, 0, (uint8_t)cint[w[i + 5]], 0, 0, 0}; vlen[id] = 1;
                    }
                }
            } else if (op == OpLoad && len >= 4 && w[i + 2] < bound && w[i + 3] < bound) {
                uint32_t id = w[i + 2], ptr = w[i + 3]; s_expr pe = vec[ptr * 4];
                if (pe.kind == SE_PTR_IN_COMP) {
                    vec[id * 4] = (s_expr){SE_AFFINE, pe.loc, pe.comp, 1.0f, 0.0f, 0.0f}; vlen[id] = 1;
                } else if (pe.kind == SE_PTR_IN) {
                    vlen[id] = pe.comp;
                    for (uint8_t c = 0; c < pe.comp; c++) vec[id * 4 + c] = (s_expr){SE_AFFINE, pe.loc, c, 1.0f, 0.0f, 0.0f};
                } else if (pe.kind == SE_PTR_FUNC) {
                    uint8_t n = vlen[ptr]; vlen[id] = n;
                    for (uint8_t c = 0; c < n; c++) vec[id * 4 + c] = fval[ptr * 4 + c];
                } else if (pe.kind == SE_PTR_POS && pe.comp == 4) {
                    vlen[id] = 4; for (int c = 0; c < 4; c++) vec[id * 4 + c] = pos[c];
                } else if (pe.kind == SE_PTR_POS_COMP && pe.comp < 4) {
                    vlen[id] = 1; vec[id * 4] = pos[pe.comp];
                }
            } else if (op == OpStore && len >= 3 && w[i + 1] < bound && w[i + 2] < bound) {
                uint32_t ptr = w[i + 1], val = w[i + 2]; s_expr pe = vec[ptr * 4];
                if (pe.kind == SE_PTR_FUNC) {
                    for (uint8_t c = 0; c < vlen[ptr]; c++) fval[ptr * 4 + c] = (c < vlen[val]) ? vec[val * 4 + c] : (s_expr){0};
                } else if (pe.kind == SE_PTR_POS && pe.comp == 4) {
                    for (int c = 0; c < 4; c++) pos[c] = (c < vlen[val]) ? vec[val * 4 + c] : (s_expr){0};
                } else if (pe.kind == SE_PTR_POS_COMP && pe.comp < 4) {
                    pos[pe.comp] = vec[val * 4];
                }
            } else if (op == OpCopyObj && len >= 4 && w[i + 2] < bound && w[i + 3] < bound) {
                vlen[w[i + 2]] = vlen[w[i + 3]];
                for (int c = 0; c < 4; c++) vec[w[i + 2] * 4 + c] = vec[w[i + 3] * 4 + c];
            } else if (op == OpCompExt && len >= 5 && w[i + 2] < bound && w[i + 3] < bound && w[i + 4] < vlen[w[i + 3]]) {
                vec[w[i + 2] * 4] = vec[w[i + 3] * 4 + w[i + 4]]; vlen[w[i + 2]] = 1;
            } else if (op == OpCompIns && len >= 6 && w[i + 2] < bound && w[i + 3] < bound && w[i + 4] < bound && w[i + 5] < 4) {
                vlen[w[i + 2]] = vlen[w[i + 4]];
                for (int c = 0; c < 4; c++) vec[w[i + 2] * 4 + c] = vec[w[i + 4] * 4 + c];
                vec[w[i + 2] * 4 + w[i + 5]] = vec[w[i + 3] * 4];
            } else if (op == OpCompCtor && len >= 4 && w[i + 2] < bound && len - 3 <= 4) {
                uint8_t k = 0;
                for (size_t j = 3; j < len && k < 4; j++) {
                    uint32_t s = w[i + j]; if (s >= bound) break;
                    uint8_t sn = vlen[s] ? vlen[s] : 1;
                    for (uint8_t c = 0; c < sn && k < 4; c++) vec[w[i + 2] * 4 + k++] = vec[s * 4 + c];
                }
                vlen[w[i + 2]] = k;
            } else if (op == OpVecShuf && len >= 5 && w[i + 2] < bound && w[i + 3] < bound && w[i + 4] < bound && len - 5 <= 4) {
                uint32_t id = w[i + 2], va = w[i + 3], vb = w[i + 4], na = vlen[va]; vlen[id] = (uint8_t)(len - 5);
                for (size_t c = 0; c < len - 5; c++) {
                    uint32_t idx = w[i + 5 + c];
                    if (idx < na) vec[id * 4 + c] = vec[va * 4 + idx];
                    else if (idx != ~0u && idx - na < vlen[vb]) vec[id * 4 + c] = vec[vb * 4 + (idx - na)];
                }
            } else if ((op == OpFNeg || op == OpFAdd || op == OpFSub || op == OpFMul) && len >= 4 && w[i + 2] < bound && w[i + 3] < bound) {
                uint32_t id = w[i + 2], a = w[i + 3], b = (op != OpFNeg && len >= 5) ? w[i + 4] : 0;
                if (op != OpFNeg && b >= bound) { i += len; continue; }
                uint8_t n = vlen[a] ? vlen[a] : 1; vlen[id] = n;
                for (uint8_t c = 0; c < n; c++) {
                    s_expr r = {0};
                    if (se_eval_affine(&vec[a * 4 + c], (int)op, b ? &vec[b * 4 + (vlen[b] > 1 ? c : 0)] : NULL, &r)) vec[id * 4 + c] = r;
                }
            } else if (op == OpVecMulS && len >= 5 && w[i + 2] < bound && w[i + 3] < bound && w[i + 4] < bound) {
                uint32_t id = w[i + 2], a = w[i + 3], sc = w[i + 4];
                vlen[id] = vlen[a];
                for (uint8_t c = 0; c < vlen[a]; c++) { s_expr r = {0}; if (se_eval_affine(&vec[a * 4 + c], OpFMul, &vec[sc * 4], &r)) vec[id * 4 + c] = r; }
            } else if (op == OpExtInst && len >= 8 && w[i + 4] == 50 /* GLSL Fma */ && w[i + 2] < bound) {
                uint32_t id = w[i + 2], a = w[i + 5], b = w[i + 6], c = w[i + 7];
                if (a < bound && b < bound && c < bound) {
                    s_expr m = {0}, r = {0}; vlen[id] = vlen[a] ? vlen[a] : 1;
                    for (uint8_t k = 0; k < vlen[id]; k++)
                        if (se_eval_affine(&vec[a * 4 + k], OpFMul, &vec[b * 4 + (vlen[b] > 1 ? k : 0)], &m)
                            && se_eval_affine(&m, OpFAdd, &vec[c * 4 + (vlen[c] > 1 ? k : 0)], &r)) vec[id * 4 + k] = r;
                }
            } else if (op == OpSelect && len >= 6 && w[i + 2] < bound && w[i + 3] < bound && w[i + 4] < bound && w[i + 5] < bound) {
                uint32_t id = w[i + 2], cond = w[i + 3], t = w[i + 4], f = w[i + 5];
                if (vec[cond * 4].kind == SE_SPEC_GLD && vec[t * 4].kind == SE_CONST && vec[f * 4].kind == SE_CONST) {
                    vec[id * 4] = (s_expr){SE_SELECT_Z, 0, 0, 0.0f, vec[f * 4].add, vec[t * 4].add}; vlen[id] = 1;
                }
            }
        }
        i += len;
    }
    if (!ok_fn || pos[3].kind != SE_CONST || !(pos[3].add > 0.0f)) goto cleanup;
    if ((pos[0].kind != SE_AFFINE && pos[0].kind != SE_CONST) || (pos[1].kind != SE_AFFINE && pos[1].kind != SE_CONST)) goto cleanup;
    if (pos[2].kind != SE_CONST && pos[2].kind != SE_SELECT_Z) goto cleanup;
    uint8_t have_loc = 0, aloc = 0, amask = 0;
    for (int c = 0; c < 2; c++) {
        if (pos[c].kind == SE_AFFINE) {
            if (have_loc && pos[c].loc != aloc) goto cleanup;
            aloc = pos[c].loc; have_loc = 1; amask |= (uint8_t)(1u << c);
            out->in_comp[c] = pos[c].comp;
        }
        out->mul[c] = pos[c].mul; out->add[c] = pos[c].add;
    }
    if (!have_loc) goto cleanup;
    out->w = pos[3].add;
    out->gl_depth_branch = (pos[2].kind == SE_SELECT_Z);
    out->z_vk = pos[2].add;
    out->z_gl = pos[2].kind == SE_SELECT_Z ? pos[2].alt : pos[2].add;
    out->attr_loc = aloc; out->attr_mask = amask; out->ok = 1;
cleanup:
    free(loc); free(spec); free(cint); free(ty); free(is_int); free(is_blk); free(vec); free(fval); free(vlen);
}
// vka_spv_relax (DM_VK_FP16, an experiment: what would 16-bit floats give on PowerVR): the result of every float operation in a pixel module (stages 1) or a pixel or
// compute module (stages 2) decorated RelaxedPrecision, which lets the driver run it at 16 bits: arithmetic, GLSL.std.450 functions, composites, selects, phis,
// derivatives and texture samples. Loads, conversions and bit casts stay 32 bits (packed data, gl_FragCoord); a module with a vertex-like entry point is left alone
// (positions). A malloc'd copy (*out_nw words, *count results decorated); NULL when there is nothing to do or the module is not understood
// shortcut: all or nothing per module, no check of what a value is used for (texture coordinates of big textures lose precision); upgrade to a per-use analysis if it pays
static int relax_pre(uint32_t op) { switch (op) { case 2: case 3: case 4: case 5: case 6: case 7: case 8: case 10: case 11: case 14: case 15: case 16: case 17: case 71: case 72:
    case 73: case 74: case 75: case 317: case 330: case 331: case 332: case 5632: case 5633: return 1; } return 0; }
static int relax_op(uint32_t op) { return op == 12 || op == 127 || op == 129 || op == 131 || op == 133 || op == 136 || op == 138 || op == 141 || (op >= 142 && op <= 148) ||
    (op >= 77 && op <= 82) || op == 169 || op == 245 || (op >= 87 && op <= 98) || (op >= 207 && op <= 215); }
uint32_t *vka_spv_relax(const uint32_t *w, size_t nw, int stages, size_t *out_nw, size_t *count) {
    if (nw < 5 || w[0] != 0x07230203 || w[3] > (1u << 24)) return NULL;
    uint32_t bound = w[3]; uint8_t *isf = calloc(bound ? bound : 1, 1); if (!isf) return NULL;
    size_t at = 0, n = 0; int ok = 0, bad = 0, infn = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (!len || i + len > nw) { bad = 1; break; }
        if (op == 15 && len >= 2) { if (w[i + 1] == 4 || (stages >= 2 && w[i + 1] == 5)) ok = 1; else bad = 1; }
        else if (op == 22 && len >= 3 && w[i + 1] < bound && w[i + 2] == 32) isf[w[i + 1]] = 1;
        else if ((op == 23 || op == 24) && len >= 4 && w[i + 1] < bound && w[i + 2] < bound && isf[w[i + 2]]) isf[w[i + 1]] = 1;
        if (!at && !relax_pre(op)) at = i;
        if (op == 54) infn = 1;
        if (infn && relax_op(op) && len >= 3 && w[i + 1] < bound && isf[w[i + 1]]) n++;
        i += len;
    }
    uint32_t *o = !bad && ok && n && at ? malloc((nw + 3 * n) * 4) : NULL;
    if (!o) { free(isf); return NULL; }
    memcpy(o, w, at * 4); size_t k = at; infn = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == 54) infn = 1;
        if (infn && relax_op(op) && len >= 3 && w[i + 1] < bound && isf[w[i + 1]]) { o[k++] = 3u << 16 | 71; o[k++] = w[i + 2]; o[k++] = 0; }
        i += len;
    }
    memcpy(o + k, w + at, (nw - at) * 4); k += nw - at;
    free(isf); *out_nw = k; *count = n; return o;
}

// (upstream moceure a15d676b, v0.3.52-preview) A later EQUAL depth pass may compare this pixel shader's FragDepth with a value another shader calculated: NoContraction on
// the scalar arithmetic feeding a direct FragDepth store keeps the guest's rounding (an explicit fma stays fused). TotK writes a material class into D16 and its
// lighting pass takes an exact match (TOTKDroid 1ff1c7b4b2). NULL: nothing to do
uint32_t *vka_spv_precise_depth(const uint32_t *w, size_t nw, size_t *out_count) {
    enum { ExtInstImport = 11, FNegate = 127, FAdd = 129, FSub = 131, FMul = 133, FDiv = 136,
           GLSLstd450Fma = 50, NoContraction = 42, CompositeExtract = 81 };
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > 0x3fffff) return NULL;
    uint32_t bound = w[3], glsl = 0, depth = 0;
    size_t insert = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || len > nw - i) return NULL;
        if (op == OpFunction) break;
        if (op == ExtInstImport && len == 6 && !memcmp(w + i + 2, "GLSL.std.450", 13)) glsl = w[i+1];
        if (op == OpDecorate && len == 4 && w[i+2] == DecBuiltIn && w[i+3] == PF_BIFragDepth) {
            insert = i;
            depth = w[i+1];
        }
        i += len;
    }
    if (!depth || depth >= bound) return NULL;
    // (ours) last: operands after first that are ids (CompositeExtract: only its composite); load: the variable an OpLoad reads, followed into every value stored to it
    // (dmsh stores FragDepth from a register variable, never the arithmetic directly)
    struct expr { size_t offset; uint32_t load; unsigned short last; unsigned char first, stride, arithmetic, precise, seen; };
    struct expr *expr = calloc(bound, sizeof *expr);
    uint32_t *queue = malloc((size_t)bound * sizeof *queue), *out = NULL, *st = malloc((nw / 3 + 1) * 2 * sizeof *st);
    size_t size = 0, additions = 0, nst = 0;
    if (!expr || !queue || !st) goto done;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || len > nw - i) goto done;
        if (op == OpDecorate && len == 3 && w[i+2] == NoContraction && w[i+1] < bound)
            expr[w[i+1]].precise = 1;
        if (op == OpStore && len >= 3 && w[i+1] == depth && w[i+2] < bound && !expr[w[i+2]].seen) {
            expr[w[i+2]].seen = 1;
            queue[size++] = w[i+2];
        }
        if (op == OpStore && len >= 3) { st[nst++] = w[i+1]; st[nst++] = w[i+2]; }
        unsigned first = 0, stride = 1, arithmetic = 0, last = len, load = 0;
        if ((op == FAdd || op == FSub || op == FMul || op == FDiv) && len == 5) {
            first = 3; arithmetic = 1;
        } else if (op == OpExtInst && len == 8 && glsl && w[i+3] == glsl && w[i+4] == GLSLstd450Fma) {
            first = 5; arithmetic = 1;
        } else if (op == OpExtInst && len >= 6 && glsl && w[i+3] == glsl) first = 5;
        else if ((op == FNegate || op == OpCopyObject) && len == 4) first = 3;
        else if (op == OpSelect && len == 6) first = 4;
        else if (op == OpPhi && len >= 5) { first = 3; stride = 2; }
        else if (op == OpCompositeConstruct && len >= 4) first = 3;
        else if (op == CompositeExtract && len >= 5) { first = 3; last = 4; }
        else if (op == OpLoad && len >= 4) load = w[i+3];
        if ((first || load) && w[i+2] < bound) {
            struct expr *e = &expr[w[i+2]];
            e->offset = i; e->first = first; e->stride = stride; e->last = last; e->arithmetic = arithmetic; e->load = load;
        }
        i += len;
    }
    for (size_t q = 0; q < size; q++) {
        const struct expr *e = &expr[queue[q]];
        if (e->load) {
            for (size_t k = 0; k < nst; k += 2)
                if (st[k] == e->load && st[k+1] < bound && !expr[st[k+1]].seen) { expr[st[k+1]].seen = 1; queue[size++] = st[k+1]; }
            continue;
        }
        if (!e->first) continue;
        if (e->arithmetic && !e->precise) additions++;
        for (unsigned j = e->first; j < e->last; j += e->stride) {
            uint32_t id = w[e->offset+j];
            if (id >= bound || expr[id].seen) continue;
            expr[id].seen = 1;
            queue[size++] = id;
        }
    }
    if (!additions || nw > SIZE_MAX / sizeof *out - 3 * additions) goto done;
    out = malloc((nw + 3 * additions) * sizeof *out);
    if (!out) goto done;
    memcpy(out, w, insert * sizeof *out);
    size_t pos = insert;
    for (size_t q = 0; q < size; q++) {
        uint32_t id = queue[q];
        if (expr[id].arithmetic && !expr[id].precise) {
            out[pos++] = (3u << 16) | OpDecorate; out[pos++] = id; out[pos++] = NoContraction;
        }
    }
    memcpy(out + pos, w + insert, (nw - insert) * sizeof *out);
    *out_count = nw + 3 * additions;
done:
    free(expr); free(queue); free(st);
    return out;
}
// DM_VK_TERRAIN_FAST (diagnostic): Ocarina's ground shader (key 2a712d1a62f11442) skips its 12-block material choice when a splat value exceeds 0.50186 (bits
// 0x3f0079f3, its first OpFOrdGreaterThan against that constant), into a special path with material coordinates 0 and id 160 (not a one-material shortcut).
// The compare gets a new constant `thr`. NULL: pattern not found
uint32_t *vka_spv_terrain_fast(const uint32_t *w, size_t nw, float thr, size_t *out_nw) {
    enum { OpFOrdGreaterThan = 186 };
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > 0x3fffff) return NULL;
    uint32_t c = 0, type = 0, id = w[3], bits; memcpy(&bits, &thr, 4);
    size_t fn = 0, cmp = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || len > nw - i) return NULL;
        if (!fn && op == OpConstant && len == 4 && w[i + 3] == 0x3f0079f3 && !c) { type = w[i + 1]; c = w[i + 2]; }
        if (!fn && op == OpFunction) fn = i;
        if (fn && c && op == OpFOrdGreaterThan && len == 5 && w[i + 4] == c) { cmp = i; break; }
        i += len;
    }
    if (!cmp) return NULL;
    uint32_t *o = malloc((nw + 4) * 4);
    if (!o) return NULL;
    memcpy(o, w, fn * 4);
    o[3] = id + 1;
    o[fn] = 4u << 16 | OpConstant; o[fn + 1] = type; o[fn + 2] = id; o[fn + 3] = bits;
    memcpy(o + fn + 4, w + fn, (nw - fn) * 4);
    o[cmp + 4 + 4] = id;
    *out_nw = nw + 4;
    return o;
}
// DM_VK_TERRAIN_SKIP: a Grad sample whose image variable, coordinate and gradients equal (OpFOrdEqual, all components) those of an earlier Grad sample of the
// same variable in the same block reuses that result instead of sampling: OpPhi(earlier result | sample in a branch). Bit-exact by construction (explicit
// gradients, same inputs). Ocarina's ground shader samples 3 materials from tcb_8 / tcb_A; where materials 2/3 repeat material 1, 4 of 6 samples drop.
// Counting (cnt_set != UINT32_MAX, DM_VK_TERRAIN_SKIP=2): a storage buffer at cnt_set / cnt_binding gets atomic adds at word cnt_base + 32 * k + (bits of the
// coordinate's x & 31), k 0 = invocations reaching the first site, k = 1 + site = samples still taken there; EarlyFragmentTests added unless the module may
// discard or writes depth / sample mask / stencil (then the adds also count hidden fragments, the shares stay). A diagnostic: the adds cost.
// shortcut: refuses modules with OpPhi (block splitting would need predecessor renaming) and skips samples in a loop header block, fine for dmsh's ground shader
uint32_t *vka_spv_sample_reuse(const uint32_t *w, size_t nw, uint32_t cnt_set, uint32_t cnt_binding, uint32_t cnt_base, size_t *out_nw, int *count) {
    enum { OpLogicalAnd = 167, OpAll = 155, OpFOrdEqual = 180, OpCompositeExtract = 81, OpAtomicIAdd = 234, OpBitwiseAnd = 199, OpIAdd = 128, DecBlock = 2,
           DecArrayStride = 6, DecOffset = 35, SCStorageBuffer = 12, EarlyTests = 9 };
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > 0x3fffff) return NULL;
    int cnt = cnt_set != UINT32_MAX, noearly = 0;
    uint32_t bound = w[3], tbool = 0, tu32 = 0;
    uint32_t *type = calloc(bound, 4), *var = calloc(bound, 4), *bvec = calloc(bound, 4), *vecn = calloc(bound, 4), *vcomp = calloc(bound, 4), *out = NULL;
    size_t nsamp = 0, *samp = malloc((nw / 8 + 1) * sizeof *samp), *ref = malloc((nw / 8 + 1) * sizeof *ref);
    size_t ep = 0, xm = 0, annot = 0, fn0 = 0; int neps = 0, early = 0;
    if (!type || !var || !bvec || !vecn || !vcomp || !samp || !ref) goto done;
    int fn = 0; size_t first[8], blk = 0; int nfirst = 0;   // per block: the first Grad sample of each image variable (at most 8 kept)
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || len > nw - i || op == OpPhi) goto done;
        if (op == OpLoopMerge) while (nsamp && samp[nsamp - 1] > blk) nsamp--;   // the merge must stay in the header: no split there
        if (op == OpEntryPoint) { ep = i; neps++; }
        if (op == OpExecutionMode && len >= 3) { if (!xm) xm = i; if (w[i + 2] == EarlyTests) early = 1; if (w[i + 2] == PF_DepthReplacing || (w[i + 2] >= 14 && w[i + 2] <= 16)) noearly = 1; }
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && (w[i + 3] == PF_BIFragDepth || w[i + 3] == PF_BISampleMask || w[i + 3] == PF_BIStencilRef)) noearly = 1;
        if (op == OpKill || op == OpTerminateInvocation || op == PF_Demote) noearly = 1;
        if (is_annot(op) && !annot) annot = i;
        if (op == OpFunction) { fn = 1; if (!fn0) fn0 = i; }
        if (op == OpTypeBool && len == 2) tbool = w[i + 1];
        if (op == OpTypeInt && len == 4 && w[i + 2] == 32 && !w[i + 3] && !tu32) tu32 = w[i + 1];
        if (op == OpTypeVector && len == 4 && w[i + 1] < bound && w[i + 2] < bound) {
            vecn[w[i + 1]] = w[i + 3]; vcomp[w[i + 1]] = w[i + 2];
            if (w[i + 2] == tbool && w[i + 3] < 8) bvec[w[i + 3]] = w[i + 1];
        }
        if (fn && !no_result(op) && len >= 3 && w[i + 2] < bound) type[w[i + 2]] = w[i + 1];
        if (op == OpLoad && len >= 4 && w[i + 2] < bound) var[w[i + 2]] = w[i + 3];
        if (op == OpLabel) { nfirst = 0; blk = i; }
        if (op == OpImageSampleExplicitLod && len == 8 && w[i + 5] == 4 && w[i + 3] < bound && var[w[i + 3]]) {   // Grad only
            size_t hit = 0;
            for (int k = 0; k < nfirst && !hit; k++) {
                const uint32_t *f = w + first[k];
                if (var[f[3]] == var[w[i + 3]] && f[1] == w[i + 1] && type[f[4]] == type[w[i + 4]] && type[f[6]] == type[w[i + 6]] && type[f[7]] == type[w[i + 7]]) hit = first[k];
            }
            if (hit && bvec[vecn[type[w[i + 4]]]] && bvec[vecn[type[w[i + 6]]]] && bvec[vecn[type[w[i + 7]]]]) { samp[nsamp] = i; ref[nsamp++] = hit; }
            else if (!hit && nfirst < 8) first[nfirst++] = i;
        }
        i += len;
    }
    if (!nsamp) goto done;
    if (cnt && (w[1] < 0x10300 || neps != 1 || !xm || !annot || !tu32 || !fn0)) goto done;   // counting asked and not possible: no rewrite (the caller logs it)
    if (nsamp > 8) nsamp = 8;   // (the counters' words: 32 × (1 + 8))
    enum { PER = 3 * 5 + 3 * 4 + 2 * 5 + 3 + 4 + 2 + 2 + 2 + 7, CPER = 5 + 4 + 5 + 2 * (5 + 6 + 7) + 4 };   // equals, alls, ands, merge, branch, label, branch, label, phi; counting
    out = malloc((nw + (PER + CPER) * nsamp + 80) * 4);
    if (!out) goto done;
    uint32_t id = bound, cur = 0, buf = 0, pel = 0, c0 = 0, c1 = 0, c31 = 0, cb = 0, sb[8] = {0}, rta = 0, st = 0, pst = 0;
    if (cnt) { buf = id++; pel = id++; c0 = id++; c1 = id++; c31 = id++; cb = id++; rta = id++; st = id++; pst = id++; for (size_t k = 0; k < nsamp; k++) sb[k] = id++; }
    size_t o = 0, s = 0;
    for (size_t i = 0; i < nw;) {
        uint32_t len = i < 5 ? 5 : w[i] >> 16;
        if (cnt && i == ep && w[1] >= 0x10400) { memcpy(out + o, w + i, len * 4); out[o] += 1u << 16; o += len; out[o++] = buf; i += len; continue; }   // (1.4 on: every global it uses is an interface)
        if (cnt && i == xm && !early && !noearly) { out[o++] = 3u << 16 | OpExecutionMode; out[o++] = w[ep + 2]; out[o++] = EarlyTests; }
        if (cnt && i == annot) {
            uint32_t d[] = { 4u << 16 | OpDecorate, rta, DecArrayStride, 4, 5u << 16 | OpMemberDecorate, st, 0, DecOffset, 0, 3u << 16 | OpDecorate, st, DecBlock,
                             4u << 16 | OpDecorate, buf, DecDescriptorSet, cnt_set, 4u << 16 | OpDecorate, buf, DecBinding, cnt_binding };
            memcpy(out + o, d, sizeof d); o += sizeof d / 4;
        }
        if (cnt && i == fn0) {
            uint32_t d[] = { 3u << 16 | OpTypeRuntimeArray, rta, tu32, 3u << 16 | OpTypeStruct, st, rta, 4u << 16 | OpTypePointer, pst, SCStorageBuffer, st,
                             4u << 16 | OpTypePointer, pel, SCStorageBuffer, tu32, 4u << 16 | OpVariable, pst, buf, SCStorageBuffer,
                             4u << 16 | OpConstant, tu32, c0, 0, 4u << 16 | OpConstant, tu32, c1, 1, 4u << 16 | OpConstant, tu32, c31, 31, 4u << 16 | OpConstant, tu32, cb, cnt_base };
            memcpy(out + o, d, sizeof d); o += sizeof d / 4;
            for (size_t k = 0; k < nsamp; k++) { out[o++] = 4u << 16 | OpConstant; out[o++] = tu32; out[o++] = sb[k]; out[o++] = cnt_base + 32 * (uint32_t)(k + 1); }
        }
        if (i >= 5 && (w[i] & 0xffff) == OpLabel) cur = w[i + 1];
        if (s < nsamp && i == samp[s]) {
            const uint32_t *f = w + ref[s]; uint32_t eq[3], a[3], ops[3] = { 4, 6, 7 }, ln = 0;
            if (cnt) {   // the counter lane: the coordinate's x bits & 31 (spreads the adds over 32 words)
                uint32_t x = id++, xb = id++; ln = id++;
                out[o++] = 5u << 16 | OpCompositeExtract; out[o++] = vcomp[type[w[i + 4]]]; out[o++] = x; out[o++] = w[i + 4]; out[o++] = 0;
                out[o++] = 4u << 16 | OpBitcast; out[o++] = tu32; out[o++] = xb; out[o++] = x;
                out[o++] = 5u << 16 | OpBitwiseAnd; out[o++] = tu32; out[o++] = ln; out[o++] = xb; out[o++] = c31;
                if (s == 0) {
                    uint32_t ix = id++, pp = id++, r0 = id++;
                    out[o++] = 5u << 16 | OpIAdd; out[o++] = tu32; out[o++] = ix; out[o++] = cb; out[o++] = ln;
                    out[o++] = 6u << 16 | OpAccessChain; out[o++] = pel; out[o++] = pp; out[o++] = buf; out[o++] = c0; out[o++] = ix;
                    out[o++] = 7u << 16 | OpAtomicIAdd; out[o++] = tu32; out[o++] = r0; out[o++] = pp; out[o++] = c1; out[o++] = c0; out[o++] = c1;
                }
            }
            for (int k = 0; k < 3; k++) {
                uint32_t t = type[w[i + ops[k]]];
                eq[k] = id++; a[k] = id++;
                out[o++] = 5u << 16 | OpFOrdEqual; out[o++] = bvec[vecn[t]]; out[o++] = eq[k]; out[o++] = w[i + ops[k]]; out[o++] = f[ops[k]];
                out[o++] = 4u << 16 | OpAll; out[o++] = tbool; out[o++] = a[k]; out[o++] = eq[k];
            }
            uint32_t a01 = id++, same = id++, T = id++, M = id++, r = id++;
            out[o++] = 5u << 16 | OpLogicalAnd; out[o++] = tbool; out[o++] = a01; out[o++] = a[0]; out[o++] = a[1];
            out[o++] = 5u << 16 | OpLogicalAnd; out[o++] = tbool; out[o++] = same; out[o++] = a01; out[o++] = a[2];
            out[o++] = 3u << 16 | OpSelectionMerge; out[o++] = M; out[o++] = 0;
            out[o++] = 4u << 16 | OpBranchConditional; out[o++] = same; out[o++] = M; out[o++] = T;
            out[o++] = 2u << 16 | OpLabel; out[o++] = T;
            memcpy(out + o, w + i, 32); out[o + 2] = r; o += 8;
            if (cnt) {
                uint32_t ix = id++, pp = id++, r1 = id++;
                out[o++] = 5u << 16 | OpIAdd; out[o++] = tu32; out[o++] = ix; out[o++] = sb[s]; out[o++] = ln;
                out[o++] = 6u << 16 | OpAccessChain; out[o++] = pel; out[o++] = pp; out[o++] = buf; out[o++] = c0; out[o++] = ix;
                out[o++] = 7u << 16 | OpAtomicIAdd; out[o++] = tu32; out[o++] = r1; out[o++] = pp; out[o++] = c1; out[o++] = c0; out[o++] = c1;
            }
            out[o++] = 2u << 16 | OpBranch; out[o++] = M;
            out[o++] = 2u << 16 | OpLabel; out[o++] = M;
            out[o++] = 7u << 16 | OpPhi; out[o++] = w[i + 1]; out[o++] = w[i + 2]; out[o++] = f[2]; out[o++] = cur; out[o++] = r; out[o++] = T;
            cur = M; s++;
        } else { memcpy(out + o, w + i, len * 4); o += len; }
        i += len;
    }
    out[3] = id; *out_nw = o; *count = (int)nsamp;
done:
    free(type); free(var); free(bvec); free(vecn); free(vcomp); free(samp); free(ref);
    return out;
}
// DM_OOT_LIGHT_CAP: Ocarina's lit pixel shaders loop over a cluster's lights `min(count, c[452]) + 1` times (count from the light list in storage buffer s0, word 452 =
// [113].x of a uniform block bit-cast to int: TerrainGround 2a712d1a62f11442 reads it from fp_c6, NVN slot 3). Each such SMin gets a second SMin against cap - 1 in front, so a
// pixel runs at most `cap` lights: the first ones of its cluster's list. *binding: that uniform block's binding (UINT32_MAX: no such loop). cap <= 0 only finds it. Returns the
// malloc'd module (*out_nw words), NULL when nothing is rewritten
uint32_t *vka_spv_light_cap(const uint32_t *w, size_t nw, int cap, size_t *out_nw, uint32_t *binding) {
    enum { OpExtInstImport = 11, GlslSMin = 39 };
    *binding = UINT32_MAX;
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > 0x3fffff) return NULL;
    uint32_t bound = w[3], c0 = 0, c113 = 0, glsl = 0, itype = 0, nsite = 0, site[16];
    uint8_t *k = calloc(bound, 1); uint32_t *bnd = calloc(bound, 4);   // k: 1 Uniform variable, 2 its [0][113][0], 3 that loaded, 4 bit-cast; bnd: a variable's binding + 1
    if (!k || !bnd) { free(k); free(bnd); return NULL; }
    size_t fn = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || len > nw - i) { nsite = 0; break; }
        const uint32_t *a = w + i + 1;
        if (op == OpExtInstImport && len >= 3 && !memcmp(a + 1, "GLSL.std.450", 12)) glsl = a[0];
        else if (op == OpDecorate && len >= 4 && a[0] < bound && a[1] == DecBinding) bnd[a[0]] = a[2] + 1;
        else if (!fn && op == OpConstant && len == 4 && a[1] < bound) { if (a[2] == 0 && !c0) c0 = a[1]; if (a[2] == 113 && !c113) c113 = a[1]; }
        else if (op == OpVariable && len >= 4 && a[1] < bound && a[2] == SCUniform) k[a[1]] = 1;
        else if (op == OpFunction && !fn) fn = i;
        else if (fn && op == OpAccessChain && len == 7 && a[1] < bound && a[2] < bound && k[a[2]] == 1 && a[3] == c0 && a[4] == c113 && a[5] == c0) { k[a[1]] = 2; if (*binding == UINT32_MAX && bnd[a[2]]) *binding = bnd[a[2]] - 1; }
        else if (fn && op == OpLoad && len >= 4 && a[1] < bound && a[2] < bound && k[a[2]] == 2) k[a[1]] = 3;
        else if (fn && op == OpBitcast && len == 4 && a[1] < bound && a[2] < bound && k[a[2]] == 3) k[a[1]] = 4;
        else if (fn && op == OpExtInst && len == 7 && glsl && a[2] == glsl && a[3] == GlslSMin && a[5] < bound && k[a[5]] == 4 && nsite < 16) { site[nsite++] = (uint32_t)i; itype = a[0]; }
        i += len;
    }
    free(k); free(bnd);
    if (!nsite) *binding = UINT32_MAX;
    if (cap <= 0 || !nsite || !fn) return NULL;
    // shortcut: matches SMin(x, the word) with the word second, the order the translator writes; add the swapped form if a shader with the loop shows none
    uint32_t *o = malloc((nw + 4 + 7 * nsite) * 4);
    if (!o) return NULL;
    uint32_t cid = bound, nid = bound + 1;
    memcpy(o, w, fn * 4);
    o[3] = bound + 1 + nsite;
    size_t p = fn; o[p++] = 4u << 16 | OpConstant; o[p++] = itype; o[p++] = cid; o[p++] = (uint32_t)(cap - 1);
    size_t from = fn;
    for (uint32_t s = 0; s < nsite; s++) {
        memcpy(o + p, w + from, (site[s] - from) * 4); p += site[s] - from;
        const uint32_t *a = w + site[s] + 1;   // %new = SMin(word, cap - 1) in front, then the game's SMin reads %new
        // cap 1 (DM_OOT_SUN_ONLY, M34): the game's SMin becomes the constant 0 itself. SMin(count, SMin(word, 0)) stays dynamic for the compiler, the constant folds the
        // whole loop to its first light (the sun): PowerVR 26.1 pbcap, 5 model pixel shaders 127-145 -> 82-97 temps, code -38..-47% (bcdec/ANALYSE-TUNNEL-...-2026-12-02.md)
        if (cap == 1) { o[p++] = 4u << 16 | OpCopyObject; o[p++] = itype; o[p++] = a[1]; o[p++] = cid; from = site[s] + 7; continue; }
        o[p++] = 7u << 16 | OpExtInst; o[p++] = itype; o[p++] = nid; o[p++] = glsl; o[p++] = GlslSMin; o[p++] = a[5]; o[p++] = cid;
        memcpy(o + p, w + site[s], 7 * 4); o[p + 6] = nid++; p += 7; from = site[s] + 7;
    }
    memcpy(o + p, w + from, (nw - from) * 4); p += nw - from;
    *out_nw = p;
    return o;
}

// vka_spv_no_int64: a module that declares 64-bit integers only to make a physical-storage-buffer pointer from two 32-bit words, for a device without shaderInt64. The translator
// writes such a pointer as %u64 = OpBitcast %ulong %uvec2 (the two words), %p = OpConvertUToPtr %ptr %u64, and declares the Int64 capability for that one type. Qualcomm's
// driver on the Adreno 740 (512.676, Vulkan 1.3.128) has no shaderInt64 and refuses every pipeline of such a module (-13): Kirby and the Forgotten Land - Nintendo Switch 2
// Edition's Star-Crossed World draws, 7,739 modules of its library and 61% of its draws skipped. SPIR-V 1.5 lets OpBitcast make the pointer from the 2-component 32-bit vector
// directly, so the pair becomes %p = OpBitcast %ptr %uvec2, and the 64-bit types, their bitcasts and the capability go. The module moves to SPIR-V 1.5 (from 1.4 on an entry
// point lists every global variable it uses, not only its inputs and outputs: every global variable is added to each entry point's interface; and the BufferBlock decoration
// is gone: a Uniform-class storage buffer becomes a Block in the StorageBuffer class, with every pointer into it). Kirby's 7,739 such modules all come out valid (spirv-val,
// Vulkan 1.3). NULL with *changed 0: nothing to
// do (no Int64, or a 64-bit integer used some other way: the module stays as it is); NULL with err set: a module this does not read
uint32_t *vka_spv_no_int64(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn) {
    enum { OpCapability = 17, CapInt64 = 11, OpConvertUToPtr = 120, OpConstant = 43, OpConstantComposite = 44, SCFunction = 7 };
    *changed = 0; if (err && errn) err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    uint8_t *k = calloc(bound, 1);   // 1: a 64-bit integer type; 2: a bitcast to one from a 2 x 32-bit vector; 4: a 2 x 32-bit integer vector type; 8: a global variable
    uint32_t *vtype = calloc(bound, 4), *bc_from = calloc(bound, 4);   // the result type of a value (bitcast operands); a bitcast's operand
    if (!k || !vtype || !bc_from) { free(k); free(vtype); free(bc_from); snprintf(err, errn, "out of memory"); return NULL; }
    int int64 = 0, ok = 1;
    uint8_t *istype = calloc(bound, 1);
    if (!istype) { free(k); free(vtype); free(bc_from); snprintf(err, errn, "out of memory"); return NULL; }
    for (size_t i = 5; i < nw && ok;) {   // pass 1: the types, 64-bit integers, the bitcasts to them, the global variables
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { snprintf(err, errn, "truncated"); ok = 0; break; }
        const uint32_t *a = w + i + 1;
        if (op >= 19 && op <= 39 && len >= 2 && a[0] < bound) istype[a[0]] = 1;   // OpTypeVoid … OpTypeForwardPointer
        if (op == OpCapability && a[0] == CapInt64) int64 = 1;
        else if (op == OpTypeInt && len >= 4 && a[0] < bound) { if (a[1] == 64) k[a[0]] |= 1; }
        else if (op == OpTypeVector && len >= 4 && a[0] < bound && a[1] < bound) {
            if (k[a[1]] & 1) ok = 0;   // a vector of 64-bit integers: another use
            else if (a[2] == 2) { size_t j; for (j = 5; j < nw; j += w[j] >> 16) { if (!(w[j] >> 16)) { j = nw; break; } if ((w[j] & 0xffff) == OpTypeInt && w[j + 1] == a[1] && w[j + 2] == 32) break; } if (j < nw) k[a[0]] |= 4; }
        }
        else if (op >= 19 && op <= 39) { for (uint32_t x = 1; x < len - 1; x++) if (a[x] < bound && (k[a[x]] & 1)) ok = 0; }   // a struct, pointer, array or function type of one: another use
        else if (op == OpVariable && len >= 4 && a[1] < bound && a[2] != SCFunction) k[a[1]] |= 8;
        else if (op == OpBitcast && len == 4 && a[0] < bound && a[1] < bound && a[2] < bound && (k[a[0]] & 1)) { k[a[1]] |= 2; bc_from[a[1]] = a[2]; }
        if (len >= 3 && a[0] < bound && istype[a[0]] && a[1] < bound) vtype[a[1]] = a[0];   // an instruction with a result type
        i += len;
    }
    for (size_t i = 5; i < nw && ok;) {   // pass 2: any other use of a 64-bit type or of such a bitcast's result
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *a = w + i + 1;
        int skip = op == OpName || op == OpDecorate || op == OpMemberDecorate || op == OpEntryPoint || (op >= 19 && op <= 39) || op == OpCapability
                   || (op == OpBitcast && len == 4 && a[1] < bound && (k[a[1]] & 2)) || (op == OpConvertUToPtr && len == 4 && a[2] < bound && (k[a[2]] & 2));
        // (the literal words of the common instructions are not ids: a constant's value, memory operands, indices and the like)
        uint32_t ids = len - 1;
        switch (op) {
        case 3: case 6: case 7: case 8: case 10: case 11: case 14: case 16: case 246: case 247: ids = 0; break;   // Source, MemberName, String, Line, Extension, ExtInstImport, MemoryModel, ExecutionMode, merges
        case OpConstant: case 50: ids = 2; break;   // (Spec)Constant: the type and the result
        case 61: ids = ids < 3 ? ids : 3; break;   // Load: type, result, pointer
        case 82: ids = ids < 4 ? ids : 4; break;   // CompositeInsert: type, result, object, composite
        case 62: ids = ids < 2 ? ids : 2; break;   // Store: pointer, object
        case 81: ids = ids < 3 ? ids : 3; break;   // CompositeExtract: type, result, composite
        case 79: ids = ids < 4 ? ids : 4; break;   // VectorShuffle: type, result, the two vectors
        case 251: ids = ids < 1 ? ids : 1; break;   // Switch: the selector (then literals and labels)
        }
        if (!skip) for (uint32_t x = 0; x < ids; x++) if (a[x] < bound && (k[a[x]] & 3) && !(op == 12 && x == 3)) { ok = 0; break; }   // (ExtInst: its 4th word is the instruction number)
        i += len;
    }
    free(istype);    for (uint32_t x = 0; x < bound && ok; x++) if ((k[x] & 2) && !(bc_from[x] < bound && (k[vtype[bc_from[x]]] & 4))) ok = 0;   // a bitcast from something other than 2 x 32-bit
    if (!int64 || !ok) { free(k); free(vtype); free(bc_from); return NULL; }
    // SPIR-V 1.4 drops the BufferBlock decoration that the translator's storage buffers carry (a Uniform-class block): each becomes Block, its variables and every pointer
    // into them StorageBuffer-class (a StorageBuffer pointer type to the same pointee: the module's own, or a new one declared after the Uniform one)
    enum { OpTypeArray = 28, OpTypeRuntimeArray = 29, OpTypePointer = 32, OpFunctionParameter = 55, OpFunctionCall = 57, OpAccessChain = 65, OpInBoundsAccessChain = 66,
           OpPtrAccessChain = 67, OpInBoundsPtrAccessChain = 70, OpCopyObject = 83, OpSelect = 169, OpPhi = 245, DecBufferBlock = 3, DecBlock = 2, SCUniform = 2, SCStorageBuffer = 12 };
    uint8_t *sb = calloc(bound, 1);   // 1: a BufferBlock struct or an array of one; 2: a pointer into a storage buffer; 4: a Uniform pointer type such a pointer has
    uint32_t *pt_sc = calloc(bound, 4), *pt_to = calloc(bound, 4), *sbty = calloc(bound, 4), nbound = bound;   // a pointer type's class and pointee; its StorageBuffer twin
    if (!sb || !pt_sc || !pt_to || !sbty) { free(sb); free(pt_sc); free(pt_to); free(sbty); free(k); free(vtype); free(bc_from); snprintf(err, errn, "out of memory"); return NULL; }
    for (size_t i = 5; i < nw && ok; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *a = w + i + 1;
        if (op == OpDecorate && len >= 3 && a[1] == DecBufferBlock && a[0] < bound) sb[a[0]] |= 1;
        else if ((op == OpTypeArray || op == OpTypeRuntimeArray) && len >= 3 && a[0] < bound && a[1] < bound && (sb[a[1]] & 1)) sb[a[0]] |= 1;
        else if (op == OpTypePointer && len == 4 && a[0] < bound) { pt_sc[a[0]] = a[1]; pt_to[a[0]] = a[2]; }
        else if (op == OpVariable && len >= 4 && a[0] < bound && a[1] < bound && a[2] == SCUniform && pt_to[a[0]] < bound && (sb[pt_to[a[0]]] & 1)) { sb[a[1]] |= 2; sb[a[0]] |= 4; }
        else if ((op == OpAccessChain || op == OpInBoundsAccessChain || op == OpPtrAccessChain || op == OpInBoundsPtrAccessChain || op == OpCopyObject) && len >= 4 && a[0] < bound
                 && a[1] < bound && a[2] < bound && (sb[a[2]] & 2)) { if (pt_sc[a[0]] != SCUniform) ok = 0; sb[a[1]] |= 2; sb[a[0]] |= 4; }
        else if (op == OpFunctionParameter && len >= 3 && a[0] < bound && pt_sc[a[0]] == SCUniform) ok = 0;   // (a pointer passed to a function: not rewritten)
        else if ((op == OpPhi || op == OpSelect || op == OpFunctionCall) && len >= 3) { for (uint32_t x = 2; x < len - 1; x++) if (a[x] < bound && (sb[a[x]] & 2)) ok = 0; }
    }
    for (uint32_t t = 0; t < bound && ok; t++) {   // each Uniform pointer type a storage-buffer pointer has: its StorageBuffer twin
        if (!(sb[t] & 4)) continue;
        for (uint32_t u = 0; u < bound && !sbty[t]; u++) if (pt_sc[u] == SCStorageBuffer && pt_to[u] == pt_to[t]) sbty[t] = u;
        if (!sbty[t]) sbty[t] = nbound++;
    }
    if (!ok) { snprintf(err, errn, "a storage-buffer pointer passed to a function, selected or merged"); free(sb); free(pt_sc); free(pt_to); free(sbty); free(k); free(vtype); free(bc_from); return NULL; }
    vec_t o = {0};
    int good = put_n(&o, w, 5);
    if (good && o.w[1] < 0x10500) o.w[1] = 0x10500;
    if (good) o.w[3] = nbound;
    for (size_t i = 5; i < nw && good;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *a = w + i + 1;
        if (op == OpDecorate && len >= 3 && a[1] == DecBufferBlock) { good = put_n(&o, w + i, len); if (good) o.w[o.n - len + 2] = DecBlock; i += len; continue; }
        if (op == OpTypePointer && len == 4 && a[0] < bound && (sb[a[0]] & 4) && sbty[a[0]] >= bound) {   // a new StorageBuffer twin after the Uniform type
            good = put_n(&o, w + i, len) && put(&o, 4u << 16 | OpTypePointer) && put(&o, sbty[a[0]]) && put(&o, SCStorageBuffer) && put(&o, a[2]); i += len; continue; }
        if (op == OpVariable && len >= 4 && a[1] < bound && (sb[a[1]] & 2)) { good = put_n(&o, w + i, len); if (good) { o.w[o.n - len + 1] = sbty[a[0]]; o.w[o.n - len + 3] = SCStorageBuffer; } i += len; continue; }
        if ((op == OpAccessChain || op == OpInBoundsAccessChain || op == OpPtrAccessChain || op == OpInBoundsPtrAccessChain || op == OpCopyObject) && len >= 4 && a[1] < bound && (sb[a[1]] & 2)) {
            good = put_n(&o, w + i, len); if (good) o.w[o.n - len + 1] = sbty[a[0]]; i += len; continue; }
        if (op == OpCapability && a[0] == CapInt64) { i += len; continue; }
        if ((op == OpTypeInt && (k[a[0]] & 1)) || (op == OpBitcast && len == 4 && (k[a[1]] & 2))) { i += len; continue; }
        if ((op == OpName || op == OpDecorate) && len >= 2 && a[0] < bound && (k[a[0]] & 3)) { i += len; continue; }
        if (op == OpConvertUToPtr && len == 4 && (k[a[2]] & 2)) { good = put(&o, 4u << 16 | OpBitcast) && put(&o, a[0]) && put(&o, a[1]) && put(&o, bc_from[a[2]]); i += len; continue; }
        if (op == OpEntryPoint && len >= 4) {
            uint32_t s = 2; while (s < len - 1 && (a[s] >> 24)) s++; s++;   // past the name's last word (its last byte is 0)
            size_t at = o.n; good = put_n(&o, w + i, len);
            for (uint32_t g = 0; g < bound && good; g++) {
                if (!(k[g] & 8)) continue;
                int listed = 0; for (uint32_t x = s; x < len - 1; x++) if (a[x] == g) listed = 1;
                if (!listed) good = put(&o, g);
            }
            if (good) o.w[at] = (uint32_t)(o.n - at) << 16 | OpEntryPoint;
            i += len; continue;
        }
        good = put_n(&o, w + i, len); i += len;
    }
    free(k); free(vtype); free(bc_from); free(sb); free(pt_sc); free(pt_to); free(sbty);
    if (!good) { free(o.w); snprintf(err, errn, "out of memory"); return NULL; }
    *changed = 1; *out_nw = o.n; return o.w;
}
// NVN's indexed texture handles can differ across lanes. Mark the resource operands, including an OpImage or a sampled image
// made from them, so the Vulkan compiler keeps that distinction. Constant and provably uniform indices need no decoration.
uint32_t *vka_spv_sampled_nonuniform(const uint32_t *w, size_t nw, uint64_t binding_bits, size_t *out_nw) {
    enum { OpExtension = 10, OpCapability = 17, CapShaderNonUniform = 5301, CapSampledNonUniform = 5307, DecNonUniform = 5300 };
    enum { Set0 = 1, Binding = 2, Constant = 4, Array = 8, Varying = 16, Decorated = 32, UniformPtr = 64, UniformValue = 128, UniformBlock = 256 };
    enum { SCUniform = 2, SCPushConstant = 9, DecBlock = 2, OpCompositeExtract = 81,
           OpIAdd = 128, OpISub = 130, OpIMul = 132, OpShiftRightLogical = 194, OpBitwiseAnd = 199 };
    *out_nw = 0;
    if (!binding_bits || nw < 5 || w[0] != 0x07230203 || w[3] > nw * 4) return NULL;
    uint32_t bound = w[3];
    uint16_t *ids = calloc(bound, sizeof *ids);
    if (!ids) return NULL;
    vec_t out = {0};
    size_t after_caps = 5, first_annotation = nw;
    int shader_cap = 0, sampled_cap = 0, extension = 0, changed = 0;
    const char ext[] = "SPV_EXT_descriptor_indexing";
    for (size_t i = 5; i < nw;) {
        unsigned op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || len > nw - i) goto done;
        const uint32_t *x = w + i;
        if (op == OpCapability && len == 2) {
            after_caps = i + len;
            shader_cap |= x[1] == CapShaderNonUniform;
            sampled_cap |= x[1] == CapSampledNonUniform;
        } else if (op == OpExtension && (len - 1) * 4 >= sizeof ext && !memcmp(x + 1, ext, sizeof ext)) {
            extension = 1;
        } else if (op == OpDecorate || op == OpMemberDecorate) {
            if (first_annotation == nw) first_annotation = i;
            if (op == OpDecorate && len >= 3 && x[1] < bound) {
                if (x[2] == DecNonUniform) ids[x[1]] |= Decorated;
                if (x[2] == DecBlock) ids[x[1]] |= UniformBlock;
                if (len == 4 && x[2] == DecDescriptorSet && x[3] == 0) ids[x[1]] |= Set0;
                if (len == 4 && x[2] == DecBinding && x[3] < 64 && (binding_bits >> x[3] & 1)) ids[x[1]] |= Binding;
            }
        } else if ((op == OpConstant || op == OpConstantNull || op == OpSpecConstant) && len >= 3 && x[2] < bound) {
            ids[x[2]] |= Constant;
        } else if (op == OpTypePointer && len == 4 && x[1] < bound && x[3] < bound) {
            // Uniform with BufferBlock is legacy storage-buffer syntax and can be written.
            if (x[2] == SCUniform && (ids[x[3]] & UniformBlock)) ids[x[1]] |= UniformPtr;
        } else if (op == OpVariable && len >= 4 && x[2] < bound) {
            if (x[3] == SCPushConstant || (x[3] == SCUniform && x[1] < bound && (ids[x[1]] & UniformPtr))) ids[x[2]] |= UniformPtr;
            if (x[3] == 0 && (ids[x[2]] & (Set0 | Binding)) == (Set0 | Binding)) ids[x[2]] |= Array;
        } else if (len >= 4 && x[2] < bound && x[3] < bound) {
            if (op == OpAccessChain || op == OpInBoundsAccessChain) {
                if (len == 5 && (ids[x[3]] & Array) && x[4] < bound && !(ids[x[4]] & (Constant | UniformValue)))
                    ids[x[2]] |= Varying;
                if (ids[x[3]] & UniformPtr) {
                    unsigned index = 4;
                    while (index < len && x[index] < bound && (ids[x[index]] & (Constant | UniformValue))) index++;
                    if (index == len) ids[x[2]] |= UniformPtr;
                }
            } else if ((op == OpLoad || op == OpImage || op == OpCopyObject || op == OpSampledImage) &&
                     ((ids[x[3]] & Varying) || (op == OpSampledImage && len == 5 && x[4] < bound && (ids[x[4]] & Varying)))) ids[x[2]] |= Varying;
            if (op == OpLoad && (ids[x[3]] & UniformPtr)) ids[x[2]] |= UniformValue;
            if (op == OpCopyObject) ids[x[2]] |= ids[x[3]] & (Constant | UniformPtr | UniformValue);
            if ((op == OpBitcast || op == OpCompositeExtract) && (ids[x[3]] & (Constant | UniformValue))) ids[x[2]] |= UniformValue;
            if (len == 5 && (op == OpIAdd || op == OpISub || op == OpIMul ||
                             (op >= OpShiftRightLogical && op <= OpBitwiseAnd)) &&
                x[4] < bound && (ids[x[3]] & (Constant | UniformValue)) && (ids[x[4]] & (Constant | UniformValue)))
                ids[x[2]] |= UniformValue;
            if ((ids[x[2]] & (Varying | Decorated)) == Varying) changed = 1;
        }
        i += len;
    }
    if (!changed || first_annotation == nw || !put_n(&out, w, after_caps)) goto done;
    if (!shader_cap && (!put(&out, 2u << 16 | OpCapability) || !put(&out, CapShaderNonUniform))) goto done;
    if (!sampled_cap && (!put(&out, 2u << 16 | OpCapability) || !put(&out, CapSampledNonUniform))) goto done;
    if (!extension && w[1] < 0x00010500) {
        uint32_t x[1 + (sizeof ext + 3) / 4] = {0};
        x[0] = (uint32_t)(sizeof x / 4) << 16 | OpExtension;
        memcpy(x + 1, ext, sizeof ext);
        if (!put_n(&out, x, sizeof x / 4)) goto done;
    }
    if (!put_n(&out, w + after_caps, first_annotation - after_caps)) goto done;
    for (uint32_t id = 1; id < bound; ++id) if ((ids[id] & (Varying | Decorated)) == Varying) {
        uint32_t x[] = {3u << 16 | OpDecorate, id, DecNonUniform};
        if (!put_n(&out, x, 3)) goto done;
    }
    if (!put_n(&out, w + first_annotation, nw - first_annotation)) goto done;
    *out_nw = out.n;
done:
    free(ids);
    if (!*out_nw) { free(out.w); return NULL; }
    return out.w;
}

int vka_spv_discards(const uint32_t *w, size_t nw) {
    if (nw < 5 || w[0] != 0x07230203) return 0;
    for (size_t i = 5; i < nw;) { uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (!len) return 0; if (op == OpKill || op == OpTerminateInvocation || op == PF_Demote) return 1; i += len; }
    return 0;
}
int vka_spv_declares_int64(const uint32_t *w, size_t nw) {   // 1 = OpCapability Int64
    if (nw < 5 || w[0] != 0x07230203) return 0;
    for (size_t i = 5; i < nw;) { uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (!len) return 0; if (op == 17 && len >= 2 && w[i + 1] == 11) return 1; if (op == 54) return 0; i += len; }   // (capabilities come first; stops at the first function)
    return 0;
}

// Some older Adreno drivers interpolate inputs incorrectly in a depth-only pass.
// Mirror each direct FragDepth store to a private R8 attachment. Keep the original
// value, control flow and depth store. Only accept one fragment entry and no other output.
uint32_t *vka_spv_depth_color(const uint32_t *w, size_t nw, size_t *out_count) {
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] >= 0x3fffff) return NULL;
    uint32_t depth = 0, ptr = 0, color = w[3];
    size_t entry = 0, decor = 0, var = 0, stores = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || len > nw - i) return NULL;
        if (op == OpEntryPoint) {
            if (entry || len < 5 || len == 0xffff || w[i+1] != PF_Fragment) return NULL;
            entry = i;
        }
        if (op == OpDecorate && len == 4 && w[i+2] == DecBuiltIn && w[i+3] == PF_BIFragDepth) {
            decor = i;
            depth = w[i+1];
        }
        if (op == OpVariable && len >= 4 && w[i+3] == SCOutput) {
            if (!depth || var || w[i+2] != depth) return NULL;
            var = i;
            ptr = w[i+1];
        }
        if (op == OpStore && len >= 3 && w[i+1] == depth) stores++;
        i += len;
    }
    if (!entry || !ptr || !stores || nw > SIZE_MAX / 4 / 3) return NULL;
    uint32_t *out = malloc((nw + 9 + 3 * stores) * sizeof *out);
    if (!out) return NULL;
    memcpy(out, w, 5 * sizeof *w);
    out[3]++;
    size_t pos = 5;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (i == decor) {
            out[pos++] = (4u << 16) | OpDecorate; out[pos++] = color; out[pos++] = DecLocation; out[pos++] = 0;
        }
        if (i == var) {
            out[pos++] = (4u << 16) | OpVariable; out[pos++] = ptr; out[pos++] = color; out[pos++] = SCOutput;
        }
        if (op == OpStore && len >= 3 && w[i+1] == depth) {
            out[pos++] = (3u << 16) | OpStore; out[pos++] = color; out[pos++] = w[i+2];
        }
        memcpy(out + pos, w + i, len * sizeof *w);
        if (i == entry) out[pos] += 1u << 16;
        pos += len;
        if (i == entry) out[pos++] = color;
        i += len;
    }
    *out_count = pos;
    return out;
}

// DM_VK_VARY_TRIM: varyings cut to the components the pixel shader reads (vka_spvpatch.h). Ocarina's lit pass: its vertex shaders write 31.7 components a vertex, its pixel
// shaders read 19.1, always a prefix of each vec4 (bcdec/LICHT-DRAWS-2026-12-03.md). A vecN at a location, cut to vecK, as Vulkan's interface matching allows (an input may
// have fewer components than the output it reads). want[loc]: K (0 keep). Loads widen back (shuffle / construct), stores narrow, access chains past K and their stores go
static uint32_t *vary_cut(const uint32_t *w, size_t nw, uint32_t sc, const uint8_t want_in[32], uint32_t *cut, size_t *out_nw, char *err, size_t errn) {
    spvmod_t M; vec_t o = {0}; uint8_t want[32]; memcpy(want, want_in, 32); *cut = 0; err[0] = 0;
    uint32_t *var = NULL; uint8_t *ac = NULL;   // var[id]: loc+1 of a candidate variable; ac[id]: 1 + component of an access chain into a candidate (+ 0x80 its var dead)
    uint32_t *acv = NULL;   // acv[id]: the access chain's variable
    if (!smod_open(&M, w, nw)) { snprintf(err, errn, "not SPIR-V"); smod_close(&M); return NULL; }
    uint32_t B = M.bound, nb = B;
    var = calloc(B, 4); ac = calloc(B, 1); acv = calloc(B, 4);
    uint32_t loc_of[32] = {0}, vec_n[32] = {0}, comp_t[32] = {0}, bad_loc = 0;   // per location: the variable, its components, its scalar type
    size_t body = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpFunction) { body = i; break; }
        if (op == OpDecorate && len >= 4 && w[i + 1] < B && w[i + 2] == DecLocation && M.op[w[i + 1]] == OpVariable && M.a2[w[i + 1]] == sc) { uint32_t L = w[i + 3]; if (L < 32) { if (loc_of[L]) bad_loc |= 1u << L; loc_of[L] = w[i + 1]; } }
        if (op == OpDecorate && len >= 3 && w[i + 1] < B && (w[i + 2] == DecComponentL || w[i + 2] == DecBuiltIn)) var[w[i + 1]] = ~0u;   // never cut
        i += len;
    }
    if (!var || !ac || !acv) { snprintf(err, errn, "out of memory"); goto fail; }
    for (uint32_t L = 0; L < 32; L++) {
        uint32_t v = loc_of[L]; if (!v || !want[L] || (bad_loc >> L & 1) || var[v] == ~0u) { want[L] = 0; continue; }
        if (M.op[v] != OpVariable || M.a2[v] != sc || M.a3[v]) { want[L] = 0; continue; }   // (an initializer: left)
        uint32_t pt = M.a1[v], s = pt < B && M.op[pt] == OpTypePointer ? smod_sig(&M, M.a2[pt]) : 0, n = s & 0xf;
        if (!s || n < 2 || want[L] >= n) { want[L] = 0; continue; }
        vec_n[L] = n; comp_t[L] = M.a1[M.a2[pt]]; var[v] = L + 1;
    }
    // Every use of a candidate: OpLoad / OpStore of it, or a one-constant-index access chain whose result is only loaded or stored; anything else leaves it whole
    for (size_t i = body; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (!len || i + len > nw) { snprintf(err, errn, "bad instruction"); goto fail; }
        uint32_t ok_at = 0;   // the operand word allowed to name a candidate or access chain
        if (op == OpLoad && len >= 4) ok_at = 3; else if (op == OpStore && len >= 3) ok_at = 1;
        else if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len == 5 && w[i + 3] < B && var[w[i + 3]] && var[w[i + 3]] != ~0u) {
            uint32_t v = w[i + 3], L = var[v] - 1, c = w[i + 4] < B && M.op[w[i + 4]] == OpConstant ? M.a2[w[i + 4]] : ~0u;
            if (c >= vec_n[L]) want[L] = 0; else if (w[i + 2] < B) { ac[w[i + 2]] = (uint8_t)(1 + c); acv[w[i + 2]] = v; }
            i += len; continue;
        }
        for (uint32_t k = 1; k < len; k++) {
            uint32_t x = w[i + k]; if (k == ok_at || x >= B) continue;
            if (var[x] && var[x] != ~0u) want[var[x] - 1] = 0;
            if (ac[x]) want[var[acv[x]] - 1] = 0;
        }
        if (ok_at && w[i + ok_at] < B && ac[w[i + ok_at]] && op == OpLoad) {   // a component past K read: keep it whole (a pixel shader's want never does this)
            uint32_t v = acv[w[i + ok_at]], L = var[v] - 1; if (ac[w[i + ok_at]] - 1u >= want[L]) want[L] = 0; }
        i += len;
    }
    for (uint32_t L = 0; L < 32; L++) if (want[L] == 1 && vec_n[L]) for (uint32_t x = 0; x < B; x++) if (ac[x] && acv[x] == loc_of[L]) { want[L] = 2 < vec_n[L] ? 2 : 0; break; }   // (a chain into a scalar: none)
    uint32_t any = 0; for (uint32_t L = 0; L < 32; L++) if (want[L] && vec_n[L]) any |= 1u << L;
    if (!any) goto fail;   // nothing to cut: err empty
    // The narrow types: an existing one anywhere before the first function, else made here; the narrowed variables move to the end of that section, after every type
    uint32_t tv[32] = {0}, tp[32] = {0};   // per location: vecK (or the scalar) and its pointer
    uint32_t made[32][2] = {{0}};   // per location: 1 when its vecK / pointer is made here (the first location of that shape makes it)
    for (uint32_t L = 0; L < 32; L++) {
        if (!(any >> L & 1)) continue;
        uint32_t K = want[L], ct = comp_t[L], t = K == 1 ? ct : 0, p = 0;
        for (size_t j = 5; j < body && !t;) { uint32_t o2 = w[j] & 0xffff, l2 = w[j] >> 16; if (o2 == OpTypeVector && w[j + 2] == ct && w[j + 3] == K) t = w[j + 1]; j += l2; }
        for (uint32_t L2 = 0; L2 < L && !t; L2++) if ((any >> L2 & 1) && comp_t[L2] == ct && want[L2] == K) t = tv[L2];
        if (!t) { t = nb++; made[L][0] = 1; }
        for (size_t j = 5; j < body && !p;) { uint32_t o2 = w[j] & 0xffff, l2 = w[j] >> 16; if (o2 == OpTypePointer && w[j + 2] == sc && w[j + 3] == t) p = w[j + 1]; j += l2; }
        for (uint32_t L2 = 0; L2 < L && !p; L2++) if ((any >> L2 & 1) && tv[L2] == t) p = tp[L2];
        if (!p) { p = nb++; made[L][1] = 1; }
        tv[L] = t; tp[L] = p;
    }
    // Emit
    if (!put_n(&o, w, 5)) goto oom;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (i < body && op == OpVariable && w[i + 2] < B && var[w[i + 2]] && var[w[i + 2]] != ~0u && (any >> (var[w[i + 2]] - 1) & 1)) { i += len; continue; }   // (moved below)
        if (i == body) for (uint32_t L = 0; L < 32; L++) if (any >> L & 1) {
            if (made[L][0]) { uint32_t y[] = {4u << 16 | OpTypeVector, tv[L], comp_t[L], want[L]}; if (!put_n(&o, y, 4)) goto oom; }
            if (made[L][1]) { uint32_t y[] = {4u << 16 | OpTypePointer, tp[L], sc, tv[L]}; if (!put_n(&o, y, 4)) goto oom; }
            uint32_t y[] = {4u << 16 | OpVariable, tp[L], loc_of[L], sc}; if (!put_n(&o, y, 4)) goto oom;
            *cut |= 1u << L; }
        if (i >= body) {
            uint32_t v = 0, L = 0;
            if (op == OpLoad && len >= 4 && w[i + 3] < B && var[w[i + 3]] && var[w[i + 3]] != ~0u && (any >> (var[w[i + 3]] - 1) & 1)) { v = w[i + 3]; L = var[v] - 1;
                uint32_t K = want[L], n = vec_n[L], t = nb++, y[16]; uint32_t k = 0;
                y[k++] = len << 16 | OpLoad; y[k++] = tv[L]; y[k++] = t; for (uint32_t j = 3; j < len; j++) y[k++] = w[i + j];
                if (!put_n(&o, y, k)) goto oom; k = 0;
                if (K == 1) { y[k++] = (3 + n) << 16 | OpCompositeConstruct; y[k++] = w[i + 1]; y[k++] = w[i + 2]; for (uint32_t j = 0; j < n; j++) y[k++] = t; }
                else { y[k++] = (5 + n) << 16 | 79; y[k++] = w[i + 1]; y[k++] = w[i + 2]; y[k++] = t; y[k++] = t; for (uint32_t j = 0; j < n; j++) y[k++] = j < K ? j : 0xffffffffu; }
                if (!put_n(&o, y, k)) goto oom; i += len; continue; }
            if (op == OpStore && len >= 3 && w[i + 1] < B && var[w[i + 1]] && var[w[i + 1]] != ~0u && (any >> (var[w[i + 1]] - 1) & 1)) { v = w[i + 1]; L = var[v] - 1;
                uint32_t K = want[L], t = nb++, y[16]; uint32_t k = 0;
                if (K == 1) { y[k++] = 5u << 16 | 81; y[k++] = tv[L]; y[k++] = t; y[k++] = w[i + 2]; y[k++] = 0; }
                else { y[k++] = (5 + K) << 16 | 79; y[k++] = tv[L]; y[k++] = t; y[k++] = w[i + 2]; y[k++] = w[i + 2]; for (uint32_t j = 0; j < K; j++) y[k++] = j; }
                y[k++] = len << 16 | OpStore; y[k++] = w[i + 1]; y[k++] = t; for (uint32_t j = 3; j < len; j++) y[k++] = w[i + j];
                if (!put_n(&o, y, k)) goto oom; i += len; continue; }
            if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len == 5 && w[i + 2] < B && ac[w[i + 2]] && (any >> (var[acv[w[i + 2]]] - 1) & 1)
                && ac[w[i + 2]] - 1u >= want[var[acv[w[i + 2]]] - 1]) { i += len; continue; }   // a component cut away: the chain goes
            if (op == OpStore && len >= 3 && w[i + 1] < B && ac[w[i + 1]] && (any >> (var[acv[w[i + 1]]] - 1) & 1)
                && ac[w[i + 1]] - 1u >= want[var[acv[w[i + 1]]] - 1]) { i += len; continue; }   // and its stores
        }
        if (!put_n(&o, w + i, len)) goto oom;
        i += len;
    }
    o.w[3] = nb; *out_nw = o.n;
    free(var); free(ac); free(acv); smod_close(&M);
    return o.w;
oom: snprintf(err, errn, "out of memory");
fail: free(o.w); free(var); free(ac); free(acv); smod_close(&M); *cut = 0;
    return NULL;
}
// How far a pixel shader reads each user input: 1 + its highest component read (whole loads followed through extracts and shuffles), per location; 0 not read or not a vector
static void fs_read_extent(const uint32_t *w, size_t nw, uint8_t ext[32]) {
    memset(ext, 0, 32);
    spvmod_t M; if (!smod_open(&M, w, nw)) { smod_close(&M); return; }
    uint32_t B = M.bound; uint8_t *lv = calloc(B, 1), *ld = calloc(B, 1); uint32_t loc_of_var_n[32] = {0};
    if (!lv || !ld) goto out;
    size_t body = nw;
    for (size_t i = 5; i < nw;) { uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (!len) goto out; if (op == OpFunction) { body = i; break; }
        if (op == OpDecorate && len >= 4 && w[i + 1] < B && w[i + 2] == DecLocation && w[i + 3] < 32) lv[w[i + 1]] = (uint8_t)(w[i + 3] + 1);
        i += len; }
    for (uint32_t v = 0; v < B; v++) if (lv[v]) { uint32_t pt = M.a1[v], s = M.op[v] == OpVariable && M.a2[v] == SCInput && pt < B && M.op[pt] == OpTypePointer ? smod_sig(&M, M.a2[pt]) : 0;
        if (s && (s & 0xf) >= 2) loc_of_var_n[lv[v] - 1] = s & 0xf; else lv[v] = 0; }
    for (size_t i = body; i < nw;) { uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (!len || i + len > nw) goto out;
        if (op == OpLoad && len >= 4 && w[i + 3] < B && w[i + 2] < B && lv[w[i + 3]]) { ld[w[i + 2]] = lv[w[i + 3]]; i += len; continue; }
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < B && lv[w[i + 3]]) {
            uint32_t L = lv[w[i + 3]] - 1, c = len == 5 && w[i + 4] < B && M.op[w[i + 4]] == OpConstant ? M.a2[w[i + 4]] : 99;
            uint32_t e = c < loc_of_var_n[L] ? c + 1 : loc_of_var_n[L]; if (e > ext[L]) ext[L] = (uint8_t)e; i += len; continue; }
        if (op == 81 && len >= 5 && w[i + 3] < B && ld[w[i + 3]]) { uint32_t L = ld[w[i + 3]] - 1, e = w[i + 4] < loc_of_var_n[L] ? w[i + 4] + 1 : loc_of_var_n[L]; if (e > ext[L]) ext[L] = (uint8_t)e;
            for (uint32_t k = 1; k < len; k++) if (k != 3 && w[i + k] < B && ld[w[i + k]]) { uint32_t L2 = ld[w[i + k]] - 1; ext[L2] = (uint8_t)loc_of_var_n[L2]; }
            i += len; continue; }
        if (op == 79 && len >= 5) {   // shuffle: components of vector 1 (na wide when it is a loaded input) then vector 2
            uint32_t a = w[i + 3], b = w[i + 4], na = a < B && ld[a] ? loc_of_var_n[ld[a] - 1] : 0;
            for (uint32_t k = 5; k < len; k++) { uint32_t c = w[i + k];
                if (c == 0xffffffffu) continue;
                if (na && c < na) { uint32_t L = ld[a] - 1; if (c + 1 > ext[L]) ext[L] = (uint8_t)(c + 1); }
                if (na && b == a && c >= na && c - na < na) { uint32_t L = ld[a] - 1; if (c - na + 1 > ext[L]) ext[L] = (uint8_t)(c - na + 1); } }
            if (b != a && b < B && ld[b]) { uint32_t L = ld[b] - 1;
                if (na) { for (uint32_t k = 5; k < len; k++) { uint32_t c = w[i + k]; if (c != 0xffffffffu && c >= na && c - na + 1 > ext[L]) ext[L] = (uint8_t)(c - na + 1); } }
                else ext[L] = (uint8_t)loc_of_var_n[L]; }   // (vector 1's width not tracked: whole)
            i += len; continue; }
        for (uint32_t k = 1; k < len; k++) if (w[i + k] < B && ld[w[i + k]]) { uint32_t L = ld[w[i + k]] - 1; ext[L] = (uint8_t)loc_of_var_n[L]; }   // any other use: whole
        i += len; }
out:
    free(lv); free(ld); smod_close(&M);
}
uint32_t *vka_spv_vary_fs(const uint32_t *w, size_t nw, uint32_t *cut, size_t *out_nw, char *err, size_t errn) {
    uint8_t ext[32]; fs_read_extent(w, nw, ext);
    return vary_cut(w, nw, SCInput, ext, cut, out_nw, err, errn);
}
uint32_t *vka_spv_vary_vs(const uint32_t *vw, size_t vn, const uint32_t *fw, size_t fn, uint32_t *cut, size_t *out_nw, char *err, size_t errn) {
    uint8_t want[32] = {0}, fsig[32], vsig[32]; spvmod_t F, Vm;
    *cut = 0; err[0] = 0;
    if (!smod_open(&F, fw, fn) || !smod_open(&Vm, vw, vn)) { smod_close(&F); smod_close(&Vm); snprintf(err, errn, "not SPIR-V"); return NULL; }
    smod_io(&F, SCInput, fsig); smod_io(&Vm, SCOutput, vsig); smod_close(&F); smod_close(&Vm);
    for (int L = 0; L < 32; L++) if (fsig[L] && fsig[L] != 0xff && vsig[L] && vsig[L] != 0xff && (fsig[L] >> 4) == (vsig[L] >> 4) && (fsig[L] & 0xf) < (vsig[L] & 0xf)) want[L] = fsig[L] & 0xf;
    return vary_cut(vw, vn, SCOutput, want, cut, out_nw, err, errn);
}

// DM_VK_VARY_TRIM=2: the cut varyings packed into fewer locations (Component decorations), the same plan for the vertex outputs and the pixel inputs of one pair.
// A location's variables share a vec4 only with the same scalar kind and the same interpolation decorations (Flat, NoPerspective, Centroid, Sample); a pixel input whose
// vertex output has another width or kind keeps a location of its own; vertex outputs the pixel shader does not read move behind the packed ones
enum { DecNoPerspective = 13, DecCentroid = 16, DecSample = 17, DecComponent = 31 };   // (DecFlat 14 above)
typedef struct { uint32_t id[32]; uint8_t width[32], kind[32], interp[32], comp[32]; uint32_t mask, bad; } vary_io;
static int vary_io_list(const uint32_t *w, size_t nw, uint32_t sc, vary_io *o) {
    memset(o, 0, sizeof *o);
    spvmod_t M; if (!smod_open(&M, w, nw)) { smod_close(&M); return 0; }
    uint8_t *fl = calloc(M.bound, 1); uint32_t *loc = malloc(M.bound * 4); if (!fl || !loc) { free(fl); free(loc); smod_close(&M); return 0; }
    for (uint32_t i = 0; i < M.bound; i++) loc[i] = ~0u;
    for (size_t i = 5; i < nw;) { uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (!len) break; if (op == OpFunction) break;
        if (op == OpDecorate && len >= 3 && w[i + 1] < M.bound) { uint32_t d = w[i + 2], v = w[i + 1];
            if (d == DecLocation && len >= 4) loc[v] = w[i + 3];
            else if (d == DecFlat) fl[v] |= 1; else if (d == DecNoPerspective) fl[v] |= 2; else if (d == DecCentroid) fl[v] |= 4; else if (d == DecSample) fl[v] |= 8;
            else if (d == DecComponent) fl[v] |= 0x80; else if (d == DecBuiltIn) fl[v] |= 0x40; }
        i += len; }
    for (uint32_t v = 0; v < M.bound; v++) {
        if (M.op[v] != OpVariable || M.a2[v] != sc || loc[v] == ~0u || (fl[v] & 0x40)) continue;
        uint32_t L = loc[v]; if (L >= 32) { o->bad = 1; continue; }
        if (o->mask >> L & 1) { o->bad = 1; continue; }   // two variables at one location (components already): left as they are
        uint32_t pt = M.a1[v], s = pt < M.bound && M.op[pt] == OpTypePointer ? smod_sig(&M, M.a2[pt]) : 0;
        o->mask |= 1u << L; o->id[L] = v; o->width[L] = (uint8_t)(s & 0xf); o->kind[L] = (uint8_t)(s >> 4); o->interp[L] = fl[v] & 0xf; o->comp[L] = (fl[v] & 0x80) != 0;
    }
    free(fl); free(loc); smod_close(&M); return 1;
}
// Rewrite: each variable's Location by map (newloc << 2 | component), a Component decoration added after it when the component is not 0
static uint32_t *vary_relocate(const uint32_t *w, size_t nw, const vary_io *io, const uint8_t newloc[32], const uint8_t newcomp[32], size_t *out_nw) {
    vec_t o = {0};
    if (!put_n(&o, w, 5)) return NULL;
    for (size_t i = 5; i < nw;) { uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpDecorate && len == 4 && w[i + 2] == DecLocation && w[i + 3] < 32 && (io->mask >> w[i + 3] & 1) && io->id[w[i + 3]] == w[i + 1]) {
            uint32_t L = w[i + 3], y[] = {4u << 16 | OpDecorate, w[i + 1], DecLocation, newloc[L], 4u << 16 | OpDecorate, w[i + 1], DecComponent, newcomp[L]};
            if (!put_n(&o, y, newcomp[L] ? 8 : 4)) { free(o.w); return NULL; }
        } else if (!put_n(&o, w + i, len)) { free(o.w); return NULL; }
        i += len; }
    *out_nw = o.n; return o.w;
}
int vka_spv_vary_pack(const uint32_t *vw, size_t vn, const uint32_t *fw, size_t fn, uint32_t **vo, size_t *von, uint32_t **fo, size_t *fon, uint32_t *before, uint32_t *after) {
    vary_io V, F; *vo = *fo = NULL; *before = *after = 0;
    if (!vary_io_list(vw, vn, SCOutput, &V) || !vary_io_list(fw, fn, SCInput, &F) || V.bad || F.bad) return 0;
    uint8_t nl[32], nc[32], vnl[32], vnc[32], sk[32], si[32], su[32]; uint32_t ns = 0, order[32], n = 0;
    for (uint32_t L = 0; L < 32; L++) if (F.mask >> L & 1) order[n++] = L;
    *before = n;
    for (uint32_t a = 0; a < n; a++) for (uint32_t b = a + 1; b < n; b++) if (F.width[order[b]] > F.width[order[a]]) { uint32_t t = order[a]; order[a] = order[b]; order[b] = t; }   // widest first
    for (uint32_t j = 0; j < n; j++) {
        uint32_t L = order[j], k = F.width[L];
        int ok = k >= 1 && k <= 4 && F.kind[L] && !F.comp[L] && (!(V.mask >> L & 1) || (V.width[L] == k && V.kind[L] == F.kind[L] && !V.comp[L]));
        uint32_t s = ns;
        if (ok) for (s = 0; s < ns; s++) if (sk[s] == F.kind[L] && si[s] == F.interp[L] && su[s] + k <= 4) break;
        if (s == ns) { if (ns == 32) return 0; sk[ns] = F.kind[L]; si[ns] = F.interp[L]; su[ns] = ok ? 0 : 4; ns++; }
        nl[L] = (uint8_t)s; nc[L] = ok ? su[s] : 0; if (ok) su[s] += (uint8_t)k;
    }
    if (ns >= n) return 0;   // nothing saved
    uint32_t next = ns;
    for (uint32_t L = 0; L < 32; L++) if (V.mask >> L & 1) {
        if (F.mask >> L & 1) { vnl[L] = nl[L]; vnc[L] = nc[L]; }
        else { if (next >= 32) return 0; vnl[L] = (uint8_t)next++; vnc[L] = 0; }   // read by no pixel input: behind the packed ones
    }
    *fo = vary_relocate(fw, fn, &F, nl, nc, fon);
    *vo = *fo ? vary_relocate(vw, vn, &V, vnl, vnc, von) : NULL;
    if (!*vo) { free(*fo); *fo = NULL; return 0; }
    *after = ns; return 1;
}
// DM_VK_TAN_DERIV (vka_spvpatch.h): the pixel shader builds its tangent frame from screen derivatives of its world position and first texture coordinate (the
// "cotangent frame" of Schüler, ShaderX5 / 2013) instead of reading the vertex shader's tangent. Ocarina's Model.Product lit pass (bcdec/DIAGNOSE-13US-2026-12-04.md):
// the cost is vertices x components the pixel shader reads (~1.25 us a component per 1,500-vertex draw on the DXT-48), its shaders' slots
// (bcdec backward slice of VS 9355b103 / 9b1e86f3): 2 world normal (attr 1), 3 world position (attr 0), 4.x the tangent's sign (attr 2.w), 5 world tangent (attr 2.xyz),
// 6 uv0 (attr 8). Locations 4 and 5 become Private variables stored at the entry with the derived tangent and its sign: 4 of 19 (e49b1d30) / 14 (1e4d2630) components fewer,
// the vertex outputs left unread go in the pipeline's link. flip: the sign negated (the bitangent convention is not read from the shader). Per 2x2 quad the frame is flat.
enum { OpVectorShuffleT = 79, OpCompositeExtractT = 81, OpFAddT = 129, OpVectorTimesScalarT = 142, OpDotT = 148, OpFOrdLessThanT = 184, OpDPdxT = 207, OpDPdyT = 208,
       OpExtInstImportT = 11, GlslCross = 68, GlslFMax = 40, GlslInverseSqrt = 32, OpLineT = 8, OpNoLineT = 317 };
uint32_t *vka_spv_tan_deriv(const uint32_t *w, size_t nw, int flip, size_t *out_nw, char *err, size_t errn) {
#define TFAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    spvmod_t M; vec_t o = {0}; err[0] = 0;
    uint8_t *kill = NULL;   // kill[id]: 1 the tangent variables (4 / 5), 2 an access chain into them
    if (!smod_open(&M, w, nw)) TFAIL("not SPIR-V");
    uint32_t B = M.bound, nb = B, loc[32] = {0}, glsl = 0, ep = 0, t_f = 0, t_v2 = 0, t_v3 = 0, t_v4 = 0, t_b = 0, p_pv4 = 0, p_pf = 0;
    size_t body = nw;
    if (!(kill = calloc(B, 1))) TFAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpFunction) { body = i; break; }
        if (op == OpDecorate && len >= 4 && w[i + 1] < B && w[i + 2] == DecLocation && w[i + 3] < 32 && M.op[w[i + 1]] == OpVariable && M.a2[w[i + 1]] == SCInput) loc[w[i + 3]] = w[i + 1];
        if (op == OpDecorate && len >= 3 && w[i + 1] < B && w[i + 2] == DecComponent) kill[w[i + 1]] = 3;   // (checked below on the five inputs)
        if (op == OpExtInstImportT && len >= 6 && !memcmp(w + i + 2, "GLSL.std.450", 13)) glsl = w[i + 1];
        if (op == OpEntryPoint && len >= 3) { if (ep || w[i + 1] != 4) TFAIL("not one fragment entry point"); ep = w[i + 2]; }
        if (op == OpTypeFloat && w[i + 2] == 32) t_f = w[i + 1];
        if (op == OpTypeBool) t_b = w[i + 1];
        i += len;
    }
    if (!glsl || !ep || !t_f) TFAIL("no GLSL.std.450, entry point or float");
    for (size_t i = 5; i < body;) {   // the float vectors and the Private pointers that already exist (SPIR-V allows one of each)
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpTypeVector && w[i + 2] == t_f) { if (w[i + 3] == 2) t_v2 = w[i + 1]; if (w[i + 3] == 3) t_v3 = w[i + 1]; if (w[i + 3] == 4) t_v4 = w[i + 1]; }
        i += len;
    }
    if (!t_v4) TFAIL("no vec4");
    for (size_t i = 5; i < body;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpTypePointer && w[i + 2] == SCPrivate) { if (w[i + 3] == t_v4) p_pv4 = w[i + 1]; if (w[i + 3] == t_f) p_pf = w[i + 1]; }
        i += len;
    }
    static const uint32_t need[] = {2, 3, 4, 5, 6};   // normal, position, tangent sign, tangent, uv0
    for (int k = 0; k < 5; k++) { uint32_t v = loc[need[k]];
        if (!v || M.a1[v] >= B || M.op[M.a1[v]] != OpTypePointer || M.a2[M.a1[v]] != t_v4) TFAIL("input %u missing or not a vec4", need[k]); }
    uint32_t vN = loc[2], vP = loc[3], vS = loc[4], vT = loc[5], vU = loc[6];
    if (kill[vN] | kill[vP] | kill[vS] | kill[vT] | kill[vU]) TFAIL("Component decorations on the inputs");
    memset(kill, 0, B);
    kill[vS] = kill[vT] = 1;
    // New ids
    int mk_v2 = !t_v2, mk_v3 = !t_v3, mk_b = !t_b, mk_pv4 = !p_pv4, mk_pf = !p_pf;
    if (mk_v2) t_v2 = nb++; if (mk_v3) t_v3 = nb++; if (mk_b) t_b = nb++; if (mk_pv4) p_pv4 = nb++; if (mk_pf) p_pf = nb++;
    uint32_t c0 = nb++, c1 = nb++, cm1 = nb++, ceps = nb++;
    if (!put_n(&o, w, 5)) TFAIL("out of memory");
    int in_ep = 0, label = 0, done = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) TFAIL("bad instruction");
        if (i < body) {
            if (op == OpEntryPoint) {   // the interface without locations 4 and 5 (SPIR-V 1.3 lists Input / Output only; the module's is 1.3)
                size_t s = i + 3; while (s < i + len) { uint32_t x = w[s++]; if (!(x & 0xff) || !(x & 0xff00) || !(x & 0xff0000) || !(x & 0xff000000u)) break; }   // past the name
                vec_t e = {0}; if (!put_n(&e, w + i, s - i)) TFAIL("out of memory");
                for (size_t k = s; k < i + len; k++) if (!(w[k] < B && kill[w[k]] == 1)) put(&e, w[k]);
                e.w[0] = (uint32_t)e.n << 16 | OpEntryPoint; if (!put_n(&o, e.w, e.n)) { free(e.w); TFAIL("out of memory"); } free(e.w); i += len; continue; }
            if ((op == OpDecorate || op == OpName) && len >= 2 && w[i + 1] < B && kill[w[i + 1]] == 1) { i += len; continue; }   // their decorations go
            if (op == OpVariable && len >= 4 && w[i + 2] < B && kill[w[i + 2]] == 1) { i += len; continue; }   // made again below
        }
        if (i == body) {   // the new types, constants and the two Private variables, after every global
            uint32_t y[64]; int k = 0;
            if (mk_v2) { y[k++] = 4u << 16 | OpTypeVector; y[k++] = t_v2; y[k++] = t_f; y[k++] = 2; }
            if (mk_v3) { y[k++] = 4u << 16 | OpTypeVector; y[k++] = t_v3; y[k++] = t_f; y[k++] = 3; }
            if (mk_b) { y[k++] = 2u << 16 | OpTypeBool; y[k++] = t_b; }
            if (mk_pv4) { y[k++] = 4u << 16 | OpTypePointer; y[k++] = p_pv4; y[k++] = SCPrivate; y[k++] = t_v4; }
            if (mk_pf) { y[k++] = 4u << 16 | OpTypePointer; y[k++] = p_pf; y[k++] = SCPrivate; y[k++] = t_f; }
            uint32_t cs[4][2] = {{c0, 0}, {c1, 0x3f800000u}, {cm1, 0xbf800000u}, {ceps, 0x1e3ce508u}};   // 0, 1, -1, 1e-20
            for (int j = 0; j < 4; j++) { y[k++] = 4u << 16 | OpConstant; y[k++] = t_f; y[k++] = cs[j][0]; y[k++] = cs[j][1]; }
            y[k++] = 4u << 16 | OpVariable; y[k++] = p_pv4; y[k++] = vS; y[k++] = SCPrivate;
            y[k++] = 4u << 16 | OpVariable; y[k++] = p_pv4; y[k++] = vT; y[k++] = SCPrivate;
            if (!put_n(&o, y, k)) TFAIL("out of memory");
        }
        if (i >= body) {
            if (op == OpFunction) in_ep = w[i + 2] == ep;
            if (op == OpLabel && in_ep && !label) { label = 1; if (!put_n(&o, w + i, len)) TFAIL("out of memory"); i += len; continue; }
            if (label && !done && op != OpVariable && op != OpLineT && op != OpNoLineT) {   // the frame, after the entry block's variables
                done = 1;
                uint32_t lN = nb++, N = nb++, lP = nb++, P = nb++, lU = nb++, U = nb++, dp1 = nb++, dp2 = nb++, du1 = nb++, du2 = nb++, a = nb++, b = nb++,
                         u1x = nb++, u2x = nb++, u1y = nb++, u2y = nb++, t1 = nb++, t2 = nb++, T = nb++, b1 = nb++, b2 = nb++, Bv = nb++, tt = nb++, mx = nb++, is = nb++,
                         Tn = nb++, cr = nb++, d = nb++, lt = nb++, s = nb++, tv = nb++, sv = nb++;
                uint32_t y[] = {
                    4u << 16 | OpLoad, t_v4, lN, vN, 8u << 16 | OpVectorShuffleT, t_v3, N, lN, lN, 0, 1, 2,
                    4u << 16 | OpLoad, t_v4, lP, vP, 8u << 16 | OpVectorShuffleT, t_v3, P, lP, lP, 0, 1, 2,
                    4u << 16 | OpLoad, t_v4, lU, vU, 7u << 16 | OpVectorShuffleT, t_v2, U, lU, lU, 0, 1,
                    4u << 16 | OpDPdxT, t_v3, dp1, P, 4u << 16 | OpDPdyT, t_v3, dp2, P, 4u << 16 | OpDPdxT, t_v2, du1, U, 4u << 16 | OpDPdyT, t_v2, du2, U,
                    7u << 16 | OpExtInst, t_v3, a, glsl, GlslCross, dp2, N, 7u << 16 | OpExtInst, t_v3, b, glsl, GlslCross, N, dp1,   // dp2 x N, N x dp1
                    5u << 16 | OpCompositeExtractT, t_f, u1x, du1, 0, 5u << 16 | OpCompositeExtractT, t_f, u2x, du2, 0,
                    5u << 16 | OpCompositeExtractT, t_f, u1y, du1, 1, 5u << 16 | OpCompositeExtractT, t_f, u2y, du2, 1,
                    5u << 16 | OpVectorTimesScalarT, t_v3, t1, a, u1x, 5u << 16 | OpVectorTimesScalarT, t_v3, t2, b, u2x, 5u << 16 | OpFAddT, t_v3, T, t1, t2,
                    5u << 16 | OpVectorTimesScalarT, t_v3, b1, a, u1y, 5u << 16 | OpVectorTimesScalarT, t_v3, b2, b, u2y, 5u << 16 | OpFAddT, t_v3, Bv, b1, b2,
                    5u << 16 | OpDotT, t_f, tt, T, T, 7u << 16 | OpExtInst, t_f, mx, glsl, GlslFMax, tt, ceps, 6u << 16 | OpExtInst, t_f, is, glsl, GlslInverseSqrt, mx,
                    5u << 16 | OpVectorTimesScalarT, t_v3, Tn, T, is,
                    7u << 16 | OpExtInst, t_v3, cr, glsl, GlslCross, N, Tn, 5u << 16 | OpDotT, t_f, d, cr, Bv, 5u << 16 | OpFOrdLessThanT, t_b, lt, d, c0,
                    6u << 16 | OpSelect, t_f, s, lt, flip ? c1 : cm1, flip ? cm1 : c1,
                    5u << 16 | OpCompositeConstruct, t_v4, tv, Tn, c0, 7u << 16 | OpCompositeConstruct, t_v4, sv, s, c0, c0, c0,
                    3u << 16 | OpStore, vT, tv, 3u << 16 | OpStore, vS, sv };
                if (!put_n(&o, y, sizeof y / 4)) TFAIL("out of memory");
            }
            if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < B && kill[w[i + 3]] == 1) {   // a chain into them: a Private float
                if (len != 5) TFAIL("access chain with %u indices", len - 4);
                uint32_t y[5] = {w[i], p_pf, w[i + 2], w[i + 3], w[i + 4]}; if (!put_n(&o, y, 5)) TFAIL("out of memory"); i += len; continue; }
        }
        if (!put_n(&o, w + i, len)) TFAIL("out of memory");
        i += len;
    }
    if (!done) TFAIL("no entry block");
    o.w[3] = nb; *out_nw = o.n;
    free(kill); smod_close(&M);
    return o.w;
fail:
    free(o.w); free(kill); smod_close(&M);
    return NULL;
#undef TFAIL
}
// DM_VK_UV_PS (vka_spvpatch.h): Ocarina's lit pass VS 9355b103 writes location 6 = M0 * a + T0 and locations 7 / 8 = (Mk * a + Tk) * s, a the uv attribute, M / T rows of
// its material block and s a float of the block before it; both blocks are bound to the pixel stage too. An affine function of a is an affine function of location 6
// (a = M0^-1 (uv0 - T0)), and an affine function of an interpolated value is that function interpolated: the pixel shader computes 7 / 8 itself, 4 components a vertex fewer.
// The vertex shader's expressions are matched exactly (one block, each store followed back through its register variables); anything else is refused.
// Location 6 may itself be scaled ((M0 * a + T0) * s0, f545b7d8): divided by s0 first.
// shortcut: no guard for a singular M0 or s0 = 0 (uv0 scale 0: the vertex shader's 7 / 8 stay finite, these do not), upgrade when a material with such a matrix shows
enum { OpFSubU = 131, OpFDivU = 136, GlslFma = 50 };
typedef struct { uint32_t var, row, comp; } uv_uni;             // a uniform float: the block's variable, its vec4 row, the component
typedef struct { uint32_t attr; uv_uni p, q, t, s; } uv_form;   // attr.x * p + attr.y * q + t, times s when s.var
typedef struct { const uint32_t *w; const spvmod_t *M; const uint32_t *def, *fwd; uint32_t glsl, t_f; } uv_vs;   // def[id]: its instruction's offset; fwd[load]: the value its variable held
static const uint32_t *uv_def(const uv_vs *c, uint32_t id) {
    while (id < c->M->bound && c->fwd[id]) id = c->fwd[id];
    return id < c->M->bound && c->def[id] ? c->w + c->def[id] : NULL;
}
// id: a float loaded through a chain of n constant indices into a variable of storage class sc
static int uv_load(const uv_vs *c, uint32_t id, uint32_t sc, uint32_t *var, uint32_t idx[3], uint32_t n) {
    const uint32_t *l = uv_def(c, id); const spvmod_t *M = c->M;
    if (!l || (l[0] & 0xffff) != OpLoad || l[1] != c->t_f || l[3] >= M->bound || !c->def[l[3]]) return 0;
    const uint32_t *a = c->w + c->def[l[3]], op = a[0] & 0xffff;
    if ((op != OpAccessChain && op != OpInBoundsAccessChain) || (a[0] >> 16) != 4 + n || a[3] >= M->bound || M->op[a[3]] != OpVariable || M->a2[a[3]] != sc) return 0;
    for (uint32_t k = 0; k < n; k++) { if (a[4 + k] >= M->bound || M->op[a[4 + k]] != OpConstant) return 0; idx[k] = M->a2[a[4 + k]]; }
    *var = a[3]; return 1;
}
static int uv_u(const uv_vs *c, uint32_t id, uv_uni *u) { uint32_t x[3]; if (!uv_load(c, id, SCUniform, &u->var, x, 3) || x[0] || x[2] > 3) return 0; u->row = x[1]; u->comp = x[2]; return 1; }
static int uv_in(const uv_vs *c, uint32_t id, uint32_t k, uint32_t *attr) { uint32_t x[3], v; if (!uv_load(c, id, SCInput, &v, x, 1) || x[0] != k || (*attr && *attr != v)) return 0; *attr = v; return 1; }
// [ U * ] ( Fma(in.x, U, in.y * U) + U ), the products and the sum in either order
static int uv_match(const uv_vs *c, uint32_t id, uv_form *f) {
    memset(f, 0, sizeof *f);
    const uint32_t *d = uv_def(c, id); if (!d) return 0;
    if ((d[0] & 0xffff) == OpFMul) { uint32_t x = d[3]; if (uv_u(c, x, &f->s)) x = d[4]; else if (!uv_u(c, d[4], &f->s)) return 0;
        if (!(d = uv_def(c, x))) return 0; }
    if ((d[0] & 0xffff) != OpFAddT) return 0;
    uint32_t x = d[3]; if (uv_u(c, x, &f->t)) x = d[4]; else if (!uv_u(c, d[4], &f->t)) return 0;
    if (!(d = uv_def(c, x)) || (d[0] & 0xffff) != OpExtInst || (d[0] >> 16) != 8 || d[3] != c->glsl || d[4] != GlslFma) return 0;
    const uint32_t *m = uv_def(c, d[7]); if (!m || (m[0] & 0xffff) != OpFMul) return 0;
    return ((uv_in(c, d[5], 0, &f->attr) && uv_u(c, d[6], &f->p)) || (uv_in(c, d[6], 0, &f->attr) && uv_u(c, d[5], &f->p)))
        && ((uv_in(c, m[3], 1, &f->attr) && uv_u(c, m[4], &f->q)) || (uv_in(c, m[4], 1, &f->attr) && uv_u(c, m[3], &f->q)));
}
// The rows of a block variable shaped struct { vec4 [n] } (0: another shape)
static uint32_t uv_rows(const spvmod_t *M, uint32_t var, uint32_t t_v4) {
    uint32_t B = M->bound, p = var < B && M->op[var] == OpVariable ? M->a1[var] : 0, s = p && p < B && M->op[p] == OpTypePointer ? M->a2[p] : 0;
    uint32_t a = s && s < B && M->op[s] == OpTypeStruct ? M->a1[s] : 0, n = a && a < B && M->op[a] == OpTypeArrayL && M->a1[a] == t_v4 ? M->a2[a] : 0;
    return n && n < B && M->op[n] == OpConstant ? M->a2[n] : 0;
}
static uint32_t uv_op(vec_t *o, uint32_t *nb, int *bad, uint32_t op, uint32_t t, uint32_t a, uint32_t b) { uint32_t r = (*nb)++, y[5] = {5u << 16 | op, t, r, a, b}; if (!put_n(o, y, 5)) *bad = 1; return r; }
uint32_t *vka_spv_uv_ps(const uint32_t *vw, size_t vn, const uint32_t *fw, size_t fn, const uint32_t *vbind, const uint32_t *fbind, int nbind, uint32_t *locs, size_t *out_nw, char *err, size_t errn) {
#define UFAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    spvmod_t V, F; vec_t o = {0}; err[0] = 0; *locs = 0;
    uint32_t *tab = NULL, *bnd = NULL; uint8_t *kill = NULL;
    int vok = smod_open(&V, vw, vn), fok = smod_open(&F, fw, fn);
    if (!vok || !fok || nbind < 1 || nbind > 8) UFAIL("not SPIR-V");
    // The vertex shader: what it stores to locations 6, 7 and 8 (.x / .y)
    uint32_t VB = V.bound, *def, *fwd, *cur, *oloc, *vb, out[3][2] = {{0}}, v_f = 0, v_v4 = 0, v_glsl = 0, v_ep = 0;
    if (!(tab = calloc(VB, 5 * 4))) UFAIL("out of memory");
    def = tab; fwd = tab + VB; cur = tab + 2 * VB; oloc = tab + 3 * VB; vb = tab + 4 * VB;   // oloc: an output's location + 1; vb: a set 0 variable's binding + 1
    size_t vbody = vn; int labels = 0, nfn = 0;
    for (size_t i = 5; i < vn;) {
        uint32_t op = vw[i] & 0xffff, len = vw[i] >> 16;
        if (op == OpFunction) { vbody = i; break; }
        if (op == OpEntryPoint && len >= 3 && !v_ep) v_ep = vw[i + 2];
        if (op == OpDecorate && len >= 4 && vw[i + 1] < VB) { uint32_t v = vw[i + 1];
            if (vw[i + 2] == DecLocation && V.op[v] == OpVariable && V.a2[v] == SCOutput) oloc[v] = vw[i + 3] + 1;
            if (vw[i + 2] == DecBinding) vb[v] = vw[i + 3] + 1; }
        if (op == OpExtInstImportT && len >= 6 && !memcmp(vw + i + 2, "GLSL.std.450", 13)) v_glsl = vw[i + 1];
        if (op == OpTypeFloat && vw[i + 2] == 32) v_f = vw[i + 1];
        if (op == OpTypeVector && vw[i + 2] == v_f && vw[i + 3] == 4) v_v4 = vw[i + 1];
        i += len;
    }
    for (size_t i = 5; i < vbody; i += vw[i] >> 16) if ((vw[i] & 0xffff) == OpDecorate && (vw[i] >> 16) >= 4 && vw[i + 1] < VB && vw[i + 2] == DecDescriptorSet && vw[i + 3]) vb[vw[i + 1]] = 0;
    if (!v_glsl || !v_f || !v_v4) UFAIL("vertex shader without GLSL.std.450, float or vec4");
    for (size_t i = vbody; i < vn;) {
        uint32_t op = vw[i] & 0xffff, len = vw[i] >> 16;
        // main must be the first function and one block; helper functions after it (Ocarina's skinned f4860411 / f545b7d8) are fine: a store of theirs to 6..8 .xy
        // lands after main's and is refused as stored twice / whole after its components
        if (op == OpFunction && ++nfn == 1 && (len < 3 || vw[i + 2] != v_ep)) UFAIL("vertex entry point is not the first function");
        if (op == OpLabel && nfn == 1 && ++labels > 1) UFAIL("vertex shader branches");
        if (op == OpFunctionCall && nfn == 1) for (uint32_t k = 4; k < len; k++) { uint32_t p = vw[i + k], aop = p < VB && def[p] ? vw[def[p]] & 0xffff : 0;   // a variable passed by pointer: value unknown after
            if (aop == OpAccessChain || aop == OpInBoundsAccessChain) { p = vw[def[p] + 3]; aop = p < VB && def[p] ? vw[def[p]] & 0xffff : 0; }
            if (aop == OpVariable) cur[p] = 0; }
        if ((op == OpVariable || op == OpLoad || op == OpAccessChain || op == OpInBoundsAccessChain || op == OpFMul || op == OpFAddT || op == OpExtInst) && len >= 3 && vw[i + 2] < VB) def[vw[i + 2]] = (uint32_t)i;
        if (op == OpLoad && len >= 4 && vw[i + 2] < VB && vw[i + 3] < VB && def[vw[i + 3]] && (vw[def[vw[i + 3]]] & 0xffff) == OpVariable) fwd[vw[i + 2]] = cur[vw[i + 3]];
        if (op == OpStore && len >= 3 && vw[i + 1] < VB && vw[i + 2] < VB) { uint32_t p = vw[i + 1], L;
            const uint32_t *a = def[p] ? vw + def[p] : NULL, aop = a ? a[0] & 0xffff : 0;
            if (aop == OpVariable) cur[p] = vw[i + 2];
            else if (oloc[p] >= 7 && oloc[p] <= 9) { if (out[oloc[p] - 7][0] | out[oloc[p] - 7][1]) UFAIL("vertex output %u stored whole after its components", oloc[p] - 1); }   // (the translator's initial zero)
            else if ((aop == OpAccessChain || aop == OpInBoundsAccessChain) && a[3] < VB && (L = oloc[a[3]]) >= 7 && L <= 9) {
                if ((a[0] >> 16) != 5 || a[4] >= VB || V.op[a[4]] != OpConstant) UFAIL("vertex output %u stored through another chain", L - 1);
                uint32_t k = V.a2[a[4]];
                if (k < 2) { if (out[L - 7][k]) UFAIL("vertex output %u stored twice", L - 1); out[L - 7][k] = vw[i + 2]; } }
            else if ((aop == OpAccessChain || aop == OpInBoundsAccessChain) && a[3] < VB && def[a[3]] && (vw[def[a[3]]] & 0xffff) == OpVariable) cur[a[3]] = 0; }   // a part of a variable: its value unknown
        i += len;
    }
    uv_vs C = {vw, &V, def, fwd, v_glsl, v_f}; uv_form f6[2], ft[2][2];
    for (int k = 0; k < 2; k++) if (!out[0][k] || !uv_match(&C, out[0][k], &f6[k]) || f6[k].attr != f6[0].attr) UFAIL("vertex output 6 is not [scale *] (matrix * attribute + offset)");
    // The pixel shader
    uint32_t B = F.bound, nb = B, loc[32] = {0}, ep = 0, t_f = 0, t_v4 = 0, t_i = 0, fvar[8] = {0};
    size_t body = fn;
    if (!(kill = calloc(B, 1)) || !(bnd = calloc(B, 4))) UFAIL("out of memory");   // kill[id]: 1 an input made Private; before that 2: decorated with more than its location
    for (size_t i = 5; i < fn;) {
        uint32_t op = fw[i] & 0xffff, len = fw[i] >> 16;
        if (op == OpFunction) { body = i; break; }
        if (op == OpDecorate && len >= 3 && fw[i + 1] < B) { uint32_t v = fw[i + 1];
            if (fw[i + 2] == DecLocation && len >= 4) { if (fw[i + 3] < 32 && F.op[v] == OpVariable && F.a2[v] == SCInput) loc[fw[i + 3]] = v; }
            else if (fw[i + 2] == DecBinding && len >= 4) bnd[v] |= fw[i + 3] + 1;
            else if (fw[i + 2] == DecDescriptorSet && len >= 4) { if (fw[i + 3]) bnd[v] = 0x80000000u; }
            else kill[v] = 2; }
        if (op == OpEntryPoint && len >= 3) { if (ep || fw[i + 1] != 4) UFAIL("not one fragment entry point"); ep = fw[i + 2]; }
        if (op == OpTypeFloat && fw[i + 2] == 32) t_f = fw[i + 1];
        if (op == OpTypeInt && fw[i + 2] == 32 && !t_i) t_i = fw[i + 1];
        if (op == OpTypeVector && fw[i + 2] == t_f && fw[i + 3] == 4) t_v4 = fw[i + 1];
        i += len;
    }
    if (!ep || !t_f || !t_i || !t_v4) UFAIL("no entry point, float, int or vec4");
    for (uint32_t v = 0; v < B; v++) for (int k = 0; k < nbind; k++) if (F.op[v] == OpVariable && F.a2[v] == SCUniform && bnd[v] == fbind[k] + 1) fvar[k] = v;
    int nt = 0; uint32_t tl[2], vU = loc[6];   // tl: the locations computed here
    for (uint32_t L = 6; L <= 8; L++) { uint32_t v = loc[L]; if (!v) continue;
        if (F.a1[v] >= B || F.op[F.a1[v]] != OpTypePointer || F.a2[F.a1[v]] != t_v4) UFAIL("input %u is not a vec4", L);
        if (kill[v]) UFAIL("input %u has decorations beyond its location", L);
        if (L > 6) tl[nt++] = L; }
    if (!vU || !nt) UFAIL("reads no location 7 / 8 beside 6");
    memset(kill, 0, B);
    for (int j = 0; j < 2 + 2 * nt; j++) {
        uv_form *f = j < 2 ? &f6[j] : &ft[(j - 2) / 2][j & 1];
        if (j >= 2 && (!out[tl[(j - 2) / 2] - 6][j & 1] || !uv_match(&C, out[tl[(j - 2) / 2] - 6][j & 1], f) || f->attr != f6[0].attr)) UFAIL("vertex output %u is not an affine function of output 6's attribute", tl[(j - 2) / 2]);
        uv_uni *u[4] = {&f->p, &f->q, &f->t, &f->s};
        for (int k = 0; k < 4; k++) { if (!u[k]->var) continue;
            int s = 0; while (s < nbind && (!vb[u[k]->var] || vb[u[k]->var] != vbind[s] + 1)) s++;
            if (s == nbind) UFAIL("a uniform block the stages do not share (vertex binding %u)", vb[u[k]->var] - 1);
            if (!fvar[s]) UFAIL("the pixel shader does not bind block %u", fbind[s]);
            if (uv_rows(&V, u[k]->var, v_v4) <= u[k]->row || uv_rows(&F, fvar[s], t_v4) <= u[k]->row) UFAIL("block %u is not a vec4 array with row %u", fbind[s], u[k]->row);
            u[k]->var = fvar[s]; }
    }
    for (int j = 0; j < nt; j++) { kill[loc[tl[j]]] = 1; *locs |= 1u << tl[j]; }
    for (size_t i = body; i < fn;) {   // the two inputs are read as .x / .y floats only
        uint32_t op = fw[i] & 0xffff, len = fw[i] >> 16;
        if (!len || i + len > fn) UFAIL("bad instruction");
        if ((op == OpLoad && fw[i + 3] < B && kill[fw[i + 3]]) || (op == OpStore && fw[i + 1] < B && kill[fw[i + 1]])) UFAIL("location 7 / 8 loaded whole or stored");
        if (op == OpFunctionCall) for (uint32_t k = 4; k < len; k++) if (fw[i + k] < B && kill[fw[i + k]]) UFAIL("location 7 / 8 passed to a function");
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && fw[i + 3] < B && kill[fw[i + 3]]
            && (len != 5 || fw[i + 4] >= B || F.op[fw[i + 4]] != OpConstant || F.a2[fw[i + 4]] > 1)) UFAIL("location 7 / 8 read beyond .xy");
        i += len;
    }
    uint32_t p_uf = nb++, p_pv4 = nb++, p_pf = nb++, cf0 = nb++;   // (pointer types may repeat)
    // int constants: one id per distinct row / component value
    uint32_t cval[40], cid[40]; int nc = 0;
#define UV_CONST(val, idp) do { int q_ = 0; while (q_ < nc && cval[q_] != (val)) q_++; if (q_ == nc) { cval[nc] = (val); cid[nc++] = nb++; } *(idp) = cid[q_]; } while (0)
    uint32_t czero; UV_CONST(0, &czero);
    if (!put_n(&o, fw, 5)) UFAIL("out of memory");
    int in_ep = 0, label = 0, done = 0, bad = 0;
    for (size_t i = 5; i < fn;) {
        uint32_t op = fw[i] & 0xffff, len = fw[i] >> 16;
        if (i < body) {
            if (op == OpEntryPoint) {   // the interface without the two inputs
                size_t s = i + 3; while (s < i + len) { uint32_t x = fw[s++]; if (!(x & 0xff) || !(x & 0xff00) || !(x & 0xff0000) || !(x & 0xff000000u)) break; }   // past the name
                vec_t e = {0}; if (!put_n(&e, fw + i, s - i)) UFAIL("out of memory");
                for (size_t k = s; k < i + len; k++) if (!(fw[k] < B && kill[fw[k]])) put(&e, fw[k]);
                e.w[0] = (uint32_t)e.n << 16 | OpEntryPoint; if (!put_n(&o, e.w, e.n)) { free(e.w); UFAIL("out of memory"); } free(e.w); i += len; continue; }
            if ((op == OpDecorate || op == OpName) && len >= 2 && fw[i + 1] < B && kill[fw[i + 1]]) { i += len; continue; }
            if (op == OpVariable && len >= 4 && fw[i + 2] < B && kill[fw[i + 2]]) { i += len; continue; }   // made again below
        }
        if (i == body) {   // the new types, the constants and the Private variables after every global
            uint32_t y[16] = {4u << 16 | OpTypePointer, p_uf, SCUniform, t_f, 4u << 16 | OpTypePointer, p_pv4, SCPrivate, t_v4, 4u << 16 | OpTypePointer, p_pf, SCPrivate, t_f,
                              4u << 16 | OpConstant, t_f, cf0, 0};
            if (!put_n(&o, y, 16)) UFAIL("out of memory");
            // every row / component constant the forms need
            for (int j = 0; j < 2 + 2 * nt; j++) { uv_form *f = j < 2 ? &f6[j] : &ft[(j - 2) / 2][j & 1]; uv_uni *u[4] = {&f->p, &f->q, &f->t, &f->s}; uint32_t t_;
                for (int k = 0; k < 4; k++) if (u[k]->var) { if (nc > 36) UFAIL("too many constants"); UV_CONST(u[k]->row, &t_); UV_CONST(u[k]->comp, &t_); } }
            for (int q = 0; q < nc; q++) { uint32_t z[4] = {4u << 16 | OpConstant, t_i, cid[q], cval[q]}; if (!put_n(&o, z, 4)) UFAIL("out of memory"); }
            for (int j = 0; j < nt; j++) { uint32_t z[4] = {4u << 16 | OpVariable, p_pv4, loc[tl[j]], SCPrivate}; if (!put_n(&o, z, 4)) UFAIL("out of memory"); }
        }
        if (i >= body) {
            if (op == OpFunction) in_ep = fw[i + 2] == ep;
            if (op == OpLabel && in_ep && !label) { label = 1; if (!put_n(&o, fw + i, len)) UFAIL("out of memory"); i += len; continue; }
            if (label && !done && op != OpVariable && op != OpLineT && op != OpNoLineT) {   // after the entry block's variables: a from uv0, then each output
                done = 1;
#define UV_U(u, dst) do { uint32_t r_, c_, a_ = nb++, l_ = nb++; UV_CONST((u).row, &r_); UV_CONST((u).comp, &c_); \
                          uint32_t z_[11] = {7u << 16 | OpAccessChain, p_uf, a_, (u).var, czero, r_, c_, 4u << 16 | OpLoad, t_f, l_, a_}; if (!put_n(&o, z_, 11)) bad = 1; *(dst) = l_; } while (0)
#define UV_B(op_, a_, b_) uv_op(&o, &nb, &bad, op_, t_f, a_, b_)
                uint32_t lU = nb++, ux = nb++, uy = nb++, p0, q0, t0, p1, q1, t1;
                uint32_t y[14] = {4u << 16 | OpLoad, t_v4, lU, vU, 5u << 16 | OpCompositeExtractT, t_f, ux, lU, 0, 5u << 16 | OpCompositeExtractT, t_f, uy, lU, 1};
                if (!put_n(&o, y, 14)) bad = 1;
                UV_U(f6[0].p, &p0); UV_U(f6[0].q, &q0); UV_U(f6[0].t, &t0); UV_U(f6[1].p, &p1); UV_U(f6[1].q, &q1); UV_U(f6[1].t, &t1);
                if (f6[0].s.var) { uint32_t S; UV_U(f6[0].s, &S); ux = UV_B(OpFDivU, ux, S); }   // location 6 scaled (Ocarina's f545b7d8: times c4[9].w)
                if (f6[1].s.var) { uint32_t S; UV_U(f6[1].s, &S); uy = UV_B(OpFDivU, uy, S); }
                uint32_t x = UV_B(OpFSubU, ux, t0), yy = UV_B(OpFSubU, uy, t1), det = UV_B(OpFSubU, UV_B(OpFMul, p0, q1), UV_B(OpFMul, q0, p1));
                uint32_t ax = UV_B(OpFDivU, UV_B(OpFSubU, UV_B(OpFMul, x, q1), UV_B(OpFMul, q0, yy)), det), ay = UV_B(OpFDivU, UV_B(OpFSubU, UV_B(OpFMul, p0, yy), UV_B(OpFMul, p1, x)), det);
                for (int j = 0; j < nt; j++) { uint32_t r[2];
                    for (int k = 0; k < 2; k++) { uv_form *f = &ft[j][k]; uint32_t P, Q, T, S;
                        UV_U(f->p, &P); UV_U(f->q, &Q); UV_U(f->t, &T);
                        r[k] = UV_B(OpFAddT, UV_B(OpFAddT, UV_B(OpFMul, ax, P), UV_B(OpFMul, ay, Q)), T);
                        if (f->s.var) { UV_U(f->s, &S); r[k] = UV_B(OpFMul, r[k], S); } }
                    uint32_t cv = nb++, z[10] = {7u << 16 | OpCompositeConstruct, t_v4, cv, r[0], r[1], cf0, cf0, 3u << 16 | OpStore, loc[tl[j]], cv};
                    if (!put_n(&o, z, 10)) bad = 1; }
#undef UV_U
#undef UV_B
            }
            if ((op == OpAccessChain || op == OpInBoundsAccessChain) && fw[i + 3] < B && kill[fw[i + 3]]) {   // a chain into them: a Private float
                uint32_t y[5] = {fw[i], p_pf, fw[i + 2], fw[i + 3], fw[i + 4]}; if (!put_n(&o, y, 5)) UFAIL("out of memory"); i += len; continue; }
        }
        if (!put_n(&o, fw + i, len)) UFAIL("out of memory");
        i += len;
    }
#undef UV_CONST
    if (!done) UFAIL("no entry block");
    if (bad) UFAIL("out of memory");
    o.w[3] = nb; *out_nw = o.n;
    free(tab); free(kill); free(bnd); smod_close(&V); smod_close(&F);
    return o.w;
fail:
    free(o.w); free(tab); free(kill); free(bnd); smod_close(&V); smod_close(&F);
    return NULL;
#undef UFAIL
}
// DM_VK_WPOS_DEPTH (vka_spvpatch.h): Ocarina's Model.Product lit pass VS writes location 3 = L (xyz, its world position less the draw's offset c4[4]) and
// gl_Position = P (V, 1) with V = C (L + c4[4]) + cw, P = c3 rows 7 / 8 / 9 / 10, C | cw = c3 rows 0..2 (bcdec/WPOS-DEPTH-1214.md). Both are affine, so the pixel shader gets L
// back from gl_FragCoord: clip.w = 1 / FragCoord.w, clip.xy = ndc * clip.w with ndc from the viewport (c0 row VKA_WPOS_C0_ROW: ax bx ay by, ndc = FragCoord.xy * a + b,
// the replay's vkCmdSetViewport values), V = P3^-1 (clip.xyw - P.w), L = C^-1 (V - cw) - c4[4]. Exact on the triangle's plane, float rounding only: 3 components a vertex fewer.
// The vertex shader's expressions are matched exactly (one block, sums of products in any order); anything else is refused
typedef struct { uint32_t x; uv_uni u, v; int kind; } wp_term;   // kind 0: x * u, 1: u * v (two uniforms), 2: u alone
typedef struct { wp_term t[8]; int n; } wp_sum;
static uint32_t wp_canon(const uv_vs *c, uint32_t id) { while (id < c->M->bound && c->fwd[id]) id = c->fwd[id]; return id; }
static int wp_prod(const uv_vs *c, uint32_t a, uint32_t b, wp_sum *s) {
    if (s->n >= 8) return 0;
    wp_term *t = &s->t[s->n]; memset(t, 0, sizeof *t);
    if (uv_u(c, a, &t->u)) { if (uv_u(c, b, &t->v)) t->kind = 1; else t->x = wp_canon(c, b); }
    else if (uv_u(c, b, &t->u)) t->x = wp_canon(c, a);
    else return 0;
    s->n++; return 1;
}
// id as a sum of products of a value and a uniform float (FAdd, FMul, Fma)
static int wp_flat(const uv_vs *c, uint32_t id, wp_sum *s, int depth) {
    const uint32_t *d = uv_def(c, id); uv_uni u;
    if (!d || depth > 12) return 0;
    uint32_t op = d[0] & 0xffff;
    if (op == OpFAddT && d[1] == c->t_f) return wp_flat(c, d[3], s, depth + 1) && wp_flat(c, d[4], s, depth + 1);
    if (op == OpFMul && d[1] == c->t_f) return wp_prod(c, d[3], d[4], s);
    if (op == OpExtInst && (d[0] >> 16) == 8 && d[3] == c->glsl && d[4] == GlslFma) return wp_prod(c, d[5], d[6], s) && wp_flat(c, d[7], s, depth + 1);
    if (uv_u(c, id, &u) && s->n < 8) { memset(&s->t[s->n], 0, sizeof s->t[0]); s->t[s->n].u = u; s->t[s->n++].kind = 2; return 1; }
    return 0;
}
static int wp_is(const uv_uni *u, uint32_t var, uint32_t row, uint32_t comp) { return u->var == var && u->row == row && u->comp == comp; }
// s == x0 * U[row].x + x1 * U[row].y + x2 * U[row].z + U[row].w, the x found (wp_canon ids) or given (x[k] != 0)
static int wp_dot(const wp_sum *s, uint32_t var, uint32_t row, uint32_t x[3]) {
    int seen = 0;
    if (s->n != 4) return 0;
    for (int i = 0; i < 4; i++) { const wp_term *t = &s->t[i];
        if (t->kind == 2 && wp_is(&t->u, var, row, 3)) { seen |= 8; continue; }
        if (t->kind != 0 || t->u.var != var || t->u.row != row || t->u.comp > 2 || (seen >> t->u.comp & 1)) return 0;
        if (x[t->u.comp] && x[t->u.comp] != t->x) return 0;
        x[t->u.comp] = t->x; seen |= 1 << t->u.comp; }
    return seen == 15;
}
// s == L . C[j].xyz + O . C[j].xyz + C[j].w (O: c4 row 4)
static int wp_view(const wp_sum *s, uint32_t c3, uint32_t c4, uint32_t j, const uint32_t L[3]) {
    int seen = 0;
    if (s->n != 7) return 0;
    for (int i = 0; i < 7; i++) { const wp_term *t = &s->t[i];
        if (t->kind == 2) { if (!wp_is(&t->u, c3, j, 3) || (seen & 64)) return 0; seen |= 64; continue; }
        if (t->kind == 0) { int k = 0; while (k < 3 && !(t->x == L[k] && wp_is(&t->u, c3, j, (uint32_t)k))) k++;
                            if (k == 3 || (seen >> k & 1)) return 0; seen |= 1 << k; continue; }
        int k = 0; while (k < 3 && !((wp_is(&t->u, c4, 4, (uint32_t)k) && wp_is(&t->v, c3, j, (uint32_t)k)) || (wp_is(&t->v, c4, 4, (uint32_t)k) && wp_is(&t->u, c3, j, (uint32_t)k)))) k++;
        if (k == 3 || (seen >> (3 + k) & 1)) return 0; seen |= 1 << (3 + k); }
    return seen == 127;
}
enum { OpTypeMatrixW = 24, OpCompositeInsertW = 82, OpVectorTimesMatrixW = 144, GlslMatrixInverse = 34, BIPositionW = 0, BIFragCoordW = 15 };
uint32_t *vka_spv_wpos(const uint32_t *vw, size_t vn, const uint32_t *fw, size_t fn, const uint32_t vbind[2], const uint32_t fbind[3], size_t *out_nw, char *err, size_t errn) {
#define WFAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    spvmod_t V, F; vec_t o = {0}; err[0] = 0;
    uint32_t *tab = NULL, *bnd = NULL; uint8_t *kill = NULL;
    int vok = smod_open(&V, vw, vn), fok = smod_open(&F, fw, fn);
    if (!vok || !fok) WFAIL("not SPIR-V");
    // The vertex shader: its stores to location 3 (.xyz) and gl_Position (.x .y .w)
    uint32_t VB = V.bound, *def, *fwd, *cur, *oloc, *vb, L[3] = {0}, pos[4] = {0}, v_f = 0, v_v4 = 0, v_glsl = 0, v_ep = 0, v_pv = 0;
    if (!(tab = calloc(VB, 5 * 4))) WFAIL("out of memory");
    def = tab; fwd = tab + VB; cur = tab + 2 * VB; oloc = tab + 3 * VB; vb = tab + 4 * VB;
    size_t vbody = vn; int labels = 0, nfn = 0;
    for (size_t i = 5; i < vn;) {
        uint32_t op = vw[i] & 0xffff, len = vw[i] >> 16;
        if (!len || i + len > vn) WFAIL("bad vertex instruction");
        if (op == OpFunction) { vbody = i; break; }
        if (op == OpEntryPoint && len >= 3 && !v_ep) v_ep = vw[i + 2];
        if (op == OpDecorate && len >= 4 && vw[i + 1] < VB) { uint32_t v = vw[i + 1];
            if (vw[i + 2] == DecLocation && V.op[v] == OpVariable && V.a2[v] == SCOutput) oloc[v] = vw[i + 3] + 1;
            if (vw[i + 2] == DecBinding) vb[v] = vw[i + 3] + 1; }
        if (op == OpMemberDecorateL && len >= 5 && vw[i + 2] == 0 && vw[i + 3] == DecBuiltIn && vw[i + 4] == BIPositionW) v_pv = vw[i + 1];   // the gl_PerVertex struct
        if (op == OpExtInstImportT && len >= 6 && !memcmp(vw + i + 2, "GLSL.std.450", 13)) v_glsl = vw[i + 1];
        if (op == OpTypeFloat && vw[i + 2] == 32) v_f = vw[i + 1];
        if (op == OpTypeVector && vw[i + 2] == v_f && vw[i + 3] == 4) v_v4 = vw[i + 1];
        i += len;
    }
    for (size_t i = 5; i < vbody; i += vw[i] >> 16) if ((vw[i] & 0xffff) == OpDecorate && (vw[i] >> 16) >= 4 && vw[i + 1] < VB && vw[i + 2] == DecDescriptorSet && vw[i + 3]) vb[vw[i + 1]] = 0;
    if (!v_glsl || !v_f || !v_v4 || !v_pv) WFAIL("vertex shader without GLSL.std.450, float, vec4 or gl_PerVertex");
    for (size_t i = vbody; i < vn;) {
        uint32_t op = vw[i] & 0xffff, len = vw[i] >> 16;
        if (!len || i + len > vn) WFAIL("bad vertex instruction");
        if (op == OpFunction && ++nfn == 1 && (len < 3 || vw[i + 2] != v_ep)) WFAIL("vertex entry point is not the first function");
        if (op == OpLabel && nfn == 1 && ++labels > 1) WFAIL("vertex shader branches");
        if (op == OpFunctionCall && nfn == 1) for (uint32_t k = 4; k < len; k++) { uint32_t p = vw[i + k], aop = p < VB && def[p] ? vw[def[p]] & 0xffff : 0;
            if (aop == OpAccessChain || aop == OpInBoundsAccessChain) { p = vw[def[p] + 3]; aop = p < VB && def[p] ? vw[def[p]] & 0xffff : 0; }
            if (aop == OpVariable) cur[p] = 0; }
        if ((op == OpVariable || op == OpLoad || op == OpAccessChain || op == OpInBoundsAccessChain || op == OpFMul || op == OpFAddT || op == OpExtInst || op == OpCompositeInsertW) && len >= 3 && vw[i + 2] < VB) def[vw[i + 2]] = (uint32_t)i;
        if (op == OpLoad && len >= 4 && vw[i + 2] < VB && vw[i + 3] < VB && def[vw[i + 3]] && (vw[def[vw[i + 3]]] & 0xffff) == OpVariable) fwd[vw[i + 2]] = cur[vw[i + 3]];
        if (op == OpStore && len >= 3 && vw[i + 1] < VB && vw[i + 2] < VB) { uint32_t p = vw[i + 1];
            const uint32_t *a = def[p] ? vw + def[p] : NULL, aop = a ? a[0] & 0xffff : 0, al = a ? a[0] >> 16 : 0;
            int chain = aop == OpAccessChain || aop == OpInBoundsAccessChain;
            uint32_t base = chain && a[3] < VB ? a[3] : 0, pvar = base && V.op[base] == OpVariable && V.a1[base] < VB && V.op[V.a1[base]] == OpTypePointer && V.a2[V.a1[base]] == v_pv;
            if (aop == OpVariable) cur[p] = vw[i + 2];
            else if (oloc[p] == 4) { if (L[0] | L[1] | L[2]) WFAIL("location 3 stored whole after its components"); }   // (the translator's initial zero)
            else if (chain && base && oloc[base] == 4) {
                if (al != 5 || a[4] >= VB || V.op[a[4]] != OpConstant) WFAIL("location 3 stored through another chain");
                uint32_t k = V.a2[a[4]]; if (k < 3) { if (L[k]) WFAIL("location 3 stored twice"); L[k] = vw[i + 2]; } }
            else if (pvar) {   // gl_Position: (var, 0, k) a component; (var, 0) whole: the initial value, or after the components the depth fix-up (its .z replaced)
                if (al < 5 || a[4] >= VB || V.op[a[4]] != OpConstant) WFAIL("gl_PerVertex stored whole");
                if (V.a2[a[4]] != 0) { }   // gl_PointSize and the rest: not read here
                else if (al == 6) { if (a[5] >= VB || V.op[a[5]] != OpConstant || V.a2[a[5]] > 3) WFAIL("gl_Position stored through another chain");
                    uint32_t k = V.a2[a[5]]; if (k != 2) { if (pos[k] && V.op[pos[k]] != OpConstant) WFAIL("gl_Position stored twice"); pos[k] = vw[i + 2]; } }   // (over the initial constant)
                else if (al == 5 && (pos[0] | pos[1] | pos[3])) { const uint32_t *x = def[vw[i + 2]] ? vw + def[vw[i + 2]] : NULL;   // an OpCompositeInsert of .z into a load
                    const uint32_t *l = x && (x[0] & 0xffff) == OpCompositeInsertW && (x[0] >> 16) == 6 && x[5] == 2 && x[4] < VB && def[x[4]] ? vw + def[x[4]] : NULL;
                    if (!l || (l[0] & 0xffff) != OpLoad) WFAIL("gl_Position stored whole after its components"); } }
            else if (chain && base && def[base] && (vw[def[base]] & 0xffff) == OpVariable) cur[base] = 0; }
        i += len;
    }
    if (!L[0] || !L[1] || !L[2] || !pos[0] || !pos[1] || !pos[3]) WFAIL("location 3 .xyz or gl_Position .xyw not stored");
    uv_vs C = {vw, &V, def, fwd, v_glsl, v_f};
    uint32_t vc3 = 0, vc4 = 0, Vv[3] = {0};
    for (uint32_t v = 0; v < VB; v++) if (V.op[v] == OpVariable && V.a2[v] == SCUniform && vb[v]) { if (vb[v] == vbind[0] + 1) vc3 = v; if (vb[v] == vbind[1] + 1) vc4 = v; }
    if (!vc3 || !vc4) WFAIL("vertex shader without uniform slots 0 and 1");
    for (int k = 0; k < 3; k++) L[k] = wp_canon(&C, L[k]);
    static const uint32_t prow[3] = {7, 8, 10}, pk[3] = {0, 1, 3};
    for (int r = 0; r < 3; r++) { wp_sum s = {0};
        if (!wp_flat(&C, pos[pk[r]], &s, 0) || !wp_dot(&s, vc3, prow[r], Vv)) WFAIL("gl_Position.%c is not c3[%u] . (V, 1)", "xyzw"[pk[r]], prow[r]); }
    for (uint32_t j = 0; j < 3; j++) { wp_sum s = {0};
        if (!wp_flat(&C, Vv[j], &s, 0) || !wp_view(&s, vc3, vc4, j, L)) WFAIL("V.%c is not c3[%u] . (location 3 + c4[4], 1)", "xyz"[j], j); }
    // The pixel shader
    uint32_t B = F.bound, nb = B, loc3 = 0, fc = 0, ep = 0, t_f = 0, t_v4 = 0, t_v3 = 0, t_i = 0, fvar[3] = {0};
    size_t body = fn;
    if (!(kill = calloc(B, 1)) || !(bnd = calloc(B, 4))) WFAIL("out of memory");
    for (size_t i = 5; i < fn;) {
        uint32_t op = fw[i] & 0xffff, len = fw[i] >> 16;
        if (!len || i + len > fn) WFAIL("bad instruction");
        if (op == OpFunction) { body = i; break; }
        if (op == OpDecorate && len >= 3 && fw[i + 1] < B) { uint32_t v = fw[i + 1];
            if (fw[i + 2] == DecLocation && len >= 4) { if (fw[i + 3] == 3 && F.op[v] == OpVariable && F.a2[v] == SCInput) loc3 = v; }
            else if (fw[i + 2] == DecBinding && len >= 4) bnd[v] |= fw[i + 3] + 1;
            else if (fw[i + 2] == DecDescriptorSet && len >= 4) { if (fw[i + 3]) bnd[v] = 0x80000000u; }
            else if (fw[i + 2] == DecBuiltIn && len >= 4) { if (fw[i + 3] == BIFragCoordW) fc = v; }
            else kill[v] = 2; }
        if (op == OpEntryPoint && len >= 3) { if (ep || fw[i + 1] != 4) WFAIL("not one fragment entry point"); ep = fw[i + 2]; }
        if (op == OpTypeFloat && fw[i + 2] == 32) t_f = fw[i + 1];
        if (op == OpTypeInt && fw[i + 2] == 32 && !t_i) t_i = fw[i + 1];
        if (op == OpTypeVector && fw[i + 2] == t_f && fw[i + 3] == 4) t_v4 = fw[i + 1];
        if (op == OpTypeVector && fw[i + 2] == t_f && fw[i + 3] == 3) t_v3 = fw[i + 1];
        i += len;
    }
    if (!ep || !t_f || !t_i || !t_v4) WFAIL("no entry point, float, int or vec4");
    if (!loc3 || F.a1[loc3] >= B || F.op[F.a1[loc3]] != OpTypePointer || F.a2[F.a1[loc3]] != t_v4) WFAIL("input 3 missing or not a vec4");
    if (kill[loc3]) WFAIL("input 3 has decorations beyond its location");
    if (!fc || F.op[fc] != OpVariable || F.a2[fc] != SCInput || F.a1[fc] >= B || F.a2[F.a1[fc]] != t_v4) WFAIL("no gl_FragCoord");
    for (uint32_t v = 0; v < B; v++) for (int k = 0; k < 3; k++) if (F.op[v] == OpVariable && F.a2[v] == SCUniform && bnd[v] == fbind[k] + 1) fvar[k] = v;
    if (!fvar[0] || !fvar[1] || !fvar[2]) WFAIL("the pixel shader does not bind c3, c4 and c0");
    if (uv_rows(&F, fvar[0], t_v4) <= 10 || uv_rows(&F, fvar[1], t_v4) <= 4 || uv_rows(&F, fvar[2], t_v4) <= VKA_WPOS_C0_ROW) WFAIL("c3, c4 or c0 is not a vec4 array that long");
    memset(kill, 0, B); kill[loc3] = 1;
    for (size_t i = body; i < fn;) {   // read as .x .y .z floats, or whole by DM_VK_TAN_DERIV's frame (its load, then .xyz)
        uint32_t op = fw[i] & 0xffff, len = fw[i] >> 16;
        if (!len || i + len > fn) WFAIL("bad instruction");
        if (op == OpLoad && fw[i + 3] < B && kill[fw[i + 3]]) { const uint32_t *s = fw + i + len;
            if (i + len + 8 > fn || s[0] != (8u << 16 | OpVectorShuffleT) || s[3] != fw[i + 2] || s[4] != fw[i + 2] || s[5] != 0 || s[6] != 1 || s[7] != 2) WFAIL("location 3 loaded whole"); }
        if (op == OpStore && fw[i + 1] < B && kill[fw[i + 1]]) WFAIL("location 3 stored");
        if (op == OpFunctionCall) for (uint32_t k = 4; k < len; k++) if (fw[i + k] < B && kill[fw[i + k]]) WFAIL("location 3 passed to a function");
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && fw[i + 3] < B && kill[fw[i + 3]]
            && (len != 5 || fw[i + 4] >= B || F.op[fw[i + 4]] != OpConstant || F.a2[fw[i + 4]] > 2)) WFAIL("location 3 read beyond .xyz");
        i += len;
    }
    int mk_v3 = !t_v3; if (mk_v3) t_v3 = nb++;
    uint32_t t_m3 = nb++, p_uv4 = nb++, p_pv4 = nb++, p_pf = nb++, cf1 = nb++, ci[6], crow[6] = {0, 1, 2, 4, 7, 8}, c10 = nb++, cvp = nb++;
    for (int k = 0; k < 6; k++) ci[k] = nb++;
    if (!put_n(&o, fw, 5)) WFAIL("out of memory");
    int in_ep = 0, label = 0, done = 0;
    for (size_t i = 5; i < fn;) {
        uint32_t op = fw[i] & 0xffff, len = fw[i] >> 16;
        if (i < body) {
            if (op == OpEntryPoint) {   // the interface without location 3
                size_t s = i + 3; while (s < i + len) { uint32_t x = fw[s++]; if (!(x & 0xff) || !(x & 0xff00) || !(x & 0xff0000) || !(x & 0xff000000u)) break; }
                vec_t e = {0}; if (!put_n(&e, fw + i, s - i)) WFAIL("out of memory");
                for (size_t k = s; k < i + len; k++) if (!(fw[k] < B && kill[fw[k]])) put(&e, fw[k]);
                e.w[0] = (uint32_t)e.n << 16 | OpEntryPoint; if (!put_n(&o, e.w, e.n)) { free(e.w); WFAIL("out of memory"); } free(e.w); i += len; continue; }
            if ((op == OpDecorate || op == OpName) && len >= 2 && fw[i + 1] < B && kill[fw[i + 1]]) { i += len; continue; }
            if (op == OpVariable && len >= 4 && fw[i + 2] < B && kill[fw[i + 2]]) { i += len; continue; }   // made again below
        }
        if (i == body) {   // types, constants and the Private variable after every global (pointer and vector types may repeat)
            uint32_t y[80]; int k = 0;
            if (mk_v3) { y[k++] = 4u << 16 | OpTypeVector; y[k++] = t_v3; y[k++] = t_f; y[k++] = 3; }
            y[k++] = 4u << 16 | OpTypeMatrixW; y[k++] = t_m3; y[k++] = t_v3; y[k++] = 3;
            y[k++] = 4u << 16 | OpTypePointer; y[k++] = p_uv4; y[k++] = SCUniform; y[k++] = t_v4;
            y[k++] = 4u << 16 | OpTypePointer; y[k++] = p_pv4; y[k++] = SCPrivate; y[k++] = t_v4;
            y[k++] = 4u << 16 | OpTypePointer; y[k++] = p_pf; y[k++] = SCPrivate; y[k++] = t_f;
            y[k++] = 4u << 16 | OpConstant; y[k++] = t_f; y[k++] = cf1; y[k++] = 0x3f800000u;
            for (int j = 0; j < 6; j++) { y[k++] = 4u << 16 | OpConstant; y[k++] = t_i; y[k++] = ci[j]; y[k++] = crow[j]; }
            y[k++] = 4u << 16 | OpConstant; y[k++] = t_i; y[k++] = c10; y[k++] = 10;
            y[k++] = 4u << 16 | OpConstant; y[k++] = t_i; y[k++] = cvp; y[k++] = VKA_WPOS_C0_ROW;
            y[k++] = 4u << 16 | OpVariable; y[k++] = p_pv4; y[k++] = loc3; y[k++] = SCPrivate;
            if (!put_n(&o, y, k)) WFAIL("out of memory");
        }
        if (i >= body) {
            if (op == OpFunction) in_ep = fw[i + 2] == ep;
            if (op == OpLabel && in_ep && !label) { label = 1; if (!put_n(&o, fw + i, len)) WFAIL("out of memory"); i += len; continue; }
            if (label && !done && op != OpVariable && op != OpLineT && op != OpNoLineT) {   // after the entry block's variables: L, stored before any read
                done = 1;
                uint32_t g = 0; for (size_t s = 5; s < body; s += fw[s] >> 16) if ((fw[s] & 0xffff) == OpExtInstImportT && (fw[s] >> 16) >= 6 && !memcmp(fw + s + 2, "GLSL.std.450", 13)) g = fw[s + 1];
                if (!g) WFAIL("no GLSL.std.450");
                vec_t *q = &o; int bad = 0;
#define WP(...) do { uint32_t z_[] = {__VA_ARGS__}; z_[0] |= (uint32_t)(sizeof z_ / 4) << 16; if (!put_n(q, z_, sizeof z_ / 4)) bad = 1; } while (0)
                uint32_t row[8], rr[8], idx[8] = {ci[0], ci[1], ci[2], ci[4], ci[5], c10, ci[3], cvp}, rvar[8] = {fvar[0], fvar[0], fvar[0], fvar[0], fvar[0], fvar[0], fvar[1], fvar[2]};
                for (int k = 0; k < 8; k++) { uint32_t a = nb++; row[k] = nb++; rr[k] = nb++;   // c3 0 1 2 7 8 10, c4 4, c0 VKA_WPOS_C0_ROW; rr: .xyz
                    WP(OpAccessChain, p_uv4, a, rvar[k], ci[0], idx[k]); WP(OpLoad, t_v4, row[k], a); WP(OpVectorShuffleT, t_v3, rr[k], row[k], row[k], 0, 1, 2); }
                uint32_t f = nb++, fx = nb++, fy = nb++, fwv = nb++, e[4], wv = nb++, nx = nb++, ny = nb++, cx = nb++, cy = nb++;
                WP(OpLoad, t_v4, f, fc); WP(OpCompositeExtractT, t_f, fx, f, 0); WP(OpCompositeExtractT, t_f, fy, f, 1); WP(OpCompositeExtractT, t_f, fwv, f, 3);
                for (int k = 0; k < 4; k++) { e[k] = nb++; WP(OpCompositeExtractT, t_f, e[k], row[7], (uint32_t)k); }
                WP(OpFDivU, t_f, wv, cf1, fwv);
                WP(OpExtInst, t_f, nx, g, GlslFma, fx, e[0], e[1]); WP(OpExtInst, t_f, ny, g, GlslFma, fy, e[2], e[3]);
                WP(OpFMul, t_f, cx, nx, wv); WP(OpFMul, t_f, cy, ny, wv);
                uint32_t pw[3], cw[3];
                for (int k = 0; k < 3; k++) { pw[k] = nb++; WP(OpCompositeExtractT, t_f, pw[k], row[3 + k], 3); cw[k] = nb++; WP(OpCompositeExtractT, t_f, cw[k], row[k], 3); }
                uint32_t clip = nb++, pwv = nb++, b = nb++, mp = nb++, ip = nb++, Vv2 = nb++, cwv = nb++, u = nb++, mc = nb++, ic = nb++, Lw = nb++, Lv = nb++, out = nb++;
                WP(OpCompositeConstruct, t_v3, clip, cx, cy, wv); WP(OpCompositeConstruct, t_v3, pwv, pw[0], pw[1], pw[2]); WP(OpFSubU, t_v3, b, clip, pwv);
                // A (rows P7 P8 P10) V = b: mp has them as columns (mp = A^T), V = b * inverse(mp) (= inverse(A) b)
                WP(OpCompositeConstruct, t_m3, mp, rr[3], rr[4], rr[5]); WP(OpExtInst, t_m3, ip, g, GlslMatrixInverse, mp); WP(OpVectorTimesMatrixW, t_v3, Vv2, b, ip);
                WP(OpCompositeConstruct, t_v3, cwv, cw[0], cw[1], cw[2]); WP(OpFSubU, t_v3, u, Vv2, cwv);
                WP(OpCompositeConstruct, t_m3, mc, rr[0], rr[1], rr[2]); WP(OpExtInst, t_m3, ic, g, GlslMatrixInverse, mc); WP(OpVectorTimesMatrixW, t_v3, Lw, u, ic);
                WP(OpFSubU, t_v3, Lv, Lw, rr[6]);
                WP(OpCompositeConstruct, t_v4, out, Lv, cf1); WP(OpStore, loc3, out);
#undef WP
                if (bad) WFAIL("out of memory");
            }
            if ((op == OpAccessChain || op == OpInBoundsAccessChain) && fw[i + 3] < B && kill[fw[i + 3]]) {   // a chain into it: a Private float
                uint32_t y[5] = {fw[i], p_pf, fw[i + 2], fw[i + 3], fw[i + 4]}; if (!put_n(&o, y, 5)) WFAIL("out of memory"); i += len; continue; }
        }
        if (!put_n(&o, fw + i, len)) WFAIL("out of memory");
        i += len;
    }
    if (!done) WFAIL("no entry block");
    o.w[3] = nb; *out_nw = o.n;
    free(tab); free(kill); free(bnd); smod_close(&V); smod_close(&F);
    return o.w;
fail:
    free(o.w); free(tab); free(kill); free(bnd); smod_close(&V); smod_close(&F);
    return NULL;
#undef WFAIL
}
// vka_spv_s2f_mask: each OpConvertSToF to the module's 32-bit float of an OpSelect between the integer constants -1 and 0 made an OpSelect between -1.0 and 0.0 (constants
// added before the first function where missing). Port of shirai91/nx2android 0d7c28b (#695): PowerVR's compiler converts float(b ? -1 : 0) as +1.0 for true, so a shader
// reading Maxwell's front-facing input that way took front faces for back faces (Animal Crossing: 338 two-sided materials lit from behind). → NULL when the module has none
uint32_t *vka_spv_s2f_mask(const uint32_t *w, size_t nw, size_t *out_nw, uint32_t *sites) {
    if (nw < 5 || w[0] != 0x07230203) return NULL;
    uint32_t bound = w[3], ftype = 0, fneg = 0, fzero = 0, n = 0; size_t first_fn = 0;
    uint8_t *kind = calloc(bound, 1);   // 1: the constant -1, 2: the constant 0, 3: select(c, -1, 0), 4: select(c, 0, -1), 5: a conversion to rewrite
    uint32_t *cond = calloc(bound, 4); vec_t o = {0};
    if (!kind || !cond) goto none;
    for (size_t i = 5; i < nw;) { uint32_t k = w[i] >> 16, op = w[i] & 0xffff; if (!k || i + k > nw) goto none;
        if (op == 54 && !first_fn) first_fn = i;   // OpFunction
        if (op == 22 && k == 3 && w[i + 2] == 32 && !first_fn) ftype = w[i + 1];   // OpTypeFloat 32
        if (op == 43 && k == 4 && w[i + 2] < bound && (w[i + 3] == 0xFFFFFFFFu || !w[i + 3])) kind[w[i + 2]] = w[i + 3] ? 1 : 2;   // OpConstant (ints; floats 0 too, harmless)
        if (op == 169 && k == 6 && w[i + 2] < bound && w[i + 4] < bound && w[i + 5] < bound) {   // OpSelect
            uint8_t a = kind[w[i + 4]], b = kind[w[i + 5]];
            if ((a == 1 && b == 2) || (a == 2 && b == 1)) { kind[w[i + 2]] = a == 1 ? 3 : 4; cond[w[i + 2]] = w[i + 3]; } }
        if (op == 111 && k == 4 && ftype && w[i + 1] == ftype && w[i + 2] < bound && w[i + 3] < bound && (kind[w[i + 3]] == 3 || kind[w[i + 3]] == 4)) { kind[w[i + 2]] = 5; n++; }
        i += k; }
    if (!n || !first_fn) goto none;
    for (size_t i = 5; i < first_fn; i += w[i] >> 16)   // the float constants the module has
        if ((w[i] & 0xffff) == 43 && (w[i] >> 16) == 4 && w[i + 1] == ftype) { if (w[i + 3] == 0xBF800000u) fneg = w[i + 2]; else if (!w[i + 3]) fzero = w[i + 2]; }
    uint32_t nb = bound, add_neg = !fneg, add_zero = !fzero;
    if (add_neg) fneg = nb++;
    if (add_zero) fzero = nb++;
    if (!put_n(&o, w, 5)) goto none;
    for (size_t i = 5; i < nw;) { uint32_t k = w[i] >> 16, op = w[i] & 0xffff;
        if (i == first_fn) {
            uint32_t c[8] = {4u << 16 | 43, ftype, fneg, 0xBF800000u, 4u << 16 | 43, ftype, fzero, 0};
            if ((add_neg && !put_n(&o, c, 4)) || (add_zero && !put_n(&o, c + 4, 4))) goto none; }
        if (op == 111 && k == 4 && w[i + 2] < bound && kind[w[i + 2]] == 5) {
            uint32_t s = w[i + 3], t = kind[s] == 3, x[6] = {6u << 16 | 169, w[i + 1], w[i + 2], cond[s], t ? fneg : fzero, t ? fzero : fneg};
            if (!put_n(&o, x, 6)) goto none;
        } else if (!put_n(&o, w + i, k)) goto none;
        i += k; }
    o.w[3] = nb; *out_nw = o.n; *sites = n; free(kind); free(cond); return o.w;
none:
    free(kind); free(cond); free(o.w); return NULL;
}
// vka_spv_txd_swap (DM_VK_TXD_SWAP): the translator hands TXD's derivative registers to Grad in register order, dPdx = (Rb, Rb+1) and dPdy = (Rb+2, Rb+3), but the
// hardware interleaves them: dPdx.x, dPdy.x, dPdx.y, dPdy.y (yuzu emit_spirv_image.cpp; bcdec/TXD-GRADIENT-2026-12-08.md). Each explicit-lod sample whose Grad pair is two
// 2-component float vectors gets dPdx' = shuffle(dPdx, dPdy, 0, 2) and dPdy' = shuffle(dPdx, dPdy, 1, 3) before it. Left as they are (counted in *left): scalar and
// 3-component pairs (their order is unchecked: 3D, cube) and pairs whose second components are both the constant 0 (Maxwell's 1D-as-2D is already right; all-zero pairs).
// → a malloc'd copy (*out_nw words, *fixed samples), NULL when none was fixed. Checked byte for byte against a Python reference (bcdec/TXD-SWAP-2026-12-08.md)
uint32_t *vka_spv_txd_swap(const uint32_t *w, size_t nw, size_t *out_nw, uint32_t *fixed, uint32_t *left) {
    *fixed = *left = 0;
    if (nw < 5 || w[0] != 0x07230203 || w[3] > (1u << 24)) return NULL;
    uint32_t bound = w[3], nb = bound, *ty = calloc(bound, 4), *sec = calloc(bound, 4); size_t first_fn = 0;
    uint8_t *fl = calloc(bound, 1);   // 1: the 32-bit float type, 2: a 2-vector of it, 4: a float constant 0
    vec_t o = {0};
    if (!ty || !sec || !fl) goto none;
    for (size_t i = 5; i < nw;) { uint32_t len = w[i] >> 16, op = w[i] & 0xffff; if (!len || i + len > nw) goto none;
        if (op == 54 && !first_fn) first_fn = i;   // OpFunction
        if (op == 22 && len >= 3 && w[i + 1] < bound && w[i + 2] == 32) fl[w[i + 1]] |= 1;   // OpTypeFloat 32
        if (op == 23 && len >= 4 && w[i + 1] < bound && w[i + 2] < bound && (fl[w[i + 2]] & 1) && w[i + 3] == 2) fl[w[i + 1]] |= 2;   // OpTypeVector float 2
        if (op == 43 && len == 4 && w[i + 1] < bound && (fl[w[i + 1]] & 1) && w[i + 2] < bound && !(w[i + 3] & 0x7fffffffu)) fl[w[i + 2]] |= 4;   // OpConstant ±0.0
        if (op == 46 && len >= 3 && w[i + 2] < bound) fl[w[i + 2]] |= 4;   // OpConstantNull
        if ((op == 44 || op == 80) && len == 5 && w[i + 2] < bound) sec[w[i + 2]] = w[i + 4];   // OpConstantComposite / OpCompositeConstruct of two: the second
        if (len >= 3 && w[i + 2] < bound && (first_fn ? !no_result(op) : op == 1 || (op >= 41 && op <= 52 && op != 45 && op != 47) || op == 59)) ty[w[i + 2]] = w[i + 1];
        i += len; }
    if (!put_n(&o, w, 5)) goto none;
    for (size_t i = 5; i < nw;) { uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        uint32_t mi = op == 88 || op == 92 || op == 306 || op == 310 ? 5 : op == 90 || op == 94 || op == 308 || op == 312 ? 6 : 0;   // Image(Sparse)Sample(Proj)(Dref)ExplicitLod: the mask
        if (mi && len > mi + 2 && (w[i + mi] & 4)) {   // Grad, after Bias / Lod when set
            uint32_t g = mi + 1 + (uint32_t)__builtin_popcount(w[i + mi] & 3), dx = g + 1 < len ? w[i + g] : 0, dy = g + 1 < len ? w[i + g + 1] : 0;
            uint32_t t = dx < bound ? ty[dx] : 0;
            if (t && t < bound && dy < bound && ty[dy] == t && (fl[t] & 2) && !(sec[dx] < bound && sec[dy] < bound && (fl[sec[dx]] & 4) && (fl[sec[dy]] & 4))) {
                uint32_t a = nb++, b = nb++, x[14] = {7u << 16 | 79, t, a, dx, dy, 0, 2, 7u << 16 | 79, t, b, dx, dy, 1, 3};   // OpVectorShuffle
                size_t at = o.n;
                if (!put_n(&o, x, 14) || !put_n(&o, w + i, len)) goto none;
                o.w[at + 14 + g] = a; o.w[at + 14 + g + 1] = b; ++*fixed; i += len; continue;
            }
            ++*left;
        }
        if (!put_n(&o, w + i, len)) goto none;
        i += len; }
    if (!*fixed) goto none;
    o.w[3] = nb; *out_nw = o.n; free(ty); free(sec); free(fl); return o.w;
none:
    free(ty); free(sec); free(fl); free(o.w); return NULL;
}
// vka_spv_deriv_native (DM_VK_DERIV_NATIVE): a shader's own ddx / ddy (NVIDIA SHFL.BFLY lane ^ 1 / ^ 2, then FSWZADD mode 0x66 / 0x5A) reaches the translator as a call
// to its shuffle-xor helper and a lane table: d = TA[i] * shuffled + TB[i] * own, i = (mode >> 2 * (lane & 3)) & 3. Each such chain whose table gives v[l | k] - v[l & ~k]
// for all four lanes becomes OpDPdxFine / OpDPdyFine of the same value, made where the call was (it is then a copy of the own value; the FAdd a copy of the derivative).
// Only in a single-entry fragment module, on the top level of main before any kill / return, the shuffle's value, mask and index stored in the call's block, the source
// variable only loaded between its load and the FAdd, no loop opened in between, and the call result, its variable, out flag and the table's inputs used by nothing else
// (counted over every word of the functions: a literal that happens to equal one of them only leaves the chain). Anything else stays as it is and is counted in *left.
// Two forms of the translator's output: the helper's arguments in Function variables (the library v-439687cfde48, 2026-12-08), or passed as values (every translation since,
// with the index masked to 5 bits since the upstream merge f26ceb4ef: lane ^ (index & 31)): there the value, index and mask are the call's operands (the value V an integer id,
// index and mask constants) and the result goes straight into the bitcast; the own value is the float of V (V = bitcast(own), or own = bitcast(V) where the register held an
// integer). SSA ids do not change, so nothing between needs checking; the derivative is taken of a bitcast of V made at the call (bcdec/MERGE-TANDERIV-2026-12-09.md)
// → a malloc'd copy (*out_nw words, *done chains), NULL when none was replaced. Checked byte for byte against bcdec/derivnative/qd_ref.py (bcdec/DERIV-NATIVE-2026-12-08.md)
static int dn_const(const uint32_t *w, const uint32_t *def, uint32_t bound, uint32_t id, uint32_t *v) {
    size_t d = id < bound ? def[id] : 0;
    if (!d || (w[d] & 0xffff) != 43 || (w[d] >> 16) != 4) return 0;   // OpConstant, 32 bits
    *v = w[d + 3]; return 1;
}
static size_t dn_def(const uint32_t *w, const uint32_t *def, uint32_t bound, uint32_t id, uint32_t op, uint32_t len) {   // the defining instruction when it is op of len words
    size_t d = id < bound ? def[id] : 0;
    return d && (w[d] & 0xffff) == op && (w[d] >> 16) == len ? d : 0;
}
uint32_t *vka_spv_deriv_native(const uint32_t *w, size_t nw, size_t *out_nw, uint32_t *done, uint32_t *left) {
    *done = *left = 0;
    if (nw < 5 || w[0] != 0x07230203 || w[3] > (1u << 24)) return NULL;
    typedef struct { size_t call, fadd, vb; uint32_t k, ok, loops, q, ssa; } dn_chain;
    uint32_t bound = w[3], nb = bound, ep = 0, neps = 0, lanev = 0, has_dc = 0, fid = 0, np = 0, nsh = 0, xok = 0, infn = 0, par[4] = {0};
    size_t cap_sh = 0, m0 = 0, m1 = 0, nc = 0;
    uint32_t *def = calloc(bound, 4), *occ = calloc(bound, 4), *sv = calloc(bound, 4), *sb = calloc(bound, 4), *cr = calloc(bound, 4);   // sv / sb: last value stored to a pointer, its block
    uint8_t *fl = calloc(bound, 1);   // 1: the 32-bit float type, 2: a shuffle-xor helper
    dn_chain *c = NULL; vec_t o = {0};
    if (!def || !occ || !sv || !sb || !cr || !fl) goto none;
    for (size_t i = 5; i < nw;) { uint32_t len = w[i] >> 16, op = w[i] & 0xffff; if (!len || i + len > nw) goto none;
        if (op == 54) infn = 1;   // ids counted in the functions only: the decorations' literals (Binding 270) are not uses
        for (uint32_t j = 1; infn && j < len; j++) if (w[i + j] < bound) occ[w[i + j]]++;
        if (op == 17 && len == 2 && w[i + 1] == 1 && !cap_sh) cap_sh = i;   // OpCapability Shader
        if (op == 17 && len == 2 && w[i + 1] == 51) has_dc = 1;   // DerivativeControl
        if (op == 15 && len >= 3) { neps++; if (w[i + 1] == 4) ep = w[i + 2]; }   // OpEntryPoint Fragment
        if (op == 71 && len == 4 && w[i + 2] == 11 && w[i + 3] == 41) lanev = w[i + 1];   // BuiltIn SubgroupLocalInvocationId
        if (op == 22 && len == 3 && w[i + 1] < bound && w[i + 2] == 32) fl[w[i + 1]] |= 1;
        if ((op == 43 || op == 44 || op == 54 || op == 55 || op == 57 || op == 59 || op == 61 || op == 77 || op == 124 || op == 129 || op == 133 || (op >= 194 && op <= 199)
             || op == 345) && len >= 3 && w[i + 2] < bound) def[w[i + 2]] = (uint32_t)i;
        if (op == 54 && len == 5) { fid = w[i + 2]; np = nsh = xok = 0; if (fid == ep && !m0) m0 = i; }   // (the entry point is declared before any function)
        if (op == 55 && len == 3) { if (np < 4) par[np] = w[i + 2]; np++; }
        if (op == 345) nsh++;   // OpGroupNonUniformShuffle
        if (op == 198 && len == 5 && np >= 2) for (int a = 3; a <= 4; a++) {   // lane ^ index (loaded, or the parameter itself), or lane ^ (index & 31)
            uint32_t x = w[i + a], m31 = 0; size_t d = dn_def(w, def, bound, x, 199, 5);
            for (int b = 3; d && b <= 4; b++) if (dn_const(w, def, bound, w[d + 7 - b], &m31) && m31 == 31) { x = w[d + b]; break; }
            size_t ld = dn_def(w, def, bound, x, 61, 4);
            if (x == par[1] || (ld && w[ld + 3] == par[1])) xok = 1; }
        if (op == 56) { if (np == 4 && nsh == 1 && xok && fid < bound) fl[fid] |= 2; if (m0 && !m1 && fid == ep) m1 = i; }
        i += len; }
    if (neps != 1 || !ep || !m0 || !m1 || !cap_sh) goto none;
    uint32_t st[64], sp = 0, deep = 0, blk = 1, stop = 0, loops = 0;
    for (size_t i = m0; i < m1; i += w[i] >> 16) { uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 248) { while (sp && st[sp - 1] == w[i + 1]) sp--; blk++; }   // OpLabel
        if (op == 247 || op == 246) { if (sp < 64) st[sp++] = w[i + 1]; else deep = 1; loops += op == 246; }   // OpSelectionMerge / OpLoopMerge
        if (op == 252 || op == 253 || op == 254 || op == 255 || op == 4416 || op == 5380) stop = 1;   // kill, return, unreachable, terminate, demote
        if (op == 62 && len >= 3 && w[i + 1] < bound) { sv[w[i + 1]] = w[i + 2]; sb[w[i + 1]] = blk; }
        if (op == 57 && len == 8 && w[i + 3] < bound && (fl[w[i + 3]] & 2)) {   // a call to the shuffle-xor helper (value, index, mask, out valid)
            uint32_t va = w[i + 4], ka = w[i + 5], ma = w[i + 6], oa = w[i + 7], k = 0, m = 0, res = w[i + 2], ok, ssa = dn_const(w, def, bound, ka, &k);
            if (!ssa && (ka >= bound || sb[ka] != blk || !dn_const(w, def, bound, sv[ka], &k))) continue;
            if (k != 1 && k != 2) continue;
            size_t nx = i + len, vb = 0;
            ok = !sp && !deep && !stop && va < bound && ma < bound && oa < bound && res < bound && occ[res] == 2 && occ[oa] == 2;
            if (ssa) { ok = ok && dn_const(w, def, bound, ma, &m) && !cr[res]; vb = va; }   // (the chain's vb: V itself)
            else ok = ok && sb[va] == blk && sb[ma] == blk && dn_const(w, def, bound, sv[ma], &m) && nx + 3 <= nw && w[nx] == (3u << 16 | 62) && w[nx + 1] < bound && w[nx + 2] == res
                      && !cr[w[nx + 1]] && occ[w[nx + 1]] == 3 && (vb = dn_def(w, def, bound, sv[va], 124, 4)) && w[vb + 1] == w[i + 1];
            for (uint32_t l = 0; ok && l < 32; l++) if ((l ^ k) > ((l & (m >> 8 & 31)) | (m & 31 & ~(m >> 8 & 31)))) ok = 0;   // the helper's clamp lets lane ^ k through
            dn_chain *g = realloc(c, (nc + 1) * sizeof *c); if (!g) goto none; c = g;
            c[nc] = (dn_chain){i, 0, vb, k, ok, loops, 0, ssa};
            if (ok) cr[ssa ? res : w[nx + 1]] = (uint32_t)++nc; else ++nc;
        }
        if (op == 129 && len == 5) {   // OpFAdd (shuffled * TA[i]) (own * TB[i])
            size_t d1 = dn_def(w, def, bound, w[i + 3], 133, 5), d2 = dn_def(w, def, bound, w[i + 4], 133, 5), dob = d1 ? dn_def(w, def, bound, w[d1 + 3], 124, 4) : 0;
            size_t dld = dob ? dn_def(w, def, bound, w[dob + 3], 61, 4) : 0;
            uint32_t ci = dld && w[dld + 3] < bound ? cr[w[dld + 3]] : dob && w[dob + 3] < bound ? cr[w[dob + 3]] : 0;   // the result's variable, or the result itself
            if (!ci || c[ci - 1].ssa != !dld) continue;
            dn_chain *h = &c[ci - 1]; uint32_t ft = w[i + 1], ok = d2 && !h->fadd && ft < bound && (fl[ft] & 1) && w[d1 + 1] == ft && w[d2 + 1] == ft && h->loops == loops;
            h->fadd = i;
            size_t ta = ok ? dn_def(w, def, bound, w[d1 + 4], 77, 5) : 0, tb = ok ? dn_def(w, def, bound, w[d2 + 4], 77, 5) : 0;
            size_t TA = ta ? dn_def(w, def, bound, w[ta + 3], 44, 7) : 0, TB = tb ? dn_def(w, def, bound, w[tb + 3], 44, 7) : 0;
            size_t ix = TA && TB && w[ta + 4] == w[tb + 4] ? dn_def(w, def, bound, w[ta + 4], 199, 5) : 0, sr = ix ? dn_def(w, def, bound, w[ix + 3], 194, 5) : 0;
            size_t sl = sr ? dn_def(w, def, bound, w[sr + 4], 196, 5) : 0, la = sl ? dn_def(w, def, bound, w[sl + 3], 199, 5) : 0, ll = la ? dn_def(w, def, bound, w[la + 3], 61, 4) : 0;
            uint32_t c3 = 0, c3b = 0, c1 = 0, mode = 0;
            ok = ll && w[ll + 3] == lanev && dn_const(w, def, bound, w[ix + 4], &c3) && c3 == 3 && dn_const(w, def, bound, w[la + 4], &c3b) && c3b == 3
                 && dn_const(w, def, bound, w[sl + 4], &c1) && c1 == 1 && dn_const(w, def, bound, w[sr + 3], &mode);
            float A[4], B[4];
            for (int j = 0; ok && j < 4; j++) { uint32_t a, b; size_t da = dn_def(w, def, bound, w[TA + 3 + j], 43, 4), db = dn_def(w, def, bound, w[TB + 3 + j], 43, 4);
                ok = da && db && w[da + 1] == ft && w[db + 1] == ft; if (ok) { a = w[da + 3]; b = w[db + 3]; memcpy(&A[j], &a, 4); memcpy(&B[j], &b, 4); } }
            for (uint32_t l = 0; ok && l < 4; l++) { const double v[4] = {1, 10, 100, 1000}; uint32_t j = mode >> 2 * l & 3;   // FSWZADD against the fine derivative along k
                if ((double)A[j] * v[l ^ h->k] + (double)B[j] * v[l] != v[l | h->k] - v[l & ~h->k]) ok = 0; }
            if (h->ssa) {   // own: the float V was bitcast from, or a bitcast of V
                size_t vf = dn_def(w, def, bound, h->vb, 124, 4), xf = dn_def(w, def, bound, w[d2 + 3], 124, 4);
                h->ok = h->ok && ok && ((vf && w[vf + 3] == w[d2 + 3]) || (xf && w[xf + 3] == h->vb)) && occ[w[dob + 2]] == 2 && occ[w[d1 + 2]] == 2; continue; }
            size_t own = ok ? dn_def(w, def, bound, w[d2 + 3], 61, 4) : 0, vb = own ? h->vb : 0, src = vb ? dn_def(w, def, bound, w[vb + 3], 61, 4) : 0;
            uint32_t X = own ? w[own + 3] : 0;
            ok = src && w[own + 1] == ft && w[src + 1] == ft && w[src + 3] == X && occ[w[dld + 2]] == 2 && occ[w[dob + 2]] == 2 && occ[w[d1 + 2]] == 2;
            for (size_t j = src; ok && j < i; j += w[j] >> 16) if ((w[j] & 0xffff) != 61) for (uint32_t a = 1; a < (w[j] >> 16); a++) if (w[j + a] == X) ok = 0;   // only loaded
            h->ok = h->ok && ok;
        }
    }
    for (size_t j = 0; j < nc; j++) if (c[j].ok && c[j].fadd) ++*done; else ++*left;
    if (!*done) goto none;
    if (!put_n(&o, w, 5)) goto none;
    size_t ci = 0;
    for (size_t i = 5; i < nw;) { uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        while (ci < nc && c[ci].call < i) ci++;
        if (!put_n(&o, w + i, len)) goto none;   // (replaced below where it is a chain's call or FAdd)
        if (i == cap_sh && !has_dc && (!put(&o, 2u << 16 | 17) || !put(&o, 51))) goto none;
        if (ci < nc && c[ci].call == i && c[ci].ok && c[ci].fadd && c[ci].ssa) {   // V copied; t = bitcast(V) as the float; its derivative
            uint32_t ft = w[c[ci].fadd + 1], t = nb++; c[ci].q = nb++;
            uint32_t x[12] = {4u << 16 | 83, w[i + 1], w[i + 2], (uint32_t)c[ci].vb, 4u << 16 | 124, ft, t, (uint32_t)c[ci].vb, 4u << 16 | (c[ci].k == 1 ? 210 : 211), ft, c[ci].q, t};
            o.n -= len; if (!put_n(&o, x, 12)) goto none;
        } else if (ci < nc && c[ci].call == i && c[ci].ok && c[ci].fadd) {
            size_t vb = c[ci].vb, at = o.n - len; c[ci].q = nb++;
            uint32_t x[8] = {4u << 16 | 83, w[i + 1], w[i + 2], w[vb + 2], 4u << 16 | (c[ci].k == 1 ? 210 : 211), w[c[ci].fadd + 1], c[ci].q, w[vb + 3]};
            o.n = at; if (!put_n(&o, x, 8)) goto none;
        }
        if (op == 129) for (size_t j = 0; j < nc; j++) if (c[j].fadd == i && c[j].ok) { o.w[o.n - 5] = 4u << 16 | 83; o.w[o.n - 2] = c[j].q; o.n--; break; }
        i += len; }
    o.w[3] = nb; *out_nw = o.n;
    free(def); free(occ); free(sv); free(sb); free(cr); free(fl); free(c); return o.w;
none:
    free(def); free(occ); free(sv); free(sb); free(cr); free(fl); free(c); free(o.w); return NULL;
}

int vka_spv_only_shuffles(const uint32_t *w, size_t nw) {
    if (nw < 5 || w[0] != 0x07230203 || vka_spv_subgroup_rows(w, nw)) return 0;
    int n = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) return 0;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] != BISubgroupLocalInvocationId && bi_kind(w[i + 3])) return 0;
        if (op == OpGNUShuffle) n++;
        else if (op >= OpGNUElect && op <= 366) return 0;   // (366: OpGroupNonUniformQuadSwap, the last of them)
        i += len;
    }
    return n > 0;
}
// vka_spv_quad_shuffle: a pixel shader's subgroup shuffles within its own quad, read through quad operations. Maxwell takes a pixel shader's derivatives by exchanging values
// within the 2x2 quad (SHFL.BFLY by 1 and 2), which the translator emits as OpGroupNonUniformShuffle at index lane ^ 1 / lane ^ 2. Vulkan has helper invocations (the
// quad's pixels outside the primitive) take part in quad operations, not in the other subgroup operations: Turnip leaves them out of a shuffle, so a pixel whose partner is
// a helper read an undefined value, one pixel in each quad along every triangle edge (Orbitals: white dots on its pipes' base colour, "the polygons showing"). Each scalar
// shuffle whose index lies in the reader's quad ((index ^ lane) < 4) takes the value of OpGroupNonUniformQuadBroadcast at quad index index & 3 (a quad's index is its
// lane & 3: Vulkan's quad layout); any other index keeps the shuffle. Needs the module's SubgroupLocalInvocationId input (the translator's shuffle helper loads it); without
// it, or without a scalar 32-bit shuffle, NULL with *changed 0 and err empty
enum { QS_Capability = 17, QS_BitwiseXor = 198, QS_BitwiseAnd = 199, QS_QuadBroadcast = 365, QS_CapQuad = 68 };
uint32_t *vka_spv_quad_shuffle(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint8_t *scalar = NULL; vec_t o = {0}; *changed = 0; err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3], nb = bound;
    if (!(scalar = calloc(bound, 1))) { snprintf(err, errn, "out of memory"); return NULL; }
    uint32_t lane_bi = 0, lane_var = 0, lane_ptr = 0, lane_t = 0, t_u32 = 0, t_bool = 0; size_t first_fn = nw, after_caps = 5; int quad_cap = 0, any = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == QS_Capability) { after_caps = i + len; quad_cap |= len >= 2 && w[i + 1] == QS_CapQuad; }
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BISubgroupLocalInvocationId) lane_bi = w[i + 1];
        else if ((op == OpTypeInt || op == OpTypeFloat) && len >= 3 && w[i + 1] < bound && w[i + 2] == 32) { scalar[w[i + 1]] = 1; if (op == OpTypeInt && len >= 4 && !w[i + 3]) t_u32 = w[i + 1]; }
        else if (op == OpTypeBool && len >= 2) t_bool = w[i + 1];
        else if (op == OpVariable && len >= 4 && lane_bi && w[i + 2] == lane_bi) { lane_var = w[i + 2]; lane_ptr = w[i + 1]; }
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        else if (op == OpGNUShuffle && len >= 6 && w[i + 1] < bound && scalar[w[i + 1]]) any = 1;
        i += len;
    }
    for (size_t i = 5; i < first_fn && lane_ptr; i += w[i] >> 16) if ((w[i] & 0xffff) == OpTypePointer && (w[i] >> 16) >= 4 && w[i + 1] == lane_ptr) lane_t = w[i + 3];
    if (!any || !lane_var || !lane_t || lane_t >= bound || !scalar[lane_t]) { free(scalar); return NULL; }   // nothing to do
    uint32_t mk_bool = t_bool ? 0 : nb++, mk_u32 = t_u32 ? 0 : nb++; if (!t_bool) t_bool = mk_bool; if (!t_u32) t_u32 = mk_u32;
    uint32_t c[4] = {nb, nb + 1, nb + 2, nb + 3}, cmask = nb + 4; nb += 5;   // uint 0..3, ~3
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (i == after_caps && !quad_cap) { uint32_t x[2] = {2u << 16 | QS_Capability, QS_CapQuad}; if (!put_n(&o, x, 2)) FAIL("out of memory"); }
        if (i == first_fn) {
            if (mk_bool) { uint32_t x[2] = {2u << 16 | OpTypeBool, mk_bool}; if (!put_n(&o, x, 2)) FAIL("out of memory"); }
            if (mk_u32) { uint32_t x[4] = {4u << 16 | OpTypeInt, mk_u32, 32, 0}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            for (int k = 0; k < 4; k++) { uint32_t x[4] = {4u << 16 | OpConstant, t_u32, c[k], (uint32_t)k}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            uint32_t x[4] = {4u << 16 | OpConstant, t_u32, cmask, ~3u}; if (!put_n(&o, x, 4)) FAIL("out of memory");
        }
        if (i > first_fn && op == OpGNUShuffle && len >= 6 && w[i + 1] < bound && scalar[w[i + 1]]) {
            uint32_t rt = w[i + 1], r = w[i + 2], sc = w[i + 3], v = w[i + 4], ix = w[i + 5];
            uint32_t l = nb++, x = nb++, hi = nb++, inq = nb++, q = nb++, b[4], e[4], s[4], sh = nb++;
            for (int k = 0; k < 4; k++) { b[k] = nb++; e[k] = nb++; s[k] = nb++; }
            uint32_t a[] = {4u << 16 | OpLoad, lane_t, l, lane_var, 5u << 16 | QS_BitwiseXor, t_u32, x, ix, l, 5u << 16 | QS_BitwiseAnd, t_u32, hi, x, cmask,
                            5u << 16 | OpIEqual, t_bool, inq, hi, c[0], 5u << 16 | QS_BitwiseAnd, t_u32, q, ix, c[3]};
            if (!put_n(&o, a, sizeof a / 4)) FAIL("out of memory");
            for (int k = 0; k < 4; k++) { uint32_t y[6] = {6u << 16 | QS_QuadBroadcast, rt, b[k], sc, v, c[k]}; if (!put_n(&o, y, 6)) FAIL("out of memory"); }
            s[0] = b[0];
            for (int k = 1; k < 4; k++) { uint32_t y[11] = {5u << 16 | OpIEqual, t_bool, e[k], q, c[k], 6u << 16 | OpSelect, rt, s[k], e[k], b[k], s[k - 1]}; if (!put_n(&o, y, 11)) FAIL("out of memory"); }
            uint32_t z[12] = {6u << 16 | OpGNUShuffle, rt, sh, sc, v, ix, 6u << 16 | OpSelect, rt, r, inq, s[3], sh};
            if (!put_n(&o, z, 12)) FAIL("out of memory");
            i += len; *changed = 1; continue;
        }
        if (!put_n(&o, w + i, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(scalar);
    *out_nw = o.n; return o.w;
fail:
    free(scalar); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_kill_demote: a pixel shader's early discard ahead of implicit derivatives, made a demotion to a helper invocation. The translator emits an early discard
// (`@P0 KILL`, `@P0 BRA` to one) as a selection whose kill block ends in OpKill and whose other branch is the rest of the shader: the discarded lanes skip the body, so
// implicit derivatives in B run while the quad's lanes are on different branches (undefined in SPIR-V). Both Turnip and Qualcomm's driver read stale or wrong values from the
// discarded lane: mips 5-11 on alpha-tested material permutations (foliage among them) in Elden Ring, their BC1 alpha cut-outs lost, and on Turnip a different picture from
// run to run. Demoting to a helper invocation and continuing through the body keeps the discarded lane in its quad so the survivors' implicit LOD is right (as Metal 2.3's
// discard_fragment does). Taken: a header H (OpSelectionMerge M, OpBranchConditional) to two blocks K and B, K reached only from H and holding nothing but stores to Function
// variables and OpKill (or OpTerminateInvocation), B reached only from H with no OpPhi, M being K or B, neither the merge or continue target of another header (B of none
// when M is K), and some implicit-derivative instruction reachable from B while no block reachable from B has a group or subgroup operation (quad operations included), a
// writing atomic, an invocation interlock or a function call (a helper's part in those is not a live lane's; a callee is not followed), in a fragment entry point's own
// function (not one that is called: its caller would run on). K's OpKill becomes OpDemoteToHelperInvocation and OpBranch B, so the demoted lane runs the body as a helper
// (its stores to memory and its outputs have no effect; its Function variables still update); when M is K, H's merge moves to B; and whenever K appears after B in the
// function, K is moved to just before B (its only dominator is H). The module gets the DemoteToHelperInvocation capability, and below SPIR-V 1.6 the
// SPV_EXT_demote_to_helper_invocation extension. Left alone: a module with a non-fragment entry point, OpIsHelperInvocationEXT or the HelperInvocation built-in (each would
// see the demotion).
enum { KD_Extension = 10, KD_Capability = 17, KD_CapDemote = 5379, KD_Demote = 5380, KD_IsHelper = 5381, KD_ModelFragment = 4, KD_SCFunction = 7, KD_DecBuiltIn = 11,
       KD_BIHelper = 23 };
static int kd_deriv(uint32_t op) {   // takes implicit derivatives across the quad: OpImageSample*ImplicitLod, OpImageQueryLod, OpDPdx … OpFwidthCoarse, the sparse samples
    return op == 87 || op == 89 || op == 91 || op == 93 || op == 105 || (op >= 207 && op <= 215) || op == 305 || op == 307 || op == 309 || op == 311;
}
static int kd_unsafe(uint32_t op) {   // group and subgroup operations, atomics that write, fragment invocation interlocks
    return (op >= 259 && op <= 271) || (op >= 333 && op <= 366) || op == 4421 || op == 4422 || (op >= 4428 && op <= 4432) || (op >= 5000 && op <= 5007) || op == 5110 || op == 5111
        || op == 5296 || op == 5364 || op == 5365 || (op >= 6401 && op <= 6408) || (op >= 228 && op <= 242) || op == 318 || op == 319 || op == 5614 || op == 5615 || op == 6035;
}
// A block: its words [start, end), its terminator's and OpSelectionMerge / OpLoopMerge's words (0: none), its function's id, how many times it is a merge or continue
// target (tgt_hdr: the header, when once), an OpSwitch case literal's words; kill: only stores to Function variables, then OpKill; entry: in an entry point's function
// that is not called
typedef struct {
    uint32_t start, end, term, merge, label, fn, npred, ntgt, tgt_hdr, lit;
    uint8_t deriv, unsafe, phi, kill, entry;
} kd_blk;
static int kd_succ(const uint32_t *w, const kd_blk *b, uint32_t k, uint32_t *out) {   // 1 with b's successor k (its label) in *out, 0 past the last
    uint32_t t = b->term, op = w[t] & 0xffff, len = w[t] >> 16;
    if (op == OpBranch) { if (k || len < 2) return 0; *out = w[t + 1]; return 1; }
    if (op == OpBranchConditional) { if (k >= 2 || len < 4) return 0; *out = w[t + 2 + k]; return 1; }
    if (op != OpSwitch || len < 3) return 0;
    if (!k) { *out = w[t + 2]; return 1; }
    size_t at = 3 + (size_t)(k - 1) * (b->lit + 1) + b->lit;
    if (at >= len) return 0;
    *out = w[t + at]; return 1;
}
uint32_t *vka_spv_kill_demote(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    static const char ext_name[36] = "SPV_EXT_demote_to_helper_invocation";
    uint8_t *idf = NULL; uint32_t *vt = NULL, *iw = NULL, *bof = NULL, *seen = NULL, *stack = NULL, *role = NULL, *before = NULL, *hmerge = NULL; kd_blk *b = NULL; vec_t o = {0};
    size_t nb = 0, cap = 0; int sites = 0; uint32_t stamp = 0;
    *changed = 0; *out_nw = 0; if (errn) err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) FAIL("not SPIR-V");
    if (nw > UINT32_MAX) FAIL("module too large");
    uint32_t bound = w[3];
    if (!bound || bound > 0x400000) FAIL("invalid ID bound %u", bound);
    if (!(idf = calloc(bound, 1)) || !(vt = calloc(bound, 4)) || !(iw = calloc(bound, 4)) || !(bof = calloc(bound, 4))) FAIL("out of memory");
    // Pass 1: the module's facts, and its blocks (idf per id: 1 a Function variable, 2 an entry point, 4 a function called)
    size_t after_caps = 0, after_exts = 0; int frag = 0, other = 0, has_cap = 0, has_ext = 0, refuse = 0, in_fn = 0; uint32_t fn = 0, cur = UINT32_MAX, tail = UINT32_MAX;
    for (size_t i = 5; i < nw;) {
        uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        if (!len || len > nw - i) FAIL("bad instruction at word %zu", i);
        if (op == KD_Capability && len >= 2) { after_caps = i + len; has_cap |= w[i + 1] == KD_CapDemote; }
        else if (op == KD_Extension) { after_exts = i + len; has_ext |= len == 10 && !memcmp(w + i + 1, ext_name, sizeof ext_name); }
        else if (op == OpEntryPoint && len >= 3) { if (w[i + 1] == KD_ModelFragment) frag = 1; else other = 1; if (w[i + 2] < bound) idf[w[i + 2]] |= 2; }
        else if (op == OpDecorate && len >= 4 && w[i + 2] == KD_DecBuiltIn && w[i + 3] == KD_BIHelper) refuse = 1;
        else if (op == KD_IsHelper) refuse = 1;
        else if (op == OpFunctionCall && len >= 4 && w[i + 3] < bound) idf[w[i + 3]] |= 4;
        else if (op == OpTypeInt && len >= 3 && w[i + 1] < bound) iw[w[i + 1]] = w[i + 2];
        else if (op == OpVariable && len >= 4 && w[i + 2] < bound && w[i + 3] == KD_SCFunction) idf[w[i + 2]] |= 1;
        if ((op == OpUndef || (op >= OpConstantTrue && op <= OpSpecConstantOp) || (in_fn && !no_result(op))) && len >= 3 && w[i + 2] < bound) vt[w[i + 2]] = w[i + 1];
        if (op == OpFunction) { if (in_fn || len < 3 || !w[i + 2] || w[i + 2] >= bound) FAIL("bad OpFunction at word %zu", i); in_fn = 1; fn = w[i + 2]; }
        else if (op == OpLabel) {
            if (!in_fn || len < 2 || !w[i + 1] || w[i + 1] >= bound || bof[w[i + 1]]) FAIL("bad OpLabel at word %zu", i);
            if (cur != UINT32_MAX) FAIL("block %u without a terminator", b[cur].label);
            if (tail != UINT32_MAX) b[tail].end = (uint32_t)i;
            if (nb == cap) { size_t c = cap ? 2 * cap : 256; kd_blk *p = realloc(b, c * sizeof *b); if (!p) FAIL("out of memory"); b = p; cap = c; }
            memset(&b[nb], 0, sizeof *b);
            b[nb].start = (uint32_t)i; b[nb].label = w[i + 1]; b[nb].fn = fn; b[nb].kill = 1; b[nb].lit = 1;
            bof[w[i + 1]] = (uint32_t)nb + 1; cur = tail = (uint32_t)nb++;
        } else if (op == OpFunctionEnd) {
            if (!in_fn || cur != UINT32_MAX) FAIL("bad OpFunctionEnd at word %zu", i);
            if (tail != UINT32_MAX) b[tail].end = (uint32_t)i;
            in_fn = 0; tail = UINT32_MAX;
        } else if (cur != UINT32_MAX) {   // inside a block, before its terminator
            kd_blk *k = &b[cur];
            k->phi |= op == OpPhi; k->deriv |= kd_deriv(op); k->unsafe |= kd_unsafe(op) || op == OpFunctionCall;
            if (op == OpSelectionMerge || op == OpLoopMerge) k->merge = (uint32_t)i;
            if (!(op == OpStore && len >= 3 && w[i + 1] < bound && (idf[w[i + 1]] & 1)) && !((op == OpKill || op == OpTerminateInvocation) && len == 1)) k->kill = 0;
            if (is_term(op)) {
                if ((op == OpBranch && len < 2) || (op == OpBranchConditional && len < 4) || (op == OpSwitch && len < 3)) FAIL("bad terminator at word %zu", i);
                k->term = (uint32_t)i; cur = UINT32_MAX;
                if (op == OpSwitch && len >= 3) {   // a case's literal: one word for a selector of up to 32 bits, two for 64
                    uint32_t t = w[i + 1] < bound ? vt[w[i + 1]] : 0, bits = t < bound ? iw[t] : 0;
                    if (!bits || bits > 64) FAIL("OpSwitch at word %zu: selector of unknown width", i);
                    k->lit = bits > 32 ? 2 : 1;
                    if ((len - 3) % (k->lit + 1)) FAIL("bad OpSwitch at word %zu", i);
                }
            }
        }
        i += len;
    }
    if (in_fn) FAIL("function without OpFunctionEnd");
    for (uint32_t j = 0; j < nb; j++) b[j].entry = (idf[b[j].fn] & 6) == 2;
    if (!frag || other || refuse || !nb) goto none;
    if (!after_caps) FAIL("no OpCapability");
    // Pass 2: predecessors, and the merge and continue targets
    for (uint32_t j = 0; j < nb; j++) {
        uint32_t s;
        for (uint32_t k = 0; kd_succ(w, &b[j], k, &s); k++) {
            if (!s || s >= bound || !bof[s] || b[bof[s] - 1].fn != b[j].fn) FAIL("block %u branches to %u, not a block of its function", b[j].label, s);
            b[bof[s] - 1].npred++;
        }
        if (!b[j].merge) continue;
        uint32_t m = b[j].merge, n = (w[m] & 0xffff) == OpLoopMerge ? 2 : 1;
        for (uint32_t x = 0; x < n; x++) {
            uint32_t t = (w[m] >> 16) > 1 + x ? w[m + 1 + x] : 0;
            if (!t || t >= bound || !bof[t] || b[bof[t] - 1].fn != b[j].fn) FAIL("block %u merges to %u, not a block of its function", b[j].label, t);
            kd_blk *k = &b[bof[t] - 1]; k->ntgt++; k->tgt_hdr = j;
        }
    }
    // Pass 3: the sites (role[K] = B's index + 1; role[H] = the merge's new label when it moves; before[B] = K's index + 1 when K moves before B)
    if (!(seen = calloc(nb, 4)) || !(stack = malloc(nb * 4)) || !(role = calloc(nb, 4)) || !(before = calloc(nb, 4)) || !(hmerge = calloc(nb, 4))) FAIL("out of memory");
    for (uint32_t h = 0; h < nb; h++) {
        uint32_t t = b[h].term, m = b[h].merge;
        if (!b[h].entry || (w[t] & 0xffff) != OpBranchConditional || (w[t] >> 16) < 4 || !m || (w[m] & 0xffff) != OpSelectionMerge || (w[m] >> 16) < 3 || m + (w[m] >> 16) != t) continue;
        uint32_t M = w[m + 1];
        for (int side = 0; side < 2; side++) {
            uint32_t kl = w[t + 2 + side], bl = w[t + 3 - side], ki = bof[kl] - 1, bi = bof[bl] - 1;
            if (kl == bl || ki == h || bi == h || (M != kl && M != bl)) continue;
            const kd_blk *K = &b[ki], *B = &b[bi];
            if (!K->kill || K->npred != 1 || (K->ntgt && !(M == kl && K->ntgt == 1 && K->tgt_hdr == h))) continue;
            if (B->npred != 1 || B->phi || (M == bl ? !(B->ntgt == 1 && B->tgt_hdr == h) : B->ntgt != 0)) continue;
            int deriv = 0, unsafe = 0; size_t sp = 0;   // everything the demoted lane runs from B on
            stack[sp++] = bi; seen[bi] = ++stamp;
            while (sp && !unsafe) {
                const kd_blk *x = &b[stack[--sp]]; uint32_t s;
                deriv |= x->deriv; unsafe |= x->unsafe;
                for (uint32_t k = 0; kd_succ(w, x, k, &s); k++) if (seen[bof[s] - 1] != stamp) { seen[bof[s] - 1] = stamp; stack[sp++] = bof[s] - 1; }
            }
            if (!deriv || unsafe) continue;
            role[ki] = bi + 1;
            if (M == kl) hmerge[h] = bl;
            if (K->start > B->start) before[bi] = ki + 1;
            sites++;
            break;
        }
    }
    if (!sites) goto none;
    // Pass 4: the module with each site rewritten, and the capability (and extension) declared
    int need_ext = w[1] < 0x00010600u && !has_ext;
    uint32_t xcap[2] = {2u << 16 | KD_Capability, KD_CapDemote}, xext[10] = {10u << 16 | KD_Extension};
    memcpy(xext + 1, ext_name, sizeof ext_name);
    int ok = put_n(&o, w, 5);
    for (size_t i = 5, j = 0; ok && i < nw;) {
        if (i == after_caps) {
            if (!has_cap) ok = put_n(&o, xcap, 2);
            if (ok && need_ext && !after_exts) ok = put_n(&o, xext, 10);
        }
        if (ok && i == after_exts && need_ext) ok = put_n(&o, xext, 10);
        if (j < nb && i == b[j].start) {
            for (int pass = 0; pass < 2 && ok; pass++) {   // a moved K before its B, then the block itself (unless it is a moved K)
                uint32_t x = pass ? (uint32_t)j : before[j] ? before[j] - 1 : UINT32_MAX;
                if (x == UINT32_MAX || (pass && role[x] && before[role[x] - 1] == x + 1)) continue;
                const kd_blk *k = &b[x]; size_t at = o.n;
                if (role[x]) {
                    uint32_t y[3] = {1u << 16 | KD_Demote, 2u << 16 | OpBranch, b[role[x] - 1].label};
                    ok = put_n(&o, w + k->start, k->term - k->start) && put_n(&o, y, 3) && put_n(&o, w + k->term + 1, k->end - k->term - 1);
                } else {
                    ok = put_n(&o, w + k->start, k->end - k->start);
                    if (ok && hmerge[x]) o.w[at + (k->merge - k->start) + 1] = hmerge[x];
                }
            }
            i = b[j].end; j++; continue;
        }
        uint32_t len = w[i] >> 16;
        ok = ok && put_n(&o, w + i, len); i += len;
    }
    if (!ok) FAIL("out of memory");
    free(idf); free(vt); free(iw); free(bof); free(seen); free(stack); free(role); free(before); free(hmerge); free(b);
    *changed = sites; *out_nw = o.n; return o.w;
none:
    free(idf); free(vt); free(iw); free(bof); free(seen); free(stack); free(role); free(before); free(hmerge); free(b);
    return NULL;
fail:
    free(idf); free(vt); free(iw); free(bof); free(seen); free(stack); free(role); free(before); free(hmerge); free(b); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_half_bcast: a shuffle that reads lane k of the reader's own 32-lane half, index (SubgroupLocalInvocationId & ~31) | k with a constant k < 32 (the translator's
// form of a Maxwell warp shuffle of a constant lane, in a subgroup of 64 or 128), becomes OpGroupNonUniformBroadcast of the constant lanes k and 32 + k (and 64 + k,
// 96 + k at 128) and an OpSelect on the reader's half. Turnip (ir3) has no shuffle instruction with a per-lane index: each such shuffle is a loop of rotates (Ocarina
// of Time's foliage task and mesh forms have 32 each; ~1.86 ms a task dispatch), while a broadcast of a constant lane needs none. Same value for every active reader:
// the broadcasts are not in a branch, and an inactive source lane is undefined in both forms. Only scalar results (int, float, bool) at exactly that index change, and
// only when the module's SubgroupLocalInvocationId is one variable, a uint, and the index reads that variable (the selects load it again); every other shuffle is left
// as it is, and a module with more than one such variable is left whole. sg_size must be the subgroup size the module runs at (vka_half_bcast_size): run at a larger one,
// a reader in a slice past the ones the selects cover takes a lower slice's lane
static uint32_t hb_unwrap_bitcast(const uint32_t *w, const uint32_t *def_off, uint32_t bound, uint32_t id) {
    for (int d = 0; d < 8 && id < bound && def_off[id]; d++) {
        size_t off = def_off[id];
        if ((w[off] & 0xffff) != OpBitcast || (w[off] >> 16) < 4) break;
        id = w[off + 3];
    }
    return id;
}

static int hb_const_u32(const uint32_t *w, const uint32_t *def_off, uint32_t bound, const uint8_t *is_i32, uint32_t id, uint32_t *val) {
    if (id >= bound || !def_off[id]) return 0;
    size_t off = def_off[id];
    if ((w[off] & 0xffff) != OpConstant || (w[off] >> 16) < 4) return 0;
    uint32_t ty = w[off + 1];
    if (ty >= bound || !is_i32[ty]) return 0;
    *val = w[off + 3];
    return 1;
}

static int hb_match_idx(const uint32_t *w, const uint32_t *def_off, uint32_t bound, const uint8_t *is_i32, uint32_t sgl_var, uint32_t idx_id, uint32_t *k_out) {
    enum { OpBitwiseOr = 197, OpBitwiseAnd = 199 };
    uint32_t id = hb_unwrap_bitcast(w, def_off, bound, idx_id);
    if (id >= bound || !def_off[id]) return 0;
    size_t off = def_off[id];
    uint32_t op = w[off] & 0xffff, len = w[off] >> 16;
    uint32_t k = 0;
    if (op == OpBitwiseOr && len >= 5) {
        uint32_t a = w[off + 3], b = w[off + 4], kv = 0, next = 0;
        if (hb_const_u32(w, def_off, bound, is_i32, a, &kv) && kv < 32) { k = kv; next = b; }
        else if (hb_const_u32(w, def_off, bound, is_i32, b, &kv) && kv < 32) { k = kv; next = a; }
        else return 0;
        id = hb_unwrap_bitcast(w, def_off, bound, next);
        if (id >= bound || !def_off[id]) return 0;
        off = def_off[id]; op = w[off] & 0xffff; len = w[off] >> 16;
    }
    if (op != OpBitwiseAnd || len < 5) return 0;
    uint32_t a = w[off + 3], b = w[off + 4], mask = 0, lane_id = 0;
    if (hb_const_u32(w, def_off, bound, is_i32, a, &mask) && mask == 0xffffffe0u) lane_id = b;
    else if (hb_const_u32(w, def_off, bound, is_i32, b, &mask) && mask == 0xffffffe0u) lane_id = a;
    else return 0;
    lane_id = hb_unwrap_bitcast(w, def_off, bound, lane_id);
    if (lane_id >= bound || !def_off[lane_id]) return 0;
    size_t loff = def_off[lane_id];
    if ((w[loff] & 0xffff) != OpLoad || (w[loff] >> 16) < 4) return 0;
    if (w[loff + 3] != sgl_var) return 0;   // the variable the selects load again (vka_spv_half_bcast checked it is the only one, and a uint)
    *k_out = k;
    return 1;
}

uint32_t *vka_spv_half_bcast(const uint32_t *w, size_t nw, uint32_t sg_size, size_t *out_nw, int *rewritten, char *err, size_t errn) {
#define FAIL(...) do { if (err && errn) snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    enum { OpCapability = 17, CapGNUBallot = 64, OpULessThan = 176, OpShiftRightLogical = 194, OpBitwiseAnd = 199, ScopeSubgroup = 3 };
    if (rewritten) *rewritten = 0;
    if (err && errn) err[0] = 0;
    if (sg_size != 32 && sg_size != 64 && sg_size != 128) return NULL;
    uint32_t *def_off = NULL; uint8_t *is_i32 = NULL, *bi_sgl = NULL; vec_t o = {0};
    if (nw < 5 || w[0] != 0x07230203) FAIL("not SPIR-V");
    uint32_t bound = w[3], nb = bound;
    def_off = calloc(bound, sizeof(uint32_t));
    is_i32 = calloc(bound, 1); bi_sgl = calloc(bound, 1);
    if (!def_off || !is_i32 || !bi_sgl) FAIL("out of memory");

    uint32_t t_u32 = 0, t_bool = 0, sgl_var = 0, sgl_ptr = 0, u32_c[128] = {0};
    int has_ballot_cap = 0, n_sgl = 0;
    size_t last_cap = 0, first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpCapability && len >= 2) {
            last_cap = i + len;
            if (w[i + 1] == CapGNUBallot) has_ballot_cap = 1;
        } else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BISubgroupLocalInvocationId && w[i + 1] < bound) {
            bi_sgl[w[i + 1]] = 1;
        } else if (op == OpTypeBool && len >= 2) {
            t_bool = w[i + 1];
        } else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32 && w[i + 1] < bound) {
            is_i32[w[i + 1]] = 1;
            if (w[i + 3] == 0) t_u32 = w[i + 1];
        } else if (op == OpFunction && first_fn == nw) {
            first_fn = i;
        }
        // Record result-defining instructions for index/type/constant matching
        if (op == OpTypeInt || op == OpTypeFloat || op == OpTypeBool || op == 32 /*OpTypePointer*/) {
            if (len >= 2 && w[i + 1] < bound) def_off[w[i + 1]] = (uint32_t)i;
        } else if (op == OpConstant || op == OpVariable || op == OpLoad || op == OpBitcast || op == 197 /*OpBitwiseOr*/ || op == OpBitwiseAnd) {
            if (len >= 3 && w[i + 2] < bound) def_off[w[i + 2]] = (uint32_t)i;
            if (op == OpVariable && len >= 4 && w[i + 2] < bound && bi_sgl[w[i + 2]]) { sgl_var = w[i + 2]; sgl_ptr = w[i + 1]; n_sgl++; }
            if (op == OpConstant && len >= 4 && t_u32 && w[i + 1] == t_u32 && w[i + 3] < 128) u32_c[w[i + 3]] = w[i + 2];
        }
        i += len;
    }

    // More than one SubgroupLocalInvocationId variable (Vulkan allows one per entry point; a module of several is not the converter's): left whole (review 2026-12-05)
    if (n_sgl != 1) sgl_var = 0;
    // The new loads read the variable as uint: a module that declares SubgroupLocalInvocationId with another type (int) is left as it is (review 2026-12-05)
    if (sgl_var && (sgl_ptr >= bound || !def_off[sgl_ptr] || (w[def_off[sgl_ptr]] & 0xffff) != 32 || w[def_off[sgl_ptr] + 3] != t_u32)) sgl_var = 0;
    if (!sgl_var || !t_u32) { free(def_off); free(is_i32); free(bi_sgl); return NULL; }

    int matches = 0;
    uint8_t need_c[128] = {0};
    for (size_t i = first_fn; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpGNUShuffle && len >= 6) {
            uint32_t rt = w[i + 1], scope = w[i + 3], idx = w[i + 5], sv = 0, k = 0;
            uint32_t rtop = (rt < bound && def_off[rt]) ? (w[def_off[rt]] & 0xffff) : 0;
            if ((rtop == OpTypeInt || rtop == OpTypeFloat || rtop == OpTypeBool)
                && hb_const_u32(w, def_off, bound, is_i32, scope, &sv) && sv == ScopeSubgroup
                && hb_match_idx(w, def_off, bound, is_i32, sgl_var, idx, &k)) {
                matches++;
                need_c[k] = 1;
                if (sg_size >= 64) { need_c[32 + k] = 1; need_c[32] = 1; }
                if (sg_size == 128) { need_c[64 + k] = 1; need_c[96 + k] = 1; need_c[0] = 1; need_c[1] = 1; need_c[2] = 1; need_c[5] = 1; }
            }
        }
        i += len;
    }
    if (!matches) { free(def_off); free(is_i32); free(bi_sgl); return NULL; }

    uint32_t mk_bool = (sg_size > 32 && !t_bool) ? nb++ : 0;
    if (mk_bool) t_bool = mk_bool;
    uint32_t mk_c[128] = {0};
    for (int c = 0; c < 128; c++) if (need_c[c] && !u32_c[c]) u32_c[c] = mk_c[c] = nb++;

    if (!put_n(&o, w, 5)) FAIL("out of memory");
    int nrw = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!has_ballot_cap && i == last_cap && last_cap >= 5) {
            uint32_t cap[2] = {2u << 16 | OpCapability, CapGNUBallot};
            if (!put_n(&o, cap, 2)) FAIL("out of memory");
            has_ballot_cap = 1;
        }
        if (i == first_fn) {
            if (mk_bool) { uint32_t x[2] = {2u << 16 | OpTypeBool, mk_bool}; if (!put_n(&o, x, 2)) FAIL("out of memory"); }
            for (int c = 0; c < 128; c++) if (mk_c[c]) {
                uint32_t x[4] = {4u << 16 | OpConstant, t_u32, mk_c[c], (uint32_t)c};
                if (!put_n(&o, x, 4)) FAIL("out of memory");
            }
        }
        if (i >= first_fn && op == OpGNUShuffle && len >= 6) {
            uint32_t rt = w[i + 1], r = w[i + 2], scope = w[i + 3], val = w[i + 4], idx = w[i + 5], sv = 0, k = 0;
            uint32_t rtop = (rt < bound && def_off[rt]) ? (w[def_off[rt]] & 0xffff) : 0;
            if ((rtop == OpTypeInt || rtop == OpTypeFloat || rtop == OpTypeBool)
                && hb_const_u32(w, def_off, bound, is_i32, scope, &sv) && sv == ScopeSubgroup
                && hb_match_idx(w, def_off, bound, is_i32, sgl_var, idx, &k)) {
                if (sg_size == 32) {
                    uint32_t x[6] = {6u << 16 | OpGNUBroadcast, rt, r, scope, val, u32_c[k]};
                    if (!put_n(&o, x, 6)) FAIL("out of memory");
                } else if (sg_size == 64) {
                    uint32_t b0 = nb++, b1 = nb++, lane = nb++, cond = nb++;
                    uint32_t x[] = {
                        6u << 16 | OpGNUBroadcast, rt, b0, scope, val, u32_c[k],
                        6u << 16 | OpGNUBroadcast, rt, b1, scope, val, u32_c[32 + k],
                        4u << 16 | OpLoad, t_u32, lane, sgl_var,
                        5u << 16 | OpULessThan, t_bool, cond, lane, u32_c[32],
                        6u << 16 | OpSelect, rt, r, cond, b0, b1
                    };
                    if (!put_n(&o, x, sizeof x / 4)) FAIL("out of memory");
                } else {
                    uint32_t b0 = nb++, b1 = nb++, b2 = nb++, b3 = nb++;
                    uint32_t lane = nb++, half = nb++, bit0 = nb++, is_even = nb++, lo = nb++, hi = nb++, is_first2 = nb++;
                    uint32_t x[] = {
                        6u << 16 | OpGNUBroadcast, rt, b0, scope, val, u32_c[k],
                        6u << 16 | OpGNUBroadcast, rt, b1, scope, val, u32_c[32 + k],
                        6u << 16 | OpGNUBroadcast, rt, b2, scope, val, u32_c[64 + k],
                        6u << 16 | OpGNUBroadcast, rt, b3, scope, val, u32_c[96 + k],
                        4u << 16 | OpLoad, t_u32, lane, sgl_var,
                        5u << 16 | OpShiftRightLogical, t_u32, half, lane, u32_c[5],
                        5u << 16 | OpBitwiseAnd, t_u32, bit0, half, u32_c[1],
                        5u << 16 | OpIEqual, t_bool, is_even, bit0, u32_c[0],
                        6u << 16 | OpSelect, rt, lo, is_even, b0, b1,
                        6u << 16 | OpSelect, rt, hi, is_even, b2, b3,
                        5u << 16 | OpULessThan, t_bool, is_first2, half, u32_c[2],
                        6u << 16 | OpSelect, rt, r, is_first2, lo, hi
                    };
                    if (!put_n(&o, x, sizeof x / 4)) FAIL("out of memory");
                }
                nrw++;
                i += len; continue;
            }
        }
        if (!put_n(&o, w + i, len)) FAIL("out of memory");
        i += len;
    }
    if (!has_ballot_cap) FAIL("no OpCapability section");
    o.w[3] = nb;
    free(def_off); free(is_i32); free(bi_sgl);
    if (rewritten) *rewritten = nrw;
    *out_nw = o.n;
    return o.w;
fail:
    free(def_off); free(is_i32); free(bi_sgl); free(o.w);
    return NULL;
#undef FAIL
}

// Rewritten for size s, a module run at a larger size gives the readers past the slices the selects cover a lower slice's lane, so the size must be the one the pipeline
// runs at: the compute stage's pin when the form's pipeline requires it (an entry with DMSH_VK_F_SUBGROUP, vka_pso.c cs_build), else the device's size when it cannot vary
// (minSubgroupSize = maxSubgroupSize; a SPIR-V 1.6 compute module without a required size may run at any size in that range). And the broadcasts need the ballot class in
// compute, also when DM_VK_HALF_BCAST=1 forces the rewrite on (review 2026-12-05)
uint32_t vka_half_bcast_size(const vka_half_bcast_in *in, const char **why) {
    const char *dummy; if (!why) why = &dummy;
    *why = "";
    if (!(in->stages & VKA_HB_COMPUTE_BIT)) { *why = "the device has no subgroup operations in compute"; return 0; }
    if (!(in->ops & VKA_HB_BALLOT_BIT)) { *why = "the device has no subgroup ballot operations (OpGroupNonUniformBroadcast)"; return 0; }
    uint32_t sg = in->entry_subgroup && in->pin ? in->pin : in->min == in->max ? in->size : 0;
    if (!sg) { *why = "the compute subgroup size varies and this form's pipeline does not require one"; return 0; }
    if (sg != 32 && sg != 64 && sg != 128) { *why = "the compute subgroup size is not 32, 64 or 128"; return 0; }
    return sg;
}

// Prove that every access uses the same uniform handle before the replay resolves the image on the CPU.
// The translator represents a pointer into this block as (address + offset - align_down(address)) >> 2.
enum { UI_ADD = 128, UI_SUB = 130, UI_SHR = 194, UI_AND = 199, UI_UMIN = 38 };
static const uint32_t *ui_def(const uint32_t *const *defs, uint32_t bound, uint32_t id, unsigned op, unsigned len) {
    for (unsigned i = 0; id < bound && defs[id] && i < 16; i++) {
        const uint32_t *x = defs[id]; unsigned code = x[0] & 0xffff, words = x[0] >> 16;
        if (code == op && words == len) return x;
        if ((code != OpBitcast && code != OpCopyObject) || words != 4) break;
        id = x[3];
    }
    return NULL;
}
static int ui_constant(const uint32_t *const *defs, uint32_t n, uint32_t id, uint32_t value) {
    const uint32_t *c = ui_def(defs, n, id, OpConstant, 4);
    return c && c[3] == value;
}
static int ui_driver_address(const uint32_t *const *defs, uint32_t n, uint32_t id, unsigned driver, unsigned row) {
    const uint32_t *ld = ui_def(defs, n, id, OpLoad, 4);
    const uint32_t *ac = ld ? ui_def(defs, n, ld[3], OpAccessChain, 7) : NULL;
    return ac && ac[3] == driver && ui_constant(defs, n, ac[4], 0)
           && ui_constant(defs, n, ac[5], row) && ui_constant(defs, n, ac[6], 0);
}
static int ui_offset(const uint32_t *const *defs, uint32_t n, uint32_t id, unsigned glsl,
                     unsigned drv, unsigned buf, unsigned row, unsigned align, unsigned count, unsigned *offset) {
    const uint32_t *min = ui_def(defs, n, id, OpExtInst, 7);
    if (!min || min[3] != glsl || min[4] != UI_UMIN || !ui_constant(defs, n, min[6], count - 1)) return 0;
    const uint32_t *mask = ui_def(defs, n, min[5], UI_AND, 5);
    if (!mask || !ui_constant(defs, n, mask[4], 0xfffff)) return 0;
    const uint32_t *ld = ui_def(defs, n, mask[3], OpLoad, 4);
    const uint32_t *ac = ld ? ui_def(defs, n, ld[3], OpAccessChain, 6) : NULL;
    if (!ac || ac[3] != buf || !ui_constant(defs, n, ac[4], 0)) return 0;
    const uint32_t *shr = ui_def(defs, n, ac[5], UI_SHR, 5);
    if (!shr || !ui_constant(defs, n, shr[4], 2)) return 0;
    const uint32_t *sub = ui_def(defs, n, shr[3], UI_SUB, 5);
    if (!sub) return 0;
    const uint32_t *base = ui_def(defs, n, sub[4], UI_AND, 5);
    if (!base || !ui_constant(defs, n, base[4], 0u - align) || !ui_driver_address(defs, n, base[3], drv, row)) return 0;
    uint32_t addr = sub[3], delta = 0;
    for (unsigned i = 0; i < 4; i++) {
        const uint32_t *add = ui_def(defs, n, addr, UI_ADD, 5);
        if (!add) break;
        const uint32_t *c = ui_def(defs, n, add[4], OpConstant, 4);
        if (!c) return 0;
        delta += c[3]; addr = add[3];
    }
    if (!ui_driver_address(defs, n, addr, drv, row) || delta > UINT16_MAX - 3 || (delta & 3)) return 0;
    *offset = delta; return 1;
}
int vka_spv_uniform_image(uint32_t *w, size_t nw, unsigned image_binding, unsigned driver_binding,
                          unsigned buffer_binding, unsigned driver_row, unsigned align, unsigned count, int scalar, unsigned *offset) {
    if (nw < 5 || w[0] != 0x07230203 || w[3] > nw || !align || (align & (align - 1)) || count < 2) return 0;
    uint32_t n = w[3], image = 0, drv = 0, buf = 0, glsl = 0, seen = 0, ptr = 0;
    const uint32_t **defs = calloc(n, sizeof *defs + 1);
    if (!defs) return 0;
    uint8_t *draw_set = (uint8_t *)(defs + n);
    int match = 0;
    for (size_t i = 5; i < nw;) {
        const uint32_t *x = w + i; unsigned op = x[0] & 0xffff, len = x[0] >> 16;
        if (!len || len > nw - i) goto done;
        if (op == OpDecorate && len == 4 && x[2] == DecDescriptorSet && x[1] < n && x[3] == 0) draw_set[x[1]] = 1;
        else if (op == OpExtInstImport && len == 6 && !memcmp(x + 2, "GLSL.std.450", 13)) glsl = x[1];
        else if (len >= 4 && x[2] < n && (op == OpLoad || op == OpAccessChain || op == OpExtInst || op == OpBitcast ||
                 op == OpCopyObject || op == OpConstant || op == UI_ADD || op == UI_SUB || op == UI_SHR || op == UI_AND))
            defs[x[2]] = x;
        i += len;
    }
    for (size_t i = 5; glsl && i < nw; i += w[i] >> 16) {
        const uint32_t *x = w + i;
        if ((x[0] & 0xffff) != OpDecorate || x[0] >> 16 != 4 || x[2] != DecBinding || x[1] >= n || !draw_set[x[1]]) continue;
        if (x[3] == image_binding) image = x[1];
        if (x[3] == driver_binding) drv = x[1];
        if (x[3] == buffer_binding) buf = x[1];
    }
    if (!image || !drv || !buf) goto done;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        const uint32_t *x = w + i; unsigned op = x[0] & 0xffff, len = x[0] >> 16;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && x[3] == image) {
            unsigned off;
            if (op != OpAccessChain || len != 5 || !ui_offset(defs, n, x[4], glsl, drv, buf, driver_row, align, count, &off) ||
                (seen && off != *offset)) goto done;
            if (ptr && x[1] != ptr) goto done;
            ptr = x[1]; seen++; *offset = off;
            if (x[2] >= n) goto done;
            if (scalar) draw_set[x[2]] = 2;
        }
    }
    if (!seen) goto done;
    if (scalar) {
        // Only lower a variable whose element pointers are used by loads directly.
        int ptr_declared = 0, variable_seen = 0, in_functions = 0;
        for (size_t i = 5; i < nw; i += w[i] >> 16) {
            const uint32_t *x = w + i; unsigned op = x[0] & 0xffff, len = x[0] >> 16;
            if (op == OpTypePointer && len == 4 && x[1] == ptr && x[2] == 0) ptr_declared = 1;
            if (op == OpVariable && len >= 4 && x[2] == image) {
                if (len != 4 || !ptr_declared || x[3] != 0) goto done;
                variable_seen = 1;
            }
            if ((op == OpName || op == OpDecorate || op == OpDecorateId) && len >= 2 && x[1] < n && draw_set[x[1]] == 2) goto done;
            if (op == OpFunction) in_functions = 1;
            if (!in_functions) continue;
            int direct_access = op == OpAccessChain && len == 5 && x[3] == image;
            for (unsigned j = 1; j < len; j++) {
                if (x[j] == image && !(direct_access && j == 3)) goto done;
                if (x[j] >= n || draw_set[x[j]] != 2) continue;
                if (!(direct_access && j == 2) && !(op == OpLoad && len == 4 && j == 3)) goto done;
            }
        }
        if (!variable_seen) goto done;
    }
    for (size_t i = 5; i < nw;) {
        uint32_t *x = w + i; unsigned op = x[0] & 0xffff, len = x[0] >> 16;
        if (op == OpAccessChain && len == 5 && x[3] == image) {
            if (scalar) for (unsigned j = 0; j < len; j++) x[j] = 1u << 16;  // OpNop
        } else if (scalar && op == OpVariable && len == 4 && x[2] == image) x[1] = ptr;
        else if (scalar && op == OpLoad && len == 4) {
            if (x[3] < n && draw_set[x[3]] == 2) x[3] = image;
        }
        i += len;
    }
    match = 1;
done:
    free(defs); return match;
}

// A guest reduction can retire lanes between rounds. Vulkan requires every
// invocation to reach each workgroup barrier. Recognize a linear suffix of
// "if (done) return" and straight-line rounds. Accumulate the exit predicates,
// guard each round's work, and reconverge *before* each barrier. Only pure
// integer expressions independent of the guarded work can cross rounds.
uint32_t *vka_spv_reduction_barriers(const uint32_t *w, size_t nw, size_t *out_nw) {
    enum { Barrier = 224, LogicalOr = 166, Mul = 132, NotEqual = 171, SignedGE = 175 };
    *out_nw = 0;
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > 0x400000) return NULL;
    uint32_t entry = 0, bt = 0, scope = 0, next = w[3];
    size_t start = 0, end = 0, last = 0;
    int main_fn = 0, exits = 0, barriers = 0;
    for (size_t i = 5, n; i < nw; i += n) {
        uint32_t op = w[i] & 65535;
        n = w[i] >> 16;
        if (!n || n > nw - i) return NULL;
        if (op == OpEntryPoint) {
            if (n < 4 || entry || w[i+1] != 5) return NULL;
            entry = w[i+2];
        }
        if (op == OpTypeBool && n == 2) bt = w[i+1];
        if (op == OpFunction && n >= 3) main_fn = entry && w[i+2] == entry;
        if (!main_fn) continue;
        if (op == OpLoopMerge || op == OpSwitch || op == OpUnreachable) return NULL;
        if (op == OpSelectionMerge) last = i;
        if (op == OpReturn) {
            if (i + n < nw && (w[i+n] & 65535) == OpFunctionEnd) { end = i; break; }
            if (!last || i != last + 9) return NULL;
            if (!start) start = last;
            exits++;
        }
        if (start && op == Barrier) {
            if (n != 4 || (barriers && w[i+1] != scope)) return NULL;
            scope = w[i+1];
            barriers++;
        }
    }
    if (!start || !end || !bt || !scope || !barriers || !exits) return NULL;
    int workgroup = 0;
    for (size_t i = 5; i < start; i += w[i] >> 16)
        if (w[i] == (4u<<16 | OpConstant) && w[i+2] == scope && w[i+3] == 2) workgroup = 1;
    if (!workgroup) return NULL;
    vec_t out = {0};
    uint32_t *defined_in = calloc(next, sizeof *defined_in);
    if (!defined_in || !put_n(&out, w, start)) goto fail;
    // Hoist lane indices and thresholds. Reject any other value that would
    // lose dominance at a merge, including a predicate loaded from memory.
    for (int emit = 0; emit <= 1; emit++) {
        uint32_t phase = 1, done = 0, merge = 0;
        for (size_t i = start, n; i <= end; i += n) {
            uint32_t op = w[i] & 65535;
            n = w[i] >> 16;
            if (op == OpSelectionMerge || op == Barrier || op == OpReturn) {
                if (emit && merge) {
                    uint32_t close[] = {2u<<16 | OpBranch, merge, 2u<<16 | OpLabel, merge};
                    if (!put_n(&out, close, 4)) goto fail;
                    merge = 0;
                }
                phase++;
                if (op == OpReturn) {
                    if (i != end) goto fail;
                    break;
                }
                if (op == Barrier) {
                    if (emit && !put_n(&out, w+i, n)) goto fail;
                    continue;
                }
                // SelectionMerge M; BranchConditional C R M; R: Return; M:
                if (end-i < 12 || n != 3 || w[i+3] != (4u<<16 | OpBranchConditional) ||
                    w[i+7] != (2u<<16 | OpLabel) || w[i+9] != (1u<<16 | OpReturn) ||
                    w[i+10] != (2u<<16 | OpLabel) || w[i+1] != w[i+6] ||
                    w[i+1] != w[i+11] || w[i+5] != w[i+8]) goto fail;
                // Both labels disappear. Decline modules with external uses.
                if (!emit) for (size_t j = 5; j < start; j += w[j] >> 16) {
                    uint32_t code = w[j] & 65535;
                    if (code != OpName && !is_annot(code) && code != OpBranch &&
                        code != OpBranchConditional && code != OpSelectionMerge) continue;
                    for (size_t k = 1; k < (w[j] >> 16); k++)
                        if (w[j+k] == w[i+8] || w[j+k] == w[i+11]) goto fail;
                }
                uint32_t cond = w[i+4];
                if (cond >= w[3] || defined_in[cond]) goto fail;
                if (emit && done) {
                    uint32_t both[] = {5u<<16 | LogicalOr, bt, next, done, cond};
                    if (!put_n(&out, both, 5)) goto fail;
                    done = next++;
                } else done = cond;
                n = 12;
                continue;
            }
            if (op == OpLabel || op == OpBranch || op == OpBranchConditional || op == OpPhi || op == OpFunctionCall) goto fail;
            int result = !no_result(op);
            int pure = op == OpBitcast || op == Mul || op == NotEqual || op == SignedGE;
            for (size_t k = result ? 3 : 1; k < n; k++) if (w[i+k] < w[3] && defined_in[w[i+k]]) {
                if (defined_in[w[i+k]] != phase) goto fail;
                pure = 0;
            }
            if (result) {
                if (n < 3 || w[i+2] >= w[3]) goto fail;
                defined_in[w[i+2]] = pure ? 0 : phase;
            }
            if (pure == emit) continue;
            if (emit && !merge) {
                merge = next++;
                uint32_t body = next++;
                uint32_t guard[] = {3u<<16 | OpSelectionMerge, merge, 0, 4u<<16 | OpBranchConditional, done, merge, body, 2u<<16 | OpLabel, body};
                if (!put_n(&out, guard, 9)) goto fail;
            }
            if (!put_n(&out, w+i, n)) goto fail;
        }
    }
    if (!put_n(&out, w+end, nw-end)) goto fail;
    free(defined_in);
    out.w[3] = next;
    *out_nw = out.n;
    return out.w;
fail:
    free(defined_in);
    free(out.w);
    return NULL;
}

// A translated table of coefficients can contain thousands of single-store
// selections. Flatten only private scalar temporaries immediately read back.
// Keep the store for subsequent users. Neither arm has any observable access.
uint32_t *vka_spv_local_selects(const uint32_t *w, size_t nw, size_t *out_nw) {
    *out_nw = 0;
    if (nw < 25 || w[0] != 0x07230203 || !w[3] || w[3] > 0x3fffff) return NULL;
    uint32_t bound = w[3], next = bound;
    typedef struct { unsigned refs; unsigned char local, scalar, decorated; } info;
    info *id = calloc(bound, sizeof *id);
    if (!id) return NULL;
    vec_t out = {0};
    size_t from = 0;
    for (size_t i = 5, n; i < nw; i += n) {
        n = w[i] >> 16;
        unsigned op = w[i] & 65535;
        if (!n || n > nw-i || op == OpPhi || op == 74 /* OpGroupDecorate */) goto fail;
        // Count definitions too. A coincident literal can only prevent a fold.
        for (size_t j = 1; j < n; j++)
            if (w[i+j] < bound) id[w[i+j]].refs++;
        if (op == OpVariable && n >= 4 && w[i+3] == 7 && w[i+2] < bound) id[w[i+2]].local = 1;
        if ((op == OpTypeFloat || op == OpTypeInt) && n >= 3 && w[i+1] < bound) id[w[i+1]].scalar = 1;
        if (op == OpDecorate && n >= 3 && w[i+1] < bound) id[w[i+1]].decorated = 1;
    }
    for (size_t i = 5; i + 20 <= nw; i += w[i] >> 16) {
        const uint32_t *p = w+i;
        if (p[0] != (3u<<16 | OpSelectionMerge) || p[2] ||
            p[3] != (4u<<16 | OpBranchConditional) || p[6] != p[1] ||
            p[7] != (2u<<16 | OpLabel) || p[8] != p[5] ||
            p[9] != (3u<<16 | OpStore) || p[12] != (2u<<16 | OpBranch) || p[13] != p[1] ||
            p[14] != (2u<<16 | OpLabel) || p[15] != p[1] ||
            p[16] != (4u<<16 | OpLoad) || p[19] != p[10]) continue;
        uint32_t var = p[10], type = p[17];
        if (p[1] >= bound || p[5] >= bound || var >= bound || type >= bound ||
            id[p[1]].refs != 4 || id[p[5]].refs != 2 || !id[var].local ||
            id[var].decorated || !id[type].scalar || next >= 0x3fffff) continue;
        uint32_t repl[] = {4u<<16 | OpLoad, type, next, var,
                           6u<<16 | OpSelect, type, p[18], p[4], p[11], next,
                           3u<<16 | OpStore, var, p[18]};
        if (!put_n(&out, w+from, i-from) || !put_n(&out, repl, 13)) goto fail;
        next++;
        from = i+20;
    }
    if (!from || !put_n(&out, w+from, nw-from)) goto fail;
    out.w[3] = next;
    *out_nw = out.n;
    free(id);
    return out.w;
fail:
    free(id); free(out.w); return NULL;
}

// vka_spv_tbuf_skip: texel buffers whose view starts before the game's buffer. NVN puts a buffer texture at any multiple of its texel; a device may take a VkBufferView only at
// multiples of its own alignment (Qualcomm's driver on the Adreno 740: 64 bytes, no single-texel offsets), so the replay starts the view at the aligned offset below and the
// shader leaves out the elements in between. Their count is per binding and changes with every draw, so it comes from a uniform block the replay binds at set 0 binding
// `binding`: uvec4 skip[16], the word of buffer binding b at b % 64. Each fetch, read, write and texel pointer of a non-arrayed set 0 variable of a Buffer image reads element
// x + skip; an x that wraps (a game's -1 for "none") stays out of range, as it was. A size query leaves the skipped elements out. An array of texel buffers is not touched.
// Returns the accesses rewritten (0: none, *out NULL; else *out is malloc'd, *out_nw words), -1 with err when an access has a form it does not know
int vka_spv_tbuf_skip(const uint32_t *w, size_t nw, uint32_t binding, uint32_t **out, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
#define INS(...) do { const uint32_t x_[] = {__VA_ARGS__}; if (!put_n(&o, x_, sizeof x_ / 4)) FAIL("out of memory"); } while (0)
#define OP(n, op) ((uint32_t)(n) << 16 | (op))
    enum { TArray = 28, ISub = 130, ULessThan = 176, DimBuffer = 5, DecBlock = 2, SLOTS = 64 };
    enum { IMG = 1, SIMG = 2, PTR = 4 };   // kind[id]: a Buffer image (its type, or a loaded one), a sampled image of one, a pointer to either (its type, or a variable)
    *out = NULL;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return -1; }
    uint32_t bound = w[3], nb = bound; vec_t o = {0}; int found = 0, vars = 0;
    uint8_t *kind = calloc(bound, 1), *slot = calloc(bound, 1), *set0 = calloc(bound, 1), *has = calloc(bound, 1); uint32_t *rt = calloc(bound, 4);   // rt[id]: its result type
    if (!kind || !slot || !set0 || !has || !rt) FAIL("out of memory");
    uint32_t t_u32 = 0, t_i32 = 0, t_v4u = 0, t_bool = 0; size_t first_fn = nw, first_annot = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (is_annot(op) && first_annot == nw) first_annot = i;
        if (op == OpFunction && first_fn == nw) first_fn = i;
        if (op == OpDecorate && len >= 4 && in[1] < bound) {
            if (in[2] == DecDescriptorSet) set0[in[1]] = in[3] == 0;
            else if (in[2] == DecBinding) { slot[in[1]] = (uint8_t)(in[3] % SLOTS); has[in[1]] = 1; }
        }
        else if (op == OpTypeBool) t_bool = in[1];
        else if (op == OpTypeInt && len >= 4 && in[2] == 32) { if (in[3]) t_i32 = in[1]; else t_u32 = in[1]; }
        else if (op == OpTypeVector && len >= 4 && in[3] == 4 && t_u32 && in[2] == t_u32) t_v4u = in[1];
        else if (op == OpTypeImage && len >= 9 && in[1] < bound && in[3] == DimBuffer) kind[in[1]] = IMG;
        else if (op == OpTypeSampledImage && len >= 3 && in[1] < bound && in[2] < bound && kind[in[2]] == IMG) kind[in[1]] = SIMG;
        else if (op == OpTypePointer && len >= 4 && in[2] == SCUniformConstant && in[1] < bound && in[3] < bound && kind[in[3]]) kind[in[1]] = kind[in[3]] | PTR;
        else if (op == OpVariable && i < first_fn && len >= 4 && in[1] < bound && in[2] < bound && (kind[in[1]] & PTR) && set0[in[2]] && has[in[2]]) { kind[in[2]] = kind[in[1]]; vars++; }
        if (len >= 3 && in[1] < bound && in[2] < bound && (i >= first_fn ? !no_result(op) : op == OpUndef || (op >= OpConstantTrue && op <= OpSpecConstantOp))) rt[in[2]] = in[1];
        i += len;
    }
    if (!vars || first_fn == nw) goto none;
    if (!t_u32 && !t_i32) FAIL("no 32-bit integer type");
    if (first_annot > first_fn) FAIL("no decorations");
    uint32_t mk_u32 = t_u32 ? 0 : nb++; if (mk_u32) t_u32 = mk_u32;
    uint32_t mk_v4u = t_v4u ? 0 : nb++, mk_bool = t_bool ? 0 : nb++; if (mk_v4u) t_v4u = mk_v4u; if (mk_bool) t_bool = mk_bool;
    uint32_t n16 = nb++, none = nb++, arr = nb++, st = nb++, pst = nb++, pu = nb++, var = nb++, c0 = nb; nb += SLOTS / 4;   // c0 + n: the constant n
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_annot) INS(OP(4, OpDecorate), arr, DecArrayStride, 16, OP(3, OpDecorate), st, DecBlock, OP(5, OpMemberDecorate), st, 0, DecOffset, 0,
                                  OP(4, OpDecorate), var, DecDescriptorSet, 0, OP(4, OpDecorate), var, DecBinding, binding);
        if (i == first_fn) {
            if (mk_u32) INS(OP(4, OpTypeInt), t_u32, 32, 0);
            if (mk_v4u) INS(OP(4, OpTypeVector), t_v4u, t_u32, 4);
            if (mk_bool) INS(OP(2, OpTypeBool), t_bool);
            for (uint32_t k = 0; k < SLOTS / 4; k++) INS(OP(4, OpConstant), t_u32, c0 + k, k);
            INS(OP(4, OpConstant), t_u32, n16, SLOTS / 4, OP(4, OpConstant), t_u32, none, ~0u, OP(4, TArray), arr, t_v4u, n16, OP(3, OpTypeStruct), st, arr,
                OP(4, OpTypePointer), pst, SCUniform, st, OP(4, OpTypePointer), pu, SCUniform, t_u32, OP(4, OpVariable), pst, var, SCUniform);
        }
        if (op == OpEntryPoint && w[1] >= 0x10400) {   // from SPIR-V 1.4 an entry point lists every global variable it uses
            size_t at = o.n; if (!put_n(&o, in, len) || !put(&o, var)) FAIL("out of memory");
            o.w[at] = OP(len + 1, OpEntryPoint); i += len; continue;
        }
        if (i < first_fn) { if (!put_n(&o, in, len)) FAIL("out of memory"); i += len; continue; }
        #define K(k) (len > (uint32_t)(k) && in[k] < bound ? kind[in[k]] : 0)
        #define SKIP_OF(s, d) do { uint32_t p_ = nb++; INS(OP(7, OpAccessChain), pu, p_, var, c0, c0 + (uint32_t)(s) / 4, c0 + (uint32_t)(s) % 4, OP(4, OpLoad), t_u32, d, p_); } while (0)
        int img = op == OpImageFetch || op == OpImageRead ? 3 : op == OpImageWrite ? 1 : op == OpImageTexelPointer ? 3 : 0;   // the operand that names the image; its coordinate is the next
        if (img && K(img)) {
            uint32_t v = in[img], x = len > (uint32_t)img + 1 ? in[img + 1] : 0;
            if (kind[v] != (op == OpImageTexelPointer ? IMG | PTR : IMG)) FAIL("opcode %u on a texel buffer of another kind (id %u)", op, v);
            if (!x || x >= bound || !rt[x] || (rt[x] != t_u32 && rt[x] != t_i32)) FAIL("opcode %u: a texel buffer's coordinate (id %u) is no 32-bit integer", op, x);
            uint32_t d = nb++, sum = nb++, wrap = nb++, at = nb++;
            SKIP_OF(slot[v], d);
            INS(OP(5, OpIAdd), t_u32, sum, x, d, OP(5, ULessThan), t_bool, wrap, sum, d, OP(6, OpSelect), t_u32, at, wrap, none, sum);
            size_t p = o.n; if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[p + (size_t)img + 1] = at; found++; i += len; continue;
        }
        if (op == OpImageQuerySize && K(3)) {
            uint32_t d = nb++, all = nb++;
            if (kind[in[3]] != IMG || (in[1] != t_u32 && in[1] != t_i32)) FAIL("a texel buffer's size (id %u) is no 32-bit integer", in[2]);
            SKIP_OF(slot[in[3]], d);
            INS(OP(4, OpImageQuerySize), in[1], all, in[3], OP(5, ISub), in[1], in[2], all, d);
            found++; i += len; continue;
        }
        if ((op == OpLoad || op == OpCopyObject || op == OpImage) && len >= 4 && K(3)) {   // a loaded image, a copy of it or of the pointer, the image of a sampled one
            uint8_t k = kind[in[3]];
            if (op == OpLoad ? !(k & PTR) : op == OpImage && k != SIMG) FAIL("opcode %u on a texel buffer of another kind (id %u)", op, in[3]);
            kind[in[2]] = op == OpLoad ? k & ~PTR : op == OpImage ? IMG : k; slot[in[2]] = slot[in[3]];
        }
        else if (op != OpVariable && op != OpFunction && op != OpLabel) for (uint32_t k = 1; k < len; k++)
            if (K(k) && !(k == 1 && !no_result(op)) && !pf_lit(op, k) && !(op == OpImageWrite && k >= 4)) FAIL("opcode %u uses a texel buffer (id %u)", op, in[k]);
        #undef K
        #undef SKIP_OF
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    if (!found) goto none;
    free(kind); free(slot); free(set0); free(has); free(rt);
    *out = o.w; *out_nw = o.n; return found;
none:
    free(kind); free(slot); free(set0); free(has); free(rt); free(o.w);
    return 0;
fail:
    free(kind); free(slot); free(set0); free(has); free(rt); free(o.w);
    return -1;
#undef OP
#undef INS
#undef FAIL
}
