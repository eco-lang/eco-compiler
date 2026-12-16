package runtime;

import static runtime.support.V.*;

import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.FoldrBuilder;
import eco.runtime.ListBuilder;
import eco.runtime.ListOps;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Structural;
import eco.runtime.shape.ConsC;
import eco.runtime.shape.ConsD;
import eco.runtime.shape.ConsJ;
import eco.runtime.shape.ConsO;
import java.util.ArrayList;
import java.util.List;
import java.util.Random;
import runtime.support.T;

/**
 * The forward list builders (plans/jvm-phase6-03-forward-lists.md): ListOps.take/takeCopy/concat/
 * concatCopy/filter/map/indexedMap/mapN, Rt.listAppend, the List kernel's take/append/concat,
 * ListBuilder and FoldrBuilder, against a naive reference over random lists of every cell family (Int,
 * Float, Char, boxed) at lengths 0-3 and around growth points. Checks the elements, the cell classes
 * (a copy keeps its cell's class; a built cell has its kind's class), the end of every list (Empty,
 * never null), sharing (append's right list, the last inner list of concat, take of a shorter list, drop),
 * that no input cell changes, and callback order (first element first, SPAN_014/SPAN_015).
 */
public final class ListBuilderTest {
    private ListBuilderTest() {}

    private static final int[] LENGTHS = {0, 1, 2, 3, 7, 8, 9, 15, 16, 17, 31, 32, 33, 1023, 1024, 1025, 3000};
    private static final char[] FAMILIES = {'J', 'D', 'C', 'O'};

    private static T t;
    private static Random rnd;

    /** A random element of family {@code fam}, boxed. */
    private static Object elem(char fam) {
        return switch (fam) {
            case 'J' -> i(rnd.nextInt(2001) - 1000);
            case 'D' -> f(rnd.nextInt(2001) / 8.0 - 100);
            case 'C' -> c(rnd.nextBoolean() ? 'a' + rnd.nextInt(26) : 0x1F600 + rnd.nextInt(16));
            default -> s("s" + rnd.nextInt(1000));
        };
    }

    private static List<Object> randomElems(char fam, int n) {
        List<Object> xs = new ArrayList<>(n);
        for (int k = 0; k < n; k++) {
            xs.add(elem(fam));
        }
        return xs;
    }

    /** The list of {@code xs} (cells chosen by Shapes.cons from each value's class). */
    private static Object of(List<Object> xs) {
        Object l = Empty.INSTANCE;
        for (int k = xs.size() - 1; k >= 0; k--) {
            l = Shapes.cons(xs.get(k), l);
        }
        return l;
    }

    /** The cells of a list, in order; fails the check (and returns what it saw) on a null tail. */
    private static List<Cons> cells(String what, Object l) {
        List<Cons> cs = new ArrayList<>();
        Object p = l;
        while (p instanceof Cons c) {
            cs.add(c);
            p = c.tail();
        }
        t.ok(what + ": ends in Empty", p == Empty.INSTANCE);
        return cs;
    }

    private static List<Object> heads(String what, Object l) {
        List<Object> hs = new ArrayList<>();
        for (Cons c : cells(what, l)) {
            hs.add(c.head());
        }
        return hs;
    }

    /** Checks that {@code got}'s elements equal {@code want} (structural equality, element by element). */
    private static void same(String what, List<Object> want, Object got) {
        List<Object> hs = heads(what, got);
        boolean ok = hs.size() == want.size();
        for (int k = 0; ok && k < hs.size(); k++) {
            ok = Structural.equal(want.get(k), hs.get(k));
        }
        if (!ok) {
            t.eq(what, Rt.str(Rt.debugToStringUntyped(of(want))), Rt.str(Rt.debugToStringUntyped(got)));
        } else {
            t.ok(what, true);
        }
    }

    private static Class<?> cellClass(char fam) {
        return switch (fam) {
            case 'J' -> ConsJ.class;
            case 'D' -> ConsD.class;
            case 'C' -> ConsC.class;
            default -> ConsO.class;
        };
    }

    /**
     * Every node of {@code l} up to (not including) {@code stop} is an instance of the cell class
     * {@code cls}: a cell of it, or (JVM phase 6 plan 04 S4: the bulk producers make chunk views from 4
     * elements) a chunk view of that kind, which extends it.
     */
    private static void classes(String what, Object l, Object stop, Class<?> cls) {
        boolean ok = true;
        for (Object p = l; p != stop && p instanceof Cons c; p = c.tail()) {
            ok &= cls.isInstance(c);
        }
        t.ok(what + ": cells are " + cls.getSimpleName(), ok);
    }

