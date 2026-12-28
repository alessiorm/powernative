// Host front end (Mac: front_mac.m; iOS: dm/ios separately implements the same-named interface).
#pragma once
#include <stdlib.h>
// Metal reads HUD switches when the first device is made. Called before host preload and again after the launcher applies its settings; explicit environment values win.
static inline void front_hud_env(void) {
    const char *e = getenv("DM_METAL_HUD");
    if (!e || !atoi(e)) return;
    setenv("MTL_HUD_ENABLED", "1", 0);
    // Spatial scaling has no temporal exposure: showing that HUD metric makes the MetalFX rows flicker.
    setenv("MTL_HUD_HIDE_METALFX_METRICS", "1", 0);
}
// Run the guest: with a window the guest runs on its own thread and the main thread belongs to the system UI; without a window it runs directly on the current thread.
void front_run(void (*guest)(void));
// The CAMetalLayer the graphics backend presents frames to (NULL when there is no window)
void *front_metal_layer(void);
// The highest refresh rate of the window's screen in Hz, 0 = not known (Mac front_mac.m; none on iOS, whose screens run at multiples of 60 Hz). Any thread
int front_screen_max_fps(void);
// The pixel size of the display the game is shown on: on the Mac the window's screen in its current mode (the main display before the window is up) (a scaled Retina mode's pixels), an iPhone's or iPad's screen (nativeBounds).
// Returns 0 and leaves w, h alone when not known (no front end: graphics unit tests). Any thread
int front_display_pixels(int *w, int *h);
// Whether the window's current screen mode supports variable refresh (Mac front_mac.m; none on iOS). Any thread
int front_screen_variable_refresh(void);
// The frame rate the display link paces the game at (60, 30, 120; nvn_mtl.m link_sync): in fullscreen, a screen whose refresh rate is not a multiple of it is switched, while the game runs,
// to a mode of the same size whose rate is, and back when the window leaves fullscreen or that screen (front_mac.m; none on iOS). Called from the present thread
void front_screen_match(int fps);
// The shape of the picture the game presents (nvn_mtl.m present_now, present_shape: the layer's, not the crop's, w x h), called when its width / height changes: the front end
// lays the picture out in that shape instead of 16:9, so a profile with screen_aspect under DM_SCREEN_ASPECT (1920x1344) fills a 1.43:1 screen and touches map onto the picture
// as drawn. Before the first call the picture is 16:9. Called from the present thread; the front end switches to its main thread and does not block
void front_picture_shape(int w, int h);
// Progress screen of the first-start prepare step (nvn_mtl.m warm_prepare: "Preparing shaders" while the pipelines of the prewarm lists are built before the game's first frame):
// title and done of total shown over the game's view (a dark screen, the title, a bar and a count), updated on each call; title NULL hides it. Any thread; the front end switches to its main
// thread and does not block. Nothing is shown without a window
void front_progress(const char *title, long done, long total);
// An app that hosts the game view and has a look of its own (a launcher holding several games) can draw that progress itself: set before the game starts, with a window the hook gets each
// front_progress call's values on the front end's main thread (title NULL when the step ends; the title is valid during the call) and the front end shows no screen of its own.
// NULL (the default): the front end's screen above
extern void (*front_progress_hook)(const char *title, long done, long total);
#include <stdint.h>
#include <stddef.h>
// Text input box (for the software keyboard swkbd): the main thread shows a native input box and the calling thread blocks until the user confirms / cancels.
// All text is UTF-8; max_chars is the maximum character count (0 = unlimited, only a hint for the front end; truncation is done uniformly by the caller hle_swkbd.c in UTF-16 units).
// Confirm returns 1 and writes the result into out (including the terminating 0); cancel returns 0;
// with no window (front_metal_layer() == NULL) nothing is shown and -1 is returned.
int front_text_input(const char *title, const char *sub, const char *guide, const char *initial, int max_chars, char *out, int out_cap);
// Controller applet prompt (hle_hid.c ctrl_support, ctrl_prompt.h; GitHub issue #1640): the game wants min to max players (max <= 0: no maximum) and sees fewer. The main thread shows a
// prompt over the game while controllers join and the calling thread blocks until it closes. 1: done (A or Return with the minimum in, the maximum in, or nobody left to join);
// 0: closed (B, Escape); -1 with no window: nothing shown, the caller answers as the player closing it
int front_ctrl_support(int min, int max);

