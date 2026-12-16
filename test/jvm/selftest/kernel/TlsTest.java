package kernel;

import static kernel.support.KT.*;

import eco.kernel.system.Socket;
import eco.kernel.system.Stream;
import eco.kernel.system.Tls;
import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.system.io.net.Pem;
import eco.kernel.system.io.net.TlsConfig;
import eco.kernel.system.io.stream.Streams;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Task;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import java.nio.charset.StandardCharsets;
import java.security.cert.X509Certificate;
import java.util.ArrayList;
import java.util.List;
import java.util.function.Function;
import kernel.support.KT;
import kernel.support.TlsTestFixtures;

/**
 * The TLS kernels (eco.kernel.system.Tls, eco.kernel.system.io.net.{Pem,TlsConfig,TlsTransport}; WP L): PEM reading as
 * OpenSSL's loop reads it, configuration errors (no certificates, bad ALPN names, a key that does not match), the
 * OpenSSL-style verification codes (expired, self-signed, name mismatch, untrusted issuer), and a loopback TLS
 * connection with ALPN through the kernels, including the no_application_protocol alert's code.
 */
public final class TlsTest {
    private TlsTest() {}

    private static final List<String> log = new ArrayList<>();

    private static Task then(Object task, Function<Object, Object> f) {
        return Task.andThen(fn1(v -> f.apply(v)), task);
    }

    private static Task orLog(String label, Object task) {
        return Task.onError(fn1(e -> {
            log.add(label + ": err " + show(((Tuple2) e).get(0)));
            return Task.succeed(Empty.INSTANCE);
        }), (Task) task);
    }

    private static List<String> run(Object task) {
        log.clear();
        EventLoop.rawSpawn(orLog("failed", task));
        EventLoop.runEventLoop();
        return new ArrayList<>(log);
    }

    private static String verifyCode(TlsConfig.Client c, String leafPem) {
        X509Certificate[] chain = Pem.certificates(leafPem).certs().toArray(new X509Certificate[0]);
        try {
            c.verifier().checkServerTrusted(chain, "EC");
            return "ok";
        } catch (TlsConfig.VerifyFailure e) {
            return e.code;
        } catch (java.security.cert.CertificateException e) {
            return "other " + e;
        }
    }

    private static String clientError(long mode, String pem, List<String> alpn) {
        try {
            TlsConfig.client(mode, pem, "localhost", alpn);
            return "ok";
        } catch (TlsConfig.TlsError e) {
            return e.code;
        }
    }

    private static Task sleep(double ms) {
        return eco.runtime.platform.Tasks.binding(done -> {
            EventLoop.Timer timer = EventLoop.scheduleCallback(ms, () -> done.succeed(Empty.INSTANCE));
            return () -> EventLoop.withdraw(timer);
        });
    }

    private static Object strings(String... xs) {
        Object l = Empty.INSTANCE;
        for (int i = xs.length - 1; i >= 0; i--) {
            l = Rt.cons(s(xs[i]), l);
        }
        return l;
    }

    private static Object listen(String... alpn) {
        return Tls.listen(Rt.tuple2(s("127.0.0.1"), 0L), Rt.tuple2(511L, Boolean.FALSE),
                Rt.tuple3(s(TlsTestFixtures.serverCertPem), s(TlsTestFixtures.serverKeyPem), strings(alpn)));
    }

    private static Object connect(long port, String... alpn) {
        return Tls.connect(Rt.tuple3(s("127.0.0.1"), port, 5000L), Rt.tuple2(Boolean.FALSE, 0L),
                Rt.tuple3(s("localhost"), Rt.tuple2(1L, s(TlsTestFixtures.caPem)), strings(alpn)));
    }

    private static long port(Object listenT) {
        return ((Tuple3) ((Tuple2) listenT).get(1)).getLong(2);
    }

