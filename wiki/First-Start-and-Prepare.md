# First start and Prepare

Each game is set up once. The result is a **pack**, which the app calls the **game setup**: its code rewritten for Android and its shaders translated for Vulkan. You can do this on the phone alone, or on a Windows PC or a Mac, which is much faster. This page covers adding the game and both ways to prepare it. Nothing is uploaded anywhere.

## Phone only

Since 0.3.40 a Switch 2 game's setup on the phone can skip the shaders: the game starts at once and the app builds the shaders it needs while you play ([Live shader building](Live-Shader-Building)). Building all shaders up front stays available. The setup asks for shaders only when the game could not play without them; otherwise building them is offered as **Recommended**, never forced.

1. **Copy your dump** to the phone, for example to `Switch2/DonkeyKongBananza`.
2. [Install the app](Installation) and allow **All files access** (or skip it, see [Saves and storage](Saves-and-Storage#storage-access)).
3. Tap **Add game** and choose **A folder** (it adds every game inside, and new ones you put there later) or **One game file** (a `.nup`, `.nx` or `.nsp` file). Without All files access, **Allow All files access** is offered there too.
4. The app checks the files and asks **Set up ...** Tap **Set up**. While it works, the game's **Files and setup** tab has a **Setting up** row to stop it or delete its working files.
5. When the card says it is ready, tap **Play** ([Playing](Playing)).

What to expect during the setup:

- It runs in the background with a notification. **Pause** and **Resume** on the game's card stop and continue it.
- Keep the phone on the charger. If the screen going off stops it, turn on Settings > **Keep the screen on during setup**.
- A hot phone does not pause the setup: a step that starts hot uses one worker, so it is slower. A battery under 20 % that is not charging does pause it ("Paused: battery") and it goes on when charging.
- **How long:** the project's pages disagree and it depends on the game: "about an hour per game" (getting-started guide) and "about 20-45 minutes, mostly translating shaders" for the first setup (main page). Mario Tennis Fever (`0400D4201C6EA000`) has 35,045 shaders and takes much longer. Not measured on a range of phones yet.
- The setup is incremental: later runs reuse existing shaders and only rewrite code when its key changes (a few minutes).
- If it stops, the card says why and offers **Retry**. Close other apps if memory ran out; free space if storage is full.
- A computer is recommended for Mario Kart World (`0400C3F00006E000`).

## Preparing on a PC or a Mac

A Mac prepares Donkey Kong Bananza (`040074A01BF12000`) in about 10-15 minutes. The Mac packer is tested; the Windows one is new and not yet tested on a real PC, so please report how it goes.

1. Get the project's repository from the [official site](https://git.eden-emu.dev/Wick3dPhant0m/BananaNative) (clone or download). Double-click `scripts\bananative.bat` (Windows) or `scripts/bananative.command` (Mac).
2. The first time, it asks for a folder for its tools and installs them there (Python, the shader tools and the .NET runtime, about 400 MB).
3. In the window, pick the game (**.nup file...** or **Dump folder...**) and click **Prepare**. **Stop** ends it; the next run goes on from where it stopped.
4. The pack ends up in `<title ID>-work/android-pack` next to the game folder (about 250-400 MB). **Show pack** opens it.
5. Copy the game folder to the phone, and either:
   - copy only `android-pack` beside it as `Switch2/<title ID>-work/android-pack`, then tap **Add game** and pick the game folder: the app finds the pack; or
   - copy `android-pack` anywhere, tap **Add game**, and when the app asks **Set up ...** choose **Use a game setup...** > **A setup folder (with pack.tsv and shaders/)**.

If it fails, the window's log and tool check say what is missing; `scripts/bananative.command check` (or `scripts\bananative.bat check`) checks the tools again.

## Moving a pack between phones

The game's ... button > **Export game setup...** writes one `.zip` you can keep or move; **Import game setup...** takes it (or a pack folder) back. Both need All files access. See [Updates](Updates#after-an-app-update) for what happens to the shaders when the app updates.

## Version warnings

If your dump is another version than the one the game was tested with, the card says it is untested; it may still work and the app asks before it starts. If a game is "Not in this app version", your app does not include it (Settings > **About** lists the games).

<!-- TODO screenshot: the Prepare progress card -->

## Next

[Playing](Playing) · [Troubleshooting](Troubleshooting)
