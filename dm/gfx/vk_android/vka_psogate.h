// The background pipeline compiles' gate (vka_pso.c gate_enter / gate_leave), free of Vulkan so the Mac's unit tests (dm/host/tests/t_android_psogate.c) can check it.
// Three kinds of thread compile pipelines off the frame path: the asynchronous threads (DM_VK_PSO_ASYNC: pipelines a draw is waiting for, its draws skipped until made),
// the optimizer (vk-psopt: the optimized twin of a linked pipeline that already draws) and the prewarm threads (keys of earlier runs no draw has asked for yet). The
// first kind is the frame's; the other two are speculative. Until 2026-11-11 they shared one mutex on Turnip (g_pw_one, issue #127 / #132): one compile at a time,
// whatever the phone's memory, and a frame's pipeline queued behind hundreds of prewarm keys (Ocarina of Time's Castle Town market: 431 pipelines queued, 280 draws a
// frame skipped for minutes while 'vk-psoasync' and 'vk-prewarm' took turns). The gate instead:
//  - admits as many compiles as the phone's memory allows (vkpg_slots): one always, more while MemAvailable and the memory maps' headroom have room for them, up to
//    DM_VK_PSO_SLOTS (vkpg_cap_default: one on Turnip, where more lost the device)
//    (a compile takes the driver hundreds of MB, and Turnip's compiler thousands of maps: three long ones took 58,619 of 65,530);
//  - serves the frame's compiles first: a speculative compile starts only while no frame compile waits (vkpg_may_enter);
//  - lets a shader known to compile long (the .heavy list) run alone, as pw_heavy_hold did, without letting two of them pass at once.
#ifndef VKA_PSOGATE_H
#define VKA_PSOGATE_H
#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif

enum { VKPG_CAP = 4,                // DM_VK_PSO_SLOTS default: compiles at once at most (vkpg_cap_default: 1 on Turnip)
       VKPG_CAP_MAX = 8,            // ... and the most it may ask for
       VKPG_MEM_FREE_MB = 2048,     // MemAvailable under which only one compile runs (DM_VK_PREWARM_MEM_MB's default: the share the game and the system keep) ...
       VKPG_MEM_PER_MB = 512,       // ... and above it one more for each of these (a compile's share of the driver's memory, hundreds of MB)
       VKPG_MEM_LOW_MB = 1024,      // MemAvailable under which no prewarm compile starts (a phone ran out at 380 MiB: that and one compile's share)
       VKPG_MAPS_BUDGET_PCT = 75,   // the memory maps' budget (vka_mapbudget.h VKMB_BUDGET_PCT, where compaction starts) ...
       VKPG_MAPS_PER = 10000,       // ... and the maps one more compile may take below it (three long Turnip compiles took ~14,000 each outside the guest block)
       VKPG_SPEC_PCT = 50 };        // a speculative compile (prewarm, optimizer) starts only under this share of vm.max_map_count (vkpg_spec_ok)

// Prewarm compiles that may run at once. Each needs its own share above the reserve. Without one a single compile still goes on, since the frame path would make
// the same pipelines one at a time anyway (a game's first 3D scene leaves 1.1-1.9 GB), down to VKPG_MEM_LOW_MB or a smaller reserve. Under that: 0, none starts.
// Unknown MemAvailable keeps the normal gate. Zero reserve disables this extra bound.
static inline int vkpg_prewarm_slots(uint64_t available, unsigned reserve, int slots) {
    if (!available || !reserve) return slots;
    if (available < (reserve < VKPG_MEM_LOW_MB ? reserve : VKPG_MEM_LOW_MB)) return 0;
    uint64_t room = available > reserve ? (available - reserve) / VKPG_MEM_PER_MB : 0;
    if (!room) room = 1;
    return room < (unsigned)slots ? (int)room : slots;
}

// What the prewarm threads do after low_ns without room for a compile. The compiles in flight can cause a dip themselves, so they wait first. A boot hold then lets
// the game go on, and only lasting pressure ends the queue.
enum { VKPG_LOW_WAIT, VKPG_LOW_RELEASE, VKPG_LOW_END };
static inline int vkpg_low_step(uint64_t low_ns) {
    return low_ns >= 30000000000ull ? VKPG_LOW_END : low_ns >= 2000000000ull ? VKPG_LOW_RELEASE : VKPG_LOW_WAIT;
}

