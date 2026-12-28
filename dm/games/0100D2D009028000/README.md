# INSIDE (`0100D2D009028000`)

## Status

Experimental Android profile. Enable with `-PnxExperimentalGames=0100D2D009028000`. [Upstream profile and Android observations](https://github.com/igawa6/peanuts-native/commit/f6adf6f7d374b21a251c53abda5f6e5d97c14e43). Banana Native gameplay and preparation from a real dump remain unverified.

Update 1.0.3 (v196608), SDK 3.5.2. Unity 5.6.4p1 uses IL2CPP and NVN. The base 1.0.0 build is registered but untested. Four shader keys occur only in that build. The game uses zero-to-one depth.

On a vivo V2404 the upstream Turnip runs reached player control at the game's 30 fps interval. The Qualcomm system driver showed coloured blocks and a GPU hang. This remains open.

## Found on this game

- [Unity Shader layouts written out for players without bundles](../../../docs/reference/shaders.md#unity-shader-layouts-written-out-for-players-without-bundles).

## Preparation

The [registered builds](game.tsv) select the modules. The [source list](shader_files.tsv) supplements targeted shader discovery. Check the resulting tables against the full split before promoting the profile.
