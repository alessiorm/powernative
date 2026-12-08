package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * Pure Java helpers for the global shared saves folder setting (Settings > Folders > Saves folder).
 * Resolves effective save directories, validates candidate roots, and plans/performs verified,
 * non-destructive one-time copies when switching roots. Zero Android dependencies for JVM testing.
 */
final class SavesRoot {
    static final String PREF_KEY = "saves_root";
    static final String FIRST_USER = "78626c000000000153574e4154495645";
    static final int MAX_GAMES = 512;
    static final int MAX_USERS = 32;
    static final int MAX_TREE_NODES = 65536;
    static final int MAX_DEPTH = 32;

    enum Validation { OK, NOT_A_DIR, NOT_WRITABLE, IS_APP_SAVES, INSIDE_APP_OTHER, INSIDE_GAME }

    static final class GameEntry {
        final String titleId;
        final File currentSave;
        final boolean perGamePicked;

        GameEntry(String titleId, File currentSave, boolean perGamePicked) {
            this.titleId = titleId;
            this.currentSave = currentSave;
            this.perGamePicked = perGamePicked;
        }
    }

    static final class CopyEntry {
        final String titleId;
        final File from, to;

        CopyEntry(String titleId, File from, File to) {
            this.titleId = titleId;
            this.from = from;
            this.to = to;
        }
    }

    static final class CopyResult {
        final boolean ok;
        final int entriesCopied, filesCopied;
        final long bytesCopied;
        final String error;

        CopyResult(boolean ok, int entriesCopied, int filesCopied, long bytesCopied, String error) {
            this.ok = ok;
            this.entriesCopied = entriesCopied;
            this.filesCopied = filesCopied;
            this.bytesCopied = bytesCopied;
            this.error = error;
        }
    }

    private static final class Frame {
        final File src, dst;
        final int depth;

        Frame(File src, File dst, int depth) {
            this.src = src;
            this.dst = dst;
            this.depth = depth;
        }
    }

    private static final String[] APP_SUBDIRS = {"packs", "games", "picked", "temp", "save-import", "save-backups"};

    private SavesRoot() {}

    static boolean validTitleId(String titleId) {
        if (titleId == null || titleId.isEmpty() || titleId.length() > 64) return false;
        for (int i = 0; i < titleId.length(); i++) {
            char c = titleId.charAt(i);
            boolean alnum = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
            if (!alnum && c != '_' && c != '-') return false;
        }
        return true;
    }

    static File saveDir(File root, String titleId) {
        assert root != null && validTitleId(titleId);
        if (root == null || !validTitleId(titleId)) throw new IllegalArgumentException("invalid save root or titleId");
        return new File(root, titleId);
    }

    static boolean isUsingShared(String perGamePicked, String sharedRoot) {
        return (perGamePicked == null || perGamePicked.isEmpty()) && sharedRoot != null && !sharedRoot.isEmpty();
    }

    static File resolve(String perGamePicked, String sharedRoot, String titleId, File appSave, File oldDefault, String migratedFrom) {
        if (perGamePicked != null && !perGamePicked.isEmpty()) return new File(perGamePicked);
        if (sharedRoot != null && !sharedRoot.isEmpty()) return saveDir(new File(sharedRoot), titleId);
        if (migratedFrom == null && oldDefault != null && appSave != null && SaveMigrate.needed(oldDefault, appSave)) return oldDefault;
        return appSave;
    }

    static boolean isRootGone(String sharedRoot, boolean existsDir, boolean readable) {
        return sharedRoot != null && !sharedRoot.isEmpty() && readable && !existsDir;
    }

    static String rootGoneText(String name) {
        return Words.s("saves_root_gone", "The shared saves folder %1$s is gone. Use the app's saves, or pick the folder again.", name);
    }

    static Validation validateCandidate(File candidate, File appRoot, List<String> gameDirs) {
        if (candidate == null) return Validation.NOT_A_DIR;
        boolean isDir = candidate.isDirectory();
        boolean listable = isDir && candidate.list() != null;
        boolean writable = isDir && candidate.canWrite();
        return validateCandidate(candidate, isDir, listable, writable, appRoot, gameDirs);
    }

    static Validation validateCandidate(File candidate, boolean isDir, boolean listable, boolean writable, File appRoot, List<String> gameDirs) {
        if (candidate == null || !isDir) return Validation.NOT_A_DIR;
        if (!listable || !writable) return Validation.NOT_WRITABLE;
        Validation appCheck = checkAppOverlap(candidate, appRoot);
        if (appCheck != Validation.OK) return appCheck;
        return checkGameOverlap(candidate, gameDirs);
    }

