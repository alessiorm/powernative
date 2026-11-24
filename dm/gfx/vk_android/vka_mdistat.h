// DM_VK_MDI_STAT (vka_enc.c includes this inside its file; dm/host/tests/t_mdi_stat.c tests it with stubs): needs E_* command ids, E_N, g_enc_name, vka_frame, VKA_ENV, VLOG
#pragma once
static int is_img(VkDescriptorType t); static int is_texel(VkDescriptorType t);
// What a recorder found its command to change (g_ms_same, set right before its record): binds equal to the last ones change nothing (MS_SAME); an index or vertex
// buffer bound again at another offset of the same VkBuffer (same index type; vertex: the same buffer in each slot) merges through firstIndex/vertexOffset
// (MS_IB_OFF, MS_VB_OFF; vertex offsets in whole strides, not checked); a push of descriptors whose only change is the offset of uniform buffers (same buffer, same
// range) merges with the constants indexed by the draw (MS_UBO_OFF). Runs: consecutive draws of one pass, "as they are" when only offset binds of index/vertex buffers
// stand between them; "same state, only UBO offsets" when uniform buffer offsets and push constants may change too (same pipeline, vertex input, buffers, textures);
// "with any per-draw data" when push descriptors of other buffers or textures may change as well. Each run's draws go to its length's bucket, by pass size.
enum { MS_SAME = 1, MS_IB_OFF = 2, MS_VB_OFF = 4, MS_UBO_OFF = 8, MS_NB = 6, MS_NP = 12, MS_PDN = 64 };
typedef struct { uint32_t w, h; uint64_t passes, draws, hm[MS_NB], ho[MS_NB], hd[MS_NB]; } ms_pass;
typedef struct { uint32_t key; VkDescriptorType t; uint64_t h, off; } ms_pd;   // key: set << 24 | binding << 8 | element
static struct {
    uint64_t mask, frame, n_frames, draws, gap[5], kind[E_N], xk[3]; int every, fl;
    VkBuffer ib, vb[16]; VkDeviceSize ibo, vbo[16]; VkIndexType ibt; VkPipeline pipe; uint64_t vin, sets;
    ms_pd pd[MS_PDN]; int npd;
    uint32_t run_m, run_o, run_d; int cur; ms_pass p[MS_NP];
} MS = {.cur = -1};   // gap: nothing, only push constants, only UBO offsets (and push constants), push descriptors of other resources (and push constants), other
static int g_ms_same;
static uint64_t ms_hash(uint64_t h, const void *p, size_t n) { const uint8_t *b = p; for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull; return h; }
static int ms_bucket(uint32_t n) { return n <= 1 ? 0 : n == 2 ? 1 : n <= 4 ? 2 : n <= 8 ? 3 : n <= 16 ? 4 : 5; }
static void ms_close(void) {   // the open runs end
    if (MS.cur >= 0) {
        ms_pass *q = &MS.p[MS.cur];
        if (MS.run_m) q->hm[ms_bucket(MS.run_m)] += MS.run_m; if (MS.run_o) q->ho[ms_bucket(MS.run_o)] += MS.run_o; if (MS.run_d) q->hd[ms_bucket(MS.run_d)] += MS.run_d;
    }
    MS.run_m = MS.run_o = MS.run_d = 0;
}
static void ms_pass_begin(uint32_t w, uint32_t h) {   // before the record of a pass begin (its mdi_note resets the mask): the binds compare afresh
    if (MS.every <= 0) return;
    ms_close(); MS.ib = VK_NULL_HANDLE; memset(MS.vb, 0, sizeof MS.vb); MS.pipe = VK_NULL_HANDLE; MS.vin = MS.sets = 0; MS.npd = 0;
    int k = 0; while (k < MS_NP - 1 && MS.p[k].w && (MS.p[k].w != w || MS.p[k].h != h)) k++;   // (more sizes than slots: the last holds the rest)
    if (!MS.p[k].w) { MS.p[k].w = w; MS.p[k].h = h; }
    MS.cur = k; MS.p[k].passes++;
}
static int ms_ib(VkBuffer b, VkDeviceSize o, VkIndexType t) {
    int r = b == MS.ib && t == MS.ibt ? (o == MS.ibo ? MS_SAME : MS_IB_OFF) : 0; MS.ib = b; MS.ibo = o; MS.ibt = t; return r;
}
static int ms_vb(uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *o) {
    int same = 1, moved = 0;
    for (uint32_t k = 0; k < n; k++) { uint32_t s = first + k; if (s >= 16) { same = 0; continue; } same &= b[k] == MS.vb[s]; moved |= o[k] != MS.vbo[s]; MS.vb[s] = b[k]; MS.vbo[s] = o[k]; }
    return same ? (moved ? MS_VB_OFF : MS_SAME) : 0;
}
static int ms_pipe(VkPipelineBindPoint bp, VkPipeline p) {
    if (bp != VK_PIPELINE_BIND_POINT_GRAPHICS) return 0;
    int r = p == MS.pipe ? MS_SAME : 0; MS.pipe = p; return r;
}
static int ms_val(uint64_t *last, uint64_t h) { int r = h == *last ? MS_SAME : 0; *last = h; return r; }   // (vertex input, descriptor sets: equal arguments)
static int ms_push(uint32_t set, uint32_t n, const VkWriteDescriptorSet *w) {   // MS_SAME, MS_UBO_OFF or 0 (another buffer or texture, or too many to follow)
    int res = 0, off = 0;
    for (uint32_t k = 0; k < n; k++) for (uint32_t e = 0; e < w[k].descriptorCount; e++) {
        VkDescriptorType t = w[k].descriptorType; uint64_t h, o = 0;
        if (is_img(t)) { const VkDescriptorImageInfo *ii = &w[k].pImageInfo[e]; h = ms_hash(0xcbf29ce484222325ull, ii, sizeof *ii); }
        else if (is_texel(t)) h = (uint64_t)(uintptr_t)w[k].pTexelBufferView[e];
        else { const VkDescriptorBufferInfo *bi = &w[k].pBufferInfo[e]; h = (uint64_t)(uintptr_t)bi->buffer * 31 + bi->range; o = bi->offset; }
        uint32_t key = set << 24 | (w[k].dstBinding & 0xffff) << 8 | ((w[k].dstArrayElement + e) & 0xff);
        int i = 0; while (i < MS.npd && MS.pd[i].key != key) i++;
        if (i == MS.npd) { if (MS.npd == MS_PDN) return 0; MS.npd++; res = 1; }
        else if (MS.pd[i].t != t || MS.pd[i].h != h) res = 1;
        else if (MS.pd[i].off != o) { if (t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) off = 1; else res = 1; }
        MS.pd[i] = (ms_pd){key, t, h, o};
    }
    return res ? 0 : off ? MS_UBO_OFF : MS_SAME;
}
static void ms_line(uint64_t f) {
    uint64_t g = MS.gap[0] + MS.gap[1] + MS.gap[2] + MS.gap[3] + MS.gap[4]; double d = g ? 100.0 / (double)g : 0, nf = (double)MS.n_frames;
    char b[1000]; size_t o = (size_t)snprintf(b, sizeof b, "mdi runs up to frame %llu: %.0f draws a frame; before a draw that follows a draw: nothing %.1f %%, only push constants %.1f %%, "
        "only uniform buffer offsets %.1f %%, push descriptors of other buffers or textures %.1f %%, other %.1f %% (binds equal to the last and offset-only index/vertex binds "
        "count as nothing); other most:", (unsigned long long)f, (double)MS.draws / nf, MS.gap[0] * d, MS.gap[1] * d, MS.gap[2] * d, MS.gap[3] * d, MS.gap[4] * d);
    static const char *const xn[3] = {"IndexBuffer(same buffer, other offset)", "VertexBuffers(same buffers, other offsets)", "PushDescriptorSet(only UBO offsets)"};
    for (int k = 0; k < 8 && o < sizeof b - 60; k++) {   // the kinds that broke the most runs, among the draws after "other"
        int best = -1, bx = -1; uint64_t bn = 0;
        for (int i = 0; i < E_N; i++) if (MS.kind[i] > bn) { bn = MS.kind[i]; best = i; bx = -1; }
        for (int i = 0; i < 3; i++) if (MS.xk[i] > bn) { bn = MS.xk[i]; bx = i; }
        if (!bn) break;
        o += (size_t)snprintf(b + o, sizeof b - o, " %s %.1f %%", bx >= 0 ? xn[bx] : g_enc_name[best] + 5, (double)bn * d);
        if (bx >= 0) MS.xk[bx] = 0; else MS.kind[best] = 0;
    }
    VLOG("%s", b);
    for (int t = 0; t < 4; t++) {   // the four pass sizes with the most draws
        int best = -1; for (int k = 0; k < MS_NP; k++) if (MS.p[k].draws && (best < 0 || MS.p[k].draws > MS.p[best].draws)) best = k;
        if (best < 0) break;
        ms_pass *q = &MS.p[best]; double e = 100.0 / (double)q->draws;
        VLOG("mdi runs in %ux%u passes (%.1f a frame, %.0f draws a frame): share of draws in runs of 1/2/3-4/5-8/9-16/17+: as they are %.1f/%.1f/%.1f/%.1f/%.1f/%.1f %% (2+: %.1f %%); "
             "same state, only UBO offsets %.1f/%.1f/%.1f/%.1f/%.1f/%.1f %% (2+: %.1f %%); with any per-draw data %.1f/%.1f/%.1f/%.1f/%.1f/%.1f %% (2+: %.1f %%)",
             q->w, q->h, (double)q->passes / nf, (double)q->draws / nf,
             q->hm[0] * e, q->hm[1] * e, q->hm[2] * e, q->hm[3] * e, q->hm[4] * e, q->hm[5] * e, (double)(q->draws - q->hm[0]) * e,
             q->ho[0] * e, q->ho[1] * e, q->ho[2] * e, q->ho[3] * e, q->ho[4] * e, q->ho[5] * e, (double)(q->draws - q->ho[0]) * e,
             q->hd[0] * e, q->hd[1] * e, q->hd[2] * e, q->hd[3] * e, q->hd[4] * e, q->hd[5] * e, (double)(q->draws - q->hd[0]) * e);
        q->draws = 0;   // (printed)
    }
    memset(MS.gap, 0, sizeof MS.gap); memset(MS.kind, 0, sizeof MS.kind); memset(MS.xk, 0, sizeof MS.xk); memset(MS.p, 0, sizeof MS.p); MS.draws = 0; MS.n_frames = 0; MS.cur = -1;
}
static void ms_run(uint32_t *run, uint64_t *hist, int joins) {   // a draw joins the open run or starts one
    if (joins) { (*run)++; return; }
    if (MS.cur >= 0 && *run) hist[ms_bucket(*run)] += *run;
    *run = 1;
}
static void mdi_note(uint32_t id) {
    if (id == E_WRAP || id == E_CALL) return;   // (not commands)
    int same = g_ms_same; g_ms_same = -1;
    uint64_t f = vka_frame();
    if (f != MS.frame) {   // a new frame: the switch again, and the lines when due
        MS.frame = f; if (MS.every > 0) MS.n_frames++;   // (the frame that turns it on starts the first window: every frames in each)
        MS.every = (int)VKA_ENV("DM_VK_MDI_STAT", 0);
        if (MS.every > 0 && MS.n_frames >= (uint64_t)MS.every && MS.draws) { ms_close(); ms_line(f); }
        if (MS.every <= 0) { MS.n_frames = 0; MS.draws = 0; MS.cur = -1; }
    }
    if (MS.every <= 0) return;
    if (id == E_vkCmdDraw || id == E_vkCmdDrawIndexed) {
        MS.draws++;
        if (MS.cur >= 0) MS.p[MS.cur].draws++;
        if (MS.mask != ~0ull) {   // a draw came before this one in the pass
            uint64_t pc = 1ull << E_vkCmdPushConstants, pd = 1ull << E_vkCmdPushDescriptorSetKHR, m = MS.mask; int uo = (MS.fl & MS_UBO_OFF) != 0;
            int g = !(m & ~pc) ? (uo ? 2 : m ? 1 : 0) : !(m & ~(pc | pd)) ? 3 : 4;
            MS.gap[g]++;
            if (g == 4) {
                for (int i = 0; i < E_N; i++) if ((m >> i & 1) && i != E_vkCmdPushConstants && i != E_vkCmdPushDescriptorSetKHR) MS.kind[i]++;
                if (MS.fl & MS_IB_OFF) MS.xk[0]++; if (MS.fl & MS_VB_OFF) MS.xk[1]++; if (uo) MS.xk[2]++;
            }
            ms_run(&MS.run_m, MS.cur >= 0 ? MS.p[MS.cur].hm : NULL, g == 0);
            ms_run(&MS.run_o, MS.cur >= 0 ? MS.p[MS.cur].ho : NULL, g <= 2);
            ms_run(&MS.run_d, MS.cur >= 0 ? MS.p[MS.cur].hd : NULL, g <= 3);
        } else { ms_close(); MS.run_m = MS.run_o = MS.run_d = 1; }
        MS.mask = 0; MS.fl = 0;
    } else if (id == E_vkCmdBeginRendering || id == E_vkCmdBeginRenderPass || id == E_vkCmdEndRendering || id == E_vkCmdEndRenderPass) { ms_close(); MS.mask = ~0ull; MS.fl = 0; }   // no draw before in this pass
    else if (MS.mask != ~0ull) {
        if (same > 0) { if (same != MS_SAME) MS.fl |= same; }   // (an equal bind changes nothing)
        else MS.mask |= 1ull << id;
    }
}
_Static_assert(E_N <= 64, "mdi_note: one bit a command kind");
