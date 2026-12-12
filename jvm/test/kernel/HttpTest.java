package kernel;

import static kernel.support.KT.fn1;
import static kernel.support.KT.fn2;
import static kernel.support.KT.list;

import eco.kernel.elm.Http;
import eco.kernel.elm.Platform;
import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.elm.http.HttpKernel;
import eco.kernel.io.httpclient.CurlCode;
import eco.kernel.io.httpclient.CurlEasy;
import eco.kernel.io.httpclient.CurlUrl;
import eco.kernel.io.httpclient.HttpTransfer;
import eco.kernel.io.httpclient.ProxyEnv;
import eco.kernel.platform.Effects;
import eco.kernel.platform.ElmProcess;
import eco.kernel.platform.EventLoop;
import eco.kernel.platform.Task;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.NullCons;
import eco.runtime.Record;
import eco.runtime.Rt;
import eco.runtime.Tuple2;
import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.function.BiFunction;
import java.util.function.Supplier;
import kernel.support.HttpTestServer;
import kernel.support.KT;

/**
 * Self-test of the elm/http kernel (eco.kernel.elm.Http, eco.kernel.elm.http.*), its HTTP/1.1 client
 * (eco.kernel.io.httpclient.CurlEasy, CurlUrl, ProxyEnv) and the streaming transfer of eco/system's
 * Http.Stream (HttpTransfer), against an in-JVM raw test server.
 *
 * <ul>
 *   <li>The request bytes are the ones libcurl 7.88 sends for the same options (checked against the
 *       curl 7.88.1 command line in this container: Host and Accept first, custom headers in order,
 *       "Name:" removing and "Name;" emptying a header, Content-Length then the x-www-form-urlencoded
 *       default after them, Content-Length: 0 for an empty PUT, chunked bodies, Expect: 100-continue
 *       above 1 MiB, POST kept as a custom method across a 302 but switched to GET without one).
 *   <li>Response handling as libcurl (same check): HTTP/0.9, bad codes and versions as
 *       UNSUPPORTED_PROTOCOL; short and cut-off bodies as PARTIAL_FILE; a bad chunk as RECV_ERROR;
 *       no reply as GOT_NOTHING; a head cut off by the close as success; a vertical-tab Location and
 *       "Location :" not followed; relative targets resolved and URL-encoded; trailers and interim
 *       responses through the header callback; gzip and deflate decoded; the effective URL normalised.
 *   <li>URL parsing and proxy selection rules (libcurl's {@code parseurl} and {@code detect_proxy}).
 *   <li>The kernel through a worker: Response shapes, metadata (status text from the reason table,
 *       final URL, headers as a valid red-black Dict, last duplicate winning, every hop's headers),
 *       bodies (string, JSON, bytes, multipart with the native boundary), BadUrl for bad URLs and
 *       methods, Timeout, NetworkError, progress ticks and their Nothing size, cancel, kill,
 *       Cmd.map / Sub.map through the manager, and no hold left behind.
 *   <li>HttpTransfer events: status text, headers in arrival order, the fallback head of a response
 *       libcurl took as final, BadUrl, Timeout and NetworkError.
 * </ul>
 */
public final class HttpTest {
    private HttpTest() {}

    private static final KT t = KT.start("HttpTest");
    private static HttpTestServer server;

    public static void main(String[] args) throws Exception {
        Http.emptyBody(); // declares the built-in manager
        try (HttpTestServer s = new HttpTestServer()) {
            server = s;
            urls();
            proxies();
            wire();
            responses();
            kernel();
            transfers();
        }
        t.done();
    }

    // =============================================================================================
    // CurlUrl
    // =============================================================================================

    private static String norm(String url) {
        try {
            return CurlUrl.parse(url).toString();
        } catch (CurlUrl.Rejected r) {
            return "rejected " + r.code;
        }
    }

