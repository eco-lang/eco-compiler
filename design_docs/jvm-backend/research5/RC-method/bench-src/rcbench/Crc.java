package rcbench;

import java.util.zip.CRC32C;

/**
 * String hash (value-hash.md definition v4): raw = CRC32C register (reflected 0x82F63B78) over the
 * String's UTF-16 units, each as two little-endian bytes, from 0xFFFFFFFF, no final inversion;
 * stringHash = nonZero(fmix32(raw ^ n)). Variants measured by Bench.
 */
public final class Crc {
    private Crc() {}

    static final int[] T = new int[256];
    /** Slicing-by-2 over one UTF-16 unit (two bytes): T16[i] for the low byte step then high. */
    static {
        for (int i = 0; i < 256; i++) {
            int c = i;
            for (int k = 0; k < 8; k++) {
                c = (c & 1) != 0 ? (c >>> 1) ^ 0x82F63B78 : c >>> 1;
            }
            T[i] = c;
        }
    }

    static int fmix32(int h) {
        h ^= h >>> 16;
        h *= 0x85ebca6b;
        h ^= h >>> 13;
        h *= 0xc2b2ae35;
        h ^= h >>> 16;
        return h;
    }

    static int nonZero(int h) { return h == 0 ? 1 : h; }

    /** Table-driven raw state over a java.lang.String's units; no allocation. */
    public static int rawTable(String s) {
        int c = 0xFFFFFFFF;
        for (int i = 0, n = s.length(); i < n; i++) {
            char u = s.charAt(i);
            c = T[(c ^ u) & 0xFF] ^ (c >>> 8);
            c = T[(c ^ (u >>> 8)) & 0xFF] ^ (c >>> 8);
        }
        return c;
    }

    /** The same over a Latin-1 byte[] (a future byte-array String): each byte b is the unit (b, 0). */
    public static int rawTableLatin1(byte[] b, int off, int len) {
        int c = 0xFFFFFFFF;
        for (int i = off, e = off + len; i < e; i++) {
            c = T[(c ^ b[i]) & 0xFF] ^ (c >>> 8);
            c = T[c & 0xFF] ^ (c >>> 8);
        }
        return c;
    }

    /** As ValueHash.stringRaw today: a new CRC32C and a new widened byte[] per call (intrinsic crc32). */
    public static int rawIntrinsicAlloc(String s) {
        CRC32C crc = new CRC32C();
        int n = s.length();
        byte[] buf = new byte[Math.min(2 * n, 8192)];
        int i = 0;
        while (i < n) {
            int k = 0;
            while (i < n && k < buf.length) {
                char ch = s.charAt(i++);
                buf[k++] = (byte) ch;
                buf[k++] = (byte) (ch >>> 8);
            }
            crc.update(buf, 0, k);
        }
        return ~(int) crc.getValue();
    }

    /** Table for short Strings, the CRC32C intrinsic over a widened buffer for long ones. */
    public static int raw(String s) {
        return s.length() <= 64 ? rawTable(s) : rawIntrinsicAlloc(s);
    }

    public static int stringHash(String s) {
        return nonZero(fmix32(raw(s) ^ s.length()));
    }
}
