package eco.kernel.system.io.ws;

import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;

/**
 * The RFC 6455 frame codec, pure (system-kernel/src/eco-system/WebSocket/WsFrame.{hpp,cpp}): the
 * incremental decoder ({@link Decoder}), the serializer, strict UTF-8 checking and Close payloads. No IO and no
 * Elm values; usable from any thread, an instance from one thread at a time.
 */
public final class WsFrame {
    private WsFrame() {}

    public static final int OP_CONTINUATION = 0x0, OP_TEXT = 0x1, OP_BINARY = 0x2, OP_CLOSE = 0x8,
            OP_PING = 0x9, OP_PONG = 0xA;

    public static final int MAX_CONTROL_PAYLOAD = 125;

    public static final int CLOSE_NORMAL = 1000, CLOSE_GOING_AWAY = 1001, CLOSE_PROTOCOL_ERROR = 1002,
            CLOSE_NO_STATUS = 1005, CLOSE_ABNORMAL = 1006, CLOSE_INVALID_DATA = 1007,
            CLOSE_MESSAGE_TOO_BIG = 1009, CLOSE_INTERNAL_ERROR = 1011;

    static final byte[] NONE = new byte[0];

    /** {@code closeCodeValidOnReceipt} (WsFrame.cpp:13-16). */
    public static boolean closeCodeValidOnReceipt(int code) {
        return (code >= 1000 && code <= 1003) || (code >= 1007 && code <= 1014) || (code >= 3000 && code <= 4999);
    }

    // --- UTF-8 --------------------------------------------------------------------------------------

    /** {@code Utf8Validator} (WsFrame.cpp:20-55): strict UTF-8 over input that arrives in pieces. */
    public static final class Utf8Validator {
        private int need;
        private int lo = 0x80, hi = 0xBF;
        private boolean failed;

        public boolean feed(byte[] p, int off, int n) {
            if (failed) {
                return false;
            }
            for (int i = 0; i < n; ++i) {
                int b = p[off + i] & 0xFF;
                if (need == 0) {
                    if (b < 0x80) {
                        continue;
                    }
                    if (b >= 0xC2 && b <= 0xDF) {
                        need = 1; lo = 0x80; hi = 0xBF;
                    } else if (b == 0xE0) {
                        need = 2; lo = 0xA0; hi = 0xBF;
                    } else if ((b >= 0xE1 && b <= 0xEC) || b == 0xEE || b == 0xEF) {
                        need = 2; lo = 0x80; hi = 0xBF;
                    } else if (b == 0xED) {
                        need = 2; lo = 0x80; hi = 0x9F;
                    } else if (b == 0xF0) {
                        need = 3; lo = 0x90; hi = 0xBF;
                    } else if (b >= 0xF1 && b <= 0xF3) {
                        need = 3; lo = 0x80; hi = 0xBF;
                    } else if (b == 0xF4) {
                        need = 3; lo = 0x80; hi = 0x8F;
                    } else {
                        failed = true;
                        return false;
                    }
                    continue;
                }
                if (b < lo || b > hi) {
                    failed = true;
                    return false;
                }
                --need;
                lo = 0x80;
                hi = 0xBF;
            }
            return true;
        }

        public boolean complete() {
            return need == 0 && !failed;
        }

        public boolean failed() {
            return failed;
        }

        public void reset() {
            need = 0;
            lo = 0x80;
            hi = 0xBF;
            failed = false;
        }
    }

    public static boolean validUtf8(byte[] s) {
        Utf8Validator v = new Utf8Validator();
        return v.feed(s, 0, s.length) && v.complete();
    }

    /** {@code truncateUtf8} (WsFrame.cpp:62-67). */
    public static byte[] truncateUtf8(byte[] s, int limit) {
        if (s.length <= limit) {
            return s;
        }
        int cut = limit;
        while (cut > 0 && (s[cut] & 0xC0) == 0x80) {
            --cut;
        }
        return java.util.Arrays.copyOf(s, cut);
    }

    /** {@code utf8CompletePrefix} (WsFrame.cpp:69-83). */
    public static int utf8CompletePrefix(byte[] s, int n) {
        int i = n;
        for (int back = 0; back < 4 && i > 0; ++back) {
            int c = s[i - 1] & 0xFF;
            if ((c & 0xC0) == 0x80) {
                --i;
                continue;
            }
            int len = c < 0x80 ? 1 : (c >= 0xF0 ? 4 : (c >= 0xE0 ? 3 : 2));
            int have = n - (i - 1);
            return have >= len ? n : i - 1;
        }
        return n;
    }

