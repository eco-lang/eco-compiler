package eco.kernel.system.io.stream;

import eco.runtime.EStr;
import eco.runtime.EStrs;
import eco.runtime.Empty;
import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.SplittableRandom;
import runtime.support.T;

/**
 * Phase 5 sub-plan 03, group C: the text encoder and decoder streams ({@link Codec}, StreamCodec.cpp) work on
 * Elm Strings. The encoder reads its input leaf by leaf (a rope whose cut falls inside a surrogate pair, a
 * high surrogate carried to the next chunk); the decoder builds each chunk's String from the bytes. Both must
 * produce what the phase-4 Java-String code produced, kept below as the oracle ({@link #oracleEncode},
 * {@link #oracleDecode}), for every chunking of every input.
 */
public final class TextCodecEStrTest {
    private TextCodecEStrTest() {}

    static final SplittableRandom RND = new SplittableRandom(20261213L);
    static T t;

    static final String PAD = "p".repeat(1100); // long enough that EStrs.append makes a rope node

    static final String[] TEXTS = {
        "a", "hello", "é", "日本語", "😀", "\uD83D", "\uDE00", "x\uD83D", "\uD83Dy", "\uD83D\uD83D", "a😀b\uDE00",
        "﻿bom", "\u0000\u007f\u0080", "😀".repeat(40),
    };

    public static void main(String[] args) {
        t = T.start("TextCodecEStrTest");
        encoder();
        decoder();
        t.done();
    }

    // ---- encoder -----------------------------------------------------------------------------------

    /** The chunk sequences to feed: each a list of Elm String values in some form. */
    static List<Object> forms(String s) {
        List<Object> out = new ArrayList<>();
        out.add(EStrs.fromJava(s));
        out.add(EStrs.ownUnits(s.toCharArray(), 0, s.length()));
        String big = PAD + s + PAD;
        for (int cut = PAD.length() - 1; cut <= PAD.length() + s.length() + 1; cut++) {
            Object l = EStrs.fromJava(big.substring(0, cut));
            Object r = EStrs.fromJava(big.substring(cut));
            out.add(EStrs.append(l, r));
        }
        return out;
    }

    static void encoder() {
        for (String a : TEXTS) {
            for (String b : TEXTS) {
                for (Object fa : forms(a)) {
                    for (Object fb : forms(b)) {
                        String ja = EStrs.toJava(fa);
                        String jb = EStrs.toJava(fb);
                        byte[] want = oracleEncode(ja, jb);
                        Codec c = Codec.textEncoder();
                        List<Object> out = new ArrayList<>();
                        c.transform(new byte[0], fa, out);
                        c.transform(new byte[0], fb, out);
                        c.flush(out);
                        byte[] got = concat(out);
                        if (!Arrays.equals(want, got)) {
                            t.eq("encoder " + esc(ja) + " + " + esc(jb), Arrays.toString(want), Arrays.toString(got));
                        } else {
                            t.ok("encoder", true);
                        }
                    }
                }
            }
        }
        Codec c = Codec.textEncoder();
        List<Object> out = new ArrayList<>();
        c.transform(new byte[0], Empty.INSTANCE, out);
        t.eq("encoder of Empty writes nothing", 0, out.size());
        c.transform(new byte[0], EStrs.fromJava("x\uD83D"), out); // literal text, as an EStr (H8 step 4)
        c.transform(new byte[0], EStrs.fromJava("\uDE00"), out);
        t.eq("encoder of Java Strings", Arrays.toString("x😀".getBytes(StandardCharsets.UTF_8)),
                Arrays.toString(concat(out)));
    }

    static byte[] concat(List<Object> out) {
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        for (Object o : out) {
            t.ok("encoder output is bytes", o instanceof byte[] x && x.length > 0);
            b.writeBytes((byte[]) o);
        }
        return b.toByteArray();
    }

    /** The phase-4 encoder (Codec.encodeUnits over Java text) over two chunks and the flush. */
    static byte[] oracleEncode(String... chunks) {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        char pendingHigh = 0;
        for (String units : chunks) {
            for (int i = 0; i < units.length(); i++) {
                char u = units.charAt(i);
                if (pendingHigh != 0) {
                    char hi = pendingHigh;
                    pendingHigh = 0;
                    if (u >= 0xDC00 && u <= 0xDFFF) {
                        out.writeBytes(new String(Character.toChars(0x10000 + ((hi - 0xD800) << 10) + (u - 0xDC00)))
                                .getBytes(StandardCharsets.UTF_8));
                        continue;
                    }
                    out.writeBytes("�".getBytes(StandardCharsets.UTF_8));
                }
                if (u >= 0xD800 && u <= 0xDBFF) {
                    pendingHigh = u;
                } else if (u >= 0xDC00 && u <= 0xDFFF) {
                    out.writeBytes("�".getBytes(StandardCharsets.UTF_8));
                } else {
                    out.writeBytes(String.valueOf(u).getBytes(StandardCharsets.UTF_8));
                }
            }
        }
        if (pendingHigh != 0) {
            out.writeBytes("�".getBytes(StandardCharsets.UTF_8));
        }
        return out.toByteArray();
    }

