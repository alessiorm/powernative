// Portable regression for vka_exec.c's samples-passed counting (vka_oq_count.h): the first report with no reset before it starts counting and writes 0, the base for
// later reports' end - begin. A segment's queries are modelled as the sum of their samples.
#include <stdio.h>
#include "../../gfx/vk_android/vka_oq_count.h"

static vka_oq_seg s;
static uint64_t head, pend, acc;   // the next query's number; the open segment's samples; the running count (oq_done)
static uint32_t held_draws;        // draws skipped while s.held is set (DM_VK_OQ_STOP)
static uint64_t last_q0, last_q1; static int last_fresh;
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static void draw(uint64_t n) {   // vka_oq_draw: a query only while counting and not held
    if (!s.count) return;
    if (s.held) { held_draws++; return; }
    head++; pend += n;
}
static void reset(void) { vka_oq_start(&s, head); pend = 0; held_draws = 0; }   // oq_reset (its queries are given back unread)
static void accumulate(void) {                                                  // POST_OQ_ACCUMULATE: fold completed queries into acc without a report
    int fresh = s.fresh;
    uint64_t sum = s.lost + pend; pend = 0;
    vka_oq_next(&s, head);
    vka_oq_add(&acc, fresh, sum);
}
static uint64_t report_opt(int on, int has_cb, int stop, int *counted) {        // oq_report, oq_post_count, then oq_done's record
    int kind = vka_oq_report_kind(on, has_cb, s.count);
    *counted = kind != VKA_OQ_CONST;
    if (!*counted) return 1;
    if (kind == VKA_OQ_FIRST) vka_oq_start(&s, head);
    if (s.held) { s.lost += held_draws; s.nostop = 1; s.held = 0; held_draws = 0; }
    last_fresh = s.fresh; last_q0 = s.seg0; last_q1 = head;
    uint64_t sum = s.lost + pend; pend = 0;
    vka_oq_next(&s, head);
    vka_oq_after_report(&s, kind, stop);
    return vka_oq_add(&acc, last_fresh, sum);
}
static uint64_t report(int on, int has_cb, int *counted) { return report_opt(on, has_cb, 0, counted); }
static void fresh_state(void) { s = (vka_oq_seg){0}; head = pend = 0; held_draws = 0; acc = 77; }   // (acc: a stale count the first report must not read)

int main(void) {
    int c;
    // Draws before the first report are not counted; the first report starts counting with a fresh, empty segment and writes 0
    fresh_state();
    draw(100); draw(50);
    CHECK(!s.count && head == 0);
    uint64_t r1 = report(1, 1, &c);
    CHECK(c && r1 == 0 && s.count && last_fresh && last_q0 == last_q1);
    // Later paired reports: end - begin is the samples passed between them
    draw(30); draw(12);
    uint64_t r2 = report(1, 1, &c);
    CHECK(c && !last_fresh && r2 == 42 && r2 - r1 == 42);
    draw(7);
    uint64_t r3 = report(1, 1, &c);
    CHECK(c && r3 == 49 && r3 - r2 == 7);
    // A reset clears the running count: the next report writes only what passed after it; an intermediate accumulation clears fresh so the next report adds onto it
    draw(1000);
    reset();
    CHECK(s.fresh);
    draw(5);
    accumulate();
    CHECK(!s.fresh && acc == 5);
    draw(4);
    CHECK(report(1, 1, &c) == 9 && c && !last_fresh);

    // No command buffer (a GPU hang) at the first report: the constant 1 and counting not started; the next report with one starts counting and writes 0.
    // No command buffer after counting has started: the constant 1, keeping counting active and the open segment intact.
    fresh_state();
    CHECK(report(1, 0, &c) == 1 && !c && !s.count);
    draw(9);
    CHECK(report(1, 1, &c) == 0 && c && s.count && last_fresh && last_q0 == last_q1);
    draw(3);
    uint64_t seg0_before = s.seg0;
    CHECK(report(1, 0, &c) == 1 && !c && s.count && s.seg0 == seg0_before);
    CHECK(report(1, 1, &c) == 3 && c);

    // Counting off (DM_VK_OCCLUSION=0, no query pool): the constant 1, counting not started
    fresh_state();
    CHECK(report(0, 1, &c) == 1 && !c && !s.count);

    // With DM_VK_OQ_STOP=1: the first report establishes the 0 baseline and keeps counting (disarming post-report stop),
    // so fully occluded draws between paired reports return a delta of 0 (not 1) on both the first and later pairs
    fresh_state();
    uint64_t s1 = report_opt(1, 1, 1, &c);
    CHECK(c && s1 == 0 && s.count && !s.held && s.nostop && last_fresh && last_q0 == last_q1);
    draw(0);   // fully occluded draw
    CHECK(head == 1 && held_draws == 0);
    uint64_t s2 = report_opt(1, 1, 1, &c);
    CHECK(c && s2 == 0 && s2 - s1 == 0 && !s.held && s.nostop && last_q1 - last_q0 == 1);
    draw(0);   // second pair, also fully occluded
    uint64_t s3 = report_opt(1, 1, 1, &c);
    CHECK(c && s3 == 0 && s3 - s2 == 0 && !s.held);
    draw(17);
    uint64_t s4 = report_opt(1, 1, 1, &c);
    CHECK(c && s4 == 17 && s4 - s3 == 17 && !s.held);
    // Disarm persists for the run even if a later explicit reset occurs
    reset();
    draw(0);
    CHECK(report_opt(1, 1, 1, &c) == 0 && c && !s.held && s.nostop);

    // With DM_VK_OQ_STOP=1 after an explicit reset: counting still pauses after the report until the next reset,
    // and only disarms if another report arrives with no reset between
    fresh_state();
    reset();
    draw(5);
    CHECK(report_opt(1, 1, 1, &c) == 5 && c && s.held && !s.nostop);
    draw(0);
    CHECK(held_draws == 1 && head == 1);
    reset();
    CHECK(!s.held && !s.nostop && held_draws == 0);
    draw(0);
    CHECK(report_opt(1, 1, 1, &c) == 0 && c && s.held && !s.nostop);
    draw(0);
    CHECK(report_opt(1, 1, 1, &c) == 1 && c && !s.held && s.nostop);

    printf("t_android_oq_first: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
