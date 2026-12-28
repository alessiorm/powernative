# Xenoblade Chronicles 2 - Nintendo Switch 2 Edition (`0400E95004038001`)

Program 1 of `0100E95004038000`, `v1114112`. SDK 21.4.4 built for the Switch 2 (`Ounce`), NVN2 with DLSS. Monolith's engine, the same family as [Xenoblade Chronicles 2](../0100E95004038000/README.md) (Switch 1) and [Xenoblade Chronicles 3 - Nintendo Switch 2 Edition](../040074F013262001/README.md). Modules `main`, `sdk`, `subsdk0` and `subsdk3` (the SDK's movie modules); `subsdk1` (`NintendoSDK_DLSS`) and `subsdk2` (CUDA) are not loaded.

**Status on Android (current):** experimental (`status bring-up`). Profile, shader split, `nnMain` duplicate-region cut, and arbitrary aspect ratio support verified on a Motorola Razr Ultra 2025 (Adreno 830, Turnip v27.0.0-R4-patched, ~38–42 fps at Argentum Bazaar with 22:9 Hor+ and centered 2D UI).

## What it needs

| Setting | Where | Why |
|---|---|---|
| `build` row, `modules main subsdk0 subsdk3 sdk` | [`game.tsv`](game.tsv) | [V] Identical `sdk` (`41d4de4a…`), `subsdk0` (`593524e1…`), and `subsdk3` (`07e685d1…`) builds to XC3 S2E; `subsdk1` (DLSS) and `subsdk2` (CUDA) are not loaded; `main` imports 57 `nvnDlss*` functions supplied by the host |
| 64 GB block: `mem_reserve 0x1028000000`, `mem_alias 0x1000000000`, `mem_stack 0x10000000`, `app_pool 0x240000000`, `sys_resource 0x6000000`, `core_mask 0x3f`, `mem_map_limit on` | `game.tsv`, [`patches.py`](patches.py) | [V] `main+0xbddb40` reserves 60 GB (`mov x0, #0xf00000000`); NPDM declares 96 MB system resource and `ThreadInfo cap=0x050073b7` (cores 0–5). `patches.py` skips the duplicate `bl #0xbd7bf0` in `nnMain` (`main+0x735040` → `nop`) because `nninitStartup` (`main+0x734f10`) already initializes `main+0x11cea90` |
| `place_part_mb 32`, `low_ram_addr_noplace on` | `game.tsv` | [V] Active on device (`memory pools of 32 MiB or more are placed by parts`), same Monolith NVN2 pool pattern as XC3 S2E |
| `dlss_standin 1`, `dlss_input_range 4 1` | `game.tsv` | [V] FSR 3.1 DLSS stand-in runs cleanly (`960x540 -> 1280x720`) |
| `fps_limit 60` | `game.tsv` | Host frame rate cap (60 / 45 / 40 / 30 fps) |
| `aspect` rows (`21:9`, `4:3`, `10:9`, `1:1`) | `game.tsv`, [`patches.py`](patches.py), `xc2_wide.c` | [V] Game settings › Aspect ratio / Screen shape (`DM_VK_PICTURE_ASPECT`): adapts `ml::ScnRenderCam` (Hor+ wider, Vert+ narrower) and centers `ml::LayoutRenderer`'s 2D UI viewport in the middle 16:9 ([Aspect ratio](#aspect-ratio)) |
| `recommend driver.id=8 driver=18`, `recommend any upscaler=fsr3` | `game.tsv` | [V] Tested on Turnip v27.0.0-R4-patched + FSR 3.1 |
| `status bring-up` | [`readiness.tsv`](readiness.tsv) | Experimental bring-up profile |

## Aspect ratio

Game settings › **Aspect ratio** (`game.tsv` `aspect` rows: `21:9`, `4:3`, `10:9`, `1:1`, plus the launcher's automatic **Screen shape** option matching the device display via `DM_VK_PICTURE_ASPECT=<w>:<h>`) is implemented in `dm/host/android/xc2_wide.c` using 7 observation gates (`OBS_XC2_WIDE = 49`) in [`patches.py`](patches.py) for `main` `v1114112` (`8bef68ed1eebc24bf7278040e63b83f6`):

- **3D camera:** `ml::ScnRenderCam::update` (`main+0x7b8fec` stores freshly computed `aspect = w/h` to `[x19,#0x600]`, `main+0x7b94c0` stores freshly computed `fovy_rad` to `[x19,#0x604]`, before the `tanf` calls at `0x7b95d0` / `0x7b95f4`). Wider pictures use **Hor+** (vertical FOV kept); narrower pictures use **Vert+** (horizontal reach kept via `ws_vertplus_half`).
- **2D UI layer:** `ml::LayoutRenderer`'s five `SetViewport` call sites before `bl #0x8eb180` (`main+0x924de4`, `0x924e60`, `0x924eec` using `s0, s1` and `main+0x925104`, `0x9251ec` using `s1, s2`) center 16:9 screen targets (`>= 1279×719`) in the middle 16:9 of the picture, keeping 1:1 proportions and preserving 3D-to-HUD marker alignment with the unchanged 16:9 `fw::Camera`.
- Callback regression test: `dm/host/tests/t_xc2_wide.c` (7 shape cases covering opt-in, build check, `21:9`, `42:19`, `4:3`, `1:1`).

## Files

- `base/romfs`: `bf2.ard` (14.06 GiB), `bf2.arh`, `dlcver.bin`, `dummy.bin`, `sound/`, `stream/`.
- Add-ons: `0100e95004039001` (`aoc1.ard` / `aoc1.arh`, Torna), `0100e95004039002`–`004` (loose DLC assets), `0100e95004039005`, `006`, `063` (`key.bin`, `stream/`).
- Shader split (`shader_map.tsv`, `shader_facts.tsv`, `shader_pairs.tsv`, `pso_pairs.tsv`, `shader_files.tsv`): 22,561 shaders (compute 33, geometry 3, pixel 16,330, vertex 6,195; sources: 22,555 RomFS/add-on, 6 `main`), 33 compute answers, 16,955 variation pairs.
- `window_table` candidate at `main+0xc346b4` (`2560x1440,3840x2160,3072x1728,2560x1440,1920x1080,1536x864,1280x720`, same 7-entry shape as XC3 S2E; not yet enabled until verified on device).

## Open

- Daytime Argentum Bazaar shows a sharp bright rectangle that fades at dusk (`17:43`–`18:18`) and disappears at night (`19:44`). Verified independent of `xc2_wide.c` (`16:9` vs `22:9`), `DM_VK_DLSS` (FSR 3.1 vs bilinear), Turnip vs Qualcomm, `DM_VK_NDSR=4` vs `1`, compute (`stage 5`), and geometry (`stage 2`); exact fragment shader key bisect remains.
- Verify `languages` fallback, `xfb_gs` / `tiled_wb_target`, `readiness.tsv` caps (`library_caps.py`), `window_table` (`main+0xc346b4`), cutscenes, and Torna (`aoc1.ard`).
- Note: `DM_ROMFS_PROGRAM_0 is unset` appears once at boot (harmless `fs::MountRom(chk, program index 0)` check).
