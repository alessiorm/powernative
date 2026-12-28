// A render pass's renderArea bound to viewport 0 intersected with the scissor (dm/gfx/vk_android/vka_rp_area.h, DM_VK_RP_AREA=2): the reach's clamping, flipped and
// negative viewports, NaN and infinities, empty reaches, the three-quarter rule, which later draws fit the narrowed area, and which targets a submission holds at the whole
// target after two misses (vka_rpa_miss)
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include "../../gfx/vk_android/vka_rp_area.h"

static int fails;
#define CHECK(c, what) do { if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, what); } } while (0)

static vka_rpa_draw vp(float x, float y, float w, float h) {   // a viewport, the scissor left open as the games leave it
    vka_rpa_draw d = {1, {x, y, w, h}, 1, {0, 0, INT_MAX, INT_MAX}};
    return d;
}
static vka_rpa_draw sc(int32_t x, int32_t y, int32_t w, int32_t h) {   // a scissor alone (no viewport, or fragments that can spill past it)
    vka_rpa_draw d = {0, {0, 0, 0, 0}, 1, {x, y, w, h}};
    return d;
}
static int cut_is(vka_rpa_draw d, uint32_t fw, uint32_t fh, int want, uint32_t ww, uint32_t wh) {
    uint32_t aw = 7, ah = 7;
    int c = vka_rpa_cut(&d, fw, fh, &aw, &ah);
    return c == want && (!c || (aw == ww && ah == wh));
}

// vka_draw.c's g_miss with a target as a number: find, held and note as rp_miss_find, rp_miss_held and rp_miss_note do them
static struct { uint64_t k[VKA_RPA_MISS_MAX]; vka_rpa_miss m; } M;
static int m_find(uint64_t k) { for (int i = 0; i < VKA_RPA_MISS_MAX; i++) if (M.m.n[i] && M.k[i] == k) return i; return -1; }
static int m_held(uint64_t k) { return vka_rpa_miss_held(&M.m, m_find(k)); }
static void m_note(uint64_t k) { int slot = m_find(k), out = vka_rpa_miss_note(&M.m, slot); if (out >= 0 && out != slot) M.k[out] = k; }
static int m_used(void) { int u = 0; for (int i = 0; i < VKA_RPA_MISS_MAX; i++) u += M.m.n[i] != 0; return u; }

static void misses(void) {
    enum { A = 1, B, C, D, E, F, G };
    // The review's case: two misses on A, then one each on B..E. A stays held; B..E are not, until their own 2nd miss
    vka_rpa_miss_reset(&M.m);
    m_note(A); m_note(A); m_note(B); m_note(C); m_note(D); m_note(E);
    CHECK(m_held(A), "A held after misses on B..E");
    CHECK(!m_held(B) && !m_held(C) && !m_held(D) && !m_held(E), "one miss holds nothing");
    m_note(B); CHECK(m_held(B) && !m_held(C) && !m_held(D) && !m_held(E) && m_held(A), "B held from its 2nd miss");
    // Alternating targets: a round of first misses holds none, a round of second misses holds all, an unseen target is not held
    vka_rpa_miss_reset(&M.m);
    for (uint64_t k = A; k <= F; k++) m_note(k);
    { int any = 0; for (uint64_t k = A; k <= F; k++) any |= m_held(k); CHECK(!any, "alternating: none held after one round"); }
    for (uint64_t k = A; k <= F; k++) m_note(k);
    { int all = 1; for (uint64_t k = A; k <= F; k++) all &= m_held(k); CHECK(all, "alternating: all held after two rounds"); }
    CHECK(!m_held(G), "alternating: an unseen target is not held");
    // Overflow past VKA_RPA_MISS_MAX distinct single-miss targets: hold_all engages so A's 1st miss is never lost and A is held on its 2nd miss (and every target is held)
    vka_rpa_miss_reset(&M.m);
    m_note(A);
    for (uint64_t k = 100; k < 100 + VKA_RPA_MISS_MAX - 1; k++) m_note(k);
    CHECK(!M.m.hold_all && !m_held(A) && !m_held(999), "16 distinct single-miss targets fill table without hold_all");
    m_note(100 + VKA_RPA_MISS_MAX - 1);
    CHECK(M.m.hold_all && m_held(A) && m_held(999), "a 17th distinct target sets hold_all");
    m_note(A);
    CHECK(M.m.hold_all && m_held(A), "A stays held on its 2nd miss");
    // Extra misses on a held target: no overflow, no new slot, no hold_all
    vka_rpa_miss_reset(&M.m);
    for (int i = 0; i < 300; i++) m_note(A);
    CHECK(m_held(A) && M.m.n[m_find(A)] == 2 && m_used() == 1 && !M.m.hold_all, "repeated misses on A use one slot");
    // Saturation with held targets: every slot held, then another target misses: every target is held for the rest of the submission
    vka_rpa_miss_reset(&M.m);
    for (uint64_t k = 0; k < VKA_RPA_MISS_MAX; k++) { m_note(200 + k); m_note(200 + k); }
    { int all = 1; for (uint64_t k = 0; k < VKA_RPA_MISS_MAX; k++) all &= m_held(200 + k); CHECK(all && !M.m.hold_all && !m_held(999), "16 held targets"); }
    m_note(999);
    { int all = 1; for (uint64_t k = 0; k < VKA_RPA_MISS_MAX; k++) all &= m_held(200 + k); CHECK(all && M.m.hold_all && m_held(999) && m_held(1000), "a 17th: every target held"); }
    // A new submission: nothing held
    vka_rpa_miss_reset(&M.m);
    CHECK(!M.m.hold_all && !m_used() && !m_held(200) && !m_held(999) && !m_held(A), "reset holds nothing");
    m_note(A); m_note(A); m_note(B); m_note(C); m_note(D); m_note(E); vka_rpa_miss_reset(&M.m);
    CHECK(!m_held(A) && !m_held(B) && !m_held(E), "reset after the review's case");
}

