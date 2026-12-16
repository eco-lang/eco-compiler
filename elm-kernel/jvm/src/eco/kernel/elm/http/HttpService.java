package eco.kernel.elm.http;

import eco.kernel.system.io.httpclient.ByteText;
import eco.kernel.system.io.httpclient.CurlCode;
import eco.kernel.system.io.httpclient.CurlEasy;
import eco.kernel.system.io.httpclient.ProxyEnv;
import eco.runtime.platform.EventLoop;
import java.io.ByteArrayOutputStream;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * The elm/http transfer service, a port of {@code Elm::Platform::HttpService}
 * (runtime/src/platform/HttpService.hpp and .cpp): one worker thread that performs requests one at a
 * time, in submission order, with {@link CurlEasy} standing in for libcurl, and hands back plain data
 * (a {@link Result} per request and {@link Progress} ticks), each tagged with the submitter's token.
 * Nothing here touches an Elm value; after queueing a result or a tick the worker wakes the event loop
 * ({@code notifyWorkAvailableFromAsync}). The native eco lane has no user on the JVM and is not ported.
 */
final class HttpService {
    private HttpService() {}

    /**
     * {@code HttpService::RequestControl} (HttpService.hpp:68-86): Queued, Running, AbortRequested,
     * Aborted, shared by the submitter and the worker.
     */
    static final class RequestControl {
        static final int QUEUED = 0;
        static final int RUNNING = 1;
        static final int ABORT_REQUESTED = 2;
        static final int ABORTED = 3;
        final AtomicInteger state = new AtomicInteger(QUEUED);

        /** Asks for an abort; true when the request was claimed while still queued (no result will come). */
        boolean abort() {
            if (state.compareAndSet(QUEUED, ABORTED)) {
                return true;
            }
            state.compareAndSet(RUNNING, ABORT_REQUESTED);
            return false;
        }
    }

    /** {@code HttpService::Request}: byte strings ({@link ByteText}) for the text, the body as bytes. */
    static final class Request {
        long token;
        String method = "";
        String url = "";
        final List<String[]> headers = new ArrayList<>();
        byte[] body = new byte[0];
        String contentType = "";
        long timeoutMs;
        String caInfo = "";
        boolean verifyPeer = true;
        RequestControl control;
    }

    /** {@code HttpService::ErrorKind}. */
    enum ErrorKind { OK, TIMEOUT, NETWORK_ERROR, BAD_URL }

    /** {@code HttpService::Result}: header names lower-cased, every response's headers in order. */
    static final class Result {
        long token;
        ErrorKind error = ErrorKind.OK;
        long status;
        String statusText = "";
        String finalUrl = "";
        final List<String[]> headers = new ArrayList<>();
        byte[] body = new byte[0];
    }

    /** {@code HttpService::Progress}. */
    record Progress(long token, boolean isUpload, long now, long total) {}

    private static final LinkedBlockingQueue<Request> requests = new LinkedBlockingQueue<>();
    private static final ArrayDeque<Result> results = new ArrayDeque<>();
    private static final ArrayDeque<Progress> progress = new ArrayDeque<>();
    private static Thread worker;

    /** {@code HttpService::submit}: queues {@code req}, starting the worker on first use. Any thread. */
    static void submit(Request req) {
        synchronized (HttpService.class) {
            if (worker == null) {
                worker = Thread.ofPlatform().daemon().name("eco-http").start(HttpService::workerLoop);
            }
        }
        requests.add(req);
    }

    static Result tryPopResult() {
        synchronized (results) {
            return results.pollFirst();
        }
    }

    static boolean hasReadyResults() {
        synchronized (results) {
            return !results.isEmpty();
        }
    }

    static Progress tryPopProgress() {
        synchronized (progress) {
            return progress.pollFirst();
        }
    }

    static boolean hasProgress() {
        synchronized (progress) {
            return !progress.isEmpty();
        }
    }

    /** Drops every queued result and tick (self-tests; the native reset voids them at the drain). */
    static void clearQueues() {
        synchronized (results) {
            results.clear();
        }
        synchronized (progress) {
            progress.clear();
        }
    }

    private static void pushProgress(Progress p) {
        synchronized (progress) {
            progress.addLast(p);
        }
        EventLoop.wake();
    }

    /** {@code HttpService::isHttpToken} (RFC 9110 token: letters, digits and {@code !#$%&'*+-.^_`|~}). */
    static boolean isHttpToken(String method) {
        if (method.isEmpty()) {
            return false;
        }
        for (int i = 0; i < method.length(); i++) {
            char c = method.charAt(i);
            boolean alnum = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
            if (!alnum && (c == 0 || "!#$%&'*+-.^_`|~".indexOf(c) < 0)) {
                return false;
            }
        }
        return true;
    }

    /** {@code HttpService::workerLoop}: forever, one request at a time. */
    private static void workerLoop() {
        while (true) {
            Request req;
            try {
                req = requests.take();
            } catch (InterruptedException e) {
                continue;
            }
            if (req.control != null && !req.control.state.compareAndSet(RequestControl.QUEUED, RequestControl.RUNNING)) {
                continue; // aborted while queued: nothing is posted
            }
            Result r;
            try {
                r = perform(req);
            } catch (RuntimeException e) {
                r = new Result();
                r.token = req.token;
                r.error = ErrorKind.NETWORK_ERROR;
            }
            synchronized (results) {
                results.addLast(r);
            }
            EventLoop.wake();
        }
    }

