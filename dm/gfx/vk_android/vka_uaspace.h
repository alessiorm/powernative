// The aligned upload space (vka_guest.c "Buffer-to-image copies"): chunks of the host's upload space, each owned by one command buffer while it records and on the free
// list once that buffer can no longer be pending. The functions that make and unmake a chunk (the driver's vkCreateBuffer, vkBindBufferMemory, vkDestroyBuffer and
// memory) are set once, all together, before any command buffer is recorded (vka_guest.c gv_up, ua_slots), and are never loaded on the recording path: a recording
// thread that loaded them there let a second one see one set and another not yet, and that thread then sent its upload unaligned. Not set, every get gives NULL and
// the upload goes as the game made it.
// Free of Vulkan and Android (handles are 64-bit values), so the host test (dm/host/tests/t_android_uaspace.c) can run it with two recording threads.
#ifndef VKA_UASPACE_H
#define VKA_UASPACE_H
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>

typedef struct uas_chunk { struct uas_chunk *next; uint64_t buf, mem, size, used; } uas_chunk;
// make: a buffer of size bytes on new memory into c->buf / c->mem, 0 when done; unmake: both back to the driver
typedef struct { int (*make)(void *ctx, uint64_t size, uas_chunk *c); void (*unmake)(void *ctx, uas_chunk *c); void *ctx; } uas_fns;
// mu: the free list and the figures (live: every chunk made and not given back, hw: its high-water mark, idle: on the free list, trims: chunks given back)
typedef struct { pthread_mutex_t mu; uas_chunk *free; uint64_t live, hw, idle, trims; uas_fns fns; int ready; } uas_pool;
#define UAS_POOL_INIT {PTHREAD_MUTEX_INITIALIZER, NULL, 0, 0, 0, 0, {NULL, NULL, NULL}, 0}

// The functions, before any thread records (the caller publishes them with its own release: vka_guest.c's g_up). Both or none
static inline void uas_set(uas_pool *p, const uas_fns *f) {
    if (!f->make || !f->unmake) return;
    p->fns = *f; p->ready = 1;
}
// Space for need bytes on a 256-byte offset in one of the owner's chunks (*own: the command buffer's list): its current chunk, an idle one, or a new one. NULL: none
static inline uas_chunk *uas_get(uas_pool *p, uas_chunk **own, uint64_t need) {
    uas_chunk *c = *own;
    if (c && ((c->used + 255) & ~(uint64_t)255) + need <= c->size) return c;
    if (!p->ready) return NULL;
    pthread_mutex_lock(&p->mu);
    uas_chunk **pp = &p->free; while (*pp && (*pp)->size < need) pp = &(*pp)->next;
    if ((c = *pp)) { *pp = c->next; p->idle -= c->size; }
    pthread_mutex_unlock(&p->mu);
    if (!c) {
        uint64_t sz = need < (4u << 20) ? (4u << 20) : (need + 0xfffff) & ~(uint64_t)0xfffff;
        if (!(c = calloc(1, sizeof *c))) return NULL;
        if (p->fns.make(p->fns.ctx, sz, c)) { free(c); return NULL; }
        c->size = sz;
        pthread_mutex_lock(&p->mu); p->live += sz; if (p->live > p->hw) p->hw = p->live; pthread_mutex_unlock(&p->mu);
    }
    c->used = 0; c->next = *own; *own = c; return c;
}
// The owner's chunks back to the free list (its command buffer can no longer be pending: begun again, freed, or its pool reset or destroyed)
static inline void uas_release(uas_pool *p, uas_chunk **own) {
    pthread_mutex_lock(&p->mu);
    while (*own) { uas_chunk *c = *own; *own = c->next; c->used = 0; c->next = p->free; p->free = c; p->idle += c->size; }
    pthread_mutex_unlock(&p->mu);
}
// Idle chunks beyond idle_max off the free list, largest first; the caller gives them back with uas_unmake, the lock released
static inline uas_chunk *uas_trim(uas_pool *p, uint64_t idle_max) {
    uas_chunk *drop = NULL;
    pthread_mutex_lock(&p->mu);
    while (p->idle > idle_max && p->free && p->ready) {
        uas_chunk **pp = &p->free, **big = pp; for (; *pp; pp = &(*pp)->next) if ((*pp)->size > (*big)->size) big = pp;
        uas_chunk *c = *big; *big = c->next; p->idle -= c->size; p->live -= c->size; p->trims++; c->next = drop; drop = c;
    }
    pthread_mutex_unlock(&p->mu);
    return drop;
}
static inline void uas_unmake(uas_pool *p, uas_chunk *list) {
    while (list) { uas_chunk *c = list; list = c->next; p->fns.unmake(p->fns.ctx, c); free(c); }
}
#endif
