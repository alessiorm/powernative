// SPDX-License-Identifier: MIT
// The Legend of Zelda: Ocarina of Time (Switch 2), main v131072 (build ID e0f3ccfaf50065ae4ea01eb5aeb13b1a): post effects set to "mobile" at the source (DM_OOT_MOBILE_FX).
//
// Where the game decides its effects. gsys's ModelSceneConfigParam (reflection main+0x35667c0, keys CreateLightMap .. CreateNdsr) has one create_<feature> bool per entry of
// the feature table at main+0x4c0b200 (43 entries of 0x20: name, flags, ...). The param object's builder (main+0x703ef0) puts feature i's create_<name> parameter at
// +0x9c8 + 0x20 i, its value at +0x9e0 + 0x20 i; the game's own data (gsys.bgmsconf in Shader/ApplicationPackage, configs "Main" and "UI") fills them. Main has
// create_ssocclusion 1, create_occluded_effect 1, create_bloom 1, create_env_cube_map 1 (UI: occluded_effect 0, so that off path is the game's own). The model scene's
// render pipeline is built once per scene by main+0xc5bd00 (`ldr x20,[x0,#0x168]`, the config), which calls each feature's creator and makes the object only when the
// value is 1: env cube map main+0x9aa980 (+0xaa0, then main+0xc3e630), SSAO main+0x9acbc0 (+0xbc0), post effects main+0xce3050 (bloom +0xe40 to +0x60, dof, colour
// correction, hdr ...), occluded effect main+0x8069d0 (+0xe60). The per-frame users test the value and the object (SSAO main+0x9270a4, main+0x636fa4, main+0xa28318).
//
// The gate (patches.py OBS row, OBS_OOT_MOBILEFX) sits on that load (main+0xc5bd24; x0 the pipeline). With DM_OOT_MOBILE_FX=<mask> the masked features' values are
// set to 0 in the config before anything is created, as if the game's data said so: the engine then never builds, runs or samples them. Bits (cost from the 25.11. field
// profile, 797x448): 1 SSAO (ssao_* computes, ~0.5 ms), 2 occluded effect (effect_sun_occlusion_cs, the sun's lens-flare occlusion, ~0.4 ms), 4 bloom (the 199x112
// bloom chain, ~1 ms). Read when a scene's pipeline is built (start-up), not live; a bit unset again gives the game's value back at the next build. Bits 1 and 4 have no
// off path the game itself uses (not phone-checked one by one).
// Bit 8 (create_env_cube_map) is retired: logged and ignored. Without it the cube map object at pipeline+0x30f0 (pipeline+0x2f00 is main+0x9aa980's x0, main+0xc5ce88;
// main+0xc3e630 stores at +0x1f0) stays null, and 23 of its 55 readers in the game's code use it unchecked: the phone crashed in the scene build at main+0xdbdbb8
// (`ldr w21,[x8,#0x2c8]`, x8 = [pipeline+0x30f0] + 0x848 or 0 from main+0xdbaf18). Its cost is throttled on the host instead (DM_VK_PASS_EVERY_KEY on the capture passes).
// Bit 16 turns the volume fog off (the froxel computes 9ed48d1011f1b48b and 5b2bb0924ecc403b, ~1 ms a frame by the 25.11. skip run). It is a field of the environment palette
// (game::wm::ResEnvPalette), not a create_<feature>: the palette's field visitor main+0x3432160 (x0 the palette, x1 the visitor; one call per field with its name) names
// VolumeFogIsEnabled with its value byte at +0x24c and its set flag at +0x264 (a getter takes the value when the flag is set, else asks the parent palette). A second gate
// (OBS_OOT_VOLFOG) on that visitor's epilogue (main+0x3434138, `ldp x20,x19,[sp,#0x90]`, every path; x20 the palette) sets value 0 and flag 1 after the game's data
// has filled them, on every palette the visitor fills. Open: the runtime reader of the field was not found on the PC (registry access by type), so that this stops the
// froxel computes and their composite is unproven; the host-level fallback is DM_VK_DISPATCH_SKIP_KEY on the two keys. Unset again: the game's value at the next load.
// Bit 32 turns depth of field off (create_dof, feature 33; built with bloom by the post effects creator main+0xce3050, which tests its value at main+0xce3100 as it
// does bloom's at main+0xce3078). Why: the zoomed-in camera (actor parameters with SwithchDofDist beside ModelAlphaZeroDistFromCamera, main+0x2763af8) costs +20..30 ms in
// two passes that exist only then: a 569x320 pass and a 284x160 pair (the near objects with the trivial PS 00ce4088af2c8e12, then Link's full material at half size with
// no depth test). That they are depth of field's near layer is the lead, not proven.
// Bit 32 is retired: logged and ignored. Without create_dof the scene build (main+0xdbb130) calls main+0xdbe9e0, which reads the object at [pipeline+0x1a58] unchecked and
// stores into it (`str w10,[x8,#0x12c8]` at main+0xdbea1c): the phone crashed there (sig 11, addr 0x12c8, 2026-12-01). Its cost needs a runtime lever instead.
// Bit 64 is that lever: the depth of field object stays, its near layer goes. agl's depth of field keeps one parameter set per view (pointers at +0x5d0, count at +0x5c8;
// set 0 is the object's own at +0x30, the others 0x588 apart, made by main+0xce3800); each set is a list of agl::utl::Parameter of 0x20 bytes (value at +0x18) whose first,
// by the names main+0xcdfb20 gives them, is near_enable (default 0; then far_enable 1, depth_blur 0, ...). The near layer is the 'dof_near_mask' pass and the near objects
// drawn again at half size without depth (284x160 at a 569x320 scene), 13-15 ms of GPU a frame zoomed in on Link (2026-12-01, after DM_VK_POOL_FB_EARLY_ALPHA). A third
// gate (OBS_OOT_DOFNEAR) on the scene manager's per-frame view update (main+0x478844, `ldr x8,[x22,#0x1a58]`; x22 the pipeline, which reads the object unchecked
// there) sets near_enable to 0 in every set, each frame. Open: whether something sets it again between the view update and the depth of field's draw.
// A per-game rule: the host sees only passes and dispatches, not which feature they belong to; the offsets and the gate are this build's.
#include "hle.h"
#include "dm.h"
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OOT_MFX_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a"
enum { PIPE_CONFIG = 0x168, CREATE_VALUE = 0x9e0, MFX_BITS = 4, MFX_RETIRED = 8, MFX_NSEEN = 8, MFX_VOLFOG = 16, MFX_DOF = 32, MFX_DOFNEAR = 64, MFX_MAX = 127, PAL_FOG = 0x24c, PAL_FOG_SET = 0x264 };
static const struct { int index; const char *name; } k_fx[MFX_BITS] = {   // index in the feature table; switch bits 1, 2, 4, 32 (8 retired, 16 the palette gate's)
    {15, "ssocclusion"}, {36, "occluded_effect"}, {35, "bloom"}, {33, "dof"}};

