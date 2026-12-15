package kernel;

import static kernel.support.KT.*;

import eco.kernel.eco.ValueHash;
import eco.kernel.elm.JsArray;
import eco.kernel.elm.json.ElmArrays;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.JsArrays;
import eco.runtime.Printer;
import eco.runtime.Shapes;
import eco.runtime.Structural;
import eco.runtime.Tuple2;
import java.util.ArrayList;
import kernel.support.KT;

/**
 * eco.kernel.elm.JsArray on typed storage (phase 4 G10, design_docs/jvm-backend/values-and-shapes.md §7): an Int
 * array is a {@code long[]}, a Float array a {@code double[]}, a Char array an {@code int[]}, every other
 * array an {@code Object[]}; the empty array is one shared zero-length {@code Object[]} (not Empty).
 * Every kernel and typed variant against every kind: the result's class (canonicity, also through
 * {@link JsArrays#verify}), its elements, copies that never write their input, foldl/foldr order
 * (element first, accumulator second), slice with JavaScript bounds, appendN caps; the JsArrays helper
 * (typed readers, builder, ill-typed demotion); equality, printing and hashing equal to the boxed
 * {@code Object[]} form they replace; large arrays; elm/core Array trees built by ElmArrays.
 */
public final class JsArrayTest {
    /** A test input: the Elm String value of Java text (EStrs.fromJava; Empty for ""). */
    private static Object es(String s) {
        return eco.runtime.EStrs.fromJava(s);
    }

    private JsArrayTest() {}

    /** The kind letter of a JsArray: J, D, C, O, or E for the shared empty array. */
    private static String k(Object a) {
        if (a == JsArray.empty()) {
            return "E";
        }
        return switch (JsArrays.kind(a)) {
            case Shapes.KIND_INT -> "J";
            case Shapes.KIND_FLOAT -> "D";
            case Shapes.KIND_CHAR -> "C";
            case Shapes.KIND_BOXED -> "O";
            default -> "?";
        };
    }

    /** {@code want} (rendering) and {@code kind} letter of {@code got}, and canonical. */
    private static void arrIs(KT t, String what, String kind, String want, Object got) {
        t.shows(what, want, got);
        t.eq(what + " kind", kind, k(got));
        boolean canonical;
        try {
            JsArrays.verify(got);
            canonical = true;
        } catch (IllegalStateException ex) {
            canonical = false;
        }
        t.ok(what + " canonical", canonical);
    }

    /** The old representation: the elements boxed in a fresh Object[] (hash and print references). */
    private static Object[] boxedForm(Object a) {
        return JsArrays.toBoxedArray(a).clone();
    }

