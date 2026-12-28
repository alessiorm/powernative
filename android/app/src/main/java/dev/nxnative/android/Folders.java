package dev.nxnative.android;

import android.app.AlertDialog;
import android.content.Context;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

/**
 * Folders… of one game (its Manage sheet, or Settings › Folders, which asks which game when there are several): the game folder, the pack folder (pack.tsv and
 * shaders/) and the save folder, each picked with the system folder picker and kept per title ID in the app's preferences (Prefs.folder), so an APK update keeps them
 * and the user never has to pick or pack again. Unset = the defaults: the best pack PackFind finds (the app's storage, packs/<id>, AppStorage, first, then
 * beside the game, then <id>-work/<any name> in the game's folder and up to three folders above it); the save in the app's storage (saves/<id>), into which an older version's save beside the game
 * (<Switch2 root>/saves(-test)/<id>) is copied at the game's next start (SaveMigrate; until then that folder is the save). A picked save folder is given to the
 * host as it is (GameActivity.saveDir); when it is empty and the current one has a save, the user is asked before anything is copied, and nothing is ever deleted
 * or moved.
 */
final class Folders {
    static final int PICK_PACK = 20, PICK_SAVE = 21, PICK_SAVES_ROOT = 22;

    /** The game whose folders the dialog shows: the pickers' results (activityResult) are for it */
    private static Game current;

    private Folders() {}

    /** The pack folder the user picked for a title (null: none). The older single-game key "pack" still counts for the title whose pack it holds */
    static String pickedPack(Context a, String id) {
        String p = Prefs.folder(a, "pack_" + id);
        if (p != null) return p;
        String old = Prefs.folder(a, "pack");
        try {
            if (old != null && Pack.read(new File(old)).titleId.equals(id)) return old;
        } catch (IOException e) {
            // no longer a pack
        }
        return null;
    }

    static void pickedPack(Context a, String id, String path) { Prefs.folder(a, "pack_" + id, path); }

    /**
     * The pack folder for a game folder: the best pack PackFind finds (the picked folder, the app's packs/&lt;id&gt;, beside and inside the game, then &lt;id&gt;-work/&lt;any&gt;
     * in the game's folder and its ancestors) that plays now or after the automatic shader update; else, as before, the picked one when it is a pack of this title,
     * else the app's, else Pack.find's (Prepare then redoes what does not fit there). null when there is no pack of this title at all. Reads pack.tsv files and the
     * game's module headers: call it off the main thread
     */
    static File packFor(Context a, File game, String id) {
        String p = pickedPack(a, id);
        File picked = p != null && isPackOf(new File(p), id) ? new File(p) : null;   // a picked folder that lost its pack is not looked at
        PackFind.Found f = find(a, picked, game, id);
        if (f != null) return f.dir;
        return picked != null ? picked : oldDefault(a, game, id);
    }

    /**
     * A card whose remembered pack folder is gone (GameFile.packFix): the pack the usual search finds instead (app storage first), else the app's packs/&lt;id&gt;; a
     * picked pack folder that is gone is forgotten. The list entry is updated; returns the card as it is now. Reads packs: off the main thread
     */
    static Game repack(Context a, Game g) {
        File pd = new File(g.packDir);
        boolean there = new File(pd, "pack.tsv").isFile();
        if (there || !android.os.Environment.isExternalStorageManager() && !CopyPlan.inApp(AppStorage.root(a), g.packDir)) return g;   // there, or not to be told without access
        String picked = Prefs.folder(a, "pack_" + g.titleId);
        if (picked != null && !new File(picked).exists()) pickedPack(a, g.titleId, null);   // a picked pack folder that is gone: the search below takes over
        File found = packFor(a, new File(g.gameDir), g.titleId);
        String fix = GameFile.packFix(g.packDir, false, found != null && isPackOf(found, g.titleId) ? found.getPath() : null, AppStorage.pack(a, g.titleId).getPath());
        if (fix == null) return g;
        android.util.Log.i("nxnative", g.titleId + ": the pack folder " + g.packDir + " is gone; using " + fix);
        Game n = new Game(g.titleId, g.name, g.gameDir, fix, g.used);
        synchronized (Game.class) {
            List<Game> list = Game.load(a);
            int i = GameFile.index(list, g.gameDir);
            if (i >= 0 && list.get(i).packDir.equals(g.packDir)) { list.set(i, new Game(g.titleId, g.name, g.gameDir, fix, list.get(i).used)); Game.save(a, list); }
        }
        return n;
    }

