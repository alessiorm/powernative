// transform feedback for the Vulkan replay, the part with no Vulkan in it (vka_tf.h): the capture layout a vertex shader's control section declares, and the
// rewrite that makes a library module capture it. The library's modules carry no capture (entry flag DMSH_VK_F_TF only says the shader has one), so the replay adds it
// when a capturing draw first needs the module: no library has to be built again for it.
// The approach (VK_EXT_transform_feedback with XfbBuffer / XfbStride / Offset on the captured outputs) is the one nx2android's Vulkan backend uses, whose translator
// writes those decorations when it builds its library; here they are added to the finished module instead
#include "vka_tf.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// An NVN2 section (Switch 2, version 0xc9 at +4) has none of those fields: its capture, when it has one, is the range [u32 at +0xc4, u32 at +0xc8) of the section (empty for
// almost every shader): a record count (only 1 is known), then u16 bytes per vertex, a byte 0 and the component count, then one byte per component (0x20 + 4 x generic
// output + component), as many zeros and as many ones (their meaning is not known: anything else is a form not known), then padding. One buffer (buffer 0). Xenoblade
// Chronicles 3 - Nintendo Switch 2 Edition: its particle geometry shaders (172 bytes: output 0 xyz and outputs 1 to 10) and a post-process one (52 bytes). n = the bytes
// of the section that may be read (the caller's: the section's own length)
static int nvn2_layout(const uint8_t *c, size_t n, vka_tf_layout *out) {
    if (n < 0xd0) return 0;
    uint32_t a, e, nrec; memcpy(&a, c + 0xc4, 4); memcpy(&e, c + 0xc8, 4);
    if (a == e) return 0;
    if (a < 0xd0 || a > e || e > n || e - a < 8) return -1;
    memcpy(&nrec, c + a, 4);
    uint16_t stride; memcpy(&stride, c + a + 4, 2);
    unsigned x = c[a + 6], nc = c[a + 7];
    if (nrec != 1 || x || nc < 1 || nc > 128 || a + 8 + 3 * (size_t)nc > e) return -1;
    const uint8_t *v = c + a + 8, *z = v + nc, *one = z + nc;
    unsigned no = 0; uint32_t seen = 0;   // seen: the generic outputs already taken (each once, its components from x on, in a row)
    for (unsigned i = 0; i < nc; i++) {
        if (z[i] != 0 || one[i] != 1 || v[i] < 0x20 || v[i] >= 0xa0) return -1;
        unsigned g = (v[i] - 0x20u) >> 2, k = (v[i] - 0x20u) & 3;
        if (no && out->loc[0][no - 1] == g) {   // the next component of the output being read
            if (k != out->comp[0][no - 1]) return -1;
            out->comp[0][no - 1]++;
            continue;
        }
        if (k || (seen >> g & 1) || no == VKA_TF_OUTS) return -1;
        seen |= 1u << g; out->loc[0][no] = (uint8_t)g; out->comp[0][no++] = 1;
    }
    if (stride != 4 * nc) return -1;
    out->stride[0] = stride; out->n[0] = (uint8_t)no;
    return 1;
}
int vka_tf_layout_read(const uint8_t *c, size_t n, vka_tf_layout *out) {
    memset(out, 0, sizeof *out);
    if (!c || n < 8) return 0;
    uint32_t magic, ver; memcpy(&magic, c, 4); memcpy(&ver, c + 4, 4);
    if (magic == 0x98761234u && ver == 0xc9) { int r = nvn2_layout(c, n, out); if (r <= 0) memset(out, 0, sizeof *out); return r; }
    if (n < 0x6ec) return 0;
    memcpy(out->stride, c + 0x6dc, 8);
    if (!(out->stride[0] | out->stride[1] | out->stride[2] | out->stride[3])) return 0;
    for (int b = 0; b < 4; b++) {
        if (!out->stride[b]) continue;
        unsigned cnt = c[0x6e8 + b], sum = 0;
        if (cnt < 1 || cnt > VKA_TF_OUTS) return -1;
        for (unsigned i = 0; i < cnt; i++) {
            unsigned loc = c[0xdc + 0x80 * b + i], sz = c[0x4dc + 0x80 * b + i];
            if (loc < 0x20 || loc >= 0x40 || sz < 1 || sz > 4) return -1;   // generic outputs only, one to four components
            out->loc[b][i] = (uint8_t)(loc - 0x20); out->comp[b][i] = (uint8_t)sz; sum += sz;
        }
        if (out->stride[b] != 4 * sum) return -1;
        out->n[b] = (uint8_t)cnt;
    }
    return 1;
}

