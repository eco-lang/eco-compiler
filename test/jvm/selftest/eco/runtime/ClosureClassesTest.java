package eco.runtime;

import eco.program.fn.support.Add3;
import eco.program.fn.support.Add3_p1;
import eco.program.fn.support.AddK;
import eco.program.fn.support.Adder;
import eco.program.fn.support.CapsJ;
import eco.program.fn.support.CapsO;
import eco.program.fn.support.Depth;
import eco.program.fn.support.Fact;
import eco.program.fn.support.Fn;
import eco.program.fn.support.IsEven;
import eco.program.fn.support.IsOdd;
import eco.program.fn.support.Mix5;
import eco.program.fn.support.Prog;
import eco.program.fn.support.ReadU32;
import eco.program.fn.support.ReadU8;
import eco.program.fn.support.Scale;
import eco.program.fn.support.Step;
import eco.program.fn.support.Sum2047;
import eco.program.fn.support.Sum300;
import eco.program.fn.support.Upper;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import runtime.support.T;

/**
 * The closure classes (plans/jvm-phase4-02-closure-runtime.md; design_docs/jvm-backend/closures-and-calls.md):
 * hand-written classes that follow the generated-class contract (test/jvm/selftest/eco/program/fn/support),
 * kernel closures, the generic {@link Pap} and a typed PAP class. Every entry (the boxed {@code call1..call4}, the runtime's typed entries and
 * the program's own) is called on every kind of closure with every argument kind, and each answer must
 * be the generic apply's ({@link Closure#apply} on the boxed arguments, the result converted by the
 * entry's result kind), down to the class of the exception for a mismatch. Then the specific behaviours:
 * stages, under- and over-application, flattening, held values, groups, self capture, wide arities,
 * the canonical-kind defect, the guarded program-entry call site, identity, printing and recursion
 * depth.
 */
public final class ClosureClassesTest {
    private ClosureClassesTest() {}

    private static final long J = 7;
    private static final double D = 2.5;
    private static final int C = 'x';
    private static final Object O = Long.valueOf(5);

    public static void main(String[] args) throws Throwable {
        T t = T.start("ClosureClassesTest");
        entries(t);
        typed(t);
        stages(t);
        partial(t);
        groupsAndSelf(t);
        wide(t);
        defects(t);
        programEntries(t);
        identity(t);
        resultKinds(t);
        depth(t);
        t.done();
    }

    // --- Every entry on every kind of closure against the generic apply ---------------------------------

    /** One closure of every kind, by name. */
    static Map<String, Closure> zoo() {
        Map<String, Closure> z = new LinkedHashMap<>();
        z.put("AddK", new AddK(10));
        z.put("Add3", Add3.INSTANCE);
        z.put("Add3_p1", new Add3_p1(1));
        z.put("Adder", Adder.INSTANCE);
        z.put("Fact", new Fact());
        IsEven even = new IsEven();
        IsOdd odd = new IsOdd();
        even.c0 = odd;
        odd.c0 = even;
        z.put("IsEven", even);
        z.put("IsOdd", odd);
        z.put("Scale", new Scale(0.5));
        z.put("Upper", Upper.INSTANCE);
        z.put("Step", new Step(","));
        z.put("Mix5", Mix5.INSTANCE);
        z.put("ReadU8", ReadU8.INSTANCE);
        z.put("ReadU32", ReadU32.INSTANCE);
        z.put("Sum300", new Sum300());
        z.put("Sum2047", new Sum2047(new Object[] {1L, 2L, 3L}));
        z.put("ofFn1", Closure.ofFn1(x -> x));
        z.put("ofFn2", Closure.ofFn2((x, y) -> Rt.boxInt((Long) x - (Long) y)));
        z.put("Of3", new Closure.Of3() {
            @Override
            public Object call3(Object a, Object b, Object c) {
                return Rt.boxInt((Long) a * 100 + (Long) b * 10 + (Long) c);
            }
        });
        z.put("Of4", new Closure.Of4() {
            @Override
            public Object call4(Object a, Object b, Object c, Object d) {
                return Rt.boxInt((Long) a + (Long) b + (Long) c + (Long) d);
            }
        });
        Closure inc = Closure.ofFn1(x -> Rt.boxInt((Long) x + 1));
        z.put("compose", Closure.compose(inc, inc));
        z.put("Pap(Add3,1)", (Closure) Add3.INSTANCE.call1(1L));
        z.put("Pap(Add3,1,2)", (Closure) Add3.INSTANCE.call2(1L, 2L));
        z.put("Pap(Mix5,2)", (Closure) Mix5.INSTANCE.call2(1L, 2.5));
        z.put("Pap(Add3_p1,2)", (Closure) new Add3_p1(1).call1(2L));
        z.put("Pap(Of4,1)", (Closure) z.get("Of4").call1(1L));
        z.put("Pap(ReadU32,1)", (Closure) ReadU32.INSTANCE.call1(Boolean.TRUE));
        return z;
    }

