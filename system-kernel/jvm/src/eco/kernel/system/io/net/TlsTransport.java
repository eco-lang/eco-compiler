package eco.kernel.system.io.net;

import eco.kernel.system.io.Errno;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.SocketChannel;
import java.util.List;
import java.util.Locale;
import javax.net.ssl.SNIHostName;
import javax.net.ssl.SSLEngine;
import javax.net.ssl.SSLEngineResult;
import javax.net.ssl.SSLException;
import javax.net.ssl.SSLParameters;
import javax.net.ssl.SSLSession;

/**
 * The TLS {@link Transport} of a connection (a port of system-kernel/src/eco-system/Tls/TlsTransport.cpp over
 * {@link SSLEngine}, which is OpenSSL-with-memory-BIOs in all but name): ciphertext read from the socket is fed to
 * the engine, ciphertext it produces is kept as pending output and sent as the socket takes it.
 *
 * <p>The handshake sends each flight before waiting for the peer and reports completion once the last flight is on
 * the socket. A write takes at most 64 KiB of plaintext and none while earlier output is pending. Ending the write
 * direction queues a close_notify (after a completed, unfailed handshake), then shuts the socket's write side once
 * the output is out. A failed send breaks the transport. A close_notify, or a FIN without one, is the end of input.
 *
 * <p>Failures: a client's failed verification gives the code of {@link TlsConfig.VerifyFailure}; a TLS protocol
 * failure gives {@code ERR_SSL_<OpenSSL reason>} (JSSE's messages are mapped to OpenSSL's reasons where the cause is
 * unambiguous, alerts by their OpenSSL names); a handshake the peer abandons with neither gives ECONNRESET
 * "Client network socket disconnected before secure TLS connection was established"; socket failures their errno.
 * Reactor thread.
 */
public final class TlsTransport extends Transport {
    private static final int MAX_PLAIN = 64 * 1024;
    private static final String DISCONNECTED =
            "Client network socket disconnected before secure TLS connection was established";

    private final SocketChannel ch;
    private final SSLEngine engine;
    private final boolean isServer;
    private ByteBuffer netIn;
    private ByteBuffer appIn;
    private ByteBuffer out = ByteBuffer.allocate(0);
    private boolean hsDone;
    private boolean sockEof;
    private boolean readEof;
    private boolean broken;
    private int sendErrNo;
    private String sendErrCode = "", sendErrMessage = "";
    private boolean fatal;

    private enum Shut { NONE, PENDING, DONE }

    private Shut shut = Shut.NONE;

    private TlsTransport(SocketChannel ch, SSLEngine engine, boolean isServer) {
        this.ch = ch;
        this.engine = engine;
        this.isServer = isServer;
        SSLSession s = engine.getSession();
        netIn = ByteBuffer.allocate(s.getPacketBufferSize());
        netIn.flip();
        appIn = ByteBuffer.allocate(s.getApplicationBufferSize());
        appIn.flip();
    }

    /** {@code makeTlsClientFactory}. */
    public static Transport.Factory clientFactory(TlsConfig.Client cfg) {
        return (ch, isServer) -> {
            SSLEngine e = cfg.ctx().createSSLEngine();
            e.setUseClientMode(true);
            SSLParameters p = e.getSSLParameters();
            p.setProtocols(TlsConfig.PROTOCOLS);
            String name = cfg.serverName();
            if (!name.isEmpty() && !cfg.ipLiteral()) {
                try {
                    p.setServerNames(List.of(new SNIHostName(name)));
                } catch (IllegalArgumentException ex) {
                    // a name SNI cannot carry: sent without SNI; verification still checks it
                }
            }
            if (!cfg.alpn().isEmpty()) {
                p.setApplicationProtocols(cfg.alpn().toArray(new String[0]));
            }
            e.setSSLParameters(p);
            return new TlsTransport(ch, e, false);
        };
    }

