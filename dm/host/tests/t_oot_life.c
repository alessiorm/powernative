// Ocarina LIFE_CAP gate (android/oot_life.c): off without DM_OOT_LIFE_CAP; small Land_ scenery capped per kind (create m, delete m + DeleteRadiusOffset, unload m + pad +
// UnloadRadiusOffset); silhouettes, big boxes, far actors, unknown callers and short radii kept; impostor types get a slot, the delete check marks it alive.
// The pre-actor display test (parameter 1, unscaled DisplayRadius in w8, distance type above it) gets the radius that the row's scale mode turns into the cap; reasons counted.
#include "../android/oot_life.c"
#include <assert.h>

static module_t test_modules[1];
module_t *g_mod = test_modules;
int g_nmod;
static void (*callbacks[OBS_MAX])(uint64_t *, int);
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) { assert(id > 0 && id < OBS_MAX); callbacks[id] = fn; }

static _Alignas(16) uint8_t text[0x3000000];   // stands in for main: only its address range is used
static _Alignas(16) uint8_t row[0x100], param[0x100], entry[0x100];
static uint64_t frame[2];   // the gate block's push: guest x29, x30

static void wf(uint8_t *p, int off, float v) { memcpy(p + off, &v, 4); }
static void place(const char *name, float box, float scale, int far) {
    memset(row, 0, sizeof row); memset(param, 0, sizeof param); memset(entry, 0, sizeof entry); memset(oot_life_slot, 0, sizeof oot_life_slot);
    *(const char **)(row + R_NAME) = name; atomic_fetch_add(&g_gen, 1);   // one row buffer for all: drop the cache
    for (int a = 0; a < 3; a++) { wf(row, R_AABB_MAX + 4 * a, box / 2); wf(row, R_AABB_MIN + 4 * a, -box / 2); wf(entry, E_SCALE + 4 * a, scale); }
    wf(row, R_DEL_OFF, 10); wf(row, R_UNLOAD_OFF, 10); *(int32_t *)(row + R_MODE) = 1;   // x the largest scale, at most 10
    *(uint32_t *)(param + P_FLAGS) = far ? FAR_BIT : 0;
    *(uint64_t *)(param + P_ROW) = (uintptr_t)row;
    *(uint64_t *)(entry + E_PARAM) = (uintptr_t)param;
    wf(entry, E_POS, 1); wf(entry, E_POS + 4, 2); wf(entry, E_POS + 8, 3);
}
static float check(uint32_t site, float rad) {   // the radius the game goes on with
    uint64_t r[100] = {0};
    uint32_t rb; memcpy(&rb, &rad, 4);
    r[8] = rb; r[2] = (uintptr_t)entry; r[99] = (uintptr_t)frame;
    frame[1] = (uintptr_t)text + site;
    callbacks[OBS_OOT_LIFE](r, 0);
    assert(r[8] >> 32 == 0);
    float out; rb = (uint32_t)r[8]; memcpy(&out, &rb, 4);
    return out;
}

static float show(float disp) {   // main+0x34ec18: the unscaled radius the game goes on with
    uint64_t r[100] = {0};
    uint32_t rb; memcpy(&rb, &disp, 4);
    r[8] = (uint64_t)1 << 32 | rb; r[19] = (uintptr_t)entry;
    callbacks[OBS_OOT_LIFE](r, 1);
    assert(r[8] >> 32 == 1);   // the distance type stays
    float out; rb = (uint32_t)r[8]; memcpy(&out, &rb, 4);
    return out;
}

