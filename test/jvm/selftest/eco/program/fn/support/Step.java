package eco.program.fn.support;

import eco.runtime.Rt;

/**
 * A hand-written instance of the generated closure-class contract (design_docs/jvm-backend/closures-and-calls.md §6):
 * the target {@code step$cap} (capture sep : String; stage CO_O, a fold step). Used by
 * eco.runtime.ClosureClassesTest.
 */
public final class Step extends CapsO {
    public Step(Object c0) {
        super(2, KIND_BOXED, c0);
    }

    @Override
    public Object call2(Object a, Object b) {
        return Prog.step$cap(c0, Rt.unboxChar(a), b);
    }

    @Override
    public Object call_CO_O(int a, Object b) {
        return Prog.step$cap(c0, a, b);
    }
}