    /** {@code makeTlsServerFactory}. */
    public static Transport.Factory serverFactory(TlsConfig.Server cfg) {
        return (ch, isServer) -> {
            SSLEngine e = cfg.ctx().createSSLEngine();
            e.setUseClientMode(false);
            SSLParameters p = e.getSSLParameters();
            p.setProtocols(TlsConfig.PROTOCOLS);
            if (cfg.h2Ciphers()) {
                p.setCipherSuites(H2_SUITES);
            }
            e.setSSLParameters(p);
            if (!cfg.alpn().isEmpty()) {
                List<String> mine = cfg.alpn();
                boolean noAck = cfg.alpnNoAck();
                e.setHandshakeApplicationProtocolSelector((engine, offered) -> {
                    if (offered == null || offered.isEmpty()) {
                        return "";
                    }
                    for (String m : mine) {
                        if (offered.contains(m)) {
                            return m;
                        }
                    }
                    return noAck ? "" : null; // null: fatal no_application_protocol
                });
            }
            return new TlsTransport(ch, e, true);
        };
    }

    private static final String[] H2_SUITES = {
        "TLS_AES_128_GCM_SHA256", "TLS_AES_256_GCM_SHA384", "TLS_CHACHA20_POLY1305_SHA256",
        "TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256", "TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256",
        "TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384", "TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384",
        "TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256", "TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256",
    };

    // --- Output -------------------------------------------------------------------------------------------

    private void append(ByteBuffer produced) {
        produced.flip();
        if (!produced.hasRemaining()) {
            return;
        }
        ByteBuffer n = ByteBuffer.allocate(out.remaining() + produced.remaining());
        n.put(out).put(produced).flip();
        out = n;
    }

    private boolean outPending() {
        return out.hasRemaining();
    }

    /** Sends pending output: 0 nothing left, 1 would block, -2 broken. */
    private int sendOut() {
        if (broken) {
            return -2;
        }
        while (out.hasRemaining()) {
            int put;
            try {
                put = ch.write(out);
            } catch (IOException e) {
                broken = true;
                out = ByteBuffer.allocate(0);
                failIo(e);
                sendErrNo = errNo;
                sendErrCode = errCode;
                sendErrMessage = errMessage;
                return -2;
            }
            if (put == 0) {
                return 1;
            }
        }
        return 0;
    }

    /** Reads one chunk into netIn: the count, 0 at the socket's EOF, -1 would block, -2 failed. */
    private int fill() {
        netIn.compact();
        if (!netIn.hasRemaining()) {
            ByteBuffer bigger = ByteBuffer.allocate(netIn.capacity() * 2);
            netIn.flip();
            bigger.put(netIn);
            netIn = bigger;
        }
        int got;
        try {
            got = ch.read(netIn);
        } catch (IOException e) {
            netIn.flip();
            failIo(e);
            return -2;
        }
        netIn.flip();
        if (got < 0) {
            sockEof = true;
            return 0;
        }
        return got == 0 ? -1 : got;
    }

    private int sendFailure() {
        errNo = sendErrNo;
        errCode = sendErrCode;
        errMessage = sendErrMessage;
        return -2;
    }

    private void runTasks() {
        Runnable t;
        while ((t = engine.getDelegatedTask()) != null) {
            t.run();
        }
    }

    private void wrapEmpty() throws SSLException {
        ByteBuffer dst = ByteBuffer.allocate(engine.getSession().getPacketBufferSize());
        while (true) {
            SSLEngineResult r = engine.wrap(ByteBuffer.allocate(0), dst);
            if (r.getStatus() == SSLEngineResult.Status.BUFFER_OVERFLOW) {
                dst = ByteBuffer.allocate(dst.capacity() * 2);
                continue;
            }
            append(dst);
            if (r.getHandshakeStatus() == SSLEngineResult.HandshakeStatus.FINISHED) {
                hsDone = true;
            }
            return;
        }
    }

