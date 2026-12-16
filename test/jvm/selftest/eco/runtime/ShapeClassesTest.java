package eco.runtime;

import eco.runtime.ValueHash;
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
import eco.runtime.shape.ConsC;
import eco.runtime.shape.ConsD;
import eco.runtime.shape.ConsJ;
import eco.runtime.shape.ConsO;
import eco.runtime.shape.Families;
import eco.runtime.shape.Tuple2JO;
import eco.runtime.shape.Tuple3DCO;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.ArrayList;
import java.util.List;
import runtime.support.T;

/**
 * The shape hierarchy (sub-plan jvm-phase3-07; design_docs/jvm-backend/values-and-shapes.md §2): the fixed families,
 * the registry and factory with hand-written classes that follow the generated-class contract
 * (test/jvm/selftest/eco/program/shapes/support), and the generic walkers over both representations. Every value
 * is built twice, generic (GenericRecord/GenericCustom; tuples and list cells are always the fixed
 * families since sub-plan 08's flip) and specialised (registered classes and families), and the
 * printers (untyped and typed), equality (generic vs specialised in both directions too), ordering,
 * the value hash, getTag and the list operations must not tell them apart. The fixed record and
 * constructor classes of up to three slots (phase 4 G9) are checked by {@link #smallFamilies}.
 */
public final class ShapeClassesTest {
    private ShapeClassesTest() {}

    /** An Elm String value of Java text (H8 step 4: never a java.lang.String). */
    static Object str(String x) {
        return EStrs.fromJava(x);
    }

    public static void main(String[] args) throws Throwable {
        Throwable[] failure = new Throwable[1];
        Thread th = new Thread(null, () -> {
            try {
                body();
            } catch (Throwable e) {
                failure[0] = e;
            }
        }, "shape-test", 256L << 20);
        th.start();
        th.join();
        if (failure[0] != null) {
            throw failure[0];
        }
    }

    // --- value builders --------------------------------------------------------------------------------

    static Object i(long v) {
        return Long.valueOf(v);
    }

    static Object f(double v) {
        return Double.valueOf(v);
    }

    static Object c(int v) {
        return ElmChar.of(v);
    }

    /** A list (family cells: there is no generic cell class). */
    static Object glist(Object... xs) {
        Object l = Empty.INSTANCE;
        for (int k = xs.length - 1; k >= 0; k--) {
            l = Families.cons(xs[k], l);
        }
        return l;
    }

    static Object gt2(Object a, Object b) {
        return Families.tuple2(a, b);
    }

    static Object gt3(Object a, Object b, Object c) {
        return Families.tuple3(a, b, c);
    }

    static Object grec(Object... fs) {
        return new GenericRecord(fs);
    }

    static Object gctor(int tag, Object... fs) {
        return new GenericCustom(tag, fs);
    }

    static Object gnode(Object k, Object v, Object l, Object r) {
        return gctor(0xFFFF, NullCons.of(1), k, v, l, r);
    }

    /**
     * The same value with every record and constructor rebuilt generic ({@code typed} false) or
     * specialised (true); tuples and cells are family members either way.
     */
    static Object rebuild(Object v, boolean typed) {
        switch (v) {
            case Cons first -> {
                ArrayList<Object> heads = new ArrayList<>();
                Object p = first;
                while (p instanceof Cons cell) {
                    heads.add(rebuild(cell.head(), typed));
                    p = cell.tail();
                }
                Object l = p;
                for (int k = heads.size() - 1; k >= 0; k--) {
                    l = Families.cons(heads.get(k), l);
                }
                return l;
            }
            case Tuple2 t -> {
                Object a = rebuild(t.get(0), typed);
                Object b = rebuild(t.get(1), typed);
                return Families.tuple2(a, b);
            }
            case Tuple3 t -> {
                Object a = rebuild(t.get(0), typed);
                Object b = rebuild(t.get(1), typed);
                Object c = rebuild(t.get(2), typed);
                return Families.tuple3(a, b, c);
            }
            case Record r -> {
                Object[] fs = new Object[r.arity()];
                for (int k = 0; k < fs.length; k++) {
                    fs[k] = rebuild(r.get(k), typed);
                }
                return typed ? Shapes.record(fs) : new GenericRecord(fs);
            }
            case Custom u -> {
                Object[] fs = new Object[u.arity()];
                for (int k = 0; k < fs.length; k++) {
                    fs[k] = rebuild(u.get(k), typed);
                }
                return typed ? Shapes.custom(u.tag(), fs) : new GenericCustom(u.tag(), fs);
            }
            case Object[] a -> {
                Object[] out = new Object[a.length];
                for (int k = 0; k < a.length; k++) {
                    out[k] = rebuild(a[k], typed);
                }
                return out;
            }
            default -> {
                return v;
            }
        }
    }

