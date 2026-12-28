// Ocarina of Time's "picture of the world" (DM_OOT_PANO=1, live, default 0; plan A9): behind the draw-distance cut (DM_OOT_DYNAMIC_FOG, ~75 m) the day layer of the depth
// fog shows a cached picture of the land at the game's full view instead of the sky's white horizon. Included by vka_draw.c (depth fog section); replay thread only, except
// dm_view_cam / dm_pano_full_now (the game's thread, oot_wide.c) and the file threads.
//
// Camera: oot_wide.c reads the view matrix at the camera update (main+0x4c5340) and pushes right / up / forward / position / tan / aspect / planes, tagged with the present
// tickets reserved so far (vka_present_reserved): the frame the replay draws while the last filled ticket is T used the camera tagged T (game thread at most
// DM_VK_WORKER_FRAMES presents ahead; ring of 16).
// Picture: when the day layer is on (DM_VK_DEPTH_FOG_DAY=1, day share > 0.35 by the 1x1 average), the sky is in view (sky share of the average's upper rows >= 0.08), the
// camera is level (|pitch| < 25 deg), turns slower than 8 deg/s and moves slower than 2.5 m/s, 2 s after the last picture, and at least 3 of the 72 5-degree strips in view
// are not taken yet in this cell, the next camera updates (tags up to now + 2) draw with the game's own far plane (oot_wide.c far_distance 0). The replay takes the frame
// whose camera and the one before were full: a compute pass writes, for each panorama texel in view, the sky (a = 0) or land beyond 0.85 of the usual cut (Reinhard rgb,
// a = 1); nearer land leaves the texel as it was. The fog draw of that frame decodes its depth with the full far plane and draws what lies beyond the usual cut as sky
// (vka_depthfog_frag), so the frame looks like the others; the draw-distance regulator skips those frames. A request no frame answered within 4 presents is dropped.
// Cache: one file per cell (DM_OOT_PANO_CELL=<20..500> m, default 100, of the world position in x, y and z) at <files>/pano/0400486024DEC000/c<size>_<x>_<y>_<z>.bin:
// a 64-byte head (PNOC, version, size, cell, strip mask, sky colour at the pictures) and 2048x384 RGBA8 (3 MiB; 1024x192 before sprint 2); at most 64 files (192 MiB), the oldest by mtime goes.
// Saved a frame after a picture (GPU copy, written by a thread once the fence is past), loaded by a thread when a cell is entered; a cell without a file keeps the picture
// it had (its strips counted as not taken), a jump of more than 40 m in one frame (a new area, a door) clears it. A cell is left 3 m past its border (no loads while
// standing on it); a load another cell's overtook is asked again, never taken as no file. Host reads wait for the submission's own fence (pano_commit).
// Shown: vka_depthfog_frag, by day only, sky in view only: sky pixels (and beyond-cut ones) get the panorama's land (3-tap blur, retinted by sky now / sky at the pictures,
// 35 % toward the sky colour); the edge band (d 0.93..1) fades into that, or into the pure sky colour where there is no land (instead of the horizon average).
// Night (day share 0), DM_OOT_PANO=0 or no camera: the fog is the one before (binding 4 holds zeros).
// Night version (DM_OOT_PANO_NIGHT=<1..100>, cn.x of binding 4): the day picture stays behind the night fog and smoke, darkened by the sky now / sky at the picture (down
// to x 0.06), the fog over it (and over the edge band's land) at most that opaque; pictures are still taken by day only.
// pano-fix (30.11.): the picture is taken from an origin (the camera of its first picture, in the file's head, version 2) and holds each land texel's distance from it; the
// fog reprojects from the camera now. Before, the land (mostly 64..300 m away) was drawn as if seen from anywhere in the 100 m cell: far hills up to ~20 deg off, the edge
// band in sky colour where the picture had none, trees in the sky ("tree + white", look test 30.11.). A cell whose origin is more than 1.5 cells away starts empty.
// pano-rundum (02.12.): DM_OOT_PANO=2 fills a cell all round before the cut applies. Live test 02.12. took 14 of 72 strips and showed haze: the one picture came while
// no cut was set (land from 0.85 x 25000 m: sky only, yet its strips counted as taken) and the camera stood still (a picture needs >= 3 new strips in view). Now the land
// starts at 0.85 x the cut the settings ask for (oot_wide.c dm_oot_cut_target; none: 150 m, never past the cut now), and with 2, while the cell has strips left (by day, sky
// in view, at most DM_OOT_PANO_FILL_S seconds after entering it, default 30) every camera update draws at full view and a picture is taken every 0.25 s whose view holds
// a new strip (level, < 60 deg/s, < 2.5 m/s): one slow turn on the spot fills the cell; the log shows "picture n ... k of 72", then "cell ... round". Saves at most every
// 2 s while filling. File version 3: version 2 files may hold strips taken without land and are retaken. 1: the single pictures as before (with the new land start).
// pano-spin (03.12., plan PANORAMA-NEBEL): DM_OOT_PANO=3 takes the cell's picture at once when a new area is entered (a jump of 40 m, or the first camera) by day, under a
// black screen: the fog draw paints the frame black (cn.z) from the jump on; after DM_OOT_PANO_SPIN_WAIT ms (default 450: the area's uploads settle) the next
// DM_OOT_PANO_SPIN_STEPS camera updates (default 6, 4..12) look level along yaw + k * 360 / steps with the game's own far plane and the near plane at where the land
// starts (oot_wide.c spin_apply writes the view matrix at the camera gate, RE: the matrix is rebuilt before the gate every update and copied for the renderer after it),
// each full frame after a full one is a picture; then the view comes back. Black for at most 2.5 s; by night no turn (the black ends at once). Modes 1/2 as before.
// shortcut: game logic that reads the camera matrix after the gate (stick direction?) sees the turned view for those frames, under black; take it out if Link walks off
// sprint 2 (03.12.): 2048x384 (3 MiB a file, 64 files 192 MiB; file version 4, older files are retaken), the compute gathers per texel (bilinear from the scene) instead of
// scattering 2x2 scene pixels (holes and races at 7x on screen: blocks, "floating" bits); land starts at 0.85 x DM_OOT_DYN_MIN with the regulator on (it starts at 0.85 x
// the cut of the moment before: taken at 300 / from 255, shown at a cut of 130, the land between was missing).
// sprint 3 (03.12., review src-nebel4): file version 5 (clouds high and far count as sky: no white patch), the turn waits for the average (the first area's turn was
// taken as night: 26 of 72 strips), a frame without its own camera holds the one before (pano_cam_hold: the blink), by night the picture darkens with the sky (vka_nebel.frag)
// sprint 3b (village walk, gesamt-133702.log: 85 new cells, 77 jumps, 6 pictures): a jump counts once the next frame stands there too (a frame alone: odd, ignored);
// a new cell keeps the picture and its origin up to 4 cells off; the gather looks each texel up from the origin (two steps, kept if the point lies on its direction),
// so single pictures are taken walking up to 12 m/s; filling (every frame at full view) only standing.
// shortcut: each picture while walking costs 2-3 frames at full view every 2 s; count them in the log if walking stutters
// shortcut: cells by position only, no scene id (none known in this build): two areas with the same coordinates share a cell file; teleport detection clears on a jump
#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>
#include <unistd.h>
#include <pthread.h>
#include "vka_pano_spv.h"
uint64_t vka_present_reserved(void);
uint64_t vka_present_last_fill(void);
enum { PANO_W = 2048, PANO_H = 384, PANO_BYTES = PANO_W * PANO_H * 4, PANO_MAXF = 64, PANO_HDR = 256 };   // host buffer: 4 readback slots of 5 RGBA16F texels, then 2 save slots
typedef struct { char magic[4]; uint32_t ver, w, h, size; int32_t cx, cy, cz; uint64_t cov[2]; float sky[3]; uint32_t nsky; float org[3]; uint32_t pad; } pano_head;   // 80 bytes
_Static_assert(sizeof(pano_head) == 80, "pano head");

