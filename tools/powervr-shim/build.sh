#!/bin/sh
# Builds libvulkan_pvrplaced.so and the driver zip for Settings > GPU driver > Install > Pick a zip.
# Needs the Android NDK (tested: 28.2). Run from this folder: NDK=/path/to/ndk sh build.sh
set -e
T=$(ls -d "$NDK"/toolchains/llvm/prebuilt/*/bin)
VH=../../dm/third_party/vulkan-headers/include   # newer than the NDK's: VK_EXT_map_memory_placed
"$T/clang++" --target=aarch64-linux-android33 -std=c++20 -O2 -Wall -fPIC -shared -fvisibility=hidden -static-libstdc++ \
  -Wl,--exclude-libs,ALL -Wl,-soname,libvulkan_pvrplaced.so -s -I "$VH" -include "$VH/vulkan/vulkan_core.h" \
  -o libvulkan_pvrplaced.so shim.cpp -llog -ldl
python3 -c "import zipfile; z=zipfile.ZipFile('powervr-shim.zip','w',zipfile.ZIP_DEFLATED); z.write('meta.json'); z.write('libvulkan_pvrplaced.so')"
echo powervr-shim.zip
