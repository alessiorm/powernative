package dev.nxnative.android;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Map;

/**
 * User-defined quick-menu items loaded from &lt;app files&gt;/quickmenu.json (plain Java, JVM-testable via PanelJvmTest).
 * Missing or malformed input yields an empty list without throwing so the built-in SidePanel stays intact.
 */
final class QuickMenu {
    private QuickMenu() {}

    static final class Item {
        final String name, env, mode;
        final String[] values, labels, games;
        final boolean persist;

        Item(String name, String env, String[] values, String[] labels, String[] games, String mode, boolean persist) {
            this.name = name;
            this.env = env;
            this.values = values;
            this.labels = labels;
            this.games = games;
            this.mode = mode;
            this.persist = persist;
        }

        boolean isLive() { return "live".equals(mode); }
        boolean isRestart() { return "restart".equals(mode); }
        boolean isToggle() { return values.length == 2 && "0".equals(values[0]) && "1".equals(values[1]); }

        boolean matchesGame(String titleId) {
            if (games == null || games.length == 0) return true;
            if (titleId == null) return false;
            for (String g : games) if (g.equalsIgnoreCase(titleId)) return true;
            return false;
        }
    }

    static List<Item> parse(String jsonText) { return parse(jsonText, null); }

    static List<Item> parse(String jsonText, String[] errOut) {
        if (jsonText == null || jsonText.trim().isEmpty()) return Collections.emptyList();
        Object root;
        try { root = Json.parse(jsonText); }
        catch (IllegalArgumentException e) {
            if (errOut != null && errOut.length > 0) errOut[0] = e.getMessage();
            return Collections.emptyList();
        }
        Object rawList = root instanceof Map<?, ?> ? ((Map<?, ?>) root).get("items") : root;
        if (!(rawList instanceof List<?>)) return Collections.emptyList();
        List<Item> out = new ArrayList<>();
        for (Object entry : (List<?>) rawList) {
            if (!(entry instanceof Map<?, ?>)) continue;
            Item it = parseItem((Map<?, ?>) entry);
            if (it != null) out.add(it);
        }
        return out;
    }

    private static Item parseItem(Map<?, ?> m) {
        String name = Json.str(m, "name");
        String env = Json.str(m, "env");
        if (name == null || env == null) return null;
        name = name.trim();
        env = env.trim();
        if (name.isEmpty() || hasControl(name) || !isValidEnvKey(env)) return null;

        Object rawVals = m.get("values");
        if (!(rawVals instanceof List<?>)) return null;
        List<?> vList = (List<?>) rawVals;
        if (vList.size() < 2) return null;
        String[] values = new String[vList.size()];
        for (int i = 0; i < vList.size(); i++) {
            String v = scalarStr(vList.get(i));
            if (v == null || hasControl(v)) return null;
            values[i] = v;
        }

        String[] labels = values.clone();
        Object rawLabels = m.get("labels");
        if (rawLabels instanceof List<?> && ((List<?>) rawLabels).size() == values.length) {
            List<?> lList = (List<?>) rawLabels;
            boolean ok = true;
            String[] cand = new String[values.length];
            for (int i = 0; i < lList.size(); i++) {
                String l = scalarStr(lList.get(i));
                if (l == null || hasControl(l)) { ok = false; break; }
                cand[i] = l;
            }
            if (ok) labels = cand;
        }

        String[] games = null;
        Object rawGames = m.get("games");
        if (rawGames instanceof List<?>) {
            List<String> gOut = new ArrayList<>();
            for (Object g : (List<?>) rawGames) {
                if (g instanceof String) {
                    String s = ((String) g).trim();
                    if (!s.isEmpty() && !hasControl(s)) gOut.add(s);
                }
            }
            games = gOut.toArray(new String[0]);
        }

        String mode = Json.str(m, "mode");
        if (mode == null || mode.isEmpty()) mode = "live";
        if (!"live".equals(mode) && !"restart".equals(mode)) return null;
        boolean persist = Json.bool(m, "persist") || "restart".equals(mode);
        return new Item(name, env, values, labels, games, mode, persist);
    }

    private static String scalarStr(Object o) {
        if (o instanceof String) return (String) o;
        if (o instanceof Long) return Long.toString((Long) o);
        if (o instanceof Double) return Double.toString((Double) o);
        return null;
    }

    private static boolean hasControl(String s) {
        for (int i = 0; i < s.length(); i++) if (s.charAt(i) < 0x20) return true;
        return false;
    }

    static boolean isValidEnvKey(String k) {
        if (k == null || k.isEmpty() || k.length() >= 64) return false;
        char c0 = k.charAt(0);
        if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') || c0 == '_')) return false;
        for (int i = 1; i < k.length(); i++) {
            char c = k.charAt(i);
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
        }
        return true;
    }

    static List<Item> forGame(List<Item> items, String titleId) {
        if (items == null || items.isEmpty()) return Collections.emptyList();
        List<Item> out = new ArrayList<>();
        for (Item it : items) if (it.matchesGame(titleId)) out.add(it);
        return out;
    }

    static String ctlLine(Item it, int index) {
        int i = Math.max(0, Math.min(index, it.values.length - 1));
        return "env " + it.env + "=" + it.values[i];
    }

    static int currentIndex(Item it, String gameEnvText) {
        if (gameEnvText == null || gameEnvText.isEmpty()) return 0;
        String found = null;
        String prefix = it.env + "=";
        for (String line : gameEnvText.split("\\r?\\n")) {
            String t = line.trim();
            if (t.startsWith(prefix)) found = t.substring(prefix.length());
        }
        if (found == null) return 0;
        for (int i = 0; i < it.values.length; i++) if (it.values[i].equals(found)) return i;
        return 0;
    }

    static String mergeGameEnv(String existingEnv, String key, String value) {
        StringBuilder sb = new StringBuilder();
        String prefix = key + "=";
        if (existingEnv != null && !existingEnv.isEmpty()) {
            for (String line : existingEnv.split("\\r?\\n")) {
                String t = line.trim();
                if (t.isEmpty() || t.startsWith(prefix)) continue;
                if (sb.length() > 0) sb.append('\n');
                sb.append(line);
            }
        }
        if (value != null && !value.isEmpty()) {
            if (sb.length() > 0) sb.append('\n');
            sb.append(key).append('=').append(value);
        }
        return sb.toString();
    }
}
