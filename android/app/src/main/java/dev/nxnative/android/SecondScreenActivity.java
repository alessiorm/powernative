package dev.nxnative.android;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.ActivityOptions;
import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.graphics.Color;
import android.hardware.display.DisplayManager;
import android.os.Binder;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Message;
import android.os.Messenger;
import android.os.RemoteException;
import android.view.Display;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.window.OnBackInvokedDispatcher;

import java.lang.ref.WeakReference;

/**
 * The other screen of a two-screen phone (AYN Thor: "Screen-2", display 4) while a game runs: a black activity in :secondary.
 * Without it the other screen shows a launcher's secondary home in a process of its own (Argosy at oom_score_adj 50, launcher3 at 100). Android's low-memory
 * killer, in a critical-pressure sweep, kills down to adj 50, takes that home, Android restarts it, the restarted home becomes the top resumed activity, and the
 * game falls from adj 0 to 102 and is the next kill (Mario Kart World on a 12 GB Thor, BN 0.3.26: every kill of 15 Nov but one ended so; with a persistent app on
 * that screen the same sweep left the game running for the whole cup). The Thor assigns the lower display's volume to every audio track
 * in the process showing that activity. Keep it separate and bind it with BIND_IMPORTANT so the game protects it from the same sweep.
 * It hands the focus back to the game whenever it gets it (its start, a touch), and passes a controller's keys and sticks to the game meanwhile.
 * Opt-in: DM_SECOND_SCREEN=1 (env.txt or the game's lines; Settings > While playing > Second screen) opens it, only on a built-in screen next to the game's
 * built-in screen (Display.getType() TYPE_INTERNAL for both: the Thor's two panels), never on a monitor on HDMI or USB-C; DM_SECOND_SCREEN=2 takes any other display.
 * DM_SECOND_SCREEN=3 waits for memory pressure before taking a built-in panel.
 * Unset or 0 leaves the other screen to the system: the handoff between this screen and the other display's home at Home is checked on the AYN Thor only.
 */
public final class SecondScreenActivity extends Activity {
    private static Session session;   // :game, main thread
    private static SecondScreenActivity shown;   // :secondary, main thread
    private Messenger owner;
    private static final int FOCUS = 1, KEY = 2, MOTION = 3, CLOSED = 4;

    // When the game stops or its process dies, the last binding goes away. A pending launch must not cover Home.
    public static final class Hold extends Service {
        private static boolean active;

        @Override public IBinder onBind(Intent intent) {
            active = true;
            return new Binder();
        }

        @Override public boolean onUnbind(Intent intent) {
            active = false;
            if (shown != null) shown.finish();
            return false;
        }
    }

    private static final class Session implements ServiceConnection {
        final Context app;
        final int display;
        WeakReference<GameActivity> game;
        private boolean launchPending;
        final Messenger input = new Messenger(new Handler(Looper.getMainLooper(), this::receive));

        Session(GameActivity g, int display) {
            app = g.getApplicationContext();
            game = new WeakReference<>(g);
            this.display = display;
        }

        private GameActivity current() {
            GameActivity g = game.get();
            return session == this && g != null && !g.isFinishing() && !g.isDestroyed() && g.onScreen() ? g : null;
        }

        private boolean receive(Message message) {
            GameActivity g = current();
            if (g == null) {
                if (message.obj instanceof MotionEvent) ((MotionEvent) message.obj).recycle();
                return true;
            }
            switch (message.what) {
                case CLOSED: close(); break;
                case FOCUS: g.takeFocus(); break;
                case KEY: g.dispatchKeyEvent((KeyEvent) message.obj); break;
                case MOTION:
                    MotionEvent event = (MotionEvent) message.obj;
                    try { g.dispatchGenericMotionEvent(event); } finally { event.recycle(); }
                    break;
            }
            return true;
        }

        @Override public void onServiceConnected(ComponentName name, IBinder service) {
            launchPending = true;
            launch();
        }

