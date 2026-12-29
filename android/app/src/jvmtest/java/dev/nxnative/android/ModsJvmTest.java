package dev.nxnative.android;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Set;
import java.util.TreeSet;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/** Mods (the data mods' folders and zip import) on the JVM, driven by dm/tools/tests/test_android_mods.py. Prints "ok" or the failed checks. */
public final class ModsJvmTest {
    private static int fails;
    private static void check(boolean c, String m) { if (!c) { fails++; System.out.println("FAIL " + m); } }

    private static byte[] zip(String... entries) throws IOException {
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        try (ZipOutputStream z = new ZipOutputStream(b)) {
            for (String e : entries) { z.putNextEntry(new ZipEntry(e)); if (!e.endsWith("/")) z.write(e.getBytes(StandardCharsets.UTF_8)); z.closeEntry(); }
        }
        return b.toByteArray();
    }

    private static void progress(File tmp) throws IOException {
        check(ModProgress.unpackPercent(500, 500) == 0, "starting first archive");
        check(ModProgress.unpackPercent(500, 300) == 40, "second archive continues first");
        check(ModProgress.unpackPercent(500, 0) == 99, "read-ahead cannot signal completion");
        check(ModProgress.unpackPercent(0, 0) == -1, "unknown size");
        File log = new File(tmp, "build.log");
        Files.writeString(log.toPath(), "progress 100 100 done\n");
        ModProgress progress = new ModProgress(log);
        check(progress.read() == -1, "old build ignored");
        java.nio.file.StandardOpenOption append = java.nio.file.StandardOpenOption.APPEND;
        Files.writeString(log.toPath(), "progress: 1/5\nprogress 3 12 trans", append);
        check(progress.read() == -1, "scanning files and incomplete lines are not shader counts");
        Files.writeString(log.toPath(), "late\n", append);
        check(progress.read() == 25, "translation split between polls");
        Files.writeString(log.toPath(), "progress 10 0 translate\nprogress 8000000000 12 translate\n", append);
        check(progress.read() == 25, "malformed counts ignored");
        Files.writeString(log.toPath(), "progress 9 12 translate\nprogress 12 12 library\n", append);
        check(progress.read() == 99, "completion requires the service reply");
    }

