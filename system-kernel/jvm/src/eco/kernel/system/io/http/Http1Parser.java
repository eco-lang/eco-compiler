package eco.kernel.system.io.http;

import java.util.Set;

/**
 * An incremental HTTP/1.x request parser with the semantics native gets from llhttp 9.2.1 in strict mode (no lenient
 * flag; Http1.cpp:270-300, vendored at system-kernel/CMakeLists.txt:142-168): the JVM has no llhttp, so this is
 * a hand port of the behaviour the server relies on.
 *
 * <ul>
 *   <li>Empty lines before a request line are skipped. The request line is {@code METHOD SP target SP HTTP/d.d CRLF}
 *       with exactly one space between parts, a method from llhttp's request method table, a target of visible
 *       (or 0x80+) bytes, and a version llhttp knows (0.9, 1.0, 1.1, 2.0, 3.0).</li>
 *   <li>Every line ends with CRLF: a bare LF is an error. A header name is a token; anything else before the colon
 *       (a space included) is an error. Leading blanks of a value are skipped, trailing ones dropped; a control byte
 *       other than HTAB in a value is an error. A line that starts with a blank (obs-fold) is an error.</li>
 *   <li>Framing: two {@code Content-Length} headers, a non-numeric one, {@code Content-Length} together with
 *       {@code Transfer-Encoding}, and a {@code Transfer-Encoding} whose last coding is not {@code chunked} are
 *       errors. A chunked body takes hex sizes (extensions allowed), CRLF after each chunk, and trailers that are
 *       parsed and ignored.</li>
 *   <li>{@code upgrade} is {@code Upgrade} with {@code Connection: upgrade}, or a CONNECT. A CONNECT, or an upgrade
 *       without a body, completes at the end of its headers and the bytes after it are not parsed.</li>
 *   <li>{@link #shouldKeepAlive} is llhttp's: HTTP/1.1 unless {@code Connection: close}; HTTP/1.0 only with
 *       {@code Connection: keep-alive}.</li>
 * </ul>
 *
 * <p>The parser pauses when a message completes ({@link Result#PAUSED}, {@link #consumed} bytes used), as the
 * server's {@code on_message_complete} returns {@code HPE_PAUSED}; {@link #resume} goes on with the next message.
 */
final class Http1Parser {
    /** The callbacks, as llhttp's settings; a false or -1 return is {@code HPE_USER}. */
    interface Callbacks {
        void onMessageBegin();

        /** Adds {@code n} bytes of URL, header name or value to the header byte count; false to stop. */
        boolean countHeaderBytes(int n);

        void onUrl(String url);

        void onHeader(String name, String value);

        /** 0 to go on, -1 to stop. */
        int onHeadersComplete();

        boolean onBody(byte[] b, int off, int len);

        void onMessageComplete();
    }

    enum Result { OK, PAUSED, ERROR }

    /** llhttp's request methods (llhttp.h HTTP_METHOD_MAP, request side). */
    static final Set<String> METHODS = Set.of("DELETE", "GET", "HEAD", "POST", "PUT", "CONNECT", "OPTIONS", "TRACE",
            "COPY", "LOCK", "MKCOL", "MOVE", "PROPFIND", "PROPPATCH", "SEARCH", "UNLOCK", "BIND", "REBIND", "UNBIND",
            "ACL", "REPORT", "MKACTIVITY", "CHECKOUT", "MERGE", "M-SEARCH", "NOTIFY", "SUBSCRIBE", "UNSUBSCRIBE",
            "PATCH", "PURGE", "MKCALENDAR", "LINK", "UNLINK", "SOURCE", "PRI", "QUERY");

    private enum St {
        START, METHOD, URL, VERSION, REQ_LF, LINE_START, NAME, VALUE_OWS, VALUE, VALUE_LF, HEADERS_LF, BODY,
        CHUNK_SIZE, CHUNK_EXT, CHUNK_SIZE_LF, CHUNK_DATA, CHUNK_DATA_CR, CHUNK_DATA_LF, TRAILER_START, TRAILER_LINE,
        TRAILER_LF, TRAILERS_END_LF, PAUSED, DEAD
    }

