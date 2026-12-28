# PowerVR notes: what was done, what helped, what didn't

This page is for anyone who wants to help, from hobbyist to graphics developer. It sums up about five weeks of work on
one phone (Pixel 10 Pro XL, PowerVR DXT-48, system driver 26.1): what we built, what we measured, and where the open
problems are. Numbers are frame rates (FPS) or GPU milliseconds per frame (ms). They come from one device and one scene
each, so read them as rough sizes, not as exact values.

PowerNative is not affiliated with, endorsed by or connected to any console maker or game publisher. The repository
holds no game code, firmware, keys or game data. To test, you need a dump of a game you own, made from your own console.

## 1. The short version

- **The GPU is the wall.** On the PowerVR the big 3D games spend 35-50 ms a frame on the GPU, while the CPU side is about
  25-28 ms and runs in parallel. Making the CPU faster rarely gives frames; making the GPU do less does.
- **The driver is closed and has no mesh shaders.** Some newer games draw grass and models with mesh shaders. We run
  those through our own compute path, or skip them. That is where most image problems (holes, missing grass) come from.
- **The game's own settings are the best lever.** Draw distance, fog, level of detail and dynamic resolution inside the
  game's code gave the largest wins with the cleanest image. Driver-level tricks mostly gave ±0 or broke the image.
- **Measure without disturbing.** GPU counters and per-pass profilers slow the game down by 10-40 %. Read the game's own
  log lines for FPS (section 4).

## 2. How the pieces fit

| Piece | Where | What it does |
|---|---|---|
| Android host | `dm/`, `android/` | runs the game's ARM64 code, supplies system services |
| Vulkan replay | `dm/gfx/vk_android/` (`vka_*.c`) | records the game's GPU commands and replays them through Vulkan |
| Shader translator | `dm/third_party/ryujinx`, pack stage | turns the game's shaders into SPIR-V when a game is prepared |
| Per-game settings | `dm/games/<title id>/game.tsv` | default switches for one game (`mobile_env` line) |
| Switches | `docs/env_switches.tsv` | every `DM_*` switch with its meaning and default |
| Game-code patches | `oot_*.c`, `patches.py` per game | change a value inside the game's own code (e.g. draw distance) |

Most experiments are a `DM_VK_*` or `DM_OOT_*` switch. Many can be changed **live** while the game runs (see section 4).

## 3. Results table

"Gain" means more FPS or less GPU time with the image unchanged. Game names are short; title IDs are in `dm/games/`.

### What helped

