// NVN2 task and mesh draws through compute (dm/gfx/vk_android/vka_memu_spv.c), on the Mac: the hand-written fixtures in memu/ (the translator's task and mesh forms:
// triangles with a payload and the workgroup ID, points with a point size, a per-primitive location and the cull array, a task module, a pixel shader of a
// per-primitive input) converted (the task / mesh module to GLCompute, the vertex shader of each mesh layout, the pixel shader made flat), checked by structure and,
// when spirv-val is on the PATH, by validation (--target-env vulkan1.3). DM_VK_MEMU_LIB=<dmsh_vk.lib> converts and validates every task and mesh module of a real
// library and every pixel shader of per-primitive inputs, as the replay makes them (the specialization constants folded first, GL depth 0 and 1); with DM_VK_MEMU_OUT=<folder>
// each module (GL depth 0) is written there as <key>.in.spv (folded) and <key>.cs.spv / .vs.spv / .flat.spv, for a look with spirv-dis or an interpreter
#include "../../gfx/vk_android/vka_memu_spv.h"
#include "../../gfx/vk_android/vka_memu_abi.h"
#include "../../gfx/vk_android/vka_memu_order.h"
#include "../../gfx/vk_android/vka_spvpatch.h"
#include "../../gfx/vk_android/vka_shlib.h"
#include "memu/memu_fixtures.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static int g_val;
static int validate_env(const uint32_t *w, size_t n, const char *tag, const char *env) {
    if (!g_val) return 1;
    char path[256]; snprintf(path, sizeof path, "/tmp/t_memu_%d.spv", (int)getpid());
    FILE *f = fopen(path, "wb"); if (!f) return 0; fwrite(w, 4, n, f); fclose(f);
    char cmd[400]; snprintf(cmd, sizeof cmd, "spirv-val --target-env %s %s", env, path);
    int r = system(cmd);
    if (r) { char keep[300]; snprintf(keep, sizeof keep, "/tmp/t_memu_fail_%s.spv", tag); rename(path, keep); printf("  spirv-val failed on %s (kept as %s)\n", tag, keep); }
    else remove(path);
    return r == 0;
}
static int validate(const uint32_t *w, size_t n, const char *tag) {
    return validate_env(w, n, tag, "vulkan1.3");
}
static int count_op(const uint32_t *w, size_t n, uint32_t op) { int k = 0; for (size_t i = 5; i < n; i += w[i] >> 16) { if (!(w[i] >> 16)) break; k += (w[i] & 0xffff) == op; } return k; }
static int count_dec(const uint32_t *w, size_t n, uint32_t dec) { int k = 0; for (size_t i = 5; i < n; i += w[i] >> 16) { if (!(w[i] >> 16)) break; k += (w[i] & 0xffff) == 71 && (w[i] >> 16) >= 3 && w[i + 2] == dec; } return k; }
static int count_var(const uint32_t *w, size_t n, uint32_t sc) { int k = 0; for (size_t i = 5; i < n; i += w[i] >> 16) { if (!(w[i] >> 16)) break; k += (w[i] & 0xffff) == 59 && (w[i] >> 16) >= 4 && w[i + 3] == sc; } return k; }
static uint32_t model_of(const uint32_t *w, size_t n) { for (size_t i = 5; i < n; i += w[i] >> 16) { if (!(w[i] >> 16)) break; if ((w[i] & 0xffff) == 15) return w[i + 1]; } return ~0u; }

