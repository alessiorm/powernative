// SPDX-License-Identifier: MIT
// Settings that several threads read, as one coherent snapshot (vka_fgui.c keys()); tested on the host with ThreadSanitizer (dm/host/tests/t_android_gensnap.c).
//
// VKA_GENSNAP(fn, type, build, genv) defines static const type *fn(void). type is a struct whose first member is uint32_t gen; build(type *n, const type *was) fills n
// (n->gen is set) from the settings, was being the snapshot before (all zero but gen = UINT32_MAX the first time, for logging the changes). genv is an _Atomic uint32_t that
// moves after a setting changed (vka_env_gen: the values are written first, then it is bumped with release).
// While genv does not move, fn() is one acquire load and a compare against the calling thread's own copy. When it moved, the thread takes the mutex, builds the snapshot
// whole if no other thread did (the generation is read before the values and again after them, and the snapshot is built again if it moved meanwhile), and copies the
// built one into its own copy, which it reads without a lock. A thread never sees a new generation with old values, or a mix of two snapshots
#ifndef VKA_GENSNAP_H
#define VKA_GENSNAP_H
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

#define VKA_GENSNAP(fn, type, build, genv)                                                                                                 \
    static pthread_mutex_t fn##_mu = PTHREAD_MUTEX_INITIALIZER;                                                                            \
    static type fn##_built = {UINT32_MAX};                 /* the last snapshot built (under fn##_mu) */                                  \
    static _Thread_local type fn##_mine = {UINT32_MAX};    /* this thread's copy of it */                                                 \
    static const type *fn(void) {                                                                                                          \
        uint32_t g_ = atomic_load_explicit(&(genv), memory_order_acquire);                                                                  \
        if (g_ == fn##_mine.gen) return &fn##_mine;                                                                                        \
        pthread_mutex_lock(&fn##_mu);                                                                                                      \
        for (g_ = atomic_load_explicit(&(genv), memory_order_acquire); fn##_built.gen != g_; g_ = atomic_load_explicit(&(genv), memory_order_acquire)) { \
            type n_ = {g_};                                                                                                                \
            build(&n_, &fn##_built);                                                                                                       \
            fn##_built = n_;                                                                                                               \
        }                                                                                                                                  \
        fn##_mine = fn##_built;                                                                                                            \
        pthread_mutex_unlock(&fn##_mu);                                                                                                    \
        return &fn##_mine;                                                                                                                 \
    }
#endif
