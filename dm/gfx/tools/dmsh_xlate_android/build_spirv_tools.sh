#!/bin/zsh
# Builds SPIRV-Tools' validator for the phone (android/ONDEVICE.md): libSPIRV-Tools-shared.so for arm64-v8a with the Android NDK, the library vk_android_build.py calls through ctypes
# (SPIRV_VAL=<.so>: spvValidateWithOptions, Vulkan 1.3 environment) where the Mac runs spirv-val. Use matching releases of
# SPIRV-Tools and SPIRV-Headers from the same Vulkan SDK tag. The NDK build makes no executables (SPIRV-Tools
# skips them for Android); spv_val_run.c (build.sh run) is the adb shell test runner.
# Usage: build_spirv_tools.sh <work dir> [tag]   → <work dir>/libSPIRV-Tools-shared.so (stripped, 16 KB pages). Sources and the build go into <work dir> (keep it off the home folder)
set -e
W=${1:?usage: build_spirv_tools.sh <work dir> [tag]}; TAG=${2:-vulkan-sdk-1.4.370.0}
NDK=${ANDROID_NDK_HOME:-$(ls -d ${ANDROID_HOME:-$HOME/Library/Android/sdk}/ndk/* 2>/dev/null | sort -V | tail -1)}
[ -d "$NDK/toolchains/llvm/prebuilt" ] || { echo "[RED] no Android NDK (set ANDROID_NDK_HOME)"; exit 1; }
mkdir -p $W; W=${W:A}
# Keep the CMake cache and both source trees together per tag. An existing stage
# must not silently reuse the previous SDK when the release pin changes.
SRC=$W/$TAG/src
BUILD=$W/$TAG/build-android
[ -d $SRC ] || git clone -q --depth 1 -b $TAG https://github.com/KhronosGroup/SPIRV-Tools.git $SRC
[ -d $SRC/external/spirv-headers ] || git clone -q --depth 1 -b $TAG https://github.com/KhronosGroup/SPIRV-Headers.git $SRC/external/spirv-headers
cmake -S $SRC -B $BUILD -G Ninja -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-31 \
  -DCMAKE_BUILD_TYPE=Release -DSPIRV_SKIP_TESTS=ON -DSPIRV_WERROR=OFF -DCMAKE_SHARED_LINKER_FLAGS=-Wl,-z,max-page-size=16384 > $W/cmake.log
ninja -C $BUILD SPIRV-Tools-shared > $W/ninja.log
$(ls -d $NDK/toolchains/llvm/prebuilt/*/bin | head -1)/llvm-strip -o $W/libSPIRV-Tools-shared.so $BUILD/source/libSPIRV-Tools-shared.so
ls -la $W/libSPIRV-Tools-shared.so
