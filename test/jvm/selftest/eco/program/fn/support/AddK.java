package eco.program.fn.support;

import eco.runtime.Rt;

/**
 * A hand-written instance of the generated closure-class contract (design_docs/jvm-backend/closures-and-calls.md §6):
 * what sub-plan 03 emits for the target {@code add$cap} (capture k : Int; stage J_J, in the runtime set): its
 * capture in the layout class CapsJ, the boxed entry of its stage and its typed entry. Used by
 * eco.runtime.ClosureClassesTest.
 */
public final class AddK extends CapsJ {
    public AddK(long c0) {
        super(1, KIND_INT, c0);
    }

    @Override
    public Object call1(Object a) {
        return Rt.boxInt(Prog.add$cap(c0, Rt.unboxInt(a)));
    }

    @Override
    public long call_J_J(long a) {
        return Prog.add$cap(c0, a);
    }
}
