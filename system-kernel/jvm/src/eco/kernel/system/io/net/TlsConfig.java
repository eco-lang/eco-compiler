package eco.kernel.system.io.net;

import java.io.IOException;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.nio.file.DirectoryStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.KeyStore;
import java.security.PrivateKey;
import java.security.Signature;
import java.security.cert.CertificateException;
import java.security.cert.X509Certificate;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import javax.net.ssl.KeyManagerFactory;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLEngine;
import javax.net.ssl.X509ExtendedTrustManager;

/**
 * TLS configurations for {@code Socket.Tls} (a port of system-kernel/src/eco-system/Tls/TlsContext.cpp over JSSE).
 *
 * <p>A client configuration is chosen by a verification mode: 0 the system's certificate authorities (read as
 * OpenSSL reads them: {@code SSL_CERT_FILE} / {@code SSL_CERT_DIR}, else OpenSSL's default paths, else the first
 * existing bundle of a fixed list; built once and shared), 1 only the caller's PEM certificates
 * ({@code ERR_SSL_NO_CERTIFICATES} when none can be read), 2 no verification. Verification itself is OpenSSL's, done
 * by {@link Verifier}: JSSE's own would accept a trusted leaf that is not self-signed and reports different reasons.
 * A server configuration holds the chain (leaf first) and key, and its ALPN list (the server picks the first of its
 * own protocols the client offers; with none, a fatal no_application_protocol alert unless {@code alpnNoAck}).
 * Every context speaks TLS 1.2 and 1.3 only. Building may read files: service threads.
 */
public final class TlsConfig {
    private TlsConfig() {}

    /** A failure to build a configuration: a Node-style code ({@code ERR_SSL_...}, {@code EINVAL}) and a message. */
    public static final class TlsError extends Exception {
        private static final long serialVersionUID = 1L;
        public final String code;

        public TlsError(String code, String message) {
            super(message);
            this.code = code;
        }
    }

    /** The TLS settings of one client connection ({@code TlsClientConfig}). */
    public record Client(SSLContext ctx, String serverName, boolean verify, boolean ipLiteral, List<String> alpn,
            Verifier verifier) {}

    /** The TLS settings of a listener ({@code TlsServerConfig}). */
    public record Server(SSLContext ctx, List<String> alpn, boolean alpnNoAck, boolean h2Ciphers) {}

    static final String[] PROTOCOLS = {"TLSv1.3", "TLSv1.2"};

    private static volatile List<X509Certificate> systemCas;

    private static void checkAlpn(List<String> alpn) throws TlsError {
        for (String p : alpn) {
            int n = p.getBytes(StandardCharsets.UTF_8).length;
            if (n == 0 || n > 255) {
                throw new TlsError("EINVAL", "alpn EINVAL: a protocol name must be 1 to 255 bytes");
            }
        }
    }

    /** Whether {@code name} parses as an IPv4 or IPv6 address ({@code a2i_IPADDRESS}). */
    static boolean isIpLiteral(String name) {
        return !name.isEmpty() && (NetAddr.parseIPv4(name) != null || NetAddr.parseIPv6(name) != null);
    }

    private static SSLContext context(javax.net.ssl.KeyManager[] km, javax.net.ssl.TrustManager[] tm)
            throws TlsError {
        try {
            SSLContext c = SSLContext.getInstance("TLS");
            c.init(km, tm, null);
            return c;
        } catch (java.security.GeneralSecurityException e) {
            throw new TlsError("ERR_SSL_UNKNOWN", "SSL_CTX_new: " + e.getMessage());
        }
    }

    /** {@code buildTlsClientConfig}. */
    public static Client client(long mode, String pem, String serverName, List<String> alpn) throws TlsError {
        checkAlpn(alpn);
        boolean ip = isIpLiteral(serverName);
        List<X509Certificate> trusted;
        if (mode == 1) {
            Pem.Certs got = Pem.certificates(pem);
            if (got.certs().isEmpty()) {
                throw new TlsError("ERR_SSL_NO_CERTIFICATES", "trusted certificates: no certificate found"
                        + (got.stopReason().isEmpty() ? "" : " (error:PEM routines::" + got.stopReason() + ")"));
            }
            trusted = got.certs();
        } else if (mode == 2) {
            trusted = List.of();
        } else {
            trusted = systemCertificates();
        }
        boolean verify = mode != 2;
        Verifier v = new Verifier(trusted, verify, serverName, ip);
        SSLContext ctx = context(null, new javax.net.ssl.TrustManager[] {v});
        return new Client(ctx, serverName, verify, ip, List.copyOf(alpn), v);
    }

