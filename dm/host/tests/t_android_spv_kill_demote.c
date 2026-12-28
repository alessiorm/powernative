// Early discards made demotions (vka_spv_kill_demote): a selection's OpKill block ahead of an implicit-LOD sample becomes OpDemoteToHelperInvocation and a branch to the
// body, for a merge at the body (shape A) or at the kill block (shapes B and C: the merge moves to the body, the kill block before it), one or more sites in a function, the
// capability and (below SPIR-V 1.6) the extension declared once, a function call elsewhere in the shader allowed; no derivative on the way, another stage, an OpPhi, a store
// to other memory, a second predecessor, a group operation or a function call on the way, a site in a called function or the HelperInvocation built-in leave the module
// alone, and a second run changes nothing. Optional spirv-val validation uses no game data.
#include "../../gfx/vk_android/vka_spvpatch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails, have_val;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define ADD(...) do { const uint32_t a_[] = {__VA_ARGS__}; memcpy(w + n, a_, sizeof a_); n += sizeof a_ / sizeof *a_; } while (0)
#define OP(op, len) ((uint32_t)(len) << 16 | (op))
enum { V13 = 0x00010300, V16 = 0x00010600, BOUND = 128 };
enum { STORE = 1, OUT_STORE = 2, PHI = 4, NO_DERIV = 8, SUBGROUP = 16, CALL = 32, HAS_CAP = 64, COMPUTE = 128, HELPER_BI = 256, SWITCH = 512, CALL_ENTRY = 1024,
       TERM_INV = 2048, IS_HELPER = 4096, UNSAFE_AFTER = 8192 };
// Ids: types and constants below 20, globals 20-22, main 30 with its entry block 31 (c = %35 from the input's x, c2 = %37 from its y), blocks from 40, values from 60
enum { T_VOID = 1, T_FN, T_FLOAT, T_V2, T_V4, T_BOOL, P_IN_V2, P_OUT_V4, T_IMG, T_SIMG, P_UC_SIMG, P_FN_V4, T_UINT, C0, C_HALF, C_SCOPE, C_ZERO4,
       UV = 20, OUT, TEX, MAIN = 30, ENTRY, FV, UVL, X, C, Y, C2, K = 40, B, L2, L3, L4, L5, SUB = 90, SUB_L };

static const char ext_name[36] = "SPV_EXT_demote_to_helper_invocation";

