package runtime.support;

import eco.runtime.EcoMain;
import eco.runtime.Rt;
import eco.runtime.TypeTable;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;

/** Little programs EcoMainTest runs in a child JVM, one per scenario name (not a self-test). */
public final class Programs {
    private Programs() {}

    static {
        TypeTable.register(new String[] {"ecotypetable 1\ntypes 2\n0 0 4\n1 0 0\n"});
    }

    private static void log(String label, long n) {
        Rt.dbg(new Object[] {eco.runtime.EStrs.fromJava(label), n}, new long[] {0, (1L << 30) | 1});
    }

    static Object ok() {
        log("x", 1);
        return "done";
    }

    static Object exitcode() {
        EcoMain.setExitCode(7);
        return "done";
    }

    static Object crash() {
        System.out.print("out-before");
        log("before", 1);
        throw Rt.crash(eco.runtime.EStrs.fromJava("boom é!"));
    }

    private static long depth(long n) {
        return n == 0 ? 0 : 1 + depth(n - 1);
    }

    static Object deep() {
        log("deep", depth(1_000_000));
        return "done";
    }

    private static long forever(long n) {
        return 1 + forever(n + 1);
    }

    static Object overflow() {
        log("never", forever(0));
        return "done";
    }

    static Object internal() {
        throw new IllegalStateException("broken runtime");
    }

    static Object hooks() {
        log("main", EcoMain.args().length);
        return "the value";
    }

    public static void main(String[] args) throws ReflectiveOperationException {
        String name = args[0];
        MethodHandle h = MethodHandles.lookup().findStatic(Programs.class, name, MethodType.methodType(Object.class));
        if (name.equals("hooks")) {
            EcoMain.addStartupHook(() -> log("hook", 1));
            EcoMain.setProgramHandler(v -> log("handled " + v, 2));
        }
        String[] rest = java.util.Arrays.copyOfRange(args, 1, args.length);
        EcoMain.run(h, rest);
        System.out.println("unreachable: EcoMain.run returned");
    }
}
