package eco.kernel.system.io.proc;

import eco.runtime.platform.KSlot;
import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.system.io.Errno;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Resume;
import eco.runtime.platform.Router;
import eco.runtime.platform.Task;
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
 * The job table of the ChildProcess kernels: a port of system-kernel/src/eco-system/ChildProcess/
 * ChildProcess.cpp (and ChildProcess.hpp). A <em>job</em> is one child's entry: a <b>run</b> job belongs to
 * {@code ChildProcess.run}, which collects the child's output and completes its Task once both the exit
 * and the output are in; a <b>spawn</b> job belongs to a child the {@code ChildProcess} manager started.
 * The exit is reported by the child's wait thread ({@link Child#startWait}) and the output by the run's
 * collector (one reader per stream); both post to the eco thread, record the event and call {@link #advance}, which
 * decides what the job does next, then drain the run queue (native {@code waitDrain}/{@code runOutputDrain}).
 *
 * <p>A job may have a runDuration timer: if it expires before the child exits, the child gets SIGTERM.
 * A job is <em>killed</em> once this code decided to end it early (expired timer, output past
 * {@code maxBytes}, {@code Process.kill}); a killed run fails with exit code -1. A job with a hold keeps
 * the program alive until it completes and releases it once, then.
 *
 * <p>Everything here runs on the eco thread except the collector's readers and the wait threads, which only
 * read streams and post plain data (E4).
 *
 * <p>JVM difference: the exit value is the JDK's ({@link Child#startWait}), so a death by signal {@code n}
 * reads as exit status {@code 128+n}: a run fails with that status, not -1, and a spawned child's
 * {@code onExit} gets {@code ( 128+n, 0 )}, not {@code ( 128+n, n )}, unless this code sent the signal
 * ({@link #completeSpawn}).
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
        /** The JDK's exit value ({@link Child#startWait}); stands for native's raw wait status. */
        long exitValue;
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
    // Output collector (collectRunOutput, ChildProcess.cpp:170-260)
    // =============================================================================================

    /**
     * A run's output collector: one reader per stream, on virtual threads, each to end of file or an error
     * (the shape of native's Windows collector, ChildProcess.cpp:218-260; the POSIX one polls both pipes on
     * one thread, which the JDK has no API for). It posts once ({@code postRunOutput}): when both streams
     * ended, when one passed {@code maxBytes} (both are then closed, as the POSIX collector closes both
     * pipes), or at a stop request (a killed run whose child has exited while something still holds the
     * pipes, native's wake pipe), with what was read until then.
     */
    static final class Collector {
        final long jobId;
        final long maxBytes;
        private final ByteArrayOutputStream out = new ByteArrayOutputStream(), err = new ByteArrayOutputStream();
        private InputStream outStream, errStream;
        /** Readers still reading; guarded by this. */
        private int open = 2;
        /** Whether the output was posted; guarded by this. */
        private boolean posted;

        Collector(long jobId, long maxBytes) {
            this.jobId = jobId;
            this.maxBytes = maxBytes;
        }

        /** Starts the two readers. Eco thread. */
        void start(InputStream o, InputStream e) {
            outStream = o;
            errStream = e;
            Thread.ofVirtual().name("eco-run-stdout").start(() -> read(o, out));
            Thread.ofVirtual().name("eco-run-stderr").start(() -> read(e, err));
        }

        /**
         * Reads {@code in} to its end. JVM difference (design_docs/theory/backend/jvm-backend.md, "Child pipes
         * after its exit"): at the child's exit the JDK drains what is buffered and closes the pipe, unless a
         * read holds the stream's monitor then ({@code ProcessImpl.ProcessPipeInputStream.processExited}).
         * Holding the monitor for the whole loop keeps the pipe open to its real end of file, as natively,
         * whenever the loop started before the exit; a child that exits first (within milliseconds of its
         * start) has its output cut there, and what a background grandchild writes later is lost.
         */
        private void read(InputStream in, ByteArrayOutputStream dst) {
            byte[] buf = new byte[64 * 1024];
            try {
                synchronized (in) {
                    for (;;) {
                        int k = in.read(buf);
                        if (k < 0) {
                            break;
                        }
                        synchronized (this) {
                            if (posted) {
                                return;
                            }
                            dst.write(buf, 0, k);
                            if (maxBytes > 0 && dst.size() > maxBytes) {
                                finish(true);
                                return;
                            }
                        }
                    }
                }
            } catch (IOException e) {
                // an error ends the stream, as natively (readInto)
            } finally {
                closeQuietly(in);
            }
            synchronized (this) {
                if (--open == 0) {
                    finish(false);
                }
            }
        }

        /** Posts the output once and closes both streams. Holds this. */
        private void finish(boolean overflow) {
            if (posted) {
                return;
            }
            posted = true;
            closeQuietly(outStream);
            closeQuietly(errStream);
            post(this, out.toByteArray(), err.toByteArray(), overflow);
        }

        /** Tells the collector to stop reading (a killed run whose child has exited). Eco thread. */
        synchronized void requestStop() {
            finish(false);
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

    /** Starts the collector for a run job; false when it cannot (the output is then empty). */
    private static boolean startCollector(Collector c, Child ch) {
        try {
            c.start(ch.stdout(), ch.stderr());
            return true;
        } catch (RuntimeException e) {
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
        j.child.startWait(value -> EventLoop.post(() -> {
            Job jj = find(jobId);
            if (jj == null) {
                return;
            }
            jj.exited = true;
            jj.exitValue = value;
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
        j.child.signal(Child.SIGTERM);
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
        }
        jobs.remove(jobId);
    }

    // =============================================================================================
    // Completion
    // =============================================================================================

    /** {@code completeRun} (ChildProcess.cpp:331-374). */
    private static void completeRun(long jobId) {
        Job j = jobs.remove(jobId);
        if (j == null) {
            return;
        }
        if (j.timer != null) {
            EventLoop.withdraw(j.timer);
        }
        boolean killed = j.killed || j.overflow;
        long code = -1;
        boolean success = false;
        if (!killed) {
            // JVM difference: a death by signal n is the exit value 128+n here, -1 natively (class comment).
            code = j.exitValue;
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
        // exitCodeFromStatus (WaitService.cpp:25-35): the JDK's value already is 128+n for a death by signal n.
        long code = j.exitValue;
        long sig = 0;
        if (!Child.WINDOWS && j.killed && code > 128 && code < 128 + 65) {
            // JVM difference: the signal is known only when this code sent it (class comment).
            sig = code - 128;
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
     * when the child cannot start, else kind 1 with the exit status (128+n for a death by signal n, a JVM
     * difference: -1 natively), or -1 for a killed job. Killing the Task kills the job (SIGTERM, or, once the child has exited, stops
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
