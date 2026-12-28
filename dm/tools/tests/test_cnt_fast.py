"""Exercise the seqlock fast-clock, suspend/freeze coordination, and monotonicity in hle_os.c."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class FastClockConcurrency(unittest.TestCase):
    def test_seqlock_suspend_freeze_and_monotonicity(self):
        src = (Path(__file__).resolve().parents[2] / "host/hle_os.c").read_text()
        block = src[src.index("static _Atomic uint64_t g_gfrozen"):src.index("int dm_guest_suspended(void)")]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "cnt_fast_test"
            subprocess.run(["cc", "-std=gnu11", "-O2", "-pthread", "-DDM_CNT_FAST_TEST", "-x", "c", "-", "-o", exe],
                           input=PRELUDE + block + CASES, text=True, check=True)
            subprocess.run([exe], check=True)


PRELUDE = """
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static _Atomic int dm_host_work;
static int g_test_ounce = 1;
static int dm_sdk_ounce(void) { return g_test_ounce; }
static void crash_watch_frame(void) {}
static void dm_guest_clock_advanced(void) {}
#define LOG(...) ((void)0)

static uint64_t g_t0_ns;
static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t n = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    return n >= g_t0_ns ? n - g_t0_ns : 0;
}

/* Synthetic 19.2 MHz hardware counter derived from CLOCK_MONOTONIC. */
static inline uint64_t host_cntfrq(void) { return 19200000ull; }
static inline uint64_t host_cntvct(void) { return (uint64_t)(((__uint128_t)now_ns() * 19200000ull) / 1000000000ull); }
"""

CASES = """
static _Atomic int g_stop;
static _Atomic uint64_t g_reads;
static _Atomic uint64_t g_fast_hits;
static _Atomic int g_nonmono;

static void *reader_thread(void *arg) {
    (void)arg;
    uint64_t prev = 0;
    while (!atomic_load_explicit(&g_stop, memory_order_relaxed)) {
        uint64_t t = guest_ticks();
        if (t < prev) atomic_fetch_add(&g_nonmono, 1);
        prev = t;
        atomic_fetch_add_explicit(&g_reads, 1, memory_order_relaxed);
    }
    return NULL;
}

static void *fast_probe_thread(void *arg) {
    (void)arg;
    uint64_t prev = 0;
    while (!atomic_load_explicit(&g_stop, memory_order_relaxed)) {
        uint64_t out = 0;
        if (cnt_fast_try_read(&out)) {
            if (out < prev) atomic_fetch_add(&g_nonmono, 1);
            prev = out;
            atomic_fetch_add_explicit(&g_fast_hits, 1, memory_order_relaxed);
        } else {
            sched_yield();
        }
    }
    return NULL;
}

int main(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    g_t0_ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;

    /* 1. Initial read enables the fast clock with a non-zero even sequence. */
    uint64_t t0 = guest_ticks();
    uint64_t seq0 = atomic_load_explicit(&dm_cnt_fast.seq, memory_order_acquire);
    assert(seq0 != 0 && (seq0 & 1u) == 0);
    uint64_t t1 = guest_ticks();
    assert(t1 >= t0);

    /* 2. Concurrent readers + rapid pause/resume (dm_guest_suspend) must never leave fast clock enabled while suspended. */
    atomic_store(&g_stop, 0);
    atomic_store(&g_nonmono, 0);
    atomic_store(&g_reads, 0);
    atomic_store(&g_fast_hits, 0);
    pthread_t th[4];
    for (int i = 0; i < 3; i++) assert(pthread_create(&th[i], NULL, reader_thread, NULL) == 0);
    assert(pthread_create(&th[3], NULL, fast_probe_thread, NULL) == 0);

    for (int i = 0; i < 600; i++) {
        dm_guest_suspend(1);
        /* Immediately after suspend returns, fast clock MUST be disabled and stay disabled while g_gs == 1. */
        for (int spin = 0; spin < 40; spin++) {
            assert(atomic_load_explicit(&dm_cnt_fast.seq, memory_order_acquire) == 0);
            if ((spin & 7) == 0) sched_yield();
        }
        dm_guest_suspend(0);
        if ((i & 15) == 0) sched_yield();
    }

    /* 3. Overlapping multi-reason freezes (reasons 0, 2, 3) + concurrent readers. */
    for (int i = 0; i < 300; i++) {
        guest_clock_freeze_for(0, 1);
        assert(atomic_load_explicit(&dm_cnt_fast.seq, memory_order_acquire) == 0);
        guest_clock_freeze_for(2, 1);
        guest_clock_freeze_for(0, 0);
        /* Reason 2 still holds -> clock must remain frozen and fast clock disabled. */
        assert(atomic_load_explicit(&g_gfz, memory_order_acquire) == 1);
        assert(atomic_load_explicit(&dm_cnt_fast.seq, memory_order_acquire) == 0);
        uint64_t fz1 = guest_ticks();
        sched_yield();
        uint64_t fz2 = guest_ticks();
        assert(fz2 >= fz1);
        guest_clock_freeze_for(2, 0);
        /* Wait-mask reason 1 also disables fast clock cleanly. */
        guest_clock_freeze_for(1, 1);
        assert(atomic_load_explicit(&g_gfz_wait, memory_order_acquire) == (1 << 1));
        assert(!guest_clock_preparing());
        guest_clock_freeze_for(3, 1);
        assert(guest_clock_preparing());
        guest_clock_freeze_for(4, 1);
        guest_clock_freeze_for(3, 0);
        assert(guest_clock_preparing());
        guest_clock_freeze_for(4, 0);
        assert(!guest_clock_preparing());
        assert(atomic_load_explicit(&g_gfz_wait, memory_order_acquire) == (1 << 1));
        assert(atomic_load_explicit(&dm_cnt_fast.seq, memory_order_acquire) == 0);
        guest_clock_freeze_for(1, 0);
    }

    /* 4. Redundant cnt_fast_enable() is a no-op; forced recalibration preserves projected continuity. */
    uint64_t seq_before = atomic_load_explicit(&dm_cnt_fast.seq, memory_order_acquire);
    cnt_fast_enable(1);
    assert(atomic_load_explicit(&dm_cnt_fast.seq, memory_order_acquire) == seq_before);
    for (int i = 0; i < 1000; i++) {
        pthread_mutex_lock(&g_cnt_mu);
        cnt_fast_enable_locked(1, 1);
        pthread_mutex_unlock(&g_cnt_mu);
        if ((i & 31) == 0) sched_yield();
    }

    atomic_store(&g_stop, 1);
    for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);

    assert(atomic_load(&g_nonmono) == 0);
    assert(atomic_load(&g_reads) > 1000);
    assert(atomic_load(&g_fast_hits) > 100);

    /* 5. Quiesced freeze constancy: clock must not advance while frozen, then resume monotonically. */
    struct timespec pause_ts = { 0, 5000000 }; /* 5 ms */
    guest_clock_freeze_for(0, 1);
    assert(atomic_load_explicit(&dm_cnt_fast.seq, memory_order_acquire) == 0);
    uint64_t frozen_a = guest_ticks();
    nanosleep(&pause_ts, NULL);
    uint64_t frozen_b = guest_ticks();
    assert(frozen_b == frozen_a);
    guest_clock_freeze_for(0, 0);
    assert(atomic_load_explicit(&dm_cnt_fast.seq, memory_order_acquire) != 0);
    nanosleep(&pause_ts, NULL);
    uint64_t resumed = guest_ticks();
    assert(resumed > frozen_b);
    return 0;
}
"""


if __name__ == "__main__":
    unittest.main()
