// Prewarm list ordering and heavy-compute lane scheduler (dm/gfx/vk_android/vka_pworder.h; vka_pso.c pw_start / pw_main):
// graphics keys before compute keys (preserving first-made order within each kind), heavy-compute lane cap N with skip-ahead and no dropped keys, and
// DM_VK_PREWARM_ORDER=0 restoring v0.3.51's order.
#include "../../gfx/vk_android/vka_pwrank.h"
#include <stdio.h>
#include <string.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { uint64_t key; int heavy; } rec_spec;

static size_t make_list(uint8_t *buf, const uint8_t *kinds, const uint64_t *keys, int n) {
    vka_gkey k; memset(&k, 0, sizeof k);
    k.cfmt[0] = 37; k.dfmt = 126; k.ncolor = 1; k.samples = 1; k.topo = 3; k.att[0].mask = 0xf;
    uint32_t gkl = (uint32_t)offsetof(vka_gkey, va);
    size_t o = 0;
    for (int i = 0; i < n; i++) {
        pwrec r; memset(&r, 0, sizeof r);
        r.kind = kinds[i];
        r.key[0] = keys[i];
        if (kinds[i] == VKA_PW_MESH) { r.key[1] = keys[i] + 1000; r.klen = gkl; }
        else if (kinds[i] == VKA_PW_CS) { r.klen = 0; }
        else { r.klen = gkl; }
        memcpy(buf + o, &r, sizeof r);
        memset(buf + o + sizeof r, 0, vka_pw_size(&r) - sizeof r);
        if (r.klen) memcpy(buf + o + sizeof r, &k, r.klen);
        o += vka_pw_size(&r);
    }
    return o;
}

typedef struct { const uint64_t *heavy_keys; int n_heavy; } heavy_ctx;
static int test_is_heavy(void *ctx, uint64_t key) {
    const heavy_ctx *hc = ctx;
    for (int i = 0; i < hc->n_heavy; i++) if (hc->heavy_keys[i] == key) return 1;
    return 0;
}

static void test_ordering(void) {
    static uint8_t buf[1 << 16];
    const uint8_t kinds[8] = {VKA_PW_CS, VKA_PW_GFX, VKA_PW_MESH, VKA_PW_CS, VKA_PW_GFX, VKA_PW_MESH, VKA_PW_CS, VKA_PW_GFX};
    const uint64_t keys[8] = {10, 20, 30, 40, 50, 60, 70, 80};
    make_list(buf, kinds, keys, 8);

    vkpo_queue q;
    CHECK(vkpo_init(&q, buf, 8, 8192, 1, 1, 1000000000ull), "init order=1");
    CHECK(q.nm == 2, "2 mesh keys at front (got %u)", q.nm);
    const uint8_t exp1_k[8] = {VKA_PW_MESH, VKA_PW_MESH, VKA_PW_GFX, VKA_PW_GFX, VKA_PW_GFX, VKA_PW_CS, VKA_PW_CS, VKA_PW_CS};
    const uint64_t exp1_key[8] = {30, 60, 20, 50, 80, 10, 40, 70};
    for (int i = 0; i < 8; i++) {
        pwrec r; memcpy(&r, buf + q.items[i].off, sizeof r);
        CHECK(r.kind == exp1_k[i] && r.key[0] == exp1_key[i], "order=1 slot %d: kind %u key %llu (expected %u %llu)",
              i, r.kind, (unsigned long long)r.key[0], exp1_k[i], (unsigned long long)exp1_key[i]);
    }
    vkpo_free(&q);

    // DM_VK_PREWARM_ORDER=0 restores v0.3.51 order: mesh, compute, graphics
    CHECK(vkpo_init(&q, buf, 8, 8192, 0, 1, 1000000000ull), "init order=0");
    CHECK(q.nm == 2, "order=0 still has 2 mesh keys");
    const uint8_t exp0_k[8] = {VKA_PW_MESH, VKA_PW_MESH, VKA_PW_CS, VKA_PW_CS, VKA_PW_CS, VKA_PW_GFX, VKA_PW_GFX, VKA_PW_GFX};
    const uint64_t exp0_key[8] = {30, 60, 10, 40, 70, 20, 50, 80};
    for (int i = 0; i < 8; i++) {
        pwrec r; memcpy(&r, buf + q.items[i].off, sizeof r);
        CHECK(r.kind == exp0_k[i] && r.key[0] == exp0_key[i], "order=0 slot %d: kind %u key %llu (expected %u %llu)",
              i, r.kind, (unsigned long long)r.key[0], exp0_k[i], (unsigned long long)exp0_key[i]);
    }
    vkpo_free(&q);
}