// The module up to the entry block's condition (the entry block stays open)
static size_t head(uint32_t *w, uint32_t ver, unsigned flags) {
    size_t n = 0;
    ADD(0x07230203, ver, 0, BOUND, 0);
    ADD(OP(17, 2), 1);                                                    // Shader
    if (flags & (SUBGROUP | UNSAFE_AFTER)) ADD(OP(17, 2), 61);            // GroupNonUniform
    if (flags & (HAS_CAP | IS_HELPER)) ADD(OP(17, 2), 5379);              // DemoteToHelperInvocation
    if (flags & (HAS_CAP | IS_HELPER) && ver < V16) { ADD(OP(10, 10)); memcpy(w + n, ext_name, sizeof ext_name); n += 9; }
    ADD(OP(14, 3), 0, 1);                                                 // Logical GLSL450
    if (flags & COMPUTE) { ADD(OP(15, 5), 5, MAIN, 0x6e69616d, 0); ADD(OP(16, 6), MAIN, 17, 1, 1, 1); }
    else if (ver >= 0x00010400) { ADD(OP(15, 8), 4, MAIN, 0x6e69616d, 0, UV, OUT, TEX); ADD(OP(16, 3), MAIN, 7); }
    else { ADD(OP(15, 7), 4, MAIN, 0x6e69616d, 0, UV, OUT); ADD(OP(16, 3), MAIN, 7); }   // Fragment "main", OriginUpperLeft
    ADD(OP(71, 4), UV, 30, 0); ADD(OP(71, 4), OUT, 30, 0);                // Location 0
    ADD(OP(71, 4), TEX, 34, 0); ADD(OP(71, 4), TEX, 33, 0);               // DescriptorSet 0, Binding 0
    if (flags & HELPER_BI) ADD(OP(71, 4), 23, 11, 23);                    // BuiltIn HelperInvocation
    ADD(OP(19, 2), T_VOID); ADD(OP(33, 3), T_FN, T_VOID);
    ADD(OP(22, 3), T_FLOAT, 32); ADD(OP(23, 4), T_V2, T_FLOAT, 2); ADD(OP(23, 4), T_V4, T_FLOAT, 4); ADD(OP(20, 2), T_BOOL);
    ADD(OP(32, 4), P_IN_V2, 1, T_V2); ADD(OP(32, 4), P_OUT_V4, 3, T_V4);
    ADD(OP(25, 9), T_IMG, T_FLOAT, 1, 0, 0, 0, 1, 0);                    // 2D sampled float image
    ADD(OP(27, 3), T_SIMG, T_IMG); ADD(OP(32, 4), P_UC_SIMG, 0, T_SIMG); ADD(OP(32, 4), P_FN_V4, 7, T_V4);
    ADD(OP(21, 4), T_UINT, 32, 0);
    ADD(OP(43, 4), T_FLOAT, C0, 0); ADD(OP(43, 4), T_FLOAT, C_HALF, 0x3f000000); ADD(OP(43, 4), T_UINT, C_SCOPE, 3);
    ADD(OP(44, 7), T_V4, C_ZERO4, C0, C0, C0, C0);
    ADD(OP(59, 4), P_IN_V2, UV, 1); ADD(OP(59, 4), P_OUT_V4, OUT, 3); ADD(OP(59, 4), P_UC_SIMG, TEX, 0);
    ADD(OP(54, 5), T_VOID, MAIN, 0, T_FN);
    ADD(OP(248, 2), ENTRY);
    ADD(OP(59, 4), P_FN_V4, FV, 7);                                       // a Function variable
    ADD(OP(61, 4), T_V2, UVL, UV);
    ADD(OP(81, 5), T_FLOAT, X, UVL, 0); ADD(OP(184, 5), T_BOOL, C, X, C_HALF);   // c = uv.x < 0.5
    ADD(OP(81, 5), T_FLOAT, Y, UVL, 1); ADD(OP(184, 5), T_BOOL, C2, Y, C_HALF);  // c2 = uv.y < 0.5
    if (flags & IS_HELPER) ADD(OP(5381, 3), T_BOOL, 69);                           // OpIsHelperInvocationEXT
    if (flags & CALL_ENTRY) ADD(OP(57, 4), T_VOID, 70, SUB);                       // a call ahead of the selection
    return n;
}
// The end of main, and the function it calls (CALL, CALL_ENTRY)
static size_t tail(uint32_t *w, size_t n, unsigned flags) {
    ADD(OP(56, 1));
    if (flags & (CALL | CALL_ENTRY)) { ADD(OP(54, 5), T_VOID, SUB, 0, T_FN); ADD(OP(248, 2), SUB_L); ADD(OP(253, 1)); ADD(OP(56, 1)); }
    return n;
}
// A kill block: a store to the Function variable (STORE) or to the output (OUT_STORE), then OpKill (or OpTerminateInvocation with TERM_INV)
static size_t kill_block(uint32_t *w, size_t n, uint32_t label, unsigned flags) {
    ADD(OP(248, 2), label);
    if (flags & STORE) ADD(OP(62, 3), FV, C_ZERO4);
    if (flags & OUT_STORE) ADD(OP(62, 3), OUT, C_ZERO4);
    ADD(OP(flags & TERM_INV ? 4416 : 252, 1));
    return n;
}
// A sample of the texture at the input (explicit LOD 0 with NO_DERIV) stored to the output; results from id r
static size_t sample(uint32_t *w, size_t n, uint32_t r, unsigned flags) {
    ADD(OP(61, 4), T_SIMG, r, TEX);
    if (flags & NO_DERIV) ADD(OP(88, 7), T_V4, r + 1, r, UVL, 2, C0); else ADD(OP(87, 5), T_V4, r + 1, r, UVL);
    ADD(OP(62, 3), OUT, r + 1);
    return n;
}
// The body block: the sample (in a case of a switch with SWITCH), returning
static size_t body_block(uint32_t *w, size_t n, unsigned flags) {
    ADD(OP(248, 2), B);
    if (flags & PHI) ADD(OP(245, 5), T_FLOAT, 60, C_HALF, ENTRY);
    if (flags & SUBGROUP) ADD(OP(333, 4), T_BOOL, 61, C_SCOPE);           // OpGroupNonUniformElect
    if (flags & CALL) ADD(OP(57, 4), T_VOID, 62, SUB);
    if (flags & SWITCH) {
        ADD(OP(109, 4), T_UINT, 63, X);                                   // OpConvertFToU
        ADD(OP(247, 3), L3, 0); ADD(OP(251, 5), 63, L3, 1, L2);           // switch (u) { case 1: L2 } merge L3
        ADD(OP(248, 2), L2); n = sample(w, n, 64, flags); ADD(OP(249, 2), L3);
        ADD(OP(248, 2), L3); ADD(OP(253, 1));
        return n;
    }
    n = sample(w, n, 64, flags);
    if (flags & UNSAFE_AFTER) {
        ADD(OP(249, 2), L2);
        ADD(OP(248, 2), L2); ADD(OP(333, 4), T_BOOL, 61, C_SCOPE);        // OpGroupNonUniformElect in a block reached after the derivative
    }
    ADD(OP(253, 1));
    return n;
}
// Shape A: merge at the body, kill first. Shape B: merge at the kill block, the body first and the kill block at the end (shape C: B without the store)
static size_t shape_a(uint32_t *w, uint32_t ver, unsigned flags) {
    size_t n = head(w, ver, flags);
    ADD(OP(247, 3), B, 0); ADD(OP(250, 4), C, K, B);
    n = kill_block(w, n, K, flags);
    n = body_block(w, n, flags);
    return tail(w, n, flags);
}
static size_t shape_b(uint32_t *w, uint32_t ver, unsigned flags) {
    size_t n = head(w, ver, flags);
    ADD(OP(247, 3), K, 0); ADD(OP(250, 4), C, B, K);
    n = body_block(w, n, flags);
    n = kill_block(w, n, K, flags);
    return tail(w, n, flags);
}

