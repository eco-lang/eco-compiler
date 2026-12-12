package eco.kernel.eco;

import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.io.httpclient.ByteText;
import eco.kernel.io.httpclient.HttpTransfer;
import eco.kernel.io.stream.Streams;
import eco.kernel.platform.EventLoop;
import eco.kernel.platform.Resume;
import eco.kernel.platform.Task;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * eco/system's {@code Http.Stream} kernel ({@code Eco_Kernel_HttpStream_*}), a port of
 * system-kernel-cpp/src/eco-system/HttpStream/HttpStream.cpp and HttpStreamExports.cpp: the Elm-facing
 * half of a streaming request. It reads the Elm request into a {@link HttpTransfer.Spec}, starts the
 * transfer (HttpTransfer.cpp, ported in {@link HttpTransfer} on the elm/http client,
 * {@link eco.kernel.io.httpclient.CurlEasy}), pipes a stream body into the transfer's upload side, and
 * turns the transfer's one answering event into the task's result, with a new Readable over the
 * download side for a response. The task never fails: every outcome is a success whose first field is
 * the outcome number.
 */
public final class HttpStream {
    private HttpStream() {}

    /** Parked resumes and their holds, by token ({@code Scheduler::parkResume}). Eco thread. */
    private static final Map<Long, Resume> pending = new HashMap<>();
    private static final Map<Long, EventLoop.Hold> holds = new HashMap<>();
    private static long nextToken = 1;
    private static boolean sourceRegistered;

    /** Forgets the parked tasks and the drain registration (self-tests, after {@code EventLoop.reset}). */
    public static void resetForTests() {
        pending.clear();
        holds.clear();
        sourceRegistered = false;
        HttpTransfer.clearEvents();
    }

    /**
     * {@code send : ( String, String, Int ) -> List Http.Header -> ( Int, String, ( Bytes, Int ) ) -> Bool
     * -> Task Never ( Int, String, ( ( Int, String, String ), List ( String, String ), Int ) )}
     * ({@code Eco_Kernel_HttpStream_send}, HttpStreamExports.cpp:21-34): the request is made each time
     * the Task runs.
     */
    public static Object send(Object request, Object headers, Object body, Object discard) {
        return Task.binding(resume -> sendBody(request, headers, body, discard, resume));
    }

    private static long longOf(Object v) {
        return ((Long) v).longValue();
    }

    /** {@code decodeSend}: the payload as plain data; the stream id of a stream body, else -1. */
    private static long decode(Object request, Object headers, Object body, Object discard, HttpTransfer.Spec spec) {
        Tuple3 req = (Tuple3) request;
        spec.method = ByteText.fromText(Rt.str(req.get(0)));
        spec.url = ByteText.fromText(Rt.str(req.get(1)));
        spec.timeoutMs = longOf(req.get(2));
        if (spec.timeoutMs < 0) {
            spec.timeoutMs = 0;
        }
        for (Object l = headers; l instanceof Cons c; l = c.tail()) {
            Custom h = (Custom) c.head();
            spec.headers.add(new String[] {ByteText.fromText(Rt.str(h.get(0))), ByteText.fromText(Rt.str(h.get(1)))});
        }
        Tuple3 b = (Tuple3) body;
        spec.bodyKind = (int) longOf(b.get(0));
        spec.contentType = ByteText.fromText(Rt.str(b.get(1)));
        Tuple2 inner = (Tuple2) b.get(2);
        long streamId = longOf(inner.get(1));
        if (spec.bodyKind == 1) {
            spec.bytes = ElmBytes.toByteArray(inner.get(0));
        }
        if (spec.bodyKind != 2) {
            streamId = -1;
        }
        spec.discardNon2xx = discard == Boolean.TRUE;
        return streamId;
    }

    /** {@code buildResult}: {@code ( kind, badUrl, ( ( status, statusText, url ), headers, streamId ) )}. */
    private static Object buildResult(HttpTransfer.Event ev, long streamId) {
        Object meta = Shapes.tuple3(ev.status, text(ev.statusText), text(ev.url));
        Object hs = Empty.INSTANCE;
        List<String[]> list = ev.headers;
        for (int i = list.size() - 1; i >= 0; i--) {
            hs = Shapes.cons(Shapes.tuple2(text(list.get(i)[0]), text(list.get(i)[1])), hs);
        }
        Object mid = Shapes.tuple3(meta, hs, streamId);
        return Shapes.tuple3((long) ev.kind, text(ev.badUrl), mid);
    }

