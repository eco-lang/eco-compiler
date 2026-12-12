package eco.kernel.platform;

import eco.runtime.Closure;
import eco.runtime.DebugOutput;
import eco.runtime.Empty;
import java.util.ArrayDeque;
import java.util.Comparator;
import java.util.TreeSet;
import java.util.concurrent.locks.LockSupport;

/**
 * Elm's scheduler on the JVM: the run queue, the stepper, timers and the event loop
 * (runtime/src/platform/Scheduler.cpp and TimerService.cpp; design_docs/theory/runtime/
 * scheduler-and-services.md). A port of the native scheduler's observable behaviour, step for step,
 * so that {@code Debug.log} output comes out in the native order.
 *
 * <p>Everything here runs on the one thread that runs the Elm program (the eco thread of
 * {@code EcoMain}); nothing is synchronised, and no other thread ever touches Elm values. Natively
 * timers wait on a worker thread that hands plain tokens back; here the loop itself keeps the timers
 * in a priority queue ordered by deadline (then by scheduling order, as the native multimap orders
 * equal deadlines) on the monotonic clock, and sleeps until the earliest one when there is nothing
 * to run.
 *
 * <p>Liveness is the native rule (LIVE_001..006): the loop exits when the run queue is empty and no
 * hold remains. The only hold elm/core takes is a pending {@code Process.sleep} timer, released
 * after its resume has been delivered.
 *
 * <p>No recursion grows with the number of steps: an {@code andThen} chain of any length is stepped
 * by the loop in {@link #run}, one frame push or pop per iteration.
 */
public final class EventLoop {
    private EventLoop() {}

    /** The text natively written for a Fail that reaches the bottom of its process (SCHED_002, Scheduler.cpp:1015-1019). */
    static final String UNHANDLED_FAIL =
            "[eco-runtime] unhandled top-level Task.fail (no surrounding Task.onError) — failure value dropped\n";

    /** Node's largest timer delay; outside it (or NaN, infinite) a sleep lasts 1 ms (TimerService::sanitizeDelayMs). */
    static final double NODE_MAX_DELAY_MS = 2147483647.0;

    /** One run-queue entry: a process and the version it had when queued. */
    private record Entry(ElmProcess process, int version) {}

    /** A pending timer: its deadline on {@link System#nanoTime}, its order of scheduling, its resume. */
    public static final class Timer {
        final long deadline;
        final long seq;
        final Resume resume;

        Timer(long deadline, long seq, Resume resume) {
            this.deadline = deadline;
            this.seq = seq;
            this.resume = resume;
        }
    }

    private static final ArrayDeque<Entry> runQueue = new ArrayDeque<>();
    private static final TreeSet<Timer> timers = new TreeSet<>(
            Comparator.<Timer>comparingLong(t -> t.deadline).thenComparingLong(t -> t.seq));
    private static long nextProcessId;
    private static long nextTimerSeq;
    private static long resumeSerial;
    private static int holds;

    /** Forgets every process, queued entry and timer (self-tests that run several programs in one JVM). */
    public static void reset() {
        runQueue.clear();
        timers.clear();
        nextProcessId = 0;
        nextTimerSeq = 0;
        resumeSerial = 0;
        holds = 0;
    }

    // --- Processes ---------------------------------------------------------------------------------

    /** {@code Scheduler::rawSpawn}: a new process with root {@code task}, queued (not run). */
    public static ElmProcess rawSpawn(Task task) {
        ElmProcess p = new ElmProcess(nextProcessId++, task);
        enqueue(p);
        return p;
    }

    /** {@code Scheduler::enqueue}: puts the process's current version on the run queue; never runs it. */
    static void enqueue(ElmProcess p) {
        runQueue.add(new Entry(p, p.version));
    }

    /** {@code resumeEvaluator}: gives {@code p} root {@code task} and queues it. */
    static void resumeProcess(ElmProcess p, Task task) {
        resumeSerial++;
        setRoot(p, task);
        enqueue(p);
    }

