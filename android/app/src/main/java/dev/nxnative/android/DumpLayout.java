package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * Where a dump keeps each version's code and RomFS. Dumps come in three layouts: the base alone (base/, or a .nup's base package: a game whose version is its
 * base, such as Mario Kart World 1.8.0), an update alone that carries the whole ExeFS and RomFS (updates/&lt;v&gt;/, or a .nup with only update/&lt;v&gt;: a
 * "merged" dump), or both. A version is one that has an exefs/main of its own (the base is version 0); its ExeFS and its RomFS are its own when it has them, else
 * the base's (an update overrides the base, part by part). No Android classes: GameListJvmTest runs it on the Mac.
 */
final class DumpLayout {
    private DumpLayout() {}

    /** The versions a dump holds (each with its own exefs/main), lowest first; the base is version 0. A one-version folder (exefs/ at its top) has none: it needs a pack made elsewhere */
    static List<Long> versions(File dump) {
        List<Long> out = new ArrayList<>();
        try {
            if (Nup.isNup(dump)) {
                List<Nup> all = new ArrayList<>();
                all.add(Nup.open(dump));
                all.addAll(Nup.companions(dump));   // other versions of an NSP game, each an NSP of its own
                for (Nup n : all)
                    for (Nup.Pkg p : n.packages) {
                        long v = p.kind == Nup.BASE ? 0L : p.version;
                        if ((p.kind == Nup.BASE || p.kind == Nup.UPDATE) && p.program == 0 && isFile(n, p, "exefs/main") && !out.contains(v)) out.add(v);   // program 0's (an .nx's other programs: programSpec)
                    }
            } else {
                if (new File(root(new File(dump, "base")), "exefs/main").isFile()) out.add(0L);   // a one-version folder (exefs/ at its top) has no version number: not here
                File[] ups = new File(dump, "updates").listFiles(File::isDirectory);
                if (ups != null) for (File u : ups) if (u.getName().matches("\\d+") && new File(root(u), "exefs/main").isFile()) out.add(Long.parseLong(u.getName()));
            }
        } catch (IOException | RuntimeException e) {
            // an unreadable dump holds no version here (DumpCheck says why)
        }
        out.sort(null);
        return out;
    }

    private static boolean isFile(Nup n, Nup.Pkg p, String path) throws IOException {
        Nup.Node x = n.lookup(p, path);
        return x != null && !x.dir;
    }

    /** One thing a dump holds, for the game page's Game files (MainActivity.gameTab): its kind (base, update, dlc, problem), its title and a detail line */
    static final class Item {
        final String kind, title, detail;

        Item(String kind, String title, String detail) { this.kind = kind; this.title = title; this.detail = detail; }

        @Override public String toString() { return kind + ": " + title + (detail == null ? "" : " — " + detail); }
    }

    /** A version in the player's words: the profile's name for it ("1.2.1"), else its number */
    static String versionLabel(Profile prof, long v) {
        String d = prof == null ? null : prof.display(v);
        return d != null ? d : String.valueOf(v);
    }

