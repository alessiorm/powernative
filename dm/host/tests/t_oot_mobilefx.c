// Ocarina of Time effects off at the source (android/oot_mobilefx.c): nothing changes while DM_OOT_MOBILE_FX is unset, 0 or invalid; bits 1, 2, 4 set their create_<feature> value
// in the scene config to 0 (and only that one; bit 8, the env cube map, is retired and ignored); repeated builds do not lose the game's value; an unset bit gives it back; another main build does nothing.
// Bit 32 sets create_dof to 0. Bit 16 sets an environment palette's VolumeFogIsEnabled to 0 and its set flag to 1, nothing else; without it, or with an invalid mask, the palette stays.
#include "../android/oot_mobilefx.c"
#include <assert.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

static module_t test_modules[1];
module_t *g_mod = test_modules;
int g_nmod;
static void (*callbacks[OBS_MAX])(uint64_t *, int);
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) { assert(id > 0 && id < OBS_MAX); callbacks[id] = fn; }

static _Alignas(16) unsigned char g_pipe[0x200], g_cfg[0x1000];
static const int k_off[4] = {0xbc0, 0xe60, 0xe40, 0xaa0};   // ssocclusion, occluded_effect, bloom, env_cube_map

// The Main config as the game's data leaves it: every create value 1 (other bytes a pattern that must stay)
static void make(void) {
    for (unsigned i = 0; i < sizeof g_cfg; i++) g_cfg[i] = (unsigned char)(i * 7 + 3);
    for (int i = 0; i < 43; i++) g_cfg[0x9e0 + 0x20 * i] = 1;
    uint64_t c = (uintptr_t)g_cfg;
    memset(g_pipe, 0, sizeof g_pipe);
    memcpy(g_pipe + 0x168, &c, 8);
}

static void gate(void) {
    uint64_t r[31] = {0};
    r[0] = (uintptr_t)g_pipe;
    r[20] = 0x1234;
    callbacks[OBS_OOT_MOBILEFX](r, 0);
    assert(r[0] == (uintptr_t)g_pipe && r[20] == 0x1234);   // no register changes
}

static void mask(const char *m) { if (m) setenv("DM_OOT_MOBILE_FX", m, 1); else unsetenv("DM_OOT_MOBILE_FX"); }

static void cases(void) {
    g_nmod = 1;
    strcpy(g_mod[0].name, "main");
    strcpy(g_mod[0].build_id, OOT_MFX_BUILD);
    make();
    unsigned char before[sizeof g_cfg];
    memcpy(before, g_cfg, sizeof g_cfg);

    static const char *own[] = {NULL, "", "0", "16", "abc", "-1", "3x", "0x10"};
    for (unsigned k = 0; k < sizeof own / sizeof *own; k++) { mask(own[k]); gate(); assert(!memcmp(before, g_cfg, sizeof g_cfg)); }

    // Each bit alone: only its value is 0
    for (int b = 0; b < 3; b++) {
        char m[8];
        snprintf(m, sizeof m, "%d", 1 << b);
        mask(m);
        gate(); gate();
        for (unsigned i = 0; i < sizeof g_cfg; i++) assert(g_cfg[i] == ((int)i == k_off[b] ? 0 : before[i]));
        mask(NULL);   // unset: the game's value at the next build
        gate();
        assert(!memcmp(before, g_cfg, sizeof g_cfg));
    }

    // Bit 8 alone: nothing changes
    mask("8"); gate(); assert(!memcmp(before, g_cfg, sizeof g_cfg));

    // Bit 32: only create_dof (feature 33, +0xe00) is 0, given back when unset; 64 is invalid
    mask("32"); gate(); gate();
    for (unsigned i = 0; i < sizeof g_cfg; i++) assert(g_cfg[i] == (i == 0xe00 ? 0 : before[i]));
    mask(NULL); gate(); assert(!memcmp(before, g_cfg, sizeof g_cfg));
    mask("64"); gate(); assert(!memcmp(before, g_cfg, sizeof g_cfg));

    // All (hex), repeated: the three 0, the cube map kept; then 5 (SSAO + bloom): occluded effect back
    mask("0xf");
    for (int i = 0; i < 5; i++) gate();
    for (int b = 0; b < 3; b++) assert(g_cfg[k_off[b]] == 0);
    assert(g_cfg[0xaa0] == 1);   // bit 8 retired: the cube map stays
    mask("5");
    gate();
    assert(g_cfg[0xbc0] == 0 && g_cfg[0xe40] == 0 && g_cfg[0xe60] == 1 && g_cfg[0xaa0] == 1);
    mask("0");
    gate();
    assert(!memcmp(before, g_cfg, sizeof g_cfg));

    // A value the game left at 0 stays 0 when the bit is unset again
    g_cfg[0xe60] = 0;
    memcpy(before, g_cfg, sizeof g_cfg);
    mask("2"); gate(); mask(NULL); gate();
    assert(!memcmp(before, g_cfg, sizeof g_cfg));

    // No pipeline, an unaligned one, no config, a register no gate names: nothing read or written
    mask("15");
    uint64_t r[31] = {0};
    callbacks[OBS_OOT_MOBILEFX](r, 0);
    r[0] = (uintptr_t)g_pipe + 4; callbacks[OBS_OOT_MOBILEFX](r, 0);
    memset(g_pipe + 0x168, 0, 8);
    r[0] = (uintptr_t)g_pipe; callbacks[OBS_OOT_MOBILEFX](r, 0);
    callbacks[OBS_OOT_MOBILEFX](r, 31);
    assert(!memcmp(before, g_cfg, sizeof g_cfg));
}

