# 80's OVERDRIVE (`01006B1011B9E000`)

## Status

Experimental Android profile. Enable with `-PnxExperimentalGames=01006B1011B9E000`. [Peanuts Native profile and test notes](https://github.com/igawa6/peanuts-native/commit/ad34c876638cc871c91605defdc6c6316001b93d). Preparation from a real dump and gameplay on Banana Native remain unverified.

Update 1.1.0 (v65536), SDK 9.4.1. MonoGame supplies 64 built-in shaders in `main` and two in the GreyscaleEffect XNB. The targeted scan selects that one RomFS file.

Upstream reports Career races on an AYN Odin 3 with both Qualcomm and Turnip. Pause and results screens can slow to 9–17 fps.

## Preparation

Check the [build IDs](game.tsv) before preparing. Compare the [targeted file list](shader_files.tsv) against a full split and confirm that the [shader map](shader_map.tsv) matches.
