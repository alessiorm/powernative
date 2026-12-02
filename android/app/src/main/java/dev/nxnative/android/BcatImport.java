package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.StandardOpenOption;
import java.util.Arrays;
import java.util.Comparator;
import java.util.Enumeration;
import java.util.HashSet;
import java.util.LinkedHashSet;
import java.util.Locale;
import java.util.Set;
import java.util.zip.CheckedInputStream;
import java.util.zip.CRC32;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/** Stages a user-supplied delivery cache before publishing it with the pack directory swap. */
final class BcatImport {
    static final String ZA = "0100F43008C44000";
    static final int MAX_DEPTH = 6;
    private static final int MAX_ENTRIES = 8192;
    private static final long MAX_BYTES = 256L << 20;
    private static final Set<String> WILD_AREA_FILES = Set.of("bonus_rewards", "dai_encount", "drop_rewards", "normal_encount");
    private static final Set<String> RAID_FILES = Set.of("fixed_reward_item_array", "lottery_reward_item_array", "raid_enemy_array", "raid_priority_array");
    private static final String RAID_VERSION_3 = "_3_0_0";
    private static final String RAID_IDENTIFIER = "event_raid_identifier";
    private static final Set<String> OUTBREAK_FILES = Set.of("pokedata_array", "zone_main_array", "zone_su1_array");
    private enum GiftFormat {
        LGPE(".wb7full", 0x310, "normal", null, 0x208, 0x202),
        SWSH(".wc8", 0x2d0, "normal", "distribution_internet", 8, 0x2cc),
        BDSP(".wb8", 0x2dc, "99", "99", 8, 0x2d0),
        PLA(".wa8", 0x2c8, "normal", "distribution_internet", 8, 0x2c4),
        SV(".wc9", 0x2c8, "normal", "distribution_internet", 8, 0x2c4),
        PLZA(".wa9", 0x2c8, "normal", "distribution_internet", 8, -1);

        final String extension, directory, bundle;
        final int size, idOffset, checksumOffset;

        GiftFormat(String extension, int size, String directory, String bundle, int idOffset, int checksumOffset) {
            this.extension = extension;
            this.size = size;
            this.directory = directory;
            this.bundle = bundle;
            this.idOffset = idOffset;
            this.checksumOffset = checksumOffset;
        }

        static GiftFormat forTitle(String titleId) {
            return switch (titleId) {
                case "010003F003A34000", "0100187003A36000" -> LGPE;
                case "0100ABF008968000", "01008DB008C2C000" -> SWSH;
                case "0100000011D90000", "010018E011D92000" -> BDSP;
                case "01001F5010DFA000" -> PLA;
                case "0100A3D008C5C000", "01008F6008C5E000" -> SV;
                case ZA -> PLZA;
                default -> null;
            };
        }

        boolean matches(byte[] card) {
            if (card.length != size) return false;
            if (this == PLZA) return card[0x2c0] != 0;
            if (this == PLA && card[0x0f] == 0) return false;
            if (this == SV && (card[0x0f] != 0 || card[0x2c0] != 0)) return false;
            int id = readU16(card, idOffset);
            if (id == 0 || this == BDSP && id > 2047) return false;
            // CRC-16/CCITT-FALSE over the card with its checksum field cleared.
            int crc = 0xffff;
            for (int i = 0; i < card.length; i++) {
                int value = i == checksumOffset || i == checksumOffset + 1 ? 0 : Byte.toUnsignedInt(card[i]);
                crc ^= value << 8;
                for (int bit = 0; bit < 8; bit++)
                    crc = ((crc << 1) ^ ((crc & 0x8000) != 0 ? 0x1021 : 0)) & 0xffff;
            }
            return readU16(card, checksumOffset) == crc;
        }
    }

    private static int readU16(byte[] card, int offset) {
        return Byte.toUnsignedInt(card[offset]) | Byte.toUnsignedInt(card[offset + 1]) << 8;
    }

    static String giftExtension(String titleId) {
        GiftFormat format = GiftFormat.forTitle(titleId);
        return format == null ? null : format.extension;
    }

    static boolean acceptsEventGallery(String titleId) {
        GiftFormat format = GiftFormat.forTitle(titleId);
        return format == GiftFormat.SWSH || format == GiftFormat.SV;
    }

    static boolean giftFile(String name, String extension) {
        String lower = name.toLowerCase(Locale.ROOT);
        return lower.endsWith(extension) || lower.endsWith(".bin") || !lower.contains(".");
    }
    private final Set<String> entries = new HashSet<>();
    private final byte[] buffer = new byte[64 << 10];
    private long bytes;

