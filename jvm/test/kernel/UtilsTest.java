package kernel;

import static kernel.support.KT.*;

import eco.kernel.elm.Utils;
import eco.runtime.Cons;
import eco.runtime.Rt;
import kernel.support.KT;

/**
 * eco.kernel.elm.Utils: structural equal/notEqual, compare (total order on Float NaN) against the
 * IEEE lt/le/gt/ge of two Floats, ordering of Strings/Empty/lists/tuples, cmp3, append on Strings and
 * Lists, and the typed _Int/_Float/_Char variants.
 */
public final class UtilsTest {
    private UtilsTest() {}

    public static void main(String[] args) {
        KT t = KT.start("UtilsTest");
        final double nan = Double.NaN;

        // equal / notEqual
        t.same("equal lists", Boolean.TRUE, Utils.equal(ints(1, 2), ints(1, 2)));
        t.same("unequal lists", Boolean.FALSE, Utils.equal(ints(1, 2), ints(1, 3)));
        t.same("notEqual", Boolean.TRUE, Utils.notEqual(ints(1), ints(2)));
        t.same("equal strings", Boolean.TRUE, Utils.equal(s("ab"), s(new String("ab"))));
        t.same("Empty == Empty", Boolean.TRUE, Utils.equal(NIL, NIL));
        t.same("True /= False", Boolean.FALSE, Utils.equal(Boolean.TRUE, Boolean.FALSE));
        t.same("(nan,1) == (nan,1) built twice is False", Boolean.FALSE,
                Utils.equal(Rt.tuple2(f(nan), i(1)), Rt.tuple2(f(nan), i(1))));
        Object fn = fn1(x -> x);
        t.same("functions are unequal (eco divergence, no crash)", Boolean.FALSE, Utils.equal(fn, fn1(x -> x)));

        // compare / cmp3
        t.same("compare Int", Rt.LT, Utils.compare(i(1), i(2)));
        t.same("compare String", Rt.GT, Utils.compare(s("b"), s("a")));
        t.same("compare \"\" \"a\"", Rt.LT, Utils.compare(NIL, s("a")));
        t.same("compare list prefix", Rt.LT, Utils.compare(ints(1), ints(1, 0)));
        t.same("compare [] [1]", Rt.LT, Utils.compare(NIL, ints(1)));
        t.same("compare tuples", Rt.GT, Utils.compare(Rt.tuple2(i(1), s("b")), Rt.tuple2(i(1), s("a"))));
        t.same("compare NaN NaN is EQ", Rt.EQ, Utils.compare(f(nan), f(nan)));
        t.same("compare NaN 1 is GT", Rt.GT, Utils.compare(f(nan), f(1)));
        t.same("compare -0 0 is EQ", Rt.EQ, Utils.compare(f(-0.0), f(0.0)));
        t.same("compare Chars", Rt.LT, Utils.compare(c('a'), c(0x1F600)));
        t.ok("cmp3 sign", Utils.cmp3(i(5), i(3)) > 0 && Utils.cmp3(i(3), i(5)) < 0 && Utils.cmp3(i(3), i(3)) == 0);

        // lt/le/gt/ge: two Floats by IEEE (NaN orders with nothing), anything else by compare
        t.same("lt NaN 1 False", Boolean.FALSE, Utils.lt(f(nan), f(1)));
        t.same("gt NaN 1 False", Boolean.FALSE, Utils.gt(f(nan), f(1)));
        t.same("le NaN NaN False", Boolean.FALSE, Utils.le(f(nan), f(nan)));
        t.same("ge NaN NaN False", Boolean.FALSE, Utils.ge(f(nan), f(nan)));
        t.same("lt 1.0 2.0", Boolean.TRUE, Utils.lt(f(1), f(2)));
        t.same("le -0 0", Boolean.TRUE, Utils.le(f(-0.0), f(0.0)));
        t.same("lt strings", Boolean.TRUE, Utils.lt(s("abc"), s("abd")));
        t.same("gt lists", Boolean.TRUE, Utils.gt(ints(2), ints(1, 9)));
        t.same("ge equal", Boolean.TRUE, Utils.ge(i(3), i(3)));
        t.same("le Chars", Boolean.TRUE, Utils.le(c('a'), c('a')));
        t.same("tuple holding NaN orders by compare", Boolean.FALSE,
                Utils.lt(Rt.tuple2(f(nan), i(0)), Rt.tuple2(f(1), i(0))));

        // append
        t.eq("append strings", "abcd", Utils.append(s("ab"), s("cd")));
        t.eq("append \"\" s", "cd", Utils.append(NIL, s("cd")));
        t.eq("append s \"\"", "ab", Utils.append(s("ab"), NIL));
        t.same("append \"\" \"\"", NIL, Utils.append(NIL, NIL));
        Object tail = ints(3);
        Object joined = Utils.append(ints(1, 2), tail);
        t.shows("append lists", "[1,2,3]", joined);
        t.same("append lists shares the second", tail, ((Cons) ((Cons) joined).tail()).tail());
        t.same("append [] list", tail, Utils.append(NIL, tail));

        // Typed variants
        t.same("compare_Int", Rt.GT, Utils.compare_Int(2, 1));
        t.same("compare_Int MIN MAX", Rt.LT, Utils.compare_Int(Long.MIN_VALUE, Long.MAX_VALUE));
        t.same("compare_Float NaN", Rt.GT, Utils.compare_Float(nan, Double.POSITIVE_INFINITY));
        t.same("compare_Float -0 0", Rt.EQ, Utils.compare_Float(-0.0, 0.0));
        t.same("compare_Char", Rt.LT, Utils.compare_Char('a', 'b'));
        t.same("equal_Int", Boolean.TRUE, Utils.equal_Int(4, 4));
        t.same("equal_Float NaN", Boolean.FALSE, Utils.equal_Float(nan, nan));
        t.same("notEqual_Float NaN", Boolean.TRUE, Utils.notEqual_Float(nan, nan));
        t.same("equal_Char", Boolean.TRUE, Utils.equal_Char('x', 'x'));
        t.same("notEqual_Int", Boolean.TRUE, Utils.notEqual_Int(1, 2));
        t.same("notEqual_Char", Boolean.FALSE, Utils.notEqual_Char('x', 'x'));
        t.same("lt_Int", Boolean.TRUE, Utils.lt_Int(-1, 0));
        t.same("lt_Float NaN", Boolean.FALSE, Utils.lt_Float(nan, 0));
        t.same("lt_Char", Boolean.TRUE, Utils.lt_Char('a', 0x10FFFF));
        t.same("le_Int", Boolean.TRUE, Utils.le_Int(0, 0));
        t.same("le_Float", Boolean.TRUE, Utils.le_Float(-0.0, 0.0));
        t.same("le_Char", Boolean.FALSE, Utils.le_Char('b', 'a'));
        t.same("gt_Int", Boolean.FALSE, Utils.gt_Int(0, 0));
        t.same("gt_Float NaN", Boolean.FALSE, Utils.gt_Float(nan, 0));
        t.same("gt_Char", Boolean.TRUE, Utils.gt_Char('b', 'a'));
        t.same("ge_Int", Boolean.TRUE, Utils.ge_Int(1, 0));
        t.same("ge_Float", Boolean.TRUE, Utils.ge_Float(1, 1));
        t.same("ge_Char", Boolean.TRUE, Utils.ge_Char('a', 'a'));

        t.done();
    }
}
