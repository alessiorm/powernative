// pvrplaced: Treiber-Shim fuer PowerVR, der VK_EXT_map_memory_placed nachbaut.
// adrenotools (BananaNative DM_VK_DRIVER) laedt ihn an Stelle von vulkan.powervr.so; er laedt selbst den echten
// Treiber und haengt sich in GetInstanceProcAddr ein. Placed-Map = Speicher als OPAQUE_FD exportieren und den fd per
// mmap(MAP_SHARED|MAP_FIXED) an die Wunschadresse legen (am Pixel 10 belegt: placedtest.c, placedtest2.c).
// Nur ganze Allokationen: memoryMapRangePlaced=0, weil der dma-buf-mmap den Offset ignoriert.
// Dazu BC6H/BC7-Emulation (der Treiber kann nur BC1-5): Bilder werden als RGBA angelegt, Uploads per
// vkCmdCopyBufferToImage laufen ueber einen eigenen Zwischenpuffer, den bcdec.h beim vkQueueSubmit auf der CPU fuellt.
// CPU statt Compute-Shader, weil ein eingeschobener Dispatch den Compute-Zustand des Spiels zerstoert (BananaNative
// dedupliziert Push-Descriptoren, DM_VK_PUSH_DEDUP).
#include <android/dlext.h>
#include <android/log.h>
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <dirent.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sched.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <vector>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#define BCDEC_IMPLEMENTATION
#include "bcdec.h"
#include "bcpool.h"  // v45: BC6H/BC7-Entpacken auf festem Thread-Pool (PVRPLACED_BC_THREADS, Standard 5, 0 = seriell wie v44)
#include "bcdec_buf_spv.h"  // v48: bcbuf_bc7_spv[], bcbuf_bc6h_spv[] aus bcdec_buf.comp (PVRPLACED_BC_GPU)
// v48 Test: PVRPLACED_BC_GPU=1 entpackt auf der GPU statt im CPU-Pool. Gleicher Zwischenpuffer und dieselbe Kopie ins Bild wie der
// CPU-Pfad; nur fuellt ihn ein eigener Command-Buffer mit bcdec_buf.comp, der beim Submit VOR den Command-Buffer des Spiels gestellt
// wird (kein Dispatch im Command-Buffer des Spiels, dessen Compute-Zustand bleibt unberuehrt). Die Bloecke kopiert die CPU vorher eng
// gepackt in den Zwischenpuffer (memcpy, ~1/4 bzw. 1/8 der RGBA-Bytes). PVRPLACED_BC_GPU: 0 = aus (Standard, wie v47), 1 = GPU,
// 2 = CPU, GPU-Pfad bereit, 3 = Auto (v49: GPU zuerst, CPU nur als Notventil bei GPU-Rueckstau und freier CPU; gpu_assign);
// ab 1 live umschaltbar (bc_live_start). Test-ZIP baut mit -DPVRPLACED_BC_GPU_DEFAULT=3.
#ifndef PVRPLACED_BC_GPU_DEFAULT
#define PVRPLACED_BC_GPU_DEFAULT 0
#endif

// Zusaetzlich nach Download, damit man das Protokoll ohne adb vom Handy teilen kann.
// v44: geschrieben wird in den schnellen App-Cache (TMPDIR, internes ext4); nach Download (/sdcard, FUSE: 1-3 ms je Zugriff) kommt es nur
// am Spielende (atexit, HAL-close) oder, wenn das Spiel hart beendet wurde (force-stop), beim naechsten Start. Ohne TMPDIR wie bisher direkt.
static char g_log_cache[512];
static void log_publish() {
    if (!g_log_cache[0]) return;
    FILE *in = fopen(g_log_cache, "r"); if (!in) return;
    if (FILE *out = fopen("/storage/emulated/0/Download/pvrplaced-log.txt", "w")) {
        static char b[65536]; size_t n;
        while ((n = fread(b, 1, sizeof b, in)) > 0) fwrite(b, 1, n, out);
        fclose(out);
    }
    fclose(in);
}
static FILE *log_open() {
    const char *t = getenv("TMPDIR");
    if (!t || !*t) return fopen("/storage/emulated/0/Download/pvrplaced-log.txt", "w");
    snprintf(g_log_cache, sizeof g_log_cache, "%s/pvrplaced-log.txt", t);
    log_publish();   // das Protokoll des letzten Laufs (ohne Ende: force-stop)
    atexit(log_publish);
    return fopen(g_log_cache, "w");
}
static void shim_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void shim_log(const char *fmt, ...) {
    char s[1600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    __android_log_write(ANDROID_LOG_INFO, "pvrplaced", s);
    static FILE *f = log_open();
    if (f) { fprintf(f, "%s\n", s); fflush(f); }
}
#define LOG(...) shim_log(__VA_ARGS__)
static const char REAL_DRIVER[] = "/vendor/lib64/hw/vulkan.powervr.so";
// BC7 magenta, BC6H gruen statt entpacken, um BC-Flaechen im Bild zu sehen. Schalter: PVRPLACED_BC_DEBUG=1 oder Datei
// Download/pvrplaced-bcdebug. Erst bei vkCreateDevice gelesen: v3 las beim Laden des Treibers, da war die Env-Zeile noch nicht gesetzt.
static bool bc_debug;
static int bc_threads = 5;  // v45: BC-Pool-Threads neben dem Submit-Thread (Pixel 10: 8 Kerne), PVRPLACED_BC_THREADS
// v46: PVRPLACED_BC_KEEP_MB=<MiB> (Standard 0 = wie v45, nichts frei): ein Command-Buffer behaelt beim Neuaufzeichnen (vkBeginCommandBuffer: seine letzte Abgabe ist fertig)
// hoechstens so viele MiB Zwischenpuffer, der Rest geht an den Treiber zurueck. Sonst bleibt jeder Puffer auf dem groessten Upload stehen, den er je hatte (mind. 16 MiB je
// Block), ueber alle wiederverwendeten Command-Buffer des Replays fest im Speicher (Graphics, nicht auslagerbar)
static VkDeviceSize bc_keep = 0;
static std::atomic<uint64_t> bc_stage_bytes{0}, bc_stage_freed{0};
// PVRPLACED_DIAG_VP=0.5: nur Diagnose. Verkleinert jeden dynamischen Viewport/Scissor, damit die Pixelarbeit auf ~s^2
// faellt, Geometrie aber gleich bleibt (Bild landet in einer Ecke). Trennt Fragment- von Geometrielast.
static double diag_vp = 1.0;
static bool diag_area;  // PVRPLACED_DIAG_AREA, siehe area_scaled
static int diag_ldc;   // loadOp-Probe ctl-Feld 10, siehe beginr
static std::atomic<uint64_t> ldc_n{0};   // umgestellte Attachments seit dem letzten Protokoll
static double diag_geo = 1.0;  // ctl-Feld 3, siehe geo_cut
static bool diag_gskip;  // ctl-Feld 4: Draws mit Geometry-Shader-Pipeline weglassen, siehe gs_draw
static bool diag_gdiscard;  // ctl-Feld 5: GS-Draws laufen (Sortierung schreibt), aber mit Rasterizer-Discard
static std::unordered_map<uint64_t, uint64_t> cs_disp_n, cs_disp_groups;   // Compute-Probe: je Hash Dispatches und Workgroups im Messfenster
static bool ups_skip;   // ctl-Feld 7: Dispatches der Upscaler-Netz-Shader (dmsh_hmma16816_f16) weglassen, nur Diagnose
static bool ups_blit = true;  // ctl-Feld 8, siehe ups_replace; Standard AN seit 07.11. (16,3 -> 20,7 FPS, Bild etwas weicher)
// Eigene App (dev.nxnative.android, dev.powernative) macht GS-Umweg und Upscaler-Blit selbst: dort Shim-Varianten aus (08.11.)
static bool own_app() { static int r = -1; if (r < 0) { char b[128] = {0}; FILE *f = fopen("/proc/self/cmdline", "r"); if (f) { fread(b, 1, sizeof b - 1, f); fclose(f); } r = strstr(b, "dev.nxnative.android") || strstr(b, "dev.powernative"); } return r; }
static bool lean_mode() {
    static int m = -1;
    if (__builtin_expect(m < 0, 0)) {
        const char *d = getenv("PVRPLACED_DIAG");
        m = (own_app() && (!d || d[0] != '1')) ? 1 : 0;
    }
    return m == 1;
}
static int gs_bypass = 1;   // ctl-Feld 6: Geometry-Shader-Umweg (siehe gs_twin); Standard AN seit 07.11. (2x FPS, Zacken weg); 2 = Terrain-Prepass zusaetzlich weglassen (Probe)
static bool bc_debug_wanted() {
    const char *e = getenv("PVRPLACED_BC_DEBUG");
    return (e && *e && *e != '0') || access("/storage/emulated/0/Download/pvrplaced-bcdebug", F_OK) == 0;
}

// hardware.h / hwvulkan.h stehen nicht im NDK; die ABI ist stabil.
struct hw_module_t;
struct hw_device_t;
struct hw_module_methods_t { int (*open)(const hw_module_t *, const char *, hw_device_t **); };
struct hw_module_t {
    uint32_t tag; uint16_t module_api_version, hal_api_version; const char *id, *name, *author;
    hw_module_methods_t *methods; void *dso; uint64_t reserved[32 - 7];
};
struct hw_device_t { uint32_t tag, version; hw_module_t *module; uint64_t reserved[12]; int (*close)(hw_device_t *); };
struct hwvulkan_device_t {
    hw_device_t common;
    PFN_vkEnumerateInstanceExtensionProperties EnumerateInstanceExtensionProperties;
    PFN_vkCreateInstance CreateInstance;
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
};

static hwvulkan_device_t *real_dev, my_dev;
// shortcut: ein VkInstance, eine GPU, ein VkDevice (Pixel 10, ein Emulator-Prozess); bei mehreren pro Geraet fuehren.
static VkInstance g_inst;
static uint32_t host_visible_types;

static struct {
    PFN_vkGetDeviceProcAddr gdpa;
    PFN_vkEnumerateDeviceExtensionProperties enum_ext;
    PFN_vkGetPhysicalDeviceFeatures2 feat2, feat2khr;
    PFN_vkGetPhysicalDeviceProperties2 prop2, prop2khr;
    PFN_vkCreateDevice create_device;
    PFN_vkAllocateMemory alloc;
    PFN_vkFreeMemory free;
    PFN_vkUnmapMemory unmap;
    PFN_vkMapMemory2KHR map2, map2khr;
    PFN_vkUnmapMemory2KHR unmap2, unmap2khr;
    PFN_vkGetMemoryFdKHR get_fd;
    // BC-Emulation
    PFN_vkGetPhysicalDeviceFeatures feat1;
    PFN_vkGetPhysicalDeviceFormatProperties fmt1;
    PFN_vkGetPhysicalDeviceFormatProperties2 fmt2, fmt2khr;
    PFN_vkGetPhysicalDeviceImageFormatProperties ifp1;
    PFN_vkGetPhysicalDeviceImageFormatProperties2 ifp2, ifp2khr;
    PFN_vkGetPhysicalDeviceSparseImageFormatProperties sp1;
    PFN_vkGetPhysicalDeviceSparseImageFormatProperties2 sp2, sp2khr;
    PFN_vkCreateImage create_image;
    PFN_vkDestroyImage destroy_image;
    PFN_vkCreateImageView create_view;
    PFN_vkBindBufferMemory bind_buf;
    PFN_vkMapMemory map1;
    PFN_vkCmdCopyBufferToImage copy_b2i;
    PFN_vkBeginCommandBuffer begin_cb;
    PFN_vkFreeCommandBuffers free_cbs;
    PFN_vkQueueSubmit submit;
    // Sync-Protokoll (nur messen, durchreichen)
    PFN_vkSignalSemaphore signal, signalkhr;
    PFN_vkWaitSemaphores waitsem, waitsemkhr;
    PFN_vkWaitForFences waitfences;
    PFN_vkSetEvent setevent;
    PFN_vkCmdWaitEvents cmdwaitev;
    PFN_vkCmdWaitEvents2 cmdwaitev2, cmdwaitev2khr;
    PFN_vkCmdSetViewport setvp;
    PFN_vkCmdSetScissor setsc;
    PFN_vkCmdSetViewportWithCount setvpc, setvpcext;
    PFN_vkCmdSetScissorWithCount setscc, setsccext;
    PFN_vkCmdBeginRenderPass beginrp;
    PFN_vkCmdBeginRenderPass2 beginrp2, beginrp2khr;
    PFN_vkCmdBeginRendering beginr, beginrkhr;
    PFN_vkCmdDraw draw;
    PFN_vkCmdDrawIndexed drawidx;
    PFN_vkCmdDrawIndirect drawind;
    PFN_vkCmdDrawIndexedIndirect drawidxind;
    PFN_vkCmdDrawIndirectCount drawindc;
    PFN_vkCmdDrawIndexedIndirectCount drawidxindc;
    PFN_vkCreateGraphicsPipelines create_gp;
    PFN_vkDestroyPipeline destroy_pipe;
    PFN_vkCmdBindPipeline bind_pipe;
    PFN_vkCreateShaderModule create_sm;
    PFN_vkCmdSetRasterizerDiscardEnable setrd, setrdext;
    PFN_vkCmdBindIndexBuffer bindib;
    PFN_vkCmdPushDescriptorSetKHR push_ds;
    PFN_vkCreateComputePipelines create_cp;
    PFN_vkCmdDispatch dispatch;
    PFN_vkCmdDispatchIndirect dispatch_ind;
    PFN_vkCmdBlitImage blit;
    PFN_vkCmdPipelineBarrier pbarrier;
    VkResult (VKAPI_PTR *release)(VkQueue, uint32_t, const VkSemaphore *, VkImage, int *);  // vkQueueSignalReleaseImageANDROID
} R;
// Eigene Aufrufe des Shims (Zwischenpuffer), unabhaengig davon, was die App abfragt.
static struct {
    VkDevice dev;
    PFN_vkCreateBuffer create_buffer;
    PFN_vkDestroyBuffer destroy_buffer;
    PFN_vkGetBufferMemoryRequirements buf_req;
    PFN_vkBindBufferMemory bind_buf;
    PFN_vkAllocateMemory alloc;
    PFN_vkFreeMemory free;
    PFN_vkMapMemory map1;
    PFN_vkCmdCopyBufferToImage copy_b2i;
    VkPhysicalDeviceMemoryProperties mp;
    // v48 PVRPLACED_BC_GPU: eigene Pipeline und Command-Buffer
    PFN_vkAllocateCommandBuffers alloc_cbs;
    PFN_vkFreeCommandBuffers free_cbs;
    PFN_vkBeginCommandBuffer begin_cb;
    PFN_vkEndCommandBuffer end_cb;
    PFN_vkCmdBindPipeline bind_pipe;
    PFN_vkCmdPushDescriptorSetKHR push_ds;
    PFN_vkCmdPushConstants push_c;
    PFN_vkCmdDispatch dispatch;
    PFN_vkCmdPipelineBarrier pbarrier;
    VkCommandPool pool;
    VkPipelineLayout lay;
    VkPipeline pipe[2];   // 0 = BC6H, 1 = BC7
    // v49 Auto: eigene Abgabe mit Fence, Timestamps im Entpack-Command-Buffer
    PFN_vkQueueSubmit queue_submit;
    PFN_vkCreateFence create_fence;
    PFN_vkDestroyFence destroy_fence;
    PFN_vkResetFences reset_fences;
    PFN_vkGetFenceStatus fence_status;
    PFN_vkCmdResetQueryPool reset_qp;
    PFN_vkCmdWriteTimestamp write_ts;
    PFN_vkGetQueryPoolResults get_qp;
    VkQueryPool qp;       // VK_NULL_HANDLE: die Queue hat keine Timestamps, GPU-Zeit wird dann nicht gemessen
    double ts_ns;         // ns je Tick
} D;
// v48: gpu_ok = Pipelines bereit (Zwischenpuffer dann mit STORAGE und Platz fuer die Bloecke).
// v49: bc_mode = wer entpackt: 0 CPU (wie v47), 1 GPU, 3 Auto (je Abgabe auf CPU und GPU verteilt, siehe gpu_assign).
// Live umschalten: PVRPLACED_BC_GPU (Schnellmenue) oder Download/pvrplaced-bcgpu.txt mit 0, 1 oder 3, einmal pro Sekunde gelesen (bc_live).
enum { BCM_CPU = 0, BCM_GPU = 1, BCM_AUTO = 3 };
static bool gpu_ok;
static std::atomic<int> bc_mode{BCM_CPU};
static std::atomic<bool> au_help{false};   // v49 Auto: die CPU darf mitentpacken (gpu_assign)
static void bc_live_start();

// v48: Pipelines fuer PVRPLACED_BC_GPU. false = bleibt beim CPU-Pfad.
// shortcut: Command-Pool fuer die Queue-Familie der ersten VkDeviceQueueCreateInfo (BananaNative: eine Queue); bei mehreren Familien zuordnen.
enum { GQ = 1024 };   // v49: Timestamp-Paare (eines je Spiel-Command-Buffer mit Entpack-Command-Buffer)
static bool gpu_setup(VkDevice dev, PFN_vkGetDeviceProcAddr gdpa, uint32_t family, double ts_ns) {
#define GP(f, n) D.f = (decltype(D.f))gdpa(dev, n)
    GP(alloc_cbs, "vkAllocateCommandBuffers"); GP(free_cbs, "vkFreeCommandBuffers"); GP(begin_cb, "vkBeginCommandBuffer"); GP(end_cb, "vkEndCommandBuffer");
    GP(bind_pipe, "vkCmdBindPipeline"); GP(push_ds, "vkCmdPushDescriptorSetKHR"); GP(push_c, "vkCmdPushConstants"); GP(dispatch, "vkCmdDispatch");
    GP(pbarrier, "vkCmdPipelineBarrier");
    GP(queue_submit, "vkQueueSubmit"); GP(create_fence, "vkCreateFence"); GP(destroy_fence, "vkDestroyFence"); GP(reset_fences, "vkResetFences");
    GP(fence_status, "vkGetFenceStatus"); GP(reset_qp, "vkCmdResetQueryPool"); GP(write_ts, "vkCmdWriteTimestamp"); GP(get_qp, "vkGetQueryPoolResults");
#undef GP
    if (!D.push_ds || !D.queue_submit || !D.create_fence || !D.fence_status) return false;
    if (ts_ns > 0 && D.reset_qp && D.write_ts && D.get_qp) {
        auto create_qp = (PFN_vkCreateQueryPool)gdpa(dev, "vkCreateQueryPool");
        VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, 2 * GQ};
        if (create_qp && !create_qp(dev, &qi, nullptr, &D.qp)) D.ts_ns = ts_ns; else D.qp = VK_NULL_HANDLE;
    }
    auto create_sm = (PFN_vkCreateShaderModule)gdpa(dev, "vkCreateShaderModule");
    auto destroy_sm = (PFN_vkDestroyShaderModule)gdpa(dev, "vkDestroyShaderModule");
    auto create_dsl = (PFN_vkCreateDescriptorSetLayout)gdpa(dev, "vkCreateDescriptorSetLayout");
    auto create_pl = (PFN_vkCreatePipelineLayout)gdpa(dev, "vkCreatePipelineLayout");
    auto create_cp = (PFN_vkCreateComputePipelines)gdpa(dev, "vkCreateComputePipelines");
    auto create_pool = (PFN_vkCreateCommandPool)gdpa(dev, "vkCreateCommandPool");
    VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo dci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, 2, b};
    VkDescriptorSetLayout dsl;
    if (create_dsl(dev, &dci, nullptr, &dsl)) return false;
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 24};
    VkPipelineLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &dsl, 1, &pr};
    if (create_pl(dev, &lci, nullptr, &D.lay)) return false;
    const uint32_t *code[2] = {bcbuf_bc6h_spv, bcbuf_bc7_spv};
    const size_t size[2] = {sizeof bcbuf_bc6h_spv, sizeof bcbuf_bc7_spv};
    for (int i = 0; i < 2; i++) {
        VkShaderModuleCreateInfo mci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, size[i], code[i]};
        VkShaderModule sm;
        if (create_sm(dev, &mci, nullptr, &sm)) return false;
        VkComputePipelineCreateInfo pci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        pci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main"};
        pci.layout = D.lay;
        VkResult r = create_cp(dev, VK_NULL_HANDLE, 1, &pci, nullptr, &D.pipe[i]);
        destroy_sm(dev, sm, nullptr);
        if (r) return false;
    }
    VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
    return create_pool(dev, &pci, nullptr, &D.pool) == VK_SUCCESS;
}

