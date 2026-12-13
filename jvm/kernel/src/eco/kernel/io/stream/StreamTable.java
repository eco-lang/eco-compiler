package eco.kernel.io.stream;

import eco.kernel.io.Errno;
import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.elm.bytes.Utf8;
import eco.kernel.platform.EventLoop;
import eco.kernel.platform.Resume;
import eco.kernel.platform.KSlot;
import eco.kernel.platform.Task;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import eco.runtime.LongDeque;
import eco.runtime.LongLongMap;
import eco.runtime.LongMap;
import eco.runtime.LongSet;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;

/**
 * The eco/system stream table, its pump, the channel dispatch and the kernel bodies (port of
 * system-kernel-cpp/src/eco-system/Stream/Stream.cpp and StreamPipe.cpp; data model StreamTable.hpp). Eco
 * thread only, like the native table.
 *
 * <p>A <em>pair</em> is one entry: a writable side, a readable side and what moves values between them. Elm
 * holds only its id. Kinds: Identity, Custom (an Elm action), Codec ({@link Codec}), ChannelSource,
 * ChannelSink (optionally mapped through an Elm closure) and MappedSource. The rules are the native ones,
 * cited per method; what the JVM drops is only the GC rooting (Java's collector sees every field) and the
 * raw/boxed slot kinds of queued values (a typed {@code write_Int} value is queued boxed, which the Elm side
 * cannot tell apart).
 *
 * <p>Parking: the native scheduler's pending-resume table and token holds are {@link #pending} and
 * {@link #holds} here. A token parked on an in-memory pair holds nothing; a channel request's token is a hold
 * (kind TASK), released by the channel dispatch on every path.
 */
final class StreamTable {
    private StreamTable() {}

    // ===============================================================================================
    // Data model (StreamTable.hpp)
    // ===============================================================================================

    enum Kind { IDENTITY, CUSTOM, CODEC, CHANNEL_SOURCE, CHANNEL_SINK, MAPPED_SOURCE }

    enum WState { OPEN, CLOSING, CLOSED, ERRORED }

    enum RState { OPEN, CLOSED, ERRORED }

    static final int SERR_CLOSED = 0;
    static final int SERR_CANCELLED = 1;
    static final int SERR_LOCKED = 2;

    /** The most bytes one channel read asks for ({@code kChannelReadChunk}, {@code kPipeReadChunk}). */
    static final int CHANNEL_READ_CHUNK = 64 * 1024;

    /**
     * One accepted write, or one waiting for room ({@code PendingWrite}). Its value is a slot (null for a
     * channel write, whose bytes are already on their way): an Int, Float or Char written to a stream is
     * held raw with its kind, as natively the queues keep it (HEAP_046 "stream queues"). A slot in a queue
     * is never written after it was made.
     */
    static final class PendingWrite {
        long token;
        KSlot value;
        boolean completeOnTransform;
        boolean counted;

        PendingWrite(long token, KSlot value, boolean completeOnTransform, boolean counted) {
            this.token = token;
            this.value = value;
            this.completeOnTransform = completeOnTransform;
            this.counted = counted;
        }
    }

    /** One pair ({@code StreamPair}). */
    static final class Pair {
        Kind kind = Kind.IDENTITY;
        final ArrayDeque<PendingWrite> writeQ = new ArrayDeque<>();
        /** The values ready to read, each a slot (raw when an Int, Float or Char); never written once queued. */
        final ArrayDeque<KSlot> readQ = new ArrayDeque<>();
        long writeCap = 1;
        long readCap = 1;
        WState w = WState.OPEN;
        RState r = RState.OPEN;
        String wReason = "";
        String rReason = "";
        boolean readLock;
        boolean writeLock;
        boolean pipedOut;
        boolean pipedIn;
        long pipeOutId;
        long pipeInId;
        int pipeRefs;
        long parkedReadToken;
        boolean parkedReadCounted;
        long chanReadTok;
        final ArrayDeque<PendingWrite> waitingForRoom = new ArrayDeque<>();
        long closeToken;
        boolean closeCounted;
        Object customFn;
        /** A custom transform's state, a slot: an Int, Float or Char state stays raw (custom_Int/_Float/_Char). */
        KSlot customState;
        Codec codec;
        ByteChannel channel;
        Object mapFn;
        final ArrayDeque<ChannelResult> rawQ = new ArrayDeque<>();
        long readInFlight;
        EventLoop.Hold readInFlightHold;
        int rErrno;
        Streams.ReaderFn reader;
        long readerKick;
        boolean readerEndSent;
        byte[] carry = new byte[0];
        int carryLen;
        int carryPos;
        boolean pinned;
        boolean textSink;
    }

    private static final LongMap<Pair> table = new LongMap<>();
    private static long nextPairId = 1;
    /** Channel id to pair id (a pair id is never 0). */
    private static final LongLongMap channelPairs = new LongLongMap();
    private static boolean dispatchSet;

    static Pair find(long id) {
        return table.get(id);
    }

    static long insert(Pair p) {
        ensureDispatch();
        long id = nextPairId++;
        table.put(id, p);
        return id;
    }

    static void ensureDispatch() {
        if (!dispatchSet) {
            dispatchSet = true;
            Channels.setDispatch(StreamTable::channelDispatch);
        }
    }

    static boolean readLocked(Pair p) {
        return p.readLock || p.pipedOut || p.reader != null;
    }

    static boolean writeLocked(Pair p) {
        return p.writeLock || p.pipedIn;
    }

    // ===============================================================================================
    // Tokens and holds (the scheduler's pending-resume table, Scheduler::parkResume and kin)
    // ===============================================================================================

    private static final LongMap<Resume> pending = new LongMap<>();
    private static final LongMap<EventLoop.Hold> holds = new LongMap<>();
    private static long nextToken = 1;
    /** {@code g_nextUncountedToken}: a range of its own (Stream.cpp:68-71). */
    private static long nextUncounted = 1L << 61;

    /** {@code Scheduler::parkResume}: parks {@code r} under a new token that is also a hold. */
    static long parkResume(Resume r, String site) {
        long t = nextToken++;
        pending.put(t, r);
        holds.put(t, EventLoop.acquireHold(EventLoop.HoldKind.TASK, site));
        return t;
    }

    /** {@code Scheduler::registerPendingResume}: parks {@code r} under a new token holding nothing. */
    static long registerPending(Resume r) {
        long t = nextToken++;
        pending.put(t, r);
        return t;
    }

    /** {@code streamHeldToken}: a request id that is a hold and never a resume token. */
    static long heldToken(String site) {
        long t = nextToken++;
        holds.put(t, EventLoop.acquireHold(EventLoop.HoldKind.TASK, site));
        return t;
    }