    private static void packages(File tmp) throws IOException {
        for (String id : new String[] {"0100152000022000", "0400C3F00006E000"}) {
            File root = Mods.root(tmp, id);
            String prefix = "release/atmosphere/contents/" + id.toLowerCase(java.util.Locale.ROOT) + "/";
            String other = "release/atmosphere/contents/0100000000010000/romfs/";
            Mods.Imported mixed = Mods.importZip(new ByteArrayInputStream(zip(prefix + "exefs/test.pchtxt",
                    prefix + "romfs/UI/menu")), root, "Mixed.zip", null, true);
            Mods.Layers active = Mods.layers(root, Collections.emptySet(), Collections.emptyList());
            check(active.code.size() == 1 && active.base.size() == 1, "mixed code and data");
            File code = new File(active.code.get(0));
            check(new File(code, "patches/" + prefix + "exefs/test.pchtxt").isFile(), "patch is separate from RomFS");
            for (String path : new String[] {"romfs/skyline/plugins/demo.nro", "exefs/subsdk9", "exefs/main", "cheats/abc.txt"}) {
                try {
                    Mods.importZip(new ByteArrayInputStream(zip(prefix + path)), root, "unsupported.zip", null, true);
                    check(false, "accepted " + path);
                } catch (IOException expected) {
                    // Only standard patches are executable imports.
                }
            }
            Mods.Layers disabled = Mods.layers(root, Collections.singleton(mixed.dir.getName()), Collections.emptyList());
            check(disabled.code.isEmpty() && disabled.base.isEmpty(), "disable code and data together");
            Mods.deleteTree(mixed.dir);
            String bid = "000102030405060708090a0b0c0d0e0f.ips";
            String one = "atmosphere/exefs_patches/one/" + bid;
            String two = "atmosphere/exefs_patches/two/" + bid;
            Mods.Imported pair = Mods.importZip(new ByteArrayInputStream(zip(one, two)), root, "Pair.zip", null, true);
            File patches = new File(pair.dir, ".bn-layers/code/patches");
            for (String path : new String[]{one, two})
                check(Arrays.equals(Files.readAllBytes(new File(patches, path).toPath()), path.getBytes(StandardCharsets.UTF_8)),
                        "preserve independent patches with matching build IDs");
            Mods.deleteTree(pair.dir);
            Mods.Imported pack = Mods.importZip(new ByteArrayInputStream(zip("guide.txt", other + "file",
                    prefix + "RomFS/UI/cmn/menu.sarc", prefix + "RomFS/UI/cmn/common.sarc")), root, "bundle.zip");
            check(pack.files == 2 && Mods.countFiles(pack.dir) == 2 && new File(pack.dir, "UI/cmn/menu.sarc").isFile(),
                    "only the selected title's RomFS " + id);
            Mods.Imported wrapped = Mods.importZip(new ByteArrayInputStream(zip("Dark Mode/preview.jpg", "Dark Mode/readme.txt",
                    "Dark Mode/romfs/UI/cmn/menu.sarc")), root, "download_123.zip");
            check(wrapped.files == 1 && new File(wrapped.dir, "UI/cmn/menu.sarc").isFile(), "ignore wrapper and previews");
            for (String[] entries : new String[][] {
                    {other + "file", "readme.txt"}, {"red/romfs/a", "blue/romfs/a"},
                    {prefix + "exefs/main", prefix + "romfs/a"}, {"exefs/main.ips"}, {"patch.pchtxt"},
                    {"romfs/a", "romfs/./a"}, {"romfs/a/../b"}, {"romfs/a", "romfs/a/b"}}) {
                try {
                    Mods.importZip(new ByteArrayInputStream(zip(entries)), root, "invalid.zip");
                    check(false, "accepted " + Arrays.toString(entries));
                } catch (IOException expected) {
                    check(root.list().length == 2, "cleaned up failed import");
                }
            }
        }
    }

