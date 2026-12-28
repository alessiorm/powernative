# Kirby and the Forgotten Land (`01004D300C5AE000`)

Update 1.1.0 (v65536) over the base game, SDK 11.4.0. HAL Laboratory's own engine on NintendoWare (G3d, Font, Fxt) with `nn::atk2` sound and NEX online. Modules `main`, `subsdk0` (NintendoSDK_movie 11.4.0) and `sdk`; no other profile ships these `sdk` and `subsdk0` builds. Plays on the Mac at 30 fps, as on the Switch: the online and difficulty prompts, the 1080p opening movie, the beach and the walk through Point of Arrival with its guide movies, the reveal of the city, inhaling a Blade Knight for the Sword ability, fights with Awoofies and Bronto Burts, the title screen and continuing a file. An unsigned IPA is built; iOS is untested.

## What it needs

| Setting | Where | Why |
|---|---|---|
| 4 GB block: `mem_reserve 0x100000000`, `mem_alias 0x10000000`, `mem_stack 0x10000000`, `app_pool 0xCD500000` | [`game.tsv`](game.tsv) | no system resource; 256 MB in front + 256 MB alias region + 256 MB stack region + 3.25 GB heap region. See [Memory](#memory) |
| `modules main subsdk0 sdk` | `game.tsv` | `subsdk0` is the movie library: the opening and ending movies and the guide movies |
| `shader_groups /gfx/=gfx /ptcl/=ptcl /lyt/=lyt /shader/=shader` | `game.tsv` | the shaders are BNSH archives in HAL's `.cmp` containers; see [Files and shaders](#files-and-shaders) |
| Node area cut and 2 MB alignment of large regions (SDK 20's) | `dm/tools/sdk_patches.py` SDK-wide rules, `sdk` build `b39add63…` | [Pokémon Legends: Arceus](../01001F5010DFA000/README.md)'s build, cut by the SDK-wide rules; this game has no virtual address memory and never reaches them |

No code of the game is cut, and no run-time key is set. The game asks for present interval 1 and paces itself at 30 fps.

## Memory

- The NPDM declares no system resource, so there is no virtual address memory: the game sets a heap of the pool less the used memory, 3.14 GB (`[mem] heap 3.14 GB (heap region 3.25 GB)`), which the 3.25 GB heap region holds.
- **Current:** 4.1 GB resident and 2.67 GB of Metal allocations on the Mac after 20 minutes in Point of Arrival (`footprint`: 2.6 GB untagged, the guest memory the game touches; 0.7 GB graphics; 0.6 GB large host mallocs). It grew with each new area (3.2 GB at the beach, 3.97 GB at the city) and then stayed nearly flat, 4.13 → 4.17 GB with Metal allocations steady at 2.67 GB, over a 15-minute soak in one area. The highest resident figure of the games so far; how much a phone allows is open.

## Files and shaders

- RomFS: 9,386 files, 5.72 GB. 7,201 `.cmp` and 430 `.cmpbin` containers (HAL's size-prefixed zstd and LZ4 frames), 52 `.bfstm` and 104 `.opus` streams, 36 WebM movies (`mov/EventMovie`, `mov/GuideMovie`).
- 27,297 shaders in the map (18,460 pixel, 8,755 vertex, 72 compute, 10 geometry): 18,476 in `gfx/`, 8,313 in `ptcl/` (70 of them compute), 387 in `lyt/`, 67 in the loose `shader/` files and 54 in BNSH archives embedded in `main`. Before the split opened the `.cmp` containers it found 121 ([HAL's `.cmp` containers](../../../docs/reference/shaders.md#hals-cmp-containers-a-size-prefixed-frame)). All of them built for the Mac without a failure, and no run met a shader missing from the map (`shader keys not in the shader map … 0`).

## Rendering

- **Current, harmless:** `[RED] texture type mismatch: shader … declares slot 1 / 2 as Metal type 2, texture ID … is type 7 (NVN target 2, format 0x38 …); bound as is`, once per shader, for eight UI layout pixel shaders so far (`lyt/TitleMenu`, `lyt/Resident/TitleLogo`, `lyt/Cmn/HeroPanel`, `lyt/Step/ScopeCine`, `lyt/Arena/Entry`). The texture is a 16×16×16 RGBA8 sRGB 3D texture, one of the colour-grading lookup tables (`texlist 2`), left in slots the layout material does not use: the layout shader samples slots 1 and 2 only when its uniform `c3[0].y` is non-zero.

## Movies

- The SDK's demuxer (libwebm in `subsdk0`) runs natively; the host decodes VP9 with libvpx and Vorbis with stb_vorbis into the game's CPU buffers (NV12, mode 1). The opening movie is 1920×1080 VP9 with a Vorbis track (2,297 frames); the guide movies that show a move in a corner of the screen are 480×270 VP9 without sound.
- **Resolved: the game froze at the first guide movie** ("A Jump", on the first walk from the beach, every time). A job worker (priority 46) returning an output buffer signalled the movie's events while the host decoder held its decode lock; the signal handed core 0 to the movie threads (priority 44), and the input thread among them was waiting for that lock in host code, which the handoff counted as running ([A host lock held across a same-core handoff](../../../docs/reference/threads.md#a-host-lock-held-across-a-same-core-handoff)).

## Frame rate

- **Current:** 30 fps on the Mac, as on the Switch (`power` lines: 28–30 fps; frame interval p99 33.6 ms in play). The game sets present interval 1 and paces its frames itself. CPU about one core and 5–5.6 W on an Apple M6 in Point of Arrival.

## Audio

- `nn::atk2` through an audio renderer (96 voices, 14 effects, one sink). 131,543 of the first 132,000 rendered frames were not silent.
- **Current, open: with the silent sink the game often crashes right after Continue.** On the Mac's default output (no `DM_AUDIO`, or `DM_AUDIO=0` as `regress.py` runs it), `A` on the title's Continue crashed 7 boots of 11 within 4 s, during the load: `CRASH sig=11 addr=0 pc=main+0x6da824 lr=main+0x6dabf8`, on a job worker (priority 46, backtrace `main+0x6dabf8 main+0x803cd4 main+0x6a69e4 main+0x6d9e80 main+0x78a5b8`), with Continue pressed at 20 s or 26 s, an empty or a full pipeline archive, this host or the one the game was brought up with. With `DM_AUDIO=1` (Core Audio output) 3 boots of 3 reached the beach. The cause is not known: what the null pointer is and why the silent sink's pacing exposes it (2026-10-27).

## Android

- **Resolved on 1.1.0 (Switch).** Android killed Prepare twice during the full scan after the map alone selected 1,824 files. The [file list](shader_files.tsv) from a full scan selects 3,578 of 9,386 files. The targeted scan reproduced all 27,297 shaders and 21,409 pairs and reached translation on the AYN Thor.

- 2026-11-13, AYN Thor (Adreno 740), Turnip (PurpleVK 26.3.0): plays at 30 fps (GPU about 10 ms a frame), App 3.0 GiB, from Continue through Point of Arrival and the supermarket door.
- **Resolved: crashes while loading an area.** The game overwrites hundreds of MiB of write-protected texture storage in its 1.4 GiB pool (`0x40377ec000+0x5aa00000`, placed in 16 MiB parts) when it loads an area; made writable page by page, that passed `vm.max_map_count` ([Write faults made writable page by page split GPU memory past vm.max_map_count](../../../docs/reference/memory.md#write-faults-made-writable-page-by-page-split-gpu-memory-past-vmmax_map_count-android)).
- **Resolved: stutters at two spots of the first walk.** [Joining contiguous placed segments holds frames at the same spots](../../../docs/reference/memory.md#joining-contiguous-placed-segments-holds-frames-at-the-same-spots-android).
- **Current, open: with frame generation on, a dark translucent vertical column, about 14-24 px wide at 1920x1080, moves across the generated frames** (every other presented frame; the game's own frames are clean). Seen with flow 50 % at 1920x1080; the cause in the chain (`dm/gfx/vk_android/lsfg`) is not known. Frame generation off has none.

## Mac routes

- Build with `scripts/build_ipa_from_nsp.py <dump folder> --platform mac`; its last line runs the game.
- A fresh save, through `DM_CTL`: the online prompt is up about 20 s after boot: `Left`, `A` (Do Not Use), `A`; the difficulty: `Right`, `A` (Spring-Breeze Mode). The game saves here, then plays the opening movie and the beach scene (about 75 s) and gives control on the beach.
- With that save, the title shows Continue about 25 s after boot; `A` puts Kirby on the beach. Forward (`LUp`) leads to the first guide movie in about 15 s; the path then turns right past a rock, crosses a ravine under a plank (float up on the right with `A`) and runs forward between trees to the city reveal, then right past the building's base to the first Blade Knight.
- A `DM_CTL` press replaces the one being held: send the next key only after the hold ends.
- `smoke.tsv` (for `scripts/regress.py`) starts from that save, kept as `saves/beach` in the NSP folder. Run it with `--env DM_AUDIO=1` until the [crash after Continue with the silent sink](#audio) is fixed.

## Testing

- 2026-10-26, Mac: boot, the online and difficulty prompts, the opening movie, the beach, Point of Arrival with three guide movies, the city reveal, inhaling a Blade Knight (Sword), fighting with the Sword, losing it to damage, the title screen and Continue, over five runs (the longest 30 minutes, with a 15-minute soak of walking, jumping, floating, inhaling and attacking, no crash). The only red lines were the layout shaders' [texture type mismatches](#rendering); a key dump of the title menu's shader (`DM_NVN_KEYDUMP=5de6e5dc52a56300`) shows `c3[0].y` = 0, so its reads of slots 1 and 2 do not run.

## Open

- The rest of the game is untested on the Mac: no stage was finished, so no Waddle Dee Town, boss or Mouthful Mode yet, and no save at a stage's end.
- iOS: the unsigned IPA (`KirbyAndTheForgottenLand.ipa`, 6.4 GB, 6,846,727,151 bytes, with the fps counter; 27,297 iOS shader libraries, no pipeline archive) is untested on a device; its memory (4.1 GB resident on the Mac) may be the first limit there, above the 3.4 GB iOS gives an app without the Increased Memory Limit capability.

## Found on this game

- [Two threads of one core in a font engine](../../../docs/reference/threads.md#two-threads-of-one-core-in-a-font-engine): the boot uses 128 to 255 engines at once, more than the host's table held (resolved 2026-12-25, both drivers of an AYN Thor).

- **Rebuild cost (Adreno 740 system driver, 2026-12-23, open).** With 371 distinct requests through frame 600, 56 of 156 retired graphics pipelines returned, 44 within eight frames. Rebuilding them took 73.3 ms in total. All 186 slow graphics lookups were for previously unseen shaders (7,393 ms). At frame 409 the host retired 103 handles at 3,947 MiB available, then three at 1,886 MiB. Peak sampled KGSL was 4,140 MiB. A second launch with the same 371 requests reached 1,379 MiB available and 4,148 MiB peak KGSL. Of 404 retired handles, 304 returned (286 within eight frames), costing 1,046 ms. All 190 slow graphics lookups still came from unseen shaders (7,649 ms). AAudio reported one device xrun with zero guest queue underruns. Rebuild counts vary with free memory. Retaining more large handles would need a demonstrated time saving under the same pressure.

- **In-flight retirement (Adreno 740 system driver, 2026-12-23, open).** At replay frame 411, 13 recent handles were still in flight and the trim retired none. Through frame 600, 172 of 272 retired handles were requested again, 152 within eight frames. Rebuilds took 537.7 ms. All 180 slow graphics lookups involved unseen shaders. A second run with paced cache writes kept 13 handles at frame 407 and rebuilt 169 of 269 retired handles in 490.7 ms through frame 600. Each run reported one AAudio xrun. Free memory varied between runs, so these results verify the fence check but do not establish a speedup.

- [One-frame reuse under memory pressure](../../../docs/reference/memory.md#graphics-pipeline-memory-during-scene-changes-on-older-qualcomm-drivers-android) (open, 2026-12-23). On Adreno 740 with the system driver, 125 of 138 large pipelines built at frame 406 were rebuilt the next frame. The process held 65 simultaneous 24 MiB allocations in one KGSL snapshot. At frame 600 the original run had 189 rebuilds and a repeat with bounded retirement had 167. Both reached 4,148 MiB of KGSL memory and dipped below 1,536 MiB available. Another run stayed above 2 GiB and had 53 rebuilds. The different headroom prevents attribution of the improvement to the quota.

- Open on the Adreno 740 system driver. With [adaptive retirement](../../../docs/reference/memory.md#graphics-pipeline-memory-during-scene-changes-on-older-qualcomm-drivers-android), 371 distinct requests through frame 600 produced 565 builds. Of 194 rebuilds, 149 had previously shown large growth, 180 returned within eight frames and 132 followed retirement below 2 GiB available. The groups overlap. Peak sampled KGSL was 4148 MiB.
- Current on Turnip R4. Four [draw recipes](../../../docs/reference/rendering.md#graphics-library-preparation-from-metal-captures) from v65536 cover three draws with six color attachments and two with retyped fragment outputs. On the Adreno 740 system driver, two runs with the same 371 distinct requests through frame 600 recorded 140 and 14 repeated large allocation signatures. Both peaked at 4140 MiB of sampled KGSL memory. Android reclaimed the cached launcher during the higher-churn run. Memory pressure remains open.
- Open on Android, Adreno 740 system driver. A single scene transition took kernel GPU allocations from about 1 GiB to over 4 GiB. Android killed the launcher at frame 398. With [in-frame retirement](../../../docs/reference/memory.md#graphics-pipeline-memory-during-scene-changes-on-older-qualcomm-drivers-android) the game reached frame 961, with 187 graphics lookups taking at least 16 ms. Android still reclaimed the background launcher. The active scene held roughly 4 GiB in kernel GPU allocations, so this remains a memory risk.
- Current follow-up on the same driver. A trace showed 136 allocations around 24 MiB in one transition frame. Multiple layouts of a shader pair differed in vertex formats, offsets and strides. Forcing dynamic vertex input reduced the sampled peak to 3348 MiB but retained the [older driver rendering risk](../../../docs/env_switches.tsv). With static input and submission-based aging, the first 600 frames logged 14 repeated large allocations versus 128 before, and 475 graphics builds versus 561. Peak KGSL stayed high (4171 versus 4140 MiB).
- [Targeted scan missed shader pairs](../../../docs/reference/packing.md#a-switch-2-editions-targeted-split-scans-every-file-its-profile-has-no-shader_filestsv-android).

- [HAL's `.cmp` containers: a size-prefixed frame](../../../docs/reference/shaders.md#hals-cmp-containers-a-size-prefixed-frame).
- [A host lock held across a same-core handoff](../../../docs/reference/threads.md#a-host-lock-held-across-a-same-core-handoff).
- [Write faults made writable page by page split GPU memory past vm.max_map_count](../../../docs/reference/memory.md#write-faults-made-writable-page-by-page-split-gpu-memory-past-vmmax_map_count-android).
- [Joining contiguous placed segments holds frames at the same spots](../../../docs/reference/memory.md#joining-contiguous-placed-segments-holds-frames-at-the-same-spots-android).
- [Buffer addresses through 64-bit integers on a driver without shaderInt64](../../../docs/reference/shaders.md#buffer-addresses-through-64-bit-integers-on-a-driver-without-shaderint64-android).
- [Joins for textures grow one segment until a join is refused](../../../docs/reference/memory.md#joins-for-textures-grow-one-segment-until-a-join-is-refused-android).
