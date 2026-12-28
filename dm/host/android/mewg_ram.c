// SPDX-License-Identifier: MIT
// Mewgenics (Switch 2), main of build 2b5b50dd34e74ff21c7488a7507523bd: less memory with the launcher's RAM saver, for phones where Android would stop the game in its load.
//
// The game reads its boot set (44 .pswf files) into one load buffer (160 MiB, the largest file), unpacks each into a block of its own (3,750 MiB in all), and only then parses
// them on three threads. The parser copies everything out (3,717 MiB kept: bitmaps, meshes, sprites, fonts) and frees the block. The heap is one anonymous mapping, so the load
// buffer and the freed blocks stay resident, and nearly all of the kept data is not touched for minutes.
//
// Gates (patches.py, OBS_MEWG_RAM; each runs before its original word, on the game thread that owns the memory):
//   0  main+0xaac7a8   one file unpacked: x0 the block, [x29 - 0x18] its size, *x24 the load buffer, w21 the packed bytes in it, w23 its size
//   1  main+0xaae480   the parser is done and about to free the block: x8 the block, [x19 + 4] its size
//   2  main+0xab1d58   one bitmap copied out: [x20 + 0x20] its block, w21 its size; the flags that show it to other code are stored after the gate
//   3  main+0xa48ae0   the boot loop's call of the loader: w3 the "parse later" flag
//   4  main+0xa48b98   the queue of parse jobs, w8 the number of files (just loaded, tested by the next instruction)
//   5  main+0xa48be0   the same on the other path
//
// With RAM saver on (DM_VK_RAM_SAVER 1 or 2; DM_MEWG_RAM=off keeps it off):
//   - each file is parsed right after its unpack on the loading thread (gates 3 to 5: the flag 0, no jobs queued), so one unpacked block is alive at a time
//   - the whole pages of the load buffer (gate 0) and of each block about to be freed (gate 1) are given back at once
//   - each bitmap of 64 KiB or more moves to a private mapping of an unlinked file in TMPDIR (gate 2); one that the file does not take (no space, an error) is paged out with the rest
//   - a thread pages out (MADV_PAGEOUT) what is finished each time it has grown by 256 MiB during the boot set, and the whole heap once after it; then it ends
// Off, nothing starts and each gate returns after one test. The boot set ends some seconds after gate 4 or 5 (one of the two runs, once, when the loop over the files has ended);
// bitmaps that come later stay as they are, so that nothing is written while the game is played.
//
// The passes during the boot set leave out what is still in use: the block being parsed and the load buffer by their addresses, and nothing is paged out while the loading thread
// reads and unpacks (gate 3 to gate 0), as the new block's address is not known before gate 0. A step holds the process's map lock for the time of one madvise, which a bitmap's
// mmap waits for: hence the small step. A part that was paged out before and has few pages back is the game's working set and stays until the last pass. With little free swap the
// page-out waits, so that it does not take the last of what Android itself needs; the last pass gives up after 30 s of it.
//
// What is safe where: pages are discarded or replaced only inside the callback, on the thread that owns the block. The page-out thread only calls MADV_PAGEOUT, which never
// changes a byte, so a range that was freed and reused meanwhile is harmless. The callbacks log and format nothing.
#include "hle.h"
#include "dm.h"
#include "mewg_ram.h"
#include <fcntl.h>
#include <sys/sysinfo.h>

static const char k_mewg_ram[] = "2b5b50dd34e74ff21c7488a7507523bd";   // the build (its name is the row in docs_patches.py)
#define MEWG_RAM_TITLE "04009B802881A000"
enum { SITE_UNPACKED, SITE_FREE, SITE_BITMAP, SITE_LATER, SITE_JOBS_A, SITE_JOBS_B, NSITE };
static const uint32_t g_site[NSITE] = {0xaac7a8, 0xaae480, 0xab1d58, 0xa48ae0, 0xa48b98, 0xa48be0};
static const struct { uint32_t off, word; } g_near[] = {   // the words the parse gates rely on: the flag, the two loads of the count and their tests
    {0xa48adc, 0x52800023}, {0xa48b94, 0xb940ee68}, {0xa48b9c, 0x35000268}, {0xa48bdc, 0xb940ee68}, {0xa48be4, 0x340003a8}};
