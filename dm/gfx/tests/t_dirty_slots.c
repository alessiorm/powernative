#include "../nvn/nvn_dirty.h"
#include "../../host/dm.h"
#include <sys/mman.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sched.h>

module_t *g_mod;
int g_nmod;
module_t *module_of(const void *p) { (void)p; return NULL; }
void crash_install(void);

static int g_fail;
#define EXPECT(name, want, got) do { \
    long long want_ = (long long)(want), got_ = (long long)(got); \
    printf("%-52s expected %-4lld → got %-4lld %s\n", name, want_, got_, want_ == got_ ? "✓" : "✗"); \
    if (want_ != got_) g_fail++; \
} while (0)

static void *page_map(void) {
    void *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) { perror("mmap"); exit(2); }
    return p;
}

// Lookup cache (find_span): adjacent pools can share a host page after rounding, and both ranges get a generation on the write fault. Warming the other
// range must not change which range a later lookup selects. GUEST: a quarter host page (the guest's 4 KB on the Mac's 16 KB pages; 1 KB on 4 KB pages)
enum { PROBE = 16 };
enum { ENDS_SOONER, STARTS_LATER };
static void *shared_page_cache(void *arg) {
    int layout = (int)(intptr_t)arg;
    size_t pg = (size_t)getpagesize(), guest = pg / 4;
    uint8_t *m = mmap(NULL, 4 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m == MAP_FAILED) { perror("mmap"); exit(2); }
    uint8_t *first, *second; const void *second_only; size_t nfirst, nsecond;
    if (layout == STARTS_LATER) { first = m + 2 * pg - guest; nfirst = guest; second = m; nsecond = 2 * pg - guest; second_only = m; }
    else { first = m; nfirst = pg - guest; second = m + pg - guest; nsecond = 2 * pg; second_only = m + pg; }
    nvn_dirty_add_range(first, nfirst);
    const void *first_range = nvn_dirty_span(first, PROBE);   // looked up before its neighbour exists
    nvn_dirty_add_range(second, nsecond);
    uint64_t stamp = nvn_dirty_now();
    nvn_dirty_protect(first, PROBE);
    const void *other = nvn_dirty_span(second_only, pg);
    first[0] = 7;
    printf("lookup cache, shared page (%s):\n", layout == STARTS_LATER ? "earlier range starts later" : "earlier range ends sooner");
    EXPECT("warmed a different containing range", 1, first_range != other);
    EXPECT("cached lookup still sees the write", 1, nvn_dirty_since(first, PROBE, stamp));
    EXPECT("cached lookup keeps the first containing range", 1, nvn_dirty_span(first, PROBE) == first_range);
    EXPECT("the kept sibling also sees a shared-page write", 1, nvn_dirty_since_span(other, first, PROBE, stamp));
    nvn_dirty_protect(first, PROBE);
    stamp = nvn_dirty_now();
    nvn_dirty_remove_range(first);
    EXPECT("retiring one range stamps its surviving sibling", 1, nvn_dirty_since_span(other, first, PROBE, stamp));
    nvn_dirty_remove_range(second);
    munmap(m, 4 * pg);
    return NULL;
}
// Another thread's cached selection of a later range is dropped when an earlier slot is reused by a pool that holds the span
typedef struct { const void *probe, *want; _Atomic int phase; int matched; } reuse_t;
static void *reuse_reader(void *arg) {
    reuse_t *t = arg;
    nvn_dirty_span(t->probe, PROBE);   // warm while only the later slot holds the span
    atomic_store(&t->phase, 1);
    while (atomic_load(&t->phase) != 2) usleep(100);
    t->matched = nvn_dirty_span(t->probe, PROBE) == t->want;
    return NULL;
}
static void cache_slot_reuse(void) {
    size_t pg = (size_t)getpagesize(), guest = pg / 4;
    uint8_t *m = mmap(NULL, 4 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m == MAP_FAILED) { perror("mmap"); exit(2); }
    uint8_t *later = m + 2 * pg;
    nvn_dirty_add_range(m, pg);
    nvn_dirty_add_range(later, 2 * pg);
    const void *first_slot = nvn_dirty_span(m, PROBE), *later_slot = nvn_dirty_span(later, 2 * pg);
    nvn_dirty_remove_range(m);
    uint8_t *repl = later + guest;
    reuse_t t = { .probe = repl, .want = first_slot };
    pthread_t th; if (pthread_create(&th, NULL, reuse_reader, &t)) exit(2);
    while (atomic_load(&t.phase) != 1) usleep(100);
    nvn_dirty_add_range(repl, pg - guest);   // takes the earlier slot, overlapping the reader's cached range
    atomic_store(&t.phase, 2);
    pthread_join(th, NULL);
    EXPECT("slot reuse drops another thread's cached selection", 1, t.matched);
    EXPECT("the reused earlier slot is the first match", 1, nvn_dirty_span(repl, PROBE) == first_slot);
    nvn_dirty_remove_range(repl);
    EXPECT("retiring a cached match falls back to the remaining range", 1, nvn_dirty_span(repl, PROBE) == later_slot);
    nvn_dirty_remove_range(later);
    munmap(m, 4 * pg);
}

