#!/bin/sh
# Builds FFmpeg's libavcodec for aarch64 Linux from its release archive (FFMPEG_VER, checked against FFMPEG_SHA256) in the cross image, with two things in it: the
# H.264 and AAC decoders the host's movies use where the system has none of its own (dm/host/plat/movie_avc_ffmpeg.c, aac_ffmpeg.c). Static, LGPL-2.1-or-later as configured
# (no --enable-gpl, no --enable-nonfree), no assembler needed beside the compiler's. linux/build.sh runs it when its output is missing.
# Output: linux/build/ffmpeg/<version>-<first 12 of the sha256>-<decoders>/out/{include/libavcodec,include/libavutil,lib/libavcodec.a,lib/libavutil.a}; the source and the
# build are in that folder too, so another pinned version, checksum or decoder list (DEC) builds afresh and never meets an earlier one's files. Prints the out folder, relative to the
# repository, and nothing else on stdout; does nothing more when that folder is complete (its `done` file, written last).
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd); VER=${FFMPEG_VER:-8.1.4}; SHA=${FFMPEG_SHA256:-8155bdaf6640bfcec206d543a152832d1737a225eb64edf7d9e4f912f0f04bac}; . "$ROOT/linux/common.sh"
DEC=h264,aac; K="linux/build/ffmpeg/$VER-$(printf %.12s "$SHA")-$(echo "$DEC" | tr , -)"; D="$ROOT/$K"; A="$ROOT/linux/build/ffmpeg/ffmpeg-$VER.tar.xz"
if [ ! -f "$D/done" ]; then
  mkdir -p "$ROOT/linux/build/ffmpeg"
  ok() { echo "$SHA  $A" | sha256sum -c - >/dev/null 2>&1; }
  # (an archive kept from another checksum of the same version is fetched again, once)
  ok || { curl -fsSL -o "$A.part" "https://ffmpeg.org/releases/ffmpeg-$VER.tar.xz" && mv "$A.part" "$A"; }
  ok || { echo "[RED] $A: not the pinned sha256, nothing built" >&2; exit 1; }
  mkdir -p "$D"
  nx_run "cd $K && rm -rf src b out && mkdir -p src b && tar -xJf ../ffmpeg-$VER.tar.xz -C src --strip-components=1 && cd b && \
    ../src/configure --prefix=/src/$K/out --enable-cross-compile --arch=aarch64 --target-os=linux --cc='clang --target=aarch64-linux-gnu' --host-cc=clang \
      --ar=llvm-ar --ranlib=llvm-ranlib --nm=llvm-nm --strip=llvm-strip --enable-pic --enable-static --disable-shared --disable-autodetect --disable-everything \
      --disable-programs --disable-doc --disable-avdevice --disable-avformat --disable-avfilter --disable-swscale --disable-swresample --disable-network \
      --disable-debug --enable-decoder=$DEC --enable-parser=h264 >/dev/null && make -j\$(nproc) >/dev/null && make install >/dev/null" >&2
  for l in libavcodec.a libavutil.a; do
    [ -f "$D/out/lib/$l" ] || { echo "[RED] $K/out/lib/$l is missing after the build, nothing to link" >&2; exit 1; }
  done
  : > "$D/done"
fi
echo "$K/out"