#define FILE_MIN (64u << 10)          // smaller bitmaps stay (1,089 of 1,820 are larger and hold 1,731 of 1,752 MiB)
#define FILE_CAP (3ull << 30)
#define FILE_KEEP (1ull << 30)        // the disk keeps at least this much free
#define STEP (4ull << 20)             // one madvise of the page-out thread
#define EARLY_STEP (1ull << 20)       // the same during the boot set
#define GROW (256ull << 20)           // so much more finished memory starts a pass during the boot set
#define SWAP_FLOOR (400ull << 20)     // less free swap than this holds the page-out
#define HOLD_NS 30000000000ull        // so long in all in the last pass, which then ends

static int g_on;                      // set before the game's first instruction
static uint64_t g_pg, g_grow = GROW, g_floor = SWAP_FLOOR, g_hold_ns = HOLD_NS, g_quiet_ns = MWR_QUIET_NS;
static mwr_blk g_blk[MWR_BLK];
static mwr_file g_file;
static _Atomic int g_boot_over, g_listed, g_loading;         // g_listed: the loop over the files has ended (gate 4 or 5); g_loading: gate 3 to gate 0
static _Atomic uint64_t g_load_lo, g_load_hi;                // the load buffer
static _Atomic uint64_t g_last;       // the last gate (ns), 0 before the first
static uint8_t g_seen[16384];         // the page-out thread's: the heap's early steps that were paged out before
static mwr_quiet g_quiet;             // the same
static int g_pm = -1;
typedef struct { _Atomic uint64_t n, b; } tally;   // times, bytes
static struct {
    tally dropped, out, file, file_not;
    _Atomic uint64_t unpacked, freed, range_bad, size_bad, blk_full, drop_err, out_err, errno_last, holds, passes;
} g_c;
static inline void add(tally *t, uint64_t b) { atomic_fetch_add_explicit(&t->n, 1, memory_order_relaxed); atomic_fetch_add_explicit(&t->b, b, memory_order_relaxed); }
static inline void inc(_Atomic uint64_t *c) { atomic_fetch_add_explicit(c, 1, memory_order_relaxed); }

