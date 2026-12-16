package kernel;

import static kernel.support.KT.*;

import eco.kernel.system.HttpServer;
import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.system.io.http.HttpModel;
import eco.kernel.system.io.http.HttpTables;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Task;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.Socket;
import java.net.URI;
import java.net.http.HttpClient;
import java.net.http.HttpRequest;
import java.net.http.HttpResponse;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.KeyStore;
import java.security.cert.CertificateFactory;
import java.time.Duration;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.CompletableFuture;
import java.util.function.Consumer;
import javax.net.ssl.SSLContext;
import javax.net.ssl.TrustManagerFactory;
import kernel.support.KT;
import kernel.support.TlsTestFixtures;

/**
 * The HTTP server kernels (eco.kernel.system.HttpServer, eco.kernel.system.io.http; plans/jvm-phase2-05-eco-kernels.md WP M)
 * over loopback with OS-assigned ports: HTTP/1.1 framing, keep-alive, pipelining and the strict parser's
 * refusals through raw sockets; HTTPS with ALPN; HTTP/2 (HPACK, flow control, concurrency) with the JDK's
 * {@code java.net.http.HttpClient} and, when they are installed, {@code curl --http2} and HTTP/1.1 over TLS from
 * curl. Each case runs the kernels' Tasks on the event loop, with a test manager hook answering every request
 * with "echo &lt;method&gt; &lt;url&gt; &lt;body&gt;".
 */
public final class HttpServerTest {
    private HttpServerTest() {}

    private static final KT t = KT.start("HttpServerTest");

    /** The requests seen, as "METHOD url version". */
    private static final List<String> seen = Collections.synchronizedList(new ArrayList<>());

    /** A test manager: every request of a subscribed server is answered at once by the echo handler. */
    private static final class Hooks implements HttpTables.ManagerHooks {
        volatile boolean subscribed = true;

        @Override
        public boolean hasSubscriber(long serverId) {
            return subscribed;
        }

        @Override
        public void deliver(long serverId, long key, HttpModel.RequestData req) {
            String version = switch ((int) (req.flags & 3)) {
                case 0 -> "1.0";
                case 2 -> "2";
                default -> "1.1";
            };
            seen.add(req.method + " " + req.url + " " + version);
            String body = "echo " + req.method + " " + req.url + " "
                    + new String(req.body, StandardCharsets.ISO_8859_1);
            Object headers = list(Shapes.tuple2(s("X-Test"), list(s("Yes"))));
            Object task = HttpServer.respond(key, 200, headers, ElmBytes.wrap(body.getBytes(StandardCharsets.UTF_8)));
            EventLoop.rawSpawn((Task) task);
        }
    }

    /**
     * Starts a server with {@code createServerWith} and runs {@code client(port)} on another thread; when it returns
     * the server is unsubscribed and closed, and the event loop runs out.
     */
    private static void withServer(boolean tls, int protocols, Consumer<Integer> client) {
        EventLoop.reset();
        HttpTables.resetForTest();
        seen.clear();
        Hooks hooks = new Hooks();
        HttpTables.setHooks(hooks);
        Object target = Shapes.tuple2(Shapes.tuple2(s("127.0.0.1"), 0L), Shapes.tuple2((long) protocols, -1L));
        Object tlsOpt = tls ? Shapes.custom(0, Shapes.tuple2(s(TlsTestFixtures.serverCertPem),
            s(TlsTestFixtures.serverKeyPem))) : Empty.INSTANCE;
        Object limits = Shapes.tuple2(Shapes.tuple3(5000L, 60000L, 300000L), Shapes.tuple3(1024L * 1024, 64L * 1024, -1L));
        Task start = (Task) HttpServer.createServerWith(target, tlsOpt, limits);
        Object[] failure = new Object[1];
        EventLoop.rawSpawn(Task.onError(fn1(e -> {
            failure[0] = e;
            return Task.succeed(Empty.INSTANCE);
        }), Task.andThen(fn1(res -> {
            Tuple3 r = (Tuple3) res;
            long id = r.getLong(0);
            int port = (int) r.getLong(2);
            HttpTables.subscriptionsChanged();
            Thread.ofVirtual().start(() -> {
                try {
                    client.accept(port);
                } catch (RuntimeException | Error ex) {
                    t.ok("client threw " + ex, false);
                } finally {
                    EventLoop.post(() -> {
                        hooks.subscribed = false;
                        HttpTables.subscriptionsChanged();
                        EventLoop.rawSpawn((Task) HttpServer.closeServer(id, 0));
                    });
                }
            });
            return Task.succeed(Empty.INSTANCE);
        }), start)));
        EventLoop.runEventLoop();
        t.ok("server started (" + (failure[0] == null ? "" : show(failure[0])) + ")", failure[0] == null);
    }

    // --- raw HTTP/1.1 -------------------------------------------------------------------------------