    private static void layersAndPorts(File tmp, File games) throws Exception {
        File root = Mods.root(tmp, "01007EF00011E000");
        String dlc = "atmosphere/contents/01007EF00011F001/romfs/";
        Mods.importZip(new ByteArrayInputStream(zip(dlc + "Pack/a", "01007EF00011E000/romfs/Pack/b",
                "0100000000010000/romfs/Pack/c")), root, "Both.zip");
        Mods.importZip(new ByteArrayInputStream(zip(dlc + "Pack/b")), root, "Extra.zip");
        Mods.Layers layers = Mods.layers(root, Collections.emptySet(), Collections.emptyList());
        check(new File(layers.overlay(), "Pack/b").isFile() && layers.dlc.get(1).size() == 2, "base and DLC");
        List<String> env = new ArrayList<>();
        layers.addDlc(env);
        check(env.equals(Collections.singletonList("DM_AOC_OVERLAY_1=" + String.join(":", layers.dlc.get(1)))), "DLC env");
        layers = Mods.layers(root, Collections.singleton("Both"), Collections.emptyList());
        check(layers.overlay().isEmpty() && layers.dlc.get(1).size() == 1, "disable both layers together");

        File edition = Mods.root(tmp, "04007EF00011E001");
        Mods.importZip(new ByteArrayInputStream(zip(dlc + "Pack/a", "01007EF00011F7D1/romfs/Pack/c")), edition, "DLC.zip");
        layers = Mods.layers(edition, Collections.emptySet(), Collections.emptyList());
        check(layers.dlc.size() == 1 && layers.dlc.containsKey(1), "edition uses original DLC within the packer range");

        List<ModPort> ports = new ArrayList<>();
        for (String id : new String[] {"0100152000022000", "0400C3F00006E000"})
            for (File recipe : new File(games, id + "/mod_ports").listFiles(f -> f.getName().endsWith(".tsv")))
                ports.add(ModPort.parse(recipe.getName(), new String(Files.readAllBytes(recipe.toPath()), StandardCharsets.UTF_8)));
        List<String> builds = Collections.singletonList("main=158c0c7399aabd7bf83795c2ef3484c7");
        File kart = Mods.root(tmp, "0100152000022000");
        List<String> paths = new ArrayList<>(Arrays.asList("exefs/main", "romfs/skyline/plugins/CTGPDX.nro",
                "romfs/Audio/Resource/Stream/pBGM_CT_00_N.bfstm"));
        for (int i = 0; i < 64; i++)
            paths.add(String.format(java.util.Locale.ROOT, "romfs/Course/CT_%02X/course_model.szs", i));
        byte[] fixture = zip(paths.toArray(new String[0]));
        try {
            Mods.importZip(new ByteArrayInputStream(fixture), kart, "Wrong.zip", (tree, staging) ->
                    ModPort.find(ports, tree).install(tree, staging, Collections.emptyList(), null));
            check(false, "wrong build accepted");
        } catch (IOException expected) { check(kart.list().length == 0, "wrong build cleaned"); }
        Mods.importZip(new ByteArrayInputStream(fixture), kart, "Tracks.zip", (tree, staging) ->
                ModPort.find(ports, tree).install(tree, staging, builds, path -> null));
        check(Mods.overlay(kart, Collections.emptySet()).isEmpty(), "hide conversion after game update");
        File out = new File(Mods.layers(kart, Collections.emptySet(), builds).overlay());
        check(!new File(out, "skyline").exists() && !new File(out, "exefs").exists(), "no code");
        Set<String> sources = new TreeSet<>();
        File[] courses = new File(out, "Course").listFiles();
        for (File course : courses)
            sources.add(new String(Files.readAllBytes(new File(course, "course_model.szs").toPath()), StandardCharsets.UTF_8));
        check(courses.length == 67 && sources.equals(new TreeSet<>(paths.subList(3, paths.size()))), "all tracks and seasons");

        Mods.remove(kart, "Tracks");
        Mods.importZip(new ByteArrayInputStream(zip("romfs/.omega-data", "romfs/Kart/k", "romfs/UI/cmn/menu.sarc")),
                kart, "omega-01.zip", (tree, staging) -> ModPort.find(ports, tree).install(tree, staging, builds, null));
        File omega = new File(Mods.layers(kart, Collections.emptySet(), builds).overlay());
        check(new File(omega, "Kart/k").exists() && Mods.countFiles(omega) == 1, "Omega only carries replacement assets");

        Sarc old = new Sarc(), current = new Sarc();
        old.files.add(new Sarc.Entry(1, "fade", new byte[] {1}, 4));
        current.files.add(new Sarc.Entry(1, "fade", new byte[] {2}, 4));
        current.files.add(new Sarc.Entry(2, "button", new byte[] {3}, 4));
        File tree = new File(tmp, "input");
        check(tree.mkdir(), "archive input directory");
        Files.write(new File(tree, "menu").toPath(), Sarc.yaz0Stored(old.write()));
        String nativeId = "0123456789abcdef0123456789abcdef";
        ModPort menu = ModPort.parse("menu.tsv", "name\tTest\nmatch\tromfs/menu\nmember\tromfs/menu\tfade\n"
                + "build\t" + builds.get(0).substring(5) + "\nnative\t" + nativeId);
        Mods.Converted pass = menu.install(tree, tmp, Collections.singletonList("main=" + nativeId), null);
        check(pass.tree.equals(tree) && pass.build.equals(nativeId), "native build keeps input");
        Mods.Converted edited = menu.install(tree, tmp, builds, path -> current.write());
        Sarc merged = Sarc.read(Files.readAllBytes(new File(edited.tree, "menu").toPath()));
        check(merged.get("fade").data[0] == 1 && merged.get("button").data[0] == 3, "keep current menu additions");

        byte[] data = new byte[200000];
        new java.util.Random(1).nextBytes(data);
        byte[] frame = ModArchive.stored(data);
        check(Arrays.equals(data, Zstd.decode(frame, 0, frame.length, data.length)), "multi-block Zstd");
        byte[] table = java.nio.ByteBuffer.allocate(34).order(java.nio.ByteOrder.LITTLE_ENDIAN)
                .put("RESTBL".getBytes(StandardCharsets.US_ASCII)).putInt(1).putInt(0).putInt(1).putInt(0)
                .putInt(-1).putInt(50).putInt(123).array();
        java.util.Map<Integer, Integer> limits = new java.util.HashMap<>();
        limits.put(1, 15);
        limits.put(-1, 4);
        byte[] grown = ModArchive.grow(table, ModArchive.sizes(table), limits);
        java.nio.ByteBuffer b = java.nio.ByteBuffer.wrap(grown).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        check(b.getInt(14) == 2 && b.getInt(22) == 1 && b.getInt(34) == 50 && b.getInt(38) == 123, "resource limits");
    }