// Compiles that may run at once: at least 1 (the frame's pipelines must go on), at most cap; avail_mb 0 = MemAvailable not known, maps_max <= 0 or maps < 0 = the maps
// not known: that bound is not applied
static inline int vkpg_slots(uint64_t avail_mb, long maps, long maps_max, int cap) {
    if (cap < 1) cap = 1;
    if (cap > VKPG_CAP_MAX) cap = VKPG_CAP_MAX;
    int n = cap;
    if (avail_mb) {
        int m = avail_mb <= VKPG_MEM_FREE_MB ? 1 : 1 + (int)((avail_mb - VKPG_MEM_FREE_MB) / VKPG_MEM_PER_MB);
        if (m < n) n = m;
    }
    if (maps_max > 0 && maps >= 0) {
        long room = maps_max * VKPG_MAPS_BUDGET_PCT / 100 - maps;
        long m = room <= 0 ? 1 : 1 + room / VKPG_MAPS_PER;
        if (m < n) n = (int)m;
    }
    return n < 1 ? 1 : n;
}

// Whether a speculative compile (one no draw waits for: prewarm of earlier runs' keys, the optimizer's twin) may start at maps of max (the last count; max <= 0 or maps < 0:
// not known, allowed). Their drivers' compilers leave maps behind that do not come back (Qualcomm's: #338, Adreno 830, Ocarina of Time: prewarm of compute shaders took the
// process from 12,000 to 49,000 maps outside the guest block while the count never fell, 13,000 blocks of ~73 KB from the allocator's own mappings; Turnip's: one long
// compile adds up to ~28,000, 43 % of the limit, which is why the cap is half: a compile that starts under it has room to finish). The frame's own compiles are not held:
// a draw waits for them. A cause in the driver, not the host (docs/reference/memory.md "Driver compiles leave memory maps behind"); this only stops work nobody asked for
static inline int vkpg_spec_ok(long maps, long max, int pct) { return max <= 0 || maps < 0 || pct <= 0 || maps * 100 < (long)pct * max; }   // (pct: DM_VK_SPEC_MAPS_PCT, VKPG_SPEC_PCT by default; 0 = never held)

// The replay thread waits for preparation. Gameplay needs its own driver
// cap again even when Skip ends the hold in the middle of a compile.
static inline int vkpg_prepare_cap(int play, int preparing, int strong, int requested) {
    return preparing && !strong && requested > play ? requested : play;
}

// DM_VK_PSO_SLOTS's default by driver (driverID): one on Turnip (VK_DRIVER_ID_MESA_TURNIP), as g_pw_one ran them before 2026-11-11. With the gate at 4 slots Mario Kart
// World lost the device on Turnip V39 twice in two runs (frames 484 and 416, `submission N: -4`), and ran on with DM_VK_PSO_SLOTS=1; the cause is not known (open in
// docs/reference/rendering.md), so Turnip keeps one background compile at a time until it is
static inline int vkpg_cap_default(int turnip) { return turnip ? 1 : VKPG_CAP; }

// The asynchronous threads' queue (vka_pso.c as_main): which job a thread takes next. Turnip compiles a library part of most shaders in tens of milliseconds and of a
// few in 1.6-3.8 s (Ocarina of Time's Castle Town market, cold: 58 of ~270 libraries took 120 of 125 s of library time, pixel shaders of 99-130 KB SPIR-V and vertex
// shaders of 88-92 KB; those under 70 KB took 25-170 ms). Taken in arrival order, every slow one held the hundreds queued behind it (605 queued, 170 made in 140 s on
// one compile at a time). So a thread takes the job of least predicted cost (its shaders' SPIR-V bytes; a shader in .heavy last), except that the oldest job takes its
// turn once it has waited fair_ns and the cheapest picks have had at least as much compile time as the oldest ones (credit: compile ns of cheapest picks minus those of
// oldest picks). A burst of cheap pipelines is made at once, and the slow ones still get at least half of the compile time while they wait.
static inline int vkpg_take_oldest(uint64_t oldest_wait_ns, uint64_t fair_ns, int64_t credit) { return oldest_wait_ns >= fair_ns && credit >= 0; }

