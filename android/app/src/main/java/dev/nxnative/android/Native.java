package dev.nxnative.android;

import android.view.Surface;

/**
 * libnxlaunch.so (src/main/cpp/nxlaunch.c), which forwards to the C interface of libnxhost.so (dm/host/android/input_android.h, dm/gfx/vk_android/vk_android.h).
 * Native.load selects one title and program for the life of this process. A program switch starts a new process.
 * Each call does nothing (false, -1) in a host without that entry point.
 */
final class Native {
    private static String loaded;

    private Native() {}

    private static native boolean selectProfile(String titleId, int program);
    static void load(String titleId) { load(titleId, 0); }
    static synchronized void load(String titleId, int program) {
        if (titleId.equals(loaded) && selectProfile(titleId, program)) return;
        if (loaded != null) throw new IllegalStateException("this process runs the host of " + loaded + ", not " + titleId);
        String why = Profile.missing(titleId, null);
        if (why != null) throw new IllegalStateException(why);
        try {
            java.io.File host = GamePacks.lib(titleId, "nxhost"), launch = GamePacks.lib(titleId, "nxlaunch");   // a game added later: its pack's pair (nxhost first: nxlaunch needs it by name)
            if (host != null && launch != null) { System.load(host.getAbsolutePath()); System.load(launch.getAbsolutePath()); }
            else { System.loadLibrary("nxhost"); System.loadLibrary("nxlaunch"); }
            if (!selectProfile(titleId, program)) throw new IllegalStateException("Unknown profile " + titleId + " program " + program);
        } catch (UnsatisfiedLinkError e) {
            throw new IllegalStateException("The host of " + titleId + " cannot be loaded: " + e.getMessage());
        }
        loaded = titleId;
    }

    /**
     * Starts nxhost_main(args) on a thread with an 8 MB stack after setting env (KEY=VALUE) and sending stdout / stderr to logPath. 0 = started; else startError's codes (nothing is
     * set for -4 to -6: every argument is read first). envLog: what the log says of env, one line each (AdvancedSettings.envEcho: values a shared log may show); the raw values
     * never reach the log
     */
    /** libnxearly.so (nxearly.c, loaded by NxApp, not a game's pair): chdir(path), 0 or its errno */
    static native int chdirEarly(String path);

    static native int start(String[] args, String[] env, String[] envLog, String logPath, String cwd);

    /** What a non-zero start() result means, for the start error (": ..." or "") */
    static String startError(int r) {
        switch (r) {
            case -1: return ": a start was already tried in this process";
            case -2: return ": the log file could not be opened";
            case -3: return ": the host thread could not be made";
            case -4: return ": an argument was missing (the pack folder, a null environment line)";
            case -5: return ": an argument could not be read";
            case -6: return ": out of memory while reading the arguments";
            default: return "";
        }
    }

    /** A launcher line in the host's log. */
    static native void note(String line);

    /** The game screen's surface for the host (nxhost_set_window), null when it goes. */
    static native void setSurface(Surface surface);

    /** Whether this host takes input events (nxhost_input_*). */
    static native boolean hasInput();

    /** A gamepad connected (player 0..7, -1 when every player is taken) or gone. */
    static native int deviceAdded(int device, String name, boolean labelled);

    static native void deviceRemoved(int device);

    /** Per-controller button map for a device (null or empty resets to DM_PAD_MAP). */
    static native void devicePadMap(int device, String spec);

    /** A gamepad / D-pad key; true when it is a pad button (the event is consumed). */
    static native boolean key(int device, int keyCode, boolean down);

    /** One joystick MotionEvent: the axes the device has (MotionEvent.AXIS_*) and their values. True when any is used. */
    static native boolean axes(int device, int[] axes, float[] values);

    /** One pointer: MotionEvent.getActionMasked(), the pointer ID, the position divided by the view's width and height. */
    static native void touch(int action, int pointer, float x, float y);

