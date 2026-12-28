// the Android replay's transform feedback, the part with no Vulkan in it (dm/gfx/vk_android/vka_tf_spv.c): the capture layout read from a control section, and
// the rewrite that makes a vertex module capture it, on the graphics selftest's vertex shader (one float vec4 output at Location 0), checked by structure and, when
// spirv-val is on the PATH, by validation; and the geometry captures' staging and copy-back helpers. DM_VK_SPV_DIR=<folder of .spv vertex modules> also rewrites each
// of those to capture its lowest vec4 output and validates it
#include "../../gfx/vk_android/vka_tf.h"
#include "../../gfx/vk_android/vka_selftest_spv.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static int have_val(void) { return system("spirv-val --version >/dev/null 2>&1") == 0; }
static int validate(const uint32_t *w, size_t n, const char *tag) {
    const char *td = getenv("TMPDIR"); char path[512]; snprintf(path, sizeof path, "%s/t_tf_XXXXXX", td && *td ? td : "/tmp");
    int fd = mkstemp(path);
    if (fd < 0) return 0;
    FILE *f = fdopen(fd, "wb");
    if (!f) { close(fd); remove(path); return 0; }
    size_t written = fwrite(w, sizeof *w, n, f);
    if (fclose(f) != 0 || written != n) { remove(path); return 0; }
    char cmd[700]; snprintf(cmd, sizeof cmd, "spirv-val --target-env vulkan1.3 %s", path);
    int r = system(cmd); remove(path);
    if (r) printf("  spirv-val failed on %s\n", tag);
    return r == 0;
}
static int count_op(const uint32_t *w, size_t n, uint32_t op) { int k = 0; for (size_t i = 5; i < n; i += w[i] >> 16) { if (!(w[i] >> 16)) break; k += (w[i] & 0xffff) == op; } return k; }
// The value of decoration dec on any id, counted (an OpDecorate of 4 words), and the last value seen
static int count_dec(const uint32_t *w, size_t n, uint32_t dec, uint32_t value) {
    int k = 0; for (size_t i = 5; i < n; i += w[i] >> 16) { if (!(w[i] >> 16)) break; k += w[i] == (4u << 16 | 71) && w[i + 2] == dec && w[i + 3] == value; } return k; }

