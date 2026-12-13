package kernel;

import eco.kernel.elm.Bytes;
import eco.kernel.elm.JsArray;
import eco.kernel.elm.Json;
import eco.kernel.elm.List;
import eco.kernel.elm.Parser;
import eco.runtime.Closure;
import eco.runtime.ElmChar;
import eco.runtime.ListOps;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.util.function.Function;
import kernel.support.KT;
import kernel.support.KindedFn;
import kernel.support.TypedFn;

/**
 * Sub-plan 04 (plans/jvm-phase4-04-kernel-callbacks.md): every higher-order kernel gives the same result
 * with a callback of the kinds it holds (its typed entry is taken: {@link TypedFn#typedHits}, no boxed
 * call), with a callback of other kinds (the base entries' fallback, closures.md §2) and with a callback
 * that has only boxed entries ({@link Closure#ofFn1}); and the expected value is spelled out.
 */
public final class CallbackKindsTest {
    private CallbackKindsTest() {}

    private static KT t;

    /**
     * Runs {@code run} with {@code typed} (stage {@code sig}), {@code other} and {@code boxed}, each must
     * show {@code want}; with {@code typed} every call must go through its typed entry.
     */
    private static void three(String what, String want, Closure typed, Closure other, Closure boxed,
                              Function<Closure, Object> run) {
        TypedFn.reset();
        t.shows(what + " [typed]", want, run.apply(typed));
        boolean none = what.endsWith(" empty");
        t.ok(what + " [typed]: typed entry taken (" + TypedFn.typedHits + " typed, " + TypedFn.boxedHits + " boxed)",
                none ? TypedFn.typedHits == 0 && TypedFn.boxedHits == 0
                        : TypedFn.typedHits > 0 && TypedFn.boxedHits <= (learnsResultKind(what) ? 1 : 0));
        TypedFn.reset();
        t.shows(what + " [other kinds]", want, run.apply(other));
        t.shows(what + " [boxed only]", want, run.apply(boxed));
    }

    /**
     * A kernel that does not know its callback's result kind asks the first call for a boxed result and
     * the rest for that result's kind: one call through the base entries when the callback's own result
     * is primitive.
     */
    private static boolean learnsResultKind(String what) {
        return what.startsWith("ListOps.map ") || what.startsWith("ListOps.indexedMap ") || what.startsWith("List.sortBy ");
    }

    private static void one(String what, String want, String sig, String otherSig, Closure.Fn1 f,
                            Function<Closure, Object> run) {
        three(what, want, TypedFn.of1(sig, f), TypedFn.of1(otherSig, f), Closure.ofFn1(f), run);
    }

    private static void two(String what, String want, String sig, String otherSig, Closure.Fn2 f,
                            Function<Closure, Object> run) {
        three(what, want, TypedFn.of2(sig, f), TypedFn.of2(otherSig, f), Closure.ofFn2(f), run);
    }

    /**
     * Runs {@code run} with a closure that states its result kind ({@link KindedFn}, stage {@code sig}):
     * it must show {@code want} with every call through the typed entry, none boxed, the first included.
     */
    private static void kinded(String what, String want, Closure k, Function<Closure, Object> run) {
        TypedFn.reset();
        t.shows(what + " [kind stated]", want, run.apply(k));
        t.ok(what + " [kind stated]: typed entries only (" + TypedFn.typedHits + " typed, " + TypedFn.boxedHits + " boxed)",
                TypedFn.typedHits > 0 && TypedFn.boxedHits == 0);
    }

    private static long code(Object c) {
        return ((ElmChar) c).code;
    }

