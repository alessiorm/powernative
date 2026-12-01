package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;

/** VariantState (whether a pack holds a game's native variant) and the env a start gives; prints "ok" */
public final class VariantStateJvmTest {
    static void check(boolean c, String what) { if (!c) { System.err.println("FAIL: " + what); System.exit(1); } }
    static void eq(Object got, Object want, String what) { check(want.equals(got), what + ": " + got + " (wanted " + want + ")"); }

    static void put(File dir, String name, String text) throws IOException {
        File f = new File(dir, name);
        f.getParentFile().mkdirs();
        Files.write(f.toPath(), text.getBytes("UTF-8"));
    }

    static String[] cols(String variants, String aspects, String mods) {   // one profile line as build.gradle writes it, the columns this test reads set
        String[] c = new String[33];
        Arrays.fill(c, "");
        c[0] = "0400000000000000"; c[1] = "Test"; c[2] = "0"; c[3] = "x"; c[4] = "1 main=aa"; c[25] = variants; c[28] = aspects; c[32] = mods;
        return c;
    }

    static Profile profile(String variants, String aspects, String mods) { return Profile.parse(String.join("	", cols(variants, aspects, mods))).get(0); }

    public static void main(String[] a) throws IOException {
        if (a.length >= 3 && "of".equals(a[0])) {
            System.out.println(VariantState.of(new File(a[1]), a[2], Arrays.asList(a).subList(3, a.length)));
            return;
        }
        File pack = Files.createTempDirectory("variantstate").toFile();
        List<String> main = Collections.singletonList("main"), two = Arrays.asList("main", "subsdk0");
        String h = "0123abcd target=android";

        eq(VariantState.of(pack, "43", main), VariantState.State.MISSING, "a pack with no variant folder (made before the variant)");
        eq(VariantState.of(pack, "43", Collections.emptyList()), VariantState.State.MISSING, "no module list is not ready (an empty list is never vacuously true)");
        eq(VariantState.of(pack, "43", null), VariantState.State.MISSING, "no module list at all");

        put(pack, "43/main.patched.bin", "code");
        eq(VariantState.of(pack, "43", main), VariantState.State.MISSING, "a module without its key: its rewrite did not finish, never loaded");
        put(pack, "43/main.android.key", h + " variant=43\n");
        eq(VariantState.of(pack, "43", main), VariantState.State.READY, "module and key");
        put(pack, "43/main.android.key", "ffff target=android variant=43\n");
        eq(VariantState.of(pack, "43", main), VariantState.State.READY, "a key of an older rewriter is not compared: an un-updated pack still plays its variant");
        check(new File(pack, "43/main.patched.bin").delete(), "setup");
        eq(VariantState.of(pack, "43", main), VariantState.State.MISSING, "a variant key without its module");
        put(pack, "43/main.android.key", h + "\n");
        put(pack, "43/main.patched.bin", "code");
        eq(VariantState.of(pack, "43", main), VariantState.State.MISSING, "a key that is not a variant key");
        put(pack, "43/main.android.key", h + " variant=169\n");
        eq(VariantState.of(pack, "43", main), VariantState.State.MISSING, "another variant's key");

        // a build with no cuts of the variant: the key only
        put(pack, "43/main.android.key", h + " variant=43 none\n");
        eq(VariantState.of(pack, "43", main), VariantState.State.MISSING, "none key with a module beside it: a state the rewrite never leaves");
        check(new File(pack, "43/main.patched.bin").delete(), "setup");
        eq(VariantState.of(pack, "43", main), VariantState.State.NONE, "none key, no module: the game build has no such variant");

        // several modules: real and none mix; all none; one without a key
        put(pack, "43/main.android.key", h + " variant=43\n");
        put(pack, "43/main.patched.bin", "code");
        put(pack, "43/subsdk0.android.key", h + " variant=43 none\n");
        eq(VariantState.of(pack, "43", two), VariantState.State.READY, "one real module, one none: the host loads the pack's own for the none one");
        check(new File(pack, "43/subsdk0.android.key").delete(), "setup");
        eq(VariantState.of(pack, "43", two), VariantState.State.MISSING, "the second module has no key");
        put(pack, "43/main.android.key", h + " variant=43 none\n");
        check(new File(pack, "43/main.patched.bin").delete(), "setup");
        put(pack, "43/subsdk0.android.key", h + " variant=43 none\n");
        eq(VariantState.of(pack, "43", two), VariantState.State.NONE, "all none");

        // PackCheck: a module's variant key is current only with the rewriter's key under it, and the module (real) or no module (none)
        List<String> ok = Arrays.asList("0123abcd target=android", "eeee target=android");
        check(VariantState.current(h + " variant=43", "43", ok, true), "real key with its module");
        check(!VariantState.current(h + " variant=43", "43", ok, false), "real key without its module");
        check(VariantState.current("eeee target=android variant=43", "43", ok, true), "an equivalent rewriter's key");
        check(!VariantState.current("ffff target=android variant=43", "43", ok, true), "a stale hash");
        check(VariantState.current(h + " variant=43 none", "43", ok, false), "none key, no module");
        check(!VariantState.current(h + " variant=43 none", "43", ok, true), "none key with a stray module is out of date");
        check(!VariantState.current("ffff target=android variant=43 none", "43", ok, false), "none key with a stale hash");
        check(!VariantState.current(h, "43", ok, true), "a key that is not a variant key");
        check(!VariantState.current(h + " variant=169", "43", ok, true), "another variant's key");

        // what a start passes
        List<String> v = Arrays.asList("DM_PATCH_VARIANT=43", "DM_VK_PICTURE_ASPECT=4:3");
        eq(VariantState.env(VariantState.State.READY, "43", "4:3", true), v, "ready: both");
        eq(VariantState.env(VariantState.State.READY, "43", "4:3", false), v, "ready, host without a camera follow: both");
        eq(VariantState.env(VariantState.State.MISSING, "43", "4:3", true), Collections.singletonList("DM_VK_PICTURE_ASPECT=4:3"), "missing, the host's camera follows the shape: the picture shape alone (Screen shape at 4:3)");
        eq(VariantState.env(VariantState.State.NONE, "43", "4:3", true), Collections.singletonList("DM_VK_PICTURE_ASPECT=4:3"), "none: the same");
        eq(VariantState.env(VariantState.State.MISSING, "43", "4:3", false), Collections.emptyList(), "missing, no camera aspects (Fire Emblem): nothing, 16:9 as shipped");
        eq(VariantState.env(VariantState.State.MISSING, "43", "screen", true), Collections.emptyList(), "never the literal 'screen' as a picture aspect");
        eq(VariantState.env(VariantState.State.READY, "43", "13:6", true), Arrays.asList("DM_PATCH_VARIANT=43", "DM_VK_PICTURE_ASPECT=13:6"), "Screen shape on a variant that follows the shape: its shape");

        // the profile's columns (build.gradle): the variant's modules (column 32, variantModsOf) and the shapes the host's camera follows (column 28, aspect rows)
        eq(profile("43=4:3", "screen", "43=main").variantModules("43"), main, "Pokopia: variant 43 rewrites main");
        check(profile("43=4:3", "screen", "43=main").variantModules("other").isEmpty(), "no such variant: no modules");
        check(profile("43=4:3", "screen", "43=main").cameraFollows("4:3") && profile("43=4:3", "screen", "43=main").cameraFollows("3:2"), "an aspect screen row follows any shape");
        eq(profile("43=4:3,43=screen", "", "43=main subsdk0").variantModules("43"), two, "modules by spaces");
        check(!profile("43=4:3,43=screen", "", "43=main").cameraFollows("4:3"), "no aspect rows (Fire Emblem): nothing follows without the variant");
        check(profile("", "21:9,4:3", "").cameraFollows("4:3") && !profile("", "21:9,4:3", "").cameraFollows("3:2"), "fixed aspect rows: those shapes only");
        check(!profile("43=4:3", "screen", "43=main").cameraFollows(null), "no shape");
        String[] old = cols("43=4:3", "screen", "43=main");
        check(Profile.parse(String.join("	", Arrays.copyOf(old, 32))).get(0).variantModules("43").isEmpty(), "an APK profile from before the column: no modules (MISSING, never READY)");
        System.out.println("ok");
    }
}
