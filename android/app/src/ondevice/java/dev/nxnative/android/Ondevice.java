package dev.nxnative.android;

import android.Manifest;
import android.app.AlertDialog;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Message;
import android.os.Messenger;
import android.os.RemoteException;
import android.os.SystemClock;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.util.List;
import java.util.Locale;

/**
 * Preparing a game on the phone. "+ Add game" (MainActivity) on a dump without a usable pack calls {@link #prepare}: the dump is checked (DumpCheck), a pack
 * beside it is checked against it (PackCheck: game build, shader library, rewriter) and what does not fit is redone, else the whole job runs; PackService runs it,
 * and this card shows it on the main screen while there is one: its state (needs preparing, preparing N of 22,852 shaders, paused and why, stopped with an error
 * and what to do), a progress bar, Pause / Resume / Retry, and Manage for stopped jobs. When the job is done the game goes into the game list
 * with its pack and the card goes away: Play is on the game's card.
 * <p>
 * The folder is picked with the Storage Access Framework's tree picker and turned into its /storage path (PathUtil); everything after that is read by path with All
 * files access, as the host does. The SAF picker is the familiar system UI and needs no path typed; reading through the SAF (DocumentFile / ContentResolver) instead
 * would be one binder call per file for a RomFS of 158,000 files, and the tools (CPython, the translator) need POSIX paths in any case.
 * <p>
 * Progress comes from the service over a bound Messenger while it runs, otherwise from job.json (read every second while the screen shows).
 */
final class Ondevice {
    static final int PICK_DUMP = 100, ASK_NOTIFY = 101;
    private static Panel panel;

    private Ondevice() {}

    /** The job's card is built for this Home but never added to it: it shows only in the job's sheet (sheet), opened by the game's tile or by itself when the job needs a tap (needsTap) */
    static void attach(MainActivity a) {
        if (panel != null) panel.detach();
        panel = new Panel(a);
    }

    /** Prepare the dump (MainActivity's Add game, a game card's Prepare again): checked off the main thread, then asked before anything is written */
    static void prepare(MainActivity a, File dump, boolean again) { prepare(a, dump, again, false); }

    /** start: no question first (ours: an import, MainActivity.imported) */
    static void prepare(MainActivity a, File dump, boolean again, boolean start) { if (panel != null && panel.a == a) panel.picked(dump, start, null, again); }

    static void prepareShaders(MainActivity a, File dump, boolean again) { prepare(a, dump, again); }

    private static final class PlayRequest {
        final Game game;
        final String runSave;
        final boolean confirmed;
        PlayRequest(Game game, String runSave, boolean confirmed) {
            this.game = game;
            this.runSave = runSave;
            this.confirmed = confirmed;
        }
    }

    /** Only Play can request a launch. A shader confirmation never authorizes a code rewrite. */
    static void prepareForPlay(MainActivity a, Game game, String runSave, boolean confirmed) {
        a.page(false);
        if (panel != null && panel.a == a)
            panel.picked(new File(game.gameDir), false, null, false, false, false, new PlayRequest(game, runSave, confirmed));
    }

    /** Shaders a delta update of this pack translates (the profile's manifest rows for the pack's older libraries, ShaderLibs.toTranslate), -1 when the manifest has none of them */
    static int deltaShaders(File packDir, String titleId) { return Pack.deltaShaders(packDir, titleId); }

    /** What making a pack's shaders does and takes, for Prepare's dialogs: an update of the changed ones when the manifest knows the pack's older library, else all of them */
    static String shadersText(File packDir, String titleId) {
        int n = deltaShaders(packDir, titleId);
        Profile p = Profile.of(titleId);
        if (n == 0) return Tx.s(R.string.prepare_shaders_up_to_date_nothing_2);
        if (n > 0 && p != null) return String.format(Locale.getDefault(), "Translating %,d new shaders (the other %,d are reused; %s, in the background).",
                n, p.shaderTotal - n, ShaderLibs.minutesText(n));
        return Tx.s(R.string.prepare_translating_shaders_from_your_dump) + (p != null ? ShaderLibs.minutesText(p.shaderTotal) : Tx.s(R.string.prepare_about_20_35_minutes)) + Tx.s(R.string.prepare_in_the_background);
    }

    private static final java.util.Set<String> autoTried = new java.util.HashSet<>();

    /**
     * A required delta can start once per process. A playable older library leaves the choice to the player.
     * Only the card's own pack is updated (card = true): never the pack Folders.packFor would pick
     * (a game added with another pack, e.g. the play app's beside the dump), never a whole job, never a job for another pack folder. Nothing starts, not even the quick
     * check, when Settings › App updates › Update shaders automatically is off (Prefs.autoShaderUpdate): the card says "Update available", the game's page updates them
     */
    static void autoUpdate(MainActivity a, File dump, File packDir, String titleId) { autoUpdate(a, dump, packDir, titleId, isDump(dump)); }
    /** isDump: whether dump is a dump Prepare can start from (isDump), worked out by the caller off the main thread (a .nup is opened to say: Home's check) */
    static void autoUpdate(MainActivity a, File dump, File packDir, String titleId, boolean isDump) {
        if (!Prefs.autoShaderUpdate(a)) return;
        if (panel == null || panel.a != a || panel.alive()) return;
        if (sampledKeep(a, dump, packDir, titleId, isDump)) return;   // the quick check first (below): the older library may stand as this version's; a difference goes on to the update as before
        if (!Pack.deltaAutomatic(packDir, titleId) || !autoTried.add(dump.getPath())) return;
        // the update is optional when the layer builds what the older library lacks (Pack.shaderUpdateOptional): the game's page offers it, nothing starts by itself
        if (Pack.shaderUpdateOptional(packDir, titleId, Prefs.layerEnv(a, titleId))) return;
        panel.picked(dump, true, packDir, false, true);
    }

    /** The checks wait in one process-wide line (SampleQueue), one at a time; a pack is keyed by its folder */
    private static final SampleQueue SAMPLES = new SampleQueue();
    private static final java.util.Map<String, SampleItem> sampleItems = new java.util.concurrent.ConcurrentHashMap<>();
    private static final Handler sampleUi = new Handler(Looper.getMainLooper());
    private static final long SAMPLE_BEAT_MS = 2000, SAMPLE_START_GRACE_MS = 15000, SAMPLE_PLAY_HOLD_MS = 20000;
    private static Context sampleCtx;
    private static long sampleStartedAt, sampleStartedWall, sampleNotBefore;   // (elapsedRealtime, wall clock, elapsedRealtime)
    private static boolean sampleSeen;          // the running check's marker was seen
    private static String sampleStopping;       // a stopped (or skipped) check whose process has not ended yet: nothing starts meanwhile
    private static String sampleHold = "";      // why the line waits now, for the card
    private static boolean sampleResuming;      // the running check goes on from an earlier run's translations (its work folder had a key when it started)

    /** What a queued check needs to start: the pack's game file, its pack folder, its title and the older library's version */
    private static final class SampleItem {
        final File dump, pack;
        final String titleId;
        SampleItem(File dump, File pack, String titleId) { this.dump = dump; this.pack = pack; this.titleId = titleId; }
    }

    /** The folder a pack's sampled-keep check works in (LayerService.sample): its marker says the check runs */
    static File sampleWork(File packDir) { return new File(packDir, "shaders/.sample-work"); }

    /** Whether the pack's check runs now or waits in the line (its card is the check's card, a shader update waits for the verdict) */
    static boolean sampling(File packDir) {
        return SAMPLES.active(packDir.getPath()) || knownRunning.contains(packDir.getPath()) || LayerPending.building(sampleWork(packDir), System.currentTimeMillis());
    }

    /** Whether any check runs or waits (the launcher's cards are rebuilt when {@link #sampleSignature} changes) */
    static boolean sampleAny() { return SAMPLES.any(); }

    /** Changes whenever a check starts, ends, is skipped or moves in the line */
    static String sampleSignature() { return SAMPLES.signature(); }

    /** A check card's words: the state line, the bar (0 to 1000) while it runs, a small line on why the line waits */
    static final class SampleView {
        final String text, detail;
        final int bar;
        final boolean running;
        SampleView(String text, String detail, int bar, boolean running) { this.text = text; this.detail = detail; this.bar = bar; this.running = running; }
    }

    /** The card of a pack in the line, null when its check neither runs nor waits */
    static SampleView sampleView(File packDir) {
        String key = packDir.getPath();
        if (SAMPLES.isRunning(key)) {
            SampleQueue.Progress p = sampleProgress(packDir);
            if (p == null) p = SampleQueue.parseSeedLine(LayerPending.lastLineWith(new File(sampleWork(packDir), "sample.log"), "seed "));
            return new SampleView(SampleQueue.runningText(p, sampleResuming), "", SampleQueue.bar(p), true);
        }
        int ahead = SAMPLES.ahead(key);
        if (ahead < 0) return null;
        File work = sampleWork(packDir);
        String held = SampleQueue.backoffText(SampleQueue.backoffLeft(SampleQueue.interruptedAt(work), System.currentTimeMillis()));
        return new SampleView(SampleQueue.waitingText(ahead, new File(work, SampleQueue.RESUME).isFile()), !held.isEmpty() ? held : ahead == 0 || SAMPLES.running() == null ? sampleHold : "", 0, false);
    }

    /** The pack's check's progress.json, null when there is none */
    private static SampleQueue.Progress sampleProgress(File packDir) {
        try { return SampleQueue.parse(new String(java.nio.file.Files.readAllBytes(new File(sampleWork(packDir), SampleQueue.PROGRESS).toPath()), java.nio.charset.StandardCharsets.UTF_8)); } catch (IOException | RuntimeException e) { return null; }
    }

    /** Which APK a skip record is of (SampleQueue.skipHolds): another build of the app asks again */
    private static String sampleApk() { return BuildConfig.VERSION_NAME + "-" + BuildConfig.NX_COMMIT; }

    /** A pack the player skipped, or whose check could not start: recorded on disk (SampleQueue.writeSkip), so it is not queued again by the next app start either */
    private static void recordSkip(File packDir, String why) {
        SampleQueue.Progress p = sampleProgress(packDir);
        SampleQueue.writeSkip(packDir, BuildConfig.NX_DMSH_VK_CHAIN, why, System.currentTimeMillis(), sampleApk(), p == null ? 0 : p.done, p == null ? 0 : p.total);
    }

    /**
     * Sampled keep (android/SHADERS.md "Sampled keep"): a pack that has an older library the host plays, of this APK's ABI and the profile's inputs, and its dump, is asked once
     * whether that library would be the same with the new tools: LayerService translates a random sample of its shaders and compares them with the library's entries; all the same
     * and the library becomes this version's (marker sampled-keep.json), any difference and nothing changes (the result file keeps it from being asked again) and the update goes on
     * the other ways (the delta with a manifest, else the layer). The pack joins the line ({@link SampleQueue}): one check at a time, never while a game, a Prepare job or a layer build
     * runs, only while the phone is calm and not in the app's first seconds; Play never waits for it. → true while the pack's check runs or waits (the other update waits for its
     * verdict), false when there is none to make (done, skipped, or given up)
     */
    static boolean sampledKeep(Context c, File dump, File packDir, String titleId) { return sampledKeep(c, dump, packDir, titleId, isDump(dump)); }
    static boolean sampledKeep(Context c, File dump, File packDir, String titleId, boolean isDump) {
        Profile p = Profile.of(titleId);
        if (p == null || !isDump) return false;
        if (new File(packDir, "shaders/" + ShaderLibs.KNOWN_DIR + BuildConfig.NX_DMSH_VK_CHAIN).isDirectory())   // a known-transition move a crash left half done: finished, or put back
            android.util.Log.i("nxnative", "sampled keep: known transition: " + (ShaderLibs.knownRecover(packDir, BuildConfig.NX_DMSH_VK_CHAIN, System.currentTimeMillis()) ? "a move left by a stop is finished" : ShaderLibs.knownWhy));
        File old = Pack.sampledKeepCandidate(packDir, titleId, Prefs.layerEnv(c, titleId));
        if (old == null) return false;
        String key = packDir.getPath();
        if (knownKeep(c, packDir, old)) return true;   // a known transition of the tools (vka_known_transitions.tsv): kept with no check, no card
        // a check's marker counts only while its process lives: a force-stopped app left one that would hold the pack as "checking" for minutes (LayerPending.building, own pid)
        if (LayerPending.selfPackage == null) LayerPending.selfPackage = c.getPackageName();
        if (LayerPending.building(sampleWork(packDir), System.currentTimeMillis()) && !SAMPLES.active(key)) return true;   // (a run of an earlier process of the app)
        if (SAMPLES.tried(key) || SAMPLES.cancelled(key)) return false;
        if (SampleQueue.skipped(packDir, BuildConfig.NX_DMSH_VK_CHAIN, sampleApk(), System.currentTimeMillis())) return false;   // (skipped, or given up, by an earlier start: for 7 days or until the APK changes)
        sampleItems.put(key, new SampleItem(dump, packDir, titleId));
        SAMPLES.enqueue(key);
        samplePump(c);
        return SAMPLES.active(key);
    }

