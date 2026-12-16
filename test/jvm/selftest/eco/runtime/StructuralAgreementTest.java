package eco.runtime;

import eco.program.shapes.support.CustomJ;
import eco.program.shapes.support.CustomO;
import eco.program.shapes.support.CustomO2;
import eco.program.shapes.support.CustomOCD;
import eco.program.shapes.support.CustomOJ2O2;
import eco.program.shapes.support.RecordDCO2;
import eco.program.shapes.support.RecordJ;
import eco.program.shapes.support.RecordJ2DO;
import eco.program.shapes.support.RecordJ32O8;
import eco.program.shapes.support.RecordJO;
import eco.runtime.shape.ConsO;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.Random;
import java.util.function.BiFunction;
import java.util.function.Function;
import runtime.support.StructuralOracle;
import runtime.support.T;

/**
 * The split {@link Structural#equal}/{@link Structural#cmp} (plans/jvm-phase5-09-equality.md, H14)
 * against the walker it replaced ({@link StructuralOracle}, kept verbatim in the test tree): random value
 * pairs over every family (Ints, Floats with NaN and -0, Chars, Strings with the Empty/"" rule, Bools,
 * nullary constructors, tuples, lists with mixed cell classes, Customs and Records as fixed families,
 * generic objects and generated-layout classes (test/jvm/selftest/eco/program/shapes/support), Dicts of
 * different tree shapes, JsArrays of every element kind, registered Custom equalities, StructuralValues,
 * closures and shared sub-values), each built twice with independent representation choices and
 * sometimes one mutation; plus deep values (100,000-deep nested lists, Customs, Records, tuples and
 * Dict values) on a small stack.
 */
public final class StructuralAgreementTest {
    private StructuralAgreementTest() {}

    /** A registered-equality range for the test (as elm/json's 0xFFF0-0xFFF5): equal by key mod 10. */
    static final int REG_MIN = 0xFFE0;
    static final int REG_MAX = 0xFFE1;

    public static void main(String[] args) throws Throwable {
        Throwable[] failure = new Throwable[1];
        int[] exit = new int[1];
        // A small stack: no walk may recurse in proportion to the value's depth.
        Thread th = new Thread(null, () -> {
            try {
                exit[0] = body();
            } catch (Throwable e) {
                failure[0] = e;
            }
        }, "structural-agreement", 512L << 10);
        th.start();
        th.join();
        if (failure[0] != null) {
            throw failure[0];
        }
        if (exit[0] != 0) {
            System.exit(exit[0]);
        }
    }

    private static int body() {
        T t = T.start("StructuralAgreementTest");
        java.util.function.BiPredicate<Object, Object> reg = (a, b) ->
                Rt.unboxInt(((Custom) a).get(0)) % 10 == Rt.unboxInt(((Custom) b).get(0)) % 10;
        Structural.registerCustomEquality(REG_MIN, REG_MAX, reg);
        StructuralOracle.registerCustomEquality(REG_MIN, REG_MAX, reg);

        int[] stats = new int[4]; // pairs, equal, cmp pairs, disagreements
        Random seeds = new Random(0x5EED09L);
        for (int k = 0; k < 40_000; k++) {
            long seed = seeds.nextLong();
            int depth = 1 + (k % 5);
            Spec s = new Gen(new Random(seed)).spec(depth);
            Random repr = new Random(seed ^ 0x9E3779B97F4A7C15L);
            Spec s2 = (k % 3 == 0) ? new Gen(new Random(seed + 1)).mutate(s) : s;
            Object a = build(s, repr);
            Object b = build(s2, repr);
            agree(t, stats, "built twice #" + k, a, b);
            agree(t, stats, "reversed #" + k, b, a);
            agree(t, stats, "self #" + k, a, a);
            // Independent shallow values: different families meet, and sometimes equal by chance.
            Object c = build(new Gen(new Random(seed * 31)).spec(1 + (k % 2)), repr);
            agree(t, stats, "independent #" + k, a, c);
            agree(t, stats, "independent reversed #" + k, c, a);
        }
        t.ok("random pairs disagree with the oracle (" + stats[3] + " of " + stats[0] + ")", stats[3] == 0);
        t.ok("a fair share of the random pairs is equal (" + stats[1] + " of " + stats[0] + ")",
                stats[1] > stats[0] / 5 && stats[1] < stats[0] * 4 / 5);
        System.out.println("StructuralAgreementTest: " + stats[0] + " pairs (" + stats[1] + " equal), "
                + stats[2] + " compares");

        spots(t, stats);
        deep(t);
        t.done();
        return 0;
    }

