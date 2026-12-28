# Broforce (`010060A00B53C000`)

## Status

Experimental Android profile. Enable with `-PnxExperimentalGames=010060A00B53C000`. [Peanuts Native profile and test notes](https://github.com/igawa6/peanuts-native/commit/9803e5b4fadac82dd5cbd0b294432f186f2a0961). Preparation from a real dump and gameplay on Banana Native remain unverified.

Update 1.1.3167 (v327680), SDK 5.4.0. Unity 2017.4.7f1 uses IL2CPP and FMOD. The profile includes 760 shaders from Unity assets plus four from `main`.

Upstream reports first-level gameplay on an AYN Odin 2 with Turnip T30. Later levels and game speed remain unverified.

## Preparation

Check the [build IDs](game.tsv) before preparing. Compare the [targeted file list](shader_files.tsv) against a full split and confirm that the [shader map](shader_map.tsv) matches.
