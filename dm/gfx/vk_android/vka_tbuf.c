// Buffer textures (NVN_TEXTURE_TARGET_BUFFER) on the Vulkan replay. On NVN a buffer texture is a typed view of a pool's memory, read through a texture handle; the library's
// binding records say how a shader takes one:
//   - a texel buffer descriptor (UNIFORM_TEXEL_BUFFER, or STORAGE_TEXEL_BUFFER for an image slot): a VkBufferView over the placed guest memory, the segment's own buffer
//     (vka_mem.c), so it reads and writes the memory itself, in GPU order. Views are kept per (buffer, offset, range, format) and made again once a segment's buffer is
//     destroyed (vka_seg_gen); a view that goes is destroyed when the GPU is past the last fence reserved then (vka_after)
//   - a sampled image: the translator reads a 1D fetch it cannot tell from a buffer read as 2D at (x & 0x3FFF, x >> 14) (dm/third_party/ryujinx/README.md, the Mac host's
//     tbuf_as_2d), or as a 1D image. Vulkan cannot sample a buffer through an image descriptor, so the buffer is copied into an image of 16384-texel rows (or a 1D image) on
//     the GPU, from the same guest memory, outside the render pass and between full barriers: at its first use in a frame and again after a GPU write into its memory was
//     recorded since its last copy (vka_tbuf_wrote, from the texture code's write tracking, vka_tex.c gw_add), so it reads what the work before it wrote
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
enum { ROW = 16384, NVIEW = 4096, NIMG = 256 };   // NVIEW: Orbitals' split-screen frame binds ~5,200 texel buffers over ~1,240 views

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
static void retire_view(VkBufferView v) { if (v) vka_after(vka_fence_last(), destroy_view, (void *)v); }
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
VkBufferView vka_tbuf_view(int id, int writes, int want) {
    int mode = tbuf_mode(); if (!mode || (writes && mode == 2)) return VK_NULL_HANDLE;
    tb_t t;
    if (!tb_of(id, &t)) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("texel buffer binding: texture ID %d is no buffer texture with storage: bound as null", id); return VK_NULL_HANDLE; }
    uint64_t max = V.props.limits.maxTexelBufferElements, n = t.elems < max ? t.elems : max;
    if (n < t.elems) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 4) VRED("buffer texture ID %d: %u elements, the device's texel buffers hold %llu: the rest reads as zero", id, t.elems, (unsigned long long)max); }
    VkDeviceSize range = (VkDeviceSize)n * t.f.bpb, off = 0; VkBuffer buf = VK_NULL_HANDLE;
    if (tb_run(&t, range, &buf, &off) < range) { not_placed(&t, "texel buffer"); return VK_NULL_HANDLE; }
    // Vulkan 1.3's rule (texel buffer alignment, core): a multiple of the alignment in bytes, or of one texel (a component for a 3-component format) where the device takes
    // single-texel offsets; the guest segments carry both texel buffer usages, so both rules hold. minTexelBufferOffsetAlignment (64 on the Adreno 740) left Orbitals' buffer
    // textures at offsets the game picks at run time unbound in some runs
    uint32_t tsz = t.f.bpb % 3 == 0 ? t.f.bpb / 3 : t.f.bpb;
    VkDeviceSize au = !V.tb_align_u ? V.props.limits.minTexelBufferOffsetAlignment : V.tb_single_u && tsz < V.tb_align_u ? tsz : V.tb_align_u;
    VkDeviceSize as_ = !V.tb_align_s ? V.props.limits.minTexelBufferOffsetAlignment : V.tb_single_s && tsz < V.tb_align_s ? tsz : V.tb_align_s;
    VkDeviceSize al = au > as_ ? au : as_;
    if (al > 1 && off % al) {
        static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8)
            VRED("buffer texture ID %d at %#llx: offset %#llx in its segment is not a multiple of the device's texel buffer alignment %llu: not bound", id, (unsigned long long)t.addr, (unsigned long long)off, (unsigned long long)al);
        return VK_NULL_HANDLE;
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
    int hit = vh_find(buf, off, range, fmt);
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
    if (atomic_load(&vka_seg_gen) != g_vgen || (hit = vh_find(buf, off, range, fmt)) >= 0) {   // (the segments changed, or another thread made it meanwhile)
        VkBufferView v = hit >= 0 ? g_v[hit].v : VK_NULL_HANDLE; if (hit >= 0) g_v[hit].last = now; pthread_mutex_unlock(&g_mu); return v;
    }
    VkBufferViewCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, .buffer = buf, .format = fmt, .offset = off, .range = range};
    VkBufferView v = VK_NULL_HANDLE; VkResult r = vk.vkCreateBufferView(V.dev, &ci, NULL, &v);
    if (r) { pthread_mutex_unlock(&g_mu); static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("buffer texture ID %d: vkCreateBufferView (VkFormat %d, %llu bytes) failed (%d): not bound", id, fmt, (unsigned long long)range, r); return VK_NULL_HANDLE; }
    int slot = g_nv < NVIEW ? g_nv++ : -1, replaced = slot < 0;
    if (replaced) { slot = 0; for (int i = 1; i < NVIEW; i++) if (g_v[i].last < g_v[slot].last) slot = i; retire_view(g_v[slot].v); }
    g_v[slot] = (tview){buf, off, range, fmt, v, now};
    if (replaced) vh_rebuild(); else vh_put(slot);
    static int noted; if (!noted++) VLOG("buffer textures: bound as texel buffers over guest memory (first: texture ID %d, %u elements, VkFormat %d)", id, t.elems, fmt);
    pthread_mutex_unlock(&g_mu);
    return v;
}

