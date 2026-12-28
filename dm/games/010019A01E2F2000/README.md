# Metroid Prime 4: Beyond (`010019A01E2F2000`)

Retro Studios' engine, SDK 19.3.15, NVN. The upstream 1.1.0 profile lists the
same main build that the Switch 2 Edition archive stores as its standalone base
snapshot. The exact build ID gates the profile. The upstream memory layout is
the 4 GiB reservation with a 3.25 GiB heap region.

## Shaders

The profile tables come from [nxnative](https://github.com/seedds/nxnative/tree/0adf5bbc6/dm/games/010019A01E2F2000).
The upstream set has 259,989 NVN shaders. The RFRM packs use 60-byte ADIR
entries and zstd MTRL resources. MaterialArchive.arc also carries an NVN2 chunk.
Check which format the Android run requests before making a selected library.

## Android bring-up

Android profile imported from branch commit `8d84fe869` with the upstream provenance above.
The Thor booted the exact Switch 2 Edition snapshot at about 60 fps on the system driver and Turnip with an existing compatible Vulkan library. A fresh full translation of the 259,989-shader library was outside this run.

- **Current:** The Switch 2 Edition base snapshot started on the system Vulkan
  driver and Turnip v27.0.0 R3 at about 60 fps. A longer Turnip run reached the
  opening narration and requested eight additional vertex and pixel shaders
  from `/Preload/DuplicateData.pak` and `/Preload/MPR4/PreloadMP4.pak`. Replaying
  that sequence with the expanded 3,549-shader library produced no missing
  shader requests.
- **Open:** Coverage after the opening sequence needs a full library and testing
  in gameplay.
- **Clean split:** The rebuilt embedded Android packer read all 121 targeted
  archives of the Switch 2 Edition on the Thor. The output tables matched the
  profile byte for byte. An on-device sample translated and validated 111
  shaders, including every compute and geometry shader in the profile. The
  launcher also finished Finding shaders and started full translation with
  streamed checkpoints. The Prepare process used about 2,500 mappings during
  that split and stayed alive through the transition.

## Fast Prepare

The v131072 full scan on the AYN Thor matched the profile and found [146 shader source files](shader_files.tsv).

## Found on this game

- [Range reads for RFRM packs in packed dumps](../../../docs/reference/memory.md#trinity-shader-scans-materialized-the-entire-archive-android).
- [A large shader split exhausts Android's memory mappings](../../../docs/reference/packing.md#a-large-shader-split-exhausts-androids-memory-mappings) occurred during a cold scan of the Switch 2 Edition on the Thor. The process had 63,157 mappings against a limit of 65,530 while system RAM was still available. With the allocator change, the complete extraction used about 342 mappings during the scan.