// A task or mesh module as the replay makes it (vka_shader.c memu_cs_words): its specialization constants folded (GL depth gl), then converted
static const char *g_out;
static void dump(const char *tag, const char *kind, const uint32_t *w, size_t n) {
    if (!g_out) return;
    char p[1024]; snprintf(p, sizeof p, "%s/%s.%s.spv", g_out, tag, kind);
    FILE *f = fopen(p, "wb"); if (f) { fwrite(w, 4, n, f); fclose(f); }
}
static int convert(const uint32_t *w, size_t nw, int gl, const char *tag, vka_memu_layout *L) {
    char err[256]; size_t fn = 0; uint32_t *fz = vka_spv_spec_freeze(w, nw, 0, (uint32_t)gl, &fn);
    const uint32_t *src = fz ? fz : w; size_t sn = fz ? fn : nw;
    if (!vka_memu_layout_of(src, sn, L, err, sizeof err)) { printf("  %s: layout refused: %s\n", tag, err); free(fz); return 0; }
    size_t on = 0; uint32_t *o = vka_memu_cs(src, sn, &on, err, sizeof err);
    int ok = o != NULL, out = g_out && !gl;
    if (out) dump(tag, "in", src, sn);
    if (o && out) dump(tag, "cs", o, on);
    CHECK(o, "%s: converted (%s)", tag, err);
    if (o) {
        CHECK(model_of(o, on) == 5, "%s: GLCompute", tag);
        CHECK(count_var(o, on, 3) == 0, "%s: no Output variable", tag);
        CHECK(count_var(o, on, 5402) == 0, "%s: no task payload variable", tag);
        CHECK(count_op(o, on, 5294) == 0 && count_op(o, on, 5295) == 0, "%s: no OpEmitMeshTasksEXT / OpSetMeshOutputsEXT", tag);
        CHECK(count_dec(o, on, 5271) == 0, "%s: no PerPrimitiveEXT", tag);
        ok = validate(o, on, tag); CHECK(ok, "%s: converted module valid", tag);
        free(o);
    }
    if (ok && !L->task) {
        uint32_t *v = vka_memu_vs(L, &on, err, sizeof err);
        CHECK(v, "%s: vertex shader made (%s)", tag, err);
        if (v) { char t2[200]; snprintf(t2, sizeof t2, "%s_vs", tag); ok = validate(v, on, t2); CHECK(ok, "%s: vertex shader valid", tag); if (out) dump(tag, "vs", v, on); free(v); }
    }
    free(fz);
    return ok;
}

