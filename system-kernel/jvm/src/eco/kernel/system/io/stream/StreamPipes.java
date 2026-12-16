package eco.kernel.system.io.stream;

import eco.kernel.system.io.stream.StreamTable.Kind;
import eco.kernel.system.io.stream.StreamTable.Pair;
import eco.kernel.system.io.stream.StreamTable.PendingWrite;
import eco.kernel.system.io.stream.StreamTable.RState;
import eco.kernel.system.io.stream.StreamTable.WState;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.KSlot;
import eco.runtime.platform.Task;
import eco.runtime.Empty;
import eco.runtime.LongMap;

/**
 * Pipes: {@code pipeThrough}, {@code pipeTo} and {@code pipeStreams} (port of system-kernel/src/
 * eco-system/Stream/StreamPipe.cpp). A pipe owns the readable side of its source and the writable side of its
 * destination until it finishes; it has no thread, only an item on the pump driver's work list. Each run takes
 * the first step that applies (the file comment of StreamPipe.cpp lists them) and repeats while it progresses.
 * Liveness: each channel request a pipe issues is a held token; a pipe over in-memory pairs and a parked
 * {@code pipeTo} hold nothing. Eco thread only.
 */
final class StreamPipes {
    private StreamPipes() {}

    private static final class Pipe {
        final long src;
        final long dst;
        final long token;
        boolean closingDst;

        Pipe(long src, long dst, long token) {
            this.src = src;
            this.dst = dst;
            this.token = token;
        }
    }

    private static final LongMap<Pipe> pipes = new LongMap<>();
    private static long nextId = 1;

    /** {@code dstCanAccept}. */
    private static boolean dstCanAccept(Pair d) {
        return d != null && d.w == WState.OPEN && d.waitingForRoom.isEmpty() && d.writeQ.size() < d.writeCap;
    }

    /** {@code pushIntoDst}: an accepted write that needs no completion; a sink gets a held channel write. */
    private static void pushIntoDst(Pair d, KSlot v) {
        if (d.kind == Kind.CHANNEL_SINK) {
            byte[] bytes = d.textSink ? StreamTable.toUtf8(v.ref) : StreamTable.toBytes(v.ref);
            long req = StreamTable.heldToken("StreamPipe.write");
            d.writeQ.add(new PendingWrite(req, null, true, true));
            d.channel.requestWrite(req, bytes);
            return;
        }
        d.writeQ.add(new PendingWrite(0, v, true, false));
    }

    /** {@code closeDst}. */
    private static void closeDst(Pair d) {
        d.w = WState.CLOSING;
        if (d.kind == Kind.CHANNEL_SINK) {
            long req = StreamTable.heldToken("StreamPipe.close");
            d.closeToken = req;
            d.closeCounted = true;
            d.channel.close(req);
        }
    }

    /** {@code finishPipe}. */
    private static void finish(long pid, boolean ok, String reason) {
        Pipe pp = pipes.remove(pid);
        if (pp == null) {
            return;
        }
        Pair s = StreamTable.find(pp.src);
        if (s != null && s.pipeOutId == pid) {
            s.pipeOutId = 0;
            s.pipedOut = false;
            --s.pipeRefs;
        }
        Pair d = StreamTable.find(pp.dst);
        if (d != null && d.pipeInId == pid) {
            d.pipeInId = 0;
            d.pipedIn = false;
            --d.pipeRefs;
        }
        if (pp.token != 0) {
            if (ok) {
                StreamTable.completeOk(pp.token, false, Empty.INSTANCE);
            } else {
                StreamTable.completeErr(pp.token, false, StreamTable.SERR_CANCELLED, reason);
            }
        }
        StreamTable.pump(pp.src);
        StreamTable.pump(pp.dst);
    }

    /** {@code createPipe}. */
    private static long create(long src, long dst, long token) {
        long pid = nextId++;
        pipes.put(pid, new Pipe(src, dst, token));
        Pair s = StreamTable.find(src);
        if (s != null) {
            s.pipedOut = true;
            s.pipeOutId = pid;
            ++s.pipeRefs;
        }
        Pair d = StreamTable.find(dst);
        if (d != null) {
            d.pipedIn = true;
            d.pipeInId = pid;
            ++d.pipeRefs;
        }
        return pid;
    }

    /** {@code streamPipeDemand}. */
    static boolean demand(Pair src) {
        if (src.pipeOutId == 0) {
            return false;
        }
        Pipe pp = pipes.get(src.pipeOutId);
        if (pp == null || pp.closingDst) {
            return false;
        }
        return dstCanAccept(StreamTable.find(pp.dst));
    }