    public static void main(String[] args) {
        t = KT.start("CallbackKindsTest");
        Object abc = KT.s("ab9😀c");

        // --- String ---------------------------------------------------------------------------------
        one("String.map", "\"AB9😀C\"", "C_C", "C_O",
                c -> ElmChar.of(Character.toUpperCase(((ElmChar) c).code)), f -> eco.kernel.elm.String.map(f, abc));
        one("String.filter", "\"9\"", "C_O", "C_C",
                c -> Character.isDigit(((ElmChar) c).code), f -> eco.kernel.elm.String.filter(f, abc));
        one("String.any", "True", "C_O", "C_J", c -> code(c) == 0x1F600, f -> eco.kernel.elm.String.any(f, abc));
        one("String.all", "False", "C_O", "C_J", c -> code(c) < 128, f -> eco.kernel.elm.String.all(f, abc));
        Closure.Fn2 hash = (c, acc) -> Long.valueOf(KT.l(acc) * 31 + code(c));
        long h = 7;
        for (int cp : new int[] {'a', 'b', '9', 0x1F600, 'c'}) {
            h = h * 31 + cp;
        }
        long hr = 7;
        for (int cp : new int[] {'c', 0x1F600, '9', 'b', 'a'}) {
            hr = hr * 31 + cp;
        }
        final long hl = h;
        final long hrr = hr;
        two("String.foldl Int acc", Long.toString(hl), "CJ_J", "CO_O", hash,
                f -> eco.kernel.elm.String.foldl(f, KT.i(7), abc));
        two("String.foldr Int acc", Long.toString(hrr), "CJ_J", "JJ_J", hash,
                f -> eco.kernel.elm.String.foldr(f, KT.i(7), abc));
        two("String.foldl$OJO_J", Long.toString(hl), "CJ_J", "CO_O", hash,
                f -> eco.kernel.elm.String.foldl$OJO_J(f, 7, abc));
        two("String.foldr$OJO_J", Long.toString(hrr), "CJ_J", "CO_O", hash,
                f -> eco.kernel.elm.String.foldr$OJO_J(f, 7, abc));
        two("String.foldl Float acc", "10.5f", "CD_D", "CO_O", (c, acc) -> (Double) acc + 2.1,
                f -> eco.kernel.elm.String.foldl(f, KT.f(0.0), KT.s("abcde")));
        two("String.foldl Char acc", "'c'", "CC_C", "CO_O", (c, acc) -> code(c) > code(acc) ? c : acc,
                f -> eco.kernel.elm.String.foldl(f, KT.c('a'), KT.s("acb")));
        two("String.foldr String acc", "\"cba\"", "CO_O", "CJ_J",
                (c, acc) -> KT.s(((String) (acc == KT.NIL ? "" : acc)) + Character.toString(((ElmChar) c).code)),
                f -> eco.kernel.elm.String.foldr(f, KT.NIL, KT.s("abc")));
        two("String.foldl empty", "41", "CJ_J", "CO_O", hash, f -> eco.kernel.elm.String.foldl(f, KT.i(41), KT.NIL));

        // --- Parser ----------------------------------------------------------------------------------
        one("Parser.isSubChar", "2", "C_O", "C_C", c -> code(c) == 'b', f -> Parser.isSubChar(f, 1, KT.s("abc")));
        one("Parser.isSubChar emoji", "2", "C_O", "J_O", c -> code(c) == 0x1F600,
                f -> Parser.isSubChar(f, 0, KT.s("😀x")));

        // --- JsArray ---------------------------------------------------------------------------------
        one("JsArray.initialize_Int_Int", "#[100,121,144]", "J_J", "J_O", i -> KT.l(i) * KT.l(i),
                f -> JsArray.initialize_Int_Int(3, 10, f));
        one("JsArray.initialize_Int (Int results)", "#[100,121,144]", "J_O", "J_J", i -> KT.l(i) * KT.l(i),
                f -> JsArray.initialize_Int(3, 10, f));
        one("JsArray.initialize_Int_Float", "#[5.0f,5.5f]", "J_D", "J_O", i -> KT.l(i) / 2.0,
                f -> JsArray.initialize_Int_Float(2, 10, f));
        one("JsArray.initialize_Int_Char", "#['a','b']", "J_C", "J_O", i -> ElmChar.of((int) KT.l(i)),
                f -> JsArray.initialize_Int_Char(2, 'a', f));
        one("JsArray.initialize (Strings)", "#[\"1\",\"2\"]", "J_O", "J_J", i -> KT.s(Long.toString(KT.l(i))),
                f -> JsArray.initialize(KT.i(2), KT.i(1), f));
        Object longs = JsArray.initialize_Int_Int(4, 1, Closure.ofFn1(i -> i));
        Object doubles = JsArray.initialize_Int_Float(3, 1, Closure.ofFn1(i -> KT.l(i) + 0.5));
        Object chars = JsArray.initialize_Int_Char(3, 'x', Closure.ofFn1(i -> ElmChar.of((int) KT.l(i))));
        Object strs = JsArray.initialize(KT.i(3), KT.i(1), Closure.ofFn1(i -> KT.s("s" + KT.l(i))));
        one("JsArray.map_Int long[]", "#[2,4,6,8]", "J_J", "J_O", x -> KT.l(x) * 2, f -> JsArray.map_Int(f, longs));
        one("JsArray.map long[] -> Float", "#[1.0f,2.0f,3.0f,4.0f]", "J_O", "J_D", x -> (double) KT.l(x),
                f -> JsArray.map(f, longs));
        one("JsArray.map_Float double[]", "#[3.0f,5.0f,7.0f]", "D_D", "D_O", x -> (Double) x * 2,
                f -> JsArray.map_Float(f, doubles));
        one("JsArray.map_Char int[]", "#['X','Y','Z']", "C_C", "C_O",
                x -> ElmChar.of(Character.toUpperCase(((ElmChar) x).code)), f -> JsArray.map_Char(f, chars));
        one("JsArray.map_Int Object[]", "#[2,2,2]", "O_J", "O_D", x -> (long) ((String) x).length(),
                f -> JsArray.map_Int(f, strs));
        one("JsArray.map double[] -> Bool", "#[False,True,True]", "D_O", "D_D", x -> (Double) x > 2,
                f -> JsArray.map(f, doubles));
        two("JsArray.indexedMap_Int_Int", "#[10,22,36,52]", "JJ_J", "JJ_O", (i, x) -> KT.l(i) * KT.l(x),
                f -> JsArray.indexedMap_Int_Int(f, 10, longs));
        two("JsArray.indexedMap_Int double[]", "#[\"0:1.5\",\"1:2.5\",\"2:3.5\"]", "JD_O", "JD_D",
                (i, x) -> KT.s(KT.l(i) + ":" + x), f -> JsArray.indexedMap_Int(f, 0, doubles));
        two("JsArray.indexedMap_Int_Char int[]", "#['x','z','|']", "JC_C", "JC_O",
                (i, x) -> ElmChar.of(((ElmChar) x).code + (int) KT.l(i)), f -> JsArray.indexedMap_Int_Char(f, 0, chars));
        two("JsArray.indexedMap Object[]", "#[\"5s1\",\"6s2\",\"7s3\"]", "JO_O", "JO_J",
                (i, x) -> KT.s(KT.l(i) + (String) x), f -> JsArray.indexedMap(f, KT.i(5), strs));
        Closure.Fn2 sub = (x, acc) -> KT.l(acc) * 10 + KT.l(x);
        two("JsArray.foldl long[] Int acc", "1234", "JJ_J", "JO_O", sub, f -> JsArray.foldl(f, KT.i(0), longs));
        two("JsArray.foldr long[] Int acc", "4321", "JJ_J", "OJ_J", sub, f -> JsArray.foldr(f, KT.i(0), longs));
        two("JsArray.foldl$OJO_J", "1234", "JJ_J", "JO_O", sub, f -> JsArray.foldl$OJO_J(f, 0, longs));
        two("JsArray.foldr$OJO_J", "4321", "JJ_J", "JO_O", sub, f -> JsArray.foldr$OJO_J(f, 0, longs));
        two("JsArray.foldl double[] Float acc", "7.5f", "DD_D", "DO_O", (x, acc) -> (Double) x + (Double) acc,
                f -> JsArray.foldl(f, KT.f(0), doubles));
        two("JsArray.foldr$ODO_D", "7.5f", "DD_D", "DO_O", (x, acc) -> (Double) x + (Double) acc,
                f -> KT.f(JsArray.foldr$ODO_D(f, 0, doubles)));
        two("JsArray.foldl int[] String acc", "\"zyx\"", "CO_O", "CC_C",
                (x, acc) -> KT.s(Character.toString(((ElmChar) x).code) + (acc == KT.NIL ? "" : (String) acc)),
                f -> JsArray.foldl(f, KT.NIL, chars));
        two("JsArray.foldl int[] Char acc", "'z'", "CC_C", "CO_O", (x, acc) -> code(x) > code(acc) ? x : acc,
                f -> JsArray.foldl(f, KT.c('a'), chars));
        two("JsArray.foldl Object[] Int acc", "6", "OJ_J", "JO_O",
                (x, acc) -> KT.l(acc) + ((String) x).length(), f -> JsArray.foldl(f, KT.i(0), strs));
        two("JsArray.foldl empty", "9", "JJ_J", "JO_O", sub, f -> JsArray.foldl(f, KT.i(9), JsArray.empty()));
        t.eq("JsArray.unsafeGet_Int$JO_J", 3L, JsArray.unsafeGet_Int$JO_J(2, longs));
        t.eq("JsArray.unsafeGet_Int$JO_D", 2.5, JsArray.unsafeGet_Int$JO_D(1, doubles));
        t.eq("JsArray.unsafeGet_Int$JO_C", (int) 'z', JsArray.unsafeGet_Int$JO_C(2, chars));
        t.throwsA("JsArray.unsafeGet_Int$JO_J out of range", ArrayIndexOutOfBoundsException.class,
                () -> JsArray.unsafeGet_Int$JO_J(4, longs));

        // --- Json, Bytes -----------------------------------------------------------------------------
        one("Json.addEntry_Int", "7", "J_O", "J_J", x -> x,
                f -> ((eco.runtime.Custom) Json.addEntry_Int(f, 7, KT.NIL)).get(0));
        one("Json.addEntry_Float", "1.5f", "D_O", "D_D", x -> x,
                f -> ((eco.runtime.Custom) Json.addEntry_Float(f, 1.5, KT.NIL)).get(0));
        one("Json.addEntry_Char", "'q'", "C_O", "C_C", x -> x,
                f -> ((eco.runtime.Custom) Json.addEntry_Char(f, 'q', KT.NIL)).get(0));
        two("Bytes.decode", "\"Just 0\"", "OJ_O", "JJ_O",
                (b, off) -> Shapes.tuple2(off, KT.s("Just " + KT.l(off))),
                f -> ((eco.runtime.Custom) Bytes.decode(f, KT.NIL)).get(0));

        // --- ListOps and List ------------------------------------------------------------------------
        Object ints = KT.ints(3, 1, 2);
        Object floats = KT.list(KT.f(1.5), KT.f(0.5));
        Object cs = KT.list(KT.c('b'), KT.c('a'));
        Object ss = KT.list(KT.s("bb"), KT.s("a"), KT.s("ccc"));
        one("ListOps.map Int -> Int", "[6,2,4]", "J_J", "J_O", x -> KT.l(x) * 2, f -> ListOps.map(f, ints));
        one("ListOps.map Int -> String", "[\"3\",\"1\",\"2\"]", "J_O", "J_J", x -> KT.s(x.toString()), f -> ListOps.map(f, ints));
        one("ListOps.map Float -> Float", "[3.0f,1.0f]", "D_D", "D_O", x -> (Double) x * 2, f -> ListOps.map(f, floats));
        one("ListOps.map Char -> Char", "['B','A']", "C_C", "C_O",
                x -> ElmChar.of(Character.toUpperCase(((ElmChar) x).code)), f -> ListOps.map(f, cs));
        one("ListOps.map String -> Int", "[2,1,3]", "O_J", "O_D", x -> (long) ((String) x).length(), f -> ListOps.map(f, ss));
        one("ListOps.map empty", "<>", "J_J", "J_O", x -> x, f -> ListOps.map(f, KT.NIL));
        two("ListOps.indexedMap Int -> Int", "[0,1,4]", "JJ_J", "JJ_O", (i, x) -> KT.l(i) * KT.l(x),
                f -> ListOps.indexedMap(f, ints));
        two("ListOps.indexedMap String -> String", "[\"0bb\",\"1a\",\"2ccc\"]", "JO_O", "JO_J",
                (i, x) -> KT.s(KT.l(i) + (String) x), f -> ListOps.indexedMap(f, ss));
        one("ListOps.filter", "[3,2]", "J_O", "J_J", x -> KT.l(x) > 1, f -> ListOps.filter(f, ints));
        one("ListOps.any", "True", "C_O", "C_C", x -> code(x) == 'a', f -> ListOps.any(f, cs));
        one("ListOps.all", "False", "J_O", "J_J", x -> KT.l(x) > 1, f -> ListOps.all(f, ints));
        two("ListOps.foldl Int acc", "312", "JJ_J", "JO_O", sub, f -> ListOps.foldl(f, KT.i(0), ints));
        two("ListOps.foldr Int acc", "213", "JJ_J", "OJ_J", sub, f -> ListOps.foldr(f, KT.i(0), ints));
        two("ListOps.foldl Float acc", "2.0f", "DD_D", "DO_O", (x, acc) -> (Double) x + (Double) acc,
                f -> ListOps.foldl(f, KT.f(0), floats));
        two("ListOps.foldl String elems Int acc", "6", "OJ_J", "JO_O", (x, acc) -> KT.l(acc) + ((String) x).length(),
                f -> ListOps.foldl(f, KT.i(0), ss));
        two("ListOps.foldr Char acc", "'b'", "CC_C", "CO_O", (x, acc) -> code(x) > code(acc) ? x : acc,
                f -> ListOps.foldr(f, KT.c('0'), cs));
        two("ListOps.foldl empty", "5", "JJ_J", "JO_O", sub, f -> ListOps.foldl(f, KT.i(5), KT.NIL));
        two("ListOps.mapN 2", "[4,3]", "JJ_O", "JJ_J", (x, y) -> KT.l(x) + KT.l(y),
                f -> ListOps.mapN(f, new Object[] {ints, KT.ints(1, 2)}));
        // Closures stating their result kind (Closure.resultKind): no first boxed call to learn it.
        kinded("ListOps.map Int -> Int", "[6,2,4]", KindedFn.of1("J_J", x -> KT.l(x) * 2), f -> ListOps.map(f, ints));
        kinded("ListOps.map Float -> Float", "[3.0f,1.0f]", KindedFn.of1("D_D", x -> (Double) x * 2),
                f -> ListOps.map(f, floats));
        kinded("ListOps.map Char -> Char", "['B','A']",
                KindedFn.of1("C_C", x -> ElmChar.of(Character.toUpperCase(((ElmChar) x).code))), f -> ListOps.map(f, cs));
        kinded("ListOps.map String -> Int", "[2,1,3]", KindedFn.of1("O_J", x -> (long) ((String) x).length()),
                f -> ListOps.map(f, ss));
        kinded("ListOps.map Int -> String", "[\"3\",\"1\",\"2\"]", KindedFn.of1("J_O", x -> KT.s(x.toString())),
                f -> ListOps.map(f, ints));
        kinded("ListOps.indexedMap Int -> Int", "[0,1,4]", KindedFn.of2("JJ_J", (i, x) -> KT.l(i) * KT.l(x)),
                f -> ListOps.indexedMap(f, ints));
        kinded("ListOps.indexedMap Float -> Float", "[0.0f,0.5f]", KindedFn.of2("JD_D", (i, x) -> KT.l(i) * (Double) x),
                f -> ListOps.indexedMap(f, floats));
        kinded("ListOps.mapN 2 Int -> Int", "[4,3]", KindedFn.of2("JJ_J", (x, y) -> KT.l(x) + KT.l(y)),
                f -> ListOps.mapN(f, new Object[] {ints, KT.ints(1, 2)}));
        kinded("ListOps.mapN 2 Float -> Float", "[3.0f,1.0f]", KindedFn.of2("DD_D", (x, y) -> (Double) x + (Double) y),
                f -> ListOps.mapN(f, new Object[] {floats, floats}));
        kinded("ListOps.mapN 2 Int Char -> Char", "['c','b']", KindedFn.of2("JC_C", (x, y) -> ElmChar.of((int) code(y) + 1)),
                f -> ListOps.mapN(f, new Object[] {ints, cs}));
        kinded("ListOps.mapN 2 String Int -> Int", "[3,2]", KindedFn.of2("OJ_J", (x, y) -> ((String) x).length() + KT.l(y)),
                f -> ListOps.mapN(f, new Object[] {ss, KT.ints(1, 1)}));
        t.shows("ListOps.mapN 2 Float Float -> Int, a closure overriding no typed entry (base DD_J)", "[1,0]",
                ListOps.mapN(new Closure.Of2(Closure.KIND_INT) {
                    @Override
                    public Object call2(Object a, Object b) {
                        return Long.valueOf((long) ((Double) a).doubleValue());
                    }
                }, new Object[] {floats, floats}));
        Closure.Fn2 cmp = (a, b) -> Rt.cmp3(a, b) < 0 ? Rt.LT : Rt.cmp3(a, b) > 0 ? Rt.GT : Rt.EQ;
        two("ListOps.sortWith", "[1,2,3]", "JJ_O", "JO_O", cmp, f -> ListOps.sortWith(f, ints));
        two("List.sortWith", "[1,2,3]", "JJ_O", "JO_O", cmp, f -> List.sortWith(f, ints));
        two("List.map2", "[4,3]", "JJ_O", "JO_O", (x, y) -> KT.l(x) + KT.l(y),
                f -> List.map2(f, ints, KT.ints(1, 2)));
        kinded("ListOps.sortWith Float", "[0.5f,1.5f]", KindedFn.of2("DD_O", cmp), f -> ListOps.sortWith(f, floats));
        kinded("ListOps.sortWith Char", "['a','b']", KindedFn.of2("CC_O", cmp), f -> ListOps.sortWith(f, cs));
        kinded("List.map2 Float Char -> String", "[\"1.5b\",\"0.5a\"]",
                KindedFn.of2("DC_O", (x, y) -> KT.s((Double) x + Character.toString((int) code(y)))),
                f -> List.map2(f, floats, cs));
        kinded("List.map2 Char Int -> Bool", "[False,True]", KindedFn.of2("CJ_O", (x, y) -> code(x) - 'a' + 1 == KT.l(y)),
                f -> List.map2(f, cs, KT.ints(1, 1)));
        one("List.sortBy Int keys", "[3,2,1]", "J_J", "J_O", x -> -KT.l(x), f -> List.sortBy(f, ints));
        one("List.sortBy Float keys", "[0.5f,1.5f]", "D_D", "D_O", x -> x, f -> List.sortBy(f, floats));
        one("List.sortBy Char keys", "['a','b']", "C_C", "C_O", x -> x, f -> List.sortBy(f, cs));
        one("List.sortBy String keys stable", "[\"a\",\"bb\",\"ccc\"]", "O_J", "O_D", x -> (long) ((String) x).length(),
                f -> List.sortBy(f, ss));
        one("List.sortBy NaN keys", "[1,2,3]", "J_D", "J_O", x -> Double.NaN, f -> List.sortBy(f, KT.ints(1, 2, 3)));
        t.done();
    }
}