    private static Validation checkAppOverlap(File candidate, File appRoot) {
        if (appRoot == null) return Validation.OK;
        File appSaves = new File(appRoot, "saves");
        if (SaveStore.same(candidate, appSaves)) return Validation.IS_APP_SAVES;
        if (SaveStore.same(candidate, appRoot)) return Validation.INSIDE_APP_OTHER;
        for (int i = 0; i < APP_SUBDIRS.length; i++) {
            File sub = new File(appRoot, APP_SUBDIRS[i]);
            if (SaveStore.inside(candidate, sub) || SaveStore.inside(sub, candidate)) return Validation.INSIDE_APP_OTHER;
        }
        return Validation.OK;
    }

    private static Validation checkGameOverlap(File candidate, List<String> gameDirs) {
        if (gameDirs == null) return Validation.OK;
        int limit = Math.min(gameDirs.size(), MAX_GAMES);
        for (int i = 0; i < limit; i++) {
            String gd = gameDirs.get(i);
            if (gd == null || gd.isEmpty()) continue;
            File g = new File(gd);
            if (g.isDirectory() && SaveStore.inside(candidate, g)) return Validation.INSIDE_GAME;
        }
        return Validation.OK;
    }

    private static boolean hasAnySaveFiles(File saveDir) {
        if (saveDir == null) return false;
        return SaveStore.hasFiles(saveDir) || SaveStore.hasFiles(SaveStore.device(saveDir));
    }

    private static List<String> boundedUids(List<String> userUids) {
        Set<String> seen = new LinkedHashSet<>();
        seen.add(FIRST_USER);
        if (userUids != null) {
            int limit = Math.min(userUids.size(), MAX_USERS);
            for (int i = 0; i < limit; i++) {
                String uid = userUids.get(i);
                if (uid != null && !uid.isEmpty()) seen.add(uid);
            }
        }
        return new ArrayList<>(seen);
    }

    static List<CopyEntry> planCopies(List<GameEntry> games, List<String> userUids, File targetRoot) {
        List<CopyEntry> out = new ArrayList<>();
        if (games == null || targetRoot == null) return out;
        List<String> uids = boundedUids(userUids);
        Set<String> seenTitles = new HashSet<>();
        int gLimit = Math.min(games.size(), MAX_GAMES);
        for (int i = 0; i < gLimit; i++) {
            GameEntry g = games.get(i);
            if (g == null || g.perGamePicked || g.currentSave == null || !validTitleId(g.titleId)) continue;
            if (!seenTitles.add(g.titleId)) continue;
            File dstBase = saveDir(targetRoot, g.titleId);
            if (!SaveStore.same(g.currentSave, dstBase)) collectUserCopies(g.titleId, g.currentSave, dstBase, uids, out);
        }
        return out;
    }

    private static void collectUserCopies(String titleId, File srcBase, File dstBase, List<String> uids, List<CopyEntry> out) {
        int uLimit = Math.min(uids.size(), MAX_USERS);
        for (int j = 0; j < uLimit; j++) {
            String uid = uids.get(j);
            boolean first = FIRST_USER.equals(uid);
            File src = first ? srcBase : new File(srcBase.getAbsoluteFile().getParentFile(), srcBase.getName() + "_user_" + uid);
            File dst = first ? dstBase : new File(dstBase.getAbsoluteFile().getParentFile(), dstBase.getName() + "_user_" + uid);
            if (!SaveStore.same(src, dst) && hasAnySaveFiles(src) && !hasAnySaveFiles(dst)) out.add(new CopyEntry(titleId, src, dst));
        }
    }

    static CopyResult copyAll(List<CopyEntry> entries) {
        if (entries == null || entries.isEmpty()) return new CopyResult(true, 0, 0, 0L, null);
        int limit = Math.min(entries.size(), MAX_GAMES * MAX_USERS);
        int copiedEntries = 0, totalFiles = 0;
        long totalBytes = 0L;
        for (int i = 0; i < limit; i++) {
            CopyEntry entry = entries.get(i);
            if (entry == null || entry.from == null || entry.to == null) continue;
            SaveStore.Manifest m;
            try {
                m = copyOneEntry(entry);
            } catch (IOException | RuntimeException e) {
                return new CopyResult(false, copiedEntries, totalFiles, totalBytes, e.getMessage());
            }
            copiedEntries++;
            totalFiles += m.files;
            totalBytes += m.bytes;
        }
        return new CopyResult(true, copiedEntries, totalFiles, totalBytes, null);
    }

