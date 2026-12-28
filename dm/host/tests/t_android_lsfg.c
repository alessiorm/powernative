// SPDX-License-Identifier: GPL-3.0-or-later
//
// Loader regression test for dm/gfx/vk_android/lsfg/lsfg_dll.c with a stubbed lsfg_dxbc_to_spirv:
// - Full DXBC (LSFG 4) load: 25 performance + 23 quality modules, bindings renumbered in (set, binding) order.
// - Optional quality translation failure (first, middle, last, or invalid/NULL SPIR-V output): preserves all 25
//   performance modules, rolls back and frees partial quality modules, sets quality = 0, returns LSFG_OK.
// - Required performance translation failure: frees everything, returns LSFG_TRANSLATION_FAILED.
// - Native FP16 SPIR-V (+49) path (LSFG 3): never invokes the DXBC translator.
// - Mixed DLL (native SPIR-V performance + failing DXBC quality): preserves all 25 native performance modules.
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../../gfx/vk_android/lsfg/lsfg.h"
#include "../../gfx/vk_android/lsfg/lsfg_dxbc.h"

#define SPIRV_MAGIC 0x07230203u
#define DXBC_MAGIC 0x43425844u
#define QUALITY_FIRST (280u - LSFG_QUALITY_DELTA)
#define QUALITY_LAST (302u - LSFG_QUALITY_DELTA)

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// Stub control
enum { STUB_OK = 0, STUB_FAIL, STUB_BAD_MAGIC, STUB_TOO_SHORT, STUB_NULL_OUT };
static int g_dxbc_calls;
static uint32_t g_fault_id;
static int g_fault_mode;

// Minimal SPIR-V module with two OpDecorate DescriptorSet / Binding pairs in reverse order:
//   %1: set=1, binding=5  -> should become binding 1
//   %2: set=0, binding=7  -> should become binding 0
// Followed by OpFunction so renumber() stops cleanly.
static const uint32_t k_spirv_words[] = {
    SPIRV_MAGIC, 0x00010300u, 0u, 16u, 0u,
    (4u << 16) | 71u, 1u, 34u, 1u,   // OpDecorate %1 DescriptorSet 1
    (4u << 16) | 71u, 1u, 33u, 5u,   // OpDecorate %1 Binding 5
    (4u << 16) | 71u, 2u, 34u, 0u,   // OpDecorate %2 DescriptorSet 0
    (4u << 16) | 71u, 2u, 33u, 7u,   // OpDecorate %2 Binding 7
    (5u << 16) | 54u, 3u, 4u, 0u, 5u // OpFunction
};
enum {
    SPV_BIND_VAR1_OFF = 5 + 4 + 3,   // word index of binding literal for %1
    SPV_BIND_VAR2_OFF = 5 + 12 + 3,  // word index of binding literal for %2
    SPV_NWORDS = sizeof k_spirv_words / sizeof k_spirv_words[0]
};

static uint32_t *dup_spirv(size_t *out_bytes) {
    uint32_t *w = malloc(sizeof k_spirv_words);
    if (!w) abort();
    memcpy(w, k_spirv_words, sizeof k_spirv_words);
    if (out_bytes) *out_bytes = sizeof k_spirv_words;
    return w;
}

int lsfg_dxbc_to_spirv(const uint8_t *dxbc, size_t size, uint32_t **out_words, uint32_t *out_word_count) {
    g_dxbc_calls++;
    if (!dxbc || size < 8 || !out_words || !out_word_count) return -1;
    uint32_t id = 0;
    memcpy(&id, dxbc + 4, 4);
    if (g_fault_mode != STUB_OK && id == g_fault_id) {
        if (g_fault_mode == STUB_FAIL) return -1;
        if (g_fault_mode == STUB_NULL_OUT) { *out_words = NULL; *out_word_count = 16; return 0; }
        if (g_fault_mode == STUB_TOO_SHORT) {
            uint32_t *w = malloc(4 * sizeof(uint32_t));
            if (!w) abort();
            w[0] = SPIRV_MAGIC; w[1] = 0; w[2] = 0; w[3] = 0;
            *out_words = w; *out_word_count = 4; return 0;
        }
        if (g_fault_mode == STUB_BAD_MAGIC) {
            uint32_t *w = dup_spirv(NULL);
            w[0] = 0xDEADBEEFu;
            *out_words = w; *out_word_count = SPV_NWORDS; return 0;
        }
    }
    *out_words = dup_spirv(NULL);
    *out_word_count = SPV_NWORDS;
    return 0;
}

