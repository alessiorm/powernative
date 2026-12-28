# NBA 2K26 (`0100CBF022E18000`)

## Status

Experimental Switch profile for updates 1.03 (v196608) and 1.10 (v655360), SDK 19.3.11. Select it with `-PnxExperimentalGames=0100CBF022E18000`. Banana Native gameplay and real archive decoding remain unverified. The host frame limiter defaults to 30 fps. This profile leaves the game's own frame lock, network features and career logic unchanged.

## Preparation

The [upstream union](https://github.com/igawa6/peanuts-native/commit/7e25fe93) contains 63,372 keys and 2,756 pairs. [Optional keys](shader_optional.tsv) cover shaders unique to each update. The map records the first occurrence of a key. The reader resolves member offsets from the installed update's own index, including during targeted scans.

## Open

Compare independent full scans of both updates with the union and check LZNA decoding with the game's decoder. Verify arena lighting, boot, audio and a match on both Android drivers.

## Found on this game

- [Visual Concepts archives and embedded shader ZIPs](../../../docs/reference/shaders.md#visual-concepts-archives-and-embedded-shader-zips)
