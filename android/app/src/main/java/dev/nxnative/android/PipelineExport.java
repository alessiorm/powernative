package dev.nxnative.android;

import java.io.BufferedReader;
import java.io.BufferedWriter;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.TreeMap;
import java.util.regex.Pattern;

/** Only typed draw records leave the game directory. Neither logs nor Vulkan cache files are attachments. */
final class PipelineExport {
    private static final Pattern MODULE = Pattern.compile("(main|sdk|subsdk[0-9]{1,2}|rtld)=[a-f0-9]{32}");
    private static final Pattern DRAW = Pattern.compile("draw\\t[a-f0-9]{16}\\t[a-f0-9]{16}\\t(?:[a-f0-9]{2}){42,212}\\t[0-9]{1,10}\\t[0-9]{1,10}\\t[0-9]{1,10}");
    private static final int LIMIT = 16384;

    static String name(String id) {
        if (!id.matches("[0-9A-F]{16}")) throw new IllegalArgumentException();
        return id + "-pipelines.txt";
    }

    private static boolean header(String line, String id) {
        if (!line.startsWith("BNP1\t" + id + "\t3710792d\t")) return false;
        String[] parts = line.split("\t", -1);
        HashSet<String> modules = new HashSet<>();
        for (int i = 3; i < parts.length; i++) {
            if (!MODULE.matcher(parts[i]).matches()) return false;
            if (!modules.add(parts[i].substring(0, parts[i].indexOf('=')))) return false;
        }
        return modules.contains("main");
    }

    private static long waitUs(String line) {
        return Long.parseLong(line.substring(line.lastIndexOf('\t') + 1));
    }

    // Keep the longest wait for every possible --min-ms cutoff. A sample
    // qualifies up to min(build, wait). Wait decreases as that cutoff rises.
    private static int record(TreeMap<Long, String> samples, String line, long build, long wait, boolean full) {
        long cutoff = Math.min(build, wait);
        Map.Entry<Long, String> higher = samples.ceilingEntry(cutoff);
        if (higher != null && waitUs(higher.getValue()) >= wait) return 0;
        int before = samples.size();
        Map.Entry<Long, String> lower;
        while ((lower = samples.floorEntry(cutoff)) != null && waitUs(lower.getValue()) <= wait)
            samples.remove(lower.getKey());
        if (full && samples.size() == before) return 0;
        samples.put(cutoff, line);
        return samples.size() - before;
    }

    static int write(File dir, String id, File out) throws IOException {
        name(id);
        Map<String, Map<String, TreeMap<Long, String>>> builds = new LinkedHashMap<>();
        int count = 0;
        for (String file : new String[]{"pipeline-draws.tsv", "pipeline-draws.tsv.prev"}) {
            File journal = new File(dir, file);
            if (!journal.isFile()) continue;
            try (BufferedReader in = Files.newBufferedReader(journal.toPath(), StandardCharsets.US_ASCII)) {
                Map<String, TreeMap<Long, String>> rows = null;
                for (String line; (line = in.readLine()) != null;) {
                    if (line.startsWith("BNP")) {
                        rows = header(line, id) ? builds.computeIfAbsent(line, key -> new LinkedHashMap<>()) : null;
                    } else if (rows != null && line.length() <= 512 && DRAW.matcher(line).matches()) {
                        String[] cols = line.split("\t");
                        if (cols[1].equals("0000000000000000") || cols[2].equals("0000000000000000")) continue;
                        long build = Long.parseLong(cols[5]), wait = Long.parseLong(cols[6]);
                        if (Long.parseLong(cols[4]) > 0xffffffffL || build > 0xffffffffL || wait > 0xffffffffL) continue;
                        String key = cols[1] + cols[2] + cols[3];
                        if (count >= LIMIT && !rows.containsKey(key)) continue;
                        count += record(rows.computeIfAbsent(key, k -> new TreeMap<>()), line, build, wait, count >= LIMIT);
                    }
                }
            }
        }
        if (count == 0) return 0;
        try (BufferedWriter writer = Files.newBufferedWriter(out.toPath(), StandardCharsets.US_ASCII)) {
            writer.write("# Banana Native pipelines v1\n# draw: vertex pixel state first_frame build_us wait_us\n");
            for (Map.Entry<String, Map<String, TreeMap<Long, String>>> build : builds.entrySet()) {
                if (build.getValue().isEmpty()) continue;
                writer.write(build.getKey());
                writer.newLine();
                for (TreeMap<Long, String> samples : build.getValue().values()) for (String row : samples.values()) {
                    writer.write(row);
                    writer.newLine();
                }
            }
        }
        return count;
    }
}
