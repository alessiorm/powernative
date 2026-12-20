# The Legend of Zelda: Echoes of Wisdom (`01008CF01BAAC000`)

Update 1.1.0 (v196608) over the base game, SDK 20.5.1, NintendoWare G3d / Ui2d / Vfx / Atk / Font on NVN. Modules `main`, `subsdk0` (GLSLC), `subsdk1` (NintendoSDK_movie) and `sdk`.

## Status

Playable on the Mac: title movie and logo, file selection, the opening autosave and its reload, and Link's opening Suthorn Ruins corridor through the raised door, rubble jump and upper hall. Movement, jumping, sword input and the right-stick camera work. Both Mac and iOS shader builds produce all 9,858 libraries with no unresolved bindings. An unsigned IPA was built (about 7.8 GB); iOS gameplay remains untested.

Android (AYN Thor, Adreno 740, build `c60a38ad`, 2026-11-16): a fresh save reaches the opening prologue and Suthorn Ruins corridor in about 30 s on both drivers, once the stand-in font has U+25A1 ([Found on this game](#found-on-this-game)). Turnip (Mesa 27.0.0-devel): 60 fps, no red line. Qualcomm's own driver: about 35 fps in the dark opening room (GPU 17 ms) and one red line, `texture copy 0x35 → 0x35 needs a draw (… VkFormat 129)`, not traced.

## What it needs

| Setting | Where | Why |
|---|---|---|
| 4 GB address space, 256 MB alias and stack regions, `app_pool 0xCD500000` | [`game.tsv`](game.tsv) | NPDM declares no system resource; the game sets a 3.11 GB heap inside the 3.25 GB heap region |
| `mem_used 0x6400000` | `game.tsv` | the rewritten modules need 100 MB, exceeding the default 64 MB |
| `sys_resource 0` | `game.tsv` | NPDM META +0x14 is zero: virtual address memory is disabled |
| `pad_layout full` | `game.tsv` | the right stick rotates the camera |
| `depth_mode zero` | `game.tsv` | the game selects near-zero depth; offline pipeline bases must use the same vertex entry |
| `fps_target 60` | `game.tsv` | the game's frame governor (static manager `main+0x34bd4b0`, enable byte `+0x3e4`) drops to 30 fps after one frame over 1/60 s and, measuring wall time at interval 2, never returns; the host turns it off at 60 or holds it at 30 (`hle_fpslock.c`, the "Grezzo frame governor enable" row) |

No game-specific rewriter cuts, SDK cuts or host branches are needed for the tested route. Only update 1.1.0 is registered; the base build has not been brought up.

## Render size

Found by disassembly of main 9f221e1a (1.1.0), 2026-11-23; untested on a device.

- **The steps:** the 3D scene is one of 21 sizes in steps of 64x36, a table of u32 widths at `main+0x2948260` (step 0 1920, step 20 640; steps 21 and 22 are 3840 and 5760), the height the width × 0.5625. Steps above 22 give 1280x720. The render thread's step command (`main+0x27ef490`) stores a mode's step (`gfx+0xac38` handheld, `+0xac3c` console, gfx = `[[main+0x34cadd0]+8]`) and resizes the scene (`main+0x2774870`, the size at `gfx+0xac28` / `+0xac30`); an operation mode change (`main+0x27743d0`) takes the new mode's step the same way. The output (`gfx+0xac18`, 1280x720 / 1920x1080, `vi::SetLayerCrop`) and the HUD are not part of it.
- **The lists:** two step selectors in the game manager (`main+0x34bd7a0` handheld, `+0x34bd7d8` console) are made at boot (`main+0x27ef090`) from six u32 steps each, deduplicated and sorted: handheld `main+0x28daa4c` 10-15 (1280x720 to 960x540), console `main+0x28daa64` 0, 2, 5, 7, 8, 9 (1920x1080 to 1344x756). Their index starts at the mode's starting step; a step not in the list throws (`main+0x27ef420`). The starting steps come from one `movz x10,#14` / `movk x10,#8,lsl #32` at `main+0x33ca84` (1024x576 handheld, 1408x792 console), and boot sends them (`main+0x33ea08`). The scene itself is made at boot from each mode's starting size, `main+0x33caa8` (`movz x10,#1024` / `movk x10,#576,lsl #32`, handheld) and `main+0x33ca8c` (`movz x11,#1408` / `movk x11,#792,lsl #32`, console), stored at `gfx+0xac28` / `+0xac30` and read by the scene makers (`main+0x33cf4c`, `main+0x35d95c`); the boot's step command does not resize it. On the phone (2026-11-23, combo-v0351@61ee0aa, docked, `DM_WINDOW_SIZE=640x360`) the steps were lowered but every scene pass stayed 1408x792, so `res_steps` writes the sizes too. Above both, `datasheets/Resolution.gsheet` (RomFS; loaded at `main+0x16ab2dc` into `[main+0x34b7f68]`) names each mode's size as a string such as `1408x792`; `main+0x2361740` / `+0x236184c` turn the two names into steps with the parser `main+0x2361b90` (a search of the 23 names at `main+0x34cae40` from step 0, `mov x9, xzr` at `main+0x2361c40`, default step 10 at `+0x2361c44`) and set each mode's step, size and selector value directly. `res_steps` starts that search at the cap and raises the default to it, so a name above the cap gives the cap.
- **The dynamic resolution** (the game manager's frame task, `main+0x345f38`): it keeps the GPU's share of the frame; six samples over 90 % step down the list, six under 70 % step up. On the Pixel it stayed at 1024x576 handheld; docked it went 1408x792 → 1472x828 → 1600x900 after a switch (log 2026-11-11 18:40).
- **`res_steps`** (`loader.c` `steps_apply`): with `DM_WINDOW_SIZE=<w>x<h>` (Game resolution) each list whose largest size does not fit starts at the largest step that fits and goes down from there, and a starting step above it moves down to it with its starting size, so 960x540 is step 15, 848x480 step 17 (832x468), 640x360 step 20; Phone 1080p and Original change nothing, 1280x720 only the console list. The table stays.

## Rendering and shaders

- **Resolved: the Mac app had no shader-pair tables** ([Shader-pair tables in a Mac app](../../../docs/reference/shaders.md#shader-pair-tables-in-a-mac-app)), so the host skipped the pipeline prebuild although all 9,858 shader libraries were built. The first app had a 308.4 ms frame, 283.5 ms of it pipeline acquisition and 5.9 ms GPU work. With the tables an offline prebuild built all 7,495 bases with no failure. A player first reported audio over half a second ahead of the picture and drops to about 50 fps; after repacking, completing the prebuild and restarting the same opening, audio in sync or only slightly off and no stutter seen. This is playtest feedback, not a controlled cold-cache A/B (the learned pipeline list and the restart changed too), so neither a general synchronization fix nor hitch-free later play is established. Found by [PR #260](https://github.com/seedds/nxnative/pull/260).
- **Resolved: the bundled pipeline archive was built for the wrong depth mode** ([GitHub issue #758](https://github.com/seedds/nxnative/issues/758)). The missing `depth_mode` defaulted to `gl`, despite the near-zero NVN calls recorded below. The profile now declares `zero`; the [general mismatch check](../../../docs/reference/shaders.md#offline-pipeline-archive-and-profile-depth-disagree) compares the profile with runtime observations. The reporter verified rejection before the correction and acceptance of all 16 probed bases after rebuilding the archive. Their 150-second opening run did not cover the castle, so its improved fps samples do not establish castle or later-scene performance.
- **Archive validation (Mac):** both depth modes built all 7,495 bases. The same cached `157e1b96c8da` shaders and matching host revision `f8389959` rejected the GL archive and accepted the corrected archive (16/16 probes). This isolates archive selection on the opening route, rather than validating the latest chain or castle performance; reruns can reuse device caches, so their fps is not a cold-cache comparison. The scripts, archive-build logs, route logs, screenshots and `summary.json` are in `01008CF01BAAC000-work/issue758/` beside the NSPs. This key does not change the shader-library input digest: rebuild the archive and repack the app.
- **Open: short dips below 50 fps on entering the castle or changing scenes** (a later playtest, not sustained slow movement). A nearby foreground frame took 212.0 ms (189.7 ms submit/present, 7.1 ms GPU) with six new pipelines, 46 new shader libraries, 134.3 ms of pipeline and library acquisition and 34.0 MB of first texture uploads (6.7 ms); 145 hybrid draws, so the prebuilt stand-ins were in use. This does not isolate compiler CPU time, and other long transition frames had little or no pipeline work. Castle-entry timing with the corrected archive remains unvalidated: no castle save or repeatable input route was available for issue #758. Background-window timing is excluded.
- **Current:** lower-left window origin and near-zero depth, both selected from the game's NVN calls. The existing host handling used by [Link's Awakening](../01006BB00C6F0000/README.md#rendering) applies.
- **Resolved: a false red cube/2D warning at the first raised-door transition.** The particle fragment shader `aca252efc381a89d` (`region_common/effect/Common.ptcl`, BNSH at `0x59bc000`, variation 3868) chooses reflection cube slot 14 only when the first integer in uniform slot 13 is positive; otherwise it samples cube slot 13. The captured failing draw has that integer equal to zero and a valid 64×64 cube in slot 13. Slot 14 retains a 1408×792 2D depth-stencil texture (ID 272), so it is unused by this draw. The NVN descriptor itself is 2D: no cube view was lost. The existing zero-cube binding is valid; reporting the binding as a rendering error was wrong. Its [general handling](../../../docs/reference/rendering.md#a-2d-texture-in-a-cube-slot-binds-the-zero-cube) now reports an informational fallback. The particle shader and rendered output require no workaround.
- **Warning validation:** the isolated replay first reproduced the red line in 52.6 s; tracing captured the conditional input and selector. After the fix, the same fallback and the following room render without red lines (63.3 s through frame 3600). The GPU regression has 42 checks under Metal API validation: all pass, versus six false diagnostic failures before the fix. Reproduction scripts, isolated saves, logs and the room screenshot remain under the game's work folder in `cube-repro/`. The unsigned IPA was rebuilt with the fix.
- 9,858 unique shaders: 5,268 vertex, 4,553 pixel and 37 compute; 7,495 variation pairs. The split finds 9,818 in RomFS containers and 40 in `main`. No unbuilt shader and no undecoded binding in the full Mac build.
- **Current:** 281 prewarm entries in [`pso_manifest.tsv`](pso_manifest.tsv), recorded through the title, menus, save reload and opening corridor. The final Mac check loaded 144 shaders, 129 render pipelines and eight compute pipelines in 0.37 s of background work, with no unmatched shader keys.
- Files: models and maps in `region_common/actor` and `region_common/map`, shared BNTX textures in `region_common/sharedtexture`, 96 `.bfsha` archives under `region_common/shader`, six `.ptcl` effect files, and SARC `.arc` UI archives. Nineteen WebM movies; NintendoWare sound in `region_common/audio/edward.bfsar` and `.bfstm` streams.

## Audio and memory

- **Current:** the SDK audio renderer runs at 48 kHz, 240 samples per frame, 96 voices and a six-input DeviceSink. The Mac callback reports non-silent output and no underruns in the tested route.
- The first dungeon corridor settles around 1.7–1.8 GB resident with 1.3 GB allocated by Metal. Level transitions change the footprint; the seven-minute repeat ends at 1,831 MB resident / 1,261 MB Metal, with a stable 490-pool count and no continuing growth in the stationary corridor windows.
- The corridor runs at the game's 60 fps when the Mac window is presenting. Missing shader-pair tables and an archive built for the wrong depth caused first-use pipeline hitches (see [Rendering and shaders](#rendering-and-shaders)). Window-inactive timing is not a gameplay frame-rate measurement.
- **Validation:** four-minute and seven-minute repeats through the opening corridor, followed by an 85-second run of the finalized profile with prewarming enabled. The final run has no red line. Timed runs end deliberately with SIGALRM (`CRASH sig=14`), rather than a game crash. The unsigned IPA's ZIP CRC check passed; it contains all 9,858 base shader libraries and no signing entries.

## Mac routes

The development build is `01008CF01BAAC000_build/` beside the NSPs, with runs and diagnostic saves in `01008CF01BAAC000-work/run/`. Set `DM_ROMFS` to the build's `extract/v196608/RomFS`, `DM_MSL_DIR` to `shader/cache`, and `DM_NVN_SHMAP` to this profile's `shader_map.tsv`.

- A fresh save starts the opening prologue and creates File 1's Suthorn Ruins autosave. Subsequent starts show the title.
- From that save, `DM_KEYS="f600:L+R~0.5,f720:A,f840:A,f960:Up,f1080:A"` selects File 1, the autosave, then Yes (the confirmation initially selects No).
- In the opening corridor, `LUp~5` reaches the first raised door platform; `LUp+B~1.2` jumps onto it and triggers the opening. In the next room, jump over the low rubble with B, then walk up the stairs. The right stick rotates the view; Y swings the sword.
- `DM_CTL=<file>` accepts live inputs and `shot <absolute PNG path>` as described in [debugging](../../../docs/agents/05-debugging.md#scripted-input-and-thread-scheduling).

## Open

- Later gameplay and iOS runtime validation remain open.

## Found on this game

- **Mac app pair tables:** [Shader-pair tables in a Mac app](../../../docs/reference/shaders.md#shader-pair-tables-in-a-mac-app).
- **An archive built for the profile's default GL depth was rejected at runtime:** [Offline pipeline archive and profile depth disagree](../../../docs/reference/shaders.md#offline-pipeline-archive-and-profile-depth-disagree).
- **Unused conditional cube inputs are not rendering errors:** [A 2D texture in a cube slot binds the zero cube](../../../docs/reference/rendering.md#a-2d-texture-in-a-cube-slot-binds-the-zero-cube).
- **Android: a crash at boot on U+25A1, which the stand-in standard font lacked** (`CRASH sig=11 addr=0x38 pc=main+0x8b37c`, AYN Thor, 2026-11-16): [A game crashes on a glyph the standard shared font lacks](../../../docs/reference/services.md#a-game-crashes-on-a-glyph-the-standard-shared-font-lacks).
- **A stale `DM_ROMFS` crashed the game 0.3 s after `nnMain`:** [A stale `DM_ROMFS` path crashes the game soon after `nnMain`](../../../docs/reference/packing.md#a-stale-dm_romfs-path-crashes-the-game-soon-after-nnmain).
- **A cached vibration-device answer prevented rumble after a late controller connection** (upstream, a Bluetooth pad on a Mac): [A vibration device before its controller connects](../../../docs/reference/services.md#a-vibration-device-before-its-controller-connects)

## Fast Prepare

Current for 1.1.0. The [source list](shader_files.tsv) adds 46 files beyond the first occurrences in the shader map, bringing the targeted scan to 154 files. [igawa6’s full and targeted scans](https://github.com/igawa6/peanuts-native/commit/cb06995196e2a6b3720a0afabf4435340702a586) produced matching tables. Upstream measured 6.9 s for a full scan and 2.3 s for the targeted scan on PC. Local timings remain open.
