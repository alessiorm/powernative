package dev.nxnative.android;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.ActivityOptions;
import android.content.Intent;
import android.graphics.Color;
import android.hardware.display.DisplayManager;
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
 * DM_SECOND_SCREEN=0 (env.txt or the game's lines) leaves the other screen to the system.
 */
public final class SecondScreenActivity extends Activity {
    private static WeakReference<GameActivity> game = new WeakReference<>(null);
    private static SecondScreenActivity shown;   // main thread only

    /** Opens this screen on another display than the game's while the game's screen is started (a game screen created again only takes it over); returns the log line, or null */
    static String open(GameActivity g) {
        game = new WeakReference<>(g);
        if (shown != null && !shown.isFinishing()) return null;
        Display mine = g.getDisplay();
        if (mine == null) return null;
        Intent i = new Intent(g, SecondScreenActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_NO_ANIMATION);
        ActivityManager am = g.getSystemService(ActivityManager.class);
        for (Display d : g.getSystemService(DisplayManager.class).getDisplays()) {
            if (d.getDisplayId() == mine.getDisplayId() || (d.getFlags() & Display.FLAG_PRIVATE) != 0) continue;
            if (!am.isActivityStartAllowedOnDisplay(g, d.getDisplayId(), i)) continue;   // casting and screen-recording displays: not trusted, refused here
            try {
                g.startActivity(i, ActivityOptions.makeBasic().setLaunchDisplayId(d.getDisplayId()).toBundle());
            } catch (RuntimeException e) {
                return "[RED] second screen: display " + d.getDisplayId() + " (" + d.getName() + ") refused the game's screen: " + e;
            }
            return "second screen: display " + d.getDisplayId() + " (" + d.getName() + ") shows the game's own black screen, so its launcher home cannot be killed, "
                    + "restarted and take the focus from the game (DM_SECOND_SCREEN=0 leaves it to the system)";
        }
        return null;
    }

    /** The game ends (Stop) or goes to the background: this screen goes, and the other display's home comes back */
    static void close() { if (shown != null) shown.finish(); }

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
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
        // A back gesture on this screen must not close it (the home would come back): it does nothing
        getOnBackInvokedDispatcher().registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, () -> { });
    }

    @SuppressWarnings("deprecation")
    @Override public void onBackPressed() { }

    @Override public void onTopResumedActivityChanged(boolean top) {
        super.onTopResumedActivityChanged(top);
        if (!top) return;
        GameActivity g = game.get();
        if (g == null || g.isFinishing() || g.isDestroyed()) { finish(); return; }   // no game left (its screen went without close): the home comes back
        g.takeFocus();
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