// Simulate T threads pulling from vkpo_queue (with a mixed raw item array so skip-ahead over held heavy compute keys to graphics keys is directly tested too).
typedef struct { int active; uint32_t item_idx; uint64_t finish_ns; int is_heavy_cs; } sim_th;
static void sim_run(const uint8_t *kinds, const uint64_t *keys, const uint64_t *dur_ms, int n, const uint64_t *heavy_keys, int n_heavy,
                    int lanes, uint64_t heavy_ms, int order_first, int nthreads, int *max_heavy_seen, int *gfx_skipped_ahead) {
    static uint8_t buf[1 << 16];
    make_list(buf, kinds, keys, n);
    vkpo_queue q;
    CHECK(vkpo_init(&q, buf, (uint32_t)n, 8192, 1, lanes, heavy_ms * 1000000ull), "sim init");
    if (!order_first) {
        // Re-seed items in original input order (bypassing graphics-first sort) to exercise skip-ahead from heavy compute -> graphics directly
        size_t o = 0;
        for (int i = 0; i < n; i++) {
            pwrec r; memcpy(&r, buf + o, sizeof r);
            q.items[i] = (vkpo_item){.off = o, .cs_key = r.kind == VKA_PW_CS ? r.key[0] : 0, .kind = r.kind, .state = 0};
            o += vka_pw_size(&r);
        }
        q.nm = 0; q.head = 0;
    }

    heavy_ctx hc = {heavy_keys, n_heavy};
    int seen[64] = {0};
    sim_th th[8]; memset(th, 0, sizeof th);
    uint64_t now = 1000000ull;   // 1 ms (non-zero so t0_ns > 0)
    *max_heavy_seen = 0;
    *gfx_skipped_ahead = 0;
    int started_order[64], n_started = 0;

    for (int step = 0; step < 100000; step++) {
        // Finish any threads whose time reached now
        for (int t = 0; t < nthreads; t++) {
            if (th[t].active && th[t].finish_ns <= now) {
                vkpo_done(&q, t);
                th[t].active = 0;
            }
        }
        // Let idle threads pick
        int all_idle = 1, any_wait = 0;
        for (int t = 0; t < nthreads; t++) {
            if (th[t].active) { all_idle = 0; continue; }
            uint32_t idx = 0; int wait = 0;
            if (vkpo_pick(&q, t, now, test_is_heavy, &hc, &idx, &wait)) {
                vkpo_compiling(&q, t, now);
                pwrec r; memcpy(&r, buf + q.items[idx].off, sizeof r);
                uint64_t orig = 0;
                for (int k = 0; k < n; k++) if (keys[k] == r.key[0]) { orig = (uint64_t)k; break; }
                seen[orig]++;
                started_order[n_started++] = (int)orig;
                if (r.kind == VKA_PW_GFX) {
                    for (uint32_t j = q.head; j < idx; j++) {
                        if (!q.items[j].state && q.items[j].kind == VKA_PW_CS) { (*gfx_skipped_ahead)++; break; }
                    }
                }
                int h = r.kind == VKA_PW_CS && (test_is_heavy(&hc, r.key[0]) || dur_ms[orig] >= heavy_ms);
                th[t] = (sim_th){.active = 1, .item_idx = idx, .finish_ns = now + dur_ms[orig] * 1000000ull, .is_heavy_cs = h};
                all_idle = 0;
            } else if (wait) {
                any_wait = 1;
            }
        }
        int cur_heavy = 0;
        for (int t = 0; t < nthreads; t++) {
            if (!th[t].active) continue;
            pwrec r; memcpy(&r, buf + q.items[th[t].item_idx].off, sizeof r);
            if (r.kind == VKA_PW_CS && (test_is_heavy(&hc, r.key[0]) || (now - q.slots[t].t0_ns) >= heavy_ms * 1000000ull)) cur_heavy++;
        }
        if (cur_heavy > *max_heavy_seen) *max_heavy_seen = cur_heavy;
        if (all_idle && !any_wait) break;
        // Advance clock to earliest completion (or heavy_ms boundary if an unknown compute crosses it)
        uint64_t next_t = UINT64_MAX;
        for (int t = 0; t < nthreads; t++) if (th[t].active && th[t].finish_ns < next_t) next_t = th[t].finish_ns;
        CHECK(next_t != UINT64_MAX, "deadlock: threads waiting with no active compile");
        if (next_t == UINT64_MAX) break;
        now = next_t;
    }
    for (int i = 0; i < n; i++) CHECK(seen[i] == 1, "key %d seen %d times (must be 1)", i, seen[i]);
    CHECK(n_started == n, "started %d of %d keys", n_started, n);
    vkpo_free(&q);
}

