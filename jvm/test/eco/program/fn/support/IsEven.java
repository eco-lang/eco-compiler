package eco.program.fn.support;

import eco.runtime.Rt;

/**
 * A hand-written instance of the generated closure-class contract (design_docs/jvm-backend/closures-and-calls.md §6):
 * one sibling of the {@code papCreateGroup} {isEven, isOdd}: its sibling capture is the non-final field
 * of its layout class CapsO, written after both siblings are allocated and before either escapes. Used
 * by eco.runtime.ClosureClassesTest.
 */
public final class IsEven extends CapsO {
    public IsEven() {
        super(1, KIND_BOXED, null);
    }

    @Override
    public Object call1(Object a) {
        return Prog.isEven$cap(c0, Rt.unboxInt(a));
    }

    @Override
    public Object call_J_O(long a) {
        return Prog.isEven$cap(c0, a);
    }
}
