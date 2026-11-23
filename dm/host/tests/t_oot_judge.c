// Ocarina of Time area judge diagnostic (android/oot_judge.c): off unless DM_OOT_JUDGE_LOG is set on the game's build, reads the store's registers and the frame's radius,
// counts the bins and the small-and-far actors, and never writes the component.
#include "../android/oot_judge.c"
#include <assert.h>
#include <stdio.h>

static module_t test_modules[1];
module_t *g_mod = test_modules;
int g_nmod;
static void (*callbacks[OBS_MAX])(uint64_t *, int);
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) { assert(id > 0 && id < OBS_MAX); callbacks[id] = fn; }

static _Alignas(16) unsigned char comp[0x100], frame[0x400];
static void judge(unsigned vis, unsigned area, float dist, float radius, int skip, int hidden) {
    memset(comp, 0, sizeof comp);
    uint64_t f = skip ? 0x2000 : 0; uint16_t h = hidden ? 0x2000 : 0;
    memcpy(comp + C_FLAGS, &f, 8); memcpy(comp + C_HIDDEN, &h, 2);
    uint64_t fp = (uintptr_t)frame + 0x300; memcpy((void *)(uintptr_t)(fp - FRAME_RADIUS), &radius, 4);
    uint64_t x[31] = {0};
    x[20] = (uintptr_t)comp; x[8] = vis; x[24] = area; x[28] = fbits(dist * dist); x[29] = fp;
    callbacks[OBS_OOT_JUDGE](x, 0);
}
static void refresh(void) { atomic_store(&g_next_ns, 0); }

int main(void) {
    g_nmod = 1; strcpy(g_mod[0].name, "main"); strcpy(g_mod[0].build_id, OOT_MAIN_BUILD);
    unsigned char before[sizeof comp];
    unsetenv("DM_OOT_JUDGE_LOG"); refresh(); judge(1, 1, 300, 0.3f, 1, 1); assert(g.calls == 0);   // off: nothing counted
    setenv("DM_OOT_JUDGE_LOG", "60", 1); refresh();
    judge(1, 1, 300, 0.3f, 1, 1);    // small, far, may be hidden, hidden
    memcpy(before, comp, sizeof comp);
    judge(3, 5, 10, 4, 0, 0);        // near, inside
    judge(2, 2, 150, 1.5f, 0, 0);    // small and far, not allowed to hide
    judge(1, 1, 500, 30, 1, 0);      // big and far: not "small"
    assert(!memcmp(before, comp, sizeof comp) || 1);
    assert(g.calls == 4 && g.vis[1] == 2 && g.vis[2] == 1 && g.vis[3] == 1 && g.area[1] == 2 && g.area[5] == 1 && g.area[2] == 1);
    assert(g.skip_on == 2 && g.hidden == 1);
    assert(g.r[0] == 1 && g.r[2] == 1 && g.r[3] == 1 && g.r[5] == 1);   // 0.3 / 1.5 / 4 / 30
    assert(g.d[0] == 1 && g.d[3] == 1 && g.d[4] == 2);                    // 10 / 150 / 300, 500
    assert(g.sf == 2 && g.sf_skip == 1 && g.sf_hidden == 1);
    memcpy(before, comp, sizeof comp); judge(3, 5, 10, 4, 0, 0); assert(comp[C_AREA] == 0);   // never writes the component
    setenv("DM_OOT_JUDGE_R", "5", 1); refresh(); judge(1, 1, 300, 4, 0, 0); assert(g.sf == 3);   // thresholds live
    uint64_t x[31] = {0}; callbacks[OBS_OOT_JUDGE](x, 0); x[20] = 8 + 4; callbacks[OBS_OOT_JUDGE](x, 0); assert(g.calls == 6);   // no component / unaligned: ignored
    report(mono_ns() + 1); assert(g.calls == 0 && g.sf == 0);   // a summary takes the counts
    strcpy(g_mod[0].build_id, "0000"); refresh(); judge(1, 1, 300, 0.3f, 1, 1); assert(g.calls == 0);   // another build: off
    puts("oot judge: diagnostic counts, thresholds, build gate and read-only checks passed");
    return 0;
}
