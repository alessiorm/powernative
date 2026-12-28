// Device-local observations for ordering the existing prewarm queue. A hash can
// change priority only. A draw always needs the full, validated Vulkan key.
#ifndef VKA_PWRANK_H
#define VKA_PWRANK_H
#include "vka_pworder.h"
#include <stdatomic.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>

// Executable patches keep the original NSO IDs. The private module directory
// marks those launches so their draws stay in local history only.
static inline int vkpr_can_export(const char *dir) {
    char path[1152];
    if (!dir || !*dir) return 0;
    int n = snprintf(path, sizeof path, "%s/.bn-code-mods", dir);
    return n > 0 && (size_t)n < sizeof path && access(path, F_OK) < 0 && errno == ENOENT;
}

// Each pipeline creation has its own sample. The builder publishes the duration
// once, possibly after replay records a wait. Only the saver updates saved_*.
typedef struct vkpr_sample {
    struct vkpr_sample *previous;
    _Atomic uint32_t build, wait;
    uint32_t saved_wait, saved_build;
} vkpr_sample;

// Cache hits have no compiler duration. Walk past them to any older unsaved
// build. A saved sample ends the search because older builds are immutable.
static inline vkpr_sample *vkpr_pending(vkpr_sample *s, uint32_t *build, uint32_t *wait) {
    while (s && !(*build = atomic_load(&s->build))) s = s->previous;
    if (!s) return NULL;
    *wait = atomic_load(&s->wait);
    return *build != s->saved_build || *wait > s->saved_wait ? s : NULL;
}

// Only the base VS/FS pair without specialization, retyping or additional
// stages covers a Metal prediction. Vertex input and attachment formats
// belong to the other two libraries. Byte 16 encodes samples and coverage.
typedef struct { uint64_t vs, fs; uint8_t sample; } vkpr_pair;
static inline int vkpr_pair_cmp(const void *a, const void *b) { return memcmp(a, b, 17); }
static inline int vkpr_base(const pwrec *r, const vka_gkey *k, int gl_depth) {
    if (r->kind != VKA_PW_GFX || r->inst[0] || r->inst[1] || !r->key[1] ||
        r->key[2] || r->key[3] || r->key[4] || k->vin_u || k->vin_s ||
        k->fs_variant || k->early_bounds || k->samples_off || k->alpha_func || k->gl_depth != gl_depth ||
        k->depth_clamp || k->poly_mode || k->patch_cp) return 0;
    for (int i = 0; i < 5; i++) if (k->tex_u[i] || k->tex_s[i]) return 0;
    return 1;
}

