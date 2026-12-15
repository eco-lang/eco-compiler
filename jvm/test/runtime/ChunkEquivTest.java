package runtime;

import static runtime.support.V.*;

import eco.kernel.eco.ValueHash;
import eco.kernel.elm.Bytes;
import eco.kernel.elm.JsArray;
import eco.kernel.platform.PortJson;
import eco.runtime.ChunkBuilder;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.ListChunk;
import eco.runtime.ListCursor;
import eco.runtime.ListOps;
import eco.runtime.Printer;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Structural;
import eco.runtime.Tuple2;
import eco.runtime.TypeTable;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Random;
import runtime.support.T;

/**
 * Chunked lists are invisible (JVM phase 6 K7, plans/jvm-phase6-04-chunked-lists.md S1/S2; the JVM twin
 * of HEAP_039), the randomized equivalence harness of research6 R4 (R4-method/harness/Equiv.java) as a
 * self-test, extended to every kind. Each case is a random sequence of Ints, Floats, Chars or boxed values
 * (Strings, pairs, lists), built twice: as plain cells, and as a random spine mixing cells and chunk views
 * made through {@link Shapes} (runs inside larger backings, views from {@link ListChunk#viewAt}, suffix
 * views reached with {@link Cons#tail()}, one-element runs), built here directly; and (plan 04 S4) as the
 * outputs of the runtime's producers ({@link ChunkBuilder}: reverse, take, append, concat, the kernel's,
 * {@code ChunkBuilder.ofArray}), which go through the same observers and walkers.
 *
 * <p>On the two lists (and a second chunked copy) every observer must agree and every list operation must
 * give the reference sequence: the walk through {@code tail()} and through {@link ListCursor}; structural
 * equality both ways, {@code cmp} (also against a list one element greater), the untyped and typed
 * printers, the value hash, ports' JSON; {@code ListOps} length, take, takeCopy, drop, reverse, append
 * (sharing its right list), concat, foldl (boxed and Int), foldr, map (boxed and Int results),
 * indexedMap, filter, any, all, map2/map3 and sortWith; the List kernel's take, drop, reverse, sortWith and
 * sortBy; {@code String.fromList}, {@code String.join} and {@code EStrs.join}; {@code JsArray.initializeFromList}; a Bytes
 * sequence encoder. Callbacks are checked to run in list order. The producers' results have their S4 shape
 * (typed chunk views from ChunkBuilder.MIN elements, cells below; the map family cells; append and concat
 * share their last list); lists of mixed kinds keep one kind per run; lists longer than ChunkBuilder.RUN_MAX
 * chain runs. Usage: no arguments, or SEED CASES.
 */
public final class ChunkEquivTest {
    private ChunkEquivTest() {}

    private static final Object NIL = Empty.INSTANCE;
    private static final char[] FAMILIES = {'J', 'D', 'C', 'O'};
    // Types for Printer.toStringTyped and PortJson.toJson: 0 Int, 1 Float, 2 Char, 3 String, 4-7 their lists.
    private static final String TYPES = "ecotypetable 1\ntypes 8\n0 0 0\n1 0 1\n2 0 2\n3 0 4\n4 1 0\n5 1 1\n6 1 2\n7 1 3\n";

    private static T t;
    private static Random rnd;
    private static String where;

    public static void main(String[] args) {
        long seed = args.length > 0 ? Long.parseLong(args[0]) : 20261214L;
        int cases = args.length > 1 ? Integer.parseInt(args[1]) : 2000;
        t = T.start("ChunkEquivTest");
        rnd = new Random(seed);
        TypeTable.install(TypeTable.parse(TYPES));
        factories();
        for (int n = 0; n < cases; n++) {
            char fam = FAMILIES[n % FAMILIES.length];
            boolean strings = fam == 'O' && rnd.nextInt(3) == 0;
            int len = rnd.nextInt(10) == 0 ? rnd.nextInt(3000) : rnd.nextInt(60);
            List<Object> xs = new ArrayList<>();
            for (int i = 0; i < len; i++) {
                xs.add(strings ? s("s" + rnd.nextInt(30)) : elem(fam));
            }
            where = "seed " + seed + " case " + n + " " + fam + (strings ? "(String)" : "") + " len " + len;
            check(fam, strings, xs);
        }
        mixedKinds(cases / 4);
        longLists();
        t.done();
    }

    // --- Elements and lists ---------------------------------------------------------------------------

    private static Object elem(char fam) {
        return switch (fam) {
            case 'J' -> i(rnd.nextInt(50) - 10);
            case 'D' -> f(switch (rnd.nextInt(8)) {
                case 0 -> -0.0;
                case 1 -> 1e300;
                default -> (rnd.nextInt(400) - 100) / 8.0;
            });
            case 'C' -> c(switch (rnd.nextInt(6)) {
                case 0 -> 0x1F600 + rnd.nextInt(5);
                case 1 -> 0xE9;
                default -> 'a' + rnd.nextInt(26);
            });
            default -> switch (rnd.nextInt(3)) {
                case 0 -> s("x" + rnd.nextInt(20));
                case 1 -> t2(i(rnd.nextInt(5)), s("y"));
                default -> list(i(rnd.nextInt(4)), i(1));
            };
        };
    }

