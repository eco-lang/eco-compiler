/** L4 generic apply and generic PAP. */
public final class Rt4 {
    private Rt4() {}
    public static Object apply(K f0, Object[] args) {
        Object f = f0; int off = 0; final int n = args.length;
        while (true) {
            K g = (K) f; int r = g.arity(); int left = n - off;
            if (left == 0) return f;
            if (left < r) { Object[] h = new Object[left]; System.arraycopy(args, off, h, 0, left); return Pap.of(g, h); }
            Object[] s = new Object[r]; System.arraycopy(args, off, s, 0, r);
            Object res = g.satN(s);
            off += r; if (off == n) return res; f = res;
        }
    }
    public static final class Pap extends K {
        final K fn; final Object[] held;
        private Pap(K fn, Object[] held) { this.fn = fn; this.held = held; }
        static Pap of(K g, Object[] h) {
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
        // Fast exact-arity entries for a PAP (no intermediate generic loop).
        @Override public Object call1(Object a) { return arity() == 1 ? satN(new Object[] {a}) : super.call1(a); }
    }
}