| Change | Game | Effect | Notes |
|---|---|---|---|
| Frame cap 30 + handheld mode forced (`DM_OPMODE=1`) | Tears of the Kingdom | 20 → 28.4 FPS | cap 60 made the game's own resolution scaler drop to its floor |
| `FB_SNAP=0` (no framebuffer snapshot) | Tears of the Kingdom | +3 FPS | |
| `FB_SNAP=0` + game threads in the performance hint session (ADPF) | Echoes of Wisdom | 60 FPS, dungeons too | fixed a slow-motion bug too |
| `DM_VK_GPU_WARM=100` (keep the GPU clock up) | Donkey Kong Bananza | holds 30 FPS | **hurts** Echoes (60 → 51): test per game |
| Fence overlap (`SYNC_EARLY` with `WB_AUTO`) | Donkey Kong Bananza | 21.5 → 28.5 FPS live | flickers in some games, see below |
| HUD fix (render targets compared by serial, now always on) | Donkey Kong Bananza | +1 FPS | |
| Dynamic resolution floor 40 % instead of 80 % | Donkey Kong Bananza | +2-3 FPS | image still fine on the phone screen |
| RomFS overlay with lighter presets | Donkey Kong Bananza | +1.4 FPS | never change pool sizes |
| Flicker fixes S0+S1+S2+`WAIT_REC` | Captain Toad | clean image, 60 FPS | costs about 2.3 ms |
| Own PowerVR translator path (`pvr_lean`, relaxed float rules) | all | about −6 ms GPU in Ocarina | the exact float emulation made pixel shaders about 30 % longer |
| Dynamic resolution on | Ocarina of Time | −5 ms (21.7 → 24.0 FPS) | |
| Tangents from derivatives (`TAN_DERIV=2`) | Ocarina of Time | −1.3 ms | cost scales with vertices × varyings read |
| Game's draw distance 150-200 instead of full | Ocarina of Time | up to 28-29 FPS | visible: shorter view |
| Game's dynamic fog on | Ocarina of Time | 21.3 → 25.3 FPS (field) | compare FPS only at the same fog setting |
| `LOD_BIAS` 2 (game's level-of-detail) | Ocarina of Time | small gain | image almost the same |
| Texture block decompression on 5 threads (shim) | all | shorter loading hitches | |

### About zero (±0, don't repeat without a new idea)

| Change | Game | Notes |
|---|---|---|
| Cube map one face a frame, fluid sim every 2nd frame, neighbour-map preload off | Ocarina | the game already does most of it itself |
| Shadow map 512, fewer cascades, smaller cube map, volume fog off | Ocarina | ground casts no shadow |
| Variable rate shading | Ocarina | ±0 at 360p, visibly pixelated |
| Impostors for distant rings / far panorama | Ocarina | at most about 1.6-3 ms, no second view in the game |
| Merging render passes | several | ±0 on this driver |
| Uniform buffers → storage buffers | all | real vertex shaders were already under 1 µs a draw |
| GPU clock warm-up `auto` | Ocarina | |
| Faster wake/poll paths in the submit thread (`FAST_WAKE`, `GATE_INSTREAM`, `TL_POLL`) | Ocarina | the GPU, not the wait, is the limit |
| Lock-free uniform read path (`RD_GW=0`) | Ocarina | big win on some other games, not here |
| ASTC instead of BCn textures | Ocarina | 0 ms GPU, saves only memory |
| Draw distance cap via the far plane | Donkey Kong Bananza | the game never runs that matrix update |
| Terrain, water, anisotropic filtering | Donkey Kong Bananza | |

### What cost more or broke the image

| Change | Effect | Notes |
|---|---|---|
| Hardware occlusion queries in the replay | +7 to +14 ms | the game culls with render conditions; our replay evaluated them too early and drew everything |
| Our mesh-shader rebuild as vertex shaders (`MODELL_VS`) | +5 to +18 ms | yellow tint, white blocks; holes stayed |
| Mesh-shader rebuild through compute (`MODELL_CS`) | +3.3 ms | still a yellow tint: the pixel-shader side of those models is the open problem |
| Generic mesh-shader emulation (`MESH_EMU`) | GPU hang | blocked in games |
| Overlapping the next frame's recording (`OOT_OVERLAP`) | +2.6 FPS | grass disappears, HUD flickers |
| `DISPATCH_EVERY` | flicker | exposure is computed every frame; skipping it flickers |
| `SNAP_XSUB` | slower | |
| Denser grass by copying blades (`TURF_OWN`) | −1 FPS (+3 ms) | kept: looks much closer to the original |
| Longer grass blades (`TURF_OWN_LEN`) | 0 | kept at 250 % |
| GPU counters (Perfetto `gpu.counters`) | +10 ms | never take FPS from such a run |
| Reading driver counters without root (`tools/gpulese`) | −22 to −44 % FPS | |
| Own compute submission without the vendor driver | bit-exact, 24 % slower warm | not a speed lever |
| Upscaler on the phone's TPU (int8) | 8.2 ms at 640x360 | image good (51.5 dB); costs more than it saves |

## 4. How to measure (please read before testing)

1. **Read the log, don't profile.** The log has `pace up to frame …` lines with FPS and `GPU busy p50/p90`, and
   `recording … ms a frame`. That is enough for most questions and costs nothing.
2. **Change one thing live and go back.** Append lines to `ctl.txt` in the app's files folder:
   `env DM_VK_SOMETHING=0`; the log says `applied at frame N`. Measure A, then B, then A again in one session, with the
   camera standing still. If A and A differ, the run is noise.
3. **Compare like with like.** Same scene, same fog and resolution settings, phone cooled, game started the same way.
   Diff the `nxlaunch` environment lines of two logs before comparing FPS across days.
4. **Look at the image.** Many "gains" here came with flicker, holes or missing grass. Take a screenshot per step
   (`screenshot` line in `ctl.txt`); flicker only shows in a screen recording.
5. **Don't say "it's the limit" without a counter-test.** Twice a supposed hard limit (CPU, pass merging) was wrong.

## 5. Open problems: where help is most welcome

| Problem | What we know | Skills needed |
|---|---|---|
| Mesh-shader models leave holes (Ocarina) | the holes are skipped mesh draws; our rebuilds draw them, but with a yellow tint: the pixel-shader inputs or bindings of those models don't match | Vulkan, SPIR-V, shaders |
| GPU time in the main scene and G-buffer (~10 ms each, Ocarina) | heavy on vertices; the closed driver gives no per-pass detail without slowing everything | GPU profiling, PowerVR experience |
| Idle gap of about 5 ms per frame between GPU frames | overlapping frames closes it but breaks the image (grass, HUD); needs correct synchronisation | Vulkan sync |
| GPU spikes while turning the camera | every pass slows down 2-2.5× at once: looks like the GPU clock dropping (DVFS), not one heavy pass | Android power/perf |
| Own open PowerVR driver (`mesa-pvr`, separate work) | draws triangles and textured quads; texture state table placement still wrong | driver development |
| Image quality on the 1080p screen | games render at 540p or lower; a good upscaler that costs little GPU would help | ML / image processing |

Hobbyists can help a lot without code: run a game, read the `pace` lines, report FPS and screenshots for a scene,
and try one switch with the A/B/A method above. Open an Issue with phone, GPU, driver version, game title ID and the log.

## 6. Build it yourself

See [development](../development.md). In short: JDK 21, Android SDK and NDK 28.2, then `./gradlew apk` in `android/app`
with `-PnxGames=<title ids>`. Switches and their defaults: `docs/env_switches.tsv`. Per-game defaults:
`dm/games/<title id>/game.tsv`.
