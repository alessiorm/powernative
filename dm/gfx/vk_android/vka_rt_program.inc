// Companion to vk_rt_pack.py. The catalog is immutable once loaded.
// Only the replay thread creates pipelines. Program initialization snapshots
// module ownership while the SDK's control sections are still valid.
typedef struct {
    nvn_rt_identity identity;
    uint32_t id, kind, slots;
    uint64_t membership;
} rt_module;
typedef struct { uint32_t count, bytes, image, core, desc, local, bias, words; } rt_header;
_Static_assert(sizeof(rt_module) == 64 && sizeof(rt_header) == 32, "VRT1 record layout");
typedef struct {
    rt_header h;
    rt_module *modules;
    long code_offset;
    VkPipeline pipeline;
    int tried;
} rt_library;
typedef struct rt_program {
    struct rt_program *next;
    rt_library *lib;
    uint64_t tag, mask;
    unsigned slot, count;
    uint32_t handles[64];
} rt_program;
static pthread_once_t catalog_once = PTHREAD_ONCE_INIT;
// Only the replay thread reads code, once per compiled variant. Keep the
// opened file so replacing the library cannot mix two generations.
static FILE *catalog;
static rt_library *libraries;
static unsigned library_count;
static _Atomic(rt_program *) programs;
static VkDescriptorSetLayout rt_set;
static VkPipelineLayout rt_layout;

static void read_catalog(void) {
    const char *path = getenv("DM_VK_RT_LIBRARY");
    if (!path || !*path) return;
    FILE *f = fopen(path, "rb");
    if (!f) { VRED("[rt] cannot open DM_VK_RT_LIBRARY"); return; }
    if (fseek(f, 0, SEEK_END)) goto bad;
    long end = ftell(f);
    if (end < 8 || fseek(f, 0, SEEK_SET)) goto bad;
    uint32_t header[2];
    if (fread(header, sizeof header, 1, f) != 1 || memcmp(header, "VRT1", 4) || !header[1] || header[1] > 128) goto bad;
    libraries = calloc(header[1], sizeof *libraries);
    if (!libraries) goto bad;
    for (unsigned i = 0; i < header[1]; i++) {
        rt_library *l = libraries+i;
        rt_header *h = &l->h;
        if (fread(h, sizeof *h, 1, f) != 1 || !h->count || h->count > 64 || h->bytes < 20 ||
            h->bytes > (64u<<20) || h->bytes % 4 || h->core > 65536-320 || h->desc > 65536-0x1430 ||
            h->image >= 8 || h->words != 28) goto bad;
        l->modules = calloc(h->count, sizeof(rt_module));
        if (!l->modules || fread(l->modules, sizeof(rt_module), h->count, f) != h->count) goto bad;
        l->code_offset = ftell(f);
        uint32_t magic;
        if (l->code_offset < 0 || end - l->code_offset < (long)h->bytes ||
            fread(&magic, sizeof magic, 1, f) != 1 || magic != 0x07230203 ||
            fseek(f, l->code_offset + h->bytes, SEEK_SET)) goto bad;
    }
    catalog = f;
    library_count = header[1];
    VLOG("[rt] loaded %u linked programs", library_count);
    return;
bad:
    if (libraries) {
        for (unsigned i = 0; i < header[1]; i++) free(libraries[i].modules);
        free(libraries); libraries = NULL;
    }
    VRED("[rt] invalid VRT1 library");
    fclose(f);
}

int vka_rt_register(uint64_t tag, int count, const nvn_rt_identity *ids) {
    pthread_once(&catalog_once, read_catalog);
    if (count < 1 || count > 64) return 0;
    for (unsigned i = 0; i < library_count; i++) {
        rt_library *lib = libraries+i;
        if ((unsigned)count != lib->h.count) continue;
        uint64_t matched = 0;
        rt_program recipe = {.lib = lib, .tag = tag, .count = count};
        uint32_t slots = 0;
        int j = 0;
        for (; j < count; ++j) {
            unsigned k = 0;
            while (k < lib->h.count && memcmp(ids+j, &lib->modules[k].identity, sizeof *ids)) ++k;
            if (k == lib->h.count || (matched & (1ull << k))) break;
            matched |= 1ull << k;
            const rt_module *m = lib->modules+k;
            slots |= m->slots;
            recipe.handles[j] = m->id | (m->kind << 16);
            recipe.mask |= m->membership;
        }
        if (j != count || !slots || (slots & (slots-1))) continue;
        recipe.slot = __builtin_ctz(slots);
        rt_program *p = malloc(sizeof *p);
        if (!p) return 0;
        *p = recipe;
        p->next = atomic_load(&programs);
        while (!atomic_compare_exchange_weak(&programs, &p->next, p)) {}
        VLOG("[rt] matched %d modules to library %u, AS slot %u", count, i, p->slot);
        return 1;
    }
    return 0;
}

static rt_program *find_program(uint64_t tag) {
    for (rt_program *p = atomic_load(&programs); p; p = p->next) if (p->tag == tag) return p;
    return NULL;
}
int vka_rt_group(uint64_t tag, int index, uint32_t *word) {
    rt_program *p = find_program(tag);
    if (!p || (unsigned)index >= p->count) return 0;
    *word = p->handles[index];
    return 1;
}