typedef struct { uint64_t tag; float c[16]; int full, n; } pano_cam;
static float pano_smooth(float a, float b, float x) { float t = (x - a) / (b - a); t = t < 0 ? 0 : t > 1 ? 1 : t; return t * t * (3 - 2 * t); }
static pano_cam g_pcam[16]; static pthread_mutex_t g_pcam_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_pano_full_until;
static _Atomic uint64_t g_spin_tk, g_spin_end; static _Atomic uint32_t g_spin_yaw, g_spin_near, g_spin_steps;   // DM_OOT_PANO=3: the turn's tickets, start yaw, near, steps
int dm_pano_spin(float *yaw, float *near) {   // the game's thread, at a full camera update
    uint64_t t = vka_present_reserved(), a = atomic_load_explicit(&g_spin_tk, memory_order_relaxed), b = atomic_load_explicit(&g_spin_end, memory_order_relaxed);
    if (!a || t < a || t >= b) return 0;
    uint32_t y = atomic_load_explicit(&g_spin_yaw, memory_order_relaxed), n = atomic_load_explicit(&g_spin_near, memory_order_relaxed), k = atomic_load_explicit(&g_spin_steps, memory_order_relaxed);
    float y0, n0; memcpy(&y0, &y, 4); memcpy(&n0, &n, 4);
    *yaw = y0 + (float)(t - a) * 6.2831853f / (float)(k ? k : 6); *near = n0;
    return 1;
}
void dm_view_cam(const float *c, int full) {
    uint64_t tag = vka_present_reserved();
    pthread_mutex_lock(&g_pcam_mu);
    pano_cam *e = &g_pcam[tag % 16];
    if (e->tag != tag || !e->n) { e->tag = tag; e->full = full; e->n = 0; } else e->full &= full;   // every update of the frame full, or it is not
    memcpy(e->c, c, sizeof e->c); e->n++;
    pthread_mutex_unlock(&g_pcam_mu);
}
int dm_pano_full_now(void) { uint64_t u = atomic_load_explicit(&g_pano_full_until, memory_order_relaxed); return u && vka_present_reserved() <= u; }
static int pano_cam_at(uint64_t tag, pano_cam *out) {   // exactly that frame's camera
    pthread_mutex_lock(&g_pcam_mu); int ok = g_pcam[tag % 16].n && g_pcam[tag % 16].tag == tag; if (ok) *out = g_pcam[tag % 16]; pthread_mutex_unlock(&g_pcam_mu); return ok;
}
// That frame's camera, else the newest of the 4 before it (*held = 1). Sprint 3: a present without its own camera update (two presents of one game frame) drew the old depth
// fog without the haze and the picture for that frame: the blink in the background (review 03.12.; "haze camera held" in the depth fog line counts them)
static int pano_cam_hold(uint64_t tag, pano_cam *out, int *held) {
    *held = 0;
    if (pano_cam_at(tag, out)) return 1;
    pthread_mutex_lock(&g_pcam_mu);
    int b = -1;
    for (int i = 0; i < 16; i++) if (g_pcam[i].n && g_pcam[i].tag < tag && tag - g_pcam[i].tag <= 4 && (b < 0 || g_pcam[i].tag > g_pcam[b].tag)) b = i;
    if (b >= 0) *out = g_pcam[b];
    pthread_mutex_unlock(&g_pcam_mu);
    *held = b >= 0; return b >= 0;
}