    /** A filler element of the family, for backing slots outside a run. */
    private static Object junk(char fam) {
        return switch (fam) {
            case 'J' -> i(-777);
            case 'D' -> f(-7.75);
            case 'C' -> c('#');
            default -> s("junk");
        };
    }

    private static Object cells(List<Object> xs, int from, int to, Object tail) {
        Object l = tail;
        for (int k = to - 1; k >= from; k--) {
            l = Shapes.cons(xs.get(k), l);
        }
        return l;
    }

    /** A chunk view of {@code xs[from, to)} placed at {@code pre} in a backing with {@code pre}/{@code post} junk slots. */
    private static Cons chunk(char fam, List<Object> xs, int from, int to, int pre, int post, Object next) {
        int r = to - from;
        int n = pre + r + post;
        switch (fam) {
            case 'J' -> {
                long[] a = new long[n];
                java.util.Arrays.fill(a, -777);
                for (int k = 0; k < r; k++) {
                    a[pre + k] = (Long) xs.get(from + k);
                }
                return Shapes.chunkJ(a, pre, pre + r, next);
            }
            case 'D' -> {
                double[] a = new double[n];
                java.util.Arrays.fill(a, -7.75);
                for (int k = 0; k < r; k++) {
                    a[pre + k] = (Double) xs.get(from + k);
                }
                return Shapes.chunkD(a, pre, pre + r, next);
            }
            case 'C' -> {
                int[] a = new int[n];
                java.util.Arrays.fill(a, '#');
                for (int k = 0; k < r; k++) {
                    a[pre + k] = ((ElmChar) xs.get(from + k)).code;
                }
                return Shapes.chunkC(a, pre, pre + r, next);
            }
            default -> {
                Object[] a = new Object[n];
                java.util.Arrays.fill(a, junk('O'));
                for (int k = 0; k < r; k++) {
                    a[pre + k] = xs.get(from + k);
                }
                return Shapes.chunkO(a, pre, pre + r, next);
            }
        }
    }

    /** A random spine for {@code xs[from, to)} then {@code tail}: cells, runs, viewAt views and tail() suffix views. */
    private static Object mixed(char fam, List<Object> xs, int from, int to, Object tail) {
        Object l = tail;
        int i = to;
        while (i > from) {
            int r = 1 + rnd.nextInt(Math.min(i - from, rnd.nextInt(4) == 0 ? 400 : 40));
            int lo = i - r;
            switch (rnd.nextInt(5)) {
                case 0 -> l = chunk(fam, xs, lo, i, rnd.nextInt(5), rnd.nextInt(5), l);
                case 1 -> l = cells(xs, lo, i, l);
                case 2 -> {
                    // A run with k junk elements in front of it inside the run; viewAt(k) skips them.
                    int k = rnd.nextInt(4);
                    List<Object> ys = new ArrayList<>();
                    for (int j = 0; j < k; j++) {
                        ys.add(junk(fam));
                    }
                    ys.addAll(xs.subList(lo, i));
                    Cons ch = chunk(fam, ys, 0, ys.size(), rnd.nextInt(3), rnd.nextInt(3), l);
                    l = k == 0 ? ch : ((ListChunk) ch).viewAt(k);
                }
                case 3 -> {
                    // A run walked s steps with tail() (a suffix view), the skipped part prepended as cells.
                    Cons ch = chunk(fam, xs, lo, i, 0, rnd.nextInt(3), l);
                    int steps = rnd.nextInt(r);
                    Object w = ch;
                    for (int k = 0; k < steps; k++) {
                        w = ((Cons) w).tail();
                    }
                    l = cells(xs, lo, lo + steps, w);
                }
                default -> {
                    // One-element runs.
                    for (int k = i - 1; k >= lo; k--) {
                        l = chunk(fam, xs, k, k + 1, rnd.nextInt(2), rnd.nextInt(2), l);
                    }
                }
            }
            i = lo;
        }
        return l;
    }

    // --- References -----------------------------------------------------------------------------------

    private static boolean same(Object x, Object y) {
        if (x instanceof Double a && y instanceof Double b) {
            return Double.compare(a, b) == 0;
        }
        if (x instanceof ElmChar a && y instanceof ElmChar b) {
            return a.code == b.code;
        }
        if (x instanceof Long || x instanceof ElmChar || y instanceof Long || y instanceof ElmChar) {
            return x.equals(y);
        }
        return Structural.equal(x, y);
    }

    private static boolean same(List<Object> want, List<Object> got) {
        if (want.size() != got.size()) {
            return false;
        }
        for (int k = 0; k < want.size(); k++) {
            if (!same(want.get(k), got.get(k))) {
                return false;
            }
        }
        return true;
    }

    /** The elements through {@code tail()} (one view per element in a run: the slow, always-correct path). */
    private static List<Object> seq(Object l) {
        List<Object> r = new ArrayList<>();
        Object p = l;
        for (; p instanceof Cons c; p = c.tail()) {
            r.add(c.head());
        }
        if (p != NIL) {
            r.add("<bad end " + p + ">");
        }
        return r;
    }

