# Stellar Blade Complete Edition (`0400341027E14000`)

Base package v0, in-game version 1.0.0. Unreal Engine 4.26.2 uses SDK 21.4.0, NVN2 and Bink 2. The profile uses a 64 GiB virtual alias region for the observed 62 GiB engine reservation.

## Validation

Android bring-up profile for explicit test builds using `-PnxGames=0400341027E14000`.

Upstream reached the beach combat tutorial on the Mac. Android Prepare succeeded from the installed `.nx`, and both the Qualcomm system driver and Turnip completed the 62 GiB virtual alias reservation. The default settings reached Android's low-memory kill. With the stronger RAM saver, both drivers reached the intro after starting a new game and then reported `VK_ERROR_DEVICE_LOST`. Turnip reproduced the loss with FSR 1 in place of GSR2. On the rerun after the sampler fix, Turnip still lost the device during the intro. Its last observed GPU breadcrumb preceded compute shader `5c01ee27f4aa3382`, followed in the recording by `8294b8f20429b263`. Both use a bindless texture pool and formatless storage-image writes. A lost device can leave the breadcrumb buffer incomplete, so the failing operation remains open along with beach tutorial validation.

## Found on this game

- [Linear samplers paired with integer image views](../../../docs/reference/rendering.md#linear-samplers-paired-with-integer-image-views-android). The integer-format validation errors cleared on the Qualcomm driver after the sampler fix. The render path still reported separate validation errors for unfilterable formats and storage texel buffer writes.
- [Indexed image atomics in Vulkan translation](../../../docs/reference/shaders.md#indexed-image-atomics-in-vulkan-translation). The offline probe recovered 31 rejected shaders requested during the opening.
- [Indirect dispatch with an empty compute shader](../../../docs/reference/rendering.md#indirect-dispatch-with-an-empty-compute-shader). The patched replay elided shader `1978949e6d97ac17` on Turnip Mesa 27.0.0-devel. The intro was still corrupt, and the GPU was lost at frame 8,468. The last compute breadcrumb preceded `5c01ee27f4aa3382`.

### Android opening on AYN Thor

Both compute keys named in the intro trace use 64 threads per workgroup in the dump. A library made from runtime requests alone used a single thread per workgroup. An offline library with the extracted shader facts corrected the group size. The [uniform image binding candidate](../../../docs/reference/shaders.md#vulkan-storage-image-arrays-with-a-handle-in-a-compute-uniform-buffer) resolved the dispatches' images. A second probe used a constant descriptor index and bound the same images.

Turnip Mesa 27.0.0-devel still lost the GPU during the intro with the rebuilt library and either binding probe. PurpleVK 26.3.0-devel also lost the GPU with the constant descriptor index. The game drew parts of the scene with FSR 1 and had severe lighting and geometry artifacts. The library translated 3,447 of the 4,582 shaders in the opening selection. Most failures were compute shaders using bindless image atomics. Beach movement remains unverified.

A full compute barrier after each dispatch reproduced the device loss. A separate Turnip run submitted the two suspected dispatches individually and waited for each submission. It used the bilinear DLSS replacement through the previous failure point and kept presenting past frame 8,900. The opening still showed severe rendering corruption. That run changed the upscale path and the submission schedule together, so it leaves the cause of the earlier loss open.


The unsplit bilinear run also lost the device, at frame 8,215. Its last observed breadcrumb preceded compute shader `1978949e6d97ac17`. A frame captured before that loss replayed to completion on both drivers and showed the same broken geometry on each. Turnip reproduced the live pixels exactly in one replay and differed by at most one byte value per channel in another. All 29 unique missing shader keys in that replay were compute programs that fail on indexed image atomics. Beach combat remains unverified.


A live Turnip run with Vulkan image and buffer robustness enabled still lost the GPU at frame 8,421. In the captured frame, a compiler probe gave compute shader `cde278b13a5607fc` a static R32Uint buffer-image binding from a proven uniform offset using its baked C1 value. Both shader variants passed validation. The Turnip replay then ran eight previously skipped dispatches using a registered five-texel buffer. Its final pixels matched the replay without that shader. The remaining captures contain indexed atomics with other address expressions and formatless image reads or writes.

Restoring all 29 indexed-atomic shaders in the captured frame added buffer writes and left the final corrupted image identical. A live Turnip probe with 54 recovered compute shaders still lost the GPU. The missing work and rendering corruption remain open.

Turnip still logged unmapped GPU reads with the empty dispatch elided. A separate probe initialized the bindless image table to Vulkan null descriptors, used a default sampler for empty sampler slots and cleared stale slots. The driver still logged unmapped reads. The read's source remains open.

With the empty dispatch elided, a second Turnip trace lost the GPU at frame 8,388. The indirect arguments at shader `5c01ee27f4aa3382` were each above the device limit of 65,535 groups. The three words also decode to floats forming a near-unit vector. The argument buffer was inside placed guest RAM. This compute shader reads textures and writes an image, so it remains necessary when the arguments are valid. The next trace identified a writer of one of the invalid patterns.

A Turnip buffer trace observed shader `83f2191c7ab815c0` writing the same packed words seen in an earlier invalid indirect dispatch. The preceding one-workgroup shader `f7bedea8b2a21307` is supposed to initialize three texels with workgroup counts. Replay left its storage texel buffer unbound because the uniform-handle resolver only handled storage images. The storage texel buffer candidate resolved its buffer at uniform slot 13, byte 32, and retyped the write to preserve integer bits. Turnip reached the beach combat tutorial and continued presenting through frame 14,700 in the seven-minute test. The beach scene and character still showed severe rendering corruption.

The Turnip checkpoint resumed beach combat twice. The seven-minute run drew corrupted geometry in parts of the intro, while checkpoint gameplay drew the beach, characters and attacks with visible lighting and geometry artifacts. The hardened binding rewrite passed SPIR-V validation and reloaded the checkpoint. A captured low-health frame showed the beach in intermediate targets before the final scene faded to black. Turnip and the Qualcomm system driver replayed that frame to the same final pixels. Restoring 50 missing compute programs on Turnip added 77 dispatches and modified 234 additional pool blocks. The final pixels were identical, one sampled scene target changed 2,778 pixels and the second was unchanged. Rendering correctness remains open.
