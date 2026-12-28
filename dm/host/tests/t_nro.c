// Synthetic modules exercise real relocation and nn::ro calls; no game files or executable guest code required.
#include "../loader.c"
#include "../hle_ro.c"
void dm_thread_service_connect(void) {}   // threads started so far have nothing to wait for here
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
void mtl_present_screen(uint32_t w, uint32_t h) { (void)w; (void)h; }   // loader.c: a screen taller than 16:9; no renderer here

struct dm_flags g_flag;
int dm_opmode(void) { return 0; }   // synthetic loader runs in handheld mode
uint64_t now_ns(void) { return 0; }
void gate_register(uint64_t a, const char *k, int n, uint64_t o) { (void)a; (void)k; (void)n; (void)o; }
void hlecount_seal(void) {}
void *hlecount_wrap(const char *kind, const char *name, void *fn) { (void)kind; (void)name; return fn; }
static uint64_t missing;
uint64_t resolve_import(module_t *m, const char *name) { (void)m; (void)name; return (uint64_t)&missing; }
int hle_implements(const char *name) { (void)name; return 0; }
int svc_nro_deactivate(module_t *m) { m->loaded = 0; return 1; }   // no memory mappings in this fixture

typedef struct {
    Elf64_Sym sym[5];
    char names[64];
    Elf64_Dyn dyn[3];
    Elf64_Rela rel[3];
    uint64_t slots[3], value, bss;
} image;
static image images[3];
static uint8_t raw[2][128];
static ro_module handles[2];
static int inits, finis;
static void init(void) { assert(guest_sym("shared")); inits++; }
static void fini(void) { assert(guest_sym("shared")); finis++; }

static void fixture(int i) {
    image *im = &images[i]; module_t *m = &g_mod[i];
    m->base = (uint8_t *)im; m->size = sizeof *im;
    m->guest_size = offsetof(image, bss);
    snprintf(m->name, sizeof m->name, "test%d", i);
    static const char names[] = "\0shared\0late\0absent\0_ZN2nn2ro10InitializeEv";
    memcpy(im->names, names, sizeof names);
    m->symtab = im->sym; m->strtab = im->names; m->nsym = 5; m->dyn = im->dyn;
    im->sym[1] = (Elf64_Sym){.st_name = 1, .st_info = STB_GLOBAL << 4, .st_shndx = i ? 1 : 0, .st_value = offsetof(image, value)};
    im->sym[2] = (Elf64_Sym){.st_name = 8, .st_info = STB_WEAK << 4, .st_shndx = i == 1 ? 1 : 0, .st_value = offsetof(image, value)};
    im->sym[3] = (Elf64_Sym){.st_name = 13, .st_info = STB_WEAK << 4};
    im->sym[4] = (Elf64_Sym){.st_name = 20, .st_info = STB_GLOBAL << 4, .st_shndx = i == 1, .st_value = offsetof(image, value)};
    im->dyn[0] = (Elf64_Dyn){.d_tag = DT_RELA, .d_un.d_ptr = offsetof(image, rel)};
    im->dyn[1] = (Elf64_Dyn){.d_tag = DT_RELASZ, .d_un.d_val = sizeof im->rel};
    for (int k = 0; k < 3; k++) im->rel[k] = (Elf64_Rela){.r_offset = offsetof(image, slots) + 8 * k, .r_info = (uint64_t)(k + 1) << 32 | R_AARCH64_ABS64, .r_addend = k == 0 ? 8 : 0};
    build_symhash(m);
    if (!i) { m->loaded = 1; g_loaded[g_nloaded++] = m; return; }
    m->nro = 1; m->data_off = offsetof(image, slots); m->pristine_len = offsetof(image, bss) - m->data_off; m->key_page_off = sizeof *im;
    im->value = 123;
    uint8_t *h = raw[i - 1]; memcpy(h + 0x10, "NRO0", 4); *(uint32_t *)(h + 0x18) = sizeof raw[0]; h[0x40] = (uint8_t)i;
    *(uint32_t *)(h + 0x38) = 32; m->nro_size = sizeof raw[0]; plat_sha256(h, sizeof raw[0], m->sha256);
    m->init = (uintptr_t)init - (uintptr_t)m->base; m->fini = (uintptr_t)fini - (uintptr_t)m->base;
}
static void load(int i) { assert(h_ro_LoadModule(&handles[i - 1], raw[i - 1], NULL, 32, 1) == 0); }
static void unload(int i) { h_ro_UnloadModule(&handles[i - 1]); assert(!g_mod[i].loaded); }

