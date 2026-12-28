package dev.nxnative.android;

import android.os.Handler;
import android.os.Looper;

/** One deliberate Stop per game process. Keep the surface attached while the guest
 * handles Exit. A program switch is handled by the host and never enters here. */
final class ExitRequest {
    private static boolean asked;   // owned by the main thread, shared across activity recreation
    private static final int TIMEOUT_MS = 15000;

    private ExitRequest() {}

    static void then(Runnable end) {
        if (asked) return;
        asked = true;
        Handler main = new Handler(Looper.getMainLooper());
        // Bound the entire request, including a stalled native lifecycle lock.
        Runnable deadline = () -> {
            Native.note("[RED] Stop timed out waiting for the game to handle Exit");
            end.run();
        };
        main.postDelayed(deadline, TIMEOUT_MS);
        new Thread(() -> {
            int result;
            try { result = Native.requestExit(TIMEOUT_MS); }
            catch (UnsatisfiedLinkError unavailable) { result = -1; }   // startup failed before the host loaded
            int status = result;
            main.post(() -> {
                if (!main.hasCallbacks(deadline)) return;
                main.removeCallbacks(deadline);
                if (status == 1) Native.note("Stop: game left the exit handling section");
                if (status == 2) Native.note("[RED] Stop timed out waiting for the exit handling section");
                end.run();
            });
        }, "exit-request").start();
    }
}
