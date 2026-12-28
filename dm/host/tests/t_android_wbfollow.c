// Which tracked textures follow the CPU's writes to their storage (dm/gfx/vk_android/vka_wbfollow.h): one the GPU never wrote always does; a linear one the GPU wrote does once
// the copy of its GPU content back into the storage has run on the GPU (then the storage is the image, as on the Switch, where a linear texture is plain memory: a glyph cache
// the game clears on the GPU and fills on the CPU, Mario Tennis Fever's 8192x2048 R8); not while that copy is queued or its submission is unfinished, nor when no copy-back
// ever ran; a block-linear one the GPU wrote does only in the levels the GPU did not write (its other content stays the GPU's)
#include <stdio.h>
#include "../../gfx/vk_android/vka_wbfollow.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    CHECK(wbf_follows(0, 0, 0, 0, 0) == 1, "a texture the GPU never wrote stopped following its storage");
    CHECK(wbf_follows(0, 1, 0, 0, 5) == 1, "a linear texture the GPU never wrote stopped following its storage");
    CHECK(wbf_follows(1, 1, 0, 10, 10) == 1, "a GPU-written linear texture whose copy-back has run ignores the CPU's later writes (blank glyph cache)");
    CHECK(wbf_follows(1, 1, 0, 10, 12) == 1, "a GPU-written linear texture whose copy-back ran long ago ignores the CPU's later writes");
    CHECK(wbf_follows(1, 1, 0, 10, 9) == 0, "re-uploaded before its copy-back ran on the GPU: the storage still held older bytes than the image");
    CHECK(wbf_follows(1, 1, 1, 10, 12) == 0, "re-uploaded while a newer copy-back is queued: the GPU's latest write would be lost");
    CHECK(wbf_follows(1, 1, 0, 0, 12) == 0, "re-uploaded though no copy-back ever ran (the storage never held the GPU's content)");
    CHECK(wbf_follows(1, 0, 0, 10, 12) == 0, "a block-linear texture the GPU wrote was re-uploaded from its storage");
    // A GPU write drops the last copy-back's fence whether or not a copy-back is queued for it. DM_VK_TILED_WB off, GPU write, on: the one-GOB block-linear texture's
    // earlier fence stood, and its stale storage was taken as the image
    {
        uint64_t f = 10;   // a copy-back ran at fence 10, the GPU is past it: the storage is the image
        CHECK(wbf_follows(1, 1, 0, f, 12) == 1, "a texture whose copy-back has run ignored the CPU's later writes");
        f = wbf_fence_after_write(f);   // switch off: a GPU write queues no copy-back
        CHECK(wbf_follows(1, 0, 0, f, 12) == 0, "switch off: a GPU-written texture followed its storage");
        CHECK(wbf_follows(1, 1, 0, f, 12) == 0, "off, GPU write, on: the earlier copy-back's fence made the stale storage the image");
        f = wbf_fence_after_write(f);   // switch on: the next GPU write queues a copy-back, recorded at fence 13
        CHECK(wbf_follows(1, 1, 1, f, 12) == 0, "followed its storage while the write's copy-back was queued");
        f = 13;
        CHECK(wbf_follows(1, 1, 0, f, 12) == 0, "followed its storage before the write's copy-back ran on the GPU");
        CHECK(wbf_follows(1, 1, 0, f, 13) == 1, "the write's copy-back ran and the texture still ignored the CPU's writes");
    }
    // A block-linear texture follows its storage in the levels the GPU did not write: Unreal copies a streamed texture's small levels on the GPU, then fills its large ones on the CPU
    CHECK(wbf_cpu_levels(0, 0, 12) == 0xfff, "a texture the GPU never wrote did not follow its storage in every level");
    CHECK(wbf_cpu_levels(1, 0xfe0, 12) == 0x1f, "the levels a copy did not write ignored the CPU's writes (streamed mips left zero)");
    CHECK(wbf_cpu_levels(1, 0xfff, 12) == 0, "a level the GPU wrote was taken from its storage again (the GPU's content lost)");
    CHECK(wbf_cpu_levels(1, 0, 12) == 0, "an image the GPU wrote without known levels followed its storage");
    CHECK(wbf_cpu_levels(1, ~0u, 1) == 0, "a one-level render target followed its storage");
    CHECK(wbf_cpu_levels(1, 1, 32) == 0xfffffffeu, "32 levels: the mask overflowed");
    // The scan that a copy-back wait asks for visits only the waiting images; a full scan visits all. Walking every live image each frame for the wait cost Mario Kart World
    // 20-34 ms of texture prepare a frame (0.5-4 ms with the switch off)
    CHECK(wbf_visit(1, 0) == 1, "a full scan skipped an image that was not waiting");
    CHECK(wbf_visit(1, 1) == 1, "a full scan skipped a waiting image");
    CHECK(wbf_visit(0, 1) == 1, "the wait-only scan skipped an image waiting for its copy-back (its CPU writes would never be uploaded)");
    CHECK(wbf_visit(0, 0) == 0, "the wait-only scan walked an image that was not waiting (the cost of the wait)");
    // A shader image marks its texture GPU-written only when the shader writes it (the library's DMSH_VK_BF_RW): Mario Tennis Fever's text compute reads the glyph cache
    // as image 0 and writes image 1; marked written at the read, the cache was copied back whole over glyphs the CPU had just drawn into its storage (letters lost)
    enum { RW = 1, ATOMIC = 2 };
    CHECK(wbf_view_of_binding(0, 0, RW) == 0, "a sampled binding asked for a storage view");
    CHECK(wbf_view_of_binding(0, RW, RW) == 0, "a sampled binding asked for a storage view");
    CHECK(wbf_view_of_binding(1, 0, RW) & VKA_VIEW_STORAGE, "a read-only shader image got no storage view");
    CHECK(!wbf_view_writes(wbf_view_of_binding(1, 0, RW)), "a shader image the shader only reads marked its texture GPU-written (glyph cache copied back over the CPU's glyphs)");
    CHECK(!wbf_view_writes(wbf_view_of_binding(1, ATOMIC, RW)), "a flag other than the write flag marked a shader image written");
    CHECK(wbf_view_writes(wbf_view_of_binding(1, RW, RW)), "a shader image the shader writes was not marked GPU-written (its content would be re-uploaded from stale storage)");
    CHECK(wbf_view_writes(wbf_view_of_binding(1, RW | ATOMIC, RW)), "a shader image with atomics was not marked GPU-written");
    CHECK(wbf_view_writes(VKA_VIEW_STORAGE), "a host pass's storage output (no binding flags) was not marked GPU-written");
    CHECK(!wbf_view_writes(0), "a sampled view marked its texture GPU-written");
    printf("%s: %s\n", __FILE__, fails ? "FAILED" : "ok");
    return fails != 0;
}
