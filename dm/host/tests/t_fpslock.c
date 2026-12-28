// Exercise production build gates and frame-limit writes against sparse synthetic module memory; Unreal's rows come from the console variables the rewriter names in main's fixups,
// a target frame rate the game steps by from the field it names there (FPS_TARGET_PTR, FPS_TARGET_FIELD), Unreal's fixed frame rate on GEngine (UE_FIXED_RATE_PTR / _FIELD), and
// Unity's targetFrameRate and vSyncCount from its internal-call table (UNITY_*).
// A framework step count row of the tests' own (hle_fpslock.c fps_steps rows; the profile's are DM_GAME_FPS_STEPS): the framework at [[main+0x100000]+8], mode +0x210, count +0x214
#include "../hle.h"
#undef DM_GAME_FPS_MAX
static int test_fps_max = 120;
#define DM_GAME_FPS_MAX test_fps_max
static int test_high = 120;   // what the frame step's hold allows (hle_nvn.c)
int nvn_fps_high_now(void) { return test_high; }
#define DM_FPS_STEPS_ROWS {{"5eb5eb5eb5eb5eb5eb5eb5eb5eb5eb5e", 0x100000, 0x210, 0x214, 1, {0x8}}}
#define DM_FPS_NSTEPS_ROWS 1
// A draw-every-other-step flag row of the tests' own (hle_fpslock.c fps_half_draw rows; the profile's are DM_GAME_FPS_HALF_DRAW): bit 0 of the byte at nro0+0x1235
#define DM_FPS_HALF_ROWS {{"nro0", "4a1f4a1f4a1f4a1f4a1f4a1f4a1f4a1f", 0x1235, 0x01}}
#define DM_FPS_NHALF_ROWS 1
// A frame interval with a mode row of the tests' own (hle_fpslock.c fps_vmode rows; the profile's are DM_GAME_FPS_VMODE): the interval at [main+0x100000]+0x10, the mode byte at
// [main+0x100100]+0x301
#define DM_FPS_VMODE_ROWS {{"7e57e57e57e57e57e57e57e57e57e57e", 0x100000, 0x10, 0x100100, 0x301}}
#define DM_FPS_NVMODE_ROWS 1
#define DM_TEST_PIN 1   // sead_pin runs on the Mac here, so the start-up path of the pin is tested, not only sead_pin_wanted
#include "../hle_fpslock.c"
static int movie_hz;
int dm_movie_hz(void) { return movie_hz; }
static int game_itv = 1;
int dm_nvn_game_interval(void) { return game_itv; }
#include <assert.h>
#include <math.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static module_t test_modules[2];
module_t *g_mod = test_modules;
int g_nmod;
static int writes;
void dm_guest_write_prepare(void *p, size_t n) { (void)p; assert(n == 1 || n == 4 || n == 8); writes++; }
static void (*g_float_gate)(uint64_t *, int), (*g_ctl_gate)(uint64_t *, int), (*g_sead_gate)(uint64_t *, int), (*g_vm_iv_gate)(uint64_t *, int), (*g_vm_mode_gate)(uint64_t *, int);
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) {
    if (id == OBS_SEAD_STEP) g_float_gate = fn;
    if (id == OBS_SEAD_CTL) g_ctl_gate = fn;
    if (id == OBS_SEAD_RATE) g_sead_gate = fn;
    if (id == OBS_FPS_VMODE_IV) g_vm_iv_gate = fn;
    if (id == OBS_FPS_VMODE_MODE) g_vm_mode_gate = fn;
}
static int g_ctl_present;   // the gate that observes sead's controller
static int g_gate_present, g_vm_iv_present, g_vm_mode_present;   // the sead rate gate; the mode pair's two setter gates, each in the pack or not
int gate_obs_present(int id) { return id == OBS_SEAD_CTL ? g_ctl_present : id == OBS_FPS_VMODE_IV ? g_vm_iv_present : id == OBS_FPS_VMODE_MODE ? g_vm_mode_present : g_gate_present; }

// adrp / add of a module offset into register r, at word i of the text (module offsets: the text at 0)
static void cvar(const char *name, uint64_t off) { strcpy(g_mod[0].ue_cvar[g_mod[0].n_ue_cvar].name, name); g_mod[0].ue_cvar[g_mod[0].n_ue_cvar++].off = off; }

static void adrp_add(uint32_t *t, uint32_t i, int r, uint64_t target) {
    int64_t imm = (int64_t)((target & ~0xfffull) - ((i * 4ull) & ~0xfffull)) >> 12;
    t[i] = 0x90000000u | (uint32_t)(imm & 3) << 29 | (uint32_t)((imm >> 2) & 0x7ffff) << 5 | (uint32_t)r;
    t[i + 1] = 0x91000000u | (uint32_t)(target & 0xfff) << 10 | (uint32_t)r << 5 | (uint32_t)r;
}
static void frostbite_reg(uint8_t *base, uint32_t at, uint64_t ptr_off, int with_enable) {
    uint32_t *t = (uint32_t *)base;
    int64_t imm = (int64_t)((ptr_off & ~0xfffull) - (((at + 1) * 4ull) & ~0xfffull)) >> 12;
    t[at] = with_enable ? (0x39400000u | (0x1f5u << 10) | 8u) : 0xD503201Fu;   // ldrb w8, [x0, #0x1f5] or nop
    t[at + 1] = 0x90000000u | (uint32_t)(imm & 3) << 29 | (uint32_t)((imm >> 2) & 0x7ffff) << 5 | 9u;   // adrp x9, page
    t[at + 2] = 0x6F01F7C1u;   // fmov v1.2d, #30.0
    t[at + 3] = 0xF9400000u | (uint32_t)((ptr_off & 0xfff) >> 3) << 10 | 9u << 5 | 9u;   // ldr x9, [x9, #lo]
    t[at + 4] = 0x3C808000u | 9u << 5 | 1u;   // stur q1, [x9, #8]
}
// A Frostbite main in miniature: the class name and field names in read-only data, the class record and its field list, the static constructor's registration of the
// type info and a reader's settings lookup in the text, the instance cache word and the instance
static uint8_t *frostbite(uint8_t *base, uint8_t *inst) {
    g_mod[0].text_end = 0x1000; g_mod[0].ro_off = 0x2000; g_mod[0].size = 0x13000000;
    uint64_t b = (uint64_t)(uintptr_t)base, rec = 0x3008, fields = 0x3100, rec2 = 0x3058, fields2 = 0x3160, ti = 0x40000, cache = 0x41000;
    static const char names[] = "\0SimulationTimeSettingsX\0SimulationTimeSettings\0ForceSimRate\0MaxSimFps\0GameRenderSettings\0Enable";
    memcpy(base + 0x2000, names, sizeof names);
    uint64_t o_simx = 1, o_sim = o_simx + strlen(names + o_simx) + 1;
    uint64_t o_rate = o_sim + strlen(names + o_sim) + 1, o_max = o_rate + strlen(names + o_rate) + 1;
    uint64_t o_grs = o_max + strlen(names + o_max) + 1, o_en = o_grs + strlen(names + o_grs) + 1;
    *(uint64_t *)(base + 0x3000) = b + 0x2000 + o_simx;   // a record of another class whose name starts the same
    *(uint64_t *)(base + rec) = b + 0x2000 + o_sim; *(uint64_t *)(base + rec + 0x40) = b + fields;
    *(uint64_t *)(base + fields) = b + 0x2000 + o_max; *(uint32_t *)(base + fields + 0x10) = 0x34;
    *(uint64_t *)(base + fields + 0x20) = b + 0x2000 + o_rate; *(uint32_t *)(base + fields + 0x30) = 0x38;
    *(uint64_t *)(base + rec2) = b + 0x2000 + o_grs; *(uint64_t *)(base + rec2 + 0x40) = b + fields2;
    *(uint64_t *)(base + fields2) = b + 0x2000 + o_en; *(uint32_t *)(base + fields2 + 0x10) = 0x1f5;
    uint32_t *t = (uint32_t *)base;
    adrp_add(t, 100, 19, ti); adrp_add(t, 102, 8, rec); t[104] = 0xF9000000u | 19 << 5 | 8;   // str x8, [x19]
    adrp_add(t, 200, 2, 0x42000);   // another word in x2 well before the lookup
    adrp_add(t, 220, 1, ti); adrp_add(t, 222, 2, cache); t[224] = 0x94000000u;   // bl
    *(uint64_t *)(inst + 8) = b + ti; *(uint64_t *)(base + cache) = (uint64_t)(uintptr_t)inst;
    return inst;
}

// The limiters the rewriter finds in any build (upstream nxnative's UE_FIXED_RATE_*, UNITY_* and MONOLITH_INTERVAL rows), after the first present; with caps set while the game runs
// and back to the game's own, as the Android launcher's in-game panel sets them
static void found_check(int which, uint8_t *base, uint8_t *object, float *f, int32_t *sync) {
    if (which == 22) {   // 60: the fixed rate and the interval; the frame pace setting 30 again (a mode change) is raised again; back to the game's own: its 30 and 2
        assert(*f == 60 && sync[0] == 1 && sync[1] == 1 && writes == 3);
        *f = 30; dm_fps_lock_tick(); assert(*f == 60 && writes == 4);
        dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(*f == 30 && sync[0] == 2 && sync[1] == 2);
    } else if (which == 23) assert(*f == 30 && sync[0] == 1 && sync[1] == 1 && writes == 2);   // flag off: the rate is left, the interval written
    else if (which >= 24 && which <= 27) {
        int32_t *t = (int32_t *)(base + 0x8d33de8);
        assert(sync[-0x40] == 3);
        if (which == 24) {   // 60: one vsync; targetFrameRate unset (-1) stays; the game setting 2 again (a scene change) is undone; caps while running; back to the game's 2
            assert(*sync == 1 && *t == -1 && writes == 1);
            dm_fps_lock_tick(); assert(writes == 1);
            *sync = 2; dm_fps_lock_tick(); assert(*sync == 1 && writes == 2);
            assert(dm_fps_lock_rates() == 63);   // targetFrameRate takes any cap (the count only whole vsyncs)
            dm_fps_target_set(20, "test"); dm_fps_lock_tick(); assert(*sync == 3);
            dm_fps_target_set(45, "test"); dm_fps_lock_tick(); assert(*sync == 3);   // no whole vsyncs: the count stays
            dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(*sync == 2 && *t == -1);
            assert(sync[-0x40] == 3);
        } else if (which == 25) assert(*sync == 2 && *t == -1 && writes == 0);   // no cap: left as the game sets them, though the engine limit is there
        else if (which == 26) assert(*sync == 0 && *t == 60 && writes == 1);   // a count of 0 is the game's choice to pace by targetFrameRate, which is raised
        else assert(*sync == 1 && *(int32_t *)(base + 0x4afc868) == 60 && writes == 2);   // 27: the count and the target, each written once
    } else {   // Monolith
        assert(sync[1] == 17);   // the engine's own word after the interval is never touched
        if (which == 28 || which == 32) {
            assert(sync[0] == 1 && writes == 1);
            dm_fps_lock_tick(); assert(writes == 1);
            sync[0] = 2; dm_fps_lock_tick(); assert(sync[0] == 1 && writes == 2);
            if (which == 28) { dm_fps_target_set(30, "test"); dm_fps_lock_tick(); assert(sync[0] == 2); dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(sync[0] == 2); }
        } else if (which == 29) assert(sync[0] == 2 && writes == 1);
        else if (which == 30) assert(sync[0] == 2 && writes == 0);   // no cap: the game's own setting
        else if (which == 31) assert(sync[0] == 0 && writes == 0);   // 30 fps: a zero interval already means two vsyncs
        else if (which == 33) {
            assert(sync[0] == -1 && writes == 0);   // not set yet
            sync[0] = 2; dm_fps_lock_tick(); assert(sync[0] == 1 && writes == 1);
        } else assert(sync[0] == 5 && writes == 0);   // 34: an unexpected value is left alone
        assert(dm_fps_lock_rates() == (1 | 2 | 4 | 32));   // whole vsyncs: 15, 20, 30, 60
    }
    (void)object;
}

