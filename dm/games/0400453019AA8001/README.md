# Xenoblade Chronicles X: Definitive Edition - Nintendo Switch 2 Edition (`0400453019AA8001`)

Program 1 of application `0100453019AA8000`, display version 2.0.0, SDK 20.5.14 (Ounce), Monolith's engine (Havok, Wwise), NVN2. Modules: `main`
(`cecd404955035a51747c746cfa652e10`), `sdk` (`dfb937c3d3e764f8393c5ce38dd276bf`); `subsdk0` (NintendoSDK_movie) is not loaded. Android only: the profile
was brought up on a phone, with no Mac run.

## Current status

**Playable on Android (2026-11-15), tested on its opening only.** On a REDMAGIC phone (NP05J, Snapdragon 8 Elite, Adreno 830, 16 GB, Android 16), in handheld
mode (1920x1080) from a dump folder:

- Title screen, New Game, the avatar creator, the introduction (played by the user through to a save), Continue from a fresh start (gameplay about 45 s after the
  start) and roaming in the first area.
- 60 fps on the title, in the avatar creator and in the first area on both drivers (in play too with `acquire_wait acquire`, uncapped at 900p: [Frame rate and resolution](#frame-rate-and-resolution)): Turnip Gen8 V39 (Mesa 27.0.0-devel; GPU 17-20 ms a frame) and Qualcomm's
  512.800.72 (GPU about 13 ms). A minute of scripted roaming on Turnip: no `[RED]` line beyond the ADPF session's, no crash, about 3.1 GiB of GPU memory, steady.
- The movie after New Game (3840x2160 VP9) plays to its end on the phone's hardware VP9 decoder (2026-12-09); on libvpx it froze on one picture: [A 4K VP9 movie freezes on one picture while its sound plays on](../../../docs/reference/movies.md#a-4k-vp9-movie-freezes-on-one-picture-while-its-sound-plays-on-android).
- Not tested: battles, the city, Skells, later areas, a long session, the other movies, saving from the menu by script, the add-ons' content, a
  gamepad, 12 GB phones.

## What it needs

| Setting | Where | Why |
|---|---|---|
| `mem_alias 0x1000000000`, `mem_reserve 0x1028000000` | [`game.tsv`](game.tsv) | `nninitStartup` reserves one 60 GB address region (`main+0xae54c0`) and carves its arenas from it; the first takes 8 GB + 128 KB of address space (`main+0xae37a0`). With the survey's 4.375 GB alias region the region was not made and the first arena's `memset` wrote to 0 (`CRASH sig=11 addr=0 pc=sdk+0x6d6448 lr=main+0xae38d0`, resolved). Android's 39-bit address space holds the Switch's own 64 GB alias region, so the game's layout runs unchanged, with none of the allocator cuts Xenoblade Chronicles 3 has for iOS. The game maps and frees up to 8.75 GB of the 9 GB pool at startup (its probe), then about 3 GB in the first area |
| `op_mode handheld` | `game.tsv` | docked it renders for a 3840x2160 window (3072x1728 on the title: about 40 fps there); handheld is 1920x1080 at 60 fps |
| `recommend driver.id=8 driver=18` | `game.tsv` | on Qualcomm's driver the title scene's foreground is black (below) |
| `window_row`, `fps_vmode`, the setters' gates | `game.tsv`, [`patches.py`](patches.py) | Game resolution and the 30 fps cap ([Frame rate and resolution](#frame-rate-and-resolution)) |
| device flag `0x10000` | the host, every game | the Tegra X1's order inside a GOB, kept per texture from the owning device ([Rendering](#rendering)) |

## Files and shaders

- The dump is a `.nup` whose base package is program 1 itself, with the application's two add-ons (`0100453019AA9001` `bonus_gift`, `0100453019AA9002`
  `dummy_data`). Its RomFS (101 files, 14.55 GB) holds both archives the game mounts: `sts.arh` / `sts.ard` (10.2 GB, the Switch game's data) as `rom` and
  `stso.arh` / `stso.ard` (7 MB, the Switch 2 Edition's) as `romo`, the second through `MountRom` with program index 1; `movie/` and `movie4/` (92 WebM),
  `sound/` (5 Wwise PCK).
- From the `.nup` the host decompresses the zstd files into temporary files at every start (9.7 GB for `sts.ard` alone: 20 s and 12 GB of free storage);
  from the extracted folder there is no wait. Use the folder.
- The index is `arh2` (16-byte header, then 16-byte records of hash, stored size and size; no offsets), which the splitter does not read: it scans the ARD's
  XBC1 streams as a loose file.
- 24,815 shaders: 8,613 vertex, 16,162 pixel, 4 geometry, 36 compute; 6 from `main`'s standalone SLCT, the rest from the archives. All translate to SPIR-V and
  validate (library 88.8 MB). 36 of them are the NDSR pack in `stso.ard` (30 compute network shaders and three vertex / pixel pairs).

## Rendering

- **Resolved, black 3D picture:** without the NDSR pack's shaders the upscaler's draws were skipped and only the UI reached the window.
- **Upscaler (current):** the 3D scene renders at 960x540 and the game's own network (`0e4b92bf11da4a8d`, emulated) scales it to the 1920x1080 crop of its 3840x2160 window texture, with brush-stroke streaks; reviews of the console's Switch 2 Edition report the same kind of picture in handheld mode (upscaled from as little as 360p, "blurry textures and abundant artifacts"), and no emulation error was found (its 433 warp shuffles keep their 32-lane segment; the same with `DM_VK_SHUFFLE_LDS=0`). The Upscaler setting now replaces it ([the entry](../../../docs/reference/shaders.md#an-upscaler-network-with-an-rgba8-output-written-into-part-of-its-texture-android)): SGSR 1 by default, without the streaks and at less than half the GPU clock; Native keeps the network.
- **Resolved, overexposed picture:** the sky white and the colours bleached in every daytime scene: the game reads its 1x1 brightness targets (block-linear) on the CPU to set the exposure, and the host did not copy them back ([the entry](../../../docs/reference/rendering.md#small-block-linear-render-targets-the-cpu-reads-back-android)).
- **Resolved, scrambled textures:** every texture drew as misplaced 4x4 blocks until the host kept the X1's order inside a GOB for a device made with flags
  `0x10000` (each texture takes its owning device's order: [the entry](../../../docs/reference/nvn-objects.md#the-switch-2s-order-inside-a-gob)). Open: a 512x256 BC1
  texture of `stso.ard` decodes offline in the Switch 2's order, so how the game presents those is not yet understood.
- **Open, Qualcomm's driver:** on 512.800.72 the title scene's foreground (the Skell, the rock, the three characters) is black, while the first area's characters
  and terrain look right; Turnip draws both. Not investigated: no failed pipeline and no `[RED]` line. The profile recommends an installed Turnip.
- **Open:** one `[RED] vk: guest memory … is given back under live pool memory …: that memory leaves the GPU` during the introduction, with no visible effect.

## Frame rate and resolution

- **Frame rate cap (Android):** the game's own (60 in play), 60 or 30, in Game settings and live in the in-game panel. At 30 the host holds the game's own 30 fps form
  (frame interval 2, 60 fps mode off): the 3 s walk from the save covers 24 m as at 60 (132 m to 107 m from the marker), at 30.1 fps. A plain frame limit ran the game at
  half speed (120 m after the same walk). 45 and other rates are not offered: the game steps by frames and 32 places pick 0.5 or 1.0 (60.0 or 30.0) by the mode; each would
  have to read a scale instead. Tested on Turnip only; battles, events and movies at the cap are not tested.
- **60 fps holds (`acquire_wait acquire`):** the window acquire waits for its slot itself and its sync stands for the image's own present, as the host had it before
  #642. The game waits on its acquire syncs only on the GPU, so with the deferred wait it ran a frame further ahead: without the next present's fence it flashed single black
  or bright flat frames while the camera panned (11 and 13 in two 145 s recordings), and with that fence it ran at about 58 fps with the GPU clock held at 832 MHz and about 53 at the default
  governor, worse in battles. Blocking: 60.0 fps at the default governor (frame time p50 16.64 ms) and no odd frame in two 145 s recordings of pans, as in the 11-16 build of
  the first bring-up; a play session with battles held 60 too. On Android the acquire also waits for the image's own rendering fence on the CPU: with the game's own
  upscaler network running (the NDSR headers not regenerated) the GPU takes about 67 ms a frame, and without that wait the picture flickered (406 flat pale, black or fading
  frames in 60 s of pans); with it none, at 29.5 fps ([frame-rate.md](../../../docs/reference/frame-rate.md#the-consoles-acquire-fence-costs-a-frame-in-flight-in-games-that-wait-only-on-their-acquire-syncs)).
  In the Frame rate cap's picker Default, the game's own and 60 are one choice, Default, 60 fps (`fps_own`).
- **Resolution (Android):** `window_row` writes the handheld frame size (the fourth of six {width, height} rows at main+0x189fd68: 3840x2160, 3072x1728, 2560x1440,
  1920x1080, 1536x864, 1280x720) from Game resolution, at the next start, up to the docked 3840x2160 (`window_row`'s fourth column). The 3D scene renders at half the
  frame on each axis (960x540 in the game's own handheld frame; the upscaler takes it to the frame), so `window_scene 2` names the launcher's choices by the scene: 1080p
  (frame 3840x2160), 900p (3200x1800), 720p (2560x1440) and 540p (the game's own 1920x1080), nothing smaller. The present scales the frame to the screen. With SGSR 1 as the
  Upscaler, 1080p and 900p run the first area at 60 fps on Turnip with the picture and the HUD right (GPU at 832 and about 630 MHz, against 389 MHz at 540p); a 1080p
  scene is close to Eden's Switch 1 version at 1080p. The network (Upscaler: Native) at those sizes is not measured. What the other rows are for (docked the title crops
  3072x1728) is not established.

## Phone runs

The test app was `dev.nxnative.android.x` (`-PnxApp=x -PnxLabel="Banana Native X"`), built on Windows with the simulated on-device packer
(`-PnxPackEngine=fake`); the pack was made on the PC by `scripts/pack_android.py`. With a save, the title's default entry is Continue: one A press about 30 s
after the start loads it.

## Found on this game

- [An upscaler network with an RGBA8 output, written into part of its texture (Android)](../../../docs/reference/shaders.md#an-upscaler-network-with-an-rgba8-output-written-into-part-of-its-texture-android).
- [Small block-linear render targets the CPU reads back (Android)](../../../docs/reference/rendering.md#small-block-linear-render-targets-the-cpu-reads-back-android).
- [Monolith ARH1, XBC1 and HCPS/SLCT shader containers](../../../docs/reference/shaders.md#monolith-arh1-xbc1-and-hcpsslct-shader-containers): its NDSR pack is an XBC1 member of `stso.ard`, which the split reads as it does Xenoblade Chronicles 2's.
- [The Switch 2's order inside a GOB](../../../docs/reference/nvn-objects.md#the-switch-2s-order-inside-a-gob): the game's device is made with flag `0x10000`, so its textures keep the Tegra X1's order.
- [MountRom with the program's own index](../../../docs/reference/services.md#mountrom-with-the-programs-own-index).
- [A frame limit ran a game that counts frames at half speed (Android)](../../../docs/reference/frame-rate.md#a-frame-limit-ran-a-game-that-counts-frames-at-half-speed-android).
- [The console's acquire fence costs a frame in flight in games that wait only on their acquire syncs](../../../docs/reference/frame-rate.md#the-consoles-acquire-fence-costs-a-frame-in-flight-in-games-that-wait-only-on-their-acquire-syncs): fixed for this game by `acquire_wait acquire`.
- [A 4K VP9 movie freezes on one picture while its sound plays on (Android)](../../../docs/reference/movies.md#a-4k-vp9-movie-freezes-on-one-picture-while-its-sound-plays-on-android): the movie after New Game; its movies now decode on the phone's hardware VP9 decoder.
