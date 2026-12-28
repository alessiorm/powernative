# Mods

Every Switch and Switch 2 game can use **RomFS data mods**. These replace or add files when the game starts. The original dump stays unchanged. Check that the mod supports your exact game version and edition. A game update may change the names or contents of the files it reads.

## Add a mod

1. Get the author's ZIP. Banana Native includes no mods.
2. Open the game's settings, select **Game**, then **More** and **Mods**. After the first import, **Mods** appears in Game options.
3. Choose **Import mod (.zip)…** and select the archive. Keep the launcher open while it extracts the files into app storage.
4. Start the game. If the mod adds shaders, the launcher tries to prepare them at startup.

## ZIP layout

A ZIP can contain a flat tree of game files, a folder named after the ZIP or a numeric version, or a single `romfs` folder inside an enclosing folder. These examples all install `UI/cmn/menu.sarc` for the selected game.

```text
UI/cmn/menu.sarc
My Mod/romfs/UI/cmn/menu.sarc
atmosphere/contents/<title ID>/romfs/UI/cmn/menu.sarc
```

With an explicit `romfs` folder, screenshots and instructions beside it are ignored. For a pack with multiple title IDs, only the matching game's tree is installed. If the ZIP contains several variants for the same game, put the chosen variant's `romfs` folder in its own ZIP. For a RAR or 7z archive, extract it first and zip the chosen folder.

Add-on files go under the add-on title ID's own `romfs` folder. You can bundle them with the base game files in the same ZIP. The toggle controls both. The matching DLC must already be installed.

## Version-specific mods

Prepare the game before importing. If you already imported an older ZIP, remove the imported copy and import it again to run the converter. A converted mod applies only to the build it was imported for. After updating the game, import it again if the new version is supported.

| Game | Mod | What to import |
| --- | --- | --- |
| Mario Kart 8 Deluxe 4.0.1 | Dark Mode by DCaedus | Import the ZIP. Three layouts change while the current menus stay in place. |
| Mario Kart 8 Deluxe 4.0.1 | CTGP Deluxe 1.1.1 | Import a ZIP with the original RomFS tree including the plugin marker. The experimental conversion maps 64 courses into existing slots. Cups 13–16 use the Booster Course Pass. Plugin features and extra slots are unavailable. |
| Mario Kart 8 Deluxe 4.0.1 | Omega or Omega Lite | Use the experimental desktop step below. It selects replacement courses, drivers, karts, objects, race assets, streams and menu pictures. Old layouts, text and executable changes are omitted. |
| Mario Kart World 1.8.0 and 1.9.0 | 14 Added Hidden Tracks or Track List | Import one original ZIP at a time. Recognized 1.8.0 archives are converted on 1.9.0. Both mods replace the same archive. The Windows plugin is unsupported. |

For Omega, run this from the repository with your local archive and a new output directory. You can also supply a ZIP or a single extracted variant. RAR input needs `bsdtar`.

```sh
python3 scripts/mod_data.py --game 0100152000022000 --recipe omega Omega.rar omega-parts
```

Import every resulting ZIP and keep the parts enabled together. Use only one course pack at a time. Full CTGP and Omega releases and the extra World course selections still need gameplay testing.

## Executable mods on Android

The native packer accepts a ZIP with `exefs/<module build ID>.ips`, `.ips32` or an IPSwitch `.pchtxt` file with an `@nsobid-` line. Separate patch folders in one ZIP can target the same module if their edits do not overlap. The selected game build must match. The launcher asks before running code. Only approve mods you trust because they can access game data and saves.

The first start rewrites affected modules in the app cache. Disable the mod to use the original modules again. Overlapping edits, edits that conflict with Android rewriting and a native aspect ratio variant cannot be combined. If preparation fails, check the game version and try one mod at a time.

## Order and removal

Tap a mod to turn it off or remove it. Turning it off keeps the files on the device. Removing it deletes the imported copy. Changes apply at the next start.

The first enabled mod in alphabetical order wins when several replace the same file. Files inside game archives are not merged. To choose priority, give ZIPs names such as `01 UI.zip` and `02 Full Pack.zip` before importing. Built-in resolution and UI overlays take precedence.

## Limits

- A ZIP can contain up to 200,000 files and 6 GiB of expanded data. Allow room for the whole archive during extraction.
- Replacement ExeFS modules, plugin loaders and external plugins are unsupported.
- Link Play does not compare mods between devices. Keep them the same on both sides.
