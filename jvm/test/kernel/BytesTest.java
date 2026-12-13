package kernel;

import static kernel.support.KT.*;

import eco.kernel.elm.Bytes;
import eco.kernel.elm.bytes.DecodeFailure;
import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.platform.Task;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.NullCons;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import kernel.support.BytesBuild;
import kernel.support.KT;

/**
 * eco.kernel.elm.Bytes (work package A of plans/jvm-phase2-04-elm-kernels.md). Cases mined from the
 * {@code -- CHECK:} lines of test/elm-bytes and test/eco-elm-bytes, plus the native edge cases of
 * elm-kernel-cpp/src/bytes/BytesExports.cpp (bounds, strict UTF-8, generalized UTF-8 widths, the empty
 * Bytes as Empty, zero-length reads). Encoders are built as the Elm {@code Encoder} constructors
 * ({@link BytesBuild}); decoders are Java closures over the read kernels.
 */
public final class BytesTest {
    private BytesTest() {}

    static final Object LE = NullCons.of(0);
    static final Object BE = NullCons.of(1);

    /** The bytes of a Bytes value as unsigned ints, for messages and comparisons. */
    static String hex(Object bytes) {
        StringBuilder sb = new StringBuilder("[");
        for (int k = 0; k < ElmBytes.width(bytes); k++) {
            if (k > 0) {
                sb.append(' ');
            }
            sb.append(String.format("%02x", ElmBytes.byteAt(bytes, k)));
        }
        return sb.append(']').toString();
    }

    static Object enc(Object encoder) {
        return Bytes.encode(encoder);
    }

    /** The decoder {@code \b o -> read b o}. */
    static Object dec(Closure.Fn2 read) {
        return Closure.ofFn2(read);
    }

    static long off(Object o) {
        return ((Long) o).longValue();
    }

    /** {@code Bytes.Decode.decode d b}, shown: {@code Nothing} or {@code Just <value>}. */
    static String decodeShow(Object decoder, Object bytes) {
        Object r = Bytes.decode(decoder, bytes);
        if (r == Empty.INSTANCE) {
            return "Nothing";
        }
        Object v = ((Custom) r).get(0);
        return "Just " + (v instanceof ElmBytes ? hex(v) : show(v));
    }

    public static void main(String[] args) {
        KT t = KT.start("BytesTest");
        encoding(t);
        strings(t);
        reads(t);
        decoding(t);
        emptyAndSlices(t);
        writeNodes(t);
        t.done();
    }

