// The occlusion queries (vka_oq_*, oq_*) follow Swap2-Native's: Copyright (c) 2026 Swap2-Native contributors, MIT (LICENSE).
// The command replay: hle_nvn.c records the game's NVN commands into the game's own command memory (nvn_obj.h records); a submission replays its handles here into one
// Vulkan command buffer (mtl_sub_begin → mtl_exec per handle → mtl_sub_commit), as nvn_mtl.m does into Metal. This milestone covers what a first frame needs: render targets,
// colour / depth-stencil / texture clears, buffer and texture copies, inline updates and fills, barriers, events, counters and fences. Draws and dispatches log once and are skipped
// until the shader side lands. Every transfer op is followed by a full memory barrier: correct, not fast
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_cmdhandle.h"
#include "../nvn/nvn_dirty.h"
#include "vka_hangparts.h"
#include "../nvn/nvn_mtl.h"
#include "../nvn/nvn_timestamp.h"
#include "vka_present_rot.h"
#include "vka_depthcopy_spv.h"
#include "vka_t2tpath.h"
#include "vka_qsched.h"
#include "vka_skipwarn.h"
#include "game_profile.h"
#include "vka_updepth.h"
#include <math.h>
#include <sys/prctl.h>
#include <stdlib.h>
#include <string.h>
#include "vka_tstick.h"
#include "vka_oq_count.h"

typedef struct { uint64_t serial; p_set_rt rt; int has_rt; p_scissor sc; int has_sc; int64_t copy_stride, copy_img_stride; int rc_skip; vka_dstate d; } qstate;   // what a queue keeps between submissions (d: the draw state, vka_draw.c)
static qstate S;
enum { NQS = 8 };
static qstate g_qs[NQS]; static int g_nqs;
enum { NCHUNK = 32 };
// pool: made at the slot's first use, destroyed when it is given back (slot_release); frame: the frame of its latest submission, whose number is in g_slot_seq (g_n_sub)
static struct { VkCommandPool pool; VkCommandBuffer cb; uint64_t fence, frame; VkCommandBuffer x[NCHUNK], y[NCHUNK]; VkFence vf; int vf_on; } g_slot[VKA_NSLOT];   // y: x from the second encoder's pool (g_pool2, DM_VK_ENC2; kept when the slot is given back)   // vf: set when its commit had no timeline signal (vf_on)   // x: the command buffers a submission goes on in once it hands its first part to the queue (chunk)
static unsigned g_slot_k; static uint64_t g_slot_seq[VKA_NSLOT];   // the slot of the latest submission begun (mtl_sub_begin)
static vkss g_ss; static int g_ss_init;   // the slots in use (vka_subslot.h), DM_VK_SUB_SLOTS read at the first submission
static int g_chunk_draws = -1, g_nx; static uint64_t g_chunk_d0;   // chunk(): draws a part, parts this submission, draws at its part's start
static VkCommandPool g_pool2;   // the parts the second encoder records (DM_VK_ENC2): a pool is used by one thread at a time
static VkCommandBuffer g_cb;   // the submission being recorded (NULL without a device)
#include "vka_retire.h"
static uint64_t g_cur_fence;   // the replay's reserved fence, or 0 when reserved at commit
VkCommandBuffer vka_rp_cb(void) { return g_cb; }
enum { POST_OQ_REPORT = 5, POST_OQ_DISCARD = 6, POST_OQ_ACCUMULATE = 8, POST_CLEAR_SMALL = 9, POST_RT = 10 };
typedef struct { int kind; uint32_t mode, v, type; uint64_t addr, q0, q1; } pop;   // kind 1 event, 2 counter report, 3 frame span, 4 report marker (DM_VK_RC_LOG), 7 completion time (DM_VK_TSCAL; q0: the slot + 1), 9 a small clear repeated on the CPU (DM_VK_CLEAR_SMALL: addr, q0 bytes, v the value); occlusion q0..q1 are query sequence numbers
static pop *g_post; static int g_npost, g_postcap;
static uint64_t g_frame, g_stat_ops, g_stat_draws, g_stat_skipped;
static int g_origin_ll = 1, g_queue_origin_ll = 1, g_depth_zero;
_Atomic int vka_synclog_n;   // DM_VK_SYNCLOG: lines left (mtl_wait)
#define g_synclog vka_synclog_n
static double ms_now(void) { return (now_ns() % 1000000000000ull) / 1e6; }
// Render conditions under render_cond (OP_RENDER_COND, rc_known), evaluated on the CPU at record time from the records in memory. A report reaches memory only when its
// submission completes (post_run), so the replay keeps, per report address, the latest report recorded there: its kind and the number of the submission that recorded it
// (open addressing, a power of two, grown at half full; one entry per address, so its size follows the game's distinct report addresses, not its reports). While that
// submission is being recorded or still on the GPU (rc_sub_done), a timestamp report's counter reads 0 (the time goes in the second field: Tears of the Kingdom's
// conditional clears) and a counted samples-passed report (Occlusion queries, below) is unknown; once it is done, memory holds the answer. A report the replay writes as a
// constant (another counter, or samples passed not counted: DM_VK_OCCLUSION=0, no query pool, no GPU) is unknown for as long as it is the latest at its address.
// An unknown condition keeps drawing: right for occlusion culling, which only saves work. Before 2026-11-08 only the timestamp reports of the submission being recorded
// read 0 (an earlier submission's still on the GPU read old memory) and every address a non-timestamp report had ever written read unknown for good; before that a pair of
// samples-passed reports both read the constant 1 and a RENDER_IF_NOT_EQUAL block on an occlusion query was skipped, and a table of 64 timestamp reports dropped the rest
// (nvn_mtl.m: Splatoon Raiders' 285 ink queries came before its conditional clears, and the clears wiped the lit scene)
enum { RCK_TS = 1, RCK_CONST = 2, RCK_OQ = 3 };   // a timestamp report; a counter written as a constant; a counted samples-passed report
typedef struct { uint64_t addr, sub; uint32_t kind, oq_old; } rc_ent;   // oq_old: an earlier counted samples-passed report here was done, memory holds a GPU count (DM_VK_OCC_REUSE)
static int rc_sub_done(uint64_t s);
enum { RCM_MAX = 1u << 20 };   // addresses kept at most (24 MB): a condition on a report at an address past it reads memory
static rc_ent *g_rcm; static uint32_t g_rcm_cap, g_rcm_n;
static uint64_t g_n_sub;   // (the submission count, below)
static int g_rc_rec;       // a submission (number g_n_sub) is being recorded: mtl_sub_begin to its commit
enum { RC_SUBF_CAP = 4096, RC_SUBF_MASK = RC_SUBF_CAP - 1 };
static _Atomic uint64_t g_rc_rec_sub;   // signal-safe: g_n_sub while being recorded, 0 once g_rc_subf holds its fence
static struct { _Atomic uint64_t sub, fence; } g_rc_subf[RC_SUBF_CAP];   // the fences of the latest submissions by number (sub_commit; signal-safe)
static rc_ent *rcm_find(uint64_t a) {
    if (!g_rcm_cap || !a) return NULL;
    for (uint32_t i = (uint32_t)(a >> 4) & (g_rcm_cap - 1);; i = (i + 1) & (g_rcm_cap - 1)) { if (g_rcm[i].addr == a) return &g_rcm[i]; if (!g_rcm[i].addr) return NULL; }
}
static void rc_note(uint64_t a, uint32_t kind) {   // a report recorded at a
    if (!a) return;
    rc_ent *e = rcm_find(a);
    if (!e) {
        if ((g_rcm_n + 1) * 2 > g_rcm_cap) {
            uint32_t nc = g_rcm_cap ? g_rcm_cap * 2 : 4096; rc_ent *t = nc <= 2 * RCM_MAX ? calloc(nc, sizeof *t) : NULL;
            if (!t) { VRED_ONCE("render conditions: the report table cannot grow past %u addresses: conditions on reports at new addresses read memory", g_rcm_n); return; }
            for (uint32_t k = 0; k < g_rcm_cap; k++) if (g_rcm[k].addr) { uint32_t i = (uint32_t)(g_rcm[k].addr >> 4) & (nc - 1); while (t[i].addr) i = (i + 1) & (nc - 1); t[i] = g_rcm[k]; }
            free(g_rcm); g_rcm = t; g_rcm_cap = nc;
        }
        uint32_t i = (uint32_t)(a >> 4) & (g_rcm_cap - 1); while (g_rcm[i].addr) i = (i + 1) & (g_rcm_cap - 1);
        e = &g_rcm[i]; e->addr = a; g_rcm_n++;
    }
    e->oq_old = kind == RCK_OQ && e->kind == RCK_OQ && (e->oq_old || rc_sub_done(e->sub));
    e->sub = g_n_sub; e->kind = kind;
}
// The fences of the latest submissions that copy a linear texture back into its storage (DM_NVN_EARLY_WB: nvn_sync_wait); one writer, sub_commit
static _Atomic uint64_t g_wbf_ring[16]; static _Atomic unsigned g_wbf_n;
static void wbf_note(uint64_t fence) { unsigned n = atomic_load_explicit(&g_wbf_n, memory_order_relaxed); atomic_store_explicit(&g_wbf_ring[n % 16], fence, memory_order_relaxed); atomic_store_explicit(&g_wbf_n, n + 1, memory_order_release); }
uint64_t vka_wb_fence_in(uint64_t lo, uint64_t hi) {   // the latest copy-back fence in (lo, hi], 0: none
    uint64_t best = 0; for (int i = 0; i < 16; i++) { uint64_t f = atomic_load_explicit(&g_wbf_ring[i], memory_order_acquire); if (f > lo && f <= hi && f > best) best = f; }
    return best;
}
uint64_t vka_sub_fence(uint64_t s) {   // submission s's fence, NVN_FENCE_PENDING while recording, 0 if 4096+ old (DM_NVN_WB; signal-safe)
    if (!s) return 0;
    unsigned k = (unsigned)(s & RC_SUBF_MASK);
    if (atomic_load_explicit(&g_rc_subf[k].sub, memory_order_acquire) == s)
        return atomic_load_explicit(&g_rc_subf[k].fence, memory_order_relaxed);
    if (atomic_load_explicit(&g_rc_rec_sub, memory_order_acquire) == s) return NVN_FENCE_PENDING;
    // Re-check g_rc_subf after g_rc_rec_sub in case sub_commit published sub and cleared g_rc_rec_sub between the two loads
    if (atomic_load_explicit(&g_rc_subf[k].sub, memory_order_acquire) == s)
        return atomic_load_explicit(&g_rc_subf[k].fence, memory_order_relaxed);
    return 0;
}
static int rc_sub_done(uint64_t s) {   // submission s has completed (its reports are in memory)
    if (g_rc_rec && s == g_n_sub) return 0;
    unsigned k = (unsigned)(s & RC_SUBF_MASK);
    if (atomic_load_explicit(&g_rc_subf[k].sub, memory_order_acquire) == s)
        return atomic_load_explicit(&g_rc_subf[k].fence, memory_order_relaxed) <= vka_done();
    return 1;   // 4096 or more submissions old: done (mtl_sub_begin waits for a slot's fence before reusing it, at most VKA_NSLOT are in flight)
}
static int g_rcl = -1; static _Atomic uint64_t g_rc_done;   // DM_VK_RC_LOG lines left (rcl_op); the latest submission whose reports post_run has written

int vka_origin_ll(void) { return __atomic_load_n(&g_origin_ll, __ATOMIC_RELAXED); }
int vka_queue_origin_ll(void) { return g_queue_origin_ll; }
int vka_depth_zero(void) { return g_depth_zero; }
void mtl_set_origin_lower_left(int on) { if (__atomic_exchange_n(&g_origin_ll, on != 0, __ATOMIC_RELAXED) != (on != 0)) VLOG("window origin: %s", on ? "lower left (the present flips the picture)" : "upper left"); }
void vka_rp_set_queue_origin(int on) { g_queue_origin_ll = on != 0; }
void mtl_set_depth_zero(int on) { g_depth_zero = on != 0; }
static void oq_stats(char *b, size_t n, double frames);   // (Occlusion queries)
// Replay statistics every 300 frames (DM_VK_STATS=0: none): what a frame costs the GPU in passes and barriers (each pass loads and stores its attachments on a tiler), and the
// CPU per draw (recording: mtl_sub_begin to vkEndCommandBuffer)
extern uint64_t vka_n_rp, vka_n_bar, vka_n_sbar; static uint64_t g_n_ub, g_n_sub, g_rec_ns, g_n_pclear, g_n_chunks;
static _Atomic uint64_t g_fstart[64], g_fstart_f[64];   // when the replay began recording each frame's first submission (its number mod 64): the adaptive floor's spans
static uint64_t g_job_frame; static int g_job_frame_set;   // the frame of the submission the worker replays (vka_exec_sub_frame)
void vka_exec_sub_frame(uint64_t f) { g_job_frame = f; g_job_frame_set = 1; }
uint64_t vka_frame_start_ns(uint64_t f) { unsigned k = f % 64; return atomic_load(&g_fstart_f[k]) == f ? atomic_load(&g_fstart[k]) : 0; }   // now_ns; 0 = not known (vka_perf.c)
// The skipped-work warning (vka_skipwarn.h, DM_VK_SKIP_WARN): once per run, when the replay skipped over the threshold's share of the draws and dispatches in two windows of
// VKS_WINDOW frames in a row for causes of the device (refused pipelines and shaders, a missing feature) or shaders missing from the pack, the [RED] line below and
// nxhost_skip_status (the launcher's notice). Its advice follows the largest cause
static vkskip g_skipw; static _Atomic int g_skipw_pct;
extern void vka_draw_skips(uint64_t dev[VKS_N], uint64_t *work, uint64_t *other);
static void skipwarn_frame(uint64_t f) {
    static int th = -1; if (th < 0) th = VKA_ENV("DM_VK_SKIP_WARN", VKS_DEFAULT_PCT);
    if (th <= 0 || g_skipw.fired) return;
    uint64_t dev[VKS_N], work, other; vka_draw_skips(dev, &work, &other);
    if (!vkskip_step(&g_skipw, f, work, dev, other, th)) return;
    // the largest cause, named first: this device has no mesh shading, or the pack lacks shaders (an incomplete dump, an older split), which no driver choice here changes
    int mesh = !strncmp(g_skipw.causes, vks_name[VKS_MESH], strlen(vks_name[VKS_MESH]));
    int missing = !strncmp(g_skipw.causes, vks_name[VKS_MISSING], strlen(vks_name[VKS_MISSING]));
    int unseen = !strncmp(g_skipw.causes, vks_name[VKS_GUESTMEM], strlen(vks_name[VKS_GUESTMEM]));   // (a driver whose placed maps fail: vka_mem.c "placed maps do not work")
    VRED("%d %% of draws skipped over the last %d frames (causes: %s): %s", g_skipw.pct, VKS_WINDOW, g_skipw.causes,
         mesh ? "this GPU has no mesh shading, so some models are missing"
              : missing ? "the pack's shader library lacks shaders the game uses: prepare the game again from a complete dump"
              : unseen ? "the GPU cannot see the game's memory (its placed memory maps failed, vka_mem.c): another GPU driver (Settings > GPU driver) may map it" : "the GPU driver may not suit this game");
    atomic_store_explicit(&g_skipw_pct, g_skipw.pct, memory_order_release);
}
// The launcher's notice (Native.skipStatus): "<percent> <causes>" once the warning fired, "" before; the buffer ends with a NUL
__attribute__((visibility("default"))) void nxhost_skip_status(char *buf, size_t n) {
    int p = atomic_load_explicit(&g_skipw_pct, memory_order_acquire);
    if (n) { if (p > 0) snprintf(buf, n, "%d %s", p, g_skipw.causes); else buf[0] = 0; }
}
// DM_VK_SYNC_DIAG=1 (live, default 0): periodic (~2 s) breakdown of all remaining GPU->CPU paths (counters, events, T2B, B2B, linear writeback)
static struct {
    _Atomic uint64_t t0;
    _Atomic uint64_t rc_sp_cnt, rc_sp_unc, rc_ts, rc_ts_top, rc_other, rc_other_hi;
    _Atomic uint32_t rc_other_mask;
    _Atomic uint64_t sig_n, sig_guest;
    _Atomic uint64_t t2b_n, t2b_bytes, t2b_guest;
    _Atomic uint64_t b2b_n, b2b_bytes, b2b_guest;
    _Atomic uint64_t wb_n, wb_bytes;
    _Atomic uint64_t post_ev, post_rc, post_oq;
} g_sdiag;
enum { SDIAG_ADDRS = 64 };
static pthread_mutex_t g_sdiag_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_sdiag_addrs[SDIAG_ADDRS];
static uint32_t g_sdiag_naddr, g_sdiag_uniq;

void vka_sync_diag_wb(uint64_t bytes) {
    if (!VKA_ENV("DM_VK_SYNC_DIAG", 0)) return;
    atomic_fetch_add_explicit(&g_sdiag.wb_n, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_sdiag.wb_bytes, bytes, memory_order_relaxed);
}
static void sdiag_signal(uint64_t val) {
    atomic_fetch_add_explicit(&g_sdiag.sig_n, 1, memory_order_relaxed);
    if (val && vka_addr(val, 4, NULL, NULL, NULL)) atomic_fetch_add_explicit(&g_sdiag.sig_guest, 1, memory_order_relaxed);
    pthread_mutex_lock(&g_sdiag_mu);
    int seen = 0;
    for (uint32_t i = 0; i < g_sdiag_naddr; i++) if (g_sdiag_addrs[i] == val) { seen = 1; break; }
    if (!seen) {
        if (g_sdiag_naddr < SDIAG_ADDRS) g_sdiag_addrs[g_sdiag_naddr++] = val;
        g_sdiag_uniq++;
    }
    pthread_mutex_unlock(&g_sdiag_mu);
}
static void sdiag_tick(uint64_t f) {
    if (!VKA_ENV("DM_VK_SYNC_DIAG", 0)) {
        if (atomic_load_explicit(&g_sdiag.t0, memory_order_relaxed)) atomic_store_explicit(&g_sdiag.t0, 0, memory_order_relaxed);
        return;
    }
    uint64_t now = now_ns(), t0 = atomic_load_explicit(&g_sdiag.t0, memory_order_relaxed);
    if (!t0) {
        atomic_store_explicit(&g_sdiag.t0, now, memory_order_relaxed);
        return;
    }
    if (now - t0 < 2000000000ull) return;
    atomic_store_explicit(&g_sdiag.t0, now, memory_order_relaxed);
    uint64_t sp_cnt = atomic_exchange_explicit(&g_sdiag.rc_sp_cnt, 0, memory_order_relaxed);
    uint64_t sp_unc = atomic_exchange_explicit(&g_sdiag.rc_sp_unc, 0, memory_order_relaxed);
    uint64_t ts = atomic_exchange_explicit(&g_sdiag.rc_ts, 0, memory_order_relaxed);
    uint64_t ts_top = atomic_exchange_explicit(&g_sdiag.rc_ts_top, 0, memory_order_relaxed);
    uint64_t rc_oth = atomic_exchange_explicit(&g_sdiag.rc_other, 0, memory_order_relaxed);
    uint64_t rc_ohi = atomic_exchange_explicit(&g_sdiag.rc_other_hi, 0, memory_order_relaxed);
    uint32_t rc_omask = atomic_exchange_explicit(&g_sdiag.rc_other_mask, 0, memory_order_relaxed);
    uint64_t sig_n = atomic_exchange_explicit(&g_sdiag.sig_n, 0, memory_order_relaxed);
    uint64_t sig_g = atomic_exchange_explicit(&g_sdiag.sig_guest, 0, memory_order_relaxed);
    uint64_t t2b_n = atomic_exchange_explicit(&g_sdiag.t2b_n, 0, memory_order_relaxed);
    uint64_t t2b_b = atomic_exchange_explicit(&g_sdiag.t2b_bytes, 0, memory_order_relaxed);
    uint64_t t2b_g = atomic_exchange_explicit(&g_sdiag.t2b_guest, 0, memory_order_relaxed);
    uint64_t b2b_n = atomic_exchange_explicit(&g_sdiag.b2b_n, 0, memory_order_relaxed);
    uint64_t b2b_b = atomic_exchange_explicit(&g_sdiag.b2b_bytes, 0, memory_order_relaxed);
    uint64_t b2b_g = atomic_exchange_explicit(&g_sdiag.b2b_guest, 0, memory_order_relaxed);
    uint64_t wb_n = atomic_exchange_explicit(&g_sdiag.wb_n, 0, memory_order_relaxed);
    uint64_t wb_b = atomic_exchange_explicit(&g_sdiag.wb_bytes, 0, memory_order_relaxed);
    uint64_t p_ev = atomic_exchange_explicit(&g_sdiag.post_ev, 0, memory_order_relaxed);
    uint64_t p_rc = atomic_exchange_explicit(&g_sdiag.post_rc, 0, memory_order_relaxed);
    uint64_t p_oq = atomic_exchange_explicit(&g_sdiag.post_oq, 0, memory_order_relaxed);
    uint64_t saddrs[4] = {0}; uint32_t nshow = 0, suniq = 0;
    pthread_mutex_lock(&g_sdiag_mu);
    suniq = g_sdiag_uniq;
    nshow = g_sdiag_naddr < 4 ? g_sdiag_naddr : 4;
    for (uint32_t i = 0; i < nshow; i++) saddrs[i] = g_sdiag_addrs[i];
    g_sdiag_naddr = g_sdiag_uniq = 0;
    pthread_mutex_unlock(&g_sdiag_mu);
    char abuf[128] = "none";
    if (nshow) {
        size_t o = 0;
        for (uint32_t i = 0; i < nshow && o < sizeof abuf; i++)
            o += (size_t)snprintf(abuf + o, sizeof abuf - o, "%s%#llx", i ? "," : "", (unsigned long long)saddrs[i]);
    }
    VLOG("sync_diag (%.2fs, frame %llu): rc[sp_cnt=%llu sp_unc=%llu ts=%llu ts_top=%llu other=%llu(mask=%#x hi=%llu)] "
         "sig_ev[n=%llu uniq=%u guest=%llu addrs=%s] t2b[n=%llu bytes=%llu guest=%llu] "
         "b2b[n=%llu bytes=%llu guest=%llu] tex_wb[n=%llu bytes=%llu] post[ev=%llu rc=%llu oq=%llu]",
         (now - t0) / 1e9, (unsigned long long)f,
         (unsigned long long)sp_cnt, (unsigned long long)sp_unc, (unsigned long long)ts, (unsigned long long)ts_top,
         (unsigned long long)rc_oth, rc_omask, (unsigned long long)rc_ohi,
         (unsigned long long)sig_n, suniq, (unsigned long long)sig_g, abuf,
         (unsigned long long)t2b_n, (unsigned long long)t2b_b, (unsigned long long)t2b_g,
         (unsigned long long)b2b_n, (unsigned long long)b2b_b, (unsigned long long)b2b_g,
         (unsigned long long)wb_n, (unsigned long long)wb_b,
         (unsigned long long)p_ev, (unsigned long long)p_rc, (unsigned long long)p_oq);
}
void mtl_set_frame(uint64_t f) {
    __atomic_store_n(&g_frame, f, __ATOMIC_RELAXED); vka_ctl_frame(f);
    if (atomic_load_explicit(&vka_abc_live, memory_order_relaxed)) vka_tex_abc_frame();   // DM_VK_ASYNC_BC: swap only here
    sdiag_tick(f);
    { if (atomic_load_explicit(&vka_synclog_n, memory_order_relaxed) > 0) VLOG("sync frame %llu begins at %.2f ms", (unsigned long long)f, (now_ns() % 1000000000000ull) / 1e6); }
    skipwarn_frame(f); vka_tbuf_frame(f);
    { static int last; int v = VKA_ENV("DM_VK_QS_TRACE_DUMP", 0); if (v && v != last) vka_qtrace_dump(0); last = v; }   // diagnostic: the GPU-wait trace now, once per new value
    static uint64_t f0, d0, rp0, b0, sb0, ub0, s0, r0, o0, pc0, ch0;
    int on = VKA_ENV("DM_VK_STATS", 1) != 0;
    if (on && f - f0 >= 300) {
        double n = (double)(f - f0);
        if (f0) VLOG("replay up to frame %llu: per frame %.0f draws, %.0f render passes, %.0f clears / copies (%.0f in a pass), %.0f full and %.0f scoped barriers, %.0f inline uniform updates, %.1f submissions (%.1f parts); recording %.2f ms a frame (%.2f us a draw)",
                     (unsigned long long)f, (g_stat_draws - d0) / n, (vka_n_rp - rp0) / n, (g_stat_ops - o0) / n, (g_n_pclear - pc0) / n, (vka_n_bar - b0) / n, (vka_n_sbar - sb0) / n, (g_n_ub - ub0) / n, (g_n_sub - s0) / n, (g_n_sub - s0 + g_n_chunks - ch0) / n, (g_rec_ns - r0) / n / 1e6,
                     g_stat_draws > d0 ? (g_rec_ns - r0) / 1e3 / (double)(g_stat_draws - d0) : 0.0);
        { char pb[1600]; void vka_draw_prof(char *b, size_t n, double draws); vka_draw_prof(pb, sizeof pb, (double)(g_stat_draws - d0)); if (pb[0]) VLOG("draw path per draw (us): %s", pb);
          vka_enc_stats(pb, sizeof pb, n); if (pb[0]) VLOG("%s", pb);
          { void vka_mem_lc_stats(char *o, size_t n, double frames); vka_mem_lc_stats(pb, sizeof pb, n); if (pb[0]) VLOG("%s", pb); }
          vka_floor_stats(pb, sizeof pb); if (pb[0]) VLOG("%s", pb);
          vka_rp_bar_stats(pb, sizeof pb, n); if (pb[0]) VLOG("%s", pb);
          vka_gbar_stats(pb, sizeof pb, n); if (pb[0]) VLOG("%s", pb);
          oq_stats(pb, sizeof pb, n); if (pb[0]) VLOG("%s", pb);
          vka_tf_stats(f);   // geometry transform feedback captures (vka_tf.c): a line only when there were any
          { void vka_vrs_stats(char *b, size_t n, double frames); vka_vrs_stats(pb, sizeof pb, n); if (pb[0]) VLOG("%s", pb); }
          { void vka_rp_area_stats(char *b, size_t n, double frames); vka_rp_area_stats(pb, sizeof pb, n); if (pb[0]) VLOG("%s", pb); }
          { void vka_drv_memo_stats(char *b, size_t n); vka_drv_memo_stats(pb, sizeof pb); if (pb[0]) VLOG("%s", pb); }
          vka_memu_stats(pb, sizeof pb); if (pb[0]) VLOG("%s", pb);
          { void vka_memu_stop_stats(char *b, size_t n, double frames); vka_memu_stop_stats(pb, sizeof pb, n); if (pb[0]) VLOG("%s", pb); } }
        { static uint64_t fc; if (f - fc >= 1800) { vka_disp_census(f); fc = f; } }   // (every 1,800 frames)
        vka_dobj_census(f);   // DM_VK_DISP_OBJ (its own interval)
        f0 = f; d0 = g_stat_draws; rp0 = vka_n_rp; b0 = vka_n_bar; sb0 = vka_n_sbar; ub0 = g_n_ub; s0 = g_n_sub; r0 = g_rec_ns; o0 = g_stat_ops; pc0 = g_n_pclear; ch0 = g_n_chunks;
    }
}
uint64_t vka_frame(void) { return __atomic_load_n(&g_frame, __ATOMIC_RELAXED); }
uint64_t vka_exec_frame(void) { return g_job_frame_set ? g_job_frame : vka_frame(); }
void vka_exec_counts(uint64_t *ops, uint64_t *subs, uint64_t *rec_ns) { *ops = g_stat_ops; *subs = g_n_sub; *rec_ns = g_rec_ns; }
void mtl_stats(uint64_t *passes, uint64_t *draws) { if (passes) *passes = g_stat_ops; if (draws) *draws = g_stat_draws; }
void mtl_prepare(void) { vka_init(); }
void mtl_sub_index(const uint64_t *h, int n) { (void)h; (void)n; }
void mtl_exec_rest(const uint64_t *handles, int n) { (void)handles; (void)n; }

void vka_rp_queue_activate(uint64_t serial) {
    if (S.serial == serial) return;
    int i = 0; while (i < g_nqs && g_qs[i].serial != S.serial) i++;
    if (S.serial) { if (i == g_nqs && g_nqs < NQS) g_nqs++; if (i < NQS) g_qs[i] = S; }
    for (i = 0; i < g_nqs; i++) if (g_qs[i].serial == serial) { S = g_qs[i]; return; }
    memset(&S, 0, sizeof S); S.serial = serial;
}
void vka_rp_queue_forget(uint64_t serial) {
    for (int i = 0; i < g_nqs; i++) if (g_qs[i].serial == serial) { g_qs[i] = g_qs[--g_nqs]; break; }
    if (S.serial == serial) memset(&S, 0, sizeof S);
}
// A finalized program leaves the bindings of every queue (upstream nxnative 1440a736, there for Metal): NVN reads a program only when it is bound, so a game may finalize one that a
// queue still has bound and reuse its memory. Fire Emblem Fortune's Weave does this when its title screen hands over to the opening demo; a binding left in place made the next draw
// read the program's stages from the reused memory. In submission order (the replay worker's job queue), so lists submitted before the finalize still draw with it
static int prog_unbind(vka_dstate *d, const prog_t *p) {
    int n = 0;
    if (d->cprog == p) d->cprog = NULL, n++;
    for (int st = 0; st < VKA_NSTAGE; st++) if (d->bst[st] == p) d->bst[st] = NULL, n++;
    if (n) d->bind_gen++;
    return n;
}
void vka_rp_prog_forget(const prog_t *p) {
    int active = prog_unbind(&S.d, p) > 0, inactive = 0;
    for (int i = 0; i < g_nqs; i++) if (g_qs[i].serial != S.serial && prog_unbind(&g_qs[i].d, p)) inactive++;
    if (active || inactive) { static unsigned n; if (!n++ || !(n & (n - 1))) VLOG("finalized program %p dropped from queue bindings (active queue %d, inactive queues %d; %u times so far)", (const void *)p, active, inactive, n); }
}

static void post(pop o) {
    if (g_npost == g_postcap) { g_postcap = g_postcap ? g_postcap * 2 : 64; g_post = realloc(g_post, (size_t)g_postcap * sizeof *g_post);
        if (!g_post) die("cannot allocate Vulkan completion records");
    }
    g_post[g_npost++] = o;
}
// DM_VK_CLEAR_SMALL=1 (live, default 0): a report reaches memory on the CPU after its submission's fence (post_run), a clear as a GPU fill in stream order, so a clear of a
// report's record recorded after the report can land first and be overwritten by it: in the same submission (NX2navi docs/maxwell.md 5, "clear_small"), and under
// DM_NVN_SYNC_EARLY across frames (the next frame's clear runs on the GPU before the completion thread writes the frame before's report). A clear of up to 256 bytes over an
// address whose latest report is not in memory yet is repeated on the CPU in this submission's completion effects, after every earlier report (post_run runs in order).
// Counted either way (the "small clears" line), the repeat only with the switch
static uint64_t g_cs_n, g_cs_hit, g_cs_t;
static void clear_small(uint64_t addr, uint64_t n, uint32_t value) {
    if (!n || n > 256 || (addr & 3)) return;
    g_cs_n++;
    int hit = 0;
    for (uint64_t a = addr & ~(uint64_t)15; a < addr + n && !hit; a += 16) { const rc_ent *e = rcm_find(a); hit = e && !rc_sub_done(e->sub); }
    if (hit) { g_cs_hit++; if (VKA_ENV("DM_VK_CLEAR_SMALL", 0)) post((pop){POST_CLEAR_SMALL, 0, value, 0, addr, n, 0}); }
    uint64_t t = now_ns(); if (!g_cs_t) g_cs_t = t;
    if (t - g_cs_t > 5000000000ull) { VLOG("small clears (DM_VK_CLEAR_SMALL=%d): %llu in 5 s, %llu over a report not yet in memory", VKA_ENV("DM_VK_CLEAR_SMALL", 0), (unsigned long long)g_cs_n, (unsigned long long)g_cs_hit); g_cs_n = g_cs_hit = 0; g_cs_t = t; }
}