    /** The raw argument of kind {@code k}. */
    static Object raw(char k) {
        return switch (k) {
            case 'J' -> J;
            case 'D' -> D;
            case 'C' -> C;
            default -> O;
        };
    }

    static Object box(char k, Object raw) {
        return switch (k) {
            case 'J' -> Rt.boxInt((Long) raw);
            case 'D' -> Rt.boxFloat((Double) raw);
            case 'C' -> Rt.boxChar((Integer) raw);
            default -> raw;
        };
    }

    /** What an entry of result kind {@code k} makes of a boxed result: the generic apply's conversion. */
    static Object convert(char k, Object r) {
        return switch (k) {
            case 'J' -> Closure.resultJ(r);
            case 'D' -> Closure.resultD(r);
            case 'C' -> Closure.resultC(r);
            default -> r;
        };
    }

    /** The outcome of a call: its value, or the class of what it threw. */
    record Outcome(Object value, Class<?> thrown) {
        boolean same(Outcome o) {
            if (thrown != null || o.thrown != null) {
                return thrown == o.thrown;
            }
            if (value instanceof Closure a && o.value instanceof Closure b) {
                // Fresh partial applications: the same kind of closure with the same arity.
                return a.getClass() == b.getClass() && a.arity == b.arity;
            }
            return Objects.equals(value, o.value);
        }

        @Override
        public String toString() {
            return thrown != null ? "threw " + thrown.getSimpleName() : String.valueOf(value);
        }
    }

    interface Call {
        Object run() throws Throwable;
    }

    static Outcome outcome(Call c) {
        try {
            return new Outcome(c.run(), null);
        } catch (InvocationTargetException e) {
            return new Outcome(null, e.getCause().getClass());
        } catch (Throwable e) {
            return new Outcome(null, e.getClass());
        }
    }

    /** The signature of a typed entry method, e.g. {@code JO_D}. */
    static String sig(Method m) {
        return m.getName().substring("call_".length());
    }

