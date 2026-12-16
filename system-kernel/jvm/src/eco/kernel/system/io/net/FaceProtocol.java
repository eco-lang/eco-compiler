package eco.kernel.system.io.net;

import eco.kernel.system.io.Errno;
import eco.kernel.system.io.stream.ChannelResult;
import eco.kernel.system.io.stream.Channels;
import java.io.ByteArrayOutputStream;
import java.util.ArrayDeque;

/**
 * The protocol that serves the two stream faces of a {@code Socket.Connection} (a port of {@code FaceProtocol},
 * system-kernel/src/eco-system/Socket/FaceProtocol.cpp; its contract is FaceProtocol.hpp:1-35).
 *
 * <p>Read face: a read is queued until data, the end of input or a read error arrives; reading is demand-driven.
 * Data answers the oldest read; a chunk longer than that read's {@code maxBytes} is buffered and served, in order,
 * to the following reads. The end of input answers every queued read with {@code eof}; a read error fails them all.
 * Write face: each write is one {@link Conn#write}; closing it is {@link Conn#shutdownWrite} (a half close).
 * A late request (its direction has ended) is answered at once. When both directions have ended and nothing is
 * outstanding, the connection closes with {@link Conn#closeGraceful}. Reactor thread only.
 */
public final class FaceProtocol implements ConnProtocol {
    private static final String SOCKET_CLOSED = "socket closed";

    private record ReadReq(long channelId, long token, int max) {}

    private final ArrayDeque<ReadReq> readReqs = new ArrayDeque<>();
    private byte[] buffered = new byte[0];
    private int bufferedOff;
    private boolean readDone;
    private int writesInFlight;
    private boolean closePending;
    private long closeChannel, closeToken;
    private boolean writeFaceDone;
    private boolean cancelling;
    private String cancelReason = "";

    private int bufferedLen() {
        return buffered.length - bufferedOff;
    }

    private static void postRead(long channelId, long token, ChannelResult res) {
        res.channelId = channelId;
        res.token = token;
        res.op = ChannelResult.Op.READ;
        Channels.post(res);
    }

    private static void postClose(long channelId, long token, int err, String reason) {
        ChannelResult res = new ChannelResult(channelId, token, ChannelResult.Op.CLOSE, err);
        res.reason = reason;
        Channels.post(res);
    }

    /** Answers a face request with ECANCELED and {@code reason} (a request once another protocol took over). */
    static void postDetached(long channelId, long token, ChannelResult.Op op, String reason) {
        ChannelResult r = new ChannelResult(channelId, token, op, Errno.ECANCELED);
        r.reason = reason;
        Channels.post(r);
    }

    private static void lateRead(Conn c, ChannelResult r) {
        if (c.eofSeen()) {
            r.eof = true;
        } else if (c.readError() != 0) {
            r.err = c.readError();
            r.reason = c.readErrorReason();
        } else {
            r.err = Errno.ECANCELED;
            r.reason = SOCKET_CLOSED;
        }
    }

    private static void lateWrite(Conn c, ChannelResult r) {
        if (c.writeError() != 0 && !c.aborted()) {
            r.err = c.writeError();
            r.reason = c.writeErrorReason();
        } else {
            r.err = Errno.ECANCELED;
            r.reason = SOCKET_CLOSED;
        }
    }

    private boolean writeOver(Conn c) {
        return writeFaceDone || c.writeEnded();
    }

    // --- Read face ------------------------------------------------------------------------------------

    void reqRead(Conn c, long channelId, long token, int maxBytes) {
        if (bufferedLen() > 0) {
            readReqs.add(new ReadReq(channelId, token, maxBytes));
            serveBuffered();
            return;
        }
        if (c.phase() != Conn.Phase.OPEN || readDone) {
            ChannelResult r = new ChannelResult();
            lateRead(c, r);
            postRead(channelId, token, r);
            return;
        }
        readReqs.add(new ReadReq(channelId, token, maxBytes));
        c.updateInterest();
    }

    private void serveBuffered() {
        while (!readReqs.isEmpty() && bufferedLen() > 0) {
            ReadReq rq = readReqs.pollFirst();
            int cap = rq.max() <= 0 ? 1 : rq.max();
            int n = Math.min(bufferedLen(), cap);
            ChannelResult res = new ChannelResult();
            res.bytes = java.util.Arrays.copyOfRange(buffered, bufferedOff, bufferedOff + n);
            bufferedOff += n;
            if (bufferedOff == buffered.length) {
                buffered = new byte[0];
                bufferedOff = 0;
            }
            postRead(rq.channelId(), rq.token(), res);
        }
    }

    @Override
    public void onData(Conn c, byte[] buf, int off, int len) {
        if (len == 0) {
            return;
        }
        if (bufferedLen() == 0 && !readReqs.isEmpty()) {
            int cap = readReqs.peekFirst().max() <= 0 ? 1 : readReqs.peekFirst().max();
            if (len <= cap) {
                ReadReq rq = readReqs.pollFirst();
                ChannelResult res = new ChannelResult();
                res.bytes = java.util.Arrays.copyOfRange(buf, off, off + len);
                postRead(rq.channelId(), rq.token(), res);
                return;
            }
        }
        ByteArrayOutputStream joined = new ByteArrayOutputStream(bufferedLen() + len);
        joined.write(buffered, bufferedOff, bufferedLen());
        joined.write(buf, off, len);
        buffered = joined.toByteArray();
        bufferedOff = 0;
        serveBuffered();
    }