enum { Op_ConstantNull = 46, Op_EntryPoint = 15, Op_Capability = 17, Op_TypeFloat = 22, Op_TypeVector = 23, Op_TypePointer = 32, Op_Function = 54, Op_FunctionEnd = 56, Op_Variable = 59,
       Op_Load = 61, Op_Store = 62, Op_ExecutionMode = 16, Op_EmitVertex = 218, Op_EmitStreamVertex = 220, Op_Decorate = 71, Op_MemberDecorate = 72, Op_VectorShuffle = 79, Op_CompositeExtract = 81, Op_Return = 253,
       Dec_Location = 30, Dec_Offset = 35, Dec_XfbBuffer = 36, Dec_XfbStride = 37, SC_Output = 3 };
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); free(loc); free(o); return NULL; } while (0)
#define INS(op, n) (((uint32_t)(n) << 16) | (uint32_t)(op))
// The rewrite of a vertex module (vka_spv_xfb) or of a geometry module (vka_spv_xfb_gs): a geometry shader's captured outputs are written when it emits a vertex, so its
// copies are stored before each OpEmitVertex of its entry function (a stream emit, or an emit in another function, is refused), and an output it captures whole (a float
// vec4 at its location, all four components) is decorated where it is, with no copy: a geometry stage has fewer output components to spare (64 is all Vulkan promises).
// A captured location the geometry shader does not write is refused, not captured as zeros. max_total: the device's maxGeometryTotalOutputComponents (0: not checked),
// against OutputVertices x the components of its outputs after the rewrite (generic ones as vec4, plus 8 for the built-ins)
static uint32_t *spv_xfb(const uint32_t *w, size_t nw, const vka_tf_layout *L, uint32_t max_loc, uint32_t max_total, int want_gs, size_t *out_nw, char *err, size_t errn) {
    uint8_t *loc = NULL; uint32_t *o = NULL;   // loc[id]: 1 + the Location an id is decorated with; bit 7: a pointer to an Output float vec4
    if (errn) err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) FAIL("not a SPIR-V module");
    uint32_t bound = w[3], main_id = 0, tfloat = 0, tvec[5] = {0}, src[32] = {0}, used = 0, nret = 0, nout = 0, nemit = 0, outv = 0, model = want_gs ? 3 : 0;
    size_t ep = 0, types = 0, funcs = 0;
    if (bound < 1 || bound > (1u << 22)) FAIL("id bound %u", bound);
    if (!(loc = calloc(bound, 1))) FAIL("no memory");
    if (max_loc > 32) max_loc = 32;
    for (size_t i = 5, in_main = 0; i < nw;) {
        uint32_t op = w[i] & 0xffff, n = w[i] >> 16;
        if (!n || i + n > nw) FAIL("a cut instruction at word %zu", i);
        if (!types && !funcs && op >= 19 && op <= 39) types = i;   // the first type: annotations end here
        switch (op) {
        case Op_Capability: if (n >= 2 && w[i + 1] == 53) FAIL("the module already has the TransformFeedback capability"); break;
        case Op_EntryPoint: if (n >= 4 && w[i + 1] == model && !ep) { ep = i; main_id = w[i + 2]; } break;   // execution model Vertex (or Geometry)
        case Op_ExecutionMode: if (n >= 4 && w[i + 2] == 26) outv = w[i + 3]; break;   // OutputVertices
        case Op_Decorate: if (n >= 4 && w[i + 2] == Dec_Location && w[i + 1] < bound && w[i + 3] < 32) loc[w[i + 1]] = (uint8_t)(w[i + 3] + 1); break;
        case Op_MemberDecorate: if (n >= 5 && w[i + 3] == Dec_Location) FAIL("an interface block with member locations"); break;
        case Op_TypeFloat: if (n >= 3 && w[i + 2] == 32) tfloat = w[i + 1]; break;
        case Op_TypeVector: if (n >= 4 && tfloat && w[i + 2] == tfloat && w[i + 3] >= 2 && w[i + 3] <= 4) tvec[w[i + 3]] = w[i + 1]; break;
        case Op_TypePointer: if (n >= 4 && w[i + 2] == SC_Output && tvec[4] && w[i + 3] == tvec[4] && w[i + 1] < bound) loc[w[i + 1]] |= 0x80; break;
        case Op_Variable:
            if (n >= 4 && !funcs && w[i + 3] == SC_Output && w[i + 2] < bound && w[i + 1] < bound && (loc[w[i + 2]] & 0x7f)) {
                unsigned l = (loc[w[i + 2]] & 0x7fu) - 1; used |= 1u << l;
                if (loc[w[i + 1]] & 0x80) src[l] = w[i + 2];
            }
            break;
        case Op_Function: if (!funcs) funcs = i; in_main = n >= 5 && w[i + 2] == main_id; break;
        case Op_FunctionEnd: in_main = 0; break;
        case Op_Return: if (in_main) nret++; break;
        case Op_EmitVertex: if (want_gs && !in_main) FAIL("a vertex emitted outside the entry function"); nemit++; break;
        case Op_EmitStreamVertex: if (want_gs) FAIL("a vertex emitted to a stream (only stream 0 is captured)"); break;
        default: break;
        }
        i += n;
    }
    if (!ep || !main_id) FAIL(want_gs ? "no geometry entry point" : "no vertex entry point");
    if (!types || !funcs || types > funcs || ep > types || !nret) FAIL("a module layout this does not know");
    if (want_gs && !nemit) FAIL("a geometry shader that emits no vertex");
    for (int b = 0; b < 4; b++) nout += L->stride[b] ? L->n[b] : 0;
    if (!nout || nout > 4 * VKA_TF_OUTS) FAIL("nothing to capture");
    for (int b = 0; b < 4; b++) for (unsigned k = 0; L->stride[b] && k < L->n[b]; k++) {
        unsigned l = L->loc[b][k], c = L->comp[b][k];
        if (l >= 32 || c < 1 || c > 4) FAIL("a captured output of location %u, %u components", l, c);
        if ((used >> l & 1) && !src[l]) FAIL("the output at location %u is not a float vec4", l);
        if (want_gs && !(used >> l & 1)) FAIL("the captured output at location %u is not written by the geometry shader", l);
    }
    // Every new id, then the words: the capability, the entry point with the new variables in its interface and the Xfb execution mode after it, the new decorations
    // where the annotations end, the new types and variables before the first function, the stores before each return of the entry point (each emit of a geometry one)
    struct { uint32_t var, type, null, l, n, src, buf, off, inplace; } v[4 * VKA_TF_OUTS];
    uint32_t id = bound, mk_float = 0, mk_vec[5] = {0}, ptr[5] = {0}, nv = 0, nnew = 0, inpl = 0;
    if (!tfloat) { tfloat = id++; mk_float = 1; }
    for (int b = 0; b < 4; b++) for (unsigned k = 0, off = 0; L->stride[b] && k < L->n[b]; k++) {
        unsigned l = L->loc[b][k], c = L->comp[b][k], free_loc = 0;
        if (want_gs && c == 4 && src[l] && !(inpl >> l & 1)) {   // captured whole: the output itself, decorated
            inpl |= 1u << l;
            v[nv] = (typeof(v[0])){.var = src[l], .type = tvec[4], .l = l, .n = 4, .buf = (uint32_t)b, .off = off, .inplace = 1};
            nv++; off += 16; continue;
        }
        while (free_loc < max_loc && (used >> free_loc & 1)) free_loc++;
        if (free_loc >= max_loc) FAIL("no free output location below %u for the captured outputs", max_loc);
        used |= 1u << free_loc;
        if (c > 1 && !tvec[c]) { tvec[c] = id++; mk_vec[c] = 1; }
        if (src[l] && !tvec[4]) FAIL("no float vec4 type");
        if (!ptr[c]) ptr[c] = id++;
        v[nv] = (typeof(v[0])){.var = id++, .type = c > 1 ? tvec[c] : tfloat, .l = free_loc, .n = c, .src = src[l], .buf = (uint32_t)b, .off = off};
        if (!src[l]) v[nv].null = id++;
        nv++; nnew++; off += 4 * c;
    }
    if (want_gs && max_total && outv && (uint64_t)outv * (4u * (uint32_t)__builtin_popcount(used) + 8u) > max_total)
        FAIL("%u vertices of %u output components each are past the device's %u geometry output components", outv, 4u * (uint32_t)__builtin_popcount(used) + 8u, max_total);
    size_t nins = want_gs ? nemit : nret;
    size_t cap = nw + 64 + (size_t)nv * (1 + 16 + 12 + nins * 16), on = 0;
    if (!(o = malloc(cap * 4))) FAIL("no memory");
    memcpy(o, w, 5 * 4); on = 5;
    o[on++] = INS(Op_Capability, 2); o[on++] = 53;
    memcpy(o + on, w + 5, (ep - 5) * 4); on += ep - 5;
    uint32_t epn = w[ep] >> 16;
    if (epn + nnew > 0xffff) FAIL("the entry point's interface is full");
    o[on++] = INS(Op_EntryPoint, epn + nnew); memcpy(o + on, w + ep + 1, (epn - 1) * 4); on += epn - 1;
    for (uint32_t i = 0; i < nv; i++) if (!v[i].inplace) o[on++] = v[i].var;
    o[on++] = INS(Op_ExecutionMode, 3); o[on++] = main_id; o[on++] = 11;   // OpExecutionMode Xfb
    memcpy(o + on, w + ep + epn, (types - ep - epn) * 4); on += types - ep - epn;
    for (uint32_t i = 0; i < nv; i++) {
        const uint32_t d[4][2] = {{Dec_Location, v[i].l}, {Dec_XfbBuffer, v[i].buf}, {Dec_XfbStride, L->stride[v[i].buf]}, {Dec_Offset, v[i].off}};
        for (int k = v[i].inplace ? 1 : 0; k < 4; k++) { o[on++] = INS(Op_Decorate, 4); o[on++] = v[i].var; o[on++] = d[k][0]; o[on++] = d[k][1]; }
    }
    memcpy(o + on, w + types, (funcs - types) * 4); on += funcs - types;
    if (mk_float) { o[on++] = INS(Op_TypeFloat, 3); o[on++] = tfloat; o[on++] = 32; }
    for (uint32_t c = 2; c <= 4; c++) if (mk_vec[c]) { o[on++] = INS(Op_TypeVector, 4); o[on++] = tvec[c]; o[on++] = tfloat; o[on++] = c; }
    for (uint32_t c = 1; c <= 4; c++) if (ptr[c]) { o[on++] = INS(Op_TypePointer, 4); o[on++] = ptr[c]; o[on++] = SC_Output; o[on++] = c > 1 ? tvec[c] : tfloat; }
    for (uint32_t i = 0; i < nv; i++) {
        if (v[i].inplace) continue;
        o[on++] = INS(Op_Variable, 4); o[on++] = ptr[v[i].n]; o[on++] = v[i].var; o[on++] = SC_Output;
        if (v[i].null) { o[on++] = INS(Op_ConstantNull, 3); o[on++] = v[i].type; o[on++] = v[i].null; }
    }
    const uint32_t at = want_gs ? Op_EmitVertex : Op_Return;
    for (size_t i = funcs, in_main = 0; i < nw;) {
        uint32_t op = w[i] & 0xffff, n = w[i] >> 16;
        if (op == Op_Function) in_main = n >= 5 && w[i + 2] == main_id;
        else if (op == Op_FunctionEnd) in_main = 0;
        else if (op == at && in_main) for (uint32_t k = 0; k < nv; k++) {
            if (v[k].inplace) continue;
            uint32_t val = v[k].null;
            if (v[k].src) {
                uint32_t t = id++; o[on++] = INS(Op_Load, 4); o[on++] = tvec[4]; o[on++] = t; o[on++] = v[k].src; val = t;
                if (v[k].n == 1) { val = id++; o[on++] = INS(Op_CompositeExtract, 5); o[on++] = tfloat; o[on++] = val; o[on++] = t; o[on++] = 0; }
                else if (v[k].n < 4) { val = id++; o[on++] = INS(Op_VectorShuffle, 5 + v[k].n); o[on++] = v[k].type; o[on++] = val; o[on++] = t; o[on++] = t;
                                       for (uint32_t c = 0; c < v[k].n; c++) o[on++] = c; }
            }
            o[on++] = INS(Op_Store, 3); o[on++] = v[k].var; o[on++] = val;
        }
        memcpy(o + on, w + i, n * 4); on += n; i += n;
    }
    if (on > cap) FAIL("internal: %zu words in room for %zu", on, cap);   // (the room is counted above: never)
    o[3] = id; *out_nw = on;
    free(loc);
    return o;
}
uint32_t *vka_spv_xfb(const uint32_t *w, size_t nw, const vka_tf_layout *L, uint32_t max_loc, size_t *out_nw, char *err, size_t errn) {
    return spv_xfb(w, nw, L, max_loc, 0, 0, out_nw, err, errn);
}
uint32_t *vka_spv_xfb_gs(const uint32_t *w, size_t nw, const vka_tf_layout *L, uint32_t max_loc, uint32_t max_total, size_t *out_nw, char *err, size_t errn) {
    return spv_xfb(w, nw, L, max_loc, max_total, 1, out_nw, err, errn);
}