    /** Unwraps netIn into appIn: the engine result, or null on underflow (more input needed). */
    private SSLEngineResult unwrapOnce() throws SSLException {
        appIn.compact();
        try {
            while (true) {
                SSLEngineResult r = engine.unwrap(netIn, appIn);
                if (r.getStatus() == SSLEngineResult.Status.BUFFER_OVERFLOW) {
                    ByteBuffer bigger = ByteBuffer.allocate(appIn.capacity() * 2);
                    appIn.flip();
                    bigger.put(appIn);
                    appIn = bigger;
                    continue;
                }
                if (r.getHandshakeStatus() == SSLEngineResult.HandshakeStatus.FINISHED) {
                    hsDone = true;
                }
                if (r.getStatus() == SSLEngineResult.Status.BUFFER_UNDERFLOW) {
                    return null;
                }
                return r;
            }
        } finally {
            appIn.flip();
        }
    }

    // --- Transport ------------------------------------------------------------------------------------------

    @Override
    public int handshake() {
        wantRead = wantWrite = false;
        try {
            for (;;) {
                int f = sendOut();
                if (f < 0) {
                    return -1;
                }
                if (f == 1) {
                    wantWrite = true;
                    return 1;
                }
                if (hsDone) {
                    return 0;
                }
                SSLEngineResult.HandshakeStatus hs = engine.getHandshakeStatus();
                switch (hs) {
                    case NOT_HANDSHAKING, FINISHED -> {
                        if (engine.getSession().getProtocol().startsWith("TLS")) {
                            hsDone = true;
                            continue;
                        }
                        engine.beginHandshake();
                    }
                    case NEED_TASK -> runTasks();
                    case NEED_WRAP -> {
                        wrapEmpty();
                        if (engine.isOutboundDone() && !hsDone) {
                            handshakeFailed(null);
                            return -1;
                        }
                    }
                    case NEED_UNWRAP, NEED_UNWRAP_AGAIN -> {
                        SSLEngineResult r = netIn.hasRemaining() || hs == SSLEngineResult.HandshakeStatus
                                .NEED_UNWRAP_AGAIN ? unwrapOnce() : null;
                        if (r != null) {
                            if (r.getStatus() == SSLEngineResult.Status.CLOSED && !hsDone) {
                                handshakeFailed(null);
                                return -1;
                            }
                            continue;
                        }
                        if (sockEof) {
                            handshakeFailed(null);
                            return -1;
                        }
                        f = sendOut();
                        if (f < 0) {
                            return -1;
                        }
                        if (f == 1) {
                            wantWrite = true;
                            return 1;
                        }
                        int g = fill();
                        if (g >= 0) {
                            continue;
                        }
                        if (g == -1) {
                            wantRead = true;
                            return 1;
                        }
                        return -1;
                    }
                    default -> {
                        return -1;
                    }
                }
            }
        } catch (SSLException | RuntimeException e) {
            handshakeFailed(e);
            return -1;
        }
    }

    @Override
    public int read(byte[] buf, int off, int len) {
        wantRead = wantWrite = false;
        if (readEof) {
            return 0;
        }
        sendOut();
        try {
            for (;;) {
                if (appIn.hasRemaining()) {
                    int n = Math.min(len, appIn.remaining());
                    appIn.get(buf, off, n);
                    return n;
                }
                if (netIn.hasRemaining()) {
                    SSLEngineResult r = unwrapOnce();
                    if (r != null) {
                        if (r.getStatus() == SSLEngineResult.Status.CLOSED) {
                            readEof = true;
                            if (engine.getHandshakeStatus() == SSLEngineResult.HandshakeStatus.NEED_WRAP
                                    && !engine.isOutboundDone()) {
                                wrapEmpty();
                                sendOut();
                            }
                            return 0;
                        }
                        afterRecord();
                        continue;
                    }
                }
                if (sockEof) {
                    readEof = true;
                    return 0;
                }
                int g = fill();
                if (g > 0) {
                    continue;
                }
                if (g == 0) {
                    readEof = true; // a FIN without close_notify is the end of input (SSL_OP_IGNORE_UNEXPECTED_EOF)
                    return 0;
                }
                if (g == -1) {
                    wantRead = true;
                    return -1;
                }
                return -2;
            }
        } catch (SSLException | RuntimeException e) {
            protocolFailed(e);
            return -2;
        }
    }