static void validate(const uint32_t *w, size_t n) {
    if (!have_val) return;
    char path[128], cmd[256];
    snprintf(path, sizeof path, "/tmp/t_spv_kill_demote_%d.spv", (int)getpid());
    FILE *f = fopen(path, "wb"); CHECK(f != NULL, "create validator input"); if (!f) return;
    CHECK(fwrite(w, 4, n, f) == n, "write validator input"); fclose(f);
    snprintf(cmd, sizeof cmd, "spirv-val --target-env %s %s", w[1] >= V16 ? "vulkan1.3" : "vulkan1.1", path);
    CHECK(system(cmd) == 0, "spirv-val"); remove(path);
}

// The module's facts: blocks in order (labels), each block's last instructions, the merge of the selection in block `hdr`, counts of a few opcodes
typedef struct { uint32_t label[16], term[16], before[16], merge[16]; int nblk, caps_demote, exts_demote, kills, demotes, ext_after_caps; } facts_t;
static void read_facts(const uint32_t *w, size_t n, facts_t *f) {
    memset(f, 0, sizeof *f);
    size_t prev = 0; int seen_cap = 0, seen_other = 0;
    for (size_t i = 5; i < n; prev = i, i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        CHECK(len && len <= n - i, "valid instruction length"); if (!len || len > n - i) return;
        if (op == 17) { seen_cap = 1; CHECK(!seen_other, "capabilities first"); f->caps_demote += w[i + 1] == 5379; }
        else if (op == 10) { f->exts_demote += len == 10 && !memcmp(w + i + 1, ext_name, sizeof ext_name); f->ext_after_caps = seen_cap && !seen_other; }
        else seen_other = 1;
        if (op == 252 || op == 4416) f->kills++;
        if (op == 5380) f->demotes++;
        if (op == 248 && f->nblk < 16) f->label[f->nblk++] = w[i + 1];
        if (op == 247 && f->nblk) f->merge[f->nblk - 1] = w[i + 1];
        if ((op == 249 || op == 250 || op == 251 || op == 252 || op == 253 || op == 4416) && f->nblk) { f->term[f->nblk - 1] = op; f->before[f->nblk - 1] = w[prev] & 0xffff; }
    }
}
static int blk(const facts_t *f, uint32_t label) { for (int i = 0; i < f->nblk; i++) if (f->label[i] == label) return i; return -1; }
static uint32_t branch_of(const uint32_t *w, size_t n, uint32_t label) {   // where the block `label` branches with OpBranch (0: not an OpBranch)
    int in = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if (op == 248) in = w[i + 1] == label;
        else if (in && op == 249) return w[i + 1];
    }
    return 0;
}

