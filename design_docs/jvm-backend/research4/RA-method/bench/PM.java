import java.lang.invoke.*;

/** Part 1(f): MethodHandle invocation paths (run with -Dpollute=0). Each run does 1000 calls of
 *  f(x) = x + k. POLL = number of distinct handles/receivers rotating through the site.
 *  sfinal: invokeExact on a static final handle (constant). field: handle in a final instance field of a
 *  holder read from an array (not constant). spreader: (Object[])Object spreader handle (Eco today's
 *  entry shape). iwa: invokeWithArguments. bind: insertArguments per call (PAP creation) + invoke.
 *  mcs: hand-written inline cache: MutableCallSite.dynamicInvoker() in a static final. iface: typed
 *  interface call on objects read from the same array (L1). direct: static call. */
public final class PM {
    static long f(long k, long x) { return x + k; }
    static long g(long k, long x) { return x * k; }
    static final MethodHandle F = MC.st(PM.class, "f", MethodType.methodType(long.class, long.class, long.class));
    static final MethodHandle G = MC.st(PM.class, "g", MethodType.methodType(long.class, long.class, long.class));
    static final MethodHandle F7 = MethodHandles.insertArguments(F, 0, 7L);
    static final MutableCallSite MCS = new MutableCallSite(F7);
    static final MethodHandle MCS_INV = MCS.dynamicInvoker();
    static final class H { final MethodHandle h; final MethodHandle spread; H(MethodHandle h) { this.h = h;
        this.spread = h.asType(MethodType.methodType(Object.class, Object.class)).asSpreader(Object[].class, 1); } }
    static final class AF implements Fns.Fn1_J_J { final long k; AF(long k) { this.k = k; } public long call(long x) { return f(k, x); } }
    static final class AG implements Fns.Fn1_J_J { final long k; AG(long k) { this.k = k; } public long call(long x) { return g(k, x); } }
    public static Case make(String v, int poll) {
        H[] hs = new H[8]; Object[] objs = new Object[8];
        for (int i = 0; i < 8; i++) { int t = i % poll; long k = 7 + (t / 2);
            hs[i] = new H(MethodHandles.insertArguments((t & 1) == 0 ? F : G, 0, k)); objs[i] = (t & 1) == 0 ? new AF(k) : new AG(k); }
        return new Case() {
            public long run(int it) {
                long s = 0;
                try {
                    for (int i = 0; i < 1000; i++) {
                        long x = 1000 + i;
                        switch (v) {
                            case "direct": s += f(7, x); break;
                            case "sfinal": s += (long) F7.invokeExact(x); break;
                            case "field": s += (long) hs[i & 7].h.invokeExact(x); break;
                            case "spreader": s += (Long) (Object) hs[i & 7].spread.invokeExact(new Object[] {(Object) x}); break;
                            case "iwa": s += (Long) hs[i & 7].h.invokeWithArguments(x); break;
                            case "bind": s += (long) MethodHandles.insertArguments(F, 0, 7L + (i & 1)).invokeExact(x); break;
                            case "mcs": s += (long) MCS_INV.invokeExact(x); break;
                            case "iface": s += ((Fns.Fn1_J_J) objs[i & 7]).call(x); break;
                        }
                    }
                } catch (Throwable t) { throw new RuntimeException(t); }
                return s;
            }
            public long callsPerRun() { return 1000; }
        };
    }
}
