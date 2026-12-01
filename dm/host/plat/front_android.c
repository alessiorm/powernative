// Front end on Android (front.h). The guest runs on the calling thread; the window does not pass through here: the launcher hands its Surface to the NVN → Vulkan replay
// with nxhost_set_window (dm/gfx/vk_android). Text input goes to the launcher's input box (nxhost_text_input_callback); there is no progress screen and no screen to match; nxhost_main is what the APK's launcher calls, with the
// arguments dmhost takes on the Mac (main.c)
#include "../dm.h"
#include "../front.h"
#include "../android/input_android.h"
#include <malloc.h>
#include <stdatomic.h>
#include <sys/prctl.h>
#include <errno.h>
void front_run(void (*guest)(void)) { LOG("front end: the guest runs on this thread; presents go to the launcher's window (nxhost_set_window)"); guest(); }
void *front_metal_layer(void) { return NULL; }
int front_screen_max_fps(void) { return 0; }
int front_screen_variable_refresh(void) { return 0; }
void front_screen_match(int fps) { (void)fps; }
void front_progress(const char *title, long done, long total) { (void)done; (void)total; if (title) { static _Atomic int once; if (!atomic_exchange(&once, 1)) LOG("[RED] front end: no progress screen on Android yet (%s)", title); } }
// Software keyboard input box (front.h): the launcher's dialog over the game (input_android.c, GameActivity's TextInput); the calling guest thread waits for it.
// Without the launcher's callback: -1, the caller's no-window path (cancel)
extern int g_swkbd_min_chars;   // hle_swkbd.c: this input's minimum length from ShowKeyboardArg (the applet keeps OK disabled until the text is long enough)
int front_text_input(const char *title, const char *sub, const char *guide, const char *initial, int max_chars, char *out, int out_cap) {
    return android_text_input(title, sub, guide, initial, max_chars, g_swkbd_min_chars > 0 ? g_swkbd_min_chars : 0, out, out_cap);
}
// User selector (front.h): the launcher's picker over the game (input_android.c, GameActivity's UserPicker); -2 without its callback (the host takes the preselected user)
int front_user_select(const char *const *names, const int *offered, int n, int def) { return android_user_select(names, offered, n, def); }
// Controller applet (front.h): the launcher's join screen over the game (input_android.c, GameActivity's CtrlScreen); -2 without its callback (the host answers at once)
int front_controller_support(const void *arg, int *count) { return android_controller_support(arg, count); }
// A program hands over to another (front.h, hle_oe.c): the launcher reads DM_EXEC_OUT and starts the game's screen again with that program (GameActivity.programHandoff);
// the guest thread waits until the launcher has what it needs, then the host ends. Without the launcher's callback the program just ends
static nxhost_program_fn _Atomic g_pg_fn; static void *_Atomic g_pg_ctx;
void nxhost_program_callback(nxhost_program_fn fn, void *ctx) {
    atomic_store(&g_pg_ctx, ctx); atomic_store(&g_pg_fn, fn);
    LOG("front end: a program switch goes to the launcher%s", fn ? "" : " (none: the program just ends)");
}
unsigned dm_oe_handoff_users(void);
NXHOST_API unsigned nxhost_program_open_users(void) { return dm_oe_handoff_users(); }
void front_program_handoff(int index, const char *name) {
    nxhost_program_fn fn = atomic_load(&g_pg_fn);
    int prev; const char *note; dm_oe_handoff(&prev, &note);
    if (!fn) { LOG("[RED] front end: program %d (%s) cannot be started: the launcher has no program callback; this program ends", index, name ? name : "?"); return; }
    LOG("front end: program %d (%s) handed to the launcher, previous program %d%s%s", index, name ? name : "?", prev, note ? ": " : "", note ? note : "");
    fn(atomic_load(&g_pg_ctx), index, prev, note);
}
int main(int argc, char **argv);
// The launcher (android/app) calls this on a thread of its own with an 8 MB stack, which is not attached to ART. Heap pointer tagging goes off first: Bionic's malloc hands
// out pointers with a tag in the top byte (0xb4) since Android 11, and the host gives malloc'd blocks to the guest (its TLS and thread-local region, the libc passthrough),
// whose code may compare or mask pointers as Horizon's untagged ones. The manifest says the same (allowNativeHeapPointerTagging), this covers a launcher without it
__attribute__((visibility("default"))) int nxhost_main(int argc, char **argv) {
    if (!mallopt(M_BIONIC_SET_HEAP_TAGGING_LEVEL, M_HEAP_TAGGING_LEVEL_NONE)) LOG("[RED] heap pointer tagging could not be turned off: guest code sees tagged pointers");
    // Pointer authentication off for this thread and every thread it creates (guest, driver, replay): Switch 2 SDK code signs return addresses (paciasp/autiasp), and with
    // Android's keys on, a mismatch raises SIGILL on the Tensor (FEAT_FPAC; Ocarina at sdk+0x16d40c). With the A/B keys disabled those hint instructions are NOPs everywhere.
    // Safe here: the frames below (host_thread, __pthread_start) are not signed or never return
    if (prctl(PR_PAC_SET_ENABLED_KEYS, PR_PAC_APIAKEY | PR_PAC_APIBKEY | PR_PAC_APDAKEY | PR_PAC_APDBKEY, 0, 0, 0)) LOG("[RED] pointer authentication could not be turned off (errno %d): signed guest code may fault", errno);
    else LOG("pointer authentication keys off for the host and guest threads");
    return main(argc, argv);
}
int front_ctrl_support(int min, int max) { (void)min; (void)max; return -1; }   // no prompt window on Android: the caller answers as the player closing it