        // If the binding arrived during a configuration change, open() supplies the new activity.
        private void launch() {
            GameActivity g = current();
            if (!launchPending || g == null) return;
            launchPending = false;
            Intent i = intent(g).putExtra("owner", input);
            try {
                g.startActivity(i, ActivityOptions.makeBasic().setLaunchDisplayId(display).toBundle());
            } catch (RuntimeException e) {
                Native.note("[RED] second screen: display " + display + " refused the game's screen: " + e);
                close();
            }
        }

        @Override public void onServiceDisconnected(ComponentName name) { }   // Android reconnects a live binding
    }

    private static boolean leftNoted;   // the line about a display left to the system: once a run

    /** Display.getType() (hidden in Android 13, @UnsupportedAppUsage, read by reflection): Display.TYPE_INTERNAL is 1, a monitor on HDMI or USB-C 2. -1 = not read */
    static int type(Display d) {
        try { return (Integer) Display.class.getMethod("getType").invoke(d); } catch (ReflectiveOperationException | RuntimeException e) { return -1; }
    }

    static boolean held() { return session != null; }

    // Only sample while resumed on a two-panel device. Recheck the target at launch in case displays changed.
    static Watch watch(GameActivity g, Handler ui) {
        Display panel = target(g, SecondScreenPolicy.AUTO);
        if (panel == null) {
            Native.note("second screen: auto, no eligible second built-in display");
            return null;
        }
        Native.note("second screen: auto, watching memory pressure for display " + panel.getDisplayId());
        Watch watch = new Watch(g, ui);
        watch.run();
        return watch;
    }

    static final class Watch implements Runnable {
        private final GameActivity owner;
        private final Handler ui;
        private final ActivityManager am;
        private final ActivityManager.MemoryInfo info = new ActivityManager.MemoryInfo();
        private final SecondScreenPolicy.Stalls stalls = new SecondScreenPolicy.Stalls();
        private boolean readPressure = true;   // worker only
        private boolean stopped;

        Watch(GameActivity owner, Handler ui) {
            this.owner = owner;
            this.ui = ui;
            am = owner.getSystemService(ActivityManager.class);
        }

        void stop() { stopped = true; ui.removeCallbacks(this); }

        @Override public void run() {
            Overlay.onMemoryThread(() -> {
                am.getMemoryInfo(info);
                long stalled = -1;
                if (readPressure) {
                    try (java.io.BufferedReader in = new java.io.BufferedReader(new java.io.FileReader("/proc/pressure/memory"))) {
                        stalled = SecondScreenPolicy.stalledMicros(in.readLine());
                    } catch (java.io.IOException | SecurityException ignored) {
                        // Some devices deny the pressure file. Android memory warnings and the threshold still work.
                    }
                    if (stalled < 0) {
                        readPressure = false;
                        Native.note("second screen: memory stall counters unavailable, using Android memory signals");
                    }
                }
                boolean pressure = stalls.update(android.os.SystemClock.elapsedRealtime(), stalled);
                ui.post(() -> sampled(pressure));
            });
        }

        private void sampled(boolean pressure) {
            if (stopped) return;
            if (pressure || SecondScreenPolicy.pressure(info.lowMemory, info.availMem, info.threshold))
                cover((pressure ? "memory stalls" : "low memory") + ", available " + info.availMem + " bytes, threshold " + info.threshold);
            if (!stopped) ui.postDelayed(this, 200);
        }

        void cover(String reason) {
            if (stopped || held() || owner.isFinishing() || owner.isDestroyed() || !owner.onScreen()) return;
            Native.note("second screen: auto, " + reason);
            open(owner, SecondScreenPolicy.AUTO);
            if (held()) stop();
        }
    }

    private static Intent intent(GameActivity g) {
        return new Intent(g, SecondScreenActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_NO_ANIMATION);
    }

