package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;

/**
 * JVM test harness for SavesRoot (no Android dependencies).
 * Run with -ea so every assertion is active at runtime.
 */
public final class SavesRootJvmTest {
    private static final String TID1 = "040074A01BF12000";
    private static final String TID2 = "0400486024DEC000";
    private static final String USER2 = "11111111111111112222222222222222";

    private SavesRootJvmTest() {}

    public static void main(String[] args) throws Exception {
        assert args.length == 1 : "need temp root";
        File root = new File(args[0]);
        if (!root.isDirectory() && !root.mkdirs()) throw new IOException("cannot mkdir " + root);
        testValidationAndTitleIds(root);
        testResolveAndStatus(root);
        testPlanCopies(root);
        testCopyAllAndPending(root);
        System.out.println("ok savesroot 4/4");
    }

    private static void testValidationAndTitleIds(File root) throws IOException {
        assert SavesRoot.validTitleId(TID1);
        assert SavesRoot.validTitleId("game_01-A");
        assert !SavesRoot.validTitleId(null);
        assert !SavesRoot.validTitleId("");
        assert !SavesRoot.validTitleId("../escape");
        assert !SavesRoot.validTitleId("a/b");
        assert !SavesRoot.validTitleId("with space");

        File appRoot = mkdir(new File(root, "app_root"));
        File appSaves = mkdir(new File(appRoot, "saves"));
        File appPacks = mkdir(new File(appRoot, "packs/nested"));
        File gameDir = mkdir(new File(root, "games/DonkeyKong"));
        File gameSub = mkdir(new File(gameDir, "base"));
        File extSaves = mkdir(new File(root, "ext_saves"));

        List<String> gdirs = Collections.singletonList(gameDir.getPath());
        assert SavesRoot.saveDir(extSaves, TID1).equals(new File(extSaves, TID1));
        assert SavesRoot.validateCandidate(extSaves, true, true, true, appRoot, gdirs) == SavesRoot.Validation.OK;
        assert SavesRoot.validateCandidate(extSaves, false, true, true, appRoot, gdirs) == SavesRoot.Validation.NOT_A_DIR;
        assert SavesRoot.validateCandidate(extSaves, true, false, true, appRoot, gdirs) == SavesRoot.Validation.NOT_WRITABLE;
        assert SavesRoot.validateCandidate(extSaves, true, true, false, appRoot, gdirs) == SavesRoot.Validation.NOT_WRITABLE;
        assert SavesRoot.validateCandidate(appSaves, true, true, true, appRoot, gdirs) == SavesRoot.Validation.IS_APP_SAVES;
        assert SavesRoot.validateCandidate(appRoot, true, true, true, appRoot, gdirs) == SavesRoot.Validation.INSIDE_APP_OTHER;
        assert SavesRoot.validateCandidate(appPacks, true, true, true, appRoot, gdirs) == SavesRoot.Validation.INSIDE_APP_OTHER;
        assert SavesRoot.validateCandidate(gameSub, true, true, true, appRoot, gdirs) == SavesRoot.Validation.INSIDE_GAME;
    }

    private static void testResolveAndStatus(File root) throws IOException {
        File appSave = new File(root, "app/saves/" + TID1);
        File oldDef = mkdir(new File(root, "legacy/saves/" + TID1));
        writeFile(new File(oldDef, "slot0.bin"), "legacy");
        File sharedRoot = new File(root, "shared_saves");
        File perGame = new File(root, "picked/" + TID1);

        assert SavesRoot.resolve(perGame.getPath(), sharedRoot.getPath(), TID1, appSave, oldDef, null).equals(perGame);
        assert SavesRoot.resolve(null, sharedRoot.getPath(), TID1, appSave, oldDef, null).equals(new File(sharedRoot, TID1));
        assert SavesRoot.resolve(null, null, TID1, appSave, oldDef, null).equals(oldDef);
        assert SavesRoot.resolve(null, null, TID1, appSave, oldDef, oldDef.getPath()).equals(appSave);

        assert SavesRoot.isUsingShared(null, sharedRoot.getPath());
        assert !SavesRoot.isUsingShared(perGame.getPath(), sharedRoot.getPath());
        assert !SavesRoot.isUsingShared(null, null);

        assert SavesRoot.isRootGone(sharedRoot.getPath(), false, true);
        assert !SavesRoot.isRootGone(sharedRoot.getPath(), true, true);
        assert !SavesRoot.isRootGone(sharedRoot.getPath(), false, false);
        assert !SavesRoot.isRootGone(null, false, true);
        assert SavesRoot.rootGoneText("Switch2Saves").contains("Switch2Saves");
    }

