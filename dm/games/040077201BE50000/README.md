# Kirby Air Riders (`040077201BE50000`)

A Switch 2 game: update v458752 (display version 1.3.3), SDK 20.5.26 built for the Switch 2 (`Ounce`), NVN2. The engine's namespace is `phx`, its platform layer `Aurora` (`WindApplication`); PhysX 5.2 and NPLN for online play. Modules `main`, `subsdk0` (CUDA), `sdk`; `subsdk1` (NGX) is shipped but `main` imports nothing from it. **Plays on the Mac** (M4 Pro, 48 GB): title, attract mode, menus, a lesson and Air Ride races from start to the results screen, on Floria Fields and other courses (the course is random), with scripted input and sound on. It holds 57 to 60 fps in races after the first run, at about 10 GB resident. No IPA has been built, and a player has not yet played it through a window on this build.

**Android (current).** Update v458752 completed four-lap Top Ride races on Flower in Docked and Handheld on an AYN Thor with PurpleVK T30, Strong RAM saver, and a test Vulkan library with the mixed texture-handle arrays repaired. After the opening load, the measured race windows were about 8–11 fps docked and 11–20 fps handheld, with draws still waiting for background pipeline compiles. The Qualcomm system driver ran the opening at about 6 fps and Android killed later runs for memory pressure. Turnip v27.0.0-R3 ran the opening at about 19 fps and lost the device while loading the first lesson. The profile remains in bring-up.

**Android pipeline preparation (current, 2026-12-20).** The v458752 table contains 1,984 compute and 1,821 graphics recipes. Six graphics records require static vertex input. The [Asterwake recipes](vk_prewarm.tsv) passed offline checks. Startup time, memory use and stutter on the system driver and Turnip remain unmeasured.

## What it needs

| Setting | Where | Why |
|---|---|---|
| `mem_alias 0x400000000`, `mem_reserve 0x550000000`, `mem_stack 0x10000000`, `app_pool 0x240000000` | [`game.tsv`](game.tsv) | the Switch 2's 9 GB. The alias region mapped up to +13.78 GB of its 16 GB, 5.0 GB at most at once, through a race; about 10 GB resident, 4.5 GB of it allocated on the GPU |
| `sys_resource 0x2000000` | `game.tsv` | the NPDM declares 32 MB, so virtual address memory is on |
| `modules main subsdk0 sdk` | `game.tsv` | `main` imports 49 `cu*` functions from `subsdk0` (CUDA), nothing from `subsdk1` (NGX) |
| `romfs_marker Asset/assets.cat` | `game.tsv` | the archives' catalog |
| `shader_groups /Asset/=shader /Bin/=shader` | `game.tsv` | where the shaders are |
| `tex_flush_upload`, `tex_dirty_upload` | `game.tsv` | textures the CPU fills while the game plays, without an NVN call over the texels: without them some props and panels are magenta (all-zero ASTC blocks). Binding `game`: no general rule tells a texture written this way from one a shader writes, whose content an upload would replace ([`tex_flush_upload`](../README.md)) |

There is no game-specific patch, and only v458752's build row: the base game, v0, has not been run. The binding of this bring-up is `build` only for that row.

## Files

- A NUP container of 41.8 GB: a base package (v0) and an update package (v458752), each a whole RomFS of 19.5 and 19.8 GB. Packing takes about 6 minutes.
- The RomFS: `Asset/assets_a000.dat` (16.6 GB) and `assets_b000.dat`, with their catalog `assets.cat`; `Asset.Streaming/` (`C93975A2MV.bin`, 4 GB, and 611 `.soundstream` files); `Bin/` (a schema, a config, the upscaler `Nvn2-upper_left.ndsr` and the NRO `Module/EffectScript.nro`); `startup.dat`.
- `assets_a000.dat` holds 194,045 zstd frames, 36.5 GB decoded, of flatbuffers tagged at +4 (`PMAP`, `PMTR`, `PANM`, `PMSH`, `PSND`, `PEFF`, ...).

## Shaders