    /** The view's size in pixels and the game picture's rectangle in it, normalized. */
    static native void touchLayout(float viewW, float viewH, float picX, float picY, float picW, float picH);

    static native void touchControlsEnable(boolean on);

    /** The game's Touch input is Mouse (a profile with touch_mouse, TouchControls.touchInput): every touch in the picture drives the host's emulated mouse. At start and on each change */
    static native void touchMouse(boolean on);
    /** The game's Mouse settings (TouchControls.mouseKeep / mouseHold / mouseWindow): keep the pointer's position, tap and hold to drag, the drag and drop window in ms. At start and on each change */
    static native void touchMouseConfig(boolean keep, boolean hold, int windowMs);

    /** The on-screen controls' layout, six floats per control: kind (0 button, 1 stick, 2 D-pad), buttons (DM_BTN_* bits), stick (0 left, 1 right), x, y (normalized
     *  to the view), r (in units of the view's height). The number the host kept; -1 when this host has no such entry point (no controls are drawn). */
    static native int touchControlsSet(float[] controls);

    /** What each control holds now (DM_BTN_* bits) and the sticks (lx, ly, rx, ry; -1..1, y up). */
    static native void touchControlsState(long[] pressed, float[] stick);

    /** One sample of a gamepad's own accelerometer (m/s², Android's specific force) and gyroscope (rad/s), PadMotion: the player's six-axis sensor. False: the host takes none (DM_MOTION=0 / DM_PAD_MOTION=0, or no such entry point). */
    static native boolean padMotion(int device, float ax, float ay, float az, float gx, float gy, float gz);

    static native boolean motionStart();

    static native void motionStop();

    /** The in-game panel's Motion sensitivity, live (a factor: 1 = the real turn). */
    static native void motionSens(float factor);

    /** Display.getRotation(). */
    static native void motionRotation(int rotation);

    /** 0 onPause, 1 onStop, 2 onStart, 3 onResume, 4 pause (the game suspended while its screen shows), 5 continue (input_android.h). */
    static native void lifecycle(int event);

    /** Android GameManager game mode (GAME_MODE_*): queried on resume and passed to nxhost_game_mode. */
    static native void gameMode(int mode);

    /** Whether the host is paused (4 until 5; nxhost_paused): 1 or 0, -1 when this host has no such entry point. */
    static native int paused();
    /** Blocking Stop request. Returns 0 unlocked, 1 released, 2 timed out, or -1 without host support. */
    static native int requestExit(int timeoutMs);

    static native void audioInterrupt(boolean on);

    static native void audioRouteChanged();

    static native int amiiboState();
    static native int amiiboScan(byte[] tag);
    static native void amiiboRemove();
    /** App-wide output gain (0.0 muted .. 1.0 full; input_android.h nxhost_audio_volume). */
    static native void audioVolume(float gain);

    /** True after the renderer has presented a game image, even during a later load. Only older hosts use the log hint. */
    static native boolean hasPicture(boolean logHint);
    /** The overlay's frame rate (nxhost_fps): out[0] game frames a second, out[1] images presented a second, out[2] the game's frame time in ms, out[3] frame generation
     *  (0 off, 1 generating, 2 on and not generating, -1 unavailable), out[4] images per game frame, out[5] GPU ms a game frame (-1: none). False when stale (no present for 2.5 s) or not in this host. */
    static native boolean fps(float[] out);
    /** The display's rate (nxhost_display_rate): out[0] the frame rate the window asks for while frame generation runs (0: off), out[1] the swapchain's refresh in Hz.
     *  False: nothing to keep (frame generation off, DM_VK_FG_KEEP_RATE=0, or a host without it) */
    static native boolean displayRate(float[] out);
    /** The window's frame rate asked for again at the next present (nxhost_display_revote): a retry when the panel did not follow */
    static native void displayRevote();

    /** The overlay's block for the present to draw into the game's images (nxhost_overlay_set): slot 0 top left (the build tag), 1 top right (the frame rate and the other items);
     *  px a direct buffer with an ARGB_8888 bitmap's pixels (stride bytes a row), null to empty the slot. False: the present does not draw it, the launcher's views show it */
    static native boolean overlaySet(int slot, java.nio.ByteBuffer px, int w, int h, int stride);

