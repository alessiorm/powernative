// bcpool.h (v45): BC6H/BC7-Entpacken des Shims, Blockzeilen auf einen festen Thread-Pool verteilt.
// Profil 25.11. (Ocarina, Kamera-Schwenk): 54 % der CPU von vk-replay in bcdec_bc6h_half/bcdec_bc7, seriell beim Submit,
// Bilder 300-1300 ms. Der Pool wird beim ersten grossen Stapel einmal angelegt; der Submit-Thread arbeitet mit.
// Kleine Stapel (< BCP_MIN_BLOCKS) und ein zweiter gleichzeitiger Submit (Pool belegt) entpacken seriell wie v44.
// Vor diesem Header muss bcdec.h (bcdec_bc7, bcdec_bc6h_half) eingebunden sein.
#pragma once
#include <stdint.h>
#include <string.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

// Eine Kopie-Region: Quelle (BC-Bloecke), Ziel (RGBA8 bzw. RGBA16F), Masse in Bloecken
struct BcJob {
    const uint8_t *src; uint8_t *dst;
    uint32_t wb, hb, sbw, sbh, layers;  // Bloecke breit/hoch, Quell-Zeilenlaenge/-hoehe in Bloecken, Schichten
    uint64_t row, layer;                // Ziel: Bytes je Texelzeile, Bytes je Schicht
    bool bc7, sgn, dbg;                 // BC7 (sonst BC6H), BC6H signed, Farbflaechen statt Entpacken
};

// Blockzeilen r0..r1 ueber alle Schichten (r = z * hb + by); disjunkte Bereiche schreiben disjunkte Zielbytes
static void bc_rows(const BcJob &d, uint32_t r0, uint32_t r1) {
    for (uint32_t r = r0; r < r1; r++) {
        uint32_t z = r / d.hb, by = r % d.hb;
        for (uint32_t bx = 0; bx < d.wb; bx++) {
            const uint8_t *blk = d.src + ((size_t(z) * d.sbh + by) * d.sbw + bx) * 16;
            uint8_t *o = d.dst + z * d.layer + by * 4 * d.row + bx * 4 * (d.bc7 ? 4 : 8);
            if (d.dbg) {
                static const uint8_t mag[4] = {255, 0, 255, 255};
                static const uint16_t grn[4] = {0, 0x3C00, 0, 0x3C00};
                for (int y = 0; y < 4; y++)
                    for (int x = 0; x < 4; x++)
                        d.bc7 ? memcpy(o + y * d.row + x * 4, mag, 4) : memcpy(o + y * d.row + x * 8, grn, 8);
                continue;
            }
            if (d.bc7) { bcdec_bc7(blk, o, int(d.row)); continue; }
            uint16_t t[48];  // BC6H liefert RGB-Halbfloats; Alpha = 1.0
            bcdec_bc6h_half(blk, t, 12, d.sgn);
            for (int y = 0; y < 4; y++)
                for (int x = 0; x < 4; x++) {
                    uint16_t *p = (uint16_t *)(o + y * d.row) + x * 4;
                    memcpy(p, t + y * 12 + x * 3, 6);
                    p[3] = 0x3C00;
                }
        }
    }
}

enum { BCP_MIN_BLOCKS = 256 };  // darunter (z. B. 64x64 px und kleinere Mips) lohnt kein Aufwecken

struct BcPool {
    struct Task { const BcJob *j; uint32_t r0, r1; };
    std::mutex run_mu;  // ein Stapel zur Zeit
    std::mutex mu;
    std::condition_variable cv, done_cv;
    std::vector<Task> tasks;
    std::atomic<size_t> next{0};
    uint64_t gen = 0;
    int nthreads = 0, finished = 0;
    bool started = false;

    void run() {
        for (size_t i; (i = next.fetch_add(1, std::memory_order_relaxed)) < tasks.size();) bc_rows(*tasks[i].j, tasks[i].r0, tasks[i].r1);
    }
    void worker() {
        uint64_t seen = 0;
        std::unique_lock<std::mutex> l(mu);
        for (;;) {
            cv.wait(l, [&] { return gen != seen; });
            seen = gen;
            l.unlock();
            run();
            l.lock();
            // jeder Worker meldet sich je Stapel: erst dann darf der naechste Stapel next und tasks neu setzen
            if (++finished == nthreads) done_cv.notify_all();
        }
    }
    // shortcut: Worker laufen bis Prozessende (detach, kein Join); der Treiber-Shim wird nie entladen
    void start(int want) {
        started = true;
        for (int i = 0; i < want; i++) {
            try { std::thread([this] { worker(); }).detach(); } catch (...) { break; }
            nthreads++;
        }
    }
    // Entpackt alle Jobs; workers = Pool-Threads neben dem Aufrufer (0 = seriell wie v44). 1 = parallel gelaufen
    int decode(const std::vector<BcJob> &jobs, int workers) {
        uint64_t blocks = 0;
        for (auto &j : jobs) blocks += uint64_t(j.wb) * j.hb * j.layers;
        if (workers <= 0 || blocks < BCP_MIN_BLOCKS || !run_mu.try_lock()) {
            for (auto &j : jobs) bc_rows(j, 0, j.hb * j.layers);
            return 0;
        }
        std::lock_guard<std::mutex> rl(run_mu, std::adopt_lock);
        if (!started) { std::lock_guard<std::mutex> l(mu); start(workers); }
        if (nthreads == 0) { for (auto &j : jobs) bc_rows(j, 0, j.hb * j.layers); return 0; }
        // Stuecke von mindestens BCP_MIN_BLOCKS Bloecken, etwa 4 je Thread, damit ungleich schnelle Kerne sich ausgleichen
        uint64_t piece = blocks / (uint64_t(nthreads + 1) * 4);
        if (piece < BCP_MIN_BLOCKS) piece = BCP_MIN_BLOCKS;
        {
            std::lock_guard<std::mutex> l(mu);
            tasks.clear();
            for (auto &j : jobs) {
                uint32_t rows = j.hb * j.layers, step = uint32_t(piece / (j.wb ? j.wb : 1));
                if (step == 0) step = 1;
                for (uint32_t r = 0; r < rows; r += step) tasks.push_back({&j, r, r + step < rows ? r + step : rows});
            }
            next.store(0, std::memory_order_relaxed);
            finished = 0;
            gen++;
        }
        cv.notify_all();
        run();
        std::unique_lock<std::mutex> l(mu);
        done_cv.wait(l, [&] { return finished == nthreads; });
        return 1;
    }
};
