package eco.kernel.system.io.http;

import eco.kernel.system.io.http.HttpModel.Header;
import java.io.ByteArrayOutputStream;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.List;

/**
 * HPACK (RFC 7541) for the HTTP/2 server, written by hand because native uses nghttp2's (nghttp2_hd.c): the static
 * table and the Huffman code are generated from nghttp2 1.70.0's {@code static_table} and {@code huff_sym_table}
 * (build/_deps/nghttp2-src/lib/nghttp2_hd.c, nghttp2_hd_huffman_data.c).
 *
 * <p>Names and values are byte strings (ISO-8859-1 chars), as {@link H1Wire} describes.
 *
 * <p>The {@link Decoder} keeps the dynamic table within the size this server advertises (4096, the default; nghttp2
 * never changes it) and fails a malformed block with {@link HpackException}, which the session turns into a
 * COMPRESSION_ERROR. The {@link Encoder} writes every field as a literal without indexing (an indexed field for a
 * full static match), Huffman-coded when that is shorter; it never fills a dynamic table of its own, so a peer's
 * smaller SETTINGS_HEADER_TABLE_SIZE is acknowledged with a size update to 0 at the start of the next block.
 */
final class Hpack {
    private Hpack() {}

    /** A malformed header block. */
    static final class HpackException extends Exception {
        private static final long serialVersionUID = 1L;

