package eco.kernel.system.io.httpclient;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.net.UnknownHostException;
import java.nio.charset.StandardCharsets;
import java.security.cert.CertificateException;
import java.util.Base64;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.function.Supplier;
import javax.net.ssl.SNIHostName;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLException;
import javax.net.ssl.SSLHandshakeException;
import javax.net.ssl.SSLParameters;
import javax.net.ssl.SSLSocket;

/**
 * A hand-written HTTP/1.1 client that behaves as a libcurl 7.88 easy handle with the options the
 * native HTTP clients set (runtime/src/platform/HttpService.cpp and
 * system-kernel/src/eco-system/HttpStream/HttpTransfer.cpp), so that their ports keep libcurl's
 * observable behaviour: the request line and header block libcurl writes ({@code Curl_http},
 * {@code Curl_add_custom_headers}, {@code Curl_http_bodysend}: Host, Accept, Accept-Encoding, the custom
 * headers with "Name:" removing and "Name;" emptying a header, Content-Length and the
 * x-www-form-urlencoded default for a POST body, Expect: 100-continue above 1 MiB, chunked upload),
 * the header callback seeing every raw header line of every response (status lines, interim
 * responses, redirects, trailers; never a proxy's CONNECT answer), {@code CURLOPT_FOLLOWLOCATION}
 * (a 3xx with a non-blank {@code Location:}, POST switched to GET on 301/302/303 while a custom
 * method string stays, relative targets resolved and URL-encoded, Authorization and Cookie dropped
 * on another host), the body framing and its failures (Content-Length, chunked, until close; a short
 * body is {@code CURLE_PARTIAL_FILE}), the content decoding of {@code CURLOPT_ACCEPT_ENCODING}, the
 * progress callback's counts, timeouts, environment proxies ({@link ProxyEnv}) with CONNECT tunnels,
 * and certificate verification against the {@code CAINFO} file ({@link CaTrust}).
 *
 * <p>Not reproduced (documented divergences): HTTP/2 (libcurl offers h2 over TLS through ALPN; this
 * client offers only http/1.1, so an h2-capable server answers in HTTP/1.1 with its reason phrase),
 * connection reuse across redirects (each hop opens a new connection), schemes other than http and
 * https (they fail as {@link CurlCode#UNSUPPORTED_PROTOCOL}), brotli and zstd decoding, SOCKS and HTTPS
 * proxies, and a response arriving while a request body is still being sent (the body is sent first).
 *
 * <p>Used by one thread at a time ({@link #perform}); {@link #wakeup} may be called from any thread.
 */
public final class CurlEasy {
    // --- options (CURLOPT_*) ------------------------------------------------------------------------

    /** CURLOPT_URL. */
    public String url = "";
    /** CURLOPT_CUSTOMREQUEST, or null. */
    public String customRequest;
    /** CURLOPT_POSTFIELDS with its size (COPYPOSTFIELDS), or null: the request is then a POST. */
    public byte[] postFields;
    /** CURLOPT_POST with a read callback: a POST whose body comes from {@link #readFn}, size unknown. */
    public boolean postStream;
    /** CURLOPT_NOBODY: a HEAD request. */
    public boolean noBody;
    /** CURLOPT_HTTPHEADER: the custom header lines, in order. */
    public List<String> httpHeaders = List.of();
    /** CURLOPT_FOLLOWLOCATION. */
    public boolean followLocation;
    /** CURLOPT_MAXREDIRS (-1: unlimited, libcurl 7.88's default). */
    public long maxRedirs = -1;
    /** CURLOPT_PROTOCOLS_STR, or null for libcurl's default (every protocol it has). */
    public Set<String> protocols;
    /** CURLOPT_REDIR_PROTOCOLS_STR, or null for 7.88's default (http, https, ftp, ftps). */
    public Set<String> redirProtocols;
    /** CURLOPT_ACCEPT_ENCODING: null for none, "" for every coding this client decodes. */
    public String acceptEncoding;
    /** CURLOPT_TIMEOUT_MS (0: none): the whole transfer. */
    public long timeoutMs;
    /** CURLOPT_CONNECTTIMEOUT_MS (0: libcurl's default of 300 s). */
    public long connectTimeoutMs;
    /** CURLOPT_CAINFO, or null for libcurl's default bundle. */
    public String caInfo;
    /** CURLOPT_SSL_VERIFYPEER / CURLOPT_SSL_VERIFYHOST (2). */
    public boolean verifyPeer = true;
    public boolean verifyHost = true;
    /** CURLOPT_BUFFERSIZE: the largest piece handed to the write callback (libcurl's default 16 KiB). */
    public int bufferSize = 16 * 1024;

    /** CURLOPT_HEADERFUNCTION: one raw header line (with its line ending); false fails the transfer. */
    public interface HeaderFn {
        boolean header(byte[] line);
    }

    /** CURLOPT_WRITEFUNCTION: body bytes; false fails the transfer (CURLE_WRITE_ERROR). */
    public interface WriteFn {
        boolean write(byte[] data);
    }

    /** CURLOPT_READFUNCTION: fills {@code buf}; returns the count, 0 at the end, or {@link #READ_ABORT}. */
    public interface ReadFn {
        int read(byte[] buf, int max);
    }

    /** CURL_READFUNC_ABORT. */
    public static final int READ_ABORT = -1;

    /** CURLOPT_XFERINFOFUNCTION: true aborts the transfer (CURLE_ABORTED_BY_CALLBACK). */
    public interface ProgressFn {
        boolean progress(long dltotal, long dlnow, long ultotal, long ulnow);
    }

