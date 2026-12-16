package eco.kernel.system.io.stream;

import eco.runtime.platform.KSlot;
import eco.runtime.Empty;
import eco.runtime.Rt;

/**
 * The bodies of the {@code Eco.Kernel.Stream} kernels, called by the binding class
 * {@code eco.kernel.system.Stream} (system-kernel/src/eco-system/Stream/StreamExports.cpp). Every function
 * but the two pure conversions returns a Task whose body acts on the stream table each time it is stepped.
 */
public final class StreamKernels {
    private StreamKernels() {}

    public static Object identity(long readCap, long writeCap) {
        return StreamTable.identity(readCap, writeCap);
    }

    public static Object custom(Object action, KSlot state, long readCap, long writeCap) {
        return StreamTable.custom(action, state, readCap, writeCap);
    }

    public static Object textEncoder() {
        return StreamTable.codec(Codec::textEncoder);
    }

    public static Object textDecoder() {
        return StreamTable.codec(Codec::textDecoder);
    }

    public static Object compressor(long algorithm) {
        int a = (int) algorithm;
        return StreamTable.codec(() -> Codec.zlib(true, a));
    }

    public static Object decompressor(long algorithm) {
        int a = (int) algorithm;
        return StreamTable.codec(() -> Codec.zlib(false, a));
    }

    public static Object pipeThrough(long transformation, long readable) {
        return StreamPipes.pipeThrough(transformation, readable);
    }

    public static Object pipeTo(long writable, long readable) {
        return StreamPipes.pipeTo(writable, readable);
    }

    public static Object read(long id, boolean carryFirst) {
        return StreamTable.read(id, carryFirst);
    }

    public static Object carryLine(boolean atEnd, long id) {
        return StreamTable.carryLine(atEnd, id);
    }

    public static Object carryAppend(Object bytes, long id) {
        return StreamTable.carryAppend(bytes, id);
    }

    public static Object write(KSlot value, long id, boolean isEnqueue) {
        return StreamTable.write(value, id, isEnqueue);
    }

    public static Object closeWritable(long id) {
        return StreamTable.closeWritable(id);
    }

    public static Object cancelReadable(Object reason, long id) {
        return StreamTable.cancelReadable(reason, id);
    }

    public static Object cancelWritable(Object reason, long id) {
        return StreamTable.cancelWritable(reason, id);
    }

    /** {@code Eco_Kernel_Stream_utf8ToString} (StreamExports.cpp:270-278). */
    public static Object utf8ToString(Object bytes) {
        byte[] data = StreamTable.toBytes(bytes);
        if (!StreamTable.isValidUtf8(data)) {
            return Empty.INSTANCE;
        }
        return Rt.custom(0, new Object[] {StreamTable.stringFromUtf8(data)});
    }

    /** {@code Eco_Kernel_Stream_stringToUtf8} (StreamExports.cpp:280-288). */
    public static Object stringToUtf8(Object str) {
        return StreamTable.makeBytes(StreamTable.toUtf8(str));
    }
}
