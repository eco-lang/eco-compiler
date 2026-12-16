package eco.runtime.platform;

/**
 * The resume handle a {@link Binding} body gets: the JVM form of the native resume closure
 * ({@code resumeEvaluator}, Scheduler.cpp). Resuming gives the process the task to continue with
 * as its root and puts it on the run queue; it never runs the process. A process that has finished
 * or been killed meanwhile is queued too and dropped when the queue reaches it, as natively.
 */
public final class Resume {
    private final ElmProcess process;

    Resume(ElmProcess process) {
        this.process = process;
    }

    /** Continues the parked process with {@code task}. */
    public void resume(Task task) {
        EventLoop.resumeProcess(process, task);
    }
}
