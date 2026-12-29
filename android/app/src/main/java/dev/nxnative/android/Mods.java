package dev.nxnative.android;

import java.io.BufferedInputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;
import java.util.Locale;
import java.util.Set;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Data mods for any game: folders of replacement files laid over the game's RomFS by the host (DM_ROMFS_OVERLAY, a colon list:
 * the first folder that has a file wins, then the dump). Each mod is a folder of the player's own, &lt;files&gt;/mods/&lt;title ID&gt;/&lt;name&gt;/, made from a .zip
 * ({@link #importZip}); the dump and the save are never touched. No Android classes: ModsJvmTest runs it on the JVM.
 * <ul>
 * <li>Prefer a single explicit romfs tree, including title-scoped packages. Otherwise accept a flat tree or a known wrapper.</li>
 * <li>Entries are written only inside the mod's folder (a path with "..", an absolute path or a drive is refused), at most {@link #MAX_FILES} files and {@link #MAX_BYTES} bytes.</li>
 * <li>A mod the player turned off stays on disk and out of the overlay; the order is by name.</li>
 * </ul>
 */
final class Mods {
    private Mods() {}

    static final int MAX_FILES = 200_000;
    static final long MAX_BYTES = 6L << 30;

    /** The game's mods folder in the app's own storage */
    static File root(File filesDir, String titleId) { return new File(new File(filesDir, "mods"), titleId); }

    /** A mod's folder name from a file name: no extension, no path or list separators (the overlay is a ':' list), never empty, never hidden */
    static String safeName(String fileName) {
        String n = fileName == null ? "" : fileName;
        n = n.substring(n.lastIndexOf('/') + 1);
        if (n.toLowerCase(Locale.ROOT).endsWith(".zip")) n = n.substring(0, n.length() - 4);
        n = n.replaceAll("[^A-Za-z0-9 ._()+\\-]", "_").trim();
        while (n.startsWith(".")) n = n.substring(1);
        if (n.length() > 60) n = n.substring(0, 60).trim();
        return n.isEmpty() ? "mod" : n;
    }

    /** The mods on disk, by name (a hidden or temporary folder is not one) */
    static List<File> list(File root) {
        File[] fs = root.listFiles(f -> f.isDirectory() && !f.getName().startsWith("."));
        if (fs == null) return Collections.emptyList();
        Arrays.sort(fs, java.util.Comparator.comparing(File::getName, String.CASE_INSENSITIVE_ORDER).thenComparing(File::getName));
        return Arrays.asList(fs);
    }

    // Existing installs are flat. Put separate roots inside one mod only when it needs
    // DLC mounts or is tied to a build. On/off, priority, removal and publication stay atomic.
    private static final String LAYERS = ".bn-layers";

    static final class Layers {
        final List<String> base = new ArrayList<>();
        final List<String> code = new ArrayList<>();
        final Map<Integer, List<String>> dlc = new TreeMap<>();

        String overlay() { return String.join(":", base); }

        void addDlc(List<String> env) {
            for (Map.Entry<Integer, List<String>> e : dlc.entrySet())
                env.add("DM_AOC_OVERLAY_" + e.getKey() + "=" + String.join(":", e.getValue()));
        }
    }

    static Layers layers(File root, Set<String> off, List<String> builds) {
        Layers out = new Layers();
        for (File f : list(root)) {
            if (off.contains(f.getName())) continue;
            File sub = new File(f, LAYERS);
            if (!sub.isDirectory()) { out.base.add(f.getPath()); continue; }
            File[] dirs = sub.listFiles(File::isDirectory);
            if (dirs == null) continue;
            for (File dir : dirs) {
                String name = dir.getName();
                if (name.equals("code")) out.code.add(dir.getPath());
                else if (name.equals("romfs") || builds.contains(name)) out.base.add(dir.getPath());
                else if (name.matches("[1-9][0-9]{0,3}"))
                    out.dlc.computeIfAbsent(Integer.parseInt(name), n -> new ArrayList<>()).add(dir.getPath());
            }
        }
        return out;
    }

    static String overlay(File root, Set<String> off) { return layers(root, off, Collections.emptyList()).overlay(); }

    /** A DM_ROMFS_OVERLAY line with the mods' folders after those already in the env (the Resolution choice's), or a line of their own; env is changed */
    static void addTo(List<String> env, String mods) {
        if (mods.isEmpty()) return;
        String key = "DM_ROMFS_OVERLAY=";
        for (int i = env.size() - 1; i >= 0; i--)
            if (env.get(i).startsWith(key)) { env.set(i, env.get(i) + ":" + mods); return; }
        env.add(key + mods);
    }

    /** Whether a .pchtxt patch is for one of the pack's modules ("main=&lt;build ID&gt;" rows; either ID may be the shorter one) */
    static boolean fits(String pchtxt, List<String> builds) {
        for (String line : pchtxt.split("\r?\n")) {
            if (!line.startsWith("@nsobid-")) continue;
            String id = line.substring(8).trim().toLowerCase(Locale.ROOT);
            for (String b : builds) {
                String have = b.substring(b.indexOf('=') + 1).toLowerCase(Locale.ROOT);
                if (id.length() >= 16 && have.length() >= 16 && (id.startsWith(have) || have.startsWith(id))) return true;
            }
        }
        return false;
    }

    /** How many mods are on */
    static int on(File root, Set<String> off) {
        int n = 0;
        for (File f : list(root)) if (!off.contains(f.getName())) n++;
        return n;
    }

    /** The result of an import */
    static final class Imported {
        final File dir;
        final int files;
        Imported(File dir, int files) { this.dir = dir; this.files = files; }
    }

    /** Whether a single top-level folder is only a wrapper: the zip's own name, a version number, or "romfs" */
    private static boolean wrapper(String dir, String zipBase) {
        return dir.equalsIgnoreCase("romfs") || dir.matches("[0-9][0-9.]*") || dir.equalsIgnoreCase(zipBase);
    }

    /** Extract a zip into root/<name> (a name already taken gets " 2", " 3" …); nothing stays behind when it fails */
    static Imported importZip(InputStream in, File root, String fileName) throws IOException {
        return importZip(in, root, fileName, null);
    }

    static final class Converted {
        final File tree;
        final String build;
        Converted(File tree, String build) { this.tree = tree; this.build = build; }
    }

    interface Converter {
        Converted convert(File romfs, File staging) throws IOException;
    }

    static Imported importZip(InputStream in, File root, String fileName, Converter converter) throws IOException {
        return importZip(in, root, fileName, converter, false);
    }

    static Imported importZip(InputStream in, File root, String fileName, Converter converter, boolean allowCode) throws IOException {
        String base = safeName(fileName);
        if (!root.isDirectory() && !root.mkdirs()) throw new IOException("the mods folder cannot be made");
        File tmp = new File(root, ".import-" + System.nanoTime());
        if (!tmp.mkdir()) throw new IOException("the mods folder cannot be written");
        try {
            Layout layout = new Layout(root.getName());
            extract(in, tmp, layout);
            if (layout.files == 0) throw new IOException("the zip has no files");
            File top = layout.romfs == null ? tmp : new File(tmp, layout.romfs);
            if (layout.romfs == null && layout.dlc.isEmpty() && layout.packaged && layout.patches.isEmpty())
                throw new IOException("no romfs folder for " + root.getName());
            if (layout.romfs == null && layout.dlc.isEmpty()) {
                for (int i = 0; i < 4; i++) {
                    File[] kids = top.listFiles();
                    if (kids == null || kids.length != 1 || !kids[0].isDirectory() || !wrapper(kids[0].getName(), base)) break;
                    top = kids[0];
                }
            }
            Converted converted = converter == null || layout.romfs == null ? null : converter.convert(top, tmp);
            boolean executable = converted == null && !layout.patches.isEmpty();
            if (converted == null && layout.unsupported) throw new IOException("unsupported module or cheat folder");
            if (executable && !allowCode) throw new IOException("executable mods need the native packer");
            int count = layout.romfs == null && layout.dlc.isEmpty() ? layout.files : layout.selected;
            if (executable || converted != null || !layout.dlc.isEmpty()) {
                File bundle = Files.createTempDirectory(tmp.toPath(), ".bundle-").toFile();
                File sub = new File(bundle, LAYERS);
                Files.createDirectory(sub.toPath());
                if (executable) {
                    File code = new File(sub, "code");
                    Files.createDirectory(code.toPath());
                    File patches = new File(code, "patches");
                    Files.createDirectory(patches.toPath());
                    for (String path : layout.patches) {
                        File source = new File(tmp, path);
                        if (source.length() > 8L << 20) throw new IOException("patch too large");
                        // Independent patches for one build have the same IPS filename.
                        // Preserve the validated ZIP path so each edit reaches the overlap check.
                        java.nio.file.Path target = patches.toPath().resolve(path);
                        Files.createDirectories(target.getParent());
                        Files.move(source.toPath(), target);
                    }
                }
                if (converted != null) {
                    Files.move(converted.tree.toPath(), new File(sub, "main=" + converted.build).toPath());
                } else if (layout.romfs != null) Files.move(top.toPath(), new File(sub, "romfs").toPath());
                for (Map.Entry<Integer, String> e : layout.dlc.entrySet())
                    Files.move(new File(tmp, e.getValue()).toPath(), new File(sub, e.getKey().toString()).toPath());
                top = bundle;
                count = countFiles(top);
            } else if (new File(top, LAYERS).exists()) throw new IOException("reserved mod folder");
            if (count == 0) throw new IOException("the mod has no usable data");
            String name = base;
            for (int n = 2; new File(root, name).exists(); n++) name = base + " " + n;
            File dest = new File(root, name);
            if (!top.renameTo(dest)) throw new IOException("the mod cannot be placed");
            return new Imported(dest, count);
        } finally {
            deleteTree(tmp);
        }
    }

    // Track paths during extraction so a large pack needs neither a second copy nor a directory walk.
    private static final class Layout {
        private static final Pattern TITLE = Pattern.compile("0[14][0-9a-fA-F]{14}");
        final String title;
        final Map<Integer, String> dlc = new TreeMap<>();
        String romfs;

        // Adapted from Peanuts Native ModImporter.addOnIndex (d7a7f797, MIT).
        // As in pack_dump.dlc_index, a Switch 2 edition can use the original game's add-ons.
        int addOn(String part) {
            long base = Long.parseLong(title.substring(2), 16) & ~255L;
            long index = Long.parseLong(part.substring(2), 16) - base - 0x1000;
            return index > 0 && index <= 2000 ? (int) index : 0;
        }
        int files, selected;
        boolean packaged, unsupported;
        final List<String> patches = new ArrayList<>();

        Layout(String title) { this.title = title; }

        void add(String path) throws IOException {
            if (++files > MAX_FILES) throw new IOException("more than " + MAX_FILES + " files");
            boolean matches = true, exefs = false;
            int start = 0, index = 0;
            for (int end; (end = path.indexOf('/', start)) >= 0; start = end + 1) {
                String part = path.substring(start, end);
                if (TITLE.matcher(part).matches()) {
                    packaged = true;
                    if (!title.equalsIgnoreCase(part)) {
                        index = addOn(part);
                        matches &= index != 0;
                    }
                }
                if (!matches) continue;
                if (part.equalsIgnoreCase("cheats")) unsupported = true;
                if (part.equalsIgnoreCase("exefs") || part.equalsIgnoreCase("exefs_patches")) exefs = true;
                if (part.equalsIgnoreCase("romfs")) {
                    String prefix = path.substring(0, end);
                    String previous = index == 0 ? romfs : dlc.get(index);
                    if (previous != null && !previous.equals(prefix))
                        throw new IOException("multiple romfs folders for this game, import one at a time");
                    if (index == 0) romfs = prefix; else dlc.put(index, prefix);
                    if (path.toLowerCase(Locale.ROOT).endsWith(".nro")) unsupported = true;
                    selected++;
                    return;
                }
            }
            String leaf = path.substring(start).toLowerCase(Locale.ROOT);
            if (!matches) return;
            if (index == 0 && (leaf.endsWith(".ips") || leaf.endsWith(".pchtxt") || leaf.endsWith(".ips32"))) {
                if (patches.size() >= 128) throw new IOException("too many patch files");
                patches.add(path);
            } else if (exefs || leaf.endsWith(".nro")) unsupported = true;
        }
    }

    private static void extract(InputStream in, File dir, Layout layout) throws IOException {
        long bytes = 0;
        byte[] buf = new byte[1 << 16];
        String canon = dir.getCanonicalPath() + File.separator;
        try (ZipInputStream z = new ZipInputStream(new BufferedInputStream(in))) {
            for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                String n = e.getName().replace('\\', '/');
                String[] parts = n.split("/");
                if (n.startsWith("/") || n.matches("^[A-Za-z]:.*") || Arrays.asList(parts).contains(".."))
                    throw new IOException("a path outside the mod: " + e.getName());
                if (e.isDirectory() || n.endsWith("/") || n.startsWith("__MACOSX/") || n.endsWith(".DS_Store")) continue;
                File out = new File(dir, n).getCanonicalFile();
                if (!out.getPath().startsWith(canon)) throw new IOException("a path outside the mod: " + e.getName());
                String path = out.getPath().substring(canon.length());
                if (parts.length > 128) throw new IOException("mod path too deep");
                layout.add(path);
                File parent = out.getParentFile();
                if (parent != null && !parent.isDirectory() && !parent.mkdirs()) throw new IOException("a folder cannot be made");
                try (OutputStream o = Files.newOutputStream(out.toPath(), StandardOpenOption.CREATE_NEW)) {
                    for (int k; (k = z.read(buf)) > 0; ) {
                        bytes += k;
                        if (bytes > MAX_BYTES) throw new IOException("more than " + (MAX_BYTES >> 30) + " GB");
                        o.write(buf, 0, k);
                    }
                }
            }
        }
    }

    /** Remove a mod's folder */
    static void remove(File root, String name) {
        if (name == null || name.isEmpty() || name.contains("/") || name.startsWith(".")) return;
        deleteTree(new File(root, name));
    }

    static void deleteTree(File f) {
        File[] kids = f.listFiles();
        if (kids != null) for (File k : kids) deleteTree(k);
        f.delete();
    }

    /** The names turned off, kept as one string in the settings: names never hold '\n' */
    static String encodeOff(Set<String> off) { return String.join("\n", new java.util.TreeSet<>(off)); }

    static Set<String> decodeOff(String s) {
        Set<String> out = new java.util.TreeSet<>();
        if (s != null) for (String p : s.split("\n")) if (!p.isEmpty()) out.add(p);
        return out;
    }

    /** The file count of a mod, for its row */
    static int countFiles(File dir) {
        int n = 0;
        File[] kids = dir.listFiles();
        if (kids != null) for (File k : kids) n += k.isDirectory() ? countFiles(k) : 1;
        return n;
    }

    static List<String> names(File root) {
        List<String> out = new ArrayList<>();
        for (File f : list(root)) out.add(f.getName());
        return out;
    }
}