    static void encoding(KT t) {
        // EncodeUnsignedInt16BETest: 2 / EncodeUnsignedInt16LETest: 2.
        Object be = enc(BytesBuild.u16(BE, 0x1234));
        t.eq("u16 BE width", 2L, Bytes.width(be));
        t.eq("u16 BE bytes", "[12 34]", hex(be));
        t.eq("u16 LE bytes", "[34 12]", hex(enc(BytesBuild.u16(LE, 0x1234))));
        t.eq("u32 BE bytes", "[12 34 56 78]", hex(enc(BytesBuild.u32(BE, 0x12345678))));
        t.eq("u32 LE bytes", "[78 56 34 12]", hex(enc(BytesBuild.u32(LE, 0x12345678))));
        t.eq("i32 BE -100000", "[ff fe 79 60]", hex(enc(BytesBuild.i32(BE, -100000))));
        t.eq("i16 BE -1000", "[fc 18]", hex(enc(BytesBuild.i16(BE, -1000))));
        t.eq("i8 -42", "[d6]", hex(enc(BytesBuild.i8(-42))));
        // EncodeUnsignedInt8MaxTest / ZeroTest: 1; values truncate to the width (static_cast).
        t.eq("u8 255", "[ff]", hex(enc(BytesBuild.u8(255))));
        t.eq("u8 0", "[00]", hex(enc(BytesBuild.u8(0))));
        t.eq("u8 256 truncates", "[00]", hex(enc(BytesBuild.u8(256))));
        t.eq("u16 0x12345 truncates", "[23 45]", hex(enc(BytesBuild.u16(BE, 0x12345))));
        t.eq("u32 2^32+1 truncates", "[01 00 00 00]", hex(enc(BytesBuild.u32(LE, 0x1_0000_0001L))));
        // EncodeFloat32BETest / LETest: 4; EncodeFloat64BETest: 8.
        t.eq("f32 BE 3.14", "[40 48 f5 c3]", hex(enc(BytesBuild.f32(BE, 3.14))));
        t.eq("f32 LE 3.14", "[c3 f5 48 40]", hex(enc(BytesBuild.f32(LE, 3.14))));
        t.eq("f64 BE pi", "[40 09 21 fb 54 44 2d 18]", hex(enc(BytesBuild.f64(BE, Math.PI))));
        t.eq("f64 LE pi", "[18 2d 44 54 fb 21 09 40]", hex(enc(BytesBuild.f64(LE, Math.PI))));
        t.eq("f32 -0", "[80 00 00 00]", hex(enc(BytesBuild.f32(BE, -0.0))));
        t.eq("f32 inf", "[7f 80 00 00]", hex(enc(BytesBuild.f32(BE, Double.POSITIVE_INFINITY))));
        t.eq("f32 1e300 overflows to inf", "[7f 80 00 00]", hex(enc(BytesBuild.f32(BE, 1e300))));
        // EncodeSequenceTest: 7; EncodeNestedSequenceTest: 6; EncodeSequenceEmptyTest: 0.
        Object seq = BytesBuild.seq(BytesBuild.u8(1), BytesBuild.u16(BE, 0x0203), BytesBuild.u32(BE, 0x04050607));
        t.eq("sequence", "[01 02 03 04 05 06 07]", hex(enc(seq)));
        Object nested = BytesBuild.seq(BytesBuild.seq(BytesBuild.u8(1), BytesBuild.u8(2)), BytesBuild.seq(),
                BytesBuild.seq(BytesBuild.seq(BytesBuild.u16(LE, 0x0403)), BytesBuild.u16(BE, 0x0506)));
        t.eq("nested sequence in order", "[01 02 03 04 05 06]", hex(enc(nested)));
        t.same("empty sequence is the empty Bytes", Empty.INSTANCE, enc(BytesBuild.seq()));
        // EncodeLargeSequenceTest: 100.
        Object[] hundred = new Object[100];
        for (int k = 0; k < 100; k++) {
            hundred[k] = BytesBuild.u8(k);
        }
        Object big = enc(BytesBuild.seq(hundred));
        t.eq("100 u8", 100L, Bytes.width(big));
        t.eq("100 u8 last", 99, ElmBytes.byteAt(big, 99));
        // A sequence nested 200,000 deep (a left fold of `sequence [acc, x]`): no Java recursion.
        Object deep = BytesBuild.seq();
        for (int k = 0; k < 200_000; k++) {
            deep = BytesBuild.seq(deep, BytesBuild.u8(k));
        }
        Object deepBytes = enc(deep);
        t.eq("deep nesting width", 200_000L, Bytes.width(deepBytes));
        t.eq("deep nesting order", 0x3f, ElmBytes.byteAt(deepBytes, 199_999)); // 199999 & 0xff
        // EncodeBytesTest: 4: a Bytes node copies the bytes (an Empty node writes nothing).
        Object four = enc(BytesBuild.u32(BE, 0xDEADBEEFL));
        t.eq("bytes node", "[de ad be ef 01]",
                hex(enc(BytesBuild.seq(BytesBuild.bytes(four), BytesBuild.bytes(Empty.INSTANCE), BytesBuild.u8(1)))));
        // An unknown constructor has width 0 and writes nothing.
        t.same("unknown ctor", Empty.INSTANCE, enc(Shapes.custom(42, 1L)));
    }