    /** A snapshot of a list's cells and their tails, to check that an operation changed none of them. */
    private record Snap(List<Cons> cells, List<Object> tails) {
        static Snap of(Object l) {
            List<Cons> cs = new ArrayList<>();
            List<Object> ts = new ArrayList<>();
            for (Object p = l; p instanceof Cons c; p = c.tail()) {
                cs.add(c);
                ts.add(c.tail());
            }
            return new Snap(cs, ts);
        }

        boolean unchanged() {
            for (int k = 0; k < cells.size(); k++) {
                if (cells.get(k).tail() != tails.get(k)) {
                    return false;
                }
            }
            return true;
        }
    }

    /** True when no cell of {@code got} is a cell of {@code input}. */
    private static boolean disjoint(Object got, Object input) {
        java.util.Set<Object> in = java.util.Collections.newSetFromMap(new java.util.IdentityHashMap<>());
        for (Object p = input; p instanceof Cons c; p = c.tail()) {
            in.add(c);
        }
        for (Object p = got; p instanceof Cons c; p = c.tail()) {
            if (in.contains(c)) {
                return false;
            }
        }
        return true;
    }

    public static void main(String[] args) {
        t = T.start("ListBuilderTest");
        rnd = new Random(20261214);
        for (char fam : FAMILIES) {
            for (int len : LENGTHS) {
                String w = fam + "/" + len;
                List<Object> xs = randomElems(fam, len);
                Object l = of(xs);
                Snap snap = Snap.of(l);
                takeDrop(w, fam, xs, l);
                append(w, fam, xs, l);
                concat(w, fam, len);
                builders(w, fam, xs);
                callbacks(w, fam, xs, l);
                t.ok(w + ": the input list is unchanged", snap.unchanged());
            }
        }
        t.done();
    }

    private static void takeDrop(String w, char fam, List<Object> xs, Object l) {
        int len = xs.size();
        long[] ns = {-1, 0, 1, 2, len / 2, len - 1, len, len + 1, len + 1000, Long.MAX_VALUE};
        for (long n : ns) {
            String v = w + " take " + n;
            int k = (int) Math.max(0, Math.min(n, len));
            Object r = ListOps.take(n, l);
            same(v, xs.subList(0, k), r);
            if (n <= 0) {
                t.ok(v + ": Empty", r == Empty.INSTANCE);
            } else if (n >= len) {
                t.ok(v + ": the list itself", r == l);
            } else {
                t.ok(v + ": a copy", disjoint(r, l));
                classes(v, r, null, cellClass(fam));
            }
            Object rc = ListOps.takeCopy(n, l);
            same(v + " (takeCopy)", xs.subList(0, k), rc);
            t.ok(v + " (takeCopy): never the list's cells", disjoint(rc, l));
            classes(v + " (takeCopy)", rc, null, cellClass(fam));
            Object rk = eco.kernel.elm.List.take(n, l);
            same(v + " (kernel)", xs.subList(0, k), rk);
            t.ok(v + " (kernel): never the list's cells", disjoint(rk, l));
            Object d = ListOps.drop(n, l);
            same(w + " drop " + n, xs.subList(k, len), d);
            Object p = l;
            for (int j = 0; j < k; j++) {
                p = ((Cons) p).tail();
            }
            t.ok(w + " drop " + n + ": the shared suffix", d == p);
        }
    }

    private static void append(String w, char fam, List<Object> xs, Object l) {
        for (int rlen : new int[] {0, 1, 5}) {
            List<Object> ys = randomElems(fam, rlen);
            Object r = of(ys);
            List<Object> want = new ArrayList<>(xs);
            want.addAll(ys);
            for (int how = 0; how < 2; how++) {
                String v = w + " ++ " + rlen + (how == 0 ? " (Rt.listAppend)" : " (kernel)");
                Object a = how == 0 ? Rt.listAppend(l, r) : eco.kernel.elm.List.append(l, r);
                same(v, want, a);
                if (xs.isEmpty()) {
                    t.ok(v + ": [] ++ b is b", a == r);
                } else if (ys.isEmpty()) {
                    t.ok(v + ": a ++ [] is a", a == l);
                } else {
                    Object p = a;
                    for (int j = 0; j < xs.size(); j++) {
                        p = ((Cons) p).tail();
                    }
                    t.ok(v + ": the right list is shared", p == r);
                    t.ok(v + ": the left list is copied", disjoint(ListOps.take(xs.size(), a), l));
                    classes(v, a, r, cellClass(fam));
                }
            }
        }
    }

