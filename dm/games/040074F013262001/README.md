# Xenoblade Chronicles 3 - Nintendo Switch 2 Edition (`040074F013262001`)

Program 1 of `010074F013262000`, update v786432 (3.0.0). SDK 21.4.4 built for the Switch 2 (`Ounce`), NVN2 with DLSS. Monolith's engine, the same family as [Xenoblade Chronicles 3](../010074F013262000/README.md) (Switch 1) and [Xenoblade Chronicles X: Definitive Edition](../0100453019AA8000/README.md). Modules `main`, `sdk`, `subsdk0` and `subsdk3` (the SDK's movie modules); `subsdk1` (`NintendoSDK_DLSS`) and `subsdk2` (CUDA) are not loaded.

**Status on Android (current):** experimental (`status bring-up`). Played on an Adreno 830 tablet (16 GB) with Turnip: the intro cutscene, a New Game up to player control, fast travel around the world with an endgame save and battles; Future Redeemed (the add-on story) starts and plays (a short test). No full play-through. Tags: **[V]** read from the game files or measured on a phone, **[I]** inferred.

## What it needs

| Setting | Where | Why |
|---|---|---|
| `build` row, `modules main subsdk0 subsdk3 sdk` | [`game.tsv`](game.tsv) | [V] build IDs of the update's ExeFS (identical to program 1's). main, sdk, subsdk0 and subsdk3 import nothing that only subsdk1 or subsdk2 defines, and no module imports from either; main reaches the `nvnDlss*` functions by name through `nvnBootstrapLoader`, and the host names all 57 that main holds |
| 64 GB block: `mem_reserve 0x1028000000`, `mem_alias 0x1000000000`, `mem_stack 0x10000000`, `app_pool 0x240000000`, `sys_resource 0x6000000` | `game.tsv` | [V] code, [I] fit: Monolith's 60 GB address region is kept in this build ([Memory](#memory)); the Switch 2's 9 GB pool; 96 MB of system resource in the NPDM |
| `place_part_mb 32` | `game.tsv` | [V] on a 16 GB phone: the game keeps mesh and texture data in its shader-code pools (133 pools, 1.6 GiB, up to 920 MiB each), which were placed whole at their first data use. Placed by 16 MiB parts from 32 MiB: 0.9 GiB less placed memory, MemAvailable +1.17 GB at the title and +0.59 GB in the first battle, no new error line; each part placement took 6-17 ms on the asking thread |
| `low_ram_addr_noplace on` | `game.tsv` | [V] on a 12 GB handheld (Adreno 740): the game asks for the address of its texture heaps (pools of up to 1 GiB, placed by parts), which placed each of them whole: about 3 GiB of placed memory the system cannot swap, and the low-memory killer ended the game about 100 s after Play. With the key, on a device of 12 GB or less, those pools stay placed by parts for that ask; their buffers and textures place the parts they touch. The game then ran 8-12 min per Resolution row there without a kill (earlier test builds, before the pool was matched by its exact range; to be checked again) [I]. Forced on a 16 GB tablet (`DM_VK_ADDR_NOPLACE=1`) placed memory fell by 3.3 GiB. On such a device the save thumbnail's texture (`tiled_wb_target`) can lie in a pool left unplaced by this rule, so its write-back can find no placed storage and a new save slot can show a black thumbnail [I, not checked]; placing that texture's storage when it is made is not part of this profile |
| `xfb_gs on` | `game.tsv` | [V] on a phone: the game's GPU particles (the send-off of a soldier's husk: red motes on the husk, a slow blue rise after the flute) are written by geometry shaders (`3bbe5e30a4eb784a`, `0e549a017dc7dac4`: eleven outputs in a 172-byte record) into transform feedback buffers that later draws read back with `nvnCommandBufferDrawTransformFeedback`. Without a geometry capture those draws were skipped and the particles never showed. The capture with the copy-back bounded by the GPU byte count ran on a 12 GB handheld (Adreno 740) in a test build with its header: of 1,691 captures, 1,673 byte-count draws, none drawn as nothing or refused [V]. The game's particle shaders also need the translator's vector stores from RZ to capture defined values. Its shader header is generated (`dm/gfx/vk_android/xfb/spv.py`); without it the key has no effect. The first effect after a shader rebuild can miss once while its capture pipeline is made ([rendering.md](../../../docs/reference/rendering.md#transform-feedback-captured-from-geometry-shaders-android)) |
| `dlss_standin 1` | `game.tsv` | [V] main uses NVN2 DLSS; it runs on vka's stand-in (`vka_dlss.c`): the launcher's Upscaler row (FSR 3.1, the recommended one, or GSR 2, FSR 1, bilinear) |
| `dlss_input_range 4 1` | `game.tsv` | [V] the game evaluates DLSS only while its colour input lies inside the range `nvnDlssNetworkBuilderGetOptimalSettings` gave (`main+0xfbec70`). With one size (the optimal one) the game never evaluated and the 3D world stayed black; the range output/4 to output holds its render at every dynamic-resolution level ([dm/games/README.md](../README.md) `dlss_input_range`) |
| FSR 3.1 depth (no row) | `vka_fsr3.c` | [V] main: the game's DLSS op takes flags 0x3 (depth not inverted: forward Z), while FSR 3.1's passes are built for reversed Z. FSR 3.1 takes the convention from each call's flags and flips the depth (1 - z) before its passes (`DM_VK_FSR3_DEPTH`). Without the flip shader's generated header (`fsr/fsr3_zflip_spv.py`) FSR 3.1 is not used for this game and the stand-in's fallback upscales. This per-call form ran on two phones in test builds with the generated header (`FSR 3.1: depth flipped to reversed Z (1 - z)` in the log, no lost device); whether the flip changes the picture is not settled [I]. Only FSR 3.1 reads it (GSR 2 does not) |
| NDSR stand-ins (no row) | `vka_draw.c` | [V] the game's NDSR network writes an R8G8B8A8_UNORM output, a crop of its 3840x2160 window texture (the rectangles in its push constants). The stand-ins (SGSR 1, FSR 1, the stretch) take that output and the rectangles only with NDSR shader headers of interface 2 (`dm/gfx/vk_android/ndsr_spv.py`); test builds with them drew the full frame on a 12 GB handheld (Adreno 740). With headers of interface 1 the stand-ins work on whole textures, so the picture would show the zoom of its top-left corner again unless the Upscaler is the game's own network [I, read from the source, not run] |
| `tiled_wb_target 320x180 0x25 0x4` | `game.tsv` | [V] on a phone: the game reads a save's thumbnail with the CPU from a 320x180 render target it draws as the menu opens (format 0x25, texture flags 0x4, untracked, in a pool the CPU can read). Without a write-back the CPU read zeros and a new save slot showed a black thumbnail; with the key that one texture is written back (`twb target: first write-back`), at no measurable cost. `DM_VK_TILED_WB_TARGET=0` turns it off |
| `window_table` (Resolution rows) | `game.tsv` | [V] the game picks its window crop from a table in main and sizes its DLSS output by a fixed docked ratio; the row writes the crop for the launcher's Resolution, Upscaling quality and Graphics quality ([Resolution](#resolution)) |
| `aspect` rows (`21:9`, `4:3`, `10:9`, `1:1`) | `game.tsv`, `patches.py`, `xc3_wide.c` | [V] Game settings > Aspect ratio / Screen shape (`DM_VK_PICTURE_ASPECT`): adapts 3D cameras (Hor+ wider, Vert+ narrower) and centers the 2D UI viewport in the middle 16:9 ([Aspect ratio](#aspect-ratio)) |
| `fps_limit 60` | `game.tsv` | the launcher's frame rate cap ([Frame rate](#frame-rate)) |
| `recommend driver.id=8 driver=18` | `game.tsv` | [V] Turnip over the phone's own Qualcomm driver ([Recommended settings](#recommended-settings)) |
| `recommend any upscaler=fsr3` | `game.tsv` | FSR 3.1 as the Upscaler on every phone: the play tests ran with it ([Recommended settings](#recommended-settings)) |
| `languages` | `game.tsv` | [V] the nine languages the game ships; en-US reaches it as en-GB ([Open](#open)) |
| `status bring-up` | [`readiness.tsv`](readiness.tsv) | experimental: played on one tablet |

`name` (the NACP title is "Xenoblade Chronicles 3"; the suffix follows Kirby's Switch 2 Edition profile), `pad_layout`, `zip_store`, `romfs_marker` and `shader_groups` follow the Switch 1 profile [I].

## Resolution

The launcher shows three rows, as for a `render_cfg` game, in Game settings and in the in-game panel: Resolution, Upscaling quality and Graphics quality, from the `window_table` row in [`game.tsv`](game.tsv) ([dm/games/README.md](../README.md) `window_table`). Start-only: an in-game pick applies at the next start (the restart line says so).

- **The game's chain** [V, main d93b70bc, probes on one phone]: the window crop comes from a table of 7 sizes in main (`+0x14eab3c`): console Boost + scale 1 entry 2 (3072x1728), handheld entry 4 (1920x1080). The DLSS output (temporal, T) is `ceil(crop x num / den)` with the docked ratio index: 7 = 6/12 docked, 3 = 8/12 handheld; the render is crop / 3 down to crop / 4 by DRS level, from the game's render factor 1/3.
- **Resolution = T** (`res=720,864,1080,1440,1800`, plus the display-matched T, half the display's 16:9 size, where it is exact: 954 on a 3392x1908 display). **Upscaling quality** is the render in percent of T: Native 100, Quality 75, Balanced 67, Performance 50, Ultra performance 40. Only the choices valid for T are offered. A choice takes the game's own docked index row (`q7` Balanced 6/12, `q3` Performance 8/12, `q0` Ultra performance 10/12; `docked_sr.h`, `DM_DOCKED_SR_IDX`): the crop T / ratio is whole with even sides and at most 3840x2160, the game's ceil gives T back, the NDSR dispatch rule holds, every DRS level stays in the DLSS range, the render (crop / 3) is above 640x360. Native, Quality and 1080p Balanced instead replace the game's render factor (`r100`, `r75`, `r67`; `DM_DOCKED_RENDER_PCT`, `docked_sr.h` `dsr_factor_pick`) at the index's own crop, so that the render at DRS level 0 is that percent of T under every rounding. On a 3392x1908 display [V unit tests; the rows were played on one tablet with FSR 3.1]:

| T | Native | Quality | Balanced | Performance | Ultra performance |
|---|---|---|---|---|---|
| 720p | idx 7, crop 2560x1440, factor | idx 7, 2560x1440, factor | idx 7, 2560x1440 | - | - |
| 864p | idx 7, 3072x1728, factor | idx 7, 3072x1728, factor | idx 7, 3072x1728 (= Original) | idx 3, 2304x1296 | - |
| 954p | idx 7, 3392x1908, factor | idx 7, 3392x1908, factor | idx 7, 3392x1908 (display) | - (2544x1431: an odd side) | - |
| 1080p | idx 3, 2880x1620, factor | idx 3, 2880x1620, factor | idx 3, 2880x1620, factor (render 1280x720) | idx 3, 2880x1620 | idx 0, 2304x1296 |
| 1440p | - | - | - | idx 3, 3840x2160 (heavy) | idx 0, 3072x1728 |
| 1800p | - | - | - | - | idx 0, 3840x2160 (heavy) |

- **Native and Quality** are offered only with FSR 3.1 as the Upscaler: they give FSR 3.1 more input pixels against its shimmer at thin moving edges, and were tested only with it. Every row is offered on every device, whatever its RAM.
- **Original** = the game's own sizes, nothing written (console 864p at the 3072x1728 crop).
- **Graphics quality**: Quality = console + Boost (the default), Performance = handheld + Normal at the handheld family's own ratio (8/12: crop = 1.5 x T; Upscaling quality fixed). The loader writes the crop into the started family's entry only.
- **Default**: a new install (no Resolution and no Upscaling quality stored for the game) starts at 1080p, Performance, Quality graphics. A stored choice is kept.
- The launcher sends `DM_WINDOW_SIZE`, `DM_GFX_QUALITY`, `DM_OPMODE` and, docked, `DM_DOCKED_SR_IDX` (plus `DM_DOCKED_RENDER_PCT` for a factor row), and `DM_WINDOW_DISPLAY`. An older stored Game resolution value is reset once to Original / Balanced / Quality. `DM_WINDOW_TABLE=0` gives the game's own sizes.
- The docked index sites and the render factor words (`docked_sr.h` `DSR_ROWS`) are specific to main d93b70bc; each word is checked before any write.

## Aspect ratio

Game settings › **Aspect ratio** (`game.tsv` `aspect` rows: `21:9`, `4:3`, `10:9`, `1:1`, plus the launcher's automatic **Screen shape** option matching the device display via `DM_VK_PICTURE_ASPECT=<w>:<h>`) is implemented in `dm/host/android/xc3_wide.c` using 17 observation gates (`OBS_XC3_WIDE = 48`) in [`patches.py`](patches.py) for `main` v786432 (`d93b70bcb9347c11c815f29b6f18bda0`):

- **3D cameras:** `ml::ScnRenderCam::update` (`main+0xfccfb4`, after computing `aspect = w/h` into `s4` and `fovy_rad` into `s6` before the dirty check and projection/frustum/shader-uniform build), secondary render camera snapshot (`main+0xfdaf18`), and `ml::ScnObjCam` (`main+0x127a780` / `0x127a7a8`). Wider pictures use **Hor+** (vertical FOV kept); narrower pictures use **Vert+** (horizontal reach kept via `ws_vertplus_half`).
- **2D UI layer:** `ml::LayoutRenderer`'s five `SetViewport` call sites (`main+0x1174f40`, `0x1174fb0`, `0x117502c`, `0x117523c`, `0x1175468`) plus its target-bind wrappers (`main+0x1175060..0x1175100`, `main+0x1175b60` → `SetViewport` `main+0xfbbabc`) center the 1920×1080 2D UI viewport and scissor in the middle 16:9 of the screen target (keeping 1:1 proportions and preserving 3D-to-HUD marker alignment with the unchanged 16:9 `fw::Camera`).
- **Resolved in callback tests:** Layout and target binds now round the origin from the same unrounded margin. Centering an already rounded extent shifted binds by one pixel at 21:9 (2304×1296), 1:1 (2880×1620) and 19.5:9 (1920×1080). Visual impact on device remains unverified.
- Phone-checked on `NX809J` (`2688×1216`, Turnip v27.0.0-R4-patched) at `22:10` (Hor+, title screen, main menu, and Everblight Plain in-game at ~60 fps) and `4:3` (Vert+, `40.00° → 51.77°`).

## Frame rate

`fps_limit 60` in [`game.tsv`](game.tsv) gives the game the host's frame limiter (`hle_fpslock.c` `fps_limit_wait`, a wait before each present): the launcher's Game settings and in-game panel offer a frame limit of 60 / 45 / 40 / 30 fps, and the limit can be changed while playing.

- **A start with the default runs a 60 fps limiter.** Before these rows the game had no limiter at all. In console mode the game measured below 60 (about 52-54 fps in battle), so the 60 limit changes little there [I].
- **Game speed at a limit of 30 without the frame-time steps, measured** [V, one phone]: with the host limiter alone the in-game clock ran at 0.66-0.69 of real time at 30 (0.955 at 33, about 1.0 at 40 and 45). The game's 30 Hz tick countdown (main d93b70bc `+0x143d540`) refills without catching up and resets when a frame's dt is at least 32.83 ms, so a dt alternating around 32.8 ms loses ticks; a simulation of the countdown over the measured dt gives 0.63 (33: 0.95, 60: 0.98).
- **Frame-time steps** ([`patches.py`](patches.py) `MATCH_STUBS`, found by function fingerprints, each word checked; every function matched once in main d93b70bc): the game runs at frame rate mode 60 and steps some work by fixed amounts, so below 60 fps that work ran slower than real time. Three corrections, each whole or left out:
  - **tick countdown** (two functions): a long frame keeps its debt, the frame time clamp is 1/15 s instead of 1/30, and a debt above one period refills once, floored at 0.5 ms. At most one tick a frame.
  - **frame step** (on tick frames): its nominal step (+0x8c, and +0x90 with the scale) is the measured frame time, clamped to [1/60, 1/15] s, instead of 1/mode. Effects that read it (the title's fire) follow real time.
  - **environment player** (on tick frames): its step is rate x min(dt, 1/30) x 30 instead of rate x 30/mode (the grass, wind and clouds). The rate is kept; below 30 fps the game's own 1/30 clamp stays.
- **Measured** [V, one phone, on test builds that wrote at load time the same words as the rewriter writes; the rows at the game's own 30 fps interval used a test build's switch to it, which this profile does not have]. The tick countdown words alone (3 words) against none:

  | Where | Rate | Without | With |
  |---|---|---|---|
  | field clock / menu tabs, host limit 31 | 31 fps | 0.72 / 0.71 | 1.02 / 1.03 |
  | field clock / menu tabs, host limit 30 | 30 fps | 0.69 / 0.63 | 1.03 / 1.01 |
  | field clock, 2560x1440 uncapped | 30-42 fps | 0.84 | 1.01 |
  | field clock, limit 60 | 40 fps | 0.95 | 1.00 |
  | field clock, the game's own 30 fps interval | 30 fps | 1.01 | 1.00 |

  All twelve words against the tick countdown words alone:

  | Where | Rate | Without | With |
  |---|---|---|---|
  | title fire / grass, the game's own 30 fps interval | 30 fps | 0.50 / 0.49-0.51 | 1.00 / 0.98-1.02 |
  | title fire and grass, host limit 45 | 45 fps | 0.75 | 1.00-1.02 |
  | title fire and grass, host limit 40 | 40 fps | 0.67 | 0.98-1.01 |
  | title fire and grass, 2560x1440 uncapped | 46 fps | 0.75 | 1.01-1.03 |
  | title fire and grass, limit 60 | 56 fps | 0.93-0.97 | 0.98-1.00 |
  | field clock / menu tabs, the game's own 30 fps interval | 30 fps | 1.00 / 1.03 | 1.01 / 1.01 |
  | field clock / menu tabs, host limit 45 | 38-43 fps | 1.00 / 1.02 | 1.03 / 1.03 |

  No crash and no new red line in 25 launches. A player's test with all twelve words at 30 fps: menu animations and Chain Attack at normal speed.
- **Measured on a second phone** [V, Adreno 740, a build of 2026-12-09 whose pack had the twelve words from the rewriter]: with Turnip, the title's fire and grass at 0.99-1.01 at host limits 30 and 40 and at 41 fps with limit 60; the field clock at 1.01 at host limit 30 and 1.00 at 34 fps with limit 60, the menu tabs equal at both. Below 30 fps, one run on the phone's own driver: the field clock at 0.98 at about 16 fps, the title's fire at 0.95 at 14 fps; the grass could not be read.
- **Not measured:** battle cadence (auto-attacks, arts recharge) against the game without the steps. Battle UI fades follow real time with the frame step [I, from one 24 fps strip].
- **Native frame targets** (`fps_required`): the two step corrections are needed for any native frame target of this game; when either is not found the rewriter marks the main `NATIVE_FPS_BLOCKED` and the host keeps the game's own limits. The tick countdown keeps its time at the game's own 30 fps interval, so it is not required there. This is a guard for later: the rewriter finds no frame interval or target in this main (`monolith_fps.py` does not match it), so every limit is the host's limiter and the flag has no effect today.

## Recommended settings

Measured on one phone only: an Adreno 830 tablet (SM8750) with its own Qualcomm driver and Turnip Gen8 V39, the game at its first battle in console mode, 60 s windows, the DLSS stand-in (GSR 2 or FSR 3.1) and the NDSR stretch.

| Driver | Battle fps | Picture |
|---|---|---|
| The phone's own Qualcomm driver | 22.6 | [V] a black square at the top-left of the picture, holes in the ground (flat grey or blue where terrain should be), flickering textures, shadows and objects. The same with GSR 2 or FSR 3.1 and with pools placed by parts of 32 or 1024 MiB; another form with `DM_VK_CLASSIC_RP=1`. No log line explains them (no lost device, no fallback); a render pass or tiling behaviour of the driver [I] |
| Turnip Gen8 V39 | 54.3 (FSR 3.1: 52.2) | [V] none of them seen |

[V] On the Qualcomm driver the encoder's time goes to the driver's render pass begins (13.45 ms a frame) and command buffer resets; on Turnip the commit and drain take 0.1-0.2 ms a frame against 22 ms.

So `game.tsv` recommends Turnip on a phone whose own driver is Qualcomm's (`recommend driver.id=8 driver=18`): the launcher picks an installed driver that reports Turnip's ID 18, and nothing changes on a phone without one. Not checked: other Adreno generations, other Qualcomm driver versions and other Turnip builds. A player's own driver choice stays.

`game.tsv` also recommends FSR 3.1 as the Upscaler on every phone (`recommend any upscaler=fsr3`), in place of the stand-in's default GSR 2: the play tests in this note ran with FSR 3.1. At the first battle above it costs about 2 fps on Turnip (52.2 against 54.3 with GSR 2) [V], and it runs on the Qualcomm driver too (the table above) [V]. No difference in the picture between the two was measured at that battle: the same faults on the Qualcomm driver, none on Turnip. A player's own Upscaler choice stays.

## Files

- Program 1's own RomFS holds only `dummy.bin`; the game's data is in its add-ons `010074F013263001`, `…3002`, `…3003`, `…3004` and `…3009` (`bf3.ard`, with `dlc01/`…`dlc04/`). Add-ons 3001–3004 hold the Switch 1 build's DLC data (3004's `bf3_dlc04.ard` is the Switch 1 Future Redeemed). This build reads Future Redeemed from add-on 3009 (`aoc9:/dlc%02d/bf3_dlc%02d.ard`, i.e. `dlc04/bf3_dlc04.ard`, an NVN2 rebuild) [V main's strings]; it has no code of its own (no module outside the ExeFS). Every add-on is part of the game: none is left out. `pack_dump.split_addons` takes them all for a program 1 ([V] code read).
- A dump for the packer is a folder (`updates/786432/{exefs,romfs}`, `dlc/<add-on>/<version>/romfs`); the `.nup` itself has no RomFS in its base or update (`pack_dump.py` refuses it).
- 48,643 shaders in the map (`shader_split.py` over main and all five add-ons, in the order 3001, 3002, 3003, 3004, 3009; `shader_files.tsv` lists the 9 archives that hold shaders): 209 from main, 27,451 from 3009's `bf3.ard`, 7,912 from 3009's `dlc01/`…`dlc04/` (7,333 of them Future Redeemed's), 13,071 from 3001–3004. Each shader is counted at the first archive that holds it.
- 13,552 of them are in the Switch 1 format (control section version `0x01`; the rest are NVN2's `0xc9`): all of 3001–3004's and 481 in 3009's `bf3.ard` (`chr/` models and six `monolib/shader/*.wimdo`). 5,594 of them are in the [Switch 1 profile's](../010074F013262000/README.md) map. [I] This build most likely never draws with them; they are in the map because the split takes every add-on of a program 1.
- The 28 shaders of `bf3.ard`'s `/monolib/shader/ndsr.pck` (NDSR, 20 compute, 5 pixel, 3 vertex) are in the map.
- Left out: six of main's shader control sections (`main+0x14eb348`, `+0x14eb418`, `+0x14eb4e8`, `+0x14eb5b8`, `+0x14eb688`, `+0x14eb758`): the split finds no code area for them (no data record points at one, and the code builds the address of none beside them). [I] Should the game draw with one, the host logs it as missing at the first start.
- `geo_pairs.tsv` is not committed; `shader_map.tsv.conflicts.tsv`, `bf_want.tsv` and `pso_manifest.tsv` are empty (`pso_pairs.tsv`: no covers).

## Memory

- [V] `nninitStartup` (`main+0xf9f730`) → `main+0x13110` → `main+0x1485270` → `main+0x148b0c0`: `mov x0, #0xf00000000` (60 GB), into `main+0x1432e50` → `main+0x1432f00`, which passes the size unchanged to `main+0x1435d20` → `nn::os::AllocateAddressRegion` (`main+0x1435d40`). The same function then initializes the first arena at `main+0x14344a0`: a 4 GB + 128 KB bump (`0x1ffffffff`, `movk #2, lsl #16`), subtraction `-(4 GB + 128 KB)` and stored capacity `0x100020000`. This is the code the Switch 1 and Xenoblade Chronicles X profiles cut for the iPhone; here it is unchanged (the register form is Xenoblade Chronicles X's, with pointer authentication; that profile's function match does not match this build).
- [V] main's only other address region is 64 MB (`main+0x14365f4`). subsdk0 and subsdk3 initialize `StandardAllocator`s only over buffers they are given, and no module calls `SetHeapSize`.
- [I] The 64 GB alias region holds the 60 GB region after the SDK's node area (1 GB alignment), the 64 MB region, and leaves about 2.9 GB. Unpatched, the Switch 1 game ran with a 64 GB alias region on a Mac ([its note](../010074F013262000/README.md)). Address space only on Android; not measured.
- Not taken: the Switch 1 cuts (a 4 GB outer region, a 512 MB first arena), sized for an iPhone and the Switch 1's pool. Their six sites in this build, should a phone need them: `0x148b0c0`, `0x14344b0`, `0x14344bc`, `0x14344fc`, `0x1434504`, `0x1434514`.

## Frame generation

`fg_mv on`, `fg_ui_src ndsr` and `fg_ui_alpha 1` in [`game.tsv`](game.tsv) let the launcher's Frame generation choice Native FG run the motion-vector engine on this game ([docs/reference/frame-generation.md](../../../docs/reference/frame-generation.md), the [guide's section 10](../../../docs/guides/native-frame-generation-new-game.md)).

- **Depth and motion vectors:** the DLSS op's flags are `0x3` (forward Z) and its motion vectors RGBA16F; the engine takes both with no row and logs `fg mv: depth check (forward, flipped)` once.
- **The UI:** the game draws its HUD into the window image after the NDSR upscaler. The picture without UI is the window rectangle the SGSR stand-in (`DM_VK_NDSR=4`, the default) has just written, the UI layer its difference from the presented crop, and the layer's alpha the HUD's coverage in the window's alpha.
- **Build:** the UI route needs the engine's own generated headers (`fgmv/spv.py`, `fgui/spv.py`); without them it is off. The Android build generates the NDSR headers it uses (interface 3).

## Open

- Whether main draws with any Switch 1-format shader or one of the six left-out control sections ([Files](#files)): no missing-shader line seen in the runs so far [I: not every area visited].
- [A language the game does not ship](../../../docs/reference/services.md#a-language-the-game-does-not-ship-android-phone-set-to-thai): the first start on a phone (launcher language en-US) crashed at `pc=main+0x114da34` (`x0=0`, `addr=0x50`) right after `menu/font/bf3_us.wisty` was not found in any add-on. The game has no American English: its NACP lists British English (flag 0x70de: ja en-GB fr de it es ko zh-Hant zh-Hans), and no `.arh` has a `/us/` folder or a `_us.` file. Given en-US, the menu resource loader skips the missing font style and its next resource reads it as null (by disassembly and the log). The profile lists the nine languages the game ships (`languages` in `game.tsv`), so en-US reaches it as en-GB, as on a console; with it the game starts with no `DM_LANG` set.
- main imports `nn::err::ShowUnacceptableAddOnContentForUpgradeVersionError`, which the host does not hook; watch for a call.
