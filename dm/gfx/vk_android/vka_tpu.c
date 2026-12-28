// agl's NDSR network on the phone's NPU (DM_VK_NDSR=5; made for the Pixel 10's Tensor TPU, any NNAPI accelerator that takes the whole network will do). The network itself is
// the game's: its weights are read from the memory the game binds to the dispatch, turned into plain matrices (vka_tpunet.h) and rounded to int8 on the picture at hand, once
// per network and size, on a thread of their own; until that is done, and whenever the NPU fails, the caller's other upscaler runs. The idea of running this network on an
// NPU is ocarina-native's (gfx_vk_npu.inc, Qualcomm's runtime); the code here is our own.
// In the frame: a compute pass writes the luma into host memory and a word after it, vkCmdWaitEvents holds the GPU, a thread sees the word, runs the network and sets the
// event, a second pass mixes the result into the picture. The event is always set: after an error with an empty result, and by a watchdog when the NPU hangs.
#include "vka.h"
#ifndef __ANDROID__
int vka_tpu_ndsr(uint64_t key, uint64_t weights, VkCommandBuffer cb, VkImageView in, VkImageLayout li, VkImageView out, VkImageLayout lo, int store, uint32_t gx, uint32_t gy, const uint32_t c24[32], const int rc[8], uint32_t iw, uint32_t ih) {
    (void)key; (void)weights; (void)cb; (void)in; (void)li; (void)out; (void)lo; (void)store; (void)gx; (void)gy; (void)c24; (void)rc; (void)iw; (void)ih; return 0; }
#else
#include <android/NeuralNetworks.h>
#include <dlfcn.h>
#include <pthread.h>
#include <time.h>
#include <ndsr/vka_ndsr_npu.h>
#include "vka_tpunet.h"
#define NN_FNS(X) X(ANeuralNetworks_getDeviceCount) X(ANeuralNetworks_getDevice) X(ANeuralNetworksDevice_getName) X(ANeuralNetworksDevice_getType) \
    X(ANeuralNetworksModel_create) X(ANeuralNetworksModel_free) X(ANeuralNetworksModel_finish) X(ANeuralNetworksModel_addOperand) X(ANeuralNetworksModel_setOperandValue) \
    X(ANeuralNetworksModel_setOperandSymmPerChannelQuantParams) X(ANeuralNetworksModel_addOperation) X(ANeuralNetworksModel_identifyInputsAndOutputs) \
    X(ANeuralNetworksModel_getSupportedOperationsForDevices) X(ANeuralNetworksCompilation_createForDevices) X(ANeuralNetworksCompilation_setPreference) \
    X(ANeuralNetworksCompilation_finish) X(ANeuralNetworksCompilation_free) X(ANeuralNetworksExecution_create) X(ANeuralNetworksExecution_setInput) \
    X(ANeuralNetworksExecution_setOutput) X(ANeuralNetworksExecution_burstCompute) X(ANeuralNetworksExecution_free) X(ANeuralNetworksBurst_create) X(ANeuralNetworksBurst_free)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunguarded-availability"
#define NN_DECL(f) __typeof__(&f) f##_;
static struct { NN_FNS(NN_DECL) } nn;
#pragma clang diagnostic pop
#define NN(f) nn.f##_
enum { NSLOT = 6, NMODEL = 8 };
enum { M_FREE, M_BUILD, M_READY, M_BAD };
typedef struct { uint64_t fence; uint32_t seq; int busy; } slot_t;   // busy: its job is not done yet; fence: the submission that uses it
typedef struct {
    const tpn_kind *k; uint32_t gx, gy, W, H, iw, ih; _Atomic int state;   // gx x gy: the dispatch's workgroups; W x H patches
    ANeuralNetworksModel *m; ANeuralNetworksCompilation *c; ANeuralNetworksBurst *b; float so; int zo;
    VkBuffer buf; VkDeviceMemory mem; uint8_t *p; VkDeviceSize in, out, step; slot_t s[NSLOT]; uint16_t w[TPN_WEIGHTS];
} model_t;
static model_t g_m[NMODEL]; static int g_nm;
typedef struct { model_t *m; int slot; uint32_t seq; VkEvent ev; } job_t;
static struct { job_t q[64]; uint32_t in, out; } g_run, g_make;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static VkEvent g_wait_ev; static uint64_t g_wait_t0;   // (g_mu) the event of the network running now, 0: none
static int g_up; static ANeuralNetworksDevice *g_dev; static _Atomic int g_dead;
static VkDescriptorSetLayout g_dsl; static VkPipelineLayout g_pl; static VkSampler g_samp; static VkPipeline g_pin, g_pmix[4];
static uint64_t t_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static uint32_t *seq_word(model_t *m, int s) { return (uint32_t *)(m->p + (VkDeviceSize)s * m->step + m->step - 64); }