// ---------- Occlusion queries (NVN_COUNTER_TYPE_SAMPLES_PASSED) ----------
// NVN's samples-passed counter is cumulative: ResetCounter(SAMPLES_PASSED) zeroes it, every draw after it adds the samples that pass the depth and stencil tests, and
// ReportCounter(SAMPLES_PASSED) writes the count at that point ({count, ticks}) once the GPU gets there; two reports with no reset between keep counting (the second holds the
// first's samples too). Clears add nothing. nvn_mtl.m counts them through visibility result buffers. On Vulkan a query cannot outlive its render pass, so once counting starts (at the first reset or report), the
// first draw of a pass begins an occlusion query (PRECISE when the device has occlusionQueryPrecise, which vka_dev.c enables with its other features), recorded through the
// encoder in order with the draws; it ends at the pass end (vka_rp_end), before a clear inside the pass, at a report and at a reset. The queries since the last report (or
// reset) are the next report's segment. The completion thread adds its results to the running count (from 0 after a reset), writes it to guest memory with the completion
// time, and returns the queries to the ring (hostQueryReset). Long stretches without a report accumulate completed batches at submission fences so the ring stays reusable.
// Nothing waits for the GPU: a result not available after its fence counts 1 sample, and so does a draw made while counting that got no query (the ring was full) or that
// the replay skipped (no pipeline, no shader, DrawTexture, a GPU hang): what is not known reads as visible. A draw skipped by a render condition counts nothing, as on the
// GPU. The queries are a ring of OQ_N by sequence number: the replay thread takes them in order and the completion thread gives them back in the same order. One count serves
// every queue, as on Metal. Until 2026-11-08 every samples-passed report wrote a constant 1; DM_VK_OCCLUSION=0 (read once, at the first samples-passed reset or report)
// still does. Counting starts at the first reset or, with none before it, at the first report (which writes 0): the GPU's counter runs from the queue's creation, so a game
// that never resets it reads end - begin of two reports around each query (upstream nxnative, nvn_mtl.m, Red Dead Redemption; here a report before any reset wrote 1, so every such query read 0,
// hidden). After Swap2-Native's design and code (vka_oq_*, compile-checked there only; see the file header).
// Costs: a query pool of OQ_N (a few hundred KB of driver memory), 16 more bytes per posted report, one vkGetQueryPoolResults per counted report on the completion thread.
// The replay statistics (DM_VK_STATS) print "occlusion queries per frame: ..."
enum { OQ_N = 16384, OQ_RB = 256 };   // queries in the ring; results read at a time
static struct { VkQueryPool pool; int precise; PFN_vkCmdBeginQuery begin; PFN_vkCmdEndQuery end; PFN_vkResetQueryPool hreset; PFN_vkGetQueryPoolResults get; } OQ;
static _Atomic int g_oq = -1;                   // 1 counted; 0 the constant 1 (DM_VK_OCCLUSION=0, no device, no host query reset or no pool); -1 not decided yet
static int g_oq_paused;                         // DM_VK_OCC_PAUSE at the last reset: reports write the constant
static vka_oq_seg g_oqc;                        // counting and the segment since the last report (vka_oq_count.h; lost: no query, or skipped by the replay)
static int g_oq_open;                           // a query is active in the open pass
static uint64_t g_oq_head;                      // the next query's sequence number
static _Atomic uint64_t g_oq_ready;             // queries below it are reset and may begin (the completion thread moves it on)
static uint64_t g_oq_acc; static pthread_mutex_t g_oq_mu = PTHREAD_MUTEX_INITIALIZER;   // the running count (post_run; vka_fence_cpu may run a submission's effects on another thread)
static uint64_t g_oqs_reset, g_oqs_rep, g_oqs_const, g_oqs_q, g_oqs_full, g_oqs_skip, g_oqs_fly; static _Atomic uint64_t g_oqs_unav, g_oqs_zero;   // statistics (oq_stats)
#ifndef DM_GAME_OCCLUSION_STOP
#define DM_GAME_OCCLUSION_STOP 0   // (a game_profile.h made before the key)
#endif
// Counting stops at a report until the next reset (the profile's occlusion_stop, Orbitals; DM_VK_OQ_STOP overrides, live): a game that resets before each queried group of draws and reports after it (Orbitals,
// Ocarina of Time) never reads what the draws between a report and the next reset add, yet every pass among them began a query (Orbitals: ~240 a frame, the rest of the frame
// after its occlusion pass). While held, the draws are only counted; a report that comes before a reset (a game that reads a running count) counts them 1 sample each, as
// visible, and from then on counting goes on after a report, as before 2026-11-16. After nxnative 0de2ac2e (Metal), which looks ahead in the submission for a later report
static uint32_t g_oq_held_draws; static uint64_t g_oqs_held, g_oqs_heldlost;
static int oq_on(void) {
    int cur = atomic_load_explicit(&g_oq, memory_order_acquire);
    if (cur >= 0) return cur;
    int val = 0;
    if (!vka_ok()) { VRED("occlusion queries: no device: every samples-passed report writes 1"); atomic_store_explicit(&g_oq, 0, memory_order_release); return 0; }
    // Off by default on Imagination's driver: each submission with queries makes it kick an empty tile render and a compute job per query batch (simpleperf, Pixel 10 Pro XL:
    // 37 % of the replay thread in vkQueueSubmit). Donkey Kong Bananza 13 -> 22 fps, GPU 65 -> 26 ms a frame; off is the behaviour before 2026-11-08
    if (!VKA_ENV("DM_VK_OCCLUSION", V.driver_id != VK_DRIVER_ID_IMAGINATION_PROPRIETARY)) { VLOG("occlusion queries: off (DM_VK_OCCLUSION=0, default on PowerVR): every samples-passed report writes 1"); atomic_store_explicit(&g_oq, 0, memory_order_release); return 0; }
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f12};
    vk.vkGetPhysicalDeviceFeatures2(V.pd, &f2);   // (the device was made with every feature it has: vka_dev.c)
    OQ.hreset = (PFN_vkResetQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkResetQueryPool"); OQ.get = (PFN_vkGetQueryPoolResults)vk.vkGetDeviceProcAddr(V.dev, "vkGetQueryPoolResults");
    PFN_vkCreateQueryPool create = (PFN_vkCreateQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCreateQueryPool");
    if (!f12.hostQueryReset || !OQ.hreset) { VRED("occlusion queries: the device has no host query reset: every samples-passed report writes 1"); atomic_store_explicit(&g_oq, 0, memory_order_release); return 0; }
    OQ.precise = f2.features.occlusionQueryPrecise != 0;
    VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_OCCLUSION, .queryCount = OQ_N};
    VkResult r = create && vk.vkCmdBeginQuery && vk.vkCmdEndQuery && OQ.get ? create(V.dev, &ci, NULL, &OQ.pool) : VK_ERROR_FEATURE_NOT_PRESENT;
    if (r) { OQ.pool = VK_NULL_HANDLE; VRED("occlusion queries: no query pool (%d): every samples-passed report writes 1", r); atomic_store_explicit(&g_oq, 0, memory_order_release); return 0; }
    OQ.hreset(V.dev, OQ.pool, 0, OQ_N); atomic_store(&g_oq_ready, OQ_N);
    VLOG("occlusion queries: counted on the GPU (%s; a ring of %d; DM_VK_OCCLUSION=0: the constant 1)", OQ.precise ? "precise counts" : "not precise: a nonzero count for any sample", OQ_N);
    val = 1;
    atomic_store_explicit(&g_oq, val, memory_order_release);
    return val;
}
// DM_VK_OQ_CONST=<n> (live, default 1 = as before): the count an uncounted samples-passed report writes (DM_VK_OCCLUSION=0, default on PowerVR). Ocarina (agl) reads such a
// count as how much of a light's proxy shows; 1 against a proxy of many samples says "all but hidden", so glare and lanterns hang on a threshold and flash (Kakariko/Kokiri, about
// 1880 reports a frame there against ~250 elsewhere). After NX2navi's oq_hold (tangerineturtle1/NX2navi 9d5f16bda45c, vk_oq_hold.h: a short count flickers light and glare); we
// count nothing, so a steady "visible" value is the nearest thing. Log: "occlusion queries: uncounted samples-passed reports write <n> (DM_VK_OQ_CONST)"
uint64_t vka_oq_const(void) {
    static _Atomic int last = 1; int v = VKA_ENV("DM_VK_OQ_CONST", 1);
    if (atomic_exchange_explicit(&last, v, memory_order_relaxed) != v) VLOG("occlusion queries: uncounted samples-passed reports write %u (DM_VK_OQ_CONST)", (unsigned)v);
    return (uint32_t)v;
}
int vka_oq_immediate_sync(void) {
    if (VKA_ENV("DM_VK_OQ_IMMEDIATE", 0) != 2) return 0;
    int cur = atomic_load_explicit(&g_oq, memory_order_acquire);
    if (cur >= 0) return cur == 0;
    if (!vka_ok()) return 0;
    return !VKA_ENV("DM_VK_OCCLUSION", V.driver_id != VK_DRIVER_ID_IMAGINATION_PROPRIETARY);
}
static void oq_rec(uint32_t q, uint32_t end) {
    if (end) vk.vkCmdEndQuery(g_cb, OQ.pool, q);
    else vk.vkCmdBeginQuery(g_cb, OQ.pool, q, OQ.precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
}
static void oq_close(void) { if (g_oq_open) { g_oq_open = 0; oq_rec((uint32_t)((g_oq_head - 1) % OQ_N), 1); vka_draw_run_break(); } }   // (an instanced run is not extended past the query)
void vka_oq_pass_end(void) { oq_close(); }   // vka_draw.c: the pass ends, or a clear is recorded inside it
int vka_oq_counting(void) { return g_oqc.count && !g_oqc.held; }
void vka_oq_draw(void) {   // vka_draw.c: a draw about to be recorded in the open pass; while counting, the pass's first draw (or the first after a report or a clear) begins a query
    if (!g_oqc.count || g_oq_open || !g_cb) return;
    if (g_oqc.held) { g_oq_held_draws++; g_oqs_held++; return; }   // counting stopped at a report: no query until the next reset (or a report before it)
    uint64_t ready = atomic_load_explicit(&g_oq_ready, memory_order_acquire);
    if (g_oq_head >= ready) { g_oqc.lost++; g_oqs_full++; return; }   // the ring is full: this draw counts 1
    if (g_oq_head + 1 - (ready - OQ_N) > g_oqs_fly) g_oqs_fly = g_oq_head + 1 - (ready - OQ_N);
    oq_rec((uint32_t)(g_oq_head % OQ_N), 0); g_oq_head++; g_oq_open = 1; g_oqs_q++;
}
// DM_VK_OQ_PROXY_SKIP=1 (live, default 0): with the counts off (g_oq 0: DM_VK_OCCLUSION=0, the PowerVR default) every samples-passed report writes the
// constant, so a draw between a samples-passed reset and its report that can change nothing but the count is work with no result: no fragment program,
// no depth or stencil writes, no transform feedback, no geometry or tessellation stage. Ocarina draws ~1,050 such bounding-volume tests a frame in the field
// (capture oot_feld_20261124: 1,880 reset/1 draw/report runs; half write depth, its own pre-pass, and stay). The "occlusion queries per frame" line counts them.
static int g_sp_run;                 // between a samples-passed reset and its report
static uint64_t g_oqs_proxy;         // test draws left out (DM_VK_OQ_PROXY_SKIP)
static int g_occ_reused; static uint64_t g_occ_rc, g_occ_rc_skip;   // DM_VK_OCC_REUSE: conditions answered from an earlier count, and of them the blocks skipped
// Occlusion A/B without the queries' own cost (07.12.), all live, one game session, camera still (DM_VK_OCCLUSION=1 at start):
//   DM_VK_OCC_PAUSE=1   no query begun, every samples-passed report writes the constant (as DM_VK_OCCLUSION=0)
//   DM_VK_OCC_REC=1     each condition DM_VK_OCC_REUSE answers "hidden" puts its report address in a set (REC=0 keeps the set; DM_VK_OCC_REC=2 empties it)
//   DM_VK_OCC_REPLAY=1  a condition on an address in the set skips its block, queries or not: exactly the draws the counts left out, without paying for the counts
// The stats line gives the draws a render condition skipped per frame and the pixel-shader keys that lost the most (vka_prog_key_at of the fragment program's last shader).
enum { OCC_SET = 1u << 14 };
static uint64_t g_occ_set[OCC_SET]; static uint32_t g_occ_set_n; static uint64_t g_occ_rp, g_occ_dskip;
static int occ_set_has(uint64_t a) { for (uint32_t i = (uint32_t)(a >> 4) & (OCC_SET - 1), k = 0; k < OCC_SET; k++, i = (i + 1) & (OCC_SET - 1)) { if (g_occ_set[i] == a) return 1; if (!g_occ_set[i]) return 0; } return 0; }
static void occ_set_add(uint64_t a) {
    if (!a || g_occ_set_n * 2 >= OCC_SET) return;
    uint32_t i = (uint32_t)(a >> 4) & (OCC_SET - 1); while (g_occ_set[i] && g_occ_set[i] != a) i = (i + 1) & (OCC_SET - 1);
    if (!g_occ_set[i]) { g_occ_set[i] = a; g_occ_set_n++; }
}
static struct { uint64_t key, n; } g_occ_keys[256];   // draws skipped by a render condition per pixel-shader key (open addressing; full: not counted)
static void occ_key_note(const prog_t *p) {
    uint64_t k = p && p->nstage ? vka_prog_key_at(p, p->nstage - 1) : 0;
    for (uint32_t i = (uint32_t)(k * 0x9E3779B97F4A7C15ull >> 56), m = 0; m < 256; m++, i = (i + 1) & 255) {
        if (g_occ_keys[i].key == k && g_occ_keys[i].n) { g_occ_keys[i].n++; return; }
        if (!g_occ_keys[i].n) { g_occ_keys[i].key = k; g_occ_keys[i].n = 1; return; }
    }
}
// DM_VK_OCC_REC=3 (live; needs DM_VK_OCCLUSION=1, OCC_PAUSE=0, OCC_REUSE=0): the true answer, late. Each draw in a block whose condition is still on the GPU is noted with that
// condition; once its submission is done (post_run wrote the counts) and no newer report sits at the address, a hidden block's draws go into the set by their signature
// (pixel-shader key, draw arguments, index and first vertex buffer). DM_VK_OCC_REPLAY=2 skips each draw whose signature is in the set: with the camera still, exactly the draws
// the game's own counts hid, without paying for the counts. REC=1 took REUSE's answers, which read other objects' counts at a reused address: holes in ground and Link (07.12.)
enum { OCC_PEND = 1u << 14 };
static struct { uint64_t addr, sub, sig; uint32_t mode; } g_occ_pend[OCC_PEND]; static uint32_t g_occ_ph, g_occ_pt;
static struct { uint64_t addr, sub; uint32_t mode, on; } g_occ_blk;   // the open block's pending condition (on: REC=3 notes its draws)
static uint64_t occ_sig(const vka_dstate *d, uint32_t op, const void *a, uint32_t size) {
    const prog_t *p = d->bst[1]; uint64_t h = p && p->nstage ? vka_prog_key_at(p, p->nstage - 1) : 0;
#define OCC_M(x) (h = (h ^ (uint64_t)(x)) * 0x100000001B3ull)
    if (op == OP_DRAW) { p_draw t; const p_draw *r = draw_rec(a, size, &t); OCC_M(1); OCC_M(r->prim); OCC_M(r->first); OCC_M(r->count); OCC_M(r->instances); OCC_M(r->ind); }
    else { p_draw_idx t; const p_draw_idx *r = draw_idx_rec(a, size, &t); OCC_M(2); OCC_M(r->prim); OCC_M(r->count); OCC_M(r->base_vertex); OCC_M(r->instances); OCC_M(r->ibuf); OCC_M(r->ind); }
    OCC_M(d->vbuf[0].address);
#undef OCC_M
    return h | 1;
}
static void occ_pend_drain(void) {   // (submissions finish in order: the first not done ends the walk)
    for (; g_occ_ph != g_occ_pt; g_occ_ph++) {
        uint32_t i = g_occ_ph & (OCC_PEND - 1); if (!rc_sub_done(g_occ_pend[i].sub)) return;
        uint64_t a = g_occ_pend[i].addr, x, y; const rc_ent *r0 = rcm_find(a), *r1 = rcm_find(a + 16);
        if (!r0 || r0->sub > g_occ_pend[i].sub || (r1 && r1->sub > g_occ_pend[i].sub) || !vka_addr(a, 24, NULL, NULL, NULL)) continue;   // a newer report: a later frame's count
        memcpy(&x, (const void *)(uintptr_t)a, 8); memcpy(&y, (const void *)(uintptr_t)(a + 16), 8);
        if (g_occ_pend[i].mode ? x == y : x != y) occ_set_add(g_occ_pend[i].sig);
    }
}
static int occ_draw(const vka_dstate *d, uint32_t op, const void *a, uint32_t size, int rc_skip) {   // 1: this draw is skipped (a render condition, or DM_VK_OCC_REPLAY=2)
    if (g_occ_ph != g_occ_pt) occ_pend_drain();
    int rp = VKA_ENV("DM_VK_OCC_REPLAY", 0) == 2;
    if (rc_skip || (!g_occ_blk.on && !rp)) return rc_skip;
    uint64_t s = occ_sig(d, op, a, size);
    if (g_occ_blk.on && g_occ_pt - g_occ_ph < OCC_PEND) { uint32_t i = g_occ_pt++ & (OCC_PEND - 1); g_occ_pend[i].addr = g_occ_blk.addr; g_occ_pend[i].sub = g_occ_blk.sub; g_occ_pend[i].mode = g_occ_blk.mode; g_occ_pend[i].sig = s; }
    if (rp && occ_set_has(s)) { g_occ_rp++; return 1; }
    return 0;
}
static int oq_proxy_skip(const vka_dstate *d) {
    if (!g_sp_run || atomic_load_explicit(&g_oq, memory_order_relaxed) != 0 || !VKA_ENV("DM_VK_OQ_PROXY_SKIP", 0)) return 0;
    if (d->bst[1] || d->bst[2] || d->bst[3] || d->bst[4] || d->tf_on) return 0;
    if ((d->ds.dt && d->ds.dw) || d->ds.st) return 0;
    g_oqs_proxy++; return 1;
}
static void oq_reset(void) {   // OP_RESET_COUNTER(SAMPLES_PASSED)
    g_oqs_reset++; g_sp_run = 1;
    if (!oq_on()) return;
    oq_close(); vka_draw_run_break();
    if (g_oq_head > g_oqc.seg0 && g_cb) post((pop){POST_OQ_DISCARD, 0, 0, 0, 0, g_oqc.seg0, g_oq_head});   // no report reads these queries
    vka_oq_start(&g_oqc, g_oq_head); g_oq_held_draws = 0;
    g_oq_paused = VKA_ENV("DM_VK_OCC_PAUSE", 0) != 0; if (g_oq_paused) g_oqc.count = 0;   // (paused: no query, the report writes the constant)
}
static void oq_post_count(int kind, uint64_t ad, uint32_t type) {
    post((pop){kind, (uint32_t)g_oqc.fresh, g_oqc.lost, type, ad, g_oqc.seg0, g_oq_head});
    vka_oq_next(&g_oqc, g_oq_head);
}
static int oq_report(uint64_t ad, uint32_t t) {   // OP_REPORT_COUNTER(SAMPLES_PASSED): 1 = counted (its segment goes to the completion thread), 0 = the constant 1
    g_oqs_rep++;
    // No command buffer (a GPU hang: its effects run at once on the CPU, vka_fence_cpu): the constant 1, not an empty segment's 0; the segment stays open for the next counted
    // report, and a first report starts nothing
    int kind = vka_oq_report_kind(oq_on() && !g_oq_paused, !!g_cb, g_oqc.count);
    if (kind == VKA_OQ_CONST) { g_oqs_const++; return 0; }
    if (kind == VKA_OQ_FIRST) {   // no reset before it: counting starts here and this report writes 0, the base for later reports' end - begin; draws before it are not counted
        VLOG("occlusion queries: samples passed reported with no ResetCounter before it: counting from this report");
        vka_oq_start(&g_oqc, g_oq_head);   // (no query was begun before, none is open)
    }
    if (g_oqc.held) {   // a report with no reset since the last one: the draws between were not counted (counting had stopped): 1 sample each, and it no longer stops
        g_oqc.lost += g_oq_held_draws; g_oqs_heldlost += g_oq_held_draws;
        if (!g_oqc.nostop) { g_oqc.nostop = 1; VLOG("occlusion queries: a samples-passed report came after another with no reset between: the %u draws since counted 1 sample each; "
                                                    "from now on counting goes on after a report (as with DM_VK_OQ_STOP=0)", g_oq_held_draws); }
        g_oqc.held = 0; g_oq_held_draws = 0;
    }
    // On Qualcomm 891.14, closing the depth pass after a counted query keeps Ocarina of Time's cave geometry stable.
    // Store and reload the attachments through vka_rp_end. The reported count and its completion fence still use the regular query path.
    int split = g_oq_open && vka_rp_depth(NULL, NULL) &&
                VKA_ENV("DM_VK_OQ_SPLIT_PASS", DM_GAME_OCCLUSION_SPLIT_PASS && V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY);
    // Each split stores and reloads the pass's attachments, which a tiler pays for in full: Hyrule Field reports about 1,600 times a frame.
    // The profile's occlusion_split_every (DM_VK_OQ_SPLIT_EVERY overrides, live) closes the pass at only every n-th report that would split;
    // Ocarina of Time on an Adreno 830 keeps its geometry at 4 (README, cave geometry). The count runs across passes, as measured.
    static uint32_t s_oq_since_split;
    if (split) {
        int every = VKA_ENV("DM_VK_OQ_SPLIT_EVERY", DM_GAME_OCCLUSION_SPLIT_EVERY);
        if (every > 1 && ++s_oq_since_split < (uint32_t)every) split = 0; else s_oq_since_split = 0;
    }
    oq_close(); vka_draw_run_break();   // (draws after it begin a new query; an instanced run is not extended across the report, even with no query open)
    oq_post_count(POST_OQ_REPORT, ad, t);
    vka_oq_after_report(&g_oqc, kind, VKA_ENV("DM_VK_OQ_STOP", DM_GAME_OCCLUSION_STOP) != 0);   // keep counting after an implicit baseline; else stop until reset when enabled
    if (split) vka_rp_end();
    return 1;
}
static void oq_lost(uint64_t skipped0) {   // after a draw while counting: one the replay skipped counts 1
    if (!g_oqc.count) return;
    uint64_t sk = 0; vka_draw_stats(NULL, &sk, NULL, NULL);
    if (sk > skipped0) { g_oqc.lost++; g_oqs_skip++; }
}
static void oq_done(const pop *o, uint64_t ticks) {   // post_run, after the fence of the submission that recorded o
    pthread_mutex_lock(&g_oq_mu);
    if (o->kind != POST_OQ_DISCARD) {
        uint64_t sum = o->v, r[2 * OQ_RB];   // (the draws that count 1)
        for (uint64_t q = o->q0; q < o->q1;) {
            uint32_t s = (uint32_t)(q % OQ_N), k = (uint32_t)(o->q1 - q < OQ_N - s ? o->q1 - q : OQ_N - s); if (k > OQ_RB) k = OQ_RB;
            memset(r, 0, 16 * (size_t)k);
            VkResult e = OQ.get(V.dev, OQ.pool, s, k, 16 * (size_t)k, r, 16, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);   // (no wait: VK_NOT_READY leaves the unavailable ones 0)
            for (uint32_t i = 0; i < k; i++) if (e < 0 || !r[2 * i + 1]) { sum++; atomic_fetch_add_explicit(&g_oqs_unav, 1, memory_order_relaxed); } else sum += r[2 * i];
            q += k;
        }
        vka_oq_add(&g_oq_acc, (int)o->mode, sum);
        if (o->kind == POST_OQ_REPORT) {
            if (!g_oq_acc) atomic_fetch_add_explicit(&g_oqs_zero, 1, memory_order_relaxed);
            uint64_t rec[2] = {g_oq_acc, ticks}; dm_guest_write_prepare((void *)(uintptr_t)o->addr, sizeof rec); memcpy((void *)(uintptr_t)o->addr, rec, sizeof rec);
        }
    }
    if (o->q1 > o->q0) {   // given back, in order
        for (uint64_t q = o->q0; q < o->q1;) { uint32_t s = (uint32_t)(q % OQ_N), k = (uint32_t)(o->q1 - q < OQ_N - s ? o->q1 - q : OQ_N - s); OQ.hreset(V.dev, OQ.pool, s, k); q += k; }
        atomic_store_explicit(&g_oq_ready, o->q1 + OQ_N, memory_order_release);
    }
    pthread_mutex_unlock(&g_oq_mu);
}
static void oq_stats(char *b, size_t n, double frames) {   // every 300 frames with the replay statistics (no line while the game resets and reports none)
    static uint64_t r0, p0, c0, q0, f0, s0, u0, z0, x0, o0, k0, d0, y0, h0, l0;
    uint64_t un = atomic_load(&g_oqs_unav), ze = atomic_load(&g_oqs_zero);
    b[0] = 0;
    if (frames > 0 && (g_oqs_reset != r0 || g_oqs_rep != p0)) {
        if (g_oq != 1) snprintf(b, n, "occlusion queries per frame (not counted: %s): %.1f samples-passed resets, %.1f reports, each written 1; %.1f test draws left out (DM_VK_OQ_PROXY_SKIP)", atomic_load_explicit(&g_oq, memory_order_relaxed) < 0 ? "not decided yet" : "DM_VK_OCCLUSION=0 or no query pool",
                                (g_oqs_reset - r0) / frames, (g_oqs_rep - p0) / frames, (g_oqs_proxy - x0) / frames);
        else snprintf(b, n, "occlusion queries per frame (counted, %s): %.1f samples-passed resets, %.1f reports (%.1f written 1: without the GPU; %.1f counted read 0 samples), "
                      "%.1f queries begun, %.1f draws counted 1 without a query (%.1f with the ring full, %.1f skipped by the replay), %.1f results not available after their fence (counted 1); "
                      "queries in flight up to %llu of %d; %.1f conditions answered from an earlier count, %.1f of them skipped (DM_VK_OCC_REUSE); %.1f draws not counted after a report until the next reset (DM_VK_OQ_STOP%s), %.1f of them counted 1 by a report before it",
                      OQ.precise ? "precise" : "not precise", (g_oqs_reset - r0) / frames, (g_oqs_rep - p0) / frames, (g_oqs_const - c0) / frames, (ze - z0) / frames, (g_oqs_q - q0) / frames,
                      (g_oqs_full - f0 + g_oqs_skip - s0) / frames, (g_oqs_full - f0) / frames, (g_oqs_skip - s0) / frames, (un - u0) / frames, (unsigned long long)g_oqs_fly, OQ_N, (g_occ_rc - o0) / frames, (g_occ_rc_skip - k0) / frames,
                      (g_oqs_held - h0) / frames, g_oqc.nostop ? "; off since a report came before a reset" : "", (g_oqs_heldlost - l0) / frames);
        size_t l = strlen(b);   // Occlusion A/B: the draws a condition skipped, the replayed set, the pixel shaders that lost the most draws
        l += (size_t)snprintf(b + l, l < n ? n - l : 0, "; %.1f draws skipped by a render condition, %.1f conditions skipped from the set of %u (DM_VK_OCC_REC/REPLAY), most by pixel shader:",
                              (g_occ_dskip - d0) / frames, (g_occ_rp - y0) / frames, g_occ_set_n);
        for (int t = 0; t < 8 && l < n; t++) {
            int best = -1; for (int i = 0; i < 256; i++) if (g_occ_keys[i].n && (best < 0 || g_occ_keys[i].n > g_occ_keys[best].n)) best = i;
            if (best < 0) break;
            l += (size_t)snprintf(b + l, n - l, " %016llx x%.1f", (unsigned long long)g_occ_keys[best].key, g_occ_keys[best].n / frames); g_occ_keys[best].n = 0;
        }
        memset(g_occ_keys, 0, sizeof g_occ_keys);
    }
    d0 = g_occ_dskip; y0 = g_occ_rp;
    r0 = g_oqs_reset; p0 = g_oqs_rep; c0 = g_oqs_const; q0 = g_oqs_q; f0 = g_oqs_full; s0 = g_oqs_skip; u0 = un; z0 = ze; x0 = g_oqs_proxy; o0 = g_occ_rc; k0 = g_occ_rc_skip; h0 = g_oqs_held; l0 = g_oqs_heldlost; g_oqs_fly = 0;
}
uint64_t guest_ns(void);
static _Atomic uint64_t g_cal_post[VKA_NSLOT];   // when a slot's submission had its completion processed (post_run): the tick's measure and DM_VK_TSCAL (below)
// Counter timestamps by segment (profile gpu_timestamps segment; DM_NVN_GPU_TS=segment / submission overrides it), as nvn_mtl.m's: a timestamp report also writes a GPU
// timestamp where it is recorded (TOP_OF_PIPE for TIMESTAMP_TOP, else BOTTOM_OF_PIPE), and once the submission is done each report gets the completion time less the GPU time
// from it to the submission's last report, so two reports of one submission bracket the GPU work between them (a game's dynamic resolution and frame pacing read that).
// Without it every report of a submission reads the same time (the completion)
enum { SEGQ = 128 };   // queries per submission slot
static VkQueryPool g_sqp; static int g_sq_n, g_sq_base, g_seg = -1;
static PFN_vkGetQueryPoolResults g_sq_get; static double g_sq_ns;
// Segment timestamps are read when a submission's effects run (post_run), which for a report carried to a later signal can be after its slot has been reused and its
// queries reset (the lowest free slot is taken again as soon as it is done). Each submission's use of a slot has a number of its own (g_sh_seq, never 0), and the results
// of the last SHR uses are kept by that number (sh_save, at the slot's reuse or release, once its work is done), whichever slots they were in; a report knows its use (pop.q0)
enum { SHR = 2 * VKA_NSLOT };
static uint64_t g_sh[SHR][SEGQ]; static uint32_t g_sh_use[SHR], g_sh_seq; static pthread_mutex_t g_sh_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint32_t g_slot_use[VKA_NSLOT]; static int g_slot_nq[VKA_NSLOT];
static void sh_save(unsigned slot);
static int seg_ts(void) {
    if (g_seg < 0) { const char *e = getenv("DM_NVN_GPU_TS"); g_seg = e && *e ? !strcmp(e, "segment") : DM_GAME_GPU_TS_SEGMENT;
                     VLOG("counter timestamps: %s (profile key gpu_timestamps; DM_NVN_GPU_TS=segment / submission)", g_seg ? "GPU time of their place in the submission" : "one time for the whole submission"); }
    return g_seg;
}
static int sh_find(unsigned j, unsigned idx, uint32_t use, uint64_t *out) {
    pthread_mutex_lock(&g_sh_mu);
    int hit = g_sh_use[j] == use;
    if (hit) *out = g_sh[j][idx];
    pthread_mutex_unlock(&g_sh_mu);
    return hit;
}
static uint64_t report_ns(void) {
    uint64_t g = guest_ns(); if (!g) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); g = (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
    return g;
}
static uint64_t sh_get(uint32_t qi, uint32_t use, PFN_vkGetQueryPoolResults get) {   // a report's GPU time: the slot's saved results, else its query as long as the slot has not been reused
    unsigned slot = qi / SEGQ, idx = qi % SEGQ, j = use % SHR; uint64_t t = 0;
    if (!use) return 0;   // (no use of its own: never an unused entry's)
    if (sh_find(j, idx, use, &t)) return t;
    if (atomic_load(&g_slot_use[slot]) == use && !get(V.dev, g_sqp, qi, 1, 8, &t, 8, VK_QUERY_RESULT_64_BIT) && atomic_load(&g_slot_use[slot]) == use) return t;
    return sh_find(j, idx, use, &t) ? t : 0;   // (reused before or during the read, which then fails or reads the reset query: saved by sh_save)
}
void vka_rt_report(uint32_t *words, uint64_t tag) {
    post((pop){.kind = POST_RT, .addr = (uintptr_t)words, .q0 = tag});
}

static void post_run(void *ops_, int n) {   // the completion thread, in submission order, before the fence reads as done
    pop *ops = ops_;
    for (int i = 0; i < n; i++) if (ops[i].kind < 1 || ops[i].kind > POST_RT) {   // (diagnostic: an op array that is not one, see vka_dev.c's checks of the post records)
        static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("completion effects: op %d of %d has kind %d (address %#llx): not an op array (freed or overwritten); its effects are dropped (not freed)",
                                                                   i, n, ops[i].kind, (unsigned long long)ops[i].addr);
        return;
    }
    uint64_t g = report_ns();
    uint64_t ticks = nvn_timestamp_from_ns(g);
    uint64_t gq[SEGQ], tmax = 0; int nq = 0;   // segment timestamps: each report's GPU time, the latest of them
    for (int i = 0; i < n && g_sqp; i++) if (ops[i].kind == 2 && ops[i].v) {
        uint64_t t = sh_get(ops[i].v - 1, (uint32_t)ops[i].q0, g_sq_get);
        if (!t) { ops[i].v = 0; continue; }
        if (nq < SEGQ) { gq[nq++] = t; if (t > tmax) tmax = t; } else ops[i].v = 0;
    }
    if (atomic_load_explicit(&g_synclog, memory_order_relaxed) > 0) for (int i = 0; i < n; i++) if (ops[i].kind == 2 && ops[i].type == NVN_COUNTER_TYPE_TIMESTAMP) {
        VLOG("sync done: %d reports written at %.2f ms (the submission's GPU work done)", n, ms_now()); break; }
    // DM_VK_TS_LOG=<submissions>: what the game reads from its timestamp reports: per submission with reports, its completion time (ms on the guest clock, mod 100 s) and each
    // report's type, address and time relative to the completion (negative: earlier), as written into memory below
    static _Atomic int tslog = -1; int tsl = atomic_load(&tslog); if (tsl < 0) { tsl = VKA_ENV("DM_VK_TS_LOG", 0); atomic_store(&tslog, tsl); }
    if (tsl > 0) { char b[700], lb[160]; int k = 0, nt = 0, shown = 0; uint64_t first = 0, last = 0; lb[0] = 0;
        for (int i = 0, q = 0; i < n; i++) if (ops[i].kind == 2) { uint64_t tk = ticks; double gms = -1; if (ops[i].v && g_sqp && q < nq) { gms = (double)(tmax - gq[q]) * g_sq_ns / 1e6; uint64_t back = (uint64_t)((double)(tmax - gq[q]) * g_sq_ns); tk = nvn_timestamp_from_ns(g > back ? g - back : 0); } q += ops[i].v ? 1 : 0;
            if (ops[i].type != NVN_COUNTER_TYPE_TIMESTAMP && ops[i].type != NVN_COUNTER_TYPE_TIMESTAMP_TOP) continue;
            uint64_t ns = nvn_timestamp_to_ns(tk); if (!nt) first = ns; last = ns; nt++;
            char one[160]; snprintf(one, sizeof one, " [%s %#llx %+.2f%s%s slot %d gpu-%.2f]", ops[i].type == NVN_COUNTER_TYPE_TIMESTAMP_TOP ? "top" : "bot", (unsigned long long)ops[i].addr, ((double)ns - (double)nvn_timestamp_to_ns(ticks)) / 1e6, ops[i].v ? "" : " completion", "", ops[i].v ? (int)((ops[i].v - 1) / SEGQ) : -1, gms);
            if (shown < 4) { shown++; k += snprintf(b + k, sizeof b - (size_t)k, "%s", one); } snprintf(lb, sizeof lb, "%s", one); }
        if (nt && atomic_fetch_sub(&tslog, 1) > 0) VLOG("ts log: submission completes at %.2f ms, %d timestamp reports spanning %.2f ms (%s):%s ... last%s", fmod((double)g / 1e6, 100000.0), nt, (double)(last - first) / 1e6, g_sqp ? "segment" : "submission", b, lb); }
    // DM_VK_TS_GPUCLOCK=1 (live, default 0; with segment timestamps: profile gpu_timestamps segment or DM_NVN_GPU_TS=segment at start): every report rides one map of the
    // GPU clock onto the guest clock (nx2android #510 / 4b2ae4f), instead of being back-dated from its own submission's completion. The completion thread drains several
    // submissions in one burst, so the guest's difference of two reports (its frame time) came out short: an engine's dynamic resolution read a frame cheaper than it was.
    // The map is anchored again when its end leads now (the guest clock held) or trails it by over 100 ms (a counter wrap, drift); a report with no query of its own takes the
    // submission's GPU end on the same map
    static uint64_t g_tso; static int g_tso_set;   // (the completion thread only)
    int gclock = nq && VKA_ENV("DM_VK_TS_GPUCLOCK", 0);
    if (gclock) { uint64_t e = (uint64_t)((double)tmax * g_sq_ns); if (!g_tso_set || g_tso + e > g || g - (g_tso + e) > 100000000ull) { g_tso = g - e; g_tso_set = 1; } ticks = nvn_timestamp_from_ns(g_tso + e); }
    for (int i = 0, q = 0; i < n; i++) {
        if (ops[i].kind == 4) { atomic_store(&g_rc_done, ops[i].addr); continue; }   // DM_VK_RC_LOG: this submission's reports up to here are written
        if (ops[i].kind == POST_RT) {
            // A hang drains posts without waiting for the GPU. Its scratch may still be in use.
            if (vka_hung()) continue;
            const uint32_t *v = (const void *)(uintptr_t)ops[i].addr;
            if (!v[4]) { VRED_ONCE("[rt] dispatch completion marker missing"); continue; }
            static _Atomic unsigned faults, checked;
            if (v[0]) {
                if (faults++ < 8) VRED("[rt] program %llu shader fault %u at %#x, detail %#x, function %#x",
                                      (unsigned long long)ops[i].q0, v[0], v[1], v[2], v[3]);
            } else if (!checked++) VLOG("[rt] completed game dispatch without a shader fault");
            continue;
        }
        if (ops[i].kind == POST_OQ_REPORT || ops[i].kind == POST_OQ_DISCARD || ops[i].kind == POST_OQ_ACCUMULATE) { if (ops[i].kind == POST_OQ_REPORT && VKA_ENV("DM_VK_SYNC_DIAG", 0)) atomic_fetch_add_explicit(&g_sdiag.post_oq, 1, memory_order_relaxed); oq_done(&ops[i], ticks); continue; }   // a counted samples-passed report, queries given back or accumulated (Occlusion queries)
        if (ops[i].kind == POST_CLEAR_SMALL) { if (vka_addr(ops[i].addr, ops[i].q0, NULL, NULL, NULL)) for (uint64_t k = 0; k + 4 <= ops[i].q0; k += 4) *(volatile uint32_t *)(uintptr_t)(ops[i].addr + k) = ops[i].v; continue; }   // DM_VK_CLEAR_SMALL
        if (ops[i].kind == 7) { atomic_store(&g_cal_post[(ops[i].q0 - 1) % VKA_NSLOT], now_ns()); continue; }   // this slot's submission had its completion processed now
        if (ops[i].kind == 3) {   // the frame's span to here (the adaptive GPU clock floor)
            uint64_t f = ops[i].addr; unsigned k = f % 64;
            vka_floor_done(ops[i].v);
            if (atomic_load(&g_fstart_f[k]) == f) { uint64_t t0 = atomic_load(&g_fstart[k]), t1 = now_ns(); if (t1 > t0) vka_floor_span(f, t1 - t0); }
            continue;
        }
        if (ops[i].kind == 2 && ops[i].v && q < nq) {   // a segment timestamp: the completion time less the GPU time from this report to the last
            if (VKA_ENV("DM_VK_SYNC_DIAG", 0)) atomic_fetch_add_explicit(&g_sdiag.post_rc, 1, memory_order_relaxed);
            uint64_t back = (uint64_t)((double)(tmax - gq[q]) * g_sq_ns); uint64_t tk = nvn_timestamp_from_ns(gclock ? g_tso + (uint64_t)((double)gq[q] * g_sq_ns) : g > back ? g - back : 0), tt = ops[i].type; q++;
            uint64_t rec[2] = {DM_GAME_RENDER_COND ? 0 : tk, tk}; (void)tt;
            dm_guest_write_prepare((void *)(uintptr_t)ops[i].addr, sizeof rec); memcpy((void *)(uintptr_t)ops[i].addr, rec, sizeof rec); continue;
        }
        if (ops[i].kind == 1) { volatile uint32_t *v = (volatile uint32_t *)(uintptr_t)ops[i].addr; dm_guest_write_prepare((void *)v, sizeof *v); if (ops[i].mode == NVN_EVENT_SIGNAL_MODE_ADD) *v += ops[i].v; else *v = ops[i].v;
                                if (VKA_ENV("DM_VK_SYNC_DIAG", 0)) atomic_fetch_add_explicit(&g_sdiag.post_ev, 1, memory_order_relaxed);
                                vka_qtrace(QT_LAND, 0, vka_done(), 0, ops[i].mode, ops[i].v, *v, 0, v); }
        else {
            // A timestamp report's counter: the time, or 0 under render_cond (as on the GPU, nvn_mtl.m rc_value). Samples passed not counted (oq_report: DM_VK_OCCLUSION=0, no query
            // pool, no GPU): 1, so occlusion culling keeps everything visible
            if (VKA_ENV("DM_VK_SYNC_DIAG", 0)) atomic_fetch_add_explicit(&g_sdiag.post_rc, 1, memory_order_relaxed);
            uint64_t t = ops[i].type, rec[2] = {t == NVN_COUNTER_TYPE_TIMESTAMP || t == NVN_COUNTER_TYPE_TIMESTAMP_TOP ? (DM_GAME_RENDER_COND ? 0 : ticks) : t == NVN_COUNTER_TYPE_SAMPLES_PASSED ? vka_oq_const() : 0, ticks};
            dm_guest_write_prepare((void *)(uintptr_t)ops[i].addr, sizeof rec); memcpy((void *)(uintptr_t)ops[i].addr, rec, sizeof rec);
        }
    }
    free(ops);
}

// ---------- GPU time ----------
// A timestamp at the top and the bottom of each part of a submission (chunk: a submission goes to the queue in up to NCHUNK + 1 parts, two queries per part in the slot's
// range); once the slot's fence is done the parts' busy times go to the frame the submission was recorded in, which hle_nvn.c reads 8 frames later (mtl_gpu_ms: the
// [longframe] lines, the frame statistics). The queue runs one part after another, so the sum is the frame's GPU busy time. Busy is counted per part: with one pair for the
// whole submission (before 2026-11-03) the GPU's idle time between parts, while the replay thread was still recording the next one (a pipeline compiled, a texture
// deswizzled, the encoder held up), counted as GPU time, and frames stalled on the CPU looked GPU-bound in the [longframe] lines (200-980 ms "GPU" spikes with no new
// pipeline). The span (first part's top to the last part's bottom) is kept beside it: span minus busy is the time the GPU waited for the recording (vka_gpu_span_ms).
// Without timestamps on the queue the frame reads -1 (no GPU time) instead of 0
static struct { PFN_vkCreateQueryPool create; PFN_vkCmdResetQueryPool reset; PFN_vkCmdWriteTimestamp write; PFN_vkGetQueryPoolResults get; } qf;
static VkQueryPool g_qp; static int g_ts_ok = -1; static double g_ts_ns;   // nanoseconds per tick
enum { GRING = 64 };
static struct { _Atomic uint64_t frame, ns, t0, t1, span; _Atomic int pending; } g_gpu[GRING];
static uint64_t g_slot_frame[VKA_NSLOT]; static uint8_t g_slot_ts[VKA_NSLOT]; static uint32_t g_slot_parts[VKA_NSLOT]; static uint32_t g_part_seen; static uint32_t g_part_draws[VKA_NSLOT][NCHUNK + 1];   // g_part_draws: draws recorded in each part of a slot's submission (vka_hangparts.h)
enum { QPS = 2 * (NCHUNK + 1) };   // queries a slot: a top and a bottom per part
static int ts_init(void) {
    if (g_ts_ok >= 0) return g_ts_ok;
    g_ts_ok = 0;
    uint32_t nq = 0; vk.vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &nq, NULL);
    VkQueueFamilyProperties qp[16]; if (nq > 16) nq = 16; vk.vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &nq, qp);
    if (V.qf >= nq || !qp[V.qf].timestampValidBits || V.props.limits.timestampPeriod <= 0) { VRED("GPU time: the queue has no timestamps"); return 0; }
    qf.create = (PFN_vkCreateQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCreateQueryPool"); qf.reset = (PFN_vkCmdResetQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCmdResetQueryPool");
    qf.write = (PFN_vkCmdWriteTimestamp)vk.vkGetDeviceProcAddr(V.dev, "vkCmdWriteTimestamp"); qf.get = (PFN_vkGetQueryPoolResults)vk.vkGetDeviceProcAddr(V.dev, "vkGetQueryPoolResults");
    VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = VKA_NSLOT * QPS};
    if (!qf.create || !qf.reset || !qf.write || !qf.get || qf.create(V.dev, &ci, NULL, &g_qp)) { VRED("GPU time: no timestamp query pool"); return 0; }
    g_ts_ns = V.props.limits.timestampPeriod; g_ts_ok = 1;
    VLOG("GPU time: timestamps at %.2f ns a tick", g_ts_ns);
    return 1;
}
// DM_VK_TSCAL=n (diagnostic, live): for the next n submissions, the host's times for each part beside the GPU's own. A submission's GPU time is known in GPU ticks
// only; the time the game reads as a frame's GPU end is the host's, taken when the completion thread runs the submission's effects (post_run). One line gives, on
// the host clock from the first part's submit, when each part was handed to the queue and when the completion was processed, and on the GPU's clock from the first
// part's begin, when the GPU began each part and how long it ran. The host span less the GPU span is time that is not GPU time: the wait between the first submit
// and the GPU beginning it plus the wait between the GPU's end and the completion being processed (for a small submission on an idle GPU, the path's fixed
// latency). With calibrated timestamps (V.cal_ts) the two are told apart: the GPU's begin and end are put on the host clock
static _Atomic uint64_t g_cal_sub[VKA_NSLOT][NCHUNK + 1]; static uint8_t g_cal_on[VKA_NSLOT]; static uint32_t g_cal_draws[VKA_NSLOT]; static uint64_t g_cal_sig[VKA_NSLOT]; static _Atomic int g_tscal;
uint64_t vka_tls_ret(uint64_t v);   // vka_dev.c: when the signal thread's wait for that value's fence returned (0: not known, or the GPU signals the timeline)
// When the host could first read each of a submission's timestamps (the GPU wrote it: a part's begin or end), found by a thread that asks every 0.1 ms without
// waiting while the log is on. That puts the GPU's begin and end of each part on the host clock, to 0.1 ms, on a device without calibrated timestamps: it says
// on which side the time that is not GPU time lies. g_cal_arm: the slot is being watched; g_cal_prev: the values the slot's queries held after its previous use,
// which stay readable until the GPU runs this use's reset
static _Atomic uint8_t g_cal_arm[VKA_NSLOT]; static _Atomic uint64_t g_cal_seenq[VKA_NSLOT][2 * (NCHUNK + 1)]; static uint64_t g_cal_prev[VKA_NSLOT][2 * (NCHUNK + 1)];
static void *cal_poll_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-tscal");
    for (;;) {
        if (atomic_load(&g_tscal) <= 0) { struct timespec ts = {0, 5000000}; nanosleep(&ts, NULL); continue; }
        for (unsigned k = 0; k < VKA_NSLOT; k++) {
            if (!atomic_load(&g_cal_arm[k])) continue;
            uint32_t nq = 2 * g_slot_parts[k]; if (nq > 2 * (NCHUNK + 1)) nq = 2 * (NCHUNK + 1);
            for (uint32_t q = 0; q < nq; q++) { uint64_t t = 0;
                if (!atomic_load(&g_cal_seenq[k][q]) && !qf.get(V.dev, g_qp, k * 2 * (NCHUNK + 1) + q, 1, 8, &t, 8, VK_QUERY_RESULT_64_BIT) && t != g_cal_prev[k][q]) atomic_store(&g_cal_seenq[k][q], now_ns()); }
        }
        struct timespec ts = {0, 100000}; nanosleep(&ts, NULL);
    }
    return NULL;
}
static int tscal(void) {
    static int last, thr; int v = VKA_ENV("DM_VK_TSCAL", 0);
    if (v != last) { last = v; atomic_store(&g_tscal, v); if (v > 0 && !thr) { pthread_t th; thr = 1; if (!pthread_create(&th, NULL, cal_poll_main, NULL)) pthread_detach(th); } }
    return atomic_load(&g_tscal) > 0;
}
static void cal_submit(uint32_t q) {   // a part goes to the queue: q is its bottom timestamp's query (the slot's range, two a part)
    if (q == UINT32_MAX || atomic_load_explicit(&g_tscal, memory_order_relaxed) <= 0) return;
    atomic_store(&g_cal_sub[(q / (2 * (NCHUNK + 1))) % VKA_NSLOT][(q % (2 * (NCHUNK + 1))) / 2], now_ns());
}
static int cal_now(uint64_t *ticks, uint64_t *host) {   // a GPU tick and the host time it was read at (the tightest of three reads); 0: the device cannot
    static PFN_vkGetCalibratedTimestampsKHR get; static int tried;
    if (!tried) { tried = 1;
        if (V.cal_ts) { get = (PFN_vkGetCalibratedTimestampsKHR)vk.vkGetDeviceProcAddr(V.dev, "vkGetCalibratedTimestampsKHR");
                        if (!get) get = (PFN_vkGetCalibratedTimestampsKHR)vk.vkGetDeviceProcAddr(V.dev, "vkGetCalibratedTimestampsEXT"); }
        VLOG("gpu clock: the device has %s calibrated timestamps%s", get ? "" : "no", get ? "" : " (the GPU's begin and end are not put on the host clock)"); }
    if (!get) return 0;
    VkCalibratedTimestampInfoKHR ci = {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, .timeDomain = VK_TIME_DOMAIN_DEVICE_KHR}; uint64_t best = UINT64_MAX;
    for (int i = 0; i < 3; i++) {
        uint64_t dev = 0, dv = 0, n0 = now_ns(); if (get(V.dev, 1, &ci, &dev, &dv)) return 0;
        uint64_t n1 = now_ns(); if (n1 - n0 < best) { best = n1 - n0; *ticks = dev; *host = n0 + (n1 - n0) / 2; }
    }
    return 1;
}
static void cal_log(unsigned slot, uint64_t f, uint32_t np, const uint64_t *t, uint64_t busy) {
    if (atomic_fetch_sub(&g_tscal, 1) <= 0) return;
    double s0 = (double)atomic_load(&g_cal_sub[slot][0]), post = (double)atomic_load(&g_cal_post[slot]), sn = (double)atomic_load(&g_cal_sub[slot][np - 1]);
    double span = (double)(t[2 * np - 1] - t[0]) * g_ts_ns / 1e6, host = post ? (post - s0) / 1e6 : -1;
    char b[1000], c[260]; size_t l = 0; b[0] = 0; c[0] = 0;
    uint64_t fr = g_cal_sig[slot] ? vka_tls_ret(g_cal_sig[slot]) : 0, seen0 = atomic_load(&g_cal_seenq[slot][0]), seen = atomic_load(&g_cal_seenq[slot][2 * np - 1]);
    char sb[200]; sb[0] = 0;
    if (seen0 && seen) snprintf(sb, sizeof sb, "; on the host clock the GPU began %.2f ms after the first submit and its last timestamp was readable %.2f ms after it", ((double)seen0 - s0) / 1e6, ((double)seen - s0) / 1e6);
    if (fr && post) snprintf(c, sizeof c, "; its fence was seen done %.2f ms after the first submit, %.2f ms before the completion was processed", ((double)fr - s0) / 1e6, (post - (double)fr) / 1e6);
    for (uint32_t i = 0; i < np && l + 60 < sizeof b; i++) { uint64_t hb = atomic_load(&g_cal_seenq[slot][2 * i]);
        l += (size_t)snprintf(b + l, sizeof b - l, " %u:%.2f/%.2f+%.2f@%.2f", i + 1, ((double)atomic_load(&g_cal_sub[slot][i]) - s0) / 1e6, (double)(t[2 * i] - t[0]) * g_ts_ns / 1e6,
                              t[2 * i + 1] > t[2 * i] ? (double)(t[2 * i + 1] - t[2 * i]) * g_ts_ns / 1e6 : 0.0, hb ? ((double)hb - s0) / 1e6 : -1.0); }
    uint64_t ct = 0, ch = 0;
    if (cal_now(&ct, &ch)) { double beg = ((double)ch + ((double)t[0] - (double)ct) * g_ts_ns - s0) / 1e6, end = ((double)ch + ((double)t[2 * np - 1] - (double)ct) * g_ts_ns - s0) / 1e6;
                             size_t cl = strlen(c); snprintf(c + cl, sizeof c - cl, "; calibrated: the GPU began %.2f ms after the first submit and the completion was processed %.2f ms after its end", beg, host - end); }
    VLOG("gpu clock: frame %llu, %u draws, %u parts: first submit to completion processed %.2f ms, last submit to completion %.2f ms; GPU span %.2f ms, busy %.2f ms; not GPU time %.2f ms%s%s; parts submit/begin+ran@begin on the host clock:%s",
         (unsigned long long)f, g_cal_draws[slot], np, host, post ? (post - sn) / 1e6 : -1.0, span, busy * g_ts_ns / 1e6, post ? host - span : -1.0, sb, c, b);
}
// The tick's real length (vka_tstick.h): each finished submission gives its last timestamp and the host time its completion was processed (g_cal_post). Once the
// measure is in, a driver's period that is off it is replaced for every GPU time from then on (the busy times here, the segment timestamps a game reads, DM_VK_GPUPROF
// through vka_ts_tick_ns). DM_VK_TS_TICK=0 keeps the driver's period
// PowerVR line: off by default on PowerVR. Its counter does not keep pace with the host between submissions (Pixel 10 Pro XL, Ocarina of Time, 2026-11-17: measured
// 479 ns and 0.00 ns a tick against the driver's 26.04 ns; GPU busy read -1, with DM_VK_TS_TICK=0 again 44-50 ms at 18 fps, as before v0.3.40). DM_VK_TS_TICK=1 to measure
static vktk g_tk; static int g_tk_done;
double vka_ts_tick_ns(void) { return g_ts_ok > 0 ? g_ts_ns : 0; }
static uint64_t g_tk_start[VKA_NSLOT];
static void tick_sample(unsigned slot, uint64_t first_tick, uint64_t last_tick) {
    uint64_t post = atomic_load(&g_cal_post[slot]);
    if (g_tk_done || !post) return;
    static double bound;
    bound = vktk_bound(bound, g_tk_start[slot], post, last_tick - first_tick);
    double m = vktk_add(&g_tk, last_tick, post);
    if (!(m > 0)) return;
    g_tk_done = 1;
    if (!vktk_possible(bound, m)) {
        VLOG("GPU time: measured tick %.2f ns exceeds the submission time bound %.2f ns, keeping the driver period", m, bound);
        return;
    }
    double drv = V.props.limits.timestampPeriod, pick = vktk_pick(drv, m); int on = VKA_ENV("DM_VK_TS_TICK", V.driver_id != VK_DRIVER_ID_IMAGINATION_PROPRIETARY) != 0;
    if (pick == drv) { VLOG("GPU time: the timestamp tick measured against the host clock is %.2f ns, as the driver's %.2f ns", m, drv); return; }
    VLOG("GPU time: the driver reports %.2f ns a timestamp tick, but against the host clock its counter advances one tick in %.2f ns (%d windows of %.0f s): its GPU times read %.0f %% %s; %s",
         drv, m, (int)VKTK_N, VKTK_WINDOW_NS / 1e9, fabs(m / drv - 1) * 100 / (m > drv ? m / drv : 1), m > drv ? "low" : "high",
         on ? "GPU times use the measured tick from here on (DM_VK_TS_TICK=0 keeps the driver's)" : "the driver's is kept (DM_VK_TS_TICK=0)");
    if (on) { g_ts_ns = m; if (g_sqp) g_sq_ns = m; }
}
static void gpu_tag_begin(uint64_t f) {
    unsigned k = f % GRING;
    if (atomic_load(&g_gpu[k].frame) != f) { atomic_store(&g_gpu[k].frame, f); atomic_store(&g_gpu[k].ns, 0); atomic_store(&g_gpu[k].pending, 0); atomic_store(&g_gpu[k].t0, UINT64_MAX); atomic_store(&g_gpu[k].t1, 0); atomic_store(&g_gpu[k].span, 0); }
    atomic_fetch_add(&g_gpu[k].pending, 1);
}
static void gpu_slot_done(unsigned slot) {   // the slot's fence is done: its two timestamps are there
    if (!g_slot_ts[slot]) return;
    g_slot_ts[slot] = 0;
    uint32_t np = g_slot_parts[slot] ? g_slot_parts[slot] : 1; if (np > NCHUNK + 1) np = NCHUNK + 1;
    uint64_t f = g_slot_frame[slot], t[QPS]; unsigned k = f % GRING;
    int ok = !qf.get(V.dev, g_qp, slot * QPS, 2 * np, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT);
    if (atomic_load(&g_gpu[k].frame) != f) { atomic_store(&g_cal_arm[slot], 0); g_cal_on[slot] = 0; return; }
    if (ok && t[2 * np - 1] > t[0]) {
        // Busy: each part from its top (or the previous part's bottom, when the part's top was written while the previous part still ran) to its bottom
        uint64_t busy = 0, prev = 0, pmax = 0; uint32_t imax = 0;
        for (uint32_t i = 0; i < np; i++) { uint64_t a = t[2 * i] > prev ? t[2 * i] : prev, b = t[2 * i + 1]; if (b > a) { busy += b - a; if (b - a > pmax) { pmax = b - a; imax = i; } } if (b > prev) prev = b; }
        // A part's GPU time is what a driver's long-command watchdog sees (the kernel ends a submission that runs too long and the device is lost): the longest ones logged
        double pms = pmax * g_ts_ns / 1e6; static double logged = 200;
        if (pms >= logged) { logged = pms * 1.25; VLOG("GPU time: a part ran %.1f ms (part %u of %u of a submission of frame %llu; the longest so far)", pms, imax + 1, np, (unsigned long long)f); }
        if (np > 1 && VKA_ENV("DM_VK_PARTLOG", 0)) {   // each part's top and bottom from the first part's top: a gap between a bottom and the next top is the GPU waiting for that part
            char b[600]; size_t o = 0;
            for (uint32_t i = 0; i < np && o < sizeof b; i++) o += (size_t)snprintf(b + o, sizeof b - o, " %.1f-%.1f", (t[2 * i] - t[0]) * g_ts_ns / 1e6, (t[2 * i + 1] - t[0]) * g_ts_ns / 1e6);
            VLOG("GPU parts of a submission of frame %llu (ms from its first top):%s; busy %.1f", (unsigned long long)f, b, busy * g_ts_ns / 1e6);
        }
        uint64_t s0 = (uint64_t)(t[0] * g_ts_ns), s1 = (uint64_t)(t[2 * np - 1] * g_ts_ns);
        atomic_fetch_add(&g_gpu[k].ns, (uint64_t)(busy * g_ts_ns)); atomic_fetch_add(&g_gpu[k].span, s1 - s0);
        if (s0 < atomic_load(&g_gpu[k].t0)) atomic_store(&g_gpu[k].t0, s0);
        if (s1 > atomic_load(&g_gpu[k].t1)) atomic_store(&g_gpu[k].t1, s1);
        tick_sample(slot, t[0], t[2 * np - 1]);
        if (g_cal_on[slot] && atomic_load_explicit(&g_tscal, memory_order_relaxed) > 0) cal_log(slot, f, np, t, busy);
    }
    atomic_store(&g_cal_arm[slot], 0);
    if (ok) memcpy(g_cal_prev[slot], t, 2 * np * sizeof t[0]);
    g_cal_on[slot] = 0;
    atomic_fetch_sub(&g_gpu[k].pending, 1);
}
double mtl_gpu_ms(uint64_t f) {
    unsigned k = f % GRING;
    if (atomic_load(&g_gpu[k].frame) != f || atomic_load(&g_gpu[k].pending)) return -1;
    return atomic_load(&g_gpu[k].ns) / 1e6;
}
// The submissions' spans of frame f (first part's start to last part's end, summed over its submissions): above mtl_gpu_ms by the time the GPU waited for the recording; -1 = not in yet
double vka_gpu_span_ms(uint64_t f) {
    unsigned k = f % GRING;
    if (atomic_load(&g_gpu[k].frame) != f || atomic_load(&g_gpu[k].pending)) return -1;
    return atomic_load(&g_gpu[k].span) / 1e6;
}
int mtl_gpu_span(uint64_t f, uint64_t *t0, uint64_t *t1) { (void)f; if (t0) *t0 = 0; if (t1) *t1 = 0; return 0; }   // GPU ticks are not on the host clock (no calibrated timestamps yet)
// Each frame's last fence (the highest of its submissions', in the frame they were recorded in, as the GPU time above), for the layer's frame history (hle_vi.c): mtl_gpu_done is
// 1 once the timeline has reached it, with the host time it was seen reached (vka_dev.c vka_done_at: the GPU's end plus the report's latency; 0 if no longer known), 0 while it
// runs, -1 when no submission of the frame is recorded. Read at once, not when the slot is next used: g_gpu's pending count above drops only when a later submission begins,
// and a game that waits for a flip before it submits again would wait for ever. frame stores frame + 1 (0: an empty slot), published after the fence
static struct { _Atomic uint64_t frame, fence; } g_ffence[GRING];
static void frame_fence(uint64_t f, uint64_t fence) {   // the replay's commit thread
    unsigned k = f % GRING; uint64_t tag = f + 1;
    if (atomic_load_explicit(&g_ffence[k].frame, memory_order_relaxed) != tag) {
        atomic_store_explicit(&g_ffence[k].frame, 0, memory_order_release);
        atomic_store_explicit(&g_ffence[k].fence, fence, memory_order_release);
        atomic_store_explicit(&g_ffence[k].frame, tag, memory_order_release);
    } else if (fence > atomic_load_explicit(&g_ffence[k].fence, memory_order_relaxed)) atomic_store_explicit(&g_ffence[k].fence, fence, memory_order_release);
}
uint64_t vka_done_at(uint64_t fence);   // vka_dev.c
int mtl_gpu_done(uint64_t f, uint64_t *t1) {
    unsigned k = f % GRING; uint64_t tag = f + 1;
    if (atomic_load_explicit(&g_ffence[k].frame, memory_order_acquire) != tag) return -1;
    uint64_t fence = atomic_load_explicit(&g_ffence[k].fence, memory_order_acquire);
    if (atomic_load_explicit(&g_ffence[k].frame, memory_order_acquire) != tag) return -1;
    if (vka_done() < fence) return 0;
    *t1 = vka_done_at(fence); return 1;
}

