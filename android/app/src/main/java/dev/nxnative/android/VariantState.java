package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

/**
 * Whether a pack holds a game's native variant (a game.tsv {@code variant} row: Pokopia's and Fire Emblem Fortune's Weave's native 4:3), read from the pack's own files,
 * so the start (GameActivity.settingsEnv), the settings row (GameSettings) and the code check (PackCheck) agree. Pure Java: no Android classes (VariantStateJvmTest).
 *
 * <p>A variant's modules are in {@code <pack>/<variant>/}: {@code <module>.android.key} and, for a module the variant changes, {@code <module>.patched.bin}
 * (pack_android.py rewrite_variants). The key ends in {@code " variant=<name>"} for a module the variant changed, or {@code " variant=<name> none"} when the module's build
 * has no cuts of the variant (a game update the mod was not made for): no module is written for it, the host loads the pack's own. A module's key is written last by the
 * rewrite, so a module without its key is one whose rewrite did not finish (or was stopped part way): never loaded here.
 *
 * <p>The module list is the APK's own profile's (Profile.variantModules), never the pack's game.tsv: a pack from before the variant has none, and a code-only update
 * leaves the old one. The key's hash is not compared: a pack not yet brought up to date by Prepare still plays its older variant modules until that runs (PackCheck says it is out of date).
 */
final class VariantState {
    private VariantState() {}

    enum State {
        /** every module has its key, a module for each key that is not "none", and at least one module is real: the host may load the variant */
        READY,
        /** every module's key says "none": the game build has no such variant, so the game runs as it is, with no variant to ask for */
        NONE,
        /** anything else (no variant folder, a module without its key or without its code, a key of another variant, an empty module list): not usable now */
        MISSING
    }

    /** The key's ending for a module the variant did not change */
    static String noneSuffix(String variant) { return " variant=" + variant + " none"; }

    /** The key's ending for a module the variant changed */
    static String suffix(String variant) { return " variant=" + variant; }

    static State of(File packDir, String variant, List<String> modules) {
        if (packDir == null || modules == null || modules.isEmpty() || variant == null || variant.isEmpty()) return State.MISSING;
        File dir = new File(packDir, variant);
        int real = 0, none = 0;
        for (String m : modules) {
            String key = read(new File(dir, m + ".android.key"));
            if (key == null) return State.MISSING;
            boolean bin = new File(dir, m + ".patched.bin").exists();
            if (key.endsWith(noneSuffix(variant))) {
                if (bin) return State.MISSING;   // a state the rewrite never leaves (it removes the module first, writes the key last): not trusted
                none++;
            } else if (key.endsWith(suffix(variant))) {
                if (!new File(dir, m + ".patched.bin").isFile()) return State.MISSING;
                real++;
            } else return State.MISSING;
        }
        return real > 0 ? State.READY : none == modules.size() ? State.NONE : State.MISSING;
    }

    /** True when a module's variant key {@code key} (trimmed text of {@code <variant>/<module>.android.key}) is the rewriter's for this module ({@code ok}: the keys it accepts, PackCheck): a
     *  key of a module the variant changed needs its module ({@code binExists}); a "none" key needs there to be none (a module beside it is a state the rewrite never leaves: State.MISSING, so out of date) */
    static boolean current(String key, String variant, java.util.Collection<String> ok, boolean binExists) {
        String none = noneSuffix(variant), real = suffix(variant);
        if (key.endsWith(none)) return !binExists && ok.contains(key.substring(0, key.length() - none.length()));
        return key.endsWith(real) && binExists && ok.contains(key.substring(0, key.length() - real.length()));
    }

    /** The env a native-variant aspect choice gives at start: the variant and its picture shape when the pack has the variant; when not, the picture shape alone if the host's
     *  own camera follows that shape (game.tsv aspect rows: cameraFollows), else nothing. {@code picture} is a w:h shape, never "screen" */
    static List<String> env(State s, String variant, String picture, boolean cameraFollows) {
        List<String> out = new ArrayList<>();
        boolean shape = picture != null && picture.matches("[0-9]+:[0-9]+");
        if (s == State.READY) {
            out.add("DM_PATCH_VARIANT=" + variant);
            if (shape) out.add("DM_VK_PICTURE_ASPECT=" + picture);
        } else if (shape && cameraFollows) out.add("DM_VK_PICTURE_ASPECT=" + picture);
        return out;
    }

    private static String read(File f) {
        if (!f.isFile() || f.length() > 4096) return null;
        try { return new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8).trim(); }
        catch (IOException e) { return null; }
    }
}
