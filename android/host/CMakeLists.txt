# libnxhost.so: the Horizon host (dm/host) and the parts of dm/gfx that are not Metal, for Android arm64-v8a, API 33+ (android/PORTING.md).
# Configure with the NDK's toolchain file and a game profile (there is no default game, as in dm/host/Makefile):
#   cmake -S android/host -B <build> -G Ninja -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=33 -DGAME=<title ID>
#   cmake --build <build>
# For the APK, NX_GAMES selects the profile catalog embedded in the single libnxhost.so.
# The Apple-only sources are left out. NVN replays on Vulkan (dm/gfx/vk_android); audio output, AAC, H.264 and input are Android implementations (dm/host/android,
# dm/host/plat/movie_avc_android.c). The rest of their entry points come from dm/gfx/nvn/android_stub.c, which logs [RED] lines (what the Vulkan replay does not do yet,
# Vulkan and OpenGL games on Metal).
cmake_minimum_required(VERSION 3.22)
project(nxhost C CXX ASM)

if(NOT ANDROID OR NOT CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
  message(FATAL_ERROR "libnxhost is built for Android arm64-v8a only: use the NDK toolchain file with -DANDROID_ABI=arm64-v8a")
endif()
if(NX_GAMES)
  string(REPLACE "," ";" NX_GAME_LIST "${NX_GAMES}")
elseif(NOT GAME)
  message(FATAL_ERROR "GAME is not set: -DGAME=<base game title ID> (the profiles are in dm/games), or -DNX_GAMES=<title ID>,… for the APK catalog")
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)

get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
# Source paths in the libraries (__FILE__ in log lines, debug info) relative to the repository, not the build machine's folders
add_compile_options(-ffile-prefix-map=${ROOT}/=)
set(HOST ${ROOT}/dm/host)
set(GFX ${ROOT}/dm/gfx)
set(TP ${ROOT}/dm/third_party)
set(GEN ${CMAKE_CURRENT_BINARY_DIR}/gen)

