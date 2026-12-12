package eco.kernel.eco;

import eco.runtime.DebugOutput;
import eco.runtime.EcoMain;
import eco.runtime.Rt;

/**
 * eco/kernel's {@code Eco.Crash.crash : String -> a} (eco-kernel-cpp/src/eco-kernel/Crash.cpp): writes
 * {@code Eco crash: <message>} and a newline to stderr, then {@code Backtrace (N frames):} and the frames,
 * and ends the process with status 1 ({@code eco_terminate_process(1)}: stdout and stderr flushed, exit
 * hooks run). The message is cut at its first NUL, as {@code fprintf("%s")} cuts it. The JVM has no
 * native backtrace to print: it writes {@code Backtrace (0 frames):}, what a native build without
 * {@code execinfo} (musl) prints (Crash.cpp:9-16). The typed variants differ only in their declared result
 * (CrashExports.cpp:13-27).
 */
public final class Crash {
    private Crash() {}

    /** {@code Eco_Kernel_Crash_crash}. Never returns. */
    public static Object crash(Object message) {
        throw die(message);
    }

    /** {@code Eco_Kernel_Crash_crash_Int}. Never returns. */
    public static long crash_Int(Object message) {
        throw die(message);
    }

    /** {@code Eco_Kernel_Crash_crash_Float}. Never returns. */
    public static double crash_Float(Object message) {
        throw die(message);
    }

    /** {@code Eco_Kernel_Crash_crash_Char}. Never returns. */
    public static int crash_Char(Object message) {
        throw die(message);
    }

    private static Error die(Object message) {
        String msg = message instanceof String || message == eco.runtime.Empty.INSTANCE ? Rt.str(message) : "";
        int nul = msg.indexOf('\0');
        if (nul >= 0) {
            msg = msg.substring(0, nul);
        }
        DebugOutput.write("Eco crash: " + msg + "\nBacktrace (0 frames):\n");
        throw EcoMain.terminate(1);
    }
}
