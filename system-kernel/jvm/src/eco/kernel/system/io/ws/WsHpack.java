package eco.kernel.system.io.ws;

import java.io.ByteArrayOutputStream;
import java.util.ArrayList;
import java.util.List;

/**
 * The HPACK (RFC 7541) the RFC 8441 client needs ({@link Http2Client}; natively nghttp2's): a decoder with the
 * dynamic table and Huffman strings for the server's HEADERS, and an encoder of literal fields without indexing.
 * The static table and Huffman code are RFC 7541's (Appendices A, B). Strings are one char per byte.
 */
final class WsHpack {
    private WsHpack() {}

    static final class Failure extends Exception {
        private static final long serialVersionUID = 1L;

        Failure(String m) {
            super(m, null, false, false);
        }
    }

    static final String[][] STATIC = {
        {":authority", ""},
        {":method", "GET"},
        {":method", "POST"},
        {":path", "/"},
        {":path", "/index.html"},
        {":scheme", "http"},
        {":scheme", "https"},
        {":status", "200"},
        {":status", "204"},
        {":status", "206"},
        {":status", "304"},
        {":status", "400"},
        {":status", "404"},
        {":status", "500"},
        {"accept-charset", ""},
        {"accept-encoding", "gzip, deflate"},
        {"accept-language", ""},
        {"accept-ranges", ""},
        {"accept", ""},
        {"access-control-allow-origin", ""},
        {"age", ""},
        {"allow", ""},
        {"authorization", ""},
        {"cache-control", ""},
        {"content-disposition", ""},
        {"content-encoding", ""},
        {"content-language", ""},
        {"content-length", ""},
        {"content-location", ""},
        {"content-range", ""},
        {"content-type", ""},
        {"cookie", ""},
        {"date", ""},
        {"etag", ""},
        {"expect", ""},
        {"expires", ""},
        {"from", ""},
        {"host", ""},
        {"if-match", ""},
        {"if-modified-since", ""},
        {"if-none-match", ""},
        {"if-range", ""},
        {"if-unmodified-since", ""},
        {"last-modified", ""},
        {"link", ""},
        {"location", ""},
        {"max-forwards", ""},
        {"proxy-authenticate", ""},
        {"proxy-authorization", ""},
        {"range", ""},
        {"referer", ""},
        {"refresh", ""},
        {"retry-after", ""},
        {"server", ""},
        {"set-cookie", ""},
        {"strict-transport-security", ""},
        {"transfer-encoding", ""},
        {"user-agent", ""},
        {"vary", ""},
        {"via", ""},
        {"www-authenticate", ""}};
    private static final int[] HUFF_CODES = {0x1ff8,0x7fffd8,0xfffffe2,0xfffffe3,0xfffffe4,0xfffffe5,0xfffffe6,0xfffffe7,0xfffffe8,0xffffea,0x3ffffffc,0xfffffe9,0xfffffea,0x3ffffffd,0xfffffeb,0xfffffec,0xfffffed,0xfffffee,0xfffffef,0xffffff0,0xffffff1,0xffffff2,0x3ffffffe,0xffffff3,0xffffff4,0xffffff5,0xffffff6,0xffffff7,0xffffff8,0xffffff9,0xffffffa,0xffffffb,0x14,0x3f8,0x3f9,0xffa,0x1ff9,0x15,0xf8,0x7fa,0x3fa,0x3fb,0xf9,0x7fb,0xfa,0x16,0x17,0x18,0x0,0x1,0x2,0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f,0x5c,0xfb,0x7ffc,0x20,0xffb,0x3fc,0x1ffa,0x21,0x5d,0x5e,0x5f,0x60,0x61,0x62,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x6b,0x6c,0x6d,0x6e,0x6f,0x70,0x71,0x72,0xfc,0x73,0xfd,0x1ffb,0x7fff0,0x1ffc,0x3ffc,0x22,0x7ffd,0x3,0x23,0x4,0x24,0x5,0x25,0x26,0x27,0x6,0x74,0x75,0x28,0x29,0x2a,0x7,0x2b,0x76,0x2c,0x8,0x9,0x2d,0x77,0x78,0x79,0x7a,0x7b,0x7ffe,0x7fc,0x3ffd,0x1ffd,0xffffffc,0xfffe6,0x3fffd2,0xfffe7,0xfffe8,0x3fffd3,0x3fffd4,0x3fffd5,0x7fffd9,0x3fffd6,0x7fffda,0x7fffdb,0x7fffdc,0x7fffdd,0x7fffde,0xffffeb,0x7fffdf,0xffffec,0xffffed,0x3fffd7,0x7fffe0,0xffffee,0x7fffe1,0x7fffe2,0x7fffe3,0x7fffe4,0x1fffdc,0x3fffd8,0x7fffe5,0x3fffd9,0x7fffe6,0x7fffe7,0xffffef,0x3fffda,0x1fffdd,0xfffe9,0x3fffdb,0x3fffdc,0x7fffe8,0x7fffe9,0x1fffde,0x7fffea,0x3fffdd,0x3fffde,0xfffff0,0x1fffdf,0x3fffdf,0x7fffeb,0x7fffec,0x1fffe0,0x1fffe1,0x3fffe0,0x1fffe2,0x7fffed,0x3fffe1,0x7fffee,0x7fffef,0xfffea,0x3fffe2,0x3fffe3,0x3fffe4,0x7ffff0,0x3fffe5,0x3fffe6,0x7ffff1,0x3ffffe0,0x3ffffe1,0xfffeb,0x7fff1,0x3fffe7,0x7ffff2,0x3fffe8,0x1ffffec,0x3ffffe2,0x3ffffe3,0x3ffffe4,0x7ffffde,0x7ffffdf,0x3ffffe5,0xfffff1,0x1ffffed,0x7fff2,0x1fffe3,0x3ffffe6,0x7ffffe0,0x7ffffe1,0x3ffffe7,0x7ffffe2,0xfffff2,0x1fffe4,0x1fffe5,0x3ffffe8,0x3ffffe9,0xffffffd,0x7ffffe3,0x7ffffe4,0x7ffffe5,0xfffec,0xfffff3,0xfffed,0x1fffe6,0x3fffe9,0x1fffe7,0x1fffe8,0x7ffff3,0x3fffea,0x3fffeb,0x1ffffee,0x1ffffef,0xfffff4,0xfffff5,0x3ffffea,0x7ffff4,0x3ffffeb,0x7ffffe6,0x3ffffec,0x3ffffed,0x7ffffe7,0x7ffffe8,0x7ffffe9,0x7ffffea,0x7ffffeb,0xffffffe,0x7ffffec,0x7ffffed,0x7ffffee,0x7ffffef,0x7fffff0,0x3ffffee,0x3fffffff};
    private static final byte[] HUFF_LENS = {13,23,28,28,28,28,28,28,28,24,30,28,28,30,28,28,28,28,28,28,28,28,30,28,28,28,28,28,28,28,28,28,6,10,10,12,13,6,8,11,10,10,8,11,8,6,6,6,5,5,5,6,6,6,6,6,6,6,7,8,15,6,12,10,13,6,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,8,7,8,13,19,13,14,6,15,5,6,5,6,5,6,6,6,5,7,7,6,6,6,5,6,7,6,5,5,6,7,7,7,7,7,15,11,14,13,28,20,22,20,20,22,22,22,23,22,23,23,23,23,23,24,23,24,24,22,23,24,23,23,23,23,21,22,23,22,23,23,24,22,21,20,22,22,23,23,21,23,22,22,24,21,22,23,23,21,21,22,21,23,22,23,23,20,22,22,22,23,22,22,23,26,26,20,19,22,23,22,25,26,26,26,27,27,26,24,25,19,21,26,27,27,26,27,24,21,21,26,26,28,27,27,27,20,24,20,21,22,21,21,23,22,22,25,25,24,24,26,23,26,27,26,26,27,27,27,27,27,28,27,27,27,27,27,26,30};