    /**
     * A card whose pack is there but has no shader library of this APK (its library deleted, a code-only Prepare, or a pack from before an update): another pack of
     * this game the usual search finds that has one (a pack copied beside the game since), else null. None when the player picked the card's pack. Changes nothing:
     * Home's card offers it, and only the player's tap takes it ({@link #usePack}). Reads packs: off the main thread
     */
    static File packWithLibrary(Context a, Game g) {
        File pd = new File(g.packDir);
        if (!new File(pd, "pack.tsv").isFile() || Pack.libraryOf(pd) != null) return null;
        String picked = pickedPack(a, g.titleId);
        if (picked != null && new File(picked).getAbsoluteFile().equals(pd.getAbsoluteFile())) return null;   // the player's choice
        if (!android.os.Environment.isExternalStorageManager() && !CopyPlan.inApp(AppStorage.root(a), g.gameDir)) return null;   // nothing beside the game to look at
        File found = packFor(a, new File(g.gameDir), g.titleId);
        if (found == null || found.getAbsoluteFile().equals(pd.getAbsoluteFile()) || !isPackOf(found, g.titleId) || Pack.libraryOf(found) == null) return null;
        return found;
    }

    /** The card's pack from now on (the player took the pack Home's card offered: packWithLibrary). The list entry is updated */
    static void usePack(Context a, Game g, File pack) {
        android.util.Log.i("nxnative", g.titleId + ": the pack folder " + g.packDir + " has no shader library of this app; the player took " + pack + ", which has");
        synchronized (Game.class) {
            List<Game> list = Game.load(a);
            int i = GameFile.index(list, g.gameDir);
            if (i >= 0 && list.get(i).packDir.equals(g.packDir)) { list.set(i, new Game(g.titleId, g.name, g.gameDir, pack.getPath(), list.get(i).used)); Game.save(a, list); }
        }
    }

    /** A picked save folder or shared saves folder that is gone, else null */
    static File goneSave(Context a, Game g) {
        String s = Prefs.folder(a, "save_" + g.titleId);
        if (s != null) {
            boolean readable = android.os.Environment.isExternalStorageManager() || CopyPlan.inApp(AppStorage.root(a), s);
            return GameFile.saveGone(s, new File(s).isDirectory(), readable) ? new File(s) : null;
        }
        String sr = Prefs.savesRoot(a);
        boolean readable = android.os.Environment.isExternalStorageManager() || (sr != null && CopyPlan.inApp(AppStorage.root(a), sr));
        return SavesRoot.isRootGone(sr, sr != null && new File(sr).isDirectory(), readable) ? new File(sr) : null;
    }

    static String saveGoneText(Context a, Game g, File gone) {
        if (Prefs.folder(a, "save_" + g.titleId) != null) return GameFile.saveGoneText(gone.getName());
        return Tx.s(R.string.saves_root_gone, gone.getName());
    }