// A batch's entries matched to the draws replayed (vka_memu_order.h): a record met twice in one look-ahead (one command list called for the depth prepass, then for
// the colour pass, another program bound between) has an entry per meeting, taken in order; the old lookup (the record's first entry) gave the second meeting the first's
static void t_order(void) {
    CHECK(vka_memu_bound(10, 4, 12, 6, 3, 0, 0) == 84, "direct vertices, indices and worst alignment");
    CHECK(vka_memu_bound(10, 4, 12, 12, 3, 1, 0) == 69, "interleaved output uses one stride");
    CHECK(vka_memu_bound(0, 0, 12, 6, 3, 0, 1) == UINT32_MAX, "GPU count requires the whole budget");
    CHECK(vka_memu_bound(8, UINT32_MAX, UINT32_MAX, UINT32_MAX, 3, 0, 0) == UINT32_MAX, "saturate without wrap");
    CHECK(vka_memu_reserve(1, 128u << 18) == (1u << 18), "small direct batch");
    CHECK(vka_memu_reserve(19u << 18, 128u << 18) == (32u << 18), "grow before use");
    CHECK(vka_memu_reserve(UINT32_MAX, 100u << 18) == (100u << 18), "non-power-of-two cap");
    CHECK(vka_memu_words(8, 128u << 20) == (8u << 18), "respect the configured budget");
    CHECK(vka_memu_words(16384, 128u << 20) == (128u << 18), "bound large budgets before narrowing");
    CHECK(vka_memu_words(-1, UINT32_MAX) == (256u << 18), "invalid budget uses the default");
    CHECK(vka_memu_next_limit(128, 0) == 128, "no overflow");
    CHECK(vka_memu_next_limit(128, ~17u) == 9, "split the actual oversized batch");
    CHECK(vka_memu_next_limit(9, ~17u) == 9, "an older submission does not shorten batches again");
    CHECK(vka_memu_next_limit(9, ~2u) == 1, "two draws can run separately");
    CHECK(vka_memu_next_limit(9, ~1u) == 9, "one oversized draw cannot be split at a draw boundary");
    static const char rec[4] = {0};   // three draw records: a, b, c
    const void *a = &rec[0], *b = &rec[1], *c = &rec[2];
    vka_memu_order o; vka_memu_order_reset(&o);
    // the look-ahead met a, b (the prepass), then a, b again (the colour pass), then c
    CHECK(vka_memu_order_add(&o, a) == 0 && vka_memu_order_add(&o, b) == 1 && vka_memu_order_add(&o, a) == 2 && vka_memu_order_add(&o, b) == 3 && vka_memu_order_add(&o, c) == 4, "entries in walk order");
    CHECK(vka_memu_order_find(&o, a) == 0 && vka_memu_order_find(&o, a) == 0, "find does not take");
    CHECK(vka_memu_order_take(&o, a) == 0 && vka_memu_order_take(&o, b) == 1, "prepass meetings: entries 0, 1");
    CHECK(vka_memu_order_find(&o, a) == 2, "after the prepass, record a still has an entry (the colour pass's)");
    CHECK(vka_memu_order_take(&o, a) == 2 && vka_memu_order_take(&o, b) == 3, "colour pass meetings: entries 2, 3, not the prepass's 0, 1");
    CHECK(vka_memu_order_take(&o, a) == -1 && o.next == 4 && vka_memu_order_find(&o, b) == -1, "a third meeting of a has no entry (the replay looks ahead again), the cursor unchanged");
    CHECK(vka_memu_order_take(&o, c) == 4 && o.next == 5, "c");
    // a draw the replay does not meet (a render condition skipped it) is passed over
    vka_memu_order_reset(&o); vka_memu_order_add(&o, a); vka_memu_order_add(&o, b); vka_memu_order_add(&o, c);
    CHECK(vka_memu_order_take(&o, b) == 1 && vka_memu_order_find(&o, a) == -1 && vka_memu_order_take(&o, c) == 2, "an entry not met is passed over");
    // past game barriers: entries 0, 1 before any, 2 after one, 3 and 4 after two. The replay took entry 0 and the first barrier inside the pass, then met the second
    // one and did not take it (it ended the pass): entries 3 and 4 go, 1 and 2 stay; a cut at no barrier taken leaves only those before the first
    {
        uint16_t bar[5] = {0, 0, 1, 2, 2};
        vka_memu_order_reset(&o); for (int i = 0; i < 5; i++) vka_memu_order_add(&o, i == 4 ? c : i & 1 ? b : a);
        CHECK(vka_memu_order_take(&o, a) == 0, "entry 0 taken");
        CHECK(vka_memu_order_cut(&o, bar, 1) == 2 && o.n == 3 && o.next == 1, "a barrier not taken after one taken: 2 entries dropped (n %d next %d)", o.n, o.next);
        CHECK(vka_memu_order_find(&o, c) == -1 && vka_memu_order_take(&o, b) == 1 && vka_memu_order_take(&o, a) == 2, "c's entry is gone, b and a's later meeting stay");
        CHECK(vka_memu_order_cut(&o, bar, 1) == 0 && o.n == 3, "nothing past it: no entry dropped");
        vka_memu_order_reset(&o); for (int i = 0; i < 5; i++) vka_memu_order_add(&o, a);
        CHECK(vka_memu_order_take(&o, a) == 0 && vka_memu_order_take(&o, a) == 1 && vka_memu_order_cut(&o, bar, 0) == 3 && o.n == 2 && o.next == 2, "the first barrier not taken: the entries before it stay");
    }
    // full
    vka_memu_order_reset(&o); for (int i = 0; i < VKA_MEMU_ORDER_MAX; i++) vka_memu_order_add(&o, a);
    CHECK(vka_memu_order_add(&o, b) == -1 && o.n == VKA_MEMU_ORDER_MAX, "a full batch takes no more");
}