    // --- Serializer ---------------------------------------------------------------------------------

    /** {@code encodeFrame} (WsFrame.cpp:87-122): header (shortest length) plus the payload, masked if {@code mask}. */
    public static byte[] encodeFrame(boolean fin, int opcode, boolean rsv1, byte[] p, int off, int n, byte[] mask) {
        int hl = 2 + (n < 126 ? 0 : n <= 0xFFFF ? 2 : 8) + (mask != null ? 4 : 0);
        byte[] f = new byte[hl + n];
        f[0] = (byte) ((fin ? 0x80 : 0) | (rsv1 ? 0x40 : 0) | (opcode & 0x0F));
        int maskBit = mask != null ? 0x80 : 0;
        int at;
        if (n < 126) {
            f[1] = (byte) (maskBit | n);
            at = 2;
        } else if (n <= 0xFFFF) {
            f[1] = (byte) (maskBit | 126);
            f[2] = (byte) ((n >> 8) & 0xFF);
            f[3] = (byte) (n & 0xFF);
            at = 4;
        } else {
            f[1] = (byte) (maskBit | 127);
            long len = n;
            for (int i = 7; i >= 0; --i) {
                f[2 + (7 - i)] = (byte) ((len >> (8 * i)) & 0xFF);
            }
            at = 10;
        }
        if (mask != null) {
            System.arraycopy(mask, 0, f, at, 4);
            at += 4;
        }
        System.arraycopy(p, off, f, at, n);
        if (mask != null) {
            applyMask(f, at, n, mask, 0);
        }
        return f;
    }

    public static void applyMask(byte[] data, int off, int n, byte[] mask, long offset) {
        for (int i = 0; i < n; ++i) {
            data[off + i] = (byte) (data[off + i] ^ mask[(int) ((offset + i) & 3)]);
        }
    }

    /** {@code closePayload} (WsFrame.cpp:124-131). */
    public static byte[] closePayload(int code, byte[] reason) {
        if (code == 0) {
            return NONE;
        }
        byte[] r = truncateUtf8(reason, MAX_CONTROL_PAYLOAD - 2);
        byte[] p = new byte[2 + r.length];
        p[0] = (byte) ((code >> 8) & 0xFF);
        p[1] = (byte) (code & 0xFF);
        System.arraycopy(r, 0, p, 2, r.length);
        return p;
    }

    /** The result of {@link #parseClose}: on success {@code code}/{@code reason}, else {@code failCode}/{@code failText}. */
    public static final class CloseParse {
        public boolean ok;
        public int code;
        public byte[] reason = NONE;
        public int failCode;
        public String failText = "";
    }

    /** {@code parseClose} (WsFrame.cpp:133-160). */
    public static CloseParse parseClose(byte[] payload) {
        CloseParse r = new CloseParse();
        if (payload.length == 0) {
            r.ok = true;
            r.code = CLOSE_NO_STATUS;
            return r;
        }
        if (payload.length == 1) {
            r.failCode = CLOSE_PROTOCOL_ERROR;
            r.failText = "a Close frame with a 1-byte payload";
            return r;
        }
        int c = ((payload[0] & 0xFF) << 8) | (payload[1] & 0xFF);
        if (!closeCodeValidOnReceipt(c)) {
            r.failCode = CLOSE_PROTOCOL_ERROR;
            r.failText = "invalid close code " + c;
            return r;
        }
        byte[] rs = java.util.Arrays.copyOfRange(payload, 2, payload.length);
        if (!validUtf8(rs)) {
            r.failCode = CLOSE_INVALID_DATA;
            r.failText = "the close reason is not valid UTF-8";
            return r;
        }
        r.ok = true;
        r.code = c;
        r.reason = rs;
        return r;
    }

    static byte[] utf8(String s) {
        return s.getBytes(StandardCharsets.UTF_8);
    }

    // --- The decoder --------------------------------------------------------------------------------

    /** The receiver of what a {@link Decoder} decodes ({@code WsDecoder::Sink}). */
    public interface Sink {
        void onMessage(int opcode, byte[] payload);

        void onControl(int opcode, byte[] payload);

        default void onDataStart(int opcode, boolean compressed) {}

        /** The next {@code n} unmasked payload bytes at {@code data[off]}, valid during the call only. */
        default void onDataChunk(byte[] data, int off, int n) {}

        default void onDataEnd() {}
    }

