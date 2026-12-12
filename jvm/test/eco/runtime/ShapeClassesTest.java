package eco.runtime;

import eco.kernel.eco.ValueHash;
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
 * The shape hierarchy (sub-plan jvm-phase3-07; design_docs/jvm-backend/shapes.md): the fixed families,
 * the registry and factory with hand-written classes that follow the generated-class contract
 * (jvm/test/eco/program/shapes/support), and the generic walkers over both representations. Every value
 * is built twice, generic (GenericRecord/GenericCustom; tuples and list cells are always the fixed
 * families since sub-plan 08's flip) and specialised (registered classes and families), and the
 * printers (untyped and typed), equality (generic vs specialised in both directions too), ordering,
 * the value hash, getTag and the list operations must not tell them apart.
 */
public final class ShapeClassesTest {
    private ShapeClassesTest() {}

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
        vs.add(grec(i(1), i(2), f(3.5), "name"));                      // R:JJDO
        vs.add(grec(i(1), i(2), f(-0.0), "name"));
        vs.add(grec(i(1), i(2), f(nan), glist(i(1))));
        vs.add(grec(f(0.5), c('x'), Boolean.TRUE, Empty.INSTANCE));    // R:DCOO
        vs.add(grec(i(42), Boolean.TRUE));                             // R:JO
        vs.add(grec(i(7)));                                            // R:J
        vs.add(gctor(0, i(5)));                                        // C:J (Just 5)
        vs.add(gctor(0, i(-5)));
        vs.add(gctor(1, "bad"));                                       // C:O
        vs.add(gctor(3, glist(c('a')), c(0x1F600), f(2.25)));          // C:OCD
        vs.add(gctor(2, "a", "b"));                                    // C:OO
        vs.add(gctor(4, i(1), i(2)));                                  // C:JJ (not registered: generic)
        vs.add(gnode(i(2), i(20), gnode(i(1), i(10), NullCons.of(1), NullCons.of(1)),
                gnode(i(3), i(30), NullCons.of(1), NullCons.of(1))));  // Dict Int Int: C:OJJOO
        vs.add(gnode(i(1), i(10), NullCons.of(1), gnode(i(2), i(20), NullCons.of(1), gnode(i(3), i(30),
                NullCons.of(1), NullCons.of(1)))));                    // same Dict, other shape
        vs.add(gt2(i(1), "x"));
        vs.add(gt2(i(1), i(2)));
        vs.add(gt2(f(nan), i(1)));
        vs.add(gt2(c('a'), f(1.0)));
        vs.add(gt2("x", glist("y")));
        vs.add(gt3(f(2.5), c('z'), "s p"));
        vs.add(gt3(i(1), i(2), i(3)));
        vs.add(gt3(i(1), i(2), i(4)));
        vs.add(gt3(c(0xD800), f(-1.5), Boolean.FALSE));
        vs.add(glist(i(1), i(-2), i(3)));
        vs.add(glist(i(1), i(-2)));
        vs.add(glist(f(1.0), f(nan), f(0.0)));
        vs.add(glist(c('a'), c('b')));
        vs.add(glist("a", "b"));
        vs.add(glist(glist(i(1)), Empty.INSTANCE, glist(i(2), i(3))));
        vs.add(glist(gt2(i(0), Empty.INSTANCE), gt2(i(0), glist(i(1)))));
        vs.add(glist(gctor(0, i(1)), gctor(1, "bad"), gctor(1, Empty.INSTANCE)));
        vs.add(gctor(0, (Object) new Object[] {i(1), c('c'), gt2(i(1), f(2.0))}));
        vs.add(grec(i(1), i(2), f(3.5), gctor(0, gt3(i(1), c('q'), glist(f(0.25))))));
        return vs;
    }

    // --- the test ------------------------------------------------------------------------------------------

    static void body() throws Throwable {
        T t = T.start("ShapeClassesTest");
        Shapes.clearRegistry();

        // Factory defaults.
        Object pair = Shapes.tuple2(i(1), "x");
        t.ok("tuple2 class", pair instanceof Tuple2JO);
        Object triple = Shapes.tuple3(f(1), c('c'), "x");
        t.ok("tuple3 class", triple instanceof Tuple3DCO);
        t.ok("cons(Object) class", Shapes.cons(i(1), Empty.INSTANCE) instanceof ConsJ);
        t.ok("cons(long) class", Shapes.cons(1L, Empty.INSTANCE) instanceof ConsJ);
        t.ok("cons(double) class", Shapes.cons(1.0, Empty.INSTANCE) instanceof ConsD);
        t.ok("consChar class", Shapes.consChar('c', Empty.INSTANCE) instanceof ConsC);
        t.ok("cons of a String is ConsO", Shapes.cons("s", Empty.INSTANCE) instanceof ConsO);
        t.ok("unregistered record is generic", Shapes.record(i(1), i(2), f(3.5), "n") instanceof GenericRecord);
        t.ok("unregistered custom is generic", Shapes.custom(0, i(5)) instanceof GenericCustom);
        t.eq("empty record is Empty", Empty.INSTANCE, Shapes.record());

        // The family members hold their slots typed.
        t.ok("ConsJ typed head", ((ConsJ) Families.cons(i(7), Empty.INSTANCE)).head == 7);
        t.ok("Tuple2JO typed a", ((Tuple2JO) Families.tuple2(i(7), "s")).a == 7);
        Record gr = (Record) Shapes.record(i(1), "x");
        t.ok("GenericRecord holds its fields", gr instanceof GenericRecord g0 && g0.fields.length == 2);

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

        Object r = Shapes.record(i(1), i(2), f(3.5), "n");
        t.ok("registered record class", r instanceof RecordJ2DO);
        RecordJ2DO rr = (RecordJ2DO) r;
        t.ok("typed fields", rr.f0 == 1 && rr.f1 == 2 && rr.f2 == 3.5 && rr.f3.equals("n"));
        Custom just = Shapes.custom(0, i(5));
        t.ok("registered custom class", just instanceof CustomJ && ((CustomJ) just).f0 == 5 && just.tag == 0);
        t.ok("tag from base", Shapes.custom(9, i(5)).tag() == 9 && Rt.getTag(Shapes.custom(9, i(5))) == 9);
        t.ok("same layout, other tag: same class", Shapes.custom(1, "x", "y") instanceof CustomO2
                && Shapes.custom(0xFFFB, "x", "y").tag() == 0xFFFB);
        Object[] wide40 = new Object[40];
        for (int k = 0; k < 40; k++) {
            wide40[k] = k < 32 ? i(k) : "s" + k;
        }
        t.ok("40-slot layout through the String-keyed table", Shapes.record(wide40) instanceof RecordJ32O8);
        wide40[0] = "not an Int";
        t.ok("40-slot layout of other kinds falls back", Shapes.record(wide40) instanceof GenericRecord);
        Object[] wide1100 = new Object[1100];
        for (int k = 0; k < 1100; k++) {
            wide1100[k] = i(k);
        }
        Object w = Shapes.record(wide1100);
        t.ok("1,100-slot record is generic", w instanceof GenericRecord && ((Record) w).getLong(1099) == 1099);
        Object wc = Shapes.custom(3, wide1100);
        t.ok("1,100-slot custom is generic", wc instanceof GenericCustom && ((Custom) wc).kind(5) == Shapes.KIND_INT);
        t.ok("other layout falls back", Shapes.custom(4, i(1), i(2)) instanceof GenericCustom);
        t.ok("Bool slot is boxed", Shapes.record(i(1), Boolean.TRUE) instanceof RecordJO);

        // Accessor contract on typed vs generic instances.
        Record g = new GenericRecord(new Object[] {i(1), i(2), f(3.5), "n"});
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
            {grec(i(42), Boolean.TRUE), 9L}, {gt3(f(2.5), c('z'), "s p"), 12L},
            {glist(gctor(0, i(1)), gctor(1, "bad"), gctor(1, Empty.INSTANCE)), 14L},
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
        t.ok("after clearing the registry records are generic", Shapes.record(i(1), i(2), f(3.5), "n") instanceof GenericRecord);
        t.done();
    }

    /** PrinterTest's hand-written type table (runtime.PrinterTest.HAND, package-private). */
    static Object handTable() throws ReflectiveOperationException {
        java.lang.reflect.Field fld = Class.forName("runtime.PrinterTest").getDeclaredField("HAND");
        fld.setAccessible(true);
        return fld.get(null);
    }
}
