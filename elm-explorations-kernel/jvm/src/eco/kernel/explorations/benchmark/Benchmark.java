package eco.kernel.explorations.benchmark;

import eco.runtime.Closure;
import eco.runtime.Empty;
import eco.runtime.platform.Task;
import eco.runtime.platform.Tasks;

/**
 * elm-explorations/benchmark's {@code Elm.Kernel.Benchmark}, the port of
 * elm-explorations-kernel/src/benchmark/BenchmarkExports.cpp
 * (plans/eco-0.3.0-elm-explorations-06-benchmark-kernel.md).
 *
 * <p>{@link #operation} returns its argument: an {@code Operation} is the {@code () -> a} closure itself.
 * {@link #sample} returns a Binding Task ({@link Tasks#sync}) that does nothing when built; each time it is
 * stepped it applies the closure to {@code ()} n times between two {@link System#nanoTime} reads and
 * succeeds with the elapsed milliseconds as a Float. Nothing is caught (B3): a crash in the closure halts
 * the program as it ends the native process, since {@code ElmCrash} is thrown only inside
 * {@code Test.runThunk} (ruling M1) and a Task body never runs there. The behaviour is that of
 * Benchmark.js (BSD-3-Clause, elm-explorations); the code is new.
 */
public final class Benchmark {
    private Benchmark() {}

    /** {@code Benchmark.LowLevel.operation}: the thunk itself. */
    public static Object operation(Object thunk) {
        return thunk;
    }

    /** {@code Benchmark.LowLevel.sample n op}: a Task timing n applications of {@code op} to {@code ()}. */
    public static Object sample(long n, Object operation) {
        return Tasks.sync(() -> {
            Closure op = (Closure) operation;
            long t0 = System.nanoTime();
            for (long i = 0; i < n; i++) {
                op.call1(Empty.INSTANCE);
            }
            long t1 = System.nanoTime();
            return Task.succeedD((t1 - t0) / 1e6);
        });
    }
}
