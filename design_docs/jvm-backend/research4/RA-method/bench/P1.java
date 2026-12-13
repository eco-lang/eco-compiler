/** P1/P2: a higher-order function (generated code, like a user's `map f xs` over List Int) whose call
 *  site applies a function parameter `f : Int -> Int` (capturing a long). POLL = how many distinct
 *  closure targets reach the site (1 = known lambda, 2 = bimorphic, 8 = megamorphic = P2). */
public final class P1 {
    static final Lst.J LIST = Lst.range(1000, 1000);
    static final long K = 1000;
    public static Case make(String v, int poll) {
        return switch (v) {
            case "D" -> poll != 1 ? null : new Case() { public long run(int it) { return Lst.hash(mapD(K + (it & 7), LIST)); } public long callsPerRun() { return 1000; } };
            case "L0" -> new Case() { public long run(int it) { return Lst.hash(map0(Tg.l0t(it % poll, K + (it & 7)), LIST)); } public long callsPerRun() { return 1000; } };
            case "L1" -> new Case() { public long run(int it) { return Lst.hash(map1(Tg.l1t(it % poll, K + (it & 7)), LIST)); } public long callsPerRun() { return 1000; } };
            case "L2" -> new Case() { public long run(int it) { return Lst.hash(map1(Tg.l2t(it % poll, K + (it & 7)), LIST)); } public long callsPerRun() { return 1000; } };
            case "L3" -> new Case() { public long run(int it) { return Lst.hash(map3(Tg.l3t(it % poll, K + (it & 7)), LIST)); } public long callsPerRun() { return 1000; } };
            case "L4" -> new Case() { public long run(int it) { return Lst.hash(map4(Tg.l4t(it % poll, K + (it & 7)), LIST)); } public long callsPerRun() { return 1000; } };
            case "L5" -> new Case() { public long run(int it) { return Lst.hash(map5(Tg.l1t(it % poll, K + (it & 7)), LIST)); } public long callsPerRun() { return 1000; } };
            case "L6" -> new Case() { public long run(int it) { return Lst.hash(map4(Sw.make(it % poll, K + (it & 7)), LIST)); } public long callsPerRun() { return 1000; } };
            default -> null;
        };
    }
    // Output is built reversed in every variant (same cell allocation: 24 B/element).
    static Lst.J mapD(long k, Lst.J l) { Lst.J o = null; for (Lst.J c = l; c != null; c = c.tail) o = new Lst.J(Tg.t0(k, c.head), o); return o; }
    static Lst.J map0(Object f, Lst.J l) { Lst.J o = null; for (Lst.J c = l; c != null; c = c.tail) o = new Lst.J((Long) C0.apply1(f, Long.valueOf(c.head)), o); return o; }
    static Lst.J map1(Object f, Lst.J l) {
        Lst.J o = null;
        for (Lst.J c = l; c != null; c = c.tail) {
            long y = f instanceof Fns.Fn1_J_J g ? g.call(c.head) : (Long) Rt1.apply1(f, c.head);
            o = new Lst.J(y, o);
        }
        return o;
    }
    static Lst.J map3(Object f, Lst.J l) {
        Lst.J o = null;
        try {
            for (Lst.J c = l; c != null; c = c.tail) {
                java.lang.invoke.MethodHandle h = ((MC) f).h;
                long y = h.type() == MC.T_J_J ? (long) h.invokeExact(c.head) : (Long) MC.apply1(f, c.head);
                o = new Lst.J(y, o);
            }
        } catch (Throwable t) { throw new RuntimeException(t); }
        return o;
    }
    static Lst.J map4(Object f, Lst.J l) { Lst.J o = null; for (Lst.J c = l; c != null; c = c.tail) o = new Lst.J(((K) f).call_J_J(c.head), o); return o; }
    static Lst.J map5(Object f, Lst.J l) { Lst.J o = null; for (Lst.J c = l; c != null; c = c.tail) o = new Lst.J(Tg.l5t(f, c.head), o); return o; }
}
