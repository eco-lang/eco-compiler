package eco.kernel.system.io.stream;

import eco.runtime.EStr;
import eco.runtime.EStrBuilder;
import eco.runtime.EStrs;
import eco.runtime.Empty;
import eco.runtime.Rt;
import java.io.ByteArrayOutputStream;
import java.util.List;
import java.util.zip.CRC32;
import java.util.zip.DataFormatException;
import java.util.zip.Deflater;
import java.util.zip.Inflater;

/**
 * The state of a Codec-kind stream pair and its engines (port of system-kernel/src/eco-system/Stream/
 * StreamCodec.cpp; contract StreamCodec.hpp). Plain data, eco thread only.
 *
 * <ul>
 *   <li>zlib in three formats: gzip (algorithm 0), zlib/deflate (1), raw deflate (2, and any other value).
 *       Output chunks are at most 64 KiB. Decompression fails on corrupt input with zlib's own message, on any
 *       data after the end of the compressed stream, and on a flush before that end. The JDK's
 *       {@link Deflater}/{@link Inflater} run the same zlib; gzip framing, which they do not offer
 *       incrementally, is done here as zlib does it for {@code windowBits} 31 (inflate.c HEAD..LENGTH states,
 *       deflate.c's gzip header with no {@code gz_header}), with zlib's messages.</li>
 *   <li>The text encoder: UTF-16 units to UTF-8, carrying a final high surrogate, lone surrogates as U+FFFD.</li>
 *   <li>The text decoder: WHATWG-lenient UTF-8, a sequence cut by a chunk boundary completed from the next
 *       chunk, a leading BOM dropped.</li>
 * </ul>
 * Outputs are {@code byte[]} chunks, except the text decoder's, which are Elm Strings ({@code EStr}, built
 * from the bytes without a Java String; an all-ASCII chunk keeps the chunk's array). The encoder reads its
 * Elm String input leaf by leaf, without converting it. No engine produces an empty output.
 */
final class Codec {
    static final int GZIP = 0;
    static final int DEFLATE = 1;
    static final int DEFLATE_RAW = 2;

    private static final int OUT_CHUNK = 64 * 1024;
    private static final String FAILED = "The compression stream has failed.";

    private enum Kind { DEFLATE, INFLATE, TEXT_ENCODE, TEXT_DECODE }

    private final Kind kind;
    private final int algorithm;

    // zlib
    private Deflater deflater;
    private Inflater inflater;
    private boolean zEnded;
    private boolean zFailed;
    private final CRC32 crc = new CRC32();
    private long total;              // uncompressed bytes (gzip ISIZE)
    private boolean gzHeaderDone;    // deflate: header written; inflate: header parsed
    private ByteArrayOutputStream gzHead = new ByteArrayOutputStream();  // inflate: header bytes so far
    private byte[] gzTrailer;        // inflate: trailer bytes so far
    private int gzTrailerLen;
    private boolean gzBody;          // inflate: in the deflate data

    // text encode
    private char pendingHigh;

    // text decode
    private int cp;
    private int seen;
    private int needed;
    private int lower = 0x80;
    private int upper = 0xBF;
    private boolean bomChecked;

    private Codec(Kind kind, int algorithm) {
        this.kind = kind;
        this.algorithm = algorithm == GZIP || algorithm == DEFLATE ? algorithm : DEFLATE_RAW;
    }

    /** {@code newZlibCodec}. */
    static Codec zlib(boolean compress, int algorithm) {
        Codec c = new Codec(compress ? Kind.DEFLATE : Kind.INFLATE, algorithm);
        boolean nowrap = c.algorithm != DEFLATE;
        if (compress) {
            c.deflater = new Deflater(Deflater.DEFAULT_COMPRESSION, nowrap);
        } else {
            c.inflater = new Inflater(nowrap);
        }
        return c;
    }

    static Codec textEncoder() {
        return new Codec(Kind.TEXT_ENCODE, 0);
    }

    static Codec textDecoder() {
        return new Codec(Kind.TEXT_DECODE, 0);
    }

    /** {@code codecTakesString}. */
    boolean takesString() {
        return kind == Kind.TEXT_ENCODE;
    }

    /** {@code codecMakesString}. */
    boolean makesString() {
        return kind == Kind.TEXT_DECODE;
    }

    /** Releases the zlib stream (the {@code CodecState} destructor). */
    void end() {
        if (deflater != null) {
            deflater.end();
        }
        if (inflater != null) {
            inflater.end();
        }
    }