    /** 1 = the present has drawn the overlay (the launcher's views hide), 0 = not yet, -1 = the present does not draw it (DM_VK_OVERLAY=0, a failure, or not in this host) */
    static native int overlayState();

    /** Frame generation's settings for the next frames (nxhost_framegen_set): on, images per game frame 2..4, target rate (0 = fixed), flow scale % (0 = auto). */
    static native void frameGenSet(boolean on, int multiplier, int targetRate, int flowPct);
    /** Frame generation's shader set (nxhost_framegen_quality): 0 performance, 1 quality (LSFG 3.1), 2 LSFG 4.0; the chain is made again at the next frame. */
    static native void frameGenQuality(int set);

    /** The frame generation engine while the game runs (nxhost_framegen_engine): true Native FG (the host's motion-vector engine), false LSFG; an env DM_FG_ENGINE wins */
    static native void frameGenEngine(boolean nativeFg);

    /** "<state> <reason>": state 0 off, 1 generating, 2 on and not generating, -1 unavailable, -2 not in this host. */
    static native String frameGenStatus();

    /** Where the letterboxed picture sits in the window's free space (nxhost_picture_place), never scaled: 0 = left / top, 0.5 = centred, 1 = right / bottom. */
    static native void picturePlace(float x, float y);

    /** The frame rate cap while the game runs: 0 = the game's own, else 15, 20, 30 or 60, the launcher's choices (Prefs.FPS_CAPS; nxhost_fps_cap_set) */
    static native void fpsCapSet(int fps);

    /** "<cap> <rates> <game fps>[ <limit held>]": the cap in effect, a bit per cap this game can hold (the host's bits: 15, 20, 30, 40, 45, 60), the game's frame rate now, and the rate
     *  the frame limit holds (0 = none; a game that steps in whole vsyncs holds 60, 30 or 20: 45 and 40 run at 30); "-1 0 0" without a cap in the host. rates 0: the game picks its own frame rate */
    static native String fpsCapStatus();

    /** The readiness check's Vulkan facts ("key=value" lines, nxhost_vk_readiness) on the driver env names (DM_VK_DRIVER / DM_VK_HOOKDIR; the other keys are not set);
     *  null when this host has no such entry point. Before start: the driver is opened once per process, and the host's replay gets the same one */
    static native String readiness(String[] env);

    /** Sends stdout / stderr to logPath (and logcat), without starting the host: for the selftest. 0 = done. */
    static native int openLog(String logPath);

    /** Whether this host has nxhost_vk_selftest. */
    static native boolean hasSelftest();

    /** nxhost_vk_selftest(window, frames): blocks for about frames / 60 s. 0 = passed, -1 = not in this host. */
    static native int selftest(Surface surface, int frames);
    /** The environment the selftest's Vulkan device is made under (KEY=VALUE: the picked GPU driver), set and logged before {@link #selftest} */
    static native void selftestEnv(String[] env);

    /** The player a gamepad drives (0..7), -1 when it has none (yet). */
    static native int devicePlayer(int device);

    /** The gamepad becomes player 1 (PadOrder); player 1's device moves to its old player. 0, or -1 (every player taken, or not in this host). */
    static native int deviceFirst(int device, String name);

    /** The controller applet's join screen (CtrlScreen): its state as UTF-8 text (nxhost_ctrl_state: "closed", or "open" and a line per player). */
    static native byte[] ctrlState();

    /** The join screen's own buttons: 0 cancel (Back), 1 OK, 2 the on-screen controls join as player 1 (nxhost_ctrl_button). */
    static native void ctrlButton(int what);

    /** Rumble (Rumble.java): the listener's onRumble(player, intensity, sharpness) gets every change of a player's vibration; set once, before start. False without rumble in this host. */
    static native boolean setRumbleListener(Object listener);

