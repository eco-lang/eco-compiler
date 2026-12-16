package eco.program.fn.support;

import eco.runtime.Rt;

/**
 * A hand-written instance of the generated closure-class contract (design_docs/jvm-backend/closures-and-calls.md §6):
 * the target {@code scale$cap} (capture k : Float; stage J_D). Used by eco.runtime.ClosureClassesTest.
 */
public final class Scale extends CapsD {
    public Scale(double c0) {
        super(1, KIND_FLOAT, c0);
    }

    @Override
    public Object call1(Object a) {
        return Rt.boxFloat(Prog.scale$cap(c0, Rt.unboxInt(a)));
    }

    @Override
    public double call_J_D(long a) {
        return Prog.scale$cap(c0, a);
    }
}
