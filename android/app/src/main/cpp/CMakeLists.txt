# One JNI shim links the shared host. Native.load selects the title and program before starting the game.
# All are linked for 16 KB pages (Android 15+ devices may use them; NDK 28 does this by default, the flag keeps it explicit)
cmake_minimum_required(VERSION 3.22)
project(nxlaunch C)
if(NOT NX_GAMES)
  message(FATAL_ERROR "NX_GAMES is not set: -DNX_GAMES=<title ID>,… (build.gradle passes nxGames)")
endif()
set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384")
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../../host ${CMAKE_CURRENT_BINARY_DIR}/host)
# Source paths in nxlaunch (__FILE__, debug info) relative to the repository, not the build machine's folders; android/host sets the same for the hosts
get_filename_component(NX_REPO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../../.. ABSOLUTE)
add_compile_options(-ffile-prefix-map=${NX_REPO_ROOT}/=)
add_library(nxlaunch SHARED nxlaunch.c)
target_include_directories(nxlaunch PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../dm/host/android ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../dm/gfx/vk_android) # the host's launcher interface
target_compile_options(nxlaunch PRIVATE -O2 -g -Wall -Wextra -Wno-unused-parameter)
target_link_options(nxlaunch PRIVATE -Wl,--no-undefined)
target_link_libraries(nxlaunch PRIVATE nxhost android log)

add_library(nxpack_decoder SHARED nxpack_decoder.c)
target_compile_options(nxpack_decoder PRIVATE -Wall -Wextra)
target_link_libraries(nxpack_decoder PRIVATE dl)

# The game process's early working folder (NxApp: before any Vulkan instance, for the PowerVR driver's powervr.ini)
add_library(nxearly SHARED nxearly.c)
target_compile_options(nxearly PRIVATE -Wall -Wextra)
