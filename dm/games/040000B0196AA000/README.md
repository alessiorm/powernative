# Red Dead Redemption: Nintendo Switch 2 Edition (`040000B0196AA000`)

The complete Switch 2 update `v458752` has its own ExeFS and RomFS, SDK 20.5.17, and NVN2. The profile uses the Switch 2 program ID and matches the update by its main and SDK build IDs. The update executable requests a 7.76 GiB heap.

## Validation

Upstream reached Armadillo Station on the Mac.

**Android (AYN Thor: Snapdragon 8 Gen 2, Adreno 740, 16 GB, Android 13; 2026-12-19).** The pack was made on a Mac (`scripts/pack_android.py`), not by the phone's Prepare: 4,062 shaders (1,469 pixel, 2,593 vertex), all valid. The profile's shader tables come from that split; the profile had none, and `vk_android_build.py` stops without `shader_map.tsv`.

- **Start.** With the default three cores the game stayed on a black screen: `DM_HITCH_DUMP` showed the main thread waiting on the thread `SaveDataManager`, which looped at `main+0xda08` over cores 0-5. The NPDM's thread capability (`0x050073b7`) allows cores 0 through 5; with `core_mask 0x3f` the game starts.
- **Play.** A new game through the opening and 38 minutes of play on a Turnip build (Mesa 27.0.0-devel with local patches): 48.9 fps mean, the lowest tenth of 5 s windows 39.9, never under 30; GPU busy 19.9 ms at the median, about 2,950 draws (5,730 at most); 5 frames over 250 ms (3 of them making new pipelines), all in the first 20 minutes, none over 1 s; the game saved. The opening also ran on Qualcomm's driver 819.2 (as a custom driver) as far as the agreement screens. Frame generation off.
- **Upscaler.** Both of the game's DLSS networks are 2560x1440, and from the second evaluation on every one is 1280x720 into a 2560x1440 texture. The very first, at the title screen, takes a 960x540 colour and a 1280x720 output texture made in that same frame, just before the game makes its 2560x1440 targets; NVN2 has no output size of its own, so the replay takes the network's and logs `[RED] vk: DLSS stand-in: rectangles past the textures (input 0,0 960x540 of 960x540, output 0,0 2560x1440 of 1280x720): clamped`. Once a boot in every run (eight runs, FSR 1 and GSR2, three drivers). The runs above used FSR 1 (`DM_VK_DLSS=2`): GSR2 was black on that build. On a later local build (Banana's `android` of 18-19 Dec plus local changes) with the launcher's settings for the game cleared, GSR2 (the default) draws correctly on Turnip T31v2 (Mesa 27.0.0, Mr. Purple): menus and play, about 30 fps in a town, GPU busy about 32 ms.
- **Driver.** On Qualcomm's driver 819.2 (the launcher's default), same clean settings, the title menu draws and then the whole screen flickers to black for half a second to over a second at a time, the game's menu text and the launcher's overlay included: 120 of 359 frames black in a 6 s recording, while the game ran at 60 fps with no `[RED]` line. Switching the upscaler live to bilinear (`DM_VK_DLSS=1`) left it flickering (318 of 355 black), so it is not the stand-in.
- `[RED] SetRenderEnableConditional: the host draws anyway for now` once a run.

**Open:** the phone's Prepare; the split leaves out 29 control sections of `main` that no data record points at ("no code area"); a prebuild list; the system driver past the opening.