    /** The picked save folder or shared saves folder that is gone: reset to default or pick again */
    static void saveGoneDialog(MainActivity a, Game g, File gone) {
        if (Prefs.folder(a, "save_" + g.titleId) == null && Prefs.savesRoot(a) != null) {
            Ui.explain(a, Tx.s(R.string.prepare_save_folder_gone), Tx.s(R.string.saves_root_gone, gone.getName()), gone.getPath())
                    .setPositiveButton(Tx.s(R.string.saves_root_use_app_saves), (x, w) -> {
                        Prefs.savesRoot(a, null);
                        a.refreshSettings();
                        a.refresh();
                    })
                    .setNeutralButton(Tx.s(R.string.prepare_pick_the_folder), (x, w) -> pickSavesRoot(a))
                    .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
            return;
        }
        Ui.explain(a, Tx.s(R.string.prepare_save_folder_gone), GameFile.saveGoneText(gone.getName()), gone.getPath())
                .setPositiveButton(Tx.s(R.string.prepare_use_the_app_s_save), (x, w) -> { Prefs.folder(a, "save_" + g.titleId, null); a.refresh(); })
                .setNeutralButton(Tx.s(R.string.prepare_pick_the_folder), (x, w) -> { current = g; a.pickFolder(PICK_SAVE, Tx.s(R.string.prepare_pick_folder_for_save, g.name)); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** The default pack folder (the Folders "Default" button): packFor without the picked folder */
    static File defaultPack(Context a, File game, String id) {
        PackFind.Found f = find(a, null, game, id);
        return f != null ? f.dir : oldDefault(a, game, id);
    }

    /** PackFind over this game's candidates, with PackCheck.blocking as the judge of the code */
    static PackFind.Found find(Context a, File picked, File game, String id) {
        List<File> c = PackFind.candidates(picked, AppStorage.pack(a, id), game, id, PackFind.volumeRoot(game));
        return PackFind.best(c, id, Pack.isDump(game), p -> PackCheck.blocking(a, p, game), ShaderLibs.layerCovers(id, Prefs.layerEnv(a, id)));   // (a game the shader layer covers plays with no library of this version)
    }

    /** The app's packs/&lt;id&gt; when it holds this title's pack, else the older places beside the game (Pack.find) */
    private static File oldDefault(Context a, File game, String id) {
        File app = AppStorage.pack(a, id);
        return isPackOf(app, id) ? app : Pack.find(game, id);
    }

    private static boolean isPackOf(File dir, String id) {
        try {
            return Pack.read(dir).titleId.equals(id);
        } catch (IOException e) {
            return false;
        }
    }

    /**
     * The save folder the next start of the game uses (the host's DM_SAVE: GameActivity.saveDir): the picked one, else the shared saves folder when set,
     * else the app's saves/<id> (or an older version's save beside the game waiting for SaveMigrate).
     */
    static File save(Context a, Game g) {
        if (g == null) return null;
        return SavesRoot.resolve(Prefs.folder(a, "save_" + g.titleId), Prefs.savesRoot(a), g.titleId,
                AppStorage.save(a, g.titleId), Prefs.oldSaveDefault(new File(g.gameDir), g.titleId), Prefs.migratedFrom(a, g.titleId));
    }

    /**
     * The save of the user games start with (Settings › Users): save(a, g) for the first user, else the folder beside it the host mounts for that user (DM_SAVE_user_&lt;uid&gt;,
     * Users.saveDir). Back up / Restore / Import act on this one; the lock that tells a running game is the one of save(a, g) (gameRunning), the game's own save folder
     */
    static File userSave(Context a, Game g) { return Users.activeSave(a, save(a, g)); }

    /** The default save folder's state in words: shared saves folder, app storage, or still beside the game until the next start copies it */
    static String saveState(Context a, Game g, File save) {
        String backup = SaveUi.exports(a, g) ? " " + Tx.s(R.string.prepare_backup_makes_zip)
                : " " + Tx.s(R.string.prepare_backup_puts_copies, SaveUi.backups(g).toString());
        if (SavesRoot.isUsingShared(Prefs.folder(a, "save_" + g.titleId), Prefs.savesRoot(a))) {
            return Tx.s(R.string.prepare_save_default_shared) + backup;
        }
        File app = AppStorage.save(a, g.titleId);
        if (!SaveStore.same(save, app)) return Tx.s(R.string.prepare_save_default_earlier, app.toString());
        String from = Prefs.migratedFrom(a, g.titleId);
        return Tx.s(from != null ? R.string.prepare_save_default_in_app_copied : R.string.prepare_save_default_in_app, from) + backup;
    }

    /** Settings › Folders: the only game's folders, else the user picks the game first */
    static void dialog(MainActivity a) {
        List<Game> list = Game.load(a);
        if (list.isEmpty()) { a.error(Tx.s(R.string.prepare_no_games_yet_add_game)); return; }
        if (list.size() == 1) { dialog(a, list.get(0)); return; }
        String[] names = new String[list.size()];
        for (int i = 0; i < names.length; i++) names[i] = list.get(i).name + "  (" + list.get(i).titleId + ")";
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.prepare_folders_of_which_game)).setItems(names, (d, w) -> dialog(a, list.get(w))).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    static void dialog(MainActivity a, Game g) {
        current = g;
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        AlertDialog[] d = new AlertDialog[1];

        String pack = pickedPack(a, g.titleId);
        String lp = Pack.libraryProblem(new File(g.packDir), g.titleId);
        String packState = "\n" + (lp == null ? "Shader library " + BuildConfig.NX_DMSH_VK_CHAIN + ": present." : lp
                + (Pack.shadersOnDemand(new File(g.packDir), g.titleId, Prefs.layerEnv(a, g.titleId)) ? " The game plays anyway and builds its shaders as you play." : ""));
        File save = save(a, g);
        String saveKey = "save_" + g.titleId;

        row(a, box, Nup.isNup(new File(g.gameDir)) ? "Game (" + Nup.word(new File(g.gameDir)) + " file)" : "Game folder", g.gameDir, Tx.s(R.string.prepare_pick), v -> { d[0].dismiss(); a.addGame(); }, null, null);
        boolean inApp = SaveStore.inside(new File(g.packDir), AppStorage.packs(a));
        row(a, box, Tx.s(R.string.prepare_pack_and_shader_folder_pack), g.packDir + (pack != null ? Tx.s(R.string.prepare_picked_paren) : inApp ? Tx.s(R.string.prepare_default_in_app_paren) : Tx.s(R.string.prepare_default_beside_game_paren)) + packState,
                Tx.s(R.string.prepare_pick), v -> { d[0].dismiss(); a.pickFolder(PICK_PACK, Tx.s(R.string.common_pick_the_pack_folder_the)); },
                pack == null ? null : Tx.s(R.string.home_default), v -> {
                    d[0].dismiss();
                    pickedPack(a, g.titleId, null);
                    if (pack.equals(Prefs.folder(a, "pack"))) Prefs.folder(a, "pack", null);   // the older single-game key, when it was this game's
                    File f = defaultPack(a, new File(g.gameDir), g.titleId);
                    if (f != null) setPack(a, g.titleId, f);
                    dialog(a, g);
                });
        boolean savePicked = Prefs.folder(a, saveKey) != null;
        row(a, box, Tx.s(R.string.prepare_save_folder), save.getPath() + (savePicked ? Tx.s(R.string.prepare_picked_paren) : saveState(a, g, save)),
                Tx.s(R.string.prepare_pick), v -> { d[0].dismiss(); a.pickFolder(PICK_SAVE, Tx.s(R.string.prepare_pick_folder_for_save, g.name)); },
                savePicked ? Tx.s(R.string.home_default) : null, v -> { d[0].dismiss(); Prefs.folder(a, saveKey, null); dialog(a, g); });
        Ui.add(box, Ui.small(a, Tx.s(R.string.prepare_these_are_kept_when_the)), 16);
        d[0] = Ui.sheet(a, Tx.s(R.string.game_title_for, Tx.s(R.string.common_folders), g.name), box).setPositiveButton(Tx.s(R.string.common_done), null).show();
    }

    /** One folder: a soft card with its name, its path (long press to copy) and its buttons */
    private static void row(MainActivity a, LinearLayout box, String title, String value, String b1, View.OnClickListener l1, String b2, View.OnClickListener l2) {
        LinearLayout c = Ui.inner(a, R.color.bn_tint);
        c.addView(Ui.text(a, title, 16, R.color.bn_text, 700));
        TextView v = Ui.small(a, value);
        Ui.copyOnHold(v);
        Ui.add(c, v, 4);
        LinearLayout r = Ui.row(a);
        r.addView(Ui.button(a, b1, Ui.Kind.PRIMARY, l1));
        if (b2 != null) {
            LinearLayout.LayoutParams lp = Ui.wrap();
            lp.setMarginStart(Ui.dp(a, 10));
            r.addView(Ui.button(a, b2, Ui.Kind.QUIET, l2), lp);
        }
        Ui.add(c, r, 10);
        Ui.add(box, c, 12);
    }

    /** Every list entry of this title uses the pack folder from now on */
    static void setPack(MainActivity a, String id, File pack) {
        List<Game> list = Game.load(a);
        for (int i = 0; i < list.size(); i++) {
            Game x = list.get(i);
            if (x.titleId.equals(id)) list.set(i, new Game(x.titleId, x.name, x.gameDir, pack.getPath()));
        }
        Game.save(a, list);
        a.refresh();
    }

    /** Pick a pack folder for whichever game it holds (Prepare's "Pick another pack folder"), not for the game the dialog showed last */
    static void pickPack(MainActivity a) {
        current = null;
        a.pickFolder(PICK_PACK, Tx.s(R.string.common_pick_the_pack_folder_the));
    }

    static boolean activityResult(MainActivity a, int request, File dir) {
        if (request == PICK_PACK) { packPicked(a, dir); return true; }
        if (request == PICK_SAVE) { savePicked(a, dir); return true; }
        if (request == PICK_SAVES_ROOT) { savesRootPicked(a, dir); return true; }
        return false;
    }

    /** Pick a shared default folder holding per-game save folders (&lt;title ID&gt;/). */
    static void pickSavesRoot(MainActivity a) {
        String why = StorageUi.busy(a, Game.load(a));
        if (why != null) { a.error(why); return; }
        if (a.needAccess()) return;
        current = null;
        a.pickFolder(PICK_SAVES_ROOT, Tx.s(R.string.saves_root_pick));
    }

    /** Return the default saves folder to app storage (clearing folder_saves_root). */
    static void resetSavesRoot(MainActivity a) {
        String why = StorageUi.busy(a, Game.load(a));
        if (why != null) { a.error(why); return; }
        if (Prefs.savesRoot(a) == null) { GamesFolders.sheet(a); return; }
        applySavesRoot(a, null, AppStorage.saves(a));
    }

    private static void savesRootPicked(MainActivity a, File dir) {
        List<Game> games = Game.load(a);
        String why = StorageUi.busy(a, games);
        if (why != null) { a.error(why); return; }
        List<String> gameDirs = new ArrayList<>();
        for (int i = 0; i < games.size() && i < SavesRoot.MAX_GAMES; i++) gameDirs.add(games.get(i).gameDir);
        SavesRoot.Validation v = SavesRoot.validateCandidate(dir, AppStorage.root(a), gameDirs);
        if (v == SavesRoot.Validation.IS_APP_SAVES) { applySavesRoot(a, null, AppStorage.saves(a)); return; }
        if (v != SavesRoot.Validation.OK) { a.error(validationError(v, dir)); return; }
        String cur = Prefs.savesRoot(a);
        if (cur != null && SaveStore.same(new File(cur), dir)) { GamesFolders.sheet(a); return; }
        applySavesRoot(a, dir.getPath(), dir);
    }

    private static String validationError(SavesRoot.Validation v, File dir) {
        if (v == SavesRoot.Validation.NOT_WRITABLE) return Tx.s(R.string.saves_root_err_not_writable, dir.getPath());
        if (v == SavesRoot.Validation.INSIDE_APP_OTHER) return Tx.s(R.string.saves_root_err_in_app, dir.getPath());
        if (v == SavesRoot.Validation.INSIDE_GAME) return Tx.s(R.string.saves_root_err_in_game, dir.getPath());
        return Tx.s(R.string.err_folder_not_on_storage, dir.getPath());
    }

    private static void applySavesRoot(MainActivity a, String newPrefValue, File targetRoot) {
        List<SavesRoot.GameEntry> entries = collectGameEntries(a);
        List<String> uids = collectUserUids(a);
        AlertDialog wait = new PadFocus.Builder(a).setMessage(Tx.s(R.string.saves_root_checking)).setCancelable(false).show();
        new Thread(() -> {
            List<SavesRoot.CopyEntry> plan = SavesRoot.planCopies(entries, uids, targetRoot);
            a.runOnUiThread(() -> {
                wait.dismiss();
                if (a.isFinishing() || a.isDestroyed()) return;
                confirmOrApplySavesRoot(a, newPrefValue, targetRoot, plan);
            });
        }, "nx-saves-root-plan").start();
    }

    private static List<SavesRoot.GameEntry> collectGameEntries(Context c) {
        List<Game> games = Game.load(c);
        List<SavesRoot.GameEntry> out = new ArrayList<>();
        for (int i = 0; i < games.size() && i < SavesRoot.MAX_GAMES; i++) {
            Game g = games.get(i);
            out.add(new SavesRoot.GameEntry(g.titleId, save(c, g), Prefs.folder(c, "save_" + g.titleId) != null));
        }
        return out;
    }

    private static List<String> collectUserUids(Context c) {
        List<Users.User> users = Users.list(c);
        List<String> uids = new ArrayList<>();
        for (int i = 0; i < users.size() && i < SavesRoot.MAX_USERS; i++) uids.add(users.get(i).uid);
        return uids;
    }

    private static void confirmOrApplySavesRoot(MainActivity a, String newPrefValue, File targetRoot, List<SavesRoot.CopyEntry> plan) {
        if (plan.isEmpty()) { finishSavesRootChange(a, newPrefValue, targetRoot, 0); return; }
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.saves_root_copy_title))
                .setMessage(Tx.n(R.plurals.saves_root_copy_question, plan.size(), plan.size(), targetRoot.getPath()))
                .setPositiveButton(Tx.s(R.string.saves_root_copy_and_use), (x, w) -> runSavesRootCopy(a, newPrefValue, targetRoot, plan))
                .setNeutralButton(Tx.s(R.string.saves_root_use_without_copy), (x, w) -> finishSavesRootChange(a, newPrefValue, targetRoot, 0))
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    private static void runSavesRootCopy(MainActivity a, String newPrefValue, File targetRoot, List<SavesRoot.CopyEntry> plan) {
        AlertDialog wait = new PadFocus.Builder(a).setMessage(Tx.s(R.string.saves_root_copying)).setCancelable(false).show();
        new Thread(() -> {
            SavesRoot.CopyResult res = SavesRoot.copyAll(plan);
            a.runOnUiThread(() -> {
                wait.dismiss();
                if (a.isFinishing() || a.isDestroyed()) return;
                if (!res.ok) { a.error(Tx.s(R.string.err_copy_failed_save_unchanged, res.error)); return; }
                finishSavesRootChange(a, newPrefValue, targetRoot, res.filesCopied);
            });
        }, "nx-saves-root-copy").start();
    }

    private static void finishSavesRootChange(MainActivity a, String newPrefValue, File targetRoot, int copiedFiles) {
        Prefs.savesRoot(a, newPrefValue);
        a.refreshSettings();
        a.refresh();
        String msg = newPrefValue == null ? Tx.s(R.string.saves_root_default_set) : Tx.s(R.string.saves_root_set, targetRoot.getPath());
        if (copiedFiles > 0) msg += " " + Tx.n(R.plurals.saves_root_copied_files, copiedFiles, copiedFiles);
        android.widget.Toast.makeText(a, msg, android.widget.Toast.LENGTH_LONG).show();
        GamesFolders.sheet(a);
    }

    private static void packPicked(MainActivity a, File dir) {
        Pack p;
        try {
            p = Pack.read(dir);
        } catch (IOException e) {
            a.error(Tx.s(R.string.err_not_a_pack_folder, e.getMessage()));
            return;
        }
        String why = Profile.missing(p.titleId, p.name);
        if (why != null) { a.error(why); return; }
        Game g = current;
        if (g != null && !p.titleId.equals(g.titleId)) { a.error(Tx.s(R.string.err_pack_is_for_other, p.titleId, g.name, g.titleId)); return; }
        pickedPack(a, p.titleId, dir.getPath());
        setPack(a, p.titleId, dir);
        String lp = Pack.libraryProblem(dir, p.titleId);
        new PadFocus.Builder(a).setTitle(Tx.s(R.string.prepare_pack_folder_set)).setMessage(dir + "\n\n" + (lp == null ? Tx.s(R.string.prepare_has_this_apps_library, BuildConfig.NX_DMSH_VK_CHAIN)
                        : Pack.shadersOnDemand(dir, p.titleId, Prefs.layerEnv(a, p.titleId)) ? ShaderState.onDemandNote(g == null || Pack.isDump(new File(g.gameDir)), !ShaderLibs.noShaderStep(p.titleId)) : lp))
                .setPositiveButton(android.R.string.ok, (x, w) -> { if (g != null) dialog(a, g); }).show();
    }

    private static void savePicked(MainActivity a, File dir) {
        Game g = current;
        if (g == null) return;
        String key = "save_" + g.titleId;
        File old = save(a, g);
        if (old != null && old.getAbsolutePath().equals(dir.getAbsolutePath())) { dialog(a, g); return; }
        if (isEmpty(dir) && old != null && !isEmpty(old)) {
            new PadFocus.Builder(a).setTitle(Tx.s(R.string.prepare_copy_the_save))
                    .setMessage(Tx.s(R.string.prepare_copy_save_question, old.toString(), dir.toString()))
                    .setPositiveButton(Tx.s(R.string.prepare_copy_and_use), (x, w) -> new Thread(() -> {
                        String err = null;
                        try {
                            copyTree(old, dir);
                        } catch (IOException | RuntimeException e) {
                            err = e.getMessage();
                        }
                        String fe = err;
                        a.runOnUiThread(() -> {
                            if (fe != null) { a.error(Tx.s(R.string.err_copy_failed_save_unchanged, fe)); return; }
                            Prefs.folder(a, key, dir.getPath());
                            dialog(a, g);
                        });
                    }, "nx-save-copy").start())
                    .setNeutralButton(Tx.s(R.string.prepare_use_it_empty), (x, w) -> { Prefs.folder(a, key, dir.getPath()); dialog(a, g); })
                    .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
            return;
        }
        Prefs.folder(a, key, dir.getPath());
        dialog(a, g);
    }

    private static boolean isEmpty(File d) { String[] l = d.list(); return l == null || l.length == 0; }

    /** Copies, never overwrites: a file already in the target stays */
    private static void copyTree(File from, File to) throws IOException {
        if (from.isDirectory()) {
            if (!to.isDirectory() && !to.mkdirs()) throw new IOException("cannot create " + to);
            File[] l = from.listFiles();
            if (l != null) for (File f : l) copyTree(f, new File(to, f.getName()));
        } else if (!to.exists()) Files.copy(from.toPath(), to.toPath());   // no attributes: FUSE /sdcard has no xattrs
    }
}
