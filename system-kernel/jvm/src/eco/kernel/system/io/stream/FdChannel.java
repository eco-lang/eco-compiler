package eco.kernel.system.io.stream;

import eco.kernel.system.io.Errno;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;

/**
 * A {@link ByteChannel} over a blocking Java transport: an {@link InputStream}, an {@link OutputStream} or a
 * {@link FileChannel} (the JVM form of {@code FdChannel}, system-kernel/src/eco-system/Core/FdChannel.hpp).
 *
 * <p>Natively one thread per fd polls it; Java has no poll on a stream, so this follows the native two-thread
 * model of the Windows build (FdChannel.cpp, {@code readerThreadMain}/{@code writerThreadMain}): a reader
 * thread serves reads in order, each one blocking call of at most the asked size (capped at 1 MiB, and at the
 * bytes left under {@link Options#readLimit}); a writer thread serves writes in order and finishes the channel.
 * Both are daemon threads, started on the first request that needs them. They touch no Elm value (E4): results
 * are plain data posted with {@link Channels#post}.
 *
 * <p>Finishing (after {@link #shutdown}, or after {@link #close} once the queued writes are done) answers every
 * pending request, a read under way included, with ECANCELED, applies the close-time truncation and sync of a
 * file, closes the transport if the channel owns it, and answers the close. A read blocked in an owned
 * transport is unblocked by that close; a read blocked on the process's stdin, which is never closed, stays
 * blocked and its result is dropped (as natively on Windows, FdChannel.hpp:27-34).
 */
public final class FdChannel extends ByteChannel {
    /** The settings of a channel ({@code FdChannelOptions}, FdChannel.hpp:47-77). */
    public static final class Options {
        /** When 0 or more, the total bytes the channel will read; later reads answer EOF. Negative: no limit. */
        public long readLimit = -1;
        /** A file channel: truncate at the current position on close (not on shutdown). */
        public boolean truncateOnClose;
        /** A file channel: force to disk on close, after any truncation. */
        public boolean syncOnClose;
        /** The origin failures are reported under ("file", "pipe", "stdio"). */
        public String origin = "file";
        /** Whether the channel closes the transport when it finishes (false for stdio). */
        public boolean owns = true;

        public Options() {}

        /** Options with {@code origin} and {@code owns}. */
        public Options(String origin, boolean owns) {
            this.origin = origin;
            this.owns = owns;
        }
    }

    private static final int MAX_READ_CHUNK = 1 << 20;

    private final InputStream in;
    private final OutputStream out;
    private final FileChannel file;
    private final Options opts;

    private final Object lock = new Object();
    private final ArrayDeque<long[]> reads = new ArrayDeque<>();          // {token, maxBytes}
    private record QueuedWrite(long token, byte[] bytes) {}

    private final ArrayDeque<QueuedWrite> writes = new ArrayDeque<>();
    private boolean closeRequested;
    private long closeToken;
    private boolean stop;
    private boolean finished;
    private boolean readerStarted;
    private boolean writerStarted;
    private long readRemaining;

    private FdChannel(InputStream in, OutputStream out, FileChannel file, Options opts) {
        this.in = in;
        this.out = out;
        this.file = file;
        this.opts = opts;
        this.readRemaining = opts.readLimit;
    }

    /** A channel reading {@code in}. Eco thread. */
    public static FdChannel ofInputStream(InputStream in, Options opts) {
        return new FdChannel(in, null, null, opts);
    }

    /** A channel writing {@code out}. Eco thread. */
    public static FdChannel ofOutputStream(OutputStream out, Options opts) {
        return new FdChannel(null, out, null, opts);
    }

    /** A channel reading and writing {@code fc} at its position. Eco thread. */
    public static FdChannel ofFileChannel(FileChannel fc, Options opts) {
        return new FdChannel(null, null, fc, opts);
    }

    @Override
    public String failureOrigin() {
        return opts.origin;
    }

    private void postSimple(long token, ChannelResult.Op op, int err) {
        Channels.post(new ChannelResult(id(), token, op, err));
    }

    @Override
    public void requestRead(long token, int maxBytes) {
        int err = 0;
        synchronized (lock) {
            if (finished || stop || closeRequested) {
                err = Errno.ECANCELED;
            } else {
                reads.add(new long[] {token, maxBytes});
                lock.notifyAll();
                if (!readerStarted) {
                    readerStarted = true;
                    Thread.ofPlatform().daemon().name("eco-channel-read-" + id()).start(this::readerMain);
                }
            }
        }
        if (err != 0) {
            postSimple(token, ChannelResult.Op.READ, err);
        }
    }

    @Override
    public void requestWrite(long token, byte[] bytes) {
        int err = 0;
        synchronized (lock) {
            if (finished || stop || closeRequested) {
                err = Errno.ECANCELED;
            } else {
                writes.add(new QueuedWrite(token, bytes));
                lock.notifyAll();
                startWriterLocked();
            }
        }
        if (err != 0) {
            postSimple(token, ChannelResult.Op.WRITE, err);
        }
    }

    @Override
    public void close(long token) {
        int err = 0;
        synchronized (lock) {
            if (finished || stop || closeRequested) {
                err = Errno.ECANCELED;
            } else {
                closeRequested = true;
                closeToken = token;
                lock.notifyAll();
                startWriterLocked();
            }
        }
        if (err != 0) {
            postSimple(token, ChannelResult.Op.CLOSE, err);
        }
    }

    @Override
    public void shutdown() {
        synchronized (lock) {
            if (stop || finished) {
                return;
            }
            stop = true;
            lock.notifyAll();
            startWriterLocked();
        }
    }

