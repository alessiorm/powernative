// NVN2 acceleration structures. Layouts recovered from the SDK's public entry points,
// not per-game objects. CPU descriptors are read when their command is submitted.
#pragma once
#include <stdint.h>
#include <stddef.h>

// Bezel selects bit0 for its update path and bit1 for the path that requests a
// compacted-size report then compacts. Bits2/3 vary with mesh size; their precise
// quality preference is not established, so Metal uses its default build policy.
enum { NVN_AS_ALLOW_UPDATE = 1, NVN_AS_ALLOW_COMPACTION = 2 };
typedef struct {
    uint32_t type, _pad;
    union {
        struct { uint64_t vertices; uint32_t vertex_count, vertex_format, vertex_stride, _pad;
                 uint64_t indices; uint32_t index_count, index_type, primitive_offset, flags; uint64_t transform; } triangles;
        struct { uint64_t boxes; uint32_t count, stride, flags; uint8_t _pad[36]; } aabbs;
        struct { uint64_t address; uint32_t count; uint8_t _pad[44]; } instances;
    };
} nvn_as_geometry;
typedef struct {
    uint32_t flags, operation;
    const nvn_as_geometry *geometries;
    uint32_t count, _pad;
    uint64_t source, destination, destination_size, scratch, scratch_size;
} nvn_as_build;
typedef struct { uint32_t type, _pad; uint64_t address; } nvn_as_post;
typedef struct { uint64_t count; const nvn_as_build *builds; uint64_t post_count; const nvn_as_post *post; } p_as_build;
typedef struct { uint64_t source, destination; uint32_t compact, pad; } p_as_copy;
typedef struct { uint32_t stage, slot; uint64_t address; } p_bind_as;
typedef struct { uint64_t address, size, stride; } nvn_rt_table;
typedef struct { int32_t indices[3]; } nvn_rt_group;
typedef struct {
    uint64_t raygen;
    nvn_rt_table miss, hit, callable;
    uint32_t width, height, depth, pad;
} p_rt_dispatch;
typedef struct { uint8_t key[8], metadata[32]; uint32_t length; } nvn_rt_identity;
_Static_assert(sizeof(p_rt_dispatch) == 96 && sizeof(nvn_rt_group) == 12, "NVN2 direct launch ABI");
_Static_assert(sizeof(nvn_as_geometry) == 64 && sizeof(nvn_as_build) == 64 && sizeof(nvn_as_post) == 16, "NVN2 AS descriptor ABI");
_Static_assert(offsetof(nvn_as_build,geometries)==8 && offsetof(nvn_as_build,count)==0x10 &&
               offsetof(nvn_as_build,source)==0x18 && offsetof(nvn_as_build,destination)==0x20 &&
               offsetof(nvn_as_build,scratch)==0x30,"NVN2 AS build offsets");
// The Android replay retains build descriptors and the geometry array. The buffer starts with
// a 64-byte build header, followed by one 64-byte entry per geometry. Storage is 256-byte aligned.
static inline uint64_t nvn_as_storage(uint32_t count) {
    return (sizeof(nvn_as_build) + (uint64_t)count * sizeof(nvn_as_geometry) + 255) & ~UINT64_C(255);
}