    /** The Huffman decoding tree: node i has children at TREE[2i], TREE[2i+1]; a leaf is -(sym+1). */
    private static final int[] TREE;

    static {
        int[] t = new int[2 * 600];
        int nodes = 1;
        for (int sym = 0; sym < 257; sym++) {
            int code = HUFF_CODES[sym];
            int len = HUFF_LENS[sym];
            int n = 0;
            for (int b = len - 1; b >= 0; b--) {
                int bit = (code >>> b) & 1;
                int slot = 2 * n + bit;
                if (b == 0) {
                    t[slot] = -(sym + 1);
                } else {
                    if (t[slot] == 0) {
                        t[slot] = nodes++;
                    }
                    n = t[slot];
                }
            }
        }
        TREE = t;
    }

    /** Huffman-decodes {@code b[off, off+len)} into a byte string. */
    static String huffmanDecode(byte[] b, int off, int len) throws Failure {
        StringBuilder sb = new StringBuilder(len * 2);
        int n = 0;
        int depth = 0;
        boolean allOnes = true;
        for (int i = off; i < off + len; i++) {
            int x = b[i] & 0xFF;
            for (int k = 7; k >= 0; k--) {
                int bit = (x >>> k) & 1;
                int next = TREE[2 * n + bit];
                depth++;
                allOnes &= bit == 1;
                if (next < 0) {
                    int sym = -next - 1;
                    if (sym == 256) {
                        throw new Failure("EOS in a Huffman string");
                    }
                    sb.append((char) sym);
                    n = 0;
                    depth = 0;
                    allOnes = true;
                } else if (next == 0) {
                    throw new Failure("bad Huffman code");
                } else {
                    n = next;
                }
            }
        }
        if (depth > 7 || !allOnes) {
            throw new Failure("bad Huffman padding");
        }
        return sb.toString();
    }