static void check(int which) {
    size_t len = 0x27000000;   // up to the floor row's global (main+0x26cc208)
    uint8_t *base = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(base != MAP_FAILED);
    g_nmod = 1; strcpy(g_mod[0].name, "main"); g_mod[0].base = base;
    strcpy(g_mod[0].build_id, "94ceae325c205c4b9d6f7235552f28fd");
    setenv("DM_FPS_TARGET", which == 27 ? "0" : which == 26 ? "120" : which >= 25 ? "60" : which == 22 || which == 24 ? "60" : which >= 19 ? "120" : which == 1 || which == 10 || which == 18 ? "30" : which == 2 || which == 11 ? "0" : "60", 1);
    if (which == 20) test_fps_max = 60;
    int32_t *unity = (int32_t *)(base + 0x4afc868);
    *unity = which == 1 ? 60 : which == 4 ? -1 : which == 5 ? 0 : 30;
    uint8_t object[0x500] = {0};
    float *f = NULL; int32_t *sync = NULL;
    if (which == 3) g_mod[0].build_id[0] = '0';
    if (which == 6) {
        strcpy(g_mod[0].build_id, "c9a3dd7702075ecd90101f4555389582");
        *(uintptr_t *)(base + 0x1295b3f0) = (uintptr_t)object;
        f = (float *)(object + 0x434); *f = 30;
    } else if (which == 7) {
        strcpy(g_mod[0].build_id, "79e5950ffa85acf63e28c9aec051eac2");
        f = (float *)(base + 0x13c94dc); *f = 1000.0f / 30;
    } else if (which == 8) {   // Octopath Traveler 0: the frame limit and the present interval, and a variable the host does not write
        strcpy(g_mod[0].build_id, "0123456789abcdef0123456789abcdef");
        cvar("r.Streaming.PoolSize", 0x7c71608); cvar(DM_GAME_UE_FPS_CVAR, 0x7c738d0); cvar("rhi.SyncInterval", 0x7b32690);
        *(uintptr_t *)(base + 0x7c738d0 + 0x10) = (uintptr_t)object;
        *(uintptr_t *)(base + 0x7b32690 + 0x10) = (uintptr_t)(object + 16);
        f = (float *)object; f[0] = f[1] = 30;
        sync = (int32_t *)(object + 16); sync[0] = sync[1] = 2;
    } else if (which == 14) {   // Frostbite frame regulator found dynamically on any build alongside SimulationTimeSettings
        strcpy(g_mod[0].build_id, "0123456789abcdef0123456789abcdef");
        frostbite(base, object + 0x100);
        *(float *)(object + 0x134) = 30; *(int32_t *)(object + 0x138) = 30;
        frostbite_reg(base, 300, 0xda5d0f8, 1);
        *(uintptr_t *)(base + 0xda5d0f8) = (uintptr_t)object;
        double *d = (double *)(object + 8); d[0] = d[1] = 30;
    } else if (which == 15 || which == 16) {
        strcpy(g_mod[0].build_id, "0123456789abcdef0123456789abcdef");
        frostbite(base, object);
        *(float *)(object + 0x34) = 30; *(int32_t *)(object + 0x38) = 30;
        if (which == 16) *(uint64_t *)(object + 8) = 0;   // the cache word holds something else
    } else if (which == 21) {   // Unreal at 120: the frame limit follows, and the present interval stays one vsync (60 / 120 is no interval)
        strcpy(g_mod[0].build_id, "0123456789abcdef0123456789abcdef");
        cvar(DM_GAME_UE_FPS_CVAR, 0x7c738d0); cvar("rhi.SyncInterval", 0x7b32690);
        *(uintptr_t *)(base + 0x7c738d0 + 0x10) = (uintptr_t)object;
        *(uintptr_t *)(base + 0x7b32690 + 0x10) = (uintptr_t)(object + 16);
        f = (float *)object; f[0] = f[1] = 30;
        sync = (int32_t *)(object + 16); sync[0] = sync[1] = 2;
    } else if (which == 22 || which == 23 || which == 24) {   // DRAGON BALL: Sparking! ZERO: GEngine->FixedFrameRate (+0x9c8), which the Switch frame pace sets to 30, and the present interval;
        // bUseFixedFrameRate (bit 0x40 of +0x9c4) set, except in 24 (an engine stepping by the time that passed, Princess Peach: Showtime!)
        strcpy(g_mod[0].build_id, "0123456789abcdef0123456789abcdef");
        cvar(DM_GAME_UE_FPS_CVAR, 0x7c738d0); cvar("rhi.SyncInterval", 0x7b32690);   // t.MaxFPS registered but never set: 0 stays
        *(uintptr_t *)(base + 0x7b32690 + 0x10) = (uintptr_t)(object + 16);
        sync = (int32_t *)(object + 16); sync[0] = sync[1] = 2;
        g_mod[0].ue_fixed_ptr = 0x9aefa30; g_mod[0].ue_fixed_field = 0x9c8;
        *(uintptr_t *)(base + 0x9aefa30) = (uintptr_t)(object + 0x100) - 0x9c8;   // the engine object, placed so its field at +0x9c8 lands inside object
        f = (float *)(object + 0x100); *f = 30;
        g_mod[0].ue_fixed_flag = 0x9c4 << 8 | 0x40;
        if (which != 24) object[0x100 - 4] = 0x47;   // the flag byte at +0x9c4, bit 0x40 set among others (Pikmin 4: 0x47)
        else object[0x100 - 4] = 0x07;
    } else if (which >= 25 && which <= 29) {   // Unity, at the places the rewriter found through the internal-call table (The Rogue Prince of Persia 1.1.0): vSyncCount in quality
        // level 1 of 0x100-byte levels, set to 2 (0 in 29, where the game paces by targetFrameRate), and targetFrameRate (-1; 60 in 26, 30 in 29); 28: Pokémon Brilliant Diamond's
        // build, whose own row names the same targetFrameRate field
        if (which != 28) strcpy(g_mod[0].build_id, "0123456789abcdef0123456789abcdef");
        g_mod[0].unity_target_fps = which == 28 ? 0x4afc868 : 0x8d33de8;
        g_mod[0].unity_qs_ptr = 0x90957d8; g_mod[0].unity_qs_idx = 0x64; g_mod[0].unity_qs_arr = 0x20; g_mod[0].unity_qs_size = 0x100; g_mod[0].unity_qs_vsync = 0x88;
        *(uintptr_t *)(base + 0x90957d8) = (uintptr_t)object;
        *(int32_t *)(object + 0x64) = 1; *(uintptr_t *)(object + 0x20) = (uintptr_t)(object + 0x100);   // two levels from object + 0x100: level 1's count at +0x288
        sync = (int32_t *)(object + 0x100 + 0x100 + 0x88); *sync = which == 29 ? 0 : 2; sync[-0x40] = 3;   // and level 0's, which the host must not touch
        if (which != 28) { int32_t *t = (int32_t *)(base + 0x8d33de8); *t = which == 26 ? 60 : which == 29 ? 30 : -1; }
    } else if (which == 17 || which == 18 || which == 19 || which == 20) {   // Fire Emblem Fortune's Weave: the target the rewriter found, 30 in gameplay (17) or 60 in a menu (18, at DM_FPS_TARGET=30)
        strcpy(g_mod[0].build_id, "0123456789abcdef0123456789abcdef");
        g_mod[0].fps_target_ptr = 0x21e60d8; g_mod[0].fps_target_field = 0x1dc;
        *(uintptr_t *)(base + 0x21e60d8) = (uintptr_t)object;
        *(int32_t *)(object + 0x1dc) = which == 17 ? 30 : 60;
    } else if (which >= 30 && which <= 34) {   // Donkey Kong Bananza's dynamic interval controller: [main+0x26cc208] app, [app] framework, [framework+0x218] controller, its floor at +0, its maximum at +4
        strcpy(g_mod[0].build_id, "e25c90c1c136638885659fd55bf8a03b");
        uint8_t *app = object + 0x100, *fw = object + 0x200, *ctl = object + 0x400;
        *(uintptr_t *)(base + 0x26cc208) = (uintptr_t)app; *(uintptr_t *)app = (uintptr_t)fw; *(uintptr_t *)(fw + 0x218) = which == 32 ? 0 : (uintptr_t)ctl;   // 32: the controller made later
        sync = (int32_t *)ctl; sync[0] = 1; sync[1] = 3;
    } else if (which == 22 || which == 23) {   // Unreal's fixed frame rate (Pikmin 4, DRAGON BALL: Sparking! ZERO): GEngine->FixedFrameRate (+0x9c8), which the Switch frame pace sets to 30, and
        // the present interval; bUseFixedFrameRate (bit 0x40 of +0x9c4) set, except in 23 (an engine stepping by the time that passed, Princess Peach: Showtime!)
        strcpy(g_mod[0].build_id, "0123456789abcdef0123456789abcdef");
        cvar(DM_GAME_UE_FPS_CVAR, 0x7c738d0); cvar("rhi.SyncInterval", 0x7b32690);   // t.MaxFPS registered but never set: 0 stays
        *(uintptr_t *)(base + 0x7b32690 + 0x10) = (uintptr_t)(object + 16);
        sync = (int32_t *)(object + 16); sync[0] = sync[1] = 2;
        g_mod[0].ue_fixed_ptr = 0x9aefa30; g_mod[0].ue_fixed_field = 0x9c8; g_mod[0].ue_fixed_flag = 0x9c4 << 8 | 0x40;
        *(uintptr_t *)(base + 0x9aefa30) = (uintptr_t)(object + 0x100) - 0x9c8;   // the engine object, placed so its field at +0x9c8 lands inside object
        f = (float *)(object + 0x100); *f = 30;
        object[0x100 - 4] = which == 22 ? 0x47 : 0x07;   // the flag byte at +0x9c4: bit 0x40 set among others (Pikmin 4: 0x47), or not
    } else if (which >= 24 && which <= 27) {   // Unity, at the places the rewriter found through the internal-call table (The Rogue Prince of Persia 1.1.0): vSyncCount in quality level 1
        // of 0x100-byte levels, set to 2 (0 in 26, where the game paces by targetFrameRate), and targetFrameRate (-1; 30 in 26); 27: Pokémon Brilliant Diamond's targetFrameRate field
        // (found from code registration, Unity 2019.4), which its build row writes too: written once
        if (which != 27) strcpy(g_mod[0].build_id, "0123456789abcdef0123456789abcdef");
        g_mod[0].unity_target_fps = which == 27 ? 0x4afc868 : 0x8d33de8;
        g_mod[0].unity_qs_ptr = 0x90957d8; g_mod[0].unity_qs_idx = 0x64; g_mod[0].unity_qs_arr = 0x20; g_mod[0].unity_qs_size = 0x100; g_mod[0].unity_qs_vsync = 0x88;
        *(uintptr_t *)(base + 0x90957d8) = (uintptr_t)object;
        *(int32_t *)(object + 0x64) = 1; *(uintptr_t *)(object + 0x20) = (uintptr_t)(object + 0x100);   // two levels from object + 0x100: level 1's count at +0x288
        sync = (int32_t *)(object + 0x100 + 0x100 + 0x88); *sync = which == 26 ? 0 : 2; sync[-0x40] = 3;   // and level 0's, which the host must not touch
        if (which != 27) { int32_t *t = (int32_t *)(base + 0x8d33de8); *t = which == 26 ? 30 : -1; }
    } else if (which == 36 || which == 37) {   // Frostbite regulator negative cases: ambiguous (36: two globals) and no GameRenderSettings.Enable read before the store (37)
        strcpy(g_mod[0].build_id, "0123456789abcdef0123456789abcdef");
        frostbite(base, object + 0x100);
        *(float *)(object + 0x134) = 30; *(int32_t *)(object + 0x138) = 30;
        frostbite_reg(base, 300, 0xda5d0f8, which == 36);
        if (which == 36) frostbite_reg(base, 320, 0xda5d100, 1);
        *(uintptr_t *)(base + 0xda5d0f8) = (uintptr_t)object;
        double *d = (double *)(object + 8); d[0] = d[1] = 30;
    } else if (which >= 28) {   // Monolith's interval found by monolith_fps.py in any build (Xenoblade Chronicles 2 and 3, X DE): 2 vsyncs (1 in 29, 0 = the native 2 in 31 and 32, not
        // set yet in 33, unexpected in 34); the int32 after it belongs to the engine. 35: a required timing correction did not match (NATIVE_FPS_BLOCKED)
        strcpy(g_mod[0].build_id, "0123456789abcdef0123456789abcdef");
        g_mod[0].monolith_interval = 0x6000;
        sync = (int32_t *)(base + 0x6000);
        sync[0] = which == 29 ? 1 : which == 31 || which == 32 ? 0 : which == 33 ? -1 : which == 34 ? 5 : 2;
        sync[1] = 17;
        if (which == 35) g_mod[0].native_fps_blocked = 1;
    } else if (which >= 9) {   // the present interval alone (UE 4.18's nvn.SyncInterval); 12: a main the rewriter found no variable in
        strcpy(g_mod[0].build_id, "0123456789abcdef0123456789abcdef");
        if (which != 12) cvar("nvn.SyncInterval", 0x8adca10);
        *(uintptr_t *)(base + 0x8adca10 + 0x10) = which == 13 ? 0 : (uintptr_t)object;
        sync = (int32_t *)object; sync[0] = sync[1] = which == 10 ? 1 : 2;
    }
    if (which == 17) setenv("DM_FPS_TARGET", "30", 1);
    if (which == 18) setenv("DM_FPS_TARGET", "0", 1);
    if (which == 20 || which == 21) { setenv("DM_FPS_TARGET", "0", 1); setenv("DM_FPS_DECOUPLE", "0", 1); setenv("DM_PRESENT_INTERVAL", "display", 1); setenv("DM_FPS_LIMIT", which == 20 ? "60" : "30", 1); g_gate_present = 0; }   // #207's start: Full game speed off, the host's tick, a pack without the gate
    if (which == 19) setenv("DM_FPS_TARGET", "15", 1);   // a saved cap the controller cannot hold (4 vsyncs, its maximum 3)
    if (which == 25 || which == 30) setenv("DM_FPS_TARGET", "0", 1);
    if (which == 29 || which == 31) setenv("DM_FPS_TARGET", "30", 1);
    int found = which >= 22 && which <= 34;   // 22-34: limiters the rewriter found in any build; 35: found, but a required timing correction is missing; 36-37: Frostbite, below
    if (found) {
        if (which & 1) assert(dm_fps_lock_engine());
        dm_fps_lock_tick(); assert(dm_fps_lock_engine());
        found_check(which, base, object, f, sync);
        munmap(base, len); return;
    }
    if (which == 35) { assert(!dm_fps_lock_engine()); dm_fps_lock_tick(); assert(sync[0] == 2 && sync[1] == 17 && writes == 0); munmap(base, len); return; }
    int engine = (which != 3 && which != 12 && which < 17) || which == 36 || which == 37;   // 17-19: a floor does not fix the rate, so presentation keeps the game's interval   // a limiter the host writes: any but another build's main (3) and a main the rewriter found no Unreal variable in (12)
    if (which & 1) assert(dm_fps_lock_engine() == engine);   // the graphics layer's present cap may ask before the first present (the acquire)
    dm_fps_lock_tick();
    assert(dm_fps_lock_engine() == engine);
    if (which == 19) {   // 120: the target follows the hold, so the game's step stays what the screen shows; the game setting its own 30 again changes nothing
        int32_t *t = (int32_t *)(object + 0x1dc);
        assert(*t == 120);
        test_high = 60; dm_fps_lock_tick(); assert(*t == 60);
        test_high = 120; dm_fps_lock_tick(); assert(*t == 120);
        *t = 30; dm_fps_lock_tick(); assert(*t == 120);
        munmap(base, len); return;
    }
    if (which == 20) { assert(*(int32_t *)(object + 0x1dc) == 60); munmap(base, len); return; }   // a game not checked at 120 runs at 60
    if (which == 22) {   // 60: the fixed rate and the interval; the frame pace setting 30 again (a mode change) is raised again
        assert(*f == 60 && sync[0] == 1 && sync[1] == 1 && writes == 3);
        *f = 30; dm_fps_lock_tick(); assert(*f == 60 && writes == 4);
        munmap(base, len); return;
    }
    if (which == 24) { assert(*f == 30 && sync[0] == 1 && sync[1] == 1 && writes == 2); munmap(base, len); return; }   // flag off: the rate is left, the interval written
    if (which == 23) {   // 120: the fixed rate follows the hold, the interval stays one vsync
        assert(*f == 120 && sync[0] == 1 && sync[1] == 1);
        test_high = 60; dm_fps_lock_tick(); assert(*f == 60);
        test_high = 120; dm_fps_lock_tick(); assert(*f == 120);
        munmap(base, len); return;
    }
    if (which >= 25 && which <= 29) {
        int32_t *t = (int32_t *)(base + 0x8d33de8);
        assert(sync[-0x40] == 3);
        if (which == 25) {   // 60: one vsync; targetFrameRate unset (-1) stays; the game setting 2 again (a scene change) is undone
            assert(*sync == 1 && *t == -1 && writes == 1);
            dm_fps_lock_tick(); assert(writes == 1);
            *sync = 2; dm_fps_lock_tick(); assert(*sync == 1 && writes == 2);
        } else if (which == 26) {   // 120: still one vsync; the target follows the hold
            assert(*sync == 1 && *t == 120);
            test_high = 60; dm_fps_lock_tick(); assert(*sync == 1 && *t == 60);
        } else if (which == 27) assert(*sync == 2 && *t == -1 && writes == 0);   // no target: left as the game sets them, though the engine limit is there
        else if (which == 28) assert(*sync == 1 && *unity == 60 && writes == 2);   // the build's row and the found field are the same: written once
        else assert(*sync == 0 && *t == 60 && writes == 1);   // 29: a count of 0 is the game's choice to pace by targetFrameRate, which is raised
        munmap(base, len); return;
    }
    if (which == 21) {
        assert(f[0] == 120 && f[1] == 120 && sync[0] == 1 && sync[1] == 1);
        test_high = 60; dm_fps_lock_tick(); assert(f[0] == 60 && f[1] == 60 && sync[0] == 1 && sync[1] == 1);
        munmap(base, len); return;
    }
    if (which == 0) {
        assert(*unity == 60 && writes == 1);
        dm_fps_lock_tick(); assert(writes == 1);
        *unity = 30; dm_fps_lock_tick(); assert(*unity == 60 && writes == 2);
    } else if (which == 1) assert(*unity == 30 && writes == 1);
    else if (which >= 2 && which <= 5) {
        assert(writes == 0);
        assert(*unity == (which == 4 ? -1 : which == 5 ? 0 : 30));
    } else if (which == 6) {
        assert(*f == 60 && writes == 1);
        assert(dm_fps_lock_rates() == 63);   // a rate the engine paces itself: any cap
        dm_fps_target_set(45, "test"); dm_fps_lock_tick(); assert(*f == 45 && writes == 2);   // set while the game runs
        dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(*f == 30 && writes == 3);   // back to the game's own
    }
    else if (which == 7) assert(fabsf(*f - (1000.0f / 60 - 0.5f)) < 0.001f && writes == 1);
    else if (which == 8) assert(f[0] == 60 && f[1] == 60 && sync[0] == 1 && sync[1] == 1 && writes == 4);
    else if (which == 9) {
        assert(sync[0] == 1 && sync[1] == 1 && writes == 2);
        dm_fps_lock_tick(); assert(writes == 2);
        sync[0] = sync[1] = 2; dm_fps_lock_tick();
        assert(sync[0] == 1 && sync[1] == 1 && writes == 4);
    } else if (which == 10) assert(sync[0] == 2 && sync[1] == 2 && writes == 2);
    else if (which == 14) {
        double *d = (double *)(object + 8);
        assert(d[0] == 60 && d[1] == 60 && *(float *)(object + 0x134) == 60 && *(int32_t *)(object + 0x138) == 60 && writes == 4);
        d[0] = d[1] = 30; dm_fps_lock_tick();
        assert(d[0] == 60 && d[1] == 60 && writes == 6);
    } else if (which == 36 || which == 37) {   // the simulation rate is written, the regulator left
        double *d = (double *)(object + 8);
        assert(d[0] == 30 && d[1] == 30 && *(float *)(object + 0x134) == 60 && *(int32_t *)(object + 0x138) == 60 && writes == 2);
    } else if (which == 15) {
        assert(*(float *)(object + 0x34) == 60 && *(int32_t *)(object + 0x38) == 60 && writes == 2);
        dm_fps_lock_tick(); assert(writes == 2);
        *(int32_t *)(object + 0x38) = 30; dm_fps_lock_tick(); assert(*(int32_t *)(object + 0x38) == 60 && writes == 3);
    } else if (which == 17) {
        int32_t *t = (int32_t *)(object + 0x1dc);
        assert(*t == 60 && writes == 1);
        dm_fps_lock_tick(); assert(writes == 1);
        *t = 30; dm_fps_lock_tick(); assert(*t == 60 && writes == 2);   // the game sets 30 again where gameplay starts
    } else if (which == 18) assert(*(int32_t *)(object + 0x1dc) == 30 && writes == 1);
    else if (which == 16) assert(*(float *)(object + 0x34) == 30 && *(int32_t *)(object + 0x38) == 30 && writes == 0);
    else if (which == 13) {
        assert(sync[0] == 2 && sync[1] == 2 && writes == 0);
        *(uintptr_t *)(base + 0x8adca10 + 0x10) = (uintptr_t)object;
        dm_fps_lock_tick();
        assert(sync[0] == 1 && sync[1] == 1 && writes == 2);
    }
    else if (which == 30) {
        assert(sync[0] == 2 && sync[1] == 3 && writes == 1);   // the floor alone: the game may still go to 3
        assert(dm_fps_lock_rates() == (2 | 4 | 32));   // 20, 30, 60: whole vsyncs only, and no more than the controller's maximum of 3 (15 would need 4)
        dm_fps_target_set(40, "test"); dm_fps_lock_tick(); assert(sync[0] == 2 && writes == 1);   // 40 is no whole vsync: left alone
        dm_fps_target_set(20, "test"); dm_fps_lock_tick(); assert(sync[0] == 3 && writes == 2);
        dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(sync[0] == 1 && writes == 3);   // back to the game's own floor
        dm_fps_lock_tick(); assert(writes == 3);
        dm_fps_target_set(33, "test"); assert(dm_fps_target() == 0);   // not a cap: unchanged
    } else if (which == 31) {
        assert(sync[0] == 1 && writes == 0);   // the game's own at start: nothing written, nothing to restore
        dm_fps_target_set(30, "test"); dm_fps_lock_tick(); assert(sync[0] == 2 && writes == 1);
        dm_fps_target_set(60, "test"); dm_fps_lock_tick(); assert(sync[0] == 1 && writes == 2);
    } else if (which == 33) {   // the pin from the floor row when the pack has no OBS_SEAD_RATE gate: interval 1 held at start, decoupling off, the limit at 60
        assert(writes == 1 && sync[0] == 1 && sync[1] == 1);
        sync[1] = 3; dm_fps_lock_tick(); assert(sync[1] == 1);   // the game raises its longest again: held at every frame
        dm_fps_target_set(30, "test"); sync[1] = 3; dm_fps_lock_tick(); assert(sync[1] == 3);   // a cap: free
        dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(sync[1] == 1);
        g_gate_present = 1; sync[1] = 3; dm_fps_lock_tick(); assert(sync[1] == 3);   // the gate present: it holds the pin, not the tick
    } else if (which == 34) {   // a 30 fps limit with decoupling off: the game's own 60 / interval, free
        assert(writes == 0 && sync[1] == 3);
    } else if (which == 32) {
        uint8_t *fw = object + 0x200;
        assert(writes == 0 && dm_fps_target() == 15);   // no controller yet: its maximum is unknown, the cap waits
        assert(dm_fps_lock_rates() == (1 | 2 | 4 | 32));   // offered by kind until the maximum can be read
        *(uintptr_t *)(fw + 0x218) = (uintptr_t)(object + 0x400);
        dm_fps_lock_tick(); assert(sync[0] == 1 && sync[1] == 3 && writes == 0 && dm_fps_target() == 0);   // the start cap becomes the game's own; nothing written
        assert(dm_fps_lock_rates() == (2 | 4 | 32));   // 15 is not offered
        dm_fps_lock_tick(); assert(sync[0] == 1 && writes == 0);
        dm_fps_target_set(15, "test"); dm_fps_lock_tick(); dm_fps_lock_tick(); assert(sync[0] == 1 && writes == 0);   // set while running (DM_CTL): still never above the maximum
        dm_fps_target_set(30, "test"); dm_fps_lock_tick(); assert(sync[0] == 2 && writes == 1);   // another cap still applies
        dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(sync[0] == 1 && writes == 2);
    }
    else {
        assert((which == 11 || which == 12) && sync);
        assert(sync[0] == 2 && sync[1] == 2 && writes == 0);
    }
    munmap(base, len);
}

