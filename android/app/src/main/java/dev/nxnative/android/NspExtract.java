package dev.nxnative.android;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.net.Uri;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;
import java.util.function.Consumer;

/**
 * Switch files (.nsp, .xci) into a dump folder on the phone, as Eden takes them. The user imports their own keys once (Settings › Import keys: prod.keys, and
 * title.keys if they have one), which are copied into the app's private files (filesDir/keys) after a check that they are key files; their contents are never
 * logged, shown or written anywhere else. Add game › Switch files then takes the base game's file with its update and DLC files (one game), and libnx_extract.so
 * (dm/tools/nx_extract_android: nx_extract with LibHac, NativeAOT) writes them once into &lt;shared storage&gt;/BananaNative[-test]/games/&lt;title ID&gt;/ in
 * pack_dump.py's layout (NspPlan); Add game goes on with that folder as with a picked dump folder (Prepare, Play).
 * <p>
 * It runs in the launcher's process (the library, with the OpenSSL it needs, loads here only: never in :game or :pack) on a thread of its own, with a dialog and the
 * screen kept on. A folder whose extraction did not finish keeps its marker (.extracting) and is written again the next time; a part that is there without one is kept.
 */
final class NspExtract {
    private static final String TAG = "nxnative";
    private static final String MARKER = ".extracting";
    private static final Handler UI = new Handler(Looper.getMainLooper());
    private static Boolean loaded;
    private static volatile boolean busy;
    static boolean busy() { return busy; }   // ExtractService ends when this is false

    private NspExtract() {}

    /** nx_extract_android's JNI entry (Entry.cs): args = nx_extract's arguments joined by '\n', its output appended to log; returns its exit code */
    private static native int run0(String args, String log);

    /** null when the library is in this APK and loaded, else why not (a sentence) */
    static synchronized String load() {
        if (loaded == null) {
            try {
                System.loadLibrary("crypto");   // OpenSSL first: .NET's crypto dlopens "libssl.so", which is then this one (by its SONAME), not the system's
                System.loadLibrary("ssl");
                System.loadLibrary("nx_extract");
                loaded = true;
            } catch (UnsatisfiedLinkError e) {
                Log.w(TAG, "nx_extract: " + e.getMessage());
                loaded = false;
            }
        }
        return loaded ? null : "This build cannot read .nsp or .xci files (it has no libnx_extract.so). Use a dump folder or a .nup file instead.";
    }

    // ---- Keys ----

    static File keysDir(Context c) { return new File(c.getFilesDir(), "keys"); }

    static boolean haveKeys(Context c) { return new File(keysDir(c), "prod.keys").isFile(); }

    static boolean haveTitleKeys(Context c) { return new File(keysDir(c), "title.keys").isFile(); }

    /** Settings › Import keys' row: what is imported */
    static String keysState(Context c) {
        boolean have = haveKeys(c), title = haveTitleKeys(c);
        return have ? (title ? "prod.keys and title.keys imported" : "prod.keys imported") : title ? "title.keys imported, prod.keys missing" : "For .nsp and .xci files: your prod.keys";
    }

    /** Settings › Import keys: Import (or Replace) prod.keys / title.keys (the system picker, request codes of the activity), Remove imported keys */
    static void keysDialog(Activity a, int pickProd, int pickTitle) {
        boolean have = haveKeys(a), title = haveTitleKeys(a);
        List<String> items = new ArrayList<>(List.of(have ? "Replace prod.keys (imported)" : "Import prod.keys", title ? "Replace title.keys (imported)" : "Import title.keys (optional)"));
        if (have || title) items.add("Remove imported keys");
        // the app keeps its copy in its private storage (filesDir/keys), used only to read the user's .nsp and .xci files
        new AlertDialog.Builder(a).setTitle("Keys for Switch files")
                .setItems(items.toArray(new String[0]), (d, w) -> {
                    if (w == 0) pick(a, pickProd, "Pick your prod.keys");
                    else if (w == 1) pick(a, pickTitle, "Pick your title.keys");
                    else Ui.confirmDanger(a, "Remove imported keys?", "The app's copy of your keys goes. Your own key files stay where they are; games already added keep working.",
                            "Remove", () -> {
                                Job.deleteTree(keysDir(a));
                                Log.i(TAG, "keys: removed");
                            });
                })
                .setNegativeButton("Close", null).show();
    }

