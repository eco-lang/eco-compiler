package eco.kernel.system.io.ws;

import java.io.ByteArrayOutputStream;
import java.util.zip.DataFormatException;

/**
 * permessage-deflate (RFC 7692), a port of system-kernel/src/eco-system/WebSocket/WsDeflate.{hpp,cpp} onto
 * {@link java.util.zip.Deflater} / {@link java.util.zip.Inflater} in raw ({@code nowrap}) mode.
 *
 * <p>JVM difference (E8): Java's Deflater has no window-bits setting; it always deflates with a 15-bit window.
 * Natively a window below 15 bits is honoured (8 deflated as 9). To stay decodable by a peer that limited our
 * window, a Deflater made with fewer than 15 bits uses the HUFFMAN_ONLY strategy (no back-references at all),
 * which is valid for every window; its output bytes differ from native zlib's.
 */
public final class WsDeflate {
    private WsDeflate() {}

    /** {@code kInflateStep}: the most output one {@link Inflater#step} produces. */
    public static final int INFLATE_STEP = 64 * 1024;
    private static final int DEFLATE_STEP = 64 * 1024;
    private static final byte[] TAIL = {0x00, 0x00, (byte) 0xff, (byte) 0xff};

    /** {@code ws::Deflater}. */
    public static final class Deflater {
        private java.util.zip.Deflater z;
        private final int bits;
        private final boolean noContext;

        public Deflater(int windowBits, boolean noContextTakeover) {
            this.bits = Math.max(9, Math.min(15, windowBits));
            this.noContext = noContextTakeover;
        }

        private java.util.zip.Deflater z() {
            if (z == null) {
                z = new java.util.zip.Deflater(java.util.zip.Deflater.DEFAULT_COMPRESSION, true);
                if (bits < 15) {
                    z.setStrategy(java.util.zip.Deflater.HUFFMAN_ONLY);
                }
            }
            return z;
        }

        /** {@code chunk}: compresses with a sync flush, appending to {@code out}. */
        public boolean chunk(byte[] p, int off, int n, ByteArrayOutputStream out) {
            java.util.zip.Deflater d = z();
            d.setInput(p, off, n);
            byte[] buf = new byte[DEFLATE_STEP];
            while (true) {
                int k = d.deflate(buf, 0, buf.length, java.util.zip.Deflater.SYNC_FLUSH);
                out.write(buf, 0, k);
                if (k < buf.length && d.needsInput()) {
                    return true;
                }
            }
        }

        /** {@code message}: one whole message, the trailing 00 00 ff ff removed (or one 00 byte if empty). */
        public boolean message(byte[] p, int off, int n, ByteArrayOutputStream out0) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            if (!chunk(p, off, n, out)) {
                return false;
            }
            byte[] b = out.toByteArray();
            int len = b.length;
            if (len >= 4 && b[len - 4] == 0 && b[len - 3] == 0 && b[len - 2] == (byte) 0xff
                    && b[len - 1] == (byte) 0xff) {
                len -= 4;
            }
            if (len == 0) {
                out0.write(0);
            } else {
                out0.write(b, 0, len);
            }
            endMessage();
            return true;
        }

        public void endMessage() {
            if (noContext && z != null) {
                z.reset();
            }
        }

        public void end() {
            if (z != null) {
                z.end();
            }
        }
    }

    /** {@code ws::Inflater}: inflates one direction a step at a time. */
    public static final class Inflater {
        public enum Step { OUTPUT, NEED_INPUT, DONE, ERROR }

        private java.util.zip.Inflater z;
        private final boolean noContext;
        private byte[] in = new byte[0];
        private int inLen;
        private int inOff;
        private boolean finished;
        private boolean sawFinal;
        private String err = "";
        /** The last 32 KiB of output, to carry the window over a final block (inflateGetDictionary). */
        private final byte[] window = new byte[32768];
        private int windowLen;
        private int windowAt;

        public Inflater(boolean noContextTakeover) {
            this.noContext = noContextTakeover;
        }

        public void push(byte[] p, int off, int n) {
            if (inOff > 0 && inOff >= inLen) {
                inLen = 0;
                inOff = 0;
            } else if (inOff > 64 * 1024 && inOff * 2 > inLen) {
                System.arraycopy(in, inOff, in, 0, inLen - inOff);
                inLen -= inOff;
                inOff = 0;
            }
            if (inLen + n > in.length) {
                in = java.util.Arrays.copyOf(in, Math.max(inLen + n, in.length * 2));
            }
            System.arraycopy(p, off, in, inLen, n);
            inLen += n;
        }

        public void finish() {
            push(TAIL, 0, 4);
            finished = true;
        }

        public boolean hasInput() {
            return inOff < inLen;
        }

        public String error() {
            return err;
        }

        private void remember(byte[] b, int off, int n) {
            if (noContext) {
                return;
            }
            for (int i = 0; i < n; i++) {
                window[windowAt] = b[off + i];
                windowAt = (windowAt + 1) & 32767;
            }
            windowLen = Math.min(32768, windowLen + n);
        }

        private void resetStream(boolean keepWindow) {
            if (z == null) {
                return;
            }
            z.reset();
            if (keepWindow && windowLen > 0) {
                byte[] dict = new byte[windowLen];
                int start = (windowAt - windowLen) & 32767;
                for (int i = 0; i < windowLen; i++) {
                    dict[i] = window[(start + i) & 32767];
                }
                z.setDictionary(dict);
            } else if (!keepWindow) {
                windowLen = 0;
                windowAt = 0;
            }
        }

        public void abandonMessage() {
            inLen = 0;
            inOff = 0;
            finished = false;
            sawFinal = false;
            windowLen = 0;
            windowAt = 0;
            if (z != null) {
                z.reset();
            }
        }

        /** {@code step}: inflates pushed input, appending at most {@code maxOut} bytes to {@code out}. */
        public Step step(ByteArrayOutputStream out, int maxOut) {
            if (z == null) {
                z = new java.util.zip.Inflater(true);
            }
            if (maxOut <= 0 || maxOut > INFLATE_STEP) {
                maxOut = INFLATE_STEP;
            }
            byte[] buf = new byte[maxOut];
            while (true) {
                if (inOff >= inLen) {
                    inLen = 0;
                    inOff = 0;
                    if (!finished) {
                        return Step.NEED_INPUT;
                    }
                    if (noContext) {
                        resetStream(false);
                    } else if (sawFinal) {
                        resetStream(true);
                    }
                    finished = false;
                    sawFinal = false;
                    return Step.DONE;
                }
                int avail = inLen - inOff;
                z.setInput(in, inOff, avail);
                int produced;
                try {
                    produced = z.inflate(buf, 0, maxOut);
                } catch (DataFormatException e) {
                    err = e.getMessage() != null ? e.getMessage() : "invalid compressed data";
                    return Step.ERROR;
                }
                int consumed = avail - z.getRemaining();
                inOff += consumed;
                out.write(buf, 0, produced);
                remember(buf, 0, produced);
                if (z.finished()) {
                    sawFinal = true;
                    resetStream(true);
                    if (produced > 0) {
                        return Step.OUTPUT;
                    }
                    continue;
                }
                if (produced > 0) {
                    return Step.OUTPUT;
                }
                if (consumed > 0) {
                    continue;
                }
                if (z.needsDictionary()) {
                    err = "invalid compressed data";
                    return Step.ERROR;
                }
                // No progress with input left: zlib would report Z_BUF_ERROR with nothing produced.
                err = "invalid compressed data";
                return Step.ERROR;
            }
        }

        public void end() {
            if (z != null) {
                z.end();
            }
        }
    }
}
