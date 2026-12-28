// Metal execution layer of the NVN null device (C interface): memory pool = zero-copy MTLBuffer, submit = MTLCommandBuffer, sync = MTLSharedEvent.
// Ordering convention (to avoid repeating the GO_MAP_SHARE corrupted-picture mistake of the x86 route): every visible effect of "GPU completion" (sync object ready, event values, counters)
// happens only after the Metal command buffer has actually completed; CPU-side waits look only at the completed value of the MTLSharedEvent.
#pragma once
#include "nvn_cmdindex.h"
#include <stdint.h>
#include <stddef.h>

void mtl_init(void);
void mtl_vbuf_stats(uint64_t *resolve, uint64_t *reuse, uint64_t *set, uint64_t *skip, uint64_t *copies, uint64_t *copy_bytes);
void mtl_set_depth_zero(int on);          // NVN depth mode: 1 = near is 0 (D3D / Metal), 0 = near is -w (GL, NVN's default); picks the vertex shaders' entry point (see shader_load in nvn_mtl.m)
void mtl_set_origin_lower_left(int on);   // NVN window origin: 1 = lower left (GL, NVN's default), 0 = upper left (D3D / Metal); see nvn_mtl.m
void mtl_set_queue_origin_lower_left(int on); // Raster flip captured at NVN queue creation; selected under the submit lock.
void bf_want_note(const char *key);

// Memory pool: [mem, mem+size) is expanded outward to page boundaries to build a zero-copy buffer; look up the buffer and offset by GPU address (= CPU address)
void mtl_pool_add(const void *mem, uint64_t size);
void mtl_pool_addressed(const void *mem, uint64_t size);   // the game holds a GPU address in this range, so raw global memory may reach it
void mtl_pool_del(const void *mem);
// The GPU is given an address in [addr, addr+len) (a buffer, a pool's or a texture's address, a linear texture): the Vulkan replay places the pools there that it has not placed
// yet, or the parts of a large pool that [addr, addr+len) touches (vka_mem.c; why names the ask in its log lines); Metal wraps every pool at mtl_pool_add, so this is a no-op there
void mtl_pool_need(const void *addr, uint64_t len, const char *why);
void mtl_pool_place(const void *addr, uint64_t len, const char *why);   // as mtl_pool_need for a range the GPU never needs in one piece (a texture's storage): its parts are placed, never joined (vka_mem.c)
// The pool's own address: mtl_addr_noplace() 1 = a pool placed by parts is not placed whole for it (vka_mem.c; the profile's low_ram_addr_noplace, DM_VK_ADDR_NOPLACE);
// mtl_pool_by_parts(addr, size, &first) 1 = the registered pool with exactly this start and size is placed by parts and not wholly placed yet, first = its first such ask
// (no such pool, or two with that range: 0). Metal: 0 (every pool is a buffer already)
int mtl_addr_noplace(void);
int mtl_pool_by_parts(const void *addr, uint64_t size, int *first);
int nvn_shader_pools_deferred(void);                 // hle_nvn.c "Shader-code pools": 1 = SHADER_CODE pools are not placed for their address (DM_VK_PLACE_SHADER_POOLS=0)
int nvn_shader_code_readable(uint64_t a, uint64_t n);   // hle_nvn.c: [a, a+n) lies in one live shader-code pool of its table (read on the CPU as guest memory)
// memory pool Finalize: evict the textures built on this pool (pool object address) from the storage-sharing table
void mtl_alias_drop_pool(const void *pool);
// physical memory pool Finalize: the shared placement sparse tiles of its memory go back once no texture maps them (sp_release)
void mtl_sp_phys_gone(const void *mem, uint64_t size);
int mtl_addr(uint64_t addr, uint64_t len, void **buf, uint64_t *off);   // 1 on success; buf is a (__bridge) id<MTLBuffer>
int mtl_addr_known(uint64_t addr, uint64_t len);   // 1 when the range lies in one memory pool (as mtl_addr finds it); does not make the pool resident

