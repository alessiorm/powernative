// A submit flattens all control lists into one movable block before Vulkan reads its fences.
// Store byte offsets in replay order. A missing or full index selects the original walk.
#ifndef NVN_CMDINDEX_H
#define NVN_CMDINDEX_H
#include <stddef.h>
#include <stdint.h>
enum { NVN_SYNC_MAX = 128 };
typedef struct { unsigned n; size_t at[NVN_SYNC_MAX]; } nvn_cmdindex;
static inline void nvn_sync_add(nvn_cmdindex *x, size_t at) {
    if (x->n < NVN_SYNC_MAX) x->at[x->n] = at;
    if (x->n <= NVN_SYNC_MAX) x->n++;
}
static inline int nvn_sync_complete(const nvn_cmdindex *x) { return x && x->n <= NVN_SYNC_MAX; }
#endif
