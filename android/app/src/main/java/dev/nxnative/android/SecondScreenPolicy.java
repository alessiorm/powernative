package dev.nxnative.android;

/** Values stored in DM_SECOND_SCREEN. Only an explicit Any display may take an external screen. */
final class SecondScreenPolicy {
    static final int OFF = 0, BUILT_IN = 1, ANY = 2, AUTO = 3;

    static int parse(String value) {
        if (value == null) return OFF;
        switch (value) {
            case "1": return BUILT_IN;
            case "2": return ANY;
            case "3": return AUTO;
            default: return OFF;
        }
    }

    static boolean eligible(int mode, boolean gameInternal, boolean otherInternal) {
        return mode == ANY || (mode == BUILT_IN || mode == AUTO) && gameInternal && otherInternal;
    }

    // PSI reports cumulative microseconds with at least one task stalled on memory.
    // Use the short interval between samples so a burst is visible before the 10 s average rises.
    static long stalledMicros(String line) {
        if (line == null || !line.startsWith("some ")) return -1;
        int at = line.indexOf(" total=");
        if (at < 0) return -1;
        try { return Long.parseLong(line.substring(at + 7).trim()); }
        catch (NumberFormatException e) { return -1; }
    }

    static final class Stalls {
        private long previous = -1, timeMs;

        boolean update(long nowMs, long micros) {
            long elapsed = nowMs - timeMs;
            long delta = micros - previous;
            // The texture cache's 10% pressure mark, over one sample window.
            boolean pressed = previous >= 0 && micros >= previous && elapsed > 0 && delta >= elapsed * 100;
            previous = micros;
            timeMs = nowMs;
            return pressed;
        }
    }

    // Leave one extra low-memory threshold for allocations between samples and starting the activity.
    static boolean pressure(boolean low, long available, long threshold) {
        return low || threshold > 0 && available <= 2 * threshold;
    }
}