    private static final java.util.Set<String> knownRunning = java.util.concurrent.ConcurrentHashMap.newKeySet(), knownTried = java.util.concurrent.ConcurrentHashMap.newKeySet();

    /**
     * The older library is one this APK's tools are known to make the same in effect (its header's VK chain is a row of dm/gfx/vk_android/vka_known_transitions.tsv for this chain,
     * BuildConfig.NX_KNOWN_FROM): it is moved in as this version's on a thread of its own (ShaderLibs.knownKeep: two renames and a header rewrite, no copy), with no sampled check and no card; once per pack
     * and process. → true while the copy runs (the card says "checking"; the other updates wait for it)
     */
    private static boolean knownKeep(Context c, File packDir, File old) {
        String key = packDir.getPath();
        if (knownRunning.contains(key)) return true;
        ShaderLibs.Header h = ShaderLibs.header(old);
        if (h == null || !ShaderLibs.knownTransition(BuildConfig.NX_KNOWN_FROM, h.vkChain) || !knownTried.add(key)) return false;
        knownRunning.add(key);
        Context app = c.getApplicationContext();
        new Thread(() -> {
            String took = null;
            try { took = ShaderLibs.knownKeep(packDir, old, BuildConfig.NX_DMSH_VK_CHAIN, BuildConfig.NX_DMSH_VK_ABI, BuildConfig.NX_DMSH_CHAIN, BuildConfig.NX_KNOWN_FROM, System.currentTimeMillis()); }
            finally { knownRunning.remove(key); }
            android.util.Log.i("nxnative", "sampled keep: known transition " + h.vkChain + " to " + BuildConfig.NX_DMSH_VK_CHAIN + (took != null ? ": library v-" + took + " moved in, no check" : ": not moved (" + ShaderLibs.knownWhy + "; the sampled check decides)"));
            if (took != null) sampleUi.post(() -> android.widget.Toast.makeText(app, SampleQueue.UP_TO_DATE, android.widget.Toast.LENGTH_SHORT).show());
        }, "nxknown").start();
        return true;
    }

    private static void samplePump(Context c) {
        sampleCtx = c.getApplicationContext();
        sampleUi.removeCallbacks(SAMPLE_RUN);
        if (!SAMPLES.any() && sampleStopping == null) return;
        try { sampleStep(sampleCtx); } catch (RuntimeException e) { android.util.Log.w("nxnative", "sampled keep queue: " + e); }
        sampleUi.postDelayed(SAMPLE_RUN, SAMPLE_BEAT_MS);
    }

    private static final Runnable SAMPLE_RUN = () -> samplePump(sampleCtx);

    private static boolean sampleAlive(SampleItem it) {
        return LayerPending.building(sampleWork(it.pack), System.currentTimeMillis()) || SystemClock.elapsedRealtime() - sampleStartedAt < SAMPLE_START_GRACE_MS;
    }

    /** One look at the line: finish a check that ended, stop one a game is to pass, or start the next when nothing holds it */
    private static void sampleStep(Context c) {
        boolean game = gameRunning(c);
        if (sampleStopping != null) {   // a stopped check's process ends first
            SampleItem it = sampleItems.get(sampleStopping);
            if (it != null && LayerPending.building(sampleWork(it.pack), System.currentTimeMillis())) return;
            sampleStopping = null;
        }
        String run = SAMPLES.running();
        if (run != null) {
            SampleItem it = sampleItems.get(run);
            if (game) { stopSample(c, SAMPLES.playTakesLead()); return; }   // (a game started another way: the check stops and waits at the front)
            if (it == null) { SAMPLES.ended(run); return; }
            if (LayerPending.building(sampleWork(it.pack), System.currentTimeMillis())) sampleSeen = true;
            if (sampleAlive(it)) return;
            sampleEnded(c, run, it);
            return;
        }
        boolean foreign = false;   // a run of an earlier process of the app still holds the packer
        for (SampleItem it : sampleItems.values()) foreign |= LayerPending.building(sampleWork(it.pack), System.currentTimeMillis());
        long sinceStart = SystemClock.uptimeMillis() - android.os.Process.getStartUptimeMillis();
        String why = SampleQueue.holdReason(sinceStart, game, foreign || sampleStopping != null || busyNow(), LayerWatch.backgroundCalm(c), SystemClock.elapsedRealtime(), sampleNotBefore);
        sampleHold = why == null ? "" : holdText(why);
        if (why != null) return;
        long now = System.currentTimeMillis();
        String key = SAMPLES.startNext(k -> {   // a check interrupted (Play, the app closed) waits BACKOFF_MS after it; the others of the line go on meanwhile
            SampleItem x = sampleItems.get(k);
            return x == null || SampleQueue.backoffLeft(SampleQueue.interruptedAt(sampleWork(x.pack)), now) == 0;
        });
        if (key == null) return;
        SampleItem it = sampleItems.get(key);
        File old = it == null ? null : Pack.sampledKeepCandidate(it.pack, it.titleId, Prefs.layerEnv(c, it.titleId));
        if (old == null) { SAMPLES.ended(key); return; }   // (the pack has a library of this version meanwhile, or the file is gone: nothing to check)
        startSample(c, key, it, old);
    }

    private static boolean busyNow() { return panel != null && panel.alive(); }

    private static String holdText(String why) {
        return why.equals("a game runs") ? "Waits for the game to end" : why.equals("the battery is low") ? "Waits for the battery" : why.equals("the packer is busy") ? "Waits for the other job" : "";
    }

    private static void startSample(Context c, String key, SampleItem it, File old) {
        File work = sampleWork(it.pack);
        work.mkdirs();
        new File(work, "progress.json").delete();
        new File(work, LayerService.REFUSED).delete();
        try {
            Intent i = new Intent(c, LayerService.class).putExtra(LayerService.EXTRA_GAME, it.titleId).putExtra(LayerService.EXTRA_ROOT, work.getPath())
                    .putExtra(LayerService.EXTRA_SAMPLE_OLD, old.getParentFile().getName().substring(2)).putExtra(LayerService.EXTRA_SAMPLE_PACK, it.pack.getPath())
                    .putExtra(LayerService.EXTRA_SAMPLE_DUMP, it.dump.getPath()).putExtra(LayerService.EXTRA_SAMPLE_VERSION, Pack.read(it.pack).version)
                    .putExtra(LayerService.EXTRA_SAMPLE_N, ShaderLibs.sampleSize(Prefs.layerEnv(c, it.titleId))).putExtra(LayerService.EXTRA_SAMPLE_FIRST, ShaderLibs.sampleFirst(Prefs.layerEnv(c, it.titleId))).putExtra(LayerWatch.EXTRA_PROCS, 1).putExtra(LayerWatch.EXTRA_WARM_OK, true);
            sampleStartedAt = SystemClock.elapsedRealtime();
            sampleStartedWall = System.currentTimeMillis();
            sampleSeen = false;
            sampleResuming = new File(work, SampleQueue.RESUME).isFile();
            c.startForegroundService(i);   // a foreground service (LayerService): a plain one is stopped a minute after the app leaves the screen and its process frozen mid-check
        } catch (IllegalStateException e) {   // (the app is in the background: the system refuses the service for now; not a failure of the check)
            SAMPLES.startFailed(key, false);
            sampleNotBefore = SystemClock.elapsedRealtime() + SampleQueue.RETRY_MS;
        } catch (IOException | RuntimeException e) {
            if (SAMPLES.startFailed(key, true)) recordSkip(it.pack, SampleQueue.FAILED);   // (given up: recorded, so the next app start does not try again either)
            sampleNotBefore = SystemClock.elapsedRealtime() + SampleQueue.RETRY_MS;
        }
    }

    /** The check's process is gone: it ran (its marker was seen, or it left a verdict) and is tried for this process; else it did not run: the lock or the phone refused it (no try) or it failed to start (a try) */
    private static void sampleEnded(Context c, String key, SampleItem it) {
        boolean verdict = Pack.libraryOf(it.pack) != null;
        File[] results = new File(it.pack, "shaders").listFiles((d, n) -> n.startsWith(".sample-") && n.endsWith(".json"));
        if (results != null) for (File r : results) verdict |= r.lastModified() >= sampleStartedWall - 2000;
        if (sampleSeen || verdict) {
            SAMPLES.ended(key);
            if (Pack.libraryOf(it.pack) != null) android.widget.Toast.makeText(c, SampleQueue.UP_TO_DATE, android.widget.Toast.LENGTH_SHORT).show();
            return;
        }
        String why = null;
        try { why = new String(java.nio.file.Files.readAllBytes(new File(sampleWork(it.pack), LayerService.REFUSED).toPath()), java.nio.charset.StandardCharsets.US_ASCII).trim(); } catch (IOException | RuntimeException e) { /* none: it never ran */ }
        if (SAMPLES.startFailed(key, why == null || !(why.equals("busy") || why.equals("calm")))) recordSkip(it.pack, SampleQueue.FAILED);
        sampleNotBefore = SystemClock.elapsedRealtime() + SampleQueue.RETRY_MS;
    }

    /** The running check is to stop at its next safe point (LayerService.EXTRA_STOP: the shader in hand), writing no verdict */
    private static void stopSample(Context c, String key) {
        if (key == null) return;
        sampleStopping = key;
        try { c.startService(new Intent(c, LayerService.class).putExtra(LayerService.EXTRA_STOP, true)); } catch (RuntimeException e) { /* the check ends by itself */ }
    }

    /**
     * The player starts a game (MainActivity.start): the running check stops and waits at the front of the line, the game starts without waiting, no check starts while it runs
     * (and for a few seconds before its process exists), and the line goes on by itself after it
     */
    static void playTakesLead(Context c) {
        sampleCtx = c.getApplicationContext();
        PackService.pauseForGame(sampleCtx);
        String key = SAMPLES.playTakesLead();
        sampleNotBefore = SystemClock.elapsedRealtime() + SAMPLE_PLAY_HOLD_MS;
        if (key != null) stopSample(sampleCtx, key);
        if (SAMPLES.any()) samplePump(sampleCtx);
    }

    /** Whether the player's skip (or a give-up) of this pack's check still holds: 7 days or until the APK changes (the game's page offers Check again) */
    static boolean sampleSkipHolds(File packDir) { return SampleQueue.skipped(packDir, BuildConfig.NX_DMSH_VK_CHAIN, sampleApk(), System.currentTimeMillis()); }

    /** Lifts the skip record and puts the pack in the line again (what the check translated before stays: it resumes) */
    static void sampleAgain(Context c, File dump, File packDir, String titleId) {
        SampleQueue.skipFile(packDir, BuildConfig.NX_DMSH_VK_CHAIN).delete();
        sampledKeep(c, dump, packDir, titleId);
    }

    /**
     * The player skips this pack's check: it leaves the line, and a record on disk (shaders/.sample-skip-&lt;V&gt;.json) keeps it out for 7 days or until the APK or the tools
     * change; the others go on. What it translated so far stays for a later run (shader_sample.py resume)
     */
    static void sampleSkip(Context c, File packDir) {
        String key = packDir.getPath();
        recordSkip(packDir, SampleQueue.SKIPPED);
        if (SAMPLES.cancel(key)) stopSample(c.getApplicationContext(), key);
        sampleCtx = c.getApplicationContext();
        samplePump(sampleCtx);
    }

    /**
     * A code update the user need not ask for: when the pack is this app's own (ownPack) and its code key no longer matches because the app's tools changed
     * (a profile's patches.py, the rewriter), its code is rewritten in the background, as Prepare again would, keeping the shaders. Only with the dump there
     * (the card's check found no problem with it), its build one the profile knows (checked by picked: a build mismatch stops it), and no game or other job
     * running; once per dump per app process. The rewrite goes through the job's staging and swap, so a stopped update never leaves new code beside old tables
     */
    static boolean autoCodeUpdate(MainActivity a, File dump, File packDir) {
        if (panel == null || panel.a != a || panel.alive() || gameRunning(a) || !autoTried.add("code:" + dump.getPath())) return false;
        panel.picked(dump, true, packDir, true, true);
        return true;
    }

    /** Whether the background code update of this dump was started in this process already (autoCodeUpdate tries once): the card then offers a tap to retry instead of waiting for ever */
    static boolean codeUpdateTried(File dump) { return autoTried.contains("code:" + dump.getPath()); }

