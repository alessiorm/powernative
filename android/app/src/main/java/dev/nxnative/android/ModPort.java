// Adapted from Peanuts Native by igawa6 and contributors, MIT. CTGP Deluxe port by davdxpx.
// https://github.com/igawa6/peanuts-native/tree/d7a7f797d78df3be0c2b308fe1651712bc3f6c9b/android/app/src/main/java/dev/peanuts/mods
package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.regex.Pattern;

/**
 * A port of a mod made for another version of a game (most often its 32-bit version, whose code cannot run here) onto the version this app plays: a recipe
 * from the game's profile, {@code dm/games/<title ID>/mod_ports/<name>.tsv}, says which files of the mod go where and which stay out. The mod's code never
 * comes along; what is ported are its files, laid out so the game this app plays reads them. Nothing of the mod is in the recipe: only paths, and the
 * conversion runs on the player's own copy of the mod at install time.
 * <p>
 * A recipe is tab-separated rows, '#' starts a comment:
 * <ul>
 * <li>{@code name <text>}: the installed mod's name</li>
 * <li>{@code match <path>}: a file or folder the mod must have (every match row must hold) for the recipe to be its</li>
 * <li>{@code drop <pattern>}: files no move takes that stay out ({@code *} within one path part, {@code **} across parts)</li>
 * <li>{@code move <from> <to>}: a file to a new path, or with a trailing '/' a folder's files to a new folder. A source may go to several places; once
 *     moved it is not also kept at its own path. A source the mod does not have is skipped (a recipe names everything a mod may ship)</li>
 * <li>{@code text <archive> <msbt> <label> <text>}: a label of the game's own text, in its own SARC archive at that path ({@code *} for the language
 *     folder: each archive the mod ships there), set to text, where {@code {mod <msbt> <label>}} is a text of the mod's archive at the same path and
 *     {@code {game <msbt> <label>}} one of the game's (as it was before the port changed anything). A row whose text names something neither has is
 *     skipped. The mod's own archive does not replace the game's: a mod for another version ships that version's archives, and the game's own
 *     carry this version's texts</li>
 * <li>{@code texture <archive> <inner archive> <texture> <mod texture>}: a texture in a BNTX file of an archive inside the game's own archive takes
 *     the texture of the mod's archive at the same path ({@link Bntx#copyTexture}: same size, its own format, in the game's texture's space)</li>
 * <li>{@code gamefile <game path> <to>}: a file of the game's own RomFS (its path there) at a path of the port, as a mod made for another version took
 *     one of the game's files by its own code (a track that plays another track's music)</li>
 * </ul>
 * The profile binds conversions to a main build ID. Optional CRC rows identify specific input files.
 * A member row replaces one named SARC member. Archive and sizes rows name an older and a current
 * RomFS path, and entry rows select the archive members to merge (ModArchive).
 */
public final class ModPort {
    public final String file, name;
    private String build, nativeBuild;
    private final List<String[]> archives = new ArrayList<>();
    private final List<String> entries = new ArrayList<>();
    private final List<String> match = new ArrayList<>();
    private final Map<String, String> checks = new LinkedHashMap<>();
    private final List<Pattern> drop = new ArrayList<>();
    private final List<String[]> move = new ArrayList<>();
    private final List<String[]> edit = new ArrayList<>();   // text and texture rows: {kind, archive, ...}
    private final List<String[]> gamefile = new ArrayList<>();

    /** The game's own RomFS files (the port reads the archives it edits from them) */
    public interface GameFiles { byte[] read(String romfsPath) throws IOException; }

    private ModPort(String file, String name) { this.file = file; this.name = name; }