void vka_perf_thread(int nice);   // vka_perf.c
// After a hang that did not lose the device: for each submission still in flight, which of its parts the GPU started and finished (the parts' timestamp queries with
// their availability), and the draws each held. The part named is where the GPU is stuck; vkGetQueryPoolResults on a lost device is not called (Turnip faulted in other
// calls on one), so this runs for the no-progress hang only. Read without a lock: the replay thread may still be recording (a diagnostic)
void vka_exec_hang_parts(void) {
    if (g_ts_ok != 1) { VLOG("GPU hang: no part timestamps on this queue, so the stuck part cannot be named"); return; }
    for (unsigned k = 0; k < VKA_NSLOT; k++) {
        if (!g_slot_ts[k]) continue;
        vkhp_in in; memset(&in, 0, sizeof in);
        in.np = g_slot_parts[k]; if (in.np > VKHP_MAX) in.np = VKHP_MAX;
        for (uint32_t i = 0; i < in.np; i++) {
            uint64_t r[2];
            for (int e = 0; e < 2; e++) {
                r[0] = r[1] = 0;
                qf.get(V.dev, g_qp, k * QPS + 2 * i + e, 1, sizeof r, r, sizeof r, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
                if (r[1]) { if (e) in.bottom[i] = 1; else in.top[i] = 1; }
            }
            in.draws[i] = g_part_draws[k][i];
        }
        char b[220]; vkhp_describe(&in, b, sizeof b);
        VRED("GPU hang: slot %u (frame %llu, fence %llu): %s", k, (unsigned long long)g_slot_frame[k], (unsigned long long)g_slot[k].fence, b);
    }
}
// What each recent submission held, by fence, for the [RED] lines of a GPU hang (vka_dev.c hang_declare): every submission from the first one not done (fence) on, with
// how long before the hang it was handed to the queue (a device loss leaves the timeline unreadable: fence is then the first after the last one published done)
enum { NHREC = 2 * VKA_NSLOT };   // (every submission in flight, plus room for submissions split across GPU waits)
static struct { uint64_t fence, frame, queue, draws, ops, skipped, t_ns, sub_ns; } g_hrec[NHREC];
static uint64_t g_sub_draws0, g_sub_ops0, g_sub_skip0, g_sub_t0;
void vka_exec_hang_report(uint64_t fence) {
    uint64_t t = now_ns();
    for (uint64_t f = fence; f < fence + NHREC; f++) {
        int i = (int)(f % NHREC); if (g_hrec[i].fence != f) continue;
        // sub_ns 0: its commit had not returned from the submit yet (the submit that failed is this one's), so nothing of it after its last part split went to the queue.
        // (Printed as "-1.00 s before" until 2026-11-10.) A submission cut at a GPU wait is entered at each of its commits: these are its latest
        char when[96];
        if (g_hrec[i].sub_ns) snprintf(when, sizeof when, "its latest commit handed to the queue %.2f s before", (t - g_hrec[i].sub_ns) / 1e9);
        else snprintf(when, sizeof when, "its latest commit is the submit that failed (not handed to the queue)");
        VRED("GPU hang: submission %llu (frame %llu, queue serial %llu): %llu draws, %llu clears / copies, %llu skipped, recorded in %.2f ms, %s",
             (unsigned long long)g_hrec[i].fence, (unsigned long long)g_hrec[i].frame, (unsigned long long)g_hrec[i].queue, (unsigned long long)g_hrec[i].draws,
             (unsigned long long)g_hrec[i].ops, (unsigned long long)g_hrec[i].skipped, g_hrec[i].t_ns / 1e6, when); }
    unsigned k = g_slot_k;
    if (g_slot_ts[k]) VRED("GPU hang: the submission being recorded (frame %llu) had handed %u parts to the queue, %u of them seen finished", (unsigned long long)g_slot_frame[k],
                           g_slot_parts[k] - 1, g_part_seen);
    vka_qtrace_dump(1);   // the scheduler's and the submissions' last events (vka_worker.c, DM_VK_QS_TRACE)
    void vka_crumbs_dump(void); vka_crumbs_dump();   // how far the GPU got (DM_VK_CRUMBS)
}

// Where a submission's recording time goes besides its draws, for the pace line (vka_exec_phases, cumulative ns): mtl_sub_begin (the slot's fence, the segment joins,
// the command buffer's reset and begin, the texture re-uploads and descriptor table updates of vka_tex_prepare: the "prepare" part, timed apart) and the commit (the pass
// end, the encoder's drain, the command buffer's end, the submit). The start's own parts are timed apart too (vka_exec_begin_parts): the wait for the command buffer
// slot's fence, which is the replay thread blocked on the GPU (every slot in use busy: the oldest one's submission not finished), not CPU work; and vka_mem_join_due (its
// queue-idle wait, vka_mem_join_stats, and the join scan and work). A player's Ocarina of Time log had "submission start" 171 ms of a 208 ms recording a frame with the
// replay thread on a core 34 ms: read as one number it looked like the joins' scan or the texture pool's work, and was the slot waits
static uint64_t g_t_begin, g_t_prep, g_t_commit, g_t_slot, g_t_join;
static _Atomic int g_rec_tid;   // the thread that records submissions (the replay worker, or the submitting thread inline): the pace line's thread statistics
void vka_exec_phases(uint64_t *begin, uint64_t *prep, uint64_t *commit) { *begin = g_t_begin; *prep = g_t_prep; *commit = g_t_commit; }
void vka_exec_begin_parts(uint64_t *slot, uint64_t *join) { *slot = g_t_slot; *join = g_t_join; }
// the commit's parts (cumulative ns): waiting for the encoder thread to make every call, the upload batches' flush and throttle, vkQueueSubmit (vka_submit)
static uint64_t g_t_cm_enc, g_t_cm_up, g_t_cm_sub;
void vka_exec_commit_parts(uint64_t *enc, uint64_t *up, uint64_t *sub) { *enc = g_t_cm_enc; *up = g_t_cm_up; *sub = g_t_cm_sub; }
int vka_rec_tid(void) { return atomic_load_explicit(&g_rec_tid, memory_order_relaxed); }
// The recording thread's priority (DM_VK_REPLAY_NICE, live from the next submission; default -8, the encoder's and the completion thread's; 0 = as the thread was made, as
// before: the priority of the game thread that started it, -4 for a guest thread on Android; the log line says which it was). The replay worker records the frame the game waits for, beside the game's own busy threads at the same priority: a core
// they share went to them about as often as to the replay (Donkey Kong Bananza's level: the replay's recording took 40-45 ms of wall time a frame for 29-35 ms of CPU)
#include <sys/resource.h>
#include <errno.h>
#include <unistd.h>
static void replay_nice(void) {
    static int tid, orig, cur = 1000;
    int t = gettid(); if (t != tid) { tid = t; errno = 0; int p = getpriority(PRIO_PROCESS, 0); orig = errno ? 0 : p; cur = 1000; }   // (a new recording thread: its own priority first)
    int want = VKA_ENV("DM_VK_REPLAY_NICE", -8); if (want < -20 || want > 19) want = -8;
    if (want == cur) return;
    int nice = want ? want : orig;
    if (setpriority(PRIO_PROCESS, 0, nice)) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 2) VRED("replay thread priority %d (DM_VK_REPLAY_NICE): errno %d", nice, errno); }
    else { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOG("replay thread %d: priority %d (was %d; DM_VK_REPLAY_NICE=%d)", t, nice, orig, want); }
    cur = want;
}
// A submission cut at a GPU wait (vka_qsched.h) goes on in a submission of the replay's own once its producer has been replayed. It is still the game's one submission:
// the texture work of a submission's start (vka_tex_prepare: re-uploads of textures the CPU wrote, the texture pool's table, the scans over every live image) was done at
// its first part, at or after the game submitted it, and the CPU's writes since belong to the game's later submissions, whose own start takes them. Done again at each
// continuation it cost Mario Kart World 1.8.0, which parks 6 times a frame (5 of them after a cut), ~0.7 ms each on the Adreno 840 phone: 9 submissions a frame
// instead of 4, texture prepare 6.8 ms a frame instead of 3.9
static void sh_save(unsigned slot) {   // the slot's last use is done: its segment timestamps are read before its queries are reset
    uint32_t use = atomic_load(&g_slot_use[slot]); int nq = g_slot_nq[slot];
    g_slot_nq[slot] = 0;
    if (!g_sqp || !use || nq <= 0 || g_sh_seq - use >= SHR) return;   // (a use SHR or more back has no report waiting, and its entry may hold a later use's)
    if (nq > SEGQ) nq = SEGQ;
    uint64_t tmp[SEGQ];
    for (int i = 0; i < nq; i++) { uint64_t t = 0; if (g_sq_get(V.dev, g_sqp, (uint32_t)(slot * SEGQ + (unsigned)i), 1, 8, &t, 8, VK_QUERY_RESULT_64_BIT)) t = 0; tmp[i] = t; }
    unsigned j = use % SHR;
    pthread_mutex_lock(&g_sh_mu);
    memcpy(g_sh[j], tmp, (size_t)nq * sizeof tmp[0]);
    g_sh_use[j] = use;
    pthread_mutex_unlock(&g_sh_mu);
}
// A slot whose last commit went without a timeline signal (handed over while a lower fence was parked at a GPU wait, vka_qsched.h) waits for its own fence: its
// timeline value comes only with a later commit, which this thread makes (waiting for it would wait forever), and is reached only once all work up to that later
// commit is done (waiting for that tied the recording to the GPU: on the Honor Ocarina of Time's submission start took 20 ms a frame instead of 1.5, 2026-11-09)
static int slot_wait(unsigned k) {
    if (g_slot[k].vf_on) {
        VkResult r = vk.vkWaitForFences(V.dev, 1, &g_slot[k].vf, VK_TRUE, vka_hang_ns());
        if (r) {
            if (r == VK_ERROR_DEVICE_LOST) vka_device_lost("slot fence");
            VRED_ONCE("a command buffer slot's fence was not reached in the hang time (%d)", r);
            return 0;
        }
        vk.vkResetFences(V.dev, 1, &g_slot[k].vf); g_slot[k].vf_on = 0;
        if (g_slot_ts[k]) gpu_slot_done(k);   // its GPU times are there (its timeline fence may come later)
    } else if (g_slot[k].fence) {
        if (!vka_wait_done(g_slot[k].fence, UINT64_MAX)) { VRED_ONCE("a command buffer slot's fence %llu was not reached", (unsigned long long)g_slot[k].fence); return 0; }
        if (vka_hung()) return 0;
    }
    return 1;
}
static int slot_release(unsigned k) {   // a slot whose last submission is done, given back (vka_subslot.h): its command pool and buffers, fence and descriptor pools
    if (!slot_wait(k)) return 0;   // (not done or lost: never destroy an in-flight fence or pool)
    if (g_slot[k].vf) vk.vkDestroyFence(V.dev, g_slot[k].vf, NULL);
    gpu_slot_done(k);
    sh_save(k);   // its segment timestamps, for reports carried to a later signal
    atomic_store(&g_slot_use[k], 0); atomic_store(&g_cal_arm[k], 0); g_cal_on[k] = 0;
    vka_enc_sync();   // (the encoder thread holds none of its command buffers)
    if (g_slot[k].pool) {
        int64_t ncb = g_slot[k].cb != VK_NULL_HANDLE;
        for (int i = 0; i < NCHUNK; i++) ncb += g_slot[k].x[i] != VK_NULL_HANDLE;
        vka_hostmem_cmdbuf_gone(ncb);
        vk.vkDestroyCommandPool(V.dev, g_slot[k].pool, NULL);
    }
    VkCommandBuffer y[NCHUNK]; memcpy(y, g_slot[k].y, sizeof y);   // (from g_pool2: not destroyed above)
    memset(&g_slot[k], 0, sizeof g_slot[k]); memcpy(g_slot[k].y, y, sizeof y); g_slot_seq[k] = 0;
    vka_draw_slot_release(k);
    return 1;
}
static int g_sub_cont;
uint64_t vka_sub_n(void) { return g_n_sub; }   // the submission being recorded (DM_VK_UB_SNAP reuses copies within it)
void vka_rp_sub_cont(int on) { g_sub_cont = on != 0; }
void vka_rp_sub_begin(void) {
    int cont = g_sub_cont; g_sub_cont = 0;
    uint64_t tb0 = now_ns();
    vka_perf_thread(0); vka_ctl_sub();
    // DM_VK_PART_SERIAL=1 (live; a diagnostic, slow): the queue idle before each submission and each continuation of one is recorded, so the GPU never runs while the
    // replay thread records: a lost device that goes with it is a race between the host's writes while recording (descriptor tables, scratch, uploads, placement) and
    // the GPU's reads; one that stays lies in the commands themselves
    if (VKA_ENV("DM_VK_PART_SERIAL", 0) && vka_ok() && !vka_hung()) vka_queue_idle();
    atomic_store_explicit(&g_rec_tid, gettid(), memory_order_relaxed); replay_nice();
    { uint64_t f = g_job_frame_set ? g_job_frame : g_frame; if (atomic_load(&g_fstart_f[f % 64]) != f) { atomic_store(&g_fstart[f % 64], now_ns()); atomic_store(&g_fstart_f[f % 64], f); } }
    g_npost = 0; g_rc_rec = 0; atomic_store_explicit(&g_rc_rec_sub, 0, memory_order_release); g_cb = VK_NULL_HANDLE;
    if (!vka_init()) return;
    vka_gpu_floor();
    if (vka_hung()) { VRED_ONCE("GPU hang: submissions from now on run their effects without the GPU"); return; }   // no command buffer: mtl_sub_commit takes the CPU path
    if (vka_cap_dry()) return;   // a dry capture (vka_capture.c DM_NVN_CAPTURE_DRY): the same CPU path
    { uint64_t tj0 = now_ns(); vka_mem_join_due(); g_t_join += now_ns() - tj0; }   // parts of a pool placed by parts that a range given to the GPU lies across, joined into one (vka_mem.c "Joining parts"): before anything is recorded
    g_sub_draws0 = g_stat_draws; g_sub_ops0 = g_stat_ops; g_sub_skip0 = g_stat_skipped; g_sub_t0 = now_ns(); g_n_sub++; g_rc_rec = 1; atomic_store_explicit(&g_rc_rec_sub, g_n_sub, memory_order_release);
    // The slot: the lowest free one in use, else the oldest one's submission is waited for; the slots in use grow and shrink with the frame's waits (vka_subslot.h)
    uint64_t fr = g_job_frame_set ? g_job_frame : g_frame, now = now_ns(), done = vka_done(), avail = 0, pf = g_ss.frame;
    if (!g_ss_init) { g_ss_init = 1; vkss_init(&g_ss, VKA_ENV("DM_VK_SUB_SLOTS", VKA_NSLOT));
                      VLOG("submission slots: %u, up to %u while a frame waits for its own (DM_VK_SUB_SLOTS, restart, %d to %d)", g_ss.cap, g_ss.max, VKSS_FLOOR, VKA_NSLOT); }
    unsigned pc = g_ss.cap;
    vkss_frame(&g_ss, fr, now);
    if (g_ss.cap > pc) VLOG("submission slots: %u (frame %llu waited for its own)", g_ss.cap, (unsigned long long)pf);
    for (unsigned i = 0; i < g_ss.cap; i++) if (!g_slot[i].pool || g_slot[i].fence <= done) avail |= 1ull << i;
    int r = vkss_retire(&g_ss, now, avail);
    if (r >= 0) {
        if (slot_release((unsigned)r)) { avail &= ~(1ull << r); VLOG("submission slots: %u (slot %d not used for %.0f s: given back)", g_ss.cap, r, VKSS_IDLE_NS / 1e9); }
        else { g_ss.cap++; g_ss.last[r] = now; }
    }
    int pk = vkss_pick(&g_ss, avail); unsigned k = pk >= 0 ? (unsigned)pk : vkss_oldest(g_slot_seq, g_ss.cap);
    uint64_t ts0 = now_ns();
    int ok = slot_wait(k);   // (a free slot: done)
    uint64_t tw = now_ns() - ts0; g_t_slot += tw;
    if (!ok) return;   // (fence not reached or GPU lost: mtl_sub_commit signals without a command buffer, never reusing an in-flight slot; the wait adds no slot)
    if (pk < 0) vkss_wait(&g_ss, fr, g_slot[k].frame, tw);
    sh_save(k);   // the slot's segment timestamps, kept for reports whose effects run later (carried to a signal), before this use resets them
    done = vka_done();
    for (unsigned i = 0; i < VKA_NSLOT; i++) if (g_slot_ts[i] && g_slot[i].fence <= done) gpu_slot_done(i);
    if (!g_slot[k].pool) {   // the slot's first use (or first since it was given back)
        VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf};
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        if (vk.vkCreateCommandPool(V.dev, &pi, NULL, &g_slot[k].pool) || ((ai.commandPool = g_slot[k].pool), vk.vkAllocateCommandBuffers(V.dev, &ai, &g_slot[k].cb))) {
            if (ai.commandPool) vk.vkDestroyCommandPool(V.dev, ai.commandPool, NULL);
            g_slot[k].pool = VK_NULL_HANDLE; g_slot[k].cb = VK_NULL_HANDLE;
            VRED_ONCE("submission command buffers not made (slot %u)", k); return; }
    }
    g_slot_seq[k] = g_n_sub; g_slot[k].frame = fr; vkss_used(&g_ss, k, now); g_slot_k = k;
    g_cb = g_slot[k].cb;
    vk.vkResetCommandBuffer(g_cb, vka_cb_reset_flags());
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vk.vkBeginCommandBuffer(g_cb, &bi);
    vka_gbar_cb(g_cb);   // the game's barriers between dispatches (vka_gbar.c) follow this command buffer
    if (ts_init()) {
        qf.reset(g_cb, g_qp, k * QPS, QPS); qf.write(g_cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_qp, k * QPS);
        g_slot_frame[k] = g_frame; g_slot_ts[k] = 1; g_slot_parts[k] = 1; g_part_seen = 0; gpu_tag_begin(g_frame);
        if (!g_tk_done) g_tk_start[k] = now_ns();
        g_cal_on[k] = 0; atomic_store(&g_cal_post[k], 0);
        if (atomic_load_explicit(&g_tscal, memory_order_relaxed) > 0) { for (unsigned q = 0; q < 2 * (NCHUNK + 1); q++) atomic_store(&g_cal_seenq[k][q], 0); atomic_store(&g_cal_arm[k], 1); }
        g_sq_n = 0; g_sq_base = (int)k * SEGQ; g_slot_nq[k] = 0; if (!++g_sh_seq) g_sh_seq = 1; atomic_store(&g_slot_use[k], g_sh_seq);
        if (seg_ts() && !g_sqp) {
            VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = VKA_NSLOT * SEGQ};
            if (qf.create(V.dev, &ci, NULL, &g_sqp)) { g_sqp = VK_NULL_HANDLE; g_seg = 0; VRED("segment timestamps: no query pool: one time for the whole submission"); }
            g_sq_get = qf.get; g_sq_ns = g_ts_ns;
        }
        if (g_sqp) qf.reset(g_cb, g_sqp, (uint32_t)g_sq_base, SEGQ);
    }
    vka_gp_sub_begin(g_cb, g_frame);
    vka_enc_start(g_cb);
    // DM_VK_SUB_BAR (live, default 0): the start barrier waits in the fragment, attachment, compute and transfer stages only, so the vertex / tiling work of this
    // submission's first passes need not wait for the earlier submission's end (PowerVR: TA overlapping 3D; Ocarina ~36 submissions a frame, ~34 % of the GPU idle,
    // bcdec/ENTWURF-PASSMERGE-2026-11-29.md "Barrieren"). The host's writes the submit makes visible to every stage itself. What earlier submissions wrote for the
    // vertex / indirect stages, buffers included, is waited for before the first pass begin or indirect dispatch (vka_gbar.c sub_vtx): 1 = from every stage (the
    // earlier work's end); 2 (probe) = from compute / transfer only, attachment writes sampled by vertex shaders through g_vtx_pend (fragment-shader stores into
    // buffers that vertex stages read are then not covered)
    int sb = VKA_ENV("DM_VK_SUB_BAR", 0);
    if (sb) {
        vka_barrier_dst_at(g_cb, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, __FILE_NAME__, __LINE__);
        vka_gbar_known(g_cb);   // (only the vertex stages are owed, and sub_vtx records them before any vertex work)
        vka_sub_vtx_src |= sb == 2 ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    } else vka_barrier(g_cb);   // the host's writes to guest memory before this submission (made available by the submit), and earlier submissions' writes
    {   static uint64_t f0, n0, v0, nn;
        nn += sb != 0;
        if (!f0 || g_frame < f0) f0 = g_frame;
        else if (g_frame - f0 >= 600) {
            double fr = (double)(g_frame - f0);
            if (nn != n0) VLOG("submission start barriers per frame (DM_VK_SUB_BAR=%d): %.1f narrow, %.1f vertex catch-ups", sb, (nn - n0) / fr, (vka_sub_vtx_made - v0) / fr);
            f0 = g_frame; n0 = nn; v0 = vka_sub_vtx_made;
        } }
    vka_crumb(g_cb, CR_PART_BEGIN, 0);
    if (sb != 2) vka_rp_synced();
    if (!cont) { uint64_t tp0 = now_ns(); int up = vka_tex_prepare(g_cb, vka_exec_cur_fence()); g_t_prep += now_ns() - tp0;
                 if (up || !VKA_ENV("DM_VK_PREP_BAR", 1)) {
                     if (VKA_ENV("DM_VK_XFER_BAR", vka_xfer_bar_def())) vka_xfer_barrier(g_cb);
                     else { vka_barrier(g_cb); vka_rp_synced(); }
                 } }   // the re-uploads of CPU-written textures before the submission's draws read them
    vka_draw_sub_begin(g_cb, k);
    { void vka_pso_pause(int on); vka_pso_pause(0); }   // the game submits: resumed (mtl_drain paused the pipeline threads)
    // 40 for Echoes of Wisdom on PowerVR: its ~280 draws a frame went to the queue as one part, so the GPU began only after the whole recording and the 8.6 ms
    // vkQueueSubmit; the game waits for that frame's GPU end before the next. Live 600/40/600/100/600 in a dungeon (Pixel 10 Pro XL, driver 26.1, 2026-11-11):
    // recording start to GPU end p50/p90 23.9/30.9 -> 20.7/26.3 ms (100: 22.5/28.5) at its 30 fps cap; the driver's submits +2.6 ms, the encoder 5 -> 11 ms busy
    // Also 40 for Donkey Kong Bananza on PowerVR: live 600/40/150/600 in a level (720p, ~3,600 draws, 2026-11-12): 23.3-25.5 / 26.0-27.0 / 24.2-25.4 / 22.5-22.8 fps,
    // recording start to GPU end ~47 -> ~39 ms. Not for every game on PowerVR: Ocarina of Time (GPU-bound, 67 ms) gained nothing, 13.0-13.4 against 12.9-13.8 fps,
    // and its recording grew 3-10 ms (39 -> 45 submits a frame)
    int ch_def = vka_pvr_tuned() ? (DM_GAME_PROGRAM_ID == UINT64_C(0x01008CF01BAAC000) ? 40 : DM_GAME_PROGRAM_ID == UINT64_C(0x040074A01BF12000) ? 200 : 600) : 600;
    g_chunk_draws = VKA_ENV("DM_VK_CHUNK", ch_def);   // live: from the next submission
    g_nx = 0; g_chunk_d0 = g_stat_draws;
    g_t_begin += now_ns() - tb0;
}

