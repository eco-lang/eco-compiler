package eco.program.fn.support;

import eco.runtime.Rt;

/**
 * A hand-written instance of the generated closure-class contract (design_docs/jvm-backend/closures-and-calls.md §6):
 * the target {@code mix5} (stage arity 5, wider than the boxed entries): only {@code sat}, unboxing each
 * argument by its slot kind. Used by eco.runtime.ClosureClassesTest.
 */
public final class Mix5 extends Fn {
    public static final Mix5 INSTANCE = new Mix5();

    public Mix5() {
        super(5, KIND_FLOAT);
    }

    @Override
    public Object sat(Object[] a) {
        return Rt.boxFloat(Prog.mix5(Rt.unboxInt(a[0]), Rt.unboxFloat(a[1]), Rt.unboxChar(a[2]), a[3],
                Rt.unboxInt(a[4])));
    }
}