    /** Both implementations on one pair: the same answer, or the same exception class. */
    private static void agree(T t, int[] stats, String what, Object a, Object b) {
        stats[0]++;
        String want = outcome(() -> StructuralOracle.equal(a, b));
        String got = outcome(() -> Structural.equal(a, b));
        String gotRt = outcome(() -> Rt.valueEq(a, b) == 1);
        if (!want.equals(got) || !want.equals(gotRt)) {
            stats[3]++;
            if (stats[3] < 20) {
                t.eq("equal " + what + " " + show(a) + " vs " + show(b), want, got + "/" + gotRt);
            }
        }
        if (want.equals("true")) {
            stats[1]++;
        }
        stats[2]++;
        String wc = outcome(() -> StructuralOracle.cmp(a, b));
        String gc = outcome(() -> Structural.cmp(a, b));
        String gr = outcome(() -> Rt.cmp3(a, b));
        if (!wc.equals(gc) || !wc.equals(gr)) {
            stats[3]++;
            if (stats[3] < 20) {
                t.eq("cmp " + what + " " + show(a) + " vs " + show(b), wc, gc + "/" + gr);
            }
        }
    }

    private static String show(Object v) {
        try {
            String s = Printer.toStringUntyped(v);
            return s.length() > 200 ? s.substring(0, 200) + "..." : s;
        } catch (RuntimeException e) {
            return String.valueOf(v);
        }
    }

    private static String outcome(java.util.function.Supplier<Object> f) {
        try {
            return String.valueOf(f.get());
        } catch (RuntimeException e) {
            return "threw " + e.getClass().getName();
        }
    }

    /** Fixed pairs the random walk reaches only rarely. */
    private static void spots(T t, int[] stats) {
        Object nan = Double.valueOf(Double.NaN);
        Object[][] pairs = {
            // One NaN object in a boxed position on both sides: a raw Float slot, so unequal.
            {new GenericCustom(0, new Object[] {nan}), new GenericCustom(0, new Object[] {nan})},
            {new GenericRecord(new Object[] {nan, Empty.INSTANCE}), new GenericRecord(new Object[] {nan, Empty.INSTANCE})},
            {new ConsO(nan, Empty.INSTANCE), new ConsO(nan, Empty.INSTANCE)},
            {new Object[] {nan}, new Object[] {nan}},
            {Shapes.tuple2(Shapes.custom(0, Shapes.custom(1, new GenericCustom(2, new Object[] {nan}))), Long.valueOf(1)),
             Shapes.tuple2(Shapes.custom(0, Shapes.custom(1, new GenericCustom(2, new Object[] {nan}))), Long.valueOf(1))},
            // A Dict node against an ordinary Custom, both ways; a tag-0xFFFF Custom of another arity.
            {Shapes.custom(0xFFFF, NullCons.of(1), Long.valueOf(1), EStrs.fromJava("a"), NullCons.of(1), NullCons.of(1)), Shapes.custom(0, Long.valueOf(1))},
            {Shapes.custom(0, Long.valueOf(1)), Shapes.custom(0xFFFF, NullCons.of(1), Long.valueOf(1), EStrs.fromJava("a"), NullCons.of(1), NullCons.of(1))},
            {Shapes.custom(0xFFFF, Long.valueOf(1)), Shapes.custom(0, Long.valueOf(1))},
            {Shapes.custom(0xFFFF, Long.valueOf(1)), Shapes.custom(0xFFFF, Long.valueOf(2))},
            // Registered range against an ordinary tag and against the other end of the range.
            {Rt.custom(REG_MIN, new Object[] {Long.valueOf(3)}), Rt.custom(REG_MAX, new Object[] {Long.valueOf(13)})},
            {Rt.custom(REG_MIN, new Object[] {Long.valueOf(3)}), Rt.custom(0, new Object[] {Long.valueOf(3)})},
            // Empty against "" in a slot, at the top, and in compare.
            {Shapes.custom(0, EStrs.fromJava("")), Shapes.custom(0, Empty.INSTANCE)},
            {EStrs.fromJava(""), Empty.INSTANCE}, {Empty.INSTANCE, EStrs.fromJava("a")}, {Boolean.TRUE, EStrs.fromJava("")}, {NullCons.of(2), EStrs.fromJava("b")},
            {null, null}, {null, Empty.INSTANCE}, {EStrs.fromJava("a"), null}, {null, Long.valueOf(1)},
            // Different families.
            {Long.valueOf(1), Double.valueOf(1)}, {Shapes.tuple2(Long.valueOf(1), Long.valueOf(2)), Shapes.record(Long.valueOf(1), Long.valueOf(2))},
            {Shapes.tuple2(Long.valueOf(1), Long.valueOf(2)), Shapes.tuple3(Long.valueOf(1), Long.valueOf(2), Long.valueOf(3))},
            {Shapes.custom(1, Long.valueOf(1)), Shapes.custom(1, Long.valueOf(1), Long.valueOf(2))},
            {new long[] {1, 2}, new Object[] {Long.valueOf(1), Long.valueOf(2)}}, {new long[0], new int[0]},
        };
        int before = stats[3];
        for (int k = 0; k < pairs.length; k++) {
            agree(t, stats, "spot #" + k, pairs[k][0], pairs[k][1]);
            agree(t, stats, "spot reversed #" + k, pairs[k][1], pairs[k][0]);
        }
        t.ok("spot pairs agree with the oracle", stats[3] == before);
        t.ok("one NaN object inside two Customs is unequal", !Structural.equal(pairs[0][0], pairs[0][1]));
    }