// User selector (nn::account::ShowUserSelector, hle_account.c): the front end shows the n users' names (UTF-8), offered[i] = whether user i may be picked (the game leaves
// some out), def = the preselected user; the calling thread blocks until one is picked. The picked index, -1 for a cancel, -2 when the front end has no picker (the host
// then takes the preselected user). Android: the launcher's picker (front_android.c); elsewhere a weak default returns -2
int front_user_select(const char *const *names, const int *offered, int n, int def);
// Controller applet (nn::hid::ShowControllerSupport, hle_hid.c): the front end shows the join screen for the game's argument (pad_join.h: ctrl_arg) and the calling thread
// blocks until it ends; the joined controllers are then the game's players (dm_pad_players). 1 OK with *count players, 0 canceled, -2 when the front end has no join screen
// (the host then answers at once with the controllers already connected). Android: the launcher's screen (front_android.c); elsewhere a weak default returns -2
int front_controller_support(const void *arg, int *count);   // arg: a const ctrl_arg *

// Early start of host loading (main.c): reading the NSO / relocation / forced takeover / prefetch start are moved to a background thread, in parallel with the front end (UIKit launch chain, Metal view);
// the dm_main / main called afterwards waits for it to finish. For call timing and preconditions see the comments in main.c (set DM_ROMFS and the other environment variables and the cwd first; arguments identical item by item to those of the later main).
void dm_host_preload_start(int argc, char **argv);
// iOS: names the loaded image that carries the game's embedded module sections (loader.c map_image, nro_pieces), for an app that links them into a framework it dlopens from its signed bundle.
// Set it before dm_host_preload_start, once: the loader reads it on the preload thread and at every later NRO load. Not set, they are read from the executable
void dm_set_game_image_header(const void *mh);

// Touchscreen (implemented by the host's hle_touch.c; called by the iOS / Mac front end): whenever the set of touch points changes (down / move / up / cancel) the whole set is pushed once; n = 0 = all lifted.
// id = finger slot number 0–15 (the lowest free slot on down, unchanged until up; used directly as finger_id); x / y = normalized coordinates [0,1) on the output frame, origin at top left.
// The host converts to the panel coordinates the game reads, 1280x720 (x·1280, y·720), and latches short taps (a down and up between two reads is reported at least once). May be called from any thread.
typedef struct { uint32_t id; float x, y; } dm_touch;
void dm_touch_set(const dm_touch *t, int n);
void dm_touch_script(const dm_touch *t, int n);   // scripted touches (DM_KEYS, DM_CTL; hle_hid.c): as dm_touch_set, but never recorded by DM_REC
// The touch screen as a mouse (DM_TOUCH_MOUSE=1; hle_hid.c, hle_nmouse.h): dm_mouse_active says whether the game reads the emulated mouse (the switch is on and the game has
// set up its pointer); while it does, the front end sends its fingers, as for dm_touch_set (normalized to the picture), to dm_mouse_set instead, every touch in the picture,
// the on-screen controls' too. May be called from any thread
int dm_mouse_active(void);
void dm_mouse_set(const dm_touch *t, int n);
// The front end's touch was cancelled (the system took the gesture, Android's ACTION_CANCEL), before it sends no fingers to dm_mouse_set: the touch ends with no click of any
// kind (hle_nmouse.h nm_cancel); a held button is let go. Any thread
void dm_mouse_cancel(void);
// The launcher's Touch input setting (Mouse = 1) for a profile that offers it (game.tsv touch_mouse): at start and on each change; the mouse is on while it is Mouse or
// DM_TOUCH_MOUSE=1, once the game has set up its pointer. May be called from any thread, before the game starts too
void dm_mouse_mode(int mouse);
// The launcher's Mouse settings for that mouse (hle_nmouse.h nm_cfg): keep = Mouse position "Keep last position" (else Snap to touch), hold = Drag and drop action "Tap and
// hold" (else Double tap then drag), window_ms = Drag and drop window (100..500, by 50). Defaults 0, 0, 150. At start and on each change, any thread, before the game starts too
void dm_mouse_config(int keep, int hold, int window_ms);