// The gate's state (the caller's lock): compiles running, how many of them are of a known long shader, and the threads waiting (not counting the one asking)
typedef struct { int busy, heavy_busy, frame_wait, frame_heavy_wait, spec_wait, spec_heavy_wait; } vkpg_state;

// Whether a thread may start its compile now. frame: a pipeline a draw waits for (else speculative); heavy: its shader is known to compile long (.heavy).
//  - a known long compile runs alone: none starts beside it, and it starts only once the others are done; no new compile starts while one of the frame's waits for that;
//  - a frame compile starts while a slot is free;
//  - a speculative one only while no frame compile waits and no long one waits to run alone
// During a burst of audio starvation or a long graphics lookup, let only
// one speculative job occupy the gate. Work needed by a draw keeps its slots.
static inline int vkpg_pressure_slots(int slots, int frame, int preparing, uint64_t now, uint64_t until) {
    return !frame && !preparing && now < until && slots > 1 ? 1 : slots;
}
static inline int vkpg_may_enter(const vkpg_state *s, int slots, int frame, int heavy) {
    if (slots < 1) slots = 1;
    if (s->heavy_busy > 0) return 0;
    if (!frame && (s->frame_wait > 0 || s->frame_heavy_wait > 0)) return 0;
    if (heavy) return s->busy == 0;
    if (s->frame_heavy_wait > 0) return 0;   // draining for the frame's long one
    if (!frame && s->spec_heavy_wait > 0) return 0;
    return s->busy < slots;
}

// Which graphics draws wait for an unbuilt pipeline under DM_VK_PSO_ASYNC instead of being skipped (bounded by DM_VK_PSO_WAIT_MS only with DM_VK_PSO_DROP=1): any draw whose
// outputs later passes or later frames read, or that paints the opaque scene surface over the cleared/sky background. A colour draw that no depth test limits waits too: it is
// a layer of a 2D picture (menus, HUD, a full-screen effect), and a game may compose such a picture once and copy it. The copy then lacks the layer for good, though the target
// itself is drawn every frame: Mario Kart World's route map kept the menu before it as its background. A blended draw with an EQUAL depth test waits as well: it adds to pixels
// an earlier pass chose, and may be the whole scene's light (Tears of the Kingdom draws its deferred light so, by material class: a frame without it is black). Only another blended, depth-tested single-target draw on a full-size target
// with no memory, depth/stencil or discard side effects (a particle or decal of a 3D scene, whose absence costs one frame of that object alone) is skipped while compiling
enum { VKPG_SMALL_TARGET_PX = 960 * 540 };
enum { VKPG_WAIT_NONE = 0, VKPG_WAIT_MEM, VKPG_WAIT_DISCARD, VKPG_WAIT_DS, VKPG_WAIT_MRT, VKPG_WAIT_OFFSCREEN, VKPG_WAIT_OPAQUE, VKPG_WAIT_LAYER, VKPG_WAIT_EQUAL };
static inline int vkpg_draw_waits(int writes_mem, int rast_discard, int writes_ds, int writes_opaque, int depth_tested, int depth_equal, uint32_t ncolor_written, uint32_t target_w, uint32_t target_h) {
    if (writes_mem) return VKPG_WAIT_MEM;
    if (rast_discard) return VKPG_WAIT_DISCARD;
    if (writes_ds) return VKPG_WAIT_DS;
    if (ncolor_written > 1) return VKPG_WAIT_MRT;
    if (target_w && target_h && (uint64_t)target_w * target_h <= VKPG_SMALL_TARGET_PX) return VKPG_WAIT_OFFSCREEN;
    if (writes_opaque) return VKPG_WAIT_OPAQUE;
    if (ncolor_written && !depth_tested) return VKPG_WAIT_LAYER;
    if (ncolor_written && depth_equal) return VKPG_WAIT_EQUAL;
    return VKPG_WAIT_NONE;
}
static inline const char *vkpg_wait_why(int w) {
    switch (w) {
    case VKPG_WAIT_MEM: return "shader memory write";
    case VKPG_WAIT_DISCARD: return "rasterizer discard";
    case VKPG_WAIT_DS: return "depth/stencil write";
    case VKPG_WAIT_MRT: return "multiple colour targets";
    case VKPG_WAIT_OFFSCREEN: return "small offscreen target";
    case VKPG_WAIT_OPAQUE: return "opaque colour";
    case VKPG_WAIT_LAYER: return "2D layer, no depth test";
    case VKPG_WAIT_EQUAL: return "EQUAL depth test";
    default: return "none";
    }
}

