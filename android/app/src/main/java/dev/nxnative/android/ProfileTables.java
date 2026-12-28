package dev.nxnative.android;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

/** Restore exact TSV bytes before the packer checks profile hashes. See tools/compact_profiles.py. */
final class ProfileTables {
    private static final byte[] HEX = "0123456789abcdef".getBytes(StandardCharsets.US_ASCII);

    private static void key(DataInputStream in, OutputStream out) throws IOException {
        for (int i = 0; i < 8; i++) {
            int b = in.readUnsignedByte();
            out.write(HEX[b >> 4]);
            out.write(HEX[b & 15]);
        }
    }

    private static int length(DataInputStream in) throws IOException {
        int n = in.readInt();
        if (n < 0 || n > 1 << 20) throw new IOException("Invalid profile field length");
        return n;
    }

    // One ZIP entry per call. Leave the caller's archive and destination open.
    static void restore(InputStream input, OutputStream output) throws IOException {
        DataInputStream in = new DataInputStream(new BufferedInputStream(input, 65536));
        OutputStream out = new BufferedOutputStream(output, 65536);
        if (in.readInt() != 0x424e5431) throw new IOException("Invalid profile table header");
        byte[] source = new byte[256], pkg = null, stage = null;
        int previous = 0, index = 0;
        for (;;) {
            switch (in.readUnsignedByte()) {
                case 0:
                    byte[] line = new byte[length(in)];
                    in.readFully(line);
                    out.write(line);
                    break;
                case 1:
                    key(in, out);
                    out.write('\t');
                    key(in, out);
                    out.write('\n');
                    break;
                case 2:
                    index = in.readInt();
                    pkg = new byte[length(in)];
                    stage = new byte[length(in)];
                    in.readFully(pkg);
                    in.readFully(stage);
                    break;
                case 3:
                    if (pkg == null) throw new IOException("Missing profile package");
                    out.write(pkg);
                    out.write('\t');
                    out.write(Integer.toString(index++).getBytes(StandardCharsets.US_ASCII));
                    out.write('\t');
                    out.write(stage);
                    out.write('\t');
                    key(in, out);
                    out.write('\t');
                    int prefix = in.readUnsignedByte(), rest = length(in);
                    if (prefix > previous) throw new IOException("Invalid profile prefix");
                    previous = prefix + rest;
                    if (previous > source.length) source = Arrays.copyOf(source, previous);
                    in.readFully(source, prefix, rest);
                    out.write(source, 0, previous);
                    out.write('\n');
                    break;
                case 255:
                    if (in.read() != -1) throw new IOException("Trailing profile data");
                    out.flush();
                    return;
                default:
                    throw new IOException("Unknown profile record");
            }
        }
    }
}