    /** {@code streamUncountedToken}. */
    static long uncountedToken() {
        return nextUncounted++;
    }

    static boolean isUncounted(long token) {
        return token >= (1L << 61) && token < (1L << 62);
    }

    static Resume takePending(long token) {
        return pending.remove(token);
    }

    static void releaseHold(long token) {
        EventLoop.Hold h = holds.remove(token);
        if (h != null) {
            h.release();
        }
    }

    // ===============================================================================================
    // Elm values
    // ===============================================================================================

    /** The SErr Task {@code Task.fail ( kind, reason )} ({@code failSErr}, Core.cpp). */
    static Task failSErr(int kind, String reason) {
        return Task.fail(Shapes.tuple2JO(kind, Rt.fromJavaString(reason)));
    }

    static Task succeedUnit() {
        return Task.succeed(Empty.INSTANCE);
    }

    /** {@code makeBytes}: a Bytes value of a copy-free array (Empty for none). */
    static Object makeBytes(byte[] b) {
        return ElmBytes.wrap(b);
    }

    /** {@code allocStringFromUTF8}. */
    static Object stringFromUtf8(byte[] b) {
        Object s = Utf8.decode(b, 0, b.length);
        return s != null ? s : Rt.fromJavaString(new String(b, StandardCharsets.UTF_8));
    }

    /** {@code toStdString}: the generalized UTF-8 of an Elm String. */
    static byte[] toUtf8(Object s) {
        byte[] out = new byte[(int) Utf8.width(s)];
        Utf8.encodeInto(s, out, 0);
        return out;
    }

    /** {@code toStdBytes}. */
    static byte[] toBytes(Object b) {
        return ElmBytes.toByteArray(b);
    }

    // ===============================================================================================
    // Completion (Stream.cpp:132-205)
    // ===============================================================================================

    /** {@code streamCompleteOk}: the hold is released after the resumed process is queued. */
    static void completeOk(long token, boolean counted, Object value) {
        completeOk(token, counted, Task.succeed(value));
    }

    /** {@link #completeOk} with a queued value, handed on in its kind (a Task of that kind: no box). */
    static void completeOk(long token, boolean counted, KSlot value) {
        completeOk(token, counted, value.succeed());
    }

    private static void completeOk(long token, boolean counted, Task result) {
        Resume r = takePending(token);
        if (r != null) {
            r.resume(result);
        }
        if (counted) {
            releaseHold(token);
        }
    }

    /** {@code streamCompleteErr}. */
    static void completeErr(long token, boolean counted, int kind, String reason) {
        Resume r = takePending(token);
        if (r != null) {
            r.resume(failSErr(kind, reason));
        }
        if (counted) {
            releaseHold(token);
        }
    }

    private record TokenRef(long token, boolean counted) {}

    private static void failAll(List<TokenRef> toks, String reason) {
        for (TokenRef t : toks) {
            completeErr(t.token, t.counted, SERR_CANCELLED, reason);
        }
    }

    /** {@code drainWriteSide} (Stream.cpp:232-252). */
    private static void drainWriteSide(Pair p, List<TokenRef> out) {
        if (p.kind != Kind.CHANNEL_SINK) {
            for (PendingWrite pw : p.writeQ) {
                if (pw.token != 0) {
                    out.add(new TokenRef(pw.token, pw.counted));
                }
            }
            p.writeQ.clear();
        }
        for (PendingWrite pw : p.waitingForRoom) {
            if (pw.token != 0) {
                out.add(new TokenRef(pw.token, pw.counted));
            }
        }
        p.waitingForRoom.clear();
        p.writeLock = false;
        if (p.closeToken != 0 && p.kind != Kind.CHANNEL_SINK) {
            out.add(new TokenRef(p.closeToken, p.closeCounted));
            p.closeToken = 0;
            p.closeCounted = false;
        }
    }

    /** {@code errorPair} (Stream.cpp:258-272). */
    private static void errorPair(Pair p, String reason, List<TokenRef> out) {
        p.w = WState.ERRORED;
        p.wReason = reason;
        p.r = RState.ERRORED;
        p.rReason = reason;
        p.readQ.clear();
        drainWriteSide(p, out);
        if (p.parkedReadToken != 0 && p.kind != Kind.CHANNEL_SOURCE) {
            out.add(new TokenRef(p.parkedReadToken, p.parkedReadCounted));
            p.parkedReadToken = 0;
            p.parkedReadCounted = false;
            p.readLock = false;
        }
    }

    /** {@code terminatePair} (Stream.cpp:277-284). */
    private static void terminatePair(Pair p, List<TokenRef> out) {
        if (p.w == WState.OPEN || p.w == WState.CLOSING) {
            p.w = WState.ERRORED;
            p.wReason = Reasons.TERMINATED;
            drainWriteSide(p, out);
        }
        if (p.r == RState.OPEN) {
            p.r = RState.CLOSED;
        }
    }

    // ===============================================================================================
    // Erasure (Stream.cpp:286-370)
    // ===============================================================================================

    private record Erased(boolean wErrored, boolean rErrored, String wReason, String rReason) {}

    private static final int ERASED_CAP = 4096;
    private static final LongMap<Erased> erased = new LongMap<>(); // insertion order: oldest first

    private static void rememberErased(long id, Pair p) {
        boolean wErr = p.w == WState.ERRORED;
        boolean rErr = p.r == RState.ERRORED;
        if (!wErr && !rErr) {
            return;
        }
        while (erased.size() >= ERASED_CAP) {
            erased.remove(erased.firstKey());
        }
        erased.put(id, new Erased(wErr, rErr, wErr ? p.wReason : "", rErr ? p.rReason : ""));
    }

    /** {@code streamErasedReadReason}: the kept reason, or null. */
    static String erasedReadReason(long id) {
        Erased e = erased.get(id);
        return e != null && e.rErrored ? e.rReason : null;
    }

    /** {@code streamErasedWriteReason}: the kept reason, or null. */
    static String erasedWriteReason(long id) {
        Erased e = erased.get(id);
        return e != null && e.wErrored ? e.wReason : null;
    }

    private static Task missingReadFailure(long id) {
        String reason = erasedReadReason(id);
        return reason != null ? failSErr(SERR_CANCELLED, reason) : failSErr(SERR_CLOSED, "");
    }

    static String missingWriteReason(long id) {
        String reason = erasedWriteReason(id);
        return reason != null ? reason : Reasons.WRITABLE_CLOSED;
    }

