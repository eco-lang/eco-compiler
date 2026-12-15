package eco.program.fn.support;

import eco.runtime.Rt;

/**
 * A hand-written instance of the generated closure-class contract (design_docs/jvm-backend/closures-and-calls.md §6):
 * the target {@code upper} (stage C_C). Used by eco.runtime.ClosureClassesTest.
 */
public final class Upper extends Fn {
    public static final Upper INSTANCE = new Upper();

    public Upper() {
        super(1, KIND_CHAR);
    }

    @Override
    public Object call1(Object a) {
        return Rt.boxChar(Prog.upper(Rt.unboxChar(a)));
    }

    @Override
    public int call_C_C(int a) {
        return Prog.upper(a);
    }
}