typedef struct {
    uint32_t pso, cps, shaders, dss;
    uint32_t view_nonnull, view_slots, live_tex, sview_nonnull;
    uint32_t pools;
    uint64_t pool_adds;
    uint32_t c1_bufs; uint64_t c1_alloc, c1_data;   // Shader c1 constant segment: buffer count (4 MiB banks, dedicated 64 KiB slices inside them), allocated bytes, actual bytes
} mtl_res_count;
void mtl_res_counts(uint32_t tick, const char *why);   // Print one line of resource counts (the host calls it per tick / event, see dm_res_report_register in dm.h)
void mtl_res_snapshot(mtl_res_count *out);

// One submit: begin -> several operations -> commit (returns the fence value at which this submit completes)
void mtl_prepare(void);                                // the first submission's prepare step (prewarm, pipeline prebuild): no GPU work, called outside the graphics gate
void mtl_sub_begin(void);
void mtl_queue_activate(uint64_t serial);              // submit lock held: restore this queue's persistent GPU state
void mtl_queue_forget(uint64_t serial);                // finalize: discard its state, including guest object pointers
void mtl_sub_copy(uint64_t src, uint64_t dst, uint64_t n);               // Buffer copy in GPU ordering
void mtl_sub_event(volatile uint32_t *val, uint32_t mode, uint32_t v);   // Write the event value after completion (0 write / 1 add)
void mtl_sub_counter(uint64_t addr, uint32_t type);                       // Write the counter record after completion
uint64_t mtl_sub_commit(void);
int mtl_sub_keep(void *block, const nvn_cmdindex *index);                       // before mtl_sub_commit: 1 = the backend frees the submission's record block (malloc'd, hle_nvn.c rec_linear) once it has replayed it; 0 = the caller frees it after the commit

uint64_t mtl_completed_fence(void);                 // Completed physical submissions, including CPU-visible post effects
uint64_t mtl_last_fence(void);                       // Fence value of the most recent submit (0 = never submitted)
uint64_t mtl_acquire_fence(uint64_t presented);       // The fence a window acquire sync waits for (presented: the last fence reserved when that image was last presented); weak default in hle_nvn.c: mtl_last_fence()
void mtl_queue_wait_fence(uint64_t serial, uint64_t fence);   // QueueWaitSync on a fenced sync: that queue's later work runs after the fence's submission (weak no-op in hle_nvn.c; vka_worker.c on Android)
int mtl_queue_wait_present(uint64_t serial, uint64_t ticket);   // QueueWaitSync on an acquire sync whose texture's previous present was not handed to the GPU yet: that queue's later work runs after it (1: queued; weak 0 in hle_nvn.c: the caller waits on the CPU; vka_worker.c on Android)
void mtl_event_cpu_signal(void);                     // EventSignal wrote an event word on the CPU: a queue waiting for it may go on (weak no-op in hle_nvn.c; vka_worker.c on Android)
int mtl_wait(uint64_t fence, uint64_t timeout_ns);   // Returns 1 when the GPU has completed up to fence, 0 on timeout
int mtl_wait_acq(uint64_t fence, uint64_t timeout_ns);   // the same for a sync WindowAcquireTexture handed out (its own line in the wait ledger, DM_NVN_WAITS)
void mtl_finish(void);                               // Wait for all submitted commands to complete
void mtl_drain(void);                                // Wait for all commands on the queue (including presents) to complete: submit an empty command buffer and wait for it
void mtl_xv_window_tex(uint64_t serial);   // Register a window (swapchain) texture: the cross-submit validity ledger never collects it
// External producers (the Vulkan layer, dm/gfx/vk): the shared Metal device; a serial for one of their textures; present it once their event reaches ev_val (ticket for mtl_present_wait)
void *mtl_device(void);
void *mtl_device_classic(void);   // the same for a layer that draws only on classic queues: a device without Metal 4 (a virtual Mac) starts too, and its presents are dropped
uint64_t mtl_ext_tex(void *tex);
uint64_t mtl_present_ext(uint64_t serial, double period, void *ev, uint64_t ev_val, const int crop[4]);   // crop: x, y, w, h of the texture to show (NULL = all of it)
void mtl_present_layer(uint32_t w, uint32_t h);   // a sized vi layer (hle_vi.c): the picture's shape instead of the display's 16:9
void mtl_present_screen(uint32_t w, uint32_t h);   // a screen taller than 16:9 (loader.c, DM_SCREEN_ASPECT): the picture's shape for a texture of that shape
void mtl_present_wait(uint64_t ticket);   // as in nvn_obj.h: wait until that present has been handed to the GPU
