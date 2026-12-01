package dev.nxnative.android;

/**
 * App-wide master audio volume steps (0..100 % in 5 % steps, default 100 %): shared by Settings (default + UI sounds),
 * Game settings (per-game override), SidePanel › General (live slider), and GameActivity (DM_AUDIO_VOLUME). Pure Java: checked on the JVM (PanelJvmTest).
 */
final class AppVolume {
    private AppVolume() {}

    static final int MIN = 0, MAX = 100, STEP = 5, DEFAULT = 100;
    static final int STEPS = (MAX - MIN) / STEP;

    /** Clamp a stored or intent volume percent to [MIN, MAX]. */
    static int clamp(int pct) { return Math.max(MIN, Math.min(MAX, pct)); }

    /** Slider step index (0..STEPS) closest to pct. */
    static int stepOf(int pct) { return Math.round((clamp(pct) - MIN) / (float) STEP); }

    /** Volume percent represented by a slider step index. */
    static int pctOfStep(int step) { return clamp(MIN + Math.max(0, Math.min(STEPS, step)) * STEP); }

    /** Normalized linear output gain [0.0f, 1.0f] passed to Native.audioVolume and UiSound. */
    static float gain(int pct) { return clamp(pct) / 100f; }

    /** Human-readable volume label ("Muted" at 0 %, "<n> %" otherwise). */
    static String label(int pct) {
        int v = clamp(pct);
        return v == 0 ? Words.s("common_muted", "Muted") : v + " %";
    }

    /** Display labels for every slider step from 0 % (Muted) through 100 %. */
    static String[] names() {
        String[] out = new String[STEPS + 1];
        for (int i = 0; i <= STEPS; i++) out[i] = label(pctOfStep(i));
        return out;
    }

    /** Host environment line for pct, or null at full volume (100 %). */
    static String envLine(int pct) {
        int v = clamp(pct);
        return v >= MAX ? null : "DM_AUDIO_VOLUME=" + v;
    }
}