// sead's frame-rate controller gate (sead_rate): the rate the sdiv yields is the measured one, the steps add up to the time that passed, 10..60
static struct timespec at(double s) { struct timespec t = { (time_t)s, (long)((s - (time_t)s) * 1e9) }; return t; }
static double run(double fps, int frames, int *lo, int *hi) {   // frames at a steady fps through the gate (dividend w8, divisor w21, controller x20): game seconds stepped
    uint64_t r[30] = {0}; double game = 0, t = 1000; *lo = 1000; *hi = 0;
    memset(&g_sr, 0, sizeof g_sr);
    for (int i = 0; i <= frames; i++, t += 1.0 / fps) {
        r[8] = 60; r[21] = i % 3 + 1; r[20] = 0x1234000;   // the controller's own 60 and an interval of 1 to 3
        atomic_fetch_add(&g_presents, 1);
        sead_rate_at(r, 8 | 21 << 5 | 20 << 10, at(t));
        int32_t q = (int32_t)r[8] / (int32_t)r[21];   // the sdiv
        if (!i) { assert(q == 60 / (int)r[21]); continue; }   // the first frame keeps the game's own
        assert(q * (int32_t)r[21] == (int32_t)r[8] && g_sr.ctl == 0x1234000);
        game += 1.0 / q; if (q < *lo) *lo = q; if (q > *hi) *hi = q;
    }
    return game;
}
static void sead_step_check(void) {
    assert(g_float_gate == sead_step);
    assert(!dm_fps_steps_fast());   // no gate calls yet, as on an older pack
    uint64_t regs[100] = {0};
    regs[32] = 0x123456783f800000ull;
    regs[33] = 0x55aa;
    nxhost_fps_decouple_set(0);
    sead_step_at(regs, at(1));
    nxhost_fps_decouple_set(1);
    sead_step_at(regs, at(3));
    assert(!dm_fps_steps_fast());   // first sample keeps the original step
    assert(regs[32] == 0x123456783f800000ull);
    sead_step_at(regs, at(3.025));
    assert(dm_fps_steps_fast());
    assert(regs[32] == 0x123456783fc00000ull && regs[33] == 0x55aa);   // 40 Hz, step 1.5
    atomic_fetch_add(&g_presents, 2);
    sead_step_at(regs, at(3.075));
    assert(regs[32] == 0x123456783fc00000ull);
    regs[32] = 0;
    sead_step_at(regs, at(4));
    assert(!regs[32] && !g_sr.last.tv_sec && !dm_fps_steps_fast());
    regs[32] = 0x3f800000;
    sead_step_at(regs, at(5));
    sead_step_at(regs, at(5.025));
    assert(dm_fps_steps_fast());
    regs[32] = 0x40000000;
    nxhost_fps_decouple_set(0);
    sead_step_at(regs, at(6));
    assert(regs[32] == 0x40000000 && !dm_fps_steps_fast());
}
static void sead_rate_check(void) {
    int lo, hi;
    for (int tenths = 100; tenths <= 600; tenths += 7) {   // 10 to 60 at awkward rates: the game's time follows real time within one frame's step
        double fps = tenths / 10.0;
        double game = run(fps, 600, &lo, &hi), wall = 600 / fps;
        assert(fabs(game - wall) < 1.0 / 60 + 1e-9 && lo >= 10 && hi <= 60 && hi - lo <= 1);
    }
    double g = run(20, 400, &lo, &hi); assert(lo == 20 && hi == 20 && fabs(g - 20) < 1e-6);   // a 20 fps limit: 20 every frame
    g = run(30, 300, &lo, &hi); assert(lo == 30 && hi == 30);
    g = run(5, 50, &lo, &hi); assert(lo == 10 && hi == 10 && fabs(g - 5) < 1e-6);   // below the floor: 10, the game at half speed (as on the Switch), no catching up
    g = run(120, 240, &lo, &hi); assert(lo == 60 && hi == 60);   // above the cap: 60
    uint64_t r[30] = {0}; r[8] = 60; r[21] = 0; memset(&g_sr, 0, sizeof g_sr);   // no interval (0): the game's own division, untouched
    sead_rate_at(r, 8 | 21 << 5 | 20 << 10, at(1)); atomic_fetch_add(&g_presents, 1); sead_rate_at(r, 8 | 21 << 5 | 20 << 10, at(1.05)); assert(r[8] == 60);
    r[21] = 1; atomic_fetch_add(&g_presents, 2); sead_rate_at(r, 8 | 21 << 5 | 20 << 10, at(1.15)); assert(r[8] == 20);   // two presents in 0.1 s since the last call: 20 fps, not 10
    assert(g_sead_gate == sead_rate);   // the callback the gate number reaches
    // On and off: DM_FPS_DECOUPLE=0 at start, then the in-game panel live (nxhost_fps_decouple_set); off leaves the dividend at 60
    const int P = 8 | 21 << 5 | 20 << 10;
    setenv("DM_FPS_DECOUPLE", "0", 1); assert(!sead_rate_on()); memset(&g_sr, 0, sizeof g_sr);
    r[20] = 0x1234000; r[8] = 60; r[21] = 2; atomic_fetch_add(&g_presents, 1); sead_rate_gate(r, P, at(2)); atomic_fetch_add(&g_presents, 1); sead_rate_gate(r, P, at(2.05)); assert(r[8] == 60);
    nxhost_fps_decouple_set(1); assert(sead_rate_on());
    atomic_fetch_add(&g_presents, 1); sead_rate_gate(r, P, at(2.10)); assert(r[8] == 60);   // the first frame on: a fresh measurement, the game's own
    atomic_fetch_add(&g_presents, 1); sead_rate_gate(r, P, at(2.15)); assert(r[8] == 40);   // 20 fps at interval 2: 40 / 2
    nxhost_fps_decouple_set(0); r[8] = 60; atomic_fetch_add(&g_presents, 1); sead_rate_gate(r, P, at(2.20)); assert(r[8] == 60 && !g_sr.last.tv_sec);
    unsetenv("DM_FPS_DECOUPLE");
    // The pin (#207): on the host's tick with no cap, the longest interval is held at 1 with decoupling off as well as on (off released it in 0.2.9: 2x speed phases at interval 2);
    // a cap leaves it free; a frame limit below 60 leaves it free only with decoupling off (on, the measured rate is the step)
    int t0 = atomic_load(&g_target), l0 = atomic_load(&g_fps_limit);
    setenv("DM_PRESENT_INTERVAL", "display", 1); g_sead_display = -1; atomic_store(&g_target, 0); atomic_store(&g_fps_limit, 0);
    assert(sead_pin_wanted(0) && sead_pin_wanted(1));   // display, no cap, no limit: held, decoupling off or on
    atomic_store(&g_fps_limit, 60); assert(sead_pin_wanted(0) && sead_pin_wanted(1));
    atomic_store(&g_fps_limit, 30); assert(!sead_pin_wanted(0) && sead_pin_wanted(1));   // a 30 fps host, decoupling off: the game's own 60 / interval at its longer interval
    atomic_store(&g_fps_limit, 0); atomic_store(&g_target, 30); assert(!sead_pin_wanted(0) && !sead_pin_wanted(1));   // a cap: the cap's interval is the step
    atomic_store(&g_target, 0);
    // The limiter follows the interval the game asks for (Tears of the Kingdom - Switch 2 Edition's movies went at twice their speed): during a movie, and with decoupling off
    int p0 = g_gate_present; g_gate_present = 1; nxhost_fps_decouple_set(1);
    for (int l = 0; l <= 60; l += 20) assert(interval_limit(l) == l);   // interval 1: the player's limit
    movie_hz = 30; assert(interval_limit(60) == 60 && interval_limit(0) == 0);
    game_itv = 2; assert(interval_limit(60) == 30 && interval_limit(0) == 30 && interval_limit(20) == 30);
    movie_hz = 0; assert(interval_limit(60) == 60 && interval_limit(0) == 0 && interval_limit(20) == 20);   // the movie's end: the measured rate is the step again
    nxhost_fps_decouple_set(0); assert(interval_limit(60) == 30 && interval_limit(0) == 30 && interval_limit(20) == 20);
    game_itv = 1; assert(interval_limit(60) == 60);
    nxhost_fps_decouple_set(1); game_itv = 2; movie_hz = 30;
    atomic_store(&g_target, 30); assert(interval_limit(60) == 60); atomic_store(&g_target, 0);   // a cap presents at its own interval
    g_gate_present = 0; assert(interval_limit(60) == 60); g_gate_present = 1;   // another game
    setenv("DM_PRESENT_INTERVAL", "game", 1); g_sead_display = -1; assert(interval_limit(60) == 60);   // the game's interval paces the presents already
    movie_hz = 0; game_itv = 1; g_gate_present = p0; atomic_store(&g_target, 0);
    setenv("DM_PRESENT_INTERVAL", "game", 1); g_sead_display = -1; assert(!sead_pin_wanted(0) && !sead_pin_wanted(1));   // the game's interval paces the presents: free
    g_sead_display = -1; atomic_store(&g_target, t0); atomic_store(&g_fps_limit, l0);
}