    /** {@code maybeErase} (Stream.cpp:353-370). */
    private static void maybeErase(long id) {
        Pair p = find(id);
        if (p == null || p.pinned || p.pipeRefs > 0) {
            return;
        }
        if (p.w != WState.CLOSED && p.w != WState.ERRORED) {
            return;
        }
        if (p.r != RState.CLOSED && p.r != RState.ERRORED) {
            return;
        }
        if (!p.readQ.isEmpty() || !p.writeQ.isEmpty() || !p.waitingForRoom.isEmpty()) {
            return;
        }
        if (p.parkedReadToken != 0 || p.closeToken != 0 || p.chanReadTok != 0) {
            return;
        }
        if (!p.rawQ.isEmpty() || p.readInFlight != 0 || p.readerKick != 0) {
            return;
        }
        if (p.reader != null && !p.readerEndSent) {
            return;
        }
        if (p.carryPos < p.carryLen) {
            return;
        }
        rememberErased(id, p);
        if (p.channel != null) {
            channelPairs.remove(p.channel.id());
            p.channel.destroy();
        }
        if (p.codec != null) {
            p.codec.end();
        }
        table.remove(id);
    }

    /** {@code insertChannelPair}: the side the channel lacks is Closed. */
    static long insertChannelPair(Kind kind, ByteChannel channel) {
        Pair p = new Pair();
        p.kind = kind;
        p.channel = channel;
        if (kind == Kind.CHANNEL_SOURCE) {
            p.w = WState.CLOSED;
        } else {
            p.r = RState.CLOSED;
        }
        long id = insert(p);
        channelPairs.put(channel.id(), id);
        return id;
    }

    // ===============================================================================================
    // The pump (Stream.cpp:408-720)
    // ===============================================================================================

    private static void finishWrite(PendingWrite pw, boolean ok, String reason) {
        if (pw.token == 0 || !pw.completeOnTransform) {
            return;
        }
        if (ok) {
            completeOk(pw.token, pw.counted, Empty.INSTANCE);
        } else {
            completeErr(pw.token, pw.counted, SERR_CANCELLED, reason);
        }
    }

    /** {@code pushCodecOutputs}: byte[] outputs become Bytes, Strings stay Strings. */
    private static void pushCodecOutputs(long id, List<Object> outs) {
        for (Object o : outs) {
            Object v = o instanceof byte[] b ? makeBytes(b) : Rt.fromJavaString((String) o);
            Pair p = find(id);
            if (p == null) {
                return;
            }
            p.readQ.add(new KSlot().set(v));
        }
    }

    /** {@code pushListOutputs}: the elements of an Elm list, in order, each read by its kind (no box). */
    private static void pushListOutputs(long id, Object outs) {
        Object c = outs;
        while (c instanceof Cons cell) {
            Pair p = find(id);
            if (p == null) {
                return;
            }
            p.readQ.add(headSlot(cell));
            c = cell.tail();
        }
    }

    /** The head of a list cell as a slot, read by the cell's head kind. */
    private static KSlot headSlot(Cons cell) {
        return switch (cell.headKind()) {
            case Shapes.KIND_INT -> new KSlot().setJ(cell.headLong());
            case Shapes.KIND_FLOAT -> new KSlot().setD(cell.headDouble());
            case Shapes.KIND_CHAR -> new KSlot().setC(cell.headChar());
            default -> new KSlot().set(cell.head());
        };
    }

    /**
     * {@code transformCustom} (Stream.cpp:466-540). The action {@code s -> a -> ( Int, s, ( List b, String ) )}
     * is called through the entry of the state's and the value's kinds (G8), and the new state is read from
     * the result's slot 1 by its kind.
     */
    private static void transformCustom(long id, PendingWrite pw) {
        Object fn;
        KSlot st;
        {
            Pair p = find(id);
            fn = p.customFn;
            st = p.customState;
        }
        Tuple3 res = (Tuple3) st.applyTo2(fn, pw.value);
        long ctor = res.getLong(0);
        KSlot newState = new KSlot().setFrom(res, 1);
        Tuple2 inner = (Tuple2) res.get(2);
        Object outs = inner.get(0);
        String reason = ctor == 3 ? Rt.str(inner.get(1)) : "";

        Pair p = find(id);
        if (p == null) {
            finishWrite(pw, false, missingWriteReason(id));
            return;
        }
        p.customState = newState;
        List<TokenRef> toFail = new ArrayList<>();
        String failReason = "";
        switch ((int) ctor) {
            case 0 -> { }
            case 1 -> {
                if (p.r == RState.OPEN) {
                    pushListOutputs(id, outs);
                }
            }
            case 2 -> {
                if (p.r == RState.OPEN) {
                    pushListOutputs(id, outs);
                }
                p = find(id);
                if (p != null) {
                    terminatePair(p, toFail);
                }
                failReason = Reasons.TERMINATED;
            }
            default -> {
                errorPair(p, reason, toFail);
                failReason = reason;
            }
        }
        // WHATWG: the write whose transform ended or errored the stream still succeeds.
        finishWrite(pw, true, "");
        failAll(toFail, failReason);
    }

    /** {@code transformCodec} (Stream.cpp:545-568). */
    private static void transformCodec(long id, PendingWrite pw) {
        Pair p = find(id);
        Codec codec = p.codec;
        byte[] bytes = new byte[0];
        String units = "";
        if (codec.takesString()) {
            units = Rt.str(pw.value.ref);
        } else {
            bytes = toBytes(pw.value.ref);
        }
        List<Object> outs = new ArrayList<>();
        String err = codec.transform(bytes, units, outs);
        if (err != null) {
            err = Reasons.failure("codec", "", err);
            List<TokenRef> toFail = new ArrayList<>();
            errorPair(p, err, toFail);
            finishWrite(pw, false, err);
            failAll(toFail, err);
            return;
        }
        if (p.r == RState.OPEN) {
            pushCodecOutputs(id, outs);
        }
        finishWrite(pw, true, "");
    }