// A long submission goes to the queue in parts, so the GPU starts on its first passes while the rest is recorded: before the first pass after DM_VK_CHUNK draws (default
// 600; 0 = one part) of the part in progress, the part is ended and submitted without a signal, and the submission goes on in the slot's next command buffer. The parts run
// in order on the one queue, and the barriers recorded in a part cover what later parts do (submission order); only the last part signals the submission's fence.
// On the Adreno 840 phone, Donkey Kong Bananza's level recorded ~45 ms a frame before its GPU work (~30 ms) began, and the game waited for that frame's fence (@sync_ms ~64)
typedef struct { VkCommandBuffer cb; uint32_t q; uint64_t gate; } part_arg;   // q: the part's bottom (part_submit) or top (part_begin) timestamp query, UINT32_MAX = none; gate: see g_gate_next
// A gate (vka_qsched.h "Waits for the CPU", vka_dev.c "Gates"): the replay's next submission to the queue waits for this value of the gate semaphore (0: none)
static uint64_t g_gate_next;
static uint64_t gate_take(void) { uint64_t g = g_gate_next; g_gate_next = 0; return g; }
static void part_submit(const void *a) {   // the part ends and goes to the queue (on the encoder thread when it is on)
    part_arg pa; memcpy(&pa, a, sizeof pa); VkCommandBuffer cb = pa.cb;
    if (pa.q != UINT32_MAX) qf.write(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_qp, pa.q);
    VkResult r = vk.vkEndCommandBuffer(cb);
    cal_submit(pa.q);
    VkSemaphore gs = vka_gate_wait_sem(pa.gate); VkPipelineStageFlags gst = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;   // (DM_VK_GATE_INSTREAM: none when the part waits in its stream)
    if (!r) r = vka_submit(cb, 0, pa.gate && gs ? 1 : 0, &gs, &pa.gate, &gst, VK_NULL_HANDLE);
    if (pa.gate) vka_qtrace(QT_GATE_SUB, 0, 0, pa.gate, (uint32_t)r, 0, 0, 0, NULL);   // (the part that waits for the gate: its hand-over, against the gate's opening)
    if (r) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("part of a submission: %d", r); vka_qtrace(QT_SUBMIT_ERR, 0, 0, 0, (uint32_t)r, 0, 0, 0, NULL); }
}
static void part_begin(const void *a) {
    part_arg pa; memcpy(&pa, a, sizeof pa); VkCommandBuffer cb = pa.cb;
    vk.vkResetCommandBuffer(cb, vka_cb_reset_flags());
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vk.vkBeginCommandBuffer(cb, &bi);
    if (pa.q != UINT32_MAX) qf.write(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_qp, pa.q);
}
// The parts of the submission in progress the GPU has finished, read without waiting at each new part: a part that ran long is logged while the submission is still being
// recorded (gpu_slot_done reads them all only once its fence is reached, which a lost device never is)
static void parts_peek(unsigned k) {
    uint32_t np = g_slot_parts[k];
    while (g_slot_ts[k] && g_part_seen + 1 < np) {
        uint64_t t[2];
        if (qf.get(V.dev, g_qp, k * QPS + 2 * g_part_seen, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT)) break;   // (VK_NOT_READY: not run yet)
        double ms = t[1] > t[0] ? (t[1] - t[0]) * g_ts_ns / 1e6 : 0;
        static uint64_t t00;
        if (!vktk_fresh(t, &g_cal_prev[k][2 * g_part_seen], g_part_seen ? t00 : 0)) break;
        if (!g_part_seen) t00 = t[0];
        if (ms >= 200 || VKA_ENV("DM_VK_PARTLOG", 0)) VLOG("GPU time: part %u of the submission of frame %llu being recorded ran %.1f ms (top to bottom; its top %.3f s after the first part's; read at %.3f s)",
                                                         g_part_seen + 1, (unsigned long long)g_slot_frame[k], ms, (t[0] - t00) * g_ts_ns / 1e9, now_ns() / 1e9);
        g_part_seen++;
    }
}
// ---------- GPU breadcrumbs ----------
// Mario Kart World 1.8.0 on Turnip V39 lost the device loading into the race with GPU waits on; the driver has no VK_EXT_device_fault, and the GPU-wait trace shows the
// scheduler right to the end, so which command faulted was not known. DM_VK_CRUMBS (restart; default 0 = off): at every part's start and end of a submission (1), and
// before every dispatch and after every render pass (2), the GPU writes the next number into a host-visible ring (a full barrier before the fill: everything recorded
// before it has finished when it lands; a barrier to the host after it); the CPU keeps what each number stands for (the submission, its queue, the part, the dispatch's
// shader key, the pass's size). When a GPU hang is declared the ring is read straight from memory (no driver call: the device is lost) and the last number the GPU wrote
// and the ones recorded after it are printed (vka_exec_hang_report): an observation, which does not show where the GPU stopped (docs/reference/rendering.md "Present crumbs"). Level 2 costs two
// barriers a dispatch and a pass (timing changes; the barriers order nothing the game needs)
enum { CRUMB_N = 4096, PCRUMB_N = 256 };   // the replay's lane, and the present's own (its words follow the replay's in the same buffer)
static crumb_t g_crumb[CRUMB_N], g_pcrumb[PCRUMB_N]; static uint64_t g_crumb_id, g_pcrumb_id, g_crumb_unres = 1;   // g_crumb_unres: the first id recorded since the last commit
static pthread_mutex_t g_crumb_mu = PTHREAD_MUTEX_INITIALIZER;   // the ids and the entries of both lanes: the replay and the present thread write them, the hang report (any thread) copies them
static uint64_t g_crumb_fence; static int g_crumb_open; static vka_span g_crumb_buf; static int g_crumb_lv = -1;   // g_crumb_fence: the fence of the submission being committed (sub_commit clears g_cur_fence first), g_crumb_open while its end crumb is recorded
// The present has its own lane: its command buffers are recorded on the present thread, and reach the queue in an order of their own against the replay's submissions, so
// one running number for both would not say which of two crumbs the GPU passed first
static uint64_t g_pc_ticket, g_pc_frame, g_pc_fence;
int vka_crumbs_level(void) {
    if (__atomic_load_n(&g_crumb_lv, __ATOMIC_ACQUIRE) < 0) {   // (the replay's thread and the present thread both ask)
        static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; pthread_mutex_lock(&mu);
        if (g_crumb_lv < 0) {
            const char *e = getenv("DM_VK_CRUMBS"); int lv = e && *e ? atoi(e) : 0; if (lv < 0) lv = 0;
            if (lv > 0 && !vka_static((CRUMB_N + PCRUMB_N) * 4, 4, &g_crumb_buf)) lv = 0;
            if (lv > 0) { memset(g_crumb_buf.ptr, 0, (CRUMB_N + PCRUMB_N) * 4); VLOG("GPU breadcrumbs: level %d (%s, and the present's start, stages and end; DM_VK_CRUMBS)", lv, lv >= 2 ? "each part, dispatch and render pass" : "each part of a submission"); }
            __atomic_store_n(&g_crumb_lv, lv, __ATOMIC_RELEASE);
        }
        pthread_mutex_unlock(&mu);
    }
    return __atomic_load_n(&g_crumb_lv, __ATOMIC_RELAXED);
}
static void crumb_fill(VkCommandBuffer cb, uint32_t word, uint32_t value) {
    VkMemoryBarrier b0 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b0, 0, NULL, 0, NULL);
    vk.vkCmdFillBuffer(cb, g_crumb_buf.buf, g_crumb_buf.off + (VkDeviceSize)word * 4, 4, value);
    VkMemoryBarrier b1 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b1, 0, NULL, 0, NULL);
}
void vka_crumb(VkCommandBuffer cb, int kind, uint64_t key) {   // outside a render pass (a fill may not be in one)
    if (!cb || vka_hung() || vka_crumbs_level() < (kind == CR_DISPATCH || kind == CR_PASS_END ? 2 : 1)) return;
    unsigned k = g_slot_k;
    pthread_mutex_lock(&g_crumb_mu);
    uint64_t id = ++g_crumb_id;
    crumb_rec(g_crumb, CRUMB_N, id, crumb_fence_for(g_cur_fence, g_crumb_fence, g_crumb_open), S.serial, g_job_frame_set ? g_job_frame : g_frame, kind, g_slot_parts[k], key);
    pthread_mutex_unlock(&g_crumb_mu);
    crumb_fill(cb, (uint32_t)(id % CRUMB_N), (uint32_t)id);
}
void vka_crumb_present_ctx(uint64_t ticket, uint64_t frame, uint64_t fence) { if (vka_crumbs_level() < 1) return; g_pc_ticket = ticket; g_pc_frame = frame; g_pc_fence = fence; }
void vka_crumb_present(VkCommandBuffer cb, int pos, const char *stage) {   // the present thread only
    if (!cb || vka_hung() || vka_crumbs_level() < 1) return;
    pthread_mutex_lock(&g_crumb_mu);
    uint64_t id = ++g_pcrumb_id;
    crumb_present_rec(g_pcrumb, PCRUMB_N, id, g_pc_ticket, g_pc_frame, pos, stage, g_pc_fence);
    pthread_mutex_unlock(&g_crumb_mu);
    crumb_fill(cb, CRUMB_N + (uint32_t)(id % PCRUMB_N), (uint32_t)id);
}
static void crumb_line(const char *what, uint64_t id, const crumb_t *c) {
    char t[300]; crumb_text(t, sizeof t, id, what, c);
    VRED("GPU hang: %s", t);
}
static void crumb_lines(const crumb_snap_t *s, const crumb_t *ring, const uint32_t *w, uint32_t n, uint32_t before, uint32_t after) {
    uint64_t last = s->last;
    for (uint64_t i = last > before ? last - before : 1; i <= last && last; i++) if (i >= s->lo && crumb_seen(w, n, i)) crumb_line(i == last ? "the last observed" : "observed", i, &ring[i % n]);
    for (uint64_t i = last ? last + 1 : s->lo, k = 0; i <= s->hi && k < after; i++, k++) crumb_line("not observed", i, &ring[i % n]);
}
void vka_crumbs_dump(void) {   // once a run (hang_declare)
    if (__atomic_load_n(&g_crumb_lv, __ATOMIC_ACQUIRE) <= 0) return;
    static crumb_t ring[CRUMB_N], pring[PCRUMB_N]; static uint32_t w[CRUMB_N], pw[PCRUMB_N];
    const volatile uint32_t *m = (const volatile uint32_t *)g_crumb_buf.ptr;
    pthread_mutex_lock(&g_crumb_mu);   // both lanes copied under the lock, printed after it: the writers may still be recording
    crumb_snap_t s = crumb_snap(ring, w, g_crumb, m, CRUMB_N, g_crumb_id), p = crumb_snap(pring, pw, g_pcrumb, m + CRUMB_N, PCRUMB_N, g_pcrumb_id);
    pthread_mutex_unlock(&g_crumb_mu);
    if (s.hi) {
        VRED("GPU hang: breadcrumbs (DM_VK_CRUMBS=%d): the last crumb observed in host memory is %llu of %llu recorded (a lost device leaves mapped memory undefined, so this is what could be read, not proof of what ran)", g_crumb_lv, (unsigned long long)s.last, (unsigned long long)s.hi);
        crumb_lines(&s, ring, w, CRUMB_N, 4, 24);
    }
    if (p.hi) {
        char v[500];
        VRED("GPU hang: present breadcrumbs: the last crumb observed is %llu of %llu recorded (the present's own lane; the numbers do not compare with the ones above)", (unsigned long long)p.last, (unsigned long long)p.hi);
        crumb_lines(&p, pring, pw, PCRUMB_N, 3, 8);
        uint64_t next = p.last ? p.last + 1 : p.lo;
        crumb_present_summary(v, sizeof v, p.last ? &pring[p.last % PCRUMB_N] : NULL, next <= p.hi ? &pring[next % PCRUMB_N] : NULL);
        VRED("GPU hang: present breadcrumbs: %s", v);
    }
}
static void chunk(void) {
    unsigned k = g_slot_k;
    parts_peek(k);
    if (g_nx >= NCHUNK) return;
    VkCommandBuffer *xs = vka_enc_part_ring() ? g_slot[k].y : g_slot[k].x;
    if (!xs[g_nx]) {
        vka_enc_sync();   // the pool: not while the encoder thread records into one of its command buffers
        if (xs == g_slot[k].y && !g_pool2) {
            VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf};
            if (vk.vkCreateCommandPool(V.dev, &pi, NULL, &g_pool2)) { g_pool2 = VK_NULL_HANDLE; g_nx = NCHUNK; return; }
        }
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = xs == g_slot[k].y ? g_pool2 : g_slot[k].pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        if (vk.vkAllocateCommandBuffers(V.dev, &ai, &xs[g_nx])) { xs[g_nx] = VK_NULL_HANDLE; g_nx = NCHUNK; return; }
    }
    VkCommandBuffer next = xs[g_nx++];
    // The part's bottom and the next part's top timestamps (the slot's queries were reset at the submission's start, in its first part)
    uint32_t part = g_slot_parts[k]; int ts = g_slot_ts[k] && part < NCHUNK + 1;
    part_arg pe = {g_cb, ts ? k * QPS + 2 * (part - 1) + 1 : UINT32_MAX, gate_take()}, pb = {next, ts ? k * QPS + 2 * part : UINT32_MAX, 0};
    if (ts) { g_part_draws[k][part - 1] = (uint32_t)(g_stat_draws - g_chunk_d0); g_slot_parts[k] = part + 1; }
    if (VKA_ENV("DM_VK_PARTLOG", 0)) { char zb[400]; vka_rp_zstats(zb, sizeof zb);
        VLOG("part %u of the submission of frame %llu ended at %.3f s: %llu draws%s", part, (unsigned long long)g_frame, now_ns() / 1e9, (unsigned long long)(g_stat_draws - g_chunk_d0), zb); }
    { extern int vka_gp_active; void vka_gp_mark(VkCommandBuffer, const char *, int);   // DM_VK_GPUPROF: the part's last step ends here; without this mark the work after its last
      if (vka_gp_active) vka_gp_mark(g_cb, "vka_exec.c", __LINE__); }                   // barrier showed as idle "submitted, not started" (Ocarina: ~9-10 ms a frame, 2026-11-23)
    vka_ub_flush();
    vka_gbar_settle(g_cb);   // a game barrier left pending (vka_gbar.c), in this part: it covers the parts after it
    vka_crumb(g_cb, CR_PART_END, 0);
    vka_up_flush(); vka_up_throttle();   // the upload batch goes first: the part may use what it made (vka_dev.c "Upload batches")
    vka_ind_check();   // DM_VK_IND_PEEK=4 (vka_draw.c): this part's indirect arguments, as the GPU will read them, after the parts before it are done
    // With the encoder the part's end, its submit and the next part's reset and begin are made on its thread, in order with the calls before: the replay thread goes on
    if (!vka_enc_part(part_submit, &pe, part_begin, &pb, sizeof pe, next)) { part_submit(&pe); part_begin(&pb); }
    vka_qtrace(QT_PART, S.serial, g_cur_fence, 0, part, 0, 0, 0, NULL);
    g_cb = next; vka_gbar_cb(g_cb);
    vka_draw_cb_switch(g_cb); vka_gp_part(g_cb);
    vka_crumb(g_cb, CR_PART_BEGIN, 0);
    g_chunk_d0 = g_stat_draws; g_n_chunks++;
}
void vka_part_split(void) { if (g_cb) chunk(); }   // the work recorded so far goes to the GPU as a part of its own (vka_draw.c rp_begin, DM_VK_IND_PEEK=4); no pass may be open
// DM_VK_CHUNK_PASS=n (live; default 600, 0 = off): a pass that has had n draws in the part in progress is also ended there and the part submitted; the next draw opens it again over the
// same targets (loadOp LOAD, after the pass end's barrier), so its contents and the draws' order are kept. A pass of 1,700 draws whose GPU work (14-18 ms) only began after
// all of it was recorded then starts on the GPU while the rest is recorded. Donkey Kong Bananza's level (Adreno 840, DM_VK_GPUPROF): the extra splits cost no measurable GPU
// time (20.2-20.5 ms a frame with them, 20.8-21.0 without); with the GPU clock floor the GPU finished 6-10 ms after recording instead of 10-33
static inline void chunk_check(void) {
    int gs = vka_gp_split();   // DM_VK_GPUPROF_SPLIT (vka_gprof.c): in the profiled frame a pass ends after every gs draws and opens again at the next one, with no new part
    // DM_VK_PASS_SPLIT=<n> (live, 0 = off; a probe, not a fix): the same split in every frame, no profiler. Its GPU-time delta over the extra reopens it adds ("passes reopened"
    // line, this file's site) is what one reopen (LOAD + STORE + pass setup) costs on the tiler: the gate for merging passes / submissions (STUDIO-PLAN 30.11. Strang I)
    if (!gs) gs = VKA_ENV("DM_VK_PASS_SPLIT", 0);
    if (gs > 0 && g_cb) {   // nd: draws in the open pass; ob: the draw about to come opens a pass (none open over its targets, or this split ended it)
        static uint64_t rp; static uint32_t nd; static int ob;
        if (vka_rp_open_for(&S.rt, S.has_rt)) {
            if (vka_n_rp != rp) { rp = vka_n_rp; nd = (uint32_t)ob; }   // a pass a draw opened holds that draw; one a clear opened holds none yet
            if (nd >= (uint32_t)gs) { vka_rp_end(); ob = 1; } else { nd++; ob = 0; }
        } else ob = 1;
    }
    if (!g_cb || g_nx >= NCHUNK) return;   // no part left: chunk() would do nothing and leave the draw count, so every later draw would end its pass
    uint64_t in = g_stat_draws - g_chunk_d0;
    if (g_chunk_draws > 0 && in >= (uint64_t)g_chunk_draws && vka_rp_split_ok(&S.rt, S.has_rt)) { vka_rp_end(); chunk(); return; }
    // 450-draw pass chunking on PowerVR: beats 0 and 600 in live DKB Unterebene 100 (reduces start->GPU end to 32.2 ms p50 / 36.1 ms p90 even at ~9,280 draws)
    int cp_def = 450;
    int cp = VKA_ENV("DM_VK_CHUNK_PASS", cp_def);
    if (cp > 0 && in >= (uint64_t)cp && vka_rp_open_for(&S.rt, S.has_rt)) {
        uint32_t w = 0, h = 0; int dep = vka_rp_depth(&w, &h);
        if ((uint64_t)w * h >= (16ull << 20)) return;   // a 6400x6400 ink map costs ~400 MB to store and load on a tiler: never split it mid-pass for chunking
        if (VKA_ENV("DM_VK_PARTLOG", 0)) VLOG("part split inside a pass of %ux%u%s", w, h, dep ? " with depth" : "");
        vka_rp_end(); chunk();
    }
}
uint64_t vka_exec_cur_fence(void) { return vka_retire_at(g_cur_fence, vka_fence_last); }   // the fence a snapshot recorded now belongs to
// Commits without a signal (vka_qsched.h qs_commit: a part cut at a wait, or a submission replayed while a lower fence is parked): their completion effects wait here, in
// the order they were recorded, and go with the first signal that covers their fence, so they land only after their GPU work
typedef struct { uint64_t fence; pop *ops; int n; } carry_t;
enum { NCARRY = 64 };
static carry_t g_carry[NCARRY]; static int g_ncarry;
static pop *carry_take(uint64_t fence, uint64_t signal, pop *ops, int *n) {
    if (!signal) {
        // A counter report's segment timestamp (kind 2, v: its query in the slot's range, q0: the slot's use) is read when the effects run, which can be after the slot is
        // reused (it waits for its own fence, not the timeline): sh_save keeps the slot's results at its reuse. (Before 2026-11-12 such a report took the completion time, the
        // same for every report carried to one signal: a game reading the GPU time between two of them read 0 ms, Ocarina of Time's dynamic resolution with the GPU waits on)
        if (g_ncarry < NCARRY) { g_carry[g_ncarry++] = (carry_t){fence, ops, *n}; *n = 0; return NULL; }
        VRED_ONCE("completion effects of more than %d unsignalled commits: dropped (events and counter reports not written)", NCARRY);   // (vka_qsched.h keeps it to QS_DEFER_MAX)
        free(ops); *n = 0; return NULL;
    }
    int tot = *n, k = 0;
    for (int i = 0; i < g_ncarry; i++) if (g_carry[i].fence <= signal) tot += g_carry[i].n;
    if (tot == *n) return ops;
    pop *all = malloc((size_t)tot * sizeof *all); int m = 0;
    if (!all) die("cannot combine pending Vulkan completion records");
    for (int i = 0; i < g_ncarry; i++) {
        if (g_carry[i].fence <= signal) { if (g_carry[i].n) memcpy(all + m, g_carry[i].ops, (size_t)g_carry[i].n * sizeof *all); m += g_carry[i].n; free(g_carry[i].ops); }
        else g_carry[k++] = g_carry[i];
    }
    g_ncarry = k;
    if (*n) memcpy(all + m, ops, (size_t)*n * sizeof *all);
    free(ops); *n = tot; return all;
}
uint32_t vka_rp_sub_draws(void) { return (uint32_t)(g_stat_draws - g_sub_draws0); }
void vka_rp_sub_xqueue(uint64_t serial) {
    if (g_cb) {
        vka_rp_end();
        VkCommandBuffer p = atomic_load(&vka_disp_pend);
        if (g_stat_draws > g_sub_draws0 || g_stat_ops > g_sub_ops0 || p == g_cb) {
            vka_disp_settle(g_cb); vka_barrier(g_cb); vka_rp_synced();
        }
    }
    vka_rp_queue_activate(serial);
}
static uint64_t sub_commit(uint64_t reserved, int has_sig, uint64_t signal);
uint64_t vka_rp_sub_commit(uint64_t reserved) { uint64_t t0 = now_ns(), f = sub_commit(reserved, 0, 0); g_t_commit += now_ns() - t0; return f; }
// The worker's commit with qs_commit's timeline value (0: no signal: its effects wait for the commit that signals past its fence)
uint64_t vka_rp_sub_commit_sig(uint64_t reserved, uint64_t signal) { uint64_t t0 = now_ns(), f = sub_commit(reserved, 1, signal); g_t_commit += now_ns() - t0; return f; }
static uint64_t sub_commit(uint64_t reserved, int has_sig, uint64_t signal) {
    uint64_t fence = reserved ? reserved : vka_fence_next(); g_cur_fence = 0; g_crumb_fence = fence;
    frame_fence(g_job_frame_set ? g_job_frame : g_frame, fence);   // the layer's frame history (mtl_gpu_done)
    {   // (diagnostic) g_post and g_carry have no lock: one thread commits
        static _Atomic(void *) tp; void *me = __builtin_thread_pointer(), *was = NULL;
        if (!atomic_compare_exchange_strong(&tp, &was, me) && was != me) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 4) VRED("submission commit on another thread than the first (fence %llu, signal %llu)", (unsigned long long)fence, (unsigned long long)signal); atomic_store(&tp, me); }
    }
    if (!has_sig) signal = fence;
    if (g_rc_rec) {
        unsigned k = (unsigned)(g_n_sub & RC_SUBF_MASK);
        atomic_store_explicit(&g_rc_subf[k].fence, fence, memory_order_relaxed);
        atomic_store_explicit(&g_rc_subf[k].sub, g_n_sub, memory_order_release);
        atomic_store_explicit(&g_rc_rec_sub, 0, memory_order_release);
        g_rc_rec = 0;
    }   // (rc_sub_done, vka_sub_fence)
    vka_draw_peek_commit(fence);   // DM_VK_SB_PEEK: this submission's storage buffers, read again once it has completed
    { void vka_race_commit(uint64_t); vka_race_commit(fence); }   // DM_VK_RACE: its in-place buffers, hashed again before the fence is published done
    vka_tf_commit(fence);   // geometry transform feedback captures' staging and slots: stamped with this fence, the retired ones destroyed once done (vka_tf.c)
    int tail = 0;   // counted for the tail floor (DM_VK_GPU_FLOOR_AUTO=2): given back by the span op when it completes
    if (g_cb && g_stat_draws > g_sub_draws0) { int vka_floor_tail_add(void); tail = vka_floor_tail_add(); post((pop){3, 0, (uint32_t)tail, 0, g_job_frame_set ? g_job_frame : g_frame}); }   // the frame's span at the end of this submission with draws (post_run)
    if (g_cb) {   // when its completion is processed: for the tick's measure (tick_sample) and DM_VK_TSCAL
        // The pass closes before submission. The completion effect can then retire the queries, even if the game has issued no report.
        if (g_oq_head - g_oqc.seg0 >= OQ_RB) oq_post_count(POST_OQ_ACCUMULATE, 0, 0);
        unsigned kc = g_slot_k; post((pop){7, 0, 0, 0, 0, kc + 1});
        if (tscal()) { g_cal_on[kc] = 1; g_cal_draws[kc] = (uint32_t)(g_stat_draws - g_sub_draws0); g_cal_sig[kc] = signal; }
    }
    pop *ops = g_npost ? malloc((size_t)g_npost * sizeof *ops) : NULL;
    if (ops) memcpy(ops, g_post, (size_t)g_npost * sizeof *ops);
    else if (g_npost) {
        // Transfer the recording buffer itself if a second copy cannot be allocated.
        ops = g_post; g_post = NULL; g_postcap = 0;
    }
    int n = g_npost; g_npost = 0;
    ops = carry_take(fence, signal, ops, &n);
    if (!g_cb) {
        if (!signal) { free(ops); return fence; }   // (carry_take keeps its effects for the commit that signals)
        if (!vka_ok() || vka_hung() || vka_cap_dry()) { vka_fence_cpu(signal, ops, n, post_run); return fence; }   // no GPU: its effects run at once
        // No command buffer on a live device (the slot's fence was not reached): an empty submission signals the value on the in-order queue, so its effects run and
        // the fence reads as done only after the work before it (done on the CPU, it marked that earlier work done while the GPU still ran it)
        uint64_t gt = gate_take();
        VkResult r = vka_submit_fence(VK_NULL_HANDLE, signal, VK_NULL_HANDLE, gt);
        if (gt) vka_qtrace(QT_GATE_SUB, S.serial, fence, gt, (uint32_t)r, 1, 0, 0, NULL);
        if (r) {
            static _Atomic int nred; if (atomic_fetch_add(&nred, 1) < 8) VRED("submission %llu without a command buffer: its signal %llu: %d", (unsigned long long)fence, (unsigned long long)signal, r);
            vka_qtrace(QT_SUBMIT_ERR, S.serial, fence, 0, (uint32_t)r, 0, 0, 0, NULL);
            // Nothing on the GPU will signal it: the host does, once the work queued before it is done (the last timeline value handed to the queue, the unsignalled
            // commits' own fences without resetting them, and any gate this submission carried so its event is not destroyed before opening), as vka_up_flush. Not done in
            // the hang time: not signalled, the completion thread finds the stall
            int idle = !vka_hung() && vka_wait_done(vka_fence_queued(), vka_hang_ns());
            for (unsigned i = 0; idle && i < VKA_NSLOT; i++) if (g_slot[i].vf_on) {
                VkResult wr = vk.vkWaitForFences(V.dev, 1, &g_slot[i].vf, VK_TRUE, vka_hang_ns());
                if (wr) { if (wr == VK_ERROR_DEVICE_LOST) vka_device_lost("slot fence"); idle = 0; }
            }
            VkSemaphore gs = gt ? vka_gate_sem() : VK_NULL_HANDLE;
            if (idle && gs) { VkResult vka_tl_wait(VkSemaphore s, uint64_t v, uint64_t timeout_ns); if (vka_tl_wait(gs, gt, vka_hang_ns())) idle = 0; }
            if (idle) {
                pthread_mutex_lock(&V.qmu);
                VkResult sr = vka_hung() ? VK_ERROR_DEVICE_LOST : vka_host_signal(V.tl, signal);
                if (!sr && signal > V.tl_queued) __atomic_store_n(&V.tl_queued, signal, __ATOMIC_RELEASE);
                pthread_mutex_unlock(&V.qmu);
                if (sr) { vka_fence_cpu(signal, ops, n, post_run); return fence; }   // (everything before it is done)
            }
        }
        vka_fence_post(signal, ops, n, post_run);
        return fence;
    }
    if (vka_crumbs_level() > 0) { pthread_mutex_lock(&g_crumb_mu); crumb_assign(g_crumb, CRUMB_N, g_crumb_unres, g_crumb_id, fence); pthread_mutex_unlock(&g_crumb_mu); g_crumb_open = 1; }   // the crumbs of this submission recorded before its fence was known
    vka_rp_end();
    vka_ub_carry_flush();   // DM_VK_UB_CARRY: uniform updates carried past the last pass, into guest RAM before the submission ends
    if (VKA_ENV("DM_VK_PARTLOG", 0) && g_nx) { char zb[400]; vka_rp_zstats(zb, sizeof zb); VLOG("last part of the submission of frame %llu: %llu draws%s", (unsigned long long)g_frame, (unsigned long long)(g_stat_draws - g_chunk_d0), zb); }
    vka_ub_flush();
    vka_disp_settle(g_cb);   // the submission's last dispatches before the steps below and the next submission's (vka_draw.c "Dispatch order")
    vka_rw_point(g_cb, 'e', 0, 0, 0); vka_rw_commit(fence);   // DM_VK_RANGE_WATCH: the bytes at the submission's end, logged once it is done
    if (vka_tex_writeback(g_cb)) wbf_note(fence);   // textures the GPU wrote (linear ones, and the rendered mips of block-linear ones), back into their storage for the CPU, before the host barrier
    vka_tex_pfb_commit(g_cb, fence);   // the texture IDs its shaders read through the pool: copied out for the host (the barrier below) and cleared
    vka_xfer_flush(g_cb, 3);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT};
    vk.vkCmdPipelineBarrier(g_cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    vka_crumb(g_cb, CR_PART_END, 0);
    if (vka_crumbs_level() > 0) { g_crumb_open = 0; g_crumb_unres = g_crumb_id + 1; }
    uint64_t tc0 = now_ns();
    vka_enc_stop();   // every call made: the command buffer is complete
    g_t_cm_enc += now_ns() - tc0;
    unsigned k = g_slot_k;
    if (g_slot_ts[k]) { g_part_draws[k][g_slot_parts[k] - 1] = (uint32_t)(g_stat_draws - g_chunk_d0); qf.write(g_cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_qp, k * QPS + 2 * (g_slot_parts[k] - 1) + 1); }
    vka_gp_commit(g_cb, fence);
    VkResult r = vk.vkEndCommandBuffer(g_cb);
    g_rec_ns += now_ns() - g_sub_t0;
    g_hrec[fence % NHREC] = (typeof(g_hrec[0])){fence, g_frame, S.serial, g_stat_draws - g_sub_draws0, g_stat_ops - g_sub_ops0, g_stat_skipped - g_sub_skip0, now_ns() - g_sub_t0, 0};
    vka_tex_gw_commit(fence);
    vka_floor_commit(tail);
    tc0 = now_ns();
    vka_up_flush(); vka_up_throttle();   // before the submission that may use what it made
    uint64_t tc1 = now_ns(); g_t_cm_up += tc1 - tc0;
    unsigned ks = g_slot_k;
    if (!signal && !g_slot[ks].vf) { VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; if (vk.vkCreateFence(V.dev, &fi, NULL, &g_slot[ks].vf)) g_slot[ks].vf = VK_NULL_HANDLE; }
    if (g_slot_ts[ks]) cal_submit(ks * QPS + 2 * (g_slot_parts[ks] - 1) + 1);
    vka_ind_check();   // DM_VK_IND_PEEK=4 (vka_draw.c): the last part's indirect arguments, as the GPU will read them
    uint64_t gt = gate_take();
    if (!r) r = vka_submit_fence(g_cb, signal, !signal ? g_slot[ks].vf : VK_NULL_HANDLE, gt);
    if (gt) vka_qtrace(QT_GATE_SUB, S.serial, fence, gt, (uint32_t)r, 1, 0, 0, NULL);
    if (!r && !signal && g_slot[ks].vf) g_slot[ks].vf_on = 1;   // (no fence made: the slot waits for the timeline, as a signalled one)
    g_t_cm_sub += now_ns() - tc1;
    g_hrec[fence % NHREC].sub_ns = now_ns();
    g_slot[g_slot_k].fence = fence;
    if (vka_nan_on() || vka_texstats_on()) vka_nan_commit(fence);
    vka_rt_retire(fence);
    vka_scratch_retire(fence);
    vka_memu_retire(fence);   // (mesh draws through compute: the submission's feedback)
    if (r) {
        static _Atomic int nred; if (atomic_fetch_add(&nred, 1) < 8) VRED("submission %llu: %d (its effects run without the GPU)", (unsigned long long)fence, r);
        vka_qtrace(QT_SUBMIT_ERR, S.serial, fence, 0, (uint32_t)r, 0, 0, 0, NULL);
        VkResult sr = VK_SUCCESS;
        // Later submissions and SyncWaits may wait for its value: an empty batch signals it once the GPU work queued before it is done. A host signal at once would pass
        // that work (an early SyncWait, scratch and staging reused while read; VUID-VkSemaphoreSignalInfo-value-03259), so the host signals only after the queue is idle
        if (signal) sr = vka_hung() ? VK_ERROR_DEVICE_LOST : vka_submit(VK_NULL_HANDLE, signal, 0, NULL, NULL, NULL, VK_NULL_HANDLE);
        if (signal && sr && !vka_hung()) {
            VRED_ONCE("submission %llu: its timeline value %llu not queued either (%d): signalled by the host once the queue is idle", (unsigned long long)fence, (unsigned long long)signal, sr);
            if (vka_queue_idle()) {
                pthread_mutex_lock(&V.qmu);
                sr = vka_hung() ? VK_ERROR_DEVICE_LOST : vka_host_signal(V.tl, signal);
                if (!sr && signal > V.tl_queued) __atomic_store_n(&V.tl_queued, signal, __ATOMIC_RELEASE);
                pthread_mutex_unlock(&V.qmu);
            }
            if (sr && !vka_hung()) vka_signal_failed(signal);
        }
        if (sr) { vka_fence_cpu(signal, ops, n, post_run); g_cb = VK_NULL_HANDLE; return fence; }
    }
    if (signal) vka_fence_post(signal, ops, n, post_run);
    if (atomic_load_explicit(&g_synclog, memory_order_relaxed) > 0)
        VLOG("sync sub: frame %llu fence %llu: %llu draws, %d parts, recorded %.2f-%.2f ms, queued", (unsigned long long)g_frame, (unsigned long long)fence,
             (unsigned long long)(g_stat_draws - g_sub_draws0), g_nx + 1, (g_sub_t0 % 1000000000000ull) / 1e6, ms_now());
    g_cb = VK_NULL_HANDLE;
    return fence;
}
uint64_t mtl_last_fence(void) { return vka_fence_last(); }
uint64_t vka_rp_fence(void) { return g_cur_fence ? g_cur_fence : vka_fence_last() + 1; }
// DM_VK_SYNCLOG=n (live): the next n of the game's blocking waits (the fence against the last reserved and the last queued, when the wait began and ended), and each
// submission's recording and queueing times (vka_rp_sub_commit), on one clock (ms): where a frame's wait goes. The count starts again when the value changes
static int synclog(void) { static int last; int v = VKA_ENV("DM_VK_SYNCLOG", 0); if (v != last) { last = v; atomic_store(&g_synclog, v); } return atomic_load(&g_synclog) > 0; }
int mtl_wait(uint64_t fence, uint64_t timeout_ns) {
    if (timeout_ns && vka_done() < fence && synclog()) {
        double t0 = ms_now(); int r = vka_wait_sync(fence, timeout_ns);
        char tn[20] = "?"; prctl(PR_GET_NAME, tn);   // the waiting thread (a game thread's name: which of them the GPU holds)
        if (atomic_fetch_sub(&g_synclog, 1) > 0) VLOG("sync wait: frame %llu fence %llu (last reserved %llu, queued %llu, done %s): %.2f-%.2f ms, %.2f ms, thread '%s'", (unsigned long long)g_frame, (unsigned long long)fence,
                                                (unsigned long long)vka_fence_last(), (unsigned long long)vka_fence_queued(), r ? "yes" : "timeout", t0, ms_now(), ms_now() - t0, tn);
        return r;
    }
    return vka_wait_sync(fence, timeout_ns);
}
int mtl_wait_acq(uint64_t fence, uint64_t timeout_ns) { return vka_wait_done(fence, timeout_ns); }
void mtl_finish(void) { vka_wait_done(vka_fence_last(), UINT64_MAX); }
void mtl_present_flush(void);
void vka_pso_pause(int on);
void mtl_drain(void) { vka_pso_pause(1); vka_pso_save(1); mtl_present_flush(); mtl_finish(); if (vka_ok()) vka_queue_idle(); }

