# The Legend of Zelda: Tears of the Kingdom – Nintendo Switch 2 Edition (`0400F2C0115B6001`)

Version 1.4.3 uses SDK 20.5.22 for Switch 2 and NVN2. It has its own code, graphics and memory layout alongside the [Switch version](../0100F2C0115B6000/README.md). A standalone Edition archive supplies 1.4.3 as its base package (catalog version 0). The packer checks the build IDs of `main`, `subsdk0` and `sdk`.

**Android prewarm (v0, 2026-12-24, open).** Turnip captures supplied 7 additional [draw recipes](vk_prewarm.tsv). The frame-path log recorded a link of at least 16 ms for each pair. Each pair matched only one state in its capture. Startup and gameplay impact remain unmeasured.

## What it needs

- The game requests a 7.88 GiB startup heap and a 9 GiB application pool. The profile uses the heap and alias layout measured in the upstream [1.4.3 bring-up](https://github.com/seedds/nxnative/commit/c6523f335).
- Its boot module is registered by an NRR and collected during Prepare. [Dictionary-compressed NROs](../../../docs/reference/packing.md#dictionary-compressed-nros)
- Its opening movie upscaler uses shaders in the Rouleau resource archive. [Bare Rouleau shader networks](../../../docs/reference/shaders.md#bare-rouleau-shader-networks)
- The Android prologue calls `SetRenderEnableConditional`. On the system driver the HUD appeared over a dark scene with the default replay behavior. With `render_cond on` the cave and characters rendered and the ignored-condition warning disappeared. [Conditional rendering evaluated at replay](../../../docs/reference/rendering.md#conditional-rendering-evaluated-at-replay)

## Game speed

Current, 1.4.3 (2026-12-27, AYN Thor). The game steps its world by 60 divided by its frame-rate controller's interval. Without `fps_decouple sead` its only full-speed rates are 60 and 30 fps, so a scene that misses 60 is held at 30. The profile hands it the measured rate instead: over 10 s windows the game time stayed within 1 % of real time standing at 35, 51 and 54 fps, and between 95 and 100 % while running and climbing (a long frame's lost time is not caught up). [A game whose speed follows its present interval runs slow when frames come late](../../../docs/reference/frame-rate.md#a-game-whose-speed-follows-its-present-interval-runs-slow-when-frames-come-late)

The game asks for present interval 2 while a movie plays, and its player takes one picture per game frame. With the measured rate alone the movies ran at twice their speed (20.00 s of pictures in 10.03 s). The host now keeps the interval's rate while a decoder hands out pictures: 20.00 s in 20.00 s. [Movies at twice their speed with a measured game rate](../../../docs/reference/frame-rate.md#movies-at-twice-their-speed-with-a-measured-game-rate-android)

## Render size

Current, 1.4.3 (2026-12-27, AYN Thor, handheld mode, 1920x1080 window). The game lowers its 3D scene by itself when the GPU is late, down to 0.6 of the window (1152x648); the HUD stays at the window's size. It decides by the GPU time between two timestamp reports of one submission. With one time for the whole submission it read 0 ms, kept 1920x1080 and dropped frames instead. `gpu_timestamps segment` gives it the real time. The picture is slightly softer in heavy scenes. `DM_NVN_GPU_TS=submission` restores the full size.

Mean frame rate over 60 s from the same save, Turnip 27.0.0-R4, GPU at 680 MHz, 30-31 °C:

| Place | Before (interval 2, 1920x1080) | `fps_decouple sead` | and `gpu_timestamps segment` |
|---|---|---|---|
| Lookout Landing | 30.0 | 39.8 | 54.0 |
| Campfire on the Great Sky Island | 30.9 | 38.6 | 52.7 |

A fixed scene of 960x540 brought 54.4 fps at Lookout Landing, where recording about 4,500 draws takes 14.5 ms a frame, so the profile offers no smaller size.

## Ground

Current, 1.4.3 (2026-12-27, AYN Thor). Without `tiled_wb on` the ground of Lookout Landing lost its sunlight, shadows and grass about 25 s after loading, while buildings and characters stayed lit. The game draws the terrain tiles' normal maps (260x260 RG8, 9 levels) on the GPU and later moves them with `memcpy`, as in the [Switch version](../0100F2C0115B6000/README.md). With the write-back the ground kept its light through 90 s of standing and in a session of six and a half minutes. It ran fewer than 257 times in that session, and the GPU time of a frame did not change (24.0 ms with and without, at the full scene size). [Render passes into textures uploaded from their storage](../../../docs/reference/nvn-objects.md#render-passes-into-textures-uploaded-from-their-storage)

## Ultrahand and Recall

The screen picker reads an actor's memory after the game freed it, as in the [Switch version](../0100F2C0115B6000/README.md#screen-picking-in-ultrahand-and-recall). This build has the same seven sites; both profiles take the search and the stub from `dm/tools/totk_screen_pick.py`. Played on the AYN Thor for over two minutes with one of them aimed, half of it walking and turning: Ultrahand highlights objects and offers to grab them, Recall aims, no crash. The crash was not provoked without the stub.

## Drivers

Qualcomm's driver 512.676 (`0x802a4035`, AYN Thor, 2026-12-28) showed the faults below; Turnip 27.0.0-R4 shows none of the first four. All are fixed or worked around in the replay, the first three for Qualcomm drivers before 512.800 only. Both drivers were compared, standing still, at Lookout Landing, in the Room of Awakening, under the castle, at a campfire and by the pillars on the Great Sky Island and in the Depths; and in 165 s of running and turning at Lookout Landing, on Qualcomm's also from the campfire. No flicker, refused pipeline or crash was left.

| Seen | Cause | Entry |
| --- | --- | --- |
| Clouds missing in most frames, back in single ones | the driver hides a pass after an EQUAL test on a depth image a shader wrote (the material classes, 1152x648 D16) | [equality test](../../../docs/reference/rendering.md#an-equality-test-on-a-depth-image-a-shader-wrote-hides-the-next-pass-android) |
| Distant trees flicker; sunlit patches flash in shaded rooms | alpha-tested draws lose coverage in the depth prepass (RGBA8 target) and in the shadow map (no colour target) | [masked depth prepasses](../../../docs/reference/rendering.md#masked-depth-prepasses-on-older-qualcomm-drivers-android) |
| A grid over the ground, purple patches inside the building; short dashes flickering over the prologue's first cave (reported 2026-12-11) | depth-only passes get wrong depths: the half-size D32F copy, a D16 one in the prologue | [depth-only masks](../../../docs/reference/rendering.md#depth-only-material-masks-read-back-as-zero-on-adreno) |
| Decals missing | the driver refuses the pipeline of a pixel shader rewritten for one-lane subgroups | [one-lane derivatives](../../../docs/reference/shaders.md#a-pixel-shaders-derivatives-in-one-lane-subgroups-android) |
| The scenery black for one frame, once in minutes (any driver) | the light's draws were skipped while their pipeline was made in the background | [skipped light](../../../docs/reference/rendering.md#the-scenes-light-skipped-for-a-background-pipeline-one-black-frame-android) |

At Lookout Landing Qualcomm's driver runs at 34.1 fps (34.9 before the workarounds), Turnip at 52-54: recording a frame takes 29 ms of CPU time on Qualcomm's and 15 ms on Turnip, and the GPU 25 against 17 ms. The launcher therefore recommends an installed Turnip for Qualcomm drivers before 512.800. It knows an installed driver only after the game was started once with it; after that a start with the system driver as the default took Turnip by the recommendation (2026-12-28). Newer Qualcomm drivers were not compared.

## Prerendered movies

Current, 1.4.3 (2026-12-27, Adreno 840, Qualcomm's driver). Without the cut described below, two 1920x1080 movies at 30 fps ran at about 3 pictures a second: every frame held the GPU for 320-328 ms (up to 428 ms once the phone was hot) with about 41 draws, and the rest of the phone slowed down with it. Decoding took 4.8 ms a picture (24.7 ms at most). Frames before and after the movies took 3-29 ms.

The player (`main+0x2c242e4`) has its renderer make a Rouleau upscaler (`main+0x2c26a8c`: a 45 MB heap and `roulibr::nvn::MovieRenderer`). The renderer's draw (`main+0x2c26b30`) uses it when it exists, else draws the decoded planes itself (`main+0x28efd84`). [patches.py](patches.py) returns at once from `main+0x2c26a8c`, so the draw takes the second path and the teardown (`main+0x2c26ea8`) has nothing to free. The picture is then the decoded one, without the network's clean-up. It is a workaround. With the cut the movies play normally on the same phone, by eye (2026-12-27). On the AYN Thor (2026-12-28) they play at 30 fps and the right speed with 0.6-0.7 ms of GPU time a picture on Turnip 27.0.0-R4 and on Qualcomm's 512.676, and both drivers draw the same colours.

The colours are the game's own. Its draw (`main+0x28efd84`) has the BT.601 matrix built in (1.596, -0.813, -0.391, 2.018 for limited range), whatever the film's size, and never reads the decoder's `nv12-colorspace`. A second shader raises the picture to a power the game supplies before it goes to an sRGB target. The decoded film put through the same steps with 2.2 is 0.84/255 from the picture on average, and under 0.01 % of the pixels are off by more than 4 (six pictures of the opening movie, raw `shot` pictures); with BT.709 5 % of the pixels are. So dark tones are a little darker than in a video player (20 becomes 14, 40 becomes 36), as the game asks. No console was at hand to compare with.

That the networks are what takes the GPU time is read from the code and the frame times, not from a measurement of each pass.

## Android testing

- A standalone Edition `.nx` identified as `0400F2C0115B6001`. Its three build IDs matched the upstream profile. Desktop packing rewrote all three modules and its registered boot NRO.
- The shader split found 56,834 shaders. A dedicated Vulkan build of the 74 Rouleau compute shaders produced 119 SPIR-V modules, including variants. All passed Vulkan 1.3 validation.
- On the AYN Thor (Adreno 740), the test APK loaded the NRO and rendered the cave prologue on the Qualcomm system driver and Turnip 27.0.0-R3 using the on-demand shader layer. Turnip rendered the characters and the torch during the initial descent.

## Found on this game

- [A game's neural movie upscaler holds the GPU for longer than a movie frame](../../../docs/reference/movies.md#a-games-neural-movie-upscaler-holds-the-gpu-for-longer-than-a-movie-frame-android): [Prerendered movies](#prerendered-movies).
- [Movies at twice their speed with a measured game rate](../../../docs/reference/frame-rate.md#movies-at-twice-their-speed-with-a-measured-game-rate-android): [Game speed](#game-speed).
- [An equality test on a depth image a shader wrote hides the next pass](../../../docs/reference/rendering.md#an-equality-test-on-a-depth-image-a-shader-wrote-hides-the-next-pass-android): [Drivers](#drivers).
- [The scene's light skipped for a background pipeline: one black frame](../../../docs/reference/rendering.md#the-scenes-light-skipped-for-a-background-pipeline-one-black-frame-android): [Drivers](#drivers).
- [A pixel shader's derivatives in one-lane subgroups](../../../docs/reference/shaders.md#a-pixel-shaders-derivatives-in-one-lane-subgroups-android): [Drivers](#drivers).

## Open

- The neural clean-up the console gives the movies is left out: it is too slow on a phone ([Prerendered movies](#prerendered-movies)).
