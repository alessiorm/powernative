# PICROSS S4 (`0100C250115DC000`)

## Status

Provisional Switch profile for 1.4.2 (v655360), SDK 13.3.2. The [build row](game.tsv) covers main, subsdk0 and sdk. Unity 2019.4.35f1 uses IL2CPP and NVN.

[zeedif’s Peanuts Native run](https://github.com/igawa6/peanuts-native/commit/22cb2753eab804cd1c17e06b5d1c7e61d7893d33) reached puzzles P001 and P002. Banana Native gameplay remains unverified. Select the profile with `-PnxExperimentalGames=0100C250115DC000`.

## Preparation

Use the [complete Unity source list](shader_files.tsv) for targeted preparation. It includes 20 files for this build.

## Open

Compare a fresh split and shader library with the registered tables. Check puzzle input, the timer and the results screen with the system and Turnip drivers.
