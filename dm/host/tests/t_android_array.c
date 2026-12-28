// Inject a failed allocation before and after the table holds a live record.
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
static int fail;
static void *resize(void *p, size_t n) { return fail ? NULL : realloc(p, n); }
#define realloc resize
#include "../../gfx/vk_android/vka_array.h"
#undef realloc

int main(void) {
    int cap = 0;
    fail = 1;
    assert(!vka_array_grow(NULL, &cap, 2, sizeof(int)) && cap == 0);
    fail = 0;
    int *p = vka_array_grow(NULL, &cap, 2, sizeof *p);
    assert(p && cap == 2);
    p[1] = 37;
    fail = 1;
    assert(!vka_array_grow(p, &cap, 2, sizeof *p) && p[1] == 37 && cap == 2);
    fail = 0;
    assert(!vka_array_grow(p, &cap, 2, SIZE_MAX) && cap == 2);
    p = vka_array_grow(p, &cap, 2, sizeof *p);
    assert(p && p[1] == 37 && cap == 4);
    cap = INT_MAX;
    assert(!vka_array_grow(p, &cap, 2, sizeof *p) && cap == INT_MAX);
    free(p);
    puts("t_android_array: ok");
    return 0;
}
