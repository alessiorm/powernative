// NVN transform feedback on the Vulkan replay (vka_tf.c, vka_tf_spv.c). The first part is plain C with no Vulkan, so the host test
// (dm/host/tests/t_android_tf.c) runs the same code
#pragma once
#include <stddef.h>
#include <stdint.h>

// What a vertex shader's control section says it captures (dm/gfx/tools/dmsh_build.py tf_layout reads the same bytes for the Metal library): for each of the four
// feedback buffers its bytes per vertex and the outputs written there one after the other, each `comp` float components (from x on) of the generic output at Location `loc`
enum { VKA_TF_OUTS = 32 };
typedef struct { uint16_t stride[4]; uint8_t n[4], loc[4][VKA_TF_OUTS], comp[4][VKA_TF_OUTS]; } vka_tf_layout;
// A control section's layout: 1 = it captures and out says what, 0 = it captures nothing, -1 = a form this does not know. An NVN2 section's capture is read from its
// [+0xc4, +0xc8) range, which must lie within n (the section's own length)
int vka_tf_layout_read(const uint8_t *ctl, size_t n, vka_tf_layout *out);
// The vertex module w (nw words) made to capture L with VK_EXT_transform_feedback: for each captured output a new Output variable of exactly the captured components
// (a float or a vector, at a Location below max_loc the module does not use, decorated XfbBuffer / XfbStride / Offset), stored from the module's vec4 output before each
// return of its entry point (zeros where the module has no such output); the TransformFeedback capability and the Xfb execution mode. A malloc'd copy (*out_nw words),
// or NULL with the reason in err
uint32_t *vka_spv_xfb(const uint32_t *w, size_t nw, const vka_tf_layout *L, uint32_t max_loc, size_t *out_nw, char *err, size_t errn);
// The same for a geometry module: the copies stored before each OpEmitVertex of its entry function, an output captured whole decorated where it is (no copy); a stream
// emit, an emit outside the entry function, or a captured location it does not write is refused. max_total: maxGeometryTotalOutputComponents (0: not checked)
uint32_t *vka_spv_xfb_gs(const uint32_t *w, size_t nw, const vka_tf_layout *L, uint32_t max_loc, uint32_t max_total, size_t *out_nw, char *err, size_t errn);

