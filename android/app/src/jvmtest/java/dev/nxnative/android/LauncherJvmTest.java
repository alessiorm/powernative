package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;
import java.util.Map;

/**
 * The launcher's pure-Java helpers on the JVM (no Android): SaveStore (save backup, restore, the roll-forward journal, the lock), SaveMigrate (the one-time copy of
 * the old default save into app storage) and Profile (the APK's game table).
 * Run by dm/tools/tests/test_android_saves.py, which compiles this with SaveStore.java, SaveMigrate.java, Profile.java and a stub BuildConfig.
 * <ul>
 * <li>{@code <scratch folder>}: every case; prints "ok <n>" and exits 0, or the first failure and exits 1</li>
 * <li>{@code recover <save>}: SaveStore.recover on that save, printing "recovered", "nothing" or "refused: …" (the journal cross-check against plat_swap_recover)</li>
 * <li>{@code hold <save>}: takes the save's lock, prints "held" and keeps it until stdin closes (another process holding it); {@code holdtwice <save>} asks for it
 *     again and checks inUse while holding it first (the one-channel rule: neither may drop the lock)</li>
 * <li>{@code locked <save>}: expects backup, restore and recover of that save to be refused while another process holds its lock; prints "refused 3"</li>
 * </ul>
 */
public final class LauncherJvmTest {
    private static int n;