    // --- Deep values --------------------------------------------------------------------------------

    private static void deep(T t) {
        int n = 100_000;
        // [[[...[]...]]] 100,000 deep, twice, then unequal at the bottom.
        Object l1 = Empty.INSTANCE;
        Object l2 = Empty.INSTANCE;
        Object l3 = Shapes.cons(Long.valueOf(1), Empty.INSTANCE);
        for (int k = 0; k < n; k++) {
            l1 = Shapes.cons(l1, Empty.INSTANCE);
            l2 = Shapes.cons(l2, Empty.INSTANCE);
            l3 = Shapes.cons(l3, Empty.INSTANCE);
        }
        t.ok("100,000-deep nested list", Structural.equal(l1, l2));
        t.ok("100,000-deep nested list, unequal at the bottom", !Structural.equal(l1, l3));
        t.ok("100,000-deep nested list, unequal (reversed)", !Structural.equal(l3, l1));
        t.eq("oracle agrees on the deep lists", StructuralOracle.equal(l1, l3), Structural.equal(l1, l3));

        // Nested Customs: Just (Just (... Nothing)), and a 2-slot chain with a String beside each level.
        Object c1 = Empty.INSTANCE;
        Object c2 = Empty.INSTANCE;
        Object c3 = Long.valueOf(7);
        Object g1 = Empty.INSTANCE;
        Object g2 = Empty.INSTANCE;
        for (int k = 0; k < n; k++) {
            c1 = Shapes.custom(0, c1);
            c2 = Shapes.custom(0, c2);
            c3 = Shapes.custom(0, c3);
            g1 = Shapes.custom(3, EStrs.fromJava("s" + (k % 7)), g1, Long.valueOf(k), Double.valueOf(k), ElmChar.of('x'));
            g2 = new GenericCustom(3, new Object[] {EStrs.fromJava("s" + (k % 7)), g2, Long.valueOf(k),
                    Double.valueOf(k), ElmChar.of('x')});
        }
        t.ok("100,000 nested Customs", Structural.equal(c1, c2));
        t.ok("100,000 nested Customs, unequal at the bottom", !Structural.equal(c1, c3));
        t.ok("100,000 nested 5-slot Customs, generic against registered/fixed", Structural.equal(g1, g2));
        t.ok("... reversed", Structural.equal(g2, g1));

        // Records and tuples nested deep, and a Dict whose values nest deep.
        Object r1 = Empty.INSTANCE;
        Object r2 = Empty.INSTANCE;
        Object p1 = Empty.INSTANCE;
        Object p2 = Empty.INSTANCE;
        for (int k = 0; k < n; k++) {
            r1 = Shapes.record(Long.valueOf(k), r1);
            r2 = Shapes.record(Long.valueOf(k), r2);
            p1 = Shapes.tuple3(p1, Double.valueOf(0.5), ElmChar.of('a'));
            p2 = Shapes.tuple3(p2, Double.valueOf(0.5), ElmChar.of('a'));
        }
        t.ok("100,000 nested Records", Structural.equal(r1, r2));
        t.ok("100,000 nested 3-tuples", Structural.equal(p1, p2));
        t.ok("100,000 nested 3-tuples, one side different", !Structural.equal(p1, Shapes.tuple3(p2, Double.valueOf(0.5), ElmChar.of('b'))));
        Object d1 = Shapes.custom(0xFFFF, NullCons.of(1), Long.valueOf(1), c1, NullCons.of(1), NullCons.of(1));
        Object d2 = Shapes.custom(0xFFFF, NullCons.of(0), Long.valueOf(1), c2, NullCons.of(1), NullCons.of(1));
        t.ok("a Dict whose value nests 100,000 deep", Structural.equal(d1, d2));

        // A long list of small Customs and a list of lists: the spine is not recursion either.
        Object a1 = Empty.INSTANCE;
        Object a2 = Empty.INSTANCE;
        for (int k = 0; k < 1_000_000; k++) {
            a1 = Shapes.cons(Shapes.custom(k & 3, Long.valueOf(k)), a1);
            a2 = Shapes.cons(Shapes.custom(k & 3, Long.valueOf(k)), a2);
        }
        t.ok("a million-element list of Customs", Structural.equal(a1, a2));
        t.ok("cmp of the long lists (Customs order equal)", Structural.cmp(a1, a2) == 0);
    }

