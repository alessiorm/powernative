package dev.nxnative.android;

/**
 * PanelLook, PictureFit and DlssTune on the JVM (dm/tools/tests/test_android_panel.py): the panel's size presets, the picture size slider, the picture's rectangle and the DLSS stand-in's Upscaler row.
 * Prints "ok" or throws; with the argument "grid", prints the rectangles in pixels for the test to compare with the present's vka_fit_rect
 */
public final class PanelJvmTest {
    private static void check(boolean c, String what) { if (!c) throw new AssertionError(what); }
    private static boolean near(float a, float b) { return Math.abs(a - b) < 1e-4f; }

    static final int[][] VIEWS = {{2400, 1080}, {1920, 1080}, {1200, 900}, {2208, 1840}, {1080, 2400}};
    static final int[] SIZES = {100, 95, 80, 50, 10, 0};
    static final float[] PLACES = {0, 0.5f, 1};

    public static void main(String[] args) {
        if (args.length > 0 && args[0].equals("grid")) {
            for (int[] v : VIEWS) for (int st = 0; st < 2; st++) for (int s : SIZES) for (float p : PLACES) {
                float[] r = PictureFit.rect(v[0], v[1], p, p, st == 1, s);
                System.out.println(v[0] + " " + v[1] + " " + st + " " + s + " " + Math.round(p * 10000) + " "
                        + Math.round(r[0] * v[0]) + " " + Math.round(r[1] * v[1]) + " " + Math.round(r[2] * v[0]) + " " + Math.round(r[3] * v[1]));
            }
            return;
        }
        // The DLSS stand-in's sliders (DlssTune): five clarity steps, Balanced (2) the default and the last one marked; sharpness 0..30 in 5s, 15 the default; the host's lines
        check(DlssTune.clarityNames().length == 5 && DlssTune.clarityName(DlssTune.CLARITY_DEFAULT).equals("Balanced")
                && DlssTune.clarityName(4).equals("Clearest (may flicker in combat)") && DlssTune.clarityName(0).equals("Steadiest"), "clarity names");
        check(DlssTune.SHARPS.length == 7 && DlssTune.SHARPS[DlssTune.SHARP_DEFAULT] == 15 && DlssTune.SHARPS[6] == 30 && DlssTune.sharpName(0).equals("Off"), "sharpness steps");
        check(DlssTune.lines(2, DlssTune.SHARP_DEFAULT).equals(java.util.List.of("DM_VK_GSR2_CLARITY=2", "DM_VK_DLSS_SHARP=15", "DM_VK_FSR3_SHARP=0.50")), "default lines");
        check(DlssTune.lines(4, 0).equals(java.util.List.of("DM_VK_GSR2_CLARITY=4", "DM_VK_DLSS_SHARP=0", "DM_VK_FSR3_SHARP=0.00")) && DlssTune.lines(9, -1).equals(DlssTune.lines(2, 3)), "lines, out of range");
        // Its Upscaler row (dlss_mode): GSR 2 the default, then FSR 1, bilinear -> DM_VK_DLSS 3 / 2 / 1; unset or unknown -> 3; the sliders shown by mode
        check(DlssTune.MODE_NAMES.length == 4 && DlssTune.MODE_DEFAULT == 0 && DlssTune.MODE_DLSS[0] == 3 && DlssTune.MODE_DLSS[1] == 2 && DlssTune.MODE_DLSS[2] == 1 && DlssTune.MODE_DLSS[3] == 4, "upscaler modes");
        check(DlssTune.lines(3, 2, 3, 4, 0.25f).get(0).equals("DM_VK_DLSS=4") && !DlssTune.showsClarity(3) && DlssTune.showsSharp(3), "dlss_mode FSR 3.1: the sharpness slider alone");
        for (int m : new int[] {-1, 4, 7}) check(DlssTune.lines(m, 2, 3, 4, 0.25f).get(0).equals("DM_VK_DLSS=3"), "dlss_mode unknown " + m + ": GSR 2");
        check(DlssTune.lines(1, 2, 3, 4, 0.25f).get(0).equals("DM_VK_DLSS=2") && DlssTune.lines(2, 2, 3, 4, 0.25f).get(0).equals("DM_VK_DLSS=1"), "dlss_mode FSR 1, bilinear");
        check(DlssTune.showsClarity(0) && !DlssTune.showsClarity(1) && !DlssTune.showsClarity(2) && DlssTune.showsClarity(7), "clarity only with GSR 2 (out of range reads as GSR 2)");
        check(DlssTune.showsSharp(0) && DlssTune.showsSharp(1) && !DlssTune.showsSharp(2), "sharpness with GSR 2 and FSR 1");
        check(DlssTune.sharpTitle(0).equals("Temporal sharpness") && DlssTune.sharpTitle(1).equals("FSR sharpness") && DlssTune.sharpTitle(3).equals("Sharpness"), "the sharpness row's name by mode");
        // The stored Upscaler choice (ndsr_choice2: 0 Nearest, 1 Bilinear, 2 FSR 1, 3 Native, 4 SGSR 1 the default) drives the present alone: SGSR 1, FSR 1 and unknown -> FSR 1,
        // Bilinear and Native -> bilinear, Nearest -> nearest
        String[][] present = {{"DM_VK_FSR=0", "DM_VK_PRESENT_NEAREST=1"}, {"DM_VK_FSR=0", "DM_VK_PRESENT_NEAREST=0"}, {"DM_VK_FSR=1", "DM_VK_PRESENT_NEAREST=0"},
                              {"DM_VK_FSR=0", "DM_VK_PRESENT_NEAREST=0"}, {"DM_VK_FSR=1", "DM_VK_PRESENT_NEAREST=0"}};
        for (int c = 0; c < 5; c++) {
            java.util.List<String> l = DlssTune.lines(0, 2, 3, c, 0.25f);
            check(l.get(4).equals(present[c][0]) && l.get(6).equals(present[c][1]), "stored choice " + c + ": " + l);
        }
        check(DlssTune.presentOf(4) == DlssTune.PRESENT_FSR && DlssTune.presentOf(2) == DlssTune.PRESENT_FSR && DlssTune.presentOf(1) == DlssTune.PRESENT_BILINEAR
                && DlssTune.presentOf(3) == DlssTune.PRESENT_BILINEAR && DlssTune.presentOf(0) == DlssTune.PRESENT_NEAREST, "presentOf");
        for (int c : new int[] {5, 9, -1}) check(DlssTune.presentOf(c) == DlssTune.PRESENT_FSR && DlssTune.lines(0, 2, 3, c, 0.25f).equals(DlssTune.lines(0, 2, 3, 4, 0.25f)), "unknown stored choice " + c + ": as the default, FSR 1");
        check(DlssTune.lines(0, 2, 3, DlssTune.UPSCALER_DEFAULT, 0.25f).equals(java.util.List.of("DM_VK_DLSS=3", "DM_VK_GSR2_CLARITY=2", "DM_VK_DLSS_SHARP=15", "DM_VK_FSR3_SHARP=0.50", "DM_VK_FSR=1", "DM_VK_FSR_SHARP=0.25", "DM_VK_PRESENT_NEAREST=0")),
              "unset (the default SGSR 1): GSR 2 c2 / 15, present FSR 1: " + DlssTune.lines(0, 2, 3, 4, 0.25f));
        check(DlssTune.lines(1, 2, 3, 1, 0.25f).equals(java.util.List.of("DM_VK_DLSS=2", "DM_VK_GSR2_CLARITY=2", "DM_VK_DLSS_SHARP=15", "DM_VK_FSR3_SHARP=0.50", "DM_VK_FSR=0", "DM_VK_FSR_SHARP=0.25", "DM_VK_PRESENT_NEAREST=0")), "FSR 1, present bilinear");
        check(DlssTune.lines(2, 0, 0, 0, -1f).equals(java.util.List.of("DM_VK_DLSS=1", "DM_VK_GSR2_CLARITY=0", "DM_VK_DLSS_SHARP=0", "DM_VK_FSR3_SHARP=0.00", "DM_VK_FSR=0", "DM_VK_FSR_SHARP=-1.0", "DM_VK_PRESENT_NEAREST=1")), "bilinear, present nearest");
        check(DlssTune.lines(9, 9, 9, 9, 0.25f).equals(DlssTune.lines(0, 2, 3, 4, 0.25f)), "out of range: the defaults");
        for (int c = -1; c < 7; c++) for (String l : DlssTune.lines(0, 2, 3, c, 0.25f)) check(!l.startsWith("DM_VK_NDSR"), "no NDSR line");
        // Screen scaling (screen_scale) unset (null) or out of range: SGSR 1 at the present for a stored or default SGSR 1 (4, and unknown choices), as if picked; the other
        // stored choices keep exactly their old lines (no DM_VK_PRESENT_SCALE), and the live control then clears the key
        for (int c = -1; c < 7; c++) for (Integer s : new Integer[] {null, -1, 6, 99}) {
            java.util.List<String> l = DlssTune.lines(0, 2, 3, c, 0.25f, s), ctl = DlssTune.ctlLines(0, 2, 3, c, 0.25f, s);
            if (c >= 0 && c <= 3) {
                check(l.equals(DlssTune.lines(0, 2, 3, c, 0.25f)), "screen unset " + s + ", stored choice " + c + ": as before: " + l);
                check(ctl.subList(0, ctl.size() - 1).equals(l) && ctl.get(ctl.size() - 1).equals("DM_VK_PRESENT_SCALE="), "live control, unset: clears the key: " + ctl);
            } else {
                check(l.equals(java.util.List.of("DM_VK_DLSS=3", "DM_VK_GSR2_CLARITY=2", "DM_VK_DLSS_SHARP=15", "DM_VK_FSR3_SHARP=0.50", "DM_VK_FSR=0", "DM_VK_FSR_SHARP=0.25", "DM_VK_PRESENT_NEAREST=0", "DM_VK_PRESENT_SCALE=sgsr1"))
                      && l.equals(DlssTune.lines(0, 2, 3, c, 0.25f, DlssTune.SCREEN_SGSR1)) && ctl.equals(l), "screen unset " + s + ", stored choice " + c + " (SGSR 1 or unknown): SGSR 1: " + l);
            }
        }
        check(DlssTune.screenOf(0) == DlssTune.SCREEN_NEAREST && DlssTune.screenOf(1) == DlssTune.SCREEN_BILINEAR && DlssTune.screenOf(3) == DlssTune.SCREEN_BILINEAR
                && DlssTune.screenOf(2) == DlssTune.SCREEN_FSR1 && DlssTune.screenOf(4) == DlssTune.SCREEN_SGSR1 && DlssTune.screenOf(9) == DlssTune.SCREEN_SGSR1 && DlssTune.screenOf(-1) == DlssTune.SCREEN_SGSR1
                && DlssTune.screenOf(DlssTune.UPSCALER_DEFAULT) == DlssTune.SCREEN_SGSR1, "unset: the row's default from the stored Upscaler choice (SGSR 1 the default)");
        for (int c = 0; c < 4; c++) {   // Nearest, Bilinear, FSR 1, Native: the shown default's lines are the present's old lines; picking it adds only the key
            java.util.List<String> a = DlssTune.lines(0, 2, 3, c, 0.25f), b = DlssTune.lines(0, 2, 3, c, 0.25f, DlssTune.screenOf(c));
            check(b.subList(0, a.size()).equals(a) && b.size() == a.size() + 1, "stored choice " + c + " picked as Screen scaling: " + b);
        }
        check(DlssTune.lines(0, 2, 3, 2, -1f, null).equals(java.util.List.of("DM_VK_DLSS=3", "DM_VK_GSR2_CLARITY=2", "DM_VK_DLSS_SHARP=15", "DM_VK_FSR3_SHARP=0.50", "DM_VK_FSR=1", "DM_VK_FSR_SHARP=-1.0", "DM_VK_PRESENT_NEAREST=0")),
              "a stored FSR 1 keeps FSR 1 at its sharpness, no new key");
        check(DlssTune.screen(null, 4) == DlssTune.SCREEN_SGSR1 && DlssTune.screen(null, 2) == DlssTune.SCREEN_FSR1 && DlssTune.screen(2, 4) == DlssTune.SCREEN_BICUBIC && DlssTune.screen(7, 0) == DlssTune.SCREEN_NEAREST, "screen: stored, else the counterpart");
        check(DlssTune.SCREEN_NAMES.length == 6 && DlssTune.SCREEN_KEYS.length == 6 && DlssTune.SCREEN_NAMES[DlssTune.SCREEN_DEVICE].equals("Device (power saving)")
                && DlssTune.SCREEN_NAMES[DlssTune.SCREEN_BICUBIC].equals("Bicubic") && DlssTune.SCREEN_NAMES[DlssTune.SCREEN_SGSR1].equals("SGSR 1"), "screen names, in order");
        String[][] screen = {{"DM_VK_FSR=0", "DM_VK_PRESENT_NEAREST=1", "nearest"}, {"DM_VK_FSR=0", "DM_VK_PRESENT_NEAREST=0", "bilinear"}, {"DM_VK_FSR=0", "DM_VK_PRESENT_NEAREST=0", "bicubic"},
                             {"DM_VK_FSR=1", "DM_VK_PRESENT_NEAREST=0", "fsr1"}, {"DM_VK_FSR=0", "DM_VK_PRESENT_NEAREST=0", "sgsr1"}, {"DM_VK_FSR=0", "DM_VK_PRESENT_NEAREST=0", "device"}};
        for (int s = 0; s < 6; s++) for (int c : new int[] {0, 1, 4}) {   // set: the stored Upscaler choice no longer matters
            java.util.List<String> l = DlssTune.lines(3, 2, 3, c, 0.5f, s);
            check(l.equals(java.util.List.of("DM_VK_DLSS=4", "DM_VK_GSR2_CLARITY=2", "DM_VK_DLSS_SHARP=15", "DM_VK_FSR3_SHARP=0.50", screen[s][0], "DM_VK_FSR_SHARP=0.5", screen[s][1], "DM_VK_PRESENT_SCALE=" + screen[s][2]))
                  && DlssTune.ctlLines(3, 2, 3, c, 0.5f, s).equals(l), "screen " + s + ", stored choice " + c + ": " + l);
        }
        check(DlssTune.showsScreenSharp(DlssTune.SCREEN_FSR1) && !DlssTune.showsScreenSharp(DlssTune.SCREEN_SGSR1) && !DlssTune.showsScreenSharp(DlssTune.SCREEN_BICUBIC)
                && !DlssTune.showsScreenSharp(DlssTune.SCREEN_DEVICE), "Screen sharpness only under FSR 1");
        // The panel's presets: Normal is the panel as it was (420 dp, at most 55 % of the width), each larger one wider, taller rows and larger text
        check(PanelLook.widthPx(1, 3f, 2400) == 1260, "normal: 420 dp: " + PanelLook.widthPx(1, 3f, 2400));
        check(PanelLook.widthPx(1, 3f, 1600) == 880, "normal: 55 % of a narrow screen: " + PanelLook.widthPx(1, 3f, 1600));
        check(PanelLook.widthPx(0, 3f, 2400) < PanelLook.widthPx(1, 3f, 2400) && PanelLook.widthPx(1, 3f, 2400) < PanelLook.widthPx(2, 3f, 2400), "widths grow");
        check(PanelLook.widthPx(2, 3f, 1000) <= 700, "large: at most 70 % of the width");
        check(PanelLook.rowPx(0, 3f) < PanelLook.rowPx(1, 3f) && PanelLook.rowPx(1, 3f) < PanelLook.rowPx(2, 3f), "rows grow");
        check(PanelLook.textScale(1) == 1f && PanelLook.textScale(0) < 1f && PanelLook.textScale(2) > 1f, "text scale");
        check(PanelLook.of(-1) == 1 && PanelLook.of(7) == 1 && PanelLook.of(2) == 2, "a stored value out of range reads as Normal");
        check(PanelLook.widthPx(9, 3f, 2400) == PanelLook.widthPx(1, 3f, 2400), "an unknown size is Normal");

        // The picture size slider: 50..100 % in steps of 5
        check(PictureFit.steps() == 10, "ten steps");
        check(PictureFit.sizeOfStep(0) == 50 && PictureFit.sizeOfStep(10) == 100 && PictureFit.sizeOfStep(7) == 85, "step to size");
        check(PictureFit.sizeOfStep(-3) == 50 && PictureFit.sizeOfStep(99) == 100, "steps clamped");
        for (int k = 0; k <= PictureFit.steps(); k++) check(PictureFit.stepOfSize(PictureFit.sizeOfStep(k)) == k, "round trip " + k);
        check(PictureFit.size(0) == 100 && PictureFit.size(130) == 100 && PictureFit.size(20) == 50 && PictureFit.size(73) == 73, "size as the host reads it");

        // The rectangle: fit, stretch, a share of either, placed in the free space
        float[] r = PictureFit.rect(2400, 1080, 0.5f, 0.5f, false, 100);
        check(near(r[0], 0.1f) && near(r[1], 0) && near(r[2], 0.8f) && near(r[3], 1), "fit centred on 20:9");
        r = PictureFit.rect(2400, 1080, 0.5f, 0.5f, false, 80);
        check(near(r[2], 0.64f) && near(r[3], 0.8f) && near(r[0], 0.18f) && near(r[1], 0.1f), "80 % centred, bars around");
        r = PictureFit.rect(2400, 1080, 0.5f, 0f, false, 80);
        check(near(r[1], 0) && near(r[0], 0.18f), "80 % at the top");
        r = PictureFit.rect(1200, 900, 0.5f, 0.5f, true, 100);
        check(near(r[0], 0) && near(r[1], 0) && near(r[2], 1) && near(r[3], 1), "stretch fills");
        r = PictureFit.rect(1200, 900, 0.5f, 0.5f, true, 50);
        check(near(r[0], 0.25f) && near(r[1], 0.25f) && near(r[2], 0.5f) && near(r[3], 0.5f), "stretch at 50 %");
        r = PictureFit.rect(1200, 900, 3f, -1f, false, 100);
        check(near(r[0], 0) && near(r[1], 0), "the place clamped: " + r[0] + " " + r[1]);

        // QuickMenu (quickmenu.json): parsing, validation, game filter, ctlLine, mergeGameEnv
        check(QuickMenu.parse(null).isEmpty() && QuickMenu.parse("").isEmpty() && QuickMenu.parse("{bad").isEmpty(), "quickmenu missing/malformed -> empty");
        String qmJson = "{\"items\":["
                + "{\"name\":\"Copy\",\"env\":\"DM_NVN_SUBMIT_COPY\",\"values\":[\"0\",\"1\",\"2\"],\"labels\":[\"Off\",\"A\",\"A+B\"],\"games\":[\"040074A01BF12000\"]},"
                + "{\"name\":\"Fog\",\"env\":\"DM_OOT_DYNAMIC_FOG\",\"values\":[0,1],\"mode\":\"restart\"},"
                + "{\"name\":\"BadKey\",\"env\":\"DM_BAD=1\",\"values\":[\"0\",\"1\"]},"
                + "{\"name\":\"BadCtrl\",\"env\":\"DM_OK\",\"values\":[\"0\",\"1\\n2\"]},"
                + "{\"name\":\"OneVal\",\"env\":\"DM_OK\",\"values\":[\"0\"]}"
                + "]}";
        java.util.List<QuickMenu.Item> qmAll = QuickMenu.parse(qmJson);
        check(qmAll.size() == 2, "quickmenu valid count: " + qmAll.size());
        java.util.List<QuickMenu.Item> qmDkb = QuickMenu.forGame(qmAll, "040074a01bf12000");
        java.util.List<QuickMenu.Item> qmOot = QuickMenu.forGame(qmAll, "0400486024DEC000");
        check(qmDkb.size() == 2 && qmOot.size() == 1, "quickmenu game filter");
        check(qmDkb.get(0).isLive() && !qmDkb.get(0).persist && qmDkb.get(0).labels[2].equals("A+B"), "quickmenu item 0");
        check(qmDkb.get(1).isRestart() && qmDkb.get(1).persist && qmDkb.get(1).isToggle(), "quickmenu restart implies persist + toggle");
        check(QuickMenu.ctlLine(qmDkb.get(0), 2).equals("env DM_NVN_SUBMIT_COPY=2"), "quickmenu ctlLine");
        check(QuickMenu.currentIndex(qmDkb.get(0), "FOO=1\nDM_NVN_SUBMIT_COPY=2\n") == 2, "quickmenu currentIndex");
        check(QuickMenu.mergeGameEnv("FOO=1\nDM_NVN_SUBMIT_COPY=1\nBAR=2", "DM_NVN_SUBMIT_COPY", "2").equals("FOO=1\nBAR=2\nDM_NVN_SUBMIT_COPY=2"), "quickmenu merge update");
        check(QuickMenu.mergeGameEnv("FOO=1\nDM_NVN_SUBMIT_COPY=2", "DM_NVN_SUBMIT_COPY", "").equals("FOO=1"), "quickmenu merge clear");
        // App-wide master audio volume steps (AppVolume): 0..100 % in 5 % steps
        check(AppVolume.MIN == 0 && AppVolume.MAX == 100 && AppVolume.STEP == 5 && AppVolume.DEFAULT == 100 && AppVolume.STEPS == 20, "app volume constants");
        check(AppVolume.clamp(-5) == 0 && AppVolume.clamp(55) == 55 && AppVolume.clamp(120) == 100, "app volume clamp");
        check(AppVolume.names().length == 21 && AppVolume.names()[0].equals("Muted") && AppVolume.names()[20].equals("100 %"), "app volume names");
        check(AppVolume.label(0).equals("Muted") && AppVolume.label(50).equals("50 %") && AppVolume.label(100).equals("100 %"), "app volume labels");
        check(near(AppVolume.gain(-1), 0f) && near(AppVolume.gain(55), 0.55f) && near(AppVolume.gain(140), 1f), "app volume gain");
        check(AppVolume.pctOfStep(-1) == 0 && AppVolume.pctOfStep(11) == 55 && AppVolume.pctOfStep(99) == 100, "app volume step to pct");
        for (int s = 0; s <= AppVolume.STEPS; s++) check(AppVolume.stepOf(AppVolume.pctOfStep(s)) == s, "app volume round trip " + s);
        check(AppVolume.envLine(100) == null && AppVolume.envLine(120) == null && "DM_AUDIO_VOLUME=0".equals(AppVolume.envLine(0))
                && "DM_AUDIO_VOLUME=55".equals(AppVolume.envLine(-0 + 55)), "app volume env lines");
        System.out.println("ok");
    }
}