int main(void) {
    g_nmod = 1;
    strcpy(g_mod[0].name, "main"); strcpy(g_mod[0].build_id, OOT_LIFE_BUILD); g_mod[0].base = text;
    assert(callbacks[OBS_OOT_LIFE]);
    place("Land_HrlField_Rock_A_01", 5, 1, 0);
    unsetenv("DM_OOT_LIFE_CAP");
    assert(check(0x9ceec, 300) == 300);   // off
    setenv("DM_OOT_LIFE_CAP", "100", 1);
    atomic_store(&g_env_ns, 0);
    assert(check(0x9ceec, 300) == 100);   // create
    oot_life_slot_t *s = slot_of((uintptr_t)entry, mono_ns(), 0);
    assert(s && s->type == 7 && s->pos[2] == 3 && s->created_ns && !s->alive_ns);
    assert(check(0x9fa90, 310) == 110);   // delete: m + DeleteRadiusOffset; marks alive
    assert(s->alive_ns >= s->created_ns);
    assert(check(0x34d088, 400) == 160);  // unload: m + pad 50 + UnloadRadiusOffset
    assert(check(0x34c1b0, 400) == 150);  // load: m + pad
    assert(check(0x9ceec, 80) == 80);     // already short
    assert(check(0x123450, 300) == 300);  // unknown caller
    place("Land_HrlField_ShadowBoard_A_01", 3, 1, 0);
    assert(check(0x9ceec, 300) == 300 && !slot_of((uintptr_t)entry, mono_ns(), 0));   // no impostor card for this type: left standing (atlas v5 rule)
    place("Land_HrlField_Stone_A_01", 3, 1, 0);          assert(check(0x9ceec, 300) == 100);   // card since atlas v6
    { oot_life_slot_t *t = slot_of((uintptr_t)entry, mono_ns(), 0); assert(t && t->type == 26); }   // HrlField_Stone_A: atlas v6 type 26
    place("Land_HrlField_Rock_D_01", 5, 1, 0);           assert(check(0x9ceec, 300) == 100);
    { oot_life_slot_t *t = slot_of((uintptr_t)entry, mono_ns(), 0); assert(t && t->type == 31); }   // last of the 32 types
    place("Land_LakeHrl_Tree_B_01", 5, 1, 0);            assert(check(0x9ceec, 300) == 300);   // silhouette list
    place("Land_HrlField_Tree_A_01", 5, 1, 0);           assert(check(0x9ceec, 300) == 100);   // tree with impostor cards: capped
    { oot_life_slot_t *t = slot_of((uintptr_t)entry, mono_ns(), 0); assert(t && t->type == 8); }   // HrlField_Tree_A: atlas type 8
    place("Land_LonLon_FieldProp_A_03", 5, 1, 0);        assert(check(0x9ceec, 300) == 300);
    place("Land_HrlField_TreeDebris_A_01", 2, 1, 0);     assert(check(0x9ceec, 300) == 300);   // no impostor card: left standing
    place("Land_HrlField_Rock_A_01", 5, 5, 0);           assert(check(0x9ceec, 300) == 300);   // box x scale >= 20
    place("Land_HrlField_Rock_A_01", 0, 1, 0);           assert(check(0x9ceec, 300) == 300);   // no box
    place("Land_HrlField_Rock_A_01", 5, 1, 1);           assert(check(0x9ceec, 300) == 300);   // far actor
    place("Obj_Pot_A_01", 1, 1, 0);                      assert(check(0x9ceec, 300) == 300);   // not static scenery
    place("Land_HrlField_Stone_C_01", 5.2f, 2, 0);
    assert(show(154) == 50);                              // 154 x 2 > 100: 50 x 2 = the cap
    assert(atomic_load(&g_capped) && atomic_load(&g_cnt[K_SHOW]));
    place("Land_HrlField_Stone_C_01", 5.2f, 1, 0);
    atomic_store(&g_why[W_SHORT], 0); assert(show(80) == 80 && atomic_load(&g_why[W_SHORT]) == 1);   // already inside the cap
    *(int32_t *)(row + R_MODE) = 8; assert(show(154) == 100);                   // mode 8: no scaling
    *(int32_t *)(row + R_MODE) = 5; assert(show(154) == 99);                    // mode 5: + the largest scale
    place("Land_HrlField_Stone_C_01", 5.2f, 1, 1);
    atomic_store(&g_why[W_FAR], 0); assert(show(154) == 154 && atomic_load(&g_why[W_FAR]) == 1);
    place("Obj_Pot_A_01", 1, 1, 0);
    atomic_store(&g_why[W_PREFIX], 0); assert(show(154) == 154 && atomic_load(&g_why[W_PREFIX]) == 1);
    place("Land_LakeHrl_Tree_B_01", 5, 1, 0);
    atomic_store(&g_why[W_NAME], 0); assert(show(154) == 154 && atomic_load(&g_why[W_NAME]) == 1);
    place("Land_HrlField_Rock_A_01", 5, 5, 0);
    atomic_store(&g_why[W_SIZE], 0); assert(show(154) == 154 && atomic_load(&g_why[W_SIZE]) == 1);
    place("Land_HrlField_Rock_A_01", 5, 1, 0); *(uint64_t *)(param + P_ROW) = 0;
    atomic_store(&g_why[W_NOROW], 0); assert(show(154) == 154 && atomic_load(&g_why[W_NOROW]) == 1);
    // the rings (oot_ring.h): ring C only; the game hides an impostor type in it only with the card pass running and the card found; slot 9's w0 1 -> 0
    unsetenv("DM_OOT_LIFE_CAP"); setenv("DM_OOT_IMPOSTOR", "1", 1); setenv("DM_OOT_RING_C", "1", 1); atomic_store(&g_env_ns, 0);
    { float cx = 1, cz = 1; uint32_t a, b; memcpy(&a, &cx, 4); memcpy(&b, &cz, 4); atomic_store(&oot_ring_cam, (uint64_t)b << 32 | a); }
    place("Land_HrlField_Rock_A_01", 5, 1, 0); wf(entry, E_POS, 401); wf(entry, E_POS + 8, 1);   // 400 m away
    uint64_t r9[100] = {0}; r9[0] = 0xabcd00000001ull; r9[19] = (uintptr_t)entry;
    callbacks[OBS_OOT_LIFE](r9, 2); assert(g_ring_on && r9[0] == 0xabcd00000001ull);   // no card pass yet: stays, but the slot is made (no circle, abnahme 09.12.)
    s = slot_of((uintptr_t)entry, mono_ns(), 0); assert(s && s->type == 7 && atomic_load(&g_rs[RS_NOPASS]) == 1);
    assert(atomic_load(&g_rname[2][0]) && !strcmp((const char *)(uintptr_t)atomic_load(&g_rname[2][0]), "Land_HrlField_Rock_A_01"));   // name sample
    atomic_store(&oot_ring_pass_ns, mono_ns());
    callbacks[OBS_OOT_LIFE](r9, 2); assert(r9[0] == 0xabcd00000001ull && atomic_load(&g_rs[RS_WAIT]) == 1);   // card not looked up yet: stays
    atomic_store(&s->card, 1);
    callbacks[OBS_OOT_LIFE](r9, 2); assert(r9[0] == 0xabcd00000000ull);                // hidden: the card stands
    assert(check(0x9ceec, 300) == 0);                                                    // create check: radius 0
    wf(entry, E_POS, 151);                                                               // 150 m: nearer than ring C (and B, A off)
    r9[0] = 1; callbacks[OBS_OOT_LIFE](r9, 2); assert(r9[0] == 1);
    place("Land_HrlField_ShadowBoard_A_01", 3, 1, 0); wf(entry, E_POS, 401); wf(entry, E_POS + 8, 1);
    r9[0] = 1; callbacks[OBS_OOT_LIFE](r9, 2); assert(r9[0] == 1 && atomic_load(&g_rs[RS_NOTYPE]) == 1);   // no card type: stays, counted
    assert(oot_ring_alpha(&g_ring, 300) == 0.5f && oot_ring_hide(&g_ring, 305) && !oot_ring_hide(&g_ring, 304));   // dithered band 295..305
    setenv("DM_OOT_RING_B", "1", 1); oot_ring_read(&g_ring); assert(oot_ring_alpha(&g_ring, 300) == 1 && oot_ring_alpha(&g_ring, 200) == 0.5f);   // B+C one run
    puts("t_oot_life: ok");
    return 0;
}