    // --- Specs and building -------------------------------------------------------------------------

    enum K { INT, FLOAT, CHAR, STR, EMPTY, BOOL, NULLCONS, TUPLE, LIST, CUSTOM, RECORD, DICT, ARRAY, REG, BOX, CLOSURE, SHARED }

    /** A value description; {@link #build} turns it into an object, choosing representations at random. */
    record Spec(K k, long n, double f, String s, List<Spec> kids, Object shared) {
        static Spec leaf(K k, long n, double f, String s) {
            return new Spec(k, n, f, s, List.of(), null);
        }

        Spec withKids(List<Spec> ks) {
            return new Spec(k, n, f, s, ks, shared);
        }
    }

    static final String[] STRINGS = {"", "a", "ab", "foo", "hello_world", "aé", "😀", "x", "\uDBFFz",
        "abc😀".repeat(40)};

    /**
     * The non-empty String {@code s} in a random representation (equality and compare must not
     * see it): an {@link EStr} in the byte or char form or
     * as a shared view with an offset, or an {@link ERope} split at a random unit (possibly inside a
     * surrogate pair).
     */
    static Object stringForm(String s, Random repr) {
        repr.nextInt(5); // the draw that once chose a java.lang.String (H8 step 4: none any more)
        return estrForm(s, repr);
    }

    /** {@link #stringForm} without the {@code java.lang.String} choice (rope leaves). */
    static Object estrForm(String s, Random repr) {
        int n = s.length();
        boolean ascii = s.chars().allMatch(c -> c < 0x80);
        switch (repr.nextInt(4)) {
            case 0:
                return EStrs.fromJava(s);
            case 1:
                return new EStr(s.toCharArray(), 0, n);
            case 2: {
                String padded = "#" + s + "~";
                return ascii ? new EStr(padded.getBytes(java.nio.charset.StandardCharsets.ISO_8859_1), 1, n)
                        : new EStr(padded.toCharArray(), 1, n);
            }
            default: {
                if (n < 2) {
                    return EStrs.fromJava(s);
                }
                int cut = 1 + repr.nextInt(n - 1);
                return EStrs.rope(estrForm(s.substring(0, cut), repr), estrForm(s.substring(cut), repr), n);

            }
        }
    }

    static final double[] FLOATS = {0.0, -0.0, 1.5, Double.NaN, Double.POSITIVE_INFINITY, -2.25, 1.0};

