// SPDX-License-Identifier: MIT
// The helpers of mewg_ram.c with no game, module or log in them (dm/host/tests/t_android_mewg_ram.c runs them on Linux): the switch, whole pages of a block, the table of
// unpacked blocks, a block's move to a private file mapping, and the end of the boot set
#pragma once
#include "../../gfx/vk_android/vka_fileback.h"   // vkfb_open, vkfb_mapped, vkfb_punch
#include <stdatomic.h>
#include <sys/statvfs.h>
#include <time.h>
#ifndef MADV_PAGEOUT
#define MADV_PAGEOUT 21
#endif

// On with the launcher's RAM saver (DM_VK_RAM_SAVER: 1, or 2 for Strong), unless DM_MEWG_RAM is off
static inline int mwr_on(const char *sw, const char *saver) { return !(sw && (!strcmp(sw, "off") || !strcmp(sw, "0"))) && saver && strtol(saver, NULL, 10) >= 1; }

// ---------- Ranges ----------
// The whole pages inside [a, a + n): 1 and [*lo, *hi), or 0 when there is none (pages shared with a neighbour never count)
static inline int mwr_inner(uint64_t a, uint64_t n, uint64_t pg, uint64_t *lo, uint64_t *hi) {
    if (!a || !n || a > UINT64_MAX - n || a > UINT64_MAX - (pg - 1)) return 0;
    *lo = (a + pg - 1) & ~(pg - 1); *hi = (a + n) & ~(pg - 1);
    return *hi > *lo;
}
// [lo, hi) without the skip ranges (whole pages each, any order, they may overlap): the parts left, in order; at most max
typedef struct { uint64_t lo, hi; } mwr_range;
static inline int mwr_cut(uint64_t lo, uint64_t hi, const mwr_range *skip, int ns, mwr_range *out, int max) {
    int n = 0;
    while (lo < hi && n < max) {
        uint64_t end = hi; int in = 0;
        for (int i = 0; i < ns; i++) {
            if (skip[i].lo <= lo && skip[i].hi > lo) { lo = skip[i].hi; in = 1; break; }
            if (skip[i].lo > lo && skip[i].lo < end && skip[i].hi > skip[i].lo) end = skip[i].lo;
        }
        if (in) continue;
        out[n++] = (mwr_range){lo, end}; lo = end;
    }
    return n;
}
// Pages of [lo, hi) in RAM now, from /proc/self/pagemap (bit 63); -1 when it cannot be read
static inline int64_t mwr_present(int pm, uint64_t lo, uint64_t hi, uint64_t pg) {
    uint64_t e[512]; int64_t n = 0;
    for (uint64_t i = lo / pg, end = hi / pg; i < end;) {
        size_t k = end - i < 512 ? (size_t)(end - i) : 512;
        if (pm < 0 || pread(pm, e, k * 8, (off_t)(i * 8)) != (ssize_t)(k * 8)) return -1;
        for (size_t j = 0; j < k; j++) n += (int64_t)(e[j] >> 63);
        i += k;
    }
    return n;
}
// An early pass is due: a file has been parsed since the last one, and the finished memory has grown by a step above the lowest it was since then
typedef struct { uint64_t low, parsed; } mwr_grow;
static inline int mwr_due(mwr_grow *g, uint64_t used, uint64_t parsed, uint64_t step) {
    if (!g->low || used < g->low) g->low = used;
    return parsed != g->parsed && used - g->low >= step;
}
static inline void mwr_passed(mwr_grow *g, uint64_t used, uint64_t parsed) { g->low = used; g->parsed = parsed; }
// The swap guard with some slack, so that it does not flip at the floor: 1 = hold
static inline int mwr_hold(int held, uint64_t swap_free, uint64_t floor) { return swap_free < floor + (held ? floor / 8 : 0); }
static inline int mwr_inside(uint64_t a, uint64_t n, uint64_t base, uint64_t len) { return n && base && a >= base && n <= len && a - base <= len - n; }

static inline uint64_t mwr_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

// ---------- Unpacked blocks: address → size, from the unpack to the game's free ----------
// The block has one owner between the two, so an entry has one writer at a time; only a free slot is contended
enum { MWR_BLK = 256 };
typedef struct { _Atomic uint64_t a; _Atomic uint64_t n; } mwr_blk;
static inline int mwr_blk_put(mwr_blk *t, uint64_t a, uint64_t n) {
    if (a < 2) return 0;
    for (int i = 0; i < MWR_BLK; i++) if (atomic_load(&t[i].a) == a) { atomic_store(&t[i].n, n); return 1; }   // left by a block whose parse failed
    for (int i = 0; i < MWR_BLK; i++) {
        uint64_t z = 0;
        if (atomic_compare_exchange_strong(&t[i].a, &z, 1)) { atomic_store(&t[i].n, n); atomic_store(&t[i].a, a); return 1; }
    }
    return 0;
}
static inline uint64_t mwr_blk_size(mwr_blk *t, uint64_t a) {   // its size, 0 = not there
    if (a > 1) for (int i = 0; i < MWR_BLK; i++) if (atomic_load(&t[i].a) == a) return atomic_load(&t[i].n);
    return 0;
}
static inline uint64_t mwr_blk_take(mwr_blk *t, uint64_t a) {   // its size, 0 = not there; the entry is gone after it
    if (a < 2) return 0;
    for (int i = 0; i < MWR_BLK; i++) if (atomic_load(&t[i].a) == a) { uint64_t n = atomic_load(&t[i].n); atomic_store(&t[i].a, 0); return n; }
    return 0;
}
// The blocks alive now as ranges to skip (rounded outwards to pages), and their bytes. An entry may come or go meanwhile: the caller reads the table again for every step
static inline int mwr_blk_live(mwr_blk *t, uint64_t pg, mwr_range *out, uint64_t *bytes) {
    int k = 0; if (bytes) *bytes = 0;
    for (int i = 0; i < MWR_BLK; i++) {
        uint64_t a = atomic_load(&t[i].a), n = a > 1 ? atomic_load(&t[i].n) : 0;
        if (a < 2 || !n) continue;
        if (out) out[k] = (mwr_range){a & ~(pg - 1), (a + n + pg - 1) & ~(pg - 1)};
        k++; if (bytes) *bytes += n;
    }
    return k;
}