    static void strings(KT t) {
        // getStringWidth's documented examples (elm/bytes Encode.elm:239-242).
        t.eq("width $20", 3L, Bytes.getStringWidth(s("$20")));
        t.eq("width £20", 4L, Bytes.getStringWidth(s("£20")));
        t.eq("width €20", 5L, Bytes.getStringWidth(s("€20")));
        t.eq("width bread", 5L, Bytes.getStringWidth(s("bread")));
        t.eq("width empty", 0L, Bytes.getStringWidth(Empty.INSTANCE));
        t.eq("width astral", 4L, Bytes.getStringWidth(s("😀")));
        // Generalized UTF-8: a lone surrogate counts and is written as 3 bytes.
        t.eq("width lone high", 3L, Bytes.getStringWidth(s("\uD800")));
        t.eq("width lone low", 3L, Bytes.getStringWidth(s("\uDC00")));
        t.eq("width low-high", 6L, Bytes.getStringWidth(s("\uDC00\uD800")));
        t.eq("width high then ascii", 4L, Bytes.getStringWidth(s("\uD800a")));
        // EncodeStringTest: 5; EncodeStringUnicodeTest: 6; EncodeStringEmptyTest: 0.
        t.eq("encode hello", "[68 65 6c 6c 6f]", hex(enc(BytesBuild.string("hello"))));
        t.eq("encode é€", "[c3 a9 e2 82 ac]", hex(enc(BytesBuild.string("é€"))));
        t.eq("encode astral", "[f0 9f 98 80]", hex(enc(BytesBuild.string("😀"))));
        t.eq("encode lone high", "[ed a0 80 61]", hex(enc(BytesBuild.string("\uD800a"))));
        t.eq("encode lone low", "[ed b0 80]", hex(enc(BytesBuild.string("\uDC00"))));
        t.eq("encode U+FFFF", "[ef bf bf]", hex(enc(BytesBuild.string("￿"))));
        t.same("encode empty", Empty.INSTANCE, enc(BytesBuild.string("")));
        t.eq("write_string node", "[c2 a3 32 30]", hex(enc(Bytes.write_string(s("£20")))));
    }