static void test_heavy_lanes(void) {
    // 1) Mixed list (bypassing graphics sort) with 3 heavy compute keys (5000 ms), 1 non-heavy compute (50 ms), 2 graphics (50 ms):
    //    with lanes=1, thread 0 takes heavy CS 0; threads 1..3 skip heavy CS 1, 2 to run non-heavy CS and GFX, then come back to CS 1, 2.
    {
        const uint8_t kinds[6] = {VKA_PW_CS, VKA_PW_CS, VKA_PW_CS, VKA_PW_CS, VKA_PW_GFX, VKA_PW_GFX};
        const uint64_t keys[6] = {101, 102, 103, 104, 201, 202};
        const uint64_t dur[6] = {5000, 5000, 5000, 50, 50, 50};
        const uint64_t heavy[3] = {101, 102, 103};
        int max_h = 0, skipped = 0;
        sim_run(kinds, keys, dur, 6, heavy, 3, 1, 1000, 0, 4, &max_h, &skipped);
        CHECK(max_h == 1, "lanes=1: at most 1 heavy compute at a time (saw %d)", max_h);
        CHECK(skipped > 0, "other threads skipped held compute keys to run graphics keys (%d)", skipped);
    }
    // 2) lanes=2 allows 2 heavy compute keys concurrently, never 3
    {
        const uint8_t kinds[6] = {VKA_PW_CS, VKA_PW_CS, VKA_PW_CS, VKA_PW_CS, VKA_PW_GFX, VKA_PW_GFX};
        const uint64_t keys[6] = {101, 102, 103, 104, 201, 202};
        const uint64_t dur[6] = {5000, 5000, 5000, 50, 50, 50};
        const uint64_t heavy[4] = {101, 102, 103, 104};
        int max_h = 0, skipped = 0;
        sim_run(kinds, keys, dur, 6, heavy, 4, 2, 1000, 0, 4, &max_h, &skipped);
        CHECK(max_h == 2, "lanes=2: 2 heavy compute at once (saw %d)", max_h);
        CHECK(skipped > 0, "lanes=2: remaining threads skipped to graphics (%d)", skipped);
    }
    // 3) Unknown compute key already running > DM_VK_PREWARM_HEAVY_MS occupies the heavy lane, holding .heavy keys until it finishes
    {
        const uint8_t kinds[4] = {VKA_PW_CS, VKA_PW_CS, VKA_PW_CS, VKA_PW_GFX};
        const uint64_t keys[4] = {301, 302, 303, 401};
        const uint64_t heavy[1] = {303};   // 301 is NOT in .heavy yet, takes 4000 ms; 302 is fast (50 ms) so thread 1 finishes at 50 ms
        static uint8_t buf[1 << 16];
        make_list(buf, kinds, keys, 4);
        vkpo_queue q;
        CHECK(vkpo_init(&q, buf, 4, 8192, 0, 1, 1000000000ull), "age init");
        heavy_ctx hc = {heavy, 1};
        uint32_t idx = 0; int wait = 0;
        CHECK(vkpo_pick(&q, 0, 1000000ull, test_is_heavy, &hc, &idx, &wait) && idx == 0, "t0 picks unknown 301");
        vkpo_compiling(&q, 0, 1000000ull);
        // At +500 ms (< 1000 ms), 301 has NOT exceeded heavy_ms yet, so 303 is allowed; at +1500 ms (> 1000 ms), 301 occupies the lane so 303 is held and t1 skips to gfx 401!
        CHECK(vkpo_heavy_active(&q, 501000000ull) == 0, "under heavy_ms: 0 heavy active");
        CHECK(vkpo_heavy_active(&q, 1001000000ull) == 1, "at heavy_ms: 301 occupies heavy lane");
        CHECK(vkpo_pick(&q, 1, 1500000000ull, test_is_heavy, &hc, &idx, &wait) && idx == 1, "t1 picks 302");
        vkpo_done(&q, 1);
        CHECK(vkpo_pick(&q, 1, 1500000000ull, test_is_heavy, &hc, &idx, &wait) && idx == 3, "t1 skips held 303 and picks gfx 401");
        vkpo_done(&q, 1);
        CHECK(!vkpo_pick(&q, 1, 1500000000ull, test_is_heavy, &hc, &idx, &wait) && wait == 1, "only held 303 remains while 301 runs > heavy_ms");
        vkpo_done(&q, 0);
        CHECK(vkpo_pick(&q, 1, 4001000000ull, test_is_heavy, &hc, &idx, &wait) && idx == 2, "once 301 finishes, t1 picks held 303");
        vkpo_free(&q);
    }
    // 4) Graphics-first full end-to-end simulation: graphics all run before compute, heavy lanes <= 1, no key dropped
    {
        const uint8_t kinds[8] = {VKA_PW_CS, VKA_PW_CS, VKA_PW_GFX, VKA_PW_CS, VKA_PW_GFX, VKA_PW_CS, VKA_PW_GFX, VKA_PW_GFX};
        const uint64_t keys[8] = {501, 502, 503, 504, 505, 506, 507, 508};
        const uint64_t dur[8] = {4000, 4000, 50, 4000, 50, 40, 50, 50};
        const uint64_t heavy[3] = {501, 502, 504};
        int max_h = 0, skipped = 0;
        sim_run(kinds, keys, dur, 8, heavy, 3, 1, 1000, 1, 4, &max_h, &skipped);
        CHECK(max_h == 1, "full graphics-first sim: max heavy <= 1 (%d)", max_h);
    }
    // 5) Edge cases: heavy_lanes <= 0 clamps to 1; DM_VK_PREWARM_MAX caps limit; empty list exits cleanly
    {
        static uint8_t buf[1 << 16];
        const uint8_t kinds[3] = {VKA_PW_CS, VKA_PW_GFX, VKA_PW_GFX};
        const uint64_t keys[3] = {601, 602, 603};
        make_list(buf, kinds, keys, 3);
        vkpo_queue q;
        CHECK(vkpo_init(&q, buf, 3, 2, 1, 0, 0), "lanes 0 clamps to 1");
        CHECK(q.heavy_lanes == 1 && q.limit == 2, "lanes=%d limit=%u", q.heavy_lanes, q.limit);
        uint32_t idx = 0; int wait = 0;
        CHECK(vkpo_pick(&q, 0, 1000, NULL, NULL, &idx, &wait) && idx == 0, "first gfx");
        CHECK(vkpo_pick(&q, 1, 1000, NULL, NULL, &idx, &wait) && idx == 1, "second gfx");
        CHECK(!vkpo_pick(&q, 2, 1000, NULL, NULL, &idx, &wait) && !wait, "stops at DM_VK_PREWARM_MAX=2");
        CHECK(!vkpo_has_pending(&q), "nothing pending after limit");
        vkpo_free(&q);

        CHECK(vkpo_init(&q, buf, 0, 8192, 1, 1, 1000), "empty list");
        CHECK(!vkpo_pick(&q, 0, 1000, NULL, NULL, &idx, &wait) && !wait, "empty list finishes immediately");
        vkpo_free(&q);
    }
}

