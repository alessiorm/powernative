package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;

/** A port reads the same update as the game, from a folder or a packaged dump. */
final class ModGameFiles {
    private ModGameFiles() {}

    static ModPort.GameFiles open(String romfs) throws IOException {
        if (romfs == null) throw new IOException("game data unavailable");
        Nup.Ref ref = Nup.parse(romfs);
        if (ref == null) return path -> {
            File f = new File(romfs, path);
            if (!f.isFile()) return null;
            checkSize(f.length());
            return Files.readAllBytes(f.toPath());
        };
        Nup nup = Nup.open(new File(ref.path));
        Nup.Pkg pkg = nup.resolve(ref.selector);
        if (pkg == null) throw new IOException("game update unavailable");
        String prefix = (ref.sub.isEmpty() ? "romfs" : ref.sub) + "/";
        return path -> {
            Nup.Node node = nup.lookup(pkg, prefix + path);
            if (node == null || node.dir) return null;
            checkSize(node.size);
            return nup.read(node, -1);
        };
    }

    private static void checkSize(long size) throws IOException {
        if (size > 64L << 20) throw new IOException("game resource too large for conversion");
    }
}