    private static void urls() throws CurlUrl.Rejected {
        t.eq("dot segments, fragment kept", "http://h/i/j?q=1#frag", norm("http://h/h/../i/./j?q=1#frag"));
        t.eq("empty path is /", "http://h/", norm("http://h"));
        t.eq("scheme lower-cased", "http://h/x", norm("HTTP://h/x"));
        t.eq("scheme guessed", "http://127.0.0.1:80/y", norm("127.0.0.1:80/y"));
        t.eq("IPv4 shorthand", "http://127.0.0.1/z", norm("http://127.1/z"));
        t.eq("port normalised", "http://h:8080/", norm("http://h:08080"));
        t.eq("empty query left out", "http://h/p", norm("http://h/p?"));
        t.eq("space rejected", "rejected URL_MALFORMAT", norm("not a url"));
        t.eq("space in host rejected", "rejected URL_MALFORMAT", norm("http://exa mple.com/"));
        t.eq("bad port rejected", "rejected URL_MALFORMAT", norm("http://h:99999/"));
        t.eq("up to three slashes", "http://x/", norm("http:///x"));
        t.eq("no host rejected", "rejected URL_MALFORMAT", norm("http://:80/"));
        t.eq("escaped host decoded", "http://ab/", norm("http://a%62/"));
        t.eq("bad host char rejected", "rejected URL_MALFORMAT", norm("http://a{b}/"));
        t.eq("unknown scheme parses", "foo://example.invalid/x", norm("foo://example.invalid/x"));
        CurlUrl base = CurlUrl.parse("http://h:1/a/b/c?x=1");
        t.eq("relative", "http://h:1/a/b/d", base.resolve("d").toString());
        t.eq("parent", "http://h:1/a/d", base.resolve("../d").toString());
        t.eq("absolute path", "http://h:1/d?y", base.resolve("/d?y").toString());
        t.eq("query only", "http://h:1/a/b/c?z", base.resolve("?z").toString());
        t.eq("protocol relative", "http://other/p", base.resolve("//other/p").toString());
        t.eq("spaces encoded", "http://h:1/a/b/s%20t?u+v", base.resolve("s t?u v").toString());
        t.eq("high bytes escaped", "http://h:1/a/b/%c3%a9", base.resolve("Ã©").toString());
        t.eq("absolute URL", "https://x/", base.resolve("https://x").toString());
        CurlUrl v6 = CurlUrl.parse("http://[::1]:8080/p");
        t.eq("IPv6 host header", "[::1]:8080", v6.hostHeader());
        t.eq("IPv6 connect host", "::1", v6.connectHost());
        t.eq("default port omitted from Host", "h", CurlUrl.parse("https://h:443/").hostHeader());
    }

    // =============================================================================================
    // ProxyEnv
    // =============================================================================================

    private static ProxyEnv.Proxy proxy(Map<String, String> env, String url) throws CurlUrl.Rejected {
        ProxyEnv.setEnvForTests(env::get);
        try {
            return ProxyEnv.forUrl(CurlUrl.parse(url));
        } finally {
            ProxyEnv.setEnvForTests(null);
        }
    }

    private static void proxies() throws CurlUrl.Rejected {
        Map<String, String> env = new HashMap<>();
        env.put("HTTP_PROXY", "http://up:1");
        t.ok("upper-case HTTP_PROXY ignored", proxy(env, "http://h/") == null);
        env.put("ALL_PROXY", "all:2");
        t.eq("ALL_PROXY after it", "all:2", hp(proxy(env, "http://h/")));
        env.put("HTTPS_PROXY", "https-up:3");
        t.eq("HTTPS_PROXY for https", "https-up:3", hp(proxy(env, "https://h/")));
        env.put("https_proxy", "https-low");
        t.eq("lower case first; port 1080 by default", "https-low:1080", hp(proxy(env, "https://h/")));
        env.put("https_proxy", "");
        t.ok("an empty value means none", proxy(env, "https://h/") == null);
        env.put("https_proxy", "p:4");
        env.put("no_proxy", "example.com, .other.org 10.0.0.0/8");
        t.ok("no_proxy domain", proxy(env, "https://www.example.com/") == null);
        t.ok("no_proxy exact", proxy(env, "https://example.com/") == null);
        t.ok("no_proxy leading dot", proxy(env, "https://a.other.org/") == null);
        t.ok("no_proxy suffix only at a dot", proxy(env, "https://notexample.com/") != null);
        t.ok("no_proxy CIDR", proxy(env, "https://10.1.2.3/") == null);
        env.put("no_proxy", "*");
        t.ok("no_proxy *", proxy(env, "https://anything/") == null);
        env.remove("no_proxy");
        env.put("NO_PROXY", "h");
        t.ok("NO_PROXY", proxy(env, "https://h/") == null);
    }

    private static String hp(ProxyEnv.Proxy p) {
        return p == null ? "none" : p.host() + ":" + p.port();
    }

    // =============================================================================================
    // Request bytes (compared with libcurl 7.88.1's)
    // =============================================================================================

    private static CurlEasy easy(String path) {
        CurlEasy c = new CurlEasy();
        c.url = server.base() + path;
        return c;
    }

    private static String last() {
        return server.requests.get(server.requests.size() - 1);
    }

    private static String host() {
        return "Host: 127.0.0.1:" + server.port() + "\r\n";
    }

