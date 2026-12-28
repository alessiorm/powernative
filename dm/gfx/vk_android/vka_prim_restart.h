#pragma once
#include <stdint.h>
#include <string.h>

// Replay compares zero-extended indices with the full restart marker. A marker
// outside the index type cannot match, so only complete triangles are needed.
static inline uint32_t vka_tri_list_plain_count(uint32_t count, uint32_t marker, uint32_t max_index) {
    return marker > max_index ? count - count % 3 : 0;
}

// (BananaNative 404f41ad) A triangle list's restart indices removed on the CPU: a restart drops the incomplete triangle before it and starts the grouping anew, as NVN
// does. Compacts in place; returns the indices left (a multiple of 3). For DM_VK_LIST_RESTART (vka_draw.c): Vulkan restarts list topologies only with
// primitiveTopologyListRestart, which the device does not enable
static inline uint32_t vka_tri_list_restart(uint32_t *indices, uint32_t count, uint32_t marker) {
    uint32_t read = 0, write = 0;
    while (read < count) {
        uint32_t start = read;
        // Most runs are long. Check a block at a time and leave intact runs in place.
        while (count - read >= 4) {
            unsigned matches = (indices[read] == marker) + (indices[read + 1] == marker)
                             + (indices[read + 2] == marker) + (indices[read + 3] == marker);
            if (matches) break;
            read += 4;
        }
        while (read < count && indices[read] != marker) read++;
        uint32_t length = read - start;
        length -= length % 3;
        if (length && write != start) memmove(indices + write, indices + start, (size_t)length * sizeof *indices);
        write += length;
        if (read < count) read++;
    }
    return write;
}
