package dev.nxnative.android;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.view.View;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/** Preview locally. Only the public profile name and title ID go in the browser URL. */
final class CompatibilityReport {
    private CompatibilityReport() {}

    static void show(Activity a, Game game, String id, View source) {
        Profile profile = Profile.of(id);
        if (profile == null || !source.isEnabled()) return;
        source.setEnabled(false);
        Background.LOOK.execute(() -> {
            File dir = a.getExternalFilesDir(null);
            File check = dir == null ? null : new File(dir, "readiness-" + id + ".txt");
            String gpu = "";
            try {
                if (check != null && check.isFile() && check.length() < 1024 * 1024)
                    gpu = Readiness.compatibilityGpu(new String(Files.readAllBytes(check.toPath()), StandardCharsets.UTF_8));
            } catch (IOException | SecurityException ignored) { /* A report is useful before the first successful check too. */ }
            String facts = gpu.isEmpty() ? "?" : gpu;
            File log = LogProvider.newest(a, id);
            a.runOnUiThread(() -> {
                // The user may have closed the warning or switched editions while the log was loading.
                source.setEnabled(true);
                if (a.isFinishing() || a.isDestroyed() || !source.isAttachedToWindow()) return;
                preview(a, game, profile, facts, log);
            });
        });
    }

    private static void preview(Activity a, Game game, Profile p, String gpu, File log) {
        String title = p.name + " (" + p.titleId + ")";
        String instructions = Tx.s(R.string.compat_instructions) + "\n\n"
                + (log == null ? Tx.s(R.string.home_no_log_of_this_game) : Tx.s(R.string.home_this_game_s_newest_log) + " · " + log.getName());
        AlertDialog d = new PadFocus.Builder(a).setTitle(R.string.compat_report)
                .setMessage(instructions)
                .setNegativeButton(R.string.common_close, null)
                .setNeutralButton(log == null ? null : Tx.s(R.string.common_share_log), null)
                .setPositiveButton(R.string.compat_copy_open, null).show();
        if (log != null) d.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener(v -> LogProvider.share(a, log, null));
        java.util.function.Consumer<String> update = version -> {
            if (!d.isShowing()) return;
            String text = Tx.s(R.string.compat_template, title, version, BuildConfig.VERSION_NAME,
                    Build.MANUFACTURER + " " + Build.MODEL, Build.VERSION.RELEASE, gpu);
            d.setMessage(instructions + "\n\n" + text);
            d.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> copyAndOpen(a, title, text));
        };
        update.accept("?");
        GameMeta.load(a, game, m -> {
            if (m.version != null && !m.version.isEmpty()) update.accept(m.version);
        });
    }

    private static void copyAndOpen(Activity a, String title, String text) {
        ClipboardManager clipboard = a.getSystemService(ClipboardManager.class);
        if (clipboard != null) clipboard.setPrimaryClip(ClipData.newPlainText(Tx.s(R.string.compat_report), text));
        Uri issue = new Uri.Builder().scheme("https").authority(UpdateCheck.FORGEJO_HOST)
                .appendEncodedPath(UpdateCheck.REPO).appendPath("issues").appendPath("new")
                .appendQueryParameter("title", Tx.s(R.string.compat_report) + " · " + title).build();
        try { a.startActivity(new Intent(Intent.ACTION_VIEW, issue)); }
        catch (ActivityNotFoundException e) {
            Toast.makeText(a, Tx.s(R.string.err_no_app_can_open, issue.toString()), Toast.LENGTH_LONG).show();
        }
    }
}
