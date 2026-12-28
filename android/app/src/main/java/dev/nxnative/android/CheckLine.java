package dev.nxnative.android;

import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.Executor;

/**
 * Home's checks of its games, on a few threads instead of one per tile, the one the player looks at first. Each check waits here under its key (the game check); a free thread
 * takes the preferred key's when it waits, else the oldest. {@link #clear} drops queued work on a manual rescan. Plain Java: the JVM test
 * runs it on the Mac.
 */
final class CheckLine {
    private static final class Entry {
        final Object key;
        final Runnable work;
        Entry(Object key, Runnable work) { this.key = key; this.work = work; }
    }

    private final Executor threads;
    private final List<Entry> waiting = new ArrayList<>();
    private Object first;

    CheckLine(Executor threads) { this.threads = threads; }

    void add(Object key, Runnable work) {
        synchronized (this) { waiting.add(new Entry(key, work)); }
        threads.execute(this::next);   // one turn per check; a turn whose check was dropped finds nothing or takes a later one, whose own turn then finds nothing
    }

    /** The key whose check goes before the others, null: none */
    synchronized void prefer(Object key) { first = key; }

    synchronized void clear() { waiting.clear(); }

    private void next() {
        Entry e;
        synchronized (this) {
            if (waiting.isEmpty()) return;
            int at = 0;
            for (int i = 0; i < waiting.size(); i++) if (waiting.get(i).key == first) { at = i; break; }
            e = waiting.remove(at);
        }
        e.work.run();
    }
}
