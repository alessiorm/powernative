// GPU breadcrumbs (dm/gfx/vk_android/vka_crumbs.h): the present's crumbs, their text and summary, the report's copy of a lane, and the fence a part-start crumb belongs to
#include <stdio.h>
#include <string.h>
#include "../../gfx/vk_android/vka_crumbs.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    char b[400], v[400];
    crumb_t ring[16]; memset(ring, 0, sizeof ring);
    // A present with two stages: start, the scaler, the overlay, end (ids 1-4 of the present lane), present 2295 of frame 2294
    crumb_present_rec(ring, 16, 1, 2295, 2294, CRP_START, "start", 8086);
    crumb_present_rec(ring, 16, 2, 2295, 2294, CRP_STAGE, "upscale", 8086);
    crumb_present_rec(ring, 16, 3, 2295, 2294, CRP_STAGE, "overlay", 8086);
    crumb_present_rec(ring, 16, 4, 2295, 2294, CRP_END, "end", 8086);
    crumb_text(b, sizeof b, 1, "written", &ring[1]);
    CHECK(strstr(b, "present start") && strstr(b, "present 2295") && strstr(b, "frame 2294"), "%s", b);
    crumb_text(b, sizeof b, 2, "written", &ring[2]);
    CHECK(strstr(b, "present stage upscale") && strstr(b, "present 2295") && strstr(b, "frame 2294"), "%s", b);
    crumb_text(b, sizeof b, 4, "the last written", &ring[4]);
    CHECK(strstr(b, "present end") && strstr(b, "(the last written)"), "%s", b);
    // The summary names the last crumb observed and the next recorded, and no place where the GPU stopped
    crumb_present_summary(v, sizeof v, &ring[2], &ring[3]);
    CHECK(strstr(v, "last observed: present 2295 (frame 2294), stage upscale") && strstr(v, "next recorded: present 2295 (frame 2294), stage overlay"), "%s", v);
    CHECK(strstr(v, "does not show where the GPU stopped") && !strstr(v, "probably"), "%s", v);
    crumb_present_summary(v, sizeof v, &ring[1], &ring[2]);
    CHECK(strstr(v, "last observed: present 2295 (frame 2294), start;"), "%s", v);
    crumb_present_summary(v, sizeof v, &ring[4], NULL);
    CHECK(strstr(v, "(frame 2294), end;") && strstr(v, "next recorded: none") && !strstr(v, "probably"), "%s", v);
    crumb_present_summary(v, sizeof v, NULL, &ring[1]);
    CHECK(strstr(v, "last observed: none") && strstr(v, "next recorded: present 2295") && !strstr(v, "never"), "%s", v);
    // A part-start crumb: its submission's fence is not known when the part starts (reserved at commit), so it carries none until the commit sets it; never the
    // previous submission's (the 0.3.51 log of issue 93: "part start, submission 8084" for the first part of 8086)
    CHECK(crumb_fence_for(0, 8086, 0) == 0, "a crumb between submissions took the previous fence");
    CHECK(crumb_fence_for(0, 8087, 1) == 8087, "the commit's own crumbs carry its fence");
    CHECK(crumb_fence_for(8088, 8087, 0) == 8088, "a reserved fence is known at once");
    memset(ring, 0, sizeof ring);
    crumb_rec(ring, 16, 5, crumb_fence_for(0, 8086, 0), 8, 2294, CR_PART_BEGIN, 1, 0);
    crumb_rec(ring, 16, 6, crumb_fence_for(0, 8086, 0), 8, 2294, CR_PASS_END, 1, (uint64_t)1920 << 32 | 1080);
    crumb_rec(ring, 16, 7, crumb_fence_for(7000, 8086, 0), 8, 2294, CR_PART_END, 1, 0);   // (a replay that reserved 7000 at its start)
    crumb_text(b, sizeof b, 5, "written", &ring[5]);
    CHECK(strstr(b, "not yet known"), "%s", b);
    crumb_assign(ring, 16, 5, 6, 8087);   // sub_commit: the fence taken
    crumb_text(b, sizeof b, 5, "written", &ring[5]);
    CHECK(strstr(b, "part start") && strstr(b, "submission 8087") && !strstr(b, "8086"), "%s", b);
    crumb_text(b, sizeof b, 6, "written", &ring[6]);
    CHECK(strstr(b, "submission 8087") && strstr(b, "1920x1080"), "%s", b);
    crumb_text(b, sizeof b, 7, "written", &ring[7]);
    CHECK(strstr(b, "submission 7000"), "a reserved fence was overwritten: %s", b);   // crumb_assign sets only those without one
    // Frame generation's command buffer ends before the present's copy: its end crumb is not a finished present
    memset(ring, 0, sizeof ring);
    crumb_present_rec(ring, 16, 1, 9, 8, CRP_START, "frame generation", 5);
    crumb_present_rec(ring, 16, 2, 9, 8, CRP_GEN_END, "frame generation", 5);
    crumb_present_rec(ring, 16, 3, 9, 8, CRP_START, "start", 5);
    crumb_text(b, sizeof b, 2, "the last written", &ring[2]);
    CHECK(strstr(b, "frame generation end") && !strstr(b, "present end"), "%s", b);
    crumb_present_summary(v, sizeof v, &ring[2], &ring[3]);
    CHECK(strstr(v, "end of frame generation") && strstr(v, "next recorded: present 9 (frame 8), start."), "%s", v);
    // The report's copy of a lane: a present recorded after it takes the slot of the last crumb observed, and the copy still names the old one (review of #879)
    {
        crumb_t live[4], copy[4]; uint32_t mem[4] = {0}, w[4]; memset(live, 0, sizeof live);
        for (uint32_t i = 1; i <= 6; i++) { crumb_present_rec(live, 4, i, 100 + i, 50 + i, CRP_START, "start", 7); if (i <= 5) mem[i % 4] = i; }   // 6 is recorded and has not run
        crumb_snap_t sn = crumb_snap(copy, w, live, mem, 4, 6);
        for (uint32_t i = 7; i <= 9; i++) { crumb_present_rec(live, 4, i, 100 + i, 50 + i, CRP_START, "start", 8); mem[i % 4] = i; }   // 9 takes the slot of 5
        CHECK(sn.lo == 3 && sn.hi == 6 && sn.last == 5 && w[5 % 4] == 5, "lo %llu hi %llu last %llu", (unsigned long long)sn.lo, (unsigned long long)sn.hi, (unsigned long long)sn.last);
        for (uint64_t i = sn.lo; i <= sn.hi; i++) CHECK(copy[i % 4].key == 100 + i, "crumb %llu has present %llu", (unsigned long long)i, (unsigned long long)copy[i % 4].key);
        crumb_text(b, sizeof b, 5, "the last observed", &copy[5 % 4]);
        CHECK(strstr(b, "breadcrumb 5 ") && strstr(b, "present 105, frame 55"), "%s", b);
        uint32_t old[4] = {4, 1, 2, 3};   // ids 1-4 are the only words, the ring has moved on to 9..12: none of them counts
        for (uint32_t i = 9; i <= 12; i++) crumb_present_rec(live, 4, i, 100 + i, 50 + i, CRP_START, "start", 9);
        sn = crumb_snap(copy, w, live, old, 4, 12);
        CHECK(sn.lo == 9 && sn.last == 0, "an overwritten crumb counted: lo %llu last %llu", (unsigned long long)sn.lo, (unsigned long long)sn.last);
        uint32_t astray[4] = {0, 12, 0, 0};   // 12 in the slot of 9: not its own, so not observed
        sn = crumb_snap(copy, w, live, astray, 4, 12);
        CHECK(sn.last == 0, "a crumb counted from another slot: last %llu", (unsigned long long)sn.last);
        // Past 2^32 (about ten hours at 2,000 crumbs a frame and 60 fps): the words hold the low 32 bits, 0 for 2^32 itself, and the order goes on
        uint64_t top = (1ull << 32) + 1;
        for (uint64_t i = top - 3; i <= top; i++) { crumb_present_rec(live, 4, i, i, 1, CRP_START, "start", 9); mem[i % 4] = (uint32_t)(i < top ? i : i - 4); }   // the last has not run
        sn = crumb_snap(copy, w, live, mem, 4, top);
        CHECK(sn.lo == top - 3 && sn.last == 1ull << 32 && copy[sn.last % 4].key == 1ull << 32, "past 2^32: lo %llu last %llu", (unsigned long long)sn.lo, (unsigned long long)sn.last);
        CHECK(crumb_assign(live, 4, 1, top, 5) == 4, "the backfill past 2^32");
    }
    // The fence backfill scans only the ids the ring still holds (ids from..to far beyond its size)
    {
        crumb_t big[8]; memset(big, 0, sizeof big);
        for (uint32_t i = 1; i <= 8; i++) crumb_rec(big, 8, 4000 + i, 0, 1, 1, CR_PART_BEGIN, 1, 0);
        CHECK(crumb_assign(big, 8, 1, 4008, 77) <= 8, "the backfill scanned more ids than the ring holds");
        for (uint32_t i = 0; i < 8; i++) CHECK(big[i].fence == 77, "slot %u not filled", i);
    }
    if (!fails) printf("t_android_crumbs: ok\n");
    return fails != 0;
}
