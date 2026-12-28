# Darksiders Warmastered Edition (`0100E1400BA96000`)

## Status

Provisional Switch 1 profile for 1.0.0 (`v0`), SDK 5.6.0. The game uses Vigil / Kaiko (Keen, Havok, FMOD, Scaleform) and NVN. See the [build IDs and memory settings](game.tsv) and the [upstream game note](https://github.com/seedds/nxnative/blob/98e313f7f5f96d93bdb5b520d7d31c55c6fe496f/dm/games/0100E1400BA96000/README.md).

## Preparation

The [manifest](pso_manifest.tsv) lists 176 upstream pipeline keys. Prepare must generate Android shaders from the matching dump.

## Open on Android

Check module rewriting, graphics initialization and the first playable scene on system and Turnip drivers. Gameplay has yet to be verified here.