    private BcatImport() {}

    interface Source { void copyTo(BcatImport read, File to) throws IOException; }

    static int install(File target, String titleId, Source source) throws IOException {
        Files.createDirectories(target.getParentFile().toPath());
        PackZip.recover(target);
        if (!target.exists() && new File(target.getPath() + PackZip.REPLACED).exists())
            throw new IOException("Cannot recover the previous BCAT cache.");
        File work = new File(target.getParentFile(), target.getName() + ".import");
        SaveStore.deleteTree(work);
        mkdir(work);
        try {
            File input = new File(work, "input");
            mkdir(input);
            source.copyTo(new BcatImport(), input);
            File cache = new File(work, "cache");
            mkdir(cache);
            GiftFormat format = GiftFormat.forTitle(titleId);
            int count = normalize(input, cache, target, format);
            if (count == 0) throw new IOException("The import contains no BCAT files.");
            // Let's Go reads zone after normal and drops the gift list if the directory is missing.
            if (format == GiftFormat.LGPE && new File(cache, format.directory).isDirectory())
                Files.createDirectories(new File(cache, "zone").toPath());
            PackZip.swapIn(cache, target);
            return count;
        } finally {
            SaveStore.deleteTree(work);
        }
    }

    static String component(String name) throws IOException {
        if (name == null || name.isBlank() || name.equals(".") || name.equals("..")
                || name.indexOf('/') >= 0 || name.indexOf('\\') >= 0 || name.indexOf(':') >= 0
                || name.chars().anyMatch(Character::isISOControl))
            throw new IOException("Invalid BCAT path component.");
        return name;
    }

    void directory(File root, File dir) throws IOException {
        entry(root, dir);
        Files.createDirectories(dir.toPath());
    }

    void file(File root, File file, InputStream in) throws IOException {
        entry(root, file);
        Files.createDirectories(file.getParentFile().toPath());
        if (in == null) throw new IOException("Cannot read " + file.getName());
        try (OutputStream out = Files.newOutputStream(file.toPath(), StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE)) {
            transfer(in, out);
        }
    }

    private void entry(File root, File path) throws IOException {
        String name = root.toPath().relativize(path.toPath()).toString().toLowerCase(Locale.ROOT);
        if (!entries.add(name)) throw new IOException("Duplicate BCAT path " + name);
        if (entries.size() > MAX_ENTRIES) throw new IOException("The BCAT import has too many entries.");
    }

    private void transfer(InputStream in, OutputStream out) throws IOException {
        for (int n; (n = in.read(buffer)) != -1; ) {
            bytes += n;
            if (bytes > MAX_BYTES) throw new IOException("The BCAT import exceeds 256 MiB.");
            out.write(buffer, 0, n);
        }
    }

    void zip(File root, InputStream in) throws IOException {
        if (in == null) throw new IOException("Cannot open the BCAT ZIP.");
        File archive = new File(root.getParentFile(), "input.zip");
        try (OutputStream out = Files.newOutputStream(archive.toPath())) { transfer(in, out); }
        bytes = 0;
        try (ZipFile zip = new ZipFile(archive)) {
            Enumeration<? extends ZipEntry> all = zip.entries();
            while (all.hasMoreElements()) {
                ZipEntry item = all.nextElement();
                String name = item.getName();
                if (item.isDirectory()) name = name.substring(0, name.length() - 1);
                String[] parts = name.split("/", -1);
                if (parts.length > MAX_DEPTH) throw new IOException("The BCAT ZIP has too many nested folders.");
                File path = root;
                for (String part : parts) path = new File(path, component(part));
                if (item.isDirectory()) {
                    directory(root, path);
                } else {
                    try (CheckedInputStream data = new CheckedInputStream(zip.getInputStream(item), new CRC32())) {
                        file(root, path, data);
                        if (item.getCrc() != data.getChecksum().getValue() || path.length() != item.getSize())
                            throw new IOException("Damaged BCAT ZIP entry " + name);
                    }
                }
            }
        }
    }