int main(void) {
    // ELDEN RING's dynamic resolution: 1152x648 inside 1920x1080, whichever way the viewport is flipped
    CHECK(cut_is(vp(0, 0, 1152, 648), 1920, 1080, 1, 1152, 648), "upper-left viewport");
    CHECK(cut_is(vp(0, 648, 1152, -648), 1920, 1080, 1, 1152, 648), "flipped viewport");
    CHECK(cut_is(vp(1152, 648, -1152, -648), 1920, 1080, 1, 1152, 648), "negative width and height");
    CHECK(cut_is(vp(0.5f, 0.5f, 1151.0f, 647.0f), 1920, 1080, 1, 1152, 648), "fractions: the covering pixels");
    CHECK(cut_is(vp(-100, -100, 1252, 748), 1920, 1080, 1, 1152, 648), "a viewport past the origin is clamped");
    // The scissor narrows a full viewport; a viewport with no scissor narrows alone
    { vka_rpa_draw d = vp(0, 0, 1920, 1080); d.sc[2] = 960; d.sc[3] = 540; CHECK(cut_is(d, 1920, 1080, 1, 960, 540), "a full viewport inside a small scissor"); }
    { vka_rpa_draw d = vp(0, 0, 1152, 648); d.has_sc = 0; CHECK(cut_is(d, 1920, 1080, 1, 1152, 648), "no scissor"); }
    // Shadow atlas tiles: the area keeps its origin, so it reaches the tile's far corner
    CHECK(cut_is(vp(2048, 0, 1024, 1024), 4096, 4096, 1, 3072, 1024), "a tile right of the origin");
    CHECK(cut_is(vp(2048, 2048, 2048, 2048), 4096, 4096, 0, 0, 0), "the far tile: the whole target");
    // Three quarters of the target at most
    CHECK(cut_is(vp(0, 0, 4096, 3072), 4096, 4096, 1, 4096, 3072), "exactly three quarters");
    CHECK(cut_is(vp(0, 0, 4096, 3073), 4096, 4096, 0, 0, 0), "just over three quarters");
    CHECK(cut_is(vp(0, 0, 1920, 1080), 1920, 1080, 0, 0, 0), "a full-target viewport");
    // Nothing bounds the draw, or it reaches nothing: the whole target
    CHECK(cut_is(sc(0, 0, INT_MAX, INT_MAX), 1920, 1080, 0, 0, 0), "an open scissor alone (points, lines, mesh, GS / TES)");
    CHECK(cut_is(sc(0, 0, 1152, 648), 1920, 1080, 1, 1152, 648), "a tight scissor still bounds them");
    { vka_rpa_draw d = sc(0, 0, 0, 0); d.has_sc = 0; CHECK(cut_is(d, 1920, 1080, 0, 0, 0), "no viewport, no scissor"); }
    CHECK(cut_is(sc(10, 10, 0, 100), 1920, 1080, 0, 0, 0), "an empty scissor");
    CHECK(cut_is(sc(10, 10, -50, 100), 1920, 1080, 0, 0, 0), "a negative scissor width");
    { vka_rpa_draw d = vp(0, 0, 1152, 648); d.sc[0] = 1500; d.sc[2] = 100; d.sc[3] = 100; CHECK(cut_is(d, 1920, 1080, 0, 0, 0), "viewport and scissor apart"); }
    CHECK(cut_is(sc(INT_MAX, INT_MAX, INT_MAX, INT_MAX), 1920, 1080, 0, 0, 0), "a scissor past the target (no int overflow)");
    CHECK(cut_is(sc(INT_MIN, INT_MIN, INT_MAX, INT_MAX), 1920, 1080, 0, 0, 0), "a scissor ending at -1");
    // Zero width or height is 1 as the draw sets it
    CHECK(cut_is(vp(10, 20, 0, 0), 1920, 1080, 1, 11, 21), "a zero-size viewport covers one pixel");
    // NaN and infinities: a NaN far edge reaches nothing, an infinite one the target's edge, huge finite floats clamp before becoming integers
    CHECK(cut_is(vp(NAN, 0, 1152, 648), 1920, 1080, 0, 0, 0), "NaN x");
    CHECK(cut_is(vp(0, 0, 1152, NAN), 1920, 1080, 0, 0, 0), "NaN height");
    CHECK(cut_is(vp(0, 0, INFINITY, 648), 1920, 1080, 1, 1920, 648), "infinite width: the target's width");
    CHECK(cut_is(vp(-INFINITY, 0, INFINITY, 648), 1920, 1080, 0, 0, 0), "-inf + inf is NaN: nothing");
    CHECK(cut_is(vp(-1e30f, -1e30f, 2e30f, 2e30f), 1920, 1080, 0, 0, 0), "a huge viewport: the whole target");
    { vka_rpa_draw d = vp(0, 0, 1e30f, 1e30f); d.sc[2] = 1152; d.sc[3] = 648; CHECK(cut_is(d, 1920, 1080, 1, 1152, 648), "a huge viewport inside a scissor"); }

    // Which later draws fit a 1152x648 area of a 1920x1080 target
    { const uint32_t W = 1920, H = 1080, AW = 1152, AH = 648;
      vka_rpa_draw d = vp(100, 100, 500, 300); CHECK(vka_rpa_fits(&d, W, H, AW, AH), "inside");
      d = vp(0, 648, 1152, -648); CHECK(vka_rpa_fits(&d, W, H, AW, AH), "the same viewport, flipped");
      d = vp(0, 0, 1153, 648); CHECK(!vka_rpa_fits(&d, W, H, AW, AH), "a pixel past the right");
      d = vp(0, 0, 1152, 649); CHECK(!vka_rpa_fits(&d, W, H, AW, AH), "a pixel past the bottom");
      d = vp(0, 0, 1152.0001f, 648); CHECK(!vka_rpa_fits(&d, W, H, AW, AH), "a fraction past the edge reaches the next pixel");
      d = vp(1152, 0, 0, 648); CHECK(!vka_rpa_fits(&d, W, H, AW, AH), "a zero-width viewport at the edge reaches the next pixel");
      d = vp(0, 0, 1920, 1080); CHECK(!vka_rpa_fits(&d, W, H, AW, AH), "a full-target draw");
      d = vp(0, 0, 1920, 1080); d.sc[2] = 1152; d.sc[3] = 648; CHECK(vka_rpa_fits(&d, W, H, AW, AH), "a full viewport inside a scissor");
      d = sc(0, 0, 1000, 600); CHECK(vka_rpa_fits(&d, W, H, AW, AH), "a scissor alone inside");
      d = sc(0, 0, INT_MAX, INT_MAX); CHECK(!vka_rpa_fits(&d, W, H, AW, AH), "an open scissor alone");
      d = vp(0, 0, 1152, 648); d.sc[0] = 1500; d.sc[2] = 100; d.sc[3] = 100; CHECK(!vka_rpa_fits(&d, W, H, AW, AH), "reaching nothing: the pass ends, so the scissor is not clamped empty");
      d = sc(10, 10, 0, 100); CHECK(!vka_rpa_fits(&d, W, H, AW, AH), "an empty scissor");
      d = vp(NAN, 0, 100, 100); CHECK(!vka_rpa_fits(&d, W, H, AW, AH), "NaN");
      d = vp(0, 0, 1e30f, 100); CHECK(!vka_rpa_fits(&d, W, H, AW, AH), "a viewport running past the target"); }

    misses();

    if (!fails) printf("t_android_rp_area: ok\n");
    return fails != 0;
}