    public HeaderFn headerFn;
    public WriteFn writeFn;
    public ReadFn readFn;
    public ProgressFn progressFn;
    /**
     * Polled whenever the transfer waits (at least every {@link #POLL_MS} ms) and after a
     * {@link #wakeup}: a non-null code stops the transfer with it (the native multi loop's checks for an
     * abort and for its header deadline, HttpTransfer.cpp:680-698).
     */
    public Supplier<CurlCode> stopCheck;

    /** How often a waiting transfer polls its stop checks, deadlines and progress, in ms. */
    static final int POLL_MS = 50;
    /** EXPECT_100_THRESHOLD (lib/http.c, 7.88). */
    static final long EXPECT_100_THRESHOLD = 1024 * 1024;
    /** MAX_INITIAL_POST_SIZE: a body up to this size goes out with the request head. */
    static final int MAX_INITIAL_POST_SIZE = 64 * 1024;
    /** libcurl's upload buffer size (UPLOADBUFFER_DEFAULT). */
    static final int UPLOAD_BUFFER = 64 * 1024;
    /** CURL_MAX_HTTP_HEADER. */
    static final int MAX_HEADER = 100 * 1024;

    // --- info (CURLINFO_*) --------------------------------------------------------------------------

    /** CURLINFO_RESPONSE_CODE: the last response's status, 0 before one. */
    public volatile long responseCode;
    /** CURLINFO_EFFECTIVE_URL: the last URL used, as libcurl normalised it. */
    public volatile String effectiveUrl;
    /** CURLOPT_ERRORBUFFER: the failure's message, "" on success. */
    public String errorBuffer = "";

    // --- state --------------------------------------------------------------------------------------

    private volatile Socket socket;
    private volatile boolean woken;
    private long startNanos;
    private long deadlineNanos;
    private long dlTotal;
    private long dlNow;
    private long ulTotal;
    private long ulNow;

    /** A failed transfer: its code and the error buffer's text. */
    private static final class Fail extends Exception {
        private static final long serialVersionUID = 1L;
        final CurlCode code;

        Fail(CurlCode code, String message) {
            super(message, null, false, false);
            this.code = code;
        }
    }

    /**
     * Interrupts a transfer that waits on its connection, as {@code curl_multi_wakeup} wakes the native
     * loop: the connection is closed and the stop check decides how the transfer ends. Any thread.
     */
    public void wakeup() {
        woken = true;
        Socket s = socket;
        if (s != null) {
            try {
                s.close();
            } catch (IOException e) {
                // closing is all that is wanted
            }
        }
    }

    /** {@code curl_easy_perform}: runs the transfer to its end on the calling thread. */
    public CurlCode perform() {
        startNanos = java.lang.System.nanoTime();
        deadlineNanos = timeoutMs > 0 ? startNanos + timeoutMs * 1_000_000L : Long.MAX_VALUE;
        effectiveUrl = url;
        try {
            run();
            progress();
            errorBuffer = "";
            return CurlCode.OK;
        } catch (Fail f) {
            errorBuffer = f.getMessage();
            return f.code;
        } finally {
            closeSocket();
        }
    }

    // --- the transfer -------------------------------------------------------------------------------

    /** The request kind ({@code HTTPREQ_GET} or {@code HTTPREQ_POST}). */
    private boolean httpreqPost;
    private boolean thisIsAFollow;
    private String firstHost;
    private int firstPort;
    private String firstScheme;

    private void run() throws Fail {
        CurlUrl u;
        try {
            u = CurlUrl.parse(url);
        } catch (CurlUrl.Rejected r) {
            throw new Fail(r.code, r.getMessage());
        }
        effectiveUrl = u.toString();
        checkProtocol(u, protocols);
        httpreqPost = postFields != null || postStream;
        firstHost = u.host;
        firstPort = u.port();
        firstScheme = u.scheme;
        long followed = 0;
        while (true) {
            dlTotal = 0;
            dlNow = 0;
            ulTotal = 0;
            ulNow = 0;
            Hop hop = new Hop(u);
            String newUrl = hop.run();
            if (newUrl == null) {
                return;
            }
            if (maxRedirs != -1 && followed >= maxRedirs) {
                throw new Fail(CurlCode.TOO_MANY_REDIRECTS, "Maximum (" + maxRedirs + ") redirects followed");
            }
            followed++;
            CurlUrl next;
            try {
                next = u.resolve(newUrl);
            } catch (CurlUrl.Rejected r) {
                throw new Fail(r.code, r.getMessage());
            }
            long code = responseCode;
            // Curl_follow (lib/transfer.c): POST becomes GET on 301/302, anything but GET on 303.
            if ((code == 301 || code == 302) && httpreqPost) {
                httpreqPost = false;
            } else if (code == 303 && httpreqPost) {
                httpreqPost = false;
            }
            if (httpreqPost && postStream) {
                throw new Fail(CurlCode.SEND_FAIL_REWIND, "necessary data rewind wasn't possible");
            }
            checkProtocol(next, redirProtocols == null ? Set.of("http", "https", "ftp", "ftps") : redirProtocols);
            u = next;
            effectiveUrl = u.toString();
            thisIsAFollow = true;
            closeSocket();
        }
    }

    private void checkProtocol(CurlUrl u, Set<String> allowed) throws Fail {
        boolean known = u.scheme.equals("http") || u.scheme.equals("https");
        if (!known || (allowed != null && !allowed.contains(u.scheme))) {
            throw new Fail(CurlCode.UNSUPPORTED_PROTOCOL,
                    "Protocol \"" + u.scheme + "\" not supported or disabled in libcurl");
        }
    }

    /** {@code Curl_auth_allowed_to_host}. */
    private boolean authAllowed(CurlUrl u) {
        return !thisIsAFollow || (u.host.equalsIgnoreCase(firstHost) && u.port() == firstPort
                && u.scheme.equals(firstScheme));
    }