static uint32_t *run(const uint32_t *w, size_t nw, size_t *on, int *ch, const char *what) {
    uint32_t *copy = malloc(nw * 4); memcpy(copy, w, nw * 4);
    char err[128] = "stale"; *on = 999; *ch = -1;
    uint32_t *out = vka_spv_kill_demote(w, nw, on, ch, err, sizeof err);
    CHECK(!err[0], "%s: %s", what, err);
    CHECK(!memcmp(w, copy, nw * 4), "%s: input is not modified", what);
    free(copy);
    if (out) {   // a second run changes nothing
        size_t again_n = 999; int again_ch = -1; char again_err[128] = "stale";
        uint32_t *again = vka_spv_kill_demote(out, *on, &again_n, &again_ch, again_err, sizeof again_err);
        CHECK(!again && !again_ch && !again_n && !again_err[0], "%s: idempotent (%d sites again: %s)", what, again_ch, again_err);
        free(again);
    } else CHECK(!*on && !*ch, "%s: nothing reported", what);
    return out;
}

// One site: K ends with the demotion and a branch to B; with the merge at K (shape B / C) the merge moves to B and K comes right before B
static void demoted(size_t (*shape)(uint32_t *, uint32_t, unsigned), uint32_t ver, unsigned flags, int merge_at_k, const char *what) {
    uint32_t w[512]; size_t nw = shape(w, ver, flags), on; int ch;
    validate(w, nw);
    uint32_t *out = run(w, nw, &on, &ch, what);
    CHECK(out && ch == 1, "%s: one site (%d)", what, ch);
    if (!out) return;
    int has_cap = !!(flags & HAS_CAP), ext = ver < V16;
    CHECK(out[3] == BOUND && out[1] == ver, "%s: bound and version kept", what);
    CHECK(on == nw + 2 + (has_cap ? 0 : 2) + (ext && !has_cap ? 10 : 0), "%s: word count %zu of %zu", what, on, nw);
    facts_t f; read_facts(out, on, &f);
    CHECK(f.caps_demote == 1 && f.exts_demote == ext, "%s: capability %d, extension %d", what, f.caps_demote, f.exts_demote);
    CHECK(!ext || f.ext_after_caps, "%s: the extension follows the capabilities", what);
    CHECK(f.kills == 0 && f.demotes == 1, "%s: %d kills, %d demotions", what, f.kills, f.demotes);
    int k = blk(&f, K), b = blk(&f, B), e = blk(&f, ENTRY);
    CHECK(k >= 0 && b >= 0 && e == 0, "%s: blocks kept", what);
    if (k < 0 || b < 0) { free(out); return; }
    CHECK(f.term[k] == 249 && f.before[k] == 5380 && branch_of(out, on, K) == B, "%s: K demotes and branches to B", what);
    CHECK(f.merge[e] == B, "%s: the selection merges at B (%u)", what, f.merge[e]);
    CHECK(k == b - 1, "%s: K right before B (%d, %d)", what, k, b);
    if (merge_at_k) CHECK(f.label[f.nblk - 1] != K, "%s: K no longer at the end", what);
    validate(out, on);
    free(out);
}
static void untouched(size_t (*shape)(uint32_t *, uint32_t, unsigned), uint32_t ver, unsigned flags, int valid, const char *what) {
    uint32_t w[512]; size_t nw = shape(w, ver, flags), on; int ch;
    if (valid) validate(w, nw);
    uint32_t *out = run(w, nw, &on, &ch, what);
    CHECK(!out, "%s: untouched", what); free(out);
}

