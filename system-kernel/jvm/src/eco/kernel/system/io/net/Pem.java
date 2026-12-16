package eco.kernel.system.io.net;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.security.KeyFactory;
import java.security.PrivateKey;
import java.security.cert.CertificateException;
import java.security.cert.CertificateFactory;
import java.security.cert.X509Certificate;
import java.security.spec.PKCS8EncodedKeySpec;
import java.util.ArrayList;
import java.util.Base64;
import java.util.List;

/**
 * PEM text to certificates and private keys, for the TLS kernels (the JVM stand-in for OpenSSL's
 * {@code PEM_read_bio_X509} and {@code PEM_read_bio_PrivateKey}, TlsContext.cpp). Certificates: blocks named
 * {@code CERTIFICATE}, {@code X509 CERTIFICATE} or {@code TRUSTED CERTIFICATE}; text outside blocks and blocks of
 * other names are skipped, and reading stops at the first certificate block that cannot be read. Keys: PKCS#8
 * ({@code PRIVATE KEY}), PKCS#1 ({@code RSA PRIVATE KEY}) and SEC1 ({@code EC PRIVATE KEY}), the last two rewrapped
 * as PKCS#8 by a small DER writer. No third-party code. Pure; any thread.
 */
public final class Pem {
    private Pem() {}

    /** Why PEM text could not be read: OpenSSL's reason, as the TLS error code takes it ("no start line"). */
    public static final class PemException extends Exception {
        private static final long serialVersionUID = 1L;
        public final String reason;

        PemException(String reason) {
            super(reason);
            this.reason = reason;
        }
    }

    private record Block(String name, String body) {}

    private static List<Block> blocks(String text) {
        List<Block> out = new ArrayList<>();
        int at = 0;
        while (true) {
            int b = text.indexOf("-----BEGIN ", at);
            if (b < 0) {
                return out;
            }
            int nameEnd = text.indexOf("-----", b + 11);
            if (nameEnd < 0) {
                return out;
            }
            String name = text.substring(b + 11, nameEnd);
            String endMarker = "-----END " + name + "-----";
            int e = text.indexOf(endMarker, nameEnd + 5);
            if (e < 0) {
                out.add(new Block(name, null));
                return out;
            }
            out.add(new Block(name, text.substring(nameEnd + 5, e)));
            at = e + endMarker.length();
        }
    }

    private static byte[] decode(String body) throws PemException {
        StringBuilder sb = new StringBuilder();
        for (String line : body.split("\n", -1)) {
            String l = line.strip();
            if (l.isEmpty() || l.contains(":")) {
                continue; // encapsulated headers (Proc-Type, DEK-Info) carry no data here
            }
            sb.append(l);
        }
        try {
            return Base64.getDecoder().decode(sb.toString());
        } catch (IllegalArgumentException e) {
            throw new PemException("bad base64 decode");
        }
    }

    private static boolean isCertName(String n) {
        return n.equals("CERTIFICATE") || n.equals("X509 CERTIFICATE") || n.equals("TRUSTED CERTIFICATE");
    }

    /** The result of reading certificates: those read, and why reading stopped early ("" at the end of text). */
    public record Certs(List<X509Certificate> certs, String stopReason) {}

    /** Reads certificate blocks as {@code PEM_read_bio_X509} in a loop does. */
    public static Certs certificates(String text) {
        List<X509Certificate> out = new ArrayList<>();
        CertificateFactory cf;
        try {
            cf = CertificateFactory.getInstance("X.509");
        } catch (CertificateException e) {
            return new Certs(out, "unknown");
        }
        for (Block b : blocks(text)) {
            if (!isCertName(b.name())) {
                continue;
            }
            if (b.body() == null) {
                return new Certs(out, "bad end line");
            }
            try {
                byte[] der = decode(b.body());
                if (der.length == 0) {
                    return new Certs(out, "bad base64 decode");
                }
                out.add((X509Certificate) cf.generateCertificate(new ByteArrayInputStream(der)));
            } catch (PemException e) {
                return new Certs(out, e.reason);
            } catch (CertificateException | RuntimeException e) {
                return new Certs(out, "ASN1 lib");
            }
        }
        return new Certs(out, out.isEmpty() ? "no start line" : "");
    }