    static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
        n++;
    }

    static void write(File f, String s) throws IOException {
        f.getParentFile().mkdirs();
        Files.write(f.toPath(), s.getBytes(StandardCharsets.UTF_8));
    }

    /** A save like the host's: the files the game writes, in DM_SAVE */
    static File save(File root, String tag) throws IOException {
        File s = new File(root, "saves/040074A01BF12000");
        write(new File(s, "slot0.bin"), "slot0 " + tag);
        write(new File(s, "common/common.bin"), "common " + tag);
        new File(s, "empty").mkdirs();
        return s;
    }

    public static void main(String[] args) throws Exception {
        if (args[0].equals("recover")) {
            try { System.out.println(SaveStore.recover(new File(args[1])) ? "recovered" : "nothing"); } catch (IOException e) { System.out.println("refused: " + e.getMessage()); }
            return;
        }
        if (args[0].equals("hold") || args[0].equals("holdtwice")) {
            try (SaveStore.Lock l = SaveStore.lock(new File(args[1]))) {
                if (args[0].equals("holdtwice") && (SaveStore.tryLock(new File(args[1])) != null || !SaveStore.inUse(new File(args[1])))) throw new AssertionError("held twice");
                System.out.println("held");
                System.out.flush();
                while (System.in.read() >= 0) { /* until stdin closes */ }
            }
            return;
        }
        if (args[0].equals("locked")) { locked(new File(args[1])); return; }
        File t = new File(args[0]);
        profiles();
        backup(new File(t, "backup"));
        restore(new File(t, "restore"));
        device(new File(t, "device"));
        damaged(new File(t, "damaged"));
        crash(new File(t, "crash"));
        markers(new File(t, "markers"));
        lockSameProcess(new File(t, "lock"));
        edges(new File(t, "edges"));
        review3(new File(t, "review3"));
        migrate(new File(t, "migrate"));
        System.out.println("ok " + n);
    }

    static void profiles() throws IOException {
        List<Profile> l = Profile.parse("040074A01BF12000\tDonkey Kong Bananza\t22852\tabcdef012345\t458752 main=aa sdk=BB;0 main=cc\nbad line\n"
                + "0400C3F00006E000\t\t0\tunknown\t");
        check(l.size() == 2, "two profiles, the bad line skipped");
        check(l.get(0).name.equals("Donkey Kong Bananza") && l.get(0).shaderTotal == 22852 && l.get(0).shaderInputs.equals("abcdef012345"), "the first profile's fields");
        check(l.get(1).name.equals("0400C3F00006E000"), "a profile without a name is named by its title ID");
        Map<Long, Map<String, String>> b = l.get(0).buildMap();
        check(b.size() == 2 && b.get(458752L).get("sdk").equals("bb") && b.get(0L).get("main").equals("cc"), "the builds, lower case");
        check(l.get(1).buildMap().isEmpty(), "no builds");
        // The versions a refused dump is told about (DumpCheck): version 0 is the base game itself, whose supported build needs no update (Mario Kart World 1.8.0)
        check(l.get(0).supported().equals("This app supports Donkey Kong Bananza (040074A01BF12000) update 458752 (main aa…) or the base game (main cc…) only."),
                "supported, base and an update: " + l.get(0).supported());
        // with the display version build.gradle passes from game.tsv's build row ("@1.8.0"), which buildMap ignores
        Profile mkw = Profile.parse("0400C3F00006E000\tMario Kart World\t11604\tabcdef012345\t0 @1.8.0 main=d00e4f399e411d0613aa8d26b1c02fef").get(0);
        check(mkw.supported().equals("This app supports Mario Kart World (0400C3F00006E000) 1.8.0 (the base game, version 0, main d00e4f399e411d06…) only."),
                "supported, the base only: " + mkw.supported());
        check(mkw.buildMap().get(0L).size() == 1 && "1.8.0".equals(mkw.display(0)) && mkw.display(1) == null, "display version: " + mkw.buildMap());
        // Game resolution (build.gradle resolutionOf, the 10th column): the window size for a window_fn game, the graphics scale and operation mode for a graphics_scale one
        check(!l.get(0).hasResolution() && l.get(0).resolutionEnv("1920x1080").isEmpty(), "no column: no Game resolution");
        Profile win = Profile.parse("040074A01BF12000\tD\t0\tx\t\t\t\t\t\twindow").get(0);
        String[] sizes = {"original", "2560x1440", "1920x1080", "1280x720"};
        check(Profile.displayMode(0, 1, false) == 0 && Profile.displayMode(4, 1, true) == 0
                && Profile.displayMode(2, 2, true) == 1 && Profile.displayMode(3, -1, true) == 1, "active display type");
        check(win.displayWindow(1080, 2400, sizes, "original").equals("1920x1080")
                && win.displayWindow(1280, 720, sizes, "original").equals("1280x720")
                && win.displayWindow(3840, 2160, sizes, "original").equals("2560x1440"), "fit available window sizes");
        check(win.followsDisplay(false, -1) && !win.followsDisplay(true, -1)
                && !win.followsDisplay(false, 0) && !win.followsDisplay(false, 1), "explicit resolution or mode wins");
        win.profileMode = true;
        check(!win.followsDisplay(false, -1), "required profile mode");
        win.profileMode = false;
        check(win.hasResolution() && win.resolutionEnv("1280x720").equals(List.of("DM_WINDOW_SIZE=1280x720"))
                && win.resolutionEnv("original").equals(List.of("DM_WINDOW_SIZE=original")), "window_fn: DM_WINDOW_SIZE as before: " + win.resolutionEnv("original"));
        String[] all = {"original", "2560x1440", "1920x1080", "1600x900", "1280x720", "960x540", "848x480"};
        Profile ue = Profile.parse("0400245021D2C000\tY\t0\tx\t\t\t\t\t\tue:1536x864,1280x720,960x540,854x480,768x432").get(0);
        check(ue.hasResolution() && !ue.resolutionLive() && java.util.Arrays.equals(ue.windowChoices(all),
                new String[]{"original", "1536x864", "1280x720", "960x540", "854x480", "768x432"}), "Unreal scene sizes");
        check(ue.resolutionEnv("original").isEmpty() && ue.resolutionEnv("1920x1080").isEmpty()
                && ue.resolutionEnv("1536x864").equals(List.of("DM_UE_RES_1536X864=1"))
                && ue.resolutionEnv("848x480").equals(List.of("DM_UE_RES_854X480=1"))
                && ue.resolutionEnv("854x480").equals(List.of("DM_UE_RES_854X480=1"))
                && ue.resolutionEnv("768x432").equals(List.of("DM_UE_RES_768X432=1"))
                && ue.resolutionEnv("1280x720").equals(List.of("DM_UE_RES_1280X720=1"))
                && ue.resolutionEnv("960x540").equals(List.of("DM_UE_RES_960X540=1")), "Unreal scene switches");
        Profile disp = Profile.parse("0400E88025B1A000\tS\t0\tx\t\t\t\t\t\tdisplay").get(0);
        disp.window = "original";
        check(disp.followsDisplay(false, -1) && !disp.autoPanel(true)
                && disp.resolutionEnv("2560x1440").equals(List.of("DM_DISPLAY_RES=1440")), "manual display tier wins");
        check(disp.hasResolution() && java.util.Arrays.equals(disp.windowChoices(all),
                new String[]{"original", "2560x1440", "1920x1080", "1280x720"}), "display tiers only");
        for (String size : new String[]{"2560x1440", "1920x1080", "1280x720"})
            check(disp.resolutionEnv(size).equals(List.of("DM_DISPLAY_RES=" + size.split("x")[1])), size);
        check(disp.resolutionEnv("original").isEmpty() && disp.resolutionEnv("unknown").isEmpty(), "automatic display tier");
        for (String size : new String[]{"1600x900", "960x540", "848x480"})
            check(disp.resolutionEnv(size).equals(List.of("DM_DISPLAY_RES=720")), "global resolution " + size);
        check(win.windowChoices(all) == all && win.windowChoice("1920x1080").equals("1920x1080") && win.windowLabel("1600x900", "n").equals("n"), "no res_choice rows: every size, as before");
        // a res_levels game with res_choice rows (Pokopia): its choices only, each labelled by what it gives; a stored size a row names as the same shows as that row
        Profile lv = Profile.parse("0400A3A01EE4C000\tP\t0\tx\t\t\t\t\t\twindow;original=1728x972|2560x1440|1920x1080,1600x900=1600x900,1280x720=1280x720,960x540=960x540|848x480").get(0);
        check(lv.hasResolution() && lv.resolutionEnv("1280x720").equals(List.of("DM_WINDOW_SIZE=1280x720")) && lv.resolutionEnv("1920x1080").equals(List.of("DM_WINDOW_SIZE=1920x1080")),
                "res_choice: DM_WINDOW_SIZE as stored: " + lv.resolutionEnv("1920x1080"));
        check(java.util.Arrays.equals(lv.windowChoices(all), new String[] {"original", "1600x900", "1280x720", "960x540"}), "res_choice: the four that differ: " + java.util.Arrays.toString(lv.windowChoices(all)));
        check(lv.windowChoice("1920x1080").equals("original") && lv.windowChoice("2560x1440").equals("original") && lv.windowChoice("848x480").equals("960x540")
                && lv.windowChoice("1280x720").equals("1280x720"), "res_choice: a stored size shows as the row that gives it: " + lv.windowChoice("848x480"));
        check(lv.windowLabel("1920x1080", "n").equals("Up to 1728x972 (dynamic, the game's own)") && lv.windowLabel("1600x900", "n").equals("Up to 1600x900 (dynamic)"),
                "res_choice labels: " + lv.windowLabel("1920x1080", "n"));
        Profile sc = Profile.parse("0400C3F00006E000\tM\t0\tx\t\t\t\t\t\tscale:1920x1080=0/handheld,1280x720=2/handheld").get(0);
        check(l.get(0).consoleChoice() && l.get(0).resolutionEnv("original", 0).equals(List.of("DM_OPMODE=0")), "handheld without resolution rows");
        check(win.resolutionEnv("1280x720", 1).equals(List.of("DM_WINDOW_SIZE=1280x720", "DM_OPMODE=1")), "docked with a window");
        check(sc.resolutionEnv("1280x720", 1).equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=1")), "explicit mode overrides only operation mode");
        check(sc.hasResolution() && sc.resolutionEnv("1920x1080").equals(List.of("DM_GRAPHICS_SCALE=0", "DM_OPMODE=0"))
                && sc.resolutionEnv("1280x720").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0")), "graphics_scale rows: " + sc.resolutionEnv("1280x720"));
        check(sc.resolutionEnv("original").isEmpty(), "Original without a row: the game's own");
        check(sc.resolutionEnv("2560x1440").equals(List.of("DM_GRAPHICS_SCALE=0", "DM_OPMODE=0")), "a size without a row: the largest row that fits (1080p): " + sc.resolutionEnv("2560x1440"));
        check(sc.resolutionEnv("960x540").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0")) && sc.resolutionEnv("848x480").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0")),
                "a size below every row: the smallest row (720p): " + sc.resolutionEnv("848x480"));
        check(win.resolutionEnv("1600x900").equals(List.of("DM_WINDOW_SIZE=1600x900")) && sc.resolutionEnv("1600x900").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0")),
                "Phone 900p: the window size, or the largest row that fits (720p): " + sc.resolutionEnv("1600x900"));
        Profile sc4 = Profile.parse("0400486024DEC000\tO\t0\tx\t\t\t\t\t\tscale:original=1/console,2560x1440=1/console,1920x1080=0/handheld,1280x720=2/handheld").get(0);
        check(sc4.resolutionEnv("2560x1440").equals(List.of("DM_GRAPHICS_SCALE=1", "DM_OPMODE=1")) && sc4.resolutionEnv("original").equals(List.of("DM_GRAPHICS_SCALE=1", "DM_OPMODE=1"))
                && sc4.resolutionEnv("960x540").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0")), "four rows: " + sc4.resolutionEnv("960x540"));
        check(Profile.parse("0400C3F00006E000\tM\t0\tx\t\t\t\t\t\tscale:original=1/console").get(0).resolutionEnv("original").equals(List.of("DM_GRAPHICS_SCALE=1", "DM_OPMODE=1")), "console");
        Profile kartLabels = Profile.parse("0400C3F00006E000\tM\t0\tx\t\t\t\t\t\tscale:2560x1440=1/console,1920x1080=0/handheld,1280x720=2/handheld;2560x1440=mode").get(0);
        check(kartLabels.windowLabel("2560x1440", "Phone 1440p").equals("Docked")
                && kartLabels.resolutionEnv("2560x1440").equals(List.of("DM_GRAPHICS_SCALE=1", "DM_OPMODE=1"))
                && kartLabels.windowLabel("960x540", "Phone 540p").equals("Phone 540p \u00b7 draws 1280x720 here"), "Kart label and fallback");
        Profile fast = Profile.parse("040041E0212AE000\tF\t0\tx\t\t\t\t\t\tscale:1920x1080=1/console,1280x720=0/handheld;1280x720=mode").get(0);
        check(fast.modeLabel(0).equals("Docked (1080p)") && fast.modeLabel(1).equals("Handheld")
                && fast.modes()[1].equals("1280x720") && fast.modeOf("1280x720") == 1
                && java.util.Arrays.equals(fast.resolutionLive("1280x720"), new int[] {0, 0, 0, 0}), "Fast Fusion label preserves its saved handheld mode");
        // While the game runs (the in-game panel, Native.graphicsModeSet): the same row as {scale, mode}; Original without a row {-1, -1}, the game's own; none for window games
        check(sc.resolutionLive() && java.util.Arrays.equals(sc.resolutionLive("1280x720"), new int[] {2, 0, 0, 0}) && java.util.Arrays.equals(sc.resolutionLive("2560x1440"), new int[] {0, 0, 0, 0})
                && java.util.Arrays.equals(sc.resolutionLive("848x480"), new int[] {2, 0, 0, 0}) && java.util.Arrays.equals(sc.resolutionLive("original"), new int[] {-1, -1, 0, 0}),
                "live graphics_scale rows: " + java.util.Arrays.toString(sc.resolutionLive("original")));
        check(java.util.Arrays.equals(sc4.resolutionLive("original"), new int[] {1, 1, 0, 0}) && java.util.Arrays.equals(sc4.resolutionLive("1920x1080"), new int[] {0, 0, 0, 0}), "live, four rows");
        // A row whose scale and mode a larger row also has: a size the scales do not give, passed as DM_GRAPHICS_SIZE for the game's size gate (Mario Tennis Fever's 960x540)
        Profile mtf = Profile.parse("0400D4201C6EA000\tT\t0\tx\t\t\t\t\t\tscale:original=1/console,2560x1440=1/console,1920x1080=0/handheld,1280x720=2/handheld,960x540=2/handheld;2560x1440=2048x1152").get(0);
        check(mtf.windowLabel("2560x1440", "Phone 1440p").equals("Docked (1152p)"), "Tennis uses its measured docked size");
        check(mtf.resolutionEnv("960x540").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0", "DM_GRAPHICS_SIZE=960x540"))
                && mtf.resolutionEnv("848x480").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0", "DM_GRAPHICS_SIZE=960x540")), "540p's size: " + mtf.resolutionEnv("960x540"));
        check(mtf.resolutionEnv("1280x720").equals(List.of("DM_GRAPHICS_SCALE=2", "DM_OPMODE=0")) && mtf.resolutionEnv("2560x1440").equals(List.of("DM_GRAPHICS_SCALE=1", "DM_OPMODE=1"))
                && mtf.resolutionEnv("original").equals(List.of("DM_GRAPHICS_SCALE=1", "DM_OPMODE=1")), "the larger rows pass no size: " + mtf.resolutionEnv("1280x720"));
        check(java.util.Arrays.equals(mtf.resolutionLive("960x540"), new int[] {2, 0, 960, 540}) && java.util.Arrays.equals(mtf.resolutionLive("1280x720"), new int[] {2, 0, 0, 0}),
                "live 540p: " + java.util.Arrays.toString(mtf.resolutionLive("960x540")));
        // The two-choice form (Profile.modes): one console row and one handheld row, both sizes, give Docked and Handheld; any other set of rows keeps the phone sizes
        Profile fe = Profile.parse("04007EF01F8AE000\tF\t0\tx\t\t\t\t\t\tscale:2048x1152=1/console,1920x1080=0/handheld").get(0);
        check(java.util.Arrays.equals(fe.modes(), new String[] {"2048x1152", "1920x1080"}) && fe.modeLabel(0).equals("Docked (1152p)") && fe.modeLabel(1).equals("Handheld (1080p)"),
                "two rows, docked and handheld: " + java.util.Arrays.toString(fe.modes()));
        check(fe.resolutionEnv(fe.modes()[0]).equals(List.of("DM_GRAPHICS_SCALE=1", "DM_OPMODE=1")) && fe.resolutionEnv(fe.modes()[1]).equals(List.of("DM_GRAPHICS_SCALE=0", "DM_OPMODE=0"))
                && java.util.Arrays.equals(fe.resolutionLive(fe.modes()[0]), new int[] {1, 1, 0, 0}) && java.util.Arrays.equals(fe.resolutionLive(fe.modes()[1]), new int[] {0, 0, 0, 0}),
                "each choice takes its own row, at start and live: " + fe.resolutionEnv(fe.modes()[0]));
        check(fe.modeOf("2048x1152") == 0 && fe.modeOf("2560x1440") == 0 && fe.modeOf("1920x1080") == 1 && fe.modeOf("1280x720") == 1 && fe.modeOf("original") == 0,
                "an older phone-size choice shows the row it takes; Original shows as Docked: " + fe.modeOf("original"));
        // Original stored, then Docked, Handheld and Docked again: each pick stores its row's size, shows as that choice and takes that row at start and live
        String stored = "original";
        check(fe.resolutionEnv(stored).isEmpty() && java.util.Arrays.equals(fe.resolutionLive(stored), new int[] {-1, -1, 0, 0}), "Original itself still sets nothing (the profile's op_mode)");
        int[][] live = {{1, 1, 0, 0}, {0, 0, 0, 0}, {1, 1, 0, 0}};
        int[] picks = {0, 1, 0};
        for (int k = 0; k < picks.length; k++) {
            stored = fe.modes()[picks[k]];
            check(fe.modeOf(stored) == picks[k] && java.util.Arrays.equals(fe.resolutionLive(stored), live[k])
                    && fe.resolutionEnv(stored).equals(List.of("DM_GRAPHICS_SCALE=" + live[k][0], "DM_OPMODE=" + live[k][1])), "pick " + k + ": " + stored);
        }
        check(Profile.parse("04007EF01F8AE000\tF\t0\tx\t\t\t\t\t\tscale:1920x1080=0/handheld,2048x1152=1/console").get(0).modeOf("2048x1152") == 0, "the rows in either order");
        check(sc.modes() == null && sc4.modes() == null && win.modes() == null && l.get(0).modes() == null && sc.modeLabel(0) == null && sc.modeOf("1920x1080") == -1
                && Profile.parse("0400C3F00006E000\tM\t0\tx\t\t\t\t\t\tscale:2560x1440=1/console,1920x1080=0/handheld,1280x720=2/handheld").get(0).modes() == null
                && Profile.parse("0400C3F00006E000\tM\t0\tx\t\t\t\t\t\tscale:original=1/console,1920x1080=0/handheld").get(0).modes() == null
                && Profile.parse("0400C3F00006E000\tM\t0\tx\t\t\t\t\t\tscale:2560x1440=1/handheld,1920x1080=0/handheld").get(0).modes() == null,
                "three rows, an original row, two handheld rows, window_fn and none: the phone sizes");
        check(!win.resolutionLive() && win.resolutionLive("1280x720") == null && !l.get(0).resolutionLive(), "window_fn / res_levels and none: not live (the next start)");
        render(win, sc, sc4, fe, l.get(0));
        windowTable(fe);
        wtQuality();
        otherGames();
        // The default frame limit (build.gradle fpsLimitOf, the 16th column): game.tsv fps_limit, 0 without the column, an empty one or a bad value
        String prefix = "010015100B514000\tWonder\t0\tx" + "\t".repeat(10);
        Profile step = Profile.parse(prefix + "step").get(0);
        Profile rate = Profile.parse(prefix + "1").get(0);
        check(step.decoupled && step.floatStep, "floating step needs game interval fallback");
        check(rate.decoupled && !rate.floatStep, "rate division keeps display pacing");
        Profile lim = Profile.parse("0400486024DEC000\tO\t0\tx\t\t\t\t\t\t\t\t\t\t\t\t30").get(0);
        check(lim.fpsLimit == 30 && !lim.decoupled && !lim.drs, "fps_limit column: " + lim.fpsLimit);
        check(l.get(0).fpsLimit == 0 && Profile.parse("0400486024DEC000\tO\t0\tx\t\t\t\t\t\t\t\t\t\t1\t\t").get(0).fpsLimit == 0
                && Profile.parse("0400486024DEC000\tO\t0\tx\t\t\t\t\t\t\t\t\t\t\t\tx").get(0).fpsLimit == 0, "no fps_limit: 0");
        // The DLSS stand-in's Upscaler row (build.gradle dlssOf, the 17th column, after fps_limit): only with "1"
        check(!l.get(0).dlss && !lim.dlss && Profile.parse("04007EF01F8AE000\tF\t0\tx\t\t\t\t\t\t\t\t\t\t\t\t\t1").get(0).dlss
                && !Profile.parse("04007EF01F8AE000\tF\t0\tx\t\t\t\t\t\t\t\t\t\t\t\t1\t").get(0).dlss, "dlss column");
        // guest_vk high_rate (build.gradle highRateOf, the 37th column): only with "1"; its frame limit list adds 120 and 90 where the display's fastest mode reaches them
        check(Profile.parse("0400FFFF00000001\tM\t0\tx" + "\t".repeat(33) + "1").get(0).highRate && !Profile.parse("0400FFFF00000001\tM\t0\tx" + "\t".repeat(32) + "1\t").get(0).highRate
                && !l.get(0).highRate, "high_rate column");
        int[] pace = {0, 45, 40, 30, 20};
        check(java.util.Arrays.equals(Profile.paceCaps(pace, false, 120f), pace) && java.util.Arrays.equals(Profile.paceCaps(pace, true, 60f), pace)
                && java.util.Arrays.equals(Profile.paceCaps(pace, true, 0f), pace), "no high_rate, or a 60 Hz / unknown display: the list as before");
        check(java.util.Arrays.equals(Profile.paceCaps(pace, true, 120.00001f), new int[] {120, 90, 0, 45, 40, 30, 20}) && java.util.Arrays.equals(Profile.paceCaps(pace, true, 119.5f), new int[] {120, 90, 0, 45, 40, 30, 20})
                && java.util.Arrays.equals(Profile.paceCaps(pace, true, 90f), new int[] {90, 0, 45, 40, 30, 20}), "high_rate: 120 and 90 up to the display's fastest mode");
        // The frame limit that applies (Prefs.effectivePaceCap: launch, Game settings and the in-game panel), from the saved limit, fake display mode lists and Android's
        // peak refresh setting (Prefs.maxHz = PanelRates.maxHz: the fastest mode held to the setting; 0 = unset or not readable)
        float[] hz60 = {60f}, hz60120 = {60.000004f, 120.00001f}, hz6090120 = {59.94f, 90f, 120f}, hz6090 = {60f, 90f};
        int[] only60 = Profile.paceCaps(pace, true, PanelRates.maxHz(hz60, 0f)), with120 = Profile.paceCaps(pace, true, PanelRates.maxHz(hz60120, 0f)),
              with90 = Profile.paceCaps(pace, true, PanelRates.maxHz(hz6090120, 0f)), to90 = Profile.paceCaps(pace, true, PanelRates.maxHz(hz6090, 0f));
        check(Profile.effectiveCap(120, only60) == 0 && Profile.effectiveCap(90, only60) == 0, "a saved 120 or 90 on a 60 Hz display: 60");
        check(Profile.effectiveCap(120, with120) == 120 && Profile.effectiveCap(90, with120) == 90, "a saved 120 or 90 on a 60/120 Hz display: kept");
        check(Profile.effectiveCap(120, with90) == 120 && Profile.effectiveCap(90, with90) == 90, "a saved 120 or 90 on a 60/90/120 Hz display: kept");
        check(Profile.effectiveCap(120, to90) == 0 && Profile.effectiveCap(90, to90) == 90, "a saved 120 on a 60/90 Hz display: 60; a saved 90: kept");
        boolean low = true;
        for (int[] l2 : new int[][] {only60, with120, with90, to90}) for (int v : pace) low &= Profile.effectiveCap(v, l2) == v;
        check(low, "60 and below: always the saved value");
        // Android's refresh setting. (i) A display that rests at 60 Hz with a 120 Hz mode in its list, no setting (or one at 120, or none at all): 120 and 90 are still
        // offered and a saved 120 applies (the current mode is not read, so the window's 120 request is still made)
        for (float peak : new float[] {0f, 120.00001f, Float.POSITIVE_INFINITY, 240f}) {
            int[] l2 = Profile.paceCaps(pace, true, PanelRates.maxHz(hz60120, peak));
            check(java.util.Arrays.equals(l2, new int[] {120, 90, 0, 45, 40, 30, 20}) && Profile.effectiveCap(120, l2) == 120 && Profile.effectiveCap(90, l2) == 90, "a 60/120 Hz display, setting " + peak + ": 120 offered and applied");
        }
        // (ii) the setting at 60 (the AYN Thor's 60 Hz, whose mode list still has 120): the list of a 60 Hz display, and a saved 120 or 90 is 60 at launch, in Game
        // settings, in the in-game panel and on the Recommended row alike
        int[] set60 = Profile.paceCaps(pace, true, PanelRates.maxHz(hz60120, 60.000004f));
        check(java.util.Arrays.equals(set60, pace) && Profile.effectiveCap(120, set60) == 0 && Profile.effectiveCap(90, set60) == 0 && Profile.paceName(120, set60).equals("60")
                && Profile.effectiveCap(45, set60) == 45, "a 60/120 Hz display set to 60: 60");
        // (iii) a 60/90/120 Hz display set to 90: as a 60/90 Hz display, a saved 120 is 60 (not 90) and a saved 90 is kept
        int[] set90 = Profile.paceCaps(pace, true, PanelRates.maxHz(hz6090120, 90f));
        check(java.util.Arrays.equals(set90, to90) && Profile.effectiveCap(120, set90) == 0 && Profile.effectiveCap(90, set90) == 90 && Profile.paceName(120, set90).equals("60"),
                "a 60/90/120 Hz display set to 90: a saved 120 is 60, a saved 90 kept");
        // The Recommended settings row (Prefs.recStates) shows that limit too, not the saved one
        check(Profile.paceName(120, only60).equals("60") && Profile.paceName(90, only60).equals("60") && Profile.paceName(120, to90).equals("60"), "the Recommended row: a saved 120 or 90 the display has no mode for shows 60");
        check(Profile.paceName(120, with120).equals("120") && Profile.paceName(90, with90).equals("90") && Profile.paceName(90, to90).equals("90"), "the Recommended row: a saved 120 or 90 the display has shows it");
        check(Profile.paceName(0, only60).equals("60") && Profile.paceName(45, only60).equals("45") && Profile.paceName(20, with120).equals("20"), "the Recommended row: 60 and below as saved (0 is 60)");
        check(Profile.versionName(0).equals("the base game") && Profile.versionName(458752).equals("update 458752"), "versionName");
        check(Profile.of("040074A01BF12000") != null && Profile.of("0100000000010000") == null, "Profile.of over BuildConfig.NX_PROFILES");
        check(Profile.missing("0100000000010000", "Mario").startsWith("This app version does not include Mario (0100000000010000).") && Profile.missing("040074A01BF12000", null) == null, "Profile.missing");
    }

    /** The app's string resources (res/values/strings.xml, the path in the system property nx.res): string name → text, string-array name → items joined by '\n' */
    static Map<String, String> strings() throws IOException {
        String x = new String(Files.readAllBytes(new File(System.getProperty("nx.res")).toPath()), StandardCharsets.UTF_8);
        Map<String, String> m = new java.util.HashMap<>();
        java.util.regex.Matcher s = java.util.regex.Pattern.compile("<string name=\"([^\"]+)\">([^<]*)</string>").matcher(x);
        while (s.find()) m.put(s.group(1), s.group(2));
        java.util.regex.Matcher a = java.util.regex.Pattern.compile("<string-array name=\"([^\"]+)\">(.*?)</string-array>", java.util.regex.Pattern.DOTALL).matcher(x);
        while (a.find()) {
            List<String> items = new java.util.ArrayList<>();
            java.util.regex.Matcher i = java.util.regex.Pattern.compile("<item>([^<]*)</item>").matcher(a.group(2));
            while (i.find()) items.add(i.group(1));
            m.put(a.group(1), String.join("\n", items));
        }
        return m;
    }

    /**
     * The other games' rows do not move with the window table: the Resolution columns build.gradle makes for the profiles that have a render_cfg, graphics_scale or
     * window_fn / res_levels row (Fire Emblem Fortune's Weave, the one render_cfg game; Splatoon Raiders, Ocarina of Time, Mario Kart World and 0400D4201C6EA000 on
     * graphics_scale; Donkey Kong Bananza and Pokemon Pokopia on a window lever), with the values the launcher gave for them before the window table's code
     */
    static void otherGames() throws IOException {
        Profile fe = Profile.parse("04007EF01F8AE000\tF\t0\tx\t\t\t\t\t\trender:720:2048x1152:1280x720:1008:1536=1920x1080/2048=2560x1440:1440\t\tsubmission\t1920x1080").get(0);
        check(fe.renderCfg() && !fe.windowTable() && !fe.wtQuality() && !fe.hasResolution(), "Fire Emblem Fortune's Weave: render_cfg, no window table");
        check(java.util.Arrays.equals(fe.renderOutputs(), new String[] {"2560x1440", "original", "1920x1080", "1280x720"}), "its Resolution list: " + java.util.Arrays.toString(fe.renderOutputs()));
        Object[][] fv = {   // window, pct, quality -> out, pct, quality, pool (low RAM), pool
            {null, -1, -1, "1920x1080", 50, false, 1008, 1536}, {"original", -1, -1, "original", 50, true, 1008, 1536}, {"2560x1440", 100, 1, "2560x1440", 100, true, 2048, 2048},
            {"1920x1080", 67, 1, "1920x1080", 67, true, 1008, 1536}, {"1600x900", 33, 0, "1920x1080", 33, false, 1008, 1536}, {"1280x720", 59, -1, "1280x720", 59, false, 1008, 1536},
            {"1920x1080", 75, 1, "1920x1080", 50, true, 1008, 1536}, {"", 75, -1, "1920x1080", 50, false, 1008, 1536}};
        for (Object[] v : fv) {
            Profile.Render r = fe.renderSetting((String) v[0], (Integer) v[1], (Integer) v[2]);
            check(r.equals(new Profile.Render((String) v[3], (Integer) v[4], (Boolean) v[5])) && fe.renderPool(r, true) == (Integer) v[6] && fe.renderPool(r, false) == (Integer) v[7],
                  "Fire Emblem Fortune's Weave " + v[0] + " " + v[1] + " " + v[2] + ": " + r.out + " " + r.pct + " " + r.quality);
            check(Profile.renderEnv(r).equals(List.of("DM_WINDOW_SIZE=" + v[3], "DM_RENDER_PCT=" + v[4], "DM_GFX_QUALITY=" + ((Boolean) v[5] ? "quality" : "performance"))), "its host lines: " + Profile.renderEnv(r));
        }
        String[][] sc = {   // title ID, the Resolution column, then choice=lines for original, 2560x1440, 1920x1080, 1280x720, 960x540
            {"0400380020056000", "scale:2560x1440=1/console,1920x1080=0/handheld,1280x720=2/handheld", "", "DM_GRAPHICS_SCALE=1,DM_OPMODE=1", "DM_GRAPHICS_SCALE=0,DM_OPMODE=0", "DM_GRAPHICS_SCALE=2,DM_OPMODE=0", "DM_GRAPHICS_SCALE=2,DM_OPMODE=0"},
            {"0400C3F00006E000", "scale:2560x1440=1/console,1920x1080=0/handheld,1280x720=2/handheld", "", "DM_GRAPHICS_SCALE=1,DM_OPMODE=1", "DM_GRAPHICS_SCALE=0,DM_OPMODE=0", "DM_GRAPHICS_SCALE=2,DM_OPMODE=0", "DM_GRAPHICS_SCALE=2,DM_OPMODE=0"},
            {"040074A01BF12000", "window", "DM_WINDOW_SIZE=original", "DM_WINDOW_SIZE=2560x1440", "DM_WINDOW_SIZE=1920x1080", "DM_WINDOW_SIZE=1280x720", "DM_WINDOW_SIZE=960x540"},
            {"0400A3A01EE4C000", "window", "DM_WINDOW_SIZE=original", "DM_WINDOW_SIZE=2560x1440", "DM_WINDOW_SIZE=1920x1080", "DM_WINDOW_SIZE=1280x720", "DM_WINDOW_SIZE=960x540"}};
        String[] ch = {"original", "2560x1440", "1920x1080", "1280x720", "960x540"};
        for (String[] g : sc) {
            Profile p = Profile.parse(g[0] + "\tG\t0\tx\t\t\t\t\t\t" + g[1] + "\t\tsubmission\t").get(0);
            check(!p.renderCfg() && !p.windowTable() && !p.wtQuality() && p.hasResolution(), g[0] + ": Game resolution, no three rows");
            for (int i = 0; i < ch.length; i++) {
                List<String> want = g[2 + i].isEmpty() ? List.of() : List.of(g[2 + i].split(","));
                check(p.resolutionEnv(ch[i]).equals(want), g[0] + " " + ch[i] + ": " + p.resolutionEnv(ch[i]));
            }
        }
    }

    /**
     * A window_table game with quality rows, as Xenoblade Chronicles 3 - Nintendo Switch 2 Edition ships (build.gradle windowTableOf; Profile.wt*): Resolution = T primary,
     * Upscaling quality = the slots valid for T (Native 100, Quality 75, Balanced 67, Performance 50, Ultra performance 40: a quality row or a render-factor candidate; the
     * host's t_window_table.c and t_docked_sr.c hold the same vectors), the Upscaler filter (Native and Quality with FSR 3.1 only, on every device), the snap and
     * migration rules, the default (1080p Performance when unset), the heavy labels, the host lines, the reset
     */
    static final String XC_WT = "render:720:1536x864:3840x2160:::0:wt:720/864/1080/1440/1800:7=6/12@67,3=8/12@50,0=10/12@40:1280x720:1920x1080:d:4"
                                + ":100=7,3;75=7,3;67=3";
    static void wtQuality() throws IOException {
        Profile xc = Profile.parse("0400000000F0F000\tX\t0\tx\t\t\t\t\t\t" + XC_WT + "\t\tsubmission\toriginal").get(0);
        check(xc.renderCfg() && xc.windowTable() && xc.wtQuality() && !xc.hasResolution(), "quality rows: the three rows");
        xc.wtDisplay(3392, 2400);   // OnePlus Pad 3: display 3392x1908, display-matched T 954
        // the slots, and a stored render_cfg percentage's slot (59 reads as Balanced, 33 as Ultra performance, 40 %)
        check(java.util.Arrays.equals(xc.wtSlots(), new int[] {100, 75, 67, 50, 40}) && java.util.Arrays.equals(Profile.WT_SLOTS, new int[] {100, 75, 67, 50, 40}), "slots");
        check(Profile.wtSlotIndex(100) == 0 && Profile.wtSlotIndex(75) == 1 && Profile.wtSlotIndex(67) == 2 && Profile.wtSlotIndex(59) == 2 && Profile.wtSlotIndex(50) == 3
              && Profile.wtSlotIndex(40) == 4 && Profile.wtSlotIndex(33) == 4 && Profile.wtSlotIndex(80) == -1 && Profile.wtSlotIndex(-1) == -1, "slot positions and aliases");
        // per T, the valid slots: FSR 3.1 (every device, whatever its RAM), an Upscaler other than FSR 3.1
        int[][][] want = {
            {{720, 100, 75, 67}, {864, 100, 75, 67, 50}, {954, 100, 75, 67}, {1080, 100, 75, 67, 50, 40}, {1440, 50, 40}, {1800, 40}},
            {{720, 67}, {864, 67, 50}, {954, 67}, {1080, 67, 50, 40}, {1440, 50, 40}, {1800, 40}}};
        for (int d = 0; d < 2; d++) {
            xc.wtDevice(d == 0);
            for (int[] w : want[d]) {
                int[] got = xc.wtPcts(w[0], true);
                check(java.util.Arrays.equals(got, java.util.Arrays.copyOfRange(w, 1, w.length)), "Upscaler " + d + " " + w[0] + "p: " + java.util.Arrays.toString(got));
            }
        }
        xc.wtDevice(true);
        // the pick per T and slot: T:slot=idx/crop width[/f bits] (t_window_table.c, the same string with the factor words checked)
        StringBuilder sb = new StringBuilder();
        for (int th : new int[] {540, 720, 864, 954, 1080, 1440, 1800}) {
            StringBuilder one = new StringBuilder();
            for (int s : Profile.WT_SLOTS) {
                int[] k = xc.wtPick(th, s); if (k == null) continue;
                one.append(one.length() > 0 ? "," : "").append(s).append('=').append(k[0]).append('/').append(k[1]);
                if (k[3] > 0) one.append('/').append(String.format("%08x", k[4]));
            }
            if (one.length() > 0) sb.append(sb.length() > 0 ? " | " : "").append(th).append(':').append(one);
        }
        check(sb.toString().equals("720:100=7/2560/3eff9f49,75=7/2560/3ebf9f4a,67=7/2560 | 864:100=7/3072/3effaf68,75=7/3072/3ebfaf68,67=7/3072,50=3/2304"
                                   + " | 954:100=7/3392/3eff2508,75=7/3392/3ebfc609,67=7/3392 | 1080:100=3/2880/3f2a7faf,75=3/2880/3efefe1a,67=3/2880/3ee33841,50=3/2880,40=0/2304"
                                   + " | 1440:50=3/3840,40=0/3072 | 1800:40=0/3840"), "picks: " + sb);
        check(java.util.Arrays.equals(xc.wtPick(1080, 67), new int[] {3, 2880, 1620, 67, 0x3ee33841, 1280, 720}), "1080p Balanced: idx 3, crop 2880x1620, f 0x3ee33841, render 1280x720");
        // the factor pick against the reference vectors (an independent script's output; t_docked_sr.c the same), bit for bit: f, level 0, levels 1..4 (smallest/largest over the models)
        Object[][] ref = {
            {720, 7, 100, 0x3eff9f49, 1280, 720, "1216x684 1120x632 1024x576 960x540"}, {720, 7, 75, 0x3ebf9f4a, 960, 540, "912x512 840x472 768x432 720x404/408"},
            {720, 7, 95, 0x3ef2d27d, 1216, 684, "1156x648/652 1064x600 972x548 912x512/516"}, {720, 7, 85, 0x3ed938e3, 1088, 612, "1032x580/584 952x536 868/872x488/492 816x460"},
            {864, 7, 100, 0x3effaf68, 1536, 864, "1460x820 1344x756 1228x692 1152x648"}, {864, 7, 75, 0x3ebfaf68, 1152, 648, "1092/1096x616 1008x568 920/924x520 864x488"},
            {864, 7, 95, 0x3ef26f68, 1456, 820, "1384x780 1272/1276x716 1164x656 1092x616"}, {864, 7, 85, 0x3ed86aaa, 1300, 732, "1236x696 1136/1140x640 1040x584/588 976x548"},
            {954, 7, 100, 0x3eff2508, 1692, 952, "1608x904 1480x832 1352/1356x760/764 1268x716"}, {954, 7, 75, 0x3ebfc609, 1272, 716, "1208x680 1112x628 1016/1020x572 952/956x536"},
            {954, 7, 95, 0x3ef1396c, 1600, 900, "1520x856 1400x788 1280x720 1200x676"}, {954, 7, 85, 0x3ed880ce, 1436, 808, "1364x768 1256x708 1148x648 1076x608"},
            {1080, 3, 100, 0x3f2a7faf, 1920, 1080, "1824x1024/1028 1680x944/948 1536x864 1440x812"}, {1080, 3, 75, 0x3efefe1a, 1436, 808, "1364x768 1256x708 1148x648 1076x608"},
            {1080, 3, 95, 0x3f21a12f, 1820, 1024, "1728x972 1592x896 1456x820 1364x768"}, {1080, 3, 85, 0x3f10901e, 1628, 916, "1548x872 1424x800/804 1304x732 1220x688"},
            {1080, 3, 67, 0x3ee33841, 1280, 720, "1216x684 1120x632 1024x576 960x540"}};
        for (Object[] v : ref) {
            int th = (Integer) v[0], idx = (Integer) v[1], pct = (Integer) v[2], tw = th * 16 / 9, cw = tw * Profile.WT_DEN[idx] / Profile.WT_NUM[idx], ch = th * Profile.WT_DEN[idx] / Profile.WT_NUM[idx];
            int[] f = Profile.wtFactor(cw, ch, tw, th, pct, 4);
            check(f != null && f[0] == (Integer) v[3] && f[1] == (Integer) v[4] && f[2] == (Integer) v[5], th + "p " + pct + " %: " + java.util.Arrays.toString(f));
            if (f == null) continue;
            StringBuilder lv = new StringBuilder();
            for (int l = 1; l < 5; l++) {
                long[] a = Profile.wtLevelSizes(cw, Float.intBitsToFloat(f[0]), l), b = Profile.wtLevelSizes(ch, Float.intBitsToFloat(f[0]), l);
                lv.append(l > 1 ? " " : "").append(a[0] == a[1] ? "" + a[0] : a[0] + "/" + a[1]).append('x').append(b[0] == b[1] ? "" + b[0] : b[0] + "/" + b[1]);
            }
            check(lv.toString().equals(v[6]), th + "p " + pct + " %: levels " + lv);
        }
        check(xc.wtCrop(954, 1, true) == null && xc.wtCrop(954, 1, false) == null && java.util.Arrays.equals(xc.wtCrop(954, 0, true), new int[] {3392, 1908}), "954p: Balanced only (8/12 gives 2544x1431, an odd side)");
        check(xc.wtCrop(720, 1, true) == null && xc.wtCrop(1080, 3, true) == null, "Performance 720p: at the render cut; a row position the row does not have");
        String[] outs = xc.wtOutputs(true);
        check(java.util.Arrays.equals(outs, new String[] {"3200x1800", "2560x1440", "1920x1080", "1696x954", "original", "1536x864", "1280x720"}), "Resolution (console): " + java.util.Arrays.toString(outs));
        check(java.util.Arrays.equals(xc.wtOutputs(false), new String[] {"2560x1440", "1920x1080", "1536x864", "original"}), "Resolution (handheld): " + java.util.Arrays.toString(xc.wtOutputs(false)));
        Profile other = Profile.parse("0400000000F0F000\tX\t0\tx\t\t\t\t\t\t" + XC_WT + "\t\tsubmission\toriginal").get(0);
        other.wtDisplay(2400, 1080);   // a 2400x1080 phone: display 1920x1080, its display-matched 540p falls at the render cut
        check(java.util.Arrays.equals(other.wtOutputs(true), new String[] {"3200x1800", "2560x1440", "1920x1080", "original", "1536x864", "1280x720"}), "2400x1080: " + java.util.Arrays.toString(other.wtOutputs(true)));
        // labels: names by slot (the render_upscale entries), heavy = a 3840 crop at the quality the setting has (or snaps to); 1080p Balanced is no longer heavy
        Map<String, String> r = strings();
        String h = r.get("render_res_height"), og = r.get("render_res_original"), hv = r.get("render_heavy");
        String[] up = r.get("render_upscale").split("\n");
        check(java.util.Arrays.equals(up, new String[] {"Native", "Quality", "Balanced", "Performance", "Ultra performance"}) && up.length == xc.wtSlots().length, "one name per slot: " + java.util.Arrays.toString(up));
        Profile.Render q = new Profile.Render("1920x1080", 67, true);
        String[] ol = new String[outs.length];
        for (int i = 0; i < outs.length; i++) ol[i] = xc.wtOutLabel(outs[i], q, h, og, hv);
        check(java.util.Arrays.equals(ol, new String[] {"1800p (heavy)", "1440p (heavy)", "1080p", "954p", "864p (original docked)", "864p", "720p"}), "labels at Balanced: " + java.util.Arrays.toString(ol));
        check(xc.wtPctLabel(40, new Profile.Render("1920x1080", 40, true), up, hv).equals("Ultra performance") && xc.wtPctLabel(67, q, up, hv).equals("Balanced")
              && xc.wtPctLabel(50, new Profile.Render("2560x1440", 50, true), up, hv).equals("Performance (heavy)") && xc.wtPctLabel(100, new Profile.Render("1920x1080", 100, true), up, hv).equals("Native")
              && xc.wtPctLabel(75, new Profile.Render("1280x720", 75, true), up, hv).equals("Quality") && xc.wtPctLabel(33, new Profile.Render("1920x1080", 33, true), up, hv).equals("Ultra performance")
              && xc.wtPctLabel(67, new Profile.Render("1696x954", 67, true), up, hv).equals("Balanced"), "quality labels");
        check(xc.wtOutLabel("original", new Profile.Render("original", 67, false), h, og, hv).equals("720p"), "handheld Original: the family's own 720p");
        // snap: a Resolution pick keeps a valid quality, else the nearest valid slot, the higher first
        check(xc.wtNormal("2560x1440", 67, true).equals(new Profile.Render("2560x1440", 50, true)), "Balanced -> 1440p: Performance");
        check(xc.wtNormal("3200x1800", 67, true).equals(new Profile.Render("3200x1800", 40, true)), "Balanced -> 1800p: Ultra performance");
        check(xc.wtNormal("1536x864", 40, true).equals(new Profile.Render("1536x864", 50, true)), "Ultra -> 864p: Performance");
        check(xc.wtNormal("1280x720", 40, true).equals(new Profile.Render("1280x720", 67, true)), "Ultra -> 720p: Balanced");
        check(xc.wtNormal("1920x1080", 50, true).equals(new Profile.Render("1920x1080", 50, true)) && xc.wtNormal("1920x1080", 100, true).equals(new Profile.Render("1920x1080", 100, true)), "a valid quality is kept");
        check(xc.wtNormal("2560x1440", 100, true).equals(new Profile.Render("2560x1440", 50, true)) && xc.wtNormal("3200x1800", 75, true).equals(new Profile.Render("3200x1800", 40, true)), "Native, Quality -> 1440p, 1800p");
        check(xc.wtNormal("original", 33, true).equals(new Profile.Render("original", 67, true)) && xc.wtNormal("original", 100, true).equals(new Profile.Render("original", 67, true)), "Original: the game's own (Balanced)");
        // the migration (read path, nothing rewritten): 67 is Balanced, 59 Balanced, 50 Performance, 33 Ultra performance (40); unset: the default (1080p Performance)
        check(xc.wtNormal("1920x1080", 59, true).equals(new Profile.Render("1920x1080", 67, true)) && xc.wtNormal("1696x954", 59, true).equals(new Profile.Render("1696x954", 67, true)), "59 -> Balanced");
        check(xc.wtNormal("1920x1080", 33, true).equals(new Profile.Render("1920x1080", 40, true)) && xc.wtNormal("3200x1800", 33, true).equals(new Profile.Render("3200x1800", 40, true)), "33 -> Ultra performance (40)");
        check(xc.wtNormal("1920x1080", 67, true).equals(new Profile.Render("1920x1080", 67, true)) && xc.wtNormal("1536x864", 50, true).equals(new Profile.Render("1536x864", 50, true)), "67, 50 kept");
        check(xc.wtDefault().equals(new Profile.Render("1920x1080", 50, true)), "the default: 1080p, Performance, Quality graphics (console)");
        check(xc.renderSetting(null, -1, -1).equals(new Profile.Render("1920x1080", 50, true)) && xc.renderSetting("", -1, -1).equals(new Profile.Render("1920x1080", 50, true)),
              "unset: 1080p Performance");
        check(xc.renderSetting("1920x1080", -1, -1).equals(new Profile.Render("1920x1080", 50, true)) && xc.renderSetting("1696x954", -1, -1).equals(new Profile.Render("1696x954", 67, true))
              && xc.renderSetting("original", -1, -1).equals(new Profile.Render("original", 67, true)) && xc.renderSetting(null, 67, 1).equals(new Profile.Render("1920x1080", 67, true))
              && xc.renderSetting(null, -1, 0).equals(new Profile.Render("1920x1080", 50, false)), "only the unset part takes the default; the read path normalizes");
        check(xc.renderSetting("original", 67, 1).equals(new Profile.Render("original", 67, true)) && xc.renderSetting("1920x1080", 67, 1).equals(new Profile.Render("1920x1080", 67, true))
              && xc.renderSetting("1920x1080", 100, 1).equals(new Profile.Render("1920x1080", 100, true)) && xc.renderSetting("1536x864", 50, 0).equals(new Profile.Render("1536x864", 50, false)),
              "a stored setting is kept");
        {   // the default on every display and Upscaler: 1080p Performance is offered on the Pad 3, a 2400x1080 phone and an unknown display, FSR 3.1 or not; its host lines
            Profile[] ds = {xc, Profile.parse("0400000000F0F000\tX\t0\tx\t\t\t\t\t\t" + XC_WT + "\t\tsubmission\toriginal").get(0),
                            Profile.parse("0400000000F0F000\tX\t0\tx\t\t\t\t\t\t" + XC_WT + "\t\tsubmission\toriginal").get(0)};
            ds[1].wtDisplay(2400, 1080);   // ds[2]: no display set
            for (Profile d : ds) for (boolean f3 : new boolean[] {true, false}) {
                d.wtDevice(f3);
                check(d.renderSetting(null, -1, -1).equals(new Profile.Render("1920x1080", 50, true)) && java.util.Arrays.asList(d.wtOutputs(true)).contains("1920x1080"), "default on a display, FSR 3.1 " + f3);
                check(d.wtEnv(d.renderSetting(null, -1, -1)).equals(List.of("DM_WINDOW_SIZE=1920x1080", "DM_GFX_QUALITY=quality", "DM_OPMODE=1", "DM_DOCKED_SR_IDX=3")), "default host lines: " + d.wtEnv(d.renderSetting(null, -1, -1)));
            }
            xc.wtDevice(true);
        }
        check(xc.renderSetting("1920x1080", 33, 1).equals(new Profile.Render("1920x1080", 40, true)) && xc.renderSetting("1280x720", 100, 1).equals(new Profile.Render("1280x720", 100, true)), "stored values through the read path");
        // the device filter in the read path: a stored Native / Quality where it is hidden reads as the nearest valid slot (Balanced where valid)
        xc.wtDevice(false);
        check(xc.wtNormal("1920x1080", 100, true).equals(new Profile.Render("1920x1080", 67, true)) && xc.wtNormal("1696x954", 75, true).equals(new Profile.Render("1696x954", 67, true))
              && xc.wtNormal("1280x720", 100, true).equals(new Profile.Render("1280x720", 67, true)), "not FSR 3.1: Native / Quality -> Balanced");
        check(xc.wtEnv(xc.wtNormal("1920x1080", 100, true)).equals(List.of("DM_WINDOW_SIZE=1920x1080", "DM_GFX_QUALITY=quality", "DM_OPMODE=1", "DM_DOCKED_SR_IDX=3", "DM_DOCKED_RENDER_PCT=67")), "not FSR 3.1: 1080p Balanced still");
        xc.wtDevice(true);
        check(xc.wtNormal("1536x864", 100, true).equals(new Profile.Render("1536x864", 100, true)) && xc.wtNormal("1920x1080", 75, true).equals(new Profile.Render("1920x1080", 75, true))
              && xc.wtNormal("1920x1080", 100, true).equals(new Profile.Render("1920x1080", 100, true)) && xc.wtNormal("1696x954", 100, true).equals(new Profile.Render("1696x954", 100, true)),
              "FSR 3.1, any device: 864p / 954p / 1080p Native and 1080p Quality kept (no low-RAM limit)");
        // an unknown Resolution: the nearest lower one (the lowest when none is lower); handheld keeps the stored quality as its slot
        check(xc.wtNormal("1792x1008", 67, true).equals(new Profile.Render("1696x954", 67, true)), "1008p (not a Resolution) -> 954p");
        check(xc.wtNormal("3200x1800", 33, false).equals(new Profile.Render("2560x1440", 40, false)), "handheld: 1800p -> 1440p");
        check(xc.wtNormal("1280x720", 67, false).equals(new Profile.Render("original", 67, false)), "handheld: 720p -> Original (720p, the family's own)");
        check(xc.wtNormal("640x360", 67, true).equals(new Profile.Render("1280x720", 67, true)), "below every Resolution: the lowest");
        // the one-time reset and the restart line (start-only: any change while running)
        check(xc.wtReset().equals(new Profile.Render("original", 67, true)), "reset: Original, the game's own quality, Quality");
        check(xc.renderRestartNote(new Profile.Render("1920x1080", 50, true), new Profile.Render("original", 67, true), null, true)
              && !xc.renderRestartNote(new Profile.Render("original", 67, true), new Profile.Render("original", 67, true), null, true)
              && !xc.renderRestartNote(new Profile.Render("1920x1080", 50, true), null, new Profile.Render("original", 67, true), true), "restart line: in game, on a change only");
        // host lines: T, Graphics quality, the operation mode with the picked index (console only) and the render factor's pct for a factor pick
        String[][] env = {
            {"2560x1440", "50", "DM_DOCKED_SR_IDX=3"}, {"original", "67", "DM_DOCKED_SR_IDX=7"}, {"1696x954", "67", "DM_DOCKED_SR_IDX=7"}, {"1920x1080", "40", "DM_DOCKED_SR_IDX=0"},
            {"1280x720", "100", "DM_DOCKED_SR_IDX=7", "DM_DOCKED_RENDER_PCT=100"}, {"1536x864", "75", "DM_DOCKED_SR_IDX=7", "DM_DOCKED_RENDER_PCT=75"},
            {"1920x1080", "100", "DM_DOCKED_SR_IDX=3", "DM_DOCKED_RENDER_PCT=100"}, {"1920x1080", "75", "DM_DOCKED_SR_IDX=3", "DM_DOCKED_RENDER_PCT=75"},
            {"1920x1080", "67", "DM_DOCKED_SR_IDX=3", "DM_DOCKED_RENDER_PCT=67"}};
        for (String[] e : env) {
            List<String> w = new java.util.ArrayList<>(List.of("DM_WINDOW_SIZE=" + e[0], "DM_GFX_QUALITY=quality", "DM_OPMODE=1"));
            w.addAll(java.util.Arrays.asList(e).subList(2, e.length));
            List<String> got = xc.wtEnv(new Profile.Render(e[0], Integer.parseInt(e[1]), true));
            check(got.equals(w), e[0] + " " + e[1] + ": " + got);
        }
        check(xc.wtEnv(new Profile.Render("1920x1080", 67, false)).equals(List.of("DM_WINDOW_SIZE=1920x1080", "DM_GFX_QUALITY=performance", "DM_OPMODE=0")), "handheld: no index");
        check(java.util.Arrays.equals(xc.wtPcts(0, false), new int[] {50}), "handheld: Performance, fixed");
        // the 95 % fallback row (r100=7,3%95): labelled "Quality 95 %", sent as 95
        Profile x95 = Profile.parse("0400000000F0F000\tX\t0\tx\t\t\t\t\t\t" + XC_WT.replace("100=7,3;", "100=7,3%95;") + "\t\tsubmission\toriginal").get(0);
        x95.wtDisplay(3392, 2400);
        check(x95.wtPctLabel(100, new Profile.Render("1280x720", 100, true), up, hv).equals("Quality 95 %") && x95.wtEnv(new Profile.Render("1280x720", 100, true)).contains("DM_DOCKED_RENDER_PCT=95")
              && java.util.Arrays.equals(x95.wtPick(720, 100), new int[] {7, 2560, 1440, 95, 0x3ef2d27d, 1216, 684}), "95 %: " + x95.wtPctLabel(100, new Profile.Render("1280x720", 100, true), up, hv));
        // the older row (no slots): no slot offered, so nothing breaks (the string build.gradle makes for a row without slots is unchanged)
        Profile old = Profile.parse("0400000000F0F000\tX\t0\tx\t\t\t\t\t\trender:720:1536x864:3840x2160:::0:wt:720/864/1080/1440/1800:7=6/12,3=8/12,0=10/12:1280x720:1920x1080:d:4\t\tsubmission\toriginal").get(0);
        check(old.wtPcts(1080, true).length == 0 && old.wtPick(1080, 67) == null, "a row without slots offers no slot");
    }

    /**
     * A window_table game (build.gradle windowTableOf "render:…:wt", Profile.windowTable; Xenoblade Chronicles 3 - Nintendo Switch 2 Edition): the render_cfg rows' forms and
     * strings, the Resolution list with the game's largest window, Original as the Quality family's own DLSS output, the same host lines plus the display's 16:9 area; no
     * Upscaling quality, nothing in the in-game panel (GameSettings, SidePanel). A render_cfg game is no window_table game
     */
    static void windowTable(Profile other) throws IOException {
        Profile xc = Profile.parse("0400000000F0F000\tX\t0\tx\t\t\t\t\t\trender:720:1536x864:3840x2160:::0:wt\t\tsubmission\toriginal").get(0);
        check(xc.renderCfg() && xc.windowTable() && !xc.hasResolution() && xc.resolutionEnv("original").isEmpty(), "a window_table row: the three rows, not Game resolution");
        check(!other.windowTable(), "a render_cfg row is no window_table row");
        Map<String, String> r = strings();
        String h = r.get("render_res_height"), og = r.get("render_res_original"), hv = r.get("render_heavy");
        String[] outs = xc.renderOutputs();
        check(java.util.Arrays.equals(outs, new String[] {"3840x2160", "2560x1440", "1920x1080", "original", "1280x720"}), "Resolution: the game's largest window first: " + java.util.Arrays.toString(outs));
        String[] ol = new String[outs.length];
        for (int i = 0; i < outs.length; i++) ol[i] = xc.renderOutLabel(outs[i], h, og, hv);
        check(java.util.Arrays.equals(ol, new String[] {"2160p (heavy)", "1440p (heavy)", "1080p (heavy)", "864p (original docked)", "720p"}), "Resolution labels: " + java.util.Arrays.toString(ol));
        // the default: Original, Quality (the game's own start); a stored older Game resolution value
        check(xc.renderSetting(null, -1, -1).equals(new Profile.Render("original", 50, true)), "default: Original, Quality: " + xc.renderSetting(null, -1, -1));
        check(xc.renderSetting("original", -1, -1).equals(new Profile.Render("original", 50, true)), "old Original");
        check(xc.renderSetting("1920x1080", -1, -1).equals(new Profile.Render("1920x1080", 50, false)), "old Phone 1080p (the handheld row): 1080p, Performance");
        check(xc.renderSetting("3840x2160", 50, 1).equals(new Profile.Render("3840x2160", 50, true)), "2160p kept");
        check(Profile.renderEnv(new Profile.Render("2560x1440", 50, false)).equals(List.of("DM_WINDOW_SIZE=2560x1440", "DM_RENDER_PCT=50", "DM_GFX_QUALITY=performance")), "the same host lines");
        check(xc.renderPool(new Profile.Render("3840x2160", 100, true), true) == 0 && !xc.renderRestartNote(new Profile.Render("3840x2160", 50, true), null, new Profile.Render("original", 50, true), true),
              "no pool, no restart line");
        // the display's 16:9 area (loader.c window_table_apply): either orientation, the width a multiple of 32, at most the top entry
        check("DM_WINDOW_DISPLAY=3392x1908".equals(xc.windowDisplay(3392, 2400)) && "DM_WINDOW_DISPLAY=3392x1908".equals(xc.windowDisplay(2400, 3392)), "OnePlus Pad 3: " + xc.windowDisplay(3392, 2400));
        check("DM_WINDOW_DISPLAY=1920x1080".equals(xc.windowDisplay(2400, 1080)), "a 2400x1080 phone: " + xc.windowDisplay(2400, 1080));
        check("DM_WINDOW_DISPLAY=2560x1440".equals(xc.windowDisplay(2560, 1600)), "a 2560x1600 tablet: " + xc.windowDisplay(2560, 1600));
        check("DM_WINDOW_DISPLAY=3840x2160".equals(xc.windowDisplay(3840, 2400)) && "DM_WINDOW_DISPLAY=3840x2160".equals(xc.windowDisplay(4096, 2400)), "at most the top entry");
        check("DM_WINDOW_DISPLAY=2944x1656".equals(xc.windowDisplay(2960, 1848)), "rounded down to 32: " + xc.windowDisplay(2960, 1848));
        check(xc.windowDisplay(600, 300) == null, "too small");
        for (int w = 640; w <= 4200; w += 7) for (int hh = 360; hh <= 2600; hh += 11) {
            String d = xc.windowDisplay(w, hh);
            if (d == null) continue;
            String[] wh = d.substring(d.indexOf('=') + 1).split("x"); int[] s = {Integer.parseInt(wh[0]), Integer.parseInt(wh[1])};
            check(s[0] % 32 == 0 && s[0] * 9 == s[1] * 16 && s[0] <= Math.max(w, hh) && s[1] <= Math.min(w, hh) && s[0] <= 3840, "16:9 area " + w + "x" + hh + ": " + d);
        }
    }

    /**
     * Resolution, Upscaling quality and Graphics quality (build.gradle resolutionOf "render:…", Profile.renderCfg): shown only for a profile with a render_cfg row; the labels from
     * the string resources; the host's lines for each choice; the lazy migration of an older Game resolution value; the render target pool each setting needs (the host's
     * rt_pool.h table); and when the one restart line shows
     */
    static void render(Profile... others) throws IOException {
        String col = "render:720:2048x1152:1280x720:1008:1536=1920x1080/2048=2560x1440:1440";
        Profile fe = Profile.parse("04007EF01F8AE000\tF\t0\tx\t\t\t\t\t\t" + col + "\t\tsubmission\t1920x1080").get(0);
        check(fe.renderCfg() && !fe.hasResolution() && fe.resolutionEnv("1920x1080").isEmpty() && fe.modes() == null, "a render_cfg row: the three rows, not Game resolution");
        for (Profile o : others) check(!o.renderCfg(), "no render_cfg row: no render rows (" + o.resolution + ")");
        // the labels, from the string resources
        Map<String, String> r = strings();
        String h = r.get("render_res_height"), og = r.get("render_res_original"), hv = r.get("render_heavy");
        String[] up = r.get("render_upscale").split("\n"), gfx = r.get("render_gfx").split("\n");
        check("Resolution".equals(r.get("render_res_title")) && "Upscaling quality".equals(r.get("render_upscale_title")) && "Graphics quality".equals(r.get("render_gfx_title")), "row titles");
        String[] outs = fe.renderOutputs();
        check(java.util.Arrays.equals(outs, new String[] {"2560x1440", "original", "1920x1080", "1280x720"}), "Resolution: from 720p up, largest first: " + java.util.Arrays.toString(outs));
        String[] ol = new String[outs.length];
        for (int i = 0; i < outs.length; i++) ol[i] = fe.renderOutLabel(outs[i], h, og, hv);
        check(java.util.Arrays.equals(ol, new String[] {"1440p (heavy)", "1152p (original docked)", "1080p", "720p"}), "Resolution labels: " + java.util.Arrays.toString(ol));
        String[] pl = new String[Profile.RENDER_PCTS.length];
        for (int i = 0; i < pl.length; i++) pl[i] = Profile.renderPctLabel(Profile.RENDER_PCTS[i], up, hv);
        check(java.util.Arrays.equals(pl, new String[] {"Native (heavy)", "Quality", "Balanced", "Performance", "Ultra performance"}), "Upscaling labels: " + java.util.Arrays.toString(pl));
        check(java.util.Arrays.equals(Profile.RENDER_PCTS, new int[] {100, 67, 59, 50, 33}), "Upscaling: 100, 67, 59, 50, 33 %");
        check(java.util.Arrays.equals(gfx, new String[] {"Quality", "Performance"}), "Graphics quality labels");
        check("This change will apply on game restart.".equals(r.get("render_restart_note")), "the restart line");
        // the host's lines for each choice
        for (String o : outs) for (int p : Profile.RENDER_PCTS) for (boolean q : new boolean[] {true, false})
            check(Profile.renderEnv(new Profile.Render(o, p, q)).equals(List.of("DM_WINDOW_SIZE=" + o, "DM_RENDER_PCT=" + p, "DM_GFX_QUALITY=" + (q ? "quality" : "performance"))), "env " + o + " " + p);
        check(fe.renderOutH(new Profile.Render("original", 50, false)) == 0 && fe.renderOutH(new Profile.Render("2560x1440", 50, false)) == 1440, "the panel's output height");
        // the in-game panel's live call (Native.renderSet): each of the three at once, -1 for the ones the pick leaves as they were
        Profile.Render was = new Profile.Render("1920x1080", 50, false);
        check(fe.renderLive(was, was) == null, "live: nothing changed, no call");
        check(java.util.Arrays.equals(fe.renderLive(was, new Profile.Render("1920x1080", 50, true)), new int[] {-1, -1, 1})
                && java.util.Arrays.equals(fe.renderLive(new Profile.Render("1920x1080", 50, true), was), new int[] {-1, -1, 0}), "live: Graphics quality alone, both ways");
        check(java.util.Arrays.equals(fe.renderLive(was, new Profile.Render("original", 50, false)), new int[] {0, -1, -1})
                && java.util.Arrays.equals(fe.renderLive(was, new Profile.Render("1920x1080", 67, false)), new int[] {-1, 67, -1})
                && java.util.Arrays.equals(fe.renderLive(was, new Profile.Render("2560x1440", 100, true)), new int[] {1440, 100, 1}), "live: Resolution, Upscaling quality, all three");
        // the lazy migration (Prefs.render: the stored Game resolution value, then render_pct and gfx_quality, -1 when not stored)
        Object[][] mig = {
            {"2048x1152", -1, -1, "original", 50, true}, {"original", -1, -1, "original", 50, true}, {"1920x1080", -1, -1, "1920x1080", 50, false},
            {null, -1, -1, "1920x1080", 50, false}, {"960x540", -1, -1, "1280x720", 50, false}, {"848x480", -1, -1, "1280x720", 50, false},
            {"2560x1440", -1, -1, "2560x1440", 50, false}, {"1280x720", -1, -1, "1280x720", 50, false}, {"3840x2160", -1, -1, "1920x1080", 50, false},
            {"original", 67, 0, "original", 67, false}, {"2560x1440", 100, 1, "2560x1440", 100, true}, {"1920x1080", 40, 7, "1920x1080", 50, false}};
        for (Object[] m : mig) {
            Profile.Render got = fe.renderSetting((String) m[0], (Integer) m[1], (Integer) m[2]);
            check(got.equals(new Profile.Render((String) m[3], (Integer) m[4], (Boolean) m[5])), "migration of " + java.util.Arrays.toString(m) + ": " + got);
        }
        // the render target pool each setting needs (rt_pool.h, the host's unit test has the same table): 12 GB or less, and more (1536 at least)
        String[] ws = {"1280x720", "1920x1080", "original", "2560x1440"};
        int[] ps = {33, 50, 59, 67, 100};
        int[][] small = {{1008, 1008, 1008, 1008, 1008}, {1008, 1008, 1008, 1008, 1536}, {1008, 1008, 1008, 1536, 2048}, {1536, 1536, 1536, 1536, 2048}};
        for (int o = 0; o < 4; o++) for (int k = 0; k < 5; k++) {
            Profile.Render s = new Profile.Render(ws[o], ps[k], k % 2 == 0);
            check(fe.renderPool(s, true) == small[o][k] && fe.renderPool(s, false) == Math.max(1536, small[o][k]), "pool " + s + ": " + fe.renderPool(s, true));
        }
        check(java.util.Arrays.equals(fe.renderSize(new Profile.Render("2560x1440", 67, false)), new int[] {1706, 960})
                && java.util.Arrays.equals(fe.renderSize(new Profile.Render("1920x1080", 59, false)), new int[] {1132, 638})
                && java.util.Arrays.equals(fe.renderSize(new Profile.Render("original", 33, false)), new int[] {682, 384}), "render sizes as the host's");
        check(java.util.Arrays.equals(fe.renderPoolCap(1008), new int[] {1280, 720}) && java.util.Arrays.equals(fe.renderPoolCap(1536), new int[] {1920, 1080})
                && java.util.Arrays.equals(fe.renderPoolCap(2048), new int[] {2560, 1440}), "caps");
        // when "This change will apply on game restart." shows. The in-game panel: the pick's render size is above the started pool's cap (the host clamps it)
        Profile.Render s1080 = new Profile.Render("1920x1080", 50, false);
        check(fe.renderRestartNote(new Profile.Render("2560x1440", 67, false), s1080, null, true), "panel, 12 GB: 1440p 67 % after a 1008 MiB start");
        check(fe.renderRestartNote(new Profile.Render("1920x1080", 100, false), s1080, null, true), "panel, 12 GB: Native at 1080p after a 1008 MiB start");
        check(!fe.renderRestartNote(new Profile.Render("2560x1440", 50, false), s1080, null, true), "panel, 12 GB: 1440p 50 % fits 1280x720 (the host does not clamp)");
        check(!fe.renderRestartNote(new Profile.Render("1920x1080", 67, true), s1080, null, true) && !fe.renderRestartNote(s1080, s1080, null, true), "panel: within the cap, quality alone");
        // Graphics quality alone never changes the pool, so it never shows the line (in the panel or in Game settings), on any setting and either device class
        for (String o : outs) for (int p : Profile.RENDER_PCTS) for (boolean low : new boolean[] {true, false}) {
            Profile.Render a = new Profile.Render(o, p, false), b = new Profile.Render(o, p, true);
            check(fe.renderPool(a, low) == fe.renderPool(b, low) && fe.renderRestartNote(b, a, null, low) == fe.renderRestartNote(a, a, null, low)
                    && fe.renderRestartNote(a, b, null, low) == fe.renderRestartNote(b, b, null, low) && !fe.renderRestartNote(b, null, a, low) && !fe.renderRestartNote(a, null, b, low),
                    "quality alone, no line: " + a + (low ? " 12 GB" : " more"));
        }
        check(!fe.renderRestartNote(new Profile.Render("2560x1440", 67, false), s1080, null, false), "panel, more than 12 GB: 1440p 67 % fits the 1536 MiB start");
        check(fe.renderRestartNote(new Profile.Render("2560x1440", 100, false), s1080, null, false), "panel, more than 12 GB: 1440p Native needs 2048 MiB");
        check(!fe.renderRestartNote(new Profile.Render("1920x1080", 50, false), new Profile.Render("2560x1440", 100, false), null, true), "panel: a smaller pick after a 2048 MiB start");
        // Game settings (no game running): the pick needs another pool size than the setting stored before it
        check(fe.renderRestartNote(new Profile.Render("2560x1440", 50, false), null, s1080, true), "settings, 12 GB: 1080p to 1440p (1008 to 1536 MiB)");
        check(fe.renderRestartNote(s1080, null, new Profile.Render("2560x1440", 50, false), true), "settings, 12 GB: 1440p to 1080p (1536 to 1008 MiB)");
        check(!fe.renderRestartNote(new Profile.Render("1280x720", 100, true), null, s1080, true), "settings: the same pool");
        check(!fe.renderRestartNote(new Profile.Render("2560x1440", 67, false), null, s1080, false), "settings, more than 12 GB: 1536 both");
        check(fe.renderRestartNote(new Profile.Render("original", 100, false), null, s1080, false), "settings, more than 12 GB: 1152p Native needs 2048 MiB");
        check(!fe.renderRestartNote(new Profile.Render("2560x1440", 50, false), null, null, true), "settings: nothing stored before");
        // without an rt_pool row: no pool, never the line
        Profile np = Profile.parse("04007EF01F8AE000\tF\t0\tx\t\t\t\t\t\trender:720:2048x1152:1280x720:::\t\tsubmission\t1920x1080").get(0);
        check(np.renderCfg() && np.renderPool(s1080, true) == 0 && !np.renderRestartNote(new Profile.Render("2560x1440", 100, false), s1080, null, true)
                && !np.renderRestartNote(new Profile.Render("2560x1440", 100, false), null, s1080, true), "no rt_pool row: no restart line");
    }

    static void backup(File t) throws Exception {
        File s = save(t, "v1"), bk = new File(t, "save-backups/040074A01BF12000");
        SaveStore.Manifest before = SaveStore.scan(s);
        SaveStore.Backup b = SaveStore.backup(s, bk, "20261103-140000");
        check(b.dir.equals(new File(bk, "20261103-140000")) && b.files == 2 && !b.device, "the backup's folder and file count, no device save");
        check(SaveStore.scan(new File(b.dir, "main")).diff(before) == null, "the backup holds the save in main/");
        check(SaveStore.scan(s).diff(before) == null, "the save is untouched");
        check(new File(bk, "20261103-140000" + SaveStore.MANIFEST).isFile() && new File(b.dir, "main/empty").isDirectory(), "the manifest beside it; empty folders kept");
        SaveStore.Backup b2 = SaveStore.backup(s, bk, "20261103-140000");
        check(b2.name.equals("20261103-140000-2"), "a second backup in the same second gets -2");
        new File(bk, SaveStore.PARTIAL + "20261103-150000").mkdirs();   // a backup stopped while it copied (fresh: kept)
        new File(bk, "loose").mkdirs();                                 // a folder without a manifest
        List<SaveStore.Backup> l = SaveStore.list(bk);
        check(l.size() == 2 && l.get(0).name.equals("20261103-140000-2"), "list: the two backups, newest first, nothing else");
        check(l.get(0).source.equals(s.getAbsolutePath()) && l.get(0).bytes == before.bytes, "list: source and size from the manifest");
        try { SaveStore.backup(s, new File(s, "inside"), "x"); check(false, "a backups folder inside the save is refused"); } catch (IOException e) { n++; }
        try { SaveStore.backup(new File(t, "nothing"), bk, "x"); check(false, "no save folder is refused"); } catch (IOException e) { n++; }
    }

    static void restore(File t) throws Exception {
        File s = save(t, "old"), bk = new File(t, "save-backups/040074A01BF12000");
        write(new File(s, "extra.bin"), "only in the old save");
        SaveStore.Manifest old = SaveStore.scan(s);
        File other = save(new File(t, "other"), "new");
        new File(other, "empty").delete();
        write(new File(other, "device-ish/settings.bin"), "settings");
        SaveStore.Backup b = SaveStore.backup(other, bk, "20261101-090000");
        SaveStore.Manifest want = SaveStore.scan(other);
        SaveStore.Restored r = SaveStore.restore(b.dir, s, bk, "20261103-160000");
        check(SaveStore.scan(s).diff(want) == null, "the save is the backup's");
        check(!new File(s, "extra.bin").exists() && !new File(s, "empty").exists(), "what the backup lacks is gone");
        check(r.before != null && r.before.name.equals("20261103-160000" + SaveStore.BEFORE_RESTORE), "the automatic backup first");
        check(SaveStore.scan(new File(r.before.dir, "main")).diff(old) == null, "the automatic backup holds the old save");
        check(!SaveStore.pending(s) && !new File(s.getPath() + SaveStore.RESTORE_SUFFIX).exists(), "no marker, set file or copy left");
        // import from a folder without a manifest, into a save folder that does not exist yet: no automatic backup (nothing to keep)
        File fresh = new File(t, "saves/0400C3F00006E000");
        SaveStore.Restored r2 = SaveStore.restore(other, fresh, new File(t, "save-backups/0400C3F00006E000"), "20261103-170000");
        check(r2.before == null && SaveStore.scan(fresh).diff(SaveStore.scan(other)) == null, "import into a new save folder");
        try { SaveStore.restore(new File(s, "common"), s, bk, "x"); check(false, "a source inside the save is refused"); } catch (IOException e) { n++; }
    }

    /** A game with a device save (<DM_SAVE>_device, hle_fs.c): one backup holds both, a restore swaps both */
    static void device(File t) throws Exception {
        File s = save(t, "a"), d = SaveStore.device(s), bk = new File(t, "save-backups/040074A01BF12000");
        write(new File(d, "island.dat"), "device a");
        SaveStore.Backup b = SaveStore.backup(s, bk, "20261103-100000");
        check(b.device && new File(b.dir, "device/island.dat").isFile() && new File(b.dir, "main/slot0.bin").isFile(), "the backup holds main/ and device/");
        SaveStore.Manifest wantMain = SaveStore.scan(s), wantDev = SaveStore.scan(d);
        write(new File(s, "slot0.bin"), "slot0 b");
        write(new File(d, "island.dat"), "device b");
        write(new File(d, "new.dat"), "only in b");
        SaveStore.Restored r = SaveStore.restore(b.dir, s, bk, "20261103-110000");
        check(r.parts.contains(SaveStore.DEVICE) && SaveStore.scan(s).diff(wantMain) == null && SaveStore.scan(d).diff(wantDev) == null, "both parts restored");
        check(r.before.device && new File(r.before.dir, "device/new.dat").isFile(), "the automatic backup holds the device save too");
        check(!new File(d.getPath() + SaveStore.RESTORE_SUFFIX).exists() && !SaveStore.pending(s), "nothing left beside the device save");
        // stopped after the set file, before the device part got its marker: recover gives it one and finishes both
        write(new File(s, "slot0.bin"), "slot0 c");
        write(new File(d, "island.dat"), "device c");
        File am = new File(s.getPath() + SaveStore.RESTORE_SUFFIX), ad = new File(d.getPath() + SaveStore.RESTORE_SUFFIX);
        SaveStore.copyTree(new File(b.dir, "main"), am);
        SaveStore.copyTree(new File(b.dir, "device"), ad);
        write(SaveStore.setFile(s), s.getAbsolutePath() + "\t" + am.getAbsolutePath() + "\n" + d.getAbsolutePath() + "\t" + ad.getAbsolutePath() + "\n");
        write(SaveStore.marker(s, 1), am.getAbsolutePath());
        File blocked = SaveStore.marker(d, 2);
        check(blocked.mkdir(), "block access to the second device marker");
        try { SaveStore.recover(s); check(false, "unknown device journal must stop both parts"); }
        catch (IOException expected) { n++; }
        check(SaveStore.setFile(s).isFile() && am.isDirectory() && ad.isDirectory(), "restore stays staged on marker error");
        check(blocked.delete(), "remove the synthetic obstruction");
        check(SaveStore.recover(s), "recover finds the set file");
        check(SaveStore.scan(s).diff(wantMain) == null && SaveStore.scan(d).diff(wantDev) == null && !SaveStore.pending(s) && !am.exists() && !ad.exists(), "both parts finished");
        // a set file naming another folder is refused
        write(SaveStore.setFile(s), new File(t, "elsewhere").getAbsolutePath() + "\t" + am.getAbsolutePath() + "\n");
        try { SaveStore.recover(s); check(false, "a set file naming another folder is refused"); } catch (IOException e) { n++; }
        SaveStore.setFile(s).delete();
    }

    static void damaged(File t) throws Exception {
        File s = save(t, "cur"), bk = new File(t, "save-backups/040074A01BF12000");
        SaveStore.Backup b = SaveStore.backup(s, bk, "20261101-000000");
        write(new File(b.dir, "main/slot0.bin"), "bit rot");
        write(new File(s, "slot0.bin"), "progress since");
        SaveStore.Manifest cur = SaveStore.scan(s);
        try { SaveStore.restore(b.dir, s, bk, "20261103-180000"); check(false, "a damaged backup is refused"); } catch (IOException e) { check(e.getMessage().contains("damaged"), "says damaged"); }
        check(SaveStore.scan(s).diff(cur) == null, "the save is untouched");
        check(SaveStore.list(bk).size() == 1, "no automatic backup was made for a refused restore");
    }

    static void crash(File t) throws Exception {
        // stopped after the marker, before stage 1: recover finishes it
        File s = save(t, "old");
        write(new File(s, "stale.bin"), "stale");
        File a = new File(s.getPath() + SaveStore.RESTORE_SUFFIX);
        write(new File(a, "slot0.bin"), "slot0 new");
        write(new File(a, "x/x.bin"), "x");
        SaveStore.Manifest want = SaveStore.scan(a);
        write(SaveStore.marker(s, 1), a.getAbsolutePath());
        File unreadable = new File(a.getPath()) {
            private static final long serialVersionUID = 1L;
            @Override public File[] listFiles() { return null; }
        };
        try { SaveStore.stagedFiles(unreadable); check(false, "unreadable staging directory is not empty"); }
        catch (IOException expected) { n++; }
        check(SaveStore.recover(s), "recover finds the marker");
        check(SaveStore.scan(s).diff(want) == null && !SaveStore.pending(s) && !a.exists(), "the swap was finished");
        check(!SaveStore.recover(s), "nothing left to recover");
        // stopped in stage 2 of a host commit (b.new): pend2 there, some files moved already
        File nw = new File(s.getPath() + ".new");
        write(new File(nw, "slot0.bin"), "slot0 newer");
        write(new File(nw, "common.bin"), "common newer");
        want = SaveStore.scan(nw);
        SaveStore.deleteTree(new File(s, "x"));
        write(SaveStore.marker(s, 2), nw.getAbsolutePath());
        check(new File(nw, "common.bin").renameTo(new File(s, "common.bin")), "a file moved before the stop");
        SaveStore.recover(s);
        check(SaveStore.scan(s).diff(want) == null && !SaveStore.pending(s), "stage 2 finished");
    }

    /** The journal's rules (the same as plat_swap_recover's): which markers run, which are refused */
    static void markers(File t) throws Exception {
        File s = save(t, "cur"), foreign = new File(t, "foreign");
        write(new File(foreign, "keep.bin"), "not a save");
        SaveStore.Manifest cur = SaveStore.scan(s), fk = SaveStore.scan(foreign);
        // a marker naming anything but <save>.new / .re / .restore
        write(SaveStore.marker(s, 1), foreign.getAbsolutePath());
        try { SaveStore.recover(s); check(false, "a marker naming a foreign folder is refused"); } catch (IOException e) { n++; }
        check(SaveStore.scan(s).diff(cur) == null && SaveStore.scan(foreign).diff(fk) == null, "the save and the foreign folder are untouched");
        write(SaveStore.marker(s, 1), new File(foreign, s.getName() + ".new").getAbsolutePath());   // the right name in another folder
        try { SaveStore.recover(s); check(false, "a sibling's name in another folder is refused"); } catch (IOException e) { n++; }
        // .pend1 whose folder is gone
        write(SaveStore.marker(s, 1), new File(s.getPath() + ".new").getAbsolutePath());
        try { SaveStore.recover(s); check(false, ".pend1 with its folder gone is refused"); } catch (IOException e) { n++; }
        check(SaveStore.scan(s).diff(cur) == null, "and the save is untouched");
        try { SaveStore.backup(s, new File(t, "bk"), "x"); check(false, "no backup while the journal cannot be finished"); } catch (IOException e) { n++; }
        // an empty .pend2 is dropped and .pend1 is still looked at
        File a = new File(s.getPath() + SaveStore.RESTORE_SUFFIX);
        write(new File(a, "only.bin"), "only");
        SaveStore.Manifest want = SaveStore.scan(a);
        write(SaveStore.marker(s, 1), a.getAbsolutePath());
        write(SaveStore.marker(s, 2), "");
        check(SaveStore.recover(s) && SaveStore.scan(s).diff(want) == null && !SaveStore.pending(s), "empty .pend2 dropped, .pend1 finished");
        // .pend2 with its folder gone: stage 2 has nothing left to move, the markers go
        write(SaveStore.marker(s, 2), a.getAbsolutePath());
        check(SaveStore.recover(s) && !SaveStore.pending(s) && SaveStore.scan(s).diff(want) == null, ".pend2 with its folder gone is finished");
        // a legacy <save>.old with no save: it comes back (the host's rule), and then backs up like any save
        File s2 = new File(t, "saves2/0100000000010000"), old = new File(s2.getPath() + ".old");
        write(new File(old, "slot.bin"), "legacy");
        SaveStore.Backup b = SaveStore.backup(s2, new File(t, "bk2"), "20261103-120000");
        check(new File(s2, "slot.bin").isFile() && !old.exists() && new File(b.dir, "main/slot.bin").isFile(), "<save>.old with no save came back and was backed up");
        write(new File(old, "slot.bin"), "stale old");
        SaveStore.recover(s2);
        check(!old.exists() && SaveStore.sha256(new File(s2, "slot.bin")).equals(SaveStore.sha256(new File(b.dir, "main/slot.bin"))), "<save>.old beside a save goes");
    }

    /** Within one process the lock is taken once */
    static void lockSameProcess(File t) throws Exception {
        File s = save(t, "x");
        try (SaveStore.Lock l = SaveStore.lock(s)) {
            check(SaveStore.inUse(s), "inUse while held");
            try { SaveStore.backup(s, new File(t, "bk"), "x"); check(false, "a backup while the lock is held is refused"); } catch (IOException e) { check(e.getMessage().contains("in use"), "says in use"); }
        }
        check(!SaveStore.inUse(s), "free after close");
        SaveStore.backup(s, new File(t, "bk"), "20261103-130000");
        n++;
    }

    /** Another process holds the lock (dm/tools/tests/test_android_saves.py runs "hold" first) */
    static void locked(File s) throws Exception {
        int k = 0;
        try { SaveStore.backup(s, new File(s.getParentFile(), "bk-locked"), "x"); } catch (IOException e) { if (e.getMessage().contains("in use")) k++; }
        try { SaveStore.restore(new File(s.getParentFile(), "src"), s, new File(s.getParentFile(), "bk-locked"), "x"); } catch (IOException e) { if (e.getMessage().contains("in use")) k++; }
        try { SaveStore.recover(s); } catch (IOException e) { if (e.getMessage().contains("in use")) k++; }
        System.out.println("refused " + k + (SaveStore.inUse(s) ? " inUse" : ""));
    }

    /** The re-review's cases: the crash between .pend2 and .pend1's delete, the set phase's empty marker, a restore that would mix device saves, a .partial finished */
    static void review3(File t) throws Exception {
        // both markers (a stop after .pend2 was written, before .pend1 went): .pend1 goes first, then stage 2
        File s = save(t, "old"), a = new File(s.getPath() + ".new");
        write(new File(a, "slot0.bin"), "new");
        SaveStore.Manifest want = SaveStore.scan(a);
        SaveStore.deleteTree(new File(s, "common"));
        SaveStore.deleteTree(new File(s, "empty"));   // stage 1 had run: what a lacks is gone
        write(SaveStore.marker(s, 1), a.getAbsolutePath());
        write(SaveStore.marker(s, 2), a.getAbsolutePath());
        check(SaveStore.recover(s) && SaveStore.scan(s).diff(want) == null && !SaveStore.pending(s) && !a.exists(), "both markers: finished from .pend2");
        // the state an older recovery left by stopping after its stage 2 and before deleting .pend1: .pend1 naming an a of empty folders. Stage 1 would empty the save
        write(new File(s, "more.bin"), "more");
        want = SaveStore.scan(s);
        new File(a, "x/y").mkdirs();
        write(SaveStore.marker(s, 1), a.getAbsolutePath());
        check(SaveStore.recover(s) && SaveStore.scan(s).diff(want) == null && !SaveStore.pending(s) && !a.exists(), ".pend1 naming an emptied copy: the save kept, the marker gone");
        // the set phase: the set file there, main's .pend1 written but empty, the device part without one
        File s2 = save(new File(t, "set"), "old"), d2 = SaveStore.device(s2);
        write(new File(d2, "dev.bin"), "dev old");
        File am = new File(s2.getPath() + SaveStore.RESTORE_SUFFIX), ad = new File(d2.getPath() + SaveStore.RESTORE_SUFFIX);
        write(new File(am, "slot0.bin"), "main new");
        write(new File(ad, "dev.bin"), "dev new");
        SaveStore.Manifest wm = SaveStore.scan(am), wd = SaveStore.scan(ad);
        write(SaveStore.setFile(s2), s2.getAbsolutePath() + "\t" + am.getAbsolutePath() + "\n" + d2.getAbsolutePath() + "\t" + ad.getAbsolutePath() + "\n");
        write(SaveStore.marker(s2, 1), "");
        check(SaveStore.recover(s2) && SaveStore.scan(s2).diff(wm) == null && SaveStore.scan(d2).diff(wd) == null && !SaveStore.pending(s2), "set phase with an empty .pend1: both parts restored");
        // a backup without a device save into a save that has one: refused
        File s3 = save(new File(t, "mix"), "cur"), bk = new File(t, "mix/bk");
        SaveStore.Backup noDev = SaveStore.backup(s3, bk, "20261101-000000");
        write(new File(SaveStore.device(s3), "dev.bin"), "dev");
        SaveStore.Manifest cur = SaveStore.scanParts(SaveStore.parts(s3));
        try { SaveStore.restore(noDev.dir, s3, bk, "20261103-000000"); check(false, "a restore that would mix device saves is refused"); } catch (IOException e) { check(e.getMessage().contains("device save"), "says device save"); }
        check(SaveStore.scanParts(SaveStore.parts(s3)).diff(cur) == null, "and nothing changed");
        // a .partial whose manifest is beside it (stopped before the rename) gets its name; one without goes
        SaveStore.Backup b = SaveStore.backup(s3, bk, "20250101-000000");
        File partial = new File(bk, SaveStore.PARTIAL + b.name);
        check(b.dir.renameTo(partial), "made a stopped rename");
        File broken = new File(bk, SaveStore.PARTIAL + "20250102-000000");
        write(new File(broken, "main/x"), "x");
        long old = System.currentTimeMillis() - 2 * SaveStore.STALE_MS;
        partial.setLastModified(old); broken.setLastModified(old);
        SaveStore.cleanStale(bk, System.currentTimeMillis());
        check(b.dir.isDirectory() && !partial.exists() && !broken.exists() && SaveStore.list(bk).stream().anyMatch(x -> x.name.equals(b.name)), "the verified .partial finished, the other removed");
    }

    static void edges(File t) throws Exception {
        File s = save(t, "cur"), bk = new File(t, "save-backups/040074A01BF12000");
        File a = new File(s.getPath() + SaveStore.RESTORE_SUFFIX);
        write(new File(a, "x.bin"), "x");
        try { SaveStore.restore(a, s, bk, "x"); check(false, "import from <save>.restore is refused"); } catch (IOException e) { n++; }
        try { SaveStore.restore(new File(s.getPath() + ".work"), s, bk, "x"); check(false, "import from <save>.work is refused"); } catch (IOException e) { n++; }
        // a path through a link to the save is the save (canonical paths)
        File link = new File(t, "link");
        Files.createSymbolicLink(link.toPath(), s.getParentFile().toPath());
        check(SaveStore.inside(new File(link, s.getName() + "/common"), s), "inside() by canonical paths");
        check(SaveStore.refuseSource(new File(link, s.getName()), s) != null, "the save through a link is refused as a source");
        // stale leftovers: old .partial-* and orphan manifests go, a finished backup (however old) and fresh leftovers stay
        SaveStore.Backup b = SaveStore.backup(s, bk, "20250101-000000");
        File partial = new File(bk, SaveStore.PARTIAL + "20250102-000000"), orphan = new File(bk, "20250103-000000" + SaveStore.MANIFEST), fresh = new File(bk, SaveStore.PARTIAL + "now");
        write(new File(partial, "main/x"), "x");
        write(orphan, "# nxnative save backup 1\n");
        fresh.mkdirs();
        long old = System.currentTimeMillis() - 2 * SaveStore.STALE_MS;
        for (File f : new File[] {partial, orphan, b.dir, new File(bk, b.name + SaveStore.MANIFEST)}) f.setLastModified(old);
        List<File> gone = SaveStore.cleanStale(bk, System.currentTimeMillis());
        check(gone.size() == 2 && !partial.exists() && !orphan.exists(), "stale .partial and orphan manifest removed");
        check(b.dir.isDirectory() && new File(bk, b.name + SaveStore.MANIFEST).isFile() && fresh.isDirectory(), "the finished backup and fresh leftovers stay");
        // the post-restore comparison ignores case (shared storage keeps a file's old case when a rename only changes it)
        SaveStore.Manifest x = new SaveStore.Manifest(), y = new SaveStore.Manifest();
        x.entries.put("Slot.bin", "f aa 1");
        y.entries.put("slot.bin", "f aa 1");
        check(x.diff(y) != null && x.diff(y, true) == null, "case-insensitive comparison");
    }

    /** Everything under a folder (path → hash, size and time, "d" for a folder), lock files left out: the old save's folder before and after */
    static Map<String, String> snapshot(File root) throws IOException {
        Map<String, String> m = new java.util.TreeMap<>();
        if (!root.exists()) return m;
        try (java.util.stream.Stream<java.nio.file.Path> w = Files.walk(root.toPath())) {
            for (java.nio.file.Path p : (Iterable<java.nio.file.Path>) w::iterator) {
                if (p.toString().endsWith(SaveStore.LOCK_SUFFIX)) continue;
                m.put(root.toPath().relativize(p).toString(), Files.isDirectory(p) ? "d" : SaveStore.sha256(p.toFile()) + " " + Files.size(p) + " " + Files.getLastModifiedTime(p));
            }
        }
        return m;
    }

    static String text(File f) throws IOException { return new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8); }

    static void migrate(File t) throws Exception {
        // the old default beside the game (<Switch2>/saves/<id>, with its device save) and the app's save (Android/data/<pkg>/files/saves/<id>)
        File old = save(new File(t, "Switch2"), "old"), app = new File(t, "appdata/saves/040074A01BF12000");
        write(new File(SaveStore.device(old), "dev.bin"), "device old");
        File oldRoot = old.getParentFile();
        Map<String, String> before = snapshot(oldRoot);
        check(SaveMigrate.needed(old, app), "needed: the app save is empty, the old one has a save");
        SaveMigrate.Result r = SaveMigrate.migrate(old, app);
        check(r.state == SaveMigrate.State.COPIED, "copied: " + r);
        check(SaveStore.scanParts(SaveStore.parts(app)).diff(SaveStore.scanParts(SaveStore.parts(old))) == null, "the app save (main and device) is the old one, file by file");
        check(new File(app, "empty").isDirectory() && r.copied.files == 3, "empty folders kept; three files copied");
        check(snapshot(oldRoot).equals(before), "the old folder is untouched (files, sizes, hashes, times)");
        check(!SaveMigrate.staging(app).exists(), "no staging folder left");
        check(!SaveMigrate.needed(old, app), "not needed again");
        // never over a save: the app's own save stays as it is, however the old one changes
        write(new File(app, "slot0.bin"), "slot0 played in the app");
        write(new File(old, "slot0.bin"), "slot0 played by an older version");
        before = snapshot(oldRoot);
        Map<String, String> appBefore = snapshot(app.getParentFile());
        r = SaveMigrate.migrate(old, app);
        check(r.state == SaveMigrate.State.APP_HAS_SAVE, "a non-empty app save is never copied over: " + r);
        check(snapshot(app.getParentFile()).equals(appBefore) && snapshot(oldRoot).equals(before), "neither save changed");

        // an app save with only empty folders (the host made them) takes the copy
        File t2 = new File(t, "emptyapp"), old2 = save(new File(t2, "Switch2"), "two"), app2 = new File(t2, "appdata/saves/040074A01BF12000");
        new File(app2, "sub/deeper").mkdirs();
        r = SaveMigrate.migrate(old2, app2);
        check(r.state == SaveMigrate.State.COPIED && SaveStore.scan(app2).diff(SaveStore.scan(old2)) == null, "empty folders only: copied, " + r);
        check(!SaveStore.device(app2).exists(), "no device save made when the old one has none");
        // no old save: nothing
        File t3 = new File(t, "none"), old3 = new File(t3, "Switch2/saves/040074A01BF12000"), app3 = new File(t3, "appdata/saves/040074A01BF12000");
        old3.mkdirs();
        r = SaveMigrate.migrate(old3, app3);
        check(r.state == SaveMigrate.State.NO_OLD_SAVE && !app3.exists(), "no old save: nothing copied, " + r);

        // an old save with an unfinished commit: not copied (the host finishes it in the old folder this start), the old folder untouched
        File t4 = new File(t, "pending"), old4 = save(new File(t4, "Switch2"), "four"), app4 = new File(t4, "appdata/saves/040074A01BF12000");
        write(new File(old4.getPath() + ".new/slot0.bin"), "newer");
        write(SaveStore.marker(old4, 2), old4.getPath() + ".new");
        before = snapshot(old4.getParentFile());
        r = SaveMigrate.migrate(old4, app4);
        check(r.state == SaveMigrate.State.FAILED && r.message.contains("unfinished"), "an old save with a journal is not copied: " + r);
        check(!SaveMigrate.hasSave(app4) && snapshot(old4.getParentFile()).equals(before), "nothing in the app, the old folder untouched");

        // a copy that fails part way leaves no save to play from, and the next start copies it whole
        File t5 = new File(t, "fail"), old5 = save(new File(t5, "Switch2"), "five"), app5 = new File(t5, "appdata/saves/040074A01BF12000");
        write(new File(SaveStore.device(old5), "dev.bin"), "device five");
        before = snapshot(old5.getParentFile());
        new File(app5, "stuck").mkdirs();
        // the move of the main save fails after the device save went in: a folder that cannot be cleared (a POSIX permission; Java on Windows cannot make a
        // folder unwritable, so a Windows host cannot set this up: not checked there)
        if (app5.setWritable(false)) {
            r = SaveMigrate.migrate(old5, app5);
            app5.setWritable(true);
            check(r.state == SaveMigrate.State.FAILED, "the failed move is reported: " + r);
            check(SaveStore.hasFiles(SaveStore.device(app5)), "set up: the failure came after the device save went in");
            check(!SaveStore.hasFiles(app5) && SaveMigrate.needed(old5, app5), "no main save in the app: the old folder is played, and the copy is needed still");
            check(!SaveMigrate.staging(app5).exists() && snapshot(old5.getParentFile()).equals(before), "no staging left; the old folder untouched");
            r = SaveMigrate.migrate(old5, app5);
            check(r.state == SaveMigrate.State.COPIED && SaveStore.scanParts(SaveStore.parts(app5)).diff(SaveStore.scanParts(SaveStore.parts(old5))) == null,
                    "the next start copies it whole (the device save left in the app was the old one's copy): " + r);
        } else System.err.println("a failed move: not checked, this host cannot make a folder unwritable");
        // a device save in the app that is not the old one's copy: not played as half a save
        File t6 = new File(t, "foreigndevice"), old6 = save(new File(t6, "Switch2"), "six"), app6 = new File(t6, "appdata/saves/040074A01BF12000");
        write(new File(SaveStore.device(old6), "dev.bin"), "device six");
        write(new File(SaveStore.device(app6), "dev.bin"), "another device save");
        r = SaveMigrate.migrate(old6, app6);
        check(r.state == SaveMigrate.State.FAILED && !SaveStore.hasFiles(app6) && text(new File(SaveStore.device(app6), "dev.bin")).equals("another device save"),
                "a foreign device save: refused, kept, nothing copied: " + r);
        // the old save in use (a backup of it works in this process): refused, nothing copied
        File t7 = new File(t, "locked"), old7 = save(new File(t7, "Switch2"), "seven"), app7 = new File(t7, "appdata/saves/040074A01BF12000");
        try (SaveStore.Lock l = SaveStore.lock(old7)) {
            r = SaveMigrate.migrate(old7, app7);
        }
        check(r.state == SaveMigrate.State.FAILED && !SaveMigrate.hasSave(app7), "the old save in use: not copied, " + r);
    }
}