// Two sites, the second inside the first's body: K1 / B1 of shape A, then in B1 a shape-B selection (K2 at the end, merging there) to B2's sample
static size_t nested(uint32_t *w, uint32_t ver, unsigned flags) {
    size_t n = head(w, ver, flags);
    ADD(OP(247, 3), B, 0); ADD(OP(250, 4), C, K, B);
    n = kill_block(w, n, K, flags);
    ADD(OP(248, 2), B); ADD(OP(247, 3), L2, 0); ADD(OP(250, 4), C2, L3, L2);
    ADD(OP(248, 2), L3); n = sample(w, n, 64, flags); ADD(OP(253, 1));
    n = kill_block(w, n, L2, flags | STORE);
    return tail(w, n, flags);
}
// Two sites one after the other: K1 / B1, B1 samples and selects K2 / B2, B2 samples again
static size_t sequence(uint32_t *w, uint32_t ver, unsigned flags) {
    size_t n = head(w, ver, flags);
    ADD(OP(247, 3), B, 0); ADD(OP(250, 4), C, K, B);
    n = kill_block(w, n, K, flags);
    ADD(OP(248, 2), B); n = sample(w, n, 64, flags); ADD(OP(247, 3), L3, 0); ADD(OP(250, 4), C2, L2, L3);
    n = kill_block(w, n, L2, flags);
    ADD(OP(248, 2), L3); n = sample(w, n, 66, flags); ADD(OP(253, 1));
    return tail(w, n, flags);
}
static void two_sites(size_t (*shape)(uint32_t *, uint32_t, unsigned), uint32_t k2, uint32_t b2, const uint32_t *order, const char *what) {
    uint32_t w[512]; size_t nw = shape(w, V13, 0), on; int ch;
    validate(w, nw);
    uint32_t *out = run(w, nw, &on, &ch, what);
    CHECK(out && ch == 2, "%s: two sites (%d)", what, ch);
    if (!out) return;
    CHECK(on == nw + 2 * 2 + 2 + 10, "%s: word count %zu of %zu", what, on, nw);
    facts_t f; read_facts(out, on, &f);
    CHECK(f.caps_demote == 1 && f.exts_demote == 1 && f.kills == 0 && f.demotes == 2, "%s: one capability and extension, two demotions", what);
    CHECK(branch_of(out, on, K) == B && branch_of(out, on, k2) == b2, "%s: each K branches to its B", what);
    int ei = blk(&f, ENTRY), bi = blk(&f, B);
    CHECK(ei >= 0 && bi >= 0 && f.merge[ei] == B && f.merge[bi] == b2, "%s: merges at the bodies", what);
    for (int i = 0; order[i]; i++) CHECK(i < f.nblk && f.label[i] == order[i], "%s: block %d is %u, not %u", what, i, i < f.nblk ? f.label[i] : 0, order[i]);
    validate(out, on);
    free(out);
}