    static void entries(T t) {
        List<Method> typed = new ArrayList<>();
        for (Method m : Closure.class.getDeclaredMethods()) {
            if (m.getName().startsWith("call_") && Modifier.isPublic(m.getModifiers())) {
                typed.add(m);
            }
        }
        t.eq("the runtime declares exactly TYPED_ENTRIES", Closure.TYPED_ENTRIES.stream().sorted().toList(),
                typed.stream().map(ClosureClassesTest::sig).sorted().toList());
        List<Method> program = new ArrayList<>();
        for (Method m : Fn.class.getDeclaredMethods()) {
            if (m.getName().startsWith("call_") && !Modifier.isStatic(m.getModifiers())) {
                program.add(m);
            }
        }
        t.eq("the program adds two entries", 2, program.size());
        int calls = 0;
        int mismatches = 0;
        for (Map.Entry<String, Closure> e : zoo().entrySet()) {
            Closure f = e.getValue();
            // Boxed entries, one to four arguments of every kind.
            for (int n = 1; n <= 4; n++) {
                for (char k : "OJDC".toCharArray()) {
                    Object[] a = new Object[n];
                    Arrays.fill(a, box(k, raw(k)));
                    Outcome want = outcome(() -> Closure.apply(f, a));
                    Outcome got = outcome(() -> switch (a.length) {
                        case 1 -> f.call1(a[0]);
                        case 2 -> f.call2(a[0], a[1]);
                        case 3 -> f.call3(a[0], a[1], a[2]);
                        default -> f.call4(a[0], a[1], a[2], a[3]);
                    });
                    calls++;
                    if (!want.same(got)) {
                        mismatches++;
                        System.out.println("  " + e.getKey() + ".call" + n + "(" + k + "): " + got + ", generic " + want);
                    }
                }
            }
            // Typed entries: the runtime's on every closure, the program's on program closures.
            List<Method> ms = new ArrayList<>(typed);
            if (f instanceof Fn) {
                ms.addAll(program);
            }
            for (Method m : ms) {
                String s = sig(m);
                String ps = s.substring(0, s.indexOf('_'));
                char rk = s.charAt(s.length() - 1);
                Object[] rawArgs = new Object[ps.length()];
                Object[] boxed = new Object[ps.length()];
                for (int i = 0; i < ps.length(); i++) {
                    rawArgs[i] = raw(ps.charAt(i));
                    boxed[i] = box(ps.charAt(i), rawArgs[i]);
                }
                Outcome want = outcome(() -> convert(rk, Closure.apply(f, boxed)));
                Outcome got = outcome(() -> m.invoke(f, rawArgs));
                calls++;
                if (!want.same(got)) {
                    mismatches++;
                    System.out.println("  " + e.getKey() + ".call_" + s + ": " + got + ", generic " + want);
                }
            }
        }
        t.ok("every entry on every closure answers as the generic apply (" + calls + " calls)", mismatches == 0);
        t.ok("enough calls", calls > 1500);
    }

    // --- Typed entries with the right kinds ------------------------------------------------------------

    static void typed(T t) {
        t.eq("AddK call_J_J", 15L, new AddK(10).call_J_J(5));
        t.eq("AddK call1", 15L, new AddK(10).call1(5L));
        t.eq("Scale call_J_D", 2.0, new Scale(0.5).call_J_D(4));
        t.eq("Scale call_J_O boxes the Float", 2.0, new Scale(0.5).call_J_O(4));
        t.eq("Upper call_C_C", (int) 'Q', Upper.INSTANCE.call_C_C('q'));
        t.eq("Upper call_C_O", ElmChar.of('Q'), Upper.INSTANCE.call_C_O('q'));
        t.eq("Upper call_O_C", (int) 'Q', Upper.INSTANCE.call_O_C(ElmChar.of('q')));
        t.eq("Step call_CO_O", "ab,c", new Step(",").call_CO_O('c', "ab"));
        t.eq("Add3 call_JJJ_J (program entry)", 123L, Add3.INSTANCE.call_JJJ_J(1, 2, 3));
        t.eq("Add3_p1 call_JJ_J", 123L, new Add3_p1(1).call_JJ_J(2, 3));
        t.eq("Mix5 sat", 1 + 2.5 + 'x' + 3 + 5.0, Closure.apply(Mix5.INSTANCE, new Object[] {1L, 2.5, ElmChar.of('x'), "abc", 5L}));
        Object bytes = eco.kernel.elm.bytes.ElmBytes.wrap(new byte[] {1, 2, 3, 4, 5});
        t.eq("ReadU8 call_OJ_O (kernel target)", "(2,2)", Printer.toStringUntyped(ReadU8.INSTANCE.call_OJ_O(bytes, 1)));
        Object be = ReadU32.INSTANCE.call_OOJ_O(Boolean.FALSE, bytes, 1);
        t.eq("ReadU32 call_OOJ_O (kernel target, flattened arity 3)", "(5," + 0x02030405L + ")", Printer.toStringUntyped(be));
        Object curried = ReadU32.INSTANCE.call1(Boolean.FALSE);
        t.eq("kernel target partially applied, then saturated", Printer.toStringUntyped(be),
                Printer.toStringUntyped(((Closure) curried).call_OJ_O(bytes, 1)));
    }

    // --- Stages and over-application ---------------------------------------------------------------------

