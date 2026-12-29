# nxhost for aarch64 Linux (glibc): the Android host's sources, built as an executable against the stand-ins in linux/shim for the Android NDK interfaces.
# The host's own sources are compiled with __ANDROID__ defined (they select their Linux-kernel paths with it) and NX_LINUX=1 (the few places where Bionic and glibc differ).
#   cmake -S linux/host -B linux/build -G Ninja -DCMAKE_TOOLCHAIN_FILE=linux/host/aarch64-clang.cmake -DGAME=<base game title ID>
cmake_minimum_required(VERSION 3.22)
project(nxhost_linux C CXX ASM)
if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
  message(FATAL_ERROR "nxhost runs the game's own ARM64 code: build for aarch64")
endif()
if(NX_GAMES)
  set(GAME catalog)
elseif(NOT GAME)
  message(FATAL_ERROR "GAME is not set: -DGAME=<base game title ID> (the profiles are in dm/games), or -DNX_GAMES=<title ID>,… for one host with every profile of the list")
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(HOST ${ROOT}/dm/host)
set(GFX ${ROOT}/dm/gfx)
set(TP ${ROOT}/dm/third_party)
set(SHIM ${ROOT}/linux/shim)
set(AND ${ROOT}/android/host)
set(GEN ${CMAKE_CURRENT_BINARY_DIR}/gen)

find_program(NX_GLSLC glslc NO_CMAKE_FIND_ROOT_PATH REQUIRED)
include(${GFX}/vk_android/gsr2/convert_shader.cmake)
# The depth copy and ray-query shaders, as android/host/CMakeLists.txt builds them
include(${GFX}/vk_android/pack_d24s8.cmake)
set(DEPTH_COPY ${GFX}/vk_android/depth_copy.frag)
add_custom_command(OUTPUT ${GEN}/depth_copy_words.h
  COMMAND ${CMAKE_COMMAND} -E make_directory ${GEN}
  COMMAND ${NX_GLSLC} -O --target-env=vulkan1.1 -mfmt=c ${DEPTH_COPY} -o ${GEN}/depth_copy_words.h
  DEPENDS ${DEPTH_COPY} VERBATIM)