struct Mem { VkDeviceSize size; void *placed; uint8_t *host; };  // host: Abbildung ab Offset 0 (App, Treiber oder placed)
static std::mutex mu;
static std::unordered_map<VkDeviceMemory, Mem> mems;  // nur exportierte (host-visible) Allokationen

static size_t page_round(VkDeviceSize n) { size_t p = getpagesize(); return (n + p - 1) / p * p; }

// Nimmt die Struktur vom Typ t aus der pNext-Kette (der Treiber kennt sie nicht); relink haengt sie wieder ein.
struct Unlinked { VkBaseOutStructure **at, *s; };
static Unlinked unlink(const void *head, VkStructureType t) {
    for (auto **pp = &((VkBaseOutStructure *)head)->pNext; *pp; pp = &(*pp)->pNext)
        if ((*pp)->sType == t) { Unlinked u{pp, *pp}; *pp = u.s->pNext; return u; }
    return {nullptr, nullptr};
}
static void relink(Unlinked u) { if (u.s) *u.at = u.s; }
static const void *find(const void *chain, VkStructureType t) {
    for (auto *s = (const VkBaseInStructure *)chain; s; s = s->pNext) if (s->sType == t) return s;
    return nullptr;
}

// ---- v50: was der Treiber selbst kann, bleibt bei ihm ----
// Andere PowerVR-Chips oder neuere Treiber koennen BC7, BC6H oder VK_EXT_map_memory_placed vielleicht selbst; dann reicht der Shim durch, statt zu bremsen.
// PVRPLACED_NATIVE=0 erzwingt die Emulation (falls ein Treiber etwas meldet, das nicht geht).
static bool nat_placed, nat_bc7, nat_bc6, has_bc1, feat_bc;
static void probe(VkPhysicalDevice pd) {   // shortcut: eine GPU, wie g_inst
    static std::once_flag once;
    std::call_once(once, [pd] {
        auto g = [](const char *n) { return real_dev->GetInstanceProcAddr(g_inst, n); };
        auto fmt = (PFN_vkGetPhysicalDeviceFormatProperties)g("vkGetPhysicalDeviceFormatProperties");
        auto ext = (PFN_vkEnumerateDeviceExtensionProperties)g("vkEnumerateDeviceExtensionProperties");
        auto feat = (PFN_vkGetPhysicalDeviceFeatures2)g("vkGetPhysicalDeviceFeatures2");
        if (!fmt || !ext || !feat) { has_bc1 = true; LOG("v50: Treiber nicht abfragbar, alles emuliert"); return; }
        auto can = [&](VkFormat f) {
            const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            VkFormatProperties p = {}; fmt(pd, f, &p); return (p.optimalTilingFeatures & need) == need;
        };
        uint32_t c = 0; ext(pd, nullptr, &c, nullptr);
        std::vector<VkExtensionProperties> v(c); ext(pd, nullptr, &c, v.data()); v.resize(c);
        bool placed = std::any_of(v.begin(), v.end(), [](auto &e) { return !strcmp(e.extensionName, VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME); });
        VkPhysicalDeviceMapMemoryPlacedFeaturesEXT mp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, placed ? &mp : nullptr}; feat(pd, &f2);
        feat_bc = f2.features.textureCompressionBC;
        has_bc1 = can(VK_FORMAT_BC1_RGBA_UNORM_BLOCK);
        const char *e = getenv("PVRPLACED_NATIVE");
        if (!e || *e != '0') {
            nat_placed = placed && mp.memoryMapPlaced;
            nat_bc7 = can(VK_FORMAT_BC7_UNORM_BLOCK) && can(VK_FORMAT_BC7_SRGB_BLOCK);
            nat_bc6 = can(VK_FORMAT_BC6H_UFLOAT_BLOCK) && can(VK_FORMAT_BC6H_SFLOAT_BLOCK);
        }
        // Fuer die App (vka.h vka_bc_shim): diese Bilder sind echte BC-Bilder. Bit 0 BC7, Bit 1 BC6H. Das Entpacken im Hintergrund setzt RGBA-Bilder voraus: dann aus
        setenv("PVRPLACED_BC_NATIVE", nat_bc7 && nat_bc6 ? "3" : nat_bc6 ? "2" : nat_bc7 ? "1" : "0", 1);
        if (nat_bc7 || nat_bc6) unsetenv("PVRPLACED_BC_OPS");
        VkPhysicalDeviceProperties pr = {};
        if (auto prop = (PFN_vkGetPhysicalDeviceProperties)g("vkGetPhysicalDeviceProperties")) prop(pd, &pr);
        LOG("v50: %s (device %#x, driver %u): placed maps %s, BC7 %s, BC6H %s, BC1-5 %s", pr.deviceName, pr.deviceID, pr.driverVersion, nat_placed ? "native" : "emulated",
            nat_bc7 ? "native" : "emulated", nat_bc6 ? "native" : "emulated", has_bc1 ? "native" : "MISSING");
    });
}

// ---- Geraete-Abfragen: Extension, Features, Properties ----

