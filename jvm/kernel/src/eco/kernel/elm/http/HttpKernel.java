package eco.kernel.elm.http;

import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.elm.bytes.Utf8;
import eco.kernel.io.httpclient.ByteText;
import eco.kernel.platform.EventLoop;
import eco.kernel.platform.Resume;
import eco.kernel.platform.Router;
import eco.kernel.platform.Task;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.NullCons;
import eco.runtime.Record;
import eco.runtime.Rt;
import eco.runtime.Tuple2;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;

/**
 * The elm/http kernel's machinery, a port of elm-kernel-cpp/src/http/HttpExports.cpp: the value shapes
 * the kernel builds and reads, the request binding that hands a request to {@link HttpService}, the
 * async-source drain that delivers progress ticks and finishes requests, and the tracking state of
 * {@code Http.track} and {@code Http.cancel} (trackers, spawn tickets, abort controls).
 *
 * <p>Everything here runs on the eco thread; the worker only ever sees plain data. Natively the tables
 * are guarded by a mutex for a GC root scanner; the JVM has none, so they are plain maps.
 */
public final class HttpKernel {
    private HttpKernel() {}

    // --- kernel-private shapes (HttpExports.cpp:67-85) ---------------------------------------------

    /** {@code BODY_EMPTY}, a constructor with no fields. */
    static final int BODY_EMPTY = 0;
    /** {@code BODY_PAIR}: a Body [content type, content], or a multipart Part [name, value]. */
    static final int BODY_PAIR = 1;
    /** {@code BODY_FORM}: [list of parts]. */
    static final int BODY_FORM = 2;
    /** {@code BODY_BLOB}: [bytes, mime]. */
    static final int BODY_BLOB = 3;
    /** {@code EXPECT_CTOR}: [type, toBody, toValue]. */
    static final int EXPECT_CTOR = 0;

    // Response ctors (Http.elm's declaration order).
    static final int RESP_BAD_URL = 0;
    static final int RESP_TIMEOUT = 1;
    static final int RESP_NETWORK = 2;
    static final int RESP_BAD_STATUS = 3;
    static final int RESP_GOOD_STATUS = 4;

    /** elm/core's reserved RBNode tag, and RBEmpty's, Red's and Black's tags. */
    static final int CTOR_DICT_RBNODE = 0xFFFF;
    static final int CTOR_DICT_RBEMPTY = 1;
    static final int DICT_RED = 0;
    static final int DICT_BLACK = 1;

    // Request record slots (HttpRequestLayout.hpp: all boxed, in name order).
    static final int REQ_ALLOW_COOKIES = 0;
    static final int REQ_BODY = 1;
    static final int REQ_EXPECT = 2;
    static final int REQ_HEADERS = 3;
    static final int REQ_METHOD = 4;
    static final int REQ_TIMEOUT = 5;
    static final int REQ_TRACKER = 6;
    static final int REQ_URL = 7;

    static final int PROGRESS_SENDING = 0;
    static final int PROGRESS_RECEIVING = 1;

    /** The multipart boundary (HttpExports.cpp:657). */
    static final String BOUNDARY = "EcoBoundary7MA4YWxkTrZu0gW";

    // --- tracking state (HttpExports.cpp:118-160) ---------------------------------------------------

    /** A tracked request in flight. */
    private static final class TrackedReq {
        final Object router;
        /** The tracker as UTF-8 bytes (the native key), and the Elm String itself. */
        final String tracker;
        final Object trackerValue;
        boolean cancelled;

        TrackedReq(Object router, String tracker, Object trackerValue) {
            this.router = router;
            this.tracker = tracker;
            this.trackerValue = trackerValue;
        }
    }

    /** A request's continuation bundle (BUNDLE_CTOR): parked under a hold while in flight. */
    private record Bundle(Resume resume, Object resultToTask, Object toBody, Object toValue, String type) {}

