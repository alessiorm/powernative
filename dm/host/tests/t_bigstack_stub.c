#include <stdint.h>

// These service tests run on host stacks without creating a guest address space.
int dm_guest_as_contains(uintptr_t address) {
    (void)address;
    return 0;
}
