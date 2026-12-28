# Life is Strange 2 (`0100FD101186C000`)

## Status

Provisional Switch 1 profile for 1.1.0 (`v65536`), SDK 13.3.0. The game uses Unreal Engine 4.26, Wwise, CRIWARE and NVN. See the [build IDs and memory settings](game.tsv) and the [upstream game note](https://github.com/seedds/nxnative/blob/98e313f7f5f96d93bdb5b520d7d31c55c6fe496f/dm/games/0100FD101186C000/README.md).

## Preparation

Upstream has no prewarm capture for this profile. Prepare must discover the shaders in the dump.

## Open on Android

The upstream Mac run needed the Unreal thread timeout disabled. Keep the watchdog active here and check the opening transition for a stall.

Check shader archive discovery, allocator reservations and the first playable map. Gameplay has yet to be verified here.
