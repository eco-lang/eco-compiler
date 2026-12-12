package kernel.support;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CopyOnWriteArrayList;

/**
 * A raw HTTP/1.1 test server for HttpTest (no {@code com.sun.net.httpserver}, which rewrites headers):
 * one request per connection, {@code Connection: close}, and every request recorded byte for byte, so
 * the self-test can compare what the client puts on the wire with what libcurl 7.88 sends. Routes
 * follow test/TestHttpServer.hpp where they overlap:
 *
 * <ul>
 *   <li>{@code /echo}: 200 text/plain, the raw request (head and body) as the body;
 *   <li>{@code /status/<n>}: n "Status", body "status n";
 *   <li>{@code /slow?ms=<n>}: waits, then 200 "slow";
 *   <li>{@code /drip?bytes=<n>&ms=<m>[&chunked=1]}: 200, the body in 8 pieces over m ms;
 *   <li>{@code /redirect}: 302 Found, Location: /echo, X-Hop: one;
 *   <li>{@code /dup}: 200 with X-Dup: one and X-Dup: two, and mixed-case names;
 *   <li>{@code /canned/<name>}: a response registered with {@link #canned}, sent as given.
 * </ul>
 */
public final class HttpTestServer implements AutoCloseable {
    private final ServerSocket server;
    private final Thread acceptor;
    private final Map<String, byte[]> canned = new ConcurrentHashMap<>();
    /** Every request received, as a byte string (one char per byte), in arrival order. */
    public final List<String> requests = new CopyOnWriteArrayList<>();

    public HttpTestServer() throws IOException {
        server = new ServerSocket(0, 64, InetAddress.getLoopbackAddress());
        acceptor = Thread.ofPlatform().daemon().name("http-test-server").start(this::acceptLoop);
    }

    /** The base URL, {@code http://127.0.0.1:<port>}. */
    public String base() {
        return "http://127.0.0.1:" + server.getLocalPort();
    }

    public int port() {
        return server.getLocalPort();
    }

    /** Registers the raw response of {@code /canned/<name>} (a byte string). */
    public void canned(String name, String response) {
        canned.put(name, response.getBytes(StandardCharsets.ISO_8859_1));
    }

    private void acceptLoop() {
        while (!server.isClosed()) {
            try {
                Socket s = server.accept();
                Thread.ofVirtual().start(() -> serve(s));
            } catch (IOException e) {
                return;
            }
        }
    }

    private void serve(Socket s) {
        try (s) {
            InputStream in = s.getInputStream();
            OutputStream out = s.getOutputStream();
            ByteArrayOutputStream buf = new ByteArrayOutputStream();
            int headEnd = -1;
            byte[] b = new byte[8192];
            while (headEnd < 0) {
                int n = in.read(b);
                if (n < 0) {
                    return;
                }
                buf.write(b, 0, n);
                headEnd = buf.toString(StandardCharsets.ISO_8859_1).indexOf("\r\n\r\n");
            }
            String all = buf.toString(StandardCharsets.ISO_8859_1);
            String head = all.substring(0, headEnd + 4);
            String lower = head.toLowerCase(java.util.Locale.ROOT);
            if (lower.contains("\r\nexpect: 100-continue")) {
                out.write("HTTP/1.1 100 Continue\r\n\r\n".getBytes(StandardCharsets.ISO_8859_1));
                out.flush();
            }
            StringBuilder body = new StringBuilder(all.substring(headEnd + 4));
            if (lower.contains("\r\ntransfer-encoding: chunked")) {
                while (!body.toString().endsWith("0\r\n\r\n")) {
                    int n = in.read(b);
                    if (n < 0) {
                        break;
                    }
                    body.append(new String(b, 0, n, StandardCharsets.ISO_8859_1));
                }
            } else {
                int cl = 0;
                int at = lower.indexOf("\r\ncontent-length:");
                if (at >= 0) {
                    int e = lower.indexOf("\r\n", at + 2);
                    cl = Integer.parseInt(lower.substring(at + 17, e).trim());
                }
                while (body.length() < cl) {
                    int n = in.read(b);
                    if (n < 0) {
                        break;
                    }
                    body.append(new String(b, 0, n, StandardCharsets.ISO_8859_1));
                }
            }
            String raw = head + body;
            requests.add(raw);
            String target = head.substring(head.indexOf(' ') + 1, head.indexOf(' ', head.indexOf(' ') + 1));
            String path = target.contains("?") ? target.substring(0, target.indexOf('?')) : target;
            String query = target.contains("?") ? target.substring(target.indexOf('?') + 1) : "";
            respond(out, path, query, raw);
        } catch (IOException | InterruptedException e) {
            // the client went away
        }
    }

    private static long q(String query, String key, long def) {
        for (String kv : query.split("&")) {
            if (kv.startsWith(key + "=")) {
                return Long.parseLong(kv.substring(key.length() + 1));
            }
        }
        return def;
    }

    private static void send(OutputStream out, String s) throws IOException {
        out.write(s.getBytes(StandardCharsets.ISO_8859_1));
        out.flush();
    }

    private static String response(int code, String reason, String type, String body, String extra) {
        return "HTTP/1.1 " + code + " " + reason + "\r\nContent-Type: " + type + "\r\nContent-Length: "
                + body.length() + "\r\nConnection: close\r\n" + extra + "\r\n" + body;
    }

    private void respond(OutputStream out, String path, String query, String raw) throws IOException, InterruptedException {
        if (path.equals("/echo")) {
            send(out, response(200, "OK", "text/plain", raw, ""));
        } else if (path.startsWith("/status/")) {
            int code = Integer.parseInt(path.substring(8));
            send(out, response(code, "Status", "text/plain", "status " + code, ""));
        } else if (path.equals("/slow")) {
            Thread.sleep(q(query, "ms", 3000));
            send(out, response(200, "OK", "text/plain", "slow", ""));
        } else if (path.equals("/drip")) {
            int bytes = (int) q(query, "bytes", 1024);
            long ms = q(query, "ms", 400);
            boolean chunked = q(query, "chunked", 0) == 1;
            send(out, "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                    + (chunked ? "Transfer-Encoding: chunked\r\n" : "Content-Length: " + bytes + "\r\n")
                    + "Connection: close\r\n\r\n");
            int per = Math.max(1, (bytes + 7) / 8);
            int written = 0;
            while (written < bytes) {
                int n = Math.min(per, bytes - written);
                String data = "x".repeat(n);
                send(out, chunked ? Integer.toHexString(n) + "\r\n" + data + "\r\n" : data);
                written += n;
                if (written < bytes) {
                    Thread.sleep(ms / 8);
                }
            }
            if (chunked) {
                send(out, "0\r\n\r\n");
            }
        } else if (path.equals("/redirect")) {
            send(out, response(302, "Found", "text/plain", "", "Location: /echo\r\nX-Hop: one\r\n"));
        } else if (path.equals("/dup")) {
            send(out, response(200, "OK", "text/plain", "dup", "X-Dup: one\r\nX-Dup: two\r\nX-MiXeD: v\r\n"));
        } else if (path.startsWith("/canned/")) {
            byte[] r = canned.get(path.substring(8));
            if (r != null) {
                out.write(r);
                out.flush();
            }
        } else {
            send(out, response(404, "Not Found", "text/plain", "not found", ""));
        }
    }

    @Override
    public void close() throws IOException {
        server.close();
        acceptor.interrupt();
    }
}
