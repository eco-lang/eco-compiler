package eco.kernel.io.proc;

import eco.kernel.platform.KSlot;
import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.io.Errno;
import eco.kernel.io.Posix;
import eco.kernel.platform.EventLoop;
import eco.kernel.platform.Resume;
import eco.kernel.platform.Router;
import eco.kernel.platform.Task;
import eco.runtime.Closure;
import eco.runtime.Empty;
import eco.runtime.LongMap;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * The job table of the ChildProcess kernels: a port of system-kernel-cpp/src/eco-system/ChildProcess/
 * ChildProcess.cpp (and ChildProcess.hpp). A <em>job</em> is one child's entry: a <b>run</b> job belongs to
 * {@code ChildProcess.run}, which collects the child's output and completes its Task once both the exit
 * and the output are in; a <b>spawn</b> job belongs to a child the {@code ChildProcess} manager started.
 * The exit is reported by the child's wait thread ({@link Child#startWait}) and the output by the run's
 * collector thread; both post to the eco thread, record the event and call {@link #advance}, which
 * decides what the job does next, then drain the run queue (native {@code waitDrain}/{@code runOutputDrain}).
 *
 * <p>A job may have a runDuration timer: if it expires before the child exits, the child gets SIGTERM.
 * A job is <em>killed</em> once this code decided to end it early (expired timer, output past
 * {@code maxBytes}, {@code Process.kill}); a killed run fails with exit code -1. A job with a hold keeps
 * the program alive until it completes and releases it once, then.
 *
 * <p>Everything here runs on the eco thread except the collector and wait threads, which only read
 * descriptors and post plain data (E4).
 */
public final class ChildJobs {
    private ChildJobs() {}

    /** The longest runDuration that arms a timer, ms (kMaxRunDurationMs, Node's timer range). */
    public static final long MAX_RUN_DURATION_MS = 2147483647L;

    /** One child's entry ({@code ChildJob}, ChildProcess.hpp:49-84). */
    static final class Job {
        boolean spawn;
        Child child;
        boolean exited;
        int rawStatus;
        boolean waitFailed;
        EventLoop.Hold hold;
        /** The parked resume this job completes; null once taken (killed) or for a spawn not yet parked. */
        Resume resume;
        EventLoop.Timer timer;
        boolean killed;
        // run only
        Collector collector;
        boolean outputDone;
        boolean overflow;
        boolean stopRequested;
        byte[] out = new byte[0];
        byte[] err = new byte[0];
        // spawn only
        Router router;
        Object onExit;
    }

    private static final LongMap<Job> jobs = new LongMap<>();
    private static long nextId = 1;

    static Job find(long id) {
        return jobs.get(id);
    }

    static long insert(Job j) {
        long id = nextId++;
        jobs.put(id, j);
        return id;
    }

    // =============================================================================================
    // Output collector (collectRunOutput, ChildProcess.cpp:170-216)
    // =============================================================================================

    /** The state a run shares with its collector: the stop request and, for Posix, the wake pipe. */
    static final class Collector {
        final long jobId;
        final long maxBytes;
        final AtomicBoolean stop = new AtomicBoolean();
        int[] wake = {-1, -1};
        /** ProcessBuilder fallback: the streams, closed to stop the readers. */
        InputStream outStream, errStream;

        Collector(long jobId, long maxBytes) {
            this.jobId = jobId;
            this.maxBytes = maxBytes;
        }

        /** Closes the job's end of the wake pipe (the job is done with the collector). Eco thread. */
        void release() {
            if (wake[1] >= 0) {
                Posix.close(wake[1]);
                wake[1] = -1;
            }
        }

        /** Tells the collector to stop reading (a killed run whose child has exited). Eco thread. */
        void requestStop() {
            stop.set(true);
            if (wake[1] >= 0) {
                Posix.write(wake[1], new byte[] {1}, 0, 1);
            }
            closeQuietly(outStream);
            closeQuietly(errStream);
        }
    }

    private static void closeQuietly(InputStream s) {
        if (s != null) {
            try {
                s.close();
            } catch (IOException ignored) {
                // stopping
            }
        }
    }

    /** Posix collector: poll on stdout, stderr and the wake pipe; runs on its own platform thread. */
    private static void collectPosix(Collector c, int outFd, int errFd) {
        ByteArrayOutputStream out = new ByteArrayOutputStream(), err = new ByteArrayOutputStream();
        boolean outOpen = outFd >= 0, errOpen = errFd >= 0, overflow = false;
        byte[] buf = new byte[64 * 1024];
        try {
            while ((outOpen || errOpen) && !overflow) {
                int n = 0, iOut = -1, iErr = -1;
                int[] fds = new int[3];
                short[] ev = new short[3];
                if (outOpen) {
                    iOut = n;
                    fds[n] = outFd;
                    ev[n++] = Posix.POLLIN;
                }
                if (errOpen) {
                    iErr = n;
                    fds[n] = errFd;
                    ev[n++] = Posix.POLLIN;
                }
                int iWake = n;
                fds[n] = c.wake[0];
                ev[n++] = Posix.POLLIN;
                short[] rev;
                try {
                    rev = Posix.poll(java.util.Arrays.copyOf(fds, n), java.util.Arrays.copyOf(ev, n), -1);
                } catch (IOException e) {
                    break;
                }
                if (rev == null) {
                    continue;
                }
                if (rev[iWake] != 0) {
                    break;
                }
                short ready = (short) (Posix.POLLIN | Posix.POLLHUP | Posix.POLLERR | Posix.POLLNVAL);
                if (iOut >= 0 && (rev[iOut] & ready) != 0) {
                    outOpen = readInto(outFd, buf, out);
                }
                if (iErr >= 0 && (rev[iErr] & ready) != 0) {
                    errOpen = readInto(errFd, buf, err);
                }
                if (c.maxBytes > 0 && (out.size() > c.maxBytes || err.size() > c.maxBytes)) {
                    overflow = true;
                }
            }
        } finally {
            Posix.close(outFd);
            Posix.close(errFd);
            Posix.close(c.wake[0]);
        }
        post(c, out.toByteArray(), err.toByteArray(), overflow);
    }

    /** One read: false at end of file or on an error other than EINTR/EAGAIN. */
    private static boolean readInto(int fd, byte[] buf, ByteArrayOutputStream dst) {
        long k = Posix.read(fd, buf, buf.length);
        if (k > 0) {
            dst.write(buf, 0, (int) k);
            return true;
        }
        return k < 0 && (-k == Errno.EINTR || -k == Errno.EAGAIN);
    }

    /**
     * ProcessBuilder collector (the shape of native's Windows collector, ChildProcess.cpp:218-260): stderr
     * on a second thread, stdout on this one, each to end of file, an error, the other passing the limit,
     * or a stop (which closes the streams).
     */
    private static void collectJdk(Collector c) {
        ByteArrayOutputStream out = new ByteArrayOutputStream(), err = new ByteArrayOutputStream();
        AtomicBoolean over = new AtomicBoolean();
        Thread errReader = new Thread(() -> drainStream(c.errStream, err, c.maxBytes, over, c.stop), "eco-run-stderr");
        errReader.setDaemon(true);
        errReader.start();
        drainStream(c.outStream, out, c.maxBytes, over, c.stop);
        for (;;) {
            try {
                errReader.join();
                break;
            } catch (InterruptedException e) {
                // keep joining
            }
        }
        post(c, out.toByteArray(), err.toByteArray(), over.get());
    }

    private static void drainStream(InputStream in, ByteArrayOutputStream dst, long max, AtomicBoolean over,
            AtomicBoolean stop) {
        byte[] buf = new byte[64 * 1024];
        try {
            while (!over.get() && !stop.get()) {
                int k = in.read(buf);
                if (k < 0) {
                    break;
                }
                synchronized (dst) {
                    dst.write(buf, 0, k);
                }
                if (max > 0 && dst.size() > max) {
                    over.set(true);
                }
            }
        } catch (IOException e) {
            // an error ends the stream, as natively
        } finally {
            closeQuietly(in);
        }
    }

    /** Cuts both streams to the limit and posts them ({@code postRunOutput} + {@code runOutputDrain}). */
    private static void post(Collector c, byte[] out, byte[] err, boolean overflow) {
        byte[] o = out, e = err;
        if (c.maxBytes > 0) {
            if (o.length > c.maxBytes) {
                o = java.util.Arrays.copyOf(o, (int) c.maxBytes);
            }
            if (e.length > c.maxBytes) {
                e = java.util.Arrays.copyOf(e, (int) c.maxBytes);
            }
        }
        byte[] fo = o, fe = e;
        EventLoop.post(() -> {
            Job j = find(c.jobId);
            if (j == null) {
                return;
            }
            j.outputDone = true;
            j.overflow = overflow;
            j.out = fo;
            j.err = fe;
            advance(c.jobId);
            EventLoop.drain();
        });
    }

    /** Starts the collector for run job {@code jobId}; false when it cannot (the output is then empty). */
    private static boolean startCollector(Collector c, Child ch) {
        try {
            if (ch.posix()) {
                c.wake = Posix.pipe();
                int outFd = ch.outFd, errFd = ch.errFd;
                ch.outFd = ch.errFd = -1;   // the collector closes them
                Thread t = new Thread(() -> collectPosix(c, outFd, errFd), "eco-run-collector");
                t.setDaemon(true);
                t.start();
            } else {
                c.outStream = ch.stdout();
                c.errStream = ch.stderr();
                Thread t = new Thread(() -> collectJdk(c), "eco-run-collector");
                t.setDaemon(true);
                t.start();
            }
            return true;
        } catch (IOException | RuntimeException e) {
            ch.closePipes();
            return false;
        }
    }

    // =============================================================================================
    // Watching (startJobWatch, ChildProcess.cpp:578-617) and killing
    // =============================================================================================

    /**
     * Starts waiting for job {@code jobId}'s child and, for {@code 0 < runDurationMs <= 2^31-1}, arms its
     * runDuration timer (a longer one means no limit).
     */
    static void startWatch(long jobId, long runDurationMs) {
        Job j = find(jobId);
        if (j == null) {
            return;
        }
        long ms = runDurationMs > MAX_RUN_DURATION_MS ? 0 : runDurationMs;
        if (ms > 0) {
            j.timer = EventLoop.scheduleCallback((double) ms, () -> {
                Job jj = find(jobId);
                if (jj != null) {
                    jj.timer = null;   // fired: its hold is released by the loop
                    killRun(jobId);
                }
            });
        }
        Child ch = j.child;
        ch.startWait(status -> EventLoop.post(() -> {
            Job jj = find(jobId);
            if (jj == null) {
                return;
            }
            int raw = status;
            if (status != Integer.MIN_VALUE && ch.posix()) {
                raw = ch.reap();
            }
            jj.exited = true;
            jj.waitFailed = raw == Integer.MIN_VALUE;
            jj.rawStatus = jj.waitFailed ? 0 : raw;
            advance(jobId);
            EventLoop.drain();
        }));
    }

    /** {@code killJob}: marks the job killed and sends SIGTERM, unless its exit is already in. */
    static void killJob(long jobId) {
        Job j = find(jobId);
        if (j == null || j.exited) {
            return;
        }
        j.killed = true;
        j.child.signal(Posix.SIGTERM);
    }

    /** {@code killRun} (ChildProcess.cpp:280-289): a runDuration expiry or a killed run Task. */
    static void killRun(long jobId) {
        Job j = find(jobId);
        if (j == null) {
            return;
        }
        if (!j.exited) {
            killJob(jobId);
        } else if (!j.spawn && !j.outputDone) {
            j.killed = true;
            advance(jobId);
        }
    }

    /** {@code abandonJob}: ends and reaps the child, stops the collector, erases the job (hold not released). */
    static void abandon(long jobId) {
        Job j = find(jobId);
        if (j == null) {
            return;
        }
        if (j.timer != null) {
            EventLoop.withdraw(j.timer);
            j.timer = null;
        }
        j.child.abandon();
        if (j.collector != null) {
            j.collector.requestStop();
            j.collector.release();
        }
        jobs.remove(jobId);
    }

    // =============================================================================================
    // Completion
    // =============================================================================================

    private static int exitCodeFromStatus(int raw) {
        if (Posix.wifexited(raw)) {
            return Posix.wexitstatus(raw);
        }
        if (Posix.wifsignaled(raw)) {
            return 128 + Posix.wtermsig(raw);
        }
        return 1;
    }

    /** {@code completeRun} (ChildProcess.cpp:331-374). */
    private static void completeRun(long jobId) {
        Job j = jobs.remove(jobId);
        if (j == null) {
            return;
        }
        if (j.timer != null) {
            EventLoop.withdraw(j.timer);
        }
        if (j.collector != null) {
            j.collector.release();
        }
        boolean killed = j.killed || j.overflow;
        long code = -1;
        boolean success = false;
        if (!killed && !j.waitFailed && Posix.wifexited(j.rawStatus)) {
            code = Posix.wexitstatus(j.rawStatus);
            success = code == 0;
        }
        Resume r = j.resume;
        j.resume = null;
        if (r != null) {
            Task t = success
                    ? Task.succeed(Rt.tuple2(ElmBytes.wrap(j.out), ElmBytes.wrap(j.err)))
                    : Errno.failRun(1, "", code, j.out, j.err);
            r.resume(t);
        }
        if (j.hold != null) {
            j.hold.release();
        }
    }

    /** {@code completeSpawn} (ChildProcess.cpp:376-425). */
    private static void completeSpawn(long jobId) {
        Job j = jobs.remove(jobId);
        if (j == null) {
            return;
        }
        if (j.timer != null) {
            EventLoop.withdraw(j.timer);
        }
        long code = j.waitFailed ? -1 : exitCodeFromStatus(j.rawStatus);
        long sig = 0;
        if (!j.waitFailed && Posix.wifsignaled(j.rawStatus)) {
            sig = Posix.wtermsig(j.rawStatus);
        } else if (!j.waitFailed && !j.child.posix() && j.killed && code > 128 && code < 128 + 65) {
            sig = code - 128;   // ProcessBuilder fallback: the JDK's 128+n after our own signal
        }
        Resume r = j.resume;
        j.resume = null;
        if (r != null) {
            r.resume(Task.succeed(Empty.INSTANCE));
        }
        if (j.onExit != null && j.router != null) {
            j.router.sendToApp(new KSlot().set(Shapes.tuple2JJ(code, sig)).mapBy(j.onExit));
            EventLoop.drain();
        }
        if (j.hold != null) {
            j.hold.release();
        }
    }

    /** {@code advanceJob} (ChildProcess.cpp:427-450). */
    static void advance(long jobId) {
        Job j = find(jobId);
        if (j == null) {
            return;
        }
        if (j.spawn) {
            if (j.exited) {
                completeSpawn(jobId);
            }
            return;
        }
        if (j.outputDone && j.overflow && !j.exited && !j.killed) {
            killJob(jobId);
        }
        j = find(jobId);
        if (j == null) {
            return;
        }
        if (j.exited && !j.outputDone && j.killed && !j.stopRequested && j.collector != null) {
            j.stopRequested = true;
            j.collector.requestStop();
        }
        if (j.exited && j.outputDone) {
            completeRun(jobId);
        }
    }

    // =============================================================================================
    // run (childProcessRunBody, ChildProcess.cpp:643-745)
    // =============================================================================================

    /**
     * The Task of one {@code ChildProcess.run}: each time it runs, starts the child (stdin the null device,
     * stdout and stderr pipes) and completes once its exit and output are in: succeeds with
     * {@code ( stdout, stderr )} on exit status 0 and not killed; fails with the RunErr kind 0 (errno name)
     * when the child cannot start, else kind 1 with the exit status, or -1 for a death by signal, a killed
     * job or a failed wait. Killing the Task kills the job (SIGTERM, or, once the child has exited, stops
     * waiting for the output); the job keeps the program alive until it completes.
     */
    public static Task run(SpawnSpec spec, long maxBytes, long runMs) {
        return Task.binding(resume -> {
            Child ch = Child.spawn(spec, Child.Stdio.RUN_PIPES, false);
            if (ch.err != 0) {
                resume.resume(Errno.failRun(0, Errno.name(ch.err), 0, new byte[0], new byte[0]));
                return null;
            }
            Job job = new Job();
            job.child = ch;
            long jobId = insert(job);
            job.collector = new Collector(jobId, maxBytes > 0 ? maxBytes : 0);
            job.resume = resume;
            job.hold = EventLoop.acquireHold(EventLoop.HoldKind.TASK, "ChildProcess.run");
            try {
                if (!startCollector(job.collector, ch)) {
                    job.outputDone = true;
                }
                startWatch(jobId, runMs);
            } catch (RuntimeException | Error e) {
                abandon(jobId);
                job.hold.release();
                throw e;
            }
            return () -> {
                Job j = find(jobId);
                if (j != null) {
                    j.resume = null;   // the kill takes the resume first (KillHandle.cpp)
                    killRun(jobId);
                }
            };
        });
    }

    // =============================================================================================
    // spawn (used by the manager)
    // =============================================================================================

    /** Inserts a spawn job for {@code ch} and starts watching it; returns the job id. */
    static long insertSpawn(Child ch, Router router, Object onExit, boolean holds, long runDurationMs) {
        Job job = new Job();
        job.spawn = true;
        job.child = ch;
        job.router = router;
        job.onExit = onExit;
        if (holds) {
            job.hold = EventLoop.acquireHold(EventLoop.HoldKind.TASK, "ChildProcess.spawn");
        }
        long id = insert(job);
        try {
            startWatch(id, runDurationMs);
        } catch (RuntimeException | Error e) {
            abandon(id);
            if (job.hold != null) {
                job.hold.release();
            }
            throw e;
        }
        return id;
    }

    /**
     * The body of the Elm process standing for spawned child {@code jobId} ({@code childBody},
     * ChildProcessManager.cpp:47-66): parks until the child ends (no hold of its own: the job holds);
     * completes at once when there is no such job; killing it sends the child SIGTERM.
     */
    static Task childBody(long jobId) {
        return Task.binding(resume -> {
            Job j = find(jobId);
            if (j == null) {
                resume.resume(Task.succeed(Empty.INSTANCE));
                return null;
            }
            j.resume = resume;
            return () -> {
                Job jj = find(jobId);
                if (jj != null) {
                    jj.resume = null;
                    killJob(jobId);
                }
            };
        });
    }

    /** The number of live jobs (self-tests). */
    static int size() {
        return jobs.size();
    }
}