// ---------- The gates ----------
static int in_heap(uint64_t a, uint64_t n) {
    uint64_t b; size_t len; dm_guest_heap_range(&b, &len);
    if (mwr_inside(a, n, b, len)) return 1;
    inc(&g_c.range_bad); return 0;
}
static void drop(uint64_t a, uint64_t n) {
    uint64_t lo, hi;
    if (!in_heap(a, n) || !mwr_inner(a, n, g_pg, &lo, &hi)) return;
    if (madvise((void *)(uintptr_t)lo, hi - lo, MADV_DONTNEED)) { inc(&g_c.drop_err); atomic_store(&g_c.errno_last, (uint64_t)errno); return; }
    add(&g_c.dropped, hi - lo);
}
static void to_file(uint64_t a, uint64_t n) {   // (what the file does not take stays in the heap's own pages: the next pass takes it)
    uint64_t lo, hi; int err;
    if (n < FILE_MIN || !in_heap(a, n) || !mwr_inner(a, n, g_pg, &lo, &hi)) return;
    if (g_file.fd < 0) { add(&g_c.file_not, hi - lo); return; }
    int r = mwr_to_file(&g_file, lo, hi - lo, &err);
    if (r == MWR_F_LOST) die("mewg ram: a bitmap's pages could not be mapped again (errno %d)", err);
    if (r != MWR_F_OK) atomic_store(&g_c.errno_last, (uint64_t)err);
    add(r == MWR_F_OK ? &g_c.file : &g_c.file_not, hi - lo);
}
static void unpacked(uint64_t *r) {
    uint64_t block = r[0], buf; uint32_t n, got = (uint32_t)r[21], cap = (uint32_t)r[23];
    memcpy(&n, (void *)(uintptr_t)(r[29] - 0x18), 4); memcpy(&buf, (void *)(uintptr_t)r[24], 8);
    if (block && n) { inc(&g_c.unpacked); if (!mwr_blk_put(g_blk, block, n)) inc(&g_c.blk_full); }
    atomic_store(&g_load_lo, buf & ~(g_pg - 1)); atomic_store(&g_load_hi, (buf + cap + g_pg - 1) & ~(g_pg - 1));
    if (got && got <= cap) drop(buf, got); else inc(&g_c.size_bad);   // nothing reads the packed bytes after the unpack; the next file is read over them
    atomic_store(&g_loading, 0);   // the block is in the table and the load buffer is empty: neither can look like finished memory to an early pass
}
static void freed(uint64_t *r) {
    uint64_t block = r[8]; uint32_t n; memcpy(&n, (void *)(uintptr_t)(r[19] + 4), 4);
    inc(&g_c.freed);
    uint64_t was = mwr_blk_size(g_blk, block);
    if (was && was == n) drop(block, n); else inc(&g_c.size_bad);   // only a block gate 0 saw, at the size the unpack gave it
    if (was) mwr_blk_take(g_blk, block);   // after the drop: until then an early pass must not take its pages for finished ones
}
static void bitmap(uint64_t *r) {
    if (atomic_load(&g_boot_over)) return;
    uint64_t a; uint32_t n = (uint32_t)r[21]; memcpy(&a, (void *)(uintptr_t)(r[20] + 0x20), 8);
    if (a && n) to_file(a, n);
}
static void mewg_ram_gate(uint64_t *r, int site) {
    if (!g_on) return;
    switch (site) {
    case SITE_UNPACKED: unpacked(r); break;
    case SITE_FREE: freed(r); break;
    case SITE_BITMAP: bitmap(r); break;
    case SITE_LATER: atomic_store(&g_loading, 1); r[3] = 0; break;
    case SITE_JOBS_A: case SITE_JOBS_B:   // the job loop is skipped; the code after it loads the count again
        r[8] = 0; atomic_store(&g_listed, 1); atomic_store(&g_loading, 0); break;   // (a last file that could not be read has left g_loading set)
    }
    atomic_store_explicit(&g_last, mwr_ns(), memory_order_relaxed);
}

