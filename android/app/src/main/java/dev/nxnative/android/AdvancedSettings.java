package dev.nxnative.android;

import android.content.Context;
import android.content.SharedPreferences;

import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;

/**
 * What the player set on the Advanced pages (AdvancedTable's rows), kept as their own preferences, "adv:<NAME>" for every game and "adv:<NAME>@<title ID>" for one (Prefs.gameKey);
 * no entry is Auto: nothing is written and the app, the game's profile or the host decides. They reach the host as KEY=value lines before env.txt's, so a line of env.txt and the
 * game's Extra environment win (GameActivity); each one in effect is a [adv] line of the run's log.
 */
final class AdvancedSettings {
    private AdvancedSettings() {}

    private static final String PREFIX = "adv:";
    private static List<AdvancedTable.Row> cache;

    /** The table from the APK's assets (empty when the asset is missing: an APK built without it shows an empty page) */
    static synchronized List<AdvancedTable.Row> table(Context c) {
        if (cache == null) {
            try (InputStream in = c.getAssets().open(AdvancedTable.ASSET)) {
                cache = AdvancedTable.parse(new String(Streams.readAll(in), StandardCharsets.UTF_8));
            } catch (IOException | IllegalArgumentException e) { cache = new ArrayList<>(); }
        }
        return cache;
    }

    private static Map<String, String> meanings;

    /** What a switch does, from docs/env_switches.tsv (assets/advanced/), for the developer rows; null when unknown */
    static synchronized String meaning(Context c, String name) {
        if (meanings == null) {
            try (InputStream in = c.getAssets().open(AdvancedTable.MEANINGS_ASSET)) { meanings = AdvancedTable.meanings(new String(Streams.readAll(in), StandardCharsets.UTF_8)); }
            catch (IOException e) { meanings = new java.util.HashMap<>(); }
        }
        return meanings.get(name);
    }

    private static String key(String name, String titleId) { return titleId == null ? PREFIX + name : Prefs.gameKey(PREFIX + name, titleId); }

    /** The value set for this game (titleId) or for every game (null); null: Auto */
    static String own(Context c, String name, String titleId) { return Prefs.of(c).getString(key(name, titleId), null); }

    /** The value in effect for a game: its own, else the global one; null: Auto */
    static String effective(Context c, String name, String titleId) {
        String v = titleId == null ? null : own(c, name, titleId);
        return v != null ? v : own(c, name, null);
    }

    static void set(Context c, String name, String titleId, String value) {
        SharedPreferences.Editor e = Prefs.of(c).edit();
        if (value == null) e.remove(key(name, titleId)); else e.putString(key(name, titleId), value);
        e.commit();
    }

    /** Auto again for every row: one game's (titleId) or all of them, the global ones and every game's (null) */
    static void resetAll(Context c, String titleId) {
        SharedPreferences p = Prefs.of(c);
        SharedPreferences.Editor e = p.edit();
        for (String k : new ArrayList<>(p.getAll().keySet())) {
            if (!k.startsWith(PREFIX)) continue;
            if (titleId == null || k.endsWith("@" + titleId)) e.remove(k);
        }
        e.commit();
    }

    /** How many rows are set: for a game its own and the global ones, or for the global page the global ones */
    static int count(Context c, String titleId) { return active(c, titleId, null).size(); }

    /** name -> {value, "game" | "global"} for every row set that the table still lists, can set and accepts; the others are ignored (a row an update removed, a value it no longer takes) */
    static Map<String, String[]> active(Context c, String titleId, Set<String> protectedKeys) {
        Map<String, String[]> out = new LinkedHashMap<>();
        for (AdvancedTable.Row r : table(c)) {
            if (!r.editable() || !r.forGame(titleId) || protectedKeys != null && protectedKeys.contains(r.name)) continue;
            String g = titleId == null ? null : own(c, r.name, titleId), v = g != null ? g : own(c, r.name, null);
            if (v != null && r.accepts(v)) out.put(r.name, new String[] {v, g != null ? "game" : "global"});
        }
        return out;
    }

    /** The KEY=value lines for the host's environment (they come before env.txt's lines) */
    static List<String> lines(Context c, String titleId, Set<String> protectedKeys) {
        List<String> out = new ArrayList<>();
        for (Map.Entry<String, String[]> e : active(c, titleId, protectedKeys).entrySet()) out.add(e.getKey() + "=" + e.getValue()[0]);
        return out;
    }

