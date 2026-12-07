#pragma once
#include <stdint.h>

// (BananaNative 404f41ad) A triangle list's restart indices removed on the CPU: a restart drops the incomplete triangle before it and starts the grouping anew, as NVN
// does. Compacts in place; returns the indices left (a multiple of 3). For DM_VK_LIST_RESTART (vka_draw.c): Vulkan restarts list topologies only with
// primitiveTopologyListRestart, which the device does not enable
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
