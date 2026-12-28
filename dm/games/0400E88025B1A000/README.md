# Star Fox (`0400E88025B1A000`)

A Switch 2 game: update v131072, SDK 21.4.4 built for the Switch 2 (`Ounce`), NVN2 with DLSS. A custom engine (its own prefixes: `vfs`, `vrender`, `vjob`, `vscript`, `vspirv`, `veffects`, `vphysics`; project name `eclipse`), with Wwise 2024.1 for audio, Bullet physics and NPLN for online play. Modules `main`, `sdk`, `subsdk0` (the SDK's movie module), `subsdk3` (`nn::camera`); `subsdk1` (the C library) and `subsdk2` (`NintendoSDK_DLSS`) are shipped but `main` imports nothing from them.

**Status on Android (current):** playable by the project's rule (listed as supported, no bring-up warning): it boots and reaches its first scenes on both the system driver and Turnip, and a player played it from start to finish with no complaints reported (user, 2026-11-15; phone and driver not recorded). Upstream plays on Mac (M4 Pro / M5 Max): title, prologue cinematic, and tutorial flight.

**Android prewarm (v131072, 2026-12-24, open).** Turnip captures supplied 29 additional [draw recipes](vk_prewarm.tsv). The frame-path log recorded a link of at least 16 ms for each pair. Each pair matched only one state in its capture. Startup and gameplay impact remain unmeasured.

## What it needs

| Setting | Where | Why |
|---|---|---|
| `mem_alias 0x400000000`, `mem_reserve 0x550000000`, `mem_stack 0x10000000`, `app_pool 0x240000000` | [`game.tsv`](game.tsv) | the Switch 2's 9 GB. The alias region mapped up to +8.26 GB of its 16 GB, 6.78 GB at most at once, through the tutorial's start; 8.5 GB resident, 4 GB of it allocated on the GPU |
| `dlss_standin 1` | `game.tsv` | Android: NVN2 DLSS runs on vka's stand-in upscaler (`vka_dlss.c`, Snapdragon GSR2 3-pass by default) |
| `sys_resource 0x1000000` | `game.tsv` | the NPDM declares 16 MB, so virtual address memory is on; `main` never sets a heap |
| `modules main subsdk0 subsdk3 sdk` | `game.tsv` | `main` imports 17 movie functions from `subsdk0` and 19 `nn::camera` functions from `subsdk3`, nothing from `subsdk1` or `subsdk2` |
| `romfs_marker data.zip` | `game.tsv` | the RomFS has two files, and this is the game |
| `zip_store .zip` | `game.tsv` | the archive's members are LZ4-compressed already |
| `shader_groups /data.zip=shader` | `game.tsv` | every shader is a member of the archive |

There is no game-specific patch, and only v131072's build row. Base v0 (main build ID `898024ffa42c059518eb38196f1ee0f635ecdf89`) was run in upstream nxnative on the Mac (PR #3162): its startup needed the streamplay HID feature getter (see below). It has not been run on Android.

## Files

- A NUP container of 30 GB: a base package (v0) and an update package (v131072), each with its own ExeFS and RomFS. Neither package carries a NACP or an icon, so the name comes from the profile, the display version is the placeholder `v131072`, and the app has no icon.
- The RomFS is two files: `data.zip` (14.5 GB) and `veclipse_build.cvar` (a JSON line: `system.is_shipping_build: true`). `main` opens `rom:/data.zip` through its own virtual file system (`vfs.zip.c`): LZ4-chained zip members behind a VZIP preamble. Its 114,154 members are named by a 16-digit hash with no folders or extensions; 92,069 are chained, 22,085 (the Wwise `RIFF` sound files and `BKHD` banks) stored plain.
- `main` is 192 MB of code with 1,036 imports, of which the host and the other modules supply all but two (gRPC thread-local initialisers, `_ZTH…`). No shader is in any code module.

## Shaders

2,856 in [`shader_map.tsv`](shader_map.tsv): 1,483 vertex, 1,305 pixel, 68 compute; 2,828 one per archive member, no task or mesh shaders, and the rest from the two NDSR upscaler networks embedded in `VIPR` containers. All of them translate. Each member is the engine's shader binary (`_vrender_shader_binary_t`), read as a single-stage program and paired at draw time (`separable_pairs`: 1,480 cover pairs).

## Memory Footprint & Phone RAM Constraints

Upstream measured 8.5 GB resident memory, 4 GB of which was allocated on the GPU. On Android:
- Phones with 12 GB or 16 GB of physical RAM are strongly recommended.
- `mem_map_limit` is enabled by default in the host to prevent unconstrained physical mappings beyond the application pool.
- **Current, 1.2.0 on a 12 GB AYN Thor (Adreno 740, Turnip v27.0.0-R3).** Android ended the default run during the prologue at 6.3 GiB RSS. With RAM saver Strong, the flight tutorial responded to steering. See [The Picture](#the-picture) for actual scene sizes and performance. Sustained play remains untested.

## The Picture

- Docked NDSR (current, 2026-12-21, AYN Thor, RT off). Network `ddc729bcdb4c8df9` takes RGBA16F on the title and RGBA8 in the opening, both to RGBA8. Linear SGSR 1 preserved the picture. Squaring darkened the title. At 1536×864 to 3072×1728 the Turnip 27.0 R3 title rose from 17 FPS (about 51 ms in the network) to 56 FPS. The Qualcomm system driver went from 4.2 FPS with horizontal artifacts to 55.7 FPS. The opening cinematic still runs well below the title rate. The Turnip opening measured 13.7–19.8 FPS over three five-second windows. Sustained mission performance remains open.
- Current (2026-12-21, same device): `DM_DISPLAY_RES=auto` now answers the tier of the phone's screen, 1080p here, so the game renders 768x432 instead of 1536x864. The opening ran at 17–28 FPS on the system driver and 18–29 FPS on Turnip 27.0 R3 (one Turnip run of two was ended by Android's low-memory killer at 88 s, footprint 5.2 GB; the other played through at 4.8 GB). A per-draw GPU profile at 2160p put a quarter of the GPU time in depth-only shadow draws (vertex shaders `b36952139cb34eec`, `36a74372d8ba334f`, about a million vertices a frame) and most of the rest in the 1536x864 scene pass (pixel shaders `8f94a8535235ff32`, `fd9a65922ccccac6`, `cc2de495b90ddf70`); none dominates, so the opening stays below 30 FPS (open). Flattening those pixel shaders' single-store branches into selects did not lower their cost.
- Resolved (2026-12-21, same device): the opening's crash in `vulkan.adreno.so+0x1fd56c` (`vkEndCommandBuffer`), with any network, was the driver's push descriptor path freeing memory it still uses; the draws now bind sets on that driver ([Found on this game](#found-on-this-game)).

**Measured on Android, 1.2.0 (2026-12-19).** On a 12 GB AYN Thor with Turnip v27.0.0-R3, RAM saver Strong and the launcher's `nodynres` choice, the docked display tier affected the DLSS input. The game loads four width and height pairs at `main+0xb4485dc` through `main+0xb448608` (1280x720, 1920x1080, 2560x1440 and 3840x2160). It applies a component-wise minimum at `main+0xb4488c4` after the display query. WindowInitialize still allocated 3840x2160 buffers at all four tiers. The host defaults to 2160p in docked mode (`vi_max_tier` in `dm/gfx/hle_vi.c`). A 1080p panel does not limit that tier.

| DM_DISPLAY_RES | DLSS input reported by the game | Result |
| --- | --- | --- |
| auto (2160) | 1536x864 | 12-13 fps in the flight tutorial, median GPU time about 78 ms |
| 1440 | 1024x576 | Title screen only |
| 1080 | 768x432 | Android killed the game during the prologue on this run |
| 720 | 512x288 | About 55 fps while steering, median GPU time about 14 ms |

At 720 the successful run also set both engine scales to 0.5. A separate 720 run with only the no-dynamic-resolution argument gave the same input but Android killed the game during the prologue. The same 720 settings failed on repeat during the prologue (Android LOW_MEMORY), including a run with a 1024 MiB image cache limit. Switching from GSR2 to bilinear in the stationary tutorial prompt made little difference. The system driver showed severe corruption at the title screen. **Open:** the launcher's 960x540 label describes the expected scale at 1080p. The game still used a 0.8 factor with `-no_render_dynres_enabled` in these runs. The Vulkan log also reported a clamped DLSS output rectangle. The measurements above are inputs, not final display sizes.

**Engine settings (from code, update v131072, main `a7730d0f…`).**

- **Output:** the display tier controls the maximum returned by `QueryDisplayBufferMaxResolution` (`main+0xb448874`).
- **Scale:** the window update (`main+0xb448780`) reads `render.resolution_scale_console` in console mode, `render.resolution_scale_handheld` in handheld mode (`main+0xb449868`, `main+0xb449898`, getter `main+0xb6ac800`), falling back to `render.resolution_scale` (1.0). The settings file (a JSON member of `data.zip`) gives console 0.833 on other platforms and **0.5 on this console**, handheld 0.833. Some levels set 0.833 for both while they run (their `set_resolution_scale` script; it puts the earlier value back when it ends).
- **Dynamic resolution:** `render.dynres_enabled` true, at least `render.dynres_min_scale_x` / `_y` 0.8 (0.75 handheld). The observed inputs match a 0.8 multiplier.
- So the phone's 768x432 (`DLSS network resized to 768x432`, at the 1080 tier) = 1920 x 0.5 x 0.8. Graphics scale 0 / 1 / 2 only sends the engine a "scale is 0" flag nothing reads; operation mode only picks the console or handheld setting and the clamp. Neither is a lever, so the profile has no `graphics_scale` rows.

**The lever: 3D scene (`scene_arg` rows).** The engine takes any setting as a game argument (`-render_resolution_scale_console=0.75`; a flag as `-<name>` / `-no_<name>`, `main+0xb6b0740`). Game settings › 3D scene passes the choice as `DM_GAME_ARGS_ADD`; nothing is made at Prepare. Expected 3D sizes at the 1920x1080 output (the most the game draws, then x0.8 under load):

| Choice | Arguments | 3D at full dynamic resolution | 3D under load |
|---|---|---|---|
| Game default | none | 960x540 | 768x432 (measured) |
| 60% | both scales 0.6 | 1152x648 | 922x518 |
| 75% | both scales 0.75 | 1440x810 | 1152x648 |
| 100% | both scales 1.0 | 1920x1080 | 1536x864 |
| The game's 50%, no dynamic resolution | `-no_render_dynres_enabled` | 960x540 | 960x540 |

These calculations assume a 1080p tier. See the phone measurements above for the observed sizes.

**Static check (resolved, from code): the settings file does not overwrite the argument.** The settings are registered when the engine's settings object is made (`main+0xb6ab800`, called at `main+0xb66414c`, runs the registration callbacks such as `main+0xb38aa60`), before the settings files load (`main+0xb664aa8` → `main+0xb669380` → `main+0xb66caa0`). Registration (`main+0xb6abe20`) finds the argument (`main+0xb6b0740`), logs `Command line overriding value of '%s'.` and writes it through the setter `main+0xb6af9c0`, which marks the setting as set (byte +0xd of its entry, `main+0xb6afddc`). The file's values are parsed into a list (`main+0xb6ae3a0`) and applied by `main+0xb6af7e0` with its flag 1, which skips every setting already marked (`main+0xb6af868`..`main+0xb6af878`). Not checked: whether anything else (the online settings fetch, off offline) sets them later.

**Future option, not built:** the window update reads the scale through the getter on its common path (`main+0xb449810` onward, after the planar-reflection check, on every call), and the levels' script changes the scale while they run, so a host write of the stored value would probably take effect without a restart. Today's choices apply at the next start only.

**Phone verification (open):** with a choice set, the log should show `game arguments added: -render_resolution_scale_console=0.75 -render_resolution_scale_handheld=0.75`, the engine's `Command line overriding value of 'render.resolution_scale_console'.` (and `_handheld`), and `DLSS network resized to 1440x810` or `1152x648` for 75%.

## Fast Prepare

The v131072 full scan on the AYN Thor matched the profile and found [one shader source file](shader_files.tsv).

## Found on this game

- Resolved on Android. Compiling network `abef20ad0d9a9b12` cost 6039 ms on Adreno 740 before SGSR replaced it. With [deferred compilation](../../../docs/reference/rendering.md#android-ndsr-output-formats-and-input-encoding), SGSR ran without a compute lookup over 16 ms through frame 1369. Turnip R4 reused 0 of 17 predicted parts. The [repeat startup hold](../../../docs/reference/rendering.md#graphics-library-preparation-from-metal-captures) fell from 3.5 to 0.4 seconds with all 28 observed graphics requests ready.
- [The automatic docked tier rendered for a 4K screen on a 1080p phone](../../../docs/reference/services.md#the-automatic-docked-tier-rendered-for-a-4k-screen-on-a-1080p-phone-android) (2026-12-21): the opening at 1536x864 for a 3072x1728 output on the Thor's 1080p panel; now 768x432.
- [Pushed descriptors corrupt the driver's heap on older Qualcomm drivers](../../../docs/reference/rendering.md#pushed-descriptors-corrupt-the-drivers-heap-on-older-qualcomm-drivers-android) (resolved, 2026-12-21): the opening's crashes on the AYN Thor's system driver (512.676), in `vkEndCommandBuffer` or `vkResetCommandBuffer` some time into the cutscene. A guard allocator caught `vkCmdPushDescriptorSetKHR` writing into a block it had freed. With sets instead of pushes, 6 of 6 runs played the opening through (3 at each command buffer reset), against 4 crashes in 4 runs with pushes.
- [Non-filterable float views in combined samplers](../../../docs/reference/rendering.md#non-filterable-float-views-in-combined-samplers-android) (resolved, 2026-12-21). Qualcomm validation flagged binding 260, `R32_SFLOAT`. The warning disappeared on retest. The opening still crashed.

- [Android NDSR output formats and input encoding](../../../docs/reference/rendering.md#android-ndsr-output-formats-and-input-encoding)
- [Large memory spike before the x18 scan](../../../docs/reference/rewriter.md#large-memory-spike-before-the-x18-scan) (1.2.0, Android). The main module has 0xbff3380 bytes of text. Android killed the first rewrite at 3.8 GiB RSS on a 12 GB AYN Thor. The automatic restart completed. After the scanner change, a fresh rewrite finished without interruption, peaked at 3.54 GiB sampled RSS and matched all 28 earlier binary and table checksums.

- [GameShare HID feature query opens the service](../../../docs/reference/services.md#gameshare-hid-feature-query-opens-the-service): base v0 aborted at startup on the Mac (upstream nxnative); the host now answers `GetSupportedHidFeatureSet`.
- [Shared fonts depend on the phone's fonts (one Roboto for six types)](../../../docs/reference/services.md#shared-fonts-depend-on-the-phones-fonts-one-roboto-for-six-types): issue #223; the APK's Noto Sans is now `standard.ttf`, per-type order in the host. Phone check open.
- SDK 21 socket initialization and overloads, and socket poll with nothing to wait on.
- [Loopback sockets served offline](../../../docs/reference/services.md#loopback-sockets-served-offline) (update v131072, 2026-12-24): a null read at start (`main+0xbe2ce6c`) once offline socket errors reached libc errno. Its libuv loops wake through a TCP pair on 127.0.0.1, which the host now serves.
- SDK 21's `OutputStream` on a virtual output device, and SDK 21's hardware Opus decoder manager (`InitializeHardwareOpusDecoderManager`, etc. in `hle_codec.c`).
- `nn::chat`: `GetChattingUid`, VirtualCamera family, `GetRealtimeAudioLevels`, `ShowLocalCameraConfiguration`, `GetCameraImageProcessingModeForVirtualCamera`.
- `nn::oe`: `BeginPresentPhotographedContents`, `EndPresentPhotographedContents`, `ExitApplicationAndGoBackToInStoreDemoMenu`.
- `nn::nifm`: `GetCurrentIpConfig` (SDK 21 overload).
- `nn::applet`: `BeginUsingCameraResource`, `EndUsingCameraResource`.
- `nn::camera::sdk`: `DestroyCameraContext`, camera commands 3, 4, 21, 29 in `camera_answer`.
- `nvnDlssNetworkResize` in `hle_nvn.c`.
- The 3D scene from the engine's own settings as game arguments (`DM_GAME_ARGS_ADD`, profile `scene_arg`): [Scene resolution from the engine's own settings](../../../docs/reference/frame-rate.md#scene-resolution-from-the-engines-own-settings-passed-as-game-arguments-android).
- [The DLSS stand-in ignored sRGB textures](../../../docs/reference/rendering.md#the-dlss-stand-in-ignored-srgb-textures-android): too bright with the Upscaler on FSR. DLSS flags 0x4a (LDR colour, auto exposure), colour image RGBA8 (VkFormat 37, which an sRGB texture also has); fixed by the textures' sRGB, pending the phone check of the new `DLSS stand-in: colour NVN format` line (open until it names the formats).
- `shader_split.py`: VZIP preamble and LZ4-chained zip members, `viper_shader` single-stage NVN2 program wrapper.
- [A frame throttle steered by the layer's flips](../../../docs/reference/frame-rate.md#a-frame-throttle-steered-by-the-layers-flips): the throttle sleeping out its own frame, measured upstream headless on the Mac only (prologue cinematic 27.7 → 28.7 fps, frame p50 34.3 → 33.4 ms); on Android the history's grid ticks stand in until display timing reports a frame. Not measured on a phone yet.
- [Compute shaders missing in a run's first frames, and a black picture for the run (Linux)](../../../docs/reference/shaders.md#compute-shaders-missing-in-a-runs-first-frames-and-a-black-picture-for-the-run-linux): open; on Linux a Quick Prepare builds the starter list first.

## Open

- Played start to finish by one player (no phone or driver recorded) and to the first scenes on both drivers by us; frame rate, memory use and online modes are open.
- High memory footprint: 8.5 GB resident, 4 GB GPU; evaluate phone memory pressure and `tex_soft` applicability when run on hardware.
- The 3D scene choices on a phone: whether the engine takes the arguments (see [The Picture](#the-picture), phone verification) and what each costs in frame rate.
- `nn::socket::EventFd` returns stub error; HTTP thread polls without wake-up (harmless offline).
- Open (2026-11-16), current: #238 (0.3.15, Odin 3): voice lines in cutscenes cut off after about 0.5 s. The stream and the Opus manager showed no error in that log (no underruns, no `[RED]` audio line), and no line says whether the game stopped writing or the host stopped taking. The log now has the [OutputStream write lines and the Opus window lines](../../../docs/reference/audio.md#a-sound-report-with-no-line-for-the-symptom); a lead only: Wwise plays a voice's first half second from memory and streams the rest from the file, so a stop at 0.5 s may be the file read, not the audio.
