package eco.kernel.elm.bytes;

import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.DebugOutput;
import eco.runtime.EcoMain;
import eco.runtime.NullCons;
import eco.runtime.shape.ConsO;
import eco.runtime.shape.CustomJ;
import eco.runtime.shape.CustomJO;
import eco.runtime.shape.CustomO;
import eco.runtime.shape.CustomOD;
import eco.runtime.shape.CustomOJ;
import java.util.ArrayDeque;

/**
 * The encoder-tree walker behind {@code Bytes.Encode.encode} (the unfused path,
 * elm-kernel-cpp/src/bytes/BytesExports.cpp:122-301 and :425-441).
 *
 * <p>An encoder is the Elm {@code Bytes.Encode.Encoder} value itself: a {@link Custom} whose tag is the
 * constructor's declaration index ({@code EncoderTag}, BytesExports.cpp:126-138) and whose fields are
 * boxed (D4): {@code I8 Int}, {@code I16 Endianness Int}, {@code I32 Endianness Int}, {@code U8 Int},
 * {@code U16 Endianness Int}, {@code U32 Endianness Int}, {@code F32 Endianness Float},
 * {@code F64 Endianness Float}, {@code Seq Int (List Encoder)}, {@code Utf8 Int String},
 * {@code Bytes Bytes}. An {@code Endianness} is a nullary constructor, {@code LE} tag 0 and {@code BE}
 * tag 1 ({@code endiannessHPointerToBool}, :144-146: only tag 1 means big-endian).
 *
 * <p>{@link #size} reads only the root: a {@code Seq} or {@code Utf8} node carries its byte width in
 * field 0 (computed by elm/bytes' own {@code sequence}/{@code string}), so sizing costs nothing per
 * element, as natively. {@link #write} walks the tree in order with an explicit stack of list tails,
 * so a deeply nested sequence uses heap, not Java stack (natively the walk recurses).
 */
public final class Encoder {
    private Encoder() {}

    static final int I8 = 0;
    static final int I16 = 1;
    static final int I32 = 2;
    static final int U8 = 3;
    static final int U16 = 4;
    static final int U32 = 5;
    static final int F32 = 6;
    static final int F64 = 7;
    static final int SEQ = 8;
    static final int UTF8 = 9;
    static final int BYTES = 10;

    /** The largest array the JVM reliably allocates; a wider encoding is refused (see {@link #checkedSize}). */
    static final long JVM_MAX_BYTES = Integer.MAX_VALUE - 8;

    private static long longField(Custom c, int i) {
        return c.getLong(i);
    }

    private static double floatField(Custom c, int i) {
        return c.getDouble(i);
    }

    /** {@code endiannessHPointerToBool} (BytesExports.cpp:144-146): BE is the nullary constructor with tag 1. */
    private static boolean isBigEndian(Object endianness) {
        return endianness instanceof NullCons nc && nc.tag == 1;
    }

    /**
     * {@code encoderSize} (BytesExports.cpp:154-172): the number of bytes {@link #write} writes for the
     * node {@code node}, read from the node alone; 0 for an unknown constructor. As {@code size_t}
     * natively, a negative width field reads as a huge unsigned number (and is refused).
     */
    static long size(Object node) {
        if (!(node instanceof Custom c)) {
            return 0;
        }
        return switch (c.tag()) {
            case I8, U8 -> 1;
            case I16, U16 -> 2;
            case I32, U32, F32 -> 4;
            case F64 -> 8;
            case SEQ, UTF8 -> longField(c, 0);
            case BYTES -> ElmBytes.width(c.get(0));
            default -> 0;
        };
    }

    /**
     * {@code checkedEncodingSize} (BytesExports.cpp:392-404): natively a width over {@code UINT32_MAX}
     * prints a message and aborts. A JVM byte array holds at most about 2^31 bytes, so a width between
     * that and 4 GiB, which native can encode, is refused here the same way with the JVM limit named
     * (a documented E8 difference; no test encodes 2 GiB).
     */
    static int checkedSize(long size) {
        if (size < 0 || size > 0xFFFF_FFFFL) {
            throw tooLarge(Long.toUnsignedString(size), "the 4 GiB Bytes limit");
        }
        if (size > JVM_MAX_BYTES) {
            throw tooLarge(Long.toString(size), "the JVM's 2 GiB Bytes limit");
        }
        return (int) size;
    }

    /** {@code bytesTooLarge} (BytesExports.cpp:395-398): the message, then the process ends as {@code abort} does. */
    private static Error tooLarge(String size, String limit) {
        System.out.flush();
        DebugOutput.write("eco: Bytes.Encode: an encoding of " + size + " bytes exceeds " + limit + "\n");
        throw EcoMain.terminate(134);
    }

    /** {@code Elm_Kernel_Bytes_encode} (BytesExports.cpp:425-441): sizes the tree once, then writes it into one buffer. */
    public static Object encode(Object encoder) {
        int total = checkedSize(size(encoder));
        if (total == 0) {
            return eco.runtime.Empty.INSTANCE; // allocByteBufferBlank(0) is the empty Bytes
        }
        byte[] buf = new byte[total];
        write(encoder, buf);
        return ElmBytes.of(buf, 0, total);
    }

