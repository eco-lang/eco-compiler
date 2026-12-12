package eco.kernel.elm;

import eco.kernel.platform.EventLoop;
import eco.kernel.platform.Task;
import eco.runtime.ElmChar;

/**
 * The elm/core {@code Scheduler} kernel ({@code Elm_Kernel_Scheduler_*}, sub-plan 06 step 3; C++
 * reference elm-kernel-cpp/src/core/SchedulerExports.cpp). Every function only builds a Task value;
 * nothing runs until the scheduler ({@link EventLoop}) steps it. {@code spawn} and {@code kill} are
 * synchronous Bindings, so they act each time the task is stepped, not when it is built.
 *
 * <p>The {@code _Int}, {@code _Float} and {@code _Char} variants are the compiler's choice for a
 * primitive payload (KernelAbi.elm, by the payload): natively the Task holds it raw with its slot
 * kind; on the JVM a Task's value is boxed (D4), so they box and are otherwise the root.
 */
public final class Scheduler {
    private Scheduler() {}

    public static Object succeed(Object value) {
        return Task.succeed(value);
    }

    public static Object succeed_Int(long value) {
        return Task.succeed(value);
    }

    public static Object succeed_Float(double value) {
        return Task.succeed(value);
    }

    public static Object succeed_Char(int value) {
        return Task.succeed(ElmChar.of(value));
    }

    public static Object fail(Object error) {
        return Task.fail(error);
    }

    public static Object fail_Int(long error) {
        return Task.fail(error);
    }

    public static Object fail_Float(double error) {
        return Task.fail(error);
    }

    public static Object fail_Char(int error) {
        return Task.fail(ElmChar.of(error));
    }

    /** {@code andThen : (a -> Task x b) -> Task x a -> Task x b}; the callback is applied through {@code Closure.apply}. */
    public static Object andThen(Object callback, Object task) {
        return Task.andThen(callback, task);
    }

    /** {@code onError : (x -> Task y a) -> Task x a -> Task y a}. */
    public static Object onError(Object callback, Object task) {
        return Task.onError(callback, task);
    }

    /** {@code spawn : Task x a -> Task y Process.Id}. */
    public static Object spawn(Object task) {
        return EventLoop.spawnTask(task);
    }

    /** {@code kill : Process.Id -> Task x ()}. */
    public static Object kill(Object process) {
        return EventLoop.killTask(process);
    }
}
