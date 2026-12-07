// The stall watchdog (crash.c, DM_WATCH_STALL) is held while a library applet is open (hle_oe.c dm_applet_enter / dm_applet_leave, DM_APPLET in hle.h): the game's thread waits
// for the player there and no frame is presented on purpose. Mario Tennis Fever's test run was ended 25 s after Plus opened the controller join screen. This links the real
// crash.c and its watchdog thread: each case runs in a child with a 1 s threshold and waits 2.6 s, so the watchdog's exit (128 + SIGALRM) or a clean exit tells the hold
#include "../hle_oe.c"
#include <signal.h>
#include <sys/wait.h>
void dm_thread_native_wait(int entering) { (void)entering; }   // hle_oe.c's other links (as t_oe.c)
uint64_t now_ns(void) { return 0; }
void dm_audio_suspend(int on) { (void)on; }
void guest_clock_freeze_for(int reason, int on) { (void)reason; (void)on; }
void dm_gfx_suspend(int on) { (void)on; }
void hle_bind_system_event(void *g, int autoclear) { (void)g; (void)autoclear; }
void hle_signal_system_event(void *g) { (void)g; }
void hle_clear_system_event(void *g) { (void)g; }
unsigned dm_account_pushed_users(void) { return 0; }   // (as t_oe.c: no account sessions here)
void dm_host_shutdown(const char *why) { (void)why; _exit(42); }   // (as t_oe.c: oe::ExecuteProgram's exit; not reached here)
int dm_guest_as_contains(uintptr_t a) { (void)a; return 0; }   // hle_bigstack.c: no guest address space here, so the oe take-overs run on the calling host stack
void crash_install(void);
static int checks, fails;
#define CHECK(c, s) do { checks++; int ok = !!(c); fails += !ok; printf("%s %s\n", ok ? "✓" : "✗", s); } while (0)
static void wait_past(void) { usleep(2600000); }   // 2.6 s: past the 1 s threshold, the watchdog looks every 0.25 s
static pid_t child(int kind) {
    fflush(stdout); fflush(stderr); pid_t p = fork(); if (p) return p;
    setenv("DM_WATCH_STALL", "1", 1); crash_install();
    switch (kind) {
    case 0: wait_past(); break;                                                                      // no applet: a stall
    case 1: dm_applet_enter("test"); wait_past(); dm_applet_leave(); usleep(300000); break;          // the player takes 2.6 s in the applet
    case 2: dm_applet_enter("test"); crash_watch_hold(1); dm_applet_leave(); wait_past(); crash_watch_hold(0); break;   // the app is paused while the applet is open, and stays paused after it closes
    case 3: dm_applet_enter("test"); dm_applet_leave(); wait_past(); break;                          // an applet that closed lets go of the hold
    }
    _exit(0);
}
static int exit_code(pid_t p) { int st = 0; if (waitpid(p, &st, 0) != p) return -1; return WIFEXITED(st) ? WEXITSTATUS(st) : 1000 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0); }
int main(void) {
    pid_t p[4]; for (int k = 0; k < 4; k++) p[k] = child(k);   // in parallel: one 2.6 s wait for all four
    int e[4]; for (int k = 0; k < 4; k++) e[k] = exit_code(p[k]);
    CHECK(e[0] == 128 + SIGALRM, "no applet: the watchdog ends the stalled run");
    CHECK(e[1] == 0, "an open applet holds the watchdog while the player takes longer than the threshold, and the run goes on after it closes");
    CHECK(e[2] == 0, "a pause during the applet keeps the hold after the applet closes (the hold nests)");
    CHECK(e[3] == 128 + SIGALRM, "a closed applet lets go: a stall after it ends the run");
    printf("== watch hold %d checks, %d failed ==\n", checks, fails); return fails != 0;
}
