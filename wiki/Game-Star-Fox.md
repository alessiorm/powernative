# Star Fox (`0400E88025B1A000`)

On a 12 GB AYN Thor, Star Fox 1.2.0 reached the flight tutorial at about 55 fps with Turnip v27.0.0-R3, **RAM saver Strong** and the 720p display setting below. The picture is softer at that setting.

<!-- TODO screenshot: Star Fox gameplay -->

## At a glance

| | |
|---|---|
| Version | update 131072 (the package the profile was made for) |
| Result so far | Steering tested in the flight tutorial. One player reported finishing the game on an unspecified device. |
| Frame rate | About 55 fps in the tutorial at the 720p display setting, compared with 12-13 fps on Auto. The opening cinematic ran more slowly. |
| Memory | Android closed the game during the opening scene at default settings on the 12 GB Thor |
| Driver | Turnip v27.0.0-R3. The Thor’s system driver showed severe corruption at the title screen. See [GPU drivers](GPU-Drivers). |
| Package | A `.nup` of about 30 GB (base game plus update). It carries no name or icon, so the app shows the game's name from its own list and a placeholder version `v131072` |

## What to expect

- **First Prepare:** the game has about 2,900 shaders and a 14.5 GB archive. Let it finish with the phone charged ([First start and Prepare](First-Start-and-Prepare)).
- **Picture** - The game can request a larger display buffer than the phone screen. The 3D scene label alone does not tell you how many pixels the game draws.
- **Sound, video and camera features:** the game's movie and camera modules are supported well enough to start. Nothing about online play is tested.
- **Fonts:** menu text depends on your phone's fonts. A fix for missing text is in, and a phone check is still open.

## Settings that matter for this game

For the tested settings on the 12 GB Thor, open Star Fox and select **Performance**.

1. Choose **Turnip v27.0.0-R3** as the GPU driver. Leave the upscaler at **GSR 2**.
2. Set **Resolution** to **Performance (720p)** and **3D scene** to **Request no dynamic resolution**. Balanced uses 1080p, Quality uses 1440p and Auto uses the docked default.
3. Expand **Advanced** and set **RAM saver** to **Strong**.
4. The test also set the engine scales explicitly. To reproduce it, add the following line in **Extra environment**. Keep unrelated entries and restart the game.

```text
DM_GAME_ARGS_ADD=-render_resolution_scale_console=0.5 -render_resolution_scale_handheld=0.5 -no_render_dynres_enabled
```

Star Fox 1.2.0 supports four display sizes. The 3D scene is rendered at a lower resolution before upscaling. The scene can change with the level and GPU load.

| Display setting | Display size | Measured 3D input at startup |
| --- | --- | --- |
| 720 | 1280x720 | 512x288 |
| 1080 | 1920x1080 | 768x432 |
| 1440 | 2560x1440 | 1024x576 |
| Auto (docked) | 3840x2160 | 1536x864 |

Even at 720p, Android can close the game during the opening scene on a 12 GB device. Remove the test line and restore your previous Resolution and 3D scene choices to undo the changes. An existing `DM_DISPLAY_RES` override takes precedence over the picker. No shader rebuild is needed.

<!-- TODO screenshot: Game settings page of Star Fox (Upscaler and 3D scene) -->

## Known issues

- Only one start-to-finish play is reported, without phone or driver details. Online modes are not tested.
- Memory pressure on 8 GB or 12 GB phones has not been tried.
- No Android-specific problems are listed yet. Please open an issue with the log if something goes wrong ([Troubleshooting](Troubleshooting)).

More games: [Games](Games). Phones that were tested: [Tested devices](Tested-Devices).
