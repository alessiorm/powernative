# Banana Native: license notice for the Android build

The repository as a whole is **GPL-3.0-or-later** ([LICENSE](../LICENSE), summary in [NOTICE](../NOTICE)); this file lists the parts in detail.

Banana Native (the Android launcher in `android/app` and the host it builds, `libnxhost.so`) is based on [nxnative](https://github.com/seedds/nxnative) by seedds,
which is MIT-licensed ([LICENSES/MIT-upstream.txt](../LICENSES/MIT-upstream.txt)).

**The Android build that includes LSFG is GPL-3.0-or-later.** By default the host links Lossless Scaling frame generation, a C port of
[Eden](https://git.eden-emu.dev/eden-emu/eden)'s implementation (itself based on [lsfg-vk](https://github.com/PancakeTAS/lsfg-vk)), in
[`dm/gfx/vk_android/lsfg`](../dm/gfx/vk_android/lsfg/LICENSE.md), licensed GPL-3.0-or-later. To support Lossless Scaling 4 DLLs that ship DXBC
compute shaders without precompiled FP16 SPIR-V twins, it also links [`dm/gfx/vk_android/lsfg/dxbc`](../dm/gfx/vk_android/lsfg/dxbc/LICENSE.md), an
unmodified copy of [GameNative/dxbc](https://github.com/GameNative/dxbc) at commit `78ab59a8aaeb43cd1b0a5e91ba86722433a10b78` (a standalone
extraction of [DXVK](https://github.com/doitsujin/dxvk) 2.6.2 under the zlib/libpng license, Copyright 2017–2023 Philip Rebohle, Joshua Ashton,
Robin Kertels, Jeffrey Ellison) together with its bundled Khronos SPIR-V headers (`spirv.hpp` and `GLSL.std.450.h`, Copyright 2014–2024 The Khronos
Group Inc., MIT-style Khronos license preserved in each header), through the thin GPL-3.0-or-later bridge `lsfg_dxbc.{h,cpp}`. An APK or
`libnxhost.so` built with it is therefore distributed as a
whole under the GNU General Public License, version 3 or later ([COPYING](../dm/gfx/vk_android/lsfg/COPYING)); whoever passes such an APK on must offer its
complete source (this repository at the commit in the build tag). The MIT files keep their MIT license on their own; the rest of nxnative (the Mac and iPhone
builds) stays MIT. `./gradlew apk -PnxLsfg=false` builds an APK without LSFG or `dxbc`; it is still GPL-3.0-or-later as a whole when it carries the on-device packer, whose translator is GPL too (below).

**LSFG 4.0 is GPL-3.0-only.** `libnxlsfg4.so` is [LSFG4-VK](https://github.com/AreChen/LSFG4-VK) by AreChen, in [`dm/third_party/lsfg4-vk`](../dm/third_party/lsfg4-vk/README.md), changed only to run independent passes side by side
([LICENSE](../dm/third_party/lsfg4-vk/LICENSE), [NOTICE.md](../dm/third_party/lsfg4-vk/NOTICE.md): with DXVK's DXBC translator under the zlib license and PicoSHA2 under MIT), and its glue in
`dm/gfx/vk_android/lsfg4`. An APK that carries it is therefore passed on under version 3 of the GPL. `-PnxLsfg=false` leaves it out too. The model and its shaders come
from the user's own `Lossless.dll` at run time.

The in-host online services link [Mbed TLS 4.3.0 and its bundled TF-PSA-Crypto](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-4.3.0) under the Apache-2.0 option and [nghttp2 1.71.0](https://github.com/nghttp2/nghttp2/releases/tag/v1.71.0) under MIT. The release archives verified by `scripts/fetch_online_deps.py` carry their license and copyright notices.

**nxnative shader keys.** The `vk_prewarm_compute.tsv` and `vk_prewarm_graphics.tsv` tables adapt [nxnative](https://github.com/seedds/nxnative) manifests under the [MIT license](../LICENSE). Copyright (c) 2026 seedds. Each table identifies the original manifest by commit and SHA-256. Banana Native normalizes and deduplicates compute keys, filters them against the local shader map and restricts them to matching main builds. Graphics tables group captured vertex and pixel pairs by sample count and alpha-to-coverage. The host checks both stages against the loaded game library.

**Asterwake pipeline recipes.** Builds containing the [adapted tables](PREWARM-NOTICE.txt) are distributed under [GPL-3.0-or-later](../dm/gfx/vk_android/lsfg/COPYING) even if LSFG and the packer are disabled. Provide the complete corresponding source for the distributed build, including the editable tables, generator and build scripts, alongside the binaries. The APK carries the notices under `assets/notices/prewarm`.

**The shader translator is GPL-3.0-or-later as a whole.** It translates Switch 2 task and mesh programs with
[`InstEmitAmpereMesh.cs`](../dm/third_party/ryujinx/src/Ryujinx.Graphics.Shader/Instructions/InstEmitAmpereMesh.cs), ported from
[switch2mac](https://github.com/azmasm/switch2mac)'s `nx2_lower` (from [Eglantine](https://github.com/djihads80/eglantine)), GPL-3.0-or-later
([COPYING.GPL-3.0](../dm/third_party/ryujinx/COPYING.GPL-3.0)). The on-phone translator `libdmsh_xlate.so` and the Mac `dmsh_xlate_bin` are built with it, so
they are combined works under the GPL (see [dm/third_party/ryujinx/README.md](../dm/third_party/ryujinx/README.md)); the shader libraries they produce are the
games' own shaders translated, not part of this code. The other translator files keep their MIT license. Every APK that carries the on-device packer (`libdmsh_xlate.so`) is
therefore a GPL-3.0-or-later work whatever `nxLsfg` says, and the Mac and iPhone builds stay MIT only as apps: the committed translator `dm/gfx/tools/dmsh_xlate_bin` they run to
build shader libraries is the same GPL combined work.

**Mesh draws through compute are GPL-3.0-or-later.** On a device without `VK_EXT_mesh_shader` the host draws NVN2 task and mesh programs through compute with
[`dm/gfx/vk_android/vka_memu.c`](../dm/gfx/vk_android/vka_memu.c), `vka_memu_spv.c`, `vka_memu_draw.inc`, `vka_memu_abi.h` and the passes in `memu/`, after
[Hokkaido](https://github.com/pavelgajdo/Hokkaido)'s compute mesh emulation (GPL-3.0-or-later; its #569 and #642), so every `libnxhost.so` is a GPL-3.0-or-later work as a whole.

File-backed memory pools (the launcher's per-game **RAM saver (uses storage)**, `DM_MEM_FILEBACK`) come from [Anka Native](https://github.com/EddizEge/AnkaNative)
v0.2.2 by EddizEge (MIT, "Copyright (c) 2026 EddizEge" with the MIT permission notice in [LICENSES/MIT-upstream.txt](../LICENSES/MIT-upstream.txt)): `dm/gfx/vk_android/vka_fileback.h` and its test
`dm/host/tests/t_android_fileback.c` as they were there, the "File-backed pools" part of `dm/gfx/vk_android/vka_mem.c` with its hook in `dm/gfx/nvn/hle_nvn.c`, and the
"Shader-code pools" part of `dm/gfx/nvn/hle_nvn.c` (`DM_VK_PLACE_SHADER_POOLS`, `DM_VK_SHPOOL_LOG`, `nvn_shader_code_readable`) with its hooks in the same file, fitted to
this host (here the default for every game on Android). Thanks to them.

Some fixes follow other projects' findings without copying their code: [kartnative](https://github.com/pahorema/kartnative) by pahorema (MIT) for
GPU-written sparse textures (`dm/gfx/vk_android/vka_tex.c`) and the per-primitive header of mesh programs (`dm/gfx/tools/shader_split.py`), and
[switch2mac](https://github.com/azmasm/switch2mac) by azmasm (MIT outside `nx2_lower`) for the SPIR-V mesh entry points marked in the translator.. The translator's handling of
atomics in `AstOptimizer.cs`, of else-ifs for SPIR-V and of TMML's negative LOD, and the Android gather bias, follow
[nx2android](https://github.com/shirai91/nx2android) by Tung Pham (MIT, as nxnative: "Copyright (c) 2026 seedds" and the MIT permission notice in
[LICENSES/MIT-upstream.txt](../LICENSES/MIT-upstream.txt)), with the TMML finding from yuzu #10234 (no yuzu code); the changes are listed in
[dm/third_party/ryujinx/README.md](../dm/third_party/ryujinx/README.md). Thanks to them.
Mewgenics' RAM saver (`dm/host/android/mewg_ram.c`) follows [Ounce2NX](https://github.com/traumzip/Ounce2NX) by traumzip (MIT) in two ideas, with none of its code: the load buffer is dead after the unpack, and cold data can leave RAM. Thanks to them.

The launcher's gate on adb control commands (`AdbControl.java`, Settings › ADB control in `MainActivity.java` and `Prefs.java`) is ported from
[Anka Native](https://github.com/EddizEge/AnkaNative) 0.2.2 by EddizEge (MIT: "Copyright (c) 2026 seedds", "Copyright (c) 2026 EddizEge" and the MIT permission notice
in [LICENSES/MIT-upstream.txt](../LICENSES/MIT-upstream.txt)). Thanks to them.

The texture pool's read reports (`DM_VK_POOL_FB`: `vka_spv_pool_fb` in `dm/gfx/vk_android/vka_spvpatch.c`, "Texture pool reads" in `vka_tex.c`) follow the design of
[Anka Native](https://github.com/EddizEge/AnkaNative) 0.2.2's texture-use feedback by EddizEge (MIT: "Copyright (c) 2026 seedds", "Copyright (c) 2026 EddizEge" and the MIT
permission notice in [LICENSES/MIT-upstream.txt](../LICENSES/MIT-upstream.txt)): a bit per texture ID set before each read of the pool, the bitmap copied out and cleared at each submission's end. Written
anew for this host, which rewrites the modules at pipeline time instead of in the shader library. Thanks to them.

The on-device packer's Python home (`assets/pack/python.zip`) carries, besides the [CPython](https://www.python.org/) Android build (PSF License),
[Capstone](https://www.capstone-engine.org/) 5.0.9 (BSD-3-Clause) and [python-lz4](https://github.com/python-lz4/python-lz4) 4.4.5 (BSD-3-Clause, with LZ4's BSD-2-Clause
sources). Three of CPython's own modules are built again from their sources, optimized (`android/ondevice/build.sh`): `_zstd` with
[Zstandard](https://github.com/facebook/zstd) 1.6.0 (BSD), `_lzma` with [XZ Utils](https://tukaani.org/xz/)' liblzma 5.4.6 (public domain) and `_sha2` with
[HACL*](https://github.com/hacl-star/hacl-star)'s SHA-2 (MIT), as python.org's build has them. Since 0.2.2 the APK also carries `lib/arm64-v8a/libzbicdec.so`, which decodes the ZBIC segments of system 22.0.0+ modules for the packer's
`dm/tools/nso.py`: [Zstandard](https://github.com/facebook/zstd) 1.6.0's decoder by Meta (BSD; zstd is BSD or GPL-2.0, the BSD terms are taken), unmodified, with
an independent reader of ZBIC's entropy tables and the ZBIC frame magic (MIT, Banana Native), written from a description of the format with no code from any other
ZBIC implementation ([dm/third_party/zstd-zbic](../dm/third_party/zstd-zbic/README.md), zstd's licence in its `LICENSE`). Thanks to
[Atmosphère](https://github.com/Atmosphere-NX/Atmosphere) and Yannik Marchand's [zbic](https://github.com/kinnay/zbic) for discovering and documenting the format.
On a PC or Mac the packer may instead use the zbic package from PyPI (GPL-2.0), which the user installs (`android/environment.yml` lists it); it is not in the APK.

The Upscaler choice **SGSR 1** (`DM_VK_NDSR=4`) runs Qualcomm's [Snapdragon Game Super Resolution 1](https://github.com/SnapdragonStudios/snapdragon-gsr),
ported to a compute shader in [`dm/gfx/vk_android/sgsr/ndsr_sgsr.comp`](../dm/gfx/vk_android/sgsr/ndsr_sgsr.comp) and built into the host as SPIR-V
(`dm/gfx/vk_android/vka_ndsr_sgsr.h`); the Screen scaling choice **SGSR 1** (`DM_VK_PRESENT_SCALE=sgsr1`) runs the same filter as the fragment shader
[`sgsr/present_sgsr.frag`](../dm/gfx/vk_android/sgsr/present_sgsr.frag) (`dm/gfx/vk_android/vka_present_scale.h`). The filter is in `sgsr/sgsr1.h` and `sgsr/sgsr1_body.h`, which both include. Under the BSD 3-Clause License:

> Copyright (c) 2023, Qualcomm Innovation Center, Inc. All rights reserved.
>
> Redistribution and use in source and binary forms, with or without modification, are permitted provided that the following conditions are met:
>
> 1. Redistributions of source code must retain the above copyright notice, this list of conditions and the following disclaimer.
> 2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following disclaimer in the documentation
>    and/or other materials provided with the distribution.
> 3. Neither the name of the copyright holder nor the names of its contributors may be used to endorse or promote products derived from this software
>    without specific prior written permission.
>
> THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
> IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
> LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE
> GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
> LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

The shader file itself carries Qualcomm's 2025 header of the file it was ported from (`sgsr1_shader_mobile_edge_direction.frag`, SPDX-License-Identifier: BSD-3-Clause). Thanks to them.

The Vulkan replay's stand-in for NVN2's DLSS (`dm/gfx/vk_android/vka_dlss.c`) runs Qualcomm's [Snapdragon Game Super Resolution 2](https://github.com/SnapdragonStudios/snapdragon-gsr)
(GSR2) 3-pass shaders, adapted to compute passes in [`dm/gfx/vk_android/gsr2`](../dm/gfx/vk_android/gsr2/LICENSE) and compiled into the host (`gsr2/vka_gsr2_spv.h`):
Copyright (c) 2023-2024, Qualcomm Innovation Center, Inc. All rights reserved, under the BSD-3-Clause license, whose full text, conditions and disclaimer are in
[`dm/gfx/vk_android/gsr2/LICENSE`](../dm/gfx/vk_android/gsr2/LICENSE) and apply to the shaders in source and binary form. Its FSR 1 mode uses AMD's FidelityFX FSR 1
headers (MIT, [dm/third_party/fidelityfx-fsr1](../dm/third_party/fidelityfx-fsr1/LICENSE.txt)), as the present's FSR 1 does. Its FSR 3.1 mode (`vka_fsr3.c`) runs AMD FidelityFX
Super Resolution 3.1's upscaler passes from the FidelityFX SDK 1.1.4, compiled to SPIR-V (`dm/gfx/vk_android/fsr3/*.h`): Copyright (c) Advanced Micro Devices, Inc., under the MIT
license in [dm/third_party/fidelityfx-fsr3](../dm/third_party/fidelityfx-fsr3/LICENSE.txt).

`Lossless.dll` belongs to Lossless Scaling (proprietary, sold separately). Neither the DLL nor any SPIR-V translated from it is ever in this repository or in an APK: the user supplies their own local copy, which the
launcher finds on the phone or lets the user pick and copies into the app's private files, and DXBC shaders from Lossless Scaling 4 are translated in memory on load.

Custom GPU drivers are never in this repository or in an APK either. The launcher's **Download…** (`DriverFetch.java`) fetches a driver zip only when the user
taps it, from the public GitHub release pages of [MrPurple666/purple-turnip](https://github.com/MrPurple666/purple-turnip),
[K11MCH1/AdrenoToolsDrivers](https://github.com/K11MCH1/AdrenoToolsDrivers), [whitebelyash/freedreno_turnip-CI](https://github.com/whitebelyash/freedreno_turnip-CI),
[Weab-chan/freedreno_turnip-CI](https://github.com/Weab-chan/freedreno_turnip-CI), [crueter/GameHub-8Elite-Drivers](https://github.com/crueter/GameHub-8Elite-Drivers)
and [StevenMXZ/Adreno-Tools-Drivers](https://github.com/StevenMXZ/Adreno-Tools-Drivers);
thanks to their authors. Each download keeps its own licence: Mesa's Turnip driver is MIT-licensed, Qualcomm's Adreno driver binaries are proprietary.

Switch files (`.nsp`, `.xci`) are read by `libnx_extract.so` ([`dm/tools/nx_extract_android`](../dm/tools/nx_extract_android/build.sh), when the stage has it): the repository's
`nx_extract` with [LibHac](https://github.com/Thealexbarney/LibHac) by Alex Barney (MIT), compiled with .NET NativeAOT (the .NET runtime is MIT), and
[OpenSSL](https://www.openssl.org/) 3 (`libssl.so`, `libcrypto.so`, Apache-2.0, [its license](https://www.openssl.org/source/license.html)), which .NET's crypto uses on
Android. No keys are in this repository or in an APK: the user imports their own `prod.keys` (and `title.keys`), which the app keeps in its private storage only.

**The optional Mario Kart World camera and 2D layer aspect (`dm/host/android/mkw_wide.c`, with the five gates in `dm/games/0400C3F00006E000/patches.py`) is GPL-3.0-or-later.**
The sites (the camera aspect stores, DrawInfo's projection getter calls and the rows read of 1.8.0) and the idea of widening a view's aspect where it is stored and keeping the 2D layer in the middle 16:9 come from adriadam10's [mkw-recomp](https://github.com/adriadam10/mkw-recomp) (MIT; `recomp/patches-mkw-180.txt`, `runtime/core/boot/patches.c`). The Android file re-expresses them as host callbacks on rewriter gates (the original instruction of a site is a branch in two cases, so the gates sit on the instruction before it), keeps the game's frame 16:9 and adds the vertical field-of-view correction for pictures narrower than 16:9. It lives under `dm/host/android/` so the Mac and iPhone builds do not include it.

**The optional Ocarina of Time camera and 2D layer aspect (`dm/host/android/oot_wide.c`, with the eight gates in `dm/games/0400486024DEC000/patches.py`) is GPL-3.0-or-later.**
The camera, HUD, movie and save picture sites (the UI, movie and matrix sites are Ivan0xFF's, the save picture and the narrow-screen HUD Hookshot's own) and the idea of replacing the 16:9 ratio where the projection is read come from Jbuck7's GameBanana mod 737495 (Ocarina of Time 1.1.1 ultrawide), carried to the
NX2navi patch list `patches-v111.txt` by Ivan0xFF (MIT) and to [`nx2/oot_wide.py`](https://github.com/NotRexed/Hookshot) of Hookshot by NotRexed (GPL-3.0). The Android file re-expresses
them as host callbacks on rewriter gates and adds the vertical field-of-view correction for pictures narrower than 16:9. It lives under `dm/host/android/` so the Mac and iPhone builds do not include it.

**The optional Donkey Kong Bananza camera and 2D layer aspect (`dm/host/android/dkb_wide.c`, with its gates in `dm/games/040074A01BF12000/patches.py`) is GPL-3.0-or-later.**
The idea of changing the scene camera's aspect and of scaling the UI projection where it is copied into the draw info (two of their four sites, `main+0x45f9dc` and `main+0x803c94`, are the layout projection setups gated here) come from the `dkbwide` patch set of Lucas-blip-png's
[dkb-pc-recomp](https://github.com/Lucas-blip-png/dkb-pc-recomp) (`recomp/patches-dkb458752.txt`, GPL-3.0). The Android file re-expresses them as host callbacks on rewriter gates, reads the camera's
values where the game uses them, squeezes the UI into the middle of the unchanged 16:9 frame instead of widening it, and adds the vertical field-of-view correction for pictures narrower than 16:9.
It lives under `dm/host/android/` so the Mac and iPhone builds do not include it. The shared parts of both games' callbacks are in `dm/host/android/wide_shape.h`.

**The optional Mario Tennis Fever camera and 2D layer aspect (`dm/host/android/mtf_wide.c`, with its gates in `dm/games/0400D4201C6EA000/patches.py`) is GPL-3.0-or-later**, as it
builds on the shared `dm/host/android/wide_shape.h`. Its game sites (the display layout setter's aspect store, the camera's fovy loads and the layout projection setup) were found by
disassembly of the game's own `nro0` here. Its two nn::ui2d sites and the full-canvas pane rule are those of the Mario Kart World file above (the same SDK code), whose idea comes from
adriadam10's [mkw-recomp](https://github.com/adriadam10/mkw-recomp) (MIT). It lives under `dm/host/android/` so the Mac and iPhone builds do not include it.

**The optional Pokopia world-camera correction is GPL-3.0-or-later.**
[`dm/host/android/pkp_aspect.c`](../dm/host/android/pkp_aspect.c) adapts the camera/FOV handling in
[`runtime/games/pkp/render/pkp_aspect.cpp`](https://github.com/Dittobyte/Recompia/blob/75dae2f2ccdada74e6b8ba12ea7de30560a84221/runtime/games/pkp/render/pkp_aspect.cpp)
from Recompia revision `75dae2f2ccdada74e6b8ba12ea7de30560a84221`, whose file carries `SPDX-License-Identifier: GPL-3.0-or-later`.
The Android adaptation keeps the game's original aspect field and corrects its completed projection. The GPL implementation lives under
`dm/host/android/` so the Mac and iPhone host builds do not include it; the MIT files retain their own license.

## Additional Android dependencies and source credits

- AV1 playback uses [dav1d](https://code.videolan.org/videolan/dav1d) ([notice](../dm/third_party/dav1d/COPYING)), copyright © 2018–2025 VideoLAN and dav1d authors.
- VP8 and VP9 decoding uses [libvpx](https://chromium.googlesource.com/webm/libvpx) ([notice](../dm/third_party/libvpx/LICENSE)), copyright (c) 2010 The WebM Project authors.
  See also the [patent grant](../dm/third_party/libvpx/PATENTS).
- Vorbis audio uses [stb_vorbis](https://github.com/nothings/stb) ([notice](../dm/third_party/stb_vorbis/LICENSE)), copyright (c) 2017 Sean Barrett.
- Shader library decompression uses [Zstandard](https://github.com/facebook/zstd) ([notice](../dm/third_party/zstd/LICENSE)), copyright (c) Meta Platforms, Inc. and affiliates.
- Custom GPU driver loading uses [libadrenotools](https://github.com/bylaws/libadrenotools) ([notice](../dm/third_party/libadrenotools/LICENSE)) and
  [liblinkernsbypass](https://github.com/bylaws/liblinkernsbypass) ([notice](../dm/third_party/libadrenotools/lib/linkernsbypass/LICENSE)), copyright (c) 2021 Billy Laws.
- The Vulkan backend builds with [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) ([notice](../dm/third_party/vulkan-headers/LICENSE.md)), copyright 2015–2026 The Khronos Group Inc.
- The fallback font uses subsets from [Noto](https://github.com/notofonts) ([notice](../dm/third_party/fonts/OFL.txt)), copyright 2022 The Noto Project Authors.
- The shader translator adapts vertex counter lowering from [MacNativeGames](https://github.com/ly05010419/MacNativeGames) ([notice](../dm/third_party/macnativegames/LICENSE)),
  copyright (c) 2026 MacNativeGames contributors.
- [Swap2-Native contributors](../LICENSE) provided the design and code for
  [Vulkan occlusion queries](../dm/gfx/vk_android/vka_exec.c), copyright (c) 2026 Swap2-Native contributors.
- [NVN texture layout](../dm/gfx/nvn/nvn_tex.c) adapts the algorithm from
  [deko3d](https://github.com/devkitPro/deko3d) in `source/dk_image.cpp`, copyright (C) 2018–2020 fincs (zlib).
- [nvn.h](../dm/gfx/nvn/include/nvn.h) carries the MIT notice of h1k421, copyright (c) 2020.

## On-device shader tools

The [Android translator](../dm/gfx/tools/dmsh_xlate_android/dmsh_xlate_android.csproj) builds
`libdmsh_xlate.so` with [.NET 10 NativeAOT](https://github.com/dotnet/runtime/tree/release/10.0)
([runtime license](https://github.com/dotnet/runtime/blob/release/10.0/LICENSE.TXT) and
[third-party notices](https://github.com/dotnet/runtime/blob/release/10.0/THIRD-PARTY-NOTICES.TXT)).

The [on-device packer](ondevice/build.sh) includes Khronos’ `libSPIRV-Tools-shared.so` for shader validation.
The [validator build](../dm/gfx/tools/dmsh_xlate_android/build_spirv_tools.sh) defaults to `vulkan-sdk-1.4.370.0`
for both [SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools/tree/vulkan-sdk-1.4.370.0)
([license](https://github.com/KhronosGroup/SPIRV-Tools/blob/vulkan-sdk-1.4.370.0/LICENSE)) and
[SPIRV-Headers](https://github.com/KhronosGroup/SPIRV-Headers/tree/vulkan-sdk-1.4.370.0)
([license](https://github.com/KhronosGroup/SPIRV-Headers/blob/vulkan-sdk-1.4.370.0/LICENSE)).

## Peanuts Native ports

The Android mod converter adapts [ModPort, Sarc, Bntx, Msbt and ModImporter’s add-on detection](https://github.com/igawa6/peanuts-native/tree/d7a7f797d78df3be0c2b308fe1651712bc3f6c9b/android/app/src/main/java/dev/peanuts/mods),
[the IPS, IPS32 and IPSwitch readers](https://github.com/igawa6/peanuts-native/blob/d7a7f797d78df3be0c2b308fe1651712bc3f6c9b/dm/tools/ips.py)
and [davdxpx’s CTGP Deluxe track replacement recipe](https://github.com/igawa6/peanuts-native/blob/d7a7f797d78df3be0c2b308fe1651712bc3f6c9b/dm/games/0100152000022000/mod_ports/ctgpdx.tsv)
from Peanuts Native, revision `d7a7f797d78df3be0c2b308fe1651712bc3f6c9b`, under [that revision’s MIT license](https://github.com/igawa6/peanuts-native/blob/d7a7f797d78df3be0c2b308fe1651712bc3f6c9b/LICENSE)
([license text](../LICENSE)). Credit to davdxpx, igawa6 and the Peanuts Native contributors. CTGP Deluxe is by the [CTGP Deluxe team](https://www.ctgpdx.com/).
Players supply their own mod files and game data.

Banana Native incorporates game profiles, preparation tools, host fixes and graphics changes from
[Peanuts Native](https://github.com/igawa6/peanuts-native). The links below point to representative
upstream commits for the names recorded in the source and port histories. Individual port commits
record their sources in `Upstream-commit` trailers.

- [Allanaire Tapion](https://github.com/igawa6/peanuts-native/commit/7e25fe9325a6e6186dd2f7ab0b7c78c580ee5af4)
- [Alliance-Sky and Musaddik Temkar](https://github.com/igawa6/peanuts-native/commit/9f3dc477df73366bf785896f12b2f3b66e62a858)
- [darth0n3](https://github.com/igawa6/peanuts-native/commit/b71e01175b477f0a119d53f4cfc8d20a2dd8f629)
- [Eduard Golub](https://github.com/igawa6/peanuts-native/commit/5dfc7878e00f12929746f96d48ff1c3d090d6843)
- [Filip722](https://github.com/igawa6/peanuts-native/commit/19f041a8f6b786c7a9bf978a4bfb06e49140a008)
- [g0giberry](https://github.com/igawa6/peanuts-native/commit/9c7526fa3fe8cdaed6ac291ec193b6f380cd0b68)
- [GJR787878](https://github.com/igawa6/peanuts-native/commit/35e8670ab91a1642c28d00ace674af97e40fb54e)
- [Greg](https://github.com/igawa6/peanuts-native/commit/ddbcf6e5fe545cad3bd71392b59cde4be7de7e37)
- [huangwenjun0802-dotcom](https://github.com/igawa6/peanuts-native/commit/154e31cd4adef6840d9277d7e66c5e96ce339eff)
- [igawa6](https://github.com/igawa6/peanuts-native/commit/92b169baf5987b94aaecae4af7485d15317c037a)
- [intermission88](https://github.com/igawa6/peanuts-native/commit/e1f5966d8f1e14b93b87e093952d48947e92fb98)
- [Kyler](https://github.com/igawa6/peanuts-native/commit/f12c8aff987a565d5b1ef63cc01caf4485faa714)
- [KylerN45](https://github.com/igawa6/peanuts-native/commit/2e35ee8e853bfe87fff9a8becd24f62fe3588833)
- [NeeKinG-bot](https://github.com/igawa6/peanuts-native/commit/26913c04ee2917d60ccc1fed5f2d7c63d81ab17a)
- [Ross Messing](https://github.com/igawa6/peanuts-native/commit/a226cb5bce97d94647e88700aa55a40c4663fd24)
- [SennNova and 𝕏0L0™](https://github.com/igawa6/peanuts-native/commit/1c2588bd1725233dec21ab756310d24711451d5b)
- [tapionallanaire](https://github.com/igawa6/peanuts-native/commit/296767a798a65b4db4895fbc259177f84912c656)
- [zeedif](https://github.com/igawa6/peanuts-native/commit/4b4560210625e72541412ddf34b827f33ba2c7bc)
