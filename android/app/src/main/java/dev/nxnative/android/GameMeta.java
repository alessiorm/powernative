package dev.nxnative.android;

import android.content.Context;
import android.content.res.Resources;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.os.Handler;
import android.os.Looper;
import android.util.LruCache;

import java.io.File;
import java.io.IOException;
import java.util.function.Consumer;
import java.util.function.IntSupplier;

/**
 * The icon, version and publisher of a game, for the game cards: what a .nup carries (Nup.gameMeta), or a folder dump's control data (DumpLayout.controlDir,
 * Nacp: control.nacp and icon_&lt;Language&gt;.dat, in the phone's language). Read off the main thread (Background.META for what is kept, then
 * Background.META_READ for the game files, one at a time each), handed to the card on the main thread.
 * <ul>
 * <li>Kept on disk between runs (MetaKeep, in the app's cache folder, keepDir): by the game's path and the phone's language, with the identity of the files it
 *     was read from (path or document, size, time) and of the app build, and the icon's own bytes. A start shows what is kept at once (an older build's too),
 *     then reads the files only when that identity changed (a .nup's identity is a stat, or one descriptor of a picked file: no container is opened for an
 *     unchanged game). A card built again in this run shows what it showed before at once, on the main thread.</li>
 * <li>The icon is decoded at the size it is shown at, at most {@link #iconPx} on a side (the largest Home tile, selected or lifted; inSampleSize, then a last
 *     scale), never larger; the original bytes stay on disk, so its quality is the original's up to that size. Decoded icons are kept in memory, at most
 *     {@link #MEM_BYTES}, least recently used first out.</li>
 * </ul>
 */
final class GameMeta {
    final Bitmap icon;
    final String version, publisher;

    private GameMeta(Bitmap icon, String version, String publisher) { this.icon = icon; this.version = version; this.publisher = publisher; }

    /** For example "1.8.0 · Nintendo", with whatever parts it has; null if it has neither */
    String line() {
        String s = (version != null ? version : "") + (version != null && publisher != null ? " · " : "") + (publisher != null ? publisher : "");
        return s.isEmpty() ? null : s;
    }

    /** Where the details are kept between runs (NxApp: the app's cache folder; null: not kept) */
    static volatile File keepDir;
    /** The app build (NxApp: BuildConfig.NX_COMMIT): another build reads each game's details again once, showing what an older one kept until then */
    static volatile String appVersion = "";

    private static final Handler main = new Handler(Looper.getMainLooper());

    /** The decoded icons' memory: at most this many bytes (an eighth of the heap, at most 32 MiB) */
    static final int MEM_BYTES = (int) Math.min(32L << 20, Runtime.getRuntime().maxMemory() / 8);
    private static final LruCache<String, Bitmap> icons = new LruCache<String, Bitmap>(MEM_BYTES) {
        @Override protected int sizeOf(String k, Bitmap b) { return b.getAllocationByteCount(); }
    };

    /**
     * The largest side an icon is shown at, in pixels: the selected tile of Home's sideways row (MainActivity.gameRow: at most 180 dp, or 56 % of the screen's width
     * on a tall screen, grown 1.2 times when selected), or a grid tile (HomeLayout: at most 190 dp, lifted 1.06 times in move mode); the game page's is smaller
     */
    static int iconPx() {
        Resources r = Resources.getSystem();
        float row = Math.max(180f, r.getConfiguration().screenWidthDp * 0.56f) * 1.2f, grid = 190f * 1.06f;
        return Math.max(64, Math.round(Math.max(row, grid) * r.getDisplayMetrics().density));
    }

    /** Reads the game's details and passes them to done on the main thread. Does nothing for a dump without them, or one that can't be read */
    static void load(File dump, Consumer<GameMeta> done) { load(dump, "", () -> 0, done); }

    static void load(Context c, Game game, Consumer<GameMeta> done) {
        load(c, game, done, null);
    }

    static void load(Context c, Game game, Consumer<GameMeta> done, Consumer<String> edition) {
        boolean switched = Edition.on(c, game.titleId);
        String tag = game.titleId + (switched ? ":program1" : "");
        load(new File(game.gameDir), tag, () -> {
            String program1 = Edition.metadataTitle(game, switched);
            // Report the selected title even on a metadata cache hit or when there is no icon.
            if (switched && edition != null)
                main.post(() -> edition.accept(program1 != null ? program1 : game.titleId));
            return program1 == null ? 0 : 1;
        }, done);
    }

