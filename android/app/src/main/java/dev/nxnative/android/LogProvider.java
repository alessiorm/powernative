package dev.nxnative.android;

import android.content.ClipData;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.List;

/** The run logs (<external files>/logs/*.log) and their digests (*.digest.txt, ExitWatch), read-only, for the Share log button: content://<application ID>.logs/<file name> */
public final class LogProvider extends ContentProvider {
    static final String AUTHORITY = BuildConfig.APPLICATION_ID + ".logs";
    /** The suffix of a run log's digest (<log name without .log>.digest.txt) */
    static final String DIGEST = ".digest.txt";

    static File dir(Context c) {
        File d = new File(c.getExternalFilesDir(null), "logs");
        d.mkdirs();
        return d;
    }

    /** The newest run log, or null */
    static File newest(Context c) { return newest(c, null); }

    /** The newest run log of one game (<title ID>-<time>.log), or of any run when titleId is null; null when there is none */
    static File newest(Context c, String titleId) {
        File[] f = dir(c).listFiles((d, n) -> n.endsWith(".log") && (titleId == null || n.startsWith(titleId + "-")));
        if (f == null || f.length == 0) return null;
        return Arrays.stream(f).max(Comparator.comparingLong(File::lastModified)).get();
    }

    static Uri uri(File log) { return Uri.parse("content://" + AUTHORITY + "/" + Uri.encode(log.getName())); }

    static void share(android.app.Activity activity, File log, File digest) {
        Uri uri = LogProvider.uri(log);
        Intent send;
        if (digest == null) send = new Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_STREAM, uri);
        else {
            Uri du = LogProvider.uri(digest);
            send = new Intent(Intent.ACTION_SEND_MULTIPLE).setType("text/plain").putParcelableArrayListExtra(Intent.EXTRA_STREAM, new ArrayList<>(List.of(uri, du)));
        }
        boolean pipelines = log.getName().endsWith("-pipelines.txt");
        send.putExtra(Intent.EXTRA_SUBJECT, pipelines ? log.getName() : "nxnative log " + log.getName());
        ClipData clip = ClipData.newRawUri(log.getName(), uri);
        if (digest != null) clip.addItem(new ClipData.Item(LogProvider.uri(digest)));
        send.setClipData(clip);
        send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        activity.startActivity(Intent.createChooser(send, Tx.s(pipelines ? R.string.home_pipeline_share : R.string.common_share_log)));
    }

    private File file(Uri uri) throws FileNotFoundException {
        String n = uri.getLastPathSegment();
        if (n != null && n.matches("[0-9A-F]{16}-pipelines[.]txt")) {
            File export = new File(getContext().getCacheDir(), n);
            if (export.isFile()) return export;
        }
        if (n == null || n.contains("/") || !(n.endsWith(".log") || n.endsWith(DIGEST))) throw new FileNotFoundException(String.valueOf(uri));
        File f = new File(dir(getContext()), n);
        if (!f.isFile()) throw new FileNotFoundException(f.getPath());
        return f;
    }

    @Override public boolean onCreate() { return true; }

    @Override public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (!"r".equals(mode)) throw new SecurityException("logs are read-only");
        return ParcelFileDescriptor.open(file(uri), ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override public Cursor query(Uri uri, String[] projection, String selection, String[] args, String sort) {
        File f;
        try { f = file(uri); } catch (FileNotFoundException e) { return null; }
        MatrixCursor c = new MatrixCursor(new String[] {OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE});
        c.addRow(new Object[] {f.getName(), f.length()});
        return c;
    }

    @Override public String getType(Uri uri) { return "text/plain"; }
    @Override public Uri insert(Uri uri, ContentValues v) { throw new UnsupportedOperationException(); }
    @Override public int delete(Uri uri, String s, String[] a) { throw new UnsupportedOperationException(); }
    @Override public int update(Uri uri, ContentValues v, String s, String[] a) { throw new UnsupportedOperationException(); }
}
