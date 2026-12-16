package eco.kernel.system.io.stream;

import eco.kernel.system.io.Errno;
import java.util.concurrent.atomic.AtomicLong;

/**
 * A bidirectional byte transport whose requests are made on the eco thread and answered asynchronously
 * through the channel-results queue ({@code ByteChannel}, system-kernel/src/eco-system/Core/
 * ByteChannel.hpp:68-135). An implementation posts exactly one {@link ChannelResult} per request, quoting the
 * request's token, from any thread, with {@link Channels#post}; reads are answered in request order, and so are
 * writes. A request made after {@link #shutdown} or {@link #close} still gets its one result, with an error.
 */
public abstract class ByteChannel {
    private static final AtomicLong NEXT_ID = new AtomicLong(1);

    private final long id;

    /** Gives the channel the next process-wide id and installs the results drain. Eco thread. */
    protected ByteChannel() {
        this.id = NEXT_ID.getAndIncrement();
        Channels.ensureRegistered();
    }

    /** The channel's id, unique in the process. */
    public final long id() {
        return id;
    }

    /** Asks for at most {@code maxBytes} bytes, answered by one READ result. Eco thread. */
    public abstract void requestRead(long token, int maxBytes);

    /** Asks for all of {@code bytes} to be written, answered by one WRITE result. Eco thread. */
    public abstract void requestWrite(long token, byte[] bytes);

    /**
     * Asks for {@code bytes} to be written as a chunk labelled {@code tag}. The default treats tag 0 as an
     * ordinary write and answers any other tag with ENOTSUP (ChannelDrain.cpp:63-74).
     */
    public void requestWriteTagged(long token, long tag, boolean text, byte[] bytes) {
        if (tag == 0) {
            requestWrite(token, bytes);
            return;
        }
        Channels.post(new ChannelResult(id, token, ChannelResult.Op.WRITE, Errno.ENOTSUP));
    }

    /**
     * Asks for the channel to be closed once the writes already requested are done, answered by one CLOSE
     * result carrying {@code token} (which may be 0). Must answer every read still pending with an error.
     */
    public abstract void close(long token);

    /** Stops the channel at once, answering every pending request with an error. Idempotent. */
    public abstract void shutdown();

    /**
     * Called when the pair that owns the channel is erased (the native {@code ByteChannel} destructor). The
     * default does nothing; a channel with a resource stops it unless a close or shutdown is under way.
     */
    public void destroy() {}

    /**
     * The marked failure reason for a failed result's {@code err} and {@code reason} (ChannelDrain.cpp:76-80):
     * a marked reason unchanged; an empty one the errno reason of {@code err} (EIO for 0); otherwise
     * {@code reason} as the message with the errno name as the code.
     */
    public String encodeFailure(int err, String reason) {
        if (Reasons.isMarked(reason)) {
            return reason;
        }
        if (reason.isEmpty()) {
            return Reasons.errnoFailure(failureOrigin(), err != 0 ? err : Errno.EIO);
        }
        return Reasons.failure(failureOrigin(), err != 0 ? Errno.name(err) : "", reason);
    }

    /** The origin a failure of this channel's resource is reported under; "stream" by default. */
    public String failureOrigin() {
        return "stream";
    }
}