    private final Callbacks cb;
    private St st = St.START;
    private final StringBuilder tok = new StringBuilder();
    private final StringBuilder name = new StringBuilder();
    private final StringBuilder value = new StringBuilder();
    private int valueTrailingWs;

    // The message being parsed.
    String method = "";
    int httpMajor;
    int httpMinor;
    boolean chunked;
    boolean hasContentLength;
    long contentLength;
    boolean upgrade;
    private boolean hasTe;
    private boolean connClose;
    private boolean connKeepAlive;
    private boolean connUpgrade;
    private boolean hasUpgradeHeader;
    private long remaining;
    private boolean chunkSizeDigits;
    private boolean sizeOverflow;
    int consumed;

    Http1Parser(Callbacks cb) {
        this.cb = cb;
    }

    /** {@code llhttp_should_keep_alive}. */
    boolean shouldKeepAlive() {
        if (httpMajor > 0 && httpMinor > 0) {
            return !connClose;
        }
        return connKeepAlive;
    }

    /** Resumes after a pause, at the start of the next message. */
    void resume() {
        if (st == St.PAUSED) {
            st = St.START;
        }
    }

    /** {@code llhttp_finish}: whether the input may end here. */
    boolean finish() {
        return st == St.START || st == St.PAUSED;
    }

    private static boolean isTchar(int c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                || "!#$%&'*+-.^_`|~".indexOf(c) >= 0;
    }

    private static boolean isUrlChar(int c) {
        return (c > 0x20 && c < 0x7F) || c >= 0x80;
    }

    private void beginMessage() {
        method = "";
        httpMajor = httpMinor = 0;
        chunked = hasContentLength = upgrade = hasTe = false;
        connClose = connKeepAlive = connUpgrade = hasUpgradeHeader = false;
        contentLength = 0;
        tok.setLength(0);
        cb.onMessageBegin();
    }

    private Result fail() {
        st = St.DEAD;
        return Result.ERROR;
    }

