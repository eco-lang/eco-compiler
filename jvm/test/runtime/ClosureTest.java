package runtime;

import eco.runtime.Closure;
import runtime.support.T;

/**
 * The generic apply over closure classes shaped as the compiler generates them
 * (design_docs/jvm-backend/closures-and-calls.md §6): under-, exact and over-saturation, stages, captures, self
 * capture, kernel closures, exceptions, a long over-application chain.
 */
public final class ClosureTest {
    private ClosureTest() {}

    private static long n(Object o) {
        return (Long) o;
    }

    /** add3 a b c, no captures: stage arity 3. */
    static final class Add3 extends Closure {
        Add3() {
            super(3);
        }

        @Override
        public Object call3(Object a, Object b, Object c) {
            return n(a) * 100 + n(b) * 10 + n(c);
        }
    }

    /** add3 with its first argument captured: stage arity 2 (captures do not count). */
    static final class Add3Cap extends Closure {
        final long c0;

        Add3Cap(long c0) {
            super(2);
            this.c0 = c0;
        }

        @Override
        public Object call2(Object b, Object c) {
            return c0 * 100 + n(b) * 10 + n(c);
        }
    }

    /** add2 with a captured: stage arity 1. */
    static final class Add2Cap extends Closure {
        final long c0;

        Add2Cap(long c0) {
            super(1);
            this.c0 = c0;
        }

        @Override
        public Object call1(Object b) {
            return c0 * 10 + n(b);
        }
    }

    /** Stage 1 of a two-stage function: takes a, returns add2 with a captured. */
    static final class CurryAdd extends Closure {
        CurryAdd() {
            super(1);
        }

        @Override
        public Object call1(Object a) {
            return new Add2Cap(n(a));
        }
    }

    /** Three stages: f a = \b c -> \d -> a b c d, digits concatenated. */
    static final class Stage1 extends Closure {
        Stage1() {
            super(1);
        }

        @Override
        public Object call1(Object a) {
            return new Stage2(n(a));
        }
    }

    static final class Stage2 extends Closure {
        final long c0;

        Stage2(long c0) {
            super(2);
            this.c0 = c0;
        }

        @Override
        public Object call2(Object b, Object c) {
            return new Stage3(c0, n(b), n(c));
        }
    }

    static final class Stage3 extends Closure {
        final long c0;
        final long c1;
        final long c2;

        Stage3(long c0, long c1, long c2) {
            super(1);
            this.c0 = c0;
            this.c1 = c1;
            this.c2 = c2;
        }

        @Override
        public Object call1(Object d) {
            return c0 * 1000 + c1 * 100 + c2 * 10 + n(d);
        }
    }

    /** fact self n: the self slot is `this` (self_capture_indices). */
    static final class Fact extends Closure {
        Fact() {
            super(1);
        }

        @Override
        public Object call1(Object a) {
            long k = n(a);
            return k <= 1 ? 1L : k * n(this.call1(k - 1));
        }
    }

    static final class Boom extends Closure {
        Boom() {
            super(1);
        }

        @Override
        public Object call1(Object a) {
            throw new IllegalStateException("boom");
        }
    }

    /** A closure with no override at all: neither its boxed entry nor sat. */
    static final class Bare extends Closure {
        Bare() {
            super(5);
        }
    }

    private static int arity(Object c) {
        return ((Closure) c).arity;
    }

