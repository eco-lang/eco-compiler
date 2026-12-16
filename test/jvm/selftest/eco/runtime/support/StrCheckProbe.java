package eco.runtime.support;

import eco.runtime.EStrs;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.StrCheck;

/**
 * The child program of eco.runtime.StrCheckTest: meets a {@code java.lang.String} as an Elm value
 * twice (through {@link Rt#str}, which fails loudly in every mode since Java-String acceptance is
 * gone: the probe catches that {@link StrCheck.Violation} and prints {@code caught}, except in throw
 * mode, where it ends the program) and once in a list cell (recorded only in the check mode), and
 * an EStr once, then prints {@code done}. Run with {@code -Deco.strings.check=...}.
 */
public final class StrCheckProbe {
    private StrCheckProbe() {}

    public static void main(String[] args) {
        System.out.println("mode " + StrCheck.MODE);
        Rt.str(EStrs.fromJava("fine"));
        for (int i = 0; i < 2; i++) {
            try {
                Rt.str("probe \u00e9\""); // the same site and text twice: logged once
            } catch (StrCheck.Violation v) {
                if (StrCheck.MODE == 1) {
                    throw v;
                }
                System.out.println("caught");
            }
        }
        Shapes.cons("cell", eco.runtime.Empty.INSTANCE);
        System.out.println("done");
    }
}