// A generated vertex shader against a pixel shader (vka_memu_vs_feeds' parts): the locations each writes and reads. Every pixel shader input must be a vertex output
// (Vulkan; Qualcomm refuses the pipeline with -13), so the prewarm list drops a record of a pair that leaves one unwritten
static void t_feeds(void) {
    char err[256]; vka_memu_layout L; uint64_t in = 1;
    CHECK(vka_memu_fs_input_locs(MEMU_FS_PRIM, sizeof MEMU_FS_PRIM / 4, &in) && in == 0x3, "pixel shader inputs at locations 0 and 1 (%#llx)", (unsigned long long)in);
    CHECK(vka_memu_layout_of(MEMU_MESH_TRI, sizeof MEMU_MESH_TRI / 4, &L, err, sizeof err) && vka_memu_vs_locs(&L) == 0x5, "triangle mesh writes 0 and 2");
    CHECK(in & ~vka_memu_vs_locs(&L), "triangle mesh leaves location 1 unwritten");
    CHECK(vka_memu_layout_of(MEMU_MESH_PTS, sizeof MEMU_MESH_PTS / 4, &L, err, sizeof err) && vka_memu_vs_locs(&L) == 0x2, "points mesh writes location 1 (per primitive)");
    CHECK(!vka_memu_fs_input_locs(MEMU_MESH_TRI, 3, &in), "not SPIR-V: cannot tell");
    CHECK(vka_memu_fs_input_locs(MEMU_MESH_TRI, sizeof MEMU_MESH_TRI / 4, &in) && in == 0, "a mesh module has no user inputs");
}

// Extend the existing triangle and point fixtures with one ClipDistance member. Use their
// Position store's vertex index, so the test does not depend on instruction offsets or IDs.
enum clip_case { CLIP_ELEMENT, CLIP_ARRAY, CLIP_SPARSE, CLIP_TOO_MANY, CLIP_INTEGER, CLIP_DYNAMIC, CLIP_OOB, CLIP_UNUSED, CLIP_PARTIAL, CLIP_CULL };
static size_t add_clip(uint32_t *dst, const uint32_t *w, size_t n, enum clip_case how, int expanded, uint32_t count) {
    uint32_t block = 0, member = 0, f32 = 0, u32 = 0, pf = 0, value = 0, c[3] = {0};
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t *x = w + i;
        switch (x[0] & 65535) {
        case 72: if (x[3] == 11 && x[4] == 0) block = x[1]; break;  // Position
        case 21: if (x[2] == 32 && !x[3]) u32 = x[1]; break;
        case 22: if (x[2] == 32) f32 = x[1]; break;
        case 30: if (x[1] == block) member = (x[0] >> 16) - 2; break;
        case 32: if (x[2] == 3 && x[3] == f32) pf = x[1]; break;
        case 43:
            if (x[1] == u32 && x[3] <= 2) c[x[3]] = x[2];
            if (x[1] == f32 && x[3] == 0x3f800000) value = x[2];
            break;
        }
    }
    if (!block || !member || member > 2 || !pf || !value || !c[0] || !c[1] || !c[2]) return 0;
    uint32_t arr = w[3], pa = arr + 1, ptr = arr + 2, composite = arr + 3;
    uint32_t zero = arr + 4, length = arr + 5, first_index = arr + 6, first_ptr = first_index + count;
    memcpy(dst, w, 20); dst[3] = first_ptr + count; size_t p = 5; int added = 0;
