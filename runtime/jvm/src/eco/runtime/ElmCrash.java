package eco.runtime;

/**
 * A crash of Elm code ({@code Debug.todo}, {@code eco.crash}) raised while elm-explorations/test's
 * {@code Elm.Kernel.Test.runThunk} runs a test, so that the test fails instead of the program ending
 * (ruling M1, plans/eco-0.3.0-elm-explorations-05-test-kernels.md, Design 3). Outside {@code runThunk}
 * ({@link #active()} false) {@link Rt#crash} and {@code Debug.todo} end the process exactly as natively
 * and nothing throws this. Natively {@code runThunk} cannot catch a crash (the process ends, D8).
 *
 * <p>The message is what JavaScript's {@code runThunk} reports from the exception's {@code toString()}:
 * {@code "Error: TODO: <msg>"} for {@code Debug.todo} and {@code "Error: <msg>"} for a runtime crash.
 * JavaScript's {@code Debug.todo} text also names the module and the region, which eco does not carry;
 * the message is the one the process would have printed, minus the ending. {@code runThunk} reports a
 * caught {@link StackOverflowError} as {@code "RangeError: Maximum call stack size exceeded"}, node's
 * text.
 *
 * <p>The depth of nested {@code runThunk} calls is a plain static: only the eco thread runs Elm code
 * (JVM_SCHED_002), which {@link #enter} asserts. Throwing unwinds only frames inside one
 * {@code runThunk} call: the test's pure code and the kernels it called. A CAF slot is written only by
 * its body's return, so a CAF whose evaluation crashed is recomputed later. No stack trace is filled.
 */
public final class ElmCrash extends Error {
    private static final long serialVersionUID = 1L;

    /** The number of {@code runThunk} calls in progress on the eco thread. */
    private static int depth;

    /** A crash whose report is {@code message}. */
    public ElmCrash(String message) {
        super(message, null, false, false);
    }

    /** Whether a {@code runThunk} is in progress, so a crash throws this instead of ending the process. */
    public static boolean active() {
        return depth > 0;
    }

    /** Marks the start of a {@code runThunk} call; pair with {@link #exit} in a {@code finally}. */
    public static void enter() {
        assert eco.runtime.platform.EventLoop.isEcoThread() : "runThunk off the eco thread";
        depth++;
    }

    /** Marks the end of the {@code runThunk} call {@link #enter} started. */
    public static void exit() {
        depth--;
    }

    @Override
    public synchronized Throwable fillInStackTrace() {
        return this;
    }
}