        HpackException(String m) {
            super(m);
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
    static String huffmanDecode(byte[] b, int off, int len) throws HpackException {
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
                        throw new HpackException("EOS in a Huffman string");
                    }
                    sb.append((char) sym);
                    n = 0;
                    depth = 0;
                    allOnes = true;
                } else if (next == 0) {
                    throw new HpackException("bad Huffman code");
                } else {
                    n = next;
                }
            }
        }
        if (depth > 7 || !allOnes) {
            throw new HpackException("bad Huffman padding");
        }
        return sb.toString();
    }

    static int huffmanLength(String s) {
        long bits = 0;
        for (int i = 0; i < s.length(); i++) {
            bits += HUFF_LENS[s.charAt(i) & 0xFF];
        }
        return (int) ((bits + 7) / 8);
    }

    static void huffmanEncode(String s, ByteArrayOutputStream out) {
        long acc = 0;
        int nbits = 0;
        for (int i = 0; i < s.length(); i++) {
            int sym = s.charAt(i) & 0xFF;
            acc = (acc << HUFF_LENS[sym]) | (HUFF_CODES[sym] & 0xFFFFFFFFL);
            nbits += HUFF_LENS[sym];
            while (nbits >= 8) {
                out.write((int) (acc >>> (nbits - 8)) & 0xFF);
                nbits -= 8;
            }
            acc &= (1L << nbits) - 1;
        }
        if (nbits > 0) {
            out.write((int) ((acc << (8 - nbits)) | ((1 << (8 - nbits)) - 1)) & 0xFF);
        }
    }

    static void writeInt(ByteArrayOutputStream out, int prefixBits, int flags, long v) {
        int max = (1 << prefixBits) - 1;
        if (v < max) {
            out.write(flags | (int) v);
            return;
        }
        out.write(flags | max);
        v -= max;
        while (v >= 128) {
            out.write((int) (v % 128) + 128);
            v /= 128;
        }
        out.write((int) v);
    }

    static void writeString(ByteArrayOutputStream out, String s) {
        int h = huffmanLength(s);
        if (h < s.length()) {
            writeInt(out, 7, 0x80, h);
            huffmanEncode(s, out);
        } else {
            writeInt(out, 7, 0, s.length());
            for (int i = 0; i < s.length(); i++) {
                out.write(s.charAt(i) & 0xFF);
            }
        }
    }

    /** The header block decoder of one connection. */
    static final class Decoder {
        private final ArrayDeque<String[]> dyn = new ArrayDeque<>();
        private long size;
        private long maxSize = 4096;
        private final long settingsMax = 4096;
        private byte[] b;
        private int p;
        private int end;

        List<Header> decode(byte[] block, int off, int len) throws HpackException {
            b = block;
            p = off;
            end = off + len;
            List<Header> out = new ArrayList<>();
            boolean fieldSeen = false;
            while (p < end) {
                int x = b[p] & 0xFF;
                if ((x & 0x80) != 0) {
                    long idx = readInt(7);
                    String[] e = entry(idx);
                    out.add(new Header(e[0], e[1]));
                    fieldSeen = true;
                } else if ((x & 0xC0) == 0x40) {
                    long idx = readInt(6);
                    String name = idx == 0 ? readString() : entry(idx)[0];
                    String value = readString();
                    out.add(new Header(name, value));
                    add(name, value);
                    fieldSeen = true;
                } else if ((x & 0xE0) == 0x20) {
                    if (fieldSeen) {
                        throw new HpackException("table size update after a field");
                    }
                    long ns = readInt(5);
                    if (ns > settingsMax) {
                        throw new HpackException("table size update too large");
                    }
                    maxSize = ns;
                    evict();
                } else {
                    long idx = readInt(4);
                    String name = idx == 0 ? readString() : entry(idx)[0];
                    String value = readString();
                    out.add(new Header(name, value));
                    fieldSeen = true;
                }
            }
            return out;
        }

        private long readInt(int prefix) throws HpackException {
            int max = (1 << prefix) - 1;
            long v = b[p++] & max;
            if (v < max) {
                return v;
            }
            int shift = 0;
            while (true) {
                if (p >= end) {
                    throw new HpackException("truncated integer");
                }
                int x = b[p++] & 0xFF;
                v += (long) (x & 0x7F) << shift;
                if (v > Integer.MAX_VALUE) {
                    throw new HpackException("integer overflow");
                }
                if ((x & 0x80) == 0) {
                    return v;
                }
                shift += 7;
                if (shift > 28) {
                    throw new HpackException("integer overflow");
                }
            }
        }

        private String readString() throws HpackException {
            if (p >= end) {
                throw new HpackException("truncated string");
            }
            boolean huff = (b[p] & 0x80) != 0;
            long len = readInt(7);
            if (len > end - p) {
                throw new HpackException("truncated string");
            }
            int l = (int) len;
            String s = huff ? huffmanDecode(b, p, l) : H1Wire.text(b, p, l);
            p += l;
            return s;
        }

        private String[] entry(long idx) throws HpackException {
            if (idx == 0) {
                throw new HpackException("index 0");
            }
            if (idx <= STATIC.length) {
                return STATIC[(int) idx - 1];
            }
            long d = idx - STATIC.length - 1;
            if (d >= dyn.size()) {
                throw new HpackException("index out of range");
            }
            Iterator<String[]> it = dyn.iterator();
            String[] e = null;
            for (long k = 0; k <= d; k++) {
                e = it.next();
            }
            return e;
        }

        private void add(String name, String value) {
            long sz = name.length() + value.length() + 32;
            if (sz > maxSize) {
                dyn.clear();
                size = 0;
                return;
            }
            dyn.addFirst(new String[] {name, value});
            size += sz;
            evict();
        }

        private void evict() {
            while (size > maxSize && !dyn.isEmpty()) {
                String[] e = dyn.removeLast();
                size -= e[0].length() + e[1].length() + 32;
            }
        }
    }

    /** The header block encoder of one connection. */
    static final class Encoder {
        private boolean sizeUpdate;

        /** The peer changed SETTINGS_HEADER_TABLE_SIZE: the next block starts with a size update to 0. */
        void tableSizeChanged() {
            sizeUpdate = true;
        }

        byte[] encode(List<Header> fields) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            if (sizeUpdate) {
                sizeUpdate = false;
                writeInt(out, 5, 0x20, 0);
            }
            for (Header h : fields) {
                int nameIdx = 0;
                int fullIdx = 0;
                for (int i = 0; i < STATIC.length; i++) {
                    if (STATIC[i][0].equals(h.name())) {
                        if (nameIdx == 0) {
                            nameIdx = i + 1;
                        }
                        if (STATIC[i][1].equals(h.value())) {
                            fullIdx = i + 1;
                            break;
                        }
                    }
                }
                if (fullIdx != 0) {
                    writeInt(out, 7, 0x80, fullIdx);
                    continue;
                }
                writeInt(out, 4, 0, nameIdx);
                if (nameIdx == 0) {
                    writeString(out, h.name());
                }
                writeString(out, h.value());
            }
            return out.toByteArray();
        }
    }
}