    static void stages(T t) {
        t.eq("over-application through call2", 7L, Adder.INSTANCE.call2(3L, 4L));
        t.eq("over-application through call_JJ_J", 7L, Adder.INSTANCE.call_JJ_J(3, 4));
        t.eq("over-application through apply", 7L, Closure.apply(Adder.INSTANCE, new Object[] {3L, 4L}));
        t.throwsA("over-applying a non-function result", ClassCastException.class, () -> Adder.INSTANCE.call3(3L, 4L, 5L));
        // A closure returning itself, applied to many arguments: a loop, not a recursion per stage.
        Closure[] self = new Closure[1];
        self[0] = new Closure.Of1() {
            @Override
            public Object call1(Object a) {
                return self[0];
            }
        };
        Object[] many = new Object[100_000];
        Arrays.fill(many, 0L);
        t.ok("long over-application chain", Closure.apply(self[0], many) == self[0]);
        t.ok("call4 over four stages", self[0].call4(1L, 2L, 3L, 4L) == self[0]);
        // Stage arity 2 returning stage arity 2.
        Closure two = new Closure.Of2() {
            @Override
            public Object call2(Object a, Object b) {
                long ab = (Long) a * 10 + (Long) b;
                return Closure.ofFn2((c, d) -> ab * 100 + (Long) c * 10 + (Long) d);
            }
        };
        t.eq("call4 over two stages of two", 1234L, two.call4(1L, 2L, 3L, 4L));
        t.eq("call3 stops inside the second stage", 1, ((Closure) two.call3(1L, 2L, 3L)).arity);
        t.eq("apply over two stages", 1234L, Closure.apply(two, new Object[] {1L, 2L, 3L, 4L}));
        t.ok("apply of nothing is the closure", Closure.apply(two, new Object[0]) == two);
        t.eq("the stage arity", 2, two.arity);
    }

    // --- Partial application ---------------------------------------------------------------------------

    static void partial(T t) {
        Object p = Add3.INSTANCE.call1(1L);
        t.ok("under-application through call1 gives a Pap", p instanceof Pap);
        Pap pap = (Pap) p;
        t.eq("its arity", 2, pap.arity);
        t.eq("saturated through call2", 123L, pap.call2(2L, 3L));
        t.eq("saturated through call_JJ_J", 123L, pap.call_JJ_J(2, 3));
        t.eq("the typed PAP gives the same", pap.call_JJ_J(2, 3), new Add3_p1(1).call_JJ_J(2, 3));
        Object pp = pap.call1(2L);
        t.ok("a Pap of a Pap is flattened", pp instanceof Pap q && q.fn == Add3.INSTANCE && q.held.length == 2);
        t.eq("and saturates", 123L, ((Closure) pp).call_J_J(3));
        t.eq("the original is not changed", 2, pap.arity);
        t.eq("held values", 2, ((Closure) pp).heldCount());
        t.eq("held value 1", 2L, ((Closure) pp).heldValue(1));
        Closure overTyped = (Closure) new Add3_p1(1).call1(2L);
        t.eq("a Pap over a typed PAP: held count", 2, overTyped.heldCount());
        t.eq("its first held value comes from the typed PAP", 1L, overTyped.heldValue(0));
        t.eq("its second from the Pap", 2L, overTyped.heldValue(1));
        t.eq("a closure holds nothing", 0, new AddK(1).heldCount());
        t.throwsA("heldValue out of range", IndexOutOfBoundsException.class, () -> new AddK(1).heldValue(0));
        t.eq("under-application through apply", 123L, Closure.apply(Closure.apply(Add3.INSTANCE, new Object[] {1L, 2L}), new Object[] {3L}));
        t.eq("one argument at a time", 123L, ((Closure) ((Closure) Add3.INSTANCE.call1(1L)).call1(2L)).call1(3L));
        t.eq("Pap over Of4 saturates through call3", 10L, ((Closure) zoo().get("Of4").call1(1L)).call3(2L, 3L, 4L));
        t.throwsA("Pap.of rejects a saturating count", IllegalArgumentException.class, () -> Pap.of(Add3.INSTANCE, new Object[3]));
        Closure two = (Closure) Add3.INSTANCE.call2(1L, 2L);
        t.eq("a Pap holding two forwards call_J_J to the typed tail", 123L, two.call_J_J(3L));
        t.eq("a Pap holding two: call_J_O through the base tail", 123L, two.call_J_O(3L));
        t.eq("a Pap over Of4 holding three: call_J_J through the base tail", 10L,
                ((Closure) zoo().get("Of4").call3(1L, 2L, 3L)).call_J_J(4L));
        t.eq("the typed tail directly", 456L, Add3.INSTANCE.sat_J_J(new Object[] {4L, 5L}, 6L));
        Closure one = (Closure) Add3.INSTANCE.call1(1L);
        t.eq("a Pap holding one forwards call_JJ_J to the two-raw typed tail", 123L, one.call_JJ_J(2L, 3L));
        t.eq("a Pap: boxed Ints given as O go as J (MONO_028)", 123L, one.call_OO_J(2L, 3L));
        t.eq("a Pap: call_JJ_O through the base tail", 123L, one.call_JJ_O(2L, 3L));
        t.eq("a Pap over Of4 holding two: call_JJ_J through the base tail", 10L,
                ((Closure) zoo().get("Of4").call2(1L, 2L)).call_JJ_J(3L, 4L));
    }

