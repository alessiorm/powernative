// Which block-linear textures the GPU drew have their texels written into their guest storage soon after, and how (vka_tex.c vka_tex_writeback), free of Vulkan so the
// unit test (dm/host/tests/t_android_dwb.c) can check it. Port of Hookshot 06a892fc (gpu/vk/drawn_writeback.h, issue 1717 there).
// On the Switch a texture the GPU drew is in its memory once the drawing is done, and games rely on it: Ocarina of Time and Tears of the Kingdom bake terrain tiles on the GPU
// (260 x 260 RG8, nine levels) and later move them into another block with a CPU copy of their memory and make new textures over the copies. Here the drawn texels were only in the
// Vulkan image (a GPU-written image's storage stays as it was), so the copy was all zero: TotK's grass and ground patches vanished ~15-30 s after loading (nvncap pair 24.11.2026:
// the bound RG8 tiles GPU-drawn with zero storage, then CPU-written copies, all zero). DM_VK_DRAWN_WB=0: as before
#ifndef VKA_DWB_H
#define VKA_DWB_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define DWB_MAX_BYTES (1ull << 20)   // (the tiles are ~200 KB; a frame's render targets are far larger and never copied)
#define DWB_FRAMES 2                  // (frames after the drawing: the game's work that wrote it is done)

// A texture whose GPU content begins now: noted when it is small, has a mip chain (a baked map, not a frame's render target), one layer and plain texels
static inline int dwb_noted(uint64_t storage_bytes, uint32_t levels, uint32_t layers, uint32_t depth, int plain) {
    return plain && storage_bytes && storage_bytes <= DWB_MAX_BYTES && levels > 1 && layers == 1 && depth <= 1;
}

enum { DWB_WAIT, DWB_NOW, DWB_NEVER };
// A noted texture at a submission's end. NEVER: drawn in more than one frame (a render target in use: wr_prev), already written back for this drawing (done_for == last_written),
// or another GPU image over its storage was drawn in that frame or since (other_written: the newest such frame, 0 none; that memory is the other image's now). NOW: DWB_FRAMES after
static inline int dwb_due(uint64_t frame, uint64_t last_written, uint64_t wr_prev, uint64_t done_for, uint64_t other_written) {
    if (!last_written || wr_prev || done_for == last_written) return DWB_NEVER;
    if (other_written && other_written >= last_written) return DWB_NEVER;
    return frame >= last_written + DWB_FRAMES ? DWB_NOW : DWB_WAIT;
}

// The write goes only into storage still as the drawing left it: all zero, or this texture's own texels from its last write-back. Anything else was written by the CPU since and
// stays (Hookshot: old texels over newer scene data crashed the game)
static inline int dwb_all_zero(const uint8_t *p, size_t n) {
    size_t i = 0; for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, p + i, 8); if (w) return 0; }
    for (; i < n; i++) if (p[i]) return 0;
    return 1;
}
static inline uint64_t dwb_hash(const uint8_t *p, size_t n) {   // FNV-1a over 8-byte words; never 0 (0: none)
    uint64_t h = 1469598103934665603ull; size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, p + i, 8); h = (h ^ w) * 1099511628211ull; }
    for (; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h ? h : 1;
}
static inline int dwb_may_write(const uint8_t *now, size_t n, uint64_t own_hash) { return dwb_all_zero(now, n) || (own_hash && dwb_hash(now, n) == own_hash); }

// A compare and write a word at a time: a word that still holds `from` takes `to`; a word a guest thread wrote before the compare keeps the guest's bytes (the game's threads
// run meanwhile). Plain loads and stores, no atomic: the storage is placed guest memory, mapped uncached on the Pixel 10 (guest memory type 0x7, no HOST_CACHED), and an
// atomic compare-and-swap there raised an asynchronous SError, a kernel panic (TotK 24.11.2026, last_kmsg: vk-replay, x2 a guest address). shortcut: a guest write between
// the compare and the store of one word is lost; the tiles are written by the GPU and copied later, so none is expected. n a multiple of 8, dst 8-byte aligned. Returns the
// words left to the guest
static inline size_t dwb_cas_write(uint8_t *dst, const uint8_t *from, const uint8_t *to, size_t n) {
    size_t left = 0;
    for (size_t i = 0; i + 8 <= n; i += 8) {
        uint64_t f, t; memcpy(&f, from + i, 8); memcpy(&t, to + i, 8);
        if (f == t) continue;
        volatile uint64_t *w = (volatile uint64_t *)(void *)(dst + i);
        if (*w != f) { left++; continue; }
        *w = t;
    }
    return left;
}
#endif