    private static String exchange(int port, String request, boolean readToClose) {
        try (Socket sock = new Socket("127.0.0.1", port)) {
            sock.setSoTimeout(10_000);
            OutputStream o = sock.getOutputStream();
            o.write(request.getBytes(StandardCharsets.ISO_8859_1));
            o.flush();
            InputStream in = sock.getInputStream();
            ByteArrayOutputStream got = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            long until = System.currentTimeMillis() + 10_000;
            while (System.currentTimeMillis() < until) {
                int n;
                try {
                    n = in.read(buf);
                } catch (java.net.SocketTimeoutException e) {
                    break;
                }
                if (n < 0) {
                    got.write("<EOF>".getBytes(StandardCharsets.ISO_8859_1));
                    break;
                }
                got.write(buf, 0, n);
                if (!readToClose && complete(got.toString(StandardCharsets.ISO_8859_1))) {
                    break;
                }
            }
            return got.toString(StandardCharsets.ISO_8859_1);
        } catch (IOException e) {
            return "IOException " + e.getMessage();
        }
    }

    /** Whether {@code s} holds at least one complete response with a Content-Length body. */
    private static boolean complete(String s) {
        int h = s.indexOf("\r\n\r\n");
        if (h < 0) {
            return false;
        }
        int cl = s.indexOf("Content-Length: ");
        if (cl < 0 || cl > h) {
            return true;
        }
        int len = Integer.parseInt(s.substring(cl + 16, s.indexOf("\r\n", cl)));
        return s.length() >= h + 4 + len;
    }

    private static String statusLines(String raw) {
        StringBuilder sb = new StringBuilder();
        java.util.regex.Matcher m = java.util.regex.Pattern
                .compile("HTTP/1\\.1 [0-9]{3} [^\r]*|Connection: [a-z-]+").matcher(raw);
        while (m.find()) {
            sb.append(m.group()).append('|');
        }
        if (raw.endsWith("<EOF>")) {
            sb.append("EOF");
        }
        return sb.toString();
    }

    private static void http1() {
        List<String> out = Collections.synchronizedList(new ArrayList<>());
        withServer(false, 1, port -> {
            out.add(statusLines(exchange(port, "GET /a HTTP/1.1\r\nHost: x\r\n\r\n", false)));
            out.add(statusLines(exchange(port,
                    "GET /1 HTTP/1.1\r\nHost: x\r\n\r\nPOST /2 HTTP/1.1\r\nHost: x\r\nContent-Length: 3\r\n\r\nabc"
                            + "GET /3 HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", true)));
            out.add(statusLines(exchange(port,
                    "POST /s HTTP/1.1\r\nHost: x\r\nContent-Length: 3\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
                    true)));
            out.add(statusLines(exchange(port, "GET /b HTTP/1.1\nHost: x\n\n", true)));
            out.add(statusLines(exchange(port, "GET /c HTTP/1.1\r\n\r\n", true)));
            out.add(statusLines(exchange(port,
                    "PUT /d HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n2;x=y\r\nde\r\n0\r\n\r\n",
                    false)));
            out.add(statusLines(exchange(port, "GET /e HTTP/1.0\r\n\r\n", true)));
            out.add(statusLines(exchange(port, "GET /f HTTP/2.0\r\nHost: x\r\n\r\n", true)));
            String body = exchange(port, "GET /g?q=1 HTTP/1.1\r\nHost: example.test:81\r\n\r\n", false);
            out.add(body.substring(body.indexOf("\r\n\r\n") + 4));
        });
        t.eq("keep-alive", "HTTP/1.1 200 OK|Connection: keep-alive|", out.get(0));
        t.eq("pipelined", "HTTP/1.1 200 OK|Connection: keep-alive|HTTP/1.1 200 OK|Connection: keep-alive|"
                + "HTTP/1.1 200 OK|Connection: close|EOF", out.get(1));
        t.eq("cl+te", "HTTP/1.1 400 Bad Request|Connection: close|EOF", out.get(2));
        t.eq("bare lf", "HTTP/1.1 400 Bad Request|Connection: close|EOF", out.get(3));
        t.eq("no host", "HTTP/1.1 400 Bad Request|Connection: close|EOF", out.get(4));
        t.eq("chunked", "HTTP/1.1 200 OK|Connection: keep-alive|", out.get(5));
        t.eq("http/1.0", "HTTP/1.1 200 OK|Connection: close|EOF", out.get(6));
        t.eq("version 2.0", "HTTP/1.1 505 HTTP Version Not Supported|Connection: close|EOF", out.get(7));
        t.eq("url", "echo GET http://example.test:81/g?q=1 ", out.get(8));
        t.ok("seen " + seen, seen.contains("PUT http://x/d 1.1") && seen.contains("POST http://x/2 1.1")
                && seen.stream().anyMatch(x -> x.startsWith("GET http://127.0.0.1:") && x.endsWith("/e 1.0")));
    }

    // --- HTTPS / HTTP/2 -------------------------------------------------------------------------------

    private static SSLContext trustingTestCa() throws Exception {
        CertificateFactory cf = CertificateFactory.getInstance("X.509");
        KeyStore ks = KeyStore.getInstance("PKCS12");
        ks.load(null, null);
        ks.setCertificateEntry("ca", cf.generateCertificate(
                new ByteArrayInputStream(TlsTestFixtures.caPem.getBytes(StandardCharsets.US_ASCII))));
        TrustManagerFactory tmf = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
        tmf.init(ks);
        SSLContext ctx = SSLContext.getInstance("TLS");
        ctx.init(null, tmf.getTrustManagers(), null);
        return ctx;
    }