    // --- Self capture and groups -------------------------------------------------------------------------

    static void groupsAndSelf(T t) {
        t.eq("self capture is this", 120L, new Fact().call_J_J(5));
        t.eq("self capture through the boxed entry", 120L, new Fact().call1(5L));
        IsEven even = new IsEven();
        IsOdd odd = new IsOdd();
        even.c0 = odd;
        odd.c0 = even;
        t.eq("group: isEven 10", Boolean.TRUE, even.call_J_O(10));
        t.eq("group: isOdd 7", Boolean.TRUE, odd.call_J_O(7));
        t.eq("group: isEven 7 boxed", Boolean.FALSE, even.call1(7L));
        // A stamp proves the capture layout, not the class (closures-and-calls.md §6.2): a stamped site reads the
        // captures by position from the layout class, whichever member of the layout group arrives.
        Fact fact = new Fact();
        t.ok("a self slot is a field of the layout class holding the closure", ((CapsO) fact).c0 == fact);
        Object member = new AddK(7);
        t.eq("a stamped site reads the capture by position", 12L, Prog.add$cap(((CapsJ) member).c0, 5));
        t.ok("the layout's targets share its class", new Step("s") instanceof CapsO && even instanceof CapsO);
    }

    // --- Wide arities --------------------------------------------------------------------------------------

    static void wide(T t) {
        Object[] a = new Object[300];
        long want = 0;
        for (int i = 0; i < 300; i++) {
            a[i] = (long) (i % 7);
            want += (i + 1) * (long) (i % 7);
        }
        t.eq("300-arity through apply", want, Closure.apply(new Sum300(), a));
        Object first = Closure.apply(new Sum300(), Arrays.copyOfRange(a, 0, 100));
        t.eq("300-arity partially applied", 200, ((Closure) first).arity);
        t.eq("then saturated", want, Closure.apply(first, Arrays.copyOfRange(a, 100, 300)));
        Object one = new Sum300().call1(a[0]);
        t.eq("300-arity one at a time keeps flattening", 299, ((Closure) one).arity);
        Object[] b = new Object[2044];
        Object[] all = new Object[2047];
        all[0] = 1L;
        all[1] = 2L;
        all[2] = 3L;
        for (int i = 0; i < 2044; i++) {
            b[i] = (long) (i * 13 % 101);
            all[3 + i] = b[i];
        }
        Sum2047 w = new Sum2047(new Object[] {1L, 2L, 3L});
        t.eq("2047-arity with three captures", Prog.sum2047$cap(all), Closure.apply(w, b));
        Object half = Closure.apply(w, Arrays.copyOfRange(b, 0, 1000));
        t.eq("2047-arity in two parts", Prog.sum2047$cap(all), Closure.apply(half, Arrays.copyOfRange(b, 1000, 2044)));
        Object[] kept = b.clone();
        Closure.apply(w, b);
        t.ok("sat does not write its arguments", Arrays.equals(kept, b));
    }