static struct {
    int tried, ok, gl_logged; VkImage img; VkDeviceMemory mem; VkImageView v; VkPipeline pipe; VkPipelineLayout lay;
    VkBuffer hb; VkDeviceMemory hm; uint8_t *hp;   // host: 4 x 16 B average readback, then 2 save slots of PANO_BYTES
    float sky[20];                                 // the average's texels 0, 1 and (sprint 3b) 4 as last read back: rgb lum, rgb sky share, .., day share, sky lum, warmth, known
    int have, cx, cy, cz, csize; uint64_t cov[2]; float csky[3]; uint32_t nsky; float org[3]; int org_ok;   // org: where the picture is taken from (world)
    int clear, dirty, loading; uint8_t *up;        // GPU work for the next frame: clear, save, upload (a loaded file)
    pano_head old; int save_old; uint64_t load_ns; // the cell just left, to save before the picture changes; when its load began
    float lf[3], lp[3], rate, speed; uint64_t lns, cap_ns, req_tk; int req;
    float cut_f;                                   // the far plane of the last frame without a full view: the usual cut
    uint64_t full_vf[8]; unsigned nfull;           // replay frames drawn at full view (the regulator skips them)
    uint32_t caps, drops, hits, news, saves, lost, jumps, logn; uint64_t lframe;
    int filling, mode_was, round_logged; uint64_t fill_ns, save_ns;   // DM_OOT_PANO=2: every update at full view until the cell is round; when the cell was entered; last save
    uint64_t black_ns, spin_end; int spin; uint32_t spins, steady, odd; float jp[3]; int jp_ok;   // odd: frames whose camera jumped alone; jp: where            // DM_OOT_PANO=3: black since (0: none), the turn's last ticket, 1 armed / 2 turning; turns done
} g_pano;
static _Atomic int g_pano_slot[2];   // save slot busy (copy queued, file not yet taken)
static _Atomic int g_pano_files = -1; static _Atomic long g_pano_fbytes;
typedef struct { pano_head h; uint8_t *data; int ok; } pano_load;
static pano_load *_Atomic g_pano_ld;
// Host reads of this submission's copies wait for its own fence, known only at its commit (vka_draw_peek_commit, the same thread): vka_fence_last() can be an earlier one
typedef struct pano_pend { struct pano_pend *next; void (*fn)(void *); void *arg; } pano_pend;
static pano_pend *g_pano_pend;
static int pano_defer(void (*fn)(void *), void *arg) { pano_pend *p = malloc(sizeof *p); if (!p) return 0; *p = (pano_pend){g_pano_pend, fn, arg}; g_pano_pend = p; return 1; }
static void pano_commit(uint64_t fence) { for (pano_pend *p = g_pano_pend, *nx; p; p = nx) { nx = p->next; vka_after(fence, p->fn, p->arg); free(p); } g_pano_pend = NULL; }

