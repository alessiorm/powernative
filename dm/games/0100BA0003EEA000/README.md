# PICROSS S (`0100BA0003EEA000`)

## Status

Provisional Switch profile for update 1.6.2 (v589824), SDK 13.3.2. Unity 2019.4.35f1 uses IL2CPP and NVN. The [build row](game.tsv) covers main, subsdk0 and sdk. Select the profile with `-PnxExperimentalGames=0100BA0003EEA000` in a test build.

[zeedif’s Peanuts Native run](https://github.com/igawa6/peanuts-native/commit/147fb31b190be8366bd31d14db551f54b8e122e2) reached the menus and completed puzzles P003 and P004 on an AYN Thor MAX. Banana Native gameplay remains unverified.

## Preparation

The [shader file list](shader_files.tsv) includes the Unity asset bundles that contribute shaders. Keep the full list when comparing targeted preparation with a full scan.

## Open

Regenerate the shader library and check the puzzle grid, timer and results screen with the system and Turnip drivers.
