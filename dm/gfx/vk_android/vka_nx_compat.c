// The Vulkan replay's answers to the Metal-side calls nxnative added after BananaNative's base (merge of nxnative 028a263, 2026-11-08):
// queue replay (nvn_queue.inc), texture and program retention, pool address bookkeeping. Each says what it does on Android.
#include "vka.h"

uint64_t mtl_completed_fence(void) { return vka_done(); }   // submissions the GPU finished (vka_dev.c completion thread)

// Retention of programs and textures while a queued command buffer still names them: the Vulkan replay records what it needs when it encodes
// shortcut: no reference counts; a program or texture finalized while a later queue replay still names it is read after the game freed it. Upgrade if nvn_queue.inc ever replays late on Android
void mtl_prog_snapshot(prog_t *copy, const prog_t *source) { *copy = *source; }
void mtl_prog_unpin(prog_t *p) { (void)p; }
void mtl_prog_forget(const prog_t *p) { (void)p; }   // the replay binds programs per draw from the recorded state: no saved bindings to drop
void mtl_tex_pin(uint64_t serial) { (void)serial; }
void mtl_tex_unpin(uint64_t serial) { (void)serial; }

// A registered texture the CPU rewrote after its first use: uploaded again from its storage, as tex_dirty_upload does on Android (vka_tex.c)
int mtl_tex_cpu_rewritten(const tex_t *t) { mtl_tex_cpu_written(t); return MTL_REWRITE_UPLOADED; }
void mtl_tex_gpu_written(const tex_t *t) { (void)t; }   // the GPU-write span bookkeeping is Metal's; the Vulkan replay tracks GPU writes in its own images

// Raw global memory's pool bookkeeping is Metal's (nvn_mtl.m g_addr): the Vulkan replay places pools when the GPU is given an address (vka_mem)
void mtl_pool_addressed(const void *mem, uint64_t size) { (void)mem; (void)size; }
int mtl_addr_known(uint64_t addr, uint64_t len) { (void)addr; (void)len; return 1; }
void mtl_sp_phys_gone(const void *mem, uint64_t size) { (void)mem; (void)size; }

int mtl_probe_ramp_on(void) { return 0; }        // the frame-step probe's ramp (Metal's DM_FSTEP_PROBE_RAMP): off
void mtl_present_layer(uint32_t w, uint32_t h) { (void)w; (void)h; }   // the picture keeps its 16:9 placement on Android
void dm_gfx_restop(void) { LOG("restop: the residency report is Metal's (not on Android)"); }
void nvn_cap_queue(uint64_t serial, int waits) { (void)serial; (void)waits; }   // capture of queue waits (nvn_capture.c on the Mac)
