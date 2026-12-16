package eco.program.fn.support;


/**
 * A hand-written instance of the generated closure-class contract (design_docs/jvm-backend/closures-and-calls.md §6):
 * the wide target {@code sum300} (300 parameter slots, over the JVM's 255): the array convention, only
 * {@code sat}, the boxed arguments passed as they are. Stage arity above 20: no shared instance. Used by
 * eco.runtime.ClosureClassesTest.
 */
public final class Sum300 extends Fn {
    public Sum300() {
        super(300, KIND_BOXED);
    }

    @Override
    public Object sat(Object[] a) {
        return Prog.sum300(a);
    }
}
