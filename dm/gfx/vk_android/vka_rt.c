// NVN2 acceleration structures. Replay thread only. Guest addresses name objects,
// never Vulkan device addresses. Stage geometry on the queue: it may be GPU-written.
#include "vka.h"
#include "../nvn/nvn_accel.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static const uint32_t convert_words[] =
#include "rt_instances_words.h"
;
static const uint32_t probe_words[] =
#include "rt_probe_words.h"
;

typedef struct accel {
    struct accel *next;
    uint64_t guest, size, fence, sbt_offset;
    uint32_t count;
    VkAccelerationStructureTypeKHR type;
    VkAccelerationStructureKHR handle;
    VkDeviceAddress address;
    VkBuffer buf;
    VkDeviceMemory mem;
    int compactable, inactive;
} accel;
int vka_rt_enabled(void) { return V.ray_query; }

static accel *objects, *retired;
static VkPipeline convert, probe;
static VkPipelineLayout convert_layout, probe_layout;
static VkDescriptorSetLayout probe_set;
static vka_span sbt_stage;
static uint64_t probe_fence;
static uint32_t *probe_values;
static VkBuffer probe_buf;
static VkDeviceMemory probe_mem;

static void barrier(VkCommandBuffer cb) {
    VkMemoryBarrier m = {VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &m, 0, NULL, 0, NULL);
}

static accel *lookup(uint64_t guest) {
    for (accel *a = objects; a; a = a->next) if (a->guest == guest) return a;
    return NULL;
}

static void release(accel *a) {
    if (a->handle) vk.vkDestroyAccelerationStructureKHR(V.dev, a->handle, NULL);
    if (a->buf) vk.vkDestroyBuffer(V.dev, a->buf, NULL);
    if (a->mem) vk.vkFreeMemory(V.dev, a->mem, NULL);
    free(a);
}

void vka_rt_retire(uint64_t fence) {
    if ((!probe_values && !retired) || vka_hung()) return;
    uint64_t done = vka_done();
    if (probe_values) {
        if (!probe_fence) probe_fence = fence;
        if (probe_fence <= done) {
            if (probe_values[0] != 1024) VRED("[rt] incomplete scene probe (%u of 1024 rays)", probe_values[0]);
            else VLOG("[rt] scene probe completed %u rays, %u triangle hits", probe_values[0], probe_values[1]);
            vk.vkUnmapMemory(V.dev, probe_mem);
            vk.vkDestroyBuffer(V.dev, probe_buf, NULL);
            vk.vkFreeMemory(V.dev, probe_mem, NULL);
            probe_values = NULL;
        }
    }
    for (accel **p = &retired; *p;) {
        accel *a = *p;
        if (!a->fence) a->fence = fence;
        if (a->fence <= done) { *p = a->next; release(a); }
        else p = &a->next;
    }
}

static accel *storage(uint64_t guest, VkAccelerationStructureTypeKHR type, uint64_t size, uint32_t count) {
    if (!guest || !size) return NULL;
    accel **slot = &objects;
    while (*slot && (*slot)->guest != guest) slot = &(*slot)->next;
    accel *old = *slot;
    if (old && old->type == type && old->size >= size && old->count == count) return old;
    accel *a = calloc(1, sizeof *a);
    if (!a) return NULL;
    a->guest = guest; a->type = type; a->size = size;
    a->count = count;
    a->sbt_offset = (size + V.sb_align - 1) & ~(V.sb_align - 1);
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = a->sbt_offset + 4ull * count,
        .usage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &a->buf)) goto fail;
    VkMemoryRequirements mr;
    vk.vkGetBufferMemoryRequirements(V.dev, a->buf, &mr);
    VkMemoryAllocateFlagsInfo flags = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &flags, .allocationSize = mr.size,
        .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (ai.memoryTypeIndex == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &a->mem) ||
        vk.vkBindBufferMemory(V.dev, a->buf, a->mem, 0)) goto fail;
    VkAccelerationStructureCreateInfoKHR ci = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
        .buffer = a->buf, .size = size, .type = type};
    if (vk.vkCreateAccelerationStructureKHR(V.dev, &ci, NULL, &a->handle)) goto fail;
    VkAccelerationStructureDeviceAddressInfoKHR di = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, .accelerationStructure = a->handle};
    a->address = vk.vkGetAccelerationStructureDeviceAddressKHR(V.dev, &di);
    if (!a->address) goto fail;
    if (old) { a->next = old->next; old->next = retired; retired = old; }
    *slot = a;
    return a;