static void reset_stub(uint32_t fault_id, int fault_mode) {
    g_dxbc_calls = 0;
    g_fault_id = fault_id;
    g_fault_mode = fault_mode;
}

static void perf_ids(uint32_t out[LSFG_NMODULES]) {
    int k = 0;
    out[k++] = LSFG_SH_MIPMAPS;
    out[k++] = LSFG_SH_GENERATE;
    for (uint32_t id = 280; id <= 302; id++) out[k++] = id;
}

static void wr16(uint8_t *p, size_t off, uint16_t v) { memcpy(p + off, &v, 2); }
static void wr32(uint8_t *p, size_t off, uint32_t v) { memcpy(p + off, &v, 4); }

typedef struct { uint32_t id; const uint8_t *data; size_t size; } rc_item;

// Builds a minimal PE32+ image with one .rsrc section containing type=10 (RCDATA) entries.
static int write_synth_dll(const char *path, const rc_item *items, size_t nitems) {
    const uint32_t pe_off = 0x80;
    const uint32_t coff_size = 20;
    const uint32_t opt_size = 240; // PE32+
    const uint32_t rsrc_va = 0x1000;
    const uint32_t rsrc_raw = 0x200;

    // Resource directory layout inside .rsrc:
    //   0: root dir (1 entry: type 10 -> name dir)
    //   name_dir: 1 dir + nitems entries
    //   lang_dirs: nitems * (1 dir + 1 entry)
    //   data_entries: nitems * 16 bytes
    //   payloads: aligned to 4 bytes
    uint32_t off_root = 0;
    uint32_t off_name = off_root + 16 + 8;
    uint32_t off_langs = off_name + 16 + (uint32_t)nitems * 8;
    uint32_t off_data_entries = off_langs + (uint32_t)nitems * (16 + 8);
    uint32_t off_payload = off_data_entries + (uint32_t)nitems * 16;
    size_t total_payload = 0;
    for (size_t i = 0; i < nitems; i++) total_payload += (items[i].size + 3u) & ~3u;
    size_t rsrc_size = off_payload + total_payload;
    size_t img_size = rsrc_raw + rsrc_size;
    uint8_t *buf = calloc(1, img_size);
    if (!buf) return -1;

    // DOS + PE32+ + single .rsrc section
    wr16(buf, 0, 0x5A4Du);
    wr32(buf, 0x3C, pe_off);
    wr32(buf, pe_off, 0x00004550u);
    wr16(buf, pe_off + 4 + 2, 1);           // NumberOfSections
    wr16(buf, pe_off + 4 + 16, opt_size);   // SizeOfOptionalHeader
    size_t opt = pe_off + 4 + coff_size;
    wr16(buf, opt, 0x020Bu);                // PE32+
    wr32(buf, opt + 112 + 2 * 8, rsrc_va);  // Resource Directory RVA
    wr32(buf, opt + 112 + 2 * 8 + 4, (uint32_t)rsrc_size);
    size_t sec = opt + opt_size;
    static const uint8_t rsrc_name[8] = {'.', 'r', 's', 'r', 'c', 0, 0, 0};
    memcpy(buf + sec, rsrc_name, sizeof rsrc_name);
    wr32(buf, sec + 8, (uint32_t)rsrc_size);
    wr32(buf, sec + 12, rsrc_va);
    wr32(buf, sec + 16, (uint32_t)rsrc_size);
    wr32(buf, sec + 20, rsrc_raw);

    uint8_t *rs = buf + rsrc_raw;
    // Root directory: 1 ID entry (RCDATA = 10)
    wr16(rs, off_root + 14, 1);
    wr32(rs, off_root + 16, 10u);
    wr32(rs, off_root + 20, 0x80000000u | off_name);
    // Name directory
    wr16(rs, off_name + 14, (uint16_t)nitems);
    uint32_t cur_pay = off_payload;
    for (size_t i = 0; i < nitems; i++) {
        uint32_t ldir = off_langs + (uint32_t)i * 24;
        uint32_t dent = off_data_entries + (uint32_t)i * 16;
        wr32(rs, off_name + 16 + i * 8, items[i].id);
        wr32(rs, off_name + 16 + i * 8 + 4, 0x80000000u | ldir);
        wr16(rs, ldir + 14, 1);
        wr32(rs, ldir + 16, 1033u);
        wr32(rs, ldir + 20, dent);
        wr32(rs, dent, rsrc_va + cur_pay);
        wr32(rs, dent + 4, (uint32_t)items[i].size);
        if (items[i].size) memcpy(rs + cur_pay, items[i].data, items[i].size);
        cur_pay += (uint32_t)((items[i].size + 3u) & ~3u);
    }

    FILE *f = fopen(path, "wb");
    int ok = f && fwrite(buf, 1, img_size, f) == img_size;
    if (f && fclose(f) != 0) ok = 0;
    free(buf);
    return ok ? 0 : -1;
}