#define CLIP_INS(op, ...) do { const uint32_t a[] = {__VA_ARGS__}; dst[p++] = ((1 + sizeof a / 4) << 16) | (op); memcpy(dst + p, a, sizeof a); p += sizeof a / 4; } while (0)
    CLIP_INS(17, 32);   // OpCapability ClipDistance
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t *x = w + i; uint32_t op = x[0] & 65535, len = x[0] >> 16;
        if (op == 71 && x[1] == block && x[2] == 2) CLIP_INS(72, block, member, 11, how == CLIP_CULL ? 4 : 3);
        if (op == 30 && x[1] == block) {
            CLIP_INS(43, f32, zero, 0);
            CLIP_INS(43, u32, length, count);
            for (uint32_t j = 0; j < count; j++) CLIP_INS(43, u32, first_index + j, j);
            CLIP_INS(28, arr, how == CLIP_INTEGER ? u32 : f32, length);
            CLIP_INS(32, pa, 3, arr);
            dst[p++] = x[0] + (1u << 16); memcpy(dst + p, x + 1, (len - 1) * 4); p += len - 1; dst[p++] = arr;
            continue;
        }
        // For expanded triangles, give location 2 to the primitive. Match the primitive count
        // to the fixture's 64 vertices so that both arrays and OpSetMeshOutputsEXT agree.
        if (expanded && op == 71 && len == 4 && x[2] == 30 && x[3] == 2) CLIP_INS(71, x[1], 5271);
        memcpy(dst + p, x, len * 4);
        if (expanded && len == 4 && ((op == 16 && x[2] == 5270) || (op == 43 && x[1] == u32 && x[3] == 126)))
            dst[p + 3] = 64;
        p += len;
        if (!added && op == 65 && len == 6 && x[5] == c[0]) {  // first access to Position
            added = 1;
            if (how == CLIP_ARRAY) {
                dst[p++] = ((3 + count) << 16) | 80;  // OpCompositeConstruct
                dst[p++] = arr; dst[p++] = composite;
                for (uint32_t j = 0; j < count; j++) dst[p++] = j & 1 ? zero : value;
                CLIP_INS(65, pa, ptr, x[3], x[4], c[member]);
                CLIP_INS(62, ptr, composite);
            } else if (how != CLIP_UNUSED) {
                for (uint32_t j = 0; j < count; j++) {
                    if (how == CLIP_PARTIAL && j == 0) continue;
                    uint32_t index = how == CLIP_DYNAMIC ? x[4] : how == CLIP_OOB ? length : first_index + j;
                    CLIP_INS(65, pf, first_ptr + j, x[3], x[4], c[member], index);
                    CLIP_INS(62, first_ptr + j, how == CLIP_SPARSE && j + 1 < count ? zero : value);
                }
            }
        }
    }