    public static void main(String[] args) {
        KT t = KT.start("JsArrayTest");
        Object e = JsArray.empty();

        // --- empty and singleton ---------------------------------------------------------------------
        t.ok("empty is a zero-length Object[]", JsArrays.kind(e) == Shapes.KIND_BOXED && JsArrays.length(e) == 0);
        t.same("empty is shared", e, JsArray.empty());
        t.same("JsArrays.empty is the kernel's", e, JsArrays.empty());
        t.eq("length empty", 0L, JsArray.length(e));
        arrIs(t, "singleton boxed", "O", "#[\"x\"]", JsArray.singleton("x"));
        arrIs(t, "singleton of a Long", "J", "#[3]", JsArray.singleton(i(3)));
        arrIs(t, "singleton of a Double", "D", "#[0.5f]", JsArray.singleton(f(0.5)));
        arrIs(t, "singleton of an ElmChar", "C", "#['z']", JsArray.singleton(c('z')));
        arrIs(t, "singleton of a Bool", "O", "#[True]", JsArray.singleton(Boolean.TRUE));
        arrIs(t, "singleton of an array", "O", "#[#[1]]", JsArray.singleton(JsArray.singleton_Int(1)));
        arrIs(t, "singleton_Int", "J", "#[3]", JsArray.singleton_Int(3));
        arrIs(t, "singleton_Float", "D", "#[0.5f]", JsArray.singleton_Float(0.5));
        arrIs(t, "singleton_Char", "C", "#['z']", JsArray.singleton_Char('z'));
        arrIs(t, "singleton_Char astral", "C", "#['😀']", JsArray.singleton_Char(0x1F600));

        // --- initialize n offset f = [f offset .. f (offset + n - 1)] --------------------------------
        Object sq = fn1(x -> i(l(x) * l(x)));
        arrIs(t, "initialize_Int", "J", "#[4,9,16]", JsArray.initialize_Int(3, 2, sq));
        arrIs(t, "initialize_Int_Int", "J", "#[0,1]", JsArray.initialize_Int_Int(2, 0, sq));
        arrIs(t, "initialize_Int_Float", "D", "#[1.0f]", JsArray.initialize_Int_Float(1, 1, fn1(x -> f(l(x)))));
        arrIs(t, "initialize_Int_Char", "C", "#['a','b']", JsArray.initialize_Int_Char(2, 'a', fn1(x -> c((int) l(x)))));
        arrIs(t, "initialize boxed root", "J", "#[1]", JsArray.initialize(i(1), i(1), sq));
        arrIs(t, "initialize_Int of Floats", "D", "#[0.0f,1.0f]", JsArray.initialize_Int(2, 0, fn1(x -> f(l(x)))));
        arrIs(t, "initialize_Int of Strings", "O", "#[\"0\",\"1\"]", JsArray.initialize_Int(2, 0, fn1(x -> s("" + l(x)))));
        arrIs(t, "initialize_Int of Bools", "O", "#[True,False]", JsArray.initialize_Int(2, 0, fn1(x -> l(x) == 0)));
        arrIs(t, "initialize 0", "E", "#[]", JsArray.initialize_Int(0, 5, sq));
        arrIs(t, "initialize_Int_Int 0", "E", "#[]", JsArray.initialize_Int_Int(0, 5, sq));
        arrIs(t, "initialize negative size", "E", "#[]", JsArray.initialize_Int(-3, 5, sq));
        ArrayList<Object> order = new ArrayList<>();
        JsArray.initialize_Int(3, 10, fn1(x -> {
            order.add(x);
            return x;
        }));
        t.eq("initialize calls in index order", "[10, 11, 12]", order.toString());

        // --- initializeFromList max list = (array of up to max, rest) --------------------------------
        Object xs = ints(1, 2, 3, 4, 5);
        Object r = JsArray.initializeFromList_Int(3, xs);
        t.ok("initializeFromList gives a Tuple2", r instanceof Tuple2);
        t.shows("initializeFromList_Int", "(#[1,2,3],[4,5])", r);
        t.eq("initializeFromList_Int kind", "J", k(((Tuple2) r).get(0)));
        t.same("initializeFromList rest is shared", ((Cons) ((Cons) ((Cons) xs).tail()).tail()).tail(), ((Tuple2) r).get(1));
        t.shows("initializeFromList all", "(#[1,2,3,4,5],<>)", JsArray.initializeFromList_Int_Int(32, xs));
        t.eq("initializeFromList_Int_Int kind", "J", k(((Tuple2) JsArray.initializeFromList_Int_Int(32, xs)).get(0)));
        t.shows("initializeFromList 0", "(#[],[1,2,3,4,5])", JsArray.initializeFromList_Int_Char(0, xs));
        t.eq("initializeFromList 0 is the empty array", "E", k(((Tuple2) JsArray.initializeFromList_Int_Char(0, xs)).get(0)));
        t.shows("initializeFromList []", "(#[],<>)", JsArray.initializeFromList(i(32), NIL));
        Object fl = list(f(1.5), f(2));
        t.eq("initializeFromList_Int_Float kind", "D", k(((Tuple2) JsArray.initializeFromList_Int_Float(32, fl)).get(0)));
        t.shows("initializeFromList_Int_Float", "(#[1.5f,2.0f],<>)", JsArray.initializeFromList_Int_Float(32, fl));
        Object cl = list(c('x'), c('y'));
        t.eq("initializeFromList_Int_Char kind", "C", k(((Tuple2) JsArray.initializeFromList_Int_Char(32, cl)).get(0)));
        t.eq("initializeFromList boxed root of Chars", "C", k(((Tuple2) JsArray.initializeFromList(i(32), cl)).get(0)));
        t.eq("initializeFromList_Int of Strings", "O", k(((Tuple2) JsArray.initializeFromList_Int(32, list(es("a"), es("b")))).get(0)));

        // --- unsafeGet ---------------------------------------------------------------------------------
        Object a = arr(i(10), i(20), i(30));
        t.eq("arr of Longs is a long[]", "J", k(a));
        t.eq("unsafeGet_Int", 20L, JsArray.unsafeGet_Int(1, a));
        t.eq("unsafeGet boxed index", 30L, JsArray.unsafeGet(i(2), a));
        t.throwsA("unsafeGet out of range", ArrayIndexOutOfBoundsException.class, () -> JsArray.unsafeGet_Int(3, a));
        t.throwsA("unsafeGet negative", ArrayIndexOutOfBoundsException.class, () -> JsArray.unsafeGet_Int(-1, a));
        t.throwsA("unsafeGet 2^32+1 is out of range", ArrayIndexOutOfBoundsException.class, () -> JsArray.unsafeGet_Int((1L << 32) + 1, a));
        t.throwsA("unsafeGet of empty", ArrayIndexOutOfBoundsException.class, () -> JsArray.unsafeGet_Int(0, e));
        t.eq("unsafeGet Float", 2.5, JsArray.unsafeGet_Int(1, arr(f(1), f(2.5))));
        t.shows("unsafeGet Char", "'q'", JsArray.unsafeGet_Int(0, arr(c('q'))));
        t.eq("unsafeGet boxed", "b", JsArray.unsafeGet_Int(1, arr(es("a"), es("b"))));

        // The typed readers (kernel twins of unsafeGet, sub-plan 07).
        t.eq("getLong", 30L, JsArrays.getLong(a, 2));
        t.eq("getDouble", 2.5, JsArrays.getDouble(arr(f(1), f(2.5)), 1));
        t.eq("getChar", (int) 'q', JsArrays.getChar(arr(c('q')), 0));
        t.throwsA("getLong out of range", ArrayIndexOutOfBoundsException.class, () -> JsArrays.getLong(a, 3));
        t.throwsA("getDouble out of range", ArrayIndexOutOfBoundsException.class, () -> JsArrays.getDouble(arr(f(1)), -1));
        t.throwsA("getChar out of range", ArrayIndexOutOfBoundsException.class, () -> JsArrays.getChar(e, 0));

        // --- unsafeSet copies, in the array's kind -----------------------------------------------------
        Object s1 = JsArray.unsafeSet(0, i(99), a);
        arrIs(t, "unsafeSet of a Long into long[]", "J", "#[99,20,30]", s1);
        t.shows("unsafeSet leaves the input", "#[10,20,30]", a);
        t.ok("unsafeSet out of range is an unchanged copy", JsArray.unsafeSet_Int(7, 1, a) != a);
        arrIs(t, "unsafeSet out of range", "J", "#[10,20,30]", JsArray.unsafeSet_Int(-1, 1, a));
        arrIs(t, "unsafeSet_Int", "J", "#[10,20,5]", JsArray.unsafeSet_Int(2, 5, a));
        t.shows("unsafeSet_Int leaves the input", "#[10,20,30]", a);
        arrIs(t, "unsafeSet_Float", "D", "#[1.5f]", JsArray.unsafeSet_Float(0, 1.5, arr(f(0))));
        arrIs(t, "unsafeSet of a Double", "D", "#[0.0f,7.0f]", JsArray.unsafeSet(1, f(7), arr(f(0), f(1))));
        arrIs(t, "unsafeSet_Char", "C", "#['q']", JsArray.unsafeSet_Char(0, 'q', arr(c('a'))));
        arrIs(t, "unsafeSet of an ElmChar", "C", "#['q']", JsArray.unsafeSet(0, c('q'), arr(c('a'))));
        arrIs(t, "unsafeSet boxed", "O", "#[\"a\",\"z\"]", JsArray.unsafeSet(1, "z", arr("a", "b")));
        arrIs(t, "unsafeSet of empty", "E", "#[]", JsArray.unsafeSet_Int(0, 1, e));

        // --- push: the empty array takes the value's kind ----------------------------------------------
        arrIs(t, "push", "J", "#[1,2,3,4]", JsArray.push(i(4), arr(i(1), i(2), i(3))));
        arrIs(t, "push Long onto empty", "J", "#[42]", JsArray.push(i(42), e));
        arrIs(t, "push_Int onto empty", "J", "#[42]", JsArray.push_Int(42, e));
        arrIs(t, "push_Int", "J", "#[1,2]", JsArray.push_Int(2, arr(i(1))));
        arrIs(t, "push_Float onto empty", "D", "#[2.0f]", JsArray.push_Float(2, e));
        arrIs(t, "push_Float", "D", "#[1.0f,2.0f]", JsArray.push_Float(2, arr(f(1))));
        arrIs(t, "push Double", "D", "#[1.0f,2.0f]", JsArray.push(f(2), arr(f(1))));
        arrIs(t, "push_Char", "C", "#['a','b']", JsArray.push_Char('b', arr(c('a'))));
        arrIs(t, "push_Char onto empty", "C", "#['b']", JsArray.push_Char('b', e));
        arrIs(t, "push ElmChar", "C", "#['a','b']", JsArray.push(c('b'), arr(c('a'))));
        arrIs(t, "push String onto empty", "O", "#[\"s\"]", JsArray.push("s", e));
        arrIs(t, "push String", "O", "#[\"r\",\"s\"]", JsArray.push("s", arr("r")));
        t.ok("empty stays empty after push", JsArrays.length(JsArray.empty()) == 0);
        Object grown = e;
        for (int n = 0; n < 100; n++) {
            grown = JsArray.push_Int(n, grown);
        }
        t.eq("100 pushes", "J", k(grown));
        t.eq("100 pushes, last", 99L, JsArrays.getLong(grown, 99));

        // --- foldl / foldr: f element acc --------------------------------------------------------------
        Object consF = fn2((x, acc) -> Shapes.cons(x, acc));
        t.shows("foldl Int", "[3,2,1]", JsArray.foldl(consF, NIL, arr(i(1), i(2), i(3))));
        t.shows("foldr Int", "[1,2,3]", JsArray.foldr(consF, NIL, arr(i(1), i(2), i(3))));
        t.shows("foldl Float", "[2.0f,1.0f]", JsArray.foldl(consF, NIL, arr(f(1), f(2))));
        t.shows("foldr Float", "[1.0f,2.0f]", JsArray.foldr(consF, NIL, arr(f(1), f(2))));
        t.shows("foldl Char", "['b','a']", JsArray.foldl(consF, NIL, arr(c('a'), c('b'))));
        t.shows("foldr Char", "['a','b']", JsArray.foldr(consF, NIL, arr(c('a'), c('b'))));
        t.shows("foldl boxed", "[\"b\",\"a\"]", JsArray.foldl(consF, NIL, arr(es("a"), es("b"))));
        t.shows("foldr boxed", "[\"a\",\"b\"]", JsArray.foldr(consF, NIL, arr(es("a"), es("b"))));
        Object acc = es("acc");
        t.same("foldl empty is acc", acc, JsArray.foldl(consF, acc, e));
        t.same("foldr empty is acc", acc, JsArray.foldr(consF, acc, e));
        t.eq("foldl Float sum", 6.5, JsArray.foldl(fn2((x, sm) -> f((Double) x + (Double) sm)), f(0), arr(f(1), f(2), f(3.5))));

        // --- map / indexedMap: the result kind from the suffix or from the results ---------------------
        Object inc = fn1(x -> i(l(x) + 1));
        arrIs(t, "map", "J", "#[2,3]", JsArray.map(inc, arr(i(1), i(2))));
        arrIs(t, "map_Int", "J", "#[2]", JsArray.map_Int(inc, arr(i(1))));
        arrIs(t, "map Int to String", "O", "#[\"1\"]", JsArray.map(fn1(x -> s("" + l(x))), arr(i(1))));
        arrIs(t, "map String to Int", "J", "#[1,2]", JsArray.map_Int(fn1(x -> i(((String) x).length())), arr("a", "bb")));
        arrIs(t, "map_Float", "D", "#[2.0f]", JsArray.map_Float(fn1(x -> f((Double) x + 1)), arr(f(1))));
        arrIs(t, "map Int to Float", "D", "#[0.5f]", JsArray.map(fn1(x -> f(l(x) / 2.0)), arr(i(1))));
        arrIs(t, "map_Char", "C", "#['b']", JsArray.map_Char(fn1(x -> c(((ElmChar) x).code + 1)), arr(c('a'))));
        arrIs(t, "map Char to Bool", "O", "#[True]", JsArray.map(fn1(x -> ((ElmChar) x).code == 'a'), arr(c('a'))));
        arrIs(t, "map empty", "E", "#[]", JsArray.map(inc, e));
        arrIs(t, "map_Int empty", "E", "#[]", JsArray.map_Int(inc, e));
        Object pair = fn2((kk, x) -> Shapes.tuple2(kk, x));
        arrIs(t, "indexedMap_Int", "O", "#[(5,\"a\"),(6,\"b\")]", JsArray.indexedMap_Int(pair, 5, arr("a", "b")));
        arrIs(t, "indexedMap boxed offset", "O", "#[(0,\"a\")]", JsArray.indexedMap(pair, i(0), arr("a")));
        arrIs(t, "indexedMap of a long[]", "O", "#[(1,7)]", JsArray.indexedMap_Int(pair, 1, arr(i(7))));
        arrIs(t, "indexedMap of a double[]", "O", "#[(1,7.0f)]", JsArray.indexedMap_Int(pair, 1, arr(f(7))));
        arrIs(t, "indexedMap of an int[]", "O", "#[(1,'c')]", JsArray.indexedMap_Int(pair, 1, arr(c('c'))));
        Object addIdx = fn2((kk, x) -> i(l(kk) + l(x)));
        arrIs(t, "indexedMap_Int_Int", "J", "#[11,22]", JsArray.indexedMap_Int_Int(addIdx, 1, arr(i(10), i(20))));
        arrIs(t, "indexedMap_Int_Float", "D", "#[2.5f]", JsArray.indexedMap_Int_Float(fn2((kk, x) -> f(l(kk) + (Double) x)), 2, arr(f(0.5))));
        arrIs(t, "indexedMap_Int_Char", "C", "#['d']", JsArray.indexedMap_Int_Char(fn2((kk, x) -> c(((ElmChar) x).code + (int) l(kk))), 3, arr(c('a'))));
        arrIs(t, "indexedMap_Int_Int empty", "E", "#[]", JsArray.indexedMap_Int_Int(addIdx, 0, e));

        // --- slice: JavaScript Array.slice, keeps the class ---------------------------------------------
        Object five = arr(i(1), i(2), i(3), i(4), i(5));
        arrIs(t, "slice 1 3", "J", "#[2,3]", JsArray.slice_Int(1, 3, five));
        arrIs(t, "slice -2 5", "J", "#[4,5]", JsArray.slice_Int(-2, 5, five));
        arrIs(t, "slice -2 -1", "J", "#[4]", JsArray.slice_Int(-2, -1, five));
        arrIs(t, "slice 0 99", "J", "#[1,2,3,4,5]", JsArray.slice_Int(0, 99, five));
        arrIs(t, "slice -99 2", "J", "#[1,2]", JsArray.slice_Int(-99, 2, five));
        arrIs(t, "slice 3 1", "E", "#[]", JsArray.slice_Int(3, 1, five));
        arrIs(t, "slice boxed", "J", "#[3]", JsArray.slice(i(2), i(3), five));
        arrIs(t, "slice Float", "D", "#[2.0f]", JsArray.slice_Int(1, 2, arr(f(1), f(2))));
        arrIs(t, "slice Char", "C", "#['b']", JsArray.slice_Int(1, 2, arr(c('a'), c('b'))));
        arrIs(t, "slice boxed elements", "O", "#[\"b\"]", JsArray.slice_Int(1, 2, arr("a", "b")));
        arrIs(t, "slice of empty", "E", "#[]", JsArray.slice_Int(0, 3, e));

        // --- appendN n dest src: dest ++ first (n - len dest) of src -------------------------------------
        arrIs(t, "appendN", "J", "#[1,2,3,4,5]", JsArray.appendN_Int(32, arr(i(1), i(2)), arr(i(3), i(4), i(5))));
        arrIs(t, "appendN caps", "J", "#[1,2,3]", JsArray.appendN_Int(3, arr(i(1), i(2)), arr(i(3), i(4), i(5))));
        arrIs(t, "appendN dest full", "J", "#[1,2]", JsArray.appendN_Int(1, arr(i(1), i(2)), arr(i(3))));
        arrIs(t, "appendN boxed n onto empty", "J", "#[3]", JsArray.appendN(i(5), e, arr(i(3))));
        arrIs(t, "appendN empty source", "D", "#[1.0f]", JsArray.appendN_Int(32, arr(f(1)), e));
        arrIs(t, "appendN both empty", "E", "#[]", JsArray.appendN_Int(32, e, e));
        arrIs(t, "appendN Char", "C", "#['a','b']", JsArray.appendN_Int(32, arr(c('a')), arr(c('b'))));
        arrIs(t, "appendN boxed", "O", "#[\"a\",\"b\"]", JsArray.appendN_Int(32, arr("a"), arr("b")));
        arrIs(t, "appendN n as unsigned 32 bits", "J", "#[1,2]", JsArray.appendN_Int(-1, arr(i(1)), arr(i(2))));

        // --- eco extras ------------------------------------------------------------------------------------
        arrIs(t, "unsafeInsert middle", "J", "#[1,9,2]", JsArray.unsafeInsert(1, i(9), arr(i(1), i(2))));
        arrIs(t, "unsafeInsert below 0", "J", "#[9,1]", JsArray.unsafeInsert(-4, i(9), arr(i(1))));
        arrIs(t, "unsafeInsert beyond", "J", "#[1,9]", JsArray.unsafeInsert(40, i(9), arr(i(1))));
        arrIs(t, "unsafeInsert into empty takes the value's kind", "D", "#[9.0f]", JsArray.unsafeInsert(0, f(9), e));
        arrIs(t, "unsafeInsert boxed", "O", "#[\"a\",\"b\"]", JsArray.unsafeInsert(1, "b", arr("a")));
        arrIs(t, "unsafeInsert Char", "C", "#['b','a']", JsArray.unsafeInsert(0, c('b'), arr(c('a'))));
        arrIs(t, "removeIndex", "J", "#[1,3]", JsArray.removeIndex(1, arr(i(1), i(2), i(3))));
        arrIs(t, "removeIndex outside", "J", "#[1]", JsArray.removeIndex(5, arr(i(1))));
        arrIs(t, "removeIndex last element", "E", "#[]", JsArray.removeIndex(0, arr(i(1))));
        arrIs(t, "removeIndex Float", "D", "#[2.0f]", JsArray.removeIndex(0, arr(f(1), f(2))));
        arrIs(t, "removeIndex boxed", "O", "#[\"a\"]", JsArray.removeIndex(1, arr("a", "b")));
        arrIs(t, "removeIndex of empty", "E", "#[]", JsArray.removeIndex(0, e));

        helper(t);
        valueSemantics(t);
        large(t);
        trees(t);
        t.done();
    }

