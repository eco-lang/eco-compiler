package eco.kernel.system;

import java.io.File;
import java.nio.charset.StandardCharsets;
import kernel.support.KT;

/**
 * The failure path of the eco/system manager extension point (Managers): a home whose owner class is
 * absent, or whose owner provides no manager, ends the program with the documented stderr line and status 3
 * (EcoMain.EXIT_INTERNAL), printing nothing after. Every real home's owner exists now, so the child reaches
 * the path through the package-private {@code Managers.register(home, owner)} with a stand-in owner.
 * Run with an argument, this class is that child.
 */
public final class ManagersTest {
    private ManagersTest() {}

    public static void main(String[] args) throws Exception {
        if (args.length > 0) {
            String owner = args[0].equals("missing") ? "eco.kernel.eco.NoSuchOwner" : "eco.kernel.system.Bitmap";
            Managers.register("Missing.Home", owner);
            java.lang.System.out.print("not reached\n");
            return;
        }
        KT t = KT.start("ManagersTest");
        child(t, "missing",
                "eco: eco/system manager 'Missing.Home' is not implemented on the JVM yet"
                        + " (class eco.kernel.eco.NoSuchOwner is missing)\n");
        child(t, "silent",
                "eco: eco/system manager 'Missing.Home' is not implemented on the JVM yet"
                        + " (eco.kernel.system.Bitmap provides no manager for it)\n");
        t.done();
    }

    private static void child(KT t, String mode, String wantErr) throws Exception {
        String javaBin = java.lang.System.getProperty("java.home") + File.separator + "bin" + File.separator + "java";
        String cp = java.lang.System.getProperty("java.class.path");
        Process p = new ProcessBuilder(javaBin, "-cp", cp, "eco.kernel.system.ManagersTest", mode).start();
        String out = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
        String err = new String(p.getErrorStream().readAllBytes(), StandardCharsets.UTF_8);
        t.eq(mode + " owner exits 3", 3, p.waitFor());
        t.eq(mode + " owner: nothing after", "", out);
        t.eq(mode + " owner: message", wantErr, err);
    }
}