    /**
     * Whether this app made the pack, so the launcher may update its code by itself: its pack.tsv's made_by row (written by the phone's pack step), else, for a pack
     * made before that row, the job beside the dump that says it made this pack folder (job.json own_pack). Without either, the pack is treated as other tools'.
     * Reads files: call it off the main thread
     */
    static boolean ownPack(File dump, File packDir, String titleId) {
        try {
            if (Pack.read(packDir).madeByApp()) return true;
            File jf = Job.fileOf(DumpCheck.workOf(dump, titleId));
            if (!jf.isFile()) return false;
            Job j = Job.read(jf);
            return j.ownsPack() && GameList.samePath(j.pack().getPath(), packDir.getPath());
        } catch (IOException | RuntimeException e) {
            return false;
        }
    }

    /** Whether a game runs now (the :game process): Prepare pauses and the background code update waits for it */
    static boolean gameRunning(Context c) {
        android.app.ActivityManager am = (android.app.ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
        List<android.app.ActivityManager.RunningAppProcessInfo> ps = am == null ? null : am.getRunningAppProcesses();
        if (ps != null) for (android.app.ActivityManager.RunningAppProcessInfo p : ps) if (p.processName.endsWith(":game")) return true;
        return false;
    }

    /** Whether a job (any game's) runs now, so a background shader update of another card waits for it (autoUpdate starts none while one is alive) */
    static boolean busy(MainActivity a) { return panel != null && panel.a == a && panel.alive(); }

    /** The shader update job of this game's card (its dump and pack): the card's job when it has one, else the remembered job.json; null when none is for this game */
    static Job cardJob(MainActivity a, Game g) {
        Job j = panel != null && panel.a == a ? panel.job : null;
        if (j == null) {
            File f = Job.remembered(a);
            try { j = f != null && f.isFile() ? Job.read(f) : null; } catch (IOException e) { j = null; }
        }
        return j != null && GameList.samePath(g.gameDir, j.dump().getPath()) && GameList.samePath(g.packDir, j.pack().getPath()) ? j : null;
    }

    /** Whether a folder or .nup is a dump Prepare can start from: an update, or a base game with its code and RomFS (Pack.isDump; DumpCheck checks it fully) */
    static boolean isDump(File dir) { return Pack.isDump(dir); }
    static void survey(MainActivity a, Game game) {
        survey(a, new File(game.gameDir), game.titleId, game.name);
    }

    static void survey(MainActivity a, File dump, String title, String name) {
        class SurveyConnection implements ServiceConnection {
            private boolean bound;

            void start() {
                bound = a.bindService(new Intent(a, PackService.class), this, Context.BIND_AUTO_CREATE);
                if (!bound) done(false, Tx.s(R.string.prepare_survey_busy));
                else android.widget.Toast.makeText(a, Tx.s(R.string.prepare_survey_running), android.widget.Toast.LENGTH_SHORT).show();
            }

            private void done(boolean success, String detail) {
                if (bound) { bound = false; a.unbindService(this); }
                if (a.isFinishing() || a.isDestroyed()) return;
                Ui.explain(a, Tx.s(success ? R.string.prepare_survey_done : R.string.prepare_survey_failed),
                        success ? Tx.s(R.string.prepare_survey_profile_build) : "", detail)
                        .setPositiveButton(android.R.string.ok, null).show();
            }

            @Override public void onServiceConnected(ComponentName service, IBinder binder) {
                Message request = Message.obtain(null, PackService.MSG_SURVEY);
                request.replyTo = new Messenger(new Handler(Looper.getMainLooper(), response -> {
                    if (response.what != PackService.MSG_SURVEY) return false;
                    Bundle result = response.getData();
                    done(result.getBoolean("success"), result.getString("detail"));
                    return true;
                }));
                Bundle args = new Bundle();
                args.putString("dump", dump.getPath());
                args.putString("title", title);
                args.putString("name", name);
                request.setData(args);
                try { new Messenger(binder).send(request); }
                catch (RemoteException e) { done(false, e.getMessage()); }
            }

            @Override public void onServiceDisconnected(ComponentName name) { done(false, Tx.s(R.string.prepare_survey_busy)); }
            @Override public void onBindingDied(ComponentName name) { onServiceDisconnected(name); }
            @Override public void onNullBinding(ComponentName name) { onServiceDisconnected(name); }
        }
        new SurveyConnection().start();
    }
    static void resume(MainActivity a) { if (panel != null && panel.a == a) panel.resume(); }

    static void stopped(MainActivity a) { if (panel != null && panel.a == a) panel.flow.cancel(); }

    static void pause(MainActivity a) { if (panel != null && panel.a == a) panel.pause(); }

    /** Whether a Prepare job is shown now (its game's tile carries the ring; the card itself is only in the sheet) */
    static boolean showing() { return panel != null && panel.view.getVisibility() == View.VISIBLE; }
    /** The job's own Manage sheet (Forget, the deletes), from Files and setup while the job is visible */
    static void manageJob(MainActivity a) { if (panel != null && panel.a == a) panel.manage(); }
    /** The progress of the job the card shows, 0..1, or -1 when no card shows (a tile's ring; MainActivity.workTick) */
    static float progress() {
        Job j = panel != null && panel.view.getVisibility() == View.VISIBLE ? panel.job : null;
        return j == null ? -1f : (float) j.overall();
    }

    /** The tile ring's states (MainActivity.workTick): the job runs, waits to start (the ring goes round), is paused (heat, battery, the user), failed, or done */
    static final int TILE_RUNNING = 0, TILE_QUEUED = 1, TILE_PAUSED = 2, TILE_FAILED = 3, TILE_DONE = 4;

    /** Which state the job's tile shows: from the job's own state, never from the words */
    static int tileState() {
        Job j = panel != null && panel.view.getVisibility() == View.VISIBLE ? panel.job : null;
        if (j == null) return TILE_RUNNING;
        String st = j.state();
        boolean alive = panel.alive();
        if ("failed".equals(st)) return TILE_FAILED;
        if ("done".equals(st)) return TILE_DONE;
        if ("paused".equals(st) && !alive) return TILE_PAUSED;
        if ("pending".equals(st) || !alive && "running".equals(st)) return TILE_QUEUED;
        return TILE_RUNNING;
    }

    /** What the job is doing, in words (the card's state line) */
    static String progressLine() { return panel == null ? "" : panel.status.getText().toString(); }

    /** The job's game name */
    static String jobName() { return panel != null && panel.job != null ? panel.job.name() : ""; }

    /** The job's dump folder or .nup (a tile of a game not listed yet loads its picture from it), or null */
    static File jobDump() { return panel != null && panel.job != null ? panel.job.dump() : null; }

    private static android.app.AlertDialog sheetDialog;

    /** Whether the job's sheet is open (the list must not take its card away) */
    static boolean sheetShowing() { return sheetDialog != null && sheetDialog.isShowing(); }

    static void closeSheet() { if (sheetDialog != null && sheetDialog.isShowing()) sheetDialog.dismiss(); }

    /** The progress card in a sheet over Home, the only place the card is shown: a game's tile that is being prepared opens it (Pause, Retry, Play, Manage and the rest of what the card has) */
    static void sheet(MainActivity a) {
        if (panel == null || panel.a != a || panel.view.getVisibility() != View.VISIBLE) return;
        closeSheet();
        View v = panel.view;
        for (View x : new View[] {v, panel.actions, panel.close})
            if (x.getParent() instanceof ViewGroup) ((ViewGroup) x.getParent()).removeView(x);
        // One rounded sheet at the bottom over Home: the job (game, one progress bar, the step in words, details smaller below) scrolls, and its buttons (Pause / Resume /
        // Retry, Play, Back to Home) stay in sight under it however short the screen is. A tap outside, Back (B on a controller) or Back to Home closes it; the job keeps running behind it
        LinearLayout box = Ui.card(a);
        android.widget.ScrollView sv = new android.widget.ScrollView(a);
        sv.setFocusable(false);   // focus stays on the actions, even when the progress report overflows
        sv.addView(v);
        box.addView(sv, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        Ui.add(box, panel.actions, 12);
        android.content.res.Configuration cf = a.getResources().getConfiguration();
        if (cf.screenWidthDp > cf.screenHeightDp) {   // a wide screen is short: one row of buttons
            LinearLayout.LayoutParams lp = Ui.weight();
            lp.setMarginEnd(Ui.dp(a, 10));
            panel.buttons.addView(panel.close, 0, lp);
        } else Ui.add(box, panel.close, 8);
        sheetDialog = new PadFocus.Builder(a).setView(box).create();
        sheetDialog.setCanceledOnTouchOutside(true);
        Panel owner = panel;
        sheetDialog.setOnDismissListener(d -> {
            if (d == sheetDialog) owner.flow.cancel();
            sv.removeAllViews();
            box.removeAllViews();
        });
        android.view.Window w = sheetDialog.getWindow();
        if (w != null) {
            w.setBackgroundDrawable(new android.graphics.drawable.ColorDrawable(0));   // box brings its own rounded corners
            w.setGravity(android.view.Gravity.BOTTOM);
        }
        sheetDialog.show();
    }

    /** Whether the progress card shows this game (its dump and pack): its card in the list is then the progress card, one card per game */
    static boolean shows(Game g) {
        Job j = panel != null && panel.view.getVisibility() == View.VISIBLE ? panel.job : null;
        return j != null && GameList.samePath(g.gameDir, j.dump().getPath()) && GameList.samePath(g.packDir, j.pack().getPath());
    }

    /** Android's answer to the notification question (MainActivity.onRequestPermissionsResult), yes or no: a Prepare whose start was lost as the question came up starts now */
    static void permissionResult(MainActivity a, int request) { if (request == ASK_NOTIFY && panel != null && panel.a == a) panel.startAgain("the notification question answered"); }

    static boolean activityResult(MainActivity a, int request, int result, Intent data) {
        if (request != PICK_DUMP) return false;
        if (result != MainActivity.RESULT_OK || data == null || data.getData() == null || panel == null || panel.a != a) return true;
        String path = PathUtil.treeToPath(data.getData());
        if (path == null) a.error(Tx.s(R.string.err_folder_not_on_storage, data.getData()));
        else panel.picked(new File(path), false, null);
        return true;
    }

    /** adb: am start -n dev.nxnative.android/.MainActivity (play app: dev.nxnative.android.play/dev.nxnative.android.MainActivity) --es ondevice_dump <dump folder> [--ez ondevice_start true] [--ez ondevice_pause true] [--ez ondevice_go_on true]
     *  [--es ondevice_pack <pack folder>] [--ez show_when_locked true] (TESTING.md). ondevice_pack: the job writes its pack there instead of the app's
     *  packs/<id> (AppStorage.pack), and a pack already there or beside the dump is not adopted (agents' test runs: <work>/ondevice/test-pack, so the user's pack is never written) */
    static void fromIntent(MainActivity a, Intent i) {
        if (panel != null && panel.a != a) return;   // a panel of an activity gone (the launcher was recreated on its Settings page)
        // Tests over adb on a locked phone: the launcher shows over the lock screen (it stays locked; only this screen shows), so its screen can be checked and captured
        if (i.getBooleanExtra("show_when_locked", false)) { a.setShowWhenLocked(true); a.setTurnScreenOn(true); a.getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON); }
        String dump = i.getStringExtra("ondevice_dump");
        String pack = i.getStringExtra("ondevice_pack");
        if (dump != null && panel != null) panel.picked(new File(dump), i.getBooleanExtra("ondevice_start", false), pack == null ? null : new File(pack));
        if (i.getBooleanExtra("ondevice_pause", false) && panel != null) panel.pauseJob("adb");
        if (i.getBooleanExtra("ondevice_go_on", false) && panel != null) panel.goOnAnyway("adb");
    }

    /**
     * The Prepare jobs whose start was sent as Android's notification question came up (Panel.startService), each with its state and its job file's save time (Job.updated)
     * then, and how many times it was sent again. Each one stays outstanding until the service shows that it has the job: the job file was saved after the start was sent
     * (PackService saves it as "queued" when it takes a start, then as it runs; a pause, a failure or the player's own change also saves it). A job whose file is gone is
     * dropped too. A state saved before the start ("queued" from an earlier start) is no sign: the service may have stopped since.
     * Every outstanding job is sent again at each resume and at the answer (Panel.startAgain), so a second start before the answer does not replace the first one, and a start
     * that was lost after the answer goes out again. The service takes a start for a job it has queued already only once (PackService.onStartCommand), and saves no job file
     * then; so a job sent again MAX_SENT times with no new save is dropped: the service has it, or did not take it and the player can still start it. Kept in a small file in
     * the app's files folder, so a launcher made again (a rotation, a process the system ended) still has them. Plain Java (test_android_prepare_start.py runs it on the JVM
     * with a fake job state)
     */
    static final class StartAwaited {
        static final int MAX_SENT = 5;   // sends again with no sign that the service took the start, then it is dropped
        private final File store;
        private final java.util.LinkedHashMap<String, String> jobs = new java.util.LinkedHashMap<>();   // job file path -> "state\tupdated" when the start was sent
        private final java.util.HashMap<String, Integer> sent = new java.util.HashMap<>();   // job file path -> times sent again

        StartAwaited(File store) {
            this.store = store;
            try {
                for (String l : java.nio.file.Files.readAllLines(store.toPath(), java.nio.charset.StandardCharsets.UTF_8)) {
                    String[] f = l.split("\t", 4);   // state, updated, times sent again, path (a file of an older app has no count: 0)
                    boolean counted = f.length == 4 && f[2].matches("[0-9]{1,9}");
                    String path = counted ? f[3] : f.length == 4 ? f[2] + "\t" + f[3] : f.length == 3 ? f[2] : "";
                    if (f.length >= 3 && !f[0].isEmpty() && !f[1].isEmpty() && !path.isEmpty()) { jobs.put(path, key(f[0], f[1])); sent.put(path, counted ? Integer.parseInt(f[2]) : 0); }
                }
            } catch (IOException e) { /* none yet, or unreadable: nothing outstanding */ }
        }

        /** The job file's state and save time as one value (again's key) */
        static String key(String state, long updated) { return key(state, String.valueOf(updated)); }

        private static String key(String state, String updated) { return state + "\t" + updated; }

        /** The key to keep for a start about to be sent for the job at path: its job file's own (now, as in again), read just before the start. The launcher's copy of the job
         *  (state, updated) is used only when the file cannot be read: the copy can be older than the file (a progress save the service did not tell the launcher of) */
        static String keyNow(String path, java.util.function.Function<String, String> now, String state, long updated) {
            String k = now.apply(path);
            return k != null ? k : key(state, updated);
        }

        /** A start sent for the job at path, with key(state, updated) of its job file then (keyNow) */
        void add(String path, String key) { jobs.put(path, key); sent.put(path, 0); save(); }

        java.util.Set<String> paths() { return java.util.Collections.unmodifiableSet(jobs.keySet()); }

        /** How many times the job at path was sent again (0 when it is not outstanding) */
        int sent(String path) { return sent.getOrDefault(path, 0); }

        /** The jobs to start again, path -> state, each counted as sent once more (now: a job's key(state, updated) now, null when it cannot be read). The others are dropped:
         *  their job file was saved since the start (the service took it, or the job moved on) or is gone, or they were sent again MAX_SENT times */
        java.util.Map<String, String> again(java.util.function.Function<String, String> now) {
            java.util.Map<String, String> out = new java.util.LinkedHashMap<>();
            boolean changed = false;
            for (java.util.Iterator<java.util.Map.Entry<String, String>> it = jobs.entrySet().iterator(); it.hasNext(); ) {
                java.util.Map.Entry<String, String> e = it.next();
                String k = now.apply(e.getKey());
                int n = sent(e.getKey());
                boolean taken = k == null || !k.equals(e.getValue());
                if (!taken && n >= MAX_SENT) android.util.Log.w("nxpack", "Prepare: the start was sent again " + n + " times with no new save of the job file: no more (" + e.getKey() + ")");
                if (taken || n >= MAX_SENT) { it.remove(); sent.remove(e.getKey()); }
                else { out.put(e.getKey(), k.substring(0, k.indexOf('\t'))); sent.put(e.getKey(), n + 1); }
                changed = true;
            }
            if (changed) save();
            return out;
        }

        private void save() {
            if (jobs.isEmpty()) { if (store.exists() && !store.delete()) android.util.Log.w("nxpack", "Prepare: cannot delete " + store); return; }
            StringBuilder b = new StringBuilder();
            for (java.util.Map.Entry<String, String> e : jobs.entrySet()) b.append(e.getValue()).append('\t').append(sent(e.getKey())).append('\t').append(e.getKey()).append('\n');
            File tmp = new File(store.getPath() + ".tmp");
            try {
                java.nio.file.Files.write(tmp.toPath(), b.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8));
                java.nio.file.Files.move(tmp.toPath(), store.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING, java.nio.file.StandardCopyOption.ATOMIC_MOVE);
            } catch (IOException e) { android.util.Log.w("nxpack", "Prepare: saving the jobs whose start is awaited", e); }
        }
    }

