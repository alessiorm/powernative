// Whether a compute shader reads its dispatch's group counts from its c0 bank, where the replay writes them (vka_draw.c vka_dispatch: DMSH_C0_DISPATCH, and
// DMSH_C0_DISPATCH_NVN2 for NVN2 games). Ported from enjoyerofslop/droidnative commit 6bbfcc20 (dm/android/spv_cdim.h, spv_lit.h).
// An indirect dispatch whose arguments are on the GPU copies the counts into the bank on the GPU before it runs (vka_dispatch), a transfer between barriers; a shader that
// never reads them needs no copy, and its dispatch can then follow the dispatch before it as a direct one does. The translator declares a constant buffer as one block of
// vec4[4096] at stride 16 (member 0), read through access chains: the counts are elements 0 (NVN2: words 1-3) and 32 (words 0-2). Any other use of the bank's variable, an
// element that is not a constant, a layout not recognized, or decoration groups count as reading them, so the answer can only be "reads" where it is unsure. Self-contained.
#pragma once
#include <stddef.h>
#include <stdint.h>

// Word q of an instruction with opcode op in a function body is a literal, never an id (from droidnative dm/android/spv_lit.h).
static int spv_lit(uint32_t op, uint32_t q) {
    switch (op) {
        case 8: case 317: return 1;   // OpLine (an OpString and two numbers), OpNoLine
        case 12: return q == 4;   // OpExtInst type result set instruction operands...
        case 54: case 59: return q == 3;   // OpFunction type result control ftype; OpVariable type result class [initializer]
        case 61: return q >= 4;   // OpLoad type result pointer [memory operands]
        case 62: case 63: return q >= 3;   // OpStore pointer object [memory operands]; OpCopyMemory target source [memory operands]
        case 64: return q >= 4;   // OpCopyMemorySized
        case 79: case 82: return q >= 5;   // OpVectorShuffle type result v1 v2 components...; OpCompositeInsert type result object composite indices...
        case 81: return q >= 4;   // OpCompositeExtract type result composite indices...
        case 246: return q >= 3;   // OpLoopMerge merge continue control [parameters]
        case 247: case 256: case 257: return q == 2;   // OpSelectionMerge merge control; OpLifetimeStart / Stop pointer size
        case 250: return q >= 4;   // OpBranchConditional condition true false [weights]
        case 251: return q >= 3;   // OpSwitch selector default (literal label)...: the labels are no variables
        case 87: case 88: case 91: case 92: case 95: case 98: case 305: case 306: case 309: case 310: case 313: case 320: return q == 5;   // image sample / fetch / read: the operand mask
        case 89: case 90: case 93: case 94: case 96: case 97: case 307: case 308: case 311: case 312: case 314: case 315: return q == 6;   // with a depth reference or a gather component
        case 99: return q == 4;   // OpImageWrite image coordinate texel [mask]
        case 342: return q == 4;   // OpGroupNonUniformBallotBitCount type result scope operation value
        default: return op >= 349 && op <= 364 && q == 4;   // OpGroupNonUniform arithmetic / bitwise / logical: the group operation
    }
}

enum { SPV_CDIM_EL_NVN2 = 0, SPV_CDIM_EL = 32 };   // the vec4 elements that hold the counts (DMSH_C0_DISPATCH_NVN2 / 16, DMSH_C0_DISPATCH / 16)

// w, n: the module; binding: the c0 bank's binding number (set 0); sc: bound words of scratch. 1: the counts may be read; 0: they are not; no variable with that
// binding: 0 (the shader reads no c0)
static int spv_cdim_read(const uint32_t *w, size_t n, uint32_t binding, uint32_t *sc) {
    if (n < 5 || w[0] != 0x07230203) return 1;
    uint32_t bound = w[3];
    for (uint32_t i = 0; i < bound; i++) sc[i] = 0;   // 1: an id decorated with the binding
    uint32_t var = 0, nvar = 0;
    for (size_t i = 5; i < n; ) { uint32_t len = w[i] >> 16, op = w[i] & 0xffff; if (!len || i + len > n) return 1;
        if (op >= 73 && op <= 75) return 1;   // OpDecorationGroup / OpGroupDecorate / OpGroupMemberDecorate: not followed
        if (op == 71 && len >= 4 && w[i + 2] == 33 && w[i + 3] == binding && w[i + 1] < bound) { sc[w[i + 1]] = 1; }   // OpDecorate id Binding b
        if (op == 54) break;
        i += len; }
    for (size_t i = 5; i < n; ) { uint32_t len = w[i] >> 16, op = w[i] & 0xffff;   // the variable with that binding (another set's would be a second: unsure)
        if (op == 59 && len >= 4 && w[i + 2] < bound && sc[w[i + 2]] == 1) { var = w[i + 2]; nvar++; }
        if (op == 54) break;
        i += len; }
    if (!nvar) return 0;
    if (nvar > 1) return 1;
    for (uint32_t i = 0; i < bound; i++) sc[i] = 0xffffffffu;   // each 32-bit integer constant's value (~0: not one)
    for (size_t i = 5; i < n; ) { uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 43 && len == 4 && w[i + 2] < bound && w[i + 3] != 0xffffffffu) sc[w[i + 2]] = w[i + 3];
        if (op == 54) break;
        i += len; }
    int fn = 0;
    for (size_t i = 5; i < n; ) { uint32_t len = w[i] >> 16, op = w[i] & 0xffff; if (!len || i + len > n) return 1;
        if (op == 54) fn = 1;   // the functions come after every global declaration
        if (!fn) { if (op == 59 && len >= 5 && w[i + 4] == var) return 1; i += len; continue; }   // a global initialized from it
        for (uint32_t q = 1; q < len; q++) {
            if (w[i + q] != var || spv_lit(op, q)) continue;
            if ((op == 65 || op == 66) && q == 3 && len >= 6) {   // OpAccessChain type result base member element...
                if (w[i + 4] >= bound || sc[w[i + 4]] != 0 || w[i + 5] >= bound) return 1;
                uint32_t el = sc[w[i + 5]];
                if (el == 0xffffffffu || el == SPV_CDIM_EL_NVN2 || el == SPV_CDIM_EL) return 1;
                continue; }
            return 1; }
        i += len; }
    return 0;
}
