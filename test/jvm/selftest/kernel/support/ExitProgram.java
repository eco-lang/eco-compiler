package kernel.support;

import eco.runtime.platform.EventLoop;
import eco.runtime.EcoMain;

/**
 * A child program for PlatformServicesTest: with a hold and a timer outstanding, writes a line to
 * stdout (buffered) and stderr, registers two exit hooks that print to stdout, and calls
 * {@code EcoMain.exit(7)}: the process must end at once with 7, stdout flushed before the hooks run
 * latest first.
 */
public final class ExitProgram {
    private ExitProgram() {}

    public static void main(String[] args) {
        EventLoop.acquireHold("outstanding");
        EventLoop.scheduleCallback(60_000, () -> {});
        System.out.print("before exit\n");
        System.err.print("err line\n");
        EcoMain.addExitHook(() -> System.out.print("hook 1\n"));
        EcoMain.addExitHook(() -> System.out.print("hook 2\n"));
        throw EcoMain.exit(7);
    }
}