static void make_dxbc_payload(uint8_t out[8], uint32_t id) {
    wr32(out, 0, DXBC_MAGIC);
    wr32(out, 4, id);
}

static size_t build_items(rc_item items[LSFG_NMODULES_ALL], uint8_t dxbc_buf[LSFG_NMODULES_ALL][8], int with_quality, int native_perf, int native_qual, uint32_t skip_id) {
    uint32_t pids[LSFG_NMODULES];
    perf_ids(pids);
    size_t n = 0;
    for (int i = 0; i < LSFG_NMODULES; i++) {
        if (pids[i] == skip_id) continue;
        if (native_perf) {
            items[n++] = (rc_item){pids[i] + LSFG_NATIVE_FP16_OFFSET, (const uint8_t *)k_spirv_words, sizeof k_spirv_words};
        } else {
            make_dxbc_payload(dxbc_buf[n], pids[i]);
            items[n] = (rc_item){pids[i], dxbc_buf[n], 8};
            n++;
        }
    }
    if (with_quality) {
        for (uint32_t id = QUALITY_FIRST; id <= QUALITY_LAST; id++) {
            if (id == skip_id) continue;
            if (native_qual) {
                items[n++] = (rc_item){id + LSFG_NATIVE_FP16_OFFSET, (const uint8_t *)k_spirv_words, sizeof k_spirv_words};
            } else {
                make_dxbc_payload(dxbc_buf[n], id);
                items[n] = (rc_item){id, dxbc_buf[n], 8};
                n++;
            }
        }
    }
    return n;
}

static void check_module_renumbered(const lsfg_modules *m, uint32_t id, const char *label) {
    const lsfg_module *mod = lsfg_module_get(m, id);
    CHECK(mod != NULL, "%s: missing module %u", label, id);
    if (!mod) return;
    CHECK(mod->words != NULL && mod->nwords == SPV_NWORDS && mod->words[0] == SPIRV_MAGIC,
          "%s: module %u invalid SPIR-V (nwords=%u)", label, id, mod->nwords);
    if (mod->words && mod->nwords == SPV_NWORDS) {
        // %1 had (set=1, binding=5) -> 1; %2 had (set=0, binding=7) -> 0
        CHECK(mod->words[SPV_BIND_VAR1_OFF] == 1u && mod->words[SPV_BIND_VAR2_OFF] == 0u,
              "%s: module %u bindings not renumbered (%u, %u)", label, id, mod->words[SPV_BIND_VAR1_OFF], mod->words[SPV_BIND_VAR2_OFF]);
    }
}