// The body's only predecessor is not the header: a loop at B branches back to it
static size_t loop_at_b(uint32_t *w, uint32_t ver, unsigned flags) {
    size_t n = head(w, ver, flags);
    ADD(OP(247, 3), B, 0); ADD(OP(250, 4), C, K, B);
    n = kill_block(w, n, K, flags);
    ADD(OP(248, 2), B); ADD(OP(246, 4), L3, L4, 0); ADD(OP(249, 2), L2);
    ADD(OP(248, 2), L2); n = sample(w, n, 64, flags); ADD(OP(249, 2), L4);
    ADD(OP(248, 2), L4); ADD(OP(250, 4), C2, B, L3);
    ADD(OP(248, 2), L3); ADD(OP(253, 1));
    return tail(w, n, flags);
}
// The kill block's only predecessor is not the header: the body's own selection also goes to it
static size_t shared_kill(uint32_t *w, uint32_t ver, unsigned flags) {
    size_t n = head(w, ver, flags);
    ADD(OP(247, 3), B, 0); ADD(OP(250, 4), C, K, B);
    n = kill_block(w, n, K, flags);
    ADD(OP(248, 2), B); n = sample(w, n, 64, flags); ADD(OP(247, 3), L2, 0); ADD(OP(250, 4), C2, K, L2);
    ADD(OP(248, 2), L2); ADD(OP(253, 1));
    return tail(w, n, flags);
}

// The site in a function main calls: the caller runs on after it returns, so it is left alone
static size_t in_callee(uint32_t *w, uint32_t ver, unsigned flags) {
    size_t n = head(w, ver, flags);
    ADD(OP(57, 4), T_VOID, 70, SUB); ADD(OP(253, 1)); ADD(OP(56, 1));
    ADD(OP(54, 5), T_VOID, SUB, 0, T_FN); ADD(OP(248, 2), SUB_L);
    ADD(OP(61, 4), T_V2, 71, UV); ADD(OP(81, 5), T_FLOAT, 72, 71, 0); ADD(OP(184, 5), T_BOOL, 73, 72, C_HALF);
    ADD(OP(247, 3), B, 0); ADD(OP(250, 4), 73, K, B);
    ADD(OP(248, 2), K); ADD(OP(252, 1));
    ADD(OP(248, 2), B); ADD(OP(61, 4), T_SIMG, 74, TEX); ADD(OP(87, 5), T_V4, 75, 74, 71); ADD(OP(62, 3), OUT, 75); ADD(OP(253, 1));
    ADD(OP(56, 1));
    return n;
}

static void malformed(const uint32_t *w, size_t nw, const char *what) {
    size_t on = 999; int ch = -1; char err[128] = "";
    uint32_t *out = vka_spv_kill_demote(w, nw, &on, &ch, err, sizeof err);
    CHECK(!out && !on && !ch && err[0], "%s: refused with a reason (%s)", what, err); free(out);
}

// Two conditional exits around a shared reduction. The next predicate
// depends on a lane index computed in the first round.
static void reduction(void) {
    uint32_t w[256]; size_t n = 0, on = 0;
    ADD(0x07230203, V13, 0, BOUND, 0, OP(17,2),1, OP(14,3),0,1);
    ADD(OP(15,6),5,MAIN,0x6e69616d,0,20, OP(16,6),MAIN,17,32,1,1);
    ADD(OP(71,4),20,11,29, OP(19,2),1, OP(33,3),2,1, OP(20,2),3, OP(21,4),4,32,0);
    ADD(OP(32,4),5,1,4, OP(59,4),5,20,1, OP(43,4),4,6,2, OP(43,4),4,7,264);
    ADD(OP(54,5),1,MAIN,0,2, OP(248,2),ENTRY, OP(61,4),4,32,20, OP(171,5),3,33,32,6);
    ADD(OP(247,3),36,0, OP(250,4),33,35,36, OP(248,2),35, OP(253,1), OP(248,2),36);
    size_t mul = n;
    ADD(OP(132,5),4,37,32,6, OP(171,5),3,38,37,6, OP(128,5),4,39,37,6, OP(224,4),6,6,7);
    ADD(OP(247,3),42,0, OP(250,4),38,41,42, OP(248,2),41, OP(253,1), OP(248,2),42);
    ADD(OP(224,4),6,6,7, OP(128,5),4,43,37,6, OP(253,1), OP(56,1));
    uint32_t *r = vka_spv_reduction_barriers(w, n, &on);
    CHECK(r && on, "reduction rewrite");
    if (r) {
        validate(r, on);
        int barriers = 0, returns = 0, combined = 0;
        for (size_t j = 5; j < on; j += r[j] >> 16) {
            barriers += (r[j] & 65535) == 224;
            returns += (r[j] & 65535) == 253;
            combined += (r[j] & 65535) == 166;
        }
        CHECK(barriers == 2 && returns == 1 && combined == 1, "all barriers and accumulated retirement");
        size_t again; uint32_t *other = vka_spv_reduction_barriers(r, on, &again);
        CHECK(!other && !again, "already convergent"); free(other); free(r);
    }
    w[mul] = OP(128,5);   // a dependency outside the hoist whitelist
    r = vka_spv_reduction_barriers(w,n,&on);
    CHECK(!r && !on, "cannot hoist next predicate"); free(r);
}

