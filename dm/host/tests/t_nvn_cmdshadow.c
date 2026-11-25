// The command memory mirror's address translation (dm/gfx/nvn/nvn_cmdshadow.h, DM_NVN_CMD_SHADOW): an address in the guest block moves by delta, every other address
// (a host-lent segment, anything outside the block) and every address while the mirror is off stays as it is
#include <stdio.h>
#include <stdint.h>
#include "../../gfx/nvn/nvn_cmdshadow.h"
uintptr_t g_cmdsh_lo; size_t g_cmdsh_size; intptr_t g_cmdsh_delta;
static int fails;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); fails++; } } while (0)
int main(void) {
    const uintptr_t lo = 0x4000000000ull; const size_t sz = 0x140000000ull; const intptr_t d = (intptr_t)0x7b00000000ll - (intptr_t)lo;
    CHECK(cmd_sh_at(lo, lo, sz, d) == lo + d, "the block's first byte did not move");
    CHECK(cmd_sh_at(lo + sz - 1, lo, sz, d) == lo + sz - 1 + d, "the block's last byte did not move");
    CHECK(cmd_sh_at(lo + 0x11b0c000, lo, sz, d) == lo + 0x11b0c000 + d, "an address inside the block did not move");
    CHECK(cmd_sh_at(lo - 1, lo, sz, d) == lo - 1, "the byte before the block moved");
    CHECK(cmd_sh_at(lo + sz, lo, sz, d) == lo + sz, "the byte after the block moved");
    CHECK(cmd_sh_at(0x7f01a3f000ull, lo, sz, d) == 0x7f01a3f000ull, "a host-lent segment's address moved");
    CHECK(cmd_sh_at(0, lo, sz, d) == 0, "a null address moved");
    CHECK(cmd_sh_at(lo + 0x1000, lo, sz, 0) == lo + 0x1000, "an address moved with the mirror off");
    // the inline wrapper reads the globals
    g_cmdsh_lo = lo; g_cmdsh_size = sz; g_cmdsh_delta = d;
    CHECK((uintptr_t)cmd_sh((void *)(lo + 0x20)) == lo + 0x20 + d, "cmd_sh did not use the globals");
    CHECK((uintptr_t)cmd_sh((void *)0x7f01a3f008ull) == 0x7f01a3f008ull, "cmd_sh moved a host address");
    g_cmdsh_delta = 0;
    CHECK((uintptr_t)cmd_sh((void *)(lo + 0x20)) == lo + 0x20, "cmd_sh moved an address with the mirror off");
    printf(fails ? "t_nvn_cmdshadow: %d failed\n" : "t_nvn_cmdshadow: ok\n", fails);
    return fails != 0;
}