// The frame limit on a main with a frame step (Ocarina of Time's profile: fps_target 60, fps_limit 30): the limit becomes the step's cap in whole vsyncs (dm_fps_step_fold)
static float step_page(const uint8_t *page) { float f; memcpy(&f, page, sizeof f); return f; }
static void step_check(void) {
    static uint8_t page[0x40]; dm_fps_state = page;
    setenv("DM_FPS_TARGET", "60", 1); setenv("DM_FPS_LIMIT", "30", 1);
    dm_fps_step_fold();
    assert(step_page(page) == 30 && dm_fps_limit_step() == 30 && nxhost_fps_limit_get() == 30);   // 2 vsyncs a frame; the limiter does not wait as well
    nxhost_fps_limit_set(45); assert(step_page(page) == 30 && dm_fps_limit_step() == 30 && nxhost_fps_limit_get() == 30);   // between whole-vsync rates: the one below
    nxhost_fps_limit_set(40); assert(step_page(page) == 30 && dm_fps_limit_step() == 30);
    dm_fps_elapsed_update = 1;
    dm_fps_step_fold();
    assert(step_page(page) == 60 && dm_fps_limit_step() == 40 && dm_fps_cap_get() == 40);
    nxhost_fps_limit_set(45);
    assert(step_page(page) == 60 && nxhost_fps_limit_get() == 45 && dm_fps_cap_get() == 45);
    dm_fps_target_set(30, "test");
    assert(step_page(page) == 30 && dm_fps_limit_step() == 30);
    dm_fps_target_set(0, "test");
    assert(step_page(page) == 60 && dm_fps_limit_step() == 45);
    dm_fps_target_set(60, "test");
    nxhost_fps_limit_set(30);
    assert(step_page(page) == 30 && dm_fps_limit_step() == 30);
    dm_fps_elapsed_update = 0;
    nxhost_fps_limit_set(20); assert(step_page(page) == 30 && dm_fps_limit_step() == 20 && nxhost_fps_limit_get() == 20);   // the stubs see 30; the host holds 3 vsyncs
    nxhost_fps_limit_set(15); assert(step_page(page) == 60 && dm_fps_limit_step() == 0 && nxhost_fps_limit_get() == 15);   // below 20: the limiter waits, the step keeps the cap
    nxhost_fps_limit_set(0); assert(step_page(page) == 60 && dm_fps_limit_step() == 0 && nxhost_fps_limit_get() == 0);   // no limit: the cap
    dm_fps_target_set(30, "test"); assert(step_page(page) == 30);
    dm_fps_target_set(0, "test"); assert(step_page(page) == 0);   // the game's own logic
    nxhost_fps_limit_set(30); assert(step_page(page) == 30 && dm_fps_limit_step() == 30);   // the limit alone drives the step
    nxhost_fps_limit_set(60); assert(step_page(page) == 60 && dm_fps_limit_step() == 60);
    dm_fps_state = NULL;
    uint32_t selected = 0;
    dm_fps_limit_state = &selected;
    for (int cap = 60; cap >= 0; cap -= 5) {
        nxhost_fps_limit_set(cap);
        assert(selected == (uint32_t)cap && !dm_fps_limit_step() && nxhost_fps_limit_get() == cap);
    }
    dm_fps_limit_state = NULL; nxhost_fps_limit_set(30); assert(dm_fps_limit_step() == 0 && nxhost_fps_limit_get() == 30);   // no frame step: the limiter alone
}

