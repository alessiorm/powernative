// Multi-module loading (playing the role of Horizon's rtld): mapping, claiming thread slots, gate registration, cross-module relocation, take-over by name, segment permissions.
// The code area (original text and patch area) is set to read-only+execute as soon as it is copied in, and from then on the loader only writes data: on iOS these two blocks must be embedded as is as signed code segments.
#include <pthread.h>
#include "dm.h"
#include <fcntl.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <limits.h>
#if PLAT_ANDROID
#include <asm/hwcap.h>
#include <sys/auxv.h>
#include "plat/module_bss.h"
#endif
#include "hle.h"
#if PLAT_IOS
#include <mach/mach.h>
#endif

module_t *g_mod;
int g_nmod;
// Stable module addresses live in g_mod; lookup order follows activation, including unload/reload.
static module_t **g_loaded; static int g_nloaded, g_mod_capacity;
static pthread_rwlock_t g_modules_mu = PTHREAD_RWLOCK_INITIALIZER;
#if PLAT_APPLE
pthread_key_t g_key18, g_keytls, g_keytlr, g_keygate;   // the thread slots (plat_apple.h)
#endif
enum { KEY_K18 = PLAT_SLOT_K18, KEY_KTLS = PLAT_SLOT_KTLS, KEY_KTLR = PLAT_SLOT_KTLR, KEY_KGATE = PLAT_SLOT_KGATE, KEY_N = PLAT_SLOT_N };

uint64_t resolve_import(module_t *m, const char *name);
int hle_implements(const char *name);
void gate_register(uint64_t ret_addr, const char *kind, int arg, uint64_t orig);

// K slot check: the main thread reaches the K18 slot through the key page entry the rewritten code reads (plat.h "Guest thread slots")
static void tsd_check(void) { plat_slot_check(*(uint64_t *)(g_mod[0].base + g_mod[0].key_page_off + g_mod[0].key_idx[KEY_K18] * 8)); }

static void build_symhash(module_t *m);
static void parse_dynamic(module_t *m) {
    uint32_t mod0 = *(uint32_t *)(m->base + 4);
    if (memcmp(m->base + mod0, "MOD0", 4)) die("%s: no MOD0", m->name);
    int64_t bss_end = mod0 + (int64_t)*(const int32_t *)(m->base + mod0 + 12);
    if (bss_end > 0 && (uint64_t)bss_end <= m->key_page_off)
        m->guest_size = ((uint64_t)bss_end + 0xfff) & ~0xfffull;
    m->dyn = (const Elf64_Dyn *)(m->base + mod0 + *(int32_t *)(m->base + mod0 + 4));
    for (const Elf64_Dyn *d = m->dyn; d->d_tag; d++) switch (d->d_tag) {
        case DT_SYMTAB: m->symtab = (const Elf64_Sym *)(m->base + d->d_un.d_ptr); break;
        case DT_STRTAB: m->strtab = (const char *)(m->base + d->d_un.d_ptr); break;
        case DT_INIT: m->init = d->d_un.d_ptr; break;
        case DT_FINI: m->fini = d->d_un.d_ptr; break;
        case DT_INIT_ARRAY: m->init_array = d->d_un.d_ptr; break;
        case DT_INIT_ARRAYSZ: m->init_arraysz = d->d_un.d_val; break;
    }
    m->nsym = (unsigned)(((const uint8_t *)m->strtab - (const uint8_t *)m->symtab) / sizeof(Elf64_Sym));
    build_symhash(m);
}

static const Elf64_Sym *module_sym_linear(module_t *m, const char *name) {
    for (unsigned i = 1; i < m->nsym; i++) {
        const Elf64_Sym *s = &m->symtab[i];
        if (s->st_shndx && !strcmp(m->strtab + s->st_name, name)) return s;
    }
    return NULL;
}
// Symbol name hash table: inserted in ascending index order, not overwritten if the same name is already there ⇒ lookup results are identical, entry by entry, to a linear scan (the first defined symbol with that name).
// Of the 91–99 ms of ① host loading, relocation + forced take-over took 77–86 ms, mainly because every by-name relocation scanned the symbol tables of two modules linearly
static uint32_t sym_hash(const char *s) { uint32_t h = 2166136261u; while (*s) h = (h ^ (uint8_t)*s++) * 16777619u; return h; }
static void build_symhash(module_t *m) {
    unsigned cap = 16; while (cap < m->nsym * 2) cap <<= 1;
    m->symh = calloc(cap, sizeof *m->symh); m->symh_mask = cap - 1;
    for (unsigned i = 1; i < m->nsym; i++) {
        const Elf64_Sym *s = &m->symtab[i]; if (!s->st_shndx) continue;
        const char *nm = m->strtab + s->st_name;
        for (unsigned j = sym_hash(nm) & m->symh_mask;; j = (j + 1) & m->symh_mask) {
            if (!m->symh[j]) { m->symh[j] = i; break; }
            if (!strcmp(m->strtab + m->symtab[m->symh[j]].st_name, nm)) break;   // The same name already exists with a smaller index: keep that one
        }
    }
}
static unsigned long g_symchk_n, g_symchk_bad;
static const Elf64_Sym *module_find_sym(module_t *m, const char *name) {
    if (!m->symh) return module_sym_linear(m, name);
    const Elf64_Sym *r = NULL;
    for (unsigned j = sym_hash(name) & m->symh_mask; m->symh[j]; j = (j + 1) & m->symh_mask) {
        const Elf64_Sym *s = &m->symtab[m->symh[j]];
        if (!strcmp(m->strtab + s->st_name, name)) { r = s; break; }
    }
    static int chk = -1; if (chk < 0) chk = getenv("DM_SYMCHECK") != NULL;
    if (chk) { const Elf64_Sym *l = module_sym_linear(m, name); g_symchk_n++;
               if (l != r) { g_symchk_bad++; LOG("[RED] DM_SYMCHECK: %s in %s hash %p ≠ linear %p", name, m->name, (const void *)r, (const void *)l); } }
    return r;
}
void *module_sym(module_t *m, const char *name) {
    const Elf64_Sym *s = module_find_sym(m, name);
    return s ? m->base + s->st_value : NULL;
}
static const Elf64_Sym *module_find_export(module_t *m, const char *name) {
    const Elf64_Sym *s = module_find_sym(m, name);
    if (!s || ELF64_ST_BIND(s->st_info) != STB_LOCAL) return s;
    // The general index keeps the first definition. A local definition with the same name cannot hide a later export.
    for (s++; s < m->symtab + m->nsym; s++)
        if (s->st_shndx && ELF64_ST_BIND(s->st_info) != STB_LOCAL && !strcmp(m->strtab + s->st_name, name)) return s;
    return NULL;
}
static void *loaded_sym(const char *name) {   // caller holds g_modules_mu, or is doing startup relocation before guest threads run
    for (int i = 0; i < g_nloaded; i++) { void *p = module_sym(g_loaded[i], name); if (p) return p; }
    return NULL;
}
void *guest_sym(const char *name) {
    pthread_rwlock_rdlock(&g_modules_mu); void *p = loaded_sym(name); pthread_rwlock_unlock(&g_modules_mu);
    return p;
}
void *guest_next_sym(const void *caller, const char *name) {
    void *symbol = NULL;
    pthread_rwlock_rdlock(&g_modules_mu);
    module_t *from = module_of(caller);
    int i = 0;
    while (i < g_nloaded && g_loaded[i] != from) i++;
    // Horizon walks auto-loaded modules followed by manually loaded ones, starting after the caller's module.
    for (int next = i + 1; next < g_nloaded; next++) {
        module_t *m = g_loaded[next];
        const Elf64_Sym *s = module_find_export(m, name);
        if (s) { symbol = m->base + s->st_value; break; }
    }
    pthread_rwlock_unlock(&g_modules_mu);
    return symbol;
}
void *guest_module_sym(uintptr_t base, const char *name) {
    void *symbol = NULL;
    pthread_rwlock_rdlock(&g_modules_mu);
    for (int i = 0; i < g_nloaded; ++i) {
        module_t *m = g_loaded[i];
        if ((uintptr_t)m->base == base) { symbol = module_sym(m, name); break; }
    }
    pthread_rwlock_unlock(&g_modules_mu);
    return symbol;
}
// For modules with the patch area before the base (patch_off < 0) addresses in the patch area count too, as for modules whose patch area follows the image (crash reports, the GC pause's "in guest code" test)
module_t *module_of(const void *p) {
    for (int i = 0; i < g_nmod; i++) {
        const uint8_t *b = g_mod[i].base;
        if ((const uint8_t *)p >= b && (const uint8_t *)p < b + g_mod[i].size) return &g_mod[i];
        if (g_mod[i].patch_off < 0 && (const uint8_t *)p >= b + g_mod[i].patch_off && (const uint8_t *)p < b + g_mod[i].patch_off + g_mod[i].patch_len) return &g_mod[i];
    }
    return NULL;
}

// Whether main or an NRO imports a symbol whose name starts with prefix (an undefined dynamic symbol: one the module calls but another module defines), for behaviour that follows what the game uses.
// The NROs count too, loaded or not: main may be only a boot stub that loads the game's code as an NRO (Mario Tennis Fever), and a Source engine game's modules are NROs
int dm_game_imports(const char *prefix) {
    size_t n = strlen(prefix);
    for (int i = 0; i < g_nmod; i++) if (g_mod[i].nro || !strcmp(g_mod[i].name, "main")) {
        module_t *m = &g_mod[i];
        for (unsigned k = 1; k < m->nsym; k++) if (!m->symtab[k].st_shndx && !strncmp(m->strtab + m->symtab[k].st_name, prefix, n)) return 1;
    }
    return 0;
}

// Modules that may hold Nintendo's SDK: sdk first, then subsdk0, subsdk1, ... in numerical order.
// Most games ship an sdk module; some (such as 30XX) ship only subsdk modules with the SDK in subsdk0.
static int subsdk_index(const char *name) {
    if (strncmp(name, "subsdk", 6) || !name[6]) return -1;
    for (const char *p = name + 6; *p; p++) if (*p < '0' || *p > '9') return -1;
    return atoi(name + 6);
}
int dm_sdk_modules(module_t **out, int max) {
    int n = 0;
    for (int i = 0; i < g_nmod && n < max; i++) if (!strcmp(g_mod[i].name, "sdk")) out[n++] = &g_mod[i];
    int first_sub = n;
    for (int i = 0; i < g_nmod && n < max; i++) {
        int idx = subsdk_index(g_mod[i].name);
        if (idx < 0) continue;
        int pos = n++;
        while (pos > first_sub && subsdk_index(out[pos - 1]->name) > idx) { out[pos] = out[pos - 1]; pos--; }
        out[pos] = &g_mod[i];
    }
    return n;
}

// SDK major version, from the version string the SDK's libraries keep in the SDK modules' read-only data ("NintendoSDK_nnSdk-10_4_0"; SDK 12 spells it NintendoSdk_;
// Switch 2 SDKs name a variant first: "NintendoSdk_nnSdk-Generic_20_5_19", Donkey Kong Bananza).
// Behaviour that follows the SDK version is decided by it (the NVN API version, the shared-font layout), not by the game profile. 0 = no SDK module or no version string
int dm_sdk_major(void) {
    static int major = -1;
    if (major >= 0) return major;
    major = 0;
    module_t *ms[16]; int nms = dm_sdk_modules(ms, 16);
    for (int i = 0; i < nms && !major; i++) {
        const char *b = (const char *)ms[i]->base + ms[i]->ro_off, *e = (const char *)ms[i]->base + ms[i]->key_page_off;   // read-only data, data and bss
        for (const char *p = b; (p = memmem(p, (size_t)(e - p), "_nnSdk-", 7)); p += 7) {
            if (p - b < 11 || strncasecmp(p - 11, "NintendoSDK", 11)) continue;
            const char *v = p + 7;
            while (v < e && ((*v >= 'A' && *v <= 'Z') || (*v >= 'a' && *v <= 'z'))) v++;   // a variant name ("Generic") and its '_'
            if (v > p + 7 && v < e && *v == '_') v++;
            if (v < e && *v >= '0' && *v <= '9') { major = atoi(v); LOG("sdk: NintendoSDK nnSdk-%.20s (major %d, in %s)", p + 7, major, ms[i]->name); break; }
        }
    }
    if (!major) LOG("[RED] sdk: no SDK version string in the SDK modules; SDK-dependent behaviour takes the newer SDKs' side");
    return major;
}

// Whether an SDK module was built for the Switch 2 ("Ounce"): its file system access log line names the build spec ("FS_ACCESS: { sdk_version: 20.5.19, spec: Ounce }";
// Switch 1 SDKs say "spec: NX"). The Switch 2's NVN (NVN2) reports another API version (hle_nvn.c nvn_api)
int dm_sdk_ounce(void) {
    static int ounce = -1;
    if (ounce >= 0) return ounce;
    ounce = 0;
    module_t *ms[16]; int nms = dm_sdk_modules(ms, 16);
    for (int i = 0; i < nms && !ounce; i++) {
        const char *b = (const char *)ms[i]->base + ms[i]->ro_off, *e = (const char *)ms[i]->base + ms[i]->key_page_off;
        if (memmem(b, (size_t)(e - b), "spec: Ounce", 11)) ounce = 1;
    }
    if (ounce) LOG("sdk: built for the Switch 2 (spec: Ounce)");
    return ounce;
}

// NVN 53's device-info switch in SDK 5.4.0 uses signed word offsets from its table. Case 0 returns the 53 set before the dispatch; case 1 sets the minor and branches to the same epilogue.
// Read both cases from the mapped SDK without calling its driver. Fall back when the compiler laid the switch out differently.
int dm_sdk_nvn1_minor(void) {
    module_t *ms[16]; int nms = dm_sdk_modules(ms, 16);
    for (int i = 0; i < nms; i++) {
        const module_t *m = ms[i];
        const uint32_t *text = (const uint32_t *)m->base;
        int minor = -1;
        for (size_t p = 0; p + 5 < m->text_end / 4; p++) {
            const uint32_t *w = text + p;
            if (w[4] != 0x528006a0 || w[5] != 0xd61f0100 ||    // mov w0, #53; br x8
                (w[0] & 0x9f00001f) != 0x90000009 || (w[1] & 0xffc003ff) != 0x91000129 ||   // adrp/add x9, table
                w[2] != 0xb8a87928 || w[3] != 0x8b090108) continue;   // ldrsw x8,[x9,x8,lsl #2]; add x8,x8,x9
            int64_t page = ((w[0] >> 29) & 3) | (((w[0] >> 5) & 0x7ffff) << 2);
            if (page & 0x100000) page -= 0x200000;
            int64_t table = (int64_t)((p * 4) & ~0xfffull) + page * 4096 + ((w[1] >> 10) & 0xfff);
            if (table < (int64_t)m->ro_off || table + 8 > (int64_t)m->data_off || (table & 3)) continue;
            int32_t offsets[2];
            memcpy(offsets, m->base + table, sizeof offsets);
            int64_t major_pc = table + offsets[0], minor_pc = table + offsets[1];
            int64_t dispatch_end = (int64_t)(p + 6) * 4;
            if (major_pc < dispatch_end || minor_pc < dispatch_end || (major_pc & 3) || (minor_pc & 3) ||
                major_pc + 16 > (int64_t)m->text_end || minor_pc + 8 > (int64_t)m->text_end) continue;
            const uint32_t *a = text + major_pc / 4, *b = text + minor_pc / 4;
            if (a[0] != 0xa9427bfd || a[1] != 0xa9414ff4 || a[2] != 0x9100c3ff || a[3] != 0xd65f03c0 ||
                (b[0] & 0xffe0001f) != 0x52800000 || (b[1] & 0xfc000000) != 0x14000000) continue;
            int64_t branch = b[1] & 0x03ffffff;
            if (branch & 0x02000000) branch -= 0x04000000;
            if (minor_pc + 4 + branch * 4 != major_pc) continue;
            if (minor >= 0) return -1;
            minor = (int)((b[0] >> 5) & 0xffff);
        }
        if (minor >= 0) return minor;
    }
    return -1;
}

// The constants NVN2's own nvnDeviceGetInteger answers: the driver is compiled into the game's sdk, and its API and GPU code versions move with the SDK (20.5.19: API 231.30, GPU code minor 17;
// 21.4.4: 231.39 and 20). Games check them: Splatoon Raiders requires minor >= 39 and otherwise creates no graphics system (main+0x31b86b0). The driver's switch over the items loads w0 with the
// major first, then jumps through a byte table: mov w0, #231 / adr / adrp + add (the table) / ldrb / add, lsl #2 / br, with cmp wN, #<last item> before it. A case that is a constant is mov w0, #v; b.
// Returns 1 with *out set when item has such a case; 0 for a case that reads something else (most items go through the driver's table lookup or read the GPU's description), or no such switch
// The switch is found once (pthread_once: several guest threads ask for device items at once, and a reader seeing found set before table and cases would read through null)
static const uint8_t *g_nvn2_table; static const uint32_t *g_nvn2_cases; static unsigned g_nvn2_last; static int g_nvn2_found;
static pthread_once_t g_nvn2_once = PTHREAD_ONCE_INIT;
static void nvn2_find_switch(void) {
    const uint8_t *table = NULL; const uint32_t *cases = NULL; unsigned last = 0; int found = 0;
    {
        module_t *ms[16]; int nms = dm_sdk_modules(ms, 16);
        for (int i = 0; i < nms && !found; i++) {
            const uint32_t *t = (const uint32_t *)ms[i]->base; size_t n = ms[i]->text_end / 4;
            for (size_t p = 8; p + 9 < n && !found; p++) if (t[p] == 0x52801CE0) {   // mov w0, #231
                const uint8_t *tb = NULL; const uint32_t *adr = NULL; int lim = -1, ldrb = 0, br = 0;
                for (size_t q = p - 8; q <= p + 8; q++) {
                    uint32_t w = t[q];
                    if ((w & 0xFFC0001F) == 0x7100001F) lim = (w >> 10) & 0xFFF;   // cmp wN, #imm
                    else if ((w & 0x9F000000) == 0x90000000 && (t[q + 1] & 0xFFC00000) == 0x91000000) {   // adrp + add
                        int64_t pg = (int64_t)(((w >> 3) & 0x1FFFFC) | ((w >> 29) & 3)); if (pg & 0x100000) pg -= 0x200000;
                        tb = (const uint8_t *)(((uintptr_t)&t[q] & ~(uintptr_t)0xFFF) + (uintptr_t)(pg * 4096) + ((t[q + 1] >> 10) & 0xFFF));
                    } else if ((w & 0x9F000000) == 0x10000000) {   // adr
                        int64_t off = (int64_t)(((w >> 3) & 0x1FFFFC) | ((w >> 29) & 3)); if (off & 0x100000) off -= 0x200000;
                        adr = (const uint32_t *)((const char *)&t[q] + off);
                    } else if ((w & 0xFFE0FC00) == 0x38606800) ldrb = 1;   // ldrb wK, [xT, xI]
                    else if ((w & 0xFFFFFC1F) == 0xD61F0000) br = 1;       // br
                }
                if (!tb || !adr || lim <= 1 || !ldrb || !br) continue;
                const char *ro = (const char *)ms[i]->base + ms[i]->ro_off, *ro_end = (const char *)ms[i]->base + ms[i]->key_page_off;
                if ((const char *)tb < ro || (const char *)tb + lim >= ro_end) continue;
                table = tb; cases = adr; last = (unsigned)lim; found = 1;
            }
        }
        if (dm_sdk_ounce() && !found) LOG("[RED] sdk: NVN2's nvnDeviceGetInteger switch not found; the device answers the newest versions known");
    }
    g_nvn2_table = table; g_nvn2_cases = cases; g_nvn2_last = last; g_nvn2_found = found;
}
int dm_sdk_nvn2_item(unsigned item, int *out) {
    pthread_once(&g_nvn2_once, nvn2_find_switch);
    if (!g_nvn2_found || item > g_nvn2_last) return 0;
    const uint32_t *c = g_nvn2_cases + g_nvn2_table[item];
    if ((c[0] & 0xFFE0001F) != 0x52800000 || (c[1] & 0xFC000000) != 0x14000000) return 0;   // mov w0, #imm16; b
    *out = (int)((c[0] >> 5) & 0xFFFF);
    return 1;
}

// Decode ShowKeyboardArg.workBuf's byte offset from one of the SDK's initial-text helpers (SetInitialText / SetInitialTextUtf8).
// Both functions write initialStringOffset (+0x3c0) and initialStringLength (+0x3c4) through the same ShowKeyboardArg* register,
// then load workBuf with a 64-bit unsigned-offset LDR from that register at an offset >= 0x3c8 (verified across 162 SDK binaries,
// SDK 1.3.1–22.2.8: +0x3e0 on SDK 1, +0x400 on SDK 3–5, +0x4d0 on SDK 6–16, +0x518 on SDK 18–22). Returns 0 if ambiguous or unrecognized.
static size_t swkbd_fn_workbuf_offset(const module_t *m, const Elf64_Sym *s) {
    if (!s || !s->st_shndx || (s->st_value & 3) || s->st_size < 16 || s->st_size > 0x1000 ||
        s->st_value > m->text_end || s->st_size > m->text_end - s->st_value) return 0;
    size_t n = (size_t)(s->st_size / 4);
    int reg_off = -1, reg_len = -1;
    for (size_t i = 0; i < n; i++) {
        uint32_t w; memcpy(&w, m->base + s->st_value + i * 4, sizeof w);
        if ((w & 0xFFC00000u) != 0xB9000000u) continue;   // str wRt, [xRn, #imm]
        int rn = (int)((w >> 5) & 31u);
        if (rn == 31) continue;
        size_t imm = (size_t)((w >> 10) & 0xFFFu) * 4;
        if (imm == 0x3c0) { if (reg_off >= 0 && reg_off != rn) return 0; reg_off = rn; }
        else if (imm == 0x3c4) { if (reg_len >= 0 && reg_len != rn) return 0; reg_len = rn; }
    }
    if (reg_off < 0 || reg_off != reg_len) return 0;
    size_t work_off = 0;
    for (size_t i = 0; i < n; i++) {
        uint32_t w; memcpy(&w, m->base + s->st_value + i * 4, sizeof w);
        if ((w & 0xFFC00000u) != 0xF9400000u) continue;   // ldr xRt, [xRn, #imm]
        if ((int)((w >> 5) & 31u) != reg_off) continue;
        size_t imm = (size_t)((w >> 10) & 0xFFFu) * 8;
        if (imm < 0x3c8 || imm > 0x1000) continue;
        if (work_off && work_off != imm) return 0;
        work_off = imm;
    }
    return work_off;
}

