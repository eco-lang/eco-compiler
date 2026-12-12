package eco.kernel.elm;

import eco.kernel.platform.EventLoop;
import eco.kernel.platform.Task;

/**
 * The elm/core {@code Process} kernel ({@code Elm_Kernel_Process_*}, sub-plan 06 step 3; C++
 * reference elm-kernel-cpp/src/core/ProcessExports.cpp). {@code spawn} and {@code kill} are the
 * {@link Scheduler} kernels; only {@code sleep} lives here.
 */
public final class Process {
    private Process() {}

    /**
     * {@code sleep : Float -> Task x ()}: an asynchronous Binding. Each time it is stepped it parks
     * the process under a hold and schedules a timer of {@code millis} ms, sanitised as Node's
     * {@code setTimeout} does (a NaN, infinite or beyond-2^31-1 delay sleeps 1 ms; 0 and negative
     * delays wake at once, a yield). Its kill handle withdraws the timer and releases the hold.
     */
    public static Object sleep(double millis) {
        double delay = EventLoop.sanitizeDelayMs(millis);
        return Task.binding(resume -> {
            EventLoop.Timer timer = EventLoop.schedule(delay, resume);
            return () -> EventLoop.withdraw(timer);
        });
    }
}