    /** Whether every tuple and list cell inside {@code v} is a fixed-family member. */
    static boolean allFamilies(Object v) {
        return switch (v) {
            case Cons cell -> cell.getClass().getPackageName().equals("eco.runtime.shape")
                    && allFamilies(cell.head()) && allFamilies(cell.tail());
            case Shape s -> {
                if ((s instanceof Tuple2 || s instanceof Tuple3)
                        && !s.getClass().getPackageName().equals("eco.runtime.shape")) {
                    yield false;
                }
                for (int k = 0; k < s.arity(); k++) {
                    if (!allFamilies(s.get(k))) {
                        yield false;
                    }
                }
                yield true;
            }
            default -> true;
        };
    }

    static void register(String key, Class<?> cls) throws ReflectiveOperationException {
        boolean rec = key.startsWith("R:");
        MethodType mt = rec ? MethodType.methodType(Object.class, Object[].class)
                : MethodType.methodType(Object.class, int.class, Object[].class);
        // What the generated static initialiser does: ldc MethodHandle REF_invokeStatic <class>.create; invokestatic register.
        MethodHandle h = MethodHandles.publicLookup().findStatic(cls, "create", mt);
        Shapes.register(key, h);
    }

    // --- the values --------------------------------------------------------------------------------------

    /** Values (generic) whose layouts are registered or fixed, plus some that fall back to generic. */
    static List<Object> values() {
        List<Object> vs = new ArrayList<>();
        double nan = Double.NaN;
        vs.add(grec(i(1), i(2), f(3.5), str("name")));                      // R:JJDO
        vs.add(grec(i(1), i(2), f(-0.0), str("name")));
        vs.add(grec(i(1), i(2), f(nan), glist(i(1))));
        vs.add(grec(f(0.5), c('x'), Boolean.TRUE, Empty.INSTANCE));    // R:DCOO
        vs.add(grec(i(42), Boolean.TRUE));                             // R:JO
        vs.add(grec(i(7)));                                            // R:J
        vs.add(gctor(0, i(5)));                                        // C:J (Just 5)
        vs.add(gctor(0, i(-5)));
        vs.add(gctor(1, str("bad")));                                       // C:O
        vs.add(gctor(3, glist(c('a')), c(0x1F600), f(2.25)));          // C:OCD
        vs.add(gctor(2, str("a"), str("b")));                                    // C:OO
        vs.add(gctor(4, i(1), i(2)));                                  // C:JJ (not registered: generic)
        vs.add(gnode(i(2), i(20), gnode(i(1), i(10), NullCons.of(1), NullCons.of(1)),
                gnode(i(3), i(30), NullCons.of(1), NullCons.of(1))));  // Dict Int Int: C:OJJOO
        vs.add(gnode(i(1), i(10), NullCons.of(1), gnode(i(2), i(20), NullCons.of(1), gnode(i(3), i(30),
                NullCons.of(1), NullCons.of(1)))));                    // same Dict, other shape
        vs.add(gt2(i(1), str("x")));
        vs.add(gt2(i(1), i(2)));
        vs.add(gt2(f(nan), i(1)));
        vs.add(gt2(c('a'), f(1.0)));
        vs.add(gt2(str("x"), glist(str("y"))));
        vs.add(gt3(f(2.5), c('z'), str("s p")));
        vs.add(gt3(i(1), i(2), i(3)));
        vs.add(gt3(i(1), i(2), i(4)));
        vs.add(gt3(c(0xD800), f(-1.5), Boolean.FALSE));
        vs.add(glist(i(1), i(-2), i(3)));
        vs.add(glist(i(1), i(-2)));
        vs.add(glist(f(1.0), f(nan), f(0.0)));
        vs.add(glist(c('a'), c('b')));
        vs.add(glist(str("a"), str("b")));
        vs.add(glist(glist(i(1)), Empty.INSTANCE, glist(i(2), i(3))));
        vs.add(glist(gt2(i(0), Empty.INSTANCE), gt2(i(0), glist(i(1)))));
        vs.add(glist(gctor(0, i(1)), gctor(1, str("bad")), gctor(1, Empty.INSTANCE)));
        vs.add(gctor(0, (Object) new Object[] {i(1), c('c'), gt2(i(1), f(2.0))}));
        vs.add(grec(i(1), i(2), f(3.5), gctor(0, gt3(i(1), c('q'), glist(f(0.25))))));
        return vs;
    }

    // --- the test ------------------------------------------------------------------------------------------

