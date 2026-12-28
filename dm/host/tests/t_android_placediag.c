// Exercise bounded placement history and wait accounting without a GPU.
#include "../../gfx/vk_android/vka_placediag.h"
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define MIB (1ull << 20)

static vkpg_tab g_pg;
int main(void) {
    char line[512];
    // asks by text: the same literal, an equal text at another address, the top three by bytes and the rest
    static const char buf[] = "a buffer";
    char buf2[16]; strcpy(buf2, "a buffer");
    vkpg_ask(&g_pg, buf, 4 * MIB); vkpg_ask(&g_pg, buf2, 4 * MIB); vkpg_ask(&g_pg, buf, 0);
    vkpg_ask(&g_pg, "the pool's address", 64 * MIB);
    vkpg_ask(&g_pg, "a texture's address, block-compressed", 16 * MIB); vkpg_ask(&g_pg, "a texture's address", 2 * MIB);
    vkpg_ask(&g_pg, "a linear texture", 1 * MIB);
    CHECK(g_pg.nw == 5, "rows %d (want 5: one per text)", g_pg.nw);
    CHECK(g_pg.w[0].n == 2 && g_pg.w[0].bytes == 8 * MIB, "a buffer: %llu asks, %llu bytes", (unsigned long long)g_pg.w[0].n, (unsigned long long)g_pg.w[0].bytes);
    vkpg_line(&g_pg, line, sizeof line);
    CHECK(strstr(line, "by ask: the pool's address 1 (64 MiB), a texture's address, block-compressed 1 (16 MiB), a buffer 2 (8 MiB), the rest 2 (3 MiB)"), "top asks: %s", line);
    char names[20][16];
    for (int i = 0; i < 20; i++) { snprintf(names[i], sizeof names[i], "ask %d", i); vkpg_ask(&g_pg, names[i], MIB); }
    names[0][0] = 0;
    CHECK(!strcmp(g_pg.w[5].why, "ask 0"), "reason copied from caller");
    CHECK(g_pg.nw == VKPG_WHY && g_pg.other_n == 20 - (VKPG_WHY - 5), "past %d texts: other %llu", VKPG_WHY, (unsigned long long)g_pg.other_n);

    // placed again: same start and size within 2 s, once per give-back
    uint64_t now = 10ull * 1000000000ull;
    vkpg_gone(&g_pg, 0x100000, 0x900000, now);
    CHECK(!vkpg_place(&g_pg, 0x100000, 0x800000, now + 1000), "another size is not placed again");
    CHECK(vkpg_place(&g_pg, 0x100000, 0x900000, now + 1500000000ull), "same range 1.5 s later: placed again");
    CHECK(!vkpg_place(&g_pg, 0x100000, 0x900000, now + 1600000000ull), "the give-back counts once");
    vkpg_gone(&g_pg, 0x200000, 0x300000, now);
    CHECK(!vkpg_place(&g_pg, 0x200000, 0x300000, now + 2500000000ull), "2.5 s later: not counted");
    for (int i = 0; i < 100; i++) vkpg_gone(&g_pg, 0x1000000 + (uint64_t)i * 0x10000, 0x1010000 + (uint64_t)i * 0x10000, now + 3000000000ull);   // the ring wraps
    CHECK(vkpg_place(&g_pg, 0x1000000 + 99 * 0x10000, 0x1010000 + 99 * 0x10000, now + 3000000001ull), "the newest of a wrapped ring is found");
    CHECK(!vkpg_place(&g_pg, 0x1000000, 0x1010000, now + 3000000001ull), "the oldest of a wrapped ring is gone");
    CHECK(g_pg.again_n == 2 && g_pg.again_bytes == 8 * MIB + 0x10000, "placed again %llu, %llu bytes", (unsigned long long)g_pg.again_n, (unsigned long long)g_pg.again_bytes);
    vkpg_pend(&g_pg, 40000000);
    vkpg_pend(&g_pg, 20000000);
    CHECK(g_pg.pend_n == 2 && g_pg.pend_ns == 60000000, "wait counters");
    char tiny[2];
    vkpg_line(&g_pg, tiny, sizeof tiny);
    CHECK(tiny[1] == 0, "short output");

    vkpg_line(&g_pg, line, sizeof line);
    printf("example: placed memory: 256 placements: ...; 812 memory maps of 65530 at the last count%s\n", line);
    if (fails) { printf("t_android_placediag: %d failed\n", fails); return 1; }
    printf("t_android_placediag: ok\n");
    return 0;
}