#undef CLIP_INS
    return added ? p : 0;
}
// A single output block for Position (invariant), optional PointSize, ClipDistance.
// Check the structure even on hosts without spirv-val.
static int clip_vs_block(const uint32_t *v, size_t n, int points) {
    uint32_t st = 0, out_ptr = 0, member = points ? 2 : 1;
    int cap = 0, block = 0, invariant = 0, pos = 0, size = 0, clip = 0, vars = 0;
    for (size_t i = 5; i < n; i += v[i] >> 16) {
        const uint32_t *x = v + i; uint32_t len = x[0] >> 16, op = x[0] & 65535;
        if (!len || len > n - i) return 0;
        if (op == 17 && len == 2 && x[1] == 32) cap++;
        if (op == 71 && len == 4 && x[2] == 11 && (x[3] == 0 || x[3] == 1 || x[3] == 3)) return 0;
        if (op == 72 && len == 5 && x[3] == 11) {
            if (st && st != x[1]) return 0;
            st = x[1];
            if (x[2] == 0 && x[4] == 0) pos++;
            else if (points && x[2] == 1 && x[4] == 1) size++;
            else if (x[2] == member && x[4] == 3) clip++;
            else return 0;
        }
    }
    if (!st || cap != 1 || pos != 1 || size != points || clip != 1) return 0;
    for (size_t i = 5; i < n; i += v[i] >> 16) {
        const uint32_t *x = v + i; uint32_t len = x[0] >> 16, op = x[0] & 65535;
        if (op == 71 && len == 3 && x[1] == st && x[2] == 2) block++;
        if (op == 72 && len == 4 && x[1] == st && x[2] == 0 && x[3] == 18) invariant++;
        if (op == 32 && len == 4 && x[2] == 3 && x[3] == st) out_ptr = x[1];
        if (op == 59 && len >= 4 && out_ptr && x[1] == out_ptr && x[3] == 3) vars++;
    }
    return block == 1 && invariant == 1 && vars == 1;
}
static void t_clip(const uint32_t *in, size_t nw, int points, int expanded) {
    char err[256]; vka_memu_layout L; size_t cn = 0, vn = 0, bn = 0;
    // At most nine elements, each adding a constant, an access chain and a store.
    uint32_t *w = malloc((nw + 48 + 9 * 14) * 4), *base = vka_memu_cs(in, nw, &bn, err, sizeof err);
    CHECK(w && base, "unmodified fixture converts");
    if (!w || !base) { free(w); free(base); return; }
    static const struct { enum clip_case form; uint32_t first, last; int valid; } cases[] = {
        {CLIP_ELEMENT, 1, 8, 1}, {CLIP_ARRAY, 1, 8, 1}, {CLIP_SPARSE, 2, 2, 1},
        {CLIP_TOO_MANY, 9, 9, 0}, {CLIP_INTEGER, 1, 1, 0}, {CLIP_DYNAMIC, 2, 2, 0},
        {CLIP_OOB, 2, 2, 0}, {CLIP_UNUSED, 1, 1, 0}, {CLIP_PARTIAL, 2, 2, 0}, {CLIP_CULL, 1, 1, 0},
    };
    for (size_t test = 0; test < sizeof cases / sizeof cases[0]; test++) {
        for (uint32_t count = cases[test].first; count <= cases[test].last; count++) {
            size_t n = add_clip(w, in, nw, cases[test].form, expanded, count);
            CHECK(n, "clip fixture generation"); if (!n) break;
            uint32_t *cs = vka_memu_cs(w, n, &cn, err, sizeof err);
            if (!cases[test].valid) {
                CHECK(!cs && err[0], "unsupported clip form %d refused", cases[test].form);
                free(cs); continue;
            }
            CHECK(cs && count_op(cs, cn, 62) == count_op(base, bn, 62) + count, "expected %u extra arena stores (%s)", count, err);
            CHECK(cs && count_op(cs, cn, 17) == count_op(base, bn, 17), "no extra compute capabilities");
            // spirv-val 2025.1 rejects even the original point fixture's CullPrimitiveEXT array under Vulkan.
            // Check that input in its assembly environment. All generated shaders must pass Vulkan 1.3.
            CHECK(validate_env(w, n, "clip_in", points ? "spv1.4" : "vulkan1.3"), "clip mesh input valid");
            CHECK(cs && validate(cs, cn, "clip_cs"), "clip compute shader valid");
            free(cs);
            if (!vka_memu_layout_of(w, n, &L, err, sizeof err)) { CHECK(0, "clip layout (%s)", err); continue; }
            uint32_t rec[32] = {0}; vka_memu_rec_mesh(&L, rec);
            CHECK(L.clip_count == count && L.indexed == !(points || expanded) && L.vw == (points ? 5u : expanded ? 8u : 12u) + count, "clip words after vertex attributes");
            CHECK(rec[VKA_MEMU_R_VSTRIDE] == (points ? 32 * (11 + count) : expanded ? 64 * (15 + count) : 64 * (12 + count)), "clip vertex stride");
            uint32_t *vs = vka_memu_vs(&L, &vn, err, sizeof err);
            CHECK(vs && clip_vs_block(vs, vn, points), "vertex clip output block (%s)", err);
            CHECK(vs && count_op(vs, vn, 62) == 1 + points + L.nvloc + L.nploc + (int)count, "one vertex store per distance");
            CHECK(vs && validate(vs, vn, "clip_vs"), "clip vertex shader valid");
            free(vs);
        }
    }
    free(base); free(w);
}