    // --- The canonical-kind defect ------------------------------------------------------------------------

    static void defects(T t) {
        t.throwsA("a boxed Int where a Float is wanted", IllegalStateException.class, () -> new AddK(1).call_J_D(1));
        t.throwsA("a String where an Int is wanted", IllegalStateException.class, () -> Closure.resultJ("x"));
        t.throwsA("a Long where a Char is wanted", IllegalStateException.class, () -> Closure.resultC(1L));
        t.throwsA("a Float argument in an Int slot", ClassCastException.class, () -> new AddK(1).call_D_J(1.5));
        t.throwsA("a stage arity of 0", IllegalArgumentException.class, () -> new Closure(0) {});
        t.throwsA("a wide class that does not implement sat", AbstractMethodError.class,
                () -> Closure.apply(new Closure(5) {}, new Object[5]));
    }

    // --- The guarded call site of a program entry (closures-and-calls.md §8) ---------------------------------------

    static long site(Object f, long a, long b, long c) {
        return f instanceof Fn g ? g.call_JJJ_J(a, b, c) : Fn.boxed_JJJ_J(f, a, b, c);
    }

    static void programEntries(T t) {
        t.eq("program closure: the program entry", 123L, site(Add3.INSTANCE, 1, 2, 3));
        t.eq("a kernel closure takes the slow path", 123L, site(zoo().get("Of3"), 1, 2, 3));
        t.eq("a Pap takes the slow path", 6L, site(zoo().get("Of4").call1(0L), 1, 2, 3));
        Fn plain = new Fn(3, Closure.KIND_INT) {
            @Override
            public Object call3(Object a, Object b, Object c) {
                return Rt.boxInt(Prog.add3((Long) a, (Long) b, (Long) c));
            }
        };
        t.eq("a program closure without the override takes Fn's base", 123L, site(plain, 1, 2, 3));
        t.throwsA("a program entry over-applying a non-function result", ClassCastException.class,
                () -> ((Fn) Adder.INSTANCE).call_OOJ_O(3L, 4L, 0));
    }

    // --- Identity, equality, printing ---------------------------------------------------------------------

    static void identity(T t) {
        AddK a = new AddK(1);
        AddK b = new AddK(1);
        t.ok("a closure equals itself", Structural.equal(a, a));
        t.ok("two closures are unequal", !Structural.equal(a, b));
        t.ok("inside a container too", !Structural.equal(Rt.custom(0, new Object[] {a}), Rt.custom(0, new Object[] {b})));
        t.ok("identical inside a container", Structural.equal(Rt.custom(0, new Object[] {a}), Rt.custom(0, new Object[] {a})));
        t.ok("equals is identity", !a.equals(b) && a.equals(a));
        t.eq("hashCode is the identity hash", System.identityHashCode(a), a.hashCode());
        t.eq("toString", "<function>", a.toString());
        t.eq("printed", "<function>", Printer.toStringUntyped(a));
        t.eq("a Pap prints", "<function>", Printer.toStringUntyped(Add3.INSTANCE.call1(1L)));
        t.eq("a kernel closure prints", "<function>", Printer.toStringUntyped(Closure.compose(a, a)));
        t.ok("the shared instance is one object", Add3.INSTANCE == Add3.INSTANCE && Structural.equal(Add3.INSTANCE, Add3.INSTANCE));
        t.eq("heap tag", 11, Structural.heapTag(Add3.INSTANCE.call1(1L)));
    }

    // --- Result kinds -----------------------------------------------------------------------------------

