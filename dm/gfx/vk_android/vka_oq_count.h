// Samples-passed counting between reports (vka_exec.c "Occlusion queries": oq_reset, oq_report, oq_post_count, oq_done). Free of Vulkan, so the unit test builds it on
// any host (dm/host/tests/t_android_oq_first.c). Counting starts at the first ResetCounter(SAMPLES_PASSED) or, with none before it, at the first report, which writes 0:
// draws before it are not counted (counting does not begin at the queue's creation), and later reports with no reset between write the running count, so end - begin of
// two reports is the samples passed between them. After upstream nxnative (nvn_mtl.m, Red Dead Redemption).
#pragma once
#include <stdint.h>

// count: draws count; fresh: counting started since the last report (its count starts from 0); held: counting stopped after a report until the next reset (DM_VK_OQ_STOP);
// nostop: a report came with no reset before it, so counting keeps going after reports; lost: the segment's draws that count 1 sample each; seg0: its first query
typedef struct { int count, fresh, held, nostop; uint32_t lost; uint64_t seg0; } vka_oq_seg;

// Counting starts (a reset, or the first report with none before it): the segment starts at query head, from 0
static inline void vka_oq_start(vka_oq_seg *s, uint64_t head) { s->seg0 = head; s->count = 1; s->fresh = 1; s->held = 0; s->lost = 0; }
// A report (or an accumulation) took the segment's queries up to head: the next one adds to the running count
static inline void vka_oq_next(vka_oq_seg *s, uint64_t head) { s->seg0 = head; s->fresh = 0; s->lost = 0; }

// A samples-passed report writes the constant 1 when counting is off or there is no command buffer (a GPU hang), and then starts nothing: a later report with one
// starts counting and writes 0. Otherwise it is counted, and the first one starts counting.
enum { VKA_OQ_CONST, VKA_OQ_COUNTED, VKA_OQ_FIRST };
static inline int vka_oq_report_kind(int on, int has_cb, int count) { return !on || !has_cb ? VKA_OQ_CONST : count ? VKA_OQ_COUNTED : VKA_OQ_FIRST; }

// After a counted report: when counting started at an implicit first-report baseline (no reset before it), keep counting and disarm DM_VK_OQ_STOP so paired end - begin
// deltas read the real sample count (0 for fully occluded draws) instead of holding draws as 1 sample each; otherwise stop until the next reset when stop is enabled
static inline void vka_oq_after_report(vka_oq_seg *s, int kind, int stop) {
    if (kind == VKA_OQ_FIRST) { s->nostop = 1; s->held = 0; }
    else if (!s->nostop && stop) s->held = 1;
}

// The completion thread adds a segment's samples (its results, plus its draws counted 1) to the running count, from 0 when the segment is fresh
static inline uint64_t vka_oq_add(uint64_t *acc, int fresh, uint64_t sum) { if (fresh) *acc = 0; return *acc += sum; }
