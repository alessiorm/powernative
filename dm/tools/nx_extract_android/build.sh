#!/bin/zsh
# Builds nx_extract for Android (nx_extract_android.csproj) as ../../gfx/tools/dmsh_xlate_android/build.sh builds the translator: .NET 10 SDK + the Android NDK (its clang
# links the NativeAOT output for bionic), on the Mac or a Linux runner.
# Usage: build.sh <output dir> [exe|lib|ssl|all]   (default all)
#   → <output dir>/exe/nx_extract        an executable for adb shell tests (it needs libssl.so / libcrypto.so beside it: LD_LIBRARY_PATH=.)
#     <output dir>/lib/libnx_extract.so  the app's (NspExtract.java loads it in the launcher's process)
#     <output dir>/lib/libssl.so, libcrypto.so   OpenSSL 3 with the NDK: .NET's crypto on bionic is OpenSSL, which Android does not ship; .NET's shim dlopens the
#                                       unversioned "libssl.so" on Android, so their SONAMEs must be libssl.so / libcrypto.so (checked below)
# Into the on-device packer's stage (android/ondevice/build.sh, its tools part), beside the translator:
#   zsh $HERE/../../dm/tools/nx_extract_android/build.sh $W/nxx lib > $W/nxx.log 2>&1 && zsh $HERE/../../dm/tools/nx_extract_android/build.sh $W/nxx ssl >> $W/nxx.log 2>&1 \
#     || { tail -20 $W/nxx.log; echo "[RED] nx_extract did not build (log: $W/nxx.log)"; exit 1; }
#   cp $W/nxx/lib/libnx_extract.so $W/nxx/lib/libssl.so $W/nxx/lib/libcrypto.so $S/lib/
# android/app/build.gradle takes the three from the stage's lib/ when they are there (without them Add game › Switch files says the build has no NSP support).
# NDK: $ANDROID_NDK_HOME, else the newest under ~/Library/Android/sdk/ndk. Intermediate files: obj/ beside the project (git ignores it), downloads in <output dir>/dl
set -e
O=${1:?usage: build.sh <output dir> [exe|lib|ssl|all]}; WHAT=${2:-all}; HERE=${0:A:h}
NDK=${ANDROID_NDK_HOME:-$(ls -d ~/Library/Android/sdk/ndk/* 2>/dev/null | sort -V | tail -1)}
[ -d "$NDK/toolchains/llvm/prebuilt" ] || { echo "[RED] no Android NDK (set ANDROID_NDK_HOME)"; exit 1; }
BIN=$(ls -d $NDK/toolchains/llvm/prebuilt/*/bin | head -1)
export PATH=$BIN:$PATH
mkdir -p $O; O=${O:A}
pub() {   # pub <form dir> [msbuild properties...]
  local f=$1; shift; rm -rf $HERE/obj/Release/net10.0/linux-bionic-arm64/native   # the two forms share obj/: link each afresh
  dotnet publish $HERE/nx_extract_android.csproj -c Release -nologo -v quiet -o $O/$f "$@"
}
[[ $WHAT == exe || $WHAT == all ]] && pub exe
[[ $WHAT == lib || $WHAT == all ]] && { pub lib -p:NativeLib=Shared -p:OutputType=Library; mv -f $O/lib/nx_extract.so $O/lib/libnx_extract.so; }
if [[ $WHAT == ssl || $WHAT == all ]]; then
  V=3.5.4; SHA=967311f84955316969bdb1d8d4b983718ef42338639c621ec4c34fddef355e99   # OpenSSL 3.5 (LTS), pinned by SHA-256
  T=$O/dl/openssl-$V.tar.gz; mkdir -p $O/dl $O/lib
  [ -f $T ] || { curl -sSfL -o $T.part https://github.com/openssl/openssl/releases/download/openssl-$V/openssl-$V.tar.gz && mv $T.part $T; }
  [ "$(shasum -a 256 $T | cut -d' ' -f1)" = $SHA ] || { echo "[RED] $T: SHA-256 mismatch"; exit 1; }
  rm -rf $O/openssl-$V; tar -xzf $T -C $O
  # shared only, no apps, tests or docs; API 33 as the app; 16 KB pages as every library of the APK (build.gradle: stored uncompressed, mapped in place)
  ( cd $O/openssl-$V && ANDROID_NDK_ROOT=$NDK ./Configure android-arm64 -D__ANDROID_API__=33 shared no-apps no-tests no-docs -Wl,-z,max-page-size=16384 > $O/openssl-configure.log \
      && make -j$(getconf _NPROCESSORS_ONLN) build_libs > $O/openssl-make.log )
  for l in libssl libcrypto; do
    cp -L $O/openssl-$V/$l.so $O/lib/$l.so
    $BIN/llvm-strip --strip-unneeded $O/lib/$l.so
    $BIN/llvm-readelf -d $O/lib/$l.so | grep -q "SONAME.*\[$l\.so\]" || { echo "[RED] $l.so: its SONAME is not $l.so (.NET's shim and the app's linker look for that name)"; $BIN/llvm-readelf -d $O/lib/$l.so | grep SONAME; exit 1; }
  done
  $BIN/llvm-readelf -d $O/lib/libssl.so | grep -q "NEEDED.*\[libcrypto\.so\]" || { echo "[RED] libssl.so does not need libcrypto.so by that name"; exit 1; }
fi
ls -la $O/exe $O/lib 2>/dev/null | grep -E 'nx_extract($|\.so$)|lib(ssl|crypto)\.so$' || true