    private static void http2JavaClient() {
        List<String> out = Collections.synchronizedList(new ArrayList<>());
        withServer(true, 3, port -> {
            try (HttpClient c = HttpClient.newBuilder().sslContext(trustingTestCa()).version(HttpClient.Version.HTTP_2)
                    .connectTimeout(Duration.ofSeconds(10)).build()) {
                HttpResponse<String> r = c.send(HttpRequest.newBuilder(URI.create("https://localhost:" + port + "/get"))
                        .timeout(Duration.ofSeconds(20)).build(), HttpResponse.BodyHandlers.ofString());
                out.add(r.version() + " " + r.statusCode() + " " + r.headers().firstValue("x-test").orElse("-") + " "
                        + r.body());
                String big = "b".repeat(200_000);
                HttpResponse<String> p = c.send(HttpRequest.newBuilder(URI.create("https://localhost:" + port + "/post"))
                        .POST(HttpRequest.BodyPublishers.ofString(big)).timeout(Duration.ofSeconds(20)).build(),
                        HttpResponse.BodyHandlers.ofString());
                out.add(p.version() + " " + p.statusCode() + " "
                        + p.body().equals("echo POST https://localhost:" + port + "/post " + big));
                List<CompletableFuture<HttpResponse<String>>> many = new ArrayList<>();
                for (int k = 0; k < 50; k++) {
                    many.add(c.sendAsync(HttpRequest.newBuilder(URI.create("https://localhost:" + port + "/m/" + k))
                            .timeout(Duration.ofSeconds(20)).build(), HttpResponse.BodyHandlers.ofString()));
                }
                int ok = 0;
                for (int k = 0; k < 50; k++) {
                    HttpResponse<String> m = many.get(k).join();
                    if (m.body().equals("echo GET https://localhost:" + port + "/m/" + k + " ")) {
                        ok++;
                    }
                }
                out.add("many " + ok);
            } catch (Exception e) {
                out.add("error " + e);
            }
        });
        t.ok("h2 get " + out, out.size() > 0 && out.get(0).startsWith("HTTP_2 200 Yes echo GET https://localhost:"));
        t.ok("h2 post " + out, out.size() > 1 && out.get(1).equals("HTTP_2 200 true"));
        t.ok("h2 concurrency " + out, out.size() > 2 && out.get(2).equals("many 50"));
        t.ok("h2 seen " + seen, seen.stream().allMatch(x -> x.endsWith(" 2")));
    }

    private static boolean have(String tool) {
        for (String dir : System.getenv().getOrDefault("PATH", "").split(File.pathSeparator)) {
            if (Files.isExecutable(Path.of(dir, tool))) {
                return true;
            }
        }
        return false;
    }

    private static String run(List<String> cmd) {
        try {
            Process p = new ProcessBuilder(cmd).redirectErrorStream(true).start();
            String text = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
            p.waitFor();
            return text;
        } catch (IOException e) {
            return "IOException " + e.getMessage();
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            return "interrupted";
        }
    }

    private static void curl() throws IOException {
        if (!have("curl")) {
            System.out.println("HttpServerTest: curl not installed, curl cases skipped");
            return;
        }
        Path ca = Files.createTempFile("eco-http-ca", ".pem");
        Files.writeString(ca, TlsTestFixtures.caPem);
        List<String> out = Collections.synchronizedList(new ArrayList<>());
        withServer(true, 3, port -> {
            String resolve = "localhost:" + port + ":127.0.0.1";
            String base = "https://localhost:" + port;
            out.add(run(List.of("curl", "-sS", "--http2", "--cacert", ca.toString(), "--resolve", resolve,
                    "-o", "/dev/null", "-w", "%{http_version} %{http_code}", base + "/c1")));
            out.add(run(List.of("curl", "-sS", "--http2", "--cacert", ca.toString(), "--resolve", resolve,
                    "-d", "payload", base + "/c2")));
            out.add(run(List.of("curl", "-sS", "--http1.1", "--cacert", ca.toString(), "--resolve", resolve,
                    "-o", "/dev/null", "-w", "%{http_version} %{http_code}", base + "/c3")));
            out.add(run(List.of("curl", "-sS", "--http2", "-I", "--cacert", ca.toString(), "--resolve", resolve,
                    base + "/c4")));
        });
        Files.deleteIfExists(ca);
        t.eq("curl h2", "2 200", out.get(0));
        t.ok("curl post " + out.get(1), out.get(1).startsWith("echo POST https://localhost:")
                && out.get(1).endsWith("/c2 payload"));
        t.eq("curl h1 over tls", "1.1 200", out.get(2));
        t.ok("curl head " + out.get(3), out.get(3).startsWith("HTTP/2 200") && out.get(3).contains("x-test: Yes")
                && out.get(3).contains("content-length: "));
    }

    public static void main(String[] args) throws Exception {
        http1();
        http2JavaClient();
        curl();
        t.done();
    }
}
