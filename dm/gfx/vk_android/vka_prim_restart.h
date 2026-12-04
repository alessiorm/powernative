#pragma once
#include <stdint.h>

// A restart discards the incomplete primitive at the end of each run.
// Compact in place to preserve the assembled triangles without Vulkan list restart.
static inline uint32_t vka_tri_list_restart(uint32_t *indices, uint32_t count, uint32_t marker) {
    uint32_t end = 0, write = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t index = indices[i];
        if (index == marker) write = end;
        else {
            indices[write++] = index;
            if (write - end == 3) end = write;
        }
    }
    return end;
}
