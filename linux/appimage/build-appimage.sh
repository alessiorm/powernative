#!/bin/sh
# Builds BananaNative-<version>-aarch64.AppImage on an x86_64 or arm64 machine with Docker (the cross image of linux/build.sh):
#   linux/appimage/build-appimage.sh [title ID ...]      default: every game the Android app lists (nxGames in android/app/gradle.properties)
# One host goes in with the profiles of all those games, as the APK's libnxhost.so (linux/build.sh), and a link nxhost_<title ID> to it per game: the name it is
# started by selects the profile. Output: linux/build/appimage/
# Downloads appimagetool (x86_64) and the aarch64 AppImage runtime from the AppImage project's GitHub releases on first use, and fontTools from PyPI.
# The pins: a version and the sha256 GitHub lists for the asset on its release page (a cached file is checked again on every run, a download before use).
APPIMAGETOOL_VERSION=1.9.1
APPIMAGETOOL_SHA256=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
RUNTIME_VERSION=20251108   # (github.com/AppImage/type2-runtime: runtime-aarch64)
RUNTIME_SHA256=00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444
FONTTOOLS_VERSION=4.69.1   # (as .github/requirements/lint.txt; a wheel, not hash-checked)
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd); HERE="$ROOT/linux/appimage"; OUT="$ROOT/linux/build/appimage"; APPDIR="$OUT/AppDir"; TOOLS="$OUT/tools"
IDS="$*"
[ -n "$IDS" ] || IDS=$(sed -n 's/^nxGames=//p' "$ROOT/android/app/gradle.properties" | tr ',' ' ')
VER=$(git -C "$ROOT" describe --tags --always 2>/dev/null | sed 's/^v//'); VER=${VER:-dev}

rm -rf "$APPDIR"; mkdir -p "$APPDIR/usr/bin" "$APPDIR/usr/lib/sdl3" "$TOOLS"
# (not piped: a pipe's status is its last command's, and a failed build would leave an earlier linux/build/catalog/nxhost, of other games, to be copied)
echo "== host: $(echo $IDS | wc -w) games"; "$ROOT/linux/build.sh" "$(echo $IDS | tr ' ' ',')," > "$OUT/host.log" 2>&1 || { tail -20 "$OUT/host.log"; exit 1; }
tail -1 "$OUT/host.log"
cp "$ROOT/linux/build/catalog/nxhost" "$APPDIR/usr/bin/"
for id in $IDS; do ln -s nxhost "$APPDIR/usr/bin/nxhost_$id"; done
[ -f "$ROOT/linux/build/sdl3/out/lib/libSDL3.so.0" ] || "$ROOT/linux/build-sdl3.sh"   # (the fallback SDL3 the AppImage carries, used only where the system has none)
cp -L "$ROOT/linux/build/sdl3/out/lib/libSDL3.so.0" "$APPDIR/usr/lib/sdl3/"
cp "$HERE/AppRun" "$APPDIR/AppRun"; chmod +x "$APPDIR/AppRun"
cp "$HERE/banananative.desktop" "$APPDIR/"
rsvg-convert -w 256 -h 256 "$ROOT/android/images/logo.svg" -o "$APPDIR/banananative.png"
cp "$ROOT/LICENSE" "$APPDIR/" 2>/dev/null || true
cp "$ROOT/linux/README.md" "$APPDIR/README.md"
mkdir -p "$APPDIR/usr/share/banananative"; cp "$ROOT/linux/tools/banananative-governor" "$ROOT/linux/tools/install-governor-helper.sh" "$APPDIR/usr/share/banananative/"
# the source it was built from, for the launcher's "Prepare a game" (it downloads that exact tree for the packer): NX_SOURCE_URL is a repository on
# git.eden-emu.dev (Forgejo: <url>/archive/<commit>.tar.gz) that has the commit
printf 'commit %s\nurl %s\nversion %s\nchain %s\nabi %s\n' "$(git -C "$ROOT" rev-parse HEAD)" "${NX_SOURCE_URL:-https://git.eden-emu.dev/Wick3dPhant0m/BananaNative}" "$VER" \
  "$(sed -n 's/^#define DMSH_VK_CHAIN "\([0-9a-f]*\)".*/\1/p' "$ROOT/dm/gfx/nvn/dmsh_chain_vk.h")" \
  "$(sed -n 's/^#define DMSH_VK_ABI "\([0-9a-f]*\)".*/\1/p' "$ROOT/dm/gfx/nvn/dmsh_chain_vk.h")" > "$APPDIR/usr/share/banananative/source"
