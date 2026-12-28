package dev.nxnative.android;

import java.util.Locale;

/**
 * PackService's automatic pause (ONDEVICE.md "The service and the screen"), with no Android classes so PackPolicyJvmTest runs it:
 * <ul>
 * <li>a game is running (:game process): Prepare pauses so the packer stops competing for CPU and memory; the launcher resumes it when the player returns;</li>
 * <li>battery below 20 % and not charging: the job waits (the card says battery, never heat);</li>
 * <li>from SEVERE the next step uses one worker. At CRITICAL the job waits until the phone has cooled to MODERATE or lower.</li>
 * </ul>
 */
final class PackPolicy {
    // Final assembly can use another 1.5 GiB. Keep Android's low-memory reserve free.
    // On small devices limit the target to a third of RAM so smaller packs can still run.
    static boolean packReady(boolean low, long available, long threshold, long total) {
        return !low && available - threshold >= Math.min(1536L << 20, total / 3);
    }

    private PackPolicy() {}

    /** PowerManager.THERMAL_STATUS_* (API 29) */
    static final int NONE = 0, LIGHT = 1, MODERATE = 2, SEVERE = 3, CRITICAL = 4, EMERGENCY = 5, SHUTDOWN = 6;
    static final int BATTERY_MIN = 20;

    /** Why the job waits, or null when it may run. */
    static String reason(int batteryPct, boolean charging, int thermal, String was, boolean heatOverride) {
        return reason(batteryPct, charging, thermal, was, heatOverride, false);
    }

    /** A critical thermal hold continues at severe status, where an unpaused job can still use one worker. */
    static String reason(int batteryPct, boolean charging, int thermal, String was, boolean heatOverride, boolean gameRunning) {
        if (gameRunning) return "game";
        if (thermal >= CRITICAL || (thermal >= SEVERE && "thermal".equals(was) && !heatOverride)) return "thermal";
        return batteryPct < BATTERY_MIN && !charging ? "battery" : null;
    }

    /** Go on anyway can lift the remaining severe hold once critical status has cleared. */
    static boolean canOverride(String reason, int thermal) { return "thermal".equals(reason) && thermal < CRITICAL; }

    /** The workers a step uses: what it would (wanted), one from SEVERE heat, never fewer than one */
    static int workers(int wanted, int thermal) { return thermal >= SEVERE ? 1 : Math.max(1, wanted); }

    static String thermalName(int s) {
        switch (s) {
            case NONE: return "none";
            case LIGHT: return "light";
            case MODERATE: return "moderate";
            case SEVERE: return "severe";
            case CRITICAL: return "critical";
            case EMERGENCY: return "emergency";
            case SHUTDOWN: return "shutdown";
            default: return "unknown";
        }
    }

    /** The readings behind a decision, for the step's log and the card: "thermal status 3 (severe), headroom 0.62, battery 80 %, charging" */
    static String readings(int batteryPct, boolean charging, int thermal, float headroom) {
        return "thermal status " + thermal + " (" + thermalName(thermal) + "), headroom " + (Float.isNaN(headroom) ? "not known" : String.format(Locale.ROOT, "%.2f", headroom))
                + ", battery " + batteryPct + " %" + (charging ? ", charging" : "");
    }
}
