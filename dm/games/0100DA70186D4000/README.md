# Pinball FX (`0100DA70186D4000`)

## Status

Provisional Switch 1 profile for 1.7.0.0 (`v1507328`), SDK 14.3.0. The game uses Unreal Engine 4.27.2, PhysX 3.4.0 and NVN. See the [build IDs and memory settings](game.tsv) and the [upstream game note](https://github.com/seedds/nxnative/blob/98e313f7f5f96d93bdb5b520d7d31c55c6fe496f/dm/games/0100DA70186D4000/README.md).

## Preparation

The [manifest](pso_manifest.tsv) lists 456 upstream pipeline keys. Prepare must generate Android shaders from the matching dump.

## Open on Android

Check shader archive discovery, allocator reservations and the first playable map. Gameplay has yet to be verified here.