    /**
     * What a dump holds (read from the dump: a .nup's TOC is hashed, so off the main thread): the base game, each update with its version, and each DLC (its
     * title ID, and its name when its .nup carries one)
     */
    static List<Item> contents(File dump, Profile prof) {
        List<Item> out = new ArrayList<>();
        java.util.Set<Long> supported = prof == null ? java.util.Set.of() : prof.buildMap().keySet();
        try {
            if (Nup.isNup(dump)) {
                List<Nup> all = new ArrayList<>();
                all.add(Nup.open(dump));
                all.addAll(Nup.companions(dump));   // the DLC and other versions beside an NSP game, each an NSP of its own
                for (Nup n : all)
                for (Nup.Pkg p : n.packages) {
                    if (p.program != 0) continue;   // an .nx's program n > 0: not one of the game's versions (a folder's program/<n>/ is not listed either)
                    if (p.kind == Nup.BASE) out.add(new Item("base", "Base game", p.exefsDir == Nup.NONE ? "no game code of its own" : null));
                    else if (p.kind == Nup.UPDATE)
                        out.add(new Item("update", "Update " + versionLabel(prof, p.version), "version " + p.version + (supported.contains(p.version) ? ", a build this app supports" : "")
                                + (p.flags != 0 ? ", a whole game (packed from an update dump)" : "")));
                    else if (p.kind == Nup.ADDON && n.find(p.selector()) == p) {   // (an add-on's newest version only: Nup.find)
                        String name = null;
                        try { byte[] m = n.metaBlock(p); if (m != null) name = Nup.Meta.parse(m).title; } catch (IOException e) { /* no name */ }
                        String tid = String.format(Locale.ROOT, "%016X", p.titleId);
                        out.add(new Item("dlc", name != null ? name : "DLC " + tid, name != null ? tid : "add-on " + (p.titleId & 0xFFF)));
                    }
                }
            } else {
                for (long v : versions(dump))
                    out.add(v == 0 ? new Item("base", "Base game", supported.contains(0L) ? "a build this app supports" : null)
                            : new Item("update", "Update " + versionLabel(prof, v), "version " + v + (supported.contains(v) ? ", a build this app supports" : "")));
                File[] dlc = new File(dump, "dlc").listFiles(File::isDirectory);
                if (dlc != null) {
                    java.util.Arrays.sort(dlc);
                    for (File d : dlc) {
                        String[] parts = d.list();
                        out.add(new Item("dlc", "DLC " + d.getName().toUpperCase(Locale.ROOT), parts == null || parts.length == 0 ? "empty" : parts.length == 1 ? null : parts.length + " versions"));
                    }
                }
            }
        } catch (IOException | RuntimeException e) {
            out.add(new Item("problem", "Cannot be read", e.getMessage()));
        }
        if (out.stream().noneMatch(i -> i.kind.equals("dlc"))) out.add(new Item("dlc", "No DLC", null));
        return out;
    }

    /** The newest version a dump holds, -1 when none */
    static long newest(File dump) {
        List<Long> v = versions(dump);
        return v.isEmpty() ? -1 : v.get(v.size() - 1);
    }

    /** A folder dump's folder of a version: updates/&lt;v&gt;, base (each its package: root), or the dump itself for a one-version folder */
    static File dir(File dump, long v) {
        if (v != 0) return root(new File(dump, "updates/" + v));
        File b = new File(dump, "base");
        return b.isDirectory() || !new File(dump, "exefs").isDirectory() ? root(b) : dump;
    }

    /**
     * A version folder's package, the folder that holds its exefs/ and romfs/ (scripts/pack_dump.py package_root): the folder itself, or in OunceCake's layout
     * program/0/ in it (each content at program/&lt;index&gt;/, with program/ below that when a data content shares the index). Program 0 is the application's own;
     * a Switch 2 Edition's program/1/ is another program (programDir)
     */
    static File root(File verDir) {
        for (String r : new String[] {"", "program/0", "program/0/program"}) {
            File d = r.isEmpty() ? verDir : new File(verDir, r);
            if (new File(d, "exefs").isDirectory() || new File(d, "romfs").isDirectory()) return d;
        }
        return verDir;
    }

