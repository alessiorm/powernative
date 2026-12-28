# THEATRHYTHM FINAL BAR LINE (`010081B01777C000`)

## Status

Provisional Switch 1 profile for 1.0.5 (`v327680`), SDK 13.3.5. The game uses Unity 2021.2.19f1 IL2CPP, FMOD, NintendoSDK_movie and NVN. See the [build IDs and memory settings](game.tsv) and the [upstream game note](https://github.com/seedds/nxnative/blob/98e313f7f5f96d93bdb5b520d7d31c55c6fe496f/dm/games/010081B01777C000/README.md).

## Preparation

The [manifest](pso_manifest.tsv) lists 710 upstream pipeline keys. Prepare must generate Android shaders from the matching dump.

## Open on Android

Check bundle extraction, serialized shader layouts and memory use through the first scene. Gameplay has yet to be verified here.
