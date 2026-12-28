package dev.nxnative.android;

import android.app.Application;

/** Runs first in every process of the app (the launcher, :game, :pack, :readiness, :selftest): a .nup picked in place opens there as any .nup (PickedNup); the shader layer's fallback folder is known (ShaderLibs.appFiles) */
public final class NxApp extends Application {
    /** The Application, for Tx (text from resources where no Context is at hand) */
    static Application app;

    /** The :game process's early working folder, for the game's log (GameActivity) */
    static String cwdNote;

    // The PowerVR driver reads powervr.ini from the working folder, its Vulkan hints once per process at the first vkCreateInstance, which may be HWUI's before the
    // host's chdir (nxlaunch.c): so the game's process is in the files folder before any window (bcdec/TREIBER-26.1-RE-2026-12-09.md §0)
    @Override protected void attachBaseContext(android.content.Context base) {
        super.attachBaseContext(base);
        if (!Application.getProcessName().endsWith(":game")) return;
        java.io.File files = base.getExternalFilesDir(null);
        if (files == null) return;
        try {
            System.loadLibrary("nxearly");
            int err = Native.chdirEarly(files.getPath());
            String ini = new java.io.File(files, "powervr.ini").isFile() ? "da" : "fehlt";
            android.util.Log.i("nxlaunch", "[nxlaunch] cwd " + files.getPath() + " early" + (err == 0 ? " (powervr.ini " + ini + ")" : ": errno " + err));
            cwdNote = "cwd <files> early" + (err == 0 ? " (powervr.ini " + ini + ")" : ": errno " + err);   // the shared log never names the folder (launch_log.h)
        } catch (UnsatisfiedLinkError e) {
            cwdNote = "cwd not set early: " + e.getMessage();
        }
    }

    @Override public void onCreate() {
        super.onCreate();
        app = this;
        importPrefs();
        Profile.packs = new Profile.Packs() {
            @Override String rows() { return GamePacks.rows(); }
            @Override boolean has(String titleId) { return GamePacks.has(titleId); }
            @Override void tools(java.util.Map<String, byte[]> out) { GamePacks.tools(out); }
        };
        Words.source = new Words.Source() {   // the pure classes' text (Words) reads the same resources as Tx
            @Override public String string(String key) {
                int id = getResources().getIdentifier(key, "string", getPackageName());
                return id == 0 ? null : getResources().getString(id);
            }
            @Override public String plural(String key, int count) {
                int id = getResources().getIdentifier(key, "plurals", getPackageName());
                return id == 0 ? null : getResources().getQuantityText(id, count).toString();
            }
        };
        PickedNup.install(this);
        // the tiles' icons and details, kept between runs by each file's identity, the phone's language and this build (MetaKeep): a start shows them at once
        GameMeta.keepDir = new java.io.File(getCacheDir(), "game-meta");
        GameMeta.appVersion = BuildConfig.NX_COMMIT;
        ShaderLibs.appFiles = getExternalFilesDir(null);   // where the games' temporary folders are: the shader layer's fallback (ShaderLibs.layerWritable)
        Readiness.minSdk = BuildConfig.NX_MIN_SDK;
        UpdateCheck.android12 = BuildConfig.NX_MIN_SDK < 33;
        applyTheme(this);
    }

    /** The theme the user picked (Prefs.theme): the app's night mode, for every screen of the launcher (minSdk 33: UiModeManager.setApplicationNightMode) */
    static void applyTheme(android.content.Context c) {
        android.app.UiModeManager m = c.getSystemService(android.app.UiModeManager.class);
        if (m == null) return;
        int t = Prefs.theme(c);
        m.setApplicationNightMode(t == 1 ? android.app.UiModeManager.MODE_NIGHT_NO : t == 2 ? android.app.UiModeManager.MODE_NIGHT_YES : android.app.UiModeManager.MODE_NIGHT_AUTO);
    }

    // One-time move from another build of the app: settings files put (over adb) in Android/data/<this app>/files/import/
    // replace this app's shared_prefs before anything reads them; the other app's ID in paths becomes this one's
    private void importPrefs() {
        java.io.File dir = getExternalFilesDir("import");
        java.io.File[] xs = dir == null ? null : dir.listFiles((d, n) -> n.endsWith(".xml"));
        if (xs == null) return;
        java.io.File prefs = new java.io.File(getApplicationInfo().dataDir, "shared_prefs");
        prefs.mkdirs();
        for (java.io.File x : xs) {
            try {
                String t = new String(java.nio.file.Files.readAllBytes(x.toPath()), java.nio.charset.StandardCharsets.UTF_8)
                        .replace("dev.nxnative.android", getPackageName());
                java.nio.file.Files.write(new java.io.File(prefs, x.getName()).toPath(), t.getBytes(java.nio.charset.StandardCharsets.UTF_8));
                x.delete();
            } catch (java.io.IOException e) { android.util.Log.w("nxapp", "import " + x + ": " + e); }
        }
    }
}