static const Elf64_Sym *swkbd_sdk_export(const module_t *m, const char *name) {
    for (size_t i = 1; i < m->nsym; i++) {
        const Elf64_Sym *s = &m->symtab[i];
        if (s->st_shndx && ELF64_ST_BIND(s->st_info) != 0 && !strcmp(m->strtab + s->st_name, name)) return s;
    }
    return NULL;
}

size_t dm_sdk_swkbd_workbuf_offset(void) {
    static const char k_set_u16[] = "_ZN2nn5swkbd14SetInitialTextEPNS0_15ShowKeyboardArgEPKDs";
    static const char k_set_u8[] = "_ZN2nn5swkbd18SetInitialTextUtf8EPNS0_15ShowKeyboardArgEPKc";
    module_t *ms[16]; int nms = dm_sdk_modules(ms, 16);
    for (int i = 0; i < nms; i++) {
        module_t *m = ms[i];
        if (!m->base || !m->symtab || !m->strtab || m->nsym < 2 || !m->text_end) continue;
        const Elf64_Sym *s16 = swkbd_sdk_export(m, k_set_u16);
        const Elf64_Sym *s8 = swkbd_sdk_export(m, k_set_u8);
        if (!s16 && !s8) continue;
        size_t o16 = s16 ? swkbd_fn_workbuf_offset(m, s16) : 0;
        size_t o8 = s8 ? swkbd_fn_workbuf_offset(m, s8) : 0;
        if (s16 && s8) return o16 && o16 == o8 ? o16 : 0;
        return o16 ? o16 : o8;
    }
    return 0;
}

// Cross-module symbol resolution: first look for a definition in the loaded modules, and only if not found hand over to HLE / stubs
static uint64_t resolve_sym(module_t *m, const char *name) {
    void *p = loaded_sym(name); if (p) return (uint64_t)p;
    return resolve_import(m, name);
}

// Forced take-over table (hle.h HLE_FORCE, the __DATA,swforce section): a hit overrides the definition inside the module
static const hle_force_ent *g_force; static unsigned g_nforce; static unsigned *g_force_hits;
static unsigned *g_fidx, g_fmask;   // name hash over the table: force_lookup runs for every named relocation, and each lookup used to strcmp its way through all 722 entries (the swhle table's scan is hashed the same way, hle.c)
static void force_init(void) {
    unsigned long sz; g_force = (const hle_force_ent *)plat_table("swforce", &sz);
    g_nforce = g_force ? (unsigned)(sz / sizeof *g_force) : 0;
    g_force_hits = calloc(g_nforce + 1, sizeof *g_force_hits);
    unsigned cap = 16; while (cap < g_nforce * 2) cap <<= 1;
    g_fidx = calloc(cap, sizeof *g_fidx); g_fmask = cap - 1;
    for (unsigned i = 0; i < g_nforce; i++)   // insertion doubles as the duplicate check (a wrong list must still fail loudly, at once)
        for (unsigned j = sym_hash(g_force[i].name) & g_fmask;; j = (j + 1) & g_fmask) {
            if (!g_fidx[j]) { g_fidx[j] = i + 1; break; }
            if (!strcmp(g_force[g_fidx[j] - 1].name, g_force[i].name)) die("duplicate entry in the forced takeover list: %s", g_force[i].name);
        }
}
static void *force_lookup(const char *name) {
    if (!g_fmask) return NULL;
    for (unsigned j = sym_hash(name) & g_fmask; g_fidx[j]; j = (j + 1) & g_fmask) {
        unsigned i = g_fidx[j] - 1;
        if (!strcmp(g_force[i].name, name)) {
            if (!g_force_hits[i]++ && g_flag.imports) LOG("force %s  (%s)", name, g_force[i].why);
            void *hlecount_wrap(const char *, const char *, void *); return hlecount_wrap("FORCE", name, g_force[i].fn);   // A counting stub when DM_HLECOUNT is set
        }
    }
    return NULL;
}
// nn::ro::LookupSymbol must give guest callers the same replacement as a named relocation.
// Require a loaded definition first: games probe for optional SDK exports. Host code uses
// guest_sym to call the original. force_lookup updates hit counts and can resolve a guest alias.
void *guest_lookup_symbol(const char *name) {
    pthread_rwlock_wrlock(&g_modules_mu);
    void *p = loaded_sym(name);
    void *forced = p ? force_lookup(name) : NULL;
    pthread_rwlock_unlock(&g_modules_mu);
    return forced ? forced : p;
}
// Generic host: the list serves several games, so entries a game does not reference are only noted; with DM_FORCE_STRICT=1 it still fails loudly (for checking a mistyped list)
static void force_check(void) {
    unsigned unused = 0; int strict = getenv("DM_FORCE_STRICT") != NULL;
    for (unsigned i = 0; i < g_nforce; i++)
        if (!g_force_hits[i]) { if (strict || g_flag.imports) LOG("forced takeover entry with no reference at all: %s", g_force[i].name); unused++; }
    if (unused && strict) die("forced takeover list is wrong");
    LOG("force: %u entries hit, %u not referenced by this game", g_nforce - unused, unused);
}

// Read the rewriter table header (segment boundaries, slot numbers); any row beyond the header means an old-format build output (code modified at load time), which is rejected
static void read_layout(module_t *m, const char *dir) {
    char path[1024]; snprintf(path, sizeof path, "%s/%s.fixups.tsv", dir, m->name);
    FILE *f = fopen(path, "r");
    if (!f) die("open %s", path);
    static const char *kn[KEY_N] = {"K18", "KTLS", "KTLR", "KGATE"};
    char line[256], key[48]; unsigned long v; unsigned seen = 0, android = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "# %47s %lx", key, &v) != 2) die("%s: the output comes from an old rewriter; rewrite the modules again with dm/tools/patch_nso.py", path);
        if (!strcmp(key, "PATCH_OFF")) m->patch_off = strtoll(line + 2 + strlen(key), NULL, 16);   // may be negative (patch area before the base)
        else if (!strcmp(key, "IMAGE_SIZE")) m->image_size = v;
        else if (!strcmp(key, "FILE_IMAGE_LEN")) m->file_image_len = v;
        else if (!strcmp(key, "BACK_OFF")) m->back_off = v;
        else if (!strcmp(key, "BACK_LEN")) m->back_len = v;
        else if (!strcmp(key, "KEY_PAGE_OFF")) m->key_page_off = v;
        else if (!strcmp(key, "KEY_PAGE_SIZE")) m->key_page_size = v;
        else if (!strcmp(key, "TEXT_END")) m->text_end = v;
        else if (!strcmp(key, "RO_OFF")) m->ro_off = v;
        else if (!strcmp(key, "DATA_OFF")) m->data_off = v;
        else if (!strcmp(key, "FPS_LIMIT_STATE_OFF")) m->fps_limit_state_off = v;
        else if (!strcmp(key, "FPS_STATE_OFF")) m->fps_state_off = v;
        else if (!strcmp(key, "FRAME_STEP_VARIABLE")) m->fstep_variable = v == 1;
        else if (!strcmp(key, "OOT_PATCHES")) m->oot_patches = v == 1;
        else if (!strcmp(key, "UE_MALLOC_VT")) m->ue_malloc_vt = v;
        else if (!strcmp(key, "UE_MALLOC_SLOT")) m->ue_malloc_slot = (unsigned)v;
        else if (!strcmp(key, "FPS_TARGET_PTR")) m->fps_target_ptr = v;
        else if (!strcmp(key, "FPS_TARGET_FIELD")) m->fps_target_field = (uint32_t)v;
        else if (!strcmp(key, "FPS_TARGET_F32")) m->fps_target_f32 = v != 0;
        else if (!strcmp(key, "STEP_MAX")) m->step_max = (uint32_t)v;
        else if (!strcmp(key, "MONOLITH_INTERVAL")) m->monolith_interval = v;
        else if (!strcmp(key, "FROMSOFT_FLIPPER_TABLE")) m->fromsoft_flipper_table = v;
        else if (!strcmp(key, "FROMSOFT_FLIPPER_COUNT")) m->fromsoft_flipper_count = (uint32_t)v;
        else if (!strcmp(key, "NATIVE_FPS_BLOCKED")) m->native_fps_blocked = v != 0;
        else if (!strcmp(key, "UE_FIXED_RATE_PTR")) m->ue_fixed_ptr = v;
        else if (!strcmp(key, "UE_FIXED_RATE_FIELD")) m->ue_fixed_field = (uint32_t)v;
        else if (!strcmp(key, "UE_FIXED_RATE_FLAG")) m->ue_fixed_flag = (uint32_t)v;
        else if (!strcmp(key, "UNITY_NVN_COUNT")) m->unity_nvn_count = (uint32_t)v;
        else if (!strcmp(key, "UNITY_NVN_PERIOD")) m->unity_nvn_period = (uint32_t)v;
        else if (!strcmp(key, "UNITY_TARGET_FPS")) m->unity_target_fps = v;
        else if (!strcmp(key, "UNITY_QS_PTR")) m->unity_qs_ptr = v;
        else if (!strcmp(key, "UNITY_QS_IDX")) m->unity_qs_idx = (uint32_t)v;
        else if (!strcmp(key, "UNITY_QS_ARR")) m->unity_qs_arr = (uint32_t)v;
        else if (!strcmp(key, "UNITY_QS_SIZE")) m->unity_qs_size = (uint32_t)v;
        else if (!strcmp(key, "UNITY_QS_VSYNC")) m->unity_qs_vsync = (uint32_t)v;
        else if (!strncmp(key, "UE_CVAR:", 8)) {
            if (m->n_ue_cvar == (int)(sizeof m->ue_cvar / sizeof *m->ue_cvar) || strlen(key + 8) >= sizeof m->ue_cvar[0].name) die("%s: too many Unreal console variables, or too long a name: %s", path, key);
            snprintf(m->ue_cvar[m->n_ue_cvar].name, sizeof m->ue_cvar[0].name, "%s", key + 8); m->ue_cvar[m->n_ue_cvar++].off = v;
        }
        else if (!strcmp(key, "ALIAS_CUT")) {
            unsigned i = m->n_alias_cut;
            if (i >= sizeof m->alias_cut / sizeof *m->alias_cut || (v & 3) ||
                sscanf(line, "# %*s %*s %x %x", &m->alias_cut[i].old_word, &m->alias_cut[i].new_word) != 2)
                die("%s: invalid ALIAS_CUT", path);
            m->alias_cut[i].off = v;
            m->n_alias_cut++;
        }
        else if (!strcmp(key, "BUILD_ID")) sscanf(line, "# %*s %32s", m->build_id);
#if PLAT_ANDROID
        else if (!strcmp(key, "REQUIRES_LSE") && v && !(getauxval(AT_HWCAP) & HWCAP_ATOMICS))
            die("%s: this rewritten module requires ARM LSE atomics", path);
#endif
        else if (!strcmp(key, "TARGET_ANDROID")) android = v != 0;   // patch_nso.py --target android: the slot base the rewritten code reads (plat.h "Guest thread slots")
        else for (int k = 0; k < KEY_N; k++) {
            size_t n = strlen(kn[k]);
            if (!strncmp(key, "KEY_", 4) && !strncmp(key + 4, kn[k], n) && !strcmp(key + 4 + n, "_IDX")) {
                m->key_idx[k] = (unsigned)strtoul(strrchr(line, '\t') + 1, 0, 10); seen |= 1u << k;
            }
        }
    }
    fclose(f);
    if ((int)android != PLAT_ANDROID) die("%s: rewritten for %s, this host runs on %s: rewrite the modules with dm/tools/patch_nso.py%s", path, android ? "Android" : "Apple", PLAT_ANDROID ? "Android" : "Apple", PLAT_ANDROID ? " --target android" : "");
    if (!m->patch_off || m->key_page_off % 0x4000 || m->key_page_size != 0x4000 || seen != (1u << KEY_N) - 1)
        die("%s: the output comes from an old rewriter; rewrite the modules again with dm/tools/patch_nso.py", path);
    if (m->patch_off < 0 && (!m->image_size || !m->file_image_len || m->file_image_len % 0x4000 || m->patch_off % 0x4000 || m->key_page_off + m->key_page_size > m->image_size))
        die("%s: patch area before the base, but IMAGE_SIZE / FILE_IMAGE_LEN missing or wrong", path);
    if ((m->back_off || m->back_len) && (m->patch_off >= 0 || !m->back_len || m->back_off % 0x4000 || m->back_len % 0x4000 || m->back_off < m->key_page_off + m->key_page_size
                                         || m->back_off + m->back_len != m->image_size))
        die("%s: back patch area, but BACK_OFF / BACK_LEN missing or wrong", path);
    // map_image seals [0, text_end rounded up to 16 KB) read + execute on every host, Android too whatever the kernel's page size (and gen_embed.py puts it in __TEXT on iOS): data
    // below that would be read-only and fault in relocate() (FINAL FANTASY VIII Remastered's Math.nro and Platform.nro). patch_nso.py moves data up (mod_layout.py); stop here on a
    // copy rewritten before that
    if (m->data_off < ((m->text_end + 0x3FFF) & ~0x3FFFull))
        die("%s: data at %#llx shares a 16 KB page with code (text ends at %#llx): rewrite the module again with dm/tools/patch_nso.py%s", m->name, (unsigned long long)m->data_off,
            (unsigned long long)m->text_end, PLAT_ANDROID ? " --target android (Prepare the game again)" : "");
}

// Frame step state (the page after the key page, read-write; layout in patch_nso.py FRAME_STEP): the rewriter's stubs step the game by the host's whole vsyncs capped at this
// target, 0 = the game's own interval logic. The profile's fps_target, overridden by DM_FPS_TARGET (0, 30 or 60); the graphics layer decides the steps and paces presents
// (hle_nvn.c fstep_tick)
uint8_t *dm_fps_state;
uint32_t *dm_fps_limit_state;
int dm_fps_variable;
int dm_fps_elapsed_update;   // the loaded update hook measures its own elapsed time independently of the integer window rate
static int fps_state_variable;
int dm_fps_step_max;   // the largest step the stubs give the game (STEP_MAX in its fixups table; 0 = FSTEP_MAX): the frame step holds frames and pays back within it (hle_nvn.c)
static const char *g_fps_mod;   // the module holding the state page (for the log)
static unsigned g_oot_patches;
static void install_fps_state(module_t *m) {
    size_t used = m->fstep_variable ? 0x33c : m->oot_patches ? 0x60 : 0x40;   // (Ocarina's FPS Unlock keeps its previous tick at +0x58)
    if (m->fstep_variable && (m->fps_state_off & 7)) die("%s: unaligned elapsed frame state", m->name);
    if (m->fps_state_off > m->size || used > m->size - m->fps_state_off || m->fps_state_off < m->key_page_off + m->key_page_size) die("%s: frame step state page out of range", m->name);
    dm_fps_state = m->base + m->fps_state_off; g_fps_mod = m->name; dm_fps_step_max = (int)m->step_max;
    g_oot_patches = m->oot_patches;
    fps_state_variable = m->fstep_variable;
}

static void oot_patches_apply(void) {
    const char *res = getenv("DM_OOT_MAX_RESOLUTION");
    const char *pool = getenv("DM_OOT_TEXTURE_POOL_X2");
    const char *unlock = getenv("DM_OOT_FPS_UNLOCK");
    int max_res = res && !strcmp(res, "1");
    int pool_x2 = max_res || (pool && !strcmp(pool, "1"));
    int fps_unlock = unlock && !strcmp(unlock, "1");
    uint32_t flags = (uint32_t)(max_res | pool_x2 << 1 | fps_unlock << 2);
    dm_fps_elapsed_update = PLAT_ANDROID && g_oot_patches && fps_unlock;
    if (!g_oot_patches) {
        if (flags) LOG("[RED] Ocarina add-ons require a rewritten main with OOT_PATCHES support");
        return;
    }
    memcpy(dm_fps_state + 0x38, &flags, sizeof flags);
    LOG("%s: Ocarina add-ons: Max Resolution %s, Texture Pool x2 %s, FPS Unlock %s", g_fps_mod,
        max_res ? "on" : "off", pool_x2 ? "on" : "off", fps_unlock ? "on" : "off");
}
// The settings in the state page, written when the game starts (main.c, after host loading): on iOS the loading runs at app launch, before the launcher has set DM_FPS_TARGET and
// DM_RENDER_SCALE (Launcher.swift), and nothing reads the page before the game runs
__attribute__((weak)) void dm_fps_step_fold(void) {}   // hle_fpslock.c; tests that link the loader alone have no limiter
void dm_fps_state_apply(void) {
    oot_patches_apply();
    if (!dm_fps_state) {
        if (dm_fps_limit_state) dm_fps_step_fold();
        return;
    }
    const char *e = getenv("DM_FPS_TARGET"); int t = e ? atoi(e) : DM_GAME_FPS_TARGET;
    if (t != 0 && t != 30 && t != 60) { LOG("[RED] DM_FPS_TARGET=%s: must be 0, 30 or 60; using the game's own frame step", e); t = 0; }
    const char *elapsed = getenv("DM_VARIABLE_STEP");
    dm_fps_variable = fps_state_variable && elapsed && !strcmp(elapsed, "1");
    if (fps_state_variable) memset(dm_fps_state + 0x300, 0, 0x33c - 0x300);
    float f = (float)t; memcpy(dm_fps_state, &f, sizeof f);
    // Render scale of the 3D views (the stubs at Tears of the Kingdom's main+0xd5cc0, Breath of the Wild's main+0x1266880): 1.0 keeps the game's own size and dynamic resolution;
    // another factor fixes the size at that fraction (DM_RENDER_SCALE, 0.5 to 1.0). Independent of the frame step: written at target 0 too
    const char *rs = getenv("DM_RENDER_SCALE"); float sc = 1.0f;
    if (rs) { char *end; sc = strtof(rs, &end); if (end == rs || *end || !(sc >= 0.5f && sc <= 1.0f)) { LOG("[RED] DM_RENDER_SCALE=%s: must be 0.5 to 1.0; keeping the game's size", rs); sc = 1.0f; } else LOG("%s: 3D views rendered at %.2f of the game's size (DM_RENDER_SCALE)", g_fps_mod, sc); }
    memcpy(dm_fps_state + 0x10, &sc, sizeof sc);
    // The game's own dynamic resolution, for builds whose stubs read it (the DYNAMIC_RESOLUTION capability of a frame step stub: Ocarina of Time's level function): 1 lets it
    // run, 0 (the default) holds full resolution. Builds without such a stub ignore the field
    const char *dr = getenv("DM_DYNAMIC_RESOLUTION"); uint32_t dyn = dr && !strcmp(dr, "1");
    if (dr && strcmp(dr, "0") && strcmp(dr, "1")) LOG("[RED] DM_DYNAMIC_RESOLUTION=%s: must be 0 or 1; keeping full resolution", dr);
    memcpy(dm_fps_state + 0x40, &dyn, sizeof dyn);
    // Screen shape: DM_SCREEN_ASPECT, the screen's width / height between 1.3 and 1.77, makes the builds with screen-shape stubs
    // (Breath of the Wild 1.9.0's patches.py) render that shape: the output keeps its width (1920) and takes the height that gives the ratio, a multiple of 48 so the
    // 2/3-size layout space (1280 wide) stays whole: 1.43 → 1920x1344 and 1280x896. State +0x48 u32 output height, +0x4c u32 layout height, +0x50 its float; 0 = 16:9
    const char *as = getenv("DM_SCREEN_ASPECT");
    if (as && *as && strcmp(as, "0") && strcmp(as, "auto")) {   // 0: 16:9; auto: the iOS front end resolves it to the screen's shape (a Mac window has none)
        char *end; float a = strtof(as, &end);
        if (end == as || *end || !(a >= 1.3f && a < 1.77f)) LOG("[RED] DM_SCREEN_ASPECT=%s: a width / height from 1.3 to 1.77; keeping 16:9", as);
        else {
            uint32_t oh = (uint32_t)(1920.0f / a / 48.0f + 0.5f) * 48, lh = oh * 2 / 3; float lf = (float)lh;
            memcpy(dm_fps_state + 0x48, &oh, 4); memcpy(dm_fps_state + 0x4c, &lh, 4); memcpy(dm_fps_state + 0x50, &lf, 4);
#if PLAT_APPLE   // shortcut: the Vulkan replay (Android) has no present_shape yet, so a taller screen keeps the 16:9 picture shape there
            extern void mtl_present_screen(uint32_t w, uint32_t h); mtl_present_screen(1920, oh);   // the picture's shape for a texture that follows it (nvn_mtl.m present_shape)
#endif
            const char *ms = getenv("DM_SCREEN_ASPECT_SITES"); uint32_t mask = ms ? (uint32_t)strtoul(ms, NULL, 0) : 0xffffffffu;   // the stubs of the game's own conversions, one bit each (+0x54)
            memcpy(dm_fps_state + 0x54, &mask, 4);
            if (ms) LOG("%s: screen shape: conversion sites %#x (DM_SCREEN_ASPECT_SITES)", g_fps_mod, mask);
            // The field of view: views of the screen's ratio (the scene, the HUD's camera) keep 16:9's sides and show more above and below (patches.py's sead::PerspectiveProjection stubs)
            float r = 1920.0f / (float)oh, k = (16.0f / 9.0f) / r, tol = 0.01f;
            const char *fo = getenv("DM_SCREEN_FOV"); if (fo && !strcmp(fo, "off")) tol = -1.0f;   // trials: the scene keeps the game's vertical angle (no view matches); the HUD camera still widens
            memcpy(dm_fps_state + 0x58, &r, 4); memcpy(dm_fps_state + 0x5c, &k, 4); memcpy(dm_fps_state + 0x60, &tol, 4);
            float wide = 16.0f / 9.0f, wtol = 0.001f, far = 10000.0f;   // the HUD camera's projection: 16:9, near 1, far 10000 (+0x74 / +0x78 / +0x7c)
            memcpy(dm_fps_state + 0x74, &wide, 4); memcpy(dm_fps_state + 0x78, &wtol, 4); memcpy(dm_fps_state + 0x7c, &far, 4);
            // The HUD at the taller edges (patches.py duo_anchor.c, +0x80..+0x98): the shift (half the layout height over 360), the stretch of full-screen panes, the edge rule's
            // distance, the listed corner widgets' distance, a full-screen pane's width and height in the 1280x720 space, and the tallest one still stretched (a menu's
            // background is about 720 tall, the weapon wheel's gradient 1280; the map's tiles are left alone anyway)
            // (Mac, a Master Mode save: an edge distance of 280 takes the menus' title bars (286 to 320), the map's frame pieces (284 to 360) and the bottom guides (-318) along
            // as whole rows; 330 left the title bars and the rupee count in the middle while the hearts moved. Text moves with its widget since the rule runs where global
            // matrices are computed. Only panes as wide and as tall as the screen are stretched: a width of 0 stretched the inventory's half-width side panel past its top
            // and bottom bars). DM_SCREEN_HUD=<edge>,<listed>,<full-screen width>,<full-screen height>[,<tallest>]
            // overrides them for trials
            float anc[7] = {(float)lh / 2 - 360.0f, (float)lh / 720.0f, 280.0f, 100.0f, 1270.0f, 710.0f, 1300.0f};
            const char *hv = getenv("DM_SCREEN_HUD");
            if (hv && sscanf(hv, "%f,%f,%f,%f,%f", &anc[2], &anc[3], &anc[4], &anc[5], &anc[6]) < 4) LOG("[RED] DM_SCREEN_HUD=%s: <edge>,<listed>,<full width>,<full height>[,<tallest>]; keeping the rest", hv);
            memcpy(dm_fps_state + 0x80, anc, sizeof anc);
            LOG("%s: screen shape: HUD moves out by %.0f (edge %.0f, listed widgets %.0f), panes %.0fx%.0f or larger stretched %.3f", g_fps_mod, anc[0], anc[2], anc[3], anc[4], anc[5], anc[1]);
            LOG("%s: screen shape %.3f: output 1920x%u, layout 1280x%u (DM_SCREEN_ASPECT; only builds with screen-shape stubs follow it)", g_fps_mod, a, oh, lh);
        }
    }
    char cap[32]; snprintf(cap, sizeof cap, ", capped at %d fps", t);
    LOG("%s: frame step %s%s (%s)", g_fps_mod, !t ? "as the game sets it" : "in whole vsyncs decided by the host", t ? cap : "", e ? "DM_FPS_TARGET" : "game profile fps_target");
    // The frame limit (DM_FPS_LIMIT, on Android the profile's fps_limit) caps the step too (hle_fpslock.c dm_fps_step_fold)
    dm_fps_step_fold();
}
// The SDK placement loop is a single change. Validate every original word before writing any.
static void apply_alias_cuts(module_t *m, uint64_t alias) {
    if (!m->n_alias_cut || alias >= (64ull << 30)) return;
    if (m->n_alias_cut != sizeof m->alias_cut / sizeof *m->alias_cut || m->text_end > m->size)
        die("%s: incomplete alias placement loop", m->name);
    for (unsigned i = 0; i < m->n_alias_cut; i++) {
        uint64_t off = m->alias_cut[i].off;
        if (off >= m->text_end || m->text_end - off < 4 || (i && off <= m->alias_cut[i-1].off) ||
            *(uint32_t *)(m->base + off) != m->alias_cut[i].old_word)
            die("%s: alias placement mismatch at %#llx", m->name, (unsigned long long)off);
    }
    for (unsigned i = 0; i < m->n_alias_cut; i++)
        *(uint32_t *)(m->base + m->alias_cut[i].off) = m->alias_cut[i].new_word;
}