static void test_follow_budget(void) {
    vkpo_item items[12] = {0};
    vkpo_queue q = {.items = items, .n = 12, .limit = 12, .heavy_lanes = 1};
    vkpr_cursor c = {0};
    for (unsigned i = 0; i < 12; i++) {
        vkpr_row row = {.first = 299 + i, .frames = 1};
        items[i] = (vkpo_item){.kind = VKA_PW_GFX, .first = row.first + 1, .priority = vkpr_priority(&row)};
    }
    int wait;
    uint32_t idx;
    CHECK(!vkpr_follow(&q, &c, 300, 0, &idx), "normal work first");
    CHECK(vkpo_pick(&q, 0, 0, NULL, NULL, &idx, &wait) && idx == 0, "ordinary claim");
    vkpo_done(&q, 0);
    for (uint32_t i = 1; i <= 8; i++) {
        CHECK(vkpr_follow(&q, &c, 300, 0, &idx) && idx == i, "follow across window %u", i);
        vkpo_done(&q, 0);
    }
    CHECK(!vkpr_follow(&q, &c, 300, 0, &idx), "bounded lookahead");
    CHECK(vkpo_pick(&q, 0, 0, NULL, NULL, &idx, &wait) && idx == 9, "resume normal order");
    vkpo_done(&q, 0);
    CHECK(!vkpr_follow(&q, &c, 1, 0, &idx) && !vkpr_follow(&q, &c, 1, 0, &idx), "outside horizon");
}

