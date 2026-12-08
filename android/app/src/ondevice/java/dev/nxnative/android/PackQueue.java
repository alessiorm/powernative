package dev.nxnative.android;

import android.content.Context;
import android.util.AtomicFile;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.NoSuchFileException;
import java.util.UUID;
import java.util.ArrayList;
import java.util.List;

import org.json.JSONArray;
import org.json.JSONException;

/** FIFO of explicit Prepare requests. The service is its only writer, including across sticky restarts. */
final class PackQueue {
    private static AtomicFile storage(Context c) {
        return new AtomicFile(new File(c.getNoBackupFilesDir(), "prepare-queue.json"));
    }

    static List<String> read(Context c) throws IOException {
        List<String> paths = new ArrayList<>();
        byte[] bytes;
        try {
            bytes = Files.readAllBytes(storage(c).getBaseFile().toPath());
        } catch (NoSuchFileException e) {
            return paths;
        }
        try {
            JSONArray a = new JSONArray(new String(bytes, StandardCharsets.UTF_8));
            for (int i = 0; i < a.length(); ++i) paths.add(a.getString(i));
        } catch (JSONException e) {
            throw new IOException("invalid Prepare queue", e);
        }
        return paths;
    }

    static void save(Context c, List<String> paths) throws IOException {
        AtomicFile f = storage(c);
        FileOutputStream out = f.startWrite();
        try {
            out.write(new JSONArray(paths).toString().getBytes(StandardCharsets.UTF_8));
        } catch (IOException e) {
            f.failWrite(out);
            throw e;
        }
        f.finishWrite(out);
    }

    static File completions(Context c) { return new File(c.getNoBackupFilesDir(), "prepare-completed"); }

    static void recordCompletion(Context c, File job) throws IOException {
        File dir = completions(c);
        Files.createDirectories(dir.toPath());
        File tmp = File.createTempFile("prepare-", ".tmp", dir);
        try {
            Files.write(tmp.toPath(), job.getAbsolutePath().getBytes(StandardCharsets.UTF_8));
            Files.move(tmp.toPath(), new File(dir, UUID.randomUUID() + ".job").toPath(),
                    java.nio.file.StandardCopyOption.ATOMIC_MOVE);
        } finally {
            Files.deleteIfExists(tmp.toPath());
        }
    }

    static boolean contains(Context c, File job) throws IOException {
        return read(c).contains(job.getAbsolutePath());
    }
}
