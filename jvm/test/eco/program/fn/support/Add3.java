package eco.program.fn.support;

import eco.runtime.Rt;

/**
 * A hand-written instance of the generated closure-class contract (design_docs/jvm-backend/closures-and-calls.md §6):
 * the target {@code add3} with no captures (stage JJJ_J, a signature of the program's own {@link Fn}): the
 * shared {@code INSTANCE}, {@code call3}, the program's typed entry and the typed tails {@code sat_J_J}, {@code sat_JJ_J}. Used by
 * eco.runtime.ClosureClassesTest.
 */
public final class Add3 extends Fn {
    public static final Add3 INSTANCE = new Add3();

    public Add3() {
        super(3, KIND_INT);
    }

    @Override
    public Object call3(Object a, Object b, Object c) {
        return Rt.boxInt(Prog.add3(Rt.unboxInt(a), Rt.unboxInt(b), Rt.unboxInt(c)));
    }

    @Override
    public long call_JJJ_J(long a, long b, long c) {
        return Prog.add3(a, b, c);
    }

    @Override
    public long sat_J_J(Object[] held, long c) {
        return Prog.add3(Rt.unboxInt(held[0]), Rt.unboxInt(held[1]), c);
    }

    @Override
    public long sat_JJ_J(Object[] held, long b, long c) {
        return Prog.add3(Rt.unboxInt(held[0]), b, c);
    }
}
