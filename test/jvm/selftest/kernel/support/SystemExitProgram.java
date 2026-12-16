package kernel.support;

import eco.kernel.system.System;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Task;

/**
 * A child program for SystemCoreTest: with a hold outstanding, runs {@code System.exitWithCode 7}'s Task;
 * the process must end at once with status 7, stdout flushed.
 */
public final class SystemExitProgram {
    private SystemExitProgram() {}

    public static void main(String[] args) {
        EventLoop.acquireHold("outstanding");
        java.lang.System.out.print("before exit\n");
        EventLoop.rawSpawn((Task) System.exitWithCode(7));
        EventLoop.runEventLoop();
        java.lang.System.out.print("after exit\n");
    }
}
