// The translator's float atomic adds to one fixed word are summed across the subgroup first, so one invocation of each subgroup makes the add. Ported from
// enjoyerofslop/droidnative commit 6bbfcc20 (dm/android/spv_fsum.h). NVN's RED.F32 / ATOM's float add is a compare-and-swap loop on the word
// (InstEmitMemory.EmitAtomicAddF32: load, add, CAS, again while another invocation changed the word in between), as SPIR-V has no float atomic add without an
// extension. Invocations that add to the same word at once retry each other's CAS: a subgroup of 64 makes up to 64 rounds of a load and an atomic each, and the
// subgroups of a dispatch compete again. Ocarina of Time's scene analysis sums luminance into four words this way (6e28359aa3558f61) and its probe filter into four
// more (1bba09ec4bc8ff67). Here a loop whose word is a constant element of a global buffer, and whose result is not used after it (a RED), gets the subgroup's sum of
// the values (OpGroupNonUniformFAdd Reduce over the invocations that reach it) and runs in the one invocation OpGroupNonUniformElect picks: the same total, in another
// order of adds, as a float atomic add already is. The elected invocations of a dispatch's subgroups still compete, so the word is read once before the loop and each
// retry starts from the value its compare-and-swap found, instead of a load of its own. A loop of another form, a word at a computed element, or a result used later is
// left as it is. Run after single_lane (vka_shader.c prep_words). Self-contained (no libc).
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { SPV_FSUM_FORM = 1, SPV_FSUM_ROOM = 2 };   // why a module was left: none of its float add loops in the form; out too small
#define SPV_FSUM_MAX 32   // loops rewritten at most in one module
#define SPV_FSUM_CLONES 24   // instructions of a computed word index copied before the loop at most
#define SPV_FSUM_EXTRA(nl) (26 + (size_t)(nl) * (48 + 6 * SPV_FSUM_CLONES + 20))   // words a rewrite adds at most for nl loops: two capabilities, a constant, a pointer type, and each loop's load, sum,
                                                    // elect, merge, block, local, its first read and stores

typedef struct { size_t pre, head, mlab, add, cas, ld, fb; uint32_t m, m2, var, lty, src, bc, t, v, fty, sum, el, vpos, ve, c, e0;
                 int ncl; uint32_t dq, clo[SPV_FSUM_CLONES], cln[SPV_FSUM_CLONES], cla[SPV_FSUM_CLONES], ae, nae, run, sel; } spv_fsum_loop;
// A word at a computed index (dq != 0; our host binds storage buffers 64-byte aligned, so the translator computes (address - (c0 base & -64)) >> 2): the index's
// computation is copied before the loop (clo: its instructions in order, cln: their copies, cla: a load of a once-stored local, which stands for that value), and the
// subgroup sum is taken only when OpGroupNonUniformAllEqual (ae) says every invocation there reaches the same word; else every invocation runs its own loop with its own
// value as before (run: elected or not all equal; sel: the sum or the own value)   // pre: the preheader's OpBranch; head: the header's OpLoopMerge;
// mlab: the merge's OpLabel; add: the OpFAdd, vpos its value's word (3 or 4); the value: a load (type lty) of the local var the loop doesn't store, or the id src from before
// the loop, through an OpBitcast to float in the loop where bc; fty: the float type; t, v: the preheader's load and bitcast; ld: the loop's load of the word, which then
// reads the local ve instead (0: kept), the word read once in the preheader (chain c, load e0) and each compare-and-swap's result stored there; fb: where its function's
// first block starts (the local is declared there)

// Whether the module may have such loops: a compare-and-swap and a loop
static int spv_fsum_wanted(const uint32_t *w, size_t n) {
    if (n < 5 || w[0] != 0x07230203) return 0;
    int cas = 0, loop = 0;
    for (size_t i = 5; i < n; ) { uint32_t len = w[i] >> 16, op = w[i] & 0xffff; if (!len || i + len > n) return 0;
        if (op == 230) cas = 1; if (op == 246) loop = 1; i += len; }
    return cas && loop;
}