    /** A received byte string as an Elm String ({@code allocStringFromUTF8}). */
    private static Object text(String byteString) {
        return Rt.fromJavaString(ByteText.toText(byteString));
    }

    private static void resumeWith(Resume resume, HttpTransfer.Event ev, long streamId) {
        resume.resume(Task.succeed(buildResult(ev, streamId)));
    }

    private static void releaseHold(long token) {
        EventLoop.Hold h = holds.remove(token);
        if (h != null) {
            h.release();
        }
    }

    /**
     * {@code httpStreamDrain}: each event releases its task's hold and resumes the task, a response first
     * getting a Readable over the download side; an event whose task was killed aborts its transfer. The
     * run queue is drained afterwards if any task was resumed.
     */
    private static void drain() {
        boolean resumed = false;
        HttpTransfer.Event ev;
        while ((ev = HttpTransfer.tryPop()) != null) {
            try {
                Resume resume = pending.remove(ev.token);
                if (resume == null) {
                    if (ev.transfer != null) {
                        HttpTransfer.abort(ev.transfer);
                    }
                    continue;
                }
                long streamId = -1;
                boolean hasBody = ev.kind == HttpTransfer.GOOD_STATUS || ev.kind == HttpTransfer.BAD_STATUS;
                if (hasBody && ev.transfer == null) {
                    ev.kind = HttpTransfer.NETWORK_ERROR;
                    hasBody = false;
                }
                if (hasBody) {
                    streamId = Streams.createChannelSource(new HttpTransfer.Channel(ev.transfer, HttpTransfer.Dir.DOWNLOAD));
                }
                resumeWith(resume, ev, streamId);
                resumed = true;
            } finally {
                releaseHold(ev.token);
            }
        }
        if (resumed) {
            EventLoop.drain();
        }
    }

    /** {@code httpStreamSendBody} (HttpStream.cpp:236-279). */
    private static Runnable sendBody(Object request, Object headers, Object body, Object discard, Resume resume) {
        HttpTransfer.Spec spec = new HttpTransfer.Spec();
        long streamId = decode(request, headers, body, discard, spec);
        if (!sourceRegistered) {
            sourceRegistered = true;
            EventLoop.registerAsyncSource(HttpStream::drain, HttpTransfer::ready);
        }
        if (!isHttpToken(spec.method)) {
            HttpTransfer.Event ev = new HttpTransfer.Event();
            ev.kind = HttpTransfer.BAD_URL;
            ev.badUrl = spec.url;
            resumeWith(resume, ev, -1);
            return null;
        }
        boolean stream = spec.bodyKind == 2;
        HttpTransfer transfer = new HttpTransfer(spec);
        if (stream) {
            // Natively the Readable's read lock is checked first (streamReadLocked) and the sink is made
            // after the hold is taken; Streams exposes no read-lock query, so the pipe's own refusal (it
            // refuses exactly a read-locked source) is the check, made before the hold is taken.
            long sink = Streams.createChannelSink(new HttpTransfer.Channel(transfer, HttpTransfer.Dir.UPLOAD));
            if (!Streams.pipeStreams(streamId, sink)) {
                Streams.discardWritable(sink);
                HttpTransfer.Event ev = new HttpTransfer.Event();
                ev.kind = HttpTransfer.NETWORK_ERROR;
                resumeWith(resume, ev, -1);
                return null;
            }
        }
        long token = nextToken++;
        pending.put(token, resume);
        holds.put(token, EventLoop.acquireHold(EventLoop.HoldKind.TASK, "Http.Stream.send"));
        HttpTransfer.start(transfer, token);
        return () -> {
            pending.remove(token);
            if (HttpTransfer.cancel(token)) {
                releaseHold(token);
            }
        };
    }

    /** {@code HttpService::isHttpToken}. */
    private static boolean isHttpToken(String method) {
        if (method.isEmpty()) {
            return false;
        }
        for (int i = 0; i < method.length(); i++) {
            char c = method.charAt(i);
            boolean alnum = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
            if (!alnum && "!#$%&'*+-.^_`|~".indexOf(c) < 0) {
                return false;
            }
        }
        return true;
    }
}