enum { VKPR_MAX = 16384, VKPR_WINDOW = 300 };
typedef struct {
    uint64_t hash;
    uint32_t first, frames, build_us, blocked_us, skips, age;
} vkpr_row;
typedef struct { pwhdr2 header; uint8_t uuid[16]; vkpr_row rows[]; } vkpr_file;
static inline size_t vkpr_size(uint32_t n) { return sizeof(vkpr_file) + n * sizeof(vkpr_row); }
static inline void vkpr_seal(vkpr_file *f, uint32_t n, const uint8_t uuid[16]) {
    f->header = (pwhdr2){"NXVKPR1", sizeof(vkpr_row), n, vka_pw_layout(), 0};
    memcpy(f->uuid, uuid, 16);
    f->header.sum = vka_pw_sum((const uint8_t *)f, vkpr_size(n));
}
// V2 adds a checksummed trailer. V1 observations still rank exact draws.
typedef struct { uint32_t built, used; } vkpr_feedback;
static inline size_t vkpr_bytes(uint32_t n) { return vkpr_size(n) + sizeof(vkpr_feedback); }
static inline vkpr_feedback vkpr_read_feedback(const vkpr_file *f) {
    vkpr_feedback value = {0};
    if (f && !memcmp(f->header.magic, "NXVKPR2", 8))
        memcpy(&value, f->rows + f->header.n, sizeof value);
    return value;
}
static inline void vkpr_save_feedback(vkpr_file *f, uint32_t n, const uint8_t uuid[16], vkpr_feedback value) {
    f->header = (pwhdr2){"NXVKPR2", sizeof(vkpr_row), n, vka_pw_layout(), 0};
    memcpy(f->uuid, uuid, 16);
    memcpy(f->rows + n, &value, sizeof value);
    f->header.sum = vka_pw_sum((const uint8_t *)f, vkpr_bytes(n));
}
static inline int vkpr_low_reuse(vkpr_feedback value, uint32_t matched, uint32_t prior) {
    return prior >= 16 && matched * 4ull >= prior * 3ull && value.built >= 16 && value.used * 10ull < value.built;
}
static inline int vkpr_valid(const vkpr_file *f, size_t len, const uint8_t uuid[16]) {
    if (len < sizeof *f || f->header.n > VKPR_MAX) return 0;
    int legacy = !memcmp(f->header.magic, "NXVKPR1", 8);
    if ((!legacy && memcmp(f->header.magic, "NXVKPR2", 8)) ||
        len != (legacy ? vkpr_size(f->header.n) : vkpr_bytes(f->header.n)) ||
        f->header.gkey_size != sizeof(vkpr_row) || f->header.layout != vka_pw_layout() ||
        memcmp(f->uuid, uuid, 16) || f->header.sum != vka_pw_sum((const uint8_t *)f, len)) return 0;
    vkpr_feedback value = vkpr_read_feedback(f);
    if (value.used > value.built) return 0;
    for (uint32_t i = 0; i < f->header.n; i++)
        if (!f->rows[i].frames || f->rows[i].age > 3 || (i && f->rows[i-1].hash >= f->rows[i].hash)) return 0;
    return 1;
}
static inline int vkpr_cmp(const void *a, const void *b) {
    uint64_t x = ((const vkpr_row *)a)->hash, y = ((const vkpr_row *)b)->hash;
    return (x > y) - (x < y);
}
static inline const vkpr_row *vkpr_find(const vkpr_file *f, uint64_t hash) {
    vkpr_row key = {.hash = hash};
    return f ? bsearch(&key, f->rows, f->header.n, sizeof key, vkpr_cmp) : NULL;
}
static inline uint32_t vkpr_max(uint32_t a, uint32_t b) { return a > b ? a : b; }
// Merge once per launch, always against the original snapshot. A cache hit
// gradually discounts frame-path stalls. Quitting in the menu does not age a race.
static inline vkpr_row vkpr_update(vkpr_row prior, vkpr_row run, uint64_t frame) {
    if (!run.frames) {
        if (frame > (uint64_t)prior.first + VKPR_WINDOW) prior.age++;
        return prior;
    }
    run.blocked_us = vkpr_max(run.blocked_us, prior.blocked_us / 2);
    // Warm driver-cache hits say little about the cost of a cold build.
    // Keep that high-water mark while the exact key and device UUID match.
    // The blocking and skip penalties above and below still decay.
    run.build_us = vkpr_max(run.build_us, prior.build_us);
    run.skips = vkpr_max(run.skips, prior.skips / 2);
    return run;
}
// Estimate when compilation must start to finish before first use at 60 Hz.
// Preserve the observed frame for scene alignment. Never reach further back
// than the existing lookahead, even for an outlier or a corrupt duration.
enum { VKPR_AHEAD = 120 };
static inline uint32_t vkpr_start(const vkpr_row *r) {
    uint64_t us = vkpr_max(r->blocked_us, r->build_us);
    uint32_t lead = (uint32_t)(us * 60 / 1000000);
    if (lead > VKPR_AHEAD) lead = VKPR_AHEAD;
    return r->first > lead ? r->first - lead : 0;
}
// Window first, then observed frame-path stalls, skipped draws, build cost
// and recurrence. Unknown records keep their relative order. Never mix the
// native mesh prefix or compute lanes into the graphics sort.
static inline uint64_t vkpr_priority(const vkpr_row *r) {
    if (!r) return UINT64_C(1) << 62;
    uint64_t cost = (uint64_t)r->blocked_us * 4 + (uint64_t)r->skips * 1000 + r->build_us +
                    (r->frames < 300 ? r->frames : 300) * 50;
    return ((uint64_t)r->age << 62) | ((uint64_t)(vkpr_start(r) / VKPR_WINDOW) << 37) |
           (((UINT64_C(1) << 37) - 1) - (cost < (UINT64_C(1) << 37) ? cost : (UINT64_C(1) << 37) - 1));
}
static inline int vkpr_item_cmp(const void *a, const void *b) {
    const vkpo_item *x = a, *y = b;
    if (x->priority != y->priority) return x->priority < y->priority ? -1 : 1;
    return (x->off > y->off) - (x->off < y->off);
}
// Only compact the queue. Record offsets also index persistent history when
// removing stale shaders. Never rewrite a static key as a dynamic one.
static inline int vkpr_compatible(const pwrec *r, const uint8_t *kb, int vin_static, int memu) {
    if (r->kind == VKA_PW_CS) return 1;
    if (r->kind == VKA_PW_MESH && memu) return 0;
    uint32_t mode;
    memcpy(&mode, kb + offsetof(vka_gkey, vin_static), sizeof mode);
    return mode == (uint32_t)vin_static;
}
static inline uint32_t vkpr_filter(vkpo_queue *q, const uint8_t *buf, int vin_static, int memu) {
    uint32_t w = 0, mesh = 0;
    for (uint32_t i = 0; i < q->n; i++) {
        const uint8_t *p = buf + q->items[i].off;
        pwrec r; memcpy(&r, p, sizeof r);
        if (!vkpr_compatible(&r, p + sizeof r, vin_static, memu)) continue;
        mesh += r.kind == VKA_PW_MESH;
        q->items[w++] = q->items[i];
    }
    uint32_t skipped = q->n - w;
    q->n = w;
    if (q->limit > w) q->limit = w;
    q->nm = mesh;
    q->head = mesh < q->limit ? mesh : q->limit;
    return skipped;
}
// On a repeat with a matching driver cache, spend the fraction of the
// default prediction budget that exact records did not cover. A small
// sample (e.g. a logo) says little, so keep the full budget. Leave 10%
// for unseen scenes even if every previous request is already in the queue.
static inline int vkpr_prediction_ms(uint32_t matched, uint32_t prior) {
    if (prior < 64 || !matched) return 3000;
    if (matched >= prior) return 300;
    return (int)vkpr_max(300, (uint32_t)(3000ull * (prior - matched) / prior));
}
static inline uint32_t vkpr_order(vkpo_queue *q, const uint8_t *buf, const vkpr_file *f) {
    if (!f) return 0;
    uint32_t n = 0, i = q->nm;
    for (; i < q->n && q->items[i].kind == VKA_PW_GFX; i++) {
        const uint8_t *p = buf + q->items[i].off;
        pwrec r; memcpy(&r, p, sizeof r);
        const vkpr_row *row = vkpr_find(f, vka_pw_hash(&r, p + sizeof r));
        q->items[i].priority = vkpr_priority(row);
        q->items[i].first = row && !row->age && row->first != UINT32_MAX ? row->first + 1 : 0;
        if (row) n++;
    }
    if (n) qsort(q->items + q->nm, i - q->nm, sizeof *q->items, vkpr_item_cmp);
    return n;
}
// Only used for a slow lookup. Compare the complete captured state, including
// instance bindings and compute image retyping. The input is the validated list.
static inline const char *vkpr_reason(const uint8_t *buf, size_t len, const pwrec *want, const void *key) {
    const char *why = "unseen shaders";
    for (size_t off = 0; off + sizeof(pwrec) <= len;) {
        pwrec r;
        memcpy(&r, buf + off, sizeof r);
        const uint8_t *kb = buf + off + sizeof r;
        size_t bytes = vka_pw_size(&r);
        if (bytes < sizeof r || bytes > len - off) break;
        off += bytes;
        if (r.kind != want->kind || memcmp(r.key, want->key, sizeof r.key)) continue;
        if (r.klen == want->klen && !memcmp(r.inst, want->inst, sizeof r.inst) &&
            (!r.klen || !memcmp(kb, key, r.klen))) return "exact record";
        why = "different state";
    }
    return why;
}

