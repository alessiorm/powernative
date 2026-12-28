package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** Only the current invocation's complete progress lines count. The packer appends to build.log. */
final class ModProgress {
    private static final Pattern COUNT = Pattern.compile("(?m)^progress (\\d+) (\\d+) (translate|library|check|done)\\r?\\n");
    private final File log;
    private long offset;
    private int percent = -1;

    // Count compressed bytes from both archives together. ZIP read-ahead can consume
    // the last bytes while an entry is still being restored.
    static int unpackPercent(long total, long remaining) {
        return total <= 0 ? -1 : (int) Math.min(99, 100 * (total - remaining) / total);
    }

    ModProgress(File log) {
        this.log = log;
        offset = log.length();
    }

    /** -1 while checking files, before the translator has announced its shader count. */
    int read() throws IOException {
        long end = log.length();
        if (end <= offset) return percent;
        // Bound each poll even when a tool emits a long diagnostic. Leave a partial last line for the next poll.
        long start = Math.max(offset, end - 16384);
        byte[] bytes = new byte[(int) (end - start)];
        try (RandomAccessFile f = new RandomAccessFile(log, "r")) {
            f.seek(start);
            f.readFully(bytes);
        }
        String text = new String(bytes, StandardCharsets.ISO_8859_1);
        offset = start + text.lastIndexOf('\n') + 1;
        Matcher m = COUNT.matcher(text);
        while (m.find()) {
            try {
                int done = Integer.parseInt(m.group(1)), total = Integer.parseInt(m.group(2));
                // Linking and checking can still take time after the last translation.
                if (total > 0 && done <= total) percent = (int) Math.min(99, 100L * done / total);
            } catch (NumberFormatException ignored) { /* malformed log line */ }
        }
        return percent;
    }
}
