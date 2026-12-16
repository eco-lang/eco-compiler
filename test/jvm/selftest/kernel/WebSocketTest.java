package kernel;

import eco.kernel.system.Stream;
import eco.kernel.system.WebSocket;
import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.system.io.stream.Streams;
import eco.kernel.system.io.ws.SocketTransport;
import eco.kernel.system.io.ws.WsDeflate;
import eco.kernel.system.io.ws.WsEvents;
import eco.kernel.system.io.ws.WsFrame;
import eco.kernel.system.io.ws.WsHandshake;
import eco.kernel.system.io.ws.WsManager;
import eco.kernel.system.io.ws.WsNet;
import eco.kernel.system.io.ws.WsPark;
import eco.kernel.system.io.ws.WsTables;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Task;
import eco.runtime.platform.Tasks;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import java.io.ByteArrayOutputStream;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.URI;
import java.net.http.HttpClient;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.HexFormat;
import java.util.List;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionStage;
import java.util.concurrent.TimeUnit;
import kernel.support.KT;
import kernel.support.TlsTestFixtures;

/**
 * The WebSocket kernels of eco/system (eco.kernel.system.WebSocket, eco.kernel.system.io.ws; plans/jvm-phase2-05-eco-kernels.md
 * WP N): the pure frame codec (decoder rules and fail codes, masking, UTF-8, Close payloads), permessage-deflate
 * (zlib's bytes for RFC 7692's example, context takeover, bombs in steps), the handshake helpers (RFC 6455's accept
 * example, head parsing), then whole WebSockets over loopback run as Elm Tasks on the event loop: this
 * implementation's client against its server (whole and compressed messages, ping, the closing handshake and
 * {@code closed}), the JDK's {@code java.net.http.WebSocket} client against this server, and, when {@code node} is on
 * PATH, the RFC 8441 client against a Node HTTP/2 peer.
 */
public final class WebSocketTest {
    private WebSocketTest() {}

    private static final KT t = KT.start("WebSocketTest");
    private static final List<String> log = new ArrayList<>();

    private static void reset() {
        EventLoop.reset();
        Streams.resetForTest();
        WsEvents.resetForTest();
        WsTables.resetForTest();
        WsPark.resetForTest();
        WsManager.resetForTest();
        log.clear();
    }

    public static void main(String[] args) throws Exception {
        codec();
        deflate();
        handshake();
        loopback(false);
        loopback(true);
        jdkClient();
        h2Client();
        t.done();
        java.lang.System.exit(0);
    }

    // --- Pure parts --------------------------------------------------------------------------------------

    private static final class Collect implements WsFrame.Sink {
        final List<String> got = new ArrayList<>();

        @Override
        public void onMessage(int opcode, byte[] payload) {
            got.add("msg " + opcode + " " + new String(payload, StandardCharsets.UTF_8));
        }

        @Override
        public void onControl(int opcode, byte[] payload) {
            got.add("ctl " + opcode + " " + HexFormat.of().formatHex(payload));
        }
    }

    private static byte[] masked(int b0, byte[] payload) {
        byte[] mask = {1, 2, 3, 4};
        return WsFrame.encodeFrame((b0 & 0x80) != 0, b0 & 0x0F, (b0 & 0x40) != 0, payload, 0, payload.length, mask);
    }

    private static String decode(boolean server, long max, byte[]... frames) {
        WsFrame.Decoder d = new WsFrame.Decoder(server, max);
        Collect c = new Collect();
        for (byte[] f : frames) {
            for (byte b : f) {   // one byte at a time: split anywhere
                d.feed(new byte[] {b}, 0, 1, c);
            }
        }
        String r = String.join(" | ", c.got);
        return d.failed() ? r + " FAIL " + d.failCode() + " " + d.failText() : r;
    }

