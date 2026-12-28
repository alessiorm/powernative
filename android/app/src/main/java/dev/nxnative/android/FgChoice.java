package dev.nxnative.android;

import java.util.ArrayList;
import java.util.List;

/**
 * Frame generation's choice (Lsfg's rows, the launcher's env, the in-game panel): Off, Native FG or LSFG, each game's own else the main screen's default (OwnSetting,
 * with Lsfg's other keys). Pure Java over OwnSetting.Store, so FgChoiceJvmTest checks it on the JVM.
 *
 * Stored so that the switch keeps its meaning in every build:
 * <pre>
 *   key                values                      written here
 *   lsfg(@id)          on/off (every build)        yes: Off writes false, an engine true
 *   lsfg_engine(@id)   0 LSFG, 1 Native FG         yes, with an engine (Off keeps the engine last picked); other values read as LSFG
 *   fg_mode            0 Off, 1 Native FG, 2 LSFG  never (read only: the main screen's choice of earlier test builds, when no lsfg_engine is set)
 * </pre>
 */
final class FgChoice {
    private FgChoice() {}

    static final int OFF = -1, LSFG = 0, NATIVE = 1;   // the engines: nxhost_framegen_engine's true is Native FG
    static final String KEY = "lsfg_engine";

    /** One write to the settings file: put a boolean or an int */
    static final class Op {
        final String key; final Object value;   // Boolean or Integer
        Op(String key, Object value) { this.key = key; this.value = value; }
        @Override public String toString() { return key + "=" + value; }
    }

    /** The engine (LSFG or NATIVE) of a game (titleId null: the main screen's default): its own, else the default, else an earlier build's fg_mode, else LSFG */
    static int engine(OwnSetting.Store s, String titleId) {
        int old = s.has(KEY) || !s.has("fg_mode") ? LSFG : s.num("fg_mode", 0) == 1 ? NATIVE : LSFG;
        return OwnSetting.num(s, KEY, titleId, old) == NATIVE ? NATIVE : LSFG;
    }
    static boolean on(OwnSetting.Store s, String titleId) { return OwnSetting.bool(s, "lsfg", titleId, false); }
    /** OFF, or the engine */
    static int choice(OwnSetting.Store s, String titleId) { return on(s, titleId) ? engine(s, titleId) : OFF; }

    /** The writes for a pick (OFF or an engine) of a game (titleId null: the main screen's default) */
    static List<Op> pick(String titleId, int choice) {
        List<Op> ops = new ArrayList<>();
        ops.add(new Op(OwnSetting.key("lsfg", titleId), choice != OFF));
        if (choice != OFF) ops.add(new Op(OwnSetting.key(KEY, titleId), choice == NATIVE ? NATIVE : LSFG));
        return ops;
    }

    /** The overlay's word for the engine that runs, from the host's status ("<state> <reason>", Native.frameGenStatus) and the pick: Native FG picked on a game the
     *  host runs LSFG for ("Native FG is not available for this game: ...") reads LSFG */
    static String overlayWord(String status, int engine) {
        String st = status == null ? "" : status;
        if (st.contains("Native FG is not available")) return "LSFG";
        if (st.contains("(Native FG)")) return "Native FG";
        return engine == NATIVE ? "Native FG" : "LSFG";
    }

    /** Native FG is running now: the host's status says it generates ("1 generating (Native FG)"), or it is on and not generating ("2 ...": a still picture, a map) with
     *  Native FG the game's engine; never the fallback to LSFG ("Native FG is not available for this game: ...") */
    static boolean nativeLive(String status, int engine) {
        String st = status == null ? "" : status;
        if (st.contains("Native FG is not available")) return false;
        return st.startsWith("1 ") ? st.contains("(Native FG)") : st.startsWith("2 ") && engine == NATIVE;
    }
}
