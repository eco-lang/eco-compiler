/** Typed list cells as Eco's Cons<x> families (ConsJ holds a raw long head; null is []). */
public final class Lst {
    private Lst() {}
    public static final class J { public final long head; public final J tail; public J(long h, J t) { head = h; tail = t; } }
    public static final class O { public final Object head; public final O tail; public O(Object h, O t) { head = h; tail = t; } }
    public static J range(long from, int n) { J l = null; for (int i = n - 1; i >= 0; i--) l = new J(from + i, l); return l; }
    public static long hash(J l) { long h = 0; int n = 0; for (J c = l; c != null; c = c.tail) { h = h * 31 + c.head; n++; } return h + n; }
}
