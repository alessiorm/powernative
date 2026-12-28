// (BananaNative 404f41ad) vka_tri_list_restart: restart markers, consecutive markers and incomplete runs
#include "../vk_android/vka_prim_restart.h"
#include <assert.h>
#include <string.h>

int main(void) {
    assert(vka_tri_list_plain_count(8, UINT32_MAX, UINT16_MAX) == 6);
    assert(vka_tri_list_plain_count(8, UINT16_MAX, UINT16_MAX) == 0);
    assert(vka_tri_list_plain_count(8, UINT32_MAX, UINT32_MAX) == 0);
    assert(vka_tri_list_plain_count(8, 256, UINT8_MAX) == 6);
    assert(vka_tri_list_plain_count(2, UINT32_MAX, UINT16_MAX) == 0);
    uint32_t indices[] = {99, 8, 99, 1, 2, 3, 10, 11, 99, 99, 5, 6, 7, 12, 13, 14, 15};
    const uint32_t expected[] = {1, 2, 3, 5, 6, 7, 12, 13, 14};
    assert(vka_tri_list_restart(indices, sizeof indices / sizeof *indices, 99) == sizeof expected / sizeof *expected);
    assert(!memcmp(indices, expected, sizeof expected));
    uint32_t uninterrupted[] = {65535, 2, 3};
    assert(vka_tri_list_restart(uninterrupted, 3, UINT32_MAX) == 3 && uninterrupted[0] == 65535);
    uint32_t short_runs[] = {1, 255, 2, 3, 255, 4};
    assert(vka_tri_list_restart(short_runs, 6, 255) == 0);
    uint32_t long_runs[] = {0, 1, 2, 3, 99, 4, 5, 6, 7, 8, 9, 10, 11, 99, 12, 13, 14};
    const uint32_t long_expected[] = {0, 1, 2, 4, 5, 6, 7, 8, 9, 12, 13, 14};
    assert(vka_tri_list_restart(long_runs, sizeof long_runs / sizeof *long_runs, 99) == sizeof long_expected / sizeof *long_expected);
    assert(!memcmp(long_runs, long_expected, sizeof long_expected));
    return 0;
}
