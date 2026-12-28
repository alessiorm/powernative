# Assassin's Creed Shadows (`04008150213A2000`)

## Status

Provisional Switch 2 profile for 1.0.21 (`v0`), SDK 21.4.3 (Ounce). The game uses Ubisoft Anvil, Havok, Wwise, Oodle, DLSS and NVN2. See the [build IDs and memory settings](game.tsv) and the [upstream game note](https://github.com/seedds/nxnative/blob/98e313f7f5f96d93bdb5b520d7d31c55c6fe496f/dm/games/04008150213A2000/README.md).

## Preparation

The [manifest](pso_manifest.tsv) lists 383 upstream pipeline keys. Prepare must generate Android shaders from the matching dump. The [upstream observations](upstream/shader_seen.tsv) are kept for comparison. Both packers need a matching `shader_map.tsv` to apply a selection. Until that map is available and the selection is verified, Prepare uses the full set from the dump.

## Open on Android

Confirm extraction of the Anvil shader archives and NVN2 translation before launch. Gameplay has yet to be verified here.