    /** One request and its response. */
    private final class Hop {
        private final CurlUrl u;
        private InputStream in;
        private OutputStream out;
        private final byte[] buf;
        private int pos;
        private int lim;
        private boolean eof;
        private boolean anyResponseByte;

        Hop(CurlUrl u) {
            this.u = u;
            this.buf = new byte[Math.max(bufferSize, 1024)];
        }

        /** Runs the hop; returns the URL to follow, or null when the transfer is complete. */
        String run() throws Fail {
            ProxyEnv.Proxy proxy;
            try {
                proxy = ProxyEnv.forUrl(u);
            } catch (CurlUrl.Rejected r) {
                throw new Fail(r.code, r.getMessage());
            }
            boolean viaHttpProxy = proxy != null && !u.scheme.equals("https");
            connect(proxy);
            progress();

            // --- the request ---
            String method;
            if (customRequest != null) {
                method = customRequest;
            } else if (noBody) {
                method = "HEAD";
            } else {
                method = httpreqPost ? "POST" : "GET";
            }
            boolean sendsBody = httpreqPost && !noBody;
            boolean chunked = false;
            String customTe = checkHeaders("Transfer-Encoding");
            if (customTe != null) {
                chunked = compareHeader(customTe, "Transfer-Encoding:", "chunked");
            } else if (sendsBody && postFields == null) {
                chunked = true;
            }
            StringBuilder h = new StringBuilder();
            h.append(method).append(' ').append(viaHttpProxy ? u.proxyTarget() : u.requestTarget()).append(" HTTP/1.1\r\n");
            String customHost = checkHeaders("Host");
            if (customHost != null && (!thisIsAFollow || u.host.equalsIgnoreCase(firstHost))) {
                if (!customHost.equals("Host:")) {
                    h.append("Host:").append(customHost.substring(5)).append("\r\n");
                }
            } else {
                h.append("Host: ").append(u.hostHeader()).append("\r\n");
            }
            if (viaHttpProxy && proxy.user() != null && checkHeaders("Proxy-Authorization") == null) {
                h.append("Proxy-Authorization: Basic ").append(basic(proxy.user(), proxy.password())).append("\r\n");
            }
            if (u.user != null && authAllowed(u) && checkHeaders("Authorization") == null) {
                h.append("Authorization: Basic ").append(basic(decode(u.user), u.password == null ? "" : decode(u.password))).append("\r\n");
            }
            if (checkHeaders("Accept") == null) {
                h.append("Accept: */*\r\n");
            }
            if (acceptEncoding != null && checkHeaders("Accept-Encoding") == null) {
                h.append("Accept-Encoding: ").append(acceptEncoding.isEmpty() ? "deflate, gzip" : acceptEncoding).append("\r\n");
            }
            if (viaHttpProxy && checkHeaders("Proxy-Connection") == null) {
                h.append("Proxy-Connection: Keep-Alive\r\n");
            }
            if (chunked && customTe == null) {
                h.append("Transfer-Encoding: chunked\r\n");
            }
            addCustomHeaders(h, u);
            boolean expect100 = false;
            long postSize = postFields != null ? postFields.length : -1;
            if (httpreqPost && !noBody) {
                if (postSize != -1 && !chunked && checkHeaders("Content-Length") == null) {
                    h.append("Content-Length: ").append(postSize).append("\r\n");
                }
                if (checkHeaders("Content-Type") == null) {
                    h.append("Content-Type: application/x-www-form-urlencoded\r\n");
                }
                String customExpect = checkHeaders("Expect");
                if (customExpect != null) {
                    expect100 = compareHeader(customExpect, "Expect:", "100-continue");
                } else if (postSize > EXPECT_100_THRESHOLD || postSize < 0) {
                    h.append("Expect: 100-continue\r\n");
                    expect100 = true;
                }
            }
            h.append("\r\n");
            byte[] head = h.toString().getBytes(StandardCharsets.ISO_8859_1);
            ulTotal = sendsBody ? Math.max(postSize, 0) : 0;
            boolean bodySent = !sendsBody;
            if (sendsBody && postFields != null && !expect100 && postFields.length < MAX_INITIAL_POST_SIZE && !chunked) {
                byte[] all = new byte[head.length + postFields.length];
                java.lang.System.arraycopy(head, 0, all, 0, head.length);
                java.lang.System.arraycopy(postFields, 0, all, head.length, postFields.length);
                send(all, 0, all.length);
                ulNow = postFields.length;
                bodySent = true;
            } else {
                send(head, 0, head.length);
            }
            progress();

            // --- Expect: 100-continue: wait up to a second for the server's go-ahead ---
            boolean skipBody = false;
            if (!bodySent && expect100) {
                if (waitForData(java.lang.System.nanoTime() + 1000L * 1_000_000L)) {
                    Response interim = readHead();
                    if (interim.code >= 200) {
                        skipBody = true;
                        return finishResponse(interim);
                    }
                }
            }
            if (!bodySent && !skipBody) {
                sendBody(chunked);
            }
            Response r;
            do {
                r = readHead();
            } while (r.code < 200 && r.code >= 100);
            return finishResponse(r);
        }

        private String finishResponse(Response r) throws Fail {
            Response resp = r;
            while (resp.code >= 100 && resp.code < 200) {
                resp = readHead();
            }
            responseCode = resp.code;
            if (resp.newUrl != null) {
                return resp.newUrl;
            }
            readBody(resp);
            return null;
        }

        // --- connecting ---

