# Persona 3 Reload (Nintendo Switch 2) (`040091C0232EE000`)

Update v262144. Unreal Engine 4.27.2 uses SDK 19.3.5, NVN2, CRIWARE and the SDK movie module. The profile uses a 64 GiB virtual alias region for the observed 62 GiB engine reservation. Shader extraction reads tagged Sage records.

## Validation

The default Android roster includes v262144 as experimental. The opening selection covers 1,957 observed shaders plus one paired pixel shader.

Upstream reached Iwatodai Station on the Mac. Android launched update v262144 using the `.nup` reader and a staged code pack. The Qualcomm system driver reached the Iwatodai HUD after a warm retry, then stopped presenting after the Vulkan host reported an invalid completion record. Turnip reached the opening movie from a new game. A later Qualcomm run passed the opening movies and faulted at `main+0x4008778` without an invalid completion record. In the registered v262144 build, the caller at `main+0x1f61448` loads the graphics state pointer from offset `0x50` of its argument; the callee read offset `0x14` from the invalid value `0x100000004`. The writer of the invalid pointer and the earlier completion record issue are open.

### Android opening on AYN Thor

With the original FMallocBinned3, update v262144 passed the opening movies and kept presenting in the Iwatodai Station scene on both Qualcomm and Turnip Mesa 27.0.0-devel. The runtime shader layer alone drew the HUD over a broken background. On Qualcomm this showed as flashing colored dots over white. A separate Qualcomm run with the host allocator at the same stock frame rate crashed inside the Vulkan driver after the movies.

An offline Vulkan library built with shader facts from this dump restored the character, stairs, railings and scenery. Both drivers responded to movement input for more than 20 seconds in the station. Qualcomm presented at about 5 FPS. Turnip presented at about 30 FPS with bright bloom artifacts. The library used the upstream opening selection and delivered 1,929 of 1,958 requested shaders. The other 29 require bindless image atomics the translator currently rejects. This run used the game's stock frame-rate settings, the stronger RAM saver and the shader layer for additional requests.

### Character lighting at Iwatodai Station

On Turnip Mesa 27.0.0-devel the jacket appeared pale blue-white while moving by the bins, and the escalator had a bright red bloom. The Qualcomm capture showed a dark green jacket. The four graphics shader misses first seen in the Turnip station run are vertex and pixel shaders from the plant master material. All four translate when selected from the dump, along with two additional paired pixel shaders. A later Turnip run with those shaders reached the bins near the escalator with a dark jacket and without the bright bloom. The same captured frame replayed on Turnip with and without the extra library had identical RGB pixels over the jacket and escalator. The Qualcomm replay of that capture also had the dark jacket. A fresh Turnip run from a cold pipeline cache without the extra plant shaders also drew a dark jacket and normal escalator. Restoring both missing compute shaders in the same station replay ran two more dispatches and changed some scene pixels, but the jacket and escalator crops were unchanged. The intermittent live lighting fault remains open.

## Found on this game

- [Indexed image atomics in Vulkan translation](../../../docs/reference/shaders.md#indexed-image-atomics-in-vulkan-translation). Two of the rejected compute shaders were requested during the opening. The connection to the station's lighting remains open.
