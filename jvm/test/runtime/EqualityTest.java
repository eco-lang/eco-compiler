package runtime;

import static runtime.support.V.*;

import eco.runtime.Closure;
import eco.runtime.Rt;
import eco.runtime.Structural;
import runtime.support.T;

/** Structural equality (R3 §6; elm-kernel-cpp/src/core/Utils.cpp equal/eqHelp, UtilsExports.cpp). */
public final class EqualityTest {
    private EqualityTest() {}

    public static void main(String[] args) {
        T t = T.start("EqualityTest");
        double nan = Double.NaN;

        // Primitives.
        t.ok("Int", Structural.equal(i(5), i(5)));
        t.ok("Int unequal", !Structural.equal(i(5), i(6)));
        t.ok("Float IEEE", Structural.equal(f(0.0), f(-0.0)));
        t.ok("Float NaN unequal (two objects)", !Structural.equal(f(nan), f(nan)));
        Object oneNan = f(nan);
        t.ok("the same NaN object is equal (identity first)", Structural.equal(oneNan, oneNan));
        t.ok("Char", Structural.equal(c(0x1F600), c(0x1F600)));
        t.ok("Char unequal", !Structural.equal(c('a'), c('b')));
        t.ok("Int vs Float never equal", !Structural.equal(i(1), f(1.0)));

        // Constants.
        t.ok("True == True", Structural.equal(b(true), b(true)));
        t.ok("True /= False", !Structural.equal(b(true), b(false)));
        t.ok("Empty == Empty", Structural.equal(NIL, NIL));
        t.ok("Empty == zero-length String", Structural.equal(NIL, ""));
        t.ok("zero-length String == Empty", Structural.equal("", NIL));
        t.ok("Empty /= non-empty String", !Structural.equal(NIL, "a"));
        t.ok("NullCons by tag", Structural.equal(ctor(3), ctor(3)));
        t.ok("different NullCons", !Structural.equal(ctor(3), ctor(4)));
        t.ok("NullCons vs Empty", !Structural.equal(ctor(0), NIL));
        t.ok("constant vs object", !Structural.equal(NIL, list(i(1))));

        // Strings.
        t.ok("String content", Structural.equal("abc", new String("abc")));
        t.ok("String unequal", !Structural.equal("abc", "abd"));
        t.ok("astral String", Structural.equal("a😀", "a😀"));

        // Containers.
        t.ok("lists", Structural.equal(list(i(1), i(2), i(3)), list(i(1), i(2), i(3))));
        t.ok("lists of different length", !Structural.equal(list(i(1), i(2)), list(i(1), i(2), i(3))));
        t.ok("lists differ late", !Structural.equal(list(i(1), i(2)), list(i(1), i(3))));
        t.ok("[] /= [1]", !Structural.equal(NIL, list(i(1))));
        t.ok("tuples", Structural.equal(t2(i(1), "a"), t2(i(1), "a")));
        t.ok("tuple3", !Structural.equal(t3(i(1), "a", c('x')), t3(i(1), "a", c('y'))));
        t.ok("records", Structural.equal(rec(i(1), "x"), rec(i(1), "x")));
        t.ok("records unequal", !Structural.equal(rec(i(1), "x"), rec(i(2), "x")));
        t.ok("customs", Structural.equal(ctor(1, i(1), NIL), ctor(1, i(1), NIL)));
        t.ok("customs by tag", !Structural.equal(ctor(1, i(1)), ctor(2, i(1))));
        t.ok("Just Nothing vs Nothing", !Structural.equal(just(NOTHING), NOTHING));
        t.ok("JsArray", Structural.equal(new Object[] {i(1), "a"}, new Object[] {i(1), "a"}));
        t.ok("JsArray length", !Structural.equal(new Object[] {i(1)}, new Object[] {i(1), i(2)}));

        // A NaN inside a container is a raw Float slot natively: IEEE, even the same object.
        t.ok("(nan,1) built twice is unequal", !Structural.equal(t2(f(nan), i(1)), t2(f(nan), i(1))));
        t.ok("(x,1) with one NaN object is still unequal", !Structural.equal(t2(oneNan, i(1)), t2(oneNan, i(1))));
        Object pair = t2(oneNan, i(1));
        t.ok("the same tuple is equal", Structural.equal(pair, pair));
        Object shared = list(f(nan));
        t.ok("a shared NaN list inside two tuples is equal (identity below)",
                Structural.equal(t2(shared, i(1)), t2(shared, i(1))));
        t.ok("-0 == 0 inside", Structural.equal(list(f(-0.0)), list(f(0.0))));

        // Functions: False, not a crash (eco-divergence/FunctionEqualityFalseTest).
        Object fn = Closure.ofFn1(x -> x);
        t.ok("the same function object is equal (identity)", Structural.equal(fn, fn));
        t.ok("two functions are unequal", !Structural.equal(fn, Closure.ofFn1(x -> x)));
        t.ok("functions inside are unequal", !Structural.equal(just(fn), just(Closure.ofFn1(x -> x))));

        // Dict: by in-order entries, not tree shape or colour.
        Object d1 = node(BLACK, i(2), "b", node(RED, i(1), "a", RBEMPTY, RBEMPTY), node(RED, i(3), "c", RBEMPTY, RBEMPTY));
        Object d2 = node(BLACK, i(1), "a", RBEMPTY, node(RED, i(2), "b", RBEMPTY, node(BLACK, i(3), "c", RBEMPTY, RBEMPTY)));
        Object d3 = node(BLACK, i(1), "a", RBEMPTY, node(RED, i(2), "b", RBEMPTY, RBEMPTY));
        Object d4 = node(BLACK, i(1), "a", RBEMPTY, node(RED, i(2), "B", RBEMPTY, node(BLACK, i(3), "c", RBEMPTY, RBEMPTY)));
        t.ok("Dicts of different shape, same entries", Structural.equal(d1, d2));
        t.ok("Dict with fewer entries", !Structural.equal(d1, d3));
        t.ok("Dict with a different value", !Structural.equal(d1, d4));
        t.ok("Dicts inside Sets (Set_elm_builtin wraps the Dict)", Structural.equal(ctor(0, d1), ctor(0, d2)));
        t.ok("empty Dicts", Structural.equal(RBEMPTY, RBEMPTY));
        t.ok("empty vs non-empty Dict", !Structural.equal(RBEMPTY, d1));

        // Long and deep values do not overflow the stack.
        Object longList = NIL;
        Object longList2 = NIL;
        for (int k = 0; k < 1_000_000; k++) {
            longList = cons(i(k), longList);
            longList2 = cons(i(k), longList2);
        }
        t.ok("a million-element list", Structural.equal(longList, longList2));
        Object deep = NIL;
        Object deep2 = NIL;
        for (int k = 0; k < 200_000; k++) {
            deep = just(deep);
            deep2 = just(deep2);
        }
        t.ok("200000 nested Justs", Structural.equal(deep, deep2));
        t.ok("nested Justs unequal at the bottom", !Structural.equal(just(deep), just(just(deep2))));

        // The Rt entry used by eco.value.eq.
        t.eq("Rt.valueEq true", 1, Rt.valueEq(list(i(1)), list(i(1))));
        t.eq("Rt.valueEq false", 0, Rt.valueEq(list(i(1)), list(i(2))));
        t.done();
    }

    private static Object cons(Object h, Object tl) {
        return new eco.runtime.Cons(h, tl);
    }
}
