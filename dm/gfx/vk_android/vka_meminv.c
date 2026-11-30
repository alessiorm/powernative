// DM_VK_MEM_INVENTORY (live, diagnostic, default 0): one frame's inventory of the GPU's accesses to guest memory (the placed pools, memory type V.guest_type) and of the
// render passes, as "[vk] meminv:" log lines. Set live (ctl.txt "env DM_VK_MEM_INVENTORY=1"; another non-zero value takes one more): the next whole frame is counted, and
// logged at the start of the frame after. It only counts where the replay already decides; nothing the GPU does changes.
// - GPU writes into guest memory as vka_tex.c gw_add lists them: copy, fill, inline update, opaque (a shader's stores into a storage buffer or storage texel buffer,
//   texture -> buffer copies). Per target address: bytes, how often, the largest.
// - Reads as the draw path binds them (vka_draw.c): uniform buffers in place or as a copy (scratch), read-only storage buffers, vertex and index streams in place.
// - Draws and dispatches whose shaders use raw global memory (the GMEM map): what they touch is not known here.
// - Each render pass: size, attachments (format, load/store, the image's bytes, memory block or dedicated), all in V.local_type.
// Bytes of reads are the bound range (an upper bound of what the shader reads). Not known here: whether the CPU reads a written range afterwards (that needs page faults).
#if defined(__ANDROID__)
#include "vka.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Atomic int vka_meminv_on;   // 1 while the counted frame is recorded (callers test it before calling in)
static const char *const KN[MI_N] = {"W copy", "W fill", "W update", "W shader/opaque", "R uniform in place", "R uniform copy", "R storage ro", "RW storage bind",
                                     "R vertex in place", "R index in place", "gmem shader"};
enum { NE = 8192 };
typedef struct { uint64_t addr, bytes, n, max; int kind; } ent;
static ent g_e[NE]; static int g_ne; static uint64_t g_lost, g_tot[MI_N][2], g_from;
static int g_passes, g_last;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

void vka_meminv_note(int kind, uint64_t addr, uint64_t n) {
    pthread_mutex_lock(&g_mu);
    g_tot[kind][0]++; g_tot[kind][1] += n;
    for (unsigned h = (unsigned)(((addr >> 4) * 0x9E3779B97F4A7C15ull + (unsigned)kind) >> 40) % NE;; h = (h + 1) % NE) {   // open addressing; at most 3/4 full
        ent *e = &g_e[h];
        if (e->n && e->addr == addr && e->kind == kind) { e->n++; e->bytes += n; if (n > e->max) e->max = n; break; }
        if (!e->n) { if (g_ne >= NE * 3 / 4) { g_lost++; break; } *e = (ent){addr, n, 1, n, kind}; g_ne++; break; }
    }
    pthread_mutex_unlock(&g_mu);
}

static const char *ld(int op) { return op == VK_ATTACHMENT_LOAD_OP_CLEAR ? "C" : op == VK_ATTACHMENT_LOAD_OP_DONT_CARE ? "D" : "L"; }
void vka_meminv_pass(uint32_t w, uint32_t h, uint32_t layers, uint32_t samples, int n, const VkRenderingAttachmentInfo *ca, const VkFormat *cf, vka_img *const *im,
                     const VkRenderingAttachmentInfo *ds, VkFormat df) {
    char b[768]; int o = snprintf(b, sizeof b, "meminv: pass %d %ux%ux%u x%u", g_passes++, w, h, layers, samples);
    for (int i = 0; i <= n && o < (int)sizeof b - 96; i++) {
        const VkRenderingAttachmentInfo *a = i < n ? &ca[i] : ds; const vka_img *m = i < n ? im[i] : im[8];
        if (!a || !a->imageView) continue;
        o += snprintf(b + o, sizeof b - o, " | %s%d fmt %d %s/%s", i < n ? "c" : "ds", i < n ? i : 0, i < n ? cf[i] : df, ld(a->loadOp), a->storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE ? "D" : "S");
        if (m) o += snprintf(b + o, sizeof b - o, " %.2f MiB %s guest %#llx", m->m.size / 1048576.0, m->m.blk ? "block" : "dedicated", (unsigned long long)(uintptr_t)m->mem);
    }
    VLOG("%s", b);
}

static int by_bytes(const void *a, const void *b) { const ent *x = a, *y = b; return x->bytes < y->bytes ? 1 : x->bytes > y->bytes ? -1 : 0; }
static const char *fl(uint32_t t, char *s) {
    VkMemoryPropertyFlags f = t < V.memp.memoryTypeCount ? V.memp.memoryTypes[t].propertyFlags : 0;
    sprintf(s, "%u%s%s%s%s", t, f & 1 ? " DL" : "", f & 2 ? " HV" : "", f & 4 ? " HC" : "", f & 8 ? " HCa" : ""); return s;
}
// vka_ctl_frame: frame f begins
void vka_meminv_frame(uint64_t f) {
    int v = VKA_ENV("DM_VK_MEM_INVENTORY", 0);
    if (atomic_load(&vka_meminv_on) && f > g_from) {   // the counted frame is over
        atomic_store(&vka_meminv_on, 0);
        pthread_mutex_lock(&g_mu);
        char s1[32], s2[32], s3[32];
        VLOG("meminv: frame %llu: memory types guest %s, images %s, uploads %s; %d render passes; %d targets%s", (unsigned long long)g_from, fl(V.guest_type, s1), fl(V.local_type, s2),
             fl(V.upload_type, s3), g_passes, g_ne, g_lost ? " (table full: some not listed)" : "");
        for (int k = 0; k < MI_N; k++) if (g_tot[k][0]) VLOG("meminv: %-18s %7llu x %10.2f MiB", KN[k], (unsigned long long)g_tot[k][0], g_tot[k][1] / 1048576.0);
        ent *e = malloc(sizeof g_e);
        if (e) { int m = 0; for (int i = 0; i < NE; i++) if (g_e[i].n) e[m++] = g_e[i];
                 qsort(e, m, sizeof *e, by_bytes);
                 for (int i = 0; i < m && i < 200; i++) VLOG("meminv: %-18s %#llx %6llu x, %9.1f KiB, largest %llu B", KN[e[i].kind], (unsigned long long)e[i].addr, (unsigned long long)e[i].n, e[i].bytes / 1024.0, (unsigned long long)e[i].max);
                 free(e); }
        memset(g_e, 0, sizeof g_e); memset(g_tot, 0, sizeof g_tot); g_ne = 0; g_lost = 0; g_passes = 0;
        pthread_mutex_unlock(&g_mu);
        VLOG("meminv: done");
    }
    if (v && v != g_last) { g_from = f; atomic_store(&vka_meminv_on, 1); VLOG("meminv: counting frame %llu", (unsigned long long)f); }
    g_last = v;
}
#endif
