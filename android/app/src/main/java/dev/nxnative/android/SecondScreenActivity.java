package dev.nxnative.android;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.ActivityOptions;
import android.content.Intent;
import android.graphics.Color;
import android.hardware.display.DisplayManager;
import android.os.Build;
import android.os.Bundle;
import android.view.Display;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.window.OnBackInvokedDispatcher;

import java.lang.ref.WeakReference;

/**
 * The other screen of a two-screen phone (AYN Thor: "Screen-2", display 4) while a game runs: a black activity of the game's own :game process on it.
 * Without it the other screen shows a launcher's secondary home in a process of its own (Argosy at oom_score_adj 50, launcher3 at 100). Android's low-memory
 * killer, in a critical-pressure sweep, kills down to adj 50, takes that home, Android restarts it, the restarted home becomes the top resumed activity, and the
 * game falls from adj 0 to 102 and is the next kill (Mario Kart World on a 12 GB Thor, BN 0.3.26: every kill of 15 Nov but one ended so; with a persistent app on
 * that screen the same sweep left the game running for the whole cup). A touch on that screen moved the focus there the same way. With this activity both screens'
 * top activities are the game's process, so it stays at adj 0 whichever has the focus, and nothing on the other screen is left to be killed and restarted.
 * It hands the focus back to the game whenever it gets it (its start, a touch), and passes a controller's keys and sticks to the game meanwhile.
 * Opt-in: DM_SECOND_SCREEN=1 (env.txt or the game's lines; Settings > Advanced, Game holds the other screen) opens it, only on a built-in screen next to the game's
 * built-in screen (Display.getType() TYPE_INTERNAL for both: the Thor's two panels), never on a monitor on HDMI or USB-C; DM_SECOND_SCREEN=2 takes any other display.
 * Unset or 0 leaves the other screen to the system: the handoff between this screen and the other display's home at Home is checked on the AYN Thor only.
 */
public final class SecondScreenActivity extends Activity {
    private static WeakReference<GameActivity> game = new WeakReference<>(null);
    private static SecondScreenActivity shown;   // main thread only
    private static boolean wanted;   // main thread only: set by open() while the game's screen is started, cleared by close(), so a launch still on its way when the game
                                     // goes to the background (Home before onCreate, when close() has nothing to finish) finishes itself instead of taking the game forward
    private static boolean leftNoted;   // the line about a display left to the system: once a run

    /** Display.getType() (hidden in Android 13, @UnsupportedAppUsage, read by reflection): Display.TYPE_INTERNAL is 1, a monitor on HDMI or USB-C 2. -1 = not read */
    private static int type(Display d) {
        try { return (Integer) Display.class.getMethod("getType").invoke(d); } catch (ReflectiveOperationException | RuntimeException e) { return -1; }
    }

    /**
     * Opens this screen on another display than the game's while the game's screen is started (a game screen created again only takes it over); returns the log
     * line, or null. mode 1 (DM_SECOND_SCREEN=1): only a built-in display next to the game's built-in one; 2: any other display (DM_SECOND_SCREEN=2)
     */
    static String open(GameActivity g, int mode) {
        game = new WeakReference<>(g); wanted = true;
        if (shown != null && !shown.isFinishing()) return null;
        Display mine = g.getDisplay();
        if (mine == null) return null;
        Intent i = new Intent(g, SecondScreenActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_NO_ANIMATION);
        ActivityManager am = g.getSystemService(ActivityManager.class);
        boolean mineIn = type(mine) == 1; String left = null;
        for (Display d : g.getSystemService(DisplayManager.class).getDisplays()) {
            if (d.getDisplayId() == mine.getDisplayId() || (d.getFlags() & Display.FLAG_PRIVATE) != 0) continue;
            if (mode < 2 && !(mineIn && type(d) == 1)) {   // a monitor, or the phone's own screen while the game is on a monitor: the user's to choose
                if (left == null) left = "second screen: display " + d.getDisplayId() + " (" + d.getName() + ", type " + type(d) + ") next to the game's display " + mine.getDisplayId()
                        + " (type " + type(mine) + ") is not a two-screen phone's own panel: left to the system (DM_SECOND_SCREEN=2 takes it too)";
                continue;
            }
            if (!am.isActivityStartAllowedOnDisplay(g, d.getDisplayId(), i)) continue;   // casting and screen-recording displays: not trusted, refused here
            try {
                g.startActivity(i, ActivityOptions.makeBasic().setLaunchDisplayId(d.getDisplayId()).toBundle());
            } catch (RuntimeException e) {
                return "[RED] second screen: display " + d.getDisplayId() + " (" + d.getName() + ") refused the game's screen: " + e;
            }
            return "second screen: display " + d.getDisplayId() + " (" + d.getName() + ") shows the game's own black screen, so its launcher home cannot be killed, "
                    + "restarted and take the focus from the game (DM_SECOND_SCREEN=" + mode + "; unset or 0 leaves it to the system)";
        }
        if (left == null || leftNoted) return null;
        leftNoted = true; return left;
    }

