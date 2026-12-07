package dev.nxnative.android;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.ProgressDialog;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Games this APK was not built with, added later (ours, the test app: user request 2026-11-17, "Pro Spiel auf Abruf"). A game pack is what the APK would carry for one
 * more game, built from this very app commit by the build repo's game-pack workflow: its host pair (lib/libnxhost_&lt;id&gt;.so, lib/libnxlaunch_&lt;id&gt;.so), its
 * NX_PROFILES row (profile.tsv) and its profile folder (repo/dm/games/&lt;id&gt;/), in filesDir/gamepacks/&lt;NX_COMMIT&gt;/&lt;id&gt;/. Profile, Native, PackCheck
 * and PackEngine read it beside the APK's own. A pack of another app commit is never used (the host's interfaces are the app's), so an app update fetches it again.
 * The release asset is &lt;id&gt;-&lt;NX_COMMIT&gt;.zip of the build repo's release "gamepacks"; when there is none, the app starts the workflow (BuildConfig.NX_PACK_TOKEN:
 * a fine-grained token of that repo alone, Contents read, Actions read and write) and waits for it.
 */
final class GamePacks {
    private static final String TAG = "nx-gamepack", REPO = "alessiorm/bananative-pvr-build", API = "https://api.github.com/repos/" + REPO;
    static final int WAIT_MIN = 45;   // the workflow builds one game's host (~10 minutes with its queue)

    private GamePacks() {}

    /** filesDir/gamepacks/<this app's commit>, null outside the app (JVM tests) or in a build without a commit */
    static File root() {
        if (NxApp.app == null || BuildConfig.NX_COMMIT.equals("unknown")) return null;
        return new File(new File(NxApp.app.getFilesDir(), "gamepacks"), BuildConfig.NX_COMMIT);
    }

    static File dir(String titleId) { File r = root(); return r == null ? null : new File(r, titleId); }

    /** The pack of titleId is there whole (profile.tsv is written last) */
    static boolean has(String titleId) { File d = dir(titleId); return d != null && new File(d, "profile.tsv").isFile(); }

    /** The NX_PROFILES rows of every pack of this app commit (empty without any) */
    static String rows() {
        File r = root(); File[] ds = r == null ? null : r.listFiles();
        StringBuilder sb = new StringBuilder();
        if (ds != null) for (File d : ds) {
            File p = new File(d, "profile.tsv");
            try { if (p.isFile()) sb.append('\n').append(new String(Files.readAllBytes(p.toPath()), StandardCharsets.UTF_8).trim()); } catch (IOException e) { Log.w(TAG, "read " + p, e); }
        }
        return sb.toString();
    }

    /** A pack's library, null when titleId has no pack (then the APK's own is loaded) */
    static File lib(String titleId, String name) { if (!has(titleId)) return null; File f = new File(dir(titleId), "lib/lib" + name + "_" + titleId + ".so"); return f.isFile() ? f : null; }

    /** The packs' profile folders (dm/games/<id>/...) copied into an unpacked tools tree (PackEngine's repo) */
    static void overlay(File repo) throws IOException {
        File r = root(); File[] ds = r == null ? null : r.listFiles();
        if (ds != null) for (File d : ds) if (has(d.getName())) copyTree(new File(d, "repo"), repo);
    }

    /** The packs' dm/games/<id>/{patches.py,game.tsv} for PackCheck's tools map */
    static void tools(Map<String, byte[]> out) {
        File r = root(); File[] ds = r == null ? null : r.listFiles();
        if (ds != null) for (File d : ds) if (has(d.getName())) for (String n : new String[] {"patches.py", "game.tsv"}) {
            File f = new File(d, "repo/dm/games/" + d.getName() + "/" + n);
            try { if (f.isFile()) out.put("dm/games/" + d.getName() + "/" + n, Files.readAllBytes(f.toPath())); } catch (IOException e) { Log.w(TAG, "read " + f, e); }
        }
    }

