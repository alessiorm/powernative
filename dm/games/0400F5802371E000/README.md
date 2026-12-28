# ELDEN RING Tarnished Edition (`0400F5802371E000`)

A Switch 2 game: base build `v0` (display version 1.0.1), SDK 19.3.9 built for the Switch 2 (`Ounce`), NVN2. FromSoftware's engine (`GR_Ounce64_Master.nss`) with Havok (`hk2018_1_0_r1`), Wwise, Bink 2, Scaleform and Oodle. Modules `main` and `sdk`; `subsdk0` (DLSS/NGX) and `subsdk1` (CUDA) have no imports from `main` and are not loaded. The profile comes from upstream nxnative, where the game runs on the Mac from the logos through character creation to Chapel of Anticipation gameplay.

**Android: bring-up (`readiness.tsv`: `status bring-up`).** Verified on an AYN Odin 3 (Snapdragon 8 Elite, Adreno 830, 16 GB RAM, Android 15) on `android` (`03effde7`) plus this profile alone into open Limgrave on both **Mesa Turnip Gen8 V39** (`driverID=18`, `31.2-33.5 fps`, `5.4 GiB` RSS) and **Qualcomm's proprietary driver** (`driverID=8`, compiler `E031.47.18.49`, `27.2-27.7 fps`, `3.3 GiB` RSS, with the expected horizontal stripes described below), and across Character Creation, Chapel of Anticipation, and open Limgrave (Docked `1920x1080` and Handheld `DM_OPMODE=0`, `1536x864`) on a combined branch carrying the open rendering-correctness fixes. Bring-up requires no unmerged changes; full rendering correctness still depends on the open items listed under [Open](#open).

## What it needs

