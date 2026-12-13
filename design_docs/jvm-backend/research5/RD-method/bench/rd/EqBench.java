package rd;

import eco.runtime.Custom;
import eco.runtime.Shape;
import eco.runtime.Shapes;
import eco.runtime.Structural;

/**
 * RD item 7b: eco.runtime.Structural.equal (eco.value.eq) against a split fast path (identity, String,
 * Long, then a bounded-depth recursive walk of same-tag Customs/Records that reads typed slots raw and
 * hands anything else to Structural.equal), on two equal short Strings, two equal small Customs, two
 * equal small Records and two Customs of different tags. Every answer is checked against
 * Structural.equal first.
 */
public final class EqBench {
    // ---- The proposed fast path (prototype) ----
    static boolean equalFast(Object a, Object b) {
        if (a == b) {
            return true;
        }
        if (a instanceof String sa && b instanceof String sb) {
            return sa.equals(sb);
        }
        if (a instanceof Long la && b instanceof Long lb) {
            return la.longValue() == lb.longValue();
        }
        if (a instanceof Custom ca && b instanceof Custom cb) {
            return customs(ca, cb, 0);
        }
        if (a instanceof eco.runtime.Record ra && b instanceof eco.runtime.Record rb) {
            return ra.arity() == rb.arity() && slots(ra, rb, ra.arity(), 0);
        }
        return Structural.equal(a, b);
    }

    private static final int MAX_FAST_DEPTH = 4;

    // Same-tag ordinary constructors (Dict nodes, 0xFFFF, and the registered JSON range 0xFFF0.. go slow).
    static boolean customs(Custom x, Custom y, int depth) {
        int t = x.tag();
        if (t >= 0xFFF0 || y.tag() >= 0xFFF0 || depth >= MAX_FAST_DEPTH) {
            return Structural.equal(x, y);
        }
        return t == y.tag() && x.arity() == y.arity() && slots(x, y, x.arity(), depth);
    }

    static boolean slots(Shape x, Shape y, int n, int depth) {
        for (int i = 0; i < n; i++) {
            int k = x.kind(i);
            if (k != y.kind(i)) {
                return Structural.equal(x, y); // mixed kinds: the general walk decides
            }
            boolean eq = switch (k) {
                case Shapes.KIND_BOXED -> nested(x.get(i), y.get(i), depth + 1);
                case Shapes.KIND_INT -> x.getLong(i) == y.getLong(i);
                case Shapes.KIND_FLOAT -> x.getDouble(i) == y.getDouble(i);
                default -> x.getChar(i) == y.getChar(i);
            };
            if (!eq) {
                return false;
            }
        }
        return true;
    }

    static boolean nested(Object a, Object b, int depth) {
        if (a == b) {
            return !(a instanceof Double d) || d.doubleValue() == d.doubleValue(); // a slot's Double: IEEE ==
        }
        if (a instanceof String sa && b instanceof String sb) {
            return sa.equals(sb);
        }
        if (a instanceof Custom ca && b instanceof Custom cb) {
            return customs(ca, cb, depth);
        }
        return Structural.equal(a, b);
    }

    static boolean sinkB;

    interface Eq { boolean eq(Object a, Object b); }

    public static void main(String[] args) {
        Object[][] cases = {
            {"strings", new String("hello_world"), new String("hello_world")},
            {"custom Ident s", Shapes.custom(0, new String("foo")), Shapes.custom(0, new String("foo"))},
            {"custom 2-level", Shapes.custom(1, new String("abc"), Long.valueOf(7), Shapes.custom(0, new String("x"))),
                               Shapes.custom(1, new String("abc"), Long.valueOf(7), Shapes.custom(0, new String("x")))},
            {"record {row,col}", Shapes.recordJJ(1, 2), Shapes.recordJJ(1, 2)},
            {"custom tag differs", Shapes.custom(0, new String("foo")), Shapes.custom(1, new String("foo"))},
        };
        for (Object[] c : cases) {
            if (Structural.equal(c[1], c[2]) != equalFast(c[1], c[2])) {
                throw new AssertionError("fast path disagrees on " + c[0]);
            }
        }
        Eq slow = Structural::equal;
        Eq fast = EqBench::equalFast;
        Eq str = (a, b) -> eco.runtime.Rt.stringEq(a, b) != 0;
        int n = 20_000_000;
        System.out.println("EqBench: ns per comparison, median of 11 (min); 'typed' = Rt.stringEq (eco.string.eq)");
        for (Object[] c : cases) {
            if (args.length > 0 && !c[0].equals(args[0])) {
                continue;
            }
            Object a = c[1], b = c[2];
            Eq[] eqs = c[0].equals("strings") ? new Eq[] {slow, fast, str} : new Eq[] {slow, fast};
            String[] names = {"Structural.equal", "fast path", "typed"};
            for (int e = 0; e < eqs.length; e++) {
                double[] t = new double[11];
                for (int r = 0; r < t.length; r++) {
                    long t0 = System.nanoTime();
                    boolean acc = false;
                    Eq q = eqs[e];
                    for (int i = 0; i < n; i++) {
                        acc ^= q.eq(a, b);
                    }
                    sinkB ^= acc;
                    t[r] = (System.nanoTime() - t0) / (double) n;
                }
                java.util.Arrays.sort(t);
                System.out.printf("  %-20s %-17s %7.2f  (%6.2f)%n", c[0], names[e], t[5], t[0]);
            }
        }
        System.out.println("sink " + sinkB);
    }
}