// ---------- Geometry captures' staging and copy back (vka_tf.h) ----------
int vka_tf_gs_run_check(uint64_t rel, uint64_t len, uint64_t size, uint64_t off) {
    if (!len) return 1;
    if ((off & 3) || (rel & 3)) return 2;
    if ((len & 3) && rel + len < size) return 3;   // (only the bound range's last run may end inside a word: the copy stops at whole words)
    return 0;
}
int vka_tf_gs_window(uint64_t off, uint64_t len, uint64_t align, uint64_t max_range, uint64_t *bind_off, uint64_t *bind_len, uint64_t *word) {
    if (!align) align = 1;
    uint64_t o = off - off % align, n = off - o + len;
    if (!len || n > max_range) return 0;
    *bind_off = o; *bind_len = n; *word = (off - o) / 4;
    return 1;
}
int vka_tf_gs_part(uint64_t len, uint32_t max_groups, uint32_t i, uint64_t *first, uint64_t *bytes) {
    uint64_t per = (uint64_t)(max_groups ? max_groups : 1) * 64 * 4, at = (uint64_t)i * per;
    if (at >= len) return 0;
    *first = at; *bytes = len - at < per ? len - at : per;
    return 1;
}
int vka_tf_gs_budget_ok(uint64_t held, uint64_t need, uint64_t budget) { return need <= budget && held <= budget - need; }
uint64_t vka_tf_gs_stamp(uint64_t old, uint64_t fence) { return fence > old ? fence : old; }
int vka_tf_gs_done(uint64_t fence, uint64_t done) { return fence && done >= fence; }
uint64_t vka_tf_gs_retire_fence(int used, uint64_t slot_fence) { return used ? 0 : slot_fence; }
int vka_tf_gs_on(int key, int spv) { return key && spv; }
int vka_tf_gs_evict_pick(const vka_tf_gs_age *s, int n, uint64_t done, uint64_t frame, uint64_t idle) {
    int best = -1;
    for (int i = 0; i < n; i++) {
        if (s[i].open || s[i].used || !vka_tf_gs_done(s[i].fence, done) || frame < s[i].last_frame || frame - s[i].last_frame < idle) continue;
        if (best < 0 || s[i].last_frame < s[best].last_frame) best = i;
    }
    return best;
}
uint64_t vka_tf_gs_copy_ref(const uint32_t *src, uint32_t *dst, uint32_t count, uint32_t size, uint64_t base, uint64_t len) {
    uint64_t n = (count < size ? count : size) & ~3u, k = 0;
    for (uint64_t i = 0; 4 * i < len; i++) { uint64_t b = base + 4 * i; if (b >= n) continue; dst[i] = src[b >> 2]; k++; }   // (one invocation per word, as the shader)
    return k;
}
