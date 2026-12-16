package eco.kernel.system.io.httpclient;

import java.io.ByteArrayOutputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.zip.CRC32;
import java.util.zip.DataFormatException;
import java.util.zip.Inflater;

/**
 * The response decoding libcurl does when {@code CURLOPT_ACCEPT_ENCODING} is set (lib/content_encoding.c):
 * the {@code Content-Encoding} codings, the last listed undone first. gzip ({@code x-gzip}) and deflate
 * (zlib-wrapped, or raw when the first bytes are not a zlib header, as libcurl retries) are decoded;
 * {@code identity} and {@code none} pass through. A coding the JDK cannot decode (libcurl's br and zstd)
 * or an unknown one fails the transfer with {@link CurlCode#BAD_CONTENT_ENCODING} when body bytes arrive,
 * as libcurl's deferred {@code error_encoding} writer does (documented divergence for br and zstd; the
 * client does not advertise them).
 */
final class ContentDecoder {
    /** A body that cannot be decoded. */
    static final class Failure extends Exception {
        private static final long serialVersionUID = 1L;

        Failure(String message) {
            super(message, null, false, false);
        }
    }

    private interface Stage {
        byte[] push(byte[] in) throws Failure;
    }

    private final List<Stage> stages = new ArrayList<>();

    /** The decoder for a {@code Content-Encoding} value; null when it changes nothing. */
    static ContentDecoder of(String contentEncoding) {
        ContentDecoder d = new ContentDecoder();
        String[] codings = contentEncoding.split(",");
        for (int i = codings.length - 1; i >= 0; i--) {
            String c = codings[i].trim().toLowerCase(Locale.ROOT);
            switch (c) {
                case "", "identity", "none" -> { }
                case "gzip", "x-gzip" -> d.stages.add(new Gzip());
                case "deflate" -> d.stages.add(new Deflate());
                default -> d.stages.add(in -> {
                    throw new Failure("Unrecognized content encoding type. libcurl understands deflate, gzip content encodings.");
                });
            }
        }
        return d.stages.isEmpty() ? null : d;
    }

    /** Decodes the next piece of the body. */
    byte[] push(byte[] in) throws Failure {
        byte[] b = in;
        for (Stage s : stages) {
            if (b.length == 0) {
                break;
            }
            b = s.push(b);
        }
        return b;
    }

    /** Inflates with {@code inf} everything it can from {@code in}; the unused rest stays in the inflater. */
    private static byte[] inflateAll(Inflater inf, byte[] in) throws Failure {
        if (in.length > 0) {
            inf.setInput(in);
        }
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[16384];
        try {
            while (!inf.finished()) {
                int n = inf.inflate(buf);
                if (n == 0) {
                    if (inf.needsInput() || inf.needsDictionary()) {
                        break;
                    }
                } else {
                    out.write(buf, 0, n);
                }
            }
        } catch (DataFormatException e) {
            throw new Failure("Error while processing content unencoding: " + e.getMessage());
        }
        return out.toByteArray();
    }

    private static final class Deflate implements Stage {
        private Inflater inf;

        @Override
        public byte[] push(byte[] in) throws Failure {
            if (inf == null) {
                boolean wrapped = in.length >= 2 && (in[0] & 0x0F) == 8 && (((in[0] & 0xFF) << 8) | (in[1] & 0xFF)) % 31 == 0;
                inf = new Inflater(!wrapped);
            }
            if (inf.finished()) {
                return new byte[0];
            }
            return inflateAll(inf, in);
        }
    }

    /** gzip (RFC 1952): header parsed by hand, the deflate body inflated raw, the CRC and size checked. */
    private static final class Gzip implements Stage {
        private final ByteArrayOutputStream header = new ByteArrayOutputStream();
        private boolean inBody;
        private final Inflater inf = new Inflater(true);
        private final CRC32 crc = new CRC32();
        private long size;
        private final ByteArrayOutputStream trailer = new ByteArrayOutputStream();
        private boolean done;

        @Override
        public byte[] push(byte[] in) throws Failure {
            if (done) {
                return new byte[0];
            }
            byte[] data = in;
            if (!inBody) {
                header.writeBytes(in);
                byte[] h = header.toByteArray();
                int end = headerEnd(h);
                if (end < 0) {
                    return new byte[0];
                }
                inBody = true;
                data = java.util.Arrays.copyOfRange(h, end, h.length);
            }
            if (inf.finished()) {
                trailer.writeBytes(data);
                checkTrailer();
                return new byte[0];
            }
            byte[] out = inflateAll(inf, data);
            crc.update(out);
            size += out.length;
            if (inf.finished()) {
                int rest = inf.getRemaining();
                trailer.write(data, data.length - rest, rest);
                checkTrailer();
            }
            return out;
        }

        private void checkTrailer() throws Failure {
            {
                if (trailer.size() >= 8) {
                    byte[] t = trailer.toByteArray();
                    long c = (t[0] & 0xFFL) | (t[1] & 0xFFL) << 8 | (t[2] & 0xFFL) << 16 | (t[3] & 0xFFL) << 24;
                    long s = (t[4] & 0xFFL) | (t[5] & 0xFFL) << 8 | (t[6] & 0xFFL) << 16 | (t[7] & 0xFFL) << 24;
                    if (c != crc.getValue() || s != (size & 0xFFFFFFFFL)) {
                        throw new Failure("Error while processing content unencoding: incorrect data check");
                    }
                    done = true;
                }
            }
        }

        /** The offset after a complete gzip header in {@code h}, or -1 while incomplete. */
        private static int headerEnd(byte[] h) throws Failure {
            if (h.length < 10) {
                return -1;
            }
            if ((h[0] & 0xFF) != 0x1F || (h[1] & 0xFF) != 0x8B || h[2] != 8) {
                throw new Failure("Error while processing content unencoding: incorrect header check");
            }
            int flg = h[3] & 0xFF;
            int p = 10;
            if ((flg & 4) != 0) {
                if (h.length < p + 2) {
                    return -1;
                }
                p += 2 + ((h[p] & 0xFF) | (h[p + 1] & 0xFF) << 8);
            }
            for (int bit : new int[] {8, 16}) {
                if ((flg & bit) != 0) {
                    while (p < h.length && h[p] != 0) {
                        p++;
                    }
                    if (p >= h.length) {
                        return -1;
                    }
                    p++;
                }
            }
            if ((flg & 2) != 0) {
                p += 2;
            }
            return p <= h.length ? p : -1;
        }
    }
}