27,568 in [`shader_map.tsv`](shader_map.tsv): 13,078 pixel, 8,092 compute, 6,322 vertex, 76 geometry. All of them translate. A build takes about 25 minutes on an M4 Pro and 33 GB. See [PMAP records in phx's PDAT archives](../../../docs/reference/shaders.md#pmap-records-in-phxs-pdat-archives).

## The picture

- Android profiling (current, 2026-12-21, AYN Thor, Turnip 27.0 R3, RT off). With graphics scale 1 in both runs, Docked gave 17.7–18.1 game FPS and Handheld settled at 60. The Docked NDSR dispatch `8e1f2bfeed153d12` took 50.38–52.56 ms (11 samples, median 51.38 ms, 864 workgroups). Both textures use `VK_FORMAT_A2B10G10R10_UNORM_PACK32`. Typed RGB10A2 SGSR 1 with the result squared matched the Lessons prompt and ran near 60 FPS on the title. Linear output washed out the background. FSR 1 with RCAS also rendered the prompt.
- Resolved (2026-12-22, AYN Thor, RT off). On the system driver (512.676) frame reports stopped at compute `cd8d33894e50ac08` while the compilation thread stayed busy, even with optimization disabled; Turnip 27.0 R3 compiled it and advanced to frame 1964. The shader has 6,283 if-blocks that each assign one value; flattening them into selects on Qualcomm drivers before 512.800 gets the game past it on the system driver. This shader is separate from the neural upscaler.
- Turning lesson (current, same device). The network changes to `c57885ca6ff0327e` at 640×360 to 1920×1080. The first run with this network left native hung on Turnip. SGSR reached the moving demonstration at 35–37 FPS. The center panel went black near the end of the demonstration and stayed black across mode changes. The system driver rendered the first SGSR frames but stopped progressing on the loading screen. Both issues remain open.

The 3D renders at 1536x864, with the swap chain 2560x1440 and the window crop 1920x1080: shots of the swap chain hold the picture in their top-left three quarters. Lessons play a short movie of the real game, which is a reference for how a scene should look.

On Android the game consumes operation-mode and graphics-scale notifications and switches its visible crop between **Docked (1080p)** and **Handheld (720p)** while running. The two `graphics_scale` rows expose those modes in the launcher and the in-game Display panel. On PurpleVK T30 the title sequence held about 60 fps in Handheld before and after the switch. Docked ran at about 18 fps and dispatched the neural upscaler. The phone's Vulkan swapchain stays at the phone surface size.

Moving objects get their ambient light from eight values per object in a storage buffer (record size 128 bytes, the object's index at +460 of its 480-byte record), which the compute shader `f59db619b5c0be33` works out each frame from probe atlases named in c[4]; the vertex shader `c564233f7917accc` mixes them with a 12x12 RGBA32F cube. Before [the table of handles](../../../docs/reference/shaders.md#a-table-of-handles-longer-than-the-array), most objects' values were black: Kirby was dark red and black underneath, and the ground and props were darker across the course. The far shadow (`WFarShadow`, 4096, 2048 or 1024 square by scene, all three textures on one storage address) is drawn when a scene loads, then its mips by copies level to level; the map in the lesson is the same with and without `render_cond` (render conditions evaluated or drawn unconditionally).

## Driving it on the Mac

`python3 scripts/build_ipa_from_nsp.py <folder> --platform mac` builds the Mac shaders and the host and prints the run command. Headless, through `DM_CTL`: the title is up about 40 s after boot. Attract mode takes over shortly after, so what a press does depends on when it lands: look at a shot before the next press. From a save that has seen the menu: `A` at the title, `A` for the main menu's Air Ride, `A` for Race, `Plus` on the character screen, `Plus` on the take-off screen; the race starts about 30 s later. The first boot opens on the Lessons popup, with `A`, `A` into Lessons, and `A`, `A` into the first one. The machine moves by itself, `LLeft` and `LRight` steer.

## Fast Prepare

The v458752 full scan on the AYN Thor matched the profile and found [2 shader source files](shader_files.tsv).

## Found on this game

- [Android NDSR output formats and input encoding](../../../docs/reference/rendering.md#android-ndsr-output-formats-and-input-encoding)
- [Duplicate prewarm symbols in the Android catalog](../../../docs/reference/rendering.md#duplicate-prewarm-symbols-in-the-android-catalog) (resolved).
- [A compute shader with thousands of single-value selections stalls Qualcomm's compiler](../../../docs/reference/shaders.md#a-compute-shader-with-thousands-of-single-value-selections-stalls-qualcomms-compiler-android): the system driver stopped at compute `cd8d33894e50ac08`.
- [Two compute modules resident per shuffle kernel](../../../docs/reference/shaders.md#two-compute-modules-resident-per-shuffle-kernel). Of the compute recipes, 1,953 have both variants in library `43356091a6bc`. The uncompressed base modules alone total 996 MiB.
- [Slow native shuffles on older Qualcomm drivers](../../../docs/reference/shaders.md#slow-native-shuffles-on-older-qualcomm-drivers). On Qualcomm 512.676 the 16×16 lighting kernel `d8d294963dce6750` at 5,184 workgroups fell from 201.7 to 5.3 ms with shared shuffles. The full docked menu ran at 24–25 fps instead of 4.3.
- [Shader builds interrupted by Android memory pressure](../../../docs/reference/shaders.md#shader-builds-interrupted-by-android-memory-pressure) (2026-12-28). On a 12 GB AYN Thor, City Trial on Skyah requested over 400 shaders after the course sweep. Android killed the three-worker packer repeatedly during a 300-shader batch. The terrain was missing while the previous library was active. With the new scheduler, one small batch was also interrupted, then two 32-shader batches published in 29.1 and 46.5 seconds. The next 332 shaders published in 188.8 seconds with three workers.
- [Repairing oversized descriptor arrays during play](../../../docs/reference/shaders.md#repairing-oversized-descriptor-arrays-during-play) (resolved, 2026-12-28). On v1.3.3 with library `43356091a6bc`, replacing only the two lighting compute shaders still left the menu on black. On the AYN Thor, Turnip R3 rebuilt 15 shaders in 35.7 s after packer setup. The desk, characters, Lessons card and video preview appeared without a restart. Qualcomm 512.676 reused the layer and drew the complete menu.

- Compute dispatches that wait for each other: its particle systems.
- [PMAP records in phx's PDAT archives](../../../docs/reference/shaders.md#pmap-records-in-phxs-pdat-archives): its shaders, and a loose NDSR file.
- [A guard band cull in every vertex shader (0x80d)](../../../docs/reference/shaders.md#a-guard-band-cull-in-every-vertex-shader-0x80d).
- [Ampere forms with a handle in a register](../../../docs/reference/shaders.md#ampere-forms-with-a-handle-in-a-register-and-sureds-other-operations): TMML (0xf69, 0x36a) in 4,776 pixel shaders.
- [An array of uniform-buffer handles with its sampler word in c2](../../../docs/reference/shaders.md#an-array-of-uniform-buffer-handles-with-its-sampler-word-in-c2): most of its lit materials.
- [The topology table passed to a helper function](../../../docs/reference/shaders.md#the-topology-table-passed-to-a-helper-function): 26 geometry shaders.
- [A table of handles longer than the array](../../../docs/reference/shaders.md#a-table-of-handles-longer-than-the-array): characters with no ambient light, and the dark road and ground.
- [Uniform-buffer texture arrays with a sampler in c2](../../../docs/reference/shaders.md#arrays-of-8192-handles-in-a-uniform-buffer-android): Android skipped the ambient-light probe shader `f59db619b5c0be33` and compute shader `dc18d866b6690050`. Rewriting the 2,541 affected entries in the test library reduces the maximum set-0 descriptor count to 37. The two compute shaders use 13 descriptors apiece and compiled on Turnip v27.0.0-R3.
- [A captured draw's vertex IDs far apart](../../../docs/reference/shaders.md#a-captured-draws-vertex-ids-far-apart): the memory watchdog at 28.3 GB.
- [CPU writes with no flush, caught by page protection](../../../docs/reference/nvn-objects.md#cpu-writes-with-no-flush-caught-by-page-protection-tex_dirty_upload): magenta props and panels.
- [One key for the two forms of the Opus decoder](../../../docs/reference/audio.md#one-key-for-the-two-forms-of-the-opus-decoder): a crash at the first decoder finalized.
- [Whether a vibration device is mounted](../../../docs/reference/services.md#whether-a-vibration-device-is-mounted): a crash soon after boot in a run with a window, not in the headless runs.
- [`nfp`'s extended application area](../../../docs/reference/services.md#nfps-extended-application-area).
- [Comparing texture views](../../../docs/reference/nvn-objects.md#comparing-texture-views): loading a 3D scene generated over a thousand unimplemented-entry log lines before the host implemented the comparison.
- [`nvnTextureBuilderGetViewOffset`, `nvnBlendStateSetAdvancedNormalizedDst`](../../../docs/reference/nvn-objects.md#nvntexturebuildergetviewoffset-nvntextureviewcompare-nvnblendstatesetadvancednormalizeddst).

## Open

- A Turnip v27.0.0-R3 run on the AYN Thor spent about 50 ms of GPU time per title-sequence frame in the neural upscaler (`8e1f2bfeed153d12`). The replacement upscalers leave its packed RGB10A2 input and output to the game.
- A crash seen once in dozens of runs, in a run slowed by another game on the same GPU: the game's own wait at `main+0x2ecff24` (`ldarb` on a thread object at +0x285, in a loop that sleeps between reads) read an alias page just unmapped, right after `[mem] alias region mapped` fell. Not caused by the host's page protection, which does not unmap; whether the host unmaps earlier than Horizon would is not known.
- The 12x12 cube the vertex shader mixes with the probe values holds 4 to 27 with `tex_flush_upload`, and read zeros without it.
- [The guard band cull's](../../../docs/reference/shaders.md#a-guard-band-cull-in-every-vertex-shader-0x80d) real meaning, and the vertex output at `a[0x5c]` that 4,771 vertex shaders write and the translator drops (probably a shading rate, not checked).
- `nn::codec VP9: busy (result 3603), a packet refused with 12 pictures waiting for a released buffer` (4 lines at the first movie; since the decoder has its own thread the line also counts the packets still to decode, not seen on this game yet; a red line until [a refusal was known to be no fault](../../../docs/reference/movies.md#the-submission-ready-event-counted-as-packets)); the movies seen play.
- A `pso_manifest.tsv` has not been recorded, so the first race compiles pipelines as it goes.
- City Trial played by hand, Road Trip, online, the base game, iOS: not tested.