static void test_learn(void) {
    uint8_t uuid[16] = {5}, buf[8192];
    uint8_t kinds[] = {VKA_PW_CS, VKA_PW_GFX, VKA_PW_MESH, VKA_PW_GFX, VKA_PW_GFX, VKA_PW_GFX};
    uint64_t keys[] = {11, 12, 13, 14, 15, 16};
    size_t list_size = make_list(buf, kinds, keys, 6);
    vkpo_queue q;
    CHECK(vkpo_init(&q, buf, 6, 3, 1, 1, 1), "rank queue");
    vkpr_file *f = calloc(1, vkpr_bytes(3));
    size_t off[6];
    for (int i = 0; i < 6; i++) off[i] = q.items[i].off;
    for (int i = 0; i < 3; i++) {
        pwrec r; memcpy(&r, buf + off[i+2], sizeof r);
        f->rows[i] = (vkpr_row){.hash = vka_pw_hash(&r, buf + off[i+2] + sizeof r),
                                 .first = i ? 30 : 850, .frames = 4, .blocked_us = i == 1 ? 2 : 80000};
    }
    qsort(f->rows, 3, sizeof *f->rows, vkpr_cmp);
    vkpr_seal(f, 3, uuid);
    CHECK(vkpr_valid(f, vkpr_size(3), uuid), "rank file");
    CHECK(!vkpr_valid(f, vkpr_size(3)-1, uuid), "short file");
    uuid[3]++;
    CHECK(!vkpr_valid(f, vkpr_size(3), uuid), "different driver");
    uuid[3]--;
    f->rows[0].frames++;
    CHECK(!vkpr_valid(f, vkpr_size(3), uuid), "damaged row");
    f->rows[0].frames--;
    CHECK(!vkpr_read_feedback(f).built, "legacy ranking has no feedback");
    vkpr_save_feedback(f, 3, uuid, (vkpr_feedback){20, 21});
    CHECK(!vkpr_valid(f, vkpr_bytes(3), uuid), "impossible reuse count");
    vkpr_save_feedback(f, 3, uuid, (vkpr_feedback){20, 0});
    CHECK(vkpr_valid(f, vkpr_bytes(3), uuid) && !vkpr_valid(f, vkpr_size(3), uuid), "feedback length");
    CHECK(vkpr_low_reuse(vkpr_read_feedback(f), 48, 63), "unused predictions with good coverage");
    CHECK(!vkpr_low_reuse((vkpr_feedback){15, 0}, 63, 63) &&
          !vkpr_low_reuse((vkpr_feedback){20, 2}, 63, 63) &&
          !vkpr_low_reuse((vkpr_feedback){20, 0}, 46, 63), "retain exploration");
    ((uint8_t *)f)[vkpr_size(3)]++;
    CHECK(!vkpr_valid(f, vkpr_bytes(3), uuid), "damaged feedback");
    ((uint8_t *)f)[vkpr_size(3)]--;
    CHECK(vkpr_order(&q, buf, NULL) == 0 && q.items[1].off == off[1], "no history");
    CHECK(vkpr_order(&q, buf, f) == 3, "three exact hits");
    CHECK(q.items[0].off == off[0] && q.items[5].off == off[5], "mesh and compute positions preserved");
    CHECK(q.items[1].off == off[4] && q.items[2].off == off[3] && q.items[3].off == off[2],
          "sort before budget cutoff by scene then stall cost");
    CHECK(q.limit == 3 && q.items[4].off == off[1], "no extra work");
    vkpr_cursor cursor = {0};
    uint32_t picked;
    CHECK(!vkpr_follow(&q, &cursor, 801, 0, &picked), "regular work on scene change");
    CHECK(!vkpr_follow(&q, &cursor, 801, 0, &picked), "never follow past key budget");
    q.limit = 6;
    CHECK(!vkpr_follow(&q, &cursor, 800, 0, &picked), "reserve normal pick");
    CHECK(vkpr_follow(&q, &cursor, 800, 0, &picked) && picked == 3 && q.head == 1, "jump to nearby prior draw");
    CHECK(!vkpr_follow(&q, &cursor, 800, 1, &picked), "no duplicate or compute picks");
    CHECK(!vkpr_follow(&q, &cursor, 1, 0, &picked), "scene rewind");
    CHECK(vkpr_follow(&q, &cursor, 1, 0, &picked) && picked == 1, "prior frame zero");
    CHECK(vkpr_follow(&q, &cursor, 1, 1, &picked) && picked == 2 && q.head == 4, "skip claimed records");
    vkpr_pace pace = {0};
    CHECK(!vkpr_lag(&pace, 1000000000) && !vkpr_lag(&pace, 1033000000), "establish cadence");
    CHECK(!vkpr_lag(&pace, 1099000000) && vkpr_lag(&pace, 1165000000), "sustained lag");
    CHECK(!vkpr_lag(&pace, 1198000000) && !vkpr_lag(&pace, 2198000000), "recover and ignore pause");
    pwrec rec; memcpy(&rec, buf + off[2], sizeof rec);
    const void *body = buf + off[2] + sizeof rec;
    CHECK(!strcmp(vkpr_reason(buf, list_size, &rec, body), "exact record"), "record match");
    rec.inst[0]++;
    CHECK(!strcmp(vkpr_reason(buf, list_size, &rec, body), "different state"), "variant miss");
    rec.key[0] = 100;
    CHECK(!strcmp(vkpr_reason(buf, list_size, &rec, body), "unseen shaders"), "missing shader");
    q.limit = 3;
    CHECK(vkpr_fits(0, 3000, 0, 1) && vkpr_fits(2400, 3000, 4, 1), "sample jobs and admit exact fit");
    CHECK(!vkpr_fits(2500, 3000, 4, 1) && vkpr_fits(2500, 3000, 6, 1), "adjust to measured throughput");
    CHECK(!vkpr_fits(3001, 3000, 0, 1), "no budget underflow");
    CHECK(vkpr_fits(2900, 3000, 3, 4) && vkpr_fits(2400, 3000, 4, 0), "the first jobs are samples; no worker counts as one");
    CHECK(vkpr_fits(2400, 3000, 16, 4) && !vkpr_fits(2500, 3000, 16, 4), "a job of four workers takes four times the wall time per job");
    CHECK(vkpr_parts_next(1, 0, 9000, 1000, 1000, 40, 4), "ahead of the game's first pipeline the pairs have all the time");
    CHECK(!vkpr_parts_next(1, 1, 9000, 1000, 1000, 40, 4) && !vkpr_parts_time(1, 1, 9000, 1000), "a frame that waits past the budget is not kept waiting");
    CHECK(vkpr_parts_next(1, 1, 1500, 1000, 4000, 4, 4) && !vkpr_parts_next(1, 1, 3500, 1000, 4000, 4, 4), "a frame that waits: the budget and the estimate hold");
    CHECK(!vkpr_parts_next(0, 0, 4000, 1000, 4000, 4, 4) && vkpr_parts_next(0, 0, 3999, 1000, 4000, 1, 4), "a budget the user gave is kept in either case");
    vkpr_row expensive = {.first = 301, .frames = 1, .build_us = 100000};
    vkpr_row cheap = {.first = 298, .frames = 1};
    CHECK(vkpr_start(&expensive) == 295 && vkpr_priority(&expensive) < vkpr_priority(&cheap),
          "start costly draws across a window boundary");
    CHECK(vkpr_start(&(vkpr_row){.first = 1, .blocked_us = UINT32_MAX}) == 0 &&
          vkpr_start(&(vkpr_row){.first = 500, .build_us = UINT32_MAX}) == 380, "bounded compile lead");
    vkpo_item pending = {.kind = VKA_PW_GFX, .first = 302, .priority = vkpr_priority(&expensive)};
    vkpo_queue near = {.items = &pending, .n = 1, .limit = 1};
    vkpr_cursor edge = {0};
    CHECK(!vkpr_follow(&near, &edge, 301, 0, &picked) && vkpr_follow(&near, &edge, 301, 0, &picked),
          "a shifted draw remains reachable by its actual first use");
    vkpr_row warm = vkpr_update(expensive, (vkpr_row){.frames = 2, .build_us = 30}, 600);
    CHECK(warm.build_us == 100000, "a driver cache hit retains the measured compile cost");
    vkpr_row prior = {.first = 1000, .frames = 4, .blocked_us = 60000, .skips = 8};
    CHECK(!vkpr_update(prior, (vkpr_row){0}, 550).age, "menu exit preserves later scene");
    CHECK(vkpr_update(prior, (vkpr_row){0}, 1500).age == 1, "unused history loses priority");
    vkpr_row cur = vkpr_update(prior, (vkpr_row){.frames = 1}, 1500);
    CHECK(cur.blocked_us == 30000 && cur.skips == 4, "decay after a hit");
    vkpr_row run[] = {{.frames = 1}, {.frames = 2, .blocked_us = 1}, {.hash = UINT64_MAX, .frames = 3}};
    vkpr_row out[6];
    CHECK(vkpr_merge(out, f, run, 3, 1500) == 5 && out[0].frames == 2 && out[4].frames == 3, "merge and deduplicate");
    CHECK(vkpr_merge(out, f, f->rows, 3, 1500) == 3, "repeat run");
    vkpr_pair a = {1, 2, 1}, b = {1, 2, 17};
    CHECK(vkpr_pair_cmp(&a, &b), "coverage bit changes the prediction");
    pwrec r = {.key = {1, 2}};
    vka_gkey k = {0};
    CHECK(vkpr_base(&r, &k, 0), "base pair");
    k.vin_u = 1;
    CHECK(!vkpr_base(&r, &k, 0), "retyped vertex shader is a different part");
    k.vin_u = 0; k.tex_s[4] = 4;
    CHECK(!vkpr_base(&r, &k, 0), "texture specialization");
    k.tex_s[4] = 0; r.inst[0] = 1;
    CHECK(!vkpr_base(&r, &k, 0), "instanced layout");
    CHECK(vkpr_filter(&q, buf, 0, 1) == 1 && q.nm == 0 && q.limit == 3 && q.head == 0,
          "compute mesh mode reclaims the mesh slot");
    CHECK(q.items[0].off == off[4], "filter retains original history offset");
    CHECK(vkpr_filter(&q, buf, 1, 0) == 4 && q.n == 1 && q.limit == 1 && q.items[0].kind == VKA_PW_CS,
          "exclude wrong vertex mode before applying budget");
    vkpo_free(&q);

    // A replacement draw list after a game update retains only exact matches.
    memcpy(f->rows, out, 3 * sizeof *out);
    vkpr_seal(f, 3, uuid);
    keys[4] += 100;  // The mesh prefix and compute suffix put this record at off[3].
    make_list(buf, kinds, keys, 6);
    CHECK(vkpo_init(&q, buf, 6, 3, 1, 1, 1), "updated queue");
    CHECK(vkpr_order(&q, buf, f) == 2, "updated shader loses its old timing");
    CHECK(q.items[1].off == off[4] && q.items[2].off == off[2], "unchanged draws retain priority");
    vkpo_free(&q);
    free(f);
}