    private static void copyTree(File from, File to) throws IOException {
        File[] fs = from.listFiles(); if (fs == null) return;
        for (File f : fs) {
            File t = new File(to, f.getName());
            if (f.isDirectory()) { if (!t.isDirectory() && !t.mkdirs()) throw new IOException("mkdir " + t); copyTree(f, t); }
            else Files.copy(f.toPath(), t.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
        }
    }

    /** The launcher's offer for a game this APK does not run: download (and if need be build) its pack, then done.run() on the UI thread */
    static void offer(Activity a, String titleId, String name, Runnable done) {
        if (BuildConfig.NX_PACK_TOKEN.isEmpty() || root() == null) {
            new AlertDialog.Builder(a).setMessage(Profile.notIncluded(titleId, name) + "\n\nThis build cannot download game support (no download key in it).").setPositiveButton(android.R.string.ok, null).show();
            return;
        }
        new AlertDialog.Builder(a).setTitle(name == null || name.isEmpty() ? titleId : name)
                .setMessage("This app version does not include this game yet. Download its support (about 5 MB)? If it has not been built for this app version, the build takes about 10 minutes; you can keep the app open meanwhile.")
                .setPositiveButton("Download", (d, w) -> fetch(a, titleId, done)).setNegativeButton(android.R.string.cancel, null).show();
    }

    private static void fetch(Activity a, String titleId, Runnable done) {
        ProgressDialog pd = new ProgressDialog(a);   // shortcut: the platform's old dialog, enough for the test app; a card on Home if this stays
        pd.setMessage("Looking for the game's support…"); pd.setCancelable(false); pd.show();
        new Thread(() -> {
            String err = null;
            try { get(titleId, m -> a.runOnUiThread(() -> pd.setMessage(m))); } catch (Exception e) { err = e.getMessage() != null ? e.getMessage() : e.toString(); Log.w(TAG, "pack " + titleId, e); }
            String fe = err;
            a.runOnUiThread(() -> {
                pd.dismiss();
                if (fe != null) new AlertDialog.Builder(a).setMessage("The game's support could not be downloaded: " + fe).setPositiveButton(android.R.string.ok, null).show();
                else { Profile.reload(); done.run(); }
            });
        }, "gamepack").start();
    }

    interface Progress { void say(String m); }

    /** Downloads titleId's pack of this app commit into dir(titleId), starting the workflow first when the release has none yet (network; throws with a sentence) */
    static void get(String titleId, Progress p) throws IOException, InterruptedException {
        String asset = titleId + "-" + BuildConfig.NX_COMMIT + ".zip";
        String url = assetUrl(asset);
        if (url == null) {
            p.say("Building the game's support for this app version (about 10 minutes)…");
            String body = "{\"ref\":\"main\",\"inputs\":{\"game\":\"" + titleId + "\",\"commit\":\"" + BuildConfig.NX_COMMIT + "\"}}";
            HttpURLConnection c = api("/actions/workflows/game-pack.yml/dispatches", "POST", body);
            int code = c.getResponseCode(); c.disconnect();
            if (code != 204) throw new IOException("the build could not be started (HTTP " + code + ")");
            long end = System.currentTimeMillis() + WAIT_MIN * 60_000L;
            while (url == null) {
                if (System.currentTimeMillis() > end) throw new IOException("the build took longer than " + WAIT_MIN + " minutes; try again later (it may still finish)");
                Thread.sleep(30_000);
                url = assetUrl(asset);
                String why = url == null ? note(titleId + "-" + BuildConfig.NX_COMMIT + ".txt") : null;   // the workflow's sentence when it cannot build it (no profile, a failed build)
                if (why != null) throw new IOException(why.trim());
            }
        }
        p.say("Downloading the game's support…");
        File d = dir(titleId), tmp = new File(d.getParentFile(), titleId + ".part");
        DriverZip.deleteTree(tmp); DriverZip.deleteTree(d);
        if (!tmp.mkdirs()) throw new IOException("cannot make " + tmp);
        HttpURLConnection c = api(url.substring(API.length()), "GET", null);
        c.setRequestProperty("Accept", "application/octet-stream");
        c.setInstanceFollowRedirects(false);   // the object storage's signed link takes no Authorization header
        int code = c.getResponseCode();
        if (code / 100 == 3) { String loc = c.getHeaderField("Location"); c.disconnect(); c = (HttpURLConnection) new URL(loc).openConnection(); code = c.getResponseCode(); }
        if (code != 200) { c.disconnect(); throw new IOException("download answered HTTP " + code); }
        try (InputStream in = c.getInputStream()) { unzip(in, tmp); } finally { c.disconnect(); }
        File row = new File(tmp, "profile.tsv");
        String r = row.isFile() ? new String(Files.readAllBytes(row.toPath()), StandardCharsets.UTF_8) : "";
        if (!r.startsWith(titleId + "\t") || lib2(tmp, "nxhost", titleId) || lib2(tmp, "nxlaunch", titleId)) throw new IOException("the download is not this game's support");
        if (!tmp.renameTo(d)) throw new IOException("cannot rename " + tmp);
        Log.i(TAG, "pack " + titleId + " of " + BuildConfig.NX_COMMIT + " installed");
    }

    private static boolean lib2(File d, String n, String id) { return !new File(d, "lib/lib" + n + "_" + id + ".so").isFile(); }

    /** A small text asset's contents, null when there is none */
    private static String note(String asset) throws IOException {
        String url = assetUrl(asset); if (url == null) return null;
        HttpURLConnection c = api(url.substring(API.length()), "GET", null);
        c.setRequestProperty("Accept", "application/octet-stream"); c.setInstanceFollowRedirects(false);
        int code = c.getResponseCode();
        if (code / 100 == 3) { String loc = c.getHeaderField("Location"); c.disconnect(); c = (HttpURLConnection) new URL(loc).openConnection(); code = c.getResponseCode(); }
        if (code != 200) { c.disconnect(); return null; }
        try (InputStream in = c.getInputStream()) { return new String(Streams.readAll(in), StandardCharsets.UTF_8); } finally { c.disconnect(); }
    }

    /** The API link of the release asset, null when the release "gamepacks" has no such asset (or no release yet) */
    private static String assetUrl(String asset) throws IOException {
        HttpURLConnection c = api("/releases/tags/gamepacks", "GET", null);
        int code = c.getResponseCode();
        if (code == 404) { c.disconnect(); return null; }
        if (code != 200) { c.disconnect(); throw new IOException("the release list answered HTTP " + code); }
        String text;
        try (InputStream in = c.getInputStream()) { text = new String(Streams.readAll(in), StandardCharsets.UTF_8); } finally { c.disconnect(); }
        Object assets = ((Map<?, ?>) Json.parse(text)).get("assets");
        if (assets instanceof List) for (Object o : (List<?>) assets) if (o instanceof Map && asset.equals(Json.str((Map<?, ?>) o, "name"))) return Json.str((Map<?, ?>) o, "url");
        return null;
    }

    private static HttpURLConnection api(String path, String method, String body) throws IOException {
        HttpURLConnection c = (HttpURLConnection) new URL(API + path).openConnection();
        c.setRequestMethod(method);
        c.setRequestProperty("Authorization", "Bearer " + BuildConfig.NX_PACK_TOKEN);
        c.setRequestProperty("Accept", "application/vnd.github+json");
        c.setRequestProperty("User-Agent", "BananaNative-gamepack");
        c.setConnectTimeout(15000); c.setReadTimeout(60000);
        if (body != null) { c.setDoOutput(true); try (OutputStream o = c.getOutputStream()) { o.write(body.getBytes(StandardCharsets.UTF_8)); } }
        return c;
    }

    /** A zip into dir, refusing entries outside it */
    private static void unzip(InputStream in, File dir) throws IOException {
        String base = dir.getCanonicalPath() + File.separator;
        try (ZipInputStream z = new ZipInputStream(in)) {
            ZipEntry e; byte[] buf = new byte[1 << 16];
            while ((e = z.getNextEntry()) != null) {
                File f = new File(dir, e.getName());
                if (!f.getCanonicalPath().startsWith(base)) throw new IOException("bad entry " + e.getName());
                if (e.isDirectory()) { f.mkdirs(); continue; }
                File pf = f.getParentFile(); if (pf != null && !pf.isDirectory() && !pf.mkdirs()) throw new IOException("mkdir " + pf);
                try (OutputStream o = new FileOutputStream(f)) { int n; while ((n = z.read(buf)) > 0) o.write(buf, 0, n); }
            }
        }
    }
}