    static void pick(Activity a, int request, String hint) {
        android.widget.Toast.makeText(a, hint, android.widget.Toast.LENGTH_LONG).show();
        a.startActivityForResult(new android.content.Intent(android.content.Intent.ACTION_OPEN_DOCUMENT).addCategory(android.content.Intent.CATEGORY_OPENABLE).setType("*/*"), request);
    }

    /** A picked key file: checked (NspPlan.checkKeys) and copied into filesDir/keys; null when done, else why not. Its contents are never logged or shown */
    static String importKeys(Context c, Uri uri, boolean title) {
        byte[] b;
        try (InputStream in = c.getContentResolver().openInputStream(uri)) {
            if (in == null) return "That file cannot be opened.";
            b = readAtMost(in, 1 << 20);
        } catch (IOException | SecurityException e) {
            return "That file cannot be read (" + e.getClass().getSimpleName() + ").";
        }
        if (b == null) return "That file is too big to be a key file.";
        try {
            String why = NspPlan.checkKeys(new String(b, StandardCharsets.UTF_8), title);
            if (why != null) return why;
            File dir = keysDir(c), dst = new File(dir, title ? "title.keys" : "prod.keys"), tmp = new File(dir, dst.getName() + ".tmp");
            if (!dir.isDirectory() && !dir.mkdirs()) return "The app cannot write its private storage.";
            Files.write(tmp.toPath(), b);
            Files.move(tmp.toPath(), dst.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
            Log.i(TAG, "keys: " + dst.getName() + " imported");
            return null;
        } catch (IOException e) {
            return "The keys could not be saved (" + e.getClass().getSimpleName() + ").";
        } finally {
            Arrays.fill(b, (byte) 0);
        }
    }

    private static byte[] readAtMost(InputStream in, int max) throws IOException {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        byte[] buf = new byte[8192];
        int n;
        while ((n = in.read(buf)) > 0) {
            o.write(buf, 0, n);
            if (o.size() > max) return null;
        }
        return o.toByteArray();
    }

    // ---- Extraction ----

    /** Where the games' dump folders go: BananaNative/games (play and release apps) or BananaNative-test/games (test apps), on the phone's shared storage */
    static File gamesDir() { return new File(Environment.getExternalStorageDirectory(), (BuildConfig.NX_PLAY ? "BananaNative" : "BananaNative-test") + "/games"); }

    /**
     * Add game › Switch files: the picked files (paths) of one game are read, extracted into its folder under gamesDir() and handed to then (on the main thread,
     * the game's folder) once all of it is there; a problem is one message
     */
    static void add(Activity a, List<File> files, Consumer<File> then) {
        String why = load();
        if (why != null) { msg(a, "Cannot read Switch files", why); return; }
        if (!haveKeys(a)) { msg(a, "Import your keys first", "Reading .nsp and .xci files needs your console's prod.keys: Settings › Import keys."); return; }
        for (File f : files) {
            String n = f.getName().toLowerCase(Locale.ROOT);
            if (n.endsWith(".nsz") || n.endsWith(".xcz")) { msg(a, "Compressed file", f.getName() + " is compressed (NSZ). Decompress it to .nsp / .xci first."); return; }
            if (!n.endsWith(".nsp") && !n.endsWith(".xci")) { msg(a, "Not a Switch file", f.getName() + " is not an .nsp or .xci file."); return; }
            if (!f.canRead()) { msg(a, "Cannot read the file", f + " cannot be read. Check that All files access is on."); return; }
        }
        if (busy) { msg(a, "Busy", "Other Switch files are being extracted. Wait until they are done."); return; }
        busy = true;
        ExtractService.start(a);   // ours: the extraction goes on when another app is in front
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        TextView st = Ui.body(a, "Reading " + (files.size() == 1 ? files.get(0).getName() : files.size() + " files") + "…");
        box.addView(st);
        ProgressBar bar = Ui.progress(a);
        bar.setMax(1000);
        Ui.add(box, bar, 12);
        TextView hint = Ui.small(a, "This takes a few minutes for a large game. You can switch to another app meanwhile.");
        Ui.add(box, hint, 10);
        AlertDialog d = Ui.sheet(a, "Adding Switch files", box).setCancelable(false).show();
        a.getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        File keys = new File(keysDir(a), "prod.keys"), log = new File(a.getCacheDir(), "nsp-extract.log");
        new Thread(() -> {
            String err = null;
            File game = null;
            try {
                game = extract(files, keys, log, (text, part) -> UI.post(() -> { st.setText(text); bar.setProgress((int) (part * 1000)); }));
            } catch (Failure e) {
                err = e.getMessage();
            } catch (RuntimeException | LinkageError e) {
                Log.e(TAG, "nsp extract", e);
                err = String.valueOf(e);
            } finally {
                busy = false;
            }
            File g = game;
            String fail = err;
            UI.post(() -> {
                a.getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                if (d.isShowing()) d.dismiss();
                if (a.isFinishing() || a.isDestroyed()) { later(a, g, fail); return; }   // ours: the app was closed meanwhile: Home goes on when it opens again (takeLater)
                if (fail != null) msg(a, "Switch files not added", fail);
                else then.accept(g);
            });
        }, "nx-nsp-extract").start();
    }

    /** Ours: an extraction that ended while Home was closed or not in front: its game folder (or why it failed) waits for Home's next onResume (takeLater) */
    static void later(Context c, File game, String fail) {
        android.content.SharedPreferences.Editor e = c.getApplicationContext().getSharedPreferences("nx_import", Context.MODE_PRIVATE).edit().clear();
        if (fail != null) e.putString("error", fail);
        else if (game != null) e.putString("game", game.getPath());
        e.apply();
    }

    /** Ours: {game folder or null, error or null} of an extraction that ended while Home was away; cleared once read */
    static String[] takeLater(Context c) {
        android.content.SharedPreferences p = c.getApplicationContext().getSharedPreferences("nx_import", Context.MODE_PRIVATE);
        String[] out = {p.getString("game", null), p.getString("error", null)};
        if (out[0] != null || out[1] != null) p.edit().clear().apply();
        return out;
    }

    private static final class Failure extends Exception { Failure(String m) { super(m); } }

    private interface Progress { void at(String text, double part); }

    /** The work, off the main thread: --contents, the plan, then each step that is not there yet; the game's folder */
    private static File extract(List<File> files, File keys, File log, Progress p) throws Failure {
        if (log.exists() && !log.delete()) Log.w(TAG, "could not clear " + log);
        List<String> args = new ArrayList<>(List.of(keys.getPath(), "--contents"));
        for (File f : files) args.add(f.getPath());
        int rc = run(args, log);
        String out = read(log);
        NspPlan plan = NspPlan.of(files, out);
        if (rc != 0) throw new Failure("The files could not be read (nx_extract " + rc + ")" + red(out));
        if (plan.error != null) throw new Failure(plan.error);
        String id = NspPlan.hex(plan.app);
        String why = Profile.missing(id, "This game");
        // Ours: a game this APK does not run is imported too; its page offers Download game support (GamePacks). A dump of the wrong program still stops here
        if (why != null && !Profile.otherPrograms(id).isEmpty()) throw new Failure(why);
        if (why != null) Log.w(TAG, "nsp: " + id + " is not in this app version; imported anyway, its page offers Download game support");
        // A profile without the base game (version 0) needs its update. Ours: imported anyway (user test 2026-11-17); Prepare's version check (DumpLayout) then names the
        // supported update and offers Try anyway, so the player decides there
        Profile prof = Profile.of(id);
        if (plan.update == null && prof != null && !prof.buildMap().isEmpty() && !prof.buildMap().containsKey(0L))
            Log.w(TAG, "nsp: only the base game of " + prof.name + ", without its update; imported anyway, Prepare offers Try anyway. " + prof.supported());
        // Ours (2026-11-18): an update this APK has no build of stops here, before hours of extracting (Tears of the Kingdom: update 1.1.0 picked, the profile is 1.4.3)
        if (plan.update != null && prof != null && !prof.buildMap().isEmpty() && !prof.buildMap().containsKey(plan.version))
            throw new Failure(prof.name + " runs in this app with " + prof.supportedShort() + " only. You picked update " + plan.version
                    + ". Pick the base game together with " + prof.supportedShort() + ", nothing was extracted.");
        for (String n : plan.notes) Log.i(TAG, "nsp: " + n);
        File game = new File(gamesDir(), id), marker = new File(game, MARKER);
        boolean redo = marker.exists();   // a run that did not finish: its parts are written again
        List<NspPlan.Step> todo = new ArrayList<>();
        long need = 0;
        for (NspPlan.Step s : plan.steps(game)) {
            if (s.out.isDirectory() && !redo) { Log.i(TAG, "nsp: " + s.what + " is there already: " + s.out); continue; }
            todo.add(s);
            for (File f : s.inputs) need += f.length();
        }
        if (todo.isEmpty()) return game;
        if (!game.isDirectory() && !game.mkdirs()) throw new Failure("Cannot make " + game + ". Check that All files access is on.");
        long free0 = game.getUsableSpace();
        if (free0 < need + (512L << 20)) throw new Failure(String.format(Locale.getDefault(), "Not enough free space: the game needs about %.1f GB, the phone has %.1f GB free.", need / 1e9, free0 / 1e9));
        try {
            Files.write(marker.toPath(), new byte[0]);
        } catch (IOException e) {
            throw new Failure("Cannot write in " + game + " (" + e.getMessage() + ").");
        }
        for (int i = 0; i < todo.size(); i++) {
            NspPlan.Step s = todo.get(i);
            Job.deleteTree(s.out);
            String head = (todo.size() > 1 ? "Step " + (i + 1) + " of " + todo.size() + ": " : "") + "extracting " + s.what;
            Log.i(TAG, "nsp: " + head + " → " + s.out);
            final long total = need;
            Thread watch = new Thread(() -> {   // the progress: the space the extraction has taken on the volume, of the packages' size (an estimate)
                while (true) {
                    long done = Math.max(0, free0 - game.getUsableSpace());
                    p.at(String.format(Locale.getDefault(), "%s\n%.1f of about %.1f GB", head, done / 1e9, total / 1e9), Math.min(0.99, total > 0 ? (double) done / total : 0));
                    try { Thread.sleep(1000); } catch (InterruptedException e) { return; }
                }
            }, "nx-nsp-progress");
            watch.start();
            List<String> a = new ArrayList<>(List.of(keys.getPath()));
            a.addAll(s.args);
            try {
                rc = run(a, log);
            } finally {
                watch.interrupt();
            }
            if (rc != 0) {   // nothing half-written stays behind: its space is freed again
                Job.deleteTree(s.out); if (!marker.delete()) Log.w(TAG, "could not delete " + marker);
                String[] left = game.list(); if (left != null && left.length == 0 && !game.delete()) Log.w(TAG, "could not delete " + game);
                throw new Failure(Character.toUpperCase(s.what.charAt(0)) + s.what.substring(1) + " could not be extracted (nx_extract " + rc + "); the partly extracted files were deleted." + red(read(log)));
            }
        }
        if (!marker.delete()) Log.w(TAG, "could not delete " + marker);
        p.at("Done", 1);
        return game;
    }

    private static int run(List<String> args, File log) throws Failure {
        for (String s : args) if (s.indexOf('\n') >= 0) throw new Failure("A file name has a line break in it: rename it first.");
        return run0(String.join("\n", args), log.getPath());
    }

    private static String read(File log) {
        try {
            return new String(Files.readAllBytes(log.toPath()), StandardCharsets.UTF_8);
        } catch (IOException e) {
            return "";
        }
    }

    /** ": " and the last [RED] line of nx_extract's output (it names missing keys, never their values), or nothing */
    private static String red(String out) {
        String r = null;
        for (String l : out.split("\n")) if (l.startsWith("[RED] ")) r = l.substring(6).trim();
        return r == null ? "." : ": " + r;
    }

    private static void msg(Activity a, String title, String m) { new AlertDialog.Builder(a).setTitle(title).setMessage(m).setPositiveButton("OK", null).show(); }
}
