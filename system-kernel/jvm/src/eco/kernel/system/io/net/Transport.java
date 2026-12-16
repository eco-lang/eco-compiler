package eco.kernel.system.io.net;

import eco.kernel.system.io.Errno;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.SocketChannel;

/**
 * The byte layer between a connection's channel and its {@link Conn}: the plain socket or TLS ({@code Transport},
 * system-kernel/src/eco-system/Socket/Conn.hpp:72-120). Called on the reactor thread only, over a non-blocking
 * channel it does not own.
 *
 * <p>A call that cannot complete returns its "again" value and sets {@link #wantRead}/{@link #wantWrite} to the
 * readiness it waits for; every call sets both. A call that fails sets {@link #errCode} (an errno name or a TLS
 * code), {@link #errMessage} and {@link #errNo} (0 for a TLS protocol error).
 */
public abstract class Transport {
    /** What the last call waits for. */
    public boolean wantRead, wantWrite;
    /** The last failure: an errno name or TLS code, a description, and the errno (0 for a TLS error). */
    public String errCode = "", errMessage = "";
    public int errNo;

    /** Advances the handshake: 0 done, 1 call again on the readiness asked for, negative failed. */
    public int handshake() {
        return 0;
    }

    /** Reads application bytes: the count (> 0), 0 at the end of input, -1 to wait, -2 failed. */
    public abstract int read(byte[] buf, int off, int len);

    /** Offers bytes: how many were taken (>= 0), -1 to wait, -2 failed. */
    public abstract int write(byte[] buf, int off, int len);

    /** Ends the write direction (TLS: close_notify, then the FIN): 0 done, 1 again, negative failed. */
    public abstract int shutdownWrite();

    /** Whether output the socket has not yet taken is held (TLS records, a close_notify). */
    public boolean hasPendingWrite() {
        return false;
    }

    /** Sends what {@link #hasPendingWrite} reports: 0 nothing left, 1 again, -2 failed. */
    public int flush() {
        return 0;
    }

    /** What the handshake negotiated, or null (plain, or before the handshake ended). */
    public SocketEvent.TlsInfo info() {
        return null;
    }

    /** Records {@code e} as the failure and returns -2 ({@code fail}, Conn.cpp PlainTransport). */
    protected final int failIo(IOException e) {
        return failErrno(Errno.errnoOf(e));
    }

    /** Records errno {@code e} as the failure: its name and {@code strerror}. Returns -2. */
    protected final int failErrno(int e) {
        errNo = e;
        errCode = Errno.name(e);
        errMessage = Errno.strerror(e);
        return -2;
    }

    /** The plain transport over {@code ch}: recv, send and shutdown (Conn.cpp:66-130). */
    public static Transport plain(SocketChannel ch) {
        return new Plain(ch);
    }

    private static final class Plain extends Transport {
        private final SocketChannel ch;

        Plain(SocketChannel ch) {
            this.ch = ch;
        }

        @Override
        public int read(byte[] buf, int off, int len) {
            wantRead = wantWrite = false;
            try {
                int got = ch.read(ByteBuffer.wrap(buf, off, len));
                if (got > 0) {
                    return got;
                }
                if (got < 0) {
                    return 0;
                }
                wantRead = true;
                return -1;
            } catch (IOException e) {
                return failIo(e);
            }
        }

        @Override
        public int write(byte[] buf, int off, int len) {
            wantRead = wantWrite = false;
            try {
                int put = ch.write(ByteBuffer.wrap(buf, off, len));
                if (put > 0 || len == 0) {
                    return put;
                }
                wantWrite = true;
                return -1;
            } catch (IOException e) {
                return failIo(e);
            }
        }

        @Override
        public int shutdownWrite() {
            wantRead = wantWrite = false;
            try {
                ch.shutdownOutput();
                return 0;
            } catch (IOException e) {
                failIo(e);
                return -1;
            }
        }
    }

    /** Builds the transport of a new connection over {@code ch}; null means plain ({@code TransportFactory}). */
    @FunctionalInterface
    public interface Factory {
        Transport make(SocketChannel ch, boolean isServer);
    }
}