static VkDescriptorType rt_type(unsigned b) {
    if (b == 1) return VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    if (b >= 9) return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    if (b == 3 || b == 4 || b == 7 || b == 8) return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
}
static int rt_pipeline(rt_library *lib) {
    if (lib->tried) return !!lib->pipeline;
    lib->tried = 1;
    if (!V.push_desc || !vka_bindless_layout() || !V.rt_store || V.ub_range < 65536) return 0;
    if (!rt_set) {
        VkDescriptorSetLayoutBinding bindings[12];
        for (unsigned i = 0; i < 12; i++)
            bindings[i] = (VkDescriptorSetLayoutBinding){i, rt_type(i), 1, VK_SHADER_STAGE_COMPUTE_BIT};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 12, .pBindings = bindings};
        if (vk.vkCreateDescriptorSetLayout(V.dev, &li, NULL, &rt_set)) return 0;
    }
    if (!rt_layout) {
        VkDescriptorSetLayout sets[] = {rt_set, vka_bindless_layout(), vka_pfb_layout()};
        VkPipelineLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = sets[2] ? 3 : 2, .pSetLayouts = sets};
        if (vk.vkCreatePipelineLayout(V.dev, &ci, NULL, &rt_layout)) return 0;
    }
    VLOG("[rt] compiling %u bytes of linked compute code", lib->h.bytes);
    uint32_t *code = malloc(lib->h.bytes);
    if (!code) return 0;
    int ok = !fseek(catalog, lib->code_offset, SEEK_SET) && fread(code, lib->h.bytes, 1, catalog) == 1 &&
             kernel(&lib->pipeline, &rt_layout, rt_set, 0, code, lib->h.bytes);
    free(code);
    return ok;
}

static unsigned rt_bits(unsigned n) { return n <= 1 ? 0 : 32 - __builtin_clz(n-1); }
static void put32(uint8_t *p, size_t i, uint32_t v) { memcpy(p+i, &v, 4); }
static void put64(uint8_t *p, size_t i, uint64_t v) { memcpy(p+i, &v, 8); }
static void fill_bank(uint8_t *buf, const rt_header *h, const p_rt_dispatch *dp, const vka_dstate *state) {
    uint8_t *core = buf+h->core, *desc = buf+h->desc, *handles = desc+0x430;
    const vka_rt_state *s = &state->rt;
    unsigned xb = rt_bits(dp->width), zb = rt_bits(dp->depth);
    put32(core, 0x20, dp->width); put32(core, 0x24, dp->height); put32(core, 0x28, dp->depth);
    put32(core, 0x2c, h->local); put32(core, 0x34, 1u<<16);
    put64(core, 0x38, dp->raygen); put64(core, 0x40, dp->miss.address); put64(core, 0x48, dp->hit.address); put64(core, 0x50, dp->callable.address);
    put32(core, 0x60, dp->miss.stride); put32(core, 0x64, dp->hit.stride); put32(core, 0x68, dp->callable.stride);
    put32(core, 0x70, (1u<<xb)-1); put32(core, 0x74, xb+zb); put32(core, 0x78, xb); put32(core, 0x7c, (1u<<zb)-1);
    put32(core, 0xb0, dp->hit.size ? dp->hit.size : UINT32_MAX);
    put32(core, 0xb4, dp->miss.size ? dp->miss.size : UINT32_MAX);
    put32(core, 0xb8, dp->callable.size ? dp->callable.size : UINT32_MAX);
    for (unsigned i = 0; i < 16; ++i) {
        put64(desc, 0x210 + 16*i, s->uniform[i][0]); put32(desc, 0x218 + 16*i, s->uniform[i][1]);
        put64(desc, 0x310 + 16*i, s->storage[i][0]); put32(desc, 0x318 + 16*i, s->storage[i][1]);
    }
    for (unsigned i = 0; i < 8; ++i) put32(handles, 4*i, i);
    memcpy(handles+0x20, s->tex, 32*8);
    memcpy(handles+0x120, s->img, 8*8);
    memcpy(handles+0x168, s->tex+NVN_SEPTEX_SLOT0, 128*8);
    memcpy(handles+0x568, s->samp, 32*8);
    memcpy(handles+0x668, s->scene, 32*8);
    memcpy(desc+0xb98, state->b.push[1], sizeof state->b.push[1]);
}

static int valid_table(const nvn_rt_table *t) {
    if (!t->size) return !t->address && !t->stride;
    VkBuffer b; VkDeviceSize offset;
    return t->size <= UINT32_MAX && t->stride >= 16 && t->stride <= t->size &&
        t->address && vka_gpu_addr(t->address, t->size, &b, &offset);
}