    // --- JsArrays: builder, canonicity, demotion -----------------------------------------------------------

    private static void helper(KT t) {
        Object e = JsArrays.empty();
        t.ok("isArray of each class", JsArrays.isArray(new long[1]) && JsArrays.isArray(new double[1])
                && JsArrays.isArray(new int[1]) && JsArrays.isArray(new Object[1]));
        t.ok("isArray of other values", !JsArrays.isArray(es("s")) && !JsArrays.isArray(i(1)) && !JsArrays.isArray(NIL)
                && !JsArrays.isArray(new byte[1]) && !JsArrays.isArray(null));
        t.eq("kind of a non-array", -1, JsArrays.kind(es("s")));
        arrIs(t, "fromBoxed Ints", "J", "#[1,2]", JsArrays.fromBoxed(new Object[] {i(1), i(2)}));
        arrIs(t, "fromBoxed none", "E", "#[]", JsArrays.fromBoxed(new Object[0]));
        arrIs(t, "ofLongs empty", "E", "#[]", JsArrays.ofLongs(new long[0]));
        arrIs(t, "ofDoubles", "D", "#[1.0f]", JsArrays.ofDoubles(new double[] {1}));
        arrIs(t, "ofChars", "C", "#['a']", JsArrays.ofChars(new int[] {'a'}));
        arrIs(t, "ofObjects", "O", "#[\"a\"]", JsArrays.ofObjects(new Object[] {"a"}));
        JsArrays.Builder b = new JsArrays.Builder(0);
        b.addLong(1);
        b.add(i(2));
        arrIs(t, "builder binds Int from addLong", "J", "#[1,2]", b.build());
        JsArrays.Builder bc = new JsArrays.Builder(1, Shapes.KIND_CHAR);
        arrIs(t, "builder of a wanted kind with nothing added", "E", "#[]", bc.build());
        // An element of another kind (an ill-typed caller) demotes to Object[]; check mode reports it.
        JsArrays.Builder bd = new JsArrays.Builder(2);
        bd.addLong(1);
        bd.add(es("x"));
        Object mixed = bd.build();
        t.eq("builder demotes a mixed array to Object[]", "O", k(mixed));
        t.shows("demoted elements", "#[1,\"x\"]", mixed);
        t.throwsA("verify rejects an Object[] holding a Long", IllegalStateException.class, () -> JsArrays.verify(mixed));
        t.throwsA("verify rejects a second zero-length array", IllegalStateException.class, () -> JsArrays.verify(new long[0]));
        t.throwsA("verify rejects null elements", IllegalStateException.class, () -> JsArrays.verify(new Object[] {null}));
        t.throwsA("verify rejects a non-array", IllegalStateException.class, () -> JsArrays.verify(es("s")));
        Object pushedMixed = JsArray.push(es("s"), arr(i(1)));
        t.shows("push of a String onto a long[] demotes", "#[1,\"s\"]", pushedMixed);
        t.eq("push of a String onto a long[] demotes kind", "O", k(pushedMixed));
        t.throwsA("objects of a long[]", ClassCastException.class, () -> JsArrays.objects(arr(i(1))));
        t.same("objects of a zero-length long[] is the shared empty", e, JsArrays.objects(new long[0]));
        t.ok("primitive views of other classes are empty", JsArrays.longs(arr(es("a"))).length == 0
                && JsArrays.doubles(arr(i(1))).length == 0 && JsArrays.chars(e).length == 0);
    }

