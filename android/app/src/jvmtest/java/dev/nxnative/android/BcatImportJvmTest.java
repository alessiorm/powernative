package dev.nxnative.android;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;
import java.util.HexFormat;

final class BcatImportJvmTest {
    private static byte[] archive(Map<String, byte[]> entries) throws IOException {
        ByteArrayOutputStream data = new ByteArrayOutputStream();
        try (ZipOutputStream zip = new ZipOutputStream(data)) {
            for (Map.Entry<String, byte[]> entry : entries.entrySet()) {
                zip.putNextEntry(new ZipEntry(entry.getKey()));
                zip.write(entry.getValue());
                zip.closeEntry();
            }
        }
        return data.toByteArray();
    }

    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    // Sizes, checksums and format bytes for otherwise zeroed cards with ID 1.
    private static byte[] checkedCard(int size, int idOffset, int checksumOffset, String checksum, boolean arceus) {
        byte[] card = new byte[size];
        card[idOffset] = 1;
        if (arceus) card[15] = 1;
        System.arraycopy(HexFormat.of().parseHex(checksum), 0, card, checksumOffset, 2);
        return card;
    }

    private static void giftFormat(File root, String title, String extension, String path, byte[] card) throws IOException {
        File target = new File(root, title);
        byte[] zip = archive(Map.of("cards/first" + extension, card, "cards/identical" + extension, card));
        check(BcatImport.install(target, title, (read, to) -> read.zip(to, new ByteArrayInputStream(zip))) == 1, "deduplicates " + extension);
        File file = new File(target, path);
        check(Arrays.equals(card, Files.readAllBytes(file.toPath())), "installs " + extension + " at " + path);
        byte[] invalid = card.clone();
        invalid[0] ^= 1;
        try {
            BcatImport.install(target, title, (read, to) ->
                    read.file(to, new File(to, "raw"), new ByteArrayInputStream(invalid)));
            throw new AssertionError("Bad " + extension + " checksum accepted");
        } catch (IOException expected) {
            check(Arrays.equals(card, Files.readAllBytes(file.toPath())), "keeps cache after checksum error");
        }
    }