// ---------- Buffers ----------
static void buf_copy(uint64_t src, uint64_t dst, uint64_t n) {
    vka_tex_gw_copy(src, dst, n);
    if (nvn_dirty_wb_active()) nvn_dirty_wb_read_k((const void *)(uintptr_t)src, (size_t)n, vka_sub_n(), WBK_COPYSRC);   // DM_NVN_WB: the source is read in place when the copy runs
    while (n) {
        VkBuffer sb, db; VkDeviceSize so, dof;
        uint64_t a = vka_addr_run_need(src, n, &sb, &so, "a buffer copy's source"), b = vka_addr_run_need(dst, n, &db, &dof, "a buffer copy's destination"), k = a < b ? a : b;
        if (!k) { static _Atomic int nr; if (atomic_fetch_add(&nr, 1) < 8) VRED("buffer copy %#llx → %#llx (%llu bytes): %s is not in placed guest RAM", (unsigned long long)src, (unsigned long long)dst, (unsigned long long)n, a ? "the destination" : "the source"); return; }
        VkBufferCopy c = {so, dof, k}; vk.vkCmdCopyBuffer(g_cb, sb, db, 1, &c);
        src += k; dst += k; n -= k;
    }
}
static void buf_fill(uint64_t dst, uint64_t n, uint32_t value) {
    vka_tex_gw_fill(dst, n, value);
    if ((dst | n) & 3) { VRED_ONCE("buffer fill at %#llx of %llu bytes is not 4-byte aligned", (unsigned long long)dst, (unsigned long long)n); return; }
    while (n) {
        VkBuffer b; VkDeviceSize o; uint64_t k = vka_addr_run_need(dst, n, &b, &o, "a buffer fill");
        if (!k) { VRED_ONCE("buffer fill at %#llx is not in placed guest RAM", (unsigned long long)dst); return; }
        vk.vkCmdFillBuffer(g_cb, b, o, k & ~3ull, value); dst += k; n -= k;
    }
}
static void buf_update(const void *data, uint64_t dst, uint64_t n) {   // inline data, in GPU order: through scratch memory
    vka_tex_gw_update(dst, n, data);
    vka_span s; if (!n || !vka_scratch(n, 16, &s)) return;
    memcpy(s.ptr, data, n);
    for (uint64_t done = 0; done < n;) {
        VkBuffer b; VkDeviceSize o; uint64_t k = vka_addr_run_need(dst + done, n - done, &b, &o, "an inline buffer update");
        if (!k) { VRED_ONCE("inline buffer update at %#llx is not in placed guest RAM", (unsigned long long)(dst + done)); return; }
        VkBufferCopy c = {s.off + done, o, k}; vk.vkCmdCopyBuffer(g_cb, s.buf, b, 1, &c); done += k;
    }
}

// ---------- Clears ----------
static float srgb_enc(float c) { c = c < 0 ? 0 : c > 1 ? 1 : c; return c <= 0.0031308f ? 12.92f * c : 1.055f * powf(c, 1 / 2.4f) - 0.055f; }
static VkClearColorValue color_value(const vka_fmt *f, const float rgba[4]) {
    VkClearColorValue v;
    for (int i = 0; i < 4; i++) {
        if (f->kind == 1) v.uint32[i] = (uint32_t)rgba[i];
        else if (f->kind == 2) v.int32[i] = (int32_t)rgba[i];
        else v.float32[i] = f->srgb && i < 3 ? srgb_enc(rgba[i]) : rgba[i];
    }
    if (f->rb) { float r = v.float32[0]; v.float32[0] = v.float32[2]; v.float32[2] = r; }   // (vka_rb.h)
    return v;
}
static void level_size(const vka_img *im, uint32_t lv, uint32_t *w, uint32_t *h) { *w = im->w >> lv ? im->w >> lv : 1; *h = im->h >> lv ? im->h >> lv : 1; }
static void rt_range(const vka_img *im, const view_t *v, int has_v, uint32_t *lv, uint32_t *l0, uint32_t *nl) {
    *lv = has_v && v->set_levels ? v->base_level : 0;
    *l0 = has_v && v->set_layers ? v->min_layer : 0;
    if (!vka_img_lv(im, lv)) { *lv = im->levels; *nl = 0; return; }   // a level the image leaves out (a sparse texture's unmapped levels)
    uint32_t all = vka_img_slices(im, *lv);
    *nl = has_v && v->set_layers && v->nlayers ? v->nlayers : all - (*l0 < all ? *l0 : 0);
    if (*l0 + *nl > all) *nl = *l0 < all ? all - *l0 : 0;
}
// A clear of part of a level: one dynamic-rendering pass over the attachment, vkCmdClearAttachments in the rectangle. A depth / stencil clear of the whole level (the
// DM_VK_DS_CLEAR_PASS route of vka_clear_outside) clears by its load op instead: CLEAR on the aspects cleared, LOAD on the other one (depth and stencil attachments apart)
static int clear_rect(vka_img *im, VkFormat fmt, VkImageAspectFlags asp, uint32_t lv, uint32_t l0, uint32_t nl, VkRect2D rc, const VkClearValue *val) {
    int color = asp == VK_IMAGE_ASPECT_COLOR_BIT;
    if (!(im->usage & (color ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))) {
        VRED_ONCE("partial clear of a texture that cannot be an attachment (serial %llu format %#x)", (unsigned long long)im->serial, im->d.format); return 0; }
    VkImageView view = vka_view(im, fmt, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, im->aspect, lv, 1, l0, nl, NULL);
    if (!view) return 0;
    uint32_t w, h; level_size(im, lv, &w, &h);
    int all = !color && !rc.offset.x && !rc.offset.y && rc.extent.width == w && rc.extent.height == h;
    VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE},
                              da = a, sa = a;
    if (all && (asp & VK_IMAGE_ASPECT_DEPTH_BIT)) { da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; da.clearValue.depthStencil = val->depthStencil; }
    if (all && (asp & VK_IMAGE_ASPECT_STENCIL_BIT)) { sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; sa.clearValue.depthStencil = val->depthStencil; }
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = nl, .colorAttachmentCount = color, .pColorAttachments = color ? &a : NULL,
                          .pDepthAttachment = im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? &da : NULL, .pStencilAttachment = im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT ? &sa : NULL};
    vk.vkCmdBeginRendering(g_cb, &ri);
    if (!all) { VkClearAttachment ca = {asp, 0, *val}; VkClearRect cr = {rc, 0, nl}; vk.vkCmdClearAttachments(g_cb, 1, &ca, 1, &cr); }
    vk.vkCmdEndRendering(g_cb);
    return 1;
}
static int scissored(const vka_img *im, uint32_t lv, VkRect2D *rc) {   // 1 = the scissor leaves part of the level out; rc = what is left (may be empty)
    uint32_t w, h; level_size(im, lv, &w, &h);
    *rc = (VkRect2D){{0, 0}, {w, h}};
    if (!S.has_sc) return 0;
    int64_t x0 = S.sc.x > 0 ? S.sc.x : 0, y0 = S.sc.y > 0 ? S.sc.y : 0, x1 = (int64_t)S.sc.x + S.sc.w, y1 = (int64_t)S.sc.y + S.sc.h;
    if (x1 > w) x1 = w; if (y1 > h) y1 = h;
    if (x1 <= x0 || y1 <= y0) { rc->extent = (VkExtent2D){0, 0}; return 1; }
    *rc = (VkRect2D){{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    return !(x0 == 0 && y0 == 0 && x1 == w && y1 == h);
}
// Clears of the bound targets go into the render pass over them (vka_rp_clear): the title's 63 draws took 59 passes when each clear and rebinding ended the pass. Outside a
// pass otherwise (vka_clear_outside); DM_VK_PASS_CLEARS=0 keeps them all outside
static int clear_in_pass(const vka_pclear *c) {
    int on = VKA_ENV("DM_VK_PASS_CLEARS", 1);
    if (on && vka_rp_clear(&S.rt, S.has_rt, &S.d, c)) { g_n_pclear++; return 1; }
    vka_rp_end();
    return 0;
}
void vka_clear_outside(const vka_pclear *c) {
    vka_img *im = c->im; VkClearValue val = c->out; int xfer = 0;
    int transfer = c->whole, recorded = 1;
    if (c->ci >= 0) {
        int is3d = im->d.target == NVN_TEXTURE_TARGET_3D, some = is3d && (c->l0 || c->nl < vka_img_slices(im, c->lv));   // some of a 3D texture's slices: through a 2D-array view of them
        transfer = transfer && c->fmt == im->f.vk && !some;
        if (transfer) {
            VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, c->lv, 1, is3d ? 0 : c->l0, is3d ? 1 : c->nl};
            vk.vkCmdClearColorImage(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &val.color, 1, &rg); xfer = 1;
        } else recorded = clear_rect(im, c->fmt, VK_IMAGE_ASPECT_COLOR_BIT, c->lv, c->l0, c->nl, c->rc, &val);
    } else {
        // DM_VK_DS_CLEAR_PASS (live; default 1 on Qualcomm's driver, driver ID 8, else 0): a whole depth / stencil clear goes through a render pass whose load op clears it
        // (clear_rect) instead of vkCmdClearDepthStencilImage. On Adreno 830 that transfer clear left the low-resolution depth (LRZ) of the last pass that cleared the image
        // in place (1.0), and the next reverse-Z pass loading the image (cleared to 0.0) culled every draw against it (docs/reference/rendering.md)
        int rp_ds = VKA_ENV("DM_VK_DS_CLEAR_PASS", V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY) != 0;
        transfer = c->whole && (!rp_ds || !(im->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) || im->d.target == NVN_TEXTURE_TARGET_3D);
        if (transfer) { VkImageSubresourceRange rg = {c->asp, c->lv, 1, c->l0, c->nl}; vk.vkCmdClearDepthStencilImage(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &val.depthStencil, 1, &rg); xfer = 1; }
        else recorded = clear_rect(im, im->f.vk, c->asp, c->lv, c->l0, c->nl, c->rc, &val);
    }
    if (recorded && c->whole && c->fmt == im->f.vk) vka_tex_cleared(im, c->asp, c->lv, c->l0, c->nl);
    if (xfer && VKA_ENV("DM_VK_XFER_BAR", vka_xfer_bar_def())) vka_xfer_barrier(g_cb);   // (PowerVR default: the transfer-only barrier)
    else {
        VkPipelineStageFlags stage = transfer ? VK_PIPELINE_STAGE_TRANSFER_BIT : c->ci >= 0 ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                    : VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        VkAccessFlags access = transfer ? VK_ACCESS_TRANSFER_WRITE_BIT : c->ci >= 0 ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                    : VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        vka_barrier_stages(g_cb, stage, access, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    }
    vka_dc_note_clear(im, c->ci >= 0 ? VK_IMAGE_ASPECT_COLOR_BIT : c->asp, c->whole);
}
static void clear_color(const p_clear_color *c) {
    vka_rp_prep_clear(&S.rt, S.has_rt, c->index);
    if (S.rc_skip) return;
    if (!S.has_rt || c->index < 0 || c->index >= S.rt.n || c->index >= 8 || !S.rt.color[c->index]) { VRED_ONCE("color clear of target %d, which is not bound", c->index); return; }
    if (!c->mask) return;
    const tex_t *t = S.rt.color[c->index]; const view_t *v = &S.rt.cview[c->index]; int hv = S.rt.has_cview[c->index];
    vka_img *im = vka_tex_get(t, g_cb); vka_fmt f;
    if (!im || !vka_fmt_of(hv && v->set_format ? v->format : t->d.format, &f)) return;
    if (f.kind >= 3) { VRED_ONCE("color clear of a depth texture (format %#x)", t->d.format); return; }
    if ((c->mask & 0xf) != 0xf) { VRED_ONCE("color clear with channel mask %#x is not on Vulkan yet (needs a pipeline): skipped", c->mask); return; }
    if (!vka_tex_own(im, g_cb)) return;
    uint32_t lv, l0, nl; rt_range(im, v, hv, &lv, &l0, &nl);
    if (lv >= im->levels || !nl) return;
    VkRect2D rc; int part = scissored(im, lv, &rc);
    if (!rc.extent.width) return;
    vka_fmt fl = f; fl.srgb = 0;   // in a pass the attachment is the sRGB view: the clear colour stays linear there
    vka_pclear pc = {c->index, im, f.vk, VK_IMAGE_ASPECT_COLOR_BIT, lv, l0, nl, rc, !part, {.color = color_value(&f, c->rgba)}, {.color = color_value(&fl, c->rgba)}};
    vka_img_written(im); g_stat_ops++;
    int inpass = clear_in_pass(&pc); if (!inpass) vka_clear_outside(&pc);
    if (g_rcl > 0 && im->d.target == NVN_TEXTURE_TARGET_3D) { g_rcl--; VLOG("rc 3d clear: frame %llu serial %llu %ux%ux%u fmt %#x level %u slices %u+%u of %u, %s, %s, rgba %g %g %g %g", (unsigned long long)g_frame, (unsigned long long)im->serial,
        im->w, im->h, vka_img_slices(im, 0), t->d.format, lv, l0, nl, vka_img_slices(im, lv), part ? "scissored" : "whole", inpass ? "in the pass" : "outside", c->rgba[0], c->rgba[1], c->rgba[2], c->rgba[3]); }   // DM_VK_RC_LOG
}
// A stencil clear with a write mask (agl clears single stencil bits it uses as masks): Vulkan's clears write every bit, so it is a draw. A full-viewport triangle (the present's
// rotation vertex shader, no fragment shader) with the stencil test always passing, REPLACE with the reference = the clear value, and the clear's write mask as the dynamic
// write mask; depth untouched. One pipeline per depth-stencil format and sample count
static struct { VkFormat f; uint32_t samples; VkPipeline p; } g_smc[8]; static int g_nsmc; static VkPipelineLayout g_smc_lay; static VkShaderModule g_smc_vs;
static VkPipeline smc_pipeline(const vka_img *im) {
    for (int i = 0; i < g_nsmc; i++) if (g_smc[i].f == im->f.vk && g_smc[i].samples == im->samples) return g_smc[i].p;
    if (g_nsmc == 8) return VK_NULL_HANDLE;
    VkResult r = 0;
    if (!g_smc_lay) {
        VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT, 0, 6 * sizeof(float)};
        VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
        VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_rot_vert, .pCode = vka_rot_vert};
        if ((r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_smc_lay)) || (r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &g_smc_vs))) { VRED("masked stencil clear: layout / shader %d", r); return VK_NULL_HANDLE; }
    }
    VkPipelineShaderStageCreateInfo st = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = g_smc_vs, .pName = "main"};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = (VkSampleCountFlagBits)im->samples};
    VkStencilOpState so = {VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_COMPARE_OP_ALWAYS, 0xff, 0, 0};
    VkPipelineDepthStencilStateCreateInfo dss = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .stencilTestEnable = VK_TRUE, .front = so, .back = so};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkDynamicState dyn[4] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 4, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .depthAttachmentFormat = im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? im->f.vk : VK_FORMAT_UNDEFINED, .stencilAttachmentFormat = im->f.vk};
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rci, .stageCount = 1, .pStages = &st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &dss, .pColorBlendState = &cb, .pDynamicState = &ds, .layout = g_smc_lay};
    VkPipeline p = VK_NULL_HANDLE;
    if ((r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p))) { VRED_ONCE("masked stencil clear pipeline (format %d): %d", im->f.vk, r); return VK_NULL_HANDLE; }
    g_smc[g_nsmc++] = (typeof(g_smc[0])){im->f.vk, im->samples, p};
    return p;
}
static void stencil_masked(vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl, VkRect2D rc, uint32_t mask, uint32_t value) {
    VkPipeline p = smc_pipeline(im);
    if (!p || !(im->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) { VRED_ONCE("stencil clear with write mask %#x: no pipeline, stencil left", mask); return; }
    vka_dc_note_read(im, im->aspect);   // LOAD_OP_LOAD preserves unmasked stencil bits and depth (DM_VK_STORE_DC>=5)
    uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1;
    for (uint32_t l = l0; l < l0 + nl; l++) {   // a layer at a time: the vertex shader writes no layer
        VkImageView view = vka_view(im, im->f.vk, VK_IMAGE_VIEW_TYPE_2D, im->aspect, lv, 1, l, 1, NULL);
        if (!view) return;
        VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1,
                              .pDepthAttachment = im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? &a : NULL, .pStencilAttachment = &a};
        vk.vkCmdBeginRendering(g_cb, &ri);
        float pc[6] = {0};
        VkViewport v = {0, 0, (float)w, (float)h, 0, 1};
        vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vk.vkCmdPushConstants(g_cb, g_smc_lay, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, pc);
        vk.vkCmdSetViewport(g_cb, 0, 1, &v); vk.vkCmdSetScissor(g_cb, 0, 1, &rc);
        vk.vkCmdSetStencilWriteMask(g_cb, VK_STENCIL_FACE_FRONT_AND_BACK, mask); vk.vkCmdSetStencilReference(g_cb, VK_STENCIL_FACE_FRONT_AND_BACK, value);
        vk.vkCmdDraw(g_cb, 3, 1, 0, 0);
        vk.vkCmdEndRendering(g_cb);
    }
    vka_dyn_invalidate();   // its pipeline's static state replaced the draws' dynamic state
}
static void clear_ds(const p_clear_ds *c) {
    vka_rp_prep_clear(&S.rt, S.has_rt, -1);
    if (S.rc_skip || !S.has_rt || !S.rt.depth) return;
    vka_img *im = vka_tex_get(S.rt.depth, g_cb);
    if (!im || im->f.kind < 3) return;
    if (!vka_tex_own(im, g_cb)) return;
    VkImageAspectFlags asp = 0; unsigned sm = (unsigned)c->stencil_mask & 0xff;
    if (c->depth_mask && (im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) asp |= VK_IMAGE_ASPECT_DEPTH_BIT;
    int masked = sm && sm != 0xff && (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT);   // drawn (stencil_masked)
    if (sm == 0xff && (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT)) asp |= VK_IMAGE_ASPECT_STENCIL_BIT;
    if (!asp && !masked) return;
    uint32_t lv, l0, nl; rt_range(im, &S.rt.dview, S.rt.has_dview, &lv, &l0, &nl);
    if (lv >= im->levels || !nl) return;
    VkRect2D rc; int part = scissored(im, lv, &rc);
    if (!rc.extent.width) return;
    VkClearValue val = {.depthStencil = {c->depth, (uint32_t)c->stencil & 0xff}};
    vka_pclear pc = {-1, im, im->f.vk, asp, lv, l0, nl, rc, !part, val, val};
    if (!masked && asp && clear_in_pass(&pc)) { vka_img_written(im); g_stat_ops++; return; }
    vka_rp_end();
    if (masked) { stencil_masked(im, lv, l0, nl, rc, sm, (uint32_t)c->stencil & 0xff); vka_img_written(im); g_stat_ops++; vka_barrier(g_cb); if (!asp) return; }
    vka_clear_outside(&pc);
    vka_img_written(im); g_stat_ops++;
}
static void clear_tex(const p_clear_tex *c) {
    if (S.rc_skip || !c->tex) return;
    vka_img *im = vka_tex_get(c->tex, g_cb); vka_fmt f;
    if (!im || !vka_fmt_of(c->has_view && c->view.set_format ? c->view.format : c->tex->d.format, &f)) return;
    if (f.kind >= 3) { VRED_ONCE("ClearTexture of a depth / stencil texture (format %#x)", c->tex->d.format); return; }
    if ((c->mask & 0xf) != 0xf) { if (c->mask & 0xf) VRED_ONCE("ClearTexture with channel mask %#x is not on Vulkan yet: skipped", c->mask); return; }
    if (!vka_tex_own(im, g_cb)) return;
    uint32_t lv = c->has_view && c->view.set_levels ? c->view.base_level : 0, l0 = (c->has_view && c->view.set_layers ? c->view.min_layer : 0) + (uint32_t)c->r.zoffset, nl = c->r.depth > 0 ? (uint32_t)c->r.depth : 1;
    if (!vka_img_lv(im, &lv)) return;
    uint32_t all = vka_img_slices(im, lv); int is3d = im->d.target == NVN_TEXTURE_TARGET_3D;
    if (l0 >= all) return; if (l0 + nl > all) nl = all - l0;
    uint32_t w, h; level_size(im, lv, &w, &h);
    VkClearValue val;
    if (c->is_uint) for (int i = 0; i < 4; i++) val.color.uint32[i] = c->c.u[i]; else val.color = color_value(&f, c->c.f);
    int xfer = 0;
    if (c->r.xoffset == 0 && c->r.yoffset == 0 && (uint32_t)c->r.width >= w && (uint32_t)c->r.height >= h && f.vk == im->f.vk && (!is3d || (!l0 && nl == all))) {
        VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, lv, 1, is3d ? 0 : l0, is3d ? 1 : nl}; vk.vkCmdClearColorImage(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &val.color, 1, &rg); xfer = 1;
        vka_tex_cleared(im, VK_IMAGE_ASPECT_COLOR_BIT, lv, l0, nl);
    } else clear_rect(im, f.vk, VK_IMAGE_ASPECT_COLOR_BIT, lv, l0, nl, (VkRect2D){{c->r.xoffset, c->r.yoffset}, {(uint32_t)c->r.width, (uint32_t)c->r.height}}, &val);
    if (g_rcl > 0 && is3d) { g_rcl--; VLOG("rc 3d cleartexture: frame %llu serial %llu %ux%ux%u fmt %#x level %u slices %u+%u of %u, rect %d,%d %dx%d, %s, value %08x %08x %08x %08x", (unsigned long long)g_frame, (unsigned long long)im->serial,
        im->w, im->h, vka_img_slices(im, 0), c->tex->d.format, lv, l0, nl, all, c->r.xoffset, c->r.yoffset, c->r.width, c->r.height, f.vk == im->f.vk ? "own format" : "view format", val.color.uint32[0], val.color.uint32[1], val.color.uint32[2], val.color.uint32[3]); }   // DM_VK_RC_LOG
    vka_img_written(im); g_stat_ops++;
    if (xfer && VKA_ENV("DM_VK_XFER_BAR", vka_xfer_bar_def())) vka_xfer_barrier(g_cb); else vka_barrier(g_cb);
    vka_dc_note_clear(im, VK_IMAGE_ASPECT_COLOR_BIT, xfer);
}

// ---------- Copies ----------
static const uint32_t d24s8_words[] =
#include "pack_d24s8_words.h"
;
static VkPipeline g_d24s8_pipe;
static VkPipelineLayout g_d24s8_layout;
static VkDescriptorSetLayout g_d24s8_set;

static int d24s8_pipeline(void) {
    static int tried;
    if (tried) return g_d24s8_pipe != VK_NULL_HANDLE;
    tried = 1;
    VkDescriptorSetLayoutBinding bindings[3];
    for (uint32_t i = 0; i < 3; i++)
        bindings[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 3, .pBindings = bindings};
    VkDescriptorSetLayout descriptors = VK_NULL_HANDLE;
    VkShaderModule module = VK_NULL_HANDLE;
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 3 * sizeof(uint32_t)};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &descriptors, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    VkShaderModuleCreateInfo sm = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof d24s8_words, .pCode = d24s8_words};
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &descriptors);
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &pl, NULL, &g_d24s8_layout);
    if (!r) r = vk.vkCreateShaderModule(V.dev, &sm, NULL, &module);
    if (!r) {
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main"},
            .layout = g_d24s8_layout};
        r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_d24s8_pipe);
    }
    if (module) vk.vkDestroyShaderModule(V.dev, module, NULL);
    if (!r) g_d24s8_set = descriptors;
    else if (descriptors) vk.vkDestroyDescriptorSetLayout(V.dev, descriptors, NULL);
    if (r && g_d24s8_layout) vk.vkDestroyPipelineLayout(V.dev, g_d24s8_layout, NULL);
    return !r && g_d24s8_pipe;
}

// Vulkan copies the aspects as separate planes. Pack NVN's depth-in-high-bits
// words in scratch, then copy only the active bytes of each guest row.
static void copy_d24s8(const p_copy_b2t *c, vka_img *im, unsigned lv, unsigned l0, int is3d, unsigned nz, int64_t rs, int64_t is) {
    uint32_t width = (uint32_t)c->r.width, height = (uint32_t)c->r.height;
    uint32_t mw, mh;
    level_size(im, lv, &mw, &mh);
    uint32_t md = im->depth >> lv;
    if (!md) md = 1;
    uint32_t x = (uint32_t)c->r.xoffset, y = (uint32_t)c->r.yoffset, z0 = (uint32_t)c->r.zoffset;
    uint64_t first = is3d ? z0 : (uint64_t)l0 + z0;
    if (x > mw || y > mh || width > mw - x || height > mh - y ||
        first + nz > (is3d ? md : im->layers)) {
        VRED_ONCE("D24S8 readback region exceeds the image subresource");
        return;
    }
    uint64_t rows = (uint64_t)height * nz, bytes_per_row = (uint64_t)width * 4;
    uint32_t gx = (width + 7) / 8;
    if (rows > UINT32_MAX || gx > V.props.limits.maxComputeWorkGroupCount[0] ||
        (rows + 7) / 8 > V.props.limits.maxComputeWorkGroupCount[1] ||
        rows > V.sb_range / bytes_per_row) {
        VRED_ONCE("D24S8 readback exceeds the compute or storage-buffer limits");
        return;
    }
    uint64_t row = rs ? (uint64_t)rs : bytes_per_row;
    if (rs < 0 || row < bytes_per_row || row > UINT64_MAX / height) {
        VRED_ONCE("D24S8 readback has an invalid row stride");
        return;
    }
    uint64_t slice = (height - 1) * row + bytes_per_row;
    uint64_t image = is ? (uint64_t)is : row * height;
    if (nz > 1 && (is < 0 || image < slice || image > (UINT64_MAX - slice) / (nz - 1))) {
        VRED_ONCE("D24S8 readback has an invalid image stride");
        return;
    }
    uint64_t span = (nz - 1) * image + slice;
    VkBuffer dst;
    VkDeviceSize off;
    if (span > UINT64_MAX - c->src) {
        VRED_ONCE("D24S8 readback destination range overflows");
        return;
    }
    if (vka_addr_run_need(c->src, span, &dst, &off, "a D24S8 readback's destination") != span) {
        VRED_ONCE("D24S8 readback destination is not in placed guest RAM");
        return;
    }
    if (!d24s8_pipeline()) {
        VRED_ONCE("D24S8 readback could not create its compute pipeline");
        return;
    }
    // Use one set per copy, including on devices without push descriptors.
    VkDescriptorSet set = vka_draw_set_alloc(g_d24s8_set);
    if (!set) return;
    VkDeviceSize bytes = rows * bytes_per_row, stencil_bytes = ((bytes / 4) + 3) & ~(VkDeviceSize)3;
    VkDeviceSize align = V.sb_align > 4 ? V.sb_align : 4;
    vka_span depth, stencil, packed;
    if (!vka_scratch(bytes, align, &depth) || !vka_scratch(stencil_bytes, align, &stencil) ||
        !vka_scratch(bytes, align, &packed)) return;

    VkBufferImageCopy copy = {.bufferOffset = depth.off,
        .imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, lv, is3d ? 0 : (uint32_t)first, is3d ? 1 : nz},
        .imageOffset = {c->r.xoffset, c->r.yoffset, is3d ? c->r.zoffset : 0},
        .imageExtent = {width, height, is3d ? nz : 1}};
    vk.vkCmdCopyImageToBuffer(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, depth.buf, 1, &copy);
    copy.bufferOffset = stencil.off;
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
    vk.vkCmdCopyImageToBuffer(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, stencil.buf, 1, &copy);
    vka_barrier(g_cb);

    VkDescriptorBufferInfo buffers[3] = {{depth.buf, depth.off, bytes}, {stencil.buf, stencil.off, stencil_bytes}, {packed.buf, packed.off, bytes}};
    VkWriteDescriptorSet writes[3];
    for (uint32_t i = 0; i < 3; i++)
        writes[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = i,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffers[i]};
    uint32_t params[] = {width, (uint32_t)rows, im->f.vk == VK_FORMAT_D32_SFLOAT_S8_UINT};
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_d24s8_pipe);
    vk.vkUpdateDescriptorSets(V.dev, 3, writes, 0, NULL);
    vk.vkCmdBindDescriptorSets(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_d24s8_layout, 0, 1, &set, 0, NULL);
    vk.vkCmdPushConstants(g_cb, g_d24s8_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof params, params);
    vk.vkCmdDispatch(g_cb, gx, (uint32_t)((rows + 7) / 8), 1);
    vka_dyn_invalidate();
    vka_barrier(g_cb);

    vka_tex_gw_opaque(c->src, span);
    if (row == bytes_per_row && image == row * height) {
        VkBufferCopy region = {packed.off, off, bytes};
        vk.vkCmdCopyBuffer(g_cb, packed.buf, dst, 1, &region);
    } else {
        for (unsigned z = 0; z < nz; z++) for (uint32_t y = 0; y < height; y++) {
            VkBufferCopy region = {packed.off + ((uint64_t)z * height + y) * bytes_per_row, off + z * image + y * row, bytes_per_row};
            vk.vkCmdCopyBuffer(g_cb, packed.buf, dst, 1, &region);
        }
    }
    g_stat_ops++;
    vka_barrier(g_cb);
}

