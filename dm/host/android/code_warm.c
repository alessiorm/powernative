// SPDX-License-Identifier: GPL-3.0-or-later
// The game's code kept in memory under memory pressure (after Longshot d193d12d5 + 9a1f19b46, HOS_CODE_WARM, GPL-3.0-or-later): a thread at nice 19 looks every 2 s
// at which pages of each module's text (g_mod: base .. text_end) are resident (mincore) and touches each run of them, up to 64 KB, with one
// madvise(MADV_POPULATE_READ), so the kernel sees them in use and reclaims other memory first. Pages already let go are left to the game's own faults. Longshot's
// case: frames of 100-900 ms from major faults on the game's code under memory pressure. Ours differs: the modules are anonymous copies (loader.c map_image), so a
// let-go page comes back from zram, not from a file.
// DM_CODE_WARM=1 (live, read every pass, default 0: nothing touched). Kernels before 6.10 (MADV_POPULATE_READ could retry for ever on a failing read before
// 631426ba1d45) or a refused call: a byte read per page instead. A line every 60 s while on.
#include "dm.h"
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#ifndef MADV_POPULATE_READ
#define MADV_POPULATE_READ 22
#endif

static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

static int populate_ok(long page) {
    struct utsname u; unsigned major = 0, minor = 0;
    if (uname(&u) || sscanf(u.release, "%u.%u", &major, &minor) != 2 || (major < 6 || (major == 6 && minor < 10))) return 0;
    return !madvise((void *)(uintptr_t)page, 0, MADV_POPULATE_READ);   // an empty (aligned) range: accepted only by a kernel that knows the advice
}

// The resident pages of [lo, hi) touched, 2 MB at a time (mincore just before the touch); returns the pages kept
static uint64_t warm_range(uintptr_t lo, uintptr_t hi, long page, unsigned char *vec, int populate, uint64_t *calls) {
    enum { kChunk = 2 << 20 };
    const uint64_t run_max = (64u << 10) / (uint64_t)page ? (64u << 10) / (uint64_t)page : 1;
    uint64_t kept = 0;
    for (uintptr_t at = lo; at < hi; at += kChunk) {
        size_t len = hi - at < kChunk ? hi - at : kChunk, pages = (len + page - 1) / page;
        if (mincore((void *)at, len, vec)) continue;
        for (size_t k = 0; k < pages;) {
            if (!(vec[k] & 1)) { k++; continue; }
            size_t e = k; while (e < pages && (vec[e] & 1) && e - k < run_max) e++;
            uintptr_t s = at + k * (uintptr_t)page;
            (*calls)++;
            if (!populate || madvise((void *)s, (e - k) * (size_t)page, MADV_POPULATE_READ))
                for (size_t i = k; i < e; i++) (void)*(volatile const uint8_t *)(s + (i - k) * (uintptr_t)page);   // module text stays mapped for the process (dm.h g_mod)
            kept += e - k; k = e;
        }
    }
    return kept;
}

static void *warm_thread(void *arg) {
    (void)arg;
    setpriority(PRIO_PROCESS, (id_t)gettid(), 19);
    pthread_setname_np(pthread_self(), "code warm");
    const long page = sysconf(_SC_PAGESIZE);
    unsigned char *vec = page > 0 ? malloc((2 << 20) / page + 1) : NULL;
    if (!vec) return NULL;
    int populate = -1;
    uint64_t said = 0, pass_ns = 0, passes = 0, calls = 0;
    for (;; sleep(2)) {
        const char *e = getenv("DM_CODE_WARM");
        if (!e || strcmp(e, "1") || g_nmod <= 0) continue;
        if (populate < 0) populate = populate_ok(page);
        uint64_t t0 = mono_ns(), kept = 0, text = 0;
        for (int i = 0; i < g_nmod; i++) {
            const module_t *m = &g_mod[i];
            if (!m->base || !m->text_end) continue;   // not mapped yet
            uintptr_t lo = (uintptr_t)m->base, hi = lo + ((m->text_end + 0x3FFF) & ~0x3FFFull);
            text += hi - lo;
            kept += warm_range(lo, hi, page, vec, populate, &calls);
        }
        pass_ns += mono_ns() - t0; passes++;
        if (t0 - said > 60000000000ull) {
            said = t0;
            LOG("code warm: %llu of %llu MB of the game's text kept resident, a pass %.1f ms every 2 s, %llu touches a pass, %s (DM_CODE_WARM=1)",
                (unsigned long long)(kept * (uint64_t)page >> 20), (unsigned long long)(text >> 20), pass_ns / 1e6 / passes,
                (unsigned long long)(calls / passes), populate ? "madvise runs" : "a byte read a page");
            pass_ns = passes = calls = 0;
        }
    }
    return NULL;
}

// One sleeping thread per process from the library's load: it does nothing while DM_CODE_WARM is not 1
__attribute__((constructor)) static void code_warm_attach(void) {
    pthread_t t; pthread_attr_t a;
    pthread_attr_init(&a); pthread_attr_setstacksize(&a, 128 << 10); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_create(&t, &a, warm_thread, NULL);
    pthread_attr_destroy(&a);
}