// The frame's wait budget (DM_VK_PSO_WAIT_FRAME_MS, vka_pso.c psow_budget): how many ms a draw may still wait for its pipeline (vkpg_draw_waits) in this frame, given the
// frame's waits so far (used_ns) and the per-pipeline bound wait_ms. budget_ms 0 = no frame budget (wait_ms). 0 = none left: the draw is skipped and its pipeline queued, as
// without a wait. Without a budget, the waits of a scene's first frame add up: Fast Fusion's race-open frame took 4.1 s with ~70 waits on Qualcomm's driver (1.1 s skipping)
static inline int vkpg_wait_budget(uint64_t used_ns, int budget_ms, int wait_ms) {
    if (wait_ms <= 0) return 0;
    if (budget_ms <= 0) return wait_ms;
    uint64_t b = (uint64_t)budget_ms * 1000000ull;
    if (used_ns >= b) return 0;
    uint64_t left = (b - used_ns + 999999ull) / 1000000ull;
    return left < (uint64_t)wait_ms ? (int)left : wait_ms;
}

// The pipeline cache saver's debounce (vka_pso.c vka_pso_save / saver_main): how many nanoseconds remain before a pending save (slow = 1: a compile over 1 s asked for
// DM_VK_PCACHE_SAVE_SLOW_S, else DM_VK_PCACHE_SAVE_S) may run after the last save at last_ns (0: no save yet, due at once). A save requested during the debounce waits
// for the remainder on the saver thread instead of being dropped
static inline uint64_t vkpg_save_wait_ns(uint64_t now_ns, uint64_t last_ns, int slow, int slow_s, int norm_s) {
    if (!last_ns) return 0;
    int s = slow ? slow_s : norm_s;
    if (s < 1) s = 1;
    uint64_t period = (uint64_t)s * 1000000000ull;
    return now_ns >= last_ns && now_ns - last_ns < period ? period - (now_ns - last_ns) : 0;
}

// The pipeline cache blob last read or written (its size, this device's vendorID, deviceID and pipelineCacheUUID from VkPhysicalDeviceProperties, and a 64-bit hash of
// the whole VK_SUCCESS blob), so a save whose blob matches it (a fingerprint match, not a byte comparison) is skipped. Size + UUID alone was not enough: a driver can replace entries at equal length, and the UUID names compatibility,
// not content
typedef struct {
    size_t size;
    uint32_t vendor, device;
    uint8_t uuid[16];
    uint64_t hash;
    int valid;
} vkpg_pcache_stamp;