static VkImageAspectFlags copy_aspect(const vka_img *im, const char *what) {
    if (im->f.kind == 0 || im->f.kind == 1 || im->f.kind == 2) return VK_IMAGE_ASPECT_COLOR_BIT;
    if (im->f.vk == VK_FORMAT_D16_UNORM || im->f.vk == VK_FORMAT_D32_SFLOAT) return VK_IMAGE_ASPECT_DEPTH_BIT;
    if (im->f.vk == VK_FORMAT_S8_UINT) return VK_IMAGE_ASPECT_STENCIL_BIT;
    VRED_ONCE("%s of a packed depth-stencil texture (format %#x) is not on Vulkan yet: NVN's buffer layout interleaves what Vulkan copies by aspect", what, im->d.format);
    return 0;
}
// Buffer ↔ texture: c->src is the buffer's guest address. Rows are SetCopyRowStride bytes apart (tightly packed without it), layers / slices SetCopyImageStride
static void copy_bt(const p_copy_b2t *c, int to_tex, uint32_t size) {
    // The strides the copy carries (hle_nvn.c rec_copy); S: OP_COPY_STRIDE of an older capture. Unread on Android until 2026-11-23 (copies ran tightly packed)
    const p_copy_strides *cs = copy_strides(c, size); int64_t rs = cs ? cs->row : S.copy_stride, is = cs ? cs->image : S.copy_img_stride;
    if (!c->tex) return;
    vka_img *im = vka_tex_get(c->tex, g_cb);
    if (!im) return;
    if (to_tex && !vka_tex_own(im, g_cb)) return;
    if (im->samples > 1) { VRED_ONCE("buffer copy of a multisampled texture"); return; }
    const vka_fmt *f = &im->f;
    unsigned lv = c->has_view && c->view.set_levels ? c->view.base_level : 0, l0 = c->has_view && c->view.set_layers ? c->view.min_layer : 0;
    vka_tex_soft_copy(im, to_tex ? (int)lv : -1, g_cb);   // (a soft texture copied from, or into at level 0: made whole first)
    if (!vka_img_lv(im, &lv) || c->r.width <= 0 || c->r.height <= 0) return;
    int is3d = im->depth > 1 || c->tex->d.target == NVN_TEXTURE_TARGET_3D, nz = c->r.depth > 0 ? c->r.depth : 1;
    if (!to_tex && im->d.format == NVN_FORMAT_DEPTH24_STENCIL8) {
        im->sampled_read = 1; if (im->par) im->par->sampled_read = 1;
        vka_dc_note_read(im, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
        copy_d24s8(c, im, lv, l0, is3d, (unsigned)nz, rs, is);
        return;
    }
    VkImageAspectFlags asp = copy_aspect(im, to_tex ? "buffer → texture copy" : "texture → buffer copy"); if (!asp) return;
    size_t row = rs ? (size_t)rs : (size_t)((c->r.width + f->bw - 1) / f->bw) * f->bpb, rows = (size_t)(c->r.height + f->bh - 1) / f->bh;
    size_t img = is ? (size_t)is : row * rows;
    if (row % f->bpb) { VRED_ONCE("buffer copy row stride %zu is not a whole number of %u-byte blocks", row, f->bpb); return; }
    uint64_t span = img * (size_t)(nz - 1) + row * (rows - 1) + (size_t)((c->r.width + f->bw - 1) / f->bw) * f->bpb;
    VkBuffer b; VkDeviceSize o;
    int in_guest = vka_addr(c->src, span, &b, &o, NULL);
    if (!to_tex && VKA_ENV("DM_VK_SYNC_DIAG", 0)) {
        atomic_fetch_add_explicit(&g_sdiag.t2b_bytes, span, memory_order_relaxed);
        if (in_guest) atomic_fetch_add_explicit(&g_sdiag.t2b_guest, 1, memory_order_relaxed);
    }
    if (!in_guest) { static _Atomic int nr; if (atomic_fetch_add(&nr, 1) < 8) VRED("%s at %#llx (%llu bytes) is not in placed guest RAM", to_tex ? "buffer → texture copy source" : "texture → buffer copy destination", (unsigned long long)c->src, (unsigned long long)span); return; }
    if (!to_tex) { im->sampled_read = 1; if (im->par) im->par->sampled_read = 1; vka_dc_note_read(im, asp); }
    vka_span s = {0}; VkDeviceSize al = asp == VK_IMAGE_ASPECT_COLOR_BIT ? (f->bpb % 4 == 0 ? f->bpb : f->bpb % 2 == 0 ? 2 * f->bpb : 4 * f->bpb) : 4;   // a whole block and a multiple of 4
    const p_copy_kept *k = to_tex ? copy_kept(c) : NULL;
    if (k) {   // the recording kept the source bytes (hle_nvn.c copy_keep), as the game reuses its staging block at once: upload them, tightly packed, from scratch memory
        size_t wb = (size_t)((c->r.width + f->bw - 1) / f->bw) * f->bpb, kr = (size_t)k->row, ki = (size_t)k->img;
        if (kr < wb || ki * (size_t)(nz - 1) + kr * (rows - 1) + wb > k->n) {
            VRED_ONCE("kept buffer → texture copy: %llu bytes (row %zu, image %zu) do not cover a %dx%dx%d region of %zu-byte rows", (unsigned long long)k->n, kr, ki, c->r.width, c->r.height, nz, wb);
            return;
        }
        if (!vka_scratch(wb * rows * (size_t)nz, al * 16, &s)) return;
        for (int z = 0; z < nz; z++) for (size_t y = 0; y < rows; y++) memcpy(s.ptr + (z * rows + y) * wb, k->data + z * ki + y * kr, wb);
        b = s.buf; o = s.off; row = wb; img = wb * rows;
    } else {
        const char *why = to_tex ? "a buffer → texture copy's source" : "a texture → buffer copy's destination";
        if (!span || vka_addr_run_need(c->src, span, &b, &o, why) != span) {
            static _Atomic int nr;
            if (atomic_fetch_add(&nr, 1) < 8)
                VRED("%s at %#llx (%llu bytes) is not in placed guest RAM", why, (unsigned long long)c->src, (unsigned long long)span);
            return;
        }
    }
    int bounce = o % al != 0 || (img % row) != 0;   // Vulkan wants block-aligned offsets and layers a whole number of rows apart
    if (bounce) {
        size_t wb = (size_t)((c->r.width + f->bw - 1) / f->bw) * f->bpb;
        if (!vka_scratch(wb * rows * (size_t)nz, al * 16, &s)) return;
        if (to_tex) for (int z = 0; z < nz; z++) for (size_t y = 0; y < rows; y++) { VkBufferCopy bc = {o + z * img + y * row, s.off + (z * rows + y) * wb, wb}; vk.vkCmdCopyBuffer(g_cb, b, s.buf, 1, &bc); }
        if (to_tex) { if (VKA_ENV("DM_VK_XFER_BAR", vka_xfer_bar_def())) vka_xfer_barrier(g_cb); else vka_barrier(g_cb); }
        row = wb; img = wb * rows;
    }
    VkBufferImageCopy rg[64]; int n = 0;
    for (int z = 0; z < (is3d ? 1 : nz) && n < 64; z++)
        rg[n++] = (VkBufferImageCopy){(bounce ? s.off : o) + (is3d ? 0 : z * img), (uint32_t)(row / f->bpb * f->bw), (uint32_t)(img / row * f->bh),
            {asp, lv, is3d ? 0 : l0 + (uint32_t)c->r.zoffset + (uint32_t)z, 1}, {c->r.xoffset, c->r.yoffset, is3d ? c->r.zoffset : 0}, {(uint32_t)c->r.width, (uint32_t)c->r.height, is3d ? (uint32_t)nz : 1}};
    if (to_tex) { if (!k && nvn_dirty_wb_active()) nvn_dirty_wb_read_k((const void *)(uintptr_t)c->src, (size_t)span, vka_sub_n(), WBK_COPYSRC);   // DM_NVN_WB: a staging upload read in place
                  vk.vkCmdCopyBufferToImage(g_cb, bounce ? s.buf : b, im->img, VK_IMAGE_LAYOUT_GENERAL, (uint32_t)n, rg); vka_img_written_lv(im, lv < 32 ? 1u << lv : ~0u); }
    else {
        { extern _Thread_local uint64_t vka_gw_key; vka_gw_key = 0xC0B2000000000000ull | c->tex->serial; }   // DM_NVN_WB=2/3: a texture -> buffer copy (tag C0B2, its serial)
        vka_tex_gw_opaque(c->src, span);
        vk.vkCmdCopyImageToBuffer(g_cb, im->img, VK_IMAGE_LAYOUT_GENERAL, bounce ? s.buf : b, (uint32_t)n, rg);
        if (bounce) {
            if (VKA_ENV("DM_VK_XFER_BAR", vka_xfer_bar_def())) vka_xfer_barrier(g_cb); else vka_barrier(g_cb);
            size_t wb = row, srow = rs ? (size_t)rs : wb, simg = is ? (size_t)is : srow * rows;
            for (int z = 0; z < nz; z++) for (size_t y = 0; y < rows; y++) { VkBufferCopy bc = {s.off + (z * rows + y) * wb, o + z * simg + y * srow, wb}; vk.vkCmdCopyBuffer(g_cb, s.buf, b, 1, &bc); }
        }
    }
    g_stat_ops++;
    if (to_tex && VKA_ENV("DM_VK_XFER_BAR", vka_xfer_bar_def())) vka_xfer_barrier(g_cb); else vka_barrier(g_cb);
}
// A scaled or mirrored depth copy into a format the driver has no blit destination for (vka_t2tpath.h T2T_DEPTH_DRAW): per layer, a full-viewport triangle over the destination
// rectangle (the present's rot.vert, its texture coordinates an affine map onto the source rectangle, so a mirror is a negative scale) whose fragment shader samples the source
// level (nearest, as the blit) and writes gl_FragDepth, the depth test ALWAYS. One pipeline per depth format. Mario Tennis Fever fills its 7168x7168 static shadow map's level 1
// with a scaled copy of level 0 (into a 3584x3584 texture over level 1); blitted on a driver without BLIT_DST for D32, that level stayed unwritten and shadows beyond about 50 units were lost
static struct { VkFormat f; VkPipeline p; } g_dcp[8]; static int g_ndcp;
static VkPipelineLayout g_dcp_lay; static VkDescriptorSetLayout g_dcp_dsl; static VkShaderModule g_dcp_vs, g_dcp_fs; static VkSampler g_dcp_smp;
static VkPipeline dcp_pipeline(VkFormat f) {
    for (int i = 0; i < g_ndcp; i++) if (g_dcp[i].f == f) return g_dcp[i].p;
    if (g_ndcp == 8 || !V.push_desc) return VK_NULL_HANDLE;
    VkResult r = 0;
    if (!g_dcp_lay) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 1, .pBindings = &b};
        VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT, 0, 6 * sizeof(float)};
        VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_rot_vert, .pCode = vka_rot_vert};
        VkShaderModuleCreateInfo mf = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_depthcopy_frag, .pCode = vka_depthcopy_frag};
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        if (!(r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_dcp_dsl))) {
            VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dcp_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
            r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_dcp_lay);
        }
        if (!r) r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &g_dcp_vs);
        if (!r) r = vk.vkCreateShaderModule(V.dev, &mf, NULL, &g_dcp_fs);
        if (!r) r = vk.vkCreateSampler(V.dev, &si, NULL, &g_dcp_smp);
        if (r) { VRED("scaled depth copy: layout / shaders / sampler %d", r); g_ndcp = 8; return VK_NULL_HANDLE; }
    }
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = g_dcp_vs, .pName = "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = g_dcp_fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo dss = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_ALWAYS};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .depthAttachmentFormat = f};
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &dss, .pColorBlendState = &cb, .pDynamicState = &ds, .layout = g_dcp_lay};
    VkPipeline p = VK_NULL_HANDLE;
    if ((r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p))) { VRED_ONCE("scaled depth copy pipeline (format %d): %d", f, r); return VK_NULL_HANDLE; }
    g_dcp[g_ndcp++] = (typeof(g_dcp[0])){f, p};
    return p;
}
// ss, ds: the copy's subresources (image levels); x0..y1: the source rectangle (swapped for a mirror); dr: the destination rectangle. 0 = not done
static int t2t_depth_draw(vka_img *s, vka_img *d, VkImageSubresourceLayers ss, VkImageSubresourceLayers ds, int x0, int y0, int x1, int y1, VkRect2D dr) {
    if (!(s->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || !(d->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) || s->depth > 1 || d->depth > 1) {
        VRED_ONCE("scaled depth copy (serial %llu → %llu): the source cannot be sampled or the destination cannot be a depth attachment: not done", (unsigned long long)s->serial, (unsigned long long)d->serial); return 0; }
    if (s->img == d->img && ss.mipLevel == ds.mipLevel) { VRED_ONCE("scaled depth copy within one level of one image: not done"); return 0; }
    VkPipeline p = dcp_pipeline(d->f.vk);
    if (!p) { VRED_ONCE("scaled depth copy (format %d): no pipeline (push descriptors: %d): not done", d->f.vk, V.push_desc); return 0; }
    s->sampled_read = 1; if (s->par) s->par->sampled_read = 1;
    vka_dc_note_read(s, VK_IMAGE_ASPECT_DEPTH_BIT);
    uint32_t sw, sh; level_size(s, ss.mipLevel, &sw, &sh);
    float pc[6] = {(float)(x1 - x0) / sw, 0, 0, (float)(y1 - y0) / sh, (float)x0 / sw, (float)y0 / sh};   // uv = m * p + t, p = 0..1 over the viewport
    VkViewport v = {(float)dr.offset.x, (float)dr.offset.y, (float)dr.extent.width, (float)dr.extent.height, 0, 1};
    vka_barrier(g_cb);
    for (uint32_t i = 0; i < ds.layerCount; i++) {
        VkImageView sv = vka_view(s, s->f.view ? s->f.view : s->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, ss.mipLevel, 1, ss.baseArrayLayer + i, 1, NULL);
        VkImageView dv = vka_view(d, d->f.vk, VK_IMAGE_VIEW_TYPE_2D, d->aspect, ds.mipLevel, 1, ds.baseArrayLayer + i, 1, NULL);
        if (!sv || !dv) return 0;
        VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = dr, .layerCount = 1, .pDepthAttachment = &a};
        VkDescriptorImageInfo ii = {g_dcp_smp, sv, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
        vk.vkCmdBeginRendering(g_cb, &ri);
        vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dcp_lay, 0, 1, &wr);
        vk.vkCmdPushConstants(g_cb, g_dcp_lay, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, pc);
        vk.vkCmdSetViewport(g_cb, 0, 1, &v); vk.vkCmdSetScissor(g_cb, 0, 1, &dr);
        vk.vkCmdDraw(g_cb, 3, 1, 0, 0);
        vk.vkCmdEndRendering(g_cb);
    }
    vka_dyn_invalidate();   // its pipeline replaced the draws' state
    static _Atomic int n; if (!atomic_exchange(&n, 1)) VLOG("scaled depth copy drawn (format %d has no BLIT_DST): serial %llu level %u → serial %llu level %u, %ux%u", d->f.vk,
                                                            (unsigned long long)s->serial, ss.mipLevel, (unsigned long long)d->serial, ds.mipLevel, dr.extent.width, dr.extent.height);
    return 1;
}
static int copy_t2t_blocks(vka_img *s, vka_img *d, const VkImageCopy *r) {
    uint32_t bw = s->f.bw, bh = s->f.bh;
    uint32_t sw, sh, dw, dh;
    level_size(s, r->srcSubresource.mipLevel, &sw, &sh);
    level_size(d, r->dstSubresource.mipLevel, &dw, &dh);
    VkExtent3D se = {t2t_block_extent(r->srcOffset.x, r->extent.width, sw, bw),
                     t2t_block_extent(r->srcOffset.y, r->extent.height, sh, bh), r->extent.depth};
    VkExtent3D de = {t2t_block_extent(r->dstOffset.x, r->extent.width, dw, bw),
                     t2t_block_extent(r->dstOffset.y, r->extent.height, dh, bh), r->extent.depth};
    if (!se.width || !se.height || !de.width || !de.height) {
        VRED_ONCE("compressed texture copy has invalid block offsets or extends past a mip level");
        return 0;
    }
    if (se.width == de.width && se.height == de.height) {
        VkImageCopy copy = *r;
        copy.extent = se;
        vk.vkCmdCopyImage(g_cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        return 1;
    }
    if (s->samples != 1 || r->srcSubresource.layerCount != r->dstSubresource.layerCount) {
        VRED_ONCE("compressed texture copy needs equal layer counts and single-sample images for staging");
        return 0;
    }
    VkDeviceSize cols = (se.width + bw - 1) / bw, rows = (se.height + bh - 1) / bh;
    VkDeviceSize bytes = cols * rows * se.depth * r->srcSubresource.layerCount * s->f.bpb;
    vka_span scratch;
    if (!vka_scratch(bytes, s->f.bpb * 4, &scratch)) return 0;
    VkBufferImageCopy in = {scratch.off, 0, 0, r->srcSubresource, r->srcOffset, se};
    VkBufferImageCopy out = {scratch.off, 0, 0, r->dstSubresource, r->dstOffset, de};
    vk.vkCmdCopyImageToBuffer(g_cb, s->img, VK_IMAGE_LAYOUT_GENERAL, scratch.buf, 1, &in);
    vka_barrier(g_cb);
    vk.vkCmdCopyBufferToImage(g_cb, scratch.buf, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &out);
    static _Atomic unsigned logged;
    if (atomic_fetch_add(&logged, 1) < 8)
        VLOG("compressed texture copy staged %ux%u → %ux%u texels as %llu blocks", se.width, se.height, de.width, de.height, (unsigned long long)(cols * rows));
    return 1;
}

static void copy_t2t(const p_copy_t2t *c) {
    if (!c->src || !c->dst) return;
    vka_img *s = vka_tex_get(c->src, g_cb), *d = vka_tex_get(c->dst, g_cb);
    if (!s || !d) return;
    s->sampled_read = 1; if (s->par) s->par->sampled_read = 1;
    vka_dc_note_read(s, s->aspect);
    if (!vka_tex_own(d, g_cb)) return;
    unsigned sl = c->has_sv && c->sv.set_levels ? c->sv.base_level : 0, dl = c->has_dv && c->dv.set_levels ? c->dv.base_level : 0;
    unsigned sz0 = c->has_sv && c->sv.set_layers ? c->sv.min_layer : 0, dz0 = c->has_dv && c->dv.set_layers ? c->dv.min_layer : 0;
    vka_tex_soft_copy(s, -1, g_cb); vka_tex_soft_copy(d, (int)dl, g_cb);   // (a soft texture copied from, or into at level 0: made whole first)
    if (!vka_img_lv(s, &sl) || !vka_img_lv(d, &dl)) return;
    VkImageAspectFlags sa = s->aspect & (s->f.kind >= 3 ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT), da = d->aspect;
    if ((sa == VK_IMAGE_ASPECT_COLOR_BIT) != (da == VK_IMAGE_ASPECT_COLOR_BIT)) { VRED_ONCE("texture copy between a color and a depth texture (formats %#x → %#x)", c->src->d.format, c->dst->d.format); return; }
    sa &= da;
    int s3 = s->depth > 1, d3 = d->depth > 1, nz = c->sr.depth > 0 ? c->sr.depth : 1;
    VkImageSubresourceLayers ss = {sa, sl, s3 ? 0 : sz0 + (uint32_t)c->sr.zoffset, s3 ? 1 : (uint32_t)nz}, ds = {sa, dl, d3 ? 0 : dz0 + (uint32_t)c->dr.zoffset, d3 ? 1 : (uint32_t)nz};
    if (ss.baseArrayLayer + ss.layerCount > s->layers || ds.baseArrayLayer + ds.layerCount > d->layers) { VRED_ONCE("texture copy layers out of range"); return; }
    if (c->flags & DM_COPY_RESOLVE && s->samples > 1 && d->samples == 1) {
        // Downsample resolves the part both textures have: the extent is the smaller of the two rectangles, kept inside both images' levels. The recording names
        // each whole texture (rec_downsample), and a game may resolve a larger multisample target into a smaller texture: Digimon Story Time Stranger keeps its 4x
        // 1920x1080 scene target in handheld mode, draws a 1280x720 viewport into it and downsamples into 1280x720 textures. Resolved with the source's 1920x1080 extent,
        // the region ran past the destination (invalid in Vulkan), and Adreno wrote the overflow into the image's own tiles: the left half of the picture in 16-pixel
        // tiles (issue #552)
        uint32_t sw, sh, dw, dh; level_size(s, sl, &sw, &sh); level_size(d, dl, &dw, &dh);
        int64_t rw = c->sr.width < c->dr.width ? c->sr.width : c->dr.width, rh = c->sr.height < c->dr.height ? c->sr.height : c->dr.height;
        if (rw > (int64_t)sw - c->sr.xoffset) rw = (int64_t)sw - c->sr.xoffset;
        if (rw > (int64_t)dw - c->dr.xoffset) rw = (int64_t)dw - c->dr.xoffset;
        if (rh > (int64_t)sh - c->sr.yoffset) rh = (int64_t)sh - c->sr.yoffset;
        if (rh > (int64_t)dh - c->dr.yoffset) rh = (int64_t)dh - c->dr.yoffset;
        if (rw <= 0 || rh <= 0 || c->sr.xoffset < 0 || c->sr.yoffset < 0 || c->dr.xoffset < 0 || c->dr.yoffset < 0) { VRED_ONCE("multisample resolve with no region inside both textures: not done"); return; }
        if ((rw != c->sr.width || rh != c->sr.height)) { static _Atomic int n; if (!atomic_exchange(&n, 1))
            VLOG("multisample resolve of %dx%d (serial %llu, %u samples) into %dx%d (serial %llu): the %lldx%lld both have", c->sr.width, c->sr.height, (unsigned long long)s->serial, s->samples,
                 c->dr.width, c->dr.height, (unsigned long long)d->serial, (long long)rw, (long long)rh); }
        VkImageResolve r = {ss, {c->sr.xoffset, c->sr.yoffset, 0}, ds, {c->dr.xoffset, c->dr.yoffset, 0}, {(uint32_t)rw, (uint32_t)rh, 1}};
        if (sa == VK_IMAGE_ASPECT_COLOR_BIT) vk.vkCmdResolveImage(g_cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        else VRED_ONCE("depth resolve is not on Vulkan yet");
    } else if (c->sr.width == c->dr.width && c->sr.height == c->dr.height && !(c->flags & (NVN_COPY_FLAGS_MIRROR_X_BIT | NVN_COPY_FLAGS_MIRROR_Y_BIT | NVN_COPY_FLAGS_MIRROR_Z_BIT))
               && s->samples == d->samples && s->f.bpb == d->f.bpb && s->f.bw == d->f.bw && s->f.bh == d->f.bh
               && (s->f.vk == d->f.vk || s->f.kind || d->f.kind || s->f.bw > 1 || !VKA_ENV("DM_VK_COPY_CONVERT", 1))) {
        // two different float / unorm formats convert (NVN's copy does; droidnative 97fce01c: Link's Awakening's R11G11B10F frame into RGBA8 came as raw bits); integer, depth, compressed stay raw
        VkImageCopy r = {ss, {c->sr.xoffset, c->sr.yoffset, s3 ? c->sr.zoffset : 0}, ds, {c->dr.xoffset, c->dr.yoffset, d3 ? c->dr.zoffset : 0}, {(uint32_t)c->sr.width, (uint32_t)c->sr.height, s3 ? (uint32_t)nz : 1}};
        if ((s->f.bw > 1 || s->f.bh > 1) && !vka_bc_shim(s) && !vka_bc_shim(d)) {   // (shim RGBA images: the texel copy from before dfbe300a3)
            if (!copy_t2t_blocks(s, d, &r)) return;
        } else vk.vkCmdCopyImage(g_cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        vka_fgui_t2t(s, d, c->sr.xoffset, c->sr.yoffset, c->dr.xoffset, c->dr.yoffset, c->sr.width, c->sr.height, c->flags, "copy");
    } else {   // a scaled, mirrored or format-changing copy: a blit (filtered with LINEAR_FILTER), or a draw into a depth format that is no blit destination (vka_t2tpath.h)
        VkFormatProperties dp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, d->f.vk, &dp);
        int path = t2t_path(0, s->f.kind, d->f.kind, s->f.bw > 1 || d->f.bw > 1, s->samples > 1 || d->samples > 1, (dp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) != 0);
        if (path == T2T_NONE) {
            VRED_ONCE("texture copy %#x → %#x needs a draw (integer, compressed, multisampled, stencil, or into a format that is no blit destination, VkFormat %d)", c->src->d.format, c->dst->d.format, d->f.vk); return; }
        int x0 = c->sr.xoffset, x1 = x0 + c->sr.width, y0 = c->sr.yoffset, y1 = y0 + c->sr.height, t;
        if (c->flags & NVN_COPY_FLAGS_MIRROR_X_BIT) { t = x0; x0 = x1; x1 = t; }
        if (c->flags & NVN_COPY_FLAGS_MIRROR_Y_BIT) { t = y0; y0 = y1; y1 = t; }
        if (path == T2T_DEPTH_DRAW) {
            if (!t2t_depth_draw(s, d, ss, ds, x0, y0, x1, y1, (VkRect2D){{c->dr.xoffset, c->dr.yoffset}, {(uint32_t)c->dr.width, (uint32_t)c->dr.height}})) return;
            vka_img_written_lv(d, dl < 32 ? 1u << dl : ~0u); g_stat_ops++; vka_barrier(g_cb); return;
        }
        if (s->f.rb != d->f.rb) VRED_ONCE("texture copy %#x -> %#x between an RGB5A1 texture stored as A1R5G5B5 and another format: red and blue exchanged", c->src->d.format, c->dst->d.format);
        VkImageBlit r = {ss, {{x0, y0, 0}, {x1, y1, 1}}, ds, {{c->dr.xoffset, c->dr.yoffset, 0}, {c->dr.xoffset + c->dr.width, c->dr.yoffset + c->dr.height, 1}}};
        VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, s->f.vk, &fp);
        VkFilter fl = (c->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT) && sa == VK_IMAGE_ASPECT_COLOR_BIT && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        vk.vkCmdBlitImage(g_cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r, fl);
        vka_fgui_t2t(s, d, c->sr.xoffset, c->sr.yoffset, c->dr.xoffset, c->dr.yoffset, c->dr.width, c->dr.height, c->flags, fl == VK_FILTER_LINEAR ? "blit linear" : "blit nearest");
    }
    vka_img_written_lv(d, dl < 32 ? 1u << dl : ~0u);   // (one level: the others may still be the storage's, wbf_cpu_levels)
    g_stat_ops++;
    if (VKA_ENV("DM_VK_XFER_BAR", vka_xfer_bar_def())) vka_xfer_barrier(g_cb); else vka_barrier(g_cb);
}

// NVN2's DLSS (OP_DLSS, hle_nvn.c "NVN2's DLSS"): the network has no Vulkan counterpart, so the replay writes the output texture itself, so the game's post chain reads a
// picture (Fire Emblem Fortune's Weave's 3D was black with the evaluation dropped). DM_VK_DLSS (live) picks how: 4 = FSR 3.1 (vka_fsr3.c), 3 = Snapdragon GSR2 3-pass (the default), 2 = FSR 1 with
// the jitter taken out, both in vka_dlss.c; 1 = a bilinear blit of the input subrectangle to the output size (also what 2 and 3 fall back to); 0 leaves the output unwritten (A/B).
// The colour's and the output's sRGB-ness is the textures' (NVN formats), not their images': the replay stores an sRGB texture as its UNORM twin, and one image may be shared
// by a texture and its twin. An sRGB input is read through its decoding view and an sRGB output written encoded, as DLSS reads and writes them on the console; a blit, which
// moves the stored values as they are, is used only where both textures agree
static void dlss_eval(const p_dlss *o) {
    static uint64_t n;
    int mode = VKA_ENV("DM_VK_DLSS", 3);
    if (mode <= 0) return;
    const tex_t *ct = o->tex[DLSS_COLOR], *ot = o->tex[DLSS_OUTPUT];
    if (!ct || !ot) { VRED_ONCE("DLSS evaluation without an input colour or an output texture: skipped"); return; }
    vka_img *s = vka_tex_get(ct, g_cb), *d = vka_tex_get(ot, g_cb);
    if (!s || !d) return;
    vka_dc_note_read(s, s->aspect);
    if ((s->aspect & VK_IMAGE_ASPECT_COLOR_BIT) == 0 || (d->aspect & VK_IMAGE_ASPECT_COLOR_BIT) == 0 || d->f.bw > 1 || d->samples > 1) {
        VRED_ONCE("DLSS stand-in: formats %#x → %#x: no colour input or an output a blit cannot write (compressed, depth or multisampled): the output stays unwritten", ct->d.format, ot->d.format); return; }
    if (!vka_tex_own(d, g_cb)) return;
    uint32_t sl = 0, dl = 0; if (!vka_img_lv(s, &sl) || !vka_img_lv(d, &dl)) return;
    int iw = o->iw > 0 ? o->iw : (int)s->w, ih = o->ih > 0 ? o->ih : (int)s->h, ow = o->ow > 0 ? o->ow : (int)d->w, oh = o->oh > 0 ? o->oh : (int)d->h;
    int sx = o->base[DLSS_COLOR][0], sy = o->base[DLSS_COLOR][1], dx = o->base[DLSS_OUTPUT][0], dy = o->base[DLSS_OUTPUT][1];
    if (sx < 0 || sy < 0 || dx < 0 || dy < 0 || sx + iw > (int)s->w || sy + ih > (int)s->h || dx + ow > (int)d->w || dy + oh > (int)d->h) {
        VRED_ONCE("DLSS stand-in: rectangles past the textures (input %d,%d %dx%d of %ux%u, output %d,%d %dx%d of %ux%u): clamped", sx, sy, iw, ih, s->w, s->h, dx, dy, ow, oh, d->w, d->h);
        if (sx < 0) sx = 0;
        if (sy < 0) sy = 0;
        if (dx < 0) dx = 0;
        if (dy < 0) dy = 0;
        if (sx + iw > (int)s->w) iw = (int)s->w - sx;
        if (sy + ih > (int)s->h) ih = (int)s->h - sy;
        if (dx + ow > (int)d->w) ow = (int)d->w - dx;
        if (dy + oh > (int)d->h) oh = (int)d->h - dy;
        if (iw <= 0 || ih <= 0 || ow <= 0 || oh <= 0) return;
    }
    vka_fmt cf, of;
    if (!vka_fmt_of(ct->d.format, &cf)) cf = s->f;
    if (!vka_fmt_of(ot->d.format, &of)) of = d->f;
    const VkFormat sfmt = cf.vk == s->f.vk ? cf.view : VK_FORMAT_UNDEFINED;   // the texture's view format over its image (a format of its own: the image's view)
    const int in_srgb = sfmt != VK_FORMAT_UNDEFINED ? cf.srgb : s->f.srgb, enc = of.vk == d->f.vk ? of.srgb : d->f.srgb;
    {   // once per change: what the game hands DLSS (NGX's feature flags: 1 IsHDR, 2 MVLowRes, 4 MVJittered, 8 DepthInverted, 0x20 DoSharpening, 0x40 AutoExposure), with
        // the depth convention FSR 3.1 takes from them and DM_VK_FSR3_DEPTH's override (vka_updepth.h; read only with FSR 3.1 picked)
        char de[16] = ""; if (mode == 4) vka_env_str("DM_VK_FSR3_DEPTH", de, sizeof de);
        int bad, fwd = upd_forward(o->flags), flip = upd_flip(de, fwd, &bad);
        static uint64_t last; static char lastde[16]; uint64_t sig = (uint64_t)ct->d.format << 48 | (uint64_t)ot->d.format << 32 | o->flags;
        if (sig != last || strcmp(de, lastde)) { last = sig; memcpy(lastde, de, sizeof de);
            VLOG("DLSS stand-in: colour NVN format %#x (VkFormat %d, %s), output NVN format %#x (VkFormat %d, %s), flags %#x (%s, auto exposure %s, depth %s Z), pre-exposure %.3f; "
                 "FSR 3.1 takes the depth %s (DM_VK_FSR3_DEPTH=%s%s)",
                 ct->d.format, s->f.vk, in_srgb ? "sRGB: read decoded" : "linear", ot->d.format, d->f.vk, enc ? "sRGB: written encoded" : "linear", o->flags,
                 o->flags & 1 ? "HDR" : "LDR", o->flags & 0x40 ? "on" : "off", fwd ? "forward" : "reversed", o->pre_exposure, flip ? "flipped (1 - z)" : "as it is",
                 de[0] ? de : "auto", bad ? ": not auto, forward or reversed" : ""); }
    }
    if (vka_fgmv_wanted()) vka_fgmv_op(g_cb, o);   // the motion-vector frame generator's op pass (any mode), with the whole op record (vka_fgmv.c)
    if (mode == 4) {   // FSR 3.1 (vka_fsr3.c): its inputs as a copy record's rectangles; FSR 1 / bilinear when it cannot run
        p_dlss_t2t f = {0};
        f.c.src = ct; f.c.dst = ot; f.c.sr = (NVNcopyRegion){sx, sy, 0, iw, ih, 1}; f.c.dr = (NVNcopyRegion){dx, dy, 0, ow, oh, 1};
        f.depth = o->tex[DLSS_DEPTH]; f.motion = o->tex[DLSS_MOTION]; memcpy(f.jitter, o->jitter, sizeof f.jitter); memcpy(f.mv, o->mv, sizeof f.mv); f.reset = o->reset;
        f.flags = o->flags; f.pre = vka_dlss_pre(o);
        f.depth_forward = (uint32_t)upd_forward(o->flags);   // per call: FSR 3.1 flips a forward-Z depth (vka_updepth.h)
        vka_img *z = f.depth ? vka_tex_get(f.depth, g_cb) : NULL, *m = f.motion ? vka_tex_get(f.motion, g_cb) : NULL;
        s->sampled_read = 1; if (z) z->sampled_read = 1; if (m) m->sampled_read = 1;
        if (z) vka_dc_note_read(z, z->aspect); if (m) vka_dc_note_read(m, m->aspect);
        if (!o->base[DLSS_DEPTH][0] && !o->base[DLSS_DEPTH][1] && !o->base[DLSS_MOTION][0] && !o->base[DLSS_MOTION][1] && vka_dlss_fsr3(g_cb, s, sfmt, d, enc, z, m, &f)) {
            vka_fgui_dlss(g_cb, m, o->iw, o->ih, o->mv);   // the motion vectors for DM_FG_CUT (vka_fgui.c)
            vka_img_written(d); g_stat_ops++; return; }
        mode = 2;
    }
    if (mode >= 2 && vka_dlss_run(g_cb, o, mode, s, sl, sfmt, sx, sy, iw, ih, d, dl, enc, dx, dy, ow, oh)) { vka_img_written(d); g_stat_ops++; return; }
    if (in_srgb != enc) {   // the bilinear scale through the decoding view, encoded for an sRGB output: a blit would carry one texture's encoding into the other
        VkImageView v = (s->usage & VK_IMAGE_USAGE_SAMPLED_BIT) && s->samples == 1 && !s->f.kind ? vka_view(s, sfmt ? sfmt : s->f.view, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, sl, 1, 0, 1, NULL) : VK_NULL_HANDLE;
        uint32_t tw = s->w >> sl ? s->w >> sl : 1, th = s->h >> sl ? s->h >> sl : 1;
        if (vka_dlss_scale(g_cb, v, sx, sy, iw, ih, tw, th, d, dl, dx, dy, ow, oh, enc)) { vka_img_written(d); g_stat_ops++; return; }
        VRED_ONCE("DLSS stand-in: input and output differ in sRGB (NVN formats %#x → %#x) and the encoding copy cannot run: a blit, whose picture is off in brightness", ct->d.format, ot->d.format);
    }
    if ((s->f.kind && s->f.kind < 3) || s->f.kind != d->f.kind || s->f.bw > 1 || s->samples > 1) {
        VRED_ONCE("DLSS stand-in: formats %#x → %#x cannot be blitted (integer, compressed or multisampled): the output stays unwritten", ct->d.format, ot->d.format); return; }
    VkImageBlit r = {{VK_IMAGE_ASPECT_COLOR_BIT, sl, 0, 1}, {{sx, sy, 0}, {sx + iw, sy + ih, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, dl, 0, 1}, {{dx, dy, 0}, {dx + ow, dy + oh, 1}}};
    VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, s->f.vk, &fp);
    VkFilter fl = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    vk.vkCmdBlitImage(g_cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r, fl);
    vka_img_written(d); g_stat_ops++;
    if (VKA_ENV("DM_VK_XFER_BAR", vka_xfer_bar_def())) vka_xfer_barrier(g_cb); else vka_barrier(g_cb);
    n++;
    if (n == 1 || (!(n & (n - 1)) && n <= 4096))
        VLOG("DLSS stand-in (%s): %dx%d at %d,%d of %#x %ux%u → %dx%d at %d,%d of %#x %ux%u, reset %u, jitter %.3f %.3f (%llu evaluations)", fl == VK_FILTER_LINEAR ? "bilinear" : "nearest",
             iw, ih, sx, sy, ct->d.format, s->w, s->h, ow, oh, dx, dy, ot->d.format, d->w, d->h, o->reset, o->jitter[0], o->jitter[1], (unsigned long long)n);
}

static void not_yet(uint32_t op) {
    g_stat_skipped++;
    VRED_ONCE("DrawTexture (op %u) is not on Vulkan yet: skipped from now on", op);
}
static int rc_known(uint64_t a, uint64_t *v) {   // a counter at a: 1 = known (*v), 0 = unknown (the condition draws; Render conditions, above)
    const rc_ent *e = rcm_find(a);
    if (e && (e->kind == RCK_TS || VKA_ENV("DM_VK_RC_QUERY_MEM", 0) == 0)) {   // DM_VK_RC_QUERY_MEM=1: other counters' records read from memory, as before a9f7d1ac (A/B only)
        if (e->kind == RCK_CONST) return 0;
        if (!rc_sub_done(e->sub)) {
            // DM_VK_OCC_REUSE=1 (live, default 0; needs DM_VK_OCCLUSION=1): a counted samples-passed report still on the GPU answers with the last count the GPU wrote at the same
            // address (an earlier frame's), so the game's occlusion culling acts at record time instead of every condition drawing. An object coming into view shows a frame late.
            if (e->kind == RCK_OQ && e->oq_old && VKA_ENV("DM_VK_OCC_REUSE", 0) && vka_addr(a, 8, NULL, NULL, NULL)) { g_occ_reused = 1; memcpy(v, (const void *)(uintptr_t)a, 8); return 1; }
            if (e->kind != RCK_TS) return 0; *v = 0; return 1;
        }
    }
    if (!a || !vka_addr(a, 8, NULL, NULL, NULL)) return 0;
    memcpy(v, (const void *)(uintptr_t)a, 8); return 1;
}
// DM_VK_RC_LOG=<lines>: render-conditional diagnostics, `rc` lines from the replay thread: each counter reset and report (type, address, submission), each condition (mode, the
// two counters as memory holds them at record time, the last report posted to each address, its submission and whether post_run has written it yet: "pending" = the value read
// is older than that report), and what the block it opened did (draws, clears and dispatches run or skipped, the first keys and clear targets)
static struct { uint64_t addr, sub; uint32_t type; } g_rcr[16384];   // the last report posted per address (open addressing)
static struct { int on, skip; uint32_t nd, nc, nx; uint64_t k[3]; char clr[200]; size_t cl; } g_rcb;
static int rcr_find(uint64_t a) { for (uint32_t i = (uint32_t)(a >> 4) & 16383, k = 0; k < 16384; k++, i = (i + 1) & 16383) if (g_rcr[i].addr == a || !g_rcr[i].addr) return (int)i; return -1; }
static void rcl_side(char *b, size_t n, uint64_t a) {
    uint64_t v = 0; int mem = vka_addr(a, 8, NULL, NULL, NULL) != 0; if (mem) memcpy(&v, (const void *)(uintptr_t)a, 8);
    const rc_ent *e = rcm_find(a); int pend = e && !rc_sub_done(e->sub);
    int i = rcr_find(a);
    if (i < 0 || !g_rcr[i].addr) { snprintf(b, n, "%#llx mem %llu%s, no report seen", (unsigned long long)a, (unsigned long long)v, mem ? "" : " (unmapped)"); return; }
    uint64_t d = atomic_load(&g_rc_done);
    snprintf(b, n, "%#llx mem %llu%s, last report type %u in sub %llu (%s)%s", (unsigned long long)a, (unsigned long long)v, mem ? "" : " (unmapped)", g_rcr[i].type, (unsigned long long)g_rcr[i].sub,
             g_rcr[i].sub == g_n_sub ? "this submission" : d >= g_rcr[i].sub ? "written" : "PENDING", !e ? "" : e->kind == RCK_CONST ? " [constant counter: unknown]" : !pend ? " [done: memory]" : e->kind == RCK_TS ? " [timestamp in flight: reads 0]" : " [counted query in flight: unknown]");
}
static void rcl_key(const prog_t *pr, uint64_t *k) {
    vka_progsh ps; if (!pr || !vka_prog_shaders(pr, &ps)) return;
    vka_shader *s = ps.sh[NVN_SHADER_STAGE_FRAGMENT] ? ps.sh[NVN_SHADER_STAGE_FRAGMENT] : ps.sh[NVN_SHADER_STAGE_COMPUTE] ? ps.sh[NVN_SHADER_STAGE_COMPUTE] : ps.sh[0] ? ps.sh[0] : ps.sh[7];
    if (s) *k = s->key;
}
static void rcl_flush(void) {
    if (!g_rcb.on) return;
    g_rcl--; VLOG("rc block: frame %llu %s: %u draws, %u clears, %u dispatches; keys %016llx %016llx %016llx; clears%s", (unsigned long long)g_frame, g_rcb.skip ? "SKIPPED" : "run",
                  g_rcb.nd, g_rcb.nc, g_rcb.nx, (unsigned long long)g_rcb.k[0], (unsigned long long)g_rcb.k[1], (unsigned long long)g_rcb.k[2], g_rcb.cl ? g_rcb.clr : " none");
    memset(&g_rcb, 0, sizeof g_rcb);
}
static void rcl_clear_note(const char *what, const tex_t *t) {
    if (g_rcb.cl >= sizeof g_rcb.clr - 48) return;
    g_rcb.cl += (size_t)snprintf(g_rcb.clr + g_rcb.cl, sizeof g_rcb.clr - g_rcb.cl, " %s", what);
    if (t) g_rcb.cl += (size_t)snprintf(g_rcb.clr + g_rcb.cl, sizeof g_rcb.clr - g_rcb.cl, "(ser %llu %ux%ux%u fmt %#x)", (unsigned long long)t->serial, t->d.width, t->d.height, t->d.depth, t->d.format);
}
static void rcl_op(uint32_t op, const void *a) {   // after the op ran
    static int init; if (!init) { init = 1; g_rcl = VKA_ENV("DM_VK_RC_LOG", 0); }
    if (g_rcl <= 0) { g_rcl = 0; return; }
    if (g_frame < (uint64_t)VKA_ENV("DM_VK_RC_LOG_FROM", 0)) { if (op == OP_REPORT_COUNTER) { uint64_t t, ad; memcpy(&t, a, 8); memcpy(&ad, (const uint8_t *)a + 8, 8); int i = rcr_find(ad); if (i >= 0) { g_rcr[i].addr = ad; g_rcr[i].sub = g_n_sub; g_rcr[i].type = (uint32_t)t; } post((pop){4, 0, 0, 0, g_n_sub}); } return; }
    switch (op) {
    case OP_RESET_COUNTER: { uint64_t t; memcpy(&t, a, 8); g_rcl--; VLOG("rc reset: frame %llu sub %llu type %llu", (unsigned long long)g_frame, (unsigned long long)g_n_sub, (unsigned long long)t); break; }
    case OP_REPORT_COUNTER: { uint64_t t, ad; memcpy(&t, a, 8); memcpy(&ad, (const uint8_t *)a + 8, 8);
        int i = rcr_find(ad); if (i >= 0) { g_rcr[i].addr = ad; g_rcr[i].sub = g_n_sub; g_rcr[i].type = (uint32_t)t; }
        post((pop){4, 0, 0, 0, g_n_sub});
        if (t != NVN_COUNTER_TYPE_TIMESTAMP && t != NVN_COUNTER_TYPE_TIMESTAMP_TOP) { g_rcl--; VLOG("rc report: frame %llu sub %llu type %llu at %#llx (draw %llu of the submission)", (unsigned long long)g_frame,
                                                                                                    (unsigned long long)g_n_sub, (unsigned long long)t, (unsigned long long)ad, (unsigned long long)(g_stat_draws - g_sub_draws0)); }
        break; }
    case OP_RENDER_COND: { const p_render_cond *rc = a; rcl_flush();
        if (rc->mode >= 2) { g_rcl--; VLOG("rc enable: frame %llu %d", (unsigned long long)g_frame, rc->mode == 2); break; }
        char x[200], y[200]; rcl_side(x, sizeof x, rc->addr); rcl_side(y, sizeof y, rc->addr + 16);
        g_rcl--; VLOG("rc cond: frame %llu sub %llu %s: %s | %s -> %s", (unsigned long long)g_frame, (unsigned long long)g_n_sub, rc->mode ? "draw if not equal" : "draw if equal", x, y, S.rc_skip ? "SKIP" : "draw");
        g_rcb.on = 1; g_rcb.skip = S.rc_skip; break; }
    case OP_DRAW: case OP_DRAW_IDX: if (g_rcb.on) { if (g_rcb.nd < 3) rcl_key(S.d.bst[NVN_SHADER_STAGE_FRAGMENT] ? S.d.bst[NVN_SHADER_STAGE_FRAGMENT] : S.d.bst[0] ? S.d.bst[0] : S.d.bst[7], &g_rcb.k[g_rcb.nd]); g_rcb.nd++; } break;
    case OP_DISPATCH: if (g_rcb.on) { if (g_rcb.nd + g_rcb.nx < 3) rcl_key(S.d.cprog, &g_rcb.k[g_rcb.nd + g_rcb.nx]); g_rcb.nx++; } break;
    case OP_CLEAR_COLOR: if (g_rcb.on) { const p_clear_color *c = a; g_rcb.nc++; rcl_clear_note("color", S.has_rt && c->index >= 0 && c->index < 8 && c->index < S.rt.n ? S.rt.color[c->index] : NULL); } break;
    case OP_CLEAR_DS: if (g_rcb.on) { g_rcb.nc++; rcl_clear_note("depth", S.has_rt ? S.rt.depth : NULL); } break;
    case OP_CLEAR_TEX: if (g_rcb.on) { const p_clear_tex *c = a; g_rcb.nc++; rcl_clear_note("tex", c->tex); } break;
    default: break;
    }
}

// Indirect mesh draws. NVN2's nvnCommandBufferDrawMeshTasksIndirect record is {count, first} (as its direct form's arguments: task workgroups, or mesh workgroups without a task
// shader; the Mac path nvn_geometry.inc mesh_tasks_draw / mdx_run), while vkCmdDrawMeshTasksIndirectEXT reads {x, y, z}: drawn from the record itself, x was the count, y the
// first workgroup (0 in practice, so nothing was drawn) and z the word after the record. The record is usually written on the GPU earlier in the submission (a culling
// compute: Ocarina of Time's foliage), so it is turned into {count, 1, 1} in scratch memory on the GPU, outside a render pass: when a pass is about to open and no scan was
// made since the last write that could change a record (a dispatch, buffer copy or fill, texture-to-buffer copy, inline update), mdx_scan looks ahead in replay order (this
// list, the lists that called it) up to that next write, copies every indirect mesh record it meets, and the draws find their copies (vka_mdx_args). A draw whose record
// was not copied that way (met inside an open pass after a scan) ends the pass and has its own copy made: a split, counted. The first workgroup is not applied (the
// translated task / mesh shaders read their workgroup's number as WorkgroupId.x; [RED] once when a record as the CPU sees it has one). DM_VK_MESH_IND=0 draws from the
// record itself, as before (nothing)
enum { MDX_MAX = 1024 };
static struct { uint64_t ind; VkBuffer buf; VkDeviceSize off; } g_mdx[MDX_MAX];
static int g_mdx_n; static uint64_t g_mdx_ep = 1, g_mdx_scan_ep, g_mdx_sub = ~0ull, g_mdx_copies, g_mdx_splits, g_mdx_scans;
static const uint8_t *g_xret[17]; static int g_nxret;   // exec's return points (the records after each OP_CALL being run), for the look-ahead
static void mdx_write(void) { if (g_mdx_n || g_mdx_scan_ep == g_mdx_ep) { g_mdx_ep++; g_mdx_n = 0; } }
static void mdx_sub(void) { if (g_mdx_sub != g_n_sub) { g_mdx_sub = g_n_sub; g_mdx_ep++; g_mdx_n = 0; } }
static int mdx_find(uint64_t ind) { for (int i = 0; i < g_mdx_n; i++) if (g_mdx[i].ind == ind) return i; return -1; }
static int mdx_on(void) { return vka_mesh_on() && VKA_ENV("DM_VK_MESH_IND", 1); }

#include "vka_quad_indirect_spv.h"
enum { QDX_MAX = 1024, QDX_MAX_QUADS = 262144 };
static struct { uint64_t ind; VkBuffer buf; VkDeviceSize off; } g_qdx[QDX_MAX];
static int g_qdx_n, g_qdx_pipe_state, g_qdx_ib_failed;
static uint64_t g_qdx_ep = 1, g_qdx_scan_ep, g_qdx_sub = ~0ull, g_qdx_copies, g_qdx_splits, g_qdx_scans;
static VkDescriptorSetLayout g_qdx_dsl;
static VkPipelineLayout g_qdx_pl;
static VkPipeline g_qdx_pipe;
static VkBuffer g_qdx_ib;
static VkDeviceMemory g_qdx_ib_mem;
static void qdx_write(void) { if (g_qdx_n || g_qdx_scan_ep == g_qdx_ep) { g_qdx_ep++; g_qdx_n = 0; } }
static void qdx_sub(void) { if (g_qdx_sub != g_n_sub) { g_qdx_sub = g_n_sub; g_qdx_ep++; g_qdx_n = 0; } }
static int qdx_find(uint64_t ind) { for (int i = 0; i < g_qdx_n; i++) if (g_qdx[i].ind == ind) return i; return -1; }
static int qdx_on(void) { return V.push_desc && vk.vkCmdPushDescriptorSetKHR && VKA_ENV("DM_VK_QUAD_IND", 1); }

// Collect unique indirect records in replay order up to the next buffer-writing command (kind: 0 = mesh, 1 = quads).
static int ind_scan_collect(const uint8_t *p, int kind, uint64_t *q, int qmax) {
    int nq = 0;
    const uint8_t *ret[17]; int nret = g_nxret; memcpy(ret, g_xret, sizeof(ret[0]) * (size_t)nret);
    for (int guard = 0; guard < 200000 && nq < qmax; guard++) {
        op_hdr h; memcpy(&h, p, sizeof h); const void *a = p + 8;
        if (h.op == OP_END) { if (!nret) break; p = ret[--nret]; continue; }
        if (h.op == OP_JUMP) { memcpy(&p, a, 8); if (vka_cmd_bad(p)) break; continue; }   // a target that names no record: exec ends the list there (vka_cmdhandle.h)
        if (h.op == OP_CALL) { if (nret == 17) break; ret[nret++] = p + h.size; memcpy(&p, a, 8); if (vka_cmd_bad(p)) break; continue; }
        if (h.op == OP_DISPATCH || h.op == OP_COPY_B2B || h.op == OP_CLEAR_BUF || h.op == OP_COPY_T2B || h.op == OP_UPDATE_UB) break;
        if (h.op == OP_DRAW) { p_draw t; const p_draw *d = draw_rec(a, h.size, &t);
            int match = kind ? (d->prim == NVN_DRAW_PRIMITIVE_QUADS && d->ind && !d->mdi_cnt && qdx_find(d->ind) < 0)
                             : (d->prim == NVN_PRIM_MESH && d->ind && mdx_find(d->ind) < 0);
            if (match) { int dup = 0; for (int k = 0; k < nq && !dup; k++) dup = q[k] == d->ind; if (!dup) q[nq++] = d->ind; } }
        if (h.size < 8) break;
        p += h.size;
    }
    return nq;
}
static void mdx_copy(const uint64_t *inds, int n) {
    vka_span s;
    if (!n || g_mdx_n + n > MDX_MAX) { if (n) VRED_ONCE("indirect mesh draws: more than %d records between two writes: the rest drawn from their records", MDX_MAX); return; }
    if (!vka_scratch(16 * (VkDeviceSize)n, 16, &s)) { VRED_ONCE("indirect mesh draws: no scratch memory for the {count, 1, 1} copies"); return; }
    vka_barrier(g_cb);   // after what wrote the records
    for (int k = 0; k < n; k++) {
        VkBuffer b; VkDeviceSize o; VkDeviceSize d = s.off + 16 * (VkDeviceSize)k;
        if (!vka_gpu_addr(inds[k], 8, &b, &o) || (o & 3)) continue;   // (the draw skips it, logged there)
        VkBufferCopy c = {o, d, 4}; vk.vkCmdCopyBuffer(g_cb, b, s.buf, 1, &c);
        vk.vkCmdFillBuffer(g_cb, s.buf, d + 4, 8, 1);
        g_mdx[g_mdx_n].ind = inds[k]; g_mdx[g_mdx_n].buf = s.buf; g_mdx[g_mdx_n++].off = d; g_mdx_copies++;
        uint32_t w[2] = {0};
        if (vka_cpu_read(inds[k], w, sizeof w) && w[1]) VRED_ONCE("indirect mesh draw record at %#llx has first workgroup %u (as the CPU sees it): not applied", (unsigned long long)inds[k], w[1]);
    }
    vka_barrier(g_cb);   // before the indirect reads
    if (g_mdx_scans + g_mdx_splits == 1 || (g_mdx_scans + g_mdx_splits) % 20000 == 0)
        VLOG("indirect mesh draws: {count, first} records copied as {count, 1, 1}: %llu copies, %llu look-aheads, %llu render passes split for one", (unsigned long long)g_mdx_copies,
             (unsigned long long)g_mdx_scans, (unsigned long long)g_mdx_splits);
}
// The indirect mesh draws from record p on (this list, then the lists that called it) up to the next write that could change a record; the copies made
static void mdx_scan(const uint8_t *p) {
    enum { QMAX = 256 }; uint64_t q[QMAX];
    int nq = ind_scan_collect(p, 0, q, QMAX);
    g_mdx_scan_ep = g_mdx_ep;
    if (nq) { g_mdx_scans++; mdx_copy(q, nq); }
}
// Before a draw record: the look-ahead when a pass is about to open, a pass split for an indirect mesh draw it did not cover
static void mdx_before_draw(const uint8_t *p, const p_draw *d) {
    if (!mdx_on()) return;
    mdx_sub();
    int ind_mesh = d && d->prim == NVN_PRIM_MESH && d->ind;
    if (!vka_rp_on()) { if (g_mdx_scan_ep != g_mdx_ep || (ind_mesh && mdx_find(d->ind) < 0)) mdx_scan(p); return; }
    if (ind_mesh && mdx_find(d->ind) < 0) { vka_rp_end(); g_mdx_splits++; mdx_scan(p); }
}
int vka_mdx_args(uint64_t ind, VkBuffer *b, VkDeviceSize *o) {
    if (!mdx_on()) return vka_gpu_addr(ind, 12, b, o) && !(*o & 3);
    int i = mdx_find(ind); if (i < 0) return 0;
    *b = g_mdx[i].buf; *o = g_mdx[i].off; return 1;
}

static int qdx_pipe_fail(void) {
    if (g_qdx_pl) { vk.vkDestroyPipelineLayout(V.dev, g_qdx_pl, NULL); g_qdx_pl = VK_NULL_HANDLE; }
    if (g_qdx_dsl) { vk.vkDestroyDescriptorSetLayout(V.dev, g_qdx_dsl, NULL); g_qdx_dsl = VK_NULL_HANDLE; }
    VRED("indirect quad draws: failed to create compute conversion pipeline");
    g_qdx_pipe_state = -1;
    return 0;
}
static int qdx_init_pipe(void) {
    if (g_qdx_pipe_state) return g_qdx_pipe_state > 0;
    VkDescriptorSetLayoutBinding b = {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
    VkDescriptorSetLayoutCreateInfo dci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 1, .pBindings = &b};
    VkPushConstantRange pc = {.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = 4};
    if (vk.vkCreateDescriptorSetLayout(V.dev, &dci, NULL, &g_qdx_dsl)) return qdx_pipe_fail();
    VkPipelineLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_qdx_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (vk.vkCreatePipelineLayout(V.dev, &lci, NULL, &g_qdx_pl)) return qdx_pipe_fail();
    VkShaderModule mod = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo sm = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof quad_indirect_spv, .pCode = quad_indirect_spv};
    if (vk.vkCreateShaderModule(V.dev, &sm, NULL, &mod)) return qdx_pipe_fail();
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"},
        .layout = g_qdx_pl};
    VkResult r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_qdx_pipe);
    vk.vkDestroyShaderModule(V.dev, mod, NULL);
    if (r || !g_qdx_pipe) return qdx_pipe_fail();
    g_qdx_pipe_state = 1;
    return 1;
}
static VkBuffer qdx_ib_fail(VkBuffer b, VkDeviceMemory mem) {
    if (mem) vk.vkFreeMemory(V.dev, mem, NULL);
    if (b) vk.vkDestroyBuffer(V.dev, b, NULL);
    g_qdx_ib_failed = 1;
    VRED("indirect quad draws: failed to allocate %llu-quad index buffer", (unsigned long long)QDX_MAX_QUADS);
    return VK_NULL_HANDLE;
}
VkBuffer vka_qdx_ib(void) {
    if (g_qdx_ib || g_qdx_ib_failed) return g_qdx_ib;
    VkDeviceSize sz = (VkDeviceSize)QDX_MAX_QUADS * 6 * sizeof(uint32_t);
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sz, .usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT};
    VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void *p = NULL;
    if (vk.vkCreateBuffer(V.dev, &bci, NULL, &b)) return qdx_ib_fail(b, mem);
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, b, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &mem) || vk.vkBindBufferMemory(V.dev, b, mem, 0) || vk.vkMapMemory(V.dev, mem, 0, sz, 0, &p))
        return qdx_ib_fail(b, mem);
    vka_qdx_fill_indices((uint32_t *)p, QDX_MAX_QUADS);
    vk.vkUnmapMemory(V.dev, mem);
    g_qdx_ib = b; g_qdx_ib_mem = mem;
    return g_qdx_ib;
}
static void qdx_phase_barrier(VkCommandBuffer cb, int phase) {
    VkPipelineStageFlags src = phase == 1 ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    VkPipelineStageFlags dst = phase == 1 ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
    VkAccessFlags sa = phase == 1 ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_SHADER_WRITE_BIT;
    VkAccessFlags da = phase == 1 ? (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT) : VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da};
    vk.vkCmdPipelineBarrier(cb, src, dst, 0, 1, &mb, 0, NULL, 0, NULL);
}
static void qdx_convert(const uint64_t *inds, int n) {
    if (!n || g_qdx_n + n > QDX_MAX) { if (n) VRED_ONCE("indirect quad draws: more than %d records between two writes: the rest skipped", QDX_MAX); return; }
    if (!qdx_init_pipe()) return;
    VkDeviceSize align = V.sb_align < 64 ? 64 : V.sb_align, stride = (64 + align - 1) / align * align;
    vka_span s;
    if (!vka_scratch((VkDeviceSize)n * stride, stride, &s)) { VRED_ONCE("indirect quad draws: no scratch memory for conversion"); return; }
    memset(s.ptr, 0, (size_t)((VkDeviceSize)n * stride));
    vka_barrier(g_cb);
    uint64_t vi[256]; VkDeviceSize vo[256]; int nv = 0;
    for (int k = 0; k < n && k < 256; k++) {
        VkBuffer b; VkDeviceSize o;
        if (!vka_gpu_addr(inds[k], 16, &b, &o) || (o & 3)) continue;
        VkDeviceSize d = s.off + (VkDeviceSize)k * stride;
        VkBufferCopy c = {o, d, 16}; vk.vkCmdCopyBuffer(g_cb, b, s.buf, 1, &c);
        vi[nv] = inds[k]; vo[nv++] = d;
    }
    if (!nv) return;
    qdx_phase_barrier(g_cb, 1);
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_qdx_pipe);
    uint32_t max_q = QDX_MAX_QUADS;
    vk.vkCmdPushConstants(g_cb, g_qdx_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof max_q, &max_q);
    for (int k = 0; k < nv; k++) {
        VkDescriptorBufferInfo bi = {s.buf, vo[k], 64};
        VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi};
        vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_qdx_pl, 0, 1, &w);
        vk.vkCmdDispatch(g_cb, 1, 1, 1);
        g_qdx[g_qdx_n].ind = vi[k]; g_qdx[g_qdx_n].buf = s.buf; g_qdx[g_qdx_n++].off = vo[k] + 32; g_qdx_copies++;
    }
    qdx_phase_barrier(g_cb, 2);
    vka_dyn_invalidate();
    if (g_qdx_scans + g_qdx_splits == 1 || (g_qdx_scans + g_qdx_splits) % 20000 == 0)
        VLOG("indirect quad draws: %llu conversions, %llu look-aheads, %llu render passes split", (unsigned long long)g_qdx_copies,
             (unsigned long long)g_qdx_scans, (unsigned long long)g_qdx_splits);
}
static void qdx_scan(const uint8_t *p) {
    enum { QMAX = 256 }; uint64_t q[QMAX];
    int nq = ind_scan_collect(p, 1, q, QMAX);
    g_qdx_scan_ep = g_qdx_ep;
    if (nq) { g_qdx_scans++; qdx_convert(q, nq); }
}
static void qdx_before_draw(const uint8_t *p, const p_draw *d) {
    if (!qdx_on()) return;
    qdx_sub();
    int ind_quad = d && d->prim == NVN_DRAW_PRIMITIVE_QUADS && d->ind && !d->mdi_cnt;
    if (!vka_rp_on()) { if (g_qdx_scan_ep != g_qdx_ep || (ind_quad && qdx_find(d->ind) < 0)) qdx_scan(p); return; }
    if (ind_quad && qdx_find(d->ind) < 0) { vka_rp_end(); g_qdx_splits++; qdx_scan(p); }
}
int vka_qdx_args(uint64_t ind, VkBuffer *b, VkDeviceSize *o) {
    if (!qdx_on()) return 0;
    int i = qdx_find(ind); if (i < 0) return 0;
    if (b) *b = g_qdx[i].buf;
    if (o) *o = g_qdx[i].off;
    return 1;
}

