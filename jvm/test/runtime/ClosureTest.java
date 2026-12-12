package runtime;

import eco.runtime.Closure;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import runtime.support.T;

/** Closure creation and the generic apply: under-, exact and over-saturation, stages, self capture. */
public final class ClosureTest {
    private ClosureTest() {}

    private static long n(Object o) {
        return (Long) o;
    }

    // Generic entries, (Object[])Object, as the lowering generates them.
    static Object add3(Object[] a) {
        return n(a[0]) * 100 + n(a[1]) * 10 + n(a[2]);
    }

    /** Stage 1 of a two-stage function: takes a, returns a closure of add2 with a captured. */
    static Object curryAdd(Object[] a) {
        return Closure.create(entry("add2"), 2, new Object[] {a[0]});
    }

    static Object add2(Object[] a) {
        return n(a[0]) * 10 + n(a[1]);
    }

    /** Three stages: f a = \b c -> \d -> a b c d, digits concatenated. */
    static Object stage1(Object[] a) {
        return Closure.create(entry("stage2"), 3, new Object[] {a[0]});
    }

    static Object stage2(Object[] a) {
        return Closure.create(entry("stage3"), 4, new Object[] {a[0], a[1], a[2]});
    }

    static Object stage3(Object[] a) {
        return n(a[0]) * 1000 + n(a[1]) * 100 + n(a[2]) * 10 + n(a[3]);
    }

    /** fact self n: slot 0 is the closure itself (self_capture_indices). */
    static Object fact(Object[] a) {
        long k = n(a[1]);
        return k <= 1 ? 1L : k * n(Closure.apply1(a[0], k - 1));
    }

    static Object boom(Object[] a) {
        throw new IllegalStateException("boom");
    }

    static MethodHandle entry(String name) {
        try {
            return MethodHandles.lookup().findStatic(ClosureTest.class, name, Closure.ENTRY_TYPE);
        } catch (ReflectiveOperationException e) {
            throw new AssertionError(e);
        }
    }

    public static void main(String[] args) {
        T t = T.start("ClosureTest");

        Object add3 = Closure.create(entry("add3"), 3, new Object[0]);
        t.eq("remaining arity", 3, Closure.remainingArity(add3));
        t.ok("no arguments give the closure itself", Closure.apply(add3, new Object[0]) == add3);

        Object p1 = Closure.apply(add3, new Object[] {1L});
        t.ok("under-saturation gives a closure", p1 instanceof Closure);
        t.eq("under-saturation remaining", 2, Closure.remainingArity(p1));
        t.eq("the original is not mutated", 0, ((Closure) add3).applied.length);
        t.eq("exact saturation calls", 123L, Closure.apply(p1, new Object[] {2L, 3L}));
        t.eq("exact in one go", 456L, Closure.apply(add3, new Object[] {4L, 5L, 6L}));

        Object p2 = Closure.apply(p1, new Object[] {2L});
        Object p3 = Closure.apply(p1, new Object[] {5L});
        t.eq("partial applications share nothing (a)", 123L, Closure.apply1(p2, 3L));
        t.eq("partial applications share nothing (b)", 153L, Closure.apply1(p3, 3L));
        t.eq("p1 still takes two", 2, Closure.remainingArity(p1));

        Object captured = Closure.create(entry("add3"), 3, new Object[] {7L});
        t.eq("captures count as applied", 2, Closure.remainingArity(captured));
        t.eq("captures come first", 789L, Closure.apply2(captured, 8L, 9L));

        Object curry = Closure.create(entry("curryAdd"), 1, new Object[0]);
        t.eq("over-saturation applies the result", 12L, Closure.apply2(curry, 1L, 2L));
        Object mid = Closure.apply1(curry, 4L);
        t.ok("a closure returning a closure", mid instanceof Closure);
        t.eq("then applied", 45L, Closure.apply1(mid, 5L));

        Object f = Closure.create(entry("stage1"), 1, new Object[0]);
        t.eq("three stages in one apply", 1234L, Closure.apply4(f, 1L, 2L, 3L, 4L));
        Object f12 = Closure.apply2(f, 1L, 2L);
        t.eq("stop inside the second stage", 1, Closure.remainingArity(f12));
        t.eq("finish across the third", 1234L, Closure.apply2(f12, 3L, 4L));
        Object f123 = Closure.apply3(f, 1L, 2L, 3L);
        t.ok("three args end at the third stage", f123 instanceof Closure);
        t.eq("its remaining", 1, Closure.remainingArity(f123));
        t.eq("and saturate", 1234L, Closure.apply1(f123, 4L));

        Object fact = Closure.create(entry("fact"), 2, new Object[] {null});
        Closure.patchSelf(fact, 0, fact);
        t.eq("self capture via patchSelf", 120L, Closure.apply1(fact, 5L));

        Object inc = Closure.ofFn1(x -> n(x) + 1);
        Object sub = Closure.ofFn2((x, y) -> n(x) - n(y));
        Object mad = Closure.ofFn3((x, y, z) -> n(x) * n(y) + n(z));
        t.eq("ofFn1", 8L, Closure.apply1(inc, 7L));
        t.eq("ofFn2", 3L, Closure.apply2(sub, 10L, 7L));
        t.eq("ofFn2 partial", 3L, Closure.apply1(Closure.apply1(sub, 10L), 7L));
        t.eq("ofFn3", 23L, Closure.apply3(mad, 4L, 5L, 3L));

        Object returnsInc = Closure.ofFn1(x -> inc);
        t.eq("kernel closure over-saturated", 11L, Closure.apply2(returnsInc, 0L, 10L));

        t.throwsA("wrong entry type", IllegalArgumentException.class,
                () -> Closure.create(MethodHandles.constant(Object.class, 1L), 1, new Object[0]));
        t.throwsA("too many captures", IllegalArgumentException.class,
                () -> Closure.create(entry("add2"), 2, new Object[3]));
        Object bad = Closure.create(entry("boom"), 1, new Object[0]);
        t.throwsA("exceptions pass through", IllegalStateException.class, () -> Closure.apply1(bad, 1L));

        // Deep over-application chain: a closure that returns itself, applied to many arguments at once.
        Object[] self = new Object[1];
        self[0] = Closure.ofFn1(x -> self[0]);
        Object[] many = new Object[100_000];
        java.util.Arrays.fill(many, 0L);
        t.ok("long over-application runs in a loop", Closure.apply(self[0], many) == self[0]);

        t.done();
    }
}
