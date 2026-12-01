# Phone rounds

Status: written from how the rounds were run up to v0.3.53.

The unit tests cannot say that a game still reaches its frame loop, so a release gets one short phone round. The full procedure and the switches are in [android/TESTING.md](../../android/TESTING.md); this page is what to run and how to compare.

## Rules

- **The test app only** (`dev.nxnative.android`, `./gradlew apk` without `-PnxLive`), never the release app. Never delete or overwrite a save folder: copy a save to a new folder for each run and point the run at it with `DM_SAVE` ([Saves](../../android/TESTING.md#saves)).
- **About 20 seconds of walking play per run**, after the load is done. Measure while moving, not standing still: a standing scene hides what the camera reveals. A load is slow, not a failure; never stop a game during one.
- **Two drivers per round**: the phone's system driver and a Turnip driver through `DM_VK_DRIVER` ([Custom GPU drivers](../../android/README.md#custom-gpu-drivers)). Never tune only for the newest GPU generation. Mario Kart World runs on Turnip only (the Qualcomm system driver bleeds white).
- **Force-stop the app afterwards.** If several people share a phone, agree on who has it before starting a run.
- Say in the pull request or the notes which games, which versions, which phone and driver ran, and what did not.

## A round

Donkey Kong Bananza (both drivers), Mario Kart World (Turnip), Ocarina of Time at Castle Town and Hyrule Field (both drivers), and any game the release touched. Add Pokopia when you have a save past its language screen.

For each run: start the game with the copied save, tap through the start-up notice, wait for the `[mark] frame` log line (`DM_MARK_DRAWS`), hold, take a screenshot, force-stop, and read the log: crash count, `[RED]` lines, pace lines. `scripts/log_digest.py` summarises a log.

## Benchmark saves

For speed comparisons every run must start from the same save, so numbers compare across builds and drivers. Make read-only seeds once, for example Ocarina of Time at Castle Town (market), Hyrule Field and Kokiri Forest, one slot each as `slot_00` plus `account.sav` and `option.sav`, and copy a fresh folder for each run. Keep seeds in the game's work folder, never in the repository. Compare only runs from the same seed, and take one screenshot at the start of a new seed or build to confirm the place.

## Boot check

For a quick "does it still start" check, a shell script can run the steps above for one game: start it, wait for the frame mark, hold, screenshot, force-stop and print the crash and `[RED]` counts. It does not measure speed.