        private void connect(ProxyEnv.Proxy proxy) throws Fail {
            long connectDeadline = java.lang.System.nanoTime()
                    + (connectTimeoutMs > 0 ? connectTimeoutMs : 300_000L) * 1_000_000L;
            long until = Math.min(connectDeadline, deadlineNanos);
            String host;
            int port;
            if (proxy != null) {
                if (!proxy.scheme().equals("http")) {
                    throw new Fail(CurlCode.COULDNT_CONNECT, "Unsupported proxy scheme for '" + proxy.scheme() + "'");
                }
                host = proxy.connectHost();
                port = proxy.port();
            } else {
                host = u.connectHost();
                port = u.port();
            }
            InetAddress[] addrs;
            try {
                addrs = InetAddress.getAllByName(host);
            } catch (UnknownHostException e) {
                if (proxy != null) {
                    throw new Fail(CurlCode.COULDNT_RESOLVE_PROXY, "Could not resolve proxy: " + host);
                }
                throw new Fail(CurlCode.COULDNT_RESOLVE_HOST, "Could not resolve host: " + host);
            }
            Socket s = null;
            for (InetAddress a : addrs) {
                checkStop();
                long left = (until - java.lang.System.nanoTime()) / 1_000_000L;
                if (left <= 0) {
                    break;
                }
                Socket attempt = new Socket();
                socket = attempt;
                if (woken) {
                    closeSocket();
                    checkStop();
                }
                try {
                    attempt.connect(new InetSocketAddress(a, port), (int) Math.min(left, Integer.MAX_VALUE));
                    s = attempt;
                    break;
                } catch (IOException e) {
                    try {
                        attempt.close();
                    } catch (IOException ignored) {
                        // nothing more to do
                    }
                    checkStop();
                }
            }
            if (s == null) {
                long took = (java.lang.System.nanoTime() - startNanos) / 1_000_000L;
                if (java.lang.System.nanoTime() >= until) {
                    if (java.lang.System.nanoTime() >= deadlineNanos) {
                        throw timedOut();
                    }
                    throw new Fail(CurlCode.OPERATION_TIMEDOUT, "Connection timed out after " + took + " milliseconds");
                }
                throw new Fail(CurlCode.COULDNT_CONNECT, "Failed to connect to " + host + " port " + port + " after "
                        + took + " ms: " + CurlCode.COULDNT_CONNECT.text);
            }
            try {
                s.setTcpNoDelay(true);
                in = s.getInputStream();
                out = s.getOutputStream();
            } catch (IOException e) {
                throw new Fail(CurlCode.COULDNT_CONNECT, "Failed to connect to " + host + " port " + port);
            }
            if (proxy != null && u.scheme.equals("https")) {
                tunnel(proxy);
            }
            if (u.scheme.equals("https")) {
                startTls(until);
            }
        }

        /** The CONNECT exchange with an HTTP proxy (lib/http_proxy.c); its answer never reaches the header callback. */
        private void tunnel(ProxyEnv.Proxy proxy) throws Fail {
            String hostPort = u.host + ":" + u.port();
            StringBuilder req = new StringBuilder("CONNECT ").append(hostPort).append(" HTTP/1.1\r\n")
                    .append("Host: ").append(hostPort).append("\r\n");
            if (proxy.user() != null) {
                req.append("Proxy-Authorization: Basic ").append(basic(proxy.user(), proxy.password())).append("\r\n");
            }
            req.append("Proxy-Connection: Keep-Alive\r\n\r\n");
            byte[] b = req.toString().getBytes(StandardCharsets.ISO_8859_1);
            send(b, 0, b.length);
            long code = -1;
            long contentLength = 0;
            while (true) {
                byte[] line = readLine();
                if (line == null) {
                    throw new Fail(CurlCode.RECV_ERROR, "Proxy CONNECT aborted");
                }
                String text = new String(line, StandardCharsets.ISO_8859_1).strip();
                if (code < 0) {
                    code = parseStatus(text);
                    if (code < 0) {
                        throw new Fail(CurlCode.RECV_ERROR, "Proxy CONNECT aborted");
                    }
                    continue;
                }
                if (text.isEmpty()) {
                    break;
                }
                if (text.regionMatches(true, 0, "Content-Length:", 0, 15)) {
                    try {
                        contentLength = Long.parseLong(text.substring(15).trim());
                    } catch (NumberFormatException e) {
                        contentLength = 0;
                    }
                }
            }
            if (code / 100 != 2) {
                throw new Fail(CurlCode.RECV_ERROR, "Received HTTP code " + code + " from proxy after CONNECT");
            }
            for (long i = 0; i < contentLength; i++) {
                if (!fillIfEmpty()) {
                    break;
                }
                pos++;
            }
            anyResponseByte = false;
        }

