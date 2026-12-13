package runtime;

import static runtime.support.V.*;

import eco.runtime.Closure;
import eco.runtime.Rt;
import eco.runtime.Shapes;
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
        t.ok("Empty == zero-length String", Structural.equal(NIL, s("")));
        t.ok("zero-length String == Empty", Structural.equal(s(""), NIL));
        t.ok("Empty /= non-empty String", !Structural.equal(NIL, s("a")));
        t.ok("NullCons by tag", Structural.equal(ctor(3), ctor(3)));
        t.ok("different NullCons", !Structural.equal(ctor(3), ctor(4)));
        t.ok("NullCons vs Empty", !Structural.equal(ctor(0), NIL));
        t.ok("constant vs object", !Structural.equal(NIL, list(i(1))));

        // Strings.
        t.ok("String content", Structural.equal(s("abc"), s(new String("abc"))));
        t.ok("String unequal", !Structural.equal(s("abc"), s("abd")));
        t.ok("astral String", Structural.equal(s("a😀"), s("a😀")));

        // Containers.
        t.ok("lists", Structural.equal(list(i(1), i(2), i(3)), list(i(1), i(2), i(3))));
        t.ok("lists of different length", !Structural.equal(list(i(1), i(2)), list(i(1), i(2), i(3))));
        t.ok("lists differ late", !Structural.equal(list(i(1), i(2)), list(i(1), i(3))));
        t.ok("[] /= [1]", !Structural.equal(NIL, list(i(1))));
        t.ok("tuples", Structural.equal(t2(i(1), s("a")), t2(i(1), s("a"))));
        t.ok("tuple3", !Structural.equal(t3(i(1), s("a"), c('x')), t3(i(1), s("a"), c('y'))));
        t.ok("records", Structural.equal(rec(i(1), s("x")), rec(i(1), s("x"))));
        t.ok("records unequal", !Structural.equal(rec(i(1), s("x")), rec(i(2), s("x"))));
        t.ok("customs", Structural.equal(ctor(1, i(1), NIL), ctor(1, i(1), NIL)));
        t.ok("customs by tag", !Structural.equal(ctor(1, i(1)), ctor(2, i(1))));
        t.ok("Just Nothing vs Nothing", !Structural.equal(just(NOTHING), NOTHING));
        t.ok("JsArray", Structural.equal(new Object[] {i(1), s("a")}, new Object[] {i(1), s("a")}));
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
        Object d1 = node(BLACK, i(2), s("b"), node(RED, i(1), s("a"), RBEMPTY, RBEMPTY), node(RED, i(3), s("c"), RBEMPTY, RBEMPTY));
        Object d2 = node(BLACK, i(1), s("a"), RBEMPTY, node(RED, i(2), s("b"), RBEMPTY, node(BLACK, i(3), s("c"), RBEMPTY, RBEMPTY)));
        Object d3 = node(BLACK, i(1), s("a"), RBEMPTY, node(RED, i(2), s("b"), RBEMPTY, RBEMPTY));
        Object d4 = node(BLACK, i(1), s("a"), RBEMPTY, node(RED, i(2), s("B"), RBEMPTY, node(BLACK, i(3), s("c"), RBEMPTY, RBEMPTY)));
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

        // Kernel values compared by content (StructuralValue), at any depth and for /=.
        t.ok("StructuralValue equal", Structural.equal(new Box(3), new Box(3)));
        t.ok("StructuralValue unequal", !Structural.equal(new Box(3), new Box(4)));
        t.ok("StructuralValue in a tuple", Structural.equal(t2(new Box(1), i(2)), t2(new Box(1), i(2))));
        t.ok("StructuralValue in a list", Structural.equal(list(new Box(1), new Box(2)), list(new Box(1), new Box(2))));
        t.ok("StructuralValue in a list, unequal", !Structural.equal(list(new Box(1)), list(new Box(2))));
        t.ok("StructuralValue against another class", !Structural.equal(new Box(1), i(1)));
        t.eq("StructuralValue through Rt.valueEq", 1, Rt.valueEq(just(new Box(5)), just(new Box(5))));

        // A registered equality for Customs with reserved tags (as elm/json's Values use).
        Structural.registerCustomEquality(0xFFE0, 0xFFE1, (a, b) ->
                Rt.unboxInt(((eco.runtime.Custom) a).get(0)) % 10 == Rt.unboxInt(((eco.runtime.Custom) b).get(0)) % 10);
        Object r3 = Rt.custom(0xFFE0, new Object[] {i(3)});
        Object r13 = Rt.custom(0xFFE1, new Object[] {i(13)});
        Object r4 = Rt.custom(0xFFE0, new Object[] {i(4)});
        t.ok("custom equality across tags of the range", Structural.equal(r3, r13));
        t.ok("custom equality unequal", !Structural.equal(r3, r4));
        t.ok("custom equality nested in a record", Structural.equal(Rt.record(new Object[] {r3, i(1)}), Rt.record(new Object[] {r13, i(1)})));
        t.ok("tags outside the range compare structurally", !Structural.equal(Rt.custom(0xFFE2, new Object[] {i(3)}), Rt.custom(0xFFE2, new Object[] {i(13)})));
        t.ok("one tag outside the range", !Structural.equal(r3, Rt.custom(5, new Object[] {i(3)})));
        Structural.registerCustomEquality(0xFFE0, 0xFFE1, (a, b) -> false);
        t.ok("a later registration of the range replaces it", !Structural.equal(r3, Rt.custom(0xFFE0, new Object[] {i(3)})));

        // The Rt entry used by eco.value.eq.
        t.eq("Rt.valueEq true", 1, Rt.valueEq(list(i(1)), list(i(1))));
        t.eq("Rt.valueEq false", 0, Rt.valueEq(list(i(1)), list(i(2))));
        t.done();
    }

    /** A kernel value compared by its key. */
    private static final class Box implements eco.runtime.StructuralValue {
        final int key;

        Box(int key) {
            this.key = key;
        }

        @Override
        public boolean structEquals(Object other) {
            return other instanceof Box b && b.key == key;
        }
    }

    private static Object cons(Object h, Object tl) {
        return Shapes.cons(h, tl);
    }
}