static uint32_t spv_fsum_map(const spv_fsum_loop *l, uint32_t id) { for (int c = 0; c < l->ncl; c++) if (l->clo[c] == id) return l->cln[c]; return id; }
// Whether index id of the word's chain can be computed before the loop at lm..mlab (gfn: the first function, fs: this one): constants and values from before the loop as
// they are; loads of locals the loop doesn't store, of a local it stores once (that value's computation), of constant chains on uniform blocks (not BufferBlock, which the
// loop may change); integer add, sub, mul, shifts, bitwise operations, conversions and bitcasts. Appends the instructions to copy, operands first, to l->clo
static int spv_fsum_hoist(const uint32_t *w, const uint32_t *def, const uint32_t *stv, const uint32_t *cls, const uint8_t *bblk, uint32_t bound, size_t gfn, size_t fs,
                          size_t lm, size_t mlab, spv_fsum_loop *l, uint32_t id, int depth) {
    if (id >= bound || depth > 12) return 0;
    if (cls[id] == 0x100) return 1;   // a constant
    size_t d = def[id]; if (!d) return 0;
    if (d < lm && (d < gfn || d > fs)) return 1;   // defined before the loop: global, or earlier in its function
    for (int k = 0; k < l->ncl; k++) if (l->clo[k] == id) return 1;
    if (l->ncl == SPV_FSUM_CLONES) return 0;
    uint32_t op = w[d] & 0xffff, len = w[d] >> 16;
    if (op == 61 && len >= 4) {
        uint32_t ptr = w[d + 3];
        if (ptr < bound && cls[ptr] == 7 + 1) {   // a local
            int st = 0; for (size_t j = lm; j < mlab; j += w[j] >> 16) if ((w[j] & 0xffff) == 62 && w[j + 1] == ptr) st = 1;
            if (!st) { l->cla[l->ncl] = 0; l->clo[l->ncl++] = id; return 1; }
            uint32_t v = stv[ptr]; if (!v || v == ~0u) return 0;
            if (!spv_fsum_hoist(w, def, stv, cls, bblk, bound, gfn, fs, lm, mlab, l, v, depth + 1) || l->ncl == SPV_FSUM_CLONES) return 0;
            l->cla[l->ncl] = v; l->clo[l->ncl++] = id; return 1;
        }
        if (ptr < bound && def[ptr] && (w[def[ptr]] & 0xffff) == 65) {   // a constant chain on a uniform block
            const uint32_t *ac = w + def[ptr]; uint32_t acl = ac[0] >> 16, base = ac[3];
            if (acl < 4 || base >= bound || (cls[base] != 2 + 1 && cls[base] != 9 + 1) || !def[base]) return 0;
            uint32_t pt = w[def[base] + 1]; if (pt >= bound || !def[pt] || (w[def[pt]] & 0xffff) != 32) return 0;
            uint32_t st = w[def[pt] + 3]; if (st < bound && bblk[st]) return 0;
            for (uint32_t q = 4; q < acl; q++) if (ac[q] >= bound || cls[ac[q]] != 0x100) return 0;
            int have = 0; for (int k = 0; k < l->ncl; k++) if (l->clo[k] == ptr) have = 1;
            if (!have) { if (l->ncl + 2 > SPV_FSUM_CLONES) return 0; l->cla[l->ncl] = 0; l->clo[l->ncl++] = ptr; }
            l->cla[l->ncl] = 0; l->clo[l->ncl++] = id; return 1;
        }
        return 0;
    }
    if (!(op == 124 || op == 128 || op == 130 || op == 132 || op == 113 || op == 114 || (op >= 194 && op <= 199)) || len < 4) return 0;
    for (uint32_t q = 3; q < len; q++) if (!spv_fsum_hoist(w, def, stv, cls, bblk, bound, gfn, fs, lm, mlab, l, w[d + q], depth + 1)) return 0;
    if (l->ncl == SPV_FSUM_CLONES) return 0;
    l->cla[l->ncl] = 0; l->clo[l->ncl++] = id; return 1;
}

