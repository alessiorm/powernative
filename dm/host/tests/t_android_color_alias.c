#include <assert.h>
#include "../../gfx/vk_android/vka_color_alias.h"

int main(void) {
    assert(vka_rp_color_owner(0x06, 0x0b) == 1);
    assert(vka_rp_color_owner(0x18, 0x0b) == 3);
    assert(vka_rp_color_owner(0x06, 0x04) == 2);
    for (unsigned views = 0; views < 256; views++) for (unsigned writes = 0; writes < 256; writes++) {
        int owner = vka_rp_color_owner(views, writes);
        unsigned active = views & writes;
        if (!views || __builtin_popcount(active) > 1) assert(owner == -1);
        else if (active) assert((1u << owner) == active);
        else assert(owner == __builtin_ffs(views) - 1);
    }
    return 0;
}
