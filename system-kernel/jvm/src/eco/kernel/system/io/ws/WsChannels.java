package eco.kernel.system.io.ws;

import eco.kernel.system.io.Errno;
import eco.kernel.system.io.stream.ByteChannel;
import eco.kernel.system.io.stream.ChannelResult;
import eco.kernel.system.io.stream.Channels;

/**
 * The four channels between a WebSocket's streams and its codec (system-kernel/src/eco-system/WebSocket/
 * WsChannel.{hpp,cpp}): the readable and writable faces, a streamed message's body, and an outgoing message
 * stream. Requests are made on the eco thread and handed to the codec on the reactor; failures report origin
 * "websocket" with {@code websocketFailureReason}.
 */
public final class WsChannels {
    private WsChannels() {}

    private static void unsupported(long chan, long token, ChannelResult.Op op) {
        Channels.post(new ChannelResult(chan, token, op, Errno.ENOTSUP));
    }

    private abstract static class Base extends ByteChannel {
        final WsCore core;
        boolean done;

        Base(WsCore core) {
            this.core = core;
        }

        @Override
        public String encodeFailure(int err, String reason) {
            return Errno.websocketFailureReason(err, reason);
        }

        @Override
        public String failureOrigin() {
            return "websocket";
        }
    }

    /** {@code WsReadChannel}: each read gets the next message. */
    public static final class Read extends Base {
        private final long wsId;

        public Read(WsCore core, long wsId) {
            super(core);
            this.wsId = wsId;
        }

        @Override
        public void requestRead(long token, int maxBytes) {
            long chan = id();
            WsReactor.submit(() -> core.reqRead(chan, token));
        }

        @Override
        public void requestWrite(long token, byte[] bytes) {
            unsupported(id(), token, ChannelResult.Op.WRITE);
        }

        @Override
        public void close(long token) {
            done = true;
            long chan = id();
            WsReactor.submit(() -> core.readClose(chan, token));
        }

        @Override
        public void shutdown() {
            if (done) {
                return;
            }
            done = true;
            WsReactor.submit(core::readShutdown);
        }

        @Override
        public void destroy() {
            if (!done) {
                shutdown();
            }
            WsTables.faceGone(wsId);
        }
    }

    /** {@code WsWriteChannel}: each write sends one message. */
    public static final class Write extends Base {
        private final long wsId;

        public Write(WsCore core, long wsId) {
            super(core);
            this.wsId = wsId;
        }

        @Override
        public void requestRead(long token, int maxBytes) {
            unsupported(id(), token, ChannelResult.Op.READ);
        }

        @Override
        public void requestWrite(long token, byte[] bytes) {
            requestWriteTagged(token, 2, false, bytes);
        }

        @Override
        public void requestWriteTagged(long token, long tag, boolean text, byte[] bytes) {
            long chan = id();
            WsReactor.submit(() -> core.reqWrite(chan, token, tag, text, bytes));
        }

        @Override
        public void close(long token) {
            done = true;
            WsTables.closeStarted(wsId);
            long chan = id();
            WsReactor.submit(() -> core.writeClose(chan, token));
        }

        @Override
        public void shutdown() {
            if (done) {
                return;
            }
            done = true;
            WsTables.closeStarted(wsId);
            WsReactor.submit(core::writeShutdown);
        }

        @Override
        public void destroy() {
            WsTables.faceGone(wsId);
        }
    }

    /** {@code WsBodyChannel}: the body of one received streamed message. */
    public static final class Body extends Base {
        private final long seq;

        public Body(WsCore core, long seq) {
            super(core);
            this.seq = seq;
        }

        @Override
        public void requestRead(long token, int maxBytes) {
            long chan = id();
            WsReactor.submit(() -> core.bodyReqRead(seq, chan, token));
        }

        @Override
        public void requestWrite(long token, byte[] bytes) {
            unsupported(id(), token, ChannelResult.Op.WRITE);
        }

        @Override
        public void close(long token) {
            done = true;
            long chan = id();
            WsReactor.submit(() -> core.bodyClose(chan, token));
        }

        @Override
        public void shutdown() {
            if (done) {
                return;
            }
            done = true;
            WsReactor.submit(() -> core.bodyCancel(seq));
        }
    }

    /** {@code WsOutChannel}: one outgoing message sent in pieces. */
    public static final class Out extends Base {
        private final long seq;

        public Out(WsCore core, long seq) {
            super(core);
            this.seq = seq;
        }

        @Override
        public void requestRead(long token, int maxBytes) {
            unsupported(id(), token, ChannelResult.Op.READ);
        }

        @Override
        public void requestWrite(long token, byte[] bytes) {
            long chan = id();
            WsReactor.submit(() -> core.outWrite(seq, chan, token, bytes));
        }

        @Override
        public void close(long token) {
            done = true;
            long chan = id();
            WsReactor.submit(() -> core.outClose(seq, chan, token));
        }

        @Override
        public void shutdown() {
            if (done) {
                return;
            }
            done = true;
            WsReactor.submit(() -> core.outAbort(seq));
        }

        @Override
        public void destroy() {
            if (!done) {
                shutdown();
            }
        }
    }
}
