// Write-protect dirty-page tracking for guest memory (nvn_dirty.c)
#pragma once
#include <stddef.h>
#include <stdint.h>

void nvn_dirty_add_range(const void *mem, size_t size);           // Register a memory pool as a tracked range (the page-fault hook and the host pre-write hook are registered when the host loads)
void nvn_dirty_stat(int *live, int *peak, int *cap);                // number of registered memory pools, peak, tracking table capacity (for the memory readout line)
void nvn_dirty_remove_range(const void *mem);                     // Pool destruction: restore protected pages to writable and mark invalid
void nvn_dirty_hold(const void *addr, size_t len);                 // Make the covered pages writable (counted as written) and hold off protection until nvn_dirty_unhold: around making a zero-copy buffer the GPU writes through
void nvn_dirty_unhold(void);
void nvn_dirty_hold_keep(void);                                       // M37: as nvn_dirty_hold, the protections kept (no page stamped): around a swap that only moves the bytes
void nvn_dirty_unhold_keep(const void *addr, size_t len);              // M37: every NONE page of the range writable again, then unhold
int nvn_dirty_tracked(const void *addr, size_t len);
void nvn_dirty_protect(const void *addr, size_t len);              // Set the covered pages read-only
void nvn_dirty_protect_sparse(const void *addr, size_t len);       // The same, for the pages behind a placement sparse tile: a later write to one moves nvn_dirty_sparse_writes
uint64_t nvn_dirty_sparse_writes(void);                            // Writes so far to pages protected that way
void nvn_dirty_release_all(void);                                  // Unprotect all pages of all live ranges back to PROT_READ | PROT_WRITE (allows OS to merge split VMAs)
size_t nvn_dirty_block_at_least(size_t bytes);                     // Protection changes in blocks of at least bytes from now on (a power of two; only grows); the block size in force
size_t nvn_dirty_block_bytes(void);                                // The block size in force (0 = by the page)
uint64_t nvn_dirty_now(void);                                      // Current generation: take the content's stamp before nvn_dirty_protect and before reading it
int nvn_dirty_since(const void *addr, size_t len, uint64_t stamp); // Covered pages were written after the stamp -> 1
const void *nvn_dirty_span(const void *addr, size_t len);          // The tracked range holding the span (a handle to keep; NULL = untracked)
int nvn_dirty_since_cached(const void **span, const void *addr, size_t len, uint64_t stamp);   // nvn_dirty_since keeping the last range found in *span
int nvn_dirty_since_span(const void *span, const void *addr, size_t len, uint64_t stamp);   // nvn_dirty_since through a kept handle (rechecked, scanned again only if it no longer holds the span)
int nvn_dirty_bounds_since(const void *span, const void *addr, size_t len, uint64_t stamp, size_t *lo, size_t *hi);   // the written byte range [lo, hi) since stamp, by pages; 0 = none
void nvn_dirty_stats(uint64_t *faults, uint64_t *preps);           // Cumulative: number of page faults triggered by game writes, number of pages unprotected before host writes
void nvn_dirty_mp_stats(uint64_t *calls, uint64_t *pages, uint64_t *ns);   // Cumulative: this module's mprotect call count, pages covered, time spent
void nvn_dirty_mp_fail(uint64_t *fails, int *err);                 // Cumulative: failed mprotect calls of this module, and the last one's errno
void nvn_dirty_slot_stats(int *live, int *used_slots, uint64_t *adds_total); // Currently live slots, slot table high-water mark, total number of registrations
// Write barrier for DM_NVN_SYNC_EARLY (DM_NVN_WB): blocks the replay reads in place stay read-only while their submission is on the GPU; a write waits for it (nvn_dirty.c)
#define NVN_FENCE_PENDING UINT64_MAX                                // returned by fence_of(sub) while a submission is still being recorded / not yet handed to the GPU
void nvn_dirty_wb_arm(uint64_t fence, int probe, uint64_t (*done)(void), uint64_t (*fence_of)(uint64_t sub));   // at an early answer for fence
void nvn_dirty_wb_arm_cap(uint64_t fence, int probe, uint64_t (*done)(void), uint64_t (*fence_of)(uint64_t sub), uint64_t cap);   // the same; cap != 0: a held write waits at most for fence cap (DM_NVN_WB_PRESENT_CAP)
void nvn_dirty_wb_read(const void *addr, size_t len, uint64_t sub);   // the replay binds [addr, addr + len) in place in submission sub
enum { WBK_UNKNOWN, WBK_UNIFORM, WBK_STORAGE, WBK_VERTEX, WBK_INDEX, WBK_INDIRECT, WBK_COPYSRC, WBK_TEXBUF, WBK_N };   // what a read in place is (DM_NVN_WB_CENSUS)
void nvn_dirty_wb_read_k(const void *addr, size_t len, uint64_t sub, int kind);   // the same, with what it is
void nvn_dirty_wb_gpuwrite(const void *addr, size_t len, uint64_t sub, uint64_t key);   // DM_NVN_WB=2/3: submission sub writes [addr, addr + len) (key: the shader, or a tag)
void nvn_dirty_wb_set_early_fn(uint64_t (*done)(void), uint64_t (*early_fence_of)(uint64_t seq));   // S1 (DM_NVN_EARLY_READS): signal-safe done + seq -> fence (or NVN_FENCE_PENDING / 0)
void nvn_dirty_wb_early_set(int on);                                        // S1: 1 = wait lock-free on NVN_FENCE_PENDING in wb_fault / gw_fault
void nvn_dirty_wb_read_early(const void *addr, size_t len, uint64_t seq, int kind);       // S1: submit-thread read registration (separate esub)
void nvn_dirty_wb_gpuwrite_early(const void *addr, size_t len, uint64_t seq, uint64_t key); // S1: submit-thread GPU-write target registration (separate egsub)
void nvn_dirty_wb_protect_range(const void *addr, size_t len, int gw_only);               // S1 strict (DM_NVN_EARLY_READS=2): protect blocks immediately on submit
int nvn_dirty_wb_block_seen_replay(uintptr_t addr);                         // S0 (DM_NVN_SUBMIT_READS): 1 if 64 KB block was ever noted by replay (e->sub != 0)
uint64_t nvn_dirty_wb_sub0_faults_take(void);                               // S0: faults where a recording submission had no fence yet (NVN_FENCE_PENDING)
void nvn_dirty_wb_ignore_range(uintptr_t lo, uintptr_t hi);                 // S2 (DM_NVN_SUBMIT_COPY): exclude immutable shadow-ring chunks from g_wb tracking
int nvn_dirty_wb_submit_copy_ok(const void *addr, size_t len, int is_ssbo); // S2: 1 if range is hot/ring-marked, never GPU-written (!gw && !gwo), and (for SSBO) replay-seen
void nvn_dirty_gw_arm(uint64_t base, uint64_t (*done)(void), uint64_t (*fence_of)(uint64_t sub), int write_only);   // DM_NVN_WB=2/3 (4: writes only), at an early answer whose fence before is base
int nvn_dirty_wb_active(void);
int nvn_dirty_wb_auto(int on);                                      // DM_NVN_WB_AUTO: on >= 0 sets the copying of hot blocks and returns their count; -1 reads the setting
int nvn_dirty_wb_ring_hot(const void *addr, size_t len);            // DM_NVN_WB_RING: a block of the range was written while read in place (census marks)
int nvn_dirty_wb_hot(const void *addr, size_t len);                 // DM_NVN_WB_COPY: a block of the range is hot (a write into it waited for the GPU)                                        // 1 once armed
extern _Thread_local int nvn_dirty_wb_nowait;                         // set on the thread that publishes fences: its writes never wait
void nvn_dirty_debug(const void *span, const void *addr, size_t len, uint64_t stamp, char *out, size_t n);   // diagnostics: the range and page states behind a span