    private static void codec() {
        byte[] hello = "Hello".getBytes(StandardCharsets.UTF_8);
        t.eq("unmasked frame bytes", "810548656c6c6f",
                HexFormat.of().formatHex(WsFrame.encodeFrame(true, 1, false, hello, 0, 5, null)));
        t.eq("RFC 6455 masked example", "818537fa213d7f9f4d5158",
                HexFormat.of().formatHex(WsFrame.encodeFrame(true, 1, false, hello, 0, 5,
                        new byte[] {0x37, (byte) 0xfa, 0x21, 0x3d})));
        t.eq("16-bit length", "827e0100", HexFormat.of().formatHex(
                java.util.Arrays.copyOf(WsFrame.encodeFrame(true, 2, false, new byte[256], 0, 256, null), 4)));
        t.eq("server decodes masked text", "msg 1 Hello", decode(true, 100, masked(0x81, hello)));
        t.eq("fragments and a ping between", "ctl 9 6869 | msg 1 Hello",
                decode(true, 100, masked(0x01, "Hel".getBytes()), masked(0x89, "hi".getBytes()),
                        masked(0x80, "lo".getBytes())));
        t.eq("unmasked client frame", " FAIL 1002 an unmasked client frame",
                decode(true, 100, WsFrame.encodeFrame(true, 1, false, hello, 0, 5, null)));
        t.eq("masked server frame", " FAIL 1002 a masked server frame", decode(false, 100, masked(0x81, hello)));
        t.eq("rsv1 without extension", " FAIL 1002 RSV1 is set without a negotiated extension",
                decode(true, 100, masked(0xC1, hello)));
        t.eq("reserved opcode", " FAIL 1002 a reserved opcode", decode(true, 100, masked(0x83, hello)));
        t.eq("fragmented control", " FAIL 1002 a fragmented control frame", decode(true, 100, masked(0x09, hello)));
        t.eq("orphan continuation", " FAIL 1002 a continuation frame without a message in progress",
                decode(true, 100, masked(0x80, hello)));
        t.eq("too big", " FAIL 1009 the message is larger than maxMessageSize", decode(true, 4, masked(0x81, hello)));
        t.eq("invalid UTF-8 fails at once", " FAIL 1007 invalid UTF-8 in a text message",
                decode(true, 100, masked(0x01, new byte[] {'a', (byte) 0xC0})));
        t.eq("split character", "msg 1 \u00e9", decode(true, 100, masked(0x01, new byte[] {(byte) 0xC3}),
                masked(0x80, new byte[] {(byte) 0xA9})));
        t.ok("surrogate rejected", !WsFrame.validUtf8(new byte[] {(byte) 0xED, (byte) 0xA0, (byte) 0x80}));
        t.ok("U+10FFFF accepted", WsFrame.validUtf8(new byte[] {(byte) 0xF4, (byte) 0x8F, (byte) 0xBF, (byte) 0xBF}));
        WsFrame.CloseParse cp = WsFrame.parseClose(new byte[] {3});
        t.eq("one-byte close", "1002 a Close frame with a 1-byte payload", cp.failCode + " " + cp.failText);
        cp = WsFrame.parseClose(new byte[] {0x03, (byte) 0xED});
        t.eq("close 1005 invalid", "1002 invalid close code 1005", cp.failCode + " " + cp.failText);
        cp = WsFrame.parseClose(WsFrame.closePayload(4000, "app".getBytes()));
        t.eq("close 4000 app", "4000 app", cp.code + " " + new String(cp.reason, StandardCharsets.UTF_8));
        t.eq("close reason cut at a character", 123,
                WsFrame.closePayload(1000, "\u00e9".repeat(100).getBytes(StandardCharsets.UTF_8)).length - 2 + 1);
    }

    private static void deflate() {
        WsDeflate.Deflater d = new WsDeflate.Deflater(15, false);
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        d.message("Hello".getBytes(), 0, 5, out);
        t.eq("RFC 7692 7.2.3.1", "f248cdc9c90700", HexFormat.of().formatHex(out.toByteArray()));
        out.reset();
        d.message("Hello".getBytes(), 0, 5, out);
        t.eq("RFC 7692 7.2.3.2 (takeover)", "f200110000", HexFormat.of().formatHex(out.toByteArray()));
        out.reset();
        d.message(new byte[0], 0, 0, out);
        t.eq("empty message", "00", HexFormat.of().formatHex(out.toByteArray()));
        WsDeflate.Inflater inf = new WsDeflate.Inflater(false);
        for (String hex : new String[] {"f248cdc9c90700", "f200110000"}) {
            byte[] z = HexFormat.of().parseHex(hex);
            inf.push(z, 0, z.length);
            inf.finish();
            ByteArrayOutputStream o = new ByteArrayOutputStream();
            WsDeflate.Inflater.Step st;
            while ((st = inf.step(o, 0)) == WsDeflate.Inflater.Step.OUTPUT) {
                // keep going
            }
            t.eq("inflate " + hex, "DONE Hello", st + " " + o);
        }
        // A bomb inflates in steps of at most 64 KiB.
        java.util.zip.Deflater big = new java.util.zip.Deflater(9, true);
        big.setInput(new byte[10 << 20]);
        big.finish();
        byte[] buf = new byte[1 << 20];
        int n = big.deflate(buf, 0, buf.length, java.util.zip.Deflater.SYNC_FLUSH);
        WsDeflate.Inflater bomb = new WsDeflate.Inflater(true);
        bomb.push(buf, 0, n);
        bomb.finish();
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        bomb.step(o, 0);
        t.eq("bomb step bounded", WsDeflate.INFLATE_STEP, o.size());
        WsDeflate.Inflater bad = new WsDeflate.Inflater(false);
        bad.push(new byte[] {(byte) 0xff, (byte) 0xff, (byte) 0xff}, 0, 3);
        bad.finish();
        t.eq("invalid data", WsDeflate.Inflater.Step.ERROR, bad.step(new ByteArrayOutputStream(), 0));
    }