// ---------- The page-out thread ----------
static void nap(long ns) { struct timespec t = {0, ns}; nanosleep(&t, NULL); }
static uint64_t swap_free(void) { struct sysinfo i; return sysinfo(&i) ? UINT64_MAX : (uint64_t)i.freeswap * (i.mem_unit ? i.mem_unit : 1); }
static int boot_over(void) {   // (the page-out thread's: it adds up the quiet time)
    if (atomic_load(&g_boot_over)) return 1;
    uint64_t last = atomic_load(&g_last), q = mwr_quiet_add(&g_quiet, last, mwr_ns(), dm_guest_suspended());
    if (last && mwr_boot_over(atomic_load(&g_listed), atomic_load(&g_c.unpacked), atomic_load(&g_c.freed), q, g_quiet_ns)) atomic_store(&g_boot_over, 1);
    return atomic_load(&g_boot_over);
}
static int idle(void) { return !atomic_load(&g_last) || g_quiet.ns >= g_quiet_ns; }   // no file is loaded: before the boot set, or a load that ended early
static void rest(long ns) { nap(idle() || dm_guest_suspended() ? 100000000 : ns); }
// Waits while the free swap is under the floor (the bitmaps' file pages wait with the rest). 0 = no more: the boot set is over (boot), or the last pass has waited long enough
static int swap_ok(int boot) {
    static uint64_t held;
    if (!mwr_hold(0, swap_free(), g_floor)) return 1;
    inc(&g_c.holds);
    while (mwr_hold(1, swap_free(), g_floor)) {
        if (boot ? boot_over() : held >= g_hold_ns) return 0;
        nap(100000000); if (!boot) held += 100000000;
    }
    return 1;
}
static void page_out(uint64_t lo, uint64_t hi) {
    if (madvise((void *)(uintptr_t)lo, hi - lo, MADV_PAGEOUT)) { inc(&g_c.out_err); atomic_store(&g_c.errno_last, (uint64_t)errno); }
    else add(&g_c.out, hi - lo);
}
static void last_pass(void) {   // everything
    uint64_t b, left = 0; size_t len; dm_guest_heap_range(&b, &len); len &= ~(size_t)(g_pg - 1); int ok = 1;
    for (uint64_t o = 0; o < len; o += STEP) {
        uint64_t lo = b + o, hi = b + (len - o > STEP ? o + STEP : len);
        int64_t n = mwr_present(g_pm, lo, hi, g_pg); if (!n) continue;   // nothing there: no call, no pause
        if (!ok || !(ok = swap_ok(0))) { left += n < 0 ? hi - lo : (uint64_t)n * g_pg; continue; }
        page_out(lo, hi);
        nap(1000000);   // the map lock is free between two steps
    }
    if (!ok) LOG("mewg ram: the last page-out ended early: free swap stays under %.0f MiB; %.0f MiB of the heap were left as they are", g_floor / 1048576.0, left / 1048576.0);
}
static uint64_t finished(void) {   // the process's private memory without the blocks alive (statm: resident less shared pages); 0 = not known
    static int fd = -2; if (fd == -2) fd = open("/proc/self/statm", O_RDONLY | O_CLOEXEC);
    uint64_t live; mwr_blk_live(g_blk, g_pg, NULL, &live);   // before the resident pages: a block freed in between then counts too little, never too much
    char t[128]; ssize_t n = fd < 0 ? -1 : pread(fd, t, sizeof t - 1, 0); unsigned long long size, res, sh; if (n <= 0) return 0;
    t[n] = 0; if (sscanf(t, "%llu %llu %llu", &size, &res, &sh) != 3 || res < sh) return 0;
    uint64_t all = (res - sh) * g_pg;
    return all > live ? all - live : 0;
}
static int boot_waits(void) {   // until no file is being read or unpacked: 1 = go on; 0 = the boot set is over
    while (atomic_load(&g_loading)) { if (boot_over()) return 0; rest(1000000); }
    return !boot_over();
}
static void early_pass(void) {
    static mwr_range skip[MWR_BLK + 1], part[MWR_BLK + 2];
    uint64_t b; size_t len; dm_guest_heap_range(&b, &len); len &= ~(size_t)(g_pg - 1);
    for (uint64_t o = 0, k = 0; o < len && k < sizeof g_seen; o += EARLY_STEP, k++) {
        uint64_t lo = b + o, hi = b + (len - o > EARLY_STEP ? o + EARLY_STEP : len);
        int64_t n = mwr_present(g_pm, lo, hi, g_pg); if (!n) continue;
        if (g_seen[k] && n > 0 && (uint64_t)n * 4 < (hi - lo) / g_pg) continue;
        if (!boot_waits() || !swap_ok(1)) break;
        int ns = mwr_blk_live(g_blk, g_pg, skip, NULL);   // read again for every step
        skip[ns++] = (mwr_range){atomic_load(&g_load_lo), atomic_load(&g_load_hi)};
        int np = mwr_cut(lo, hi, skip, ns, part, MWR_BLK + 2); if (!np) continue;
        for (int i = 0; i < np; i++) page_out(part[i].lo, part[i].hi);
        g_seen[k] = 1;
        nap(100000);
    }
    inc(&g_c.passes);
}
#define N(c) (unsigned long long)atomic_load(&g_c.c)
#define MIB(c) (atomic_load(&g_c.c) / 1048576.0)
static void *out_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "mewg pageout");
    mwr_grow g = {0}; uint64_t t0 = mwr_ns();
    while (!boot_over()) {
        if (!idle() && !atomic_load(&g_loading)) {
            uint64_t used = finished(), done = atomic_load(&g_c.freed);
            if (used && !atomic_load(&g_loading) && mwr_due(&g, used, done, g_grow)) { early_pass(); mwr_passed(&g, finished(), done); continue; }
        }
        rest(5000000);
    }
    uint64_t t = mwr_ns(); last_pass();
    LOG("mewg ram: boot set done at %.1f s (%llu files), last page-out %.1f s: dropped %.0f MiB, in the file %.0f MiB (%.0f not taken), page-out asked for %.0f MiB, %llu early passes, held for swap %llu times; "
        "refused: outside the heap %llu, size %llu, table full %llu, drop %llu, page-out %llu; last errno %llu",
        (t - t0) / 1e9, N(unpacked), (mwr_ns() - t) / 1e9, MIB(dropped.b), MIB(file.b), MIB(file_not.b), MIB(out.b), N(passes), N(holds), N(range_bad), N(size_bad), N(blk_full), N(drop_err),
        N(out_err), N(errno_last));
    return NULL;
}

