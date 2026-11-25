// vka_spv_fs_strip_alpha_kill (DM_VK_ALPHA_STRIP) on real modules: argv pairs <in.spv> <expected 0|1> [<out.spv>]; a module whose only discards are the alpha test's
// loses them (no OpKill left, same size), one with another discard stays as it is
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include "../vk_android/vka_spvpatch.h"
int main(int argc, char **argv) {
    int fails = 0;
    for (int a = 1; a + 2 < argc + 1; a += 3) {
        FILE *f = fopen(argv[a], "rb"); if (!f) { printf("FAIL: %s not read\n", argv[a]); return 1; }
        fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET); uint32_t *w = malloc(n); fread(w, 1, n, f); fclose(f);
        size_t nw = n / 4; int want = atoi(argv[a + 1]), got = vka_spv_fs_strip_alpha_kill(w, nw), kills = 0;
        for (size_t i = 5; i < nw; i += w[i] >> 16) { if ((w[i] & 0xffff) == 252) kills++; if (!(w[i] >> 16)) break; }
        if (got != want || (got && kills)) { printf("FAIL: %s stripped %d (want %d), %d discards left\n", argv[a], got, want, kills); fails++; }
        if (a + 2 < argc && argv[a + 2][0] != '-') { FILE *o = fopen(argv[a + 2], "wb"); fwrite(w, 4, nw, o); fclose(o); }
        if (!got && vka_spv_fs_may_discard(w, nw) != 1 && kills) { printf("FAIL: %s may_discard changed\n", argv[a]); fails++; }
        free(w);
    }
    printf(fails ? "t_alpha_strip: %d failed\n" : "t_alpha_strip: ok\n", fails);
    return fails != 0;
}