// Host pre-write cache (prep_write): each thread keeps the window between the nearest ranges its last scans missed. A host write through a system call (a disk read into
// guest memory) gets EFAULT, not a fault the handler sees, while a page is still read-only: that is what a wrong cache answer would do to the game
static int sys_writable(void *p) {
    int fd[2]; if (pipe(fd)) { perror("pipe"); exit(2); }
    char c = 1; int ok = write(fd[1], &c, 1) == 1 && read(fd[0], p, 1) == 1;
    close(fd[0]); close(fd[1]);
    return ok;
}
static uint64_t preps(void) { uint64_t f, p; nvn_dirty_stats(&f, &p); return p; }
static uint64_t faults(void) { uint64_t f, p; nvn_dirty_stats(&f, &p); return f; }
static uint8_t *map_pages(size_t n) {
    uint8_t *m = mmap(NULL, n * (size_t)getpagesize(), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m == MAP_FAILED) { perror("mmap"); exit(2); }
    return m;
}
// Gaps before, between and after the pools are cached as misses on one thread; pools registered over them on another thread must drop those answers
typedef struct { uint8_t *gap[3]; _Atomic int phase; uint64_t warm_preps, preps; int writable; } gaps_t;
static void *gaps_writer(void *arg) {
    gaps_t *t = arg;
    uint64_t p0 = preps();
    for (int round = 0; round < 2; round++) for (int g = 0; g < 3; g++) dm_guest_write_prepare(t->gap[g], PROBE);   // the second round answers from the cache
    t->warm_preps = preps() - p0;
    atomic_store(&t->phase, 1);
    while (atomic_load(&t->phase) != 2) usleep(100);
    p0 = preps(); t->writable = 0;
    for (int g = 0; g < 3; g++) { dm_guest_write_prepare(t->gap[g], PROBE); t->writable += sys_writable(t->gap[g]); }
    t->preps = preps() - p0;
    return NULL;
}
static void prep_cache_gaps(void) {
    size_t pg = (size_t)getpagesize();
    uint8_t *m = map_pages(8);
    nvn_dirty_add_range(m + 2 * pg, pg);
    nvn_dirty_add_range(m + 5 * pg, pg);
    gaps_t t = { .gap = { m, m + 3 * pg, m + 7 * pg } };
    pthread_t th; if (pthread_create(&th, NULL, gaps_writer, &t)) exit(2);
    while (atomic_load(&t.phase) != 1) usleep(100);
    for (int g = 0; g < 3; g++) { nvn_dirty_add_range(t.gap[g], pg); nvn_dirty_protect(t.gap[g], pg); }
    uint64_t stamp = nvn_dirty_now();
    atomic_store(&t.phase, 2);
    pthread_join(th, NULL);
    printf("pre-write cache, gaps:\n");
    EXPECT("writes into gaps release nothing", 0, t.warm_preps);
    EXPECT("pools added over cached gaps: each page released", 3, t.preps);
    EXPECT("pools added over cached gaps: writable", 3, t.writable);
    int dirty = 0; for (int g = 0; g < 3; g++) dirty += nvn_dirty_since(t.gap[g], PROBE, stamp);
    EXPECT("pools added over cached gaps: stamped", 3, dirty);
    for (int g = 0; g < 3; g++) nvn_dirty_remove_range(t.gap[g]);
    nvn_dirty_remove_range(m + 2 * pg); nvn_dirty_remove_range(m + 5 * pg);
    munmap(m, 8 * pg);
}
// One range met: the cached range's pages are released again after a new protection, and only those the span covers
static void *prep_cache_hit(void *arg) {
    (void)arg;
    size_t pg = (size_t)getpagesize();
    uint8_t *m = map_pages(8), *r = m, *nb = m + 6 * pg;
    nvn_dirty_add_range(r, 4 * pg);
    nvn_dirty_add_range(nb, pg);
    nvn_dirty_protect(r, 4 * pg);
    printf("pre-write cache, one range:\n");
    uint64_t p0 = preps();
    dm_guest_write_prepare(r, PROBE);
    EXPECT("first write: one page released", 1, preps() - p0);
    EXPECT("first write: writable", 1, sys_writable(r));
    EXPECT("a page the write did not cover stays read-only", 0, sys_writable(r + 2 * pg));
    p0 = preps(); dm_guest_write_prepare(r + 2 * pg, PROBE);
    EXPECT("cached range, another page: released", 1, preps() - p0);
    EXPECT("cached range, another page: writable", 1, sys_writable(r + 2 * pg));
    nvn_dirty_protect(r, 4 * pg);
    uint64_t stamp = nvn_dirty_now();
    p0 = preps(); dm_guest_write_prepare(r, PROBE);
    EXPECT("protected again: the cached range releases it again", 1, preps() - p0);
    EXPECT("protected again: writable", 1, sys_writable(r));
    EXPECT("protected again: stamped", 1, nvn_dirty_since(r, PROBE, stamp));
    p0 = preps(); dm_guest_write_prepare(m + 4 * pg, PROBE);
    EXPECT("the window past the range releases nothing", 0, preps() - p0);
    EXPECT("and leaves the range read-only", 0, sys_writable(r + pg));
    p0 = preps(); dm_guest_write_prepare(r + pg, PROBE);   // the gap's window, newest in the cache, starts where the range ends
    EXPECT("the range below that window: released", 1, preps() - p0);
    p0 = preps(); dm_guest_write_prepare(r + 4 * pg - 8, 16);
    EXPECT("a span from the range's last page into the window", 1, preps() - p0);
    EXPECT("its last page writable", 1, sys_writable(r + 4 * pg - 1));
    nvn_dirty_remove_range(r); nvn_dirty_remove_range(nb);
    munmap(m, 8 * pg);
    return NULL;
}
// A cached window ends where a neighbour starts: a span reaching into a neighbour that overlaps the cached range must be scanned and release both
static void *prep_cache_neighbour(void *arg) {
    (void)arg;
    size_t pg = (size_t)getpagesize();
    uint8_t *m = map_pages(4), *o = m + 2 * pg;
    nvn_dirty_add_range(m, 3 * pg);
    nvn_dirty_add_range(o, 2 * pg);
    const void *ospan = nvn_dirty_span(o, 2 * pg);
    nvn_dirty_protect(m, 3 * pg);
    nvn_dirty_protect(o, 2 * pg);
    uint64_t stamp = nvn_dirty_now();
    printf("pre-write cache, overlapping neighbour:\n");
    uint64_t p0 = preps(); dm_guest_write_prepare(m, pg);   // caches the first range, its window ending where the neighbour starts
    EXPECT("warm: one page released", 1, preps() - p0);
    p0 = preps(); dm_guest_write_prepare(m + pg, 2 * pg);
    EXPECT("span into the neighbour: both ranges' pages released", 3, preps() - p0);
    EXPECT("the neighbour's first page stamped", 1, nvn_dirty_since_span(ospan, o, pg, stamp));
    EXPECT("the neighbour's last page still read-only", 0, sys_writable(o + pg));
    nvn_dirty_remove_range(m); nvn_dirty_remove_range(o);
    munmap(m, 4 * pg);
    return NULL;
}
// A shared page meets two ranges: never cached as one, so every write releases both
static void *prep_cache_shared(void *arg) {
    (void)arg;
    size_t pg = (size_t)getpagesize(), guest = pg / 4;
    uint8_t *m = map_pages(4), *pa = m, *pb = m + pg - guest;
    nvn_dirty_add_range(pa, pg - guest);
    nvn_dirty_add_range(pb, 2 * pg);
    const void *pbspan = nvn_dirty_span(pb, 2 * pg);
    printf("pre-write cache, shared page:\n");
    int both = 0, dirty = 0;
    for (int round = 0; round < 3; round++) {
        nvn_dirty_protect(pb, 2 * pg);
        uint64_t stamp = nvn_dirty_now(), p0 = preps();
        dm_guest_write_prepare(pa, 0x20);
        both += (preps() - p0) == 2; dirty += nvn_dirty_since_span(pbspan, pb, PROBE, stamp);
    }
    EXPECT("three writes: each releases both ranges' page", 3, both);
    EXPECT("three writes: the other range stamped each time", 3, dirty);
    EXPECT("the other range's own page stays read-only", 0, sys_writable(pb + pg));
    nvn_dirty_remove_range(pa); nvn_dirty_remove_range(pb);
    munmap(m, 4 * pg);
    return NULL;
}
// Another thread's cached range is dropped when an earlier slot is reused by a pool sharing its page: the write must release both
typedef struct { uint8_t *probe; _Atomic int phase; uint64_t preps; } prep_reuse_t;
static void *prep_reuse_writer(void *arg) {
    prep_reuse_t *t = arg;
    dm_guest_write_prepare(t->probe, PROBE);   // cached while only the later slot holds it
    atomic_store(&t->phase, 1);
    while (atomic_load(&t->phase) != 2) usleep(100);
    uint64_t p0 = preps(); dm_guest_write_prepare(t->probe, PROBE); t->preps = preps() - p0;
    return NULL;
}
static void prep_cache_slot_reuse(void) {
    size_t pg = (size_t)getpagesize(), guest = pg / 4;
    uint8_t *m = map_pages(4), *later = m + 2 * pg, *repl = later + guest;
    nvn_dirty_add_range(m, pg);
    nvn_dirty_add_range(later, 2 * pg);
    const void *later_slot = nvn_dirty_span(later, 2 * pg);
    nvn_dirty_remove_range(m);
    prep_reuse_t t = { .probe = repl };
    pthread_t th; if (pthread_create(&th, NULL, prep_reuse_writer, &t)) exit(2);
    while (atomic_load(&t.phase) != 1) usleep(100);
    nvn_dirty_add_range(repl, pg - guest);   // takes the earlier slot, sharing the cached range's first page
    nvn_dirty_protect(repl, PROBE);
    uint64_t stamp = nvn_dirty_now();
    atomic_store(&t.phase, 2);
    pthread_join(th, NULL);
    printf("pre-write cache, slot reuse:\n");
    EXPECT("slot reuse drops another thread's cached range", 2, t.preps);
    EXPECT("the reused slot's pool stamped", 1, nvn_dirty_since(repl, PROBE, stamp));
    EXPECT("the cached range stamped", 1, nvn_dirty_since_span(later_slot, repl, PROBE, stamp));
    nvn_dirty_remove_range(repl); nvn_dirty_remove_range(later);
    munmap(m, 4 * pg);
}
// Stress: one thread protects its own pools and writes them through the host while another registers, protects (shared pages too) and retires pools around them.
// Every host write must find its pages writable, so the direct write after it never faults. The writer also writes into the churning pools, whose slots are reused under it
enum { STRESS_POOLS = 16, STRESS_CHURN = 32, STRESS_ITERS = 1000 };
typedef struct { uint8_t *mine, *churn; _Atomic int done; int missed; } stress_t;
static void *stress_writer(void *arg) {
    stress_t *t = arg;
    size_t pg = (size_t)getpagesize();
    unsigned seed = 1;
    for (int i = 0; i < STRESS_ITERS; i++) {
        uint8_t *pool = t->mine + (size_t)(i % STRESS_POOLS) * 3 * pg;   // two pages, then a page no pool holds
        nvn_dirty_protect(pool, 2 * pg);
        seed = seed * 1103515245u + 12345u;
        uint8_t *p = pool + (seed >> 8) % (2 * pg - PROBE);
        dm_guest_write_prepare(p, PROBE);
        if (!sys_writable(p)) t->missed++;
        ((volatile uint8_t *)p)[0] = (uint8_t)i;
        dm_guest_write_prepare(pool + 2 * pg, PROBE);
        dm_guest_write_prepare(t->churn + (seed >> 4) % ((size_t)STRESS_CHURN * pg - PROBE), PROBE);   // unchecked: that pool may be retired meanwhile
    }
    atomic_store(&t->done, 1);
    return NULL;
}
static void prep_cache_stress(void) {
    size_t pg = (size_t)getpagesize(), guest = pg / 4;
    uint8_t *churn = map_pages(STRESS_CHURN), *mine = map_pages(3 * STRESS_POOLS);
    for (int i = 0; i < STRESS_CHURN; i++) nvn_dirty_add_range(churn + (size_t)i * pg, pg);   // the churning pools take the earlier slots
    for (int i = 0; i < STRESS_POOLS; i++) nvn_dirty_add_range(mine + (size_t)i * 3 * pg, 2 * pg);
    for (int i = 0; i < STRESS_CHURN; i++) nvn_dirty_remove_range(churn + (size_t)i * pg);
    stress_t t = { .mine = mine, .churn = churn };
    uint64_t f0 = faults();
    pthread_t th; if (pthread_create(&th, NULL, stress_writer, &t)) exit(2);
    int rounds = 0;
    while (!atomic_load(&t.done)) {
        for (int i = 0; i + 1 < STRESS_CHURN; i += 2) {   // two pools sharing a page: protecting either goes through the shared path
            uint8_t *a = churn + (size_t)i * pg, *b = a + pg - guest;
            nvn_dirty_add_range(a, pg - guest); nvn_dirty_add_range(b, pg + guest);
            nvn_dirty_protect(b, pg + guest); nvn_dirty_protect(a, PROBE);
            sched_yield();   // the writer takes the same mutex to protect: let it in
        }
        for (int i = 0; i + 1 < STRESS_CHURN; i += 2) { uint8_t *a = churn + (size_t)i * pg; nvn_dirty_remove_range(a); nvn_dirty_remove_range(a + pg - guest); sched_yield(); }
        rounds++;
    }
    pthread_join(th, NULL);
    printf("pre-write cache, stress (%d churn rounds):\n", rounds);
    EXPECT("host writes into protected pools: none still read-only", 0, t.missed);
    EXPECT("direct writes after them: no fault", 0, faults() - f0);
    for (int i = 0; i < STRESS_POOLS; i++) nvn_dirty_remove_range(mine + (size_t)i * 3 * pg);
    munmap(churn, STRESS_CHURN * pg); munmap(mine, 3 * STRESS_POOLS * pg);
}
// Blocks: a span cached page by page is widened to its block once blocks start, reaching a neighbour in the same block that the cached window ends at. Last: blocks stay on
static void prep_cache_blocks(void) {
    size_t pg = (size_t)getpagesize(), blkb = 65536, n = 2 * blkb / pg;
    uint8_t *raw = map_pages(n), *blk = (uint8_t *)(((uintptr_t)raw + blkb - 1) & ~(uintptr_t)(blkb - 1)), *s = blk, *nb = blk + 2 * pg;
    nvn_dirty_add_range(s, pg);
    nvn_dirty_add_range(nb, 2 * pg);
    dm_guest_write_prepare(s, PROBE);   // cached page by page: the small pool, its window ending at the neighbour
    printf("pre-write cache, blocks:\n");
    EXPECT("blocks of 64 KiB", blkb, nvn_dirty_block_at_least(blkb));
    nvn_dirty_protect(nb, 2 * pg);
    uint64_t stamp = nvn_dirty_now(), p0 = preps();
    dm_guest_write_prepare(s, PROBE);
    EXPECT("the write's block covers the neighbour: its pages released", 2, preps() - p0);
    EXPECT("the neighbour stamped", 1, nvn_dirty_since(nb, 2 * pg, stamp));
    EXPECT("the neighbour writable", 1, sys_writable(nb + pg));
    nvn_dirty_remove_range(s); nvn_dirty_remove_range(nb);
    munmap(raw, n * pg);
}