// A framework's fixed steps per frame (steps_tick): the cap is the steps a frame through its mode, the game's own mode comes back, the frame limit folds in, presentation follows the game
static void steps_check(int which) {
    size_t len = 0x200000; uint8_t *base = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); assert(base != MAP_FAILED);
    g_nmod = 1; strcpy(g_mod[0].name, "main"); g_mod[0].base = base; strcpy(g_mod[0].build_id, which == 2 ? "5eb5eb5eb5eb5eb5eb5eb5eb5eb5eb5f" : "5eb5eb5eb5eb5eb5eb5eb5eb5eb5eb5e");
    static uint8_t holder[0x10], fw[0x300]; int32_t *mode = (int32_t *)(fw + 0x210), *count = (int32_t *)(fw + 0x214);
    unsetenv("DM_FPS_LIMIT"); setenv("DM_FPS_TARGET", which == 1 ? "15" : "30", 1); writes = 0;
    if (which == 2) { dm_fps_lock_tick(); assert(dm_fps_lock_rates() == 0 && !dm_fps_lock_floor() && dm_fps_limit_step() == 0); return; }   // another build: no row
    dm_fps_lock_tick(); assert(writes == 0);   // the framework not made yet
    *(uintptr_t *)(base + 0x100000) = (uintptr_t)holder; *(uintptr_t *)(holder + 8) = (uintptr_t)fw; *mode = 0; *count = 1;
    assert(dm_fps_lock_rates() == (2 | 4 | 32) && !dm_fps_lock_engine() && dm_fps_lock_floor());   // 20, 30, 60 (no more than 3 steps); the game's own interval stays
    if (which == 1) { dm_fps_lock_tick(); dm_fps_lock_tick(); assert(dm_fps_target() == 0 && *mode == 0 && writes == 0); return; }   // 15 at start: not held, the game's own
    dm_fps_lock_tick(); assert(*mode == 2 && *count == 1 && writes == 1);   // 30: the game's own two-step mode (its pick writes the 2)
    dm_fps_lock_tick(); assert(writes == 1);
    *mode = 1; dm_fps_lock_tick(); assert(*mode == 2 && writes == 2);   // the game set its own (a scene's setup): the cap goes in again
    dm_fps_target_set(20, "test"); dm_fps_lock_tick(); assert(*mode == STEPS_HOLD && *count == 3 && writes == 4);   // 20: 3 steps, held
    dm_fps_lock_tick(); assert(writes == 4);
    dm_fps_target_set(60, "test"); dm_fps_lock_tick(); assert(*mode == 1 && writes == 5);   // 60: the game's own mode, the one it set last
    dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(*mode == 1 && writes == 5);
    // The game's own 30 fps mode (three or four players): nothing to write at 30, and it comes back after 20
    *mode = 2; *count = 2; dm_fps_target_set(30, "test"); dm_fps_lock_tick(); assert(*mode == 2 && writes == 5);
    dm_fps_target_set(20, "test"); dm_fps_lock_tick(); assert(*mode == STEPS_HOLD && *count == 3 && writes == 7);
    dm_fps_target_set(30, "test"); dm_fps_lock_tick(); assert(*mode == 2 && writes == 8);   // 20 → 30: the host's mode stays the host's
    dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(*mode == 2 && writes == 9);
    // The frame limit (DM_FPS_LIMIT, the panel's limit) is held the same way, in whole vsyncs, and the limiter does not wait as well
    *mode = 0; *count = 1;
    nxhost_fps_limit_set(30); assert(dm_fps_limit_step() == 30 && nxhost_fps_limit_get() == 30); dm_fps_lock_tick(); assert(*mode == 2 && writes == 10);
    nxhost_fps_limit_set(45); assert(dm_fps_limit_step() == 30); dm_fps_lock_tick(); assert(*mode == 2 && writes == 10);
    dm_fps_target_set(20, "test"); dm_fps_lock_tick(); assert(*mode == STEPS_HOLD && *count == 3);   // the lower of the cap and the limit
    nxhost_fps_limit_set(0); dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(*mode == 0 && dm_fps_limit_step() == 0);
    // Hold 60: one refresh per present, with extra updates as time accrues.
    for (int fps = 30; fps <= 60; fps += 5) {
        steps_state st = {0};
        uint64_t now = 0;
        int total = 0;
        for (int i = 0; i < fps * 60; i++) {
            now = 1000000000ull + i * 1000000000ull / fps;
            int n = steps_next(&st, now);
            assert(n == 1 || n == 2);
            total += n;
        }
        assert(total >= 3598 && total <= 3600);
        assert(steps_next(&st, now + 2000000000ull) == 1 && st.clock.debt == 0);
    }
    nxhost_fps_hold60_set(1); dm_fps_lock_tick(); assert(*mode == STEPS_HOLD && *count == 1 && dm_fps_steps_fast());
    const int limits[] = {0, 40, 60, 45};
    for (unsigned i = 0; i < sizeof limits / sizeof limits[0]; i++) {
        nxhost_fps_limit_set(limits[i]);
        movie_hz = 30; dm_fps_lock_tick();
        assert(*mode == 2 && !dm_fps_steps_fast());
        if (limits[i]) assert(nxhost_fps_limit_get() == 30);
        movie_hz = 0; dm_fps_lock_tick();
        assert(*mode == STEPS_HOLD && dm_fps_steps_fast() && nxhost_fps_limit_get() == limits[i]);
    }
    assert(dm_fps_limit_step() == 0);
    movie_hz = 60; dm_fps_lock_tick(); assert(dm_fps_limit_step() == 60 && dm_fps_steps_fast() && *mode == STEPS_HOLD);
    movie_hz = 0; dm_fps_lock_tick(); assert(dm_fps_limit_step() == 0 && dm_fps_steps_fast());
    nxhost_fps_limit_set(0);
    dm_fps_target_set(30, "test"); dm_fps_lock_tick(); assert(*mode == 2 && !dm_fps_steps_fast());
    dm_fps_target_set(60, "test"); dm_fps_lock_tick(); assert(*mode == STEPS_HOLD && dm_fps_steps_fast());
    *mode = 2; dm_fps_lock_tick(); assert(*mode == 2 && !dm_fps_steps_fast());
    *mode = 0; dm_fps_lock_tick(); assert(*mode == STEPS_HOLD && dm_fps_steps_fast());
    movie_hz = 60; dm_fps_lock_tick(); assert(*mode == STEPS_HOLD && dm_fps_steps_fast());
    movie_hz = 0; dm_fps_lock_tick(); assert(*mode == STEPS_HOLD && dm_fps_steps_fast());
    nxhost_fps_hold60_set(0); dm_fps_lock_tick(); assert(*mode == 0 && !dm_fps_steps_fast());
    // A movie consumes a picture per present. The cap comes back immediately
    // after stop, including a change made during playback.
    dm_fps_target_set(30, "test"); dm_fps_lock_tick(); assert(*mode == 2);
    movie_hz = 60; dm_fps_lock_tick(); assert(*mode == STEPS_HOLD && *count == 1 && dm_fps_steps_fast());
    // Below 60 fps the updates keep up with time: two presents 1/30 s apart owe two each.
    for (int i = 0, total = 0; i < 30; i++) {
        g_st[0].last_ns -= 33333333;
        dm_fps_lock_tick(); assert(*mode == STEPS_HOLD && (*count == 1 || *count == 2) && dm_fps_steps_fast());
        total += *count;
        if (i == 29) assert(total >= 59);
    }
    *mode = 1; dm_fps_lock_tick(); assert(*mode == 1 && !dm_fps_steps_fast());   // a scene that asks for one update a frame gets that
    *mode = 0; dm_fps_lock_tick(); assert(*mode == STEPS_HOLD && dm_fps_steps_fast());
    dm_fps_target_set(20, "test"); dm_fps_lock_tick(); assert(*mode == STEPS_HOLD && *count <= 2 && dm_fps_steps_fast());
    movie_hz = 30; dm_fps_lock_tick(); assert(*mode == 2 && !dm_fps_steps_fast());
    movie_hz = 0; dm_fps_lock_tick(); assert(*mode == STEPS_HOLD && *count == 3);
    dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(*mode == 0);
    nxhost_fps_limit_set(30); movie_hz = 59; dm_fps_lock_tick(); assert(*mode == STEPS_HOLD && dm_fps_steps_fast());
    movie_hz = 0; dm_fps_lock_tick(); assert(*mode == 2);
    nxhost_fps_limit_set(0); dm_fps_lock_tick(); assert(*mode == 0);
    *mode = 2; movie_hz = 60; dm_fps_target_set(30, "test"); dm_fps_lock_tick(); assert(*mode == 2);
    munmap(base, len);
}

