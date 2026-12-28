// Vertex positions a skipped rasterizer-discard draw may have written.
// The replay thread owns this table. A later draw must name the same output
// and vertex count to make that geometry available again.
#pragma once
#include <stdint.h>
#include <stdlib.h>

typedef struct { uint64_t address; uint32_t count; } rt_output;
typedef struct { rt_output *entries; size_t n, capacity; int failed; } rt_inputs;

static inline size_t rt_find_input(const rt_inputs *s, uint64_t address, uint32_t count) {
    for (size_t i = 0; i < s->n; i++)
        if (s->entries[i].address == address && s->entries[i].count == count) return i;
    return s->n;
}

static inline void rt_note_input(rt_inputs *s, uint64_t address, uint32_t count, int missed) {
    size_t i = rt_find_input(s, address, count);
    if (!missed) {
        if (i < s->n) s->entries[i] = s->entries[--s->n];
        return;
    }
    if (i < s->n) return;
    if (s->n == s->capacity) {
        size_t cap = s->capacity ? s->capacity * 2 : 128;
        rt_output *entries = realloc(s->entries, cap * sizeof *entries);
        if (!entries) { s->failed = 1; return; }
        s->entries = entries;
        s->capacity = cap;
    }
    s->entries[s->n++] = (rt_output){address, count};
}