    /** The elements through a ListCursor, each read typed by its kind and boxed here. */
    private static List<Object> cursorSeq(Object l) {
        List<Object> r = new ArrayList<>();
        for (ListCursor c = new ListCursor(l); c.more(); c.advance()) {
            Object typed = switch (c.headKind()) {
                case Shapes.KIND_INT -> i(c.headLong());
                case Shapes.KIND_FLOAT -> f(c.headDouble());
                case Shapes.KIND_CHAR -> c(c.headChar());
                default -> c.head();
            };
            r.add(same(typed, c.head()) ? typed : "<typed/boxed differ>");
        }
        return r;
    }

    /** Set by {@link #check} before a take whose result may be its input. */
    private static boolean sharesInput;

    private static void seqIs(String what, List<Object> want, Object got) {
        List<Object> g = seq(got);
        if (!same(want, g)) {
            t.ok(where + ": " + what + " want " + want.size() + " elements, got " + g.size(), false);
            return;
        }
        t.ok(what, true);
        // (take and kernel drop may return the input itself, drop a suffix of it: no shape is promised.)
        if (what.startsWith("drop") || what.startsWith("kernel drop") || what.startsWith("same")
                || (what.equals("take") && sharesInput)) {
            return;
        }
        if (PRODUCERS.contains(what)) {
            // The bulk producers (plan 04 S4) make chunk views of the elements' kind from ChunkBuilder.MIN
            // elements, cells below.
            producedAs(where + ": " + what, caseFam, want.size(), got);
        } else {
            // The map family (and the test's own (::) folds) returns cells (JVM_LIST_003).
            t.ok(where + ": " + what + " is cells", cellsOnly(got));
        }
    }

    /** The results of {@code seqIs} that come from a bulk producer (S4). */
    private static final java.util.Set<String> PRODUCERS =
            java.util.Set.of("take", "takeCopy", "kernel take", "reverse", "kernel reverse", "concatCopy");

    /** The family of the case being checked ({@link #check}), for {@link #producedAs}. */
    private static char caseFam;

    private static boolean cellsOnly(Object l) {
        boolean cells = true;
        for (Object p = l; p instanceof Cons c; p = c.tail()) {
            cells &= !(c instanceof ListChunk);
        }
        return cells;
    }

    /**
     * A producer's result of {@code n} elements of family {@code f} (plan 04 S4): cells under
     * ChunkBuilder.MIN; from it a chunk view first, every node (cell or view) of the family's kind (an Int
     * family in {@code long[]} views, ...), every run within ChunkBuilder.RUN_MAX, and no element outside its
     * run's backing.
     */
    private static void producedAs(String what, char f, int n, Object got) {
        if (!ChunkBuilder.worth(n)) {
            t.ok(what + " is cells (under MIN)", cellsOnly(got));
            return;
        }
        int want = switch (f) {
            case 'J' -> Shapes.KIND_INT;
            case 'D' -> Shapes.KIND_FLOAT;
            case 'C' -> Shapes.KIND_CHAR;
            default -> Shapes.KIND_BOXED;
        };
        boolean ok = got instanceof ListChunk;
        long count = 0;
        for (Object p = got; ok && p instanceof Cons c; ) {
            ok = c.headKind() == want;
            ListChunk ch = c.chunk();
            if (ch == null) {
                count++;
                p = c.tail();
            } else {
                ok &= ch.run() <= ChunkBuilder.RUN_MAX && ch.headKind() == want && ch.end() - ch.offset() == ch.run();
                count += ch.run();
                p = ch.next();
            }
        }
        t.ok(what + " is typed chunk views", ok && count == n);
    }

    private static List<Object> cat(List<Object> a, List<Object> b) {
        List<Object> r = new ArrayList<>(a);
        r.addAll(b);
        return r;
    }

    private static Object ordering(int c) {
        return c < 0 ? Rt.LT : c == 0 ? Rt.EQ : Rt.GT;
    }

    // --- The checks -----------------------------------------------------------------------------------

