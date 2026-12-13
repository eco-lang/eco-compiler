/** P8: List.sortWith comparator callback inside a kernel merge sort (stable, top-down, as ListOps.sortWith).
 *  cmp : Int -> Int -> Order, Order a boxed custom value (LT/EQ/GT constants). "poly" kernels sort the
 *  boxed elements and apply the comparator generically; "typed" (a sortWith_Int variant) sorts a long[]
 *  and checks the comparator's typed interface once. */
public final class P8 {
    static final Object LT = new Object(), EQ = new Object(), GT = new Object();
    static Object cmp(long a, long b) { return a < b ? LT : a == b ? EQ : GT; }
    public static Object e_cmp(Object[] x) { return cmp((Long) x[0], (Long) x[1]); }
    static final Object F0 = C0.create(C0.entry(P8.class, "e_cmp"), 2, new Object[0]);
    static final class A implements Fns.Fn2_JJ_O { static final A I = new A(); public Object call(long a, long b) { return cmp(a, b); } }
    static final class K8 extends K { static final K8 I = new K8(); public int arity() { return 2; }
        public Object call_JJ_O(long a, long b) { return cmp(a, b); } public Object call2(Object a, Object b) { return cmp((Long) a, (Long) b); }
        public Object satN(Object[] x) { return call2(x[0], x[1]); } }
    static final long[] DATA = new long[1000];
    static { long x = 12345; for (int i = 0; i < DATA.length; i++) { x = x * 6364136223846793005L + 1442695040888963407L; DATA[i] = 1000 + ((x >>> 33) % 100000); } }
    static int calls;
    interface Cmp { boolean le(Object a, Object b); }
    interface CmpJ { boolean le(long a, long b); }
    static void sortO(Object[] a, Object[] tmp, int lo, int hi, Cmp c) {
        if (hi - lo < 2) return; int mid = (lo + hi) >>> 1; sortO(a, tmp, lo, mid, c); sortO(a, tmp, mid, hi, c);
        int i = lo, j = mid, k = lo; while (i < mid && j < hi) tmp[k++] = c.le(a[i], a[j]) ? a[i++] : a[j++];
        while (i < mid) tmp[k++] = a[i++]; while (j < hi) tmp[k++] = a[j++]; System.arraycopy(tmp, lo, a, lo, hi - lo);
    }
    static void sortJ(long[] a, long[] tmp, int lo, int hi, CmpJ c) {
        if (hi - lo < 2) return; int mid = (lo + hi) >>> 1; sortJ(a, tmp, lo, mid, c); sortJ(a, tmp, mid, hi, c);
        int i = lo, j = mid, k = lo; while (i < mid && j < hi) tmp[k++] = c.le(a[i], a[j]) ? a[i++] : a[j++];
        while (i < mid) tmp[k++] = a[i++]; while (j < hi) tmp[k++] = a[j++]; System.arraycopy(tmp, lo, a, lo, hi - lo);
    }
    // The kernel bodies. Each `le` is the kernel's callback site (one per lowering, shared by every caller).
    static long sort0(Object f) { Object[] a = boxed(); sortO(a, new Object[a.length], 0, a.length, (x, y) -> C0.apply2(f, x, y) != GT); return ((Long) a[0]) + (Long) a[999]; }
    static long sort1(Object f) { Object[] a = boxed(); sortO(a, new Object[a.length], 0, a.length, (x, y) -> Rt1.apply2(f, x, y) != GT); return ((Long) a[0]) + (Long) a[999]; }
    static long sort1J(Object f) { long[] a = DATA.clone();
        if (f instanceof Fns.Fn2_JJ_O g) sortJ(a, new long[a.length], 0, a.length, (x, y) -> g.call(x, y) != GT);
        else sortJ(a, new long[a.length], 0, a.length, (x, y) -> Rt1.apply2(f, x, y) != GT);
        return a[0] + a[999]; }
    static long sort4(Object f) { K k = (K) f; Object[] a = boxed(); sortO(a, new Object[a.length], 0, a.length, (x, y) -> k.call2(x, y) != GT); return ((Long) a[0]) + (Long) a[999]; }
    static long sort4J(Object f) { K k = (K) f; long[] a = DATA.clone(); sortJ(a, new long[a.length], 0, a.length, (x, y) -> k.call_JJ_O(x, y) != GT); return a[0] + a[999]; }
    static long sortD() { long[] a = DATA.clone(); sortJ(a, new long[a.length], 0, a.length, (x, y) -> cmp(x, y) != GT); return a[0] + a[999]; }
    static Object[] boxed() { Object[] a = new Object[DATA.length]; for (int i = 0; i < a.length; i++) a[i] = DATA[i]; return a; }
    static long ncalls() { int[] n = {0}; long[] a = DATA.clone(); sortJ(a, new long[a.length], 0, a.length, (x, y) -> { n[0]++; return x <= y; }); return n[0]; }
    public static Case make(String v, int poll) {
        long n = ncalls();
        java.util.function.IntToLongFunction body = switch (v) {
            case "D" -> it -> sortD(); case "L0" -> it -> sort0(F0); case "L1poly" -> it -> sort1(A.I); case "L1typed" -> it -> sort1J(A.I);
            case "L4poly" -> it -> sort4(K8.I); case "L4typed" -> it -> sort4J(K8.I); default -> null; };
        if (body == null) return null;
        return new Case() { public long run(int it) { return body.applyAsLong(it); } public long callsPerRun() { return n; } };
    }
}