static void install_key_page(module_t *m) {
    const char *as = getenv("DM_ALIAS_SIZE");
    apply_alias_cuts(m, as && *as ? strtoull(as, NULL, 0) : DM_GAME_MEM_ALIAS);
    if (m->key_page_off + m->key_page_size > m->size) die("%s: key page out of range", m->name);
    uint64_t *page = (uint64_t *)(m->base + m->key_page_off);
    memset(page, 0, m->key_page_size);
    for (unsigned i = 0; i < KEY_N; i++) page[m->key_idx[i]] = plat_slot_key_entry(i);
    // Apple: an entry is pthread key × 8, and 0 means the key was never created (the game would read TSD slot 0, the pthread self pointer). Android: the entries are the slots'
    // offsets in the thread's slot block, and K18's is 0 by design. On both, two slots must not share an entry
#if PLAT_APPLE
    for (int k = 0; k < KEY_N; k++) if (!page[m->key_idx[k]]) die("%s: key page entry %d is 0 (host key not created) -- the game would read TSD slot 0", m->name, k);
#endif
    for (int k = 0; k < KEY_N; k++) for (int j = 0; j < k; j++) if (page[m->key_idx[k]] == page[m->key_idx[j]]) die("%s: key page entries %d and %d are both %#llx", m->name, j, k, (unsigned long long)page[m->key_idx[k]]);
    if (mprotect(m->base + m->key_page_off, m->key_page_size, PROT_READ)) die("%s key page mprotect", m->name);
    if (m->fps_state_off) install_fps_state(m);
    if (!strcmp(m->name, "main")) {
        uint64_t off = m->fps_limit_state_off;
        uint64_t end = m->patch_off > 0 ? (uint64_t)m->patch_off : m->back_off ? m->back_off : m->image_size;
        if (off && (m->fps_state_off || off % 0x4000 || off != m->key_page_off + m->key_page_size ||
                    off >= end || end - off < sizeof(uint32_t) || off >= m->size || m->size - off < sizeof(uint32_t)))
            die("%s: frame limit state word out of range", m->name);
        dm_fps_limit_state = off ? (uint32_t *)(m->base + off) : NULL;
    }
}

static void register_gates(module_t *m, const char *dir) {
    char path[1024], line[256]; snprintf(path, sizeof path, "%s/%s.gates.tsv", dir, m->name);
    FILE *f = fopen(path, "r");
    int ng = 0;
    if (f) {
        unsigned long ret, orig; char kind[16]; int arg;
        while (fgets(line, sizeof line, f))
            if (sscanf(line, "%lx %15s %d %lx", &ret, kind, &arg, &orig) == 4) { gate_register((uint64_t)m->base + ret, kind, arg, orig); ng++; }
        fclose(f);
    }
    LOG("%s: gates %d patch_off %#llx keys %lu/%lu/%lu/%lu", m->name, ng, m->patch_off, (unsigned long)(plat_slot_key_entry(KEY_K18) / 8),
        (unsigned long)(plat_slot_key_entry(KEY_KTLS) / 8), (unsigned long)(plat_slot_key_entry(KEY_KTLR) / 8), (unsigned long)(plat_slot_key_entry(KEY_KGATE) / 8));
}

// DT_RELR (from SDK 20; all three modules of The Legend of Zelda: Breath of the Wild 1.9.0 have it): a compact table of relative relocations with the addend in the slot (*slot += base).
// Each 8-byte entry: even = a new start offset (relocate it, the pointer moves to the next slot); odd = a bitmap whose bits 1-63 stand for the 63 slots after the pointer, which then moves on by 63 slots.
// Without it main's GOT and vtables hold module offsets (main's RELA keeps only symbol relocations)
static unsigned relr_apply(module_t *m, uint64_t relr, uint64_t relrsz, uint64_t delta) {
    const uint64_t *e = (const uint64_t *)(m->base + relr); uint64_t *where = NULL; unsigned n = 0;
    for (uint64_t i = 0; i < relrsz / 8; i++) {
        uint64_t v = e[i];
        if (!(v & 1)) { where = (uint64_t *)(m->base + v); *where++ += delta; n++; continue; }
        if (!where) die("%s: DT_RELR bitmap entry with no start before it", m->name);
        for (unsigned b = 0; (v >>= 1); b++) if (v & 1) { where[b] += delta; n++; }
        where += 63;
    }
    return n;
}

// PEANUTS: the one exception to Horizon's binding in bind_sym. The sdk's private libopus (functions renamed nncodecLibopus_*) keeps its constant tables under libopus's
// plain names (eMeans, tf_select_table, silk_*). A game that links its own libopus defines the same names, and by load order the sdk's decoder would read the game's
// tables, another build's layout (Minecraft Dungeons' main is floating point: a 100-byte eMeans against the sdk's 25): decoded 10-20 dB low, small and muffled. On the
// console that decoder never runs (the hwopus service decodes); hle_codec.c decodes with it in place of the service, so these tables bind to the sdk's own copy.
// Only data objects in the sdk's read-only segment, so no other binding changes (docs/reference/audio.md#the-sdks-opus-decoder-read-the-games-libopus-tables)
static int sdk_libopus_table(module_t *m, const Elf64_Sym *s, uint64_t self) {
    static int has_libopus = -1;
    if (strcmp(m->name, "sdk")) return 0;
    if (has_libopus < 0) has_libopus = module_sym(m, "nncodecLibopus_opus_decode") != NULL;
    int object = (s->st_info & 0xf) == 1;   // STT_OBJECT
    int read_only = self >= (uint64_t)m->base + m->ro_off && self < (uint64_t)m->base + m->data_off;
    if (!has_libopus || !object || !read_only || m->strtab[s->st_name] == '_') return 0;   // '_': C++ names (vtables, typeinfo) keep Horizon's binding
    static int logged;
    if (!logged++) LOG("sdk: libopus tables (%s, ...) bind to the sdk's own copy (its software OpusDecoder stands in for the hardware decoder)", m->strtab + s->st_name);
    return 1;
}

// The address a symbol relocation of module m binds to, as Horizon's rtld would with the modules loaded now (forced take-over, then the loaded modules in load order, then HLE / stub).
// *other: the module's own definition was taken over by an earlier module's; *weak0: an undefined weak symbol nothing defines, bound to 0
static uint64_t bind_sym(module_t *m, const Elf64_Sym *s, int *other, int *weak0) {
    uint64_t v = (uint64_t)force_lookup(m->strtab + s->st_name);
    *other = *weak0 = 0;
    // Symbols the module defines itself are also looked up globally in load order (the ELF default; Horizon's rtld does the same): the definition of an earlier-loaded module overrides a later one; only local / non-default visibility binds to itself.
    // Engage's main defines its own operator new / delete (Unity's memory manager) and sdk has a copy too (forwarding to malloc / free): previously sdk bound its own delete,
    // so blocks from main's new were freed by sdk's libc++ string code into the SDK heap, and CentralHeap::Free reported NotNMallocPtr
    if (!v && s->st_shndx) {
        uint64_t self = (uint64_t)m->base + s->st_value;
        v = ELF64_ST_BIND(s->st_info) == STB_LOCAL || ELF64_ST_VISIBILITY(s->st_other) != STV_DEFAULT ? self : resolve_sym(m, m->strtab + s->st_name);
        if (!v) v = self;
        if (v != self && sdk_libopus_table(m, s, self)) v = self;
        *other = v != self;
    }
    // An undefined weak symbol that no module defines and the host does not implement is 0, as Horizon's rtld binds it: the code tests its address before calling it.
    // Octopath Traveler 0's main imports the thread_local init function _ZTHN13LowLevelTasks5FTask10ActiveTaskE weakly; a named stub made it look defined and the game called it
    const char *nm = m->strtab + s->st_name;
    *weak0 = !v && !s->st_shndx && ELF64_ST_BIND(s->st_info) == STB_WEAK && !loaded_sym(nm) && !hle_implements(nm);
    if (!v && !*weak0) v = resolve_sym(m, nm);
    return v;
}

typedef struct { const Elf64_Rela *tab[2]; uint64_t n[2]; uint64_t relr, relrsz; } relocs_t;
static relocs_t relocs_of(const module_t *m) {
    uint64_t rela = 0, relasz = 0, jmprel = 0, pltsz = 0; relocs_t r = {0};
    for (const Elf64_Dyn *d = m->dyn; d->d_tag; d++) switch (d->d_tag) {
        case DT_RELA: rela = d->d_un.d_ptr; break;
        case DT_RELASZ: relasz = d->d_un.d_val; break;
        case DT_JMPREL: jmprel = d->d_un.d_ptr; break;
        case DT_PLTRELSZ: pltsz = d->d_un.d_val; break;
        case DT_RELR: r.relr = d->d_un.d_ptr; break;
        case DT_RELRSZ: r.relrsz = d->d_un.d_val; break;
    }
    r.tab[0] = (const Elf64_Rela *)(m->base + rela); r.tab[1] = (const Elf64_Rela *)(m->base + jmprel);
    r.n[0] = relasz / sizeof(Elf64_Rela); r.n[1] = pltsz / sizeof(Elf64_Rela);
    return r;
}

static void relocate(module_t *m) {
    relocs_t rl = relocs_of(m);
    int cnt[3] = {0}, nint = 0, nweak0 = 0;
    unsigned nrelr = rl.relr ? relr_apply(m, rl.relr, rl.relrsz, (uint64_t)m->base) : 0;
    for (int t = 0; t < 2; t++)
        for (uint64_t i = 0; i < rl.n[t]; i++) {
            const Elf64_Rela *r = &rl.tab[t][i];
            uint64_t *where = (uint64_t *)(m->base + r->r_offset);
            unsigned type = ELF64_R_TYPE(r->r_info), si = ELF64_R_SYM(r->r_info);
            if (type == R_AARCH64_RELATIVE) { *where = (uint64_t)m->base + r->r_addend; cnt[0]++; continue; }
            const Elf64_Sym *s = &m->symtab[si]; int other, weak0;
            uint64_t v = bind_sym(m, s, &other, &weak0);
            if (other && nint++ < 8) LOG("%s: %s bound to an earlier module's definition (%s)", m->name, m->strtab + s->st_name, module_of((void *)v) ? module_of((void *)v)->name : "?");
            if (weak0 && nweak0++ < 8) LOG("%s: undefined weak %s bound to 0", m->name, m->strtab + s->st_name);
            if (type == R_AARCH64_JUMP_SLOT) { *where = v; cnt[2]++; }
            else { *where = v + r->r_addend; cnt[1]++; }       // ABS64 / GLOB_DAT
        }
    if (!m->nro || m->loads <= 1)
        LOG("%s: reloc relative=%d relr=%u abs/glob=%d jump=%d%s", m->name, cnt[0], nrelr, cnt[1], cnt[2], nint ? " (some bound to an earlier module's definition)" : "");
    if (nint > 8) LOG("%s: %d bound to an earlier module's definition in all", m->name, nint);
}

// ---- NRO modules (nn::ro, hle_ro.c) ----
// A game may load modules at run time: nn::ro::LoadModule hands over an NRO image it read from its files (Super Smash Bros. Ultimate: the fighters' code, 98 NROs in data.arc, whose
// exports main imports: 1,045 lua2cpp::create_agent_* functions). iOS runs no code loaded at run time, so the NROs are rewritten offline like the other modules (dm/tools/nro_collect.py,
// patch_nso.py) and listed in <patched dir>/nro.tsv with their SHA-256. All are mapped at start (code read-only + execute from then on); none takes part in symbol lookups until the game
// loads it. A load restores the NRO's data and bss as rewritten (after the first), relocates it against the modules loaded then, in load order (Horizon's rtld does the same), and binds the
// symbol relocations of the modules loaded before it that it defines and nothing loaded defined (Horizon: BindVariables, and functions bound lazily at their first call): main's lua2cpp
// imports are stubs until then. Only data is written, so the same works with code embedded in the iOS executable. An unload binds every relocation that pointed into the NRO again
static void map_image(module_t *m, const char *dir);
static uint8_t g_refused[16][32]; static int g_nrefused;   // NROs the pack refused (online SDKs, nro.tsv rows named "refused")
int nro_refused(const uint8_t sha256[32]) {
    for (int i = 0; i < g_nrefused && i < 16; i++) if (!memcmp(g_refused[i], sha256, 32)) return 1;
    return 0;
}
static FILE *open_nros(const char *dir) {
    char path[1024]; snprintf(path, sizeof path, "%s/nro.tsv", dir);
    const char *off = getenv("DM_NRO");
    if (off && !atoi(off)) { LOG("NRO: loading off (DM_NRO=0): every LoadModule fails"); return NULL; }
    return fopen(path, "r");
}
// Final Fantasy X/X-2 registers 1,432 NROs, exceeding the old 128-slot array before nnMain. Size both tables from the actual manifest before any module pointer escapes;
// never realloc them, since nn::ro handles and the activation list retain module_t pointers. Refused SDK rows need no slot.
static void allocate_modules(int n, FILE *nros) {
    char line[512], name[16];
    if (n <= 0) die("no modules to load");
    if (nros) {
        while (fgets(line, sizeof line, nros)) {
            if (line[0] == '#' || sscanf(line, "%15s", name) != 1 || !strcmp(name, "refused")) continue;
            if (n == INT_MAX) die("too many modules");
            n++;
        }
        if (ferror(nros) || fseek(nros, 0, SEEK_SET)) die("cannot read NRO manifest");
    }
    g_mod_capacity = n;
    g_mod = calloc((size_t)n, sizeof *g_mod); g_loaded = calloc((size_t)n, sizeof *g_loaded);
    if (!g_mod || !g_loaded) die("cannot allocate %d module slots", n);
}
static void preload_nros(const char *dir, FILE *f) {
    char path[1024], line[512]; snprintf(path, sizeof path, "%s/nro.tsv", dir);
    if (!f) return;
    int n0 = g_nmod; size_t data = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        char name[16], hex[65]; unsigned size;
        if (sscanf(line, "%15s %64s %u", name, hex, &size) != 3 || strlen(hex) != 64) die("%s: bad row %s", path, line);
        if (!strcmp(name, "refused")) {   // an online SDK the pack left out (dm/tools/nro_collect.py ONLINE_SDKS): LoadModule refuses its hash
            if (g_nrefused < (int)(sizeof g_refused / sizeof *g_refused)) for (int k = 0; k < 32; k++) sscanf(hex + 2 * k, "%2hhx", &g_refused[g_nrefused][k]);
            g_nrefused++; continue;
        }
        if (g_nmod >= g_mod_capacity) die("%s: NRO manifest grew while loading", path);
        module_t *m = &g_mod[g_nmod];
        strlcpy(m->name, name, sizeof m->name); m->nro = 1; m->nro_size = size;
        for (int k = 0; k < 32; k++) sscanf(hex + 2 * k, "%2hhx", &m->sha256[k]);
        read_layout(m, dir); map_image(m, dir); parse_dynamic(m); register_gates(m, dir);
        // The NRO header gives initialized data separately from bss. Keep only those bytes: bss is known zero before the first load, even for FFX's 925 MB static heap.
        m->pristine_len = *(const uint32_t *)(m->base + 0x34);
        if (*(const uint32_t *)(m->base + 0x30) != m->data_off || m->pristine_len > m->key_page_off - m->data_off) die("%s: NRO data layout mismatch", m->name);
        data += m->pristine_len;
        g_nmod++;
    }
    fclose(f);
    LOG("NRO: %d modules mapped (%s), loaded when the game asks; initialized data %.1f MB, snapshotted on first load", g_nmod - n0, path, data / 1048576.0);
}

module_t *nro_find(const uint8_t sha256[32]) {
    for (int i = 0; i < g_nmod; i++) if (g_mod[i].nro && !memcmp(g_mod[i].sha256, sha256, 32)) return &g_mod[i];
    return NULL;
}

// Bind the symbol relocations of module k again: those whose symbol nm defines (load) or whose slot points into nm (unload). Returns how many changed
static unsigned rebind(module_t *k, module_t *nm, int load) {
    relocs_t rl = relocs_of(k); unsigned n = 0;
    uint64_t lo = (uint64_t)nm->base, hi = lo + nm->size;
    for (int t = 0; t < 2; t++)
        for (uint64_t i = 0; i < rl.n[t]; i++) {
            const Elf64_Rela *r = &rl.tab[t][i];
            unsigned type = ELF64_R_TYPE(r->r_info);
            if (type == R_AARCH64_RELATIVE) continue;
            const Elf64_Sym *s = &k->symtab[ELF64_R_SYM(r->r_info)];
            uint64_t *where = (uint64_t *)(k->base + r->r_offset), add = type == R_AARCH64_JUMP_SLOT ? 0 : (uint64_t)r->r_addend, cur = *where - add;
            if (load ? s->st_shndx || !module_sym(nm, k->strtab + s->st_name) : !(cur >= lo && cur < hi)) continue;
            int other, weak0; uint64_t v = bind_sym(k, s, &other, &weak0);
            if (v != cur) { *where = v + add; n++; }
        }
    return n;
}

