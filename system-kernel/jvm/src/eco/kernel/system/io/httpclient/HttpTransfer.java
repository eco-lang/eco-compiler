package eco.kernel.system.io.httpclient;

import eco.kernel.system.io.Errno;
import eco.kernel.system.io.stream.ByteChannel;
import eco.kernel.system.io.stream.ChannelResult;
import eco.kernel.system.io.stream.Channels;
import eco.kernel.system.io.stream.Reasons;
import eco.runtime.platform.EventLoop;
import eco.runtime.LongMap;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.List;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.locks.Condition;
import java.util.concurrent.locks.ReentrantLock;

/**
 * One streaming HTTP transfer of eco/system's {@code Http.Stream}, a port of
 * system-kernel/src/eco-system/HttpStream/HttpTransfer.cpp ({@code HttpTransfer},
 * {@code HttpStreamService}, {@code HttpTransferChannel}): a request whose body may be a stream and
 * whose response body is handed over while it arrives. Each transfer runs {@link CurlEasy} on its own
 * (virtual) thread; its two sides are {@link ByteChannel}s bounded at 4 chunks of 64 KiB; it posts at
 * most one {@link Event}, the one that answers the request (the final response's head, or BadUrl,
 * Timeout or NetworkError). Nothing here touches an Elm value.
 *
 * <p>All mutable state of a transfer is guarded by its lock {@code m}, and the client's callbacks wait
 * on its condition {@code cv}, as natively.
 */
public final class HttpTransfer {
    /** One HTTP request ({@code HttpRequestSpec}); text fields are byte strings ({@link ByteText}). */
    public static final class Spec {
        public String method = "";
        public String url = "";
        /** The timeout in ms: connect timeout and the deadline for the final headers; 0 for none. */
        public long timeoutMs;
        public final List<String[]> headers = new ArrayList<>();
        /** 0 none, 1 {@link #bytes}, 2 a stream fed through the upload side. */
        public int bodyKind;
        public String contentType = "";
        public byte[] bytes = new byte[0];
        public boolean discardNon2xx;
    }

    /** {@code HttpOutcome}: the numbers handed to Elm. */
    public static final int BAD_URL = 0;
    public static final int TIMEOUT = 1;
    public static final int NETWORK_ERROR = 2;
    public static final int BAD_STATUS = 3;
    public static final int GOOD_STATUS = 4;

    /** {@code HttpEvent}: the answer to one request; text fields are byte strings. */
    public static final class Event {
        public long token;
        public int kind = NETWORK_ERROR;
        public String badUrl = "";
        public long status;
        public String statusText = "";
        public String url = "";
        public List<String[]> headers = new ArrayList<>();
        /** Bad/GoodStatus: the transfer whose download side carries the body; null otherwise. */
        public HttpTransfer transfer;
    }

    /** {@code kChunk} and {@code kCap}. */
    static final int CHUNK = 64 * 1024;
    static final int CAP = 4 * CHUNK;
    /** {@code kMaxRedirs}. */
    static final long MAX_REDIRS = 20;

    long token;
    final Spec spec;
    /** A HEAD request with a stream body: writes are acknowledged and dropped, a close succeeds at once. */
    final boolean upDiscard;
    final boolean hasDeadline;
    final long deadline;

    final ReentrantLock m = new ReentrantLock();
    final Condition cv = m.newCondition();

    // --- guarded by m ---
    CurlEasy easy;
    boolean resolved;
    boolean abort;
    boolean timedOut;
    boolean headersPosted;
    boolean discardBody;
    boolean finished;
    CurlCode curlCode = CurlCode.OK;
    String errReason = "";

    private static final class UpChunk {
        final byte[] bytes;
        int off;
        final long token;
        boolean acked;

        UpChunk(byte[] bytes, long token) {
            this.bytes = bytes;
            this.token = token;
        }
    }

    final ArrayDeque<UpChunk> up = new ArrayDeque<>();
    long upBytes;
    long upChannel;
    boolean upCloseRequested;
    long upCloseToken;
    boolean upClosePosted;
    boolean upEofSent;
    boolean upShut;

