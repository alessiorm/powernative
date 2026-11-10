package dev.nxnative.android;

import android.content.Context;

import java.io.File;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/**
 * Resolution steps made from a game's own files: &lt;app files&gt;/res_overlay/&lt;title ID&gt;/&lt;percent&gt;/ each hold a RomFS overlay (DM_ROMFS_OVERLAY) whose files scale the
 * game's render sizes to that percent (Ocarina of Time: Pack/Bootup.Nin_Ounce_NVN2.pack.zs with its DynamicResolutionParam levels scaled, after HookLink's hl_resolution.py).
 * 100 % is the game's own files (no overlay). A game with no such folders has no steps; the in-game panel then says so. Applies at the next start (the game reads them at boot)
 */
final class ResSteps {
    private ResSteps() {}

    static File dir(Context c, String titleId) { return new File(new File(c.getExternalFilesDir(null), "res_overlay"), titleId); }

    /** The steps, highest first, 100 included; empty when the game has no overlay folders */
    static List<Integer> of(Context c, String titleId) {
        List<Integer> out = new ArrayList<>();
        File[] fs = dir(c, titleId).listFiles();
        if (fs != null) for (File f : fs) {
            if (!f.isDirectory()) continue;
            try { int p = Integer.parseInt(f.getName()); if (p > 0 && p < 100) out.add(p); } catch (NumberFormatException ignored) { /* another folder */ }
        }
        if (out.isEmpty()) return out;
        out.add(100);
        Collections.sort(out, Collections.reverseOrder());
        return out;
    }

    static int pick(Context c, String titleId) { return Prefs.of(c).getInt(Prefs.gameKey("res_pct", titleId), 100); }
    static void pick(Context c, String titleId, int pct) { Prefs.of(c).edit().putInt(Prefs.gameKey("res_pct", titleId), pct).commit(); }

    /** DM_ROMFS_OVERLAY for the chosen step, when it is one of the game's steps and not 100 */
    static void env(Context c, String titleId, List<String> env) {
        int p = pick(c, titleId);
        if (p < 100 && of(c, titleId).contains(p)) env.add("DM_ROMFS_OVERLAY=" + new File(dir(c, titleId), Integer.toString(p)).getPath());
    }
}