    /** {@code Scheduler::rawSend}: appends {@code msg} to the mailbox of a live process and queues it. */
    public static void rawSend(ElmProcess p, Object msg) {
        if (!p.live) {
            return;
        }
        p.mailbox.addLast(msg);
        p.version++;
        enqueue(p);
    }

    /** Makes {@code p} an effect manager's self-process: its messages go to {@code handler}. */
    public static void registerSelfProcess(ElmProcess p, java.util.function.Consumer<Object> handler) {
        p.selfHandler = handler;
    }

    /** {@code Scheduler.spawn}: a Binding that, each time it is stepped, spawns {@code task} and succeeds with the process. */
    public static Task spawnTask(Object task) {
        Task t = Task.asTask(task);
        return Task.binding(resume -> {
            ElmProcess child = rawSpawn(t);
            resume.resume(Task.succeed(child));
            return null;
        });
    }

    /**
     * {@code Scheduler.kill}: a Binding that, each time it is stepped, stops {@code process}
     * ({@code killBindingBody}): a process parked on a Binding has its kill handle called; then the
     * process takes no further step, whether it was parked or queued, unless it is the process
     * running the kill (as in elm/core, a process killing itself is not stopped). Succeeds with ().
     */
    public static Task killTask(Object process) {
        ElmProcess target = (ElmProcess) process;
        return Task.binding(resume -> {
            if (target.live) {
                Task root = target.root;
                if (root != null && root.ctor == Task.BINDING && target.kill != null) {
                    target.kill.run();
                }
            }
            if (target.stepping == 0) {
                finished(target);
            }
            resume.resume(Task.succeed(Empty.INSTANCE));
            return null;
        });
    }

    private static void setRoot(ElmProcess p, Task task) {
        p.root = task;
        p.kill = null;
        p.version++;
    }

    /** {@code processFinished} / {@code processKilled}: the process leaves the table; its queue entries are dropped. */
    private static void finished(ElmProcess p) {
        p.live = false;
        p.selfHandler = null;
    }

    // --- Stepping ----------------------------------------------------------------------------------

    /**
     * {@code Scheduler::drain}: steps queued processes until the queue is empty. Re-entrant: an
     * effect dispatch inside a step drains the same queue (scheduler-and-services.md "The run queue
     * and the event loop").
     */
    public static void drain() {
        Entry e;
        while ((e = runQueue.pollFirst()) != null) {
            step(e);
        }
    }

    private static void step(Entry e) {
        ElmProcess p = e.process();
        // A finished or killed process takes no step. A stale entry whose process is parked on a
        // Binding is dropped: that process runs again only when resumed (stepProcess).
        if (!p.live) {
            return;
        }
        if (e.version() != p.version && p.root != null && p.root.ctor == Task.BINDING) {
            return;
        }
        p.stepping++;
        try {
            run(p);
        } finally {
            p.stepping--;
        }
    }

    /** The body of {@code Scheduler::stepProcess}. */
    private static void run(ElmProcess p) {
        while (true) {
            Task task = p.root;
            if (task == null) {
                finished(p);
                return;
            }
            switch (task.ctor) {
                case Task.SUCCEED, Task.FAIL -> {
                    ElmProcess.Frame frame = popMatching(p, task.ctor);
                    if (frame == null) {
                        if (task.ctor == Task.FAIL) {
                            System.out.flush();
                            DebugOutput.write(UNHANDLED_FAIL);
                        }
                        finished(p);
                        return;
                    }
                    setRoot(p, Task.asTask(Closure.apply1(frame.callback(), task.value)));
                }
                case Task.AND_THEN, Task.ON_ERROR -> {
                    int expected = task.ctor == Task.AND_THEN ? Task.SUCCEED : Task.FAIL;
                    p.stack = new ElmProcess.Frame(expected, task.callback, p.stack);
                    p.version++;
                    setRoot(p, task.task);
                }
                case Task.BINDING -> {
                    int versionBefore = p.version;
                    long resumesBefore = resumeSerial;
                    Runnable kill = ((Binding) task.callback).start(new Resume(p));
                    // A body that resumed this process synchronously has queued the resumed version;
                    // parking it now would hide that version.
                    if (resumeSerial != resumesBefore && p.version != versionBefore) {
                        return;
                    }
                    if (p.root == task) {
                        // The kill handle goes on this run (natively a copy of the Binding), never on the Task.
                        p.kill = kill;
                        p.version++;
                    }
                    return;
                }
                case Task.RECEIVE -> {
                    if (p.mailbox.isEmpty()) {
                        return;
                    }
                    Object msg = p.mailbox.pollFirst();
                    p.version++;
                    if (p.selfHandler != null) {
                        // A self-message handler replaces the Receive callback; the root stays the Receive.
                        p.selfHandler.accept(msg);
                        continue;
                    }
                    setRoot(p, Task.asTask(Closure.apply1(task.callback, msg)));
                }
                default -> {
                    finished(p);
                    return;
                }
            }
        }
    }

