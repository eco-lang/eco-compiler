package eco.program.fn.support;

import eco.runtime.Closure;

/**
 * A hand-written instance of the generated closure-class contract (design_docs/jvm-backend/closures-and-calls.md §6):
 * the wide target {@code sum2047$cap} with three captures: the captures boxed in one array field, {@code
 * sat} concatenating them with the arguments. Used by eco.runtime.ClosureClassesTest.
 */
public final class Sum2047 extends Fn {
    public final Object[] cs;

    public Sum2047(Object[] cs) {
        super(2047 - 3, KIND_BOXED);
        this.cs = cs;
    }

    @Override
    public Object sat(Object[] a) {
        return Prog.sum2047$cap(Closure.concat(cs, a));
    }
}