    /**
     * The log lines: each override in effect with where it came from; fromFiles are the player's own lines of env.txt / the game's Extra environment, in the order GameActivity applies them.
     * known: the switch names of this build (GameActivity.KNOWN_SWITCHES): any other name is not written
     */
    static List<String> notes(Context c, String titleId, Set<String> protectedKeys, Set<String> known, List<String[]> fromFiles) {
        List<String> out = new ArrayList<>();
        for (Map.Entry<String, String[]> e : active(c, titleId, protectedKeys).entrySet())
            out.add(line(table(c), known, e.getKey(), e.getValue()[0], "Advanced, " + e.getValue()[1]));
        for (String[] f : fromFiles) {   // {line, source}
            if (f == null || f.length < 2 || f[0] == null) continue;
            String l = f[0].trim();   // the env reader's own trim (GameActivity.envLines)
            int i = l.indexOf('=');
            if (i > 0 && l.startsWith("DM")) out.add(line(table(c), known, l.substring(0, i).trim(), l.substring(i + 1).trim(), f[1]));
        }
        if (out.isEmpty()) out.add("[adv] none: no Advanced row is set and no DM_ line of env.txt or Extra environment");
        return out;
    }

    private static final java.util.regex.Pattern KEY = java.util.regex.Pattern.compile("[A-Z_][A-Z0-9_]{0,63}");
    private static final java.util.regex.Pattern NUMBER = java.util.regex.Pattern.compile("-?[0-9]{1,10}(\\.[0-9]{1,6})?");
    /** Switches whose value is a path even when it does not look like one: <path> */
    private static final Set<String> HIDDEN = new java.util.HashSet<>(java.util.Arrays.asList(
            "DM_ROMFS_OVERLAY", "DM_VK_DRIVER", "DM_CHEATS", "DM_LSFG_DLL"));
    /** Where a line came from: only these words reach the log (a source is never free text) */
    private static final Set<String> SOURCES = new java.util.HashSet<>(java.util.Arrays.asList(
            "env.txt", "Extra environment", "Advanced, game", "Advanced, global"));

    /** Driver debug variables (Mesa's Turnip / freedreno): their documented flags, which say what a log was run with; any other value is <set> */
    private static final java.util.Map<String, Set<String>> GPU_FLAGS = new java.util.HashMap<>();
    static {
        GPU_FLAGS.put("TU_DEBUG", new java.util.HashSet<>(java.util.Arrays.asList("startup", "nir", "nobin", "sysmem", "gmem", "forcebin", "layout", "noubwc", "nomultipos",
                "nolrz", "nolrzfc", "perf", "perfc", "flushall", "syncdraw", "push_consts_per_stage", "rast_order", "unaligned_store", "log_skip_gmem_ops", "dynamic", "bos",
                "3d_load", "fdm", "noconform", "rd", "hiprio", "noconcurrentresolves", "noconcurrentunresolves", "dumpas", "nobinmerging", "fp16")));
        GPU_FLAGS.put("FD_MESA_DEBUG", new java.util.HashSet<>(java.util.Arrays.asList("msgs", "disasm", "dclear", "ddraw", "nobin", "nogmem", "nohw", "noscis", "direct",
                "gmem", "perf", "nolrz", "flush", "inorder", "bstat", "nogrow", "lrz", "noindirect", "noblit", "hiprio", "ttile", "perfcntrs", "noubwc", "nofp16", "layout",
                "abort", "fp16", "sysmem", "serialc", "log")));
    }
    static String gpuFlags(Set<String> allowed, String value) {
        if (value.isEmpty()) return "";
        for (String t : value.split(",", -1)) if (!allowed.contains(t.trim().toLowerCase(java.util.Locale.ROOT))) return "<set>";
        return value.trim().toLowerCase(java.util.Locale.ROOT).replace(" ", "");
    }

    /**
     * The value grammars of the switches whose value the log may show, for those the Advanced table does not type (its toggle, choice and number rows are checked against
     * their own choices and range): each a closed set of words or a bounded number. Any other switch's value is <set>, whatever it looks like
     */
    private static final java.util.Map<String, java.util.function.Predicate<String>> SHOWN = new java.util.HashMap<>();
    private static java.util.function.Predicate<String> words(String... w) { Set<String> s = new java.util.HashSet<>(java.util.Arrays.asList(w)); return s::contains; }
    private static java.util.function.Predicate<String> range(double lo, double hi) {
        return v -> { if (!NUMBER.matcher(v).matches()) return false; double d = Double.parseDouble(v); return d >= lo && d <= hi; };
    }
    private static void shown(java.util.function.Predicate<String> p, String... keys) { for (String k : keys) SHOWN.put(k, p); }
    static {
        shown(words("0", "1"), "DM_LSFG", "DM_VK_GPL", "DM_VK_MESH", "DM_VK_VALIDATE", "DM_VK_VEGETATION", "DM_VK_INSTANCE", "DM_VK_CLASSIC_RP", "DM_VK_ADPF_SPAN_ANY",
                "DM_VK_LAYER", "DM_VK_STRETCH", "DM_FPS_HOLD60", "DM_FPS_DECOUPLE", "DM_XBOX_LABELS", "DM_MEM_FILEBACK", "DM_VK_FSR", "DM_VK_PRESENT_NEAREST", "DM_ONLINE",
                "DM_RUMBLE", "DM_OPMODE");
        shown(range(0, 9), "DM_VK_CRUMBS", "DM_VK_NDSR");
        shown(range(0, 2), "DM_PAD_LABELLED", "DM_VK_RAM_SAVER");
        shown(range(0, 4), "DM_VK_PSO_ASYNC");
        shown(range(0, 240), "DM_FPS_LIMIT", "DM_FPS_TARGET");
        shown(range(1, 100), "DM_VK_PICTURE_SIZE");
        shown(range(0, 10), "DM_MOTION_SENS", "DM_VK_NDSR_SHARP", "DM_VK_FSR_SHARP");
        shown(words("segment", "submission"), "DM_NVN_GPU_TS");
        shown(words("ja", "en-US", "en-GB", "fr", "fr-CA", "de", "it", "es", "es-419", "nl", "pt", "pt-BR", "ru", "ko", "zh-Hans", "zh-Hant", "pl", "th"), "DM_LANG");
        shown(words("system"), "DM_VK_DRIVER");   // the driver choice by name; a driver's folder is a path
    }

