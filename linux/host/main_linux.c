// Entry on Linux: checks the thread slot word (tls_slot.c), then runs the Vulkan selftest (--vk-selftest [frames]) or the host (the arguments dmhost takes: main.c)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
struct ANativeWindow;
int nxhost_main(int argc, char **argv);
int nxhost_vk_selftest(struct ANativeWindow *w, int frames);
void *nx_tls_slot_app_addr(void);
struct ANativeWindow *nx_linux_window(void);   // front_sdl.c
void nxhost_set_window(struct ANativeWindow *w);
#include "game_profile.h"   // DM_GAME_CATALOG, when the host was built with several profiles (NX_GAMES)
#ifdef DM_GAME_CATALOG
int nxhost_select(const char *title, int program);   // android/host/catalog.c
// A host built with every profile (NX_GAMES) runs one of them: NX_GAME=<title ID>, else the title ID its own name ends with (nxhost_<title ID>, a link to nxhost).
// NX_PROGRAM=<n> picks another program of a title that has several
static int nx_linux_select(const char *argv0) {
    const char *id = getenv("NX_GAME");
    if (!id || !*id) { const char *b = strrchr(argv0, '/'); b = b ? b + 1 : argv0; id = strncmp(b, "nxhost_", 7) ? "" : b + 7; }
    const char *pr = getenv("NX_PROGRAM"); long program = 0;
    if (pr && *pr) {
        char *end; program = strtol(pr, &end, 10);
        if (*end || program < 0 || program > 255) { fprintf(stderr, "[RED] NX_PROGRAM='%s' is not a program number\n", pr); return 0; }
    }
    if (nxhost_select(id, (int)program)) return 1;
    fprintf(stderr, "[RED] no profile for '%s' in this host: set NX_GAME=<title ID>, or run it as nxhost_<title ID>\n", id);
    return 0;
}
#endif
int nx_linux_entry(int argc, char **argv) {
    void **tp; __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tp));
    if ((void *)(tp + 2) != nx_tls_slot_app_addr()) {
        fprintf(stderr, "[RED] thread slot word: tpidr_el0 + 0x10 is %p but nx_tls_slot_app is at %p: another thread-local variable comes first, or the block is aligned above 16\n", (void *)(tp + 2), nx_tls_slot_app_addr());
        return 70;
    }
#ifdef DM_GAME_CATALOG
    if (!nx_linux_select(argv[0])) return 64;
#endif
    if (argc > 1 && !strcmp(argv[1], "--vk-selftest")) {
        int frames = argc > 2 ? atoi(argv[2]) : 60;
        int r = nxhost_vk_selftest(nx_linux_window(), frames);
        fprintf(stderr, "vk selftest: %d\n", r);
        return r;
    }
    struct ANativeWindow *w = nx_linux_window(); if (w) nxhost_set_window(w);
    return nxhost_main(argc, argv);
}
#undef main
int main(int argc, char **argv) { return nx_linux_entry(argc, argv); }