static void local_selects(void) {
    uint32_t w[128]; size_t n = 0, on;
    ADD(0x07230203,V13,0,BOUND,0, OP(17,2),1, OP(14,3),0,1);
    ADD(OP(15,5),5,MAIN,0x6e69616d,0, OP(16,6),MAIN,17,1,1,1);
    ADD(OP(19,2),1, OP(33,3),2,1, OP(20,2),3, OP(21,4),4,32,0);
    ADD(OP(32,4),5,7,4, OP(43,4),4,6,2, OP(43,4),4,7,9, OP(41,3),3,8);
    ADD(OP(54,5),1,MAIN,0,2, OP(248,2),ENTRY, OP(59,4),5,20,7, OP(62,3),20,6);
    size_t i = n;
    ADD(OP(247,3),36,0, OP(250,4),8,35,36, OP(248,2),35, OP(62,3),20,7);
    ADD(OP(249,2),36, OP(248,2),36, OP(61,4),4,37,20, OP(253,1), OP(56,1));
    validate(w,n);
    uint32_t *r = vka_spv_local_selects(w,n,&on);
    CHECK(r && on == n-7, "flatten local assignment");
    if (r) {
        validate(r,on);
        CHECK(r[i+4] == OP(169,6) && r[i+7] == 8 && r[i+8] == 7 &&
              r[i+9] == BOUND && r[i+12] == 37, "select new value on true and keep the store");
        free(r);
    }
    w[i+19] = 21;
    CHECK(!vka_spv_local_selects(w,n,&on), "different load");
    w[i+19] = 20; w[i-4] = 4;
    CHECK(!vka_spv_local_selects(w,n,&on), "never speculate workgroup accesses");
}