static void rtld_manual_lookup(void) {
    const char names[] = "\0_ZN2nn2ro6detail36g_pLookupGlobalManualFunctionPointerE";
    const Elf64_Sym syms[] = {{0}, {.st_name = 1, .st_info = STB_GLOBAL << 4, .st_shndx = 1}};
    void **first = NULL, **second = NULL;
    module_t m = {.base = (uint8_t *)&first, .key_page_off = sizeof first, .symtab = syms, .strtab = names, .nsym = 2};
    init_rtld_manual_lookup(&m);
    m.base = (uint8_t *)&second;
    init_rtld_manual_lookup(&m);
    assert(first && first == second && !*first);
    *first = &m;
    assert(*second == &m);
    *first = NULL;
}

void *dm_bigstack_caller(void *caller) { return caller; }

int main(void) {
    uint32_t loop[10] = {0};
    module_t sdk = {.base = (uint8_t *)loop, .size = sizeof loop, .text_end = sizeof loop, .n_alias_cut = 10};
    for (unsigned i = 0; i < 10; i++) { sdk.alias_cut[i].off = 4 * i; sdk.alias_cut[i].new_word = i + 1; }
    apply_alias_cuts(&sdk, 64ull << 30);
    for (unsigned i = 0; i < 10; i++) assert(!loop[i]);
    apply_alias_cuts(&sdk, 5ull << 30);
    for (unsigned i = 0; i < 10; i++) assert(loop[i] == i + 1);
    rtld_manual_lookup();
    FILE *manifest = tmpfile(); assert(manifest);
    fputs("# NRO manifest\n\nrefused 00 128\n", manifest);
    for (int i = 0; i < 1432; i++) fprintf(manifest, "nro%d 00 128\n", i);
    rewind(manifest); allocate_modules(3, manifest);
    assert(g_mod_capacity == 1435 && ftell(manifest) == 0); fclose(manifest);
    g_nmod = 3; for (int i = 0; i < 3; i++) fixture(i);
    // An NRO's imports count, loaded or not (Mario Tennis Fever: main is a boot stub, and the game's code is one NRO): test2 imports "late", no module is named main
    assert(dm_game_imports("lat") && !dm_game_imports("nothing"));
    force_init();
    bool (*module_range)(uintptr_t *, size_t *, uintptr_t) =
        (bool (*)(uintptr_t *, size_t *, uintptr_t))force_lookup("_ZN2nn2ro21GetModuleAddressRangeEPmS1_m");
    assert(module_range);
    Result (*lookup_at_base)(uintptr_t *, uintptr_t, const char *) =
        (Result (*)(uintptr_t *, uintptr_t, const char *))force_lookup("_ZN2nn2ro18LookupModuleSymbolEPmmPKc");
    assert(lookup_at_base);
    uintptr_t base = 0, main_base = (uintptr_t)&images[0], nro_base = (uintptr_t)&images[1];
    size_t span = 0;
    assert(module_range(&base, &span, main_base + 1) && base == main_base && span == offsetof(image, bss));
    assert(!module_range(&base, &span, main_base + span) && base == main_base && span == offsetof(image, bss));
    assert(!module_range(&base, &span, nro_base));
    uintptr_t found = 1;
    assert(lookup_at_base(&found, nro_base, "shared") == 0xa16 && found == 1);
    relocate(&g_mod[0]);
    assert(images[0].slots[0] == (uint64_t)&missing + 8);
    assert(images[0].slots[1] == 0 && images[0].slots[2] == 0);
    assert(!guest_sym("shared"));
    const char *forced = "_ZN2nn2ro10InitializeEv";
    assert(h_ro_LookupSymbol(&found, forced) != 0);   // the host hook alone does not add a guest export
    size_t size = 0; assert(h_ro_GetBufferSize(&size, raw[0]) == 0 && size == 32);

    assert(!g_mod[1].pristine && !g_mod[2].pristine);
    load(2); load(1);   // deliberately opposite to manifest/hash order
    assert(module_range(&base, &span, nro_base) && base == nro_base && span == offsetof(image, bss));
    assert(g_mod[1].pristine && g_mod[2].pristine);
    uint64_t second = (uint64_t)&images[2].value, first = (uint64_t)&images[1].value;
    assert(lookup_at_base(&found, nro_base, "shared") == 0 && found == first);
    assert(lookup_at_base(&found, nro_base + 1, "shared") == 0xa16 && found == first);
    assert(lookup_at_base(&found, main_base, "shared") == 0xa16 && found == first);
    assert((uint64_t)guest_sym("shared") == second);
    uintptr_t next = 0;
    assert(ro_lookup_next(&next, "shared", images[0].slots) == 0 && next == second);
    assert(ro_lookup_next(&next, "shared", images[2].slots) == 0 && next == first);
    assert(ro_lookup_next(&next, "shared", images[1].slots) == RO_SYMBOL_NOT_FOUND && next == first);
    assert(ro_lookup_next(&next, "shared", &missing) == RO_SYMBOL_NOT_FOUND && next == first);
    images[2].sym[1].st_info = STB_LOCAL << 4;
    assert(ro_lookup_next(&next, "shared", images[0].slots) == 0 && next == first);
    Elf64_Sym absent = images[2].sym[3];
    images[2].sym[3] = images[2].sym[1]; images[2].sym[3].st_info = STB_GLOBAL << 4;
    assert(ro_lookup_next(&next, "shared", images[0].slots) == 0 && next == second);
    images[2].sym[3] = absent;
    images[2].sym[1].st_info = STB_GLOBAL << 4;
    assert(images[0].slots[0] == second + 8 && images[1].slots[0] == second + 8);
    assert(images[0].slots[1] == first && images[2].slots[1] == first);
    assert(images[0].slots[2] == 0);
    uintptr_t p;
    assert(h_ro_LookupSymbol(&p, forced) == 0 && p == (uintptr_t)force_lookup(forced));
    assert((uintptr_t)guest_sym(forced) == first);   // host callers still get the guest implementation
    assert(h_ro_LookupModuleSymbol(&p, &handles[0], "shared") == 0 && p == first);
    assert(h_ro_LoadModule(&handles[0], raw[0], NULL, 32, 1) != 0);

    unload(2);
    assert((uint64_t)guest_sym("shared") == first && images[0].slots[0] == first + 8);
    assert(h_ro_LookupModuleSymbol(&p, &handles[1], "shared") != 0);
    images[2].value = 999; images[2].bss = 456; load(2);
    assert(images[2].value == 123 && images[2].bss == 0 && images[2].slots[0] == first + 8);
    assert((uint64_t)guest_sym("shared") == first);
    unload(1);
    assert(!module_range(&base, &span, nro_base));
    assert(lookup_at_base(&found, nro_base, "shared") == 0xa16 && found == first);
    assert(images[0].slots[0] == second + 8 && images[0].slots[1] == 0 && images[2].slots[1] == 0);
    unload(2);
    assert(!guest_sym("shared") && images[0].slots[0] == (uint64_t)&missing + 8);
    assert(inits == 3 && finis == 3);

    // The last manifest slot must support the same lookup, relocation and unload lifecycle as the first ones.
    module_t *first_slot = &g_mod[1];
    int last = g_mod_capacity - 1;
    g_mod[last] = g_mod[2]; memset(&g_mod[2], 0, sizeof g_mod[2]); g_nmod = g_mod_capacity;
    load(2);
    assert(handles[1].module == &g_mod[last] && &g_mod[1] == first_slot);
    assert(nro_find(g_mod[last].sha256) == &g_mod[last]);
    assert((uint64_t)guest_sym("shared") == second && images[0].slots[0] == second + 8);
    h_ro_UnloadModule(&handles[1]); assert(!g_mod[last].loaded && !guest_sym("shared"));

    memcpy(g_refused[0], g_mod[1].sha256, 32); g_nrefused = 1;
    uint8_t nrr[0x380] = {0}; memcpy(nrr, "NRR0", 4); *(uint32_t *)(nrr + 0x340) = 0x350; *(uint32_t *)(nrr + 0x344) = 1;
    memcpy(nrr + 0x350, g_mod[1].sha256, 32);
    assert(h_ro_RegisterModuleInfo(NULL, nrr) != 0);
    // Version 1 (the byte at +5; the Switch 2's: Mario Tennis Fever): a header 0x180 bytes longer, so the hash table's offset and count are at +0x4c0 and +0x4c4.
    // Its +0x340 holds no table (zero here): read there, the NRR would register nothing, and one of only refused hashes would be taken
    uint8_t nrr1[0x500] = {0}; memcpy(nrr1, "NRR0", 4); nrr1[5] = 1; *(uint32_t *)(nrr1 + 0x4c0) = 0x4d0; *(uint32_t *)(nrr1 + 0x4c4) = 1;
    memcpy(nrr1 + 0x4d0, g_mod[1].sha256, 32);
    assert(h_ro_RegisterModuleInfo(NULL, nrr1) != 0);
    assert(h_ro_LoadModule(&handles[0], raw[0], NULL, 32, 1) != 0 && !g_mod[1].loaded);
    for (int i = 0; i < g_nmod; i++) { free(g_mod[i].symh); free(g_mod[i].pristine); }
    free(g_mod); free(g_loaded);
    puts("NRO relocation, load order, lifecycle, weak symbols and refusal: OK");
    free(g_force_hits); free(g_fidx);
    puts("NRO relocation, load order, lifecycle, weak symbols, refusal and loading alone (reload, isolation from linked loads, no second load, no initialized data): OK");
    return 0;
}