// The module rewritten into o (cap words) -> its length; 0 when nothing is done (*why says why: 0 none of the loops found, else SPV_FSUM_*). sc: 4 * bound words of scratch
static size_t spv_fsum(const uint32_t *w, size_t n, uint32_t *sc, uint32_t *o, size_t cap, int *why) {
    *why = 0;
    if (n < 5 || w[0] != 0x07230203 || w[1] < 0x10300) return 0;   // the group operations need SPIR-V 1.3
    uint32_t bound = w[3], *def = sc, *stv = sc + bound, *cls = sc + 2 * (size_t)bound;   // def: each result's word; stv: a Function variable's one store's value (~0: more);
    uint8_t *bblk = (uint8_t *)(sc + 3 * (size_t)bound);                                      // cls: a variable's storage class + 1, a constant's +0x100; bblk: BufferBlock types
    for (size_t i = 0; i < 4 * (size_t)bound; i++) sc[i] = 0;
    size_t i_fn = 0, i_cap = 0; uint32_t uty = 0, bty = 0, c3 = 0; int has61 = 0, has62 = 0, has63 = 0;
    for (size_t i = 5; i < n; ) { uint32_t len = w[i] >> 16, op = w[i] & 0xffff; const uint32_t *x = w + i; if (!len || i + len > n) return 0;
        if (op == 17 && len == 2) { if (!i_cap) i_cap = i; if (x[1] == 61) has61 = 1; if (x[1] == 62) has62 = 1; if (x[1] == 63) has63 = 1; }
        if (op == 71 && len == 3 && x[2] == 3 && x[1] < bound) bblk[x[1]] = 1;   // OpDecorate BufferBlock
        if (op == 54 && !i_fn) i_fn = i;
        if (op == 21 && len == 4 && x[2] == 32 && x[3] == 0 && !uty) uty = x[1];
        if (op == 20 && len == 2 && !bty) bty = x[1];
        if (op >= 19 && op <= 39 && len >= 2 && x[1] < bound) def[x[1]] = (uint32_t)i;
        else if (len >= 3 && x[2] < bound && ((op >= 41 && op <= 46) || op == 54 || op == 55 || op == 57 || op == 59 || op == 61 || op == 65 || op == 66 || (op >= 77 && op <= 83) ||
                 (op >= 109 && op <= 202) || (op >= 227 && op <= 242) || op == 245 || (op >= 333 && op <= 366))) def[x[2]] = (uint32_t)i;   // the instructions with a result type and id
        if (op == 59 && len >= 4 && x[2] < bound) cls[x[2]] = x[3] + 1;
        if (op == 43 && len == 4 && x[2] < bound) cls[x[2]] = 0x100;
        if (op == 43 && len == 4 && x[1] == uty && uty && x[3] == 3 && !c3) c3 = x[2];
        if (op == 62 && len >= 3 && x[1] < bound) stv[x[1]] = stv[x[1]] ? ~0u : x[2];
        i += len; }
    if (!i_fn || !uty || !bty || !i_cap) return 0;
    #define FS_OP(id) ((id) < bound && def[id] ? w[def[id]] & 0xffff : 0)
    spv_fsum_loop L[SPV_FSUM_MAX]; int nl = 0, seen = 0;
    for (size_t i = i_fn; i < n; i += w[i] >> 16) {
        if ((w[i] & 0xffff) != 230 || (w[i] >> 16) != 9) continue;   // OpAtomicCompareExchange type result pointer scope eq neq value comparator
        seen = 1;
        if (nl == SPV_FSUM_MAX) break;
        const uint32_t *x = w + i;
        // the loop around it: the nearest OpLoopMerge before, no other loop between, its merge label after
        size_t lm = 0; for (size_t j = i_fn; j < i; j += w[j] >> 16) { uint32_t op = w[j] & 0xffff; if (op == 54) lm = 0; if (op == 246) lm = j; }   // in this function
        if (!lm || (w[lm - 2] & 0xffff) != 248) continue;
        uint32_t m = w[lm + 1];
        size_t mlab = 0; for (size_t j = i; j < n && !mlab; j += w[j] >> 16) { uint32_t op = w[j] & 0xffff; if (op == 246 || op == 56) break; if (op == 248 && w[j + 1] == m) mlab = j; }
        if (!mlab) continue;
        // the word: a chain on a global variable with constant indices
        uint32_t p = x[3]; if (FS_OP(p) != 65) continue;
        const uint32_t *ac = w + def[p]; uint32_t acl = ac[0] >> 16; int ok = acl >= 5 && ac[3] < bound && cls[ac[3]] && def[ac[3]] < i_fn;
        spv_fsum_loop *lw = &L[nl]; lw->ncl = 0; lw->dq = 0;   // constant indices, or one computed index whose computation can come before the loop
        { size_t fs0 = 0; for (size_t j = i_fn; j < lm; j += w[j] >> 16) if ((w[j] & 0xffff) == 54) fs0 = j;
          for (uint32_t q = 4; q < acl && ok; q++) {
              if (ac[q] < bound && cls[ac[q]] == 0x100) continue;
              if (lw->dq || !spv_fsum_hoist(w, def, stv, cls, bblk, bound, i_fn, fs0, lm, mlab, lw, ac[q], 0)) ok = 0;
              else lw->dq = ac[q]; } }
        if (!ok) continue;
        // the new value: an OpFAdd of the old word and the value, through bitcasts and once-stored locals
        #define FS_ROOT(v0, out) do { uint32_t v_ = (v0); for (int k_ = 0; k_ < 8 && v_ < bound; k_++) { uint32_t o_ = FS_OP(v_); \
            if (o_ == 124) { v_ = w[def[v_] + 3]; continue; } \
            if (o_ == 61 && w[def[v_] + 3] < bound && cls[w[def[v_] + 3]] == 7 + 1 && stv[w[def[v_] + 3]] && stv[w[def[v_] + 3]] != ~0u) { v_ = stv[w[def[v_] + 3]]; continue; } break; } (out) = v_; } while (0)
        uint32_t nv, old; FS_ROOT(x[7], nv); FS_ROOT(x[8], old);
        if (FS_OP(nv) != 129) continue;
        size_t add = def[nv]; if (add < lm || add > i) continue;
        uint32_t a = w[add + 3], b = w[add + 4], ra, rb; FS_ROOT(a, ra); FS_ROOT(b, rb);
        uint32_t val, vpos; if (ra == old && rb != old) { val = b; vpos = 4; } else if (rb == old && ra != old) { val = a; vpos = 3; } else continue;
        spv_fsum_loop *l = &L[nl]; l->head = lm; l->mlab = mlab; l->add = add; l->cas = i; l->m = m; l->fty = w[add + 1]; l->vpos = vpos;
        // the value: an id from before the loop, or a load of a local the loop doesn't store, either through a bitcast in the loop
        l->var = 0; l->bc = 0; l->src = val;
        if (def[val] > lm && FS_OP(val) == 124) { l->bc = 1; l->src = w[def[val] + 3]; }
        if (def[l->src] > lm) {
            uint32_t ld = l->src;
            if (FS_OP(ld) != 61 || w[def[ld] + 3] >= bound || cls[w[def[ld] + 3]] != 7 + 1) continue;
            uint32_t var = w[def[ld] + 3]; int st = 0;
            for (size_t j = lm; j < mlab; j += w[j] >> 16) if ((w[j] & 0xffff) == 62 && w[j + 1] == var) st = 1;
            if (st) continue;
            l->var = var; l->lty = w[def[ld] + 1]; }
        // the result: neither the CAS's result nor the locals it and the old word went through are read after the loop (a RED: the value before the add is unused)
        uint32_t res = x[2], vres = 0, vold = 0;
        for (size_t j = i; j < mlab; j += w[j] >> 16) if ((w[j] & 0xffff) == 62 && w[j + 2] == res) vres = w[j + 1];
        { uint32_t v = x[8]; for (int k = 0; k < 8 && v < bound; k++) { uint32_t op = FS_OP(v); if (op == 124) { v = w[def[v] + 3]; continue; } if (op == 61) vold = w[def[v] + 3]; break; } }
        int used = 0;
        for (size_t j = i_fn; j < n && !used; j += w[j] >> 16) { if (j >= lm && j < mlab) continue;
            uint32_t len = w[j] >> 16, op = w[j] & 0xffff;
            for (uint32_t q = 1; q < len; q++) if (w[j + q] == res || (vres && op == 61 && q == 3 && w[j + q] == vres) || (vold && op == 61 && q == 3 && w[j + q] == vold)) used = 1; }
        if (used) continue;
        // the preheader: the block laid out just before the header, ending in OpBranch to it; the merge: no OpPhi, no branch to it from outside the loop
        if ((w[lm - 4] & 0xffff) != 249 || (w[lm - 4] >> 16) != 2 || w[lm - 3] != w[lm - 1]) continue;
        l->pre = lm - 4;
        if ((w[mlab + 2] & 0xffff) == 245) continue;
        int out = 0;
        for (size_t j = i_fn; j < n && !out; j += w[j] >> 16) { if (j >= lm && j < mlab) continue; uint32_t op = w[j] & 0xffff, len = w[j] >> 16;
            if ((op == 249 && w[j + 1] == m) || (op == 250 && (w[j + 2] == m || w[j + 3] == m))) out = 1;
            if (op == 251 && len >= 3) { if (w[j + 2] == m) out = 1; for (uint32_t q = 4; q < len; q += 2) if (w[j + q] == m) out = 1; } }   // OpSwitch selector default (literal label)...
        if (out) continue;
        { int dup = 0; for (int k = 0; k < nl; k++) if (L[k].head == lm) dup = 1; if (dup) continue; }   // one CAS a loop
        // the loop's load of the word (the old value's root): through a chain on the same variable with the same indices, so the word can be read once before the loop
        // and each retry start from the value its compare-and-swap found, instead of a load of its own
        l->ld = 0; l->fb = 0;
        if (!l->dq && FS_OP(old) == 61 && def[old] > lm && def[old] < i && w[def[old] + 1] == x[1] && FS_OP(w[def[old] + 3]) == 65) {   // (a computed word: its chain may need the loop's values)
            const uint32_t *lc = w + def[w[def[old] + 3]]; int same = (lc[0] >> 16) == acl && lc[1] == ac[1];
            for (uint32_t q = 3; q < acl && same; q++) same = lc[q] == ac[q];
            size_t fs = 0; for (size_t j = i_fn; j < lm; j += w[j] >> 16) if ((w[j] & 0xffff) == 54) fs = j;
            size_t fb = 0; for (size_t j = fs; j < lm && !fb; j += w[j] >> 16) if ((w[j] & 0xffff) == 248) fb = j;
            if (same && fb) { l->ld = def[old]; l->fb = fb; } }
        nl++;
    }
    if (!nl) { *why = seen ? SPV_FSUM_FORM : 0; return 0; }
    if (cap < n + SPV_FSUM_EXTRA(nl)) { *why = SPV_FSUM_ROOM; return 0; }
    uint32_t nb_ = bound;
    if (!c3) c3 = nb_++;
    for (int k = 0; k < nl; k++) { L[k].m2 = nb_++; L[k].sum = nb_++; L[k].el = nb_++; L[k].t = L[k].var ? nb_++ : L[k].src; L[k].v = L[k].bc ? nb_++ : L[k].t; }
    uint32_t pfu = 0; int anyld = 0; for (int q = 0; q < nl; q++) anyld |= L[q].ld != 0;   // a Function pointer to uint for the locals: the module's, else new
    for (size_t i = 5; i < i_fn && anyld && !pfu; i += w[i] >> 16) if ((w[i] & 0xffff) == 32 && (w[i] >> 16) == 4 && w[i + 2] == 7 && w[i + 3] == uty) pfu = w[i + 1];
    if (anyld && !pfu) pfu = nb_++;
    for (int q = 0; q < nl; q++) if (L[q].ld) { L[q].ve = nb_++; L[q].c = nb_++; L[q].e0 = nb_++; }
    int anydyn = 0;
    for (int q = 0; q < nl; q++) if (L[q].dq) { anydyn = 1;
        for (int c = 0; c < L[q].ncl; c++) L[q].cln[c] = 0;
        for (int c = 0; c < L[q].ncl; c++) L[q].cln[c] = L[q].cla[c] ? spv_fsum_map(&L[q], L[q].cla[c]) : nb_++;   // (a once-stored local: its value's copy, made earlier)
        L[q].ae = nb_++; L[q].nae = nb_++; L[q].run = nb_++; L[q].sel = nb_++; }
    size_t k = 0;
    for (int q = 0; q < 5; q++) o[k++] = w[q];
    for (size_t i = 5; i < n; ) { uint32_t len = w[i] >> 16, op = w[i] & 0xffff; const uint32_t *x = w + i;
        if (i == i_cap) { if (!has61) { o[k++] = 2u << 16 | 17; o[k++] = 61; } if (!has63) { o[k++] = 2u << 16 | 17; o[k++] = 63; } if (anydyn && !has62) { o[k++] = 2u << 16 | 17; o[k++] = 62; } }
        if (i == i_fn && c3 >= bound) { o[k++] = 4u << 16 | 43; o[k++] = uty; o[k++] = c3; o[k++] = 3; }
        if (i == i_fn && anyld && pfu >= bound) { o[k++] = 4u << 16 | 32; o[k++] = pfu; o[k++] = 7; o[k++] = uty; }
        const spv_fsum_loop *l = 0; for (int q = 0; q < nl && !l; q++) if (i >= L[q].pre && i <= L[q].mlab) l = &L[q];
        if (l && i == l->pre) {   // the sum and the election before the loop, and the loop made the elected invocation's
            uint32_t v = l->v;
            if (l->ld) { const uint32_t *ac = w + def[w[l->cas + 3]]; uint32_t acl = ac[0] >> 16;   // the word read once: a chain like the loop's, its load into the local
                o[k++] = acl << 16 | 65; o[k++] = ac[1]; o[k++] = l->c; for (uint32_t q = 3; q < acl; q++) o[k++] = ac[q];
                o[k++] = 4u << 16 | 61; o[k++] = w[l->cas + 1]; o[k++] = l->e0; o[k++] = l->c;
                o[k++] = 3u << 16 | 62; o[k++] = l->ve; o[k++] = l->e0; }
            if (l->var) { o[k++] = 4u << 16 | 61; o[k++] = l->lty; o[k++] = l->t; o[k++] = l->var; }
            if (l->bc) { o[k++] = 4u << 16 | 124; o[k++] = l->fty; o[k++] = v; o[k++] = l->t; }
            for (int c = 0; c < l->ncl; c++) {   // the index's computation, copied (a once-stored local's load is its value's copy: nothing to emit)
                if (l->cla[c]) continue;
                const uint32_t *y = w + def[l->clo[c]]; uint32_t yl = y[0] >> 16, yop = y[0] & 0xffff;
                o[k++] = y[0]; o[k++] = y[1]; o[k++] = l->cln[c];
                for (uint32_t q = 3; q < yl; q++) o[k++] = (yop == 61 && q >= 4) ? y[q] : spv_fsum_map(l, y[q]);   // (a load's memory operands are literals)
            }
            if (l->dq) { o[k++] = 5u << 16 | 336; o[k++] = bty; o[k++] = l->ae; o[k++] = c3; o[k++] = spv_fsum_map(l, l->dq); }   // OpGroupNonUniformAllEqual Subgroup
            o[k++] = 6u << 16 | 350; o[k++] = l->fty; o[k++] = l->sum; o[k++] = c3; o[k++] = 0; o[k++] = v;   // OpGroupNonUniformFAdd Subgroup Reduce
            o[k++] = 4u << 16 | 333; o[k++] = bty; o[k++] = l->el; o[k++] = c3;   // OpGroupNonUniformElect Subgroup
            if (l->dq) {   // the sum only where every invocation reaches the same word; else each its own loop with its own value, as before
                o[k++] = 4u << 16 | 168; o[k++] = bty; o[k++] = l->nae; o[k++] = l->ae;   // OpLogicalNot
                o[k++] = 5u << 16 | 166; o[k++] = bty; o[k++] = l->run; o[k++] = l->el; o[k++] = l->nae;   // OpLogicalOr
                o[k++] = 6u << 16 | 169; o[k++] = l->fty; o[k++] = l->sel; o[k++] = l->ae; o[k++] = l->sum; o[k++] = v; }   // OpSelect
            o[k++] = 3u << 16 | 247; o[k++] = l->m; o[k++] = 0;   // OpSelectionMerge merge None
            o[k++] = 4u << 16 | 250; o[k++] = l->dq ? l->run : l->el; o[k++] = x[1]; o[k++] = l->m;
            i += len; continue; }
        if (l && i == l->mlab) { o[k++] = 2u << 16 | 248; o[k++] = l->m2; o[k++] = 2u << 16 | 249; o[k++] = l->m; }   // the loop's own merge, then on to the old one
        if (l && l->ld && i == l->ld) { o[k++] = 4u << 16 | 61; o[k++] = x[1]; o[k++] = x[2]; o[k++] = l->ve; i += len; continue; }   // the word as the local holds it
        for (uint32_t q = 0; q < len; q++) o[k + q] = x[q];
        if (l && i > l->pre && i < l->mlab) {
            if (op == 246) o[k + 1] = l->m2;
            if (op == 249 && x[1] == l->m) o[k + 1] = l->m2;
            if (op == 250) { if (x[2] == l->m) o[k + 2] = l->m2; if (x[3] == l->m) o[k + 3] = l->m2; }
            if (i == l->add) o[k + l->vpos] = l->dq ? l->sel : l->sum;   // the subgroup's sum (not all on one word: the own value) where the value was
        }
        k += len; i += len;
        if (l && l->ld && i - len == l->cas) { o[k++] = 3u << 16 | 62; o[k++] = l->ve; o[k++] = x[2]; }   // what the compare-and-swap found: the next try's expected value
        if (op == 248) for (int q = 0; q < nl; q++) if (L[q].ld && L[q].fb == i - len) { o[k++] = 4u << 16 | 59; o[k++] = pfu; o[k++] = L[q].ve; o[k++] = 7; }   // the locals, first in their function
    }
    #undef FS_ROOT
    #undef FS_OP
    o[3] = nb_;
    return k;
}
