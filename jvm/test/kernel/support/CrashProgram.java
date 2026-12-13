package kernel.support;

import eco.kernel.eco.Crash;

/**
 * A child program for EcoKernelTest: prints a line to stdout (unflushed) and calls
 * {@code Eco.Crash.crash} with the message in its first argument (a | in it stands for NUL) (the variant in its second, if any):
 * the process must end with status 1 after {@code Eco crash: <message>} on stderr, stdout flushed.
 */
public final class CrashProgram {
    private CrashProgram() {}

    public static void main(String[] args) {
        System.out.print("before crash\n");
        args[0] = args[0].replace('|', '\0');
        Object message = eco.runtime.EStrs.fromJava(args[0]); // the Elm String value of the message
        String variant = args.length > 1 ? args[1] : "";
        switch (variant) {
            case "Int" -> System.out.print("after crash " + Crash.crash_Int(message) + "\n");
            case "Float" -> System.out.print("after crash " + Crash.crash_Float(message) + "\n");
            case "Char" -> System.out.print("after crash " + Crash.crash_Char(message) + "\n");
            default -> System.out.print("after crash " + Crash.crash(message) + "\n");
        }
    }
}