static int pano_on(void) { return DM_GAME_PROGRAM_ID == UINT64_C(0x0400486024DEC000) && VKA_ENV("DM_OOT_PANO", 0) > 0; }   // 1: single pictures, 2: fill a cell all round first
static int pano_full_frame(uint64_t f) { for (unsigned i = 0; i < 8; i++) if (g_pano.full_vf[i] == f && f) return 1; return 0; }
static float pano_half(uint16_t h) {
    uint32_t s = (uint32_t)(h >> 15) << 31, e = h >> 10 & 31, m = h & 1023, b;
    if (!e) { float v = m / 16777216.0f; return s ? -v : v; }
    b = e == 31 ? s | 0x7f800000u | m << 13 : s | (e + 112) << 23 | m << 13; float v; memcpy(&v, &b, 4); return v;
}
static void pano_dir(char *out, size_t n) { snprintf(out, n, "%s/pano/0400486024DEC000", vka_ctl_dir() ? vka_ctl_dir() : "."); }
static void pano_path(char *out, size_t n, int size, int x, int y, int z) { char d[512]; pano_dir(d, sizeof d); snprintf(out, n, "%s/c%d_%d_%d_%d.bin", d, size, x, y, z); }
// Count the cache files, deleting the oldest while there are more than keep (file threads)
static void pano_scan(int keep) {
    char d[512], p[800]; pano_dir(d, sizeof d);
    for (;;) {
        DIR *dp = opendir(d); if (!dp) return;
        struct dirent *de; int n = 0; long bytes = 0; time_t old = 0; char oldn[256] = "";
        while ((de = readdir(dp))) {
            if (de->d_name[0] != 'c' || !strstr(de->d_name, ".bin")) continue;
            struct stat st; snprintf(p, sizeof p, "%s/%s", d, de->d_name);
            if (stat(p, &st)) continue;
            n++; bytes += (long)st.st_size;
            if (!oldn[0] || st.st_mtime < old) { old = st.st_mtime; snprintf(oldn, sizeof oldn, "%s", de->d_name); }
        }
        closedir(dp);
        if (n <= keep || !oldn[0]) { atomic_store(&g_pano_files, n); atomic_store(&g_pano_fbytes, bytes); return; }
        snprintf(p, sizeof p, "%s/%s", d, oldn); if (unlink(p)) { atomic_store(&g_pano_files, n); return; }
    }
}
typedef struct { pano_head h; int slot; } pano_save;
static void *pano_write_main(void *q) {
    pano_save *s = q; uint8_t *buf = malloc(sizeof s->h + PANO_BYTES);
    if (buf) { memcpy(buf, &s->h, sizeof s->h); memcpy(buf + sizeof s->h, g_pano.hp + PANO_HDR + (size_t)s->slot * PANO_BYTES, PANO_BYTES); }
    atomic_store(&g_pano_slot[s->slot], 0);
    if (buf) {
        char d[512], p[800], t[810]; pano_dir(d, sizeof d);
        char d1[512]; snprintf(d1, sizeof d1, "%s/pano", vka_ctl_dir() ? vka_ctl_dir() : "."); mkdir(d1, 0777); mkdir(d, 0777);
        pano_path(p, sizeof p, (int)s->h.size, s->h.cx, s->h.cy, s->h.cz); snprintf(t, sizeof t, "%s.tmp", p);
        FILE *f = fopen(t, "wb");
        int ok = f && fwrite(buf, 1, sizeof s->h + PANO_BYTES, f) == sizeof s->h + PANO_BYTES; if (f && fclose(f)) ok = 0;
        if (ok && !rename(t, p)) pano_scan(PANO_MAXF); else { unlink(t); VRED("oot pano: cannot write %s (%s)", p, strerror(errno)); }
        free(buf);
    }
    free(s); return NULL;
}
static void pano_saved(void *q) { pthread_t th; if (pthread_create(&th, NULL, pano_write_main, q)) { atomic_store(&g_pano_slot[((pano_save *)q)->slot], 0); free(q); } else pthread_detach(th); }
static void *pano_read_main(void *q) {
    pano_load *l = q; char p[800]; pano_path(p, sizeof p, (int)l->h.size, l->h.cx, l->h.cy, l->h.cz);
    FILE *f = fopen(p, "rb"); pano_head h;
    if (f && fread(&h, 1, sizeof h, f) == sizeof h && !memcmp(h.magic, "PNOC", 4) && h.ver == 6 && h.w == PANO_W && h.h == PANO_H && h.size == l->h.size && h.cx == l->h.cx &&
        h.cy == l->h.cy && h.cz == l->h.cz && (l->data = malloc(PANO_BYTES)) && fread(l->data, 1, PANO_BYTES, f) == PANO_BYTES) { l->h = h; l->ok = 1; }
    else if (l->data) { free(l->data); l->data = NULL; }
    if (f) fclose(f);
    if (atomic_load(&g_pano_files) < 0) pano_scan(PANO_MAXF);
    pano_load *old = atomic_exchange(&g_pano_ld, l); if (old) { free(old->data); free(old); }
    return NULL;
}
static uint32_t g_pano_avg_n;   // readbacks so far: 0 = day or night not known yet
static void pano_avg_read(void *q) {   // the average's two RGBA16F texels, once their frame is done
    const uint16_t *h = (const uint16_t *)(g_pano.hp + (uintptr_t)q * 40);
    for (int i = 0; i < 20; i++) g_pano.sky[i] = pano_half(h[i]);
    g_pano_avg_n++;
}
static int pano_init(void) {
    if (g_pano.tried) return g_pano.ok;
    g_pano.tried = 1;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {PANO_W, PANO_H, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &g_pano.img);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, g_pano.img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r) r = ai.memoryTypeIndex == UINT32_MAX ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vk.vkAllocateMemory(V.dev, &ai, NULL, &g_pano.mem);
    if (!r) r = vk.vkBindImageMemory(V.dev, g_pano.img, g_pano.mem, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_pano.img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r) r = vk.vkCreateImageView(V.dev, &vi, NULL, &g_pano.v);
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = PANO_HDR + 2 * (VkDeviceSize)PANO_BYTES, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (!r) r = vk.vkCreateBuffer(V.dev, &bi, NULL, &g_pano.hb);
    if (!r) {
        vk.vkGetBufferMemoryRequirements(V.dev, g_pano.hb, &mr);
        uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
        if (t == UINT32_MAX) t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
        VkMemoryAllocateInfo hi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
        r = t == UINT32_MAX ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vk.vkAllocateMemory(V.dev, &hi, NULL, &g_pano.hm);
    }
    if (!r) r = vk.vkBindBufferMemory(V.dev, g_pano.hb, g_pano.hm, 0);
    if (!r) r = vk.vkMapMemory(V.dev, g_pano.hm, 0, VK_WHOLE_SIZE, 0, (void **)&g_pano.hp);
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 20 * sizeof(float)};
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dfog_cdsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_pano.lay);   // the average's set layout: src, depth, a storage image
    VkShaderModuleCreateInfo mc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_pano_cap_comp, .pCode = vka_pano_cap_comp};
    VkShaderModule cs = VK_NULL_HANDLE;
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mc, NULL, &cs);
    VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = cs, .pName = "main"}, .layout = g_pano.lay};
    if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &cpi, NULL, &g_pano.pipe);
    if (cs) vk.vkDestroyShaderModule(V.dev, cs, NULL);
    if (r) { VRED("oot pano: objects %d: off", r); return 0; }   // (what was made stays: one try)
    vka_img_barrier(g_cb, g_pano.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    g_pano.clear = 1; g_pano.ok = 1;
    VLOG("oot pano: on (%dx%d RGBA8, cells of %d m, at most %d files / %d MiB)", PANO_W, PANO_H, (int)VKA_ENVF("DM_OOT_PANO_CELL", 100.0), PANO_MAXF, PANO_MAXF * PANO_BYTES >> 20);
    return 1;
}
static void pano_head_now(pano_head *h) {
    memset(h, 0, sizeof *h); memcpy(h->magic, "PNOC", 4); h->ver = 6; h->w = PANO_W; h->h = PANO_H; h->size = (uint32_t)g_pano.csize; h->cx = g_pano.cx; h->cy = g_pano.cy; h->cz = g_pano.cz;
    h->cov[0] = g_pano.cov[0]; h->cov[1] = g_pano.cov[1]; memcpy(h->sky, g_pano.csky, sizeof h->sky); h->nsky = g_pano.nsky;
    memcpy(h->org, g_pano.org, sizeof h->org);
}
// A save of the picture as it is now into a free host slot: the copy goes into this frame, the file once the GPU is past it
static void pano_save_now(const pano_head *h) {
    int slot = !atomic_load(&g_pano_slot[0]) ? 0 : !atomic_load(&g_pano_slot[1]) ? 1 : -1;
    pano_save *s = slot >= 0 ? calloc(1, sizeof *s) : NULL;
    if (!s) { g_pano.lost++; return; }
    atomic_store(&g_pano_slot[slot], 1); s->slot = slot; s->h = *h;
    VkBufferImageCopy bc = {.bufferOffset = PANO_HDR + (VkDeviceSize)slot * PANO_BYTES, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {PANO_W, PANO_H, 1}};
    vk.vkCmdCopyImageToBuffer(g_cb, g_pano.img, VK_IMAGE_LAYOUT_GENERAL, g_pano.hb, 1, &bc);
    if (!pano_defer(pano_saved, s)) { atomic_store(&g_pano_slot[slot], 0); free(s); g_pano.lost++; return; }
    g_pano.saves++;
}
// Before the fog's compute (no pass open): last frame's save, a clear or a loaded file into the picture
static void pano_gpu_pre(void) {
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    if (g_pano.save_old) { pano_save_now(&g_pano.old); g_pano.save_old = 0; }
    else if (g_pano.dirty && (!g_pano.filling || now_ns() - g_pano.save_ns >= 2000000000ull)) { pano_head h; pano_head_now(&h); pano_save_now(&h); g_pano.dirty = 0; g_pano.save_ns = now_ns(); }
    if (g_pano.clear || g_pano.up) {
        vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, 0);   // the save copy has read it
        VkImageSubresourceRange sr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vka_span sp;
        if (g_pano.up && vka_scratch(PANO_BYTES, 16, &sp)) {
            memcpy(sp.ptr, g_pano.up, PANO_BYTES);
            VkBufferImageCopy bc = {.bufferOffset = sp.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {PANO_W, PANO_H, 1}};
            vk.vkCmdCopyBufferToImage(g_cb, sp.buf, g_pano.img, VK_IMAGE_LAYOUT_GENERAL, 1, &bc);
        } else {
            VkClearColorValue z = {{0, 0, 0, 0}};
            vk.vkCmdClearColorImage(g_cb, g_pano.img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &sr);
        }
        free(g_pano.up); g_pano.up = NULL; g_pano.clear = 0;
    }
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                      VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT);
}
// After the average's dispatch: the picture (capture frame) and the average's readback
static void pano_gpu_post(const VkWriteDescriptorSet *cwr, const float *pc, uint32_t sw, uint32_t sh) {   // sw x sh: the scene size
    if (pc) {
        VkDescriptorImageInfo pi = {VK_NULL_HANDLE, g_pano.v, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w[3] = {cwr[0], cwr[1], cwr[2]}; w[2].pImageInfo = &pi;
        vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_pano.pipe);
        vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_pano.lay, 0, 3, w);
        vk.vkCmdPushConstants(g_cb, g_pano.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, 20 * sizeof(float), pc);
        (void)sw; (void)sh; vk.vkCmdDispatch(g_cb, PANO_W / 16, PANO_H / 16, 1);   // a thread per panorama texel, gathering from the scene (sprint 2: no holes)
    }
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    uintptr_t slot = (uintptr_t)(vka_frame() & 3);
    VkBufferImageCopy bc = {.bufferOffset = slot * 40, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {5, 1, 1}};
    vk.vkCmdCopyImageToBuffer(g_cb, g_dfog_avg, VK_IMAGE_LAYOUT_GENERAL, g_pano.hb, 1, &bc);
    vka_stage_barrier(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    pano_defer(pano_avg_read, (void *)slot);
}
static int pano_gaps(float yaw, float half, int mark) {   // strips (5 deg, by pu = yaw / 2pi + 0.5) with centres inside yaw +- half: those not taken, or mark them taken
    int n = 0;
    for (int i = 0; i < 72; i++) {
        float c = ((i + 0.5f) / 72.0f - 0.5f) * 6.2831853f, dd = fabsf(remainderf(c - yaw, 6.2831853f));
        if (dd > half) continue;
        uint64_t *w = &g_pano.cov[i >> 6], b = 1ull << (i & 63);
        if (mark) *w |= b; else n += !(*w & b);
    }
    return n;
}
static void pano_load_start(uint64_t now) {   // the file of the cell we are in, by a thread
    pano_load *nl = calloc(1, sizeof *nl); pthread_t th;
    if (nl) { nl->h.size = (uint32_t)g_pano.csize; nl->h.cx = g_pano.cx; nl->h.cy = g_pano.cy; nl->h.cz = g_pano.cz; }
    g_pano.loading = nl && !pthread_create(&th, NULL, pano_read_main, nl); g_pano.load_ns = now;
    if (g_pano.loading) pthread_detach(th); else free(nl);
}
// The frame's camera and planes for the fog (ub: binding 4). 0: no camera, the fog as without the panorama; 2: this frame is a picture (pc: the compute's 20 constants)
static int pano_frame(float *n, float *f, float *fdec, float *ub, float *pc) {
    pano_cam e; uint64_t tk = vka_present_last_fill(); int held;
    if (!pano_cam_hold(tk, &e, &held)) return 0;
    if (held) e.full = 0;   // another frame's camera: never a picture, and its far plane is the usual cut only if it was not full
    else if (!e.full) g_pano.cut_f = e.c[15];
    uint64_t now = now_ns(), vf = vka_frame();
    const float *R = e.c, *U = e.c + 3, *F = e.c + 6, *P = e.c + 9;
    if (!g_pano.gl_logged && (g_pano.gl_logged = 1)) VLOG("oot pano: first camera pos %.1f %.1f %.1f forward %.2f %.2f %.2f up %.2f %.2f %.2f tan %.3f aspect %.3f planes %.2f..%.0f", P[0], P[1], P[2], F[0], F[1], F[2],
                                  U[0], U[1], U[2], e.c[12], e.c[13], e.c[14], e.c[15]);
    float cut = g_pano.cut_f > e.c[14] ? g_pano.cut_f : *f;
    *n = e.c[14]; *fdec = e.c[15]; *f = e.full ? cut : e.c[15];
    if (e.full) { g_pano.full_vf[g_pano.nfull++ & 7] = vf; }
    // motion over ~0.3 s; a jump of 40 m is a new area once the next frame stands there too (sprint 3b: on the way to the village 77 "jumps" without moving, a second
    // camera now and then; each cleared the picture and its origin: 85 empty cells). A frame that jumped alone is odd: no cell change, no picture, motion kept
    int jump = 0, odd = 0;
    if (g_pano.lns && now > g_pano.lns) {
        float dt = (float)((now - g_pano.lns) * 1e-9), dx = P[0] - g_pano.lp[0], dy = P[1] - g_pano.lp[1], dz = P[2] - g_pano.lp[2], dist = sqrtf(dx * dx + dy * dy + dz * dz);
        float cs = F[0] * g_pano.lf[0] + F[1] * g_pano.lf[1] + F[2] * g_pano.lf[2], k = dt / 0.3f > 1 ? 1 : dt / 0.3f;
        if (dist > 40.0f) {
            float jx = P[0] - g_pano.jp[0], jy = P[1] - g_pano.jp[1], jz = P[2] - g_pano.jp[2];
            if (g_pano.jp_ok && jx * jx + jy * jy + jz * jz < 25.0f) jump = 1;
            else { memcpy(g_pano.jp, P, sizeof g_pano.jp); g_pano.jp_ok = 1; odd = 1; g_pano.odd++; }
        } else g_pano.jp_ok = 0;
        if (jump) g_pano.jp_ok = 0;
        if (!odd && dt > 0.0005f) { g_pano.rate += (acosf(cs > 1 ? 1 : cs < -1 ? -1 : cs) / dt - g_pano.rate) * k; g_pano.speed += ((jump ? 0 : dist / dt) - g_pano.speed) * k; }
    }
    g_pano.steady = g_pano.lns && now - g_pano.lns < 70000000ull ? g_pano.steady + 1 : 0;   // frames in a row under 70 ms apart: the area has settled (sprint 3b: the turn waits for 8)
    if (!odd) { memcpy(g_pano.lp, P, sizeof g_pano.lp); memcpy(g_pano.lf, F, sizeof g_pano.lf); g_pano.lns = now; }
    // a loaded file for the cell we are in
    pano_load *l = atomic_exchange(&g_pano_ld, NULL);
    if (l) {
        if (l->h.cx == g_pano.cx && l->h.cy == g_pano.cy && l->h.cz == g_pano.cz && (int)l->h.size == g_pano.csize && g_pano.loading) {
            g_pano.loading = 0;
            if (l->ok) { free(g_pano.up); g_pano.up = l->data; l->data = NULL; g_pano.cov[0] = l->h.cov[0]; g_pano.cov[1] = l->h.cov[1]; memcpy(g_pano.csky, l->h.sky, sizeof g_pano.csky); g_pano.nsky = l->h.nsky;
                         memcpy(g_pano.org, l->h.org, sizeof g_pano.org); g_pano.org_ok = 1; g_pano.hits++; }
            else g_pano.news++;
        }
        free(l->data); free(l);
    }
    if (g_pano.loading && now - g_pano.load_ns > 1500000000ull) pano_load_start(now);   // overtaken by another cell's load (one slot): again, never taken as no file (a capture would overwrite it)
    // the cell
    int size = (int)VKA_ENVF("DM_OOT_PANO_CELL", 100.0); size = size < 20 ? 20 : size > 500 ? 500 : size;
    int cx = (int)floorf(P[0] / size), cy = (int)floorf(P[1] / size), cz = (int)floorf(P[2] / size);
    if (jump) { g_pano.jumps++; g_pano.cap_ns = now; g_pano.req = 0; }
    int out = 0, first = !g_pano.have; const int cc[3] = {g_pano.cx, g_pano.cy, g_pano.cz};
    for (int i = 0; i < 3; i++) if (P[i] < cc[i] * (float)size - 3.0f || P[i] > (cc[i] + 1) * (float)size + 3.0f) out = 1;   // 3 m past the border: no loads while standing on it
    if (!odd && (!g_pano.have || jump || size != g_pano.csize || out)) {
        if (g_pano.have && g_pano.dirty) { pano_head_now(&g_pano.old); g_pano.save_old = 1; g_pano.dirty = 0; }   // the old cell's picture, saved before it changes (pano_gpu_pre)
        float od = sqrtf((P[0] - g_pano.org[0]) * (P[0] - g_pano.org[0]) + (P[1] - g_pano.org[1]) * (P[1] - g_pano.org[1]) + (P[2] - g_pano.org[2]) * (P[2] - g_pano.org[2]));
        // a new area or an origin 4 cells off: empty; else the new cell keeps the picture and its origin until its file or its own strips come (sprint 3b: 1.5 cells
        // before, walking left every new cell empty; the picture holds world points, so it stays right from anywhere, only less complete)
        if (!g_pano.have || jump || !g_pano.org_ok || od > 4.0f * size) { g_pano.clear = 1; g_pano.org_ok = 0; }
        g_pano.fill_ns = now; g_pano.round_logged = 0;
        g_pano.have = 1; g_pano.cx = cx; g_pano.cy = cy; g_pano.cz = cz; g_pano.csize = size; g_pano.cov[0] = g_pano.cov[1] = 0; g_pano.nsky = 0;
        free(g_pano.up); g_pano.up = NULL;
        pano_load_start(now);
    }
    // the picture
    float tn = e.c[12], asp = e.c[13], half = atanf(tn * asp) - 0.0524f, yaw = atan2f(F[2], F[0]);
    float sky_now[3] = {g_pano.sky[4] > 0.03f ? g_pano.sky[4] : 0.03f, g_pano.sky[5] > 0.03f ? g_pano.sky[5] : 0.03f, g_pano.sky[6] > 0.03f ? g_pano.sky[6] : 0.03f};
    // as the fog shader's day share: sprint 3b from the pure sky only, held while little sky is seen (texel 4); the horizon average said 1 at dusk and 0 looking down
    float day_f = g_pano.sky[19] > 0.0f ? g_pano.sky[16] : pano_smooth(0.12f, 0.45f, g_pano.sky[3]);
    int mode = (int)VKA_ENV("DM_OOT_PANO", 0), left = pano_gaps(0.0f, 3.2f, 0), cap = 0;
    if (mode >= 2 && g_pano.mode_was < 2) g_pano.fill_ns = now;   // switched on live: the cell we are in fills from now
    g_pano.mode_was = mode;
    float fill_s = VKA_ENVF("DM_OOT_PANO_FILL_S", 30.0);
    g_pano.filling = mode >= 2 && left > 0 && g_pano.speed < 2.5f && day_f > 0.35f && g_pano.sky[7] >= 0.08f && !g_pano.loading && cut > 0 && (double)(now - g_pano.fill_ns) < fill_s * 1e9;
    if (g_pano.filling) atomic_store_explicit(&g_pano_full_until, vka_present_reserved() + 3, memory_order_relaxed);   // every camera update at full view until the cell is round
    if (mode >= 2 && !left && !g_pano.round_logged && (g_pano.round_logged = 1))
        VLOG("oot pano: cell %d %d %d round after %.1f s (%u pictures so far): the cut applies", cx, cy, cz, (now - g_pano.fill_ns) * 1e-9, g_pano.caps);
    // land from 0.85 of the cut the settings ask for (none: 150 m), never past the cut now; nearer land keeps the texel (before: 0.85 x the cut now, 25000 m at full view)
    float tgt = dm_oot_cut_target(), from = 0.85f * fminf(tgt > 0 ? e.c[14] + tgt : 150.0f, cut);
    // sprint 2: with the regulator the cut can fall to DM_OOT_DYN_MIN; land the picture lacks between that and its start showed as sky, far land floating (welt-1.png)
    if (VKA_ENV("DM_OOT_DYNAMIC_FOG", 0)) from = fminf(from, 0.85f * (e.c[14] + (float)VKA_ENVF("DM_OOT_DYN_MIN", 120.0)));
    // DM_OOT_PANO=3: the turn under black after entering an area (see pano-spin above)
    if (mode == 3) {
        if ((jump || first) && !g_pano.spin && nebel_on() && g_nebel_pipe) { g_pano.spin = 1; g_pano.black_ns = now; }   // the black is the haze's (vka_nebel.frag)
        float wait = VKA_ENVF("DM_OOT_PANO_SPIN_WAIT", 450.0);
        // sprint 3: and the average read back a few times; at the first camera it had not, day 0 counted as night and the first area's turn never came (26 of 72 strips)
        if (g_pano.spin == 1 && (double)(now - g_pano.black_ns) >= wait * 1e6 && !g_pano.loading && g_pano_avg_n >= 3 && g_pano.steady >= 8) {
            if (day_f > 0.35f && cut > 0 && left > 0) {
                int steps = (int)VKA_ENV("DM_OOT_PANO_SPIN_STEPS", 6); steps = steps < 4 ? 4 : steps > 12 ? 12 : steps;
                uint64_t a = vka_present_reserved() + 1; float nr = 0.0f; uint32_t yb, nb;   // sprint 3b: the near plane stays the game's: the projection used that frame was the old one ("planes 0.100..25000"), the depth decoded with the moved near stored land ~20 km off (blocks in the sky)
                memcpy(&yb, &yaw, 4); memcpy(&nb, &nr, 4);
                atomic_store(&g_spin_yaw, yb); atomic_store(&g_spin_near, nb); atomic_store(&g_spin_steps, (uint32_t)steps);
                atomic_store(&g_spin_end, a + steps); atomic_store(&g_spin_tk, a);
                atomic_store_explicit(&g_pano_full_until, a + steps - 1, memory_order_relaxed);
                g_pano.spin = 2; g_pano.spin_end = a + steps;
            } else { g_pano.spin = 0; g_pano.black_ns = 0; }   // night, no cut, or the cell's file was round already
        }
        if (g_pano.spin == 2 && tk >= g_pano.spin_end) {
            g_pano.spin = 0; g_pano.spins++;
            if (g_pano.spins <= 100) VLOG("oot pano: turn %u done after %.2f s black, cell %d %d %d %d of 72 strips", g_pano.spins, (now - g_pano.black_ns) * 1e-9, cx, cy, cz, 72 - pano_gaps(0.0f, 3.2f, 0));
            g_pano.black_ns = 0;
        }
    }
    // black at most DM_OOT_PANO_SPIN_MAX_MS (default 4000; 2500 before sprint 3b: the first area's turn at load time ran out of frames)
    if (g_pano.black_ns && (mode != 3 || (double)(now - g_pano.black_ns) > VKA_ENVF("DM_OOT_PANO_SPIN_MAX_MS", 4000.0) * 1e6)) {
        if (mode == 3) VLOG("oot pano: turn not finished after %.2f s black (step %d, loading %d, average read %u times, steady frames %u, day %.2f, %d of 72 strips)", (now - g_pano.black_ns) * 1e-9,
                            g_pano.spin, g_pano.loading, g_pano_avg_n, g_pano.steady, day_f, 72 - pano_gaps(0.0f, 3.2f, 0));
        g_pano.spin = 0; g_pano.black_ns = 0; atomic_store(&g_spin_end, 0); }   // never longer
    ub[22] = g_pano.black_ns ? 1.0f : 0.0f;
    pano_cam pe;
    if (g_pano.spin == 2) {
        cap = e.full && pano_cam_at(tk - 1, &pe) && pe.full && pano_gaps(yaw, half, 0) > 0;
    } else if (g_pano.spin) {
    } else if (g_pano.req) {
        if (e.full && pano_cam_at(tk - 1, &pe) && pe.full && !g_pano.loading) cap = 1;   // this frame and the one before at full view: the picture
        else if (vka_present_reserved() > g_pano.req_tk + 6) { g_pano.req = 0; g_pano.cap_ns = now; g_pano.drops++; }
    } else if (g_pano.filling) {
        cap = e.full && pano_cam_at(tk - 1, &pe) && pe.full && fabsf(F[1]) < 0.4226f && g_pano.rate < 1.0472f && g_pano.speed < 2.5f && now - g_pano.cap_ns >= 250000000ull &&
              pano_gaps(yaw, half, 0) > 0;
    } else if (day_f > 0.35f && g_pano.sky[7] >= 0.08f && fabsf(F[1]) < 0.4226f && g_pano.rate < 0.1396f && g_pano.speed < 12.0f && now - g_pano.cap_ns >= 2000000000ull && !odd &&
               !g_pano.loading && cut > 0 && pano_gaps(yaw, half < 0.6109f ? half : 0.6109f, 0) >= 3) {
        g_pano.req = 1; g_pano.req_tk = vka_present_reserved();
        atomic_store_explicit(&g_pano_full_until, g_pano.req_tk + 2, memory_order_relaxed);
    }
    cap = cap && !odd;
    if (cap) {
        g_pano.req = 0; g_pano.cap_ns = now; g_pano.caps++;
        if (!g_pano.org_ok) { memcpy(g_pano.org, P, sizeof g_pano.org); g_pano.org_ok = 1; }   // the cell's first picture: its camera is the origin
        pano_gaps(yaw, half, 1);
        float k = 1.0f / (float)(g_pano.nsky < 8 ? g_pano.nsky + 1 : 8);
        for (int i = 0; i < 3; i++) g_pano.csky[i] = g_pano.nsky ? g_pano.csky[i] + (sky_now[i] - g_pano.csky[i]) * k : sky_now[i];
        g_pano.nsky++; g_pano.dirty = 1;
        if (g_pano.caps <= 1000) VLOG("oot pano: picture %u%s, cell %d %d %d (%d m), yaw %.0f deg, %d of 72 strips taken, far %.0f, cut %.0f, land from %.0f", g_pano.caps,
                                      g_pano.filling ? " (filling)" : "", cx, cy, cz, size, yaw * 57.29578f, 72 - pano_gaps(0.0f, 3.2f, 0), e.c[15], cut, from);
    }
    float sk[3]; for (int i = 0; i < 3; i++) sk[i] = g_pano.nsky ? g_pano.csky[i] : sky_now[i];
    float o[3] = {P[0] - g_pano.org[0], P[1] - g_pano.org[1], P[2] - g_pano.org[2]};   // (no origin yet: the picture is empty)
    float u[20] = {R[0], R[1], R[2], tn, U[0], U[1], U[2], asp, F[0], F[1], F[2], 1.0f, *fdec, o[0], o[1], o[2], sk[0], sk[1], sk[2], 0};
    memcpy(ub, u, sizeof u);
    // sprint 3b: each picture scaled to the cell's sky brightness (pictures taken toward the sun and away from it had their own exposure: blocks with hard edges)
    float lsk = 0.2126f * sk[0] + 0.7152f * sk[1] + 0.0722f * sk[2], lnow = 0.2126f * sky_now[0] + 0.7152f * sky_now[1] + 0.0722f * sky_now[2], ex = lsk / (lnow > 0.03f ? lnow : 0.03f);
    ex = ex < 0.5f ? 0.5f : ex > 2.0f ? 2.0f : ex;
    if (cap) { float c[20] = {R[0], R[1], R[2], tn, U[0], U[1], U[2], asp, F[0], F[1], F[2], 0, *n, *fdec, vka_depth_zero() ? 0.0f : 1.0f, from, o[0], o[1], o[2], ex}; memcpy(pc, c, sizeof c); }
    if (vf >= g_pano.lframe + 600) {
        g_pano.lframe = vf;
        int nf = atomic_load(&g_pano_files);
        VLOG("oot pano: %u pictures (%u not answered), cells %u from file / %u new, %u jumps (%u odd frames), cell %d %d %d %d of 72 strips, %u saves (%u lost), files %d (%.1f MB), sky share %.2f day %.2f, turn %.1f deg/s move %.1f m/s%s",
             g_pano.caps, g_pano.drops, g_pano.hits, g_pano.news, g_pano.jumps, g_pano.odd, cx, cy, cz, 72 - pano_gaps(0.0f, 3.2f, 0), g_pano.saves, g_pano.lost, nf, atomic_load(&g_pano_fbytes) / 1e6,
             g_pano.sky[7], day_f, g_pano.rate * 57.29578f, g_pano.speed, g_pano.filling ? ", filling (full view)" : "");
    }
    return cap ? 2 : 1;
}
