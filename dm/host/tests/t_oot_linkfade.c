// Link's near-camera fade as a hard cut (android/oot_linkfade.c): nothing changes while DM_OOT_LINK_FADE is unset or invalid; =hard puts every fade distance but the bow's
// 1 cm above the game's out distance; =<metres> moves the out distance there; unset again gives the game's values back; another main build does nothing.
#include "../android/oot_linkfade.c"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

static module_t test_modules[1];
module_t *g_mod = test_modules;
int g_nmod;
static void (*callbacks[OBS_MAX])(uint64_t *, int);
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) { assert(id > 0 && id < OBS_MAX); callbacks[id] = fn; }

static _Alignas(16) unsigned char g_obj[0x238];
static const float k_game[LF_N] = {0.5f, 1.8f, 0.7f, 0.3f, 0.3f, 0.25f};   // the constructor's values

static void make(void) {
    for (unsigned i = 0; i < sizeof g_obj; i++) g_obj[i] = (unsigned char)(i * 5 + 1);
    memcpy(g_obj + LF_FADE, k_game, sizeof k_game);
}

static void gate(void) {
    uint64_t r[31] = {0};
    r[20] = (uintptr_t)g_obj;
    r[19] = 0x1234;
    callbacks[OBS_OOT_LINKFADE](r, 20);
    assert(r[20] == (uintptr_t)g_obj && r[19] == 0x1234);
}

static void mode(const char *m) { if (m) setenv("DM_OOT_LINK_FADE", m, 1); else unsetenv("DM_OOT_LINK_FADE"); }
static float at(int i) { float v; memcpy(&v, g_obj + LF_FADE + 4 * i, 4); return v; }
static int near(float a, float b) { return fabsf(a - b) < 1e-5f; }

static void cases(void) {
    g_nmod = 1;
    strcpy(g_mod[0].name, "main");
    strcpy(g_mod[0].build_id, OOT_LFADE_BUILD);
    make();
    unsigned char before[sizeof g_obj];
    memcpy(before, g_obj, sizeof g_obj);

    static const char *own[] = {NULL, "", "soft", "0", "0.01", "4", "-1", "1x"};
    for (unsigned k = 0; k < sizeof own / sizeof *own; k++) { mode(own[k]); gate(); assert(!memcmp(before, g_obj, sizeof g_obj)); }

    // hard, repeated: fades at out + 0.01, bow and out the game's, nothing else touched
    mode("hard");
    gate(); gate();
    assert(near(at(0), 0.26f) && near(at(1), 1.8f) && near(at(2), 0.26f) && near(at(3), 0.26f) && near(at(4), 0.26f) && near(at(5), 0.25f));
    assert(!memcmp(before, g_obj, LF_FADE) && !memcmp(before + LF_OUT + 4, g_obj + LF_OUT + 4, sizeof g_obj - LF_OUT - 4));

    // a distance: out there, fades 1 cm above it; then unset: the game's values
    mode("0.4");
    gate();
    assert(near(at(0), 0.41f) && near(at(1), 1.8f) && near(at(3), 0.41f) && near(at(5), 0.4f));
    mode(NULL);
    gate();
    assert(!memcmp(before, g_obj, sizeof g_obj));

    // No object, an unaligned one, a register no gate names: nothing read or written
    mode("hard");
    uint64_t r[31] = {0};
    callbacks[OBS_OOT_LINKFADE](r, 20);
    r[20] = (uintptr_t)g_obj + 4; callbacks[OBS_OOT_LINKFADE](r, 20);
    r[20] = (uintptr_t)g_obj; callbacks[OBS_OOT_LINKFADE](r, 31);
    assert(!memcmp(before, g_obj, sizeof g_obj));
}

static void other_build(void) {
    g_nmod = 1;
    strcpy(g_mod[0].name, "main");
    strcpy(g_mod[0].build_id, OOT_LFADE_BUILD);
    g_mod[0].build_id[0] = '0';
    make();
    mode("hard");
    gate();
    assert(!memcmp(g_obj + LF_FADE, k_game, sizeof k_game));
}

static int in_child(void (*fn)(void)) {
    pid_t p = fork();
    if (p == 0) { fn(); _exit(0); }
    int st;
    waitpid(p, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

int main(void) {
    assert(callbacks[OBS_OOT_LINKFADE]);
    assert(in_child(cases));
    assert(in_child(other_build));
    printf("t_oot_linkfade: ok\n");
    return 0;
}