    private static int normalize(File input, File cache, File previous, GiftFormat format) throws IOException {
        File[] children = list(input);
        File directories = new File(input, "directories");
        if (!directories.isDirectory() && children.length == 1 && children[0].isDirectory()) {
            File wrapper = children[0];
            File wrappedDump = new File(wrapper, "directories");
            File[] wrapped = list(wrapper);
            boolean deliveryDirectory = Arrays.stream(wrapped).anyMatch(f -> f.isDirectory() && f.getName().equals("files"));
            if (!deliveryDirectory && (wrappedDump.isDirectory() || Arrays.stream(wrapped).anyMatch(File::isDirectory)
                    || cardsOnly(wrapped, format) && !wrapper.getName().equals(format.directory))) {
                children = wrapped;
                directories = wrappedDump;
            }
        }
        boolean dump = directories.isDirectory();
        if (!dump) {
            boolean keepCompanions = format == GiftFormat.SV && previous.isDirectory();
            File eventCache = keepCompanions ? new File(cache.getParentFile(), "event") : cache;
            int event = importEventGallery(children, eventCache, format);
            if (event > 0) {
                if (keepCompanions) mergeEventCache(previous, eventCache, cache);
                return event;
            }
            if (cardsOnly(children, format)) {
                // Scarlet and Violet sync the other delivery directories before listing gifts.
                if (keepCompanions) SaveStore.copyTree(previous, cache);
                return packCards(children, cache, format);
            }
        }
        int count = 0;
        for (File dir : dump ? list(directories) : children) {
            if (!dir.isDirectory()) {
                if (dump || !dir.getName().equals("passphrase.bin"))
                    throw new IOException("Expected a BCAT delivery directory, found " + dir.getName());
                continue;
            }
            String name = dir.getName();
            if (!name.matches("[A-Za-z0-9_-]{1,31}")) throw new IOException("Invalid BCAT directory " + name);
            File nested = new File(dir, "files");
            File[] contents = list(dir);
            File dest = new File(cache, name);
            if (contents.length == 1 && snapshotMetadata(contents[0])) {
                // Some snapshot ZIPs represent an empty directory with its metadata alone.
                mkdir(dest);
                continue;
            }
            if (dump && !nested.isDirectory()) throw new IOException("Missing files folder in " + name);
            boolean snapshot = nested.isDirectory();
            File[] files = snapshot ? list(nested) : contents;
            if (!dump && snapshot) {
                for (File sibling : contents) {
                    if (!sibling.equals(nested) && !snapshotMetadata(sibling))
                        throw new IOException("Unexpected BCAT snapshot entry " + sibling.getName() + " in " + name);
                }
            }
            mkdir(dest);
            Arrays.sort(files, Comparator.comparing(File::getName));
            Set<ByteBuffer> cards = new LinkedHashSet<>();
            for (File file : files) {
                if (!file.isFile() || !file.getName().matches("[A-Za-z0-9_-][A-Za-z0-9_.-]{0,30}") || file.getName().endsWith("."))
                    throw new IOException("Invalid BCAT file " + file.getName());
                if (snapshot && format == GiftFormat.PLZA && name.equals(format.directory)
                        && !file.getName().equals(format.bundle) && file.length() == format.size) {
                    byte[] card = Files.readAllBytes(file.toPath());
                    if (format.matches(card)) {
                        cards.add(ByteBuffer.wrap(card));
                        continue;
                    }
                }
                Files.move(file.toPath(), new File(dest, file.getName()).toPath());
                count++;
            }
            if (!cards.isEmpty()) count += appendCards(dest, cards, format);
        }
        return count;
    }

    // EventsGallery keeps binary delivery files alongside JSON and save-editor data.
    // Use only the filenames that appear in the game's original BCAT directory.
    private static int importEventGallery(File[] children, File cache, GiftFormat format) throws IOException {
        if (format != GiftFormat.SWSH && format != GiftFormat.SV) return 0;
        File[] binary = children;
        for (File child : children) {
            if (child.isDirectory() && child.getName().equals("Files")) {
                binary = list(child);
                break;
            }
        }
        if (format == GiftFormat.SWSH)
            return importEventFiles(binary, cache, "gpoke", "", WILD_AREA_FILES, Set.of("normal_encount_rigel1", "normal_encount_rigel2"));
        int count = 0;
        for (String suffix : new String[]{"", "_1_3_0", "_2_0_0", RAID_VERSION_3})
            count += importEventFiles(binary, cache, "raid", suffix, RAID_FILES,
                    suffix.equals(RAID_VERSION_3) ? Set.of(RAID_IDENTIFIER) : Set.of());
        count += importEventFiles(binary, cache, "encountOutbreak", "_2_0_0", OUTBREAK_FILES, Set.of());
        count += importEventFiles(binary, cache, "encountOutbreak", "_3_0_0",
                Set.of("pokedata_array", "zone_main_array", "zone_su1_array", "zone_su2_array"), Set.of());
        return count;
    }

