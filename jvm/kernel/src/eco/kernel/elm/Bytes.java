package eco.kernel.elm;

import eco.kernel.elm.bytes.DecodeFailure;
import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.elm.bytes.Encoder;
import eco.kernel.elm.bytes.Reads;
import eco.kernel.elm.bytes.Utf8;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Tuple2;

/**
 * The elm/bytes kernel ({@code Elm_Kernel_Bytes_*}), a port of
 * elm-kernel-cpp/src/bytes/BytesExports.cpp (work package A of plans/jvm-phase2-04-elm-kernels.md).
 * Under the JVM profile bytes fusion is off, so these functions carry all of {@code Bytes.Encode} and
 * {@code Bytes.Decode}: encoders are interpreted as trees and decoders run as Elm closures over the
 * primitive reads, exactly as the unfused native path does. The work is in package
 * {@code eco.kernel.elm.bytes}; this class is the binding surface (descriptors from the MLIR
 * declarations, i64 as {@code long}, f64 as {@code double}, everything else {@code Object}).
 *
 * <h2>Design decisions</h2>
 *
 * <p><b>Representation.</b> A non-empty {@code Bytes} is an {@link ElmBytes}: a final, immutable view
 * {@code (byte[], offset, length)}. Nothing writes the array after the value is published; a decoded
 * {@code Bytes.Decode.bytes} of 32 bytes or more shares its parent's array (native's
 * {@code ByteBufferSlice}), a shorter one is a copy (native's {@code MAKE_BYTEBUFFER_SLICE_MIN_LEN}).
 * The empty Bytes is {@link Empty#INSTANCE} (D4), as natively it is the Empty constant
 * ({@code alloc::emptyBytes()}, HeapHelpers.hpp:224-227): an encoding of width 0 and a zero-length
 * read both return it, and no zero-length {@code ElmBytes} exists.
 *
 * <p><b>Equality.</b> Natively {@code ==} on Bytes compares contents (Utils.cpp:610-616).
 * {@code ElmBytes.equals} does, but {@code eco.runtime.Structural.shallowEqual} does not consult it:
 * its default branch returns false for two distinct {@code ElmBytes}. That needs a one-case patch in
 * {@code Structural} (requested from the runtime owner). Empty equals only itself, which is right:
 * two empty Bytes are both Empty.
 *
 * <p><b>Debug printing.</b> Natively the typed printer looks Bytes up in the type table, where
 * elm/bytes declares {@code type Bytes = Bytes}, one nullary constructor: the empty Bytes (a constant)
 * prints as that constructor's name, {@code Bytes}, and a non-empty one reaches
 * {@code print_custom_heap}, whose object is not a Custom, so it prints {@code <internals>}
 * (RuntimeExports.cpp:4529-4557, :4112-4122). The {@code <N bytes>} branch at :4484-4492 is taken only
 * for a type with no constructors, which Bytes is not. The JVM printer's typed path already gives the
 * same two answers. The untyped printer shows {@code <N bytes>} for a ByteBuffer (:3754-3758);
 * {@code ElmBytes} implements {@code DebugRender} to give the same.
 *
 * <p><b>Encoding.</b> {@code encode} sizes the tree from its root (a {@code Seq} or {@code Utf8} node
 * carries its width, computed by elm/bytes' {@code sequence}/{@code string}), allocates once and
 * writes the tree iteratively ({@link Encoder}). Integers are truncated to 8/16/32 bits, two's
 * complement, so signed and unsigned writers share code (native {@code static_cast}). Multi-byte
 * values follow the node's {@code Endianness} ({@code BE} is null-cons tag 1; anything else is
 * little-endian). {@code F32} rounds the Float to the nearest float ({@code (float)}, as
 * {@code static_cast<float>}) and writes its raw bits; {@code F64} writes the raw double bits. Strings
 * are written as generalized UTF-8: a lone surrogate is three bytes ({@link Utf8}), and
 * {@code getStringWidth} counts the same way. An encoding wider than 4 GiB prints native's message
 * and ends with status 134 (abort); one between the JVM's array limit (2^31 - 9 bytes) and 4 GiB,
 * which native could encode, is refused the same way with the JVM limit named (E8).
 *
 * <p><b>Decoding.</b> {@code decode} applies the decoder closure to {@code (bytes, 0)} through
 * {@link Closure#apply} and wraps field b of the returned {@code Tuple2(offset, value)} in
 * {@code Just}; a result that is not a tuple is Nothing (BytesExports.cpp:470-475). Reads take the
 * Bool {@code isLE} (True = little-endian) and return {@code Tuple2(newOffset, value)}. A read past the
 * end or with a negative offset or length, malformed UTF-8 in {@code read_string}, and
 * {@code Bytes.Decode.fail} ({@code decodeFailure}) throw the singleton {@link DecodeFailure}, caught
 * only by {@code decode}, which returns Nothing; a nested {@code decode} catches only its own
 * failures. Natively pinned edge cases kept: {@code read_string 0} succeeds at any offset with no
 * bounds check; {@code read_bytes 0} is bounds-checked and gives Empty; UTF-8 decoding is strict
 * (eco's divergence from elm/bytes' lenient JavaScript). Signed reads sign-extend, unsigned reads
 * zero-extend (u32 up to 4294967295). {@code read_f32} widens the float's raw bits to a Float.
 *
 * <p><b>No recursion proportional to input.</b> The encoder walk keeps its list tails on a heap
 * stack. {@code Bytes.Decode.loop} is elm/bytes' own tail-recursive {@code loopHelp}, which the
 * compiler turns into a loop; the kernel adds no frames per step (each read returns before the next).
 *
 * <p><b>Unfused-only surface.</b> {@code write_*} build encoder nodes with native's arity
 * ({@code write_i8(value)}, BytesExports.cpp:756-794); only the compiler's encoder fusion calls them,
 * which the JVM profile turns off, so they exist for completeness. {@code elm_encoder_size} and
 * {@code elm_encoder_write_into} are targets of the {@code eco.bytes.*} fusion ops, not kernels, and
 * have no Java form.
 */
