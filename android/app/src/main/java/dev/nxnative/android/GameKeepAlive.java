package dev.nxnative.android;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.IBinder;
import android.util.Log;

/**
 * Keeps a suspended game's process from being the first one Android's low memory killer ends.
 * <p>
 * A game in the background is suspended (no CPU, GPU or audio: GameActivity.onStop, Native.lifecycle), but its process stays as large as it was: Ocarina of Time holds
 * about 9.5 GB with what it has in swap. As a background process it is ranked with the apps Android ends first (oom_score_adj 700), and the largest of those goes first,
 * so opening another app ended the game and everything since its last save (2026-11-30, AYN Odin 3: `LOW_MEMORY`, pss 9.5 GB, within a minute of going to the
 * background). A foreground service in the game's own process ranks the process with what the player perceives (adj 200), which the killer only ends when memory is
 * short for everything. Asked for while the game's screen shows (Android 12 and later refuse to start one from the background), at each return until it runs, it runs
 * for the whole process: the process ends with the game (GameActivity.endProcess), and the service with it.
 * <p>
 * Not sticky, but Android can still deliver a start request after the process that sent it ended, in a new process with no game: there the service shows its
 * notification (a start through startForegroundService must) and stops at once, without the host's log (Native is loaded only by a game's start).
 * The notification says the game is kept; without the notification permission Android still runs the service, it only hides the notification.
 */
public final class GameKeepAlive extends Service {
    private static final String TAG = "GameKeepAlive";
    private static final String CHANNEL = "game_kept";
    private static final int ID = 0x6b61;

    /** The service runs in the foreground in this process (set once startForeground took it, cleared in onDestroy) */
    private static volatile boolean on;
    /** A game's host runs in this process (ensure is called only once it started, after Native.load): the host's log is there */
    private static volatile boolean gameUp;

    /** From GameActivity at each resume once the game runs: asks for the service unless it already runs. A refusal or a service that could not go to the
     *  foreground is asked for again at the next return; the game goes on as before meanwhile */
    static void ensure(Context c, String title) {
        gameUp = true;
        if (on) return;
        try {
            c.startForegroundService(new Intent(c, GameKeepAlive.class).putExtra("title", title == null ? "" : title));
        } catch (RuntimeException e) {
            Native.note("keep-alive service not started (asked again at the next return): " + e);
        }
    }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        NotificationManager nm = getSystemService(NotificationManager.class);
        // Low: no sound and no heads-up, but in the shade as a foreground service's notification must be (min is below what Android documents for one)
        if (nm != null) nm.createNotificationChannel(new NotificationChannel(CHANNEL, Tx.s(R.string.game_kept_channel), NotificationManager.IMPORTANCE_LOW));
        String title = intent == null ? null : intent.getStringExtra("title");
        Notification n = new Notification.Builder(this, CHANNEL)
                .setSmallIcon(R.drawable.ic_banana_mono)
                .setContentTitle(title == null || title.isEmpty() ? Tx.s(R.string.game_kept_title) : title)
                .setContentText(Tx.s(R.string.game_kept_text))
                .setOngoing(true)
                .build();
        try {
            startForeground(ID, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
        } catch (RuntimeException e) {
            note("keep-alive service refused by Android (asked again at the next return): " + e);
            stopSelf();
            return START_NOT_STICKY;
        }
        if (!gameUp) {   // a start request delivered after its game's process ended: nothing to keep
            Log.i(TAG, "no game in this process: the keep-alive service stops");
            stopForeground(STOP_FOREGROUND_REMOVE);
            stopSelf();
            return START_NOT_STICKY;
        }
        if (!on) note("keep-alive service on: the game's process ranks as perceptible while it is in the background");
        on = true;
        return START_NOT_STICKY;
    }

    @Override public void onDestroy() {
        on = false;
        super.onDestroy();
    }

    /** The host's log when a game runs in this process, else logcat (the host library is not loaded) */
    private static void note(String line) {
        if (gameUp) Native.note(line);
        else Log.i(TAG, line);
    }

    @Override public IBinder onBind(Intent intent) { return null; }
}