    static void body() throws Throwable {
        T t = T.start("ShapeClassesTest");
        Shapes.clearRegistry();

        // Factory defaults.
        Object pair = Shapes.tuple2(i(1), str("x"));
        t.ok("tuple2 class", pair instanceof Tuple2JO);
        Object triple = Shapes.tuple3(f(1), c('c'), str("x"));
        t.ok("tuple3 class", triple instanceof Tuple3DCO);
        t.ok("cons(Object) class", Shapes.cons(i(1), Empty.INSTANCE) instanceof ConsJ);
        t.ok("cons(long) class", Shapes.cons(1L, Empty.INSTANCE) instanceof ConsJ);
        t.ok("cons(double) class", Shapes.cons(1.0, Empty.INSTANCE) instanceof ConsD);
        t.ok("consChar class", Shapes.consChar('c', Empty.INSTANCE) instanceof ConsC);
        t.ok("cons of a String is ConsO", Shapes.cons(str("s"), Empty.INSTANCE) instanceof ConsO);
        t.ok("unregistered record is generic", Shapes.record(i(1), i(2), f(3.5), str("n")) instanceof GenericRecord);
        t.ok("unregistered small custom is the fixed class", Shapes.custom(0, i(5)) instanceof eco.runtime.shape.CustomJ);
        t.ok("unregistered small record is the fixed class", Shapes.record(i(1), str("x")) instanceof eco.runtime.shape.RecordJO);
        t.eq("empty record is Empty", Empty.INSTANCE, Shapes.record());

        // The family members hold their slots typed.
        t.ok("ConsJ typed head", ((ConsJ) Families.cons(i(7), Empty.INSTANCE)).head == 7);
        t.ok("Tuple2JO typed a", ((Tuple2JO) Families.tuple2(i(7), str("s"))).a == 7);
        Record gr = (Record) Shapes.record(i(1), str("x"), str("y"), str("z"));
        t.ok("GenericRecord holds its fields", gr instanceof GenericRecord g0 && g0.fields.length == 4);
        t.ok("fixed RecordJO typed f0", ((eco.runtime.shape.RecordJO) Shapes.record(i(7), str("x"))).f0 == 7);

        // Registration.
        register("R:JJDO", RecordJ2DO.class);
        register("R:DCOO", RecordDCO2.class);
        register("R:JO", RecordJO.class);
        register("R:J", RecordJ.class);
        register("R:" + "J".repeat(32) + "O".repeat(8), RecordJ32O8.class);
        register("C:J", CustomJ.class);
        register("C:O", CustomO.class);
        register("C:OCD", CustomOCD.class);
        register("C:OO", CustomO2.class);
        register("C:OJJOO", CustomOJ2O2.class);
        t.ok("isRegistered", Shapes.isRegistered("R:JJDO") && Shapes.isRegistered("C:OJJOO")
                && !Shapes.isRegistered("C:JJ"));
        t.throwsA("bad prefix", IllegalArgumentException.class, () -> Shapes.register("X:J", null));
        t.throwsA("bad letter", IllegalArgumentException.class, () -> {
            try {
                register("R:JX", RecordJ.class);
            } catch (ReflectiveOperationException e) {
                throw new AssertionError(e);
            }
        });
        t.throwsA("too wide", IllegalArgumentException.class, () -> Shapes.register("R:" + "O".repeat(126),
                MethodHandles.zero(Object.class).asType(MethodType.methodType(Object.class))));
        t.throwsA("record handle type", IllegalArgumentException.class, () -> {
            try {
                register("R:J", CustomJ.class); // (int, Object[]) handle for a record key
            } catch (ReflectiveOperationException e) {
                throw new IllegalArgumentException(e);
            }
        });

        Object r = Shapes.record(i(1), i(2), f(3.5), str("n"));
        t.ok("registered record class", r instanceof RecordJ2DO);
        RecordJ2DO rr = (RecordJ2DO) r;
        t.ok("typed fields", rr.f0 == 1 && rr.f1 == 2 && rr.f2 == 3.5 && EStrs.equal(rr.f3, str("n")));
        Custom just = Shapes.custom(0, i(5));
        t.ok("registered custom class", just instanceof CustomJ && ((CustomJ) just).f0 == 5 && just.tag == 0);
        t.ok("tag from base", Shapes.custom(9, i(5)).tag() == 9 && Rt.getTag(Shapes.custom(9, i(5))) == 9);
        t.ok("same layout, other tag: same class", Shapes.custom(1, str("x"), str("y")) instanceof CustomO2
                && Shapes.custom(0xFFFB, str("x"), str("y")).tag() == 0xFFFB);
        Object[] wide40 = new Object[40];
        for (int k = 0; k < 40; k++) {
            wide40[k] = k < 32 ? i(k) : str("s" + k);
        }
        t.ok("40-slot layout through the String-keyed table", Shapes.record(wide40) instanceof RecordJ32O8);
        wide40[0] = str("not an Int");
        t.ok("40-slot layout of other kinds falls back", Shapes.record(wide40) instanceof GenericRecord);
        Object[] wide1100 = new Object[1100];
        for (int k = 0; k < 1100; k++) {
            wide1100[k] = i(k);
        }
        Object w = Shapes.record(wide1100);
        t.ok("1,100-slot record is generic", w instanceof GenericRecord && ((Record) w).getLong(1099) == 1099);
        Object wc = Shapes.custom(3, wide1100);
        t.ok("1,100-slot custom is generic", wc instanceof GenericCustom && ((Custom) wc).kind(5) == Shapes.KIND_INT);
        t.ok("other small layout is the fixed class", Shapes.custom(4, i(1), i(2)) instanceof eco.runtime.shape.CustomJ2);
        t.ok("other wider layout falls back", Shapes.custom(4, i(1), i(2), i(3), i(4)) instanceof GenericCustom);
        t.ok("Bool slot is boxed", Shapes.record(i(1), Boolean.TRUE) instanceof RecordJO);

        // Accessor contract on typed vs generic instances.
        Record g = new GenericRecord(new Object[] {i(1), i(2), f(3.5), str("n")});
        for (Record x : new Record[] {g, rr}) {
            String w2 = x.getClass().getSimpleName();
            t.eq(w2 + " arity", 4, x.arity());
            t.eq(w2 + " kinds", "R:JJDO", Shapes.layoutKeyOf(x));
            t.eq(w2 + " get boxes", i(2), x.get(1));
            t.eq(w2 + " getDouble", 3.5, x.getDouble(2));
            t.throwsA(w2 + " getLong of a Float slot", ClassCastException.class, () -> x.getLong(2));
            t.throwsA(w2 + " getChar of a boxed slot", ClassCastException.class, () -> x.getChar(3));
            t.throwsA(w2 + " get out of range", IndexOutOfBoundsException.class, () -> x.get(4));
            t.throwsA(w2 + " kind out of range", IndexOutOfBoundsException.class, () -> x.kind(-1));
            t.throwsA(w2 + " getLong out of range", IndexOutOfBoundsException.class, () -> x.getLong(7));
        }
        Tuple3 ft = Families.tuple3(i(1), f(2), c('c'));
        for (Tuple3 x : new Tuple3[] {ft}) {
            String w2 = x.getClass().getSimpleName();
            t.eq(w2 + " key", "T3:JDC", Shapes.layoutKeyOf(x));
            t.ok(w2 + " typed getters", x.getLong(0) == 1 && x.getDouble(1) == 2.0 && x.getChar(2) == 'c');
            t.throwsA(w2 + " getDouble of an Int slot", ClassCastException.class, () -> x.getDouble(0));
            t.throwsA(w2 + " out of range", IndexOutOfBoundsException.class, () -> x.get(3));
        }
        Cons fc = Families.cons(c('z'), Empty.INSTANCE);
        for (Cons x : new Cons[] {fc}) {
            String w2 = x.getClass().getSimpleName();
            t.ok(w2 + " head", x.headKind() == Shapes.KIND_CHAR && x.headChar() == 'z' && x.head() == c('z'));
            t.throwsA(w2 + " headLong of a Char", ClassCastException.class, x::headLong);
            t.ok(w2 + " withTail keeps the class", x.withTail(x).getClass() == x.getClass() && x.withTail(x).tail() == x);
        }

        // The walkers over both representations.
        TypeTable.register(new String[] {(String) handTable()});
        List<Object> gs = values();
        List<Object> ss = new ArrayList<>();
        List<Object> gs2 = new ArrayList<>();
        List<Object> ss2 = new ArrayList<>();
        for (Object v : gs) {
            ss.add(rebuild(v, true));
            gs2.add(rebuild(v, false));
            ss2.add(rebuild(v, true));
        }
        t.ok("the specialised R:JJDO is typed", ss.get(0) instanceof RecordJ2DO);
        t.ok("the specialised Dict node is typed", ss.get(12) instanceof CustomOJ2O2);
        t.ok("the specialised list of Ints is ConsJ", ss.get(23) instanceof ConsJ);
        t.ok("tuples and cells are family members", allFamilies(ss.get(29)) && allFamilies(ss.get(32))
                && allFamilies(gs.get(29)) && allFamilies(gs.get(32)));
        for (int a = 0; a < gs.size(); a++) {
            Object ga = gs.get(a);
            Object sa = ss.get(a);
            String n = "value " + a + " " + Printer.toStringUntyped(ga);
            t.eq(n + ": untyped print", Printer.toStringUntyped(ga), Printer.toStringUntyped(sa));
            t.eq(n + ": hash", ValueHash.hash(ga), ValueHash.hash(sa));
            t.eq(n + ": getTag", Rt.getTag(ga), Rt.getTag(sa));
            if (ga instanceof Shape gsh && sa instanceof Shape ssh) {
                t.eq(n + ": layout key", Shapes.layoutKeyOf(ga), Shapes.layoutKeyOf(sa));
                for (int k = 0; k < gsh.arity(); k++) {
                    t.eq(n + ": kind " + k, gsh.kind(k), ssh.kind(k));
                }
            }
            boolean base = Structural.equal(ga, gs2.get(a));
            t.eq(n + ": spec == spec'", base, Structural.equal(sa, rebuild(ga, true)));
            t.eq(n + ": generic == spec", base, Structural.equal(ga, sa));
            t.eq(n + ": spec == generic", base, Structural.equal(sa, ga));
            // The b side is a second copy, so that no pair is one object (identity decides NaN equality).
            for (int b = 0; b < gs.size(); b++) {
                Object gb = gs2.get(b);
                Object sb = ss2.get(b);
                boolean eq = Structural.equal(ga, gb);
                int o = Integer.signum(Structural.cmp(ga, gb));
                if (eq != Structural.equal(sa, sb) || eq != Structural.equal(ga, sb) || eq != Structural.equal(sa, gb)) {
                    t.ok(n + " vs value " + b + ": equality differs", false);
                }
                if (o != Integer.signum(Structural.cmp(sa, sb)) || o != Integer.signum(Structural.cmp(ga, sb))
                        || o != Integer.signum(Structural.cmp(sa, gb))) {
                    t.ok(n + " vs value " + b + ": compare differs", false);
                }
            }
        }
        t.ok("equality and compare agree over all " + gs.size() * gs.size() + " pairs", true);

        // Typed printer (PrinterTest's hand-written table: 6 List Int, 7 Maybe Int, 8 Maybe (Maybe Int),
        // 9 {bold : Bool, count : Int}, 12 (Float, Char, String), 14 List (Result String Int),
        // 17 List (List Int), 21 a one-Int-field record).
        Object[][] typed = {
            {glist(i(1), i(-2), i(3)), 6L}, {gctor(0, i(-1)), 7L}, {gctor(0, gctor(0, i(1))), 8L},
            {grec(i(42), Boolean.TRUE), 9L}, {gt3(f(2.5), c('z'), str("s p")), 12L},
            {glist(gctor(0, i(1)), gctor(1, str("bad")), gctor(1, Empty.INSTANCE)), 14L},
            {glist(glist(i(1)), Empty.INSTANCE, glist(i(2), i(3))), 17L}, {grec(i(1)), 21L},
        };
        for (Object[] row : typed) {
            long type = (Long) row[1];
            String want = Printer.toStringTyped(row[0], type);
            Object s = rebuild(row[0], true);
            t.eq("typed print of type " + type + " (" + want + ")", want, Printer.toStringTyped(s, type));
            if (s instanceof Shape sh && sh.arity() > 0) {
                t.eq("typed slot print of type " + type, Printer.toStringTypedSlot(row[0], 0, type),
                        Printer.toStringTypedSlot(s, 0, type));
            }
        }
        t.ok("typed record is a registered class", rebuild(grec(i(42), Boolean.TRUE), true) instanceof RecordJO);

        // List operations keep the cells' classes and values.
        Object il = rebuild(glist(i(1), i(2), i(3)), true);
        Object rev = ListOps.reverse(il);
        t.ok("reverse of ConsJ cells is ConsJ cells", rev instanceof ConsJ && ((Cons) rev).headLong() == 3);
        Object app = Rt.listAppend(il, rebuild(glist(i(4)), true));
        t.eq("append", "[1,2,3,4]", Printer.toStringUntyped(app));
        t.ok("append copies typed cells", app instanceof ConsJ);
        t.eq("take", "[1,2]", Printer.toStringUntyped(ListOps.take(2, il)));
        t.ok("take copies typed cells", ListOps.take(2, il) instanceof ConsJ);
        Object cat = ListOps.concat(rebuild(glist(glist(c('a')), glist(c('b'), c('c'))), true));
        t.eq("concat", "['a','b','c']", Printer.toStringUntyped(cat));
        t.ok("concat copies typed cells", cat instanceof ConsC);
        t.eq("length", 3L, ListOps.length(il));

        Shapes.clearRegistry();
        t.ok("after clearing the registry records are generic", Shapes.record(i(1), i(2), f(3.5), str("n")) instanceof GenericRecord);

        smallFamilies(t);
        t.done();
    }