static void range_generations(void) {
    size_t pg = (size_t)sysconf(_SC_PAGESIZE), len = 128 * pg;
    uint8_t *m = mmap(NULL, 2 * len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m == MAP_FAILED) exit(2);
    nvn_dirty_add_range(m, len);
    nvn_dirty_add_range(m + len, len);
    const void *span = nvn_dirty_span(m, len);
    // Leave a gap so fault_run cannot release both ends in a single protection run.
    nvn_dirty_protect(m, pg);
    nvn_dirty_protect(m + len - pg, pg);
    nvn_dirty_protect(m + len, len);
    uint64_t stamp = nvn_dirty_now();
    ((volatile uint8_t *)m)[len] = 1;
    size_t lo, hi;
    EXPECT("other range leaves span clean", 0, nvn_dirty_since_span(span, m, len, stamp));
    EXPECT("other range leaves bounds clean", 0, nvn_dirty_bounds_since(span, m, len, stamp, &lo, &hi));
    ((volatile uint8_t *)m)[len - 1] = 2;
    EXPECT("last page is dirty", 1, nvn_dirty_since_span(span, m, len, stamp));
    EXPECT("first page is still clean", 0, nvn_dirty_since_span(span, m, pg, stamp));
    EXPECT("last page in bounds", 1, nvn_dirty_bounds_since(span, m, len, stamp, &lo, &hi));
    EXPECT("end of range", len, hi);
    stamp = nvn_dirty_now();
    nvn_dirty_remove_range(m);
    nvn_dirty_add_range(m, len);
    EXPECT("registration after stamp", 1, nvn_dirty_since_span(span, m, len, stamp));
    nvn_dirty_remove_range(m);
    nvn_dirty_remove_range(m + len);
    munmap(m, 2 * len);
}