    /**
     * {@code writeEncoder} (BytesExports.cpp:179-301) over the whole tree rooted at {@code root}, from
     * offset 0; returns the offset after the last byte written. {@code buf} must hold {@link #size}
     * bytes. Sequence elements are written in list order.
     */
    static int write(Object root, byte[] buf) {
        if (!FAST) {
            return writeGeneric(root, buf);
        }
        // R2 prototype: the shapes elm/bytes' constructors always get are read by getfield (CustomJ: I8/U8,
        // CustomOJ: I16/I32/U16/U32, CustomOD: F32/F64, CustomJO: Seq/Utf8, CustomO: Bytes); list cells are
        // walked in place and only a nested Seq's remaining tail is pushed on an Object[] stack.
        Object[] stack = null;
        int sp = 0;
        int o = 0;
        Object node = root;
        Object rest = eco.runtime.Empty.INSTANCE;
        while (true) {
            if (node instanceof CustomOD d) {
                boolean be = d.f0 instanceof NullCons nc && nc.tag == 1;
                if (d.tag == F32) {
                    o = put32(buf, o, Float.floatToRawIntBits((float) d.f1), be);
                } else {
                    long bits = Double.doubleToRawLongBits(d.f1);
                    for (int k = 0; k < 8; k++) {
                        buf[o++] = (byte) (bits >>> (be ? 56 - 8 * k : 8 * k));
                    }
                }
            } else if (node instanceof CustomOJ j) {
                boolean be = j.f0 instanceof NullCons nc && nc.tag == 1;
                long v = j.f1;
                if (j.tag == I32 || j.tag == U32) {
                    o = put32(buf, o, (int) v, be);
                } else if (be) {
                    buf[o++] = (byte) (v >>> 8);
                    buf[o++] = (byte) v;
                } else {
                    buf[o++] = (byte) v;
                    buf[o++] = (byte) (v >>> 8);
                }
            } else if (node instanceof CustomJ u) {
                buf[o++] = (byte) u.f0;
            } else if (node instanceof CustomJO s) {
                if (s.tag == SEQ) {
                    if (rest instanceof Cons) {
                        if (stack == null) {
                            stack = new Object[8];
                        } else if (sp == stack.length) {
                            stack = java.util.Arrays.copyOf(stack, sp * 2);
                        }
                        stack[sp++] = rest;
                    }
                    rest = s.f1;
                } else {
                    o = Utf8.encodeInto(s.f1, buf, o);
                }
            } else if (node instanceof CustomO b) {
                ElmBytes.copyTo(b.f0, buf, o);
                o += ElmBytes.width(b.f0);
            } else if (node instanceof Custom) {
                o = writeOne(node, buf, o); // any other shape: the generic path for this node
            }
            // The next node: the head of the innermost unfinished list.
            while (!(rest instanceof Cons)) {
                if (sp == 0) {
                    return o;
                }
                rest = stack[--sp];
            }
            if (rest instanceof ConsO c) {
                node = c.head;
                rest = c.tail;
            } else {
                Cons c = (Cons) rest;
                node = c.head();
                rest = c.tail;
            }
        }
    }

    static final boolean FAST = !Boolean.getBoolean("r2.genericEncoder");

    /** One non-Seq node through the original generic code (a Seq here would be a shape bug). */
    private static int writeOne(Object node, byte[] buf, int o) {
        byte[] tmp = new byte[(int) size(node)];
        int n = writeGeneric(node, tmp);
        System.arraycopy(tmp, 0, buf, o, n);
        return o + n;
    }

    static int writeGeneric(Object root, byte[] buf) {
        int o = 0;
        ArrayDeque<Object> pending = new ArrayDeque<>(); // list tails still to write, innermost on top
        Object node = root;
        while (true) {
            if (node instanceof Custom c) {
                switch (c.tag()) {
                    case I8, U8 -> buf[o++] = (byte) longField(c, 0);
                    case I16, U16 -> {
                        long v = longField(c, 1);
                        if (isBigEndian(c.get(0))) {
                            buf[o++] = (byte) (v >>> 8);
                            buf[o++] = (byte) v;
                        } else {
                            buf[o++] = (byte) v;
                            buf[o++] = (byte) (v >>> 8);
                        }
                    }
                    case I32, U32 -> o = put32(buf, o, (int) longField(c, 1), isBigEndian(c.get(0)));
                    case F32 -> {
                        // static_cast<float> then the raw bits: round to nearest, NaN payload kept.
                        int bits = Float.floatToRawIntBits((float) floatField(c, 1));
                        o = put32(buf, o, bits, isBigEndian(c.get(0)));
                    }
                    case F64 -> {
                        long bits = Double.doubleToRawLongBits(floatField(c, 1));
                        boolean be = isBigEndian(c.get(0));
                        for (int k = 0; k < 8; k++) {
                            int shift = be ? 56 - 8 * k : 8 * k;
                            buf[o++] = (byte) (bits >>> shift);
                        }
                    }
                    case SEQ -> pending.push(c.get(1));
                    case UTF8 -> o = Utf8.encodeInto(c.get(1), buf, o);
                    case BYTES -> {
                        Object b = c.get(0);
                        ElmBytes.copyTo(b, buf, o);
                        o += ElmBytes.width(b);
                    }
                    default -> {
                        // An unknown constructor writes nothing (writeEncoder's switch has no default).
                    }
                }
            }
            // The next node: the head of the innermost unfinished list.
            node = null;
            while (!pending.isEmpty()) {
                Object list = pending.pop();
                if (list instanceof Cons cell) {
                    pending.push(cell.tail());
                    node = cell.head();
                    break;
                }
            }
            if (node == null) {
                return o;
            }
        }
    }

    private static int put32(byte[] buf, int o, int v, boolean bigEndian) {
        if (bigEndian) {
            buf[o] = (byte) (v >>> 24);
            buf[o + 1] = (byte) (v >>> 16);
            buf[o + 2] = (byte) (v >>> 8);
            buf[o + 3] = (byte) v;
        } else {
            buf[o] = (byte) v;
            buf[o + 1] = (byte) (v >>> 8);
            buf[o + 2] = (byte) (v >>> 16);
            buf[o + 3] = (byte) (v >>> 24);
        }
        return o + 4;
    }
}
