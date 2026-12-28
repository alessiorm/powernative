package dev.nxnative.android;

import java.io.File;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.function.Consumer;

/** Process-local Home results. Only the UI thread touches the map or delivers results.
 * A rebuilt tile takes over the pending callbacks, including between the two stages. */
final class HomeChecks<T> {
    static long[] stamp(File game, File pack, String chain, boolean saveGone) {
        File shaders = new File(pack, "shaders/v-" + chain);
        File manifest = new File(pack, "pack.tsv");
        return new long[] {game.lastModified(), game.length(), game.isDirectory() ? new File(game, "updates").lastModified() : 0,
                pack.lastModified(), manifest.lastModified(), manifest.length(), new File(pack, "shaders").lastModified(),
                new File(shaders, "dmsh_vk.lib").lastModified(), new File(shaders, "inputs.tsv").lastModified(),
                saveGone ? 1 : 0};
    }

    static final class Entry<T> {
        final String title;
        final List<String> inputs;
        private T state;
        private Boolean updateCode;
        private Consumer<T> onState;
        private Consumer<Boolean> onCode;

        Entry(String title, List<String> inputs) { this.title = title; this.inputs = inputs; }
        boolean complete() { return updateCode != null; }
        T result() { return state; }

        void bind(Consumer<T> show, Consumer<Boolean> finish) {
            if (state == null) onState = show;
            else show.accept(state);
            if (!complete()) onCode = finish;
            else finish.accept(updateCode);
        }

        void publish(T value) {
            state = value;
            Consumer<T> show = onState;
            onState = null;
            if (show != null) show.accept(value);
        }

        void finish(boolean update) {
            updateCode = update;
            Consumer<Boolean> finish = onCode;
            onCode = null;
            if (finish != null) finish.accept(update);
        }
    }

    private final Map<String, Entry<T>> entries = new HashMap<>();

    Entry<T> find(String path) { return entries.get(path); }

    Entry<T> get(String path, String title, List<String> inputs) {
        Entry<T> e = find(path);
        if (e == null || !e.title.equals(title) || !e.inputs.equals(inputs)) {
            e = new Entry<>(title, inputs);
            entries.put(path, e);
        }
        return e;
    }

    void invalidate(String title) { entries.values().removeIf(e -> e.title.equals(title)); }
    void retain(java.util.Set<String> paths) { entries.keySet().retainAll(paths); }
    void clear() { entries.clear(); }
}
