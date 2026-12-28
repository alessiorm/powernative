# Executable mod audit

Reviewed Banana Native at `4a98c6ae` plus the working tree's RomFS importer on 2026-12-24. The test target was an AYN Thor running Android 13 on ARM64. This report covers Switch code and Android libraries built from source. Windows plugins are outside the scope.

## Initial importer behavior

Running the checkout's `Mods.java` on Android with synthetic ZIPs confirmed that ExeFS modules, IPS and PCHTXT packages are refused. A ZIP containing only `romfs/skyline/plugins/demo.nro` or `engage/mods/demo/plugin.nro` imports as ordinary overlay files. An import success message therefore cannot establish plugin support. The test used the generic importer without a conversion recipe. A recognized recipe such as CTGP Deluxe can deliberately consume a plugin marker and discard the code.

## Porting decisions

| Capability | Peanuts implementation | Banana Native integration required |
| --- | --- | --- |
| IPS, IPS32, PCHTXT | [Patch selection](https://github.com/igawa6/peanuts-native/blob/7c57a85bcc13d38b0824a0432d3a1f9f2fe09f0b/dm/tools/patch_ips.py) and [format readers](https://github.com/igawa6/peanuts-native/blob/7c57a85bcc13d38b0824a0432d3a1f9f2fe09f0b/dm/tools/ips.py) operate on the decompressed module before Android rewriting. | Start here. Bind patches to the selected module build. Report an unmatched set to the player. Keep an independent modded pack keyed by base build, enabled files, priority and rewriter version. Reject conflicts with required rewriter changes. |
| Replacement and additional ExeFS modules | [ModBuild](https://github.com/igawa6/peanuts-native/blob/7c57a85bcc13d38b0824a0432d3a1f9f2fe09f0b/android/app/src/main/java/dev/peanuts/build/ModBuild.java) composes modules in console order. The [packer](https://github.com/igawa6/peanuts-native/blob/7c57a85bcc13d38b0824a0432d3a1f9f2fe09f0b/scripts/pack_android.py) distinguishes mod-supplied builds and tracks references between modules. | [PackCheck](../../android/app/src/main/java/dev/nxnative/android/PackCheck.java) currently hashes dump modules. Track both original and supplied identities. [main.c](../../dm/host/main.c) passes the profile module count to [pack_modules](../../dm/host/pack_modules.h). An oversized list falls back to stock. Resolve capacity and validate the list before launch. The packer, rewriter and loader must agree on cross-module references. |
| Switch NRO plugins | [ModStore](https://github.com/igawa6/peanuts-native/blob/7c57a85bcc13d38b0824a0432d3a1f9f2fe09f0b/android/app/src/main/java/dev/peanuts/mods/ModStore.java) discovers Skyline and SD-card plugins. The packer deduplicates and rewrites them alongside game NROs. | Reuse [loader.c](../../dm/host/loader.c) and [hle_ro.c](../../dm/host/hle_ro.c). Preserve SD-card paths separately from RomFS. A compatible game-side loader must request each plugin and supply its imports. Discovery alone does not establish Skyline or Cobalt compatibility. |
| Bundled Android extensions | [hle_mod.c](https://github.com/igawa6/peanuts-native/blob/7c57a85bcc13d38b0824a0432d3a1f9f2fe09f0b/dm/host/hle_mod.c) selects a library shipped with the build when the loaded modules request its callbacks. | Keep these separate from user ZIPs. Peanuts assigns 35 and 36 to [CTGP](https://github.com/igawa6/peanuts-native/blob/7c57a85bcc13d38b0824a0432d3a1f9f2fe09f0b/dm/mods/ctgp/ctgp.h) and 37 to [FighterZ](https://github.com/igawa6/peanuts-native/blob/7c57a85bcc13d38b0824a0432d3a1f9f2fe09f0b/dm/mods/dbfz/dbfz.h). [Banana Native](../../dm/host/dm.h) already assigns all three to Ocarina of Time. Allocate distinct IDs across the host, profile and extension and test existing packs. |

For Mario Kart 8 Deluxe, Peanuts' [extra cups and HUD](https://github.com/igawa6/peanuts-native/tree/7c57a85bcc13d38b0824a0432d3a1f9f2fe09f0b/dm/mods/ctgp) depend on its matching profile and conversion recipe. The original 32-bit CTGP plugin cannot run in the 64-bit 4.0.1 process. Banana Native's current recipe replaces existing slots. Adding cups requires a separate port, including handling the extra records separately from the game's own save data.

## Component tests on the device

All tests ran in temporary storage outside the app using synthetic inputs. The Python runner used the test APK's Python 3.14 runtime, packages and shared helper modules, with Peanuts' packer, patch tools and rewriter. The Java runner used Android ART with the upstream planner and test cases. The native tests were cross-compiled for ARM64 with the Android NDK.

| Device check | Result |
| --- | --- |
| Peanuts Python suites | 65 passed across `test_ips` (19), `test_patch_ips` (22), `test_pack_android_mods` (8), `test_mod_nros` (4) and `test_xmod` (12). The last suite includes Android rewriting of synthetic modules. |
| Peanuts module planner | All 10 `test_mod_build` cases passed on ART. An additional fixture found both plugin paths and ignored unrelated NRO files and SD-card homebrew. |
| Peanuts native libraries | `t_mod` loaded the actual ARM64 CTGP and FighterZ libraries with a test host, including conflict and build selection checks. `t_mk8_cups` and `t_mk8_hud` passed against synthetic game state. |
| Banana Native host | `t_nro` passed with the Android platform layer, including load, unload, rebinding, isolation and refusal. `t_pack_modules` confirmed rejection of a list over capacity. |

## In-game test on the device

A separate [Mario Kart 8 Deluxe test](../../dm/games/0100152000022000/README.md#exefs-mod-test) exercised a real ExeFS patch. The test unpacked the installed test APK's Python runtime and tools into temporary storage on the phone. It used the [Peanuts patch reader](https://github.com/igawa6/peanuts-native/blob/d7a7f797d78df3be0c2b308fe1651712bc3f6c9b/dm/tools/patch_ips.py) and [IPS parser](https://github.com/igawa6/peanuts-native/blob/d7a7f797d78df3be0c2b308fe1651712bc3f6c9b/dm/tools/ips.py) from the earlier MIT snapshot. Both source files matched the later audited snapshot byte for byte.

The test applied a locally generated IPS32 file to a copy of the dump's main module before the APK's Android rewrite. A different build ID selected no patches. An independent PCHTXT file produced a byte-identical input to the rewriter. Only the IPS32 result went through the modded game launch. The unmodified module was also rewritten with the same APK tools so changes between packer versions could not affect the binary comparison.

These runs used explicit pack selection in the test app with separate copied saves. The original runs predated launcher integration.

## Standard patch support

The native launcher now imports build-matched IPS, IPS32 and PCHTXT files. It asks for confirmation before preparing a private module directory and returns to the stock pack when the patches are disabled. The [game note](../../dm/games/0100152000022000/README.md#exefs-mod-test) records the ARM64 and course selection checks. Extra startup modules and external plugins remain outside this change.

## Source and attribution

The tested Peanuts source is [revision 7c57a85](https://github.com/igawa6/peanuts-native/tree/7c57a85bcc13d38b0824a0432d3a1f9f2fe09f0b), immediately before the [root license change](https://github.com/igawa6/peanuts-native/commit/14fcdcac2a). Its [MIT notice](https://github.com/igawa6/peanuts-native/blob/7c57a85bcc13d38b0824a0432d3a1f9f2fe09f0b/LICENSE) names seedds, Swap2-Native contributors and EddizEge. Preserve that notice and check file-specific terms when porting. Credit igawa6 and the Peanuts Native contributors, davdxpx for CTGP support and the CTGP Deluxe team for the mod. The [Android notice](../../android/NOTICE.md) credits the earlier MIT snapshot used for the data converter and patch readers.
