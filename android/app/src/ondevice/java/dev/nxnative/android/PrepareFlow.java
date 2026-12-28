package dev.nxnative.android;

/** Decisions shared by the dump check and the progress sheet. Nothing here survives the launcher. */
final class PrepareFlow<T> {
    // A user-requested shader build writes a new app pack. Include known stale code in
    // that job before Home can schedule a second update. Unknown keys require Prepare again.
    static boolean rewrite(boolean blocked, Boolean current, boolean again, boolean shaders, boolean automatic) {
        return blocked || (again && !Boolean.TRUE.equals(current))
                || (!automatic && shaders && Boolean.FALSE.equals(current));
    }

    private String key;
    private T play;

    void follow(String job, T request) {
        key = job;
        play = request;
    }

    void observing(String job) {
        if (key != null && !key.equals(job)) cancel();
    }

    void cancel() {
        key = null;
        play = null;
    }

    /** Consume once, even if the request lost focus or the queue advanced to another job. */
    T finish(String job, boolean foreground) {
        T result = foreground && job.equals(key) ? play : null;
        cancel();
        return result;
    }
}
