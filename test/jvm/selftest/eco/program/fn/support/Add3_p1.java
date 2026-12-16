package eco.program.fn.support;

import eco.runtime.Rt;

/**
 * A hand-written instance of the generated closure-class contract (design_docs/jvm-backend/closures-and-calls.md §7.2):
 * the typed PAP class {@code add3~p1} (one held Int; stage JJ_J): a field per flat slot, the entries of the
 * remaining stage forwarding to the target without boxing, and the held-value accessors. Used by
 * eco.runtime.ClosureClassesTest.
 */
public final class Add3_p1 extends Fn {
    public final long c0;

    public Add3_p1(long c0) {
        super(2, KIND_INT);
        this.c0 = c0;
    }

    @Override
    public Object call2(Object a, Object b) {
        return Rt.boxInt(Prog.add3(c0, Rt.unboxInt(a), Rt.unboxInt(b)));
    }

    @Override
    public long call_JJ_J(long a, long b) {
        return Prog.add3(c0, a, b);
    }

    @Override
    public int heldCount() {
        return 1;
    }

    @Override
    public Object heldValue(int i) {
        return switch (i) {
            case 0 -> Rt.boxInt(c0);
            default -> throw new IndexOutOfBoundsException(i);
        };
    }
}