    /**
     * {@code codecTransform}: feeds one chunk ({@code bytes}, or {@code units} for the encoder) and appends the
     * outputs to {@code out}. Returns null on success or the failure reason.
     */
    String transform(byte[] bytes, Object units, List<Object> out) {
        switch (kind) {
            case DEFLATE, INFLATE -> {
                if (zFailed) {
                    return FAILED;
                }
                if (bytes.length == 0) {
                    return null;
                }
                String err = kind == Kind.DEFLATE ? deflateRun(bytes, false, out) : inflateRun(bytes, out);
                if (err != null) {
                    zFailed = true;
                }
                return err;
            }
            case TEXT_ENCODE -> {
                ByteArrayOutputStream s = new ByteArrayOutputStream();
                encodeUnits(units, s);
                if (s.size() > 0) {
                    out.add(s.toByteArray());
                }
                return null;
            }
            default -> {
                Object s = decodeChunk(bytes);
                if (s != Empty.INSTANCE) {
                    out.add(s);
                }
                return null;
            }
        }
    }

    /** {@code codecFlush}: the final step. Returns null on success or the failure reason. */
    String flush(List<Object> out) {
        switch (kind) {
            case DEFLATE -> {
                if (zFailed) {
                    return FAILED;
                }
                String err = deflateRun(new byte[0], true, out);
                if (err != null) {
                    zFailed = true;
                }
                return err;
            }
            case INFLATE -> {
                if (zFailed) {
                    return FAILED;
                }
                if (!zEnded) {
                    zFailed = true;
                    return "Unexpected end of compressed data.";
                }
                return null;
            }
            case TEXT_ENCODE -> {
                if (pendingHigh != 0) {
                    pendingHigh = 0;
                    ByteArrayOutputStream s = new ByteArrayOutputStream();
                    appendUtf8(s, 0xFFFD);
                    out.add(s.toByteArray());
                }
                return null;
            }
            default -> {
                if (needed != 0) {
                    cp = 0;
                    needed = 0;
                    seen = 0;
                    lower = 0x80;
                    upper = 0xBF;
                    EStrBuilder s = new EStrBuilder();
                    emitDecoded(0xFFFD, s);
                    if (!s.isEmpty()) {
                        out.add(s.build());
                    }
                }
                return null;
            }
        }
    }

    // --- zlib: compression -------------------------------------------------------------------------------

    /** The gzip header zlib writes with no {@code gz_header}: magic, CM 8, no flags, mtime 0, XFL 0, OS 3. */
    private static final byte[] GZIP_HEADER = {0x1f, (byte) 0x8b, 8, 0, 0, 0, 0, 0, 0, 3};

    /**
     * {@code deflateRun}: compresses {@code in}, finishing the stream when {@code finish} is set. Like zlib's
     * deflate, the first call writes the format's header (the JDK writes the zlib header itself; the gzip
     * header and trailer are written here around raw deflate data).
     */
    private String deflateRun(byte[] in, boolean finish, List<Object> out) {
        byte[] buf = new byte[OUT_CHUNK];
        int have = 0;
        if (algorithm == GZIP && !gzHeaderDone) {
            gzHeaderDone = true;
            System.arraycopy(GZIP_HEADER, 0, buf, 0, GZIP_HEADER.length);
            have = GZIP_HEADER.length;
        }
        if (in.length > 0) {
            deflater.setInput(in);
            if (algorithm == GZIP) {
                crc.update(in);
                total += in.length;
            }
        }
        if (finish) {
            deflater.finish();
        }
        while (true) {
            int n = deflater.deflate(buf, have, OUT_CHUNK - have, Deflater.NO_FLUSH);
            have += n;
            if (finish && deflater.finished()) {
                break;
            }
            if (!finish && deflater.needsInput() && have < OUT_CHUNK) {
                break;
            }
            if (have == OUT_CHUNK) {
                out.add(buf.clone());
                have = 0;
            }
        }
        if (finish && algorithm == GZIP) {
            byte[] trailer = new byte[8];
            putLe32(trailer, 0, crc.getValue());
            putLe32(trailer, 4, total);
            for (byte b : trailer) {
                if (have == OUT_CHUNK) {
                    out.add(buf.clone());
                    have = 0;
                }
                buf[have++] = b;
            }
        }
        if (have > 0) {
            out.add(java.util.Arrays.copyOf(buf, have));
        }
        return null;
    }

    private static void putLe32(byte[] b, int at, long v) {
        b[at] = (byte) v;
        b[at + 1] = (byte) (v >>> 8);
        b[at + 2] = (byte) (v >>> 16);
        b[at + 3] = (byte) (v >>> 24);
    }

    private static long le32(byte[] b, int at) {
        return (b[at] & 0xFFL) | (b[at + 1] & 0xFFL) << 8 | (b[at + 2] & 0xFFL) << 16 | (b[at + 3] & 0xFFL) << 24;
    }

