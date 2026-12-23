// SPDX-License-Identifier: GPL-3.0-only
// libnxlsfg4.so: Lossless Scaling frame generation 4.0 (LSFG4-VK, dm/third_party/lsfg4-vk) behind a C interface for vka_framegen.c (the same two files are in the LSFG app). A library of its own, opened when LSFG 4.0 is
// picked, so an APK with many games' hosts holds it (and its C++ runtime) once. The shaders come from the user's own Lossless.dll (Lossless Scaling 3.3 or newer) at run time
#pragma once
#include <stdint.h>
#include <vulkan/vulkan.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { NXLSFG4_MAX_GENS = 3 };
typedef struct {
    VkInstance inst; VkPhysicalDevice pd; VkDevice dev;
    PFN_vkGetInstanceProcAddr gipa; PFN_vkGetDeviceProcAddr gdpa;   // the replay's own (a custom driver's loader is not libvulkan.so)
    VkPipelineCache cache;
    const char *dll;
    VkExtent2D ext; float flow;                 // the frames' size; the motion estimation's share of it (raised where it would be too small for the model)
    uint32_t gens;                              // the most generated frames a game frame can have, 1..NXLSFG4_MAX_GENS
    VkImage in, outs[NXLSFG4_MAX_GENS];         // RGBA8 UNORM, GENERAL layout while the commands run
    VkImage in2;                                // a second input image for apps that alternate between two, else VK_NULL_HANDLE
    VkQueue queue; uint32_t family;             // the caller's alone during nxlsfg4_new: the two first passes are timed on it and the faster one taken; VK_NULL_HANDLE: not timed
    int fp16, tiled;                            // shaderFloat16 is enabled on the device; the 16x16 first pass instead of the DLL's own 32x32
} nxlsfg4_info;
typedef struct nxlsfg4 nxlsfg4;
// Once a session, some frames in and after that frame's submission has finished: its GPU time as text (1), else 0. A diagnostic
__attribute__((visibility("default"))) int nxlsfg4_timing(nxlsfg4 *s, char *out, int n);
// Whether the file is a Lossless.dll with the 4.0 model this build knows
__attribute__((visibility("default"))) int nxlsfg4_accepts(const char *dll);
// Every call is made from one thread. NULL: err says why
__attribute__((visibility("default"))) nxlsfg4 *nxlsfg4_new(const nxlsfg4_info *info, char *err, int errn);
__attribute__((visibility("default"))) void nxlsfg4_free(nxlsfg4 *s);   // the GPU must be done with it
// The next frame, already in the input image: seed starts the history (nothing is generated), else ngen (0..gens) frames between the last one and this go into outs[0..ngen-1]. second: the frame is in in2
__attribute__((visibility("default"))) int nxlsfg4_record(nxlsfg4 *s, VkCommandBuffer cb, int seed, uint32_t ngen, int second);
// A small RGBA8 image of the last recorded frame (GENERAL layout, can be copied from): the still-picture check
__attribute__((visibility("default"))) VkImage nxlsfg4_probe(const nxlsfg4 *s, VkExtent2D *ext);
__attribute__((visibility("default"))) uint64_t nxlsfg4_bytes(const nxlsfg4 *s);   // its working memory
#ifdef __cplusplus
}
#endif