typedef struct { uint64_t cfg; unsigned cleared; uint8_t orig[MFX_BITS]; } mfx_seen_t;   // configs whose values we set to 0, and the game's
static mfx_seen_t g_seen[MFX_NSEEN];
static unsigned g_seen_next, g_logged, g_fog_logged;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_build_ok = -1;   // under g_lock

// The mask: 0 unset or empty; decimal or 0x hex up to 127; anything else 0, logged. Bits 1, 2, 4, 16 and 64 (8 and 32 retired)
static unsigned mfx_mask(void) {
    const char *e = getenv("DM_OOT_MOBILE_FX");
    if (!e || !*e) return 0;
    char *end;
    unsigned long v = strtoul(e, &end, 0);
    if (*end || v > MFX_MAX || e[0] == '-') { LOG("[RED] oot mobile fx: DM_OOT_MOBILE_FX=%s is not 0..127; the game's effects", e); return 0; }
    if (v & MFX_RETIRED) LOG("[RED] oot mobile fx: bit 8 (env cube map) is retired (the game crashes without the cube map); ignored");
    if (v & MFX_DOF) LOG("[RED] oot mobile fx: bit 32 (depth of field) is retired (the game crashes without the depth of field object); ignored");
    return (unsigned)v & (7u | MFX_VOLFOG | MFX_DOFNEAR);
}

