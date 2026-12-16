#!/bin/sh
# Builds libvulkan_pvrplaced.so and the driver zip for Settings > GPU driver > Install > Pick a zip.
# Needs the Android NDK (tested: 28.2). Run from this folder: NDK=/path/to/ndk sh build.sh
# GPU BC test build (starts in Auto: BC6H/BC7 split between CPU and GPU by measured cost; PVRPLACED_BC_GPU or Download/pvrplaced-bcgpu.txt 0/1/3 switch live): NDK=... GPUBC=1 sh build.sh -> powervr-shim-gpubc.zip
# SPV=1 regenerates bcdec_buf_spv.h from bcdec_buf.comp with the NDK's glslc.
set -e
T=$(ls -d "$NDK"/toolchains/llvm/prebuilt/*/bin)
if [ "$SPV" = 1 ]; then
  G=$(ls "$NDK"/shader-tools/*/glslc*)
  echo "// Erzeugt aus bcdec_buf.comp (glslc NDK 28.2, -O --target-env=vulkan1.1), siehe build.sh" > bcdec_buf_spv.h
  for v in BC7 BC6H; do
    "$G" -O --target-env=vulkan1.1 -DOUT_$v -mfmt=num -o spv.inc bcdec_buf.comp
    { echo "static const uint32_t bcbuf_$(echo $v | tr A-Z a-z)_spv[] = {"; cat spv.inc; echo "};"; } >> bcdec_buf_spv.h
  done
  rm -f spv.inc
fi
ZIP=powervr-shim.zip; DEF=
if [ "$GPUBC" = 1 ]; then ZIP=powervr-shim-gpubc.zip; DEF=-DPVRPLACED_BC_GPU_DEFAULT=3; fi
VH=../../dm/third_party/vulkan-headers/include   # newer than the NDK's: VK_EXT_map_memory_placed
"$T/clang++" --target=aarch64-linux-android33 -std=c++20 -O2 -Wall -fPIC -shared -fvisibility=hidden -static-libstdc++ $DEF \
  -Wl,--exclude-libs,ALL -Wl,-soname,libvulkan_pvrplaced.so -s -I "$VH" -include "$VH/vulkan/vulkan_core.h" \
  -o libvulkan_pvrplaced.so shim.cpp -llog -ldl
python3 -c "import zipfile; z=zipfile.ZipFile('$ZIP','w',zipfile.ZIP_DEFLATED); z.write('meta.json'); z.write('libvulkan_pvrplaced.so')"
echo $ZIP
