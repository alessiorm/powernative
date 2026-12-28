// Buffer textures (NVN_TEXTURE_TARGET_BUFFER) on the Vulkan replay. On NVN a buffer texture is a typed view of a pool's memory, read through a texture handle; the library's
// binding records say how a shader takes one:
//   - a texel buffer descriptor (UNIFORM_TEXEL_BUFFER, or STORAGE_TEXEL_BUFFER for an image slot): a VkBufferView over the placed guest memory, the segment's own buffer
//     (vka_mem.c), so it reads and writes the memory itself, in GPU order. Views are kept per (buffer, offset, range, format) and made again once a segment's buffer is
//     destroyed (vka_seg_gen); a view that goes is destroyed when the GPU is past the last fence reserved then (vka_after)
//   - a sampled image: the translator reads a 1D fetch it cannot tell from a buffer read as 2D at (x & 0x3FFF, x >> 14) (dm/third_party/ryujinx/README.md, the Mac host's
//     tbuf_as_2d), or as a 1D image. Vulkan cannot sample a buffer through an image descriptor, so the buffer is copied into an image of 16384-texel rows (or a 1D image) on
//     the GPU, from the same guest memory, outside the render pass and between full barriers: at its first use in a frame and again after a GPU write into its memory was
//     recorded since its last copy (vka_tbuf_wrote, from the texture code's write tracking, vka_tex.c gw_add), so it reads what the work before it wrote
// NVN starts a buffer texture at any texel; where the device takes a view only at multiples of its own alignment (V.tb_skip: Qualcomm's driver, 64 bytes), the view starts at
// the aligned offset below and the shader leaves out the elements in between (vka_spv_tbuf_skip, made with the shader's module; the count bound by vka_draw.c tb_skips)
// Unreal Engine 5 reads its per-object data in vertex shaders this way (Orbitals: the title screen's one plane read zeros and was never drawn, the background stayed black).
// Not done: a buffer texture bound as a storage image (its writes would have to go back to the memory); it reads and writes nothing (logged)
#include "vka.h"
#include "../nvn/nvn_mtl.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

uint64_t vka_frame(void);
void vka_mem_describe(uint64_t addr, char *out, size_t n);   // (vka_mem.c, diagnostics)
enum { ROW = 16384, NVIEW = 4096, NIMG = 4096, NBUCKET = 4096, IDLE = 300 };   // NVIEW: Orbitals' split-screen frame binds ~5,200 texel buffers over ~1,240 views

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

typedef struct { int id, format; uint64_t addr, bytes; uint32_t elems; vka_fmt f; } tb_t;
static int tb_of(int id, tb_t *t) {
    if (!vka_tex_id_buffer(id, &t->addr, &t->elems, &t->format) || !t->elems) return 0;
    if (!vka_fmt_of(t->format, &t->f)) return 0;   // (logged by vka_fmt_of)
    if (t->f.bw != 1 || t->f.bh != 1 || t->f.kind >= 3 || !t->f.bpb) { VRED_ONCE("buffer texture of NVN format %#x: not a plain colour format, not bound", t->format); return 0; }
    t->id = id; t->bytes = (uint64_t)t->elems * t->f.bpb;
    return 1;
}
// The buffer texture's storage as placed memory: [addr, addr + n) asked for first when it is not yet (a pool no command gave the GPU an address in is placed lazily, vka_mem.c
// mtl_pool_need: eight of Orbitals' small RGBA32F buffer textures, 3 to 96 elements, were left unbound after 2.5 minutes of play); the bytes placed from addr (vka_addr_run)
static VkDeviceSize tb_run(const tb_t *t, uint64_t n, VkBuffer *buf, VkDeviceSize *off) {
    VkDeviceSize r = vka_addr_run(t->addr, n, buf, off);
    if (r < n) { mtl_pool_need((const void *)(uintptr_t)t->addr, n, "a buffer texture"); r = vka_addr_run(t->addr, n, buf, off); }
    return r;
}
static int not_placed(const tb_t *t, const char *as) {
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) { char seg[400]; vka_mem_describe(t->addr, seg, sizeof seg);
        VRED("buffer texture ID %d (%u elements, format %#x) at %#llx: its %llu bytes are not in placed guest memory, it is not bound as a %s (%s)", t->id, t->elems, t->format,
             (unsigned long long)t->addr, (unsigned long long)t->bytes, as, seg); }
    return 0;
}

