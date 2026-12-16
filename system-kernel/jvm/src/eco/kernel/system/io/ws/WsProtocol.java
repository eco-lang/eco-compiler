package eco.kernel.system.io.ws;

import eco.kernel.system.io.Errno;
import java.lang.ref.WeakReference;
import java.util.function.IntConsumer;

/**
 * The {@link WsCore.Port} of a WebSocket over a {@link WsConn}, installed as its protocol ({@code WsProtocol},
 * system-kernel/src/eco-system/WebSocket/WsProtocol.cpp:1290-1357). Reactor thread.
 */
public final class WsProtocol implements WsConn.Protocol, WsCore.Port {
    private final WsCore core;
    private byte[] preamble;
    private WsConn conn;

    public WsProtocol(WsCore core, byte[] preamble) {
        this.core = core;
        this.preamble = preamble == null ? WsFrame.NONE : preamble;
    }

    @Override
    public void onOpen(WsConn c) {
        conn = c;
        WeakReference<WsCore> weak = new WeakReference<>(core);
        c.addCloseHook(x -> {
            WsCore k = weak.get();
            if (k != null) {
                k.portClosed();
            }
        });
        if (preamble.length > 0) {
            byte[] b = preamble;
            preamble = WsFrame.NONE;
            c.write(b, null);
        }
        core.attach(this);
    }

    @Override
    public void onData(WsConn c, byte[] bytes) {
        core.portData(bytes, 0, bytes.length);
    }

    @Override
    public void onEof(WsConn c) {
        core.portEof();
    }

    @Override
    public void onError(WsConn c, int err, String code) {
        core.portError(err, code);
    }

    @Override
    public void onWritable(WsConn c) {
        core.portWritable();
    }

    @Override
    public void onTimer(WsConn c, int timerId) {
        core.portTimer(timerId);
    }

    @Override
    public void onCloseAll(WsConn c) {
        core.portClosed();
    }

    @Override
    public boolean wantsRead() {
        return core.wantsRead();
    }

    @Override
    public void portWrite(byte[] bytes, IntConsumer done) {
        if (conn == null) {
            if (done != null) {
                done.accept(Errno.ECANCELED);
            }
            return;
        }
        conn.write(bytes, done);
    }

    @Override
    public long portOutbound() {
        return conn != null ? conn.outbound() : 0;
    }

    @Override
    public void portSetDeadline(int timerId, long monoMs) {
        if (conn != null) {
            conn.setDeadline(timerId, monoMs);
        }
    }

    @Override
    public void portUpdateInterest() {
        if (conn != null) {
            conn.updateInterest();
        }
    }

    @Override
    public void portCloseGraceful(long drainMs) {
        if (conn != null) {
            conn.closeGraceful(drainMs);
        }
    }

    @Override
    public void portAbort() {
        if (conn != null) {
            conn.abort();
        }
    }
}
