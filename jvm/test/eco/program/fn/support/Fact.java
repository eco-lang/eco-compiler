package eco.program.fn.support;

import eco.runtime.Rt;

/**
 * A hand-written instance of the generated closure-class contract (design_docs/jvm-backend/closures-and-calls.md §6):
 * the self-capturing target {@code fact$cap} (self_capture_indices [0]): the self slot of its layout class holds
 * {@code this} (written after the super call, so that another member of a layout group reading it by
 * position finds the closure); its own forwarders pass {@code this}. Used by eco.runtime.ClosureClassesTest.
 */
public final class Fact extends CapsO {
    public Fact() {
        super(1, KIND_INT, null);
        this.c0 = this;
    }

    @Override
    public Object call1(Object a) {
        return Rt.boxInt(Prog.fact$cap(this, Rt.unboxInt(a)));
    }

    @Override
    public long call_J_J(long a) {
        return Prog.fact$cap(this, a);
    }
}