// ---------- Images of buffer textures ----------
typedef struct { uint64_t addr, bytes, last, copied_frame; uint32_t elems, w, h; int format, is2d, laid, dirty; VkImage img; VkDeviceMemory mem; VkImageView v; } timg;
static timg g_i[NIMG]; static _Atomic int g_ni;
void vka_tbuf_wrote(uint64_t addr, uint64_t n) {
    if (!atomic_load_explicit(&g_ni, memory_order_relaxed)) return;
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < g_ni; i++) if (addr < g_i[i].addr + g_i[i].bytes && g_i[i].addr < addr + n) g_i[i].dirty = 1;
    pthread_mutex_unlock(&g_mu);
}
static void destroy_img(void *a) {
    timg *x = a;
    if (x->v) vk.vkDestroyImageView(V.dev, x->v, NULL);
    if (x->img) vk.vkDestroyImage(V.dev, x->img, NULL);
    if (x->mem) vk.vkFreeMemory(V.dev, x->mem, NULL);
    free(x);
}
static void retire_img(const timg *x) { timg *c = malloc(sizeof *c); if (!c) return; *c = *x; vka_after(vka_fence_last(), destroy_img, c); }
// The image shapes a buffer texture can be read as: 2D (rows of ROW texels) or 1D, no array, multisample or depth compare
static int shape(uint8_t dim, int *is2d) {
    if (dim & (DMSH_VK_DIM_ARRAY | DMSH_VK_DIM_MS | DMSH_VK_DIM_DEPTH)) return 0;
    int d = dim & DMSH_VK_DIM_MASK;
    if (d == 0 || d == 1) { *is2d = d == 1; return 1; }
    return 0;
}
static timg *img_find(const tb_t *t, int is2d) {   // (g_mu held)
    for (int i = 0; i < g_ni; i++) if (g_i[i].addr == t->addr && g_i[i].elems == t->elems && g_i[i].format == t->format && g_i[i].is2d == is2d) return &g_i[i];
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
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = t->f.vk != t->f.view ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0, .imageType = is2d ? VK_IMAGE_TYPE_2D : VK_IMAGE_TYPE_1D,
                            .format = t->f.vk, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    timg x = {t->addr, t->bytes, 0, 0, t->elems, w, h, t->format, is2d, 0, 1, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &x.img);
    if (!r) {
        VkMemoryRequirements mr; vk.vkGetImageMemoryRequirements(V.dev, x.img, &mr);
        uint32_t ty = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0); if (ty == UINT32_MAX) ty = vka_mem_type(mr.memoryTypeBits, 0, 0);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = ty};
        r = ty == UINT32_MAX ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vk.vkAllocateMemory(V.dev, &ai, NULL, &x.mem);
        if (!r) r = vk.vkBindImageMemory(V.dev, x.img, x.mem, 0);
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
    int slot = g_ni < NIMG ? g_ni++ : 0;
    if (slot == 0 && g_ni == NIMG) { for (int i = 1; i < NIMG; i++) if (g_i[i].last < g_i[slot].last) slot = i; retire_img(&g_i[slot]); }
    g_i[slot] = x;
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