fail:
    release(a);
    return NULL;
}

static VkDeviceAddress scratch(uint64_t n, unsigned alignment, vka_span *span) {
    if (!n || !vka_scratch(n, alignment, span)) return 0;
    VkBufferDeviceAddressInfo di = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = span->buf};
    VkDeviceAddress base = vk.vkGetBufferDeviceAddress(V.dev, &di);
    if (!base || (base + span->off) % alignment) return 0;
    return base + span->off;
}

static VkDeviceAddress stage(VkCommandBuffer cb, uint64_t addr, uint64_t bytes) {
    VkBuffer buf; VkDeviceSize off; vka_span s;
    if (!addr || !bytes || !vka_gpu_addr(addr, bytes, &buf, &off)) return 0;
    VkDeviceAddress out = scratch(bytes, 16, &s);
    if (out) vk.vkCmdCopyBuffer(cb, buf, s.buf, 1, &(VkBufferCopy){off, s.off, bytes});
    return out;
}

static int kernel(VkPipeline *pipeline, VkPipelineLayout *layout, VkDescriptorSetLayout set,
                  uint32_t push, const uint32_t *words, size_t bytes) {
    VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = !!set, .pSetLayouts = &set,
        .pushConstantRangeCount = !!push, .pPushConstantRanges = &range};
    if (!*layout && vk.vkCreatePipelineLayout(V.dev, &li, NULL, layout)) return 0;
    VkShaderModuleCreateInfo si = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = bytes, .pCode = words};
    VkShaderModule sm;
    if (vk.vkCreateShaderModule(V.dev, &si, NULL, &sm)) return 0;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = *layout,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main"}};
    VkResult r = vka_rt_compile(&ci, pipeline);
    vk.vkDestroyShaderModule(V.dev, sm, NULL);
    return r == VK_SUCCESS;
}

typedef struct { uint64_t guest, device; } mapping;
static int compare(const void *x, const void *y) {
    uint64_t a = ((const mapping *)x)->guest, b = ((const mapping *)y)->guest;
    return (a > b) - (a < b);
}

static int has_blas(void) {
    for (accel *a = objects; a; a = a->next)
        if (!a->inactive && a->type == VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR) return 1;
    return 0;
}

static VkDeviceAddress instances(VkCommandBuffer cb, uint64_t addr, uint32_t count) {
    struct { uint64_t src, dst, map, offsets; uint32_t count, entries; uint64_t fallback; } args = {.count = count};
    if (!convert && !kernel(&convert, &convert_layout, VK_NULL_HANDLE, sizeof args, convert_words, sizeof convert_words)) return 0;
    for (accel *a = objects; a; a = a->next) if (a->type == VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR) {
        args.entries++;
        if (!a->inactive) args.fallback = a->address;
    }
    if (!args.entries || !count || count > 65535 * 64) return 0;
    vka_span s;
    if (!args.fallback) {
        // Empty scene. Keep a valid input address and zero shader offsets.
        args.offsets = scratch(4ull * count, 16, &sbt_stage);
        if (!args.offsets) return 0;
        memset(sbt_stage.ptr, 0, 4ull * count);
        return args.offsets;
    }
    args.src = stage(cb, addr, 64ull * count);
    args.dst = scratch(64ull * count, 16, &s);
    args.map = scratch(sizeof(mapping) * args.entries, 16, &s);
    args.offsets = scratch(4ull * count, 16, &sbt_stage);
    if (!args.src || !args.dst || !args.map || !args.offsets) return 0;
    mapping *map = (void *)s.ptr;
    unsigned i = 0;
    for (accel *a = objects; a; a = a->next)
        if (a->type == VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR) map[i++] = (mapping){a->guest, a->inactive ? 0 : a->address};
    qsort(map, i, sizeof *map, compare);
    barrier(cb);
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, convert);
    vk.vkCmdPushConstants(cb, convert_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof args, &args);
    vk.vkCmdDispatch(cb, (count + 63) / 64, 1, 1);
    vka_compute_push_invalidate();
    return args.dst;
}