    static void reads(KT t) {
        Object b = BytesBuild.raw(0x12, 0x34, 0x56, 0x78, 0xFF, 0xFE, 0xFD, 0xFC);
        // DecodeUnsignedInt16BETest: 4660 / LETest: 4660 (from the encoded order).
        t.shows("u16 BE", "(2,4660)", Bytes.read_u16(Boolean.FALSE, b, 0));
        t.shows("u16 LE", "(2,13330)", Bytes.read_u16(Boolean.TRUE, b, 0));
        t.shows("u32 BE", "(4,305419896)", Bytes.read_u32(Boolean.FALSE, b, 0));
        t.shows("u32 LE", "(4,2018915346)", Bytes.read_u32(Boolean.TRUE, b, 0));
        t.shows("u32 BE high bit", "(8,4294901244)", Bytes.read_u32(Boolean.FALSE, b, 4));
        t.shows("i32 BE high bit", "(8,-66052)", Bytes.read_i32(Boolean.FALSE, b, 4));
        t.shows("i16 LE", "(6,-257)", Bytes.read_i16(Boolean.TRUE, b, 4));
        t.shows("i8", "(5,-1)", Bytes.read_i8(b, 4));
        t.shows("u8", "(5,255)", Bytes.read_u8(b, 4));
        t.shows("u8 at 7", "(8,252)", Bytes.read_u8(b, 7));
        // DecodeSignedInt8Test: -42; DecodeSignedInt16BETest: -1000; DecodeSignedInt32BETest: -100000.
        t.shows("i8 -42", "(1,-42)", Bytes.read_i8(enc(BytesBuild.i8(-42)), 0));
        t.shows("i16 BE -1000", "(2,-1000)", Bytes.read_i16(Boolean.FALSE, enc(BytesBuild.i16(BE, -1000)), 0));
        t.shows("i32 BE -100000", "(4,-100000)", Bytes.read_i32(Boolean.FALSE, enc(BytesBuild.i32(BE, -100000)), 0));
        t.shows("u32 max", "(4,4294967295)", Bytes.read_u32(Boolean.TRUE, enc(BytesBuild.u32(LE, 4294967295L)), 0));
        // DecodeFloat64BETest: 3.141592653589793; DecodeFloat32BETest reads 3.14 as a float.
        t.shows("f64 BE pi", "(8,3.141592653589793f)", Bytes.read_f64(Boolean.FALSE, enc(BytesBuild.f64(BE, Math.PI)), 0));
        t.shows("f64 LE 0.5", "(8,0.5f)", Bytes.read_f64(Boolean.TRUE, enc(BytesBuild.f64(LE, 0.5)), 0));
        t.shows("f32 BE 3.14", "(4,3.140000104904175f)", Bytes.read_f32(Boolean.FALSE, enc(BytesBuild.f32(BE, 3.14)), 0));
        t.shows("f32 LE 1.5", "(4,1.5f)", Bytes.read_f32(Boolean.TRUE, enc(BytesBuild.f32(LE, 1.5)), 0));
        Object nan = ((Tuple2) Bytes.read_f32(Boolean.FALSE, BytesBuild.raw(0x7f, 0xc0, 0, 0), 0)).get(1);
        t.ok("f32 NaN", Double.isNaN((Double) nan));
        // Bounds: past the end, negative offset, huge offset.
        Object two = BytesBuild.raw(1, 2);
        t.throwsA("u32 past end", DecodeFailure.class, () -> Bytes.read_u32(Boolean.TRUE, two, 0));
        t.throwsA("u16 at 1 of 2", DecodeFailure.class, () -> Bytes.read_u16(Boolean.TRUE, two, 1));
        t.throwsA("u8 at 2 of 2", DecodeFailure.class, () -> Bytes.read_u8(two, 2));
        t.throwsA("u8 negative offset", DecodeFailure.class, () -> Bytes.read_u8(two, -1));
        t.throwsA("u8 huge offset", DecodeFailure.class, () -> Bytes.read_u8(two, Long.MAX_VALUE));
        t.throwsA("u8 of empty", DecodeFailure.class, () -> Bytes.read_u8(Empty.INSTANCE, 0));
        t.throwsA("f64 past end", DecodeFailure.class, () -> Bytes.read_f64(Boolean.TRUE, b, 1));
        t.shows("u16 at 0 of 2", "(2,513)", Bytes.read_u16(Boolean.TRUE, two, 0));
        // DecodeNegativeLengthTest (elm-bytes): bytes -1 and string -1 fail; huge lengths fail.
        t.throwsA("bytes -1", DecodeFailure.class, () -> Bytes.read_bytes(-1, two, 0));
        t.throwsA("bytes huge", DecodeFailure.class, () -> Bytes.read_bytes(Long.MAX_VALUE, two, 1));
        t.throwsA("bytes 3 of 2", DecodeFailure.class, () -> Bytes.read_bytes(3, two, 0));
        t.throwsA("string -1", DecodeFailure.class, () -> Bytes.read_string(-1, two, 0));
        t.throwsA("string past end", DecodeFailure.class, () -> Bytes.read_string(3, two, 0));
        // read_string 0 succeeds at any offset with no bounds check (BytesExports.cpp:612-614).
        t.shows("string 0 past end", "(99,<>)", Bytes.read_string(0, two, 99));
        t.shows("string 0 negative offset", "(-5,<>)", Bytes.read_string(0, two, -5));
        t.same("string 0 is Empty", Empty.INSTANCE, ((Tuple2) Bytes.read_string(0, Empty.INSTANCE, 0)).get(1));
        // read_bytes 0 is bounds-checked, and gives the empty Bytes.
        t.same("bytes 0 is Empty", Empty.INSTANCE, ((Tuple2) Bytes.read_bytes(0, two, 2)).get(1));
        t.throwsA("bytes 0 past end", DecodeFailure.class, () -> Bytes.read_bytes(0, two, 3));
        // Strict UTF-8 (DecodeStringTest: "hello"; NonAscii; Astral; eco-divergence strict cases).
        Object hello = enc(BytesBuild.string("hello"));
        t.shows("string hello", "(5,\"hello\")", Bytes.read_string(5, hello, 0));
        t.shows("string ell", "(4,\"ell\")", Bytes.read_string(3, hello, 1));
        Object uni = enc(BytesBuild.string("aé€😀"));
        t.shows("string unicode", "(10,\"aé€😀\")", Bytes.read_string(10, uni, 0));
        t.throwsA("string cut astral", DecodeFailure.class, () -> Bytes.read_string(8, uni, 0));
        t.throwsA("string from continuation", DecodeFailure.class, () -> Bytes.read_string(2, uni, 2));
        String[][] bad = {
            {"overlong C0 80", "c0 80"}, {"overlong C1 BF", "c1 bf"}, {"overlong E0 80 80", "e0 80 80"},
            {"overlong F0 80 80 80", "f0 80 80 80"}, {"surrogate ED A0 80", "ed a0 80"},
            {"surrogate ED BF BF", "ed bf bf"}, {"above 10FFFF", "f4 90 80 80"}, {"F5 lead", "f5 80 80 80"},
            {"F8 lead", "f8 80 80 80 80"}, {"stray continuation", "80"}, {"truncated 2", "c3"},
            {"truncated 3", "e2 82"}, {"truncated 4", "f0 9f 98"}, {"bad continuation", "c3 41"},
            {"FF", "ff"},
        };
        for (String[] c : bad) {
            Object bb = BytesBuild.hex(c[1]);
            t.throwsA("strict: " + c[0], DecodeFailure.class, () -> Bytes.read_string(ElmBytes.width(bb), bb, 0));
        }
        String[][] good = {
            {"U+0080", "c2 80", "\u0080"}, {"U+07FF", "df bf", "߿"}, {"U+0800", "e0 a0 80", "ࠀ"},
            {"U+D7FF", "ed 9f bf", "퟿"}, {"U+E000", "ee 80 80", ""}, {"U+FFFF", "ef bf bf", "￿"},
            {"U+10000", "f0 90 80 80", "𐀀"}, {"U+10FFFF", "f4 8f bf bf", "􏿿"},
            {"NUL", "00", "\0"},
        };
        for (String[] c : good) {
            Object bb = BytesBuild.hex(c[1]);
            Object got = ((Tuple2) Bytes.read_string(ElmBytes.width(bb), bb, 0)).get(1);
            t.eq("strict ok: " + c[0], c[2], got);
        }
    }