    /** A recipe's text; IOException names the row a recipe cannot have (the profile's own file: a test keeps every shipped recipe readable) */
    public static ModPort parse(String file, String text) throws IOException {
        String name = null;
        List<String[]> rows = new ArrayList<>();
        int n = 0;
        for (String line : text.split("\n", -1)) {
            n++;
            int hash = line.indexOf('#');
            String l = (hash >= 0 ? line.substring(0, hash) : line).replace("\r", "");
            if (l.trim().isEmpty()) continue;
            String[] c = l.split("\t", -1);
            for (int i = 0; i < c.length; i++) c[i] = c[i].trim();
            if (c[0].equals("text") && c.length == 4) c = new String[] {c[0], c[1], c[2], c[3], ""};
            int want = c[0].matches("move|gamefile|member|crc|archive|sizes") ? 3 : c[0].matches("text|texture") ? 5 : 2;
            // a text row's text may be empty: the label then shows nothing
            if (!c[0].matches("name|match|drop|move|text|texture|gamefile|member|crc|archive|sizes|entry|build|native") || c.length != want || c[1].isEmpty() || (!c[0].equals("text") && c[want - 1].isEmpty()) || c[1].contains(".."))
                throw new IOException(file + ":" + n + ": not a recipe row: " + line.trim());
            if (c[0].matches("move|gamefile") && (!c[2].startsWith("romfs/") || c[2].contains("..")))
                throw new IOException("invalid port destination");
            if (c[0].equals("name")) name = c[1]; else rows.add(c);
        }
        if (name == null) throw new IOException(file + ": no name row");
        ModPort p = new ModPort(file, name);
        for (String[] c : rows) {
            if (c[0].equals("match")) p.match.add(relative(c[1]));
            else if (c[0].equals("build")) p.build = c[1];
            else if (c[0].equals("native") && c[1].matches("[0-9a-f]{32}")) p.nativeBuild = c[1];
            else if (c[0].equals("native")) throw new IOException("invalid native build ID");
            else if (c[0].equals("entry")) p.entries.add(c[1]);
            else if (c[0].matches("archive|sizes")) p.archives.add(c);
            else if (c[0].equals("crc")) p.checks.put(relative(c[1]), c[2]);
            else if (c[0].equals("drop")) p.drop.add(glob(c[1]));
            else if (c[0].equals("move")) p.move.add(new String[] {c[1], c[2]});
            else if (c[0].equals("gamefile")) p.gamefile.add(new String[] {c[1], c[2]});
            else p.edit.add(c);
        }
        if (p.match.isEmpty() || p.build == null || !p.build.matches("[0-9a-f]{32}"))
            throw new IOException(file + ": missing match or main build ID");
        return p;
    }

    private static String relative(String path) throws IOException {
        if (!path.startsWith("romfs/") || path.contains("..")) throw new IOException("invalid port path " + path);
        return path.substring(6);
    }

    // Only the selected RomFS tree reaches this point. Copy only when a source has multiple destinations.
    Mods.Converted install(File tree, File staging, List<String> builds, GameFiles game) throws IOException {
        if (nativeBuild != null && builds.contains("main=" + nativeBuild))
            return new Mods.Converted(tree, nativeBuild);
        if (!builds.contains("main=" + build))
            throw new IOException(name + " needs a different game build");
        File output = java.nio.file.Files.createTempDirectory(staging.toPath(), ".converted-").toFile();
        Map<String, File> plan = plan(tree);
        Map<String, byte[]> edited = edits(tree, game);
        if (!archives.isEmpty()) ModArchive.merge(tree, archives, entries, game, edited);
        Map<File, Integer> uses = new java.util.HashMap<>();
        for (File src : plan.values()) uses.merge(src, 1, Integer::sum);
        for (Map.Entry<String, File> e : plan.entrySet()) {
            if (edited.containsKey(e.getKey())) continue;
            File dst = new File(output, relative(e.getKey())), src = e.getValue();
            java.nio.file.Files.createDirectories(dst.getParentFile().toPath());
            if (uses.merge(src, -1, Integer::sum) == 0) java.nio.file.Files.move(src.toPath(), dst.toPath());
            else java.nio.file.Files.copy(src.toPath(), dst.toPath());
        }
        for (Map.Entry<String, byte[]> e : edited.entrySet()) {
            File dst = new File(output, relative(e.getKey()));
            java.nio.file.Files.createDirectories(dst.getParentFile().toPath());
            java.nio.file.Files.write(dst.toPath(), e.getValue());
        }
        gamefiles(game, output);
        return new Mods.Converted(output, build);
    }

    /** The first recipe whose every match row the mod has; null: none is this mod's */
    public static ModPort find(List<ModPort> ports, File root) throws IOException {
        if (ports == null || root == null) return null;
        for (ModPort p : ports) {
            boolean all = true;
            for (String m : p.match) all &= new File(root, m).exists();
            if (!all) continue;
            for (Map.Entry<String, String> check : p.checks.entrySet()) {
                File f = new File(root, check.getKey());
                if (!f.isFile()) { all = false; break; }
                java.util.zip.CRC32 crc = new java.util.zip.CRC32();
                try (java.io.InputStream in = new java.io.FileInputStream(f)) {
                    byte[] buf = new byte[65536];
                    for (int n; (n = in.read(buf)) > 0;) crc.update(buf, 0, n);
                }
                if (crc.getValue() != Long.parseLong(check.getValue(), 16)) { all = false; break; }
            }
            if (all) return p;
        }
        return null;
    }