static mfx_seen_t *seen(uint64_t cfg, int add) {
    for (unsigned i = 0; i < MFX_NSEEN; i++) if (g_seen[i].cfg == cfg) return &g_seen[i];
    if (!add) return NULL;
    mfx_seen_t *s = &g_seen[g_seen_next++ % MFX_NSEEN];
    memset(s, 0, sizeof *s);
    s->cfg = cfg;
    return s;
}

static void oot_mobilefx_gate(uint64_t *r, int param) {
    int reg = param & 31;
    if (reg > 28) return;
    pthread_mutex_lock(&g_lock);
    if (g_build_ok < 0) {
        g_build_ok = !strcmp(dm_main_build(), OOT_MFX_BUILD);
        if (!g_build_ok) LOG("[RED] oot mobile fx: the gate ran outside main %s; the game's effects", OOT_MFX_BUILD);
    }
    uint64_t pipe = r[reg], cfg = 0;
    if (g_build_ok && pipe && !(pipe & 7)) memcpy(&cfg, (void *)(uintptr_t)(pipe + PIPE_CONFIG), 8);
    if (cfg && !(cfg & 7)) {
        unsigned mask = mfx_mask();
        mfx_seen_t *s = seen(cfg, mask != 0);
        char line[160] = "";
        mask = (mask & 7u) | (mask & MFX_DOF ? 8u : 0);   // k_fx's order (bit 16 is the palette gate's)
        for (int b = 0; b < MFX_BITS; b++) {
            uint8_t *v = (uint8_t *)(uintptr_t)(cfg + CREATE_VALUE + 0x20 * k_fx[b].index);
            if (mask >> b & 1) {
                if (!(s->cleared >> b & 1)) { s->orig[b] = *v; s->cleared |= 1u << b; }
                *v = 0;
            } else if (s && s->cleared >> b & 1) {   // unset again: the game's value
                *v = s->orig[b];
                s->cleared &= ~(1u << b);
            }
            size_t n = strlen(line);
            snprintf(line + n, sizeof line - n, " %s %d", k_fx[b].name, *v);
        }
        if (g_logged < 8) { g_logged++; LOG("oot mobile fx: DM_OOT_MOBILE_FX=%u, scene config created with%s", mask, line); }
    }
    pthread_mutex_unlock(&g_lock);
}

// DM_OOT_VOLFOG_LOG=1 (P6 haze, 2026-12-12): the raw volume fog part of the first palettes, decoded on the PC. The visitor names VolumeFogParams1/2 at +0x40/+0x48
// (pointers to game::wm::ResEnvPalette_VolumeFog: FarDensity +0x68, NearDensity +0x8c, Mie/Rayleigh/Absorption/Emission, set flags +0xa3..+0xb6; its visitor main+0x3443044)
// and the palette's own scales +0x224..+0x238 and switches +0x249..+0x24c (IsEnabled +0x24c); a pointer is read only when it lies in the guest heap
int dm_guest_heap_readable(uint64_t a, size_t n);   // hle_svc.c
static uint64_t g_fog_seen[12];
static void volfog_hex(const char *what, uint64_t pal, uint64_t a, size_t n) {
    char line[9 * 0x30 + 1]; size_t k = 0;
    for (size_t i = 0; i < n && k + 3 < sizeof line; i += 4) k += (size_t)snprintf(line + k, sizeof line - k, "%08x ", *(const uint32_t *)(uintptr_t)(a + i));
    LOG("oot volfog palette %#llx %s @%#llx: %s", (unsigned long long)pal, what, (unsigned long long)a, line);
}
static void volfog_dump(uint64_t pal) {
    unsigned i;
    for (i = 0; i < 12 && g_fog_seen[i] && g_fog_seen[i] != pal; i++) ;
    if (i == 12 || g_fog_seen[i] == pal) return;   // each palette once, at most 12
    g_fog_seen[i] = pal;
    volfog_hex("+0x40", pal, pal + 0x40, 0x10);
    volfog_hex("+0x220", pal, pal + 0x220, 0x50);
    for (int p = 0; p < 2; p++) {
        uint64_t q = *(const uint64_t *)(uintptr_t)(pal + 0x40 + 8 * p);
        if (q && !(q & 3) && dm_guest_heap_readable(q, 0xb8)) volfog_hex(p ? "*Params2" : "*Params1", pal, q, 0xb8);
    }
}