int main(void) {
    g_val = system("spirv-val --version >/dev/null 2>&1") == 0;
    t_order();
    t_feeds();
    t_clip(MEMU_MESH_TRI, sizeof MEMU_MESH_TRI / 4, 0, 0);
    t_clip(MEMU_MESH_TRI, sizeof MEMU_MESH_TRI / 4, 0, 1);
    t_clip(MEMU_MESH_PTS, sizeof MEMU_MESH_PTS / 4, 1, 0);
    char err[256]; vka_memu_layout L; size_t on;
    // The layouts
    CHECK(vka_memu_layout_of(MEMU_MESH_TRI, sizeof MEMU_MESH_TRI / 4, &L, err, sizeof err), "triangle mesh layout (%s)", err);
    CHECK(!L.task && L.max_v == 64 && L.max_p == 126 && !L.points && L.nvloc == 2 && L.vloc[0] == 0 && L.vloc[1] == 2 && !L.nploc && L.vw == 12 && L.indexed && L.payload_words == 8 && L.threads == 32,
          "triangle mesh: 64 / 126, locations 0 and 2, 12 words a vertex, indexed, 8 payload words (v %u p %u n %d vw %u idx %d pl %u)", L.max_v, L.max_p, L.nvloc, L.vw, L.indexed, L.payload_words);
    uint32_t rec[32] = {0}; vka_memu_rec_mesh(&L, rec);
    CHECK(rec[VKA_MEMU_R_VSTRIDE] == 64 * 12 && rec[VKA_MEMU_R_PSTRIDE] == 126 * 3 && rec[VKA_MEMU_R_DRAWV] == 378 && (rec[VKA_MEMU_R_FLAGS] & VKA_MEMU_F_INDEXED), "indexed record words");
    CHECK(vka_memu_layout_of(MEMU_MESH_PTS, sizeof MEMU_MESH_PTS / 4, &L, err, sizeof err), "points mesh layout (%s)", err);
    CHECK(L.points && L.point_size && L.cull && L.nploc == 1 && L.ploc[0] == 1 && !L.nvloc && L.vw == 5 && L.pw == 6 && !L.indexed && !L.payload_words,
          "points mesh: point size, cull, per-primitive location 1, 5 words a vertex, 6 a point, expanded (vw %u pw %u)", L.vw, L.pw);
    memset(rec, 0, sizeof rec); vka_memu_rec_mesh(&L, rec);
    CHECK(rec[VKA_MEMU_R_VSTRIDE] == 32 * 5 + 32 * 6 && rec[VKA_MEMU_R_VSTRIDE] == rec[VKA_MEMU_R_PSTRIDE] && rec[VKA_MEMU_R_DRAWV] == 32 && (rec[VKA_MEMU_R_FLAGS] & VKA_MEMU_F_INTERLEAVED), "interleaved record words");
    CHECK(vka_memu_layout_of(MEMU_TASK, sizeof MEMU_TASK / 4, &L, err, sizeof err) && L.task && L.payload_words == 8, "task layout (%s)", err);
    CHECK(!vka_memu_layout_of(MEMU_FS_PRIM, sizeof MEMU_FS_PRIM / 4, &L, err, sizeof err), "a pixel shader is no task or mesh module");
    // The conversions
    convert(MEMU_MESH_TRI, sizeof MEMU_MESH_TRI / 4, 0, "mesh_tri", &L);
    convert(MEMU_MESH_PTS, sizeof MEMU_MESH_PTS / 4, 0, "mesh_pts", &L);
    convert(MEMU_TASK, sizeof MEMU_TASK / 4, 0, "task", &L);
    {   // the converted triangle mesh stores every word of its outputs into the arena: 4 (position) + 1 (z again) + 4 (location 0) + 1 (location 2's component) + 3 (indices)
        size_t n; uint32_t *o = vka_memu_cs(MEMU_MESH_TRI, sizeof MEMU_MESH_TRI / 4, &n, err, sizeof err);
        CHECK(o && count_op(o, n, 62) >= 13, "13 word stores into the arena at least (%d stores)", o ? count_op(o, n, 62) : -1);
        int bind = 0; for (size_t i = 5; o && i < n; i += o[i] >> 16) if ((o[i] & 0xffff) == 71 && o[i + 2] == 33 && (o[i + 3] == VKA_MEMU_ARENA_BINDING || o[i + 3] == VKA_MEMU_REC_BINDING)) bind++;
        CHECK(bind == 2, "the arena and the records bound at VKA_MEMU_ARENA_BINDING / _REC_BINDING");
        // position invariance: each floating-point result NoContraction, once (the fixture's OpFMul, and its OpFAdd that already was)
        CHECK(o && count_dec(o, n, 42) == 2, "the OpFMul and the OpFAdd NoContraction, each once (%d)", o ? count_dec(o, n, 42) : -1);
        free(o);
    }
    {   // the pixel shader made flat
        uint32_t *o = vka_memu_fs_flat(MEMU_FS_PRIM, sizeof MEMU_FS_PRIM / 4, &on, err, sizeof err);
        CHECK(o && count_dec(o, on, 5271) == 0 && count_dec(o, on, 14) == 1 && count_op(o, on, 10) == 0, "per-primitive input made flat, the extension dropped (%s)", err);
        if (o) CHECK(validate(o, on, "fs_flat"), "flat pixel shader valid");
        free(o);
        o = vka_memu_fs_flat(MEMU_MESH_TRI, sizeof MEMU_MESH_TRI / 4, &on, err, sizeof err);
        CHECK(!o && !err[0], "a module without per-primitive inputs: nothing to do");
    }
    // A real library (DM_VK_MEMU_LIB)
    const char *lp = getenv("DM_VK_MEMU_LIB"); g_out = getenv("DM_VK_MEMU_OUT");
    if (lp) {
        vka_shlib S; CHECK(vka_shlib_open(&S, lp, NULL, NULL, NULL, NULL, err, sizeof err), "%s: %s", lp, err);
        int nt = 0, nm = 0, nf = 0, bad = 0, refused = 0, nidx = 0, npts = 0, nprim = 0;
        for (uint32_t i = 0; S.h && i < S.h->entry_count; i++) {
            const dmsh_vk_entry *e = &S.ent[i];
            int ts = e->stage == DMSH_VK_STAGE_TS, ms = e->stage == DMSH_VK_STAGE_MS, fs = e->stage == DMSH_VK_STAGE_FS && (e->flags & DMSH_VK_F_MESH_PRIM);
            if (!ts && !ms && !fs) continue;
            const dmsh_vk_module *m = vka_shlib_module(&S, e, DMSH_VK_MOD_BASE); if (!m) continue;
            size_t nb; uint32_t *w = vka_shlib_spirv(&S, m, &nb, err, sizeof err); if (!w) { bad++; continue; }
            char tag[64]; snprintf(tag, sizeof tag, "%s_%016llx", ts ? "ts" : ms ? "ms" : "fs", (unsigned long long)e->key);
            if (fs) { nf++; uint32_t *o = vka_memu_fs_flat(w, nb / 4, &on, err, sizeof err); if (!o || !validate(o, on, tag)) { bad++; if (!o) printf("  %s: %s\n", tag, err); } if (o) { dump(tag, "in", w, nb / 4); dump(tag, "flat", o, on); } free(o); }
            else {
                for (int gl = 0; gl < 2; gl++) {
                    if (gl && !(e->flags & DMSH_VK_F_GL_DEPTH)) break;
                    char t2[80]; snprintf(t2, sizeof t2, "%s_gl%d", tag, gl);
                    vka_memu_layout L2; char e2[256];
                    if (!vka_memu_layout_of(w, nb / 4, &L2, e2, sizeof e2)) { refused++; if (refused <= 8) printf("  %s refused: %s\n", tag, e2); break; }
                    if (!gl) { if (ts) nt++; else { nm++; nidx += L2.indexed; npts += L2.points; nprim += L2.nploc > 0; } }
                    if (!convert(w, nb / 4, gl, gl ? t2 : tag, &L2)) bad++;
                }
            }
            free(w);
        }
        printf("t_android_memu: %s: %d task and %d mesh modules converted (%d indexed, %d points, %d with per-primitive values), %d pixel shaders made flat; %d refused, %d failed\n",
               lp, nt, nm, nidx, npts, nprim, nf, refused, bad);
        CHECK(!bad, "every module of the library converts and validates");
        vka_shlib_close(&S);
    }
    printf("t_android_memu: %s%s\n", g_fail ? "FAILED" : "ok", g_val ? "" : " (no spirv-val: structure only)");
    return g_fail ? 1 : 0;
}