// ---------- The model ----------
static uint32_t opnd(model_t *m, uint32_t *n, int type, uint32_t nd, const uint32_t *d, float s, int z, int *bad) {
    ANeuralNetworksOperandType t = {type, nd, d, s, z}; if (NN(ANeuralNetworksModel_addOperand)(m->m, &t)) *bad = 1;
    return (*n)++;
}
static int model_make(model_t *m, const float *patches, int ns) {   // 0: made; else what failed
    tpn_net q; int bad = 0; uint32_t n = 0;
    if (!tpn_load(m->k, m->w, &q)) return 1;
    {   // a table read at the wrong place gives numbers, but not a small correction of the picture
        float a[256], b[256]; double e = 0; int cnt = 0;
        for (int i = 0; i < ns; i += 7, cnt++) { memcpy(a, patches + i * 256, sizeof a);
            for (int s = 0; s < q.stages; s++) { tpn_mul(q.m[s], q.no[s], a, b); for (int j = 0; j < q.no[s]; j++) a[j] = s < q.stages - 1 && b[j] < 0 ? 0 : b[j]; }
            for (int j = 0; j < q.no[q.stages - 1]; j++) e += a[j] * a[j]; }
        e = sqrt(e / cnt / q.no[q.stages - 1]);
        if (!(e < 0.15)) { VRED("NDSR on the NPU: network %016llx: its weights give corrections of %.3f, not a picture's: not used", (unsigned long long)m->k->key, e); tpn_free(&q); return 2; }
    }
    if (!tpn_quant(&q, patches, ns)) { tpn_free(&q); return 3; }
    int8_t *kw[6] = {0}; int32_t *kb[6] = {0}; float *ks[6] = {0};   // kept until the compilation is finished (NNAPI refers to large values)
    if (NN(ANeuralNetworksModel_create)(&m->m)) { tpn_free(&q); return 4; }
    const int T = ANEURALNETWORKS_TENSOR_QUANT8_ASYMM_SIGNED; uint32_t dx[4] = {1, m->ih, m->iw, 1}, x = opnd(m, &n, T, 4, dx, 1 / 255.f, -128, &bad), in = x; float si = 1 / 255.f;
    for (int s = 0; s < q.stages && !bad; s++) {
        uint32_t no = (uint32_t)q.no[s], dw[4] = {no, s ? 1 : 16, s ? 1 : 16, s ? 256 : 1}, dy[4] = {1, m->H, m->W, no};
        kw[s] = malloc((size_t)no * 256); kb[s] = malloc(no * 4); ks[s] = malloc(no * 4); if (!kw[s] || !kb[s] || !ks[s]) { bad = 1; break; }
        for (uint32_t i = 0; i < no; i++) { const float *r = q.m[s] + i * 256; float mx = 1e-9f; for (int j = 0; j < 256; j++) mx = fmaxf(mx, fabsf(r[j]));
            ks[s][i] = mx / 127; for (int j = 0; j < 256; j++) kw[s][i * 256 + (uint32_t)j] = (int8_t)lrintf(r[j] / ks[s][i]); kb[s][i] = (int32_t)lrintf(q.bias[s][i] / (ks[s][i] * si)); }
        uint32_t w = opnd(m, &n, ANEURALNETWORKS_TENSOR_QUANT8_SYMM_PER_CHANNEL, 4, dw, 0, 0, &bad); ANeuralNetworksSymmPerChannelQuantParams pc = {0, no, ks[s]};
        bad |= NN(ANeuralNetworksModel_setOperandSymmPerChannelQuantParams)(m->m, (int32_t)w, &pc) || NN(ANeuralNetworksModel_setOperandValue)(m->m, (int32_t)w, kw[s], (size_t)no * 256);
        uint32_t b = opnd(m, &n, ANEURALNETWORKS_TENSOR_INT32, 1, &no, 0, 0, &bad); bad |= NN(ANeuralNetworksModel_setOperandValue)(m->m, (int32_t)b, kb[s], no * 4) != 0;
        m->so = (q.hi[s] - q.lo[s]) / 255; m->zo = (int)lrintf(-128 - q.lo[s] / m->so);
        uint32_t a[7] = {x, w, b}; int32_t v[4] = {ANEURALNETWORKS_PADDING_VALID, s ? 1 : m->k->st, s ? 1 : m->k->st, s < q.stages - 1 ? ANEURALNETWORKS_FUSED_RELU : ANEURALNETWORKS_FUSED_NONE};
        for (int i = 0; i < 4; i++) { a[3 + i] = opnd(m, &n, ANEURALNETWORKS_INT32, 0, NULL, 0, 0, &bad); bad |= NN(ANeuralNetworksModel_setOperandValue)(m->m, (int32_t)a[3 + i], &v[i], 4) != 0; }
        uint32_t y = opnd(m, &n, T, 4, dy, m->so, m->zo, &bad); bad |= NN(ANeuralNetworksModel_addOperation)(m->m, ANEURALNETWORKS_CONV_2D, 7, a, 1, &y) != 0;
        x = y; si = m->so;
    }
    bool sup[6] = {0}; const ANeuralNetworksDevice *dv = g_dev; int r = 0;
    if (bad || NN(ANeuralNetworksModel_identifyInputsAndOutputs)(m->m, 1, &in, 1, &x) || NN(ANeuralNetworksModel_finish)(m->m)) r = 5;
    if (!r && !NN(ANeuralNetworksModel_getSupportedOperationsForDevices)(m->m, &dv, 1, sup)) for (int s = 0; s < q.stages; s++) if (!sup[s]) r = 6;
    if (!r && NN(ANeuralNetworksCompilation_createForDevices)(m->m, &dv, 1, &m->c)) r = 7;
    if (!r) NN(ANeuralNetworksCompilation_setPreference)(m->c, ANEURALNETWORKS_PREFER_SUSTAINED_SPEED);
    if (!r && (NN(ANeuralNetworksCompilation_finish)(m->c) || NN(ANeuralNetworksBurst_create)(m->c, &m->b))) r = 8;
    for (int s = 0; s < 6; s++) { free(kw[s]); free(kb[s]); free(ks[s]); }
    tpn_free(&q);
    if (r) { if (m->b) NN(ANeuralNetworksBurst_free)(m->b); if (m->c) NN(ANeuralNetworksCompilation_free)(m->c); NN(ANeuralNetworksModel_free)(m->m); m->b = NULL; m->c = NULL; m->m = NULL; }
    return r;
}
static int model_run(model_t *m, int s) {
    ANeuralNetworksExecution *e = NULL; uint8_t *p = m->p + (VkDeviceSize)s * m->step;
    int r = NN(ANeuralNetworksExecution_create)(m->c, &e);
    if (!r) r = NN(ANeuralNetworksExecution_setInput)(e, 0, NULL, p, m->in);
    if (!r) r = NN(ANeuralNetworksExecution_setOutput)(e, 0, NULL, p + m->step - 64 - m->out, m->out);
    if (!r) r = NN(ANeuralNetworksExecution_burstCompute)(e, m->b);
    if (e) NN(ANeuralNetworksExecution_free)(e);
    return r;
}

