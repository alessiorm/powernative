// The helpers of Mewgenics' memory saving (android/mewg_ram.h) on Linux: the switch, whole pages of a block, range checks, a range less what is in use, when a pass is due, the
// block table, the move of a block into a private file mapping (bytes, neighbours, later writes, reuse, a full disk, the file's cap,
// an mmap that fails with and without the old pages gone, several threads), the quiet time and the end of the boot set. The full disk is a 1 MiB tmpfs in a user namespace of its
// own; where that is not allowed the case is skipped by name.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include <stddef.h>
#include <stdint.h>
static void *t_mmap(void *a, size_t n, int flags, int fd, uint64_t off);
#define MWR_MMAP(a, n, flags, fd, off) t_mmap(a, n, flags, fd, off)
#include "../android/mewg_ram.h"
#include <pthread.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/wait.h>

static int g_checks, g_fail;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static int g_mode;   // 1: mmap fails; 2: it fails after the old pages are gone
static void *t_mmap(void *a, size_t n, int flags, int fd, uint64_t off) {
    if (g_mode) { if (g_mode == 2) munmap(a, n); errno = ENOMEM; return MAP_FAILED; }
    return vkfb_mmap(a, n, flags, fd, off);
}
static uint64_t PG;

static void t_switch(void) {
    CHECK(!mwr_on(NULL, NULL) && !mwr_on(NULL, "") && !mwr_on("", "0") && !mwr_on(NULL, "x") && !mwr_on("on", NULL), "RAM saver off");
    CHECK(mwr_on(NULL, "1") && mwr_on("", "2") && mwr_on("on", "1"), "RAM saver and Strong"); CHECK(!mwr_on("off", "1") && !mwr_on("0", "2"), "off wins");
}
static void t_ranges(void) {
    uint64_t lo, hi;
    for (uint64_t pg = 4096; pg <= 16384; pg *= 4) {
        CHECK(mwr_inner(pg * 10, pg * 3, pg, &lo, &hi) && lo == pg * 10 && hi == pg * 13, "aligned");
        CHECK(mwr_inner(pg * 10 + 16, pg * 3, pg, &lo, &hi) && lo == pg * 11 && hi == pg * 13, "both edges left out");
        CHECK(!mwr_inner(pg * 10 + 16, pg * 2 - 32, pg, &lo, &hi), "no whole page");
        CHECK(mwr_inner(pg * 10 + 16, pg * 2 - 16, pg, &lo, &hi) && lo == pg * 11 && hi == pg * 12, "exactly one");
    }
    CHECK(!mwr_inner(0, 65536, 4096, &lo, &hi) && !mwr_inner(4096, 0, 4096, &lo, &hi), "null, empty");
    CHECK(!mwr_inner(UINT64_MAX - 100, 200, 4096, &lo, &hi) && !mwr_inner(UINT64_MAX - 100, 50, 4096, &lo, &hi), "wrap");
    CHECK(mwr_inside(100, 50, 100, 50) && !mwr_inside(100, 51, 100, 50) && !mwr_inside(99, 1, 100, 50) && !mwr_inside(150, 1, 100, 50), "bounds");
    CHECK(!mwr_inside(100, UINT64_MAX, 50, 1000) && !mwr_inside(100, 10, 0, 1000) && !mwr_inside(100, 0, 50, 1000) && !mwr_inside(100, 1, 100, 0), "wrap, no heap, empty");
}

