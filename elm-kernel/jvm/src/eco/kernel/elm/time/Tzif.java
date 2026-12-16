package eco.kernel.elm.time;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;

/**
 * A TZif time-zone file (RFC 8536), read as glibc's {@code __tzfile_read} reads it, and the UTC offset
 * glibc's {@code __tzfile_compute} gives at an instant: the type of the last transition at or before
 * it; before the first transition (or with none) the first non-DST type, else type 0; at or after the
 * last transition the footer's POSIX rule when there is one ({@link PosixTz}), else the last
 * transition's type. Version 2+ files are read from their 64-bit block; leap seconds do not change
 * {@code tm_gmtoff} and are skipped.
 */
final class Tzif {
    private final long[] transitions;
    private final int[] typeIdx;
    private final long[] typeOffset;
    private final boolean[] typeIsDst;
    private final String footer;

    private Tzif(long[] transitions, int[] typeIdx, long[] typeOffset, boolean[] typeIsDst, String footer) {
        this.transitions = transitions;
        this.typeIdx = typeIdx;
        this.typeOffset = typeOffset;
        this.typeIsDst = typeIsDst;
        this.footer = footer;
    }

    /** Reads {@code path}, or returns null when it is missing, unreadable or not a valid TZif file. */
    static Tzif read(Path path) {
        if (path == null) {
            return null;
        }
        byte[] bytes;
        try {
            bytes = Files.readAllBytes(path);
        } catch (IOException | SecurityException | OutOfMemoryError e) {
            return null;
        }
        try {
            return parse(ByteBuffer.wrap(bytes));
        } catch (RuntimeException e) {
            return null; // truncated or malformed: glibc's read fails
        }
    }

    private static Tzif parse(ByteBuffer b) {
        int[] h = header(b);
        if (h == null) {
            return null;
        }
        int version = h[6];
        if (version >= '2') {
            // Skip the 32-bit block and read the 64-bit one.
            int skip = h[3] * 4 + h[3] + h[4] * 6 + h[5] + h[2] * 8 + h[1] + h[0];
            b.position(b.position() + skip);
            h = header(b);
            if (h == null) {
                return null;
            }
            return body(b, h, 8, true);
        }
        return body(b, h, 4, false);
    }

    /** The header: {isutcnt, isstdcnt, leapcnt, timecnt, typecnt, charcnt, version}, or null without the magic. */
    private static int[] header(ByteBuffer b) {
        if (b.remaining() < 44 || b.get() != 'T' || b.get() != 'Z' || b.get() != 'i' || b.get() != 'f') {
            return null;
        }
        int version = b.get() & 0xFF;
        b.position(b.position() + 15);
        int[] h = new int[7];
        for (int i = 0; i < 6; i++) {
            h[i] = b.getInt();
            if (h[i] < 0) {
                return null;
            }
        }
        h[6] = version;
        if (h[4] == 0) {
            return null; // typecnt must be at least 1
        }
        return h;
    }

    private static Tzif body(ByteBuffer b, int[] h, int timeWidth, boolean footer) {
        int timecnt = h[3];
        int typecnt = h[4];
        long[] trans = new long[timecnt];
        for (int i = 0; i < timecnt; i++) {
            trans[i] = timeWidth == 8 ? b.getLong() : b.getInt();
        }
        int[] idx = new int[timecnt];
        for (int i = 0; i < timecnt; i++) {
            idx[i] = b.get() & 0xFF;
            if (idx[i] >= typecnt) {
                return null;
            }
        }
        long[] off = new long[typecnt];
        boolean[] dst = new boolean[typecnt];
        for (int i = 0; i < typecnt; i++) {
            off[i] = b.getInt();
            dst[i] = b.get() != 0;
            b.get(); // abbreviation index
        }
        b.position(b.position() + h[5] + h[2] * (timeWidth + 4) + h[1] + h[0]);
        String spec = null;
        if (footer && b.remaining() > 0 && b.get() == '\n') {
            int start = b.position();
            int end = start;
            while (end < b.limit() && b.get(end) != '\n') {
                end++;
            }
            if (end > start) {
                byte[] s = new byte[end - start];
                b.get(start, s);
                spec = new String(s, StandardCharsets.ISO_8859_1);
            }
        }
        return new Tzif(trans, idx, off, dst, spec);
    }

    /** {@code tm_gmtoff} at {@code t} (seconds since the epoch). */
    long gmtoff(long t) {
        int n = transitions.length;
        if (n == 0 || t < transitions[0]) {
            int i = 0;
            while (i < typeOffset.length && typeIsDst[i]) {
                i++;
            }
            if (i == typeOffset.length) {
                i = 0;
            }
            return typeOffset[i];
        }
        if (t >= transitions[n - 1]) {
            if (footer != null) {
                return PosixTz.parse(footer).gmtoff(t);
            }
            return typeOffset[typeIdx[n - 1]];
        }
        int lo = 0;
        int hi = n - 1; // transitions[lo] <= t < transitions[hi]
        while (hi - lo > 1) {
            int mid = (lo + hi) >>> 1;
            if (transitions[mid] <= t) {
                lo = mid;
            } else {
                hi = mid;
            }
        }
        return typeOffset[typeIdx[lo]];
    }
}
