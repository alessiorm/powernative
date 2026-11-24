// DM_VK_FLAT_FS (diagnostic, live, default 0): a pixel shader stood in for by a flat one, to see what a pass's pixel shaders cost on the GPU. The flat module keeps the
// original's every user input (same Location, Component and interpolation decorations, same 32-bit scalar or vector type), loads and sums all their components, and
// writes colour output 0 as vec4(sum == 12345.678 ? 1.0 : 0.5): a condition no compiler can prove false, so unlike a tiny factor it survives relaxed precision and fast
// math, and every vertex shader output the original read stays read, so the driver cannot strip the vertex shader's work (it drops
// unread outputs at link time: drawcost round 3, 4.1 -> 0.07 us a draw). Only output 0 is written; built-ins (FragCoord, ...) are not read. Refused (0, *why): no
// fragment entry, an input of another type (arrays, structs, matrices, 16- or 64-bit), or no vec4 float output at Location 0. Self-contained (no libc) for
// dm/tools/tests/test_spv_flatfs.py.
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { SPV_FLATFS_FORM = 1, SPV_FLATFS_TYPE = 2, SPV_FLATFS_ROOM = 3, SPV_FLATFS_MAXIN = 32 };

typedef struct { uint32_t var, ty, loc, comp, has_comp, interp[4], ninterp, kind, n; } spv_flatfs_in;   // kind: 0 float, 1 int, 2 uint; n: components