static void t_cut(void) {   // against a map of single pages
    unsigned seed = 1; int ok = 1;
    for (int it = 0; it < 20000; it++) {
        mwr_range sk[4], out[8]; int ns = rand_r(&seed) % 5, c[32] = {0};
        for (int i = 0; i < ns; i++) { sk[i].lo = (uint64_t)(rand_r(&seed) % 40); sk[i].hi = sk[i].lo + (uint64_t)(rand_r(&seed) % 12); }
        uint64_t lo = 4 + (uint64_t)(rand_r(&seed) % 8), hi = lo + (uint64_t)(rand_r(&seed) % 20), last = 0; int n = mwr_cut(lo, hi, sk, ns, out, 8);
        for (int i = 0; i < n; i++) { if (out[i].lo >= out[i].hi || out[i].lo < last || out[i].lo < lo || out[i].hi > hi) ok = 0; last = out[i].hi; for (uint64_t p = out[i].lo; p < out[i].hi && p < 32; p++) c[p]++; }
        for (uint64_t p = 0; p < 32; p++) { int want = p >= lo && p < hi; for (int i = 0; i < ns; i++) if (p >= sk[i].lo && p < sk[i].hi) want = 0; if (c[p] != want) ok = 0; }
    }
    CHECK(ok, "a range less its skips");
    mwr_range o[1], s[2] = {{2, 3}, {5, 6}}; CHECK(mwr_cut(0, 9, s, 2, o, 1) == 1 && o[0].lo == 0 && o[0].hi == 2, "no more parts than asked for");
}
static void t_grow(void) {
    mwr_grow g = {0};
    CHECK(!mwr_due(&g, 1000, 0, 256) && !mwr_due(&g, 2000, 0, 256), "nothing parsed"); CHECK(mwr_due(&g, 1256, 1, 256) && !mwr_due(&g, 1255, 1, 256), "a step");
    CHECK(!mwr_due(&g, 500, 1, 256) && mwr_due(&g, 756, 1, 256), "from the lowest since the last pass");
    mwr_passed(&g, 600, 1); CHECK(!mwr_due(&g, 2000, 1, 256) && mwr_due(&g, 2000, 2, 256) && !mwr_due(&g, 700, 2, 256), "after a pass: another file and another step");
    CHECK(mwr_hold(0, 399, 400) && !mwr_hold(0, 400, 400) && mwr_hold(1, 449, 400) && !mwr_hold(1, 450, 400) && !mwr_hold(0, 0, 0), "the swap floor");
    int pm = open("/proc/self/pagemap", O_RDONLY); uint8_t *p = mmap(NULL, 700 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for (int i = 0; i < 700; i += 7) p[(uint64_t)i * PG] = 1;
    CHECK(mwr_present(pm, (uintptr_t)p, (uintptr_t)p + 700 * PG, PG) == 100 && mwr_present(-1, (uintptr_t)p, (uintptr_t)p + PG, PG) == -1, "pages in RAM"); munmap(p, 700 * PG); close(pm);
}
enum { NT = 4 };
static mwr_blk B[MWR_BLK];
static void *blocks(void *a) {
    uint64_t t = (uint64_t)(uintptr_t)a + 1; int ok = 1;
    for (uint64_t i = 1; i < 4000; i++) { uint64_t p = t << 40 | i << 4; if (!mwr_blk_put(B, p, i) || mwr_blk_take(B, p) != i || mwr_blk_take(B, p)) ok = 0; }
    return (void *)(uintptr_t)ok;
}
static _Atomic int g_stop;
static void *looker(void *a) {   // the page-out thread's reading while blocks come and go: only ranges of blocks that were put
    static mwr_range r[MWR_BLK]; intptr_t ok = 1; (void)a;
    while (!atomic_load(&g_stop)) { int n = mwr_blk_live(B, 4096, r, NULL); for (int i = 0; i < n; i++) { uint64_t t = r[i].lo >> 40; if (t < 1 || t > NT || r[i].hi <= r[i].lo || r[i].hi - r[i].lo > 8192 || r[i].lo & 4095) ok = 0; } }
    return (void *)ok;
}
static void t_blocks(void) {
    mwr_range lv[4]; uint64_t by; CHECK(mwr_blk_live(B, 4096, lv, &by) == 0 && !by, "none alive");
    mwr_blk_put(B, 0x5010, 0x1000); mwr_blk_put(B, 0x9000, 0x2000); CHECK(mwr_blk_live(B, 4096, lv, &by) == 2 && by == 0x3000 && lv[0].lo == 0x5000 && lv[0].hi == 0x7000 && lv[1].lo == 0x9000 && lv[1].hi == 0xb000, "rounded outwards");
    mwr_blk_take(B, 0x5010); mwr_blk_take(B, 0x9000);
    CHECK(mwr_blk_put(B, 0x1000, 5) && mwr_blk_put(B, 0x1000, 6) && mwr_blk_take(B, 0x1000) == 6 && !mwr_blk_take(B, 0x1000), "an address again takes the new size; taken once");
    CHECK(!mwr_blk_put(B, 0, 5) && !mwr_blk_put(B, 1, 5) && !mwr_blk_take(B, 0) && !mwr_blk_take(B, 1), "0 and 1 are not addresses");
    int n = 0; while (mwr_blk_put(B, 0x10000 + 16ull * (uint64_t)n, 7)) n++;
    CHECK(n == MWR_BLK, "full at %d", n); for (int i = 0; i < n; i++) CHECK(mwr_blk_take(B, 0x10000 + 16ull * (uint64_t)i) == 7, "taken");
    pthread_t t[NT], lk; void *r; pthread_create(&lk, NULL, looker, NULL); for (uintptr_t i = 0; i < NT; i++) pthread_create(&t[i], NULL, blocks, (void *)i);
    for (int i = 0; i < NT; i++) { pthread_join(t[i], &r); CHECK(r != NULL, "thread %d", i); }
    g_stop = 1; pthread_join(lk, &r); CHECK(r != NULL, "the table read meanwhile");
}

static uint8_t pat(uint64_t i, unsigned s) { return (uint8_t)(i * 131 + (i >> 12) * 7 + s); }
static uint8_t *anon(uint64_t n, unsigned s) { uint8_t *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); for (uint64_t i = 0; i < n; i++) p[i] = pat(i, s); return p; }
static int same(const uint8_t *p, uint64_t a, uint64_t b, unsigned s) { for (uint64_t i = a; i < b; i++) if (p[i] != pat(i, s)) return 0; return 1; }
static int in_file(const void *p) {   // the map at p is a file's
    FILE *f = fopen("/proc/self/maps", "r"); char l[600]; int r = -1; uint64_t a, b, off; char pm[8], dev[16]; unsigned long ino;
    while (fgets(l, sizeof l, f)) if (sscanf(l, "%lx-%lx %7s %lx %15s %lu", &a, &b, pm, &off, dev, &ino) == 6 && (uintptr_t)p >= a && (uintptr_t)p < b) r = ino != 0;
    fclose(f); return r;
}
static mwr_file F;
static void *mover(void *a) {
    unsigned s = (unsigned)(uintptr_t)a; intptr_t ok = 1; int err;
    for (int k = 0; k < 20; k++) { uint64_t n = PG * (uint64_t)(16 + k); uint8_t *p = anon(n, s + (unsigned)k); if (mwr_to_file(&F, (uintptr_t)p, n, &err) != MWR_F_OK || !in_file(p) || !same(p, 0, n, s + (unsigned)k)) ok = 0; munmap(p, n); }
    return (void *)ok;
}
static void t_file(const char *dir) {
    int err = 0; F.fd = vkfb_open(dir, &err); F.cap = 64 << 20; F.keep = 0; CHECK(F.fd >= 0, "no file in %s: %d", dir, err); if (F.fd < 0) return;
    uint64_t n = 40 * PG, lo, hi; uint8_t *p = anon(n, 1);
    CHECK(mwr_inner((uintptr_t)p + 100, n - 200, PG, &lo, &hi) && hi - lo == 38 * PG, "inner pages");
    CHECK(mwr_to_file(&F, lo, hi - lo, &err) == MWR_F_OK, "moved: %d", err);
    CHECK(in_file(p + PG) == 1 && in_file(p) == 0 && in_file(p + 39 * PG) == 0, "only the inner pages are the file's");
    CHECK(same(p, 0, n, 1), "every byte, the neighbours too");
    CHECK(vkfb_disk(F.fd) >= (int64_t)(38 * PG), "blocks reserved");
    // A write, and a free with the address used again: private copies, the file keeps its bytes
    memset(p + 2 * PG, 0xAA, PG); uint8_t *q = mmap(NULL, PG, PROT_READ, MAP_SHARED, F.fd, (off_t)PG); CHECK(p[2 * PG] == 0xAA && q[0] == pat(2 * PG, 1), "a later write stays out of the file"); munmap(q, PG);
    memset(p, 0x55, n); int all = 1; for (uint64_t i = 0; i < n; i++) all &= p[i] == 0x55; CHECK(all, "reused");
    for (uint64_t i = 0; i < n; i++) p[i] = pat(i, 2);
    CHECK(mwr_to_file(&F, lo, hi - lo, &err) == MWR_F_OK && same(p, 0, n, 2), "the same address moved again");
    CHECK(madvise(p + PG, PG, MADV_DONTNEED) == 0 && p[PG] == pat(PG, 2), "a dropped page reads the file");
    munmap(p, n);
    for (g_mode = 1; g_mode <= 2; g_mode++) { p = anon(n, 3); int r = mwr_to_file(&F, (uintptr_t)p, n, &err); CHECK(r == MWR_F_ERR && err == ENOMEM && in_file(p) == 0 && same(p, 0, n, 3), "mmap failure %d: %d", g_mode, r); p[5] = 1; munmap(p, n); }
    g_mode = 0;
    uint64_t was = F.next; F.cap = was + 10 * PG; p = anon(n, 4); CHECK(mwr_to_file(&F, (uintptr_t)p, n, &err) == MWR_F_NOSPC && err == EFBIG && F.next == was && !in_file(p) && same(p, 0, n, 4), "over the cap");
    CHECK(mwr_to_file(&F, (uintptr_t)p, 10 * PG, &err) == MWR_F_OK && same(p, 0, n, 4), "a smaller one still fits"); F.cap = 1ull << 30;
    F.keep = 1ull << 60; CHECK(mwr_to_file(&F, (uintptr_t)p + 10 * PG, PG, &err) == MWR_F_NOSPC && err == ENOSPC && same(p, 0, n, 4), "the disk's reserve"); F.keep = 0; munmap(p, n);
    pthread_t t[NT]; void *r; for (uintptr_t i = 0; i < NT; i++) pthread_create(&t[i], NULL, mover, (void *)(i * 40));
    for (int i = 0; i < NT; i++) { pthread_join(t[i], &r); CHECK(r != NULL, "mover %d", i); }
    close(F.fd);
}
static void t_full(void) {
    char d[] = "/tmp/mwrXXXXXX"; if (!mkdtemp(d)) return;
    fflush(stdout); pid_t c = fork();
    if (!c) {
        if ((unshare(CLONE_NEWNS) && unshare(CLONE_NEWUSER | CLONE_NEWNS)) || (mount("none", "/", NULL, MS_REC | MS_PRIVATE, NULL), mount("tmpfs", d, "tmpfs", 0, "size=1m"))) _exit(77);
        int err; F = (mwr_file){.fd = vkfb_open(d, &err), .cap = 1 << 30}; uint64_t n = 160 * PG; int bad = F.fd < 0;
        uint8_t *a = anon(n, 5), *b = anon(n, 6), *e = anon(8 * PG, 7);
        bad |= mwr_to_file(&F, (uintptr_t)a, n, &err) != MWR_F_OK || !same(a, 0, n, 5);
        bad |= mwr_to_file(&F, (uintptr_t)b, n, &err) != MWR_F_NOSPC || err != ENOSPC || in_file(b) || !same(b, 0, n, 6);
        bad |= mwr_to_file(&F, (uintptr_t)e, 8 * PG, &err) != MWR_F_OK || !same(e, 0, 8 * PG, 7);   // (the refused reservation was given back)
        // the reservation itself meets the full disk (the free-space check passes: another writer was faster)
        bad |= fallocate(F.fd, 0, (off_t)atomic_load(&F.next), (off_t)n) == 0;
        _exit(bad);
    }
    int st; waitpid(c, &st, 0); rmdir(d);
    if (WIFEXITED(st) && WEXITSTATUS(st) == 77) printf("skipped: the full disk (no mount in a namespace here)\n"); else CHECK(WIFEXITED(st) && !WEXITSTATUS(st), "a full disk: %#x", st);
}
static void t_end(void) {
    uint64_t s = 1000000000ull, q = 5 * s; mwr_quiet t = {0};
    CHECK(!mwr_quiet_add(&t, 7, 100 * s, 0) && mwr_quiet_add(&t, 7, 100 * s + s / 2, 0) == s / 2 && mwr_quiet_add(&t, 7, 101 * s, 0) == s, "the time without a gate");
    CHECK(mwr_quiet_add(&t, 7, 400 * s, 0) == 2 * s, "frozen for minutes: 1 s"); CHECK(mwr_quiet_add(&t, 7, 401 * s, 1) == 2 * s && mwr_quiet_add(&t, 7, 402 * s, 1) == 2 * s, "suspended: it stands still");
    CHECK(mwr_quiet_add(&t, 7, 402 * s + 5, 0) == 2 * s + 5 && mwr_quiet_add(&t, 7, 401 * s, 0) == 2 * s + 5 && !mwr_quiet_add(&t, 8, 403 * s, 0), "on after it; a gate starts it again");
    CHECK(!mwr_boot_over(1, 3, 3, q - 1, q) && mwr_boot_over(1, 3, 3, q, q) && !mwr_boot_over(0, 44, 44, q - 1, q) && mwr_boot_over(0, 44, 44, q, q), "the loop ended, or 44 files, and 5 s of quiet");
    CHECK(!mwr_boot_over(1, 44, 43, 4 * q - 1, q) && mwr_boot_over(1, 44, 43, 4 * q, q), "a block never freed: 20 s");
    CHECK(!mwr_boot_over(0, 43, 43, 12 * q - 1, q) && mwr_boot_over(0, 43, 43, 12 * q, q), "a load that ended early: 60 s");
}
int main(void) {
    PG = (uint64_t)getpagesize(); const char *d = getenv("TMPDIR");
    t_switch(); t_ranges(); t_cut(); t_grow(); t_blocks(); t_file(d && *d ? d : "/tmp"); t_full(); t_end();
    printf("t_android_mewg_ram: %d checks, %d failed\n", g_checks, g_fail); return g_fail != 0;
}