static int geometry(VkCommandBuffer cb, const nvn_as_geometry *g, VkAccelerationStructureGeometryKHR *out, uint32_t *n) {
    out->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    if (g->type == 3) {
        out->geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        *n = g->instances.count;
        out->geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        out->geometry.instances.data.deviceAddress = instances(cb, g->instances.address, *n);
        return !!out->geometry.instances.data.deviceAddress;
    }
    if (g->type == 2) {
        if (g->aabbs.stride < 24 || g->aabbs.stride % 8 || g->aabbs.flags & ~3u) return 0;
        out->flags = g->aabbs.flags;
        out->geometryType = VK_GEOMETRY_TYPE_AABBS_KHR;
        *n = g->aabbs.count;
        VkAccelerationStructureGeometryAabbsDataKHR *box = &out->geometry.aabbs;
        box->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR;
        box->stride = g->aabbs.stride;
        box->data.deviceAddress = stage(cb, g->aabbs.boxes, *n ? (*n - 1ull) * box->stride + 24 : 0);
        return !!box->data.deviceAddress;
    }
    if (g->type != 1) return 0;
    const __typeof__(g->triangles) *t = &g->triangles;
    if (!t->vertex_count || t->primitive_offset || t->transform || (t->flags & ~3u)) return 0;
    out->flags = t->flags;
    out->geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    VkAccelerationStructureGeometryTrianglesDataKHR *tr = &out->geometry.triangles;
    tr->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    unsigned width;
    switch (t->vertex_format) {
    case NVN_FORMAT_RGB32F: case NVN_FORMAT_RGBX32F: tr->vertexFormat = VK_FORMAT_R32G32B32_SFLOAT; width = 12; break;
    case NVN_FORMAT_RG32F: tr->vertexFormat = VK_FORMAT_R32G32_SFLOAT; width = 8; break;
    case NVN_FORMAT_RG16F: tr->vertexFormat = VK_FORMAT_R16G16_SFLOAT; width = 4; break;
    case NVN_FORMAT_RGB16F: tr->vertexFormat = VK_FORMAT_R16G16B16_SFLOAT; width = 6; break;
    default: return 0;
    }
    VkFormatProperties props;
    vk.vkGetPhysicalDeviceFormatProperties(V.pd, tr->vertexFormat, &props);
    if (!(props.bufferFeatures & VK_FORMAT_FEATURE_ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR)) return 0;
    tr->vertexStride = t->vertex_stride;
    if (tr->vertexStride < width || tr->vertexStride % (width >= 8 ? 4 : 2)) return 0;
    tr->maxVertex = t->vertex_count - 1;
    tr->vertexData.deviceAddress = stage(cb, t->vertices, tr->maxVertex * tr->vertexStride + width);
    if (!tr->vertexData.deviceAddress) return 0;
    if (t->index_count) {
        if (t->index_type != 1 && t->index_type != 2) return 0;
        tr->indexType = t->index_type == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
        tr->indexData.deviceAddress = stage(cb, t->indices, (uint64_t)t->index_count << t->index_type);
        if (!tr->indexData.deviceAddress) return 0;
        *n = t->index_count / 3;
    } else {
        tr->indexType = VK_INDEX_TYPE_NONE_KHR;
        *n = t->vertex_count / 3;
    }
    return *n != 0;
}