    /** Answers what a post-handshake record asks for (a key update, a ticket's tasks). */
    private void afterRecord() throws SSLException {
        for (int i = 0; i < 8; i++) {
            SSLEngineResult.HandshakeStatus hs = engine.getHandshakeStatus();
            if (hs == SSLEngineResult.HandshakeStatus.NEED_TASK) {
                runTasks();
            } else if (hs == SSLEngineResult.HandshakeStatus.NEED_WRAP) {
                wrapEmpty();
                sendOut();
            } else {
                return;
            }
        }
    }

    @Override
    public int write(byte[] buf, int off, int len) {
        wantRead = wantWrite = false;
        if (broken) {
            return sendFailure();
        }
        int f = sendOut();
        if (f < 0) {
            return sendFailure();
        }
        if (f == 1) {
            wantWrite = true;
            return -1;
        }
        int chunk = Math.min(len, MAX_PLAIN);
        ByteBuffer src = ByteBuffer.wrap(buf, off, chunk);
        try {
            while (src.hasRemaining()) {
                ByteBuffer dst = ByteBuffer.allocate(engine.getSession().getPacketBufferSize());
                SSLEngineResult r = engine.wrap(src, dst);
                if (r.getStatus() == SSLEngineResult.Status.BUFFER_OVERFLOW) {
                    continue;
                }
                append(dst);
                if (r.getStatus() == SSLEngineResult.Status.CLOSED) {
                    return failErrno(Errno.EPIPE);
                }
            }
        } catch (SSLException | RuntimeException e) {
            protocolFailed(e);
            return -2;
        }
        if (sendOut() < 0) {
            return sendFailure();
        }
        return chunk;
    }

    @Override
    public int shutdownWrite() {
        wantRead = wantWrite = false;
        if (shut == Shut.DONE) {
            return 0;
        }
        if (shut == Shut.NONE) {
            shut = Shut.PENDING;
            if (hsDone && !fatal && !broken) {
                try {
                    engine.closeOutbound();
                    wrapEmpty();
                } catch (SSLException | RuntimeException e) {
                    // as SSL_shutdown's result: ignored
                }
            }
        }
        int rc = flush();
        if (rc == 1) {
            return 1;
        }
        return rc < 0 ? -1 : 0;
    }

    @Override
    public boolean hasPendingWrite() {
        if (broken) {
            return false;
        }
        return outPending() || shut == Shut.PENDING;
    }

    @Override
    public int flush() {
        wantRead = wantWrite = false;
        if (broken) {
            shut = Shut.DONE;
            return sendFailure();
        }
        int f = sendOut();
        if (f == 1) {
            wantWrite = true;
            return 1;
        }
        if (f < 0) {
            shut = Shut.DONE;
            return sendFailure();
        }
        if (shut == Shut.PENDING) {
            shut = Shut.DONE;
            try {
                ch.shutdownOutput();
            } catch (IOException e) {
                return failIo(e);
            }
        }
        return 0;
    }

    @Override
    public SocketEvent.TlsInfo info() {
        if (!hsDone) {
            return null;
        }
        SSLSession s = engine.getSession();
        String alpn = engine.getApplicationProtocol();
        return new SocketEvent.TlsInfo(s.getProtocol(), alpn == null ? "" : alpn, cipherName(s.getCipherSuite()));
    }

    /** OpenSSL's name of a JSSE cipher suite: TLS 1.3 names are shared; TLS 1.2 ECDHE suites are renamed. */
    static String cipherName(String jsse) {
        if (!jsse.contains("_WITH_")) {
            return jsse;
        }
        String s = jsse.replace("TLS_", "");
        String[] kx = s.split("_WITH_");
        String k = kx[0].replace("ECDHE_ECDSA", "ECDHE-ECDSA").replace("ECDHE_RSA", "ECDHE-RSA")
                .replace("DHE_RSA", "DHE-RSA");
        String c = kx[1].replace("AES_128_GCM_SHA256", "AES128-GCM-SHA256")
                .replace("AES_256_GCM_SHA384", "AES256-GCM-SHA384")
                .replace("CHACHA20_POLY1305_SHA256", "CHACHA20-POLY1305")
                .replace("AES_128_CBC_SHA256", "AES128-SHA256").replace("AES_256_CBC_SHA384", "AES256-SHA384");
        if (k.equals("RSA")) {
            return c;
        }
        return k + "-" + c;
    }

