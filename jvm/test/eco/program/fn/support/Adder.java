package eco.program.fn.support;

import eco.runtime.Rt;

/**
 * A hand-written instance of the generated closure-class contract (design_docs/jvm-backend/closures-and-calls.md §6):
 * the target {@code adder} (stage J_O: its result is a closure), for over-application. Used by
 * eco.runtime.ClosureClassesTest.
 */
public final class Adder extends Fn {
    public static final Adder INSTANCE = new Adder();

    public Adder() {
        super(1, KIND_BOXED);
    }

    @Override
    public Object call1(Object a) {
        return Prog.adder(Rt.unboxInt(a));
    }

    @Override
    public Object call_J_O(long a) {
        return Prog.adder(a);
    }
}