    /** Random specs over a small alphabet, so independent values are sometimes equal. */
    static final class Gen {
        final Random r;

        Gen(Random r) {
            this.r = r;
        }

        Spec spec(int depth) {
            int top = depth <= 0 ? 8 : 17;
            K k = K.values()[r.nextInt(top)];
            switch (k) {
                case INT:
                    return Spec.leaf(k, r.nextInt(4) == 0 ? 1000 + r.nextInt(3) : r.nextInt(3), 0, null);
                case FLOAT:
                    return Spec.leaf(k, 0, FLOATS[r.nextInt(FLOATS.length)], null);
                case CHAR:
                    return Spec.leaf(k, r.nextInt(3) == 0 ? 0x1F600 : 'a' + r.nextInt(3), 0, null);
                case STR:
                    return Spec.leaf(k, 0, 0, STRINGS[r.nextInt(STRINGS.length)]);
                case EMPTY:
                    return Spec.leaf(k, 0, 0, null);
                case BOOL:
                    return Spec.leaf(k, r.nextInt(2), 0, null);
                case NULLCONS:
                    return Spec.leaf(k, r.nextInt(3), 0, null);
                case TUPLE:
                    return new Spec(k, 0, 0, null, kids(2 + r.nextInt(2), depth), null);
                case LIST:
                    return new Spec(k, 0, 0, null, kids(r.nextInt(5), depth), null);
                case CUSTOM: {
                    // Sometimes the layout of a generated-layout support class, so it can be built.
                    String layout = r.nextInt(3) == 0 ? CUSTOM_LAYOUTS[r.nextInt(CUSTOM_LAYOUTS.length)] : null;
                    List<Spec> ks = layout != null ? layoutKids(layout, depth) : kids(1 + r.nextInt(5), depth);
                    return new Spec(k, r.nextInt(3), 0, null, ks, null);
                }
                case RECORD: {
                    String layout = r.nextInt(3) == 0 ? RECORD_LAYOUTS[r.nextInt(RECORD_LAYOUTS.length)] : null;
                    List<Spec> ks = layout != null ? layoutKids(layout, depth) : kids(1 + r.nextInt(5), depth);
                    return new Spec(k, 0, 0, null, ks, null);
                }
                case DICT: {
                    // Sorted distinct Int keys; kids alternate key, value.
                    int m = r.nextInt(6);
                    List<Spec> ks = new ArrayList<>();
                    long key = r.nextInt(2);
                    for (int i = 0; i < m; i++) {
                        ks.add(Spec.leaf(K.INT, key, 0, null));
                        ks.add(spec(depth - 1));
                        key += 1 + r.nextInt(2);
                    }
                    return new Spec(k, 0, 0, null, ks, null);
                }
                case ARRAY: {
                    int kind = r.nextInt(4);
                    int m = r.nextInt(4);
                    List<Spec> ks = new ArrayList<>();
                    for (int i = 0; i < m; i++) {
                        ks.add(kind == 1 ? Spec.leaf(K.INT, r.nextInt(3), 0, null)
                                : kind == 2 ? Spec.leaf(K.FLOAT, 0, FLOATS[r.nextInt(FLOATS.length)], null)
                                : kind == 3 ? Spec.leaf(K.CHAR, 'a' + r.nextInt(2), 0, null)
                                : spec(depth - 1));
                    }
                    return new Spec(k, kind, 0, null, ks, null);
                }
                case REG:
                    return Spec.leaf(k, r.nextInt(25), REG_MIN + r.nextInt(2), null);
                case BOX:
                    return Spec.leaf(k, r.nextInt(3), 0, null);
                case CLOSURE:
                    return Spec.leaf(k, 0, 0, null);
                default: {
                    // One object on both sides (identity below the top, a NaN included).
                    Spec inner = spec(depth - 1);
                    return new Spec(K.SHARED, 0, 0, null, List.of(inner), build(inner, new Random(r.nextLong())));
                }
            }
        }

        List<Spec> kids(int m, int depth) {
            List<Spec> ks = new ArrayList<>();
            for (int i = 0; i < m; i++) {
                ks.add(spec(depth - 1));
            }
            return ks;
        }

