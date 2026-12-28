# SpongeBob SquarePants: Titans of the Tide (`0100A0902789A000`)

## Status

Experimental Switch profile for the base release 1.4.0, SDK 20.5.6. [GJR787878's upstream profile](https://github.com/igawa6/peanuts-native/commit/35e8670ab91a1642c28d00ace674af97e40fb54e) reports gameplay on Turnip. Banana Native has no device result yet. Select it with `-PnxExperimentalGames=0100A0902789A000`.

## Preparation

The [build row](game.tsv) covers main, subsdk0 and sdk. Unreal Engine 4 uses IoStore and a pak. The shader map names virtual Unreal archives. The upstream file list contains no physical RomFS paths. Check the full split against 19,563 shader keys and 16,804 vertex and pixel pairs.

## Open

Verify startup, audio, input and sustained play on both drivers. Keep game pacing while validating this build. The upstream high refresh rate override depends on profile features unavailable here.
