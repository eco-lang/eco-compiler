package runtime;

import eco.runtime.Cons;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.Printer;
import eco.runtime.Shape;
import eco.runtime.Shapes;
import eco.runtime.TypeTable;
import java.util.StringJoiner;
import runtime.support.T;

/**
 * The printer's raw-slot paths (phase 4 sub-plan 08: a primitive printed from its raw value, never boxed)
 * against its boxed paths, over every type id of PrinterTest's tables (and ids outside them): a raw slot
 * ({@code toStringTypedSlotRaw}, {@code dbgTextRaw}) prints exactly what its box prints
 * ({@code toStringTypedSlot}, {@code dbgText}), and a typed list cell ({@code ConsJ/ConsD/ConsC}) prints
 * exactly what its elements print one by one through the boxed printer, joined as a list.
 *
 * <p>The shape guard (test/scripts/check-jvm-shape-access.sh) forbids building a {@code ConsO} here, and the
 * factories store a Long, Double or ElmChar head in a typed cell (canonical kinds, F7), so an all-boxed list of
 * Ints cannot be built: the list checks therefore compare against text joined from the boxed scalar printer,
 * and {@link #literals} pins the exact text (from print_float / print_char, RuntimeExports.cpp) of typed lists,
 * tuples, records and constructors whose slots are typed, checked through the accessor API.
 */
public final class PrinterRawSlotsTest {
    private PrinterRawSlotsTest() {}

    private static final long[] INTS = {0, 1, -1, 5, -128, 127, 128, 1L << 40, Long.MIN_VALUE, Long.MAX_VALUE};
    private static final double[] FLOATS = {0.0, -0.0, 1.5, -2.25, 0.1, 1e21, 1e-7, Double.NaN,
            Double.POSITIVE_INFINITY, Double.NEGATIVE_INFINITY};
    private static final int[] CHARS = {'a', 'q', '\'', '\\', '\n', 0, 0x7F, 0xE9, 0xD800, 0x1F600};

    public static void main(String[] args) throws InterruptedException {
        Thread th = new Thread(null, PrinterRawSlotsTest::body, "printer-raw-test", 512L << 20);
        th.start();
        th.join();
    }

    private static Object box(int k, long bits) {
        return switch (k) {
            case 1 -> Long.valueOf(bits);
            case 2 -> Double.valueOf(Double.longBitsToDouble(bits));
            default -> ElmChar.of((int) bits);
        };
    }

    private static long[] samples(int k) {
        return switch (k) {
            case 1 -> INTS;
            case 2 -> {
                long[] b = new long[FLOATS.length];
                for (int i = 0; i < b.length; i++) {
                    b[i] = Double.doubleToRawLongBits(FLOATS[i]);
                }
                yield b;
            }
            default -> {
                long[] b = new long[CHARS.length];
                for (int i = 0; i < b.length; i++) {
                    b[i] = CHARS[i];
                }
                yield b;
            }
        };
    }