    /**
     * Program n &gt; 0 of a folder dump (a Switch 2 Edition's program 1, scripts/pack_dump.py program_dir): the package (the folder with exefs/ and romfs/) of the
     * newest version that has its exefs/main.npdm, an update's, else the base's. Where the dump tools keep it: program/&lt;n&gt;/ in the version folder in the
     * console's layout (program/&lt;n&gt;/program/ when a data content shares the index), program&lt;n&gt;/ beside the version's exefs/ and romfs/ in the flattened one
     * (updates/&lt;v&gt;/program1/, leading zeros allowed), and Yoink's switch2/updates/&lt;v&gt;/ and switch2/base/ (program 1); a one-version folder's own
     * program&lt;n&gt;/ is the base's. null when none has it, and for a .nup, which holds program 0 only
     */
    static File programDir(File dump, int n) {
        if (Nup.isNup(dump)) return null;
        long best = -1;
        File found = null;
        List<Object[]> vers = new ArrayList<>();   // {version, version folder, whether the folder is program n itself (Yoink's switch2/)}
        for (File u : numbered(new File(dump, "updates"))) vers.add(new Object[] {Long.parseLong(u.getName()), u, false});
        vers.add(new Object[] {0L, new File(dump, "base"), false});
        vers.add(new Object[] {0L, dump, false});
        if (n == 1) {
            for (File u : numbered(new File(dump, "switch2/updates"))) vers.add(new Object[] {Long.parseLong(u.getName()), u, true});
            vers.add(new Object[] {0L, new File(dump, "switch2/base"), true});
        }
        for (Object[] e : vers) {
            long ver = (Long) e[0];
            File v = (File) e[1];
            List<File> cands = new ArrayList<>();
            if ((Boolean) e[2]) cands.add(v);
            else {
                cands.add(new File(v, "program/" + n));
                cands.add(new File(v, "program/" + n + "/program"));
                File[] flat = v.listFiles(f -> f.isDirectory() && f.getName().matches("program0*[1-9]\\d{0,2}") && Integer.parseInt(f.getName().substring(7)) == n);
                if (flat != null) { java.util.Arrays.sort(flat); cands.addAll(java.util.Arrays.asList(flat)); }
            }
            for (File d : cands)
                if (ver > best && new File(d, "exefs/main.npdm").isFile()) { best = ver; found = d; break; }
        }
        return found;
    }

    /**
     * Program n &gt; 0 of an .nx (NX.md "Programs"), as programDir finds it in a folder: the package root of the newest version of program n that has its
     * exefs/main.npdm (&lt;file&gt;.nx:program&lt;n&gt;/update/&lt;v&gt;, …/base), else, in program 0's newest version that has it, its program&lt;n&gt;/ folder
     * (&lt;file&gt;.nx:update/&lt;v&gt;/program&lt;n&gt;). In the .nx or the files beside it (Nup.companions). null when none has it, and for anything but an .nx
     */
    static String programSpec(File dump, int n) {
        if (n <= 0 || !Nx.isNx(dump.getName())) return null;
        try {
            List<Nup> all = new ArrayList<>();
            all.add(Nup.open(dump));
            all.addAll(Nup.companions(dump));
            for (int pass = 0; pass < 2; pass++) {   // program n's own packages first, else the program<n>/ folder in program 0's
                long best = -1;
                String found = null;
                String sub = pass == 0 ? "" : "program" + n;
                for (Nup x : all)
                    for (Nup.Pkg p : x.packages) {
                        if (p.kind != Nup.BASE && p.kind != Nup.UPDATE || p.program != (pass == 0 ? n : 0)) continue;
                        long v = p.kind == Nup.BASE ? 0 : p.version;
                        if (v > best && isFile(x, p, (sub.isEmpty() ? "" : sub + "/") + "exefs/main.npdm")) { best = v; found = Nup.spec(x.file, p.selector(), sub); }
                    }
                if (found != null) return found;
            }
        } catch (IOException | RuntimeException e) {
            // unreadable: no program n (the game's own checks say why)
        }
        return null;
    }

    /**
     * The control data of an .nx package (a package root's full name, as programSpec gives it), as controlDir finds a folder's control/: data/control/ (NXConvert
     * keeps a dump's control/ there), else data/ itself (a .nup's control.nacp, and an NCA snapshot's control NCA RomFS), whichever has control.nacp; null
     * when neither has
     */
    static String nxControl(String pkg) {
        if (pkg == null) return null;
        for (String sub : new String[] {"data/control", "data"}) {
            try {
                Nup.At a = Nup.at(pkg + "/" + sub + "/control.nacp");
                if (a != null && a.node != null && !a.node.dir) return pkg + "/" + sub;
            } catch (IOException | RuntimeException e) {
                // unreadable: none
            }
        }
        return null;
    }

    /** Control data from the newest snapshot that provides it for this edition, including flattened program folders. */
    static String nxControl(Nup archive, int program) {
        List<Nup.Pkg> packages = new ArrayList<>(archive.packages);
        packages.sort((a, b) -> Long.compare(b.version, a.version));
        for (Nup.Pkg p : packages) {
            if (p.program != program || p.kind != Nup.BASE && p.kind != Nup.UPDATE) continue;
            String control = nxControl(Nup.spec(archive.file, p.selector(), ""));
            if (control != null) return control;
        }
        if (program != 0) for (Nup.Pkg p : packages) {
            if (p.program != 0 || p.kind != Nup.BASE && p.kind != Nup.UPDATE) continue;
            String control = nxControl(Nup.spec(archive.file, p.selector(), "program" + program));
            if (control != null) return control;
        }
        return null;
    }