static _Alignas(16) unsigned char g_pal[0x300];

static void volfog(void) {
    g_nmod = 1;
    strcpy(g_mod[0].name, "main");
    strcpy(g_mod[0].build_id, OOT_MFX_BUILD);
    for (unsigned i = 0; i < sizeof g_pal; i++) g_pal[i] = (unsigned char)(i * 3 + 1);
    g_pal[0x24c] = 1; g_pal[0x264] = 0;
    unsigned char before[sizeof g_pal];
    memcpy(before, g_pal, sizeof g_pal);
    uint64_t r[31] = {0};
    r[20] = (uintptr_t)g_pal;
    static const char *own[] = {NULL, "", "0", "7", "15", "32", "0x10x", "-16"};
    for (unsigned k = 0; k < sizeof own / sizeof *own; k++) { mask(own[k]); callbacks[OBS_OOT_VOLFOG](r, 20); assert(!memcmp(before, g_pal, sizeof g_pal)); }
    mask("0x17");
    callbacks[OBS_OOT_VOLFOG](r, 20); callbacks[OBS_OOT_VOLFOG](r, 20);
    for (unsigned i = 0; i < sizeof g_pal; i++) assert(g_pal[i] == (i == 0x24c ? 0 : i == 0x264 ? 1 : before[i]));
    memcpy(g_pal, before, sizeof g_pal);
    r[20] = (uintptr_t)g_pal + 4; callbacks[OBS_OOT_VOLFOG](r, 20);   // unaligned, no register: nothing
    r[20] = (uintptr_t)g_pal; callbacks[OBS_OOT_VOLFOG](r, 31);
    assert(!memcmp(before, g_pal, sizeof g_pal));
}

static void other_build(void) {
    g_nmod = 1;
    strcpy(g_mod[0].name, "main");
    strcpy(g_mod[0].build_id, OOT_MFX_BUILD);
    g_mod[0].build_id[0] = '0';
    make();
    mask("63");
    gate();
    for (int b = 0; b < 4; b++) assert(g_cfg[k_off[b]] == 1);
    g_pal[0x24c] = 1;
    uint64_t r[31] = {0};
    r[20] = (uintptr_t)g_pal;
    callbacks[OBS_OOT_VOLFOG](r, 20);
    assert(g_pal[0x24c] == 1);
}

static int in_child(void (*fn)(void)) {
    pid_t p = fork();
    if (p == 0) { fn(); _exit(0); }
    int st;
    waitpid(p, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

int main(void) {
    assert(callbacks[OBS_OOT_MOBILEFX] && callbacks[OBS_OOT_VOLFOG]);
    assert(in_child(cases));
    assert(in_child(volfog));
    assert(in_child(other_build));
    printf("t_oot_mobilefx: ok\n");
    return 0;
}