    // ---- decoder -----------------------------------------------------------------------------------

    static void decoder() {
        List<byte[]> inputs = new ArrayList<>();
        for (String s : TEXTS) {
            inputs.add(s.getBytes(StandardCharsets.UTF_8));
            inputs.add((PAD + s).getBytes(StandardCharsets.UTF_8));
        }
        byte[][] bad = {
            {(byte) 0x80}, {(byte) 0xff, 'a'}, {(byte) 0xc3}, {(byte) 0xe6, (byte) 0x97}, {(byte) 0xf0, (byte) 0x9f},
            {'a', (byte) 0xed, (byte) 0xa0, (byte) 0x80, 'b'}, {(byte) 0xc0, (byte) 0x80}, {(byte) 0xe0, 'x', 'y'},
            {(byte) 0xef, (byte) 0xbb, (byte) 0xbf, 'z', 'z'}, {(byte) 0xf4, (byte) 0x90, (byte) 0x80, (byte) 0x80},
        };
        inputs.addAll(Arrays.asList(bad));
        for (byte[] in : inputs) {
            for (int trial = 0; trial < 12; trial++) {
                List<byte[]> chunks = split(in, trial);
                String want = oracleDecode(chunks);
                Codec c = Codec.textDecoder();
                List<Object> out = new ArrayList<>();
                for (byte[] ch : chunks) {
                    c.transform(ch.clone(), Empty.INSTANCE, out);
                }
                c.flush(out);
                StringBuilder got = new StringBuilder();
                boolean shapes = true;
                for (Object o : out) {
                    shapes &= o instanceof EStr;
                    got.append(EStrs.toJava(o));
                    if (o instanceof EStr e && ascii(EStrs.toJava(o))) {
                        shapes &= e.isByteForm();
                    }
                }
                t.ok("decoder outputs are non-empty EStrs, ASCII in the byte form", shapes);
                t.eq("decoder " + Arrays.toString(Arrays.copyOf(in, Math.min(in.length, 12))) + " split " + trial,
                        esc(want), esc(got.toString()));
            }
        }
    }

    static boolean ascii(String s) {
        for (int i = 0; i < s.length(); i++) {
            if (s.charAt(i) >= 0x80) {
                return false;
            }
        }
        return true;
    }

    /** Trial 0: whole; 1: byte by byte; else random cuts. */
    static List<byte[]> split(byte[] in, int trial) {
        List<byte[]> out = new ArrayList<>();
        if (trial == 0 || in.length < 2) {
            out.add(in);
            return out;
        }
        int at = 0;
        while (at < in.length) {
            int n = trial == 1 ? 1 : 1 + RND.nextInt(Math.min(in.length - at, 5 + RND.nextInt(1200)));
            out.add(Arrays.copyOfRange(in, at, at + n));
            at += n;
        }
        return out;
    }

    /** The phase-4 decoder (Codec.decodeBytes with a StringBuilder, then the flush). */
    static String oracleDecode(List<byte[]> chunks) {
        StringBuilder out = new StringBuilder();
        int cp = 0;
        int seen = 0;
        int needed = 0;
        int lower = 0x80;
        int upper = 0xBF;
        boolean[] bom = {false};
        for (byte[] in : chunks) {
            int i = 0;
            while (i < in.length) {
                int b = in[i] & 0xFF;
                if (needed == 0) {
                    ++i;
                    if (b <= 0x7F) {
                        emit(b, out, bom);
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
                        emit(0xFFFD, out, bom);
                    }
                    continue;
                }
                if (b < lower || b > upper) {
                    cp = 0;
                    needed = 0;
                    seen = 0;
                    lower = 0x80;
                    upper = 0xBF;
                    emit(0xFFFD, out, bom);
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
                    emit(c, out, bom);
                }
            }
        }
        if (needed != 0) {
            emit(0xFFFD, out, bom);
        }
        return out.toString();
    }

    static void emit(int c, StringBuilder out, boolean[] bom) {
        if (!bom[0]) {
            bom[0] = true;
            if (c == 0xFEFF) {
                return;
            }
        }
        out.appendCodePoint(c);
    }

    static String esc(String s) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < Math.min(s.length(), 60); i++) {
            char c = s.charAt(i);
            sb.append(c < 0x20 || c > 0x7e ? String.format("\\u%04x", (int) c) : String.valueOf(c));
        }
        return sb.append(s.length() > 60 ? "...(" + s.length() + ")" : "").toString();
    }
}