    /** The decoder of one connection's received header blocks. */
    static final class Decoder {
        private final List<String[]> dyn = new ArrayList<>();
        private long size;
        private long max = 4096;

        private static long readInt(byte[] b, int[] at, int prefix) throws Failure {
            int mask = (1 << prefix) - 1;
            if (at[0] >= b.length) {
                throw new Failure("truncated integer");
            }
            long v = b[at[0]++] & mask;
            if (v < mask) {
                return v;
            }
            int shift = 0;
            while (true) {
                if (at[0] >= b.length || shift > 28) {
                    throw new Failure("bad integer");
                }
                int x = b[at[0]++] & 0xFF;
                v += (long) (x & 0x7F) << shift;
                shift += 7;
                if ((x & 0x80) == 0) {
                    return v;
                }
            }
        }

        private static String readString(byte[] b, int[] at) throws Failure {
            if (at[0] >= b.length) {
                throw new Failure("truncated string");
            }
            boolean huff = (b[at[0]] & 0x80) != 0;
            long len = readInt(b, at, 7);
            if (len > b.length - at[0]) {
                throw new Failure("truncated string");
            }
            int off = at[0];
            at[0] += (int) len;
            if (huff) {
                return huffmanDecode(b, off, (int) len);
            }
            return new String(b, off, (int) len, java.nio.charset.StandardCharsets.ISO_8859_1);
        }

        private String[] entry(long idx) throws Failure {
            if (idx <= 0) {
                throw new Failure("index 0");
            }
            if (idx <= STATIC.length) {
                return STATIC[(int) idx - 1];
            }
            long d = idx - STATIC.length - 1;
            if (d >= dyn.size()) {
                throw new Failure("index out of range");
            }
            return dyn.get((int) d);
        }

        private void add(String n, String v) {
            long sz = n.length() + v.length() + 32;
            dyn.add(0, new String[] {n, v});
            size += sz;
            evict();
        }

        private void evict() {
            while (size > max && !dyn.isEmpty()) {
                String[] e = dyn.remove(dyn.size() - 1);
                size -= e[0].length() + e[1].length() + 32;
            }
        }

        /** Decodes one header block into {name, value} pairs. */
        List<String[]> decode(byte[] b) throws Failure {
            List<String[]> out = new ArrayList<>();
            int[] at = {0};
            while (at[0] < b.length) {
                int x = b[at[0]] & 0xFF;
                if ((x & 0x80) != 0) {
                    String[] e = entry(readInt(b, at, 7));
                    out.add(new String[] {e[0], e[1]});
                } else if ((x & 0xC0) == 0x40) {
                    long idx = readInt(b, at, 6);
                    String n = idx == 0 ? readString(b, at) : entry(idx)[0];
                    String v = readString(b, at);
                    add(n, v);
                    out.add(new String[] {n, v});
                } else if ((x & 0xE0) == 0x20) {
                    max = readInt(b, at, 5);
                    if (max > 4096) {
                        throw new Failure("table size too large");
                    }
                    evict();
                } else {
                    long idx = readInt(b, at, 4);
                    String n = idx == 0 ? readString(b, at) : entry(idx)[0];
                    String v = readString(b, at);
                    out.add(new String[] {n, v});
                }
            }
            return out;
        }
    }

    private static void writeInt(ByteArrayOutputStream out, int prefix, int flags, long v) {
        int mask = (1 << prefix) - 1;
        if (v < mask) {
            out.write(flags | (int) v);
            return;
        }
        out.write(flags | mask);
        v -= mask;
        while (v >= 128) {
            out.write((int) (v & 0x7F) | 0x80);
            v >>>= 7;
        }
        out.write((int) v);
    }

    /** Encodes {name, value} pairs as literal fields without indexing, raw strings. */
    static byte[] encode(List<String[]> fields) {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        for (String[] f : fields) {
            out.write(0x00);
            byte[] n = f[0].getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
            byte[] v = f[1].getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
            writeInt(out, 7, 0, n.length);
            out.write(n, 0, n.length);
            writeInt(out, 7, 0, v.length);
            out.write(v, 0, v.length);
        }
        return out.toByteArray();
    }
}
