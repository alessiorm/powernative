# Mewgenics (`04009B802881A000`)

A Switch 2 game: base game v0 (display version 1.1.21220, Nicalis), SDK 21.4.4 (`Ounce`). Glaiel's own engine: an SWF/AVM2 runtime (`glaielswf`) playing Nicalis' pre-processed SWF files (`.pswf`), on SDL3. **It renders with Vulkan, not NVN**, through SDL3's GPU layer. Status: **plays on Android**, on a 12 GB and an 8 GB device, see [Android](#android).

Tags: **[V]** checked against the game files or the host source, **[I]** inferred, not run.

## What it needs

| Setting | Where | Why |
|---|---|---|
| `modules main sdk` | [`game.tsv`](game.tsv) | `subsdk0` (NintendoSDK_Vulkan, the Switch's Vulkan driver) is replaced by the guest Vulkan layer. `subsdk1` (NintendoSDK_OpenGL) and `subsdk2` (NintendoSDK_movie) are not needed; see [Modules](#modules) |
| `mem_reserve 0x2F8000000`, `mem_alias 0x118000000`, `mem_stack 0x10000000`, `app_pool 0x240000000` | `game.tsv` | a 7 GB heap region for a heap of pool − 2 GB, beside a 4.375 GB alias region for the game's own address regions; see [Memory](#memory) |
| `sys_resource 0x4000000`, `core_mask 0x3f` | `game.tsv` | from the NPDM: 64 MB of system resource, cores 0-5 [V] |
| `shader_note` "no NVN shaders", empty shader tables | `game.tsv`, `shader_map.tsv` | the game's shaders are SPIR-V files that go to the phone's driver through the Vulkan layer; there is no NVN shader to split or translate |
| `guest_vk mailbox resolve_again align_uploads pcache pdedup` | `game.tsv` | the guest Vulkan layer's fixes this game needs, on for this profile only; see [Found on this game](#found-on-this-game) |
| `guest_vk high_rate`, `fps_limit 60` | `game.tsv` | 60 fps by default, as the game ran before; the launcher's Frame rate cap then also offers 120 and 90 where the display has a mode that fast and Android's refresh setting allows it, and the game clock gate keeps the game at real speed at every limit, 60 included (a phone that reaches only 54 fps at the 60 cap); see [Android](#android) and [Game speed](#game-speed) |
| `touch_mouse nmouse` | `game.tsv` | the launcher's Touch input row (Virtual gamepad / Mouse / Off): the game reads the Switch 2 mouse and draws its own pointer; see [Input](#input) |
| `touch_panel 1920x1080` | `game.tsv` | its SDL divides touch positions by 1920 / 1080 (`main+0xc43f0c` / `+0xc43f10`) |

There is no shader override. [`patches.py`](patches.py) has one observation gate for the game clock (see [Game speed](#game-speed)); the host's other changes for it are general mechanisms behind the profile keys above.

## Graphics

- **Vulkan through SDL3 [V, static].** The game calls `SDL_CreateGPUDevice(SPIRV, false, "vulkan")` once (main+0x9e1660), so SDL_GPU takes its Vulkan backend. `main` imports a single Vulkan function, `vkGetInstanceProcAddr`, which `subsdk0` would supply, and loads every other function through it.
- **The NVN2 backend is not used [V, static].** SDL_GPU's `nvn2` backend is compiled in (and first in SDL's list), which is why `main` imports `nvnBootstrapLoader`, but no code names it. `profile_guess.py` classifies a game that imports `nvnBootstrapLoader` as NVN, so a provisional profile of this game is wrong in the graphics and shader rows; this profile states the Vulkan path by hand.
- **On Android [V, run].** The game's `vkGetInstanceProcAddr` binds to the guest Vulkan layer (`dm/gfx/vk_android/vka_guest.c`) through the host's import table, and its lookups resolve to the layer's functions or the driver's own ([rendering, Guest Vulkan on Android](../../../docs/reference/rendering.md#guest-vulkan-on-android)). Every `vk*` name in `main`'s strings is in the layer's table, except the `VK_EXT_debug_utils` functions, which fall through to the driver's own (or none).
- **Shaders [V].** `romfs/shaders/spirv/` holds 42 vertex / fragment pairs of offline SPIR-V with `.desc` files; `main`'s only shader loader reads only those. `shaders/nvn/` (42 BNSH pairs, the NVN2 backend's) and `shaders/pssl/` (PS5) are not loaded. The driver compiles the SPIR-V when the game makes its pipelines.
- **Upscalers and frame generation:** none apply. There is no game DLSS call (the `nvnDlss*` names are the unused NVN2 backend's proc table) and no NDSR network; frame generation takes NVN window textures only.

## Modules

| Module | Build | Role | Loaded |
|---|---|---|---|
| `main` | `2b5b50dd…` | the game | yes |
| `sdk` | `41d4de4a…` | nnSdk 21.4.4 (also in Star Fox `0400E88025B1A000`) | yes |
| `subsdk0` | `8e807f6d…` | NintendoSDK_Vulkan 21.4.4: the Switch's Vulkan driver, over NVN | no: the guest Vulkan layer replaces it |
| `subsdk1` | `501e2362…` | NintendoSDK_OpenGL 21.4.4 | no: `main` imports 20 `egl*` functions from it for SDL's EGL window code [V]; none is called through the PLT, and the Vulkan path is not expected to reach them [I] |
| `subsdk2` | `07e685d1…` | NintendoSDK_movie 21.4.4 | no: no module imports from it, and the RomFS has no video [V] |

## Memory

- **The heap [V, static].** `nninitStartup` (main+0x1ded90) reads `QueryMemoryInfo`, takes total − used aligned down to 2 MB, and sets a heap 2 GB smaller (it aborts at 32 MB or less). It gives the heap less 32 MB to `nn::mem::StandardAllocator` (`AllocateMemoryBlock`) and the last 32 MB to the file data cache. With the 9 GB pool and the default 64 MB of used memory the request is at most `0x1BC000000`.
- **Address regions [V, static].** With 64 MB of system resource (virtual address memory) the game also reserves regions of the alias region itself: `AllocateAddressRegion` through one wrapper (main+0x9ea340, which aborts on failure) for lazily grown arrays of 16, 112, 28, 12, 20 and 96 MB, and one whose size is known only at run time (main+0xae8d74).
- **Rows [I].** The alias region keeps the 4.375 GB the survey gives a game with virtual address memory (room for the SDK's node area and those regions); the heap region holds the request rounded up to 128 MB (7 GB, the heap check's rule in `profile_guess.py` `heap_signals`); 256 MB of stacks. The survey's own rows (a 5 GB block) leave a 128 MB heap region, which `SetHeapSize` would refuse. On the AYN Thor (11 GB) the game started with these rows; the process held about 5.4-5.6 GB resident at the title, intro and map and over a 27-minute run [V].

## Assets

- **No video [V].** No FLV, WebM, MP4, IVF, USM or Bink file in the RomFS, and no `DefineVideoStream` / `VideoFrame` tag in any of the 116 `.pswf` files.
- **Sprites [V, static].** The `.pswf` files hold 6.2 GB uncompressed: bitmaps (54 %), vector shapes **pre-tessellated offline** into triangle meshes (22 %; the loader does not call the tessellator for them) and sprite timelines (22 %). Text glyphs (DefineFont3) are still tessellated at run time.
- **Audio [V].** 16,076 `.wav` files (PCM) and 835 `.ogg` (Vorbis, stb_vorbis in `main`).

## Input

- **Controls [V, static].** The game offers a gamepad style with its own virtual cursor (`controls_gamepad`) and a mouse style (`controls_mouse`), and reads the Switch 2 mouse through Nmouse (`main+0x9e72d0` init, `main+0x9e74a0` update). Touches reach it only in handheld mode.
- **Touch input (Android) [V, run].** With `touch_mouse nmouse` the launcher offers Mouse: every touch drives one emulated mouse ([A Switch 2 mouse driven by the touch screen](../../../docs/reference/services.md#a-switch-2-mouse-driven-by-the-touch-screen-android)). On the AYN Thor: pointing with hover, a tap clicks (about 250 ms after the lift with the double-tap window then fixed at 250 ms; the Drag and drop window setting now makes it 100 to 500 ms, 150 ms by default), tap then touch again and hold carries a cat into the house, a two-finger tap opens a cat's info; 60 fps. Handheld with Virtual gamepad, a tap on a menu item lands under the finger (`touch_panel`).

## Saves

- **PC saves [V, run].** The PC and Switch 2 saves are the same SQLite format (five tables; PC pages 4 KiB, Switch 64 KiB). A PC `steamcampaign0N.sav` renamed to `campaign0N.sav` in the game's save folder loads: the slot list showed the PC save's progress. A copy with 64 KiB pages and `owner_steamid` set to the Switch's `1` reached the house (14 cats there) and played; with a PC file's own `owner_steamid` the game only skips a stat-sync call that is empty on Switch.

## Android

The default APK carries it (`nxGames`; `-PnxGames=04009B802881A000` builds it alone); the pack (`scripts/pack_android.py`) carries the code alone: there is no NVN shader library to build.

Measured on the AYN Thor (Adreno 740, 11 GB), 2026-12-15, test builds of this profile [V]:

| Driver | Where | Frame rate |
|---|---|---|
| Qualcomm's (system) | title, intro, map, battle, the battle prompt, the house | 60 fps (a 28 fps dip while a battle loads); a 27-minute run at 58.6-60.1 |
| Qualcomm's (system) | the house at night in a thunderstorm, 14 cats (a converted PC save) | 60.0 fps |
| Turnip (Mesa 26.3.0-devel) | the title and menus, the house by day and by night in clear weather with 14 cats | 60 fps |
| Turnip (Mesa 26.3.0-devel) | the house in a thunderstorm, 14 cats | about 54 fps, where Qualcomm's driver held 60: a measured difference between the drivers |
| Turnip (Mesa 27.0.0-devel, git-dbfb907dbf) | the house at night in a thunderstorm, 14 cats | 60.0 fps |

- The battle was measured on Qualcomm's driver only.
- Without the host's pipeline cache the battle prompt took a whole core (15.9 ms of main thread a frame, most of it the driver's shader compiler); with the cache, 4.65 ms.
- Resident memory grows in a sawtooth at the battle prompt (net about +0.5 MB a minute); the cause is open.

Frame limits above 60 (`guest_vk high_rate`, the launcher's 120 and 90 fps), measured on the Thor (main panel 60 and 120 Hz), Turnip (Mesa 27.0.0-devel), 2026-12-15, a test build of this profile [V]:

| Where | 60 fps | 90 fps | 120 fps |
|---|---|---|---|
| the title | 60.0, GPU 401 MHz | 90.0, GPU 475 MHz | 120.0, GPU 615-680 MHz |
| the house at night in a thunderstorm, 14 cats (a converted PC save) | 60.0, GPU 401 MHz | 90.0, GPU 550 MHz | 120.0, GPU 680 MHz (89 % busy); 119.7-119.9 over a 10-minute run |
| the map in rain | 60.0, GPU 401 MHz | 90.0, GPU 615 MHz | about 109 (GPU-bound: 8.4 ms a frame at the highest clock) |
| the slot list | | | about 108 (GPU-bound) |

- These figures are from before the game clock gate: at that build the game ran at fps / 60 of real speed (see [Game speed](#game-speed)). The intro's events fell at the same times at 60 and 120 fps only because the loading loop that plays it times itself with the real clock.
- 90 fps on a 120 Hz panel shows frames for 1, 1, 2 refreshes (8.3 and 16.7 ms).
- The GPU's governor raised its clock for 90 and 120 by itself.
- At 120 fps in the house the CPU reached 95 °C and the GPU 86 °C over 10 minutes; the thermal status stayed 0 (none).
- The title stalls once for about 0.2 s some 55 s after Play, at every limit; the cause is open.

Longer play and an 8 GB device, December 2026 [V, run]:

- **8 GB, Retroid Pocket Nova, Turnip R4, RAM saver on, 60 fps:** one session of 2 h 31 min in one process: 15 days, 9 battles, 123 saves, 7 returns to the menu with the save loaded again; no crash. 17 of 1,817 windows of 5 s were below 55 fps. The save started as a house of 70 cats and had 26 at the end. The app had at most 1,719 MiB resident, at the end (1,440 MiB after one hour, 1,645 after two), and at least 1,844 MiB of the device's memory stayed available. Android stopped apps in the background at most cold starts and twice in play; with RAM saver on it did not stop the game.
- **RAM saver** is needed at 8 GB: without it Android stopped the game during the load (one start). At 12 GB the game runs without it, with about 2.3 GB available at the lowest point of the load.
- **A house of 70 cats, AYN Thor:** 59.9 fps at the 60 cap (one 150 ms stop in 60 s), about 88 fps at the 120 cap (GPU-bound).
- **Not tried:** later acts, sessions over 2.5 hours, Qualcomm's driver on the Nova.

## Game speed

- **Cause [V, disassembly and the Thor].** The frame-time function `main+0xaf13e0` snaps each frame to whole periods of a vsync clock (`main+0x140b510`: rate 60.0 and snap flag 1 from its init at `0xaf1540`), and nothing writes the clock's "now". So every frame is exactly 1/60 s of game time, and the game runs at fps / 60 of real speed: 1.73x at the slot list's 103.6 fps, 0.50x at a 30 cap, about 0.88x in the house at 53 fps. Music runs on its own clock. The game's `vsync`, `update_rate` and `framerate_cap` settings do not reach it.
- **Fix (`patches.py`, `dm/host/android/mewg_clock.c`).** An observation gate on the function's first read of the clock (`0xaf13ec`). While the profile has `guest_vk high_rate`, at every frame limit (60 and none included), the host writes the clock's rate as 1 / the real time since the last frame (1 to 100 ms; a longer gap, a pause or a load, counts as 1/60 s), so the game's own path gives each frame its real length. At the 60 cap (the profile's default) a frame that comes late gets its real length, so a phone that reaches only 54 fps runs the game at real speed, not at 0.9x; at a full 60 fps the rate is 60.0 within the frames' jitter and game time equals real time, as before. If the clock is not in the game's own state when the gate turns on, the gate stays off for the session and writes nothing. `DM_MEWG_CLOCK=off` turns the gate off; `DM_MEWG_CLOCK_LOG=1` logs the game time against real time every 300 frames. A second arm that wrote real time into the clock and let the game's own smoothed path run was tried and dropped: it replays a long gap (a load) afterwards, up to 1.093x real speed over 300 frames with a 134 ms frame.

## Memory

- **What uses it [V, disassembly].** The game unpacks its 44 boot files (3,750 MiB) one after the other through one load buffer (160 MiB), parses them only when all are unpacked, on three threads, and copies everything out (3,717 MiB kept, 1,752 MiB of it bitmaps). It frees each unpacked block after its parse, but freed blocks and the load buffer stay resident, and most of the kept data is not touched for minutes: about 5.1 GB of heap in RAM.
- **RAM saver** (Game settings, off by default; for the heap Strong does the same; `patches.py`, `dm/host/android/mewg_ram.c`) parses each file right after its unpack, gives back the freed blocks and the load buffer, moves the bitmaps to an unlinked file in the cache folder, and pages out what is finished during the load and the whole heap once after it. `DM_MEWG_RAM=off` leaves the game's memory as it is with RAM saver on.
- **Measured, AYN Thor (12 GB), Turnip R4, cold starts, off and on (an earlier build of the same method):**

  | | off | on |
  |---|---|---|
  | heap in RAM, most during the load | about 5,040 MiB | 815 MiB |
  | heap in the house: in RAM / in swap | 5,107 / 0 MiB | 315 / 2,371 MiB |
  | launch to title | 55 s | 64 s |
  | longest stop when the slot list opens | 0.35-0.39 s | 1.0 s |

- **8 GB, Retroid Pocket Nova (4 GB of zram):** without RAM saver Android stopped the game during the load (one start). With it the game loads and plays there, but Android may still stop background apps during the load.
- **Cost:** about 1.7 GB is written to the cache folder at every start. With less than about 3 GB of free storage the bitmaps go to swap instead (about 4 GB of swap in all, too much for a phone with 4 GB of it). The page-out waits while less than 400 MiB of swap is free, and the last one gives up after 30 s of that.
- **The pack needs the gates:** a pack from before them runs as without RAM saver, with a `[RED] mewg ram:` line in the log, until Prepare again.

## Found on this game

- **Black frames but for the cursor:** [Resolve attachments of a pass that draws nothing](../../../docs/reference/rendering.md#resolve-attachments-of-a-pass-that-draws-nothing) (`guest_vk resolve_again`).
- **Garbled backgrounds and battle board:** [Buffer-to-image copies off the texel block](../../../docs/reference/rendering.md#buffer-to-image-copies-off-the-texel-block) (`guest_vk align_uploads`).
- **An abort before the first frame:** [A game that asks for the mailbox present mode](../../../docs/reference/rendering.md#a-game-that-asks-for-the-mailbox-present-mode) (`guest_vk mailbox`).
- **A whole core at the battle prompt:** [Pipelines made again every frame without a pipeline cache](../../../docs/reference/rendering.md#pipelines-made-again-every-frame-without-a-pipeline-cache) (`guest_vk pcache pdedup`).
- **No pointer when docked:** [A Switch 2 mouse driven by the touch screen](../../../docs/reference/services.md#a-switch-2-mouse-driven-by-the-touch-screen-android) (`touch_mouse nmouse`).
- **Handheld taps short of the finger:** [A touch screen of another size than 1280x720](../../../docs/reference/services.md#a-touch-screen-of-another-size-than-1280x720) (`touch_panel 1920x1080`).
