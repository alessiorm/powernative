# PowerVR placed-memory shim

The PowerVR system driver (tested: 26.1 on the Pixel 10 Pro XL) lacks two things the host needs:

- **`VK_EXT_map_memory_placed`**: the game's memory must sit at fixed addresses. The shim exports each allocation as a
  file descriptor and maps it with `mmap(MAP_FIXED)` at the wanted address (whole allocations only).
- **BC6H / BC7 textures**: the driver has only BC1-5. The shim creates RGBA images instead and decodes each upload on the
  CPU in `vkQueueSubmit` ([bcdec](https://github.com/iOrange/bcdec), MIT), on a thread pool (`PVRPLACED_BC_THREADS`,
  default 5; `0` = serial). The host can also hand the decoding to the shim in the background (`DM_VK_ASYNC_BC`).

It loads the real driver (`vulkan.powervr.so`) and hooks `GetInstanceProcAddr`.

**It goes by what the driver can do, not by the phone.** At start it asks the driver for placed maps, BC7 and BC6H. What the
driver has itself is passed through untouched, only what is missing is emulated; the `v50:` log line says which. Tested on the
Pixel 10 Pro XL only. `PVRPLACED_NATIVE=0` emulates everything, for a driver that reports a feature which does not work.

**The app brings it along** (since 1.0.6.3) and loads it on PowerVR phones while no other GPU driver is picked.
`DM_VK_DRIVER=system` in `env.txt` turns that off. A driver you picked, this zip included, comes first.

By hand (older versions): build or download `powervr-shim.zip`, then in the app Settings › **GPU driver** › **Install…** › **Pick a zip…**.
Build: `NDK=/path/to/android-ndk sh build.sh`. Comments in `shim.cpp` are partly German.

Test switch `PVRPLACED_BC_GPU` (0 = off, default; 1 = GPU; 2 = CPU with the GPU path ready; 3 = Auto; `GPUBC=1 sh build.sh` builds
`powervr-shim-gpubc.zip` with 3). From 1 up, the quick menu (`PVRPLACED_BC_GPU`) or `Download/pvrplaced-bcgpu.txt` holding `0`, `1` or `3`
switches live, read once a second. The GPU decodes BC6H/BC7 with `bcdec_buf.comp` into the same staging buffer, in command buffers of the
shim's own submitted with a fence just before the game's submit. Auto gives everything to the GPU (about 4x faster than the CPU pool on the
Pixel 10); the CPU only helps while the GPU has a backlog over 8 ms and the process uses under half the cores. Every 5 s a `v49` log line
reports what each side decoded and how long it took. `SPV=1 sh build.sh` regenerates `bcdec_buf_spv.h`.

Debug switches: `PVRPLACED_BC_DEBUG=1` paints BC7 magenta and BC6H green; log in `Download/pvrplaced-log.txt`.
A development loader (`PVRPLACED_DEV_LOADER`, off in this build) can load a newer copy from `Download/`; leave it off in
builds for others, since any app with storage access could place that file.