// Only workers touch the cursor, under the queue lock. A first draw seen in
// the last run predicts its neighbours even when the player skips a menu.
// A known draw aligns the two runs. Keep moving through a stretch with
// no new keys for at most one window. Quantize to avoid resetting the
// cursor every frame and stop following a scene after a long pause.
static inline uint32_t vkpr_scene(uint64_t anchor, uint32_t frame) {
    uint32_t hint = (uint32_t)anchor, elapsed = frame - (uint32_t)(anchor >> 32);
    if (!hint || elapsed >= VKPR_WINDOW) return 0;
    uint32_t step = elapsed / 30 * 30;
    return hint > UINT32_MAX - step ? 0 : hint + step;
}
// Estimate one more speculative job from observed wall time. Always
// sample the first jobs and never subtract past the deadline. With several
// workers a job takes one of them that many times the wall time per job.
static inline int vkpr_fits(uint64_t elapsed, uint64_t budget, uint32_t done, uint32_t workers) {
    if (workers < 1) workers = 1;
    return elapsed < budget && (done < 4 || elapsed * workers / done <= budget - elapsed);
}
// Whether the pass over the profile's pairs may go on. The preparation starts while the game boots, and until a frame waits for it (held) its time costs nobody
// anything: the budget and the estimate count from there on only. A budget the user gave (not automatic) is always kept.
static inline int vkpr_parts_time(int automatic, int held, uint64_t now, uint64_t end) {
    return (automatic && !held) || now < end;
}
static inline int vkpr_parts_next(int automatic, int held, uint64_t now, uint64_t start, uint64_t end, uint32_t done, uint32_t workers) {
    if (!vkpr_parts_time(automatic, held, now, end)) return 0;
    return !automatic || !held || vkpr_fits(now - start, end - start, done, workers);
}
// Exact records get first use of the default startup budget. A shorter
// history-based allowance also caps the time spent after exact work.
static inline int vkpr_remaining_ms(int budget, uint64_t elapsed_ms) {
    if (elapsed_ms >= 3000) return 0;
    int left = 3000 - (int)elapsed_ms;
    return budget < left ? budget : left;
}
// Take up to eight pending draws from the next 120 frames, then service
// the ordinary queue. Cost order breaks ties inside a 300-frame window.
typedef struct { uint32_t anchor, cursor, left; } vkpr_cursor;
static inline int vkpr_follow(vkpo_queue *q, vkpr_cursor *c, uint32_t hint, int tid, uint32_t *idx) {
    if (!hint || tid < 0 || tid >= VKPO_MAX_THREADS || !q->items || q->head >= q->limit) return 0;
    if (c->anchor != hint) {
        c->anchor = hint;
        c->left = 8;
        // A pending draw may have moved into the preceding start window.
        uint64_t window = (vkpr_max(hint - 1, VKPR_AHEAD) - VKPR_AHEAD) / VKPR_WINDOW;
        uint32_t lo = q->head, hi = q->limit;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            if (q->items[mid].kind == VKA_PW_GFX && (q->items[mid].priority >> 37) < window) lo = mid + 1;
            else hi = mid;
        }
        c->cursor = lo;
        return 0;   // reserve one normal pick per change of scene
    }
    if (!c->left) return 0;
    if (c->cursor < q->head) c->cursor = q->head;
    while (c->cursor < q->limit) {
        uint32_t i = c->cursor++;
        vkpo_item *it = &q->items[i];
        if (it->kind != VKA_PW_GFX || (it->priority >> 37) > ((uint64_t)hint - 1 + VKPR_AHEAD) / VKPR_WINDOW) break;
        if (it->state || it->first < hint || it->first - hint > VKPR_AHEAD) continue;
        it->state = 1;
        q->slots[tid] = (vkpo_slot){.active = 1};
        while (q->head < q->limit && q->items[q->head].state) q->head++;
        c->left--;
        *idx = i;
        return 1;
    }
    c->left = 0;
    return 0;
}