    /** A file under a full .nx / .nup name (spec + "/" + sub), read whole and checked; IOException when it is not there */
    static byte[] read(String spec, String sub) throws IOException {
        Nup.At a = Nup.at(spec + "/" + sub);
        if (a == null || a.node == null || a.node.dir) throw new IOException(spec + "/" + sub + " is not there");
        return a.nup.read(a.node, -1);
    }

    /**
     * A folder dump's control data (Nacp): the control/ folder with control.nacp of the newest version that has one, an update's, else the base's, in the
     * console's layout (program/0/control/) or the flattened one (&lt;version&gt;/control/). A dump of an installed game has only its update's (the Control
     * content goes with the update), which then stands for the game, as github.com/a55uka/nup pack takes it. null when none has it, and for a .nup
     */
    static File controlDir(File dump) {
        if (Nup.isNup(dump)) return null;
        List<File> vers = numbered(new File(dump, "updates"));
        vers.sort((a, b) -> Long.compare(Long.parseLong(b.getName()), Long.parseLong(a.getName())));
        vers.add(new File(dump, "base"));
        vers.add(dump);
        for (File v : vers)
            for (File d : new File[] {new File(root(v), "control"), new File(v, "program/0/control"), new File(v, "control")})
                if (new File(d, "control.nacp").isFile()) return d;
        return null;
    }

    private static List<File> numbered(File parent) {
        List<File> out = new ArrayList<>();
        File[] l = parent.listFiles(f -> f.isDirectory() && f.getName().matches("\\d{1,18}"));
        if (l != null) out.addAll(java.util.Arrays.asList(l));
        return out;
    }

    private static boolean nonEmpty(File d) {
        String[] l = d.list();
        return l != null && l.length > 0;
    }

    /**
     * Where a part of a version is, as the tools take it: "exefs[/…]" or "romfs[/…]" of the version itself, else of the base. A folder's path, or a .nup's
     * &lt;file&gt;.nup:&lt;selector&gt;/&lt;sub&gt; (NUP.md "Naming a package"). For a part neither has, the version's own path (whose absence the caller reports)
     */
    static String path(File dump, long v, String sub) {
        if (Nup.isNup(dump)) { String sel = fileSelector(dump, v, sub); return Nup.spec(Nup.holder(dump, sel), sel, sub); }
        boolean romfs = sub.equals("romfs") || sub.startsWith("romfs/");
        File own = dir(dump, v), base = dir(dump, 0);
        if (v != 0 && own.isDirectory() && !has(own, romfs, sub) && has(base, romfs, sub)) return new File(base, sub).getPath();   // a version the dump does not have: its own path (missing)
        return new File(own, sub).getPath();
    }

    /** Only an omitted NPDM can come from the same NUP's base. Keep the update's code and build checks. */
    private static String fileSelector(File dump, long v, String sub) {
        String own = selector(dump, v, sub.equals("romfs") || sub.startsWith("romfs/"));
        if (!sub.equals("exefs/main.npdm") || !own.startsWith("update/") || !dump.getName().endsWith(Nup.EXT)) return own;
        try {
            Nup n = Nup.open(dump);
            Nup.Pkg update = n.find(own), base = n.base();
            if (update == null || base == null || base.titleId == 0 || update.titleId != base.titleId
                    || n.lookup(update, sub) != null || !isFile(n, update, "exefs/main")) return own;
            if (isFile(n, base, sub) && Long.parseUnsignedLong(n.programId(), 16) == base.titleId) return "base";
        } catch (IOException e) {
            // Missing or unreadable metadata cannot establish ownership.
        }
        return own;
    }

    private static boolean has(File verDir, boolean romfs, String sub) {
        return romfs ? nonEmpty(new File(verDir, "romfs")) : new File(verDir, sub).exists();
    }