    private static final Map<Long, TrackedReq> tracked = new HashMap<>();
    private static final Map<String, Long> trackerToken = new HashMap<>();
    private static final Map<Long, HttpService.RequestControl> controls = new HashMap<>();
    private static long nextTicket = 1;
    private static final Map<String, Long> unboundTicket = new HashMap<>();
    private static final Set<Long> cancelledTickets = new HashSet<>();
    private static final Set<Long> supersededTickets = new HashSet<>();
    /** {@code Scheduler::parkResume}'s parked bundles and their holds, by token. */
    private static final Map<Long, Bundle> pending = new HashMap<>();
    private static final Map<Long, EventLoop.Hold> holds = new HashMap<>();
    private static long nextToken = 1;
    private static boolean sourceRegistered;

    /**
     * Forgets every table and the async-source registration (self-tests that reset the event loop,
     * native {@code httpSyncHeapGeneration} on a heap reset): requests still in flight are told to abort
     * and their results are dropped.
     */
    public static void resetForTests() {
        for (HttpService.RequestControl c : controls.values()) {
            c.abort();
        }
        tracked.clear();
        trackerToken.clear();
        controls.clear();
        unboundTicket.clear();
        cancelledTickets.clear();
        supersededTickets.clear();
        pending.clear();
        holds.clear();
        sourceRegistered = false;
        HttpService.clearQueues();
    }

    /** {@code httpEnsureRegistered}: the async source whose drain is {@link #drain}, once per event loop. */
    private static void ensureRegistered() {
        if (!sourceRegistered) {
            sourceRegistered = true;
            EventLoop.registerAsyncSource(HttpKernel::drain,
                    () -> HttpService.hasReadyResults() || HttpService.hasProgress());
        }
    }

    private static long parkResume(Bundle b) {
        long token = nextToken++;
        pending.put(token, b);
        holds.put(token, EventLoop.acquireHold(EventLoop.HoldKind.TASK, "Http.request"));
        return token;
    }

    private static Bundle takePendingResume(long token) {
        return pending.remove(token);
    }

    private static void releaseHold(long token) {
        EventLoop.Hold h = holds.remove(token);
        if (h != null) {
            h.release();
        }
    }

    /** {@code httpAbort}: true when request {@code token} was claimed while still queued. */
    private static boolean abort(long token) {
        HttpService.RequestControl c = controls.get(token);
        if (c == null || !c.abort()) {
            return false;
        }
        controls.remove(token);
        return true;
    }

    private static void registerTracked(long token, Object router, String tracker, Object trackerValue,
            boolean claimTracker) {
        tracked.put(token, new TrackedReq(router, tracker, trackerValue));
        if (claimTracker) {
            trackerToken.put(tracker, token);
        }
    }

    /** {@code httpClearTracked}: ends the tracking of {@code token}; whether it had been cancelled. */
    private static boolean clearTracked(long token) {
        TrackedReq tr = tracked.remove(token);
        if (tr == null) {
            return false;
        }
        Long named = trackerToken.get(tr.tracker);
        if (named != null && named == token) {
            trackerToken.remove(tr.tracker);
        }
        return tr.cancelled;
    }

    // --- values -------------------------------------------------------------------------------------

    /** The reason phrase table (HttpExports.cpp:224-239). */
    static String reasonPhrase(long code) {
        return switch ((int) code) {
            case 200 -> "OK";
            case 201 -> "Created";
            case 204 -> "No Content";
            case 301 -> "Moved Permanently";
            case 302 -> "Found";
            case 400 -> "Bad Request";
            case 401 -> "Unauthorized";
            case 403 -> "Forbidden";
            case 404 -> "Not Found";
            case 500 -> "Internal Server Error";
            case 503 -> "Service Unavailable";
            default -> "";
        };
    }

    /** An Elm String from a UTF-8 byte string, decoded as {@code allocStringFromUTF8}. */
    static Object elmText(String byteString) {
        return Rt.fromJavaString(ByteText.toText(byteString));
    }

    /** {@code elmStringToUTF8}: an Elm String as a UTF-8 byte string. */
    static String utf8(Object elmString) {
        return ByteText.fromText(Rt.str(elmString));
    }

    /**
     * {@code buildHeadersDict} (HttpExports.cpp:241-300): an elm/core Dict, last duplicate winning,
     * keys in byte order, a balanced valid red-black tree (deepest level Red unless it is the root's).
     */
    static Object buildHeadersDict(List<String[]> hdrs) {
        TreeMap<String, String> sorted = new TreeMap<>();
        for (String[] kv : hdrs) {
            sorted.put(kv[0], kv[1]);
        }
        String[] keys = sorted.keySet().toArray(new String[0]);
        String[] values = sorted.values().toArray(new String[0]);
        int height = 0;
        for (int n = keys.length; n > 0; n /= 2) {
            height++;
        }
        return buildTree(keys, values, 0, keys.length, 1, height);
    }