// An engine's draw-every-other-step flag (half_tick): in a module that loads after main, set at a cap of 30 only, the host's own bit cleared again, the game's own kept,
// a cap it cannot hold given back, presentation left to the game
static void half_check(int which) {
    static uint8_t mainimg[0x100], nro[0x2000]; uint8_t *flag = nro + 0x1235;
    g_nmod = 1; strcpy(g_mod[0].name, "main"); g_mod[0].base = mainimg; strcpy(g_mod[0].build_id, "00000000000000000000000000000001");
    unsetenv("DM_FPS_LIMIT"); setenv("DM_FPS_TARGET", which == 1 ? "20" : "30", 1); writes = 0;
    dm_fps_lock_tick(); assert(dm_fps_lock_rates() == 0 && dm_fps_lock_pending() && !dm_fps_half_on() && !dm_fps_lock_floor() && !dm_fps_lock_engine() && dm_fps_target() == (which == 1 ? 20 : 30));   // the NRO not loaded yet: nothing held, the cap kept
    g_nmod = 2; strcpy(g_mod[1].name, "nro0"); g_mod[1].nro = 1; g_mod[1].base = nro; strcpy(g_mod[1].build_id, which == 2 ? "4a1f4a1f4a1f4a1f4a1f4a1f4a1f4a20" : "4a1f4a1f4a1f4a1f4a1f4a1f4a1f4a1f");
    *flag = 0x48;   // other flags of the game's in the same byte
    dm_fps_lock_tick();
    if (which == 2) { assert(*flag == 0x48 && writes == 0 && dm_fps_lock_rates() == 0 && !dm_fps_lock_pending() && !dm_fps_half_on() && !dm_fps_lock_floor()); return; }   // another build: no row
    assert(dm_fps_lock_rates() == (4 | 32) && !dm_fps_lock_pending() && !dm_fps_lock_engine() && dm_fps_lock_floor());   // 30 and 60; the game's own interval stays
    if (which == 1) { assert(*flag == 0x48 && writes == 0 && dm_fps_target() == 0 && !dm_fps_half_on()); return; }   // 20: not held, the game's own
    assert(*flag == 0x49 && writes == 1 && dm_fps_half_on());   // 30: the flag, the other bits kept
    dm_fps_lock_tick(); assert(writes == 1);
    *flag = 0x48; dm_fps_lock_tick(); assert(*flag == 0x49 && writes == 2);   // the game cleared it: set again
    dm_fps_target_set(60, "test"); dm_fps_lock_tick(); assert(*flag == 0x48 && writes == 3 && !dm_fps_half_on());   // 60: every step drawn
    dm_fps_target_set(30, "test"); dm_fps_lock_tick(); assert(*flag == 0x49 && writes == 4 && dm_fps_half_on());
    dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(*flag == 0x48 && writes == 5 && !dm_fps_half_on());   // no cap
    *flag = 0x49; dm_fps_lock_tick(); dm_fps_lock_tick(); assert(*flag == 0x49 && writes == 5);   // set by the game itself: not the host's to clear
    dm_fps_target_set(45, "test"); dm_fps_lock_tick(); assert(dm_fps_target() == 0 && *flag == 0x49 && writes == 5);   // a cap set while running that it cannot hold
}

