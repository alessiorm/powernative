package dev.nxnative.android;

public final class OtherAppJvmTest {
    private static int n;

    private static void eq(Object want, Object got, String what) {
        n++;
        if (want == null ? got != null : !want.equals(got)) throw new AssertionError(what + ": want " + want + ", got " + got);
    }

    public static void main(String[] a) {
        String own = "dev.nxnative.android";
        eq("dev.nxnative.android.play", OtherApp.owner("/storage/emulated/0/Android/data/dev.nxnative.android.play/files/packs/010061D00DB74000"), "a test app's pack");
        eq(true, OtherApp.foreign("/storage/emulated/0/Android/data/dev.nxnative.android.play/files/packs/010061D00DB74000", own), "the case of 2026-12-15");
        eq(false, OtherApp.foreign("/storage/emulated/0/Android/data/dev.nxnative.android/files/packs/010061D00DB74000", own), "this app's own pack");
        eq(false, OtherApp.foreign("/storage/emulated/0/Rooms/Switch/Ori/010061D00DB74000/pack", own), "a pack in a build folder (no app's folder)");
        eq(false, OtherApp.foreign("/storage/6A11-00EE/Android/data/dev.nxnative.android/files/packs/x", own), "this app's folder on an SD card");
        eq(true, OtherApp.foreign("/storage/6A11-00EE/Android/data/dev.bananative.app/files/packs/x", own), "the old test app's folder on an SD card");
        eq(null, OtherApp.owner(null), "no path");
        eq(null, OtherApp.owner("/storage/emulated/0/Android/data/"), "the data folder itself");
        eq(true, OtherApp.foreign("/sdcard/Android//data/" + own + "/../other/files", own), "normalized owner");
        eq(false, OtherApp.foreign("/sdcard/Android/media/other/files", own), "shared media");
        eq(true, OtherApp.foreign("/sdcard/android/DATA/other/files", own), "case-folded foreign owner");
        eq(false, OtherApp.foreign("/sdcard/ANDROID/data/DEV.NXNATIVE.ANDROID/files", own), "case-folded own path");

        // The app a job names decides; its pack may be on shared storage, which every app can write
        String work = "/storage/1234-ABCD/ROMs/switch2/0100152000022000-work", test = "dev.nxnative.android", release = "dev.bananative.app";
        String scratch = work + "/execcontrol.qemA3P", usual = work + "/android-pack";
        for (String state : new String[] {"pending", "queued", "running", "paused", "failed", "done"}) {
            eq(true, OtherApp.foreignJob(test, state, usual, work, release), "another app's job, " + state);
            eq(false, OtherApp.foreignJob(release, state, scratch, work, release), "this app's job, any pack folder, " + state);
        }
        eq(false, OtherApp.foreignJob("Dev.Bananative.App", "paused", usual, work, release), "the application ID's case");
        eq(true, OtherApp.foreignJob(release, "paused", "/storage/emulated/0/Android/data/" + test + "/files/packs/x", work, release), "a pack this app cannot write");
        // A job.json from before "app": told by its pack
        eq(true, OtherApp.foreignJob("", "paused", scratch, work, release), "the case of 2026-12-24: a test run's scratch pack");
        eq(true, OtherApp.foreignJob("", "pending", work + "/review-6f3213b2-turnip-1/pack", work, release), "a scratch pack one level down");
        eq(true, OtherApp.foreignJob(null, "running", work + "/android-pack/../execcontrol.qemA3P", work, release), "normalized pack path");
        eq(false, OtherApp.foreignJob("", "paused", usual, work, release), "the usual pack beside the dump goes on");
        eq(false, OtherApp.foreignJob("", "paused", usual + "/", work, release), "a trailing slash");
        eq(false, OtherApp.foreignJob("", "paused", work + "/ondevice/fake-pack", work, release), "the simulated engine's pack");
        eq(false, OtherApp.foreignJob("", "paused", "/storage/emulated/0/Android/data/" + release + "/files/packs/x", work, release), "this app's own pack");
        eq(false, OtherApp.foreignJob("", "paused", "/storage/1234-ABCD/packs/mk8", work, release), "a pack folder the player picked elsewhere");
        eq(false, OtherApp.foreignJob("", "paused", work + "-old/pack", work, release), "a sibling whose name starts like the work folder");
        eq(false, OtherApp.foreignJob("", "done", scratch, work, release), "a finished job resumes nothing");
        eq(false, OtherApp.foreignJob("", "paused", "", "", release), "no folders");
        System.out.println("ok " + n);
    }
}