// ---------- Threads ----------
static int wait_gpu(const job_t *j) {   // the GPU has written the slot's input; 0 = it does not come (a hang, a submission never made)
    const volatile uint32_t *w = seq_word(j->m, j->slot); uint64_t t0 = t_ns(); struct timespec z = {0, 100000};
    while (*w != j->seq) { if (vka_hung() || t_ns() - t0 > 5000000000ull) return 0; nanosleep(&z, NULL); }
    __atomic_thread_fence(__ATOMIC_ACQUIRE); return 1;
}
static void *run_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-npu"); void vka_perf_thread(int nice); vka_perf_thread(-8);
    double sum = 0, top = 0; int cnt = 0, err = 0; uint64_t tl = t_ns();
    for (;;) {
        pthread_mutex_lock(&g_mu); while (g_run.in == g_run.out) pthread_cond_wait(&g_cv, &g_mu); job_t j = g_run.q[g_run.out % 64]; pthread_mutex_unlock(&g_mu);
        int ok = wait_gpu(&j); uint64_t t0 = t_ns();
        pthread_mutex_lock(&g_mu); g_wait_ev = j.ev; g_wait_t0 = ok ? t0 : 0; pthread_cond_broadcast(&g_cv); pthread_mutex_unlock(&g_mu);
        int r = ok && !g_dead ? model_run(j.m, j.slot) : -1;
        double ms = (t_ns() - t0) / 1e6;
        if (r) { memset(j.m->p + (VkDeviceSize)j.slot * j.m->step + j.m->step - 64 - j.m->out, (uint8_t)j.m->zo, j.m->out); err++; }   // the bilinear picture alone
        pthread_mutex_lock(&g_mu);
        if (g_wait_ev) { __atomic_thread_fence(__ATOMIC_SEQ_CST); vk.vkSetEvent(V.dev, j.ev); g_wait_ev = VK_NULL_HANDLE; }   // (else the watchdog did)
        g_wait_t0 = 0; j.m->s[j.slot].busy = 0; g_run.out++; pthread_mutex_unlock(&g_mu);
        if (r && r != -1) { VRED_ONCE("NDSR on the NPU: the network failed (%d)", r); if (err > 8) atomic_store(&g_dead, 1); }
        if (!r) { sum += ms; cnt++; if (ms > top) top = ms; }
        if (t_ns() - tl > 5000000000ull && cnt) { VLOG("NDSR on the NPU: %d runs, %.2f ms on average, %.2f at most, %d without a result", cnt, sum / cnt, top, err); sum = top = 0; cnt = err = 0; tl = t_ns(); }
    }
    return NULL;
}
static void *dog_main(void *a) {   // the GPU must never wait for an NPU that hangs
    (void)a; pthread_setname_np(pthread_self(), "vk-npudog"); struct timespec z = {0, 50000000};
    for (;;) {
        pthread_mutex_lock(&g_mu); while (!g_wait_t0) pthread_cond_wait(&g_cv, &g_mu);
        if (g_wait_ev && t_ns() - g_wait_t0 > 250000000ull) { vk.vkSetEvent(V.dev, g_wait_ev); g_wait_ev = VK_NULL_HANDLE; g_wait_t0 = 0; atomic_store(&g_dead, 1); VRED("NDSR on the NPU: no answer for 250 ms: off for this run"); }
        pthread_mutex_unlock(&g_mu); nanosleep(&z, NULL);
    }
    return NULL;
}
static void *make_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-npumake"); enum { NS = 3000 };
    for (;;) {
        pthread_mutex_lock(&g_mu); while (g_make.in == g_make.out) pthread_cond_wait(&g_cv, &g_mu); job_t j = g_make.q[g_make.out++ % 64]; pthread_mutex_unlock(&g_mu);
        model_t *m = j.m; int r = 20; uint64_t t0 = t_ns(); float *x = malloc((size_t)NS * 1024); uint8_t *pic = malloc(m->in);
        if (x && pic && wait_gpu(&j)) {
            memcpy(pic, m->p, m->in); uint32_t np = m->W * m->H, st = (uint32_t)m->k->st;   // (one copy: the mapping may be uncached)
            for (uint32_t i = 0; i < NS; i++) { uint32_t n = (uint32_t)((uint64_t)i * np / NS), px = n % m->W * st, py = n / m->W * st;
                for (uint32_t k = 0; k < 256; k++) x[i * 256 + k] = (float)(pic[(py + k / 16) * m->iw + px + k % 16] ^ 0x80) / 255; }
            r = model_make(m, x, NS);
        }
        free(x); free(pic);
        if (r) VRED("NDSR on the NPU: network %016llx (%ux%u patches) not made (step %d): the other upscaler stays", (unsigned long long)m->k->key, m->W, m->H, r);
        else VLOG("NDSR on the NPU: network %016llx, input %ux%u, output %ux%u, ready after %.0f ms", (unsigned long long)m->k->key, m->iw, m->ih, m->W * (uint32_t)m->k->blk, m->H * (uint32_t)m->k->blk, (t_ns() - t0) / 1e6);
        pthread_mutex_lock(&g_mu); m->s[0].busy = 0; pthread_mutex_unlock(&g_mu); atomic_store(&m->state, r ? M_BAD : M_READY);
    }
    return NULL;
}