    private static void wire() {
        CurlEasy c = easy("/echo");
        c.httpHeaders = List.of("X-A: 1");
        t.eq("GET", CurlCode.OK, c.perform());
        t.eq("GET bytes", "GET /echo HTTP/1.1\r\n" + host() + "Accept: */*\r\nX-A: 1\r\n\r\n", last());

        c = easy("/echo");
        c.postFields = "abc".getBytes(StandardCharsets.ISO_8859_1);
        c.httpHeaders = List.of("Content-Type: text/plain");
        c.perform();
        t.eq("POST bytes", "POST /echo HTTP/1.1\r\n" + host() + "Accept: */*\r\nContent-Type: text/plain\r\n"
                + "Content-Length: 3\r\n\r\nabc", last());

        c = easy("/echo");
        c.customRequest = "PUT";
        c.postFields = new byte[0];
        c.perform();
        t.eq("empty PUT bytes", "PUT /echo HTTP/1.1\r\n" + host() + "Accept: */*\r\nContent-Length: 0\r\n"
                + "Content-Type: application/x-www-form-urlencoded\r\n\r\n", last());

        c = easy("/echo");
        c.customRequest = "DELETE";
        c.perform();
        t.eq("DELETE bytes", "DELETE /echo HTTP/1.1\r\n" + host() + "Accept: */*\r\n\r\n", last());

        c = easy("/echo");
        c.httpHeaders = List.of("Accept:", "X-Empty;", "X-B: two words", "X-Blank:   ");
        c.perform();
        t.eq("removed and empty headers", "GET /echo HTTP/1.1\r\n" + host() + "X-Empty:\r\nX-B: two words\r\n\r\n", last());

        c = easy("/echo");
        c.acceptEncoding = "";
        c.perform();
        t.eq("Accept-Encoding", "GET /echo HTTP/1.1\r\n" + host() + "Accept: */*\r\nAccept-Encoding: deflate, gzip\r\n\r\n", last());

        c = easy("/echo");
        c.customRequest = "PUT";
        c.postStream = true;
        c.httpHeaders = List.of("Transfer-Encoding: chunked", "Expect:");
        boolean[] sent = {false};
        c.readFn = (buf, max) -> {
            if (sent[0]) {
                return 0;
            }
            sent[0] = true;
            System.arraycopy("hello".getBytes(StandardCharsets.ISO_8859_1), 0, buf, 0, 5);
            return 5;
        };
        c.perform();
        t.eq("chunked PUT bytes", "PUT /echo HTTP/1.1\r\n" + host() + "Accept: */*\r\nTransfer-Encoding: chunked\r\n"
                + "Content-Type: application/x-www-form-urlencoded\r\n\r\n5\r\nhello\r\n0\r\n\r\n", last());

        c = easy("/echo");
        c.postFields = new byte[1_100_000];
        t.eq("big POST", CurlCode.OK, c.perform());
        String big = last();
        t.ok("big POST asks Expect: 100-continue", big.startsWith("POST /echo HTTP/1.1\r\n" + host() + "Accept: */*\r\n"
                + "Content-Length: 1100000\r\nContent-Type: application/x-www-form-urlencoded\r\nExpect: 100-continue\r\n\r\n"));
        t.eq("big POST body sent", 1_100_000, big.length() - big.indexOf("\r\n\r\n") - 4);

        int before = server.requests.size();
        c = easy("/redirect");
        c.customRequest = "POST";
        c.postFields = "x".getBytes(StandardCharsets.ISO_8859_1);
        c.followLocation = true;
        t.eq("custom POST through 302", CurlCode.OK, c.perform());
        t.eq("custom method kept, body dropped", "POST /echo HTTP/1.1\r\n" + host() + "Accept: */*\r\n\r\n", server.requests.get(before + 1));
        t.eq("effective URL", server.base() + "/echo", c.effectiveUrl);
        c = easy("/redirect");
        c.postFields = "x".getBytes(StandardCharsets.ISO_8859_1);
        c.followLocation = true;
        c.perform();
        t.eq("POST becomes GET on 302", "GET /echo HTTP/1.1\r\n" + host() + "Accept: */*\r\n\r\n", last());
    }

    // =============================================================================================
    // Response handling (compared with libcurl 7.88.1's)
    // =============================================================================================

    private record Outcome(CurlCode code, long status, String url, String body, String headers) {}

    private static Outcome get(String name, String response) {
        server.canned(name, response);
        CurlEasy c = easy("/canned/" + name);
        c.followLocation = true;
        c.maxRedirs = 5;
        c.acceptEncoding = "";
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        StringBuilder h = new StringBuilder();
        c.writeFn = d -> {
            b.writeBytes(d);
            return true;
        };
        c.headerFn = l -> {
            h.append(new String(l, StandardCharsets.ISO_8859_1));
            return true;
        };
        CurlCode r = c.perform();
        return new Outcome(r, c.responseCode, c.effectiveUrl, b.toString(StandardCharsets.ISO_8859_1), h.toString());
    }

