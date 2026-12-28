# Banana Native on aarch64 Linux (experimental, community / best effort)

The Android host (`dm/host`, `dm/gfx/vk_android`) built as a native aarch64 glibc executable, for Snapdragon handhelds
running a desktop Linux (SteamOS-like images). It plays the same packs as Android (`target android`): a pack made by the
Android app, or by `scripts/pack_android.py`, runs unchanged. Linux has no maintainer of its own: Linux-only problems may
stay open for a while.

## Tested

| | |
|---|---|
| Version | 0.3.40 (Mario Kart World race, Mario Tennis Fever, every game's selftest); the other results below are from 0.3.26 |
| Device | AYN Odin 2 Pro (SM8550, Adreno 740, 12 GB RAM, no swap) |
| System | SteamOS-like Ubuntu 26.04 image, kernel 7.2.10, glibc 2.43, system SDL3, Plasma (Wayland) and Steam Game Mode (Gamescope, X11) |
| Driver | Mesa 26.2.7 Turnip (`VK_EXT_map_memory_placed` yes; no mesh shaders, no sparse residency) |
| Games | Mario Kart World 1.8.0 (picture, sound, controls, saves, full races; 30-35 fps average at 720p handheld, start grid 24-29, mid-race 38-53; on 0.3.40 a two-lap race had a median of 35.7 fps); Donkey Kong Bananza, update 458752, with its add-on (boots, intro and menus); Mario Tennis Fever (menus and intro at 60 fps, also on 0.3.40); Star Fox (a few minutes of play, median 58 fps at the game's own 3D resolution) |
| Does not fit yet | The Legend of Zelda: Ocarina of Time 2.0: menus and intros run, but its 3D world needs more memory than the Odin 2 has (no swap): GPU memory climbs past 3-4 GB and the kernel ends the game within minutes, in Game Mode and in Desktop Mode |

## What works and what is missing

Works: the Vulkan replay on Turnip, sound (SDL3 audio, PipeWire), gamepads, touch and rumble (SDL3), saves, `.nup` game
files and their add-ons, the replay's selftest (`--vk-selftest`), H.264 movies and their AAC sound (FFmpeg's libavcodec, software:
`dm/host/plat/movie_avc_ffmpeg.c` and `aac_ffmpeg.c` instead of the Android files; Mario Kart 8 Deluxe's menus wait for their previews'
pictures and stopped at "Single Player" without it).

Missing: hardware video decoding (no AMediaCodec: `linux/shim/shim_media.c` is a stub, so the hardware VP9 / AV1 paths give
way to libvpx and dav1d), motion sensors (SDL3 can read a pad's own gyro, but the Odin 2 Pro's built-in pad exposes none on this image), host
unit tests run on Linux.

## How it works

- The host's sources are compiled as they are, with `__ANDROID__` and `NX_LINUX=1` defined (`linux/host/CMakeLists.txt`),
  against stand-ins for the NDK headers in `linux/shim/include`. Their implementations are in `linux/shim/*.c`:
  - `shim_aaudio.c`: AAudio on SDL3 audio.
  - `shim_window.c`: `ANativeWindow` as a small record of the SDL window.
  - `shim_sys.c`: `__system_property_get`, `pthread_gettid_np`.
  - `shim_media.c`, `shim_sensor.c`: stubs.
- `linux/host/front_sdl.c` stands in for the Android launcher: SDL3 window, gamepads, touch, rumble, forwarded to the
  functions of `dm/host/android/input_android.h`. On X11 the Vulkan surface is an xcb one on its own connection (sharing
  SDL's Xlib connection with the presenting thread froze or crashed under Gamescope).
- `linux/host/tls_slot.c`: rewritten game code reads its thread slots through `[tpidr_el0 + 0x10]` (Bionic's
  `TLS_SLOT_APP`). With glibc that word is the first thread-local variable of the executable, so the host is an
  executable (not a shared library), this file is linked first, and `main_linux.c` checks the address at start. That is
  why Android packs run unchanged.
- `-Dmain=nx_host_main`: `dm/host/main.c`'s `main` is called by `nxhost_main`; the real `main` is in `main_linux.c`.
- Left out: `dm/host/android/jni_android.c`, libadrenotools (custom GPU drivers).
- Changes to shared files, inside `#ifdef NX_LINUX` (an Android build compiles them out):
  `dm/gfx/vk_android/vka_dev.c` (instance extensions from the front end; display timing off unless asked, below),
  `dm/gfx/vk_android/vka_present.c` (the surface from the front end) and `dm/gfx/vk_android/vka.h`
  (`VKA_SYSTEM_LOADER`, the loader `vka_dev.c` and `vka_readiness.c` open: `libvulkan.so.1`, since a desktop Linux has
  `libvulkan.so` only with its `-dev` package; [rendering.md](../docs/reference/rendering.md), "The aarch64 Linux host
  finds no Vulkan loader on a distribution without the Vulkan -dev package").

## Build

    linux/build.sh <base game title ID>        # e.g. 0400C3F00006E000 → linux/build/<id>/nxhost_<id>
    linux/build.sh all | <id>,<id>,…           # one host for those games → linux/build/catalog/nxhost

Cross build with Docker on an x86_64 or arm64 machine. The image (`linux/Dockerfile`: Ubuntu 24.04, clang, lld, the
arm64 libraries) is built on first use, by `linux/build.sh` or `linux/build-sdl3.sh` (`linux/common.sh`). With rootless
Docker the container runs as root, which is the caller there: run as the caller's own ID it could not write to the
repository (`CMake Error: Unable to (re)create the private pkgRedirects directory`). SDL3:
`linux/sysroot/{include/SDL3,lib/libSDL3.so}` when there is one (copied from the target system), else SDL3 built from
source by `linux/build-sdl3.sh` (git tag `release-3.4.2`). FFmpeg's libavcodec is built from its release archive (pinned
by sha256) by `linux/build-ffmpeg.sh`, with the H.264 and AAC decoders alone, and linked statically: LGPL-2.1-or-later as
configured, its licence text goes into the AppImage; `NX_NO_FFMPEG=1` builds without it. The first build takes some
minutes. With one title ID the game profile is compiled in. With a list, or `all` (the Android app's games: `nxGames` in
`android/app/gradle.properties`), the host holds a table of those profiles, as the APK's `libnxhost.so` does
(`android/host/catalog.py`), and runs the game named by `NX_GAME=<title ID>`, else by its own name (a link
`nxhost_<title ID>`); `NX_PROGRAM=<n>` picks another program of a title that has several. Run time needs glibc ≥ 2.39,
libSDL3, libxcb, libz, and a Vulkan driver with
`VK_EXT_map_memory_placed` (Turnip).

## Run

    nxhost_<id> --vk-selftest [frames]         # the replay's own selftest; NX_HEADLESS=1 for no window
    cd <pack folder> && DM_ROMFS=<game.nup or RomFS folder> DM_SAVE=… DM_TEMP=… DM_ROOT=… DM_AOC_DIR=… \
        HOME=… TMPDIR=… nxhost_<id> <pack folder>

Game settings are the host's `DM_*` variables (`docs/env_switches.tsv`); what the Android launcher sets is in
`GameActivity.java` (720p: `DM_GRAPHICS_SCALE=2 DM_OPMODE=handheld`; RAM saver:
`DM_MEM_FILEBACK=1 DM_MEM_FILEBACK_KINDS=shader,texture`; the AppImage leaves the RAM saver off, unless a setting names it,
on a device with 12 GB of memory and 4 GB or more of zram: on a microSD it froze the game for up to 2 s at a time). Linux-only switches: `NX_WINDOW=<w>x<h>` (a window instead of
full screen), `NX_HEADLESS=1` (no window), `NX_NO_WINDOW_OK=1` (go on when no window can be made; by default the host
ends with a `[RED]` line naming the display variables), `NX_VK_DISPLAY_TIMING=1` (below). Quit: close the window, Shift+Esc, or hold Select + Start on a pad for 2 seconds (a handheld's desktop has no keyboard, and a
full-screen window no close button). While the host compiles the saved shaders at a start (`DM_VK_PREPARE`), the window shows
**Compiling shaders** with the count and the time left (`linux/host/prepare_screen.c`, shown by `vka_present.c` `hold_show`); Start, Enter or a tap on the button skips it.
The AppImage waits for all of them (`DM_VK_PREPARE_MAX_S=0`): minutes when most are missing, a few seconds once they are saved. `DM_VK_PREPARE_MAX_S=5`
in `settings.env` starts the game after 5 seconds instead.

## Device notes (docs/reference)

- Gamescope's Vulkan layer and `VK_GOOGLE_display_timing`: [rendering.md](../docs/reference/rendering.md), "Present times
  through Gamescope's layer fault the GPU (Linux)". The host gives no present times unless `NX_VK_DISPLAY_TIMING=1`.
- No swap: [memory.md](../docs/reference/memory.md), "The measured image cache limit with no swap (Linux)". Run with
  `DM_VK_IMG_LIMIT_MB=2300` on a 12 GB device with no swap. A swap file is not a way out on Turnip: it corrupted the
  picture.
- With `DM_VK_PRUNE_MS=3` a texture cache prune does not hold one frame for a second
  ([memory.md](../docs/reference/memory.md), "A texture cache prune that holds one frame for a second").

## Preparing a pack on Linux

`linux/tools/linux-pack.sh <game.nup or dump folder>` runs the same packer as the Android app and the Mac
(`scripts/pack_android.py`): the code rewrite and the Vulkan shader library. `linux/tools/linux-pack.sh setup` (also run
by the first pack) puts what it needs in `~/.local/share/banananative/packer` with no root: a Python environment with
Capstone 5, lz4 and zbic (pip from its bootstrap script where the system Python has no `ensurepip`), the .NET 10 runtime
(Microsoft's archive) for the translator's portable dlls (`dm/gfx/tools/dmsh_xlate_bin`; the apphost there
is the Mac's, so a wrapper beside the dlls, `dmsh_xlate-linux`, is what `XLATE` names), and it needs `spirv-val` on
PATH (SPIRV-Tools). The pack goes to `<title ID>-work/android-pack` beside the game file, where the launcher's picker
finds it. Checked on the Odin 2 with Mario Kart World 1.8.0 (`.nup`): the code modules equal the phone's pack byte
for byte except `sdk`, which carries the two `AddressRegionManager` cuts the 0.3.24 rewriter adds; the pack boots.

`linux/tools/linux-pack.sh lib` (optional, once per source tree) builds the translator as a shared library for this
machine (`libdmsh_xlate.so`, NativeAOT from the phone's project `dm/gfx/tools/dmsh_xlate_android`, `Program.cs`
unchanged) in `<env>/xlate/<source tree digest>/`, with the .NET 10 SDK (pinned below) and clang. Its NuGet packages
(the NativeAOT compiler, the runtime packs, the project's own) are restored into an empty folder first and each checked
against `linux/tools/xlate-nuget.sha512` before anything is built from them. With the library and SPIRV-Tools'
`libSPIRV-Tools-shared.so` a pack runs the shader build's Python half in one worker interpreter per core, up to 12
(`DMSH_VK_PROCS`, as the phone's Prepare does); without them, in one interpreter, whose threads share one core. Fedora
ships the SPIRV-Tools library in `spirv-tools-libs`; Debian and Ubuntu package only the programs, so build SPIRV-Tools
(the tag of the system's `spirv-val`) and name the library in `SPIRV_VAL`. The shader library is the same byte for byte.
Measured (2026-11-18): on x86_64 with 12 cores, Pokémon Pokopia's whole pack 5 min 28 s instead of 33 min 18 s; on an
Odin 2 (8 cores), Mario Kart World's library 141 s instead of 585 s ([packing.md](../docs/reference/packing.md), "The
Linux packer's shader build runs on about one core"). A new source tree needs `lib` again; until then the packer uses
the program, and its first line says which one it uses.

What setup downloads is pinned at the top of `linux-pack.sh`: the .NET runtime 10.0.15 (linux-arm64 or linux-x64, glibc
only: musl stops setup) and, without `ensurepip`, `get-pip.py` and the pip 26.3 wheel it installs with no index, each checked
against its sha512/sha256 before use; a mismatch stops setup with a `[RED]` line and installs nothing. The Python packages
(capstone 5.0.9, lz4 4.4.5, zbic 1.0.1.post1) are exact versions, wheels only, not hash-checked. An environment that
already has a .NET 10 runtime keeps it (it is not checked again). To bump a pin, change the version and its hash: pip's
from `https://pypi.org/pypi/pip/<version>/json` (and get-pip.py at the same tag of `pypa/get-pip`), .NET's from
`https://builds.dotnet.microsoft.com/dotnet/release-metadata/10.0/releases.json` (`lib`'s SDK 10.0.404 too: the SDK of the
runtime's release).

## AppImage

The releases carry no Linux build: build the AppImage yourself, as below. An AppImage published by anyone else is a
community build, not an official one.

### Building it, step by step

You need an **x86_64 PC running Linux** (the AppImage tool the script downloads is an x86_64 program; the result runs
on the aarch64 handheld) with several GB free and an internet connection.

1. Install the tools. Debian / Ubuntu:

       sudo apt install git curl docker.io librsvg2-bin python3 python3-venv

   Arch / CachyOS: `sudo pacman -S git curl docker librsvg python`. Then let your user run Docker without `sudo`
   and start it: `sudo usermod -aG docker $USER`, `sudo systemctl enable --now docker`, log out and back in.
   `docker run --rm hello-world` must work before you go on.

2. Get the source, on the branch `android` (the one the releases come from):

       git clone -b android https://git.eden-emu.dev/Wick3dPhant0m/BananaNative.git
       cd BananaNative

   To build a release, check out its tag (`git checkout v0.3.26`).

3. Find the title ID of each game you want: the folder names under `dm/games/` are the game profiles (the first
   comment line of each `game.tsv` names the game). Tested on Linux:

   | Game | Title ID |
   |---|---|
   | Mario Kart World | `0400C3F00006E000` |
   | Donkey Kong Bananza | `040074A01BF12000` |
   | Mario Tennis Fever | `0400D4201C6EA000` |
   | Star Fox | `0400E88025B1A000` |

4. Build, with the title IDs of the games you want in it (one host program per game):

       linux/appimage/build-appimage.sh 0400C3F00006E000 040074A01BF12000

   The first run also builds the Docker image and SDL3, so it takes longer; later runs only rebuild what changed. With no title ID it builds the games already built in `linux/build/`, else Mario Kart World. The result is
   `linux/build/appimage/BananaNative-<version>-aarch64.AppImage`.

5. Copy it to the handheld (a USB stick, `scp`, ...), for example to `~/Games/BananaNative-aarch64.AppImage`, and make
   it executable: `chmod +x ~/Games/BananaNative-aarch64.AppImage`. Open it with a double-click: the game window shows
   each game whose `.nup` it finds in `~/Games` (its name must contain `[<title ID>]`) and offers
   **Prepare** to make its pack there (below). When it is ready, **Add to Steam** puts it in Steam's library for Game Mode
   (see "For Steam (Game Mode)" below).

What the handheld needs: glibc 2.39 or newer, a Vulkan driver with `VK_EXT_map_memory_placed` (Mesa Turnip), FUSE
(`fusermount`, to open any AppImage), and for the game window Python 3 with PyQt6 (else `zenity` for a simpler picker).
**Prepare** also needs `curl` and `spirv-val` (Ubuntu / Debian: `spirv-tools`) and downloads, once, about 130 MB of
source plus the .NET 10 runtime into `~/.local/share/banananative/packer`.

`--prepare <game file (.nup)>` does the same with no window, for a frontend or over ssh (in Steam's Game Mode a window
started outside Steam is not shown): every shader, as AppRun's own Prepare; the tools are downloaded without asking;
messages go to standard error and the packer's `progress <n> <of>` and `stage: <step>` lines to standard output as
they are. Exit status: 0 with the pack in place (`~/Games/BananaNative/packs/<title ID>`), 1 when it failed, 75 when
a signal stopped it, 2 without a game file; but for 0 the old pack stays. To stop it, signal it or its process group.
The folder is named by the title ID in the file's name: a file that holds another game fails, once packed. The device
is kept awake where `kde-inhibit` or `systemd-inhibit` runs a command; where neither does, the Prepare goes on.

**Prepare** downloads the exact source the AppImage was built from (`<NX_SOURCE_URL>/archive/<commit>.tar.gz`), so the
commit you built must be public there. The default is this repository, which is right for a clone of `android` or a
release tag. If you build from your own commits, push them to your own fork on git.eden-emu.dev and build with
`NX_SOURCE_URL=https://git.eden-emu.dev/<you>/BananaNative linux/appimage/build-appimage.sh ...`; else Prepare stops
with a download error (an existing pack still plays).

A new release can change the shader chain (`DMSH_VK_CHAIN`). The host still plays a pack's library of another version
when its ABI (`DMSH_VK_ABI`) is the host's, but the launcher shows such a pack as **Needs preparing again**, unless
the two versions are a row of `dm/gfx/vk_android/vka_known_transitions.tsv` (an update upstream checked to change
nothing visible; [android/SHADERS.md](../android/SHADERS.md), "Known transitions"). The AppImage carries that table, and
the launcher then shows the pack as **Ready to play** ("Shaders: version …, kept for …"). It reads the library's header
for that: the version, the game and the ABI. Nothing in the pack is changed (the APK moves the library to the new
version; the launcher does not), so an older AppImage still plays it too. Until a Prepare has downloaded the new
version's pack tools, the shaders such a library lacks are not built while playing (AppRun needs tools of the same
chain); **Prepare again** makes the new version's library.

### What the script does

`linux/appimage/build-appimage.sh [title ID ...]` builds `linux/build/appimage/BananaNative-<version>-aarch64.AppImage`
on an x86_64 PC (default: every game the Android app lists): one host with those games' profiles in `usr/bin` and a link
`nxhost_<title ID>` to it per game, a fallback SDL3 (`build-sdl3.sh`: X11 only, used where the system
has no `libSDL3.so.0`), and the launcher `AppRun`. It downloads `appimagetool` 1.9.1 and the aarch64 runtime (type2-runtime
20251108) from the AppImage project's GitHub releases on first use, pinned at the top of the script with the sha256 their
release pages list (bump: the version and that hash); the cached files are checked on every run and a mismatch stops the
build. fontTools (for `nintendo_ext.ttf`) is an exact version, a wheel, not hash-checked. It needs `rsvg-convert`.

    BananaNative-aarch64.AppImage <pack folder> [game file (.nup)]
    BananaNative-aarch64.AppImage                    (no argument, from a desktop) a game picker
    BananaNative-aarch64.AppImage --prepare <game file (.nup)>   make the game's pack with no window (below)
    BananaNative-aarch64.AppImage --games | --install | --list | --selftest [title ID]

Opened with no argument from a desktop (a double-click, no terminal), it shows the game window (`launcher.py`, PyQt6 from
the system): one card per game found (a pack, a `.nup` named `[<title ID>]`, or both) with what it needs next and the buttons
that apply: **Prepare** (makes the pack from the `.nup`, see below; it asks **Quick**, the code and the starter shaders in a few
minutes with the rest built while playing, or **Everything**, every shader first), **Play**, **Add to Steam**, and **Options**, the
options of that one game (`<title ID>.env`). A quick pack's card says how many shaders were built while playing and offers **Build
all shaders** (Everything) and **Prepare again (Quick)**. **Settings** holds the options of every game (`settings.env`). Both are lists of choices over the same
keys as `settings.env` (picture, frame rate cap, dynamic resolution and 3D resolution where the game's profile has them
(`drs_ctl`, `scene_arg`: Star Fox's arguments go to the host as `DM_GAME_ARGS_ADD`), frame
generation, overlay, window, RAM saver, shaders while playing, CPU policy, Gamescope's layer); saving edits the file in place and keeps its other
lines; **Edit the file...** opens it. Without PyQt6, or with `NX_ZENITY=1`, it shows a picker (zenity) instead: the prepared packs
found under `~/Games` and removable media (`pack.tsv`, 5 levels down) and those added with **Add a pack folder...**
(`~/.config/banananative/games.list`), and **Settings**, which opens `settings.env`. A game whose `.nup` is not found
asks for it once (`<title ID>.nup` remembers it). Errors show as a dialog there. `--games` prints what the picker
lists; `--install` writes menu entries to `~/.local/share/applications`: `BananaNative` (the picker) and one per game
with a host here, which Steam's **Add a Non-Steam Game** also lists (they carry the `PATH` below already).

The launcher reads the title ID from the pack's `pack.tsv`, looks for the `.nup` beside the pack or in `~/Games` when
none is given, keeps saves, caches and logs in `~/.local/share/banananative/<title ID>/` and reads settings from
`~/.config/banananative/settings.env`, then a console's file (`switch2.env` for Switch 2 titles, `0400…`; `switch.env`
for the others) and `<title ID>.env`, each winning over the one before (`KEY=VALUE`; a variable already in the
environment wins over them all). The game window's Settings and Options edit the first and the last; a game's
Options show a console's file's values as what every game has.
Its defaults: handheld mode at graphics scale 2, the RAM saver, a fixed texture cache limit of 2300 MiB on a system
with no swap and 12 GB or less, texture cache evictions on a 3 ms budget a frame, and Gamescope's Vulkan layer off
(`NX_GAMESCOPE_WSI=1` keeps it).

Shaders while playing (as on Android since 0.3.40, `android/SHADERS.md` "Shaders the library lacks"): **Prepare** asks **Quick** (the
game code only, a few minutes: `linux-pack.sh … --no-shaders`) or **Everything** (every shader first, 10-40 minutes). Quick is offered only for a game
the builder covers, Android's rule (`ShaderLibs.layerCovers`): a Switch 2 title (`0400…`) with shaders while playing on (no `NX_LAYER=0` or
`DM_VK_LAYER=0` in the environment, the game's options or Settings); any other game is prepared with every shader, and a pack of it without a
library is shown as needing its shaders, not as ready. The host writes
a request for every shader its pack lacks into `~/.local/share/banananative/<title ID>/temp/shader_layer/req` (`DM_VK_LAYER`) and
maps the layer library a build makes there; `layer_watch.py`, started by AppRun beside the host, runs `dm/gfx/tools/shader_layer.py`
on them while the game runs (one worker, nice 19, idle I/O class) and ends with the game (a batch in hand is stopped; its results
carry to the next build). A Quick Prepare also builds the game's starter list (`dm/games/<id>/shader_first.tsv`, `shader_seed.py` from the game file,
then `shader_layer.py`, both through `layer_watch.py --prepare`, under the same guards as while playing) before the game is ready: a game's first frames can need shaders whose work is skipped while they are
missing (Star Fox from the desktop, before this: five compute shaders missing in the first 30 s, then a black picture with sound for
the whole run). A pack with no library that has no starter shaders yet (one made elsewhere) gets them at its first start. Until a shader is built, what uses it is not drawn: things pop in
during the first minutes, and a little at each new place. Guards: the starter list's extraction and each batch start only with 500 MiB available (`NX_LAYER_MIN_MB`),
a running one stops below 250 (`NX_LAYER_STOP_MB`), the folder (without other versions' libraries) stays under 2 GiB (`NX_LAYER_MAX_MB`) and nothing
starts with 1 GiB or less free on the disk; one build at a time per game. The folder is `DM_VK_LAYER_DIR` when set (a relative one is under the pack; an absolute one belongs in one game's file, not in `settings.env` or a console's file, as a folder holds one game's shaders): the host, the builder, Prepare and the game window all use it. Prepare takes the same settings as a start: the environment, the game's file, its console's file (`switch.env` or `switch2.env`), `settings.env`. At Prepare a guard that stops the starter list never fails the Prepare: what is left is built while playing. When the tools themselves fail, the pack is kept and the window says so;
while playing an unchanged failure is tried again after 1 minute, doubled each time up to 16, and the game's card shows it. It needs `spirv-val`, `nice` and `ionice`, and pack tools of this AppImage's shader version, the translator wrapper among them (Prepare downloads them once; after an update, the earlier AppImage's
tools serve while the shader version is the same). When an update changed the shader version and its tools are not there yet, a quick pack's card says it needs
preparing again, not that it is ready. Prepare makes the new pack in a folder of its own beside the old one (`.<title ID>-prepare-…`) and puts it in its place at the end (`linux/appimage/pack_swap.py`): only the files the packer wrote into the old pack are deleted (and the
folders `shaders/v-…` and, for a game whose profile makes it write them, `ue_ui` and `scene_res`), anything else in it goes along. When
`packs/<title ID>` is a link, the new pack replaces the link; Prepare deletes nothing in the folder it led to (a relative `DM_VK_LAYER_DIR` there stays in use, through a link). To keep packs on an SD card, link the whole `packs` folder there. A start from Steam or with the pack's folder checks the same: a pack without a library starts only when something can build its shaders
(not with `NX_LAYER=0`, missing tools, or `NX_LAYER_MAX_MB=0` before any was built), else it says what to do. `NX_LAYER=0` (Settings ›
Shaders while playing) turns it off. The game window says how many shaders were built and offers **Build all shaders** (Prepare
with every shader) and **Prepare again (Quick)**. Measured on the Odin 2 (Mario Kart World 1.8.0, 2026-11-17, headless attract mode, 6 min after a Quick Prepare of 76 s): the starter list's
1,359 shaders seeded in 35 s, 2,013 shaders built in 15 batches while the game ran (none failed), the builder at most 189 MB, MemAvailable
never under 1.36 GiB; the scene was drawn from the first seconds and ran at its usual rate. Another such run (2026-11-21, after a Quick Prepare of
2 min 48 s that built the 1,359 starters first): 465 more shaders in 22 batches in 6 minutes, MemAvailable down to 373 MiB (no batch starts
under 500). Mario Tennis Fever's starter list takes
about 4 minutes (its shaders are in a 7.6 GB archive in the game file).

Memory: every game run writes a memory trace beside its log (`<log>.mem`, one line a second: free memory, the game's
memory and GPU memory, reads back from storage). A memory guard stops the game, and says why, when free memory (MemAvailable)
is below `NX_MEM_GUARD_MB` (default 300) **and** the game has drawn no frame for `NX_MEM_GUARD_STALL` seconds (default 20);
`NX_MEM_GUARD_MB=0` turns it off. Both are needed: Mario Kart World races normally with about 100 MiB free (its RAM saver
pages textures through storage) but keeps drawing, while Ocarina of Time's 3D world needed more memory than the Odin 2 has
and the device thrashed with no frame for minutes (once frozen until switched off, once ended by the kernel's OOM killer).

Gamescope's layer and display timing: the layer offers `VK_GOOGLE_display_timing`, and the host gives present times
through it wherever it is offered. On Turnip (Adreno 740 at its full 680 MHz clock; at a 475 MHz cap it worked) that
ended in a GPU fault at the 15th present (kernel: `a6xx_irq gpu fault`, `hangcheck recover`, task `vk-present`, once
a reboot of the device) or in the encoder thread hung inside the driver within seconds. With the same layer and no
present times: four clean runs, one a full race. So the Linux host does not use display timing unless
`NX_VK_DISPLAY_TIMING=1` (`vka_dev.c`), and with that the layer is safe to leave on; the launcher still turns it off by
default because that path has had far more hours and the layer gave no measurable frame rate here.
For Steam (Game Mode): press **Add to Steam** on a game's card in the game window (it is also offered when **Prepare**
ends), or run `BananaNative-aarch64.AppImage --steam [--close-steam] [title ID ...]` (every prepared game when no title ID
is given). It adds a non-Steam game named `<game> (BananaNative)` to Steam's `shortcuts.vdf` for every Steam user here,
with the launch options below already filled in; pressed again it updates that shortcut (after moving the AppImage or the
pack) and keeps its artwork. Steam must be closed while the file is written: the window offers to close it and starts it
again, and in Game Mode it asks you to switch to Desktop Mode. The file as it was is kept as
`shortcuts.vdf.bak-banananative`. By hand: add the AppImage as a non-Steam game with the launch options
`PATH=/usr/local/bin:/usr/bin:/bin %command% "<pack folder>"`. The `PATH` part matters where Steam starts non-Steam
games without one (seen on a SteamOS-like Ubuntu image): the AppImage runtime then finds no `fusermount` and ends
before the launcher runs, with nothing on screen. The launcher writes each start and the reason it stopped to
`~/.local/share/banananative/launcher.log`; a host that cannot open a window logs the display environment and ends
(`NX_NO_WINDOW_OK=1` runs on without a picture).

## CPU governor helper

With the `ondemand` governor a core's clock rises only past 95 % load. The host's replay thread waits for the rest of
the frame every frame, shows about 70 % load, and the clock settles near 70 % of its maximum.
`sudo sh linux/tools/install-governor-helper.sh` (also in the AppImage under `usr/share/banananative/`) installs
`/usr/local/sbin/banananative-governor` and a sudoers rule for its `on [schedutil|performance]` and `off` only. The
launcher then switches the CPU clusters while a game runs (`NX_GOVERNOR=schedutil`, the default, `performance` or `0`),
and a root watcher the helper leaves behind puts back what they had once no host runs (Steam's "Exit game" kills the
launcher with the game, so the launcher cannot).

Mario Kart World on an Odin 2, one scripted race each, calm scene / start grid with 24 karts: `ondemand` 37 / 24 fps,
`schedutil` 36 / 29, `performance` 45 / 30 from a cool device. `performance` wins for a few minutes; in real play with
the charger in, the hottest CPU sensor reached 95 °C and the frame rate was back near `ondemand`'s, so `schedutil` is
the default. These runs differ in device temperature by more than the governors differ, so treat the ranking as
provisional. `ondemand` with `up_threshold` 60 was no better (33 / 26). The GPU's governor is left alone
(`performance` there: no frame time, only heat). Pinning the replay thread to the fastest core: 2-4 % with `ondemand`,
nothing with `performance`. The kernel here has no `CONFIG_UCLAMP_TASK`, so a per-thread clock floor is not possible.