    /** The game ends (Stop) or goes to the background: this screen goes, and the other display's home comes back. A launch not yet created is dropped too (wanted) */
    static void close() { wanted = false; if (shown != null) shown.finish(); }

    /** The game this screen belongs to: still wanted (no close() since the open()) and its screen started, not finishing or destroyed; else null */
    private static GameActivity startedGame() {
        GameActivity g = game.get();
        return wanted && g != null && !g.isFinishing() && !g.isDestroyed() && g.onScreen() ? g : null;
    }

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (startedGame() == null) {   // the game went to the background (or ended) after the launch request: no black screen, the home stays, the game stays behind
            // the log line only where a game opened this screen (its host is loaded); Android can also recreate this activity alone in a new :game process
            if (game.get() != null) Native.note("second screen: a launch that arrived after the game's screen stopped is dropped");
            finish(); return;
        }
        shown = this;
        View v = new View(this);
        v.setBackgroundColor(Color.BLACK);
        setContentView(v);
        getWindow().setDecorFitsSystemWindows(false);
        android.view.WindowInsetsController c = getWindow().getInsetsController();
        if (c != null) {
            c.setSystemBarsBehavior(android.view.WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            c.hide(android.view.WindowInsets.Type.systemBars());
        }
        // A back gesture on this screen must not close it (the home would come back): it does nothing. Android 13 and later give it to this callback, older ones to
        // onBackPressed (below)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU)
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, () -> { });
    }

    @SuppressWarnings("deprecation")
    @Override public void onBackPressed() { }

    @Override public void onTopResumedActivityChanged(boolean top) {
        super.onTopResumedActivityChanged(top);
        if (!top) return;
        GameActivity g = startedGame();
        if (g == null) { finish(); return; }   // no started game left (its screen stopped or went): the home comes back, and the game is not brought forward
        g.takeFocus();   // only while the game is resumed: after Home it is paused at once, before its stop's close() finishes this screen
    }

    private static boolean pad(int source) {
        return (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD || (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
                || (source & InputDevice.SOURCE_DPAD) == InputDevice.SOURCE_DPAD;
    }

    // Until the focus is back, a controller's keys and sticks reach this window: they go to the game's
    @Override public boolean dispatchKeyEvent(KeyEvent e) {
        GameActivity g = game.get();
        if (g != null && !g.isDestroyed() && (pad(e.getSource()) || e.getKeyCode() == KeyEvent.KEYCODE_BUTTON_MODE)) return g.dispatchKeyEvent(e);
        if (e.getKeyCode() == KeyEvent.KEYCODE_BACK) return true;
        return super.dispatchKeyEvent(e);
    }
    @Override public boolean dispatchGenericMotionEvent(MotionEvent e) {
        GameActivity g = game.get();
        if (g != null && !g.isDestroyed() && pad(e.getSource())) return g.dispatchGenericMotionEvent(e);
        return super.dispatchGenericMotionEvent(e);
    }

    @Override protected void onDestroy() {
        if (shown == this) shown = null;
        super.onDestroy();
    }
}
