// Missing vertex producers must not affect unrelated draws or survive a
// successful write to the same output. Run under the host sanitizers.
#include "../../gfx/vk_android/vka_rt_inputs.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
    rt_inputs s = {0};
    uint64_t base = 1ull << 36;
    rt_note_input(&s, base, 128, 0);
    assert(!s.n && !s.entries);
    for (unsigned i = 0; i < 300; i++) {
        rt_note_input(&s, base + i * 4096, 128, 1);
        rt_note_input(&s, base + i * 4096, 128, 1);
    }
    assert(!s.failed && s.n == 300);
    assert(rt_find_input(&s, base, 128) < s.n);
    assert(rt_find_input(&s, base, 127) == s.n);
    assert(rt_find_input(&s, base + 4, 128) == s.n);
    rt_note_input(&s, base, 127, 0);
    assert(s.n == 300);
    for (unsigned i = 0; i < 300; i++) {
        uint64_t address = base + i * 4096;
        assert(rt_find_input(&s, address, 128) < s.n);
        rt_note_input(&s, address, 128, 0);
        assert(rt_find_input(&s, address, 128) == s.n);
    }
    assert(!s.n);
    free(s.entries);
    puts("t_android_rt_inputs: ok");
}
