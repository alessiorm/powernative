// SPDX-License-Identifier: GPL-3.0-or-later

// DM_LSFG_FRAG (vka_framegen.c, vka_present.c): the generate pass as a fragment shader that draws the generated frame straight into the swapchain image, made at load time
// from the DLL's own compute module (lsfg_dll.c), as the bindings are renumbered there: nothing of it is part of this repository. The compute shader reads its pixel as
// gl_GlobalInvocationID.xy, works at (gid + 0.5) and writes Output1[gid]; the fragment shader gets the place in the chain's image as the present's rotated copy hands it over
// (location 0: uv, 0..1, vka_present_rot.h), works at uv * size and writes the colour attachment (location 0). The edits, in the module's own words:
//   OpEntryPoint GLCompute -> Fragment (+ the output); LocalSize -> OriginUpperLeft; gid's BuiltIn GlobalInvocationId -> Location 0, its type uvec3 -> vec2;
//   L = load gid; S = L.xy; F = float(S); A = F + 0.5  ->  t = load gid; A = t * size (size: the divisor of A, the image size the shader queries);
//   I = load Output1; ImageWrite I S T  ->  Store out T; Output1, its decorations and its name go (so the fragment stage has no storage image)
// Pure word editing with no library calls (a PC test builds it alone). Anything that does not have exactly this shape returns 0: the compute pass is used then
#include "lsfg.h"

#define OP(w) ((w) & 0xffffu)
#define LEN(w) ((w) >> 16)
enum { O_NAME = 5, O_ENTRY = 15, O_MODE = 16, O_TVEC = 23, O_TPTR = 32, O_FUNC = 54, O_VAR = 59, O_LOAD = 61, O_STORE = 62, O_DECO = 71, O_SHUF = 79, O_IWRITE = 99,
       O_U2F = 112, O_FADD = 129, O_FMUL = 133, O_FDIV = 136 };