    /** The .nup package of a version's code (romfs false) or RomFS: the version's own when it has that part, else the base's */
    static String selector(File nup, long v, boolean romfs) {
        String own = Nup.versionSelector(v);
        if (v == 0) return own;
        try {
            nup = Nup.holder(nup, own);   // an update that is an NSP of its own (beside the game's)
            Nup n = Nup.open(nup);
            Nup.Pkg p = n.find(own), b = n.base();
            if (p != null && (romfs ? hasRomfs(n, p) : p.exefsDir != Nup.NONE)) return own;
            if (p != null && b != null && (romfs ? hasRomfs(n, b) : b.exefsDir != Nup.NONE)) return "base";   // only for a version the .nup has
        } catch (IOException e) {
            // the version's own: reading it reports the error
        }
        return own;
    }

    private static boolean hasRomfs(Nup n, Nup.Pkg p) throws IOException {
        Nup.Node d = n.dir(p.romfsDir);
        return d != null && d.childCount > 0;
    }

    /** Whether a version has a RomFS (its own or the base's) with files */
    static boolean hasRomfs(File dump, long v) {
        try {
            if (Nup.isNup(dump)) {
                String sel = selector(dump, v, true);
                Nup n = Nup.open(Nup.holder(dump, sel));
                Nup.Pkg p = n.find(sel);
                return p != null && hasRomfs(n, p);
            }
            return nonEmpty(new File(path(dump, v, "romfs")));
        } catch (IOException e) {
            return false;
        }
    }

    /** Whether a dump is one Prepare can start from: some version with exefs/main, exefs/main.npdm and a RomFS (its own or the base's) */
    static boolean preparable(File dump) {
        for (long v : versions(dump)) if (exists(dump, v, "exefs/main.npdm") && hasRomfs(dump, v)) return true;
        return false;
    }

    /** Whether a file of a version (its own, else the base's) exists */
    static boolean exists(File dump, long v, String sub) {
        if (!Nup.isNup(dump)) return new File(path(dump, v, sub)).isFile();
        try {
            String sel = fileSelector(dump, v, sub);
            Nup n = Nup.open(Nup.holder(dump, sel));
            Nup.Pkg p = n.find(sel);
            return p != null && isFile(n, p, sub);
        } catch (IOException e) {
            return false;
        }
    }

    /** "the base", "update 458752" */
    static String name(long v) { return v == 0 ? "the base" : "update " + v; }

    /** What a dump holds, for a message: "the base (main 9e244438c3d8ef1c…) and update 65536 (main 1a2b…)" */
    static String describe(File dump) {
        List<Long> vs = versions(dump);
        if (vs.isEmpty()) return "no game code (no exefs/main in the base or an update)";
        StringBuilder s = new StringBuilder();
        for (int i = 0; i < vs.size(); i++) {
            long v = vs.get(i);
            s.append(i == 0 ? "" : i == vs.size() - 1 ? " and " : ", ").append(name(v));
            String id = mainBuild(dump, v);
            if (id != null) s.append(" (main ").append(id, 0, 16).append("…)");
        }
        return s.toString();
    }

    /** What {@link #find} found: the game and the version Prepare starts from with its modules' build IDs, or why there is none (error, a sentence) */
    static final class Found {
        String titleId, error;
        long version = -1;
        long build = -1;   // the profile's build row (its version key) whose build IDs the version's modules have: another number than version when the dump keeps that code under another version
        final Map<String, String> buildIds = new LinkedHashMap<>();   // module → its NSO build ID (64 hex digits)
        int dlc;
        boolean otherBuild;   // refused only because no version is one of the profile's builds: Try anyway (find with anyBuild) can prepare it untested
        boolean untested;     // found with anyBuild: the newest version, of a build the profile does not list
        String detail = "";   // the technical part of error (build IDs, what this app supports), for Details
    }

    /**
     * The version of a dump Prepare starts from, in any of the three layouts: its title ID (the base's main.npdm, else the newest update's), then, newest first,
     * the version whose modules are one of the profile's builds (by their NSO build IDs, wherever the version's code is), with its main.npdm of that title and a
     * RomFS with files (its own or the base's). A dump of another build is refused with what it holds and what this app supports.
     */
    static Found find(File dump) { return find(dump, false); }