    /** {@code pumpCore} (Stream.cpp:573-686). */
    private static void pumpCore(long id) {
        while (true) {
            Pair p = find(id);
            if (p == null) {
                return;
            }
            if (p.kind == Kind.CHANNEL_SOURCE || p.kind == Kind.CHANNEL_SINK) {
                return;
            }

            // 0. MappedSource: a waiting consumer takes the next raw chunk.
            if (p.kind == Kind.MAPPED_SOURCE && p.readQ.isEmpty() && !p.rawQ.isEmpty()
                    && (p.parkedReadToken != 0 || StreamPipes.demand(p))) {
                mapHead(id);
                continue;
            }

            // 1. A parked reader takes the head of readQ.
            if (p.parkedReadToken != 0 && !p.readQ.isEmpty()) {
                long tok = p.parkedReadToken;
                boolean counted = p.parkedReadCounted;
                p.parkedReadToken = 0;
                p.parkedReadCounted = false;
                p.readLock = false;
                KSlot v = p.readQ.pollFirst();
                completeOk(tok, counted, v);
                continue;
            }

            // 2. Transform one value; a waiting reader opens the gate even at capacity (rendezvous).
            boolean demand = p.readQ.isEmpty() && (p.parkedReadToken != 0 || StreamPipes.demand(p));
            if (!p.writeQ.isEmpty() && p.r == RState.OPEN && (p.readQ.size() < p.readCap || demand)) {
                PendingWrite pw = p.writeQ.pollFirst();
                switch (p.kind) {
                    case CUSTOM -> transformCustom(id, pw);
                    case CODEC -> transformCodec(id, pw);
                    default -> {
                        p.readQ.add(pw.value);
                        finishWrite(pw, true, "");
                    }
                }
                continue;
            }

            // 3. Room in writeQ: admit a waiting write; an enqueue completes on admission.
            if (!p.waitingForRoom.isEmpty() && p.writeQ.size() < p.writeCap) {
                PendingWrite pw = p.waitingForRoom.pollFirst();
                if (p.waitingForRoom.isEmpty()) {
                    p.writeLock = false;
                }
                long completeNow = 0;
                boolean counted = false;
                if (!pw.completeOnTransform) {
                    completeNow = pw.token;
                    counted = pw.counted;
                    pw.token = 0;
                    pw.counted = false;
                }
                p.writeQ.add(pw);
                if (completeNow != 0) {
                    completeOk(completeNow, counted, Empty.INSTANCE);
                }
                continue;
            }

            // 4. A pending close finishes once every accepted write is through (a codec flushes first).
            if (p.w == WState.CLOSING && p.writeQ.isEmpty() && p.waitingForRoom.isEmpty()) {
                if (p.kind == Kind.CODEC && p.codec != null) {
                    List<Object> outs = new ArrayList<>();
                    String err = p.codec.flush(outs);
                    if (err != null) {
                        err = Reasons.failure("codec", "", err);
                        List<TokenRef> toFail = new ArrayList<>();
                        errorPair(p, err, toFail);
                        failAll(toFail, err);
                        continue;
                    }
                    if (p.r == RState.OPEN) {
                        pushCodecOutputs(id, outs);
                    }
                    p = find(id);
                    if (p == null) {
                        return;
                    }
                }
                p.w = WState.CLOSED;
                if (p.r == RState.OPEN) {
                    p.r = RState.CLOSED;
                }
                long tok = p.closeToken;
                boolean counted = p.closeCounted;
                p.closeToken = 0;
                p.closeCounted = false;
                if (tok != 0) {
                    completeOk(tok, counted, Empty.INSTANCE);
                }
                continue;
            }

            // 5. A parked reader on a drained, terminal readable.
            if (p.parkedReadToken != 0 && p.readQ.isEmpty() && p.rawQ.isEmpty() && p.r != RState.OPEN) {
                long tok = p.parkedReadToken;
                boolean counted = p.parkedReadCounted;
                p.parkedReadToken = 0;
                p.parkedReadCounted = false;
                p.readLock = false;
                if (p.r == RState.CLOSED) {
                    completeErr(tok, counted, SERR_CLOSED, "");
                } else {
                    completeErr(tok, counted, SERR_CANCELLED, p.rReason);
                }
                continue;
            }
            break;
        }
    }

    /** The work list: pair ids, and pipe ids negated ({@code g_work}). */
    private static final LongDeque work = new LongDeque();
    private static boolean driving;

    private static void schedule(long item) {
        if (!work.contains(item)) {
            work.add(item);
        }
    }

    /** {@code drive} (Stream.cpp:703-730). */
    private static void drive() {
        if (driving) {
            return;
        }
        driving = true;
        try {
            while (!work.isEmpty()) {
                long item = work.pollFirst();
                if (item < 0) {
                    StreamPipes.run(-item);
                    continue;
                }
                pumpCore(item);
                Pair p = find(item);
                if (p != null) {
                    if (p.kind == Kind.MAPPED_SOURCE) {
                        mappedMaybeRead(item);
                    }
                    if (p.pipeOutId != 0) {
                        schedule(-p.pipeOutId);
                    }
                    if (p.pipeInId != 0) {
                        schedule(-p.pipeInId);
                    }
                }
                maybeErase(item);
            }
        } catch (RuntimeException | Error e) {
            work.clear();
            driving = false;
            throw e;
        }
        driving = false;
    }

    /** {@code pumpStream}. */
    static void pump(long id) {
        schedule(id);
        drive();
    }

    /** {@code streamSchedulePipe}. */
    static void schedulePipe(long pipeId) {
        schedule(-pipeId);
        drive();
    }

    // ===============================================================================================
    // Channel results (Stream.cpp:735-935)
    // ===============================================================================================

    /** Withdrawn ChannelSource reads still in flight ({@code withdrawnReads}). */
    private static final LongSet withdrawnReads = new LongSet();

    /** {@code channelFailure}. */
    private static String channelFailure(Pair p, ChannelResult r) {
        if (p != null && p.channel != null) {
            return p.channel.encodeFailure(r.err, r.reason);
        }
        if (Reasons.isMarked(r.reason)) {
            return r.reason;
        }
        return r.reason.isEmpty()
                ? Reasons.errnoFailure("stream", r.err != 0 ? r.err : Errno.EIO)
                : Reasons.failure("stream", "", r.reason);
    }

    private static KSlot chunkValue(ChannelResult r) {
        return new KSlot().set(r.text ? stringFromUtf8(r.bytes) : makeBytes(r.bytes));
    }

    /** {@code cancelParkedRead}: the kill handle of a parked read. Returns whether it held a hold. */
    private static boolean cancelParkedRead(long token) {
        for (Pair p : table.values()) {
            if (p.parkedReadToken != token || p.pipeOutId != 0) {
                continue;
            }
            boolean counted = p.parkedReadCounted;
            p.parkedReadToken = 0;
            p.parkedReadCounted = false;
            p.readLock = false;
            if (p.kind == Kind.CHANNEL_SOURCE && p.chanReadTok == token) {
                withdrawnReads.add(token);
            }
            return counted;
        }
        return false;
    }

