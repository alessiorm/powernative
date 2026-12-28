// Multiple colour slots may name the same image view. A tiler can store the unwritten
// copy last. Keep shader locations stable and leave the other attachments empty.
#pragma once
#include <stdint.h>

static inline int vka_rp_color_owner(uint8_t views, uint8_t writes) {
    unsigned active = views & writes;
    if (!views || (active & (active - 1))) return -1;   // multiple writers need their own outputs
    return __builtin_ctz(active ? active : views);
}