    private static void concat(String w, char fam, int len) {
        int parts = 1 + rnd.nextInt(5);
        List<Object> inner = new ArrayList<>();
        List<Object> want = new ArrayList<>();
        int lastNonEmpty = -1;
        for (int k = 0; k < parts; k++) {
            int n = rnd.nextInt(4) == 0 ? 0 : (k == 0 ? len : rnd.nextInt(20));
            List<Object> ys = randomElems(fam, n);
            want.addAll(ys);
            inner.add(of(ys));
            if (n > 0) {
                lastNonEmpty = k;
            }
        }
        Object lists = of(inner);
        Snap[] snaps = new Snap[parts];
        for (int k = 0; k < parts; k++) {
            snaps[k] = Snap.of(inner.get(k));
        }
        String v = w + " concat of " + parts;
        Object r = ListOps.concat(lists);
        same(v, want, r);
        if (lastNonEmpty < 0) {
            t.ok(v + ": Empty", r == Empty.INSTANCE);
        } else {
            Object shared = inner.get(lastNonEmpty);
            Object p = r;
            while (p instanceof Cons c && p != shared) {
                p = c.tail();
            }
            t.ok(v + ": the last non-empty list is shared", p == shared);
            classes(v, r, shared, cellClass(fam));
        }
        Object rk = eco.kernel.elm.List.concat(lists);
        same(v + " (kernel)", want, rk);
        boolean fresh = true;
        for (Object in : inner) {
            fresh &= disjoint(rk, in);
        }
        t.ok(v + " (kernel): every cell a copy", fresh);
        classes(v + " (kernel)", rk, null, cellClass(fam));
        boolean unchanged = true;
        for (Snap s : snaps) {
            unchanged &= s.unchanged();
        }
        t.ok(v + ": the inner lists are unchanged", unchanged);
    }

    private static void builders(String w, char fam, List<Object> xs) {
        ListBuilder b = new ListBuilder();
        // foldr allocates a FoldrBuilder and calls it through ListBuilder's methods (EcoToJvmList.cpp).
        ListBuilder fb = new FoldrBuilder();
        for (Object x : xs) {
            switch (fam) {
                case 'J' -> {
                    b.addJ(Rt.unboxInt(x));
                    fb.addJ(Rt.unboxInt(x));
                }
                case 'D' -> {
                    b.addD(Rt.unboxFloat(x));
                    fb.addD(Rt.unboxFloat(x));
                }
                case 'C' -> {
                    b.addC(Rt.unboxChar(x));
                    fb.addC(Rt.unboxChar(x));
                }
                default -> {
                    b.addO(x);
                    fb.addO(x);
                }
            }
        }
        // The compatibility reads (programs lowered before FoldrBuilder) see the same elements.
        t.eq(w + " ListBuilder.size", xs.size(), b.size());
        boolean got = true;
        for (int k = 0; k < xs.size(); k++) {
            Object e = switch (fam) {
                case 'J' -> i(b.getJ(k));
                case 'D' -> f(b.getD(k));
                case 'C' -> c(b.getC(k));
                default -> b.getO(k);
            };
            got &= Structural.equal(xs.get(k), e);
        }
        t.ok(w + " ListBuilder.get*", got);
        Object l = switch (fam) {
            case 'J' -> b.buildJ();
            case 'D' -> b.buildD();
            case 'C' -> b.buildC();
            default -> b.buildO();
        };
        same(w + " ListBuilder", xs, l);
        classes(w + " ListBuilder", l, null, cellClass(fam));
        t.ok(w + " ListBuilder: empty after build", b.buildO() == Empty.INSTANCE && b.size() == 0);
        same(w + " ListBuilder: the built list is kept after the builder is reused", xs, l);
        t.eq(w + " FoldrBuilder.size", xs.size(), fb.size());
        boolean ok = true;
        for (int k = xs.size() - 1; k >= 0; k--) {
            Object e = switch (fam) {
                case 'J' -> i(fb.getJ(k));
                case 'D' -> f(fb.getD(k));
                case 'C' -> c(fb.getC(k));
                default -> fb.getO(k);
            };
            ok &= Structural.equal(xs.get(k), e);
        }
        t.ok(w + " FoldrBuilder.get* last to first", ok);
        Object fl = switch (fam) {
            case 'J' -> fb.buildJ();
            case 'D' -> fb.buildD();
            case 'C' -> fb.buildC();
            default -> fb.buildO();
        };
        same(w + " FoldrBuilder.build", xs, fl);
        classes(w + " FoldrBuilder.build", fl, null, cellClass(fam));
    }