    private static final class Panel implements ServiceConnection {
        final MainActivity a;
        final LinearLayout view, card, actions, buttons;
        final TextView head, title, status, detail, tile;
        final ProgressBar bar;
        final Button go, goOn, anyway, update, skip, close, manageJob;
        final Ui.Details why;   // a failed job's technical part (the tool's error, the folders, the logs), closed by default
        final Ui.Action play;
        final TextView big, percent;   // the time left or the state in a few words, and the share done
        final TextView[] stepMark = new TextView[Job.STEPS.length], stepName = new TextView[Job.STEPS.length], stepCount = new TextView[Job.STEPS.length];
        final LinearLayout steps;
        /** The job (file and creation time) whose game this app put into the list ("added" in the ondevice prefs): once per job, so a game the user removed stays removed */
        static String addedKey(Job j) { return j.file.getPath() + "@" + j.created(); }
        final Handler h = new Handler(Looper.getMainLooper());
        final Messenger client = new Messenger(new Handler(Looper.getMainLooper(), this::onMessage));
        Messenger service;
        boolean bound, resumed;
        long resumedAt;
        Job job;
        private String placedFor;   // which job (dump and pack) the list was last built for
        private String metaLine;   // the game's version and publisher from its .nup, shown before the state
        private long gamePausedResumedAt = -1;
        boolean jobAlive;   // the service said its worker runs this job

        Panel(MainActivity a) {
            this.a = a;
            awaited = new StartAwaited(new File(a.getFilesDir(), "prepare_start_awaited.tsv"));
            view = new LinearLayout(a);   // the sheet (Ondevice.sheet) brings the card's edge and padding
            view.setOrientation(LinearLayout.VERTICAL);
            card = view;   // what scrolls: the heading, state and progress
            actions = new LinearLayout(a);   // what stays under it: the buttons
            actions.setOrientation(LinearLayout.VERTICAL);
            close = Ui.button(a, Tx.s(R.string.work_back), Ui.Kind.QUIET, v -> closeSheet());
            LinearLayout top = Ui.row(a);
            top.setGravity(android.view.Gravity.TOP);
            tile = Ui.tile(a, "", 52);
            top.addView(tile);
            head = Ui.text(a, "", 17, R.color.bn_text, 700);
            head.setMaxLines(2);
            head.setEllipsize(android.text.TextUtils.TruncateAt.END);
            title = Ui.small(a, "");
            LinearLayout tc = new LinearLayout(a);   // in a column of its own, as the game cards: a bare TextView with weight kept its first (one-line) height
            tc.setOrientation(LinearLayout.VERTICAL);
            tc.setPadding(dp(14), 0, dp(4), 0);
            tc.addView(head);
            tc.addView(title);
            top.addView(tc, Ui.weight());
            card.addView(top);
            LinearLayout line = Ui.row(a);
            big = Ui.text(a, "", 20, R.color.bn_text, 800);
            line.addView(big, Ui.weight());
            percent = Ui.text(a, "", 15, R.color.bn_text_2, 700);
            line.addView(percent);
            Ui.add(card, line, 14);
            status = Ui.small(a, "");
            status.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);   // what the job does, said when it changes (step, pause, stop)
            bar = Ui.progress(a);
            bar.setMax(1000);
            Ui.add(card, bar, 8);
            Ui.add(card, status, 8);
            steps = new LinearLayout(a);
            steps.setOrientation(LinearLayout.VERTICAL);
            int[] names = {R.string.step_check, R.string.step_code, R.string.step_find, R.string.step_shaders, R.string.step_finish};   // Job.STEPS, for the player
            for (int k = 0; k < Job.STEPS.length; k++) {
                LinearLayout r = Ui.row(a);
                stepMark[k] = Ui.text(a, "", 14, R.color.bn_text_2, 800);
                r.addView(stepMark[k], new LinearLayout.LayoutParams(dp(24), ViewGroup.LayoutParams.WRAP_CONTENT));
                stepName[k] = Ui.text(a, Tx.s(names[k]), 14, R.color.bn_text_2, 600);
                r.addView(stepName[k], Ui.weight());
                stepCount[k] = Ui.small(a, "");
                r.addView(stepCount[k]);
                Ui.add(steps, r, k == 0 ? 0 : 5);
            }
            Ui.add(card, steps, 12);
            detail = Ui.small(a, "");
            detail.setTextSize(12);
            Ui.add(card, detail, 8);
            why = Ui.details(a, "");
            Ui.add(card, why, 4);
            // A stopped job may have no game page yet. Open its controls in front of this sheet.
            manageJob = Ui.button(a, Tx.s(R.string.prepare_manage), Ui.Kind.QUIET, v -> manage());
            Ui.add(card, manageJob, 8, Ui.wrap());
            go = Ui.button(a, "", Ui.Kind.TONAL, v -> goOrPause());
            go.setPadding(dp(12), 0, dp(12), 0);   // "Prepare again" fits half a narrow card
            go.setMinHeight(dp(56));
            go.setMinimumHeight(dp(56));
            play = Ui.action(a, R.drawable.ic_play, Tx.s(R.string.common_play), Ui.Kind.PRIMARY, v -> play());
            buttons = Ui.pair(a, go, play);
            Ui.add(actions, buttons, 0);
            // a heat pause (PackPolicy): the phone may report heat it does not have (a thermal HAL that says SEVERE on a cool handheld, GitHub #38)
            goOn = Ui.button(a, Tx.s(R.string.prepare_go_on_anyway), Ui.Kind.SOFT, v -> goOnAnyway("launcher"));
            goOn.setVisibility(View.GONE);
            Ui.add(actions, goOn, 8);
            // a failed job whose check can be relaxed (PrepareText.FIX_ANYWAY): asked first, with what may go wrong
            anyway = Ui.button(a, Tx.s(R.string.prepare_try_anyway), Ui.Kind.SOFT, v -> tryAnyway());
            anyway.setVisibility(View.GONE);
            Ui.add(actions, anyway, 8);
            // a whole Prepare of a game the layer covers that stopped in its shader translation: finish with the code only and play (canSkip)
            skip = Ui.button(a, PrepareText.SKIP_SHADERS(), Ui.Kind.SOFT, v -> { if (canSkip(job)) skipShaders(job); });
            skip.setVisibility(View.GONE);
            Ui.add(actions, skip, 8);
            // a failed job that this app build cannot finish (PrepareText.FIX_UPDATE): the release app's updater, where it has one
            update = Ui.button(a, Tx.s(R.string.common_check_for_updates), Ui.Kind.SOFT, v -> {
                // ReleasePage lives in the activity window, below this dialog.
                closeSheet();
                Updater.checkNow(a);
            });
            update.setVisibility(View.GONE);
            Ui.add(actions, update, 8);
            load();
            show();
        }

        int dp(int v) { return Math.round(v * a.getResources().getDisplayMetrics().density); }

        void detach() {
            flow.cancel();
            keepScreen(false);
            pause();
        }

        /** Settings › Keep the screen on while preparing: the window's FLAG_KEEP_SCREEN_ON while the job runs (or waits to go on by itself) and Home shows its card */
        private boolean screenKept;
        void keepScreen(boolean on) {
            if (on == screenKept) return;
            screenKept = on;
            if (on) a.getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            else a.getWindow().clearFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            android.util.Log.i("nxpack", "keep screen on while preparing: " + (on ? "on" : "off"));
        }

        void resume() {
            resumed = true;
            resumedAt = SystemClock.elapsedRealtime();
            if (!bound) bound = a.bindService(new Intent(a, PackService.class), this, 0);   // 0: only while the service runs; never starts it
            tick();
            startAgain("the launcher is back");
            if (askPending) askNotify();   // the question pause() dropped before it was asked
        }

        void pause() {
            resumed = false;
            h.removeCallbacksAndMessages(null);
            if (bound) {
                if (service != null) {
                    Message m = Message.obtain(null, PackService.MSG_UNREGISTER);
                    m.replyTo = client;
                    try { service.send(m); } catch (RemoteException e) { /* gone */ }
                }
                a.unbindService(this);
                bound = false;
                service = null;
                jobAlive = false;
            }
        }

        /** Every second while shown: job.json when the service is not telling us */
        void tick() {
            if (!resumed) return;
            if (service == null || !jobAlive) load();
            addQueuedCompletions();
            show();
            maybeResumeAfterGame();
            h.postDelayed(this::tick, 1000);
        }

        private void maybeResumeAfterGame() {
            if (!resumed || job == null) return;
            if (!"paused".equals(job.state()) || !"game".equals(job.reason())) { gamePausedResumedAt = -1; return; }
            if (alive() || gameRunning(a) || Profile.missing(job.titleId(), job.name()) != null) return;
            if (!android.os.Environment.isExternalStorageManager() && !CopyPlan.inApp(AppStorage.root(a), job.dump().getPath())) return;
            long u = job.updated();
            if (u == gamePausedResumedAt) return;
            gamePausedResumedAt = u;
            startService(job);
        }