# Compile the GSR2 conversion shader with the same NDK used to build the host.
file(GLOB NDK_SHADER_TOOLS LIST_DIRECTORIES true "${CMAKE_ANDROID_NDK}/shader-tools/*")
find_program(NX_GLSLC glslc PATHS ${NDK_SHADER_TOOLS} NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
include(${GFX}/vk_android/gsr2/convert_shader.cmake)
include(${GFX}/vk_android/pack_d24s8.cmake)
set(DEPTH_COPY ${GFX}/vk_android/depth_copy.frag)
add_custom_command(OUTPUT ${GEN}/depth_copy_words.h
  COMMAND ${CMAKE_COMMAND} -E make_directory ${GEN}
  COMMAND ${NX_GLSLC} -O --target-env=vulkan1.1 -mfmt=c ${DEPTH_COPY} -o ${GEN}/depth_copy_words.h
  DEPENDS ${DEPTH_COPY} VERBATIM)
add_custom_target(nx_depth_copy DEPENDS ${GEN}/depth_copy_words.h)
# Forward-Z FSR 3.1 needs the depth conversion shader even in a fresh checkout.
find_program(NX_SPIRV_VAL spirv-val PATHS ${NDK_SHADER_TOOLS} NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
set(FSR_ZFLIP ${GFX}/vk_android/fsr/fsr3_zflip)
set(FSR_ZFLIP_HEADER ${GEN}/vka_fsr3_zflip_spv.h)
add_custom_command(OUTPUT ${FSR_ZFLIP_HEADER}
  COMMAND ${CMAKE_COMMAND} -E make_directory ${GEN}
  COMMAND ${CMAKE_COMMAND} -E env "GLSLC=${NX_GLSLC}" "SPIRV_VAL=${NX_SPIRV_VAL}"
          ${Python3_EXECUTABLE} ${FSR_ZFLIP}_spv.py -o ${FSR_ZFLIP_HEADER}
  DEPENDS ${FSR_ZFLIP}.comp ${FSR_ZFLIP}_spv.py VERBATIM)
add_custom_target(nx_fsr_zflip DEPENDS ${FSR_ZFLIP_HEADER})
set_property(SOURCE ${GFX}/vk_android/vka_fsr3.c APPEND PROPERTY OBJECT_DEPENDS ${FSR_ZFLIP_HEADER})
# Generate both halves of the NDSR interface together, outside the source tree.
set(NDSR_DIR ${GFX}/vk_android)
set(NDSR_HEADERS ${GEN}/ndsr/vka_ndsr_fsr.h ${GEN}/ndsr/vka_ndsr_sgsr.h ${GEN}/ndsr/vka_ndsr_npu.h)
add_custom_command(OUTPUT ${NDSR_HEADERS}
  COMMAND ${CMAKE_COMMAND} -E make_directory ${GEN}/ndsr
  COMMAND ${CMAKE_COMMAND} -E env "GLSLC=${NX_GLSLC}"
          ${Python3_EXECUTABLE} ${NDSR_DIR}/ndsr_spv.py --out-dir ${GEN}/ndsr
  DEPENDS ${NDSR_DIR}/ndsr_spv.py ${NDSR_DIR}/fsr/ndsr_out.h ${NDSR_DIR}/fsr/ndsr_crop.h
          ${NDSR_DIR}/fsr/ndsr_easu.comp ${NDSR_DIR}/fsr/ndsr_rcas.comp ${NDSR_DIR}/npu/ndsr_in.comp ${NDSR_DIR}/npu/ndsr_mix.comp
          ${NDSR_DIR}/sgsr/ndsr_sgsr.comp ${NDSR_DIR}/sgsr/sgsr1.h ${NDSR_DIR}/sgsr/sgsr1_body.h
          ${TP}/fidelityfx-fsr1/ffx_a.h ${TP}/fidelityfx-fsr1/ffx_fsr1.h VERBATIM)
add_custom_target(nx_ndsr DEPENDS ${NDSR_HEADERS})
set(RT_WORDS)
foreach(kernel instances probe)
  set(src ${GFX}/vk_android/rt_${kernel}.comp)
  set(dst ${GEN}/rt_${kernel}_words.h)
  add_custom_command(OUTPUT ${dst}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${GEN}
    COMMAND ${NX_GLSLC} -O --target-env=vulkan1.2 -mfmt=c ${src} -o ${dst}
    DEPENDS ${src} VERBATIM)
  list(APPEND RT_WORDS ${dst})
endforeach()
add_custom_target(nx_rt_words DEPENDS ${RT_WORDS})

# Mach-O assembly → ELF assembly (macho_asm_to_elf.py), so the Apple sources stay as they are
set(ASM_IN ${HOST}/entry.S ${GFX}/nvn/nvn_entry.S ${GFX}/nvn/nvn_thunks.S)
set(ASM_OUT)
foreach(s ${ASM_IN})
  get_filename_component(n ${s} NAME_WE)
  set(o ${GEN}/asm/${n}.S)
  add_custom_command(OUTPUT ${o}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${GEN}/asm
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/macho_asm_to_elf.py ${s} ${o}
    DEPENDS ${s} ${CMAKE_CURRENT_SOURCE_DIR}/macho_asm_to_elf.py)
  list(APPEND ASM_OUT ${o})
endforeach()

# The host: every C file of dm/host but the Apple-only ones (the same wildcard as the Makefile, so a new hle_*.c needs no change here)
file(GLOB HOST_C CONFIGURE_DEPENDS ${HOST}/*.c)
list(REMOVE_ITEM HOST_C ${HOST}/hle_movie_avc.c ${HOST}/hle_movie_av1.c)   # VideoToolbox: plat/movie_avc_android.c and movie_av1_android.c stand in
list(APPEND HOST_C ${HOST}/plat/plat_android.c ${HOST}/plat/movie_avc_android.c ${HOST}/plat/movie_av1_android.c ${HOST}/plat/movie_vpx_android.c ${HOST}/plat/front_android.c)
# The in-host online services (dm/host/online, hle_online.c): inert unless DM_ONLINE_HOSTS is set
file(GLOB ONLINE_C CONFIGURE_DEPENDS ${HOST}/online/*.c)
list(APPEND HOST_C ${ONLINE_C})
# Local wireless (nn::ldn) over IP: pokopia-native's portable co-op module, wired by dm/host/hle_coop.c and inert unless DM_COOP is set. The module is a pinned
# third-party source the tree vendors separately (dm/third_party/pokopia-coop by default; -DNX_COOP_VENDOR_DIR=<dir> builds against a copy elsewhere). Where it is absent
# the host builds as before: NX_COOP_VENDOR=0, dm_coop_node() is NULL and every hook keeps its offline answer
# Tested dependency: Dittobyte/Recompia runtime/third_party/pokopia-coop at 75dae2f2ccdada74e6b8ba12ea7de30560a84221.
# Preserve the MIT originals' notices and Recompia extension attribution. Vendoring/licence changes are a separate maintainer-owned version bump.
set(NX_COOP_VENDOR_DIR "${TP}/pokopia-coop" CACHE PATH "The portable co-op module's sources (coop.h and its .c files)")
set(NX_COOP_VENDOR 0)
if(EXISTS "${NX_COOP_VENDOR_DIR}/coop.h")
  set(COOP_C)
  if(NOT EXISTS "${NX_COOP_VENDOR_DIR}/coop_int.h")
    message(FATAL_ERROR "Incomplete co-op module: missing coop_int.h in NX_COOP_VENDOR_DIR")
  endif()
  foreach(part ldn vnet mpnet plat auth disc)
    if(NOT EXISTS "${NX_COOP_VENDOR_DIR}/coop_${part}.c")
      message(FATAL_ERROR "Incomplete co-op module: missing coop_${part}.c in NX_COOP_VENDOR_DIR")
    endif()
    list(APPEND COOP_C "${NX_COOP_VENDOR_DIR}/coop_${part}.c")
  endforeach()
  list(APPEND HOST_C ${COOP_C})
  set(NX_COOP_VENDOR 1)
else()
  message(STATUS "co-op module not found at ${NX_COOP_VENDOR_DIR}: local wireless stays offline (NX_COOP_VENDOR=0)")
endif()
# Audio (AAudio, in hle_audio.c), AAC and H.264 (AMediaCodec), input, motion, rumble and the JNI bindings: dm/host/android
file(GLOB HOST_ANDROID_C CONFIGURE_DEPENDS ${HOST}/android/*.c)
list(APPEND HOST_C ${HOST_ANDROID_C})
# dm/gfx without Metal: the NVN front (hle_nvn.c and its C helpers), nn::vi, nvdrv, the CPU texture code; android_stub.c answers for nvn_mtl.m, hle_vk.m, hle_gl.m and the other .m files
file(GLOB GFX_C CONFIGURE_DEPENDS ${GFX}/*.c ${GFX}/nvn/*.c ${GFX}/tex/*.c ${GFX}/vk_android/*.c)   # vk_android: the NVN → Vulkan replay
# Lossless Scaling frame generation (dm/gfx/vk_android/lsfg, ported from Eden): GPL-3.0-or-later, so a libnxhost.so built with it (the default) is GPL-3.0-or-later as a whole
# (android/README.md, android/NOTICE.md). -DNX_LSFG=OFF (Gradle -PnxLsfg=false) leaves it out: the rest of nxnative is MIT, and vka_framegen.c then still has Native FG (its own MIT pacer, vka_fgnpace.h) and reports LSFG as "not in this build"
option(NX_LSFG "Lossless Scaling frame generation (GPL-3.0-or-later)" ON)
if(NX_LSFG)
  file(GLOB LSFG_C CONFIGURE_DEPENDS ${GFX}/vk_android/lsfg/*.c)
  list(APPEND GFX_C ${LSFG_C})
  # Lossless Scaling 4's DLL holds DXBC; DXVK's dxbc front end (zlib/libpng, dm/gfx/vk_android/lsfg/dxbc) translates it to SPIR-V on load.
  file(GLOB DXBC_SRC CONFIGURE_DEPENDS ${GFX}/vk_android/lsfg/dxbc/src/dxbc/*.cpp ${GFX}/vk_android/lsfg/dxbc/src/spirv/*.cpp ${GFX}/vk_android/lsfg/dxbc/src/util/*.cpp)
  add_library(nx_dxbc STATIC ${DXBC_SRC} ${GFX}/vk_android/lsfg/lsfg_dxbc.cpp)
  set_target_properties(nx_dxbc PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
  target_include_directories(nx_dxbc PRIVATE ${GFX}/vk_android/lsfg/dxbc/include/dxbc ${GFX}/vk_android/lsfg/dxbc/include/spirv ${GFX}/vk_android/lsfg/dxbc/include/util ${GFX}/vk_android/lsfg/dxbc/include/dxvk ${GFX}/vk_android/lsfg ${TP}/vulkan-headers/include)
  target_compile_options(nx_dxbc PRIVATE -O2 -w -fPIC -fexceptions -frtti)
endif()

# libvpx (VP8 / VP9 movies), as the Makefile builds it: its arm64 configuration is plain NEON C
file(GLOB_RECURSE VPX_C CONFIGURE_DEPENDS ${TP}/libvpx/*.c)
add_library(vpx STATIC ${VPX_C})
target_include_directories(vpx PRIVATE ${TP}/libvpx ${TP}/libvpx/config)
target_compile_options(vpx PRIVATE -O3 -moutline-atomics -w)

# zstd's decompressor (one file, dm/third_party/zstd): the Vulkan replay's shader library stores its SPIR-V modules as zstd frames (vka_shlib.c)
add_library(zstddec STATIC ${TP}/zstd/zstddeclib.c)
target_compile_options(zstddec PRIVATE -O3 -moutline-atomics -w -fvisibility=hidden)

include(${CMAKE_CURRENT_LIST_DIR}/OnlineDeps.cmake)

# dav1d (AV1 movies, dm/third_party/dav1d): C sources and per-bit-depth wrappers
file(GLOB DAV1D_C CONFIGURE_DEPENDS ${TP}/dav1d/src/*.c ${TP}/dav1d/config/tmpl/*.c)
list(FILTER DAV1D_C EXCLUDE REGEX "_tmpl\\.c$")
list(APPEND DAV1D_C ${TP}/dav1d/src/arm/cpu.c)
# and its arm64 assembly (the NEON / dotprod / i8mm / SVE kernels, picked at run time by src/arm/cpu.c), with dav1d_config/config.h ahead of the vendored config, whose non-Apple
# block turns the assembly off: C only, a 2560x1440 AV1 frame of Fire Emblem Fortune's Weave's heaviest movie (NR14_00, 50-73 Mbit/s) took 18-21 ms of the submitting thread on the Pad 3
file(GLOB DAV1D_S CONFIGURE_DEPENDS ${TP}/dav1d/src/arm/64/*.S)
list(FILTER DAV1D_S EXCLUDE REGEX "(_tmpl|/util)\\.S$")
add_library(dav1d STATIC ${DAV1D_C} ${DAV1D_S})
target_include_directories(dav1d PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/dav1d_config ${TP}/dav1d ${TP}/dav1d/include ${TP}/dav1d/config)
target_compile_options(dav1d PRIVATE -O3 -moutline-atomics -w -fvisibility=hidden)
target_compile_definitions(dav1d PRIVATE _GNU_SOURCE)

# The standalone build uses game.py directly. The APK collects those profiles into a runtime table.
function(nxhost_add tgt game)
  set(GAME_H ${GEN}/${game}/game_profile.h)
  if(NX_GAMES)
    set(SEED_H ${GEN}/catalog/vk_prewarm_seed.h)
    add_custom_target(${tgt}_seed COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/catalog.py "${NX_GAMES}" ${GEN}/catalog
        BYPRODUCTS ${GAME_H} ${SEED_H} ${GEN}/catalog/catalog.inc VERBATIM)
    list(APPEND HOST_C ${CMAKE_CURRENT_SOURCE_DIR}/catalog.c)
  else()
    add_custom_command(OUTPUT ${GAME_H}
      COMMAND ${Python3_EXECUTABLE} ${ROOT}/dm/games/game.py header ${game} ${GAME_H}
      DEPENDS ${ROOT}/dm/games/${game}/game.tsv ${ROOT}/dm/games/game.py
      COMMENT "game profile ${game}")
    # The profile's prewarm seed list (vk_prewarm.bin, when it has one) as bytes for the Vulkan replay (vka_pso.c pw_load; dm/gfx/vk_android/vka_pwlist.h). A target that runs at
    # every build (a seed file added after CMake configured would not be seen by a DEPENDS list); game.py writes the header only when it changes
    set(SEED_H ${GEN}/${game}/vk_prewarm_seed.h)
    add_custom_target(${tgt}_seed COMMAND ${Python3_EXECUTABLE} ${ROOT}/dm/games/game.py seed ${game} ${SEED_H} BYPRODUCTS ${SEED_H} COMMENT "prewarm seed ${game}")
  endif()
  add_library(${tgt} SHARED ${HOST_C} ${GFX_C} ${ASM_OUT} ${GAME_H} ${SEED_H})
  add_dependencies(${tgt} ${tgt}_seed nx_gsr2_convert nx_pack_d24s8 nx_depth_copy nx_fsr_zflip nx_ndsr nx_rt_words)
  target_include_directories(${tgt} PRIVATE ${GEN} ${GEN}/${game} ${GFX}/nvn/include ${TP}/vulkan-headers/include ${TP}/libvpx ${TP}/libvpx/config ${TP}/dav1d/include ${TP}/stb_vorbis ${HOST} ${NX_COOP_VENDOR_DIR})
  # DM_NUP_ZSTD: compressed files of a NUP container are decompressed with zstddec (dm/host/nup_image.h)
  target_compile_definitions(${tgt} PRIVATE _GNU_SOURCE DM_NUP_ZSTD NX_ONLINE=1 NX_COOP_VENDOR=${NX_COOP_VENDOR} $<$<BOOL:${NX_LSFG}>:NX_LSFG>)
  # Keep the baseline arm64-v8a (ARMv8.0) instruction set and use -moutline-atomics for runtime LSE dispatch, with -O3 -fno-strict-aliasing and ThinLTO across GFX_C for cross-TU inlining.
  # Hidden visibility: the assembly reaches C symbols with adrp, which a shared library allows only for symbols it binds itself.
  # -Wno-format: the host prints uint64_t with %ll* (unsigned long long on Darwin, unsigned long on Linux: the same 64 bits).
  target_compile_options(${tgt} PRIVATE -O3 -fno-strict-aliasing -moutline-atomics -g -Wall -Wno-unused-function -Wno-format -fvisibility=hidden)
  set_source_files_properties(${GFX_C} PROPERTIES COMPILE_OPTIONS "-flto=thin")
  target_link_options(${tgt} PRIVATE -flto=thin -Wl,--icf=safe -Wl,-Bsymbolic -Wl,--no-undefined -Wl,--error-limit=0 -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/libnxhost.map)
  set_target_properties(${tgt} PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/libnxhost.map)
  target_link_libraries(${tgt} PRIVATE vpx dav1d zstddec mbedtls nghttp2 aaudio mediandk android log m dl z)   # libvulkan.so is opened at run time (vka_dev.c)
  if(NX_LSFG)
    target_link_libraries(${tgt} PRIVATE nx_dxbc)
  endif()
endfunction()

if(NX_GAMES)
  nxhost_add(nxhost catalog)
else()
  nxhost_add(nxhost ${GAME})
endif()

# Custom GPU drivers (DM_VK_DRIVER, android/README.md "Custom GPU drivers"): libadrenotools and liblinkernsbypass (BSD-2-Clause, dm/third_party/libadrenotools), as Eden loads Turnip.
# libnxadreno.so is the loader; libhook_impl.so and libmain_hook.so are the hooks it loads into a linker namespace of its own (they must keep these names). The host opens
# libnxadreno.so only when DM_VK_DRIVER names a driver (vka_driver.c): linkernsbypass's constructor patches dlopen's page, so the system driver path loads none of this
enable_language(CXX)
set(ADT ${TP}/libadrenotools)
add_library(nx_linkernsbypass STATIC ${ADT}/lib/linkernsbypass/android_linker_ns.cpp ${ADT}/lib/linkernsbypass/elf_soname_patcher.cpp)
target_include_directories(nx_linkernsbypass PUBLIC ${ADT}/lib/linkernsbypass)
target_compile_options(nx_linkernsbypass PRIVATE -O2 -w -fPIC)
add_library(nxadreno SHARED ${ADT}/src/driver.cpp)
target_include_directories(nxadreno PRIVATE ${ADT}/include ${ADT})
target_compile_options(nxadreno PRIVATE -O2 -w)
target_link_libraries(nxadreno PRIVATE nx_linkernsbypass android log dl)
add_library(hook_impl SHARED ${ADT}/src/hook/hook_impl.cpp ${CMAKE_CURRENT_SOURCE_DIR}/adreno_binder_compat.c)
target_include_directories(hook_impl PRIVATE ${ADT}/include)
target_compile_options(hook_impl PRIVATE -O2 -w)
# Each driver namespace preloads hook_impl, not main_hook. Its Binder annotation
# must be in that namespace's global lookup group to satisfy a driver's imports.
target_link_options(hook_impl PRIVATE -Wl,-z,global)
set_target_properties(hook_impl PROPERTIES CXX_VISIBILITY_PRESET hidden)
target_link_libraries(hook_impl PRIVATE nx_linkernsbypass android log dl)
add_library(main_hook SHARED ${ADT}/src/hook/main_hook.c)
target_include_directories(main_hook PRIVATE ${ADT}/include)
target_compile_options(main_hook PRIVATE -O2 -w)
target_link_options(main_hook PRIVATE -Wl,-z,global)
target_link_libraries(main_hook PRIVATE hook_impl)

# The PowerVR shim (tools/powervr-shim), loaded by itself on PowerVR phones when no driver is picked (vka_driver.c). The name must stay libvulkan_pvrplaced.so
add_library(vulkan_pvrplaced SHARED ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/powervr-shim/shim.cpp)
target_compile_features(vulkan_pvrplaced PRIVATE cxx_std_20)
target_include_directories(vulkan_pvrplaced PRIVATE ${TP}/vulkan-headers/include)
target_compile_options(vulkan_pvrplaced PRIVATE -O2 -w -fvisibility=hidden -include ${TP}/vulkan-headers/include/vulkan/vulkan_core.h)
target_link_options(vulkan_pvrplaced PRIVATE -static-libstdc++ -Wl,--exclude-libs,ALL)
target_link_libraries(vulkan_pvrplaced PRIVATE log dl)

# Lossless Scaling frame generation 4.0 (LSFG4-VK, dm/third_party/lsfg4-vk, GPL-3.0-only; the glue in dm/gfx/vk_android/lsfg4): one library beside the hosts, opened by
# vka_framegen.c when LSFG 4.0 is picked. Its two own GLSL passes are compiled with the NDK's glslc (src/pyramid.cmake); the model's shaders come from the user's Lossless.dll
if(NX_LSFG)
  set(FF4 ${TP}/lsfg4-vk)
  file(GLOB FF4_DXBC CONFIGURE_DEPENDS ${FF4}/third_party/dxbc/src/dxbc/*.cpp ${FF4}/third_party/dxbc/src/spirv/*.cpp ${FF4}/third_party/dxbc/src/util/*.cpp)
  add_library(nxlsfg4 SHARED ${GFX}/vk_android/lsfg4/nxlsfg4.cpp ${FF4_DXBC})
  include(${FF4}/src/pyramid.cmake)
  ff4_aux_shaders(nxlsfg4)
  target_compile_features(nxlsfg4 PRIVATE cxx_std_20)
  target_include_directories(nxlsfg4 PRIVATE ${TP}/vulkan-headers/include ${FF4}/include ${FF4}/src ${FF4}/third_party/picosha2 ${FF4}/third_party/dxbc/include/dxbc
    ${FF4}/third_party/dxbc/include/spirv ${FF4}/third_party/dxbc/include/util ${FF4}/third_party/dxbc/include/dxvk)
  target_compile_options(nxlsfg4 PRIVATE -O2 -w -fexceptions -frtti -fvisibility=hidden -ffunction-sections -fdata-sections)
  target_link_options(nxlsfg4 PRIVATE -Wl,--gc-sections -Wl,--no-undefined -Wl,--exclude-libs,ALL)
endif()

# nxreplay: the frame replayer, an executable for adb shell (pushed beside libnxhost.so, run with LD_LIBRARY_PATH; android/TESTING.md "Frame capture and replay"). Gradle does not
# build it (the APK does not carry it): cmake --build <build> --target nxreplay
if(NOT NX_GAMES)
  add_executable(nxreplay EXCLUDE_FROM_ALL nxreplay.c)
  target_link_libraries(nxreplay PRIVATE nxhost)
  # nxoodle: the game's own Oodle decoder on the phone for a PC packer (DM_OODLE_SERVE tool mode, nxoodle.c); not in the APK either: --target nxoodle
  add_executable(nxoodle EXCLUDE_FROM_ALL nxoodle.c)
  target_link_libraries(nxoodle PRIVATE nxhost)
endif()
