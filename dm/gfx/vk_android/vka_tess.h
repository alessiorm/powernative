#ifndef VKA_TESS_H
#define VKA_TESS_H
#include <stdint.h>
#include <string.h>

// The value zero preserves NVN1's execution modes from the shader library.
enum { VKA_TESS_NV2 = 0x40, VKA_TESS_POINT = 0x20, VKA_TESS_CW = 0x08 };
enum { VKA_TESS_PRIMITIVE = 0x03, VKA_TESS_SPACING = 0x14 };

// The low byte has the stage's values; the high byte marks the fields it declares.
static inline uint16_t vka_tess_decl(const uint8_t *ctl) {
    if (!ctl) return 0;
    uint32_t record[8];
    memcpy(record, ctl + 0x58, sizeof record);
    unsigned mask = (record[4] ? VKA_TESS_PRIMITIVE : 0) | (record[5] ? VKA_TESS_SPACING : 0) |
                    (record[6] ? VKA_TESS_POINT : 0) | (record[7] ? VKA_TESS_CW : 0);
    unsigned primitive = record[0] == 0x0007 ? 1 : record[0] == 0x8e7a ? 2 : 0;
    unsigned spacing = record[1] == 0x8e7c ? 4 : record[1] == 0x8e7b ? 16 : 0;
    unsigned mode = primitive | spacing | (record[2] ? VKA_TESS_POINT : 0) | (record[3] == 0x0900 ? VKA_TESS_CW : 0);
    return (uint16_t)((mask << 8) | VKA_TESS_NV2 | (mode & mask));
}

static inline unsigned vka_tess_mode(uint16_t domain, uint16_t hull) {
    if (!(domain & VKA_TESS_NV2)) return 0;
    const unsigned fields = VKA_TESS_PRIMITIVE | VKA_TESS_SPACING | VKA_TESS_POINT | VKA_TESS_CW;
    unsigned dm = (domain >> 8) & fields, hm = (hull >> 8) & fields;
    return VKA_TESS_NV2 | (domain & dm) | (hull & hm & ~dm);
}

static inline int vka_tess_mode_valid(unsigned mode) {
    return !mode || (mode >= VKA_TESS_NV2 && mode < 0x80 &&
        (mode & VKA_TESS_PRIMITIVE) <= 2 && (mode & VKA_TESS_SPACING) != VKA_TESS_SPACING);
}
#endif
