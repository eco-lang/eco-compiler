import java.lang.invoke.*;

/** P7: a curried function returning closures, used in a loop: adder a = \b -> a + b; s += (adder i) j.
 *  Each iteration builds an intermediate closure; does escape analysis remove it? */
public final class P7 {
    static long add2(long a, long b) { return a + b; }
    public static Object e_add2(Object[] a) { return Long.valueOf(add2((Long) a[0], (Long) a[1])); }
    static final MethodHandle E = C0.entry(P7.class, "e_add2");
    static final MethodHandle M = MC.st(P7.class, "add2", MethodType.methodType(long.class, long.class, long.class));
    static final class A implements Fns.Fn1_J_J { final long a; A(long a) { this.a = a; } public long call(long b) { return add2(a, b); } }
    static final class K4 extends K { final long a; K4(long a) { this.a = a; } public int arity() { return 1; }
        public long call_J_J(long b) { return add2(a, b); } public Object call1(Object b) { return Long.valueOf(add2(a, (Long) b)); } public Object satN(Object[] x) { return call1(x[0]); } }
    // the "adder" functions as compiled (a direct call returning a closure)
    static Object adder0(long a) { return C0.create(E, 2, new Object[] {a}); }
    static Object adder1(long a) { return new A(a); }
    static Object adder2(long a) { return (Fns.Fn1_J_J) b -> add2(a, b); }
    static Object adder3(long a) { return new MC(MethodHandles.insertArguments(M, 0, a)); }
    static Object adder4(long a) { return new K4(a); }
    public static Case make(String v, int poll) {
        return new Case() {
            public long run(int it) {
                long s = 0; long j = 1000 + (it & 7);
                try {
                    for (long i = 0; i < 1000; i++) {
                        switch (v) {
                            case "D": s += add2(i, j); break;
                            case "L0": s += (Long) C0.apply1(adder0(i), j); break;
                            case "L1": { Object g = adder1(i); s += g instanceof Fns.Fn1_J_J q ? q.call(j) : (Long) Rt1.apply1(g, j); break; }
                            case "L2": { Object g = adder2(i); s += g instanceof Fns.Fn1_J_J q ? q.call(j) : (Long) Rt1.apply1(g, j); break; }
                            case "L3": { MethodHandle h = ((MC) adder3(i)).h; s += h.type() == MC.T_J_J ? (long) h.invokeExact(j) : 0; break; }
                            case "L4": s += ((K) adder4(i)).call_J_J(j); break;
                        }
                    }
                } catch (Throwable t) { throw new RuntimeException(t); }
                return s;
            }
            public long callsPerRun() { return 1000; }
        };
    }
}
