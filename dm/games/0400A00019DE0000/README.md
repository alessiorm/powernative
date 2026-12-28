# Hades II – Nintendo Switch 2 Edition (`0400A00019DE0000`)

## Status

Provisional Switch 2 profile for 1.0.132876 (`v0`), SDK 20.5.15 (Ounce). The game uses Supergiant Games' engine, FMOD and NVN2. See the [build IDs and memory settings](game.tsv) and the [upstream game note](https://github.com/seedds/nxnative/blob/98e313f7f5f96d93bdb5b520d7d31c55c6fe496f/dm/games/0400A00019DE0000/README.md).

## Preparation

The [manifest](pso_manifest.tsv) lists 37 upstream pipeline keys. Prepare must generate Android shaders from the matching dump.

## Open on Android

Check module rewriting, graphics initialization and the first playable scene on system and Turnip drivers. Gameplay has yet to be verified here.