    public static void main(String[] args) {
        KT t = KT.start("TlsTest");
        String ca = TlsTestFixtures.caPem;
        String corrupt = "-----BEGIN CERTIFICATE-----\nAAAA\n-----END CERTIFICATE-----\n";

        // --- PEM ---------------------------------------------------------------------------------------
        t.eq("one ca", 1, Pem.certificates(ca).certs().size());
        t.eq("text then ca", 1, Pem.certificates("not a certificate\n" + ca).certs().size());
        t.eq("ca then corrupt", 1, Pem.certificates(ca + corrupt).certs().size());
        t.eq("corrupt then ca", 0, Pem.certificates(corrupt + ca).certs().size());
        t.eq("empty", "no start line", Pem.certificates("").stopReason());
        try {
            t.eq("pkcs8 EC key", "EC", Pem.privateKey(TlsTestFixtures.serverKeyPem).getAlgorithm());
        } catch (Pem.PemException e) {
            t.ok("pkcs8 EC key: " + e, false);
        }

        // --- configuration errors ----------------------------------------------------------------------
        t.eq("no certificates", "ERR_SSL_NO_CERTIFICATES", clientError(1, "garbage", List.of()));
        t.eq("corrupt first", "ERR_SSL_NO_CERTIFICATES", clientError(1, corrupt + ca, List.of()));
        t.eq("empty alpn name", "EINVAL", clientError(2, "", List.of("")));
        t.eq("trusted ok", "ok", clientError(1, ca, List.of("h2")));
        try {
            TlsConfig.server(TlsTestFixtures.serverCertPem, TlsTestFixtures.expiredKeyPem, List.of(), false, false);
            t.ok("mismatched key refused", false);
        } catch (TlsConfig.TlsError e) {
            t.eq("mismatched key", "ERR_SSL_KEY_VALUES_MISMATCH", e.code);
        }
        try {
            TlsConfig.server("", TlsTestFixtures.serverKeyPem, List.of(), false, false);
            t.ok("empty chain refused", false);
        } catch (TlsConfig.TlsError e) {
            t.eq("empty chain", "ERR_SSL_NO_START_LINE", e.code);
        }

        // --- verification codes --------------------------------------------------------------------------
        try {
            TlsConfig.Client trusted = TlsConfig.client(1, ca, "localhost", List.of());
            t.eq("valid", "ok", verifyCode(trusted, TlsTestFixtures.serverCertPem));
            t.eq("expired", "CERT_HAS_EXPIRED", verifyCode(trusted, TlsTestFixtures.expiredCertPem));
            t.eq("self-signed", "DEPTH_ZERO_SELF_SIGNED_CERT", verifyCode(trusted, TlsTestFixtures.selfSignedCertPem));
            TlsConfig.Client wrongName = TlsConfig.client(1, ca, "example.com", List.of());
            t.eq("wrong name", "ERR_TLS_CERT_ALTNAME_INVALID", verifyCode(wrongName, TlsTestFixtures.serverCertPem));
            TlsConfig.Client ip = TlsConfig.client(1, ca, "127.0.0.1", List.of());
            t.eq("ip literal", "ok", verifyCode(ip, TlsTestFixtures.serverCertPem));
            TlsConfig.Client leafOnly = TlsConfig.client(1, TlsTestFixtures.serverCertPem, "localhost", List.of());
            t.eq("leaf trusted only", "UNABLE_TO_GET_ISSUER_CERT_LOCALLY",
                    verifyCode(leafOnly, TlsTestFixtures.serverCertPem));
            TlsConfig.Client none = TlsConfig.client(2, "", "localhost", List.of());
            t.eq("no verification", "ok", verifyCode(none, TlsTestFixtures.selfSignedCertPem));
        } catch (TlsConfig.TlsError e) {
            t.ok("client configs: " + e, false);
        }

        // --- a TLS connection through the kernels -------------------------------------------------------------
        EventLoop.reset();
        Streams.resetForTest();
        List<String> got = run(then(listen("http/1.1", "h2"), lt -> {
            long lid = ((Tuple2) lt).getLong(0);
            long port = port(lt);
            Task server = then(Socket.accept(lid), sc -> then(Tls.info(((Tuple3) sc).getLong(0)), info -> {
                Object alpn = ((Tuple3) info).get(1);
                log.add("server " + show(((Tuple3) info).get(0)) + " "
                        + (alpn instanceof eco.runtime.Custom c ? "Just " + show(c.get(0)) : "Nothing"));
                long r = ((Tuple2) ((Tuple3) sc).get(1)).getLong(0);
                return then(Stream.read(r), v -> {
                    log.add("server got " + new String(ElmBytes.toByteArray(v), StandardCharsets.ISO_8859_1));
                    return Socket.close(((Tuple3) sc).getLong(0));
                });
            }));
            Task client = then(connect(port, "h2", "http/1.1"), cc -> then(Tls.info(((Tuple3) cc).getLong(0)),
                    info -> {
                        log.add("client cipher named " + !show(((Tuple3) info).get(2)).isEmpty());
                        long w = ((Tuple2) ((Tuple3) cc).get(1)).getLong(1);
                        return then(Stream.write(ElmBytes.wrap("secret".getBytes(StandardCharsets.ISO_8859_1)), w),
                                x -> then(EventLoop.spawnTask(orLog("second accept", Socket.accept(lid))),
                                        q -> orLog("no overlap", connect(port, "spdy/3"))));
                    }));
            return then(EventLoop.spawnTask(orLog("server", server)), p -> then(client,
                    y -> then(sleep(500), w -> then(Socket.closeListener(lid), z -> Task.succeed(Empty.INSTANCE)))));
        }));
        got.sort(null);
        // The second accept never gets the connection whose handshake failed; closing the listener cancels it.
        t.eq("tls (sorted)", List.of("client cipher named true",
                "no overlap: err \"ERR_SSL_TLSV1_ALERT_NO_APPLICATION_PROTOCOL\"", "second accept: err \"ECANCELED\"",
                "server \"TLSv1.3\" Just \"http/1.1\"", "server got secret"), got);
        t.done();
    }
}