    /** {@code streamRunPipe} (StreamPipe.cpp:183-298). */
    static void run(long pid) {
        while (true) {
            Pipe pp = pipes.get(pid);
            if (pp == null) {
                return;
            }
            Pair s = StreamTable.find(pp.src);
            Pair d = StreamTable.find(pp.dst);

            if (pp.closingDst) {
                String erasedReason = d == null ? StreamTable.erasedWriteReason(pp.dst) : null;
                if (d == null && erasedReason != null) {
                    finish(pid, false, erasedReason);
                } else if (d == null || d.w == WState.CLOSED) {
                    finish(pid, true, "");
                } else if (d.w == WState.ERRORED) {
                    finish(pid, false, d.wReason);
                }
                return;
            }

            if (d == null || d.w != WState.OPEN) {
                String reason = Reasons.WRITABLE_CLOSED;
                if (d != null && d.w == WState.ERRORED) {
                    reason = d.wReason;
                } else if (d == null) {
                    String er = StreamTable.erasedWriteReason(pp.dst);
                    if (er != null) {
                        reason = er;
                    }
                }
                finish(pid, false, reason);
                StreamTable.cancelReadableNow(pp.src, reason);
                return;
            }

            String srcReason = s != null ? (s.r == RState.ERRORED ? s.rReason : null)
                    : StreamTable.erasedReadReason(pp.src);
            if (srcReason != null) {
                finish(pid, false, srcReason);
                StreamTable.cancelWritableNow(pp.dst, srcReason);
                return;
            }

            if (s != null && !s.readQ.isEmpty() && dstCanAccept(d) && d.kind == Kind.CHANNEL_SINK
                    && d.mapFn != null) {
                KSlot v = s.readQ.pollFirst();
                StreamTable.Wire wire = StreamTable.mapForSink(d.mapFn, v);
                Pair dd = StreamTable.find(pp.dst);
                if (dd != null && dd.w == WState.OPEN && dd.channel != null) {
                    long req = StreamTable.heldToken("StreamPipe.write");
                    dd.writeQ.add(new PendingWrite(req, null, true, true));
                    dd.channel.requestWriteTagged(req, wire.tag(), wire.text(), wire.bytes());
                }
                StreamTable.pump(pp.src);
                StreamTable.pump(pp.dst);
                continue;
            }
            if (s != null && !s.readQ.isEmpty() && dstCanAccept(d)) {
                KSlot v = s.readQ.pollFirst();
                pushIntoDst(d, v);
                StreamTable.pump(pp.src);
                StreamTable.pump(pp.dst);
                continue;
            }

            boolean srcDone = s == null || (s.r == RState.CLOSED && s.readQ.isEmpty() && s.rawQ.isEmpty()
                    && s.parkedReadToken == 0);
            if (srcDone) {
                pp.closingDst = true;
                closeDst(d);
                StreamTable.pump(pp.dst);
                continue;
            }

            if (s.kind != Kind.CHANNEL_SOURCE && s.kind != Kind.CHANNEL_SINK && s.r == RState.OPEN
                    && s.readQ.isEmpty() && !s.writeQ.isEmpty() && dstCanAccept(d)) {
                StreamTable.pump(pp.src);
                return;
            }

            if (s.kind == Kind.MAPPED_SOURCE && s.r == RState.OPEN && s.readQ.isEmpty() && dstCanAccept(d)) {
                if (!s.rawQ.isEmpty()) {
                    StreamTable.pump(pp.src);
                } else if (s.readInFlight != 0 && s.readInFlightHold == null) {
                    s.readInFlightHold = EventLoop.acquireHold(EventLoop.HoldKind.TASK,
                            "StreamPipe.mappedReadAhead");
                } else if (s.readInFlight == 0) {
                    StreamTable.mappedMaybeRead(pp.src);
                }
                return;
            }

            if (s.kind == Kind.CHANNEL_SOURCE && s.r == RState.OPEN && s.parkedReadToken == 0
                    && s.readQ.isEmpty() && dstCanAccept(d) && s.channel != null) {
                long req = StreamTable.heldToken("StreamPipe.read");
                s.parkedReadToken = req;
                s.parkedReadCounted = true;
                if (s.chanReadTok == 0) {
                    s.chanReadTok = req;
                    s.channel.requestRead(req, StreamTable.CHANNEL_READ_CHUNK);
                }
            }
            return;
        }
    }

    /** {@code pipeStreams}. */
    static boolean pipeStreams(long src, long dst) {
        Pair s = StreamTable.find(src);
        Pair d = StreamTable.find(dst);
        if ((s != null && StreamTable.readLocked(s)) || (d != null && StreamTable.writeLocked(d))) {
            return false;
        }
        StreamTable.schedulePipe(create(src, dst, 0));
        return true;
    }

    /** {@code streamPipeThroughBody}: succeeds once the pipe is started. */
    static Task pipeThrough(long dst, long src) {
        return Task.binding(resume -> {
            Pair s = StreamTable.find(src);
            Pair d = StreamTable.find(dst);
            if ((s != null && StreamTable.readLocked(s)) || (d != null && StreamTable.writeLocked(d))) {
                resume.resume(StreamTable.failSErr(StreamTable.SERR_LOCKED, ""));
                return null;
            }
            StreamTable.schedulePipe(create(src, dst, 0));
            resume.resume(StreamTable.succeedUnit());
            return null;
        });
    }

    /** {@code streamPipeToBody}: parks until the pipe finishes; the park holds nothing. */
    static Task pipeTo(long dst, long src) {
        return Task.binding(resume -> {
            Pair s = StreamTable.find(src);
            Pair d = StreamTable.find(dst);
            if ((s != null && StreamTable.readLocked(s)) || (d != null && StreamTable.writeLocked(d))) {
                resume.resume(StreamTable.failSErr(StreamTable.SERR_LOCKED, ""));
                return null;
            }
            long token = StreamTable.registerPending(resume);
            StreamTable.schedulePipe(create(src, dst, token));
            return null;
        });
    }

    static void resetForTest() {
        pipes.clear();
    }
}