// A control section as GLSLC writes the fields read here: the strides at +0x6dc, the output counts at +0x6e8, each buffer's locations at +0xdc and components at +0x4dc
static void ctl_buf(uint8_t *c, int b, uint16_t stride, int n, const uint8_t *loc, const uint8_t *comp) {
    memcpy(c + 0x6dc + 2 * b, &stride, 2); c[0x6e8 + b] = (uint8_t)n;
    for (int i = 0; i < n; i++) { c[0xdc + 0x80 * b + i] = (uint8_t)(0x20 + loc[i]); c[0x4dc + 0x80 * b + i] = comp[i]; }
}
static void t_layout(void) {
    static uint8_t c[0x880]; vka_tf_layout L; uint32_t magic = 0x98761234u;
    memset(c, 0, sizeof c); memcpy(c, &magic, 4);
    CHECK(vka_tf_layout_read(c, sizeof c, &L) == 0, "no strides: no capture");
    CHECK(vka_tf_layout_read(c, 0x100, &L) == 0 && vka_tf_layout_read(NULL, 0, &L) == 0, "a short or missing section: no capture");
    ctl_buf(c, 0, 12, 1, (uint8_t[]){3}, (uint8_t[]){3});                       // one output a stream (Pokemon Legends: Z-A)
    ctl_buf(c, 2, 28, 3, (uint8_t[]){0, 7, 31}, (uint8_t[]){4, 1, 2});          // three interleaved
    CHECK(vka_tf_layout_read(c, sizeof c, &L) == 1, "a layout of two buffers is read");
    CHECK(L.stride[0] == 12 && L.n[0] == 1 && L.loc[0][0] == 3 && L.comp[0][0] == 3, "buffer 0: location 3, three components");
    CHECK(!L.stride[1] && !L.n[1] && !L.stride[3], "buffers 1 and 3 unused");
    CHECK(L.stride[2] == 28 && L.n[2] == 3 && L.loc[2][1] == 7 && L.comp[2][1] == 1 && L.loc[2][2] == 31 && L.comp[2][2] == 2, "buffer 2: three outputs in order");
    uint16_t bad = 16; memcpy(c + 0x6dc, &bad, 2);
    CHECK(vka_tf_layout_read(c, sizeof c, &L) == -1, "a stride that is not its components' bytes: unknown form");
    ctl_buf(c, 0, 12, 1, (uint8_t[]){3}, (uint8_t[]){3}); c[0xdc] = 0x07;
    CHECK(vka_tf_layout_read(c, sizeof c, &L) == -1, "an output that is no generic: unknown form");
    c[0xdc] = 0x23; c[0x4dc] = 5;
    CHECK(vka_tf_layout_read(c, sizeof c, &L) == -1, "five components: unknown form");
    c[0x4dc] = 3; c[0x6e8] = 0;
    CHECK(vka_tf_layout_read(c, sizeof c, &L) == -1, "a stride with no outputs: unknown form");
    c[0x6e8] = 1; uint32_t v2 = 0xc9; memcpy(c + 4, &v2, 4);
    CHECK(vka_tf_layout_read(c, sizeof c, &L) == 0, "an NVN2 section with an empty capture range (+0xc4 == +0xc8): no capture");
}
// An NVN2 capture range built from its fields, in the form vka_tf_spv.c nvn2_layout reads: the record count 1, u16 bytes per vertex, a byte 0 and the component
// count, one byte per component (0x20 + 4 x generic output + component) for n outputs (loc[i], comp[i] components from x on), as many zeros and as many ones, then
// zeros to a multiple of 8 bytes. Returns its bytes
static size_t nvn2_rec(uint8_t *r, int n, const uint8_t *loc, const uint8_t *comp) {
    unsigned nc = 0;
    for (int i = 0; i < n; i++) for (unsigned k = 0; k < comp[i]; k++) r[8 + nc++] = (uint8_t)(0x20 + 4 * loc[i] + k);
    uint32_t one = 1; uint16_t stride = (uint16_t)(4 * nc);
    memcpy(r, &one, 4); memcpy(r + 4, &stride, 2); r[6] = 0; r[7] = (uint8_t)nc;
    memset(r + 8 + nc, 0, nc); memset(r + 8 + 2 * nc, 1, nc);
    size_t e = 8 + 3 * (size_t)nc, end = (e + 7) & ~(size_t)7;
    memset(r + e, 0, end - e);
    return end;
}
static size_t nvn2_sec(uint8_t *c, uint32_t len, uint32_t a, const uint8_t *rec, size_t n) {   // a section of len bytes with the capture range rec at a; its end
    memset(c, 0, len); uint32_t magic = 0x98761234u, ver = 0xc9; memcpy(c, &magic, 4); memcpy(c + 4, &ver, 4); memcpy(c + 0x98, &len, 4);
    memcpy(c + a, rec, n);
    uint32_t e = a + (uint32_t)n; memcpy(c + 0xc4, &a, 4); memcpy(c + 0xc8, &e, 4);
    return e;
}
static void t_nvn2(void) {
    static uint8_t c[0x400], r172[0x100], r52[0x100]; vka_tf_layout L;
    // 172 bytes a vertex: output 0 xyz, outputs 1 to 10 whole (43 components); 52 bytes: outputs 0 to 2 whole, output 3 x (13 components)
    const uint8_t loc11[11] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10}, comp11[11] = {3, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4}, comp4[4] = {4, 4, 4, 1};
    size_t n172 = nvn2_rec(r172, 11, loc11, comp11), n52 = nvn2_rec(r52, 4, loc11, comp4);
    CHECK(n172 == 0x90 && n52 == 0x30 && r172[7] == 43 && r52[7] == 13, "built records: 0x90 and 0x30 bytes, 43 and 13 components");
    size_t e = nvn2_sec(c, 0x170, 0xe0, r172, n172);
    CHECK(e == 0x170 && vka_tf_layout_read(c, 0x170, &L) == 1, "the 172-byte layout is read");
    int ok = L.stride[0] == 172 && L.n[0] == 11 && L.loc[0][0] == 0 && L.comp[0][0] == 3 && !L.stride[1] && !L.n[1];
    for (int k = 1; k < 11; k++) ok &= L.loc[0][k] == k && L.comp[0][k] == 4;
    CHECK(ok, "172: output 0 xyz, outputs 1 to 10 whole, buffer 0 only");
    CHECK(vka_tf_layout_read(c, 0x16f, &L) == -1 && !L.stride[0], "a range past the readable length: a form not known, nothing kept");
    c[0xe7] = 0x2c; CHECK(vka_tf_layout_read(c, 0x170, &L) == -1, "a component count that does not match the bytes: a form not known");
    c[0xe7] = 0x2b; c[0xe0] = 2; CHECK(vka_tf_layout_read(c, 0x170, &L) == -1, "two records: a form not known");
    c[0xe0] = 1; c[0xe6] = 1; CHECK(vka_tf_layout_read(c, 0x170, &L) == -1, "a non-zero byte before the count: a form not known");
    c[0xe6] = 0; c[0xe8 + 43] = 1; CHECK(vka_tf_layout_read(c, 0x170, &L) == -1, "a non-zero byte in the zeros: a form not known");
    c[0xe8 + 43] = 0; c[0xe8 + 5] = 0x2a; CHECK(vka_tf_layout_read(c, 0x170, &L) == -1, "an output's components out of order: a form not known");
    c[0xe8 + 5] = 0x26; CHECK(vka_tf_layout_read(c, 0x170, &L) == 1, "restored: read again");
    uint32_t bad = 0xc0; memcpy(c + 0xc4, &bad, 4); CHECK(vka_tf_layout_read(c, 0x170, &L) == -1, "a range inside the fixed fields: a form not known");
    e = nvn2_sec(c, 0x108, 0xd8, r52, n52);
    CHECK(e == 0x108 && vka_tf_layout_read(c, 0x108, &L) == 1, "the 52-byte layout is read");
    CHECK(L.stride[0] == 52 && L.n[0] == 4 && L.loc[0][2] == 2 && L.comp[0][2] == 4 && L.loc[0][3] == 3 && L.comp[0][3] == 1, "52: outputs 0 to 2 whole, output 3 x");
    nvn2_sec(c, 0xd8, 0xd8, r52, 0); CHECK(vka_tf_layout_read(c, 0xd8, &L) == 0, "an empty range (0xd8 section): no capture");
    CHECK(vka_tf_layout_read(c, 0x40, &L) == 0, "a section shorter than its fixed fields: no capture");
}
static const uint32_t SPV_T_GS[] = {
    0x07230203, 0x00010600, 0x00070000, 0x00000017, 0x00000000, 0x00020011, 0x00000001, 0x00020011, 0x00000002, 0x0003000e,
    0x00000000, 0x00000001, 0x0008000f, 0x00000003, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002, 0x00000003, 0x00000004,
    0x00030010, 0x00000001, 0x00000016, 0x00040010, 0x00000001, 0x00000000, 0x00000001, 0x00030010, 0x00000001, 0x0000001b,
    0x00040010, 0x00000001, 0x0000001a, 0x00000004, 0x00040047, 0x00000002, 0x0000001e, 0x00000000, 0x00040047, 0x00000003,
    0x0000001e, 0x00000001, 0x00040047, 0x00000004, 0x0000001e, 0x00000000, 0x00020013, 0x00000005, 0x00030021, 0x00000006,
    0x00000005, 0x00030016, 0x00000007, 0x00000020, 0x00040017, 0x00000008, 0x00000007, 0x00000004, 0x00040015, 0x00000009,
    0x00000020, 0x00000000, 0x0004002b, 0x00000009, 0x0000000a, 0x00000003, 0x00040015, 0x0000000b, 0x00000020, 0x00000001,
    0x0004002b, 0x0000000b, 0x0000000c, 0x00000000, 0x0004002b, 0x0000000b, 0x0000000d, 0x00000001, 0x0004001c, 0x0000000e,
    0x00000008, 0x0000000a, 0x00040020, 0x0000000f, 0x00000001, 0x0000000e, 0x00040020, 0x00000010, 0x00000001, 0x00000008,
    0x00040020, 0x00000011, 0x00000003, 0x00000008, 0x0004003b, 0x0000000f, 0x00000004, 0x00000001, 0x0004003b, 0x00000011,
    0x00000002, 0x00000003, 0x0004003b, 0x00000011, 0x00000003, 0x00000003, 0x00050036, 0x00000005, 0x00000001, 0x00000000,
    0x00000006, 0x000200f8, 0x00000012, 0x00050041, 0x00000010, 0x00000013, 0x00000004, 0x0000000c, 0x0004003d, 0x00000008,
    0x00000014, 0x00000013, 0x0003003e, 0x00000002, 0x00000014, 0x0003003e, 0x00000003, 0x00000014, 0x000100da, 0x00050041,
    0x00000010, 0x00000015, 0x00000004, 0x0000000d, 0x0004003d, 0x00000008, 0x00000016, 0x00000015, 0x0003003e, 0x00000002,
    0x00000016, 0x0003003e, 0x00000003, 0x00000016, 0x000100da, 0x000100db, 0x000100fd, 0x00010038
};
static const uint32_t SPV_T_GS_STREAM[] = {
    0x07230203, 0x00010600, 0x00070000, 0x00000017, 0x00000000, 0x00020011, 0x00000001, 0x00020011, 0x00000002, 0x00020011,
    0x00000036, 0x0003000e, 0x00000000, 0x00000001, 0x0008000f, 0x00000003, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002,
    0x00000003, 0x00000004, 0x00030010, 0x00000001, 0x00000016, 0x00040010, 0x00000001, 0x00000000, 0x00000001, 0x00030010,
    0x00000001, 0x0000001b, 0x00040010, 0x00000001, 0x0000001a, 0x00000004, 0x00040047, 0x00000002, 0x0000001e, 0x00000000,
    0x00040047, 0x00000003, 0x0000001e, 0x00000001, 0x00040047, 0x00000004, 0x0000001e, 0x00000000, 0x00020013, 0x00000005,
    0x00030021, 0x00000006, 0x00000005, 0x00030016, 0x00000007, 0x00000020, 0x00040017, 0x00000008, 0x00000007, 0x00000004,
    0x00040015, 0x00000009, 0x00000020, 0x00000000, 0x0004002b, 0x00000009, 0x0000000a, 0x00000003, 0x00040015, 0x0000000b,
    0x00000020, 0x00000001, 0x0004002b, 0x0000000b, 0x0000000c, 0x00000000, 0x0004002b, 0x0000000b, 0x0000000d, 0x00000001,
    0x0004001c, 0x0000000e, 0x00000008, 0x0000000a, 0x00040020, 0x0000000f, 0x00000001, 0x0000000e, 0x00040020, 0x00000010,
    0x00000001, 0x00000008, 0x00040020, 0x00000011, 0x00000003, 0x00000008, 0x0004003b, 0x0000000f, 0x00000004, 0x00000001,
    0x0004003b, 0x00000011, 0x00000002, 0x00000003, 0x0004003b, 0x00000011, 0x00000003, 0x00000003, 0x00050036, 0x00000005,
    0x00000001, 0x00000000, 0x00000006, 0x000200f8, 0x00000012, 0x00050041, 0x00000010, 0x00000013, 0x00000004, 0x0000000c,
    0x0004003d, 0x00000008, 0x00000014, 0x00000013, 0x0003003e, 0x00000002, 0x00000014, 0x0003003e, 0x00000003, 0x00000014,
    0x000200dc, 0x0000000d, 0x00050041, 0x00000010, 0x00000015, 0x00000004, 0x0000000d, 0x0004003d, 0x00000008, 0x00000016,
    0x00000015, 0x0003003e, 0x00000002, 0x00000016, 0x0003003e, 0x00000003, 0x00000016, 0x000100da, 0x000100db, 0x000100fd,
    0x00010038
};
// A geometry module (triangles in, up to 4 points out, two emits, vec4 outputs at locations 0 and 1): location 0 as xyz and location 1 whole into buffer 0
static void t_rewrite_gs(int val) {
    size_t n = sizeof SPV_T_GS / 4, on = 0; char err[256];
    vka_tf_layout L = {.stride = {28}, .n = {2}, .loc = {{0, 1}}, .comp = {{3, 4}}};
    uint32_t *o = vka_spv_xfb_gs(SPV_T_GS, n, &L, 16, 1024, &on, err, sizeof err);
    CHECK(o, "geometry module not rewritten: %s", err);
    if (o) {
        CHECK(o[5] == (2u << 16 | 17) && o[6] == 53, "the TransformFeedback capability comes first");
        CHECK(count_op(o, on, 16) == count_op(SPV_T_GS, n, 16) + 1, "one more execution mode (Xfb)");
        CHECK(count_op(o, on, 59) == count_op(SPV_T_GS, n, 59) + 1, "one new variable: location 0's xyz (location 1 is captured where it is)");
        CHECK(count_op(o, on, 62) == count_op(SPV_T_GS, n, 62) + count_op(SPV_T_GS, n, 218), "a store of the new variable before each emit");
        CHECK(count_op(o, on, 218) == 2 && count_op(o, on, 253) == count_op(SPV_T_GS, n, 253), "the emits and the return kept");
        CHECK(count_dec(o, on, 36, 0) == 2 && count_dec(o, on, 37, 28) == 2, "XfbBuffer 0 and XfbStride 28 on both captured variables");
        CHECK(count_dec(o, on, 35, 0) == 1 && count_dec(o, on, 35, 12) == 1, "Offsets 0 (the copy) and 12 (location 1 in place)");
        CHECK(count_dec(o, on, 30, 2) == 1 && count_op(o, on, 46) == 0, "the copy takes the free location 2; no zeros");
        if (val) CHECK(validate(o, on, "geometry module with capture"), "valid SPIR-V");
        free(o);
    }
    vka_tf_layout L2 = {.stride = {16}, .n = {1}, .loc = {{2}}, .comp = {{4}}};
    CHECK(!vka_spv_xfb_gs(SPV_T_GS, n, &L2, 16, 1024, &on, err, sizeof err) && strstr(err, "not written"), "a location the geometry shader does not write: refused, not zeros (%s)", err);
    CHECK(!vka_spv_xfb_gs(SPV_T_GS_STREAM, sizeof SPV_T_GS_STREAM / 4, &L, 16, 1024, &on, err, sizeof err) && strstr(err, "stream"), "a stream emit: refused (%s)", err);
    CHECK(!vka_spv_xfb_gs(SPV_T_GS, n, &L, 16, 50, &on, err, sizeof err) && strstr(err, "geometry output components"), "past the total output components: refused (%s)", err);
    CHECK(!vka_spv_xfb_gs(SPV_TRI_VERT, sizeof SPV_TRI_VERT / 4, &L, 16, 1024, &on, err, sizeof err) && strstr(err, "geometry entry point"), "a vertex module as a geometry one: refused");
    CHECK(!vka_spv_xfb(SPV_T_GS, n, &L, 16, &on, err, sizeof err) && strstr(err, "vertex entry point"), "a geometry module as a vertex one: refused");
    CHECK(!vka_spv_xfb_gs(SPV_T_GS, n - 4, &L, 16, 1024, &on, err, sizeof err), "a cut geometry module is refused");
}
static void t_rewrite(int val) {
    size_t n = sizeof SPV_TRI_VERT / 4, on = 0; char err[256];
    // location 0 (the module's vec4) as xyz into buffer 0; all of it, its x, and two components of location 5 (which the module lacks) into buffer 1
    vka_tf_layout L = {.stride = {12, 28}, .n = {1, 3}, .loc = {{0}, {0, 0, 5}}, .comp = {{3}, {4, 1, 2}}};
    uint32_t *o = vka_spv_xfb(SPV_TRI_VERT, n, &L, 16, &on, err, sizeof err);
    CHECK(o, "selftest vertex shader not rewritten: %s", err);
    if (o) {
        CHECK(o[3] > SPV_TRI_VERT[3] && on > n, "bound and size grow (%u → %u)", SPV_TRI_VERT[3], o[3]);
        CHECK(o[5] == (2u << 16 | 17) && o[6] == 53, "the TransformFeedback capability comes first");
        CHECK(count_op(o, on, 16) == count_op(SPV_TRI_VERT, n, 16) + 1, "one more execution mode (Xfb)");
        CHECK(count_op(o, on, 59) == count_op(SPV_TRI_VERT, n, 59) + 4, "four new variables");
        CHECK(count_op(o, on, 62) == count_op(SPV_TRI_VERT, n, 62) + 4 * count_op(SPV_TRI_VERT, n, 253), "a store of each before each return");
        CHECK(count_op(o, on, 46) == count_op(SPV_TRI_VERT, n, 46) + 1, "zeros for the output the module lacks");
        CHECK(count_dec(o, on, 36, 0) == 1 && count_dec(o, on, 36, 1) == 3, "XfbBuffer 0 once, 1 three times");
        CHECK(count_dec(o, on, 37, 12) == 1 && count_dec(o, on, 37, 28) == 3, "XfbStride 12 and 28");
        CHECK(count_dec(o, on, 35, 0) == 2 && count_dec(o, on, 35, 16) == 1 && count_dec(o, on, 35, 20) == 1, "Offsets 0, 0, 16, 20");
        CHECK(count_dec(o, on, 30, 1) == count_dec(SPV_TRI_VERT, n, 30, 1) + 1 && count_dec(o, on, 30, 4) == 1, "the new outputs take the free locations 1 to 4");
        if (val) CHECK(validate(o, on, "selftest vertex with capture"), "valid SPIR-V");
        size_t on2 = 0; CHECK(!vka_spv_xfb(o, on, &L, 16, &on2, err, sizeof err), "a module that already captures is refused");
        free(o);
    }
    CHECK(!vka_spv_xfb(SPV_TRI_VERT, n, &L, 3, &on, err, sizeof err) && err[0], "no free location below the limit: refused (%s)", err);
    CHECK(!vka_spv_xfb(SPV_TRI_FRAG, sizeof SPV_TRI_FRAG / 4, &L, 16, &on, err, sizeof err), "a module with no vertex entry point is refused");
    vka_tf_layout none = {0};
    CHECK(!vka_spv_xfb(SPV_TRI_VERT, n, &none, 16, &on, err, sizeof err), "nothing to capture: refused");
    uint32_t *cut = malloc(n * 4); memcpy(cut, SPV_TRI_VERT, n * 4);
    CHECK(!vka_spv_xfb(cut, n - 3, &L, 16, &on, err, sizeof err), "a cut module is refused (the sanitizers check the reads)");
    cut[3] = 4; o = vka_spv_xfb(cut, n, &L, 16, &on, err, sizeof err); free(o);   // ids past the bound: not read out of range
    free(cut);
}
// Geometry captures' staging and copy back (vka_tf.h): the run checks that refuse a capture, the storage-buffer window, the split into dispatches, the budget, the
// fence stamps of retired staging and slots, the choice of a slot to give to another control buffer, and the copy pass's model (only bytes below the counter written)
static void t_gs_runs(void) {
    CHECK(vka_tf_gs_run_check(0, 4096, 4096, 256) == 0, "a whole placed, aligned range: copied");
    CHECK(vka_tf_gs_run_check(0, 0, 4096, 0) == 1, "an unplaced part: refused as a hole");
    CHECK(vka_tf_gs_run_check(0, 4096, 4096, 258) == 2, "a guest offset not word-aligned: refused");
    CHECK(vka_tf_gs_run_check(2, 4094, 4096, 256) == 2, "a run starting inside a word: refused");
    CHECK(vka_tf_gs_run_check(0, 1026, 4096, 256) == 3, "a run ending inside a word before the range's end: refused");
    CHECK(vka_tf_gs_run_check(1024, 3070, 4094, 256) == 0, "the range's last run may end inside a word (the copy stops at whole words)");
    uint64_t bo, bl, w;
    CHECK(vka_tf_gs_window(0x1234, 64, 256, 1u << 27, &bo, &bl, &w) && bo == 0x1200 && bl == 0x34 + 64 && w == 0x34 / 4, "window from the aligned offset below");
    CHECK(vka_tf_gs_window(0x1000, 64, 0, 1u << 27, &bo, &bl, &w) && bo == 0x1000 && w == 0, "alignment 0 taken as 1");
    CHECK(!vka_tf_gs_window(0x10, 1u << 27, 256, 1u << 27, &bo, &bl, &w), "a window past maxStorageBufferRange: refused");
    CHECK(vka_tf_gs_window(0, (uint64_t)32 << 20, 256, 1u << 27, &bo, &bl, &w) && bl == (uint64_t)32 << 20, "a 32 MiB run fits the guaranteed range");
    CHECK(!vka_tf_gs_window(0, 0, 256, 1u << 27, &bo, &bl, &w), "an empty run: no window");
}
static void t_gs_split(void) {
    uint64_t first, bytes, len = VKA_TF_GS_BUF_MAX, sum = 0; uint32_t i = 0, mg = 65535;   // (maxComputeWorkGroupCount[0]'s guaranteed minimum)
    for (; vka_tf_gs_part(len, mg, i, &first, &bytes); i++) {
        CHECK(first == sum && bytes && (bytes + 3) / 4 <= (uint64_t)mg * 64, "part %u: contiguous and at most %u groups of 64 words", i, mg);
        sum += bytes;
    }
    CHECK(i == 3 && sum == len, "32 MiB in groups of 64 words, at most 65535 groups a dispatch: 3 dispatches covering it (%u, %llu)", i, (unsigned long long)sum);
    CHECK(vka_tf_gs_part(len, 1u << 20, 0, &first, &bytes) && bytes == len && !vka_tf_gs_part(len, 1u << 20, 1, &first, &bytes), "a large limit: one dispatch");
    CHECK(vka_tf_gs_part(6, 65535, 0, &first, &bytes) && bytes == 6, "a run of 6 bytes: one part (two words, the second clamped by the count)");
    CHECK(!vka_tf_gs_part(0, 65535, 0, &first, &bytes), "an empty run: no dispatch");
    CHECK(vka_tf_gs_part(1024, 1, 3, &first, &bytes) && first == 768 && bytes == 256 && !vka_tf_gs_part(1024, 1, 4, &first, &bytes), "one group a dispatch: 256 bytes each");
}
static void t_gs_budget(void) {
    uint64_t M = 1 << 20;
    CHECK(VKA_TF_GS_BUDGET == 4 * VKA_TF_GS_BUF_MAX, "the budget holds four buffers at the per-buffer cap");
    CHECK(vka_tf_gs_budget_ok(0, 4 * 32 * M, VKA_TF_GS_BUDGET), "a capture of four 32 MiB buffers fits alone");
    CHECK(!vka_tf_gs_budget_ok(1, 4 * 32 * M, VKA_TF_GS_BUDGET), "one byte more: refused");
    CHECK(vka_tf_gs_budget_ok(704 << 10, 69 << 10, VKA_TF_GS_BUDGET), "the measured peak and its largest buffer: far within");
    CHECK(!vka_tf_gs_budget_ok(0, 129 * M, VKA_TF_GS_BUDGET), "a need past the budget alone: refused (no wrap)");
    CHECK(!vka_tf_gs_budget_ok(UINT64_MAX, 1, VKA_TF_GS_BUDGET), "held past the budget: refused (no wrap)");
}
static void t_gs_fence(void) {
    // A staging buffer retired while the submission being recorded names it: fence 0, never done, until that submission's commit stamps it
    uint64_t f = 0;
    CHECK(!vka_tf_gs_done(f, 0) && !vka_tf_gs_done(f, UINT64_MAX), "fence 0 (not stamped) is never done");
    f = vka_tf_gs_stamp(f, 12);
    CHECK(f == 12 && !vka_tf_gs_done(f, 11) && vka_tf_gs_done(f, 12) && vka_tf_gs_done(f, 13), "stamped 12: done once the GPU passed 12");
    CHECK(vka_tf_gs_stamp(f, 12) == 12, "the same fence again (a parked submission's second commit): unchanged");
    CHECK(vka_tf_gs_stamp(f, 9) == 12, "an earlier fence (a commit of a reserved, lower value): never lowered");
    CHECK(vka_tf_gs_stamp(f, 20) == 20, "a later commit that named it: the later fence");
    // The fence a replaced staging buffer is retired with
    CHECK(vka_tf_gs_retire_fence(1, 30) == 0, "its slot named since the last commit: 0, stamped by the coming commit");
    CHECK(vka_tf_gs_retire_fence(0, 30) == 30, "not named since the last commit: the slot's fence");
    CHECK(vka_tf_gs_retire_fence(0, 0) == 0, "a slot never stamped: 0 (never done until a commit stamps it)");
    // Geometry captures on only with the key and the copy pass's SPIR-V in the build
    CHECK(vka_tf_gs_on(1, 1) && !vka_tf_gs_on(1, 0) && !vka_tf_gs_on(0, 1) && !vka_tf_gs_on(0, 0), "key x header: on only with both");
}
static void t_gs_evict(void) {
    vka_tf_gs_age s[4] = {{0, 0, 10, 100}, {0, 0, 10, 50}, {1, 0, 10, 0}, {0, 1, 10, 0}};   // idle since 100; idle since 50; open; named since the last commit
    CHECK(vka_tf_gs_evict_pick(s, 4, 10, 700, 600) == 1, "the least recently used idle slot whose fence is done (%d)", vka_tf_gs_evict_pick(s, 4, 10, 700, 600));
    CHECK(vka_tf_gs_evict_pick(s, 4, 10, 649, 600) == -1, "none idle for 600 frames yet: none");
    CHECK(vka_tf_gs_evict_pick(s, 4, 9, 2000, 600) == -1, "fences not done: none");
    vka_tf_gs_age z[1] = {{0, 0, 0, 0}};
    CHECK(vka_tf_gs_evict_pick(z, 1, 100, 5000, 600) == -1, "a slot never stamped (fence 0): never given away");
    vka_tf_gs_age o[2] = {{1, 0, 1, 0}, {0, 1, 1, 0}};
    CHECK(vka_tf_gs_evict_pick(o, 2, 100, 5000, 600) == -1, "open or named since the last commit: never given away");
    vka_tf_gs_age t[1] = {{0, 0, 1, 900}};
    CHECK(vka_tf_gs_evict_pick(t, 1, 100, 800, 600) == -1, "a last use after the frame asked for: not idle");
}
static void t_gs_copy(void) {
    uint32_t src[64], dst[64];
    for (int i = 0; i < 64; i++) src[i] = 0x1000u + (uint32_t)i;
    for (int i = 0; i < 64; i++) dst[i] = 0xdeadbeefu;
    CHECK(vka_tf_gs_copy_ref(src, dst, 0, 256, 0, 256) == 0 && dst[0] == 0xdeadbeefu, "count 0: nothing written");
    CHECK(vka_tf_gs_copy_ref(src, dst, 40, 256, 0, 256) == 10 && dst[9] == 0x1009u && dst[10] == 0xdeadbeefu, "count 40: words 0-9 only, the game's bytes after them kept");
    for (int i = 0; i < 64; i++) dst[i] = 0xdeadbeefu;
    CHECK(vka_tf_gs_copy_ref(src, dst, 1000, 100, 0, 256) == 25 && dst[24] == 0x1018u && dst[25] == 0xdeadbeefu, "a count past the bound size: clamped to it");
    for (int i = 0; i < 64; i++) dst[i] = 0xdeadbeefu;
    CHECK(vka_tf_gs_copy_ref(src, dst, 1000, 102, 0, 102) == 25 && dst[25] == 0xdeadbeefu, "a size inside a word: whole words only");
    for (int i = 0; i < 64; i++) dst[i] = 0xdeadbeefu;
    CHECK(vka_tf_gs_copy_ref(src, dst, 120, 256, 64, 64) == 14 && dst[0] == 0x1010u && dst[13] == 0x101du && dst[14] == 0xdeadbeefu, "a later run: from its base, up to the count");
    CHECK(vka_tf_gs_copy_ref(src, dst, 60, 256, 64, 64) == 0, "a run wholly past the count: nothing written");
}
// Real modules: each vertex module of the folder captures its lowest float vec4 output as xyz, and all its vec4 outputs interleaved
static void t_dir(const char *dir, int val) {
    DIR *d = opendir(dir); if (!d) { printf("DM_VK_SPV_DIR %s: not a folder\n", dir); g_fail++; return; }
    int made = 0, refused = 0; struct dirent *e;
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name); if (l < 5 || strcmp(e->d_name + l - 4, ".spv")) continue;
        char p[1024]; snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        FILE *f = fopen(p, "rb"); if (!f) continue;
        fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
        uint32_t *w = malloc((size_t)sz + 4); size_t n = fread(w, 4, (size_t)sz / 4, f); fclose(f);
        // (the module's outputs, found as the rewrite finds them)
        uint8_t locd[4096] = {0}; uint32_t fl = 0, v4 = 0, pv4[8] = {0}, np = 0, outs = 0;
        for (size_t i = 5; i < n && (w[i] >> 16); i += w[i] >> 16) {
            uint32_t op = w[i] & 0xffff;
            if (op == 71 && w[i + 2] == 30 && w[i + 1] < 4096 && w[i + 3] < 32) locd[w[i + 1]] = (uint8_t)(w[i + 3] + 1);
            if (op == 22 && w[i + 2] == 32) fl = w[i + 1];
            if (op == 23 && w[i + 2] == fl && w[i + 3] == 4) v4 = w[i + 1];
            if (op == 32 && w[i + 2] == 3 && w[i + 3] == v4 && np < 8) pv4[np++] = w[i + 1];
            if (op == 59 && w[i + 3] == 3 && w[i + 2] < 4096 && locd[w[i + 2]]) for (uint32_t k = 0; k < np; k++) if (pv4[k] == w[i + 1]) outs |= 1u << (locd[w[i + 2]] - 1);
            if (op == 54) break;
        }
        int gs = 0; for (size_t i = 5; i < n && (w[i] >> 16); i += w[i] >> 16) if ((w[i] & 0xffff) == 15 && w[i + 1] == 3) gs = 1;
        if (outs && gs) {   // a geometry module: the particle form (its lowest output as xyz, then each other one whole), into buffer 0
            vka_tf_layout L = {0}; unsigned off = 0;
            for (int b = 0; b < 32 && L.n[0] < VKA_TF_OUTS; b++) if (outs >> b & 1) { L.loc[0][L.n[0]] = (uint8_t)b; L.comp[0][L.n[0]] = L.n[0] ? 4 : 3; off += 4u * L.comp[0][L.n[0]++]; }
            L.stride[0] = (uint16_t)off;
            size_t on = 0; char err[256]; uint32_t *o = vka_spv_xfb_gs(w, n, &L, 32, 1024, &on, err, sizeof err);
            if (!o) { refused++; printf("  %s (geometry): refused: %s\n", e->d_name, err); }
            else { made++; printf("  %s (geometry): %u outputs, stride %u: rewritten\n", e->d_name, L.n[0], off); if (val) CHECK(validate(o, on, e->d_name), "%s: valid SPIR-V", e->d_name); free(o); }
        } else if (outs) {
            vka_tf_layout L = {0}; int first = __builtin_ctz(outs);
            L.stride[0] = 12; L.n[0] = 1; L.loc[0][0] = (uint8_t)first; L.comp[0][0] = 3;
            for (int b = 0; b < 32 && L.n[1] < 6; b++) if (outs >> b & 1) { L.loc[1][L.n[1]] = (uint8_t)b; L.comp[1][L.n[1]++] = 4; }
            L.stride[1] = (uint16_t)(16 * L.n[1]);
            size_t on = 0; char err[256]; uint32_t *o = vka_spv_xfb(w, n, &L, 32, &on, err, sizeof err);
            if (!o) { refused++; printf("  %s: refused: %s\n", e->d_name, err); }
            else { made++; if (val) CHECK(validate(o, on, e->d_name), "%s: valid SPIR-V", e->d_name); free(o); }
        }
        free(w);
    }
    closedir(d);
    printf("DM_VK_SPV_DIR: %d modules rewritten, %d refused\n", made, refused);
    CHECK(made > 0, "no module of the folder was rewritten");
}
// Draws by byte count: only a DrawTransformFeedback draw (its record's mark) at a control buffer + 16; an ordinary indirect draw that reads the same address keeps its own
// arguments (vka_tf_bc_ctl; vka_tf.c vka_tf_bytecount)
static void t_bc_mark(void) {
    uint64_t ctl = 0, c0 = 0x80001000;
    CHECK(vka_tf_bc_ctl(1, c0 + 16, &ctl) == 1 && ctl == c0, "a marked draw at a control + 16: that control's byte count");
    ctl = 7; CHECK(vka_tf_bc_ctl(0, c0 + 16, &ctl) == 0 && ctl == 7, "an ordinary indirect draw at a control + 16 is not redirected");
    CHECK(vka_tf_bc_ctl(0, c0 + 32, &ctl) == 0 && vka_tf_bc_ctl(0, 0, &ctl) == 0, "an ordinary indirect draw elsewhere, a direct draw: not redirected");
    CHECK(vka_tf_bc_ctl(1, 8, &ctl) == 0 && vka_tf_bc_ctl(1, 0, &ctl) == 0, "a marked draw below 16: no control");
}
// A geometry capture's slot and the control buffer's DrawTransformFeedback, through the slot steps vka_tf.c calls (vka_tf_gs_bc_begin at Begin, _capture at a
// geometry capture, _end at End / Pause with gs_state_end's result, _pick in vka_tf_bytecount) and the records it writes (vka_tf_gs_args after a geometry End's
// counters, vka_tf_vs_record at a vertex capture's End / Pause). bc_draw is vka_draw.c's use of the pick: 1 by the byte count, -1 skipped, 0 the ordinary indirect
// draw of the control's arguments at + 16
typedef struct { vka_tf_gs_bc bc; uint32_t mask, ctl[8]; } bc_t;
enum { BC_COUNTER = -2, BC_SKIP = -1 };
static void bc_geom_end(bc_t *t, int copied) { vka_tf_gs_bc_end(&t->bc, copied); if (copied == 1) vka_tf_gs_args(t->ctl + 4); }   // (the counters at + 0 not modelled)
static void bc_vert_end(bc_t *t, uint32_t verts) { uint64_t off[4] = {(uint64_t)verts * 16, 0, 0, 0}; vka_tf_gs_bc_end(&t->bc, t->bc.ncap ? 1 : -1); vka_tf_vs_record(off, verts, t->ctl); }
static int bc_draw(const bc_t *t) { int p = vka_tf_gs_bc_pick(&t->bc, t->mask); return p > 0 ? BC_COUNTER : p < 0 ? BC_SKIP : (int)t->ctl[4]; }
static void bc_geom(bc_t *t) { t->mask = 1; vka_tf_gs_bc_begin(&t->bc); vka_tf_gs_bc_capture(&t->bc); bc_geom_end(t, 1); }   // Begin, a geometry capture, End
static void t_bc_vs(void) {
    bc_t t; memset(&t, 0, sizeof t);
    bc_geom(&t);
    CHECK(bc_draw(&t) == BC_COUNTER, "after a geometry capture: DrawTransformFeedback by its byte count");
    vka_tf_gs_bc_begin(&t.bc); bc_vert_end(&t, 12);   // the reported case: a vertex-only capture of 12 vertices reusing the control
    CHECK(bc_draw(&t) == 12, "a vertex-only capture reusing a geometry capture's control: the draw reads its record, 12 vertices (got %d)", bc_draw(&t));
    CHECK(t.ctl[4] == 12 && t.ctl[5] == 1 && t.ctl[6] == 0 && t.ctl[7] == 0 && t.ctl[0] == 192, "the record: 12 vertices, 1 instance, first 0, base 0");
    bc_geom(&t); vka_tf_gs_bc_begin(&t.bc); bc_vert_end(&t, 12);   // Pause with the record, Resume (the slot's steps take none), End with nothing since
    vka_tf_gs_bc_end(&t.bc, -1);
    CHECK(bc_draw(&t) == 12, "a vertex capture's Pause, Resume, an empty End: the draw reads the Pause's record, 12 vertices (got %d)", bc_draw(&t));
    bc_geom(&t); t.ctl[4] = 12; t.ctl[5] = 1;   // a valid record the game (or a fixture) wrote, and a Begin / End on the control that captured nothing
    vka_tf_gs_bc_begin(&t.bc); vka_tf_gs_bc_end(&t.bc, -1);
    CHECK(bc_draw(&t) == 12, "a record not written by a capture, an empty Begin / End: the draw reads it, 12 vertices (got %d)", bc_draw(&t));
    bc_geom(&t); vka_tf_gs_bc_begin(&t.bc); vka_tf_gs_bc_end(&t.bc, -1);   // an empty Begin / End after a geometry End: its 0 vertices
    CHECK(bc_draw(&t) == 0, "an empty Begin / End after a geometry capture: 0 vertices (got %d)", bc_draw(&t));
    vka_tf_gs_bc_begin(&t.bc); vka_tf_gs_bc_capture(&t.bc); bc_geom_end(&t, 0);
    CHECK(bc_draw(&t) == BC_SKIP, "a geometry capture whose copy back was dropped: skipped");
    vka_tf_gs_bc_begin(&t.bc); vka_tf_gs_bc_capture(&t.bc); vka_tf_gs_bc_end(&t.bc, -1);
    CHECK(bc_draw(&t) == BC_COUNTER, "a geometry End with no command buffer (counters kept): by the byte count");
    vka_tf_gs_bc_begin(&t.bc); vka_tf_gs_bc_capture(&t.bc); bc_vert_end(&t, 12);
    CHECK(bc_draw(&t) == BC_COUNTER, "geometry and vertex captures since one Begin: by the byte count, as before");
}
// Two control buffers A and B and the capture in effect, as vka_tf_state steps them: Begin, Resume (vka_tf_gs_resume_slot), a geometry capture (the slot of the
// Begin's control, a new one if it has none; its slot in effect), a vertex capture (its record at the End / Pause), End and Pause (vka_tf_gs_end_slot,
// vka_tf_gs_bc_clear, the two slots' swap, vka_tf_gs_stopped, then the copy back of the slot it names: gs_state_end, counted in copies; a Pause keeps its capture in effect). own: the
// control a slot is kept under (-1 none); sopen: captures not yet ended; draw is vka_tf_bytecount's choice for a control, else its record
enum { MA, MB, MSLOT = 4 };
typedef struct { vka_tf_gs_bc bc[MSLOT]; uint32_t mask[MSLOT], rec[2][8], verts; int own[MSLOT], sopen[MSLOT], nslot, open, paused, cur, ctl, vert, copies, drops; } bc2_t;
static int m_slot(const bc2_t *m, int c) { for (int i = 0; i < m->nslot; i++) if (m->own[i] == c) return i; return -1; }
static void m_init(bc2_t *m) { memset(m, 0, sizeof *m); for (int i = 0; i < MSLOT; i++) m->own[i] = -1; m->cur = -1; }
static void m_begin(bc2_t *m, int c) { int k = m_slot(m, c); m->open = 1; m->paused = 0; m->ctl = c; m->cur = -1; m->vert = 0; if (k >= 0) vka_tf_gs_bc_begin(&m->bc[k]); }
static void m_resume(bc2_t *m, int c) { int k = m_slot(m, c); m->open = 1; m->paused = 0; m->ctl = c; m->cur = vka_tf_gs_resume_slot(k, k >= 0 ? m->bc[k].ncap : 0); }
static void m_geom(bc2_t *m) {
    int k = m_slot(m, m->ctl);
    if (k < 0) { k = m->nslot++; m->own[k] = m->ctl; }   // (as gs_capture: a slot not yet used; one left without a control is not taken again)
    m->mask[k] = 1; vka_tf_gs_bc_capture(&m->bc[k]); m->sopen[k] = 1; m->cur = k;
}
static void m_vert(bc2_t *m, uint32_t verts) { m->vert = 1; m->verts = verts; }
static void m_stop(bc2_t *m, int c, int pause) {   // End (pause 0) / Pause (1) naming control c
    int k = m_slot(m, c), clear, j = vka_tf_gs_end_slot(m->open, m->paused, m->cur, k, k >= 0 && m->sopen[k], &clear);
    if (clear) { if (m->sopen[k] && m->bc[k].ncap) m->drops++; vka_tf_gs_bc_clear(&m->bc[k]); m->sopen[k] = 0; if (j >= 0) m->own[k] = m->own[j]; }
    if (j >= 0) m->own[j] = c;
    vka_tf_gs_stopped(pause, &m->open, &m->paused, &m->cur);
    if (j >= 0) {
        int copied = m->bc[j].ncap ? 1 : -1;
        m->sopen[j] = 0;
        if (copied == 1) { m->copies++; vka_tf_gs_args(m->rec[c] + 4); }
        vka_tf_gs_bc_end(&m->bc[j], copied);
    }
    if (m->vert) { uint64_t off[4] = {(uint64_t)m->verts * 16, 0, 0, 0}; vka_tf_vs_record(off, m->verts, m->rec[c]); m->vert = 0; }
}
static void m_end(bc2_t *m, int c) { m_stop(m, c, 0); }
static void m_pause(bc2_t *m, int c) { m_stop(m, c, 1); }
static int m_draw(const bc2_t *m, int c) { int k = m_slot(m, c), p = k >= 0 ? vka_tf_gs_bc_pick(&m->bc[k], m->mask[k]) : 0; return p > 0 ? BC_COUNTER : p < 0 ? BC_SKIP : (int)m->rec[c][4]; }
static void t_bc_two(void) {
    bc2_t m;
    m_init(&m); m_begin(&m, MA); m_geom(&m); m_end(&m, MA);   // the reviewer's case: a geometry capture on A, then a vertex-only Begin B / End A of 12 vertices
    CHECK(m.copies == 1 && m_draw(&m, MA) == BC_COUNTER, "a geometry capture on A: copied back once, A drawn by its byte count");
    m_begin(&m, MB); m_vert(&m, 12); m_end(&m, MA);
    CHECK(m.copies == 1, "a vertex-only Begin B / End A: A's earlier geometry slot is not copied back again (copies %d)", m.copies);
    CHECK(m_draw(&m, MA) == 12, "a vertex-only Begin B / End A: A's draw reads the new record, 12 vertices (got %d)", m_draw(&m, MA));
    CHECK(m_draw(&m, MB) == 0, "B, never ended: its record (got %d)", m_draw(&m, MB));
    m_init(&m); m_begin(&m, MA); m_geom(&m); m_end(&m, MA);   // the same with nothing captured: A reads the 0 vertices its geometry End wrote, as an empty End on A does
    m_begin(&m, MB); m_end(&m, MA);
    CHECK(m.copies == 1 && m_draw(&m, MA) == 0, "an empty Begin B / End A after a geometry capture on A: not copied again, 0 vertices (got %d)", m_draw(&m, MA));
    m_init(&m); m_begin(&m, MA); m_geom(&m); m_end(&m, MA);   // a vertex-only Begin B, Pause B (its record goes to B), End A: the Pause's capture is still in effect
    m_begin(&m, MB); m_vert(&m, 12); m_pause(&m, MB); m_end(&m, MA);
    CHECK(m.copies == 1, "a vertex-only Begin B / Pause B / End A: A's earlier geometry slot is not copied back again (copies %d)", m.copies);
    CHECK(m_draw(&m, MA) == 0 && m_draw(&m, MB) == 12, "a vertex-only Begin B / Pause B / End A: A reads its own record, 0 (got %d), B 12 (got %d)", m_draw(&m, MA), m_draw(&m, MB));
    m_init(&m); m_begin(&m, MA); m_geom(&m); m_end(&m, MA); m_end(&m, MA);   // a second End of A with nothing in effect
    CHECK(m.copies == 1 && m_draw(&m, MA) == BC_COUNTER, "a second End A: nothing copied again (copies %d), A still by its byte count", m.copies);
    m_init(&m); m_begin(&m, MA); m_geom(&m); m_end(&m, MB);   // the mirror: a geometry Begin A / End B, its slot kept under B
    CHECK(m.copies == 1 && m_draw(&m, MB) == BC_COUNTER && m_slot(&m, MA) < 0, "a geometry Begin A / End B: B drawn by the byte count, A has no slot");
    for (int f = 0; f < 2; f++) { m_begin(&m, MA); m_geom(&m); m_end(&m, MB); }   // ... frame after frame: the two slots swap controls, no third slot is taken
    CHECK(m.copies == 3 && m.nslot == 2 && m_draw(&m, MB) == BC_COUNTER && m_draw(&m, MA) == 0, "a geometry Begin A / End B for three frames: 2 slots (got %d), B by the byte count", m.nslot);
    m_init(&m); m_begin(&m, MB); m_geom(&m); m_end(&m, MB); m_begin(&m, MA); m_geom(&m); m_end(&m, MB);   // ... where B held a geometry slot of its own
    CHECK(m.copies == 2 && m_draw(&m, MB) == BC_COUNTER && m_slot(&m, MB) == 1 && m_slot(&m, MA) == 0 && m_draw(&m, MA) == 0, "a geometry Begin A / End B over B's own slot: B drawn by A's capture's count, A reads its record");
    m_init(&m); m_begin(&m, MA); m_geom(&m); m_end(&m, MA); m_begin(&m, MB); m_vert(&m, 12); m_end(&m, MB);   // a vertex-only Begin / End B while A holds a geometry slot
    CHECK(m.copies == 1 && m_draw(&m, MA) == BC_COUNTER && m_draw(&m, MB) == 12, "a vertex-only Begin / End B: A still by its byte count, B 12 vertices");
    m_init(&m); m_begin(&m, MA); m_geom(&m); m_pause(&m, MA); m_resume(&m, MA); m_end(&m, MA);   // a geometry Pause / Resume / End of A: the same slot goes on
    CHECK(m.copies == 2 && m_draw(&m, MA) == BC_COUNTER, "a geometry Pause / Resume / End of A: by the byte count (copies %d)", m.copies);
    m_init(&m); m_begin(&m, MA); m_geom(&m); m_pause(&m, MA); m_end(&m, MA);   // a geometry Pause and End of A with no Resume: copied back at both, as before
    CHECK(m.copies == 2 && m_draw(&m, MA) == BC_COUNTER, "a geometry Pause / End of A: by the byte count (copies %d)", m.copies);
    m_init(&m); m_begin(&m, MB); m_geom(&m); m_pause(&m, MB); m_resume(&m, MB); m_end(&m, MA);   // a geometry Pause on B, Resume B, End A: kept under A, as for a Begin B
    CHECK(m.copies == 2 && m_draw(&m, MA) == BC_COUNTER && m_slot(&m, MB) < 0 && m_draw(&m, MB) == 0, "a geometry Pause B / Resume B / End A: A drawn by the byte count, B reads its Pause's 0");
    m_init(&m); m_begin(&m, MA); m_geom(&m); m_begin(&m, MB); m_end(&m, MA);   // a Begin B while A's geometry capture is open, End A: A's open capture is dropped
    CHECK(m.copies == 0 && m.drops == 1 && m_draw(&m, MA) == 0, "a geometry Begin A, Begin B, End A: A's open capture dropped (drops %d), not copied back", m.drops);
    m_init(&m); m_begin(&m, MA); m_geom(&m); m_begin(&m, MB); m_end(&m, MB); m_end(&m, MA);   // ... ended by B: then a later End A with nothing in effect still copies A's
    CHECK(m.copies == 1 && m_draw(&m, MA) == BC_COUNTER, "a geometry Begin A, Begin / End B, End A: A's captures not yet ended are copied back at End A (copies %d)", m.copies);
}
int main(void) {
    int val = have_val();
    if (!val) printf("spirv-val not on the PATH: structure checks only\n");
    t_layout(); t_nvn2(); t_rewrite(val); t_rewrite_gs(val); t_gs_runs(); t_gs_split(); t_gs_budget(); t_gs_fence(); t_gs_evict(); t_gs_copy(); t_bc_mark(); t_bc_vs(); t_bc_two();
    const char *dir = getenv("DM_VK_SPV_DIR"); if (dir && *dir) t_dir(dir, val);
    if (g_fail) { printf("t_android_tf: %d FAILED\n", g_fail); return 1; }
    printf("t_android_tf: ok\n");
    return 0;
}
