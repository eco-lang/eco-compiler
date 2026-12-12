// RA-shapes baseline helper: runs eco.program.Main under a JFR recording and dumps it from an
// EcoMain exit hook, because EcoMain.terminate ends the process with Runtime.halt, which skips
// JFR's own dump-on-exit. Usage:
//   java -Djfrwrap.out=x.jfr [-Djfrwrap.settings=profile] -cp JfrWrap-classes:program.jar JfrWrap args...
import java.nio.file.Path;
import jdk.jfr.Configuration;
import jdk.jfr.Recording;

public final class JfrWrap {
    public static void main(String[] args) throws Throwable {
        String out = System.getProperty("jfrwrap.out", "out.jfr");
        String settings = System.getProperty("jfrwrap.settings", "profile");
        Recording r = new Recording(Configuration.getConfiguration(settings));
        r.start();
        final long t0 = System.nanoTime();
        final java.util.concurrent.atomic.AtomicBoolean done = new java.util.concurrent.atomic.AtomicBoolean();
        Runnable dump = () -> {
            if (done.getAndSet(true)) {
                return;
            }
            try {
                System.err.printf("jfrwrap: main ran %.3f s%n", (System.nanoTime() - t0) / 1e9);
                r.stop();
                r.dump(Path.of(out));
            } catch (Exception e) {
                e.printStackTrace();
            }
        };
        eco.runtime.EcoMain.addExitHook(dump);
        Runtime.getRuntime().addShutdownHook(new Thread(dump));
        Class.forName("eco.program.Main").getMethod("main", String[].class).invoke(null, (Object) args);
    }
}
