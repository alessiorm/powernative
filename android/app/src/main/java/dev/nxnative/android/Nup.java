package dev.nxnative.android;

import java.io.Closeable;
import java.io.EOFException;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * A .nup game dump (android/NUP.md; the format's SPEC.md, 1.0-draft), read only, never written. {@link #open} checks the superblock and the TOC's SHA-256 (the TOC
 * is streamed through the hash, not kept) and keeps the package records; a package's tree (exefs/main, main.npdm, whether romfs/ has files) is then read from the
 * TOC by position. Files are read whole or by their first bytes, raw or zstd (Zstd); a whole read is checked against the file's SHA-256.
 * <p>
 * Naming (NUP.md "Naming a package"): {@code <file>.nup:<selector>[/<path>]}, split at the last ".nup:", with the selector {@code base}, {@code update/<version>}
 * or {@code addon/<16 hex digits>}. {@link #parse} reads one, {@link #spec} writes one. No Android classes: the JVM test runs it on the Mac.
 * <p>
 * Reading goes through a {@link Source}: a plain file, or, for a .nup the user picked with the system file picker (no path the app may open without All files
 * access: PickedNup), a descriptor from the {@link #opener} the app installs. Such a file has a stand-in path in app storage that names it wherever a path
 * names a game; nothing exists at that path.
 * <p>
 * A plaintext NSP ({@link Nsp}: a TOC made from it) and an NX archive ({@link Nx}, android/NX.md: its packages, tree and block reads; {@link #nx}) are read through
 * this class too, so every place that takes a .nup takes them, named the same way ({@code game.nx:update/458752/romfs}).
 */
final class Nup {
    static final int BASE = 0, UPDATE = 1, ADDON = 2;
    static final long NONE = 0xFFFFFFFFL;
    /** The most Source.read asks of the channel at once (the size of the temporary direct buffer the JDK keeps per thread) */
    static final int READ_CHUNK = 1 << 20;
    static final String EXT = ".nup";
    /** A plaintext NSP (NSP Box) is read as a NUP file too: {@link Nsp} makes its TOC, its files are extents of it */
    static final String EXT_NSP = ".nsp";
    /** An NX archive (android/NX.md) is read as a NUP file too: {@link Nx} makes its packages, and its tree and file reads are Nx's */
    static final String EXT_NX = Nx.EXT;
    private static final String[] EXTS = {EXT, EXT_NSP, EXT_NX};
    /** The codec of an .nx file's node: its bytes are Nx's blocks, not an extent */
    static final int CODEC_NX = 0x100;
    /** The codec of a file of an .nx's NCA snapshot: a range of an NCA section's file system (NxNca), with no SHA-256 of its own */
    static final int CODEC_NCA = 0x101;

    /** The container extension a file name ends with (".nup", ".nsp" or ".nx", lower case, with something before it), else null */
    static String extOf(String name) {
        if (name == null) return null;
        for (String e : EXTS) if (name.endsWith(e) && name.length() > e.length()) return e;
        return null;
    }

    /** The extension of a file that holds packages of a game (".nup", ".nsp" or ".nx"), for link names and messages; ".nup" for anything else */
    static String extOf(File f) {
        String e = f == null ? null : extOf(f.getName());
        return e != null ? e : EXT;
    }

    /** What messages call a game file: ".nx" for an .nx, else ".nup" (an NSP is read as a .nup, and its messages say so, as before) */
    static String word(File f) { return f != null && Nx.isNx(f.getName()) ? EXT_NX : EXT; }

    /** Whether a file name is a container that may hold a whole game with its updates and add-ons (a .nup or an .nx), not an NSP (one version or one DLC each) */
    static boolean container(String name) {
        String e = extOf(name);
        return EXT.equals(e) || EXT_NX.equals(e);
    }

    /** One package record */
    static final class Pkg {
        final int index, kind, flags;
        final long titleId, version, rootDir, exefsDir;
        long romfsDir;
        long metaOffset, metaSize;   // where its meta block is (icon, name, version...), 0 if it has none
        int program;   // an .nx's program index (NX.md "Programs": program_id & 0xf), 0 for the game's own program and for every .nup / NSP package and add-on

        Pkg(int index, long titleId, long rootDir, long exefsDir, long romfsDir, long version, int kind, int flags) {
            this.index = index;
            this.titleId = titleId;
            this.rootDir = rootDir;
            this.exefsDir = exefsDir;
            this.romfsDir = romfsDir;
            this.version = version;
            this.kind = kind;
            this.flags = flags;
        }

        /** This package's selector: base, update/&lt;version&gt;, addon/&lt;title ID, lower case&gt; (null for another kind) */
        String selector() {
            String pre = program > 0 && kind != ADDON ? "program" + program + "/" : "";
            switch (kind) {
                case BASE: return pre + "base";
                case UPDATE: return pre + "update/" + version;
                case ADDON: return "addon/" + String.format(Locale.ROOT, "%016x", titleId);
                default: return null;
            }
        }
    }

    /** A directory or a file of the TOC */
    static final class Node {
        final boolean dir;
        final long index;   // into dirs[] or files[]
        final String name;
        final long size, extentOffset, extentSize, firstChild, childCount;
        final int codec;
        final byte[] sha256;

        Node(boolean dir, long index, String name, long size, long extentOffset, long extentSize, int codec, byte[] sha256, long firstChild, long childCount) {
            this.dir = dir;
            this.index = index;
            this.name = name;
            this.size = size;
            this.extentOffset = extentOffset;
            this.extentSize = extentSize;
            this.codec = codec;
            this.sha256 = sha256;
            this.firstChild = firstChild;
            this.childCount = childCount;
        }
    }

    /**
     * Where a .nup's bytes come from: a channel read by position (pread), its size, and what identifies its content for the caches (path or document, size, time).
     * close() closes the channel and what it came from (a file, or a descriptor the provider gave).
     */
    static final class Source implements Closeable {
        final FileChannel ch;
        final long size;
        final String key;
        private final Closeable owner;

        Source(FileChannel ch, long size, String key, Closeable owner) { this.ch = ch; this.size = size; this.key = key; this.owner = owner; }

        /**
         * n bytes at pos into b[off..], all of them (EOFException when the file ends first). Read READ_CHUNK bytes at a time: a FileChannel read into a heap
         * buffer goes through a temporary direct buffer as large as the read, which the JDK then keeps cached on the calling thread, and on Android a direct
         * buffer is Java heap. One read of an .nx's 30 MB Manifest (Fire Emblem Fortune's Weave) held 30 MB more on each thread that did it: Home's card checks
         * and the games folders scan at start, several at once, ran out of the 512 MB heap
         */
        void read(long pos, byte[] b, int off, int n) throws IOException {
            for (int done = 0; done < n; ) {
                ByteBuffer bb = ByteBuffer.wrap(b, off + done, Math.min(READ_CHUNK, n - done));
                while (bb.hasRemaining()) {
                    int k = ch.read(bb, pos + (bb.position() - off));
                    if (k < 0) throw new EOFException("the file ends at byte " + (pos + bb.position() - off) + ", before byte " + (pos + n));
                }
                done = bb.position() - off;
            }
        }

        @Override public void close() throws IOException {
            try { ch.close(); } finally { if (owner != null) owner.close(); }
        }
    }

    /** Opens the .nup files that are not plain files (PickedNup: a document picked with the system file picker) */
    interface Opener {
        /** Whether f is one of its stand-in paths (then {@link #open} answers for it; nothing exists at f itself) */
        boolean owns(File f);

        /** f's bytes; an IOException with a sentence when it cannot be opened (moved, deleted, its permission taken back) */
        Source open(File f) throws IOException;

        /**
         * The game files beside f in its folder, as stand-in paths, f's own among them (a games folder's file read through the provider: its folder's .nup,
         * .nsp and .nx files, for {@link #companions}); null when f has no folder the opener can list (a file picked alone)
         */
        default List<File> siblings(File f) { return null; }
    }

    /** Set once per process by the app (NxApp); null on the JVM unless a test sets one */
    static volatile Opener opener;

    /** Whether f is a picked .nup (read through the opener, not by its path) */
    static boolean picked(File f) {
        Opener o = opener;
        return f != null && o != null && o.owns(f);
    }

    /** f's source: the opener's for a picked .nup, else the file's */
    static Source source(File f) throws IOException {
        Opener o = opener;
        if (o != null && o.owns(f)) return o.open(f);
        if (!f.isFile()) throw new IOException(f + " is not a file");
        RandomAccessFile r = new RandomAccessFile(f, "r");
        try {
            return new Source(r.getChannel(), r.length(), f.getAbsolutePath() + "|" + r.length() + "|" + f.lastModified(), r);
        } catch (IOException | RuntimeException e) {
            r.close();
            throw e;
        }
    }

    final File file;
    /** Its source's key when it was read: what changes when the file does (BuildCheck's cache) */
    final String identity;
    final long fileSize, tocOffset, tocSize, blobOffset, dirCount, fileCount, poolOff, poolSize;
    final List<Pkg> packages;
    private final long offDir, offFile, offKids;
    private byte[] synth;   // an NSP's TOC (Nsp.build); null for a .nup, whose TOC is read from the file
    /** An .nx's archive: its tree and its file reads are its own (Nx); null for a .nup or an NSP */
    final Nx nx;

    private Nup(File file, String identity, long fileSize, Nx nx) {
        this.file = file;
        this.identity = identity;
        this.fileSize = fileSize;
        this.tocOffset = 0;
        this.tocSize = 0;
        this.blobOffset = 0;
        this.poolOff = 0;
        this.poolSize = 0;
        this.dirCount = nx.dirCount;
        this.fileCount = nx.fileCount;
        this.packages = nx.packages;
        this.nx = nx;
        offDir = 0;
        offFile = 0;
        offKids = 0;
    }

    private Nup(File file, String identity, long fileSize, long tocOffset, long tocSize, long blobOffset, long dirCount, long fileCount, long poolOff, long poolSize,
                List<Pkg> packages) {
        this.nx = null;
        this.file = file;
        this.identity = identity;
        this.fileSize = fileSize;
        this.tocOffset = tocOffset;
        this.tocSize = tocSize;
        this.blobOffset = blobOffset;
        this.dirCount = dirCount;
        this.fileCount = fileCount;
        this.poolOff = poolOff;
        this.poolSize = poolSize;
        this.packages = Collections.unmodifiableList(packages);
        offDir = 0x30 + 0x40L * packages.size();
        offFile = offDir + 0x18 * dirCount;
        offKids = offFile + 0x50 * fileCount;
    }

    /** Whether a path is a .nup file by its name (ends with ".nup", lower case, as the host's and the tools' split at ".nup:" needs) */
    static boolean isNup(File f) { return f != null && extOf(f.getName()) != null && !f.isDirectory(); }

    /** A .nup named with another case of the extension: the tools and the host would not take it */
    static boolean wrongCase(File f) { return f != null && extOf(f.getName()) == null && extOf(f.getName().toLowerCase(Locale.ROOT)) != null && f.isFile(); }

    /** The lower-case extension a file named with another case of it should have (".nx" for "Game.NX"), null when it has none of them */
    static String rightExt(String name) { return name == null || extOf(name) != null ? null : extOf(name.toLowerCase(Locale.ROOT)); }

    // ---- Naming ----

    private static final Pattern SEL = Pattern.compile("((?:program(?:[0-9]|1[0-5])/)?(?:base|update/[0-9]+|addon/[0-9a-fA-F]{16}))(/.*)?");

    /** A parsed name: the .nup's path, its selector (null: none, the default package) and the path after it ("" when none; no leading '/') */
    static final class Ref {
        final String path, selector, sub;

        Ref(String path, String selector, String sub) { this.path = path; this.selector = selector; this.sub = sub; }

        @Override public String toString() { return selector == null ? path : path + ":" + selector + (sub.isEmpty() ? "" : "/" + sub); }
    }

    /** null when the name has no ".nup:" (".nsp:", ".nx:") and does not end with ".nup" (".nsp", ".nx"); IllegalArgumentException for a bad selector */
    static Ref parse(String spec) {
        if (spec == null) return null;
        int k = -1, el = 0;
        for (String e : EXTS) {   // split at the last ".nup:", ".nsp:" or ".nx:"
            int i = spec.lastIndexOf(e + ":");
            if (i > k) { k = i; el = e.length(); }
        }
        if (k < 0) return extOf(spec) != null ? new Ref(spec, null, "") : null;
        String path = spec.substring(0, k + el), rest = spec.substring(k + el + 1);
        if (rest.isEmpty()) return new Ref(path, null, "");
        Matcher m = SEL.matcher(rest);
        if (!m.matches()) throw new IllegalArgumentException("not a package of a .nup: \"" + rest + "\" (base, update/<version> or addon/<16 hex digits>)");
        String sel = m.group(1), pre = "";
        if (sel.startsWith("program")) {   // an .nx's program n (NX.md "Programs"): program0/ is program 0, an add-on is the application's under any program
            int slash = sel.indexOf('/');
            int prog = Integer.parseInt(sel.substring(7, slash));
            sel = sel.substring(slash + 1);
            if (prog > 0 && !sel.startsWith("addon/")) pre = "program" + prog + "/";
        }
        if (sel.startsWith("addon/")) sel = sel.toLowerCase(Locale.ROOT);
        if (sel.startsWith("update/")) sel = "update/" + Long.parseLong(sel.substring(7));   // no leading zeros
        sel = pre + sel;
        String sub = m.group(2) == null ? "" : m.group(2).substring(1);
        while (sub.endsWith("/")) sub = sub.substring(0, sub.length() - 1);
        return new Ref(path, sel, sub);
    }

    /** The selector of a game version as the tools number it: 0 is the base game, else its update */
    static String versionSelector(long version) { return version == 0 ? "base" : "update/" + version; }

    /** What a full name (&lt;file&gt;:&lt;selector&gt;[/&lt;path&gt;]) names: its file, its package (null: not there) and its node (null: not there) */
    static final class At {
        final Nup nup;
        final Pkg pkg;
        final Node node;

        At(Nup nup, Pkg pkg, Node node) { this.nup = nup; this.pkg = pkg; this.node = node; }
    }

    /** The package and node a full name names; null when it is not a container's name; IOException when the file cannot be read */
    static At at(String spec) throws IOException {
        Ref r;
        try { r = parse(spec); } catch (IllegalArgumentException e) { return null; }
        if (r == null) return null;
        Nup n = open(new File(r.path));
        Pkg p = n.resolve(r.selector);
        return new At(n, p, p == null ? null : n.lookup(p, r.sub));
    }

    /** &lt;file&gt;.nup:&lt;selector&gt;[/&lt;sub&gt;] */
    static String spec(File nup, String selector, String sub) {
        return nup.getAbsolutePath() + ":" + selector + (sub == null || sub.isEmpty() ? "" : "/" + sub);
    }

    // ---- Opening ----

    /**
     * Opened files, least recently used first, bounded by what they keep in memory (CACHE_BYTES, at most CACHE_MAX of them), not by a count: what a .nup keeps
     * is small (its TOC is read from the file), an .nx's is its Catalog, an NSP's its built TOC. A bound of 8 opened every file of a games folder of more games
     * again at each check (Home checks each card)
     */
    private static final Map<String, Nup> cache = new LinkedHashMap<>(16, 0.75f, true);
    private static long cacheBytes;
    static final long CACHE_BYTES = 64L << 20;
    static final int CACHE_MAX = 256;

    /** About what an opened file keeps in memory while cached (its packages and nodes' bookkeeping, plus an NSP's TOC or an .nx's Catalog) */
    long kept() { return 4096 + (synth != null ? synth.length : 0) + (nx != null ? nx.kept() : 0); }

    /** The lock of each file being opened now (by cache key): a second thread that opens the same file waits for the first one's result */
    private static final Map<String, Object> opening = new HashMap<>();

    /**
     * The .nup checked (superblock, TOC SHA-256); cached by path (or picked document), size and time, so a card's checks do not hash the TOC again. Threads that
     * open the same file at once read it once: the others wait and take the cached result (at start Home's check of a card and the games folders scan opened
     * the same .nx together, each reading its whole Manifest)
     */
    static Nup open(File f) throws IOException {
        Nup n;
        String key;
        try (Source src = source(f)) {
            key = f.getAbsolutePath() + "|" + src.key;
            Object lock;
            synchronized (cache) {
                n = cache.get(key);
                if (n != null) return n;
                lock = opening.computeIfAbsent(key, k -> new Object());
            }
            synchronized (lock) {
                try {
                    synchronized (cache) {
                        n = cache.get(key);
                        if (n != null) return n;   // read by the thread this one waited for
                    }
                    n = read(f, src, true);
                    synchronized (cache) {
                        Nup was = cache.put(key, n);
                        if (was != null) cacheBytes -= was.kept();
                        cacheBytes += n.kept();
                        while ((cacheBytes > CACHE_BYTES || cache.size() > CACHE_MAX) && cache.size() > 1) cacheBytes -= cache.remove(cache.keySet().iterator().next()).kept();
                    }
                } finally {
                    synchronized (cache) { opening.remove(key, lock); }
                }
            }
        }
        return n;
    }

    /** Only the superblock and the package records, TOC not hashed: quick, for the UI's "is it a dump" (never for what is read from it) */
    static Nup peek(File f) throws IOException {
        if (f.getName().endsWith(EXT_NSP) || f.getName().endsWith(EXT_NX)) return open(f);   // an NSP's TOC is made from it, an .nx is checked whole at open: kept, as open keeps it
        try (Source src = source(f)) {
            return read(f, src, false);
        }
    }

    private static Nup read(File f, Source r, boolean verify) throws IOException {
        if (f.getName().endsWith(EXT_NX)) return new Nup(f, r.key, r.size, Nx.read(r, f.getName()));   // checked whole at open (Nx), whatever verify says
        {
            long len = r.size;
            boolean nsp = f.getName().endsWith(EXT_NSP);
            if (len < 0x80) throw nsp ? new Nsp.Refused(Nsp.NOT_NSP, f.getName() + " is too short for an NSP") : new IOException(f.getName() + " is too short for a .nup");
            byte[] sb = new byte[0x80];
            r.read(0, sb, 0, sb.length);
            if (sb[0] == 'P' && sb[1] == 'F' && sb[2] == 'S' && sb[3] == '0') {   // a plaintext NSP (Nsp): its TOC is made from it and kept in memory
                Nsp.Built bt = Nsp.build(r, f.getName());
                Nup n = new Nup(f, r.key, len, 0, bt.toc.length, 0, bt.dirs, bt.files, bt.poolOff, bt.poolSize, bt.packages);
                n.synth = bt.toc;
                return n;
            }
            if (sb[0] != 'N' || sb[1] != 'U' || sb[2] != 'P')
                throw nsp ? new Nsp.Refused(Nsp.NOT_NSP, f.getName() + " is not an NSP (no PFS0 header)") : new IOException(f.getName() + " is not a .nup (no NUP magic)");
            if (sb[3] != 1) throw new IOException(f.getName() + " is .nup format " + (sb[3] & 0xff) + "; this app reads format 1");
            int headerSize = u16(sb, 4);
            long tocOff = u64(sb, 8), tocSize = u64(sb, 0x10), blob = u64(sb, 0x38), size = u64(sb, 0x40);
            long pkgCount = u32(sb, 0x48), flags = u32(sb, 0x4C);
            if (headerSize < 0x80) throw new IOException(f.getName() + ": header size " + headerSize);
            if (tocOff != headerSize) throw new IOException(f.getName() + ": the TOC is not right after the header");
            if ((blob & 15) != 0 || tocSize < 0x30 || blob < tocOff + tocSize) throw new IOException(f.getName() + ": the TOC and blob offsets do not fit");
            if (size != len) throw new IOException(f.getName() + " is " + len + " bytes, its header says " + size + ": it is incomplete (still being copied?) or damaged");
            if (flags != 0) throw new IOException(f.getName() + " has flags " + flags + " this app does not know");
            if (pkgCount < 1 || pkgCount > 65536) throw new IOException(f.getName() + " has " + pkgCount + " packages");
            if (0x30 + 0x40 * pkgCount > tocSize) throw new IOException(f.getName() + ": the package records do not fit in the TOC");
            byte[] head = new byte[(int) (0x30 + 0x40 * pkgCount)];
            r.read(tocOff, head, 0, head.length);
            if (verify) {
                MessageDigest h = sha256();
                h.update(head);
                byte[] buf = new byte[1 << 16];
                long at = tocOff + head.length, left = tocSize - head.length;
                while (left > 0) {
                    int n = (int) Math.min(buf.length, left);
                    try { r.read(at, buf, 0, n); } catch (EOFException e) { throw new IOException(f.getName() + ": the TOC ends early"); }
                    h.update(buf, 0, n);
                    at += n;
                    left -= n;
                }
                if (!Arrays.equals(h.digest(), Arrays.copyOfRange(sb, 0x18, 0x38)))
                    throw new IOException(f.getName() + ": its table of contents does not match its SHA-256: the file is damaged");
            }
            if (head[0] != 'T' || head[1] != 'O' || head[2] != 'C' || head[3] != 1) throw new IOException(f.getName() + ": no TOC magic");
            if (u32(head, 4) != pkgCount) throw new IOException(f.getName() + ": the TOC and the header count different packages");
            long dirs = u64(head, 8), files = u64(head, 0x10), poolOff = u64(head, 0x18), poolSize = u64(head, 0x20);
            long kidsEnd = 0x30 + 0x40 * pkgCount + 0x18 * dirs + 0x50 * files;
            if (dirs > tocSize / 0x18 || files > tocSize / 0x50 || kidsEnd > tocSize || poolOff < kidsEnd || poolOff + poolSize > tocSize)
                throw new IOException(f.getName() + ": the TOC's tables do not fit in it");
            List<Pkg> pk = new ArrayList<>();
            int bases = 0;
            for (int i = 0; i < pkgCount; i++) {
                int o = 0x30 + 0x40 * i;
                int kind = head[o + 0x18] & 0xff;
                if (kind >= 5) throw new IOException(f.getName() + ": package " + i + " is of kind " + kind + ", which this app does not know");
                Pkg p = new Pkg(i, u64(head, o), u32(head, o + 8), u32(head, o + 0xC), u32(head, o + 0x10), u32(head, o + 0x14), kind, head[o + 0x19] & 0xff);
                for (long d : new long[] {p.rootDir, p.exefsDir, p.romfsDir})
                    if (d != NONE && d >= dirs) throw new IOException(f.getName() + ": package " + i + " names a directory past the table");
                if (p.rootDir == NONE) throw new IOException(f.getName() + ": package " + i + " has no root");
                long mo = u64(head, o + 0x20), ms = u32(head, o + 0x28);
                if (mo != 0 && ms != 0 && ms <= META_MAX && mo + ms <= len) { p.metaOffset = mo; p.metaSize = ms; }   // a block that doesn't fit is just ignored, it's only used for display
                if (kind == BASE) bases++;
                pk.add(p);
            }
            if (bases > 1) throw new IOException(f.getName() + " has " + bases + " base packages");
            Nup nup = new Nup(f, r.key, len, tocOff, tocSize, blob, dirs, files, poolOff, poolSize, pk);
            for (Pkg p : pk) {
                if ((p.kind == BASE || p.kind == UPDATE) && p.romfsDir == NONE && p.exefsDir != NONE)
                    p.romfsDir = nup.programRomfs(r, p);
            }
            return nup;
        }
    }

    /** Some packers omit romfs_dir for program/<index>/romfs. Match the directory by its indexed ExeFS. */
    private long programRomfs(Source r, Pkg p) throws IOException {
        long programs = childDir(r, p.rootDir, "program");
        if (programs == NONE) return NONE;
        Node dir = node(r, programs);
        long match = NONE;
        for (long i = 0; i < dir.childCount; i++) {
            long id = dirChildId(r, dir, i);
            if (id >= dirCount || childDir(r, id, "exefs") != p.exefsDir) continue;
            if (match != NONE) return NONE;
            match = id;
        }
        return match == NONE ? NONE : childDir(r, match, "romfs");
    }

    private long dirChildId(Source r, Node dir, long i) throws IOException {
        long offset = offKids + 4 * (dir.firstChild + i);
        if (offset + 4 > poolOff) throw new IOException(file.getName() + ": a directory's children past the table");
        return u32(toc(r, offset, 4), 0);
    }

    private long childDir(Source r, long parent, String name) throws IOException {
        Node dir = node(r, parent);
        long match = NONE;
        for (long i = 0; i < dir.childCount; i++) {
            long id = dirChildId(r, dir, i);
            if (id < dirCount && node(r, id).name.equals(name)) {
                if (match != NONE) return NONE;
                match = id;
            }
        }
        return match;
    }

    // ---- NSPs beside an NSP ----

    /**
     * The other NSPs in an NSP game's folder that are of the same game (NSP Box writes each version of a game and each DLC as an NSP of its own), found by what they
     * hold, whatever they are called: a game snapshot with the same program ID, a DLC whose title ID is the game's plus 0x1000 plus an index of 1 to 2000. Sorted by
     * path. A .nup beside the game is one when it has no base package (an update or DLC of its own); one with a base is a game of its own. An .nx is one file per
     * game (NXConvert puts the updates and DLC in it): it has no companions and is never one, so neither an .nx game nor a game beside .nx files opens them here
     * (a games folder of large .nx files was opened whole for each check of each game). Empty for an NSP that is a DLC itself, and for one that cannot be read; a
     * sibling that cannot be read is left out
     */
    static List<Nup> companions(File game) {
        List<Nup> out = new ArrayList<>();
        if (game == null || extOf(game.getName()) == null || EXT_NX.equals(extOf(game.getName()))) return out;   // a game finds the NUP files and NSPs beside it (an update, DLC)
        File parent = game.getAbsoluteFile().getParentFile();
        Opener o = opener;
        List<File> sib = o != null && o.owns(game) ? o.siblings(game) : null;   // a games folder's file read through the provider: its folder's files by stand-in paths
        java.util.function.Predicate<File> part = f -> { String e = extOf(f.getName()); return e != null && !EXT_NX.equals(e) && !f.getName().startsWith("."); };
        File[] l = sib != null ? sib.stream().filter(part).toArray(File[]::new)
                : parent == null ? null : parent.listFiles(f -> f.isFile() && part.test(f));
        if (l == null) return out;
        long app;
        boolean full;   // the game has a base package: the updates of a .nup beside it are versions of it (else they are games of their own)
        try {
            Nup me = open(game);
            if (me.base() == null && me.newest() == null) return out;
            full = me.base() != null;
            app = Long.parseUnsignedLong(me.programId(), 16);
        } catch (IOException | RuntimeException e) {
            return out;
        }
        Arrays.sort(l);
        for (File f : l) {
            if (f.getAbsoluteFile().equals(game.getAbsoluteFile())) continue;
            try {
                Nup n = peek(f);   // the package records only: a .nup beside the game that is not of it is not hashed
                boolean nupFile = container(f.getName());   // a .nup (an .nx is never one: left out above)
                if (nupFile && n.base() != null) continue;   // a .nup with a base package is a game of its own, not a part of this one
                boolean mine = false;
                for (Pkg p : n.packages) {
                    long idx = p.titleId - app - 0x1000;
                    if (p.kind == ADDON && idx > 0 && idx <= 2000) mine = true;
                    else if ((p.kind == BASE || p.kind == UPDATE) && p.titleId == app && (full || !nupFile)) mine = true;
                }
                if (mine) out.add(open(f));
            } catch (IOException | RuntimeException e) {
                // not a NUP file of this game
            }
        }
        return out;
    }

    /** The file that holds a package of a game: the game's own, else the companion NSP that has it (null selector: the game's own) */
    static File holder(File game, String selector) {
        if (selector == null || extOf(game.getName()) == null) return game;
        try {
            if (open(game).find(selector) != null) return game;
        } catch (IOException e) {
            return game;
        }
        for (Nup n : companions(game)) if (n.find(selector) != null) return n.file;
        return game;
    }

    // ---- Packages ----

    /** The base package of the game's own program (program 0; an .nx's other programs: {@link #of(int, int)}) */
    Pkg base() {
        for (Pkg p : packages) if (p.kind == BASE && p.program == 0) return p;
        return null;
    }

    /** The packages of a kind of program 0 (with the add-ons, which are the application's) */
    List<Pkg> of(int kind) { return of(kind, 0); }

    /** The packages of a kind of program n of an .nx (n 0: the game's own; the add-ons under any program) */
    List<Pkg> of(int kind, int program) {
        List<Pkg> out = new ArrayList<>();
        for (Pkg p : packages) if (p.kind == kind && (p.program == program || kind == ADDON) && (kind != ADDON || find(p.selector()) == p)) out.add(p);   // (an add-on: its newest version, find)
        return out;
    }

    /** An .nx's program n's newest package (its highest-version update, else its base), null when it has none */
    Pkg newest(int program) {
        Pkg best = null;
        for (Pkg p : of(UPDATE, program)) if (best == null || p.version > best.version) best = p;
        if (best == null) for (Pkg p : of(BASE, program)) best = p;
        return best;
    }

    /** The package a selector names, null when none (NUP.md: an error for the caller to say) */
    Pkg find(String selector) {
        Pkg hit = null;
        for (Pkg p : packages) {
            if (!selector.equals(p.selector())) continue;
            if (p.kind != ADDON) return p;
            // an add-on: its newest version (an .nx of a console's install can hold an add-on and a later version of it; Horizon installs only the newest)
            if (hit == null || p.version > hit.version) hit = p;
        }
        return hit;
    }

    /** No selector: the highest-version update, else the base */
    Pkg newest() { return newest(0); }

    /** The package a name's selector picks (null selector: newest) */
    Pkg resolve(String selector) { return selector == null ? newest() : find(selector); }

    /**
     * The game's program ID (16 upper-case hex digits): the base package's main.npdm (its ACI0, as for a folder), else the base's record, else the first
     * update's (an update-only .nup). The NPDM is what the folder path reads; the record is the dump tool's verbatim ID
     */
    String programId() throws IOException {
        Pkg p = base();
        if (p == null) p = newest();
        if (p == null) throw new IOException(file.getName() + " has neither a base package nor an update");
        Node npdm = lookup(p, "exefs/main.npdm");
        if (npdm != null && !npdm.dir) return Pack.programId(read(npdm, -1), file.getName() + ":" + p.selector() + "/exefs/main.npdm");
        return String.format(Locale.ROOT, "%016X", p.titleId);
    }

    // ---- The tree ----

    private Node node(Source r, long id) throws IOException {
        if (id < dirCount) {
            byte[] b = toc(r, offDir + 0x18 * id, 0x18);
            return new Node(true, id, name(r, u32(b, 0), u32(b, 4)), 0, 0, 0, 0, null, u32(b, 8), u32(b, 12));
        }
        long fi = id - dirCount;
        if (fi >= fileCount) throw new IOException(file.getName() + ": node " + id + " past the tables");
        byte[] b = toc(r, offFile + 0x50 * fi, 0x50);
        long size = u64(b, 8), eo = u64(b, 0x10), es = u64(b, 0x18);
        int codec = b[0x40] & 0xff;
        if (codec > 2 || (codec == 2 && (size <= 0 || es <= 0 || b[0x41] != 0))) throw new IOException(file.getName() + ": a file of codec " + codec + ", which this app does not read");
        if (es > 0 && (eo < blobOffset || eo + es > fileSize || eo + es < eo)) throw new IOException(file.getName() + ": a file's extent is outside the blob region");
        return new Node(false, fi, name(r, u32(b, 0), u32(b, 4)), size, eo, es, codec, Arrays.copyOfRange(b, 0x20, 0x40), 0, 0);
    }

    private String name(Source r, long off, long len) throws IOException {
        if (off + len > poolSize || len > 4096) throw new IOException(file.getName() + ": a name outside the string pool");
        return new String(toc(r, poolOff + off, (int) len), StandardCharsets.UTF_8);
    }

    private byte[] toc(Source r, long off, int n) throws IOException {
        if (off + n > tocSize) throw new IOException(file.getName() + ": a TOC read past its end");
        if (synth != null) return Arrays.copyOfRange(synth, (int) off, (int) off + n);
        byte[] b = new byte[n];
        r.read(tocOffset + off, b, 0, n);
        return b;
    }

    /** A directory's entries */
    List<Node> children(Node dir) throws IOException {
        List<Node> out = new ArrayList<>();
        if (!dir.dir) return out;
        try (Source r = source(file)) {
            if (nx != null) return nx.children(r, dir);
            long kids = (offKids + 4 * (dir.firstChild + dir.childCount));
            if (kids > poolOff) throw new IOException(file.getName() + ": a directory's children past the table");
            byte[] ids = toc(r, offKids + 4 * dir.firstChild, (int) (4 * dir.childCount));
            for (int i = 0; i < dir.childCount; i++) out.add(node(r, u32(ids, 4 * i)));
        }
        return out;
    }

    /** A directory by its index (a package's root, exefs or romfs) */
    Node dir(long index) throws IOException {
        if (index == NONE) return null;
        try (Source r = source(file)) {
            return nx != null ? nx.dir(r, index) : node(r, index);
        }
    }

    /** The node at a path inside a package ("exefs/main", "romfs"), null when there is none. exefs and romfs go through the package record (SPEC §3.1.3) */
    Node lookup(Pkg p, String path) throws IOException {
        String[] parts = path.isEmpty() ? new String[0] : path.split("/");
        Node at;
        int i = 0;
        if (parts.length > 0 && parts[0].equals("exefs")) { at = dir(p.exefsDir); i = 1; }
        else if (parts.length > 0 && parts[0].equals("romfs")) { at = dir(p.romfsDir); i = 1; }
        else at = dir(p.rootDir);
        for (; at != null && i < parts.length; i++) {
            if (parts[i].isEmpty()) continue;
            Node next = null;
            for (Node c : children(at)) if (c.name.equals(parts[i])) { next = c; break; }
            at = next;
        }
        return at;
    }

    /** A file's bytes: max &lt; 0 all of them (checked against its SHA-256), else at least its first max bytes (fewer when it is shorter) */
    byte[] read(Node f, long max) throws IOException {
        if (f.dir) throw new IOException(f.name + " is a directory");
        if (nx != null) {   // block by block, each slice's CRC-32C checked (a whole read: the SHA-256 too)
            try (Source r = source(file)) {
                return nx.read(r, f, max);
            }
        }
        if (f.size == 0) return new byte[0];
        if ((f.codec != 2 && f.extentSize > Integer.MAX_VALUE - 16) || (max < 0 && f.size > Integer.MAX_VALUE - 16)) throw new IOException(f.name + " is too large to read into memory");
        byte[] out;
        try (Source r = source(file)) {
            if (f.codec == 0) {
                if (f.extentSize != f.size) throw new IOException(f.name + ": a raw extent of another size than the file");
                int n = (int) (max < 0 ? f.size : Math.min(f.size, max));
                out = new byte[n];
                r.read(f.extentOffset, out, 0, n);
                if (max >= 0) return out;
            } else if (f.codec == 2) {
                long n = max < 0 ? f.size : Math.min(f.size, max);
                if (n > Integer.MAX_VALUE - 16) throw new IOException(f.name + " is too large to read into memory");
                byte[] result = new byte[(int) n];
                int[] pos = {0};
                lz4bTo(r, f, n, (b, off, len) -> {
                    System.arraycopy(b, off, result, pos[0], len);
                    pos[0] += len;
                });
                out = result;
                if (max >= 0) return out;
            } else {
                if (max >= 0) {   // a head (an NSO's build ID, 0x60 bytes of a module of tens of MiB): only the extent's first pieces, not the whole compressed file (Forgejo #214, second path)
                    for (long take = Math.min(f.extentSize, HEAD_EXTENT); ; take = Math.min(f.extentSize, take * 4)) {
                        byte[] z = new byte[(int) take];
                        r.read(f.extentOffset, z, 0, z.length);
                        try {
                            return Zstd.decode(z, 0, z.length, max);
                        } catch (IOException e) {
                            if (take >= f.extentSize || e.getMessage() == null || !e.getMessage().contains("past the end")) throw e;
                        }
                    }
                }
                byte[] z = new byte[(int) f.extentSize];
                r.read(f.extentOffset, z, 0, z.length);
                out = Zstd.decode(z, 0, z.length, max);
                if (out.length != f.size) throw new IOException(f.name + ": decompressed to " + out.length + " bytes, the TOC says " + f.size);
            }
        } catch (IOException e) {
            throw new IOException(file.getName() + ": " + f.name + ": " + e.getMessage(), e);
        }
        if (synth == null && !Arrays.equals(sha256().digest(out), f.sha256)) throw new IOException(file.getName() + ": " + f.name + " does not match its SHA-256: the file is damaged");
        return out;
    }

    /** How much of a zstd extent {@link #read} takes first for a head (it takes four times more while the blocks reach past it) */
    static final long HEAD_EXTENT = 256L << 10;

    /** The largest zstd window {@link #hashTo} keeps in memory; a frame with a larger one (a single-segment frame's window is its whole file) is read whole */
    static final long STREAM_WINDOW = 32L << 20;

    /**
     * A file's bytes into h (and checked against its SHA-256), like {@code h.update(read(f, -1))} without holding the content: a raw file in 1 MiB pieces, a zstd
     * file through a window of the frame's own size (Zstd.decodeTo). The compressed extent is still read whole (the decoder indexes it); only the content, the
     * big part, is not kept. A frame with a window above STREAM_WINDOW falls back to read.
     */
    void hashTo(Node f, MessageDigest h) throws IOException {
        if (f.dir) throw new IOException(f.name + " is a directory");
        if (nx != null) {
            try (Source r = source(file)) {
                nx.hashTo(r, f, h);
                return;
            }
        }
        if (f.size == 0) return;
        MessageDigest own = sha256();
        long[] n = {0};
        Zstd.Sink sink = (b, off, len) -> { own.update(b, off, len); h.update(b, off, len); n[0] += len; };
        try (Source r = source(file)) {
            if (f.codec == 0) {
                if (f.extentSize != f.size) throw new IOException(f.name + ": a raw extent of another size than the file");
                byte[] buf = new byte[1 << 20];
                for (long at = 0; at < f.size; at += buf.length) {
                    int k = (int) Math.min(buf.length, f.size - at);
                    r.read(f.extentOffset + at, buf, 0, k);
                    sink.accept(buf, 0, k);
                }
            } else if (f.codec == 2) {
                lz4bTo(r, f, f.size, sink);
            } else {
                if (f.extentSize > Integer.MAX_VALUE - 16) throw new IOException(f.name + " is too large to read into memory");
                byte[] z = new byte[(int) f.extentSize];
                r.read(f.extentOffset, z, 0, z.length);
                try {
                    Zstd.decodeTo(z, 0, z.length, STREAM_WINDOW, sink);
                } catch (IOException e) {
                    if (n[0] != 0 || e.getMessage() == null || !e.getMessage().contains(Zstd.WINDOW_TOO_LARGE)) throw e;
                    h.update(read(f, -1));   // nothing was given out yet: the whole-file way (the SHA-256 is checked in it)
                    return;
                }
                if (n[0] != f.size) throw new IOException(f.name + ": decompressed to " + n[0] + " bytes, the TOC says " + f.size);
            }
        } catch (IOException e) {
            throw new IOException(file.getName() + ": " + f.name + ": " + e.getMessage(), e);
        }
        if (synth == null && !Arrays.equals(own.digest(), f.sha256)) throw new IOException(file.getName() + ": " + f.name + " does not match its SHA-256: the file is damaged");
    }

    /** Read a prefix or stream the whole file, checking each LZ4B block's extent before reading it. */
    private static void lz4bTo(Source r, Node f, long wanted, Zstd.Sink sink) throws IOException {
        if (f.extentSize < 16) throw new IOException("truncated LZ4B header");
        byte[] header = new byte[16];
        r.read(f.extentOffset, header, 0, header.length);
        long shift = u32(header, 4), count = u32(header, 8);
        if (u32(header, 0) != 0x42345a4cL || shift < 12 || shift > 16 || u32(header, 12) != 0)
            throw new IOException("invalid LZ4B header");
        int blockSize = 1 << shift;
        long table = 16 + 8 * (count + 1);
        byte[] offset = new byte[8];
        if (count != (f.size - 1) / blockSize + 1 || table > f.extentSize)
            throw new IOException("invalid LZ4B offset table");
        r.read(f.extentOffset + 16, offset, 0, 8);
        long first = u64(offset, 0);
        r.read(f.extentOffset + table - 8, offset, 0, 8);
        if (first != table || u64(offset, 0) != f.extentSize)
            throw new IOException("invalid LZ4B extent bounds");
        for (long block = 0, pos = 0; pos < wanted; block++, pos += blockSize) {
            r.read(f.extentOffset + 24 + block * 8, offset, 0, 8);
            long end = u64(offset, 0);
            int size = (int) Math.min(blockSize, f.size - pos);
            if (end <= first || end > f.extentSize || end - first > size)
                throw new IOException("invalid LZ4B block bounds at " + block);
            byte[] data = new byte[(int) (end - first)];
            r.read(f.extentOffset + first, data, 0, data.length);
            if (data.length < size) data = Nx.NxNca.lz4(data, size);
            sink.accept(data, 0, (int) Math.min(size, wanted - pos));
            first = end;
        }
    }

    // ---- Little-endian fields ----

    // ---- The meta block (SPEC section 5): the icon, version and publisher the game cards show ----

    static final int META_MAX = 8 << 20;
    /** The parts of a meta block the cards use. The icon is the image file's bytes (a JPEG or PNG, 256x256 like on the console). Anything missing is null */
    static final class Meta {
        byte[] icon;
        String version, title, publisher;

        /**
         * Reads a meta block: a list of records, each a type, a size and the data. In the spec the icon is type 3, the version 4, the title 5 and the publisher 6.
         * Since 2026-11-04 the nup packer writes every type one too low (a55uka/nup 1d904e10 made its constants an enum starting at 0). The spec has no type 0,
         * so if a file has a type 0 record anywhere, we read it with the shifted numbers. Types we don't know are skipped.
         */
        static Meta parse(byte[] b) { return parse(b, shifted(b)); }

        /** True if the block has a type 0 record, which means it was written by the packer version with the shifted numbers */
        static boolean shifted(byte[] b) {
            if (b == null) return false;
            for (int o = 0; o + 8 <= b.length; ) {
                long n = u32(b, o + 4);
                if (n > b.length - o - 8) break;
                if (u16(b, o) == 0) return true;
                o += 8 + (int) n;
            }
            return false;
        }

        static Meta parse(byte[] b, boolean shifted) {
            int shift = shifted ? 1 : 0;
            Meta m = new Meta();
            for (int o = 0; o + 8 <= b.length; ) {
                int t = u16(b, o) + shift; long n = u32(b, o + 4);
                if (n > b.length - o - 8) break;
                int at = o + 8, len = (int) n;
                switch (t) {
                    case 3: if (len > 4 && (b[at] & 0xff) == 0xFF && (b[at + 1] & 0xff) == 0xD8 || len > 8 && (b[at] & 0xff) == 0x89 && b[at + 1] == 'P') m.icon = Arrays.copyOfRange(b, at, at + len); break;   // the spec asks to check the image's first bytes rather than trust the type
                    case 4: m.version = text(b, at, len); break;
                    case 5: m.title = text(b, at, len); break;
                    case 6: m.publisher = text(b, at, len); break;
                    default: break;
                }
                o = at + len;
            }
            return m;
        }

        private static String text(byte[] b, int at, int len) {
            String s = new String(b, at, len, StandardCharsets.UTF_8).trim();
            return s.isEmpty() ? null : s;
        }
    }

    /** The raw bytes of a package's meta block, or null if it has none */
    byte[] metaBlock(Pkg p) throws IOException {
        if (p.metaSize == 0) return null;
        byte[] b = new byte[(int) p.metaSize];
        try (Source r = source(file)) { r.read(p.metaOffset, b, 0, b.length); }
        return b;
    }

    /**
     * The game's details as the cards show them. The icon, title and publisher come from the base package (or the first package if there's no base, as the spec
     * says), the version from the newest update (or the base). If one package lacks something, the other one is used.
     */
    Meta gameMeta() throws IOException { return gameMeta(0); }

    Meta gameMeta(int program) throws IOException {
        if (nx != null) {
            try (Source r = source(file)) {
                return nx.meta(r, program);
            }
        }
        Pkg app = null, upd = null;
        for (Pkg p : packages) {
            if (p.kind == BASE && app == null) app = p;
            if (p.kind == UPDATE && (upd == null || p.version > upd.version)) upd = p;
        }
        if (app == null && !packages.isEmpty()) app = packages.get(0);
        byte[] ab = app == null ? null : metaBlock(app), ub = upd == null || upd == app ? null : metaBlock(upd);
        boolean shifted = Meta.shifted(ab) || Meta.shifted(ub);   // the shifted numbering applies to the whole file, also to blocks without a type 0 record
        Meta out = new Meta(), a = ab == null ? null : Meta.parse(ab, shifted), u = ub == null ? null : Meta.parse(ub, shifted);
        for (Meta m : new Meta[] {a, u}) {
            if (m == null) continue;
            if (out.icon == null) out.icon = m.icon;
            if (out.title == null) out.title = m.title;
            if (out.publisher == null) out.publisher = m.publisher;
        }
        out.version = u != null && u.version != null ? u.version : a != null ? a.version : null;
        return out;
    }

    static MessageDigest sha256() {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    static int u16(byte[] b, int o) { return (b[o] & 0xff) | (b[o + 1] & 0xff) << 8; }

    static long u32(byte[] b, int o) { return Zstd.le32(b, o) & 0xffffffffL; }

    static long u64(byte[] b, int o) { return u32(b, o) | u32(b, o + 4) << 32; }
}