    // --- zlib: decompression -----------------------------------------------------------------------------

    /** {@code inflateRun}: decompresses {@code in}; data after the end of the stream fails. */
    private String inflateRun(byte[] in, List<Object> out) {
        int pos = 0;
        while (true) {
            if (zEnded) {
                if (pos < in.length) {
                    return "Junk found after end of compressed data.";
                }
                return null;
            }
            if (algorithm == GZIP && !gzBody && gzTrailer == null) {
                // Header bytes, until the header is complete or fails.
                while (pos < in.length && !gzHeaderDone) {
                    gzHead.write(in[pos++]);
                    String err = parseGzipHeader();
                    if (err != null) {
                        return err;
                    }
                }
                if (!gzHeaderDone) {
                    return null;
                }
                gzBody = true;
                gzHead = null;
            }
            if (gzTrailer != null) {
                while (pos < in.length && gzTrailerLen < 8) {
                    gzTrailer[gzTrailerLen++] = in[pos++];
                    if (gzTrailerLen == 4 && le32(gzTrailer, 0) != crc.getValue()) {
                        return "incorrect data check";
                    }
                    if (gzTrailerLen == 8) {
                        if (le32(gzTrailer, 4) != (total & 0xFFFFFFFFL)) {
                            return "incorrect length check";
                        }
                        zEnded = true;
                    }
                }
                if (!zEnded) {
                    return null;
                }
                continue;
            }
            if (pos < in.length) {
                inflater.setInput(in, pos, in.length - pos);
                pos = in.length;
            }
            byte[] buf = new byte[OUT_CHUNK];
            while (true) {
                int n;
                try {
                    n = inflater.inflate(buf);
                } catch (DataFormatException e) {
                    String m = e.getMessage();
                    return m != null ? m : "invalid compressed data";
                }
                if (n > 0) {
                    out.add(java.util.Arrays.copyOf(buf, n));
                    if (algorithm == GZIP) {
                        crc.update(buf, 0, n);
                        total += n;
                    }
                }
                if (inflater.finished()) {
                    pos = in.length - inflater.getRemaining();
                    if (algorithm == GZIP) {
                        gzBody = false;
                        gzTrailer = new byte[8];
                    } else {
                        zEnded = true;
                    }
                    break;
                }
                if (inflater.needsDictionary()) {
                    return "A preset dictionary is required to decompress this data.";
                }
                if (n == 0 && inflater.needsInput()) {
                    return null;
                }
            }
        }
    }

    /**
     * Checks the gzip header bytes seen so far as zlib's HEAD..HCRC states do, setting {@code gzHeaderDone}
     * once complete. Returns zlib's message for a bad header, else null.
     */
    private String parseGzipHeader() {
        byte[] h = gzHead.toByteArray();
        int n = h.length;
        if (n < 2) {
            return null;
        }
        if ((h[0] & 0xFF) != 0x1f || (h[1] & 0xFF) != 0x8b) {
            return "incorrect header check";
        }
        if (n < 3) {
            return null;
        }
        if ((h[2] & 0xFF) != 8) {
            return "unknown compression method";
        }
        if (n < 4) {
            return null;
        }
        int flags = h[3] & 0xFF;
        if ((flags & 0xE0) != 0) {
            return "unknown header flags set";
        }
        int at = 10;
        if (n < at) {
            return null;
        }
        if ((flags & 4) != 0) { // FEXTRA
            if (n < at + 2) {
                return null;
            }
            int len = (h[at] & 0xFF) | (h[at + 1] & 0xFF) << 8;
            at += 2 + len;
            if (n < at) {
                return null;
            }
        }
        if ((flags & 8) != 0) { // FNAME
            while (true) {
                if (at >= n) {
                    return null;
                }
                if (h[at++] == 0) {
                    break;
                }
            }
        }
        if ((flags & 16) != 0) { // FCOMMENT
            while (true) {
                if (at >= n) {
                    return null;
                }
                if (h[at++] == 0) {
                    break;
                }
            }
        }
        if ((flags & 2) != 0) { // FHCRC
            if (n < at + 2) {
                return null;
            }
            CRC32 hc = new CRC32();
            hc.update(h, 0, at);
            int want = (h[at] & 0xFF) | (h[at + 1] & 0xFF) << 8;
            if (want != (int) (hc.getValue() & 0xFFFF)) {
                return "header crc mismatch";
            }
            at += 2;
        }
        if (n == at) {
            gzHeaderDone = true;
        }
        return null;
    }

    // --- Text ---------------------------------------------------------------------------------------------

