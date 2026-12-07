// (BananaNative 404f41ad) vka_tri_list_restart: restart markers, consecutive markers and incomplete runs
#include "../vk_android/vka_prim_restart.h"
#include <assert.h>
#include <string.h>

int main(void) {
    uint32_t indices[] = {99, 8, 99, 1, 2, 3, 10, 11, 99, 99, 5, 6, 7, 12, 13, 14, 15};
    const uint32_t expected[] = {1, 2, 3, 5, 6, 7, 12, 13, 14};
    assert(vka_tri_list_restart(indices, sizeof indices / sizeof *indices, 99) == sizeof expected / sizeof *expected);
    assert(!memcmp(indices, expected, sizeof expected));
    uint32_t uninterrupted[] = {65535, 2, 3};
    assert(vka_tri_list_restart(uninterrupted, 3, UINT32_MAX) == 3 && uninterrupted[0] == 65535);
    uint32_t short_runs[] = {1, 255, 2, 3, 255, 4};
    assert(vka_tri_list_restart(short_runs, 6, 255) == 0);
    return 0;
}