    private static void check(char fam, boolean strings, List<Object> xs) {
        caseFam = fam;
        int len = xs.size();
        Object a = cells(xs, 0, len, NIL);
        Object b = mixed(fam, xs, 0, len, NIL);
        Object c = mixed(fam, xs, 0, len, NIL);
        String w = where;

        seqIs("same: mixed spine via tail()", xs, b);
        t.ok(w + ": cursor walk", same(xs, cursorSeq(b)) && same(xs, cursorSeq(a)));

        // Observers.
        t.ok(w + ": equal", Structural.equal(a, b) && Structural.equal(b, a) && Structural.equal(b, c));
        t.ok(w + ": cmp", Structural.cmp(a, b) == 0 && Structural.cmp(b, a) == 0 && Structural.cmp(b, c) == 0);
        String pa = Printer.toStringUntyped(a);
        t.ok(w + ": untyped print", pa.equals(Printer.toStringUntyped(b)));
        int listType = typeOf(fam, strings);
        if (listType >= 0) {
            t.ok(w + ": typed print", Printer.toStringTyped(a, listType).equals(Printer.toStringTyped(b, listType)));
            t.ok(w + ": port JSON", PortJson.toJson(a, listType).equals(PortJson.toJson(b, listType)));
        }
        t.ok(w + ": hash", ValueHash.hash(a) == ValueHash.hash(b) && ValueHash.hash(b) == ValueHash.hash(c));
        if (len > 0) {
            // One element greater (the last), and one element shorter: below.
            List<Object> ys = new ArrayList<>(xs);
            int at = rnd.nextInt(len);
            ys.set(at, bigger(fam, ys.get(at)));
            Object d = mixed(fam, ys, 0, len, NIL);
            t.ok(w + ": unequal", !Structural.equal(b, d) && !Structural.equal(d, b));
            t.ok(w + ": cmp less", Structural.cmp(b, d) < 0 && Structural.cmp(d, b) > 0);
            Object e = mixed(fam, xs, 0, len - 1, NIL);
            t.ok(w + ": prefix is less", Structural.cmp(e, b) < 0 && Structural.cmp(b, e) > 0 && !Structural.equal(e, b));
        }

        // Length, take, drop.
        t.ok(w + ": length", ListOps.length(b) == len);
        long k = rnd.nextInt(len + 3) - 1;
        int kk = (int) Math.max(0, Math.min(k, len));
        Object tk = ListOps.take(k, b);
        sharesInput = tk == b;
        seqIs("take", xs.subList(0, kk), tk);
        sharesInput = false;
        seqIs("takeCopy", xs.subList(0, kk), ListOps.takeCopy(k, b));
        seqIs("kernel take", xs.subList(0, kk), eco.kernel.elm.List.take(k, b));
        seqIs("drop", xs.subList(kk, len), ListOps.drop(k, b));
        seqIs("kernel drop", xs.subList(kk, len), eco.kernel.elm.List.drop(k, b));
        t.ok(w + ": take of the whole list is the list", len == 0 || ListOps.take(len + rnd.nextInt(2), b) == b);
        t.ok(w + ": takeCopy never shares", len == 0 || ListOps.takeCopy(len, b) != b);

        // Reverse, append, concat.
        List<Object> rev = new ArrayList<>(xs);
        Collections.reverse(rev);
        seqIs("reverse", rev, ListOps.reverse(b));
        seqIs("kernel reverse", rev, eco.kernel.elm.List.reverse(b));
        Object app = Rt.listAppend(b, c);
        t.ok(w + ": append", same(cat(xs, xs), seq(app)));
        t.ok(w + ": append shares its right list", len == 0 || ListOps.drop(len, app) == c);
        Object cc = ListOps.concat(list(b, NIL, c, NIL));
        t.ok(w + ": concat", same(cat(xs, xs), seq(cc)));
        t.ok(w + ": concat shares the last list", len == 0 || ListOps.drop(len, cc) == c);
        seqIs("concatCopy", cat(xs, xs), ListOps.concatCopy(list(c, b)));
        prefixProduced(w + ": append's copy of its left list", len, app, c);
        prefixProduced(w + ": concat's copy before its last list", len, cc, c);

        // Folds and the map family, callbacks in order.
        List<Object> seen = new ArrayList<>();
        Object fl = ListOps.foldl(Closure.ofFn2((x, acc) -> {
            seen.add(x);
            return Shapes.cons(x, acc);
        }), NIL, b);
        t.ok(w + ": foldl order", same(xs, seen));
        seqIs("foldl (::)", rev, fl);
        if (fam == 'J') {
            long sum = 0;
            for (Object x : xs) {
                sum = sum * 31 + (Long) x;
            }
            long got = ListOps.foldlJ(Closure.ofFn2((x, acc) -> i((Long) acc * 31 + (Long) x)), 0, b);
            t.ok(w + ": foldlJ", got == sum);
        }
        seen.clear();
        Object fr = ListOps.foldr(Closure.ofFn2((x, acc) -> {
            seen.add(x);
            return Shapes.cons(x, acc);
        }), NIL, b);
        t.ok(w + ": foldr order", same(rev, seen));
        seqIs("foldr (::)", xs, fr);
        seen.clear();
        Object m = ListOps.map(Closure.ofFn1(x -> {
            seen.add(x);
            return t2(x, i(seen.size()));
        }), b);
        List<Object> want = new ArrayList<>();
        for (int j = 0; j < len; j++) {
            want.add(t2(xs.get(j), i(j + 1)));
        }
        t.ok(w + ": map order", same(xs, seen));
        seqIs("map", want, m);
        seen.clear();
        Object mi = ListOps.map(new Closure.Of1(Closure.KIND_INT) {
            @Override
            public Object call1(Object x) {
                seen.add(x);
                return i(seen.size() * 7L);
            }
        }, b);
        want.clear();
        for (int j = 0; j < len; j++) {
            want.add(i((j + 1) * 7L));
        }
        t.ok(w + ": map (Int result) order", same(xs, seen));
        seqIs("map (Int result)", want, mi);
        seen.clear();
        Object im = ListOps.indexedMap(Closure.ofFn2((j, x) -> {
            seen.add(x);
            return t2(j, x);
        }), b);
        want.clear();
        for (int j = 0; j < len; j++) {
            want.add(t2(i(j), xs.get(j)));
        }
        t.ok(w + ": indexedMap order", same(xs, seen));
        seqIs("indexedMap", want, im);
        seen.clear();
        int[] calls = {0};
        Object fi = ListOps.filter(Closure.ofFn1(x -> {
            seen.add(x);
            return b(calls[0]++ % 3 != 1);
        }), b);
        want.clear();
        for (int j = 0; j < len; j++) {
            if (j % 3 != 1) {
                want.add(xs.get(j));
            }
        }
        t.ok(w + ": filter order", same(xs, seen));
        seqIs("filter", want, fi);
        int stop = len == 0 ? 0 : rnd.nextInt(len + 1);
        seen.clear();
        Object any = ListOps.any(Closure.ofFn1(x -> {
            seen.add(x);
            return b(seen.size() == stop);
        }), b);
        t.ok(w + ": any", any == b(stop > 0) && seen.size() == (stop > 0 ? stop : len));
        seen.clear();
        Object all = ListOps.all(Closure.ofFn1(x -> {
            seen.add(x);
            return b(seen.size() != stop);
        }), b);
        t.ok(w + ": all", all == b(stop == 0) && seen.size() == (stop > 0 ? stop : len));

        // map2 / map3 against a shorter cell list and the other chunked copy.
        int m2n = len == 0 ? 0 : rnd.nextInt(len + 1);
        List<Object> ys = new ArrayList<>();
        for (int j = 0; j < m2n; j++) {
            ys.add(i(j));
        }
        Object ly = cells(ys, 0, m2n, NIL);
        Object m2 = ListOps.mapN(Closure.ofFn2((x, y) -> t2(x, y)), new Object[] {b, ly});
        want.clear();
        for (int j = 0; j < m2n; j++) {
            want.add(t2(xs.get(j), ys.get(j)));
        }
        seqIs("map2", want, m2);
        Object m2b = ListOps.mapN(new Closure.Of2(Closure.KIND_INT) {
            @Override
            public Object call2(Object x, Object y) {
                return i(same(x, y) ? 1 : 0);
            }
        }, new Object[] {c, b});
        long ones = 0;
        for (Object x : seq(m2b)) {
            ones += (Long) x;
        }
        t.ok(w + ": map2 (Int result) of two chunked copies", ListOps.length(m2b) == len && ones == len);
        Object m3 = ListOps.mapN(Closure.ofFn3((x, y, z) -> t3(x, y, z)), new Object[] {b, ly, c});
        want.clear();
        for (int j = 0; j < m2n; j++) {
            want.add(t3(xs.get(j), ys.get(j), xs.get(j)));
        }
        seqIs("map3", want, m3);

        // Sorting: stable, so the cells and the chunked list sort the same.
        Closure byKey = Closure.ofFn2((x, y) -> ordering(Structural.cmp(key(x), key(y))));
        Object sa = ListOps.sortWith(byKey, a);
        Object sb = ListOps.sortWith(byKey, b);
        t.ok(w + ": sortWith", same(seq(sa), seq(sb)) && sortedBy(seq(sb)));
        Object ka = eco.kernel.elm.List.sortWith(byKey, a);
        Object kb = eco.kernel.elm.List.sortWith(byKey, b);
        t.ok(w + ": kernel sortWith", same(seq(ka), seq(kb)) && same(seq(sb), seq(kb)));
        Object kba = eco.kernel.elm.List.sortBy(Closure.ofFn1(ChunkEquivTest::key), a);
        Object kbb = eco.kernel.elm.List.sortBy(Closure.ofFn1(ChunkEquivTest::key), b);
        t.ok(w + ": kernel sortBy", same(seq(kba), seq(kbb)) && same(seq(sb), seq(kbb)));

        // Producer outputs (plan 04 S4) as inputs: every observer and walker agrees with the cells.
        producedInputs(fam, strings, xs, a, b, c, rev, seq(sb));

        // Kernel consumers.
        if (fam == 'C') {
            t.ok(w + ": String.fromList", Structural.equal(eco.kernel.elm.String.fromList(a),
                    eco.kernel.elm.String.fromList(b)));
        }
        if (strings) {
            Object sep = s(", ");
            t.ok(w + ": String.join", Structural.equal(eco.kernel.elm.String.join(sep, a),
                    eco.kernel.elm.String.join(sep, b)));
            t.ok(w + ": EStrs.join", Structural.equal(eco.runtime.EStrs.join(sep, a), eco.runtime.EStrs.join(sep, b))
                    && Structural.equal(eco.runtime.EStrs.join(NIL, a), eco.runtime.EStrs.join(NIL, b)));
        }
        long max = rnd.nextInt(len + 2);
        Tuple2 ja = (Tuple2) JsArray.initializeFromList(i(max), a);
        Tuple2 jb = (Tuple2) JsArray.initializeFromList(i(max), b);
        t.ok(w + ": JsArray.initializeFromList", Printer.toStringUntyped(ja.get(0)).equals(Printer.toStringUntyped(jb.get(0)))
                && same(seq(ja.get(1)), seq(jb.get(1))));
        // A Bytes sequence of one u8 per element (its hash mod 256), the encoders in a chunked list.
        List<Object> encs = new ArrayList<>();
        for (Object x : xs) {
            encs.add(Bytes.write_u8(ValueHash.hash(x) & 0xFF));
        }
        Object seqCells = Shapes.custom(8, i(len), cells(encs, 0, len, NIL));
        Object seqChunk = Shapes.custom(8, i(len), mixed('O', encs, 0, len, NIL));
        t.ok(w + ": Bytes sequence", Structural.equal(Bytes.encode(seqCells), Bytes.encode(seqChunk)));
    }