    private static void testPlanCopies(File root) throws IOException {
        File appSaves = mkdir(new File(root, "plan/app/saves"));
        File dstRoot = mkdir(new File(root, "plan/ext/saves"));

        File src1 = mkdir(new File(appSaves, TID1));
        writeFile(new File(src1, "sub/a.bin"), "save1");
        File src1User2 = mkdir(new File(appSaves, TID1 + "_user_" + USER2));
        writeFile(new File(src1User2, "b.bin"), "u2");

        File src2Picked = mkdir(new File(root, "plan/manual/" + TID2));
        writeFile(new File(src2Picked, "p.bin"), "picked");

        File src3TargetHas = mkdir(new File(appSaves, "0400000000000003"));
        writeFile(new File(src3TargetHas, "s.bin"), "src3");
        File dst3Existing = mkdir(new File(dstRoot, "0400000000000003"));
        writeFile(new File(dst3Existing, "e.bin"), "already");

        File src4DevOnly = new File(appSaves, "0400000000000004");
        writeFile(new File(SaveStore.device(src4DevOnly), "dev.bin"), "devonly");

        List<SavesRoot.GameEntry> games = Arrays.asList(
                new SavesRoot.GameEntry(TID1, src1, false),
                new SavesRoot.GameEntry(TID1, src1, false),
                new SavesRoot.GameEntry(TID2, src2Picked, true),
                new SavesRoot.GameEntry("0400000000000003", src3TargetHas, false),
                new SavesRoot.GameEntry("0400000000000004", src4DevOnly, false),
                new SavesRoot.GameEntry("0400000000000005", new File(appSaves, "0400000000000005"), false));
        List<SavesRoot.CopyEntry> plan = SavesRoot.planCopies(games, Arrays.asList(SavesRoot.FIRST_USER, USER2), dstRoot);
        assert plan.size() == 3 : "expected 3 planned entries, got " + plan.size();
        assert plan.get(0).from.equals(src1) && plan.get(0).to.equals(new File(dstRoot, TID1));
        assert plan.get(1).from.equals(src1User2) && plan.get(1).to.equals(new File(dstRoot, TID1 + "_user_" + USER2));
        assert plan.get(2).from.equals(src4DevOnly);
    }

    private static void testCopyAllAndPending(File root) throws IOException {
        File srcBase = mkdir(new File(root, "copy/src/" + TID1));
        writeFile(new File(srcBase, "slot0.bin"), "hello-main");
        writeFile(new File(srcBase, "nested/data.bin"), "nested-bytes");
        writeFile(new File(SaveStore.device(srcBase), "dev.bin"), "hello-dev");
        File dstBase = new File(root, "copy/dst/" + TID1);
        writeFile(new File(dstBase, "keep.txt"), "keep-me");

        SavesRoot.CopyEntry entry = new SavesRoot.CopyEntry(TID1, srcBase, dstBase);
        SavesRoot.CopyResult res = SavesRoot.copyAll(Collections.singletonList(entry));
        assert res.ok : "copyAll failed: " + res.error;
        assert res.entriesCopied == 1 && res.filesCopied == 3;
        assert readText(new File(dstBase, "slot0.bin")).equals("hello-main");
        assert readText(new File(dstBase, "nested/data.bin")).equals("nested-bytes");
        assert readText(new File(SaveStore.device(dstBase), "dev.bin")).equals("hello-dev");
        assert readText(new File(dstBase, "keep.txt")).equals("keep-me");
        assert readText(new File(srcBase, "slot0.bin")).equals("hello-main");

        File pendSrc = mkdir(new File(root, "copy/pend/" + TID2));
        writeFile(new File(pendSrc, "x.bin"), "x");
        writeFile(SaveStore.marker(pendSrc, 1), new File(root, "copy/pend/" + TID2 + ".restore").getPath());
        SavesRoot.CopyResult refused = SavesRoot.copyAll(Collections.singletonList(
                new SavesRoot.CopyEntry(TID2, pendSrc, new File(root, "copy/dst/" + TID2))));
        assert !refused.ok && refused.error != null;
    }

    private static File mkdir(File d) throws IOException {
        if (!d.isDirectory() && !d.mkdirs()) throw new IOException("mkdir failed: " + d);
        return d;
    }

    private static void writeFile(File f, String content) throws IOException {
        mkdir(f.getParentFile());
        Files.write(f.toPath(), content.getBytes(StandardCharsets.UTF_8));
    }

    private static String readText(File f) throws IOException {
        Path p = f.toPath();
        return new String(Files.readAllBytes(p), StandardCharsets.UTF_8);
    }
}