static void test_imports(void) {
    vkpo_item items[40] = {0};
    for (unsigned i = 0; i < 40; ++i)
        items[i] = (vkpo_item){.off = 100 * i, .kind = i < 35 ? VKA_PW_GFX : VKA_PW_CS, .cs_key = i};
    vkpo_queue q = {.items = items, .n = 40, .limit = 39, .heavy_lanes = 1};
    const uint64_t heavy = 36;
    heavy_ctx hc = {&heavy, 1};
    vkpo_imports(&q, 3600);
    uint32_t idx;
    int wait;
    for (unsigned i = 0; i < 39; i++) {
        CHECK(vkpo_pick(&q, 0, 1, test_is_heavy, &hc, &idx, &wait), "claim imported schedule");
        if (i == 8 || i == 17) CHECK(idx == (i == 8 ? 37 : 38), "spaced early compute claims");
        else if (i < 37) CHECK(items[idx].kind == VKA_PW_GFX, "graphics order stays intact");
        vkpo_done(&q, 0);
    }
    CHECK(!items[39].state && items[35].state && items[36].state, "limit and deferred jobs");
}

static void test_contributions(void) {
    vkpr_sample cold = {.build = 80000}, hit = {.previous = &cold};
    vkpr_sample rebuild = {.previous = &hit, .wait = 35000};
    uint32_t build, wait;
    CHECK(vkpr_pending(&rebuild, &build, &wait) == &cold && build == 80000 && wait == 0,
          "pending compiler and cache hit leave cold timing intact");
    atomic_store(&rebuild.build, 5000);
    CHECK(vkpr_pending(&rebuild, &build, &wait) == &rebuild && build == 5000 && wait == 35000,
          "the rebuild wait belongs to the fast rebuild only");
    rebuild.saved_build = build;
    rebuild.saved_wait = wait;
    CHECK(!vkpr_pending(&rebuild, &build, &wait), "no duplicate timing");
    atomic_store(&rebuild.wait, 45000);
    CHECK(vkpr_pending(&rebuild, &build, &wait) == &rebuild && build == 5000 && wait == 45000,
          "later wait on the same build");

    char dir[] = "pso-export-XXXXXX", path[128];
    CHECK(mkdtemp(dir), "private module directory");
    CHECK(vkpr_can_export(dir), "stock launch");
    snprintf(path, sizeof path, "%s/.bn-code-mods", dir);
    FILE *marker = fopen(path, "w");
    if (marker) fclose(marker);
    CHECK(!vkpr_can_export(dir), "patched code retains stock IDs but cannot contribute");
    unlink(path);
    rmdir(dir);
}

