# Atelier Lydie & Suelle: The Alchemists and the Mysterious Paintings DX (`01001A5014220000`)

## Status

Provisional Switch 1 profile for 1.0.3 (`v196608`), SDK 10.6.0. The game uses Gust's engine on Koei Tecmo's KTGL and NVN. See the [build IDs and memory settings](game.tsv) and the [upstream game note](https://github.com/seedds/nxnative/blob/98e313f7f5f96d93bdb5b520d7d31c55c6fe496f/dm/games/01001A5014220000/README.md).

## Preparation

The [manifest](pso_manifest.tsv) lists 104 upstream pipeline keys. Prepare must generate Android shaders from the matching dump.

## Open on Android

The [boot rule](patches.py) checks for the system-load banner race. A fast load can miss the in-flight status and leave the closed banner waiting on a timer that never starts. Verify the match and transition into the title screen. Gameplay has yet to be verified here.