// The flat module for pixel shader w (n words) into o (cap words) -> its length; 0 when refused (*why). sc: 4 * bound words of scratch
static size_t spv_flatfs(const uint32_t *w, size_t n, uint32_t *sc, uint32_t *o, size_t cap, int *why) {
    *why = SPV_FLATFS_FORM;
    if (n < 5 || w[0] != 0x07230203u) return 0;
    uint32_t bound = w[3], *loc = sc, *flags = sc + bound, *def = sc + 2 * (size_t)bound, *comp = sc + 3 * (size_t)bound;   // flags: 1 builtin, 2 has location, 4 has component, 8.. interps
    for (size_t i = 0; i < 4 * (size_t)bound; i++) sc[i] = 0;
    const uint32_t *ep = 0; uint32_t epn = 0;
    for (size_t i = 5; i < n; ) {
        uint32_t len = w[i] >> 16, op = w[i] & 0xffff; const uint32_t *x = w + i;
        if (!len || i + len > n) return 0;
        if (op == 15 && len >= 4 && x[1] == 4 && !ep) { ep = x; epn = len; }   // OpEntryPoint Fragment
        else if (op == 71 && len >= 3 && x[1] < bound) {   // OpDecorate
            uint32_t t = x[1], d = x[2];
            if (d == 11) flags[t] |= 1;
            else if (d == 30 && len >= 4) { flags[t] |= 2; loc[t] = x[3]; }
            else if (d == 31 && len >= 4) { flags[t] |= 4; comp[t] = x[3]; }
            else if (d == 14) flags[t] |= 8; else if (d == 13) flags[t] |= 16; else if (d == 16) flags[t] |= 32; else if (d == 17) flags[t] |= 64;
        } else if (((op >= 19 && op <= 33) || op == 32) && len >= 2 && x[1] < bound) def[x[1]] = (uint32_t)i;   // types
        else if (op == 59 && len >= 4 && x[2] < bound) def[x[2]] = (uint32_t)i;   // OpVariable
        i += len;
    }
    if (!ep) return 0;
    uint32_t q = 3; while (q < epn && (ep[q] >> 24)) q++;   // past the name's last word (its top byte 0)
    q++;
    spv_flatfs_in in[SPV_FLATFS_MAXIN]; uint32_t nin = 0, out_ok = 0;
    for (; q < epn; q++) {
        uint32_t v = ep[q]; if (v >= bound || !def[v]) continue;
        const uint32_t *vx = w + def[v]; if ((vx[0] & 0xffff) != 59) continue;
        uint32_t sclass = vx[3], pt = vx[1]; if (pt >= bound || !def[pt]) { *why = SPV_FLATFS_TYPE; return 0; }
        const uint32_t *px = w + def[pt]; if ((px[0] & 0xffff) != 32) { *why = SPV_FLATFS_TYPE; return 0; }
        uint32_t ty = px[3]; if (ty >= bound || !def[ty]) { *why = SPV_FLATFS_TYPE; return 0; }
        const uint32_t *tx = w + def[ty]; uint32_t top = tx[0] & 0xffff, nc = 1, et = ty;
        if (top == 23) { nc = tx[3]; et = tx[2]; if (et >= bound || !def[et]) { *why = SPV_FLATFS_TYPE; return 0; } tx = w + def[et]; top = tx[0] & 0xffff; }
        uint32_t kind = top == 22 && tx[2] == 32 ? 0 : top == 21 && tx[2] == 32 ? (tx[3] ? 1 : 2) : 9;
        if (sclass == 3) { if ((flags[v] & 2) && loc[v] == 0 && kind == 0 && nc == 4) out_ok = 1; continue; }   // Output: colour 0 as vec4 float
        if (sclass != 1 || (flags[v] & 1)) continue;   // not an input, or a built-in
        if (kind == 9 || nc < 1 || nc > 4 || !(flags[v] & 2)) { *why = SPV_FLATFS_TYPE; return 0; }
        if (nin == SPV_FLATFS_MAXIN) { *why = SPV_FLATFS_TYPE; return 0; }
        spv_flatfs_in *s = &in[nin++]; s->var = v; s->ty = ty; s->loc = loc[v]; s->comp = comp[v]; s->has_comp = (flags[v] & 4) != 0; s->kind = kind; s->n = nc; s->ninterp = 0;
        static const uint32_t dec[4] = {14, 13, 16, 17}; for (int b = 0; b < 4; b++) if (flags[v] & (8u << b)) s->interp[s->ninterp++] = dec[b];
    }
    if (!out_ok) { *why = SPV_FLATFS_TYPE; return 0; }
    // Ids: fixed ones, then one per (kind, components) type and Input pointer, then the inputs' variables, then the function's values
    enum { I_VOID = 1, I_FN, I_F32, I_V4, I_I32, I_U32, I_POUT, I_OUT, I_HALF, I_EPS, I_ZERO, I_MAIN, I_LABEL, I_BOOL, I_ONE, I_FIRST };
    uint32_t tyid[3][5] = {{0}}, ptid[3][5] = {{0}}, id = I_FIRST;
    tyid[0][1] = I_F32; tyid[0][4] = I_V4; tyid[1][1] = I_I32; tyid[2][1] = I_U32;
    for (uint32_t i = 0; i < nin; i++) { uint32_t k = in[i].kind, c = in[i].n; if (!tyid[k][c]) tyid[k][c] = id++; if (!ptid[k][c]) ptid[k][c] = id++; }
    uint32_t var0 = id; id += nin;
    size_t m = 0;
    #define FF_W(v) do { if (m >= cap) { *why = SPV_FLATFS_ROOM; return 0; } o[m++] = (v); } while (0)
    #define FF_OP(op, len) FF_W((uint32_t)(len) << 16 | (op))
    FF_W(0x07230203u); FF_W(w[1]); FF_W(0); size_t bound_at = m; FF_W(0); FF_W(0);
    FF_OP(17, 2); FF_W(1);   // OpCapability Shader
    FF_OP(14, 3); FF_W(0); FF_W(1);   // OpMemoryModel Logical GLSL450
    FF_OP(15, 5 + 1 + nin); FF_W(4); FF_W(I_MAIN); FF_W(0x6e69616du); FF_W(0); FF_W(I_OUT); for (uint32_t i = 0; i < nin; i++) FF_W(var0 + i);   // "main"
    FF_OP(16, 3); FF_W(I_MAIN); FF_W(7);   // OriginUpperLeft
    FF_OP(71, 4); FF_W(I_OUT); FF_W(30); FF_W(0);
    for (uint32_t i = 0; i < nin; i++) {
        FF_OP(71, 4); FF_W(var0 + i); FF_W(30); FF_W(in[i].loc);
        if (in[i].has_comp) { FF_OP(71, 4); FF_W(var0 + i); FF_W(31); FF_W(in[i].comp); }
        for (uint32_t b = 0; b < in[i].ninterp; b++) { FF_OP(71, 3); FF_W(var0 + i); FF_W(in[i].interp[b]); }
    }
    FF_OP(19, 2); FF_W(I_VOID); FF_OP(33, 3); FF_W(I_FN); FF_W(I_VOID); FF_OP(20, 2); FF_W(I_BOOL);
    FF_OP(22, 3); FF_W(I_F32); FF_W(32); FF_OP(23, 4); FF_W(I_V4); FF_W(I_F32); FF_W(4);
    FF_OP(21, 4); FF_W(I_I32); FF_W(32); FF_W(1); FF_OP(21, 4); FF_W(I_U32); FF_W(32); FF_W(0);
    static const uint32_t base[3] = {I_F32, I_I32, I_U32};
    for (uint32_t k = 0; k < 3; k++) for (uint32_t c = 2; c <= 4; c++) if (tyid[k][c] && !(k == 0 && c == 4)) { FF_OP(23, 4); FF_W(tyid[k][c]); FF_W(base[k]); FF_W(c); }
    FF_OP(32, 4); FF_W(I_POUT); FF_W(3); FF_W(I_V4);
    for (uint32_t k = 0; k < 3; k++) for (uint32_t c = 1; c <= 4; c++) if (ptid[k][c]) { FF_OP(32, 4); FF_W(ptid[k][c]); FF_W(1); FF_W(tyid[k][c]); }
    FF_OP(43, 4); FF_W(I_F32); FF_W(I_HALF); FF_W(0x3f000000u);   // 0.5
    FF_OP(43, 4); FF_W(I_F32); FF_W(I_EPS); FF_W(0x4640e6b7u);    // 12345.678
    FF_OP(43, 4); FF_W(I_F32); FF_W(I_ZERO); FF_W(0);
    FF_OP(43, 4); FF_W(I_F32); FF_W(I_ONE); FF_W(0x3f800000u);    // 1.0
    FF_OP(59, 4); FF_W(I_POUT); FF_W(I_OUT); FF_W(3);
    for (uint32_t i = 0; i < nin; i++) { FF_OP(59, 4); FF_W(ptid[in[i].kind][in[i].n]); FF_W(var0 + i); FF_W(1); }
    FF_OP(54, 5); FF_W(I_VOID); FF_W(I_MAIN); FF_W(0); FF_W(I_FN);
    FF_OP(248, 2); FF_W(I_LABEL);
    uint32_t acc = I_ZERO;
    for (uint32_t i = 0; i < nin; i++) {
        uint32_t k = in[i].kind, c = in[i].n, ld = id++;
        FF_OP(61, 4); FF_W(tyid[k][c]); FF_W(ld); FF_W(var0 + i);
        for (uint32_t j = 0; j < c; j++) {
            uint32_t s = ld;
            if (c > 1) { s = id++; FF_OP(81, 5); FF_W(base[k]); FF_W(s); FF_W(ld); FF_W(j); }
            if (k) { uint32_t f = id++; FF_OP(k == 1 ? 111 : 112, 4); FF_W(I_F32); FF_W(f); FF_W(s); s = f; }
            uint32_t a = id++; FF_OP(129, 5); FF_W(I_F32); FF_W(a); FF_W(acc); FF_W(s); acc = a;
        }
    }
    uint32_t t = id++, v = id++, vec = id++;   // a sum no compiler can prove never equal to the constant: the colour depends on every input, at no precision
    FF_OP(180, 5); FF_W(I_BOOL); FF_W(t); FF_W(acc); FF_W(I_EPS);   // OpFOrdEqual sum, 12345.678
    FF_OP(169, 6); FF_W(I_F32); FF_W(v); FF_W(t); FF_W(I_ONE); FF_W(I_HALF);   // OpSelect: 1.0 when equal (never seen), else 0.5
    FF_OP(80, 7); FF_W(I_V4); FF_W(vec); FF_W(v); FF_W(v); FF_W(v); FF_W(v);
    FF_OP(62, 3); FF_W(I_OUT); FF_W(vec);
    FF_OP(253, 1); FF_OP(56, 1);
    #undef FF_W
    #undef FF_OP
    o[bound_at] = id; *why = 0;
    return m;
}
