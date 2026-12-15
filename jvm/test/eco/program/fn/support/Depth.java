package eco.program.fn.support;

import eco.runtime.Rt;

/**
 * A hand-written instance of the generated closure-class contract (design_docs/jvm-backend/closures-and-calls.md §6):
 * the self-capturing target {@code depth$cap}, for the stack-depth probe. Used by
 * eco.runtime.ClosureClassesTest.
 */
public final class Depth extends Fn {
    public Depth() {
        super(1, KIND_INT);
    }

    @Override
    public Object call1(Object a) {
        return Rt.boxInt(Prog.depth$cap(this, Rt.unboxInt(a)));
    }

    @Override
    public long call_J_J(long a) {
        return Prog.depth$cap(this, a);
    }
}