// Geometry captures' staging and its copy back (vka_tf.c). The first capture since a Begin writes its staging from byte 0, later ones append from the GPU byte counters;
// at End / Pause a compute pass (xfb/xfb_copy.comp) copies into the game's buffer only the bytes below the counter, so no byte outside what the captures wrote is
// written. The staging stays in its slot (one per control buffer); a staging buffer replaced by a larger one is destroyed once the fence of the last submission that
// used it is done (stamped at that submission's commit); an idle slot is reused; all staging together stays within a budget
#define VKA_TF_GS_BUF_MAX ((uint64_t)32 << 20)    // the most staging one bound buffer of a geometry capture takes
#define VKA_TF_GS_BUDGET ((uint64_t)128 << 20)    // all geometry capture staging together, held and retiring: four buffers at VKA_TF_GS_BUF_MAX
#define VKA_TF_GS_IDLE 600                        // frames without a use before a slot may be given to another control buffer
// A run of a bound buffer (rel: its first byte in the bound range of size bytes; len: its bytes, 0 = not in placed guest RAM; off: its offset in its Vulkan buffer).
// 0 = it can be copied back word by word; else why not: 1 a hole, 2 a misaligned offset, 3 a run that ends inside a word
int vka_tf_gs_run_check(uint64_t rel, uint64_t len, uint64_t size, uint64_t off);
// The storage-buffer window for a run at off of len bytes: bound from off rounded down to align, *word = the run's first word in it. 0 = past max_range
int vka_tf_gs_window(uint64_t off, uint64_t len, uint64_t align, uint64_t max_range, uint64_t *bind_off, uint64_t *bind_len, uint64_t *word);
// Part i of a run of len bytes for dispatches of 64 words a group and at most max_groups groups: its first byte and bytes. 0 = no part i
int vka_tf_gs_part(uint64_t len, uint32_t max_groups, uint32_t i, uint64_t *first, uint64_t *bytes);
// The staging budget: 1 = need more bytes fit beside held (held and retiring) within budget
int vka_tf_gs_budget_ok(uint64_t held, uint64_t need, uint64_t budget);
// Fences of staging and slots: a use since the last commit is stamped with that commit's fence, never lowered (a parked submission commits more than once);
// 0 = not stamped yet, never done
uint64_t vka_tf_gs_stamp(uint64_t old, uint64_t fence);
int vka_tf_gs_done(uint64_t fence, uint64_t done);
// The fence a staging buffer replaced by a larger one is retired with: 0 (stamped at the next commit) when its slot was named since the last commit or never stamped,
// else the slot's fence
uint64_t vka_tf_gs_retire_fence(int used, uint64_t slot_fence);
// Geometry captures on: the key (xfb_gs / DM_VK_XFB_GS) and the copy pass's SPIR-V in the build (vka_xfb_copy_spv.h)
int vka_tf_gs_on(int key, int spv);
// A slot given to another control buffer when the table is full: not open, no use since the last commit, its fence done, idle at least idle frames; the least
// recently used. -1 = none
typedef struct { int open, used; uint64_t fence, last_frame; } vka_tf_gs_age;
int vka_tf_gs_evict_pick(const vka_tf_gs_age *s, int n, uint64_t done, uint64_t frame, uint64_t idle);
// The control buffer a non-indexed indirect draw is drawn by the byte count of (vka_tf_bytecount): only a draw nvnCommandBufferDrawTransformFeedback recorded (xfb, its
// record's mark: hle_nvn.c), whose arguments are its control buffer + 16. 0 for any other draw, so an ordinary indirect draw that reads the same address keeps its own arguments
static inline int vka_tf_bc_ctl(int xfb, uint64_t ind, uint64_t *ctl) { if (!xfb || ind < 16) return 0; *ctl = ind - 16; return 1; }
// What decides a DrawTransformFeedback of a control buffer a geometry slot holds (vka_tf.c gs_slot.bc, vka_tf_state, vka_tf_bytecount): ncap, the geometry captures
// since its Begin; ready, its last End / Pause had geometry captures and their copy back was made or kept; dropped, that copy back was dropped
typedef struct { int ncap, ready, dropped; } vka_tf_gs_bc;
static inline void vka_tf_gs_bc_begin(vka_tf_gs_bc *s) { s->ncap = 0; }   // Begin (not Resume: its captures go on from the Pause)
static inline void vka_tf_gs_bc_capture(vka_tf_gs_bc *s) { s->ncap++; }   // a geometry capture made into the slot
// End / Pause. copied: 1 the bytes and counters were copied into the game's buffers and the control buffer (gs_state_end), 0 that copy was dropped, -1 not tried (no
// geometry capture since the Begin, or no command buffer: the counters kept as they are)
static inline void vka_tf_gs_bc_end(vka_tf_gs_bc *s, int copied) { s->dropped = s->ncap > 0 && copied == 0; s->ready = s->ncap > 0 && !s->dropped; }
// 1 = by the slot's byte count (mask: the buffers its captures wrote); -1 = nothing (the geometry bytes were not copied back); 0 = not by the slot: its last End / Pause
// had no geometry capture since its Begin, so the draw reads its arguments from the control buffer, as for a control with no slot. That is the record a vertex capture
// reusing the control wrote (vka_tf_vs_record), the game's own, or, after a geometry End, the 0 vertices that End wrote (vka_tf_gs_args)
static inline int vka_tf_gs_bc_pick(const vka_tf_gs_bc *s, uint32_t mask) { return s->ready && mask ? 1 : s->dropped ? -1 : 0; }
// A slot whose state an End / Pause replaces (vka_tf_gs_end_slot's clear): no captures, not ready, not dropped, so its control's draw reads the record that End wrote
static inline void vka_tf_gs_bc_clear(vka_tf_gs_bc *s) { s->ncap = 0; s->ready = 0; s->dropped = 0; }
// The slot the capture in effect goes on in after a Resume of a control whose slot is k (-1 none) with ncap geometry captures since its Begin: that slot, or -1
static inline int vka_tf_gs_resume_slot(int k, int ncap) { return k >= 0 && ncap ? k : -1; }
// The slot an End / Pause ends (vka_tf.c vka_tf_state), from the capture in effect, not from the state the End's control buffer kept from an earlier capture. open: a
// Begin / Resume is in effect; paused: a Pause of it not yet ended or resumed, which keeps it in effect (vka_tf_gs_stopped); cur: the slot its geometry captures went
// into (vka_tf_gs_resume_slot after a Resume), -1 none; dst: the slot of the End's control buffer, -1 none; dst_open: that slot has captures no End / Pause has ended
// yet. Returns the slot whose captures this End copies back, kept under the End's control (-1: none). *clear: dst holds an earlier capture's state, which this End
// replaces (vka_tf_gs_bc_clear). With no capture in effect: the End's own slot only while it has captures not yet ended, else none (a second End copies nothing
// again), and nothing is cleared
static inline int vka_tf_gs_end_slot(int open, int paused, int cur, int dst, int dst_open, int *clear) {
    int on = open || paused, j = on ? cur : dst >= 0 && dst_open ? dst : -1;
    *clear = on && dst >= 0 && dst != j; return j;
}
// After an End (pause 0) / Pause (1): no Begin / Resume in effect; a Pause keeps its capture in effect (paused, its slot cur) for the End or Resume that follows
static inline void vka_tf_gs_stopped(int pause, int *open, int *paused, int *cur) { *open = 0; *paused = pause; if (!pause) *cur = -1; }
// The control record a vertex capture's End / Pause writes (nvn_feedback.h): the four byte offsets, then the arguments of the draw DrawTransformFeedback makes
// (vertices, 1 instance, first 0, base 0)
static inline void vka_tf_vs_record(const uint64_t off[4], uint32_t verts, uint32_t st[8]) {
    for (int b = 0; b < 4; b++) st[b] = (uint32_t)off[b];
    st[4] = verts; st[5] = 1; st[6] = 0; st[7] = 0;
}
// The draw arguments a geometry capture's End / Pause writes after the byte counters (control + 16): 0 vertices, 1 instance (its draw goes by the counter instead)
static inline void vka_tf_gs_args(uint32_t st[4]) { st[0] = 0; st[1] = 1; st[2] = 0; st[3] = 0; }
// The C model of xfb_copy.comp over one dispatch: words of src from byte base (len bytes) into dst, only below min(count, size) & ~3. Returns the words written
uint64_t vka_tf_gs_copy_ref(const uint32_t *src, uint32_t *dst, uint32_t count, uint32_t size, uint64_t base, uint64_t len);

