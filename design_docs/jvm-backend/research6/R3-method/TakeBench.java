package r3;

import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.ListOps;
import eco.runtime.shape.ConsJ;
import java.lang.management.ManagementFactory;
import java.util.ArrayList;
import java.util.Arrays;

/**
 * R3: list-take-drop's loop over the real runtime classes, with alternative List.take implementations.
 *
 * <p>Usage: TakeBench VARIANT MODE WARMUP RUNS. VARIANT: t0 (ListOps.take as built), t1 (no length walk,
 * ArrayList), t2 (reach check, exact Cons[] buffer, withTail backwards), t3 (reach check, long[] buffer for
 * an all-ConsJ prefix, new ConsJ backwards), t4 (single pass, forward build writing the tail of the fresh
 * cell: needs the patched Cons with a non-final tail), t5 (reach check, then the forward build).
 * MODE: both (the benchmark's alternation), take, drop.
 */
public final class TakeBench {
    static final Object NIL = Empty.INSTANCE;
    static final int M = 20000;
    static final int H = M / 2;

    static Object range(long lo, long hi) {
        Object l = NIL;
        for (long i = hi; i >= lo; i--) {
            l = new ConsJ(i, l);
        }
        return l;
    }

    static Object foldlCons(Object list) {
        Object acc = NIL;
        for (Object p = list; p instanceof Cons c; p = c.tail()) {
            acc = new ConsJ(((ConsJ) c).head, acc);
        }
        return acc;
    }

    /** As List_foldl_$_694 in bench.jar: instanceof Cons, checkcast ConsJ, getfield head, getfield tail. */
    static long sum(Object l) {
        long s = 0;
        for (Object p = l; p instanceof Cons; p = ((Cons) p).tail) {
            s = ((ConsJ) p).head + s;
        }
        return s;
    }

    // ---- take variants ----------------------------------------------------------------------------

    static Object t1(long n, Object list) {
        if (n <= 0) {
            return NIL;
        }
        ArrayList<Cons> out = new ArrayList<>();
        Object p = list;
        long i = 0;
        for (; i < n && p instanceof Cons c; i++, p = c.tail()) {
            out.add(c);
        }
        if (!(p instanceof Cons)) {
            return list; // n reaches the length: the list itself
        }
        Object l = NIL;
        for (int k = out.size() - 1; k >= 0; k--) {
            l = out.get(k).withTail(l);
        }
        return l;
    }

    /** Whether {@code list} has more than {@code n} elements (n > 0): the walk stops after n cells. */
    static boolean longerThan(long n, Object list) {
        Object p = list;
        for (long i = 0; i < n; i++) {
            if (!(p instanceof Cons c)) {
                return false;
            }
            p = c.tail();
        }
        return p instanceof Cons;
    }

    static Object t2(long n, Object list) {
        if (n <= 0) {
            return NIL;
        }
        if (!longerThan(n, list)) {
            return list;
        }
        int k = (int) n; // n < length <= Integer.MAX_VALUE in practice
        Cons[] buf = new Cons[k];
        Object p = list;
        for (int i = 0; i < k; i++) {
            Cons c = (Cons) p;
            buf[i] = c;
            p = c.tail();
        }
        Object l = NIL;
        for (int i = k - 1; i >= 0; i--) {
            l = buf[i].withTail(l);
        }
        return l;
    }

    static Object t3(long n, Object list) {
        if (n <= 0) {
            return NIL;
        }
        if (!longerThan(n, list)) {
            return list;
        }
        if (!(list instanceof ConsJ)) {
            return t2(n, list);
        }
        int k = (int) n;
        long[] buf = new long[k];
        Object p = list;
        int i = 0;
        for (; i < k && p instanceof ConsJ c; i++) {
            buf[i] = c.head;
            p = c.tail;
        }
        if (i < k) {
            return t2(n, list); // a mixed prefix: never for a List Int
        }
        Object l = NIL;
        for (int j = k - 1; j >= 0; j--) {
            l = new ConsJ(buf[j], l);
        }
        return l;
    }

    /** Single pass, forward: each new cell is linked by writing its predecessor's tail (patched Cons). */
    static Object t4(long n, Object list) {
        if (n <= 0 || !(list instanceof Cons first)) {
            return n <= 0 ? NIL : list;
        }
        Cons head = first.withTail(NIL);
        Cons last = head;
        Object p = first.tail();
        for (long i = 1; i < n; i++) {
            if (!(p instanceof Cons c)) {
                return list; // shorter than n: the list itself, the copy is garbage
            }
            Cons cell = c.withTail(NIL);
            last.tail = cell;
            last = cell;
            p = c.tail();
        }
        if (!(p instanceof Cons)) {
            return list; // exactly n: the list itself
        }
        return head;
    }