// Save not written (called by the host's hle_fs.c; the iOS front end provides a strong implementation of the same name that shows the native prompt "Not enough storage. Progress was not saved"; the default weak implementation only logs).
// Timing: when a save write fails (disk full etc.) within one of the game's save transactions (between two Commits), so that this Commit is refused and the previously committed save is unchanged, it is called once per refused transaction;
// the next transaction that succeeds commits as usual, and the front end need not do any recovery. err = the first failing errno (ENOSPC = 28 means out of space). Called on the game thread; the front end switches to the main thread itself and must not block
void front_save_failed(int err);

// GPU lost (called by the graphics backend's nvn_mtl.m gpu_lost_check, once): the first command buffer came back MTL4CommandQueueErrorAccessRevoked, so macOS runs none of the process's GPU work
// any more and nothing is drawn again. By then presents have stopped and the game's waits for the GPU are released, so the game runs on with nothing on screen until the front end ends it.
// The Mac front end leaves full screen, says why in an alert and quits with exit status 70; without a window it ends the run as the default weak implementation (nvn_mtl.m) does, which the iOS
// front end keeps: a FATAL line and an abort. Called on Metal's feedback queue; the front end switches to the main thread itself and must not block
void front_gpu_lost(void);

// Offline HTML pages (the web applet's offline pages; hle_web.c): a web view over the game picture (web_apple.m, Mac and iPhone). Called from guest threads; the front end works on its main
// thread. front_web_open: dir = the folder the document path is relative to (an HtmlDocument's html-document), path = the document path with its query, callback = the URL prefix whose
// loading ends the page (exit reason 3, the URL as the last URL), hidden = loaded without being shown until front_web_show. 0 = opened; -1 = no web view (no window): the caller's
// stand-in answers. front_web_send hands the page a content message (its nx "message" event); front_web_close removes the page. The defaults (hle_web.c, weak) have no web view
typedef struct { uint32_t repeat_delay, repeat_pulse; } dm_web_opts;   // key repeat in frames (the argument's SetKeyRepeatFrame); 0 = the browser's default
int front_web_open(const char *dir, const char *path, const char *callback, int hidden, const dm_web_opts *opts);
void front_web_show(void);
void front_web_send(const char *msg, size_t n);
void front_web_close(void);
void front_web_shot(const char *path);
// The front end's reports (any thread): a content message from the page (nx.sendMessage); the page ended (exit reason 0 end, 1 back, 3 callback URL; url NULL = none); it could not be loaded
void dm_web_message(const char *msg, size_t n);
void dm_web_ended(uint32_t reason, const char *url);
void dm_web_failed(const char *why);

// A program hands over to another (oe::ExecuteProgram, RequestToRelaunchApplication; hle_oe.c): called on the guest thread after the program's index and parameters are written to DM_EXEC_OUT and
// before the graceful exit; index = the program that starts, name = its profile's name (NULL: not known). dm_oe_handoff gives the program the next one names as its previous (-1 for a
// relaunch) and the host's note (NULL, or why this program could not run: the front end tells the player). The Android launcher starts the game's screen again with that program
// (dm/host/plat/front_android.c, nxhost_program_callback); the iPhone's names it on screen and schedules a notification that opens the app again. It returns when the front end has
// what it needs. The default (hle_oe.c, weak) returns at once
void front_program_handoff(int index, const char *name);
void dm_oe_handoff(int *prev, const char **note);