    /** {@code WsDecoder} (WsFrame.cpp:162-338): the incremental frame parser of one direction. */
    public static final class Decoder {
        private final boolean expectMasked;
        private final long maxMessage;
        private boolean raw;
        private boolean allowRsv1;

        private final byte[] hdr = new byte[14];
        private int hdrHave;
        private boolean inPayload;

        private boolean fin;
        private int opcode;
        private boolean masked;
        private final byte[] mask = new byte[4];
        private long remaining;
        private long maskOffset;
        private boolean frameIsControl;
        private ByteArrayOutputStream control = new ByteArrayOutputStream();

        private boolean inMessage;
        private boolean msgCompressed;
        private int msgOpcode;
        private long msgSize;
        private ByteArrayOutputStream message = new ByteArrayOutputStream();
        private final Utf8Validator utf8 = new Utf8Validator();

        private boolean discard;
        private boolean stopped;
        private int failCode;
        private String failText = "";

        /** {@code maxMessage}: unsigned; {@code -1} stands for UINT64_MAX. */
        public Decoder(boolean expectMasked, long maxMessage) {
            this.expectMasked = expectMasked;
            this.maxMessage = maxMessage;
        }

        public void stop() {
            stopped = true;
        }

        public void setRawData(boolean on) {
            raw = on;
        }

        public void setAllowRsv1(boolean on) {
            allowRsv1 = on;
        }

        public void setDiscardData(boolean on) {
            discard = on;
            if (on) {
                message = new ByteArrayOutputStream();
            }
        }

        public boolean discardingData() {
            return discard;
        }

        public boolean failed() {
            return failCode != 0;
        }

        public int failCode() {
            return failCode;
        }

        public String failText() {
            return failText;
        }

        public long messageBytes() {
            return msgSize;
        }

        public boolean inMessage() {
            return inMessage;
        }

        private boolean fail(int code, String text) {
            if (failCode == 0) {
                failCode = code;
                failText = text;
            }
            return false;
        }

        private boolean startFrame() {
            int b0 = hdr[0] & 0xFF, b1 = hdr[1] & 0xFF;
            fin = (b0 & 0x80) != 0;
            boolean rsv1 = (b0 & 0x40) != 0, rsv2 = (b0 & 0x20) != 0, rsv3 = (b0 & 0x10) != 0;
            opcode = b0 & 0x0F;
            masked = (b1 & 0x80) != 0;
            long len = b1 & 0x7F;
            int at = 2;
            if (len == 126) {
                len = ((hdr[2] & 0xFFL) << 8) | (hdr[3] & 0xFFL);
                at = 4;
            } else if (len == 127) {
                len = 0;
                for (int i = 0; i < 8; ++i) {
                    len = (len << 8) | (hdr[2 + i] & 0xFFL);
                }
                at = 10;
                if (len < 0) {
                    return fail(CLOSE_PROTOCOL_ERROR, "a 64-bit length with the most significant bit set");
                }
            }
            if (masked) {
                System.arraycopy(hdr, at, mask, 0, 4);
            }
            if (rsv2 || rsv3) {
                return fail(CLOSE_PROTOCOL_ERROR, "RSV2 or RSV3 is set");
            }
            if (rsv1 && !allowRsv1) {
                return fail(CLOSE_PROTOCOL_ERROR, "RSV1 is set without a negotiated extension");
            }
            boolean known = opcode == OP_CONTINUATION || opcode == OP_TEXT || opcode == OP_BINARY
                    || opcode == OP_CLOSE || opcode == OP_PING || opcode == OP_PONG;
            if (!known) {
                return fail(CLOSE_PROTOCOL_ERROR, "a reserved opcode");
            }
            if (masked != expectMasked) {
                return fail(CLOSE_PROTOCOL_ERROR, expectMasked ? "an unmasked client frame" : "a masked server frame");
            }
            frameIsControl = opcode >= 0x8;
            if (rsv1 && (frameIsControl || opcode == OP_CONTINUATION)) {
                return fail(CLOSE_PROTOCOL_ERROR, frameIsControl ? "RSV1 is set on a control frame"
                        : "RSV1 is set on a continuation frame");
            }
            if (frameIsControl) {
                if (!fin) {
                    return fail(CLOSE_PROTOCOL_ERROR, "a fragmented control frame");
                }
                if (len > MAX_CONTROL_PAYLOAD) {
                    return fail(CLOSE_PROTOCOL_ERROR, "a control frame longer than 125 bytes");
                }
                control = new ByteArrayOutputStream();
            } else if (opcode == OP_CONTINUATION) {
                if (!inMessage) {
                    return fail(CLOSE_PROTOCOL_ERROR, "a continuation frame without a message in progress");
                }
            } else {
                if (inMessage) {
                    return fail(CLOSE_PROTOCOL_ERROR, "a new data frame inside a fragmented message");
                }
                inMessage = true;
                msgOpcode = opcode;
                msgCompressed = rsv1;
                msgSize = 0;
                message = new ByteArrayOutputStream();
                utf8.reset();
            }
            if (!frameIsControl) {
                boolean checkSize = !discard && !(raw && msgCompressed);
                // maxMessage - min(msgSize, maxMessage), unsigned (maxMessage -1 is UINT64_MAX).
                if (checkSize && Long.compareUnsigned(len, maxMessage - umin(msgSize, maxMessage)) > 0) {
                    return fail(CLOSE_MESSAGE_TOO_BIG, "the message is larger than maxMessageSize");
                }
                msgSize += len;
            }
            remaining = len;
            maskOffset = 0;
            return true;
        }

