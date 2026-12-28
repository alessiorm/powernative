package dev.nxnative.android;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.GameManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.res.Configuration;
import android.graphics.Color;
import android.graphics.Typeface;
import android.hardware.display.DisplayManager;
import android.hardware.input.InputManager;
import android.media.AudioAttributes;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.system.ErrnoException;
import android.system.Os;
import android.view.Display;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.Date;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * Runs one game in this process (":game"): sets up its folders and environment, starts nxhost_main, and shows a SurfaceView (handed to the host's Vulkan replay with
 * nxhost_set_window) with the newest log lines and the on-screen controls (TouchControls) over it. Gamepad keys and axes, touches, the Activity lifecycle, audio focus and audio route changes go to the host through
 * Native (libnxlaunch.so → libnxhost.so's C interface); all of it reaches the host instance of this process. Leaving ends the process: the host starts once per process.
 */
public final class GameActivity extends Activity implements SurfaceHolder.Callback, InputManager.InputDeviceListener {
    private static final int KEEP_LOGS = 10;

    private TextView overlay;
    private TextView tag, fps;   // the build tag (top left) and the frame rate with the other items (top right, Overlay) as views over the game, shown only while the host's present does not draw them (fpsTick)
    private Overlay stats;
    private Overlay.Block tagBlock, fpsBlock;   // the build tag and the items as pixels for the host's present (fpsTick)
    private String fpsShown;   // the text the top-right view has (Overlay.key): set again only when it changes
    private static Boolean overlayEnv;   // DM_OVERLAY in env.txt: overrides the setting for this run (static: a screen created again keeps it)
    private static int secondScreenMode;   // DM_SECOND_SCREEN (Settings > While playing > Second screen)
    private SecondScreenActivity.Watch screenWatch;

    private void updateSecondScreen() {
        if (secondScreenMode == SecondScreenPolicy.OFF || !onScreen) return;
        if (secondScreenMode == SecondScreenPolicy.AUTO && !SecondScreenActivity.held()) {
            if (resumedNow && screenWatch == null) screenWatch = SecondScreenActivity.watch(this, ui);
            return;
        }
        SecondScreenActivity.open(this, secondScreenMode);
    }

    private TouchControls controls;
    private SidePanel panel;
    private View handle;   // the panel's strip along the right edge (clean mode hides it too; Back still opens the menu, and the panel from it)
    private final HashSet<Integer> pads = new HashSet<>();   // the gamepads with a player: the on-screen controls hide while there is one
    private PadOrder order;   // which gamepad gets a player, and which is player 1 (hostSetup)
    // The in-game panel with a controller (PadPanel): the open / close combination; the pad keys the host holds down (released when the panel opens: releaseGameInput),
    // and the keys the panel took a press of (their release is the panel's too, also after it closed)
    private PadPanel.Combo combo = new PadPanel.Combo(PadPanel.OPEN_BOTH);
    private final HashMap<Integer, HashSet<Integer>> gameKeys = new HashMap<>();
    private final HashSet<Integer> panelKeys = new HashSet<>();
    private final Runnable comboHeld = () -> { if (panel != null && combo.fire(android.os.SystemClock.uptimeMillis())) panel.padToggle(); };
    private File log;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private DisplayManager motionDisplays;
    private int motionRotation = -1;
    private final DisplayManager.DisplayListener motionDisplayListener = new DisplayManager.DisplayListener() {
        @Override public void onDisplayChanged(int id) {
            syncDisplay();
            Display display = getDisplay();
            if (motionDisplays != null && display != null && display.getDisplayId() == id) syncMotionRotation(display);
        }
        @Override public void onDisplayAdded(int id) { syncDisplay(); }
        @Override public void onDisplayRemoved(int id) { syncDisplay(); }
    };
    private PadMotion padMotion;   // a gamepad's own gyroscope and accelerometer as its player's six-axis sensor (PadMotion), the phone's own sensors stay the host's
    private volatile Rumble rumble;   // the game's vibration on the controller's or the phone's vibrator
    private boolean input, started, loaded;
    private boolean clean;   // the saved clean picture: stats, log, tag, controls and the panel strip hidden together
    private InputManager inputManager;
    private AudioManager audio;
    private AudioFocusRequest focus;
    private final AudioFocus focusState = new AudioFocus();
    /** The focus listener (AudioFocus): a loss for good while the game is on screen leaves the sound on, and the log says so once per loss */
    private void focusChanged(int f) {
        boolean intr = focusState.changed(f, !stopped);
        if (f == AudioManager.AUDIOFOCUS_LOSS && !intr) Native.note("audio focus lost for good with the game on screen: its sound goes on");
        Native.audioInterrupt(intr);
    }
    private boolean requestFocus() { boolean g = audio.requestAudioFocus(focus) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED; focusState.requested(g); return g; }
    private volatile AudioDeviceCallback route;
    private boolean routeReady;

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        fitOrientation();
        // The game stays behind the lock screen: shown over it, after the lid closed it was drawn over the lock screen, which then had no way to the PIN prompt
        // (found in Peanuts Native). Only a start that asks for it (--ez show_when_locked true, which MainActivity passes on) shows over it, for test runs on a phone that locks
        boolean onLock = getIntent().getBooleanExtra("show_when_locked", false);
        setShowWhenLocked(onLock);
        setTurnScreenOn(onLock);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        // A screen created for another game in a process whose host runs one (RunGuard): it shows the running game, with the same "stop it first" as onNewIntent,
        // never Native.load of the other title or attach() to a host that is not the one asked for
        Intent otherAsked = null;
        if (RunGuard.otherRunning(hostRunning, runIntent != null ? runIntent.getStringExtra("title_id") : null, getIntent().getStringExtra("title_id"))) {
            otherAsked = getIntent();
            setIntent(runIntent);
        }
        // Select the profile before any native calls, including display and driver setup.
        String id = String.valueOf(getIntent().getStringExtra("title_id"));
        // The run's exit record and the uncaught-exception handler (ExitWatch): first, so even a failure below reaches the launcher's notice. A new record only for a new run
        ExitWatch.game(this, id, getIntent().getStringExtra("name"), saved == null && !hostRunning);
        pausePrepareIfRunning();
        try {
            Native.load(id, getIntent().getIntExtra("program", 0));
            loaded = true;
        } catch (IllegalStateException e) {
            setContentView(new FrameLayout(this));
            fail(e.getMessage());
            return;
        }
        if (!hostRunning) pvrIni(id);   // before the first frame: HWUI's Vulkan instance may be the process's first
        FrameLayout root = new FrameLayout(this);
        rootView = root;
        SurfaceView surface = new SurfaceView(this);
        surface.getHolder().addCallback(this);
        root.addView(surface);
        // The log's last lines (tail()): bottom left, one block only as high as its text, so it stays clear of the build tag in the corner above
        overlay = overlayText(Gravity.BOTTOM | Gravity.START, 1f);
        root.addView(overlay, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.START));
        // The on-screen controls take every touch and pass it to the host, which tells controls from touchscreen fingers
        controls = new TouchControls(this, Native.hasInput());
        root.addView(controls, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        // The build tag: an overlay item, on by default (fpsTick follows the switches); bold, flush in the top-left corner
        tag = overlayText(Gravity.TOP | Gravity.START, 1f);
        tag.setText(Prefs.buildTag(this));
        tag.setTypeface(Typeface.DEFAULT_BOLD);
        tag.setVisibility(overlayOn() && Prefs.overlayItem(this, "tag", titleId()) ? View.VISIBLE : View.GONE);
        root.addView(tag, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.START));
        // The log block may grow at most up to the tag's bottom edge (its top margin), so a long log never runs under the tag
        tag.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> {
            FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) overlay.getLayoutParams();
            int top = b + ((FrameLayout.LayoutParams) tag.getLayoutParams()).topMargin;
            if (lp.topMargin != top) { lp.topMargin = top; overlay.post(overlay::requestLayout); }
        });
        fps = hudText();
        // PowerVR build: away from the rounded top-right corner of the Pixel 10 Pro XL (the text was clipped there and hard to read)
        FrameLayout.LayoutParams fpsLp = new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.END);
        float fdp = getResources().getDisplayMetrics().density;
        fpsLp.topMargin = Math.round(22 * fdp); fpsLp.setMarginEnd(Math.round(26 * fdp));
        root.addView(fps, fpsLp);
        // The same two blocks for the host's present, which draws them into the game's images (Overlay.Block): the views show only when it does not
        TextView tagPic = overlayText(Gravity.TOP | Gravity.START, 1f);
        tagPic.setTypeface(Typeface.DEFAULT_BOLD);
        tagBlock = new Overlay.Block(0, tagPic);
        fpsBlock = new Overlay.Block(1, hudText());
        stats = new Overlay(this);
        panel = new SidePanel(this, new SidePanel.Rows() {
            @Override public void controls(LinearLayout box) { controls.controlRows(GameActivity.this, box); }
            @Override public void position(LinearLayout box) { controls.positionRows(GameActivity.this, box); }
        });
        root.addView(panel, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        controls.openSettings = panel::open;
        combo = new PadPanel.Combo(Prefs.panelPad(this, id));   // Settings › Controller: in-game panel
        panelMap = Prefs.padMap(this, id);
        panelSwapAB = Prefs.xboxButtons(this, id) == 2;
        panel.onOpen = this::releaseGameInput;
        // The layout editor needs the whole screen: the panel closes, and Paused (over the controls: its first tap would continue the game) hides while it is open;
        // the game stays paused
        controls.onEditStart = () -> { panel.close(); pausedView.setVisibility(View.GONE); };
        controls.onEditEnd = () -> { if (paused) pausedView.setVisibility(View.VISIBLE); };
        // The panel's handle: an invisible strip along the right edge, from a sixth to a half of the way down (over the HUD rather than the controls), that opens the panel
        // on a swipe in from the edge (a tap goes nowhere: a stray touch near the edge does not open it). Under gesture navigation the system's own Back swipe from that
        // edge wins and opens the in-game menu instead (onBackPressed, SidePanel.openMenu), as Back does. The one-time hint (panelHint) says so; TalkBack reads it as a button
        float dp = getResources().getDisplayMetrics().density;
        handle = new View(this);
        float[] downX = {-1};
        handle.setOnTouchListener((v, e) -> {
            int a = e.getActionMasked();
            if (a == MotionEvent.ACTION_DOWN) downX[0] = e.getRawX();
            else if (a == MotionEvent.ACTION_MOVE && downX[0] >= 0 && downX[0] - e.getRawX() > 24 * dp) { downX[0] = -1; panel.open(); }
            else if (a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_CANCEL) downX[0] = -1;
            return true;
        });
        handle.setContentDescription(Tx.s(R.string.game_open_the_in_game_panel));
        handle.setOnClickListener(v -> panel.open());   // TalkBack's double tap
        root.addView(handle, root.indexOfChild(panel), new FrameLayout.LayoutParams(Math.round(20 * dp), Math.round(140 * dp), Gravity.END | Gravity.TOP));
        // Auto with a gamepad connected, or Off: the handle goes with the controls (Back or a gamepad's Home button opens the menu, and the panel from it)
        controls.onSwitch = v -> updateHandle(v);
        controls.setMode(TouchControls.mode(this, id));
        if (TouchControls.touchMouseGame(id)) { controls.sendMouseSettings(); controls.setTouchInput(TouchControls.touchInput(this, id)); }   // Touch input (game.tsv touch_mouse): its Mouse settings first, then Mouse hides the controls and turns the host's mouse on
        root.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> handle.setTranslationY((b - t) * 0.3f - 70 * dp));
        // Paused (pause(): the in-game panel's Pause, or the screen coming back with pause-on-return on): the game is suspended until a tap, or A / Start on a gamepad.
        // Under the panel and its handle, so Stop stays reachable
        pausedView = pausedScreen();
        pausedView.setVisibility(View.GONE);
        root.addView(pausedView, root.indexOfChild(handle), new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        panelHint(root);
        root.setOnApplyWindowInsetsListener((v, in) -> { insetOverlay(in); return in; });   // again whenever the insets change (a turn, a fold)
        setContentView(root);
        clean(Prefs.clean(this));   // the saved clean picture applies to the controls and the panel strip too, not only to the overlay/log settings
        immersive();
        TextInput.screen(this);
        CtrlScreen.screen(this);   // the controller applet's join screen shows on this screen (again, when the game was waiting on it as the screen was recreated)
        UserPicker.screen(this);   // the user selector shows on this screen, as the input box   // the keyboard applet's input box shows on this screen (again, when the game was waiting on it as the screen was recreated)
        // The host starts once per process. A screen created again while it runs (Android recreated the activity: "Don't keep activities", a font or language
        // change while in the background) takes its window over; a screen restored into a new process (Android ended the old one while it was in the background)
        // has no game to show: the game was stopped, and the user starts it again
        if (hostRunning) { attach(); if (otherAsked != null) otherRunning(otherAsked); }
        else if (saved == null) start();
        else {
            String why = ExitWatch.restoredCause(this);   // what Android said about the end, told here once (the launcher does not tell it again)
            fail(Tx.s(R.string.err_stopped_in_background) + (why != null ? " " + why : "") + " " + Tx.s(R.string.err_unsaved_progress_lost));
        }
    }

    /** The overlay's text (build tag, stats, log lines): all one small size, 8 sp (at 11-12 sp they covered the touch buttons games put in the corners), white with a
     *  shadow on a faint dark pill with tight padding, so it reads over any scene; touches pass through to the controls */
    static final int OVERLAY_SP = 8;
    private TextView overlayText(int gravity, float alpha) {
        TextView t = new TextView(this);
        float dp = getResources().getDisplayMetrics().density;
        t.setTextColor(Color.WHITE);
        t.setShadowLayer(2, 0, 0, Color.BLACK);
        t.setTextSize(OVERLAY_SP);
        t.setGravity(gravity);
        t.setAlpha(alpha);
        t.setPadding(Math.round(3 * dp), Math.round(1 * dp), Math.round(3 * dp), Math.round(1 * dp));
        android.graphics.drawable.GradientDrawable bg = new android.graphics.drawable.GradientDrawable();
        bg.setColor(0x80000000);
        bg.setCornerRadius(3 * dp);
        t.setBackground(bg);
        t.setClickable(false);
        t.setFocusable(false);
        return t;
    }

    /** The top-right block (Overlay.tick's table) as MangoHud draws it: 10 sp in a fixed-width face so the values stay in their columns, left aligned, white on a
     *  darker rounded panel with room round the text, fully opaque text. Larger than the 8 sp of the other overlay text, which was hard to read over a bright scene */
    static final int HUD_SP = 10;
    private TextView hudText() {
        TextView t = overlayText(Gravity.TOP | Gravity.START, 1f);
        float dp = getResources().getDisplayMetrics().density;
        t.setTypeface(Typeface.MONOSPACE);
        t.setTextSize(HUD_SP);
        t.setLineSpacing(1 * dp, 1f);
        t.setShadowLayer(1.5f, 0, 0, Color.BLACK);
        t.setPadding(Math.round(6 * dp), Math.round(4 * dp), Math.round(6 * dp), Math.round(4 * dp));
        android.graphics.drawable.GradientDrawable bg = new android.graphics.drawable.GradientDrawable();
        bg.setColor(0xB0101418);
        bg.setCornerRadius(6 * dp);
        t.setBackground(bg);
        return t;
    }

    /**
     * The overlay stays clear of the window's rounded corners and the display cutout (issue #105: the window is edge to edge, so a corner cut the top-right items in half).
     * From the window's insets, per corner, whatever the display: RoundedCorner's radius (null where the window does not reach a corner), and the cutout's safe insets
     * (OverlayInset). The views get it as margins, the blocks the host draws as transparent margin in their bitmaps (Overlay.Block.inset)
     */
    private void insetOverlay(android.view.WindowInsets in) {
        android.view.RoundedCorner tl = in.getRoundedCorner(android.view.RoundedCorner.POSITION_TOP_LEFT), tr = in.getRoundedCorner(android.view.RoundedCorner.POSITION_TOP_RIGHT),
                bl = in.getRoundedCorner(android.view.RoundedCorner.POSITION_BOTTOM_LEFT);
        android.view.DisplayCutout cut = in.getDisplayCutout();
        int cl = cut == null ? 0 : cut.getSafeInsetLeft(), ct = cut == null ? 0 : cut.getSafeInsetTop(), cr = cut == null ? 0 : cut.getSafeInsetRight();
        int[] a = OverlayInset.topLeft(tl == null ? 0 : tl.getRadius(), cl, ct), b = OverlayInset.topRight(tr == null ? 0 : tr.getRadius(), cr, ct);
        tagBlock.inset(a[0], a[1], 0);
        fpsBlock.inset(0, b[1], b[0]);
        margins(tag, a[0], a[1], 0);
        margins(fps, 0, b[1], b[0]);
        int[] c = OverlayInset.topLeft(bl == null ? 0 : bl.getRadius(), cl, 0);   // the log block, bottom left: sideways by the corner, up by the same as a top one down
        FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) overlay.getLayoutParams();
        if (lp.leftMargin != c[0] || lp.bottomMargin != c[1]) { lp.leftMargin = c[0]; lp.bottomMargin = c[1]; overlay.requestLayout(); }
    }
    private static void margins(View v, int l, int t, int r) {
        FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) v.getLayoutParams();
        if (lp.leftMargin == l && lp.topMargin == t && lp.rightMargin == r) return;
        lp.leftMargin = l; lp.topMargin = t; lp.rightMargin = r;
        v.requestLayout();
    }

    private boolean overlayOn() { return !clean && (overlayEnv != null ? overlayEnv : Prefs.overlay(this, titleId())); }

    private boolean logOverlayVisible() {
        return !clean && (!drawing || failed || TouchControls.showLog(this, titleId()));
    }

    /** The overlay shows the log's tail (Show startup log, the touch controls' log switch, or a failure); otherwise the start screen (startShow) shows until the first frame */
    private boolean fullLog() { return failed || Prefs.startupLog(this) || TouchControls.showLog(this, titleId()); }
    /** The game's name for the start screen */
    private String bootName = "";

    /** The panel's one-tap clean picture: stats, tag, log, touch controls and the panel arrow, saved as one flag. The overlay and log settings are left
     *  alone (the host's present stops drawing because overlayOn() is false); Back / Home still opens the menu and the panel from it, where the same button restores them. */
    void clean(boolean hidden) {
        clean = hidden;
        Prefs.clean(this, hidden);
        if (fps != null) fps.setVisibility(hidden || !overlayOn() ? View.GONE : View.VISIBLE);
        if (tag != null) tag.setVisibility(hidden || !overlayOn() || !Prefs.overlayItem(this, "tag", titleId()) ? View.GONE : View.VISIBLE);
        if (overlay != null) overlay.setVisibility(logOverlayVisible() ? View.VISIBLE : View.GONE);
        if (controls != null) controls.setClean(hidden);
        updateHandle(controls == null || controls.normalVisible());
    }

    /** The panel arrow follows the clean picture and the controls' own rule (Auto with a gamepad, On, Off). */
    private void updateHandle(boolean controlsVisible) {
        if (handle != null) handle.setVisibility(!clean && controlsVisible ? View.VISIBLE : View.GONE);
    }

    /** Thread placement (Native.pinThreads): every 5 s, for threads the game and the replay start later; stops when the phone reports no clocks */
    private final Runnable pinRun = this::pinTick;
    private void pinTick() {
        if (Native.pinThreads() < 0) return;
        ui.postDelayed(pinRun, 5000);
    }
    /** At the start and when a recreated screen attaches to the running game (attach: the old screen's loops were stopped); one loop, never two */
    private void pinStart() {
        ui.removeCallbacks(pinRun);
        if (Prefs.pinThreads(this, titleId())) ui.postDelayed(pinRun, 2000);
    }

    /**
     * The skipped-work notice (SkipNotice): every 5 s from 30 s after the start, ask the host whether the replay skipped a large share of the game's draws for causes of the
     * GPU driver or for shaders missing from the pack (Native.skipStatus, DM_VK_SKIP_WARN); the host says so once, after the first loading seconds, and the notice shows once per run: small, at the bottom,
     * a tap dismisses it, it fades after 20 s. Stops after showing, or when this host cannot say (no such entry point: an empty answer every time is still polled, cheaply)
     */
    private static boolean skipShown;
    /** The last DM_VK_DRIVER= line of the run's environment (null: none, the system driver): which driver runs, for the notice's log line */
    private static String runDriverLine;
    private FrameLayout rootView;
    private final Runnable skipRun = this::skipTick;
    private void skipTick() {
        if (skipShown || rootView == null) return;
        if (!stopped && !paused) {
            int pct = SkipNotice.percent(Native.skipStatus());
            if (pct > 0) { skipShown = true; skipShow(pct); return; }
        }
        ui.postDelayed(skipRun, 5000);
    }
    private void skipStart() {
        ui.removeCallbacks(skipRun);
        if (!skipShown) ui.postDelayed(skipRun, 30000);
    }

    /**
     * The compiling-shaders screen (PrepareScreen): the host holds the game at its first pipeline while it makes the pipelines of earlier runs and of the game's profile
     * (vka_pso.c, DM_VK_PREPARE), and answers Native.prepareStatus() while that hold runs past a second. Polled every 300 ms through startup (at least 3 minutes) until it shows,
     * then until the hold ends; the start screen says it (the game draws nothing meanwhile): a bar, the count, the time left, and Skip, which ends the hold. Once per run
     */
    private static boolean prepareDone;
    private StartScreen startView;   // from Play to the first picture, the hold included
    private TextView logSkip;   // the startup log replaces the cover screen, but the hold still needs Skip
    private static long prepareT0;   // (the run's: a recreated screen keeps counting from the start)
    private final Runnable prepareRun = this::prepareTick;
    private void prepareTick() {
        if (prepareDone || rootView == null) return;
        if (failed) { prepareGone(); return; }
        int[] st = PrepareScreen.parse(Native.prepareStatus());
        if (st != null) {
            if (startView == null && logSkip == null) startShow();
            if (!prepareSeen && startView != null) Native.note("compiling shaders: the screen shown (" + Native.prepareStatus() + ")");
            prepareSeen = true;
            if (startView != null) startView.shaders(st);
            else {
                if (logSkip == null) {
                    logSkip = StartScreen.skipButton(this, 0xFF353439, this::skipPreparation);
                    FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT,
                            FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
                    lp.topMargin = Ui.dp(this, 12);
                    rootView.addView(logSkip, panel != null ? rootView.indexOfChild(panel) : rootView.getChildCount(), lp);
                    if (!logSkip.isInTouchMode()) logSkip.requestFocus();
                }
                logSkip.setText(st[0] + " / " + st[1] + "  ·  " + Tx.s(R.string.start_skip));
            }
        } else if (prepareSeen) { prepareGone(); return; }
        else if (drawing && android.os.SystemClock.elapsedRealtime() - prepareT0 > 180000) { prepareDone = true; return; }   // no hold came: nothing to make, or a host without it
        ui.postDelayed(prepareRun, 300);
    }
    private void prepareStart() {
        ui.removeCallbacks(prepareRun);
        if (prepareDone) return;
        if (prepareT0 == 0) prepareT0 = android.os.SystemClock.elapsedRealtime();
        ui.post(prepareRun);
    }
    private boolean prepareSeen;
    private void skipPreparation() {
        if (prepareDone) return;
        Native.note("compiling shaders: skipped by the player");
        Native.prepareSkip();
        prepareGone();
    }
    private void prepareGone() {
        prepareDone = true;
        ui.removeCallbacks(prepareRun);
        if (logSkip != null) {
            rootView.removeView(logSkip);
            logSkip = null;
        }
        if (startView == null) return;
        if (failed || drawing) startGone(); else startView.loading();
    }

    /**
     * The start screen over the game's window (StartScreen): from the start until the game's first picture, a failure, or a minute and a half at the latest, so that it never
     * hides a game whose first picture was missed. It takes no touch while the game loads. A screen that attaches to a running game has none, unless the hold still runs
     */
    private void startShow() {
        if (startView != null || rootView == null || fullLog()) return;
        startView = new StartScreen(this, bootName, StartScreen.gameOf(getIntent()), this::skipPreparation);
        rootView.addView(startView, panel != null ? rootView.indexOfChild(panel) : rootView.getChildCount(), new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        ui.postDelayed(this::startTick, 500);
    }
    private long startT0;
    private void startTick() {
        if (startView == null) return;
        if (startT0 == 0) startT0 = android.os.SystemClock.elapsedRealtime();
        // The log tail can turn over between polls. Check the renderer even with the FPS overlay off.
        if (!drawing && Native.hasPicture(false)) drawing = true;
        boolean held = prepareSeen && !prepareDone;
        if (failed || !held && (drawing || android.os.SystemClock.elapsedRealtime() - startT0 > 90000)) { startGone(); return; }
        ui.postDelayed(this::startTick, 250);
    }
    private void startGone() {
        StartScreen v = startView; startView = null;
        if (v == null) return;
        Native.note("start screen dismissed: " + (failed ? "failure" : drawing ? "picture" : "timeout"));
        v.animate().alpha(0).setDuration(300).withEndAction(() -> rootView.removeView(v)).start();
    }
    /**
     * The shader layer (LayerWatch): shaders the game asked for and its prepared library lacks are built while it runs; "Building shaders (N)" is shown small and see-through at the very top middle
     * while requests are pending (Prefs.layerLabel: Off, the count alone, or the full words). One watcher; a recreated screen starts it again
     */
    private LayerWatch layer;
    private TextView layerView;
    // The run's own values, static like runCtl (a screen that attaches to the running game has them): the layer's folder (LayerDir: the pack's shaders/layer, told to the host as DM_VK_LAYER_DIR;
    // else DM_TEMP/shader_layer), whether the host started with the layer (Prefs.layerBuild at the start: the host reads DM_VK_LAYER once, so a later change of the switch is for the next start),
    // and whether the game started with a shader library
    private static java.io.File layerRoot;
    private static boolean runLayer, runLibrary;
    /** The library the game plays when a sample kept it (ShaderLibs.kept): the layer verifies what is played against it (LayerWatch.keep), null otherwise */
    private static java.io.File runKept;
    /** The game file and version a first start with no shader library seeds the layer from (the starter set, shader_first.tsv): null when nothing is to be seeded */
    private static String seedDump, seedVersion, seedPack;
    private void layerStart() {
        if (layer != null) { layer.stop(); layer = null; }
        if (!runLayer) return;   // Shaders while playing was off at the start (Game settings): the host has DM_VK_LAYER=0, nothing is requested; the in-game panel's switch is for the next start
        java.io.File root = layerRoot != null ? layerRoot : new java.io.File(getExternalFilesDir(null), "temp/" + titleId() + "/" + LayerDir.TEMP_NAME);   // (DM_TEMP: the app's external files, as the host gets it)
        layer = new LayerWatch(this, titleId(), root, this::layerShow);
        layer.keep(runKept, titleId());
        layer.start();
        if (seedDump != null) layer.seed(seedDump, seedVersion, seedPack);   // a first start with no library: the starter set is built while the title loads
    }
    private void layerShow(String text) {
        if (rootView == null) return;
        if (text == null) { if (layerView != null) { rootView.removeView(layerView); layerView = null; } return; }
        if (layerView == null) {
            TextView h = new TextView(this);
            h.setTextColor(0xB3FFFFFF);   // small and see-through: it says the game is still filling its shaders, and stays out of the picture
            h.setTextSize(11);
            float dp = getResources().getDisplayMetrics().density;
            int p = Math.round(9 * dp);
            h.setPadding(p, Math.round(2 * dp), p, Math.round(2 * dp));
            android.graphics.drawable.GradientDrawable bg = new android.graphics.drawable.GradientDrawable();
            bg.setColor(0x66000000);
            bg.setCornerRadius(999 * dp);
            h.setBackground(bg);
            h.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_NONE);
            FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
            lp.topMargin = Math.round(4 * dp);   // the very top; it takes no touch (a TextView), the hide-the-controls button under it still works
            rootView.addView(h, panel != null ? rootView.indexOfChild(panel) : rootView.getChildCount(), lp);
            layerView = h;
        }
        layerView.setText(text);
    }
    private void skipShow(int pct) {
        String drv = SkipNotice.driverName(runDriverLine, dir -> { for (GpuDriver.Info i : GpuDriver.installed(this)) if (i.dir.getPath().equals(dir)) return i.label(); return null; });   // the run's driver, not the settings' pick
        String st = Native.skipStatus();
        Native.note("skipped work: notice shown (" + pct + " % of draws; causes: " + SkipNotice.causes(st) + "; driver: " + drv + ")");
        notice(SkipNotice.noMesh(st) ? SkipNotice.textNoMesh(pct) : SkipNotice.missingShaders(st) ? SkipNotice.textMissingShaders(pct) : SkipNotice.text(pct));
    }

    /** A small notice at the bottom of the game's screen (skipped work, the note of a program switch): a tap dismisses it, it fades after 20 s */
    private void notice(CharSequence text) {
        TextView h = new TextView(this);
        h.setText(text);
        h.setTextColor(Color.WHITE);
        h.setTextSize(13);
        float dp = getResources().getDisplayMetrics().density;
        int p = Math.round(10 * dp);
        h.setPadding(p, p, p, p);
        android.graphics.drawable.GradientDrawable bg = new android.graphics.drawable.GradientDrawable();
        bg.setColor(0xCC000000);
        bg.setCornerRadius(10 * dp);
        h.setBackground(bg);
        h.setMaxWidth(Math.round(460 * dp));
        android.graphics.drawable.Drawable cross = Ui.icon(this, R.drawable.ic_close, R.color.bn_on_leaf);   // says that a tap closes it
        cross.setBounds(0, 0, Math.round(18 * dp), Math.round(18 * dp));
        cross.setTint(0xB3FFFFFF);
        h.setCompoundDrawablesRelative(null, null, cross, null);
        h.setCompoundDrawablePadding(p);
        h.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        lp.bottomMargin = Math.round(24 * dp);
        rootView.addView(h, panel != null ? rootView.indexOfChild(panel) : rootView.getChildCount(), lp);
        Runnable gone = () -> h.animate().alpha(0).setDuration(600).withEndAction(() -> rootView.removeView(h)).start();
        h.setOnClickListener(v -> gone.run());
        h.postDelayed(gone, 20000);
    }

    /**
     * The overlay, twice a second: top right the frame rate and the other items that are on (Overlay), top left the build tag; nothing is read while it is off. Both go to
     * the host's present, which draws them into the game's images (Overlay.Block, redrawn only when the text changed), so the window over the SurfaceView stays still; the
     * views show them only while the present does not (not yet drawn, DM_VK_OVERLAY=0, a failure), the top-right one set again only when its text changed
     */
    private void fpsTick() {
        if (stopped || paused) { ui.postDelayed(this::fpsTick, 2000); return; }   // nothing to show: no readings (thermal, battery, the host's counters) while suspended
        boolean on = overlayOn();
        CharSequence t = on ? stats.tick() : null, g = on && Prefs.overlayItem(this, "tag", titleId()) ? tag.getText() : null;
        boolean host = tagBlock.host(g) & fpsBlock.host(t);   // both every time: a block that is off empties its corner
        fps.setVisibility(!host && t != null ? View.VISIBLE : View.GONE);
        tag.setVisibility(!host && g != null ? View.VISIBLE : View.GONE);
        if (!host && t != null) {
            String k = Overlay.key(t);
            if (!k.equals(fpsShown)) { fps.setText(t); fpsShown = k; }   // the same text again would lay the window out again for nothing
        }
        ui.postDelayed(this::fpsTick, 500);
    }

    private String saveHow = "new", saveNote;

    /**
     * The game's save folder: the one picked in Folders, else the app's own saves/&lt;id&gt; (AppStorage.save; the device save beside it). An older version's save in
     * the old default folder beside the game (&lt;Switch2 root&gt;/saves/&lt;id&gt; for the play app, saves-test/&lt;id&gt; for the test app: Prefs.oldSaveDefault) is
     * copied in once, when the app's save is empty (defaultSave, SaveMigrate). An empty folder is then filled from the private save of the first versions
     * (&lt;app files&gt;/save/&lt;id&gt;, "migrated"), else from &lt;Switch2 root&gt;/save-seed/&lt;id&gt; (seeded). Falls back to that private folder.
     */
    private File saveDir(File files, File game, String id) throws IOException {
        File priv = new File(files, "save/" + id);
        String chosen = Prefs.folder(this, "save_" + id);   // the user's pick (Folders…): used as it is, never migrated into or seeded (the launcher asked about copying)
        String sharedRoot = Prefs.savesRoot(this);
        File dir = testSave != null ? new File(testSave) : chosen != null ? new File(chosen)
                : sharedRoot != null ? SavesRoot.saveDir(new File(sharedRoot), id) : defaultSave(game, id);
        // A picked save folder or shared saves folder that is gone is never made again here: that would start a new empty save in its place
        if (testSave == null && chosen != null && !dir.isDirectory()) throw new IOException(GameFile.saveGoneText(dir.getName()));
        if (testSave == null && chosen == null && sharedRoot != null) {
            File rootDir = new File(sharedRoot);
            if (!rootDir.isDirectory()) throw new IOException(SavesRoot.rootGoneText(rootDir.getName()));
            if (GameFile.saveLocked(true, rootDir.list() != null, rootDir.canWrite())) throw new IOException(GameFile.saveLockedText(rootDir.getPath()));
        }
        // The save's lock first (kept while the game runs), then a restore (Restore saves…) or swap stopped part way is finished (SaveStore's journal, the host's
        // rules); one that cannot be finished stops the start: never a half save
        holdLock(dir);
        try {
            if (SaveStore.recoverLocked(dir)) saveNote = "a save restore or swap that was stopped was finished first";
        } catch (IOException e) {
            throw new IOException("The save folder has an unfinished restore that cannot be finished: " + e.getMessage());
        }
        if (testSave != null) {   // a test run's own save folder (env.txt, test app only): used as it is
            if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create the test save folder " + dir);
            saveHow = "test run save";
            return dir;
        }
        try {
            File root = game.getAbsoluteFile().getParentFile();
            for (String x : new String[] {".old", ".pend1", ".pend2"})   // a commit was interrupted: the host finishes it at mount (plat_swap_recover), before anything is migrated or seeded
                if (new File(dir.getPath() + x).exists()) { saveHow = "recovering"; return dir; }
            // A save folder that is there but the app cannot list or write (made or replaced outside the app) stops the start: the fallback below would play an
            // empty folder instead, and the real save would look deleted (issues 428, 451)
            if (GameFile.saveLocked(dir.isDirectory(), dir.list() != null, dir.canWrite())) throw new SaveLocked(GameFile.saveLockedText(dir.getPath()));
            if (!dir.isDirectory() && !dir.mkdirs() || !dir.canWrite()) throw new IOException("cannot create " + dir);
            if (chosen != null) { saveHow = isEmpty(dir) ? "chosen, new" : "chosen"; return dir; }
            if (sharedRoot != null) { saveHow = isEmpty(dir) ? "shared, new" : "shared"; return dir; }
            if (!isEmpty(dir)) { saveHow = "existing"; return dir; }
            if (!isEmpty(priv)) { copyTree(priv, dir); saveHow = "migrated"; return dir; }
            File seed = new File(root, "save-seed/" + id);
            if (!isEmpty(seed)) { copyTree(seed, dir); saveHow = "seeded"; return dir; }
            return dir;
        } catch (IOException | RuntimeException e) {
            if (e instanceof SaveLocked) throw (SaveLocked) e;
            if (chosen == null && sharedRoot != null) throw new IOException(GameFile.saveLockedText(dir.getPath()), e);
            saveNote = "save folder " + dir + " unusable (" + e.getMessage() + "), using the app's private folder";
            saveHow = isEmpty(priv) ? "new" : "existing";
            return mkdirs(priv);
        }
    }

    /**
     * The default save: the app's saves/&lt;id&gt;, after the one-time copy of the old default's save into it (SaveMigrate: checked file by file, under both saves'
     * locks, never over a save the app has, the old folder only read). When the copy fails, this start plays the old folder, as before, and says so; the next start
     * tries again. Once copied (Prefs.migratedFrom), the app's save is the game's for good
     */
    private File defaultSave(File game, String id) {
        File app = AppStorage.save(this, id), old = Prefs.oldSaveDefault(game, id);
        if (Prefs.migratedFrom(this, id) != null) return app;
        SaveMigrate.Result r = SaveMigrate.migrate(old, app);
        switch (r.state) {
            case COPIED:
                Prefs.migratedFrom(this, id, old.getPath());
                saveNote = "copied once from " + old + " (" + r.copied.files + " files, " + SaveStore.size(r.copied.bytes) + ", checked); that folder is kept as it was";
                Toast.makeText(this, Tx.s(R.string.game_save_copied_to_app, app, old), Toast.LENGTH_LONG).show();
                return app;
            case FAILED:
                saveNote = "not copied into the app's storage (" + r.message + "): this start plays the save in " + old + "; the next start tries again";
                Toast.makeText(this, Tx.s(R.string.game_save_copy_failed, r.message, old), Toast.LENGTH_LONG).show();
                return old;
            default:   // the app has a save already, or there is none to copy
                return app;
        }
    }

    /** A save folder the app cannot use (GameFile.saveLocked): the start stops with its sentence, never falling back to another folder */
    private static final class SaveLocked extends IOException {
        private static final long serialVersionUID = 1L;
        SaveLocked(String m) { super(m); }
    }

    private static boolean isEmpty(File d) { String[] l = d.list(); return l == null || l.length == 0; }

    private static void copyTree(File from, File to) throws IOException {
        if (from.isDirectory()) {
            if (!to.isDirectory() && !to.mkdirs()) throw new IOException("cannot create " + to);
            File[] l = from.listFiles();
            if (l != null) for (File f : l) copyTree(f, new File(to, f.getName()));
        } else Files.copy(from.toPath(), to.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
    }

    // ---- The readiness check before the host starts (Readiness.java, android/README.md "Readiness check"): the Vulkan facts of the driver this game starts with, against the
    // host's needs and the game's readiness.tsv. Required items missing: a dialog names them with the GPU and driver, and the player goes back or tries anyway; degraded
    // ones: a notice the player can turn off for this phone and driver. Its one line goes into the game's log after the start ([readiness] ...) ----
    private boolean readinessDone, triedAnyway;
    /** The DM_ switches this build reads (BuildConfig.NX_ENV_SWITCHES, from docs/env_switches.tsv) */
    static final java.util.Set<String> KNOWN_SWITCHES = new java.util.HashSet<>(java.util.Arrays.asList(BuildConfig.NX_ENV_SWITCHES.split(" ")));
    private final List<String> unknownNotes = new ArrayList<>();
    private String unknownToast;   // the first unknown switch's line with its name, for the toast only (the log has unknownLogLine)
    private List<String> advNotes = new ArrayList<>();   // the [adv] log lines: every override in effect and where it came from (AdvancedSettings.notes)
    private String shapeNote;   // Aspect ratio › Screen shape: the window it read and the shape passed, for the log
    private int readinessEnv;   // the lines the readiness check ran with (readinessHold), for the log

    /** Where a user line with this key came from, for the [RED] line: the last of env.txt, the game's settings, env-<id>.txt that has it */
    private String switchFrom(String key, File files, String id) {
        String from = "env.txt";
        if (has(envLines(Prefs.gameEnv(this, id)), key)) from = "the game's settings";
        if (has(quietEnv(new File(files, "env-" + id + ".txt")), key)) from = "env-" + id + ".txt";
        return from;
    }
    private static boolean has(List<String> lines, String key) { for (String kv : lines) if (kv.substring(0, kv.indexOf('=')).trim().equals(key)) return true; return false; }

    /**
     * The environment the launcher's settings give the game, in start()'s order before the user's lines (which come after and win): Game resolution, frame generation,
     * FSR, the frame rate cap, the GPU driver, GPU timing, the button labels, the two Vulkan options and the game language. start() and the readiness check (readinessHold) both take it.
     * Returns the GPU driver's line for the log
     */
    /** The display's refresh rate in whole Hz (60, 90, 120...), 60 when it can't be read */
    /** The display's full size in pixels, {long side, short side}; null when unknown */
    private int[] panelSize() {
        android.view.Display d = getDisplay();
        if (d == null) return null;
        android.view.Display.Mode m = d.getMode();
        int w = m.getPhysicalWidth(), h = m.getPhysicalHeight();
        return w > 0 && h > 0 ? new int[] {Math.max(w, h), Math.min(w, h)} : null;
    }

    private int displayHz() {
        android.view.Display d = getDisplay();
        int hz = d == null ? 60 : Math.round(d.getRefreshRate());
        return hz >= 30 && hz <= 240 ? hz : 60;
    }

    private Profile.Render startRender;   // the render setting this run started with (settingsEnv), null for a game without a render_cfg row
    Profile.Render startRender() { return startRender; }
    private boolean fgRestartNote;   // the upscaler was changed in the panel while Native FG ran: the panel says to restart until this run ends
    boolean fgRestartNote() { return fgRestartNote; }
    void fgRestartNote(boolean v) { fgRestartNote = v; }

    /** The pack folder this run was started with (the intent's), null when it names none */
    File packDir() {
        String p = getIntent().getStringExtra("pack");
        return p == null ? null : new File(p);
    }

    /** The log line for a native-variant aspect choice the pack cannot run (Game settings › Aspect ratio): why, and what the start did instead */
    private static String variantNote(String label, String variant, VariantState.State s, boolean shown) {
        // one format string a case, each a log line of its own ("[nxlaunch] ...": not text for the player)
        String f = s == VariantState.State.NONE
                ? (shown ? "[nxlaunch] aspect ratio: %1$s native variant not made for this game build (<pack>/%2$s/ has no module), Screen shape at %1$s"
                         : "[nxlaunch] aspect ratio: %1$s native variant not made for this game build (<pack>/%2$s/ has no module), 16:9 as shipped")
                : (shown ? "[nxlaunch] aspect ratio: %1$s native variant missing (<pack>/%2$s/), Screen shape at %1$s"
                         : "[nxlaunch] aspect ratio: %1$s native variant missing (<pack>/%2$s/), 16:9 as shipped");
        return String.format(Locale.ROOT, f, label, variant);
    }

    // A replacement Activity attaches to the same host. Keep its launch policy.
    private static int startMode = -1;
    private static boolean autoMode, autoPanel;
    private static int panelWidth, panelHeight;

    private int displayMode() {
        Display d = getDisplay();
        return d == null ? -1 : Profile.displayMode(d.getDisplayId(), SecondScreenActivity.type(d),
                (d.getFlags() & Display.FLAG_PRESENTATION) != 0);
    }

    private void syncDisplay() {
        if (!started || !resumedNow || !autoPanel) return;
        int[] panel = panelSize();
        if (panel == null) return;
        int mode = autoMode ? displayMode() : -1;
        if (panelWidth == panel[0] && panelHeight == panel[1] && (!autoMode || mode == startMode)) return;
        // The player may have pinned a resolution from the in-game panel since startup.
        if (Prefs.ownResolution(this, titleId()) || Prefs.manualWindow(this)) return;
        Native.displayChanged(panel[0], panel[1], mode);
        panelWidth = panel[0];
        panelHeight = panel[1];
        if (autoMode) startMode = mode;
        Profile p = Profile.of(titleId());
        if (p != null && p.resolutionLive())
            applyResolution(p.resolutionLive(Prefs.startWindow(this, titleId())));
    }

    private static boolean displayOverride(List<String> lines) {
        return has(lines, "DM_OPMODE") || has(lines, "DM_PANEL_SIZE") || has(lines, "DM_DISPLAY_RES")
                || has(lines, "DM_WINDOW_SIZE") || has(lines, "DM_GRAPHICS_SCALE") || has(lines, "DM_GRAPHICS_SIZE")
                || lines.stream().anyMatch(s -> s.startsWith("DM_UE_RES_"));
    }

    /** The in-game panel's Console mode, 0 handheld or 1 docked, for the running game (DM_CTL opmode: hle_oe.c dm_set_opmode tells it as the console does); later window changes keep it */
    void consoleMode(int mode) {
        if (!live()) return;
        try (java.io.FileWriter w = new java.io.FileWriter(runCtl, true)) {
            w.write("opmode " + mode + "\n");
        } catch (IOException e) { Native.note("[RED] console mode: the setting could not be sent to the game (" + e.getMessage() + "); it applies at the next start"); return; }
        startMode = mode; autoMode = false;
    }

    boolean applyResolution(int[] state) {
        // A live window change must retain the mode chosen at startup.
        if (startMode >= 0) state[1] = startMode;
        return Native.graphicsSet(state);
    }

    private String settingsEnv(String id, File packDir, List<String> env, List<String> overrides) {
        // Game resolution: the game's own setting, else the main screen's: the window size the host gives the game (window_fn), or the graphics scale and operation
        // mode that give that size (graphics_scale rows), as its profile says (Profile.resolutionEnv); nothing for a game with neither
        Profile prof = Profile.of(id);
        startMode = prof != null && prof.consoleChoice() ? Prefs.consoleMode(this, id) : -1;
        int[] panel = panelSize();
        boolean manual = Prefs.ownResolution(this, id) || Prefs.manualWindow(this);
        autoPanel = prof != null && panel != null && prof.autoPanel(manual) && !displayOverride(overrides);
        autoMode = autoPanel && prof.followsDisplay(manual, startMode);
        if (autoMode) startMode = displayMode();
        if (prof != null) env.addAll(prof.resolutionEnv(Prefs.startWindow(this, id), startMode));   // a Resolution preset's window, else Game resolution's (Prefs.startWindow, ResPresets)
        if (panel != null) {
            panelWidth = panel[0];
            panelHeight = panel[1];
            env.add("DM_PANEL_SIZE=" + panelWidth + "x" + panelHeight);
        }   // the screen's pixels: DM_DISPLAY_RES=auto picks the docked tier that covers it (hle_vi.c)
        // Resolution, Upscaling quality and Graphics quality (a render_cfg row: Profile.renderCfg), kept as the setting this run starts with: the loader sizes the render target
        // pool for it, and the in-game panel compares a pick with it (Profile.renderRestartNote)
        android.graphics.Rect wb = getWindowManager().getMaximumWindowMetrics().getBounds();
        if (prof != null && prof.wtQuality()) prof.wtDisplay(wb.width(), wb.height());   // the display-matched Resolution (Profile.wtHeights)
        if (prof != null && prof.renderCfg()) { startRender = Prefs.render(this, prof, id); env.addAll(prof.wtQuality() ? prof.wtEnv(startRender) : Profile.renderEnv(startRender)); }
        if (prof != null && prof.windowTable()) {   // the display's 16:9 area for the window table (loader.c window_table_apply)
            String d = prof.windowDisplay(wb.width(), wb.height());
            if (d != null) env.add(d);
        }
        {   // Time of day (the launcher's System › Time of day): the host's DM_TIME, so a game with a day/night cycle can be started at a chosen time
            String tod = Prefs.timeOverride(this);
            if (!tod.isEmpty()) env.add("DM_TIME=" + tod);
        }
        if (prof != null && prof.vegetationDetail && !Prefs.fullVegetation(this, id)) env.add("DM_VK_VEGETATION=0");
        if (prof != null) env.addAll(prof.optionsEnv(packDir, optEnv -> Prefs.gameOption(this, id, optEnv)));
        Lsfg.env(this, env, titleId());   // frame generation: the user's Lossless.dll and the game's settings (its own, else Settings')
        GameUpscaler.env(this, id, env);   // the Upscaler (Game settings, the in-game panel): the game's own upscaler and the present's scaling
        if (Prefs.drsGame(id)) { int[] drs = Prefs.DRS[Prefs.drs(this, id)]; env.add("DM_DRS=" + drs[0] + "," + drs[1]); }   // dynamic resolution range (Prefs.DRS)
        else ResSteps.env(this, id, env);   // the in-game panel's Resolution: the chosen overlay step (ResSteps)
        int cap = Prefs.fpsCap(this, id);   // the game's own frame rate cap (its in-game panel, its Game settings), else the main screen's (unset: the profile's fps_target)
        if (Prefs.paced(id)) {   // speed follows the measured rate: presents on the host's own tick at the display's refresh rate, no interval locking, and a frame limit (Prefs.PACE_CAPS)
            int pace = Prefs.effectivePaceCap(this, id);
            // Floating steps use the game's 60 Hz clock when the gate is absent or disabled.
            boolean step = prof != null && prof.floatStep;
            env.add("DM_PRESENT_INTERVAL=" + (step ? "game" : "display"));
            env.add("DM_PRESENT_HZ=" + (step ? 60 : displayHz()));
            env.add("DM_FPS_TARGET=0"); env.add("DM_FPS_LIMIT=" + (pace > 0 ? pace : 60));
            if (!Prefs.decouple(this, id)) env.add("DM_FPS_DECOUPLE=0");   // Full game speed at low frame rates off (the in-game panel changes it live)
        } else if (Prefs.limited(id)) {   // a profile's default frame limit (fps_limit), which the host applies itself: only the player's own choice is passed (60 fps = none: the game's own interval)
            if (Prefs.chosenFpsCap(this, id)) { int pace = Prefs.effectivePaceCap(this, id); env.add("DM_FPS_LIMIT=" + Math.max(pace, 0)); }   // the player's or the recommended cap (a saved 120 / 90 this display has no mode for: 60)
        } else if (cap >= 0) env.add("DM_FPS_TARGET=" + cap);
        if (Prefs.frameSkip(id) && !Prefs.decouple(this, id)) env.add("DM_FPS_DECOUPLE=0");   // Full game speed at low frame rates off for a frame-skip game (the in-game panel changes it live); its presentation stays the game's interval
        if (Prefs.canHold60(id, packDir) && Prefs.hold60(this, id)) env.add("DM_FPS_HOLD60=1");   // Hold 60 fps: fixed updates with catch-up, or sead's controller held at 60 (the in-game panel changes it live)
        String gpuNote = GpuDriver.env(this, id, env);   // the game's GPU driver, else the main screen's (DM_VK_DRIVER)
        String ts = Prefs.gpuTs(this, id);   // Game settings › GPU timing; unset: the profile's gpu_timestamps (a DM_NVN_GPU_TS line of env.txt or the game's own lines comes later and wins)
        if (ts != null) env.add("DM_NVN_GPU_TS=" + ts);
        int xb = Prefs.xboxButtons(this, id);   // Xbox button label swap (Game settings, Settings)
        if (xb > 0) env.add("DM_XBOX_LABELS=1");
        if (xb == 2) env.add("DM_PAD_LABELLED=2");
        if (Prefs.instancedDraws(this, id)) env.add("DM_VK_INSTANCE=1");   // Game settings › Instanced draws
        if (Prefs.gpuReport(this, id)) {
            // Keep a longer wait history for hangs. Sample GPU time and cap
            // binding logs so the run log still has room for the fault.
            env.add("DM_VK_QS_TRACE=2048");
            env.add("DM_VK_GPUPROF=300");
            env.add("DM_VK_MEMLOG=128");
            env.add("DM_VK_TEX_PEEK=all");
            env.add("DM_VK_TEX_PEEK_LINES=128");
        }
        if (Prefs.classicPasses(this, id)) env.add("DM_VK_CLASSIC_RP=1");   // Game settings › Classic render passes
        if (Prefs.keepGpuUp(this, id)) env.add("DM_VK_ADPF_SPAN_ANY=1");   // Game settings › Keep GPU clock up (off: the ADPF reports keep the span only for the ADPF floor; on a host-DCVS Adreno with the KGSL floor it is that floor alone)
        if (!Prefs.layerBuild(this, id)) env.add("DM_VK_LAYER=0");   // Game settings › Shaders while playing off: no run-time shader layer (the game then needs a library, as before)
        if (Prefs.skipLayersGame(id) && Prefs.skipLayers(this, id)) env.add("DM_VK_SKIP_FS=" + Prefs.skipLayersKeys(id));   // Game settings › Speedhack: Turn off hidden layers
        if (Prefs.fp16(this, id)) { env.add("TU_DEBUG=fp16"); env.add("FD_MESA_DEBUG=fp16"); }   // Game settings › Fast FP16 shader math
        env.add("DM_VK_PSO_ASYNC=" + (Prefs.psoAsync(this, id) ? 4 : 0));   // Game settings › Background pipelines (an env.txt line of the player's comes later and wins)
        env.add("DM_VK_GPU_WARM=" + (Prefs.gpuWarm(this, id) ? "auto" : "0"));   // Game settings › GPU clock warm-up (an env.txt / Extra environment line comes later and wins)
        int ramLevel = Prefs.ramSaverLevel(this, id);   // 0 off, 1 RAM saver, 2 Strong (the host reads DM_VK_RAM_SAVER=2 for the finest two texture levels left out, a sixth of RAM for the texture cache, one background compile at a time)
        if (ramLevel > 0) { env.add("DM_MEM_FILEBACK=1"); env.add("DM_MEM_FILEBACK_KINDS=shader,texture"); env.add("DM_VK_RAM_SAVER=" + ramLevel); }   // Game settings › RAM saver: texture pools in a file in TMPDIR, the cache folder (vka_mem.c "File-backed pools"); lines of env.txt or the game's own come later and win
        String padMap = Prefs.padMap(this, id);   // Button mapping (Game settings, Settings): wins over the label swap's A/B for the buttons it names
        if (!padMap.isEmpty()) env.add("DM_PAD_MAP=" + padMap);
        env.add("DM_MOTION_SENS=" + Prefs.motionFactor(this, id));   // Game settings › Controls › Motion sensitivity (the phone's gyro, 50 % unless the player chose; env.txt lines come later and win)
        if (Prefs.stretch(this, id)) env.add("DM_VK_STRETCH=1");   // Game settings › Display › Stretch to screen (or the in-game panel's Picture rows)
        String aspect = Prefs.aspect(this, id), variant = aspect == null || Profile.of(id) == null ? null : Profile.of(id).aspectVariant(aspect);
        if (variant != null && ScreenShape.CHOICE.equals(aspect)) {   // Screen shape on a native-aspect variant that follows the shape (game.tsv variant label "screen", loader.c shape_apply): the window's shape, 1:1 to 16:9
            android.graphics.Rect b = getWindowManager().getCurrentWindowMetrics().getBounds();
            String shape = AspectHint.screenShape(Profile.of(id), b.width(), b.height(), orientationFixed());   // tall shapes only for a variant that follows the shape (AspectHint.tallOnly)
            String[] wide = shape == null ? AspectHint.wideShape(Profile.of(id), b.width(), b.height(), orientationFixed()) : null;
            if (wide != null) { variant = wide[0]; shape = wide[1]; }   // a window wider than 16:9: the profile's wide variant (label "21:9"), laid out for that shape
            // the variant only when the pack holds it (VariantState: its keys and modules, the APK's profile's module list); a pack without it shows the picture at the shape when the
            // host's own camera follows it, else as shipped: never a variant the loader would silently leave out, which the picture shape alone then squeezes
            VariantState.State vs = VariantState.of(packDir, variant, Profile.of(id).variantModules(variant));
            List<String> ve = shape == null ? new ArrayList<>() : VariantState.env(vs, variant, shape, Profile.of(id).cameraFollows(shape));
            env.addAll(ve);
            shapeNote = ("[nxlaunch] aspect ratio: screen shape (native variant " + variant + "), window " + b.width() + "x" + b.height() + (orientationFixed() ? " (landscape)" : "") + (shape == null ? ": 16:9 or wider, as shipped" : " -> " + shape));
            if (shape != null && vs != VariantState.State.READY) shapeNote = variantNote(shape, variant, vs, !ve.isEmpty()) + ", window " + b.width() + "x" + b.height();
        } else if (variant != null) {   // Game settings › Aspect ratio: the pack's native-aspect modules (<pack>/<variant>/, loader.c) and the picture shown at that aspect
            VariantState.State vs = VariantState.of(packDir, variant, Profile.of(id).variantModules(variant));
            List<String> ve = VariantState.env(vs, variant, aspect, Profile.of(id).cameraFollows(aspect));
            env.addAll(ve);
            if (vs != VariantState.State.READY) shapeNote = variantNote(aspect, variant, vs, !ve.isEmpty());
        } else if (aspect != null && aspect.matches("[0-9]+:[0-9]+") && Profile.of(id) != null && Arrays.asList(Profile.of(id).cameraAspects.split(",")).contains(aspect)) {   // a shape the host's camera patch follows (game.tsv aspect rows): the picture at that shape, no variant
            env.add("DM_VK_PICTURE_ASPECT=" + aspect);
        } else if (ScreenShape.CHOICE.equals(aspect) && Profile.of(id) != null && !Profile.of(id).cameraAspects.isEmpty()) {   // Screen shape: the window's own shape (ScreenShape), read now, once; a 16:9-ish window passes nothing
            android.graphics.Rect b = getWindowManager().getCurrentWindowMetrics().getBounds();
            String shape = AspectHint.screenShape(Profile.of(id), b.width(), b.height(), orientationFixed());   // a host that follows taller shapes only (every aspect row narrower than 16:9, Pokopia) keeps 16:9 on a wider window (AspectHint.tallOnly)
            if (shape != null) env.add("DM_VK_PICTURE_ASPECT=" + shape);
            shapeNote = ("[nxlaunch] aspect ratio: screen shape, window " + b.width() + "x" + b.height() + (orientationFixed() ? " (landscape)" : "") + (shape == null ? ": about 16:9, nothing passed" : " -> " + shape));
        }
        int picSize = Prefs.pictureSize(this, id);   // the in-game panel's Picture size; 100 (the default) is not passed
        if (picSize < PictureFit.SIZE_MAX) env.add("DM_VK_PICTURE_SIZE=" + picSize);
        String vol = AppVolume.envLine(Prefs.volume(this, id));   // app-wide output gain; 100 % (full) is not passed
        if (vol != null) env.add(vol);
        String lang = GameLanguage.env(Prefs.gameLang(this, id), GameSettings.phoneTag());   // Game settings › Game language: the phone's by default (a DM_LANG line of the user's wins)
        if (lang != null) env.add(lang);
        env.addAll(Users.env(this));   // Settings › Users: the users the game's account calls list and its user selector offers (hle_account.c), and the one it starts with
        return gpuNote;
    }
    private String readinessLine;
    private static final long READINESS_WAIT_MS = 8000;

    /** true: the start waits for the check (it calls start() again when the player may go on) */
    private boolean readinessHold(String id) {
        if (readinessDone) return false;
        File files = getExternalFilesDir(null);
        Prefs.pinDriver(this, id);   // a recommended driver stays the one this check probes for the whole start (Prefs.pinDriver)
        // the game's environment as start() will set it (the launcher's settings, then the user's lines, which win), less the paths start() sets: the check makes the
        // process's first Vulkan device, and a driver reads some variables only then (FD_DEV_FEATURES, TU_DEBUG: GitHub #40)
        List<String> genv = new ArrayList<>();
        List<String> overrides = new ArrayList<>();
        overrides.addAll(AdvancedSettings.lines(this, id, PROTECTED));   // Advanced rows come before env.txt's lines
        overrides.addAll(quietEnv(new File(files, "env.txt")));
        overrides.addAll(envLines(Prefs.gameEnv(this, id)));
        overrides.addAll(quietEnv(new File(files, "env-" + id + ".txt")));
        settingsEnv(id, packDir(), genv, overrides);
        genv.addAll(overrides);
        String[] denv = Readiness.gameEnv(genv, PROTECTED);
        readinessEnv = denv.length;
        probedChoice = probedChoice(denv, id);
        overlay.setText(Tx.s(R.string.game_name_checking_gpu, getIntent().getStringExtra("name")));
        final boolean[] answered = {false};
        Runnable decide = () -> {   // on the UI thread, once: with the facts, or without them after READINESS_WAIT_MS
            if (answered[0] || isFinishing()) return;
            answered[0] = true;
            readinessDecide(id, probeFacts);
        };
        new Thread(() -> { probeFacts = Native.readiness(denv); probeDone = true; ui.post(decide); }, "nxreadiness").start();
        ui.postDelayed(() -> { if (!probeDone) probeFacts = "unchecked=the GPU check did not answer in " + READINESS_WAIT_MS / 1000 + " s"; decide.run(); }, READINESS_WAIT_MS);
        return true;
    }
    private volatile String probeFacts;
    private String probedChoice;   // the driver choice the check probes (Recommend.SYSTEM or a folder name), null when a user line picks another: its facts are then not kept

    /** The driver choice the check's environment loads: the launcher's own (Prefs.driverChoice), the system driver for a user line DM_VK_DRIVER=system, else null (Recommend.probedChoice) */
    private String probedChoice(String[] denv, String id) {
        String line = null;
        for (String kv : denv) if (kv.startsWith("DM_VK_DRIVER=")) line = kv;
        GpuDriver.Info i = GpuDriver.selected(this, id);
        String own = i == null ? null : "DM_VK_DRIVER=" + i.dir.getPath();
        return Recommend.probedChoice(line, own, Prefs.driverChoice(this, id));
    }
    private volatile boolean probeDone;

    private final List<String> pvrNotes = new ArrayList<>();   // pvrIni's log lines

    /**
     * The PowerVR driver's hint file (bcdec/TREIBER-26.1-RE-2026-12-09.md): files/powervr-&lt;id&gt;.ini becomes files/powervr.ini, which the driver reads from the
     * working folder (NxApp.attachBaseContext); without one an old powervr.ini goes, so no other game's hints stay. DM_PVR_INI=0 (env.txt, the game's lines,
     * env-&lt;id&gt;.txt; the last wins) leaves files/powervr.ini as it is, for one written by hand
     */
    private void pvrIni(String id) {
        File files = getExternalFilesDir(null);
        if (files == null) return;
        String sw = null;
        for (List<String> l : Arrays.asList(quietEnv(new File(files, "env.txt")), envLines(Prefs.gameEnv(this, id)), quietEnv(new File(files, "env-" + id + ".txt"))))
            for (String kv : l) if (kv.startsWith("DM_PVR_INI=")) sw = kv.substring("DM_PVR_INI=".length()).trim();
        File ini = new File(files, "powervr.ini"), own = new File(files, "powervr-" + id + ".ini");
        if ("0".equals(sw)) { pvrNotes.add("powervr.ini: DM_PVR_INI=0, left as it is (" + (ini.isFile() ? "present" : "none") + ")"); return; }
        try {
            if (own.isFile()) {
                Files.copy(own.toPath(), ini.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
                List<String> lines = Files.readAllLines(ini.toPath(), StandardCharsets.UTF_8);
                pvrNotes.add("powervr.ini from powervr-" + id + ".ini (" + lines.size() + " lines" + (lines.size() > 10 ? ", the first 10" : "") + ")");
                for (String l : lines.subList(0, Math.min(10, lines.size()))) pvrNotes.add("powervr.ini: " + l);
            } else if (ini.delete()) pvrNotes.add("powervr.ini: removed (no powervr-" + id + ".ini)");
        } catch (IOException | RuntimeException e) {
            pvrNotes.add("[RED] powervr.ini: " + e);
            if (ini.delete()) pvrNotes.add("powervr.ini: removed, so no other game's hints apply");
        }
    }

    private List<String> quietEnv(File f) {
        try { return f.isFile() ? envLines(new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8)) : new ArrayList<>(); }
        catch (IOException | SecurityException e) { return new ArrayList<>(); }
    }

    private void readinessDecide(String id, String vulkan) {
        Profile p = Profile.of(id);
        Map<String, String> f = Readiness.merge(vulkan, ReadinessActivity.ramGib(this), Build.VERSION.SDK_INT);
        if (probedChoice != null) Prefs.rememberFacts(this, probedChoice, vulkan);   // what the recommended settings match on (Recommend), for this driver
        List<Readiness.Check> l = new ArrayList<>();
        Readiness.Check st = Readiness.status(p != null ? p.status : null);
        if (st != null) l.add(st);
        l.addAll(Readiness.evaluate(f, Readiness.parseReqs(p != null ? p.reqs : null)));
        rFacts = f;
        rChecks = l;
        readinessLine = Readiness.summary(id, f, l);
        String report = Readiness.report(ReadinessActivity.header(this, (p != null ? p.name + " " : "") + id + " (start-up check)"), f, l);
        try { Files.write(new File(getExternalFilesDir(null), "readiness-" + id + ".txt").toPath(), report.getBytes(StandardCharsets.UTF_8)); } catch (IOException ignored) { /* the screen's report leaves it out */ }
        readinessDone = true;
        List<Readiness.Check> fails = Readiness.of(l, Readiness.Status.FAIL), warns = Readiness.of(l, Readiness.Status.WARNING);
        String gpu = "GPU: " + Readiness.gpu(f) + "\nMemory: " + f.get("ram_gib") + " GiB as Android reports it.";
        // The notice is short (what is missing, by name); Details has each item's sentence, the GPU and Copy report
        if (!fails.isEmpty()) {
            StringBuilder m = new StringBuilder(Tx.s(R.string.game_missing));
            for (Readiness.Check c : fails) m.append(c.title).append(", ");
            m.setLength(m.length() - 2);
            // Without placed memory maps the GPU sees none of the game's memory: draws are off (vka_draw.c), so the result is certain, not "may"
            boolean placed = false;
            for (Readiness.Check c : fails) placed |= "ext.VK_KHR_map_memory2".equals(c.fact) || "ext.VK_EXT_map_memory_placed".equals(c.fact) || "feature.memoryMapPlaced".equals(c.fact);
            GpuDriver.Info drv = GpuDriver.selected(this, id);
            boolean custom = Readiness.customDriversFit(f);   // the custom drivers are Adreno drivers: no help on another GPU (its reported vendor ID)
            if (placed && drv == null && !custom) m.append(".\n\n").append(Tx.s(R.string.err_gpu_no_placed_maps));
            else if (placed) m.append(".\n\n").append(Tx.s(drv == null ? R.string.err_gpu_driver_black_pick_custom : R.string.err_gpu_driver_black_pick_system, drv == null ? Tx.s(R.string.common_system) : drv.label()));
            else m.append(".\n\n").append(Tx.s(custom ? R.string.err_may_stop_custom_driver : R.string.err_may_stop));
            readinessDialog(Tx.s(R.string.game_not_ready_for_this_game), m.toString(), details(fails, warns, gpu), report, placed ? Tx.s(R.string.game_start_anyway_black_screen) : Tx.s(R.string.prepare_try_anyway_3), true);
        } else {   // warnings only ("Ready, with limits"): no notice at the start, it stopped every start; the log has the line (readinessLine) and Settings › Readiness check the details
            start();
        }
    }

    /** The Details of the start-up notice: each failure and warning with its sentence, then the GPU and memory */
    private static String details(List<Readiness.Check> fails, List<Readiness.Check> warns, String gpu) {
        StringBuilder m = new StringBuilder();
        for (Readiness.Check c : fails) m.append("✕ ").append(c.title).append(": ").append(c.message).append("\n\n");
        for (Readiness.Check c : warns) m.append("! ").append(c.title).append(": ").append(c.message).append("\n\n");
        return m.append(gpu).toString();
    }

    /** What the notice was about (the warnings, the GPU and driver): "Don't show again" holds until one of them changes */
    private static String warnKey(Map<String, String> f, List<Readiness.Check> warns) {
        StringBuilder s = new StringBuilder(Readiness.gpu(f));
        for (Readiness.Check c : warns) s.append('|').append(c.title);
        return Integer.toHexString(s.toString().hashCode());
    }

    /**
     * The start-up notice. Required items missing: Try anyway, Back, Details. Only degraded items: Continue (one tap), with "Don't show this again" (until the GPU,
     * the driver or the warnings change), Back and Details; Settings › Readiness check shows the details again at any time.
     */
    private void readinessDialog(String title, String msg, String details, String report, String go, boolean required) {
        String id = titleId();
        android.widget.CheckBox again = required ? null : new android.widget.CheckBox(this);
        AlertDialog.Builder b = Ui.gameDialog(this).setTitle(title).setCancelable(false).setNeutralButton(Tx.s(R.string.game_details), null);
        if (again == null) b.setMessage(msg);
        else {
            int p = Math.round(20 * getResources().getDisplayMetrics().density);
            android.widget.LinearLayout box = new android.widget.LinearLayout(this);
            box.setOrientation(android.widget.LinearLayout.VERTICAL);
            box.setPadding(p, p / 2, p, 0);
            TextView t = new TextView(this);
            t.setText(msg + "\n\n" + Tx.s(R.string.game_details_also_in_readiness));
            t.setTextSize(15);
            box.addView(t);
            again.setText(Tx.s(R.string.game_don_t_show_this_again));
            box.addView(again);
            android.widget.ScrollView sv = new android.widget.ScrollView(this);   // a short screen with several warnings still reaches the box
            sv.setFocusable(false);
            sv.addView(box);
            b.setView(sv);
        }
        b.setPositiveButton(go, (d, w) -> {
            if (again != null && again.isChecked())
                Prefs.of(this).edit().putString(Prefs.gameKey("readiness_seen", id), warnKey(rFacts, Readiness.of(rChecks, Readiness.Status.WARNING))).apply();
            triedAnyway = required;
            start();
        });
        b.setNegativeButton(Tx.s(R.string.common_back), (d, w) -> end());
        AlertDialog d = b.create();
        // Details opens over the notice and keeps it open; Copy report there keeps Details open
        d.setOnShowListener(x -> d.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener(v -> {
            AlertDialog dd = Ui.gameDialog(this).setTitle(Tx.s(R.string.common_readiness_check)).setMessage(details).setPositiveButton(Tx.s(R.string.common_close), null).setNeutralButton(Tx.s(R.string.common_copy_report), null).create();
            dd.setOnShowListener(y -> dd.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener(u -> ReadinessActivity.copy(this, report)));
            dd.show();
        }));
        d.show();
    }
    private void noteOwnRate() {
        try {
            String[] f = Native.fpsCapStatus().split(" ");
            if (Integer.parseInt(f[0]) >= 0 && Integer.parseInt(f[2]) > 0) Prefs.ownRate(this, titleId(), Integer.parseInt(f[1]) == 0);   // presenting: main is loaded
        } catch (RuntimeException e) { /* no answer: left as it was */ }
    }

    // ---- Cheats (Game settings › Cheats, Cheats.java): with the switch on, the pack's profile cheat file and the player's imported ones merged into the game's cheats
    // folder with the toggles as <build>.enabled, passed as DM_CHEATS; the in-game panel lists cheatList. Switch off: nothing passed, nothing listed ----
    private List<Cheats.Entry> cheatList = java.util.Collections.emptyList();
    private String cheatNote;   // the log line of the cheats this run started with (after the start, with the save's)
    /** The cheats this run started with, for the in-game panel's Cheats section: empty while Game settings › Cheats is off (Cheats.panel) */
    List<Cheats.Entry> cheats() { return cheatList; }

    private void cheatsEnv(String id, Pack pack, File packDir, List<String> env) {
        boolean has = Prefs.cheatsGame(id), on = Prefs.cheats(this, id);
        if (!has || !on) return;
        java.util.Set<String> builds = Cheats.builds16(String.join(" ", pack.builds));
        String build = builds.isEmpty() ? null : builds.iterator().next();
        if (build == null) { unknownNotes.add("[nxlaunch] Cheats: the pack names no main build; this start runs without cheats"); return; }
        File folder = CheatsUi.folder(this, id), shipped = Cheats.packFile(packDir, build);
        try {
            List<Cheats.Entry> l = Cheats.install(shipped, folder, build, Prefs.cheatsOn(this, id));
            if (l == null) { unknownNotes.add("[nxlaunch] Cheats: no cheat file for build " + build + (shipped == null ? " in the pack (Prepare again brings the game's own) and none imported" : "")); return; }
            env.addAll(Cheats.env(true, true, folder));
            cheatList = Cheats.panel(true, true, l);
            cheatNote = "[nxlaunch] cheats: " + cheatList.size() + " cheats for build " + build + (shipped == null ? " (imported only: the pack has no profile cheat file)" : "") + ", " + Prefs.cheatsOn(this, id).size() + " on";
        } catch (IOException e) { unknownNotes.add("[nxlaunch] Cheats: not set up (" + e.getMessage() + "); this start runs without cheats"); }
    }

    private Map<String, String> rFacts;
    private List<Readiness.Check> rChecks;
    private static SaveStore.Lock bcatLock;  // released with the game process, like the save lock

    /** Make a package's raw control data available to the native save services, when supplied. */
    private File packedControl(File game, Pack pack, File temp) throws IOException {
        if (!Nup.isNup(game)) return null;
        String version = pack.gameVersion(game);
        String selector = version.equals("0") ? "base" : "update/" + version;
        for (String pick : new String[] {selector, "base"}) {
            Nup packageFile = Nup.open(Nup.holder(game, pick));
            Nup.Pkg entry = packageFile.find(pick);
            if (entry == null) continue;
            Nup.Node control = packageFile.lookup(entry, "control/control.nacp");
            if (control == null) control = packageFile.lookup(entry, "control.nacp");
            if (control == null || control.dir || control.size != 0x4000 || control.extentSize > 0x8000) continue;
            File out = new File(temp, "control.nacp");
            java.nio.file.Files.write(out.toPath(), packageFile.read(control, -1));
            return out;
        }
        return null;
    }

    private boolean modShadersChecked;
    private AlertDialog modShadersDialog;
    private String modShaderOverlay, modShaderLibrary;

    private String modCodeDir;
    private List<String> approvedMods;

    private boolean prepareModShaders(String id, File packDir, File game, Mods.Layers mods) {
        if (modShadersChecked) return false;
        if (modShadersDialog != null) return true;
        boolean code = !mods.code.isEmpty();
        if (!"native".equals(BuildConfig.NX_PACK_ENGINE)) {
            if (code) fail(Tx.s(R.string.game_mod_code_failed));
            return code;
        }
        String overlay = mods.overlay();
        if (!code && overlay.isEmpty()) return false;
        if (code && !mods.code.equals(approvedMods)) {
            List<String> names = new java.util.ArrayList<>();
            for (String path : mods.code) names.add(new File(path).getParentFile().getParentFile().getName());
            modShadersDialog = Ui.gameDialog(this).setTitle(R.string.game_mod_code_title)
                    .setMessage(Tx.s(R.string.game_mod_code_warning) + "\n\n" + String.join("\n", names))
                    .setNegativeButton(R.string.common_cancel, (d, w) -> finish())
                    .setOnCancelListener(d -> finish())
                    .setPositiveButton(R.string.game_mod_code_run, (d, w) -> {
                        modShadersDialog = null;
                        approvedMods = mods.code;
                        start();
                    }).show();
            return true;
        }
        File base = ShaderLibs.hostLibrary(packDir, id, BuildConfig.NX_DMSH_VK_CHAIN,
                BuildConfig.NX_DMSH_VK_ABI, BuildConfig.NX_DMSH_VK_ABI_COMPAT);
        if (!code && base == null) return false;

        AlertDialog.Builder builder = Ui.gameDialog(this);
        if (code) builder.setTitle(R.string.game_mod_code_preparing).setCancelable(false);
        else builder.setTitle(R.string.game_mod_checking)
                .setNegativeButton(R.string.game_mod_shaders_play_without, (d, w) -> continueWithModShaders(null))
                .setOnCancelListener(d -> continueWithModShaders(null));
        Context context = builder.getContext();
        LinearLayout box = new LinearLayout(context);
        box.setOrientation(LinearLayout.VERTICAL);
        int pad = Ui.dp(context, 24);
        box.setPadding(pad, Ui.dp(context, 12), pad, Ui.dp(context, 8));
        android.widget.ProgressBar bar = Ui.progress(context);
        bar.setIndeterminateTintList(bar.getProgressTintList());
        bar.setIndeterminate(true);
        box.addView(bar, Ui.fill());
        TextView count = Ui.small(context, "");
        count.setGravity(Gravity.END);
        count.setVisibility(View.GONE);
        box.addView(count, Ui.fill());
        AlertDialog dialog = builder.setView(box).create();
        modShadersDialog = dialog;
        dialog.show();
        android.os.ResultReceiver reply = new android.os.ResultReceiver(ui) {
            @Override protected void onReceiveResult(int status, Bundle data) {
                if (modShadersDialog != dialog || isDestroyed() || isFinishing()) return;
                if (status == LayerService.MOD_PROGRESS) {
                    if (data == null) return;
                    dialog.setTitle(data.getInt(LayerService.MOD_STAGE));
                    int percent = data.getInt(LayerService.MOD_PERCENT, -1);
                    bar.setIndeterminate(percent < 0);
                    count.setVisibility(percent < 0 ? View.GONE : View.VISIBLE);
                    if (percent >= 0) {
                        bar.setProgress(percent);
                        count.setText(java.text.NumberFormat.getPercentInstance().format(percent / 100.0));
                    }
                    return;
                }
                if (code) {
                    modCodeDir = data == null ? null : data.getString(LayerService.MOD_CODE_DIR);
                    if (status != 0 || modCodeDir == null) {
                        dialog.dismiss();
                        modShadersDialog = null;
                        fail(Tx.s(R.string.game_mod_code_failed));
                        return;
                    }
                }
                if (status != 0 || (data != null && data.getBoolean(LayerService.MOD_SHADER_FAILED)))
                    android.widget.Toast.makeText(GameActivity.this, R.string.game_mod_shaders_unavailable, android.widget.Toast.LENGTH_LONG).show();
                modShaderOverlay = overlay;
                continueWithModShaders(status == 0 && data != null ? data.getString(LayerService.MOD_LIBRARY) : null);
            }
        };
        try {
            Intent intent = new Intent(this, LayerService.class)
                    .putExtra(LayerService.EXTRA_GAME, id)
                    .putExtra(LayerService.EXTRA_ROOT, LayerService.modCache(this, id).getPath())
                    .putExtra(LayerService.EXTRA_MOD_BASE, base == null ? null : base.getPath())
                    .putExtra(LayerService.EXTRA_MOD_OVERLAYS, overlay.isEmpty() ? new String[0] : overlay.split(":"))
                    .putExtra(LayerService.EXTRA_MOD_REPLY, reply);
            if (code) intent.putExtra(LayerService.EXTRA_CODE_MODS, mods.code.toArray(new String[0]))
                    .putExtra(LayerService.EXTRA_CODE_PACK, packDir.getPath())
                    .putExtra(LayerService.EXTRA_CODE_GAME, game.getPath());
            startService(intent);
        } catch (IllegalStateException | SecurityException e) {
            android.util.Log.w("nxnative", "Could not start mod preparation", e);
            reply.send(1, null);
        }
        return true;
    }

    private void continueWithModShaders(String library) {
        if (modShadersDialog == null) return;
        modShadersDialog.dismiss();
        modShadersDialog = null;
        modShadersChecked = true;
        modShaderLibrary = library;
        if (!isDestroyed() && !isFinishing()) start();
    }

    private void start() {
        String id = getIntent().getStringExtra("title_id"), name = getIntent().getStringExtra("name");
        bootName = name != null && !name.isEmpty() ? name : String.valueOf(id);
        // A program n > 0 of a game of several programs (ProgramSwitch: the game's own oe::ExecuteProgram) plays from the pack's p<n>/ folder, its own pack of that program's code
        int program = getIntent().getIntExtra("program", 0);
        File game = new File(getIntent().getStringExtra("game")), basePack = new File(getIntent().getStringExtra("pack"));
        File packDir = program > 0 ? new File(basePack, "p" + program) : basePack;
        File files = getExternalFilesDir(null);
        try {
            if (program > 0 && !new File(packDir, "pack.tsv").isFile()) throw new IOException("The pack has no program " + program + " (" + packDir + "): prepare the game again");
            Pack pack = Pack.read(packDir);
            String progId = program > 0 ? pack.titleId : id;   // that program's own title for its temporary files and shader library; the host, logs and save stay the game's
            String romfs = pack.romfsPath(game);   // a folder's RomFS folder, or <file>.nup:<selector>/romfs (NUP.md)
            if (romfs == null) throw new IOException(Nup.isNup(game) ? game.getName() + " has no " + pack.romfsSelector() + " with a RomFS" : "no RomFS in " + game);
            if (readinessHold(id)) return;   // after the pack's own checks (a missing pack says so first), before the save is locked or anything is written
            if (program == 0 && prepareModShaders(id, packDir, game, ModsUi.layers(this, id, pack.builds))) return;
            boolean enabled = ShaderLibs.layerCovers(id, Prefs.layerEnv(this, id));
            LayerPending.selfPackage = getPackageName();
            // Serialize cleanup across activity recreation. No save locks or
            // provider descriptors are held while the work is queued.
            layerWork.execute(() -> {
                try {
                    LaunchLayer prepared = new LaunchLayer(packDir, mkdirs(new File(files, "temp/" + progId)), progId, enabled);
                    ui.post(() -> {
                        if (isFinishing() || isDestroyed()) return;
                        launchPrepared(id, name, program, game, basePack, packDir, files, pack, progId, romfs, prepared);
                    });
                } catch (IOException | RuntimeException e) {
                    ui.post(() -> {
                        if (!isFinishing() && !isDestroyed()) fail(String.valueOf(e.getMessage()));
                    });
                }
            });
        } catch (IOException | RuntimeException e) {
            fail(String.valueOf(e.getMessage()));
        }
    }

    private static final java.util.concurrent.Executor layerWork = java.util.concurrent.Executors.newSingleThreadExecutor();

    private static final class LaunchLayer {
        final File directory, library, kept;
        final boolean enabled;
        final java.util.List<String> notes = new java.util.ArrayList<>();

        LaunchLayer(File packDir, File temp, String progId, boolean enabled) {
            this.enabled = enabled;
            directory = LayerDir.resolve(packDir, temp);
            if (LayerPending.clearStale(directory, System.currentTimeMillis())) notes.add("[nxlaunch] shader layer: the marker of a stopped build is removed");
            String layerTidy = LayerDir.tidy(directory, BuildConfig.NX_DMSH_VK_CHAIN);
            if (!layerTidy.isEmpty()) notes.add("[nxlaunch] shader layer: " + layerTidy);
            // Requests the library the host plays already has (one built on a computer moved into the pack, or Prepare finished since) are not built for nothing
            library = ShaderLibs.hostLibrary(packDir, progId, BuildConfig.NX_DMSH_VK_CHAIN, BuildConfig.NX_DMSH_VK_ABI, BuildConfig.NX_DMSH_VK_ABI_COMPAT);
            kept = library != null && ShaderLibs.kept(library) ? library : null;
            int dropped = enabled ? LayerGuard.dropCovered(directory, library, progId) : 0;
            if (dropped > 0) notes.add("[nxlaunch] shader layer: " + dropped + " requests the shader library already has are dropped");
        }
    }

    private void launchPrepared(String id, String name, int program, File game, File basePack, File packDir, File files,
                                Pack pack, String progId, String romfs, LaunchLayer prepared) {
        try {
            // A .nup used where it is (PickedNup): the host gets a descriptor of it, fd:<n>/<name>, wherever it would get the file's path (DM_ROMFS, the add-on links);
            // it stays open for this process's life, and the host duplicates it for each image it opens (nup_image.h)
            // A games folder's file read through the provider: its update or DLC may be a file beside it (Nup.companions), which gets a descriptor of its own
            java.util.Map<String, Integer> nupFds = new java.util.HashMap<>();
            if (PickedNup.is(this, game.getPath())) PickedNup.forHost(this, game.getPath(), nupFds);   // the game's own first: it says so when it cannot be opened
            int nupFd = nupFds.getOrDefault(game.getAbsolutePath(), -1);
            romfs = PickedNup.forHost(this, romfs, nupFds);
            // The user's lines, read first: the paths the launcher sets cannot be changed by them (guard), but the test app's env-<id>.txt may name a test save folder (one game's file only: a global DM_SAVE would point every game at one save)
            List<String> user = new ArrayList<>(guard(AdvancedSettings.lines(this, id, PROTECTED), "Advanced", false));   // Settings > Advanced and the game's Advanced switches: before env.txt, so its lines and the game's own win
            List<String> envTxt = guard(userEnv(new File(files, "env.txt")), "env.txt", false);
            user.addAll(envTxt);   // diagnostic switches (every game: never DM_SAVE) (DM_SVC=1, DM_FS=1, ...), as the iPhone's Documents/env.txt
            user.addAll(guard(LinkPlay.env(this, id), "Link Play", false));   // Game settings › Link Play (before the typed lines, which win)
            List<String> extra = guard(envLines(Prefs.gameEnv(this, id)), "the game's settings", false);
            user.addAll(extra);   // the game's own lines (its Game settings): after env.txt, so they win for this game
            List<String[]> fromFiles = new ArrayList<>();   // for the log's [adv] lines
            for (String l : envTxt) fromFiles.add(new String[] {l, "env.txt"});
            for (String l : extra) fromFiles.add(new String[] {l, "Extra environment"});   // one fixed word for the log, not the translated page name
            advNotes = AdvancedSettings.notes(this, id, PROTECTED, KNOWN_SWITCHES, fromFiles);
            user.addAll(guard(userEnv(new File(files, "env-" + id + ".txt")), "env-" + id + ".txt", testApp()));   // and env-<title ID>.txt (adb), the same for one game
            // the save is the application's: a program pack (a Switch 2 Edition's program 1, its pack.tsv's application row) keeps the game's save, as on the console;
            // its temp, logs and host are its own. So every start of it (the card's edition switch, a frontend, a shortcut) plays the same save
            if (testApp() && testSave == null) testSave = getIntent().getStringExtra("run_save");
            String saveId = pack.application.isEmpty() ? id : pack.application;
            File save = saveDir(files, game, saveId), temp = mkdirs(new File(files, "temp/" + progId)), root = mkdirs(new File(files, "root"));
            File control = null;
            try { control = packedControl(game, pack, temp); }
            catch (IOException e) { Native.note("[RED] control.nacp could not be read: " + e.getMessage()); }
            // The DLC links live in internal app storage: the external files folder is shared storage (FUSE), which refuses symbolic links (errno not yet confirmed on a phone; a refused link is now a [RED] line), so
            // every link failed there and no game saw its DLC (docs/reference/packing.md "DLC links in shared storage"). Their targets stay where they are
            File aoc = aocLinks(mkdirs(new File(getFilesDir(), "aoc/" + id)), game, pack, nupFds);
            File album = AlbumExport.dir(this, id);   // the host's album pictures (hle_album.c), copied into the gallery by AlbumExport
            Pack.removeDir(new File(files, "aoc/" + id));   // the folder earlier builds used (empty, or links on a device that took them)
            log = new File(LogProvider.dir(this), id + "-" + new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date()) + ".log");
            pruneLogs(id);
            ExitWatch.log(log);
            List<String> env = new ArrayList<>(List.of(
                    "DM_ROMFS=" + romfs, "DM_SAVE=" + save, "DM_TEMP=" + temp, "DM_ROOT=" + root, "DM_AOC_DIR=" + aoc, "DM_ALBUM_DIR=" + album,
                    "NX_HELD_SAVE_LOCK=" + android.os.Process.myPid() + ":" + SaveStore.lockFile(save),
                    "HOME=" + files, "TMPDIR=" + getCacheDir(), "DM_BUILD_COMMIT=" + BuildConfig.NX_COMMIT,
                    "DM_CTL=" + new File(files, "ctl.txt"), "NX_EXIT_RECORD=" + ExitWatch.record(this)));   // live control lines (android/TESTING.md "Live control", android/tools/nxctl.sh); DM_CTL= in env.txt turns it off
            if (control != null) env.add("DM_CONTROL_NACP=" + control);
            programEnv(id, program, env);   // DM_EXEC_OUT for every game (oe::ExecuteProgram, RequestToRelaunchApplication: ProgramSwitch), and the program this start is
            layerRoot = prepared.directory;
            runLayer = prepared.enabled;
            runLibrary = prepared.library != null;
            runKept = prepared.kept;
            unknownNotes.addAll(prepared.notes);
            if (LayerDir.inPack(layerRoot, temp)) env.add("DM_VK_LAYER_DIR=" + layerRoot);
            seedDump = runLayer && !runLibrary ? game.getPath() : null; seedVersion = pack.version; seedPack = packDir.getPath();
            env.add(0, "NX_BUILD_TAG=" + Prefs.buildTag(this) + " \u00b7 signer " + Prefs.signerId(this));   // nxlaunch.c writes it as the log's first line; the signer says which key signed the APK (Signer)
            File bcat = AppStorage.bcat(this, id);
            if (bcatLock == null) bcatLock = SaveStore.tryLock(bcat);
            if (bcatLock == null) throw new IOException(Tx.s(R.string.bcat_launch_busy));
            PackZip.recover(bcat);
            File bundledBcat = new File(packDir, "bcat");
            addPackBcat(bundledBcat, bcat);
            if (bcat.isDirectory()) env.add("DM_BCAT_DIR=" + bcat);
            File hosts = new File(packDir, "online_hosts.txt");
            File replies = new File(packDir, "online_http.tsv");
            if (hosts.isFile() && hosts.length() <= 1024 && replies.isFile()) {
                String names = new String(Files.readAllBytes(hosts.toPath()), StandardCharsets.US_ASCII).trim();
                if (names.matches("[A-Za-z0-9.-]+(,[A-Za-z0-9.-]+)*")) {
                    env.add("DM_ONLINE_HOSTS=" + names);
                    env.add("DM_ONLINE_HTTP=" + replies.getPath());
                }
            }

            // Only use sibling packs published by this root pack. An older Prepare can leave extra directories.
            Pack rootPack = program == 0 ? pack : Pack.read(basePack);
            Map<Integer, String> programRomfs = rootPack.romfsProgramPaths(game);
            if (program > 0) {
                programRomfs.putAll(pack.romfsProgramPaths(game));
                if (!programRomfs.containsKey(0) && rootPack.titleId.endsWith("00"))
                    programRomfs.put(0, rootPack.romfsPath(game));
            }
            long activeId = Long.parseUnsignedLong(progId, 16);
            for (int i : rootPack.siblingPrograms(program)) {
                File siblingDir = i == 0 ? basePack : new File(basePack, "p" + i);
                if (!new File(siblingDir, "pack.tsv").isFile()) continue;
                Pack sibling;
                try { sibling = i == 0 ? rootPack : Pack.read(siblingDir); }
                catch (IOException ignored) { continue; }
                if (sibling.program != i || !sibling.titleId.matches("[0-9A-F]{16}")) continue;
                long siblingId = Long.parseUnsignedLong(sibling.titleId, 16);
                if ((siblingId & 0x00ffffffffffff00L) != (activeId & 0x00ffffffffffff00L)
                        || (siblingId & 0xffL) != i) continue;
                if (!programRomfs.containsKey(i)) {
                    String path = sibling.romfsPath(game);
                    if (path != null) programRomfs.put(i, path);
                }
                if (programRomfs.get(i) == null) continue;
                File library = ShaderLibs.hostLibrary(siblingDir, sibling.titleId, BuildConfig.NX_DMSH_VK_CHAIN,
                        BuildConfig.NX_DMSH_VK_ABI, BuildConfig.NX_DMSH_VK_ABI_COMPAT);
                if (library != null) env.add("DM_VK_SIBLING_SHLIB_" + i + "=" + sibling.titleId + "\t" + library.getPath());
            }
            for (Map.Entry<Integer, String> e : programRomfs.entrySet())
                if (e.getValue() != null)
                    env.add("DM_ROMFS_PROGRAM_" + e.getKey() + "=" + PickedNup.forHost(this, e.getValue(), nupFds));
            try (java.io.InputStream fin = getAssets().open(GameFonts.ASSET)) {   // the shared-font stand-in (dm/third_party/fonts): the host serves it instead of the phone's own fonts; a DM_FONT_DIR line of the user's comes later and wins
                File fontDir = new File(getFilesDir(), "fonts");
                GameFonts.place(fontDir, GameFonts.STANDARD, Streams.readAll(fin));
                env.add(GameFonts.envLine(fontDir));
            } catch (IOException e) { unknownNotes.add("[nxlaunch] the shared font stand-in is not placed (" + e.getMessage() + "): the host uses the phone's own fonts"); }
            try (java.io.InputStream fin = getAssets().open(GameFonts.EXT_ASSET)) {   // the button icons in game text (shared-font type 5: hle_sdk16.c), in the same folder; without it they draw as '?'
                GameFonts.place(new File(getFilesDir(), "fonts"), GameFonts.EXT, Streams.readAll(fin));
            } catch (java.io.FileNotFoundException e) {   // an APK built without fontTools: the host's [YELLOW] line says so
            } catch (IOException e) { unknownNotes.add("[nxlaunch] the button-icon font is not placed (" + e.getMessage() + "): button icons in game text draw as '?'"); }
            String gpuNote = settingsEnv(id, packDir(), env, user);
            cheatsEnv(id, pack, packDir, env);
            // The 3D scene (Game settings › Resolution, ResPresets; Advanced › 3D scene, SceneRes): the chosen RomFS overlay in the pack, made by the pack step from the player's files,
            // or the chosen game arguments (scene_arg); a DM_ROMFS_OVERLAY or DM_GAME_ARGS_ADD line of the user's comes later and wins
            Profile sceneProf = Profile.of(id);
            List<SceneRes.Preset> scenes = SceneRes.presets(sceneProf);
            List<ResPresets.Preset> resPresets = ResPresets.presets(sceneProf);
            String sceneNote = null;
            String sceneName = Prefs.startScene(this, id);
            ResPresets.Preset rp = ResPresets.of(resPresets, sceneName);
            if (rp != null) {   // a preset with a scene of its own: its overlay is named by its id
                File ov = SceneRes.overlay(pack.scenes, packDir, rp.id);
                if (ov != null) env.add(SceneRes.envLine(ov));
                sceneNote = SceneRes.note(rp.id, rp.label + " \u00b7 " + rp.detail(), ov);
            } else if (!scenes.isEmpty()) {   // an overlay (scene_scale), or game arguments the engine takes (scene_arg: DM_GAME_ARGS_ADD, nothing in the pack)
                File ov = SceneRes.overlay(scenes, pack.scenes, packDir, sceneName);
                if (ov != null) env.add(SceneRes.envLine(ov));
                String argLine = SceneRes.argLine(scenes, sceneName);
                if (argLine != null) env.add(argLine);
                sceneNote = SceneRes.note(scenes, sceneName, ov);
            }
            // The UI at the picture's shape (pack_android.py ui_overlay): the game's widgets re-anchored for a shape other than 16:9, a RomFS overlay made from the player's files
            String uiOverlay = Pack.uiOverlay(pack, packDir, env);
            if (uiOverlay != null) Mods.addTo(env, uiOverlay);
            Mods.Layers modLayers = ModsUi.layers(this, id, pack.builds);
            String mods = modLayers.overlay();
            modLayers.addDlc(env);
            Mods.addTo(env, mods);   // the player's mods (Game settings › Mods), after the Resolution choice's overlay; a DM_ROMFS_OVERLAY line of the user's comes later and wins
            String resNote = resPresets.isEmpty() ? null   // the choice in force, for the log: which preset (or Advanced), and the window and scene it gave
                    : "[nxlaunch] resolution " + Prefs.resolutionChoice(this, id) + (Prefs.resPreset(this, id).isEmpty() ? " (nothing chosen: the earlier settings' match or the default)" : "")
                    + ": window " + Prefs.startWindow(this, id) + ", scene " + (sceneName.isEmpty() ? "the game's own palette" : sceneName);
            pinStart();   // Use fast cores (Game settings, Settings)
            skipStart();
            prepareStart();   // the compiling-shaders screen (PrepareScreen)
            layerStart();
            // DM_TEST_CRASH (a test crash, ExitWatch): the test app only
            if (!testApp() && user.removeIf(kv -> kv.startsWith("DM_TEST_CRASH="))) unknownNotes.add("[nxlaunch] DM_TEST_CRASH not taken: the test app only");
            for (int i = 0; i < user.size(); i++) {
                if (user.get(i).equals("DM_VK_GUEST_CAPTURE=1")) {
                    File capture = new File(files, "captures/" + progId + "/guest-vulkan");
                    Files.createDirectories(capture.toPath());
                    user.set(i, "DM_VK_GUEST_CAPTURE=" + capture.getPath());
                }
            }
            if (modShaderLibrary != null && mods.equals(modShaderOverlay) &&
                    user.stream().noneMatch(kv -> kv.startsWith("DM_ROMFS_OVERLAY=")))
                env.add("DM_VK_MOD_SHLIB=" + modShaderLibrary);
            int userFrom = env.size();   // the player's lines, for the log's env echo (AdvancedSettings.envEcho)
            env.addAll(user);
            int userTo = env.size();
            List<String> unknown = Readiness.unknownSwitches(user, KNOWN_SWITCHES);
            for (int u = 0; u < unknown.size(); u++) {   // the log gets no key text (unknownLogLine); the toast, on the player's own screen, names the key
                String k = unknown.get(u), from = switchFrom(k, files, id);
                if (unknownToast == null && unknownNotes.isEmpty()) unknownToast = Readiness.unknownLine(k, from, KNOWN_SWITCHES);
                unknownNotes.add(Readiness.unknownLogLine(k, u + 1, from, KNOWN_SWITCHES));
            }
            boolean stretch = false, touchMouseEnv = false;
            String testCrash = null;
            int picSize = PictureFit.SIZE_MAX;
            float picAspect = 16f / 9f;
            String ctl = null;
            runDriverLine = null;
            for (String kv : env) {   // the last line wins, as for the host
                if (kv.startsWith("DM_VK_DRIVER=")) runDriverLine = kv;
                if (kv.startsWith("DM_OVERLAY=")) overlayEnv = !kv.substring(11).trim().equals("0");
                if (kv.startsWith("DM_SECOND_SCREEN=")) secondScreenMode = SecondScreenPolicy.parse(kv.substring(17).trim());
                if (kv.startsWith("DM_VK_STRETCH=")) stretch = envOn(kv.substring(14));
                if (kv.startsWith("DM_VK_PICTURE_SIZE=")) picSize = PictureFit.size((int) envNum(kv.substring(19)));
                if (kv.startsWith("DM_VK_PICTURE_ASPECT=")) {   // w:h, as the present reads it
                    String[] wh = kv.substring(21).trim().split(":");
                    try { if (wh.length == 2 && Integer.parseInt(wh[0]) > 0 && Integer.parseInt(wh[1]) > 0) picAspect = Integer.parseInt(wh[0]) / (float) Integer.parseInt(wh[1]); } catch (NumberFormatException e) { /* the present ignores it too */ }
                }
                if (kv.startsWith("DM_CTL=")) ctl = kv.substring(7).trim();
                if (kv.startsWith("DM_TEST_CRASH=")) testCrash = kv.substring(14).trim();
                if (kv.startsWith("DM_TOUCH_MOUSE=")) touchMouseEnv = kv.substring(15).trim().equals("1");   // as the host reads it: exactly 1
            }
            if (touchMouseEnv) controls.forceMouse();   // the host's mouse is on for the whole run: the controls are not drawn
            runCtl = ctl == null || ctl.isEmpty() ? null : ctl;
            controls.setAspect(picAspect);
            controls.setPicture(runStretch = stretch, runPictureSize = picSize);
            if (program == 0 && (!modLayers.code.equals(approvedMods == null ? java.util.Collections.emptyList() : approvedMods)
                    || (modCodeDir != null && env.stream().anyMatch(line -> line.startsWith("DM_PATCH_VARIANT=") && !line.endsWith("=")))))
                throw new IOException(Tx.s(R.string.game_mod_code_failed));
            String[] args = {"nxhost", program == 0 && modCodeDir != null ? modCodeDir : packDir.getPath()};
            int r = Native.start(args, env.toArray(new String[0]), AdvancedSettings.envEcho(this, KNOWN_SWITCHES, env, userFrom, userTo), log.getPath(), files.getPath());
            if (r != 0) throw new IOException("the host did not start (" + r + Native.startError(r) + ")");
            syncGameMode();
            AlbumExport.watch(this, album, bootName, id);   // pictures the game saves to the console album go to the gallery (Pictures/<app>/<game>)
            // Rumble (Game settings, Settings) once the host has its environment and the log (Native.start): its DM_RUMBLE / DM_RUMBLE_GAIN are read then, and the
            // setup lines reach the game's log. Pads registered before get their vibrator now
            if (Prefs.rumble(this, id)) { rumble = new Rumble(this); if (!rumble.start()) rumble = null; else for (int p : pads) rumble.route(p); }
            // Whether this game picks its own frame rate (the host's cap status: no rate it can hold), remembered for its Game settings, which then offer no cap.
            // Read once the game has run a while (the host finds the game's limiter after it starts); the in-game panel updates it too
            ui.postDelayed(this::noteOwnRate, 30000);
            hostRunning = true;
            if (autoMode) Native.note("Auto display " + panelWidth + "x" + panelHeight + (startMode == 0 ? " handheld" : " docked"));
            ProgramSwitch.screen = this;   // a program switch of the game goes through this screen (programHandoff)
            runIntent = new Intent(getIntent());
            if ("java".equals(testCrash)) { Native.note("[RED] DM_TEST_CRASH=java: an exception on the main thread in 10 s"); ExitWatch.testCrash(ui); }   // =native: nxlaunch.c
            if (readinessLine != null) Native.note(readinessLine + (triedAnyway ? "; the player chose Try anyway" : ""));   // the readiness check (readinessHold)
            Native.note("[nxlaunch] game: " + game + (nupFd >= 0 ? " (" + Nup.word(game) + " used where it is, descriptor " + nupFd + ")" : Nup.isNup(game) ? " (" + Nup.word(game) + ")" : " (folder)") + ", DM_ROMFS " + romfs
                    + ", pack " + packDir);
            Native.note("[nxlaunch] save: " + save + " (" + saveHow + ")" + (saveNote != null ? "; " + saveNote : ""));
            if (cheatNote != null) Native.note(cheatNote);
            Native.note("nxnative " + BuildConfig.VERSION_NAME + " (" + BuildConfig.NX_COMMIT + ")" + BuildKind.logNote(Prefs.buildKind()) + ", host libnxhost.so;" + " " + name + " " + id + " version " + pack.version);
            if (ExperimentalGames.contains(id)) Native.note("experimental profile " + id);
            Native.note("device " + Build.MANUFACTURER + " " + Build.MODEL + ", Android " + Build.VERSION.RELEASE + " (SDK " + Build.VERSION.SDK_INT + "), " + Build.SUPPORTED_ABIS[0]
                    + "; game " + game + "; pack " + packDir);
            if (envProblem != null) Native.note("[RED] env.txt: " + envProblem);
            if (aocLine != null) Native.note(aocLine);
            for (String n : aocProblems) Native.note(n);
            if (readinessEnv > 0) Native.note("[nxlaunch] readiness check: ran with the game's " + readinessEnv + " environment lines (all but the paths), set before the GPU driver's first device");
            for (String n : unknownNotes) Native.note(n);
            if (!unknownNotes.isEmpty()) android.widget.Toast.makeText(this, (unknownToast != null ? unknownToast : unknownNotes.get(0)).replace("[RED] ", "").replace("[nxlaunch] ", ""), android.widget.Toast.LENGTH_LONG).show();
            if (!refused.isEmpty()) {
                String msg = "not taken: " + String.join(", ", refused) + ": the launcher sets the game's paths (DM_SAVE, DM_ROMFS, DM_TEMP, DM_ROOT, DM_AOC_DIR, DM_ALBUM_DIR, DM_VK_LAYER_DIR, HOME)"
                        + (testApp() ? "; DM_SAVE is taken from env-<title ID>.txt only" : "");
                Native.note("[RED] env: " + msg);
                android.widget.Toast.makeText(this, Tx.s(R.string.game_environment_lines, msg), android.widget.Toast.LENGTH_LONG).show();
            }
            if (testSave != null) Native.note("[nxlaunch] test app: run save " + testSave);
            if (programNote != null) Native.note(programNote);
            if (getIntent().getStringExtra("note") != null) notice(getIntent().getStringExtra("note"));   // why the program before could not run (ProgramSwitch): the host's note
            Native.note("frame generation: " + (Lsfg.on(this, titleId()) ? "on, " + (Lsfg.nativeFg(this, titleId()) ? "Native FG" : "LSFG") : "off") + (Lsfg.own(this, titleId()) ? " (this game's own setting)" : " (Settings' default)") + "; " + Lsfg.note);
            if (Prefs.ramSaverLevel(this, id) == 2) Native.note("RAM saver: Strong (DM_VK_RAM_SAVER=2); frame generation " + (Lsfg.on(this, titleId()) ? "on" : "off"));
            if (NxApp.cwdNote != null) Native.note(NxApp.cwdNote);
            for (String n : pvrNotes) Native.note(n);
            Native.note(gpuNote + " (picked in the launcher; a DM_VK_DRIVER line in env.txt wins, the host's [vk] driver line says which ran)");
            Native.note(Recommend.logLine(Prefs.recStates(this, id)));   // each recommended setting with its value and source (yours / recommended / default); env.txt lines come later and win
            if (Prefs.highRate(id) && Prefs.limited(id)) {   // what the frame limit list came from: the main display's modes and Android's peak refresh setting (Prefs.maxHz)
                float[] modes = Lsfg.panelModes(this); float peak = Lsfg.peakHz(this); int eff = Prefs.effectivePaceCap(this, id), saved = Prefs.paceCap(this, id);
                Native.note(String.format(Locale.ROOT, "[nxlaunch] frame limit %d fps (saved %d): the main display's fastest mode %d Hz, Android's peak refresh setting %.2f Hz (0: unset or not readable), so limits up to %d Hz",
                        eff <= 0 ? 60 : eff, saved <= 0 ? 60 : saved, PanelRates.maxHz(modes, 0f), peak, PanelRates.maxHz(modes, peak)));
            }
            if (resNote != null) Native.note(resNote);
            if (shapeNote != null) Native.note(shapeNote);
            for (String n : advNotes) Native.note(n);
            if (sceneNote != null) Native.note(sceneNote);
            input = Native.hasInput();
            started = true;
            hostSetup();
            if (fullLog()) overlay.setText(Tx.s(R.string.game_name_starting_log, name, log)); else { overlay.setVisibility(View.GONE); startShow(); }
            ui.postDelayed(this::tail, 500);
            ui.postDelayed(this::fpsTick, 500);
        } catch (IOException | RuntimeException e) {
            fail(String.valueOf(e.getMessage()));
        }
    }

    /** Native.start returned 0 in this process: the game runs (until the process ends), and a new screen attaches to it instead of starting it */
    private static boolean hostRunning;
    /** The intent of the screen that started the host: a screen created in this process for another game shows this one instead (RunGuard) */
    private static Intent runIntent;
    /** The run's DM_VK_STRETCH (Game settings › Display, the in-game panel) and DM_VK_PICTURE_SIZE, as the host has them now, for a screen that attaches to the running game */
    private static boolean runStretch;
    private static int runPictureSize = PictureFit.SIZE_MAX;
    /** The run's live control file (DM_CTL), null when an env line turned it off: the in-game panel's changes then apply at the next start */
    private static String runCtl;
    /** A numeric switch's value as the host reads it: a number other than 0 is on */
    static boolean envOn(String v) { return envNum(v) != 0; }
    static double envNum(String v) { try { return Double.parseDouble(v.trim()); } catch (NumberFormatException e) { return 0; } }

    /**
     * The in-game panel's Shaders section (SidePanel › General), only for a game the layer covers (a Switch 2 title): the switch's value and the status line, which is the label's own state
     * (LayerWatch) in words (LayerStatus.panelLine). The switch is Prefs.layerBuild, which the host reads at its start only
     */
    boolean layerShown() { return ShaderLibs.layerCovers(titleId(), null); }
    String layerLine() {
        if (layer == null || !runLayer) return LayerStatus.panelLine(false, runLibrary, 0, 0, null, false);
        return LayerStatus.panelLine(true, runLibrary, layer.built(), layer.pending(), layer.pausedReason(), layer.gaveUp());
    }

    /** Whether the running game takes live switches (DM_CTL): the in-game panel says "applies at the next start" otherwise */
    boolean live() { return hostRunning && runCtl != null; }
    boolean runStretch() { return runStretch; }
    int runPictureSize() { return runPictureSize; }

    /**
     * The in-game panel's Picture rows: Fit / Stretch and the picture size, kept for this game's next start and sent to the running game as live control lines
     * (DM_CTL, read within 100 ms and applied at the next present: vka_present.c), while the touch mapping takes the same rectangle at once (PictureFit.rect).
     * Without a live control file only the next start changes.
     */
    void picture(boolean stretch, int sizePct) {
        String id = titleId();
        int sz = PictureFit.size(sizePct);
        Prefs.stretch(this, id, stretch);
        Prefs.pictureSize(this, id, sz);
        if (!live()) return;
        try (java.io.FileWriter w = new java.io.FileWriter(runCtl, true)) {
            w.write("env DM_VK_STRETCH=" + (stretch ? 1 : 0) + "\nenv DM_VK_PICTURE_SIZE=" + sz + "\n");
        } catch (IOException e) { Native.note("[RED] picture: the setting could not be sent to the game (" + e.getMessage() + "); it applies at the next start"); return; }
        if (stretch != runStretch || sz != runPictureSize) Native.note("picture: " + (stretch ? "stretched" : "fitted") + " at " + sz + " % (the in-game panel)");
        runStretch = stretch; runPictureSize = sz;
        controls.setPicture(stretch, sz);
    }

    /**
     * The in-game panel's Rumble: kept for this game (the same setting as Game settings › Rumble) and applied at once. Off mutes the listener (the host's listener is
     * set once a process: Native.setRumbleListener), on unmutes it, or starts it when the game started with rumble off
     */
    void rumble(boolean on) {
        Prefs.rumble(this, titleId(), on);
        if (!started) return;
        if (rumble == null && on) {
            Rumble r = new Rumble(this);
            if (r.start()) { rumble = r; for (int p : pads) r.route(p); }
        }
        if (rumble != null) { rumble.mute(!on); Native.note("rumble: " + (on ? "on" : "off") + " (the in-game panel)"); }
    }

    /** The in-game panel's Player 1 choice: the gamepads connected, the one on player 1 (null: none) */
    java.util.List<PadOrder.Pad> gamepads() { return order != null ? order.known() : java.util.Collections.emptyList(); }
    PadOrder.Pad playerOne() { return order != null ? order.first() : null; }
    /** Player 1: this device from now on and at later starts (a descriptor; "" = automatic, PadOrder) */
    void choosePlayerOne(String key) {
        Prefs.padFirst(this, key);
        if (order == null) return;
        order.choose(key);
        PadOrder.Pad one = order.first();
        Native.note("input: player 1 " + (key.isEmpty() ? "automatic" : "chosen") + " (the in-game panel): " + (one != null ? one.name : "no gamepad"));
    }

    /** The in-game panel's Button mapping shortcut: this game as Game settings sees it */
    Game game() {
        android.content.Intent i = getIntent();
        return new Game(titleId(), String.valueOf(i.getStringExtra("name")), String.valueOf(i.getStringExtra("game")), String.valueOf(i.getStringExtra("pack")));
    }

    /**
     * This screen takes over the running game's window (the activity was created again while the game runs). Nothing of start() runs: the save is locked and in use
     * by the host (its recovery must not run beside the host's commits), the DLC links and the log are the first screen's
     */
    private void attach() {
        Native.note("the game's screen opened again; the running game carries on");
        ProgramSwitch.screen = this;   // a program switch goes through the screen that shows
        log = null;   // the run's log is the first screen's; this one shows no log
        overlay.setVisibility(View.GONE);
        input = Native.hasInput();
        started = true;
        controls.setPicture(runStretch, runPictureSize);
        hostSetup();
        // The host is still stopped (the screen that went sent onStop; nothing runs before onStart). It stays paused when it was (the in-game panel's Pause, or a return
        // not yet continued), and is paused when pause-on-return is on, as a return from the background is: the overlay shows whenever the host is paused, a tap continues
        int hostPaused = Native.paused();
        if (hostPaused < 0) Native.lifecycle(5);   // a host without nxhost_paused: its pause is not known, so it is continued and paused again by the setting alone
        // Pause-on-return only after a real trip to the background: a screen recreated while it showed (a wallpaper colour or theme change) does not pause the game
        if (hostPaused == 1 || hostInBackground && Prefs.pauseOnReturn(this, titleId())) { paused = true; Native.lifecycle(4); pausedView.setVisibility(View.VISIBLE); }
        ui.postDelayed(this::fpsTick, 500);
        pinStart();
        skipStart();
        prepareStart();   // the compiling-shaders screen (PrepareScreen)
        layerStart();
    }

    /** The game's screen was stopped (the game in the background) and not started again; a stop for a configuration change is no trip to the background */
    private static boolean hostInBackground;

    /**
     * A start that cannot go on: the reason, then the activity and its process end, as Stop does. A failed start must not leave an idle :game process: it would hold
     * this game's host (the next Play of another game would land in it, Native.load) and the save's lock
     */
    private void fail(String why) {
        Ui.gameDialog(this).setTitle(Tx.s(R.string.err_cannot_start_name, getIntent().getStringExtra("name"))).setMessage(why)
                .setPositiveButton(android.R.string.ok, (d, w) -> end()).setCancelable(false).show();
    }

    void end() {
        ExitWatch.stopped();   // first, as before: the launcher never takes this end for an unexpected one
        if (switching) return;
        ExitRequest.then(() -> {
            backToFrontend();
            finishAndRemoveTask();
            endProcess();
        });
    }

    // ---- Programs of one game (ProgramSwitch): DM_EXEC_OUT for every game, and for a start the game's own oe::ExecuteProgram asked for, the program, its parameters and the one before ----
    private String programNote;   // the log line of this start's program
    private boolean switching;   // the host hands over to another program: it ends the process itself (its graceful exit), the screen's end does not kill it

    private void programEnv(String id, int program, List<String> env) {
        File rec = ProgramSwitch.record(this, id);
        if (rec.isFile() && !rec.delete()) Native.note("[RED] program switch: an old " + rec + " could not be removed");
        env.add("DM_EXEC_OUT=" + rec);
        android.content.Intent i = getIntent();
        if (program > 0) env.add("DM_PROGRAM=" + program);
        String lp = i.getStringExtra("launch_param");
        boolean relaunch = i.getBooleanExtra("relaunch", false);
        int prev = i.getIntExtra("prev_program", -1);
        if (relaunch) env.add("DM_RELAUNCH=1");
        else if (i.hasExtra("prev_program") && prev >= 0) {
            env.add("DM_PREV_PROGRAM=" + prev);
            String users = i.getStringExtra("open_users");
            if (users != null && users.matches("[0-9a-f]{1,2}")) env.add("DM_OPEN_USERS=" + users);
            if (lp != null && !lp.isEmpty()) env.add("DM_LAUNCH_PARAM=" + lp);
        }
        if (program > 0 || i.hasExtra("prev_program") || relaunch) {
            String note = i.getStringExtra("note");
            programNote = "[nxlaunch] program switch: program " + program + (relaunch ? " (the game started itself again)" : i.hasExtra("prev_program") ? " started by program " + prev : "")
                    + (lp != null && !lp.isEmpty() ? ", launch parameters " + new File(lp).length() + " bytes" : "") + (note != null ? "; the program before ended: " + note : "");
        }
    }

    /**
     * The host hands over to program index (ProgramSwitch.handoff, on the UI thread; the host ends when this returns): the parameters out of the host's record, the request
     * for Home, then Home starts and this screen goes. The host's own graceful exit ends the process, so the save's commits finish; Home starts the program once it is gone
     */
    void programHandoff(int index, int prev, int users, String note) {
        String id = titleId();
        android.content.Intent i = getIntent();
        byte[] rec = null;
        try { rec = java.nio.file.Files.readAllBytes(ProgramSwitch.record(this, id).toPath()); }
        catch (IOException e) { Native.note("[RED] program switch: the host's record could not be read (" + e.getMessage() + "): program " + index + " starts without parameters"); }
        File pf = ProgramSwitch.param(this, id);
        byte[] par = ProgramSwitch.params(rec, index);
        try { java.nio.file.Files.write(pf.toPath(), par); }
        catch (IOException e) { Native.note("[RED] program switch: the launch parameters could not be written (" + e.getMessage() + ")"); }
        java.util.Map<String, String> req = new java.util.LinkedHashMap<>();
        req.put("title_id", id); req.put("name", String.valueOf(i.getStringExtra("name"))); req.put("game", i.getStringExtra("game")); req.put("pack", i.getStringExtra("pack"));
        req.put("program", String.valueOf(index)); req.put("prev", String.valueOf(prev)); req.put("relaunch", prev < 0 ? "1" : "0");
        req.put("param", prev < 0 ? "" : pf.getPath()); req.put("frontend", i.getBooleanExtra("frontend", false) ? "1" : "0");
        if (prev >= 0 && users > 0 && users < 256) req.put("open_users", Integer.toHexString(users));
        if (note != null) req.put("note", note);
        req.put("pid", String.valueOf(android.os.Process.myPid())); req.put("time", String.valueOf(System.currentTimeMillis()));
        try { java.nio.file.Files.write(ProgramSwitch.request(this).toPath(), ProgramSwitch.format(req).getBytes(java.nio.charset.StandardCharsets.UTF_8)); }
        catch (IOException e) { Native.note("[RED] program switch: the request could not be written (" + e.getMessage() + "): the game ends"); return; }
        Native.note("[nxlaunch] program switch: program " + index + (prev < 0 ? " (relaunch)" : ", " + par.length + " bytes of launch parameters") + "; Home starts it once this process has ended");
        ExitWatch.stopped();   // an end the game asked for: no notice
        switching = true;
        startActivity(new android.content.Intent(this, MainActivity.class).addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK).putExtra(ProgramSwitch.EXTRA, true));
        finishAndRemoveTask();
    }

    /** Stop (the in-game panel): as the player asked, the game ends with its screen */
    void stop() {
        Native.note("stopped by the user");
        end();
    }

    /**
     * The game ends with its screen: end() (Stop, Back at a start that cannot go on) and onDestroy of a screen that goes for good (RunGuard.endsProcess: any
     * other finish, such as its task removed from Recents or a system finish). The process ends as Stop always ended it, so no host runs on without a screen
     * (holding the save's lock and its memory, and catching the next Play of another game: Native.load refuses it). Saves are as safe as at Stop: each commit is
     * journaled by the host (plat_android.c) and recovered at the next start (SaveStore.recover). Home's card comes back to Recents (GameReturn.homeInRecents)
     * for a frontend's game, whose end shows no Home to do it. ExitRequest coalesces end() and onDestroy
     */
    private void endProcess() {
        ExitWatch.stopped();   // once per process: the player's end, not one to tell as unexpected
        GameReturn.homeInRecents(this, true);
        // On its own handler: onDestroy clears ui's callbacks. The delay lets Android take the finish first, as end() always did
        new Handler(Looper.getMainLooper()).postDelayed(() -> android.os.Process.killProcess(android.os.Process.myPid()), 300);
    }

    /** A game a frontend started (FrontendLaunch): the app's task goes behind the frontend, so its stop shows the frontend, not Home */
    void backToFrontend() { if (getIntent().getBooleanExtra("frontend", false)) moveTaskToBack(true); }

    /**
     * The screen goes (Stop, or Android recreating the activity while the game runs, which then attaches a new one): what hostSetup registered is let go, and the
     * overlay and log loops stop, so a screen created again does not double them (two deviceAdded per pad, two route resets per change) or keep this one alive.
     * A screen recreated leaves the game as it is (onStop has suspended it); a screen that goes for good ends the process (endProcess)
     */
    private Runnable lsfgFollow;   // stops Lsfg.follow (frame generation's choices following the screen while the game runs)

    @Override protected void onDestroy() {
        if (modShadersDialog != null) { modShadersDialog.dismiss(); modShadersDialog = null; }
        stopFollowingMotionRotation();
        if (lsfgFollow != null) { lsfgFollow.run(); lsfgFollow = null; }
        if (layer != null) { layer.stop(); layer = null; }
        if (isFinishing()) SecondScreenActivity.close();
        TextInput.gone(this);
        UserPicker.gone(this);
        CtrlScreen.gone(this);
        ui.removeCallbacksAndMessages(null);
        if (rumble != null) rumble.stopAll();
        if (padMotion != null) { padMotion.release(); padMotion = null; }
        if (inputManager != null) inputManager.unregisterInputDeviceListener(this);
        if (audio != null) {
            if (focus != null) audio.abandonAudioFocusRequest(focus);
            if (route != null) { audio.unregisterAudioDeviceCallback(route); route = null; }
        }
        boolean ends = RunGuard.endsProcess(isFinishing(), isChangingConfigurations()) && !switching;   // a program switch: the host ends the process with its graceful exit
        super.onDestroy();
        if (ends) ExitRequest.then(this::endProcess);
    }

    /**
     * The other screen (SecondScreenActivity) got the focus (its start, a touch on it): the game's screen takes it back, so a controller's keys come here and the
     * game is the top resumed activity. A start of this activity on its own display brings its task forward; onNewIntent sees no title_id and does nothing
     */
    void takeFocus() {
        if (!resumedNow) return;   // paused or stopped: Home pauses the game at once and stops it about 0.5 s later, so a start here would bring it forward again
        Display d = getDisplay();
        if (d == null) return;
        try {
            startActivity(new android.content.Intent(this, GameActivity.class).addFlags(android.content.Intent.FLAG_ACTIVITY_NO_ANIMATION),
                    android.app.ActivityOptions.makeBasic().setLaunchDisplayId(d.getDisplayId()).toBundle());
        } catch (RuntimeException e) { Native.note("[RED] second screen: the game's screen could not take the focus back: " + e); }
    }

    /** Play on another game while this one runs reaches this activity (singleTask, the same :game process): this game stays, and the user is told to stop it first */
    @Override protected void onNewIntent(android.content.Intent i) {
        super.onNewIntent(i);
        String want = i.getStringExtra("title_id"), have = getIntent().getStringExtra("title_id");
        if (want == null || want.equals(have)) return;
        otherRunning(i);
    }

    /** Another game asked for (i) while this one runs: this game stays, and the user is told to stop it first */
    private void otherRunning(Intent i) {
        Ui.gameDialog(this).setTitle(Tx.s(R.string.err_name_is_running, getIntent().getStringExtra("name")))
                .setMessage(Tx.s(R.string.err_stop_it_first_then_start, i.getStringExtra("name")))
                .setPositiveButton(android.R.string.ok, null).show();
    }

    // ---- The save's lock (SaveStore.Lock on <save>.lock): taken before the save is recovered and kept while this process lives, so a backup or restore of this save
    // never runs beside the game (SaveUi asks SaveStore.inUse); the process ending releases it ----
    private static SaveStore.Lock saveLock;
    private static File saveLocked;

    private static synchronized void holdLock(File save) throws IOException {
        if (saveLock != null && SaveStore.same(saveLocked, save)) return;   // this process holds it already (the game's screen opened again)
        SaveStore.Lock l = SaveStore.tryLock(save);
        if (l == null) throw new IOException("The save " + save + " is in use: a backup or restore of it is working. Try again when it is done.");
        if (saveLock != null) saveLock.close();
        saveLock = l;
        saveLocked = save;
    }

    private static void addPackBcat(File source, File destination) throws IOException {
        File[] entries = source.listFiles();
        if (entries == null) return;
        Files.createDirectories(destination.toPath());
        for (File entry : entries) {
            File target = new File(destination, entry.getName());
            if (Files.isSymbolicLink(entry.toPath()) || Files.isSymbolicLink(target.toPath())) continue;
            if (entry.isDirectory()) {
                if (!target.exists() || target.isDirectory()) addPackBcat(entry, target);
            } else if (entry.isFile() && !target.exists()) {
                File temp = File.createTempFile("bcat-seed-", ".tmp", destination);
                try {
                    Files.copy(entry.toPath(), temp.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
                    Files.move(temp.toPath(), target.toPath());
                } finally {
                    Files.deleteIfExists(temp.toPath());
                }
            }
        }
    }

    /** Environment keys only the launcher sets: a line of env.txt, env-<id>.txt or the game's own lines that names one is refused (DM_SAVE: see allowSave) */
    static final java.util.Set<String> PROTECTED = new java.util.HashSet<>(java.util.Arrays.asList("DM_SAVE", "DM_ROMFS", "DM_CONTROL_NACP", "DM_TEMP", "DM_ROOT", "DM_AOC_DIR", "DM_ALBUM_DIR", "DM_VK_LAYER_DIR", "NX_HELD_SAVE_LOCK", "HOME"));
    private final List<String> refused = new ArrayList<>();
    private String testSave;   // DM_SAVE from env-<id>.txt in the test app: a test run's own save folder (a copied seed), never the user's

    /** lines without the protected keys; each one refused is noted (refused). allowSave: DM_SAVE may stay (the test app's files, which only adb writes) */
    private List<String> guard(List<String> lines, String from, boolean allowSave) {
        List<String> out = new ArrayList<>();
        for (String kv : lines) {
            String k = kv.substring(0, kv.indexOf('=')).trim();
            if (k.equals("DM_SAVE") && allowSave) { testSave = kv.substring(kv.indexOf('=') + 1).trim(); continue; }   // taken as the save folder (locked, recovered) below
            if (PROTECTED.contains(k) || k.startsWith("DM_VK_SIBLING_SHLIB_") || k.startsWith("DM_ROMFS_PROGRAM_")) { refused.add(k + " (" + from + ")"); continue; }
            out.add(kv);
        }
        return out;
    }

    static boolean testApp() { return !BuildConfig.NX_PLAY; }

    private static File mkdirs(File d) throws IOException {
        if (!d.isDirectory() && !d.mkdirs()) throw new IOException("cannot create " + d);
        return d;
    }

    /**
     * DM_AOC_DIR/<index> → each DLC's RomFS folder in the game folder, or DM_AOC_DIR/<index>.nup → the .nup (hle_fs.c aoc_dir; Pack.aocLinks), as symbolic links in
     * app storage. A .nup used where it is (PickedNup, a games folder's file read through the provider): the link's target is fd:<n>/<name> of the file that holds
     * the DLC (nupFds: one descriptor per file), which the host reads with readlink (nothing is at that path).
     * A link that cannot be made, or a pack.tsv aoc row whose DLC the game's folder or .nup has not got (Pack.aocLinks skipped), is a [RED] line in the run's
     * log (aocProblems): the game runs without that DLC
     */
    private File aocLinks(File dir, File game, Pack pack, Map<String, Integer> nupFds) {
        List<String> skipped = new ArrayList<>();
        Map<String, String> links = pack.aocLinks(game, skipped);
        for (String p : skipped) aocProblems.add("[RED] [nxlaunch] DLC: " + p);
        for (String p : Pack.makeAocLinks(dir, links, t -> {
            try { return PickedNup.forHost(this, t, nupFds); } catch (IOException e) { aocProblems.add("[RED] [nxlaunch] DLC: " + e.getMessage()); return t; }
        }, (target, path) -> {
            try { Os.symlink(target, path); } catch (ErrnoException e) { throw new IOException(android.system.OsConstants.errnoName(e.errno) + " (" + e.getMessage() + ")"); }
        })) aocProblems.add("[RED] [nxlaunch] DLC: " + p);
        aocLine = "[nxlaunch] DLC: " + links.size() + " link" + (links.size() == 1 ? "" : "s") + " in DM_AOC_DIR " + dir + (links.isEmpty() ? "" : " " + links.keySet());
        return dir;
    }
    private final List<String> aocProblems = new ArrayList<>();
    private String aocLine;

    // A file `adb shell` writes here belongs to the shell user with mode 0660 and group ext_data_rw, which the app is not in: it exists but cannot be read
    // (TESTING.md, Diagnostic switches: chmod 666 after writing it). The run goes on without the switches and the log says why
    private String envProblem;
    private List<String> userEnv(File f) {
        if (!f.exists()) return new ArrayList<>();
        try {
            return envLines(new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8));
        } catch (IOException | SecurityException e) {
            envProblem = f + " exists but cannot be read (" + e + "): no switches from it this run; after writing it with adb, chmod 666 it";
            return new ArrayList<>();
        }
    }

    /** KEY=VALUE lines; blank lines and # comments skipped */
    static List<String> envLines(String text) {
        List<String> out = new ArrayList<>();
        for (String l : text.split("\n")) {
            l = l.trim();
            if (!l.isEmpty() && !l.startsWith("#") && l.indexOf('=') > 0) out.add(l);
        }
        return out;
    }

    /** The newest KEEP_LOGS logs of this game are kept (each game's logs are <title ID>-<time>.log: one game's runs never push another's out) */
    private void pruneLogs(String id) {
        File[] logs = LogProvider.dir(this).listFiles((d, n) -> n.startsWith(id + "-") && n.endsWith(".log"));
        if (logs == null || logs.length < KEEP_LOGS) return;
        Arrays.sort(logs, Comparator.comparingLong(File::lastModified));
        for (int i = 0; i <= logs.length - KEEP_LOGS; i++) { logs[i].delete(); ExitWatch.digestOf(logs[i]).delete(); }   // and its digest (the notice's), if any
    }

    /** The last lines of the log over the surface, once a second: until the game's first frame, then only with the setting on (TouchControls.showLog), or after a crash */
    private boolean drawing, failed;
    private void tail() {
        if (log == null) return;
        if (stopped || paused) { ui.postDelayed(this::tail, 2000); return; }   // the log does not move while the game is suspended
        try (RandomAccessFile r = new RandomAccessFile(log, "r")) {
            long n = r.length(), from = Math.max(0, n - 2048);
            byte[] b = new byte[(int) (n - from)];
            r.seek(from);
            r.readFully(b);
            String text = new String(b, StandardCharsets.UTF_8);
            if (!drawing) drawing = Native.hasPicture(text.contains("[nvn] frame ") || text.contains("[longframe]") || text.contains("window frame rate"));
            if (text.contains("CRASH sig=") || text.contains("FATAL")) failed = true;
            overlay.setVisibility(logOverlayVisible() ? View.VISIBLE : View.GONE);
            String[] lines = text.split("\n");
            StringBuilder s = new StringBuilder();
            for (int i = Math.max(from > 0 ? 1 : 0, lines.length - 8); i < lines.length; i++) s.append(lines[i]).append('\n');
            if (fullLog()) overlay.setText(s.toString().trim()); else overlay.setVisibility(View.GONE);   // the start screen says that the game loads
        } catch (IOException ignored) { /* next time */ }
        ui.postDelayed(this::tail, 1000);
    }

    // ---- The host's side of the Activity: input devices, audio focus and route, motion, lifecycle ----
    private void hostSetup() {
        if (lsfgFollow == null) lsfgFollow = Lsfg.follow(this, ui, titleId());   // the screen's refresh set higher or lower while the game runs: frame generation's choices follow
        updateSecondScreen();
        inputManager = (InputManager) getSystemService(Context.INPUT_SERVICE);
        inputManager.registerInputDeviceListener(this, ui);
        padMotion = new PadMotion();
        order = new PadOrder(new PadOrder.Host() {
            @Override public int add(PadOrder.Pad p) { int pl = Native.deviceAdded(p.id, p.name, odinLabelled(p.id)); if (pl >= 0) padConnected(p.id); return pl; }
            @Override public int first(PadOrder.Pad p) {
                int pl = Native.deviceFirst(p.id, p.name);
                if (pl == 0 && rumble != null) rumble.reroute(pads);   // two players traded devices: each gets its device's vibrator
                return pl;
            }
            @Override public int player(int id) { return Native.devicePlayer(id); }
        }, Prefs.padFirst(this));
        ui.postDelayed(padPlayers, 1000);
        java.util.List<PadOrder.Pad> now = new java.util.ArrayList<>();
        for (int id : inputManager.getInputDeviceIds()) { InputDevice d = InputDevice.getDevice(id); if (gamepadLike(d)) now.add(pad(d)); }
        order.start(now);   // best first: an external controller is player 1 before a phone's own gamepad-like device (PadOrder)
        if (resumedNow) {
            // onResume ran before the host started. Continue uses this state to restore InFocus.
            Native.lifecycle(3);
            followMotionRotation();
            if (!paused) { Native.motionStart(); padMotion.resume(); }
            GameKeepAlive.ensure(this, getIntent().getStringExtra("name"));   // likewise the keep-alive (onResume)
        } else syncMotionRotation(getDisplay());
        audio = (AudioManager) getSystemService(Context.AUDIO_SERVICE);
        focus = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_GAME).setContentType(AudioAttributes.CONTENT_TYPE_UNKNOWN).build())
                .setOnAudioFocusChangeListener(this::focusChanged, ui)
                .build();
        // Granted at once calls no listener: an interruption the screen that went saw (a call while in the background) is over for this one
        if (requestFocus()) Native.audioInterrupt(false);
        else Native.note("audio focus not granted at start");
        // The callback first reports the devices already there: only later changes reopen the streams
        route = new AudioDeviceCallback() {
            @Override public void onAudioDevicesAdded(AudioDeviceInfo[] d) { if (routeReady) Native.audioRouteChanged(); }
            @Override public void onAudioDevicesRemoved(AudioDeviceInfo[] d) { if (routeReady) Native.audioRouteChanged(); }
        };
        // Off the UI thread: the call lists the audio ports in system_server and can take seconds (issue 251: ANR in AudioSystem.listAudioPatches)
        final AudioDeviceCallback cb = route;
        Thread rt = new Thread(() -> {
            audio.registerAudioDeviceCallback(cb, ui);
            if (route != cb) audio.unregisterAudioDeviceCallback(cb);   // the screen went meanwhile
            else ui.post(() -> routeReady = true);
        }, "audio-route");
        rt.start();
    }

    // ---- Paused: the game suspended while its screen shows (nxhost_lifecycle 4 / 5); on its return from the background with pause-on-return on (the game's setting, on by
    // default), and by the in-game panel's Pause. The host keeps it suspended (clock, graphics, guest threads, audio, focus Background) until unpause() ----
    private boolean paused, stopped;
    private boolean onScreen;   // between onStart and onStop (any start, the game's or not): the other screen (SecondScreenActivity) opens only then, and gives the focus back only while resumed (resumedNow)
    boolean onScreen() { return onScreen; }
    private View pausedView;

    /** Paused: the game's name and what to do next over the dimmed picture. A tap beside the buttons continues, as Resume, A and Start do */
    private View pausedScreen() {
        LinearLayout v = new LinearLayout(this);
        v.setOrientation(LinearLayout.VERTICAL);
        v.setGravity(Gravity.CENTER);
        v.setBackgroundColor(0xB3000000);
        v.setOnClickListener(x -> unpause());
        TextView t = Ui.text(this, Tx.s(R.string.game_paused), 28, R.color.bn_text, 800);
        t.setTextColor(Color.WHITE);
        t.setGravity(Gravity.CENTER);
        v.addView(t, Ui.fill());
        String name = getIntent().getStringExtra("name");
        if (name != null) {
            TextView n = Ui.small(this, name);
            n.setTextColor(0xFFCACACF);
            n.setGravity(Gravity.CENTER);
            Ui.add(v, n, 2);
        }
        LinearLayout b = Ui.row(this);
        b.setGravity(Gravity.CENTER);
        b.addView(Ui.button(this, Tx.s(R.string.game_resume_the_game), Ui.Kind.PRIMARY, x -> unpause()));
        for (int k = 0; k < 2; k++) {
            boolean stop = k == 1;
            android.widget.Button o = Ui.button(this, Tx.s(stop ? R.string.game_stop_the_game : R.string.home_settings), Ui.Kind.TONAL, x -> { if (stop) panel.stopDialog(); else panel.openMenu(); });
            o.setTextColor(stop ? 0xFFFF9670 : Color.WHITE);
            o.setBackground(Ui.ripple(this, Ui.round(0x33FFFFFF, Ui.dp(this, 14), 0, 0)));
            LinearLayout.LayoutParams lp = Ui.wrap();
            lp.setMarginStart(Ui.dp(this, 10));
            b.addView(o, lp);
        }
        Ui.add(v, b, 20);
        for (int k = 0; k < b.getChildCount(); k++) b.getChildAt(k).setFocusable(false);   // a controller's A and Start continue (dispatchKeyEvent) and its menu button opens the menu: no focus to take them
        if (HintBar.hasPad(this)) {
            TextView h = Ui.small(this, Tx.s(R.string.game_paused_pad));
            h.setTextColor(0xFFCACACF);
            h.setGravity(Gravity.CENTER);
            Ui.add(v, h, 14);
        }
        return v;
    }

    private String titleId() { return String.valueOf(getIntent().getStringExtra("title_id")); }

    /**
     * Once per install: how the in-game panel opens, now that it has no visible button (a pill at the right edge for 8 s, touches pass through it). Settings ›
     * Controller: in-game panel says the same
     */
    private void panelHint(FrameLayout root) {
        if (Prefs.panelHinted(this)) return;
        Prefs.panelHinted(this, true);
        int how = Prefs.panelPad(this, titleId());
        String pad = how == PadPanel.OPEN_OFF ? "" : how == PadPanel.OPEN_HOME ? "\n" + Tx.s(R.string.game_controller_press_home) : how == PadPanel.OPEN_MINUS_PLUS ? "\n" + Tx.s(R.string.game_controller_hold_minus_plus)
                : "\n" + Tx.s(R.string.game_controller_press_home_or_hold);
        TextView h = new TextView(this);
        h.setText(Tx.s(R.string.game_menu_hint) + pad);
        h.setTextColor(Color.WHITE);
        h.setTextSize(14);
        float dp = getResources().getDisplayMetrics().density;
        int p = Math.round(10 * dp);
        h.setPadding(p, p, p, p);
        android.graphics.drawable.GradientDrawable bg = new android.graphics.drawable.GradientDrawable();
        bg.setColor(0xCC000000);
        bg.setCornerRadius(10 * dp);
        h.setBackground(bg);
        h.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.END | Gravity.CENTER_VERTICAL);
        lp.rightMargin = Math.round(28 * dp);
        root.addView(h, root.indexOfChild(panel), lp);
        h.postDelayed(() -> h.animate().alpha(0).setDuration(600).withEndAction(() -> root.removeView(h)).start(), 8000);
    }

    /**
     * The panel opens over the running game: every pad button the host holds is released and every stick and trigger centred, so the game sees no press stuck
     * while the panel takes the controller (their releases go to the panel)
     */
    private void releaseGameInput() {
        if (!input) return;
        for (Map.Entry<Integer, HashSet<Integer>> d : gameKeys.entrySet()) for (int k : d.getValue()) Native.key(d.getKey(), k, false);
        gameKeys.clear();
        for (Map.Entry<Integer, int[]> d : deviceAxes.entrySet())
            if (order != null && order.plays(d.getKey()) && d.getValue().length > 0) Native.axes(d.getKey(), d.getValue(), new float[d.getValue().length]);
    }

    /** The in-game menu's Pause */
    void pause() {
        if (!started || paused) return;
        paused = true;
        Native.lifecycle(4);
        Native.motionStop();
        if (padMotion != null) padMotion.pause();
        if (rumble != null) rumble.stopAll();
        pausedView.setVisibility(View.VISIBLE);
    }

    /** The game is paused (the in-game menu offers Resume instead of Pause) */
    boolean paused() { return paused; }

    /** Continues a paused game: a tap on Paused, A or Start, or the in-game menu's Resume */
    void unpause() {
        if (!paused) return;
        paused = false;
        pausedView.setVisibility(View.GONE);
        Native.lifecycle(5);
        if (resumedNow) { Native.motionStart(); if (padMotion != null) padMotion.resume(); }
    }

    /**
     * The orientation request, by the display's size (GameOrientation): sensorLandscape from the manifest on a phone; none on a large screen (a tablet, a foldable's inner
     * screen), where the system does not turn the display for the request but letterboxes the landscape-locked window inside the portrait-shaped display (the bottom
     * 346 px of a 2172x2352 inner screen showed the wallpaper). Without a request the window is the whole display and the present fits the 16:9 picture into it, so a
     * resize (the window's size changes, surfaceChanged) stands in for the rotation. Not resizeableActivity, minAspectRatio or the compat-override properties: the window
     * is already resizable (targetSdk 35), and these only change which part of the display the system gives a window that asks for an orientation, not the request
     */
    private void fitOrientation() {
        int want = orientationFixed() ? android.content.pm.ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE : android.content.pm.ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED;
        if (getRequestedOrientation() != want) setRequestedOrientation(want);
    }
    /** Whether the window asks for landscape (GameOrientation): Settings › Screen rotation Landscape, on a phone; Automatic asks for nothing */
    private boolean orientationFixed() { return fixedLandscape(this, titleId()); }

    /** The same for any activity of the app (Game settings' Aspect ratio hint asks it for the window the game will have): see GameOrientation */
    static boolean fixedLandscape(android.app.Activity a, String titleId) {
        // DeX or another external display (PR #73): the activity's own display is not the default one, so the desktop sizes the window and the monitor's orientation decides.
        // The activity's display is what counts: screen recording, casting and virtual displays appear in DisplayManager.getDisplays() and must not unlock the phone.
        android.view.Display d = a.getDisplay();
        if (d != null && d.getDisplayId() != android.view.Display.DEFAULT_DISPLAY) return false;
        android.graphics.Rect b = a.getWindowManager().getMaximumWindowMetrics().getBounds();
        return GameOrientation.fixedLandscape(b.width(), b.height(), a.getResources().getDisplayMetrics().density, Prefs.rotationAuto(a, titleId));
    }

    /** Full screen: the status and navigation bars (and the swipe handle) are hidden, a swipe from the edge shows them for a moment; the picture also runs under a display cutout */
    private void immersive() {
        getWindow().getAttributes().layoutInDisplayCutoutMode = android.view.WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        getWindow().setDecorFitsSystemWindows(false);
        android.view.WindowInsetsController c = getWindow().getInsetsController();
        if (c == null) return;
        c.setSystemBarsBehavior(android.view.WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        c.hide(android.view.WindowInsets.Type.systemBars());
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) immersive();   // the bars come back after a dialog, the keyboard or the notification shade
        else combo.reset();   // a dialog or the background: the combination's keys may come up elsewhere
        // Gamepad sticks, triggers and a DualShock's d-pad (hat axes) come as joystick motion events, which Android batches by default and hands over at the window's next
        // frame (Choreographer): up to one display refresh late (16.7 ms at 60 Hz), later when the main thread is busy then. Unbuffered, each reaches onGenericMotionEvent
        // and the host (Native.axes) as it arrives; the game reads it at its next input read. Button presses (key events) were never batched. Asked of the window's root
        // once it is attached (focus), so its ViewRootImpl takes it (View.requestUnbufferedDispatch(int), API 30). Touch (pointer) too, for the on-screen controls (shirai91/nx2android 1cb6235: 8.9 ms p50 batched, 1.0 unbuffered)
        if (hasFocus) getWindow().getDecorView().requestUnbufferedDispatch(InputDevice.SOURCE_CLASS_JOYSTICK | InputDevice.SOURCE_CLASS_POINTER);
    }

    private static final int PICK_AMIIBO = 401;

    void pickAmiibo() {
        Intent picker = new Intent(Intent.ACTION_OPEN_DOCUMENT)
                .addCategory(Intent.CATEGORY_OPENABLE)
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                .setType("*/*");
        try {
            startActivityForResult(picker, PICK_AMIIBO);
        } catch (android.content.ActivityNotFoundException ex) {
            Toast.makeText(this, Tx.s(R.string.game_amiibo_picker_missing), Toast.LENGTH_LONG).show();
        }
    }

    @Override protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != PICK_AMIIBO || resultCode != RESULT_OK || data == null || data.getData() == null) return;
        android.net.Uri uri = data.getData();
        new Thread(() -> {
            int message = R.string.game_amiibo_bad_file;
            try (java.io.InputStream input = getContentResolver().openInputStream(uri)) {
                if (input != null) {
                    byte[] tag = Streams.readUpTo(input, 4097);
                    if (tag.length <= 4096) {
                        int result = Native.amiiboScan(tag);
                        if (result > 0) message = R.string.game_amiibo_scanned;
                        else if (result == -1) message = R.string.game_amiibo_busy;
                        else if (result == -2) message = R.string.game_amiibo_not_ready;
                    }
                }
            } catch (IOException | SecurityException ex) {
                message = R.string.game_amiibo_bad_file;
            }
            int text = message;
            runOnUiThread(() -> {
                if (!isFinishing() && !isDestroyed()) Toast.makeText(this, Tx.s(text), Toast.LENGTH_LONG).show();
            });
        }, "amiibo-picker").start();
    }

    @Override protected void onStart() {
        super.onStart();
        onScreen = true;
        if (!started) return;
        updateSecondScreen();
        // back from the background: stays suspended (4 before 2, so the host never lets it run in between) until the tap
        if (stopped && !paused && Prefs.pauseOnReturn(this, titleId()) && !getIntent().getBooleanExtra("no_pause", false)) {
            paused = true; Native.lifecycle(4);
            if (!controls.editing()) pausedView.setVisibility(View.VISIBLE);   // the layout editor stays usable; its Done shows Paused (onEditEnd)
        }
        stopped = false;
        hostInBackground = false;
        // Another app took the audio focus for good while the game was away (AudioFocus): no gain would come, and the game stayed silent. Asked for again here
        if (audio != null && focus != null && focusState.askAgain()) {
            if (requestFocus()) { Native.note("audio focus asked for again on the return: granted"); Native.audioInterrupt(false); }
            else Native.note("audio focus asked for again on the return: refused");
        }
        Native.lifecycle(2);
    }
    /** Read Android GameManager.getGameMode() on API 31+ and forward it to the native host. */
    private void syncGameMode() {
        if (!loaded || Build.VERSION.SDK_INT < Build.VERSION_CODES.S) return;
        int mode = 0;
        try {
            GameManager gm = (GameManager) getSystemService(Context.GAME_SERVICE);
            if (gm != null) mode = gm.getGameMode();
        } catch (Throwable ignored) {}
        Native.gameMode(mode);
    }

    private void syncMotionRotation(Display display) {
        if (display == null) return;
        int rotation = display.getRotation();
        if (rotation == motionRotation) return;
        motionRotation = rotation;
        Native.motionRotation(rotation);
    }

    private void followMotionRotation() {
        // A half turn between landscape sides can leave Configuration unchanged.
        if (motionDisplays == null) {
            motionDisplays = getSystemService(DisplayManager.class);
            if (motionDisplays != null) motionDisplays.registerDisplayListener(motionDisplayListener, ui);
        }
        syncMotionRotation(getDisplay());
        syncDisplay();
    }

    private void stopFollowingMotionRotation() {
        if (motionDisplays != null) {
            motionDisplays.unregisterDisplayListener(motionDisplayListener);
            motionDisplays = null;
        }
        motionRotation = -1;
    }

    @Override protected void onResume() {
        super.onResume();
        syncGameMode();
        GameReturn.homeInRecents(this, false);   // one card in Recents while the game shows: the game's (Home puts its own back when it shows)
        resumedNow = true;   // also before the start: start() can come after the first onResume (the readiness check), and hostSetup() then starts the sensors
        modeKick();   // frame generation's display mode asked for again (the system may have changed the panel's mode while the game was away)
        if (!started) return;
        GameKeepAlive.ensure(this, getIntent().getStringExtra("name"));   // while the screen shows (Android refuses it from the background); asked again at each return until it runs
        if (secondScreenMode == SecondScreenPolicy.AUTO) updateSecondScreen();
        Native.lifecycle(3);
        followMotionRotation();
        if (!paused) { Native.motionStart(); if (padMotion != null) padMotion.resume(); }   // paused: the sensors stay off (they would wake the host at their rate for a frozen game); unpause starts them
    }
    private boolean resumedNow;
    @Override public void onTrimMemory(int level) {
        super.onTrimMemory(level);
        if (screenWatch != null && (level == TRIM_MEMORY_RUNNING_LOW || level == TRIM_MEMORY_RUNNING_CRITICAL))
            screenWatch.cover("onTrimMemory=" + level);
    }

    @Override protected void onPause() {
        resumedNow = false;
        if (screenWatch != null) { screenWatch.stop(); screenWatch = null; }
        stopFollowingMotionRotation();
        if (started) { Native.motionStop(); if (padMotion != null) padMotion.pause(); Native.lifecycle(0); }
        super.onPause();
    }
    @Override protected void onStop() {
        onScreen = false;
        ui.removeCallbacks(modeTick);
        if (started) { stopped = true; if (!isChangingConfigurations()) hostInBackground = true; Native.lifecycle(1); }
        if (!isChangingConfigurations()) SecondScreenActivity.close();   // the game in the background (Home, the screen off): the other screen shows its home again
        super.onStop();
    }
    @Override public void onConfigurationChanged(Configuration c) {
        super.onConfigurationChanged(c);
        fitOrientation();   // a fold or an unfold changes the display: the other screen may want the other answer
        if (started) syncMotionRotation(getDisplay());
        syncDisplay();
    }

    @Override public void surfaceCreated(SurfaceHolder h) { Native.setSurface(h.getSurface()); modeKick(); }
    // The replay letterboxes the game's 16:9 picture into the window (vka_present.c); TouchControls gives the host that rectangle (nxhost_touch_layout) with its own size
    @Override public void surfaceChanged(SurfaceHolder h, int format, int w, int ht) { Native.setSurface(h.getSurface()); modeKick(); syncDisplay(); }

    // ---- Frame generation's display mode: while it runs, the window asks for the display mode whose refresh is its output rate (or a whole multiple of it) ----
    // The surface's own request (vka_present.c frame_rate: ANativeWindow_setFrameRate, with CHANGE_FRAME_RATE_ALWAYS while frame generation runs) did not win everywhere:
    // after a return from Home the panel could stay at a refresh below the window's request, and frame generation's refresh cap then made no generated frame.
    // The window's preferredDisplayModeId is the app's request to DisplayModeDirector. Set again on each
    // resume and new surface, checked every 2 s against the swapchain's refresh (Native.displayRate), and asked again at most MODE_TRIES times (logged); given back
    // (0) when frame generation stops. Only while frame generation runs and DM_VK_FG_KEEP_RATE is on (the host reports no rate otherwise); no system setting is touched
    private static final int MODE_TRIES = 3;
    private final float[] dispRate = new float[2];
    private int modePinned, modeTries, modeLastHz, modeWant;   // the mode this window asks for (0: none); retries since the last resume / surface / rate; the refresh last logged; the rate they are for
    private final Runnable modeTick = this::modeTick;
    private void modeKick() { modeTries = 0; modeLastHz = 0; ui.removeCallbacks(modeTick); ui.postDelayed(modeTick, 300); }
    /** The supported mode at the current mode's resolution whose refresh is the lowest whole multiple (1 %) of want fps; null when none */
    static Display.Mode modeFor(Display.Mode[] modes, Display.Mode cur, int want) {
        Display.Mode best = null;
        if (modes == null || cur == null || want <= 0) return null;
        for (Display.Mode m : modes) {
            if (m.getPhysicalWidth() != cur.getPhysicalWidth() || m.getPhysicalHeight() != cur.getPhysicalHeight() || !multipleOf(m.getRefreshRate(), want)) continue;
            if (best == null || m.getRefreshRate() < best.getRefreshRate()) best = m;
        }
        return best;
    }
    /** hz is a whole multiple (1, 2, 3...) of fps, within 1 %: frame generation's refresh cap has room for its frames */
    static boolean multipleOf(float hz, int fps) { float r = hz / fps; int k = Math.round(r); return k >= 1 && Math.abs(r - k) <= 0.01f * k; }
    private void modeAsk(int id) {
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        if (lp.preferredDisplayModeId == id) return;
        lp.preferredDisplayModeId = id; getWindow().setAttributes(lp);
    }
    private void modeTick() {
        if (stopped) return;   // onResume / the next surface start it again
        if (!started) { ui.postDelayed(modeTick, 2000); return; }
        int want = Native.displayRate(dispRate) ? Math.round(dispRate[0]) : 0, hz = Math.round(dispRate[1]);
        if (want <= 0) {   // frame generation off (or DM_VK_FG_KEEP_RATE=0): the window's mode is the system's again
            if (modePinned != 0) { modeAsk(0); modePinned = 0; Native.note("[nxlaunch] display mode: frame generation off, the window asks for no mode"); }
            modeWant = 0;
            ui.postDelayed(modeTick, 2000); return;
        }
        if (want != modeWant) { modeWant = want; modeTries = 0; modeLastHz = 0; }   // a new rate: its own retries, and the refresh checked again
        Display d = getDisplay();
        Display.Mode m = d == null ? null : modeFor(d.getSupportedModes(), d.getMode(), want);
        if (m != null && m.getModeId() != modePinned) {
            modeAsk(m.getModeId()); modePinned = m.getModeId();
            Native.note(String.format(Locale.ROOT, "[nxlaunch] display mode: %d (%dx%d, %.2f Hz) asked for, frame generation at %d fps; the display is at %.2f Hz, the swapchain at %d Hz",
                    m.getModeId(), m.getPhysicalWidth(), m.getPhysicalHeight(), m.getRefreshRate(), want, d.getMode().getRefreshRate(), hz));
        } else if (m == null && d != null && modePinned != 0) {   // no mode for the new rate: the mode asked for the rate before is given back, not kept
            modeAsk(0); modePinned = 0; modeTries = MODE_TRIES + 1;
            Native.note("[nxlaunch] display mode: no mode at " + want + " fps or a multiple of it at this resolution; the window asks for no mode, the display is at " + hz + " Hz");
        } else if (m == null && modePinned == 0 && modeTries == 0) {
            modeTries = MODE_TRIES + 1;   // nothing to ask for: once a resume / surface
            Native.note("[nxlaunch] display mode: no mode at " + want + " fps or a multiple of it at this resolution; the display is at " + hz + " Hz");
        }
        if (hz > 0 && hz != modeLastHz) {
            boolean ok = multipleOf(dispRate[1], want);
            if (ok && modeLastHz > 0) Native.note("[nxlaunch] display mode: the swapchain is at " + hz + " Hz, frame generation at " + want + " fps has its refreshes");
            if (!ok && modeTries < MODE_TRIES) {   // not followed (yet): asked again, mode and surface rate, up to MODE_TRIES times
                modeTries++;
                Native.note("[nxlaunch] display mode: the swapchain is at " + hz + " Hz under frame generation's " + want + " fps: asked again (" + modeTries + "/" + MODE_TRIES + ")");
                if (modePinned != 0) { int id = modePinned; modeAsk(0); ui.postDelayed(() -> { if (modePinned == id && !stopped) modeAsk(id); }, 200); }
                Native.displayRevote();
                ui.postDelayed(modeTick, 2000); return;   // the same reading counts again after the retry
            }
            if (!ok && modeTries == MODE_TRIES) {
                modeTries++;
                Native.note("[nxlaunch] display mode: the swapchain stays at " + hz + " Hz after " + MODE_TRIES + " tries; frame generation makes no frames at this refresh");
            }
            modeLastHz = hz;
        }
        ui.postDelayed(modeTick, 2000);
    }
    @Override public void surfaceDestroyed(SurfaceHolder h) { Native.setSurface(null); }

    private static boolean gamepad(int source) {
        return (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD || (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
                || (source & InputDevice.SOURCE_DPAD) == InputDevice.SOURCE_DPAD;
    }

    /** Gamepads and joysticks only: a keyboard with arrow keys (SOURCE_DPAD) gets a player from its first pad key, if it ever sends one (PadOrder.active) */
    static boolean gamepadLike(InputDevice d) {   // (Settings › Player 1 lists the same devices)
        return d != null && !d.isVirtual() && (d.supportsSource(InputDevice.SOURCE_GAMEPAD) || d.supportsSource(InputDevice.SOURCE_JOYSTICK));
    }
    /** What PadOrder ranks a device by: external, gamepad buttons with a stick, a vendor ID; never its name */
    static PadOrder.Pad pad(InputDevice d) {
        boolean[] keys = d.hasKeys(KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_BUTTON_B);
        boolean full = keys[0] && keys[1] && d.getMotionRange(MotionEvent.AXIS_X, InputDevice.SOURCE_JOYSTICK) != null
                && d.getMotionRange(MotionEvent.AXIS_Y, InputDevice.SOURCE_JOYSTICK) != null;
        return new PadOrder.Pad(d.getId(), d.getDescriptor(), d.getName(), d.isExternal(), full, d.getVendorId());
    }
    /** AYN's built-in controller (the Thor's and the Odins' "Odin Controller") reports Nintendo's labels unless the system's Controller style is Xbox: its face buttons
     *  then go by label, as do the Joy-Con 2 Driver motion pads. Other pads go by position (OdinPad; Xbox button labels and Button mapping still win, input_android.c take) */
    private static boolean odinLabelled(int id) {
        InputDevice d = InputDevice.getDevice(id);
        return d != null && OdinPad.labelled(d.getVendorId(), d.getProductId(), d.getName(), OdinPad.style());
    }
    /** A pad key that gives a device without a player one (the keys the host takes: gamepad buttons and the D-pad) */
    private static boolean padKey(int code) {
        return KeyEvent.isGamepadButton(code) || code == KeyEvent.KEYCODE_DPAD_UP || code == KeyEvent.KEYCODE_DPAD_DOWN || code == KeyEvent.KEYCODE_DPAD_LEFT
                || code == KeyEvent.KEYCODE_DPAD_RIGHT || code == KeyEvent.KEYCODE_DPAD_CENTER;
    }

    /**
     * The host moves a controller to another player when the game does not read its own (input_android.c fill: after a connect or a disconnect, when the game's supported
     * npads change, when its controller applet opens), so the players are looked at once a second and the rumble follows them
     */
    private final java.util.HashMap<Integer, Integer> padPlayer = new java.util.HashMap<>();
    private final Runnable padPlayers = new Runnable() {
        @Override public void run() {
            boolean moved = false;
            for (int id : pads) { int p = Native.devicePlayer(id); Integer was = padPlayer.put(id, p); if (was != null && was != p) moved = true; }
            padPlayer.keySet().retainAll(pads);
            if (moved && rumble != null) rumble.reroute(pads);
            ui.postDelayed(this, 1000);
        }
    };

    @Override public void onInputDeviceAdded(int id) {
        InputDevice d = InputDevice.getDevice(id);
        if (order != null && gamepadLike(d)) order.connected(pad(d));
        deviceAxes.remove(id);
    }
    @Override public void onInputDeviceRemoved(int id) {
        Native.deviceRemoved(id); deviceAxes.remove(id); panelBindings.remove(id);
        if (padMotion != null) padMotion.detach(id);
        if (order != null) order.removed(id);
        if (pads.remove(id)) controls.setGamepad(!pads.isEmpty());
    }
    private String panelMap;
    private boolean panelSwapAB;
    private final android.util.SparseArray<int[]> panelBindings = new android.util.SparseArray<>();

    // A controller can open the drawer before it has sent a key to the game.
    // Match input_android.c take() and device_map() even in that case.
    int[] panelButtons(int id) {
        int[] buttons = panelBindings.get(id);
        if (buttons == null) {
            InputDevice d = InputDevice.getDevice(id);
            String key = d != null ? PadMap.deviceKey(d.getVendorId(), d.getProductId(), d.getName()) : "";
            buttons = PadPanel.confirmBack(panelMap, Prefs.padMapForDevice(this, key), panelSwapAB, odinLabelled(id));
            panelBindings.put(id, buttons);
        }
        return buttons;
    }

    private void padConnected(int id) {
        if (!pads.add(id)) return;
        InputDevice d = InputDevice.getDevice(id);
        String key = d != null ? PadMap.deviceKey(d.getVendorId(), d.getProductId(), d.getName()) : "";
        if (!key.isEmpty() && Prefs.hasPadMapForDevice(this, key)) Native.devicePadMap(id, Prefs.padMapForDevice(this, key));
        controls.setGamepad(true);
        if (rumble != null) rumble.route(id);
        if (padMotion != null) padMotion.attach(id);
    }
    @Override public void onInputDeviceChanged(int id) {
        deviceAxes.remove(id);
        panelBindings.remove(id);
        if (padMotion != null) padMotion.changed(id);
    }

    @Override public boolean dispatchKeyEvent(KeyEvent e) {
        if (panel == null) return super.dispatchKeyEvent(e);   // no host for this game (onCreate): only the message is shown
        // A controller opens the in-game menu and closes it or the panel (PadPanel.Combo: Home, or − and + held; Settings › Controller: in-game panel); while it is open the pad moves
        // through it and the game gets no pad keys. A key the panel took a press of stays the panel's until it comes up
        int k = e.getKeyCode();
        boolean down = e.getAction() == KeyEvent.ACTION_DOWN, up = e.getAction() == KeyEvent.ACTION_UP;
        if (gamepad(e.getSource()) || k == KeyEvent.KEYCODE_BUTTON_MODE) {
            int c = combo.key(k, down, e.getRepeatCount(), e.getEventTime());
            if (c == PadPanel.TOGGLE) { panel.padToggle(); return true; }
            if (c == PadPanel.EAT) { if (up) panelKeys.remove(k); return true; }   // the pair's release after it fired (the panel may have taken its press)
            long due = combo.due();
            ui.removeCallbacks(comboHeld);
            if (due >= 0) ui.postAtTime(comboHeld, due);   // the event's time is uptimeMillis
        }
        if (panel.isOpen() && gamepad(e.getSource())) {
            boolean took = panel.padKey(e);
            if (took && down) panelKeys.add(k);
            if (up) panelKeys.remove(k);
            return took || super.dispatchKeyEvent(e);
        }
        if (gamepad(e.getSource()) && panelKeys.contains(k)) { if (up) panelKeys.remove(k); return true; }
        if (paused && gamepad(e.getSource())) {   // paused: A or Start continues; no pad key reaches the game
            if (e.getAction() == KeyEvent.ACTION_UP && (e.getKeyCode() == KeyEvent.KEYCODE_BUTTON_A || e.getKeyCode() == KeyEvent.KEYCODE_BUTTON_START)) unpause();
            return true;
        }
        // Native.key normally consumes A before the focused Skip button can see it.
        // Consume its release too, even when replay resumes before the player lets go.
        if (prepareSeen && !prepareDone && gamepad(e.getSource()) && down && e.getRepeatCount() == 0
                && k == KeyEvent.KEYCODE_BUTTON_A && (logSkip != null || startView != null)) {
            panelKeys.add(k);
            skipPreparation();
            return true;
        }
        // Back from the phone and keyboard keys stay with the launcher: the host takes only pad buttons
        // A device without a player gets one from its first pad key (PadOrder.active: a phone's own gamepad-like device that never sends one takes none)
        if (input && gamepad(e.getSource()) && e.getDevice() != null && !e.getDevice().isVirtual()
                && (e.getAction() == KeyEvent.ACTION_DOWN || e.getAction() == KeyEvent.ACTION_UP)
                && (order.plays(e.getDeviceId()) || e.getAction() == KeyEvent.ACTION_DOWN && padKey(e.getKeyCode()) && order.active(pad(e.getDevice())))
                && Native.key(e.getDeviceId(), e.getKeyCode(), e.getAction() == KeyEvent.ACTION_DOWN)) {
            HashSet<Integer> held = gameKeys.computeIfAbsent(e.getDeviceId(), x -> new HashSet<>());
            if (down) held.add(k); else held.remove(k);
            padConnected(e.getDeviceId());
            return true;
        }
        return super.dispatchKeyEvent(e);
    }

    // The axes the host reads (input_map.h), and per device the ones it has (InputDevice.getMotionRange): absent axes would read 0 and pull a stick or trigger back
    private static final int[] AXES = {MotionEvent.AXIS_X, MotionEvent.AXIS_Y, MotionEvent.AXIS_Z, MotionEvent.AXIS_RZ, MotionEvent.AXIS_RX, MotionEvent.AXIS_RY,
            MotionEvent.AXIS_HAT_X, MotionEvent.AXIS_HAT_Y, MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_GAS, MotionEvent.AXIS_BRAKE};
    private final HashMap<Integer, int[]> deviceAxes = new HashMap<>();
    private final float[] axisValues = new float[AXES.length];

    private int[] axesOf(InputDevice d, int source) {
        int[] have = deviceAxes.get(d.getId());
        if (have != null) return have;
        int n = 0;
        int[] tmp = new int[AXES.length];
        for (int a : AXES) if (d.getMotionRange(a, source) != null) tmp[n++] = a;
        have = Arrays.copyOf(tmp, n);
        deviceAxes.put(d.getId(), have);
        return have;
    }

    @Override public boolean onGenericMotionEvent(MotionEvent e) {
        if (panel != null && panel.isOpen() && (e.getSource() & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK) return panel.padMotion(e);   // the panel's, never the game's
        if (!input || panel.isOpen() || paused || (e.getSource() & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK || e.getAction() != MotionEvent.ACTION_MOVE || e.getDevice() == null)
            return super.onGenericMotionEvent(e);
        int[] have = axesOf(e.getDevice(), e.getSource());
        for (int i = 0; i < have.length; i++) axisValues[i] = e.getAxisValue(have[i]);
        // A device without a player gets one when a stick or trigger is pushed past half (PadOrder.wakes), not from a resting stick's noise
        if (!order.plays(e.getDeviceId()) && !(gamepadLike(e.getDevice()) && PadOrder.wakes(axisValues, have.length) && order.active(pad(e.getDevice()))))
            return super.onGenericMotionEvent(e);
        return Native.axes(e.getDeviceId(), have, axisValues) || super.onGenericMotionEvent(e);   // the host reads have.length values
    }


    /**
     * Back (the phone's button or its edge swipe) opens the in-game menu (SidePanel.openMenu: Pause or Resume, the four sections, Stop) and goes one level up in it (SidePanel.back);
     * while the controller applet's join screen shows, it cancels that
     */
    @SuppressWarnings("deprecation")
    @Override public void onBackPressed() { if (panel != null && !panel.isOpen() && CtrlScreen.back()) return; if (panel != null) panel.back(); else end(); }

    // For CtrlScreen: the view tree it goes into (under the in-game panel), and whether a gamepad is connected (then the on-screen controls are hidden and cannot join)
    FrameLayout rootView() { return rootView; }
    View panelView() { return panel; }
    boolean gamepadConnected() { return !pads.isEmpty(); }

    /** Pause any active Prepare job (:pack) when a game starts from outside MainActivity (frontends, adb, recent tasks). */
    private void pausePrepareIfRunning() {
        android.app.ActivityManager am = (android.app.ActivityManager) getSystemService(Context.ACTIVITY_SERVICE);
        List<android.app.ActivityManager.RunningAppProcessInfo> ps = am == null ? null : am.getRunningAppProcesses();
        if (ps == null) return;
        for (android.app.ActivityManager.RunningAppProcessInfo p : ps) {
            if (!p.processName.endsWith(":pack")) continue;
            try {
                startService(new Intent().setComponent(new android.content.ComponentName(this, "dev.nxnative.android.PackService"))
                        .setAction("dev.nxnative.android.pack.GAME_START").putExtra("from", "game"));
            } catch (RuntimeException ignored) { }
            return;
        }
    }
}