        List<Spec> layoutKids(String layout, int depth) {
            List<Spec> ks = new ArrayList<>();
            for (char ch : layout.toCharArray()) {
                ks.add(switch (ch) {
                    case 'J' -> Spec.leaf(K.INT, r.nextInt(3), 0, null);
                    case 'D' -> Spec.leaf(K.FLOAT, 0, FLOATS[r.nextInt(FLOATS.length)], null);
                    case 'C' -> Spec.leaf(K.CHAR, 'a' + r.nextInt(2), 0, null);
                    default -> boxedSpec(depth - 1);
                });
            }
            return ks;
        }

        /** A spec whose value is boxed (not an Int, Float or Char), for an O slot. */
        Spec boxedSpec(int depth) {
            for (;;) {
                Spec s = spec(depth);
                if (s.k() != K.INT && s.k() != K.FLOAT && s.k() != K.CHAR) {
                    return s;
                }
            }
        }

        /** {@code s} with one random change somewhere (the result is usually unequal). */
        Spec mutate(Spec s) {
            if (!s.kids().isEmpty() && s.k() != K.SHARED && r.nextInt(4) != 0) {
                List<Spec> ks = new ArrayList<>(s.kids());
                int i = r.nextInt(ks.size());
                if (s.k() == K.LIST && r.nextInt(4) == 0) {
                    ks.remove(i);
                } else {
                    Spec m = mutate(ks.get(i));
                    // Keep a layout's kinds: an Int stays an Int.
                    ks.set(i, m);
                }
                return s.withKids(ks);
            }
            return switch (s.k()) {
                case INT -> Spec.leaf(K.INT, s.n() + 1, 0, null);
                case FLOAT -> Spec.leaf(K.FLOAT, 0, r.nextBoolean() ? Double.NaN : s.f() + 1, null);
                case CHAR -> Spec.leaf(K.CHAR, s.n() + 1, 0, null);
                case STR -> Spec.leaf(K.STR, 0, 0, s.s() + "x");
                case BOOL -> Spec.leaf(K.BOOL, 1 - s.n(), 0, null);
                case NULLCONS, BOX -> Spec.leaf(s.k(), s.n() + 1, 0, null);
                case REG -> Spec.leaf(K.REG, s.n() + 1, s.f(), null);
                case CUSTOM -> new Spec(K.CUSTOM, s.n() + 1, 0, null, s.kids(), null);
                case LIST -> s.withKids(List.of());
                default -> s; // EMPTY, CLOSURE, SHARED, empty containers: unchanged
            };
        }
    }

    static final String[] CUSTOM_LAYOUTS = {"J", "O", "OO", "OCD", "OJJOO"};
    static final String[] RECORD_LAYOUTS = {"J", "JO", "JJDO", "DCOO", "J".repeat(32) + "O".repeat(8)};

    static final Map<String, BiFunction<Integer, Object[], Object>> CUSTOM_CLASSES = Map.of(
            "J", CustomJ::create, "O", CustomO::create, "OO", CustomO2::create, "OCD", CustomOCD::create,
            "OJJOO", CustomOJ2O2::create);
    static final Map<String, Function<Object[], Object>> RECORD_CLASSES = Map.of(
            "J", RecordJ::create, "JO", RecordJO::create, "JJDO", RecordJ2DO::create, "DCOO", RecordDCO2::create,
            "J".repeat(32) + "O".repeat(8), RecordJ32O8::create);

    static String letters(Object[] vs) {
        StringBuilder sb = new StringBuilder();
        for (Object v : vs) {
            sb.append(Shapes.KIND_LETTERS.charAt(Shapes.kindOf(v)));
        }
        return sb.toString();
    }