// Every load of an NRO, linked or alone, starts from its data as rewritten and a zero bss. A module already loaded is not loaded again: resetting its data under a live
// user (a second CreateJitEnvironment for a plugin whose first environment is not destroyed) would pull its state from under it. The first load snapshots the initialized
// data (only those bytes: no guest code can modify an inactive NRO before it, and copying FFX/X-2's 1,432 modules eagerly committed 5.8 GB of mostly unused bss); a reload
// restores it and zeroes the bss. Call with g_modules_mu held
static void nro_reset_data(module_t *m) {
    if (m->loaded) die("NRO %s: loaded again while it is loaded%s", m->name, m->alone ? " alone (a JIT plugin whose environment was not destroyed)" : "");
    if (!m->pristine) {
        if (!(m->pristine = malloc(m->pristine_len ? m->pristine_len : 1))) die("%s: pristine data copy", m->name);
        memcpy(m->pristine, m->base + m->data_off, m->pristine_len);
    }
    if (m->loads) {
        memcpy(m->base + m->data_off, m->pristine, m->pristine_len);
        memset(m->base + m->data_off + m->pristine_len, 0, m->key_page_off - m->data_off - m->pristine_len);
    }
    m->loads++; m->loaded = 1;
}

void nro_load(module_t *m) {
    pthread_rwlock_wrlock(&g_modules_mu);
    nro_reset_data(m); g_loaded[g_nloaded++] = m;
    relocate(m);
    unsigned n = 0;
    for (int i = 0; i < g_nmod; i++) if (g_mod[i].loaded && !g_mod[i].alone && &g_mod[i] != m) n += rebind(&g_mod[i], m, 1);   // a module loaded alone binds nothing outside itself
    pthread_rwlock_unlock(&g_modules_mu);
    LOG("NRO %s loaded (load %u, base %p): %u imports of the modules loaded before bound to it", m->name, m->loads, m->base, n);
}

// A JIT plugin (hle_jit.c) runs in the jit service's own process on Horizon, beside the game but not linked with it: it is relocated against itself only (its own definitions,
// undefined weak symbols 0; Super Mario 64's EmuSystemJITPlugin.nro has only those and relative relocations) and never takes part in the game's symbol lookups
void nro_load_alone(module_t *m) {
    pthread_rwlock_wrlock(&g_modules_mu);
    nro_reset_data(m); m->alone = 1;
    relocs_t rl = relocs_of(m);
    unsigned nrel = rl.relr ? relr_apply(m, rl.relr, rl.relrsz, (uint64_t)m->base) : 0, nsym = 0;
    for (int t = 0; t < 2; t++)
        for (uint64_t i = 0; i < rl.n[t]; i++) {
            const Elf64_Rela *r = &rl.tab[t][i];
            uint64_t *where = (uint64_t *)(m->base + r->r_offset);
            unsigned type = ELF64_R_TYPE(r->r_info);
            if (type == R_AARCH64_RELATIVE) { *where = (uint64_t)m->base + r->r_addend; nrel++; continue; }
            const Elf64_Sym *s = &m->symtab[ELF64_R_SYM(r->r_info)];
            if (!s->st_shndx && ELF64_ST_BIND(s->st_info) != STB_WEAK) die("%s: %s is not defined in the module, and a module loaded alone binds nothing outside itself", m->name, m->strtab + s->st_name);
            uint64_t v = s->st_shndx ? (uint64_t)m->base + s->st_value : 0;
            *where = type == R_AARCH64_JUMP_SLOT ? v : v + r->r_addend; nsym++;
        }
    pthread_rwlock_unlock(&g_modules_mu);
    LOG("NRO %s loaded alone (load %u, base %p): %u relative relocations, %u to its own or undefined weak symbols", m->name, m->loads, m->base, nrel, nsym);
}

// Its fini has run (the caller's). Deactivated as nro_unload deactivates a linked one, under the same locks and with the same check of stacks borrowing its data; nothing to
// unbind, as no other module was bound to it
void nro_unload_alone(module_t *m) {
    pthread_rwlock_wrlock(&g_modules_mu);
    if (!m->alone) die("NRO %s: unloaded alone but not loaded alone", m->name);
    if (!svc_nro_deactivate(m)) die("NRO %s: cannot unload while a mapped stack borrows its data", m->name);
    m->alone = 0;
    pthread_rwlock_unlock(&g_modules_mu);
    LOG("NRO %s unloaded (it was loaded alone)", m->name);
}

void nro_unload(module_t *m) {
    pthread_rwlock_wrlock(&g_modules_mu);
    if (!svc_nro_deactivate(m)) die("NRO %s: cannot unload while a mapped stack borrows its data", m->name);
    for (int i = 0; i < g_nloaded; i++) if (g_loaded[i] == m) { memmove(g_loaded + i, g_loaded + i + 1, (size_t)(--g_nloaded - i) * sizeof *g_loaded); break; }
    unsigned n = 0;
    for (int i = 0; i < g_nmod; i++) if (g_mod[i].loaded && !g_mod[i].alone) n += rebind(&g_mod[i], m, 0);
    pthread_rwlock_unlock(&g_modules_mu);
    LOG("NRO %s unloaded: %u imports that pointed into it bound again", m->name, n);
}

// DM_LOADHASH=1 (diagnostics): after loading, output an address-independent sha256 per module, to prove that the load results of "early start / no early start" are byte-identical.
// Module base addresses and host ASLR differ every run, and only the values of the relocation slots change with them: copy the image and, using the same relocation table, replace every slot with an address-independent token --
// RELATIVE → (0, addend); symbol target falls in some module → (1 + module number, offset within the module); otherwise (host forced take-over / host symbol) → (name FNV, addend); all other bytes as is.
void loader_hash_log(void) {
    if (!getenv("DM_LOADHASH")) return;
    for (int k = 0; k < g_nmod; k++) {
        module_t *m = &g_mod[k];
        uint8_t *cp = malloc(m->size); memcpy(cp, m->base, m->size);
        uint64_t rela = 0, relasz = 0, jmprel = 0, pltsz = 0, relr = 0, relrsz = 0;
        for (const Elf64_Dyn *d = m->dyn; d->d_tag; d++) switch (d->d_tag) {
            case DT_RELA: rela = d->d_un.d_ptr; break; case DT_RELASZ: relasz = d->d_un.d_val; break;
            case DT_JMPREL: jmprel = d->d_un.d_ptr; break; case DT_PLTRELSZ: pltsz = d->d_un.d_val; break;
            case DT_RELR: relr = d->d_un.d_ptr; break; case DT_RELRSZ: relrsz = d->d_un.d_val; break;
        }
        // DT_RELR slots: subtracting the base makes them address-independent (done on the copy, reusing relr_apply's walk)
        if (relr) { uint8_t *b = m->base; m->base = cp; relr_apply(m, relr, relrsz, -(uint64_t)b); m->base = b; }
        const Elf64_Rela *tabs[2] = {(const Elf64_Rela *)(m->base + rela), (const Elf64_Rela *)(m->base + jmprel)};
        uint64_t sizes[2] = {relasz, pltsz}; unsigned nslot = 0;
        for (int t = 0; t < 2; t++)
            for (uint64_t i = 0; i < sizes[t] / sizeof(Elf64_Rela); i++) {
                const Elf64_Rela *r = &tabs[t][i]; uint64_t tok[1] = {0};
                if (ELF64_R_TYPE(r->r_info) != R_AARCH64_RELATIVE) {
                    uint64_t v = *(const uint64_t *)(m->base + r->r_offset); int hit = 0;
                    for (int j = 0; j < g_nmod; j++) if (v >= (uint64_t)g_mod[j].base && v < (uint64_t)g_mod[j].base + g_mod[j].size) { tok[0] = 1 + j; hit = 1; break; }
                    if (!hit) { const char *nm = m->strtab + m->symtab[ELF64_R_SYM(r->r_info)].st_name; uint64_t h = 0xcbf29ce484222325ull;
                                for (; *nm; nm++) h = (h ^ (uint8_t)*nm) * 0x100000001b3ull; tok[0] = h | 1ull << 63; }
                }
                memcpy(cp + r->r_offset, &tok[0], 8);                // The 8 slot bytes are replaced by the token head; the token tail is appended below in slot order
                nslot++;
            }
        plat_sha256_t c; plat_sha256_init(&c); plat_sha256_update(&c, cp, m->size);
        for (int t = 0; t < 2; t++)                                // Token tails (addend / offset) are appended in slot order, and together with the slot head uniquely determine the slot value
            for (uint64_t i = 0; i < sizes[t] / sizeof(Elf64_Rela); i++) {
                const Elf64_Rela *r = &tabs[t][i]; uint64_t tail = (uint64_t)r->r_addend;
                if (ELF64_R_TYPE(r->r_info) != R_AARCH64_RELATIVE) {
                    uint64_t v = *(const uint64_t *)(m->base + r->r_offset);
                    for (int j = 0; j < g_nmod; j++) if (v >= (uint64_t)g_mod[j].base && v < (uint64_t)g_mod[j].base + g_mod[j].size) { tail = v - (uint64_t)g_mod[j].base; break; }
                }
                plat_sha256_update(&c, &tail, 8);
            }
        uint8_t d[32]; plat_sha256_final(d, &c); free(cp);
        char hx[65]; for (int i = 0; i < 32; i++) snprintf(hx + 2 * i, sizeof hx - (size_t)(2 * i), "%02x", d[i]);
        LOG("DM_LOADHASH %s size %#zx relocation slots %u sha256 %s", m->name, m->size, nslot, hx);
    }
}

