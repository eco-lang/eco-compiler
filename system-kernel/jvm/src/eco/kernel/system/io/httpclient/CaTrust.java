package eco.kernel.system.io.httpclient;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.GeneralSecurityException;
import java.security.KeyStore;
import java.security.cert.Certificate;
import java.security.cert.CertificateFactory;
import java.security.cert.X509Certificate;
import java.util.Base64;
import java.util.concurrent.ConcurrentHashMap;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLEngine;
import javax.net.ssl.TrustManager;
import javax.net.ssl.TrustManagerFactory;
import javax.net.ssl.X509ExtendedTrustManager;

/**
 * The TLS trust of the native HTTP clients (libcurl over OpenSSL): the peer is verified against the
 * PEM file {@code CURLOPT_CAINFO} names, which both native clients set from {@code CURL_CA_BUNDLE}
 * (HttpService.cpp:278-284, HttpTransfer.cpp:556-560), else against libcurl's built-in default, on
 * Debian {@code /etc/ssl/certs/ca-certificates.crt}. The JDK's own {@code cacerts} is not used unless
 * that default file is missing. A file that cannot be read or holds no certificate fails the transfer
 * with {@link CurlCode#SSL_CACERT_BADFILE}, as OpenSSL's {@code SSL_CTX_load_verify_locations} does.
 */
public final class CaTrust {
    private CaTrust() {}

    /** libcurl's compiled-in CA bundle on Debian (curl-config --ca). */
    static final String DEFAULT_BUNDLE = "/etc/ssl/certs/ca-certificates.crt";

    /** A CA file that libcurl would refuse. */
    public static final class BadFile extends Exception {
        private static final long serialVersionUID = 1L;

        BadFile(String message) {
            super(message, null, false, false);
        }
    }

    private record Key(String path, long modified, long size) {}

    private static final ConcurrentHashMap<Key, SSLContext> CACHE = new ConcurrentHashMap<>();
    private static volatile SSLContext insecure;

    /**
     * The SSL context for a transfer: {@code verifyPeer} false trusts any peer; otherwise the CA file
     * {@code caFile} (null or empty: libcurl's default bundle).
     */
    public static SSLContext context(String caFile, boolean verifyPeer) throws BadFile {
        if (!verifyPeer) {
            return insecureContext();
        }
        String path = caFile == null || caFile.isEmpty() ? DEFAULT_BUNDLE : caFile;
        Path p = Path.of(path);
        Key key;
        try {
            key = new Key(path, Files.getLastModifiedTime(p).toMillis(), Files.size(p));
        } catch (IOException | RuntimeException e) {
            if (caFile == null || caFile.isEmpty()) {
                try {
                    return SSLContext.getDefault();
                } catch (GeneralSecurityException g) {
                    throw new BadFile("error setting certificate verify locations");
                }
            }
            throw badFile(path);
        }
        SSLContext cached = CACHE.get(key);
        if (cached != null) {
            return cached;
        }
        SSLContext ctx = load(p, path);
        CACHE.put(key, ctx);
        return ctx;
    }

    private static BadFile badFile(String path) {
        return new BadFile("error setting certificate verify locations:  CAfile: " + path + " CApath: none");
    }

    private static SSLContext load(Path p, String path) throws BadFile {
        try {
            String pem = new String(Files.readAllBytes(p), StandardCharsets.ISO_8859_1);
            KeyStore ks = KeyStore.getInstance("PKCS12");
            ks.load(null, null);
            CertificateFactory cf = CertificateFactory.getInstance("X.509");
            int n = 0;
            int at = 0;
            while (true) {
                int b = pem.indexOf("-----BEGIN ", at);
                if (b < 0) {
                    break;
                }
                int le = pem.indexOf("-----", b + 11);
                if (le < 0) {
                    break;
                }
                String label = pem.substring(b + 11, le);
                int bodyStart = le + 5;
                int e = pem.indexOf("-----END " + label + "-----", bodyStart);
                if (e < 0) {
                    break;
                }
                at = e + 14 + label.length();
                if (!label.equals("CERTIFICATE") && !label.equals("TRUSTED CERTIFICATE")) {
                    continue;
                }
                String b64 = pem.substring(bodyStart, e).replaceAll("[^A-Za-z0-9+/=]", "");
                byte[] der;
                try {
                    der = Base64.getDecoder().decode(b64);
                } catch (IllegalArgumentException ex) {
                    continue;
                }
                Certificate c;
                try {
                    c = cf.generateCertificate(new ByteArrayInputStream(der));
                } catch (GeneralSecurityException ex) {
                    continue;
                }
                if (c instanceof X509Certificate) {
                    ks.setCertificateEntry("ca" + n++, c);
                }
            }
            if (n == 0) {
                throw badFile(path);
            }
            TrustManagerFactory tmf = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
            tmf.init(ks);
            SSLContext ctx = SSLContext.getInstance("TLS");
            ctx.init(null, tmf.getTrustManagers(), null);
            return ctx;
        } catch (IOException | GeneralSecurityException e) {
            throw badFile(path);
        }
    }

    private static SSLContext insecureContext() throws BadFile {
        SSLContext c = insecure;
        if (c != null) {
            return c;
        }
        try {
            c = SSLContext.getInstance("TLS");
            c.init(null, new TrustManager[] {new TrustAll()}, null);
        } catch (GeneralSecurityException e) {
            throw new BadFile("SSL: could not create a context");
        }
        insecure = c;
        return c;
    }

    /** {@code CURLOPT_SSL_VERIFYPEER 0}: any chain is accepted. */
    private static final class TrustAll extends X509ExtendedTrustManager {
        @Override
        public void checkClientTrusted(X509Certificate[] chain, String authType) {}

        @Override
        public void checkServerTrusted(X509Certificate[] chain, String authType) {}

        @Override
        public void checkClientTrusted(X509Certificate[] chain, String authType, Socket socket) {}

        @Override
        public void checkServerTrusted(X509Certificate[] chain, String authType, Socket socket) {}

        @Override
        public void checkClientTrusted(X509Certificate[] chain, String authType, SSLEngine engine) {}

        @Override
        public void checkServerTrusted(X509Certificate[] chain, String authType, SSLEngine engine) {}

        @Override
        public X509Certificate[] getAcceptedIssuers() {
            return new X509Certificate[0];
        }
    }
}