    /** {@code ~FdChannel}: shuts the channel down unless it is closing or done (FdChannel.cpp). */
    @Override
    public void destroy() {
        boolean closing;
        synchronized (lock) {
            closing = closeRequested || finished || stop;
        }
        if (!closing) {
            shutdown();
        }
    }

    private void startWriterLocked() {
        if (!writerStarted) {
            writerStarted = true;
            Thread.ofPlatform().daemon().name("eco-channel-write-" + id()).start(this::writerMain);
        }
    }

    // --- The reader thread (readerThreadMain) ---------------------------------------------------------

    private void readerMain() {
        byte[] buf = new byte[0];
        while (true) {
            long token;
            int maxBytes;
            synchronized (lock) {
                while (!finished && reads.isEmpty()) {
                    awaitLocked();
                }
                if (finished) {
                    return;
                }
                long[] r = reads.peekFirst();
                token = r[0];
                maxBytes = (int) r[1];
            }
            if (maxBytes <= 0) {
                maxBytes = 1;
            }
            if (maxBytes > MAX_READ_CHUNK) {
                maxBytes = MAX_READ_CHUNK;
            }
            if (readRemaining >= 0 && maxBytes > readRemaining) {
                maxBytes = (int) readRemaining;
            }
            ChannelResult res = new ChannelResult(id(), token, ChannelResult.Op.READ, 0);
            if (maxBytes == 0) {
                res.eof = true; // the read limit is used up
            } else {
                if (buf.length < maxBytes) {
                    buf = new byte[maxBytes];
                }
                try {
                    int n = readOnce(buf, maxBytes);
                    if (n < 0) {
                        res.eof = true;
                    } else {
                        res.bytes = java.util.Arrays.copyOf(buf, n);
                        if (readRemaining >= 0) {
                            readRemaining -= n;
                        }
                    }
                } catch (IOException | RuntimeException e) {
                    res.err = Errno.errnoOf(e);
                }
            }
            synchronized (lock) {
                if (finished) {
                    return; // the finish answered this read already
                }
                reads.pollFirst();
            }
            Channels.post(res);
        }
    }

    /** One blocking read of up to {@code max} bytes: the count, or -1 at the end. Never returns 0. */
    private int readOnce(byte[] buf, int max) throws IOException {
        if (file != null) {
            ByteBuffer bb = ByteBuffer.wrap(buf, 0, max);
            int n;
            do {
                n = file.read(bb);
            } while (n == 0);
            return n;
        }
        if (in == null) {
            throw new IOException("Bad file descriptor");
        }
        int n;
        do {
            n = in.read(buf, 0, max);
        } while (n == 0);
        return n;
    }

    private void awaitLocked() {
        try {
            lock.wait();
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    // --- The writer thread (writerThreadMain) ---------------------------------------------------------

    private void writerMain() {
        while (true) {
            long token;
            byte[] data;
            synchronized (lock) {
                while (!stop && !closeRequested && writes.isEmpty()) {
                    awaitLocked();
                }
                if (stop || (closeRequested && writes.isEmpty())) {
                    break;
                }
                QueuedWrite w = writes.peekFirst();
                token = w.token();
                data = w.bytes();
            }
            ChannelResult res = new ChannelResult(id(), token, ChannelResult.Op.WRITE, 0);
            try {
                writeAll(data);
                res.written = data.length;
            } catch (IOException | RuntimeException e) {
                res.err = Errno.errnoOf(e);
            }
            synchronized (lock) {
                writes.pollFirst();
            }
            Channels.post(res);
        }
        finish();
    }

    private void writeAll(byte[] data) throws IOException {
        if (file != null) {
            ByteBuffer bb = ByteBuffer.wrap(data);
            while (bb.hasRemaining()) {
                file.write(bb);
            }
            return;
        }
        if (out == null) {
            throw new IOException("Bad file descriptor");
        }
        out.write(data);
        out.flush();
    }

    private void finish() {
        List<long[]> rs;
        List<QueuedWrite> ws;
        boolean closed;
        long closeTok;
        synchronized (lock) {
            finished = true;
            rs = new ArrayList<>(reads);
            ws = new ArrayList<>(writes);
            reads.clear();
            writes.clear();
            closed = closeRequested;
            closeTok = closeToken;
            lock.notifyAll();
        }
        for (long[] r : rs) {
            postSimple(r[0], ChannelResult.Op.READ, Errno.ECANCELED);
        }
        for (QueuedWrite w : ws) {
            postSimple(w.token(), ChannelResult.Op.WRITE, Errno.ECANCELED);
        }
        int closeErr = 0;
        if (file != null && opts.owns) {
            if (closed && opts.truncateOnClose) {
                try {
                    file.truncate(file.position());
                } catch (IOException | RuntimeException e) {
                    closeErr = Errno.errnoOf(e);
                }
            }
            if (closed && opts.syncOnClose) {
                try {
                    file.force(true);
                } catch (IOException | RuntimeException e) {
                    if (closeErr == 0) {
                        closeErr = Errno.errnoOf(e);
                    }
                }
            }
        }
        if (opts.owns) {
            try {
                if (file != null) {
                    file.close();
                }
                if (in != null) {
                    in.close();
                }
                if (out != null) {
                    out.close();
                }
            } catch (IOException | RuntimeException e) {
                if (closeErr == 0) {
                    closeErr = Errno.errnoOf(e);
                }
            }
        } else if (out != null) {
            try {
                out.flush();
            } catch (IOException e) {
                // stdio: nothing to report
            }
        }
        if (closed) {
            postSimple(closeTok, ChannelResult.Op.CLOSE, closeErr);
        }
    }
}
