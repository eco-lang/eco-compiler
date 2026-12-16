package eco.kernel.system.io.ws;

import eco.kernel.system.io.Errno;
import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import java.security.cert.Certificate;
import java.security.cert.CertificateException;
import java.security.cert.CertificateFactory;
import java.security.cert.X509Certificate;
import java.util.ArrayList;
import java.util.Collection;
import java.util.List;
import javax.net.ssl.SNIHostName;
import javax.net.ssl.SNIServerName;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLException;
import javax.net.ssl.SSLHandshakeException;
import javax.net.ssl.SSLParameters;
import javax.net.ssl.SSLSocket;
import javax.net.ssl.TrustManager;
import javax.net.ssl.TrustManagerFactory;
import javax.net.ssl.X509TrustManager;

/**
 * Client connections for {@code WebSocket.dial}: TCP connect and the TLS client settings
 * (system-kernel/src/eco-system/Tls/TlsContext.cpp {@code buildTlsClientConfig}, Socket/Conn.cpp connect
 * failures), over JDK sockets and JSSE. Blocking; called on service threads only.
 *
 * <p>JVM approximations (E8): TLS failures are mapped from JSSE exceptions to the OpenSSL-derived codes the
 * native kernel reports (verification codes {@code DEPTH_ZERO_SELF_SIGNED_CERT}, {@code
 * UNABLE_TO_VERIFY_LEAF_SIGNATURE}, {@code ERR_TLS_CERT_ALTNAME_INVALID}, ...); other handshake failures report
 * {@code ERR_SSL_*} codes derived from the JSSE alert, so their message text differs from OpenSSL's.
 */
public final class WsTls {
    private WsTls() {}

    /** {@code TlsClientConfig}. */
    public static final class ClientConfig {
        final SSLContext ctx;
        final String serverName;
        final boolean verify;
        final List<String> alpn;

        ClientConfig(SSLContext ctx, String serverName, boolean verify, List<String> alpn) {
            this.ctx = ctx;
            this.serverName = serverName;
            this.verify = verify;
            this.alpn = alpn;
        }
    }

    /** A failure: a code and a message ({@code TlsError}, or a connect failure). */
    public static final class Failure extends Exception {
        private static final long serialVersionUID = 1L;
        public final String code;

        public Failure(String code, String message) {
            super(message, null, false, false);
            this.code = code;
        }
    }

    private static final TrustManager[] TRUST_ALL = {new X509TrustManager() {
        @Override
        public void checkClientTrusted(X509Certificate[] chain, String authType) {}

        @Override
        public void checkServerTrusted(X509Certificate[] chain, String authType) {}

        @Override
        public X509Certificate[] getAcceptedIssuers() {
            return new X509Certificate[0];
        }
    }};

    /** {@code buildTlsClientConfig}: mode 0 system certificates, 1 those in {@code pem}, 2 none. */
    public static ClientConfig build(long mode, String pem, String serverName, List<String> alpn) throws Failure {
        for (String p : alpn) {
            if (p.isEmpty() || p.length() > 255) {
                throw new Failure("EINVAL", "alpn EINVAL: a protocol name must be 1 to 255 bytes");
            }
        }
        try {
            SSLContext ctx = SSLContext.getInstance("TLS");
            if (mode == 2) {
                ctx.init(null, TRUST_ALL, null);
            } else if (mode == 1) {
                CertificateFactory cf = CertificateFactory.getInstance("X.509");
                Collection<? extends Certificate> certs;
                try {
                    certs = cf.generateCertificates(new ByteArrayInputStream(pem.getBytes(StandardCharsets.UTF_8)));
                } catch (CertificateException e) {
                    certs = List.of();
                }
                if (certs.isEmpty()) {
                    throw new Failure("ERR_SSL_NO_CERTIFICATES", "trusted certificates: no certificate found");
                }
                KeyStore ks = KeyStore.getInstance(KeyStore.getDefaultType());
                ks.load(null, null);
                int i = 0;
                for (Certificate c : certs) {
                    ks.setCertificateEntry("c" + (i++), c);
                }
                TrustManagerFactory tmf = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
                tmf.init(ks);
                ctx.init(null, tmf.getTrustManagers(), null);
            } else {
                ctx.init(null, null, null);
            }
            return new ClientConfig(ctx, serverName, mode != 2, List.copyOf(alpn));
        } catch (Failure f) {
            throw f;
        } catch (Exception e) {
            throw new Failure("ERR_SSL_UNKNOWN", "SSL_CTX_new: " + e.getMessage());
        }
    }

    static boolean isIpLiteral(String name) {
        if (name.isEmpty()) {
            return false;
        }
        if (name.indexOf(':') >= 0) {
            return true;
        }
        return name.matches("[0-9]{1,3}(\\.[0-9]{1,3}){3}");
    }

    static String target(String address, long port) {
        return (address.indexOf(':') >= 0 ? "[" + address + "]" : address) + ":" + port;
    }