    /** Resolve the edition on the metadata thread. The callback can receive the cached details before the freshly read ones. */
    private static void load(File dump, String tag, IntSupplier program, Consumer<GameMeta> done) {
        if (Nx.isNx(dump.getName())) tag += ":nx-edition";
        String language = Nacp.phoneLanguage();
        String keptAs = MetaKeep.keptAs(dump.getAbsolutePath(), tag, language);
        Shown was = shown.get(keptAs);
        boolean onMain = Looper.myLooper() == Looper.getMainLooper();
        if (was != null && onMain) done.accept(was.meta);   // a card built again (Home's row is rebuilt whenever a card's state changes): its icon at once, no blank tile
        // Two queues, so every card's kept details show before any game file is read: one queue for both made the last tile wait for every other game's
        // identity check (a stat on the SD card, a picked file's descriptor), edition selection and any read (a .nup's TOC, an .nx)
        Background.META.execute(() -> {
            MetaKeep.Kept kept = was == null ? MetaKeep.load(keepDir, keptAs) : null;
            if (kept != null && kept.has) post(keptAs, kept, done);
            else if (was != null && !onMain) main.post(() -> done.accept(was.meta));
            String keptKey = was != null ? was.key : kept != null ? kept.key : null;
            Background.META_READ.execute(() -> {
                int selected = program.getAsInt();
                boolean nup = Nup.isNup(dump) || Nup.picked(dump);
                File folder = !nup && dump.isDirectory() ? Edition.controlDir(dump, selected) : null;
                String key = MetaKeep.identity(nup ? nupKey(dump) : MetaKeep.folderKey(folder), appVersion);
                if (key == null) return;   // cannot be read now (or no details): what is kept stays (the card's check says what is wrong)
                if (key.equals(keptKey)) return;   // unchanged (and read by this app build): what is kept is what the files say
                MetaKeep.Kept k = read(dump, nup, selected, language, folder, key);
                MetaKeep.keep(keepDir, keptAs, k);
                if (k.has) post(keptAs, k, done);
                else shown.remove(keptAs);
            });
        });
    }

    /** What a card showed last and the identity it was read from, by keptAs */
    private static final class Shown {
        final GameMeta meta;
        final String key;
        Shown(GameMeta meta, String key) { this.meta = meta; this.key = key; }
    }
    private static final java.util.Map<String, Shown> shown = new java.util.concurrent.ConcurrentHashMap<>();

    private static void post(String keptAs, MetaKeep.Kept k, Consumer<GameMeta> done) {
        GameMeta m = new GameMeta(k.icon == null ? null : icon(keptAs + "\n" + k.key, k.icon), k.version, k.publisher);
        if (m.icon == null && m.version == null && m.publisher == null) return;
        shown.put(keptAs, new Shown(m, k.key));
        main.post(() -> done.accept(m));
    }

    /** The details as the files have them (the icon's bytes as they are) */
    private static MetaKeep.Kept read(File dump, boolean nup, int program, String language, File folder, String key) {
        try {
            if (nup) {
                Nup archive = Nup.peek(dump);
                Nup.Meta m = archive.nx == null ? archive.gameMeta() : NxGameMeta.read(archive, program, language);
                return kept(key, m.icon, m.version, m.publisher);
            }
            Nacp.Control c = folder == null ? null : Nacp.read(folder, language);
            return c == null ? new MetaKeep.Kept(key, false, null, null, null) : kept(key, c.icon, c.version, c.publisher);
        } catch (IOException | RuntimeException e) {
            return new MetaKeep.Kept(key, false, null, null, null);
        }
    }

    private static MetaKeep.Kept kept(String key, byte[] icon, String version, String publisher) {
        boolean has = icon != null || version != null || publisher != null;
        return new MetaKeep.Kept(key, has, version, publisher, icon);
    }

    /** What changes when a .nup's details may: its source's key (path or document, size, time); null when it cannot be opened */
    private static String nupKey(File dump) {
        try (Nup.Source s = Nup.source(dump)) { return s.key; } catch (IOException | RuntimeException e) { return null; }
    }

    /** The icon decoded at most iconPx() on a side (kept in memory by its card and file identity) */
    private static Bitmap icon(String memKey, byte[] b) {
        int px = iconPx();
        memKey += "\n" + px;
        Bitmap hit = icons.get(memKey);
        if (hit != null) return hit;
        Bitmap bm = decode(b, px);
        if (bm != null) icons.put(memKey, bm);
        return bm;
    }

    /** An image's bytes decoded no larger than max on a side: the largest power-of-two step down that stays at least max, then scaled to max */
    static Bitmap decode(byte[] b, int max) {
        BitmapFactory.Options o = new BitmapFactory.Options();
        o.inJustDecodeBounds = true;
        BitmapFactory.decodeByteArray(b, 0, b.length, o);
        int side = Math.max(o.outWidth, o.outHeight);
        if (side <= 0) return null;
        int sample = 1;
        while (side / (sample * 2) >= max) sample *= 2;
        BitmapFactory.Options d = new BitmapFactory.Options();
        d.inSampleSize = sample;
        Bitmap bm = BitmapFactory.decodeByteArray(b, 0, b.length, d);
        if (bm == null) return null;
        int s = Math.max(bm.getWidth(), bm.getHeight());
        if (s <= max) return bm;
        float k = max / (float) s;
        Bitmap out = Bitmap.createScaledBitmap(bm, Math.max(1, Math.round(bm.getWidth() * k)), Math.max(1, Math.round(bm.getHeight() * k)), true);
        if (out != bm) bm.recycle();
        return out;
    }
}