// Mesh draws through compute (vka_memu_draw.inc, docs/reference/rendering.md "Mesh draws through compute"): when a render pass is about to open, memu_scan looks ahead in
// replay order (this list, the lists that called it) for the mesh draws up to the next record that could change what their task / mesh shaders read or end the pass
// (anything memu_allowed does not take: a dispatch, copy, fill, inline update, barrier, render target change, wait, render condition), and has vka_draw.c record all their
// compute work there, before the pass: three walks of those records with the state as it will be at each draw (vka_state_op on a copy of the replay's). A mesh draw met
// in an open pass that no look-ahead reached ends the pass first (a split, counted). g_memu_cover: a look-ahead reached past the record being replayed (cleared by any
// record it stops at, and by a new submission)
// Game barriers (DM_VK_MESH_EMU_BAR=1, live; default 1, with DM_VK_BAR_KEEP): the look-ahead goes on past one, as most are taken inside the pass (vka_rp_game_barrier),
// so a mesh draw after a barrier between the draws of one pass no longer ends that pass (OoT: about 80 such barriers and 27 split passes a frame on an Adreno 740, Forgejo
// #249). A draw past a barrier is taken when its task and mesh shaders write no memory and sample no texture (vka_memu_draw.inc memu_hoistable); otherwise the look-ahead
// stops there. A barrier the replay does not take inside the pass (a draw before it wrote memory, or no pass open) drops the entries past it (vka_memu_bar_met)
// Why a look-ahead stopped (the replay statistics' "look-ahead stops" part): the record kind, by op; MEMU_STOP_LIMIT the batch's most draws (128, fewer after a batch outgrew the arena: vka_memu_batch_limit), _HOIST a draw past a barrier
enum { MEMU_BEGIN, MEMU_ADD, MEMU_SETUP, MEMU_TASK, MEMU_DIST, MEMU_MESH, MEMU_END };
int vka_memu_batch(int phase, const vka_dstate *d, const p_draw *dw, const uint8_t *p, int idx, int bars);
int vka_wait_holds(uint32_t op, const void *a);   // vka_worker.c: whether an event wait holds now, without vka_wait_pass's side effects (DM_VK_RASEN_CS)
int vka_memu_on(void); int vka_memu_split_ok(void); int vka_memu_covered(void); int vka_memu_has(const uint8_t *p); void vka_memu_cur(const uint8_t *p); void vka_memu_bar_met(int kept);
static int g_memu_cover; static uint64_t g_memu_sub = ~0ull; static vka_dstate g_memu_st;
enum { MEMU_STOP_BARRIER, MEMU_STOP_UB, MEMU_STOP_RT, MEMU_STOP_DISPATCH, MEMU_STOP_COPY, MEMU_STOP_WAIT, MEMU_STOP_COND, MEMU_STOP_OTHER, MEMU_STOP_LIMIT, MEMU_STOP_HOIST, MEMU_STOP_N };
static uint64_t g_memu_stop[MEMU_STOP_N];
static int memu_cross(void) { return VKA_ENV("DM_VK_MESH_EMU_BAR", 1) && VKA_ENV("DM_VK_BAR_KEEP", 1); }
static int memu_stop_kind(uint32_t op) {
    switch (op) {
    case OP_BARRIER: return MEMU_STOP_BARRIER;
    case OP_UPDATE_UB: return MEMU_STOP_UB;
    case OP_SET_RT: return MEMU_STOP_RT;
    case OP_DISPATCH: return MEMU_STOP_DISPATCH;
    case OP_CLEAR_BUF: case OP_CLEAR_TEX: case OP_COPY_B2B: case OP_COPY_B2T: case OP_COPY_T2B: case OP_COPY_T2T: return MEMU_STOP_COPY;
    case OP_WAIT_EVENT: case OP_WAIT_SYNC: case OP_SIGNAL_EVENT: return MEMU_STOP_WAIT;
    case OP_RENDER_COND: return MEMU_STOP_COND;
    default: return MEMU_STOP_OTHER;
    }
}
// The replay statistics' part: per frame, the look-ahead's stops that ended a walk with mesh draws, by what stopped it
void vka_memu_stop_stats(char *b, size_t n, double frames) {
    static uint64_t s0[MEMU_STOP_N]; uint64_t t = 0; for (int i = 0; i < MEMU_STOP_N; i++) t += g_memu_stop[i] - s0[i];
    if (frames <= 0 || !t) { if (n) b[0] = 0; memcpy(s0, g_memu_stop, sizeof s0); return; }
    static const char *const nm[MEMU_STOP_N] = {"barrier", "inline update", "render targets", "dispatch", "copy / clear", "wait / event", "render condition", "other", "batch size", "a draw past a barrier"};
    size_t o = (size_t)snprintf(b, n, "mesh look-ahead stops per frame:");
    for (int i = 0; i < MEMU_STOP_N && o < n; i++) if (g_memu_stop[i] != s0[i]) {
        if (i == MEMU_STOP_LIMIT) o += (size_t)snprintf(b + o, n - o, " %s (%d draws now) %.1f,", nm[i], vka_memu_batch_limit(), (g_memu_stop[i] - s0[i]) / frames);   // (the size in force: vka_memu_batch_limit)
        else o += (size_t)snprintf(b + o, n - o, " %s %.1f,", nm[i], (g_memu_stop[i] - s0[i]) / frames); }
    if (o < n && o && b[o - 1] == ',') b[o - 1] = 0;
    memcpy(s0, g_memu_stop, sizeof s0);
}
static int memu_allowed(uint32_t op) {
    switch (op) {
    case OP_END: case OP_JUMP: case OP_BEGIN: case OP_CALL: case OP_DRAW: case OP_DRAW_IDX: case OP_SCISSOR: case OP_COPY_STRIDE: case OP_CLEAR_COLOR: case OP_CLEAR_DS:
    case OP_REPORT_COUNTER: case OP_RESET_COUNTER: case OP_FENCE_SYNC: case OP_VIEWPORTS: case OP_DEPTH_RANGE: case OP_BIND_PROGRAM: case OP_BIND_STATE: case OP_BIND_VATTR:
    case OP_BIND_VSTREAM: case OP_BIND_VBUF: case OP_BIND_VBUF1: case OP_BIND_UBO: case OP_BIND_UBO_SMALL: case OP_BIND_SSBO: case OP_BIND_TEX: case OP_BIND_TEX1: case OP_BIND_SAMP:
    case OP_BIND_IMG: case OP_STENCIL: case OP_POLY_OFFSET: case OP_SET_TEX_POOL: case OP_SET_SAMP_POOL: case OP_BLEND_COLOR: case OP_DEPTH_CLAMP: case OP_TF_BIND: case OP_TF_STATE:
    case OP_DEPTH_BOUNDS: case OP_RAST_DISCARD: case OP_VP_SWIZZLE: case OP_PRIM_RESTART: case OP_ALPHA_REF: case OP_PUSH_CONST: case OP_DISCARD: case OP_PATCH_SIZE: return 1;
    default: return 0;
    }
}
// One walk from record p; phase MEMU_ADD counts the mesh draws it hands over (the later walks meet the same ones in the same order, and pass over those MEMU_ADD did not
// take); phase -1 only says whether there is one, without the state. Game barriers are crossed when memu_cross (counted: each draw's entry keeps how many it crossed)
static int memu_walk(const uint8_t *p, int phase, int limit) {
    const uint8_t *ret[17]; int nret = g_nxret, n = 0, bars = 0, cross = memu_cross(), stop = -1; memcpy(ret, g_xret, sizeof(ret[0]) * (size_t)nret);
    if (phase >= 0) memcpy(&g_memu_st, &S.d, sizeof g_memu_st);
    for (int guard = 0; guard < 200000; guard++) {
        op_hdr h; memcpy(&h, p, sizeof h); const void *a = p + 8;
        if (h.op == OP_END) { if (!nret) break; p = ret[--nret]; continue; }
        if (h.op == OP_JUMP) { memcpy(&p, a, 8); if (vka_cmd_bad(p)) break; continue; }   // a target that names no record: exec ends the list there (vka_cmdhandle.h)
        if (h.op == OP_CALL) { if (nret == 17) break; ret[nret++] = p + h.size; memcpy(&p, a, 8); if (vka_cmd_bad(p)) break; continue; }
        if (h.op == OP_BARRIER && cross && h.size >= 8) { bars++; p += h.size; continue; }
        if (h.op == OP_RENDER_COND && !vka_memu_split_ok()) { p += h.size; continue; }   // DM_VK_RASEN_CS: the lawn's compute does not depend on a render condition (a draw it skips only wastes the compute)
        // DM_VK_RASEN_CS: a signal only marks the work before it (the compute moved before it adds to that work), and an event wait that already holds has its producer
        // recorded before this point (sammel9: wait / event 0.9 look-ahead stops a frame). A wait that does not hold yet, or a sync wait, still ends the walk
        if (!vka_memu_split_ok() && h.size >= 8 && (h.op == OP_SIGNAL_EVENT || (h.op == OP_WAIT_EVENT && vka_wait_holds(h.op, a)))) { p += h.size; continue; }
        if (!memu_allowed(h.op) || h.size < 8) { stop = memu_stop_kind(h.op); break; }
        if (h.op == OP_DRAW) { p_draw t; const p_draw *d = draw_rec(a, h.size, &t);
            if (d->prim == NVN_PRIM_MESH && !d->mdi_cnt) {
                if (n >= limit) { stop = MEMU_STOP_LIMIT; break; }
                if (phase < 0) return 1;
                if (!vka_memu_batch(phase, &g_memu_st, d, p, n, bars)) { stop = MEMU_STOP_HOIST; break; }
                n++; } }
        else if (h.op != OP_DRAW_IDX && phase >= 0) vka_state_op(&g_memu_st, h.op, a);
        p += h.size;
    }
    if (phase == MEMU_ADD && n && stop >= 0) g_memu_stop[stop]++;
    return n;
}
int vka_memu_covered(void) { return g_memu_cover; }   // (DM_VK_RASEN_CS's log: a lawn draw not prepared under a look-ahead or not)
static void memu_scan(const uint8_t *p) {
    g_memu_cover = 1;
    vka_memu_batch(MEMU_BEGIN, NULL, NULL, NULL, 0, 0);   // (also with no mesh draw ahead: an entry of the last batch the replay passed over is not taken later)
    if (S.rc_skip || !memu_walk(p, -1, 1)) return;   // (most passes have no mesh draw: no state copied for them)
    // Setup can consume fenced overflow feedback and lower the next batch's limit.
    // Finish every record already collected, including repeated calls of the same list.
    int count = memu_walk(p, MEMU_ADD, vka_memu_batch_limit());
    if (!count) return;
    vka_memu_batch(MEMU_SETUP, NULL, NULL, NULL, 0, 0);
    memu_walk(p, MEMU_TASK, count);
    vka_memu_batch(MEMU_DIST, NULL, NULL, NULL, 0, 0);
    memu_walk(p, MEMU_MESH, count);
    vka_memu_batch(MEMU_END, NULL, NULL, NULL, 0, 0);
}
static void memu_before_draw(const uint8_t *p, const p_draw *d) {
    if (!vka_memu_on()) return;
    if (g_memu_sub != g_n_sub) { g_memu_sub = g_n_sub; g_memu_cover = 0; }
    int mesh = d && d->prim == NVN_PRIM_MESH;
    if (!vka_rp_on()) { if (!g_memu_cover || (mesh && !vka_memu_has(p) && vka_memu_split_ok())) memu_scan(p); }
    else if (mesh && !vka_memu_has(p) && vka_memu_split_ok()) { vka_rp_end(); vka_memu_n_splits++; memu_scan(p); }
    vka_memu_cur(p);   // (after the look-ahead: the next entry of this record in the batch, which moves past it; a record met twice in one look-ahead has an entry per meeting)
}