// ---------- Texel buffer views ----------
typedef struct { VkBuffer buf; VkDeviceSize off, range; VkFormat fmt; VkBufferView v; uint64_t last; } tview;
static tview g_v[NVIEW]; static int g_nv; static uint32_t g_vgen;
// The views by (buffer, offset, range, format): an open-addressing table of indices into g_v (+1, 0 empty), twice its size, rebuilt when a view is replaced or all go.
// A linear walk of the views cost Orbitals ~300 entries a binding at ~5,200 bindings a frame (as the per-submission list before: ~11 ms of 28.5 of the draws' recording)
enum { NHASH = 2 * NVIEW };
static uint16_t g_vh[NHASH];
static unsigned vh_of(VkBuffer buf, VkDeviceSize off, VkDeviceSize range, VkFormat fmt) {
    uint64_t x = (uint64_t)(uintptr_t)buf * 0x9e3779b97f4a7c15ull ^ off * 0xbf58476d1ce4e5b9ull ^ range * 0x94d049bb133111ebull ^ (uint64_t)fmt;
    x ^= x >> 31; return (unsigned)(x ^ x >> 17) & (NHASH - 1);
}
static void vh_put(int i) { unsigned h = vh_of(g_v[i].buf, g_v[i].off, g_v[i].range, g_v[i].fmt); while (g_vh[h]) h = (h + 1) & (NHASH - 1); g_vh[h] = (uint16_t)(i + 1); }
static void vh_rebuild(void) { memset(g_vh, 0, sizeof g_vh); for (int i = 0; i < g_nv; i++) vh_put(i); }
static int vh_find(VkBuffer buf, VkDeviceSize off, VkDeviceSize range, VkFormat fmt) {
    for (unsigned h = vh_of(buf, off, range, fmt); g_vh[h]; h = (h + 1) & (NHASH - 1)) {
        const tview *t = &g_v[g_vh[h] - 1];
        if (t->buf == buf && t->off == off && t->range == range && t->fmt == fmt) return g_vh[h] - 1;
    }
    return -1;
}
static void destroy_view(void *a) { vk.vkDestroyBufferView(V.dev, (VkBufferView)a, NULL); }
static void retire_view(VkBufferView v) { if (v) vka_retire(vka_exec_cur_fence(), destroy_view, (void *)v); }
// DM_VK_TBUF (live; A/B): 1 (default) binds buffer textures as above, 2 leaves the storage texel buffers unbound (shaders read buffer textures but write none), 0 binds none (as before)
static int tbuf_mode(void) { return VKA_ENV("DM_VK_TBUF", 1); }
// The view's format in the shader's numeric class (want: 0 float, 1 uint, 2 sint; vka_fmt.kind numbers them the same), at the buffer texture's texel size. A typed buffer
// the engine made with one format and a shader declares with another class (Unreal Engine's RWBuffer<uint> over a float buffer) is read and written as raw bits on NVN;
// a view of the texture's own format would convert them, and Orbitals' indirect dispatch arguments written that way hung the GPU at its level load
static VkFormat class_twin(const vka_fmt *f, int want) {
    if (want == f->kind) return f->vk;
    static const VkFormat tw[3][5] = {   // [class][size: 1, 2, 4, 8, 16 bytes]
        {VK_FORMAT_R8_UNORM, VK_FORMAT_R16_SFLOAT, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT},
        {VK_FORMAT_R8_UINT, VK_FORMAT_R16_UINT, VK_FORMAT_R32_UINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32A32_UINT},
        {VK_FORMAT_R8_SINT, VK_FORMAT_R16_SINT, VK_FORMAT_R32_SINT, VK_FORMAT_R32G32_SINT, VK_FORMAT_R32G32B32A32_SINT}};
    int b = f->bpb, s = b == 1 ? 0 : b == 2 ? 1 : b == 4 ? 2 : b == 8 ? 3 : b == 16 ? 4 : -1;
    return s < 0 || want < 0 || want > 2 ? VK_FORMAT_UNDEFINED : tw[want][s];
}
// The offsets a view of texels of bpb bytes may start at, as their divisor. Vulkan 1.3's rule (texel buffer alignment, core): a multiple of the alignment in bytes, or of one
// texel (a component for a 3-component format) where the device takes single-texel offsets; the guest segments carry both texel buffer usages, so both rules hold.
// minTexelBufferOffsetAlignment (64 on the Adreno 740) left Orbitals' buffer textures at offsets the game picks at run time unbound in some runs
static VkDeviceSize view_align(uint32_t bpb) {
    uint32_t tsz = bpb % 3 == 0 ? bpb / 3 : bpb;
    VkDeviceSize au = !V.tb_align_u ? V.props.limits.minTexelBufferOffsetAlignment : V.tb_single_u && tsz < V.tb_align_u ? tsz : V.tb_align_u;
    VkDeviceSize as_ = !V.tb_align_s ? V.props.limits.minTexelBufferOffsetAlignment : V.tb_single_s && tsz < V.tb_align_s ? tsz : V.tb_align_s;
    VkDeviceSize al = au > as_ ? au : as_;
    return al > V.tb_test ? al : V.tb_test;
}
// DM_VK_TBUF_ALIGN=<bytes> (restart, diagnostic): as if the device took views at multiples of that only, a power of two up to 256 (not below what it asks for): a device with
// single-texel offsets then runs what one without them runs
void vka_tbuf_init(void) {
    int t = VKA_ENV("DM_VK_TBUF_ALIGN", 0); V.tb_test = t > 0 && t <= 256 && !(t & (t - 1)) ? (uint32_t)t : 0;
    V.tb_skip = view_align(1) > 1;
    if (V.tb_skip) VLOG("texel buffer views start at multiples of %llu bytes%s: a buffer texture elsewhere is viewed from the one below, and its shaders leave out the elements before it",
                        (unsigned long long)view_align(1), V.tb_test ? " (DM_VK_TBUF_ALIGN)" : "");
}
// The bindings whose views may start early: single texel buffers of set 0. Task and mesh shaders are not rewritten: on such a device they are drawn through compute (vka_memu.c),
// whose forms have their own bindings (open: a buffer texture between two aligned offsets stays unbound there)
uint64_t vka_tbuf_mask(const dmsh_vk_entry *e, const dmsh_vk_bind *b) {
    uint64_t m = 0;
    if (!V.tb_skip || e->stage > DMSH_VK_STAGE_CS) return 0;
    for (unsigned i = 0; i < e->bind_count; i++)
        if (b[i].set == DMSH_VK_SET_DRAW && b[i].count <= 1 && (b[i].desc == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || b[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER))
            m |= 1ull << (b[i].binding % DMSH_VK_STAGE_BINDINGS);
    return m;
}
static uint64_t g_ref[256]; static _Atomic int g_nref;   // shaders with a module that reads its buffers from their first element on (vka_tbuf_refuse)
static int refused(uint64_t key) { int n = atomic_load_explicit(&g_nref, memory_order_acquire); for (int i = 0; i < n; i++) if (g_ref[i] == key) return 1; return n == 256; }
void vka_tbuf_refuse(uint64_t key) {
    pthread_mutex_lock(&g_mu);
    int n = atomic_load(&g_nref); if (n < 256 && !refused(key)) { g_ref[n] = key; atomic_store_explicit(&g_nref, n + 1, memory_order_release); }
    pthread_mutex_unlock(&g_mu);
}
VkBufferView vka_tbuf_view(int id, int writes, int want, uint64_t shader, int stage, unsigned binding, uint32_t *skip) {
    if (skip) *skip = 0;
    int mode = tbuf_mode(); if (!mode || (writes && mode == 2)) return VK_NULL_HANDLE;
    tb_t t;
    if (!tb_of(id, &t)) {
        // A single repeated draw can exhaust the log budget before the next shader runs.
        static _Thread_local struct { uint64_t shader; int stage, id; unsigned binding; } seen[8];
        static _Thread_local unsigned count;
        for (unsigned i = 0; i < count; i++)
            if (seen[i].shader == shader && seen[i].stage == stage && seen[i].binding == binding && seen[i].id == id)
                return VK_NULL_HANDLE;
        if (count < 8) {
            seen[count++] = (typeof(seen[0])){shader, stage, id, binding};
            VRED("texel buffer binding: texture ID %d is no buffer texture with storage: bound as null (shader %016llx stage %d binding %u, %s, frame %llu)",
                 id, (unsigned long long)shader, stage, binding, writes ? "storage" : "uniform", (unsigned long long)vka_frame());
        }
        return VK_NULL_HANDLE;
    }
    uint64_t max = V.props.limits.maxTexelBufferElements, n = t.elems < max ? t.elems : max;
    if (n < t.elems) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 4) VRED("buffer texture ID %d: %u elements, the device's texel buffers hold %llu: the rest reads as zero", id, t.elems, (unsigned long long)max); }
    VkDeviceSize range = (VkDeviceSize)n * t.f.bpb, off = 0; VkBuffer buf = VK_NULL_HANDLE;
    if (tb_run(&t, range, &buf, &off) < range) { not_placed(&t, "texel buffer"); return VK_NULL_HANDLE; }
    VkDeviceSize al = view_align(t.f.bpb), at = off, whole = range;   // (range: the game's buffer; whole: the view's, from at on)
    if (al > 1 && off % al) {
        uint32_t k = 0;   // the fewest texels back to an aligned offset (one has none when the buffer lies between two texels of the segment, or starts before it)
        if (skip && !refused(shader)) for (k = 1; k <= al && (off < (VkDeviceSize)k * t.f.bpb || (off - (VkDeviceSize)k * t.f.bpb) % al); k++) {}
        if (!k || k > al) {
            static _Atomic int c; if (atomic_fetch_add(&c, 1) < 8)
                VRED("buffer texture ID %d at %#llx: offset %#llx in its segment is not a multiple of the device's texel buffer alignment %llu%s: not bound (shader %016llx stage %d binding %u)", id,
                     (unsigned long long)t.addr, (unsigned long long)off, (unsigned long long)al, k ? ", nor whole texels past one" : ", and the shader leaves no elements out", (unsigned long long)shader, stage, binding);
            return VK_NULL_HANDLE;
        }
        *skip = k; at = off - (VkDeviceSize)k * t.f.bpb; whole = (n + k < max ? n + k : max) * t.f.bpb;
        static _Atomic int c; if (!atomic_fetch_add(&c, 1)) VLOG("buffer textures between two aligned offsets (%llu bytes): viewed from the one below, the shader leaves the first elements out (first: texture ID %d, offset %#llx, %u elements)",
                                                                 (unsigned long long)al, id, (unsigned long long)off, k);
    }
    VkFormat fmt = class_twin(&t.f, want);   // (an sRGB format's raw twin: a texel buffer has no sRGB decode)
    if (!fmt) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("buffer texture ID %d: no format of the shader's class %d at %u bytes a texel: not bound", id, want, t.f.bpb); return VK_NULL_HANDLE; }
    if (writes) { extern _Thread_local uint64_t vka_gw_key; vka_gw_key = 0xC0B3000000000000ull | (uint64_t)(uint32_t)id; }   // DM_NVN_WB=2/3: a buffer texture stored to (tag C0B3, its ID)
    else { int nvn_dirty_wb_active(void); void nvn_dirty_wb_read_k(const void *, size_t, uint64_t, int); uint64_t vka_sub_n(void);
           if (nvn_dirty_wb_active()) nvn_dirty_wb_read_k((const void *)(uintptr_t)t.addr, (size_t)range, vka_sub_n(), 7 /* WBK_TEXBUF */); }   // DM_NVN_WB: a buffer texture read in place
    if (writes) vka_tex_gw_opaque(t.addr, range);   // the shader may store into the memory: images over it are uploaded again (vka_tex.c)
    uint64_t now = vka_frame();
    pthread_mutex_lock(&g_mu);
    uint32_t gen = atomic_load(&vka_seg_gen);
    if (gen != g_vgen) { for (int i = 0; i < g_nv; i++) retire_view(g_v[i].v); g_nv = 0; g_vgen = gen; memset(g_vh, 0, sizeof g_vh); }
    int hit = vh_find(buf, at, whole, fmt);
    if (hit >= 0) { g_v[hit].last = now; VkBufferView v = g_v[hit].v; pthread_mutex_unlock(&g_mu); return v; }
    pthread_mutex_unlock(&g_mu);
    VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, fmt, &fp);   // (only for a view not made yet: a driver call)
    VkFormatFeatureFlags need = writes ? VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT : VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT;
    if (!(fp.bufferFeatures & need)) {
        static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8)
            VRED("buffer texture ID %d: VkFormat %d is not a %s texel buffer format on this device: not bound", id, fmt, writes ? "storage" : "uniform");
        return VK_NULL_HANDLE;
    }
    pthread_mutex_lock(&g_mu);
    if (atomic_load(&vka_seg_gen) != g_vgen || (hit = vh_find(buf, at, whole, fmt)) >= 0) {   // (the segments changed, or another thread made it meanwhile)
        VkBufferView v = hit >= 0 ? g_v[hit].v : VK_NULL_HANDLE; if (hit >= 0) g_v[hit].last = now; pthread_mutex_unlock(&g_mu); return v;
    }
    VkBufferViewCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, .buffer = buf, .format = fmt, .offset = at, .range = whole};
    VkBufferView v = VK_NULL_HANDLE; VkResult r = vk.vkCreateBufferView(V.dev, &ci, NULL, &v);
    if (r) { pthread_mutex_unlock(&g_mu); static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("buffer texture ID %d: vkCreateBufferView (VkFormat %d, %llu bytes) failed (%d): not bound", id, fmt, (unsigned long long)range, r); return VK_NULL_HANDLE; }
    int slot = g_nv < NVIEW ? g_nv++ : -1, replaced = slot < 0;
    if (replaced) { slot = 0; for (int i = 1; i < NVIEW; i++) if (g_v[i].last < g_v[slot].last) slot = i; retire_view(g_v[slot].v); }
    g_v[slot] = (tview){buf, at, whole, fmt, v, now};
    if (replaced) vh_rebuild(); else vh_put(slot);
    static int noted; if (!noted++) VLOG("buffer textures: bound as texel buffers over guest memory (first: texture ID %d, %u elements, VkFormat %d)", id, t.elems, fmt);
    pthread_mutex_unlock(&g_mu);
    return v;
}