uint32_t lsfg_frag_from_generate(const uint32_t *w, uint32_t n, uint32_t *o, uint32_t cap) {
    if (n < 5 || w[0] != 0x07230203u || cap < n + 32) return 0;
    uint32_t gid = 0, dec = 0, ep = 0, em = 0, var = 0, fn = 0, ld = 0, sh = 0, cv = 0, ad = 0, wr = 0, il = 0;   // positions of the instructions (0: not found)
    uint32_t L = 0, S = 0, F = 0, A = 0, I = 0, Ov = 0, T = 0, size = 0, v2 = 0, v4 = 0;                         // their ids
    for (uint32_t p = 5; p < n; p += LEN(w[p])) {   // gid: the variable decorated GlobalInvocationId
        if (!LEN(w[p]) || p + LEN(w[p]) > n) return 0;
        if (OP(w[p]) == O_DECO && LEN(w[p]) == 4 && w[p + 1] && w[p + 2] == 11 && w[p + 3] == 28) { gid = w[p + 1]; dec = p; }
    }
    if (!gid) return 0;
    for (uint32_t p = 5; p < n; p += LEN(w[p])) {   // the rest, in order: in one block each value is defined before it is used
        uint32_t op = OP(w[p]), len = LEN(w[p]);
        if (op == O_ENTRY && len >= 4 && w[p + 1] == 5) ep = p;
        else if (op == O_MODE && len == 6 && w[p + 2] == 17) em = p;
        else if (op == O_VAR && len >= 4 && w[p + 2] == gid) var = p;
        else if (op == O_FUNC && !fn) fn = p;
        else if (!fn) continue;
        else if (op == O_LOAD && len == 4 && w[p + 3] == gid && !L) { ld = p; L = w[p + 2]; }
        else if (op == O_SHUF && len == 7 && L && w[p + 3] == L && w[p + 4] == L && w[p + 5] == 0 && w[p + 6] == 1 && !S) { sh = p; S = w[p + 2]; }
        else if (op == O_U2F && len == 4 && S && w[p + 3] == S && !F) { cv = p; F = w[p + 2]; v2 = w[p + 1]; }
        else if (op == O_FADD && len == 5 && F && (w[p + 3] == F || w[p + 4] == F) && !A) { ad = p; A = w[p + 2]; }
        else if (op == O_FDIV && len == 5 && A && w[p + 3] == A && !size) size = w[p + 4];
        else if (op == O_IWRITE && (len == 4 || (len == 5 && !w[p + 4])) && S && w[p + 2] == S && !wr) { wr = p; I = w[p + 1]; T = w[p + 3]; }
    }
    if (!ep || !em || !var || !ld || !sh || !cv || !ad || !size || !wr) return 0;
    uint32_t v2_at = 0, v4_at = 0, size_at = 0, n_l = 0, n_s = 0, n_f = 0, n_i = 0;
    for (uint32_t p = 5; p < n; p += LEN(w[p])) {
        uint32_t op = OP(w[p]), len = LEN(w[p]);
        if (op == O_TVEC && len == 4 && w[p + 1] == v2 && w[p + 3] == 2 && !v2_at) v2_at = p;
        if (p >= fn && len >= 3 && w[p + 2] == size && !size_at) size_at = p;
        if (p >= fn && len >= 3 && w[p + 2] == T && !v4) v4 = w[p + 1];
        if (p >= fn && op == O_LOAD && len == 4 && w[p + 2] == I) { il = p; Ov = w[p + 3]; }
        if (p >= fn) for (uint32_t k = 1; k < len; k++) { n_l += w[p + k] == L; n_s += w[p + k] == S; n_f += w[p + k] == F; n_i += w[p + k] == I; }
    }
    for (uint32_t p = 5; p < fn; p += LEN(w[p])) if (OP(w[p]) == O_TVEC && LEN(w[p]) == 4 && w[p + 1] == v4 && w[p + 3] == 4 && !v4_at) v4_at = p;
    // L only read by S (twice), S by F and the write, F by A, I by the write: nothing else of the compute shape stays behind
    if (!v2_at || !v4_at || v2_at > var || v4_at > var || !size_at || size_at > ad || !il || !Ov || n_l != 3 || n_s != 3 || n_f != 2 || n_i != 2) return 0;
    uint32_t ptr_in = w[3], ptr_out = w[3] + 1, out = w[3] + 2, t = w[3] + 3, m = 0;
    for (uint32_t i = 0; i < 5; i++) o[m++] = w[i];
    o[3] = w[3] + 4;   // the bound
    for (uint32_t p = 5; p < n; p += LEN(w[p])) {
        uint32_t op = OP(w[p]), len = LEN(w[p]);
        if (m + len + 16 > cap) return 0;
        if (p == ep) { o[m++] = (len + 1) << 16 | O_ENTRY; o[m++] = 4; for (uint32_t k = 2; k < len; k++) o[m++] = w[p + k]; o[m++] = out; }
        else if (p == em) { o[m++] = 3u << 16 | O_MODE; o[m++] = w[p + 1]; o[m++] = 7; }   // OriginUpperLeft
        else if (p == dec) { o[m++] = 4u << 16 | O_DECO; o[m++] = gid; o[m++] = 30; o[m++] = 0; o[m++] = 4u << 16 | O_DECO; o[m++] = out; o[m++] = 30; o[m++] = 0; }   // Location 0
        else if ((op == O_DECO || op == O_NAME) && len >= 2 && (w[p + 1] == Ov || w[p + 1] == L || w[p + 1] == S || w[p + 1] == F || w[p + 1] == I)) {}
        else if (op == O_VAR && len >= 4 && w[p + 2] == Ov) {}
        else if (p == var) {
            o[m++] = 4u << 16 | O_TPTR; o[m++] = ptr_in; o[m++] = 1; o[m++] = v2;    // Input
            o[m++] = 4u << 16 | O_TPTR; o[m++] = ptr_out; o[m++] = 3; o[m++] = v4;   // Output
            o[m++] = 4u << 16 | O_VAR; o[m++] = ptr_in; o[m++] = gid; o[m++] = 1;
            o[m++] = 4u << 16 | O_VAR; o[m++] = ptr_out; o[m++] = out; o[m++] = 3;
        }
        else if (p == ld) { o[m++] = 4u << 16 | O_LOAD; o[m++] = v2; o[m++] = t; o[m++] = gid; }
        else if (p == sh || p == cv || p == il) {}
        else if (p == ad) { o[m++] = 5u << 16 | O_FMUL; o[m++] = w[p + 1]; o[m++] = A; o[m++] = t; o[m++] = size; }
        else if (p == wr) { o[m++] = 3u << 16 | O_STORE; o[m++] = out; o[m++] = T; }
        else for (uint32_t k = 0; k < len; k++) o[m++] = w[p + k];
    }
    return m;
}
