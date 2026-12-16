package eco.kernel.system.io.ws;

import eco.kernel.system.io.Errno;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.net.SocketAddress;
import java.util.ArrayDeque;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;
import java.util.function.IntConsumer;
import javax.net.ssl.SSLSocket;

/**
 * A {@link WsTransport} over a connected {@link Socket} (plain or {@link SSLSocket}): one virtual reader thread
 * and one virtual writer thread doing blocking IO on plain bytes (E4). This package's own transport, for dials
 * and self-tests, until the sockets layer's connections are adapted.
 */
public final class SocketTransport implements WsTransport {
    private static final int READ_CHUNK = 64 * 1024;

    private final Socket s;
    private final InputStream in;
    private final OutputStream out;
    private Receiver r;
    private final Object lock = new Object();
    private boolean paused;
    private final ArrayDeque<Object> queue = new ArrayDeque<>();   // byte[] + IntConsumer pairs, or SHUTDOWN
    private final AtomicLong outbound = new AtomicLong();
    private final AtomicBoolean closed = new AtomicBoolean();
    private final AtomicBoolean readEnded = new AtomicBoolean();
    private boolean writeFailed;
    private boolean shutdownQueued;
    private final String alpn;
    private static final Object SHUTDOWN = new Object();

    public SocketTransport(Socket s) throws IOException {
        this.s = s;
        this.in = s.getInputStream();
        this.out = s.getOutputStream();
        String a = "";
        if (s instanceof SSLSocket ss) {
            String p = ss.getApplicationProtocol();
            a = p == null ? "" : p;
        }
        this.alpn = a;
    }

    @Override
    public void attach(Receiver receiver) {
        this.r = receiver;
        Thread.ofVirtual().name("eco-ws-read").start(this::readLoop);
        Thread.ofVirtual().name("eco-ws-write").start(this::writeLoop);
    }

    private void readLoop() {
        byte[] buf = new byte[READ_CHUNK];
        try {
            while (true) {
                synchronized (lock) {
                    while (paused && !closed.get()) {
                        lock.wait();
                    }
                }
                if (closed.get()) {
                    return;
                }
                int n = in.read(buf);
                if (n < 0) {
                    readEnded.set(true);
                    r.onEof();
                    synchronized (lock) {
                        lock.notifyAll();
                    }
                    return;
                }
                if (n > 0) {
                    r.onData(java.util.Arrays.copyOf(buf, n));
                }
            }
        } catch (InterruptedException e) {
            return;
        } catch (IOException e) {
            readEnded.set(true);
            if (closed.get()) {
                return;
            }
            int err = Errno.errnoOf(e, Errno.ECONNRESET);
            r.onError(err, "read " + Errno.name(err));
        }
    }

    private void writeLoop() {
        while (true) {
            Object item;
            IntConsumer done = null;
            synchronized (lock) {
                while (queue.isEmpty() && !closed.get()) {
                    try {
                        lock.wait();
                    } catch (InterruptedException e) {
                        return;
                    }
                }
                if (queue.isEmpty()) {
                    return;
                }
                item = queue.pollFirst();
                if (item != SHUTDOWN) {
                    done = (IntConsumer) queue.pollFirst();
                }
            }
            if (item == SHUTDOWN) {
                try {
                    out.flush();
                    if (s instanceof SSLSocket) {
                        s.shutdownOutput();
                    } else {
                        s.shutdownOutput();
                    }
                } catch (IOException | UnsupportedOperationException e) {
                    // the drain below closes it
                }
                return;
            }
            byte[] b = (byte[]) item;
            if (writeFailed || closed.get()) {
                outbound.addAndGet(-b.length);
                if (done != null) {
                    done.accept(Errno.ECANCELED);
                }
                continue;
            }
            try {
                out.write(b);
                out.flush();
                outbound.addAndGet(-b.length);
                if (done != null) {
                    done.accept(0);
                }
            } catch (IOException e) {
                outbound.addAndGet(-b.length);
                int err = closed.get() ? Errno.ECANCELED : Errno.errnoOf(e, Errno.EPIPE);
                boolean first = !writeFailed;
                writeFailed = true;
                if (done != null) {
                    done.accept(err);
                }
                if (first && !closed.get()) {
                    r.onError(err, "write " + Errno.name(err));
                }
            }
        }
    }

    @Override
    public void write(byte[] bytes, IntConsumer done) {
        synchronized (lock) {
            if (closed.get() || shutdownQueued) {
                if (done != null) {
                    done.accept(Errno.ECANCELED);
                }
                return;
            }
            outbound.addAndGet(bytes.length);
            queue.addLast(bytes);
            queue.addLast(done == null ? (IntConsumer) x -> {} : done);
            lock.notifyAll();
        }
    }