    private static SaveStore.Manifest copyOneEntry(CopyEntry entry) throws IOException {
        assert entry.from != null && entry.to != null;
        if (SaveStore.same(entry.from, entry.to)) return new SaveStore.Manifest();
        String cf = SaveStore.canon(entry.from), ct = SaveStore.canon(entry.to);
        boolean fromFirst = cf.compareTo(ct) <= 0;
        try (SaveStore.Lock l1 = SaveStore.lock(fromFirst ? entry.from : entry.to);
                SaveStore.Lock l2 = SaveStore.lock(fromFirst ? entry.to : entry.from)) {
            if (SaveStore.pending(entry.from) || SaveStore.pending(entry.to)) {
                throw new IOException("save has an unfinished commit or restore: " + entry.titleId);
            }
            return copyPartsLocked(entry.from, entry.to);
        }
    }

    private static SaveStore.Manifest copyPartsLocked(File srcBase, File dstBase) throws IOException {
        SaveStore.Manifest summary = new SaveStore.Manifest();
        File srcDev = SaveStore.device(srcBase), dstDev = SaveStore.device(dstBase);
        if (srcBase.isDirectory()) summary.add(SaveStore.MAIN, copyAndVerifyPart(srcBase, dstBase));
        if (srcDev.isDirectory()) summary.add(SaveStore.DEVICE, copyAndVerifyPart(srcDev, dstDev));
        return summary;
    }

    private static SaveStore.Manifest copyAndVerifyPart(File srcPart, File dstPart) throws IOException {
        SaveStore.Manifest want = SaveStore.scan(srcPart);
        copyTreeNoOverwrite(srcPart, dstPart);
        SaveStore.Manifest got = SaveStore.scan(dstPart);
        verifyCopiedEntries(want, got);
        return want;
    }

    private static void verifyCopiedEntries(SaveStore.Manifest want, SaveStore.Manifest got) throws IOException {
        Map<String, String> dstLower = new java.util.HashMap<>();
        for (Map.Entry<String, String> e : got.entries.entrySet()) dstLower.put(e.getKey().toLowerCase(Locale.ROOT), e.getValue());
        for (Map.Entry<String, String> e : want.entries.entrySet()) {
            String key = e.getKey(), expected = e.getValue();
            String actual = got.entries.get(key);
            if (actual == null) actual = dstLower.get(key.toLowerCase(Locale.ROOT));
            if (actual == null) throw new IOException("copied save is missing " + key);
            if (!actual.equals(expected)) throw new IOException("copied save differs at " + key);
        }
    }

    private static void copyTreeNoOverwrite(File srcRoot, File dstRoot) throws IOException {
        ArrayDeque<Frame> stack = new ArrayDeque<>();
        stack.push(new Frame(srcRoot, dstRoot, 0));
        int visited = 0;
        while (!stack.isEmpty()) {
            if (++visited > MAX_TREE_NODES) throw new IOException("save folder exceeds node limit (" + MAX_TREE_NODES + ")");
            Frame cur = stack.pop();
            if (cur.depth > MAX_DEPTH) throw new IOException("save folder exceeds depth limit (" + MAX_DEPTH + ")");
            Path sp = cur.src.toPath();
            if (Files.isSymbolicLink(sp)) throw new IOException(cur.src + " is a symbolic link");
            if (Files.isDirectory(sp, LinkOption.NOFOLLOW_LINKS)) pushDirChildren(cur, stack);
            else if (Files.isRegularFile(sp, LinkOption.NOFOLLOW_LINKS) && !cur.dst.exists()) Files.copy(sp, cur.dst.toPath());
        }
    }

    private static void pushDirChildren(Frame cur, ArrayDeque<Frame> stack) throws IOException {
        if (!cur.dst.isDirectory() && !cur.dst.mkdirs()) throw new IOException("cannot create " + cur.dst);
        String[] names = cur.src.list();
        if (names == null) throw new IOException("cannot list " + cur.src);
        Arrays.sort(names);
        for (int i = names.length - 1; i >= 0; i--) {
            stack.push(new Frame(new File(cur.src, names[i]), new File(cur.dst, names[i]), cur.depth + 1));
        }
    }
}
