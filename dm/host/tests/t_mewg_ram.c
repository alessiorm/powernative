// Mewgenics' memory saving at its gates (android/mewg_ram.c) on a heap and an image made here. Off, the gates change no register and no byte. On, the whole pages of the load
// buffer and of a block the unpack gate saw at the same size are given back and nothing beside them; a size that differs, an address outside the heap or a block never seen drops
// nothing; w3 and w8 are cleared at the parse gates only; a bitmap keeps its bytes in the file, or is left to the next pass when the file does not take it; a pass during the boot
// set leaves the live block, the load buffer and a warm part, waits while a file is loaded and stops at the swap floor. The boot set ends after the job gate or 44 files, a load
// that ends early after a longer time, never while the app is suspended; then one last pass, which gives up when swap stays short, and the thread is gone; a later bitmap stays. A
// pack without the gates, another word at the parse gates and another build leave all off; another game's start is silent. Each case in a process of its own. Linux only.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include "hle.h"
static const char *t_id = "04009B802881A000";
#undef DM_GAME_ID
#define DM_GAME_ID t_id
#include <sys/mman.h>
#include <sys/sysinfo.h>
static void (*on_drop)(uint64_t a);
static int t_madvise(void *a, size_t n, int advice) { if (on_drop && advice == MADV_DONTNEED) on_drop((uintptr_t)a); return madvise(a, n, advice); }
static int g_no_thread;   // a case that calls the passes itself: the page-out thread is not started
static void *(*g_thread)(void *); static _Atomic int g_ended, g_susp;
static void *t_thread(void *p) { g_thread(p); atomic_store(&g_ended, 1); return NULL; }
static int t_create(pthread_t *t, const pthread_attr_t *a, void *(*f)(void *), void *p) { static pthread_t none; if (g_no_thread) { *t = none; return 0; } g_thread = f; return pthread_create(t, a, t_thread, p); }
static int t_detach(pthread_t t) { return g_no_thread ? 0 : pthread_detach(t); }
static _Atomic uint64_t g_swap = 4ull << 30;   // the free swap the host sees
static int t_sysinfo(struct sysinfo *i) { memset(i, 0, sizeof *i); i->mem_unit = 1; i->freeswap = atomic_load(&g_swap); return 0; }
int dm_guest_suspended(void) { return atomic_load(&g_susp); }
#define sysinfo(i) t_sysinfo(i)
#define madvise t_madvise
#define pthread_create t_create
#define pthread_detach t_detach
#include "../android/mewg_ram.c"
#undef sysinfo
#undef madvise
#undef pthread_create
#undef pthread_detach
#include <assert.h>
#include <sys/wait.h>

static module_t mods[1];
module_t *g_mod = mods; int g_nmod;
static void (*cb[OBS_MAX])(uint64_t *, int);
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) { assert(id > 0 && id < OBS_MAX); cb[id] = fn; }
static uint8_t *H, *IMG; static uint64_t P;
enum { HP = 256 };
void dm_guest_heap_range(uint64_t *b, size_t *n) { *b = (uintptr_t)H; *n = HP * P; }

static void image(void) {
    IMG = mmap(NULL, 0xab2000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); assert(IMG != MAP_FAILED);
    for (int i = 0; i < NSITE; i++) *(uint32_t *)(IMG + g_site[i]) = 0x14000100;
    for (size_t i = 0; i < sizeof g_near / sizeof *g_near; i++) *(uint32_t *)(IMG + g_near[i].off) = g_near[i].word;
    strcpy(mods[0].name, "main"); strcpy(mods[0].build_id, k_mewg_ram); mods[0].base = IMG; g_nmod = 1;
    P = (uint64_t)getpagesize(); H = mmap(NULL, HP * P, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); assert(H != MAP_FAILED); memset(H, 0x77, HP * P);
}
static void start2(const char *sw, const char *level) { if (sw) setenv("DM_MEWG_RAM", sw, 1); if (level) setenv("DM_VK_RAM_SAVER", level, 1); dm_mewg_ram_start(); }
static void start(void) { image(); start2(NULL, "1"); assert(g_on); g_file.keep = 0; }   // (the disk's reserve is t_android_mewg_ram.c's)
static int is(uint64_t a, uint64_t b, uint8_t v) { for (uint64_t i = a; i < b; i++) if (H[i] != v) return 0; return 1; }
static uint64_t R[31];
static void gate(int site) { uint64_t o[31]; memcpy(o, R, sizeof o); cb[OBS_MEWG_RAM](R, site); for (int i = 0; i < 31; i++) if (!(site == SITE_LATER && i == 3) && !(site >= SITE_JOBS_A && i == 8)) assert(R[i] == o[i]); }
static uint64_t loadp; static uint8_t frame[64];
static void unpack(uint64_t blk, uint32_t n, uint64_t buf, uint32_t got, uint32_t cap) {
    memset(R, 0, sizeof R); loadp = buf; memcpy(frame + 32 - 0x18, &n, 4);
    R[0] = blk; R[21] = got; R[23] = cap; R[24] = (uintptr_t)&loadp; R[29] = (uintptr_t)frame + 32; gate(SITE_UNPACKED);
}
static void free_gate(uint64_t blk, uint32_t n) { static uint32_t s[8]; s[1] = n; memset(R, 0, sizeof R); R[8] = blk; R[19] = (uintptr_t)s; gate(SITE_FREE); }
static void bmp(uint64_t blk, uint32_t n) { static uint64_t rec[8]; rec[4] = blk; memset(R, 0, sizeof R); R[20] = (uintptr_t)rec; R[21] = n; gate(SITE_BITMAP); }
#define A(p, o) ((uintptr_t)H + (p) * P + (o))
#define C(x) atomic_load(&g_c.x)

