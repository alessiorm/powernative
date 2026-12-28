# PowerSlave Exhumed (`01008E100E416000`)

## Status

Provisional Switch 1 profile for 1.0.1624 (`v131072`), SDK 13.3.2. The game uses KEX Engine and NVN. See the [build IDs and memory settings](game.tsv) and the [upstream game note](https://github.com/seedds/nxnative/blob/98e313f7f5f96d93bdb5b520d7d31c55c6fe496f/dm/games/01008E100E416000/README.md).

## Preparation

The [manifest](pso_manifest.tsv) lists 16 upstream pipeline keys. Prepare must generate Android shaders from the matching dump.

## Open on Android

The KEX renderer argument selects the alternate NVN path shipped in `switch.kpf`. This upstream workaround uses geometry emulation. Verify the default Vulkan path separately.

Check module rewriting, graphics initialization and the first playable scene on system and Turnip drivers. Gameplay has yet to be verified here.
