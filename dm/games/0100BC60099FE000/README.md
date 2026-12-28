# Iconoclasts (`0100BC60099FE000`)

## Status

Experimental Android profile. Enable with `-PnxExperimentalGames=0100BC60099FE000`. [Upstream profile and Android observations](https://github.com/igawa6/peanuts-native/commit/e68d969f0a8134df533bfe19512ef796523d1f39). Banana Native gameplay and preparation from a real dump remain unverified.

Update 1.15p (v65536), SDK 5.3.0. The engine uses NVN and stores 91 shader pairs in Assets.dat.

The upstream AYN Odin 2 runs reached player control and the first save point at 60 fps on Qualcomm 512.676 and Turnip T30. Later areas remain unverified.

## Preparation

The [registered builds](game.tsv) select the modules. The [source list](shader_files.tsv) supplements targeted shader discovery. Check the resulting tables against the full split before promoting the profile.