int main(void) {
    crash_install();
    range_generations();

    for (int i = 0; i < 65; i++) {
        void *p = page_map();
        nvn_dirty_add_range(p, 4096);
        nvn_dirty_remove_range(p);
        munmap(p, 4096);
    }

    void *reused = page_map();
    nvn_dirty_add_range(reused, 4096);
    nvn_dirty_protect(reused, 4096);
    uint64_t stamp = nvn_dirty_now();
    ((volatile uint8_t *)reused)[0] = 1;
    EXPECT("after 65 pool destroys in total, a write to a new pool is dirty", 1, nvn_dirty_since(reused, 4096, stamp));
    nvn_dirty_remove_range(reused);
    munmap(reused, 4096);

    // A pool destroyed and another registered over the same memory (the same slot): the new pool's data was written while the memory was in no pool, so no page fault and no
    // generation saw it, and the generations start again at 0. A stamp from the old pool's time must count as written (born): a caller's kept handle (nvn_dirty_span) outlives its pool
    void *again = page_map();
    nvn_dirty_add_range(again, 4096);
    nvn_dirty_protect(again, 4096);
    stamp = nvn_dirty_now();
    const void *kept = nvn_dirty_span(again, 4096);
    EXPECT("a protected pool not written: clean", 0, nvn_dirty_since_span(kept, again, 4096, stamp));
    nvn_dirty_remove_range(again);
    ((volatile uint8_t *)again)[0] = 3;   // the next pool's data, written with no pool registered: no fault
    nvn_dirty_add_range(again, 4096);
    EXPECT("same memory, a new pool: an older stamp is dirty", 1, nvn_dirty_since(again, 4096, stamp));
    EXPECT("the same, through the handle kept from the old pool", 1, nvn_dirty_since_span(kept, again, 4096, stamp));
    { size_t lo = 1, hi = 0; EXPECT("the same, as written bounds: all of it", 1, nvn_dirty_bounds_since(kept, again, 4096, stamp, &lo, &hi) && lo == 0 && hi == 4096); }
    uint64_t stamp2 = nvn_dirty_now();
    EXPECT("a stamp taken after the new pool's registration: clean", 0, nvn_dirty_since(again, 4096, stamp2));
    nvn_dirty_remove_range(again);
    munmap(again, 4096);

    void *live[300];
    for (int i = 0; i < 300; i++) {
        live[i] = page_map();
        nvn_dirty_add_range(live[i], 4096);
    }
    void *overflow = live[299];
    nvn_dirty_protect(overflow, 4096);
    stamp = nvn_dirty_now();
    ((volatile uint8_t *)overflow)[0] = 2;
    EXPECT("pools beyond the live limit are conservatively dirty", 1, nvn_dirty_since(overflow, 4096, stamp));
    for (int i = 0; i < 300; i++) {
        nvn_dirty_remove_range(live[i]);
        munmap(live[i], 4096);
    }

    // More pools alive at once than the table's fixed 4,096 slots used to hold (Breath of the Wild reaches 4,006 in its first shrine): the table grows, and the last pool is still tracked
    enum { NMANY = 5000 };
    void **many = malloc(NMANY * sizeof *many);
    for (int i = 0; i < NMANY; i++) { many[i] = page_map(); nvn_dirty_add_range(many[i], 4096); }
    void *last = many[NMANY - 1];
    EXPECT("5000 live pools: the last one is tracked", 1, nvn_dirty_tracked(last, 4096));
    nvn_dirty_protect(last, 4096);
    stamp = nvn_dirty_now();
    EXPECT("pool 5000 not written after protect: clean", 0, nvn_dirty_since(last, 4096, stamp));
    ((volatile uint8_t *)last)[0] = 5;
    EXPECT("pool 5000 written by the game: dirty", 1, nvn_dirty_since(last, 4096, stamp));
    for (int i = 0; i < NMANY; i++) { nvn_dirty_remove_range(many[i]); munmap(many[i], 4096); }
    free(many);

    // Adjacent pools sharing a host page (pools are 4 KB aligned, host pages 16 KB): the first page of SMBW's ASTC texture pool is shared with a small preceding pool, and was judged untracked and re-uploaded on every use
    size_t pg = (size_t)getpagesize();
    uint8_t *blk = mmap(NULL, 4 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (blk == MAP_FAILED) { perror("mmap"); exit(2); }
    uint8_t *pa = blk, *pb = blk + pg - pg / 4;           // pool A covers the start of page 0, pool B starts in the last quarter of page 0
    size_t na = pg - pg / 4, nb = 2 * pg, tex = pg + 0x800;   // the texture in B spans the shared page and the next one
    nvn_dirty_add_range(pa, na);
    nvn_dirty_add_range(pb, nb);
    EXPECT("texture in the later of two page-sharing pools is tracked", 1, nvn_dirty_tracked(pb, tex));
    nvn_dirty_protect(pb, tex);
    stamp = nvn_dirty_now();
    EXPECT("page-sharing texture not written after protect: clean", 0, nvn_dirty_since(pb, tex, stamp));
    pb[0x10] = 3;
    EXPECT("game writes B's part of the shared page: B's texture dirty", 1, nvn_dirty_since(pb, tex, stamp));
    nvn_dirty_protect(pb, tex);
    stamp = nvn_dirty_now();
    pa[0x10] = 4;   // same physical page, A's part: the page is read-only, the fault must be claimed through B's range or it is treated as a crash
    EXPECT("game writes A's part of the shared page: B's texture conservatively dirty", 1, nvn_dirty_since(pb, tex, stamp));
    nvn_dirty_protect(pb, tex);
    stamp = nvn_dirty_now();
    dm_guest_write_prepare(pa, 0x20); pa[0x20] = 5;   // the host writes A on behalf of the GPU: the shared page must also release B's protection
    EXPECT("host unprotects the shared page before writing: B's texture dirty", 1, nvn_dirty_since(pb, tex, stamp));
    nvn_dirty_remove_range(pb);
    EXPECT("A still tracked after destroying B (ranges keyed by pool start)", 1, nvn_dirty_tracked(pa, na));
    EXPECT("B no longer tracked after destroying B", 0, nvn_dirty_tracked(pb, tex));
    nvn_dirty_remove_range(pa);
    munmap(blk, 4 * pg);
    for (int layout = ENDS_SOONER; layout <= STARTS_LATER; layout++) {   // each on a new thread, with an empty lookup cache
        pthread_t th; if (pthread_create(&th, NULL, shared_page_cache, (void *)(intptr_t)layout)) exit(2);
        pthread_join(th, NULL);
    }
    cache_slot_reuse();
    {   // each on a new thread, with an empty cache
        void *(*prep_tests[])(void *) = { prep_cache_hit, prep_cache_neighbour, prep_cache_shared };
        for (size_t i = 0; i < sizeof prep_tests / sizeof *prep_tests; i++) {
            pthread_t th; if (pthread_create(&th, NULL, prep_tests[i], NULL)) exit(2);
            pthread_join(th, NULL);
        }
    }
    prep_cache_gaps();
    prep_cache_slot_reuse();
    prep_cache_stress();
    prep_cache_blocks();
    return g_fail != 0;
}