// A sustained change in cadence warrants reducing speculative concurrency.
// Track the local cadence so 30 Hz titles and intentional caps work too.
typedef struct { uint64_t last, period; unsigned late; } vkpr_pace;
static inline int vkpr_lag(vkpr_pace *p, uint64_t now) {
    uint64_t dt = now - p->last;
    p->last = now;
    if (!p->period || dt > 250000000 || dt < 4000000) {
        p->period = dt >= 4000000 && dt <= 250000000 ? dt : 0;
        p->late = 0;
        return 0;
    }
    p->late = dt > p->period + p->period / 3 ? p->late + 1 : 0;
    p->period = (15 * p->period + dt) / 16;
    return p->late >= 2;
}

// Merge the sorted observations with the previous run. Reserve enough space
// for every new row before retaining observations from unreached scenes.
static inline uint32_t vkpr_merge(vkpr_row *out, const vkpr_file *old, const vkpr_row *run, uint32_t n, uint64_t frame) {
    uint32_t i = 0, j = 0, w = 0, m = old ? old->header.n : 0;
    while (j < n || i < m) {
        vkpr_row prev = {0}, cur = {0};
        if (i < m && (j == n || old->rows[i].hash <= run[j].hash)) prev = old->rows[i++];
        if (j < n && (!prev.frames || run[j].hash == prev.hash)) {
            cur = run[j++];
            while (j < n && run[j].hash == cur.hash) {
                if (run[j].blocked_us > cur.blocked_us) cur = run[j];
                j++;
            }
        }
        vkpr_row merged = vkpr_update(prev, cur, frame);
        if (merged.age <= 3 && w + (n - j) < VKPR_MAX) out[w++] = merged;
    }
    return w;
}
#endif