    final ArrayDeque<byte[]> down = new ArrayDeque<>();
    long downBytes;

    private record PendingRead(long token, int max) {}

    final ArrayDeque<PendingRead> reads = new ArrayDeque<>();
    long downChannel;
    boolean downShut;

    /** {@code HttpStreamService::create}: the state for {@code s}; the header deadline starts now. */
    public HttpTransfer(Spec s) {
        this.spec = s;
        this.upDiscard = s.bodyKind == 2 && s.method.equals("HEAD");
        this.hasDeadline = s.timeoutMs > 0;
        this.deadline = hasDeadline ? java.lang.System.nanoTime() + s.timeoutMs * 1_000_000L : 0;
    }

    // ---------------------------------------------------------------------------------------------
    // The service: events and live transfers
    // ---------------------------------------------------------------------------------------------

    private static final Object SERVICE = new Object();
    private static final LongMap<HttpTransfer> live = new LongMap<>(); // under SERVICE
    private static final ArrayDeque<Event> events = new ArrayDeque<>();

    /** {@code HttpStreamService::post}: appends {@code ev} and wakes the event loop. Any thread. */
    static void post(Event ev) {
        synchronized (SERVICE) {
            events.addLast(ev);
        }
        EventLoop.wake();
    }

    /** {@code tryPop}: the oldest event, or null. */
    public static Event tryPop() {
        synchronized (SERVICE) {
            return events.pollFirst();
        }
    }

    /** {@code ready}: whether an event is queued. */
    public static boolean ready() {
        synchronized (SERVICE) {
            return !events.isEmpty();
        }
    }

    /** Forgets queued events (self-tests). */
    public static void clearEvents() {
        synchronized (SERVICE) {
            events.clear();
        }
    }

    /** {@code start}: runs the transfer, whose event will carry {@code tok}, on a new thread. */
    public static void start(HttpTransfer t, long tok) {
        t.token = tok;
        synchronized (SERVICE) {
            live.put(tok, t);
        }
        Thread.ofVirtual().name("eco-http-stream").start(() -> {
            try {
                t.run();
            } finally {
                synchronized (SERVICE) {
                    live.remove(tok);
                }
            }
        });
    }

    /**
     * {@code HttpStreamService::cancel}: aborts the running transfer of {@code token}; true when this
     * resolved it (no event will be posted).
     */
    public static boolean cancel(long token) {
        HttpTransfer t;
        synchronized (SERVICE) {
            t = live.get(token);
        }
        if (t == null) {
            return false;
        }
        t.m.lock();
        try {
            boolean removed = !t.resolved;
            t.resolved = true;
            t.abortLocked();
            return removed;
        } finally {
            t.m.unlock();
        }
    }

    /** {@code HttpStreamService::abort}: aborts {@code t} unless finished, without resolving it. Any thread. */
    public static void abort(HttpTransfer t) {
        t.m.lock();
        try {
            if (!t.finished) {
                t.abortLocked();
            }
        } finally {
            t.m.unlock();
        }
    }

    // ---------------------------------------------------------------------------------------------
    // Answering channel requests (serviceLocked)
    // ---------------------------------------------------------------------------------------------

    private static ChannelResult result(long channel, long token, ChannelResult.Op op) {
        return new ChannelResult(channel, token, op, 0);
    }

    private String uploadFailure() {
        if (abort || upShut) {
            return "the HTTP request was aborted";
        }
        if (!errReason.isEmpty()) {
            return errReason;
        }
        return "the HTTP response ended before the request body was sent";
    }

