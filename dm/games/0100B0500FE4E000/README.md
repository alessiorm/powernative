# Good Job! (`0100B0500FE4E000`)

## Status

Provisional Switch profile for the 1.0.0 base game (v0), SDK 9.3.1. Unity 2018.4.14f1 uses IL2CPP, FMOD and NVN. The [build row](game.tsv) covers main, subsdk0 and sdk. Select the profile with `-PnxExperimentalGames=0100B0500FE4E000`.

[Filip722’s upstream run](https://github.com/igawa6/peanuts-native/commit/19f041a8f6b786c7a9bf978a4bfb06e49140a008) reached Room 101 on an AYN Thor with Turnip 27.0.0-R2. Banana Native gameplay remains unverified.

## Fast Prepare

The upstream targeted split scanned [58 of 203 RomFS files](shader_files.tsv) and matched the full scan's 8,701 keys. The profile includes the [supplemental Unity pairs](pso_pairs.tsv) used for vertex output padding.

## Memory and pacing

The upstream runtime expands the 39-bit address space to a 64 GiB virtual alias region. The explicit reservation keeps the original space for the heap, stack and front of the mapping. The observed alias watermark was about 3.21 GB.

[Upstream pacing tests](https://github.com/igawa6/peanuts-native/commit/3019a683f8ef680611779106f620fab1602f765d) support a 30 fps default. The optional 60 fps mode needs a longer run to check simulation speed and sustained pacing.

## Open

Regenerate the library and compare the targeted and full scans in Banana Native. Check the uniform objective, lift and projector interactions on both system and Turnip drivers.