    // --- Fixed record and constructor classes of up to three slots (phase 4, G9) ------------------------

    /** A sample value of slot letter {@code l}, the {@code v}-th of its kind. */
    static Object sample(char l, int v) {
        return switch (l) {
            case 'J' -> i(v * 7L - 3);
            case 'D' -> f(v == 2 ? Double.NaN : v * 1.5 - 0.5);
            case 'C' -> c('a' + v);
            default -> v == 0 ? Boolean.TRUE : v == 1 ? glist(i(v)) : str("s" + v);
        };
    }

    static String rle(String letters) {
        StringBuilder sb = new StringBuilder();
        for (int a = 0; a < letters.length();) {
            int b = a;
            while (b < letters.length() && letters.charAt(b) == letters.charAt(a)) {
                b++;
            }
            sb.append(letters.charAt(a));
            if (b - a >= 2) {
                sb.append(b - a);
            }
            a = b;
        }
        return sb.toString();
    }

    static Class<?> slotType(char l) {
        return switch (l) {
            case 'J' -> long.class;
            case 'D' -> double.class;
            case 'C' -> int.class;
            default -> Object.class;
        };
    }

    /**
     * Every record and constructor layout of 1 to 3 slots (84 + 84): the fixed class
     * eco.runtime.shape.Record/Custom&lt;RLE&gt; has the generated-class member contract (values-and-shapes.md §2.4)
     * and the factory builds it when no program class is registered; it behaves exactly like the generic
     * class (printer, typed printer slot, equality both ways, ordering, hash, getTag, accessors,
     * exceptions); a registered program class of the layout wins over it, for the varargs and for the
     * typed factories, also when the registered handle is not a direct one; the typed tuple factories
     * build what the varargs factory builds.
     */
    static void smallFamilies(T t) throws Throwable {
        Shapes.clearRegistry();
        String letters = "OJDC";
        int layouts = 0;
        for (boolean rec : new boolean[] {true, false}) {
            for (int n = 1; n <= 3; n++) {
                int count = 1 << (2 * n);
                for (int code = 0; code < count; code++) {
                    StringBuilder lb = new StringBuilder();
                    for (int k = n - 1; k >= 0; k--) {
                        lb.append(letters.charAt((code >> (2 * k)) & 3));
                    }
                    String l = lb.toString();
                    smallLayout(t, rec, l);
                    layouts++;
                }
            }
        }
        t.eq("fixed layouts checked", 168, layouts);

        // State 1 (a program compiled before the fixed classes registers its own small classes): the
        // registered class wins for the varargs and the typed factories.
        register("C:J", CustomJ.class);
        register("R:JO", RecordJO.class);
        register("C:O", CustomO.class);
        t.ok("registered C:J wins (varargs)", Shapes.custom(0, i(5)) instanceof CustomJ);
        t.ok("registered C:J wins (customJ)", Shapes.customJ(0, 5) instanceof CustomJ cj && cj.f0 == 5 && cj.tag == 0);
        t.ok("registered C:J wins (customOfSlot)", Shapes.customOfSlot(3, Shapes.tuple2JJ(1, 9), 1) instanceof CustomJ cj2
                && cj2.f0 == 9 && cj2.tag == 3);
        t.ok("registered R:JO wins (recordJO)", Shapes.recordJO(4, str("x")) instanceof RecordJO rj && rj.f0 == 4 && EStrs.equal(rj.f1, str("x")));
        t.ok("registered R:JO wins (varargs)", Shapes.record(i(4), str("x")) instanceof RecordJO);
        t.ok("unregistered C:D is still fixed", Shapes.customD(0, 2.5) instanceof eco.runtime.shape.CustomD);
        t.ok("unregistered R:JJ is still fixed", Shapes.recordJJ(1, 2) instanceof eco.runtime.shape.RecordJ2);
        t.ok("unregistered C:OJ is still fixed", Shapes.custom(1, str("e"), i(2)) instanceof eco.runtime.shape.CustomOJ);
        t.ok("registered and fixed instances are equal", Structural.equal(Shapes.customJ(0, 5), new eco.runtime.shape.CustomJ(0, 5))
                && ValueHash.hash(Shapes.customJ(0, 5)) == ValueHash.hash(new eco.runtime.shape.CustomJ(0, 5)));
        // A registration through a handle that is not a direct method handle: the typed factory boxes
        // through create, and still builds the registered class.
        MethodHandle direct = MethodHandles.publicLookup().findStatic(CustomJ.class, "create",
                MethodType.methodType(Object.class, int.class, Object[].class));
        Shapes.register("C:J", MethodHandles.filterReturnValue(direct, MethodHandles.identity(Object.class)));
        t.ok("indirect registration: customJ", Shapes.customJ(2, -7) instanceof CustomJ cj3 && cj3.f0 == -7 && cj3.tag == 2);
        // Wider typed factories use the registered class's typed constructor, else the runtime's fixed class
        // of that kernel layout (gen_shapes.py KERNEL_LAYOUTS), which behaves as the generic class.
        Object[][] kernelLayouts = {
            {Shapes.recordJJOO(1, 2, str("m"), Empty.INSTANCE), grec(i(1), i(2), str("m"), Empty.INSTANCE), "eco.runtime.shape.RecordJ2O2"},
            {Shapes.recordJOOO(200, str("h"), str("t"), str("u")), grec(i(200), str("h"), str("t"), str("u")), "eco.runtime.shape.RecordJO3"},
            {Shapes.customJJOO(0, 1, 2, str("m"), Empty.INSTANCE), gctor(0, i(1), i(2), str("m"), Empty.INSTANCE), "eco.runtime.shape.CustomJ2O2"},
        };
        for (Object[] kl : kernelLayouts) {
            Shape fx = (Shape) kl[0];
            Shape gn = (Shape) kl[1];
            boolean same = fx.getClass().getName().equals(kl[2]) && Shapes.layoutKeyOf(fx).equals(Shapes.layoutKeyOf(gn))
                    && Structural.equal(fx, gn) && Structural.equal(gn, fx) && ValueHash.hash(fx) == ValueHash.hash(gn)
                    && Printer.toStringUntyped(fx).equals(Printer.toStringUntyped(gn)) && fx.getLong(0) == gn.getLong(0);
            t.ok("kernel layout " + kl[2] + " unregistered is the fixed class, as the generic one", same);
            t.throwsA(kl[2] + " getDouble", ClassCastException.class, () -> fx.getDouble(0));
            t.throwsA(kl[2] + " get out of range", IndexOutOfBoundsException.class, () -> fx.get(4));
        }
        register("R:JJDO", RecordJ2DO.class);
        Shapes.clearRegistry();
        t.ok("after clearing, customJ is fixed again", Shapes.customJ(0, 5) instanceof eco.runtime.shape.CustomJ);

        // Typed tuple factories.
        Object[][] tuples = {
            {Shapes.tuple2JJ(1, -2), Families.tuple2(i(1), i(-2))},
            {Shapes.tuple2JD(1, 2.5), Families.tuple2(i(1), f(2.5))},
            {Shapes.tuple2JO(1, str("x")), Families.tuple2(i(1), str("x"))},
            {Shapes.tuple2OJ(str("x"), 3), Families.tuple2(str("x"), i(3))},
            {Shapes.tuple2OD(str("x"), -0.0), Families.tuple2(str("x"), f(-0.0))},
            {Shapes.tuple2CO(0x1F600, str("r")), Families.tuple2(c(0x1F600), str("r"))},
            {Shapes.tuple3JJJ(1, 2, 3), Families.tuple3(i(1), i(2), i(3))},
        };
        for (Object[] p : tuples) {
            t.ok("typed tuple " + Printer.toStringUntyped(p[1]), p[0].getClass() == p[1].getClass()
                    && Structural.equal(p[0], p[1]) && Printer.toStringUntyped(p[0]).equals(Printer.toStringUntyped(p[1])));
        }
    }