add_custom_target(nx_depth_copy DEPENDS ${GEN}/depth_copy_words.h)
# The depth flip before the FSR 3.1 passes, as android/host/CMakeLists.txt builds it: vka_fsr3.c takes the header when it is there (__has_include), so the
# host builds without this rule but then has no depth flip for a game whose depth is forward Z
find_program(NX_SPIRV_VAL spirv-val NO_CMAKE_FIND_ROOT_PATH REQUIRED)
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
set(NDSR_HEADERS ${GEN}/ndsr/vka_ndsr_fsr.h ${GEN}/ndsr/vka_ndsr_sgsr.h)
add_custom_command(OUTPUT ${NDSR_HEADERS}
  COMMAND ${CMAKE_COMMAND} -E make_directory ${GEN}/ndsr
  COMMAND ${CMAKE_COMMAND} -E env "GLSLC=${NX_GLSLC}"
          ${Python3_EXECUTABLE} ${NDSR_DIR}/ndsr_spv.py --out-dir ${GEN}/ndsr
  DEPENDS ${NDSR_DIR}/ndsr_spv.py ${NDSR_DIR}/fsr/ndsr_out.h ${NDSR_DIR}/fsr/ndsr_crop.h
          ${NDSR_DIR}/fsr/ndsr_easu.comp ${NDSR_DIR}/fsr/ndsr_rcas.comp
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

set(ASM_IN ${HOST}/entry.S ${GFX}/nvn/nvn_entry.S ${GFX}/nvn/nvn_thunks.S)
set(ASM_OUT)
foreach(s ${ASM_IN})
  get_filename_component(n ${s} NAME_WE)
  set(o ${GEN}/asm/${n}.S)
  add_custom_command(OUTPUT ${o} COMMAND ${Python3_EXECUTABLE} ${AND}/macho_asm_to_elf.py ${s} ${o} DEPENDS ${s} ${AND}/macho_asm_to_elf.py)
  list(APPEND ASM_OUT ${o})
endforeach()

file(GLOB HOST_C CONFIGURE_DEPENDS ${HOST}/*.c)
list(REMOVE_ITEM HOST_C ${HOST}/hle_movie_avc.c)
# H.264: FFmpeg's libavcodec, built with that decoder and AAC's (linux/build-ffmpeg.sh), when NX_FFMPEG names its include/ and lib/. Without it the Android file is built
# against linux/shim's AMediaCodec, which has no decoder: no pictures, and a game that waits for one of its movies' pictures stops there (Mario Kart 8 Deluxe's menus)
set(NX_FFMPEG "" CACHE PATH "include/libavcodec and lib/libavcodec.a, lib/libavutil.a of FFmpeg for the target (linux/build-ffmpeg.sh)")
if(NX_FFMPEG AND EXISTS "${NX_FFMPEG}/lib/libavcodec.a")
  set(MOVIE_AVC_C ${HOST}/plat/movie_avc_ffmpeg.c)
else()
  set(MOVIE_AVC_C ${HOST}/plat/movie_avc_android.c)
endif()
list(APPEND HOST_C ${HOST}/plat/plat_android.c ${MOVIE_AVC_C} ${HOST}/plat/movie_vpx_android.c ${HOST}/plat/front_android.c)
set(NX_COOP_VENDOR_DIR "${TP}/pokopia-coop" CACHE PATH "The portable co-op module's sources")
set(NX_COOP_VENDOR 0)
if(EXISTS "${NX_COOP_VENDOR_DIR}/coop.h")
  foreach(part ldn vnet mpnet plat auth disc)
    list(APPEND HOST_C "${NX_COOP_VENDOR_DIR}/coop_${part}.c")
  endforeach()
  set(NX_COOP_VENDOR 1)
endif()
file(GLOB HOST_ANDROID_C CONFIGURE_DEPENDS ${HOST}/android/*.c)
list(REMOVE_ITEM HOST_ANDROID_C ${HOST}/android/jni_android.c)   # no Java launcher
if(NX_FFMPEG AND EXISTS "${NX_FFMPEG}/lib/libavcodec.a")   # AAC: libavcodec too
  list(REMOVE_ITEM HOST_ANDROID_C ${HOST}/android/aac_android.c)
  list(APPEND HOST_ANDROID_C ${HOST}/plat/aac_ffmpeg.c)
endif()
list(APPEND HOST_C ${HOST_ANDROID_C})
file(GLOB GFX_C CONFIGURE_DEPENDS ${GFX}/*.c ${GFX}/nvn/*.c ${GFX}/tex/*.c ${GFX}/vk_android/*.c)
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
file(GLOB SHIM_C CONFIGURE_DEPENDS ${SHIM}/*.c)

file(GLOB_RECURSE VPX_C CONFIGURE_DEPENDS ${TP}/libvpx/*.c)
add_library(vpx STATIC ${VPX_C})
target_include_directories(vpx PRIVATE ${TP}/libvpx ${TP}/libvpx/config)
target_compile_options(vpx PRIVATE -O2 -w)
add_library(zstddec STATIC ${TP}/zstd/zstddeclib.c)
target_compile_options(zstddec PRIVATE -O2 -w -fvisibility=hidden)
file(GLOB DAV1D_C CONFIGURE_DEPENDS ${TP}/dav1d/src/*.c ${TP}/dav1d/config/tmpl/*.c)
list(FILTER DAV1D_C EXCLUDE REGEX "_tmpl\\.c$")
list(APPEND DAV1D_C ${TP}/dav1d/src/arm/cpu.c)
file(GLOB DAV1D_S CONFIGURE_DEPENDS ${TP}/dav1d/src/arm/64/*.S)
list(FILTER DAV1D_S EXCLUDE REGEX "(_tmpl|/util)\\.S$")
add_library(dav1d STATIC ${DAV1D_C} ${DAV1D_S})
target_include_directories(dav1d PRIVATE ${AND}/dav1d_config ${TP}/dav1d ${TP}/dav1d/include ${TP}/dav1d/config)
target_compile_options(dav1d PRIVATE -O2 -w -fvisibility=hidden)
target_compile_definitions(dav1d PRIVATE _GNU_SOURCE)

set(GAME_H ${GEN}/${GAME}/game_profile.h)
set(SEED_H ${GEN}/${GAME}/vk_prewarm_seed.h)
if(NX_GAMES)
  # One host for every profile of the list, as the APK's libnxhost.so: android/host/catalog.py writes the profiles as one table and main_linux.c selects a row
  add_custom_target(nxhost_seed COMMAND ${Python3_EXECUTABLE} ${ROOT}/android/host/catalog.py "${NX_GAMES}" ${GEN}/catalog
    BYPRODUCTS ${GAME_H} ${SEED_H} ${GEN}/catalog/catalog.inc VERBATIM)
  list(APPEND HOST_C ${ROOT}/android/host/catalog.c)
else()
  add_custom_command(OUTPUT ${GAME_H} COMMAND ${Python3_EXECUTABLE} ${ROOT}/dm/games/game.py header ${GAME} ${GAME_H}
    DEPENDS ${ROOT}/dm/games/${GAME}/game.tsv ${ROOT}/dm/games/game.py COMMENT "game profile ${GAME}")
  add_custom_target(nxhost_seed COMMAND ${Python3_EXECUTABLE} ${ROOT}/dm/games/game.py seed ${GAME} ${SEED_H} BYPRODUCTS ${SEED_H} COMMENT "prewarm seed ${GAME}")
endif()

# tls_slot.c first: its variable must be the first of the executable's thread-local block (linux/host/tls_slot.c)
add_executable(nxhost ${CMAKE_CURRENT_SOURCE_DIR}/tls_slot.c ${CMAKE_CURRENT_SOURCE_DIR}/main_linux.c ${CMAKE_CURRENT_SOURCE_DIR}/front_sdl.c ${HOST_C} ${GFX_C} ${SHIM_C} ${ASM_OUT} ${GAME_H} ${SEED_H})
add_dependencies(nxhost nxhost_seed nx_gsr2_convert nx_pack_d24s8 nx_depth_copy nx_fsr_zflip nx_ndsr nx_rt_words)
target_sources(nxhost PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/prepare_screen.c)   # the compiling-shaders screen (front_sdl.c)
if(NOT NX_GAMES)
  set_target_properties(nxhost PROPERTIES OUTPUT_NAME nxhost_${GAME})
endif()
target_include_directories(nxhost BEFORE PRIVATE ${SHIM}/include)
# SDL3 (window, gamepads, audio): headers and library of the target system copied into linux/sysroot, else SDL3 built from source (linux/build.sh)
set(NX_SYSROOT ${ROOT}/linux/sysroot CACHE PATH "include/SDL3 and lib/libSDL3.so of the target system")
target_include_directories(nxhost PRIVATE ${NX_SYSROOT}/include)
target_link_directories(nxhost PRIVATE ${NX_SYSROOT}/lib)
# run time: a libSDL3.so.0 in lib/ next to the binary wins, else the system one
set_target_properties(nxhost PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "\$ORIGIN/lib")
target_include_directories(nxhost PRIVATE ${GEN} ${GEN}/${GAME} ${GFX}/nvn/include ${TP}/vulkan-headers/include ${TP}/libvpx ${TP}/libvpx/config ${TP}/dav1d/include ${TP}/stb_vorbis ${HOST} ${NX_COOP_VENDOR_DIR})
target_compile_definitions(nxhost PRIVATE _GNU_SOURCE __ANDROID__=1 __ANDROID_API__=33 NX_LINUX=1 main=nx_host_main DM_NUP_ZSTD NX_COOP_VENDOR=${NX_COOP_VENDOR} $<$<BOOL:${NX_LSFG}>:NX_LSFG>)
target_compile_options(nxhost PRIVATE -O1 -g -Wall -Wno-unused-function -Wno-format -Wno-builtin-macro-redefined -fvisibility=hidden -include ${SHIM}/include/nx_linux_compat.h)
file(GLOB VKA_C ${GFX}/vk_android/*.c)
set_source_files_properties(${VKA_C} PROPERTIES COMPILE_OPTIONS -O2)
# -rdynamic: the host looks some of its own symbols up by name (dlsym); the tables it collects are read through __start_ / __stop_
target_link_options(nxhost PRIVATE -rdynamic -Wl,--allow-shlib-undefined)
if(NX_FFMPEG AND EXISTS "${NX_FFMPEG}/lib/libavcodec.a")
  target_include_directories(nxhost PRIVATE ${NX_FFMPEG}/include)
  target_link_libraries(nxhost PRIVATE ${NX_FFMPEG}/lib/libavcodec.a ${NX_FFMPEG}/lib/libavutil.a)
  # -rdynamic below would export FFmpeg's symbols too, and another libavcodec loaded into the process could bind to them
  target_link_options(nxhost PRIVATE -Wl,--exclude-libs,libavcodec.a:libavutil.a)
endif()
target_link_libraries(nxhost PRIVATE vpx dav1d zstddec SDL3 xcb m dl z pthread)   # libvulkan is opened at run time (vka_dev.c)
if(NX_LSFG)
  target_link_libraries(nxhost PRIVATE nx_dxbc)
endif()