    private static void appendUtf8(ByteArrayOutputStream out, int c) {
        if (c < 0x80) {
            out.write(c);
        } else if (c < 0x800) {
            out.write(0xC0 | (c >> 6));
            out.write(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out.write(0xE0 | (c >> 12));
            out.write(0x80 | ((c >> 6) & 0x3F));
            out.write(0x80 | (c & 0x3F));
        } else {
            out.write(0xF0 | (c >> 18));
            out.write(0x80 | ((c >> 12) & 0x3F));
            out.write(0x80 | ((c >> 6) & 0x3F));
            out.write(0x80 | (c & 0x3F));
        }
    }

    /** {@code encodeUnits} over the Elm String {@code units}, leaf by leaf (ASCII leaves copied in bulk). */
    private void encodeUnits(Object units, ByteArrayOutputStream out) {
        EStrs.Segments it = new EStrs.Segments(Rt.estr(units));
        for (EStr e; (e = it.next()) != null;) {
            if (e.isByteForm()) {
                if (pendingHigh != 0) {
                    pendingHigh = 0;
                    appendUtf8(out, 0xFFFD);
                }
                out.write(e.asciiArray(), e.offset(), e.length());
            } else {
                encodeWide(e.wideArray(), e.offset(), e.offset() + e.length(), out);
            }
        }
    }

    /** {@code encodeUnits} over the char-form units {@code w[from, to)}. */
    private void encodeWide(char[] w, int from, int to, ByteArrayOutputStream out) {
        for (int i = from; i < to; i++) {
            char u = w[i];
            if (pendingHigh != 0) {
                char hi = pendingHigh;
                pendingHigh = 0;
                if (u >= 0xDC00 && u <= 0xDFFF) {
                    appendUtf8(out, 0x10000 + ((hi - 0xD800) << 10) + (u - 0xDC00));
                    continue;
                }
                appendUtf8(out, 0xFFFD);
            }
            if (u >= 0xD800 && u <= 0xDBFF) {
                pendingHigh = u;
            } else if (u >= 0xDC00 && u <= 0xDFFF) {
                appendUtf8(out, 0xFFFD);
            } else {
                appendUtf8(out, u);
            }
        }
    }

    /** {@code emitDecoded}: appends {@code c} unless it is a BOM and the first code point decoded. */
    private void emitDecoded(int c, EStrBuilder out) {
        if (!bomChecked) {
            bomChecked = true;
            if (c == 0xFEFF) {
                return;
            }
        }
        out.appendCodePoint(c);
    }

    /**
     * One chunk through {@link #decodeBytes}, as an Elm String (Empty when nothing is emitted). With no
     * sequence pending and the BOM decided, an all-ASCII chunk is the String over {@code in} itself (the
     * caller's fresh copy, given up).
     */
    private Object decodeChunk(byte[] in) {
        int n = in.length;
        if (needed == 0 && bomChecked && n > 1) {
            int i = 0;
            while (i < n && in[i] >= 0) {
                i++;
            }
            if (i == n) {
                return EStrs.ownAscii(in, 0, n);
            }
        }
        EStrBuilder s = new EStrBuilder(n);
        decodeBytes(in, s);
        return s.build();
    }

    /** {@code decodeBytes}: the WHATWG UTF-8 decoder. */
    private void decodeBytes(byte[] in, EStrBuilder out) {
        int i = 0;
        int n = in.length;
        while (i < n) {
            int b = in[i] & 0xFF;
            if (needed == 0) {
                ++i;
                if (b <= 0x7F) {
                    emitDecoded(b, out);
                } else if (b >= 0xC2 && b <= 0xDF) {
                    needed = 1;
                    cp = b & 0x1F;
                } else if (b >= 0xE0 && b <= 0xEF) {
                    if (b == 0xE0) {
                        lower = 0xA0;
                    }
                    if (b == 0xED) {
                        upper = 0x9F;
                    }
                    needed = 2;
                    cp = b & 0x0F;
                } else if (b >= 0xF0 && b <= 0xF4) {
                    if (b == 0xF0) {
                        lower = 0x90;
                    }
                    if (b == 0xF4) {
                        upper = 0x8F;
                    }
                    needed = 3;
                    cp = b & 0x07;
                } else {
                    emitDecoded(0xFFFD, out);
                }
                continue;
            }
            if (b < lower || b > upper) {
                cp = 0;
                needed = 0;
                seen = 0;
                lower = 0x80;
                upper = 0xBF;
                emitDecoded(0xFFFD, out);
                continue;
            }
            ++i;
            lower = 0x80;
            upper = 0xBF;
            cp = (cp << 6) | (b & 0x3F);
            if (++seen == needed) {
                int c = cp;
                cp = 0;
                needed = 0;
                seen = 0;
                emitDecoded(c, out);
            }
        }
    }
}