// ---------- A block's whole pages into a file ----------
// [lo, lo + n) (whole pages, private anonymous) becomes a private mapping of the same bytes in an unlinked file. The caller's thread is the only one that may write the range
// until this returns: the copy is then exact, and the one mmap replaces the pages under the kernel's map lock (a reader sees the old page or the same bytes). Later writes, a
// free and a reuse of the address included, go to private copies: the file is never written again. Any error leaves the bytes in anonymous memory.
#ifndef MWR_MMAP
#define MWR_MMAP(a, n, flags, fd, off) vkfb_mmap(a, n, flags, fd, off)
#endif
typedef struct { int fd; _Atomic uint64_t next; uint64_t cap, keep; } mwr_file;   // cap: the file's largest size; keep: bytes the disk must have left
enum { MWR_F_OK, MWR_F_NOSPC, MWR_F_ERR, MWR_F_LOST };   // LOST: the range could not be mapped again (its bytes are gone: the caller stops)
static inline int mwr_rw(int fd, void *p, uint64_t n, uint64_t off, int wr) {
    for (uint8_t *b = p; n;) {
        ssize_t r = wr ? pwrite(fd, b, n, (off_t)off) : pread(fd, b, n, (off_t)off);
        if (r < 0) { if (errno == EINTR) continue; return errno; }
        if (!r) return EIO;
        b += r; off += (uint64_t)r; n -= (uint64_t)r;
    }
    return 0;
}
static inline int mwr_to_file(mwr_file *f, uint64_t lo, uint64_t n, int *err) {
    struct statvfs v; int e;
    *err = 0;
    if (!fstatvfs(f->fd, &v) && (uint64_t)v.f_bavail * v.f_frsize < f->keep + n) { *err = ENOSPC; return MWR_F_NOSPC; }
    uint64_t off = atomic_load(&f->next);
    do if (n > f->cap || off > f->cap - n) { *err = EFBIG; return MWR_F_NOSPC; } while (!atomic_compare_exchange_weak(&f->next, &off, off + n));   // never handed out twice
    do e = fallocate(f->fd, 0, (off_t)off, (off_t)n) ? errno : 0; while (e == EINTR);
    if (!e) e = mwr_rw(f->fd, (void *)(uintptr_t)lo, n, off, 1);
    if (!e) do e = sync_file_range(f->fd, (off64_t)off, (off64_t)n, SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER) ? errno : 0; while (e == EINTR);
    if (e) { vkfb_punch(f->fd, off, n); *err = e; return e == ENOSPC || e == EDQUOT || e == EFBIG ? MWR_F_NOSPC : MWR_F_ERR; }
    if (MWR_MMAP((void *)(uintptr_t)lo, n, MAP_PRIVATE | MAP_FIXED, f->fd, off) == MAP_FAILED) {
        *err = errno;
        if (!vkfb_mapped(lo, n)) {   // a failed MAP_FIXED may have taken the old pages: anonymous ones again, filled from the file
            if (vkfb_mmap((void *)(uintptr_t)lo, n, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED || mwr_rw(f->fd, (void *)(uintptr_t)lo, n, off, 0)) return MWR_F_LOST;
        }
        vkfb_punch(f->fd, off, n);
        return MWR_F_ERR;
    }
    posix_fadvise(f->fd, (off_t)off, (off_t)n, POSIX_FADV_DONTNEED);   // clean and not mapped in yet: out of the page cache
    return MWR_F_OK;
}

// ---------- The end of the boot set ----------
enum { MWR_BOOT_FILES = 44 };
#define MWR_QUIET_NS 5000000000ull
// The time without a gate, as the page-out thread adds it up: not while the app is suspended (the game stands still), and at most 1 s a look (the process may have been frozen)
typedef struct { uint64_t last, at, ns; } mwr_quiet;
static inline uint64_t mwr_quiet_add(mwr_quiet *q, uint64_t last, uint64_t now, int suspended) {
    if (last != q->last) { q->last = last; q->ns = 0; }
    else if (!suspended && now > q->at) q->ns += now - q->at < 1000000000ull ? now - q->at : 1000000000ull;
    q->at = now; return q->ns;
}
// All files are unpacked (the loop over them has ended, or all 44 are counted) and no gate has run for quiet_ns, or for 4 times that if a block was never freed (a parse that
// failed). A load that ended early has neither: over after 12 times that (the longest time between two gates in a load on two phones was under 5 s)
static inline int mwr_boot_over(int listed, uint64_t unpacked, uint64_t freed, uint64_t quiet, uint64_t quiet_ns) {
    if (!listed && unpacked < MWR_BOOT_FILES) return quiet >= quiet_ns * 12;
    return quiet >= (freed >= unpacked ? quiet_ns : quiet_ns * 4);
}
