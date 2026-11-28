# Open work

Status: written 2026-11-28 from the state after v0.3.53-preview. Rewrite when something closes; the per-issue facts are in the issues themselves.

## Pull requests open at the hand-over

- **#72** racerx: touch controls. Needs a rebase.
- **#83** Fast FP16 toggle for Turnip. Untested; needs a gate on the driver's reported `driverID`, never its name.
- **#192** Fire Emblem 4:3 panels. Players found bugs; conflicts in `loader.c`.
- **#335** Linux host (see issue #329). To review.

Ask each author to rebase onto `android` after the transfer.

## Not verified on a phone

Pokopia past the language screen (no save to test with), Mario Tennis Fever Prepare from a `.nup`, the Mario Kart World image-eviction fix (#215), the Ocarina of Time white-edge fix (#222), DualSense motion (PR 286, no hardware), Wonder Switch 2 Edition (one phone, one driver), the Mario Kart World shader update after the excuse-only manifest ([packing.md](../reference/packing.md#the-phones-shaders-step-fails-on-a-shader-that-does-not-build-on-the-mac-either)).

**Wonder Switch 2 Edition:** a `.nup` holds program 0 only; the edition needs a dump folder with program 1 (`updates/<v>/program/1/`) until the NUP programs extension lands (its test `test_nsp_dump.py::Layout::test_nup_writer_reads_both` fails).

## Issues by topic

- **Ocarina of Time:** crashes and kills for memory (#290 fixed, #343 fixed, #351 unproven, #346 #265 #338 memory maps, #347); sound (#309 #282 #324).
- **Pokopia:** #349 (maps gate), #313 (a creature invisible in the Pokédex entry), #177 (Link Play: vendor the Recompia copy under GPL-3.0 when its host PR comes).
- **Donkey Kong Bananza GPU hang:** #91 #93 #113 #226 #159; cause open. A diagnostic ships: ask reporters for logs with `DM_VK_PARTLOG=1`. #352 is not the hang (a dump missing a `bfres.zs`).
- **Mario Kart World:** #334, #306, #291 (zeros in the `.nup` copy, with #342 for Ocarina of Time). A GPU loss on one Turnip build is known.
- **Sound:** #238 (Star Fox) and the Ocarina of Time reports above: no cause proven; diagnostic lines (`audio-diagnosis`) are in the app.
- **Fire Emblem:** #303. **Star Fox on the Odin 2:** #250. **Horse race save:** #260.
- **Mali GPUs, unsupported:** #59 #184. Texture leads: #71 (buffer textures or unjoined pool parts), #267 (3D textures read as 2D arrays; a reporter's patch to review).
- **Mario Tennis Fever:** the sound stutters in the intro, cause not found.
- Older issues that were never retested on the latest release can be closed or retested with a comment; #131 can be closed.

## Games and drivers

- Pokopia online events flip only some events (the OFFLINE label's check is not found): run with `DM_ONLINE=1 DM_NET_TRACE=1` and read the `[net]` lines; DLC needs a player's log. Notes: [Pokopia](../../dm/games/README.md#games), [services](../reference/services.md).
- Yoshi and the Mysterious Book (`0400245021D2C000`): boots, 3D goes black from the first dialogue on both drivers; parked, notes on the `yoshi-android` branch if it was handed over.
- Android 12 groundwork is in (`-PnxMinSdk=31`), not announced or supported.

## Parked work

These branches existed in the previous lead's private repository and are not in this one unless handed over as a bundle. What each learned:

- **Occlusion queries on Adreno** (`DM_VK_OQ_*`, branches `oot30-occ*`): measured, no gain; not the main castle cost.
- **Texture pool reads** (`DM_VK_POOL_FB_EVERY`) and **render pass splits for chunking** (`oot-30fps`): untested ideas for Ocarina of Time castle speed.
- **Mario Kart World fixed steps per frame** (`mkw-fixstep`): later release.
- **Frame generation display mode** (`android-fg-refresh`): the display service caps some phones at 60 Hz; asking for the mode the output rate needs.
- **Shader layer fixes** (`layer-phone-fixes`): five fixes, no phone round.
- **Ocarina of Time cave walls and distance levers:** walls need correct occlusion counts; no-query defaults break walls and Link; the live sliders exist.

Check `git log --grep=<topic>` before redoing any of these: a fix may have landed since.