    /** A boxed-result closure of one argument that records its arguments. */
    private static Closure rec1(List<Object> seen, Closure.Fn1 f) {
        return Closure.ofFn1(x -> {
            seen.add(x);
            return f.apply(x);
        });
    }

    /** An Int-result closure (resultKind J): its typed entry is used by ListOps.map. */
    private static Closure intResult(List<Object> seen) {
        return new Closure.Of1(Closure.KIND_INT) {
            @Override
            public Object call1(Object a) {
                seen.add(a);
                return i(seen.size() * 7L);
            }
        };
    }

    private static void callbacks(String w, char fam, List<Object> xs, Object l) {
        List<Object> seen = new ArrayList<>();
        // map: boxed results (the first result's class decides the cells), typed results, first to last.
        Closure pair = rec1(seen, x -> t2(x, x));
        Object m = ListOps.map(pair, l);
        List<Object> want = new ArrayList<>();
        for (Object x : xs) {
            want.add(t2(x, x));
        }
        same(w + " map", want, m);
        same(w + " map calls first to last", xs, of(seen));
        seen.clear();
        Object mi = ListOps.map(intResult(seen), l);
        want.clear();
        for (int k = 1; k <= xs.size(); k++) {
            want.add(i(k * 7L));
        }
        same(w + " map (Int result)", want, mi);
        classes(w + " map (Int result)", mi, null, ConsJ.class);
        same(w + " map (Int result) calls first to last", xs, of(seen));
        seen.clear();
        Object mx = ListOps.map(rec1(seen, x -> x), l);
        same(w + " map identity", xs, mx);
        classes(w + " map identity", mx, null, cellClass(fam));
        t.ok(w + " map identity: new cells", disjoint(mx, l));
        seen.clear();
        // indexedMap.
        List<Object> idx = new ArrayList<>();
        Object im = ListOps.indexedMap(Closure.ofFn2((k, x) -> {
            idx.add(k);
            return t2(k, x);
        }), l);
        want.clear();
        for (int k = 0; k < xs.size(); k++) {
            want.add(t2(i(k), xs.get(k)));
        }
        same(w + " indexedMap", want, im);
        List<Object> ks = new ArrayList<>();
        for (int k = 0; k < xs.size(); k++) {
            ks.add(i(k));
        }
        same(w + " indexedMap calls first to last", ks, of(idx));
        // filter: keeps every other element by call count.
        int[] calls = {0};
        Object fl = ListOps.filter(Closure.ofFn1(x -> {
            seen.add(x);
            return b(calls[0]++ % 3 != 1);
        }), l);
        want.clear();
        for (int k = 0; k < xs.size(); k++) {
            if (k % 3 != 1) {
                want.add(xs.get(k));
            }
        }
        same(w + " filter", want, fl);
        classes(w + " filter", fl, null, cellClass(fam));
        same(w + " filter calls first to last", xs, of(seen));
        seen.clear();
        // mapN over two and three lists, to the shortest.
        List<Object> ys = randomElems('J', xs.size() / 2 + rnd.nextInt(3));
        Object ly = of(ys);
        int n2 = Math.min(xs.size(), ys.size());
        Object m2 = ListOps.mapN(Closure.ofFn2((a, b) -> {
            seen.add(a);
            return t2(a, b);
        }), new Object[] {l, ly});
        want.clear();
        for (int k = 0; k < n2; k++) {
            want.add(t2(xs.get(k), ys.get(k)));
        }
        same(w + " map2", want, m2);
        same(w + " map2 calls first to last", xs.subList(0, n2), of(seen));
        seen.clear();
        Object m3 = ListOps.mapN(Closure.ofFn3((a, b, cc) -> {
            seen.add(a);
            return t3(a, b, cc);
        }), new Object[] {l, ly, l});
        want.clear();
        for (int k = 0; k < n2; k++) {
            want.add(t3(xs.get(k), ys.get(k), xs.get(k)));
        }
        same(w + " map3", want, m3);
        same(w + " map3 calls first to last", xs.subList(0, n2), of(seen));
        seen.clear();
        // foldr: last to first.
        Object fr = ListOps.foldr(Closure.ofFn2((x, acc) -> {
            seen.add(x);
            return Shapes.cons(x, acc);
        }), Empty.INSTANCE, l);
        same(w + " foldr (::) rebuilds the list", xs, fr);
        List<Object> rev = new ArrayList<>(xs);
        java.util.Collections.reverse(rev);
        same(w + " foldr calls last to first", rev, of(seen));
    }
}