// DM_OOT_VOLFOG_DENSITY=<factor> (P6 haze, candidate C, 2026-12-12): raise the game density at the source. Each ResEnvPalette_VolumeFog object that Params1/2 point to gets
// its four f32 density fields (NearDensity +0x8c, FarDensity +0x68, MieDensity +0x88, RayleighDensity +0x9c; bcdec/DUNST-FEHLT-2026-12-09.md Nachtrag 4) multiplied by the
// factor, once per object (its own 12-slot list, like g_fog_seen); values that are not finite or <= 0 are left alone
// obj (2026-12-14): the register is the VolumeFog object itself, at the play-time float getter main+0x458a60 (its four density loads; the load visitor above never runs in play)
static uint64_t g_dens_seen[12];
static void volfog_density(uint64_t pal, double factor, int obj) {
    static const int off[4] = { 0x8c, 0x68, 0x88, 0x9c };   // NearDensity, FarDensity, MieDensity, RayleighDensity
    static const char *nm[4] = { "near", "far", "mie", "rayleigh" };
    for (int p = 0; p < (obj ? 1 : 2); p++) {
        uint64_t q = obj ? pal : *(const uint64_t *)(uintptr_t)(pal + 0x40 + 8 * p);
        if (!q || (q & 3) || !dm_guest_heap_readable(q, 0xb8)) continue;
        unsigned i;
        for (i = 0; i < 12 && g_dens_seen[i] && g_dens_seen[i] != q; i++) ;
        if (i == 12) continue;   // each object once, at most 12
        g_dens_seen[i] = q;
        char line[320] = "";
        size_t n = (size_t)snprintf(line, sizeof line, "oot volfog density x%g: %s %#llx Params%d @%#llx", factor, obj ? "getter" : "palette", (unsigned long long)pal, obj ? 0 : p + 1, (unsigned long long)q);
        for (int k = 0; k < 4; k++) {
            float *v = (float *)(uintptr_t)(q + off[k]);
            float a = *v;
            if (isfinite(a) && a > 0.0f) *v = (float)(a * factor);
            if (n < sizeof line) n += (size_t)snprintf(line + n, sizeof line - n, " %s %g->%g", nm[k], a, *v);   // (a cut line must not move n past the buffer)
        }
        LOG("%s", line);
    }
}

// Bit 16, or DM_OOT_VOLFOG=0 (2026-12-08, its own switch for the effect pack, DM_FX_PAKET): an environment palette's fields are filled (main+0x3434138; the palette in the
// register of the parameter). DM_OOT_VOLFOG=1 keeps the game's fog even with bit 16 (the single switch wins)
static void oot_volfog_gate(uint64_t *r, int param) {
    int reg = param & 31;
    const char *e = getenv("DM_OOT_MOBILE_FX"), *f = getenv("DM_OOT_VOLFOG");   // (quietly: the scene config's gate logs a bad value)
    char *end = NULL;
    unsigned long m = e && *e && e[0] != '-' ? strtoul(e, &end, 0) : 0;
    int off = f && *f ? !strcmp(f, "0") : m <= MFX_MAX && (m & MFX_VOLFOG) && !*end;   // (end is set when m is)
    const char *lg = getenv("DM_OOT_VOLFOG_LOG");
    int dump = lg && *lg && strcmp(lg, "0");
    const char *dn = getenv("DM_OOT_VOLFOG_DENSITY");   // (quietly: empty, 0 or 1 is off, as the other two)
    double factor = 0;
    if (dn && *dn) { char *e2; factor = strtod(dn, &e2); if (e2 == dn || *e2 || !(factor > 0) || factor == 1.0) factor = 0; }
    if (reg > 28 || (!off && !dump && !factor)) return;
    pthread_mutex_lock(&g_lock);
    if (g_build_ok < 0) {
        g_build_ok = !strcmp(dm_main_build(), OOT_MFX_BUILD);
        if (!g_build_ok) LOG("[RED] oot mobile fx: the gate ran outside main %s; the game's effects", OOT_MFX_BUILD);
    }
    uint64_t pal = r[reg];
    int obj = param & 32;   // the getter rows: only the density, no dump and no off (those need the palette)
    if (dump && !obj && g_build_ok && pal && !(pal & 7)) volfog_dump(pal);
    if (factor && g_build_ok && pal && !(pal & 7)) volfog_density(pal, factor, obj);
    if (off && !obj && g_build_ok && pal && !(pal & 7)) {
        uint8_t *v = (uint8_t *)(uintptr_t)(pal + PAL_FOG), *set = (uint8_t *)(uintptr_t)(pal + PAL_FOG_SET);
        if (g_fog_logged < 4) { g_fog_logged++; LOG("oot mobile fx: volume fog off (DM_OOT_VOLFOG=0 or DM_OOT_MOBILE_FX bit 16), env palette volume fog %d (set %d) -> 0", *v, *set); }
        *v = 0;
        *set = 1;
    }
    pthread_mutex_unlock(&g_lock);
}

