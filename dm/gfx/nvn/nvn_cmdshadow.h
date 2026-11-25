// DM_NVN_CMD_SHADOW=1 (read once, at the game's first AddCommandMemory; default the profile's cmd_shadow, DKB on): the records the host writes into the game's command memory go into a host mirror
// of the guest address block instead (anonymous, cached, MAP_NORESERVE: pages only where written), and nq_flatten reads them from there. On PowerVR the game's command
// memory lies in placed guest memory without HOST_CACHED (type 0x7): Donkey Kong Bananza read ~3 MB of records a frame back from it at submit (80,000 records, 9,500
// calls of kept lists; ~5 ms of memmove and most of nq_flatten's ~11 ms on 0x1004, 2026-11-25). Every address inside the records and every handle stays a guest
// address (JUMP targets, CALL handles, the handle EndRecording returns): only the bytes move. An address outside the guest block (a host-lent segment) is left as it is.
#ifndef NVN_CMDSHADOW_H
#define NVN_CMDSHADOW_H
#include <stdint.h>
#include <stddef.h>

// a's bytes: a + delta when a lies in [lo, lo + size), else a (delta 0: off)
static inline uintptr_t cmd_sh_at(uintptr_t a, uintptr_t lo, size_t size, intptr_t delta) { return delta && a - lo < size ? (uintptr_t)((intptr_t)a + delta) : a; }

extern uintptr_t g_cmdsh_lo; extern size_t g_cmdsh_size; extern intptr_t g_cmdsh_delta;   // hle_nvn.c cmd_shadow_init
static inline uint8_t *cmd_sh(const void *a) { return (uint8_t *)cmd_sh_at((uintptr_t)a, g_cmdsh_lo, g_cmdsh_size, g_cmdsh_delta); }
#endif