    private static Object buildTree(String[] keys, String[] values, int lo, int hi, int depth, int height) {
        if (lo >= hi) {
            return NullCons.of(CTOR_DICT_RBEMPTY);
        }
        int mid = lo + (hi - lo) / 2;
        Object left = buildTree(keys, values, lo, mid, depth + 1, height);
        Object right = buildTree(keys, values, mid + 1, hi, depth + 1, height);
        boolean red = depth == height && depth > 1;
        return new Custom(CTOR_DICT_RBNODE, new Object[] {
            NullCons.of(red ? DICT_RED : DICT_BLACK), elmText(keys[mid]), elmText(values[mid]), left, right});
    }

    /** {@code buildMetadata}: {@code {statusCode, headers, statusText, url}} in layout order. */
    static Object buildMetadata(HttpService.Result r) {
        Object headers = buildHeadersDict(r.headers);
        Object statusText = elmText(r.statusText.isEmpty() ? reasonPhrase(r.status) : r.statusText);
        Object url = elmText(r.finalUrl);
        return new Record(new Object[] {r.status, headers, statusText, url});
    }

    /** {@code buildResponse} (HttpExports.cpp:330-361). */
    static Object buildResponse(HttpService.Result r, Object body) {
        switch (r.error) {
            case TIMEOUT:
                return NullCons.of(RESP_TIMEOUT);
            case NETWORK_ERROR:
                return NullCons.of(RESP_NETWORK);
            case BAD_URL:
                return new Custom(RESP_BAD_URL, new Object[] {elmText(r.finalUrl)});
            default:
                break;
        }
        Object md = buildMetadata(r);
        boolean good = r.status >= 200 && r.status < 300;
        return new Custom(good ? RESP_GOOD_STATUS : RESP_BAD_STATUS, new Object[] {md, body});
    }

    /** {@code buildProgress} (HttpExports.cpp:430-458). */
    static Object buildProgress(boolean isUpload, long now, long total) {
        if (isUpload) {
            return new Custom(PROGRESS_SENDING, new Object[] {new Record(new Object[] {now, total})});
        }
        Object size = total > 0 ? new Custom(0, new Object[] {total}) : Empty.INSTANCE;
        return new Custom(PROGRESS_RECEIVING, new Object[] {new Record(new Object[] {now, size})});
    }

    // --- drain (HttpExports.cpp:460-560) -----------------------------------------------------------

    /**
     * {@code httpDrainProgress}: every queued tick of a tracked request not cancelled goes to its
     * manager as the self-message {@code (tracker, progress)}, each followed by a drain of the run queue.
     */
    private static void drainProgress() {
        HttpService.Progress ev;
        while ((ev = HttpService.tryPopProgress()) != null) {
            TrackedReq tr = tracked.get(ev.token());
            if (tr == null || tr.cancelled) {
                continue;
            }
            Object progress = buildProgress(ev.isUpload(), ev.now(), ev.total());
            Object selfMsg = new Tuple2(tr.trackerValue, progress);
            if (tr.router instanceof Router router) {
                router.sendToSelf(selfMsg);
            }
            EventLoop.drain();
        }
    }

    /** {@code httpDrain}: progress first, then every finished request. */
    static void drain() {
        drainProgress();
        HttpService.Result r;
        while ((r = HttpService.tryPopResult()) != null) {
            boolean cancelled = clearTracked(r.token);
            controls.remove(r.token);
            Bundle b = takePendingResume(r.token);
            if (b == null || cancelled) {
                releaseHold(r.token);
                continue;
            }
            Object rawBody = b.type().equals("arraybuffer") ? ElmBytes.wrap(r.body) : Rt.fromJavaString(ByteText.decode(r.body));
            Object body = Closure.apply1(b.toBody(), rawBody);
            Object response = buildResponse(r, body);
            Object value = Closure.apply1(b.toValue(), response);
            Object resultTask = Closure.apply1(b.resultToTask(), value);
            b.resume().resume((Task) resultTask);
            releaseHold(r.token);
        }
    }

