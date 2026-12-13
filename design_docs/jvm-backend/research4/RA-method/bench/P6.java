/** P6: recursion through a closure. POLL=1: a local recursive function capturing k and ITSELF
 *  (self_capture_indices): go n acc = if n == 0 then acc else go (n-1) (acc+k), the recursive call made
 *  through the closure value. POLL=2: a mutually recursive pair (papCreateGroup) ev/od capturing each
 *  other and k. Depth 100 per call; 10 calls per run. */
public final class P6 {
    static final int DEPTH = 100;
    // ----- bodies (the typed $cap methods), each recursing through the closure value as compiled code would
    static long goD(long k, long n, long acc) { return n == 0 ? acc : goD(k, n - 1, acc + k); }
    static long evD(long k, long n, long acc) { return n == 0 ? acc : odD(k, n - 1, acc + k); }
    static long odD(long k, long n, long acc) { return n == 0 ? acc + 1 : evD(k, n - 1, acc * 3 + k); }
    // L0: captures in Object[] slots; self patched in after allocation
    static long go0(Object self, long k, long n, long acc) { return n == 0 ? acc : (Long) C0.apply2(self, n - 1, acc + k); }
    public static Object e_go0(Object[] a) { return go0(a[0], (Long) a[1], (Long) a[2], (Long) a[3]); }
    static long ev0(Object od, long k, long n, long acc) { return n == 0 ? acc : (Long) C0.apply2(od, n - 1, acc + k); }
    static long od0(Object ev, long k, long n, long acc) { return n == 0 ? acc + 1 : (Long) C0.apply2(ev, n - 1, acc * 3 + k); }
    public static Object e_ev0(Object[] a) { return ev0(a[0], (Long) a[1], (Long) a[2], (Long) a[3]); }
    public static Object e_od0(Object[] a) { return od0(a[0], (Long) a[1], (Long) a[2], (Long) a[3]); }
    static final java.lang.invoke.MethodHandle E_GO = C0.entry(P6.class, "e_go0"), E_EV = C0.entry(P6.class, "e_ev0"), E_OD = C0.entry(P6.class, "e_od0");
    // L1: self capture is `this` (no field); a group uses a field written once before publication
    static final class Go1 implements Fns.Fn2_JJ_J { final long k; Go1(long k) { this.k = k; }
        public long call(long n, long acc) { return go1(this, k, n, acc); } }
    static long go1(Object self, long k, long n, long acc) { return n == 0 ? acc : self instanceof Fns.Fn2_JJ_J g ? g.call(n - 1, acc + k) : (Long) Rt1.apply2(self, n - 1, acc + k); }
    static final class Ev1 implements Fns.Fn2_JJ_J { Object od; final long k; Ev1(long k) { this.k = k; }
        public long call(long n, long acc) { return n == 0 ? acc : od instanceof Fns.Fn2_JJ_J g ? g.call(n - 1, acc + k) : (Long) Rt1.apply2(od, n - 1, acc + k); } }
    static final class Od1 implements Fns.Fn2_JJ_J { Object ev; final long k; Od1(long k) { this.k = k; }
        public long call(long n, long acc) { return n == 0 ? acc + 1 : ev instanceof Fns.Fn2_JJ_J g ? g.call(n - 1, acc * 3 + k) : (Long) Rt1.apply2(ev, n - 1, acc * 3 + k); } }
    // L4
    static final class Go4 extends K { final long k; Go4(long k) { this.k = k; } public int arity() { return 2; }
        public long call_JJ_J(long n, long acc) { return n == 0 ? acc : call_JJ_J(n - 1, acc + k); }
        public Object call2(Object a, Object b) { return call_JJ_J((Long) a, (Long) b); } public Object satN(Object[] a) { return call2(a[0], a[1]); } }
    static final class Ev4 extends K { K od; final long k; Ev4(long k) { this.k = k; } public int arity() { return 2; }
        public long call_JJ_J(long n, long acc) { return n == 0 ? acc : od.call_JJ_J(n - 1, acc + k); }
        public Object call2(Object a, Object b) { return call_JJ_J((Long) a, (Long) b); } public Object satN(Object[] a) { return call2(a[0], a[1]); } }
    static final class Od4 extends K { K ev; final long k; Od4(long k) { this.k = k; } public int arity() { return 2; }
        public long call_JJ_J(long n, long acc) { return n == 0 ? acc + 1 : ev.call_JJ_J(n - 1, acc * 3 + k); }
        public Object call2(Object a, Object b) { return call_JJ_J((Long) a, (Long) b); } public Object satN(Object[] a) { return call2(a[0], a[1]); } }

    public static Case make(String v, int poll) {
        boolean mutual = poll == 2;
        return new Case() {
            public long run(int it) {
                long k = 3 + (it & 7), s = 0;
                for (int i = 0; i < 10; i++) {
                    switch (v) {
                        case "D": s += mutual ? evD(k, DEPTH, i) : goD(k, DEPTH, i); break;
                        case "L0": {
                            Object f;
                            if (mutual) { Object ev = C0.create(E_EV, 4, new Object[] {null, k}), od = C0.create(E_OD, 4, new Object[] {null, k});
                                          C0.patchSelf(ev, 0, od); C0.patchSelf(od, 0, ev); f = ev; }
                            else { f = C0.create(E_GO, 4, new Object[] {null, k}); C0.patchSelf(f, 0, f); }
                            s += (Long) C0.apply2(f, (long) DEPTH, (long) i); break;
                        }
                        case "L1": {
                            Object f;
                            if (mutual) { Ev1 ev = new Ev1(k); Od1 od = new Od1(k); ev.od = od; od.ev = ev; f = ev; } else f = new Go1(k);
                            s += f instanceof Fns.Fn2_JJ_J g ? g.call(DEPTH, i) : (Long) Rt1.apply2(f, (long) DEPTH, (long) i); break;
                        }
                        case "L4": {
                            K f;
                            if (mutual) { Ev4 ev = new Ev4(k); Od4 od = new Od4(k); ev.od = od; od.ev = ev; f = ev; } else f = new Go4(k);
                            s += f.call_JJ_J(DEPTH, i); break;
                        }
                    }
                }
                return s;
            }
            public long callsPerRun() { return 10L * DEPTH; }
        };
    }
}
