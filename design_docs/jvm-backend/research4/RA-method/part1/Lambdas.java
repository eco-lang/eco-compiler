import java.util.function.*;

/** Part 1 (a)-(d): how javac lowers lambdas, method references, anonymous and hand-written closure classes. */
public class Lambdas {
    interface Fn2_JJ_J { long call(long a, long b); }      // custom primitive interface
    interface Fn1_O_O { Object call(Object a); }

    static long addK(long x, long k) { return x + k; }
    long inst(long x) { return x + 1; }

    // (a) non-capturing
    static LongUnaryOperator nonCapturing() { return x -> x + 1; }
    // (a) capturing long, double, object, int
    static LongUnaryOperator capLong(long k) { return x -> x + k; }
    static DoubleUnaryOperator capDouble(double k) { return x -> x * k; }
    static Function<String, String> capObj(String s) { return x -> x + s; }
    static IntSupplier capInt(int i) { return () -> i; }
    static Supplier<Long> boxedSupplier(long k) { return () -> k; }   // result must be boxed
    static ToLongFunction<Object> toLong() { return o -> o.hashCode(); }
    static BiFunction<Long, Long, Long> boxedBi() { return (a, b) -> a + b; }
    static LongBinaryOperator primBi() { return (a, b) -> a + b; }
    static Fn2_JJ_J custom(long k) { return (a, b) -> a + b + k; }
    // capturing `this`
    LongUnaryOperator capThis() { return x -> inst(x); }

    // (b) method references
    static LongBinaryOperator staticRef() { return Lambdas::addK; }
    static LongUnaryOperator boundRef(Lambdas l) { return l::inst; }
    static ToLongFunction<Lambdas> unboundRef() { return Lambdas::hashOf; }
    static long hashOf(Lambdas l) { return 7; }

    // (c) anonymous inner class
    static LongUnaryOperator anon(long k) {
        return new LongUnaryOperator() { public long applyAsLong(long x) { return x + k; } };
    }

    // (d) hand-written closure class (what an AOT compiler would emit)
    static final class AddK implements LongUnaryOperator {
        final long k;
        AddK(long k) { this.k = k; }
        public long applyAsLong(long x) { return x + k; }
    }
    record AddKRec(long k) implements LongUnaryOperator {
        public long applyAsLong(long x) { return x + k; }
    }

    // call site
    static long use(LongUnaryOperator f, long x) { return f.applyAsLong(x); }

    public static void main(String[] a) {
        System.out.println(use(capLong(3), 4) + use(nonCapturing(), 1) + use(new AddK(2), 1));
        System.out.println(nonCapturing() == nonCapturing());          // singleton?
        System.out.println(capLong(1) == capLong(1));
        System.out.println(capLong(1).getClass() + " hidden=" + capLong(1).getClass().isHidden());
        System.out.println(nonCapturing().getClass() + " " + capLong(1).getClass().getDeclaredFields().length + " fields");
    }
}
