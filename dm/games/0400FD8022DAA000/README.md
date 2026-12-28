# Super Mario Galaxy 2 – Nintendo Switch 2 Edition (`0400FD8022DAA000`)

## Status

Provisional Switch 2 profile for 1.4.0 (`v393216`), SDK 20.5.16 (Ounce). The game uses NERD's Hagi Wii layer (recompiled PowerPC) and Vulkan. See the [build IDs and memory settings](game.tsv) and the [upstream game note](https://github.com/seedds/nxnative/blob/98e313f7f5f96d93bdb5b520d7d31c55c6fe496f/dm/games/0400FD8022DAA000/README.md).

## Preparation

Handheld mode uses the touch screen for the pointer during file selection and play. Docked mode relies on Joy-Con motion.

Upstream has no prewarm capture for this profile. The [capture list](vk_capture.tsv) records runtime shader identifiers.

## Open on Android

Verify the handheld and docked swapchain dimensions and rendering through the guest Vulkan layer. Gameplay has yet to be verified here.