    /** Whether a player has a vibrator: the host sends that player's vibration only while it has one. */
    static native void rumbleRoute(int player, boolean on);

    /** Places the replay thread on the phone's fastest cores and the encoder and the game's threads off the small ones (nxlaunch.c); the number placed by this call, -1 when the phone reports no clocks */
    static native int pinThreads();
    /** The frame limit while the game runs (games whose speed follows the measured rate: Prefs.paced); 0 = none */
    static native void fpsLimitSet(int fps);
    /** Full game speed at low frame rates while the game runs (games whose profile has fps_decouple: Prefs.fullSpeed; hle_fpslock.c nxhost_fps_decouple_set) */
    static native void decoupleSet(boolean on);
    /** Hold 60 fps while the game runs (games whose profile has fps_steps: Prefs.steps; hle_fpslock.c nxhost_fps_hold60_set) */
    static native void hold60Set(boolean on);
    /** A cheat on or off while the game runs, by its key (Cheats.Entry.key: the name, "Name #2" for a duplicate's second entry), for a game started with its Cheats switch on
     *  (hle_cheats.c nxhost_cheat_set, which also rewrites the folder's &lt;build&gt;.enabled): 1 now in that state, 0 no plain cheat, -1 no such key, -2 not in this host */
    static native int cheatSet(String key, boolean on);
    /** Game resolution while the game runs, for a game with graphics_scale rows (Profile.resolutionLive): the graphics scale (0-2, -1 following the operation mode) and the operation mode
     *  (0 handheld, 1 console, -1 the profile's own); the host posts the console's change notifications and the game queries them again (hle_oe.c nxhost_graphics_mode_set). False when this host has no such call */
    static native boolean graphicsModeSet(int scale, int opmode);
    static native void displayChanged(int width, int height, int mode);
    /** Game resolution while the game runs with a graphics size too (DM_GRAPHICS_SIZE, a game whose size gate draws below its scales; 0x0 the game's own): the scale, mode and size
     *  set together, one round of notifications (hle_oe.c nxhost_graphics_set). False when this host has no such call */
    static native boolean graphicsStateSet(int scale, int opmode, int width, int height);
    /** Profile.resolutionLive's {scale, mode, width, height} while the game runs */
    static boolean graphicsSet(int[] m) { return graphicsStateSet(m[0], m[1], m[2], m[3]); }
    /** Resolution and Upscaling quality while the game runs, for a game with a render_cfg row (Profile.renderCfg): the output height (0 Original), the render scale in percent and the
     *  graphics quality (1 quality, 0 performance), -1 keeping one; the host writes them at the game's next notification 31, clamped to the render target pool the game started with
     *  (hle_render.c nxhost_render_set). False when this host has no such call */
    static native boolean renderSet(int outh, int pct, int quality);
    /** Donkey Kong Bananza's dynamic resolution range while it runs, % of the window (probe.c nxhost_drs_set); 100, 100 = off (the native size) */
    static native void drsSet(int minPct, int maxPct);
    /** Whether the running game has dispatched a neural upscaler network that the Upscaler can replace (vka_draw.c nxhost_ndsr_status): 1 yes, 0 not yet, -1 this host cannot say */
    static native int ndsrStatus();
    /** The skipped-work warning (vka_exec.c nxhost_skip_status): "<percent> <causes>" once the replay skipped a large share of the game's draws for causes of the GPU driver or for shaders missing from the pack, "" before or when it is off; SkipNotice reads it */
    static native String skipStatus();
    /** The compiling-shaders screen (vka_pso.c nxhost_pso_prepare_status): "<taken> <total> <seconds left or -1>" while the host's boot hold runs (DM_VK_PREPARE), "" otherwise or from a host without it; PrepareScreen reads it */
    static native String prepareStatus();
    /** Ends the boot hold: the game goes on and the rest of the pipelines are made beside it (vka_pso.c nxhost_pso_prepare_skip; nothing from a host without it) */
    static native void prepareSkip();
}