    /** {@code HttpService::perform} (HttpService.cpp:200-340). */
    static Result perform(Request req) {
        Result result = new Result();
        result.token = req.token;
        if (!isHttpToken(req.method)) {
            result.error = ErrorKind.BAD_URL;
            result.finalUrl = req.url;
            return result;
        }
        CurlEasy curl = new CurlEasy();
        ByteArrayOutputStream body = new ByteArrayOutputStream();
        List<String[]> headers = new ArrayList<>();
        curl.url = req.url;
        curl.writeFn = data -> {
            body.writeBytes(data);
            return true;
        };
        curl.headerFn = line -> {
            headerCb(ByteText.latin1(line), headers);
            return true;
        };
        curl.followLocation = true;
        curl.acceptEncoding = "";
        long[] lastDl = {-1};
        long[] lastUl = {-1};
        RequestControl control = req.control;
        curl.progressFn = (dltotal, dlnow, ultotal, ulnow) -> {
            if (control != null && control.state.get() == RequestControl.ABORT_REQUESTED) {
                return true;
            }
            if ((ultotal > 0 || ulnow > 0) && ulnow != lastUl[0]) {
                lastUl[0] = ulnow;
                pushProgress(new Progress(req.token, true, Math.max(ulnow, 0), Math.max(ultotal, 0)));
            }
            if ((dltotal > 0 || dlnow > 0) && dlnow != lastDl[0]) {
                lastDl[0] = dlnow;
                pushProgress(new Progress(req.token, false, Math.max(dlnow, 0), Math.max(dltotal, 0)));
            }
            return false;
        };
        if (req.timeoutMs > 0) {
            curl.timeoutMs = req.timeoutMs;
        }
        curl.verifyPeer = req.verifyPeer;
        curl.verifyHost = req.verifyPeer;
        String caInfo = req.caInfo;
        if (caInfo.isEmpty()) {
            String env = ProxyEnv.getenv("CURL_CA_BUNDLE");
            if (env != null) {
                caInfo = env;
            }
        }
        if (!caInfo.isEmpty()) {
            curl.caInfo = caInfo;
        }
        // A body makes libcurl POST unless a custom method is set; a custom method is set unless GET.
        if (!req.method.equals("GET")) {
            curl.customRequest = req.method;
        }
        if (req.body.length > 0) {
            curl.postFields = req.body;
        } else if (req.method.equals("POST") || req.method.equals("PUT") || req.method.equals("PATCH")) {
            curl.postFields = new byte[0];
        }
        List<String> lines = new ArrayList<>();
        if (!req.contentType.isEmpty()) {
            lines.add("Content-Type: " + req.contentType);
        }
        for (String[] h : req.headers) {
            lines.add(h[0] + ": " + h[1]);
        }
        curl.httpHeaders = lines;

        CurlCode res = curl.perform();
        long status = curl.responseCode;
        String eff = curl.effectiveUrl;
        if (res == CurlCode.OK) {
            result.error = ErrorKind.OK;
            result.status = status;
            result.finalUrl = eff != null ? eff : req.url;
            result.headers.addAll(headers);
            result.body = body.toByteArray();
        } else if (res == CurlCode.OPERATION_TIMEDOUT) {
            result.error = ErrorKind.TIMEOUT;
        } else if (res == CurlCode.URL_MALFORMAT || (res == CurlCode.UNSUPPORTED_PROTOCOL && status == 0)) {
            result.error = ErrorKind.BAD_URL;
            result.finalUrl = req.url;
        } else {
            result.error = ErrorKind.NETWORK_ERROR;
        }
        return result;
    }

    /**
     * {@code headerCb} (HttpService.cpp:153-178): status lines and blank lines skipped, a line without a
     * colon skipped, the name lower-cased (ASCII), the value without leading blanks and line ending.
     * Never reset, so a redirected request keeps the headers of every response.
     */
    private static void headerCb(String line, List<String[]> acc) {
        if (line.startsWith("HTTP/") || line.equals("\r\n") || line.equals("\n")) {
            return;
        }
        int colon = line.indexOf(':');
        if (colon < 0) {
            return;
        }
        String name = line.substring(0, colon);
        String value = line.substring(colon + 1);
        int b = 0;
        while (b < value.length() && (value.charAt(b) == ' ' || value.charAt(b) == '\t')) {
            b++;
        }
        int e = value.length();
        while (e > b && (value.charAt(e - 1) == '\r' || value.charAt(e - 1) == '\n')) {
            e--;
        }
        StringBuilder lower = new StringBuilder(name.length());
        for (int i = 0; i < name.length(); i++) {
            char c = name.charAt(i);
            lower.append(c >= 'A' && c <= 'Z' ? (char) (c + 32) : c);
        }
        acc.add(new String[] {lower.toString(), value.substring(b, e)});
    }
}