// A frame interval with a 60 fps mode byte (VMODE_I32, vmode_tick; a row of the test's own, [main+0x1000]+0x10 and the byte at [main+0x2000]+0x301): at a cap of 30
// the interval 2 and the mode off, written again when the game sets its own pair; 60 gives the game's own pair back once; no cap leaves the game's own 30 fps form; a pair
// not set yet is left alone
// A frame interval with a mode (vmode_tick) through dm_fps_lock_tick: the frame rate cap and the frame limit (DM_FPS_LIMIT at start, the in-game panel's limit live) hold the
// game's own 30 fps form, the limiter does not wait as well, and the pair given back is the one the game set last through its setters (their gate), also one equal to the host's
static int32_t *g_vm_iv; static uint8_t *g_vm_mode;
static void game_sets(int32_t iv, int mode) {   // the game's two setters: the gate on each store where the pack has it (the interval in w0, the mode bit in w9), then the store
    uint64_t r[29] = {0};
    r[0] = (uint32_t)iv; if (g_vm_iv_present) g_vm_iv_gate(r, 0); *g_vm_iv = iv;
    r[9] = (uint32_t)mode; if (g_vm_mode_present) g_vm_mode_gate(r, 9); *g_vm_mode = (uint8_t)mode;
}
static void vmode_check(int which) {
    size_t len = 0x200000; uint8_t *mbase = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); assert(mbase != MAP_FAILED);
    g_nmod = 1; strcpy(g_mod[0].name, "main"); g_mod[0].base = mbase; strcpy(g_mod[0].build_id, "7e57e57e57e57e57e57e57e57e57e57e");
    static uint8_t iv_obj[0x20], mode_obj[0x400]; g_vm_iv = (int32_t *)(iv_obj + 0x10); g_vm_mode = mode_obj + 0x301;
    *(uintptr_t *)(mbase + 0x100000) = (uintptr_t)iv_obj; *(uintptr_t *)(mbase + 0x100100) = (uintptr_t)mode_obj;
    assert(g_vm_iv_gate && g_vm_mode_gate && vsync_kind(VMODE_I32) && follows_game(VMODE_I32));   // both gates' callbacks attached; whole vsyncs only; the game keeps setting its present interval
    g_vm_iv_present = which != 3 && which != 5; g_vm_mode_present = which != 3 && which != 4; writes = 0;   // 3: no gates; 4: only the interval's; 5: only the mode's
    if (which == 0) {   // the frame limit, at start and live
        setenv("DM_FPS_TARGET", "0", 1); setenv("DM_FPS_LIMIT", "30", 1);
        dm_fps_lock_tick(); assert(writes == 0);   // the pair not set yet
        game_sets(1, 1);   // play
        assert(dm_fps_lock_floor() && !dm_fps_lock_engine() && dm_fps_lock_rates() == (4 | 32));   // 30 and 60; the game keeps its present interval
        dm_fps_lock_tick(); assert(*g_vm_iv == 2 && *g_vm_mode == 0 && writes == 2);   // a frame limit of 30 (the half-speed case): the game's own 30 fps form
        assert(dm_fps_limit_step() == 30 && nxhost_fps_limit_get() == 30 && dm_fps_cap_get() == 30);   // the form holds the limit: the limiter does not wait as well
        dm_fps_lock_tick(); assert(writes == 2);   // held: nothing to write
        game_sets(1, 1); dm_fps_lock_tick(); assert(*g_vm_iv == 2 && *g_vm_mode == 0 && writes == 4);   // the game back in play while the limit holds: the form again
        nxhost_fps_limit_set(0); dm_fps_lock_tick(); assert(*g_vm_iv == 1 && *g_vm_mode == 1 && writes == 6);   // no limit: the game's own pair back
        dm_fps_lock_tick(); assert(writes == 6);   // once
        nxhost_fps_limit_set(45); assert(dm_fps_limit_step() == 30); dm_fps_lock_tick(); assert(*g_vm_iv == 2 && *g_vm_mode == 0);   // 45: the whole-vsync rate below it, 30
        nxhost_fps_limit_set(60); assert(dm_fps_limit_step() == 60); dm_fps_lock_tick(); assert(*g_vm_iv == 1 && *g_vm_mode == 1);   // 60: the game's own
        // The game picks its own 30 fps form while the limit holds (a menu: the host's pair), then the limit goes: that form stays until the game sets its next
        nxhost_fps_limit_set(30); dm_fps_lock_tick(); assert(*g_vm_iv == 2 && *g_vm_mode == 0);
        game_sets(2, 0); int w = writes;
        nxhost_fps_limit_set(0); dm_fps_lock_tick(); assert(*g_vm_iv == 2 && *g_vm_mode == 0 && writes == w);   // nothing to write: the game's own is in
        game_sets(1, 1); dm_fps_lock_tick(); assert(*g_vm_iv == 1 && *g_vm_mode == 1 && writes == w);   // no limit: left as the game sets it
        // Below 30: the 30 fps form, and the limiter waits as well (slower than real time: no form of the game's runs below 30)
        nxhost_fps_limit_set(20); assert(dm_fps_limit_step() == 0 && nxhost_fps_limit_get() == 20); dm_fps_lock_tick(); assert(*g_vm_iv == 2 && *g_vm_mode == 0);
        nxhost_fps_limit_set(0); dm_fps_lock_tick(); assert(*g_vm_iv == 1 && *g_vm_mode == 1);
    } else if (which == 1) {   // the frame rate cap, and the lower of the cap and the limit
        setenv("DM_FPS_TARGET", "30", 1); unsetenv("DM_FPS_LIMIT");
        game_sets(1, 1); dm_fps_lock_tick(); assert(*g_vm_iv == 2 && *g_vm_mode == 0 && writes == 2);   // a cap of 30 at start
        assert(dm_fps_limit_step() == 0 && dm_fps_cap_get() == 30);   // no limit: the cap alone
        game_sets(2, 0); dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(*g_vm_iv == 2 && *g_vm_mode == 0 && writes == 2);   // the game's own 30 fps form, set while capped: kept
        game_sets(1, 1); dm_fps_target_set(60, "test"); dm_fps_lock_tick(); assert(*g_vm_iv == 1 && *g_vm_mode == 1 && writes == 2);   // 60: the game's own, nothing to write
        nxhost_fps_limit_set(30); dm_fps_lock_tick(); assert(*g_vm_iv == 2 && *g_vm_mode == 0);   // a cap of 60 and a limit of 30: the lower
        dm_fps_target_set(30, "test"); nxhost_fps_limit_set(60); dm_fps_lock_tick(); assert(*g_vm_iv == 2 && *g_vm_mode == 0);   // a cap of 30 and a limit of 60: the lower
        dm_fps_target_set(45, "test"); nxhost_fps_limit_set(0); dm_fps_lock_tick(); assert(*g_vm_iv == 1 && *g_vm_mode == 1);   // a cap it cannot hold: the game's own
    } else if (which == 2) {   // the game sets the interval alone (one of Xenoblade X's six calls): its mode stays the one it set before
        setenv("DM_FPS_TARGET", "30", 1); unsetenv("DM_FPS_LIMIT");
        game_sets(1, 1); dm_fps_lock_tick(); assert(*g_vm_iv == 2 && *g_vm_mode == 0);
        uint64_t r[29] = {0}; r[0] = 2; g_vm_iv_gate(r, 0); *g_vm_iv = 2;
        dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(*g_vm_iv == 2 && *g_vm_mode == 1);
    } else {   // a pack without both setters' gates (3: none; 4: only the interval's; 5: only the mode's): the row is not used, the cap and the limit stay the game's own (a red line).
        // With one gate a value the game sets through the other setter while capped is not seen, and a cap lifted would give back the one before it: (2, 1) after the game asked for
        // (2, 0) with only the interval's gate
        setenv("DM_FPS_TARGET", "30", 1); setenv("DM_FPS_LIMIT", "30", 1);
        game_sets(1, 1); dm_fps_lock_tick(); dm_fps_lock_tick();
        assert(*g_vm_iv == 1 && *g_vm_mode == 1 && writes == 0 && !dm_fps_lock_floor() && dm_fps_limit_step() == 0 && dm_fps_lock_rates() == 0);
        game_sets(2, 0); dm_fps_target_set(0, "test"); nxhost_fps_limit_set(0); dm_fps_lock_tick();
        assert(*g_vm_iv == 2 && *g_vm_mode == 0 && writes == 0);   // the game's own 30 fps form, as it set it
    }
    munmap(mbase, len);
}

// FromSoftware's CSFlipper frame-time table (FROMSOFT_FLIPPER_TABLE / _COUNT; Elden Ring: Tarnished Edition), 10 floats of seconds in main's rodata. 62-66 are upstream nxnative's:
// 62: 60 fps writes ms_want(60)*1e-3 to all 10 slots; 63: 30 fps writes 1/30 (slot 0 already is); 64: 0 leaves them; 65: a table past data_off is rejected; 66: count > 32 is.
// The rest: 67: live 60 -> 0 -> 40 -> 60 (0 puts every original back, 40 and 60 rewrite every slot); 68 / 69: a start cap of 15 / 20 (below FS_FLIP_MIN_FPS) becomes 0,
// the table stock; 70: the panel's rates are 30, 40, 45 and 60; 71: a table below the 16 KB page past the text (read+execute) is rejected; 72: one below ro_off is;
// 73: a live cap of 20 after 60 puts the originals back (no cap below the minimum is left written), 60 again rewrites them
static int same_times(const float *a, const float *b) {
    for (int k = 0; k < 10; k++) if (a[k] != b[k]) return 0;
    return 1;
}