    // --- extraction (HttpExports.cpp:585-700) ------------------------------------------------------

    /** What the binding reads from a Request record. */
    private static final class Extracted {
        final HttpService.Request pod = new HttpService.Request();
        String type;
        Object toBody;
        Object toValue;
        String tracker;
        Object trackerValue;
        boolean ok;
    }

    /**
     * The bytes of a body or part value: a String's UTF-8, a Bytes value's bytes, "" for anything else
     * (a File never reaches a native program). Empty is both the empty String and the empty Bytes.
     */
    private static byte[] bodyBytes(Object content) {
        if (content instanceof ElmBytes) {
            return ElmBytes.toByteArray(content);
        }
        if (content instanceof String s) {
            byte[] out = new byte[(int) Utf8.width(s)];
            Utf8.encodeInto(s, out, 0);
            return out;
        }
        return new byte[0];
    }

    private static Extracted extract(Object requestValue) {
        Extracted out = new Extracted();
        if (!(requestValue instanceof Record rec)) {
            return out;
        }
        Object[] req = rec.fields;
        out.pod.method = utf8(req[REQ_METHOD]);
        out.pod.url = utf8(req[REQ_URL]);
        for (Object l = req[REQ_HEADERS]; l instanceof Cons c; l = c.tail) {
            if (c.head instanceof Custom hdr) {
                out.pod.headers.add(new String[] {utf8(hdr.fields[0]), utf8(hdr.fields[1])});
            }
        }
        if (req[REQ_BODY] instanceof Custom body && body.tag == BODY_PAIR) {
            out.pod.contentType = utf8(body.fields[0]);
            Object content = body.fields[1];
            if (content instanceof Custom form && form.tag == BODY_FORM) {
                java.io.ByteArrayOutputStream mp = new java.io.ByteArrayOutputStream();
                for (Object l = form.fields[0]; l instanceof Cons c; l = c.tail) {
                    if (!(c.head instanceof Custom part)) {
                        continue;
                    }
                    String key = utf8(part.fields[0]);
                    Object value = part.fields[1];
                    write(mp, "--" + BOUNDARY + "\r\n");
                    if (value instanceof Custom blob && blob.tag == BODY_BLOB) {
                        String mime = utf8(blob.fields[1]);
                        write(mp, "Content-Disposition: form-data; name=\"" + key + "\"; filename=\"blob\"\r\n");
                        write(mp, "Content-Type: " + (mime.isEmpty() ? "application/octet-stream" : mime) + "\r\n\r\n");
                        mp.writeBytes(bodyBytes(blob.fields[0]));
                        write(mp, "\r\n");
                    } else {
                        write(mp, "Content-Disposition: form-data; name=\"" + key + "\"\r\n\r\n");
                        mp.writeBytes(bodyBytes(value));
                        write(mp, "\r\n");
                    }
                }
                write(mp, "--" + BOUNDARY + "--\r\n");
                out.pod.body = mp.toByteArray();
                out.pod.contentType = "multipart/form-data; boundary=" + BOUNDARY;
            } else {
                out.pod.body = bodyBytes(content);
            }
        }
        if (req[REQ_TIMEOUT] instanceof Custom just) {
            out.pod.timeoutMs = (long) ((Double) just.fields[0]).doubleValue();
        }
        if (req[REQ_TRACKER] instanceof Custom just) {
            out.trackerValue = just.fields[0];
            out.tracker = utf8(out.trackerValue);
        }
        if (!(req[REQ_EXPECT] instanceof Custom expect)) {
            return out;
        }
        out.type = Rt.str(expect.fields[0]);
        out.toBody = expect.fields[1];
        out.toValue = expect.fields[2];
        out.ok = true;
        return out;
    }

    /** Writes the byte string {@code s}. */
    private static void write(java.io.ByteArrayOutputStream out, String s) {
        out.writeBytes(ByteText.bytes(s));
    }

    // --- binding, kill, cancel (HttpExports.cpp:702-846) -------------------------------------------

    /** {@code httpKillEval}: the task never resumes; its hold goes now if it was claimed while queued. */
    private static void kill(long token) {
        takePendingResume(token);
        clearTracked(token);
        if (abort(token)) {
            releaseHold(token);
        }
    }