    public static void main(String[] args) throws IOException {
        File target = new File(args[0], "bcat/01006F8002326000");
        byte[] event = {7, 8, 9};
        byte[] dump = archive(Map.of("backup/directories/EventDeli/files/EventFlag.bin", event,
                "backup/directories/EventDeli/files.meta", new byte[]{1}, "backup/passphrase.bin", new byte[]{2}));
        check(BcatImport.install(target, target.getName(), (read, to) -> read.zip(to, new ByteArrayInputStream(dump))) == 1, "JKSV import");
        File imported = new File(target, "EventDeli/EventFlag.bin");
        check(Arrays.equals(event, Files.readAllBytes(imported.toPath())), "keeps payload and flattens JKSV directories");
        check(!new File(target, "passphrase.bin").exists(), "does not expose dump metadata");

        byte[] broken = archive(Map.of("../outside", new byte[]{0}));
        try {
            BcatImport.install(target, target.getName(), (read, to) -> read.zip(to, new ByteArrayInputStream(broken)));
            throw new AssertionError("ZIP path traversal accepted");
        } catch (IOException expected) {
            check(Arrays.equals(event, Files.readAllBytes(imported.toPath())), "failed import keeps previous cache");
        }

        File za = new File(target.getParentFile(), BcatImport.ZA);
        byte[] first = new byte[712], second = new byte[712];
        first[704] = 1;
        second[704] = 2;
        check(BcatImport.install(za, za.getName(), (read, to) -> {
            read.file(to, new File(to, "0200.wa9"), new ByteArrayInputStream(second));
            read.file(to, new File(to, "0100.wa9"), new ByteArrayInputStream(first));
        }) == 2, "loose WA9 import");
        File gifts = new File(za, "normal/distribution_internet");
        byte[] bundle = Files.readAllBytes(gifts.toPath());
        check(bundle.length == 1424 && bundle[704] == 1 && bundle[712 + 704] == 2, "packs cards in filename order");
        check(Arrays.equals(event, Files.readAllBytes(imported.toPath())), "other title remains isolated");

        byte[] latest = archive(Map.of("snapshot/normal/files/0200_quest", second,
                "snapshot/normal/files/0100_gift", first, "snapshot/normal/files.meta", new byte[]{1},
                "snapshot/rank_battle/files/messages", event, "snapshot/rank_battle/files.meta", new byte[]{2}));
        check(BcatImport.install(za, za.getName(), (read, to) -> read.zip(to, new ByteArrayInputStream(latest))) == 2,
                "wrapped CitrusBolt snapshot");
        check(Arrays.equals(bundle, Files.readAllBytes(gifts.toPath())), "bundles extensionless normal cards");
        check(Arrays.equals(event, Files.readAllBytes(new File(za, "rank_battle/messages").toPath())),
                "flattens and preserves non-card payloads");
        check(Arrays.equals(new String[]{"distribution_internet"}, gifts.getParentFile().list()),
                "omits the original cards and snapshot metadata from the installed directory");

        byte[] cumulative = archive(Map.of("normal/files/distribution_internet", second,
                "normal/files/duplicate", second, "normal/files/new_card", first,
                "normal/files/other", event, "normal/files.meta", new byte[]{1}));
        check(BcatImport.install(za, za.getName(), (read, to) -> read.zip(to, new ByteArrayInputStream(cumulative))) == 2,
                "CitrusBolt snapshot with one delivery directory and an existing bundle");
        byte[] merged = Files.readAllBytes(gifts.toPath());
        check(merged.length == 1424 && merged[704] == 2 && merged[712 + 704] == 1,
                "keeps the original bundle first and adds only the missing card");
        check(Arrays.equals(event, Files.readAllBytes(new File(za, "normal/other").toPath())),
                "preserves non-card files in normal");

        byte[] metadataOnly = archive(Map.of("normal/files.meta", new byte[]{1}));
        try {
            BcatImport.install(za, za.getName(), (read, to) -> read.zip(to, new ByteArrayInputStream(metadataOnly)));
            throw new AssertionError("Metadata-only snapshot accepted");
        } catch (IOException expected) {
            check(Arrays.equals(merged, Files.readAllBytes(gifts.toPath())), "metadata-only import keeps the existing bundle");
        }
        File root = target.getParentFile();
        giftFormat(root, "01001F5010DFA000", ".wa8", "normal/distribution_internet",
                checkedCard(712, 8, 708, "9959", true));
        giftFormat(root, "0100ABF008968000", ".wc8", "normal/distribution_internet",
                checkedCard(720, 8, 716, "1a5a", false));
        giftFormat(root, "0100000011D90000", ".wb8", "99/99",
                checkedCard(732, 8, 720, "52a0", false));
        giftFormat(root, "01008F6008C5E000", ".wc9", "normal/distribution_internet",
                checkedCard(712, 8, 708, "8dfd", false));
        giftFormat(root, "0100187003A36000", ".wb7full", "normal/0001_gift",
                checkedCard(784, 520, 514, "e0de", false));
        File eevee = new File(root, "0100187003A36000");
        check(new File(eevee, "zone").isDirectory(), "creates the companion directory for Let's Go");
        byte[] zone = archive(Map.of("normal/files/0001_gift", checkedCard(784, 520, 514, "e0de", false),
                "zone/files/0002_zone", event, "zone/files.meta", new byte[]{1}));
        check(BcatImport.install(eevee, eevee.getName(), (read, to) ->
                read.zip(to, new ByteArrayInputStream(zone))) == 2, "imports a Let's Go snapshot with zone data");
        check(Arrays.equals(event, Files.readAllBytes(new File(eevee, "zone/0002_zone").toPath())),
                "preserves existing Let's Go zone data");
        File violet = new File(root, "01008F6008C5E000");
        byte[] variant = checkedCard(712, 8, 708, "929d", false);
        variant[42] = 1;
        byte[] variants = archive(Map.of("a.wc9", checkedCard(712, 8, 708, "8dfd", false), "b.wc9", variant));
        check(BcatImport.install(violet, violet.getName(), (read, to) ->
                read.zip(to, new ByteArrayInputStream(variants))) == 2, "preserves distinct cards with the same card ID");
        byte[] snapshot = archive(Map.of("directories/raid/files/raid_enemy_array_3_0_0", event,
                "directories/encountOutbreak/files/pokedata_array", event,
                "directories/stadium/files/terms_version", event,
                "directories/normal/files.meta", new byte[]{1}));
        check(BcatImport.install(violet, violet.getName(), (read, to) ->
                read.zip(to, new ByteArrayInputStream(snapshot))) == 3, "imports event snapshot without wonder cards");
        check(Arrays.equals(event, Files.readAllBytes(new File(violet, "encountOutbreak/pokedata_array").toPath())),
                "keeps the outbreak filename and directory");
        check(new File(violet, "normal").isDirectory() && !new File(violet, "normal/files.meta").exists(),
                "preserves empty delivery directories without their metadata");
        check(BcatImport.install(violet, violet.getName(), (read, to) ->
                read.zip(to, new ByteArrayInputStream(variants))) == 2, "imports loose cards over an event snapshot");
        for (String path : new String[]{"raid/raid_enemy_array_3_0_0", "encountOutbreak/pokedata_array", "stadium/terms_version"})
            check(Arrays.equals(event, Files.readAllBytes(new File(violet, path).toPath())), "keeps " + path + " when importing cards");
        check(new File(violet, "normal/distribution_internet").length() == 1424, "installs the selected Violet bundle");
        Files.move(violet.toPath(), new File(violet.getPath() + PackZip.REPLACED).toPath());
        check(BcatImport.install(violet, violet.getName(), (read, to) ->
                read.file(to, new File(to, "new.wc9"), new ByteArrayInputStream(variant))) == 1, "replaces Violet's gift bundle");
        check(Arrays.equals(variant, Files.readAllBytes(new File(violet, "normal/distribution_internet").toPath())),
                "the new bundle contains just the selected cards");
        check(Arrays.equals(event, Files.readAllBytes(new File(violet, "stadium/terms_version").toPath())),
                "recovers the companion files before retrying a card import");
        byte[] raid = archive(Map.of("Eevee Spotlight/Files/raid_enemy_array", event,
                "Eevee Spotlight/Files/raid_priority_array", event, "Eevee Spotlight/Files/fixed_reward_item_array", event,
                "Eevee Spotlight/Files/lottery_reward_item_array", event, "Eevee Spotlight/Files/event_raid_identifier", event,
                "Eevee Spotlight/Json/raid_enemy_array.json", event, "Eevee Spotlight/Identifier.txt", event));
        check(BcatImport.install(violet, violet.getName(), (read, to) ->
                read.zip(to, new ByteArrayInputStream(raid))) == 4, "imports a wrapped EventsGallery raid");
        check(new File(violet, "raid/raid_enemy_array").isFile(), "uses the original raid directory and filename");
        check(!new File(violet, "raid/event_raid_identifier").exists(), "skips the save-editor raid identifier");
        Map<String, byte[]> versionedRaid = new java.util.HashMap<>();
        byte[] newerEvent = {5, 6};
        for (String table : new String[]{"raid_enemy_array", "raid_priority_array", "fixed_reward_item_array", "lottery_reward_item_array"})
            versionedRaid.put("Files/" + table + "_3_0_0", newerEvent);
        String identifier = "event_raid_identifier_3_0_0";
        versionedRaid.put("Files/" + identifier, new byte[]{1, 0, 0, 0});
        byte[] identifiedRaid = archive(versionedRaid);
        check(BcatImport.install(violet, violet.getName(), (read, to) ->
                read.zip(to, new ByteArrayInputStream(identifiedRaid))) == 5, "imports the versioned raid and its identifier");
        check(Arrays.equals(new byte[]{1, 0, 0, 0}, Files.readAllBytes(new File(violet, "raid/" + identifier).toPath())),
                "keeps the versioned raid identifier");
        check(Arrays.equals(newerEvent, Files.readAllBytes(new File(violet, "raid/raid_enemy_array_3_0_0").toPath())),
                "updates the selected raid version");
        check(Arrays.equals(event, Files.readAllBytes(new File(violet, "raid/raid_enemy_array").toPath())),
                "retains raid tables for other versions");
        versionedRaid.remove("Files/" + identifier);
        byte[] unidentifiedRaid = archive(versionedRaid);
        check(BcatImport.install(violet, violet.getName(), (read, to) ->
                read.zip(to, new ByteArrayInputStream(unidentifiedRaid))) == 4, "imports a raid without an identifier");
        check(!new File(violet, "raid/" + identifier).exists(), "clears the replaced raid's identifier");
        byte[] outbreak = archive(Map.of("Files/pokedata_array_2_0_0", event, "Files/zone_main_array_2_0_0", event,
                "Files/zone_su1_array_2_0_0", event, "Encounters.txt", event));
        check(BcatImport.install(violet, violet.getName(), (read, to) ->
                read.zip(to, new ByteArrayInputStream(outbreak))) == 3, "imports a Teal Mask outbreak");
        check(new File(violet, "encountOutbreak/pokedata_array_2_0_0").isFile(), "preserves the outbreak version suffix");
        check(Arrays.equals(variant, Files.readAllBytes(new File(violet, "normal/distribution_internet").toPath())),
                "raid and outbreak imports keep the imported gifts");
        check(Arrays.equals(event, Files.readAllBytes(new File(violet, "stadium/terms_version").toPath())),
                "raid and outbreak imports keep the stadium payloads");
        check(Arrays.equals(newerEvent, Files.readAllBytes(new File(violet, "raid/raid_enemy_array_3_0_0").toPath())),
                "an outbreak import keeps the imported raid");
        File sword = new File(root, "0100ABF008968000");
        byte[] wildArea = archive(Map.of("Index 001/bonus_rewards", event, "Index 001/dai_encount", event,
                "Index 001/drop_rewards", event, "Index 001/normal_encount", event));
        check(BcatImport.install(sword, sword.getName(), (read, to) ->
                read.zip(to, new ByteArrayInputStream(wildArea))) == 4, "imports an EventsGallery Wild Area event");
        check(new File(sword, "gpoke/normal_encount").isFile(), "uses the Wild Area delivery directory");
        System.out.println("ok BCAT imports");
    }
}
