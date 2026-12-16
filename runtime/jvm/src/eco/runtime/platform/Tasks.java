package eco.runtime.platform;

import java.util.concurrent.Callable;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.Function;
import java.util.function.Supplier;

/**
 * Helpers for kernel functions that return a {@code Task} (design_docs/jvm-backend/kernels-and-platform.md §2
 * "Tasks"). Natively such a kernel returns a Binding whose body either resumes at once
 * ({@code makeBinding}) or parks its resume under a hold and resumes later from an async source
 * ({@code makeAsyncBinding} + {@code Scheduler::parkResume}, runtime/src/platform/TaskBinding.hpp,
 * Scheduler.cpp:1158). Every helper here builds such a Binding Task: nothing happens when the Task
 * is built, and the work is started again each time the Task is stepped (a Task value may be run many
 * times).
 */
public final class Tasks {
    private Tasks() {}

    /** {@code Task.succeed value}. */
    public static Task succeed(Object value) {
        return Task.succeed(value);
    }

    /** {@code Task.fail error}. */
    public static Task fail(Object error) {
        return Task.fail(error);
    }

    /**
     * A synchronous Binding: each time the Task is stepped, {@code body} runs on the eco thread and its
     * result is the Task the process continues with (usually {@link #succeed}/{@link #fail}). For
     * kernels that only read state, such as {@code Time.now}.
     */
    public static Task sync(Supplier<Task> body) {
        return Task.binding(resume -> {
            resume.resume(body.get());
            return null;
        });
    }

    /**
     * The completion handle an asynchronous body gets: completes the parked process once. The first
     * completion wins; later ones, and any after the process was killed, are ignored. The hold the
     * Binding took is released after the process has been resumed (native {@code HoldRelease}).
     *
     * <p>{@link #complete}, {@link #succeed} and {@link #fail} may be called from any thread: off the eco
     * thread they post. Their argument must then be plain immutable data (a String, Long, Double,
     * Boolean, {@code Empty.INSTANCE}); anything built of Elm structures (lists, records, Customs) must be
     * built on the eco thread, through {@link #completeWith}.
     */
    public static final class Completion {
        private final Resume resume;
        private final EventLoop.Hold hold;
        private final AtomicBoolean done = new AtomicBoolean();

        Completion(Resume resume, EventLoop.Hold hold) {
            this.resume = resume;
            this.hold = hold;
        }

        /** Resumes the process with {@code task}. Any thread (see the class comment). */
        public void complete(Task task) {
            completeWith(() -> task);
        }

        /** Resumes the process with {@code Task.succeed value}. Any thread. */
        public void succeed(Object value) {
            completeWith(() -> Task.succeed(value));
        }

        /** Resumes the process with {@code Task.fail error}. Any thread. */
        public void fail(Object error) {
            completeWith(() -> Task.fail(error));
        }

        /**
         * Resumes the process with the Task {@code onEcoThread} builds, calling it on the eco thread (at
         * once when called there, else at the loop's next pass). Any thread.
         */
        public void completeWith(Supplier<Task> onEcoThread) {
            if (EventLoop.isEcoThread()) {
                deliver(onEcoThread);
            } else {
                EventLoop.post(() -> deliver(onEcoThread));
            }
        }

        private void deliver(Supplier<Task> make) {
            if (!done.compareAndSet(false, true)) {
                return;
            }
            try {
                resume.resume(make.get());
            } finally {
                hold.release();
            }
        }

        /** Whether the process was completed or killed. */
        public boolean isDone() {
            return done.get();
        }

        /** Called by the kill handle: no completion is delivered after it. Releases the hold. */
        void cancel() {
            if (done.compareAndSet(false, true)) {
                hold.release();
            }
        }
    }

    /** The body of an asynchronous Binding: starts the work, returns its kill action or null. */
    @FunctionalInterface
    public interface AsyncBody {
        /**
         * Runs on the eco thread each time the Task is stepped. Starts the work, arranges for
         * {@code done} to be completed later (from any thread), and returns what to do if the
         * process is killed first (cancel a timer, close a channel, interrupt a thread), or null.
         */
        Runnable start(Completion done);
    }

    /**
     * An asynchronous Binding with a kill action (native {@code makeAsyncBinding} + {@code parkResume}):
     * each time the Task is stepped, a hold of kind TASK is taken and {@code body} starts the work. The
     * process stays parked until the {@link Completion} completes it, which releases the hold. If the
     * process is killed first, the body's kill action runs (on the eco thread) and the hold is
     * released; a completion after that is ignored. A body may complete synchronously.
     */
    public static Task binding(AsyncBody body) {
        return Task.binding(resume -> {
            EventLoop.Hold hold = EventLoop.acquireHold(EventLoop.HoldKind.TASK, "Tasks.binding");
            Completion c = new Completion(resume, hold);
            Runnable kill;
            try {
                kill = body.start(c);
            } catch (RuntimeException | Error e) {
                c.cancel();
                throw e;
            }
            Runnable k = kill;
            return () -> {
                if (c.isDone()) {
                    return;
                }
                c.cancel();
                if (k != null) {
                    k.run();
                }
            };
        });
    }

    /**
     * A Task that runs {@code work} on a service thread (a virtual thread) each time it is stepped and
     * continues with {@code onResult.apply(result)}, built on the eco thread. An exception from
     * {@code work} ends the program as an internal error; use the three-argument form to map it to a
     * Task instead. Killing the process interrupts the service thread and drops its result.
     * {@code work} must not touch Elm values (E4).
     */
    public static <T> Task blocking(Callable<T> work, Function<? super T, Task> onResult) {
        return blocking(work, onResult, null);
    }

    /**
     * As {@link #blocking(Callable, Function)}, with {@code onError} building the Task to continue
     * with (usually a {@code Task.fail}) from the exception {@code work} threw, on the eco thread.
     */
    public static <T> Task blocking(Callable<T> work, Function<? super T, Task> onResult,
            Function<Throwable, Task> onError) {
        return binding(done -> {
            EventLoop.ServiceCall call = EventLoop.runOnService(work,
                    r -> done.complete(onResult.apply(r)),
                    onError == null ? null : e -> done.complete(onError.apply(e)));
            return call::cancel;
        });
    }
}
