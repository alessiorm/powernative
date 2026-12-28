# Inscryption (`010027F017B12000`)

## Status

Experimental Android profile. Enable with `-PnxExperimentalGames=010027F017B12000`. [Upstream profile and Android observations](https://github.com/igawa6/peanuts-native/commit/f949491781655b7876ff0809e2a2121089a1f2dc). Banana Native gameplay and preparation from a real dump remain unverified.

Update 1.41.2 (v196608), SDK 14.3.0. Unity 2019.4.39f1 uses IL2CPP and NVN. Keep the 5 GiB reservation and alias region for the game's heap.

The upstream AYN Odin 2 runs reached the first card battle at the game's 30 fps interval on Qualcomm 512.676 and Turnip T30. Use Continue on a new save. Later acts remain unverified.

## Preparation

The [registered builds](game.tsv) select the modules. The [source list](shader_files.tsv) supplements targeted shader discovery. Check the resulting tables against the full split before promoting the profile.