    /**
     * {@link Closure#resultKind}: the kind the current stage returns when exactly saturated, for every kind
     * of closure; and, for each closure of the zoo with a stage of at most four, the boxed entry's result is
     * a box of that kind (or any value for BOXED) on arguments the generic apply accepts.
     */
    static void resultKinds(T t) {
        Map<String, Closure> z = zoo();
        Object[][] want = {
            {"AddK", Closure.KIND_INT}, {"Add3", Closure.KIND_INT}, {"Add3_p1", Closure.KIND_INT},
            {"Adder", Closure.KIND_BOXED}, {"Fact", Closure.KIND_INT}, {"IsEven", Closure.KIND_BOXED},
            {"Scale", Closure.KIND_FLOAT}, {"Upper", Closure.KIND_CHAR}, {"Step", Closure.KIND_BOXED},
            {"Mix5", Closure.KIND_FLOAT}, {"Sum300", Closure.KIND_BOXED}, {"ofFn1", Closure.KIND_BOXED},
            {"Pap(Add3,1)", Closure.KIND_INT}, {"Pap(Add3,1,2)", Closure.KIND_INT},
            {"Pap(Mix5,2)", Closure.KIND_FLOAT}, {"Pap(Add3_p1,2)", Closure.KIND_INT},
            {"compose", Closure.KIND_BOXED},
        };
        for (Object[] w : want) {
            t.eq("resultKind " + w[0], w[1], z.get((String) w[0]).resultKind);
        }
        Closure inc = new Closure.Of1(Closure.KIND_INT) {
            @Override
            public Object call1(Object a) {
                return Rt.boxInt((Long) a + 1);
            }
        };
        t.eq("a kernel closure states its kind", Closure.KIND_INT, inc.resultKind);
        t.eq("compose takes the outer function's kind", Closure.KIND_INT, Closure.compose(inc, inc).resultKind);
        t.eq("a Pap of a kernel closure keeps it", Closure.KIND_INT,
                ((Closure) new Closure.Of2(Closure.KIND_FLOAT) {
                    @Override
                    public Object call2(Object a, Object b) {
                        return Rt.boxFloat(1.5);
                    }
                }.call1(1L)).resultKind == Closure.KIND_FLOAT ? Closure.KIND_INT : -1);
        t.eq("kind letters", "OJDC", "" + Closure.kindLetter(0) + Closure.kindLetter(1) + Closure.kindLetter(2)
                + Closure.kindLetter(3));
        t.throwsA("a kind outside 0..3", IllegalArgumentException.class, () -> new Closure.Of1(4) {
            @Override
            public Object call1(Object a) {
                return a;
            }
        });
        // The boxed result of a saturating call agrees with the kind.
        Closure upper = z.get("Upper");
        t.ok("Upper returns a Char box", upper.call1(eco.runtime.ElmChar.of('a')) instanceof eco.runtime.ElmChar);
        t.ok("AddK returns an Int box", z.get("AddK").call1(1L) instanceof Long);
        t.ok("Scale returns a Float box", z.get("Scale").call1(2L) instanceof Double);
    }

    // --- Recursion depth -----------------------------------------------------------------------------------

    /** The deepest level {@code body} reaches on a fresh 1 MB stack. */
    static long probe(Runnable body) throws InterruptedException {
        long[] out = new long[1];
        Throwable[] failure = new Throwable[1];
        Thread th = new Thread(null, () -> {
            Prog.deepest = 0;
            try {
                body.run();
            } catch (StackOverflowError e) {
                out[0] = Prog.deepest;
            } catch (Throwable e) {
                failure[0] = e;
            }
        }, "depth", 1L << 20);
        th.start();
        th.join();
        if (failure[0] != null) {
            // Any other failure on the probe thread fails the test (it must not exit 0 unnoticed).
            System.out.println("FAIL depth probe threw " + failure[0]);
            failure[0].printStackTrace(System.out);
            System.exit(1);
        }
        return out[0];
    }

    static void depth(T t) throws InterruptedException {
        // Round 0 is cold (interpreted); after 30 rounds the recursion is compiled (RA's StackDepth).
        final int rounds = 31;
        long[] direct = new long[rounds];
        long[] cls = new long[rounds];
        for (int round = 0; round < rounds; round++) {
            direct[round] = probe(() -> Prog.depthDirect(0));
            cls[round] = probe(() -> new Depth().call_J_J(0));
        }
        int w = rounds - 1;
        System.out.println("  depth on 1 MB (cold/warm): direct " + direct[0] + "/" + direct[w] + ", closure class "
                + cls[0] + "/" + cls[w]);
        direct[1] = direct[w];
        cls[1] = cls[w];
        t.ok("a closure class recurses at least 40% as deep as a direct call", cls[1] * 10 >= direct[1] * 4);
    }
}