        void load() {
            File f = Job.remembered(a);
            if (f == null || !f.isFile()) { job = null; return; }
            try {
                job = Job.read(f);
            } catch (IOException e) {
                // being renamed over, or damaged: keep the last one
            }
        }

        @Override public void onServiceConnected(ComponentName n, IBinder b) {
            service = new Messenger(b);
            Message m = Message.obtain(null, PackService.MSG_REGISTER);
            m.replyTo = client;
            try { service.send(m); } catch (RemoteException e) { service = null; }
        }

        @Override public void onServiceDisconnected(ComponentName n) {   // the :pack process died
            service = null;
            jobAlive = false;
            show();
        }

        @Override public void onBindingDied(ComponentName n) {
            service = null;
            jobAlive = false;
            if (bound) { a.unbindService(this); bound = false; }
            if (resumed) bound = a.bindService(new Intent(a, PackService.class), this, 0);
        }

        boolean onMessage(Message m) {
            if (m.what != PackService.MSG_STATE) return false;
            Bundle d = m.getData();
            Job j = Job.of(new File(d.getString("file", "")), d.getString("job", "{}"));
            if (j != null) job = j;
            jobAlive = d.getBoolean("alive");
            show();
            return true;
        }

        /** Whether the service's worker is running the job now (or may be: just resumed, the binding not yet answered) */
        boolean alive() { return jobAlive || (service == null && SystemClock.elapsedRealtime() - resumedAt < 2500 && job != null && "running".equals(job.state())); }

        private String needSeen;   // the last "needs a tap" kind of the job shown (null: none); needBase: a job has been shown already, so a change is news
        private boolean needBase;

        /**
         * What the job waits on the player for, in its state and never its words: it failed (Retry, Try anyway, Skip, Check for updates) or a heat pause asks Go on anyway.
         * A running or deliberately paused job needs nothing: the tile's ring is enough
         */
        static String needsTap(Job j, boolean alive) {
            String st = j.state();
            if ("failed".equals(st)) return "failed";
            if (alive && j.canGoOn()) return "goon";
            return null;
        }

        /** A job that newly needs a tap while Home shows opens its sheet by itself (once per change; a job already waiting when Home was built does not, its tile shows the ring) */
        private void autoSheet(String need) {
            boolean news = needBase && need != null && !need.equals(needSeen);
            needSeen = need;
            needBase = true;
            if (news && resumed && !sheetShowing()) sheet(a);
        }

        void show() {
            boolean alive = job != null && alive();
            boolean ready = job != null && ready(job);
            // A finished job: its game goes into the list with its pack (once), and the card goes: Play is on the game's card
            if (ready && !alive && !addedKey(job).equals(Prefs.open(a, "ondevice").getString("added", ""))) addGame(job);
            boolean was = view.getVisibility() == View.VISIBLE;
            if (job == null || "failed".equals(job.state()) || ("done".equals(job.state()) && !ready)) flow.cancel();
            else flow.observing(addedKey(job));
            Game completed = ready ? listedGame(job) : null;
            if (job == null || completed != null) {
                PlayRequest play = job == null ? null : flow.finish(addedKey(job),
                        resumed && sheetShowing() && view.hasWindowFocus() && !gameRunning(a));
                keepScreen(false);
                view.setVisibility(View.GONE);
                placedFor = null;
                needSeen = null;
                needBase = false;
                closeSheet();
                if (was) a.refresh();
                if (play != null && completed.titleId.equals(play.game.titleId)) a.playPrepared(completed, play.runSave);
                return;
            }
            view.setVisibility(View.VISIBLE);
            // The list puts this card where its game's card would be. When the card switches to another game's job, the list has to be rebuilt too.
            // That happens after an APK update: the card first shows another game's finished job, then a background shader update takes it over,
            // and without a rebuild the card stays in the first game's spot, hiding that game's card while the updated game shows twice
            String key = job.dump().getPath() + "\n" + job.pack().getPath();
            if (!was || !key.equals(placedFor)) {
                placedFor = key;
                a.invalidateGame(job.titleId());
                a.refresh();   // this also hides the "no games yet" card while this one shows
                Ui.tileIcon(tile, null);   // like the game card: the icon from the .nup if it has one, and its version and publisher before the state
                metaLine = null;
                GameMeta.load(job.dump(), m -> {
                    if (!key.equals(placedFor)) return;
                    if (m.icon != null) Ui.tileIcon(tile, m.icon);
                    metaLine = m.line();
                    if (metaLine != null) show();
                });
            }
            String st = job.state();
            String sim = "fake".equals(BuildConfig.NX_PACK_ENGINE) ? "  (simulated engine)" : "";
            head.setText(job.name());
            String n = job.name().trim();
            tile.setText(n.isEmpty() ? "?" : n.substring(0, n.offsetByCodePoints(0, 1)).toUpperCase(Locale.ROOT));
            // A job of a game this app version does not include (made by an APK that had it): one sentence, only Manage is available
            String notIncluded = Profile.missing(job.titleId(), job.name());
            boolean failed = "failed".equals(st);
            title.setText((metaLine != null ? metaLine + " \u00b7 " : "") + (notIncluded != null ? Tx.s(R.string.common_not_in_this_app_version) : "done".equals(st) ? Tx.s(R.string.prepare_prepared) : "pending".equals(st) ? Tx.s(R.string.prepare_ready_to_prepare) : failed ? Tx.s(R.string.prepare_could_not_prepare)
                    : "paused".equals(st) ? Tx.s(R.string.prepare_paused) : Tx.s(R.string.common_preparing)) + (job.tryAnyway() ? Tx.s(R.string.prepare_tried_anyway) : "") + sim);
            status.setText(notIncluded != null ? notIncluded : words(alive));
            int pct = (int) Math.round(job.overall() * 1000);
            bar.setProgress(pct);
            bar.setStateDescription((pct / 10) + " percent");
            detail.setText(alive && "running".equals(st) ? job.stepText() + job.quietText() : "");
            percent.setText(notIncluded != null || "done".equals(st) ? "" : (pct / 10) + " %");
            big.setText(notIncluded != null ? Tx.s(R.string.common_not_in_this_app_version) : headline(alive));
            showSteps(alive);
            steps.setVisibility(notIncluded != null || failed || "done".equals(st) ? View.GONE : View.VISIBLE);
            bar.setVisibility(notIncluded != null ? View.GONE : View.VISIBLE);
            detail.setVisibility(notIncluded != null || detail.length() == 0 ? View.GONE : View.VISIBLE);
            why.set(failed || notIncluded != null ? job.errorDetail() : "");
            boolean running = alive && ("running".equals(st) || "paused".equals(st) && !"user".equals(job.reason()) && !"timeout".equals(job.reason()) && !"game".equals(job.reason()));
            boolean noFix = notIncluded != null || failed && PrepareText.FIX_NONE.equals(job.fix());   // nothing in this app can make it work: no Retry that cannot succeed
            boolean broken = failed && !alive && job.brokenApk(Job.installed(a));   // this app build cannot do it: no Retry until another install; an older pack may still play
            go.setText(running ? Tx.s(R.string.prepare_pause) : "done".equals(st) && !job.apkChanged() ? Tx.s(R.string.common_prepare_again) : failed ? Tx.s(R.string.prepare_retry) : "pending".equals(st) ? Tx.s(R.string.prepare_start) : Tx.s(R.string.prepare_resume));
            go.setEnabled(!"done".equals(st) || job.apkChanged());
            go.setVisibility(noFix || broken ? View.GONE : View.VISIBLE);
            update.setVisibility(broken && Updater.available(a) ? View.VISIBLE : View.GONE);
            goOn.setVisibility(alive && job.canGoOn() ? View.VISIBLE : View.GONE);
            anyway.setVisibility(!alive && failed && !noFix && PrepareText.FIX_ANYWAY.equals(job.fix()) && !job.tryAnyway() ? View.VISIBLE : View.GONE);
            skip.setVisibility(notIncluded == null && !broken && canSkip(job) ? View.VISIBLE : View.GONE);
            manageJob.setVisibility(running ? View.GONE : View.VISIBLE);
            keepScreen(running && Prefs.keepScreenPreparing(a));
            play.setEnabled(ready && !running || !ready && playsOld(job));
            play.setVisibility(noFix ? View.GONE : View.VISIBLE);   // Play stays (disabled while it cannot start) so the card's layout does not jump; gone only when it never can
            autoSheet(needsTap(job, alive));
        }

        /** The state in a few words: the time left while it is known, else what goes on or what the job waits for */
        private String headline(boolean alive) {
            String st = job.state(), why = job.reason();
            if ("done".equals(st)) return Tx.s(R.string.prepare_ready_to_play);
            if ("failed".equals(st)) return Tx.s(R.string.work_failed);
            if ("pending".equals(st) || "queued".equals(st)) return Tx.s(R.string.work_waiting);
            if ("paused".equals(st)) return Tx.s(why.equals("thermal") ? R.string.work_hot : why.equals("battery") ? R.string.work_battery : why.equals("game") ? R.string.work_game : R.string.work_paused);
            if (!alive) return Tx.s(R.string.work_interrupted);
            String eta = Job.etaText(job.shadersEta());
            return eta.isEmpty() ? Tx.s(R.string.work_running) : PrepareText.capital(eta);
        }

        /** What it means and what to do, under the bar: a failure's own words, a pause's cause and how it goes on, else that the phone can be used meanwhile */
        private String words(boolean alive) {
            String st = job.state(), why = job.reason();
            if ("failed".equals(st) || "done".equals(st) || "pending".equals(st) || "queued".equals(st)) return job.statusText(alive);
            if ("paused".equals(st)) {
                int t = why.equals("thermal") ? R.string.work_hot_text : why.equals("battery") ? R.string.work_battery_text : why.equals("game") ? R.string.work_game_text
                        : why.equals("timeout") ? R.string.work_timeout_text : why.equals("refused") ? R.string.work_refused_text : why.equals("apk") ? R.string.work_apk_text : R.string.work_paused_text;
                return Tx.s(t);
            }
            return Tx.s(alive ? R.string.work_running_text : R.string.work_interrupted_text);
        }

        private void showSteps(boolean alive) {
            int now = job.current();
            boolean shaderSteps = job.shaderSteps();
            for (int k = 0; k < Job.STEPS.length; k++) {
                // a job that only redoes the code has its shader steps done from the start: ticked under the step that runs, they read as out of order
                ((View) stepMark[k].getParent()).setVisibility(shaderSteps || !Job.STEPS[k].equals("split") && !Job.STEPS[k].equals("shaders") ? View.VISIBLE : View.GONE);
                boolean done = "done".equals(job.stepState(Job.STEPS[k])), here = !done && k == now;
                stepMark[k].setText(done ? "\u2713" : here ? "\u25CF" : "\u25CB");
                stepMark[k].setTextColor(Ui.col(a, done ? R.color.bn_leaf : here ? R.color.bn_accent : R.color.bn_text_2));
                stepName[k].setTextColor(Ui.col(a, here ? R.color.bn_text : R.color.bn_text_2));
                boolean sh = Job.STEPS[k].equals("shaders");
                long d = sh ? job.shadersDone() : job.stepDone(k), n = sh ? job.shadersTotal() : job.stepTotal(k);
                stepCount[k].setText(here && sh && n > 1 ? Tx.s(R.string.step_count, String.format(Locale.getDefault(), "%,d", d), String.format(Locale.getDefault(), "%,d", n)) : "");
            }
        }

        /** Try anyway…: the warning first, then the job goes on with its checks relaxed (Job.tryAnyway) from where it stopped */
        void tryAnyway() {
            Job j = job;
            if (j == null || alive()) return;
            new PadFocus.Builder(a).setTitle(Tx.s(R.string.prepare_try_anyway_2)).setMessage(PrepareText.ANYWAY_WARNING())
                    .setPositiveButton(Tx.s(R.string.prepare_try_anyway_3), (d, w) -> {
                        if (a.needAccess(j.dump())) return;
                        try {
                            j.tryAnyway(true);
                            j.save();
                        } catch (IOException e) {
                            a.error(Tx.s(R.string.err_could_not_save_job, e.getMessage()));
                            return;
                        }
                        show();
                        startService(j);
                    })
                    .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        }

        // A listed game whose shaders are being updated plays with its older library of the same ABI meanwhile (Pack.playableLibrary), as its own card did: the list
        // leaves that card out while this one shows (shows). Checked at most every 5 s: show runs every second and both read files
        private long oldAt; private boolean oldOk;
        boolean playsOld(Job j) {
            long now = android.os.SystemClock.uptimeMillis();
            if (now - oldAt > 5000) { oldAt = now; oldOk = listedGame(j) != null && (Pack.playableLibrary(j.pack(), j.titleId()) != null || Pack.legacyLibrary(j.pack(), j.titleId()) != null || playsOnLayer(j)); }
            return oldOk;
        }

