// Compare indexed offsets with a whole walk over growing, flattened submissions.
#include "../../gfx/nvn/nvn_cmdindex.h"
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
int main(void) {
    assert(!nvn_sync_complete(NULL));
    for (unsigned count = 0; count <= NVN_SYNC_MAX + 2; count++) {
        nvn_cmdindex x; x.n = 0;
        size_t used = 0;
        uint8_t *data = NULL;
        for (unsigned i = 0; i < count; i++) {
            size_t run = 8 * (1 + i % 23);
            nvn_sync_add(&x, used + run);
            data = realloc(data, used + run + 16); assert(data);
            for (size_t k = 0; k < run; k += 8) data[used + k] = 0;
            data[used + run] = (uint8_t)(1 + i % 4);
            used += run + 16;
        }
        assert(nvn_sync_complete(&x) == (count <= NVN_SYNC_MAX));
        if (nvn_sync_complete(&x)) {
            unsigned k = 0;
            for (size_t i = 0; i < used; i += data[i] ? 16 : 8)
                if (data[i]) { assert(k < x.n && i == x.at[k]); k++; }
            assert(k == x.n);
        }
        free(data);
    }
    puts("submit index: ordered offsets, relocation and overflow passed");
}