        private void startTls(long until) throws Fail {
            SSLContext ctx;
            try {
                ctx = CaTrust.context(caInfo, verifyPeer);
            } catch (CaTrust.BadFile e) {
                throw new Fail(CurlCode.SSL_CACERT_BADFILE, e.getMessage());
            }
            Socket plain = socket;
            try {
                if (pos < lim) {
                    throw new Fail(CurlCode.SSL_CONNECT_ERROR, "SSL: unexpected data before the handshake");
                }
                SSLSocket ssl = (SSLSocket) ctx.getSocketFactory().createSocket(plain, u.connectHost(), u.port(), true);
                SSLParameters p = ssl.getSSLParameters();
                if (!u.hostIsIpLiteral()) {
                    try {
                        p.setServerNames(List.of(new SNIHostName(u.connectHost())));
                    } catch (IllegalArgumentException e) {
                        // a name SNI cannot carry is sent without it
                    }
                }
                if (verifyPeer && verifyHost) {
                    p.setEndpointIdentificationAlgorithm("HTTPS");
                }
                p.setApplicationProtocols(new String[] {"http/1.1"});
                ssl.setSSLParameters(p);
                socket = ssl;
                if (woken) {
                    closeSocket();
                    checkStop();
                }
                long left = Math.max(1, (until - java.lang.System.nanoTime()) / 1_000_000L);
                ssl.setSoTimeout((int) Math.min(left, Integer.MAX_VALUE));
                ssl.startHandshake();
                in = ssl.getInputStream();
                out = ssl.getOutputStream();
            } catch (SSLHandshakeException e) {
                checkStop();
                Throwable c = e;
                boolean cert = false;
                while (c != null) {
                    if (c instanceof CertificateException || c instanceof java.security.cert.CertPathValidatorException) {
                        cert = true;
                    }
                    c = c.getCause();
                }
                if (cert) {
                    String m = String.valueOf(e.getMessage());
                    if (m.contains("No subject alternative") || m.contains("No name matching")) {
                        throw new Fail(CurlCode.PEER_FAILED_VERIFICATION,
                                "SSL: no alternative certificate subject name matches target host name '" + u.connectHost() + "'");
                    }
                    throw new Fail(CurlCode.PEER_FAILED_VERIFICATION, "SSL certificate problem: unable to get local issuer certificate");
                }
                throw new Fail(CurlCode.SSL_CONNECT_ERROR, "OpenSSL SSL_connect: " + e.getMessage());
            } catch (SocketTimeoutException e) {
                if (java.lang.System.nanoTime() >= deadlineNanos) {
                    throw timedOut();
                }
                throw new Fail(CurlCode.OPERATION_TIMEDOUT, "SSL connection timeout");
            } catch (IOException e) {
                checkStop();
                throw new Fail(CurlCode.SSL_CONNECT_ERROR, "OpenSSL SSL_connect: " + e.getMessage());
            }
        }

        // --- the request ---

        /** {@code Curl_add_custom_headers} (lib/http.c, 7.88). */
        private void addCustomHeaders(StringBuilder h, CurlUrl url) {
            for (String line : httpHeaders) {
                int colon = line.indexOf(':');
                String compare = line;
                boolean special = false;
                int ptr;
                if (colon < 0) {
                    int semi = line.indexOf(';');
                    if (semi < 0) {
                        continue;
                    }
                    int p = semi + 1;
                    while (p < line.length() && isSpace(line.charAt(p))) {
                        p++;
                    }
                    if (p < line.length()) {
                        continue;
                    }
                    compare = line.substring(0, semi) + ":" + line.substring(semi + 1);
                    special = true;
                    ptr = semi;
                } else {
                    ptr = colon;
                }
                if (ptr == 0) {
                    continue;
                }
                int p = ptr + 1;
                while (p < compare.length() && isSpace(compare.charAt(p))) {
                    p++;
                }
                if (p >= compare.length() && !special) {
                    continue;
                }
                if (startsWithIgnoreCase(compare, "Host:")) {
                    continue;
                }
                if ((startsWithIgnoreCase(compare, "Authorization:") || startsWithIgnoreCase(compare, "Cookie:"))
                        && !authAllowed(url)) {
                    continue;
                }
                h.append(compare).append("\r\n");
            }
        }

        /** {@code Curl_checkheaders}: the first custom header line named {@code name} (followed by ':' or ';'). */
        private String checkHeaders(String name) {
            for (String line : httpHeaders) {
                if (line.length() > name.length() && line.regionMatches(true, 0, name, 0, name.length())) {
                    char sep = line.charAt(name.length());
                    if (sep == ':' || sep == ';') {
                        return line;
                    }
                }
            }
            return null;
        }

        private void sendBody(boolean chunked) throws Fail {
            if (postFields != null && !chunked) {
                int off = 0;
                while (off < postFields.length) {
                    int n = Math.min(UPLOAD_BUFFER, postFields.length - off);
                    send(postFields, off, n);
                    off += n;
                    ulNow = off;
                    progress();
                }
                return;
            }
            byte[] chunk = new byte[UPLOAD_BUFFER];
            if (postFields != null) {
                // a custom chunked Transfer-Encoding with a fixed body: one chunk, then the end
                if (postFields.length > 0) {
                    sendChunk(postFields, postFields.length);
                }
                byte[] end = "0\r\n\r\n".getBytes(StandardCharsets.ISO_8859_1);
                send(end, 0, end.length);
                return;
            }
            while (true) {
                checkStop();
                int n = readFn == null ? 0 : readFn.read(chunk, chunk.length - 12);
                if (n == READ_ABORT) {
                    throw new Fail(CurlCode.ABORTED_BY_CALLBACK, "operation aborted by callback");
                }
                if (n < 0) {
                    throw new Fail(CurlCode.READ_ERROR, "Read callback failed");
                }
                if (n == 0) {
                    byte[] end = "0\r\n\r\n".getBytes(StandardCharsets.ISO_8859_1);
                    send(end, 0, end.length);
                    progress();
                    return;
                }
                sendChunk(chunk, n);
                progress();
            }
        }

        private void sendChunk(byte[] data, int n) throws Fail {
            byte[] hd = (Integer.toHexString(n) + "\r\n").getBytes(StandardCharsets.ISO_8859_1);
            byte[] all = new byte[hd.length + n + 2];
            java.lang.System.arraycopy(hd, 0, all, 0, hd.length);
            java.lang.System.arraycopy(data, 0, all, hd.length, n);
            all[all.length - 2] = '\r';
            all[all.length - 1] = '\n';
            send(all, 0, all.length);
            ulNow += n;
        }

        private void send(byte[] b, int off, int len) throws Fail {
            try {
                out.write(b, off, len);
                out.flush();
            } catch (IOException e) {
                checkStop();
                if (java.lang.System.nanoTime() >= deadlineNanos) {
                    throw timedOut();
                }
                throw new Fail(CurlCode.SEND_ERROR, "Send failure: " + sysMessage(e));
            }
        }

