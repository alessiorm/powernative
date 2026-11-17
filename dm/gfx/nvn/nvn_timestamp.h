// NVN counter timestamps are 614.4 MHz ticks (384 ticks per 625 ns), not the CPU's 19.2 MHz system counter.
// Keep the guest clock's epoch in both directions. Wide products avoid overflow on long host uptimes.
#pragma once
#include <stdint.h>

// NVN2 (Switch 2) records nanoseconds instead: seedds/nxnative d6bb5894 (nn::gfx's NVN2 GetDuration takes the raw difference as ns; Welcome Tour's GPU times read 0.6144x before)
__attribute__((weak)) int nvn_timestamp_ns;   // 1: the raw unit is the nanosecond (NVN2), set in nvnDeviceInitialize from dm_sdk_ounce
static inline uint64_t nvn_timestamp_from_ns(uint64_t ns) { return nvn_timestamp_ns ? ns : (uint64_t)((__uint128_t)ns * 384 / 625); }
static inline uint64_t nvn_timestamp_to_ns(uint64_t ticks) { return nvn_timestamp_ns ? ticks : (uint64_t)((__uint128_t)ticks * 625 / 384); }