static void seg_write(const void *a) { struct { VkCommandBuffer cb; VkPipelineStageFlagBits st; uint32_t q; } w; memcpy(&w, a, sizeof w); qf.write(w.cb, w.st, g_sqp, w.q); }
// NVN queue waits (vka_qsched.h): the replay worker answers whether a wait holds (vka_wait_pass); one that does not ends the replay of this submission here, and its continuation
// (the record after the wait and the return points of the lists that called it) is written to g_pk for vka_rp_resume. Replays outside the worker pass every wait
int vka_wait_pass(uint32_t op, const void *a, const uint8_t *rec);   // vka_worker.c
void vka_event_replayed(volatile uint32_t *w, uint32_t mode, uint32_t v);
static qs_cont *g_pk;
// A later record of an indirect-count multi-draw that its first record makes whole (vka_draw.c vka_mdi_gpu): nothing of its own to record
static const uint8_t *g_exec_p;
static int dc_tex_same(const tex_t *a, const tex_t *b) { return a == b || (a && b && a->serial && a->serial == b->serial); }
static int dc_rt_same(const p_set_rt *a, const p_set_rt *b) {
    if (!dc_tex_same(a->depth, b->depth)) return 0;
    if (a->n != b->n) return 0;
    for (int i = 0; i < a->n && i < 8; i++) if (!dc_tex_same(a->color[i], b->color[i])) return 0;
    return 1;
}
static int dc_full_scissor(int has_sc, const p_scissor *sc, uint32_t w, uint32_t h) {
    return !has_sc || (sc->x <= 0 && sc->y <= 0 && (int64_t)sc->x + sc->w >= (int64_t)w && (int64_t)sc->y + sc->h >= (int64_t)h);
}
// DM_VK_TILE_MEM bit 1 (vka_draw.c "Tile memory"): the attachments of the pass being opened over rt that the game discards before the pass ends, with no draw or clear over
// them after the discard (bit i colour i, bit 8 depth and stencil). The look-ahead follows the list as the replay will: the pass ends at targets that are not rt, a dispatch,
// copy, buffer or texture clear, inline update, wait, render condition or DLSS; anything it cannot follow (a split for DM_VK_CHUNK_PASS, the list's end) gives nothing
uint32_t vka_exec_discard_ahead(const p_set_rt *rt) {
    if (!g_exec_p || !rt) return 0;
    int cp = VKA_ENV("DM_VK_CHUNK_PASS", 450);
    uint64_t cur_in = g_stat_draws > g_chunk_d0 ? g_stat_draws - g_chunk_d0 : 0, draws = 0;
    int chunk_watch = g_cb && g_nx < NCHUNK && (cp > 0 || g_chunk_draws > 0);
    const uint8_t *p = g_exec_p, *ret[17]; int nret = g_nxret; if (nret > 17) nret = 17; if (nret) memcpy(ret, g_xret, sizeof(ret[0]) * (size_t)nret);
    uint32_t disc = 0;
    for (int guard = 0; guard < 4096; guard++) {
        op_hdr h; memcpy(&h, p, sizeof h); const void *a = p + 8;
        if (h.op == OP_END) { if (!nret) return 0; p = ret[--nret]; continue; }
        if (h.op == OP_JUMP) { memcpy(&p, a, 8); if (vka_cmd_bad(p)) return 0; continue; }   // a target that names no record: exec ends the list there (vka_cmdhandle.h)
        if (h.op == OP_CALL) { if (nret == 17) return 0; ret[nret++] = p + h.size; memcpy(&p, a, 8); if (vka_cmd_bad(p)) return 0; continue; }
        if (h.size < 8) return 0;
        if (h.op == OP_DRAW || h.op == OP_DRAW_IDX || h.op == OP_MULTI_DRAW || h.op == OP_DRAW_TEX) {
            draws++;
            if (chunk_watch && ((cp > 0 && cur_in + draws >= (uint64_t)cp) || (g_chunk_draws > 0 && cur_in + draws >= (uint64_t)g_chunk_draws))) return 0;
            disc = 0;   // drawn into again: needed
        } else if (h.op == OP_CLEAR_COLOR) { const p_clear_color *c = a; if (c->index >= 0 && c->index < 8) disc &= ~(1u << c->index); }
        else if (h.op == OP_CLEAR_DS) disc &= ~(1u << 8);
        else if (h.op == OP_DISCARD) { int32_t i = ((const p_discard *)a)->index; disc |= i < 0 ? 1u << 8 : i < 8 ? 1u << i : 0; }
        else if (h.op == OP_SET_RT) { if (!dc_rt_same(a, rt)) return disc; }
        else if (h.op == OP_BARRIER) { if (!VKA_ENV("DM_VK_BAR_KEEP", 1)) return disc; }
        else if (h.op == OP_DISPATCH || h.op == OP_COPY_B2T || h.op == OP_COPY_T2B || h.op == OP_COPY_T2T || h.op == OP_CLEAR_TEX || h.op == OP_DLSS || h.op == OP_WAIT_EVENT ||
                 h.op == OP_WAIT_SYNC || h.op == OP_RENDER_COND || h.op == OP_UPDATE_UB || h.op == OP_COPY_B2B || h.op == OP_CLEAR_BUF) return disc;
        p += h.size;
    }
    return 0;
}
uint32_t vka_exec_store_dc(const p_set_rt *rt, int has_rt, uint32_t pw, uint32_t ph) {
    int mode = VKA_ENV("DM_VK_STORE_DC", 0);
    if (mode <= 0 || !has_rt || !rt) return 0;
    if (mode >= 3) {
        uint32_t mask = 0;
        if (rt->depth) mask |= (1u << 8) | (1u << 9);
        if (mode >= 4) {
            int nc = rt->n < 8 ? rt->n : 8;
            for (int i = 0; i < nc; i++) {
                const tex_t *t = rt->color[i];
                if (t && !vka_is_window_tex(t->serial)) mask |= 1u << i;
            }
        }
        return mask;
    }
    if (!g_exec_p) return 0;
    uint32_t cand = 0;
    const tex_t *ctex[10] = {0};
    if (rt->depth) {
        vka_img *dim = vka_tex_get(rt->depth, g_cb);
        if (dim && dim->f.kind >= 3 && !dim->in_pool && !dim->sampled_read && dim->dc_frames >= 2) {
            if (dim->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) { cand |= 1u << 8; ctex[8] = rt->depth; }
            if (dim->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) { cand |= 1u << 9; ctex[9] = rt->depth; }
        }
    }
    if (mode >= 2) {
        int nc = rt->n < 8 ? rt->n : 8;
        for (int i = 0; i < nc; i++) {
            const tex_t *t = rt->color[i]; if (!t) continue;
            vka_img *cim = vka_tex_get(t, g_cb);
            if (cim && !cim->in_pool && !cim->sampled_read && cim->dc_frames >= 2 && cim->layers == 1 && (cim->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
                cand |= 1u << i; ctex[i] = t;
            }
        }
    }
    if (!cand) return 0;
    int cp = VKA_ENV("DM_VK_CHUNK_PASS", 450);
    uint64_t cur_in = g_stat_draws > g_chunk_d0 ? g_stat_draws - g_chunk_d0 : 0;
    int chunk_watch = g_cb && g_nx < NCHUNK && (cp > 0 || g_chunk_draws > 0);
    const uint8_t *p = g_exec_p;
    const uint8_t *ret[17]; int nret = g_nxret; if (nret > 17) nret = 17; if (nret) memcpy(ret, g_xret, sizeof(ret[0]) * (size_t)nret);
    p_set_rt cur_rt = *rt; int has_cur_rt = 1;
    p_scissor cur_sc = S.sc; int cur_has_sc = S.has_sc;
    int in_cur_pass = 1;
    uint64_t pass_draws = 0;
    uint32_t active = cand, confirmed = 0;
    for (int guard = 0; guard < 4096 && active; guard++) {
        op_hdr h; memcpy(&h, p, sizeof h); const void *a = p + 8;
        if (h.op == OP_END) { if (!nret) break; p = ret[--nret]; continue; }
        if (h.op == OP_JUMP) { memcpy(&p, a, 8); if (vka_cmd_bad(p)) break; continue; }   // a target that names no record: exec ends the list there (vka_cmdhandle.h)
        if (h.op == OP_CALL) { if (nret == 17) break; ret[nret++] = p + h.size; memcpy(&p, a, 8); if (vka_cmd_bad(p)) break; continue; }
        if (in_cur_pass) {
            if (h.op == OP_DRAW || h.op == OP_DRAW_IDX) {
                pass_draws++;
                if (chunk_watch && ((cp > 0 && cur_in + pass_draws >= (uint64_t)cp) || (g_chunk_draws > 0 && cur_in + pass_draws >= (uint64_t)g_chunk_draws))) return 0;
            } else if (h.op == OP_SET_RT) {
                const p_set_rt *nrt = a;
                if (!dc_rt_same(nrt, rt)) { in_cur_pass = 0; cur_rt = *nrt; has_cur_rt = 1; }
            } else if (h.op == OP_SCISSOR) {
                cur_sc = *(const p_scissor *)a; cur_has_sc = 1;
            } else if (h.op == OP_BARRIER) {
                if (!VKA_ENV("DM_VK_BAR_KEEP", 1)) in_cur_pass = 0;
            } else if (h.op == OP_DISPATCH || h.op == OP_COPY_B2T || h.op == OP_CLEAR_TEX) {
                in_cur_pass = 0;
            } else if (h.op == OP_COPY_T2T || h.op == OP_COPY_T2B || h.op == OP_DLSS || h.op == OP_WAIT_EVENT || h.op == OP_WAIT_SYNC || h.op == OP_RENDER_COND) {
                break;
            }
        } else {
            if (h.op == OP_SCISSOR) {
                cur_sc = *(const p_scissor *)a; cur_has_sc = 1;
            } else if (h.op == OP_SET_RT) {
                cur_rt = *(const p_set_rt *)a; has_cur_rt = 1;
            } else if (h.op == OP_CLEAR_DS) {
                const p_clear_ds *cd = a;
                if (has_cur_rt && dc_tex_same(cur_rt.depth, ctex[8]) && dc_full_scissor(cur_has_sc, &cur_sc, pw, ph)) {
                    if ((active & (1u << 8)) && cd->depth_mask) { confirmed |= 1u << 8; active &= ~(1u << 8); }
                    if ((active & (1u << 9)) && ((unsigned)cd->stencil_mask & 0xff) == 0xff) { confirmed |= 1u << 9; active &= ~(1u << 9); }
                }
            } else if (h.op == OP_CLEAR_COLOR) {
                const p_clear_color *cc = a;
                if (has_cur_rt && cc->index >= 0 && cc->index < cur_rt.n && cc->index < 8 && (cc->mask & 0xf) == 0xf && dc_full_scissor(cur_has_sc, &cur_sc, pw, ph)) {
                    for (int i = 0; i < 8; i++) if ((active >> i & 1) && dc_tex_same(cur_rt.color[cc->index], ctex[i])) {
                        confirmed |= 1u << i; active &= ~(1u << i);
                    }
                }
            } else if (h.op == OP_CLEAR_TEX) {
                const p_clear_tex *ct = a;
                if (ct->tex && (ct->mask & 0xf) == 0xf && ct->r.xoffset == 0 && ct->r.yoffset == 0 && (uint32_t)ct->r.width >= pw && (uint32_t)ct->r.height >= ph) {
                    if ((active & ((1u << 8) | (1u << 9))) && dc_tex_same(ct->tex, ctex[8])) {
                        confirmed |= active & ((1u << 8) | (1u << 9)); active &= ~((1u << 8) | (1u << 9));
                    }
                    for (int i = 0; i < 8; i++) if ((active >> i & 1) && dc_tex_same(ct->tex, ctex[i])) {
                        confirmed |= 1u << i; active &= ~(1u << i);
                    }
                }
            } else if (h.op == OP_DRAW || h.op == OP_DRAW_IDX) {
                if (!has_cur_rt) break;
                if ((active & ((1u << 8) | (1u << 9))) && dc_tex_same(cur_rt.depth, ctex[8])) active &= ~((1u << 8) | (1u << 9));
                int nc = cur_rt.n < 8 ? cur_rt.n : 8;
                for (int i = 0; i < 8; i++) if (active >> i & 1) {
                    for (int j = 0; j < nc; j++) if (dc_tex_same(cur_rt.color[j], ctex[i])) { active &= ~(1u << i); break; }
                }
            } else if (h.op == OP_DISPATCH || h.op == OP_COPY_T2T || h.op == OP_COPY_T2B || h.op == OP_DLSS || h.op == OP_WAIT_EVENT || h.op == OP_WAIT_SYNC || h.op == OP_RENDER_COND) {
                break;
            }
        }
        if (h.size < 8) break;
        p += h.size;
    }
    return confirmed;
}
static int mdi_rest(uint32_t op, const void *a, uint32_t size) {   // (a multi-draw's record is always whole: hle_nvn.c rec_draw; a plain draw's stops before ind)
    if (op == OP_DRAW) { if (size - 8 < sizeof(p_draw)) return 0; const p_draw *d = a; return d->mdi_cnt && d->mdi_i > 0 && d->prim != NVN_PRIM_MESH && d->prim != NVN_DRAW_PRIMITIVE_QUADS && vka_mdi_gpu(0, d->mdi_n, d->mdi_stride); }
    if (op == OP_DRAW_IDX) { if (size - 8 < sizeof(p_draw_idx)) return 0; const p_draw_idx *d = a; return d->mdi_cnt && d->mdi_i > 0 && vka_mdi_gpu(1, d->mdi_n, d->mdi_stride); }
    return 0;
}
static int exec(const uint8_t *p, int depth) {   // 1: parked at a wait (g_pk holds where it goes on)
    for (;;) {
        op_hdr h; memcpy(&h, p, sizeof h);
        const void *a = p + 8;
        if ((h.op == OP_DRAW || h.op == OP_DRAW_IDX) && h.size >= 8 && mdi_rest(h.op, a, h.size)) { p += h.size; continue; }
        if (g_memu_cover && !memu_allowed(h.op) && !(h.op == OP_BARRIER && memu_cross()) && !(h.op == OP_RENDER_COND && !vka_memu_split_ok())) g_memu_cover = 0;   // (mesh draws through compute: the look-ahead stopped here)
        // DM_VK_RASEN_CS (no pass splits): a clear may open the pass before its first draw, so the look-ahead runs there too (sammel9: the lawn draws were never prepared)
        if ((h.op == OP_CLEAR_COLOR || h.op == OP_CLEAR_DS) && h.size >= 8 && g_cb && !S.rc_skip && !vka_memu_split_ok() && vka_memu_on() && !vka_rp_on()) memu_before_draw(p, NULL);
        switch (h.op) {
        case OP_DRAW: case OP_DRAW_IDX: case OP_DRAW_TEX: case OP_CLEAR_COLOR: case OP_CLEAR_DS: case OP_CLEAR_TEX:
        case OP_CLEAR_BUF: case OP_COPY_B2B: case OP_COPY_B2T: case OP_COPY_T2B: case OP_COPY_T2T: case OP_DISPATCH:
        case OP_DLSS: case OP_BARRIER: case OP_WAIT_EVENT: case OP_WAIT_SYNC: case OP_TF_STATE:
        case OP_REPORT_COUNTER: case OP_RESET_COUNTER:
            vka_ub_flush();
            break;
        default: break;
        }
        int bar_kept = 0;   // a game barrier taken inside the open pass (vka_rp_game_barrier): no pass end, no full barrier
        int pm_kept = 0;    // DM_VK_PM_DISPATCH: a dispatch the open pass goes on over (vka_pm_dispatch)
        if (g_cb) vka_pm_op(h.op);
        switch (h.op) {   // GPU work other than a dispatch: after the barrier the dispatches before it left pending (vka_draw.c "Dispatch order"), and before a part ends at a draw
        case OP_DRAW: case OP_DRAW_IDX: case OP_DRAW_TEX: case OP_CLEAR_COLOR: case OP_CLEAR_DS: case OP_CLEAR_TEX: case OP_CLEAR_BUF: case OP_COPY_B2B: case OP_COPY_B2T:
        case OP_COPY_T2B: case OP_COPY_T2T: case OP_REPORT_COUNTER: vka_disp_settle(g_cb); break;
        default: break;
        }
        if (h.op == OP_DRAW || h.op == OP_DRAW_IDX) chunk_check();   // before a draw that opens a new pass
        switch (h.op) {   // a render pass a draw opened stays open across draws and state; anything else closes it first
        case OP_END: case OP_BEGIN: case OP_JUMP: case OP_CALL: case OP_SIGNAL_EVENT: case OP_REPORT_COUNTER: case OP_FENCE_SYNC: case OP_RENDER_COND: case OP_RESET_COUNTER: case OP_WAIT_EVENT: case OP_WAIT_SYNC:
        case OP_SCISSOR: case OP_COPY_STRIDE: case OP_UPDATE_UB: case OP_DRAW: case OP_DRAW_IDX: break;
        case OP_SET_RT: if (g_cb && !vka_pass_keep()) vka_rp_end(); else if (g_cb) vka_rp_set_rt((const p_set_rt *)a); break;
        case OP_BARRIER: if (g_cb) { int32_t bits; memcpy(&bits, a, 4); bar_kept = vka_rp_game_barrier((uint32_t)bits); if (!bar_kept && (vka_rp_on() || !VKA_ENV("DM_VK_TBDR_PC", 1))) vka_rp_end(); }
                         if (vka_memu_on()) { vka_memu_bar_met(bar_kept); if (!bar_kept) g_memu_cover = 0; }   // (the batch's entries past a barrier not taken in the pass go: vka_memu_draw.inc)
                         break;
        case OP_CLEAR_COLOR: case OP_CLEAR_DS: break;   // the pass is ended by the next draw over other targets, or the clear (vka_rp_clear)
        case OP_DISCARD: break;   // no GPU work: the pass goes on (vka_draw.c "Tile memory")
        case OP_DISPATCH: if (g_cb && vka_rp_on() && !S.rc_skip && vka_pm_dispatch(&S.d, a)) { pm_kept = 1; break; }
                          __attribute__((fallthrough));   // (as before: the pass ends)
        default: if (g_cb && !vka_state_op(&S.d, h.op, a) && (vka_rp_on() || !VKA_ENV("DM_VK_TBDR_PC", 1) || (h.op != OP_CLEAR_BUF && h.op != OP_COPY_B2B))) vka_rp_end_at("op", (int)h.op); else if (!g_cb) vka_state_op(&S.d, h.op, a); break;
        }
        switch (h.op) {
        case OP_END: return 0;
        case OP_BEGIN: break;
        case OP_JUMP: memcpy(&p, a, 8); if (vka_cmd_bad(p)) { VRED_ONCE("replay: a JUMP to %p, which names no record: the list ends there", (const void *)p); return 0; } continue;
        case OP_CALL: { uint64_t t; memcpy(&t, a, 8);
            if (vka_cmd_bad((const void *)(uintptr_t)t)) VRED_ONCE("replay: a CALL to %p, which names no record: not followed", (const void *)(uintptr_t)t);
            else if (depth < 16) { g_xret[g_nxret++] = p + h.size; int pk = exec((const uint8_t *)(uintptr_t)t, depth + 1); g_nxret--; if (pk) return 1; } else VRED_ONCE("command lists nested deeper than 16");
            break; }
        case OP_SIGNAL_EVENT: { uint64_t val; uint32_t m, v; memcpy(&val, a, 8); memcpy(&m, (const uint8_t *)a + 8, 4); memcpy(&v, (const uint8_t *)a + 12, 4); post((pop){1, m, v, 0, val});
            if (VKA_ENV("DM_VK_SYNC_DIAG", 0)) sdiag_signal(val);
            vka_event_replayed((volatile uint32_t *)(uintptr_t)val, m, v); break; }
        case OP_WAIT_EVENT: case OP_WAIT_SYNC:
            if (g_pk && !vka_wait_pass(h.op, a, p)) {
                if (g_nxret > QS_NRET) { VRED_ONCE("a wait inside command lists nested deeper than %d: passed", QS_NRET); break; }
                g_pk->p = p + h.size; g_pk->nret = g_nxret; memcpy(g_pk->ret, g_xret, sizeof(g_xret[0]) * (size_t)g_nxret);
                return 1;
            }
            break;
        case OP_REPORT_COUNTER: { uint64_t t, ad; memcpy(&t, a, 8); memcpy(&ad, (const uint8_t *)a + 8, 8);
            uint32_t q = 0;
            int ts_imm = (t == NVN_COUNTER_TYPE_TIMESTAMP || t == NVN_COUNTER_TYPE_TIMESTAMP_TOP) && VKA_ENV("DM_VK_TS_IMMEDIATE", 0);
            if (!ts_imm && g_sqp && g_cb && g_sq_n < SEGQ && (t == NVN_COUNTER_TYPE_TIMESTAMP || t == NVN_COUNTER_TYPE_TIMESTAMP_TOP)) {
                q = (uint32_t)(g_sq_base + g_sq_n++) + 1;
                struct { VkCommandBuffer cb; VkPipelineStageFlagBits st; uint32_t q; } w = {g_cb, t == NVN_COUNTER_TYPE_TIMESTAMP_TOP ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, q - 1};
                if (!vka_enc_call(seg_write, &w, sizeof w)) seg_write(&w);
                vka_rp_note_ts();
            }
            int oq_imm = VKA_ENV("DM_VK_OQ_IMMEDIATE", 0);
            if (t == NVN_COUNTER_TYPE_SAMPLES_PASSED) g_sp_run = 0;
            int counted = t == NVN_COUNTER_TYPE_SAMPLES_PASSED && oq_report(ad, (uint32_t)t);   // (Occlusion queries: its record is written by oq_done)
            if (VKA_ENV("DM_VK_SYNC_DIAG", 0)) {
                if (t == NVN_COUNTER_TYPE_SAMPLES_PASSED) atomic_fetch_add_explicit(counted ? &g_sdiag.rc_sp_cnt : &g_sdiag.rc_sp_unc, 1, memory_order_relaxed);
                else if (t == NVN_COUNTER_TYPE_TIMESTAMP) atomic_fetch_add_explicit(&g_sdiag.rc_ts, 1, memory_order_relaxed);
                else if (t == NVN_COUNTER_TYPE_TIMESTAMP_TOP) atomic_fetch_add_explicit(&g_sdiag.rc_ts_top, 1, memory_order_relaxed);
                else {
                    atomic_fetch_add_explicit(&g_sdiag.rc_other, 1, memory_order_relaxed);
                    if (t < 32) atomic_fetch_or_explicit(&g_sdiag.rc_other_mask, 1u << (uint32_t)t, memory_order_relaxed);
                    else atomic_store_explicit(&g_sdiag.rc_other_hi, t, memory_order_relaxed);
                }
            }
            if (q) g_slot_nq[g_sq_base / SEGQ] = g_sq_n;
            // With DM_NVN_SYNC_EARLY=1, frame N waits on frame N-2's fence instead of N-1's (nvn_queue.inc ~438), so the game reads N-1's occlusion report before N-1's fence finishes.
            // For uncounted SAMPLES_PASSED (!counted): DM_VK_OQ_IMMEDIATE=1 writes {1, ticks} at replay record time; =2 already wrote it synchronously in nq_flatten and skips both replay write and post().
            if (ts_imm) {
                uint64_t tk = nvn_timestamp_from_ns(report_ns());
                uint64_t rec[2] = {DM_GAME_RENDER_COND ? 0 : tk, tk};
                if (ad) memcpy((void *)(uintptr_t)ad, rec, sizeof rec);
            } else if (!counted && t == NVN_COUNTER_TYPE_SAMPLES_PASSED && oq_imm) {
                if (oq_imm == 1) {
                    uint64_t rec[2] = {vka_oq_const(), nvn_timestamp_from_ns(report_ns())};
                    if (ad) memcpy((void *)(uintptr_t)ad, rec, sizeof rec);
                }
            } else if (!counted) post((pop){2, 0, q, (uint32_t)t, ad, q ? atomic_load(&g_slot_use[g_sq_base / SEGQ]) : 0});
            if (DM_GAME_RENDER_COND || VKA_ENV("DM_VK_CLEAR_SMALL", 0)) rc_note(ad, t == NVN_COUNTER_TYPE_TIMESTAMP || t == NVN_COUNTER_TYPE_TIMESTAMP_TOP ? RCK_TS : counted ? RCK_OQ : RCK_CONST);
            if (atomic_load_explicit(&g_synclog, memory_order_relaxed) > 0) VLOG("sync report: frame %llu type %llu at draw %llu of the submission, part %d, recording at %.2f ms", (unsigned long long)g_frame,
                                                                           (unsigned long long)t, (unsigned long long)(g_stat_draws - g_sub_draws0), g_nx + 1, ms_now());
            break; }
        case OP_FENCE_SYNC: { sync_t *s; memcpy(&s, a, 8); s->fence = vka_exec_cur_fence(); s->fenced = 1; break; }   // the fence this submission commits with
        case OP_RENDER_COND: { const p_render_cond *rc = a;
            g_occ_blk.on = 0;
            if (rc->mode >= 2) S.rc_skip = rc->mode == 3;
            else { uint64_t x, y; g_occ_reused = 0; int known = rc_known(rc->addr, &x) && rc_known(rc->addr + 16, &y); S.rc_skip = known && (rc->mode ? x == y : x != y);
                   if (!known && VKA_ENV("DM_VK_OCC_REC", 0) == 3) { const rc_ent *e0 = rcm_find(rc->addr), *e1 = rcm_find(rc->addr + 16);
                       if (e0 && e0->kind == RCK_OQ) { g_occ_blk.addr = rc->addr; g_occ_blk.sub = e1 && e1->sub > e0->sub ? e1->sub : e0->sub; g_occ_blk.mode = rc->mode; g_occ_blk.on = 1; } }
                   if (g_occ_reused) { g_occ_rc++; g_occ_rc_skip += S.rc_skip; if (S.rc_skip && VKA_ENV("DM_VK_OCC_REC", 0) == 1) occ_set_add(rc->addr); }
                   if (VKA_ENV("DM_VK_OCC_REC", 0) == 2 && (g_occ_set_n || g_occ_ph != g_occ_pt)) { memset(g_occ_set, 0, sizeof g_occ_set); g_occ_set_n = 0; g_occ_ph = g_occ_pt; }
                   if (!S.rc_skip && VKA_ENV("DM_VK_OCC_REPLAY", 0) && occ_set_has(rc->addr)) { S.rc_skip = 1; g_occ_rp++; } }
            break; }
        case OP_RESET_COUNTER: { uint64_t t; memcpy(&t, a, 8); if (t == NVN_COUNTER_TYPE_SAMPLES_PASSED) oq_reset(); break; }
        case OP_CLEAR_BUF: mdx_write(); qdx_write(); if (g_cb) { const p_clear_buf *cb = a; vka_turf_xfer_note('f', 0, cb->addr, cb->size); vka_rw_pre(g_cb); buf_fill(cb->addr, cb->size, cb->value); clear_small(cb->addr, cb->size, cb->value); if (VKA_ENV("DM_VK_XFER_BAR", vka_xfer_bar_def())) vka_xfer_barrier(g_cb); else vka_barrier(g_cb); vka_rw_point(g_cb, 'f', 0, cb->value, cb->addr); } break;
        case OP_COPY_B2B: mdx_write(); qdx_write(); if (g_cb) { uint64_t s_, d, n; memcpy(&s_, a, 8); memcpy(&d, (const uint8_t *)a + 8, 8); memcpy(&n, (const uint8_t *)a + 16, 8); vka_turf_xfer_note('c', s_, d, n); if (VKA_ENV("DM_VK_SYNC_DIAG", 0)) { atomic_fetch_add_explicit(&g_sdiag.b2b_n, 1, memory_order_relaxed); atomic_fetch_add_explicit(&g_sdiag.b2b_bytes, n, memory_order_relaxed); if (vka_addr(d, n, NULL, NULL, NULL)) atomic_fetch_add_explicit(&g_sdiag.b2b_guest, 1, memory_order_relaxed); } vka_rw_pre(g_cb); buf_copy(s_, d, n); if (VKA_ENV("DM_VK_XFER_BAR", vka_xfer_bar_def())) vka_xfer_barrier(g_cb); else vka_barrier(g_cb); vka_rw_point(g_cb, 'c', 0, s_, d); } break;
        case OP_UPDATE_UB: mdx_write(); qdx_write(); g_n_ub++; if (g_cb) { uint64_t d, n; memcpy(&d, a, 8); memcpy(&n, (const uint8_t *)a + 8, 8); vka_turf_xfer_note('u', 0, d, n); if (!vka_rp_ub_defer(d, n, (const uint8_t *)a + 16)) { if (vka_rp_on() || !VKA_ENV("DM_VK_TBDR_PC", 1)) vka_rp_end(); vka_ub_carry_flush(); vka_ub_flush(); vka_disp_settle(g_cb); vka_rw_pre(g_cb); buf_update((const uint8_t *)a + 16, d, n); if (VKA_ENV("DM_VK_XFER_BAR", vka_xfer_bar_def())) vka_xfer_barrier(g_cb); else { vka_barrier(g_cb); vka_rp_synced(); } vka_rw_point(g_cb, 'u', 0, n, d); } } break;
        case OP_SET_RT: S.rt = *(const p_set_rt *)a; S.has_rt = 1; break;
        case OP_SCISSOR: S.sc = *(const p_scissor *)a; S.has_sc = 1; break;
        case OP_COPY_STRIDE: { const p_copy_stride *cs = a; if (cs->image) S.copy_img_stride = cs->stride; else S.copy_stride = cs->stride; break; }
        case OP_CLEAR_COLOR: if (!S.rc_skip && g_cb) clear_color(a); break;
        case OP_CLEAR_DS: if (!S.rc_skip && g_cb) clear_ds(a); break;
        case OP_DISCARD: if (g_cb && S.has_rt) vka_tm_discard(&S.rt, ((const p_discard *)a)->index); break;
        case OP_CLEAR_TEX: if (!S.rc_skip && g_cb) clear_tex(a); break;
        case OP_COPY_B2T: if (g_cb) copy_bt(a, 1, h.size); break;
        case OP_COPY_T2B: mdx_write(); qdx_write(); if (VKA_ENV("DM_VK_SYNC_DIAG", 0)) atomic_fetch_add_explicit(&g_sdiag.t2b_n, 1, memory_order_relaxed); if (g_cb) { vka_rw_pre(g_cb); copy_bt(a, 0, h.size); vka_rw_point(g_cb, 't', 0, 0, 0); } break;
        case OP_COPY_T2T: if (g_cb) copy_t2t(a); break;
        case OP_DLSS: if (!S.rc_skip && g_cb) dlss_eval(a); break;
        case OP_BARRIER: if (g_cb && !bar_kept) { int32_t bits; memcpy(&bits, a, 4); if (!vka_gbar_game(g_cb, (uint32_t)bits) && !vka_gbar_pass_only(g_cb)) { vka_barrier(g_cb); vka_rp_synced(); } } break;   // (vka_gbar.c: between dispatches, a compute-to-compute barrier at the next one)
        case OP_DRAW: { int rs = occ_draw(&S.d, h.op, a, h.size, S.rc_skip);
                      if (rs) { vka_rtlog_skip(&S.rt, S.has_rt, &S.d, "skipped by a render condition"); g_occ_dskip++; occ_key_note(S.d.bst[1]); }
                      if (!rs && g_cb && !oq_proxy_skip(&S.d)) { p_draw t; const p_draw *d = draw_rec(a, h.size, &t); g_stat_draws++; mdx_before_draw(p, d); qdx_before_draw(p, d); memu_before_draw(p, d); uint64_t sk = 0; if (g_oqc.count) vka_draw_stats(NULL, &sk, NULL, NULL);
                          g_exec_p = p; vka_draw(&S.d, &S.rt, S.has_rt, &S.sc, S.has_sc, d, NULL); g_exec_p = NULL; oq_lost(sk); } else if (!rs && g_oqc.count) g_oqc.lost++; break; }
        case OP_DRAW_IDX: { int rs = occ_draw(&S.d, h.op, a, h.size, S.rc_skip);
                          if (rs) { vka_rtlog_skip(&S.rt, S.has_rt, &S.d, "skipped by a render condition"); g_occ_dskip++; occ_key_note(S.d.bst[1]); }
                          if (!rs && g_cb && !oq_proxy_skip(&S.d)) { p_draw_idx t; g_stat_draws++; mdx_before_draw(p, NULL); qdx_before_draw(p, NULL); memu_before_draw(p, NULL); uint64_t sk = 0; if (g_oqc.count) vka_draw_stats(NULL, &sk, NULL, NULL);
                          g_exec_p = p; vka_draw(&S.d, &S.rt, S.has_rt, &S.sc, S.has_sc, NULL, draw_idx_rec(a, h.size, &t)); g_exec_p = NULL; oq_lost(sk); } else if (!rs && g_oqc.count) g_oqc.lost++; break; }
        case OP_AS_EXEC: case OP_AS_COPY: case OP_BIND_AS: case OP_RT_DISPATCH:
            if (V.ray_query && g_cb && h.size >= 8) {
                vka_rp_end(); vka_ub_flush(); vka_disp_settle(g_cb); vka_gbar_settle(g_cb);
                vka_rt_exec(g_cb, h.op, a, h.size - 8, &S.d);
            }
            break;
        case OP_DISPATCH: mdx_write(); qdx_write(); if (!S.rc_skip && g_cb && !pm_kept) vka_dispatch(&S.d, a); break;
        case OP_TF_STATE: vka_tf_state(a, g_cb); break;   // transform feedback's byte counts, and what was captured copied out at End / Pause (vka_tf.c); the state itself: vka_state_op above
        case OP_DRAW_TEX: not_yet(h.op); if (!S.rc_skip && g_oqc.count) { g_oqc.lost++; g_oqs_skip++; } break;
        default: break;   // state: taken by vka_state_op above
        }
        if (g_rcl) rcl_op(h.op, a);
        if (h.size < 8) { VRED("command record of size %u at %p (op %u): the list is cut here", h.size, (const void *)p, h.op); return 0; }
        p += h.size;
    }
}
// A gate at a wait of the submission being replayed (vka_worker.c): what it recorded so far goes to the queue as a part of its own (when a part is left), so only the
// commands after the wait wait for the gate; at a submission's first wait nothing is recorded yet and its first submission waits. ev: the gate's host event (vka_dev.c
// "Gates"): the commands after the wait wait for it too, with the host's writes before it in scope (the CPU's writes before its signal, made after this went to the queue)
typedef struct { VkCommandBuffer cb; VkEvent ev; } gate_ev_arg;
static void gate_ev_wait(const void *a) {   // (on the encoder thread when it is on: in order with the calls before)
    gate_ev_arg ga; memcpy(&ga, a, sizeof ga);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vk.vkCmdWaitEvents(ga.cb, 1, &ga.ev, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 1, &mb, 0, NULL, 0, NULL);
}
_Atomic uint64_t vka_gate_evrec[64];   // gate value -> its event wait was recorded at the top of its gated part
void vka_rp_gate(uint64_t g, VkEvent ev) {
    if (g_cb && g_nx < NCHUNK && g_stat_ops > g_sub_ops0) { vka_disp_settle(g_cb); vka_rp_end(); chunk(); }
    if (g > g_gate_next) g_gate_next = g;   // (two gates before a submission: the later one, as gates open in order)
    if (g_cb && ev) {   // (outside a pass: a wait with the host stage may not be in one)
        vka_rp_end();
        gate_ev_arg ga = {g_cb, ev};
        if (!vka_enc_call(gate_ev_wait, &ga, sizeof ga)) gate_ev_wait(&ga);
        if (g == g_gate_next) atomic_store(&vka_gate_evrec[g % 64], g);   // this part begins with the gate's event wait (DM_VK_GATE_INSTREAM, vka_dev.c)
        vka_crumb(g_cb, CR_GATE, g);   // DM_VK_CRUMBS: the GPU got past the gate's semaphore and its event (warm-play losses at a gate: which of the two held it)
    }
}
uint64_t vka_rec_fence(void) { return g_cur_fence ? g_cur_fence : vka_fence_last() + 1; }   // (as OP_FENCE_SYNC)
void vka_rp_exec(const uint8_t *handle, uint64_t fence) {
    if (fence) g_cur_fence = fence;
    if (handle && vka_cmd_bad(handle)) { VRED_ONCE("replay: command handle %p names no record: not replayed", (const void *)handle); return; }   // inline replay (vka_cmdhandle.h)
    if (handle) { g_pk = NULL; g_nxret = 0; exec(handle, 0); }
}
// The worker's replay of one handle of a submission: 1 when it stopped at a wait that does not hold yet (out: where it goes on)
int vka_rp_exec_pk(const uint8_t *handle, uint64_t fence, qs_cont *out) {
    if (fence) g_cur_fence = fence;
    if (!handle) return 0;
    g_pk = out; g_nxret = 0; int r = exec(handle, 0); g_pk = NULL; g_nxret = 0;
    return r;
}
// Goes on where a park stopped (c): the rest of the innermost list, then each caller's rest, outermost last
int vka_rp_resume(const qs_cont *c, uint64_t fence, qs_cont *out) {
    if (fence) g_cur_fence = fence;
    qs_cont k = *c; int r = 0;
    g_pk = out; g_nxret = k.nret; memcpy(g_xret, k.ret, sizeof(g_xret[0]) * (size_t)k.nret);
    if (exec(k.p, k.nret)) r = 1;
    for (int i = k.nret - 1; !r && i >= 0; i--) { g_nxret = i; if (exec(k.ret[i], i)) r = 1; }
    g_pk = NULL; g_nxret = 0;
    return r;
}
#endif
