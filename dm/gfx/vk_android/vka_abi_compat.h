// Older DMSH_VK_ABI values this replay also plays, and what each one's modules do otherwise (android/SHADERS.md "Play while it runs";
// docs/reference/shaders.md "An older library of another ABI plays while the update runs"). A library of another version is taken by its header's abi
// (vka_shlib_check): this host's DMSH_VK_ABI, or one of these, whose differences the replay then follows (vka_shader_lib_differs). Plain C with no Vulkan
// (the Mac unit test t_android_shlib includes it). This file is not hashed into the ABI (vk_android_delta.py abi_digest reads dmsh_abi.h and dmsh_abi_vk.h only), so a
// row here moves no version. Add a row only when every other convention of that ABI is still this host's (the headers' diff, item by item), and give it a bit below for each
// one that is not, handled where the replay meets it
#pragma once
#include <string.h>
#include "../nvn/dmsh_chain_vk.h"

// What an older ABI's modules do otherwise (bits of a row's differs)
#define VKA_ABI_LOG_PAGES 1u   // the raw global memory write log is the page-hash set (word 0 an overflow flag, then 1 << 10 slots of guest pages, 8 probes), not the bitmap of
                               // table entries (vka_gml.h)

// The host ABI the rows were checked against: when DMSH_VK_ABI moves, the table is not used (vka_abi_compat_of) until its rows are checked again against the new
// headers and this line is raised (the unit test t_android_shlib fails meanwhile)
#define VKA_ABI_COMPAT_FOR "90e7b374129b"
// The rows' ABIs, space-separated, in the table's order: what the launcher reads (build.gradle NX_DMSH_VK_ABI_COMPAT, ShaderLibs.playable)
#define DMSH_VK_ABI_COMPAT "42431371d14f 6492853bdb1d ffb038e6299c"

typedef struct { const char *abi; unsigned differs; } vka_abi_compat_row;
static const vka_abi_compat_row vka_abi_compat[] = {
    // this fork before the 28.12. upstream merge: dmsh_abi.h adds DMSH_C0_SSBO_DS (no library of that ABI uses it), dmsh_abi_vk.h names an entry's reserved word
    // first_store_count (0 there: its compute modules keep the original stores). Every other convention is this host's
    {"42431371d14f", 0},
    // this fork before the 09.12. upstream merge (094ae680e; Ocarina's v-439687cfde48): dmsh_abi.h unchanged; dmsh_abi_vk.h adds KIND_TBUF_UBO and BF_SAMP_RAW (no library of
    // that ABI holds them), MOD_UINT / MOD_UINT_MIXED are no longer taken (such modules are ignored: the base module is retyped by the pipeline, VKA_FS_RETYPE, as for this
    // ABI's libraries), MOD_DUAL is the library's when it has one (vka_shader_has_dual), F_INT_OUT and uint_mask are no longer read. Every other convention is this host's
    {"6492853bdb1d", 0},
    // ag-combo PowerVR fork, v0.3.24 merge (Vulkan chain 4e114853ac46, 2026-11-15): the headers differ only in the kind added (dmsh_abi_vk.h DMSH_VK_KIND_IMG_UBO,
    // dmsh_abi.h DMSH_KIND_IMG_UBO), which no library of that ABI holds; every other convention is this host's. Upstream's rows (228b73bd10f6, 674db0a4ff79) were checked
    // against upstream's headers (DMSH_POOL_HEAD 8), not this fork's, so they are not carried
    // (checked against 6492853bdb1d; 6492853bdb1d → 42431371d14f changes nothing it uses, as above)
    {"ffb038e6299c", 0},
    // (merge 09.12.) upstream's rows 2059ca1e9d54 and 4fbeb79f5ab7 (checked against upstream's headers, VKA_ABI_COMPAT_FOR 7fc4672fdb74) are not carried, as above; nor are f0d3360606c1 and 7fc4672fdb74 (merge 28.12.)
};
enum { VKA_ABI_COMPAT_N = sizeof vka_abi_compat / sizeof vka_abi_compat[0] };

// A header's abi field (12 characters, no NUL) against the table: its differences (0 = none), or -1 when it is not a row, or the table is not for this host's DMSH_VK_ABI
static inline int vka_abi_compat_of(const char abi[12]) {
    if (strcmp(VKA_ABI_COMPAT_FOR, DMSH_VK_ABI)) return -1;
    for (int i = 0; i < VKA_ABI_COMPAT_N; i++) if (!memcmp(abi, vka_abi_compat[i].abi, 12)) return (int)vka_abi_compat[i].differs;
    return -1;
}
