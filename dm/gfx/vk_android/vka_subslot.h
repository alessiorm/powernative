// The submission slots in use (vka_exec.c mtl_sub_begin), free of Vulkan so the unit test (dm/host/tests/t_android_subslot.c) can check it. A slot is a command
// pool with its command buffers, its timestamp queries and its descriptor pools (vka_draw.c), reused only once its last submission is done. A submission takes
// the lowest free slot below cap, so a game with few submissions in flight keeps using the same few. cap starts at VKSS_FLOOR and grows by one at a frame's start
// when the frame before waited VKSS_GROW_NS or more for slots of its own (a wait for an earlier frame's slot is the GPU being behind, which more slots do not cure),
// up to max (DM_VK_SUB_SLOTS). The top slot is given back once it has not been begun for VKSS_IDLE_NS, down to VKSS_FLOOR
#pragma once
#include <stdint.h>

enum { VKSS_MAX = 64, VKSS_FLOOR = 8 };
#define VKSS_GROW_NS 1000000ull       // waits for slots of the same frame, in one frame, that add a slot
#define VKSS_IDLE_NS 10000000000ull   // the top slot not begun for this long is given back

typedef struct { unsigned cap, max; uint64_t frame, stall_ns, last[VKSS_MAX]; } vkss;   // last: when each slot was last begun (or added)

static inline void vkss_init(vkss *s, int env) {
    *s = (vkss){0};
    s->max = env < VKSS_FLOOR ? VKSS_FLOOR : env > VKSS_MAX ? VKSS_MAX : (unsigned)env;
    s->cap = VKSS_FLOOR;
}
// A submission of `frame` begins at `now`: a new frame first settles the last one's waits
static inline void vkss_frame(vkss *s, uint64_t frame, uint64_t now) {
    if (frame <= s->frame) return;
    if (s->stall_ns >= VKSS_GROW_NS && s->cap < s->max) { s->cap++; s->last[s->cap - 1] = now; }
    s->frame = frame; s->stall_ns = 0;
}
// A submission of `sub_frame` waited `ns` for a busy slot last begun by `slot_frame`: counted only when both are the active frame (a resumed older
// frame's waits, as from a queue parked at a GPU wait, and waits across frames are the GPU being behind, which more slots do not cure)
static inline void vkss_wait(vkss *s, uint64_t sub_frame, uint64_t slot_frame, uint64_t ns) { if (sub_frame == s->frame && slot_frame == sub_frame) s->stall_ns += ns; }
// The lowest slot below cap whose bit is set in `avail`; -1: none
static inline int vkss_pick(const vkss *s, uint64_t avail) {
    uint64_t m = avail & (s->cap >= 64 ? ~0ull : (1ull << s->cap) - 1);
    return m ? __builtin_ctzll(m) : -1;
}
static inline unsigned vkss_oldest(const uint64_t *seq, unsigned cap) {   // the slot below cap begun first (the lowest submission number)
    unsigned k = 0;
    for (unsigned i = 1; i < cap; i++) if (seq[i] < seq[k]) k = i;
    return k;
}
// The top slot, if it is free and idle, is given back: returns it (the caller releases it), else -1
static inline int vkss_retire(vkss *s, uint64_t now, uint64_t avail) {
    if (s->cap <= VKSS_FLOOR) return -1;
    unsigned top = s->cap - 1;
    if (!(avail & (1ull << top)) || now < s->last[top] || now - s->last[top] < VKSS_IDLE_NS) return -1;
    s->cap--; return (int)top;
}
static inline void vkss_used(vkss *s, unsigned k, uint64_t now) { s->last[k] = now; }