# the known transitions of the shader library (android/SHADERS.md, "Known transitions"), as the APK carries its chain's rows: the launcher shows a pack whose
# library is of a row's older version as ready (the host plays a library of another version with its ABI), not as one to prepare again
cp "$ROOT/dm/gfx/vk_android/vka_known_transitions.tsv" "$APPDIR/usr/share/banananative/known_transitions.tsv"
cp "$HERE/launcher.py" "$HERE/steam_shortcut.py" "$HERE/layer_watch.py" "$HERE/pack_swap.py" "$HERE/pack_run.py" "$APPDIR/usr/share/banananative/"
# FFmpeg's licence, for the libavcodec the hosts link statically (linux/build-ffmpeg.sh)
if [ "${NX_NO_FFMPEG:-0}" != 1 ]; then
  FF=$("$ROOT/linux/build-ffmpeg.sh"); FF="$ROOT/${FF%/out}/src"
  mkdir -p "$APPDIR/usr/share/licenses/ffmpeg" && cp "$FF/COPYING.LGPLv2.1" "$FF/LICENSE.md" "$APPDIR/usr/share/licenses/ffmpeg/"
fi
# The shared-font stand-ins, as the APK carries them (GameFonts.java, build.gradle nxExtFont): Noto Sans as standard.ttf and the button icons' nintendo_ext.ttf
# (dm/tools/make_ext_font.py, letters from the same Noto Sans; fontTools in a Python environment of its own under tools/). AppRun sets DM_FONT_DIR to them
F="$APPDIR/usr/share/banananative/fonts"; mkdir -p "$F"
cp "$ROOT/dm/third_party/fonts/NotoSans-Regular-subset.ttf" "$F/standard.ttf"; cp "$ROOT/dm/third_party/fonts/OFL.txt" "$F/OFL.txt"
{ [ -x "$TOOLS/pyenv/bin/python" ] || python3 -m venv "$TOOLS/pyenv"; } && "$TOOLS/pyenv/bin/python" -m pip -q install --only-binary :all: "fonttools==$FONTTOOLS_VERSION" || true
"$TOOLS/pyenv/bin/python" "$ROOT/dm/tools/make_ext_font.py" "$F/nintendo_ext.ttf" "$ROOT/dm/third_party/fonts/NotoSans-Regular-subset.ttf" >/dev/null ||
  { rm -f "$F/nintendo_ext.ttf"; echo "[RED] nintendo_ext.ttf not made (fontTools): button icons in game text will be drawn as '?'"; }

# appimagetool runs here (x86_64); the runtime put in front of the image is the aarch64 one
sha256() { if command -v sha256sum >/dev/null; then sha256sum; else shasum -a 256; fi < "$1" | cut -d' ' -f1; }
# fetch <url> <file> <sha256>: a cached file that is not the pin is deleted and downloaded again; the download goes to <file>.part and is renamed only
# when its sha256 is the pin, else the script stops (exit, not set -e)
fetch() {
  if [ -f "$2" ]; then [ "$(sha256 "$2")" = "$3" ] && return; echo "$(basename "$2"): not the pinned file, downloading it again"; rm -f "$2"; fi
  rm -f "$2.part"; curl -fsSL -o "$2.part" "$1" || { rm -f "$2.part"; echo "[RED] $1: download failed"; exit 1; }
  got=$(sha256 "$2.part"); [ "$got" = "$3" ] || { rm -f "$2.part"; echo "[RED] $(basename "$2"): sha256 $got, expected $3"; exit 1; }
  mv "$2.part" "$2"
}
AIT="$TOOLS/appimagetool-$APPIMAGETOOL_VERSION"; RT="$TOOLS/runtime-aarch64-$RUNTIME_VERSION"
fetch "https://github.com/AppImage/appimagetool/releases/download/$APPIMAGETOOL_VERSION/appimagetool-x86_64.AppImage" "$AIT" "$APPIMAGETOOL_SHA256"; chmod +x "$AIT"
fetch "https://github.com/AppImage/type2-runtime/releases/download/$RUNTIME_VERSION/runtime-aarch64" "$RT" "$RUNTIME_SHA256"
IMG="$OUT/BananaNative-$VER-aarch64.AppImage"
# (not piped, as the host build above: with appimagetool's status lost, a failure went on to list the image an earlier run of this version had left, and ended well.
# The image is written beside its name and renamed when it is whole, so that earlier one stays as it was until then)
ARCH=aarch64 "$AIT" --appimage-extract-and-run --no-appstream --runtime-file "$RT" "$APPDIR" "$IMG.part" > "$OUT/appimagetool.log" 2>&1 ||
  { tail -20 "$OUT/appimagetool.log"; rm -f "$IMG.part"; echo "[RED] appimagetool failed: no AppImage made"; exit 1; }
tail -3 "$OUT/appimagetool.log"
mv "$IMG.part" "$IMG"
ls -la "$IMG"
