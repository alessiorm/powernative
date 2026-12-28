# Contra: Operation Galuga (`0100CF401A98E000`)

## Status

Provisional Switch profile for update 1.0.2 (v131072), SDK 16.2.4. The base release is untested. Unity 2021.3.29f1 IL2CPP uses NVN and FMOD. The [build row](game.tsv) identifies main, subsdk0 and sdk.

[huangwenjun0802-dotcom’s Peanuts Native profile](https://github.com/igawa6/peanuts-native/commit/154e31cd4adef6840d9277d7e66c5e96ce339eff) reports six missions on Turnip with an Adreno 830. Banana Native preparation and gameplay on both system and Turnip drivers remain open.

## Preparation

The upstream Unity split recorded 2,544 stage shaders. Its [source list](shader_files.tsv) reproduced the full tables in 5.7 seconds against 109 seconds for a full scan. This profile needs no custom rewriter cuts.

## Memory

The [upstream Android layout](https://github.com/igawa6/peanuts-native/blob/154e31cd4adef6840d9277d7e66c5e96ce339eff/dm/host/guest_layout.h) expands the 39-bit profile’s alias region from 4.375 GiB to 64 GiB. Banana reads the region sizes directly. The profile therefore adds the same difference to the total reservation, retaining the 128 MiB heap and 256 MiB stack. This reserves address space without increasing the application memory pool.

## Android build

Select this provisional profile with `-PnxGames=0100CF401A98E000` for a test build. It has no Android readiness row and is outside the default supported set.

## Open

Verify the provisional heap and alias reservations against the game’s requests. Display pacing defaults to 60 fps. Check animation and cutscene speed across the experimental caps before recommending a different rate.
