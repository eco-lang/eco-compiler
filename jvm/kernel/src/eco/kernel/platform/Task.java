package eco.kernel.platform;

import eco.runtime.DebugRender;

/**
 * An Elm {@code Task}: an immutable value with one of the six constructors of elm/core's scheduler
 * (runtime/src/platform/Scheduler.cpp, {@code allocTask}; scheduler-and-services.md "Tasks and
 * processes are heap values"). Succeed and Fail carry a result; AndThen and OnError a callback (an
 * Elm closure, applied through {@code Closure.apply}) and the inner task to run first; Binding the
 * Java body that does real work when the task is stepped; Receive a callback for the next mailbox
 * message.
 *
 * <p>Natively a Task's value may be a raw Int, Float or Char with its slot kind; on the JVM a value is
 * always boxed (D4), so the {@code _Int/_Float/_Char} kernel variants only box. A Task is never
 * written after construction: the kill handle of a running Binding is kept on the process, as
 * natively it goes on a copy of the Binding made for that one run, never into the shared Task.
 *
 * <p>The untyped printer shows a Task as {@code <task>} (RuntimeExports.cpp:3743-3746).
 */
public final class Task implements DebugRender {
    /** The constructors, in the native order of {@code Task_*} (Heap.hpp). */
    public static final int SUCCEED = 0;
    public static final int FAIL = 1;
    public static final int BINDING = 2;
    public static final int AND_THEN = 3;
    public static final int ON_ERROR = 4;
    public static final int RECEIVE = 5;

    /** The constructor. */
    public final int ctor;
    /** Succeed/Fail: the result (boxed). */
    public final Object value;
    /** AndThen/OnError/Receive: the Elm closure; Binding: a {@link Binding}. */
    public final Object callback;
    /** AndThen/OnError: the task to run first. */
    public final Task task;

    private Task(int ctor, Object value, Object callback, Task task) {
        this.ctor = ctor;
        this.value = value;
        this.callback = callback;
        this.task = task;
    }

    /** {@code Scheduler.taskSucceed}. */
    public static Task succeed(Object value) {
        return new Task(SUCCEED, value, null, null);
    }

    /** {@code Scheduler.taskFail}. */
    public static Task fail(Object error) {
        return new Task(FAIL, error, null, null);
    }

    /** {@code Scheduler.taskAndThen}: run {@code task}, then apply {@code callback} to its success. */
    public static Task andThen(Object callback, Object task) {
        return new Task(AND_THEN, null, callback, asTask(task));
    }

    /** {@code Scheduler.taskOnError}: run {@code task}, then apply {@code callback} to its failure. */
    public static Task onError(Object callback, Object task) {
        return new Task(ON_ERROR, null, callback, asTask(task));
    }

    /** A Binding whose body runs each time the task is stepped (TaskBinding.hpp). */
    public static Task binding(Binding body) {
        return new Task(BINDING, null, body, null);
    }

    /** {@code Scheduler.taskReceive}: wait for a mailbox message and apply {@code callback} to it. */
    public static Task receive(Object callback) {
        return new Task(RECEIVE, null, callback, null);
    }

    /** Returns {@code v} as a Task; anything else is a defect of the caller (an Elm type error cannot reach here). */
    static Task asTask(Object v) {
        if (v instanceof Task t) {
            return t;
        }
        throw new IllegalStateException("expected a Task, got " + (v == null ? "null" : v.getClass().getName()));
    }

    @Override
    public String debugRender() {
        return "<task>";
    }

    @Override
    public String toString() {
        return "<task>";
    }
}