    // --- Failures (TlsTransport.cpp handshakeFailed / protocolFailed) ------------------------------------

    private void handshakeFailed(Exception e) {
        fatal = true;
        TlsConfig.VerifyFailure vf = verifyFailure(e);
        if (vf != null && !isServer) {
            errNo = 0;
            errCode = vf.code;
            errMessage = vf.getMessage();
        } else if (e instanceof SSLException) {
            errNo = 0;
            String reason = reasonOf(e);
            errCode = TlsConfig.code(reason);
            errMessage = "error:0A000000:SSL routines::" + reason;
        } else if (errCode.isEmpty()) {
            errNo = Errno.ECONNRESET;
            errCode = "ECONNRESET";
            errMessage = DISCONNECTED;
        }
        // What JSSE queued, best effort: after a failure in TLS 1.3 that can be the rest of the server's flight
        // and then the alert, so wrap until the engine has nothing more to say.
        for (int i = 0; i < 8 && !engine.isOutboundDone(); i++) {
            try {
                wrapEmpty();
            } catch (SSLException | RuntimeException ex) {
                break;
            }
            if (engine.getHandshakeStatus() != SSLEngineResult.HandshakeStatus.NEED_WRAP) {
                break;
            }
        }
        sendOut();
    }

    private void protocolFailed(Exception e) {
        fatal = true;
        if (e instanceof SSLException) {
            errNo = 0;
            String reason = reasonOf(e);
            errCode = TlsConfig.code(reason);
            errMessage = "error:0A000000:SSL routines::" + reason;
        } else {
            failErrno(Errno.ECONNRESET);
        }
    }

    private static TlsConfig.VerifyFailure verifyFailure(Throwable t) {
        for (int i = 0; t != null && i < 10; i++, t = t.getCause()) {
            if (t instanceof TlsConfig.VerifyFailure vf) {
                return vf;
            }
        }
        return null;
    }

    /** OpenSSL's reason for a JSSE failure: alerts by OpenSSL's names, a few local failures by their reasons. */
    static String reasonOf(Throwable e) {
        String m = e.getMessage() == null ? "" : e.getMessage();
        String alertPrefix = "Received fatal alert: ";
        int at = m.indexOf(alertPrefix);
        if (at >= 0) {
            return alertReason(m.substring(at + alertPrefix.length()).trim());
        }
        String l = m.toLowerCase(Locale.ROOT);
        if (l.contains("unsupported or unrecognized ssl message")) {
            return "wrong version number";
        }
        if (l.contains("no appropriate protocol") || l.contains("protocol versions")
                || l.contains("not accepted by")) {
            return "unsupported protocol";
        }
        if (l.contains("no cipher suites in common") || l.contains("no negotiable cipher")) {
            return "no shared cipher";
        }
        if (l.contains("application layer protocol")) {
            return "no application protocol";
        }
        if (l.contains("bad record mac") || l.contains("tag mismatch")) {
            return "decryption failed or bad record mac";
        }
        if (l.contains("record_overflow") || l.contains("input record or packet is too large")) {
            return "packet length too long";
        }
        if (l.contains("unexpected")) {
            return "unexpected message";
        }
        return "handshake failure";
    }

    /** OpenSSL's reason string for a received alert ({@code SSL_R_SSLV3_ALERT_*} / {@code SSL_R_TLSV1_ALERT_*}). */
    static String alertReason(String alert) {
        String a = alert.toLowerCase(Locale.ROOT);
        String words = a.replace('_', ' ');
        return switch (a) {
            case "close_notify", "unexpected_message", "bad_record_mac", "decompression_failure",
                    "handshake_failure", "no_certificate", "bad_certificate", "unsupported_certificate",
                    "certificate_revoked", "certificate_expired", "certificate_unknown", "illegal_parameter" ->
                "sslv3 alert " + words;
            case "certificate_required", "missing_extension" -> "tlsv13 alert " + words;
            case "no_application_protocol" -> "tlsv1 alert no application protocol";
            default -> "tlsv1 alert " + words;
        };
    }
}