public final class Bytes {
    private Bytes() {}

    // --- Bytes ------------------------------------------------------------------------------------

    /** {@code Elm_Kernel_Bytes_width : (v) -> i64} (BytesExports.cpp:320-322). */
    public static long width(Object bytes) {
        return ElmBytes.width(bytes);
    }

    /**
     * {@code Elm_Kernel_Bytes_getHostEndianness : (v, v) -> v} (BytesExports.cpp:327-333): a Task that
     * succeeds with {@code le}. The JVM's byte order is not observable to Elm code and eco assumes a
     * little-endian host (BytesExports.cpp:44-45); test/elm-conformance BytesHostEndiannessTest pins LE.
     */
    public static Object getHostEndianness(Object le, Object be) {
        return Scheduler.succeed(le);
    }

    // --- Encode -----------------------------------------------------------------------------------

    /** {@code Elm_Kernel_Bytes_getStringWidth : (v) -> i64} (BytesExports.cpp:335-390). */
    public static long getStringWidth(Object str) {
        return Utf8.width(str);
    }

    /** {@code Elm_Kernel_Bytes_encode : (v) -> v} (BytesExports.cpp:425-441). */
    public static Object encode(Object encoder) {
        return Encoder.encode(encoder);
    }

    /** {@code Elm_Kernel_Bytes_write_i8 : (i64) -> v} (:756): the node {@code I8 value}. */
    public static Object write_i8(long value) {
        return new Custom(0, new Object[] {value});
    }

    /** {@code Elm_Kernel_Bytes_write_i16 : (v, i64) -> v} (:760): {@code I16 endianness value}. */
    public static Object write_i16(Object endianness, long value) {
        return new Custom(1, new Object[] {endianness, value});
    }

    /** {@code Elm_Kernel_Bytes_write_i32 : (v, i64) -> v} (:764): {@code I32 endianness value}. */
    public static Object write_i32(Object endianness, long value) {
        return new Custom(2, new Object[] {endianness, value});
    }

    /** {@code Elm_Kernel_Bytes_write_u8 : (i64) -> v} (:768): {@code U8 value}. */
    public static Object write_u8(long value) {
        return new Custom(3, new Object[] {value});
    }

    /** {@code Elm_Kernel_Bytes_write_u16 : (v, i64) -> v} (:772): {@code U16 endianness value}. */
    public static Object write_u16(Object endianness, long value) {
        return new Custom(4, new Object[] {endianness, value});
    }

    /** {@code Elm_Kernel_Bytes_write_u32 : (v, i64) -> v} (:776): {@code U32 endianness value}. */
    public static Object write_u32(Object endianness, long value) {
        return new Custom(5, new Object[] {endianness, value});
    }