    /** {@code buildTlsServerConfig}: the chain (leaf first) and key, answering ALPN with {@code alpn}. */
    public static Server server(String chainPem, String keyPem, List<String> alpn, boolean alpnNoAck,
            boolean h2Ciphers) throws TlsError {
        checkAlpn(alpn);
        Pem.Certs chain = Pem.certificates(chainPem);
        if (chain.certs().isEmpty()) {
            throw new TlsError(code(chain.stopReason()), "certificateChain: error:PEM routines::"
                    + chain.stopReason());
        }
        PrivateKey key;
        try {
            key = Pem.privateKey(keyPem);
        } catch (Pem.PemException e) {
            throw new TlsError(code(e.reason), "privateKey: error:PEM routines::" + e.reason);
        }
        if (!matches(key, chain.certs().get(0))) {
            throw new TlsError("ERR_SSL_KEY_VALUES_MISMATCH",
                    "privateKey: error:05800074:x509 certificate routines::key values mismatch");
        }
        try {
            KeyStore ks = KeyStore.getInstance("PKCS12");
            ks.load(null, null);
            char[] pw = "eco".toCharArray();
            ks.setKeyEntry("server", key, pw, chain.certs().toArray(new X509Certificate[0]));
            KeyManagerFactory kmf = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm());
            kmf.init(ks, pw);
            return new Server(context(kmf.getKeyManagers(), null), List.copyOf(alpn), alpnNoAck, h2Ciphers);
        } catch (java.security.GeneralSecurityException | IOException e) {
            throw new TlsError("ERR_SSL_UNKNOWN", "privateKey: " + e.getMessage());
        }
    }

    /** "ERR_SSL_" and OpenSSL's reason upper-cased with spaces as '_' ({@code tlsErrorCode}). */
    static String code(String reason) {
        if (reason == null || reason.isEmpty()) {
            return "ERR_SSL_UNKNOWN";
        }
        return "ERR_SSL_" + reason.toUpperCase(Locale.ROOT).replace(' ', '_');
    }

    /** Whether {@code key} is the private half of {@code cert}'s public key ({@code SSL_CTX_check_private_key}). */
    private static boolean matches(PrivateKey key, X509Certificate cert) {
        String alg = switch (key.getAlgorithm()) {
            case "EC" -> "SHA256withECDSA";
            case "RSA" -> "SHA256withRSA";
            case "Ed25519", "EdDSA" -> "Ed25519";
            case "Ed448" -> "Ed448";
            case "RSASSA-PSS" -> "RSASSA-PSS";
            default -> null;
        };
        if (alg == null) {
            return true;
        }
        try {
            byte[] probe = "eco key check".getBytes(StandardCharsets.UTF_8);
            Signature s = Signature.getInstance(alg);
            if (alg.equals("RSASSA-PSS")) {
                s.setParameter(new java.security.spec.PSSParameterSpec("SHA-256", "MGF1",
                        java.security.spec.MGF1ParameterSpec.SHA256, 32, 1));
            }
            s.initSign(key);
            s.update(probe);
            byte[] sig = s.sign();
            s.initVerify(cert.getPublicKey());
            s.update(probe);
            return s.verify(sig);
        } catch (java.security.GeneralSecurityException | RuntimeException e) {
            return false;
        }
    }

    // --- System certificates (TlsContext.cpp makeSystemContext) ---------------------------------------

    private static final String[] PROBE = {
        "/etc/ssl/certs/ca-certificates.crt",
        "/etc/pki/tls/certs/ca-bundle.crt",
        "/etc/ssl/ca-bundle.pem",
        "/etc/ssl/cert.pem",
        "/usr/local/etc/openssl@3/cert.pem",
        "/opt/homebrew/etc/openssl@3/cert.pem",
    };
    /** OpenSSL's built-in default file and directory on Debian-family builds. */
    private static final String DEFAULT_FILE = "/usr/lib/ssl/cert.pem";
    private static final String DEFAULT_DIR = "/usr/lib/ssl/certs";

    static List<X509Certificate> systemCertificates() {
        List<X509Certificate> s = systemCas;
        if (s != null) {
            return s;
        }
        synchronized (TlsConfig.class) {
            if (systemCas == null) {
                systemCas = loadSystem();
            }
            return systemCas;
        }
    }

    private static List<X509Certificate> loadSystem() {
        List<X509Certificate> out = new ArrayList<>();
        String file = java.lang.System.getenv("SSL_CERT_FILE");
        String dir = java.lang.System.getenv("SSL_CERT_DIR");
        if (file != null && file.isEmpty()) {
            file = null;
        }
        if (dir != null && dir.isEmpty()) {
            dir = null;
        }
        if (file != null || dir != null) {
            loadFile(file != null ? file : DEFAULT_FILE, out);
            loadDir(dir != null ? dir : DEFAULT_DIR, out);
            return List.copyOf(out);
        }
        loadFile(DEFAULT_FILE, out);
        loadDir(DEFAULT_DIR, out);
        if (out.isEmpty()) {
            for (String p : PROBE) {
                if (Files.isRegularFile(Path.of(p))) {
                    loadFile(p, out);
                    break;
                }
            }
        }
        return List.copyOf(out);
    }

    private static void loadFile(String path, List<X509Certificate> out) {
        try {
            out.addAll(Pem.certificates(Files.readString(Path.of(path), StandardCharsets.ISO_8859_1)).certs());
        } catch (IOException | RuntimeException e) {
            // a file that cannot be read adds nothing, as natively
        }
    }

    private static void loadDir(String dir, List<X509Certificate> out) {
        Path d = Path.of(dir);
        if (!Files.isDirectory(d)) {
            return;
        }
        // OpenSSL reads a hashed directory lazily by subject hash; the hashed names (xxxxxxxx.N) are loaded here.
        try (DirectoryStream<Path> ds = Files.newDirectoryStream(d)) {
            for (Path p : ds) {
                String n = p.getFileName().toString();
                if (n.matches("[0-9a-f]{8}\\.[0-9]+") && Files.isRegularFile(p)) {
                    loadFile(p.toString(), out);
                }
            }
        } catch (IOException | RuntimeException e) {
            // ignored
        }
    }

    // --- Verification -----------------------------------------------------------------------------------

    /** A failed verification: Node's code ({@code tlsVerifyCode}) and message. */
    public static final class VerifyFailure extends CertificateException {
        private static final long serialVersionUID = 1L;
        public final String code;

        VerifyFailure(String code, String message) {
            super(message);
            this.code = code;
        }
    }

    /**
     * OpenSSL's peer verification (X509_verify_cert with the default flags) as a JSSE trust manager: build the chain
     * through the trusted store first, then the peer's certificates; the chain is trusted only when it ends in a
     * self-signed trusted certificate; then the host name or IP address ({@code X509_check_host} without partial
     * wildcards, {@code X509_check_ip}), then validity times and signatures. The first failure is reported, with
     * the codes of {@code tlsVerifyCode}. Mode 2 accepts everything.
     */
    public static final class Verifier extends X509ExtendedTrustManager {
        private final List<X509Certificate> trusted;
        private final boolean verify;
        private final String serverName;
        private final boolean ipLiteral;

        Verifier(List<X509Certificate> trusted, boolean verify, String serverName, boolean ipLiteral) {
            this.trusted = trusted;
            this.verify = verify;
            this.serverName = serverName;
            this.ipLiteral = ipLiteral;
        }

        @Override
        public void checkServerTrusted(X509Certificate[] chain, String authType, SSLEngine engine)
                throws CertificateException {
            check(chain);
        }

        @Override
        public void checkServerTrusted(X509Certificate[] chain, String authType, Socket socket)
                throws CertificateException {
            check(chain);
        }

        @Override
        public void checkServerTrusted(X509Certificate[] chain, String authType) throws CertificateException {
            check(chain);
        }

        @Override
        public void checkClientTrusted(X509Certificate[] chain, String authType, SSLEngine engine) {}

        @Override
        public void checkClientTrusted(X509Certificate[] chain, String authType, Socket socket) {}

        @Override
        public void checkClientTrusted(X509Certificate[] chain, String authType) {}

        @Override
        public X509Certificate[] getAcceptedIssuers() {
            return new X509Certificate[0];
        }

        private static boolean selfSigned(X509Certificate c) {
            if (!c.getSubjectX500Principal().equals(c.getIssuerX500Principal())) {
                return false;
            }
            return signedBy(c, c);
        }

        private static boolean signedBy(X509Certificate c, X509Certificate issuer) {
            if (!c.getIssuerX500Principal().equals(issuer.getSubjectX500Principal())) {
                return false;
            }
            try {
                c.verify(issuer.getPublicKey());
                return true;
            } catch (java.security.GeneralSecurityException | RuntimeException e) {
                return false;
            }
        }

        private boolean isTrusted(X509Certificate c) {
            for (X509Certificate t : trusted) {
                if (t.equals(c)) {
                    return true;
                }
            }
            return false;
        }

        void check(X509Certificate[] peer) throws CertificateException {
            if (!verify) {
                return;
            }
            if (peer == null || peer.length == 0) {
                throw new VerifyFailure("CERT_VERIFY_FAILED", "unable to get certificate");
            }
            List<X509Certificate> chain = new ArrayList<>();
            chain.add(peer[0]);
            boolean found = true;
            while (true) {
                X509Certificate cur = chain.get(chain.size() - 1);
                if (selfSigned(cur) || chain.size() > 100) {
                    break;
                }
                X509Certificate next = null;
                for (X509Certificate t : trusted) {
                    if (signedBy(cur, t) && !chain.contains(t)) {
                        next = t;
                        break;
                    }
                }
                if (next == null) {
                    for (int i = 1; i < peer.length; i++) {
                        if (signedBy(cur, peer[i]) && !chain.contains(peer[i])) {
                            next = peer[i];
                            break;
                        }
                    }
                }
                if (next == null) {
                    found = false;
                    break;
                }
                chain.add(next);
            }
            X509Certificate top = chain.get(chain.size() - 1);
            if (!found) {
                throw new VerifyFailure("UNABLE_TO_GET_ISSUER_CERT_LOCALLY", "unable to get local issuer certificate");
            }
            if (!isTrusted(top)) {
                if (chain.size() == 1) {
                    throw new VerifyFailure("DEPTH_ZERO_SELF_SIGNED_CERT", "self-signed certificate");
                }
                throw new VerifyFailure("SELF_SIGNED_CERT_IN_CHAIN", "self-signed certificate in certificate chain");
            }
            if (!serverName.isEmpty() && !nameMatches(peer[0])) {
                throw new VerifyFailure("ERR_TLS_CERT_ALTNAME_INVALID",
                        "Hostname/IP does not match certificate's altnames: "
                                + (ipLiteral ? "IP: " + serverName + " is not in the cert's list"
                                        : "Host: " + serverName + " is not in the cert's altnames"));
            }
            java.util.Date now = new java.util.Date();
            for (int i = chain.size() - 1; i >= 0; i--) {
                X509Certificate c = chain.get(i);
                if (now.before(c.getNotBefore())) {
                    throw new VerifyFailure("CERT_NOT_YET_VALID", "certificate is not yet valid");
                }
                if (now.after(c.getNotAfter())) {
                    throw new VerifyFailure("CERT_HAS_EXPIRED", "certificate has expired");
                }
            }
        }

        private boolean nameMatches(X509Certificate leaf) {
            List<String> dns = new ArrayList<>();
            List<byte[]> ips = new ArrayList<>();
            try {
                java.util.Collection<List<?>> sans = leaf.getSubjectAlternativeNames();
                if (sans != null) {
                    for (List<?> san : sans) {
                        int type = (Integer) san.get(0);
                        if (type == 2) {
                            dns.add((String) san.get(1));
                        } else if (type == 7) {
                            String text = (String) san.get(1);
                            byte[] b = NetAddr.parseIPv4(text);
                            if (b == null) {
                                b = NetAddr.parseIPv6(text);
                            }
                            if (b == null) {
                                try {
                                    b = java.net.InetAddress.getByName(text).getAddress();
                                } catch (IOException e) {
                                    b = null;
                                }
                            }
                            if (b != null) {
                                ips.add(b);
                            }
                        }
                    }
                }
            } catch (java.security.cert.CertificateParsingException e) {
                return false;
            }
            if (ipLiteral) {
                byte[] want = NetAddr.parseIPv4(serverName);
                if (want == null) {
                    want = NetAddr.parseIPv6(serverName);
                }
                for (byte[] b : ips) {
                    if (java.util.Arrays.equals(b, want)) {
                        return true;
                    }
                }
                return false;
            }
            if (dns.isEmpty()) {
                String cn = commonName(leaf);
                return cn != null && hostMatches(cn, serverName);
            }
            for (String d : dns) {
                if (hostMatches(d, serverName)) {
                    return true;
                }
            }
            return false;
        }

        private static String commonName(X509Certificate c) {
            try {
                javax.naming.ldap.LdapName n = new javax.naming.ldap.LdapName(c.getSubjectX500Principal().getName());
                String cn = null;
                for (javax.naming.ldap.Rdn r : n.getRdns()) {
                    if (r.getType().equalsIgnoreCase("CN")) {
                        cn = r.getValue().toString();
                    }
                }
                return cn;
            } catch (javax.naming.InvalidNameException e) {
                return null;
            }
        }

        /** {@code X509_check_host} with X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS. */
        static boolean hostMatches(String pattern, String host) {
            String p = pattern.toLowerCase(Locale.ROOT);
            String h = host.toLowerCase(Locale.ROOT);
            if (h.endsWith(".")) {
                h = h.substring(0, h.length() - 1);
            }
            if (p.equals(h)) {
                return true;
            }
            if (p.startsWith("*.") && p.indexOf('*', 1) < 0) {
                String suffix = p.substring(1);
                if (suffix.indexOf('.', 1) < 0) {
                    return false; // a wildcard needs at least two labels after it
                }
                int dot = h.indexOf('.');
                return dot > 0 && h.substring(dot).equals(suffix);
            }
            return false;
        }
    }
}
