#include <assert.h>
#include <stdio.h>
#include "../../gfx/vk_android/vka_retire.h"

static unsigned queries;
static uint64_t last(void) { ++queries; return UINT64_C(1) << 34; }

int main(void) {
    assert(vka_retire_at(42, last) == 42);
    assert(queries == 0);
    assert(vka_retire_at(0, last) == (UINT64_C(1) << 34) + 1);
    assert(queries == 1);
    puts("t_android_retire: ok");
    return 0;
}
