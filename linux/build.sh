#!/bin/sh
# Cross build of nxhost for aarch64 Linux on an x86_64 or arm64 machine with Docker: linux/build.sh <base game title ID> [ninja arguments]
# → linux/build/<title ID>/nxhost_<title ID>. linux/build.sh <title ID>,<title ID>,… or linux/build.sh all (every game the Android app lists: nxGames in
# android/app/gradle.properties) → linux/build/catalog/nxhost, one host with all those profiles, as the APK's libnxhost.so; it runs the game named by NX_GAME=<title ID>
# or by its own name (a link nxhost_<title ID>). The image (linux/Dockerfile, NX_CROSS_IMAGE to use another) is built on first use. SDL3: linux/sysroot
# (include/SDL3 and lib/libSDL3.so copied from the target system) when it is there, else SDL3 built from source (linux/build-sdl3.sh).
# FFmpeg's H.264 and AAC decoders are built from source too (linux/build-ffmpeg.sh) and linked in; NX_NO_FFMPEG=1 builds the host without them (no H.264 pictures, no AAC sound)
set -e
GAME=${1:?usage: linux/build.sh <base game title ID>}; shift
ROOT=$(cd "$(dirname "$0")/.." && pwd); . "$ROOT/linux/common.sh"
SYS=linux/sysroot
if [ ! -f "$ROOT/$SYS/include/SDL3/SDL.h" ]; then
  [ -f "$ROOT/linux/build/sdl3/out/include/SDL3/SDL.h" ] || "$ROOT/linux/build-sdl3.sh" >/dev/null
  SYS=linux/build/sdl3/out
fi
FF=
if [ "${NX_NO_FFMPEG:-0}" != 1 ]; then
  FF=$("$ROOT/linux/build-ffmpeg.sh"); FF=/src/$FF   # (its folder is named by the pinned version, checksum and decoders: another of them is another build)
fi
[ "$GAME" != all ] || GAME=$(sed -n 's/^nxGames=//p' "$ROOT/android/app/gradle.properties")
SEL="-DGAME=$GAME -UNX_GAMES"
case $GAME in *,*) SEL="-DNX_GAMES=${GAME%,} -UGAME"; GAME=catalog ;; esac   # (a comma after a single title ID: a catalog of that one game)
nx_run "cmake -S linux/host -B linux/build/$GAME -G Ninja -DCMAKE_TOOLCHAIN_FILE=/src/linux/host/aarch64-clang.cmake $SEL -DNX_SYSROOT=/src/$SYS -DNX_FFMPEG=$FF >/dev/null && ninja -C linux/build/$GAME $*"