    /** {@code serviceLocked} (HttpTransfer.cpp:195-276). Requires {@code m}. */
    void serviceLocked() {
        while (!reads.isEmpty()) {
            PendingRead rd = reads.peekFirst();
            ChannelResult r = result(downChannel, rd.token(), ChannelResult.Op.READ);
            if (downShut) {
                r.err = Errno.ECANCELED;
            } else if (downBytes > 0) {
                int want = Math.max(1, rd.max());
                java.io.ByteArrayOutputStream got = new java.io.ByteArrayOutputStream(Math.min(want, (int) downBytes));
                while (!down.isEmpty() && got.size() < want) {
                    byte[] c = down.peekFirst();
                    int take = Math.min(c.length, want - got.size());
                    got.write(c, 0, take);
                    if (take == c.length) {
                        down.pollFirst();
                    } else {
                        down.pollFirst();
                        down.addFirst(java.util.Arrays.copyOfRange(c, take, c.length));
                    }
                    downBytes -= take;
                }
                r.bytes = got.toByteArray();
            } else if (discardBody && headersPosted) {
                r.eof = true;
            } else if (finished) {
                if (curlCode == CurlCode.OK) {
                    r.eof = true;
                } else {
                    r.err = Errno.EIO;
                    r.reason = errReason;
                }
            } else {
                break;
            }
            reads.pollFirst();
            Channels.post(r);
        }

        boolean upDead = finished || abort || upShut;
        long ahead = 0;
        for (Iterator<UpChunk> it = up.iterator(); it.hasNext();) {
            UpChunk c = it.next();
            long left = c.bytes.length - c.off;
            if (!c.acked && upDead) {
                ChannelResult r = result(upChannel, c.token, ChannelResult.Op.WRITE);
                r.err = Errno.ECANCELED;
                r.reason = uploadFailure();
                Channels.post(r);
                upBytes -= left;
                it.remove();
                continue;
            }
            if (upDiscard) {
                if (!c.acked) {
                    ChannelResult r = result(upChannel, c.token, ChannelResult.Op.WRITE);
                    r.written = c.bytes.length;
                    Channels.post(r);
                }
                upBytes -= left;
                it.remove();
                continue;
            }
            if (!c.acked && ahead < CAP) {
                ChannelResult r = result(upChannel, c.token, ChannelResult.Op.WRITE);
                r.written = c.bytes.length;
                Channels.post(r);
                c.acked = true;
            }
            ahead += left;
        }
        if (upDead) {
            up.clear();
            upBytes = 0;
        }
        if (upDiscard && upCloseRequested && !upDead) {
            upEofSent = true;
        }
        if (upCloseRequested && !upClosePosted && (upEofSent || upDead)) {
            ChannelResult r = result(upChannel, upCloseToken, ChannelResult.Op.CLOSE);
            if (!upEofSent) {
                r.err = Errno.ECANCELED;
                r.reason = uploadFailure();
            }
            upClosePosted = true;
            Channels.post(r);
        }
    }

    /** {@code abortLocked}: marks the transfer aborted, wakes its callbacks and its connection. Requires {@code m}. */
    void abortLocked() {
        abort = true;
        cv.signalAll();
        if (easy != null) {
            easy.wakeup();
        }
        serviceLocked();
    }

    // ---------------------------------------------------------------------------------------------
    // The client's callbacks (transfer thread)
    // ---------------------------------------------------------------------------------------------

    /** {@code HeaderState}: the response head being parsed. */
    private final class HeaderState {
        long status;
        String statusText = "";
        boolean sawLocation;
        List<String[]> headers = new ArrayList<>();
    }