    /** DM_COOP: its mode word only (off, 0, auto, join, host: the part before the first ':'), else <set>; the address and port never. Not a check of what the host takes */
    static String coopMode(String v) {
        String m = v.indexOf(':') >= 0 ? v.substring(0, v.indexOf(':')) : v;
        return words("off", "0", "auto", "join", "host").test(m) ? m : "<set>";
    }

    /** A value the Advanced table types (a toggle or choice with choices, a number row with a range), when it is one of them; null when the table does not type the switch */
    private static String typed(List<AdvancedTable.Row> rows, String key, String value) {
        AdvancedTable.Row r = rows == null ? null : AdvancedTable.find(rows, key);
        if (r == null || r.type.equals("text") || r.type.equals("toggle") && r.options().isEmpty() || r.type.equals("choice") && r.options().isEmpty()) return null;
        if (r.type.equals("number") && (r.range() == null || !NUMBER.matcher(value).matches())) return null;
        return r.accepts(value) ? value : null;
    }

    /**
     * A value for the shared log. Shown only when it is in the switch's closed grammar: the Advanced table's choices or range, SHOWN, a driver variable's documented flags, DM_COOP's
     * mode word. Otherwise a placeholder: <path> for a path switch, <users> for DM_USERS, <set> for any other value; "" stays "". A path, a user name, an address, a room code or
     * free text never
     */
    static String logValue(List<AdvancedTable.Row> rows, String key, String value) {
        if (value.isEmpty()) return "";
        if (GPU_FLAGS.containsKey(key)) return gpuFlags(GPU_FLAGS.get(key), value);
        if (key.equals("DM_COOP")) return coopMode(value);
        if (key.equals("DM_USERS")) return "<users>";
        java.util.function.Predicate<String> p = SHOWN.get(key);
        if (p != null && p.test(value)) return value;
        String t = typed(rows, key, value);
        if (t != null) return t;
        if (HIDDEN.contains(key) || AdvancedTable.redact(key, value).equals("<path>")) return "<path>";
        return "<set>";
    }

    /** One [adv] line for a DM_ line or a switch: the name when this build knows it as a switch (else <unknown-setting>, whose value is not shown), then logValue; the source as a fixed label */
    static String line(List<AdvancedTable.Row> rows, Set<String> known, String key, String value, String source) {
        boolean ok = known != null && known.contains(key);
        return "[adv] " + (ok ? key : "<unknown-setting>") + "=" + (ok ? logValue(rows, key, value) : "<text>") + " (" + (SOURCES.contains(source) ? source : "<source>") + ")";
    }

    /**
     * The host environment's echo in the log ([nxlaunch] env lines, written by nxlaunch.c from this list): one KEY=value per entry of env, by the [adv] rule. Entries in
     * [userFrom, userTo) are the player's (Advanced, env.txt, Extra environment): their name shows only when this build knows it as a switch; the launcher's own entries keep
     * their names. Every value goes through logValue
     */
    static String[] envEcho(Context c, Set<String> known, List<String> env, int userFrom, int userTo) {
        String[] out = new String[env.size()];
        for (int i = 0; i < out.length; i++) {
            String kv = env.get(i);
            int eq = kv == null ? -1 : kv.indexOf('=');
            String key = eq > 0 ? kv.substring(0, eq) : "";
            boolean player = i >= userFrom && i < userTo;
            boolean named = KEY.matcher(key).matches() && (!player || known != null && known.contains(key) || GPU_FLAGS.containsKey(key) || key.equals("FD_DEV_FEATURES"));
            out[i] = named ? key + "=" + logValue(table(c), key, kv.substring(eq + 1)) : "<unknown-setting>=<text>";
        }
        return out;
    }
}