    private static void mergeEventCache(File previous, File event, File cache) throws IOException {
        SaveStore.copyTree(previous, cache);
        if (new File(event, "raid/raid_enemy_array" + RAID_VERSION_3).isFile()) {
            // The identifier belongs to the replaced raid tables and may be absent in the new event.
            Files.deleteIfExists(new File(cache, "raid/" + RAID_IDENTIFIER + RAID_VERSION_3).toPath());
        }
        SaveStore.copyTree(event, cache);
    }

    private static int importEventFiles(File[] files, File cache, String directory, String suffix,
                                        Set<String> required, Set<String> optional) throws IOException {
        Set<String> missing = new HashSet<>(required);
        File target = new File(cache, directory);
        int copied = 0;
        for (File file : files) {
            String name = file.getName();
            if (!file.isFile() || !name.endsWith(suffix)) continue;
            String base = name.substring(0, name.length() - suffix.length());
            if (!missing.remove(base) && !optional.contains(base)) continue;
            if (file.length() == 0) throw new IOException("Empty BCAT event file " + name);
            Files.createDirectories(target.toPath());
            Files.move(file.toPath(), new File(target, name).toPath());
            copied++;
        }
        if (copied > 0 && !missing.isEmpty()) throw new IOException("Incomplete BCAT event in " + directory + suffix + ".");
        return copied;
    }

    private static boolean snapshotMetadata(File file) {
        return file.isFile() && file.getName().equals("files.meta");
    }

    // A snapshot can hold both individual cards and an older bundle. Keep the bundle's order
    // and add each new payload once, including variants that share a wonder card ID.
    private static int appendCards(File normal, Set<ByteBuffer> cards, GiftFormat format) throws IOException {
        Files.createDirectories(normal.toPath());
        File bundle = new File(normal, format.bundle);
        boolean exists = bundle.isFile();
        if (exists) {
            try (InputStream in = Files.newInputStream(bundle.toPath())) {
                for (byte[] data; (data = Streams.readUpTo(in, format.size)).length != 0; ) {
                    if (!format.matches(data)) throw new IOException("Invalid Z-A wonder card in " + format.bundle);
                    cards.remove(ByteBuffer.wrap(data));
                }
            }
        }
        if (!cards.isEmpty()) {
            try (OutputStream out = Files.newOutputStream(bundle.toPath(), StandardOpenOption.CREATE, StandardOpenOption.APPEND)) {
                for (ByteBuffer card : cards) out.write(card.array());
            }
        }
        return exists ? 0 : 1;
    }

    private static boolean cardsOnly(File[] files, GiftFormat format) {
        return format != null && files.length > 0
                && Arrays.stream(files).allMatch(f -> f.isFile() && giftFile(f.getName(), format.extension));
    }

    private static int packCards(File[] cards, File cache, GiftFormat format) throws IOException {
        Arrays.sort(cards, Comparator.comparing(File::getName));
        Set<ByteBuffer> payloads = new LinkedHashSet<>();
        for (File card : cards) {
            if (card.length() == 0) throw new IOException("Empty wonder card file " + card.getName());
            try (InputStream in = Files.newInputStream(card.toPath())) {
                for (byte[] data; (data = Streams.readUpTo(in, format.size)).length != 0; ) {
                    if (!format.matches(data)) throw new IOException("Invalid " + format.extension + " wonder card in " + card.getName());
                    if (!payloads.add(ByteBuffer.wrap(data))) continue;
                    if (format == GiftFormat.LGPE && payloads.size() > 1)
                        throw new IOException("Select one wonder card for this game.");
                    if (payloads.size() > MAX_ENTRIES) throw new IOException("The BCAT import has too many wonder cards.");
                }
            }
        }
        if (payloads.isEmpty()) return 0;
        File directory = new File(cache, format.directory);
        Files.createDirectories(directory.toPath());
        String filename = format == GiftFormat.LGPE
                ? String.format(Locale.ROOT, "%04d_gift", readU16(payloads.iterator().next().array(), format.idOffset))
                : format.bundle;
        try (OutputStream out = Files.newOutputStream(new File(directory, filename).toPath())) {
            for (ByteBuffer card : payloads) out.write(card.array());
        }
        return payloads.size();
    }

    private static File[] list(File dir) throws IOException {
        File[] files = dir.listFiles();
        if (files == null) throw new IOException("Cannot list " + dir.getName());
        return files;
    }

    private static void mkdir(File dir) throws IOException { Files.createDirectory(dir.toPath()); }
}
