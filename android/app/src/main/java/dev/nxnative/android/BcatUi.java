package dev.nxnative.android;

import android.app.AlertDialog;
import android.content.ContentResolver;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.BufferedInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.HashSet;
import java.util.Set;

final class BcatUi {
    private static final int PICK_FILE = 44, PICK_DIR = 45;
    private static final Set<String> busy = new HashSet<>();
    private static Game pending;

    private BcatUi() {}

    static boolean busy(String titleId) { return busy.contains(titleId); }

    private static boolean ready(MainActivity a, Game g) {
        if (busy(g.titleId)) {
            a.error(Tx.s(R.string.bcat_busy, g.name));
            return false;
        }
        if (SaveUi.gameRunning(a, g)) {
            a.error(Tx.s(R.string.bcat_stop, g.name));
            return false;
        }
        return true;
    }

    static void pick(MainActivity a, Game g) {
        if (!ready(a, g)) return;
        String extension = BcatImport.giftExtension(g.titleId);
        String folder = Tx.s(R.string.bcat_folder);
        if (BcatImport.acceptsEventGallery(g.titleId)) folder = Tx.s(R.string.bcat_event_folder, extension);
        else if (extension != null) folder = Tx.s(R.string.bcat_gift_folder, extension);
        new AlertDialog.Builder(a).setTitle(Tx.s(R.string.bcat_import))
                .setItems(new String[] {extension == null ? Tx.s(R.string.bcat_zip) : Tx.s(R.string.bcat_gift_file, extension),
                        folder}, (dialog, choice) -> {
                    pending = g;
                    if (choice == 0) {
                        a.startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT)
                                .addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), PICK_FILE);
                    } else {
                        a.startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), PICK_DIR);
                    }
                }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    static boolean documentResult(MainActivity a, int request, Uri doc) {
        if (request != PICK_FILE && request != PICK_DIR) return false;
        Game g = pending;
        pending = null;
        if (g == null || !ready(a, g)) return true;
        busy.add(g.titleId);
        AlertDialog wait = new AlertDialog.Builder(a).setMessage(Tx.s(R.string.bcat_importing)).setCancelable(false).show();
        new Thread(() -> {
            String error = null;
            int count = 0;
            File target = AppStorage.bcat(a, g.titleId);
            try (SaveStore.Lock lock = SaveStore.tryLock(target)) {
                if (lock == null) throw new IOException("The game's delivery cache is in use. Stop the game and retry.");
                ContentResolver cr = a.getContentResolver();
                count = BcatImport.install(target, g.titleId, (read, to) -> {
                    if (request == PICK_DIR) {
                        copyTree(cr, doc, DocumentsContract.getTreeDocumentId(doc), read, to, to, 0);
                    } else {
                        InputStream stream = cr.openInputStream(doc);
                        if (stream == null) throw new IOException("Cannot open the selected file.");
                        try (BufferedInputStream in = new BufferedInputStream(stream)) {
                            String extension = BcatImport.giftExtension(g.titleId);
                            String name = extension == null ? "" : displayName(cr, doc);
                            in.mark(4);
                            byte[] prefix = Streams.readUpTo(in, 4);
                            in.reset();
                            boolean zip = prefix.length == 4 && prefix[0] == 'P' && prefix[1] == 'K'
                                    && (prefix[2] == 3 && prefix[3] == 4 || prefix[2] == 5 && prefix[3] == 6);
                            if (!zip && extension != null && !name.isEmpty() && BcatImport.giftFile(name, extension))
                                read.file(to, new File(to, BcatImport.component(name)), in);
                            else
                                read.zip(to, in);
                        }
                    }
                });
            } catch (IOException | RuntimeException e) {
                error = e.getMessage() == null ? e.getClass().getSimpleName() : e.getMessage();
            }
            String message = error;
            int imported = count;
            a.runOnUiThread(() -> {
                busy.remove(g.titleId);
                wait.dismiss();
                if (a.isFinishing() || a.isDestroyed()) return;
                if (message != null) a.error(Tx.s(R.string.bcat_failed, message));
                else new AlertDialog.Builder(a).setTitle(Tx.s(R.string.bcat_imported))
                        .setMessage(a.getResources().getQuantityString(R.plurals.bcat_import_count, imported, imported))
                        .setPositiveButton("OK", null).show();
            });
        }, "nx-bcat-import").start();
        return true;
    }

    private static String displayName(ContentResolver cr, Uri doc) {
        try (Cursor c = cr.query(doc, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst() && !c.isNull(0)) return c.getString(0);
            return "";
        }
    }

    private static void copyTree(ContentResolver cr, Uri tree, String doc, BcatImport read,
                                 File root, File to, int depth) throws IOException {
        String[] cols = {DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE};
        try (Cursor c = cr.query(DocumentsContract.buildChildDocumentsUriUsingTree(tree, doc), cols, null, null, null)) {
            if (c == null) throw new IOException("Cannot list the BCAT folder.");
            while (c.moveToNext()) {
                if (depth >= BcatImport.MAX_DEPTH) throw new IOException("The BCAT folder has too many nested folders.");
                String child = c.getString(0);
                File dest = new File(to, BcatImport.component(c.getString(1)));
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(2))) {
                    read.directory(root, dest);
                    copyTree(cr, tree, child, read, root, dest, depth + 1);
                } else {
                    try (InputStream in = cr.openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree, child))) {
                        read.file(root, dest, in);
                    }
                }
            }
        }
    }
}