    /** {@code channelDispatch} (Stream.cpp:790-930). */
    static void channelDispatch(ChannelResult r) {
        long id = 0;
        Pair p = null;
        long pid = channelPairs.get(r.channelId, 0L);
        if (pid != 0) {
            id = pid;
            p = find(id);
            if (p != null && (p.channel == null || p.channel.id() != r.channelId)) {
                p = null;
            }
        }
        if (r.op == ChannelResult.Op.READ && p != null && p.kind == Kind.MAPPED_SOURCE) {
            mappedReadResult(id, r);
            return;
        }
        switch (r.op) {
            case READ -> dispatchRead(id, p, r);
            case WRITE -> dispatchWrite(id, p, r);
            case CLOSE -> dispatchClose(id, p, r);
        }
    }

    private static void dispatchRead(long id, Pair p, ChannelResult r) {
        boolean withdrawn = r.token != 0 && withdrawnReads.remove(r.token);
        if (p != null && p.chanReadTok == r.token) {
            p.chanReadTok = 0;
        }
        if (withdrawn) {
            if (p == null) {
                return;
            }
            if (p.parkedReadToken == 0) {
                if (r.err != 0) {
                    if (p.r == RState.OPEN) {
                        p.r = RState.ERRORED;
                        p.rReason = channelFailure(p, r);
                    }
                    p.channel.shutdown();
                } else if (r.eof) {
                    if (p.r == RState.OPEN) {
                        p.r = RState.CLOSED;
                    }
                    p.channel.close(0);
                } else if (r.bytes.length > 0 && p.r == RState.OPEN) {
                    p.readQ.add(chunkValue(r));
                }
                pump(id);
                return;
            }
            r.token = p.parkedReadToken; // adopted: completed (and released) below as its own
        }
        long releaseTok = isUncounted(r.token) ? 0 : r.token;
        try {
            if (p == null || r.token == 0 || p.parkedReadToken != r.token) {
                takePending(r.token);
                return;
            }
            p.parkedReadToken = 0;
            p.parkedReadCounted = false;
            p.readLock = false;
            if (p.pipeOutId != 0) {
                if (r.err != 0) {
                    if (p.r == RState.OPEN) {
                        p.r = RState.ERRORED;
                        p.rReason = channelFailure(p, r);
                    }
                    p.channel.shutdown();
                } else if (r.eof) {
                    if (p.r == RState.OPEN) {
                        p.r = RState.CLOSED;
                    }
                    p.channel.close(0);
                } else if (r.bytes.length > 0) {
                    p.readQ.add(chunkValue(r));
                }
                pump(id);
                return;
            }
            if (r.err != 0) {
                if (p.r == RState.OPEN) {
                    p.r = RState.ERRORED;
                    p.rReason = channelFailure(p, r);
                }
                int kind = p.r == RState.CLOSED ? SERR_CLOSED : SERR_CANCELLED;
                String reason = p.r == RState.ERRORED ? p.rReason : "";
                p.channel.shutdown();
                completeErr(r.token, false, kind, reason);
            } else if (r.eof) {
                p.r = RState.CLOSED;
                p.channel.close(0);
                completeErr(r.token, false, SERR_CLOSED, "");
            } else {
                completeOk(r.token, false, chunkValue(r));
            }
            pump(id);
        } finally {
            if (releaseTok != 0) {
                releaseHold(releaseTok);
            }
        }
    }

    private static void dispatchWrite(long id, Pair p, ChannelResult r) {
        try {
            boolean found = false;
            if (p != null) {
                for (Iterator<PendingWrite> it = p.writeQ.iterator(); it.hasNext();) {
                    if (it.next().token == r.token) {
                        it.remove();
                        found = true;
                        break;
                    }
                }
            }
            if (!found) {
                takePending(r.token);
                return;
            }
            if (r.err != 0) {
                if (p.w != WState.ERRORED) {
                    p.w = WState.ERRORED;
                    p.wReason = channelFailure(p, r);
                    p.r = RState.ERRORED;
                    p.rReason = p.wReason;
                    p.channel.shutdown();
                }
                completeErr(r.token, false, SERR_CANCELLED, p.wReason);
            } else {
                completeOk(r.token, false, Empty.INSTANCE);
            }
            pump(id);
        } finally {
            releaseHold(r.token);
        }
    }

    private static void dispatchClose(long id, Pair p, ChannelResult r) {
        if (r.token == 0) {
            return; // a source's own release: not counted
        }
        try {
            if (p == null || p.closeToken != r.token) {
                takePending(r.token);
                return;
            }
            p.closeToken = 0;
            p.closeCounted = false;
            if (p.w == WState.ERRORED) {
                completeErr(r.token, false, SERR_CANCELLED, p.wReason);
            } else if (r.err != 0) {
                p.w = WState.ERRORED;
                p.wReason = channelFailure(p, r);
                completeErr(r.token, false, SERR_CANCELLED, p.wReason);
            } else {
                p.w = WState.CLOSED;
                if (p.r == RState.OPEN) {
                    p.r = RState.CLOSED;
                }
                completeOk(r.token, false, Empty.INSTANCE);
            }
            pump(id);
        } finally {
            releaseHold(r.token);
        }
    }

    // ===============================================================================================
    // Value-mapped pairs (Stream.cpp:937-1145)
    // ===============================================================================================

    /** {@code wireTuple}: {@code ( tag, String, Bytes )} of a chunk. */
    private static Object wireTuple(ChannelResult c) {
        Object str = c.text ? stringFromUtf8(c.bytes) : Empty.INSTANCE;
        Object bytes = c.text ? Empty.INSTANCE : makeBytes(c.bytes);
        return Shapes.tuple3JOO(c.tag, str, bytes);
    }

    /** {@code mapHead}. */
    private static void mapHead(long id) {
        ChannelResult c;
        Object fn;
        {
            Pair p = find(id);
            if (p == null || p.rawQ.isEmpty()) {
                return;
            }
            c = p.rawQ.pollFirst();
            fn = p.mapFn;
        }
        // The mapped value in the mapping's own result kind (Closure.resultKind): an Int, Float or Char stays raw.
        KSlot res = new KSlot().set(wireTuple(c)).mapBy(fn);
        Pair p = find(id);
        if (p == null) {
            return;
        }
        p.readQ.add(res);
    }

    /** {@code feedReader}. */
    private static void feedReader(long id) {
        while (true) {
            Pair p = find(id);
            if (p == null) {
                return;
            }
            if (p.reader == null) {
                pump(id);
                return;
            }
            Streams.ReaderFn fn = p.reader;
            if (!p.rawQ.isEmpty()) {
                ChannelResult c = p.rawQ.pollFirst();
                fn.onChunk(id, c);
                continue;
            }
            if (p.r != RState.OPEN) {
                if (!p.readerEndSent) {
                    p.readerEndSent = true;
                    ChannelResult c = new ChannelResult();
                    c.channelId = p.channel != null ? p.channel.id() : 0;
                    c.op = ChannelResult.Op.READ;
                    if (p.r == RState.CLOSED) {
                        c.eof = true;
                    } else {
                        c.err = p.rErrno != 0 ? p.rErrno : Errno.EIO;
                        c.reason = p.rReason;
                    }
                    fn.onChunk(id, c);
                    continue;
                }
                pump(id);
                return;
            }
            mappedMaybeRead(id);
            return;
        }
    }