// ---------- The replay's side ----------
static VkPipeline pipe_make(const uint32_t *code, size_t size) {
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code}; VkShaderModule m = VK_NULL_HANDLE; VkPipeline p = VK_NULL_HANDLE;
    if (vk.vkCreateShaderModule(V.dev, &mi, NULL, &m)) return VK_NULL_HANDLE;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}, .layout = g_pl};
    VkResult r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &p); vk.vkDestroyShaderModule(V.dev, m, NULL);
    return r ? VK_NULL_HANDLE : p;
}
static int npu_ready(void) {
    if (g_up) return g_up > 0;
    g_up = -1;
    void *h = dlopen("libneuralnetworks.so", RTLD_NOW);
    if (!h || !V.push_desc || !vk.vkCreateEvent || !vk.vkSetEvent || !vk.vkCmdWaitEvents) { VRED("NDSR on the NPU: no %s", h ? "events or push descriptors" : "NNAPI"); return 0; }
#define NN_LOAD(f) if (!(*(void **)&nn.f##_ = dlsym(h, #f))) { VRED("NDSR on the NPU: no %s", #f); return 0; }
    NN_FNS(NN_LOAD)
    uint32_t nd = 0; const char *name = "none"; NN(ANeuralNetworks_getDeviceCount)(&nd);
    for (uint32_t i = 0; i < nd; i++) { ANeuralNetworksDevice *d = NULL; const char *s = ""; int32_t t = 0; if (NN(ANeuralNetworks_getDevice)(i, &d)) continue;
        NN(ANeuralNetworksDevice_getName)(d, &s); NN(ANeuralNetworksDevice_getType)(d, &t); VLOG("NNAPI device %u: %s, type %d", i, s, t);
        if (t == ANEURALNETWORKS_DEVICE_ACCELERATOR && (!g_dev || !strcmp(s, "google-edgetpu"))) { g_dev = d; name = s; } }
    if (!g_dev) { VRED("NDSR on the NPU: no NNAPI accelerator on this phone"); return 0; }
    VkDescriptorSetLayoutBinding b[3] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                         {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 3, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 128};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    if (vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_dsl) || vk.vkCreatePipelineLayout(V.dev, &pl, NULL, &g_pl) || vk.vkCreateSampler(V.dev, &si, NULL, &g_samp)
        || !(g_pin = pipe_make(vka_ndsr_npu_in, sizeof vka_ndsr_npu_in))) { VRED("NDSR on the NPU: no layouts or input pass"); return 0; }
    pthread_t t;
    if (pthread_create(&t, NULL, dog_main, NULL) || pthread_create(&t, NULL, run_main, NULL) || pthread_create(&t, NULL, make_main, NULL)) { VRED("NDSR on the NPU: no threads"); return 0; }
    VLOG("NDSR on the NPU: device %s", name);
    g_up = 1; return 1;
}
static int model_mem(model_t *m) {
    m->in = ((VkDeviceSize)m->iw * m->ih + 3) & ~(VkDeviceSize)3; m->out = (VkDeviceSize)m->W * m->H * (VkDeviceSize)(m->k->blk * m->k->blk);
    m->out = (m->out + 3) & ~(VkDeviceSize)3; m->step = ((m->in + 255) & ~(VkDeviceSize)255) + ((m->out + 64 + 255) & ~(VkDeviceSize)255);
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = m->step * NSLOT, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT}; VkMemoryRequirements mr; void *p = NULL;
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &m->buf)) return 0;
    vk.vkGetBufferMemoryRequirements(V.dev, m->buf, &mr); const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t t = vka_mem_type(mr.memoryTypeBits, hv | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0); int cached = t != UINT32_MAX; if (!cached) t = vka_mem_type(mr.memoryTypeBits, hv, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &m->mem) || vk.vkBindBufferMemory(V.dev, m->buf, m->mem, 0) || vk.vkMapMemory(V.dev, m->mem, 0, VK_WHOLE_SIZE, 0, &p)) {
        if (m->mem) vk.vkFreeMemory(V.dev, m->mem, NULL);
        vk.vkDestroyBuffer(V.dev, m->buf, NULL); m->mem = VK_NULL_HANDLE; m->buf = VK_NULL_HANDLE; return 0; }
    m->p = p; for (int s = 0; s < NSLOT; s++) *seq_word(m, s) = 0;
    VLOG("NDSR on the NPU: %.1f MiB of %s host memory", mr.size / 1048576.0, cached ? "cached" : "uncached"); return 1;
}
static void mem_bar(VkCommandBuffer cb, VkPipelineStageFlags s0, VkAccessFlags a0, VkPipelineStageFlags s1, VkAccessFlags a1) {
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = a0, .dstAccessMask = a1}; vk.vkCmdPipelineBarrier(cb, s0, s1, 0, 1, &mb, 0, NULL, 0, NULL);
}
static void pass(VkCommandBuffer cb, VkPipeline p, VkImageView in, VkImageLayout li, VkImageView out, VkImageLayout lo, VkBuffer buf, VkDeviceSize off, VkDeviceSize len, const void *pc, uint32_t npc, uint32_t x, uint32_t y) {
    VkDescriptorImageInfo ii[2] = {{g_samp, in, li}, {VK_NULL_HANDLE, out, lo}}; VkDescriptorBufferInfo bi = {buf, off, len};
    VkWriteDescriptorSet w[3] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[0]},
                                 {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi},
                                 {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &ii[1]}};
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p); vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_pl, 0, out ? 3 : 2, w); vka_compute_push_invalidate();
    vk.vkCmdPushConstants(cb, g_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, npc, pc); vk.vkCmdDispatch(cb, x, y, 1);
}
static void ev_free(void *e) { vk.vkDestroyEvent(V.dev, (VkEvent)(uintptr_t)e, NULL); }
// The network's dispatch of gx x gy workgroups done with the NPU: 1. 0: not (this frame): the caller's other upscaler. weights: the address the game binds; c24: its pushed
// constants (words); rc: the input's and the output's rectangles; store: which of ndsr_out.h's stores the output takes; iw x ih: the input texture
int vka_tpu_ndsr(uint64_t key, uint64_t weights, VkCommandBuffer cb, VkImageView in, VkImageLayout li, VkImageView out, VkImageLayout lo, int store, uint32_t gx, uint32_t gy, const uint32_t c24[32], const int rc[8], uint32_t iw, uint32_t ih) {
    const tpn_kind *k = tpn_find(key);
    if (!k || atomic_load(&g_dead) || store < 0 || store > 3 || !gx || !gy || gx > 128 || gy > 128 || !npu_ready()) return 0;
    float f[32]; int32_t w[32]; memcpy(f, c24, sizeof f); memcpy(w, c24, sizeof w);
    if (w[18] < 1 || w[18] > 256 || w[19] < 1 || w[19] > 256 || !(f[20] > 0 && f[20] <= 4) || !(f[21] > 0 && f[21] <= 4) || w[24] < 1 || w[25] < 1
        || (uint32_t)w[24] > gx * (uint32_t)w[18] || (uint32_t)w[25] > gy * (uint32_t)w[19] || (uint32_t)w[24] + (uint32_t)rc[4] > 4096) {
        VRED_ONCE("NDSR on the NPU: network %016llx: constants not understood (tile %dx%d, map %g %g, output %dx%d, %ux%u groups)", (unsigned long long)key, w[18], w[19], f[20], f[21], w[24], w[25], gx, gy); return 0; }
    model_t *m = NULL; for (int i = 0; i < g_nm; i++) if (g_m[i].k == k && g_m[i].gx == gx && g_m[i].gy == gy) m = &g_m[i];
    int fresh = !m, s = -1;
    if (fresh) {
        if (g_nm == NMODEL) { VRED_ONCE("NDSR on the NPU: more than %d networks and sizes: the rest take the other upscaler", NMODEL); return 0; }
        m = &g_m[g_nm]; memset(m, 0, sizeof *m); m->k = k; m->gx = gx; m->gy = gy; m->W = gx * (uint32_t)(k->gx / k->blk); m->H = gy * (uint32_t)(k->gy / k->blk);
        m->iw = 16 + (m->W - 1) * (uint32_t)k->st; m->ih = 16 + (m->H - 1) * (uint32_t)k->st; g_nm++; atomic_store(&m->state, M_BAD);
        size_t wn = (size_t)k->stages * 2048;
        if (vka_addr(weights, wn, NULL, NULL, NULL)) memcpy(m->w, (const void *)(uintptr_t)weights, wn);
        else if (plat_mem_read(weights, m->w, wn)) { VRED("NDSR on the NPU: the weights at %#llx cannot be read", (unsigned long long)weights); return 0; }
        if (!model_mem(m)) { VRED("NDSR on the NPU: no memory for %ux%u patches", m->W, m->H); return 0; }
        s = 0; atomic_store(&m->state, M_BUILD);
    } else {
        if (atomic_load(&m->state) != M_READY) return 0;
        if (!g_pmix[store]) {
            static const struct { const uint32_t *c; size_t n; } mod[4] = {{vka_ndsr_npu_mix, sizeof vka_ndsr_npu_mix}, {vka_ndsr_npu_mix_packed, sizeof vka_ndsr_npu_mix_packed},
                                                                          {vka_ndsr_npu_mix_rgba8, sizeof vka_ndsr_npu_mix_rgba8}, {vka_ndsr_npu_mix_rgb10, sizeof vka_ndsr_npu_mix_rgb10}};
            if (!(g_pmix[store] = pipe_make(mod[store].c, mod[store].n))) { VRED("NDSR on the NPU: no output pass"); atomic_store(&g_dead, 1); return 0; }
        }
        uint64_t done = vka_done(); pthread_mutex_lock(&g_mu); for (int i = 0; i < NSLOT && s < 0; i++) if (!m->s[i].busy && m->s[i].fence <= done) s = i; pthread_mutex_unlock(&g_mu);
        if (s < 0) { VRED_ONCE("NDSR on the NPU: all %d buffers in flight: the other upscaler for a frame", NSLOT); return 0; }
    }
    VkEvent ev = VK_NULL_HANDLE; VkEventCreateInfo ei = {VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    if (!fresh && vk.vkCreateEvent(V.dev, &ei, NULL, &ev)) return 0;
    static uint32_t seq; if (!++seq) seq = 1;
    VkDeviceSize base = (VkDeviceSize)s * m->step, oo = base + m->step - 64 - m->out;
    struct { int32_t rect[4], org[2]; uint32_t width, count, row; } pi = {{rc[0], rc[1], rc[2], rc[3]}, {k->off, k->off}, m->iw, (uint32_t)m->in, 0};
    uint32_t words = (uint32_t)m->in / 4, wx = 64; pi.row = wx * 64;
    vka_barrier(cb);
    pass(cb, g_pin, in, li, VK_NULL_HANDLE, 0, m->buf, base, m->in, &pi, sizeof pi, wx, (words + pi.row - 1) / pi.row);
    mem_bar(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    vk.vkCmdFillBuffer(cb, m->buf, base + m->step - 64, 4, seq);
    mem_bar(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    job_t j = {m, s, seq, ev};
    pthread_mutex_lock(&g_mu); m->s[s].busy = 1; m->s[s].fence = vka_exec_cur_fence(); if (fresh) g_make.q[g_make.in++ % 64] = j; else g_run.q[g_run.in++ % 64] = j;
    pthread_cond_broadcast(&g_cv); pthread_mutex_unlock(&g_mu);
    if (fresh) { vka_barrier(cb); return 0; }
    vka_after(vka_exec_cur_fence(), ev_free, (void *)(uintptr_t)ev);
    VkMemoryBarrier hb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT};
    vk.vkCmdWaitEvents(cb, 1, &ev, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 1, &hb, 0, NULL, 0, NULL);
    struct { float uv[4], map[4]; int32_t size[2], off[2], tile[2], net[2], blk, width; float scale, sharp; int32_t zero; } po = {
        {(float)rc[2] / (float)w[24] / (float)iw, (float)rc[3] / (float)w[25] / (float)ih, (float)rc[0] / (float)iw, (float)rc[1] / (float)ih}, {f[20], f[21], f[22], f[23]},
        {w[24], w[25]}, {rc[4], rc[5]}, {w[18], w[19]}, {k->gx, k->gy}, k->blk, (int32_t)m->W, m->so, f[28], m->zo};
    pass(cb, g_pmix[store], in, li, out, lo, m->buf, oo, m->out, &po, sizeof po, ((uint32_t)w[24] + 7) / 8, ((uint32_t)w[25] + 7) / 8);
    vka_barrier(cb);
    return 1;
}
#endif