    private static void body() {
        T t = T.start("PrinterRawSlotsTest");
        String[] tables = {PrinterTest.ERASE_WRAPPER_DEBUG, PrinterTest.DICT_TUPLE_LIST_KEY,
                PrinterTest.CHAR_ASTRAL_ARRAY, PrinterTest.HAND};
        int checks = 0;
        int mismatches = 0;
        for (String table : tables) {
            TypeTable.register(new String[] {table});
            int n = TypeTable.current().typeCount();
            for (int type = -1; type <= n + 1; type++) {
                for (int k = 1; k <= 3; k++) {
                    long[] xs = samples(k);
                    for (long bits : xs) {
                        Object b = box(k, bits);
                        checks++;
                        if (!Printer.toStringTypedSlot(b, k, type).equals(Printer.toStringTypedSlotRaw(k, bits, type))) {
                            mismatches++;
                            t.eq("toStringTypedSlotRaw k=" + k + " type=" + type, Printer.toStringTypedSlot(b, k, type),
                                    Printer.toStringTypedSlotRaw(k, bits, type));
                        }
                        for (int wk = 0; wk <= 3; wk++) {
                            long word = ((long) wk << 30) | (type < 0 ? 0x3FFFFFFF : type);
                            String want = Printer.dbgText(new Object[] {"v", b}, new long[] {4, word});
                            String got = Printer.dbgTextRaw("v", 4, k, k == 1 ? bits : 0,
                                    k == 2 ? Double.longBitsToDouble(bits) : 0, k == 3 ? (int) bits : 0, word);
                            checks++;
                            if (!want.equals(got)) {
                                mismatches++;
                                t.eq("dbgTextRaw k=" + k + " word=" + Long.toHexString(word), want, got);
                            }
                        }
                    }
                    // A typed list cell against a boxed cell holding the same values.
                    Object typed = Empty.INSTANCE;
                    Object boxed = Empty.INSTANCE;
                    for (int i = xs.length - 1; i >= 0; i--) {
                        long bits = xs[i];
                        typed = switch (k) {
                            case 1 -> Shapes.cons(bits, typed);
                            case 2 -> Shapes.cons(Double.longBitsToDouble(bits), typed);
                            default -> Shapes.consChar((int) bits, typed);
                        };
                        // Through the boxed factory (the shape guard forbids building a ConsO directly):
                        // the family picks the typed cell from the box's class, so this checks that the
                        // boxed and the raw construction paths print alike.
                        boxed = Shapes.cons(box(k, bits), boxed);
                    }
                    // Both lists really are typed cells, and their text is the boxed elements' text joined.
                    checks++;
                    if (!allHeadKind(typed, k) || !allHeadKind(boxed, k)) {
                        mismatches++;
                        t.ok("typed list cells k=" + k, false);
                    }
                    StringJoiner joined = new StringJoiner(",", "[", "]");
                    for (long bits : xs) {
                        joined.add(Printer.toStringUntyped(box(k, bits)));
                    }
                    checks++;
                    if (!joined.toString().equals(Printer.toStringUntyped(typed))) {
                        mismatches++;
                        t.eq("untyped list from elements k=" + k, joined.toString(), Printer.toStringUntyped(typed));
                    }
                    checks++;
                    String want = Printer.toStringTyped(boxed, type);
                    String got = Printer.toStringTyped(typed, type);
                    if (!want.equals(got)) {
                        mismatches++;
                        t.eq("typed list k=" + k + " type=" + type, want, got);
                    }
                    checks++;
                    if (!Printer.toStringUntyped(boxed).equals(Printer.toStringUntyped(typed))) {
                        mismatches++;
                        t.eq("untyped list k=" + k, Printer.toStringUntyped(boxed), Printer.toStringUntyped(typed));
                    }
                }
            }
        }
        t.ok(checks + " raw/boxed comparisons agree", mismatches == 0);
        literals(t);
        t.done();
    }

    /** Whether every cell of the list {@code l} is a typed cell of head kind {@code k}. */
    private static boolean allHeadKind(Object l, int k) {
        for (Object c = l; c != Empty.INSTANCE; c = ((Cons) c).tail()) {
            if (((Cons) c).headKind() != k) {
                return false;
            }
        }
        return true;
    }

    /** Whether slot {@code i} of every shape in {@code vs} has kind {@code kinds[i]}. */
    private static boolean slotKinds(int[] kinds, Object... vs) {
        for (Object v : vs) {
            for (int i = 0; i < kinds.length; i++) {
                if (((Shape) v).kind(i) != kinds[i]) {
                    return false;
                }
            }
        }
        return true;
    }

    /**
     * Int, Float, Char; List Int, List Float, List Char; ( Int, Float, Char ); { a : Int, b : Float, c : Char };
     * {@code type Box = Box Int Float Char}; List ( Int, Float, Char ); List Box.
     */
    static final String SLOTS = """
ecotypetable 1
types 11
0 0 0
1 0 1
2 0 2
3 1 0
4 1 1
5 1 2
6 2 3 0 0
7 3 3 3
8 4 0 1
9 1 6
10 1 8
fields 9
0 0
0 1
0 2
1 0
2 1
3 2
0 0
0 1
0 2
ctors 1
0 4 6 3
strings 5
field
a
b
c
Box
""";

    private static Object ints(long... xs) {
        Object l = Empty.INSTANCE;
        for (int i = xs.length - 1; i >= 0; i--) {
            l = Shapes.cons(xs[i], l);
        }
        return l;
    }

    private static Object floats(double... xs) {
        Object l = Empty.INSTANCE;
        for (int i = xs.length - 1; i >= 0; i--) {
            l = Shapes.cons(xs[i], l);
        }
        return l;
    }

    private static Object chars(int... xs) {
        Object l = Empty.INSTANCE;
        for (int i = xs.length - 1; i >= 0; i--) {
            l = Shapes.consChar(xs[i], l);
        }
        return l;
    }

    private static Object boxedList(Object... xs) {
        Object l = Empty.INSTANCE;
        for (int i = xs.length - 1; i >= 0; i--) {
            l = Shapes.cons(xs[i], l);
        }
        return l;
    }