    static void decoding(KT t) {
        Object u8 = dec((b, o) -> Bytes.read_u8(b, off(o)));
        Object u16be = dec((b, o) -> Bytes.read_u16(Boolean.FALSE, b, off(o)));
        Object failD = Closure.ofFn2((b, o) -> Bytes.decodeFailure(b, off(o)));
        Object one = enc(BytesBuild.u8(42));
        // DecodeUnsignedInt8Test: 42; DecodeSucceedTest: 42.
        t.eq("decode u8", "Just 42", decodeShow(u8, one));
        t.eq("decode succeed", "Just 42", decodeShow(dec((b, o) -> Shapes.tuple2(o, 42L)), Empty.INSTANCE));
        // DecodeInsufficientBytesTest: u16 of one byte is Nothing; DecodeFailTest: "Nothing".
        t.eq("decode short", "Nothing", decodeShow(u16be, one));
        t.eq("decode fail", "Nothing", decodeShow(failD, one));
        t.eq("decode u8 of empty", "Nothing", decodeShow(u8, Empty.INSTANCE));
        // DecodeEmptyBytesTest: succeed on the empty Bytes.
        t.eq("decode succeed on empty", "Just <>", decodeShow(dec((b, o) -> Shapes.tuple2(o, Empty.INSTANCE)), Empty.INSTANCE));
        // A failure deep in a chain (map2 of u8 then u16 over 2 bytes) is Nothing.
        Object map2 = dec((b, o) -> {
            Tuple2 a = (Tuple2) Closure.apply2(u8, b, o);
            Tuple2 c = (Tuple2) Closure.apply2(u16be, b, a.get(0));
            return Shapes.tuple2(c.get(0), (Long) a.get(1) + (Long) c.get(1));
        });
        t.eq("map2 short", "Nothing", decodeShow(map2, BytesBuild.raw(1, 2)));
        t.eq("map2 ok", "Just 516", decodeShow(map2, BytesBuild.raw(1, 2, 3)));
        // A decode nested in a decoder catches only its own failure.
        Object nested = dec((b, o) -> {
            Object inner = Bytes.decode(u16be, BytesBuild.raw(7));
            return Shapes.tuple2(o, inner == Empty.INSTANCE ? "inner-nothing" : "inner-just");
        });
        t.eq("nested decode", "Just \"inner-nothing\"", decodeShow(nested, Empty.INSTANCE));
        // A decoder given as a partial application of a 3-argument function (read_u16 isLE).
        Object curried = Closure.apply1(Closure.ofFn3((le, b, o) -> Bytes.read_u16(le, b, off(o))), Boolean.TRUE);
        t.eq("partial application decoder", "Just 513", decodeShow(curried, BytesBuild.raw(1, 2)));
        // A result that is not a tuple is Nothing (BytesExports.cpp:470-475).
        t.eq("non-tuple result", "Nothing", decodeShow(dec((b, o) -> Empty.INSTANCE), one));
        // Bytes.Decode.loop shape: 100,000 steps of a Java loop over reads, no recursion.
        Object many = enc(BytesBuild.seq(repeat(BytesBuild.u8(1), 100_000)));
        Object sum = dec((b, o) -> {
            long at = off(o);
            long total = 0;
            for (int k = 0; k < 100_000; k++) {
                Tuple2 r = (Tuple2) Closure.apply2(u8, b, at);
                at = (Long) r.get(0);
                total += (Long) r.get(1);
            }
            return Shapes.tuple2(at, total);
        });
        t.eq("loop of reads", "Just 100000", decodeShow(sum, many));
        // getHostEndianness: Task.succeed LE (elm-conformance BytesHostEndiannessTest).
        Object task = Bytes.getHostEndianness(LE, BE);
        t.ok("host endianness is a succeeded task of LE", task instanceof Task tk && tk.ctor == Task.SUCCEED && tk.value() == LE);
    }