static void flipper_check(int which) {
    size_t len = 0x10000; uint8_t *base = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); assert(base != MAP_FAILED);
    g_nmod = 1; strcpy(g_mod[0].name, "main"); g_mod[0].base = base; strcpy(g_mod[0].build_id, "f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5");
    g_mod[0].text_end = which == 71 ? 0x2010 : which == 72 ? 0 : 0x1000; g_mod[0].ro_off = which == 71 ? 0x2010 : which == 72 ? 0x4200 : 0x4000;
    g_mod[0].data_off = 0x6000; g_mod[0].size = g_mod[0].guest_size = len;
    uint64_t at = which == 65 ? 0x6000 : which == 71 ? 0x3100 : 0x4100;
    g_mod[0].fromsoft_flipper_table = at; g_mod[0].fromsoft_flipper_count = which == 66 ? 33 : 10;
    const char *cap = which == 63 ? "30" : which == 64 ? "0" : which == 68 ? "15" : which == 69 ? "20" : "60";
    unsetenv("DM_FPS_LIMIT"); setenv("DM_FPS_TARGET", cap, 1); writes = 0;
    const float orig[10] = { 1.0f / 30, 1.0f / 60, 0.025f, 0.025f, 0.025f, 0.025f, 0.025f, 0.025f, 1.0f / 120, 0.025f };
    float *tbl = (float *)(base + at), want60 = (1000.0f / 60.0f - 0.5f) * 1e-3f;
    memcpy(tbl, orig, sizeof orig);
    int found = which != 65 && which != 66 && which != 71 && which != 72;
    assert(dm_fps_lock_engine() == found);
    dm_fps_lock_tick(); dm_fps_lock_tick();
    if (which == 62 || which == 67 || which == 70 || which == 73) { for (int k = 0; k < 10; k++) assert(fabsf(tbl[k] - want60) < 1e-6f); assert(writes == 10); }
    else if (which == 63) { for (int k = 0; k < 10; k++) assert(fabsf(tbl[k] - 1.0f / 30) < 1e-6f); assert(writes == 9); }
    else { assert(same_times(tbl, orig) && writes == 0); }
    if (which == 68 || which == 69) assert(dm_fps_target() == 0);   // not held: the game's own, shown as such
    if (which == 70) assert(dm_fps_lock_rates() == (4 | 8 | 16 | 32));   // 30, 40, 45, 60; not 15 or 20
    if (!found) assert(dm_fps_lock_rates() == 0);
    if (which == 67) {
        dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(same_times(tbl, orig) && writes == 20);
        dm_fps_lock_tick(); assert(writes == 20);   // stays the game's own
        float want40 = ms_want(40) * 1e-3f; int differ = 0; for (int k = 0; k < 10; k++) differ += orig[k] != want40;
        assert(differ >= 3);   // at least 1/30, 1/60 and 1/120
        dm_fps_target_set(40, "test"); dm_fps_lock_tick(); for (int k = 0; k < 10; k++) assert(tbl[k] == want40);
        assert(writes == 20 + differ);
        dm_fps_target_set(60, "test"); dm_fps_lock_tick(); for (int k = 0; k < 10; k++) assert(fabsf(tbl[k] - want60) < 1e-6f);
        assert(writes == 30 + differ);
    }
    if (which == 73) {
        dm_fps_target_set(20, "test"); dm_fps_lock_tick(); assert(same_times(tbl, orig) && writes == 20);
        dm_fps_target_set(15, "test"); dm_fps_lock_tick(); assert(writes == 20);
        dm_fps_target_set(60, "test"); dm_fps_lock_tick(); for (int k = 0; k < 10; k++) assert(fabsf(tbl[k] - want60) < 1e-6f);
        assert(writes == 30);
    }
    munmap(base, len);
}

// sead's interval controller in any main, seen by gate OBS_SEAD_CTL (no build row): the cap as its shortest interval, Hold 60 fps as its longest held at 1; layout 0x40 (Wonder) and 0x48
static void sead_ctl_check(int which) {
    static int32_t ctl[0x20]; ctl[0] = 1; ctl[1] = 2; ctl[3] = 2; ctl[0x10] = ctl[0x12] = 1;
    int P = 8 | 10 << 5 | 20 << 10 | (which & 1 ? 0x48 : 0x40) / 4 << 15;
    uint64_t r[31] = {0}; r[20] = (uint64_t)(uintptr_t)ctl; r[8] = 60; r[10] = 1;
    uint8_t *base = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); assert(base != MAP_FAILED);
    g_nmod = 1; strcpy(g_mod[0].name, "main"); g_mod[0].base = base; strcpy(g_mod[0].build_id, "0123456789abcdef0123456789abcdef");
    if (which == 4) {   // the controller seen by the measured rate's gate (fps_decouple sead) in a build without a row: the cap works, Hold 60 fps is not offered
        g_gate_present = 1; setenv("DM_FPS_TARGET", "30", 1);
        dm_fps_lock_tick(); assert(writes == 0 && dm_fps_lock_floor() && !dm_fps_hold60_ok());
        { struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now); sead_rate_gate(r, P & 0x7fff, now); } dm_fps_lock_tick(); assert(ctl[0] == 2 && ctl[1] == 2 && dm_fps_lock_rates() == (4 | 32));
        dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(ctl[0] == 1);
        return;
    }
    g_ctl_present = 1; setenv("DM_FPS_TARGET", which < 2 ? "30" : "0", 1);
    dm_fps_lock_tick(); assert(writes == 0 && dm_fps_lock_floor() && !dm_fps_lock_engine() && dm_fps_hold60_ok());   // the controller has not run yet; the game's own interval stays
    g_ctl_gate(r, P); assert(r[8] == 60 && r[10] == 1 && r[20] == (uint64_t)(uintptr_t)ctl);   // only observed
    dm_fps_lock_tick();
    if (which < 2) {
        assert(ctl[0] == 2 && ctl[1] == 2 && ctl[3] == 2 && writes == 1 && dm_fps_lock_rates() == (4 | 32));   // 30 and 60: its longest is 2
        dm_fps_target_set(20, "test"); dm_fps_lock_tick(); assert(ctl[0] == 2);   // above its longest: not written
        dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(ctl[0] == 1 && ctl[1] == 2);
        return;
    }
    assert(writes == 0);   // no cap, no hold: the game's own
    nxhost_fps_hold60_set(1); dm_fps_lock_tick(); assert(ctl[0] == 1 && ctl[1] == 1 && dm_fps_lock_rates() == (4 | 32));   // held at 60; 30 is still offered
    dm_fps_target_set(60, "test"); dm_fps_lock_tick(); assert(ctl[0] == 1 && ctl[1] == 1);
    dm_fps_target_set(30, "test"); dm_fps_lock_tick(); assert(ctl[0] == 2 && ctl[1] == 2);   // a cap below 60 wins
    dm_fps_target_set(0, "test"); dm_fps_lock_tick(); assert(ctl[0] == 1 && ctl[1] == 1);
    nxhost_fps_hold60_set(0); dm_fps_lock_tick(); assert(ctl[0] == 1 && ctl[1] == 2);   // back to the game's own
}

// The frame limiter's schedule (fps_limit_next) on a simulated clock, so on any platform: presents with work ns between a wait's end and the next present
typedef struct { uint64_t now, next; } limiter_sim;
static double limiter_run(limiter_sim *s, int limit, uint64_t work, int n) {   // the rate over n presents; no wait is longer than a period
    uint64_t period = 1000000000ull / (uint64_t)limit, start = s->now;
    for (int i = 0; i < n; i++) {
        uint64_t until; s->next = fps_limit_next(s->next, s->now, period, &until);
        assert(until >= s->now && until - s->now <= period && s->next > until && s->next - until <= period);
        s->now = until + work;
    }
    return n * 1e9 / (double)(s->now - start);
}
static void limiter_check(void) {
    const uint64_t ms = 1000000, p60 = 1000000000ull / 60; uint64_t until;
    static const int raises[][2] = {{30, 60}, {30, 45}, {45, 60}, {15, 60}, {15, 20}};
    for (int i = 0; i < 5; i++) {   // the limit raised while the game runs, frames shorter than the new period: held from the second present on, and again at the old limit
        limiter_sim s = {ms, 0}; int from = raises[i][0], to = raises[i][1];
        limiter_run(&s, from, 5 * ms, 5); assert(fabs(limiter_run(&s, from, 5 * ms, 60) - from) < 0.01);
        limiter_run(&s, to, 5 * ms, 2); assert(fabs(limiter_run(&s, to, 5 * ms, 600) - to) < 0.01);
        limiter_run(&s, from, 5 * ms, 2); assert(fabs(limiter_run(&s, from, 5 * ms, 60) - from) < 0.01);
    }
    limiter_sim slow = {ms, 0}; limiter_run(&slow, 60, 25 * ms, 5); assert(fabs(limiter_run(&slow, 60, 25 * ms, 60) - 40) < 0.01);   // frames longer than the period: no wait
    assert(fps_limit_next(0, 100 * ms, p60, &until) == 100 * ms + p60 && until == 100 * ms);   // the first present
    assert(fps_limit_next(100 * ms + p60, 100 * ms, p60, &until) == 100 * ms + 2 * p60 && until == 100 * ms + p60);   // a whole period ahead: still waited for
    assert(fps_limit_next(95 * ms, 100 * ms, p60, &until) == 95 * ms + p60 && until == 100 * ms);   // a little late: the phase stays
    assert(fps_limit_next(90 * ms, 100 * ms, p60, &until) == 100 * ms + p60 && until == 100 * ms);   // more than half a period late: a new start
}

int main(void) {
    // The synthetic controllers use game pacing unless a case explicitly selects display pacing.
    // Inheriting display pacing can cache the frame limit before the vmode cases set it.
    setenv("DM_PRESENT_INTERVAL", "game", 1);
    limiter_check();
    for (int i = 0; i < 3; i++) { pid_t p = fork(); assert(p >= 0); if (!p) { half_check(i); _exit(0); } int status; assert(waitpid(p, &status, 0) == p); assert(WIFEXITED(status) && WEXITSTATUS(status) == 0); }
    for (int i = 0; i < 3; i++) { pid_t p = fork(); assert(p >= 0); if (!p) { steps_check(i); _exit(0); } int status; assert(waitpid(p, &status, 0) == p); assert(WIFEXITED(status) && WEXITSTATUS(status) == 0); }
    for (int i = 0; i < 5; i++) { pid_t p = fork(); assert(p >= 0); if (!p) { sead_ctl_check(i); _exit(0); } int status; assert(waitpid(p, &status, 0) == p); assert(WIFEXITED(status) && WEXITSTATUS(status) == 0); }
    sead_rate_check();
    sead_step_check();
    for (int i = 0; i < 6; i++) { pid_t p = fork(); assert(p >= 0); if (!p) { vmode_check(i); _exit(0); } int status; assert(waitpid(p, &status, 0) == p); assert(WIFEXITED(status) && WEXITSTATUS(status) == 0); }
    { pid_t p = fork(); assert(p >= 0); if (!p) { step_check(); _exit(0); } int status; assert(waitpid(p, &status, 0) == p); assert(WIFEXITED(status) && WEXITSTATUS(status) == 0); }
    for (int i = 62; i <= 73; i++) { pid_t p = fork(); assert(p >= 0); if (!p) { flipper_check(i); _exit(0); } int status; assert(waitpid(p, &status, 0) == p); assert(WIFEXITED(status) && WEXITSTATUS(status) == 0); }
    // Each process starts the production one-time initialization with a fresh build and target.
    for (int i = 0; i < 38; i++) {
        pid_t p = fork(); assert(p >= 0);
        if (!p) { check(i); _exit(0); }
        int status; assert(waitpid(p, &status, 0) == p); assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    puts("Frame limits: integer/float FPS, milliseconds, vsync copies, floors behind pointers and under the controller's maximum, caps set while running, build gates and overrides, sead's controller at the measured rate (on and off live), the engine's draw-every-other-step flag in an NRO, framework step counts, a frame interval and mode pair (the frame limit folded in, the game's own pair from its setters' gate), Unreal's fixed frame rate, Unity's frame rate, Monolith's interval and FromSoftware's CSFlipper frame times found in any build, and the frame limiter's schedule when the limit changes passed");
}
