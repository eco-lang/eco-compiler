package eco.program.fn.support;

import eco.runtime.Closure;
import eco.runtime.Rt;

/**
 * A hand-written instance of the per-program base class (design_docs/jvm-backend/closures-and-calls.md §5.4):
 * what sub-plan 03 emits as {@code eco/program/Fn} for a program whose own typed signatures are
 * {@code JJJ_J} and {@code OOJ_O}. Every closure class of the program extends it. Used by
 * eco.runtime.ClosureClassesTest.
 */
public abstract class Fn extends Closure {
    protected Fn(int arity, int resultKind) {
        super(arity, resultKind);
    }

    /** Box each argument by its kind, call the boxed entry, unbox the result by its kind. */
    public long call_JJJ_J(long a, long b, long c) {
        return Closure.resultJ(call3(Rt.boxInt(a), Rt.boxInt(b), Rt.boxInt(c)));
    }

    public Object call_OOJ_O(Object a, Object b, long c) {
        return call3(a, b, Rt.boxInt(c));
    }

    /** The slow path of a guarded call site: the closure is not a program closure. */
    public static long boxed_JJJ_J(Object f, long a, long b, long c) {
        return Closure.resultJ(((Closure) f).call3(Rt.boxInt(a), Rt.boxInt(b), Rt.boxInt(c)));
    }

    public static Object boxed_OOJ_O(Object f, Object a, Object b, long c) {
        return ((Closure) f).call3(a, b, Rt.boxInt(c));
    }
}