        // --- the response ---

        /** One response head. */
        private final class Response {
            long code;
            long contentLength = -1;
            boolean chunked;
            boolean closeDelimited;
            String location;
            String newUrl;
            ContentDecoder decoder;
            String contentEncoding;
        }

        /** Reads one response head, handing every line to the header callback. */
        private Response readHead() throws Fail {
            Response r = new Response();
            boolean first = true;
            int total = 0;
            while (true) {
                byte[] line = readLine();
                if (line == null) {
                    if (!anyResponseByte) {
                        throw new Fail(CurlCode.GOT_NOTHING, "Empty reply from server");
                    }
                    if (first) {
                        throw new Fail(CurlCode.RECV_ERROR, "Connection died, tried 1 times before giving up");
                    }
                    // The connection closed inside the head after the status line: libcurl ends the
                    // response there, without a body, and the transfer succeeds.
                    r.contentLength = 0;
                    r.chunked = false;
                    return r;
                }
                total += line.length;
                if (total > MAX_HEADER) {
                    throw new Fail(CurlCode.RECV_ERROR, "Too large response headers: " + total + " > " + MAX_HEADER);
                }
                String text = new String(line, StandardCharsets.ISO_8859_1);
                if (first) {
                    first = false;
                    if (!text.regionMatches(true, 0, "HTTP/", 0, Math.min(5, text.length())) || text.length() < 5) {
                        throw new Fail(CurlCode.UNSUPPORTED_PROTOCOL, "Received HTTP/0.9 when not allowed");
                    }
                    long code = parseStatus(stripEol(text));
                    if (code == -2) {
                        throw new Fail(CurlCode.UNSUPPORTED_PROTOCOL, "Unsupported response code in HTTP response");
                    }
                    if (code < 0) {
                        throw new Fail(CurlCode.UNSUPPORTED_PROTOCOL, "Unsupported HTTP version in response");
                    }
                    r.code = code;
                    responseCode = code;
                    header(line);
                    continue;
                }
                header(line);
                String content = stripEol(text);
                if (content.isEmpty()) {
                    break;
                }
                interpret(r, content);
            }
            if (r.code >= 100 && r.code < 200) {
                return r;
            }
            boolean bodyless = noBody || r.code == 204 || r.code == 304;
            if (bodyless) {
                r.contentLength = 0;
                r.chunked = false;
            } else if (r.chunked) {
                r.contentLength = -1;
            } else if (r.contentLength < 0) {
                r.closeDelimited = true;
            }
            if (!bodyless && r.contentLength >= 0) {
                dlTotal = r.contentLength;
            }
            if (r.location != null && followLocation && r.code >= 300 && r.code < 400) {
                r.newUrl = r.location;
            }
            return r;
        }

        /** {@code Curl_http_header} for the headers this client acts on. */
        private void interpret(Response r, String line) throws Fail {
            if (startsWithIgnoreCase(line, "Content-Length:") && !noBody) {
                String v = line.substring(15).strip();
                long n;
                try {
                    n = v.isEmpty() ? -1 : Long.parseLong(firstToken(v));
                } catch (NumberFormatException e) {
                    n = -1;
                }
                if (n < 0) {
                    throw new Fail(CurlCode.WEIRD_SERVER_REPLY, "Invalid Content-Length: value");
                }
                r.contentLength = n;
            } else if (startsWithIgnoreCase(line, "Transfer-Encoding:")) {
                for (String c : line.substring(18).split(",")) {
                    if (c.strip().equalsIgnoreCase("chunked")) {
                        r.chunked = true;
                    }
                }
            } else if (startsWithIgnoreCase(line, "Content-Encoding:") && acceptEncoding != null) {
                r.contentEncoding = line.substring(17).strip();
                r.decoder = ContentDecoder.of(r.contentEncoding);
            } else if (r.code >= 300 && r.code < 400 && startsWithIgnoreCase(line, "Location:") && r.location == null) {
                String v = copyHeaderValue(line.substring(9));
                if (!v.isEmpty()) {
                    r.location = v;
                }
            }
        }

        private void readBody(Response r) throws Fail {
            if (r.contentLength == 0) {
                return;
            }
            if (r.chunked) {
                readChunked(r);
                return;
            }
            long left = r.contentLength;
            while (r.closeDelimited || left > 0) {
                if (!fillIfEmpty()) {
                    if (r.closeDelimited) {
                        return;
                    }
                    throw new Fail(CurlCode.PARTIAL_FILE, "transfer closed with " + left + " bytes remaining to read");
                }
                int n = lim - pos;
                if (!r.closeDelimited && n > left) {
                    n = (int) left;
                }
                byte[] piece = java.util.Arrays.copyOfRange(buf, pos, pos + n);
                pos += n;
                left -= n;
                dlNow += n;
                deliver(r, piece);
                progress();
            }
        }