    /** {@code mappedReadResult}. */
    private static void mappedReadResult(long id, ChannelResult r) {
        Pair p = find(id);
        if (r.token != 0 && r.token == p.readerKick) {
            p.readerKick = 0;
            feedReader(id);
            return;
        }
        if (r.token == 0 || r.token != p.readInFlight) {
            takePending(r.token);
            return;
        }
        EventLoop.Hold hold = p.readInFlightHold;
        try {
            p.readInFlight = 0;
            p.readInFlightHold = null;
            if (r.err != 0) {
                if (p.r == RState.OPEN) {
                    p.r = RState.ERRORED;
                    p.rReason = channelFailure(p, r);
                    p.rErrno = r.err;
                }
                if (p.channel != null) {
                    p.channel.shutdown();
                }
            } else if (r.eof) {
                if (p.r == RState.OPEN) {
                    p.r = RState.CLOSED;
                }
                if (p.channel != null) {
                    p.channel.close(0);
                }
            } else if (p.r == RState.OPEN) {
                p.rawQ.add(r);
            }
            if (p.reader != null && p.readerKick == 0) {
                feedReader(id);
            } else {
                pump(id);
            }
        } finally {
            if (hold != null) {
                hold.release();
            }
        }
    }

    /** {@code streamMappedMaybeRead}. */
    static void mappedMaybeRead(long id) {
        Pair p = find(id);
        if (p == null || p.kind != Kind.MAPPED_SOURCE || p.channel == null) {
            return;
        }
        if (p.r != RState.OPEN || p.readInFlight != 0 || p.readerKick != 0) {
            return;
        }
        if (!p.rawQ.isEmpty() || !p.readQ.isEmpty()) {
            return;
        }
        long tok = uncountedToken();
        p.readInFlight = tok;
        if (p.pipeOutId != 0) {
            p.readInFlightHold = EventLoop.acquireHold(EventLoop.HoldKind.TASK, "Stream.mappedReadAhead");
        }
        p.channel.requestRead(tok, CHANNEL_READ_CHUNK);
    }

    /** The result of {@code streamMapForSink}: tag, text flag, bytes. */
    record Wire(long tag, boolean text, byte[] bytes) {}

    /** {@code streamMapForSink}: applies {@code toWire} and copies {@code ( Int, String, Bytes )} out. */
    static Wire mapForSink(Object toWire, KSlot value) {
        Tuple3 t3 = (Tuple3) value.applyTo(toWire);
        long tag = t3.getLong(0);
        byte[] str = toUtf8(t3.get(1));
        if (str.length > 0) {
            return new Wire(tag, true, str);
        }
        return new Wire(tag, false, toBytes(t3.get(2)));
    }

    static long createMappedSource(ByteChannel channel, Object fromWire) {
        Pair p = new Pair();
        p.kind = Kind.MAPPED_SOURCE;
        p.channel = channel;
        p.w = WState.CLOSED;
        p.readCap = 1;
        p.mapFn = fromWire;
        long id = insert(p);
        channelPairs.put(channel.id(), id);
        mappedMaybeRead(id);
        return id;
    }

    static long createMappedSink(ByteChannel channel, Object toWire) {
        long id = insertChannelPair(Kind.CHANNEL_SINK, channel);
        find(id).mapFn = toWire;
        return id;
    }

    static boolean attachReader(long pairId, Streams.ReaderFn fn) {
        Pair p = find(pairId);
        if (p == null || p.kind != Kind.MAPPED_SOURCE || fn == null) {
            return false;
        }
        if (p.reader != null || p.readLock || p.pipedOut) {
            return false;
        }
        if (!p.readQ.isEmpty()) {
            return false;
        }
        p.reader = fn;
        if (!p.rawQ.isEmpty() || p.r != RState.OPEN) {
            if (p.readerKick == 0 && p.channel != null) {
                p.readerKick = uncountedToken();
                ChannelResult kick = new ChannelResult(p.channel.id(), p.readerKick, ChannelResult.Op.READ, 0);
                Channels.post(kick);
            }
        } else {
            mappedMaybeRead(pairId);
        }
        return true;
    }

    static void detachReader(long pairId) {
        Pair p = find(pairId);
        if (p == null || p.reader == null) {
            return;
        }
        p.reader = null;
        mappedMaybeRead(pairId);
    }

    static void discardWritable(long id) {
        Pair p = find(id);
        if (p == null || p.w == WState.CLOSED || p.w == WState.ERRORED) {
            return;
        }
        List<TokenRef> toFail = new ArrayList<>();
        p.w = WState.CLOSED;
        drainWriteSide(p, toFail);
        if (p.kind == Kind.CHANNEL_SINK && p.channel != null) {
            p.channel.shutdown();
        }
        failAll(toFail, "");
        pump(id);
    }

    static void pin(long id) {
        Pair p = find(id);
        if (p != null) {
            p.pinned = true;
        }
    }

    // ===============================================================================================
    // Kernel bodies (Stream.cpp:1215-1694)
    // ===============================================================================================

    static Task identity(long readCap, long writeCap) {
        return Task.binding(resume -> {
            Pair p = new Pair();
            p.kind = Kind.IDENTITY;
            p.readCap = readCap < 1 ? 1 : readCap;
            p.writeCap = writeCap < 1 ? 1 : writeCap;
            resume.resume(Task.succeedJ(insert(p)));
            return null;
        });
    }

    static Task custom(Object action, KSlot state, long readCap, long writeCap) {
        return Task.binding(resume -> {
            Pair p = new Pair();
            p.kind = Kind.CUSTOM;
            p.customFn = action;
            p.customState = state;
            p.readCap = readCap < 0 ? 0 : readCap;
            p.writeCap = writeCap < 1 ? 1 : writeCap;
            resume.resume(Task.succeedJ(insert(p)));
            return null;
        });
    }

    /** {@code insertCodecPair}: capacities 1. A fresh codec per run of the Task. */
    static Task codec(java.util.function.Supplier<Codec> make) {
        return Task.binding(resume -> {
            Pair p = new Pair();
            p.kind = Kind.CODEC;
            p.readCap = 1;
            p.writeCap = 1;
            p.codec = make.get();
            resume.resume(Task.succeedJ(insert(p)));
            return null;
        });
    }