    /** Parses {@code b[off, off+len)}; on {@link Result#PAUSED} {@link #consumed} is the bytes used. */
    Result execute(byte[] b, int off, int len) {
        int end = off + len;
        int i = off;
        while (i < end) {
            int c = b[i] & 0xFF;
            switch (st) {
                case DEAD:
                    return Result.ERROR;
                case PAUSED:
                    consumed = i - off;
                    return Result.PAUSED;
                case START:
                    if (c == '\r' || c == '\n') {
                        i++;
                        continue;
                    }
                    beginMessage();
                    st = St.METHOD;
                    continue;
                case METHOD:
                    if (c == ' ') {
                        method = tok.toString();
                        tok.setLength(0);
                        if (!METHODS.contains(method)) {
                            return fail();
                        }
                        st = St.URL;
                        i++;
                        continue;
                    }
                    if (!((c >= 'A' && c <= 'Z') || c == '-') || tok.length() > 16) {
                        return fail();
                    }
                    tok.append((char) c);
                    i++;
                    continue;
                case URL: {
                    int s = i;
                    while (i < end && isUrlChar(b[i] & 0xFF)) {
                        i++;
                    }
                    if (i > s) {
                        if (!cb.countHeaderBytes(i - s)) {
                            return fail();
                        }
                        tok.append(H1Wire.text(b, s, i - s));
                    }
                    if (i == end) {
                        continue;
                    }
                    c = b[i] & 0xFF;
                    if (c != ' ' || tok.length() == 0) {
                        return fail();
                    }
                    cb.onUrl(tok.toString());
                    tok.setLength(0);
                    st = St.VERSION;
                    i++;
                    continue;
                }
                case VERSION:
                    if (c == '\r') {
                        String v = tok.toString();
                        tok.setLength(0);
                        if (v.length() != 8 || !v.startsWith("HTTP/") || v.charAt(6) != '.'
                                || !Character.isDigit(v.charAt(5)) || !Character.isDigit(v.charAt(7))) {
                            return fail();
                        }
                        httpMajor = v.charAt(5) - '0';
                        httpMinor = v.charAt(7) - '0';
                        String ver = httpMajor + "." + httpMinor;
                        if (!Set.of("0.9", "1.0", "1.1", "2.0", "3.0").contains(ver)) {
                            return fail();
                        }
                        st = St.REQ_LF;
                        i++;
                        continue;
                    }
                    if (tok.length() >= 8) {
                        return fail();
                    }
                    tok.append((char) c);
                    i++;
                    continue;
                case REQ_LF:
                    if (c != '\n') {
                        return fail();
                    }
                    st = St.LINE_START;
                    i++;
                    continue;
                case LINE_START:
                    if (c == '\r') {
                        st = St.HEADERS_LF;
                        i++;
                        continue;
                    }
                    if (!isTchar(c)) {
                        return fail(); // obs-fold, bare LF, or a non-token byte
                    }
                    name.setLength(0);
                    st = St.NAME;
                    continue;
                case NAME: {
                    int s = i;
                    while (i < end && isTchar(b[i] & 0xFF)) {
                        i++;
                    }
                    if (i > s) {
                        if (!cb.countHeaderBytes(i - s)) {
                            return fail();
                        }
                        name.append(H1Wire.text(b, s, i - s));
                    }
                    if (i == end) {
                        continue;
                    }
                    if ((b[i] & 0xFF) != ':') {
                        return fail(); // a space before the colon, or a bad byte
                    }
                    value.setLength(0);
                    valueTrailingWs = 0;
                    st = St.VALUE_OWS;
                    i++;
                    continue;
                }
                case VALUE_OWS:
                    if (c == ' ' || c == '\t') {
                        i++;
                        continue;
                    }
                    st = St.VALUE;
                    continue;
                case VALUE: {
                    int s = i;
                    while (i < end) {
                        int x = b[i] & 0xFF;
                        if (x == '\r' || (x < 0x20 && x != '\t') || x == 0x7F) {
                            break;
                        }
                        i++;
                    }
                    if (i > s) {
                        if (!cb.countHeaderBytes(i - s)) {
                            return fail();
                        }
                        value.append(H1Wire.text(b, s, i - s));
                    }
                    if (i == end) {
                        continue;
                    }
                    if ((b[i] & 0xFF) != '\r') {
                        return fail();
                    }
                    st = St.VALUE_LF;
                    i++;
                    continue;
                }
                case VALUE_LF:
                    if (c != '\n') {
                        return fail();
                    }
                    i++;
                    if (!header(name.toString(), H1Wire.trim(value.toString()))) {
                        return fail();
                    }
                    st = St.LINE_START;
                    continue;
                case HEADERS_LF: {
                    if (c != '\n') {
                        return fail();
                    }
                    i++;
                    Result r = headersComplete();
                    if (r == Result.ERROR) {
                        return r;
                    }
                    if (st == St.PAUSED) {
                        consumed = i - off;
                        return Result.PAUSED;
                    }
                    continue;
                }
                case BODY: {
                    int n = (int) Math.min(remaining, end - i);
                    if (!cb.onBody(b, i, n)) {
                        return fail();
                    }
                    i += n;
                    remaining -= n;
                    if (remaining == 0) {
                        complete();
                        consumed = i - off;
                        return Result.PAUSED;
                    }
                    continue;
                }
                case CHUNK_SIZE: {
                    int d = Character.digit(c, 16);
                    if (d >= 0) {
                        if (remaining > (Long.MAX_VALUE >> 4)) {
                            sizeOverflow = true;
                            return fail();
                        }
                        remaining = remaining * 16 + d;
                        chunkSizeDigits = true;
                        i++;
                        continue;
                    }
                    if (!chunkSizeDigits) {
                        return fail();
                    }
                    if (c == ';') {
                        st = St.CHUNK_EXT;
                        i++;
                        continue;
                    }
                    if (c == '\r') {
                        st = St.CHUNK_SIZE_LF;
                        i++;
                        continue;
                    }
                    return fail();
                }
                case CHUNK_EXT:
                    if (c == '\r') {
                        st = St.CHUNK_SIZE_LF;
                    } else if (c == '\n' || (c < 0x20 && c != '\t')) {
                        return fail();
                    }
                    i++;
                    continue;
                case CHUNK_SIZE_LF:
                    if (c != '\n') {
                        return fail();
                    }
                    i++;
                    st = remaining == 0 ? St.TRAILER_START : St.CHUNK_DATA;
                    continue;
                case CHUNK_DATA: {
                    int n = (int) Math.min(remaining, end - i);
                    if (!cb.onBody(b, i, n)) {
                        return fail();
                    }
                    i += n;
                    remaining -= n;
                    if (remaining == 0) {
                        st = St.CHUNK_DATA_CR;
                    }
                    continue;
                }
                case CHUNK_DATA_CR:
                    if (c != '\r') {
                        return fail();
                    }
                    st = St.CHUNK_DATA_LF;
                    i++;
                    continue;
                case CHUNK_DATA_LF:
                    if (c != '\n') {
                        return fail();
                    }
                    st = St.CHUNK_SIZE;
                    remaining = 0;
                    chunkSizeDigits = false;
                    i++;
                    continue;
                case TRAILER_START:
                    if (c == '\r') {
                        st = St.TRAILERS_END_LF;
                        i++;
                        continue;
                    }
                    if (!isTchar(c)) {
                        return fail();
                    }
                    st = St.TRAILER_LINE;
                    continue;
                case TRAILER_LINE:
                    if (c == '\r') {
                        st = St.TRAILER_LF;
                    } else if (c == '\n' || (c < 0x20 && c != '\t')) {
                        return fail();
                    }
                    i++;
                    continue;
                case TRAILER_LF:
                    if (c != '\n') {
                        return fail();
                    }
                    st = St.TRAILER_START;
                    i++;
                    continue;
                case TRAILERS_END_LF:
                    if (c != '\n') {
                        return fail();
                    }
                    i++;
                    complete();
                    consumed = i - off;
                    return Result.PAUSED;
                default:
                    return fail();
            }
        }
        if (st == St.PAUSED) {
            consumed = len;
            return Result.PAUSED;
        }
        return st == St.DEAD ? Result.ERROR : Result.OK;
    }