        /**
         * The job's pack plays as it is with no library, the shader layer building what the game asks for (Pack.shadersOnDemand): a Build all (Prepare shaders for the
         * whole set) of a game prepared without shaders, while it runs, waits or after it failed. Its code is complete, of this title
         */
        boolean playsOnLayer(Job j) {
            try {
                Pack p = Pack.read(j.pack());
                return p.unfinishedModule() == null && p.titleId.equals(j.titleId()) && Pack.shadersOnDemand(j.pack(), j.titleId(), Prefs.layerEnv(a, j.titleId()));
            } catch (IOException e) {
                return false;
            }
        }

        /**
         * A job that stopped in its shader translation (Job.canSkipShaders) may finish without it (ShaderState.canSkipShaders) when the game plays without the set: the layer
         * covers it, or the pack has an older library the host plays (kept by the code-only pack step). A shaders-only update of a pack that plays already is just paused
         */
        boolean canSkip(Job j) {
            if (j == null || !j.canSkipShaders() || alive()) return false;
            boolean older = Pack.playableLibrary(j.pack(), j.titleId()) != null || Pack.legacyLibrary(j.pack(), j.titleId()) != null;
            return ShaderState.canSkipShaders(ShaderLibs.layerCovers(j.titleId(), Prefs.layerEnv(a, j.titleId())), older, j.redoesCode(), playsOld(j));
        }

        /** Finish without the shader set: the job goes on with its pack step, packing with no library (Job.codeOnly); the game then builds its shaders as it plays */
        void skipShaders(Job j) { skipShaders(j, null); }

        void skipShaders(Job j, Found request) {
            if (a.needAccess(j.dump())) return;
            try {
                j.codeOnly(true);
                j.save();
            } catch (IOException | RuntimeException e) {
                a.error(Tx.s(R.string.err_could_not_save_job, e.getMessage()));
                return;
            }
            show();
            if (request == null) startService(j); else submit(j, request);
        }
        Game listedGame(Job j) {
            for (Game g : Game.load(a)) if (GameList.samePath(g.gameDir, j.dump().getPath()) && GameList.samePath(g.packDir, j.pack().getPath())) return g;
            return null;
        }

        /** Whether the list has this job's game with its pack */
        boolean listed(Job j) {
            return listedGame(j) != null;
        }

        /** The finished job's game into the list (its dump and pack); a picked pack folder (Folders) follows to the new pack */
        private void addQueuedCompletions() {
            File[] files = PackQueue.completions(a).listFiles((dir, name) -> name.endsWith(".job"));
            if (files == null) return;
            for (File file : files) try {
                String path = new String(java.nio.file.Files.readAllBytes(file.toPath()),
                        java.nio.charset.StandardCharsets.UTF_8);
                Job j = Job.read(new File(path));
                if (ready(j)) addGame(j);
                java.nio.file.Files.deleteIfExists(file.toPath());
            } catch (java.nio.file.NoSuchFileException e) {
                file.delete();
            } catch (IOException e) {
                android.util.Log.w("nxpack", "reading completed Prepare job", e);
            }
        }

        void addGame(Job j) {
            a.invalidateGame(j.titleId());
            Prefs.open(a, "ondevice").edit().putString("added", addedKey(j)).apply();
            if (listed(j)) { a.refresh(); return; }
            Pack p;
            try { p = Pack.read(j.pack()); } catch (IOException e) { return; }
            if (p.simulated) return;
            Game g = new Game(j.titleId(), p.name.isEmpty() ? j.name() : p.name, j.dump().getPath(), j.pack().getPath());
            Game.put(a, g);   // one card per game: replaces the entries of the same file or the same title and build (GameList)
            String picked = Folders.pickedPack(a, g.titleId);
            if (picked != null && !picked.equals(g.packDir)) Folders.pickedPack(a, g.titleId, g.packDir);
            a.refresh();
            long[] miss = j.shadersMissing();   // Try anyway on a game version the profile was not made from: say briefly what it lacks and which version has it all
            Profile prof = Profile.of(j.titleId());
            android.widget.Toast.makeText(a, Tx.s(R.string.prepare_name_is_ready, g.name) + (!j.codeOnly() ? "" : ShaderLibs.layerCovers(j.titleId(), Prefs.layerEnv(a, j.titleId())) ? Tx.s(R.string.prepare_it_builds_shaders_while_you) : Tx.s(R.string.prepare_it_plays_on_its_older_shaders)) + (miss[0] > 0 && prof != null ? " " + PrepareText.missingShadersText(miss[0], miss[1], prof.supportedShort()) : ""),
                    android.widget.Toast.LENGTH_LONG).show();
        }

        /** Play needs the pack (Pack.read: pack.tsv and its modules) and its shader library of this APK's version; a code-only job (Job.codeOnly) needs no library: the game builds its shaders while it plays */
        boolean ready(Job j) {
            if (!"done".equals(j.state()) || j.apkChanged()) return false;
            try {
                Pack p = Pack.read(j.pack());
                return (j.codeOnly() || Pack.libraryProblem(j.pack(), j.titleId()) == null) && p.unfinishedModule() == null && p.titleId.equals(j.titleId());
            } catch (IOException e) {
                return false;
            }
        }

        /** What a background check found beside a picked dump */
        static final class Found {
            final boolean card;
            final PlayRequest play;
            Found(boolean card, PlayRequest play) { this.card = card; this.play = play; }
            DumpCheck.Result r;
            File existing;   // a job.json beside the dump
            File packDir;    // the pack Folders.packFor finds for it (null: none)
            Pack pack;       // that pack, when it reads as this game's pack
            String build;    // PackCheck.blocking: why its code cannot run with this dump (unfinished, another game build), null when it fits
            Boolean code;    // PackCheck.code: its code is this APK's rewriter's (null: cannot tell)
        }

        /**
         * A picked dump: checked off the main thread (the dump, the pack beside it), then the job: a job in progress for it is resumed; a pack that fits is used
         * as it is; a pack that fits in part has only the rest redone; else the whole job. again: the user asked to prepare again (a game card's Manage): a pack
         * whose code another rewriter made has its code redone too
         */
        void picked(File dump, boolean start, File packOverride) { picked(dump, start, packOverride, false); }

        private boolean resumeQueued(File file, Found f) throws IOException {
            if (!PackQueue.contains(a, file)) return false;
            try {
                submit(Job.read(file), f);
                return true;
            } catch (Job.ForeignPack ignored) {
                // A different app replaced the shared job after this path was queued.
                return false;
            }
        }

        void picked(File dump, boolean start, File packOverride, boolean again) { picked(dump, start, packOverride, again, false); }

        /** card: an automatic update of a game card's pack (autoUpdate): packOverride is that pack, checked as the pack to keep; nothing else is started or asked */
        void picked(File dump, boolean start, File packOverride, boolean again, boolean card) { picked(dump, start, packOverride, again, card, false, null); }

        /** anyBuild: Try anyway for a dump of a build this app does not list (asked first: untested); a job beside the dump that was tried anyway keeps it */
        void picked(File dump, boolean start, File packOverride, boolean again, boolean card, boolean anyBuild, PlayRequest play) {
            if (a.needAccess(dump)) return;
            Ui.Working w = card ? null : new Ui.Working(a, Tx.s(R.string.scan_one_title), dump.getName(), false);   // a card's own check is not one the player waits for
            new Thread(() -> {
                Found f = new Found(card, play);
                boolean any = anyBuild;
                try {
                    String id = Pack.titleIdOf(dump);   // a .nup, a folder's base, or an update-only dump's newest update
                    File jf = Job.fileOf(DumpCheck.workOf(dump, id));
                    if (jf.isFile()) {
                        Job saved = Job.read(jf);
                        f.existing = jf;
                        any |= saved.tryAnyway();
                    }
                } catch (IOException e) {
                    // DumpCheck says what is wrong
                }
                f.r = DumpCheck.check(dump, f.existing == null, any);
                if (f.r.ok() && (packOverride == null || card)) {
                    f.packDir = card ? packOverride : Folders.packFor(a, f.r.dump, f.r.titleId);
                    try {
                        Pack p = f.packDir == null ? null : Pack.read(f.packDir);
                        if (p != null && !p.simulated && p.titleId.equals(f.r.titleId)) {
                            f.pack = p;
                            f.build = PackCheck.blocking(a, p, f.r.dump);
                            if (f.build == null) f.code = PackCheck.code(a, p, f.r.dump);
                        }
                    } catch (IOException e) {
                        // no usable pack: the whole job
                    }
                }
                h.post(() -> {
                    if (w != null) { w.close(); if (w.stopped) return; }
                    if (panel == this) checked(f, start, packOverride, again);
                });
            }, "nxpack-check").start();
        }

        void checked(Found f, boolean start, File packOverride, boolean again) {
            boolean card = f.card;
            Game confirmedShaders = f.play != null && f.play.confirmed ? f.play.game : null;
            DumpCheck.Result r = f.r;
            if (!r.ok()) {
                if (card) return;
                if (r.otherBuild) untested(r, start, packOverride, again, f.play);   // a build this app does not list: say so, and offer Try anyway
                else Ui.explain(a, Tx.s(R.string.prepare_cannot_prepare_this_dump), r.error, r.detail).setPositiveButton(android.R.string.ok, null).show();
                show();
                return;
            }
            if (card && alive()) return;
            // A job in progress for this dump is resumed
            if (f.existing != null) {
                try {
                    Job j = Job.read(f.existing);
                    boolean same = j.dump().getPath().equals(r.dump.getPath()) && j.version() == r.version && (packOverride == null || packOverride.equals(j.pack()));
                    String s = j.state();
                    if (same && (s.equals("running") || s.equals("paused") || s.equals("failed") || s.equals("pending") || s.equals("queued"))) {
                        if (s.equals("queued")) {
                            if (start) submit(j, f);
                            else if (!card) confirm(Tx.s(R.string.prepare_resume_preparing), j.statusText(false),
                                    Tx.s(R.string.prepare_resume), () -> submit(j, f));
                            return;
                        }
                        if (!alive()) Job.remember(a, f.existing);
                        if (card && s.equals("paused") && "user".equals(j.reason())) return;   // the player paused it: an automatic update never starts it again (the sheet's Resume does)
                        if (!alive()) { job = j; show(); }
                        if (start) submit(j, f);
                        else if (canSkip(j))   // stopped in the shader translation: it can also finish with the code only and play now
                            new PadFocus.Builder(a).setTitle(Tx.s(R.string.prepare_resume_preparing)).setMessage(j.statusText(false) + "\n\n" + Tx.s(R.string.prepare_it_goes_on) + " " + PrepareText.SKIP_SHADERS_TEXT())
                                    .setPositiveButton(Tx.s(R.string.prepare_resume), (d, w) -> submit(j, f)).setNeutralButton(PrepareText.SKIP_SHADERS(), (d, w) -> skipShaders(j, f))
                                    .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
                        else confirm(Tx.s(R.string.prepare_resume_preparing), j.statusText(false) + Tx.s(R.string.prepare_n_nit_goes_on_from), Tx.s(R.string.prepare_resume), () -> submit(j, f));
                        return;
                    }
                    if (!s.equals("done") && !s.isEmpty()) {   // unfinished, for another pack folder: never written over (its job.json is this dump's)
                        if (card) return;   // an automatic update leaves it to the user
                        Ui.explain(a, Tx.s(R.string.prepare_preparing_is_not_finished), Tx.s(R.string.prepare_already_being_prepared), j.statusText(false) + "\n\n" + j.errorDetail())
                                .setPositiveButton(android.R.string.ok, null).show();
                        Job.remember(a, f.existing);
                        job = j;
                        show();
                        return;
                    }
                } catch (IOException e) {
                    // a damaged job.json or one of another format: a new job replaces it
                }
            }
            if (card && (f.pack == null || f.build != null)) return;   // an automatic update only updates the shaders of the card's own pack, when its code fits
            // A pack already there (the picked pack folder, else beside the dump): what fits is kept
            if (f.pack != null) {
                File pd = f.packDir;
                String lp = PackCheck.shaders(pd, r.titleId);
                String env = Prefs.layerEnv(a, r.titleId);
                boolean shaders = lp != null && !ShaderLibs.noShaderStep(r.titleId);   // a game with no NVN shaders needs no library
                boolean code = PrepareFlow.rewrite(f.build != null, f.code, again, shaders, card);
                // Shaders are the player's choice whenever the game plays without them (ShaderState.need): the layer builds them all as it runs (Pack.shadersOnDemand), or
                // the host plays an older library of the pack meanwhile (the layer filling what it lacks when it covers the game). A code update keeps that library: the
                // shaders depend on the profile's shader inputs, not on the code. Only a pack nothing can play needs the shaders
                boolean onLayer = Pack.shadersOnDemand(pd, r.titleId, env);
                boolean older = Pack.libraryOf(pd) == null && (Pack.playableLibrary(pd, r.titleId) != null || Pack.legacyLibrary(pd, r.titleId) != null);
                boolean builds = onLayer || Pack.shaderLayerFills(pd, r.titleId, env);   // what is missing is built while the game runs (else it plays on the older shaders as they are)
                ShaderState.Need need = ShaderState.need(onLayer, older, code, shaders);
                if (need == ShaderState.Need.NOTHING) { adopt(f, pd, false, false); return; }
                if (card && need == ShaderState.Need.CODE_AND_SHADERS) return;   // an automatic update never starts a whole Prepare: the card says what is needed
                String why = (f.build != null ? f.build + "\n\n" : code ? Tx.s(R.string.prepare_the_pack_s_game_code_2) : "") + (lp != null ? lp + "\n\n" : "") + "Pack: " + pd;
                int delta = shaders ? deltaShaders(pd, r.titleId) : -1;
                int count = delta >= 0 ? delta : Profile.of(r.titleId).shaderTotal;
                if (need == ShaderState.Need.CODE_SHADERS_OPTIONAL) {
                    // a code update of a pack that plays without new shaders: the code only, keeping the pack's older library; the shaders are recommended, not forced
                    if (start) { adopt(f, pd, true, false); return; }
                    askUpdate(f, pd, why, count, builds);
                    return;
                }
                Runnable redo = () -> adopt(f, pd, code, shaders);
                boolean confirmed = confirmedShaders != null && shaders && !code
                        && r.titleId.equals(confirmedShaders.titleId) && pd.equals(new File(confirmedShaders.packDir));
                if (start || confirmed) { redo.run(); return; }
                askWork(r, pd, why, need, code, shaders, count, builds, redo);
                return;
            }
            Profile prof = Profile.of(r.titleId);   // DumpCheck refused a dump without one
            // A game the shader layer covers (ShaderLibs.layerCovers) is prepared without shaders: it plays when its code is done and builds shaders while it runs; the whole set
            // is the other option (Full setup), or a later step. Any other game has the whole job only
            boolean covered = ShaderLibs.layerCovers(r.titleId, Prefs.layerEnv(a, r.titleId));
            String where = "Dump: " + r.dump + "\nWorking files: " + r.work + "\nPack: " + AppStorage.pack(a, r.titleId)
                    + (r.build >= 0 && r.build != r.version ? Tx.s(R.string.prepare_nits_code_is) + prof.buildName(r.build) : "") + (r.buildIds.isEmpty() ? "" : "\nBuild IDs: " + r.buildIds);
            java.util.function.Consumer<Boolean> go = all -> {   // all: the whole shader set in the same job (Full setup)
                try {
                    Job j = Job.create(r, AppStorage.pack(a, r.titleId), covered && !all);
                    if (packOverride != null) j.pack(packOverride);
                    if (resumeQueued(j.file, f)) return;
                    j.save();
                    if (!alive()) { Job.remember(a, j.file); job = j; show(); }
                    submit(j, f);
                } catch (Exception e) {
                    a.error(Tx.s(R.string.err_cannot_start_reason, e.getMessage()));
                }
            };
            if (start) go.accept(false);
            else askSetup(r, prof, where, covered, go);
        }

