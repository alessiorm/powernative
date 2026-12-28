# Super Mario Party Jamboree - Nintendo Switch 2 Edition + Jamboree TV (`0400965017338001`)

Version 2.3.0, SDK 20.5.8 (Ounce). NintendoWare Bezel Engine.

The NX supplies program 1 as its base snapshot (v458752) with one add-on. The Android packer treats this base as v0 when opened directly. The Edition has 949 BEA archives and 249 NROs in its RomFS. Its module list differs from the [original game](../0100965017338000/README.md).

## Android bring-up (open)

The Android host compiled and the code packer rewrote six modules and the 110 NROs registered by the NRR. On an AYN Thor (Android 13), the system driver and Turnip reached the Jamboree TV welcome prompt. Both rendered the curtain, stage, audience and dialog once the shader library finished building. A cold start can show a black background during compilation. Gameplay remains unverified.

The split found 49,525 distinct shader keys, including 23,697 first seen in the add-on. The control sections identify 24,078 NVN2 keys and 25,447 original Switch keys.

The [upstream port](https://github.com/seedds/nxnative/commit/77c6b875b1cc80837d0b0037dfac2903ef96f58a) identifies the 12 stage-8 entries in the add-on as ray tracing. The profile reserves a 64 GiB alias region for the 63 GiB allocation at `main+0x8fd850`. The add-on archive yielded 878 graphics keys plus two linked groups of 3 and 9 ray tracing modules. With the [closest-hit carry fix](../../../docs/reference/shaders.md#closest-hit-address-carries), both translated on Android in a standalone run and passed Vulkan 1.3 SPIR-V validation.

## Experimental ray tracing

Tested on an AYN Thor (Adreno 740, Android 13) with the system driver and Turnip. The generic nine-module program exhausted memory during Turnip compilation. Preparing three-module variants produced 28 validated kernels. The welcome scene registered 52 programs using two variants. Both drivers completed a 512×288 direct game dispatch with 31 instances and no reported shader fault. A separate 1,024-ray diagnostic hit 512 triangles on each driver.

The scene rendered at about 13 FPS on the system driver and 9 FPS on Turnip with RT enabled. On the 2026-12-21 retest, the system driver also reached the Local / With Friends / Worldwide menu. Performance and gameplay beyond that menu remain open.

**Resolved (2026-12-21)** The Qualcomm stall at frame 94 reproduced with the ordinary shader layer disabled. Of 31 position buffers, 22 contained nonfinite values and four were all zero. All 31 matched earlier rasterizer-discard draws by vertex count and the pointer at word 24 of vertex uniform buffer 6. With shaders ready, none showed either defect. After the fix both drivers completed the dispatch with the layer disabled (zero probe hits) and loaded (512 hits). The Qualcomm run also stalled during partial compilation until the host stopped passing empty structures and null references to the top-level build. Replaying the 64, 129 and 270 shader libraries in one process restored the stage and audience without a restart.

## Depth bounds performance

Experimental (2026-12-21). At the welcome dialog, shader `175ca93e4b734595` writes depth from a packed visibility value as `((uintBits(x) & 4095) + 1) * 0.0001`. Of the next 26 full-screen draws, 23 select a single depth and three select a narrow range. They use 19 fragment modules. Occlusion counting stays active here.

AYN Thor, RT off. In one run per driver, switched live from default to experimental to disabled. FPS ranges cover steady five-second windows. Pass timings come from separate profiling runs at 512×288.

| Driver | Default FPS | Experimental FPS | Disabled FPS | Pass time, original → experimental |
|---|---:|---:|---:|---:|
| Qualcomm system | 18.9–19.0 | 33.3–33.8 | 18.8–18.9 | 29.5–29.8 → 1.7 ms |
| Turnip 27.0.0 R3 | 19.2–19.3 | 58.7–60.2 | 19.2–19.3 | 37.3–37.4 → 1.9 ms |

The final four profiled frames at that resolution matched all 26 per-draw sample counts on each driver (147,456 samples per frame). Startup resolution varied. Counts elsewhere in the game remain unverified.

A second run with handheld mode requested on the same device used default → experimental → disabled. The last five-second windows were 21.5 → 59.9 → 21.7 FPS on Turnip and 20.9 → 31.0 → 19.0 FPS on Qualcomm. About 432 samples-passed reports per frame with zero resets make cumulative results relevant. Retain the query guard outside experiments.

## Found on this game

- [Early tests for read-only depth bounds](../../../docs/reference/rendering.md#early-tests-for-read-only-depth-bounds) (experimental).

- [Missing vertex writes before an acceleration structure build](../../../docs/reference/nvn-objects.md#missing-vertex-writes-before-an-acceleration-structure-build) (resolved).

- [Direct ray dispatch on Vulkan](../../../docs/reference/nvn-objects.md#nvn2-direct-ray-dispatch-on-vulkan) (experimental).

- [Welcome screen background](../../../docs/reference/shaders.md#starter-shaders-in-add-ons-and-main) (resolved after compilation). The first 87 shaders drew a dialog on black. At 152 the audience appeared, at 229 the curtain and stage appeared, and at 268 the dialog rendered correctly. The starter set covers 242 add-on shaders and 26 embedded in `main`, with 185 pairs.

- [RTCore extraction](../../../docs/reference/shaders.md#a-ray-tracing-shader-in-nvn2-bnsh-program-slot-6-drops-its-whole-archive) (resolved).
- [Closest-hit address carries](../../../docs/reference/shaders.md#closest-hit-address-carries) (resolved).
- [TensorRT and camera event queries](../../../docs/reference/services.md#tensorrt-and-gamechat-camera-queries-during-startup) (resolved).
- [Compacted size reports](../../../docs/reference/nvn-objects.md#acceleration-structure-sizes-left-unwritten-nvn2-ray-tracing) (allocation crash resolved, GPU builds verified on Android).

- [Flat pixel inputs at unwritten mesh locations](../../../docs/reference/shaders.md#flat-pixel-inputs-at-unwritten-mesh-locations) (resolved). Five mesh programs use default inputs at locations 8 and 9. Replaying all seven programs with their 14 pixel shaders preserved every layout.

## Fast Prepare

A full split of the 2.3.0 NX dump found [566 shader archives](shader_files.tsv), 284 in the base and 282 in the add-on. The map alone names 532. Those 532 already reproduced the profile on this build. The other 34 archives contributed no new pairs.

On the AYN Thor, a single-threaded full split of 6,508 files took 394.91 s. The targeted split took 307.05 s. Both produced identical maps, facts and pair tables for 49,525 shader keys and 40,801 variation pairs. These timings cover the split only.
