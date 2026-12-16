package eco.runtime.platform;

import eco.runtime.Closure;
import eco.runtime.DebugRender;
import eco.runtime.ElmChar;
import eco.runtime.Shapes;

/**
 * An Elm {@code Task}: an immutable value with one of the six constructors of elm/core's scheduler
 * (runtime/src/platform/Scheduler.cpp, {@code allocTask}; scheduler-and-services.md "Tasks and
 * processes are heap values"). Succeed and Fail carry a result; AndThen and OnError a callback (an
 * Elm closure, applied through {@code Closure.apply}) and the inner task to run first; Binding the
 * Java body that does real work when the task is stepped; Receive a callback for the next mailbox
 * message.
 *
 * <p>A Task's result is a slot, as natively (HEAP_089: a Task keeps the kind of its value field): an Int,
 * Float or Char is held raw in {@link #bits} with its {@link #kind}, anything else in {@link #ref}; the
 * {@code _Int/_Float/_Char} kernel variants build it raw and the scheduler hands it to the next callback
 * through the typed entry of its kind (G8), so no Task payload is boxed. A Task is never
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
    /** Succeed/Fail: the slot kind of the result ({@link Shapes#KIND_BOXED} .. {@link Shapes#KIND_CHAR}). */
    public final int kind;
    /** Succeed/Fail of the boxed kind: the result; null otherwise. */
    public final Object ref;
    /** Succeed/Fail of a primitive kind: the Int, the Float's raw bits or the Char's code point. */
    public final long bits;
    /** AndThen/OnError/Receive: the Elm closure; Binding: a {@link Binding}. */
    public final Object callback;
    /** AndThen/OnError: the task to run first. */
    public final Task task;

    private Task(int ctor, Object value, Object callback, Task task) {
        this(ctor, Shapes.KIND_BOXED, value, 0L, callback, task);
    }

    private Task(int ctor, int kind, Object ref, long bits, Object callback, Task task) {
        this.ctor = ctor;
        this.kind = kind;
        this.ref = ref;
        this.bits = bits;
        this.callback = callback;
        this.task = task;
    }

    /**
     * {@code Scheduler.taskSucceed} of a value of the boxed kind. A Long, Double or ElmChar (D4: an Int,
     * Float or Char that reached here boxed) is kept raw with its kind, so that every result of a primitive
     * kind is one representation.
     */
    public static Task succeed(Object value) {
        return of(SUCCEED, value);
    }

    /** {@code Scheduler.taskSucceed} of an Int. */
    public static Task succeedJ(long value) {
        return new Task(SUCCEED, Shapes.KIND_INT, null, value, null, null);
    }

    /** {@code Scheduler.taskSucceed} of a Float. */
    public static Task succeedD(double value) {
        return new Task(SUCCEED, Shapes.KIND_FLOAT, null, Double.doubleToRawLongBits(value), null, null);
    }

    /** {@code Scheduler.taskSucceed} of a Char (its code point). */
    public static Task succeedC(int value) {
        return new Task(SUCCEED, Shapes.KIND_CHAR, null, value, null, null);
    }

    /** {@code Scheduler.taskFail}. */
    public static Task fail(Object error) {
        return of(FAIL, error);
    }

    /** {@code Scheduler.taskFail} of an Int. */
    public static Task failJ(long error) {
        return new Task(FAIL, Shapes.KIND_INT, null, error, null, null);
    }

    /** {@code Scheduler.taskFail} of a Float. */
    public static Task failD(double error) {
        return new Task(FAIL, Shapes.KIND_FLOAT, null, Double.doubleToRawLongBits(error), null, null);
    }

    /** {@code Scheduler.taskFail} of a Char. */
    public static Task failC(int error) {
        return new Task(FAIL, Shapes.KIND_CHAR, null, error, null, null);
    }

    /** A Succeed ({@code ctor} SUCCEED) or Fail (FAIL) of a slot. */
    public static Task succeedSlot(int ctor, int kind, Object ref, long bits) {
        return kind == Shapes.KIND_BOXED ? of(ctor, ref) : new Task(ctor, kind, null, bits, null, null);
    }

    private static Task of(int ctor, Object value) {
        if (value instanceof Long l) {
            return new Task(ctor, Shapes.KIND_INT, null, l, null, null);
        }
        if (value instanceof Double d) {
            return new Task(ctor, Shapes.KIND_FLOAT, null, Double.doubleToRawLongBits(d), null, null);
        }
        if (value instanceof ElmChar c) {
            return new Task(ctor, Shapes.KIND_CHAR, null, c.code, null, null);
        }
        return new Task(ctor, value, null, null);
    }

    /**
     * The result of a Succeed or Fail, boxed: for a consumer whose contract is an {@code Object} (an
     * effect manager's state, self-tests). The scheduler never calls it: it hands the result on in its
     * kind ({@link #applyResult}).
     */
    public Object value() {
        return switch (kind) {
            case Shapes.KIND_INT -> Long.valueOf(bits);
            case Shapes.KIND_FLOAT -> Double.valueOf(Double.longBitsToDouble(bits));
            case Shapes.KIND_CHAR -> ElmChar.of((int) bits);
            default -> ref;
        };
    }

    /** The result of a Succeed or Fail into {@code out}, in its kind. */
    public KSlot resultInto(KSlot out) {
        switch (kind) {
            case Shapes.KIND_INT -> out.setJ(bits);
            case Shapes.KIND_FLOAT -> out.setD(Double.longBitsToDouble(bits));
            case Shapes.KIND_CHAR -> out.setC((int) bits);
            default -> out.set(ref);
        }
        return out;
    }

    /**
     * {@code callback result}: applies an AndThen/OnError callback to this Succeed's or Fail's result
     * through the entry of the result's kind (G8): {@code call_J_O}, {@code call_D_O}, {@code call_C_O}
     * or {@code call1}. A program callback of that parameter kind overrides the entry, so nothing is boxed.
     */
    Object applyResult(Object callback) {
        Closure c = (Closure) callback;
        return switch (kind) {
            case Shapes.KIND_INT -> c.call_J_O(bits);
            case Shapes.KIND_FLOAT -> c.call_D_O(Double.longBitsToDouble(bits));
            case Shapes.KIND_CHAR -> c.call_C_O((int) bits);
            default -> c.call1(ref);
        };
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