    static Object build(Spec s, Random repr) {
        switch (s.k()) {
            case INT:
                return Long.valueOf(s.n());
            case FLOAT:
                return Double.valueOf(s.f());
            case CHAR:
                return ElmChar.of((int) s.n());
            case STR:
                if (s.s().isEmpty()) {
                    repr.nextBoolean(); // once Empty or a zero-length java.lang.String: now always Empty
                    return Empty.INSTANCE;
                }
                return stringForm(s.s(), repr);
            case EMPTY:
                return Empty.INSTANCE;
            case BOOL:
                return Boolean.valueOf(s.n() == 1);
            case NULLCONS:
                return NullCons.of((int) s.n());
            case TUPLE: {
                Object[] vs = kids(s, repr);
                return vs.length == 2 ? Shapes.tuple2(vs[0], vs[1]) : Shapes.tuple3(vs[0], vs[1], vs[2]);
            }
            case LIST: {
                Object[] vs = kids(s, repr);
                Object l = Empty.INSTANCE;
                for (int i = vs.length - 1; i >= 0; i--) {
                    // A boxed-head cell for a primitive head now and then: kinds differ, values equal.
                    l = repr.nextInt(4) == 0 ? new ConsO(vs[i], l) : Shapes.cons(vs[i], l);
                }
                return l;
            }
            case CUSTOM: {
                Object[] vs = kids(s, repr);
                int tag = (int) s.n();
                int how = repr.nextInt(3);
                BiFunction<Integer, Object[], Object> cls = CUSTOM_CLASSES.get(letters(vs));
                if (how == 0 && cls != null) {
                    return cls.apply(tag, vs);
                }
                return how == 1 ? new GenericCustom(tag, vs) : Shapes.custom(tag, vs);
            }
            case RECORD: {
                Object[] vs = kids(s, repr);
                int how = repr.nextInt(3);
                Function<Object[], Object> cls = RECORD_CLASSES.get(letters(vs));
                if (how == 0 && cls != null) {
                    return cls.apply(vs);
                }
                return how == 1 ? new GenericRecord(vs) : Shapes.record(vs);
            }
            case DICT: {
                Object[] vs = kids(s, repr);
                int m = vs.length / 2;
                return dict(vs, 0, m, repr.nextBoolean(), repr);
            }
            case ARRAY: {
                Object[] vs = kids(s, repr);
                int kind = (int) s.n();
                if (vs.length == 0) {
                    return switch (repr.nextInt(4)) {
                        case 0 -> new Object[0];
                        case 1 -> new long[0];
                        case 2 -> new double[0];
                        default -> new int[0];
                    };
                }
                if (kind == 0 || repr.nextInt(5) == 0) {
                    return vs; // boxed elements (a boxed view of primitives now and then)
                }
                int n = vs.length;
                switch (kind) {
                    case 1: {
                        long[] a = new long[n];
                        for (int i = 0; i < n; i++) {
                            a[i] = (Long) vs[i];
                        }
                        return a;
                    }
                    case 2: {
                        double[] a = new double[n];
                        for (int i = 0; i < n; i++) {
                            a[i] = (Double) vs[i];
                        }
                        return a;
                    }
                    default: {
                        int[] a = new int[n];
                        for (int i = 0; i < n; i++) {
                            a[i] = ((ElmChar) vs[i]).code;
                        }
                        return a;
                    }
                }
            }
            case REG:
                return Rt.custom((int) s.f(), new Object[] {Long.valueOf(s.n())});
            case BOX:
                return new Box((int) s.n());
            case CLOSURE:
                return Closure.ofFn1(x -> x);
            default:
                return s.shared();
        }
    }

    private static Object[] kids(Spec s, Random repr) {
        Object[] vs = new Object[s.kids().size()];
        for (int i = 0; i < vs.length; i++) {
            vs[i] = build(s.kids().get(i), repr);
        }
        return vs;
    }

    /** Entries {@code [lo, hi)} of {@code kv} (key, value pairs) as a Dict tree: balanced or a right spine. */
    private static Object dict(Object[] kv, int lo, int hi, boolean balanced, Random repr) {
        if (lo >= hi) {
            return NullCons.of(1);
        }
        int mid = balanced ? (lo + hi) / 2 : lo;
        Object color = NullCons.of(repr.nextInt(2));
        return Shapes.custom(Structural.CTOR_DICT_RBNODE, color, kv[2 * mid], kv[2 * mid + 1],
                dict(kv, lo, mid, balanced, repr), dict(kv, mid + 1, hi, balanced, repr));
    }

    /** A kernel value compared by its key. */
    private static final class Box implements StructuralValue {
        final int key;

        Box(int key) {
            this.key = key;
        }

        @Override
        public boolean structEquals(Object other) {
            return other instanceof Box b && b.key == key;
        }
    }
}