    /**
     * The first {@code n} elements of {@code l} are a producer's copy (typed views from ChunkBuilder.MIN
     * elements, else cells) and are followed by exactly {@code rest} (shared).
     */
    private static void prefixProduced(String what, int n, Object l, Object rest) {
        if (n == 0) {
            t.ok(what + ": the rest itself", l == rest);
            return;
        }
        boolean views = ChunkBuilder.worth(n);
        boolean ok = views == (l instanceof ListChunk);
        long count = 0;
        Object p = l;
        while (ok && count < n && p instanceof Cons c) {
            ListChunk ch = c.chunk();
            if (ch == null) {
                ok = !views || c instanceof ListChunk;
                count++;
                p = c.tail();
            } else {
                ok = views && ch.run() <= ChunkBuilder.RUN_MAX;
                count += ch.run();
                p = ch.next();
            }
        }
        t.ok(what + (views ? " is typed chunk views" : " is cells") + ", then the shared rest", ok && count == n && p == rest);
    }

    /**
     * Lists with the elements {@code xs} made by the producers (plan 04 S4) from the cells {@code a} and
     * the mixed spines {@code b}, {@code c}: each must read, compare, print, hash and walk as the cells, and
     * the producers and walkers must work on it as on any list.
     */
    private static void producedInputs(char fam, boolean strings, List<Object> xs, Object a, Object b, Object c,
            List<Object> rev, List<Object> sorted) {
        int len = xs.size();
        int k = rnd.nextInt(len + 1);
        Object[] made = {
            ListOps.reverse(ListOps.reverse(b)),
            Rt.listAppend(ListOps.take(k, b), ListOps.drop(k, c)),
            ListOps.concat(list(ListOps.takeCopy(k, c), NIL, ListOps.drop(k, b))),
            eco.kernel.elm.List.reverse(ListOps.reverse(a)),
            ChunkBuilder.ofArray(xs.toArray(), 0, len, NIL),
            ListOps.takeCopy(len, b),
            eco.kernel.elm.List.take(len + 1, ListOps.concatCopy(list(a))),
        };
        String[] names = {"reverse of reverse", "append of take and drop", "concat of takeCopy and drop",
            "kernel reverse of reverse", "ChunkBuilder.ofArray", "takeCopy of all", "kernel take of concatCopy"};
        int listType = typeOf(fam, strings);
        Closure byKey = Closure.ofFn2((x, y) -> ordering(Structural.cmp(key(x), key(y))));
        for (int m = 0; m < made.length; m++) {
            Object p = made[m];
            String w = where + ": produced (" + names[m] + ")";
            t.ok(w + ": elements", same(xs, seq(p)) && same(xs, cursorSeq(p)));
            t.ok(w + ": equal", Structural.equal(a, p) && Structural.equal(p, a) && Structural.equal(p, b));
            t.ok(w + ": cmp", Structural.cmp(a, p) == 0 && Structural.cmp(p, b) == 0);
            t.ok(w + ": untyped print", Printer.toStringUntyped(p).equals(Printer.toStringUntyped(a)));
            if (listType >= 0) {
                t.ok(w + ": typed print", Printer.toStringTyped(p, listType).equals(Printer.toStringTyped(a, listType)));
                t.ok(w + ": port JSON", PortJson.toJson(p, listType).equals(PortJson.toJson(a, listType)));
            }
            t.ok(w + ": hash", ValueHash.hash(p) == ValueHash.hash(a));
            t.ok(w + ": length", ListOps.length(p) == len);
            int j = rnd.nextInt(len + 2);
            int jj = Math.min(j, len);
            t.ok(w + ": take/drop", same(xs.subList(0, jj), seq(ListOps.take(j, p)))
                    && same(xs.subList(jj, len), seq(ListOps.drop(j, p)))
                    && same(xs.subList(jj, len), seq(eco.kernel.elm.List.drop(j, p))));
            t.ok(w + ": reverse", same(rev, seq(ListOps.reverse(p))));
            t.ok(w + ": append", same(cat(xs, xs), seq(Rt.listAppend(p, p))));
            t.ok(w + ": sortWith", same(sorted, seq(ListOps.sortWith(byKey, p)))
                    && same(sorted, seq(eco.kernel.elm.List.sortWith(byKey, p)))
                    && same(sorted, seq(eco.kernel.elm.List.sortBy(Closure.ofFn1(ChunkEquivTest::key), p))));
            List<Object> seen = new ArrayList<>();
            Object fl = ListOps.foldl(Closure.ofFn2((x, acc) -> {
                seen.add(x);
                return i((Long) acc + 1);
            }), i(0), p);
            t.ok(w + ": foldl", same(xs, seen) && Structural.equal(fl, i(len)));
            seen.clear();
            ListOps.foldr(Closure.ofFn2((x, acc) -> {
                seen.add(x);
                return acc;
            }), NIL, p);
            t.ok(w + ": foldr", same(rev, seen));
            Object mp = ListOps.map(Closure.ofFn1(x -> t2(x, x)), p);
            t.ok(w + ": map is cells", cellsOnly(mp) && ListOps.length(mp) == len);
            t.ok(w + ": filter", same(xs, seq(ListOps.filter(Closure.ofFn1(x -> b(true)), p))));
        }
    }

