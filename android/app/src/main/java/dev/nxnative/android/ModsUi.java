package dev.nxnative.android;

import android.app.AlertDialog;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.Set;

/**
 * Game settings' Mods row for every game: a sheet that lists the game's mods (a tap turns one on or off or removes it) and imports a .zip as a
 * new one. The folders and the checks are Mods.java's; this class is the picker and the dialogs. Only &lt;files&gt;/mods/&lt;title ID&gt;/ is written, never a dump or a save.
 */
final class ModsUi {
    private ModsUi() {}

    static final int PICK_MOD = 63;
    private static Game pendingFor;

    static File root(Context c, String titleId) { return Mods.root(c.getFilesDir(), titleId); }

    /** Whether the game has a mod imported */
    static boolean used(Context c, String titleId) { return !Mods.list(root(c, titleId)).isEmpty(); }

    /** The row, into Game settings' Game options */
    static void row(MainActivity a, Game g, java.util.function.Consumer<Ui.Setting> add, Runnable again) {
        File root = root(a, g.titleId);
        int on = Mods.on(root, Prefs.modsOff(a, g.titleId)), all = Mods.list(root).size();
        if (all == 0) {
            add.accept(new Ui.Setting(a, "🧩", Tx.s(R.string.game_mods), v -> sheet(a, g, again)).value(Tx.s(R.string.game_mods_none)).chevron(a));
            return;
        }
        add.accept(new Ui.Setting(a, "🧩", Tx.s(R.string.game_mods), v -> sheet(a, g, again))
                .value(Tx.s(R.string.game_mods_on_of, on, all))
                .badge(Tx.s(R.string.game_experimental)).note(Tx.s(R.string.game_mods_note)).chevron(a));
    }