    /** {@code Elm_Kernel_Bytes_write_f32 : (v, f64) -> v} (:780): {@code F32 endianness value}. */
    public static Object write_f32(Object endianness, double value) {
        return new Custom(6, new Object[] {endianness, value});
    }

    /** {@code Elm_Kernel_Bytes_write_f64 : (v, f64) -> v} (:784): {@code F64 endianness value}. */
    public static Object write_f64(Object endianness, double value) {
        return new Custom(7, new Object[] {endianness, value});
    }

    /** {@code Elm_Kernel_Bytes_write_bytes : (v) -> v} (:788): {@code Bytes bytes}. */
    public static Object write_bytes(Object bytes) {
        return new Custom(10, new Object[] {bytes});
    }

    /** {@code Elm_Kernel_Bytes_write_string : (v) -> v} (:792, {@code makeEncoderUtf8}): {@code Utf8 width str}. */
    public static Object write_string(Object str) {
        return new Custom(9, new Object[] {Utf8.width(str), str});
    }

    // --- Decode -----------------------------------------------------------------------------------

    /**
     * {@code Elm_Kernel_Bytes_decode : (v, v) -> v} (BytesExports.cpp:443-497): runs {@code decoder}
     * on {@code (bytes, 0)}; Just the value, or Nothing when a read failed.
     */
    public static Object decode(Object decoder, Object bytes) {
        Object result;
        try {
            result = Closure.apply2(decoder, bytes, 0L);
        } catch (DecodeFailure failed) {
            return Empty.INSTANCE;
        }
        if (!(result instanceof Tuple2 t)) {
            return Empty.INSTANCE;
        }
        return new Custom(0, new Object[] {t.b});
    }

    /**
     * {@code Elm_Kernel_Bytes_decodeFailure} (BytesExports.cpp:499-501), {@code Bytes.Decode.fail}.
     * Natively declared with no parameters; the compiler declares it as the decoder it stands for,
     * {@code (v, i64) -> v}, and calls it with the buffer and offset. Never returns.
     */
    public static Object decodeFailure(Object bytes, long offset) {
        throw DecodeFailure.INSTANCE;
    }

    /** {@code Elm_Kernel_Bytes_read_i8 : (v, i64) -> v} (:517). */
    public static Object read_i8(Object bytes, long offset) {
        return Reads.i8(bytes, offset);
    }

    /** {@code Elm_Kernel_Bytes_read_u8 : (v, i64) -> v} (:524). */
    public static Object read_u8(Object bytes, long offset) {
        return Reads.u8(bytes, offset);
    }

    /** {@code Elm_Kernel_Bytes_read_i16 : (v, v, i64) -> v} (:532). */
    public static Object read_i16(Object isLE, Object bytes, long offset) {
        return Reads.i16(isLE, bytes, offset);
    }

    /** {@code Elm_Kernel_Bytes_read_i32 : (v, v, i64) -> v} (:543). */
    public static Object read_i32(Object isLE, Object bytes, long offset) {
        return Reads.i32(isLE, bytes, offset);
    }

    /** {@code Elm_Kernel_Bytes_read_u16 : (v, v, i64) -> v} (:554). */
    public static Object read_u16(Object isLE, Object bytes, long offset) {
        return Reads.u16(isLE, bytes, offset);
    }

    /** {@code Elm_Kernel_Bytes_read_u32 : (v, v, i64) -> v} (:564). */
    public static Object read_u32(Object isLE, Object bytes, long offset) {
        return Reads.u32(isLE, bytes, offset);
    }

    /** {@code Elm_Kernel_Bytes_read_f32 : (v, v, i64) -> v} (:574). */
    public static Object read_f32(Object isLE, Object bytes, long offset) {
        return Reads.f32(isLE, bytes, offset);
    }

    /** {@code Elm_Kernel_Bytes_read_f64 : (v, v, i64) -> v} (:586). */
    public static Object read_f64(Object isLE, Object bytes, long offset) {
        return Reads.f64(isLE, bytes, offset);
    }

    /** {@code Elm_Kernel_Bytes_read_bytes : (i64, v, i64) -> v} (:598). */
    public static Object read_bytes(long length, Object bytes, long offset) {
        return Reads.bytes(length, bytes, offset);
    }

    /** {@code Elm_Kernel_Bytes_read_string : (i64, v, i64) -> v} (:609). */
    public static Object read_string(long length, Object bytes, long offset) {
        return Reads.string(length, bytes, offset);
    }
}
