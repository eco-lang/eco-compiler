package eco.kernel.explorations.test;

import eco.runtime.Closure;
import eco.runtime.ElmCrash;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;

/**
 * elm-explorations/test's {@code Elm.Kernel.Test} ({@code Elm_Kernel_Test_runThunk}), the port of
 * elm-explorations-kernel/src/test/TestExports.cpp plus the catching that only the JVM can do (ruling M1,
 * plans/eco-0.3.0-elm-explorations-05-test-kernels.md, Design 3).
 *
 * <p>{@link #runThunk} applies a test's thunk to {@code ()} and returns {@code Ok} of its result. While it
 * runs, {@code Debug.todo} and runtime crashes throw {@link ElmCrash} instead of ending the process; it
 * catches that, and a {@link StackOverflowError}, and returns {@code Err} of the message, which
 * {@code Test.Runner} reports as "This test failed because it threw an exception". Natively the crash ends
 * the process (D8). The behaviour is that of Test.js (BSD-3-Clause, elm-explorations); the code is new.
 */
public final class Test {
    private Test() {}

    /** node's text for a stack overflow, which JavaScript's {@code runThunk} reports. */
    private static final String STACK_OVERFLOW = "RangeError: Maximum call stack size exceeded";

    /**
     * Whether a {@link StackOverflowError} has been caught. It is sticky: an overflow inside a class
     * initialiser leaves that class unusable for the rest of the process, so a long-lived test worker
     * reports the test and then exits, and its supervisor starts a fresh one.
     */
    private static volatile boolean stackOverflowCaught;

    /** {@code Ok (thunk ())}, or {@code Err message} when the thunk crashes (tags: {@code Ok} 0, {@code Err} 1). */
    public static Object runThunk(Object thunk) {
        Object result;
        ElmCrash.enter();
        try {
            result = ((Closure) thunk).call1(Empty.INSTANCE);
        } catch (ElmCrash e) {
            return Shapes.customO(1, Rt.fromJavaString(e.getMessage()));
        } catch (StackOverflowError e) {
            stackOverflowCaught = true;
            return Shapes.customO(1, Rt.fromJavaString(STACK_OVERFLOW));
        } finally {
            ElmCrash.exit();
        }
        return Shapes.customO(0, result);
    }

    /** Whether {@link #runThunk} has caught a stack overflow in this process. */
    public static boolean stackOverflowCaught() {
        return stackOverflowCaught;
    }
}