int main(void) {
    have_val = system("spirv-val --version >/dev/null 2>&1") == 0;
    local_selects();
    reduction();
    {   // The read-only depth-bounds variant keeps discard and adds exactly one execution mode.
        uint32_t w[512]; size_t nw = shape_a(w, V13, 0), on = 0;
        uint32_t *out = vka_spv_early_bounds(w, nw, &on);
        CHECK(out && on == nw + 3, "early bounds variant");
        if (out) {
            validate(out, on);
            size_t again;
            uint32_t *other = vka_spv_early_bounds(out, on, &again);
            CHECK(!other && !again, "already early");
            free(other); free(out);
        }
        const unsigned excluded[] = {COMPUTE, SUBGROUP, HELPER_BI, IS_HELPER, UNSAFE_AFTER};
        for (size_t i = 0; i < sizeof excluded / sizeof *excluded; i++) {
            nw = shape_a(w, V13, excluded[i]);
            out = vka_spv_early_bounds(w, nw, &on);
            CHECK(!out && !on, "early bounds refused for flags %u", excluded[i]);
            free(out);
        }
    }
    demoted(shape_a, V13, 0, 0, "shape A");
    demoted(shape_a, V13, STORE, 0, "shape A, store");
    demoted(shape_a, V13, SWITCH, 0, "shape A, sample in a switch case");
    demoted(shape_b, V13, STORE, 1, "shape B");
    demoted(shape_b, V13, 0, 1, "shape C");
    demoted(shape_a, V16, 0, 0, "shape A, SPIR-V 1.6");
    demoted(shape_a, V16, TERM_INV, 0, "shape A, OpTerminateInvocation");
    demoted(shape_b, V16, STORE, 1, "shape B, SPIR-V 1.6");
    demoted(shape_a, V13, HAS_CAP, 0, "shape A, capability and extension declared");
    demoted(shape_b, V16, HAS_CAP, 1, "shape C, SPIR-V 1.6, capability declared");
    demoted(shape_a, V13, CALL_ENTRY, 0, "shape A, a call ahead of the selection");
    demoted(shape_b, V13, CALL_ENTRY | STORE, 1, "shape B, a call ahead of the selection");
    const uint32_t nested_order[] = {ENTRY, K, B, L2, L3, 0}, sequence_order[] = {ENTRY, K, B, L2, L3, 0};
    two_sites(nested, L2, L3, nested_order, "nested sites");
    two_sites(sequence, L2, L3, sequence_order, "sites in sequence");
    untouched(shape_a, V13, NO_DERIV, 1, "no implicit derivative");
    untouched(shape_b, V13, NO_DERIV | STORE, 1, "shape B, no implicit derivative");
    untouched(shape_a, V13, COMPUTE, 0, "compute entry point");
    untouched(shape_a, V13, PHI, 1, "OpPhi in B");
    untouched(shape_a, V13, OUT_STORE, 1, "K stores the output");
    untouched(shape_b, V13, OUT_STORE, 1, "shape B, K stores the output");
    untouched(shape_a, V13, SUBGROUP, 1, "group operation in B");
    untouched(shape_a, V13, UNSAFE_AFTER, 1, "group operation in a block after the derivative");
    untouched(shape_b, V13, SUBGROUP, 1, "shape C, group operation in B");
    untouched(shape_a, V13, CALL, 1, "function call in B");
    untouched(in_callee, V13, 0, 1, "site in a called function");
    untouched(shape_a, V13, HELPER_BI, 0, "HelperInvocation built-in");
    untouched(shape_a, V13, IS_HELPER, 1, "OpIsHelperInvocationEXT");
    untouched(loop_at_b, V13, 0, 1, "B also reached by a back edge");
    untouched(shared_kill, V13, 0, 0, "K also reached from B");

    uint32_t w[512], bad[5] = {0}, z[512]; size_t nw = shape_a(w, V13, 0);
    malformed(bad, 4, "short header");
    malformed(bad, 5, "bad magic");
    memcpy(z, w, nw * 4); z[3] = 0;
    malformed(z, nw, "zero ID bound");
    malformed(w, nw - 1, "truncated function");
    memcpy(z, w, nw * 4); z[5] = 0;
    malformed(z, nw, "zero-length instruction");
    memcpy(z, w, nw * 4);
    for (size_t i = 5; i < nw;) {
        uint32_t op = z[i] & 0xffff, len = z[i] >> 16;
        if (op == 250 && len >= 4) { z[i + 2] = 0; z[i + 3] = 0xffffff; break; }
        i += len;
    }
    malformed(z, nw, "OpBranchConditional true label 0 with OOB false label");
    memcpy(z, w, nw * 4);
    for (size_t i = 5; i < nw;) {
        uint32_t op = z[i] & 0xffff, len = z[i] >> 16;
        if (op == 250 && len >= 4) { z[i + 2] = 0; break; }
        i += len;
    }
    malformed(z, nw, "OpBranchConditional true label 0 with valid false label");
    printf("t_android_spv_kill_demote: %s (spirv-val %s)\n", fails ? "FAILED" : "ok", have_val ? "enabled" : "unavailable");
    return fails != 0;
}
