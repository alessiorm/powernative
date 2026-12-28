# RichMan 10 (`0100C1E01666E000`)

## Status

Provisional Switch 1 profile for 1.0.0 (`v0`), SDK 10.4.1. The game uses Unity 2019.4.3f1 IL2CPP, FMOD and NVN. See the [build IDs and memory settings](game.tsv) and the [upstream game note](https://github.com/seedds/nxnative/blob/98e313f7f5f96d93bdb5b520d7d31c55c6fe496f/dm/games/0100C1E01666E000/README.md).

## Preparation

The [manifest](pso_manifest.tsv) lists 70 upstream pipeline keys. Prepare must generate Android shaders from the matching dump.

## Open on Android

Check bundle extraction, serialized shader layouts and memory use through the first scene. Gameplay has yet to be verified here.
