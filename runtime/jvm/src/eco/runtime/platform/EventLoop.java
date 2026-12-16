package eco.runtime.platform;

import eco.runtime.Closure;
import eco.runtime.DebugOutput;
import eco.runtime.Empty;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.TreeSet;
import java.util.concurrent.Callable;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.locks.LockSupport;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;

/**
 * Elm's scheduler on the JVM: the run queue, the stepper, timers, holds, the completion inbox and
 * the event loop (runtime/src/platform/Scheduler.cpp and TimerService.cpp; design_docs/theory/
 * runtime/scheduler-and-services.md; the kernel author's guide is
 * design_docs/jvm-backend/kernels-and-platform.md §2). A port of the native scheduler's observable behaviour,
 * step for step, so that {@code Debug.log} output comes out in the native order.
 *
 * <p><b>Threads (E4).</b> One thread, the <em>eco thread</em>, runs the Elm program and is the only
 * thread that touches Elm values, the run queue, processes, timers and effect managers. Other
 * threads (service threads: virtual threads started by {@link #runOnService}) may only call
 * {@link #post}, {@link Hold#release}, {@link #acquireHold} and {@link #wake}; everything else here is
 * eco-thread only and unsynchronised.
 *
 * <p><b>Liveness</b> is the native rule (Scheduler.cpp:705-786, LIVE_001..006): the loop returns when
 * the run queue is empty, the inbox is empty, no async source is ready and no hold is live, and no
 * quiescence listener delivers anything. A hold is one reason to stay alive (a pending timer, service
 * work in flight, an open server, an open port subscription...): {@link #acquireHold} takes one, and
 * {@link Hold#release} gives it back exactly once.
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

    // =============================================================================================
    // Holds
    // =============================================================================================

    /**
     * Why a hold exists (runtime/src/platform/Liveness.hpp:44 {@code HoldKind}). Every kind keeps the
     * loop alive the same way; {@link #HOST} holds do not make the program count as busy to an
     * embedding host ({@link #busy}).
     */
    public enum HoldKind { TASK, SUBSCRIPTION, ITEM, HOST, PORT }

    /**
     * One unit of program liveness (native {@code LivenessHold}, Liveness.hpp:64-104). Obtained from
     * {@link #acquireHold}; {@link #release} gives it back. Releasing is idempotent: the first call
     * releases, later calls do nothing (native census builds abort on a double release; here a hold is
     * an object, so a second release cannot release someone else's). Any thread may release.
     */
    public static final class Hold {
        private final long token;
        private final HoldKind kind;
        private final String why;
        private final long generation;
        private final AtomicBoolean released = new AtomicBoolean();

        Hold(long token, HoldKind kind, String why, long generation) {
            this.token = token;
            this.kind = kind;
            this.why = why;
            this.generation = generation;
        }

        /** Releases the hold, once, and wakes the loop (Scheduler::releaseHold, Scheduler.cpp:1173). Any thread. */
        public void release() {
            if (!released.compareAndSet(false, true)) {
                return;
            }
            if (generation != EventLoop.generation) {
                return; // voided by a reset (Liveness.hpp: "A heap reset ... voids every live hold")
            }
            liveHolds.decrementAndGet();
            if (kind == HoldKind.HOST) {
                hostHolds.decrementAndGet();
            }
            wake();
        }

        /** Whether {@link #release} has been called. */
        public boolean isReleased() {
            return released.get();
        }

        /** The token: a number unique for the run (native {@code HoldToken}, free-standing bit set). */
        public long token() {
            return token;
        }

        /** The kind given at acquisition. */
        public HoldKind kind() {
            return kind;
        }

        /** The reason given at acquisition (for liveness reports). */
        public String why() {
            return why;
        }

        @Override
        public String toString() {
            return "Hold[" + kind + " " + why + (released.get() ? " released]" : "]");
        }
    }

    private static final AtomicInteger liveHolds = new AtomicInteger();
    private static final AtomicInteger hostHolds = new AtomicInteger();
    private static final AtomicLong nextHoldToken = new AtomicLong(1);
    /** Bumped by {@link #reset}: holds from an earlier generation are void. */
    private static volatile long generation;

    /** Acquires a hold of kind {@link HoldKind#ITEM}. Any thread. */
    public static Hold acquireHold(String why) {
        return acquireHold(HoldKind.ITEM, why);
    }

    /**
     * Acquires a free-standing hold (Scheduler::acquireHold, Scheduler.cpp:1164): the loop will not
     * return until it is released. {@code why} names the acquirer in liveness reports. Any thread.
     */
    public static Hold acquireHold(HoldKind kind, String why) {
        Hold h = new Hold(nextHoldToken.getAndIncrement() | (1L << 63), kind, why, generation);
        liveHolds.incrementAndGet();
        if (kind == HoldKind.HOST) {
            hostHolds.incrementAndGet();
        }
        return h;
    }

    /** The number of live holds (native {@code pendingAsync}). */
    public static int holds() {
        return liveHolds.get();
    }

    /** Whether a hold that counts as busy is live (Scheduler::hasBusyHolds): live holds outnumber Host holds. */
    public static boolean busy() {
        return liveHolds.get() - hostHolds.get() > 0;
    }

    // =============================================================================================
    // The eco thread, the inbox and wake-ups
    // =============================================================================================

    private static volatile Thread ecoThread;
    private static final ConcurrentLinkedQueue<Runnable> inbox = new ConcurrentLinkedQueue<>();
    private static volatile boolean stopRequested;

    /** Makes the calling thread the eco thread (done by {@link #runEventLoop} and the program start). */
    public static void bindEcoThread() {
        ecoThread = Thread.currentThread();
    }

    private static Thread currentEcoThread() {
        Thread t = ecoThread;
        return t != null ? t : eco.runtime.EcoMain.ecoThread();
    }

    /**
     * Whether the caller is the eco thread: the thread bound by {@link #runEventLoop} or
     * {@link #bindEcoThread}, else the thread {@code EcoMain} runs the program on; true when there is
     * neither (a self-test driving the scheduler from its main thread).
     */
    public static boolean isEcoThread() {
        Thread t = currentEcoThread();
        return t == null || t == Thread.currentThread();
    }

    /**
     * Runs {@code onEcoThread} on the eco thread at the loop's next pass, after due timers, in the order
     * posted, and wakes the loop. Callable from any thread, including the eco thread itself (the
     * runnable then runs at the next pass, never synchronously). A posted runnable keeps the loop alive
     * until it has run, but the code that will post later must hold a {@link Hold} in the meantime.
     * The native counterpart is a kernel's async source queue plus {@code notifyWorkAvailableFromAsync}
     * (Scheduler.cpp:837).
     */
    public static void post(Runnable onEcoThread) {
        inbox.add(onEcoThread);
        wake();
    }

    /** Wakes a sleeping loop so that it re-checks its sources (notifyWorkAvailableFromAsync). Any thread. */
    public static void wake() {
        Thread t = currentEcoThread();
        if (t != null) {
            LockSupport.unpark(t);
        }
    }

    // =============================================================================================
    // Service work
    // =============================================================================================

    /**
     * A piece of service work started by {@link #runOnService}. {@link #cancel} interrupts the
     * service thread and drops its result; the hold is released on the eco thread either way.
     */
    public static final class ServiceCall {
        private final Hold hold;
        private final AtomicBoolean cancelled = new AtomicBoolean();
        private volatile Thread thread;

        ServiceCall(Hold hold) {
            this.hold = hold;
        }

        /** Cancels: the result (or error) is not delivered, the thread is interrupted, the hold is released. Any thread. */
        public void cancel() {
            if (cancelled.compareAndSet(false, true)) {
                Thread t = thread;
                if (t != null) {
                    t.interrupt();
                }
                hold.release();
            }
        }

        /** Whether {@link #cancel} was called. */
        public boolean isCancelled() {
            return cancelled.get();
        }
    }

    /**
     * Runs {@code work} on a new virtual thread under a hold, then posts its result to
     * {@code onEcoThread} (or its exception to {@code onError}) on the eco thread and releases the hold
     * after that callback has run (native {@code HoldRelease}: the hold outlasts the publication of the
     * result). {@code work} must not touch Elm values (E4); the callbacks may. A null {@code onError}
     * rethrows the exception on the eco thread, which ends the program as an internal error. Returns a
     * handle whose {@link ServiceCall#cancel} abandons the work (for a Task's kill handle).
     */
    public static <T> ServiceCall runOnService(Callable<T> work, Consumer<? super T> onEcoThread,
            Consumer<Throwable> onError) {
        Hold hold = acquireHold(HoldKind.ITEM, "runOnService");
        ServiceCall call = new ServiceCall(hold);
        Thread t = Thread.ofVirtual().name("eco-service").unstarted(() -> {
            T result;
            Throwable error;
            try {
                result = work.call();
                error = null;
            } catch (Throwable e) {
                result = null;
                error = e;
            }
            T r = result;
            Throwable err = error;
            post(() -> {
                try {
                    if (call.isCancelled()) {
                        return;
                    }
                    if (err == null) {
                        onEcoThread.accept(r);
                    } else if (onError != null) {
                        onError.accept(err);
                    } else {
                        throw new IllegalStateException("service work failed", err);
                    }
                } finally {
                    hold.release();
                }
            });
        });
        call.thread = t;
        t.start();
        return call;
    }

    // =============================================================================================
    // Async sources, quiescence listeners, stop
    // =============================================================================================

    private record AsyncSource(Runnable drain, BooleanSupplier ready) {}

    private static final List<AsyncSource> asyncSources = new ArrayList<>();
    private static final List<BooleanSupplier> quiescenceListeners = new ArrayList<>();
    private static final List<Runnable> stopHooks = new ArrayList<>();

    /**
     * Registers an async source (Scheduler::registerAsyncSource, Scheduler.hpp:266-273): {@code drain}
     * runs on the eco thread on every pass, after due timers and the inbox; {@code ready} (called from
     * the eco thread only, must not block) says whether work is waiting that holds no hold, so the loop
     * must not sleep or exit. Eco thread.
     */
    public static void registerAsyncSource(Runnable drain, BooleanSupplier ready) {
        asyncSources.add(new AsyncSource(drain, ready));
    }

    /**
     * Registers a quiescence listener (Scheduler::addQuiescenceListener, Scheduler.hpp:198-207), called
     * on the eco thread, in registration order, whenever the loop would otherwise return; it returns
     * whether it delivered anything (then the loop runs on). For {@code System.onEmptyEventLoop}. Eco
     * thread.
     */
    public static void addQuiescenceListener(BooleanSupplier listener) {
        quiescenceListeners.add(listener);
    }

    /** Removes a quiescence listener. Eco thread. */
    public static void removeQuiescenceListener(BooleanSupplier listener) {
        quiescenceListeners.remove(listener);
    }

    /**
     * Asks the loop to return after the drain in progress (Scheduler::requestStop, Scheduler.cpp:829):
     * stop hooks run, and {@link #runEventLoop} returns even with holds live. Any thread.
     */
    public static void requestStop() {
        stopRequested = true;
        wake();
    }

    /** Whether {@link #requestStop} has been called. */
    public static boolean stopRequested() {
        return stopRequested;
    }

    /** Registers a hook run on the eco thread when the loop returns because of a stop (addStopHook); once per hook. */
    public static void addStopHook(Runnable hook) {
        if (!stopHooks.contains(hook)) {
            stopHooks.add(hook);
        }
    }

    // =============================================================================================
    // Processes
    // =============================================================================================

    /** One run-queue entry: a process and the version it had when queued. */
    private record Entry(ElmProcess process, int version) {}

    private static final ArrayDeque<Entry> runQueue = new ArrayDeque<>();
    private static long nextProcessId;
    private static long resumeSerial;

    /**
     * Forgets every process, queued entry, timer, hold, posted runnable, async source and listener
     * (self-tests that run several programs in one JVM; native {@code resetForNewHeap}). Holds acquired
     * before are void: releasing them does nothing.
     */
    public static void reset() {
        runQueue.clear();
        timers.clear();
        inbox.clear();
        asyncSources.clear();
        quiescenceListeners.clear();
        stopHooks.clear();
        nextProcessId = 0;
        nextTimerSeq = 0;
        resumeSerial = 0;
        generation++;
        liveHolds.set(0);
        hostHolds.set(0);
        stopRequested = false;
        ecoThread = null;
    }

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
    public static void registerSelfProcess(ElmProcess p, Consumer<Object> handler) {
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
            kill(target);
            resume.resume(Task.succeed(Empty.INSTANCE));
            return null;
        });
    }

    /** The body of {@link #killTask}, for kernels that stop a process they spawned. Eco thread. */
    public static void kill(ElmProcess target) {
        if (target.live) {
            Task root = target.root;
            if (root != null && root.ctor == Task.BINDING && target.kill != null) {
                Runnable k = target.kill;
                target.kill = null;
                k.run();
            }
        }
        if (target.stepping == 0) {
            finished(target);
        }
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

    // =============================================================================================
    // Stepping
    // =============================================================================================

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
                    setRoot(p, Task.asTask(task.applyResult(frame.callback())));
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
                    setRoot(p, Task.asTask(((Closure) task.callback).call1(msg)));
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

    // =============================================================================================
    // Timers
    // =============================================================================================

    /**
     * A pending timer: its deadline on {@link System#nanoTime}, its order of scheduling (equal
     * deadlines fire in scheduling order, as the native multimap orders them, TimerService.cpp), and
     * what it does when it fires: resume a parked process with {@code Task.succeed ()}, or run a
     * callback. Each pending timer holds one hold, released after it has fired or on {@link #withdraw}.
     */
    public static final class Timer {
        final long deadline;
        final long seq;
        final Resume resume;
        final Runnable callback;
        final Hold hold;

        Timer(long deadline, long seq, Resume resume, Runnable callback, Hold hold) {
            this.deadline = deadline;
            this.seq = seq;
            this.resume = resume;
            this.callback = callback;
            this.hold = hold;
        }
    }

    private static final TreeSet<Timer> timers = new TreeSet<>(
            Comparator.<Timer>comparingLong(t -> t.deadline).thenComparingLong(t -> t.seq));
    private static long nextTimerSeq;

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
     * Eco thread.
     */
    public static Timer schedule(double millis, Resume resume) {
        return addTimer(millis, resume, null, HoldKind.TASK, "Process.sleep");
    }

    /**
     * Schedules {@code onEcoThread} to run on the eco thread after {@code millis} ms (not sanitised:
     * pass it through {@link #sanitizeDelayMs} first if it comes from Elm), under a hold of kind
     * SUBSCRIPTION released after it ran. Ordered with the process timers by deadline then by
     * scheduling order. For callback timers such as {@code Time.every} ticks. Eco thread.
     */
    public static Timer scheduleCallback(double millis, Runnable onEcoThread) {
        return addTimer(millis, null, onEcoThread, HoldKind.SUBSCRIPTION, "timer");
    }

    private static Timer addTimer(double millis, Resume resume, Runnable callback, HoldKind kind, String why) {
        double ms = millis;
        if (!Double.isFinite(ms) || Math.abs(ms) > 1e12) {
            ms = 1.0; // TimerService::schedule: a delay duration_cast cannot represent is 1 ms
        }
        long delayNanos = (long) (ms * 1_000_000.0);
        Timer t = new Timer(System.nanoTime() + delayNanos, nextTimerSeq++, resume, callback,
                acquireHold(kind, why));
        timers.add(t);
        return t;
    }

    /** {@code withdrawParkedTimer}: cancels a timer that has not fired and releases its hold; otherwise nothing. Eco thread. */
    public static void withdraw(Timer t) {
        if (timers.remove(t)) {
            t.hold.release();
        }
    }

    /** {@code processReadyAsync} (Scheduler.cpp:844-863), its timer half: fires every due timer, earliest first, releasing each hold after it ran. */
    private static void fireDueTimers() {
        long now = System.nanoTime();
        while (!timers.isEmpty()) {
            Timer t = timers.first();
            if (t.deadline - now > 0) {
                break;
            }
            timers.pollFirst();
            try {
                if (t.resume != null) {
                    t.resume.resume(Task.succeed(Empty.INSTANCE));
                } else {
                    t.callback.run();
                }
            } finally {
                t.hold.release();
            }
        }
    }

    /** Whether the run queue is empty. */
    public static boolean idle() {
        return runQueue.isEmpty();
    }

    // =============================================================================================
    // The loop
    // =============================================================================================

    /** {@code processReadyAsync}: due timers, then the inbox (the runnables posted so far), then every async source's drain. */
    private static void processReadyAsync() {
        fireDueTimers();
        int n = inbox.size();
        for (int i = 0; i < n; i++) {
            Runnable r = inbox.poll();
            if (r == null) {
                break;
            }
            r.run();
        }
        // By index, re-reading the size: a drain may register a new source (Scheduler.cpp:858-862).
        for (int i = 0; i < asyncSources.size(); i++) {
            asyncSources.get(i).drain().run();
        }
    }

    private static boolean sourceReady() {
        for (int i = 0; i < asyncSources.size(); i++) {
            if (asyncSources.get(i).ready().getAsBoolean()) {
                return true;
            }
        }
        return false;
    }

    private static boolean timerDue() {
        return !timers.isEmpty() && timers.first().deadline - System.nanoTime() <= 0;
    }

    /**
     * {@code Scheduler::runEventLoop} (Scheduler.cpp:705-786): drain; return on a stop; fire due timers,
     * run posted runnables and drain async sources; then either repeat (work queued), return (nothing
     * queued, no hold, no source ready, no listener delivered) or sleep until the next deadline, a
     * post, a release or a wake. Binds the calling thread as the eco thread.
     */
    public static void runEventLoop() {
        bindEcoThread();
        while (true) {
            drain();
            if (stopRequested) {
                break;
            }
            processReadyAsync();
            if (!runQueue.isEmpty() || !inbox.isEmpty()) {
                continue;
            }
            if (stopRequested) {
                break;
            }
            if (liveHolds.get() == 0) {
                if (sourceReady() || !inbox.isEmpty()) {
                    continue;
                }
                if (!quiescenceListeners.isEmpty()) {
                    boolean delivered = false;
                    for (BooleanSupplier l : new ArrayList<>(quiescenceListeners)) {
                        delivered |= l.getAsBoolean();
                    }
                    if (delivered) {
                        continue;
                    }
                }
                break;
            }
            if (timerDue() || sourceReady()) {
                continue;
            }
            // Sleep. A post, release or wake after the checks above leaves the unpark permit set, so
            // park returns at once: no wake-up is lost.
            if (timers.isEmpty()) {
                LockSupport.park(EventLoop.class);
            } else {
                long wait = timers.first().deadline - System.nanoTime();
                if (wait > 0) {
                    LockSupport.parkNanos(EventLoop.class, wait);
                }
            }
        }
        if (stopRequested) {
            for (Runnable h : new ArrayList<>(stopHooks)) {
                h.run();
            }
        }
    }
}