    private static Display target(GameActivity g, int mode) {
        Display mine = g.getDisplay();
        if (mine == null) return null;
        Intent i = intent(g);
        ActivityManager am = g.getSystemService(ActivityManager.class);
        boolean mineIn = type(mine) == 1; String left = null;
        for (Display d : g.getSystemService(DisplayManager.class).getDisplays()) {
            if (d.getDisplayId() == mine.getDisplayId() || (d.getFlags() & Display.FLAG_PRIVATE) != 0) continue;
            if (!SecondScreenPolicy.eligible(mode, mineIn, type(d) == 1)) {   // a monitor, or the phone's own screen while the game is on a monitor: the user's to choose
                if (left == null) left = "second screen: display " + d.getDisplayId() + " (" + d.getName() + ", type " + type(d) + ") next to the game's display " + mine.getDisplayId()
                        + " (type " + type(mine) + ") is not a two-screen phone's own panel: left to the system (DM_SECOND_SCREEN=2 takes it too)";
                continue;
            }
            if (!am.isActivityStartAllowedOnDisplay(g, d.getDisplayId(), i)) continue;   // casting and screen-recording displays: not trusted, refused here
            return d;
        }
        if (left != null && !leftNoted) { leftNoted = true; Native.note(left); }
        return null;
    }

    static void open(GameActivity g, int mode) {
        if (session != null) {
            session.game = new WeakReference<>(g);
            session.launch();
            return;
        }
        Display d = target(g, mode);
        if (d == null) return;
        try {
            Session next = new Session(g, d.getDisplayId());
            if (!next.app.bindService(new Intent(g, Hold.class), next, BIND_AUTO_CREATE | BIND_IMPORTANT)) {
                next.app.unbindService(next);
                Native.note("[RED] second screen: could not bind the other display's service");
                return;
            }
            session = next;
        } catch (RuntimeException e) {
            Native.note("[RED] second screen: display " + d.getDisplayId() + " (" + d.getName() + ") refused the game's screen: " + e);
            return;
        }
        Native.note("second screen: opening the game's black screen on display " + d.getDisplayId() + " (" + d.getName() + ", DM_SECOND_SCREEN=" + mode + ")");
    }

    static void close() {
        Session previous = session;
        session = null;
        if (previous != null) previous.app.unbindService(previous);
    }

    @SuppressWarnings("deprecation")
    private void connect(Intent intent) {
        owner = intent.getParcelableExtra("owner");
        if (!Hold.active || owner == null) finish();
    }

    @Override protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        connect(intent);
    }

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        connect(getIntent());
        if (isFinishing()) return;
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
        if (top) send(FOCUS, null);
    }

    private boolean send(int what, Object event) {
        if (owner == null || (what != CLOSED && isFinishing())) return false;
        Message message = Message.obtain(null, what, event);
        try {
            owner.send(message);
            return true;
        } catch (RemoteException e) {
            finish();
            return false;
        } finally { message.recycle(); }
    }

    private static boolean pad(int source) {
        return (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD || (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
                || (source & InputDevice.SOURCE_DPAD) == InputDevice.SOURCE_DPAD;
    }

    // Until the focus is back, a controller's keys and sticks reach this window: they go to the game's
    @Override public boolean dispatchKeyEvent(KeyEvent e) {
        if (pad(e.getSource()) || e.getKeyCode() == KeyEvent.KEYCODE_BUTTON_MODE) return send(KEY, e);
        if (e.getKeyCode() == KeyEvent.KEYCODE_BACK) return true;
        return super.dispatchKeyEvent(e);
    }
    @Override public boolean dispatchGenericMotionEvent(MotionEvent e) {
        if (pad(e.getSource())) return send(MOTION, e);
        return super.dispatchGenericMotionEvent(e);
    }

    @Override protected void onDestroy() {
        if (shown == this) {
            shown = null;
            if (!isChangingConfigurations()) send(CLOSED, null);
        }
        super.onDestroy();
    }
}
