/** Constraint 10: how deep can a non-tail recursion through a closure go before StackOverflowError, per
 *  lowering (cold = interpreted, warm = after JIT). usage: java -Xss1m StackDepth L0|L1|L4|D */
public final class StackDepth {
    static long depth;
    static long rec0(Object self, long n) { depth = n; return 1 + (Long) C0.apply1(self, n + 1); }
    public static Object e_rec0(Object[] a) { return rec0(a[0], (Long) a[1]); }
    static final class R1 implements Fns.Fn1_J_J { public long call(long n) { depth = n; return 1 + call2(this, n + 1); } }
    static long call2(Object f, long n) { return f instanceof Fns.Fn1_J_J g ? g.call(n) : (Long) Rt1.apply1(f, n); }
    static final class R4 extends K { public int arity() { return 1; } public long call_J_J(long n) { depth = n; return 1 + call_J_J(n + 1); }
        public Object call1(Object a) { return call_J_J((Long) a); } public Object satN(Object[] a) { return call1(a[0]); } }
    static long recD(long n) { depth = n; return 1 + recD(n + 1); }
    static long once(String v) {
        depth = 0;
        try {
            switch (v) {
                case "L0": { Object c = C0.create(C0.entry(StackDepth.class, "e_rec0"), 2, new Object[] {null}); C0.patchSelf(c, 0, c); C0.apply1(c, 0L); break; }
                case "L1": new R1().call(0); break;
                case "L4": new R4().call_J_J(0); break;
                default: recD(0);
            }
        } catch (StackOverflowError e) { }
        return depth;
    }
    public static void main(String[] a) {
        long cold = once(a[0]);
        for (int i = 0; i < 30; i++) once(a[0]);
        long warm = once(a[0]);
        System.out.println("DEPTH " + a[0] + " cold=" + cold + " warm=" + warm);
    }
}