    private static void handshake() {
        t.eq("RFC 6455 accept", "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", WsHandshake.acceptFor("dGhlIHNhbXBsZSBub25jZQ=="));
        t.eq("key is 24 base64 chars", 24, WsHandshake.newKey().length());
        String head = "GET /chat?x=1 HTTP/1.1\r\nHost: a\r\nUpgrade:  websocket \r\n\r\nrest";
        t.eq("head length", head.length() - 4, WsHandshake.headLength(head));
        WsHandshake.HttpHead h = new WsHandshake.HttpHead();
        t.eq("request parses", null, WsHandshake.parseRequestHead(head, h));
        t.eq("request fields", "GET /chat?x=1 1.1 Upgrade=websocket",
                h.method + " " + h.target + " " + h.version + " " + h.headers.get(1)[0] + "=" + h.headers.get(1)[1]);
        t.eq("folded line", "obsolete line folding",
                WsHandshake.parseRequestHead("GET / HTTP/1.1\r\nA: b\r\n c\r\n\r\n", new WsHandshake.HttpHead()));
        WsHandshake.HttpHead r = new WsHandshake.HttpHead();
        t.eq("status line", "an invalid status line", WsHandshake.parseResponseHead("HTTP/1.1 20x OK\r\n\r\n", r));
        t.eq("reject response", "HTTP/1.1 418 Client Error\r\nX: y\r\nContent-Length: 2\r\nConnection: close\r\n\r\nno",
                WsHandshake.serializeResponse(418, List.of(new String[] {"X", "y"}, new String[] {"connection", "k"}),
                        true, "no"));
    }

    // --- The Task DSL ------------------------------------------------------------------------------------

    private static Task then(Object task, java.util.function.Function<Object, Object> f) {
        return Task.andThen(Closure.ofFn1(v -> f.apply(v)), task);
    }

    private static Task logged(String label, Object task) {
        Task ok = then(task, v -> {
            log.add(label + ": " + show(v));
            return Task.succeed(v);
        });
        return Task.onError(Closure.ofFn1(e -> {
            log.add(label + ": err " + show(e));
            return Task.fail(e);
        }), ok);
    }

    private static String show(Object v) {
        if (v instanceof Tuple3 t3) {
            return "(" + show(t3.get(0)) + "," + show(t3.get(1)) + "," + show(t3.get(2)) + ")";
        }
        if (v instanceof Tuple2 t2) {
            return "(" + show(t2.get(0)) + "," + show(t2.get(1)) + ")";
        }
        if (v instanceof ElmBytes) {
            return "bytes" + ElmBytes.toByteArray(v).length;
        }
        if (v == Empty.INSTANCE) {
            return "\"\"";
        }
        if (Rt.isStr(v)) {
            return "\"" + Rt.str(v) + "\"";
        }
        return String.valueOf(v);
    }

    private static Object list(Object... xs) {
        Object acc = Empty.INSTANCE;
        for (int i = xs.length - 1; i >= 0; i--) {
            acc = Shapes.cons(xs[i], acc);
        }
        return acc;
    }

    private static Object pair(String a, String b) {
        return Rt.tuple2(Rt.fromJavaString(a), Rt.fromJavaString(b));
    }