    /**
     * Exact text of values with typed slots, typed and untyped: Floats as JavaScript prints them (both zeros
     * {@code 0}, integral Floats without a point, {@code 1e+21}, {@code NaN}, {@code -Infinity}), Chars escaped as
     * {@code print_char} does ({@code \\ \n \t \v \0 \'}, a double quote as is, an astral code point whole, a
     * lone surrogate as U+FFFD).
     */
    private static void literals(T t) {
        TypeTable.register(new String[] {SLOTS});
        Object li = ints(INTS);
        t.ok("List Int cells are typed", allHeadKind(li, 1));
        String intText = "[0,1,-1,5,-128,127,128,1099511627776,-9223372036854775808,9223372036854775807]";
        t.eq("List Int typed", intText, Printer.toStringTyped(li, 3));
        t.eq("List Int untyped", intText, Printer.toStringUntyped(li));

        Object lf = floats(0.0, -0.0, 1.5, -2.25, 0.1, 3.0, -42.0, 1e20, 1e21, 1e-7, 123456.0, Double.NaN,
                Double.POSITIVE_INFINITY, Double.NEGATIVE_INFINITY);
        t.ok("List Float cells are typed", allHeadKind(lf, 2));
        String floatText = "[0,0,1.5,-2.25,0.1,3,-42,100000000000000000000,1e+21,1e-7,123456,NaN,Infinity,-Infinity]";
        t.eq("List Float typed", floatText, Printer.toStringTyped(lf, 4));
        t.eq("List Float untyped", floatText, Printer.toStringUntyped(lf));

        Object lc = chars('a', '\'', '"', '\\', '\n', '\t', 0x0B, 0, 0x7F, 0xE9, 0xD800, 0x1F600);
        t.ok("List Char cells are typed", allHeadKind(lc, 3));
        String charText = "['a','\\'','\"','\\\\','\\n','\\t','\\v','\\0','\u007F','\u00E9','\uFFFD','\uD83D\uDE00']";
        t.eq("List Char typed", charText, Printer.toStringTyped(lc, 5));
        t.eq("List Char untyped", charText, Printer.toStringUntyped(lc));
        t.eq("empty List Int", "[]", Printer.toStringTyped(Empty.INSTANCE, 3));

        // Tuples, records and constructors whose Int, Float and Char slots are typed.
        Object t1 = Shapes.tuple3(Long.valueOf(-7), Double.valueOf(-0.0), ElmChar.of(0x1F600));
        Object t2 = Shapes.tuple3(Long.valueOf(Long.MIN_VALUE), Double.valueOf(Double.NaN), ElmChar.of('\''));
        Object r1 = Shapes.record(Long.valueOf(42), Double.valueOf(2.0), ElmChar.of('\n'));
        Object c1 = Shapes.custom(0, Long.valueOf(-1), Double.valueOf(Double.NEGATIVE_INFINITY), ElmChar.of('"'));
        Object c2 = Shapes.custom(0, Long.valueOf(3), Double.valueOf(0.5), ElmChar.of(0xD800));
        t.ok("tuple, record and constructor slots are typed", slotKinds(new int[] {1, 2, 3}, t1, t2, r1, c1, c2));
        t.eq("tuple typed", "(-7,0,'\uD83D\uDE00')", Printer.toStringTyped(t1, 6));
        t.eq("tuple untyped", "(-9223372036854775808,NaN,'\\'')", Printer.toStringUntyped(t2));
        t.eq("record typed", "{ a = 42, b = 2, c = '\\n' }", Printer.toStringTyped(r1, 7));
        t.eq("constructor typed (negative arguments unparenthesised)", "Box -1 -Infinity '\"'",
                Printer.toStringTyped(c1, 8));
        t.eq("constructor untyped", "Ctor0 3 0.5 '\uFFFD'", Printer.toStringUntyped(c2));
        t.eq("List of tuples typed", "[(-7,0,'\uD83D\uDE00'),(-9223372036854775808,NaN,'\\'')]",
                Printer.toStringTyped(boxedList(t1, t2), 9));
        t.eq("List Box typed", "[Box -1 -Infinity '\"',Box 3 0.5 '\uFFFD']", Printer.toStringTyped(boxedList(c1, c2), 10));

        // The raw-slot entry agrees with the literals.
        t.eq("raw Int slot", "-9223372036854775808", Printer.toStringTypedSlotRaw(1, Long.MIN_VALUE, 0));
        t.eq("raw Float slot -0", "0", Printer.toStringTypedSlotRaw(2, Double.doubleToRawLongBits(-0.0), 1));
        t.eq("raw Float slot integral", "-42", Printer.toStringTypedSlotRaw(2, Double.doubleToRawLongBits(-42.0), 1));
        t.eq("raw Char slot astral", "'\uD83D\uDE00'", Printer.toStringTypedSlotRaw(3, 0x1F600, 2));
        t.eq("raw Char slot escape", "'\\0'", Printer.toStringTypedSlotRaw(3, 0, -1));
    }
}
