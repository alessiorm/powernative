// A profile's low-RAM keys (dm/gfx/vk_android/vka_lowram.h): they apply only for a profile that sets them and a MemTotal of 12 GiB or less (the texture cache's 12 GB
// class, vka_texlimit.h), not when MemTotal is unknown; DM_VK_LOW_RAM=0 turns them off and =1 applies them on any device, never for a profile without them; the image
// cache's ceiling only lowers the measured limit; the part size takes place_part_mb first, then low_ram_place_part_mb, then 1024
#include <stdio.h>
#include "../../gfx/vk_android/vka_lowram.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define MIB VKTL_MIB
#define GIB (1024 * MIB)

int main(void) {
    vktl_cfg fix = vktl_cfg_default(), off = vktl_cfg_default(); off.psi = 0;   // DM_VK_IMG_PSI=0: the build before the pressure rule
    // The threshold is the texture cache's 12 GB class: the reserve is an eighth there while the system stalls on memory (vka_texlimit.h vktl_reserve)
    CHECK(VKLR_MEM_TOTAL_MAX == 12 * GIB, "threshold %llu", (unsigned long long)VKLR_MEM_TOTAL_MAX);
    CHECK(vktl_reserve(VKLR_MEM_TOTAL_MAX, &fix, 1) == VKLR_MEM_TOTAL_MAX / 8 && vktl_reserve(VKLR_MEM_TOTAL_MAX + 4096, &fix, 1) != (VKLR_MEM_TOTAL_MAX + 4096) / 8, "same class as vktl_reserve");
    // Unset DM_VK_LOW_RAM: by MemTotal
    CHECK(vklr_applies(1, 11265 * MIB, -1), "an 11 GiB device (AYN Thor)");
    CHECK(vklr_applies(1, 12 * GIB, -1), "exactly 12 GiB");
    CHECK(!vklr_applies(1, 12 * GIB + 4096, -1), "just over 12 GiB");
    CHECK(!vklr_applies(1, 15433 * MIB, -1), "a 16 GB device (OnePlus Pad 3)");
    CHECK(!vklr_applies(1, 0, -1), "MemTotal not known");
    CHECK(!vklr_applies(0, 8 * GIB, -1), "a profile without the keys");
    // DM_VK_LOW_RAM
    CHECK(!vklr_applies(1, 8 * GIB, 0), "=0 on a small device");
    CHECK(vklr_applies(1, 15433 * MIB, 1), "=1 on a 16 GB device");
    CHECK(vklr_applies(1, 0, 1), "=1 with MemTotal not known");
    CHECK(!vklr_applies(0, 8 * GIB, 1), "=1 for a profile without the keys");
    // A profile with only low_ram_app_pool_mb has the keys (vka_tex.c vka_low_ram: has counts all three); the same predicate decides it (hle_svc.c app_pool)
    CHECK(vklr_applies(1, 11265 * MIB, -1) && !vklr_applies(1, 15433 * MIB, -1) && vklr_applies(1, 15433 * MIB, 1), "the application pool key on 11 GiB, 16 GB, 16 GB with =1");
    // The ceiling
    CHECK(vklr_ceiling(4300 * MIB, 1024 * MIB) == 1024 * MIB, "a measured limit above the ceiling");
    CHECK(vklr_ceiling(700 * MIB, 1024 * MIB) == 700 * MIB, "a measured limit below it (memory pressure) stays");
    CHECK(vklr_ceiling(4300 * MIB, 0) == 4300 * MIB, "no ceiling");
    // With the measured rule: a Thor-like 11 GiB device, 4 GiB available, 1.4 GiB of images; under pressure the rule goes below the ceiling
    vktl_in in = {.mem_total = 11265 * MIB, .mem_avail = 4 * GIB, .img_bytes = 1400 * MIB, .psi_some10 = -1};
    CHECK(vklr_ceiling(vktl_limit(&in, &fix, 0), 1024 * MIB) == 1024 * MIB, "the ceiling holds over the measured %llu MiB", (unsigned long long)(vktl_limit(&in, &fix, 0) >> 20));
    in.img_bytes = 900 * MIB; in.ws_bytes = 700 * MIB; in.psi_some10 = 30.0;
    CHECK(vklr_ceiling(vktl_limit(&in, &fix, 1), 1024 * MIB) == 900 * MIB - (900 * MIB - 700 * MIB) / VKTL_PSI_STEP, "pressure gives back an eighth of what is not the working set, under the ceiling");
    CHECK(vklr_ceiling(vktl_limit(&in, &off, 1), 1024 * MIB) == 1024 * MIB, "with the pressure term off the measured rule is upstream's, and the ceiling holds it");
    // The part size before DM_VK_PLACE_PART_MB (vka_mem.c part_min): the profile's place_part_mb on any device, else low_ram_place_part_mb where it applies, else 1024
    CHECK(vklr_part_mb(0, 0) == 1024, "neither key: 1024");
    CHECK(vklr_part_mb(0, 256) == 256, "low_ram_place_part_mb where it applies");
    CHECK(vklr_part_mb(32, 0) == 32, "place_part_mb on a device the low-RAM keys do not apply to (Xenoblade Chronicles 3: 32)");
    CHECK(vklr_part_mb(32, 256) == 32, "place_part_mb before low_ram_place_part_mb");
    // The pool-address rule (vka_mem.c mtl_addr_noplace): DM_VK_ADDR_NOPLACE (-1 unset, 0, 1) first, independent of DM_VK_LOW_RAM; unset, the profile's key where the
    // low-RAM keys apply. Truth table key x low_ram x env
    for (int key = 0; key < 2; key++) for (int low = 0; low < 2; low++) {
        CHECK(vklr_addr_noplace(key, low, 0) == 0, "=0: never (key %d, low-RAM %d)", key, low);
        CHECK(vklr_addr_noplace(key, low, 1) == 1, "=1: on any device, with or without the key (key %d, low-RAM %d)", key, low);
        CHECK(vklr_addr_noplace(key, low, -1) == (key && low), "unset: the key on a low-RAM device only (key %d, low-RAM %d)", key, low);
    }
    CHECK(vklr_addr_noplace(1, vklr_applies(1, 11265 * MIB, -1), -1) && !vklr_addr_noplace(1, vklr_applies(1, 15433 * MIB, -1), -1), "Xenoblade Chronicles 3's key: on at 11 GiB, off on a 16 GB device");
    if (!fails) printf("t_android_lowram: ok\n");
    return fails != 0;
}
