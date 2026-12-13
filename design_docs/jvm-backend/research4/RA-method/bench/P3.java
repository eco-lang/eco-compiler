import java.lang.invoke.*;

/** P3: partial application of add3 : Int -> Int -> Int -> Int (zero captures, interned singleton)
 *  through a function VALUE (loaded from an array, so the JIT cannot constant-fold it).
 *  POLL selects the sub-pattern: 1 = one argument at a time (f a) b) c; 2 = two then one (f a b) c;
 *  3 = saturated (f a b c); 4 = over-application: adder : Int -> (Int -> Int) (stage arity 1 returning
 *  a closure) applied to two arguments at once (with the stage-hint split, as Eco's GlobalOpt emits). */
public final class P3 {
    static long add3(long a, long b, long c) { return a + b + c; }
    static long add2(long a, long b) { return a + b; }
    // L0 entries
    public static Object e_add3(Object[] a) { return Long.valueOf(add3((Long) a[0], (Long) a[1], (Long) a[2])); }
    public static Object e_add2(Object[] a) { return Long.valueOf(add2((Long) a[0], (Long) a[1])); }
    public static Object e_adder(Object[] a) { return C0.create(E_ADD2, 2, new Object[] {a[0]}); }
    static final MethodHandle E_ADD2 = C0.entry(P3.class, "e_add2");
    static final Object[] F0 = {C0.create(C0.entry(P3.class, "e_add3"), 3, new Object[0]), C0.create(C0.entry(P3.class, "e_adder"), 1, new Object[0])};
    // L1: AOT classes. A_add3 also overrides pap() with typed PAP classes (variant L1s).
    static final class A_add3 implements Fns.Fn3_JJJ_J { static final A_add3 I = new A_add3(); public long call(long a, long b, long c) { return add3(a, b, c); } }
    static final class A_add3s implements Fns.Fn3_JJJ_J { static final A_add3s I = new A_add3s(); public long call(long a, long b, long c) { return add3(a, b, c); }
        public Fn pap(Object[] h) { return h.length == 1 ? new A_add3_1((Long) h[0]) : new A_add3_2((Long) h[0], (Long) h[1]); } }
    static final class A_add3_1 implements Fns.Fn2_JJ_J { final long a; A_add3_1(long a) { this.a = a; } public long call(long b, long c) { return add3(a, b, c); }
        public Fn pap(Object[] h) { return new A_add3_2(a, (Long) h[0]); } }
    static final class A_add3_2 implements Fns.Fn1_J_J { final long a, b; A_add3_2(long a, long b) { this.a = a; this.b = b; } public long call(long c) { return add3(a, b, c); } }
    static final class A_addk implements Fns.Fn1_J_J { final long k; A_addk(long k) { this.k = k; } public long call(long x) { return add2(k, x); } }
    static final class A_adder implements Fns.Fn1_J_O { static final A_adder I = new A_adder(); public Object call(long k) { return new A_addk(k); } }
    static final Object[] F1 = {A_add3.I, A_adder.I};
    static final Object[] F1S = {A_add3s.I, A_adder.I};
    static final Object[] F2 = {(Fns.Fn3_JJJ_J) (a, b, c) -> add3(a, b, c), (Fns.Fn1_J_O) k -> (Fns.Fn1_J_J) x -> add2(k, x)};
    // L3
    static final MethodHandle MH_ADD2 = MC.st(P3.class, "add2", MethodType.methodType(long.class, long.class, long.class));
    static Object mhAdder(long k) { return new MC(MethodHandles.insertArguments(MH_ADD2, 0, k)); }
    static final Object[] F3 = {new MC(MC.st(P3.class, "add3", MethodType.methodType(long.class, long.class, long.class, long.class))),
                                new MC(MC.st(P3.class, "mhAdder", MethodType.methodType(Object.class, long.class)))};
    // L4
    static final class K_add3 extends K { static final K_add3 I = new K_add3(); public int arity() { return 3; }
        public long call_JJJ_J(long a, long b, long c) { return add3(a, b, c); }
        public Object call3(Object a, Object b, Object c) { return Long.valueOf(add3((Long) a, (Long) b, (Long) c)); }
        public Object satN(Object[] a) { return call3(a[0], a[1], a[2]); } }
    static final class K_addk extends K { final long k; K_addk(long k) { this.k = k; } public int arity() { return 1; }
        public long call_J_J(long x) { return add2(k, x); } public Object call1(Object a) { return Long.valueOf(add2(k, (Long) a)); }
        public Object satN(Object[] a) { return call1(a[0]); } }
    static final class K_adder extends K { static final K_adder I = new K_adder(); public int arity() { return 1; }
        public Object call_J_O(long k) { return new K_addk(k); } public Object call1(Object a) { return new K_addk((Long) a); }
        public Object satN(Object[] a) { return call1(a[0]); } }
    static final Object[] F4 = {K_add3.I, K_adder.I};

