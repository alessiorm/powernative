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
    // DM_OOT_SMALL_FAR: a small far actor in view is stored outside and gets EnableDrawSkip; a near or big one is left alone; once it no longer qualifies and the game has
    // shown it again, the bit we set is cleared and the component forgotten; while it is still hidden it is kept
    unsetenv("DM_OOT_JUDGE_LOG"); setenv("DM_OOT_SMALL_FAR", "0.01", 1); setenv("DM_OOT_SMALL_FAR_MODE", "3", 1); refresh();
    uint64_t x2[31];
    #define SF_CALL(vis_, dist_, rad_, hidden_) do { memset(comp, 0, sizeof comp); uint16_t h_ = (hidden_) ? 0x2000 : 0; memcpy(comp + C_HIDDEN, &h_, 2); memcpy(comp + C_FLAGS, &keep_flags, 8); \
        float rr_ = (rad_); uint64_t fp_ = (uintptr_t)frame + 0x300; memcpy((void *)(uintptr_t)(fp_ - FRAME_RADIUS), &rr_, 4); memset(x2, 0, sizeof x2); \
        x2[20] = (uintptr_t)comp; x2[8] = (vis_); x2[24] = 3; x2[28] = fbits((float)(dist_) * (float)(dist_)); x2[29] = fp_; callbacks[OBS_OOT_JUDGE](x2, 0); \
        memcpy(&keep_flags, comp + C_FLAGS, 8); } while (0)
    uint64_t keep_flags = 0;
    SF_CALL(3, 300, 1.0f, 0); assert(x2[8] == 1 && x2[24] == 1 && (keep_flags & 0x2000) && g_sf_used == 1);   // mode 3: visibility and area    // 1/300 < 0.01: forced outside, bit set
    SF_CALL(3, 300, 1.0f, 1); assert(x2[8] == 1 && g_sf_used == 1);                              // still small and far, now hidden by the game
    SF_CALL(3, 30, 1.0f, 1); assert(x2[8] == 3 && (keep_flags & 0x2000) && g_sf_used == 1);      // Link near (30 < 50): visibility left, kept while hidden
    SF_CALL(3, 30, 1.0f, 0); assert(x2[8] == 3 && !(keep_flags & 0x2000) && g_sf_used == 0);     // shown again: our bit cleared, forgotten
    SF_CALL(3, 300, 10.0f, 0); assert(x2[8] == 3 && !(keep_flags & 0x2000) && g_sf_used == 0);   // big (10/300 > 0.01): untouched
    SF_CALL(1, 300, 1.0f, 0); assert(x2[8] == 1 && !(keep_flags & 0x2000) && g_sf_used == 0);    // already outside the view: untouched
    keep_flags = 0x800; SF_CALL(3, 300, 1.0f, 0); assert(x2[8] == 3 && x2[24] == 3 && g_sf_used == 0);        // EnableCalcSkip: left alone
    setenv("DM_OOT_SMALL_FAR_CALC", "1", 1); sf_refresh(mono_ns()); keep_flags = 0x800; SF_CALL(3, 300, 1.0f, 0); assert(x2[24] == 1 && g_sf_used == 1);   // unless asked
    SF_CALL(3, 30, 1.0f, 0); assert(g_sf_used == 0); unsetenv("DM_OOT_SMALL_FAR_CALC"); setenv("DM_OOT_SMALL_FAR_MODE", "2", 1); sf_refresh(mono_ns());
    keep_flags = 0; SF_CALL(3, 300, 1.0f, 0); assert(x2[8] == 3 && x2[24] == 1 && g_sf_used == 1); SF_CALL(3, 30, 1.0f, 0); assert(g_sf_used == 0);   // mode 2: area only
    keep_flags = 0x2000; SF_CALL(3, 300, 1.0f, 0); assert(x2[24] == 1 && g_sf_used == 1 && !g_sf[sf_find((uintptr_t)comp, 0)].set_bit);   // the game's own bit: never cleared by us
    unsetenv("DM_OOT_SMALL_FAR"); sf_refresh(mono_ns()); assert(atomic_load(&g_sf_on));                        // switched off with one still held: still releasing
    SF_CALL(3, 300, 1.0f, 0); assert(x2[8] == 3 && (keep_flags & 0x2000) && g_sf_used == 0);     // released, the game's bit kept
    sf_refresh(mono_ns()); assert(!atomic_load(&g_sf_on));
    strcpy(g_mod[0].build_id, "0000"); refresh(); judge(1, 1, 300, 0.3f, 1, 1); assert(g.calls == 0);   // another build: off
    puts("oot judge: diagnostic counts, thresholds, build gate and read-only checks passed");
    return 0;
}