        /** The game a dump and pack belong to, for its cover and the player's own name for it: its card, else one made from the dump */
        private Game about(DumpCheck.Result r, File pack) {
            for (Game g : Game.load(a)) if (GameList.samePath(g.gameDir, r.dump.getPath())) return g;
            Profile p = Profile.of(r.titleId);
            return new Game(r.titleId, p != null ? p.name : r.titleId, r.dump.getPath(), pack.getPath());
        }

        /** What a dialog's More options opens: another way to the game's setup, then the technical part (what differs, the folders), open */
        private LinearLayout more(CharSequence technical, View... ways) {
            LinearLayout m = new LinearLayout(a);
            m.setOrientation(LinearLayout.VERTICAL);
            for (View w : ways) Ui.add(m, w, 8);
            Ui.Details d = Ui.add(m, Ui.details(a, technical), 8);
            d.open(true);
            d.toggle.setVisibility(View.GONE);   // More options opened it already
            return m;
        }

        /** The line under the choices of every job that takes a while */
        private View background() { return Ui.small(a, Tx.s(R.string.setup_background)); }

        /**
         * A new version of the game's code for a game that plays without new shaders (ShaderState.CODE_SHADERS_OPTIONAL): Full update (the code and every shader, the default)
         * or Quick update (the code; the shaders it has stay, builds: the missing ones are built while it runs). Both say how long they take
         */
        void askUpdate(Found f, File pd, String why, int shaders, boolean builds) {
            DumpCheck.Result r = f.r;
            Game g = about(r, pd);
            int[] m = ShaderLibs.jobMinutes(shaders);
            LinearLayout box = new LinearLayout(a);
            box.setOrientation(LinearLayout.VERTICAL);
            Ui.Choices c = new Ui.Choices(a)
                    .option(Tx.s(R.string.setup_full_update), Tx.s(R.string.game_recommended), Tx.s(R.string.setup_minutes, m[0], m[1]), Tx.s(R.string.setup_full_update_text))
                    .option(Tx.s(R.string.setup_quick_update), null, Tx.s(R.string.setup_few_minutes), Tx.s(builds ? R.string.setup_quick_update_builds : R.string.setup_quick_update_keeps));
            Ui.add(box, c, 0);
            Ui.add(box, background(), 12);
            updateDialog(g, Tx.s(R.string.setup_update_name, g.name), box, why, Tx.s(R.string.settings_update), () -> adopt(f, pd, true, c.picked() == 0));
        }

        /** A job with nothing to choose, for a pack that is there: a code update with or without the shaders it needs, the shaders it needs, or all shaders of a game that plays without */
        void askWork(DumpCheck.Result r, File pd, String why, ShaderState.Need need, boolean code, boolean shaders, int count, boolean builds, Runnable go) {
            Game g = about(r, pd);
            boolean optional = need == ShaderState.Need.SHADERS_OPTIONAL;
            int[] m = code ? ShaderLibs.jobMinutes(count) : ShaderLibs.minutes(count);
            LinearLayout box = new LinearLayout(a);
            box.setOrientation(LinearLayout.VERTICAL);
            Ui.add(box, Ui.body(a, Tx.s(code && shaders ? R.string.setup_code_and_shaders_text : code ? R.string.setup_code_text
                    : optional ? builds ? R.string.setup_all_shaders_text : R.string.setup_new_shaders_text : R.string.setup_shaders_needed_text)), 0);
            Ui.add(box, Ui.text(a, shaders ? Tx.s(R.string.setup_takes, m[0], m[1]) : Tx.s(R.string.setup_takes_few), 15, R.color.bn_text, 700), 8);
            Ui.add(box, background(), 2);
            updateDialog(g, Tx.s(code ? R.string.setup_update_name : R.string.setup_shaders_name, g.name), box, why, Tx.s(code ? R.string.settings_update : R.string.setup_build_shaders), go);
        }

        private void updateDialog(Game g, String title, LinearLayout box, String why, String yes, Runnable go) {
            AlertDialog[] d = new AlertDialog[1];
            LinearLayout more = more(why, Ui.button(a, Tx.s(R.string.setup_use_another), Ui.Kind.SOFT, v -> { d[0].dismiss(); Folders.pickPack(a); }));
            Ui.add(box, more, 12);
            d[0] = Ui.showWithMore(Ui.sheet(a, a.cover(g, 56), title, Tx.s(R.string.setup_keeps), box)
                    .setPositiveButton(yes, (x, w) -> go.run()).setNegativeButton(Tx.s(R.string.game_not_now), null), more);
        }

        /**
         * A dump with no pack that fits: Set up, or Not now. A game the shader layer covers has the choice of Full setup (every shader now) and Quick setup (the code, the
         * shaders are built as it runs). More options has the two ways to a setup made elsewhere: a folder (the picked folder becomes the game's,
         * MainActivity.pickPackFor) and an exported one (a .zip or a folder into the app's storage, PackUi; the game gets its card first, so the import has a game to go to)
         */
        void askSetup(DumpCheck.Result r, Profile prof, String where, boolean covered, java.util.function.Consumer<Boolean> go) {
            Game g = about(r, AppStorage.pack(a, r.titleId));
            boolean none = ShaderLibs.noShaderStep(r.titleId);   // no NVN shaders: nothing to build, nothing to choose
            int[] m = ShaderLibs.jobMinutes(prof.shaderTotal);
            LinearLayout box = new LinearLayout(a);
            box.setOrientation(LinearLayout.VERTICAL);
            Ui.add(box, Ui.body(a, Tx.s(R.string.setup_once)), 0);
            Ui.Choices c = covered && !none ? new Ui.Choices(a)
                    .option(Tx.s(R.string.setup_full), Tx.s(R.string.game_recommended), Tx.s(R.string.setup_minutes, m[0], m[1]), Tx.s(R.string.setup_full_text))
                    .option(Tx.s(R.string.setup_quick), null, Tx.s(R.string.setup_few_minutes), Tx.s(R.string.setup_quick_text)) : null;
            if (c != null) Ui.add(box, c, 12);
            else Ui.add(box, Ui.text(a, none ? Tx.s(R.string.setup_takes_few) : Tx.s(R.string.setup_takes, m[0], m[1]), 15, R.color.bn_text, 700), 8);
            Ui.add(box, background(), c != null ? 12 : 2);
            Ui.add(box, Ui.small(a, Tx.s(R.string.setup_space, String.format(Locale.getDefault(), "%.1f", r.free / 1073741824.0))), 2);
            AlertDialog[] d = new AlertDialog[1];
            LinearLayout more = more(where,
                    Ui.button(a, Tx.s(R.string.setup_use_another), Ui.Kind.SOFT, v -> { d[0].dismiss(); a.pickPackFor(r.dump, r.titleId); }),
                    Ui.button(a, Tx.s(R.string.setup_import), Ui.Kind.SOFT, v -> { d[0].dismiss(); PackUi.importPick(a, a.cardFor(r.dump, r.titleId)); }));
            Ui.add(box, more, 12);
            String sub = (r.version == 0 ? Tx.s(R.string.setup_base_dlc, r.dlc) : Tx.s(R.string.setup_update_dlc, r.version, r.dlc)) + (r.untested ? Tx.s(R.string.prepare_untested_version_try_anyway) : "");
            d[0] = Ui.showWithMore(Ui.sheet(a, a.cover(g, 56), Tx.s(R.string.setup_name, g.name), sub, box)
                    .setPositiveButton(Tx.s(R.string.setup_go), (x, w) -> go.accept(c != null && c.picked() == 0)).setNegativeButton(Tx.s(R.string.game_not_now), null), more);
        }

        /** A pack that is already there (PackCheck): ready (a done job pointing at it, the game added to the list), or a job that redoes its code, its shaders or both */
        void adopt(Found f, File packDir, boolean code, boolean shaders) {
            DumpCheck.Result r = f.r;
            try {
                Job j = Job.adopt(r, packDir, code, shaders);
                if (resumeQueued(j.file, f)) return;
                j.save();
                if (!alive()) { Job.remember(a, j.file); job = j; }
                if (code || shaders) { show(); submit(j, f); return; }
                Prefs.open(a, "ondevice").edit().putString("added", addedKey(j)).apply();
                Pack p = Pack.read(packDir);
                Game g = new Game(r.titleId, p.name.isEmpty() ? j.name() : p.name, r.dump.getPath(), packDir.getPath());
                a.invalidateGame(g.titleId);
                Game.put(a, g);   // one card per game (GameList)
                a.refresh();
                show();
                if (f.play != null && !p.simulated && g.titleId.equals(f.play.game.titleId)) {
                    a.playPrepared(g, f.play.runSave);
                    return;
                }
                new PadFocus.Builder(a).setTitle(Tx.s(R.string.prepare_ready_to_play)).setMessage(Tx.s(R.string.prepare_pack_fits, packDir.toString())).setPositiveButton(android.R.string.ok, null).show();
            } catch (Exception e) {
                a.error(Tx.s(R.string.err_cannot_use_pack, packDir.toString(), e.getMessage()));
            }
        }

        /**
         * A dump of a build this app does not list (DumpCheck otherBuild): what it holds and what this app supports, plainly, with the build IDs in Details; then
         * Try anyway (the warning says what may go wrong; the job prepares its newest version untested), a pack made elsewhere, or Cancel
         */
        void untested(DumpCheck.Result r, boolean start, File packOverride, boolean again, PlayRequest play) {
            Profile p = Profile.of(r.titleId);
            Ui.explain(a, p != null ? Tx.s(R.string.prepare_unsupported_version_of, p.name) : Tx.s(R.string.prepare_unsupported_version), r.error + "\n\n" + PrepareText.UNSUPPORTED_WARNING(), r.detail)
                    .setPositiveButton(Tx.s(R.string.prepare_try_anyway_3), (d, w) -> picked(r.dump, start, packOverride, again, false, true, play))
                    .setNeutralButton(Tx.s(R.string.prepare_use_a_pack), (d, w) -> a.pickPackFor(r.dump, r.titleId))
                    .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        }