    public static void main(String[] args) throws Exception {
        File tmp = Files.createTempDirectory("mods").toFile();
        File root = Mods.root(tmp, "0400A3A01EE4C000");
        check(root.getName().equals("0400A3A01EE4C000") && root.getParentFile().getName().equals("mods"), "root path");
        check(Mods.list(root).isEmpty(), "no mods yet");

        check(Mods.safeName("My Mod v1.zip").equals("My Mod v1"), "name keeps spaces, drops .zip");
        check(Mods.safeName("a:b/../c.zip").equals("c"), "name drops the path");
        check(Mods.safeName("x:y.zip").equals("x_y"), "name replaces the list separator");
        check(Mods.safeName("...").equals("mod") && Mods.safeName(null).equals("mod") && Mods.safeName(".hidden.zip").equals("hidden"), "name never empty or hidden");

        java.util.List<String> packBuilds = java.util.Arrays.asList("sdk=00112233445566778899aabbccddeeff", "main=E0F3CCFAF50065AE4EA01EB5AEB13B1A");
        check(Mods.fits("# x\n@nsobid-e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348\n@enabled\n", packBuilds), "a shipped patch fits its own build");
        check(!Mods.fits("@nsobid-e0f3ccfaf50065ae4ea01eb5aeb13b1b45da3348\n", packBuilds) && !Mods.fits("@enabled\n", packBuilds), "not another build, nor a patch without one");

        // a flat zip is taken as it is; a wrapper folder named like the zip is dropped
        Mods.Imported a = Mods.importZip(new ByteArrayInputStream(zip("motor_asset_re/a.bin", "motor_asset_re/b/c.bin")), root, "Flat.zip");
        check(a.dir.getName().equals("Flat") && a.files == 2 && new File(a.dir, "motor_asset_re/a.bin").isFile(), "flat zip kept whole");
        Mods.Imported w = Mods.importZip(new ByteArrayInputStream(zip("Wrapped/", "Wrapped/x.bin", "Wrapped/y/z.bin")), root, "Wrapped.zip");
        check(new File(w.dir, "x.bin").isFile() && new File(w.dir, "y/z.bin").isFile() && !new File(w.dir, "Wrapped").exists(), "wrapper named like the zip dropped");
        Mods.Imported v = Mods.importZip(new ByteArrayInputStream(zip("2.0.1/romfs/p.bin", "2.0.1/romfs/q.bin")), root, "Vers.zip");
        check(new File(v.dir, "p.bin").isFile() && v.files == 2, "version and romfs wrappers dropped");
        Mods.Imported s = Mods.importZip(new ByteArrayInputStream(zip("data/only.bin")), root, "Single.zip");
        check(new File(s.dir, "data/only.bin").isFile(), "a single folder that is not a wrapper stays (the game's own folder)");
        Mods.Imported mac = Mods.importZip(new ByteArrayInputStream(zip("__MACOSX/._a", "m.bin", "dir/.DS_Store", "dir/n.bin")), root, "Mac.zip");
        check(mac.files == 2 && !new File(mac.dir, "__MACOSX").exists(), "macOS metadata skipped: " + mac.files);

        // the same name again gets a number
        Mods.Imported again = Mods.importZip(new ByteArrayInputStream(zip("k.bin")), root, "Flat.zip");
        check(again.dir.getName().equals("Flat 2"), "name taken: " + again.dir.getName());
        check(Mods.names(root).equals(Arrays.asList("Flat", "Flat 2", "Mac", "Single", "Vers", "Wrapped")), "list by name: " + Mods.names(root));
        check(new File(root.getPath()).list((d, n) -> n.startsWith(".")).length == 0, "no temporary folder left");

        // paths that leave the mod are refused and leave nothing behind
        for (String bad : new String[] {"../evil.bin", "a/../../evil.bin", "/abs.bin", "C:/win.bin", "a\\..\\..\\evil.bin"}) {
            int before = Mods.list(root).size();
            boolean refused = false;
            try { Mods.importZip(new ByteArrayInputStream(zip(bad)), root, "Bad.zip"); } catch (IOException e) { refused = true; }
            check(refused && Mods.list(root).size() == before, "refused: " + bad);
        }
        check(!new File(root, "evil.bin").exists() && !new File(tmp, "evil.bin").exists() && !new File(tmp, "mods/evil.bin").exists(), "nothing written outside");
        boolean empty = false;
        try { Mods.importZip(new ByteArrayInputStream(zip("only/")), root, "Empty.zip"); } catch (IOException e) { empty = true; }
        check(empty, "a zip with no files is refused");

        // the overlay: the mods that are on, in order, as a ':' list; added after the Resolution choice's
        Set<String> off = new TreeSet<>(Collections.singleton("Flat 2"));
        String ov = Mods.overlay(root, off);
        check(!ov.contains("Flat 2") && ov.startsWith(new File(root, "Flat").getPath() + ":" + new File(root, "Mac").getPath()), "overlay: " + ov);
        check(Mods.on(root, off) == 5 && Mods.on(root, new TreeSet<>()) == 6, "count on");
        List<String> env = new ArrayList<>(Arrays.asList("A=1", "DM_ROMFS_OVERLAY=/pack/scene_res/720p", "B=2"));
        Mods.addTo(env, ov);
        check(env.get(1).equals("DM_ROMFS_OVERLAY=/pack/scene_res/720p:" + ov) && env.size() == 3, "appended to the scene overlay");
        List<String> env2 = new ArrayList<>(Collections.singletonList("A=1"));
        Mods.addTo(env2, ov);
        check(env2.equals(Arrays.asList("A=1", "DM_ROMFS_OVERLAY=" + ov)), "own line");
        List<String> env3 = new ArrayList<>(Collections.singletonList("A=1"));
        Mods.addTo(env3, "");
        check(env3.size() == 1, "nothing to add");

        // off list round trip
        check(Mods.decodeOff(Mods.encodeOff(off)).equals(off) && Mods.decodeOff("").isEmpty() && Mods.decodeOff(null).isEmpty(), "off list");

        check(Mods.countFiles(w.dir) == 2, "countFiles");
        Mods.remove(root, "Wrapped");
        Mods.remove(root, "../Flat");
        Mods.remove(root, ".");
        check(!new File(root, "Wrapped").exists() && new File(root, "Flat").isDirectory(), "remove one mod only");

        progress(tmp);
        packages(tmp);
        layersAndPorts(new File(tmp, "ports"), new File(args[0]));
        Mods.deleteTree(tmp);
        System.out.println(fails == 0 ? "ok" : fails + " failures");
        System.exit(fails == 0 ? 0 : 1);
    }
}
