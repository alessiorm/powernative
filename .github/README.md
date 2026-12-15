<p align="center"><img src="../android/images/powernative-logo.png" alt="PowerNative logo" width="160"></p>

# PowerNative

PowerNative is a fork of [Banana Native](https://git.eden-emu.dev/Wick3dPhant0m/BananaNative) / [nxnative](https://github.com/seedds/nxnative),
tuned for phones with an Imagination **PowerVR** GPU (Pixel 10 Pro XL, PowerVR DXT-48). It runs console games from your own dumps on Android
phones. Like Wine, it emulates no hardware: the game's own ARM64 code runs on the phone's
CPU, the host supplies the system services it calls and translates its graphics to Vulkan. The app and parts of the docs still say Banana Native.

> [!IMPORTANT]
> **Focus: PowerVR.** Tested and tuned only on a Pixel 10 Pro XL (16 GB, system driver 26.1). The APK installs on any
> Android phone, but on Adreno, Mali and other GPUs it is upstream Banana Native code that we have not tested; use
> upstream there. The project is paused for now: no regular updates, pull requests welcome.

## On the Pixel 10 Pro XL

| Game | FPS on the Pixel 10 Pro XL | Notes |
|---|---|---|
| Echoes of Wisdom (`01008CF01BAAC000`) | 60 | boss fights can drop (GPU bound) |
| Captain Toad (`01009BF0072D4000`) | 60 | |
| Tears of the Kingdom (`0100F2C0115B6000`) | about 28-30 (cap 30, handheld) | a GPU spike about every 9th frame |
| Donkey Kong Bananza (`040074A01BF12000`) | about 26-28 | dynamic resolution down to 40 % |
| Ocarina of Time (`0400486024DEC000`) | about 19-20 with full grass | GPU bound (about 48 ms a frame); some mesh-shader models leave holes, PowerVR has no mesh shaders |

Known limits on PowerVR: no mesh shaders in the driver (grass and some models are drawn by our own compute path or
skipped); the first starts are slow until the driver's pipeline cache fills; a phone cooler helps.

**Want to help?** Start with [PowerVR notes](../docs/powervr/README.md): what was done, what helped, what didn't, and
the open problems. Questions go in Discussions, bugs in Issues (phone, GPU, driver, game ID and version, and the log).

## What PowerNative adds

Everything below was built and measured on one Pixel 10 Pro XL. Details, numbers and what did *not* work:
[PowerVR notes](../docs/powervr/README.md).

- **Placed-memory shim for the PowerVR driver.** The system driver lacks `VK_EXT_map_memory_placed` and BC6H/BC7
  textures; the shim adds both (BC6H/BC7 decoded on the CPU on 5 threads). Without it nothing draws on PowerVR.
- **Own PowerVR shader path** (`pvr_lean`): relaxed float rules where the exact emulation made pixel shaders about 30 %
  longer, about −6 ms GPU in Ocarina.
- **Per-game tuning** in `dm/games/<title id>/game.tsv`: frame caps, handheld mode, dynamic resolution, GPU clock warm-up,
  fence overlap, flicker fixes.
- **Game-code patches** that use the game's own settings (draw distance, fog, level of detail) instead of driver tricks.
- **Grass without mesh shaders:** our own compute path draws the game's grass (`TURF_OWN`), with longer blades.
- **Fixes:** slow motion in Echoes of Wisdom, flicker in Captain Toad, HUD in Donkey Kong Bananza, missing haze in Ocarina.
- **Measuring without disturbing:** A/B/A runs from the game's own log lines and live switches in `ctl.txt`.

## Setup

> [!IMPORTANT]
> **You need the PowerVR shim.** Without it nothing draws on a PowerVR phone. It is a separate download:
> [`powervr-shim.zip`](https://github.com/alessiorm/powernative/raw/main/tools/powervr-shim/powervr-shim.zip)
> (also under [Releases](https://github.com/alessiorm/powernative/releases)), source in [`tools/powervr-shim`](../tools/powervr-shim/README.md).

1. Install the APK from [Releases](https://github.com/alessiorm/powernative/releases) and allow **All files access**.
2. Download `powervr-shim.zip` (link above), then Settings › **GPU driver** › **Install…** › **Pick a zip…**, and select it.
3. Copy your own game dump to the phone, tap **Add game**, then **Prepare** (20–45 minutes the first time, on the charger).

## About Banana Native (upstream)

PowerNative builds on [Banana Native](https://git.eden-emu.dev/moceure/BananaNative) and nxnative: the game's own ARM64
code runs on the phone, the host supplies system services and translates graphics to Vulkan. Upstream targets Adreno
phones and has the full game list, guides and help: [games](../dm/games/README.md#games) ·
[guides](../docs/guides/getting-started.md) · [troubleshooting](../docs/guides/troubleshooting.md) ·
[how it works](../docs/players/how-it-works.md).

Unofficial and experimental, not affiliated with any console maker, nxnative or Eden. No firmware, keys or game code; it
reads only a dump of a game you own. Most of the code was written with an AI coding assistant (Claude) and tested by hand.

## Licence and credits

The Android app is **GPL-3.0-or-later** as a whole; nxnative's own files keep their MIT licence. See [android/NOTICE.md](../android/NOTICE.md) and the [credits](../README.md#license-and-credits).

Use games you own. Please don't ask for games, keys or dumps.