// A fresh build also implements an NVN update: its input arrays describe the
// complete new geometry. No refit across incompatible topology or formats.
static int build(VkCommandBuffer cb, const nvn_as_build *b, size_t bytes) {
    if (bytes < sizeof *b || !b->count || b->count > (bytes - sizeof *b) / sizeof(nvn_as_geometry)) return 0;
    const nvn_as_geometry *g = (const void *)(b+1);
    int top = g->type == 3;
    if (top && b->count != 1) return 0;
    VkAccelerationStructureGeometryKHR *geos = calloc(b->count, sizeof *geos);
    VkAccelerationStructureBuildRangeInfoKHR *ranges = calloc(b->count, sizeof *ranges);
    uint32_t *counts = calloc(b->count, sizeof *counts);
    int ok = 0;
    if (!geos || !ranges || !counts) goto end;
    barrier(cb);
    for (unsigned i = 0; i < b->count; i++) {
        if (g[i].type != g->type || !geometry(cb, g+i, geos+i, counts+i)) goto end;
        // Preserve the geometry index, allocation and downstream instance
        // references. An unavailable vertex producer supplies no primitives.
        if (g[i].type == 1 && vka_rt_missing_vertices(g[i].triangles.vertices, g[i].triangles.vertex_count)) {
            static int logged;
            if (!logged++) VLOG("[rt] empty geometry until its vertex shader writes the positions");
        } else ranges[i].primitiveCount = top && !has_blas() ? 0 : counts[i];
    }
    VkAccelerationStructureBuildGeometryInfoKHR info = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
        .type = top ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
        .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR, .geometryCount = b->count, .pGeometries = geos};
    if (b->flags & NVN_AS_ALLOW_COMPACTION) info.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
    VkAccelerationStructureBuildSizesInfoKHR sizes = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vk.vkGetAccelerationStructureBuildSizesKHR(V.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, counts, &sizes);
    // Reserve scratch before replacing a live structure or its instance offsets.
    vka_span s;
    int inactive = !top;
    for (unsigned i = 0; i < b->count; i++) if (ranges[i].primitiveCount) inactive = 0;
    if (!inactive && sizes.buildScratchSize && !(info.scratchData.deviceAddress = scratch(sizes.buildScratchSize, V.as_scratch_alignment, &s))) goto end;
    accel *a = storage(b->destination, info.type, sizes.accelerationStructureSize, top ? counts[0] : 0);
    if (!a) goto end;
    a->compactable = !!(b->flags & NVN_AS_ALLOW_COMPACTION);
    a->inactive = inactive;
    // A wholly unavailable BLAS contributes only inactive instances. Never
    // give traversal a reference to a structure with no built primitives.
    if (inactive) { ok = 1; goto end; }
    if (top) {
        barrier(cb);
        vk.vkCmdCopyBuffer(cb, sbt_stage.buf, a->buf, 1, &(VkBufferCopy){sbt_stage.off, a->sbt_offset, 4ull * a->count});
    }
    info.dstAccelerationStructure = a->handle;
    barrier(cb);
    vka_enc_sync();
    const VkAccelerationStructureBuildRangeInfoKHR *range = ranges;
    vk.vkCmdBuildAccelerationStructuresKHR(cb, 1, &info, &range);
    barrier(cb);
    static int seen[2];
    if (!seen[top]++) VLOG("[rt] first %s build, %u geometries, %u primitives in first, %llu bytes",
                          top ? "TLAS" : "BLAS", b->count, counts[0], (unsigned long long)a->size);
    ok = 1;
end:
    free(geos); free(counts); free(ranges);
    return ok;
}