    /**
     * Lists of mixed kinds (a {@code List Json.Value}-like mix of Ints, Floats, Chars and Strings: cells of
     * different classes) through every producer: a change of kind ends a run, so every run holds one kind
     * and no non-Int is ever in a {@code long[]}; the elements come out in order.
     */
    private static void mixedKinds(int cases) {
        for (int n = 0; n < cases; n++) {
            int len = rnd.nextInt(5) == 0 ? rnd.nextInt(400) : rnd.nextInt(30);
            List<Object> xs = new ArrayList<>();
            int runKind = rnd.nextInt(4);
            for (int i = 0; i < len; i++) {
                if (rnd.nextInt(6) == 0) {
                    runKind = rnd.nextInt(4);
                }
                xs.add(elem(FAMILIES[runKind]));
            }
            where = "mixed kinds case " + n + " len " + len;
            Object a = cells(xs, 0, len, NIL);
            List<Object> rev = new ArrayList<>(xs);
            Collections.reverse(rev);
            int k = rnd.nextInt(len + 1);
            Object[][] made = {
                {"reverse", ListOps.reverse(a), rev},
                {"kernel reverse", eco.kernel.elm.List.reverse(a), rev},
                {"takeCopy", ListOps.takeCopy(k, a), xs.subList(0, k)},
                {"append", Rt.listAppend(a, a), cat(xs, xs)},
                {"concatCopy", ListOps.concatCopy(list(a, a)), cat(xs, xs)},
                {"ofArray", ChunkBuilder.ofArray(xs.toArray(), 0, len, NIL), xs},
                {"sortWith (all equal)", ListOps.sortWith(Closure.ofFn2((x, y) -> Rt.EQ), a), xs},
                {"kernel sortWith (all equal)", eco.kernel.elm.List.sortWith(Closure.ofFn2((x, y) -> Rt.EQ), a), xs},
            };
            for (Object[] m : made) {
                @SuppressWarnings("unchecked")
                List<Object> want = (List<Object>) m[2];
                Object got = m[1];
                boolean kinds = true;
                for (Object p = got; p instanceof Cons c; ) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        kinds &= c.headKind() == Shapes.kindOf(c.head());
                        p = c.tail();
                    } else {
                        for (int r = 0; r < ch.run(); r++) {
                            kinds &= Shapes.kindOf(ch.headAt(r)) == ch.headKind();
                        }
                        p = ch.next();
                    }
                }
                t.ok(where + ": " + m[0] + " elements", same(want, seq(got)) && same(want, cursorSeq(got)));
                t.ok(where + ": " + m[0] + " one kind per run", kinds);
            }
        }
    }

    /**
     * Lists longer than ChunkBuilder.RUN_MAX: the producers chain runs of at most RUN_MAX elements (under
     * G1's humongous threshold), and the chained list reads as one.
     */
    private static void longLists() {
        int len = 2 * ChunkBuilder.RUN_MAX + 1234;
        List<Object> xs = new ArrayList<>();
        for (int i = 0; i < len; i++) {
            xs.add(i(i * 7L % 1000));
        }
        where = "long list " + len;
        caseFam = 'J';
        Object a = cells(xs, 0, len, NIL);
        List<Object> rev = new ArrayList<>(xs);
        Collections.reverse(rev);
        seqIs("reverse", rev, ListOps.reverse(a));
        seqIs("takeCopy", xs.subList(0, len - 5), ListOps.takeCopy(len - 5, a));
        Object r = ListOps.reverse(ListOps.reverse(a));
        int runs = 0;
        boolean within = true;
        for (Object p = r; p instanceof Cons c; runs++) {
            ListChunk ch = c.chunk();
            within &= ch == null || ch.run() <= ChunkBuilder.RUN_MAX;
            p = ch == null ? c.tail() : ch.next();
        }
        t.ok(where + ": runs chained", within && runs >= 3);
        t.ok(where + ": equal", Structural.equal(a, r) && ValueHash.hash(a) == ValueHash.hash(r)
                && ListOps.length(r) == len);
        Closure byKey = Closure.ofFn2((x, y) -> ordering(Structural.cmp(key(x), key(y))));
        t.ok(where + ": sortWith", same(seq(ListOps.sortWith(byKey, a)), seq(ListOps.sortWith(byKey, r))));
        Object one = list(i(1));
        prefixProduced(where + ": append", len, Rt.listAppend(r, one), one);
    }

    private static int typeOf(char fam, boolean strings) {
        return switch (fam) {
            case 'J' -> 4;
            case 'D' -> 5;
            case 'C' -> 6;
            default -> strings ? 7 : -1;
        };
    }

    /** An element that compares greater than {@code x}. */
    private static Object bigger(char fam, Object x) {
        return switch (fam) {
            case 'J' -> i((Long) x + 1);
            case 'D' -> f((Double) x == 0.0 ? 1.0 : (Double) x < 0 ? (Double) x / 2 : (Double) x * 2 + 1);
            case 'C' -> c(((ElmChar) x).code + 1);
            default -> x instanceof Tuple2 tp ? t2(i((Long) tp.get(0) + 1), tp.get(1))
                    : x instanceof Cons cl ? Shapes.cons(i(cl.headLong() + 1), cl.tail())
                    : Rt.stringAppend(x, s("~"));
        };
    }

    /** A coarse sort key, so that stability is exercised. */
    private static Object key(Object x) {
        return switch (x) {
            case Long l -> i(Math.floorDiv(l, 3));
            case Double d -> i((long) Math.floor(d / 4));
            case ElmChar ch -> i(ch.code / 4);
            case Tuple2 tp -> tp.get(0);
            case Cons cl -> cl.head();
            default -> i(Printer.toStringUntyped(x).length());
        };
    }

    private static boolean sortedBy(List<Object> xs) {
        for (int k = 1; k < xs.size(); k++) {
            if (Structural.cmp(key(xs.get(k - 1)), key(xs.get(k))) > 0) {
                return false;
            }
        }
        return true;
    }

    // --- The factories and the view contract -------------------------------------------------------------

    private static void factories() {
        long[] a = {10, 11, 12, 13, 14};
        Cons v = Shapes.chunkJ(a, 1, 4, list(i(99)));
        t.ok("a chunk view is a Cons of its kind", v instanceof eco.runtime.shape.ConsJ && v.headKind() == Shapes.KIND_INT);
        t.ok("its head is a[off]", v.headLong() == 11 && Structural.equal(v.head(), i(11)));
        ListChunk ch = v.chunk();
        t.ok("chunk() of a continuing run", ch != null && ch.run() == 3 && ch.offset() == 1 && ch.end() == 4
                && ch.backing() == a && ch.longAt(2) == 13);
        Object t1 = v.tail();
        t.ok("tail() is the view one on", t1 instanceof ListChunk && ((Cons) t1).headLong() == 12 && ((Cons) t1).chunk() != null);
        Cons last = ch.viewAt(2);
        t.ok("a view at its run's last element reads as a cell", last.headLong() == 13 && last.chunk() == null
                && Structural.equal(last.tail(), list(i(99))));
        t.ok("viewAt(0) is the view", ch.viewAt(0) == v);
        Cons cell = v.withTail(NIL);
        t.ok("withTail of a view makes a cell", !(cell instanceof ListChunk)
                && cell.getClass() == eco.runtime.shape.ConsJ.class && cell.headLong() == 11);
        Cons cellAt = ch.cellAt(1, NIL);
        t.ok("cellAt makes a cell", !(cellAt instanceof ListChunk) && cellAt.headLong() == 12);
        t.ok("print", Printer.toStringUntyped(v).equals("[11,12,13,99]"));
        t.ok("Rt.getTag of a view is a Cons's", Rt.getTag(v) == Rt.getTag(list(i(1))));
        t.throwsA("headDouble of an Int view", ClassCastException.class, v::headDouble);
        t.throwsA("doubleAt of an Int run", ClassCastException.class, () -> ch.doubleAt(0));
        t.throwsA("empty run", IllegalArgumentException.class, () -> Shapes.chunkJ(a, 2, 2, NIL));
        t.throwsA("run past the backing", IllegalArgumentException.class, () -> Shapes.chunkJ(a, 3, 6, NIL));
        t.throwsA("next not a list", IllegalArgumentException.class, () -> Shapes.chunkJ(a, 0, 2, i(1)));
        t.throwsA("chunkO holding an Int box", IllegalArgumentException.class,
                () -> Shapes.chunkO(new Object[] {s("a"), i(1)}, 0, 2, NIL));
        Cons d = Shapes.chunkD(new double[] {0.5, -0.0}, 0, 2, NIL);
        t.ok("Float view", d instanceof eco.runtime.shape.ConsD && Printer.toStringUntyped(d).equals(Printer.toStringUntyped(list(f(0.5), f(-0.0)))));
        Cons cv = Shapes.chunkC(new int[] {'a', 0x1F600}, 0, 2, NIL);
        t.ok("Char view", cv instanceof eco.runtime.shape.ConsC && Structural.equal(cv, list(c('a'), c(0x1F600))));
        Cons o = Shapes.chunkO(new Object[] {s("p"), s("q")}, 0, 2, NIL);
        t.ok("boxed view", o instanceof eco.runtime.shape.ConsO && Structural.equal(o, list(s("p"), s("q"))));
        // A cursor's rest() and restAfter() inside a run are views of the right suffix.
        ListCursor cur = new ListCursor(v);
        cur.advance();
        t.ok("cursor rest", Structural.equal(cur.rest(), list(i(12), i(13), i(99))));
        t.ok("cursor restAfter", Structural.equal(cur.restAfter(), list(i(13), i(99))));
        t.ok("cursor skip", cur.skip(10) == 3 && !cur.more());
    }
}