    static void emptyAndSlices(KT t) {
        // The empty Bytes is the Empty constant: width 0, equal to itself only.
        t.eq("width Empty", 0L, Bytes.width(Empty.INSTANCE));
        Object parent = enc(BytesBuild.seq(repeat(BytesBuild.u16(BE, 0x0102), 20))); // 40 bytes
        t.eq("slice_width: 40 (parent)", 40L, Bytes.width(parent));
        // read_bytes of 32 bytes or more shares the parent (a slice); fewer is a copy. Both read alike.
        Tuple2 bigSlice = (Tuple2) Bytes.read_bytes(36, parent, 2);
        t.eq("big slice width", 36L, Bytes.width(bigSlice.get(1)));
        t.shows("big slice u32", "(4,16908546)", Bytes.read_u32(Boolean.FALSE, bigSlice.get(1), 0));
        Tuple2 sliceOfSlice = (Tuple2) Bytes.read_bytes(33, bigSlice.get(1), 1);
        t.shows("slice of slice u16", "(2,513)", Bytes.read_u16(Boolean.FALSE, sliceOfSlice.get(1), 0));
        Tuple2 small = (Tuple2) Bytes.read_bytes(3, parent, 1);
        t.eq("small slice", "[02 01 02]", hex(small.get(1)));
        t.shows("slice_u8: 1", "(1,1)", Bytes.read_u8(((Tuple2) Bytes.read_bytes(4, parent, 0)).get(1), 0));
        // Content equality (Utils.cpp:610-616): a slice equals a fresh encoding of the same bytes.
        Object again = enc(BytesBuild.seq(repeat(BytesBuild.u16(BE, 0x0102), 18)));
        t.ok("slice equals fresh encoding", bigSlice.get(1).equals(again));
        t.ok("different contents differ", !bigSlice.get(1).equals(sliceOfSlice.get(1)));
        t.eq("hashCode follows content", again.hashCode(), bigSlice.get(1).hashCode());
        // Encoding a slice copies its bytes (EncodeBytesTest over a slice).
        Object reencoded = enc(BytesBuild.seq(BytesBuild.bytes(((Tuple2) Bytes.read_bytes(33, parent, 0)).get(1))));
        t.eq("encode a slice: width", 33L, Bytes.width(reencoded));
        t.eq("encode a slice: last byte", 1, ElmBytes.byteAt(reencoded, 32));
        // The untyped printer's text (RuntimeExports.cpp:3754-3758).
        t.eq("debug render", "<40 bytes>", ((ElmBytes) parent).debugRender());
        // The other kernels' API.
        t.same("wrap empty", Empty.INSTANCE, ElmBytes.wrap(new byte[0]));
        t.eq("copyOf", "[02 03]", hex(ElmBytes.copyOf(new byte[] {1, 2, 3}, 1, 2)));
        t.eq("toByteArray", 2, ElmBytes.toByteArray(ElmBytes.wrap(new byte[] {9, 8})).length);
    }

    static void writeNodes(KT t) {
        // The write_* nodes have the Elm constructors' layout, so encode reads them as Elm-built nodes.
        Object tree = BytesBuild.seq(Bytes.write_i8(-1), Bytes.write_u8(2), Bytes.write_i16(BE, -2),
                Bytes.write_u16(LE, 0x0304), Bytes.write_i32(BE, -3), Bytes.write_u32(LE, 0x05060708L),
                Bytes.write_f32(BE, 1.0), Bytes.write_f64(LE, 1.0), Bytes.write_bytes(BytesBuild.raw(0xAA)),
                Bytes.write_string(s("é")));
        t.eq("write nodes", "[ff 02 ff fe 04 03 ff ff ff fd 08 07 06 05 3f 80 00 00 00 00 00 00 00 00 f0 3f aa c3 a9]",
                hex(enc(tree)));
    }

    static Object[] repeat(Object x, int n) {
        Object[] a = new Object[n];
        java.util.Arrays.fill(a, x);
        return a;
    }
}
