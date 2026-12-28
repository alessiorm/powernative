// Grow a tracking table without publishing a capacity that failed to allocate.
#ifndef VKA_ARRAY_H
#define VKA_ARRAY_H
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>

static inline void *vka_array_grow(void *old, int *capacity, int initial, size_t width) {
    if (*capacity > INT_MAX / 2) return NULL;
    int next = *capacity ? *capacity * 2 : initial;
    if (width > SIZE_MAX / (size_t)next) return NULL;
    void *p = realloc(old, (size_t)next * width);
    if (p) *capacity = next;
    return p;
}
#endif