        private void readChunked(Response r) throws Fail {
            while (true) {
                byte[] sizeLine = readLine();
                if (sizeLine == null) {
                    throw new Fail(CurlCode.PARTIAL_FILE, "transfer closed with outstanding read data remaining");
                }
                String s = stripEol(new String(sizeLine, StandardCharsets.ISO_8859_1));
                int semi = s.indexOf(';');
                String hex = (semi < 0 ? s : s.substring(0, semi)).strip();
                long size;
                try {
                    if (hex.isEmpty() || hex.length() > 16) {
                        throw new NumberFormatException();
                    }
                    size = Long.parseUnsignedLong(hex, 16);
                } catch (NumberFormatException e) {
                    throw new Fail(CurlCode.RECV_ERROR, "Failed reading the chunked-encoded stream");
                }
                if (size == 0) {
                    // trailers, each handed to the header callback, up to the empty line
                    while (true) {
                        byte[] t = readLine();
                        if (t == null) {
                            throw new Fail(CurlCode.PARTIAL_FILE, "transfer closed with outstanding read data remaining");
                        }
                        String tt = stripEol(new String(t, StandardCharsets.ISO_8859_1));
                        if (tt.isEmpty()) {
                            return;
                        }
                        header((tt + "\r\n").getBytes(StandardCharsets.ISO_8859_1));
                    }
                }
                long left = size;
                while (left > 0) {
                    if (!fillIfEmpty()) {
                        throw new Fail(CurlCode.PARTIAL_FILE, "transfer closed with outstanding read data remaining");
                    }
                    int n = (int) Math.min(lim - pos, left);
                    byte[] piece = java.util.Arrays.copyOfRange(buf, pos, pos + n);
                    pos += n;
                    left -= n;
                    dlNow += n;
                    deliver(r, piece);
                    progress();
                }
                byte[] crlf = readLine();
                if (crlf == null) {
                    throw new Fail(CurlCode.PARTIAL_FILE, "transfer closed with outstanding read data remaining");
                }
                if (!stripEol(new String(crlf, StandardCharsets.ISO_8859_1)).isEmpty()) {
                    throw new Fail(CurlCode.RECV_ERROR, "Failed reading the chunked-encoded stream");
                }
            }
        }

        private void deliver(Response r, byte[] raw) throws Fail {
            byte[] data = raw;
            if (r.contentEncoding != null && r.decoder != null) {
                try {
                    data = r.decoder.push(raw);
                } catch (ContentDecoder.Failure f) {
                    throw new Fail(CurlCode.BAD_CONTENT_ENCODING, f.getMessage());
                }
            }
            if (data.length == 0 || writeFn == null) {
                return;
            }
            if (!writeFn.write(data)) {
                checkStop();
                throw new Fail(CurlCode.WRITE_ERROR, "Failure writing output to destination");
            }
        }

        private void header(byte[] line) throws Fail {
            if (headerFn != null && !headerFn.header(line)) {
                checkStop();
                throw new Fail(CurlCode.WRITE_ERROR, "Failed writing header");
            }
        }

        // --- reading the connection ---

        /** One line, with its LF (and CR) ending, or null at the end of the input with nothing read. */
        private byte[] readLine() throws Fail {
            java.io.ByteArrayOutputStream line = new java.io.ByteArrayOutputStream();
            while (true) {
                if (!fillIfEmpty()) {
                    return line.size() == 0 ? null : line.toByteArray();
                }
                int start = pos;
                while (pos < lim) {
                    byte b = buf[pos++];
                    if (b == '\n') {
                        line.write(buf, start, pos - start);
                        return line.toByteArray();
                    }
                }
                line.write(buf, start, pos - start);
                if (line.size() > MAX_HEADER) {
                    throw new Fail(CurlCode.RECV_ERROR, "Too large response headers");
                }
            }
        }

        /** Makes buffered input available; false at the end of the input. */
        private boolean fillIfEmpty() throws Fail {
            if (pos < lim) {
                return true;
            }
            if (eof) {
                return false;
            }
            while (true) {
                checkStop();
                long now = java.lang.System.nanoTime();
                if (now >= deadlineNanos) {
                    throw timedOut();
                }
                long wait = Math.min(POLL_MS, Math.max(1, (deadlineNanos - now) / 1_000_000L));
                try {
                    socket.setSoTimeout((int) wait);
                    int n = in.read(buf, 0, buf.length);
                    if (n < 0) {
                        eof = true;
                        return false;
                    }
                    pos = 0;
                    lim = n;
                    anyResponseByte = true;
                    return true;
                } catch (SocketTimeoutException e) {
                    progress();
                } catch (IOException e) {
                    checkStop();
                    if (e instanceof SSLException && String.valueOf(e.getMessage()).contains("close_notify")) {
                        eof = true;
                        return false;
                    }
                    throw new Fail(CurlCode.RECV_ERROR, "Recv failure: " + sysMessage(e));
                }
            }
        }

        /** Waits for input until {@code untilNanos}; true when some is there, false on the time limit. */
        private boolean waitForData(long untilNanos) throws Fail {
            if (pos < lim) {
                return true;
            }
            while (java.lang.System.nanoTime() < untilNanos) {
                checkStop();
                long now = java.lang.System.nanoTime();
                if (now >= deadlineNanos) {
                    throw timedOut();
                }
                long wait = Math.min(POLL_MS, Math.max(1, (Math.min(untilNanos, deadlineNanos) - now) / 1_000_000L));
                try {
                    socket.setSoTimeout((int) wait);
                    int n = in.read(buf, 0, buf.length);
                    if (n < 0) {
                        eof = true;
                        return true;
                    }
                    pos = 0;
                    lim = n;
                    anyResponseByte = true;
                    return true;
                } catch (SocketTimeoutException e) {
                    progress();
                } catch (IOException e) {
                    checkStop();
                    throw new Fail(CurlCode.RECV_ERROR, "Recv failure: " + sysMessage(e));
                }
            }
            return false;
        }
    }

    // --- shared helpers -----------------------------------------------------------------------------

    /** Calls the progress callback; an abort it asks for ends the transfer. */
    private void progress() throws Fail {
        if (progressFn != null && progressFn.progress(dlTotal, dlNow, ulTotal, ulNow)) {
            throw new Fail(CurlCode.ABORTED_BY_CALLBACK, "Callback aborted");
        }
    }