    // --- Equality, printing, hashing: as the boxed Object[] they replace --------------------------------

    private static void valueSemantics(KT t) {
        Object[] samples = {
            arr(i(1), i(-2), i(Long.MAX_VALUE)),
            arr(f(1.5), f(-0.0), f(Double.NaN), f(1e300)),
            arr(c('a'), c(0x1F600), c(0xD800)),
            arr(es("a"), es("b")),
            arr(Boolean.TRUE, Boolean.FALSE),
            arr(arr(i(1)), arr(f(2))),
            JsArrays.empty(),
        };
        for (Object x : samples) {
            String name = KT.show(x);
            Object[] old = boxedForm(x);
            t.eq("print untyped " + name, Printer.toStringUntyped(old), Printer.toStringUntyped(x));
            t.eq("hash " + name, ValueHash.hash(old), ValueHash.hash(x));
            boolean hasNaN = name.contains("NaN");
            t.eq("equal to a copy " + name, !hasNaN, Structural.equal(x, JsArrays.fromBoxed(JsArrays.toBoxedArray(x))));
            t.eq("equal to the boxed form " + name, !hasNaN, Structural.equal(x, old));
        }
        t.ok("== itself (NaN too)", Structural.equal(samples[1], samples[1]));
        t.ok("-0.0 == 0.0 in a double[]", Structural.equal(arr(f(-0.0)), arr(f(0.0))));
        t.ok("unequal Ints", !Structural.equal(arr(i(1), i(2)), arr(i(1), i(3))));
        t.ok("unequal lengths", !Structural.equal(arr(i(1)), arr(i(1), i(1))));
        t.ok("unequal Chars", !Structural.equal(arr(c('a')), arr(c('b'))));
        t.ok("any two zero-length arrays are equal", Structural.equal(JsArrays.empty(), new long[0])
                && Structural.equal(new double[0], new Object[0]));
        t.eq("zero-length arrays hash alike", ValueHash.hash(JsArrays.empty()), ValueHash.hash(new int[0]));
        t.eq("zero-length arrays print alike", Printer.toStringUntyped(JsArrays.empty()), Printer.toStringUntyped(new double[0]));
        t.ok("an array is not equal to a list", !Structural.equal(arr(i(1)), ints(1)));
        t.eq("Debug.toString of a long[]", "Array.fromList [1,-2]", Printer.toStringUntyped(arr(i(1), i(-2))));
        t.eq("Debug.toString of a double[]", "Array.fromList [1.5,NaN]", Printer.toStringUntyped(arr(f(1.5), f(Double.NaN))));
        t.eq("Debug.toString of an int[]", "Array.fromList ['a']", Printer.toStringUntyped(arr(c('a'))));
    }

