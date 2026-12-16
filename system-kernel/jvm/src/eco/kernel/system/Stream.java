package eco.kernel.system;

import eco.kernel.system.io.stream.StreamKernels;
import eco.runtime.platform.KSlot;

/**
 * The {@code Eco.Kernel.Stream} kernels of eco/system (system-kernel/src/eco-system/Stream/
 * StreamExports.cpp). Symbol {@code Eco_Kernel_Stream_<name>} binds to the method {@code <name>} here; the
 * descriptors follow the MLIR declarations (i64 → long, f64 → double, i32 → int, everything else Object). Each
 * kernel but the two pure conversions returns a Task; the work is in {@code eco.kernel.system.io.stream}.
 *
 * <p>The typed variants ({@code _Int}, {@code _Float}, {@code _Char}) take the value raw, as the compiler
 * passes it, and keep it raw: a written value and a custom transform's state are slots (a word plus a kind,
 * {@link KSlot}), as natively the queues keep them (HEAP_046), so a stream of Int carries longs.
 */
public final class Stream {
    private Stream() {}

    /** {@code identity : Int -> Int -> Task Never Int}. */
    public static Object identity(long readCap, long writeCap) {
        return StreamKernels.identity(readCap, writeCap);
    }

    /** {@code custom : (s -> a -> ( Int, s, ( List b, String ) )) -> s -> Int -> Int -> Task Never Int}. */
    public static Object custom(Object action, Object state, long readCap, long writeCap) {
        return StreamKernels.custom(action, new KSlot().set(state), readCap, writeCap);
    }

    public static Object custom_Int(Object action, long state, long readCap, long writeCap) {
        return StreamKernels.custom(action, new KSlot().setJ(state), readCap, writeCap);
    }

    public static Object custom_Float(Object action, double state, long readCap, long writeCap) {
        return StreamKernels.custom(action, new KSlot().setD(state), readCap, writeCap);
    }

    public static Object custom_Char(Object action, int state, long readCap, long writeCap) {
        return StreamKernels.custom(action, new KSlot().setC(state), readCap, writeCap);
    }

    /** {@code textEncoder : Task Never Int}. */
    public static Object textEncoder() {
        return StreamKernels.textEncoder();
    }

    /** {@code textDecoder : Task Never Int}. */
    public static Object textDecoder() {
        return StreamKernels.textDecoder();
    }

    /** {@code compressor : Int -> Task Never Int} (0 gzip, 1 deflate, 2 raw deflate). */
    public static Object compressor(long algorithm) {
        return StreamKernels.compressor(algorithm);
    }

    /** {@code decompressor : Int -> Task Never Int}. */
    public static Object decompressor(long algorithm) {
        return StreamKernels.decompressor(algorithm);
    }

    /** {@code pipeThrough : Int -> Int -> Task SErr ()} (transformation, readable). */
    public static Object pipeThrough(long transformation, long readable) {
        return StreamKernels.pipeThrough(transformation, readable);
    }

    /** {@code pipeTo : Int -> Int -> Task SErr ()} (writable, readable). */
    public static Object pipeTo(long writable, long readable) {
        return StreamKernels.pipeTo(writable, readable);
    }

    /** {@code read : Int -> Task SErr a}: the unread {@code readLine} carry first. */
    public static Object read(long id) {
        return StreamKernels.read(id, true);
    }

    /** {@code readChunk : Int -> Task SErr Bytes}: ignores the carry. */
    public static Object readChunk(long id) {
        return StreamKernels.read(id, false);
    }

    /** {@code carryLine : Bool -> Int -> Task Never (Maybe Bytes)}. */
    public static Object carryLine(Object atEnd, long id) {
        return StreamKernels.carryLine(atEnd == Boolean.TRUE, id);
    }

    /** {@code carryAppend : Bytes -> Int -> Task Never ()}. */
    public static Object carryAppend(Object bytes, long id) {
        return StreamKernels.carryAppend(bytes, id);
    }

    /** {@code write : a -> Int -> Task SErr ()}: completes once the value has been passed on. */
    public static Object write(Object value, long id) {
        return StreamKernels.write(new KSlot().set(value), id, false);
    }

    public static Object write_Int(long value, long id) {
        return StreamKernels.write(new KSlot().setJ(value), id, false);
    }

    public static Object write_Float(double value, long id) {
        return StreamKernels.write(new KSlot().setD(value), id, false);
    }

    public static Object write_Char(int value, long id) {
        return StreamKernels.write(new KSlot().setC(value), id, false);
    }

    /** {@code enqueue : a -> Int -> Task SErr ()}: completes once the value has been accepted. */
    public static Object enqueue(Object value, long id) {
        return StreamKernels.write(new KSlot().set(value), id, true);
    }

    public static Object enqueue_Int(long value, long id) {
        return StreamKernels.write(new KSlot().setJ(value), id, true);
    }

    public static Object enqueue_Float(double value, long id) {
        return StreamKernels.write(new KSlot().setD(value), id, true);
    }

    public static Object enqueue_Char(int value, long id) {
        return StreamKernels.write(new KSlot().setC(value), id, true);
    }

    /** {@code closeWritable : Int -> Task SErr ()}. */
    public static Object closeWritable(long id) {
        return StreamKernels.closeWritable(id);
    }

    /** {@code cancelReadable : String -> Int -> Task SErr ()}. */
    public static Object cancelReadable(Object reason, long id) {
        return StreamKernels.cancelReadable(reason, id);
    }

    /** {@code cancelWritable : String -> Int -> Task SErr ()}. */
    public static Object cancelWritable(Object reason, long id) {
        return StreamKernels.cancelWritable(reason, id);
    }

    /** {@code utf8ToString : Bytes -> Maybe String}: Nothing unless strictly valid UTF-8. Pure. */
    public static Object utf8ToString(Object bytes) {
        return StreamKernels.utf8ToString(bytes);
    }

    /** {@code stringToUtf8 : String -> Bytes}. Pure. */
    public static Object stringToUtf8(Object str) {
        return StreamKernels.stringToUtf8(str);
    }
}