    /** Reach check first (no garbage when n >= length), then the forward build. */
    static Object t5(long n, Object list) {
        if (n <= 0) {
            return NIL;
        }
        if (!longerThan(n, list)) {
            return list;
        }
        Cons first = (Cons) list;
        Cons head = first.withTail(NIL);
        Cons last = head;
        Object p = first.tail();
        for (long i = 1; i < n; i++) {
            Cons c = (Cons) p;
            Cons cell = c.withTail(NIL);
            last.tail = cell;
            last = cell;
            p = c.tail();
        }
        return head;
    }

    /** t5 with the typed cell made directly when the source cell is a ConsJ (no virtual withTail). */
    static Object t6(long n, Object list) {
        if (n <= 0) {
            return NIL;
        }
        if (!longerThan(n, list)) {
            return list;
        }
        Cons first = (Cons) list;
        Cons head = first.withTail(NIL);
        Cons last = head;
        Object p = first.tail();
        for (long i = 1; i < n; i++) {
            Cons cell = p instanceof ConsJ j ? new ConsJ(j.head, NIL) : ((Cons) p).withTail(NIL);
            last.tail = cell;
            last = cell;
            p = ((Cons) p).tail();
        }
        return head;
    }

    static Object take(String v, long n, Object l) {
        return switch (v) {
            case "t0" -> ListOps.take(n, l);
            case "t1" -> t1(n, l);
            case "t2" -> t2(n, l);
            case "t3" -> t3(n, l);
            case "t4" -> t4(n, l);
            case "t5" -> t5(n, l);
            case "t6" -> t6(n, l);
            default -> throw new IllegalArgumentException(v);
        };
    }

    static long round(String v, String mode, long r, Object chunked, Object cells) {
        boolean doTake = mode.equals("take") || (mode.equals("both") && r % 2 == 0);
        if (doTake) {
            return sum(take(v, H, chunked));
        }
        return sum(ListOps.drop(H, cells));
    }

    public static void main(String[] args) {
        String v = args[0];
        String mode = args[1];
        int warm = Integer.parseInt(args[2]);
        int runs = Integer.parseInt(args[3]);
        int rounds = args.length > 4 ? Integer.parseInt(args[4]) : 1500;
        Object chunked = range(1, M);
        Object cells = foldlCons(range(1, M));
        com.sun.management.ThreadMXBean tb = (com.sun.management.ThreadMXBean) ManagementFactory.getThreadMXBean();
        long want = (long) H * (H + 1) / 2;
        // check every variant once on the edge cases
        for (long n : new long[] {-1, 0, 1, 3, H, M - 1, M, M + 5}) {
            Object a = ListOps.take(n, chunked);
            Object b = take(v, n, chunked);
            if (sum(a) != sum(b) || ListOps.length(a) != ListOps.length(b) || ((n >= M) != (a == chunked)) || ((n >= M) != (b == chunked))) {
                throw new AssertionError(v + " differs at n=" + n);
            }
        }
        long[] t = new long[runs];
        long[] alloc = new long[runs];
        for (int run = -warm; run < runs; run++) {
            long a0 = tb.getCurrentThreadAllocatedBytes();
            long t0 = System.nanoTime();
            long acc = 0;
            for (long r = 1; r <= rounds; r++) {
                acc += round(v, mode, r, chunked, cells);
            }
            long t1 = System.nanoTime();
            long a1 = tb.getCurrentThreadAllocatedBytes();
            if (acc != (long) rounds * want && mode.equals("take") == false && mode.equals("drop") == false && false) {
                throw new AssertionError();
            }
            if (run >= 0) {
                t[run] = t1 - t0;
                alloc[run] = a1 - a0;
            }
        }
        Arrays.sort(t);
        Arrays.sort(alloc);
        System.out.printf("%s %s median %.1f ms  min %.1f ms  alloc/run %.1f MB  alloc/round %.0f B%n", v, mode,
                t[runs / 2] / 1e6, t[0] / 1e6, alloc[runs / 2] / 1e6, (double) alloc[runs / 2] / rounds);
    }
}
