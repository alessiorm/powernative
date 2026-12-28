#include <assert.h>
#include "vka_psosync.h"

#define CHECK(c, label) assert((c) && label)
int main(void) {
    // One thread initialising storage buffers can publish counters to the CPU before the next dispatch.
    dmsh_vk_entry e = {.local = {1, 1, 1}, .bind_count = 2};
    dmsh_vk_bind b[] = {{.kind = DMSH_VK_KIND_CBUF}, {.kind = DMSH_VK_KIND_SBUF, .flags = DMSH_VK_BF_RW}};
    CHECK(vkps_single_buffer_writer(&e, b, 1, 1, 1, 0), "counter initialisation");
    CHECK(!vkps_single_buffer_writer(&e, b, 1, 1, 1, 1), "indirect group count");
    CHECK(!vkps_single_buffer_writer(&e, b, 1, 2, 1, 0), "two groups");
    e.local[2] = 2;
    CHECK(!vkps_single_buffer_writer(&e, b, 1, 1, 1, 0), "two threads per group");
    e.local[2] = 1;
    b[1].kind = DMSH_VK_KIND_IMG;
    CHECK(!vkps_single_buffer_writer(&e, b, 1, 1, 1, 0), "image write");
    b[1].desc = 5;
    CHECK(vkps_single_buffer_writer(&e, b, 1, 1, 1, 0), "storage texel buffer");
    b[1].flags = 0;
    CHECK(!vkps_single_buffer_writer(&e, b, 1, 1, 1, 0), "read-only texel buffer");
    b[1].desc = 7; b[1].flags = DMSH_VK_BF_RW;
    b[1].kind = DMSH_VK_KIND_SBUF_UBO;
    CHECK(vkps_single_buffer_writer(&e, b, 1, 1, 1, 0), "buffer address from a uniform");
    b[1].flags = 0;
    CHECK(!vkps_single_buffer_writer(&e, b, 1, 1, 1, 0), "read-only buffer");
    return 0;
}