    private boolean header(String n, String v) {
        if (H1Wire.iequals(n, "content-length")) {
            if (hasContentLength || hasTe) {
                return false;
            }
            if (v.isEmpty()) {
                return false;
            }
            long x = 0;
            for (int k = 0; k < v.length(); k++) {
                char ch = v.charAt(k);
                if (ch < '0' || ch > '9') {
                    return false;
                }
                if (x > (Long.MAX_VALUE - 9) / 10) {
                    return false;
                }
                x = x * 10 + (ch - '0');
            }
            hasContentLength = true;
            contentLength = x;
        } else if (H1Wire.iequals(n, "transfer-encoding")) {
            if (hasContentLength) {
                return false;
            }
            hasTe = true;
            String[] parts = v.split(",", -1);
            chunked = H1Wire.iequals(H1Wire.trim(parts[parts.length - 1]), "chunked");
        } else if (H1Wire.iequals(n, "connection")) {
            for (String p : v.split(",", -1)) {
                String t = H1Wire.trim(p);
                if (H1Wire.iequals(t, "close")) {
                    connClose = true;
                } else if (H1Wire.iequals(t, "keep-alive")) {
                    connKeepAlive = true;
                } else if (H1Wire.iequals(t, "upgrade")) {
                    connUpgrade = true;
                }
            }
        } else if (H1Wire.iequals(n, "upgrade")) {
            hasUpgradeHeader = true;
        }
        cb.onHeader(n, v);
        return true;
    }

    private Result headersComplete() {
        if (hasTe && !chunked) {
            return fail(); // a request's last coding must be chunked
        }
        upgrade = (hasUpgradeHeader && connUpgrade) || method.equals("CONNECT");
        if (cb.onHeadersComplete() != 0) {
            return fail();
        }
        boolean hasBody = chunked || contentLength > 0;
        if (upgrade && (method.equals("CONNECT") || !hasBody)) {
            complete();
            return Result.OK;
        }
        if (chunked) {
            st = St.CHUNK_SIZE;
            remaining = 0;
            chunkSizeDigits = false;
        } else if (contentLength > 0) {
            st = St.BODY;
            remaining = contentLength;
        } else {
            complete();
        }
        return Result.OK;
    }

    private void complete() {
        st = St.PAUSED;
        cb.onMessageComplete();
    }
}