        private static long umin(long a, long b) {
            return Long.compareUnsigned(a, b) <= 0 ? a : b;
        }

        /** {@code feed}: parses {@code n} bytes at {@code data[off]}; returns how many were consumed. */
        public int feed(byte[] data, int off, int n, Sink sink) {
            stopped = false;
            int pos = 0;
            while (!failed() && !stopped) {
                if (!inPayload) {
                    int need = 2;
                    if (hdrHave >= 2) {
                        int len7 = hdr[1] & 0x7F;
                        need = 2 + (len7 == 126 ? 2 : len7 == 127 ? 8 : 0) + ((hdr[1] & 0x80) != 0 ? 4 : 0);
                    }
                    if (hdrHave < need) {
                        if (pos >= n) {
                            break;
                        }
                        int take = Math.min(need - hdrHave, n - pos);
                        System.arraycopy(data, off + pos, hdr, hdrHave, take);
                        hdrHave += take;
                        pos += take;
                        continue;
                    }
                    hdrHave = 0;
                    boolean wasInMessage = inMessage;
                    if (!startFrame()) {
                        break;
                    }
                    inPayload = true;
                    if (raw && !discard && !frameIsControl && !wasInMessage) {
                        sink.onDataStart(msgOpcode, msgCompressed);
                        if (failed()) {
                            break;
                        }
                    }
                }
                if (remaining > 0) {
                    if (pos >= n) {
                        break;
                    }
                    int take = (int) Math.min(remaining, n - pos);
                    byte[] rawChunk = null;
                    if (frameIsControl) {
                        byte[] c = java.util.Arrays.copyOfRange(data, off + pos, off + pos + take);
                        if (masked) {
                            applyMask(c, 0, take, mask, maskOffset);
                        }
                        control.write(c, 0, take);
                    } else if (!discard && raw) {
                        rawChunk = java.util.Arrays.copyOfRange(data, off + pos, off + pos + take);
                        if (masked) {
                            applyMask(rawChunk, 0, take, mask, maskOffset);
                        }
                    } else if (!discard) {
                        byte[] c = java.util.Arrays.copyOfRange(data, off + pos, off + pos + take);
                        if (masked) {
                            applyMask(c, 0, take, mask, maskOffset);
                        }
                        message.write(c, 0, take);
                        if (msgOpcode == OP_TEXT && !utf8.feed(c, 0, take)) {
                            fail(CLOSE_INVALID_DATA, "invalid UTF-8 in a text message");
                            pos += take;
                            break;
                        }
                    }
                    pos += take;
                    remaining -= take;
                    maskOffset += take;
                    if (rawChunk != null) {
                        sink.onDataChunk(rawChunk, 0, take);
                        if (failed()) {
                            break;
                        }
                    }
                    if (remaining > 0) {
                        break;
                    }
                }
                inPayload = false;
                if (frameIsControl) {
                    byte[] payload = control.toByteArray();
                    control = new ByteArrayOutputStream();
                    sink.onControl(opcode, payload);
                    continue;
                }
                if (!fin) {
                    continue;
                }
                inMessage = false;
                int op = msgOpcode;
                msgSize = 0;
                if (discard) {
                    continue;
                }
                if (raw) {
                    sink.onDataEnd();
                    continue;
                }
                if (op == OP_TEXT && !utf8.complete()) {
                    fail(CLOSE_INVALID_DATA, "invalid UTF-8 in a text message");
                    break;
                }
                byte[] payload = message.toByteArray();
                message = new ByteArrayOutputStream();
                sink.onMessage(op, payload);
            }
            return pos;
        }
    }
}