static void check_perf_only(const lsfg_modules *m, const char *label) {
    uint32_t pids[LSFG_NMODULES];
    perf_ids(pids);
    CHECK(m->n == LSFG_NMODULES && m->quality == 0, "%s: got n=%d quality=%d, want n=%d quality=0", label, m->n, m->quality, LSFG_NMODULES);
    for (int i = 0; i < LSFG_NMODULES; i++) check_module_renumbered(m, pids[i], label);
    for (uint32_t id = QUALITY_FIRST; id <= QUALITY_LAST; id++) CHECK(lsfg_module_get(m, id) == NULL, "%s: unexpected quality module %u", label, id);
    for (int i = LSFG_NMODULES; i < LSFG_NMODULES_ALL; i++) {
        CHECK(m->m[i].words == NULL && m->m[i].id == 0 && m->m[i].nwords == 0, "%s: slot %d not cleared after rollback", label, i);
    }
}

int main(void) {
    const char *dir = getenv("TMPDIR");
    if (!dir || !*dir) dir = "/tmp";
    char path[512];
    int sn = snprintf(path, sizeof path, "%s/t_android_lsfg_XXXXXX", dir);
    if (sn <= 0 || (size_t)sn >= sizeof path) return 2;
    int fd = mkstemp(path);
    if (fd < 0) { perror("mkstemp"); return 2; }
    close(fd);

    rc_item items[LSFG_NMODULES_ALL];
    uint8_t dxbc_buf[LSFG_NMODULES_ALL][8];
    uint32_t pids[LSFG_NMODULES];
    perf_ids(pids);
    lsfg_modules mods;

    // 1. Full LSFG 4 DXBC: 25 perf + 23 quality succeed.
    CHECK(write_synth_dll(path, items, build_items(items, dxbc_buf, 1, 0, 0, 0)) == 0, "write full dxbc");
    reset_stub(0, STUB_OK);
    CHECK(lsfg_dll_load(path, &mods) == LSFG_OK, "full dxbc load");
    CHECK(mods.n == LSFG_NMODULES_ALL && mods.quality == 1 && g_dxbc_calls == LSFG_NMODULES_ALL,
          "full dxbc: n=%d quality=%d calls=%d", mods.n, mods.quality, g_dxbc_calls);
    for (int i = 0; i < LSFG_NMODULES; i++) check_module_renumbered(&mods, pids[i], "full dxbc");
    for (uint32_t id = QUALITY_FIRST; id <= QUALITY_LAST; id++) check_module_renumbered(&mods, id, "full dxbc");
    lsfg_modules_free(&mods);

    // 2. Optional quality DXBC failure at first, middle, and last quality IDs: performance set stays intact.
    static const struct { uint32_t id; int mode; int want_calls; const char *name; } qfaults[] = {
        {QUALITY_FIRST, STUB_FAIL, LSFG_NMODULES + 1, "quality first fail"},
        {260u, STUB_FAIL, LSFG_NMODULES + 4, "quality mid fail"},
        {QUALITY_LAST, STUB_FAIL, LSFG_NMODULES_ALL, "quality last fail"},
        {261u, STUB_BAD_MAGIC, LSFG_NMODULES + 5, "quality bad magic"},
        {262u, STUB_TOO_SHORT, LSFG_NMODULES + 6, "quality too short"},
        {263u, STUB_NULL_OUT, LSFG_NMODULES + 7, "quality null out"},
    };
    for (size_t i = 0; i < sizeof qfaults / sizeof *qfaults; i++) {
        reset_stub(qfaults[i].id, qfaults[i].mode);
        CHECK(lsfg_dll_validate(path) == LSFG_OK, "%s validate", qfaults[i].name);
        CHECK(lsfg_dll_load(path, &mods) == LSFG_OK, "%s load", qfaults[i].name);
        CHECK(g_dxbc_calls == qfaults[i].want_calls, "%s calls=%d want=%d", qfaults[i].name, g_dxbc_calls, qfaults[i].want_calls);
        check_perf_only(&mods, qfaults[i].name);
        lsfg_modules_free(&mods);
    }

    // 3. Required performance DXBC failure still fails the load cleanly and frees all prior modules.
    static const uint32_t pfaults[] = {LSFG_SH_MIPMAPS, 280u, 302u};
    for (size_t i = 0; i < sizeof pfaults / sizeof *pfaults; i++) {
        reset_stub(pfaults[i], STUB_FAIL);
        CHECK(lsfg_dll_load(path, &mods) == LSFG_TRANSLATION_FAILED, "perf fail %u", pfaults[i]);
        CHECK(mods.n == 0 && mods.quality == 0, "perf fail %u: n=%d quality=%d", pfaults[i], mods.n, mods.quality);
        lsfg_modules_free(&mods);
    }

    // 4. Native FP16 SPIR-V (+49) path (LSFG 3): DXBC translator is never called.
    CHECK(write_synth_dll(path, items, build_items(items, dxbc_buf, 1, 1, 1, 0)) == 0, "write native dll");
    reset_stub(0, STUB_OK);
    CHECK(lsfg_dll_load(path, &mods) == LSFG_OK, "native load");
    CHECK(mods.n == LSFG_NMODULES_ALL && mods.quality == 1 && g_dxbc_calls == 0,
          "native: n=%d quality=%d calls=%d", mods.n, mods.quality, g_dxbc_calls);
    for (int i = 0; i < LSFG_NMODULES; i++) check_module_renumbered(&mods, pids[i], "native");
    for (uint32_t id = QUALITY_FIRST; id <= QUALITY_LAST; id++) check_module_renumbered(&mods, id, "native");
    lsfg_modules_free(&mods);

    // 5. Mixed DLL (native FP16 SPIR-V perf + DXBC quality where 265 fails): native perf survives.
    CHECK(write_synth_dll(path, items, build_items(items, dxbc_buf, 1, 1, 0, 0)) == 0, "write mixed dll");
    reset_stub(265u, STUB_FAIL);
    CHECK(lsfg_dll_load(path, &mods) == LSFG_OK, "mixed load");
    CHECK(g_dxbc_calls == (int)(265u - QUALITY_FIRST + 1u), "mixed calls=%d", g_dxbc_calls);
    check_perf_only(&mods, "mixed quality fail");
    lsfg_modules_free(&mods);

    // 6. Performance-only DXBC DLL (no quality shaders).
    CHECK(write_synth_dll(path, items, build_items(items, dxbc_buf, 0, 0, 0, 0)) == 0, "write perf-only dll");
    reset_stub(0, STUB_OK);
    CHECK(lsfg_dll_load(path, &mods) == LSFG_OK, "perf-only load");
    CHECK(g_dxbc_calls == LSFG_NMODULES, "perf-only calls=%d", g_dxbc_calls);
    check_perf_only(&mods, "perf-only");
    lsfg_modules_free(&mods);

    // 7. Missing required performance shader and non-PE/missing files.
    CHECK(write_synth_dll(path, items, build_items(items, dxbc_buf, 0, 0, 0, 290u)) == 0, "write incomplete dll");
    CHECK(lsfg_dll_load(path, &mods) == LSFG_MISSING_SHADERS, "missing perf shader");
    FILE *f = fopen(path, "wb");
    if (f) { fputs("not a pe image", f); fclose(f); }
    CHECK(lsfg_dll_load(path, &mods) == LSFG_NOT_PE, "non-PE");
    unlink(path);
    CHECK(lsfg_dll_load(path, &mods) == LSFG_NOT_INSTALLED, "missing file");

    if (fails) { printf("t_android_lsfg: %d failed\n", fails); return 1; }
    printf("t_android_lsfg: ok\n");
    return 0;
}
