import java.lang.invoke.MethodHandle;

/** P5: closures stored in data and called later: 1000 records { handler : Int -> Int, v : Int } built
 *  once (handlers from POLL distinct targets, like a Dict of handlers), then each record's handler is
 *  applied to its v. No closure creation in the timed loop. */
public final class P5 {
    record Rec(Object f, long v) {}
    static Rec[] recs(String v, int poll) {
        Rec[] r = new Rec[1000];
        for (int i = 0; i < 1000; i++) {
            int t = i % poll; long k = 100 + i;
            Object f = switch (v) { case "L0" -> Tg.l0t(t, k); case "L1", "L5" -> Tg.l1t(t, k); case "L2" -> Tg.l2t(t, k); case "L3" -> Tg.l3t(t, k); case "L4" -> Tg.l4t(t, k); case "L6" -> Sw.make(t, k); default -> null; };
            r[i] = new Rec(f, 5000 + i);
        }
        return r;
    }
    public static Case make(String v, int poll) {
        if (v.equals("D")) return null;
        Rec[] rs = recs(v, poll);
        return new Case() {
            public long run(int it) {
                long s = it & 3;
                switch (v) {
                    case "L0": for (Rec r : rs) s += (Long) C0.apply1(r.f(), Long.valueOf(r.v())); break;
                    case "L1": case "L2": for (Rec r : rs) { Object f = r.f(); s += f instanceof Fns.Fn1_J_J g ? g.call(r.v()) : (Long) Rt1.apply1(f, r.v()); } break;
                    case "L3": try { for (Rec r : rs) { MethodHandle h = ((MC) r.f()).h; s += h.type() == MC.T_J_J ? (long) h.invokeExact(r.v()) : (Long) MC.apply1(r.f(), r.v()); } } catch (Throwable t) { throw new RuntimeException(t); } break;
                    case "L4": case "L6": for (Rec r : rs) s += ((K) r.f()).call_J_J(r.v()); break;
                    case "L5": for (Rec r : rs) s += Tg.l5t(r.f(), r.v()); break;
                }
                return s;
            }
            public long callsPerRun() { return 1000; }
        };
    }
}