    // --- Large arrays ----------------------------------------------------------------------------------------

    private static void large(KT t) {
        int n = 1 << 20;
        Object big = JsArray.initialize_Int_Int(n, 0, fn1(x -> x));
        t.eq("large initialize_Int_Int", "J", k(big));
        t.eq("large length", (long) n, JsArray.length(big));
        t.eq("large last", (long) n - 1, JsArrays.getLong(big, n - 1));
        Object summed = JsArray.foldl(fn2((x, sm) -> i(l(x) + l(sm))), i(0), big);
        t.eq("large foldl sum", (long) n * (n - 1) / 2, summed);
        Object dbl = JsArray.map_Float(fn1(x -> f(l(x) * 0.5)), big);
        t.eq("large map_Float", "D", k(dbl));
        t.eq("large map_Float element", 3.5, JsArrays.getDouble(dbl, 7));
        Object sl = JsArray.slice_Int(n - 3, n, big);
        t.shows("large slice", "#[1048573,1048574,1048575]", sl);
        t.ok("large equal to itself copied", Structural.equal(big, JsArray.slice_Int(0, n, big)));
        t.eq("large hash as boxed", ValueHash.hash(boxedForm(big)), ValueHash.hash(big));
    }

    // --- elm/core Array trees (ElmArrays, as Json.Decode.array builds them) ------------------------------

