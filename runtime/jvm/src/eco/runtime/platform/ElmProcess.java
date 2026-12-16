package eco.runtime.platform;

import eco.runtime.DebugRender;
import java.util.ArrayDeque;
import java.util.function.Consumer;

/**
 * A running Task: the value {@code Process.spawn} returns ({@code Process.Id}) and the unit the
 * {@link EventLoop} steps (runtime/src/platform/Scheduler.cpp; scheduler-and-services.md "Tasks and
 * processes are heap values").
 *
 * <p>Natively a process is an immutable heap value that every step replaces by a fresh version with
 * the same id, recorded in a table from id to the latest version; that design answers the moving,
 * barrier-free collector. The JVM has neither constraint, so here one mutable object is the process
 * and its fields are the latest version, written only by the eco thread. {@link #version} counts the
 * versions the native scheduler would make, so that a run-queue entry can tell, as natively, whether
 * it is stale ({@code stepProcess}'s "a stale entry whose latest version is parked on a Binding is
 * dropped"). {@link #live} is membership in the native {@code latestProc_} table: false once the
 * process has finished or been killed, after which every queue entry of it is dropped.
 *
 * <p>The untyped printer shows a process as {@code <process:N>} (RuntimeExports.cpp:3738-3741).
 */
public final class ElmProcess implements DebugRender {
    /** The id: unique for the life of the program (SCHED_001). */
    public final long id;
    /** The current root task; null only before the first step of a malformed spawn. */
    Task root;
    /** The pending AndThen/OnError callbacks, innermost first. */
    Frame stack;
    /** Messages not yet received, oldest first. */
    final ArrayDeque<Object> mailbox = new ArrayDeque<>();
    /** The kill handle of the parked Binding run that {@link #root} is, or null. */
    Runnable kill;
    /** The native version counter (see the class comment). */
    int version;
    /** Whether the process is in the native latest-process table (not finished, not killed). */
    boolean live = true;
    /** How many steps of this process are on the Java stack (native {@code SteppingScope}). */
    int stepping;
    /** The self-message handler of an effect manager's self-process, or null. */
    Consumer<Object> selfHandler;

    ElmProcess(long id, Task root) {
        this.id = id;
        this.root = root;
    }

    /** One pending callback: run on the first Succeed ({@code expected} SUCCEED) or Fail (FAIL) that reaches it. */
    record Frame(int expected, Object callback, Frame next) {}

    /** Returns the current root task (for the platform runtime, which reads an effect process's result). */
    public Task root() {
        return root;
    }

    /** Whether the process has neither finished nor been killed. */
    public boolean isLive() {
        return live;
    }

    @Override
    public String debugRender() {
        return "<process:" + Long.toUnsignedString(id) + ">";
    }

    @Override
    public String toString() {
        return debugRender();
    }
}