    private static String header(Object headers, String name) {
        for (Object c = headers; c instanceof Cons cons; c = cons.tail()) {
            Tuple2 h = (Tuple2) cons.head();
            if (Rt.str(h.get(0)).equalsIgnoreCase(name)) {
                return Rt.str(((Cons) h.get(1)).head());
            }
        }
        return null;
    }

    private static Object params(long role, long threshold) {
        return Rt.tuple3(Rt.tuple3(role, 1L, 16L << 20), Rt.tuple3(0L, 0L, 0L),
                Rt.tuple3(threshold, Rt.tuple2(Boolean.FALSE, 15L), Rt.tuple2(Boolean.FALSE, 15L)));
    }

    private static final Object ID = Closure.ofFn1(v -> v);

    private static Object text(String s) {
        return Rt.tuple3(1L, Rt.fromJavaString(s), ElmBytes.wrap(new byte[0]));
    }

    private static void runLoop(Task... tasks) {
        for (Task task : tasks) {
            EventLoop.rawSpawn(task);
        }
        EventLoop.runEventLoop();
    }

    /** Server side: accepts on {@code ss}, reads the upgrade, opens with 101; echoes one message, then reads the end. */
    private static Task server(ServerSocket ss, long threshold, String exts) {
        Task accept = Tasks.blocking(() -> {
            Socket s = ss.accept();
            WsNet.setTakeOver((id, reason) -> {
                try {
                    return new WsNet.Ok(new SocketTransport(s), new byte[0]);
                } catch (java.io.IOException e) {
                    return new WsNet.Gone();
                }
            });
            return 7L;
        }, id -> Task.succeed(id));
        return then(accept, id -> then(logged("server upgrade", WebSocket.readUpgrade((Long) id, 5000)), up -> {
            Tuple3 u = (Tuple3) up;
            long hsId = u.getLong(0);
            Object headers = ((Tuple3) u.get(2)).get(0);
            String key = header(headers, "Sec-WebSocket-Key");
            List<Object> hs = new ArrayList<>(List.of(pair("Upgrade", "websocket"), pair("Connection", "Upgrade"),
                    pair("Sec-WebSocket-Accept", Rt.str(WebSocket.acceptFor(Rt.fromJavaString(key))))));
            if (exts != null) {
                hs.add(pair("Sec-WebSocket-Extensions", exts));
            }
            Object resp = Rt.tuple2(101L, list(hs.toArray()));
            return then(WebSocket.open(hsId, resp, params(1, threshold), ID, ID), opened -> {
                Tuple3 o = (Tuple3) opened;
                long wsId = o.getLong(0);
                long rid = ((Tuple2) o.get(1)).getLong(0), wid = ((Tuple2) o.get(1)).getLong(1);
                return then(logged("server got", Stream.read(rid)), msg ->
                        then(Stream.write(msg, wid), x -> Task.onError(Closure.ofFn1(e -> {
                            log.add("server end: " + show(e));
                            return logged("server closed", WebSocket.closed(wsId));
                        }), then(Stream.read(rid), more -> Task.succeed(more)))));
            });
        }));
    }