static VKAPI_ATTR VkResult VKAPI_CALL my_enum_ext(VkPhysicalDevice pd, const char *layer, uint32_t *n, VkExtensionProperties *out) {
    probe(pd);
    if (layer || nat_placed) return R.enum_ext(pd, layer, n, out);
    uint32_t c = 0;
    VkResult r = R.enum_ext(pd, nullptr, &c, nullptr);
    std::vector<VkExtensionProperties> v(c);
    if (!r) r = R.enum_ext(pd, nullptr, &c, v.data());
    if (r < 0) return r;
    v.resize(c);
    VkExtensionProperties e{};
    strcpy(e.extensionName, VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME);
    e.specVersion = VK_EXT_MAP_MEMORY_PLACED_SPEC_VERSION;
    v.push_back(e);
    if (!out) { *n = v.size(); return VK_SUCCESS; }
    uint32_t k = std::min<uint32_t>(*n, v.size());
    memcpy(out, v.data(), k * sizeof *out);
    *n = k;
    return k < v.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

static void features(PFN_vkGetPhysicalDeviceFeatures2 fn, VkPhysicalDevice pd, VkPhysicalDeviceFeatures2 *f) {
    probe(pd);
    Unlinked u = nat_placed ? Unlinked{} : unlink(f, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT);
    fn(pd, f);
    relink(u);
    if (auto *p = (VkPhysicalDeviceMapMemoryPlacedFeaturesEXT *)u.s) {
        p->memoryMapPlaced = VK_TRUE;
        p->memoryMapRangePlaced = VK_FALSE;  // dma-buf-mmap ignoriert den Offset
        p->memoryUnmapReserve = VK_TRUE;
    }
    if (has_bc1) f->features.textureCompressionBC = VK_TRUE;  // BC1-5 nativ (der Treiber 26.1 meldet das Feature trotzdem mit 0), BC6H/BC7 nativ oder emuliert
}
static VKAPI_ATTR void VKAPI_CALL my_feat1(VkPhysicalDevice pd, VkPhysicalDeviceFeatures *f) {
    probe(pd);
    R.feat1(pd, f);
    if (has_bc1) f->textureCompressionBC = VK_TRUE;
}
static VKAPI_ATTR void VKAPI_CALL my_feat2(VkPhysicalDevice pd, VkPhysicalDeviceFeatures2 *f) { features(R.feat2, pd, f); }
static VKAPI_ATTR void VKAPI_CALL my_feat2khr(VkPhysicalDevice pd, VkPhysicalDeviceFeatures2 *f) { features(R.feat2khr, pd, f); }

static void properties(PFN_vkGetPhysicalDeviceProperties2 fn, VkPhysicalDevice pd, VkPhysicalDeviceProperties2 *p) {
    probe(pd);
    Unlinked u = nat_placed ? Unlinked{} : unlink(p, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_PROPERTIES_EXT);
    fn(pd, p);
    relink(u);
    if (u.s) ((VkPhysicalDeviceMapMemoryPlacedPropertiesEXT *)u.s)->minPlacedMemoryMapAlignment = getpagesize();
}
static VKAPI_ATTR void VKAPI_CALL my_prop2(VkPhysicalDevice pd, VkPhysicalDeviceProperties2 *p) { properties(R.prop2, pd, p); }
static VKAPI_ATTR void VKAPI_CALL my_prop2khr(VkPhysicalDevice pd, VkPhysicalDeviceProperties2 *p) { properties(R.prop2khr, pd, p); }

// ---- BC6H/BC7: Formatabfragen ----

// Ersatzformat fuer BC6H/BC7, die der Treiber nicht selbst kann (probe); sonst UNDEFINED = durchreichen.
static VkFormat bc_subst(VkFormat f) {
    switch (f) {
    case VK_FORMAT_BC7_UNORM_BLOCK: return nat_bc7 ? VK_FORMAT_UNDEFINED : VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_BC7_SRGB_BLOCK: return nat_bc7 ? VK_FORMAT_UNDEFINED : VK_FORMAT_R8G8B8A8_SRGB;
    case VK_FORMAT_BC6H_UFLOAT_BLOCK:
    case VK_FORMAT_BC6H_SFLOAT_BLOCK: return nat_bc6 ? VK_FORMAT_UNDEFINED : VK_FORMAT_R16G16B16A16_SFLOAT;
    default: return VK_FORMAT_UNDEFINED;
    }
}
static bool is_bc7(VkFormat f) { return f == VK_FORMAT_BC7_UNORM_BLOCK || f == VK_FORMAT_BC7_SRGB_BLOCK; }

// Gemeldet wird, was BC1 kann (Sampeln, Filtern, Kopieren): dasselbe gilt fuer die RGBA-Ersatzbilder.
static VkFormat bc_ref(VkFormat f) { return has_bc1 ? VK_FORMAT_BC1_RGBA_UNORM_BLOCK : bc_subst(f); }
static VKAPI_ATTR void VKAPI_CALL my_fmt1(VkPhysicalDevice pd, VkFormat f, VkFormatProperties *p) {
    probe(pd);
    R.fmt1(pd, bc_subst(f) ? bc_ref(f) : f, p);
}
static VKAPI_ATTR void VKAPI_CALL my_fmt2(VkPhysicalDevice pd, VkFormat f, VkFormatProperties2 *p) {
    probe(pd);
    R.fmt2(pd, bc_subst(f) ? bc_ref(f) : f, p);
}
static VKAPI_ATTR void VKAPI_CALL my_fmt2khr(VkPhysicalDevice pd, VkFormat f, VkFormatProperties2 *p) {
    probe(pd);
    R.fmt2khr(pd, bc_subst(f) ? bc_ref(f) : f, p);
}

static const VkImageUsageFlags BC_NO_USAGE = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                             VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
static VKAPI_ATTR VkResult VKAPI_CALL my_ifp1(VkPhysicalDevice pd, VkFormat f, VkImageType t, VkImageTiling ti,
                                              VkImageUsageFlags u, VkImageCreateFlags fl, VkImageFormatProperties *p) {
    probe(pd);
    VkFormat s = bc_subst(f);
    if (!s) return R.ifp1(pd, f, t, ti, u, fl, p);
    if (u & BC_NO_USAGE || ti != VK_IMAGE_TILING_OPTIMAL) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    return R.ifp1(pd, s, t, ti, u, fl & ~VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT, p);
}
static VkResult ifp2(PFN_vkGetPhysicalDeviceImageFormatProperties2 fn, VkPhysicalDevice pd,
                     const VkPhysicalDeviceImageFormatInfo2 *i, VkImageFormatProperties2 *p) {
    probe(pd);
    VkFormat s = bc_subst(i->format);
    if (!s) return fn(pd, i, p);
    if (i->usage & BC_NO_USAGE || i->tiling != VK_IMAGE_TILING_OPTIMAL) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    VkPhysicalDeviceImageFormatInfo2 c = *i;
    c.format = s;
    c.flags &= ~VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
    Unlinked u = unlink(&c, VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO);  // listet BC-Formate, die der Treiber ablehnt
    VkResult r = fn(pd, &c, p);
    relink(u);
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL my_ifp2(VkPhysicalDevice pd, const VkPhysicalDeviceImageFormatInfo2 *i, VkImageFormatProperties2 *p) { return ifp2(R.ifp2, pd, i, p); }
static VKAPI_ATTR VkResult VKAPI_CALL my_ifp2khr(VkPhysicalDevice pd, const VkPhysicalDeviceImageFormatInfo2 *i, VkImageFormatProperties2 *p) { return ifp2(R.ifp2khr, pd, i, p); }

// Sparse gibt es fuer die Ersatzbilder nicht: BananaNative nimmt dann dichte Bilder.
static VKAPI_ATTR void VKAPI_CALL my_sp1(VkPhysicalDevice pd, VkFormat f, VkImageType t, VkSampleCountFlagBits s, VkImageUsageFlags u,
                                         VkImageTiling ti, uint32_t *n, VkSparseImageFormatProperties *p) {
    probe(pd);
    if (bc_subst(f)) *n = 0;
    else R.sp1(pd, f, t, s, u, ti, n, p);
}
static VKAPI_ATTR void VKAPI_CALL my_sp2(VkPhysicalDevice pd, const VkPhysicalDeviceSparseImageFormatInfo2 *i, uint32_t *n, VkSparseImageFormatProperties2 *p) {
    probe(pd);
    if (bc_subst(i->format)) *n = 0;
    else R.sp2(pd, i, n, p);
}
static VKAPI_ATTR void VKAPI_CALL my_sp2khr(VkPhysicalDevice pd, const VkPhysicalDeviceSparseImageFormatInfo2 *i, uint32_t *n, VkSparseImageFormatProperties2 *p) {
    probe(pd);
    if (bc_subst(i->format)) *n = 0;
    else R.sp2khr(pd, i, n, p);
}

static VKAPI_ATTR VkResult VKAPI_CALL my_create_device(VkPhysicalDevice pd, const VkDeviceCreateInfo *ci,
                                                       const VkAllocationCallbacks *a, VkDevice *dev) {
    probe(pd);
    std::vector<const char *> ext;
    bool has_fd = false;
    for (uint32_t i = 0; i < ci->enabledExtensionCount; i++) {
        const char *e = ci->ppEnabledExtensionNames[i];
        if (!nat_placed && !strcmp(e, VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME)) continue;
        has_fd |= !strcmp(e, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
        ext.push_back(e);
    }
    if (!has_fd && !nat_placed) ext.push_back(VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);  // external_memory selbst ist seit 1.1 Kern
    VkDeviceCreateInfo c = *ci;
    c.enabledExtensionCount = ext.size();
    c.ppEnabledExtensionNames = ext.data();
    Unlinked u = nat_placed ? Unlinked{} : unlink(&c, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT);
    // textureCompressionBC kennt der Treiber nicht (meldet 0): vor dem Durchreichen abschalten, danach zuruecksetzen
    VkPhysicalDeviceFeatures ef;
    if (!feat_bc && c.pEnabledFeatures && c.pEnabledFeatures->textureCompressionBC) {
        ef = *c.pEnabledFeatures;
        ef.textureCompressionBC = VK_FALSE;
        c.pEnabledFeatures = &ef;
    }
    auto *f2 = (VkPhysicalDeviceFeatures2 *)find(c.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
    VkBool32 bc = f2 ? f2->features.textureCompressionBC : VK_FALSE;
    if (f2 && !feat_bc) f2->features.textureCompressionBC = VK_FALSE;
    VkResult r = R.create_device(pd, &c, a, dev);
    if (f2) f2->features.textureCompressionBC = bc;
    relink(u);
    if (r) return r;

    auto gdpa = (PFN_vkGetDeviceProcAddr)real_dev->GetInstanceProcAddr(g_inst, "vkGetDeviceProcAddr");
    R.get_fd = (PFN_vkGetMemoryFdKHR)gdpa(*dev, "vkGetMemoryFdKHR");
    D.dev = *dev;
    D.create_buffer = (PFN_vkCreateBuffer)gdpa(*dev, "vkCreateBuffer");
    D.destroy_buffer = (PFN_vkDestroyBuffer)gdpa(*dev, "vkDestroyBuffer");
    D.buf_req = (PFN_vkGetBufferMemoryRequirements)gdpa(*dev, "vkGetBufferMemoryRequirements");
    D.bind_buf = (PFN_vkBindBufferMemory)gdpa(*dev, "vkBindBufferMemory");
    D.alloc = (PFN_vkAllocateMemory)gdpa(*dev, "vkAllocateMemory");
    D.free = (PFN_vkFreeMemory)gdpa(*dev, "vkFreeMemory");
    D.map1 = (PFN_vkMapMemory)gdpa(*dev, "vkMapMemory");
    D.copy_b2i = (PFN_vkCmdCopyBufferToImage)gdpa(*dev, "vkCmdCopyBufferToImage");
    VkPhysicalDeviceMemoryProperties &mp = D.mp;
    ((PFN_vkGetPhysicalDeviceMemoryProperties)real_dev->GetInstanceProcAddr(g_inst, "vkGetPhysicalDeviceMemoryProperties"))(pd, &mp);
    host_visible_types = 0;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) host_visible_types |= 1u << i;
    R.blit = (PFN_vkCmdBlitImage)gdpa(*dev, "vkCmdBlitImage");
    R.pbarrier = (PFN_vkCmdPipelineBarrier)gdpa(*dev, "vkCmdPipelineBarrier");
    bc_debug = bc_debug_wanted();
    if (const char *e = getenv("PVRPLACED_BC_THREADS")) bc_threads = std::clamp(atoi(e), 0, 7);
    {
        const char *e = getenv("PVRPLACED_BC_GPU");
        const int want = e ? atoi(e) : PVRPLACED_BC_GPU_DEFAULT;   // 0 = aus/CPU, 1 = GPU, 2 = CPU mit GPU-Pfad bereit, 3 = Auto
        bool push = false;
        for (uint32_t i = 0; i < ci->enabledExtensionCount; i++) push |= !strcmp(ci->ppEnabledExtensionNames[i], VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
        double ts_ns = 0;   // v49: Timestamps der Queue-Familie (GPU-Zeit des Entpackens)
        if (ci->queueCreateInfoCount) {
            const uint32_t fam = ci->pQueueCreateInfos[0].queueFamilyIndex;
            auto qfp = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)real_dev->GetInstanceProcAddr(g_inst, "vkGetPhysicalDeviceQueueFamilyProperties");
            auto gpp = (PFN_vkGetPhysicalDeviceProperties)real_dev->GetInstanceProcAddr(g_inst, "vkGetPhysicalDeviceProperties");
            uint32_t nq = 0; VkQueueFamilyProperties qp[16];
            if (qfp && gpp) { qfp(pd, &nq, nullptr); nq = std::min(nq, 16u); qfp(pd, &nq, qp); VkPhysicalDeviceProperties pp; gpp(pd, &pp);
                              if (fam < nq && qp[fam].timestampValidBits) ts_ns = pp.limits.timestampPeriod; }
        }
        gpu_ok = (want > 0 || PVRPLACED_BC_GPU_DEFAULT > 0) && push && ci->queueCreateInfoCount && gpu_setup(*dev, gdpa, ci->pQueueCreateInfos[0].queueFamilyIndex, ts_ns);
        if ((want > 0 || PVRPLACED_BC_GPU_DEFAULT > 0) && !gpu_ok)
            LOG("v48: PVRPLACED_BC_GPU nicht moeglich (%s), BC6H/BC7 weiter auf der CPU", push ? "Pipeline/Pool fehlgeschlagen" : "App aktiviert VK_KHR_push_descriptor nicht");
        if (gpu_ok) {
            bc_mode.store(want == 1 ? BCM_GPU : want == 3 ? BCM_AUTO : BCM_CPU);
            LOG("v49: BC6H/BC7 starten mit %s; live umschalten mit PVRPLACED_BC_GPU (Schnellmenue) oder Download/pvrplaced-bcgpu.txt (0 = CPU, 1 = GPU, 3 = Auto); GPU-Zeit %s%s",
                want == 1 ? "GPU" : want == 3 ? "Auto" : "CPU", D.qp ? "gemessen" : "NICHT messbar (keine Timestamps), Auto schaetzt",
                bc_debug ? "; PVRPLACED_BC_DEBUG gilt nur auf der CPU" : "");
            bc_live_start();
        }
    }
    if (const char *e = getenv("PVRPLACED_BC_KEEP_MB")) { long long m = atoll(e); bc_keep = m > 0 ? (VkDeviceSize)m << 20 : 0; if (bc_keep) LOG("v46: BC-Zwischenpuffer je Command-Buffer auf %lld MiB gedeckelt (PVRPLACED_BC_KEEP_MB)", m); }
    if (const char *e = getenv("PVRPLACED_DIAG_VP")) diag_vp = std::clamp(atof(e), 0.1, 1.0);
    if (const char *e = getenv("PVRPLACED_DIAG_AREA")) diag_area = diag_vp < 1.0 && *e && *e != '0';
    if (own_app()) { gs_bypass = 0; ups_blit = false; LOG("Test-App dev.nxnative.android: GS-Umweg und Upscaler-Blit macht die App selbst, %s", lean_mode() ? "Lean-Modus (ohne Diagnose-Hooks)" : "Diagnose-Hooks AN (PVRPLACED_DIAG=1)"); }
    if (diag_vp < 1.0) LOG("DIAGNOSE: Viewport/Scissor x%.2f (Pixelarbeit ~x%.2f, Bild absichtlich falsch), Render-Area %s", diag_vp,
                           diag_vp * diag_vp, diag_area ? "MIT verkleinert" : "unveraendert");
    LOG("Geraet erstellt: placed %s, host-visible Typen 0x%x, vkGetMemoryFdKHR %s, BC %s, BC-Pool %d Threads + Submit-Thread%s", nat_placed ? "vom Treiber" : "nachgebaut", host_visible_types,
        R.get_fd ? "da" : "FEHLT", bc_debug ? "als FARBFLAECHEN (Farbschalter an)" : "entpackt", bc_threads, bc_threads ? "" : " (seriell wie v44)");
    return VK_SUCCESS;
}

// ---- Speicher: exportieren, fest einblenden, freigeben ----

static VKAPI_ATTR VkResult VKAPI_CALL my_alloc(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *m) {
    bool exp = host_visible_types >> ai->memoryTypeIndex & 1;
    for (auto *s = (const VkBaseInStructure *)ai->pNext; s && exp; s = s->pNext)
        exp = s->sType != VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO && s->sType != VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR &&
              s->sType != VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID &&
              s->sType != VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT;
    if (!exp) return R.alloc(d, ai, a, m);
    if (nat_placed) {   // nicht exportieren, nur merken (die BC-Emulation liest ueber die CPU-Adresse)
        VkResult r = R.alloc(d, ai, a, m);
        if (!r) { std::lock_guard<std::mutex> l(mu); mems[*m] = {ai->allocationSize, nullptr, nullptr}; }
        return r;
    }
    // shortcut: Puffer werden ohne VkExternalMemoryBufferCreateInfo gebunden (Spec verlangt es); shimtest prueft,
    // dass PowerVR das hinnimmt. Falls nicht: vkCreateBuffer mit abfangen.
    VkExportMemoryAllocateInfo e = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, ai->pNext, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
    VkMemoryAllocateInfo c = *ai;
    c.pNext = &e;
    VkResult r = R.alloc(d, &c, a, m);
    if (!r) { std::lock_guard<std::mutex> l(mu); mems[*m] = {ai->allocationSize, nullptr, nullptr}; }
    return r;
}

// Loest die feste Abbildung; reserve laesst den Bereich als PROT_NONE belegt, damit keine Luecke entsteht.
static void unplace(VkDeviceMemory m, bool reserve) {
    std::lock_guard<std::mutex> l(mu);
    auto it = mems.find(m);
    if (it == mems.end()) return;
    it->second.host = nullptr;
    if (!it->second.placed) return;
    void *p = it->second.placed;
    it->second.placed = nullptr;
    if (reserve) mmap(p, page_round(it->second.size), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
    else munmap(p, page_round(it->second.size));
}

// Merkt die CPU-Adresse von Offset 0, damit die BC-Emulation die Bloecke der App lesen kann.
static void set_host(VkDeviceMemory m, void *p, VkDeviceSize off) {
    std::lock_guard<std::mutex> l(mu);
    auto it = mems.find(m);
    if (it != mems.end()) it->second.host = (uint8_t *)p - off;
}
static VKAPI_ATTR VkResult VKAPI_CALL my_map1(VkDevice d, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize n, VkMemoryMapFlags f, void **pp) {
    VkResult r = R.map1(d, m, off, n, f, pp);
    if (!r) set_host(m, *pp, off);
    return r;
}

static VkResult map2(PFN_vkMapMemory2KHR fn, VkDevice d, const VkMemoryMapInfoKHR *mi, void **pp) {
    if (nat_placed || !(mi->flags & VK_MEMORY_MAP_PLACED_BIT_EXT)) {
        VkResult r = fn(d, mi, pp);
        if (!r) set_host(mi->memory, *pp, mi->offset);
        return r;
    }
    auto *pl = (const VkMemoryMapPlacedInfoEXT *)find(mi->pNext, VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT);
    std::lock_guard<std::mutex> l(mu);
    auto it = mems.find(mi->memory);
    if (!pl || it == mems.end()) { LOG("placed map ohne Platzierung oder fuer nicht-exportierten Speicher"); return VK_ERROR_MEMORY_MAP_FAILED; }
    VkMemoryMapInfoKHR c = *mi;  // Treiber-Abbildung behalten: Flush/Invalidate des cached Typs laufen ueber sie
    c.flags = 0;
    c.pNext = nullptr;
    void *drv;
    VkResult r = fn(d, &c, &drv);
    if (r) return r;
    VkMemoryGetFdInfoKHR gi = {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, nullptr, mi->memory, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
    int fd = -1;
    r = R.get_fd(d, &gi, &fd);
    void *at = r ? MAP_FAILED : mmap(pl->pPlacedAddress, page_round(it->second.size), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
    if (fd >= 0) close(fd);
    if (at == MAP_FAILED) {
        LOG("placed map an %p fehlgeschlagen (vkGetMemoryFdKHR %d, errno %d)", pl->pPlacedAddress, r, errno);
        R.unmap(d, mi->memory);
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    it->second.placed = at;
    it->second.host = (uint8_t *)at;
    *pp = at;
    return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL my_map2(VkDevice d, const VkMemoryMapInfoKHR *mi, void **pp) { return map2(R.map2, d, mi, pp); }
static VKAPI_ATTR VkResult VKAPI_CALL my_map2khr(VkDevice d, const VkMemoryMapInfoKHR *mi, void **pp) { return map2(R.map2khr, d, mi, pp); }

static VkResult unmap2(PFN_vkUnmapMemory2KHR fn, VkDevice d, const VkMemoryUnmapInfoKHR *ui) {
    unplace(ui->memory, ui->flags & VK_MEMORY_UNMAP_RESERVE_BIT_EXT);
    VkMemoryUnmapInfoKHR c = *ui;
    if (!nat_placed) c.flags = 0;
    return fn(d, &c);
}
static VKAPI_ATTR VkResult VKAPI_CALL my_unmap2(VkDevice d, const VkMemoryUnmapInfoKHR *ui) { return unmap2(R.unmap2, d, ui); }
static VKAPI_ATTR VkResult VKAPI_CALL my_unmap2khr(VkDevice d, const VkMemoryUnmapInfoKHR *ui) { return unmap2(R.unmap2khr, d, ui); }
static VKAPI_ATTR void VKAPI_CALL my_unmap(VkDevice d, VkDeviceMemory m) { unplace(m, false); R.unmap(d, m); }

static VKAPI_ATTR void VKAPI_CALL my_free(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) {
    unplace(m, true);  // Bereich bleibt belegt; BananaNative kommt mit beiden Treiber-Verhalten klar
    { std::lock_guard<std::mutex> l(mu); mems.erase(m); }
    R.free(d, m, a);
}

// ---- BC6H/BC7: Bilder, Uploads, Entpacken beim Submit ----

static std::unordered_map<VkImage, VkFormat> bc_images;                               // Ersatzbild -> BC-Originalformat
static std::unordered_map<VkBuffer, std::pair<VkDeviceMemory, VkDeviceSize>> buffers;  // Puffer -> Speicher, Offset

struct Chunk { VkBuffer buf; VkDeviceMemory mem; uint8_t *ptr; VkDeviceSize size; };
// v48 (bc_gpu): obuf/ooff = RGBA-Ziel (dst) als Puffer, bbuf/boff/bptr = eng gepackte BC-Bloecke fuer den Shader
struct Decode { VkBuffer src; VkBufferImageCopy r; VkFormat fmt; uint8_t *dst; VkDeviceSize row, layer;
                VkBuffer obuf = VK_NULL_HANDLE, bbuf = VK_NULL_HANDLE; VkDeviceSize ooff = 0, boff = 0; uint8_t *bptr = nullptr;
                bool gpu = false; };   // v49: diese Region entpackt die GPU (festgelegt beim ersten Submit nach der Aufzeichnung)
// Zwischenpuffer gehoeren dem Command-Buffer und werden bei jedem Neuaufzeichnen wiederverwendet.
// v47: kick 0 = entpackt beim Submit (wie v46), 1 = entpackt gerade im Hintergrund (pv_bc_kick), 2 = schon entpackt
// v48: gcb = eigener Entpack-Command-Buffer (bc_gpu), grec = seit dem letzten vkBeginCommandBuffer des Spiels aufgezeichnet
struct Cb { std::vector<Chunk> chunks; size_t cur = 0; VkDeviceSize off = 0; std::vector<Decode> todo; int kick = 0;
            VkCommandBuffer gcb = VK_NULL_HANDLE; bool grec = false;
            bool gany = false;   // v49: gcb ist aufgezeichnet und hat Regionen (sonst entpackt alles die CPU)
            int qi = -1;         // v49: Timestamp-Paar 2*qi, 2*qi+1 in D.qp (-1: keins)
            uint64_t gbytes = 0; };   // v49: RGBA-Bytes, die gcb entpackt
static std::unordered_map<VkCommandBuffer, Cb> cbs;
static std::atomic<uint32_t> n_bc_imgs{0}, n_cbs{0}, n_bc_cbs{0};
static std::atomic<uint64_t> bc_regions{0}, bc_bytes{0}, bc_missing{0};

struct ImgInfo { VkFormat fmt; VkExtent3D ext; };
static std::unordered_map<VkImage, ImgInfo> img_info;
struct ViewInfo { VkImage img; uint32_t mip, layer; };
static std::unordered_map<VkImageView, ViewInfo> view_info;
static VKAPI_ATTR VkResult VKAPI_CALL my_create_image(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *img) {
    VkFormat s = bc_subst(ci->format);
    const bool lean = lean_mode();
    if (!s && lean) return R.create_image(d, ci, a, img);
    struct Rec { bool record; const VkImageCreateInfo *ci; VkImage *img; VkFormat f; ~Rec() { if (record && *img) { std::lock_guard<std::mutex> l(mu); img_info[*img] = {f, ci->extent}; } } } rec{!lean, ci, img, s ? s : ci->format};
    if (!s) return R.create_image(d, ci, a, img);
    VkImageCreateInfo c = *ci;
    c.format = s;
    c.flags &= ~VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
    Unlinked u = unlink(&c, VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO);
    std::vector<VkFormat> fl;
    VkImageFormatListCreateInfo list = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, c.pNext};
    if (auto *o = (const VkImageFormatListCreateInfo *)u.s) {
        for (uint32_t i = 0; i < o->viewFormatCount; i++) fl.push_back(bc_subst(o->pViewFormats[i]) ? bc_subst(o->pViewFormats[i]) : o->pViewFormats[i]);
        list.viewFormatCount = fl.size();
        list.pViewFormats = fl.data();
        c.pNext = &list;
    }
    VkResult r = R.create_image(d, &c, a, img);
    relink(u);
    if (!r) {
        std::lock_guard<std::mutex> l(mu);
        if (bc_images.emplace(*img, ci->format).second) n_bc_imgs.fetch_add(1, std::memory_order_release);
    }
    return r;
}

static VKAPI_ATTR void VKAPI_CALL my_destroy_image(VkDevice d, VkImage img, const VkAllocationCallbacks *a) {
    const bool lean = lean_mode();
    if (!lean || n_bc_imgs.load(std::memory_order_acquire) > 0) {
        std::lock_guard<std::mutex> l(mu);
        if (bc_images.erase(img)) n_bc_imgs.fetch_sub(1, std::memory_order_release);
        if (!lean) img_info.erase(img);
    }
    R.destroy_image(d, img, a);
}

static VKAPI_ATTR VkResult VKAPI_CALL my_create_view(VkDevice d, const VkImageViewCreateInfo *vi, const VkAllocationCallbacks *a, VkImageView *v) {
    const bool lean = lean_mode();
    const uint32_t nbc = n_bc_imgs.load(std::memory_order_acquire);
    if (lean && nbc == 0) return R.create_view(d, vi, a, v);
    bool emu = false;
    if (nbc > 0) { std::lock_guard<std::mutex> l(mu); emu = bc_images.count(vi->image) != 0; }
    struct Rec { bool record; const VkImageViewCreateInfo *vi; VkImageView *v; ~Rec() { if (record && *v) { std::lock_guard<std::mutex> l(mu); view_info[*v] = {vi->image, vi->subresourceRange.baseMipLevel, vi->subresourceRange.baseArrayLayer}; } } } rec{!lean, vi, v};
    if (!emu) return R.create_view(d, vi, a, v);
    VkImageViewCreateInfo c = *vi;
    if (VkFormat s = bc_subst(vi->format)) c.format = s;
    else LOG("BC: View im Format %d auf ein BC-Ersatzbild (Block-Aliasing) wird nicht abgebildet", vi->format);
    return R.create_view(d, &c, a, v);
}

static VKAPI_ATTR VkResult VKAPI_CALL my_bind_buf(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize off) {
    VkResult r = R.bind_buf(d, b, m, off);
    if (!r) { std::lock_guard<std::mutex> l(mu); buffers[b] = {m, off}; }
    return r;
}

// Platz im Zwischenpuffer des Command-Buffers; neue Bloecke mindestens 16 MiB, host-visible + coherent.
static bool staging(Cb &c, VkDeviceSize n, VkBuffer *buf, VkDeviceSize *off, uint8_t **ptr) {
    n = (n + 15) & ~VkDeviceSize(15);
    while (c.cur < c.chunks.size() && c.off + n > c.chunks[c.cur].size) { c.cur++; c.off = 0; }
    if (c.cur == c.chunks.size()) {
        Chunk k = {};
        k.size = std::max<VkDeviceSize>(n, 16u << 20);
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, k.size,
                                 VK_BUFFER_USAGE_TRANSFER_SRC_BIT | (gpu_ok ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : 0u)};
        if (D.create_buffer(D.dev, &bi, nullptr, &k.buf)) return false;
        VkMemoryRequirements mr;
        D.buf_req(D.dev, k.buf, &mr);
        const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        uint32_t t = 0;
        while (t < D.mp.memoryTypeCount && !((mr.memoryTypeBits >> t & 1) && (D.mp.memoryTypes[t].propertyFlags & want) == want)) t++;
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, t};
        if (t == D.mp.memoryTypeCount || D.alloc(D.dev, &ai, nullptr, &k.mem)) { D.destroy_buffer(D.dev, k.buf, nullptr); return false; }
        D.bind_buf(D.dev, k.buf, k.mem, 0);
        if (D.map1(D.dev, k.mem, 0, VK_WHOLE_SIZE, 0, (void **)&k.ptr)) {
            D.destroy_buffer(D.dev, k.buf, nullptr);
            D.free(D.dev, k.mem, nullptr);
            return false;
        }
        c.chunks.push_back(k);
        c.off = 0;
        uint64_t before = bc_stage_bytes.fetch_add(k.size, std::memory_order_relaxed), after = before + k.size;
        if (before >> 26 != after >> 26) LOG("BC-Zwischenpuffer: %.0f MiB belegt (%.0f MiB bisher frei gegeben, PVRPLACED_BC_KEEP_MB=%llu)", after / 1048576.0,
                                             bc_stage_freed.load(std::memory_order_relaxed) / 1048576.0, (unsigned long long)(bc_keep >> 20));
    }
    Chunk &k = c.chunks[c.cur];
    *buf = k.buf;
    *off = c.off;
    *ptr = k.ptr + c.off;
    c.off += n;
    return true;
}

// Statt der Blockkopie: Kopie aus dem eigenen Zwischenpuffer (RGBA, ganze Bloecke), gefuellt erst beim Submit.
static VKAPI_ATTR void VKAPI_CALL my_copy_b2i(VkCommandBuffer cb, VkBuffer src, VkImage dst, VkImageLayout lay, uint32_t n, const VkBufferImageCopy *rs) {
    if (lean_mode() && n_bc_imgs.load(std::memory_order_acquire) == 0) return R.copy_b2i(cb, src, dst, lay, n, rs);
    std::lock_guard<std::mutex> l(mu);
    auto it = bc_images.find(dst);
    if (it == bc_images.end()) return R.copy_b2i(cb, src, dst, lay, n, rs);
    VkFormat fmt = it->second;
    VkDeviceSize tb = is_bc7(fmt) ? 4 : 8;  // Bytes pro Ersatz-Texel
    auto [cit, inserted] = cbs.try_emplace(cb);
    if (inserted) n_cbs.fetch_add(1, std::memory_order_release);
    Cb &c = cit->second;
    const bool was_empty = c.todo.empty();
    for (uint32_t i = 0; i < n; i++) {
        const VkBufferImageCopy &r = rs[i];
        uint32_t wb = (r.imageExtent.width + 3) / 4, hb = (r.imageExtent.height + 3) / 4;
        uint32_t layers = r.imageSubresource.layerCount * r.imageExtent.depth;  // 2D-Arrays; 3D-BC kommt praktisch nicht vor
        VkDeviceSize row = wb * 4 * tb, layer = row * hb * 4;
        VkBuffer buf;
        VkDeviceSize off;
        uint8_t *ptr;
        if (!staging(c, layer * layers, &buf, &off, &ptr)) { LOG("BC: kein Zwischenpuffer (%llu Bytes)", (unsigned long long)(layer * layers)); continue; }
        c.todo.push_back({src, r, fmt, ptr, row, layer});
        if (gpu_ok) {   // v48: Platz fuer die Bloecke; ohne ihn bleibt das Bild leer wie bei fehlender Quelle
            Decode &d = c.todo.back();
            d.obuf = buf; d.ooff = off;
            if (!staging(c, VkDeviceSize(wb) * hb * 16 * layers, &d.bbuf, &d.boff, &d.bptr)) d.bbuf = VK_NULL_HANDLE;
        }
        VkBufferImageCopy nr = r;
        nr.bufferOffset = off;
        nr.bufferRowLength = wb * 4;
        nr.bufferImageHeight = hb * 4;
        R.copy_b2i(cb, buf, dst, lay, 1, &nr);
    }
    if (was_empty && !c.todo.empty()) n_bc_cbs.fetch_add(1, std::memory_order_release);
}

static BcPool bc_pool;
// Region d als BcJob (Quelle unter mu nachgeschlagen); 0 = Quelle nicht CPU-lesbar
static int decode_job(const Decode &d, BcJob *j) {
    const uint8_t *src = nullptr;
    {
        std::lock_guard<std::mutex> l(mu);
        auto b = buffers.find(d.src);
        auto m = b == buffers.end() ? mems.end() : mems.find(b->second.first);
        if (m != mems.end() && m->second.host) src = m->second.host + b->second.second + d.r.bufferOffset;
    }
    // shortcut: nur Quellen in gemapptem Speicher (BananaNatives Gast-Pools, Staging der App); sonst bleibt das Bild leer
    if (!src) { if (bc_missing.fetch_add(1, std::memory_order_relaxed) < 8) LOG("BC: Quelle nicht CPU-lesbar, Textur bleibt leer"); return 0; }
    uint32_t w = d.r.imageExtent.width, h = d.r.imageExtent.height;
    j->src = src; j->dst = d.dst;
    j->wb = (w + 3) / 4; j->hb = (h + 3) / 4;
    j->sbw = ((d.r.bufferRowLength ? d.r.bufferRowLength : w) + 3) / 4;
    j->sbh = ((d.r.bufferImageHeight ? d.r.bufferImageHeight : h) + 3) / 4;
    j->layers = d.r.imageSubresource.layerCount * d.r.imageExtent.depth;
    j->row = d.row; j->layer = d.layer;
    j->bc7 = is_bc7(d.fmt); j->sgn = d.fmt == VK_FORMAT_BC6H_SFLOAT_BLOCK; j->dbg = bc_debug;
    return 1;
}

// ---- v47: Entpacken im Hintergrund (BananaNative DM_VK_ASYNC_BC) ----
// BananaNative zeichnet die ersten Uploads grosser BC6H/BC7-Texturen in einen eigenen Command-Buffer, beendet ihn an der Bildgrenze und ruft
// vkPvrplacedBcKickDM(cb, little): ein eigener Thread entpackt dessen Kopien (Pool wie beim Submit; little = 1: allein, seriell, auf den Kernen 0-1).
// vkPvrplacedBcBusyDM(cb) = 1, solange das laeuft; BananaNative gibt den Command-Buffer erst danach ab, sonst wartet my_submit hier auf den Rest.
// Ohne Aufruf aendert sich nichts (kick bleibt 0). Beide Namen gibt nur my_gdpa heraus.
static uint64_t now_ns();
static std::condition_variable kick_cv;   // (mit mu)
static std::atomic<uint64_t> kick_n{0}, kick_bytes{0}, kick_waits{0}, kick_wait_ns{0};
static int kick_busy_locked(VkCommandBuffer cb) { auto it = cbs.find(cb); return it != cbs.end() && it->second.kick == 1; }
static VKAPI_ATTR int VKAPI_CALL pv_bc_busy(VkCommandBuffer cb) { std::lock_guard<std::mutex> l(mu); return kick_busy_locked(cb); }
static VKAPI_ATTR int VKAPI_CALL pv_bc_kick(VkCommandBuffer cb, int little) {
    { const int m = bc_mode.load(std::memory_order_relaxed); if (m == BCM_GPU || (m == BCM_AUTO && !au_help.load(std::memory_order_relaxed))) return 0; }   // v48: die GPU entpackt beim Submit, im Hintergrund ist nichts zu tun
    std::vector<Decode> work;
    {
        std::lock_guard<std::mutex> l(mu);
        auto it = cbs.find(cb);
        if (it == cbs.end() || it->second.todo.empty() || it->second.kick) return 0;
        work = it->second.todo;
        it->second.kick = 1;
    }
    try {
        std::thread([cb, little, work = std::move(work)] {
            pthread_setname_np(pthread_self(), "pvr-bcasync");
            if (little) { cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(0, &cs); CPU_SET(1, &cs); sched_setaffinity(0, sizeof cs, &cs); }
            std::vector<BcJob> jobs;
            jobs.reserve(work.size());
            uint64_t bytes = 0;
            for (auto &d : work) {
                BcJob j;
                if (decode_job(d, &j)) jobs.push_back(j);
                bytes += d.layer * d.r.imageSubresource.layerCount;
            }
            bc_pool.decode(jobs, little ? 0 : bc_threads);   // (Pool belegt, weil gerade ein Submit entpackt: seriell auf diesem Thread)
            uint64_t k = kick_n.fetch_add(1, std::memory_order_relaxed) + 1, kb = kick_bytes.fetch_add(bytes, std::memory_order_relaxed) + bytes;
            if (k <= 4 || k % 64 == 0)
                LOG("v47: BC im Hintergrund entpackt: %llu Stapel, %.1f MiB RGBA; Submit wartete %llu mal, %.1f ms", (unsigned long long)k, kb / 1048576.0,
                    (unsigned long long)kick_waits.load(std::memory_order_relaxed), kick_wait_ns.load(std::memory_order_relaxed) / 1e6);
            { std::lock_guard<std::mutex> l(mu); auto it = cbs.find(cb); if (it != cbs.end() && it->second.kick == 1) it->second.kick = 2; }
            kick_cv.notify_all();
        }).detach();
    } catch (...) {
        std::lock_guard<std::mutex> l(mu);
        auto it = cbs.find(cb);
        if (it != cbs.end()) it->second.kick = 0;   // (kein Thread: entpackt beim Submit wie v46)
        return 0;
    }
    return 1;
}
// my_submit: auf die Hintergrund-Entpacker der abgegebenen Command-Buffer warten (BananaNative gibt sie normal erst danach ab)
static void kick_wait(std::unique_lock<std::mutex> &l, uint32_t n, const VkSubmitInfo *s) {
    auto busy = [&] {
        for (uint32_t i = 0; i < n; i++)
            for (uint32_t j = 0; j < s[i].commandBufferCount; j++) if (kick_busy_locked(s[i].pCommandBuffers[j])) return true;
        return false;
    };
    if (!busy()) return;
    uint64_t t0 = now_ns();
    kick_cv.wait(l, [&] { return !busy(); });
    kick_waits.fetch_add(1, std::memory_order_relaxed); kick_wait_ns.fetch_add(now_ns() - t0, std::memory_order_relaxed);
}

// ---- Sync-Protokoll: worauf wartet die GPU (Profil 07.11.: ~75 ms/Frame Wartestelle ohne Arbeit)? ----
// Pro 30 Frames eine Zeile nach Download/pvrplaced-log.txt: Submits, GPU-Waits auf Semaphore, wie lange vom Submit
// bis der Host den erwarteten Timeline-Wert signalisiert (= GPU wartet auf die CPU), CPU-Wartezeit auf Fences/Semaphore.
static uint64_t now_ns() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ull + t.tv_nsec; }
static std::mutex smu;
static std::unordered_map<VkSemaphore, std::vector<std::pair<uint64_t, uint64_t>>> pend;  // Sem -> (Wert, Submit-Zeit)
static struct St {
    uint64_t frames, submits, submit_ns, waitsems, tl_waits, host_sig, host_sig_late, host_delay_ns, host_delay_max,
        gpu_sig, fence_waits, fence_ns, sem_waits, sem_ns, set_events, cmd_wait_events, t_start,
        d_direct, d_indirect, prims, d_gs, d_gs_ind, d_ind_nogs, bp_match, bp_miss, ad_same, ad_diff, ad_nokey, push_gs, disp, disp_ups;
} st;
static void drop_upto(VkSemaphore s, uint64_t v, bool host, uint64_t t) {
    auto it = pend.find(s);
    if (it == pend.end()) return;
    auto &q = it->second;
    for (size_t i = 0; i < q.size();) {
        if (q[i].first > v) { i++; continue; }
        if (host) {
            uint64_t d = t - q[i].second;
            st.host_sig_late++; st.host_delay_ns += d; st.host_delay_max = std::max(st.host_delay_max, d);
        }
        q[i] = q.back(); q.pop_back();
    }
    if (q.empty()) pend.erase(it);
}
static void note_submit(uint32_t n, const VkSubmitInfo *s, uint64_t t0, uint64_t t1) {
    std::lock_guard<std::mutex> l(smu);
    st.submits++; st.submit_ns += t1 - t0;
    if (!st.frames && st.submits % 600 == 0) LOG("sync: noch kein Frame-Haken (vkQueueSignalReleaseImageANDROID), %llu Submits", (unsigned long long)st.submits);
    for (uint32_t i = 0; i < n; i++) {
        st.waitsems += s[i].waitSemaphoreCount;
        auto *tl = (const VkTimelineSemaphoreSubmitInfo *)find(s[i].pNext, VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO);
        if (!tl) continue;
        for (uint32_t j = 0; tl->pWaitSemaphoreValues && j < s[i].waitSemaphoreCount && j < tl->waitSemaphoreValueCount; j++) {
            st.tl_waits++;
            auto &q = pend[s[i].pWaitSemaphores[j]];
            if (q.size() < 256) q.push_back({tl->pWaitSemaphoreValues[j], t0});
        }
        for (uint32_t j = 0; tl->pSignalSemaphoreValues && j < s[i].signalSemaphoreCount && j < tl->signalSemaphoreValueCount; j++) {
            st.gpu_sig++;
            drop_upto(s[i].pSignalSemaphores[j], tl->pSignalSemaphoreValues[j], false, t1);  // GPU loest selbst: kein Host-Warten
        }
    }
}
// Bildraten-Regler von Donkey Kong Bananza (sead, BananaNative hle_fpslock.c): [[[main+0x26cc208]+0]+0x218], dort int32 min, max Intervall (Spiel: 1, 3).
// Sicheres Lesen/Schreiben ueber process_vm_* (falsche Zeiger geben EFAULT statt Absturz). main-Basis aus dem neuesten Spiel-Log ("[dm] main: base 0x...").
static bool vm_rw(uint64_t a, void *b, size_t n, bool wr) {
    iovec l{b, n}, r{(void *)(uintptr_t)a, n};
    return a >= 0x1000 && (wr ? process_vm_writev(getpid(), &l, 1, &r, 1, 0) : process_vm_readv(getpid(), &l, 1, &r, 1, 0)) == (ssize_t)n;
}
static uint64_t main_base() {
    static uint64_t b; if (b) return b;
    const char *d = "/storage/emulated/0/Android/data/dev.bananative.android/files/logs";
    DIR *dir = opendir(d); if (!dir) return 0;
    char best[512] = ""; time_t bt = 0;
    while (dirent *e = readdir(dir)) {
        char p[512]; struct stat sb; snprintf(p, sizeof p, "%s/%s", d, e->d_name);
        if (strstr(e->d_name, ".log") && !stat(p, &sb) && sb.st_mtime >= bt) { bt = sb.st_mtime; strcpy(best, p); }
    }
    closedir(dir);
    if (FILE *f = best[0] ? fopen(best, "r") : nullptr) {
        char line[512];
        for (int i = 0; i < 4000 && fgets(line, sizeof line, f); i++) if (const char *m = strstr(line, "] main: base 0x")) { b = strtoull(m + 13, nullptr, 16); break; }
        fclose(f);
    }
    return b;
}
static uint64_t fps_ctrl() {
    uint64_t o = main_base(); if (!o) return 0;
    if (!vm_rw(o + 0x26cc208, &o, 8, false) || !vm_rw(o, &o, 8, false) || !vm_rw(o + 0x218, &o, 8, false)) return 0;
    return o;
}
static const int fps_default = 0;  // 08.11.: Spielwerte (min 1 max 3). max 2 liess das Spiel bei 20 FPS mit ~2/3 Tempo laufen (Zeitlupe beim Bewegen)
static int fps_force_was = -1, fps_orig[2] = {1, 3};
static void fps_force(int want) {   // want: 0 = Spiel-Werte, 1 = max 2 (60 erlaubt, nie 20), 2 = fest 2 (30 FPS)
    uint64_t c = fps_ctrl(); int32_t v[2] = {0, 0};
    static bool told;   // Regler entsteht erst im Spiel: bis dahin still weiter suchen; Werte ausserhalb 1..4 = falscher Zeiger, nie schreiben
    if (!c || !vm_rw(c, v, 8, false) || v[0] < 1 || v[0] > 4 || v[1] < 1 || v[1] > 4) {
        if (!told) LOG("fps-Regler: noch nicht gefunden (main %#llx)", (unsigned long long)main_base()); told = true; return; }
    if (fps_force_was <= 0 && v[1] != 2) { fps_orig[0] = v[0]; fps_orig[1] = v[1]; }
    int32_t w[2] = {want == 2 ? 2 : fps_orig[0], want ? 2 : fps_orig[1]};
    if ((want || fps_force_was > 0) && (v[0] != w[0] || v[1] != w[1])) vm_rw(c, w, 8, true);   // auch wenn das Spiel zurueckschreibt
    if (want != fps_force_was) LOG("fps-Regler %#llx: min %d max %d -> min %d max %d", (unsigned long long)c, v[0], v[1], w[0], w[1]);
    fps_force_was = want;
}
static int fps_last[2] = {-9, -9};
static void fps_report() {
    uint64_t c = fps_ctrl(); int32_t v[2] = {0, 0};
    if (c && vm_rw(c, v, 8, false) && (v[0] != fps_last[0] || v[1] != fps_last[1])) { LOG("fps-Regler: min %d max %d", v[0], v[1]); fps_last[0] = v[0]; fps_last[1] = v[1]; }
}
static void note_frame() {
    std::lock_guard<std::mutex> l(smu);
    uint64_t t = now_ns();
    if (!st.t_start) st.t_start = t;
    // v43: im Lean-Modus (Test-App) nur alle 600 Bilder (~10-20 s) und ohne Steuerdatei: jeder Zugriff auf /sdcard (FUSE) kostet beim Present 1-3 ms
    if (++st.frames < (lean_mode() ? 600 : 30)) return;
    // Laufzeitsteuerung per adb, damit A/B-Proben in derselben Szene laufen statt ueber Neustarts (Szene schwankt stark):
    // Download/pvrplaced-ctl.txt = "<vp> <area>", z. B. "0.5 1"; fehlt die Datei, gelten die Env-Werte vom Start.
    if (FILE *c = lean_mode() ? nullptr : fopen("/storage/emulated/0/Download/pvrplaced-ctl.txt", "r")) {
        double v = 1, g = 1; int a = 0, gs = 0, gd = 0, bp = own_app() ? 0 : 1, us = 0, ubl = own_app() ? 0 : 1, ff = fps_default, ld = 0;
        if (fscanf(c, "%lf %d %lf %d %d %d %d %d %d %d", &v, &a, &g, &gs, &gd, &bp, &us, &ubl, &ff, &ld) >= 1) {
            if (ld != diag_ldc) LOG("ctl: loadOp-Probe %s", ld == 2 ? "ALLE LOAD + Tiefen-STORE -> DONT_CARE" : ld == 1 ? "Farb-LOAD ohne Tiefe -> DONT_CARE" : "aus");
            diag_ldc = ld == 1 || ld == 2 ? ld : 0;
            fps_force(ff == 1 || ff == 2 ? ff : 0);
            if ((ubl != 0) != ups_blit) LOG("ctl: Upscaler-Ersatz (Blit) %s", ubl ? "AN" : "aus");
            ups_blit = ubl != 0;
            if ((us != 0) != ups_skip) LOG("ctl: Upscaler-Dispatches %s", us ? "WEGGELASSEN" : "normal");
            ups_skip = us != 0;
            if (bp != gs_bypass) LOG("ctl: Geometry-Shader-Umweg %s", bp == 2 ? "AN, Terrain-Prepass WEGGELASSEN" : bp ? "AN" : "aus");
            gs_bypass = bp;
            if ((gd != 0) != diag_gdiscard) LOG("ctl: Geometry-Shader-Draws %s", gd ? "mit RASTERIZER-DISCARD" : "zeichnen normal");
            diag_gdiscard = gd != 0;
            if ((gs != 0) != diag_gskip) LOG("ctl: Geometry-Shader-Draws %s", gs ? "WEGGELASSEN" : "normal");
            diag_gskip = gs != 0;
            g = std::clamp(g, -1.0, 1.0);
            if (g != diag_geo) LOG("ctl: Geometrie (Index-/Vertexzahl direkter Draws) x%.2f", g);
            diag_geo = g;
            v = std::clamp(v, 0.1, 1.0);
            if (v != diag_vp || (a && v < 1.0) != diag_area) LOG("ctl: Viewport x%.2f, Render-Area %s", v, a && v < 1.0 ? "mit" : "ohne");
            diag_vp = v; diag_area = a && v < 1.0;
        }
        fclose(c);
    } else if (!lean_mode()) { fps_force(fps_default); diag_ldc = 0; }   // v43: der fps-Regler gehoert zu DKB in der Original-App (sucht dafuer in deren Log-Ordner auf /sdcard)
    if (!lean_mode()) fps_report();
    if (uint64_t n = ldc_n.exchange(0)) LOG("loadOp-Probe: %.1f Attachments je Frame auf DONT_CARE", n / double(st.frames));
    double f = st.frames, ms = 1e-6;
    LOG("sync/Frame [vp %.2f area %d] (%.1f FPS): %.1f Submits %.1f ms CPU, %.1f Wait-Sems (%.1f Timeline), Host-Signal auf "
        "wartenden Submit %.2f x mit %.1f ms Verzug (max %.1f), GPU-Signale %.1f, CPU wartet auf Fences %.1f x %.1f ms, "
        "auf Semaphore %.1f x %.1f ms, vkSetEvent %.1f, CmdWaitEvents %.1f; geo %.2f, Draws direkt %.0f indirekt %.0f, "
        "Dreiecke %.2f M, GS-Draws %.0f (davon indirekt %.0f), indirekt ohne GS %.0f%s%s, Umweg %s: ersetzt %.0f, ohne Partner %.0f; Adresse = Reihenfolge %.0f, anders %.0f, ohne Schluessel %.0f, GS-SSBO-Pushes %.0f; Dispatches %.0f (Upscaler %.0f%s)",
        diag_vp, (int)diag_area, f / ((t - st.t_start) * 1e-9), st.submits / f, st.submit_ns * ms / f, st.waitsems / f, st.tl_waits / f,
        st.host_sig_late / f, st.host_sig_late ? st.host_delay_ns * ms / st.host_sig_late : 0.0, st.host_delay_max * ms,
        st.gpu_sig / f, st.fence_waits / f, st.fence_ns * ms / f, st.sem_waits / f, st.sem_ns * ms / f,
        st.set_events / f, st.cmd_wait_events / f, diag_geo, st.d_direct / f, st.d_indirect / f, st.prims / f / 1e6, st.d_gs / f, st.d_gs_ind / f, st.d_ind_nogs / f, diag_gskip ? " (weggelassen)" : "", diag_gdiscard ? " (discard)" : "", gs_bypass ? "AN" : "aus", st.bp_match / f, st.bp_miss / f, st.ad_same / f, st.ad_diff / f, st.ad_nokey / f, st.push_gs / f, st.disp / f, st.disp_ups / f, ups_skip ? ", weggelassen" : "");
    static int win; if (++win % 10 == 0 && !cs_disp_n.empty()) {
        std::vector<std::pair<uint64_t, uint64_t>> v(cs_disp_n.begin(), cs_disp_n.end());
        std::sort(v.begin(), v.end(), [](auto &a, auto &b) { return a.second > b.second; });
        char line[1200]; size_t k = 0;
        for (size_t i = 0; i < v.size() && i < 24 && k < sizeof line - 64; i++)
            k += snprintf(line + k, sizeof line - k, " %016llx:%.1f/%.0f", (unsigned long long)v[i].first, v[i].second / f, cs_disp_groups[v[i].first] / f);
        LOG("CS je Frame (Hash:Dispatches/Workgroups):%s", line);
    }
    cs_disp_n.clear(); cs_disp_groups.clear();
    st = St{};
    st.t_start = t;
}
static VkResult signal_common(PFN_vkSignalSemaphore fn, VkDevice d, const VkSemaphoreSignalInfo *si) {
    {
        std::lock_guard<std::mutex> l(smu);
        st.host_sig++;
        drop_upto(si->semaphore, si->value, true, now_ns());
    }
    return fn(d, si);
}
static VKAPI_ATTR VkResult VKAPI_CALL my_signal(VkDevice d, const VkSemaphoreSignalInfo *si) { return signal_common(R.signal, d, si); }
static VKAPI_ATTR VkResult VKAPI_CALL my_signalkhr(VkDevice d, const VkSemaphoreSignalInfo *si) { return signal_common(R.signalkhr, d, si); }
static VkResult waitsem_common(PFN_vkWaitSemaphores fn, VkDevice d, const VkSemaphoreWaitInfo *wi, uint64_t to) {
    uint64_t t0 = now_ns();
    VkResult r = fn(d, wi, to);
    std::lock_guard<std::mutex> l(smu);
    if (to) { st.sem_waits++; st.sem_ns += now_ns() - t0; }  // to=0 ist nur Abfragen
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL my_waitsem(VkDevice d, const VkSemaphoreWaitInfo *wi, uint64_t to) { return waitsem_common(R.waitsem, d, wi, to); }
static VKAPI_ATTR VkResult VKAPI_CALL my_waitsemkhr(VkDevice d, const VkSemaphoreWaitInfo *wi, uint64_t to) { return waitsem_common(R.waitsemkhr, d, wi, to); }
static VKAPI_ATTR VkResult VKAPI_CALL my_waitfences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t to) {
    uint64_t t0 = now_ns();
    VkResult r = R.waitfences(d, n, f, all, to);
    std::lock_guard<std::mutex> l(smu);
    if (to) { st.fence_waits++; st.fence_ns += now_ns() - t0; }
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL my_setevent(VkDevice d, VkEvent e) {
    { std::lock_guard<std::mutex> l(smu); st.set_events++; }
    return R.setevent(d, e);
}
static VKAPI_ATTR void VKAPI_CALL my_cmdwaitev(VkCommandBuffer cb, uint32_t n, const VkEvent *e, VkPipelineStageFlags s, VkPipelineStageFlags ds,
                                               uint32_t mb, const VkMemoryBarrier *m, uint32_t bb, const VkBufferMemoryBarrier *b,
                                               uint32_t ib, const VkImageMemoryBarrier *i) {
    { std::lock_guard<std::mutex> l(smu); st.cmd_wait_events++; }
    R.cmdwaitev(cb, n, e, s, ds, mb, m, bb, b, ib, i);
}
static VKAPI_ATTR void VKAPI_CALL my_cmdwaitev2(VkCommandBuffer cb, uint32_t n, const VkEvent *e, const VkDependencyInfo *di) {
    { std::lock_guard<std::mutex> l(smu); st.cmd_wait_events++; }
    R.cmdwaitev2(cb, n, e, di);
}
static VKAPI_ATTR void VKAPI_CALL my_cmdwaitev2khr(VkCommandBuffer cb, uint32_t n, const VkEvent *e, const VkDependencyInfo *di) {
    { std::lock_guard<std::mutex> l(smu); st.cmd_wait_events++; }
    R.cmdwaitev2khr(cb, n, e, di);
}
static uint64_t vp_calls;
static std::vector<VkViewport> vp_scaled(uint32_t n, const VkViewport *v) {
    std::vector<VkViewport> o(v, v + n);
    for (auto &x : o) { x.x *= diag_vp; x.y *= diag_vp; x.width *= diag_vp; x.height *= diag_vp; }
    if (vp_calls++ == 0) LOG("DIAGNOSE: erster Viewport %.0fx%.0f -> %.0fx%.0f", v[0].width, v[0].height, o[0].width, o[0].height);
    return o;
}
static std::vector<VkRect2D> sc_scaled(uint32_t n, const VkRect2D *r) {
    std::vector<VkRect2D> o(r, r + n);
    for (auto &x : o) {
        x.offset.x = int32_t(x.offset.x * diag_vp); x.offset.y = int32_t(x.offset.y * diag_vp);
        x.extent.width = uint32_t(x.extent.width * diag_vp + 0.999); x.extent.height = uint32_t(x.extent.height * diag_vp + 0.999);
    }
    return o;
}
static VKAPI_ATTR void VKAPI_CALL my_setvp(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkViewport *v) {
    if (diag_vp >= 1.0) return R.setvp(cb, first, n, v);
    R.setvp(cb, first, n, vp_scaled(n, v).data());
}
static VKAPI_ATTR void VKAPI_CALL my_setsc(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkRect2D *r) {
    if (diag_vp >= 1.0) return R.setsc(cb, first, n, r);
    R.setsc(cb, first, n, sc_scaled(n, r).data());
}
static VKAPI_ATTR void VKAPI_CALL my_setvpc(VkCommandBuffer cb, uint32_t n, const VkViewport *v) {
    if (diag_vp >= 1.0) return R.setvpc(cb, n, v);
    R.setvpc(cb, n, vp_scaled(n, v).data());
}
static VKAPI_ATTR void VKAPI_CALL my_setvpcext(VkCommandBuffer cb, uint32_t n, const VkViewport *v) {
    if (diag_vp >= 1.0) return R.setvpcext(cb, n, v);
    R.setvpcext(cb, n, vp_scaled(n, v).data());
}
static VKAPI_ATTR void VKAPI_CALL my_setscc(VkCommandBuffer cb, uint32_t n, const VkRect2D *r) {
    if (diag_vp >= 1.0) return R.setscc(cb, n, r);
    R.setscc(cb, n, sc_scaled(n, r).data());
}
static VKAPI_ATTR void VKAPI_CALL my_setsccext(VkCommandBuffer cb, uint32_t n, const VkRect2D *r) {
    if (diag_vp >= 1.0) return R.setsccext(cb, n, r);
    R.setsccext(cb, n, sc_scaled(n, r).data());
}

// PVRPLACED_DIAG_AREA=1 (nur mit DIAG_VP): auch die Render-Area der Paesse verkleinern, damit Laden/Speichern/Loeschen
// der Attachments mitschrumpft. Unterschied zu nur DIAG_VP = Kosten des Kachel-Speicherverkehrs pro Pass.
static uint64_t area_calls[3];
static VkRect2D area_scaled(VkRect2D r, int kind) {
    if (area_calls[kind]++ == 0) LOG("DIAGNOSE: erster Pass-Beginn (%s) %ux%u", kind == 0 ? "RenderPass" : kind == 1 ? "RenderPass2" : "Rendering",
                                     r.extent.width, r.extent.height);
    return sc_scaled(1, &r)[0];
}
static VKAPI_ATTR void VKAPI_CALL my_beginrp(VkCommandBuffer cb, const VkRenderPassBeginInfo *bi, VkSubpassContents c) {
    if (!diag_area) return R.beginrp(cb, bi, c);
    VkRenderPassBeginInfo b = *bi; b.renderArea = area_scaled(bi->renderArea, 0);
    R.beginrp(cb, &b, c);
}
static void beginrp2(PFN_vkCmdBeginRenderPass2 fn, VkCommandBuffer cb, const VkRenderPassBeginInfo *bi, const VkSubpassBeginInfo *si) {
    if (!diag_area) return fn(cb, bi, si);
    VkRenderPassBeginInfo b = *bi; b.renderArea = area_scaled(bi->renderArea, 1);
    fn(cb, &b, si);
}
static VKAPI_ATTR void VKAPI_CALL my_beginrp2(VkCommandBuffer cb, const VkRenderPassBeginInfo *bi, const VkSubpassBeginInfo *si) { beginrp2(R.beginrp2, cb, bi, si); }
static VKAPI_ATTR void VKAPI_CALL my_beginrp2khr(VkCommandBuffer cb, const VkRenderPassBeginInfo *bi, const VkSubpassBeginInfo *si) { beginrp2(R.beginrp2khr, cb, bi, si); }
// Probe ctl-Feld 10 (08.11.): BananaNative oeffnet jeden Pass mit LOAD/STORE (vka_draw.c:206/235, kein DONT_CARE, NVN-Discard ist No-op).
// 1 = Farb-LOAD in Paessen ohne Tiefe -> DONT_CARE; 2 = alle LOAD -> DONT_CARE und Tiefe/Stencil-STORE -> DONT_CARE (Obergrenze, Bild darf kaputt sein)
static void beginr(PFN_vkCmdBeginRendering fn, VkCommandBuffer cb, const VkRenderingInfo *ri) {
    int m = diag_ldc;
    if (!diag_area && !m) return fn(cb, ri);
    VkRenderingInfo r = *ri;
    if (diag_area) r.renderArea = area_scaled(ri->renderArea, 2);
    VkRenderingAttachmentInfo ca[8], da, sa; uint64_t n = 0;
    bool nodepth = !(ri->pDepthAttachment && ri->pDepthAttachment->imageView);
    if (m && ri->colorAttachmentCount <= 8 && (nodepth || m == 2)) {
        for (uint32_t i = 0; i < ri->colorAttachmentCount; i++) { ca[i] = ri->pColorAttachments[i]; if (ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) { ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; n++; } }
        r.pColorAttachments = ca;
    }
    if (m == 2 && ri->pDepthAttachment) { da = *ri->pDepthAttachment; if (da.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) da.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; da.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; r.pDepthAttachment = &da; n++; }
    if (m == 2 && ri->pStencilAttachment) { sa = *ri->pStencilAttachment; if (sa.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) sa.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; sa.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; r.pStencilAttachment = &sa; }
    if (n) ldc_n.fetch_add(n, std::memory_order_relaxed);
    fn(cb, &r);
}
static VKAPI_ATTR void VKAPI_CALL my_beginr(VkCommandBuffer cb, const VkRenderingInfo *ri) { beginr(R.beginr, cb, ri); }
static VKAPI_ATTR void VKAPI_CALL my_beginrkhr(VkCommandBuffer cb, const VkRenderingInfo *ri) { beginr(R.beginrkhr, cb, ri); }

// Geometrieprobe (ctl-Feld 3): direkte Draws zeichnen nur den Anteil diag_geo ihrer Indizes/Vertices. Gleich viele Draws,
// weniger Dreiecke -> trennt Vertex-/Binning-Last von Fixkosten pro Draw. Zaehlt pro Frame direkte/indirekte Draws
// (indirekte kann die Probe nicht kuerzen). Zaehlung bei der Aufnahme; shortcut: Command Buffer, die mehrfach
// abgeschickt werden, zaehlen nur einmal.
// diag_geo: 1 normal, 0<g<1 Anteil der Indizes/Vertices (indirekt: Anteil der drawCount), -1 genau 1 Dreieck je direktem
// Draw (Zustand wird gebunden, kaum Geometrie), 0 alle Draws weglassen (direkt + indirekt).
static uint32_t geo_cut(uint32_t n) {
    if (diag_geo >= 1.0) return n;
    if (diag_geo < 0) return n < 3 ? n : 3;
    return uint32_t(n * diag_geo) / 3 * 3;
}
static uint32_t geo_cnt(uint32_t n) { return diag_geo >= 1.0 || diag_geo < 0 ? n : uint32_t(n * diag_geo); }
static bool geo_skip() { return diag_geo == 0.0; }
// Geometry-Shader-Probe: welche Pipelines eine Geometrie-Stufe haben (direkt oder ueber eine gelinkte Bibliothek, GPL),
// welche pro Command Buffer gebunden ist; deren Draws zaehlen und auf Wunsch weglassen (Terrain-Culling des Spiels).
static std::unordered_map<VkPipeline, bool> gs_pipes;      // nur Pipelines mit Geometrie-Stufe
static std::unordered_map<VkCommandBuffer, bool> cb_gs;    // gebundene Grafik-Pipeline hat Geometrie-Stufe
// Geometry-Shader-Mitschnitt: jedes SPIR-V mit Geometrie-Einstieg einmal nach Download/pvrplaced-gs/<fnv>.spv und eine
// Zusammenfassung ins Protokoll (angemeldete Ausgabe vs. tatsaechliche Emits) - PowerVR teilt GS-Ausgabespeicher nach der
// Anmeldung zu. Quelle: vkCreateShaderModule oder Code direkt in der Stage (VkShaderModuleCreateInfo im pNext).
// Diagnose PVRPLACED_GS_NOCAS=1 (oder Datei Download/pvrplaced-gs-nocas): in Geometry-Shadern jede
// OpAtomicCompareExchange (BananaNatives 16-Bit-Store-Emulation als CAS-Schleife) durch einen schlichten Store ersetzen;
// das Ergebnis ist der Vergleichswert, damit die Schleife sofort endet. Nicht atomar = kann Indizes verlieren
// (Bildfehler moeglich), misst aber, was die CAS-Schleifen kosten.
static int gs_nocas = -1;
static bool gs_patch(std::vector<uint32_t> &w) {
    if (gs_nocas < 0) {
        const char *e = getenv("PVRPLACED_GS_NOCAS");
        gs_nocas = (e && *e && *e != '0') || access("/storage/emulated/0/Download/pvrplaced-gs-nocas", F_OK) == 0;
        LOG("GS-CAS-Probe: %s", gs_nocas ? "AN (CompareExchange -> Store)" : "aus");
    }
    if (!gs_nocas || w.size() < 5 || w[0] != 0x07230203) return false;
    bool geo = false;
    for (size_t i = 5; i < w.size() && !geo;) { uint32_t wc = w[i] >> 16; if (!wc) break; geo = (w[i] & 0xffff) == 15 && wc > 1 && w[i + 1] == 3; i += wc; }
    if (!geo) return false;
    unsigned n = 0;
    for (size_t i = 5; i < w.size();) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > w.size()) break;
        if (op == 230 && wc == 9) {   // %res = OpAtomicCompareExchange %type %res %ptr %scope %semEq %semNe %value %comparator
            uint32_t type = w[i + 1], res = w[i + 2], ptr = w[i + 3], val = w[i + 7], cmp = w[i + 8];
            w[i] = 62u | 3u << 16; w[i + 1] = ptr; w[i + 2] = val;                // OpStore %ptr %value
            w[i + 3] = 83u | 4u << 16; w[i + 4] = type; w[i + 5] = res; w[i + 6] = cmp;   // %res = OpCopyObject %type %comparator
            w[i + 7] = 1u << 16; w[i + 8] = 1u << 16;                           // 2x OpNop
            n++;
        }
        i += wc;
    }
    if (n) LOG("GS-CAS-Probe: %u CompareExchange im Geometry Shader ersetzt", n);
    return n != 0;
}
static void gs_scan(const uint32_t *w, size_t n) {
    if (n < 5 || w[0] != 0x07230203) return;
    bool geo = false; uint32_t outv = 0, inv = 1, emits = 0, ends = 0, atom = 0, outvars = 0; const char *topo = "?";
    for (size_t i = 5; i < n;) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) break;
        if (op == 15 && wc > 1 && w[i + 1] == 3) geo = true;                       // OpEntryPoint Geometry
        if (op == 16 && wc > 2) {                                                  // OpExecutionMode
            uint32_t m = w[i + 2];
            if (m == 26 && wc > 3) outv = w[i + 3];
            if (m == 0 && wc > 3) inv = w[i + 3];
            if (m == 27) topo = "points"; if (m == 28) topo = "line_strip"; if (m == 29) topo = "triangle_strip";
        }
        if (op == 218 || op == 220) emits++;                                       // OpEmitVertex / OpEmitStreamVertex
        if (op == 219 || op == 221) ends++;
        if (op >= 227 && op <= 242) atom++;                                        // OpAtomic*
        if (op == 59 && wc > 3 && w[i + 3] == 3) outvars++;                        // OpVariable Output
        i += wc;
    }
    if (!geo) return;
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= w[i]; h *= 1099511628211ull; }
    static std::mutex gm; static std::vector<uint64_t> seen;
    std::lock_guard<std::mutex> l(gm);
    if (std::find(seen.begin(), seen.end(), h) != seen.end()) return;
    seen.push_back(h);
    LOG("GS %016llx: %zu Woerter, OutputVertices %u, Invocations %u, %s, Output-Variablen %u, EmitVertex %u, EndPrimitive %u, Atomics %u",
        (unsigned long long)h, n, outv, inv, topo, outvars, emits, ends, atom);
    mkdir("/storage/emulated/0/Download/pvrplaced-gs", 0777);
    char path[128]; snprintf(path, sizeof path, "/storage/emulated/0/Download/pvrplaced-gs/%016llx.spv", (unsigned long long)h);
    if (FILE *f = fopen(path, "wb")) { fwrite(w, 4, n, f); fclose(f); }
}
// Upscaler-Probe: Module mit BananaNatives HMMA-Helfer (agl's Upscaler-Netz) merken, ihre Pipelines und Dispatches erkennen
static std::unordered_map<VkShaderModule, bool> ups_mods;
static std::unordered_map<VkPipeline, bool> ups_pipes;
static std::unordered_map<VkCommandBuffer, bool> cb_ups;
static bool has_hmma(const uint32_t *w, size_t n) { return memmem(w, n * 4, "dmsh_hmma", 9) != nullptr; }
// Compute-Module: Hash + Merkmale ins Protokoll (einmal je Modul), damit sich das Upscaler-Netz finden laesst
static std::unordered_map<VkShaderModule, uint64_t> cs_mod_hash;
static std::unordered_map<VkPipeline, uint64_t> cs_pipe_hash;
static std::unordered_map<VkCommandBuffer, uint64_t> cb_cs;
static std::vector<uint64_t> cs_skip;   // Hash-Praefixe (oberste Bits) zum Weglassen
static uint64_t cs_scan(const uint32_t *w, size_t n) {
    if (n < 5 || w[0] != 0x07230203) return 0;
    bool comp = false; uint32_t lx = 0, ly = 0, lz = 0, wg = 0, bar = 0, shuf = 0, gnu = 0;
    for (size_t i = 5; i < n;) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) break;
        if (op == 15 && wc > 1 && w[i + 1] == 5) comp = true;
        if (op == 16 && wc > 5 && w[i + 2] == 17) { lx = w[i + 3]; ly = w[i + 4]; lz = w[i + 5]; }
        if (op == 59 && wc > 3 && w[i + 3] == 4) wg++;
        if (op == 224) bar++;
        if (op >= 345 && op <= 348) shuf++;
        if (op >= 333 && op <= 366) gnu++;
        i += wc;
    }
    if (!comp) return 0;
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= w[i]; h *= 1099511628211ull; }
    LOG("CS %016llx: %zu Woerter, local %ux%ux%u, Workgroup-Variablen %u, Barrieren %u, Shuffles %u, Subgroup-Befehle %u%s",
        (unsigned long long)h, n, lx, ly, lz, wg, bar, shuf, gnu, has_hmma(w, n) ? ", HMMA-Name" : "");
    return h;
}
static void cs_skip_load() {
    static uint64_t last; uint64_t t = now_ns(); if (t - last < 2000000000ull) return; last = t;
    std::vector<uint64_t> v;
    if (FILE *f = fopen("/storage/emulated/0/Download/pvrplaced-skip.txt", "r")) {
        char line[64]; while (fgets(line, sizeof line, f)) { char *e; uint64_t x = strtoull(line, &e, 16); if (e != line) v.push_back(x); }
        fclose(f);
    }
    if (v.size() != cs_skip.size()) LOG("ctl: %zu Compute-Hashes werden weggelassen", v.size());
    cs_skip = v;
}
struct PushImg { uint32_t binding; VkDescriptorType type; VkImageView view; VkImageLayout layout; };
static std::unordered_map<VkCommandBuffer, std::vector<PushImg>> cb_cs_imgs;
// Upscaler-Ersatz (ctl-Feld 8 = 1): der Dispatch des Upscaler-Netzes (DKB: 8ec7c9d037a483c8, ~13 ms/Frame auf dem DXT-48) wird durch
// vkCmdBlitImage (linear) vom Szenenbild (groesstes gesampeltes Bild kleiner als das Ziel, gleiches Format) ins Speicherbild ersetzt.
static uint64_t ups_hash = 0x8ec7c9d037a483c8ull;
static bool ups_replace(VkCommandBuffer cb) {
    std::vector<PushImg> v; { std::lock_guard<std::mutex> l(smu); auto it = cb_cs_imgs.find(cb); if (it != cb_cs_imgs.end()) v = it->second; }
    struct C { PushImg p; VkImage img; ImgInfo ii; uint32_t mip; };
    std::vector<C> c;
    { std::lock_guard<std::mutex> l(mu);
      for (auto &p : v) { auto vi = view_info.find(p.view); if (vi == view_info.end()) continue; auto ii = img_info.find(vi->second.img); if (ii == img_info.end()) continue;
                          c.push_back({p, vi->second.img, ii->second, vi->second.mip}); } }
    static int lg;
    if (lg < 2) { lg++; for (auto &x : c) LOG("Upscaler-Ersatz: Binding %u Typ %d Format %d %ux%u Mip %u Layout %d", x.p.binding, x.p.type, x.ii.fmt, x.ii.ext.width, x.ii.ext.height, x.mip, x.p.layout); }
    const C *dst = nullptr, *src = nullptr;
    for (auto &x : c) if (x.p.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && (!dst || x.ii.ext.width * x.ii.ext.height > dst->ii.ext.width * dst->ii.ext.height)) dst = &x;
    if (!dst) return false;
    for (auto &x : c)
        if (x.p.type != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && x.ii.fmt == dst->ii.fmt && x.ii.ext.width < dst->ii.ext.width && x.ii.ext.height < dst->ii.ext.height &&
            (!src || x.ii.ext.width * x.ii.ext.height > src->ii.ext.width * src->ii.ext.height)) src = &x;
    if (!src) { static int m; if (m++ < 2) LOG("Upscaler-Ersatz: keine passende Quelle (Format %d)", dst->ii.fmt); return false; }
    VkImageLayout sl = src->p.layout, dl = dst->p.layout;
    VkImageMemoryBarrier b[2] = {};
    for (int i = 0; i < 2; i++) { b[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER; b[i].srcQueueFamilyIndex = b[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                                  b[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}; b[i].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; b[i].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT; }
    b[0].image = src->img; b[0].subresourceRange.baseMipLevel = src->mip; b[0].oldLayout = sl; b[0].newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b[1].image = dst->img; b[1].subresourceRange.baseMipLevel = dst->mip; b[1].oldLayout = dl; b[1].newLayout = VK_IMAGE_LAYOUT_GENERAL;
    R.pbarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
    VkImageBlit r = {};
    r.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, src->mip, 0, 1}; r.srcOffsets[1] = {(int32_t)src->ii.ext.width, (int32_t)src->ii.ext.height, 1};
    r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, dst->mip, 0, 1}; r.dstOffsets[1] = {(int32_t)dst->ii.ext.width, (int32_t)dst->ii.ext.height, 1};
    R.blit(cb, src->img, VK_IMAGE_LAYOUT_GENERAL, dst->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r, VK_FILTER_LINEAR);
    for (int i = 0; i < 2; i++) std::swap(b[i].oldLayout, b[i].newLayout);
    R.pbarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
    return true;
}
static bool cs_skipped(uint64_t h) {
    for (uint64_t x : cs_skip) { int sh = 0; uint64_t y = x; while (y && !(y >> 60)) { y <<= 4; sh += 4; } if (x && (h >> sh) == x) return true; }
    return false;
}
static VKAPI_ATTR VkResult VKAPI_CALL my_create_sm(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    gs_scan(ci->pCode, ci->codeSize / 4);
    bool hm = has_hmma(ci->pCode, ci->codeSize / 4);
    uint64_t csh = cs_scan(ci->pCode, ci->codeSize / 4);
    struct Mark { bool hm; uint64_t csh; VkShaderModule *m; ~Mark() { if (*m) { std::lock_guard<std::mutex> l(smu); if (hm) ups_mods[*m] = true; if (csh) cs_mod_hash[*m] = csh; } } } mark{hm, csh, m};
    std::vector<uint32_t> code(ci->pCode, ci->pCode + ci->codeSize / 4);
    if (gs_patch(code)) {
        VkShaderModuleCreateInfo c = *ci; c.pCode = code.data();
        return R.create_sm(d, &c, a, m);
    }
    return R.create_sm(d, ci, a, m);
}
// ---- Geometry-Shader-Umweg (DK-Terrain: PowerVR fuehrt jede GS-Stufe ~8x langsamer aus, gsbench) ----
// Zu jeder Pipeline mit Geometrie-Stufe ein Zwilling ohne sie (die GL-Tiefen-Spezialisierung, die BananaNative nur der
// letzten Vor-Raster-Stufe gibt, wandert zum Vertex Shader). Mit gs_bypass bindet der Shim den Zwilling: der Terrain-
// Prepass zeichnet alle Dreiecke des Chunks ohne Culling/Kompaktierung, und der indirekte Farbpass-Draw desselben Chunks
// (Zaehlung 1:1, gleiche Reihenfolge) wird durch einen direkten Draw des ungekuerzten Index-Puffers ersetzt.
// shortcut: Zuordnung ueber die Reihenfolge, nicht ueber die Adresse des Indirect-Records; falls Chunks je Frame anders
// sortiert werden, Zuordnung ueber gp_s0 nachruesten. Nur Diagnose/Ueberbrueckung bis zum Compute-Pfad im Eigenbau.
static std::unordered_map<VkPipeline, VkPipeline> gs_twin;
static void gs_make_twins(VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *out) {
    for (uint32_t i = 0; i < n; i++) {
        if (!out[i]) continue;
        std::vector<VkPipelineShaderStageCreateInfo> st;
        const VkSpecializationInfo *gs_spec = nullptr;
        bool gs = false;
        for (uint32_t k = 0; k < ci[i].stageCount; k++) {
            if (ci[i].pStages[k].stage == VK_SHADER_STAGE_GEOMETRY_BIT) { gs = true; gs_spec = ci[i].pStages[k].pSpecializationInfo; }
            else st.push_back(ci[i].pStages[k]);
        }
        auto *li = (VkPipelineLibraryCreateInfoKHR *)find(ci[i].pNext, VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR);
        std::vector<VkPipeline> libs;
        bool lib_twin = false;
        if (li) {
            std::lock_guard<std::mutex> l(smu);
            for (uint32_t k = 0; k < li->libraryCount; k++) {
                auto it = gs_twin.find(li->pLibraries[k]);
                libs.push_back(it != gs_twin.end() ? it->second : li->pLibraries[k]);
                lib_twin |= it != gs_twin.end();
            }
        }
        if (!gs && !lib_twin) continue;
        for (auto &s2 : st)
            if (s2.stage == VK_SHADER_STAGE_VERTEX_BIT && !s2.pSpecializationInfo) s2.pSpecializationInfo = gs_spec;
        VkGraphicsPipelineCreateInfo c = ci[i];
        c.stageCount = (uint32_t)st.size(); c.pStages = st.data();
        c.flags &= ~VK_PIPELINE_CREATE_DERIVATIVE_BIT; c.basePipelineHandle = VK_NULL_HANDLE; c.basePipelineIndex = -1;
        const VkPipeline *old_libs = li ? li->pLibraries : nullptr;
        if (lib_twin) li->pLibraries = libs.data();   // kurz umhaengen, gleich zurueck (Kette der App, ein Aufruf)
        VkPipeline tw = VK_NULL_HANDLE;
        VkResult r = R.create_gp(d, pc, 1, &c, a, &tw);
        if (lib_twin) li->pLibraries = old_libs;
        static int logged;
        if (logged++ < 6) LOG("GS-Umweg: Zwilling %s (%s)", r == VK_SUCCESS ? "gebaut" : "FEHLER", gs ? "Pipeline mit GS" : "gelinkt aus GS-Bibliothek");
        if (r == VK_SUCCESS && tw) { std::lock_guard<std::mutex> l(smu); gs_twin[out[i]] = tw; }
    }
}
static VKAPI_ATTR VkResult VKAPI_CALL my_create_gp(VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *ci,
                                                   const VkAllocationCallbacks *a, VkPipeline *out) {
    for (uint32_t i = 0; i < n; i++)
        for (uint32_t k = 0; k < ci[i].stageCount; k++)
            if (ci[i].pStages[k].stage == VK_SHADER_STAGE_GEOMETRY_BIT)
                if (auto *mi = (const VkShaderModuleCreateInfo *)find(ci[i].pStages[k].pNext, VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO))
                { gs_scan(mi->pCode, mi->codeSize / 4); static bool once; if (!once) { once = true; LOG("GS-Code direkt in der Pipeline: CAS-Probe greift dort NICHT"); } }
    VkResult r = R.create_gp(d, pc, n, ci, a, out);
    gs_make_twins(d, pc, n, ci, a, out);
    std::lock_guard<std::mutex> l(smu);
    for (uint32_t i = 0; i < n; i++) {
        if (!out[i]) continue;
        bool gs = false;
        for (uint32_t k = 0; k < ci[i].stageCount && !gs; k++) gs = ci[i].pStages[k].stage == VK_SHADER_STAGE_GEOMETRY_BIT;
        if (auto *li = (const VkPipelineLibraryCreateInfoKHR *)find(ci[i].pNext, VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR))
            for (uint32_t k = 0; k < li->libraryCount && !gs; k++) gs = gs_pipes.count(li->pLibraries[k]);
        if (gs) gs_pipes[out[i]] = true;
    }
    return r;
}
static VKAPI_ATTR void VKAPI_CALL my_destroy_pipe(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) {
    VkPipeline tw = VK_NULL_HANDLE;
    { std::lock_guard<std::mutex> l(smu); gs_pipes.erase(p); auto it = gs_twin.find(p); if (it != gs_twin.end()) { tw = it->second; gs_twin.erase(it); } }
    if (tw) R.destroy_pipe(d, tw, a);
    R.destroy_pipe(d, p, a);
}
static VKAPI_ATTR VkResult VKAPI_CALL my_create_cp(VkDevice d, VkPipelineCache pc, uint32_t n, const VkComputePipelineCreateInfo *ci,
                                                   const VkAllocationCallbacks *a, VkPipeline *out) {
    VkResult r = R.create_cp(d, pc, n, ci, a, out);
    std::lock_guard<std::mutex> l(smu);
    for (uint32_t i = 0; i < n; i++) {
        bool hm = ups_mods.count(ci[i].stage.module) != 0;
        { auto it = cs_mod_hash.find(ci[i].stage.module); if (it != cs_mod_hash.end() && out[i]) cs_pipe_hash[out[i]] = it->second; }
        if (auto *mi = (const VkShaderModuleCreateInfo *)find(ci[i].stage.pNext, VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO)) hm = hm || has_hmma(mi->pCode, mi->codeSize / 4);
        if (hm && out[i]) { ups_pipes[out[i]] = true; static int lg; if (lg++ < 3) LOG("Upscaler-Probe: Compute-Pipeline mit HMMA-Helfer erkannt"); }
    }
    return r;
}
static VKAPI_ATTR void VKAPI_CALL my_dispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) {
    bool u, sk; uint64_t h;
    {
        std::lock_guard<std::mutex> l(smu); auto it = cb_ups.find(cb); u = it != cb_ups.end() && it->second; st.disp++; if (u) st.disp_ups++;
        auto ch = cb_cs.find(cb); h = ch != cb_cs.end() ? ch->second : 0;
        cs_disp_n[h]++; cs_disp_groups[h] += uint64_t(x) * y * z;
        cs_skip_load(); sk = h && cs_skipped(h);
    }
    if (h == ups_hash && ups_blit && R.blit && R.pbarrier && ups_replace(cb)) return;
    if ((u && ups_skip) || sk) return;
    R.dispatch(cb, x, y, z);
}
static VKAPI_ATTR void VKAPI_CALL my_dispatch_ind(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o) {
    bool u, sk;
    {
        std::lock_guard<std::mutex> l(smu); auto it = cb_ups.find(cb); u = it != cb_ups.end() && it->second; st.disp++; if (u) st.disp_ups++;
        auto ch = cb_cs.find(cb); uint64_t h = ch != cb_cs.end() ? ch->second : 0;
        cs_disp_n[h]++;
        cs_skip_load(); sk = h && cs_skipped(h);
    }
    if ((u && ups_skip) || sk) return;
    R.dispatch_ind(cb, b, o);
}
static VKAPI_ATTR void VKAPI_CALL my_bind_pipe(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) {
    if (bp == VK_PIPELINE_BIND_POINT_COMPUTE) {
        std::lock_guard<std::mutex> l(smu); cb_ups[cb] = ups_pipes.count(p) != 0;
        auto it = cs_pipe_hash.find(p); cb_cs[cb] = it != cs_pipe_hash.end() ? it->second : 0;
    }
    if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS) {
        std::lock_guard<std::mutex> l(smu);
        cb_gs[cb] = gs_pipes.count(p) != 0;
        if (gs_bypass) { auto it = gs_twin.find(p); if (it != gs_twin.end()) p = it->second; }
    }
    R.bind_pipe(cb, bp, p);
}
static std::unordered_map<VkCommandBuffer, VkBool32> cb_rd;   // zuletzt gesetzter dynamischer Rasterizer-Discard
static VKAPI_ATTR void VKAPI_CALL my_setrd(VkCommandBuffer cb, VkBool32 on) { { std::lock_guard<std::mutex> l(smu); cb_rd[cb] = on; } R.setrd(cb, on); }
static VKAPI_ATTR void VKAPI_CALL my_setrdext(VkCommandBuffer cb, VkBool32 on) { { std::lock_guard<std::mutex> l(smu); cb_rd[cb] = on; } R.setrdext(cb, on); }
static void set_rd(VkCommandBuffer cb, VkBool32 on) { if (R.setrd) R.setrd(cb, on); else if (R.setrdext) R.setrdext(cb, on); }
struct IbState { VkBuffer b; VkDeviceSize o; VkIndexType t; };
static std::unordered_map<VkCommandBuffer, IbState> cb_ib;
static VKAPI_ATTR void VKAPI_CALL my_bindib(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkIndexType t) {
    { std::lock_guard<std::mutex> l(smu); cb_ib[cb] = {b, o, t}; }
    R.bindib(cb, b, o, t);
}
struct SsboKey { VkBuffer b; VkDeviceSize o; };
// Pruefung Adress-Zuordnung: zuletzt gepushter Storage Buffer des GS-Bereichs (Set 0, Bindings 192..254; 194 = gp_s0)
static std::unordered_map<VkCommandBuffer, SsboKey> cb_gs_ssbo;
static VKAPI_ATTR void VKAPI_CALL my_push_ds(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout lay, uint32_t set, uint32_t n,
                                             const VkWriteDescriptorSet *w) {
    if (bp == VK_PIPELINE_BIND_POINT_COMPUTE) {
        std::lock_guard<std::mutex> l(smu);
        auto &v = cb_cs_imgs[cb]; v.clear();
        for (uint32_t i = 0; i < n; i++)
            if ((w[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || w[i].descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
                 w[i].descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) && w[i].pImageInfo)
                for (uint32_t k = 0; k < w[i].descriptorCount; k++)
                    v.push_back({w[i].dstBinding + k, w[i].descriptorType, w[i].pImageInfo[k].imageView, w[i].pImageInfo[k].imageLayout});
    }
    if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS) {
        std::lock_guard<std::mutex> l(smu);
        for (uint32_t i = 0; i < n; i++)
            if (w[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && w[i].dstBinding == 194 && w[i].pBufferInfo) {
                cb_gs_ssbo[cb] = {w[i].pBufferInfo->buffer, w[i].pBufferInfo->offset};
                st.push_gs++;
            }
    }
    R.push_ds(cb, bp, lay, set, n, w);
}
struct PreRec { IbState ib; uint32_t xc, ic, fx; int32_t vo; uint32_t fi; SsboKey key; bool has_key; };
static std::vector<PreRec> pre_q; static size_t pre_head; static bool pre_colour;
// Prepass-Draw mit (Zwillings-)GS-Pipeline merken; ein neuer Prepass nach Farbpass-Draws beginnt eine neue Liste
static void bypass_note(VkCommandBuffer cb, uint32_t xc, uint32_t ic, uint32_t fx, int32_t vo, uint32_t fi) {
    std::lock_guard<std::mutex> l(smu);
    if (pre_colour) { pre_q.clear(); pre_head = 0; pre_colour = false; }
    auto it = cb_ib.find(cb);
    auto k = cb_gs_ssbo.find(cb);
    if (it != cb_ib.end()) pre_q.push_back({it->second, xc, ic, fx, vo, fi, k != cb_gs_ssbo.end() ? k->second : SsboKey{}, k != cb_gs_ssbo.end()});
}
// indirekter Farbpass-Draw ohne GS: durch den naechsten gemerkten Prepass-Draw ersetzen; true = erledigt
static bool bypass_colour(VkCommandBuffer cb, VkBuffer ib, VkDeviceSize io) {
    PreRec r; IbState cur{}; bool have_cur;
    {
        std::lock_guard<std::mutex> l(smu);
        pre_colour = true;
        if (pre_head >= pre_q.size()) { st.bp_miss++; return false; }
        r = pre_q[pre_head++]; st.bp_match++;
        if (!r.has_key) st.ad_nokey++;
        else if (r.key.b == ib && (r.key.o & ~63ull) == (io & ~63ull)) st.ad_same++;
        else {
            st.ad_diff++;
            static int lg; if (lg++ < 6) LOG("Adresse: Prepass-SSBO %p+%llu, Farbpass-Indirect %p+%llu", (void *)r.key.b, (unsigned long long)r.key.o, (void *)ib, (unsigned long long)io);
        }
        auto it = cb_ib.find(cb); have_cur = it != cb_ib.end(); if (have_cur) cur = it->second;
    }
    R.bindib(cb, r.ib.b, r.ib.o, r.ib.t);
    R.drawidx(cb, r.xc, r.ic, r.fx, r.vo, r.fi);
    if (have_cur) R.bindib(cb, cur.b, cur.o, cur.t);   // BananaNative merkt sich seine Bindung (ib_bind)
    return true;
}
// zaehlt den Draw; Rueckgabe 1 = weglassen, 2 = mit Discard zeichnen (danach gs_after), 0 = normal
static int count_draw_cb(VkCommandBuffer cb, bool direct, uint64_t prims) {
    std::lock_guard<std::mutex> l(smu);
    (direct ? st.d_direct : st.d_indirect)++;
    st.prims += prims;
    auto it = cb_gs.find(cb);
    bool gs = it != cb_gs.end() && it->second;
    if (gs) st.d_gs++;
    if (gs && !direct) st.d_gs_ind++;
    if (!gs && !direct) st.d_ind_nogs++;
    if (gs && diag_gskip) return 1;
    if (gs && diag_gdiscard && (R.setrd || R.setrdext)) { set_rd(cb, VK_TRUE); return 2; }
    return 0;
}
static void gs_after(VkCommandBuffer cb, int mode) {   // den Wert der App wiederherstellen (BananaNative cacht dynamischen Zustand)
    if (mode != 2) return;
    VkBool32 prev;
    { std::lock_guard<std::mutex> l(smu); auto it = cb_rd.find(cb); prev = it != cb_rd.end() ? it->second : VK_FALSE; }
    set_rd(cb, prev);
}
static VKAPI_ATTR void VKAPI_CALL my_draw(VkCommandBuffer cb, uint32_t vc, uint32_t ic, uint32_t fv, uint32_t fi) {
    vc = geo_cut(vc);
    if (diag_geo < 0) ic = 1;
    int md = count_draw_cb(cb, true, uint64_t(vc) / 3 * ic);
    if (md == 1) return;
    if (!geo_skip()) R.draw(cb, vc, ic, fv, fi);
    gs_after(cb, md);
}
static VKAPI_ATTR void VKAPI_CALL my_drawidx(VkCommandBuffer cb, uint32_t xc, uint32_t ic, uint32_t fx, int32_t vo, uint32_t fi) {
    xc = geo_cut(xc);
    if (diag_geo < 0) ic = 1;
    int md = count_draw_cb(cb, true, uint64_t(xc) / 3 * ic);
    if (md == 1) return;
    if (gs_bypass) { bool g; { std::lock_guard<std::mutex> l(smu); auto it = cb_gs.find(cb); g = it != cb_gs.end() && it->second; }
                     if (g) { bypass_note(cb, xc, ic, fx, vo, fi); if (gs_bypass == 2) return; } }
    if (!geo_skip()) R.drawidx(cb, xc, ic, fx, vo, fi);
    gs_after(cb, md);
}
static VKAPI_ATTR void VKAPI_CALL my_drawind(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t st_) {
    int md = 0;
    for (uint32_t i = 0; i < n; i++) { if (md == 2) gs_after(cb, md); md = count_draw_cb(cb, false, 0); }
    if (md != 1 && geo_cnt(n)) R.drawind(cb, b, o, geo_cnt(n), st_);
    gs_after(cb, md);
}
static VKAPI_ATTR void VKAPI_CALL my_drawidxind(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t st_) {
    int md = 0;
    for (uint32_t i = 0; i < n; i++) { if (md == 2) gs_after(cb, md); md = count_draw_cb(cb, false, 0); }
    if (gs_bypass && n == 1 && md == 0) {
        bool g; { std::lock_guard<std::mutex> l(smu); auto it = cb_gs.find(cb); g = it != cb_gs.end() && it->second; }
        if (!g && bypass_colour(cb, b, o)) return;
    }
    if (md != 1 && geo_cnt(n)) R.drawidxind(cb, b, o, geo_cnt(n), st_);
    gs_after(cb, md);
}
static VKAPI_ATTR void VKAPI_CALL my_drawindc(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkBuffer cbuf, VkDeviceSize co, uint32_t mx, uint32_t st_) {
    int md = count_draw_cb(cb, false, 0);
    if (md == 1) return;
    if (geo_cnt(mx)) R.drawindc(cb, b, o, cbuf, co, geo_cnt(mx), st_);
    gs_after(cb, md);
}
static VKAPI_ATTR void VKAPI_CALL my_drawidxindc(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkBuffer cbuf, VkDeviceSize co, uint32_t mx, uint32_t st_) {
    int md = count_draw_cb(cb, false, 0);
    if (md == 1) return;
    if (geo_cnt(mx)) R.drawidxindc(cb, b, o, cbuf, co, geo_cnt(mx), st_);
    gs_after(cb, md);
}

static VKAPI_ATTR VkResult VKAPI_CALL my_release(VkQueue q, uint32_t n, const VkSemaphore *w, VkImage img, int *fd) {
    note_frame();
    return R.release(q, n, w, img, fd);
}

// ---- v48/v49: Entpacken auf der GPU (PVRPLACED_BC_GPU) und Auto-Aufteilung ----
// Die Regionen, die die GPU bekommt, entpackt ein eigener Command-Buffer je Spiel-Command-Buffer (gcb). Alle gcb einer Abgabe gehen als EIGENE Abgabe mit
// Fence an die Queue, bevor die CPU ihren Teil entpackt: so arbeiten GPU und CPU-Pool gleichzeitig, und die Abgabe des Spiels folgt danach (die Barriere im gcb
// gilt in Abgabereihenfolge auch fuer sie). Gemessen wird im Betrieb (gpu_poll): GPU-Zeit je Byte aus den Timestamps im gcb, der Rueckstau der GPU
// (Abgabe bis Fence minus GPU-Zeit: so lange stand unsere Arbeit hinter der des Spiels an) und die Wanduhr des CPU-Pools je Byte (my_submit).
static std::atomic<uint64_t> gpu_regions{0}, gpu_bytes{0};
static std::mutex gmu;   // Schaetzwerte und offene Abgaben (nie zusammen mit mu halten: erst mu, dann gmu)
static double est_cpu = 1.0, est_gpu = 1.0, gpu_lag_ms = 0;   // ns je RGBA-Byte (Start: CPU-Pool DKB 15.12. ~1 GB/s; GPU vorsichtig gleich), Rueckstau ms
static uint64_t gpu_sample_ns;   // letzte GPU-Messung (Auto probiert die GPU wieder, wenn sie lange nichts bekam)
static std::atomic<uint64_t> au_cpu_b{0}, au_cpu_ns{0}, au_gpu_b{0}, au_gpu_ns{0}, au_lag_ns{0}, au_lag_n{0};   // fuer die 5-s-Zeile (bc_live)
struct GPend { VkFence fence; uint64_t t_sub; std::vector<std::pair<int, uint64_t>> q; };   // Timestamp-Paar, Bytes
static std::vector<GPend> gpend;
static std::vector<VkFence> gfree;   // signalisierte, wiederverwendbare Fences
static std::vector<int> qfree;       // freie Timestamp-Paare
static std::condition_variable gcv;
static uint64_t now_ns();
static void ema(double &v, double x, double a) { v += a * (x - v); }

// Offene Abgaben abholen: GPU-Zeit je Byte und Rueckstau lernen (eigener Thread, 0,5 ms Takt solange etwas offen ist)
static void gpu_poll_start() {
    std::thread([] {
        pthread_setname_np(pthread_self(), "pvr-bcgpu");
        std::unique_lock<std::mutex> l(gmu);
        for (;;) {
            gcv.wait(l, [] { return !gpend.empty(); });
            l.unlock();
            usleep(500);
            l.lock();
            for (size_t i = 0; i < gpend.size();) {
                GPend &p = gpend[i];
                if (D.fence_status(D.dev, p.fence) != VK_SUCCESS) { i++; continue; }
                const uint64_t done = now_ns();
                uint64_t exec = 0, bytes = 0;
                if (D.qp)
                    for (auto &[qi, b] : p.q) {
                        uint64_t t[2] = {0, 0};
                        if (qi >= 0 && D.get_qp(D.dev, D.qp, 2 * qi, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t[1] > t[0]) {
                            exec += uint64_t((t[1] - t[0]) * D.ts_ns); bytes += b;
                        }
                    }
                const uint64_t span = done - p.t_sub;
                if (bytes >= (256u << 10) && exec > 0 && exec <= span) {   // kleine Abgaben messen vor allem den festen Aufwand
                    ema(est_gpu, double(exec) / bytes, 0.25);
                    gpu_sample_ns = done;
                }
                const uint64_t lag = exec <= span ? span - exec : 0;
                ema(gpu_lag_ms, lag / 1e6, 0.2);
                au_gpu_ns += exec; au_lag_ns += lag; au_lag_n++;
                gfree.push_back(p.fence);
                gpend[i] = std::move(gpend.back()); gpend.pop_back();
            }
        }
    }).detach();
}

// Bloecke der Quelle eng gepackt in den Zwischenpuffer; gelesen wird wie beim CPU-Pfad erst beim Submit
static uint64_t gpu_fill(const std::vector<Decode> &todo) {
    uint64_t bytes = 0;
    for (auto &d : todo) {
        BcJob j;
        if (!d.gpu || !d.bbuf || !decode_job(d, &j)) continue;
        for (uint32_t L = 0; L < j.layers; L++)
            for (uint32_t y = 0; y < j.hb; y++)
                memcpy(d.bptr + (size_t(L) * j.hb + y) * j.wb * 16, j.src + (size_t(L) * j.sbh + y) * j.sbw * 16, size_t(j.wb) * 16);
        bytes += d.layer * j.layers;
    }
    return bytes;
}
// Descriptor-Fenster ab off (Basis auf 256 abgerundet: minStorageBufferOffsetAlignment ist hoechstens 256); *rel = Versatz in unit-Einheiten
static VkDescriptorBufferInfo gpu_range(VkBuffer b, VkDeviceSize off, VkDeviceSize n, uint32_t unit, uint32_t *rel) {
    VkDeviceSize base = off & ~VkDeviceSize(255);
    *rel = uint32_t((off - base) / unit);
    return {b, base, off - base + n};
}
static uint64_t region_bytes(const Decode &d) { return d.layer * d.r.imageSubresource.layerCount * d.r.imageExtent.depth; }
// Entpack-Command-Buffer des Spiel-Command-Buffers c aufzeichnen, nur die Regionen mit d.gpu (unter mu: der Pool gehoert allen)
static bool gpu_record(Cb &c) {
    if (!c.gcb) {
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, D.pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        if (D.alloc_cbs(D.dev, &ai, &c.gcb)) { c.gcb = VK_NULL_HANDLE; return false; }
        if (D.qp && c.qi < 0) {
            std::lock_guard<std::mutex> g(gmu);
            static int qnext;
            if (!qfree.empty()) { c.qi = qfree.back(); qfree.pop_back(); } else if (qnext < GQ) c.qi = qnext++;
        }
    }
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    if (D.begin_cb(c.gcb, &bi)) return false;
    if (c.qi >= 0) { D.reset_qp(c.gcb, D.qp, 2 * c.qi, 2); D.write_ts(c.gcb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, D.qp, 2 * c.qi); }
    int cur = -1;
    c.gbytes = 0;
    for (auto &d : c.todo) {
        if (!d.gpu || !d.bbuf) continue;
        const int p = is_bc7(d.fmt);
        if (p != cur) { D.bind_pipe(c.gcb, VK_PIPELINE_BIND_POINT_COMPUTE, D.pipe[p]); cur = p; }
        const uint32_t wb = (d.r.imageExtent.width + 3) / 4, hb = (d.r.imageExtent.height + 3) / 4;
        const uint32_t layers = d.r.imageSubresource.layerCount * d.r.imageExtent.depth;
        uint32_t so, dof;
        VkDescriptorBufferInfo bs = gpu_range(d.bbuf, d.boff, VkDeviceSize(wb) * hb * 16 * layers, 16, &so);
        VkDescriptorBufferInfo bd = gpu_range(d.obuf, d.ooff, d.layer * layers, 4, &dof);
        VkWriteDescriptorSet w[2] = {
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bs, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bd, nullptr}};
        D.push_ds(c.gcb, VK_PIPELINE_BIND_POINT_COMPUTE, D.lay, 0, 2, w);
        for (uint32_t L = 0; L < layers; L++) {
            const uint32_t pc[6] = {wb, hb, d.fmt == VK_FORMAT_BC6H_SFLOAT_BLOCK, so + L * wb * hb, 0, dof + uint32_t(L * d.layer / 4)};
            D.push_c(c.gcb, D.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
            D.dispatch(c.gcb, (wb + 7) / 8, (hb + 7) / 8, 1);
        }
        c.gbytes += d.layer * layers;
    }
    // Shader-Schreiben vor den Kopien des Spiel-Command-Buffers (folgt in Abgabereihenfolge)
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};
    D.pbarrier(c.gcb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    if (c.qi >= 0) D.write_ts(c.gcb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, D.qp, 2 * c.qi + 1);
    if (D.end_cb(c.gcb)) return false;
    return true;
}
// v49 Auto: GPU zuerst (entpackt ~4x schneller als der CPU-Pool und haelt den Abgabe-Thread des Spiels nicht auf). Die CPU hilft nur als Notventil
// (au_help, bc_live setzt es einmal pro Sekunde): GPU hat Rueckstau > 8 ms je Abgabe UND der Prozess nutzt weniger als die Haelfte der Kerne.
// Dann wird so verteilt, dass beide etwa gleichzeitig fertig sind, GPU-Zeit doppelt gewichtet (sie fehlt dann dem Bild).
static void gpu_assign(std::vector<Decode *> &items, int mode) {
    if (mode == BCM_GPU || !au_help.load(std::memory_order_relaxed)) { for (Decode *d : items) d->gpu = d->bbuf != VK_NULL_HANDLE; return; }
    double cpu, gpu; { std::lock_guard<std::mutex> g(gmu); cpu = est_cpu; gpu = est_gpu * 2; }
    std::sort(items.begin(), items.end(), [](Decode *a, Decode *b) { return region_bytes(*a) > region_bytes(*b); });
    double lc = 0, lg = 0;
    for (Decode *d : items) {
        const uint64_t b = region_bytes(*d);
        const double cc = b * cpu, gc = b * gpu;
        d->gpu = d->bbuf && lg + gc < lc + cc;
        if (d->gpu) lg += gc; else lc += cc;
    }
}
// Bloecke kopieren, Entpack-Command-Buffer aufzeichnen und als eigene Abgabe an q geben. Regionen fuer die CPU kommen nach cpu_work.
static void gpu_submit(VkQueue q, uint32_t n, const VkSubmitInfo *s, int mode, std::vector<Decode> &cpu_work) {
    std::vector<VkCommandBuffer> work;
    {
        std::unique_lock<std::mutex> l(mu);
        bool kicked = false;
        std::vector<Decode *> fresh;
        for (uint32_t i = 0; i < n; i++)
            for (uint32_t j = 0; j < s[i].commandBufferCount; j++) {
                auto it = cbs.find(s[i].pCommandBuffers[j]);
                if (it == cbs.end() || it->second.todo.empty()) continue;
                if (it->second.kick) { kicked = true; continue; }   // im Hintergrund auf der CPU angestossen: das entpackt die CPU fertig
                work.push_back(it->first);
                if (!it->second.grec) for (auto &d : it->second.todo) fresh.push_back(&d);
            }
        if (kicked) kick_wait(l, n, s);
        if (!fresh.empty()) gpu_assign(fresh, mode);
    }
    if (work.empty()) return;
    std::vector<Decode> todo;
    std::vector<VkCommandBuffer> sub;
    std::vector<std::pair<int, uint64_t>> qs;
    uint64_t gb = 0, regions = 0;
    for (VkCommandBuffer cb : work) {
        { std::lock_guard<std::mutex> l(mu); todo = cbs[cb].todo; }
        gb += gpu_fill(todo);   // (decode_job nimmt mu selbst)
        for (auto &d : todo) if (!d.gpu || !d.bbuf) cpu_work.push_back(d); else regions++;
    }
    {
        std::lock_guard<std::mutex> l(mu);
        for (VkCommandBuffer cb : work) {
            Cb &c = cbs[cb];
            if (!c.grec) {
                bool any = false;
                for (auto &d : c.todo) any |= d.gpu && d.bbuf;
                c.gany = any && gpu_record(c);
                if (any && !c.gany) {
                    static int lg; if (lg++ < 8) LOG("v49: Entpack-Command-Buffer nicht aufgezeichnet, diese Regionen entpackt die CPU");
                    for (auto &d : c.todo) if (d.gpu) { d.gpu = false; cpu_work.push_back(d); }
                }
                c.grec = true;
            }
            if (c.gany) { sub.push_back(c.gcb); qs.push_back({c.qi, c.gbytes}); }
        }
    }
    if (!sub.empty()) {
        VkFence fence = VK_NULL_HANDLE;
        {
            std::lock_guard<std::mutex> g(gmu);
            if (!gfree.empty()) { fence = gfree.back(); gfree.pop_back(); D.reset_fences(D.dev, 1, &fence); }
            else if (gpend.size() < 64) { VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; if (D.create_fence(D.dev, &fi, nullptr, &fence)) fence = VK_NULL_HANDLE; }
        }
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, uint32_t(sub.size()), sub.data()};
        const uint64_t t = now_ns();
        if (D.queue_submit(q, 1, &si, fence)) { static int lg; if (lg++ < 8) LOG("v49: Abgabe der Entpack-Command-Buffer fehlgeschlagen"); if (fence) { std::lock_guard<std::mutex> g(gmu); gfree.push_back(fence); } fence = VK_NULL_HANDLE; }
        if (fence) { std::lock_guard<std::mutex> g(gmu); gpend.push_back({fence, t, std::move(qs)}); gcv.notify_one(); }
    }
    au_gpu_b += gb;
    uint64_t tot = gpu_bytes.fetch_add(gb, std::memory_order_relaxed) + gb;
    uint64_t before = gpu_regions.fetch_add(regions, std::memory_order_relaxed), after = before + regions;
    if (regions && (before < 4 || before / 256 != after / 256))
        LOG("v48: BC6H/BC7 auf der GPU entpackt: %llu Uploads, %.1f MiB RGBA", (unsigned long long)after, tot / 1048576.0);
}

// v48/v49 Live-Schalter: liest einmal pro Sekunde PVRPLACED_BC_GPU (setzt der Host per setenv, wenn das Schnellmenue "env ..." schickt)
// und Download/pvrplaced-bcgpu.txt ("0" = CPU, "1" = GPU, "3" = Auto, fehlt = bleibt); die zuletzt geaenderte Quelle gilt.
// shortcut: getenv neben dem setenv des Hosts ist nicht streng threadsicher; einmal pro Sekunde, Host liest seine Schalter genauso.
// Beim Umschalten eine Logzeile mit der abgelaufenen Phase: Uploads, MiB RGBA, Zeit im Submit (CPU: Entpacken, GPU: Blockkopie + Aufzeichnen).
// Alle 5 s mit Arbeit eine Zeile, wer was entpackt hat und was Auto gerade schaetzt.
// CPU-Hintergrund-Entpacken (DM_VK_ASYNC_BC) laeuft ausserhalb des Submits und zaehlt dort nicht mit.
static std::atomic<uint64_t> phase_ns{0}, phase_subs{0};
static const char *mode_name(int m) { return m == BCM_GPU ? "GPU" : m == BCM_AUTO ? "Auto" : "CPU"; }
static int mode_char(int c) { return c == '0' || c == '2' ? BCM_CPU : c == '1' ? BCM_GPU : c == '3' ? BCM_AUTO : -1; }
static void bc_live_start() {
    gpu_poll_start();
    std::thread([] {
        pthread_setname_np(pthread_self(), "pvr-bclive");
        int last_file = -1, last_env = -1, sec = 0;
        const long tck = sysconf(_SC_CLK_TCK), ncpu = sysconf(_SC_NPROCESSORS_CONF);
        unsigned long long pticks = 0; uint64_t pt = now_ns(); double cpu_frac = 0;
        bool first = true;
        uint64_t t0 = now_ns(), r0 = bc_regions.load() + gpu_regions.load(), b0 = bc_bytes.load() + gpu_bytes.load();
        for (;;) {
            int fv = -1;
            if (FILE *f = fopen("/storage/emulated/0/Download/pvrplaced-bcgpu.txt", "r")) { fv = mode_char(fgetc(f)); fclose(f); }
            const char *e = getenv("PVRPLACED_BC_GPU");
            const int ev = e && *e ? mode_char(*e) : -1;
            int v = -1;   // neuer Wunsch: nur eine Quelle, die sich geaendert hat (beim Start nur die Datei)
            if (!first && ev >= 0 && ev != last_env) v = ev;
            if (fv >= 0 && (first || fv != last_file)) v = fv;
            last_env = ev; last_file = fv; first = false;
            const int was = bc_mode.load();
            if (v >= 0 && v != was) {
                const uint64_t t = now_ns(), r = bc_regions.load() + gpu_regions.load(), b = bc_bytes.load() + gpu_bytes.load();
                LOG("v48 Phase %s zu Ende: %.1f s, %llu Uploads, %.1f MiB RGBA, %.1f ms im Submit (%llu Submits mit BC); jetzt %s",
                    mode_name(was), (t - t0) / 1e9, (unsigned long long)(r - r0), (b - b0) / 1048576.0, phase_ns.exchange(0) / 1e6,
                    (unsigned long long)phase_subs.exchange(0), mode_name(v));
                t0 = t; r0 = r; b0 = b;
                bc_mode.store(v);
            }
            if (FILE *f = fopen("/proc/self/stat", "r")) {   // v49: Prozess-CPU-Anteil (utime+stime) an allen Kernen
                char buf[1024]; size_t k = fread(buf, 1, sizeof buf - 1, f); fclose(f); buf[k] = 0;
                unsigned long long ut = 0, st = 0;
                if (const char *r = strrchr(buf, ')')) sscanf(r + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &st);
                const uint64_t t = now_ns();
                if (pticks && tck > 0 && ncpu > 0) cpu_frac = double(ut + st - pticks) / tck / ((t - pt) / 1e9) / ncpu;
                pticks = ut + st; pt = t;
            }
            { double lag; { std::lock_guard<std::mutex> l(gmu); lag = gpu_lag_ms; }
              au_help.store(lag > 8.0 && cpu_frac < 0.5); }
            if (++sec % 5 == 0 && (au_cpu_b.load() || au_gpu_b.load())) {
                double c, g, lag; { std::lock_guard<std::mutex> l(gmu); c = est_cpu; g = est_gpu; lag = gpu_lag_ms; }
                const uint64_t ln = au_lag_n.exchange(0);
                LOG("v49 %s 5 s: CPU %.1f MiB in %.1f ms (Pool, Wanduhr), GPU %.1f MiB in %.1f ms GPU-Zeit, GPU-Rueckstau %.1f ms je Abgabe; Schaetzung CPU %.2f / GPU %.2f ns je Byte, Rueckstau %.1f ms; Prozess-CPU %.0f %%, CPU hilft %s",
                    mode_name(bc_mode.load()), au_cpu_b.exchange(0) / 1048576.0, au_cpu_ns.exchange(0) / 1e6, au_gpu_b.exchange(0) / 1048576.0, au_gpu_ns.exchange(0) / 1e6,
                    ln ? au_lag_ns.exchange(0) / 1e6 / ln : 0.0, c, g, lag, cpu_frac * 100, au_help.load() ? "ja" : "nein");
            }
            sleep(1);
        }
    }).detach();
}

static VKAPI_ATTR VkResult VKAPI_CALL my_submit(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) {
    const bool lean = lean_mode();
    const uint32_t nbc = n_bc_cbs.load(std::memory_order_acquire);
    if (lean && nbc == 0) return R.submit(q, n, s, f);
    std::vector<Decode> work;
    const uint64_t pt0 = gpu_ok && nbc > 0 ? now_ns() : 0;   // v48: Zeit im Submit je Phase (CPU/GPU), siehe bc_live
    const int mode = gpu_ok ? bc_mode.load(std::memory_order_relaxed) : BCM_CPU;
    if (mode != BCM_CPU && nbc > 0) {
        gpu_submit(q, n, s, mode, work);   // v49: GPU-Teil schon an der Queue, die CPU entpackt work gleichzeitig
    } else if (nbc > 0) {
        std::unique_lock<std::mutex> l(mu);
        bool kicked = false;
        for (uint32_t i = 0; i < n; i++)
            for (uint32_t j = 0; j < s[i].commandBufferCount; j++) {
                auto it = cbs.find(s[i].pCommandBuffers[j]);
                if (it == cbs.end() || it->second.todo.empty()) continue;
                if (it->second.kick) { kicked = true; continue; }   // v47: im Hintergrund entpackt (oder noch dabei)
                work.insert(work.end(), it->second.todo.begin(), it->second.todo.end());
            }
        if (kicked) kick_wait(l, n, s);
    }
    if (!work.empty()) {
        uint64_t bytes = 0;
        std::vector<BcJob> jobs;
        jobs.reserve(work.size());
        for (auto &d : work) {
            BcJob j;
            if (decode_job(d, &j)) jobs.push_back(j);
            bytes += d.layer * d.r.imageSubresource.layerCount;
        }
        const uint64_t dt0 = gpu_ok ? now_ns() : 0;
        bc_pool.decode(jobs, bc_threads);
        if (dt0) {   // v49: Wanduhr des Pools je Byte (fuer Auto und die 5-s-Zeile)
            const uint64_t dt = now_ns() - dt0;
            au_cpu_b += bytes; au_cpu_ns += dt;
            if (bytes >= (256u << 10)) { std::lock_guard<std::mutex> g(gmu); ema(est_cpu, double(dt) / bytes, 0.25); }
        }
        uint64_t tot_bytes = bc_bytes.fetch_add(bytes, std::memory_order_relaxed) + bytes;
        uint64_t before = bc_regions.fetch_add(work.size(), std::memory_order_relaxed);
        uint64_t after = before + work.size();
        if (before < 4 || before / 256 != after / 256)
            LOG("BC6H/BC7 entpackt: %llu Uploads, %.1f MiB RGBA", (unsigned long long)after, tot_bytes / 1048576.0);
    }
    if (pt0) { phase_ns.fetch_add(now_ns() - pt0, std::memory_order_relaxed); phase_subs.fetch_add(1, std::memory_order_relaxed); }
    if (lean) return R.submit(q, n, s, f);
    uint64_t t0 = now_ns();
    VkResult r = R.submit(q, n, s, f);
    note_submit(n, s, t0, now_ns());
    return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL my_begin_cb(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi) {
    if (n_cbs.load(std::memory_order_acquire) > 0) {
        std::unique_lock<std::mutex> l(mu);
        auto it = cbs.find(cb);
        if (it != cbs.end()) {
            if (it->second.kick == 1) { kick_cv.wait(l, [&] { return it->second.kick != 1; }); }   // v47: der Hintergrund schreibt noch in seine Zwischenpuffer
            it->second.kick = 0;
            it->second.grec = false;   // v48: Entpack-Command-Buffer beim naechsten Submit neu aufzeichnen
            it->second.cur = 0; it->second.off = 0;
            if (bc_keep) {   // v46: ueber dem Deckel liegende Bloecke zurueck (die letzte Abgabe dieses Command-Buffers ist fertig, sonst duerfte er nicht neu beginnen)
                VkDeviceSize kept = 0; size_t keep = 0;
                auto &ch = it->second.chunks;
                while (keep < ch.size() && kept + ch[keep].size <= bc_keep) kept += ch[keep++].size;
                for (size_t i = keep; i < ch.size(); i++) {
                    D.destroy_buffer(D.dev, ch[i].buf, nullptr); D.free(D.dev, ch[i].mem, nullptr);
                    bc_stage_bytes.fetch_sub(ch[i].size, std::memory_order_relaxed); bc_stage_freed.fetch_add(ch[i].size, std::memory_order_relaxed);
                }
                ch.resize(keep);
            }
            if (!it->second.todo.empty()) {
                it->second.todo.clear();
                n_bc_cbs.fetch_sub(1, std::memory_order_release);
            }
        }
    }
    if (!lean_mode()) { std::lock_guard<std::mutex> l(smu); cb_gs.erase(cb); cb_rd.erase(cb); cb_ib.erase(cb); cb_gs_ssbo.erase(cb); cb_ups.erase(cb); cb_cs.erase(cb); cb_cs_imgs.erase(cb); }   // neuer Inhalt: noch nichts gebunden/gesetzt
    return R.begin_cb(cb, bi);
}

// shortcut: Zwischenpuffer werden nur bei vkFreeCommandBuffers frei, nicht bei vkDestroyCommandPool.
static VKAPI_ATTR void VKAPI_CALL my_free_cbs(VkDevice d, VkCommandPool pool, uint32_t n, const VkCommandBuffer *b) {
    if (n_cbs.load(std::memory_order_acquire) > 0) {
        std::lock_guard<std::mutex> l(mu);
        for (uint32_t i = 0; i < n; i++) {
            auto it = cbs.find(b[i]);
            if (it == cbs.end()) continue;
            if (!it->second.todo.empty()) n_bc_cbs.fetch_sub(1, std::memory_order_release);
            for (auto &k : it->second.chunks) { D.destroy_buffer(d, k.buf, nullptr); D.free(d, k.mem, nullptr); bc_stage_bytes.fetch_sub(k.size, std::memory_order_relaxed); }
            if (it->second.gcb) D.free_cbs(d, D.pool, 1, &it->second.gcb);   // v48
            if (it->second.qi >= 0) { std::lock_guard<std::mutex> g(gmu); qfree.push_back(it->second.qi); }   // v49
            cbs.erase(it);
            n_cbs.fetch_sub(1, std::memory_order_release);
        }
    }
    R.free_cbs(d, pool, n, b);
}

// ---- Einhaengen ----

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL my_gipa(VkInstance i, const char *n);
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL my_gdpa(VkDevice d, const char *n);
static PFN_vkVoidFunction unused_slot;
#define H(name, fn, slot, dg) {name, (PFN_vkVoidFunction)fn, (PFN_vkVoidFunction *)&slot, dg}
static const struct { const char *name; PFN_vkVoidFunction ours; PFN_vkVoidFunction *real; bool diag; } hooks[] = {
    H("vkGetInstanceProcAddr", my_gipa, unused_slot, false),
    H("vkGetDeviceProcAddr", my_gdpa, R.gdpa, false),
    H("vkEnumerateDeviceExtensionProperties", my_enum_ext, R.enum_ext, false),
    H("vkGetPhysicalDeviceFeatures2", my_feat2, R.feat2, false),
    H("vkGetPhysicalDeviceFeatures2KHR", my_feat2khr, R.feat2khr, false),
    H("vkGetPhysicalDeviceProperties2", my_prop2, R.prop2, false),
    H("vkGetPhysicalDeviceProperties2KHR", my_prop2khr, R.prop2khr, false),
    H("vkCreateDevice", my_create_device, R.create_device, false),
    H("vkAllocateMemory", my_alloc, R.alloc, false),
    H("vkFreeMemory", my_free, R.free, false),
    H("vkUnmapMemory", my_unmap, R.unmap, false),
    H("vkMapMemory2", my_map2, R.map2, false),
    H("vkMapMemory2KHR", my_map2khr, R.map2khr, false),
    H("vkUnmapMemory2", my_unmap2, R.unmap2, false),
    H("vkUnmapMemory2KHR", my_unmap2khr, R.unmap2khr, false),
    H("vkMapMemory", my_map1, R.map1, false),
    H("vkGetPhysicalDeviceFeatures", my_feat1, R.feat1, false),
    H("vkGetPhysicalDeviceFormatProperties", my_fmt1, R.fmt1, false),
    H("vkGetPhysicalDeviceFormatProperties2", my_fmt2, R.fmt2, false),
    H("vkGetPhysicalDeviceFormatProperties2KHR", my_fmt2khr, R.fmt2khr, false),
    H("vkGetPhysicalDeviceImageFormatProperties", my_ifp1, R.ifp1, false),
    H("vkGetPhysicalDeviceImageFormatProperties2", my_ifp2, R.ifp2, false),
    H("vkGetPhysicalDeviceImageFormatProperties2KHR", my_ifp2khr, R.ifp2khr, false),
    H("vkGetPhysicalDeviceSparseImageFormatProperties", my_sp1, R.sp1, false),
    H("vkGetPhysicalDeviceSparseImageFormatProperties2", my_sp2, R.sp2, false),
    H("vkGetPhysicalDeviceSparseImageFormatProperties2KHR", my_sp2khr, R.sp2khr, false),
    H("vkCreateImage", my_create_image, R.create_image, false),
    H("vkDestroyImage", my_destroy_image, R.destroy_image, false),
    H("vkCreateImageView", my_create_view, R.create_view, false),
    H("vkBindBufferMemory", my_bind_buf, R.bind_buf, false),
    H("vkCmdCopyBufferToImage", my_copy_b2i, R.copy_b2i, false),
    H("vkBeginCommandBuffer", my_begin_cb, R.begin_cb, false),
    H("vkFreeCommandBuffers", my_free_cbs, R.free_cbs, false),
    H("vkQueueSubmit", my_submit, R.submit, false),
    H("vkSignalSemaphore", my_signal, R.signal, true),
    H("vkSignalSemaphoreKHR", my_signalkhr, R.signalkhr, true),
    H("vkWaitSemaphores", my_waitsem, R.waitsem, true),
    H("vkWaitSemaphoresKHR", my_waitsemkhr, R.waitsemkhr, true),
    H("vkWaitForFences", my_waitfences, R.waitfences, true),
    H("vkSetEvent", my_setevent, R.setevent, true),
    H("vkCmdWaitEvents", my_cmdwaitev, R.cmdwaitev, true),
    H("vkCmdWaitEvents2", my_cmdwaitev2, R.cmdwaitev2, true),
    H("vkCmdWaitEvents2KHR", my_cmdwaitev2khr, R.cmdwaitev2khr, true),
    H("vkQueueSignalReleaseImageANDROID", my_release, R.release, true),
    H("vkCmdSetViewport", my_setvp, R.setvp, true),
    H("vkCmdSetScissor", my_setsc, R.setsc, true),
    H("vkCmdSetViewportWithCount", my_setvpc, R.setvpc, true),
    H("vkCmdSetViewportWithCountEXT", my_setvpcext, R.setvpcext, true),
    H("vkCmdSetScissorWithCount", my_setscc, R.setscc, true),
    H("vkCmdSetScissorWithCountEXT", my_setsccext, R.setsccext, true),
    H("vkCmdBeginRenderPass", my_beginrp, R.beginrp, true),
    H("vkCmdBeginRenderPass2", my_beginrp2, R.beginrp2, true),
    H("vkCmdBeginRenderPass2KHR", my_beginrp2khr, R.beginrp2khr, true),
    H("vkCmdBeginRendering", my_beginr, R.beginr, true),
    H("vkCmdBeginRenderingKHR", my_beginrkhr, R.beginrkhr, true),
    H("vkCmdDraw", my_draw, R.draw, true),
    H("vkCmdDrawIndexed", my_drawidx, R.drawidx, true),
    H("vkCmdDrawIndirect", my_drawind, R.drawind, true),
    H("vkCmdDrawIndexedIndirect", my_drawidxind, R.drawidxind, true),
    H("vkCmdDrawIndirectCount", my_drawindc, R.drawindc, true),
    H("vkCmdDrawIndexedIndirectCount", my_drawidxindc, R.drawidxindc, true),
    H("vkCreateGraphicsPipelines", my_create_gp, R.create_gp, true),
    H("vkDestroyPipeline", my_destroy_pipe, R.destroy_pipe, true),
    H("vkCmdBindPipeline", my_bind_pipe, R.bind_pipe, true),
    H("vkCreateShaderModule", my_create_sm, R.create_sm, true),
    H("vkCmdBindIndexBuffer", my_bindib, R.bindib, true),
    H("vkCmdPushDescriptorSetKHR", my_push_ds, R.push_ds, true),
    H("vkCreateComputePipelines", my_create_cp, R.create_cp, true),
    H("vkCmdDispatch", my_dispatch, R.dispatch, true),
    H("vkCmdDispatchIndirect", my_dispatch_ind, R.dispatch_ind, true),
    H("vkCmdSetRasterizerDiscardEnable", my_setrd, R.setrd, true),
    H("vkCmdSetRasterizerDiscardEnableEXT", my_setrdext, R.setrdext, true),
    // shortcut: vkCmdCopyBufferToImage2, vkQueueSubmit2 und vkBindBufferMemory2 fehlen; BananaNative nutzt sie nicht.
};
// Nur ersetzen, was der Treiber selbst anbietet; den echten Zeiger fuer den Durchruf merken.
static PFN_vkVoidFunction hook(const char *n, PFN_vkVoidFunction r) {
    if (r) {
        const bool lean = lean_mode();
        for (auto &h : hooks) {
            if (!strcmp(n, h.name)) {
                if (lean && h.diag) return r;
                *h.real = r;
                return h.ours;
            }
        }
    }
    return r;
}
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL my_gdpa(VkDevice d, const char *n) {
    if ((nat_bc7 || nat_bc6) && !strncmp(n, "vkPvrplaced", 11)) return nullptr;
    if (!strcmp(n, "vkPvrplacedBcKickDM")) return (PFN_vkVoidFunction)pv_bc_kick;   // v47 (BananaNative DM_VK_ASYNC_BC)
    if (!strcmp(n, "vkPvrplacedBcBusyDM")) return (PFN_vkVoidFunction)pv_bc_busy;
    return hook(n, R.gdpa(d, n));
}
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL my_gipa(VkInstance i, const char *n) {
    if (i) g_inst = i;
    return hook(n, real_dev->GetInstanceProcAddr(i, n));
}

// ---- HAL-Modul: wird statt vulkan.powervr.so geladen ----

static void *open_real() {
    if (void *so = dlopen(REAL_DRIVER, RTLD_NOW | RTLD_LOCAL)) return so;
    LOG("dlopen %s: %s; versuche den sphal-Namespace", REAL_DRIVER, dlerror());
    using GetNs = android_namespace_t *(*)(const char *);
    auto get = (GetNs)dlsym(RTLD_DEFAULT, "android_get_exported_namespace");
    if (!get) get = (GetNs)dlsym(RTLD_DEFAULT, "__loader_android_get_exported_namespace");
    android_namespace_t *ns = get ? get("sphal") : nullptr;
    if (!ns) { LOG("kein sphal-Namespace"); return nullptr; }
    android_dlextinfo ext = {.flags = ANDROID_DLEXT_USE_NAMESPACE, .library_namespace = ns};
    return android_dlopen_ext(REAL_DRIVER, RTLD_NOW | RTLD_LOCAL, &ext);
}

static int my_close(hw_device_t *) { log_publish(); return real_dev->common.close(&real_dev->common); }

// Lader: liegt Download/pvrplaced-impl.so da, wird sie (ueber memfd, weil /sdcard nicht ausfuehrbar ist) geladen und
// uebernimmt; so lassen sich neue Shim-Staende per adb aufspielen ohne BananaNatives "Install a driver zip".
// Die geladene Kopie erkennt sich an PVRPLACED_IMPL_ACTIVE und laedt nicht noch einmal. Faellt sie aus: eingebauter Stand.
#ifdef PVRPLACED_DEV_LOADER   // only for development builds: any app with storage access could plant this file
static int load_impl(const char *id, hw_device_t **out) {
    if (getenv("PVRPLACED_IMPL_ACTIVE")) return -1;
    int fd = open("/storage/emulated/0/Download/pvrplaced-impl.so", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    int mfd = memfd_create("pvrplaced-impl", MFD_CLOEXEC);
    char buf[65536]; ssize_t r; bool ok = mfd >= 0;
    while (ok && (r = read(fd, buf, sizeof buf)) > 0) ok = write(mfd, buf, r) == r;
    close(fd);
    if (!ok) { LOG("Lader: pvrplaced-impl.so nicht kopierbar"); if (mfd >= 0) close(mfd); return -1; }
    setenv("PVRPLACED_IMPL_ACTIVE", "1", 1);
    android_dlextinfo ext = {}; ext.flags = ANDROID_DLEXT_USE_LIBRARY_FD; ext.library_fd = mfd;
    void *so = android_dlopen_ext("pvrplaced-impl.so", RTLD_NOW | RTLD_LOCAL, &ext);
    auto *m = so ? (hw_module_t *)dlsym(so, "HMI") : nullptr;
    if (m && m->methods->open(m, id, out) == 0) return 0;
    LOG("Lader: pvrplaced-impl.so nicht ladbar (%s), eingebauter Stand", so ? "HMI/open" : dlerror());
    unsetenv("PVRPLACED_IMPL_ACTIVE");
    return -1;
}

#else
static int load_impl(const char *, hw_device_t **) { return -1; }
#endif

static int my_open(const hw_module_t *, const char *id, hw_device_t **out) {
    if (!real_dev && load_impl(id, out) == 0) return 0;
    if (!real_dev) {
        void *so = open_real();
        auto *m = so ? (hw_module_t *)dlsym(so, "HMI") : nullptr;
        if (!m || m->methods->open(m, id, (hw_device_t **)&real_dev)) {
            LOG("echter Treiber nicht ladbar: %s", so ? "HMI/open" : dlerror());
            real_dev = nullptr;
            return -1;
        }
        my_dev = *real_dev;
        my_dev.common.close = my_close;
        my_dev.GetInstanceProcAddr = my_gipa;
        // v48: Rueckweg fuer BananaNative DM_VK_ASYNC_BC, falls libvulkan.so vkGetDeviceProcAddr("vkPvrplacedBcKickDM") mit NULL beantwortet:
        // "<pid>:<kick>:<busy>" (hex); die PID, weil die Umgebung an Kindprozesse vererbt wird, deren Adressen nicht stimmen. Nur die Kopie, die den Treiber stellt, setzt sie
        { char ops[96]; snprintf(ops, sizeof ops, "%x:%llx:%llx", (unsigned)getpid(), (unsigned long long)(uintptr_t)pv_bc_kick, (unsigned long long)(uintptr_t)pv_bc_busy); setenv("PVRPLACED_BC_OPS", ops, 1); }
        LOG("pvrplaced v50 (impl, %s): echter Treiber geladen, PVRPLACED_BC_DEBUG beim Laden: %s",
            lean_mode() ? "lean_mode=1" : "diag", getenv("PVRPLACED_BC_DEBUG") ? getenv("PVRPLACED_BC_DEBUG") : "(nicht gesetzt)");
    }
    *out = &my_dev.common;
    return 0;
}

static hw_module_methods_t methods = {my_open};
extern "C" __attribute__((visibility("default"))) hw_module_t HMI = {
    ('H' << 24) | ('W' << 16) | ('M' << 8) | 'T',  // HARDWARE_MODULE_TAG
    0x0001,                                        // HWVULKAN_MODULE_API_VERSION_0_1
    0x0100,                                        // HARDWARE_HAL_API_VERSION
    "vulkan", "pvrplaced (VK_EXT_map_memory_placed fuer PowerVR)", "bcdec", &methods, nullptr, {}};
