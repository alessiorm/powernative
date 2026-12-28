#include "nvn_capture.h"
#include "nvn_hmap.h"
#include <sys/prctl.h>

#ifdef __APPLE__
void *objc_autoreleasePoolPush(void);
void objc_autoreleasePoolPop(void *);
#else
static void *objc_autoreleasePoolPush(void) { return NULL; }   // Android: no Objective-C objects to drain
static void objc_autoreleasePoolPop(void *p) { (void)p; }
#endif

// Ready continuations of NVN queues share the renderer's one ordered Metal queue.
// An unresolved wait parks its queue, never the submitting CPU or another queue.
typedef struct nq_receipt { unsigned refs, published; uint64_t fence, present, frame; } nq_receipt;   /* frame: the game frame it was made in (DM_NVN_SYNCLOG) */
enum { NQ_COMMANDS, NQ_EVENT, NQ_SYNC, NQ_FENCE, NQ_PRESENT };
typedef struct nq_node {
    struct nq_node *next;
    uint8_t *bytes; size_t length, capacity;
    unsigned kind, mode, closed, waiting; volatile uint32_t *event; uint32_t value;
    uint64_t wait_fence, event_predecessor; unsigned wait_kind; const sync_t *sync_source; nq_receipt *receipt;
    tex_t texture; double period; int crop[4], origin_ll;
} nq_node;
// (merge 09.12., upstream #880) a present and the fence of the work queued before it, taken together (mtl_present_fenced on Android)
static uint64_t nq_present_fenced(const tex_t *t,double period,const int crop[4],int origin_ll,uint64_t *pf) {
#ifdef __ANDROID__
    return mtl_present_fenced(t,period,crop,origin_ll,pf);
#else
    uint64_t r=mtl_present(t,period,crop,origin_ll); *pf=mtl_last_fence(); return r;
#endif
}
typedef struct nq_owned { struct nq_owned *next; unsigned kind; uint64_t data[]; } nq_owned;
typedef struct nq_job { struct nq_job *next; nq_node *first, *last; nq_receipt *receipt; nq_owned *owned; nvn_hmap objects; uint64_t frame, early_seq; int has_linear_rt; } nq_job;
static void nq_job_free(nq_job *j) {
    for(nq_owned *o=j->owned,*next;o;o=next) { next=o->next; if(o->kind==CAP_K_PROG) mtl_prog_unpin((prog_t *)o->data); else if(o->kind==CAP_K_TEX) mtl_tex_unpin(((tex_t *)o->data)->serial); free(o); }
    free(j->objects.keys); free(j->objects.vals); free(j);
}
#ifdef __ANDROID__
// The Vulkan replay records a submission on its own thread after mtl_exec returns (vka_worker.c keeps the handle), so the bytes and the job's snapshot copies
// (programs, textures the bytes point at) must outlive that: freed once the submission's fence is done (vka_after), not when this thread moves on
void vka_after(uint64_t fence, void (*fn)(void *), void *arg);
int vka_oq_immediate_sync(void);
uint64_t vka_oq_const(void);
static void nq_job_free_cb(void *j) { nq_job_free(j); }
#define NQ_JOB_FREE(j, f) vka_after((f), nq_job_free_cb, (j))
#define NQ_BYTES_FREE(b, f) do { if ((f) && (b)) vka_after((f), free, (b)); else free(b); } while (0)
#else
#define NQ_JOB_FREE(j, f) nq_job_free(j)
#define NQ_BYTES_FREE(b, f) free(b)
#endif
// ---------- S0 (DM_NVN_SUBMIT_READS) & S1 (DM_NVN_EARLY_READS): submit-thread range capture + seq -> fence table ----------
// Signal-safe table mapping monotonic submit sequence numbers (1, 2, ...) to physical GPU fences (NVN_FENCE_PENDING while queued/recording, 0 if no GPU work or 4096+ old).
enum { NQ_SEQ_CAP = 4096, NQ_SEQ_MASK = NQ_SEQ_CAP - 1 };
static _Atomic uint64_t g_nq_seq_gen;
static struct { _Atomic uint64_t seq, fence; } g_nq_seqf[NQ_SEQ_CAP];
static uint64_t nq_seq_alloc(void) {
    uint64_t seq = atomic_fetch_add_explicit(&g_nq_seq_gen, 1, memory_order_relaxed) + 1;
    unsigned k = (unsigned)(seq & NQ_SEQ_MASK);
    atomic_store_explicit(&g_nq_seqf[k].fence, NVN_FENCE_PENDING, memory_order_relaxed);
    atomic_store_explicit(&g_nq_seqf[k].seq, seq, memory_order_release);
    return seq;
}
static void nq_seq_publish(uint64_t seq, uint64_t fence) {
    if (!seq) return;
    unsigned k = (unsigned)(seq & NQ_SEQ_MASK);
    if (atomic_load_explicit(&g_nq_seqf[k].seq, memory_order_acquire) == seq)
        atomic_store_explicit(&g_nq_seqf[k].fence, fence, memory_order_release);
}
static uint64_t nq_seq_fence(uint64_t seq) {   // signal-safe: NVN_FENCE_PENDING, physical fence, or 0 if done/wrapped
    if (!seq) return 0;
    unsigned k = (unsigned)(seq & NQ_SEQ_MASK);
    if (atomic_load_explicit(&g_nq_seqf[k].seq, memory_order_acquire) != seq) return 0;
    return atomic_load_explicit(&g_nq_seqf[k].fence, memory_order_acquire);
}
static _Atomic uint64_t g_nq_se_frame;
// DM_NVN_WB_PRESENT_CAP: the last fence submitted before each of the last two presents (nq_worker), by the present's game frame
static struct { _Atomic uint64_t frame, fence; } g_nq_pcap[2];
static _Atomic unsigned g_nq_pcap_n;
static void nq_pcap_note(uint64_t frame, uint64_t fence) {   // the worker only
    unsigned k = atomic_fetch_add_explicit(&g_nq_pcap_n, 1, memory_order_relaxed) & 1;
    atomic_store_explicit(&g_nq_pcap[k].frame, UINT64_MAX, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    atomic_store_explicit(&g_nq_pcap[k].fence, fence, memory_order_relaxed);
    atomic_store_explicit(&g_nq_pcap[k].frame, frame, memory_order_release);
}
static uint64_t nq_pcap_before(uint64_t frame) {   // the fence of the newest present recorded for a frame before frame, 0 if none (no cap)
    uint64_t best = 0, bf = 0;
    for (int k = 0; k < 2; k++) {
        uint64_t f1 = atomic_load_explicit(&g_nq_pcap[k].frame, memory_order_acquire), fe = atomic_load_explicit(&g_nq_pcap[k].fence, memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        if (f1 == UINT64_MAX || f1 >= frame || f1 != atomic_load_explicit(&g_nq_pcap[k].frame, memory_order_relaxed)) continue;   // being written, or this frame's
        if (!best || f1 > bf) { best = fe; bf = f1; }
    }
    return best;
}   // last game frame where SYNC_EARLY armed the write barrier (avoids double-arming at present)
// Linear-RT submit ring (DM_NVN_EARLY_READS + DM_NVN_EARLY_WB): jobs with a linear render target, matched by frame before at early answer
static struct { _Atomic uint64_t frame, seq; } g_nq_lrt[16];
static _Atomic unsigned g_nq_lrt_n;
static void nq_lrt_note(uint64_t frame, uint64_t seq) {
    unsigned n = atomic_fetch_add_explicit(&g_nq_lrt_n, 1, memory_order_relaxed) & 15;
    atomic_store_explicit(&g_nq_lrt[n].seq, seq, memory_order_relaxed);
    atomic_store_explicit(&g_nq_lrt[n].frame, frame, memory_order_release);
}
// Per-queue persistent buffer bindings (carry across submissions and nq_cut() parts; accessed strictly under g_sub_mu)
typedef struct { uint64_t addr, len; uint32_t gen; uint8_t shadowed; } nq_rng;
typedef struct { uint64_t serial; uint8_t any_shadowed, prog_rw_unk; uint16_t prog_rw[8]; nq_rng ubo[8][16], ssbo[8][16], vbuf[16]; } nq_qbinds;
enum { NQ_QBINDS_MAX = 16 };
static nq_qbinds g_nq_qb[NQ_QBINDS_MAX];
static int g_nq_nqb;
static nq_qbinds *nq_qbinds_get(uint64_t serial) {
    for (int i = 0; i < g_nq_nqb; i++) if (g_nq_qb[i].serial == serial) return &g_nq_qb[i];
    if (g_nq_nqb < NQ_QBINDS_MAX) { nq_qbinds *b = &g_nq_qb[g_nq_nqb++]; memset(b, 0, sizeof *b); b->serial = serial; b->prog_rw_unk = 0xffu; return b; }
    return &g_nq_qb[0];   // shortcut: >16 distinct queues reuse slot 0; upgrade to dynamic list if a game creates >16 NVN queues
}
// ---------- S2 (DM_NVN_SUBMIT_COPY=1): 4 x 8 MiB mapped shadow ring for hot, non-GPU-written submit copies ----------
#ifdef __ANDROID__
void *vka_mem_mapped(size_t n);
int vka_addr_valid(uint64_t addr, uint64_t len);
uint64_t vka_buf_align(void);
uint64_t vka_done(void);
int vka_prog_rw_ssbo_mask(const prog_t *p, uint16_t rw_mask[8]);
enum { NQ_SC_CHUNKS = 4, NQ_SC_CHUNK_BYTES = 8u << 20 };
static pthread_mutex_t g_sc_init_mu = PTHREAD_MUTEX_INITIALIZER;
static struct {
    _Atomic int inited;
    uint8_t *ptr[NQ_SC_CHUNKS];
    uint64_t chunk_seq[NQ_SC_CHUNKS];
    uint32_t cur, pos;
    uint64_t align;
    uint64_t t0, f0, copies, bytes, dedup, prepends, wr_conf, ring_full, invalid, copy_ns;
} g_sc;
static int nq_sc_ensure_init(void) {   // called outside g_sub_mu before locking it (avoids lock-order coupling with vka_mem g_pl/g_rw)
    int st = atomic_load_explicit(&g_sc.inited, memory_order_acquire);
    if (st) return st > 0;
    pthread_mutex_lock(&g_sc_init_mu);
    st = atomic_load_explicit(&g_sc.inited, memory_order_relaxed);
    if (!st) {
        int ok = 1;
        for (int i = 0; i < NQ_SC_CHUNKS; i++) {
            g_sc.ptr[i] = vka_mem_mapped(NQ_SC_CHUNK_BYTES);
            if (!g_sc.ptr[i]) { ok = 0; break; }
            uintptr_t lo = (uintptr_t)g_sc.ptr[i];
            nvn_dirty_wb_ignore_range(lo, lo + NQ_SC_CHUNK_BYTES);
        }
        g_sc.align = vka_buf_align();
        if (g_sc.align < 256) g_sc.align = 256;
        atomic_store_explicit(&g_sc.inited, ok ? 1 : -1, memory_order_release);
        if (ok) LOG("submit copy (DM_NVN_SUBMIT_COPY): %d x %u MiB shadow ring mapped (align %llu B)", NQ_SC_CHUNKS, NQ_SC_CHUNK_BYTES >> 20, (unsigned long long)g_sc.align);
        else LOG("[RED] submit copy (DM_NVN_SUBMIT_COPY): failed to map shadow ring, staying on S1 write barrier");
        st = ok ? 1 : -1;
    }
    pthread_mutex_unlock(&g_sc_init_mu);
    return st > 0;
}
static int nq_sc_seq_done(uint64_t seq) {
    if (!seq) return 1;
    uint64_t f = nq_seq_fence(seq);
    if (f == NVN_FENCE_PENDING) return 0;
    return !f || vka_done() >= f;
}
static uint64_t nq_sc_alloc(uint64_t len, unsigned *used_mask) {   // under g_sub_mu
    if (atomic_load_explicit(&g_sc.inited, memory_order_acquire) <= 0 || !len || len > NQ_SC_CHUNK_BYTES) return 0;
    uint64_t a = g_sc.align - 1;
    uint32_t off = (uint32_t)(((uint64_t)g_sc.pos + a) & ~a);
    if ((uint64_t)off + len > NQ_SC_CHUNK_BYTES) {
        int picked = -1;
        for (uint32_t step = 1; step <= NQ_SC_CHUNKS; step++) {
            uint32_t c = (g_sc.cur + step) & (NQ_SC_CHUNKS - 1);
            if ((*used_mask & (1u << c)) == 0 && nq_sc_seq_done(g_sc.chunk_seq[c])) { picked = (int)c; break; }
        }
        if (picked < 0) { g_sc.ring_full++; return 0; }
        g_sc.cur = (uint32_t)picked; g_sc.pos = 0; off = 0;
    }
    g_sc.pos = off + (uint32_t)len;
    *used_mask |= 1u << g_sc.cur;
    return (uint64_t)(uintptr_t)(g_sc.ptr[g_sc.cur] + off);
}
static void nq_s2_log(void) {   // under g_sub_mu
    uint64_t now = now_ns(), fr = dm_nvn_frame_count();
    if (!g_sc.t0) { g_sc.t0 = now; g_sc.f0 = fr; return; }
    if (now - g_sc.t0 < 10000000000ull || fr <= g_sc.f0) return;
    double nf = (double)(fr - g_sc.f0);
    LOG("submit copy (DM_NVN_SUBMIT_COPY, %.0f frames): %.1f copies (%.1f KB/frame), %.1f dedup, %.1f prepends, %.2f ms/frame; skipped: wr-conflict %.1f, ring-full %.1f, invalid %.1f",
        nf, g_sc.copies / nf, g_sc.bytes / 1024.0 / nf, g_sc.dedup / nf, g_sc.prepends / nf, g_sc.copy_ns / 1e6 / nf,
        g_sc.wr_conf / nf, g_sc.ring_full / nf, g_sc.invalid / nf);
    g_sc.copies = g_sc.bytes = g_sc.dedup = g_sc.prepends = g_sc.wr_conf = g_sc.ring_full = g_sc.invalid = g_sc.copy_ns = 0;
    g_sc.t0 = now; g_sc.f0 = fr;
}
#else
static int nq_sc_ensure_init(void) { return 0; }
static uint64_t nq_sc_alloc(uint64_t len, unsigned *used_mask) { (void)len; (void)used_mask; return 0; }
static int vka_addr_valid(uint64_t addr, uint64_t len) { (void)addr; (void)len; return 0; }
static void nq_s2_log(void) {}
static int vka_prog_rw_ssbo_mask(const prog_t *p, uint16_t rw_mask[8]) { (void)p; (void)rw_mask; return 0; }
#endif
// Thread-local submit-range collector (reused across jobs: zero per-job malloc, generation-stamped hashes: zero memset)
typedef struct { uint64_t addr, len, key; uint32_t refs, patched; int kind, is_write; } nq_sr_span;
typedef struct { nq_node *node; uint32_t off, sp_idx, bind_gen; uint64_t addr, len; uint8_t slot_kind, stage, idx; } nq_sr_patch;
typedef struct { uint64_t addr, len; uint32_t gen; uint8_t slot_kind, stage, idx, was_shadowed; } nq_sr_inh;
enum { NQ_SR_H = 1024, NQ_SR_HM = NQ_SR_H - 1, NQ_WR_H = 512, NQ_WR_HM = NQ_WR_H - 1, NQ_DD_H = 2048, NQ_DD_HM = NQ_DD_H - 1 };
static __thread struct {
    int s0, s1, s2;   // s0: DM_NVN_SUBMIT_READS, s1: DM_NVN_EARLY_READS (0/1/2), s2: DM_NVN_SUBMIT_COPY (0/1/2)
    uint32_t op, size, bind_gen; const uint8_t *payload; nq_node *node; nq_qbinds *qb;
    uint8_t ssbo_rw_unk;
    nq_sr_span *sp; uint32_t nsp, cap;
    nq_sr_patch *pt; uint32_t npt, pcap;
    uint8_t *pre; size_t pre_cap;
    nq_sr_inh inh[272]; uint32_t ninh;
    struct { uint64_t addr, len; uint32_t gen, idx; uint8_t tag; } ht[NQ_SR_H];
    uint32_t hgen;
    struct { uintptr_t blk; uint32_t gen; } wr_ht[NQ_WR_H];
    uint32_t wr_gen; int wr_ovf;
    struct { uint64_t lo, hi; } wr_big[16]; int wr_nbig;
    struct { uint64_t addr, len, shadow; uint32_t gen; } dd_ht[NQ_DD_H];
    uint32_t dd_gen;
    uint64_t hook_ns;
} nq_sr;
static int nq_sc_cap_ok(uint64_t len, int kind) {
    if (!len) return 0;
    if (kind == WBK_VERTEX || kind == WBK_INDEX) return len <= 262144ull;
    if (kind == WBK_STORAGE) return nq_sr.s2 >= 2 && len <= 65536ull;   // skip SSBO at =1: shader RW reflection is only known at replay, copying an RW SSBO would drop GPU writes
    if (kind == WBK_UNIFORM || kind == WBK_INDIRECT || kind == WBK_COPYSRC) return len <= 65536ull;
    return 0;
}
static void nq_sr_wr_note(uint64_t addr, uint64_t len) {
    if (!addr || !len) return;
    uintptr_t b0 = (uintptr_t)addr >> 16, b1 = (uintptr_t)(addr + len - 1) >> 16;
    if (b1 - b0 > 63) {
        uint64_t lo = addr, hi = addr + len;
        if (hi < lo) { nq_sr.wr_ovf = 1; return; }
        for (int i = 0; i < nq_sr.wr_nbig; i++) if (nq_sr.wr_big[i].lo == lo && nq_sr.wr_big[i].hi == hi) return;
        if (nq_sr.wr_nbig < 16) { nq_sr.wr_big[nq_sr.wr_nbig].lo = lo; nq_sr.wr_big[nq_sr.wr_nbig].hi = hi; nq_sr.wr_nbig++; return; }
        nq_sr.wr_ovf = 1;
        return;
    }
    for (uintptr_t b = b0; b <= b1; b++) {
        unsigned h = (unsigned)((b * 0x9e3779b97f4a7c15ull) >> 55) & NQ_WR_HM;
        int placed = 0;
        for (unsigned k = 0; k < 16; k++, h = (h + 1) & NQ_WR_HM) {
            if (nq_sr.wr_ht[h].gen == nq_sr.wr_gen) { if (nq_sr.wr_ht[h].blk == b) { placed = 1; break; } }
            else { nq_sr.wr_ht[h].blk = b; nq_sr.wr_ht[h].gen = nq_sr.wr_gen; placed = 1; break; }
        }
        if (!placed) nq_sr.wr_ovf = 1;
    }
}
static int nq_sr_wr_conflict(uint64_t addr, uint64_t len) {
    if (nq_sr.wr_ovf) return 1;
    uint64_t hi = addr + len;
    if (hi < addr) return 1;
    for (int i = 0; i < nq_sr.wr_nbig; i++)
        if (addr < nq_sr.wr_big[i].hi && hi > nq_sr.wr_big[i].lo) return 1;
    uintptr_t b0 = (uintptr_t)addr >> 16, b1 = (uintptr_t)(addr + len - 1) >> 16;
    for (uintptr_t b = b0; b <= b1; b++) {
        unsigned h = (unsigned)((b * 0x9e3779b97f4a7c15ull) >> 55) & NQ_WR_HM;
        for (unsigned k = 0; k < 16; k++, h = (h + 1) & NQ_WR_HM) {
            if (nq_sr.wr_ht[h].gen != nq_sr.wr_gen) break;
            if (nq_sr.wr_ht[h].blk == b) return 1;
        }
    }
    return 0;
}
static uint64_t nq_sc_copy_cached(uint64_t addr, uint64_t len, unsigned *used_mask) {
    unsigned h = (unsigned)(((addr >> 4) ^ (len << 3)) * 0x9e3779b97f4a7c15ull >> 53) & NQ_DD_HM;
    int slot = -1;
    for (unsigned k = 0; k < 8; k++, h = (h + 1) & NQ_DD_HM) {
        if (nq_sr.dd_ht[h].gen == nq_sr.dd_gen) {
            if (nq_sr.dd_ht[h].addr == addr && nq_sr.dd_ht[h].len == len) {
#ifdef __ANDROID__
                g_sc.dedup++;
#endif
                return nq_sr.dd_ht[h].shadow;
            }
        } else { slot = (int)h; break; }
    }
    if (!vka_addr_valid(addr, len)) {
#ifdef __ANDROID__
        g_sc.invalid++;
#endif
        return 0;
    }
    uint64_t sh = nq_sc_alloc(len, used_mask);
    if (!sh) return 0;
    memcpy((void *)(uintptr_t)sh, (const void *)(uintptr_t)addr, (size_t)len);
#ifdef __ANDROID__
    g_sc.copies++; g_sc.bytes += len;
#endif
    if (slot >= 0) { nq_sr.dd_ht[slot].addr = addr; nq_sr.dd_ht[slot].len = len; nq_sr.dd_ht[slot].shadow = sh; nq_sr.dd_ht[slot].gen = nq_sr.dd_gen; }
    return sh;
}
static uint32_t nq_sr_push(uint64_t addr, uint64_t len, int kind, int is_write, uint64_t key) {
    if (!addr || !len) return UINT32_MAX;
    uint8_t tag = (uint8_t)((is_write ? 0x80 : 0) | (kind & 0x7f));
    unsigned h = (unsigned)(((addr >> 4) ^ (len << 3) ^ tag) * 0x9e3779b97f4a7c15ull >> 54) & NQ_SR_HM;
    for (unsigned k = 0; k < 8; k++, h = (h + 1) & NQ_SR_HM) {
        if (nq_sr.ht[h].gen == nq_sr.hgen) {
            if (nq_sr.ht[h].addr == addr && nq_sr.ht[h].len == len && nq_sr.ht[h].tag == tag) {
                uint32_t idx = nq_sr.ht[h].idx;
                nq_sr.sp[idx].refs++;
                return idx;
            }
        } else {
            uint32_t idx = nq_sr.nsp;
            nq_sr.ht[h].addr = addr; nq_sr.ht[h].len = len; nq_sr.ht[h].tag = tag; nq_sr.ht[h].gen = nq_sr.hgen; nq_sr.ht[h].idx = idx;
            break;
        }
    }
    if (nq_sr.nsp == nq_sr.cap) { nq_sr.cap = nq_sr.cap ? nq_sr.cap * 2 : 256; nq_sr.sp = realloc(nq_sr.sp, (size_t)nq_sr.cap * sizeof *nq_sr.sp); if (!nq_sr.sp) die("submit reads allocation failed"); }
    uint32_t idx = nq_sr.nsp++;
    nq_sr.sp[idx] = (nq_sr_span){ addr, len, key, 1, 0, kind, is_write };
    return idx;
}
static void nq_sr_patch_push(nq_node *node, uint32_t off, uint64_t addr, uint64_t len, uint32_t sp_idx, uint8_t slot_kind, uint8_t stage, uint8_t idx, uint32_t bind_gen) {
    if (nq_sr.npt == nq_sr.pcap) { nq_sr.pcap = nq_sr.pcap ? nq_sr.pcap * 2 : 128; nq_sr.pt = realloc(nq_sr.pt, (size_t)nq_sr.pcap * sizeof *nq_sr.pt); if (!nq_sr.pt) die("submit copy patch allocation failed"); }
    nq_sr.pt[nq_sr.npt++] = (nq_sr_patch){ node, off, sp_idx, bind_gen, addr, len, slot_kind, stage, idx };
}
static void nq_sr_add_write(uint64_t addr, uint64_t len, uint64_t key) {
    if (nq_sr.s2 || (nq_sr.qb && nq_sr.qb->any_shadowed)) nq_sr_wr_note(addr, len);
    (void)nq_sr_push(addr, len, WBK_UNKNOWN, 1, key);
}
static void nq_sr_begin_job(nq_qbinds *qb) {   // under g_sub_mu, at start of submit and after each nq_cut()
    nq_sr.nsp = 0; nq_sr.npt = 0; nq_sr.ninh = 0; nq_sr.wr_ovf = 0; nq_sr.wr_nbig = 0; nq_sr.node = NULL;
    if (++nq_sr.hgen == 0) { memset(nq_sr.ht, 0, sizeof nq_sr.ht); nq_sr.hgen = 1; }
    if (++nq_sr.wr_gen == 0) { memset(nq_sr.wr_ht, 0, sizeof nq_sr.wr_ht); nq_sr.wr_gen = 1; }
    if (qb && nq_sr.s2 < 2) qb->prog_rw_unk = 0xffu;   // invalidate cached reflection while =2 is off
    nq_sr.ssbo_rw_unk = qb ? 0 : 1;
    if (qb && nq_sr.s2 >= 2) {
        for (int s = 0; s < 8; s++) for (int i = 0; i < 16; i++) {
            if (!qb->ssbo[s][i].addr || !qb->ssbo[s][i].len) continue;
            if (qb->prog_rw_unk & (1u << s)) nq_sr.ssbo_rw_unk = 1;
            else if (qb->prog_rw[s] & (1u << i)) nq_sr_add_write(qb->ssbo[s][i].addr, qb->ssbo[s][i].len, 0xC0B9000000000000ull);
        }
    }
    if (qb && (nq_sr.s2 || qb->any_shadowed)) {
        for (int s = 0; s < 8; s++) for (int i = 0; i < 16; i++) {
            const nq_rng *r = &qb->ubo[s][i];
            if (r->addr && r->len) nq_sr.inh[nq_sr.ninh++] = (nq_sr_inh){ r->addr, r->len, r->gen, 1, (uint8_t)s, (uint8_t)i, r->shadowed };
            r = &qb->ssbo[s][i];
            if (r->addr && r->len) nq_sr.inh[nq_sr.ninh++] = (nq_sr_inh){ r->addr, r->len, r->gen, 2, (uint8_t)s, (uint8_t)i, r->shadowed };
        }
        for (int i = 0; i < 16; i++) {
            const nq_rng *r = &qb->vbuf[i];
            if (r->addr && r->len) nq_sr.inh[nq_sr.ninh++] = (nq_sr_inh){ r->addr, r->len, r->gen, 3, 0, (uint8_t)i, r->shadowed };
        }
    }
}
static nq_rng *nq_qb_slot(nq_qbinds *qb, uint8_t slot_kind, uint8_t stage, uint8_t idx) {
    if (!qb) return NULL;
    if (slot_kind == 1 && stage < 8 && idx < 16) return &qb->ubo[stage][idx];
    if (slot_kind == 2 && stage < 8 && idx < 16) return &qb->ssbo[stage][idx];
    if (slot_kind == 3 && idx < 16) return &qb->vbuf[idx];
    return NULL;
}
static size_t nq_emit_bind(uint8_t *dst, uint8_t slot_kind, uint8_t stage, uint8_t idx, uint64_t addr, uint64_t len) {
    if (slot_kind == 1 || slot_kind == 2) {
        op_hdr h = { slot_kind == 1 ? OP_BIND_UBO : OP_BIND_SSBO, 8 + (uint32_t)sizeof(p_bind_buf) };
        p_bind_buf b = { (int32_t)stage, (int32_t)idx, addr, len };
        memcpy(dst, &h, 8); memcpy(dst + 8, &b, sizeof b);
        return h.size;
    }
    if (slot_kind == 3) {
        if (len <= UINT32_MAX) {
            op_hdr h = { OP_BIND_VBUF1, 8 + (uint32_t)sizeof(p_bind_vbuf1) };
            p_bind_vbuf1 b = { (uint32_t)idx, (uint32_t)len, addr };
            memcpy(dst, &h, 8); memcpy(dst + 8, &b, sizeof b);
            return h.size;
        }
        op_hdr h = { OP_BIND_VBUF, 8 + (uint32_t)sizeof(p_bind_vbuf) };
        p_bind_vbuf b; memset(&b, 0, sizeof b); b.first = (int32_t)idx; b.n = 1; b.r[0] = (NVNbufferRange){ addr, len };
        memcpy(dst, &h, 8); memcpy(dst + 8, &b, sizeof b);
        return h.size;
    }
    return 0;
}
// S0 periodic diagnostics (under g_sub_mu, logged every ~10 s)
static struct {
    uint64_t t0, f0, hook_ns, ranges[WBK_N], bytes[WBK_N], gt64k[WBK_N], max_b[WBK_N], wr_ranges, wr_bytes, blks_total, blks_unseen;
} nq_s0;
static void nq_s0_log(void) {
    uint64_t now = now_ns(), fr = dm_nvn_frame_count();
    if (!nq_s0.t0) { nq_s0.t0 = now; nq_s0.f0 = fr; return; }
    if (now - nq_s0.t0 < 10000000000ull || fr <= nq_s0.f0) return;
    double nf = (double)(fr - nq_s0.f0);
    static const char *const kn[WBK_N] = {"other", "ubo", "ssbo", "vbuf", "idx", "ind", "copy", "tbuf"};
    char b[1024]; size_t o = 0; double tot_r = 0, tot_kb = 0;
    for (int k = 0; k < WBK_N; k++) { tot_r += (double)nq_s0.ranges[k] / nf; tot_kb += (double)nq_s0.bytes[k] / 1024.0 / nf; }
    o += (size_t)snprintf(b + o, sizeof b - o, "submit reads (DM_NVN_SUBMIT_READS, %.0f frames): %.0f ranges %.1f KB/frame (writes %.0f, %.1f KB); hook %.2f ms/frame; gap blocks %.0f/%.0f never in replay; sub0/pending faults %llu; by kind:",
        nf, tot_r, tot_kb, nq_s0.wr_ranges / nf, nq_s0.wr_bytes / 1024.0 / nf, nq_s0.hook_ns / 1e6 / nf,
        nq_s0.blks_unseen / nf, nq_s0.blks_total / nf, (unsigned long long)nvn_dirty_wb_sub0_faults_take());
    for (int k = 0; k < WBK_N && o < sizeof b - 80; k++) {
        if (!nq_s0.ranges[k]) continue;
        o += (size_t)snprintf(b + o, sizeof b - o, " %s %.0f/%.1fKB(>64K:%llu,max:%lluKB);", kn[k], nq_s0.ranges[k] / nf, nq_s0.bytes[k] / 1024.0 / nf,
            (unsigned long long)nq_s0.gt64k[k], (unsigned long long)(nq_s0.max_b[k] >> 10));
    }
    LOG("%s", b);
    memset(&nq_s0, 0, sizeof nq_s0); nq_s0.t0 = now; nq_s0.f0 = fr;
}
static int nq_snapshot_address(void *ctx,uint64_t *field,uint64_t len,int writable) {
    (void)ctx;
    if (!(nq_sr.s0 | nq_sr.s1 | nq_sr.s2) && !(nq_sr.qb && nq_sr.qb->any_shadowed)) return 1;
    uint64_t addr = *field;
    uint32_t op = nq_sr.op; const uint8_t *pl = nq_sr.payload;
    int kind = WBK_UNKNOWN, is_write = 0, patchable = 0; uint64_t key = 0;
    uint8_t slot_kind = 0, slot_stage = 0, slot_idx = 0; uint32_t bgen = 0;
    switch (op) {
        case OP_BIND_UBO: case OP_BIND_UBO_SMALL: {
            kind = WBK_UNIFORM; patchable = 1;
            p_bind_buf tmp; const p_bind_buf *b = bind_buf_rec(op, pl, &tmp);
            if (nq_sr.qb && (unsigned)b->stage < 8 && (unsigned)b->index < 16) {
                bgen = ++nq_sr.bind_gen; slot_kind = 1; slot_stage = (uint8_t)b->stage; slot_idx = (uint8_t)b->index;
                nq_sr.qb->ubo[b->stage][b->index] = addr && len ? (nq_rng){ addr, len, bgen, 0 } : (nq_rng){ 0, 0, bgen, 0 };
            }
            break;
        }
        case OP_BIND_SSBO: {
            kind = WBK_STORAGE; patchable = 1;   // conservative read superset at submit; shader RW reflection decides gwo at replay
            const p_bind_buf *b = (const p_bind_buf *)pl;
            if (nq_sr.qb && (unsigned)b->stage < 8 && (unsigned)b->index < 16) {
                bgen = ++nq_sr.bind_gen; slot_kind = 2; slot_stage = (uint8_t)b->stage; slot_idx = (uint8_t)b->index;
                nq_sr.qb->ssbo[b->stage][b->index] = addr && len ? (nq_rng){ addr, len, bgen, 0 } : (nq_rng){ 0, 0, bgen, 0 };
                if (nq_sr.s2 >= 2 && addr && len) {
                    if (nq_sr.qb->prog_rw_unk & (1u << b->stage)) nq_sr.ssbo_rw_unk = 1;
                    else if (nq_sr.qb->prog_rw[b->stage] & (1u << b->index)) nq_sr_add_write(addr, len, 0xC0B9000000000000ull);
                }
            }
            break;
        }
        case OP_BIND_VBUF: {
            kind = WBK_VERTEX; patchable = 1;
            const p_bind_vbuf *b = (const p_bind_vbuf *)pl;
            size_t off = (const uint8_t *)field - pl;
            if (nq_sr.qb && off >= offsetof(p_bind_vbuf, r)) {
                int slot = b->first + (int)((off - offsetof(p_bind_vbuf, r)) / 16);
                if ((unsigned)slot < 16) {
                    bgen = ++nq_sr.bind_gen; slot_kind = 3; slot_idx = (uint8_t)slot;
                    nq_sr.qb->vbuf[slot] = addr && len ? (nq_rng){ addr, len, bgen, 0 } : (nq_rng){ 0, 0, bgen, 0 };
                }
            }
            break;
        }
        case OP_BIND_VBUF1: {
            kind = WBK_VERTEX; patchable = 1;
            const p_bind_vbuf1 *b = (const p_bind_vbuf1 *)pl;
            if (nq_sr.qb && b->index < 16) {
                bgen = ++nq_sr.bind_gen; slot_kind = 3; slot_idx = (uint8_t)b->index;
                nq_sr.qb->vbuf[b->index] = addr && len ? (nq_rng){ addr, len, bgen, 0 } : (nq_rng){ 0, 0, bgen, 0 };
            }
            break;
        }
        default: if (!addr) return 1; break;
    }
    if (!addr) return 1;
    switch (op) {
        case OP_BIND_UBO: case OP_BIND_UBO_SMALL: case OP_BIND_SSBO: case OP_BIND_VBUF: case OP_BIND_VBUF1: break;
        case OP_DRAW_IDX: {
            size_t off = (const uint8_t *)field - pl;
            p_draw_idx tmp; const p_draw_idx *d = draw_idx_rec(pl, nq_sr.size, &tmp);
            if (off == offsetof(p_draw_idx, ibuf)) {
                kind = WBK_INDEX;
                uint64_t isz = d->itype == 0 ? 1 : d->itype == 1 ? 2 : 4;
                if (d->ind == 0 && d->count > 0) { len = (uint64_t)d->count * isz; patchable = 1; }
                else len = d->count > 0 ? (uint64_t)d->count * isz : 65536ull;
            } else { kind = WBK_INDIRECT; if (off == offsetof(p_draw_idx, ind) && d->mdi_cnt == 0) patchable = 1; }
            break;
        }
        case OP_MULTI_DRAW: {
            size_t off = (const uint8_t *)field - pl;
            if (off == offsetof(p_multi_draw, ibuf)) { kind = WBK_INDEX; if (!len) len = 65536ull; } else kind = WBK_INDIRECT;
            break;
        }
        case OP_DRAW: {
            kind = WBK_INDIRECT;
            p_draw tmp; const p_draw *d = draw_rec(pl, nq_sr.size, &tmp);
            if ((const uint8_t *)field - pl == (ptrdiff_t)offsetof(p_draw, ind) && d->mdi_cnt == 0) patchable = 1;
            break;
        }
        case OP_DISPATCH: kind = WBK_INDIRECT; patchable = 1; break;
        case OP_RENDER_COND: kind = WBK_INDIRECT; break;
        case OP_COPY_B2B: if (writable) { is_write = 1; key = 0xC0B5000000000000ull; } else { kind = WBK_COPYSRC; patchable = 1; } break;
        case OP_COPY_B2T: case OP_COPY_T2B: {
            const p_copy_b2t *c = (const p_copy_b2t *)pl;
            uint64_t sz = (c->tex && c->tex->L.size && c->tex->L.size <= (16ull << 20)) ? (uint64_t)c->tex->L.size : 65536ull;
            len = sz;
            if (op == OP_COPY_T2B) { is_write = 1; key = 0xC0B4000000000000ull; } else kind = WBK_COPYSRC;
            break;
        }
        case OP_UPDATE_UB: is_write = 1; key = 0xC0B7000000000000ull; break;
        case OP_CLEAR_BUF: is_write = 1; key = 0xC0B6000000000000ull; break;
        case OP_TF_BIND: case OP_TF_STATE: case OP_REPORT_COUNTER: is_write = 1; key = 0xC0B8000000000000ull; break;
        case OP_SIGNAL_EVENT: case OP_WAIT_EVENT: return 1;   // CPU polls event words; do not trap them as PG_GW
        default: if (writable) { is_write = 1; key = 0xC0B8000000000000ull; } break;
    }
    if (!len) return 1;
    if (is_write && (nq_sr.s2 || (nq_sr.qb && nq_sr.qb->any_shadowed))) nq_sr_wr_note(addr, len);
    uint32_t sp_idx = nq_sr_push(addr, len, kind, is_write, key);
    if (nq_sr.s2 && !is_write && patchable && sp_idx != UINT32_MAX && nq_sr.node && nq_sc_cap_ok(len, kind) && nvn_dirty_wb_submit_copy_ok((const void *)(uintptr_t)addr, (size_t)len, kind == WBK_STORAGE)) {
        uint32_t foff = (uint32_t)((const uint8_t *)field - nq_sr.node->bytes);
        nq_sr_patch_push(nq_sr.node, foff, addr, len, sp_idx, slot_kind, slot_stage, slot_idx, bgen);
    }
    return 1;
}
static int nq_snapshot_object(void *ctx,int kind,uint64_t *field,uint8_t *payload,uint32_t size) {
    (void)payload;(void)size; nq_job *j=ctx; if(!*field || (kind!=CAP_K_PROG && kind!=CAP_K_TEX)) return 1;
    uint64_t key[2]={*field,(unsigned)kind}; nq_owned *o=nvn_hm_get(&j->objects,key);
    if(!o) {
        size_t bytes=kind==CAP_K_PROG?sizeof(prog_t):sizeof(tex_t); o=calloc(1,sizeof *o+bytes); if(!o) die("queue descriptor allocation failed");
        o->kind=kind; o->next=j->owned; j->owned=o;
        if(kind==CAP_K_PROG) mtl_prog_snapshot((prog_t *)o->data,(const prog_t *)(uintptr_t)*field);
        else { memcpy(o->data,(const void *)(uintptr_t)*field,bytes); mtl_tex_pin(((tex_t *)o->data)->serial); }
        nvn_hm_put(&j->objects,key,o);
    }
    if (nq_sr.s2 >= 2 && kind == CAP_K_PROG && nq_sr.op == OP_BIND_PROGRAM && nq_sr.qb) {
        if (size < sizeof(p_bind_program)) {
            nq_sr.qb->prog_rw_unk = 0xffu;
            nq_sr.ssbo_rw_unk = 1;
        } else {
            const p_bind_program *bp = (const p_bind_program *)payload;
            uint8_t smask = (uint8_t)(bp->stages & 0xff);
            uint16_t rw[8];
            if (vka_prog_rw_ssbo_mask((const prog_t *)o->data, rw)) {
                for (int s = 0; s < 8; s++) {
                    if (!(smask & (1u << s))) continue;
                    nq_sr.qb->prog_rw[s] = rw[s];
                    nq_sr.qb->prog_rw_unk &= (uint8_t)~(1u << s);
                    for (int i = 0; i < 16; i++)
                        if ((rw[s] & (1u << i)) && nq_sr.qb->ssbo[s][i].addr && nq_sr.qb->ssbo[s][i].len)
                            nq_sr_add_write(nq_sr.qb->ssbo[s][i].addr, nq_sr.qb->ssbo[s][i].len, 0xC0B9000000000000ull);
                }
            } else {
                nq_sr.qb->prog_rw_unk |= smask;
                nq_sr.ssbo_rw_unk = 1;
            }
        }
    }
    if ((nq_sr.s0 | nq_sr.s1 | nq_sr.s2) && kind == CAP_K_TEX && nq_sr.op == OP_SET_RT) {
        const tex_t *t = (const tex_t *)o->data;
        if (t->mem && (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) && t->L.size) {
            nq_sr_add_write((uint64_t)(uintptr_t)t->mem, (uint64_t)t->L.size, 0xC0B4000000000000ull | t->serial);
            j->has_linear_rt = 1;
        }
    }
    *field=(uintptr_t)o->data;return 1;
}
static void nq_sr_finish_job(nq_job *j) {   // under g_sub_mu, right after nq_end(j) and before unlocking g_sub_mu
    int need_s2 = nq_sr.s2 || (nq_sr.qb && nq_sr.qb->any_shadowed);
    if (!(nq_sr.s0 | nq_sr.s1 | need_s2)) return;
    unsigned used_chunks = 0;
    if (need_s2) {
        uint64_t sc_t0 = nq_sr.s2 ? now_ns() : 0;
        if (++nq_sr.dd_gen == 0) { memset(nq_sr.dd_ht, 0, sizeof nq_sr.dd_ht); nq_sr.dd_gen = 1; }
        nq_node *first_cmd = NULL;
        for (nq_node *nd = j->first; nd; nd = nd->next) if (nd->kind == NQ_COMMANDS && nd->length) { first_cmd = nd; break; }
        // Pass 2a: patch eligible hot/non-gwo/no-same-job-write read fields in place inside this job's command nodes
        for (uint32_t i = 0; i < nq_sr.npt; i++) {
            const nq_sr_patch *p = &nq_sr.pt[i];
            if (p->slot_kind == 2 && nq_sr.ssbo_rw_unk) continue;
            if (nq_sr_wr_conflict(p->addr, p->len)) {
#ifdef __ANDROID__
                g_sc.wr_conf++;
#endif
                continue;
            }
            uint64_t sh = nq_sc_copy_cached(p->addr, p->len, &used_chunks);
            if (!sh) continue;
            memcpy(p->node->bytes + p->off, &sh, 8);
            nq_sr.sp[p->sp_idx].patched++;
            nq_rng *sl = nq_qb_slot(nq_sr.qb, p->slot_kind, p->stage, p->idx);
            if (sl && sl->gen == p->bind_gen) { sl->shadowed = 1; nq_sr.qb->any_shadowed = 1; }
        }
        // Pass 2b: carry persistent bindings across submissions / nq_cut() (refresh shadow copies or restore original guest addr)
        if (first_cmd && nq_sr.ninh) {
            size_t max_rec = 8 + sizeof(p_bind_vbuf), need = (size_t)nq_sr.ninh * max_rec;
            if (nq_sr.pre_cap < need) { nq_sr.pre = realloc(nq_sr.pre, need); if (!nq_sr.pre) die("submit copy prepend allocation failed"); nq_sr.pre_cap = need; }
            uint8_t *pre = nq_sr.pre; size_t pre_len = 0;
            for (uint32_t i = 0; i < nq_sr.ninh; i++) {
                const nq_sr_inh *ih = &nq_sr.inh[i];
                nq_rng *sl = nq_qb_slot(nq_sr.qb, ih->slot_kind, ih->stage, ih->idx);
                int unchanged = sl && sl->gen == ih->gen;
                int kd = ih->slot_kind == 1 ? WBK_UNIFORM : ih->slot_kind == 2 ? WBK_STORAGE : WBK_VERTEX;
                int ssbo_ok = kd != WBK_STORAGE || (nq_sr.s2 >= 2 && !nq_sr.ssbo_rw_unk);
                int shadowed = 0;
                if (nq_sr.s2 && ssbo_ok && ih->addr && ih->len && nq_sc_cap_ok(ih->len, kd) && nvn_dirty_wb_submit_copy_ok((const void *)(uintptr_t)ih->addr, (size_t)ih->len, kd == WBK_STORAGE)) {
                    if (nq_sr_wr_conflict(ih->addr, ih->len)) {
#ifdef __ANDROID__
                        g_sc.wr_conf++;
#endif
                    } else {
                        uint64_t sh = nq_sc_copy_cached(ih->addr, ih->len, &used_chunks);
                        if (sh) {
                            pre_len += nq_emit_bind(pre + pre_len, ih->slot_kind, ih->stage, ih->idx, sh, ih->len);
                            shadowed = 1;
                            if (unchanged) { sl->shadowed = 1; nq_sr.qb->any_shadowed = 1; }
#ifdef __ANDROID__
                            g_sc.prepends++;
#endif
                        }
                    }
                }
                if (!shadowed) {
                    if (ih->was_shadowed) {
                        pre_len += nq_emit_bind(pre + pre_len, ih->slot_kind, ih->stage, ih->idx, ih->addr, ih->len);
                        if (unchanged) sl->shadowed = 0;
                    }
                    if (ih->addr && ih->len) (void)nq_sr_push(ih->addr, ih->len, kd, 0, 0);
                }
            }
            if (pre_len) {
                if (first_cmd->length + pre_len > first_cmd->capacity) {
                    size_t want = first_cmd->length + pre_len;
                    first_cmd->capacity = ((want > 2 * first_cmd->capacity ? want : 2 * first_cmd->capacity) + 4095) & ~(size_t)4095;
                    first_cmd->bytes = realloc(first_cmd->bytes, first_cmd->capacity);
                    if (!first_cmd->bytes) die("queue prepend allocation failed");
                }
                memmove(first_cmd->bytes + pre_len, first_cmd->bytes, first_cmd->length);
                memcpy(first_cmd->bytes, pre, pre_len);
                first_cmd->length += pre_len;
            }
            if (!nq_sr.s2 && nq_sr.qb) {
                uint8_t any = 0;
                for (int s = 0; s < 8; s++) for (int i = 0; i < 16; i++) any |= nq_sr.qb->ubo[s][i].shadowed | nq_sr.qb->ssbo[s][i].shadowed;
                for (int i = 0; i < 16; i++) any |= nq_sr.qb->vbuf[i].shadowed;
                nq_sr.qb->any_shadowed = any;
            }
        } else if (!first_cmd && nq_sr.qb) {
            for (int s = 0; s < 8; s++) for (int i = 0; i < 16; i++) {
                if (nq_sr.qb->ubo[s][i].addr && nq_sr.qb->ubo[s][i].len) (void)nq_sr_push(nq_sr.qb->ubo[s][i].addr, nq_sr.qb->ubo[s][i].len, WBK_UNIFORM, 0, 0);
                if (nq_sr.qb->ssbo[s][i].addr && nq_sr.qb->ssbo[s][i].len) (void)nq_sr_push(nq_sr.qb->ssbo[s][i].addr, nq_sr.qb->ssbo[s][i].len, WBK_STORAGE, 0, 0);
            }
            for (int i = 0; i < 16; i++) if (nq_sr.qb->vbuf[i].addr && nq_sr.qb->vbuf[i].len) (void)nq_sr_push(nq_sr.qb->vbuf[i].addr, nq_sr.qb->vbuf[i].len, WBK_VERTEX, 0, 0);
        }
#ifdef __ANDROID__
        if (nq_sr.s2) { g_sc.copy_ns += now_ns() - sc_t0; nq_s2_log(); }
#else
        (void)sc_t0;
#endif
    } else if (nq_sr.qb) {   // S0/S1 without S2: persistent bindings from earlier submissions remain live on this queue
        for (int s = 0; s < 8; s++) for (int i = 0; i < 16; i++) {
            if (nq_sr.qb->ubo[s][i].addr && nq_sr.qb->ubo[s][i].len) (void)nq_sr_push(nq_sr.qb->ubo[s][i].addr, nq_sr.qb->ubo[s][i].len, WBK_UNIFORM, 0, 0);
            if (nq_sr.qb->ssbo[s][i].addr && nq_sr.qb->ssbo[s][i].len) (void)nq_sr_push(nq_sr.qb->ssbo[s][i].addr, nq_sr.qb->ssbo[s][i].len, WBK_STORAGE, 0, 0);
        }
        for (int i = 0; i < 16; i++) if (nq_sr.qb->vbuf[i].addr && nq_sr.qb->vbuf[i].len) (void)nq_sr_push(nq_sr.qb->vbuf[i].addr, nq_sr.qb->vbuf[i].len, WBK_VERTEX, 0, 0);
    }
    if (nq_sr.s0) {
        nq_s0.hook_ns += nq_sr.hook_ns; nq_sr.hook_ns = 0;
        for (uint32_t i = 0; i < nq_sr.nsp; i++) {
            const nq_sr_span *sp = &nq_sr.sp[i];
            if (sp->is_write) { nq_s0.wr_ranges++; nq_s0.wr_bytes += sp->len; continue; }
            int k = (unsigned)sp->kind < WBK_N ? sp->kind : WBK_UNKNOWN;
            nq_s0.ranges[k]++; nq_s0.bytes[k] += sp->len;
            if (sp->len > 65536ull) nq_s0.gt64k[k]++;
            if (sp->len > nq_s0.max_b[k]) nq_s0.max_b[k] = sp->len;
            uintptr_t b0 = (uintptr_t)sp->addr >> 16, b1 = (uintptr_t)(sp->addr + sp->len - 1) >> 16;
            if (b1 - b0 > 63) b1 = b0 + 63;
            for (uintptr_t b = b0; b <= b1; b++) { nq_s0.blks_total++; if (!nvn_dirty_wb_block_seen_replay(b << 16)) nq_s0.blks_unseen++; }
        }
        nq_s0_log();
    }
    if ((nq_sr.s1 || nq_sr.s2 || used_chunks) && j->first) {
        int need_seq = used_chunks != 0;
        if (!need_seq && nq_sr.s1) for (uint32_t i = 0; i < nq_sr.nsp; i++) if (nq_sr.sp[i].is_write || nq_sr.sp[i].patched < nq_sr.sp[i].refs) { need_seq = 1; break; }
        if (need_seq) {
            j->early_seq = nq_seq_alloc();
#ifdef __ANDROID__
            for (int c = 0; c < NQ_SC_CHUNKS; c++) if (used_chunks & (1u << c)) g_sc.chunk_seq[c] = j->early_seq;
#endif
            if (j->has_linear_rt) nq_lrt_note(j->frame, j->early_seq);
            if (nq_sr.s1) {
                for (uint32_t i = 0; i < nq_sr.nsp; i++) {
                    const nq_sr_span *sp = &nq_sr.sp[i];
                    if (sp->is_write) nvn_dirty_wb_gpuwrite_early((const void *)(uintptr_t)sp->addr, (size_t)sp->len, j->early_seq, sp->key);
                    else if (sp->patched < sp->refs) nvn_dirty_wb_read_early((const void *)(uintptr_t)sp->addr, (size_t)sp->len, j->early_seq, sp->kind);
                }
            }
        }
    }
    if (nq_sr.s1 < 2) { nq_sr.nsp = 0; nq_sr.npt = 0; nq_sr.ninh = 0; }
}
static void nq_sr_protect_after_unlock(void) {   // DM_NVN_EARLY_READS=2: outside g_sub_mu to keep g_slot_mu leaf-locked
    if (nq_sr.s1 < 2) return;
    for (uint32_t i = 0; i < nq_sr.nsp; i++) {
        const nq_sr_span *sp = &nq_sr.sp[i];
        if (!sp->is_write && sp->patched == sp->refs && sp->refs > 0) continue;   // shadowed: no guest read in place
        nvn_dirty_wb_protect_range((const void *)(uintptr_t)sp->addr, (size_t)sp->len, sp->is_write);
    }
    nq_sr.nsp = 0; nq_sr.npt = 0; nq_sr.ninh = 0;
}
static const cap_ops nq_snapshot_ops={nq_snapshot_address,nq_snapshot_object};
typedef struct nq_queue {
    struct nq_queue *next; uint64_t serial, physical, present; int origin;
    nq_job *first, *last; nq_receipt *tail;
} nq_queue;
static pthread_mutex_t nq_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t nq_cv = PTHREAD_COND_INITIALIZER;
static pthread_once_t nq_once = PTHREAD_ONCE_INIT;
static nq_queue *nq_queues;
// The last GPU write of each event word not yet landed: its submission's fence, and for a WRITE signal the value it leaves (exact). A wait the queued value satisfies needs no
// completion: its continuation is encoded after the writer's on the one ordered Metal queue, as the next submission of one NVN queue is, and memory the writer's completion lands
// on the CPU (reports, render-target readbacks) is that same in-flight case. An ADD's result depends on the writes landing before it, so such a wait still waits for them
typedef struct nq_event_write { struct nq_event_write *next; volatile uint32_t *word; uint64_t fence; uint32_t value; int exact; } nq_event_write;
static nq_event_write *nq_event_writes;
static uint64_t nq_event_pending(volatile uint32_t *word) { for(nq_event_write *w=nq_event_writes;w;w=w->next) if(w->word==word) return w->fence; return 0; }
static nq_event_write *nq_event_write_of(volatile uint32_t *word) { nq_event_write *w=nq_event_writes; while(w && w->word!=word) w=w->next; return w; }
static void nq_event_issued(volatile uint32_t *word,uint64_t fence,unsigned mode,uint32_t value) {
    nq_event_write *w=nq_event_write_of(word);
    if(!w) { w=calloc(1,sizeof *w); if(!w) die("event ordering allocation failed"); w->word=word; w->next=nq_event_writes; nq_event_writes=w; }
    w->fence=fence; w->value=value; w->exact=mode==0;
}

static nq_receipt *nq_new(void) { nq_receipt *r=calloc(1,sizeof *r); if(!r) die("queue receipt allocation failed"); r->refs=1; r->frame=dm_nvn_frame_count(); return r; }
static void nq_put(nq_receipt *r) { if(r && !--r->refs) free(r); }
static void nq_set_sync(sync_t *s,nq_receipt *r) { if(s->fenced==3) nq_put((nq_receipt *)(uintptr_t)s->fence); r->refs++; s->fence=(uintptr_t)r; s->fenced=3; }
static int nq_bypass_on(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("DM_NQ_BYPASS");
        v = e && *e ? atoi(e) != 0 : 0;
    }
    return v;
}
void nvn_sync_release(sync_t *s) { if(nq_bypass_on() && s->fenced!=3) { s->fenced=0; s->fence=0; return; } pthread_mutex_lock(&nq_mu); if(s->fenced==3) nq_put((nq_receipt *)(uintptr_t)s->fence); s->fenced=0; s->fence=0; pthread_mutex_unlock(&nq_mu); }
static nq_queue *nq_get(queue_t *q) {
    nq_queue *p=nq_queues; while(p && p->serial!=q->serial) p=p->next;
    if(!p) { p=calloc(1,sizeof *p); if(!p) die("queue state allocation failed"); p->serial=q->serial; p->origin=q->origin_ll; p->next=nq_queues; nq_queues=p; }
    return p;
}
static void nq_publish(nq_receipt *r,uint64_t fence) { r->fence=fence; r->published=1; pthread_cond_broadcast(&nq_cv); }
static int nq_predicate(uint32_t current,unsigned mode,uint32_t target) { return mode==0 ? current==target : (uint32_t)(current-target)<0x80000000u; }
static int nq_sync_encoded(const sync_t *s,uint64_t *fence) {
    if(s->fenced==3) { nq_receipt *r=(nq_receipt *)(uintptr_t)s->fence; if(!r->published) return 0; *fence=r->fence; return 1; }
    if(!s->fenced) return 0; *fence=s->fence; return 1;
}
void nvn_queue_gpu_progress(void) {
    pthread_mutex_lock(&nq_mu); uint64_t done=mtl_completed_fence(); nq_event_write **p=&nq_event_writes;
    while(*p) { nq_event_write *w=*p; if(w->fence<=done) { *p=w->next; free(w); } else p=&w->next; }
    pthread_cond_broadcast(&nq_cv); pthread_mutex_unlock(&nq_mu);
}
static void nq_event_publish(volatile uint32_t *word,unsigned mode,uint32_t value,uint64_t gpu_fence) {
    pthread_mutex_lock(&nq_mu);
    if(mode==1) atomic_fetch_add_explicit((_Atomic uint32_t *)word,value,memory_order_release);
    else atomic_store_explicit((_Atomic uint32_t *)word,value,memory_order_release);
    atomic_thread_fence(memory_order_seq_cst);
    // Latch waits already reached: a subsequent signal must not erase a release.
    for(nq_queue *q=nq_queues;q;q=q->next) if(q->first && q->first->first) {
        nq_node *n=q->first->first;
        if(n->kind==NQ_EVENT && n->waiting && n->event==word && (gpu_fence ? gpu_fence>=n->event_predecessor : nq_event_pending(word)<=mtl_completed_fence()) && nq_predicate(atomic_load_explicit((_Atomic uint32_t *)word,memory_order_acquire),n->mode,n->value)) { n->event=NULL; n->wait_fence=gpu_fence; }
    }
    pthread_cond_broadcast(&nq_cv); pthread_mutex_unlock(&nq_mu);
}
void nvn_event_publish(volatile uint32_t *word,unsigned mode,uint32_t value) {
    if(nq_bypass_on()) {
        if(word) { if(mode==1) __atomic_fetch_add(word,value,__ATOMIC_SEQ_CST); else __atomic_store_n(word,value,__ATOMIC_SEQ_CST); }
        mtl_event_cpu_signal();
        return;
    }
    nq_event_publish(word,mode,value,0);
}
void nvn_event_publish_gpu(volatile uint32_t *word,unsigned mode,uint32_t value,uint64_t fence) { nq_event_publish(word,mode,value,fence); }
static void nq_snapshot_sync(nq_node *n,const sync_t *s) {
    n->wait_kind=s->fenced; n->wait_fence=s->fence;
    if(s->fenced==3) { n->receipt=(nq_receipt *)(uintptr_t)s->fence; n->receipt->refs++; }
}
static uint64_t nq_thread_cpu_ns(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }   // portable clock_gettime_nsec_np
typedef struct { uint64_t wall, cpu, instr, cycles, sys; } nq_cost;
static nq_cost nq_cost_begin(void) {
    nq_cost c={.wall=now_ns(),.cpu=nq_thread_cpu_ns(),.sys=thr_sys_ns()};
    thr_counts(&c.instr,&c.cycles); return c;
}
static void nq_cost_end(nq_cost c) {
    uint64_t dw=now_ns()-c.wall, dc=nq_thread_cpu_ns()-c.cpu, ins, cyc; thr_counts(&ins,&cyc);
    atomic_fetch_add(&g_nvn_ns,dw); atomic_fetch_add(&g_sub_wall_ns,dw); atomic_fetch_add(&g_cum_sub_wall_ns,dw);
    atomic_fetch_add(&g_sub_cpu_ns,dc); atomic_fetch_add(&g_cum_sub_cpu_ns,dc);
    atomic_fetch_add(&g_sub_instr,ins-c.instr); atomic_fetch_add(&g_cum_sub_instr,ins-c.instr);
    atomic_fetch_add(&g_cum_sub_cyc,cyc-c.cycles); atomic_fetch_add(&g_cum_sub_sys_ns,thr_sys_ns()-c.sys);
}
static void *nq_worker(void *unused) {
    (void)unused; plat_thread_set_name("NVN queue replay");
    plat_qos_set_self(PLAT_QOS_USER_INTERACTIVE);
    nvn_dirty_wb_nowait = 1;   // DM_NVN_EARLY_READS: this thread publishes early_seq -> fence, never wait on itself
    uint64_t frame=UINT64_MAX;
    for(;;) {
        pthread_mutex_lock(&nq_mu); nq_queue *q=NULL; nq_node *n=NULL; nq_job *j=NULL;
        for(;;) {
        scan_again:;
            int mapped_event_wait=0;
            for(q=nq_queues;q;q=q->next) {
                j=q->first; if(!j) continue; n=j->first;
                if(!n) { nq_seq_publish(j->early_seq,q->physical); nq_publish(j->receipt,q->physical); q->first=j->next; if(!q->first) q->last=NULL; nq_put(j->receipt);
#ifdef __ANDROID__
                    uint64_t phys=q->physical; pthread_mutex_unlock(&nq_mu); NQ_JOB_FREE(j,phys); pthread_mutex_lock(&nq_mu); goto scan_again; }   // vka_after uses its own g_fmu; avoids blocking on g_sub_mu before publishing the next job's early_seq
#else
                    pthread_mutex_unlock(&nq_mu); pthread_mutex_lock(&g_sub_mu); void *pool=objc_autoreleasePoolPush(); NQ_JOB_FREE(j,q->physical); objc_autoreleasePoolPop(pool); pthread_mutex_unlock(&g_sub_mu); pthread_mutex_lock(&nq_mu); goto scan_again; }
#endif
                if(n->kind==NQ_EVENT && n->event) {
                    uint64_t predecessor=nq_event_pending(n->event);
                    if(!n->waiting) n->event_predecessor=predecessor;
                    // The queued GPU write satisfies the wait: the GPU runs this continuation after it (nq_event_write). Ocarina of Time waits on about 25 events a frame; each wait
                    // for the writer's completion left the GPU idle while the host encoded the next submission, 2 ms of its 14.5 ms frame, which its dynamic resolution read as work
                    nq_event_write *queued=predecessor>mtl_completed_fence() ? nq_event_write_of(n->event) : NULL;
                    // DM_NVN_EVENT_WRITER_FENCE=1 (live, default 0; nxnative 110868ee, PR #3276): the writer's fence goes with the wait (q->physical below), so a fence
                    // right behind it waits for the writer instead of reporting a stale value while the writer still runs on the GPU
                    if(queued && queued->exact && nq_predicate(queued->value,n->mode,n->value)) { const char *wf=getenv("DM_NVN_EVENT_WRITER_FENCE"); if(wf && *wf=='1') n->wait_fence=queued->fence; break; }
                    if(predecessor>mtl_completed_fence() || !nq_predicate(atomic_load_explicit((_Atomic uint32_t *)n->event,memory_order_acquire),n->mode,n->value)) { n->waiting=1; mapped_event_wait=1; continue; }
                }
                if(n->kind==NQ_SYNC) {
                    if(!n->wait_kind || (n->receipt && !n->receipt->published)) continue;
                    // Targets are immutable snapshots. One Metal queue orders an encoded producer before this continuation.
                }
                break;
            }
            if(q) break;
            // NVN events can also be changed by plain stores through mapped pool memory.
            // A bounded notification poll only while such a word is awaited complements API/callback wakes.
            if(mapped_event_wait) { struct timespec tick={0,1000000}; plat_cond_timedwait_rel(&nq_cv,&nq_mu,&tick); }
            else pthread_cond_wait(&nq_cv,&nq_mu);
        }
        j->first=n->next; if(!j->first) j->last=NULL;
        // Round-robin ready queues: a continually fed independent producer cannot starve another queue.
        if(q->next) { nq_queue **link=&nq_queues; while(*link!=q) link=&(*link)->next; *link=q->next; nq_queue *tail=nq_queues; while(tail->next) tail=tail->next; tail->next=q; q->next=NULL; }
        if(n->kind==NQ_SYNC || n->kind==NQ_EVENT) { uint64_t f=n->receipt?n->receipt->fence:n->wait_fence; if(f>q->physical) q->physical=f; }
        if(n->kind==NQ_FENCE) nq_publish(n->receipt,q->physical);
        pthread_mutex_unlock(&nq_mu);
        uint64_t fence=0, present=0;
        if(n->kind==NQ_COMMANDS || n->kind==NQ_PRESENT) {
            dm_host_mutex_lock(&g_sub_mu); void *pool=objc_autoreleasePoolPush();
            dm_host_work++; mtl_prepare(); dm_host_work--;
            gfx_enter(); nq_cost cost=nq_cost_begin();
            if(frame!=j->frame) { frame=j->frame; mtl_set_frame(frame); }
            mtl_queue_activate(q->serial); mtl_set_queue_origin_lower_left(q->origin);
            if(n->kind==NQ_COMMANDS) {
                uint64_t handle=(uintptr_t)n->bytes;
                nvn_cap_submit(1,&handle);
                mtl_sub_begin(); nvn_ft_poll(); mtl_sub_index(&handle,1);
                mtl_exec_rest(NULL,0); mtl_exec(n->bytes); fence=mtl_sub_commit();
            } else {
                nvn_cap_present(&n->texture,n->crop,n->origin_ll); uint64_t pf=0;
                present=nq_present_fenced(&n->texture,n->period,n->crop,n->origin_ll,&pf); mtl_tex_unpin(n->texture.serial); nq_pcap_note(j->frame,pf);
            }
            nq_cost_end(cost); gfx_leave(); objc_autoreleasePoolPop(pool); pthread_mutex_unlock(&g_sub_mu);
        }
        pthread_mutex_lock(&nq_mu); if(n->kind==NQ_PRESENT) { q->present=present; j->receipt->present=present; } if(fence) { q->physical=fence; if(n->event) nq_event_issued(n->event,fence,n->mode,n->value); } if(n->receipt) nq_put(n->receipt); NQ_BYTES_FREE(n->bytes,fence); free(n); pthread_cond_broadcast(&nq_cv); pthread_mutex_unlock(&nq_mu);
    }
    return NULL;
}
static void nq_start(void) { pthread_t t; if(pthread_create(&t,NULL,nq_worker,NULL)) die("NVN queue worker failed"); pthread_detach(t); }
static nq_node *nq_append(nq_job *j,unsigned kind) { nq_node *n=calloc(1,sizeof *n); if(!n) die("queue continuation allocation failed"); n->kind=kind; if(j->last) j->last->next=n; else j->first=n; j->last=n; return n; }
// The buffer at least doubles: growing by 4 KiB re-copied a frame's MBs of commands thousands of times on Android, whose allocator moves every large realloc
// (Donkey Kong Bananza: 37 % of the process's CPU in realloc's memmove / munmap on the game's present thread, ~10 fps at 3,300 draws; simpleperf 2026-11-10)
static void nq_bytes(nq_node *n,const void *bytes,size_t length) { if(n->length+length>n->capacity) { size_t want=n->length+length; n->capacity=((want>2*n->capacity?want:2*n->capacity)+4095)&~(size_t)4095; n->bytes=realloc(n->bytes,n->capacity); if(!n->bytes) die("queue commands allocation failed"); } memcpy(n->bytes+n->length,bytes,length); n->length+=length; }
static void nq_end(nq_job *j) { if(j->last && j->last->kind==NQ_COMMANDS && !j->last->closed) { op_hdr end={OP_END,8}; nq_bytes(j->last,&end,8); j->last->closed=1; } }
// DM_NQ_STAGE=<bytes> (live, default 0; 1 = 4 KiB windows, else the next power of two from 64). DKB with DM_NQ_OPSTAT (2026-11-15): the records' own time 16.4 -> 5.5 ms
// a frame with 4 KiB windows, but each of ~9,600 calls a frame to another place copied a whole page, so the submit got slower (25 -> 38 ms, 13 -> 10 fps); hence smaller windows: the game's command memory sits in its GPU memory pools, which on PowerVR are mapped without
// HOST_CACHED (the guest memory type is 0x7), so every 8-byte header and field read was an uncached load. Donkey Kong Bananza (Unterebene 100, ~29,000 records
// a frame, 2026-11-15, Perfetto sampling on 0x1004): nq_flatten's own loop 54 %, memcpy 17 %, cap_rec_fields 26 % of a ~34 ms submit. The page a record lies in is
// copied once (4 KiB, wide loads) into a cached buffer and read from there; a record that crosses a page is read in place. The copy is dropped at each submit,
// so commands written since the last one are read anew
static __thread struct { uintptr_t page; size_t len; int on; unsigned win; uint8_t buf[4096]; } nq_pg;   // page: the copy's start, len its bytes
static void nq_stage_reset(void) { const char *e=getenv("DM_NQ_STAGE"); int v=e && *e ? atoi(e) : 0; unsigned w=v==1 ? 4096 : 64; while(w<(unsigned)v && w<4096) w<<=1; nq_pg.on=v>0; nq_pg.win=w; nq_pg.page=0; }   // read at each submit: live through ctl.txt; 1 = 4 KiB, n = the next power of two from 64 to 4096
static inline const uint8_t *nq_src(const uint8_t *p,size_t len) {
    if(g_cmdsh_delta) return cmd_sh(p);   // DM_NVN_CMD_SHADOW: the records are in the cached mirror (nvn_cmdshadow.h), no window copy
    if(!nq_pg.on) return p;
    uintptr_t a=(uintptr_t)p;
    if(nq_pg.page && a>=nq_pg.page && a+len<=nq_pg.page+nq_pg.len) return nq_pg.buf+(a-nq_pg.page);
    size_t rest=((a|4095)+1)-a, n=nq_pg.win<len ? len : nq_pg.win; if(n>rest) n=rest;   // from the record on, the window (at least the record), not past its page (mapped as the record is)
    if(len>n) return p;   // a record across its page: read in place
    memcpy(nq_pg.buf,p,n); nq_pg.page=a; nq_pg.len=n;
    return nq_pg.buf;
}
// DM_NQ_OPSTAT=1 (live, read at each submit; diagnostic): the flatten's own time by command kind (copying the record and cap_rec_fields' snapshots), its records and
// bytes, and the OP_CALLs it follows; every ~10 s a line with the kinds that took the most, per frame. Under g_sub_mu, so plain counters
static int nq_os_on; static uint64_t nq_os_ns[OP_COUNT_], nq_os_n[OP_COUNT_], nq_os_b[OP_COUNT_], nq_os_calls, nq_os_t0, nq_os_f0;
static void nq_os_log(void) {
    uint64_t now = now_ns(), fr = dm_nvn_frame_count();
    if (!nq_os_t0) { nq_os_t0 = now; nq_os_f0 = fr; return; }
    if (now - nq_os_t0 < 10000000000ull || fr <= nq_os_f0) return;
    double nf = (double)(fr - nq_os_f0), tot = 0; for (int i = 0; i < OP_COUNT_; i++) tot += nq_os_ns[i];
    char b[1400]; size_t o = (size_t)snprintf(b, sizeof b, "nq opstat over %.0f frames, a frame: %.2f ms in records (copy + snapshots), %.0f calls followed; by kind (op: ms, records, KB):", nf, tot / 1e6 / nf, nq_os_calls / nf);
    for (int k = 0; k < 14 && o < sizeof b - 64; k++) {
        int m = -1; for (int i = 0; i < OP_COUNT_; i++) if (nq_os_ns[i] && (m < 0 || nq_os_ns[i] > nq_os_ns[m])) m = i;
        if (m < 0) break;
        o += (size_t)snprintf(b + o, sizeof b - o, " %d: %.2f ms %.0f %.0f;", m, nq_os_ns[m] / 1e6 / nf, nq_os_n[m] / nf, nq_os_b[m] / 1024.0 / nf);
        nq_os_ns[m] = 0;
    }
    LOG("%s", b);
    memset(nq_os_ns, 0, sizeof nq_os_ns); memset(nq_os_n, 0, sizeof nq_os_n); memset(nq_os_b, 0, sizeof nq_os_b); nq_os_calls = 0; nq_os_t0 = now; nq_os_f0 = fr;
}
// DM_NQ_STREAM=<records> (live, read at each submit; default 0 = off): a submission's flattened commands go to the replay in parts of that many records.
// At each cut the part is ended, enqueued as a job of its own, and g_sub_mu let go, so the queue worker (and behind it the Vulkan replay and the GPU) starts on it
// while this thread flattens the rest; before, the game's submitting thread held g_sub_mu for the whole submission (Donkey Kong Bananza: ~30-40 ms a frame on 0x1004)
// and recording waited for all of it. A cut is a node boundary like the one an OP_SIGNAL_EVENT makes; the snapshots pass from part to part and the last part's job frees them
typedef struct { queue_t *q; unsigned every, since; nq_cost cost; void *pool; } nq_stream;
static __thread nq_stream *nq_st;
static nq_job *nq_job_new(void) {
    nq_job *j=calloc(1,sizeof *j); if(!j) die("queue job allocation failed"); j->receipt=nq_new();
    j->objects.klen=16; j->frame=dm_nvn_frame_count(); return j;
}
static void nq_commit_job(queue_t *q,nq_job *j);
static void nq_cut(nq_job **jp) {   // g_sub_mu held on entry and on return
    nq_stream *st=nq_st; nq_end(*jp); nq_sr_finish_job(*jp);
    // The snapshots (programs, textures) go on to the next part: a binding made in this part stays in use in the next ones, and a part's job is freed at its own
    // fence (crash 2026-11-15: nvn_deswizzle read a freed texture snapshot, SIGSEGV at 0x2, with parts that each owned theirs). The last part frees them all
    nq_job *next=nq_job_new(); next->owned=(*jp)->owned; next->objects=(*jp)->objects; (*jp)->owned=NULL; memset(&(*jp)->objects,0,sizeof (*jp)->objects);
    nq_cost_end(st->cost); objc_autoreleasePoolPop(st->pool); pthread_mutex_unlock(&g_sub_mu);
    nq_sr_protect_after_unlock();
    nq_commit_job(st->q,*jp); *jp=next; st->since=0;
    dm_host_mutex_lock(&g_sub_mu); st->pool=objc_autoreleasePoolPush(); st->cost=nq_cost_begin();
    nq_sr_begin_job(nq_sr.qb);
}
static void nq_flatten(nq_job **jp,const uint8_t *p,unsigned depth) {
    if(depth>64) die("NVN command call nesting exceeds64");
    for(;;) {
        nq_job *j=*jp;
        op_hdr h; memcpy(&h,nq_src(p,8),8); if(h.size<8 || h.size&7) die("invalid NVN command size");
        const uint8_t *q=nq_src(p,h.size), *a=q+8;   // q: the record (the cached copy of its page, or in place)
        if(h.op==OP_END) return;
        if(h.op==OP_JUMP) { memcpy(&p,a,8); continue; }
        if(h.op==OP_CALL) { const uint8_t *called; memcpy(&called,a,8); nq_os_calls+=nq_os_on; nq_flatten(jp,called,depth+1); p+=h.size; continue; }
        if(h.op==OP_WAIT_EVENT || h.op==OP_WAIT_SYNC || h.op==OP_FENCE_SYNC) {
            nq_end(j); nq_node *n=nq_append(j,h.op==OP_WAIT_EVENT?NQ_EVENT:h.op==OP_WAIT_SYNC?NQ_SYNC:NQ_FENCE);
            if(h.op==OP_WAIT_EVENT) { memcpy(&n->event,a,8); memcpy(&n->mode,a+8,4); memcpy(&n->value,a+12,4); }
            else { memcpy(&n->sync_source,a,8); if(h.op==OP_FENCE_SYNC) n->receipt=nq_new(); }
        } else {
            nq_node *n=j->last; if(!n || n->kind!=NQ_COMMANDS || n->closed) n=nq_append(j,NQ_COMMANDS);
            uint64_t ot0=(nq_os_on || nq_sr.s0)?now_ns():0;
            size_t offset=n->length; nq_bytes(n,q,h.size);
            nq_sr.op=h.op; nq_sr.size=h.size; nq_sr.payload=n->bytes+offset+8; nq_sr.node=n;
            if(!(h.op>=OP_AS_EXEC && h.op<=OP_RT_DISPATCH) &&   // ray tracing records hold values and GPU addresses only: nothing to snapshot (the capture refuses them, nvn_capture.c)
               !cap_rec_fields(h.op,n->bytes+offset+8,h.size,&nq_snapshot_ops,j)) die("queue snapshot: unknown command %u",h.op);
            if(nq_sr.s0) nq_sr.hook_ns+=now_ns()-ot0;
            if(nq_os_on && h.op<OP_COUNT_) { nq_os_ns[h.op]+=now_ns()-ot0; nq_os_n[h.op]++; nq_os_b[h.op]+=h.size; }
            if(h.op==OP_SIGNAL_EVENT) { memcpy(&n->event,a,8); memcpy(&n->mode,a+8,4); memcpy(&n->value,a+12,4); nq_end(j); nq_append(j,NQ_FENCE)->receipt=nq_new(); }
            else {
#ifdef __ANDROID__
                if(h.op==OP_REPORT_COUNTER && h.size>=24) {
                    uint64_t ct, ad; memcpy(&ct, a, 8); memcpy(&ad, a + 8, 8);
                    if(ct==NVN_COUNTER_TYPE_SAMPLES_PASSED && ad && vka_oq_immediate_sync()) {
                        uint64_t g=guest_ns(); if(!g) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts); g=(uint64_t)ts.tv_sec*1000000000ull+(uint64_t)ts.tv_nsec; }
                        uint64_t rec[2]={vka_oq_const(), nvn_timestamp_from_ns(g)};
                        memcpy((void *)(uintptr_t)ad, rec, sizeof rec);
                    }
                }
#endif
                if(nq_st && nq_st->every && ++nq_st->since>=nq_st->every) nq_cut(jp);   // the record is copied and its snapshots taken: a part may end here
            }
        }
        p+=h.size;
    }
}
#ifdef __ANDROID__
// Android: the Vulkan replay reads the game's objects (textures, programs, pool memory) when it records a job, and the game may finalize them as soon as its
// submit returns. Recording later on this queue thread read freed objects (Captain Toad crashed in vkQueueSubmit opening its pause menu). So a submit or present
// waits under nq_mu until its job is recorded, unless the queue's head is an event or sync wait (that may need a later submit from this very thread)
// Only for Captain Toad by default (DM_NQ_WAIT_RECORDED=0/1 for any game): the wait serializes the game thread with recording, Donkey Kong Bananza's submit+present
// went from 3.5 to 39 ms a frame (15 → 12 fps at 3,500 draws) and BananaNative 0.1.5 without the wait plays it without crashing
static int nq_wait_on(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("DM_NQ_WAIT_RECORDED"); v = e && *e ? atoi(e) != 0 : DM_GAME_PROGRAM_ID == UINT64_C(0x01009BF0072D4000); }
    return v;
}
// DM_VK_WAIT_REC=1|2 (Android, live, default 1 for Captain Toad, 0 otherwise): wait outside nq_mu until vk-replay finishes recording this job's fence (not for the GPU).
// 1: after every submit and present; 2: only at present (frame boundary; risks intra-frame overwrites between submits).
// Closes the recording-lag gap where NQ_WAIT_RECORDED returned as soon as nq_worker pushed into vka_worker's FIFO.
static int vk_wait_rec_on(void) {
    const char *e = getenv("DM_VK_WAIT_REC");
    if (e && *e) { int v = atoi(e); return v >= 2 ? 2 : v > 0 ? 1 : 0; }
    return DM_GAME_PROGRAM_ID == UINT64_C(0x01009BF0072D4000) ? 1 : 0;
}
int vka_worker_wait_recorded(uint64_t fence);
static uint64_t nq_wait_recorded(nq_queue *q, nq_receipt *r, int is_present) {
    int wr = vk_wait_rec_on(), want_wr = wr == 1 || (wr == 2 && is_present);
    if (!nq_wait_on() && !want_wr) return 0;
    r->refs++;
    for (;;) {
        if (r->published) break;
        nq_job *h = q->first; nq_node *n = h ? h->first : NULL;
        if (n && (n->kind == NQ_EVENT || n->kind == NQ_SYNC)) break;
        pthread_cond_wait(&nq_cv, &nq_mu);
    }
    uint64_t wf = want_wr && r->published ? r->fence : 0;
    nq_put(r);
    return wf;
}
static void nq_wait_worker_rec(uint64_t fence) {
    if (!fence) return;
    static _Atomic uint64_t rn, rwn, rns;
    uint64_t t0 = now_ns();
    (void)vka_worker_wait_recorded(fence);
    uint64_t dt = now_ns() - t0;
    uint64_t n = atomic_fetch_add(&rn, 1) + 1;
    if (dt >= 50000) atomic_fetch_add(&rwn, 1);
    atomic_fetch_add(&rns, dt);
    if (n % 300 == 0) {
        uint64_t wn = atomic_exchange(&rwn, 0), ns = atomic_exchange(&rns, 0);
        LOG("wait recorded (DM_VK_WAIT_REC): %.2f ms waited each (%llu of 300 waited)", ns / 1e6 / 300.0, (unsigned long long)wn);
    }
}
#define NQ_WAIT_RECORDED(q, r, p) nq_wait_recorded((q), (r), (p))
#define NQ_WAIT_WORKER_REC(f) nq_wait_worker_rec((f))
#else
#define NQ_WAIT_RECORDED(q, r, p) ((uint64_t)0)
#define NQ_WAIT_WORKER_REC(f) ((void)(f))
#endif
static void nq_enqueue(nq_queue *q,nq_job *j) { if(q->last) q->last->next=j; else q->first=j; q->last=j; nq_put(q->tail); q->tail=j->receipt; q->tail->refs++; pthread_cond_broadcast(&nq_cv); }
void nvn_queue_submit(queue_t *q,int count,const uint64_t *handles) {
    if(nq_bypass_on()) {
        if(count<=0) return;
        dm_host_mutex_lock(&g_sub_mu); void *pool=objc_autoreleasePoolPush();
        dm_host_work++; mtl_prepare(); dm_host_work--;
        gfx_enter(); nq_cost cost=nq_cost_begin();
        mtl_set_frame(dm_nvn_frame_count());
        mtl_queue_activate(q->serial); mtl_set_queue_origin_lower_left(q->origin_ll);
        nvn_cap_submit(count,handles);
        mtl_sub_begin(); nvn_ft_poll(); mtl_sub_index(handles,count);
        mtl_exec_rest(NULL,0);
        for(int i=0;i<count;i++) mtl_exec((const uint8_t *)(uintptr_t)handles[i]);
        (void)mtl_sub_commit();
        nq_cost_end(cost); gfx_leave(); objc_autoreleasePoolPop(pool); pthread_mutex_unlock(&g_sub_mu);
        return;
    }
    pthread_once(&nq_once,nq_start); nq_job *j=nq_job_new();
    int sc_want=0; { const char *esc=getenv("DM_NVN_SUBMIT_COPY"); sc_want=esc && *esc ? atoi(esc) : 0; if(sc_want<0) sc_want=0; }
    if(sc_want && !nq_sc_ensure_init()) sc_want=0;   // map shadow chunks outside g_sub_mu (no lock-order coupling with vka_mem)
    // No scheduler lock while copying descriptors or resolving shader libraries.
    dm_host_mutex_lock(&g_sub_mu); nq_stream st={.q=q};
    { const char *e=getenv("DM_NQ_STREAM"); st.every=e && *e ? (unsigned)atoi(e) : 0; }
    st.pool=objc_autoreleasePoolPush(); dm_host_work++; mtl_prepare(); dm_host_work--; st.cost=nq_cost_begin();
    { const char *e=getenv("DM_NQ_OPSTAT"); nq_os_on=e && *e && atoi(e)!=0; if(!nq_os_on) nq_os_t0=0; }
    { const char *es0=getenv("DM_NVN_SUBMIT_READS"), *es1=getenv("DM_NVN_EARLY_READS");
      nq_sr.s0=es0 && *es0 && atoi(es0)!=0; nq_sr.s1=es1 && *es1 ? atoi(es1) : 0; if(nq_sr.s1<0) nq_sr.s1=0;
      nq_sr.s2=sc_want; if(nq_sr.s2 && !nq_sr.s1) nq_sr.s1=1;   // S2 implies S1 safety net for cold/gwo blocks
      if(!nq_sr.s0) nq_s0.t0=0;
#ifdef __ANDROID__
      if(!nq_sr.s2) g_sc.t0=0;
#endif
      if(nq_sr.s1) {
#ifdef __ANDROID__
          nvn_dirty_wb_set_early_fn(vka_done, nq_seq_fence);
#else
          nvn_dirty_wb_set_early_fn(NULL, nq_seq_fence);
#endif
      }
      nvn_dirty_wb_early_set(nq_sr.s1!=0);
      nq_qbinds *qb=nq_qbinds_get(q->serial);
      nq_sr.qb=(nq_sr.s0 || nq_sr.s1 || nq_sr.s2 || qb->any_shadowed) ? qb : NULL;
      nq_sr.hook_ns=0; nq_sr_begin_job(nq_sr.qb); }
    nq_stage_reset(); nq_st=&st; for(int i=0;i<count;i++) nq_flatten(&j,(const uint8_t *)(uintptr_t)handles[i],0); nq_st=NULL; nq_end(j); nq_sr_finish_job(j);
    if(nq_os_on) nq_os_log();
    nq_cost_end(st.cost); objc_autoreleasePoolPop(st.pool); pthread_mutex_unlock(&g_sub_mu);
    nq_sr_protect_after_unlock();
    nq_commit_job(q,j);
}
// A flattened job (a whole submission, or a part of one: DM_NQ_STREAM) to its queue: syncs it signals or waits on are bound under nq_mu, then the worker may take it
static void nq_commit_job(queue_t *q,nq_job *j) {
    int waits=0; for(nq_node *node=j->first;node;node=node->next) waits|=node->kind==NQ_EVENT || node->kind==NQ_SYNC;
    nvn_cap_queue(q->serial,waits);
    pthread_mutex_lock(&nq_mu);
    for(nq_node *node=j->first;node;node=node->next) if(node->sync_source) {
        if(node->kind==NQ_FENCE) nq_set_sync((sync_t *)node->sync_source,node->receipt); else nq_snapshot_sync(node,node->sync_source);
        node->sync_source=NULL;
    }
    nq_queue *qq=nq_get(q); nq_enqueue(qq,j); uint64_t wf=NQ_WAIT_RECORDED(qq,j->receipt,0); pthread_mutex_unlock(&nq_mu); NQ_WAIT_WORKER_REC(wf);
}
// DM_NVN_WB_PROBE_AUTO=1 (live, default 0): when S1/S2 is active and DM_NVN_WB_PROBE is unset, probe every frame for 10 s, then every 32nd; default 0 keeps per-frame probing.
static int nq_wb_probe_now(int s1, unsigned apn) {
    static uint64_t auto_t0; static unsigned k;
    const char *pa = getenv("DM_NVN_WB_PROBE_AUTO"), *pe = getenv("DM_NVN_WB_PROBE");
    int a = pa && *pa && atoi(pa) > 0;
    if (!a || !s1) auto_t0 = 0;
    else if (!auto_t0) { auto_t0 = now_ns(); LOG("write barrier probe auto (DM_NVN_WB_PROBE_AUTO): probing every frame for 10 s, then every 32nd"); }
    unsigned def_pn = (s1 && (!a || now_ns() - auto_t0 < 10000000000ull)) ? 1u : 32u;
    unsigned pn = apn ? apn : pe && *pe ? (unsigned)strtoul(pe, NULL, 0) : def_pn;
    return pn && !(k++ % pn);
}
// The window retains this logical receipt until it reacquires or finalizes that image.
// Only replay turns it into a physical display ticket; present never waits on the guest thread.
uint64_t nvn_queue_present(queue_t *q,const tex_t *t,double period,const int crop[4],int origin_ll,uint64_t *pfence) {
    if(pfence) *pfence=0;
    if(nq_bypass_on()) {
        dm_host_mutex_lock(&g_sub_mu); void *pool=objc_autoreleasePoolPush();
        dm_host_work++; mtl_prepare(); dm_host_work--;
        gfx_enter(); nq_cost cost=nq_cost_begin();
        mtl_set_frame(dm_nvn_frame_count());
        mtl_queue_activate(q->serial); mtl_set_queue_origin_lower_left(q->origin_ll);
        nvn_cap_present(t,crop,origin_ll); uint64_t pf=0;
        uint64_t present=nq_present_fenced(t,period,crop,origin_ll,&pf); if(pfence) *pfence=pf;
        nq_cost_end(cost); gfx_leave(); objc_autoreleasePoolPop(pool); pthread_mutex_unlock(&g_sub_mu);
        return present;
    }
    nvn_cap_queue(q->serial,0);
    pthread_once(&nq_once,nq_start); nq_job *j=calloc(1,sizeof *j); if(!j) die("queue present allocation failed");
    j->receipt=nq_new(); j->frame=dm_nvn_frame_count(); nq_node *n=nq_append(j,NQ_PRESENT);
    n->texture=*t; mtl_tex_pin(t->serial); n->period=period; n->origin_ll=origin_ll; if(crop) memcpy(n->crop,crop,sizeof n->crop);
    pthread_mutex_lock(&nq_mu); j->receipt->refs++; uint64_t ticket=(uintptr_t)j->receipt;
    nq_queue *qq=nq_get(q); nq_enqueue(qq,j); uint64_t wf=NQ_WAIT_RECORDED(qq,j->receipt,1); pthread_mutex_unlock(&nq_mu); NQ_WAIT_WORKER_REC(wf);
#ifdef __ANDROID__
    // DM_NVN_EARLY_READS=1/2 (S1) or DM_NVN_SUBMIT_COPY=1 (S2): for games without DM_NVN_SYNC_EARLY (e.g. Captain Toad), arm the write barrier at present before the game rewrites buffers for frame N+1
    { const char *es1=getenv("DM_NVN_EARLY_READS"), *es2=getenv("DM_NVN_SUBMIT_COPY"), *se=getenv("DM_NVN_SYNC_EARLY");
      int on=(es1 && *es1 && atoi(es1)>0) || (es2 && *es2 && atoi(es2)>0);
      uint64_t fr=dm_nvn_frame_count(), sef=atomic_load_explicit(&g_nq_se_frame, memory_order_relaxed);
      if(on && fr > sef + 1) {
          if(se && *se=='1') { static uint64_t pf_n; if((++pf_n & 127)==0) LOG("write barrier present fallback (DM_NVN_SYNC_EARLY=1): %llu frames hit present-arm instead of age==1 (frame %llu, last se_frame %llu)", (unsigned long long)pf_n, (unsigned long long)fr, (unsigned long long)sef); }
          uint64_t vka_sub_fence(uint64_t);
          nvn_dirty_wb_set_early_fn(vka_done, nq_seq_fence); nvn_dirty_wb_early_set(1);
          // DM_NVN_WB_PRESENT_CAP=1 (live, default 0): a held write waits at most for the frame before's last fence (the game waited for this frame itself, no early answer), a pending block until recorded
          const char *pc=getenv("DM_NVN_WB_PRESENT_CAP");
          nvn_dirty_wb_arm_cap(0, nq_wb_probe_now(1, 0), vka_done, vka_sub_fence, pc && *pc=='1' ? nq_pcap_before(fr) : 0);
      } }
#endif
    return ticket;
}
void nvn_queue_present_release(uint64_t ticket) {
    if(!ticket || nq_bypass_on()) return; pthread_mutex_lock(&nq_mu); nq_put((nq_receipt *)(uintptr_t)ticket); pthread_mutex_unlock(&nq_mu);
}
void nvn_queue_present_wait(uint64_t ticket) {
    if(!ticket) return;
    if(nq_bypass_on()) { mtl_present_wait(ticket); return; }
    nq_receipt *r=(nq_receipt *)(uintptr_t)ticket;
    pthread_mutex_lock(&nq_mu); while(!r->published) pthread_cond_wait(&nq_cv,&nq_mu); uint64_t physical=r->present; pthread_mutex_unlock(&nq_mu);
    if(physical) mtl_present_wait(physical);
}
void nvn_queue_fence(queue_t *q,sync_t *s) {
    if(nq_bypass_on()) {
        (void)q;
        if(s->fenced==3) { pthread_mutex_lock(&nq_mu); nq_put((nq_receipt *)(uintptr_t)s->fence); pthread_mutex_unlock(&nq_mu); }
        s->fenced=1; s->fence=mtl_last_fence();
        return;
    }
    pthread_mutex_lock(&nq_mu); nq_queue *p=nq_get(q);
    if(p->tail) nq_set_sync(s,p->tail); else { if(s->fenced==3) nq_put((nq_receipt *)(uintptr_t)s->fence); s->fenced=1; s->fence=p->physical; }
    pthread_mutex_unlock(&nq_mu);
}
// DM_NVN_SYNCLOG=1 (live; diagnostic): the game's waits on a queue fence (nvnSyncWait, QueueFinish) by the fence's age in game frames (0: made this frame, 1: the frame
// before, 2+), split into the time until the replay had recorded the fenced job (its physical fence known) and the GPU wait after; the waiting threads with the most time.
// A line every ~5 s. Donkey Kong Bananza's heavy area (2026-11-16): ~25 ms a frame of fence waits in a 59 ms frame, the GPU idle 75-80 % of it: which fence the game waits on
// decides whether its signal can come earlier
static struct { uint64_t n[5], enc[5], gpu[5], t0; struct { char nm[17]; uint64_t ns; } th[8]; int nth; } nq_sw; static pthread_mutex_t nq_sw_mu=PTHREAD_MUTEX_INITIALIZER;
static int nq_sw_on(void) { const char *e=getenv("DM_NVN_SYNCLOG"), *p=getenv("DM_PROFILE"); return (e && *e && atoi(e)!=0) || (p && atoi(p)!=0); }   // (DM_PROFILE: the waits are timed for vka_profile.c, which also prints the SYNCLOG lines)
static _Atomic uint64_t nq_sw_tot; uint64_t nvn_sync_wait_total(void) { return atomic_load_explicit(&nq_sw_tot,memory_order_relaxed); }   // never reset
static void nq_sw_note(int age,uint64_t enc,uint64_t gpu) {
    int k=age==-2?4:age<0?3:age>2?2:age; char nm[17]=""; prctl(PR_GET_NAME,nm,0,0,0); nm[15]=0;
    atomic_fetch_add_explicit(&nq_sw_tot,enc+gpu,memory_order_relaxed);
    pthread_mutex_lock(&nq_sw_mu);
    uint64_t now=now_ns(); if(!nq_sw.t0) nq_sw.t0=now;
    nq_sw.n[k]++; nq_sw.enc[k]+=enc; nq_sw.gpu[k]+=gpu;
    int i=0; while(i<nq_sw.nth && strcmp(nq_sw.th[i].nm,nm)) i++;
    if(i==nq_sw.nth && i<8) { snprintf(nq_sw.th[i].nm,sizeof nq_sw.th[i].nm,"%s",nm); nq_sw.th[i].ns=0; nq_sw.nth++; }
    if(i<nq_sw.nth) nq_sw.th[i].ns+=enc+gpu;
    if(now-nq_sw.t0>=5000000000ull) {
        double s5=(now-nq_sw.t0)/1e9; char tl[200]; size_t o=0; tl[0]=0;
        for(int j=0;j<nq_sw.nth && o<sizeof tl;j++) o+=(size_t)snprintf(tl+o,sizeof tl-o," '%s' %.1f ms/s;",nq_sw.th[j].nm,nq_sw.th[j].ns/1e6/s5);
        static const char *kn[5]={"this frame","the frame before","older","a physical fence","the swapchain acquire"};
        char kl[600]; size_t ko=0; kl[0]=0;
        for(int j=0;j<5;j++) if(nq_sw.n[j]) ko+=(size_t)snprintf(kl+ko,sizeof kl-ko," %s: %llu waits, %.1f ms/s until recorded + %.1f ms/s on the GPU;",kn[j],(unsigned long long)nq_sw.n[j],nq_sw.enc[j]/1e6/s5,nq_sw.gpu[j]/1e6/s5);
        LOG("sync waits over %.1f s (fence age in game frames, DM_NVN_SYNCLOG):%s by thread:%s",s5,kl,tl);
        memset(&nq_sw,0,sizeof nq_sw); nq_sw.t0=now;
    }
    pthread_mutex_unlock(&nq_sw_mu);
}
int nvn_sync_wait(const sync_t *s,uint64_t timeout) {
    if(nq_bypass_on() && s->fenced!=3) {
        if(!s->fenced) return 0;
        return (s->fenced==2 ? mtl_wait_acq : mtl_wait)(s->fence,timeout);
    }
    uint64_t start=now_ns(),fence=0; pthread_mutex_lock(&nq_mu);
    int64_t age=-1; if(s->fenced==3) age=(int64_t)dm_nvn_frame_count()-(int64_t)((nq_receipt *)(uintptr_t)s->fence)->frame;
    // DM_NVN_SYNC_AGELOG=1 (live, default 0): the game's waits by fence age and timeout (0 / >0), a line every 128 game frames (under nq_mu)
    { const char *al=getenv("DM_NVN_SYNC_AGELOG"); static uint64_t c[4][2], f0;
      if(al && *al=='1') { uint64_t fr=dm_nvn_frame_count(); c[age<0?3:age>2?2:(int)age][timeout!=0]++; if(!f0 || fr<f0) f0=fr;
        if(fr-f0>=128) { LOG("sync wait ages (DM_NVN_SYNC_AGELOG) over %llu frames, timeout 0/>0: age 0 %llu/%llu, age 1 %llu/%llu, age 2+ %llu/%llu, physical %llu/%llu",(unsigned long long)(fr-f0),
            (unsigned long long)c[0][0],(unsigned long long)c[0][1],(unsigned long long)c[1][0],(unsigned long long)c[1][1],(unsigned long long)c[2][0],(unsigned long long)c[2][1],(unsigned long long)c[3][0],(unsigned long long)c[3][1]); memset(c,0,sizeof c); f0=fr; } } }
    while(!nq_sync_encoded(s,&fence)) {
        uint64_t elapsed=now_ns()-start; if(timeout!=UINT64_MAX && elapsed>=timeout) { pthread_mutex_unlock(&nq_mu); return 0; }
        if(timeout==UINT64_MAX) pthread_cond_wait(&nq_cv,&nq_mu);
        else { uint64_t left=timeout-elapsed; struct timespec ts={(time_t)(left/1000000000ull),(long)(left%1000000000ull)}; plat_cond_timedwait_rel(&nq_cv,&nq_mu,&ts); }
    }
    pthread_mutex_unlock(&nq_mu); uint64_t elapsed=now_ns()-start;
    // DM_NVN_SYNC_EARLY=1 (live; default on for TotK, with DM_VK_UB_SNAP: cave 33-34 -> 41-43 fps, no flicker. DKB: off, its dot-dither fade flickers black, UB_SNAP, UB_HOT and DM_NVN_WB did not fix it, 2026-11-19): a wait on the frame before's fence waits for the one before it instead, so the game's next frame overlaps
    // the GPU by one frame. DKB waits ~15 ms a frame for the frame it just submitted, the GPU idle during its ~13 ms CPU: 23-25 -> 30 fps, picture checked (2026-11-19)
    { static _Atomic uint64_t prev; const char *e=getenv("DM_NVN_SYNC_EARLY"), *ov=getenv("DM_OOT_OVERLAP"); int ov_on = ov && (*ov=='1' || *ov=='2');
      // DM_NVN_WB_AUTO=1 (live, default 0): DKB's recipe without switching by hand (2026-11-23: 21.5 -> 26.3-27.5 fps, DK and plants clean). With DM_NVN_SYNC_EARLY (which it turns on
      // unless that is set), the first 10 s after it is on learn the hot blocks (DM_NVN_WB=1, DM_NVN_WB_PROBE=1), then only GPU-written blocks hold writes and hot blocks bind
      // copies (DM_NVN_WB=4, DM_NVN_WB_COPY=1), a log line at each step. A set DM_NVN_WB wins; turned off or overridden, the next time it is on learns again.
      // DM_NVN_WB_AUTO=<n> with n > 1: all of it (DM_NVN_SYNC_EARLY too) waits n s after the first frame that sees it, so a value set at launch starts after the loading screen
      // (2026-11-24: on from launch it would overlap the loading; live after loading DKB 21.5 -> 28.5 fps, clean with DM_VK_SNAP_XSUB=0)
      const char *wa=getenv("DM_NVN_WB_AUTO"), *w=getenv("DM_NVN_WB"); long an=wa ? strtol(wa,NULL,10) : 0; int au=an>0 && !(w && *w); static _Atomic uint64_t au_t0, au_s; static _Atomic int au_ph;   // 1 learning, 2 copying
      if(au && an>1) { uint64_t t=now_ns(), z=0; atomic_compare_exchange_strong(&au_s,&z,t); if(t-atomic_load(&au_s)<(uint64_t)an*1000000000ull) au=0; }   // shortcut: the delay counts once per process, a later off/on starts at once
      if(!au && atomic_load_explicit(&au_ph,memory_order_relaxed) && atomic_exchange(&au_ph,0)) { atomic_store(&au_t0,0); nvn_dirty_wb_auto(0); LOG("write barrier auto (DM_NVN_WB_AUTO): off, DM_NVN_WB_COPY's copies of hot blocks stop"); }
      if(timeout && age==1 && (e && *e ? *e=='1' : ov_on || au || DM_GAME_PROGRAM_ID==UINT64_C(0x0100F2C0115B6000))) { atomic_store_explicit(&g_nq_se_frame, dm_nvn_frame_count(), memory_order_relaxed); uint64_t f=atomic_exchange(&prev,fence); int ok=f && f<fence ? mtl_wait(f,timeout) : 1;
        unsigned apn=0;   // DM_NVN_WB_AUTO learning: every answer probes
        if(au) { uint64_t t=now_ns(), z=0; int ph=0; atomic_compare_exchange_strong(&au_t0,&z,t);
          if(atomic_compare_exchange_strong(&au_ph,&ph,1)) LOG("write barrier auto (DM_NVN_WB_AUTO): learning the hot blocks for 10 s (DM_NVN_WB=1, DM_NVN_WB_PROBE=1)");
          ph=1; if(t-atomic_load(&au_t0)>=10000000000ull && atomic_compare_exchange_strong(&au_ph,&ph,2))
            LOG("write barrier auto (DM_NVN_WB_AUTO): learnt %d hot blocks; now DM_NVN_WB=4 with DM_NVN_WB_COPY=1",nvn_dirty_wb_auto(1));
          if(atomic_load(&au_ph)==2) w="4"; else { w="1"; apn=1; } }
        // DM_NVN_EARLY_WB=1 (live, default 0): the early answer also waits for the frame before's last copy-back of a linear texture into guest memory (vka_tex_writeback), as the game reads it
        // on the CPU after this wait: DKB reads a 320x180 R16F texture (two in turn) and a 1x1 one each frame; read before the copy, it is two frames old (its dot-dither fade flickers black, 2026-11-22)
        const char *ew=getenv("DM_NVN_EARLY_WB"); if(ok && ew && *ew=='1') { uint64_t vka_wb_fence_in(uint64_t,uint64_t); uint64_t w=vka_wb_fence_in(f,fence);
          // DM_NVN_EARLY_READS + DM_NVN_EARLY_WB: also cover linear-RT copy-backs marked at submit whose recording has not yet finished
          const char *es1=getenv("DM_NVN_EARLY_READS"), *es2=getenv("DM_NVN_SUBMIT_COPY"); if((es1 && *es1 && atoi(es1)>0) || (es2 && *es2 && atoi(es2)>0)) {
              uint64_t pf = dm_nvn_frame_count() ? dm_nvn_frame_count() - 1 : 0;
              for(int li=0;li<16;li++) if(atomic_load_explicit(&g_nq_lrt[li].frame,memory_order_acquire)==pf) {
                  uint64_t ls=atomic_load_explicit(&g_nq_lrt[li].seq,memory_order_relaxed), lf=nq_seq_fence(ls), t0=now_ns();
                  while(lf==NVN_FENCE_PENDING && now_ns()-t0<250000000ull) { sched_yield(); lf=nq_seq_fence(ls); }
                  if(lf && lf!=NVN_FENCE_PENDING && lf>w) w=lf;
              }
          }
          static uint64_t en,ewn,ens,epos; en++;
          if(w) { uint64_t w0=now_ns(); ok=mtl_wait(w,timeout); ens+=now_ns()-w0; ewn++; if(fence>f) epos+=(w-f)*100/(fence-f); }
          if(en>=300) { LOG("early answers (DM_NVN_EARLY_WB): %llu of %llu waited for a copy-back, %.2f ms each, at %llu %% of the frame's fences",(unsigned long long)ewn,(unsigned long long)en,ewn?ens/1e6/ewn:0.0,(unsigned long long)(ewn?epos/ewn:0)); en=ewn=ens=epos=0; } }
        // DM_NVN_EARLY_WAIT_SUB=k (live, default 0 = off): the early answer also waits for the k-th fence after the one before's (capped at the frame's last); stepping k finds the submission of the frame
        // before whose GPU work the game reads or rewrites after this wait (DKB's dot-dither fade, Ocarina's HUD glyphs, 2026-11-22). Every 300 answers a line with the wait and the frame's fence count
        const char *ws=getenv("DM_NVN_EARLY_WAIT_SUB"); unsigned long wk=ws && *ws ? strtoul(ws,NULL,0) : 0;
        if(ok && wk && f && fence>f) { static uint64_t sn,sns,sfn; uint64_t w=f+wk<fence ? f+wk : fence, w0=now_ns(); ok=mtl_wait(w,timeout); sns+=now_ns()-w0; sfn+=fence-f;
          if(++sn>=300) { LOG("early answers (DM_NVN_EARLY_WAIT_SUB=%lu): %.2f ms waited each, the frame before had %.1f fences on average",wk,sns/1e6/sn,(double)sfn/sn); sn=sns=sfn=0; } }
#ifdef __ANDROID__
        // DM_NVN_EARLY_WAIT_REC=1 (live, default 0; =auto or =2: active when S1/S2 is on): wait until vk-replay finishes recording frame N-1 (fence), not for the GPU,
        // before nvn_dirty_gw_arm / wb_arm so copies and the barrier cover all of frame N-1 before frame N overwrites guest memory
        { const char *er=getenv("DM_NVN_EARLY_WAIT_REC"), *es1=getenv("DM_NVN_EARLY_READS"), *es2=getenv("DM_NVN_SUBMIT_COPY");
          int er_auto = er && (!strcmp(er,"auto") || *er=='2') && ((es1 && *es1 && atoi(es1)>0) || (es2 && *es2 && atoi(es2)>0));
          if(ok && ((er && *er=='1') || er_auto)) { static uint64_t ern,erwn,erns; uint64_t w0=now_ns();
          ok=vka_worker_wait_recorded(fence); uint64_t dt=now_ns()-w0; ern++; if(dt>=50000) erwn++; erns+=dt;
          if(ern>=300) { LOG("early answers (DM_NVN_EARLY_WAIT_REC): %.2f ms waited each (%llu of %llu waited)",erns/1e6/ern,(unsigned long long)erwn,(unsigned long long)ern); ern=erwn=erns=0; } } }
#endif
        // DM_NVN_WB=1 (live, default 0): a write barrier holds the game's writes into memory the GPU still reads for fence (nvn_dirty.c "Write barrier"); DM_NVN_WB_PROBE (default 32): every n-th answer looks for new blocks
        // DM_NVN_WB=2: the GPU-write trap instead (the game's reads and writes into memory the frame before's submissions still write, nvn_dirty.c "GPU-write trap"); 3: both
        // 5: 1 and 4 together. With DM_NVN_WB_COPY=1 after DM_NVN_WB_AUTO learnt, the barrier then holds only hot blocks still read in place (vertex, index, storage data: copied
        // uniform ranges do not note a read), which WB=4 left open: DKB's map terrain, DK's head, plants flickered under 4 and not while WB=1 learnt (2026-11-24)
        if(ok && w && (*w=='2' || *w=='3' || *w=='4' || *w=='5')) { uint64_t vka_done(void), vka_sub_fence(uint64_t); nvn_dirty_gw_arm(f, vka_done, vka_sub_fence, *w=='4' || *w=='5'); }   // 4: the game's writes into blocks the frame before still writes wait for it (reads free)
        // DM_NVN_WB_CENSUS=1 (nvn_dirty.c): under WB=4 the barrier also covers every block read in place, writes counted, never waited for
        // DM_NVN_WB_RING=1 (live, default 0; =<KB>: the largest storage range copied, 1 = 1024): under WB=4 the same barrier marks the blocks written while read in place (probing
        // every answer for its first 10 s, then every 32nd), and the replay binds copies of marked ranges (vka_draw.c wb_copy: uniform, storage, vertex, index, indirect)
        { const char *ce=getenv("DM_NVN_WB_CENSUS"), *rg=getenv("DM_NVN_WB_RING"); int cs=ce && *ce=='1', ring=rg && *rg && *rg!='0'; static uint64_t ring_t0; static unsigned ring_k;
          if(!ring) ring_t0=0; else if(!ring_t0) { ring_t0=now_ns(); LOG("write barrier ring (DM_NVN_WB_RING): marking the blocks written while read in place, every answer for 10 s"); }
          if(w && *w=='4' && (cs || ring)) { uint64_t vka_done(void), vka_sub_fence(uint64_t); int pr=cs || now_ns()-ring_t0<10000000000ull || !(ring_k++ % 32); nvn_dirty_wb_arm(fence, pr, vka_done, vka_sub_fence); } }
        { const char *es1=getenv("DM_NVN_EARLY_READS"), *es2=getenv("DM_NVN_SUBMIT_COPY"); int s1=(es1 && *es1 && atoi(es1)>0) || (es2 && *es2 && atoi(es2)>0);
          if((w && (*w=='1' || *w=='3' || *w=='5')) || (s1 && (!w || !*w))) {
            uint64_t vka_done(void), vka_sub_fence(uint64_t); nvn_dirty_wb_arm(fence, nq_wb_probe_now(s1, apn), vka_done, vka_sub_fence); } }
        return ok; } }
    if(!timeout || !nq_sw_on()) return mtl_wait(fence,timeout==UINT64_MAX?timeout:elapsed>=timeout?0:timeout-elapsed);
    uint64_t g0=now_ns(); int ok=mtl_wait(fence,timeout==UINT64_MAX?timeout:elapsed>=timeout?0:timeout-elapsed); uint64_t g=now_ns()-g0;
    if(elapsed+g>=200000) nq_sw_note((int)age,elapsed,g);
    return ok;
}
void nvn_queue_wait_sync(queue_t *q,const sync_t *s) {
    if(nq_bypass_on()) {
        if(s && s->fenced && s->fence) mtl_queue_wait_fence(q->serial,s->fence);
        return;
    }
    nvn_cap_queue(q->serial,1);
    pthread_once(&nq_once,nq_start); nq_job *j=calloc(1,sizeof *j); if(!j) die("queue wait allocation failed"); j->receipt=nq_new();
    pthread_mutex_lock(&nq_mu); nq_snapshot_sync(nq_append(j,NQ_SYNC),s); nq_enqueue(nq_get(q),j); pthread_mutex_unlock(&nq_mu);
}
void nvn_queue_finish(queue_t *q) {
    if(nq_bypass_on()) { (void)q; mtl_finish(); mtl_present_flush(); return; }
    sync_t s={0}; nvn_queue_fence(q,&s); nvn_sync_wait(&s,UINT64_MAX); nvn_sync_release(&s);
    pthread_mutex_lock(&nq_mu); uint64_t present=nq_get(q)->present; pthread_mutex_unlock(&nq_mu);
    if(present) mtl_present_wait(present);
}
void nvn_queue_forget(queue_t *q) {
    if(nq_bypass_on()) { nvn_queue_finish(q); return; }
    nvn_queue_finish(q); pthread_mutex_lock(&nq_mu); nq_queue **p=&nq_queues; while(*p && (*p)->serial!=q->serial) p=&(*p)->next; if(*p) { nq_queue *old=*p; *p=old->next; nq_put(old->tail); free(old); } pthread_mutex_unlock(&nq_mu);
}
