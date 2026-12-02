// What the tests that link hle_nvn.c and hle_bigstack.c without the host need of it: weak definitions, so a test that defines its own keeps it
#include <stddef.h>
#include <stdint.h>
#ifdef DM_TEST_NVN_SDK
int dm_test_sdk_ounce;
int dm_sdk_ounce(void) { return dm_test_sdk_ounce; }   // t_nvn switches SDK targets through the real TextureInitialize boundary
#endif
__attribute__((weak)) uint64_t g_t0_ns;   // process start time (host main.c), read by hle_nvn's per-frame timing
__attribute__((weak)) _Atomic uint64_t dm_present_ns;   // when the last present was made, for DM_HITCH_DUMP (hle_thread.c)
__attribute__((weak)) int dm_guest_as_contains(uintptr_t address) { (void)address; return 0; }   // no guest address space (hle_bigstack.c)
__attribute__((weak)) uint64_t dm_guest_unmapped(uintptr_t address, size_t size) { (void)address; (void)size; return 0; }
__attribute__((weak)) int dm_fps_hold60(void) { return 0; }
__attribute__((weak)) int nxhost_fps_limit_get(void) { return 0; }
__attribute__((weak)) void dm_vi_layer_crop(int c[4]) { c[0] = c[1] = c[2] = c[3] = 0; }   // no vi layer crop (hle_vi.c), read by hle_nvn's present
__attribute__((weak)) void dm_device_share(const void *p, uint64_t size, int share) { (void)p; (void)size; (void)share; }   // no SVC layer (hle_svc.c), told of each memory pool's storage by hle_nvn
__attribute__((weak)) void dm_vi_frame_queued(uint64_t frame, uint64_t at, uint64_t grid, uint64_t tick) { (void)frame; (void)at; (void)grid; (void)tick; }   // no vi layer frame history (hle_vi.c), told of each present by hle_nvn
__attribute__((weak)) void dm_vi_frame_ticket(uint64_t frame, uint64_t ticket) { (void)frame; (void)ticket; }   // no vi layer frame history (hle_vi.c), told of each present's ticket by hle_nvn
