// The driver host memory and Vulkan object counts (dm/gfx/vk_android/vka_hostmem.h; vka_hostmem.c): the allocator's header, alignment, size classes at scudo's 64 KiB
// and 1 MiB, reallocation as Vulkan defines it, the live counts by scope, and the two log lines
#include <stdio.h>
#include <stdint.h>
#include "../../gfx/vk_android/vka_hostmem.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int released;
static void rel(void *p, size_t n) { memset(p, 0, n); released++; }   // the system's madvise: the pages read 0 again

int main(void) {
    static vkhm_stats s;
    // alignment: Vulkan's (any power of two) kept, a non-power of two refused
    size_t al[] = {1, 8, 16, 64, 256, 4096};
    for (size_t i = 0; i < sizeof al / sizeof *al; i++) {
        uint8_t *p = vkhm_alloc(&s, 100, al[i], 1);
        CHECK(p && ((uintptr_t)p % (al[i] < 16 ? 16 : al[i])) == 0, "alignment %zu: %p", al[i], (void *)p);
        memset(p, 0xab, 100);
        vkhm_free(&s, p);
    }
    CHECK(!vkhm_alloc(&s, 100, 48, 1) && atomic_load(&s.fails) == 1, "alignment 48 refused");
    CHECK(atomic_load(&s.n[1][0]) == 0 && atomic_load(&s.bytes[1][0]) == 0, "all freed: %lld", (long long)atomic_load(&s.n[1][0]));

    // size classes by the whole block (16-byte header at alignment 16): under 64 KiB, 64 KiB to 1 MiB, 1 MiB and more
    void *a = vkhm_alloc(&s, (64u << 10) - 17, 16, 0), *b = vkhm_alloc(&s, (64u << 10) - 16, 16, 0), *c = vkhm_alloc(&s, (1u << 20), 16, 1), *d = vkhm_alloc(&s, 73000, 16, 1);
    CHECK(atomic_load(&s.n[0][0]) == 1 && atomic_load(&s.n[0][1]) == 1, "command: one under 64 KiB, one at it (%lld, %lld)", (long long)atomic_load(&s.n[0][0]), (long long)atomic_load(&s.n[0][1]));
    CHECK(atomic_load(&s.n[1][2]) == 1 && atomic_load(&s.n[1][1]) == 1, "object: one of 1 MiB or more, one of 73,000 bytes");
    CHECK(atomic_load(&s.bytes[1][1]) == 73000, "bytes are the driver's size: %lld", (long long)atomic_load(&s.bytes[1][1]));
    // a scope out of range counts as the last (instance)
    void *e = vkhm_alloc(&s, 10, 16, 99);
    CHECK(atomic_load(&s.n[4][0]) == 1, "scope 99 counted as instance");

    char line[1600];
    int64_t big = vkhm_line(&s, line, sizeof line);
    CHECK(big == 3, "3 blocks of 64 KiB or more: %lld (%s)", (long long)big, line);
    CHECK(strstr(line, " command 1 (") && strstr(line, " object 2 (") && strstr(line, "1 of 1 MiB or more"), "line: %s", line);
    CHECK(strstr(line, "every live allocation 5,") || strstr(line, "every live allocation 5 "), "line: %s", line);
    // a short buffer is cut, never overrun (ASan)
    char tiny[24]; vkhm_line(&s, tiny, sizeof tiny); CHECK(strlen(tiny) == sizeof tiny - 1, "cut at the end: %zu", strlen(tiny));

    // reallocation: grow keeps the bytes and moves the count to the new size and scope; size 0 frees; NULL original allocates
    uint8_t *r = vkhm_alloc(&s, 32, 16, 1); for (int i = 0; i < 32; i++) r[i] = (uint8_t)i;
    r = vkhm_realloc(&s, r, 200000, 64, 1);
    int same = r != NULL; for (int i = 0; same && i < 32; i++) same = r[i] == (uint8_t)i;
    CHECK(same && (uintptr_t)r % 64 == 0, "grown with its bytes, aligned");
    CHECK(atomic_load(&s.n[1][1]) == 2 && atomic_load(&s.bytes[1][1]) == 273000, "object 64 KiB-1 MiB: 2, %lld bytes", (long long)atomic_load(&s.bytes[1][1]));
    r = vkhm_realloc(&s, r, 8, 16, 1);
    CHECK(r && r[7] == 7 && atomic_load(&s.n[1][1]) == 1, "shrunk to 8 bytes, the large count back to 1");
    CHECK(!vkhm_realloc(&s, r, 0, 16, 1), "size 0 frees");
    void *z = vkhm_realloc(&s, NULL, 40, 16, 2); CHECK(z && atomic_load(&s.n[2][0]) == 1, "NULL original allocates (cache scope)");
    vkhm_free(&s, NULL);
    vkhm_free(&s, a); vkhm_free(&s, b); vkhm_free(&s, c); vkhm_free(&s, d); vkhm_free(&s, e); vkhm_free(&s, z);
    int64_t left = 0; for (int i = 0; i < VKHM_SCOPES; i++) for (int k = 0; k < VKHM_CLASSES; k++) left += atomic_load(&s.n[i][k]) + atomic_load(&s.bytes[i][k]);
    CHECK(left == 0, "every count back to 0: %lld", (long long)left);

    // objects: made and gone, a count of several, nothing for a bad kind or a count of 0
    static vko_stats o;
    vko_made(&o, VKO_IMAGE, 1); vko_made(&o, VKO_IMAGE, 1); vko_gone(&o, VKO_IMAGE); vko_made(&o, VKO_CMDBUF, 33); vko_made(&o, VKO_PIPELINE, 0); vko_made(&o, VKO_N, 5); vko_gone(&o, -1);
    vko_line(&o, line, sizeof line);
    CHECK(strstr(line, "images 1 (2)") && strstr(line, "command buffers 33 (33)") && strstr(line, "pipelines 0 (0)"), "objects: %s", line);
    vko_line(&o, tiny, sizeof tiny); CHECK(strlen(tiny) == sizeof tiny - 1, "objects line cut at the end");

    // the arena (DM_VK_HOSTMEM_ARENA): blocks of 64 KiB to 1 MiB from one range, aligned to their class, freed blocks reused and their pages released, the rest malloc
    {
        static vkhm_arena ar; static vkhm_stats s2; size_t cap = 8u << 20;
        static uint8_t *range; range = aligned_alloc(1u << 20, cap); ar.base = range; ar.cap = cap; vkhm_g_arena = &ar;
        ar.release = rel;
        CHECK(vkhm_aclass((64u << 10) - 1) < 0 && vkhm_aclass(64u << 10) == 0 && vkhm_aclass((64u << 10) + 1) == 1 && vkhm_aclass(1u << 20) == 4 && vkhm_aclass((1u << 20) + 1) < 0, "classes");
        uint8_t *small = vkhm_alloc(&s2, 1000, 16, 1), *big = vkhm_alloc(&s2, 2u << 20, 16, 1);
        CHECK(small && !vkhm_ain(&ar, small) && big && !vkhm_ain(&ar, big), "under 64 KiB and over 1 MiB stay malloc");
        uint8_t *b[6]; size_t sz[6] = {(64u << 10) - 16, 70000, 200000, 300000, (1u << 20) - 64, 100000}, al[6] = {16, 16, 64, 4096, 64, 256};
        for (int i = 0; i < 6; i++) {
            b[i] = vkhm_alloc(&s2, sz[i], al[i], 1);
            CHECK(b[i] && vkhm_ain(&ar, b[i]) && ((uintptr_t)b[i] & (al[i] - 1)) == 0, "block %d in the arena and aligned to %zu", i, al[i]);
            memset(b[i], 0x5a, sz[i]);
        }
        for (int i = 0; i < 6; i++) for (int j = 0; j < 6; j++) if (i != j) CHECK(b[i] + sz[i] <= b[j] - 16 || b[j] + sz[j] <= b[i] - 16, "blocks %d and %d do not overlap", i, j);
        CHECK(atomic_load(&ar.live) == 6 && atomic_load(&ar.carved) == 6, "6 live, 6 carved");
        size_t top = ar.top; vkhm_free(&s2, b[1]);   // 70,016 bytes: class 1 (128 KiB)
        uint8_t *again = vkhm_alloc(&s2, 90000, 16, 1);
        CHECK(again == b[1] && ar.top == top && atomic_load(&ar.reused) == 1 && released == 1, "a freed block of the class is reused, its pages released, nothing carved");
        CHECK(again[0] == 0 && again[69999] == 0, "a reused block reads 0 (its pages were released)");
        memset(again, 0x5a, 90000);
        uint8_t *r = vkhm_realloc(&s2, again, 500000, 16, 1);   // into class 3, the bytes kept
        CHECK(r && vkhm_ain(&ar, r) && r[0] == 0x5a && r[89999] == 0x5a, "reallocation moves between classes with the bytes");
        // a full range: malloc, counted
        void *many[64]; int n = 0; while (n < 64 && (many[n] = vkhm_alloc(&s2, (1u << 20) - 64, 16, 1)) && vkhm_ain(&ar, many[n])) n++;
        CHECK(n < 64 && many[n] && atomic_load(&ar.full) >= 1, "the range full: the next block from malloc (%d carved)", n);
        for (int i = 0; i <= n && i < 64; i++) vkhm_free(&s2, many[i]);
        for (int i = 0; i < 6; i++) if (i != 1) vkhm_free(&s2, b[i]);
        vkhm_free(&s2, r); vkhm_free(&s2, small); vkhm_free(&s2, big);
        CHECK(atomic_load(&ar.live) == 0, "all given back: %lld live", (long long)atomic_load(&ar.live));
        int64_t left = 0; for (int sc = 0; sc < VKHM_SCOPES; sc++) for (int c = 0; c < VKHM_CLASSES; c++) left += atomic_load(&s2.n[sc][c]);
        CHECK(left == 0, "counts back to 0");
        vkhm_g_arena = NULL; free(range);
    }

    if (!fails) printf("t_android_hostmem: ok\n");
    return fails != 0;
}