    private static String lowerAscii(String s) {
        StringBuilder sb = new StringBuilder(s.length());
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            sb.append(c >= 'A' && c <= 'Z' ? (char) (c + 32) : c);
        }
        return sb.toString();
    }

    /** {@code trimHttp}: without leading and trailing spaces, tabs, CRs and LFs. */
    private static String trimHttp(String s) {
        int b = 0;
        int e = s.length();
        while (b < e && isHttpBlank(s.charAt(b))) {
            b++;
        }
        while (e > b && isHttpBlank(s.charAt(e - 1))) {
            e--;
        }
        return s.substring(b, e);
    }

    private static boolean isHttpBlank(char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    }

    private static boolean isFollowedRedirect(long status, boolean sawLocation) {
        return sawLocation && status >= 300 && status < 400 && status != 304;
    }

    /** {@code postHeaders} (HttpTransfer.cpp:329-355): posts the status event from {@code hs}. */
    private void postHeaders(HeaderState hs) {
        String eff = easy == null ? null : easy.effectiveUrl;
        m.lock();
        try {
            if (headersPosted) {
                return;
            }
            headersPosted = true;
            boolean ok2xx = hs.status >= 200 && hs.status < 300;
            discardBody = spec.discardNon2xx && !ok2xx;
            if (resolved) {
                return;
            }
            resolved = true;
            Event ev = new Event();
            ev.token = token;
            ev.kind = ok2xx ? GOOD_STATUS : BAD_STATUS;
            ev.status = hs.status;
            ev.statusText = hs.statusText;
            ev.url = eff != null ? eff : spec.url;
            ev.headers = hs.headers;
            ev.transfer = this;
            hs.headers = new ArrayList<>();
            post(ev);
            if (discardBody) {
                abortLocked();
            } else {
                serviceLocked();
            }
        } finally {
            m.unlock();
        }
    }

    /** {@code headerCb} (HttpTransfer.cpp:361-411). */
    private boolean headerCb(HeaderState hs, String raw) {
        m.lock();
        try {
            if (abort) {
                return false;
            }
            if (headersPosted) {
                return true;
            }
        } finally {
            m.unlock();
        }
        String line = raw;
        while (!line.isEmpty() && (line.endsWith("\r") || line.endsWith("\n"))) {
            line = line.substring(0, line.length() - 1);
        }
        if (line.startsWith("HTTP/")) {
            hs.headers = new ArrayList<>();
            hs.sawLocation = false;
            hs.status = 0;
            hs.statusText = "";
            int sp = line.indexOf(' ');
            if (sp >= 0) {
                int codeStart = sp + 1;
                int codeEnd = line.indexOf(' ', codeStart);
                String code = codeEnd < 0 ? line.substring(codeStart) : line.substring(codeStart, codeEnd);
                hs.status = strtol(code);
                if (codeEnd >= 0) {
                    hs.statusText = trimHttp(line.substring(codeEnd + 1));
                }
            }
            return true;
        }
        if (line.isEmpty()) {
            boolean interim = hs.status >= 100 && hs.status < 200;
            if (!interim && !isFollowedRedirect(hs.status, hs.sawLocation) && hs.status != 0) {
                postHeaders(hs);
            }
            return true;
        }
        if ((line.charAt(0) == ' ' || line.charAt(0) == '\t') && !hs.headers.isEmpty()) {
            String more = trimHttp(line);
            if (!more.isEmpty()) {
                String[] last = hs.headers.get(hs.headers.size() - 1);
                last[1] = last[1] + " " + more;
            }
            return true;
        }
        int colon = line.indexOf(':');
        if (colon < 0) {
            return true;
        }
        String name = lowerAscii(trimHttp(line.substring(0, colon)));
        String value = trimHttp(line.substring(colon + 1));
        if (name.isEmpty()) {
            return true;
        }
        if (name.equals("location") && !value.isEmpty()) {
            hs.sawLocation = true;
        }
        hs.headers.add(new String[] {name, value});
        return true;
    }

    /** C's {@code strtol(s, nullptr, 10)}: leading blanks, a sign, digits; 0 when none. */
    private static long strtol(String s) {
        int i = 0;
        while (i < s.length() && CurlEasy.isSpace(s.charAt(i))) {
            i++;
        }
        boolean neg = false;
        if (i < s.length() && (s.charAt(i) == '+' || s.charAt(i) == '-')) {
            neg = s.charAt(i) == '-';
            i++;
        }
        long v = 0;
        while (i < s.length() && s.charAt(i) >= '0' && s.charAt(i) <= '9') {
            v = v * 10 + (s.charAt(i) - '0');
            if (v > Integer.MAX_VALUE * 4L) {
                break;
            }
            i++;
        }
        return neg ? -v : v;
    }

    /** {@code writeCb} (HttpTransfer.cpp:421-444). */
    private boolean writeCb(HeaderState hs, byte[] data) {
        m.lock();
        try {
            if (abort || downShut) {
                return false;
            }
            if (!headersPosted) {
                if (hs.status < 200) {
                    return true;
                }
                m.unlock();
                try {
                    postHeaders(hs);
                } finally {
                    m.lock();
                }
                if (abort || downShut) {
                    return false;
                }
            }
            if (discardBody) {
                return true;
            }
            int n = data.length;
            while (!(abort || downShut || downBytes == 0 || downBytes + n <= CAP)) {
                cv.awaitUninterruptibly();
            }
            if (abort || downShut) {
                return false;
            }
            if (n == 0) {
                return false;
            }
            down.addLast(data);
            downBytes += n;
            serviceLocked();
            return true;
        } finally {
            m.unlock();
        }
    }

    /** {@code readCb} (HttpTransfer.cpp:452-493). */
    private int readCb(byte[] buffer, int max) {
        m.lock();
        try {
            while (true) {
                if (abort || upShut) {
                    return CurlEasy.READ_ABORT;
                }
                if (upBytes > 0) {
                    break;
                }
                if (upCloseRequested) {
                    upEofSent = true;
                    serviceLocked();
                    return 0;
                }
                if (hasDeadline && !headersPosted) {
                    long left = deadline - java.lang.System.nanoTime();
                    if (left <= 0) {
                        timedOut = true;
                        return CurlEasy.READ_ABORT;
                    }
                    try {
                        cv.await(left, TimeUnit.NANOSECONDS);
                    } catch (InterruptedException e) {
                        Thread.currentThread().interrupt();
                        return CurlEasy.READ_ABORT;
                    }
                } else {
                    cv.awaitUninterruptibly();
                }
            }
            int copied = 0;
            while (copied < max && !up.isEmpty()) {
                UpChunk c = up.peekFirst();
                int take = Math.min(max - copied, c.bytes.length - c.off);
                java.lang.System.arraycopy(c.bytes, c.off, buffer, copied, take);
                c.off += take;
                copied += take;
                upBytes -= take;
                if (c.off == c.bytes.length) {
                    if (!c.acked) {
                        ChannelResult r = result(upChannel, c.token, ChannelResult.Op.WRITE);
                        r.written = c.bytes.length;
                        Channels.post(r);
                    }
                    up.pollFirst();
                }
            }
            serviceLocked();
            return copied;
        } finally {
            m.unlock();
        }
    }

    // ---------------------------------------------------------------------------------------------
    // The transfer thread
    // ---------------------------------------------------------------------------------------------

    /** {@code buildHeaderList}: Content-Type, the spec's headers, then chunked encoding and an empty Expect. */
    private List<String> headerList() {
        List<String> list = new ArrayList<>();
        if (spec.bodyKind != 0 && !spec.contentType.isEmpty()) {
            addHeader(list, "Content-Type", spec.contentType);
        }
        for (String[] h : spec.headers) {
            addHeader(list, h[0], h[1]);
        }
        if (spec.bodyKind == 2 && !spec.method.equals("HEAD")) {
            list.add("Transfer-Encoding: chunked");
            list.add("Expect:");
        }
        return list;
    }

    private static void addHeader(List<String> list, String name, String value) {
        if (name.isEmpty() || name.indexOf('\r') >= 0 || name.indexOf('\n') >= 0 || name.indexOf(':') >= 0) {
            return;
        }
        if (value.indexOf('\r') >= 0 || value.indexOf('\n') >= 0) {
            return;
        }
        list.add(value.isEmpty() ? name + ";" : name + ": " + value);
    }

    /** {@code configure} + {@code runTransfer} + {@code finishTransfer}. */
    private void run() {
        HeaderState hs = new HeaderState();
        CurlEasy e = new CurlEasy();
        e.url = spec.url;
        e.protocols = java.util.Set.of("http", "https");
        e.redirProtocols = java.util.Set.of("http", "https");
        e.followLocation = true;
        e.maxRedirs = MAX_REDIRS;
        e.bufferSize = CHUNK;
        e.headerFn = line -> headerCb(hs, ByteText.latin1(line));
        e.writeFn = data -> writeCb(hs, data);
        if (spec.timeoutMs > 0) {
            e.connectTimeoutMs = spec.timeoutMs;
        }
        String ca = ProxyEnv.getenv("CURL_CA_BUNDLE");
        if (ca != null && !ca.isEmpty()) {
            e.caInfo = ca;
        }
        String mth = spec.method;
        boolean hasBody = spec.bodyKind != 0;
        if (mth.equals("HEAD")) {
            e.noBody = true;
        } else if (hasBody || mth.equals("POST")) {
            if (spec.bodyKind == 2) {
                e.postStream = true;
                e.readFn = this::readCb;
            } else {
                e.postFields = spec.bytes;
            }
            if (!mth.equals("POST")) {
                e.customRequest = mth;
            }
        } else if (!mth.equals("GET") && !mth.isEmpty()) {
            e.customRequest = mth;
        }
        e.httpHeaders = headerList();
        e.stopCheck = () -> {
            m.lock();
            try {
                if (abort) {
                    return CurlCode.ABORTED_BY_CALLBACK;
                }
                if (hasDeadline && !headersPosted && java.lang.System.nanoTime() >= deadline) {
                    timedOut = true;
                    return CurlCode.OPERATION_TIMEDOUT;
                }
                return null;
            } finally {
                m.unlock();
            }
        };
        m.lock();
        try {
            easy = e;
            if (abort) {
                e.wakeup();
            }
        } finally {
            m.unlock();
        }
        CurlCode result = e.perform();
        m.lock();
        try {
            easy = null;
            if (timedOut && result != CurlCode.OK) {
                result = CurlCode.OPERATION_TIMEDOUT;
            }
        } finally {
            m.unlock();
        }
        finish(result, e.errorBuffer, e.responseCode, e.effectiveUrl, hs);
    }

    /** {@code finishTransfer} (HttpTransfer.cpp:591-632). */
    private void finish(CurlCode code, String errbuf, long status, String effUrl, HeaderState hs) {
        m.lock();
        try {
            finished = true;
            curlCode = code;
            if (code != CurlCode.OK) {
                String msg = errbuf != null && !errbuf.isEmpty() ? errbuf : code.text;
                errReason = "network error: " + msg;
            }
            if (!resolved) {
                resolved = true;
                Event ev = new Event();
                ev.token = token;
                if (code == CurlCode.OK && status > 0) {
                    headersPosted = true;
                    boolean ok2xx = status >= 200 && status < 300;
                    discardBody = spec.discardNon2xx && !ok2xx;
                    ev.kind = ok2xx ? GOOD_STATUS : BAD_STATUS;
                    ev.status = status;
                    if (hs != null && hs.status == status) {
                        ev.statusText = hs.statusText;
                        ev.headers = hs.headers;
                        hs.headers = new ArrayList<>();
                    }
                    ev.url = effUrl != null ? effUrl : spec.url;
                    ev.transfer = this;
                } else if (timedOut || code == CurlCode.OPERATION_TIMEDOUT) {
                    ev.kind = TIMEOUT;
                } else if (code == CurlCode.URL_MALFORMAT || code == CurlCode.UNSUPPORTED_PROTOCOL) {
                    ev.kind = BAD_URL;
                    ev.badUrl = spec.url;
                } else {
                    ev.kind = NETWORK_ERROR;
                }
                post(ev);
            }
            cv.signalAll();
            serviceLocked();
        } finally {
            m.unlock();
        }
    }

    // ---------------------------------------------------------------------------------------------
    // HttpTransferChannel
    // ---------------------------------------------------------------------------------------------

    /** Which side of a transfer a channel is over. */
    public enum Dir { UPLOAD, DOWNLOAD }

    /** {@code HttpTransferChannel} (HttpTransfer.cpp:824-912). Requests on the eco thread. */
    public static final class Channel extends ByteChannel {
        private final HttpTransfer t;
        private final Dir dir;
        private boolean closeRequested;

        /** The channel over side {@code dir} of {@code t}; its id goes into {@code t}. */
        public Channel(HttpTransfer t, Dir dir) {
            this.t = t;
            this.dir = dir;
            long myId = id();
            t.m.lock();
            try {
                if (dir == Dir.UPLOAD) {
                    t.upChannel = myId;
                } else {
                    t.downChannel = myId;
                }
            } finally {
                t.m.unlock();
            }
        }

        @Override
        public void requestRead(long token, int maxBytes) {
            t.m.lock();
            try {
                if (dir != Dir.DOWNLOAD) {
                    Channels.post(new ChannelResult(id(), token, ChannelResult.Op.READ, Errno.ENOTSUP));
                    return;
                }
                t.reads.addLast(new PendingRead(token, maxBytes));
                t.serviceLocked();
                t.cv.signalAll();
            } finally {
                t.m.unlock();
            }
        }

        @Override
        public void requestWrite(long token, byte[] bytes) {
            t.m.lock();
            try {
                if (dir != Dir.UPLOAD || t.upCloseRequested) {
                    Channels.post(new ChannelResult(id(), token, ChannelResult.Op.WRITE,
                            dir != Dir.UPLOAD ? Errno.ENOTSUP : Errno.ECANCELED));
                    return;
                }
                if (bytes.length == 0) {
                    ChannelResult r = new ChannelResult(id(), token, ChannelResult.Op.WRITE, 0);
                    boolean dead = t.finished || t.abort || t.upShut;
                    if (dead) {
                        r.err = Errno.ECANCELED;
                        r.reason = t.uploadFailure();
                    }
                    Channels.post(r);
                    return;
                }
                t.up.addLast(new UpChunk(bytes, token));
                t.upBytes += bytes.length;
                t.serviceLocked();
                t.cv.signalAll();
            } finally {
                t.m.unlock();
            }
        }

        @Override
        public void close(long token) {
            closeRequested = true;
            t.m.lock();
            try {
                if (dir == Dir.UPLOAD) {
                    if (!t.upCloseRequested) {
                        t.upCloseRequested = true;
                        t.upCloseToken = token;
                        t.serviceLocked();
                        t.cv.signalAll();
                        return;
                    }
                    Channels.post(new ChannelResult(id(), token, ChannelResult.Op.CLOSE, Errno.ECANCELED));
                    return;
                }
                t.downShut = true;
                t.serviceLocked();
                t.cv.signalAll();
                Channels.post(new ChannelResult(id(), token, ChannelResult.Op.CLOSE, 0));
            } finally {
                t.m.unlock();
            }
        }

        @Override
        public void shutdown() {
            closeRequested = true;
            t.m.lock();
            try {
                if (dir == Dir.UPLOAD) {
                    t.upShut = true;
                } else {
                    t.downShut = true;
                }
                if (!t.finished) {
                    t.abortLocked();
                } else {
                    t.serviceLocked();
                }
            } finally {
                t.m.unlock();
            }
        }

        /** The native destructor: a channel dropped without a close or shutdown shuts down. */
        @Override
        public void destroy() {
            if (!closeRequested) {
                shutdown();
            }
        }

        /** Origin "http", code "NETWORK" (HttpTransfer.hpp:216-223). */
        @Override
        public String encodeFailure(int err, String reason) {
            if (Reasons.isMarked(reason)) {
                return reason;
            }
            return Reasons.failure("http", "NETWORK", reason.isEmpty()
                    ? "network error: " + Errno.name(err != 0 ? err : Errno.EIO) : reason);
        }

        @Override
        public String failureOrigin() {
            return "http";
        }
    }
}