// ---- A served nn::jit image (hle_jit.c, dm/tools/jit_capture.py) ----
// A host that runs no code made at run time (iOS; the Mac with DM_JIT_SERVE=<dir>) serves the JIT plugin's output from an image built on the Mac. Its code reaches the modules
// with PC-relative addresses, so the modules are mapped at the image's canonical layout: one reservation holding the code memory at 0 and every module at the offset jit.tsv gives
// it (mod rows), the distances the image was built for. Modules the layout does not name are mapped as before
static uint8_t *g_jit_base; static uint64_t g_jit_span;
static struct { char name[16]; uint64_t off, size, pre; } g_jit_mod[256]; static int g_njit_mod;
// Where the image is: DM_JIT_SERVE; on iOS also the folder "jit" beside the RomFS folder (the app's jit/, staged with the RomFS). NULL: the plugin runs (the Mac's default)
const char *dm_jit_serve_dir(void) {
    static int init; static char dir[1024];
    if (!init) {
        init = 1; const char *e = getenv("DM_JIT_SERVE");
        if (e && *e) strlcpy(dir, e, sizeof dir);
#if PLAT_IOS
        else if (getenv("DM_ROMFS")) {
            snprintf(dir, sizeof dir, "%s", getenv("DM_ROMFS")); char *sl = strrchr(dir, '/'); if (sl) *sl = 0;
            strlcat(dir, "/jit", sizeof dir);
            char t[1100]; snprintf(t, sizeof t, "%s/jit.tsv", dir); if (access(t, R_OK)) dir[0] = 0;
        }
#endif
    }
    return dir[0] ? dir : NULL;
}
uint8_t *dm_jit_layout_base(void) { return g_jit_base; }
static void jit_layout_init(void) {
    const char *d = dm_jit_serve_dir(); if (!d) return;
    char path[1100], line[512]; snprintf(path, sizeof path, "%s/jit.tsv", d);
    FILE *f = fopen(path, "r"); if (!f) die("DM_JIT_SERVE: no %s", path);
    unsigned long long rx = 0, ro = 0, img = 0;
    while (fgets(line, sizeof line, f)) {
        char nm[32]; unsigned long long off, size, pre;
        if (sscanf(line, "layout	%llx	%llx	%llx", &rx, &ro, &img) == 3) continue;
        if (sscanf(line, "mod	%31s	%llx	%llx	%llx", nm, &off, &size, &pre) == 4 && g_njit_mod < 256) {
            strlcpy(g_jit_mod[g_njit_mod].name, nm, 16); g_jit_mod[g_njit_mod].off = off; g_jit_mod[g_njit_mod].size = size; g_jit_mod[g_njit_mod].pre = pre; g_njit_mod++;
            if (off + size > g_jit_span) g_jit_span = off + size;
        }
        if (!strncmp(line, "req	", 4)) break;
    }
    fclose(f);
    if (!rx || !g_njit_mod) die("%s: no layout", path);
#if PLAT_IOS
    vm_address_t a = 0;
    if (vm_allocate(mach_task_self(), &a, g_jit_span, VM_FLAGS_ANYWHERE) != KERN_SUCCESS) die("jit layout: cannot reserve %#llx bytes", (unsigned long long)g_jit_span);
    g_jit_base = (uint8_t *)a;
#else
    g_jit_base = mmap(NULL, g_jit_span, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (g_jit_base == MAP_FAILED) die("jit layout: cannot reserve %#llx bytes", (unsigned long long)g_jit_span);
#endif
    LOG("jit layout (%s): code memory and %d modules in %#llx bytes at %p", path, g_njit_mod, (unsigned long long)g_jit_span, g_jit_base);
}
// The place of module m in the layout (its base), NULL when the layout does not name it. Its size and front patch area must be those the image was built with
static uint8_t *jit_slot(module_t *m, uint64_t size, uint64_t pre) {
    for (int i = 0; g_jit_base && i < g_njit_mod; i++) if (!strcmp(g_jit_mod[i].name, m->name)) {
        if (g_jit_mod[i].size != size || g_jit_mod[i].pre != pre) die("jit layout: %s is %#llx + %#llx bytes here, %#llx + %#llx in the image: rebuild the image (dm/tools/jit_capture.py)", m->name,
            (unsigned long long)size, (unsigned long long)pre, (unsigned long long)g_jit_mod[i].size, (unsigned long long)g_jit_mod[i].pre);
        return g_jit_base + g_jit_mod[i].off;
    }
    return NULL;
}

// The render target pool's size (profile key rt_pool, rt_pool.h; rt_pool_apply below): render_cfg's max_render while a larger pool is written (hle_render.c), and the largest
// size's, which the next start can pick (hle_render.c: a change while the game runs that needs more)
static int g_rtp_raised, g_rtp_top; static unsigned g_rtp_w, g_rtp_h, g_rtp_tw, g_rtp_th;
int dm_rt_pool_max_render(unsigned *w, unsigned *h) { if (!g_rtp_raised) return 0; *w = g_rtp_w; *h = g_rtp_h; return 1; }
int dm_rt_pool_top(unsigned *w, unsigned *h) { if (!g_rtp_top) return 0; *w = g_rtp_tw; *h = g_rtp_th; return 1; }

#if PLAT_IOS
// iOS does not allow code loaded at run time to execute, and Apple allows an executable only one segment with execute permission (ITMS-90999): the image is compiled into this executable by dm/ios/tools/gen_embed.py --
// the two code blocks (original text, patch area) are sections in __TEXT, and W (the rest of ro + data + bss) is a separate RW segment. The three blocks are not adjacent in the file; here one contiguous address range is reserved,
// and they are vm_remap'ed back at their original relative positions: code pages with copy=FALSE (sharing the same signed pages with __TEXT, r-x), W with copy=TRUE (copy-on-write, paged only when used).
// The run-time layout is byte-identical to the original image. Remapping signed pages to a new address and then executing them on iOS is exactly what libffi's trampoline table (FFI_EXEC_TRAMPOLINE_TABLE) does
#include <mach/mach.h>
static void remap_at(module_t *m, vm_address_t to, const void *from, unsigned long size, boolean_t copy, vm_prot_t need) {
    vm_address_t a = to; vm_prot_t cur = 0, max = 0;
    kern_return_t kr = vm_remap(mach_task_self(), &a, size, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(), (vm_address_t)from, copy, &cur, &max, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS || a != to) die("%s vm_remap %p → %#lx (%#lx bytes) failed: %d", m->name, from, (unsigned long)to, size, kr);
    if ((cur & need) != need) die("%s permissions after vm_remap %#x, missing %#x", m->name, cur, need);
}
// The image the module sections are read from (front.h dm_set_game_image_header). getsectiondata takes any loaded image's header and applies its slide
#include "front.h"
static const struct mach_header_64 *g_game_image = &_mh_execute_header;
void dm_set_game_image_header(const void *mh) { g_game_image = mh; }
#define IMAGE_MH g_game_image
// The NRO modules (loader.c "NRO modules") are packed instead of getting sections of their own: a Mach-O file has at most 255 sections, and Super Smash Bros. Ultimate's 98 NROs would
// take 294. gen_embed.py puts their pieces one after another, each 16K aligned, in __TEXT,__dm_nro_x0 / __DM_NRO_W,__img / __TEXT,__dm_nro_x1, and __DATA,__dm_nro_tab lists them:
// 32 bytes of name, then the offset and length of its x0, W and x1 pieces in their sections (u64 each). A module name never holds an underscore, so these names meet no module's
typedef struct { char name[32]; uint64_t off[3][2]; } nro_ent;
// DM_EMBED_TAG (main.m, an app holding several programs of one game): the running program's sections are tagged (gen_embed.py --tag: __dm<tag><name>x0, …, __dm<tag>_nro_x0)
static const char *embed_tag(void) { const char *t = getenv("DM_EMBED_TAG"); return t ? t : ""; }
static int nro_pieces(const char *name, const uint8_t **x0, unsigned long *z0, const uint8_t **w, unsigned long *zw, const uint8_t **x1, unsigned long *z1) {
    unsigned long zt, s0, sw, s1;
    char st[17], s0n[17], swn[17], s1n[17]; const char *g = embed_tag();
    snprintf(st, sizeof st, "__dm%s_nro_tab", g); snprintf(s0n, sizeof s0n, "__dm%s_nro_x0", g); snprintf(swn, sizeof swn, "__DM%s_NRO_W", g); snprintf(s1n, sizeof s1n, "__dm%s_nro_x1", g);
    const nro_ent *t = (const nro_ent *)getsectiondata(IMAGE_MH, "__DATA", st, &zt);
    const uint8_t *b0 = getsectiondata(IMAGE_MH, "__TEXT", s0n, &s0), *bw = getsectiondata(IMAGE_MH, swn, "__img", &sw), *b1 = getsectiondata(IMAGE_MH, "__TEXT", s1n, &s1);
    if (!t || !b0 || !bw || !b1) return 0;
    for (unsigned long i = 0; i < zt / sizeof *t; i++) if (!strncmp(t[i].name, name, sizeof t[i].name)) {
        *x0 = b0 + t[i].off[0][0]; *z0 = t[i].off[0][1]; *w = bw + t[i].off[1][0]; *zw = t[i].off[1][1]; *x1 = b1 + t[i].off[2][0]; *z1 = t[i].off[2][1];
        return 1;
    }
    return 0;
}
static void map_image(module_t *m, const char *dir) {
    (void)dir;
    char sx0[17], sx1[17], dm[17]; const char *g = embed_tag();
    snprintf(sx0, sizeof sx0, "__dm%s%sx0", g, m->name); snprintf(sx1, sizeof sx1, "__dm%s%sx1", g, m->name); snprintf(dm, sizeof dm, "__DM%s%sW", g, m->name);
    unsigned long z0 = 0, zw = 0, z1 = 0;
    const uint8_t *x0 = NULL, *w = NULL, *x1 = NULL;
    if (m->nro) { if (!nro_pieces(m->name, &x0, &z0, &w, &zw, &x1, &z1)) die("NRO %s: not in the embedded NRO table (__DATA,__dm_nro_tab)", m->name); }
    else { x0 = getsectiondata(IMAGE_MH, "__TEXT", sx0, &z0); w = getsectiondata(IMAGE_MH, dm, "__img", &zw); x1 = getsectiondata(IMAGE_MH, "__TEXT", sx1, &z1); }
    if (!x0 || !w || !x1) die("embedded sections %s / %s / %s missing", sx0, dm, sx1);
    // The back patch area (patch_nso.py TWO) is a fourth section, __dm<name>x2; NROs never have one (nro_pieces holds three pieces)
    unsigned long z2 = 0; const uint8_t *x2 = NULL;
    if (m->back_len) {
        char sx2[17]; snprintf(sx2, sizeof sx2, "__dm%s%sx2", g, m->name);
        if (m->nro || !(x2 = getsectiondata(IMAGE_MH, "__TEXT", sx2, &z2)) || z2 != m->back_len || ((uintptr_t)x2 & 0x3FFF)) die("embedded back patch area %s missing or wrong", sx2);
    }
    // Patch area before the base (patch_off < 0): W ends at the end of data (FILE_IMAGE_LEN); bss and the key page are zero pages from vm_allocate and are not in the executable
    int front = m->patch_off < 0;
    if (z0 + zw != (front ? m->file_image_len : (uint64_t)m->patch_off) || (z0 & 0x3FFF) || (zw & 0x3FFF) || (z1 & 0x3FFF) || ((uintptr_t)x0 & 0x3FFF) || ((uintptr_t)w & 0x3FFF) || ((uintptr_t)x1 & 0x3FFF))
        die("%s embedded section layout mismatch (x0 %#lx w %#lx x1 %#lx, PATCH_OFF %#llx)", m->name, z0, zw, z1, (unsigned long long)m->patch_off);
    m->size = front ? m->image_size : m->patch_off + z1;
    uint64_t pre = front ? (uint64_t)-m->patch_off : 0;
    if (front) m->patch_len = z1;
    vm_address_t base = 0; uint8_t *slot = jit_slot(m, m->size, pre);
    if (slot) base = (vm_address_t)slot - pre;   // inside the jit layout's reservation
    else if (vm_allocate(mach_task_self(), &base, pre + m->size, VM_FLAGS_ANYWHERE) != KERN_SUCCESS) die("%s failed to reserve %#llx bytes of address space", m->name, (unsigned long long)(pre + m->size));
    base += pre;
    remap_at(m, base, x0, z0, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
    remap_at(m, base + z0, w, zw, TRUE, VM_PROT_READ | VM_PROT_WRITE);
    // A module with nothing to rewrite has an empty patch area (87 of Super Smash Bros. Ultimate's 98 NROs: no x18, SVC or TLS register use); vm_remap refuses 0 bytes
    // (KERN_INVALID_ARGUMENT), which stopped the app at launch on an iPhone at the first such NRO (found in PR #94)
    if (z1) remap_at(m, base + m->patch_off, x1, z1, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
    if (z2) remap_at(m, base + m->back_off, x2, z2, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
    m->base = (uint8_t *)base; install_key_page(m);
}
#else
// The game's window size (profile key window_fn): two leaf functions of main return the width and the height (movz w0,#imm; ret: Donkey Kong Bananza's main+0x5bf770 / +0x5bf780).
// DM_WINDOW_SIZE=<w>x<h> writes that size into them (the Android launcher's Game resolution); unset, empty or "original" writes the game's own size from the profile, so a pack
// rewritten with the older cut of the constants gives the game's size too. Only for the main build the row names, while the text is still writable (map_image, before the
// seal), and after checking each function's shape: fixed addresses never run on another build. Not on iOS: the text is embedded there as signed code (map_image above)
// A game with dynamic resolution and no window getter (Pokemon Pokopia) takes the size as a cap on its render size instead (profile key res_levels): the game keeps a table of
// sizes (u32 widths, then u32 heights, <levels> each) and picks its level from short byte lists of levels, one list per operation mode and graphics scale, stepping down the
// list when the GPU runs late. Each list whose first level is larger than the cap is rewritten to start at the largest level that fits and step down from there. The table and
// so the game's maximum stay as they are: render targets keep their size and the game draws into part of them, as its own dynamic resolution does (lowering the table's
// maximum instead broke the terrain: something else assumes the game's own maximum). Rows are checked: the table must grow, every list byte must be a level; read-only data
// is still writable here (map_image seals the text and the patch area only)
static int levels_apply(module_t *m, unsigned cw, unsigned ch) {
#ifdef DM_GAME_CATALOG
    static const struct { const char *build; uint64_t table; unsigned n, nl; struct { uint64_t off; unsigned len; } l[12]; } rows_all[][DM_WIDTH_RES_LEVELS] = DM_GAME_RES_LEVELS;
    __auto_type rows = rows_all[DM_INDEX_RES_LEVELS];
#else
    static const struct { const char *build; uint64_t table; unsigned n, nl; struct { uint64_t off; unsigned len; } l[12]; } rows[] = DM_GAME_RES_LEVELS;
#endif

    int r = -1;
    for (int i = 0; i < DM_GAME_NRES_LEVELS; i++) if (!strcmp(rows[i].build, m->build_id)) r = i;
    if (r < 0) return 0;
    unsigned n = rows[r].n;
    if (rows[r].table + 8ull * n > m->size) { LOG("[RED] res_levels: main+%#llx is outside main; the resolution stays the game's", (unsigned long long)rows[r].table); return 1; }
    const uint32_t *tw = (const uint32_t *)(m->base + rows[r].table), *th = tw + n;
    for (unsigned i = 0; i < n; i++) if (!tw[i] || !th[i] || (i && (tw[i] < tw[i - 1] || th[i] < th[i - 1]))) {
        LOG("[RED] res_levels: the size table at main+%#llx does not grow at level %u (%ux%u); the resolution stays the game's", (unsigned long long)rows[r].table, i, tw[i], th[i]); return 1;
    }
    for (unsigned k = 0; k < rows[r].nl; k++) {
        const uint8_t *p = m->base + rows[r].l[k].off;
        if (rows[r].l[k].off + rows[r].l[k].len > m->size) { LOG("[RED] res_levels: list main+%#llx is outside main; the resolution stays the game's", (unsigned long long)rows[r].l[k].off); return 1; }
        for (unsigned i = 0; i < rows[r].l[k].len; i++) if (p[i] >= n) { LOG("[RED] res_levels: list main+%#llx holds %u, not a level; the resolution stays the game's", (unsigned long long)rows[r].l[k].off, p[i]); return 1; }
    }
    int top = -1;
    for (unsigned i = 0; i < n; i++) if (tw[i] <= cw && th[i] <= ch) top = (int)i;
    if (top < 0) top = 0;
    int changed = 0;
    for (unsigned k = 0; k < rows[r].nl; k++) {
        uint8_t *p = m->base + rows[r].l[k].off;
        if (p[0] <= top) continue;
        for (unsigned i = 0; i < rows[r].l[k].len; i++) p[i] = (uint8_t)(top > (int)i ? top - (int)i : 0);
        changed++;
    }
    LOG("resolution: at most %ux%u (level %d of the game's %u, DM_WINDOW_SIZE=%ux%u): %d of %u level lists lowered", tw[top], th[top], top, n, cw, ch, changed, rows[r].nl);
    return 1;
}
// Grezzo's scene steps (profile key res_steps; Echoes of Wisdom): a table of u32 scene widths, step 0 the largest and each step smaller (the height is the width × 0.5625, as the
// game computes it), lists of six u32 steps per operation mode that the game's dynamic resolution walks (it dedups and sorts them into a vector at boot), the steps each mode
// starts at, built by one movz / movk pair (handheld in the low word, console in the high one), and each mode's starting scene size, a movz / movk pair of its own (width low,
// height high) that the scene is made with at boot: the boot's step command does not resize it (on the phone, docked stayed at 1408x792 with the steps lowered). Over both, the
// game sets each mode's step and size from datasheets/Resolution.gsheet (RomFS), a size name such as "1408x792" that a parser turns into its step by searching the names from
// step 0 (mov xN, xzr) and answering a default (movz w0) when none matches: the search starts at the cap and the default is at least the cap. The game throws
// when a mode's starting step is not in its list. With DM_WINDOW_SIZE=<w>x<h> each list whose largest size does not fit is rewritten to start at the largest step that fits and
// go down from there, and a starting step above it moves down to it, with its size; the table, so the game's own sizes, stays. Checked: the table must shrink, every list word
// and both starting steps must be steps, and each starting size must be its starting step's
static uint32_t *xpair(module_t *m, uint64_t off, unsigned *lo, unsigned *hi) {   // movz xd,#lo ; [one other] ; movk xd,#hi,lsl #32 at main+off: its movz, else NULL
    if (off + 12 > m->text_end) return NULL;
    uint32_t *w = (uint32_t *)(m->base + off);
    if ((w[0] & 0xFFE00000u) != 0xD2800000u) return NULL;
    for (int k = 1; k <= 2; k++) if ((w[k] & 0xFFE0001Fu) == (0xF2C00000u | (w[0] & 31))) { *lo = (w[0] >> 5) & 0xFFFF; *hi = (w[k] >> 5) & 0xFFFF; return w; }
    return NULL;
}
static void xpair_set(uint32_t *w, unsigned lo, unsigned hi) {
    w[0] = (w[0] & ~(0xFFFFu << 5)) | (lo << 5);
    for (int k = 1; k <= 2; k++) if ((w[k] & 0xFFE0001Fu) == (0xF2C00000u | (w[0] & 31))) { w[k] = (w[k] & ~(0xFFFFu << 5)) | (hi << 5); return; }
}
static int steps_apply(module_t *m, unsigned cw, unsigned ch) {
#ifdef DM_GAME_CATALOG
    static const struct { const char *build; uint64_t table; unsigned n; uint64_t start, size[2], parse; unsigned nl; struct { uint64_t off; unsigned len; } l[4]; } rows_all[][DM_WIDTH_RES_STEPS] = DM_GAME_RES_STEPS;
    __auto_type rows = rows_all[DM_INDEX_RES_STEPS];
#else
    static const struct { const char *build; uint64_t table; unsigned n; uint64_t start, size[2], parse; unsigned nl; struct { uint64_t off; unsigned len; } l[4]; } rows[] = DM_GAME_RES_STEPS;
#endif
    int r = -1;
    for (int i = 0; i < DM_GAME_NRES_STEPS; i++) if (!strcmp(rows[i].build, m->build_id)) r = i;
    if (r < 0) return 0;
    unsigned n = rows[r].n;
    if (rows[r].table + 4ull * n > m->size) { LOG("[RED] res_steps: main+%#llx is outside main; the resolution stays the game's", (unsigned long long)rows[r].table); return 1; }
    const uint32_t *tw = (const uint32_t *)(m->base + rows[r].table);
    for (unsigned i = 0; i < n; i++) if (!tw[i] || (i && tw[i] >= tw[i - 1])) { LOG("[RED] res_steps: the width table at main+%#llx does not shrink at step %u (%u); the resolution stays the game's", (unsigned long long)rows[r].table, i, tw[i]); return 1; }
#define STEP_H(i) ((unsigned)((float)tw[i] * 0.5625f))
    unsigned s[2], z[2][2];
    uint32_t *sw = xpair(m, rows[r].start, &s[0], &s[1]), *zw[2];
    if (!sw || s[0] >= n || s[1] >= n) { LOG("[RED] res_steps: main+%#llx is not movz / movk lsl 32 of two steps; the resolution stays the game's", (unsigned long long)rows[r].start); return 1; }
    for (int k = 0; k < 2; k++) if (!(zw[k] = xpair(m, rows[r].size[k], &z[k][0], &z[k][1])) || z[k][0] != tw[s[k]] || z[k][1] != STEP_H(s[k])) {
        LOG("[RED] res_steps: main+%#llx is not movz / movk lsl 32 of step %u's size %ux%u; the resolution stays the game's", (unsigned long long)rows[r].size[k], s[k], tw[s[k]], STEP_H(s[k])); return 1;
    }
    uint32_t *pw = rows[r].parse + 8 <= m->text_end ? (uint32_t *)(m->base + rows[r].parse) : NULL;
    if (!pw || (pw[0] & 0xFFFFFFE0u) != 0xAA1F03E0u || (pw[1] & 0xFFE0001Fu) != 0x52800000u || ((pw[1] >> 5) & 0xFFFF) >= n) {   // mov xN,xzr ; movz w0,#default
        LOG("[RED] res_steps: main+%#llx is not the size name parser's mov xN, xzr / movz w0; the resolution stays the game's", (unsigned long long)rows[r].parse); return 1;
    }
    for (unsigned k = 0; k < rows[r].nl; k++) {
        if (rows[r].l[k].off + 4ull * rows[r].l[k].len > m->size) { LOG("[RED] res_steps: list main+%#llx is outside main; the resolution stays the game's", (unsigned long long)rows[r].l[k].off); return 1; }
        const uint32_t *p = (const uint32_t *)(m->base + rows[r].l[k].off);
        for (unsigned i = 0; i < rows[r].l[k].len; i++) if (p[i] >= n) { LOG("[RED] res_steps: list main+%#llx holds %u, not a step; the resolution stays the game's", (unsigned long long)rows[r].l[k].off, p[i]); return 1; }
    }
    unsigned top = n - 1;
    for (unsigned i = n; i-- > 0;) if (tw[i] <= cw && STEP_H(i) <= ch) top = i;   // the largest size that fits, else the smallest
    int changed = 0;
    for (unsigned k = 0; k < rows[r].nl; k++) {
        uint32_t *p = (uint32_t *)(m->base + rows[r].l[k].off), lo = n;
        for (unsigned i = 0; i < rows[r].l[k].len; i++) if (p[i] < lo) lo = p[i];
        if (lo >= top) continue;
        for (unsigned i = 0; i < rows[r].l[k].len; i++) p[i] = top + i < n ? top + i : n - 1;   // the game drops the repeats
        changed++;
    }
    unsigned t[2] = {s[0] < top ? top : s[0], s[1] < top ? top : s[1]};
    xpair_set(sw, t[0], t[1]);
    for (int k = 0; k < 2; k++) xpair_set(zw[k], tw[t[k]], STEP_H(t[k]));
    // shortcut: the parser's path for a missing name (its own default, main+0x2361dc8 in Echoes) is left as it is; a sheet always names the sizes
    unsigned pd = (pw[1] >> 5) & 0xFFFF;
    pw[0] = 0xD2800000u | (top << 5) | (pw[0] & 31); pw[1] = 0x52800000u | ((pd < top ? top : pd) << 5);   // movz xN,#top ; movz w0,#max(default, top)
    LOG("resolution: 3D scene at most %ux%u (step %u of the game's %u, DM_WINDOW_SIZE=%ux%u): %d of %u step lists lowered, starting steps %u/%u -> %u/%u, sizes %ux%u/%ux%u (handheld/console)",
        tw[top], STEP_H(top), top, n, cw, ch, changed, rows[r].nl, s[0], s[1], t[0], t[1], tw[t[0]], STEP_H(t[0]), tw[t[1]], STEP_H(t[1]));
#undef STEP_H
    return 1;
}

// A game that reads its frame size from its read-only data (profile key window_row): {u32 width, u32 height} at a fixed offset of main, the row of the operation mode the profile
// starts in (Xenoblade Chronicles X: Definitive Edition's Switch 2 Edition keeps six sizes at main+0x189fd68, 3840x2160 down to 1280x720; its handheld frame is the fourth,
// 1920x1080: with 1600x900 there the game composes, crops and presents 1600x900). DM_WINDOW_SIZE=<w>x<h> writes a size no larger than the row's largest there (window_row's
// fourth column: the largest a mode of the game uses, so its targets hold it; Xenoblade Chronicles X: its docked 3840x2160, a 3D scene of 1920x1080; the game's own size
// without it); a larger one keeps the game's. Checked at load: the row must hold the game's own size, so the offset never runs on other data
static int row_apply(module_t *m, unsigned cw, unsigned ch) {
#ifdef DM_GAME_CATALOG
    static const struct { const char *build; uint64_t off; unsigned w, h, mw, mh; } rows_all[][DM_WIDTH_WINDOW_ROW] = DM_GAME_WINDOW_ROW;
    __auto_type rows = rows_all[DM_INDEX_WINDOW_ROW];
#else
    static const struct { const char *build; uint64_t off; unsigned w, h, mw, mh; } rows[] = DM_GAME_WINDOW_ROW;
#endif

    int r = -1;
    for (int i = 0; i < DM_GAME_NWINDOW_ROW; i++) if (!strcmp(rows[i].build, m->build_id)) r = i;
    if (r < 0) return 0;
    uint32_t *p = (uint32_t *)(m->base + rows[r].off);
    if (rows[r].off + 8 > m->size || rows[r].off < m->text_end) { LOG("[RED] window_row: main+%#llx is not in main's data; the resolution stays the game's", (unsigned long long)rows[r].off); return 1; }
    if (p[0] != rows[r].w || p[1] != rows[r].h) { LOG("[RED] window_row: main+%#llx holds %ux%u, not the game's %ux%u; the resolution stays the game's", (unsigned long long)rows[r].off, p[0], p[1], rows[r].w, rows[r].h); return 1; }
    if (cw > rows[r].mw || ch > rows[r].mh) { LOG("resolution: %ux%u, the game's own (DM_WINDOW_SIZE=%ux%u is larger than %ux%u: the game's targets are sized for its own modes)", rows[r].w, rows[r].h, cw, ch, rows[r].mw, rows[r].mh); return 1; }
    // The size is written in even pixels: a side below 2 would become 0
    if (cw < 2 || ch < 2) { LOG("[RED] DM_WINDOW_SIZE=%ux%u: each side must be at least 2; the resolution stays the game's %ux%u", cw, ch, rows[r].w, rows[r].h); return 1; }
    p[0] = cw & ~1u; p[1] = ch & ~1u;
    LOG("resolution: %ux%u (DM_WINDOW_SIZE; main+%#llx, the game's own %ux%u)", p[0], p[1], (unsigned long long)rows[r].off, rows[r].w, rows[r].h);
    return 1;
}

// A main build with a render_cfg row takes DM_WINDOW_SIZE as the output of its render configurations instead (hle_render.c), at run time
#include "render_cfg.h"
static int render_cfg_row(const char *build) {
#ifdef DM_GAME_CATALOG
    static const rcfg_row_t rows_all[][DM_WIDTH_RENDER_CFG] = DM_GAME_RENDER_CFG;
    __auto_type rows = rows_all[DM_INDEX_RENDER_CFG];
#else
    static const rcfg_row_t rows[] = DM_GAME_RENDER_CFG;
#endif

    for (int i = 0; i < DM_GAME_NRENDER_CFG; i++) if (rows[i].build[0] && !strcmp(rows[i].build, build)) return 1;
    return 0;
}
static int wtab_takes_size(const char *build);
static void window_apply(module_t *m) {
    if (strcmp(m->name, "main") || m->nro || render_cfg_row(m->build_id)) return;
    const char *e = getenv("DM_WINDOW_SIZE");
#ifdef DM_GAME_CATALOG
    static const struct { const char *build; uint64_t wfn, hfn; unsigned w, h; uint64_t hhz, hhk; unsigned hhw, hhh; } rows_all[][DM_WIDTH_WINDOW_FN] = DM_GAME_WINDOW_FN;
    __auto_type rows = rows_all[DM_INDEX_WINDOW_FN];
#else
    static const struct { const char *build; uint64_t wfn, hfn; unsigned w, h; uint64_t hhz, hhk; unsigned hhw, hhh; } rows[] = DM_GAME_WINDOW_FN;
#endif

    int r = -1, own = !e || !*e || !strcmp(e, "original");
    for (int i = 0; i < DM_GAME_NWINDOW_FN; i++) if (!strcmp(rows[i].build, m->build_id)) r = i;
    if (r < 0) {
        unsigned a, b; char x;
        if (own) return;
        if (sscanf(e, "%ux%u%c", &a, &b, &x) != 2 || !a || !b) { LOG("[RED] DM_WINDOW_SIZE=%s: must be <width>x<height> or original; the size stays the game's", e); return; }
        if (wtab_takes_size(m->build_id)) return;   // the window table's Resolution (window_table_apply logs it)
        if (!row_apply(m, a, b) && !levels_apply(m, a, b) && !steps_apply(m, a, b)) LOG("[RED] DM_WINDOW_SIZE=%s: the profile has no window_fn, window_row, res_levels or res_steps row for main build %s; the window stays the game's", e, m->build_id);
        return;
    }
    unsigned w = rows[r].w, h = rows[r].h;
    if (!own) {
        unsigned a, b; char x;
        if (sscanf(e, "%ux%u%c", &a, &b, &x) != 2 || !a || !b || a > 0xFFFF || b > 0xFFFF) LOG("[RED] DM_WINDOW_SIZE=%s: must be <width>x<height> or original; the window stays %ux%u", e, w, h);
        else w = a, h = b;
    }
    uint64_t fn[2] = {rows[r].wfn, rows[r].hfn}; unsigned v[2] = {w, h}, was[2];
    for (int i = 0; i < 2; i++) {
        if (fn[i] + 8 > m->text_end) { LOG("[RED] window_fn: main+%#llx is outside main's text; the window stays the pack's", (unsigned long long)fn[i]); return; }
        const uint32_t *p = (const uint32_t *)(m->base + fn[i]);
        if ((p[0] & 0xFFE0001Fu) != 0x52800000u || p[1] != 0xD65F03C0u) {
            LOG("[RED] window_fn: main+%#llx is %08x %08x, not movz w0,#imm; ret: the window stays the pack's", (unsigned long long)fn[i], p[0], p[1]); return;
        }
        was[i] = (p[0] >> 5) & 0xFFFF;
    }
    for (int i = 0; i < 2; i++) *(uint32_t *)(m->base + fn[i]) = 0x52800000u | (v[i] << 5);   // movz w0,#v (the old cut's bytes: 1920 = 00f08052, 1080 = 00878052)
    LOG("window: %ux%u (%s; main+%#llx / +%#llx; the game's own %ux%u, the pack's %ux%u)", w, h, own ? "the game's own" : "DM_WINDOW_SIZE",
        (unsigned long long)fn[0], (unsigned long long)fn[1], rows[r].w, rows[r].h, was[0], was[1]);
    // The handheld output size, a movz xN,#W / movk xN,#H,lsl #32 pair (Donkey Kong Bananza: 1920x1080 next to the window getters' 2880x1620): it gets the window's size too.
    // Left at 1920x1080, a handheld run drew its upscaler's 1920x1080 output into the resized window, showed its top-left corner (zoomed in) and rendered for 1080p (2026-11-25)
    if (own || !rows[r].hhz) return;
    uint32_t *z = (uint32_t *)(m->base + rows[r].hhz), *k = (uint32_t *)(m->base + rows[r].hhk);
    if (rows[r].hhz + 4 > m->text_end || rows[r].hhk + 4 > m->text_end || (*z & 0xFFE00000u) != 0xD2800000u || (*k & 0xFFE00000u) != 0xF2C00000u || (*z & 31) != (*k & 31)
        || ((*z >> 5) & 0xFFFF) != rows[r].hhw || ((*k >> 5) & 0xFFFF) != rows[r].hhh) {
        LOG("[RED] window_fn: the handheld size at main+%#llx / +%#llx is %08x %08x, not movz/movk of %ux%u: handheld stays the game's", (unsigned long long)rows[r].hhz,
            (unsigned long long)rows[r].hhk, *z, *k, rows[r].hhw, rows[r].hhh);
        return;
    }
    *z = (*z & 0xFFE0001Fu) | (w << 5); *k = (*k & 0xFFE0001Fu) | (h << 5);
    LOG("window: handheld %ux%u too (main+%#llx / +%#llx; the game's own %ux%u)", w, h, (unsigned long long)rows[r].hhz, (unsigned long long)rows[r].hhk, rows[r].hhw, rows[r].hhh);
}

// The window-size table (profile key window_table, window_table.h; README.md window_table): the display's 16:9 size (DM_WINDOW_DISPLAY, from the launcher) is written into the
// table entries the game starts with, so its own resize path (targets, nvnWindowSetCrop, UI) runs at that crop and the spatial NDSR pass ends at the display's size; with a
// DLSS lever, the ratio call answers the DLSS index with the Resolution setting over the crop (DM_WINDOW_SIZE; Original: the family's own DLSS output). The family is the
// Graphics quality (DM_GFX_QUALITY: quality = console + Boost, performance = handheld + Normal; hle_oe.c takes the operation mode from it, and the performance mode follows).
// DM_WINDOW_TABLE=0 turns it all off (=1 on; unset: the row's default). Every check runs before any write; a failure is one [RED] [res] line and the game's own sizes
#include "window_table.h"
#ifndef DM_GAME_WINDOW_TABLE
#define DM_GAME_WINDOW_TABLE {{"", 0, 0, {0}, {0}, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, {{0, 0, 0, 0}}, 0, {0}, 0, 0, {{0, 0, 0, {0}}}}}
#define DM_GAME_NWINDOW_TABLE 0
#endif
static const wtab_row_t *wtab_profile_rows(void) {   // the selected catalog row (one per profile variant), or the build's own macro
#ifdef DM_GAME_CATALOG
    static const wtab_row_t rows_all[][DM_WIDTH_WINDOW_TABLE] = DM_GAME_WINDOW_TABLE;
    return rows_all[DM_INDEX_WINDOW_TABLE];
#else
    static const wtab_row_t rows[] = DM_GAME_WINDOW_TABLE;
    return rows;
#endif
}
static int g_wtab_written, g_wtab_lever, g_wtab_veto;   // veto: the quality rows refused this start's setting, so docked_sr_apply writes no index either
static int g_wtab_on;                   // this main build matched an enabled row (window_table_apply sets it before it reads the mode)
static unsigned g_wtab_cw, g_wtab_ch;   // the crop written (docked_sr_apply's line)
static int g_wtab_idx = -2;             // the docked index the quality rows started with (docked_sr_apply writes it instead of reading DM_DOCKED_SR_IDX again); -2 none
static uint32_t g_wtab_fbits;           // a render-factor start (render_factor_apply writes it): the factor's bits, its pct and level 0's render; 0 none
static unsigned g_wtab_fpct, g_wtab_fw, g_wtab_fh, g_wtab_th;
static int g_rf_said;                   // the render factor's start line was logged (refused, or not applied)
#ifndef DM_GAME_DLSS_INPUT_LOWER_DIV
#define DM_GAME_DLSS_INPUT_LOWER_DIV 0
#define DM_GAME_DLSS_INPUT_UPPER_DIV 0
#endif
static void window_table_sr(module_t *m, const wtab_row_t *w);
static int wtab_enabled(int def_on) {
    const char *e = getenv("DM_WINDOW_TABLE");
    if (!e || !*e) return def_on;
    if (!strcmp(e, "0") || !strcmp(e, "1")) return *e == '1';
    static int said; if (!said++) LOG("[RED] [res] DM_WINDOW_TABLE=%s: must be 0 or 1; the profile's default (%s)", e, def_on ? "on" : "off");
    return def_on;
}
// The operation mode a window_table game starts in: 1 console (Quality, the default), 0 handheld (Performance); -1 unless this main build matched a row and the table is on:
// without a row, with a row for another main build or with the table off, the game's own mode and the in-game panel's live calls (hle_oe.c dm_opmode, gfx_live_refused;
// hle_render.c; DM_OPMODE still wins)
int dm_window_table_opmode(void) {
    const char *e = getenv("DM_GFX_QUALITY");
    if (g_wtab_on && e && *e && strcmp(e, "quality") && strcmp(e, "performance")) { static int said; if (!said++) LOG("[RED] [res] DM_GFX_QUALITY=%s: must be quality or performance; quality", e); }
    return wtab_opmode(g_wtab_on, e);
}
// 1 when a window_table row for this main build is on: DM_WINDOW_SIZE is its Resolution, not a window_fn or res_levels size (window_apply says nothing then)
static int wtab_takes_size(const char *build) {
    const wtab_row_t *rows = wtab_profile_rows();
    int r = wtab_row_of(rows, DM_GAME_NWINDOW_TABLE, build);
    return r >= 0 && wtab_enabled(rows[r].def_on);
}
int dm_window_table_written(void) { return g_wtab_written; }   // 1 when this run's crop entries were written (hle_render.c: the in-game panel's line)
int dm_window_lever(void) { return g_wtab_lever; }             // 1 when the DLSS lever is written (vka_draw.c: the game's own NDSR network is not run at these sizes)
static void window_table_apply(module_t *m) {
    const wtab_row_t *rows = wtab_profile_rows();
    if (strcmp(m->name, "main") || m->nro || !DM_GAME_NWINDOW_TABLE) return;
    int r = wtab_row_of(rows, DM_GAME_NWINDOW_TABLE, m->build_id);
    if (r < 0) { LOG("[RED] [res] window table: the profile's row is for main build %s, not %s: the game's own sizes", rows[0].build, m->build_id); return; }
    const wtab_row_t *w = &rows[r];
    if (!wtab_enabled(w->def_on)) { LOG("[res] window table: off (DM_WINDOW_TABLE): the game's own sizes"); return; }
    g_wtab_on = 1;   // before the first dm_opmode() of the table (below, window_table_sr): the Graphics quality's mode and the start-only calls follow only this
    if (!getenv("DM_OPMODE") && dm_opmode() != dm_window_table_opmode())
        LOG("[RED] [res] window table: the operation mode (%d) was read before main was loaded: the Graphics quality's mode (%d) does not apply", dm_opmode(), dm_window_table_opmode());
    if (w->nq) { window_table_sr(m, w); return; }
    int q = dm_opmode() != 0;   // (DM_OPMODE wins over the Graphics quality, as in hle_oe.c: the family and its label follow the mode the game runs in)
    unsigned ow = q ? w->oqw : w->opw, oh = q ? w->oqh : w->oph, tw = w->w[w->top], th = w->h[w->top], dw = 0, dh = 0, rw = 0, rh = 0;
    const char *de = getenv("DM_WINDOW_DISPLAY"), *re = getenv("DM_WINDOW_SIZE");
    int d = wtab_display(de, tw, th, &dw, &dh);
    if (d < 0) {
        LOG("[RED] [res] window table: DM_WINDOW_DISPLAY=%s: %s: the game's own sizes", de ? de : "(unset)",
            d == -1 ? "the launcher sends the display's 16:9 size" : d == -2 ? "must be <w>x<h>, w a multiple of 32, h = w * 9 / 16" : "larger than the game's largest window");
        return;
    }
    int rs = wtab_resolution(re, ow, oh, tw, th, &rw, &rh);
    if (rs < 0) { LOG("[RED] [res] window table: DM_WINDOW_SIZE=%s: must be original or a 16:9 size from 640x360 to %ux%u: Original (%ux%u)", re, tw, th, ow, oh); rw = ow; rh = oh; rs = 1; }
    if (w->off < m->ro_off || w->off + 8ull * w->n > m->data_off || (w->off & 3)) {
        LOG("[RED] [res] window table: main+%#llx is outside main's read-only data: the game's own sizes", (unsigned long long)w->off); return; }
    uint32_t *t = (uint32_t *)(m->base + w->off);
    for (unsigned i = 0; i < w->n; i++) if (t[2 * i] != w->w[i] || t[2 * i + 1] != w->h[i]) {
        LOG("[RED] [res] window table: entry %u at main+%#llx is %ux%u, not the profile's %ux%u: the game's own sizes", i, (unsigned long long)w->off, t[2 * i], t[2 * i + 1], w->w[i], w->h[i]);
        return;
    }
    uint32_t lw[8] = {0};
    int lever = w->dfn != 0;
    if (lever) {
        uint64_t at = w->dfn + WTAB_SPLIT;
        if (at + 4 > m->text_end || w->dpad + 28 > m->text_end) {
            LOG("[RED] [res] window table: the DLSS lever at main+%#llx / +%#llx is outside main's text: the game's own sizes", (unsigned long long)at, (unsigned long long)w->dpad); return; }
        const uint32_t *pw = (const uint32_t *)(m->base + at), *pp = (const uint32_t *)(m->base + w->dpad);
        int zero = 1; for (int i = 0; i < 7; i++) zero &= !pp[i];
        if (*pw != WTAB_LSR || !zero) {
            LOG("[RED] [res] window table: the DLSS lever's words: main+%#llx is %08x (not lsr x8, x0, #32: %08x), main+%#llx padding %s: the game's own sizes",
                (unsigned long long)at, *pw, WTAB_LSR, (unsigned long long)w->dpad, zero ? "zero" : "not zero");
            return;
        }
    }
    wtab_plan_t p;
    int e = wtab_plan(w, dw, dh, rw, rh, lever, &p);
    if (e == WTAB_OK && lever && !wtab_lever_words(w->dfn, w->dpad, w->di1, w->di2, p.num, p.den, lw)) e = WTAB_E_RATIO;
    if (e != WTAB_OK) { LOG("[RED] [res] window table: display %ux%u, Resolution %ux%u: %s: the game's own sizes", dw, dh, rw, rh, wtab_why(e)); return; }
    t[2 * w->kq] = p.cw; t[2 * w->kq + 1] = p.ch; t[2 * w->kp] = p.cw; t[2 * w->kp + 1] = p.ch;
    if (lever) {   // the padding first, then the branch into it
        for (int i = 0; i < 7; i++) ((uint32_t *)(m->base + w->dpad))[i] = lw[1 + i];
        *(uint32_t *)(m->base + w->dfn + WTAB_SPLIT) = lw[0];
        __builtin___clear_cache((char *)m->base + w->dpad, (char *)m->base + w->dpad + 28);
        __builtin___clear_cache((char *)m->base + w->dfn + WTAB_SPLIT, (char *)m->base + w->dfn + WTAB_SPLIT + 4);
    }
    g_wtab_written = 1; g_wtab_lever = lever; g_wtab_cw = p.cw; g_wtab_ch = p.ch;
    LOG("[res] window table: %s, display %ux%u, crop %ux%u written into entries %u and %u (main+%#llx; the game's own %ux%u and %ux%u)%s", q ? "Quality (console, Boost)" : "Performance (handheld, Normal)",
        dw, dh, p.cw, p.ch, w->kq, w->kp, (unsigned long long)w->off, w->w[w->kq], w->h[w->kq], w->w[w->kp], w->h[w->kp],
        p.raised ? "; the Resolution is larger than the display: the crop is the Resolution and the present scales it down" : "");
    if (lever) LOG("[res] window table: DLSS output %ux%u (%s): ratio indices %u and %u answer %u/%u at main+%#llx, through main+%#llx (the game's own ratio for every other index); the render keeps the game's "
                   "own factor of the DLSS output (the DLSS and FSR lines show it)", p.rw, p.rh, rs == 1 ? "Resolution Original, the game's own" : "DM_WINDOW_SIZE", w->di1, w->di2, p.num, p.den,
                   (unsigned long long)(w->dfn + WTAB_SPLIT), (unsigned long long)w->dpad);
    else LOG("[res] window table: no DLSS lever in the profile: the DLSS output is the crop times the game's own ratio");
}

// The quality rows (window_table.h wtab_sr_*): Resolution = the DLSS output T (DM_WINDOW_SIZE; unset or original: the game's own sizes, nothing written), Upscaling quality = the
// docked ratio index (DM_DOCKED_SR_IDX, unset 7; docked_sr_apply writes it), the crop = T / ratio into the started family's entry (console: Quality, handheld: Performance, whose
// own ratio fixes the row). The launcher offers only pairs every check passes (Profile.wtCrop); any other pair is one [RED] [res] line, the game's own sizes and no index
static const char *rf_words(module_t *m, uint32_t **wp);
static void window_table_sr(module_t *m, const wtab_row_t *w) {
    int console = dm_opmode() != 0;
    const char *re = getenv("DM_WINDOW_SIZE"), *ie = getenv("DM_DOCKED_SR_IDX"), *de = getenv("DM_WINDOW_DISPLAY"), *pe = getenv("DM_DOCKED_RENDER_PCT");
    unsigned tw = w->w[w->top], th = w->h[w->top], rw = 0, rh = 0, dw = 0, dh = 0, cw = 0, ch = 0;
    if (wtab_display(de, tw, th, &dw, &dh) < 0) dw = dh = 0;   // no display-matched T without it
    int rs = wtab_resolution(re, console ? w->oqw : w->opw, console ? w->oqh : w->oph, tw, th, &rw, &rh);
    if (rs == 1) { LOG("[res] window table: Resolution Original: the game's own sizes (%s), nothing written", console ? "console, Quality" : "handheld, Performance"); return; }
    int idx = console ? dsr_parse_idx(ie) : -1;
    if (idx == -1 && console) idx = DSR_GAME_IDX;
    int qi = console ? (idx >= 0 ? wtab_q_of_idx(w, (unsigned)idx) : -1) : wtab_q_handheld(w);
    // The render factor (DM_DOCKED_RENDER_PCT=<pct>; unset: nothing of it, the rows as before): the factor words are checked first (a read), then the candidate. A refused
    // factor (the words, handheld, the kill switch 0, an index or pct the rows do not take at T) runs its fallback row: the offered row of slot pct, else the index's own
    int pct = dsr_parse_pct(pe), fstart = 0; dsr_fpick_t fp = {0}; const char *fwhy = NULL; char fwbuf[96];
    if (pct != -1) {
        int fe = WTAB_SR_OK; uint32_t *wp = NULL;
        if (pct == -2) fwhy = "DM_DOCKED_RENDER_PCT must be 0 to 100";
        else if (!pct) fwhy = "DM_DOCKED_RENDER_PCT=0, off";
        else if (!console) fwhy = wtab_sr_why(WTAB_SR_FHAND);
        else if (rs < 0 || !wtab_t_listed(w, dw, dh, rh)) fwhy = wtab_sr_why(rs < 0 ? WTAB_SR_FORM : WTAB_SR_LIST);
        else if (idx < 0) fwhy = "DM_DOCKED_SR_IDX is not 0 to 9";
        else if ((fwhy = rf_words(m, &wp)) == NULL && (fe = wtab_factor_crop(w, (unsigned)idx, (unsigned)pct, console, rw, rh, DM_GAME_DLSS_INPUT_LOWER_DIV, &cw, &ch, &fp)) != WTAB_SR_OK)
            { snprintf(fwbuf, sizeof fwbuf, "%s", wtab_sr_why(fe)); fwhy = fwbuf; }
        if (!fwhy) fstart = 1;
        else if (console && idx >= 0 && pct > 0) qi = wtab_factor_fallback(w, (unsigned)idx, (unsigned)pct, console, dw, dh, rw, rh, DM_GAME_DLSS_INPUT_LOWER_DIV);
    }
    int e = fstart ? WTAB_SR_OK : rs < 0 ? WTAB_SR_FORM : wtab_sr_offered(w, qi, console, dw, dh, rw, rh, DM_GAME_DLSS_INPUT_LOWER_DIV, &cw, &ch);
    if (fwhy && e == WTAB_SR_OK && qi >= 0) {
        g_rf_said = 1;
        LOG("[res] render factor refused (%s): %s %% at %ux%u runs as the %s row idx %u / crop %ux%u (the game's own %#x)", fwhy, pe, rw, rh,
            console ? "1/3" : "handheld", w->q[qi].idx, cw, ch, DSR_F_GAME);
    } else if (fwhy) g_rf_said = 1;
    if (e != WTAB_SR_OK) {
        g_wtab_veto = 1;
        LOG("[RED] [res] window table: Resolution %s, %s: %s: the game's own sizes, no docked index", re, console ? (ie && *ie ? ie : "index 7") : "handheld", wtab_sr_why(e));
        if (fwhy) LOG("[res] render factor refused (%s): %s %% at %ux%u: no fallback row, the game's own sizes", fwhy, pe, rw, rh);
        return;
    }
    if (w->off < m->ro_off || w->off + 8ull * w->n > m->data_off || (w->off & 3)) {
        g_wtab_veto = 1; LOG("[RED] [res] window table: main+%#llx is outside main's read-only data: the game's own sizes, no docked index", (unsigned long long)w->off); return; }
    uint32_t *t = (uint32_t *)(m->base + w->off);
    for (unsigned i = 0; i < w->n; i++) if (t[2 * i] != w->w[i] || t[2 * i + 1] != w->h[i]) {
        g_wtab_veto = 1;
        LOG("[RED] [res] window table: entry %u at main+%#llx is %ux%u, not the profile's %ux%u: the game's own sizes, no docked index", i, (unsigned long long)w->off, t[2 * i], t[2 * i + 1], w->w[i], w->h[i]);
        return;
    }
    unsigned num = fstart ? dsr_num((unsigned)idx) : w->q[qi].num, den = fstart ? dsr_den((unsigned)idx) : w->q[qi].den;
    if (!fstart && console && (w->q[qi].num != dsr_num(w->q[qi].idx) || w->q[qi].den != dsr_den(w->q[qi].idx))) {
        g_wtab_veto = 1;
        LOG("[RED] [res] window table: quality row idx %u is %u/%u, the game's index answers %u/%u: the game's own sizes, no docked index", w->q[qi].idx, w->q[qi].num, w->q[qi].den, dsr_num(w->q[qi].idx), dsr_den(w->q[qi].idx));
        return;
    }
    if (!fstart && console) idx = (int)w->q[qi].idx;   // (a refused factor's fallback may be another index: docked_sr_apply writes this one)
    unsigned k = console ? w->kq : w->kp;
    t[2 * k] = cw; t[2 * k + 1] = ch;
    g_wtab_written = 1; g_wtab_cw = cw; g_wtab_ch = ch;
    if (console) g_wtab_idx = idx;
    if (fstart) { g_wtab_fbits = fp.bits; g_wtab_fpct = (unsigned)pct; g_wtab_fw = fp.w; g_wtab_fh = fp.h; g_wtab_th = rh; }
    char fac[48] = "";
    if (fstart) snprintf(fac, sizeof fac, ", render factor %d %%", pct);
    LOG("[res] window table: %s, Resolution %ux%u (temporal) at ratio %u/%u (%s%s) -> crop %ux%u written into entry %u (main+%#llx; the game's own %ux%u)%s%s",
        console ? "console (Quality graphics)" : "handheld (Performance graphics)", rw, rh, num, den,
        console ? (fstart ? (idx == DSR_GAME_IDX ? "docked index 7" : "docked index, DM_DOCKED_SR_IDX") : idx == DSR_GAME_IDX ? "docked index 7, the game's own" : "docked index, DM_DOCKED_SR_IDX") : "the handheld family's own", fac,
        cw, ch, k, (unsigned long long)w->off, w->w[k], w->h[k], (cw & 1) || (ch & 1) ? "; an odd side: untested" : "", rh == wtab_disp_th(dw, dh) ? "; display-matched" : "");
}

// The docked spatial-ratio index (docked_sr.h): DM_DOCKED_SR_IDX=0..9 moves the docked chain's fixed ratio index 7 (DLSS output crop / 2, spatial x2) to another one of
// the game's own (0: 10/12, DLSS output crop x 5/6, spatial x1.2), at every consumer together. Unset or 7: nothing written. Console mode only: a handheld start writes nothing. Every word is checked first; a mismatch is one [RED] [res] line and no write at all
#include "docked_sr.h"
static int g_dsr_idx = -1;
int dm_docked_sr_idx(void) { return g_dsr_idx; }   // the index written this run, -1 none (vka_draw.c: the NDSR lines)
static void docked_sr_apply(module_t *m) {
    if (strcmp(m->name, "main") || m->nro) return;
    const char *e = getenv("DM_DOCKED_SR_IDX");
    int n = dsr_parse_idx(e);
    if (g_wtab_idx >= 0) n = g_wtab_idx == DSR_GAME_IDX ? -1 : g_wtab_idx;   // the quality rows' index (a refused render factor may have changed it)
    if (n == -1) return;   // the game's own
    if (g_wtab_veto) { LOG("[res] docked SR idx: not written, the window table refused this start's setting (its [RED] line)"); return; }
    if (n == -2) { LOG("[RED] [res] DM_DOCKED_SR_IDX=%s: must be 0 to 9 (7 the game's own): the game's own docked index", e); return; }
    static const dsr_row_t rows[] = DSR_ROWS;
    const dsr_row_t *r = NULL;
    for (unsigned i = 0; i < sizeof rows / sizeof *rows; i++) if (!strcmp(rows[i].build, m->build_id)) r = &rows[i];
    if (!r) { LOG("[RED] [res] DM_DOCKED_SR_IDX=%d: no docked index sites for main build %s: the game's own", n, m->build_id); return; }
    if (dm_opmode() == 0) { LOG("[res] docked SR idx %d: handheld start (operation mode 0): nothing written, the game's own indices", n); return; }
    for (int i = 0; i < 3; i++) if (r->site[i] + 4 > m->text_end || (r->site[i] & 3)) { LOG("[RED] [res] docked SR idx: main+%#llx is outside main's text: nothing written", (unsigned long long)r->site[i]); return; }
    if (r->table < m->ro_off || r->table + 4ull * DSR_NTAB > m->data_off || (r->table & 3)) { LOG("[RED] [res] docked SR idx: main+%#llx is outside main's read-only data: nothing written", (unsigned long long)r->table); return; }
    uint32_t *s[3], *t = (uint32_t *)(m->base + r->table), sw[3];
    for (int i = 0; i < 3; i++) { s[i] = (uint32_t *)(m->base + r->site[i]); sw[i] = *s[i]; }
    int bad = dsr_check(sw, t);
    if (bad) {
        if (bad <= 3) LOG("[RED] [res] docked SR idx %d: main+%#llx is %08x, not mov w8, #7 (%08x): nothing written", n, (unsigned long long)r->site[bad - 1], sw[bad - 1], DSR_MOV_W8);
        else LOG("[RED] [res] docked SR idx %d: the DRS table at main+%#llx holds %u at entry %d, not %u: nothing written", n, (unsigned long long)r->table, t[bad - 4], bad - 4, dsr_table_own((unsigned)bad - 4));
        return;
    }
    uint32_t nt[DSR_NTAB]; dsr_table((unsigned)n, nt);
    for (unsigned i = 0; i < DSR_NTAB; i++) t[i] = nt[i];
    for (int i = 0; i < 3; i++) { *s[i] = dsr_mov(DSR_MOV_W8, (unsigned)n); __builtin___clear_cache((char *)s[i], (char *)s[i] + 4); }
    g_dsr_idx = n;
    // the crop this run starts at: the window table's when it wrote one, else the game's own Boost entry by graphics scale (DM_GRAPHICS_SCALE, else 1)
    unsigned cw = 0, ch = 0; const char *ge = getenv("DM_GRAPHICS_SCALE");
    int scale = ge && ge[0] >= '0' && ge[0] <= '2' && !ge[1] ? ge[0] - '0' : 1;
    if (g_wtab_written) { cw = g_wtab_cw; ch = g_wtab_ch; } else dsr_boost_crop(scale, &cw, &ch);
    unsigned num = dsr_num((unsigned)n), den = dsr_den((unsigned)n), ow = dsr_ceil(cw, num, den), oh = dsr_ceil(ch, num, den);
    LOG("[res] docked SR idx %d (%u/%u) at crop %ux%u -> temporal %ux%u, spatial x%.3f (%s; main+%#llx, +%#llx, +%#llx; DRS table main+%#llx = {%u, %u, %u, %u, %u, %u})%s",
        n, num, den, cw, ch, ow, oh, (double)den / num, g_wtab_written ? "the window table's crop" : ge && ge[0] >= '0' && ge[0] <= '2' && !ge[1] ? "the game's own crop, DM_GRAPHICS_SCALE" : "the game's own crop, graphics scale 1",
        (unsigned long long)r->site[0], (unsigned long long)r->site[1], (unsigned long long)r->site[2], (unsigned long long)r->table, nt[0], nt[1], nt[2], nt[3], nt[4], nt[5],
        (ow & 1) || (oh & 1) ? "; an odd side: the game's own ceil, untested" : "");
    if (ow > 3840 || oh > 2160) LOG("[RED] [res] docked SR idx %d: temporal %ux%u is larger than 3840x2160", n, ow, oh);
    if (g_wtab_fbits) return;   // a render-factor start: render_factor_apply gives the render by DRS level
    // the DLSS input by DRS level against the host's DLSS range (dlss_input_range; DM_NVN_DLSS_LOWER_DIV): below out / lower_div the game skips the DLSS evaluation
    int ld = DM_GAME_DLSS_INPUT_LOWER_DIV; const char *le = getenv("DM_NVN_DLSS_LOWER_DIV");
    if (ld && le && *le && atoi(le) >= DM_GAME_DLSS_INPUT_UPPER_DIV && atoi(le) <= 16) ld = atoi(le);
    unsigned lw = dsr_dlss_lower(ow, ld), lh = dsr_dlss_lower(oh, ld); char lv[5][48]; int below = 0;
    for (unsigned l = 0; l < 5; l++) {
        unsigned rw = dsr_level_render(cw, l), rh = dsr_level_render(ch, l); int lo = ld && (rw < lw || rh < lh); below |= lo << l;
        snprintf(lv[l], sizeof lv[l], "%ux%u (out/%.2f)%s", rw, rh, rw ? (double)ow / rw : 0.0, lo ? " BELOW" : "");
    }
    LOG("[res] docked SR idx %d: DLSS input by DRS level 0..4 (crop / 3 .. / 4, the game's own) %s, %s, %s, %s, %s; the host's DLSS range starts at %ux%u (out / %d)",
        n, lv[0], lv[1], lv[2], lv[3], lv[4], lw, lh, ld);
    if (below) LOG("[RED] [res] docked SR idx %d: DRS levels mask %#x render below the DLSS range's smallest input %ux%u (out / %d): the game skips DLSS there; DM_NVN_DLSS_LOWER_DIV=4 widens it", n, below, lw, lh, ld);
}

// The render factor (docked_sr.h dsr_factor_*; DM_DOCKED_RENDER_PCT): a render-factor start of the quality rows (window_table_sr: an r token's index at pct % of T) writes the
// factor's halves into the two words before the game's store of 1/3 (main+0x108c538, +0x53c), console only. Every word is checked first; the window table's own checks and
// its veto hold. Unset: nothing written, and no line
// The factor words of this main build: NULL and *wp when they are the game's, else why not
static const char *rf_words(module_t *m, uint32_t **wp) {
    static const dsr_row_t rows[] = DSR_ROWS; static char why[128];
    const dsr_row_t *r = NULL;
    for (unsigned i = 0; i < sizeof rows / sizeof *rows; i++) if (!strcmp(rows[i].build, m->build_id)) r = &rows[i];
    if (!r || !r->factor) { snprintf(why, sizeof why, "no render factor site for main build %.8s", m->build_id); return why; }
    if (r->factor + 8 > m->text_end || (r->factor & 3)) { snprintf(why, sizeof why, "main+%#llx is outside main's text", (unsigned long long)r->factor); return why; }
    uint32_t *p = (uint32_t *)(m->base + r->factor); int bad = dsr_factor_check(p[0], p[1]);
    if (bad) { snprintf(why, sizeof why, "main+%#llx is %08x, not %08x", (unsigned long long)(r->factor + 4 * (bad - 1)), p[bad - 1], bad == 1 ? DSR_F_MOVZ : DSR_F_MOVK); return why; }
    *wp = p; return NULL;
}
static void render_factor_apply(module_t *m) {
    if (strcmp(m->name, "main") || m->nro) return;
    const char *pe = getenv("DM_DOCKED_RENDER_PCT");
    if (!g_wtab_fbits) {
        if (pe && *pe && !g_rf_said) LOG("[res] render factor: DM_DOCKED_RENDER_PCT=%s not applied: no quality-row start this run (Resolution Original, the window table off, or not this game's main)", pe);
        return;
    }
    uint32_t *p = NULL; const char *why = g_wtab_veto ? "the window table refused this start's setting" : dm_opmode() == 0 ? "a handheld start" : rf_words(m, &p);
    if (why) { LOG("[RED] [res] render factor: %s: nothing written, the game's own factor %#x at the window table's crop %ux%u", why, DSR_F_GAME, g_wtab_cw, g_wtab_ch); return; }
    uint32_t wd[2]; dsr_factor_words(g_wtab_fbits, wd);
    p[0] = wd[0]; p[1] = wd[1]; __builtin___clear_cache((char *)p, (char *)p + 8);
    const wtab_row_t *rows = wtab_profile_rows(); unsigned slot = 0;
    for (unsigned i = 0; DM_GAME_NWINDOW_TABLE && i < rows[0].nf && i < WTAB_NF; i++) if (rows[0].fr[i].pct == g_wtab_fpct) for (unsigned j = 0; j < rows[0].fr[i].n && j < WTAB_NFC; j++) if ((int)rows[0].fr[i].idx[j] == g_wtab_idx) slot = rows[0].fr[i].slot;
    unsigned tw = wtab_tw(g_wtab_th);
    char sl[24]; if (slot) snprintf(sl, sizeof sl, "slot %u", slot); else snprintf(sl, sizeof sl, "no slot (a test value)");
    LOG("[res] render factor: %s, %u %% of %ux%u at DRS level 0 -> f %#x (%.9f; main+%#llx/%#llx = %08x %08x; the game's own %#x)", sl, g_wtab_fpct, tw, g_wtab_th, g_wtab_fbits, (double)dsr_bits_f(g_wtab_fbits),
        (unsigned long long)((uint8_t *)p - m->base), (unsigned long long)((uint8_t *)p - m->base + 4), wd[0], wd[1], DSR_F_GAME);
    char lv[4][40];
    for (unsigned l = 1; l < 5; l++) {
        unsigned a0, a1, b0, b1; dsr_level_sizes(g_wtab_cw, dsr_bits_f(g_wtab_fbits), l, &a0, &a1); dsr_level_sizes(g_wtab_ch, dsr_bits_f(g_wtab_fbits), l, &b0, &b1);
        if (a0 == a1 && b0 == b1) snprintf(lv[l - 1], sizeof lv[l - 1], "%ux%u", a0, b0); else snprintf(lv[l - 1], sizeof lv[l - 1], "%u..%ux%u..%u", a0, a1, b0, b1);
    }
    LOG("[res] render factor: predicted render at crop %ux%u: level 0 %ux%u (every rounding), levels 1-4 %s, %s, %s, %s (a range: the smallest and largest over the roundings)",
        g_wtab_cw, g_wtab_ch, g_wtab_fw, g_wtab_fh, lv[0], lv[1], lv[2], lv[3]);
}

// The render target pool (profile key rt_pool, rt_pool.h): a game that makes its render target pool from one movz in its text gets the size the setting the run starts with
// needs (DM_WINDOW_SIZE and DM_RENDER_PCT, read as hle_render.c reads them: render_cfg.h rcfg_setting): the game's own while the render size fits render_cfg's max_render and
// the output is below the row's out_h, else the smallest larger size whose max_render holds the render size (rtp_need). A device of more than 12 GB of RAM (vka_low_ram() 0:
// the same predicate as the low-RAM keys, inverted) gets at least the first larger size; DM_RT_POOL_MB=<MiB> sets it on any device (0: the game's own). Written here, while the
// text is still writable (map_image, before the seal), and only when the module's build is the row's and the word is the row's; otherwise one [RED] line and the game's own
// size. render_cfg's max_render takes the written size's only when it was written (dm_rt_pool_max_render). Not on iOS (the text is signed code there)
#include "rt_pool.h"
__attribute__((weak)) int vka_low_ram(void);
static void rt_pool_apply(module_t *m) {
#ifdef DM_GAME_CATALOG
    static const rtpool_row_t rows_all[][DM_WIDTH_RT_POOL] = DM_GAME_RT_POOL;
    __auto_type rows = rows_all[DM_INDEX_RT_POOL];
#else
    static const rtpool_row_t rows[] = DM_GAME_RT_POOL;
#endif

    if (m->nro) return;
    int r = -1, other = -1;
    for (int i = 0; i < DM_GAME_NRT_POOL; i++) if (rows[i].build[0] && !strcmp(rows[i].module, m->name)) { if (!strcmp(rows[i].build, m->build_id)) r = i; else other = i; }
    if (r < 0) {
        if (other >= 0) LOG("[RED] [res] render-target pool: the profile's rt_pool row is for %s build %s, not %s: the game's own size", m->name, rows[other].build, m->build_id);
        return;
    }
    const rtpool_row_t *row = &rows[r];
#ifdef DM_GAME_CATALOG
    static const rcfg_row_t rc_all[][DM_WIDTH_RENDER_CFG] = DM_GAME_RENDER_CFG;
    __auto_type rc = rc_all[DM_INDEX_RENDER_CFG];
#else
    static const rcfg_row_t rc[] = DM_GAME_RENDER_CFG;
#endif

    const rcfg_row_t *cfg = NULL;
    for (int i = 0; i < DM_GAME_NRENDER_CFG; i++) if (rc[i].build[0] && !strcmp(rc[i].build, m->build_id)) cfg = &rc[i];
    unsigned cw = cfg ? cfg->max_w : 0, ch = cfg ? cfg->max_h : 0, ow = 0, oh = 0, rw = 0, rh = 0; int pct = 50, need = -1;
    if (cfg) {   // game.py makes an rt_pool row need a render_cfg row of the same build
        rcfg_setting(cfg, getenv("DM_WINDOW_SIZE"), DM_GAME_RENDER_DEFAULT_OUT, getenv("DM_RENDER_PCT"), &ow, &oh, &pct);
        rcfg_render(ow, oh, pct, 0, 0, &rw, &rh);
        need = rtp_need(row, cw, ch, oh, rw, rh);
    }
    const char *e = getenv("DM_RT_POOL_MB");
    long env = rtp_env_mb(e);
    if (env == -2) LOG("[RED] [res] DM_RT_POOL_MB=%s: must be 0 (the game's own) or %u to %u MiB; the setting and the device decide", e, RTP_MIN_MB, RTP_MAX_MB);
    int why, low = &vka_low_ram ? vka_low_ram() : -1;
    unsigned mb = rtp_choose(row, low, env, need, &why);
    char whyb[160];
    if (why == 0) snprintf(whyb, sizeof whyb, "DM_RT_POOL_MB");
    else if (why == 2) snprintf(whyb, sizeof whyb, "more than 12 GB of RAM");
    else snprintf(whyb, sizeof whyb, "%s output %ux%u, render %ux%u (%d %%)%s", why == 1 ? "the setting needs it:" : "the setting:", ow, oh, rw, rh, pct,
                  why == 3 ? low > 0 ? ", a device of 12 GB or less" : low < 0 ? ", no low-RAM predicate on this host" : "" : "");
    if (row->off + 4 > m->text_end || (row->off & 3)) {
        LOG("[RED] [res] render-target pool: %s+%#llx is outside %s's text: the game's own %u MiB, max_render %ux%u", m->name, (unsigned long long)row->off, m->name, row->base_mb, cw, ch);
        return;
    }
    uint32_t was; int st = rtp_apply((uint32_t *)(m->base + row->off), row, mb, &was);
    if (st < 0) {
        LOG("[RED] [res] render-target pool: %s+%#llx is %08x, not the profile's %08x (%u MiB): nothing written, the game's own size, max_render %ux%u", m->name,
            (unsigned long long)row->off, was, row->word, row->base_mb, cw, ch);
        return;
    }
    g_rtp_raised = rtp_cap(row, st, mb, &g_rtp_w, &g_rtp_h);
    if (row->nt && env < 0) { g_rtp_top = 1; g_rtp_tw = row->max_w[row->nt - 1]; g_rtp_th = row->max_h[row->nt - 1]; }   // the next start picks by the setting too
    char wr[48];
    if (st) snprintf(wr, sizeof wr, "%08x -> %08x", was, rtp_encode(row->word, mb)); else snprintf(wr, sizeof wr, "%08x kept", was);
    LOG("[res] render-target pool %u MiB (%s%s; %s+%#llx %s): max_render %ux%u%s", mb, whyb, st ? "" : ", the game's own size", m->name, (unsigned long long)row->off, wr,
        g_rtp_raised ? g_rtp_w : cw, g_rtp_raised ? g_rtp_h : ch, g_rtp_raised ? " (rt_pool's)" : st ? " (render_cfg's: below rt_pool's sizes)" : " (render_cfg's)");
}

// The game's own job pool, sized by the host (profile key job_pool, DM_JOB_POOL). The Legend of Zelda: Echoes of Wisdom 1.1.0 hands each frame's update groups (dispatcher
// main+0x357070) to one pool (main+0x34cb500, made once behind the guard main+0x34cb560 at main+0x357454, +0x276c8b8 or +0x2770278) of hardware_concurrency() - 1 workers:
// 2 on the Switch's three application cores, priority 16, any core but 0; the main thread waits for their futures. On the Pixel 10 Pro XL in the desert town the main thread
// waited 12-16 ms a frame for them (49-51 fps, 2026-12-07). Each bl hardware_concurrency (checked: a bl followed by sub w1, w0, #1) becomes movz w0, #workers + 1; the
// workers' core pick (main+0x357580, i % (hardware_concurrency - 2) + 1) keeps the real count. DM_JOB_POOL=<workers 1..15> (at start) overrides the profile's, 0 the game's own
static void job_pool_apply(module_t *m) {
#ifdef DM_GAME_CATALOG
    static const struct { const char *build; int workers, n; uint64_t off[4]; } rows_all[][DM_WIDTH_JOB_POOL] = DM_GAME_JOB_POOL;
    __auto_type rows = rows_all[DM_INDEX_JOB_POOL];
#else
    static const struct { const char *build; int workers, n; uint64_t off[4]; } rows[] = DM_GAME_JOB_POOL;
#endif
    if (strcmp(m->name, "main") || m->nro) return;
    int r = -1;
    for (int i = 0; i < DM_GAME_NJOB_POOL; i++) if (!strcmp(rows[i].build, m->build_id)) r = i;
    if (r < 0) return;
    const char *e = getenv("DM_JOB_POOL"); int w = e && *e ? atoi(e) : rows[r].workers;
    if (w <= 0) { LOG("job pool: the game's own size (DM_JOB_POOL=0)"); return; }
    if (w > 15) { LOG("[RED] job pool: DM_JOB_POOL=%s is not 0..15: the game's own size", e); return; }
    for (int k = 0; k < rows[r].n; k++) {   // all checked first: the pool is sized at all its sites or none
        uint32_t a, b;
        if (rows[r].off[k] + 8 > m->text_end) { LOG("[RED] job pool: main+%#llx is outside main's text: the game's own size", (unsigned long long)rows[r].off[k]); return; }
        memcpy(&a, m->base + rows[r].off[k], 4); memcpy(&b, m->base + rows[r].off[k] + 4, 4);
        if (a >> 26 != 0x25 || b != 0x51000401u) { LOG("[RED] job pool: main+%#llx is %08x %08x, not bl; sub w1, w0, #1: the game's own size", (unsigned long long)rows[r].off[k], a, b); return; }
    }
    uint32_t mv = 0x52800000u | (uint32_t)(w + 1) << 5;   // movz w0, #(w + 1)
    for (int k = 0; k < rows[r].n; k++) memcpy(m->base + rows[r].off[k], &mv, 4);
    LOG("job pool: %d workers instead of hardware_concurrency - 1 (%s, %d sites)", w, e && *e ? "DM_JOB_POOL" : "the game's profile", rows[r].n);
}
// A native-aspect variant that follows the picture's shape (profile key shape_table; Fire Emblem Fortune's Weave's 4:3 mod, its patches.py _SHAPE_WORDS): the variant reads
// every value that depends on the shape from seven float words of main's text. A tall variant's words hold the 4:3 values, a wide one's (laid out wider than 16:9:
// the HUD in the middle 16:9, the squeeze and stretches on x) the 21:9 values; which one a row is follows from what its words hold. With DM_PATCH_VARIANT=<the row's
// variant> and DM_VK_PICTURE_ASPECT=<w>:<h> (the launcher's Aspect ratio › Screen shape, or a fixed shape), they are written here for that shape, while the text is still
// writable. Tall (1:1 to 16:9): cam = h / w (the 3D camera's height over width), squeeze = shape x 9/16 (the UI's y in the 16:9 frame), the UI height 1920 / shape,
// shift = (that - 1080) / 2 (the edge move), nshift = -shift, fade = 1 + shift / 360, top = half the UI height, stretch = the UI height / 1080. Wide (16:9 to 4:1):
// cam = h / w, squeeze = (16/9) / shape (the UI's x), shift = (1080 x shape - 1920) / 2 (the side move: the UI is laid out 1080 x shape wide), no y move
// (nshift 0), fade = stretch = shape x 9/16 (the full-screen layers' x), top 540. Words that hold neither set
// (another pack's cut) are left as they are, and so is a shape outside the row's range: the variant is then its 4:3 or 21:9 mod.
static void shape_apply(module_t *m) {
#ifdef DM_GAME_CATALOG
    static const struct { const char *build, *variant; uint64_t off[7]; } rows_all[][DM_WIDTH_SHAPE_TABLE] = DM_GAME_SHAPE_TABLE;
    __auto_type rows = rows_all[DM_INDEX_SHAPE_TABLE];
#else
    static const struct { const char *build, *variant; uint64_t off[7]; } rows[] = DM_GAME_SHAPE_TABLE;
#endif

    static const float four3[7] = {0.75f, 0.75f, 180.0f, -180.0f, 1.5f, 720.0f, 4.0f / 3.0f};
    static const float wide21[7] = {(float)(9.0 / 21.0), (float)(16.0 / 21.0), 300.0f, 0.0f, (float)(21.0 / 16.0), 540.0f, (float)(21.0 / 16.0)};
    static const char *names[7] = {"cam", "squeeze", "shift", "nshift", "fade", "top", "stretch"};
    if (strcmp(m->name, "main") || m->nro) return;
    const char *v = getenv("DM_PATCH_VARIANT"), *e = getenv("DM_VK_PICTURE_ASPECT");
    int r = -1;
    for (int i = 0; i < DM_GAME_NSHAPE_TABLE; i++) if (!strcmp(rows[i].build, m->build_id) && v && !strcmp(rows[i].variant, v)) r = i;
    if (r < 0 || !e || !*e) return;
    float cur[7];
    int tall = 1, wide = 1;
    for (int i = 0; i < 7; i++) {
        if (rows[r].off[i] + 4 > m->text_end) { LOG("[RED] shape_table: main+%#llx is outside main's text; the variant stays as packed", (unsigned long long)rows[r].off[i]); return; }
        memcpy(&cur[i], m->base + rows[r].off[i], 4);
        if (cur[i] != four3[i]) tall = 0;
        if (cur[i] != wide21[i]) wide = 0;
    }
    if (!tall && !wide) {
        for (int i = 0; i < 7; i++) if (cur[i] != four3[i]) { LOG("[RED] shape_table: %s at main+%#llx is %g, neither its 4:3 value %g nor its 21:9 one %g (another cut of the variant); the variant stays as packed", names[i], (unsigned long long)rows[r].off[i], cur[i], four3[i], wide21[i]); break; }
        return;
    }
    unsigned aw, ah; char x;
    if (sscanf(e, "%u:%u%c", &aw, &ah, &x) != 2 || !aw || !ah) { LOG("[RED] shape_table: DM_VK_PICTURE_ASPECT=%s is not <w>:<h>; the variant stays %s", e, tall ? "4:3" : "21:9"); return; }
    double a = (double)aw / ah;
    if (tall && (a < 1.0 - 1e-6 || a > 16.0 / 9.0 + 1e-6)) { LOG("[RED] shape_table: %s is outside 1:1..16:9; the variant stays 4:3", e); return; }
    if (wide && (a < 16.0 / 9.0 - 1e-6 || a > 4.0 + 1e-6)) { LOG("[RED] shape_table: %s is outside 16:9..4:1; the variant stays 21:9", e); return; }
    float val[7];
    if (tall) {
        double uh = 1920.0 / a, shift = (uh - 1080.0) / 2;
        float t[7] = {(float)(1.0 / a), (float)(a * 9.0 / 16.0), (float)shift, (float)-shift, (float)(1.0 + shift / 360.0), (float)(uh / 2), (float)(uh / 1080.0)};
        memcpy(val, t, sizeof val);
    } else {
        float t[7] = {(float)(1.0 / a), (float)(16.0 / 9.0 / a), (float)((1080.0 * a - 1920.0) / 2), 0.0f, (float)(a * 9.0 / 16.0), 540.0f, (float)(a * 9.0 / 16.0)};
        memcpy(val, t, sizeof val);
    }
    for (int i = 0; i < 7; i++) memcpy(m->base + rows[r].off[i], &val[i], 4);
    LOG("shape_table: variant %s (%s) laid out for %s (cam %.4f, squeeze %.4f, shift %.1f, fade %.3f, top %.1f, stretch %.4f)", v, tall ? "tall" : "wide", e, val[0], val[1], val[2], val[4], val[5], val[6]);
}

// Switch 2 SDKs (Ounce) compile with APIBKey (pacibsp / autibsp / retab) and APGAKey (pacga), both process-wide on Linux arm64, except in
// nn::os::detail::FiberImplByHorizon::Initialize (pacia x16, x9; pacia x17, x9) and nn::os::detail::DispatchFiberContext (autiasp), which sign and authenticate
// a newly initialized fiber's entry with APIAKey. On Android, Bionic's pthread_create resets APIAKey to a fresh random key per thread (PR_PAC_RESET_KEYS), so a
// fiber initialized on one thread and entered on another faults at autiasp with SIGILL (FPAC, ESR EC 0x1c: The Legend of Zelda: Ocarina of Time's nn.npln.
// thread, sdk+0x16d40c). Switching those three instructions to APIBKey (pacib / autibsp) keeps the pointer authentication and pacga frame checksum intact across
// threads
static void fiber_pac_apply(module_t *m) {
#if PLAT_ANDROID
    if (strcmp(m->name, "sdk") || m->nro) return;
    uint32_t *w = (uint32_t *)m->base; size_t n = m->text_end / 4;
    // SDK 20 (The Duskbloods Network Test, sdk 18265dae…): the same two functions with other registers and far apart (pacia x1, x9; pacia x8, x9 at sdk+0x14bb48 / +0x14bb58,
    // autiasp at sdk+0x14f6c8 behind a test of the entry's bit 0, no pacga before it). The rule that covers both forms: the module's only APIAKey instructions are one
    // pair of pacia <reg>, x9 four instructions apart and one autiasp. With any other count the older pattern below decides
    {
        size_t pair = 0, aut = 0; int npair = 0, naut = 0, nother = 0;
        for (size_t i = 0; i < n; i++) {
            if (w[i] == 0xD50323BFu) { aut = i; naut++; }                                   // autiasp
            else if (w[i] == 0xD503233Fu || (w[i] & 0xFFFFFC00u) == 0xDAC11000u) nother++;   // paciasp, autia: another use of the key
            else if ((w[i] & 0xFFFFFC00u) == 0xDAC10000u) {                                 // pacia
                if ((w[i] >> 5 & 31) == 9 && i + 4 < n && (w[i + 4] & 0xFFFFFFE0u) == 0xDAC10120u) { pair = i; npair++; i += 4; }
                else nother++;
            }
        }
        if (npair == 1 && naut == 1 && !nother) {
            w[pair] |= 0x400u; w[pair + 4] |= 0x400u; w[aut] = 0xD50323FFu;   // pacib <reg>, x9 (twice); autibsp
            LOG("sdk: FiberImplByHorizon / DispatchFiberContext switched from APIAKey to APIBKey (sdk+%#zx / +%#zx; the module's only APIAKey instructions)", pair * 4, aut * 4);
            return;
        }
    }
    for (size_t i = 0; i + 0x90 < n; i++) {
        if (w[i] != 0xDAC10130u || w[i + 4] != 0xDAC10131u) continue;   // pacia x16, x9; ...; pacia x17, x9
        for (size_t j = i + 0x40; j < i + 0x100 && j < n; j++) {
            if (w[j - 3] == 0x9AC233C2u && w[j] == 0xD50323BFu) {        // pacga x2, x30, x2; cmp x2, x1; b.ne; autiasp
                w[i] = 0xDAC10530u; w[i + 4] = 0xDAC10531u; w[j] = 0xD50323FFu;   // pacib x16, x9; pacib x17, x9; autibsp
                LOG("sdk: FiberImplByHorizon / DispatchFiberContext switched from APIAKey to APIBKey (sdk+%#zx / +%#zx)", i * 4, j * 4);
                return;
            }
        }
    }
#else
    (void)m;
#endif
}

static uint8_t *slurp(const char *path, size_t *n) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) die("open %s", path);
    struct stat st; fstat(fd, &st);
    uint8_t *p = malloc(st.st_size);
    if (read(fd, p, st.st_size) != st.st_size) die("read %s", path);
    close(fd); *n = st.st_size; return p;
}

// Pointer authentication, host side. Switch 2 modules return through RETAA/RETAB
// in every function that has a PAC prologue. On a CPU without FEAT_PAuth
// (Armv8.2: Cortex-A78/X1 and older, so Snapdragon 888) the HINT forms
// (PACIBSP/AUTIBSP) run as NOP, so the return address is never signed, but
// RETAA/RETAB are UNDEFINED and trap. Trapping them would cost a signal round
// trip per call, so rewrite them here, once, while the text is still writable:
// RETAB/RETAA become RET, which is exactly what the failed (NOP) signing leaves
// valid. The cold PAC instructions stay in crash.c's SIGILL path -- the register
// forms as NOPs, PACGA computed, since it produces a value and has no
// single-instruction stand-in. Android only: the Apple hosts always have PAuth (crash.c's dm_host_has_pac returns 1 there), and the
// host unit tests (dm/host/tests, t_nro) compile loader.c without crash.c
static void pac_patch_text(module_t *m) {
#if PLAT_ANDROID
    int dm_host_has_pac(void);   // crash.c
    if (dm_host_has_pac()) return;   // the CPU signs return addresses for real: RETAB must stay RETAB
    uint32_t *w = (uint32_t *)m->base;
    const size_t n = (size_t)(m->text_end / 4);
    size_t cnt = 0;
    for (size_t i = 0; i < n; i++) {
        const uint32_t v = w[i];
        if (v == 0xD65F0FFFu || v == 0xD65F0BFFu) { w[i] = 0xD65F03C0u; cnt++; }   // RETAB / RETAA -> RET
    }
    if (cnt) LOG("%s: %zu RETAB/RETAA returns rewritten to RET (host CPU has no PAC)", m->name, cnt);
#else
    (void)m;
#endif
}

// The module arena (Android): modules back to back in load order, as Horizon's loader places them (main, subsdk*, sdk adjacent, each after the last), so a game that
// reads a little past its own module gets the next one's bytes without a fault. The Legend of Zelda: Link's Awakening builds its main camera actor with actor profile
// 0xFFFF and indexes the profile table with it unchecked (main+0x1c180): the byte read, main+0x214c889, lies in subsdk0 on the console, and on the Mac too, where
// vm_allocate hands out ascending addresses and the modules happen to be adjacent; Linux's mmap goes top-down, left the address unmapped, and the read faulted.
// One PROT_NONE arena is reserved for the modules' spans (the sizes map_image computes) and each image is placed at the next cursor, so the layout is the console's
// up to the patch area each module carries. DM_MODULE_ARENA=0: separate mappings, as before (docs/reference/memory.md)
static uint8_t *g_arena, *g_arena_cur, *g_arena_end;
static size_t module_span(module_t *m, const char *dir) {   // what map_image maps for m, before it runs
    char path[1024]; snprintf(path, sizeof path, "%s/%s.patched.bin", dir, m->name);
    struct stat st; if (stat(path, &st)) die("stat %s", path);
    return m->patch_off < 0 ? (size_t)-m->patch_off + m->image_size : ((size_t)st.st_size + 0x3FFF) & ~(size_t)0x3FFF;
}
static void arena_reserve(module_t *mods, int n, const char **mdir) {
    const char *e = getenv("DM_MODULE_ARENA"); if (e && !strcmp(e, "0")) return;
    size_t total = 0; for (int i = 0; i < n; i++) total += module_span(&mods[i], mdir[i]);
    uint8_t *a = mmap(NULL, total, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    if (a == MAP_FAILED) { LOG("[RED] module arena of %#zx bytes not reserved: modules mapped apart", total); return; }
    g_arena = g_arena_cur = a; g_arena_end = a + total;
    LOG("module arena %p +%#zx: %d modules back to back in load order", a, total, n);
}
// An NRO (nro.tsv, preload_nros) has a mapping of its own: the arena is sized for the modules of the game's start (arena_reserve), the ones the console lays back to
// back, and an NRO mapped into it found no room ("do not fit in the module arena (0 left)": the host stopped at start for every pack with NROs). What asks whether an
// address is the game's code asks the module list (module_of), which holds the NROs too
static uint8_t *module_mmap(const char *name, size_t len, int nro) {   // the next len bytes of the arena, or a mapping of their own without one
    if (!g_arena || nro) return mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (g_arena_cur + len > g_arena_end) die("%s: %#zx bytes do not fit in the module arena (%#zx left)", name, len, (size_t)(g_arena_end - g_arena_cur));
    uint8_t *p = mmap(g_arena_cur, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
    if (p != MAP_FAILED) g_arena_cur += len;
    return p;
}

// Seal the code area immediately after copying into anonymous pages (16 KB pages): [0, text_end) and the patch area are read-only+execute, and from then on any write to the code area crashes on the spot;
// what lies between (ro and data on the same page can only go together) is writable
static void map_image(module_t *m, const char *dir) {
    char path[1024]; snprintf(path, sizeof path, "%s/%s.patched.bin", dir, m->name);
    size_t sz; uint8_t *raw = slurp(path, &sz);
    if (m->patch_off < 0) {
        // Patch area before the base: file = the first part of the image (text + ro + data) + patch area; bss and the key page are anonymous zero pages. The gap from the patch area's end to the base is left inaccessible (PROT_NONE)
        // With a back patch area (patch_nso.py TWO) the file ends with it, BACK_LEN bytes, copied to BACK_OFF in the image
        uint64_t pre = (uint64_t)-m->patch_off, fl = m->file_image_len, bl = m->back_len;
        if (sz < fl + bl) die("%s is shorter than FILE_IMAGE_LEN %#llx + BACK_LEN %#llx", path, (unsigned long long)fl, (unsigned long long)bl);
        m->size = m->image_size; m->patch_len = (sz - bl - fl + 0x3FFF) & ~0x3FFFull;
        if (m->patch_len > pre) die("%s patch area of %#llx bytes does not fit in the %#llx before the base", path, (unsigned long long)m->patch_len, (unsigned long long)pre);
        uint8_t *a = module_mmap(m->name, pre + m->size, m->nro);   // the module arena (see above)
        if (a == MAP_FAILED) die("%s mmap %#llx", m->name, (unsigned long long)(pre + m->size));
        m->base = a + pre;
        memcpy(m->base, raw, fl); memcpy(a, raw + fl, sz - bl - fl); if (bl) memcpy(m->base + m->back_off, raw + sz - bl, bl);
        free(raw);
#if PLAT_ANDROID
        if (!m->nro && m->key_page_off > fl) {
            const char *enabled = getenv("DM_GUEST_FILE");
            size_t bytes = m->key_page_off - fl;
            if (enabled && !strcmp(enabled, "1") && bytes >= (256u << 20)) {
                if (dm_module_bss_file(getenv("TMPDIR"), m->base + fl, bytes))
                    LOG("[mem] %s: %zu MiB of module BSS file-backed", m->name, bytes >> 20);
                else
                    LOG("[mem] %s: module BSS remains anonymous (%s)", m->name, strerror(errno));
            }
        }
#endif
        install_key_page(m); window_apply(m); window_table_apply(m); docked_sr_apply(m); render_factor_apply(m); shape_apply(m); job_pool_apply(m); fiber_pac_apply(m); pac_patch_text(m); rt_pool_apply(m);
#if PLAT_ANDROID
        dm_bcat_prepare_local_gifts(m);
#endif
        if (bl && mprotect(m->base + m->back_off, bl, PROT_READ | PROT_EXEC)) die("%s mprotect back patch", m->name);
        uint64_t rx = (m->text_end + 0x3FFF) & ~0x3FFFull;
        if (mprotect(m->base, rx, PROT_READ | PROT_EXEC)) die("%s mprotect text", m->name);
        if (mprotect(a, m->patch_len, PROT_READ | PROT_EXEC)) die("%s mprotect patch", m->name);
        if (pre > m->patch_len && mprotect(a + m->patch_len, pre - m->patch_len, PROT_NONE)) die("%s mprotect gap", m->name);
        return;
    }
    m->size = (sz + 0x3FFF) & ~0x3FFFull;
    m->base = module_mmap(m->name, m->size, m->nro);   // the module arena (see above)
    if (m->base == MAP_FAILED) die("%s mmap", m->name);
    memcpy(m->base, raw, sz); free(raw); install_key_page(m); window_apply(m); window_table_apply(m); docked_sr_apply(m); render_factor_apply(m); shape_apply(m); job_pool_apply(m); fiber_pac_apply(m); pac_patch_text(m); rt_pool_apply(m);
#if PLAT_ANDROID
    dm_bcat_prepare_local_gifts(m);
#endif
    uint64_t rx = (m->text_end + 0x3FFF) & ~0x3FFFull;
    if (mprotect(m->base, rx, PROT_READ | PROT_EXEC)) die("%s mprotect text", m->name);
    uint64_t po = m->patch_off & ~0x3FFFull;
    if (mprotect(m->base + po, m->size - po, PROT_READ | PROT_EXEC)) die("%s mprotect patch", m->name);
}
#endif

static char g_module_dir[1024];   // the folder the modules were loaded from (dm_module_dir)
const char *dm_module_dir(void) { return g_module_dir; }
static char g_main_dir[1024];   // the folder main was loaded from: the pack's, or its variant's (DM_PATCH_VARIANT)
const char *dm_main_dir(void) { return *g_main_dir ? g_main_dir : g_module_dir; }

// DM_PATCH_VARIANT=<name> (the launcher's Game settings › Aspect ratio: 43 for a native 4:3 mod): a module the pack has under <dir>/<name>/ (pack_android.py
// rewrite_variants, patch_nso.py VARIANT_CUTS) is loaded from there with its tables; the others, and every module without the switch, from dir
static const char *variant_dir(const char *dir, const char *name, char *buf, size_t n) {
    const char *v = getenv("DM_PATCH_VARIANT");
    if (!v || !*v || strchr(v, '/') || strchr(v, '.')) return dir;
    char p[1100]; snprintf(p, sizeof p, "%s/%s", dir, v);
    if (access(p, R_OK)) { static int told; if (!told++) LOG("[RED] DM_PATCH_VARIANT=%s: the pack has no %s/ folder (Prepare again makes it): the game runs without the variant", v, v); return dir; }
    snprintf(p, sizeof p, "%s/%s/%s.patched.bin", dir, v, name);
    if (access(p, R_OK)) return dir;   // a module the variant leaves as it is
    snprintf(buf, n, "%s/%s", dir, v);
    LOG("%s: variant %s (%s)", name, v, buf);
    return buf;
}

// The runtime linker gives each auto-loaded module the address of one shared callback slot.
// nn::ro::InitializeForRuntime writes LookupGlobalManual through that pointer during SDK startup.
static void init_rtld_manual_lookup(module_t *m) {
    static void *lookup;
    const Elf64_Sym *s = module_find_export(m, "_ZN2nn2ro6detail36g_pLookupGlobalManualFunctionPointerE");
    if (s && s->st_value >= m->data_off &&
        s->st_value < m->key_page_off && m->key_page_off - s->st_value >= sizeof(void *))
        *(void ***)(m->base + s->st_value) = &lookup;
}

void load_modules(const char *dir, const char **names, int n) {
    static char vdirs[64][1024]; const char *mdir[64];
    if (n > 64) die("%d modules: the loader takes 64", n);
    strlcpy(g_module_dir, dir, sizeof g_module_dir);
    for (int i = 0; i < n; i++) {
        mdir[i] = variant_dir(dir, names[i], vdirs[i], sizeof vdirs[i]);
        if (!strcmp(names[i], "main")) strlcpy(g_main_dir, mdir[i], sizeof g_main_dir);   // main's own folder (a variant's): the cheat engine reads main.changed.tsv there
    }
    // Map everything and parse the symbol tables first, then relocate all at once (cross-module symbols must all be in place first)
    // DM_BOOTPROF: breakdown of ① host loading (milliseconds), to set the upper bound for ③ pre-relocation / mmap
    uint64_t t0 = now_ns(), tm = 0, tp = 0, tg = 0, tr = 0, t;
    FILE *nros = open_nros(dir);
    allocate_modules(n, nros);
    for (int i = 0; i < n; i++) {
        module_t *m = &g_mod[i];
        strlcpy(m->name, names[i], sizeof m->name);
        read_layout(m, mdir[i]);
    }
    plat_slots_init();
    jit_layout_init();
#if PLAT_ANDROID
    arena_reserve(g_mod, n, mdir);   // the module arena (see map_image)
#endif
    for (int i = 0; i < n; i++) {
        module_t *m = &g_mod[i];
        t = now_ns(); map_image(m, mdir[i]); tm += now_ns() - t;   // On return the code area is already read-only+execute; from here on the loader only writes data
        if (!i) tsd_check();
        t = now_ns(); parse_dynamic(m); tp += now_ns() - t;
        t = now_ns(); register_gates(m, mdir[i]); tg += now_ns() - t;
        LOG("%s: base %p size %#zx", names[i], m->base, m->size);
        m->loaded = 1; g_loaded[g_nloaded++] = m; g_nmod++;
    }
#if PLAT_ANDROID
    g_arena = NULL;   // the arena holds the startup modules only: NROs (preload_nros) are mapped on their own, as the ro service maps them wherever there is room
#endif
    force_init();
    t = now_ns();
    for (int i = 0; i < g_nmod; i++) {
        relocate(&g_mod[i]);
        init_rtld_manual_lookup(&g_mod[i]);
    }
    tr = now_ns() - t;
    force_check();
    preload_nros(dir, nros);   // mapped now, relocated when the game loads them (hle_ro.c)
    { void hlecount_seal(void); hlecount_seal(); }   // DM_HLECOUNT: relocation done, seal the counting stub pages as read-only executable
    if (getenv("DM_SYMCHECK")) LOG("DM_SYMCHECK: %lu symbol lookups at load time, hash and linear disagree %lu", g_symchk_n, g_symchk_bad);
    if (g_flag.bootprof) LOG("① breakdown: mapping (read + copy + seal pages) %.1f ms, dynamic section parsing %.1f ms, gate registration %.1f ms, relocation + forced takeover %.1f ms, total %.1f ms",
                             tm / 1e6, tp / 1e6, tg / 1e6, tr / 1e6, (now_ns() - t0) / 1e6);
}

// Plays the role of rtld's InitModules (rtld+0x830): call each module's DT_INIT. The order is reverse of the load list:
// modules later in the list are the ones the earlier ones depend on, so the sdk module's DT_INIT, which constructs the
// libc++ globals (std::cout and friends), runs before main's static initializers, which already write to them. Forward
// order crashed Little Busters! Converted Edition at its first log line (std::ostream::write on an unconstructed cout).
// The timing is decided by nn::init::Start: after nninitStartup and _init_libc2, before nnMain (the 4th argument callback of Start).
void run_module_inits(void) {
    for (int i = g_nmod - 1; i >= 0; i--) {
        module_t *m = &g_mod[i];
        if (!m->init || m->nro) continue;   // an NRO's init runs when the game loads it (hle_ro.c)
        LOG("%s: DT_INIT +%#llx (init_array %llu entries)", m->name, m->init, m->init_arraysz / 8);
        ((void (*)(void))(m->base + m->init))();
    }
}