// ---------- Start (main.c host_preload: the modules are loaded, no guest code has run) ----------
static int gates_in(const uint8_t *base) {   // each site is a branch to its gate block: the pack was made with these gates
    for (int i = 0; i < NSITE; i++) { uint32_t w; memcpy(&w, base + g_site[i], 4); if (w >> 26 != 5) return 0; }
    return 1;
}
void dm_mewg_ram_start(void);
void dm_mewg_ram_start(void) {
    const char *sw = getenv("DM_MEWG_RAM"), *sv = getenv("DM_VK_RAM_SAVER");
    if (strcmp(DM_GAME_ID, MEWG_RAM_TITLE) || !mwr_on(sw, sv)) return;
    if (sw && *sw) LOG("[RED] mewg ram: DM_MEWG_RAM=%s is not off; on", sw);
    const uint8_t *base = NULL;
    for (int i = 0; i < g_nmod; i++) if (!g_mod[i].nro && !strcmp(g_mod[i].name, "main") && !strcmp(g_mod[i].build_id, k_mewg_ram)) base = g_mod[i].base;
    if (!base) { LOG("[RED] mewg ram: main is not %s: RAM saver leaves the game's heap as it is", k_mewg_ram); return; }
    if (!gates_in(base)) { LOG("[RED] mewg ram: the pack's main has no gates for it: RAM saver leaves the game's heap as it is (Prepare again adds them)"); return; }
    int ok = 1;
    for (size_t i = 0; i < sizeof g_near / sizeof *g_near; i++) { uint32_t w; memcpy(&w, base + g_near[i].off, 4); ok &= w == g_near[i].word; }
    if (!ok) { LOG("[RED] mewg ram: main's code at the parse gates is not the expected one: RAM saver leaves the game's heap as it is"); return; }
    g_pg = (uint64_t)getpagesize();
    const char *d = getenv("TMPDIR"); int err = ENOENT;
    g_file.fd = d && *d ? vkfb_open(d, &err) : -1; g_file.cap = FILE_CAP; g_file.keep = FILE_KEEP;
    if (g_file.fd < 0) LOG("[RED] mewg ram: no unlinked file in TMPDIR (%s): the bitmaps are paged out instead", strerror(err));
    // The advice on an empty range: EINVAL from a kernel without it
    if (madvise((void *)(uintptr_t)base, 0, MADV_PAGEOUT)) LOG("[RED] mewg ram: this kernel has no MADV_PAGEOUT (errno %d): nothing will be paged out", errno);
    g_pm = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);   // (-1: every step of the heap is advised)
    g_on = 1;   // before the thread: it reads what the gates write
    pthread_t t;
    if (pthread_create(&t, NULL, out_main, NULL)) { g_on = 0; LOG("[RED] mewg ram: no page-out thread: RAM saver leaves the game's heap as it is"); return; }
    pthread_detach(t);
    LOG("mewg ram: on (RAM saver, DM_VK_RAM_SAVER=%s)", sv);
}
__attribute__((constructor)) static void mewg_ram_attach(void) { gate_obs_set(OBS_MEWG_RAM, mewg_ram_gate); }
