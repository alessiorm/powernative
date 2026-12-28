package dev.nxnative.android;

import java.io.File;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/** Home's checks without Android (dm/tools/tests/test_android_home_checks.py): which app updates keep a kept verdict (RewriteKey.judge), and the order of the checks (CheckLine) */
public final class HomeChecksJvmTest {
    private static int n;
    static void check(boolean ok, String what) { if (!ok) throw new AssertionError(what); n++; }

    private static final String GAME = "dm/games/01/";
    private static Map<String, byte[]> tools() {
        Map<String, byte[]> t = new HashMap<>();
        for (String f : new String[] {"dm/tools/patch_nso.py", "dm/tools/ue_ui_aspect.py", RewriteKey.EQUIV + "patch_nso.py.aa", GAME + "patches.py", GAME + "game.tsv"}) t.put(f, f.getBytes());
        return t;
    }
    private static String judge(Map<String, byte[]> t) throws Exception { return RewriteKey.judge(t, new String[] {"patch_nso.py"}, GAME); }

    public static void main(String[] a) throws Exception {
        File root = Files.createTempDirectory("home-checks").toFile();
        File game = new File(root, "game.nup"), pack = new File(root, "pack");
        File manifest = new File(pack, "pack.tsv"), shaders = new File(pack, "shaders/v-1/dmsh_vk.lib");
        try {
            check(shaders.getParentFile().mkdirs(), "test pack");
            Files.write(game.toPath(), new byte[] {1});
            long[] start = HomeChecks.stamp(game, pack, "1", false);
            check(Arrays.equals(start, HomeChecks.stamp(game, pack, "1", false)), "unchanged on resume");
            check(!Arrays.equals(start, HomeChecks.stamp(game, pack, "1", true)), "missing save folder");
            for (File file : new File[] {game, manifest, shaders}) {
                Files.write(file.toPath(), new byte[] {2, 3});
                long[] after = HomeChecks.stamp(game, pack, "1", false);
                check(!Arrays.equals(start, after), "replacement detected: " + file);
                start = after;
            }
        } finally {
            for (File f : new File[] {shaders, shaders.getParentFile(), shaders.getParentFile().getParentFile(), manifest, game, pack, root})
                Files.deleteIfExists(f.toPath());
        }
        HomeChecks<String> cache = new HomeChecks<>();
        List<String> inputs = java.util.Arrays.asList("pack", null);
        HomeChecks.Entry<String> first = cache.get("game", "id", inputs);
        List<String> seen = new ArrayList<>();
        first.bind(seen::add, u -> seen.add("stale"));
        HomeChecks.Entry<String> next = cache.get("game", "id", inputs);
        check(next == first, "reorder reuses an in-flight check");
        next.bind(v -> seen.add("new " + v), u -> seen.add("old code"));
        first.publish("ready");
        next.bind(seen::add, u -> seen.add("code " + u));
        first.finish(true);
        check(seen.equals(List.of("new ready", "ready", "code true")), "only latest tile receives each stage");
        check(cache.get("game", "id", List.of("other")) != first, "changed pack replaces both stages");
        cache.clear();
        for (int round = 0; round < 4; round++) {
            if (round == 2) cache.invalidate("id5");
            if (round == 3) cache.clear();
            int started = 0;
            for (int k = 0; k < 33; k++) {
                int i = round == 1 ? 32 - k : k;
                HomeChecks.Entry<String> e = cache.get("game" + i, "id" + i, inputs);
                if (!e.complete()) { started++; e.publish("ready"); e.finish(false); }
                seen.clear();
                e.bind(seen::add, u -> seen.add("code " + u));
                check(seen.equals(List.of("ready", "code false")), "cached actions available");
            }
            check(started == new int[] {33, 0, 1, 33}[round], "checks started in round " + round + ": " + started);
        }
        cache.retain(java.util.Set.of("game2"));
        check(cache.find("game1") == null && cache.find("game2") != null, "removed games evicted");
        String base = judge(tools());
        Map<String, byte[]> t = tools();
        t.put("dm/games/02/game.tsv", new byte[] {1});
        t.put("dm/tools/other.py", new byte[] {1});
        check(judge(t).equals(base), "another game or a tool the check does not read: the verdict stands");
        for (String f : tools().keySet()) {
            t = tools(); t.put(f, new byte[] {1});
            check(!judge(t).equals(base), f + " changed: checked again");
            t = tools(); t.remove(f);
            check(!judge(t).equals(base), f + " gone: checked again");
        }
        t = tools(); t.put(RewriteKey.EQUIV + "patch_nso.py.bb", new byte[] {1});
        check(!judge(t).equals(base), "a new equivalent rewriter: a stale verdict may be current now");
        check(!RewriteKey.judge(tools(), new String[] {"patch_nso.py", "nso_code.py"}, GAME).equals(base), "another list of rewriter files");

        List<Runnable> turns = new ArrayList<>();
        CheckLine l = new CheckLine(turns::add);
        StringBuilder ran = new StringBuilder();
        for (String k : new String[] {"a", "b", "c", "d"}) l.add(k, () -> ran.append(k));
        turns.get(0).run();
        l.prefer("c");
        turns.get(1).run();
        turns.get(2).run();
        check(ran.toString().equals("acb"), "the preferred one goes before the others, the rest in order: " + ran);
        l.clear();
        turns.get(3).run();
        check(ran.toString().equals("acb"), "a dropped check does not run");
        l.add("e", () -> ran.append("e"));
        turns.get(4).run();
        check(ran.toString().equals("acbe"), "a check after a clear runs");
        System.out.println("ok " + n);
    }
}