        void confirm(String t, String msg, String yes, Runnable r) {
            new PadFocus.Builder(a).setTitle(t).setMessage(msg).setPositiveButton(yes, (d, w) -> r.run()).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        }

        private final StartAwaited awaited;   // the jobs whose start was sent as Android's notification question came up (startService): each sent again until the service has it
        private boolean askPending;   // the notification question is posted and not asked yet: pause() drops it with the handler's messages, resume() posts it again
        private final PrepareFlow<PlayRequest> flow = new PrepareFlow<>();

        // Carry the originating request through the async check and dialogs. A background
        // check finishing in between must never steal the sheet or a pending Play.
        void submit(Job j, Found f) {
            boolean queued = alive() && job != null && !job.file.equals(j.file);
            if (queued || "queued".equals(j.state())) {
                android.widget.Toast.makeText(a, Tx.s(R.string.prepare_added_to_queue), android.widget.Toast.LENGTH_SHORT).show();
            } else if (!f.card && resumed) {
                String key = addedKey(j);
                flow.follow(key, f.play);
                if (!sheetShowing()) h.post(() -> {
                    if (resumed && job != null && key.equals(addedKey(job))) sheet(a);
                });
            }
            startService(j);
        }

        void startService(Job j) {
            boolean ask = android.os.Build.VERSION.SDK_INT >= 33 && a.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED;
            String sentKey = ask ? StartAwaited.keyNow(j.file.getPath(), Panel::fileKey, j.state(), j.updated()) : null;   // from the job file just before the start, not from j
            a.startForegroundService(startIntent(j.file.getPath()));
            if (!bound) bound = a.bindService(new Intent(a, PackService.class), this, 0);
            resumedAt = SystemClock.elapsedRealtime();
            // Android 13+: the progress notification needs the user's yes; the job runs either way (without it the notification shows only in the task manager). Asked after
            // the start, not in the same tick: a start sent while the question came up was lost (the service never created, the job left "pending" until Start was tapped).
            // The start is also sent again when the launcher is back from the question, whatever the answer, if the job has not started by then (startAgain)
            if (ask) {
                awaited.add(j.file.getPath(), sentKey);
                askNotify();
            }
        }

        /** The job file's StartAwaited.key now, null when it cannot be read */
        private static String fileKey(String path) {
            try { Job n = Job.read(new File(path)); return StartAwaited.key(n.state(), n.updated()); } catch (IOException x) { return null; }
        }

        private final Runnable ask = this::askNow;

        private void askNow() { askPending = false; if (android.os.Build.VERSION.SDK_INT >= 33 && !a.isFinishing()) a.requestPermissions(new String[] {Manifest.permission.POST_NOTIFICATIONS}, ASK_NOTIFY); }

        private void askNotify() {   // once: a question still waiting is replaced, not doubled
            askPending = true;
            h.removeCallbacks(ask);
            h.postDelayed(ask, 500);
        }

        private Intent startIntent(String path) { return new Intent(a, PackService.class).setAction(PackService.ACTION_START).putExtra(PackService.EXTRA_JOB, path); }

        /**
         * Back from Android's notification question (the answer, yes or no, or the launcher resumed, also a launcher made again): every job whose start was sent as the question
         * came up is started again until the service shows that it has it (StartAwaited.again: its job file saved since the start), at most
         * StartAwaited.MAX_SENT times. So a second Prepare started before the answer does not replace the first, and a start lost at the answer goes out again at the next resume. The service
         * takes a start it already has only once (PackService.onStartCommand)
         */
        void startAgain(String why) {
            if (awaited.paths().isEmpty()) return;
            for (java.util.Map.Entry<String, String> w : awaited.again(Panel::fileKey).entrySet()) {
                android.util.Log.i("nxpack", "Prepare: the start is sent again (" + why + "): the job is still " + w.getValue() + " (" + w.getKey() + ")");
                try { a.startForegroundService(startIntent(w.getKey())); } catch (RuntimeException e) { android.util.Log.w("nxpack", "Prepare: sending the start again", e); }
            }
        }

        /** from: who asked (PackService.EXTRA_FROM: launcher or adb), for the logs */
        void pauseJob(String from) {
            a.startService(new Intent(a, PackService.class).setAction(PackService.ACTION_PAUSE).putExtra(PackService.EXTRA_FROM, from));
        }

        /** Go on anyway (PackService.ACTION_GO_ON): the heat pause is lifted while the service runs this job; from: launcher or adb, for the logs */
        void goOnAnyway(String from) {
            a.startService(new Intent(a, PackService.class).setAction(PackService.ACTION_GO_ON).putExtra(PackService.EXTRA_FROM, from));
        }

        void goOrPause() {
            if (job == null) return;
            if (go.getText().toString().equals(Tx.s(R.string.prepare_pause))) { pauseJob("launcher"); return; }
            String missing = Profile.missing(job.titleId(), job.name());
            if (missing != null) { a.error(missing); return; }   // the button is hidden then; a click queued before it was is answered the same way
            if (a.needAccess(job.dump())) return;
            startService(job);
        }

        void play() {
            flow.cancel();
            if (job == null) return;
            if (!ready(job)) { Game g = playsOld(job) ? listedGame(job) : null; if (g != null) a.launch(g); return; }   // the older library while the update runs
            Pack p;
            try { p = Pack.read(job.pack()); } catch (IOException e) { a.error(e.getMessage()); return; }
            if (p.simulated) {
                a.error(Tx.s(R.string.prepare_this_pack_was_made_by));
                return;
            }
            Game g = new Game(job.titleId(), p.name.isEmpty() ? job.name() : p.name, job.dump().getPath(), job.pack().getPath());
            Game.put(a, g);   // one card per game: replaces the entries of the same file or the same title and build (GameList)
            a.refresh();
            a.launch(g);
        }

        /**
         * The job's Manage sheet: Forget (nothing deleted), Delete working files (the job's own ondevice/ folder), and Delete the prepared pack as well (only
         * a pack this job made, never one it adopted). Each asks first and names every folder that goes; saves are never deleted. While the job runs, all wait.
         */
        void manage() {
            if (job == null) return;
            Job j = job;
            boolean running = alive() && ("running".equals(j.state()) || "paused".equals(j.state()) && !"user".equals(j.reason()) && !"timeout".equals(j.reason()) && !"game".equals(j.reason()));
            LinearLayout box = new LinearLayout(a);
            box.setOrientation(LinearLayout.VERTICAL);
            TextView info = Ui.small(a, j.statusText(alive()) + "\n\nDump: " + j.dump() + "\nWorking files: " + j.dir() + "\nPack: " + j.pack() + "\nLogs: " + new File(j.dir(), "logs"));
            Ui.copyOnHold(info);
            box.addView(info);
            android.app.AlertDialog[] d = new android.app.AlertDialog[1];
            View line = new View(a);
            line.setBackgroundColor(Ui.col(a, R.color.bn_card_stroke));
            Ui.add(box, line, 20, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(1)));
            if (running) Ui.add(box, Ui.small(a, Tx.s(R.string.prepare_pause_first_to_forget_or)), 14);
            if (canSkip(j)) {   // stopped in the shader translation of a game the layer covers: finish with the code only, play now
                Ui.add(box, Ui.small(a, PrepareText.SKIP_SHADERS_TEXT()), 14);
                Ui.add(box, Ui.button(a, PrepareText.SKIP_SHADERS(), Ui.Kind.TONAL, v -> { d[0].dismiss(); skipShaders(j); }), 8, Ui.wrap());
            }
            Button f = Ui.button(a, Tx.s(R.string.prepare_forget_this_job), Ui.Kind.QUIET, v -> { d[0].dismiss(); forget(); });
            f.setEnabled(!running);
            Ui.add(box, f, 10, Ui.wrap());
            Button w = Ui.button(a, Tx.s(R.string.prepare_delete_working_files), Ui.Kind.DANGER, v -> { d[0].dismiss(); deleteWork(j, false); });
            w.setEnabled(!running);
            Ui.add(box, w, 8, Ui.wrap());
            if (ownPack(j) != null) {
                Button pk = Ui.button(a, Tx.s(R.string.prepare_delete_the_prepared_pack_too), Ui.Kind.DANGER, v -> { d[0].dismiss(); deleteWork(j, true); });
                pk.setEnabled(!running);
                Ui.add(box, pk, 8, Ui.wrap());
            }
            d[0] = Ui.sheet(a, Tx.s(R.string.prepare_preparing_name, j.name()), box).setPositiveButton(Tx.s(R.string.common_done), null).show();
        }

        void forget() {
            if (job == null) return;
            Ui.confirmDanger(a, Tx.s(R.string.prepare_forget_this_job_2), Tx.s(R.string.prepare_forget_message, job.dir().toString()), Tx.s(R.string.prepare_forget), () -> {
                Job.remember(a, null);
                job = null;
                show();
            });
        }

        /** The pack folder this job made itself (the app's packs/<id>, an older job's <work>/android-pack, or the simulated engine's ondevice/fake-pack), else null: an adopted pack is the user's */
        File ownPack(Job j) {
            if (!j.ownsPack()) return null;   // a folder that was there before the job (a Mac pack, an adopted one) is the user's
            File p = j.pack(), w = j.work();
            boolean ours = p.equals(AppStorage.pack(a, j.titleId())) || p.getParentFile() != null && (p.getParentFile().equals(w) || p.getParentFile().equals(j.dir()));
            return ours && new File(p, "pack.tsv").isFile() ? p : null;
        }

        static boolean inside(File f, File dir) {
            String fp = f.getAbsolutePath() + "/", dp = dir.getAbsolutePath() + "/";
            return fp.startsWith(dp) || dp.startsWith(fp);
        }

        /** Delete working files (and, when asked, the pack this job made): asked first, never a folder that holds or is inside the dump or the save folder */
        void deleteWork(Job j, boolean pack) {
            File dir = j.dir(), pk = pack ? ownPack(j) : null;
            File save = Folders.save(a, new Game(j.titleId(), j.name(), j.dump().getPath(), j.pack().getPath()));
            java.util.List<File> gone = new java.util.ArrayList<>();
            gone.add(dir);
            if (pk != null && !inside(pk, dir)) gone.add(pk);
            for (File g : gone) {
                if (inside(g, j.dump()) || save != null && inside(g, save)) {
                    a.error(Tx.s(R.string.err_not_deleted_holds, g.toString(), inside(g, j.dump()) ? Tx.s(R.string.prepare_your_dump) : Tx.s(R.string.prepare_your_save_folder)));
                    return;
                }
            }
            StringBuilder m = new StringBuilder(Tx.s(R.string.prepare_deleted_n_the_working_files) + dir + Tx.s(R.string.prepare_rewritten_code_split_and_translate)
                    + Tx.s(R.string.prepare_n_the_split_s_kept));
            if (pk != null) m.append(inside(pk, dir) ? Tx.s(R.string.prepare_with_the_pack_inside_it) : Tx.s(R.string.prepare_n_the_prepared_pack_and) + pk);
            m.append(Tx.s(R.string.prepare_n_nkept_your_dump) + j.dump() + Tx.s(R.string.prepare_and_your_saves)).append(save != null ? " (" + save + ")" : "")
                    .append(pk == null ? Tx.s(R.string.prepare_and_the_pack) + j.pack() + ")" : "").append(Tx.s(R.string.prepare_saves_are_never_deleted_here));
            m.append(pk != null ? Tx.s(R.string.prepare_n_nthe_game_will_not) : Tx.s(R.string.prepare_n_na_new_prepare_starts));
            Ui.confirmDanger(a, pk != null ? Tx.s(R.string.prepare_delete_the_prepared_pack) : Tx.s(R.string.prepare_delete_working_files_2), m, Tx.s(R.string.prepare_delete), () -> {
                android.app.AlertDialog wait = new android.app.AlertDialog.Builder(a).setMessage(Tx.s(R.string.prepare_deleting)).setCancelable(false).show();
                new Thread(() -> {
                    for (File g : gone) Job.deleteTree(g);
                    Job.deleteTree(j.splitScan(a));   // the split's kept scan results, in the app's own storage
                    j.deleteResults(a);   // the shaders step's results, in the app's own storage
                    h.post(() -> {
                        wait.dismiss();
                        Job.remember(a, null);
                        job = null;
                        a.invalidateGame(j.titleId());
                        show();
                        a.refresh();
                        android.widget.Toast.makeText(a, Tx.s(R.string.prepare_deleted_your_dump_and_saves), android.widget.Toast.LENGTH_LONG).show();
                    });
                }, "nxpack-delete").start();
            });
        }
    }
}
