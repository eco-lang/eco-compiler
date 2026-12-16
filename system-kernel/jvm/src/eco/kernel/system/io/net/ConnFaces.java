package eco.kernel.system.io.net;

import eco.kernel.system.io.Errno;
import eco.kernel.system.io.stream.ByteChannel;
import eco.kernel.system.io.stream.ChannelResult;
import eco.kernel.system.io.stream.Channels;
import eco.kernel.system.io.stream.Streams;

/**
 * The two stream faces of a connection (ConnChannel.cpp): the read face behind a {@code Socket.Connection}'s
 * readable and the write face behind its writable. Each is a {@link ByteChannel} that does no IO itself: it submits
 * the request to its {@link Conn} on the reactor, whose {@link FaceProtocol} answers it with one result, and answers
 * a request for the other direction with ENOTSUP. A face destroyed before {@code close} or {@code shutdown} shuts
 * itself down; every face, when destroyed, tells {@link SocketTables#faceGone}. Eco thread only.
 */
public final class ConnFaces {
    private ConnFaces() {}

    /** Makes the readable and writable of {@code conn} ({@code materializeConnection}): {readableId, writableId}. */
    public static long[] create(Conn conn, long connId) {
        long rid = Streams.createChannelSource(new ReadFace(conn, connId));
        long wid = Streams.createChannelSink(new WriteFace(conn, connId));
        return new long[] {rid, wid};
    }

    private static void postUnsupported(long channelId, long token, ChannelResult.Op op) {
        Channels.post(new ChannelResult(channelId, token, op, Errno.ENOTSUP));
    }

    private static NetReactor reactor() {
        return NetReactor.instance();
    }

    /** The read face (ConnChannel.cpp {@code ConnReadFace}). */
    static final class ReadFace extends ByteChannel {
        private final Conn conn;
        private final long connId;
        private boolean done;

        ReadFace(Conn conn, long connId) {
            this.conn = conn;
            this.connId = connId;
        }

        @Override
        public void requestRead(long token, int maxBytes) {
            long chan = id();
            reactor().submit(() -> conn.reqRead(chan, token, maxBytes));
        }

        @Override
        public void requestWrite(long token, byte[] bytes) {
            postUnsupported(id(), token, ChannelResult.Op.WRITE);
        }

        @Override
        public void close(long token) {
            done = true;
            long chan = id();
            reactor().submit(() -> conn.reqCloseRead(chan, token));
        }

        @Override
        public void shutdown() {
            if (done) {
                return;
            }
            done = true;
            reactor().submit(conn::readFaceShutdown);
        }

        @Override
        public void destroy() {
            if (!done) {
                shutdown();
            }
            SocketTables.faceGone(connId);
        }

        @Override
        public String encodeFailure(int err, String reason) {
            return Errno.socketFailureReason(err, reason);
        }

        @Override
        public String failureOrigin() {
            return "socket";
        }
    }

    /** The write face (ConnChannel.cpp {@code ConnWriteFace}). */
    static final class WriteFace extends ByteChannel {
        private final Conn conn;
        private final long connId;
        private boolean done;

        WriteFace(Conn conn, long connId) {
            this.conn = conn;
            this.connId = connId;
        }

        @Override
        public void requestRead(long token, int maxBytes) {
            postUnsupported(id(), token, ChannelResult.Op.READ);
        }

        @Override
        public void requestWrite(long token, byte[] bytes) {
            long chan = id();
            reactor().submit(() -> conn.reqWrite(chan, token, bytes));
        }

        @Override
        public void close(long token) {
            done = true;
            long chan = id();
            reactor().submit(() -> conn.reqCloseWrite(chan, token));
        }

        @Override
        public void shutdown() {
            if (done) {
                return;
            }
            done = true;
            reactor().submit(conn::writeFaceShutdown);
        }

        @Override
        public void destroy() {
            if (!done) {
                shutdown();
            }
            SocketTables.faceGone(connId);
        }

        @Override
        public String encodeFailure(int err, String reason) {
            return Errno.socketFailureReason(err, reason);
        }

        @Override
        public String failureOrigin() {
            return "socket";
        }
    }
}
