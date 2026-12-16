package eco.kernel.system.io.http;

import eco.kernel.system.io.net.Conn;
import eco.kernel.system.io.net.SocketEvent;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicLong;

/**
 * The plain-data records the HTTP server passes between the reactor and the eco thread (native
 * HttpServer/Http1.hpp {@code ServerConfig}, {@code ServerReactorState}; HttpServerService.hpp {@code ResponseData};
 * HttpTables.hpp {@code RequestData}, {@code HttpEvent}). None holds an Elm value.
 */
public final class HttpModel {
    private HttpModel() {}

    /** One header line: name and value, as received or as sent. */
    public record Header(String name, String value) {}

    /** A server's settings, filled before it listens and then only read (Http1.hpp:118-133). */
    public static final class ServerConfig {
        public long serverId;
        public long gen;
        public boolean tls;
        public boolean http1 = true;
        public boolean http2;
        public String fallbackAuthority = "localhost:0";
        public long maxBodySize = 16L * 1024 * 1024;
        public long maxHeaderSize = 64L * 1024;
        public long keepAliveMs = 5000;
        public long headersMs = 60000;
        public long requestMs = 300000;
        public long maxConcurrentStreams = -1;

        public ServerConfig copy() {
            ServerConfig c = new ServerConfig();
            c.serverId = serverId;
            c.gen = gen;
            c.tls = tls;
            c.http1 = http1;
            c.http2 = http2;
            c.fallbackAuthority = fallbackAuthority;
            c.maxBodySize = maxBodySize;
            c.maxHeaderSize = maxHeaderSize;
            c.keepAliveMs = keepAliveMs;
            c.headersMs = headersMs;
            c.requestMs = requestMs;
            c.maxConcurrentStreams = maxConcurrentStreams;
            return c;
        }
    }

    /** The reactor-side state of one server (Http1.hpp:140-148). Reactor thread only. */
    public static final class ServerReactorState {
        public final ServerConfig cfg;
        public boolean closing;
        public long closeDeadline;
        /** The live connections, in registration order. */
        public final Map<Conn, Boolean> conns = new LinkedHashMap<>();

        public ServerReactorState(ServerConfig cfg) {
            this.cfg = cfg;
        }
    }

    /** One complete request (HttpTables.hpp:79-91). */
    public static final class RequestData {
        public String method = "GET";
        public String target = "";
        public String url = "";
        public List<Header> headers = new ArrayList<>();
        public byte[] body = new byte[0];
        /** Bits 0-1 the version (0 HTTP/1.0, 1 HTTP/1.1, 2 HTTP/2), bit 2 TLS. */
        public long flags = 1;
        /** The lower-cased upgrade token, or empty. */
        public String upgrade = "";
        public boolean isHead;
        public SocketEvent.Endpoint remote = new SocketEvent.Endpoint(0, "", 0);
    }

    /** A response to write (HttpServerService.hpp:61-65). */
    public static final class ResponseData {
        public long status = 200;
        public List<Header> headers = new ArrayList<>();
        public byte[] body = new byte[0];
    }

    /** A report from the reactor to the eco thread (HttpTables.hpp:96-108). */
    public static final class HttpEvent {
        public enum Kind { REQUEST, RESPOND_DONE, CONN_GONE, SERVER_CLOSED }

        public Kind kind = Kind.RESPOND_DONE;
        public long gen;
        public long serverId;
        public long key;
        public long token;
        public Conn conn;
        public RequestData req;
    }

    private static final AtomicLong NEXT_KEY = new AtomicLong(1);

    /** {@code nextResponseKey} (Http1.cpp:226): a key not returned before, from 1. Any thread. */
    public static long nextResponseKey() {
        return NEXT_KEY.getAndIncrement();
    }
}