    /**
     * {@code popStackMatching}: drops frames down to the nearest one expecting {@code ctor} (a
     * Succeed skips OnError frames, a Fail skips AndThen frames) and returns it, or null with the
     * stack emptied.
     */
    private static ElmProcess.Frame popMatching(ElmProcess p, int ctor) {
        ElmProcess.Frame f = p.stack;
        while (f != null) {
            if (f.expected() == ctor) {
                p.stack = f.next();
                p.version++;
                return f;
            }
            f = f.next();
        }
        p.stack = null;
        p.version++;
        return null;
    }

    // --- Timers and holds --------------------------------------------------------------------------

    /** {@code TimerService::sanitizeDelayMs}: NaN, infinite or beyond Node's range is 1 ms; anything else, including 0 and negative, unchanged. */
    public static double sanitizeDelayMs(double millis) {
        if (!Double.isFinite(millis) || Math.abs(millis) > NODE_MAX_DELAY_MS) {
            return 1.0;
        }
        return millis;
    }

    /**
     * Parks {@code resume} under a hold and schedules a timer that resumes it with
     * {@code Task.succeed ()} after {@code millis} ms ({@code parkResume} + {@code TimerService::schedule}).
     */
    public static Timer schedule(double millis, Resume resume) {
        long delayNanos = (long) (millis * 1_000_000.0);
        Timer t = new Timer(System.nanoTime() + delayNanos, nextTimerSeq++, resume);
        timers.add(t);
        holds++;
        return t;
    }

    /** {@code withdrawParkedTimer}: cancels a timer that has not fired and releases its hold; otherwise nothing. */
    public static void withdraw(Timer t) {
        if (timers.remove(t)) {
            holds--;
        }
    }

    /** {@code processReadyAsync}: resumes every timer whose deadline has passed, earliest first, releasing each hold after its resume. */
    private static void fireDueTimers() {
        long now = System.nanoTime();
        while (!timers.isEmpty()) {
            Timer t = timers.first();
            if (t.deadline - now > 0) {
                break;
            }
            timers.pollFirst();
            t.resume.resume(Task.succeed(Empty.INSTANCE));
            holds--;
        }
    }

    /** The number of holds (pending timers) still open. */
    public static int holds() {
        return holds;
    }

    /** Whether the run queue is empty. */
    public static boolean idle() {
        return runQueue.isEmpty();
    }

    /**
     * {@code Scheduler::runEventLoop}: drain, deliver fired timers, and either repeat, exit (nothing
     * queued and no hold left) or sleep until the next deadline.
     */
    public static void runEventLoop() {
        while (true) {
            drain();
            fireDueTimers();
            if (!runQueue.isEmpty()) {
                continue;
            }
            if (holds == 0 || timers.isEmpty()) {
                return;
            }
            long wait = timers.first().deadline - System.nanoTime();
            if (wait > 0) {
                LockSupport.parkNanos(wait);
            }
        }
    }
}
