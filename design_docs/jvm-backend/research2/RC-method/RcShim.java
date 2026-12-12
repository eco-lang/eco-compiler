package eco.kernel.elm;

import eco.runtime.DebugOutput;
import eco.runtime.Printer;

/** Research shim (RC): untyped eco.dbg, one "[eco.dbg] <untyped>" line per operand, as eco_dbg_print*. */
public final class RcShim {
    private RcShim() {}
    public static void dbg(Object v) {
        DebugOutput.write("[eco.dbg] " + Printer.toStringUntyped(v) + "\n");
    }
}