    static void smallLayout(T t, boolean rec, String l) throws Throwable {
        int n = l.length();
        String key = (rec ? "R:" : "C:") + l;
        String name = "eco.runtime.shape." + (rec ? "Record" : "Custom") + rle(l);
        Class<?> cls = Class.forName(name);
        // The member contract of a generated class (values-and-shapes.md §2.4). A record class is final; a constructor
        // class is not (JVM phase 5 H10: a program's hash-slotted eco/program/shapes/Custom<RLE>$H extends it).
        boolean contract = java.lang.reflect.Modifier.isFinal(cls.getModifiers()) == rec
                && java.lang.reflect.Modifier.isPublic(cls.getModifiers())
                && cls.getSuperclass() == (rec ? Record.class : Custom.class);
        Class<?>[] params = new Class<?>[n + (rec ? 0 : 1)];
        if (!rec) {
            params[0] = int.class;
        }
        for (int k = 0; k < n; k++) {
            java.lang.reflect.Field fld = cls.getField("f" + k);
            contract &= fld.getType() == slotType(l.charAt(k))
                    && java.lang.reflect.Modifier.isFinal(fld.getModifiers());
            params[k + (rec ? 0 : 1)] = slotType(l.charAt(k));
        }
        contract &= cls.getFields().length == n + (rec ? 0 : 1); // a constructor also has the base's tag
        contract &= java.lang.reflect.Modifier.isPublic(cls.getConstructor(params).getModifiers());
        java.lang.reflect.Method create = rec ? cls.getMethod("create", Object[].class)
                : cls.getMethod("create", int.class, Object[].class);
        contract &= java.lang.reflect.Modifier.isStatic(create.getModifiers()) && create.getReturnType() == Object.class;
        t.ok(key + ": the generated-class member contract", contract);

        for (int v = 0; v < 3; v++) {
            // Fresh boxes for every copy: identity decides NaN equality, so no two copies share one.
            int tag = 5 + v;
            int vv = v;
            Shape fixed = (Shape) (rec ? Shapes.record(fresh(l, vv)) : Shapes.custom(tag, fresh(l, vv)));
            Shape fixed2 = (Shape) (rec ? Shapes.record(fresh(l, vv)) : Shapes.custom(tag, fresh(l, vv)));
            Shape generic = (Shape) grecOrCtor(rec, tag, fresh(l, v));
            Shape created = (Shape) (rec ? create.invoke(null, (Object) fresh(l, v))
                    : create.invoke(null, tag, fresh(l, v)));
            Object otherFixed = rec ? Shapes.record(fresh(l, (v + 1) % 3)) : Shapes.custom(tag, fresh(l, (v + 1) % 3));
            Object otherGeneric = grecOrCtor(rec, tag, fresh(l, (v + 1) % 3));
            Object[] boxed = fresh(l, v);
            String w = key + " #" + v;
            boolean ok = fixed.getClass() == cls && created.getClass() == cls
                    && Shapes.layoutKeyOf(fixed).equals(key) && fixed.arity() == n;
            for (int k = 0; k < n; k++) {
                char x = l.charAt(k);
                ok &= fixed.kind(k) == generic.kind(k) && Structural.equal(fixed.get(k), generic.get(k)) == (x != 'D' || vv != 2)
                        && Printer.toStringUntyped(fixed.get(k)).equals(Printer.toStringUntyped(created.get(k)));
                ok &= x != 'J' || fixed.getLong(k) == generic.getLong(k);
                ok &= x != 'D' || Double.compare(fixed.getDouble(k), generic.getDouble(k)) == 0;
                ok &= x != 'C' || fixed.getChar(k) == generic.getChar(k);
                final int kk = k;
                if (x != 'J') {
                    t.throwsA(w + " getLong(" + k + ")", ClassCastException.class, () -> fixed.getLong(kk));
                }
                if (x != 'D') {
                    t.throwsA(w + " getDouble(" + k + ")", ClassCastException.class, () -> fixed.getDouble(kk));
                }
                if (x != 'C') {
                    t.throwsA(w + " getChar(" + k + ")", ClassCastException.class, () -> fixed.getChar(kk));
                }
            }
            t.ok(w + ": accessors as the generic class", ok);
            t.throwsA(w + " get out of range", IndexOutOfBoundsException.class, () -> fixed.get(n));
            t.throwsA(w + " kind out of range", IndexOutOfBoundsException.class, () -> fixed.kind(-1));
            t.throwsA(w + " getLong out of range", IndexOutOfBoundsException.class, () -> fixed.getLong(n + 1));
            t.throwsA(w + " getDouble out of range", IndexOutOfBoundsException.class, () -> fixed.getDouble(n));
            t.throwsA(w + " getChar out of range", IndexOutOfBoundsException.class, () -> fixed.getChar(-2));
            t.eq(w + ": print", Printer.toStringUntyped(generic), Printer.toStringUntyped(fixed));
            t.eq(w + ": hash", ValueHash.hash(generic), ValueHash.hash(fixed));
            t.eq(w + ": getTag", Rt.getTag(generic), Rt.getTag(fixed));
            boolean self = Structural.equal(generic, grecOrCtor(rec, tag, boxed));
            t.ok(w + ": equality", Structural.equal(fixed, fixed2) == self && Structural.equal(fixed, generic) == self
                    && Structural.equal(generic, fixed) == self);
            t.ok(w + ": inequality and order", Structural.equal(fixed, otherFixed) == Structural.equal(generic, otherGeneric)
                    && Structural.equal(fixed, otherGeneric) == Structural.equal(generic, otherGeneric)
                    && Integer.signum(Structural.cmp(fixed, otherFixed)) == Integer.signum(Structural.cmp(generic, otherGeneric))
                    && Integer.signum(Structural.cmp(otherGeneric, fixed)) == Integer.signum(Structural.cmp(otherGeneric, generic)));
            if (!rec) {
                // The typed slot copy builds the class of the slot's kind.
                for (int k = 0; k < n; k++) {
                    Custom one = Shapes.customOfSlot(1, fixed, k);
                    t.ok(w + ": customOfSlot " + k, Shapes.layoutKeyOf(one).equals("C:" + l.charAt(k))
                            && Printer.toStringUntyped(one.get(0)).equals(Printer.toStringUntyped(fixed.get(k))) && one.tag == 1);
                }
            }
        }
    }

    static Object grecOrCtor(boolean rec, int tag, Object[] boxed) {
        return rec ? grec(boxed) : gctor(tag, boxed);
    }

    /** New boxed sample slots of layout {@code l}, the {@code v}-th of each kind. */
    static Object[] fresh(String l, int v) {
        Object[] out = new Object[l.length()];
        for (int k = 0; k < out.length; k++) {
            out[k] = sample(l.charAt(k), v);
        }
        return out;
    }

    /** PrinterTest's hand-written type table (runtime.PrinterTest.HAND, package-private). */
    static Object handTable() throws ReflectiveOperationException {
        java.lang.reflect.Field fld = Class.forName("runtime.PrinterTest").getDeclaredField("HAND");
        fld.setAccessible(true);
        return fld.get(null);
    }
}
