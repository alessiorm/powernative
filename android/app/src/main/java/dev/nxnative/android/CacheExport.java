package dev.nxnative.android;

import android.content.Intent;
import android.os.Environment;
import android.system.Os;
import android.util.Log;
import android.widget.Toast;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.List;

/**
 * adb, test app only (android/TESTING.md): am start -n dev.nxnative.android/.MainActivity --es cache_export &lt;title ID&gt; copies the game's pipeline cache
 * (DM_TEMP/vk_pipelines*: .bin .lib .heavy .keys) and every shader library of its pack (shaders/v-&lt;V&gt;/dmsh_vk.lib as dmsh_vk-&lt;V&gt;.lib) to
 * Download/nx-export/&lt;title ID&gt;/ with export.txt (name, size, sha256), for analysis on a computer. Shared storage because the shell cannot read the app's
 * Android/data files (owner-only under FUSE; a chmod there does not hold). Quit the game first: it rewrites the cache while it runs.
 * --es cache_export_path &lt;file&gt;: also that cache file (a DM_VK_PCACHE, e.g. temp/vk_pipelines-ab-alt.bin) and its .lib .heavy .keys beside it; relative to the app's
 * external files directory, or absolute inside it (run-as and adb pull cannot read it there)
 */
final class CacheExport {
    private CacheExport() {}

    static void fromIntent(MainActivity a, Intent i) {
        String id = i.getStringExtra("cache_export");
        if (BuildConfig.NX_PLAY || id == null) return;
        for (Game g : Game.load(a)) {
            if (!g.titleId.equals(id)) continue;
            List<File[]> jobs = new ArrayList<>();   // {source, target}
            File out = new File(Environment.getExternalStorageDirectory(), "Download/nx-export/" + id);
            File[] cache = new File(a.getExternalFilesDir(null), "temp/" + id).listFiles(f -> f.isFile() && f.getName().startsWith("vk_pipelines")
                    && !f.getName().endsWith(".tmp") && !f.getName().endsWith(".busy") && !f.getName().endsWith(".unfinished"));
            if (cache != null) for (File f : cache) jobs.add(new File[]{f, new File(out, f.getName())});
            String extra = i.getStringExtra("cache_export_path");
            if (extra != null) {
                File base = a.getExternalFilesDir(null), p = extra.startsWith("/") ? new File(extra) : new File(base, extra);
                try {   // only the app's own files: the extra names a cache, not any path
                    if (!p.getCanonicalPath().startsWith(base.getCanonicalPath() + "/")) { a.error("cache_export_path outside " + base + ": " + extra); return; }
                } catch (java.io.IOException e) { a.error("cache_export_path: " + e); return; }
                for (String s : new String[]{"", ".lib", ".heavy", ".keys"}) {
                    File f = new File(p.getPath() + s);
                    if (f.isFile()) jobs.add(new File[]{f, new File(out, "pfad-" + f.getName())});   // pfad-: never over a cache of the same name above
                }
            }
            for (String v : Pack.libraryVersions(new File(g.packDir)))
                jobs.add(new File[]{new File(g.packDir, "shaders/v-" + v + "/dmsh_vk.lib"), new File(out, "dmsh_vk-" + v + ".lib")});
            new Thread(() -> run(a, id, out, jobs), "cache_export").start();   // libraries are hundreds of MB
            return;
        }
        a.error(Tx.s(R.string.err_no_game_of_id, id));
    }

    private static void run(MainActivity a, String id, File out, List<File[]> jobs) {
        StringBuilder txt = new StringBuilder("cache_export " + id + " " + new java.util.Date() + "\n");
        String msg;
        try {
            if (!out.isDirectory() && !out.mkdirs()) throw new java.io.IOException("cannot make " + out);
            byte[] buf = new byte[1 << 20];
            for (File[] j : jobs) {
                MessageDigest md = MessageDigest.getInstance("SHA-256");
                long n = 0;
                try (InputStream in = new FileInputStream(j[0]); OutputStream o = new FileOutputStream(j[1])) {
                    for (int k; (k = in.read(buf)) > 0; n += k) { o.write(buf, 0, k); md.update(buf, 0, k); }
                }
                try { Os.chmod(j[1].getPath(), 0666); } catch (Exception ignored) {}   // shared storage is readable anyway
                StringBuilder h = new StringBuilder();
                for (byte b : md.digest()) h.append(String.format("%02x", b));
                txt.append(j[1].getName()).append('\t').append(n).append('\t').append(h).append('\n');
            }
            try (OutputStream o = new FileOutputStream(new File(out, "export.txt"))) { o.write(txt.toString().getBytes("UTF-8")); }
            msg = "cache_export: " + jobs.size() + " files to " + out;
        } catch (Exception e) {
            msg = "cache_export failed: " + e;
        }
        Log.i("cache_export", msg);
        final String m = msg;
        a.runOnUiThread(() -> Toast.makeText(a, m, Toast.LENGTH_LONG).show());
    }
}
