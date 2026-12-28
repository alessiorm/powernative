# Fast Fusion (`040041E0212AE000`)

A Switch 2 game: v262144, SDK 20.5.13 (`Ounce`), NVN2, Shin'en's engine. Modules `main` and `sdk`. **Plays on the Mac** (M6, 16 GB, macOS 27.2, 2026-11-14): title, Championship menus, the first available race, acceleration and scenery streaming, with sound enabled. The final race run renders the sky and volumetric fog; the earlier black sky was the missing fog dispatch described below. Testing totalled 9 minutes 50 seconds, including starts, menus and a final 30-second boot/menu check after rebasing onto current main; no race was completed. No iPhone or iPad test or IPA build.

**Android prewarm (v262144, 2026-12-24, open).** Turnip captures supplied 4 additional [draw recipes](vk_prewarm.tsv). Each measured build and wait took at least 16 ms. The R4 timing file lacked a matching run log. All four records also occurred byte for byte in the R3 capture for this build, including two with three color attachments. Startup and gameplay impact remain unmeasured.

## What it needs

| Setting | Where | Why |
|---|---|---|
| `modules main sdk` | [`game.tsv`](game.tsv) | the host supplies the imports that otherwise reach `subsdk0` and `subsdk1`; neither needs to load |
| `mem_reserve 0x270000000`, `mem_alias 0x10000000`, `mem_stack 0x10000000`, `app_pool 0x240000000` | `game.tsv` | the Switch 2's 9 GB pool; the game requests an 8.94 GB heap in the 9 GB heap region |
| `sys_resource 0x0` | `game.tsv` | the NPDM declares no system resource, so virtual address memory is off |
| `depth_mode zero` | `game.tsv` | the game sets near = 0; the offline pipeline archive must use the same depth entry |
| `shader_groups`, `shader_note` | `game.tsv` | name the packages of loose shaders, scene resources and the NDSR pack |

There is no game-specific rewriter patch, host branch or shader override. The shared resource reader has `engine` binding through the `SHN!` / `SHDROUNC` signatures; the instruction and texture-table fixes have `host` binding through NVN2 semantics. Both are at their loosest correct binding. The build row registers this main build only (`e76e60ef4fe21decb40223b5de5e6396`); other versions have not been tested.

## Files and shaders

- The supplied NUP is named v0 but contains a standalone update v262144, with no base package, control data or icon. The actual display version is unknown; the app bundle uses the packer's fallback version 1.0. The update holds all files needed by the tested route.
- RomFS: 3,355 files, 3.62 GB. The `SHN!` wrapper also carries textures, particles and other resources; finding that magic alone does not identify a shader.
- 152 loose `.shdr` files and 402 `.w3d` scene files contain 2,948 unique shader stages in `SHDROUNC` objects. All 26 shader control keys and GPU-code areas captured at startup match the offline extraction byte for byte. See SHN resources and embedded shader objects.
- The loose NDSR pack contributes 28 more stages. [`shader_map.tsv`](shader_map.tsv) has 2,976: 1,398 vertex, 1,431 pixel, 85 compute, 31 task and 31 mesh. Every shader builds on the Mac.
- The task and mesh programs need subword stage-memory accesses. Before those were implemented, all 62 failed to translate.
- `cded8d0899ba4a6d` (`shaders/volumetricfog.shdr`) needs indexed texture handles in NVN2 compute c0. Before the fix its reflection could not load and the race's sky was black. All 2,975 other base Metal shader sources are byte-identical across that fix.
- [`pso_manifest.tsv`](pso_manifest.tsv) records the title, menus and first race: 932 shader, 292 render-pipeline and 2 compute-pipeline rows. It does not cover the other courses.

## Running on the Mac

Build with `python3 scripts/build_ipa_from_nsp.py <folder> --platform mac-app`. The Mac app is self-contained. The NUP has no icon, so `--icon <image>` is needed for a game-specific app icon.

For development, use `--platform mac` and the command it prints, with `DM_WINDOW=1 DM_WINDOW_TOP=1 DM_METAL_HUD=1`. The work folder on this machine is `/Volumes/S790/nsp/Fast Fusion/040041E0212AE000-work`; `run/boot.sh <log> <seconds> [VAR=value ...]` starts its own renamed host, with `DM_CTL=run/ctl.txt`. `DM_FOCUS_KEEP=1` keeps scripted runs progressing when another app takes focus. The test's memory cap is 10 GB.

From the title: `L+R`, then four separate `A` presses select Championship, the first league, the first cup and the first vehicle/start. Wait between menu transitions. `A` accelerates; `LLeft` / `LRight` steer. A frame-based route from a fresh start is `f600:L+R~f30,f780:A,f900:A,f1020:A,f1140:A,f2200:A~f2400`. Capture after frame 2400 for an early race frame. The first shader and pipeline preparation can delay the first start.

