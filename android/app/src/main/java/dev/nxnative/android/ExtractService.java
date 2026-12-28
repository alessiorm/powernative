package dev.nxnative.android;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.IBinder;
import android.os.SystemClock;
import android.util.Log;

/**
 * Ours: keeps the app's process running while NspExtract unpacks Switch files. Without a foreground service Android freezes the app as soon as another app is in front,
 * and the extraction stands still (2026-11-18, Tears of the Kingdom's update under YouTube). Same process as the extraction; it ends itself once NspExtract is no longer busy,
 * so a quick failure never stops it before startForeground (that would crash the app)
 */
public final class ExtractService extends Service {
    private static final String TAG = "nxnative";
    private static final String CHANNEL = "extract";
    private static final int NOTE = 0x5a4;   // not PackService's 1 nor LayerService's 0x5a3

    /** From the activity that starts the extraction (in front: Android allows the start) */
    static void start(Context c) {
        try {
            c.startForegroundService(new Intent(c, ExtractService.class));
        } catch (RuntimeException e) {   // refused: the extraction still runs, only while the app is in front
            Log.w(TAG, "nsp: no foreground service: " + e);
        }
    }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        try {
            NotificationManager nm = getSystemService(NotificationManager.class);
            nm.createNotificationChannel(new NotificationChannel(CHANNEL, Tx.s(R.string.add_switch_files_adding), NotificationManager.IMPORTANCE_LOW));
            Notification n = new Notification.Builder(this, CHANNEL).setSmallIcon(R.drawable.ic_banana_mono).setOnlyAlertOnce(true).setOngoing(true)
                    .setCategory(Notification.CATEGORY_PROGRESS).setContentTitle(Tx.s(R.string.add_switch_files_adding)).setContentText(Tx.s(R.string.add_switch_files_extracting)).build();
            startForeground(NOTE, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
        } catch (RuntimeException e) {   // ForegroundServiceStartNotAllowedException, or dataSync's daily time used up
            Log.w(TAG, "nsp: no foreground: " + e);
            stopSelf();
            return START_NOT_STICKY;
        }
        new Thread(() -> {
            while (NspExtract.busy()) SystemClock.sleep(1000);
            stopForeground(STOP_FOREGROUND_REMOVE);
            stopSelf();
        }, "nx-nsp-keep").start();
        return START_NOT_STICKY;
    }

    /** Android 14+'s daily dataSync limit: the extraction goes on while the app is in front */
    @Override public void onTimeout(int startId, int fgsType) {
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf();
    }

    @Override public IBinder onBind(Intent intent) { return null; }
}
