# Is This Seat Taken? (`0100B1F023E08000`)

## Status

Experimental Android profile. Enable with `-PnxExperimentalGames=0100B1F023E08000`. [Peanuts Native profile and test notes](https://github.com/igawa6/peanuts-native/commit/2346785d39634e694d33e893a30190f36bfa9578). Preparation from a real dump and gameplay on Banana Native remain unverified.

Update 1.0.1 (v65536), SDK 19.3.9. Unity 2022.3.58f1 uses IL2CPP. The profile makes the upstream default stack and application pool sizes explicit for Banana Native.

Upstream reports 60 fps through the first three Barcelona levels on an AYN Odin 2 with Turnip T30. Later levels remain unverified.

## Preparation

Check the [build IDs](game.tsv) before preparing. Compare the [targeted file list](shader_files.tsv) against a full split and confirm that the [shader map](shader_map.tsv) matches.