static void whole_run(void) {   // every gate once: load buffer pages 0..9, block 20..39, bitmap 60..99
    unpack(A(20, 16), (uint32_t)(19 * P), A(0, 32), (uint32_t)(8 * P), (uint32_t)(10 * P));
    free_gate(A(20, 16), (uint32_t)(19 * P)); bmp(A(60, 16), (uint32_t)(39 * P));
    memset(R, 0, sizeof R); R[3] = 1; gate(SITE_LATER); R[8] = 44; gate(SITE_JOBS_A);
}
static void off(void) { image(); start2(NULL, NULL); whole_run(); assert(!g_on && is(0, HP * P, 0x77) && R[3] == 1 && R[8] == 44 && !C(unpacked)); }
static void dropped(void) {
    start(); whole_run();
    assert(is(0, P, 0x77) && is(P, 8 * P, 0) && is(8 * P, 21 * P, 0x77) && is(21 * P, 39 * P, 0) && is(39 * P, HP * P, 0x77) && C(dropped.b) == (7 + 18) * P);
    assert(R[3] == 0 && R[8] == 0); R[8] = 44; gate(SITE_JOBS_B); assert(R[8] == 0);
}
static void refused(void) {
    start();
    free_gate(A(20, 0), (uint32_t)(10 * P)); assert(C(size_bad) == 1);                                                                  // never unpacked
    unpack(A(20, 0), (uint32_t)(10 * P), A(0, 0), 0, 1 << 20); free_gate(A(20, 0), (uint32_t)(11 * P)); assert(C(size_bad) == 3);         // nothing read; another size
    unpack(A(20, 0), (uint32_t)(10 * P), A(0, 0), 2 << 20, 1 << 20); assert(C(size_bad) == 4);                                          // more read than the buffer holds
    unpack(A(HP - 2, 0), (uint32_t)(4 * P), A(HP - 1, 0), (uint32_t)(2 * P), 1 << 30); free_gate(A(HP - 2, 0), (uint32_t)(4 * P)); assert(C(range_bad) == 2);   // past the heap
    unpack(0, 0, A(0, 0), 0, 1 << 20); assert(is(0, HP * P, 0x77) && !C(dropped.n));                                                    // a failed unpack
}
static void in_the_file(void) {
    start(); assert(g_file.fd >= 0);
    for (uint64_t i = 60 * P; i < 100 * P; i++) H[i] = (uint8_t)(i * 7);
    bmp(A(60, 16), (uint32_t)(39 * P)); assert(C(file.b) == 38 * P && !C(file_not.n));
    for (uint64_t i = 60 * P; i < 100 * P; i++) assert(H[i] == (uint8_t)(i * 7));
    bmp(A(120, 0), 100); usleep(100000); assert(C(file.n) == 1 && !C(file_not.n) && !C(out.n));   // a small one stays
}
static void silent(int want) {   // RAM saver on and yet all off: what the start writes to the log is nothing (0) or a line
    char f[] = "/tmp/mrlogXXXXXX"; int fd = mkstemp(f), e = dup(2); dup2(fd, 2); start2(NULL, "1"); fflush(stderr); dup2(e, 2); off_t n = lseek(fd, 0, SEEK_END); unlink(f); assert(!g_on && (n > 0) == want);
}
static void no_gates(void) { image(); *(uint32_t *)(IMG + 0xaae480) = 0xaa1303e0; silent(1); }
static void one_parse_gate(void) { image(); *(uint32_t *)(IMG + 0xa48be0) = 0xf90027e0; silent(1); }
static void other_word(void) { image(); *(uint32_t *)(IMG + 0xa48be4) = 0x1400001d; silent(1); }
static void other_build(void) { image(); mods[0].build_id[0] = '3'; silent(1); }
static void other_game(void) { image(); t_id = "0100000000010000"; silent(0); }
static void strong(void) { image(); start2("", "2"); assert(g_on); }
static void off_wins(void) { image(); start2("off", "2"); assert(!g_on); }
static void bad_value(void) { image(); start2("drop", "1"); assert(g_on); }
static void ends(int early) {   // the page-out thread's end: one pass over the whole heap (one step here), and it is gone; well before the time of a load that ended early, or not
    for (int i = 0; i < 500 && !g_ended; i++) usleep(10000);
    assert(g_ended && g_boot_over && C(out.n) + C(out_err) == 1 && (early || mwr_ns() - g_last < 10 * g_quiet_ns));
}
static void not_taken(void) {   // refused by the file: it stays, and the pass after the boot set takes it
    g_quiet_ns = 200000000; bmp(A(60, 0), (uint32_t)(20 * P)); assert(C(file_not.b) == 20 * P && !C(file.n) && !C(out.n)); gate(SITE_JOBS_A); ends(0); assert(C(out.b) == HP * P && is(0, HP * P, 0x77));
}
static void no_space(void) { start(); g_file.cap = 0; not_taken(); }
static void no_file(void) { unsetenv("TMPDIR"); start(); assert(g_file.fd < 0); not_taken(); }
static int64_t pres(uint64_t p, uint64_t q) { return mwr_present(g_pm, A(p, 0), A(q, 0), P); }
static int left(uint64_t p, uint64_t q) { return pres(p, q) <= 64; }   // paged out but for a few: the kernel passes over pages that wait in a CPU's own list
static void early(void) {
    g_no_thread = 1; start(); assert(g_pm >= 0 && pres(0, HP) == HP);
    memset(R, 0, sizeof R); R[3] = 1; gate(SITE_LATER); assert(g_loading);
    atomic_store(&g_boot_over, 1); early_pass(); assert(pres(0, HP) == HP && !C(out.n)); atomic_store(&g_boot_over, 0);   // a file is being loaded: nothing goes
    unpack(A(20, 16), (uint32_t)(19 * P), A(0, 32), (uint32_t)P, (uint32_t)(10 * P)); assert(!g_loading);              // block pages 20..39, load buffer 0..10
    early_pass(); assert(C(passes) == 2 && !C(out_err) && C(out.b) == (9 + HP - 40) * P);
    int swaps = pres(100, HP) < HP - 100;   // (without swap the advice does nothing)
    assert(pres(0, 11) == 11 && pres(20, 40) == 20);   // what is in use stays
    if (!swaps) { printf("t_mewg_ram: early: no swap here, the rest skipped\n"); assert(is(0, HP * P, 0x77)); return; }
    assert(left(40, HP));
    for (uint64_t i = 100; i < 110; i++) H[i * P] = 0x77;   // the game's working set comes back
    free_gate(A(20, 16), (uint32_t)(19 * P));
    madvise(H, 11 * P, MADV_DONTNEED); madvise(H + 40 * P, 60 * P, MADV_DONTNEED); madvise(H + 110 * P, (HP - 110) * P, MADV_DONTNEED);
    uint64_t w = C(out.n); early_pass(); assert(C(out.n) == w && pres(100, 110) == 10);   // warm
    memset(H, 0x77, HP * P); early_pass(); assert(C(out.n) == w + 1 && left(40, HP));   // new data in the same part goes
    memset(H, 0x77, HP * P); g_swap = 0; atomic_store(&g_boot_over, 1); g_seen[0] = 0; uint64_t o = C(out.n); early_pass(); assert(C(out.n) == o && pres(40, 240) == 200);
    assert(is(40 * P, HP * P, 0x77) && is(0, P, 0x77));
}
static void early_due(void) {   // the page-out thread starts a pass by itself: a file parsed and a step of growth, not one of the two
    g_grow = 16 << 20; start(); usleep(200000);
    free_gate(A(20, 0), (uint32_t)P); usleep(200000); assert(!C(passes));
    uint8_t *m = mmap(NULL, 40 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); memset(m, 1, 40 << 20);
    for (int i = 0; i < 300 && !C(passes); i++) usleep(10000);
    assert(C(passes) == 1); usleep(200000); assert(C(passes) == 1 && is(0, HP * P, 0x77));
}
static int g_drops;
static void still_in_use(uint64_t a) { g_drops++; if (a < A(20, 0)) assert(g_loading); else assert(!g_loading && mwr_blk_size(g_blk, A(20, 16)) == 19 * P); }
static void drop_order(void) {   // while pages are being dropped an early pass must still see them as in use
    g_no_thread = 1; start(); on_drop = still_in_use; memset(R, 0, sizeof R); gate(SITE_LATER);
    unpack(A(20, 16), (uint32_t)(19 * P), A(0, 32), (uint32_t)(8 * P), (uint32_t)(10 * P)); assert(!g_loading); free_gate(A(20, 16), (uint32_t)(19 * P));
    assert(g_drops == 2 && !mwr_blk_size(g_blk, A(20, 16)));
}
static void *swap_back(void *a) { (void)a; usleep(300000); atomic_store(&g_swap, 4ull << 30); return NULL; }
static void swap_floor(void) {
    g_no_thread = 1; start(); g_hold_ns = 1000000000; g_swap = 0; pthread_t t; pthread_create(&t, NULL, swap_back, NULL);
    last_pass(); pthread_join(t, NULL); assert(C(holds) == 1 && C(out.n) + C(out_err) == 1);   // it waits, and goes on when there is swap again
    memset(H, 0x77, HP * P); g_swap = 0; uint64_t t0 = mwr_ns(); last_pass(); assert(C(holds) == 2 && C(out.n) + C(out_err) == 1 && pres(0, HP) == HP && mwr_ns() - t0 < 3 * g_hold_ns);   // it gives up
    assert(is(0, HP * P, 0x77));
}
static void no_swap(void) { start(); g_swap = 0; g_hold_ns = 200000000; g_quiet_ns = 50000000; gate(SITE_JOBS_A); for (int i = 0; i < 500 && !g_ended; i++) usleep(10000); assert(g_ended && !C(out.n) && C(holds) == 1); }
static void count_44(void) {
    g_quiet_ns = 400000000; start(); atomic_store(&g_c.freed, 44); atomic_store(&g_c.unpacked, 44); atomic_store(&g_last, mwr_ns()); usleep(150000); assert(!C(out.n)); ends(0); assert(is(0, HP * P, 0x77));
}
static void listed(void) {   // fewer files than 44, the last one not loaded; then a bitmap that comes later
    g_quiet_ns = 400000000; start(); whole_run(); gate(SITE_LATER); assert(g_loading && C(file.n) == 1); gate(SITE_JOBS_B); assert(!g_loading); usleep(150000); assert(!C(out.n)); ends(0);
    bmp(A(120, 0), (uint32_t)(40 * P)); assert(C(file.n) == 1 && !C(file_not.n) && atomic_load(&g_file.next) == 38 * P && is(100 * P, HP * P, 0x77));
}
static void ended_early(void) {   // the load stops inside a file: no early pass, no job gate, and yet an end
    g_grow = 16 << 20; g_quiet_ns = 100000000; start(); free_gate(A(20, 0), (uint32_t)P); memset(R, 0, sizeof R); gate(SITE_LATER); usleep(300000);
    atomic_store(&g_loading, 0); uint8_t *m = mmap(NULL, 40 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); memset(m, 1, 40 << 20); usleep(200000); assert(!C(passes) && !g_boot_over);
    atomic_store(&g_loading, 1); ends(1); assert(!C(passes));
}
static void suspended(void) {
    g_quiet_ns = 100000000; start(); g_susp = 1; gate(SITE_JOBS_A); usleep(600000); assert(!g_boot_over && !C(out.n)); g_susp = 0; ends(1);
}

static int run(const char *n, void (*f)(void)) {
    fflush(stdout); pid_t c = fork(); if (!c) { f(); _exit(0); }
    int st; waitpid(c, &st, 0); int ok = WIFEXITED(st) && !WEXITSTATUS(st); printf("t_mewg_ram: %s %s\n", n, ok ? "ok" : "FAILED"); return !ok;
}
int main(void) {
    int bad = 0;
#define T(f) bad += run(#f, f)
    T(off); T(off_wins); T(strong); T(bad_value); T(other_game); T(other_build); T(no_gates); T(one_parse_gate); T(other_word);
    T(dropped); T(refused); T(in_the_file); T(no_space); T(no_file); T(early); T(early_due); T(drop_order); T(swap_floor); T(no_swap); T(count_44); T(listed);
    T(ended_early); T(suspended);
    return bad != 0;
}
