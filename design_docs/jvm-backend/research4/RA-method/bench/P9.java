import java.lang.invoke.MethodHandle;

/** P9: predicate callback with a Bool result (List.filter over List Int, generated HOF). Bool is boxed at
 *  every closure boundary in Eco (Boolean.TRUE/FALSE constants: no allocation, a compare). L4z: a raw
 *  boolean result entry (call_J_Z) for comparison. POLL = distinct predicates reaching the site. */
public final class P9 {
    static final Lst.J LIST = Lst.range(1000, 1000);
    static final long K0 = 1;
    public static Case make(String v, int poll) {
        java.util.function.IntFunction<Lst.J> body = switch (v) {
            case "D" -> poll != 1 ? null : it -> filterD(K0 + (it & 3), LIST);
            case "L0" -> it -> filter0(Tg.l0p(it % poll, K0 + (it & 3)), LIST);
            case "L1" -> it -> filter1(Tg.l1p(it % poll, K0 + (it & 3)), LIST);
            case "L2" -> it -> filter1(Tg.l2p(it % poll, K0 + (it & 3)), LIST);
            case "L3" -> it -> filter3(Tg.l3p(it % poll, K0 + (it & 3)), LIST);
            case "L4" -> it -> filter4(Tg.l4p(it % poll, K0 + (it & 3)), LIST);
            case "L4z" -> it -> filter4z(Tg.l4p(it % poll, K0 + (it & 3)), LIST);
            case "L5" -> it -> filter5(Tg.l1p(it % poll, K0 + (it & 3)), LIST);
            default -> null;
        };
        if (body == null) return null;
        return new Case() { public long run(int it) { return Lst.hash(body.apply(it)); } public long callsPerRun() { return 1000; } };
    }
    static Lst.J filterD(long k, Lst.J l) { Lst.J o = null; for (Lst.J c = l; c != null; c = c.tail) if (Tg.p0(k, c.head) == Boolean.TRUE) o = new Lst.J(c.head, o); return o; }
    static Lst.J filter0(Object f, Lst.J l) { Lst.J o = null; for (Lst.J c = l; c != null; c = c.tail) if (C0.apply1(f, Long.valueOf(c.head)) == Boolean.TRUE) o = new Lst.J(c.head, o); return o; }
    static Lst.J filter1(Object f, Lst.J l) { Lst.J o = null; for (Lst.J c = l; c != null; c = c.tail) { Object r = f instanceof Fns.Fn1_J_O g ? g.call(c.head) : Rt1.apply1(f, c.head); if (r == Boolean.TRUE) o = new Lst.J(c.head, o); } return o; }
    static Lst.J filter3(Object f, Lst.J l) { Lst.J o = null; try { for (Lst.J c = l; c != null; c = c.tail) { MethodHandle h = ((MC) f).h; Object r = h.type() == MC.T_J_O ? (Object) h.invokeExact(c.head) : MC.apply1(f, c.head); if (r == Boolean.TRUE) o = new Lst.J(c.head, o); } } catch (Throwable t) { throw new RuntimeException(t); } return o; }
    static Lst.J filter4(Object f, Lst.J l) { K k = (K) f; Lst.J o = null; for (Lst.J c = l; c != null; c = c.tail) if (k.call_J_O(c.head) == Boolean.TRUE) o = new Lst.J(c.head, o); return o; }
    static Lst.J filter4z(Object f, Lst.J l) { K k = (K) f; Lst.J o = null; for (Lst.J c = l; c != null; c = c.tail) if (k.call_J_Z(c.head)) o = new Lst.J(c.head, o); return o; }
    static Lst.J filter5(Object f, Lst.J l) { Lst.J o = null; for (Lst.J c = l; c != null; c = c.tail) if (Tg.l5p(f, c.head) == Boolean.TRUE) o = new Lst.J(c.head, o); return o; }
}