// ---------- Images of buffer textures ----------
// Kept by address, size, format and shape, found by a hash (Asterwake 2.0.0; 256 in a list before). A frame can read hundreds of buffer textures: with fewer images than it
// reads, nearly every draw dropped one and made another, with its memory, its copy and the render pass ended for it. Over DM_VK_TBUF_IMAGES the longest unread goes, but none
// read in this frame; over DM_VK_TBUF_IMAGES_MB none read in this frame or the one before; unread for IDLE frames they go at the sweep (vka_tbuf_frame). Their memory is
// the shared image blocks' (vka_imgmem.c): thousands of allocations of their own would run into maxMemoryAllocationCount
typedef struct { uint64_t addr, bytes, last, copied_frame; uint32_t elems, w, h; int format, is2d, laid, dirty, next; VkImage img; vka_imem m; VkImageView v; } timg;
static timg g_i[NIMG]; static _Atomic int g_ni;
static uint64_t g_ibytes;   // (g_mu held) the images' memory: the sum of img_mem
static struct { uint64_t lo, hi; } g_ir[NIMG];   // each image's memory range, for vka_tbuf_wrote
static int g_ih[NBUCKET];   // index + 1 of a bucket's first image, 0 = none
static uint64_t img_mem(const vka_imem *m) { return m->blk ? (uint64_t)m->units * 256 : m->size; }
static int *bucket(uint64_t addr, uint32_t elems, int format, int is2d) {
    return &g_ih[(addr ^ (uint64_t)elems << 40 ^ (uint64_t)(uint32_t)format << 8 ^ (uint64_t)is2d) * 0x9E3779B97F4A7C15ull >> 52];   // (12 bits: NBUCKET)
}
static void img_link(int i) { int *b = bucket(g_i[i].addr, g_i[i].elems, g_i[i].format, g_i[i].is2d); g_i[i].next = *b; *b = i + 1; g_ir[i].lo = g_i[i].addr; g_ir[i].hi = g_i[i].addr + g_i[i].bytes; }
static void img_unlink(int i) { int *b = bucket(g_i[i].addr, g_i[i].elems, g_i[i].format, g_i[i].is2d); while (*b && *b != i + 1) b = &g_i[*b - 1].next; if (*b) *b = g_i[i].next; }
void vka_tbuf_wrote(uint64_t addr, uint64_t n) {
    if (!atomic_load_explicit(&g_ni, memory_order_relaxed)) return;
    pthread_mutex_lock(&g_mu);
    for (int i = 0, k = g_ni; i < k; i++) if (addr < g_ir[i].hi && g_ir[i].lo < addr + n) g_i[i].dirty = 1;
    pthread_mutex_unlock(&g_mu);
}
static void destroy_img(void *a) {
    timg *x = a;
    if (x->v) vk.vkDestroyImageView(V.dev, x->v, NULL);
    if (x->img) vk.vkDestroyImage(V.dev, x->img, NULL);
    vka_imem_free(&x->m);   // after the image
    free(x);
}
static int img_drop(int i) {   // (g_mu held; the last image takes its place) 0 = no memory for the record its destruction waits in: it stays
    timg *c = malloc(sizeof *c); if (!c) return 0;
    int e = g_ni - 1;
    *c = g_i[i]; img_unlink(i); g_ibytes -= img_mem(&c->m);
    vka_retire(vka_fence_last() + 1, destroy_img, c);   // (after the submission being recorded; the sweep is not on the replay thread, so not vka_exec_cur_fence)
    if (i != e) { img_unlink(e); g_i[i] = g_i[e]; img_link(i); }
    g_ni = e; return 1;
}
static int img_max(void) { int n = VKA_ENV("DM_VK_TBUF_IMAGES", NIMG); return n < 1 ? 1 : n > NIMG ? NIMG : n; }
static uint64_t img_max_bytes(void) { int s = VKA_ENV("DM_VK_RAM_SAVER", 0), mb = VKA_ENV("DM_VK_TBUF_IMAGES_MB", s >= 2 ? 64 : s > 0 ? 128 : 256); return (uint64_t)(mb < 1 ? 1 : mb) << 20; }
// Room under both limits for n more images and need more bytes: the longest unread go
static void img_fit(int n, uint64_t need, uint64_t fr) {   // (g_mu held)
    static uint64_t none[2];   // for each rule ([1]: over the count) the frame that found none to go: the list is not searched again in it
    int max = img_max(), cnt; uint64_t maxb = img_max_bytes();
    while ((cnt = g_ni + n > max) || g_ibytes + need > maxb) {
        int o = -1; if (none[cnt] != fr) for (int i = 0; i < g_ni; i++) if (g_i[i].last + !cnt < fr && (o < 0 || g_i[i].last < g_i[o].last)) o = i;
        if (o < 0 || !img_drop(o)) { none[cnt] = fr; return; }
    }
}
void vka_tbuf_frame(uint64_t fr) {
    static uint64_t swept;
    if (!atomic_load_explicit(&g_ni, memory_order_relaxed)) return;
    pthread_mutex_lock(&g_mu);
    if (fr - swept >= 60) { swept = fr; for (int i = g_ni - 1; i >= 0; i--) if (g_i[i].last + IDLE < fr) img_drop(i); img_fit(0, 0, fr); }
    pthread_mutex_unlock(&g_mu);
}
// The image shapes a buffer texture can be read as: 2D (rows of ROW texels) or 1D, no array, multisample or depth compare
static int shape(uint8_t dim, int *is2d) {
    if (dim & (DMSH_VK_DIM_ARRAY | DMSH_VK_DIM_MS | DMSH_VK_DIM_DEPTH)) return 0;
    int d = dim & DMSH_VK_DIM_MASK;
    if (d == 0 || d == 1) { *is2d = d == 1; return 1; }
    return 0;
}
static timg *img_find(const tb_t *t, int is2d) {   // (g_mu held)
    for (int i = *bucket(t->addr, t->elems, t->format, is2d); i; i = g_i[i - 1].next) { timg *x = &g_i[i - 1]; if (x->addr == t->addr && x->elems == t->elems && x->format == t->format && x->is2d == is2d) return x; }
    return NULL;
}
static timg *img_make(const tb_t *t, int is2d) {   // (g_mu held)
    uint32_t w, h;
    if (is2d) {
        w = t->elems < ROW ? t->elems : ROW; h = (t->elems + ROW - 1) / ROW;
        if (w > V.props.limits.maxImageDimension2D || h > V.props.limits.maxImageDimension2D) { VRED_ONCE("buffer texture of %u elements read as 2D rows of %d: larger than the device's 2D images, not bound", t->elems, ROW); return NULL; }
    } else {
        w = t->elems; h = 1;
        if (w > V.props.limits.maxImageDimension1D) { w = V.props.limits.maxImageDimension1D; VRED_ONCE("buffer texture of %u elements read as a 1D image: only its first %u (the device's 1D images)", t->elems, w); }
    }
    uint64_t fr = vka_frame();
    img_fit(1, 0, fr);   // (before the new image's memory is taken)
    if (g_ni >= img_max()) { VRED_ONCE("buffer texture ID %d: the %d images kept (DM_VK_TBUF_IMAGES) are all read in this frame: no image for it, not bound", t->id, (int)g_ni); return NULL; }
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = t->f.vk != t->f.view ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0, .imageType = is2d ? VK_IMAGE_TYPE_2D : VK_IMAGE_TYPE_1D,
                            .format = t->f.vk, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    timg x = {t->addr, t->bytes, 0, 0, t->elems, w, h, t->format, is2d, 0, 1, 0, VK_NULL_HANDLE, {0}, VK_NULL_HANDLE};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &x.img);
    if (!r) {
        VkMemoryRequirements mr; vk.vkGetImageMemoryRequirements(V.dev, x.img, &mr);
        uint32_t ty = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0); if (ty == UINT32_MAX) ty = vka_mem_type(mr.memoryTypeBits, 0, 0);
        r = ty == UINT32_MAX ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vka_imem_bind(x.img, ty, &mr, &x.m);
    }
    if (!r) {
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = x.img, .viewType = is2d ? VK_IMAGE_VIEW_TYPE_2D : VK_IMAGE_VIEW_TYPE_1D, .format = t->f.view,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        r = vk.vkCreateImageView(V.dev, &vi, NULL, &x.v);
    }
    if (r) {
        static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("buffer texture ID %d (%u elements, VkFormat %d): its %s image %ux%u could not be made (%d): not bound", t->id, t->elems, t->f.vk, is2d ? "2D" : "1D", w, h, r);
        x.laid = 0; timg *c = malloc(sizeof *c); if (c) { *c = x; destroy_img(c); }
        return NULL;
    }
    uint64_t mem = img_mem(&x.m);
    img_fit(0, mem, fr);
    if (g_ibytes + mem > img_max_bytes()) VRED_ONCE("buffer textures: the %d images read in this frame or the one before (%.1f MiB) and %.1f MiB more are over DM_VK_TBUF_IMAGES_MB: they stay",
                                                    (int)g_ni, g_ibytes / 1048576.0, mem / 1048576.0);
    int slot = g_ni++;
    g_i[slot] = x; img_link(slot); g_ibytes += mem;
    return &g_i[slot];
}
// DM_VK_TBUF_RECOPY=1 (diagnostic, live): each dispatch copies the memory again (vka_tbuf_recopy, from vka_draw.c), to tell a copy that missed a write from a wrong read
int vka_tbuf_recopy(void) { return VKA_ENV("DM_VK_TBUF_RECOPY", 0) != 0; }
static int g_force;   // (the replay thread: a refresh from a dispatch under DM_VK_TBUF_RECOPY)
void vka_tbuf_refresh_force(int id, uint8_t dim, VkCommandBuffer cb) { g_force = 1; vka_tbuf_refresh(id, dim, cb); g_force = 0; }
int vka_tbuf_pending(int id, uint8_t dim) {
    tb_t t; int is2d;
    if (!vka_tex_id_is_buffer(id) || !tbuf_mode() || !shape(dim, &is2d) || !tb_of(id, &t)) return 0;
    pthread_mutex_lock(&g_mu);
    const timg *x = img_find(&t, is2d);
    int p = !x || x->copied_frame != vka_frame() || x->dirty;
    pthread_mutex_unlock(&g_mu);
    return p;
}
void vka_tbuf_refresh(int id, uint8_t dim, VkCommandBuffer cb) {
    tb_t t; int is2d;
    if (!cb || !tb_of(id, &t)) return;
    if (!shape(dim, &is2d)) { VRED_ONCE("buffer texture ID %d read as an image of shape %#x (not 1D or 2D): not bound", id, dim); return; }
    { VkBuffer b; VkDeviceSize o; tb_run(&t, t.elems * t.f.bpb, &b, &o); }   // (placed before g_mu: the image copies at most its elements)
    pthread_mutex_lock(&g_mu);
    timg *x = img_find(&t, is2d); if (!x) x = img_make(&t, is2d);
    uint64_t fr = vka_frame();
    if (!x || (x->copied_frame == fr && !x->dirty && !g_force)) { pthread_mutex_unlock(&g_mu); return; }
    uint64_t n = is2d ? t.elems : x->w, bytes = n * t.f.bpb;
    VkBuffer buf = VK_NULL_HANDLE; VkDeviceSize off = 0;
    if (vka_addr_run(t.addr, bytes, &buf, &off) < bytes) { pthread_mutex_unlock(&g_mu); not_placed(&t, "sampled image"); return; }
    if (off % t.f.bpb) {
        pthread_mutex_unlock(&g_mu); static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8)
            VRED("buffer texture ID %d at %#llx: offset %#llx in its segment is not a multiple of its texel size (%u): not copied into its image", id, (unsigned long long)t.addr, (unsigned long long)off, t.f.bpb);
        return;
    }
    vka_barrier(cb);   // the work recorded before (stores into the memory) before the copy reads it
    if (!x->laid) {
        VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                  .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = x->img,
                                  .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        x->laid = 1;
    }
    VkBufferImageCopy rg[2]; uint32_t nr = 0;
    if (is2d) {
        uint32_t full = t.elems / ROW, rem = t.elems % ROW;
        if (full) rg[nr++] = (VkBufferImageCopy){off, ROW, full, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {ROW, full, 1}};
        if (rem) rg[nr++] = (VkBufferImageCopy){off + (VkDeviceSize)full * ROW * t.f.bpb, rem, 1, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, (int32_t)full, 0}, {rem, 1, 1}};
    } else rg[nr++] = (VkBufferImageCopy){off, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {x->w, 1, 1}};
    vk.vkCmdCopyBufferToImage(cb, buf, x->img, VK_IMAGE_LAYOUT_GENERAL, nr, rg);
    vka_barrier(cb);   // the copy before the reads
    x->copied_frame = fr; x->dirty = 0; x->last = fr;
    static int noted; if (!noted++) VLOG("buffer textures: read as %s images, copied from guest memory on the GPU at their first use in a frame and after GPU writes (first: texture ID %d, %u elements, VkFormat %d)",
                                         is2d ? "2D (16384-texel rows)" : "1D", id, t.elems, t.f.vk);
    pthread_mutex_unlock(&g_mu);
}
VkImageView vka_tbuf_image_view(int id, uint8_t dim) {
    tb_t t; int is2d;
    if (!shape(dim, &is2d) || !tb_of(id, &t)) return VK_NULL_HANDLE;
    pthread_mutex_lock(&g_mu);
    timg *x = img_find(&t, is2d); VkImageView v = VK_NULL_HANDLE;
    if (x && x->copied_frame) { x->last = vka_frame(); v = x->v; }
    pthread_mutex_unlock(&g_mu);
    return v;
}
