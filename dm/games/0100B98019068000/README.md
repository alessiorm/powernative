# Pepper Grinder (`0100B98019068000`)

## Status

Provisional Switch profile for update 1.0.4 (v262144), SDK 16.2.4. The Construct 2 game runs on MP2 Games’ Chowdren runtime with NVN. The [build row](game.tsv) registers main and sdk.

[Ross Messing’s upstream tests](https://github.com/igawa6/peanuts-native/commit/a226cb5bce97d94647e88700aa55a40c4663fd24) on an AYN Odin 2 covered Qualcomm 512.676 and Turnip T30. The Turnip run reached the first two levels at a median 60 fps. Banana Native has no readiness row for this title. Select it with `-PnxExperimentalGames=0100B98019068000` in a test build.

## Preparation and memory

The 19 GLSLC programs in [Assets.dat](shader_files.tsv) yield 19 pixel shaders and two vertex shaders. The upstream targeted and full scans produced the same tables. The rewritten modules exceed the default 64 MiB allowance. The upstream profile reports `mem_used 0x54f4000` so the game leaves room for them when sizing its heap during startup.

## Open

Check the rewritten module footprint and regenerate the shader library with Banana Native. Verify startup, the first two levels, pacing and the effect of the DrawTexture call reported upstream on both drivers.
