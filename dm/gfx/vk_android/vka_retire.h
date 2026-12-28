#pragma once
#include <stdint.h>

// Replay with a reserved fence needs no lock to query the global timeline.
static inline uint64_t vka_retire_at(uint64_t reserved, uint64_t (*last)(void)) {
    return reserved ? reserved : last() + 1;
}