static void dispatch_rays(VkCommandBuffer cb, vka_dstate *state, const p_rt_dispatch *dp) {
    rt_program *p = find_program(state->rt.program);
    if (!p) { VRED_ONCE("[rt] no linked program bound for DispatchRays"); return; }
    rt_library *l = p->lib;
    accel *scene = lookup(state->rt.scene[p->slot]);
    if (!scene || !scene->count) { VRED_ONCE("[rt] missing top-level AS at dispatch"); return; }
    VkBuffer rg; VkDeviceSize offset;
    if (!dp->width || !dp->height || !dp->depth || dp->width > 65535*8 || dp->height > 65535*4 || dp->depth > 65535 ||
        rt_bits(dp->width)+rt_bits(dp->height)+rt_bits(dp->depth) > 32 ||
        !vka_gpu_addr(dp->raygen, 16, &rg, &offset) || !valid_table(&dp->hit) ||
        !valid_table(&dp->miss) || !valid_table(&dp->callable)) {
        VRED_ONCE("[rt] invalid direct launch or shader tables"); return;
    }
    unsigned slot = l->h.image;
    int tid = (state->rt.img[slot] & 0xfffff) + state->b.tex_base;
    vka_img *image = vka_tex_id_img(tid, cb);
    if (!image || image->f.kind > 2) { VRED_ONCE("[rt] missing output image %d at slot %u", tid, slot); return; }
    unsigned cls = image->f.kind == 1 ? 2 : image->f.kind == 2 ? 1 : 0;
    if (!rt_pipeline(l)) { VRED_ONCE("[rt] pipeline unavailable (push %d stores %d pool %d)", V.push_desc, V.rt_store, !!vka_bindless_layout()); return; }
    VkDescriptorSet sets[] = {vka_bindless_set(), vka_pfb_set()};
    if (!sets[0]) { VRED_ONCE("[rt] no bindless pool"); return; }
    vka_tex_pfb_draw();
    VkDescriptorImageInfo views[3] = {0};
    for (unsigned i = 0; i < 3; i++) {
        unsigned dim = 1 | (i == 1 ? DMSH_VK_DIM_SINT : i == 2 ? DMSH_VK_DIM_UINT : 0);
        views[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        if (i == cls) views[i].imageView = vka_tex_id_view(tid, cb, dim, 1, &views[i].imageLayout);
        else if (!V.null_desc) views[i].imageView = placeholder(dim, 1);
        if (!views[i].imageView && (i == cls || !V.null_desc)) { VRED_ONCE("[rt] missing storage view for image %d", tid); return; }
    }
    vka_span s;
    if (!vka_scratch(4*65536, V.ub_align > V.sb_align ? V.ub_align : V.sb_align, &s)) { VRED_ONCE("[rt] constant allocation failed"); return; }
    memset(s.ptr, 0, 4*65536);
    uint8_t *params = s.ptr + 65536;
    put64(params, 0, p->tag); put64(params, 8, scene->guest); put32(params, 24, scene->count);
    put64(params, 32, dp->miss.size); put64(params, 40, dp->hit.size); put64(params, 48, dp->callable.size);
    for (unsigned i = 0; i < 8; i++) put32(params, 64+i*4, i == slot ? cls : 3);
    put64(params, 96, p->mask);
    fill_bank(s.ptr + 2*65536, &l->h, dp, state);
    put32(s.ptr+3*65536, 0x28, l->h.bias + l->h.local);
    VkDescriptorBufferInfo buffers[9] = {
        [0] = {s.buf, s.off, 65536}, [2] = {s.buf, s.off+65536, 112},
        [3] = {s.buf, s.off+65536+4096, 16}, [4] = {scene->buf, scene->sbt_offset, 4ull*scene->count},
        [5] = {s.buf, s.off+2*65536, 65536}, [6] = {s.buf, s.off+3*65536, 65536}};
    if (!vka_rt_memory(buffers+7, buffers+8)) { VRED_ONCE("[rt] global memory table unavailable"); return; }
    VkWriteDescriptorSetAccelerationStructureKHR as = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
        .accelerationStructureCount = 1, .pAccelerationStructures = &scene->handle};
    VkWriteDescriptorSet writes[12];
    for (int i = 0; i < 12; i++) {
        writes[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = i,
            .descriptorCount = 1, .descriptorType = rt_type(i)};
        if (i == 1) writes[i].pNext = &as;
        else if (i >= 9) writes[i].pImageInfo = &views[i-9];
        else writes[i].pBufferInfo = &buffers[i];
    }
    barrier(cb);
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, l->pipeline);
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, rt_layout, 0, 12, writes);
    vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, rt_layout, 1, sets[1] ? 2 : 1, sets, 0, NULL);
    vk.vkCmdDispatch(cb, (dp->width+7)/8, (dp->height+3)/4, dp->depth);
    barrier(cb);
    vka_compute_push_invalidate();
    // A failed submission can still run its CPU effects. Only the GPU can mark
    // the word after the four fault words once dispatch has finished.
    vk.vkCmdFillBuffer(cb, s.buf, buffers[3].offset + 16, 4, 1);
    VkMemoryBarrier read = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &read, 0, NULL, 0, NULL);
    vka_rt_report((void *)(params + 4096), p->tag);
    vka_img_written(image);
    static int first;
    if (!first++) VLOG("[rt] direct dispatch %ux%ux%u, %u instances, storage image %d", dp->width, dp->height, dp->depth, scene->count, tid);
}