    /**
     * anyBuild (Try anyway, the player's choice after a warning): a dump none of whose versions is one of the profile's builds is not refused; its newest version with
     * main.npdm and a RomFS is taken (untested), with its modules' own build IDs. The rewriter then applies only what holds for any build (build-gated cuts and the
     * host's fixed addresses check the build ID), and the shaders are found by key
     */
    static Found find(File dump, boolean anyBuild) {
        Found f = new Found();
        f.error = find(f, dump, anyBuild);
        return f;
    }

    private static String find(Found f, File dump, boolean anyBuild) {
        String fn = dump.getName();
        boolean nup = Nup.isNup(dump);
        if (Nup.wrongCase(dump)) return fn + ": rename it so that its name ends in \"" + Nup.rightExt(fn) + "\" (lower case); the tools and the game read only that name.";
        if (nup) {
            if (!Nup.picked(dump) && (!dump.isFile() || !dump.canRead())) return dump + " is not a file this app can read. Check that All files access is on.";
            try { Nup.open(dump); } catch (IOException e) { return fn + " cannot be used: " + e.getMessage(); }
        } else if (!dump.isDirectory()) return dump + " is not a folder this app can read. Check that All files access is on.";
        List<Long> have = versions(dump);
        if (have.isEmpty()) {
            if (!nup && new File(dump, "exefs/main.npdm").isFile())
                return fn + " is one version's folder. Pick the game folder above it, the one with base/ (and updates/).";
            return nup ? fn + " holds no game code: no exefs/main in its base or an update package."
                    : dump + " is not a game folder: it has no base/exefs/main and no updates/<version>/exefs/main. Pick the folder with base/ or updates/ (and dlc/).";
        }
        try {
            f.titleId = Pack.titleIdOf(dump);
        } catch (IOException e) {
            return e.getMessage();
        }
        Profile prof = Profile.of(f.titleId);
        if (prof == null) {
            // a dump whose program n > 0 this APK runs (Pack.playableIdOf) holds that program: Profile.missing's sentence for a Switch 1-only dump does not apply
            String other;
            try { other = Pack.playableIdOf(dump); } catch (IOException e) { other = f.titleId; }
            return other.equals(f.titleId) ? Profile.missing(f.titleId, null) : Profile.notIncluded(f.titleId, null);
        }
        Map<Long, Map<String, String>> builds = prof.buildMap();
        for (int i = have.size() - 1; i >= 0 && f.version < 0; i--) {
            long v = have.get(i);
            for (Map.Entry<Long, Map<String, String>> row : builds.entrySet()) {
                Map<String, String> ids = ids(dump, v, row.getValue());
                if (ids != null) { f.version = v; f.build = row.getKey(); f.buildIds.putAll(ids); break; }
            }
        }
        if (f.version < 0 && anyBuild) {   // Try anyway: the newest version that has its code, its main.npdm and a RomFS, with its modules' own build IDs
            Map<String, String> first = builds.isEmpty() ? Map.of() : builds.values().iterator().next();
            for (int i = have.size() - 1; i >= 0 && f.version < 0; i--) {
                long v = have.get(i);
                if (!exists(dump, v, "exefs/main.npdm") || !hasRomfs(dump, v)) continue;
                Map<String, String> ids = new LinkedHashMap<>();
                for (String m : first.keySet()) {
                    try {
                        BuildCheck.Mod mod = BuildCheck.mod(dump, String.valueOf(v), m);
                        if (mod.exists()) ids.put(m, BuildCheck.nsoBuildId(mod.head(0x60), mod.label));
                    } catch (IOException e) {
                        // an unreadable module: the rewrite says so
                    }
                }
                if (!ids.containsKey("main")) continue;
                f.version = v;
                f.untested = true;
                f.buildIds.putAll(ids);
            }
        }
        if (f.version < 0) {
            f.otherBuild = true;
            f.detail = "The dump holds " + describe(dump) + ".\n" + prof.supported();
            return "These game files hold " + prof.name + " (" + Profile.versionName(have.get(have.size() - 1)) + "), not a build this app supports (it supports " + prof.supportedShort()
                    + "). Dump that version, or Try anyway: parts of the picture are likely to be missing, or it may not start or crash.";
        }
        long v = f.version;
        String where = nup ? fn + ":" + selector(dump, v, false) : name(v);
        if (!exists(dump, v, "exefs/main.npdm")) return where + " has no exefs/main.npdm: the game files are incomplete.";
        if (!hasRomfs(dump, v)) return name(v) + " of " + fn + " has no RomFS with files (neither its own nor the base's): the game files are incomplete.";
        try {
            String id = npdmTitle(dump, v);
            if (!id.equals(f.titleId)) return where + " is of " + id + ", the game is " + f.titleId + ".";
            if (nup) f.dlc = Nup.open(dump).of(Nup.ADDON).size();
        } catch (IOException e) {
            return where + ": " + e.getMessage();
        }
        if (!nup) {
            File[] dlc = new File(dump, "dlc").listFiles(File::isDirectory);
            f.dlc = dlc == null ? 0 : dlc.length;
        }
        // the RomFS is this version's data (game.tsv romfs_check: a file line that differs between versions, where romfs_marker cannot tell)
        // (Try anyway: not checked, the rows are of the builds the profile lists)
        return f.untested ? null : RomfsCheck.check(prof, path(dump, v, "romfs"), f.buildIds.get("main"), f.build >= 0 ? f.build : v);   // named by the build's own version (BuildCheck.build)
    }

