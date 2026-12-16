package eco.kernel.system.io.ws;

import eco.kernel.system.io.Errno;
import java.util.concurrent.ScheduledFuture;
import java.util.function.IntConsumer;

/**
 * The {@link WsCore.Port} of one HTTP/2 stream that carries a WebSocket: a port of {@code H2StreamPort}
 * (system-kernel/src/eco-system/WebSocket/H2StreamPort.cpp). Received bytes are held until the codec wants
 * them and reported consumed to the tunnel only as it takes them; the peer's END_STREAM reaches the codec after
 * them. The {@link H2StreamPort} methods may be called from any thread and are re-run on the reactor.
 */
public final class WsH2Port implements H2StreamPort, WsCore.Port {
    private final WsCore core;
    private H2Tunnel tunnel;
    private boolean bound;
    private boolean gone;
    private boolean ending;
    private boolean endPending;
    private boolean eofGiven;
    private boolean delivering;
    private byte[] in = WsFrame.NONE;
    private final long[] deadlines = new long[WsConn.MAX_TIMERS];
    private ScheduledFuture<?> timer;

    public WsH2Port(WsCore core) {
        this.core = core;
    }

    // --- H2StreamPort (any thread) ----------------------------------------------------------------

    @Override
    public void bind(H2Tunnel t, byte[] buffered) {
        run(() -> bindNow(t, buffered));
    }

    @Override
    public void streamData(byte[] bytes) {
        run(() -> {
            if (gone || bytes.length == 0) {
                return;
            }
            in = cat(in, bytes);
            deliver();
        });
    }

    @Override
    public void streamEnd() {
        run(() -> {
            if (gone) {
                return;
            }
            endPending = true;
            deliver();
        });
    }

    @Override
    public void streamReset(int code) {
        run(() -> resetNow(code));
    }

    @Override
    public void streamWritable() {
        run(() -> {
            if (gone || !bound) {
                return;
            }
            core.portWritable();
        });
    }

    private static void run(Runnable r) {
        if (WsReactor.onReactor()) {
            r.run();
        } else {
            WsReactor.submit(r);
        }
    }

    private static byte[] cat(byte[] a, byte[] b) {
        if (a.length == 0) {
            return b;
        }
        byte[] r = java.util.Arrays.copyOf(a, a.length + b.length);
        System.arraycopy(b, 0, r, a.length, b.length);
        return r;
    }

    // --- Reactor ------------------------------------------------------------------------------------

    void bindNow(H2Tunnel t, byte[] buffered) {
        if (!gone && t != null) {
            tunnel = t;
        }
        if (t == null) {
            gone = true;
        }
        in = cat(buffered == null ? WsFrame.NONE : buffered, in);
        bound = true;
        core.attach(this);
        if (gone) {
            in = WsFrame.NONE;
            core.portClosed();
            return;
        }
        deliver();
    }

    private void deliver() {
        if (delivering || !bound || gone) {
            return;
        }
        delivering = true;
        while (!gone && in.length > 0 && core.wantsRead()) {
            byte[] chunk = in;
            in = WsFrame.NONE;
            core.portData(chunk, 0, chunk.length);
            if (tunnel != null && !gone) {
                tunnel.tunnelConsume(chunk.length);
            }
        }
        if (!gone && in.length == 0 && endPending && !eofGiven) {
            eofGiven = true;
            core.portEof();
        }
        delivering = false;
    }

    void resetNow(int code) {
        if (gone) {
            return;
        }
        if (code == 0) {
            deliver();
        }
        gone = true;
        tunnel = null;
        in = WsFrame.NONE;
        java.util.Arrays.fill(deadlines, 0);
        if (timer != null) {
            timer.cancel(false);
            timer = null;
        }
        if (bound) {
            core.portClosed();
        }
    }

    @Override
    public void portWrite(byte[] bytes, IntConsumer done) {
        if (gone || ending || tunnel == null) {
            if (done != null) {
                done.accept(Errno.ECANCELED);
            }
            return;
        }
        boolean ok = tunnel.tunnelWrite(bytes);
        if (done != null) {
            done.accept(ok ? 0 : Errno.ECANCELED);
        }
    }

    @Override
    public long portOutbound() {
        return tunnel != null && !gone ? tunnel.tunnelQueued() : 0;
    }

    @Override
    public void portSetDeadline(int timerId, long monoMs) {
        if (timerId < 0 || timerId >= WsConn.MAX_TIMERS || timerId == WsConn.TIMER_DRAIN) {
            return;
        }
        if (gone && monoMs != 0) {
            return;
        }
        deadlines[timerId] = monoMs > 0 ? monoMs : 0;
        armTimer();
    }

    @Override
    public void portUpdateInterest() {
        deliver();
    }

    @Override
    public void portCloseGraceful(long drainMs) {
        if (gone || ending) {
            return;
        }
        ending = true;
        if (tunnel != null) {
            tunnel.tunnelEnd();
        }
        if (gone) {
            return;
        }
        deadlines[WsConn.TIMER_DRAIN] = WsReactor.nowMs() + (drainMs > 0 ? drainMs : WsCore.DRAIN_MS);
        armTimer();
    }

    @Override
    public void portAbort() {
        if (gone) {
            return;
        }
        H2Tunnel t = tunnel;
        if (t != null) {
            t.tunnelReset(CANCEL);
        }
        resetNow(CANCEL);
    }

    private void armTimer() {
        long earliest = 0;
        for (long d : deadlines) {
            if (d > 0 && (earliest == 0 || d < earliest)) {
                earliest = d;
            }
        }
        if (timer != null) {
            timer.cancel(false);
            timer = null;
        }
        if (earliest == 0 || gone) {
            return;
        }
        timer = WsReactor.at(earliest, this::fire);
    }

    private void fire() {
        timer = null;
        long now = WsReactor.nowMs();
        for (int round = 0; round < 2 * WsConn.MAX_TIMERS; ++round) {
            int id = -1;
            for (int i = 0; i < WsConn.MAX_TIMERS; ++i) {
                if (deadlines[i] > 0 && deadlines[i] <= now && (id < 0 || deadlines[i] < deadlines[id])) {
                    id = i;
                }
            }
            if (id < 0) {
                break;
            }
            deadlines[id] = 0;
            if (gone) {
                continue;
            }
            if (id == WsConn.TIMER_DRAIN) {
                portAbort();
            } else {
                core.portTimer(id);
            }
        }
        if (!gone) {
            armTimer();
        }
    }
}
