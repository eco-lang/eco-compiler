package runtime;

import static runtime.support.V.*;

import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.NullCons;
import eco.runtime.Record;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import runtime.support.T;

/** Construction, tags, boxing and the Elm-semantics helpers of Rt (R1 §2.1, R3 §§3, 7, 8). */
public final class RtTest {
    private RtTest() {}

    public static void main(String[] args) {
        T t = T.start("RtTest");
        final long MIN = Long.MIN_VALUE;
        final long MAX = Long.MAX_VALUE;

        // Construction and tags.
        t.ok("record of no fields is Empty", Rt.record(new Object[0]) == Empty.INSTANCE);
        t.ok("record", Rt.record(new Object[] {i(1)}) instanceof Record);
        t.ok("custom", Rt.custom(3, new Object[] {i(1)}) instanceof Custom);
        t.ok("NullCons interned", NullCons.of(5) == NullCons.of(5));
        t.ok("NullCons interned above the cache", NullCons.of(0xFFFE) == NullCons.of(0xFFFE));
        t.eq("getTag Custom", 3, Rt.getTag(Rt.custom(3, new Object[] {i(1)})));
        t.eq("getTag Dict node", 0xFFFF, Rt.getTag(node(BLACK, i(1), i(1), RBEMPTY, RBEMPTY)));
        t.eq("getTag True", 1, Rt.getTag(Boolean.TRUE));
        t.eq("getTag False", 0, Rt.getTag(Boolean.FALSE));
        t.eq("getTag NullCons", 7, Rt.getTag(NullCons.of(7)));
        t.eq("getTag Empty", 0xFFFD, Rt.getTag(Empty.INSTANCE));
        t.eq("getTag list cell", 1, Rt.getTag(Shapes.cons(i(1), NIL)));
        t.eq("getTag other", 0, Rt.getTag(t2(i(1), i(2))));

        // Boxing.
        t.ok("boxBool true", Rt.boxBool(1) == Boolean.TRUE);
        t.ok("boxBool false", Rt.boxBool(0) == Boolean.FALSE);
        t.eq("unboxBool", 1, Rt.unboxBool(Boolean.TRUE));
        t.eq("unboxBool False", 0, Rt.unboxBool(Boolean.FALSE));
        t.eq("box/unbox Int", MIN, Rt.unboxInt(Rt.boxInt(MIN)));
        t.ok("box/unbox Float -0", Double.doubleToRawLongBits(Rt.unboxFloat(Rt.boxFloat(-0.0))) == Long.MIN_VALUE);
        t.eq("box/unbox Char", 0x10FFFF, Rt.unboxChar(Rt.boxChar(0x10FFFF)));
        t.ok("ASCII chars shared", Rt.boxChar('a') == ElmChar.of('a'));

        // Int.
        t.eq("7 // 2", 3L, Rt.intDiv(7, 2));
        t.eq("-7 // 2 truncates", -3L, Rt.intDiv(-7, 2));
        t.eq("x // 0", 0L, Rt.intDiv(7, 0));
        t.eq("MIN // -1", MIN, Rt.intDiv(MIN, -1));
        t.eq("modBy 3 -7", 2L, Rt.intModBy(3, -7));
        t.eq("modBy -3 7", -2L, Rt.intModBy(-3, 7));
        t.eq("modBy 0 x", 0L, Rt.intModBy(0, 7));
        t.eq("modBy -1 MIN", 0L, Rt.intModBy(-1, MIN));
        t.eq("remainderBy 3 -7", -1L, Rt.intRemainderBy(3, -7));
        t.eq("remainderBy 0 x", 0L, Rt.intRemainderBy(0, 7));
        t.eq("remainderBy -1 MIN", 0L, Rt.intRemainderBy(-1, MIN));
        t.eq("2 ^ 10", 1024L, Rt.intPow(2, 10));
        t.eq("2 ^ 64 wraps", 0L, Rt.intPow(2, 64));
        t.eq("3 ^ 41 wraps", wrapPow(3, 41), Rt.intPow(3, 41));
        t.eq("0 ^ 0", 1L, Rt.intPow(0, 0));
        t.eq("2 ^ -1", 0L, Rt.intPow(2, -1));
        t.eq("1 ^ -5", 1L, Rt.intPow(1, -5));
        t.eq("-1 ^ -3", -1L, Rt.intPow(-1, -3));
        t.eq("-1 ^ -4", 1L, Rt.intPow(-1, -4));
        t.eq("0 ^ -1", 0L, Rt.intPow(0, -1));

        // Float to Int.
        t.eq("round 2.5", 3L, Rt.floatRound(2.5));
        t.eq("round -2.5 (ties toward +inf)", -2L, Rt.floatRound(-2.5));
        t.eq("round 0.49999999999999994", 0L, Rt.floatRound(0.49999999999999994));
        t.eq("round -0.5", 0L, Rt.floatRound(-0.5));
        t.eq("round NaN", 0L, Rt.floatRound(Double.NaN));
        t.eq("round 1e300", MAX, Rt.floatRound(1e300));
        t.eq("round -Infinity", MIN, Rt.floatRound(Double.NEGATIVE_INFINITY));
        t.eq("round 4503599627370497", 4503599627370497L, Rt.floatRound(4503599627370497.0));
        t.eq("floor -1.5", -2L, Rt.floatFloor(-1.5));
        t.eq("ceiling -1.5", -1L, Rt.floatCeiling(-1.5));
        t.eq("truncate -1.5", -1L, Rt.floatTruncate(-1.5));
        t.eq("truncate 2^63", MAX, Rt.floatTruncate(9.223372036854775808e18));
        t.eq("truncate -2^63", MIN, Rt.floatTruncate(-9.223372036854775808e18));
        t.eq("truncate NaN", 0L, Rt.floatTruncate(Double.NaN));
        t.eq("floor Infinity", MAX, Rt.floatFloor(Double.POSITIVE_INFINITY));
        t.eq("floatToIntSat", -3L, Rt.floatToIntSat(-3.9));

        // Float.
        t.eq("tan is sin/cos", Math.sin(1.0) / Math.cos(1.0), Rt.floatTan(1.0));
        t.eq("pow 1 NaN (C)", 1.0, Rt.floatPow(1.0, Double.NaN));
        t.eq("pow -1 Infinity (C)", 1.0, Rt.floatPow(-1.0, Double.POSITIVE_INFINITY));
        t.eq("pow NaN 0", 1.0, Rt.floatPow(Double.NaN, 0.0));
        t.eq("pow 2 0.5", Math.sqrt(2.0), Rt.floatPow(2.0, 0.5));
        t.eq("floatCompare", 1, Rt.floatCompare(Double.NaN, 1));

        // Char.
        t.eq("fromCode 65", 65, Rt.charFromInt(65));
        t.eq("fromCode surrogate passes", 0xD800, Rt.charFromInt(0xD800));
        t.eq("fromCode -1", 0xFFFD, Rt.charFromInt(-1));
        t.eq("fromCode 0x110000", 0xFFFD, Rt.charFromInt(0x110000));
        t.eq("fromCode huge", 0xFFFD, Rt.charFromInt(1L << 40));

        // String.
        t.ok("append Empty Empty", Rt.stringAppend(NIL, NIL) == Empty.INSTANCE);
        t.eq("append Empty s", "ab", Rt.stringAppend(NIL, s("ab")));
        t.eq("append s Empty", "ab", Rt.stringAppend(s("ab"), NIL));
        t.eq("append", "abcd", Rt.stringAppend(s("ab"), s("cd")));
        t.eq("length Empty", 0L, Rt.stringLength(NIL));
        t.eq("length in UTF-16 units", 3L, Rt.stringLength(s("a😀")));
        t.eq("stringEq", 1, Rt.stringEq(NIL, NIL));
        t.eq("stringEq content", 0, Rt.stringEq(s("a"), s("b")));
        t.eq("fromInt", "-42", Rt.stringFromInt(-42));
        t.eq("fromFloat", "0.1", Rt.stringFromFloat(0.1));
        t.eq("str of Empty", "", Rt.str(NIL));
        t.ok("fromJavaString \"\" is Empty", Rt.fromJavaString("") == Empty.INSTANCE);

        // List append.
        t.ok("[] ++ l is l", Rt.listAppend(NIL, list(i(1))) instanceof Cons);
        Object tail = list(i(3));
        Object appended = Rt.listAppend(list(i(1), i(2)), tail);
        t.eq("append", "[1,2,3]", Rt.str(Rt.debugToStringUntyped(appended)));
        t.ok("append shares the right list", ((Cons) ((Cons) appended).tail()).tail() == tail);
        Object big = NIL;
        for (int k = 0; k < 500_000; k++) {
            big = Shapes.cons(i(k), big);
        }
        Object big2 = Rt.listAppend(big, list(i(-1)));
        int len = 0;
        for (Object p = big2; p instanceof Cons c; p = c.tail()) {
            len++;
        }
        t.eq("long append", 500_001, len);

        // eco.dbg with two operands (Rt.dbg2, sub-plan 05): the same text as Rt.dbg.
        eco.runtime.TypeTable.register(new String[] {"ecotypetable 1\ntypes 2\n0 0 4\n1 0 0\n"});
        String viaDbg = eco.runtime.DebugOutput.capture(() -> Rt.dbg(new Object[] {s("lbl"), i(42)}, new long[] {0, 1}));
        String viaDbg2 = eco.runtime.DebugOutput.capture(() -> Rt.dbg2(i(42), 1, s("lbl"), 0));
        t.eq("dbg2 prints as dbg", viaDbg, viaDbg2);
        t.eq("dbg2 text", "lbl: 42\n", viaDbg2);

        // Untyped eco.dbg (eco_dbg_print*, RuntimeExports.cpp:3798-3821).
        t.eq("dbgUntyped Int", "[eco.dbg] -7\n", eco.runtime.DebugOutput.capture(() -> Rt.dbgUntyped(i(-7))));
        t.eq("dbgUntyped Float", "[eco.dbg] 1.5\n",
                eco.runtime.DebugOutput.capture(() -> Rt.dbgUntyped(Double.valueOf(1.5))));
        t.eq("dbgUntyped Char", "[eco.dbg] 'a'\n",
                eco.runtime.DebugOutput.capture(() -> Rt.dbgUntyped(Rt.boxChar('a'))));
        t.eq("dbgUntyped String", "[eco.dbg] \"hi\"\n", eco.runtime.DebugOutput.capture(() -> Rt.dbgUntyped(s("hi"))));
        t.eq("dbgUntyped Empty", "[eco.dbg] <empty>\n",
                eco.runtime.DebugOutput.capture(() -> Rt.dbgUntyped(Empty.INSTANCE)));

        // arith.uitofp i64 -> f64 (LLVM uitofp: round to nearest, ties to even).
        t.ok("unsignedToFloat 0", Rt.unsignedToFloat(0L) == 0.0);
        t.ok("unsignedToFloat MAX", Rt.unsignedToFloat(MAX) == 9.223372036854775807E18);
        t.ok("unsignedToFloat 2^63", Rt.unsignedToFloat(MIN) == 9.223372036854775808E18);
        t.ok("unsignedToFloat -1 is 2^64", Rt.unsignedToFloat(-1L) == 1.8446744073709551616E19);
        // 2^63 + 1025 is just above the midpoint between 2^63 and 2^63 + 2048: rounds up.
        t.ok("unsignedToFloat sticky bit", Rt.unsignedToFloat(MIN + 1025) == 9.223372036854777856E18);
        // 2^63 + 1024 is the midpoint: ties to even (2^63).
        t.ok("unsignedToFloat tie to even", Rt.unsignedToFloat(MIN + 1024) == 9.223372036854775808E18);
        t.done();
    }

    private static long wrapPow(long b, int e) {
        long r = 1;
        for (int k = 0; k < e; k++) {
            r *= b;
        }
        return r;
    }
}