    private static void loopback(boolean compress) throws Exception {
        reset();
        try (ServerSocket ss = new ServerSocket(0, 5, InetAddress.getLoopbackAddress())) {
            int port = ss.getLocalPort();
            String key = WsHandshake.newKey();
            Object request = Rt.tuple2(Rt.fromJavaString("/chat"),
                    list(pair("Host", "127.0.0.1:" + port), pair("Upgrade", "websocket"), pair("Connection", "Upgrade"),
                            pair("Sec-WebSocket-Key", key), pair("Sec-WebSocket-Version", "13")));
            Object target = Rt.tuple3(list(Rt.fromJavaString("127.0.0.1")), (long) port, 5000L);
            Object tls = Rt.tuple3(Rt.tuple2(Boolean.FALSE, Empty.INSTANCE), Rt.tuple2(0L, Empty.INSTANCE),
                    Rt.tuple2(Boolean.FALSE, Boolean.FALSE));
            long threshold = compress ? 0 : -1;
            Task client = then(logged("dial", WebSocket.dial(target, tls, request)), d -> {
                Tuple3 r = (Tuple3) d;
                String accept = header(r.get(2), "Sec-WebSocket-Accept");
                log.add("accept ok: " + WsHandshake.acceptFor(key).equals(accept));
                return then(WebSocket.open(r.getLong(0), Rt.tuple2(0L, Empty.INSTANCE), params(0, threshold), ID, ID),
                        opened -> {
                            Tuple3 o = (Tuple3) opened;
                            long wsId = o.getLong(0);
                            long rid = ((Tuple2) o.get(1)).getLong(0), wid = ((Tuple2) o.get(1)).getLong(1);
                            return then(Stream.write(text("hello " + "x".repeat(300)), wid), x ->
                                    then(logged("client got", Stream.read(rid)), y ->
                                            then(logged("ping", then(WebSocket.ping(wsId), rtt -> Task.succeed(
                                                    Rt.fromJavaString((Long) rtt >= 0 ? "ok" : "neg")))), z ->
                                                    then(WebSocket.close(wsId, 1000, Rt.fromJavaString("bye")), w ->
                                                            logged("client closed", WebSocket.closed(wsId))))));
                        });
            });
            runLoop(server(ss, threshold, compress ? "permessage-deflate" : null), client);
        }
        String body = "\"hello " + "x".repeat(300) + "\"";
        t.eq("loopback " + compress, List.of(
                "server upgrade: (1,(\"GET\",\"/chat\",\"1.1\"),(" + "<h>" + ",false,(0,\"127.0.0.1\",<p>)))",
                "dial: (2,(101,false),<h>)", "accept ok: true", "server got: (1," + body + ",\"\")",
                "client got: (1," + body + ",\"\")", "ping: \"ok\"", "server end: (0,\"\")",
                "server closed: (1000,\"bye\",true)", "client closed: (1000,\"\",true)").stream().sorted().toList()
                .toString(), normalise(log).stream().sorted().toList().toString());
    }

    /** Replaces header lists and ephemeral ports with placeholders, and sorts the two sides' logs stably. */
    private static List<String> normalise(List<String> l) {
        List<String> out = new ArrayList<>();
        for (String s : l) {
            s = s.replaceAll("\\(\"[A-Za-z-]+\",\\[[^]]*\\]\\)", "H").replaceAll("[A-Za-z.@0-9]*Cons[OJDC]?@[0-9a-f]+", "<h>");
            s = s.replaceAll(",\\(0,\"127.0.0.1\",[0-9]+\\)", ",(0,\"127.0.0.1\",<p>)");
            out.add(s);
        }
        return out;
    }

    // --- The JDK client against this server --------------------------------------------------------------

    private static void jdkClient() throws Exception {
        reset();
        List<String> jdk = java.util.Collections.synchronizedList(new ArrayList<>());
        try (ServerSocket ss = new ServerSocket(0, 5, InetAddress.getLoopbackAddress())) {
            int port = ss.getLocalPort();
            Thread peer = Thread.ofVirtual().start(() -> {
                try {
                    CompletableFuture<Void> closed = new CompletableFuture<>();
                    java.net.http.WebSocket ws = HttpClient.newHttpClient().newWebSocketBuilder()
                            .buildAsync(URI.create("ws://127.0.0.1:" + port + "/jdk"), new java.net.http.WebSocket.Listener() {
                                @Override
                                public CompletionStage<?> onText(java.net.http.WebSocket w, CharSequence data, boolean last) {
                                    jdk.add("jdk got " + data);
                                    w.sendClose(1000, "done");
                                    w.request(1);
                                    return null;
                                }

                                @Override
                                public CompletionStage<?> onClose(java.net.http.WebSocket w, int code, String reason) {
                                    jdk.add("jdk close " + code + " " + reason);
                                    closed.complete(null);
                                    return null;
                                }
                            }).get(10, TimeUnit.SECONDS);
                    ws.sendText("from the jdk", true).get(10, TimeUnit.SECONDS);
                    closed.get(10, TimeUnit.SECONDS);
                } catch (Exception e) {
                    jdk.add("jdk failed " + e);
                }
            });
            runLoop(server(ss, -1, null));
            peer.join(15000);
        }
        List<String> l = normalise(log);
        t.eq("jdk: server got", "server got: (1,\"from the jdk\",\"\")", l.size() > 1 ? l.get(1) : "?");
        t.eq("jdk: server closed", "server closed: (1000,\"done\",true)", l.get(l.size() - 1));
        t.eq("jdk side", "[jdk got from the jdk, jdk close 1000 ]", jdk.toString());
    }

    // --- RFC 8441 client against a Node HTTP/2 peer ------------------------------------------------------