    @Override
    public void onEof(Conn c) {
        readDone = true;
        ArrayDeque<ReadReq> reqs = new ArrayDeque<>(readReqs);
        readReqs.clear();
        for (ReadReq r : reqs) {
            ChannelResult res = new ChannelResult();
            res.eof = true;
            postRead(r.channelId(), r.token(), res);
        }
        checkDone(c);
    }

    @Override
    public void onError(Conn c, int err, String code) {
        if (code.startsWith("write ")) {
            checkDone(c);
            return;
        }
        readDone = true;
        failReads(err, code);
        checkDone(c);
    }

    private void failReads(int err, String reason) {
        ArrayDeque<ReadReq> reqs = new ArrayDeque<>(readReqs);
        readReqs.clear();
        for (ReadReq r : reqs) {
            ChannelResult res = new ChannelResult();
            res.err = err;
            res.reason = reason;
            postRead(r.channelId(), r.token(), res);
        }
    }

    void reqCloseRead(Conn c, long channelId, long token) {
        if (!readDone) {
            readDone = true;
            failReads(Errno.ECANCELED, "");
        }
        buffered = new byte[0];
        bufferedOff = 0;
        postClose(channelId, token, 0, "");
        checkDone(c);
        c.updateInterest();
    }

    void readFaceShutdown(Conn c) {
        failReads(Errno.ECANCELED, c.aborted() ? SOCKET_CLOSED : "");
        readDone = true;
        buffered = new byte[0];
        bufferedOff = 0;
        checkDone(c);
        c.updateInterest();
    }

    /** Hands over the bytes read but not yet delivered (for a protocol taking over). */
    public byte[] takeBuffered() {
        byte[] out = java.util.Arrays.copyOfRange(buffered, bufferedOff, buffered.length);
        buffered = new byte[0];
        bufferedOff = 0;
        return out;
    }

    /** Whether no read, write or close request is outstanding (a hand-off may proceed). */
    public boolean idle() {
        return readReqs.isEmpty() && writesInFlight == 0 && !closePending;
    }

    // --- Write face -----------------------------------------------------------------------------------

    void reqWrite(Conn c, long channelId, long token, byte[] bytes) {
        if (c.phase() != Conn.Phase.OPEN || writeOver(c) || closePending) {
            ChannelResult r = new ChannelResult(channelId, token, ChannelResult.Op.WRITE, 0);
            lateWrite(c, r);
            Channels.post(r);
            return;
        }
        writesInFlight++;
        int n = bytes.length;
        c.write(bytes, err -> writeDone(c, channelId, token, n, err));
    }

    private void writeDone(Conn c, long channelId, long token, int size, int err) {
        writesInFlight--;
        ChannelResult res = new ChannelResult(channelId, token, ChannelResult.Op.WRITE, 0);
        if (err == 0) {
            res.written = size;
        } else {
            res.err = err;
            if (cancelling) {
                res.reason = cancelReason;
            } else if (c.aborted()) {
                res.reason = SOCKET_CLOSED;
            } else {
                res.reason = c.writeErrorReason();
            }
        }
        Channels.post(res);
        checkDone(c);
    }

    void reqCloseWrite(Conn c, long channelId, long token) {
        if (c.phase() != Conn.Phase.OPEN || writeOver(c) || closePending) {
            ChannelResult r = new ChannelResult();
            lateWrite(c, r);
            postClose(channelId, token, r.err, r.reason);
            return;
        }
        closePending = true;
        closeChannel = channelId;
        closeToken = token;
        c.shutdownWrite(err -> closeDone(c, err));
    }

    private void closeDone(Conn c, int err) {
        if (!closePending) {
            return;
        }
        closePending = false;
        writeFaceDone = true;
        if (err == 0 || c.aborted()) {
            postClose(closeChannel, closeToken, 0, "");
        } else if (cancelling) {
            postClose(closeChannel, closeToken, Errno.ECANCELED, "");
        } else {
            postClose(closeChannel, closeToken, err, c.writeErrorReason());
        }
        checkDone(c);
    }

    void writeFaceShutdown(Conn c) {
        cancelling = true;
        cancelReason = c.aborted() ? SOCKET_CLOSED : "";
        c.cancelWrites(Errno.ECANCELED);
        cancelling = false;
        if (closePending) {
            closePending = false;
            postClose(closeChannel, closeToken, Errno.ECANCELED, "");
        }
        writeFaceDone = true;
        if (c.phase() == Conn.Phase.OPEN) {
            c.shutdownWrite(null);
        }
        checkDone(c);
        c.updateInterest();
    }

    // --- Both ------------------------------------------------------------------------------------------

    @Override
    public void onCloseAll(Conn c) {
        failReads(Errno.ECANCELED, SOCKET_CLOSED);
        readDone = true;
        buffered = new byte[0];
        bufferedOff = 0;
        cancelling = true;
        cancelReason = SOCKET_CLOSED;
        c.cancelWrites(Errno.ECANCELED);
        cancelling = false;
        if (closePending) {
            closePending = false;
            postClose(closeChannel, closeToken, 0, "");
        }
        writeFaceDone = true;
    }

    private void checkDone(Conn c) {
        if (cancelling) {
            return;
        }
        if (readDone && writeOver(c) && readReqs.isEmpty() && writesInFlight == 0 && !closePending) {
            c.closeGraceful(Conn.FACE_DRAIN_MS);
        }
    }

    @Override
    public boolean wantsRead() {
        return !readReqs.isEmpty() && !readDone;
    }
}