    /** What the ported mod holds: its path → the mod's file it comes from, in a stable order. The mod's own folder is only read */
    public Map<String, File> plan(File root) {
        Map<String, File> files = new java.util.TreeMap<>();
        list(root, "romfs/", files);
        Map<String, File> out = new LinkedHashMap<>();
        java.util.Set<String> moved = new java.util.HashSet<>();
        for (String[] m : move) {
            boolean folder = m[0].endsWith("/");
            for (Map.Entry<String, File> e : files.entrySet()) {
                String rel = e.getKey();
                if (folder ? !rel.startsWith(m[0]) : !rel.equals(m[0])) continue;
                String to = folder ? m[1] + rel.substring(m[0].length()) : m[1];
                moved.add(rel);
                out.put(to, e.getValue());
            }
        }
        for (Map.Entry<String, File> e : files.entrySet())
            if (!moved.contains(e.getKey()) && !dropped(e.getKey())) out.putIfAbsent(e.getKey(), e.getValue());
        return out;
    }

    private static final Pattern REF = Pattern.compile("\\{(mod|game) ([^ }]+) ([^ }]+)\\}");

    /**
     * The game's own archives the text and texture rows change, changed: their path in the mod → their bytes, which the install writes over whatever
     * the plan put there. Empty without such rows or the game's files (game null): the port's other files still install, the game's archives stay its own.
     */
    public Map<String, byte[]> edits(File root, GameFiles game) throws IOException {
        Map<String, byte[]> out = new LinkedHashMap<>();
        if (game == null || edit.isEmpty()) return out;
        Map<String, File> files = new java.util.TreeMap<>();
        list(root, "romfs/", files);
        // The same language glob can have hundreds of label edits. Match it once per file.
        Map<String, List<String[]>> groups = new LinkedHashMap<>();
        for (String[] row : edit) groups.computeIfAbsent(row[1], key -> new ArrayList<>()).add(row);
        Map<Pattern, List<String[]>> patterns = new LinkedHashMap<>();
        groups.forEach((key, rows) -> patterns.put(glob(key), rows));
        for (String path : files.keySet()) {
            List<String[]> rows = new ArrayList<>();
            for (Map.Entry<Pattern, List<String[]>> group : patterns.entrySet())
                if (group.getKey().matcher(path).matches()) rows.addAll(group.getValue());
            if (rows.isEmpty() || !path.startsWith("romfs/")) continue;
            byte[] own = game.read(path.substring("romfs/".length()));
            if (own == null) throw new IOException("game archive missing: " + path);
            if (files.get(path).length() > 64L << 20) throw new IOException("oversized mod archive " + path);
            Sarc mine = Sarc.read(own), theirs = Sarc.read(java.nio.file.Files.readAllBytes(files.get(path).toPath()));
            Map<String, Msbt> edited = new LinkedHashMap<>(), before = new java.util.HashMap<>(), mod = new java.util.HashMap<>();
            Map<String, Sarc> inner = new LinkedHashMap<>(), innerMod = new java.util.HashMap<>();
            java.util.Set<String> innerEdited = new java.util.LinkedHashSet<>();
            boolean replaced = false;
            Sarc original = null;
            for (String[] row : rows) {
                if (row[0].equals("member")) {
                    Sarc.Entry dst = mine.get(row[2]), src = theirs.get(row[2]);
                    if (dst == null || src == null) throw new IOException("missing archive member " + row[2]);
                    dst.data = src.data;
                    replaced = true;
                    continue;
                }
                if (row[0].equals("texture")) {
                    if (texture(inner(mine, row[2], inner), inner(theirs, row[2], innerMod), row[3], row[4])) innerEdited.add(row[2]);
                    continue;
                }
                String[] r = {row[1], row[2], row[3], row[4]};
                Msbt target = msbt(mine, r[1], edited);
                if (target == null) continue;
                java.io.ByteArrayOutputStream v = new java.io.ByteArrayOutputStream();
                java.util.regex.Matcher m = REF.matcher(r[3]);
                int at = 0;
                boolean ok = true;
                while (ok && m.find()) {
                    byte[] lit = target.encode(r[3].substring(at, m.start()));
                    v.write(lit, 0, lit.length);
                    if (m.group(1).equals("game") && original == null) original = Sarc.read(own);
                    Msbt src = m.group(1).equals("mod") ? msbt(theirs, m.group(2), mod) : msbt(original, m.group(2), before);
                    byte[] t = src == null ? null : src.get(m.group(3));
                    if (t == null) ok = false; else v.write(t, 0, t.length);
                    at = m.end();
                }
                if (!ok) continue;
                byte[] lit = target.encode(r[3].substring(at));
                v.write(lit, 0, lit.length);
                target.set(r[2], v.toByteArray());
            }
            if (!replaced && edited.isEmpty() && innerEdited.isEmpty()) continue;
            for (Map.Entry<String, Msbt> e : edited.entrySet()) mine.get(e.getKey()).data = e.getValue().write();
            for (String n : innerEdited) { Sarc.Entry e = mine.get(n); e.data = yaz0Like(e.data, inner.get(n).write()); }
            out.put(path, yaz0Like(own, mine.write()));
        }
        return out;
    }

