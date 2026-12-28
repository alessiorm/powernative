package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;
import java.util.zip.CRC32;

/** Carry selected SARC entries into a newer game's archive and update its resource allocation table. */
final class ModArchive {
    private ModArchive() {}

    static void merge(File tree, List<String[]> rows, List<String> entries, ModPort.GameFiles game,
                      Map<String, byte[]> edited) throws IOException {
        Map<Integer, Integer> growth = new TreeMap<>(Integer::compareUnsigned);
        List<String> paths = new ArrayList<>(entries);
        for (String[] row : rows) {
            if (!row[0].equals("archive")) continue;
            Sarc mod = Sarc.read(source(tree, row[1]));
            byte[] original = original(game, row[2]);
            Sarc base = Sarc.read(original);
            for (String name : entries) {
                Sarc.Entry src = mod.get(name), dst = base.get(name);
                if (src == null) throw new IOException("missing mod entry " + name);
                if (dst == null) base.files.add(src);
                else dst.data = src.data;
            }
            base.files.sort((a, b) -> Integer.compareUnsigned(a.hash, b.hash));
            byte[] merged = base.write();
            // Preserve the current archive's reader overhead when its data grows.
            growth.put(hash(logical(row[2])), Math.max(0, merged.length - original.length));
            edited.put("romfs/" + row[2], stored(merged));
        }
        for (String path : ModPort.filesUnder(tree)) {
            if (rows.stream().noneMatch(r -> path.equals(r[1]))) paths.add(logical(path));
        }
        for (String[] row : rows) {
            if (!row[0].equals("sizes")) continue;
            byte[] old = source(tree, row[1]), current = original(game, row[2]);
            Map<Integer, Integer> from = sizes(old), values = sizes(current);
            Map<Integer, Integer> limits = new TreeMap<>(growth);
            for (Map.Entry<Integer, Integer> delta : limits.entrySet()) {
                Integer size = values.get(delta.getKey());
                if (size == null || size > Integer.MAX_VALUE - delta.getValue())
                    throw new IOException("missing or invalid archive allocation");
                delta.setValue(size + delta.getValue());
            }
            for (String name : paths) {
                int key = hash(name);
                if (from.containsKey(key)) limits.merge(key, from.get(key), Math::max);
            }
            edited.put("romfs/" + row[2], stored(grow(current, values, limits)));
        }
    }

    private static String logical(String path) {
        return path.endsWith(".zs") ? path.substring(0, path.length() - 3) : path;
    }

    private static int hash(String path) {
        CRC32 crc = new CRC32();
        crc.update(path.getBytes(StandardCharsets.UTF_8));
        return (int) crc.getValue();
    }

    private static byte[] source(File tree, String path) throws IOException {
        File f = new File(tree, path);
        if (f.length() > 32 << 20) throw new IOException("mod archive too large");
        return unpack(Files.readAllBytes(f.toPath()));
    }

    private static byte[] original(ModPort.GameFiles game, String path) throws IOException {
        byte[] raw = game.read(path);
        if (raw == null) throw new IOException("missing game archive " + path);
        return unpack(raw);
    }

    private static byte[] unpack(byte[] src) throws IOException {
        long size = Zstd.contentSize(src);
        if (size < 0 || size > 32 << 20) throw new IOException("invalid archive size");
        return Zstd.decode(src, 0, src.length, size);
    }

    // Zstandard raw blocks with a 128 KiB window. The host checks for a frame on .zs opens.
    static byte[] stored(byte[] data) {
        int block = 1 << 17;
        ByteBuffer out = ByteBuffer.allocate(10 + data.length + 3 * ((data.length + block - 1) / block)).order(ByteOrder.LITTLE_ENDIAN);
        out.putInt(0xfd2fb528).put((byte) 0x80).put((byte) 0x38).putInt(data.length);
        for (int i = 0; i < data.length; i += block) {
            int n = Math.min(block, data.length - i);
            int header = n << 3 | (i + n == data.length ? 1 : 0);
            out.putShort((short) header).put((byte) (header >>> 16)).put(data, i, n);
        }
        return out.array();
    }

    static Map<Integer, Integer> sizes(byte[] raw) throws IOException {
        ByteBuffer b = ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN);
        if (raw.length < 22 || !new String(raw, 0, 6, StandardCharsets.US_ASCII).equals("RESTBL") || b.getInt(6) != 1)
            throw new IOException("unknown resource table");
        int count = b.getInt(14);
        if (count < 0 || count > (raw.length - 22) / 8) throw new IOException("incomplete resource table");
        Map<Integer, Integer> values = new TreeMap<>(Integer::compareUnsigned);
        b.position(22);
        for (int i = 0; i < count; i++) {
            int hash = b.getInt(), size = b.getInt();
            if (size < 0 || values.put(hash, size) != null) throw new IOException("invalid resource table");
        }
        return values;
    }

    // Preserve the newer version's named collision records and every unrelated limit.
    static byte[] grow(byte[] raw, Map<Integer, Integer> values, Map<Integer, Integer> limits) throws IOException {
        int n = values.size();
        for (Map.Entry<Integer, Integer> e : limits.entrySet()) values.merge(e.getKey(), e.getValue(), Math::max);
        ByteBuffer out = ByteBuffer.allocate(raw.length + (values.size() - n) * 8).order(ByteOrder.LITTLE_ENDIAN);
        out.put(raw, 0, 22).putInt(14, values.size());
        for (Map.Entry<Integer, Integer> e : values.entrySet()) out.putInt(e.getKey()).putInt(e.getValue());
        out.put(raw, 22 + n * 8, raw.length - 22 - n * 8);
        return out.array();
    }
}