    @Override
    public long outbound() {
        return outbound.get();
    }

    @Override
    public void setReadPaused(boolean p) {
        synchronized (lock) {
            paused = p;
            lock.notifyAll();
        }
    }

    @Override
    public void closeGraceful(long drainMs) {
        synchronized (lock) {
            if (closed.get() || shutdownQueued) {
                return;
            }
            shutdownQueued = true;
            paused = false;
            queue.addLast(SHUTDOWN);
            lock.notifyAll();
        }
        // Drain: discard input until EOF (the reader keeps running and its data is dropped by the driver), then
        // close; abort when drainMs passes.
        Thread.ofVirtual().name("eco-ws-drain").start(() -> {
            long until = java.lang.System.nanoTime() + drainMs * 1_000_000L;
            synchronized (lock) {
                while (!closed.get() && (!readEnded.get() || !queue.isEmpty())) {
                    long left = (until - java.lang.System.nanoTime()) / 1_000_000L;
                    if (left <= 0) {
                        break;
                    }
                    try {
                        lock.wait(Math.min(left, 50));
                    } catch (InterruptedException e) {
                        break;
                    }
                }
            }
            closeNow();
        });
    }

    @Override
    public void abort() {
        closeNow();
    }

    private void closeNow() {
        if (!closed.compareAndSet(false, true)) {
            return;
        }
        try {
            s.close();
        } catch (IOException e) {
            // closed anyway
        }
        IntConsumer[] fails;
        synchronized (lock) {
            java.util.List<IntConsumer> l = new java.util.ArrayList<>();
            while (!queue.isEmpty()) {
                Object o = queue.pollFirst();
                if (o != SHUTDOWN) {
                    IntConsumer d = (IntConsumer) queue.pollFirst();
                    outbound.addAndGet(-((byte[]) o).length);
                    l.add(d);
                }
            }
            fails = l.toArray(new IntConsumer[0]);
            lock.notifyAll();
        }
        for (IntConsumer d : fails) {
            d.accept(Errno.ECANCELED);
        }
        if (r != null) {
            r.onClosed();
        }
    }

    @Override
    public WsEndpoint local() {
        return endpoint(s.getLocalSocketAddress());
    }

    @Override
    public WsEndpoint remote() {
        return endpoint(s.getRemoteSocketAddress());
    }

    static WsEndpoint endpoint(SocketAddress a) {
        if (a instanceof InetSocketAddress i && i.getAddress() != null) {
            String text = i.getAddress().getHostAddress();
            int pct = text.indexOf('%');
            if (pct >= 0) {
                text = text.substring(0, pct);
            }
            if (i.getAddress() instanceof java.net.Inet6Address) {
                text = compressV6(text);
            }
            return new WsEndpoint(0, text, i.getPort());
        }
        return WsEndpoint.NONE;
    }

    /** inet_ntop's form of an IPv6 address (Java prints {@code 0:0:0:0:0:0:0:1}). */
    static String compressV6(String text) {
        try {
            byte[] b = java.net.InetAddress.getByName(text).getAddress();
            if (b.length != 16) {
                return text;
            }
            int[] g = new int[8];
            for (int i = 0; i < 8; i++) {
                g[i] = ((b[2 * i] & 0xFF) << 8) | (b[2 * i + 1] & 0xFF);
            }
            int bestAt = -1, bestLen = 0;
            for (int i = 0; i < 8;) {
                if (g[i] == 0) {
                    int j = i;
                    while (j < 8 && g[j] == 0) {
                        j++;
                    }
                    if (j - i > bestLen && j - i >= 2) {
                        bestAt = i;
                        bestLen = j - i;
                    }
                    i = j;
                } else {
                    i++;
                }
            }
            // ::ffff:a.b.c.d
            if (bestAt == 0 && bestLen == 5 && g[5] == 0xffff) {
                return "::ffff:" + (b[12] & 0xFF) + "." + (b[13] & 0xFF) + "." + (b[14] & 0xFF) + "." + (b[15] & 0xFF);
            }
            StringBuilder sb = new StringBuilder();
            for (int i = 0; i < 8; i++) {
                if (i == bestAt) {
                    sb.append(i == 0 ? "::" : ":");
                    i += bestLen - 1;
                    continue;
                }
                sb.append(Integer.toHexString(g[i]));
                if (i < 7) {
                    sb.append(':');
                }
            }
            return sb.toString();
        } catch (IOException e) {
            return text;
        }
    }

    @Override
    public String alpn() {
        return alpn;
    }

    @Override
    public boolean isTls() {
        return s instanceof SSLSocket;
    }

    @Override
    public void setNoDelay(boolean on) {
        try {
            s.setTcpNoDelay(on);
        } catch (IOException e) {
            // not a TCP socket, or closed
        }
    }
}