    /** {@code readImpl} (Stream.cpp:1316-1381). */
    static Task read(long id, boolean carryFirst) {
        return Task.binding(resume -> {
            Pair p = find(id);
            if (p == null) {
                resume.resume(missingReadFailure(id));
                return null;
            }
            if (readLocked(p)) {
                resume.resume(failSErr(SERR_LOCKED, ""));
                return null;
            }
            if (carryFirst && p.carryPos < p.carryLen) {
                byte[] rest = java.util.Arrays.copyOfRange(p.carry, p.carryPos, p.carryLen);
                p.carry = new byte[0];
                p.carryLen = 0;
                p.carryPos = 0;
                resume.resume(Task.succeed(makeBytes(rest)));
                return null;
            }
            if (p.kind == Kind.MAPPED_SOURCE && p.readQ.isEmpty() && !p.rawQ.isEmpty()) {
                mapHead(id);
                p = find(id);
                if (p == null) {
                    resume.resume(missingReadFailure(id));
                    return null;
                }
            }
            if (!p.readQ.isEmpty()) {
                KSlot v = p.readQ.pollFirst();
                pump(id);
                resume.resume(v.succeed());
                return null;
            }
            if (p.r == RState.CLOSED) {
                resume.resume(failSErr(SERR_CLOSED, ""));
                return null;
            }
            if (p.r == RState.ERRORED) {
                resume.resume(failSErr(SERR_CANCELLED, p.rReason));
                return null;
            }
            long token;
            boolean counted;
            if (p.kind == Kind.CHANNEL_SOURCE) {
                token = parkResume(resume, "Stream.read");
                counted = true;
            } else if (p.kind == Kind.MAPPED_SOURCE) {
                token = parkResume(resume, "Stream.readMapped");
                counted = true;
            } else {
                token = registerPending(resume);
                counted = false;
            }
            p.parkedReadCounted = counted;
            p.readLock = true;
            p.parkedReadToken = token;
            if (p.kind == Kind.CHANNEL_SOURCE && p.chanReadTok == 0) {
                p.chanReadTok = token;
                p.channel.requestRead(token, CHANNEL_READ_CHUNK);
            }
            pump(id);
            return () -> {
                takePending(token);
                if (cancelParkedRead(token)) {
                    releaseHold(token);
                }
            };
        });
    }

    /** {@code streamCarryLineBody} (Stream.cpp:1394-1432). */
    static Task carryLine(boolean atEnd, long id) {
        return Task.binding(resume -> {
            resume.resume(carryLineNow(atEnd, id));
            return null;
        });
    }

    private static Task carryLineNow(boolean atEnd, long id) {
        Pair p = find(id);
        if (p == null || p.carryPos >= p.carryLen) {
            return Task.succeed(Empty.INSTANCE);
        }
        byte[] line;
        int nl = -1;
        for (int i = p.carryPos; i < p.carryLen; i++) {
            if (p.carry[i] == '\n') {
                nl = i;
                break;
            }
        }
        if (nl >= 0) {
            int len = nl - p.carryPos;
            if (len > 0 && p.carry[nl - 1] == '\r') {
                len--;
            }
            line = java.util.Arrays.copyOfRange(p.carry, p.carryPos, p.carryPos + len);
            p.carryPos = nl + 1;
        } else if (atEnd) {
            line = java.util.Arrays.copyOfRange(p.carry, p.carryPos, p.carryLen);
            p.carryPos = p.carryLen;
        } else {
            return Task.succeed(Empty.INSTANCE);
        }
        boolean drained = false;
        if (p.carryPos >= p.carryLen) {
            p.carry = new byte[0];
            p.carryLen = 0;
            p.carryPos = 0;
            drained = true;
        } else if (p.carryPos > p.carryLen / 2) {
            p.carry = java.util.Arrays.copyOfRange(p.carry, p.carryPos, p.carryLen);
            p.carryLen = p.carry.length;
            p.carryPos = 0;
        }
        if (drained) {
            maybeErase(id);
        }
        return Task.succeed(Rt.custom(0, new Object[] {makeBytes(line)}));
    }

    /** {@code streamCarryAppendBody}: a missing pair drops the bytes. */
    static Task carryAppend(Object bytes, long id) {
        return Task.binding(resume -> {
            Pair p = find(id);
            if (p != null) {
                byte[] data = toBytes(bytes);
                if (p.carryLen + data.length > p.carry.length) {
                    p.carry = java.util.Arrays.copyOf(p.carry, Math.max(p.carryLen + data.length, p.carry.length * 2));
                }
                System.arraycopy(data, 0, p.carry, p.carryLen, data.length);
                p.carryLen += data.length;
            }
            resume.resume(succeedUnit());
            return null;
        });
    }

    /** {@code writeOrEnqueue} (Stream.cpp:1446-1538). */
    static Task write(KSlot value, long id, boolean isEnqueue) {
        return Task.binding(resume -> {
            Pair p = find(id);
            if (p == null) {
                resume.resume(failSErr(SERR_CANCELLED, missingWriteReason(id)));
                return null;
            }
            if (writeLocked(p)) {
                resume.resume(failSErr(SERR_LOCKED, ""));
                return null;
            }
            if (p.w == WState.CLOSING || p.w == WState.CLOSED) {
                resume.resume(failSErr(SERR_CANCELLED, Reasons.WRITABLE_CLOSED));
                return null;
            }
            if (p.w == WState.ERRORED) {
                resume.resume(failSErr(SERR_CANCELLED, p.wReason));
                return null;
            }
            if (p.kind == Kind.CHANNEL_SINK && p.mapFn != null) {
                Wire wire = mapForSink(p.mapFn, value);
                p = find(id);
                if (p == null) {
                    resume.resume(failSErr(SERR_CANCELLED, missingWriteReason(id)));
                    return null;
                }
                if (p.w != WState.OPEN) {
                    resume.resume(failSErr(SERR_CANCELLED,
                            p.w == WState.ERRORED ? p.wReason : Reasons.WRITABLE_CLOSED));
                    return null;
                }
                long req = isEnqueue ? heldToken("Stream.enqueue") : parkResume(resume, "Stream.write");
                p.writeQ.add(new PendingWrite(req, null, true, true));
                p.channel.requestWriteTagged(req, wire.tag(), wire.text(), wire.bytes());
                if (isEnqueue) {
                    resume.resume(succeedUnit());
                }
                return null;
            }
            if (p.kind == Kind.CHANNEL_SINK) {
                byte[] bytes = p.textSink ? toUtf8(value.ref) : toBytes(value.ref);
                long req = isEnqueue ? heldToken("Stream.enqueue") : parkResume(resume, "Stream.write");
                p.writeQ.add(new PendingWrite(req, null, true, true));
                p.channel.requestWrite(req, bytes);
                if (isEnqueue) {
                    resume.resume(succeedUnit());
                }
                return null;
            }
            if (p.kind == Kind.CHANNEL_SOURCE || p.kind == Kind.MAPPED_SOURCE) {
                resume.resume(failSErr(SERR_CANCELLED, Reasons.WRITABLE_CLOSED));
                return null;
            }
            if (p.writeQ.size() < p.writeCap) {
                if (isEnqueue) {
                    p.writeQ.add(new PendingWrite(0, value, false, false));
                    pump(id);
                    resume.resume(succeedUnit());
                    return null;
                }
                long token = registerPending(resume);
                p.writeQ.add(new PendingWrite(token, value, true, false));
                pump(id);
                return null;
            }
            long token = registerPending(resume);
            p.writeLock = true;
            p.waitingForRoom.add(new PendingWrite(token, value, !isEnqueue, false));
            pump(id);
            return null;
        });
    }