    private static void responses() throws Exception {
        t.eq("short body", CurlCode.PARTIAL_FILE, get("short", "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nab").code());
        Outcome nine = get("nine", "hello there\r\n");
        t.eq("HTTP/0.9", CurlCode.UNSUPPORTED_PROTOCOL, nine.code());
        t.eq("HTTP/0.9 has no status", 0L, nine.status());
        t.eq("four-digit code", CurlCode.UNSUPPORTED_PROTOCOL, get("c4", "HTTP/1.1 2000 X\r\n\r\n").code());
        t.eq("code below 100", CurlCode.UNSUPPORTED_PROTOCOL, get("c99", "HTTP/1.1 99 X\r\n\r\n").code());
        t.eq("HTTP/1.2", CurlCode.UNSUPPORTED_PROTOCOL, get("v12", "HTTP/1.2 200 OK\r\nContent-Length: 0\r\n\r\n").code());
        t.eq("HTTP/2 status line", "ok", get("h2", "HTTP/2 200 \r\ncontent-length: 2\r\n\r\nok").body());
        Outcome ch = get("chunk", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nok\r\n0\r\nX-Trailer: t\r\n\r\n");
        t.eq("chunked body", "ok", ch.body());
        t.ok("trailer through the header callback", ch.headers().endsWith("\r\n\r\nX-Trailer: t\r\n"));
        t.eq("bad chunk", CurlCode.RECV_ERROR, get("badchunk", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\nok\r\n0\r\n\r\n").code());
        t.eq("cut chunk", CurlCode.PARTIAL_FILE, get("cutchunk", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nok\r\n").code());
        Outcome cont = get("cont", "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
        t.eq("interim response", "ok", cont.body());
        t.ok("interim head through the header callback", cont.headers().startsWith("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\n"));
        Outcome vt = get("vt", "HTTP/1.1 302 Found\r\nLocation: \u000b\r\nContent-Length: 5\r\n\r\nmoved");
        t.eq("vertical-tab Location not followed", "302 moved", vt.status() + " " + vt.body());
        Outcome sp = get("sp", "HTTP/1.1 302 Found\r\nLocation : /echo\r\nContent-Length: 5\r\n\r\nmoved");
        t.eq("'Location :' not followed", "302 moved", sp.status() + " " + sp.body());
        Outcome rel = get("rel", "HTTP/1.1 301 Moved\r\nLocation: a b/../ok?x y\r\nContent-Length: 0\r\n\r\n");
        t.eq("relative Location encoded", server.base() + "/canned/ok?x+y", rel.url());
        t.eq("bad Content-Length", CurlCode.WEIRD_SERVER_REPLY, get("badcl", "HTTP/1.1 200 OK\r\nContent-Length: abc\r\n\r\nok").code());
        t.eq("no reply", CurlCode.GOT_NOTHING, get("empty", "").code());
        Outcome ph = get("partialhead", "HTTP/1.1 200 OK\r\nX-Y: 1\r\n");
        t.eq("head cut off by the close", "OK 200 ", ph.code() + " " + ph.status() + " " + ph.body());
        t.eq("LF line ends", "ok", get("lf", "HTTP/1.1 200 OK\nContent-Length: 2\n\nok").body());
        t.eq("no reason phrase", "ok", get("noreason", "HTTP/1.1 200\r\nContent-Length: 2\r\n\r\nok").body());
        Outcome loop = get("loop", "HTTP/1.1 302 Found\r\nLocation: /canned/loop\r\nContent-Length: 0\r\n\r\n");
        t.eq("redirect limit", CurlCode.TOO_MANY_REDIRECTS + " 302", loop.code() + " " + loop.status());
        t.eq("redirect to ftp", CurlCode.UNSUPPORTED_PROTOCOL,
                get("ftp", "HTTP/1.1 302 Found\r\nLocation: ftp://127.0.0.1:1/x\r\nContent-Length: 0\r\n\r\n").code());
        ByteArrayOutputStream gz = new ByteArrayOutputStream();
        try (java.util.zip.GZIPOutputStream z = new java.util.zip.GZIPOutputStream(gz)) {
            z.write("hello gzip".getBytes(StandardCharsets.ISO_8859_1));
        }
        String gzBody = gz.toString(StandardCharsets.ISO_8859_1);
        t.eq("gzip decoded", "hello gzip", get("gz", "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: " + gzBody.length()
                + "\r\n\r\n" + gzBody).body());
        java.util.zip.Deflater d = new java.util.zip.Deflater();
        d.setInput("hello defl".getBytes(StandardCharsets.ISO_8859_1));
        d.finish();
        byte[] dbuf = new byte[100];
        int dn = d.deflate(dbuf);
        d.end();
        String dBody = new String(dbuf, 0, dn, StandardCharsets.ISO_8859_1);
        t.eq("deflate decoded", "hello defl", get("defl", "HTTP/1.1 200 OK\r\nContent-Encoding: deflate\r\nContent-Length: " + dn
                + "\r\n\r\n" + dBody).body());

        // time limit and connection failures
        CurlEasy c = easy("/slow?ms=2000");
        c.timeoutMs = 150;
        long t0 = System.nanoTime();
        t.eq("timeout", CurlCode.OPERATION_TIMEDOUT, c.perform());
        t.ok("timeout prompt", (System.nanoTime() - t0) / 1_000_000 < 1500);
        c = new CurlEasy();
        c.url = "http://127.0.0.1:9/";
        t.eq("refused", CurlCode.COULDNT_CONNECT, c.perform());
        c = new CurlEasy();
        c.url = "https://127.0.0.1:" + server.port() + "/";
        c.caInfo = "/nonexistent/ca.pem";
        t.eq("unreadable CA file", CurlCode.SSL_CACERT_BADFILE, c.perform());
        c = easy("/slow?ms=2000");
        CurlEasy aborting = c;
        Thread.ofVirtual().start(() -> {
            try {
                Thread.sleep(100);
            } catch (InterruptedException e) {
                return;
            }
            aborting.wakeup();
        });
        t.eq("wakeup aborts", CurlCode.ABORTED_BY_CALLBACK, c.perform());
    }

    // =============================================================================================
    // The kernel through a worker
    // =============================================================================================

    private static final List<Object> msgs = new ArrayList<>();
    private static final Object NONE = Platform.batch(Empty.INSTANCE);

    private static void reset() {
        EventLoop.reset();
        Effects.reset();
        HttpKernel.resetForTests();
    }

    /** Runs a worker whose init command is {@code init}; {@code onMsg} gives the next command (or null). */
    private static void worker(Supplier<Object> init, BiFunction<Object, Integer, Object> onMsg, Supplier<Object> subs) {
        reset();
        msgs.clear();
        Object initFn = fn1(flags -> new Tuple2(0L, init.get()));
        Object update = fn2((msg, model) -> {
            msgs.add(msg);
            Object next = onMsg == null ? null : onMsg.apply(msg, msgs.size());
            return new Tuple2(model, next == null ? NONE : next);
        });
        Object subscriptions = fn1(model -> subs == null ? NONE : subs.get());
        Platform.worker(new Record(new Object[] {initFn, subscriptions, update}));
        t.eq("no hold remains", 0, EventLoop.holds());
    }

    private static Object s(String v) {
        return Rt.fromJavaString(v);
    }

    private static final Object IDENTITY = fn1(x -> x);
    private static final Object EXPECT_STRING = Http.expect(Empty.INSTANCE, IDENTITY, IDENTITY);
    private static final Object EXPECT_BYTES = Http.expect(s("arraybuffer"), fn1(Http::toDataView), IDENTITY);

    private static Object header(String k, String v) {
        return new Custom(0, new Object[] {s(k), s(v)});
    }

    private static Object just(Object v) {
        return new Custom(0, new Object[] {v});
    }

    private static Object request(String method, String url, Object headers, Object body, Object expect, Object timeout,
            Object tracker) {
        return new Record(new Object[] {Boolean.FALSE, body, expect, headers, s(method), timeout, tracker, s(url)});
    }

    private static Object cmd(String method, String path, Object headers, Object body, Object expect, Object timeout, Object tracker) {
        String url = path.contains("://") || !path.startsWith("/") ? path : server.base() + path;
        return Platform.leaf(s("Http"), new Custom(1, new Object[] {request(method, url, headers, body, expect, timeout, tracker)}));
    }

    private static Object get(String path) {
        return cmd("GET", path, Empty.INSTANCE, Http.emptyBody(), EXPECT_STRING, Empty.INSTANCE, Empty.INSTANCE);
    }

    /** The one message of a worker that sends {@code c}. */
    private static Object one(Object c) {
        worker(() -> c, null, null);
        t.eq("one response", 1, msgs.size());
        return msgs.isEmpty() ? null : msgs.get(0);
    }

    private static Record meta(Object response) {
        return (Record) ((Custom) response).fields[0];
    }

    private static String body(Object response) {
        return Rt.str(((Custom) response).fields[1]);
    }

    /** The Dict's pairs in order, after checking it is a valid red-black tree. */
    private static Map<String, String> dict(Object d) {
        Map<String, String> out = new java.util.LinkedHashMap<>();
        t.ok("Dict root is black", !(d instanceof Custom c) || c.fields[0] == NullCons.of(1));
        int bh = blackHeight(d, out, false);
        t.ok("Dict black heights agree", bh >= 0);
        List<String> keys = new ArrayList<>(out.keySet());
        List<String> sorted = new ArrayList<>(keys);
        java.util.Collections.sort(sorted);
        t.eq("Dict keys in order", sorted, keys);
        return out;
    }

    private static int blackHeight(Object n, Map<String, String> out, boolean parentRed) {
        if (!(n instanceof Custom c)) {
            t.same("Dict leaf is RBEmpty", NullCons.of(1), n);
            return 1;
        }
        t.eq("RBNode tag", 0xFFFF, c.tag);
        boolean red = c.fields[0] == NullCons.of(0);
        t.ok("no red node with a red parent", !(red && parentRed));
        int l = blackHeight(c.fields[3], out, red);
        out.put(Rt.str(c.fields[1]), Rt.str(c.fields[2]));
        int r = blackHeight(c.fields[4], out, red);
        return l < 0 || l != r ? -1 : l + (red ? 0 : 1);
    }

    private static void kernel() {
        String port = String.valueOf(server.port());
        // GoodStatus_ with metadata
        Object r = one(cmd("GET", "/echo", list(header("X-Client", "abc")), Http.emptyBody(), EXPECT_STRING, Empty.INSTANCE, Empty.INSTANCE));
        t.eq("GoodStatus_", 4, ((Custom) r).tag);
        Record md = meta(r);
        t.eq("statusCode", 200L, md.fields[0]);
        t.eq("statusText", "OK", Rt.str(md.fields[2]));
        t.eq("url", server.base() + "/echo", Rt.str(md.fields[3]));
        t.eq("request bytes", "GET /echo HTTP/1.1\r\nHost: 127.0.0.1:" + port + "\r\nAccept: */*\r\n"
                + "Accept-Encoding: deflate, gzip\r\nX-Client: abc\r\n\r\n", body(r));
        Map<String, String> h = dict(md.fields[1]);
        t.eq("headers lower-cased", "text/plain", h.get("content-type"));

        // BadStatus_, reason table, duplicate headers, every hop's headers
        r = one(get("/status/404"));
        t.eq("BadStatus_", 3, ((Custom) r).tag);
        t.eq("404 statusText from the table", "Not Found", Rt.str(meta(r).fields[2]));
        r = one(get("/status/418"));
        t.same("unknown code has an empty statusText", Empty.INSTANCE, meta(r).fields[2]);
        h = dict(meta(one(get("/dup"))).fields[1]);
        t.eq("last duplicate wins", "two", h.get("x-dup"));
        t.eq("mixed-case name lower-cased", "v", h.get("x-mixed"));
        r = one(get("/redirect"));
        t.eq("redirect followed", server.base() + "/echo", Rt.str(meta(r).fields[3]));
        t.eq("the redirect's headers are kept", "one", dict(meta(r).fields[1]).get("x-hop"));

        // bodies
        r = one(cmd("POST", "/echo", Empty.INSTANCE, Http.pair(s("text/plain"), s("abc")), EXPECT_STRING, Empty.INSTANCE, Empty.INSTANCE));
        t.ok("string body", body(r).endsWith("Content-Type: text/plain\r\nContent-Length: 3\r\n\r\nabc"));
        r = one(cmd("PUT", "/echo", Empty.INSTANCE, Http.emptyBody(), EXPECT_STRING, Empty.INSTANCE, Empty.INSTANCE));
        t.ok("empty PUT", body(r).endsWith("Content-Length: 0\r\nContent-Type: application/x-www-form-urlencoded\r\n\r\n"));
        r = one(cmd("GET", "/echo", Empty.INSTANCE, Http.pair(s("text/plain"), s("q")), EXPECT_STRING, Empty.INSTANCE, Empty.INSTANCE));
        t.ok("GET with a body goes out as POST", body(r).startsWith("POST /echo HTTP/1.1\r\n"));
        Object bytes = ElmBytes.wrap(new byte[] {'h', 'i', 0, 66});
        r = one(cmd("POST", "/echo", Empty.INSTANCE, Http.pair(s("application/x-eco"), bytes), EXPECT_STRING, Empty.INSTANCE, Empty.INSTANCE));
        t.ok("bytes body", body(r).endsWith("Content-Type: application/x-eco\r\nContent-Length: 4\r\n\r\nhi\u0000B"));
        Object form = Http.toFormData(list(Http.pair(s("title"), s("Tom")),
                Http.pair(s("photo"), Http.bytesToBlob(s("image/x-eco"), ElmBytes.wrap("PIX".getBytes(StandardCharsets.ISO_8859_1)))),
                Http.pair(s("raw"), Http.bytesToBlob(Empty.INSTANCE, Empty.INSTANCE))));
        r = one(cmd("POST", "/echo", Empty.INSTANCE, Http.pair(Empty.INSTANCE, form), EXPECT_STRING, Empty.INSTANCE, Empty.INSTANCE));
        String b = "--EcoBoundary7MA4YWxkTrZu0gW\r\nContent-Disposition: form-data; name=\"title\"\r\n\r\nTom\r\n"
                + "--EcoBoundary7MA4YWxkTrZu0gW\r\nContent-Disposition: form-data; name=\"photo\"; filename=\"blob\"\r\n"
                + "Content-Type: image/x-eco\r\n\r\nPIX\r\n"
                + "--EcoBoundary7MA4YWxkTrZu0gW\r\nContent-Disposition: form-data; name=\"raw\"; filename=\"blob\"\r\n"
                + "Content-Type: application/octet-stream\r\n\r\n\r\n"
                + "--EcoBoundary7MA4YWxkTrZu0gW--\r\n";
        t.ok("multipart body", body(r).endsWith("Content-Type: multipart/form-data; boundary=EcoBoundary7MA4YWxkTrZu0gW\r\n"
                + "Content-Length: " + b.length() + "\r\n\r\n" + b));
        r = one(cmd("GET", "/status/200", Empty.INSTANCE, Http.emptyBody(), EXPECT_BYTES, Empty.INSTANCE, Empty.INSTANCE));
        t.ok("arraybuffer expect gives Bytes", ((Custom) r).fields[1] instanceof ElmBytes);
        t.eq("UTF-8 body decoded", "café", body(one(cmdCanned("utf8", "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\ncafÃ©"))));

        // errors
        r = one(cmd("GE T", "/echo", Empty.INSTANCE, Http.emptyBody(), EXPECT_STRING, Empty.INSTANCE, Empty.INSTANCE));
        t.eq("invalid method is BadUrl_ url", "0 " + server.base() + "/echo", ((Custom) r).tag + " " + Rt.str(((Custom) r).fields[0]));
        r = one(cmd("", "/echo", Empty.INSTANCE, Http.emptyBody(), EXPECT_STRING, Empty.INSTANCE, Empty.INSTANCE));
        t.eq("empty method is BadUrl_", 0, ((Custom) r).tag);
        r = one(get("not a url"));
        t.eq("bad URL", "0 not a url", ((Custom) r).tag + " " + Rt.str(((Custom) r).fields[0]));
        t.eq("unsupported scheme", 0, Rt.getTag(one(get("foo://example.invalid/x"))));
        t.same("refused is NetworkError_", NullCons.of(2), one(get("http://127.0.0.1:9/")));
        t.same("truncated is NetworkError_", NullCons.of(2), one(cmdCanned("trunc", "HTTP/1.1 200 OK\r\nContent-Length: 9\r\n\r\nab")));
        long t0 = System.nanoTime();
        r = one(cmd("GET", "/slow?ms=3000", Empty.INSTANCE, Http.emptyBody(), EXPECT_STRING, just(200.9), Empty.INSTANCE));
        t.same("Timeout_", NullCons.of(1), r);
        t.ok("timeout prompt", (System.nanoTime() - t0) / 1_000_000 < 2000);

        // progress, its subscription and Sub.map
        Object track = Platform.leaf(s("Http"), new Custom(0, new Object[] {s("p"), fn1(p -> new Tuple2(s("tick"), p))}));
        worker(() -> cmd("GET", "/drip?bytes=2048&ms=200", Empty.INSTANCE, Http.emptyBody(), EXPECT_STRING, Empty.INSTANCE, just(s("p"))),
                null, () -> track);
        List<Object> ticks = new ArrayList<>();
        for (Object m : msgs) {
            if (m instanceof Tuple2 tp) {
                ticks.add(tp.b);
            }
        }
        t.ok("receiving ticks", !ticks.isEmpty());
        Custom lastTick = (Custom) ticks.get(ticks.size() - 1);
        Record lr = (Record) lastTick.fields[0];
        t.eq("last tick: Receiving 2048 of Just 2048", "1 2048 2048", lastTick.tag + " " + lr.fields[0] + " " + ((Custom) lr.fields[1]).fields[0]);
        t.ok("response after the ticks", msgs.get(msgs.size() - 1) instanceof Custom c && c.tag == 4);
        Object mapped = Platform.map(fn1(m -> new Tuple2(s("mapped"), m)), track);
        worker(() -> cmd("GET", "/drip?bytes=64&ms=50&chunked=1", Empty.INSTANCE, Http.emptyBody(), EXPECT_STRING, Empty.INSTANCE, just(s("p"))),
                null, () -> mapped);
        Tuple2 first = (Tuple2) msgs.get(0);
        t.eq("Sub.map applied", "mapped", Rt.str(first.a));
        Record chunkTick = (Record) ((Custom) ((Tuple2) first.b).b).fields[0];
        t.same("chunked: size Nothing", Empty.INSTANCE, chunkTick.fields[1]);
        Object sendTrack = Platform.leaf(s("Http"), new Custom(0, new Object[] {s("u"), fn1(p -> new Tuple2(s("tick"), p))}));
        worker(() -> cmd("POST", "/echo", Empty.INSTANCE, Http.pair(s("text/plain"), s("12345")), EXPECT_STRING, Empty.INSTANCE, just(s("u"))),
                null, () -> sendTrack);
        Custom up = (Custom) ((Tuple2) msgs.get(0)).b;
        Record ur = (Record) up.fields[0];
        t.eq("upload tick: Sending 5 of 5", "0 5 5", up.tag + " " + ur.fields[0] + " " + ur.fields[1]);

        // Cmd.map through cmdMap
        r = one(Platform.map(fn1(m -> new Tuple2(s("wrapped"), m)), get("/status/200")));
        t.eq("Cmd.map applied", "wrapped", Rt.str(((Tuple2) r).a));

        // cancel after the first tick: no response, no hold
        Object cancel = Platform.leaf(s("Http"), new Custom(0, new Object[] {s("c")}));
        Object trackC = Platform.leaf(s("Http"), new Custom(0, new Object[] {s("c"), fn1(p -> s("tick"))}));
        t0 = System.nanoTime();
        worker(() -> cmd("GET", "/drip?bytes=8192&ms=1500", Empty.INSTANCE, Http.emptyBody(), EXPECT_STRING, Empty.INSTANCE, just(s("c"))),
                (m, n) -> n == 1 ? cancel : null, () -> trackC);
        boolean responded = false;
        for (Object m : msgs) {
            responded |= m instanceof Custom;
        }
        t.ok("cancelled: no response", !responded);
        t.ok("cancelled: ends before the body would", (System.nanoTime() - t0) / 1_000_000 < 1400);
        // cancel in the same batch, listed after the request: handled first, so the request runs
        worker(() -> Platform.batch(list(cmd("GET", "/status/200", Empty.INSTANCE, Http.emptyBody(), EXPECT_STRING, Empty.INSTANCE, just(s("b"))),
                Platform.leaf(s("Http"), new Custom(0, new Object[] {s("b")})))), null, null);
        t.eq("cancel listed after its request runs first", 1, msgs.size());
        worker(() -> Platform.batch(list(Platform.leaf(s("Http"), new Custom(0, new Object[] {s("b")})),
                cmd("GET", "/status/200", Empty.INSTANCE, Http.emptyBody(), EXPECT_STRING, Empty.INSTANCE, just(s("b"))))), null, null);
        t.eq("cancel listed before its request withdraws it", 0, msgs.size());

        // kill: Http.task's Task in a process, killed while in flight
        reset();
        Object resultToTask = fn1(v -> Task.succeed(v));
        Task task = (Task) Http.toTask(Empty.INSTANCE, resultToTask,
                request("GET", server.base() + "/slow?ms=2000", Empty.INSTANCE, Http.emptyBody(), EXPECT_STRING, Empty.INSTANCE, Empty.INSTANCE));
        ElmProcess p = EventLoop.rawSpawn(task);
        EventLoop.drain();
        t.eq("in flight holds", 1, EventLoop.holds());
        EventLoop.kill(p);
        t0 = System.nanoTime();
        EventLoop.runEventLoop();
        t.eq("killed: no hold", 0, EventLoop.holds());
        t.ok("killed: never resumed", p.root().ctor == Task.BINDING);
        // a Task runs again each time it is stepped
        reset();
        Task again = (Task) Http.toTask(Empty.INSTANCE, resultToTask,
                request("GET", server.base() + "/status/201", Empty.INSTANCE, Http.emptyBody(), EXPECT_STRING, Empty.INSTANCE, Empty.INSTANCE));
        ElmProcess p1 = EventLoop.rawSpawn(again);
        ElmProcess p2 = EventLoop.rawSpawn(again);
        EventLoop.runEventLoop();
        t.ok("the same Task ran twice", p1.root().ctor == Task.SUCCEED && p2.root().ctor == Task.SUCCEED);
        t.eq("201 Created", "Created", Rt.str(meta(p2.root().value).fields[2]));
    }

    private static Object cmdCanned(String name, String response) {
        server.canned(name, response);
        return get("/canned/" + name);
    }

    // =============================================================================================
    // HttpTransfer (Http.Stream's transfer)
    // =============================================================================================

    private static HttpTransfer.Event transfer(String path, int bodyKind, String method, long timeoutMs) throws InterruptedException {
        HttpTransfer.Spec spec = new HttpTransfer.Spec();
        spec.method = method;
        spec.url = path.contains("://") || !path.startsWith("/") ? path : server.base() + path;
        spec.bodyKind = bodyKind;
        spec.timeoutMs = timeoutMs;
        HttpTransfer tr = new HttpTransfer(spec);
        HttpTransfer.start(tr, 7);
        for (int i = 0; i < 400; i++) {
            HttpTransfer.Event ev = HttpTransfer.tryPop();
            if (ev != null) {
                if (ev.transfer != null) {
                    HttpTransfer.abort(ev.transfer);
                }
                return ev;
            }
            Thread.sleep(10);
        }
        return null;
    }

    private static void transfers() throws InterruptedException {
        reset();
        HttpTransfer.Event ev = transfer("/status/404", 0, "GET", 0);
        t.eq("404 event", "3 404 Status", ev.kind + " " + ev.status + " " + ev.statusText);
        t.eq("headers in arrival order", "content-type,content-length,connection", names(ev.headers));
        server.canned("svt", "HTTP/1.1 302 Found\r\nContent-Type: text/plain\r\nContent-Length: 5\r\nLocation: \u000b\r\nX-Test: kept\r\n\r\nmoved");
        ev = transfer("/canned/svt", 0, "GET", 0);
        t.eq("fallback head", "3 302 Found", ev.kind + " " + ev.status + " " + ev.statusText);
        t.eq("fallback headers", "content-type,content-length,location,x-test", names(ev.headers));
        ev = transfer("/redirect", 0, "GET", 0);
        t.eq("redirect followed", "4 " + server.base() + "/echo", ev.kind + " " + ev.url);
        t.ok("only the final response's headers", !names(ev.headers).contains("x-hop"));
        t.eq("bad URL", "0 http://exa mple.com/", transfer("http://exa mple.com/", 0, "GET", 0).kind + " " + "http://exa mple.com/");
        t.eq("file scheme is BadUrl", 0, transfer("file:///etc/passwd", 0, "GET", 0).kind);
        t.eq("refused is NetworkError", 2, transfer("http://127.0.0.1:9/", 0, "GET", 0).kind);
        long t0 = System.nanoTime();
        t.eq("header deadline is Timeout", 1, transfer("/slow?ms=3000", 0, "GET", 200).kind);
        t.ok("header deadline prompt", (System.nanoTime() - t0) / 1_000_000 < 1500);
    }

    private static String names(List<String[]> hs) {
        StringBuilder sb = new StringBuilder();
        for (String[] h : hs) {
            if (!sb.isEmpty()) {
                sb.append(',');
            }
            sb.append(h[0]);
        }
        return sb.toString();
    }
}