| Setting | Where | Why |
|---|---|---|
| `mem_reserve 0x270000000`, `mem_alias 0x10000000`, `mem_stack 0x10000000`, `app_pool 0x240000000` | [`game.tsv`](game.tsv) | the Switch 2 9 GB pool; `main` sets an 8.81 GB heap (`nninitStartup`) with no virtual address memory |
| `sys_resource 0x0` | `game.tsv` | the NPDM declares 0 MB of system resource |
| `core_mask 0x3f` | `game.tsv` | the NPDM's thread capability (`0x050073b7`) allows cores 0 to 5, as The Duskbloods Network Test's does; without the key the host reports cores 0 to 2 ([Keys](../README.md#keys)) |
| `modules main sdk` | `game.tsv` | `subsdk0` (DLSS/NGX) and `subsdk1` (CUDA) are not imported by `main` |
| `romfs_marker shader/shaderbdle.shaderbdlebnd.dcx`, `zip_store .dcx:.pck:.bk2:.metallib` | `game.tsv` | the RomFS is 41.14 GB (113,673 files, 115,848 entries including directories) of DCX-compressed archives, Wwise `.pck` banks and Bink 2 `.bk2` movies |
| `shader_groups /shader/=shader` | `game.tsv` | the shaders are `CGSB` NVN2 records in the BND4 archives of `/shader/*.dcx` |
| `depth_mode zero` | `game.tsv` | the game calls `nvnDeviceSetDepthMode` with near = 0 |
| `fps_target 60` | `game.tsv` | FromSoftware's `CSFlipper` holds a 40 fps spin-wait cap docked (30 fps handheld) while the game steps by real elapsed time (`Game.IsVFRMode = 1`) |
| `dlss_input_range 2 1` | `game.tsv` | handheld mode (`DM_OPMODE=0`) renders the 3D scene at `1536x864` into a `1536x864` method-0 DLSS network and clamps `SetInputSubrectangleSize` to `[lo, hi]` from `nvnDlssNetworkBuilderGetOptimalSettings` (`main+0x2bdedd0..0x2bdee04`) without resizing the G-buffer; without `upper_div = 1`, `hi` collapses to `768x432` and crops the 3D frame to the top-left quarter |
| `vrs_passes` + `option DM_VK_VRS_COARSE` | `game.tsv` | enables dynamic `VK_KHR_fragment_shading_rate` on the lighting, translucency and post-processing passes (`c0:122 c1:122 d:129`, `c0:122 c1:122`, `c0:97 c1:76 d:129`, `c0:37 d:129`) behind the live **Lighter shading** toggle (off by default); saves ~1.0-1.1 ms GPU docked and ~3.6 ms GPU handheld on Adreno 830 |
| `status bring-up` + hardware rows | [`readiness.tsv`](readiness.tsv) | launcher readiness rows from `dm/tools/library_caps.py` (draw parameters, tessellation, geometry, storage image read/write without format, BDA/int64, BC textures, 4,096 B max compute shared memory) and the 16 GB tested-memory notice |

No `patches.py`.

## Shaders

`shader_map.tsv` records 21,260 distinct shaders (`4,971` vertex, `38` hull, `88` domain, `25` geometry, `15,996` pixel, `142` compute): `21,211` from `52,174` `CGSB` NVN2 records across the 12 `/shader/*.shaderbnd.dcx` / `.shaderbdlebnd.dcx` archives (`7` `DFLT` zlib and `5` `KRAK` Oodle Kraken), plus `49` from `main`'s embedded `CGSB` and `GLSLC` records, with `9,942` generated vertex/pixel input-cover pairs (`4,971` vertex shaders paired with a 2-pixel cover) in `shader_pairs.tsv` and `142` compute rows in `shader_facts.tsv`.

Decoding the 5 `KRAK` archives requires an Oodle decoder: on-device Prepare runs `shader_split.py` through `PackDecoderService` (`main`'s `OodleLZ_Decompress`), and PC packing without a Mac uses `nxoodle` via `dm/tools/oodle_adb.py` ([Oodle games packed on a PC without a Mac](../../../android/TESTING.md#oodle-games-packed-on-a-pc-without-a-mac-nxoodle)). With `shader_map.tsv` and `shader_files.tsv` in the profile, the targeted split (`DM_SPLIT_TARGETED=1`) via `nxoodle` on the Odin 3 reads only the 12 shader archives out of 113,673 RomFS files and verifies all four tables byte-for-byte. All 21,260 shaders (21,313 modules, including the 33 domain SSBO shaders resolved via `DMSH_C0_SSBO_DS = 0x310`) build cleanly on `android` (`03effde7`) into an Android Vulkan shader library (`0` undecoded bindings) and pass `spirv-val --target-env vulkan1.3`.

### Small compute workgroups (Qualcomm only, open)

On Adreno 830 / Qualcomm's proprietary driver, `GXLightOrganize8Sdw.cpo` (`81f79ab7aca5694c`, LocalSize `8x4x1`) drops every odd `WorkGroupID.y` row from SSBO slot 1, producing 17 alternating 32-pixel black stripes. Padding Z to `8x4x2` with an early return for the added plane removes all 17 stripes on the captured Chapel of Anticipation frame, bit-for-bit equal to the diagnostic `8x8x1` result. The library has 40 subgroup compute shaders smaller than 64 invocations (36 at `32x1x1`, two at `16x1x1`, and two at `8x4x1`); the general Qualcomm workaround is tracked in #967.

### Blue lighting and skin (Qualcomm only, open)

On Adreno 830 / Qualcomm's proprietary driver (compiler `E031.47.18.49`), corpse skin, the moonlit altar wall, and Character Creation's metallic armour turn pure `#0000FF`. `GXSssBlurX.ppo` (`e0364d54d5731f89`) and `GXSssBlurY.ppo` (`1218ea6d48832956`) read the skin-scattering profile's RGB weights from `fp_c4` at a computed row: R (`+16`) and G (`+20`) read 0 while B (`+24`) reads 0.103096, so a pixel comes out `[0, 0, 44]` against Turnip's `[45, 43, 44]`. `GXLightAcc_DDirLightShadowed1.ppo` (`2d324ceb4bd5d9d7`) reads the directional light's diffuse and specular colours from `fp_c8` the same way (`[0, 0, 139]` against Turnip's `[1, 1, 2]`). With every dynamic row index ANDed with 4095 (58 chains in `2d324ceb4bd5d9d7`, 68 in each blur shader), the capture's frames match Mesa Turnip to within 1 LSB across the frame, at about 0.05 ms per frame; the general Qualcomm workaround is tracked in #968.

### Foliage cut-outs (both drivers, open)

On the Odin 3 (Adreno 830), on both Turnip Gen8 V39 and Qualcomm's proprietary driver, SpeedTree's G-buffer leaves (`c9f357c54e529405`, `3a53875efd246495`, `d262dc6a53b71188`, `bb4ed9055250f0af`, `c317fd69f0731c89`) sample their BC1 alpha atlas at mips 5-11 when close to the camera. The early `OpKill` ahead of the sample leaves the quad's survivors deriving the LOD from the killed lane's stale coordinates, and Turnip's picture changes from run to run. The library has 6,617 pixel shaders of that shape (6,811 sites). With the general demote-to-helper pass tracked in #965, replaying the captured Limgrave foliage frame removes the grey stippled cards on both drivers, makes Turnip bit-for-bit deterministic across replays, makes the entire upper tree region (`y=0..348`) bit-identical between Turnip and Qualcomm, and lowers GPU time slightly (Turnip `24.13 -> 23.88 ms`, Qualcomm `29.95 -> 29.68 ms`).

## Frame rate and Android performance

`CSFlipper::Execute` (`main+0x19d1a80`) picks mode `13` (40 fps, 25.00 ms docked) or mode `4` (30 fps, 33.33 ms handheld) from a 10-float `.rodata` table (`main+0x344aa70`) and spins on `nn::os::GetSystemTick()` until the frame time has passed. With `fps_target 60` the host writes `1/60 - 0.5 ms` into the table, found by its lookup rather than by build ID, so the host's present pacing sets 60 fps; `DM_FPS_TARGET=0` keeps the game's own cap. Upstream measured 40.0 fps with the stock cap and 59.6 to 60.0 fps with `fps_target 60` on an Apple M6 ([FromSoftware's `CSFlipper` frame-time table](../../../docs/reference/frame-rate.md#fromsoftwares-csflipper-frame-time-table-found-by-its-lookup)).

Measured on AYN Odin 3 (Adreno 830, 1100 MHz GPU, 16 GB RAM) in open Limgrave (~1,470-1,670 draws, ~22-23 submissions/frame, on the combined branch carrying the open rendering fixes):

- **Dynamic submission slots:** growing the command-buffer slot ring on demand (`8 -> 16` in open Limgrave, retiring idle slots on menus) eliminated `13.3-13.6 ms` per frame of slot waits (`-> 0.0 ms`), cutting replay recording from `33.0 ms -> 12.0 ms` and queue-submit lock wait from `9.5 ms -> 1.9 ms` on Turnip (`5.6 GiB` process RSS on Turnip and `3.8 GiB` on Qualcomm Stock on the combined branch; `5.4 GiB` and `3.3 GiB` on `android` `03effde7` + this profile alone).
- **Docked (`1920x1080`):** Turnip Gen8 V39 runs `31.5-32.0 fps` clear (`26.0 ms` GPU busy p50) and `31.4-31.7 fps` in rain (`26.8-27.9 ms` GPU, `26.0-26.2 ms` with **Lighter shading**); Qualcomm Stock runs `29.2-29.6 fps` in rain (`29.7 ms` GPU, `28.6 ms` with **Lighter shading**), with clean visual parity when the open rendering fixes are applied.
- **Handheld (`DM_OPMODE=0`, `1536x864`):** Turnip Gen8 V39 runs `33.0 fps` clear (`26.7 ms` GPU with GSR2 1:1, `34 fps` / `24.5 ms` with `DM_VK_DLSS=1`) and `29.5 -> 32.7 fps` in rain (`29.8 -> 26.2 ms` GPU with **Lighter shading**, `-3.6 ms`; `36.6 -> 40.0 fps` / `25.0 -> 21.4 ms` in lighter views).

## Found on this game

- [Texture storage classes (`GetStorageClass`)](../../../docs/reference/nvn-objects.md#texture-storage-classes-getstorageclass): NVN2 unified non-compressible class (`0x100`) and compressible classes for FromSoftware's pool router.
- [FromSoftware's `CSFlipper` frame-time table, found by its lookup](../../../docs/reference/frame-rate.md#fromsoftwares-csflipper-frame-time-table-found-by-its-lookup): build-ID-free `.rodata` table lookup (`main+0x344aa70`, 10 slots).
- [Occlusion queries begun for draws no report reads (Vulkan replay)](../../../docs/reference/rendering.md#occlusion-queries-begun-for-draws-no-report-reads-vulkan-replay): first-report handling for paired occlusion queries.
- [Cube views count their layers in cubes](../../../docs/reference/rendering.md#cube-views-count-their-layers-in-cubes): layer-count fix for IBL cube views.
- [A depth clear outside a render pass keeps a stale LRZ on Adreno (Android)](../../../docs/reference/rendering.md#a-depth-clear-outside-a-render-pass-keeps-a-stale-lrz-on-adreno-android): `DM_VK_DS_CLEAR_PASS` routes whole depth/stencil clears through a dynamic-rendering pass on Qualcomm's driver.
- [Every submission slot kept by a game that needs a few (Android)](../../../docs/reference/memory.md#every-submission-slot-kept-by-a-game-that-needs-a-few-android): dynamic submission slot growth and idle retirement.

## Open

- **Rendering correctness:** bring-up runs on `android` without these, but foliage cut-outs on both drivers (#965), sub-wave subgroup compute stripes on Qualcomm (#967), and dynamic UBO blue lighting/skin on Qualcomm (#968) remain open.
- **Pipeline prewarm:** `pso_manifest.tsv` and `vk_prewarm.bin` are not checked in yet (upstream nxnative ships a Metal `pso_manifest.tsv.gz`).
- **Extended gameplay:** Shadow of the Erdtree areas, late-game boss arenas, and Bink 2 cutscenes are not systematically verified yet.
- **Low-RAM devices:** `main` reaches `5.4-5.6 GiB` resident on Turnip (`3.3-3.8 GiB` on Qualcomm Stock) in open Limgrave on a 16 GB device; 8-12 GB devices need real-device testing and low-RAM profile key tuning if needed.