    static Object[] fs = null; // set per case; read each iteration (not constant)
    public static Case make(String v, int sub) {
        Object[] tbl = switch (v) { case "L0" -> F0; case "L1" -> F1; case "L1s" -> F1S; case "L2" -> F2; case "L3" -> F3; case "L4" -> F4; default -> null; };
        if (!v.equals("D") && tbl == null) return null;
        fs = tbl;
        return new Case() {
            public long run(int it) {
                long s = 0;
                for (int i = 0; i < 1000; i++) {
                    long a = 1000 + i, b = it & 1023, c = 3000;
                    s += switch (v) { case "D" -> d(sub, a, b, c); case "L0" -> l0(sub, a, b, c); case "L1", "L1s", "L2" -> l1(sub, a, b, c);
                                      case "L3" -> l3(sub, a, b, c); default -> l4(sub, a, b, c); };
                }
                return s;
            }
            public long callsPerRun() { return 1000; }
        };
    }
    static long d(int sub, long a, long b, long c) { return sub == 4 ? add2(a, b) : add3(a, b, c); }
    static long l0(int sub, long a, long b, long c) {
        Object[] t = fs;
        switch (sub) {
            case 1: { Object g = C0.apply1(t[0], a); Object h = C0.apply1(g, b); return (Long) C0.apply1(h, c); }
            case 2: { Object g = C0.apply2(t[0], a, b); return (Long) C0.apply1(g, c); }
            case 3: return (Long) C0.apply3(t[0], a, b, c);
            default: return (Long) C0.apply2(t[1], a, b);
        }
    }
    static long l1(int sub, long a, long b, long c) {
        Object[] t = fs; Object f = t[0];
        switch (sub) {
            case 1: { Object g = Rt1.apply1(f, a); Object h = Rt1.apply1(g, b);
                      return h instanceof Fns.Fn1_J_J q ? q.call(c) : (Long) Rt1.apply1(h, c); }
            case 2: { Object g = Rt1.apply2(f, a, b); return g instanceof Fns.Fn1_J_J q ? q.call(c) : (Long) Rt1.apply1(g, c); }
            case 3: return f instanceof Fns.Fn3_JJJ_J q ? q.call(a, b, c) : (Long) Rt1.apply3(f, a, b, c);
            default: { Object ad = t[1];
                       Object g = ad instanceof Fns.Fn1_J_O q ? q.call(a) : Rt1.apply1(ad, a);   // stage hint 1: split
                       return g instanceof Fns.Fn1_J_J q2 ? q2.call(b) : (Long) Rt1.apply1(g, b); }
        }
    }
    static long l3(int sub, long a, long b, long c) {
        Object[] t = fs;
        try {
            switch (sub) {
                case 1: { Object g = MC.apply1(t[0], a); Object h = MC.apply1(g, b); MethodHandle m = ((MC) h).h;
                          return m.type() == MC.T_J_J ? (long) m.invokeExact(c) : (Long) MC.apply1(h, c); }
                case 2: { Object g = MC.apply2(t[0], a, b); MethodHandle m = ((MC) g).h;
                          return m.type() == MC.T_J_J ? (long) m.invokeExact(c) : (Long) MC.apply1(g, c); }
                case 3: { MethodHandle m = ((MC) t[0]).h;
                          return m.type() == MC.T_JJJ_J ? (long) m.invokeExact(a, b, c) : (Long) MC.apply(t[0], new Object[] {a, b, c}); }
                default: { MethodHandle m = ((MC) t[1]).h;
                           Object g = m.type() == MC.T_J_O ? (Object) m.invokeExact(a) : MC.apply1(t[1], a);
                           MethodHandle m2 = ((MC) g).h;
                           return m2.type() == MC.T_J_J ? (long) m2.invokeExact(b) : (Long) MC.apply1(g, b); }
            }
        } catch (Throwable e) { throw new RuntimeException(e); }
    }
    static long l4(int sub, long a, long b, long c) {
        Object[] t = fs; K f = (K) t[0];
        switch (sub) {
            case 1: { K g = (K) f.call1(a); K h = (K) g.call1(b); return h.call_J_J(c); }
            case 2: { K g = (K) f.call2(a, b); return g.call_J_J(c); }
            case 3: return f.call_JJJ_J(a, b, c);
            default: { K g = (K) ((K) t[1]).call_J_O(a); return g.call_J_J(b); }
        }
    }
}