int main(void) {
    test_contributions();
    test_imports();
    uint64_t anchor = (uint64_t)500 << 32 | 101;
    CHECK(vkpr_scene(anchor, 529) == 101 && vkpr_scene(anchor, 530) == 131, "advance from the scene anchor");
    CHECK(!vkpr_scene(anchor, 800) && !vkpr_scene(anchor, 499) && !vkpr_scene(0, 60), "stale or absent anchor");
    CHECK(!vkpr_scene(UINT32_MAX, 30), "scene index does not wrap");
    CHECK(vkpr_remaining_ms(3000, 1800) == 1200 && vkpr_remaining_ms(75, 1800) == 75, "share startup budget");
    CHECK(!vkpr_remaining_ms(3000, 3001), "exact work consumed the prediction budget");
    CHECK(vkpr_prediction_ms(32, 32) == 3000 && vkpr_prediction_ms(0, 1000) == 3000, "limited history");
    CHECK(vkpr_prediction_ms(600, 800) == 750 && vkpr_prediction_ms(810, 810) == 300, "budget follows exact coverage");
    test_follow_budget();
    test_learn();
    test_ordering();
    test_heavy_lanes();
    if (g_fail) { printf("t_android_pworder: %d failures\n", g_fail); return 1; }
    printf("t_android_pworder: ok\n");
    return 0;
}