    /** The Mods sheet: one line per mod, then Import */
    static void sheet(MainActivity a, Game g, Runnable again) {
        File root = root(a, g.titleId);
        Set<String> off = Prefs.modsOff(a, g.titleId);
        List<File> mods = Mods.list(root);
        List<String> items = new ArrayList<>();
        for (File f : mods) items.add(f.getName() + "  ·  " + Tx.s(off.contains(f.getName()) ? R.string.game_off : R.string.game_mods_on));
        List<String> shipped = shipped(a, g, mods);
        for (String s : shipped) items.add(s + "  ·  " + Tx.s(R.string.game_off));
        items.add(Tx.s(R.string.game_mods_import));
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_mods_title, g.name)).setItems(items.toArray(new String[0]), (d, w) -> {
            if (w >= mods.size() && w < mods.size() + shipped.size()) { offer(a, g, shipped.get(w - mods.size()), again); return; }
            if (w == mods.size() + shipped.size()) {
                pendingFor = g;
                a.startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), PICK_MOD);
                return;
            }
            File f = mods.get(w);
            boolean isOff = off.contains(f.getName());
            AlertDialog details = new PadFocus.Builder(a).setTitle(f.getName())
                    .setItems(new String[] {Tx.s(isOff ? R.string.game_mods_turn_on : R.string.game_mods_turn_off), Tx.s(R.string.game_mods_remove)}, (x, k) -> {
                        if (k == 0) { Prefs.modOff(a, g.titleId, f.getName(), !isOff); again.run(); return; }
                        new PadFocus.Builder(a).setTitle(Tx.s(R.string.game_mods_remove_q, f.getName())).setMessage(Tx.s(R.string.game_mods_remove_note))
                                .setPositiveButton(Tx.s(R.string.game_mods_remove), (y, z) ->
                                        work(a, R.string.game_mods_remove, () -> {
                                            Mods.remove(root, f.getName());
                                            Prefs.modOff(a, g.titleId, f.getName(), false);
                                            return again;
                                        }))
                                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
                    }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
            new Thread(() -> {
                int count = Mods.countFiles(f);
                a.runOnUiThread(() -> {
                    if (details.isShowing()) details.setTitle(f.getName() + " · " + Tx.s(R.string.game_mods_files, count));
                });
            }, "nx-mod-count").start();
        }).setNegativeButton(Tx.s(R.string.common_close), null).show();
    }

    /**
     * The profile's own code patches (assets/games/&lt;title ID&gt;/code_mods/&lt;name&gt;.pchtxt) that fit the prepared build and are not in the mods folder yet:
     * the sheet lists them as off. Turned on, one is imported like the player's own zip and is an ordinary mod from then on
     */
    private static List<String> shipped(Context c, Game g, List<File> installed) {
        List<String> out = new ArrayList<>();
        if (!"native".equals(BuildConfig.NX_PACK_ENGINE) || g.packDir == null) return out;
        try {
            String[] files = c.getAssets().list("games/" + g.titleId + "/code_mods");
            if (files == null || files.length == 0) return out;
            List<String> builds = Pack.read(new File(g.packDir)).builds;
            for (String file : files) {
                if (!file.endsWith(".pchtxt")) continue;
                String name = file.substring(0, file.length() - 7);
                boolean have = false;
                for (File f : installed) have |= f.getName().equals(name);
                if (!have && Mods.fits(new String(asset(c, g, name), java.nio.charset.StandardCharsets.UTF_8), builds)) out.add(name);
            }
        } catch (IOException | RuntimeException e) {
            android.util.Log.w("nxlaunch", "shipped mods: " + e);
        }
        return out;
    }

    private static byte[] asset(Context c, Game g, String name) throws IOException {
        try (InputStream in = c.getAssets().open("games/" + g.titleId + "/code_mods/" + name + ".pchtxt")) { return Streams.readAll(in); }
    }

    private static void offer(MainActivity a, Game g, String name, Runnable again) {
        int note = name.startsWith("Smaller shadow") ? R.string.game_mod_shadows_note : name.startsWith("Texture memory") ? R.string.game_mod_texture_heap_note : 0;
        AlertDialog.Builder b = new PadFocus.Builder(a).setTitle(name);
        if (note != 0) b.setMessage(Tx.s(note));
        b.setPositiveButton(Tx.s(R.string.game_mods_turn_on), (d, w) -> work(a, R.string.game_mods_import, () -> {
            java.io.ByteArrayOutputStream zip = new java.io.ByteArrayOutputStream();
            try (java.util.zip.ZipOutputStream z = new java.util.zip.ZipOutputStream(zip)) {
                z.putNextEntry(new java.util.zip.ZipEntry("exefs/" + name + ".pchtxt"));
                z.write(asset(a, g, name));
                z.closeEntry();
            }
            Mods.importZip(new java.io.ByteArrayInputStream(zip.toByteArray()), root(a, g.titleId), name + ".zip", null, true);
            return again;
        })).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** MainActivity.onActivityResult: the zip of Import mod… */
    static boolean documentResult(MainActivity a, int request, Uri doc) {
        if (request != PICK_MOD) return false;
        Game g = pendingFor;
        pendingFor = null;
        if (g == null || doc == null) return true;
        work(a, R.string.game_mods_import, () -> {
            ContentResolver cr = a.getContentResolver();
            try (InputStream in = cr.openInputStream(doc)) {
                if (in == null) throw new IOException("the file cannot be opened");
                Mods.Imported r = Mods.importZip(in, root(a, g.titleId), name(cr, doc),
                        (tree, tmp) -> convert(a, g, tree, tmp), "native".equals(BuildConfig.NX_PACK_ENGINE));
                return () -> {
                    Toast.makeText(a, Tx.s(R.string.game_mods_imported, r.dir.getName(), r.files), Toast.LENGTH_LONG).show();
                    a.gameSettingsTop();
                };
            }
        });
        return true;
    }

    private static Mods.Converted convert(Context c, Game g, File tree, File tmp) throws IOException {
        String folder = "games/" + g.titleId + "/mod_ports";
        String[] files = c.getAssets().list(folder);
        if (files == null || files.length == 0) return null;
        List<ModPort> ports = new ArrayList<>();
        for (String file : files) {
            try (InputStream in = c.getAssets().open(folder + "/" + file)) {
                ports.add(ModPort.parse(file, new String(Streams.readAll(in), java.nio.charset.StandardCharsets.UTF_8)));
            }
        }
        ModPort port = ModPort.find(ports, tree);
        if (port == null) return null;
        if (g.packDir == null || g.gameDir == null) throw new IOException("prepare the game before importing this mod");
        Pack pack = Pack.read(new File(g.packDir));
        if (!pack.titleId.equalsIgnoreCase(g.titleId)) throw new IOException("pack belongs to another game");
        String romfs = pack.romfsPath(new File(g.gameDir));
        return port.install(tree, tmp, pack.builds, ModGameFiles.open(romfs));
    }

    private interface Task { Runnable run() throws IOException; }

    private static void work(MainActivity a, int label, Task task) {
        AlertDialog wait = new PadFocus.Builder(a).setMessage(Tx.s(label)).setCancelable(false).show();
        new Thread(() -> {
            Runnable done;
            try {
                done = task.run();
            } catch (IOException | RuntimeException e) {
                done = () -> a.error(label == R.string.game_mods_import
                        ? Tx.s(R.string.game_mods_refused, String.valueOf(e.getMessage())) : String.valueOf(e.getMessage()));
            }
            Runnable result = done;
            a.runOnUiThread(() -> {
                if (a.isDestroyed() || a.isFinishing()) return;
                wait.dismiss();
                result.run();
            });
        }, "nx-mod").start();
    }

    private static String name(ContentResolver cr, Uri doc) {
        try (Cursor c = cr.query(doc, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst() && !c.isNull(0)) return c.getString(0);
        } catch (RuntimeException ignored) { }
        String p = doc.getLastPathSegment();
        return p == null ? "mod" : p;
    }

    static Mods.Layers layers(Context c, String titleId, List<String> builds) {
        return Mods.layers(root(c, titleId), Prefs.modsOff(c, titleId), builds);
    }
}