// A 64-bit hash of len bytes for the skip above: XXH64 (seed 0), written here from its published specification (nothing vendored; the unit test checks it against
// the reference values). A non-cryptographic fingerprint: equal hashes are a fingerprint match, not proof of equal bytes, and the unit test checks the mutations it
// tries (single bits, words next to special values) change it, not that no change can collide. The word-wise FNV and the multiply-fold hash used before both had inputs that cancelled a change (a word XORed with the state
// difference; a multiply factor of 0 or all ones). Not cryptographic: the blobs are the driver's own
static inline uint64_t vkpg_rd64_(const uint8_t *p) {
    return (uint64_t)p[0] | (uint64_t)p[1] << 8 | (uint64_t)p[2] << 16 | (uint64_t)p[3] << 24 | (uint64_t)p[4] << 32 | (uint64_t)p[5] << 40 | (uint64_t)p[6] << 48 | (uint64_t)p[7] << 56;
}
#define VKPG_XP1 0x9E3779B185EBCA87ull
#define VKPG_XP2 0xC2B2AE3D27D4EB4Full
#define VKPG_XP3 0x165667B19E3779F9ull
#define VKPG_XP4 0x85EBCA77C2B2AE63ull
#define VKPG_XP5 0x27D4EB2F165667C5ull
static inline uint64_t vkpg_rotl64_(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
static inline uint64_t vkpg_xround_(uint64_t acc, uint64_t in) { acc += in * VKPG_XP2; acc = vkpg_rotl64_(acc, 31); return acc * VKPG_XP1; }
static inline uint64_t vkpg_xmerge_(uint64_t acc, uint64_t v) { acc ^= vkpg_xround_(0, v); return acc * VKPG_XP1 + VKPG_XP4; }
static inline uint64_t vkpg_hash64(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    size_t left = len;   // (a count, not an end pointer: p is never moved past the input)
    uint64_t h;
    if (left >= 32) {
        uint64_t v1 = VKPG_XP1 + VKPG_XP2, v2 = VKPG_XP2, v3 = 0, v4 = 0 - VKPG_XP1;
        do {
            v1 = vkpg_xround_(v1, vkpg_rd64_(p)); v2 = vkpg_xround_(v2, vkpg_rd64_(p + 8));
            v3 = vkpg_xround_(v3, vkpg_rd64_(p + 16)); v4 = vkpg_xround_(v4, vkpg_rd64_(p + 24));
            p += 32; left -= 32;
        } while (left >= 32);
        h = vkpg_rotl64_(v1, 1) + vkpg_rotl64_(v2, 7) + vkpg_rotl64_(v3, 12) + vkpg_rotl64_(v4, 18);
        h = vkpg_xmerge_(h, v1); h = vkpg_xmerge_(h, v2); h = vkpg_xmerge_(h, v3); h = vkpg_xmerge_(h, v4);
    } else h = VKPG_XP5;
    h += (uint64_t)len;
    for (; left >= 8; p += 8, left -= 8) { h ^= vkpg_xround_(0, vkpg_rd64_(p)); h = vkpg_rotl64_(h, 27) * VKPG_XP1 + VKPG_XP4; }
    if (left >= 4) {
        uint64_t w = (uint64_t)p[0] | (uint64_t)p[1] << 8 | (uint64_t)p[2] << 16 | (uint64_t)p[3] << 24;
        h ^= w * VKPG_XP1; h = vkpg_rotl64_(h, 23) * VKPG_XP2 + VKPG_XP3; p += 4; left -= 4;
    }
    for (; left > 0; p++, left--) { h ^= (uint64_t)*p * VKPG_XP5; h = vkpg_rotl64_(h, 11) * VKPG_XP1; }
    h ^= h >> 33; h *= VKPG_XP2; h ^= h >> 29; h *= VKPG_XP3; h ^= h >> 32;
    return h;
}

static inline uint32_t vkpg_rd32_(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
// The pipeline cache header (VkPipelineCacheHeaderVersionOne: headerSize 32, version VK_PIPELINE_CACHE_HEADER_VERSION_ONE, vendorID, deviceID, pipelineCacheUUID; read
// little-endian) of the device given: 1 when data is such a cache
static inline int vkpg_pcache_header_ok(const void *data, size_t n, uint32_t vendor, uint32_t device, const uint8_t uuid[16]) {
    if (!data || n < 32 || !uuid) return 0;
    const uint8_t *p = (const uint8_t *)data;
    uint32_t hl = vkpg_rd32_(p), ver = vkpg_rd32_(p + 4), ven = vkpg_rd32_(p + 8), dev = vkpg_rd32_(p + 12);
    return hl == 32 && ver == 1 && ven == vendor && dev == device && !memcmp(p + 16, uuid, 16);
}

static inline int vkpg_pcache_unchanged(const vkpg_pcache_stamp *last, size_t cur_size, uint32_t vendor, uint32_t device, const uint8_t cur_uuid[16], uint64_t cur_hash) {
    if (!last || !last->valid || !cur_size || !cur_uuid) return 0;
    return last->size == cur_size && last->hash == cur_hash && last->vendor == vendor && last->device == device && memcmp(last->uuid, cur_uuid, 16) == 0;
}

static inline void vkpg_pcache_mark(vkpg_pcache_stamp *last, size_t size, uint32_t vendor, uint32_t device, const uint8_t uuid[16], uint64_t hash) {
    if (!last || !uuid) return;
    last->size = size;
    last->vendor = vendor; last->device = device;
    memcpy(last->uuid, uuid, 16);
    last->hash = hash;
    last->valid = size > 0;
}

// The cache file's stamp <file>.lib (vka_pckeep.h) as last known on disk: its hash (valid 0: none, or not known). A save whose blob is skipped as unchanged still learns
// shader keys (vka_shader_made), and a file read without its stamp, or with a stale one, needs it written: the stamp is kept apart from the blob, and written whenever
// its text differs from the one on disk
typedef struct { uint64_t hash; int valid; } vkpg_lib_stamp;

static inline void vkpg_lib_known(vkpg_lib_stamp *s, const void *txt, size_t len) {   // the stamp read at load (txt NULL: none on disk)
    if (!s) return;
    s->valid = txt != NULL; s->hash = txt ? vkpg_hash64(txt, len) : 0;
}

typedef struct { uint64_t write, sync, paced; } vkpg_write_ns;   // time spent by the writer below, added up: writing (close and rename included), waiting for the storage, and a paced write's waits and pauses
// A paced write: pct of the time is meant for writing (1-99), the rest is left to the game's own reads. A target, not a bound: a rest is 1 s at most. *hurry (set by a thread that waits for this write): no more pauses
typedef struct { int pct; _Atomic int *hurry; } vkpg_pace;
// Forward declaration: the atomic writer below
static inline int vkpg_write_atomic(const char *path, const char *tmp, const void *data, size_t len, int sync, vkpg_write_ns *t);

// The stamp text txt (len bytes) to path through tmp unless it is the one already there: 1 written, 0 already there, -1 not written (the stamp there stays: it still names
// the cache file there, which is not replaced then, vka_pcfile.h). txt NULL (no library known, or the text could not be made) is not written: path is removed
static inline int vkpg_lib_sync(vkpg_lib_stamp *s, const char *path, const char *tmp, const void *txt, size_t len, int sync, vkpg_write_ns *t) {
    if (!s || !path || !tmp) return -1;
    if (!txt) { unlink(path); s->valid = 0; s->hash = 0; return -1; }
    uint64_t h = vkpg_hash64(txt, len);
    if (s->valid && s->hash == h) return 0;
    if (vkpg_write_atomic(path, tmp, txt, len, sync, t)) { s->valid = 1; s->hash = h; return 1; }
    return -1;
}

// Replace path with len bytes through tmp and rename (1 on success; tmp removed on failure, the file path held before kept). sync: the
// file's data reaches the storage before it replaces the old one (fsync: seconds on a slow card). Without it a power loss can leave a cut or empty file under path, so
// the reader must check what it reads (vka_pcfile.h, vka_pwlist.h vka_pw_sum). The directory entry itself is not synced. t (may be NULL): the time it took is added
static inline uint64_t vkpg_now_ns_(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
// How long a paced write rests after a piece that took took_ns: the piece's time is pct of both together, at least 2 ms and at most 1 s
static inline uint64_t vkpg_pace_rest_ns(uint64_t took_ns, int pct) {
    if (pct < 1 || pct > 99) return 0;
    uint64_t r = took_ns / (uint64_t)pct * (uint64_t)(100 - pct);
    return r < 2000000ull ? 2000000ull : r > 1000000000ull ? 1000000000ull : r;
}
// A paced write that took dur_ns: seconds until the next may start, four times as long, so a slow card is not written all the time (a fast one: 0, the usual interval stands)
static inline int vkpg_pace_gap_s(uint64_t dur_ns) { uint64_t s = dur_ns / 250000000ull; return s > 600 ? 600 : (int)s; }
// One piece's bytes to the storage, waited for: 1, or 0 when the storage refused them (EIO, ENOSPC, ...). A system without the call, or a file system or sandbox that refuses
// it, writes when it likes, as without pacing: 1
static inline int vkpg_sync_piece(int fd, size_t at, size_t n) {
#ifdef __linux__
    // The system call itself: the C libraries declare sync_file_range only with _GNU_SOURCE
    while (syscall(SYS_sync_file_range, fd, (long long)at, (long long)n, 7u)) {   // WAIT_BEFORE | WRITE | WAIT_AFTER
        if (errno == EINTR) continue;
        return errno == ENOSYS || errno == EINVAL || errno == ESPIPE || errno == EOPNOTSUPP || errno == EPERM;
    }
#else
    (void)fd; (void)at; (void)n;
#endif
    return 1;
}
// One piece of a paced write: handed to the storage and waited for, so that never more than the piece is queued there in front of a read, then the rest. 0: not stored
enum { VKPG_PACE_PIECE = 1 << 20 };
static inline int vkpg_pace_piece(int fd, size_t at, size_t n, uint64_t began, const vkpg_pace *p) {
    if (!vkpg_sync_piece(fd, at, n)) return 0;
    uint64_t rest = vkpg_pace_rest_ns(vkpg_now_ns_() - began, p->pct), end = vkpg_now_ns_() + rest, now;
    while (!(p->hurry && atomic_load(p->hurry)) && (now = vkpg_now_ns_()) < end) {
        uint64_t left = end - now; if (left > 10000000ull) left = 10000000ull;   // short sleeps: hurry is seen within 10 ms
        struct timespec ts = {0, (long)left}; nanosleep(&ts, NULL);
    }
    return 1;
}
static inline int vkpg_write_paced(const char *path, const char *tmp, const void *data, size_t len, int sync, const vkpg_pace *pace, vkpg_write_ns *t);
static inline int vkpg_write_atomic(const char *path, const char *tmp, const void *data, size_t len, int sync, vkpg_write_ns *t) { return vkpg_write_paced(path, tmp, data, len, sync, NULL, t); }
// pace (NULL: at once): data goes to the storage piece by piece with rests between. Without it a save's 110 MB reached a microSD card in one go, which was then busy for
// 3-9 s, and a game thread that read a file or touched a page of one stood still as long (docs/reference/rendering.md)
static inline int vkpg_write_paced(const char *path, const char *tmp, const void *data, size_t len, int sync, const vkpg_pace *pace, vkpg_write_ns *t) {
    uint64_t t0 = vkpg_now_ns_(), waited = 0, paced = 0; int done = 0;
    FILE *f = (path && tmp && data) ? fopen(tmp, "wb") : NULL;
    if (f) {
        size_t at = 0; int ok = 1;
        while (ok && pace && pace->pct > 0 && pace->pct < 100 && len - at > VKPG_PACE_PIECE && !(pace->hurry && atomic_load(pace->hurry))) {
            uint64_t p0 = vkpg_now_ns_();
            ok = fwrite((const char *)data + at, 1, VKPG_PACE_PIECE, f) == VKPG_PACE_PIECE && !fflush(f);
            if (ok) { ok = vkpg_pace_piece(fileno(f), at, VKPG_PACE_PIECE, p0, pace); at += VKPG_PACE_PIECE; }
            paced += vkpg_now_ns_() - p0;
        }
        if (ok && len > at && fwrite((const char *)data + at, 1, len - at, f) != len - at) ok = 0;
        if (ok && fflush(f)) ok = 0;
        if (ok && sync) { uint64_t s0 = vkpg_now_ns_(); if (fsync(fileno(f))) ok = 0; waited = vkpg_now_ns_() - s0; }
        if (fclose(f)) ok = 0;
        done = ok && !rename(tmp, path);
    }
    if (tmp && !done) unlink(tmp);
    if (t) { t->sync += waited; t->paced += paced; t->write += vkpg_now_ns_() - t0 - waited - paced; }
    return done;
}
// A burst counts new keys only. Rebuilding an evicted handle must not
// cause another one-frame trim of the same scene.
// A repeat start can speculate only with room for the first scene as well as
// the compiler. Unknown headroom, borrowed lists and cold caches stay demand-only.
enum { VKPG_REPEAT_RESERVE_MB = 4096, VKPG_REPEAT_KEY_MB = 32 };
static inline unsigned vkpg_repeat_keys(int matched, int own, uint64_t available_mb) {
    if (!matched || own <= 0 || available_mb <= VKPG_REPEAT_RESERVE_MB) return 0;
    uint64_t room = (available_mb - VKPG_REPEAT_RESERVE_MB) / VKPG_REPEAT_KEY_MB;
    unsigned n = own < 64 ? (unsigned)own : 64;
    return room < n ? (unsigned)room : n;
}

// Rank only handles already eligible for pressure retirement. An expensive
// allocation gets a head start, but repeated use or a slow rebuild reduces it.
// A little more age outweighs any preference, so nothing is pinned.
static inline uint64_t vkpg_retire_rank(uint64_t age, unsigned keep, int large, int slow, int reused) {
    if (age < keep) return age;
    return age + (large ? 3 : 0) + !slow + !reused;
}

enum { VKPG_GFX_PRESSURE_TARGET = 64 };
// Evicting a handle still referenced by a recent submission cannot return
// memory yet. A second lookup would allocate another handle in the meantime.
// Only wait through the next replay frame, even on a stalled queue.
static inline int vkpg_pending_use(uint64_t age, uint64_t fence, uint64_t done) {
    return age == 1 && fence > done;
}
// Do not retire a freshly compiled scene as soon as the next submission
// starts. Under critical pressure the previous frame is eligible again.
static inline int vkpg_keep_fresh(uint64_t age, uint64_t created, uint64_t last, uint64_t available_mb) {
    return age == 1 && created == last && available_mb >= VKPG_MEM_FREE_MB;
}
// A second request after eviction demonstrates reuse across the trim
// interval. Protect a few alternating frames unless memory is critical.
static inline int vkpg_keep_rebuilt(uint64_t age, int rebuilt, uint64_t available_mb) {
    return rebuilt && age < 8 && available_mb >= VKPG_MEM_FREE_MB;
}
// A count target alone treats a small state change like a 24 MiB allocation.
// Give recently active handles with no large growth a bounded reuse window.
// Just below the reserve, only protect a proven repeat with measured
// sub-MiB growth. Drop that exception one compiler share below reserve.
static inline unsigned vkpg_reuse_window(uint64_t available, int large, int slow, int reused, int rebuilt, int small) {
    if (large) return 0;
    if (available < VKPG_MEM_FREE_MB)
        return available >= VKPG_MEM_FREE_MB - VKPG_MEM_PER_MB && small && rebuilt && reused ? 4 : 0;
    unsigned window = rebuilt ? 16 : reused ? 8 : 2;
    if (slow) window *= 2;
    return available < VKPG_MEM_FREE_MB + VKPG_MEM_PER_MB ? window / 2 : window;
}
// A large burst can briefly dip below the reserve. Limit the number of
// fresh, large handles sacrificed in one pass to the measured deficit,
// using the lower bound of a large allocation. At emergency pressure
// the ordinary batch limit still applies.
static inline size_t vkpg_fresh_quota(uint64_t available, size_t batch) {
    if (available < VKPG_MEM_FREE_MB - VKPG_MEM_PER_MB) return batch;
    if (available >= VKPG_MEM_FREE_MB) return 0;
    size_t need = (VKPG_MEM_FREE_MB - available + 15) / 16;
    return need < batch ? need : batch;
}
static inline unsigned vkpg_gfx_keep_frames(uint64_t new_keys) {
    return new_keys >= VKPG_GFX_PRESSURE_TARGET ? 1 : 2;
}
static inline uint64_t vkpg_pipeline_age(uint64_t now, uint64_t used, unsigned interval) {
    return now > used ? (now - used) / interval : 0;
}
static inline int vkpg_gfx_pressure(uint64_t available_mb) {
    return available_mb && available_mb < VKPG_MEM_FREE_MB + 2 * VKPG_MEM_PER_MB;
}
#endif
