package dev.nxnative.android;

import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * FgChoice on the JVM (dm/tools/tests/test_android_fgchoice.py): the choice of a game (its own, else the main screen's default), the engine read from lsfg_engine, else
 * an earlier test build's fg_mode, else LSFG; the writes of each pick (lsfg always, lsfg_engine with an engine, nothing else); the overlay's word. Prints "ok".
 */
public final class FgChoiceJvmTest {
    private static final class Mem implements OwnSetting.Store {
        final Map<String, Object> m = new HashMap<>();
        @Override public boolean has(String k) { return m.containsKey(k); }
        @Override public boolean bool(String k, boolean d) { Object v = m.get(k); return v instanceof Boolean ? (Boolean) v : d; }
        @Override public int num(String k, int d) { Object v = m.get(k); return v instanceof Integer ? (Integer) v : d; }
        @Override public float real(String k, float d) { Object v = m.get(k); return v instanceof Float ? (Float) v : d; }
        void apply(List<FgChoice.Op> ops) { for (FgChoice.Op o : ops) m.put(o.key, o.value); }
    }
    private static void check(boolean ok, String what) { if (!ok) throw new AssertionError(what); }

    public static void main(String[] args) {
        String g = "04007EF01F8AE000", o = "0100000000010000";
        int L = FgChoice.LSFG, N = FgChoice.NATIVE, OFF = FgChoice.OFF;

        // nothing set: Off, the engine LSFG; an old "on" (lsfg true, no engine) reads as LSFG
        Mem s = new Mem();
        check(FgChoice.choice(s, g) == OFF && FgChoice.choice(s, null) == OFF && FgChoice.engine(s, g) == L, "nothing set: Off, LSFG");
        s.m.put("lsfg", true);
        check(FgChoice.choice(s, g) == L && FgChoice.choice(s, null) == L, "an old on: LSFG");

        // a game's own pick: Native FG for it only; the default stays
        s.apply(FgChoice.pick(g, N));
        check(FgChoice.choice(s, g) == N && FgChoice.choice(s, o) == L && FgChoice.choice(s, null) == L, "the game's own Native FG");
        check(s.m.get("lsfg@" + g).equals(true) && s.m.get("lsfg_engine@" + g).equals(N) && !s.has("lsfg_engine"), "its keys");
        // Off for the game keeps its engine (picked again later)
        s.apply(FgChoice.pick(g, OFF));
        check(FgChoice.choice(s, g) == OFF && FgChoice.engine(s, g) == N && s.m.get("lsfg_engine@" + g).equals(N), "Off keeps the engine");
        // the default's pick reaches a game without its own
        s.apply(FgChoice.pick(null, N));
        check(FgChoice.choice(s, o) == N && FgChoice.choice(s, g) == OFF, "the default's Native FG for a game without its own");
        // the writes: lsfg always, lsfg_engine with an engine
        for (int pick : new int[] {OFF, N, L})
            for (String id : new String[] {g, null}) {
                List<FgChoice.Op> ops = FgChoice.pick(id, pick);
                check(ops.size() == (pick == OFF ? 1 : 2), "write count");
                check(ops.get(0).key.equals(OwnSetting.key("lsfg", id)) && ops.get(0).value.equals(pick != OFF), "lsfg");
                if (pick != OFF) check(ops.get(1).key.equals(OwnSetting.key(FgChoice.KEY, id)) && ops.get(1).value.equals(pick), "lsfg_engine");
            }

        // an earlier test build's main-screen choice (fg_mode) when no engine is stored; lsfg_engine wins over it
        Mem f = new Mem(); f.m.put("fg_mode", 1); f.m.put("lsfg", true);
        check(FgChoice.choice(f, g) == N && FgChoice.choice(f, null) == N, "fg_mode 1: Native FG");
        f.m.put("fg_mode", 2); check(FgChoice.engine(f, g) == L, "fg_mode 2: LSFG");
        f.m.put("fg_mode", 1); f.m.put("lsfg_engine", L); check(FgChoice.engine(f, g) == L, "lsfg_engine before fg_mode");
        f.m.put("lsfg_engine@" + g, N); check(FgChoice.engine(f, g) == N && FgChoice.engine(f, o) == L, "a game's own engine");
        // a value this build does not know (another build's engine) reads as LSFG
        Mem u = new Mem(); u.m.put("lsfg", true); u.m.put("lsfg_engine", 2);
        check(FgChoice.choice(u, g) == L, "an unknown engine: LSFG");

        // the overlay's word: the host's status, else the pick
        check(FgChoice.overlayWord("1 generating (Native FG)", L).equals("Native FG"), "status Native FG");
        check(FgChoice.overlayWord("2 on, Native FG is not available for this game: no fg_mv row", N).equals("LSFG"), "fallback reads LSFG");
        check(FgChoice.overlayWord("2 on, waiting for a steady frame rate", N).equals("Native FG") && FgChoice.overlayWord(null, L).equals("LSFG"), "the pick");
        // Native FG running (the restart note after an upscaler change): it generates, or on and not generating with Native FG the engine; never the fallback
        check(FgChoice.nativeLive("1 generating (Native FG)", L) && !FgChoice.nativeLive("1 generating", N), "generating");
        check(FgChoice.nativeLive("2 on, waiting for a steady frame rate", N) && !FgChoice.nativeLive("2 on, waiting for a steady frame rate", L), "on, not generating");
        check(!FgChoice.nativeLive("2 on, Native FG is not available for this game: no fg_mv row", N) && !FgChoice.nativeLive("0 off", N) && !FgChoice.nativeLive(null, N), "fallback, off");
        System.out.println("ok");
    }
}