    private static void trees(KT t) {
        for (int n : new int[] {0, 1, 31, 32, 33, 1024, 1025, 32 * 32 * 32 + 5}) {
            Object[] boxed = new Object[n];
            for (int q = 0; q < n; q++) {
                boxed[q] = i(q);
            }
            Custom tree = (Custom) ElmArrays.fromElements(boxed);
            boolean good = tree.getLong(0) == n && JsArrays.length(tree.get(3)) == n % 32
                    && (n % 32 == 0 ? tree.get(3) == JsArrays.empty() : JsArrays.kind(tree.get(3)) == Shapes.KIND_INT);
            long next = 0;
            java.util.ArrayDeque<Object> todo = new java.util.ArrayDeque<>();
            Object[] top = JsArrays.objects(tree.get(2));
            for (int q = top.length - 1; q >= 0; q--) {
                todo.push(top[q]);
            }
            while (!todo.isEmpty() && good) {
                Custom node = (Custom) todo.pop();
                Object kids = node.get(0);
                try {
                    JsArrays.verify(kids);
                } catch (IllegalStateException ex) {
                    good = false;
                }
                if (node.tag() == 1) {
                    good &= JsArrays.kind(kids) == Shapes.KIND_INT && JsArrays.length(kids) == 32;
                    for (int q = 0; q < JsArrays.length(kids); q++) {
                        good &= JsArrays.getLong(kids, q) == next++;
                    }
                } else {
                    Object[] sub = JsArrays.objects(kids);
                    for (int q = sub.length - 1; q >= 0; q--) {
                        todo.push(sub[q]);
                    }
                }
            }
            for (int q = 0; q < JsArrays.length(tree.get(3)); q++) {
                good &= JsArrays.getLong(tree.get(3), q) == next++;
            }
            t.ok("Array tree of " + n + " Ints: long[] leaves and tail, in order", good && next == n);
            Object strs = ElmArrays.fromElements(new Object[] {es("a"), es("b")});
            t.eq("Array tree of Strings: Object[] tail", Shapes.KIND_BOXED, JsArrays.kind(((Custom) strs).get(3)));
        }
    }
}
