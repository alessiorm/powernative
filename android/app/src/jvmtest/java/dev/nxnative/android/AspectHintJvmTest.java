package dev.nxnative.android;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.List;

/** AspectHint on profiles given as lines "title ID, variants, aspect rows, variant modules" (tab-separated, the profile columns build.gradle makes from game.tsv): prints one line
 *  "id|window|pack state|kind|label" per window shape and state, which the Python test checks; also checks Screen shape's own shape. Prints "done" at the end */
public final class AspectHintJvmTest {
    static void check(boolean c, String what) { if (!c) { System.err.println("FAIL: " + what); System.exit(1); } }

    // name, width, height, landscape locked (the phone's Landscape rotation setting turns a portrait window)
    static final Object[][] WINDOWS = {
        {"4:3", 1280, 960, true}, {"3:2", 1200, 800, true}, {"4:3 a little off", 1280, 934, true}, {"16:9", 1920, 1080, true}, {"20:9", 2400, 1080, true}, {"21:9", 2520, 1080, true},
        {"1:1", 1000, 1000, true}, {"portrait locked", 1080, 2400, true}, {"portrait free", 1080, 2400, false}, {"unknown", 0, 0, true},
    };

    public static void main(String[] a) throws IOException {
        String[] cols = new String[33];
        for (String line : Files.readAllLines(Paths.get(a[0]), StandardCharsets.UTF_8)) {
            String[] f = line.split("\t", -1);
            java.util.Arrays.fill(cols, "");
            cols[0] = f[0]; cols[1] = f[0]; cols[2] = "0"; cols[3] = "x"; cols[4] = "1 main=aa"; cols[25] = f[1]; cols[28] = f[2]; cols[32] = f[3];
            List<Profile> ps = Profile.parse(String.join("\t", cols));
            check(ps.size() == 1, "profile " + f[0]);
            Profile p = ps.get(0);
            check(p.variantModules("43").equals(f[3].isEmpty() ? java.util.Collections.emptyList() : java.util.Collections.singletonList("main")), "variantModules 43 for " + f[0]);
            check(p.variantModules("other").isEmpty(), "variantModules other for " + f[0]);
            check(p.cameraFollows("4:3") == !f[2].isEmpty(), "cameraFollows 4:3 for " + f[0]);
            check(p.cameraFollows("3:2") == "screen".equals(f[2]), "cameraFollows 3:2 matches screen-only for " + f[0]);
            for (VariantState.State st : VariantState.State.values()) {
                List<String> env = VariantState.env(st, "43", "screen", p.cameraFollows("screen"));
                check(!env.contains("DM_VK_PICTURE_ASPECT=screen"), "VariantState.env never emits screen picture aspect");
                if (st != VariantState.State.READY) check(env.isEmpty(), "VariantState.env empty for non-ready screen on " + f[0]);
            }
            for (Object[] w : WINDOWS) for (VariantState.State s : VariantState.State.values()) {
                final VariantState.State state = s;
                AspectHint.Result r = AspectHint.of(p, (Integer) w[1], (Integer) w[2], (Boolean) w[3], v -> state);
                System.out.println(f[0] + "|" + w[0] + "|" + s + "|" + r.kind + "|" + r.label);
            }
            // Screen shape passes what the hint says it gives
            check(AspectHint.screenShape(p, 1920, 1080, true) == null, "16:9 passes nothing");
            check("3:2".equals(AspectHint.screenShape(p, 1200, 800, true)), "3:2 window gives 3:2");
            check(AspectHint.tallOnly(p) == (AspectHint.screenShape(p, 2400, 1080, true) == null), "a 20:9 window keeps 16:9 exactly for a tall-only game");
            String[] wide = AspectHint.wideShape(p, 2400, 1080, true);
            check(wide == null ? p.wideVariant() == null || p.aspectVariant(ScreenShape.CHOICE) == null : wide[0].equals(p.wideVariant()) && "20:9".equals(wide[1]), "a 20:9 window: the wide variant at 20:9 when the game has one");
            check(AspectHint.wideShape(p, 1920, 1080, true) == null && AspectHint.wideShape(p, 1280, 960, true) == null, "no wide variant for 16:9 or taller");
        }
        check(ScreenShape.near(1280, 960, true, "4:3") && ScreenShape.near(960, 1280, true, "4:3"), "4:3 window, turned by the lock");
        check(!ScreenShape.near(960, 1280, false, "4:3"), "a portrait window is not 4:3 without the lock");
        check(!ScreenShape.near(1200, 800, true, "4:3") && !ScreenShape.near(1920, 1080, true, "4:3"), "3:2 and 16:9 are not 4:3");
        check(!ScreenShape.near(1280, 960, true, "screen") && !ScreenShape.near(0, 0, true, "4:3") && !ScreenShape.near(1280, 960, true, null), "not a w:h, no window");
        check(Profile.wideLabel("21:9"), "21:9 labels a wide variant");
        check(!Profile.wideLabel("4:3") && !Profile.wideLabel("16:9") && !Profile.wideLabel("screen") && !Profile.wideLabel(null), "4:3, 16:9, screen: not wide labels");
        System.out.println("done");
    }
}