    /**
     * Connects to {@code address:port} within {@code timeoutMs} (0: none), then runs the TLS handshake when
     * {@code tls} is set. Throws a {@link Failure} with the native code and message.
     */
    public static WsTransport connect(String address, long port, long timeoutMs, ClientConfig tls) throws Failure {
        long deadline = timeoutMs > 0 ? java.lang.System.nanoTime() + timeoutMs * 1_000_000L : 0;
        String tgt = target(address, port);
        Socket s = new Socket();
        try {
            InetAddress a = InetAddress.getByName(address);
            s.connect(new InetSocketAddress(a, (int) port), (int) Math.min(Integer.MAX_VALUE, Math.max(0, timeoutMs)));
        } catch (SocketTimeoutException e) {
            close(s);
            throw new Failure("ETIMEDOUT", "connect ETIMEDOUT " + tgt);
        } catch (IOException e) {
            close(s);
            int err = Errno.errnoOf(e, Errno.ECONNREFUSED);
            throw new Failure(Errno.name(err), "connect " + Errno.name(err) + " " + tgt);
        }
        try {
            if (tls == null) {
                return new SocketTransport(s);
            }
            String host = tls.serverName.isEmpty() ? address : tls.serverName;
            SSLSocket ss = (SSLSocket) tls.ctx.getSocketFactory().createSocket(s, host, (int) port, true);
            SSLParameters p = ss.getSSLParameters();
            if (!tls.serverName.isEmpty() && !isIpLiteral(tls.serverName)) {
                List<SNIServerName> sni = new ArrayList<>();
                sni.add(new SNIHostName(tls.serverName));
                p.setServerNames(sni);
            }
            if (tls.verify) {
                p.setEndpointIdentificationAlgorithm("HTTPS");
            }
            if (!tls.alpn.isEmpty()) {
                p.setApplicationProtocols(tls.alpn.toArray(new String[0]));
            }
            ss.setSSLParameters(p);
            if (deadline != 0) {
                long left = (deadline - java.lang.System.nanoTime()) / 1_000_000L;
                if (left <= 0) {
                    close(ss);
                    throw new Failure("ETIMEDOUT", "connect ETIMEDOUT " + tgt);
                }
                ss.setSoTimeout((int) Math.min(Integer.MAX_VALUE, left));
            }
            try {
                ss.startHandshake();
            } catch (SocketTimeoutException e) {
                close(ss);
                throw new Failure("ETIMEDOUT", "connect ETIMEDOUT " + tgt);
            } catch (IOException e) {
                close(ss);
                throw tlsFailure(e, tls);
            }
            ss.setSoTimeout(0);
            return new SocketTransport(ss);
        } catch (Failure f) {
            throw f;
        } catch (IOException e) {
            close(s);
            int err = Errno.errnoOf(e, Errno.ECONNRESET);
            throw new Failure(Errno.name(err), "connect " + Errno.name(err) + " " + tgt);
        }
    }

    private static Failure tlsFailure(IOException e, ClientConfig tls) {
        Throwable c = e;
        CertificateException ce = null;
        while (c != null) {
            if (c instanceof CertificateException x) {
                ce = x;
            }
            c = c.getCause();
        }
        String text = String.valueOf(e.getMessage());
        if (ce != null || text.contains("PKIX") || text.contains("certificate")) {
            String m = ce != null ? String.valueOf(ce.getMessage()) : text;
            if (m.startsWith("No subject alternative") || m.startsWith("No name matching")) {
                boolean ip = isIpLiteral(tls.serverName);
                return new Failure("ERR_TLS_CERT_ALTNAME_INVALID", "Hostname/IP does not match certificate's altnames: "
                        + (ip ? "IP: " : "Host: ") + tls.serverName
                        + (ip ? " is not in the cert's list" : " is not in the cert's altnames"));
            }
            if (m.contains("expired")) {
                return new Failure("CERT_HAS_EXPIRED", "certificate has expired");
            }
            if (m.contains("not yet valid")) {
                return new Failure("CERT_NOT_YET_VALID", "certificate is not yet valid");
            }
            return new Failure("UNABLE_TO_VERIFY_LEAF_SIGNATURE", "unable to verify the first certificate");
        }
        if (e instanceof SSLHandshakeException || e instanceof SSLException) {
            String m = text.toLowerCase(java.util.Locale.ROOT);
            if (m.contains("no_application_protocol") || m.contains("application protocol")) {
                return new Failure("ERR_SSL_TLSV1_ALERT_NO_APPLICATION_PROTOCOL", text);
            }
            if (m.contains("handshake_failure")) {
                return new Failure("ERR_SSL_SSLV3_ALERT_HANDSHAKE_FAILURE", text);
            }
            if (m.contains("remote host terminated") || m.contains("connection reset")) {
                return new Failure("ECONNRESET", "Client network socket disconnected before secure TLS connection was established");
            }
            return new Failure("ERR_SSL_UNKNOWN", text);
        }
        int err = Errno.errnoOf(e, Errno.ECONNRESET);
        return new Failure(Errno.name(err), Errno.strerror(err));
    }

    private static void close(Socket s) {
        try {
            s.close();
        } catch (IOException e) {
            // already closed
        }
    }
}
