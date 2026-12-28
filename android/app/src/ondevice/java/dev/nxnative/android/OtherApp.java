package dev.nxnative.android;

/**
 * Each app's packs live in its own Android/data/&lt;package&gt; folder, which no other app may write. A build job sits beside the game files (&lt;title ID&gt;-work),
 * where every app that builds the game finds it: a job another app left there names a pack in that app's folder, and resuming it stops at the first write
 * (PermissionError, 2026-12-15: 0.2.2.1 resumed a 0.3.0 test app's paused job of Ori and the Blind Forest). A pack on shared storage can be written, and then the
 * wrong one is: the release resumed a test run's job and rebuilt that run's scratch pack, which became the game's (Mario Kart 8 Deluxe, 2026-12-24). So a job names
 * the app that made it (Job "app"), and Prepare starts its own job instead of another app's.
 */
final class OtherApp {
    private OtherApp() { }

    private static final java.util.regex.Pattern DATA = java.util.regex.Pattern.compile("/Android/data/([^/]+)", java.util.regex.Pattern.CASE_INSENSITIVE);

    /** The package whose Android/data folder holds this path, null when the path is in no app's folder */
    static String owner(String path) {
        if (path == null) return null;
        path = new java.io.File(path).toPath().normalize().toString().replace(java.io.File.separatorChar, '/');
        // Android shared storage resolves Android/data regardless of case.
        java.util.regex.Matcher m = DATA.matcher(path);
        return m.find() ? m.group(1) : null;
    }

    /** Whether this path is in another app's Android/data folder (a pack this app cannot write) */
    static boolean foreign(String path, String ownPackage) {
        String o = owner(path);
        return o != null && !o.equalsIgnoreCase(ownPackage);
    }

    /**
     * Whether a job is another app's. app: the application ID it names ("" in a job.json from before that field). Such an old job is told by its pack: in another
     * app's folder, or, while it is unfinished, a folder of the job's own work folder that is not the usual android-pack (a test run's scratch pack). Remembering the
     * job's path says nothing: every app writes the same file. An old job refused wrongly costs little: the new one finds the same pack and the finished shaders again
     */
    static boolean foreignJob(String app, String state, String pack, String work, String ownPackage) {
        if (foreign(pack, ownPackage)) return true;
        if (app != null && !app.isEmpty()) return !app.equalsIgnoreCase(ownPackage);
        if ("done".equals(state) || pack == null || pack.isEmpty() || work == null || work.isEmpty()) return false;
        java.nio.file.Path w = new java.io.File(work).toPath().normalize(), p = new java.io.File(pack).toPath().normalize();
        return p.startsWith(w) && !p.equals(w.resolve("android-pack")) && !p.equals(w.resolve("ondevice/fake-pack"));
    }
}