#if defined(__ANDROID__)
#include "vka.h"
// The capture variant of the draw's vertex shader (or, with xfb_gs, of its geometry shader) when this draw can be captured (feedback is on in d): a shader of its own key
// whose modules carry the capture, to draw with in place of sh[vka_tf_stage()], followed by vka_tf_begin / vka_tf_end around the draw call. NULL = not captured, the
// reason logged (the caller draws as it did before)
vka_shader *vka_tf_capture(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d, const p_draw *dw, const p_draw_idx *di);
int vka_tf_stage(void);                  // the stage of the variant vka_tf_capture returned: 0 vertex, 2 geometry
void vka_tf_begin(VkCommandBuffer cb);   // inside the pass, the capture pipeline bound
void vka_tf_end(VkCommandBuffer cb);     // after the draw call
void vka_tf_flush(VkCommandBuffer cb);   // vka_rp_end, outside the pass: what the pass's draws captured is copied into the game's buffers
void vka_tf_state(const p_tf_state *s, VkCommandBuffer cb);   // vka_exec.c at OP_TF_STATE (the replayed one, not a look-ahead)
void vka_tf_prep(uint64_t key, uint32_t **w, size_t *nb);     // vka_shader.c prep_words: a capture variant's words made to capture
// A DrawTransformFeedback draw (xfb: its record's mark) whose arguments are a geometry capture's control buffer + 16: drawn here by the capture's byte count
// (vkCmdDrawIndirectByteCountEXT), around tfc's own capture when tfc. 1 = drawn, -1 = not drawn (that control's geometry copy back was dropped), 0 = drawn by the caller (no geometry capture since the Begin: its record; an
// unmarked draw always: vka_tf_bc_ctl)
int vka_tf_bytecount(VkCommandBuffer cb, int xfb, uint64_t ind, uint32_t inst, uint32_t first_inst, int tfc);
void vka_tf_commit(uint64_t fence);      // vka_exec.c sub_commit: what the submission named is stamped with its fence (the exact fence, handed over at its commit)
void vka_tf_stats(uint64_t frame);       // vka_exec.c's 300-frame stats: the geometry capture counts, when any
#endif
