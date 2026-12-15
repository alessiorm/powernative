# PowerVR placed-memory shim

The PowerVR system driver (tested: 26.1 on the Pixel 10 Pro XL) lacks two things the host needs:

- **`VK_EXT_map_memory_placed`**: the game's memory must sit at fixed addresses. The shim exports each allocation as a
  file descriptor and maps it with `mmap(MAP_FIXED)` at the wanted address (whole allocations only).
- **BC6H / BC7 textures**: the driver has only BC1-5. The shim creates RGBA images instead and decodes each upload on the
  CPU in `vkQueueSubmit` ([bcdec](https://github.com/iOrange/bcdec), MIT), on a thread pool (`PVRPLACED_BC_THREADS`,
  default 5; `0` = serial). The host can also hand the decoding to the shim in the background (`DM_VK_ASYNC_BC`).

Without it nothing draws on PowerVR. It loads the real driver (`vulkan.powervr.so`) and hooks `GetInstanceProcAddr`.

Install: build or download `powervr-shim.zip`, then in the app Settings › **GPU driver** › **Install…** › **Pick a zip…**.
Build: `NDK=/path/to/android-ndk sh build.sh`. Comments in `shim.cpp` are partly German.

Debug switches: `PVRPLACED_BC_DEBUG=1` paints BC7 magenta and BC6H green; log in `Download/pvrplaced-log.txt`.
A development loader (`PVRPLACED_DEV_LOADER`, off in this build) can load a newer copy from `Download/`; leave it off in
builds for others, since any app with storage access could place that file.
