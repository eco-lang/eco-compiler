/** L1/L2 generic apply (always correct; any closure, any argument count) and the generic PAP. */
public final class Rt1 {
    private Rt1() {}
    public static Object apply1(Object f, Object a) {
        Fn g = (Fn) f; if (g.arity() == 1) return g.sat1(a); return apply(f, new Object[] {a});
    }
    public static Object apply2(Object f, Object a, Object b) {
        Fn g = (Fn) f; if (g.arity() == 2) return g.sat2(a, b); return apply(f, new Object[] {a, b});
    }
    public static Object apply3(Object f, Object a, Object b, Object c) {
        Fn g = (Fn) f; if (g.arity() == 3) return g.sat3(a, b, c); return apply(f, new Object[] {a, b, c});
    }
    /** Loop, not recursion, over stages (constraint 10). */
    public static Object apply(Object f, Object[] args) {
        int off = 0; final int n = args.length;
        while (true) {
            Fn g = (Fn) f; int r = g.arity(); int left = n - off;
            if (left == 0) return f;
            if (left < r) { Object[] h = new Object[left]; System.arraycopy(args, off, h, 0, left); return g.pap(h); }
            Object[] s = new Object[r]; System.arraycopy(args, off, s, 0, r);
            Object res = g.satN(s);
            off += r; if (off == n) return res; f = res;
        }
    }
    /** Generic partial application: target + boxed prefix. Applying it re-enters the target's satN. */
    public static final class Pap implements Fn {
        final Fn fn; final Object[] held;
        private Pap(Fn fn, Object[] held) { this.fn = fn; this.held = held; }
        static Pap of(Fn g, Object[] h) {
            if (g instanceof Pap p) { Object[] all = new Object[p.held.length + h.length];
                System.arraycopy(p.held, 0, all, 0, p.held.length); System.arraycopy(h, 0, all, p.held.length, h.length);
                return new Pap(p.fn, all); }
            return new Pap(g, h);
        }
        public int arity() { return fn.arity() - held.length; }
        public Object satN(Object[] a) {
            Object[] all = new Object[held.length + a.length];
            System.arraycopy(held, 0, all, 0, held.length); System.arraycopy(a, 0, all, held.length, a.length);
            return fn.satN(all);
        }
        @Override public String toString() { return "<function>"; }
    }
}