// Bit 64: the scene manager's view update is about to load the depth of field object (main+0x478844; the pipeline in the register of the parameter)
enum { PIPE_DOF = 0x1a58, DOF_SETS = 0x5d0, DOF_NSETS = 0x5c8, DOF_NEAR = 0x18 };
static unsigned g_near_logged, g_near_seen_on;
static void oot_dofnear_gate(uint64_t *r, int param) {
    int reg = param & 31;
    const char *e = getenv("DM_OOT_MOBILE_FX");   // (quietly: the scene config's gate logs a bad value)
    char *end;
    unsigned long m = e && *e && e[0] != '-' ? strtoul(e, &end, 0) : 0;
    if (reg > 28 || !e || !*e || *end || m > MFX_MAX || !(m & MFX_DOFNEAR)) return;
    pthread_mutex_lock(&g_lock);
    if (g_build_ok < 0) {
        g_build_ok = !strcmp(dm_main_build(), OOT_MFX_BUILD);
        if (!g_build_ok) LOG("[RED] oot mobile fx: the gate ran outside main %s; the game's effects", OOT_MFX_BUILD);
    }
    uint64_t pipe = r[reg], dof = 0, sets = 0;
    uint32_t n = 0;
    if (g_build_ok && pipe && !(pipe & 7)) memcpy(&dof, (void *)(uintptr_t)(pipe + PIPE_DOF), 8);
    if (dof && !(dof & 7)) { memcpy(&sets, (void *)(uintptr_t)(dof + DOF_SETS), 8); memcpy(&n, (void *)(uintptr_t)(dof + DOF_NSETS), 4); }
    if (sets && !(sets & 7) && n <= 16) {
        unsigned on = 0;
        for (uint32_t i = 0; i < n; i++) {
            uint64_t s;
            memcpy(&s, (void *)(uintptr_t)(sets + 8 * i), 8);
            if (!s || (s & 7)) continue;
            uint8_t *v = (uint8_t *)(uintptr_t)(s + DOF_NEAR);
            on += *v != 0;
            *v = 0;
        }
        if (on) g_near_seen_on++;
        if (g_near_logged < 4 || (on && g_near_seen_on <= 4)) {   // the first calls, and the first frames the game had turned it on
            g_near_logged++;
            LOG("oot mobile fx: DM_OOT_MOBILE_FX bit 64, depth of field near layer off: %u parameter sets, %u had near_enable on (%u such frames so far)", n, on, g_near_seen_on);
        }
    }
    pthread_mutex_unlock(&g_lock);
}

__attribute__((constructor)) static void oot_mobilefx_attach(void) {
    gate_obs_set(OBS_OOT_MOBILEFX, oot_mobilefx_gate); gate_obs_set(OBS_OOT_VOLFOG, oot_volfog_gate); gate_obs_set(OBS_OOT_DOFNEAR, oot_dofnear_gate);
}