## Android

Played with the Android app on the AYN Odin 3 (Adreno 830, 24 GB), on the phone's own driver and on Turnip v32 (2026-11-19): title, menus and races, about 60 fps. A race in Docked (1080p) takes about 14.5 ms of GPU time (DLSS 960x540 to 1920x1080 on the stand-in, GSR 2); in Handheld about 12.3 ms (640x360 to 1920x1080). Memory: the host's footprint up to about 1 GB on the phone's driver and 3 GB on Turnip, GPU memory up to about 4.6 GB ([readiness.tsv](readiness.tsv)).

- **Pack (resolved, #566).** The Vulkan build for v262144 now translates all 2,976 shaders, including the 31 task and 31 mesh programs previously excluded by [the delta manifest](vk_delta.tsv). The tested gameplay route made no mesh draws, so rendering on that path remains unverified.
- **Choices.** Docked (1080p) and Handheld from the `graphics_scale` rows, and the Upscaler row (`dlss_standin`): see [Graphics on Android](#graphics-on-android).
- **Starter set.** [shader_first.tsv](shader_first.tsv): 393 shaders. The original 391 keys came from a first start without a library. Race entry on v262144 also requested the particle pair `ec41166d4d5a8ca0` and `0eec1ef78f99a784`. Seeding both avoids starting translation for that pair while the race loads. Without a library the picture is black for the whole first route while they build.
- **Not in the profile.** A prewarm seed: the key lists of runs on both drivers (254 pipelines) were made and play their keys back in 0.1 s; the seed is a binary file built from them.

### Graphics on Android

The game renders its 3D scene at a size its scripts pick and evaluates NVN2 DLSS on it; the host draws that DLSS call with its stand-in (`vka_dlss.c`). Measured on the AYN Odin 3, phone's own driver, a race (2026-11-19):

| Launcher choice | Operation mode | DLSS call | GPU, fps |
|---|---|---|---|
| Docked (1080p), the default | docked | 960x540 to 1920x1080 (2x) | about 14.5 ms, 60 fps |
| Handheld | handheld | 640x360 to 1920x1080 (3x); the window crop is 1920x1080 since the host reports the Switch 2's 1080p screen in handheld mode (before, 1280x720) | about 12.3 ms, 60 fps |

The menus evaluate DLSS at 1920x1080 to 1920x1080 (NVIDIA's DLAA: anti-aliasing at the same size). The Upscaler row picks what draws the call: GSR 2 (the default: temporal, three passes and RCAS), FSR 1 (spatial, faster), FSR 3.1 (temporal) or Bilinear. All four keep the colour's alpha, which the game composites its 3D layer over the menu UI by.

The game's own Options, GRAPHICS (TV mode), docked, as its menu describes them and as they ran:

| Mode | The game's description | On the phone (system driver, docked, cup 1 race 1) |
|---|---|---|
| PURE | 60 fps, 1440p dynamic resolution, dynamic cubemap reflections, no anti-aliasing, no AO | 2560x1440 drawn directly, not upscaled; GPU busy p50 20.6–20.9 ms, 47–48 fps; no shadow map in races |
| PERFORMANCE (default) | 60 fps, 1080p, realtime reflections, dynamic shadows, AA, AO | 960x540 to 1920x1080 (upscaled, render 1/2 of the output); 14.25 ms, 60 fps; 2048x2048 shadow map, about 20 passes a frame |
| BALANCED | as PERFORMANCE, 1440p | 853x480 to 2559x1440 (upscaled, render 1/3 of the output); 14.75 ms, 60 fps; 2048x2048 shadow map, about 20 passes a frame |
| QUALITY | 60 fps, 4K, realtime reflections, static and screen-space shadows, AA, AO | 1120x630 to 3360x1890 (upscaled, render 1/3 of the output); 16.65 ms, 59 fps (18.5 ms, 54 fps on Turnip v32); no shadow map in races |
| ULTRA QUALITY | 30 fps in races, 4K, realtime reflections, dynamic shadows, AA, AO | 1280x720 to 3840x2160 (upscaled, render 1/3 of the output); 24.55 ms; the game sets present interval 2 in races, 30 fps; 4096x4096 shadow map, about 20 passes a frame |

A mode takes effect only once its `(A)` prompt is confirmed: Left and Right on the GRAPHICS row move a preview, and leaving with B before A keeps the old mode, which is why earlier runs saw no mode change anything and Options showing PERFORMANCE again. Confirmed with A, the choice is written to the save (`save commit`, `renderModeConsole` in `save.bin`) and holds across a restart; the host needs no change for it.

Measured on build `454aab61` (2026-12-04, one race a mode, the same route; the launcher's Upscaler GSR 2). The game draws at most the size `oe::GetDefaultDisplayResolution` reports, and the host reports a 1080p TV when docked, so every mode presents into the same 1920x1080 window with the full scene: BALANCED, QUALITY and ULTRA QUALITY upscale to 1.78x, 3.06x and 4x the window's pixels, and PURE draws 1.78x, which are scaled down at present. The size is fixed for the whole race (one `WindowCrop` line and one upscaler size a run), so the game's dynamic resolution does not act on this host. The shadow maps are 16-bit depth passes (`D16_UNORM`, one colour target); QUALITY and PURE draw them only in the menu scene, not in races. An 8192x8192 depth pass runs 42 times at load in every mode.

## Rendering and memory

**Android, v262144 on AYN Thor (12 GB).** Race entry placed 17 pools of 128 MiB and reached 2,355 MiB of images. Just before the stall the Normal zone had 9,955 free pages (39 MiB) and Movable had 563,057 (2.15 GiB). With all 393 starter keys, both drivers still stalled. Placing pools by parts saved only 16 MiB at the title screen. The profile uses `low_ram_tex_soft on` because full-detail compressed textures exceed this device's budget during the load. Omitting their finest mip saved 980 MiB across the first 128 eligible images. This keeps 1080p output and costs texture detail on smaller devices. The 24 GB Odin 3 keeps full detail.

The race evaluates DLSS at 960x540 to 1920x1080; the shared MetalFX temporal scaler answers it. The window's captured surface is 3840x2160. Resident memory settled around 6.7–7.0 GB during the first race; GPU allocation about 6.3–6.6 GB, with no sustained growth over the observed interval. On the M6 above, the final run's frame-3000 sample reports frame time p50 34.19 ms (about 29 fps), p95 59.81 ms; GPU time p50 20.30 ms, p95 32.77 ms. This is a diagnostic run with the Metal HUD, shader/pipeline recording and frame captures, not a controlled performance benchmark; the capture at frame 2400 caused a roughly one-second hitch. No performance optimization or comparison against a correctly rendered earlier build is claimed.

## Validation

All 2,976 shaders build on the Mac. The focused graphics/parser suite runs 181 tests with no failures (one optional test skipped), including GPU checks of subword shared stores and synthetic indexed NVN2 texture tables. After rebasing, all 38 documentation, game-profile, chain and environment-switch checks and all 70 Mac packaging tests pass. Python lint adds no findings. The initial broader tool run's environment-switch documentation failure is fixed by current main; its three .NET runtime-selection failures pass when allowed to use the installed .NET 11 runtime.

The broader native graphics suite completes its other targets but fails the clock test's two-nanosecond feedback-conversion tolerance intermittently (`feedback conversion uses the resumed guest epoch`); the same binary passes when rerun alone. The clock implementation and test are unchanged by this port. This broad run is not a clean pass.

Regression level: moderate, because shared shader extraction and translation changed, with the new paths gated by resource signatures or NVN2 instruction/layout semantics. The Binding of Isaac Rebirth is the light original-NVN smoke test: its 19 translated shaders are unchanged, it reaches the same route with no new red log messages, and `regress.py check --quick` passes. The Mac was busy during that run, so its timing differences are not treated as performance evidence. Fast Fusion itself covers the new paths through the title, menus and first race described above.

The v262144 targeted scan now reads 445 of 3,355 files. Its tables and shader package match the full scan, including the 31 mesh-to-pixel pairs in the shader facts.

## Fast Prepare

The v262144 full scan on the AYN Thor matched the profile and found [555 shader source files](shader_files.tsv).

## Found on this game

- [Race entry stalls with free memory in the Movable zone](../../../docs/reference/memory.md#race-entry-stalls-with-free-memory-in-the-movable-zone-android) (Android).

- [Targeted scan fell back on legacy mesh pairs](../../../docs/reference/packing.md#legacy-mesh-pairs-trigger-a-full-shader-scan-android).

- [NVN2 task and mesh shaders fail on primitive IDs and narrow payloads](../../../docs/reference/shaders.md#nvn2-task-and-mesh-shaders-fail-on-primitive-ids-and-narrow-payloads).
- [A key's copy moved from the place the profile's map names](../../../docs/reference/packing.md#a-keys-copy-moved-from-the-place-the-profiles-map-names): `_clock.w3d` also holds two keys the map names under `blocker_full.w3d` (upstream nxnative #3130); the split keeps the map's place.
- SHN resources and embedded shader objects.
- Subword task and mesh payload accesses.
- [The phone's shaders step fails on a shader that does not build on the Mac either](../../../docs/reference/packing.md#the-phones-shaders-step-fails-on-a-shader-that-does-not-build-on-the-mac-either) (Android, 0.3.50, Forgejo #566): the 62 task and mesh programs, until the profile's `vk_delta.tsv` listed them.
- Indexed texture handles in NVN2 compute c0.
- [NVN2 compute descriptor arrays can vary by invocation](../../../docs/reference/shaders.md#nvn2-compute-descriptor-arrays-can-vary-by-invocation): in the volumetric fog shader (`cded8d0899ba4a6d`), each invocation selects a separate 2D shadow texture. Binding 8 exposes 301 c2 handle words, including 3D fog volumes that its shadow samples do not reach.
- [The DLSS stand-in wrote alpha 1 over the colour's alpha](../../../docs/reference/rendering.md#the-dlss-stand-in-wrote-alpha-1-over-the-colours-alpha-android) (Android): the main menu showed only the ship; resolved on GSR 2 and FSR 1, open on FSR 3.1.
- DLSS scalers released under their encoders: already fixed before this bring-up; the earlier report reached its eighth network after about nine minutes.
- [Cached placeholder views after image eviction](../../../docs/reference/rendering.md#cached-placeholder-views-after-image-eviction-android) (Android, v262144, AYN Thor). At race entry with the 391-shader starter layer, the system driver read through a stale image view in `vkUpdateDescriptorSets` six milliseconds after 36 images were evicted. The fault at `vulkan.adreno.so+0x1eb72c` read offset `0x48` from `0x7ffffff`. The dump did not identify which view failed, so the link to this cache is inferred.

- [A 2D texture in a cube slot binds the zero cube](../../../docs/reference/rendering.md#a-2d-texture-in-a-cube-slot-binds-the-zero-cube) (Android): `vka_tex_id_can_cube` falls back to the cube placeholder for `1x1` 2D placeholders behind cubemap views (`cded8d0899ba4a6d`, `4927a5fe392e5496` at race load on the Android app on the Odin 3, system driver and Turnip v32).
- [DLSS debug overlay setters](../../../docs/reference/rendering.md#dlss-debug-overlay-setters): `nvnDlssParametersSetOverlayDebugLayer`, `nvnDlssParametersSetOverlayFullScreen`, `nvnDlssParametersSetOverlayJitterDebug`, and `nvnDlssParametersSetOverlayShowNans` implemented as no-ops (Android app on the Odin 3, system driver and Turnip v32).
- [Shin'en engine runs at half speed under a 30 fps cap](../../../docs/reference/frame-rate.md#shinen-engine-runs-at-half-speed-under-a-30-fps-cap): fixed `1/60 s` step requires `eFrameskipType` `odd` at 30 fps (0.97–1.03× speed on the Android app on the Odin 3, system driver and Turnip v32).
- [NVN2 draws with 32 vertex attributes](../../../docs/reference/rendering.md#nvn2-draws-with-32-vertex-attributes-android) (Android): `BindVertexAttribState` with `n=32` recorded and replayed on Android Vulkan (Android app on the Odin 3, system driver and Turnip v32).

## Open

- **Open, 0.4.0 on AYN Thor (Android 13).** With the original 391 starter keys, the device stopped responding during race entry. A matching native crash has not been confirmed.
- **Current, full library.** The 0.4.1 test build entered the race on the system driver and Turnip v27.0.0-R3 using the 0.4.0 test settings (2,976 prebuilt shaders, 720p, Strong RAM saver and file-backed shader and texture pools). These runs do not isolate which setting matters.

- Later courses, a complete race, multiplayer, online modes and frame generation have not been tested.
- The log still reports an unbound vertex uniform slot in the startup effect (`eb5ec3e356bf7ad1`, slot 1), two unimplemented DLSS overlay setters called with zero, and a cube view of a one-face texture. Their effects outside the tested route are not established; none was hidden with a profile switch or stub.
- Android, GRAPHICS modes: whether QUALITY's screen-space shadows and each mode's reflections are drawn as on the console is not established (the grid screenshots look alike at the size compared); the 4K output sizes need the host to report a larger TV when docked, which it does not ([Graphics on Android](#graphics-on-android)); the larger modes' upscaled pixels beyond the window are drawn and then scaled down.
- Android: `nvnCommandBufferSetProvokingVertexMode` is not implemented (logged once). On Turnip one pipeline was still made on the frame path after prewarm (6.9 ms).
- AYN Thor: previous logs reported GPU parts spanning 47.7 s on Turnip v27.0.0-R3 and 127.5 s on the system driver at the first race load. A cold Turnip diagnostic run rebooted the device. The later system-driver verification froze after frame 723 and needed a hard reset. Its surviving log ends at 3,613 MiB of tracked Vulkan allocations, before the first logged fog dispatch. Neither boot had a previous-kernel log. The cause of the hangs is open. The fog shader rewrite passed Vulkan 1.3 validation offline.
- No on-device iOS validation. The app's icon is absent because the supplied NUP carries none.