    public static void main(String[] args) {
        T t = T.start("ClosureTest");

        Object add3 = new Add3();
        t.eq("remaining arity", 3, arity(add3));
        t.ok("no arguments give the closure itself", Closure.apply(add3, new Object[0]) == add3);

        Object p1 = Closure.apply(add3, new Object[] {1L});
        t.ok("under-saturation gives a closure", p1 instanceof Closure);
        t.eq("under-saturation remaining", 2, arity(p1));
        t.eq("the original is not mutated", 3, arity(add3));
        t.eq("exact saturation calls", 123L, Closure.apply(p1, new Object[] {2L, 3L}));
        t.eq("exact in one go", 456L, Closure.apply(add3, new Object[] {4L, 5L, 6L}));

        Object p2 = Closure.apply(p1, new Object[] {2L});
        Object p3 = Closure.apply(p1, new Object[] {5L});
        t.eq("partial applications share nothing (a)", 123L, Closure.apply1(p2, 3L));
        t.eq("partial applications share nothing (b)", 153L, Closure.apply1(p3, 3L));
        t.eq("p1 still takes two", 2, arity(p1));

        Object captured = new Add3Cap(7L);
        t.eq("captures do not count in the arity", 2, arity(captured));
        t.eq("captures come first", 789L, Closure.apply2(captured, 8L, 9L));
        t.eq("a partial application over a capture", 789L, Closure.apply1(Closure.apply1(captured, 8L), 9L));

        Object curry = new CurryAdd();
        t.eq("over-saturation applies the result", 12L, Closure.apply2(curry, 1L, 2L));
        Object mid = Closure.apply1(curry, 4L);
        t.ok("a closure returning a closure", mid instanceof Closure);
        t.eq("then applied", 45L, Closure.apply1(mid, 5L));

        Object f = new Stage1();
        t.eq("three stages in one apply", 1234L, Closure.apply4(f, 1L, 2L, 3L, 4L));
        Object f12 = Closure.apply2(f, 1L, 2L);
        t.eq("stop inside the second stage", 1, arity(f12));
        t.eq("finish across the third", 1234L, Closure.apply2(f12, 3L, 4L));
        Object f123 = Closure.apply3(f, 1L, 2L, 3L);
        t.ok("three args end at the third stage", f123 instanceof Closure);
        t.eq("its remaining", 1, arity(f123));
        t.eq("and saturate", 1234L, Closure.apply1(f123, 4L));
        t.eq("three stages through Closure.apply", 1234L, Closure.apply(f, new Object[] {1L, 2L, 3L, 4L}));

        t.eq("self capture is this", 120L, Closure.apply1(new Fact(), 5L));

        Object inc = Closure.ofFn1(x -> n(x) + 1);
        Object sub = Closure.ofFn2((x, y) -> n(x) - n(y));
        Object mad = Closure.ofFn3((x, y, z) -> n(x) * n(y) + n(z));
        t.eq("ofFn1", 8L, Closure.apply1(inc, 7L));
        t.eq("ofFn2", 3L, Closure.apply2(sub, 10L, 7L));
        t.eq("ofFn2 partial", 3L, Closure.apply1(Closure.apply1(sub, 10L), 7L));
        t.eq("ofFn3", 23L, Closure.apply3(mad, 4L, 5L, 3L));

        Object returnsInc = Closure.ofFn1(x -> inc);
        t.eq("kernel closure over-saturated", 11L, Closure.apply2(returnsInc, 0L, 10L));

        t.throwsA("a stage arity below 1", IllegalArgumentException.class, () -> new Closure(0) {});
        t.throwsA("a class of stage arity above 4 must override sat", AbstractMethodError.class,
                () -> Closure.apply(new Bare(), new Object[] {1L, 2L, 3L, 4L, 5L}));
        t.throwsA("exceptions pass through", IllegalStateException.class, () -> Closure.apply1(new Boom(), 1L));
        t.throwsA("over-application of a non-function", ClassCastException.class,
                () -> Closure.apply2(new Add2Cap(1L), 2L, 3L));

        // Deep over-application chain: a closure that returns itself, applied to many arguments at once.
        Object[] self = new Object[1];
        self[0] = Closure.ofFn1(x -> self[0]);
        Object[] many = new Object[100_000];
        java.util.Arrays.fill(many, 0L);
        t.ok("long over-application runs in a loop", Closure.apply(self[0], many) == self[0]);

        t.done();
    }
}
