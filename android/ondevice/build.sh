#!/bin/zsh
# Builds the on-device packer's native side (android/ONDEVICE.md) on the Mac or Linux (GitHub Actions: build-src.yml in the build repo), the stage the APK takes (build.gradle -PnxPackStage=<work dir>/stage):
#   python: the official CPython 3.14 Android build with its _zstd, _lzma and _sha2 modules built again (optimized), Capstone 5 and python-lz4 built with the NDK, libnxpack.so (dm_pack.c), libzbicdec.so (dm/third_party/zstd-zbic)
#           and libcra.so (dm/gfx/tools/cra_unscramble.c)
#   tools:  the translator (dm/gfx/tools/dmsh_xlate_android/build.sh lib: libdmsh_xlate.so, NativeAOT, .NET 10 SDK) and SPIRV-Tools' validator
#           (build_spirv_tools.sh: libSPIRV-Tools-shared.so), which vk_android_build.py loads through ctypes on the phone
# Usage: build.sh <work dir> [all|python|tools|zbic]   (default all; zbic adds only libzbicdec.so and libcra.so to an existing stage; downloads and intermediate files go into the work dir: put it on the dump drive, not in the home folder)
# → <work dir>/stage/
#     lib/libpython3.14.so, libnxpack.so, libzbicdec.so, libcra.so, libdmsh_xlate.so, libSPIRV-Tools-shared.so   the app's jniLibs (arm64-v8a)
#     python/lib/python3.14/                   the Python home: the standard library with lib-dynload/, site-packages/capstone (+ lib/libcapstone.so), site-packages/lz4
#     bin/dm_pack_cli                          the adb shell test runner (dm_pack_cli.c)
# The sources are pinned by version and SHA-256 (below; SPIRV-Tools by its Vulkan SDK tag); a mismatch stops the build. "python" makes the stage afresh, so run
# "tools" after it (all does both).
set -e
W=${1:?usage: build.sh <work dir> [all|python|tools|zbic]}; WHAT=${2:-all}; HERE=${0:A:h}
mkdir -p $W; W=${W:A}
NDK=${ANDROID_NDK_HOME:-$(ls -d ${ANDROID_HOME:-$HOME/Library/Android/sdk}/ndk/* 2>/dev/null | sort -V | tail -1)}
[ -d "$NDK/toolchains/llvm/prebuilt" ] || { echo "[RED] no Android NDK (set ANDROID_NDK_HOME)"; exit 1; }
BIN=$(ls -d $NDK/toolchains/llvm/prebuilt/*/bin | head -1)
CC="$BIN/clang --target=aarch64-linux-android31"
PYV=3.14.11
fetch() {   # fetch <url> <sha256>
  local f=$W/dl/${1:t}; mkdir -p $W/dl
  [ -f $f ] || curl -sSfL -o $f.part $1 && { [ -f $f ] || mv $f.part $f; }
  [ "$(shasum -a 256 $f | cut -d' ' -f1)" = $2 ] || { echo "[RED] $f: SHA-256 mismatch"; exit 1; }
}
S=$W/stage
if [[ $WHAT == all || $WHAT == python ]]; then
fetch https://www.python.org/ftp/python/$PYV/python-$PYV-aarch64-linux-android.tar.gz 7d4ee7897a964d7045a4f0938d19491583a5e747165d69ad25dfa038189e8ab4
fetch https://files.pythonhosted.org/packages/39/01/6516910f546fbb996068207b9dd0229b14bc8dae223114d5e0e27d3cad11/capstone-5.0.9.tar.gz 0429af292ddc604d3c9344696807e281d5e728db029f00e6a4ea9e3bff1aac9e
fetch https://files.pythonhosted.org/packages/57/51/f1b86d93029f418033dddf9b9f79c8d2641e7454080478ee2aab5123173e/lz4-4.4.5.tar.gz 5f0b9e53c1e82e88c10d7c180069363980136b9d7a8306c4dca4f760d60c39f0
fetch https://www.python.org/ftp/python/$PYV/Python-$PYV.tar.xz 700b6544c39dab58dcde2d9358e77a3408995aa1bf9fa6eb51105432fe4e6335
fetch https://github.com/facebook/zstd/releases/download/v1.6.0/zstd-1.6.0.tar.gz 2ba599ae2a257976278e7e71e998433a387bfd18aa7b78678229fd5d84f5e9b8
fetch https://github.com/tukaani-project/xz/releases/download/v5.4.6/xz-5.4.6.tar.bz2 913851b274e8e1d31781ec949f1c23e8dbcf0ecf6e73a2436dc21769dd3e6f49
rm -rf $W/src $W/py; mkdir -p $W/src $W/py
tar -xzf $W/dl/python-$PYV-aarch64-linux-android.tar.gz -C $W/py
tar -xzf $W/dl/capstone-5.0.9.tar.gz -C $W/src
tar -xzf $W/dl/lz4-4.4.5.tar.gz -C $W/src
tar -xzf $W/dl/zstd-1.6.0.tar.gz -C $W/src
tar -xjf $W/dl/xz-5.4.6.tar.bz2 -C $W/src
tar -xJf $W/dl/Python-$PYV.tar.xz -C $W/src Python-$PYV/Modules Python-$PYV/Android
P=$W/py/prefix; INC=$P/include/python3.14; SFX=cpython-314-aarch64-linux-android.so
S=$W/stage; rm -rf $S $W/build; mkdir -p $S/lib $S/bin $S/python/lib $W/build
cp -R $P/lib/python3.14 $S/python/lib/
rm -rf $S/python/lib/python3.14/{test,idlelib,tkinter,turtledemo,ensurepip,lib2to3} $S/python/lib/python3.14/lib-dynload/_ctypes_test.$SFX $S/python/lib/python3.14/lib-dynload/*test*.$SFX
SP=$S/python/lib/python3.14/site-packages; mkdir -p $SP
# Capstone 5.0.9: the C library (AArch64 only: the rewriter disassembles nothing else) by CMake, the Python package as published (it loads capstone/lib/libcapstone.so with ctypes)
cmake -S $W/src/capstone-5.0.9/src -B $W/build/capstone -G Ninja -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-31 \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON -DCAPSTONE_ARCHITECTURE_DEFAULT=OFF -DCAPSTONE_ARM64_SUPPORT=ON -DCAPSTONE_BUILD_TESTS=OFF -DCAPSTONE_BUILD_CSTOOL=OFF \
  -DCAPSTONE_INSTALL=OFF -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-z,max-page-size=16384" > $W/build/capstone.log
ninja -C $W/build/capstone >> $W/build/capstone.log
cp -R $W/src/capstone-5.0.9/capstone $SP/; mkdir -p $SP/capstone/lib
cp -L $W/build/capstone/libcapstone.so $SP/capstone/lib/libcapstone.so
$BIN/llvm-strip --strip-debug $SP/capstone/lib/libcapstone.so   # its debug info names the build folder (this machine's paths); the NDK's own strip, as $CC, on any host
# python-lz4 4.4.5: lz4 and lz4.block (the rewriter's NSO reader needs nothing else), its C extensions against the Android Python
L=$W/src/lz4-4.4.5; mkdir -p $SP/lz4/block
cp $L/lz4/__init__.py $L/lz4/version.py $SP/lz4/
cp $L/lz4/block/__init__.py $SP/lz4/block/
EXT=(-shared -fPIC -O2 -I$INC -I$L/lz4libs -L$P/lib -lpython3.14 -Wl,-z,max-page-size=16384)
$=CC $EXT -o $SP/lz4/_version.$SFX $L/lz4/_version.c $L/lz4libs/lz4.c $L/lz4libs/lz4hc.c
$=CC $EXT -o $SP/lz4/block/_block.$SFX $L/lz4/block/_block.c $L/lz4libs/lz4.c $L/lz4libs/lz4hc.c
# _zstd and _lzma again, from the same sources (CPython's modules, zstd 1.6.0, xz 5.4.6; single-threaded as there), optimized. python.org's Android build has both libraries
# unoptimized (its CFLAGS replace their own -O3 / -O2): shaders compressed 8 times slower and packs, .zs files and LZMA bundles read 5 to 9 times slower on the phone
# (docs/reference/packing.md). The compressed bytes are the same. The library sources must stay at the versions of CPython's Android/android.py
M=$W/src/Python-$PYV/Modules; Z=$W/src/zstd-1.6.0/lib; X=$W/src/xz-5.4.6; DL=$S/python/lib/python3.14/lib-dynload
grep -q '"zstd-1.6.0-' $W/src/Python-$PYV/Android/android.py && grep -q '"xz-5.4.6-' $W/src/Python-$PYV/Android/android.py || { echo "[RED] CPython $PYV is built with another zstd or xz than this script"; exit 1; }
OPT=(-shared -fPIC -O3 -DNDEBUG -fvisibility=hidden -D__BIONIC_NO_PAGE_SIZE_MACRO -I$INC -I$INC/internal -ffile-prefix-map=$W/src=. -L$P/lib -lpython3.14 -Wl,-z,max-page-size=16384)
$=CC $OPT -DPy_BUILD_CORE_MODULE -DZSTDLIB_VISIBLE= -DZSTDLIB_HIDDEN= -DZDICTLIB_VISIBLE= -DZSTDERRORLIB_VISIBLE= -I$Z -I$M/_zstd -o $DL/_zstd.$SFX \
  $M/_zstd/*.c $Z/common/*.c $Z/compress/*.c $Z/decompress/*.c $Z/dictBuilder/*.c
cmake -S $X -B $W/build/xz -G Ninja -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-31 \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DCMAKE_C_FLAGS="-fvisibility=hidden -ffile-prefix-map=$W/src=." > $W/build/xz.log
ninja -C $W/build/xz liblzma.a >> $W/build/xz.log
$=CC $OPT -DPy_BUILD_CORE_MODULE -DLZMA_API_STATIC -I$X/src/liblzma/api -o $DL/_lzma.$SFX $M/_lzmamodule.c $W/build/xz/liblzma.a
# _sha2 again, with the CPU's SHA-256 instructions (sha256_armv8.c): hashlib uses it, as OpenSSL (4.5 MB) is not shipped, and its portable C was a quarter as fast
$=CC -fPIC -O3 -DNDEBUG -fvisibility=hidden -ffile-prefix-map=$W/src=. -I$M/_hacl -I$M/_hacl/include -DSHA256_WEAK -include $HERE/sha256_armv8.c -c $M/_hacl/Hacl_Hash_SHA2.c -o $W/build/Hacl_Hash_SHA2.o
$=CC $OPT -DPy_BUILD_CORE_MODULE -I$M/_hacl -I$M/_hacl/include -o $DL/_sha2.$SFX $M/sha2module.c $W/build/Hacl_Hash_SHA2.o $HERE/sha256_armv8.c
for m in _zstd _lzma _sha2; do
  $BIN/llvm-strip --strip-debug $DL/$m.$SFX
  if grep -qaF -e "$HOME" -e "$W" $DL/$m.$SFX; then echo "[RED] $DL/$m.$SFX names this machine's folders"; exit 1; fi
done
# libnxpack.so (dm_pack.c: the C entry and the JNI one, class dev.nxnative.android.PackNative) and the test runner
cp $P/lib/libpython3.14.so $S/lib/
$=CC -shared -fPIC -O2 -Wall -I$INC -o $S/lib/libnxpack.so $HERE/dm_pack.c $HERE/../../dm/gfx/tools/yaz0.c -L$P/lib -lpython3.14 -Wl,-z,max-page-size=16384
$=CC -O2 -Wall -o $S/bin/dm_pack_cli $HERE/dm_pack_cli.c -L$S/lib -lnxpack -lpython3.14 -Wl,-rpath,'$ORIGIN/../lib'
find $S/python -name __pycache__ -prune -exec rm -rf {} +
fi
if [[ $WHAT == all || $WHAT == python || $WHAT == zbic ]]; then
  # libzbicdec.so (dm/third_party/zstd-zbic: zstd 1.6.0's decoder, BSD, with an MIT reader of ZBIC's entropy tables): the ZBIC segments of system 22.0.0+
  # modules, which nso.py loads through ctypes by its bare name, as vk_android_build.py does libdmsh_xlate.so. An earlier stage's GPLv2 zbic package goes.
  [ -d $S/lib ] || { echo "[RED] $S has no lib/: run build.sh $W python first"; exit 1; }
  rm -rf $S/python/lib/python3.14/site-packages/zbic.*(N) $S/python/lib/python3.14/site-packages/zbic-*.dist-info(N)
  sh $HERE/../../dm/third_party/zstd-zbic/build.sh $S/lib/libzbicdec.so $=CC -Wall
  $BIN/llvm-strip --strip-debug $S/lib/libzbicdec.so
  if grep -qaF "$HOME" $S/lib/libzbicdec.so; then echo "[RED] $S/lib/libzbicdec.so names this machine's home folder"; exit 1; fi
  # libcra.so (dm/gfx/tools/cra_unscramble.c): the unscramble of Camelot's archive (Mario Tennis Fever), which cra.py loads through ctypes by its bare name;
  # the phone's split runs in one process, where the Python loop was most of its time
  $=CC -shared -fPIC -O2 -Wall -Werror -ffile-prefix-map=$HERE/../..=. -Wl,-soname,libcra.so -Wl,-z,max-page-size=16384 -o $S/lib/libcra.so $HERE/../../dm/gfx/tools/cra_unscramble.c
  $BIN/llvm-strip --strip-debug $S/lib/libcra.so
  if grep -qaF "$HOME" $S/lib/libcra.so; then echo "[RED] $S/lib/libcra.so names this machine's home folder"; exit 1; fi
fi
if [[ $WHAT == all || $WHAT == tools ]]; then
  [ -d $S/lib ] || { echo "[RED] $S has no lib/: run build.sh $W python first"; exit 1; }
  G=$HERE/../../dm/gfx/tools/dmsh_xlate_android
  zsh $G/build.sh $W/xlate lib > $W/xlate.log 2>&1 || { tail -20 $W/xlate.log; echo "[RED] the translator did not build (log: $W/xlate.log)"; exit 1; }
  zsh $G/build_spirv_tools.sh $W/spvtools > $W/spvtools.log 2>&1 || { tail -20 $W/spvtools.log; echo "[RED] SPIRV-Tools did not build (log: $W/spvtools.log)"; exit 1; }
  cp $W/xlate/lib/libdmsh_xlate.so $W/spvtools/libSPIRV-Tools-shared.so $S/lib/
  # nx_extract (NSP / XCI with the player's keys, NspExtract.java) and the OpenSSL its .NET crypto loads on bionic
  zsh $HERE/../../dm/tools/nx_extract_android/build.sh $W/nxx lib > $W/nxx.log 2>&1 && zsh $HERE/../../dm/tools/nx_extract_android/build.sh $W/nxx ssl >> $W/nxx.log 2>&1 || { tail -20 $W/nxx.log; echo "[RED] nx_extract did not build (log: $W/nxx.log)"; exit 1; }
  cp $W/nxx/lib/libnx_extract.so $W/nxx/lib/libssl.so $W/nxx/lib/libcrypto.so $S/lib/
  python3 $HERE/../../dm/gfx/tools/xlate_tree.py --check-lib $S/lib/libdmsh_xlate.so || exit 1   # built from this tree (build.gradle checks it again at every APK build)
fi
du -sh $S/lib/* $S/python $S/bin/*
