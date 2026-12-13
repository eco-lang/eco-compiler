package runtime;

import static runtime.support.V.*;

import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Structural;
import runtime.support.T;

/** compare / cmp3 (R3 §6; Utils.cpp cmp, compareFloat) and the Order values. */
public final class CompareTest {
    private CompareTest() {}

    private static int sign(int x) {
        return Integer.signum(x);
    }

    public static void main(String[] args) {
        T t = T.start("CompareTest");
        double nan = Double.NaN;

        t.eq("Order LT is NullCons 0", 0, Rt.getTag(Rt.LT));
        t.eq("Order EQ is NullCons 1", 1, Rt.getTag(Rt.EQ));
        t.eq("Order GT is NullCons 2", 2, Rt.getTag(Rt.GT));

        t.ok("Int", Rt.compare(i(1), i(2)) == Rt.LT);
        t.ok("Int EQ", Rt.compare(i(-5), i(-5)) == Rt.EQ);
        t.ok("Int min/max", Rt.compare(i(Long.MAX_VALUE), i(Long.MIN_VALUE)) == Rt.GT);
        t.ok("Float", Rt.compare(f(1.5), f(2.5)) == Rt.LT);
        t.ok("Float -0 == 0", Rt.compare(f(-0.0), f(0.0)) == Rt.EQ);
        t.ok("Float NaN == NaN", Rt.compare(f(nan), f(nan)) == Rt.EQ);
        t.ok("Float NaN above Infinity", Rt.compare(f(nan), f(Double.POSITIVE_INFINITY)) == Rt.GT);
        t.ok("Float number below NaN", Rt.compare(f(-1), f(nan)) == Rt.LT);
        t.ok("Char by code point (astral above U+FFFF)", Rt.compare(c(0x1F600), c(0xFFFF)) == Rt.GT);
        t.ok("String by UTF-16 units (surrogates below U+E000)", Rt.compare(s("😀"), s("")) == Rt.LT);
        t.ok("String prefix", Rt.compare(s("ab"), s("abc")) == Rt.LT);
        t.ok("String EQ", Rt.compare(s("abc"), s("abc")) == Rt.EQ);
        t.ok("Empty String below", Rt.compare(s(""), s("a")) == Rt.LT);
        t.ok("Empty vs Empty", Rt.compare(NIL, NIL) == Rt.EQ);
        t.ok("Empty vs zero-length String", Rt.compare(NIL, s("")) == Rt.EQ);

        t.ok("tuples left to right", Rt.compare(t2(i(1), s("z")), t2(i(2), s("a"))) == Rt.LT);
        t.ok("tuples second", Rt.compare(t2(i(1), s("b")), t2(i(1), s("a"))) == Rt.GT);
        t.ok("tuple3", Rt.compare(t3(i(1), i(2), c('b')), t3(i(1), i(2), c('a'))) == Rt.GT);
        t.ok("tuple with NaN", Rt.compare(t2(f(nan), i(1)), t2(f(nan), i(2))) == Rt.LT);
        t.ok("lists element-wise", Rt.compare(list(i(1), i(3)), list(i(1), i(2), i(9))) == Rt.GT);
        t.ok("list prefix below", Rt.compare(list(i(1), i(2)), list(i(1), i(2), i(0))) == Rt.LT);
        t.ok("[] below [x]", Rt.compare(NIL, list(i(0))) == Rt.LT);
        t.ok("[x] above []", Rt.compare(list(i(0)), NIL) == Rt.GT);
        t.ok("lists equal", Rt.compare(list(s("a"), s("")), list(s("a"), s(""))) == Rt.EQ);
        t.ok("list of tuples", Rt.compare(list(t2(i(1), list(i(2)))), list(t2(i(1), list(i(1), i(5))))) == Rt.GT);
        t.ok("list with empty string elements", Rt.compare(list(s("")), list(s("a"))) == Rt.LT);

        t.eq("cmp3 sign", -1, sign(Rt.cmp3(s("a"), s("b"))));
        t.eq("cmp3 zero", 0, Rt.cmp3(i(3), i(3)));
        t.eq("cmp3 positive", 1, sign(Rt.cmp3(list(i(2)), list(i(1)))));

        t.eq("compareFloat NaN NaN", 0, Structural.compareFloat(nan, nan));
        t.eq("compareFloat NaN 1", 1, Structural.compareFloat(nan, 1));
        t.eq("compareFloat 1 NaN", -1, Structural.compareFloat(1, nan));
        t.eq("compareFloat -0 0", 0, Structural.compareFloat(-0.0, 0.0));
        t.ok("floatCmpOrder NaN", Rt.floatCmpOrder(nan, 0) == Rt.GT);
        t.ok("intCmpOrder", Rt.intCmpOrder(-1, 1) == Rt.LT);
        t.ok("charCmpOrder", Rt.charCmpOrder(0x10FFFF, 'a') == Rt.GT);
        t.ok("stringCmpOrder Empty", Rt.stringCmpOrder(NIL, NIL) == Rt.EQ);
        t.eq("stringCmp3", -1, Long.signum(Rt.stringCmp3(NIL, s("a"))));

        // A long list compares without deep recursion.
        Object a = NIL;
        Object b = NIL;
        for (int k = 0; k < 1_000_000; k++) {
            a = Shapes.cons(i(k), a);
            b = Shapes.cons(i(k), b);
        }
        t.ok("long lists EQ", Rt.compare(a, b) == Rt.EQ);
        t.done();
    }
}