    /** {@code httpBindingEval}: starts one request each time the Task is stepped. */
    private static Runnable bind(Object request, Object resultToTask, Object router, long ticket, Resume resume) {
        boolean claimTracker = true;
        if (ticket != 0) {
            boolean cancelled = cancelledTickets.remove(ticket);
            claimTracker = !supersededTickets.remove(ticket);
            unboundTicket.values().remove(ticket);
            if (cancelled) {
                return null;
            }
        }
        Extracted ex = extract(request);
        if (!ex.ok) {
            return null;
        }
        long token = parkResume(new Bundle(resume, resultToTask, ex.toBody, ex.toValue, ex.type));
        if (ex.tracker != null) {
            registerTracked(token, router, ex.tracker, ex.trackerValue, claimTracker);
        }
        ex.pod.token = token;
        ex.pod.control = new HttpService.RequestControl();
        controls.put(token, ex.pod.control);
        HttpService.submit(ex.pod);
        return () -> kill(token);
    }

    /** {@code httpMakeTask}: the Task that sends {@code request} when run. */
    static Task makeTask(Object router, Object resultToTask, Object request, long ticket) {
        ensureRegistered();
        return Task.binding(resume -> bind(request, resultToTask, router, ticket, resume));
    }

    /**
     * {@code Eco_Http_toTaskForSpawn}: the Task of a request the Http manager is about to spawn; a
     * tracked one ({@code tracker} non-null, a byte string) takes a spawn ticket, superseding an
     * unbound ticket of the same tracker.
     */
    static Task toTaskForSpawn(Object router, Object resultToTask, Object request, String tracker) {
        long ticket = 0;
        if (tracker != null) {
            ticket = nextTicket++;
            Long old = unboundTicket.put(tracker, ticket);
            if (old != null) {
                supersededTickets.add(old);
            }
        }
        return makeTask(router, resultToTask, request, ticket);
    }

    /**
     * {@code Eco_Http_cancelTracker}: withdraws the latest request issued with {@code tracker} (a byte
     * string), if still in flight.
     */
    static void cancelTracker(String tracker) {
        Long ticket = unboundTicket.remove(tracker);
        if (ticket != null) {
            cancelledTickets.add(ticket);
            trackerToken.remove(tracker);
            return;
        }
        Long token = trackerToken.get(tracker);
        if (token == null) {
            return;
        }
        TrackedReq tr = tracked.get(token);
        if (tr == null) {
            return;
        }
        tr.cancelled = true;
        if (abort(token)) {
            takePendingResume(token);
            clearTracked(token);
            releaseHold(token);
        }
    }

    // --- small kernels ------------------------------------------------------------------------------

    /** {@code Elm_Kernel_Http_toTask}: {@link #makeTask} with no spawn ticket. */
    public static Object makeTaskForElm(Object router, Object resultToTask, Object request) {
        return makeTask(router, resultToTask, request, 0);
    }

    /** {@code Elm_Kernel_Http_mapExpect}. */
    public static Object mapExpectForElm(Object f, Object expectValue) {
        return mapExpect(f, expectValue);
    }

    /** {@code mapExpect}: the expect with {@code f} applied after its {@code toValue}. */
    static Object mapExpect(Object f, Object expectValue) {
        if (!(expectValue instanceof Custom e)) {
            return expectValue;
        }
        Object oldTv = e.fields[2];
        Object composed = Closure.ofFn1(v -> Closure.apply1(f, Closure.apply1(oldTv, v)));
        return new Custom(EXPECT_CTOR, new Object[] {e.fields[0], e.fields[1], composed});
    }

    /** An Elm list of {@code xs}. */
    static Object list(List<Object> xs) {
        Object l = Empty.INSTANCE;
        for (int i = xs.size() - 1; i >= 0; i--) {
            l = new Cons(xs.get(i), l);
        }
        return l;
    }

    /** The elements of an Elm list. */
    static List<Object> elements(Object l) {
        List<Object> out = new ArrayList<>();
        for (Object x = l; x instanceof Cons c; x = c.tail) {
            out.add(c.head);
        }
        return out;
    }
}