    /** The stop check, the progress callback and the time limit. */
    private void checkStop() throws Fail {
        if (stopCheck != null) {
            CurlCode c = stopCheck.get();
            if (c != null) {
                throw new Fail(c, c == CurlCode.OPERATION_TIMEDOUT ? "Operation timed out" : "Callback aborted");
            }
        }
        if (woken && stopCheck == null) {
            throw new Fail(CurlCode.ABORTED_BY_CALLBACK, "Callback aborted");
        }
        if (java.lang.System.nanoTime() >= deadlineNanos) {
            throw timedOut();
        }
        progress();
    }

    private Fail timedOut() {
        long took = (java.lang.System.nanoTime() - startNanos) / 1_000_000L;
        String msg = dlTotal > 0
                ? "Operation timed out after " + took + " milliseconds with " + dlNow + " out of " + dlTotal + " bytes received"
                : "Operation timed out after " + took + " milliseconds with " + dlNow + " bytes received";
        return new Fail(CurlCode.OPERATION_TIMEDOUT, msg);
    }

    private void closeSocket() {
        Socket s = socket;
        socket = null;
        if (s != null) {
            try {
                s.close();
            } catch (IOException e) {
                // already closed
            }
        }
    }

    /** {@code parseStatus}: the status code of an HTTP status line, -1 for a bad version, -2 for a bad code. */
    static long parseStatus(String line) {
        // " HTTP/%1d.%1d%c%3d" or " HTTP/%1[23] %d"
        String s = line.stripLeading();
        if (!s.regionMatches(true, 0, "HTTP/", 0, 5) || s.length() < 6) {
            return -1;
        }
        int i = 5;
        char major = s.charAt(i);
        if (major < '0' || major > '9') {
            return -1;
        }
        i++;
        if (i < s.length() && s.charAt(i) == '.') {
            if (i + 1 >= s.length() || !Character.isDigit(s.charAt(i + 1))) {
                return -1;
            }
            char minor = s.charAt(i + 1);
            i += 2;
            if (i >= s.length() || s.charAt(i) != ' ') {
                return -1;
            }
            int v = (major - '0') * 10 + (minor - '0');
            long code = threeDigits(s, i + 1);
            if (code == -3 || code < 100) {
                return -2;
            }
            if (v != 10 && v != 11 && v != 20) {
                return -1;
            }
            return code;
        }
        if ((major == '2' || major == '3') && i < s.length() && s.charAt(i) == ' ') {
            long code = threeDigits(s, i + 1);
            return code < 0 ? -2 : code;
        }
        return -1;
    }

    /** sscanf's "%3d" then "%c": up to three digits; -3 when a fourth digit follows. */
    private static long threeDigits(String s, int at) {
        int i = at;
        long v = 0;
        int n = 0;
        while (i < s.length() && n < 3 && Character.isDigit(s.charAt(i))) {
            v = v * 10 + (s.charAt(i) - '0');
            i++;
            n++;
        }
        if (n == 0) {
            return -1;
        }
        if (i < s.length() && Character.isDigit(s.charAt(i))) {
            return -3;
        }
        return v;
    }

    /** {@code Curl_copy_header_value}: the value with C-locale whitespace removed at both ends. */
    static String copyHeaderValue(String v) {
        int b = 0;
        int e = v.length();
        while (b < e && isSpace(v.charAt(b))) {
            b++;
        }
        while (e > b && isSpace(v.charAt(e - 1))) {
            e--;
        }
        return v.substring(b, e);
    }

    /** {@code Curl_compareheader}: whether header line {@code line} named {@code name} lists {@code content}. */
    static boolean compareHeader(String line, String name, String content) {
        if (!startsWithIgnoreCase(line, name)) {
            return false;
        }
        for (String part : line.substring(name.length()).split("[,\\s]+")) {
            if (part.equalsIgnoreCase(content)) {
                return true;
            }
        }
        return false;
    }

    /** C's isspace in the C locale: space, \t, \n, \v, \f, \r. */
    static boolean isSpace(char c) {
        return c == ' ' || (c >= '\t' && c <= '\r');
    }

    private static boolean startsWithIgnoreCase(String s, String prefix) {
        return s.regionMatches(true, 0, prefix, 0, prefix.length());
    }

    private static String stripEol(String s) {
        int e = s.length();
        while (e > 0 && (s.charAt(e - 1) == '\n' || s.charAt(e - 1) == '\r')) {
            e--;
        }
        return s.substring(0, e);
    }

    private static String firstToken(String v) {
        int i = 0;
        while (i < v.length() && !isSpace(v.charAt(i))) {
            i++;
        }
        return v.substring(0, i);
    }

    private static String basic(String user, String password) {
        String up = user + ":" + (password == null ? "" : password);
        return Base64.getEncoder().encodeToString(up.getBytes(StandardCharsets.ISO_8859_1));
    }

    /** Percent-decodes a byte string (URL user info). */
    private static String decode(String s) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '%' && i + 2 < s.length() && Character.digit(s.charAt(i + 1), 16) >= 0
                    && Character.digit(s.charAt(i + 2), 16) >= 0) {
                sb.append((char) Integer.parseInt(s.substring(i + 1, i + 3), 16));
                i += 2;
            } else {
                sb.append(c);
            }
        }
        return sb.toString();
    }

    /** The system message of an I/O failure as libcurl prints errno text ("Connection reset by peer"). */
    private static String sysMessage(IOException e) {
        String m = e.getMessage();
        if (m == null) {
            return "Unknown error";
        }
        String l = m.toLowerCase(Locale.ROOT);
        if (l.contains("connection reset")) {
            return "Connection reset by peer";
        }
        if (l.contains("broken pipe")) {
            return "Broken pipe";
        }
        if (l.contains("socket closed")) {
            return "Bad file descriptor";
        }
        return m;
    }
}