    /** The gamefile rows' files, written under dest one at a time (music: MBs each); a file the game does not have is skipped. Nothing without game files */
    public void gamefiles(GameFiles game, File dest) throws IOException {
        if (game == null) return;
        for (String[] g : gamefile) {
            byte[] b = game.read(g[0]);
            if (b == null) continue;
            File t = new File(dest, relative(g[1]));
            java.nio.file.Files.createDirectories(t.getParentFile().toPath());
            java.nio.file.Files.write(t.toPath(), b);
        }
    }

    /** b, Yaz0-wrapped (stored) when like was a Yaz0 stream */
    private static byte[] yaz0Like(byte[] like, byte[] b) {
        return like.length > 4 && like[0] == 'Y' && like[1] == 'a' && like[2] == 'z' && like[3] == '0' ? Sarc.yaz0Stored(b) : b;
    }

    /** An archive inside an archive, read once per cache; null when there is no such file or it is no archive */
    private static Sarc inner(Sarc s, String name, Map<String, Sarc> cache) {
        if (cache.containsKey(name)) return cache.get(name);
        Sarc.Entry e = s.get(name);
        Sarc in;
        try { in = e == null ? null : Sarc.read(e.data); } catch (IOException x) { in = null; }
        cache.put(name, in);
        return in;
    }

    /** The BNTX file in mine that has the texture called name takes theirs' texture called from (in whichever of its BNTX files has it) */
    private static boolean texture(Sarc mine, Sarc theirs, String name, String from) throws IOException {
        if (mine == null || theirs == null) return false;
        for (Sarc.Entry t : mine.files) {
            if (Bntx.find(Sarc.yaz0(t.data), name) < 0) continue;
            for (Sarc.Entry f : theirs.files) {
                byte[] src = Sarc.yaz0(f.data);
                if (Bntx.find(src, from) < 0) continue;
                byte[] dst = Sarc.yaz0(t.data).clone();
                if (!Bntx.copyTexture(dst, name, src, from)) return false;
                t.data = yaz0Like(t.data, dst);
                return true;
            }
        }
        return false;
    }

    /** An archive's message file, read once per cache; null when the archive has no such file */
    private static Msbt msbt(Sarc s, String name, Map<String, Msbt> cache) throws IOException {
        Msbt m = cache.get(name);
        if (m != null) return m;
        Sarc.Entry e = s.get(name);
        if (e == null) return null;
        m = Msbt.read(e.data);
        cache.put(name, m);
        return m;
    }

    private boolean dropped(String rel) {
        for (Pattern p : drop) if (p.matcher(rel).matches()) return true;
        return false;
    }

    static java.util.Set<String> filesUnder(File tree) {
        Map<String, File> files = new java.util.TreeMap<>();
        list(tree, "", files);
        return files.keySet();
    }

    private static void list(File dir, String prefix, Map<String, File> out) {
        File[] kids = dir.listFiles();
        if (kids == null) return;
        for (File k : kids) {
            if (k.isDirectory()) list(k, prefix + k.getName() + "/", out);
            else out.put(prefix + k.getName(), k);
        }
    }

    private static Pattern glob(String g) {
        StringBuilder b = new StringBuilder();
        for (int i = 0; i < g.length(); i++) {
            char ch = g.charAt(i);
            if (ch == '*' && i + 1 < g.length() && g.charAt(i + 1) == '*') { b.append(".*"); i++; }
            else if (ch == '*') b.append("[^/]*");
            else b.append(Pattern.quote(String.valueOf(ch)));
        }
        return Pattern.compile(b.toString());
    }
}