    /** The first private key in {@code text} ({@code PEM_read_bio_PrivateKey}). */
    public static PrivateKey privateKey(String text) throws PemException {
        for (Block b : blocks(text)) {
            String n = b.name();
            if (!n.equals("PRIVATE KEY") && !n.equals("RSA PRIVATE KEY") && !n.equals("EC PRIVATE KEY")) {
                if (n.equals("ENCRYPTED PRIVATE KEY")) {
                    throw new PemException("bad password read");
                }
                continue;
            }
            if (b.body() == null) {
                throw new PemException("bad end line");
            }
            if (b.body().contains("ENCRYPTED")) {
                throw new PemException("bad password read");
            }
            byte[] der = decode(b.body());
            byte[] pkcs8 = switch (n) {
                case "RSA PRIVATE KEY" -> wrapPkcs8(RSA_ALG, der);
                case "EC PRIVATE KEY" -> wrapPkcs8(ecAlgorithm(der), der);
                default -> der;
            };
            for (String alg : new String[] {"EC", "RSA", "Ed25519", "Ed448", "RSASSA-PSS", "DSA", "XDH"}) {
                try {
                    return KeyFactory.getInstance(alg).generatePrivate(new PKCS8EncodedKeySpec(pkcs8));
                } catch (java.security.GeneralSecurityException | RuntimeException e) {
                    // try the next algorithm
                }
            }
            throw new PemException("unsupported");
        }
        throw new PemException("no start line");
    }

    // --- A minimal DER writer and reader -------------------------------------------------------------

    /** AlgorithmIdentifier rsaEncryption with NULL parameters. */
    private static final byte[] RSA_ALG = seq(cat(
            oid(new byte[] {0x2a, (byte) 0x86, 0x48, (byte) 0x86, (byte) 0xf7, 0x0d, 0x01, 0x01, 0x01}),
            new byte[] {0x05, 0x00}));
    /** The OID id-ecPublicKey. */
    private static final byte[] EC_PUBLIC_KEY =
            oid(new byte[] {0x2a, (byte) 0x86, 0x48, (byte) 0xce, 0x3d, 0x02, 0x01});

    private static byte[] wrapPkcs8(byte[] alg, byte[] key) {
        return seq(cat(new byte[] {0x02, 0x01, 0x00}, alg, tlv(0x04, key)));
    }

    /** The AlgorithmIdentifier of a SEC1 key: id-ecPublicKey with the curve OID from its [0] parameters. */
    private static byte[] ecAlgorithm(byte[] sec1) throws PemException {
        int[] pos = {0};
        int[] seq = header(sec1, pos, 0x30);
        int end = seq[1];
        while (pos[0] < end) {
            int tag = sec1[pos[0]] & 0xff;
            int[] h = header(sec1, pos, tag);
            if (tag == 0xa0) {
                byte[] curve = java.util.Arrays.copyOfRange(sec1, h[0], h[1]);
                return seq(cat(EC_PUBLIC_KEY, curve));
            }
            pos[0] = h[1];
        }
        throw new PemException("missing parameters");
    }

    /** Reads a TLV header of {@code tag} at {@code pos}: {contentStart, contentEnd}; advances past the header. */
    private static int[] header(byte[] d, int[] pos, int tag) throws PemException {
        if (pos[0] + 2 > d.length || (d[pos[0]] & 0xff) != tag) {
            throw new PemException("ASN1 lib");
        }
        int p = pos[0] + 1;
        int len = d[p++] & 0xff;
        if (len >= 0x80) {
            int n = len & 0x7f;
            if (n == 0 || n > 3 || p + n > d.length) {
                throw new PemException("ASN1 lib");
            }
            len = 0;
            for (int i = 0; i < n; i++) {
                len = (len << 8) | (d[p++] & 0xff);
            }
        }
        if (p + len > d.length) {
            throw new PemException("ASN1 lib");
        }
        pos[0] = p;
        return new int[] {p, p + len};
    }

    private static byte[] oid(byte[] body) {
        return tlv(0x06, body);
    }

    private static byte[] seq(byte[] body) {
        return tlv(0x30, body);
    }

    private static byte[] tlv(int tag, byte[] body) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        o.write(tag);
        int n = body.length;
        if (n < 0x80) {
            o.write(n);
        } else if (n < 0x100) {
            o.write(0x81);
            o.write(n);
        } else if (n < 0x10000) {
            o.write(0x82);
            o.write(n >> 8);
            o.write(n);
        } else {
            o.write(0x83);
            o.write(n >> 16);
            o.write(n >> 8);
            o.write(n);
        }
        o.writeBytes(body);
        return o.toByteArray();
    }

    private static byte[] cat(byte[]... parts) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        for (byte[] p : parts) {
            o.writeBytes(p);
        }
        return o.toByteArray();
    }
}