    /**
     * The newest version of a dump whose modules are this build (module → build ID, by prefix: game.tsv keeps 16 bytes, pack.tsv 32), -1 when none. A build is
     * identified by its code, not by its version number: identical build IDs are identical code (the rewriter's cuts and the host's build gates are keyed by
     * build ID), so a dump that keeps a supported build's code under another version number (Mario Kart World "1.8.1" with 1.8.0's modules) is that build
     */
    static long versionWith(File dump, Map<String, String> build) {
        if (build == null || build.isEmpty()) return -1;
        List<Long> vs = versions(dump);
        for (int i = vs.size() - 1; i >= 0; i--) if (ids(dump, vs.get(i), build) != null) return vs.get(i);
        return -1;
    }

    /** A version's modules' build IDs when they are all of this profile build row's, else null */
    private static Map<String, String> ids(File dump, long v, Map<String, String> row) {
        Map<String, String> out = new LinkedHashMap<>();
        if (row.isEmpty()) return null;
        for (Map.Entry<String, String> m : row.entrySet()) {
            try {
                BuildCheck.Mod mod = BuildCheck.mod(dump, String.valueOf(v), m.getKey());
                if (!mod.exists()) return null;
                String id = BuildCheck.nsoBuildId(mod.head(0x60), mod.label);
                if (!id.startsWith(m.getValue())) return null;
                out.put(m.getKey(), id);
            } catch (IOException e) {
                return null;
            }
        }
        return out;
    }

    /** The program ID of a version's main.npdm (its own, else the base's) */
    static String npdmTitle(File dump, long v) throws IOException {
        if (!Nup.isNup(dump)) return Pack.programId(new File(path(dump, v, "exefs/main.npdm")));
        String sel = fileSelector(dump, v, "exefs/main.npdm");
        Nup n = Nup.open(Nup.holder(dump, sel));
        Nup.Pkg p = n.find(sel);
        Nup.Node x = p == null ? null : n.lookup(p, "exefs/main.npdm");
        if (x == null || x.dir) throw new IOException("no exefs/main.npdm");
        return Pack.programId(n.read(x, -1), dump.getName() + ":" + sel + "/exefs/main.npdm");
    }

    /** A version's main build ID (32 hex digits, lower case), null when it cannot be read */
    static String mainBuild(File dump, long v) {
        try {
            BuildCheck.Mod m = BuildCheck.mod(dump, String.valueOf(v), "main");
            if (!m.exists()) return null;
            return BuildCheck.nsoBuildId(m.head(0x60), m.label).substring(0, 32).toLowerCase(Locale.ROOT);
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }
}