    /** {@code streamCloseWritableBody} (Stream.cpp:1558-1600). */
    static Task closeWritable(long id) {
        return Task.binding(resume -> {
            Pair p = find(id);
            if (p == null) {
                resume.resume(failSErr(SERR_CANCELLED, missingWriteReason(id)));
                return null;
            }
            if (writeLocked(p)) {
                resume.resume(failSErr(SERR_LOCKED, ""));
                return null;
            }
            if (p.w == WState.CLOSING || p.w == WState.CLOSED
                    || p.kind == Kind.CHANNEL_SOURCE || p.kind == Kind.MAPPED_SOURCE) {
                resume.resume(failSErr(SERR_CANCELLED, Reasons.WRITABLE_CLOSED));
                return null;
            }
            if (p.w == WState.ERRORED) {
                resume.resume(failSErr(SERR_CANCELLED, p.wReason));
                return null;
            }
            p.w = WState.CLOSING;
            if (p.kind == Kind.CHANNEL_SINK) {
                long token = parkResume(resume, "Stream.closeWritable");
                p.closeToken = token;
                p.closeCounted = true;
                p.channel.close(token);
                return null;
            }
            if (p.writeQ.isEmpty() && p.waitingForRoom.isEmpty() && p.kind != Kind.CODEC) {
                p.w = WState.CLOSED;
                if (p.r == RState.OPEN) {
                    p.r = RState.CLOSED;
                }
                pump(id);
                resume.resume(succeedUnit());
                return null;
            }
            long token = registerPending(resume);
            p.closeToken = token;
            pump(id);
            return null;
        });
    }

    /** {@code streamCancelReadableNow} (Stream.cpp:1602-1620). */
    static void cancelReadableNow(long id, String reason) {
        Pair p = find(id);
        if (p == null) {
            return;
        }
        List<TokenRef> toFail = new ArrayList<>();
        if (p.r == RState.OPEN) {
            p.r = RState.CLOSED;
        }
        p.readQ.clear();
        p.rawQ.clear();
        if (p.w == WState.OPEN || p.w == WState.CLOSING) {
            p.w = WState.ERRORED;
            p.wReason = reason;
            drainWriteSide(p, toFail);
        }
        if ((p.kind == Kind.CHANNEL_SOURCE || p.kind == Kind.MAPPED_SOURCE) && p.channel != null) {
            p.channel.shutdown();
        }
        failAll(toFail, reason);
        pump(id);
    }

    /** {@code streamCancelWritableNow} (Stream.cpp:1622-1631). */
    static void cancelWritableNow(long id, String reason) {
        Pair p = find(id);
        if (p == null) {
            return;
        }
        if (p.w == WState.CLOSED || p.w == WState.ERRORED) {
            return;
        }
        List<TokenRef> toFail = new ArrayList<>();
        errorPair(p, reason, toFail);
        if (p.kind == Kind.CHANNEL_SINK && p.channel != null) {
            p.channel.shutdown();
        }
        failAll(toFail, reason);
        pump(id);
    }

    static Task cancelReadable(Object reason, long id) {
        return Task.binding(resume -> {
            String r = Rt.str(reason);
            Pair p = find(id);
            if (p == null) {
                resume.resume(succeedUnit());
            } else if (readLocked(p)) {
                resume.resume(failSErr(SERR_LOCKED, ""));
            } else {
                cancelReadableNow(id, r);
                resume.resume(succeedUnit());
            }
            return null;
        });
    }

    static Task cancelWritable(Object reason, long id) {
        return Task.binding(resume -> {
            String r = Rt.str(reason);
            Pair p = find(id);
            if (p == null) {
                resume.resume(succeedUnit());
            } else if (writeLocked(p)) {
                resume.resume(failSErr(SERR_LOCKED, ""));
            } else {
                cancelWritableNow(id, r);
                resume.resume(succeedUnit());
            }
            return null;
        });
    }

    /** {@code isValidUtf8} (Stream.cpp:1665-1692). */
    static boolean isValidUtf8(byte[] b) {
        int n = b.length;
        int i = 0;
        while (i < n) {
            int c = b[i] & 0xFF;
            if (c < 0x80) {
                ++i;
                continue;
            }
            int len;
            int cp;
            if (c >= 0xC2 && c <= 0xDF) {
                len = 2;
                cp = c & 0x1F;
            } else if (c >= 0xE0 && c <= 0xEF) {
                len = 3;
                cp = c & 0x0F;
            } else if (c >= 0xF0 && c <= 0xF4) {
                len = 4;
                cp = c & 0x07;
            } else {
                return false;
            }
            if (i + len > n) {
                return false;
            }
            for (int k = 1; k < len; ++k) {
                int cc = b[i + k] & 0xFF;
                if ((cc & 0xC0) != 0x80) {
                    return false;
                }
                cp = (cp << 6) | (cc & 0x3F);
            }
            if (len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) {
                return false;
            }
            if (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) {
                return false;
            }
            i += len;
        }
        return true;
    }

    // ===============================================================================================
    // Self-tests
    // ===============================================================================================

    /** Forgets every pair, token and pipe (after {@code EventLoop.reset} in a self-test). */
    static void resetForTest() {
        table.clear();
        channelPairs.clear();
        pending.clear();
        holds.clear();
        erased.clear();
        work.clear();
        withdrawnReads.clear();
        driving = false;
        dispatchSet = false;
        StreamPipes.resetForTest();
    }

    static int size() {
        return table.size();
    }
}
