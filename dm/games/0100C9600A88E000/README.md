# PICROSS S2 (`0100C9600A88E000`)

## Status

Provisional Switch profile for 1.5.3 (v524288), SDK 13.3.2. The [build row](game.tsv) covers main, subsdk0 and sdk. Unity 2019.4.35f1 uses IL2CPP and NVN.

[zeedif’s Peanuts Native run](https://github.com/igawa6/peanuts-native/commit/de9e90a7c58b1e0494b6d9780ea626be3e3461cd) reached puzzles P001 and P002. Banana Native gameplay remains unverified. Select the profile with `-PnxExperimentalGames=0100C9600A88E000`.

## Preparation

Use the [complete Unity source list](shader_files.tsv) for targeted preparation. It includes 20 files for this build.

## Open

Compare a fresh split and shader library with the registered tables. Check puzzle input, the timer and the results screen with the system and Turnip drivers.
