package eco.kernel.system.io.stream;

import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.channels.FileChannel;

/**
 * The Java API through which other eco/system kernels hand a transport to Elm as a stream (the JVM form of
 * system-kernel/src/eco-system/Stream/Stream.hpp). Each {@code create*} makes a pair in the stream table
 * and returns its id, which Elm wraps as a {@code Readable} or {@code Writable}; the pair owns its channel,
 * and the transport is closed when the channel finishes (stdio excepted). Nothing is read until a reader or a
 * pipe asks.
 *
 * <p>Every method must be called on the eco thread. All except {@link #discardReadable},
 * {@link #discardWritable} and {@link #pipeStreams} call no Elm code; those three may complete parked tasks.
 */
public final class Streams {
    private Streams() {}

    /** A subscription reader of a mapped source ({@code ReaderFn}, Stream.hpp:107-117). */
    @FunctionalInterface
    public interface ReaderFn {
        /**
         * Receives a chunk of pair {@code pairId}, or once the end: {@code eof} set, or {@code err} (EIO when
         * none is known) and {@code reason}. Called on the eco thread from the channel drain; may call Elm.
         */
        void onChunk(long pairId, ChannelResult r);
    }

    // --- Channel pairs -------------------------------------------------------------------------------

    /** {@code createChannelSource}: a readable over {@code channel}; text chunks become Strings. */
    public static long createChannelSource(ByteChannel channel) {
        return StreamTable.insertChannelPair(StreamTable.Kind.CHANNEL_SOURCE, channel);
    }

    /** {@code createChannelSink}: a writable of Bytes over {@code channel}. */
    public static long createChannelSink(ByteChannel channel) {
        return StreamTable.insertChannelPair(StreamTable.Kind.CHANNEL_SINK, channel);
    }

    /** {@code createTextChannelSink}: a writable of Strings, each written as its UTF-8. */
    public static long createTextChannelSink(ByteChannel channel) {
        long id = StreamTable.insertChannelPair(StreamTable.Kind.CHANNEL_SINK, channel);
        StreamTable.find(id).textSink = true;
        return id;
    }

    // --- Java transports (createFdSource / createFdSink and FileSystem's file streams) ----------------

    /**
     * A readable over {@code in}, which the stream owns and closes when it finishes (a child process's stdout or
     * stderr: origin "pipe"). Failures are reported under {@code origin}.
     */
    public static long createSource(InputStream in, String origin) {
        return createChannelSource(FdChannel.ofInputStream(in, new FdChannel.Options(origin, true)));
    }

    /** A writable of Bytes over {@code out}, which the stream owns and closes when it finishes. */
    public static long createSink(OutputStream out, String origin) {
        return createChannelSink(FdChannel.ofOutputStream(out, new FdChannel.Options(origin, true)));
    }

    /**
     * A readable over the file channel {@code fc} from its position ({@code FileSystem.readFileStream},
     * FileSystem.cpp:185-191): at most {@code readLimit} bytes when that is 0 or more. Origin "file"; the
     * stream owns {@code fc}.
     */
    public static long createFileSource(FileChannel fc, long readLimit) {
        FdChannel.Options o = new FdChannel.Options("file", true);
        o.readLimit = readLimit;
        return createChannelSource(FdChannel.ofFileChannel(fc, o));
    }

    /**
     * A writable of Bytes over the file channel {@code fc} at its position ({@code FileSystem.writeFileStream},
     * FileSystem.cpp:192-199): on close, truncated at the final position if {@code truncateOnClose}, then forced
     * to disk if {@code syncOnClose}. Origin "file"; the stream owns {@code fc}.
     */
    public static long createFileSink(FileChannel fc, boolean truncateOnClose, boolean syncOnClose) {
        FdChannel.Options o = new FdChannel.Options("file", true);
        o.truncateOnClose = truncateOnClose;
        o.syncOnClose = syncOnClose;
        return createChannelSink(FdChannel.ofFileChannel(fc, o));
    }

    private static long[] stdio;

    /**
     * The ids of the stdin, stdout and stderr pairs ({@code stdioIds}, System.cpp:169-189): made once, over the
     * process's fds 0 to 2 (never closed), origin "stdio", and pinned. Made again only if one was dropped from
     * the table (a self-test reset).
     */
    public static long[] stdioIds() {
        boolean valid = stdio != null;
        for (int i = 0; valid && i < 3; i++) {
            valid = StreamTable.find(stdio[i]) != null;
        }
        if (!valid) {
            long[] ids = new long[3];
            ids[0] = createChannelSource(FdChannel.ofInputStream(new FileInputStream(FileDescriptor.in),
                    new FdChannel.Options("stdio", false)));
            ids[1] = createChannelSink(FdChannel.ofOutputStream(new FileOutputStream(FileDescriptor.out),
                    new FdChannel.Options("stdio", false)));
            ids[2] = createChannelSink(FdChannel.ofOutputStream(new FileOutputStream(FileDescriptor.err),
                    new FdChannel.Options("stdio", false)));
            for (long id : ids) {
                pinStream(id);
            }
            stdio = ids;
        }
        return stdio.clone();
    }

    // --- Lifetime -------------------------------------------------------------------------------------

    /** {@code discardReadable}: cancels the readable side with an empty reason. Calls Elm. */
    public static void discardReadable(long id) {
        StreamTable.cancelReadableNow(id, "");
    }

    /** {@code discardWritable}: closes the writable side, failing queued writes with an empty reason. */
    public static void discardWritable(long id) {
        StreamTable.discardWritable(id);
    }

    /** {@code pinStream}: the pair is never erased. */
    public static void pinStream(long id) {
        StreamTable.pin(id);
    }

    /** {@code pipeStreams}: pipes {@code src} into {@code dst} with no task to report; false if either is in use. */
    public static boolean pipeStreams(long src, long dst) {
        return StreamPipes.pipeStreams(src, dst);
    }

    // --- Value-mapped pairs (WebSocket messages) ----------------------------------------------------

    /** {@code createMappedSource}: chunks mapped through the Elm closure {@code fromWire (tag, String, Bytes)}. */
    public static long createMappedSource(ByteChannel channel, Object fromWire) {
        return StreamTable.createMappedSource(channel, fromWire);
    }

    /** {@code createMappedSink}: values mapped through {@code toWire : a -> ( Int, String, Bytes )}. */
    public static long createMappedSink(ByteChannel channel, Object toWire) {
        return StreamTable.createMappedSink(channel, toWire);
    }

    /** {@code attachReader}. */
    public static boolean attachReader(long pairId, ReaderFn fn) {
        return StreamTable.attachReader(pairId, fn);
    }

    /** {@code detachReader}. */
    public static void detachReader(long pairId) {
        StreamTable.detachReader(pairId);
    }

    /** Whether pair {@code id} is in the table (for other kernels' checks and self-tests). */
    public static boolean exists(long id) {
        return StreamTable.find(id) != null;
    }

    /** Self-tests: forgets every pair and the stdio ids (after {@code EventLoop.reset}). */
    public static void resetForTest() {
        StreamTable.resetForTest();
        Channels.resetForTest();
        stdio = null;
    }
}