    private static final String NODE_PEER = """
            'use strict';
            const http2 = require('http2'), fs = require('fs');
            const dir = process.argv[2];
            const srv = http2.createSecureServer({ key: fs.readFileSync(dir + '/key.pem'),
              cert: fs.readFileSync(dir + '/cert.pem'), settings: { enableConnectProtocol: true } });
            srv.on('stream', (st, h) => {
              console.error('stream ' + h[':method'] + ' ' + h[':protocol'] + ' ' + h[':path'] + ' '
                + h[':authority'] + ' ' + h['sec-websocket-version']);
              st.respond({ ':status': 200 });
              let buf = Buffer.alloc(0);
              st.on('data', (d) => {
                buf = Buffer.concat([buf, d]);
                while (buf.length >= 6) {
                  const op = buf[0] & 15, len = buf[1] & 127;
                  if (len >= 126 || buf.length < 6 + len) return;
                  const key = buf.subarray(2, 6), p = Buffer.from(buf.subarray(6, 6 + len));
                  for (let i = 0; i < len; i++) p[i] ^= key[i % 4];
                  buf = buf.subarray(6 + len);
                  st.write(Buffer.concat([Buffer.from([128 + op, len]), p]));
                  if (op === 8) st.end();
                }
              });
              st.on('end', () => {});
              st.on('close', () => { console.error('stream closed ' + st.rstCode); srv.close(); });
            });
            srv.listen(0, '127.0.0.1', () => console.log(srv.address().port));
            """;

    private static void h2Client() throws Exception {
        Path dir = Files.createTempDirectory("ws-h2");
        Process node;
        try {
            Files.writeString(dir.resolve("peer.js"), NODE_PEER);
            Files.writeString(dir.resolve("cert.pem"), TlsTestFixtures.serverCertPem);
            Files.writeString(dir.resolve("key.pem"), TlsTestFixtures.serverKeyPem);
            node = new ProcessBuilder("node", dir.resolve("peer.js").toString(), dir.toString())
                    .redirectError(ProcessBuilder.Redirect.INHERIT).start();
        } catch (java.io.IOException e) {
            java.lang.System.out.println("WebSocketTest: node not available, the HTTP/2 case is skipped");
            return;
        }
        String portLine = new java.io.BufferedReader(new java.io.InputStreamReader(node.getInputStream())).readLine();
        long port = Long.parseLong(portLine.trim());
        reset();
        Object request = Rt.tuple2(Rt.fromJavaString("/h2ws"),
                list(pair("Host", "localhost:" + port), pair("Upgrade", "websocket"), pair("Connection", "Upgrade"),
                        pair("Sec-WebSocket-Key", WsHandshake.newKey()), pair("Sec-WebSocket-Version", "13")));
        Object target = Rt.tuple3(list(Rt.fromJavaString("127.0.0.1")), port, 5000L);
        Object tls = Rt.tuple3(Rt.tuple2(Boolean.TRUE, Rt.fromJavaString("localhost")),
                Rt.tuple2(1L, Rt.fromJavaString(TlsTestFixtures.caPem)), Rt.tuple2(Boolean.TRUE, Boolean.FALSE));
        Task client = then(logged("dial", WebSocket.dial(target, tls, request)), d -> {
            Tuple3 r = (Tuple3) d;
            return then(WebSocket.open(r.getLong(0), Rt.tuple2(0L, Empty.INSTANCE), params(0, -1), ID, ID), opened -> {
                Tuple3 o = (Tuple3) opened;
                long wsId = o.getLong(0);
                long rid = ((Tuple2) o.get(1)).getLong(0), wid = ((Tuple2) o.get(1)).getLong(1);
                return then(Stream.write(text("over h2"), wid), x ->
                        then(logged("got", Stream.read(rid)), y ->
                                then(WebSocket.close(wsId, 1000, Rt.fromJavaString("h2 bye")), w ->
                                        logged("closed", WebSocket.closed(wsId)))));
            });
        });
        Task guarded = Task.onError(Closure.ofFn1(e -> Task.succeed(Empty.INSTANCE)), client);
        runLoop(guarded);
        node.waitFor(10, TimeUnit.SECONDS);
        node.destroy();
        t.eq("h2 client", "[dial: (1,(200,true),<h>), got: (1,\"over h2\",\"\"), closed: (1000,\"h2 bye\",true)]",
                normalise(log).toString());
    }
}