static int copy_as(VkCommandBuffer cb, const p_as_copy *p) {
    accel *src = lookup(p->source);
    if (!src || p->source == p->destination || (p->compact && !src->compactable)) return 0;
    // The full build size is an upper bound. The guest sees its own independent
    // descriptor allocation and can consume its size report without a GPU stall.
    accel *dst = storage(p->destination, src->type, src->size, src->count);
    if (!dst) return 0;
    dst->compactable = src->compactable;
    dst->inactive = src->inactive;
    if (dst->inactive) return 1;
    VkCopyAccelerationStructureInfoKHR ci = {VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR,
        .src = src->handle, .dst = dst->handle,
        .mode = p->compact ? VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR : VK_COPY_ACCELERATION_STRUCTURE_MODE_CLONE_KHR};
    barrier(cb);
    vka_enc_sync();
    vk.vkCmdCopyAccelerationStructureKHR(cb, &ci);
    if (src->count) vk.vkCmdCopyBuffer(cb, src->buf, dst->buf, 1, &(VkBufferCopy){src->sbt_offset, dst->sbt_offset, 4ull * src->count});
    barrier(cb);
    return 1;
}

static int scene_probe(VkCommandBuffer cb, accel *a) {
    if (!V.push_desc || !a || a->type != VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR) return 0;
    VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT}};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 2, .pBindings = bindings};
    if (vk.vkCreateDescriptorSetLayout(V.dev, &li, NULL, &probe_set) ||
        !kernel(&probe, &probe_layout, probe_set, 0, probe_words, sizeof probe_words)) return 0;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 8, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &probe_buf)) return 0;
    VkMemoryRequirements mr;
    vk.vkGetBufferMemoryRequirements(V.dev, probe_buf, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
        .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
    if (ai.memoryTypeIndex == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &probe_mem) ||
        vk.vkBindBufferMemory(V.dev, probe_buf, probe_mem, 0) || vk.vkMapMemory(V.dev, probe_mem, 0, 8, 0, (void **)&probe_values)) return 0;
    memset(probe_values, 0, 8);
    VkWriteDescriptorSetAccelerationStructureKHR as = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
        .accelerationStructureCount = 1, .pAccelerationStructures = &a->handle};
    VkDescriptorBufferInfo out = {probe_buf, 0, 8};
    VkWriteDescriptorSet w[] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .pNext = &as, .dstBinding = 0, .descriptorCount = 1, .descriptorType = bindings[0].descriptorType},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = bindings[1].descriptorType, .pBufferInfo = &out}};
    barrier(cb);
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, probe);
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, probe_layout, 0, 2, w);
    vk.vkCmdDispatch(cb, 4, 4, 1);
    vka_compute_push_invalidate();
    VkMemoryBarrier m = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &m, 0, NULL, 0, NULL);
    barrier(cb);
    return 1;
}

#include "vka_rt_program.inc"
void vka_rt_exec(VkCommandBuffer cb, unsigned op, const void *payload, size_t bytes, vka_dstate *state) {
    if (op == OP_RT_DISPATCH && bytes == sizeof(p_rt_dispatch)) {
        dispatch_rays(cb, state, payload);
        return;
    }
    int ok = 0;
    if (op == OP_AS_EXEC) ok = build(cb, payload, bytes);
    if (op == OP_AS_COPY && bytes == sizeof(p_as_copy)) ok = copy_as(cb, payload);
    if (op == OP_BIND_AS && bytes == sizeof(p_bind_as)) {
        const p_bind_as *p = payload;
        if (p->stage == 8 && p->slot < 32) {
            state->rt.scene[p->slot] = p->address;
            ok = 1;
            static int tried;
            if (!tried && p->address && VKA_ENV("DM_VK_RT_PROBE", 0)) {
                tried = 1;
                if (!scene_probe(cb, lookup(p->address))) VRED("[rt] scene probe could not bind a TLAS");
            }
        }
    }
    static int errors;
    if (!ok && errors++ < 10) VRED("[rt] unsupported or invalid acceleration structure command %u", op);
}
