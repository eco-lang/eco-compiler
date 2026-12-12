package kernel;

import static kernel.support.KT.*;

import eco.kernel.elm.JsArray;
import eco.runtime.Cons;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import java.util.ArrayList;
import kernel.support.KT;

/**
 * eco.kernel.elm.JsArray over plain Object[]: empty is a zero-length Object[] (not Empty);
 * initialize offsets; initializeFromList returns (array, rest); unsafeGet/unsafeSet/push copy and
 * never write their input; foldl/foldr order (element first, accumulator second); map/indexedMap;
 * slice with JavaScript bounds; appendN caps the total.
 */
public final class JsArrayTest {
    private JsArrayTest() {}

    public static void main(String[] args) {
        KT t = KT.start("JsArrayTest");

        Object e = JsArray.empty();
        t.ok("empty is a zero-length Object[]", e instanceof Object[] a && a.length == 0);
        t.eq("length empty", 0L, JsArray.length(e));
        t.shows("singleton", "#[\"x\"]", JsArray.singleton("x"));
        t.shows("singleton_Int", "#[3]", JsArray.singleton_Int(3));
        t.shows("singleton_Float", "#[0.5f]", JsArray.singleton_Float(0.5));
        t.shows("singleton_Char", "#['z']", JsArray.singleton_Char('z'));

        // initialize n offset f = [f offset .. f (offset + n - 1)] (R3 §9; JsArrayInitializeRepeatTest)
        Object sq = fn1(x -> i(l(x) * l(x)));
        t.shows("initialize_Int", "#[4,9,16]", JsArray.initialize_Int(3, 2, sq));
        t.shows("initialize_Int_Int", "#[0,1]", JsArray.initialize_Int_Int(2, 0, sq));
        t.shows("initialize_Int_Float", "#[1.0f]", JsArray.initialize_Int_Float(1, 1, fn1(x -> f(l(x)))));
        t.shows("initialize_Int_Char", "#['a','b']", JsArray.initialize_Int_Char(2, 'a', fn1(x -> c((int) l(x)))));
        t.shows("initialize boxed root", "#[1]", JsArray.initialize(i(1), i(1), sq));
        t.shows("initialize 0", "#[]", JsArray.initialize_Int(0, 5, sq));
        t.shows("initialize negative size", "#[]", JsArray.initialize_Int(-3, 5, sq));
        ArrayList<Object> order = new ArrayList<>();
        JsArray.initialize_Int(3, 10, fn1(x -> {
            order.add(x);
            return x;
        }));
        t.eq("initialize calls in index order", "[10, 11, 12]", order.toString());

        // initializeFromList max list = (array of up to max, rest)
        Object xs = ints(1, 2, 3, 4, 5);
        Object r = JsArray.initializeFromList_Int(3, xs);
        t.ok("initializeFromList gives a Tuple2", r instanceof Tuple2);
        t.shows("initializeFromList_Int", "(#[1,2,3],[4,5])", r);
        t.same("initializeFromList rest is shared", ((Cons) ((Cons) ((Cons) xs).tail()).tail()).tail(), ((Tuple2) r).get(1));
        t.shows("initializeFromList all", "(#[1,2,3,4,5],<>)", JsArray.initializeFromList_Int_Int(32, xs));
        t.shows("initializeFromList exact", "(#[1,2,3,4,5],<>)", JsArray.initializeFromList_Int_Float(5, xs));
        t.shows("initializeFromList 0", "(#[],[1,2,3,4,5])", JsArray.initializeFromList_Int_Char(0, xs));
        t.shows("initializeFromList []", "(#[],<>)", JsArray.initializeFromList(i(32), NIL));

        // unsafeGet (JsArrayUnsafeGetIntTest)
        Object a = arr(i(10), i(20), i(30));
        t.eq("unsafeGet_Int", 20L, JsArray.unsafeGet_Int(1, a));
        t.eq("unsafeGet boxed index", 30L, JsArray.unsafeGet(i(2), a));
        t.throwsA("unsafeGet out of range", ArrayIndexOutOfBoundsException.class, () -> JsArray.unsafeGet_Int(3, a));
        t.throwsA("unsafeGet 2^32+1 is out of range", ArrayIndexOutOfBoundsException.class, () -> JsArray.unsafeGet_Int((1L << 32) + 1, a));

        // unsafeSet copies (JsArrayUnsafeSet*ElementTest)
        Object s1 = JsArray.unsafeSet(0, i(99), a);
        t.shows("unsafeSet", "#[99,20,30]", s1);
        t.shows("unsafeSet leaves the input", "#[10,20,30]", a);
        t.ok("unsafeSet out of range is an unchanged copy", JsArray.unsafeSet_Int(7, 1, a) != a);
        t.shows("unsafeSet out of range", "#[10,20,30]", JsArray.unsafeSet_Int(-1, 1, a));
        t.shows("unsafeSet_Int", "#[10,20,5]", JsArray.unsafeSet_Int(2, 5, a));
        t.shows("unsafeSet_Float", "#[1.5f]", JsArray.unsafeSet_Float(0, 1.5, arr(f(0))));
        t.shows("unsafeSet_Char", "#['q']", JsArray.unsafeSet_Char(0, 'q', arr(c('a'))));

        // push (JsArrayPushSliceTest: push 4 [1,2,3] = [1,2,3,4]; push 42 empty = [42])
        t.shows("push", "#[1,2,3,4]", JsArray.push(i(4), arr(i(1), i(2), i(3))));
        t.shows("push onto empty", "#[42]", JsArray.push_Int(42, JsArray.empty()));
        t.shows("push_Float", "#[2.0f]", JsArray.push_Float(2, JsArray.empty()));
        t.shows("push_Char", "#['a','b']", JsArray.push_Char('b', arr(c('a'))));
        t.ok("empty stays empty after push", ((Object[]) JsArray.empty()).length == 0);

        // foldl / foldr: f element acc
        Object consF = fn2((x, acc) -> Shapes.cons(x, acc));
        t.shows("foldl", "[3,2,1]", JsArray.foldl(consF, NIL, arr(i(1), i(2), i(3))));
        t.shows("foldr", "[1,2,3]", JsArray.foldr(consF, NIL, arr(i(1), i(2), i(3))));
        Object acc = "acc";
        t.same("foldl empty is acc", acc, JsArray.foldl(consF, acc, JsArray.empty()));
        t.same("foldr empty is acc", acc, JsArray.foldr(consF, acc, JsArray.empty()));
        // ArrayFoldlFloatSumTest-style sum
        t.eq("foldl Float sum", 6.5, JsArray.foldl(fn2((x, s) -> f((Double) x + (Double) s)), f(0), arr(f(1), f(2), f(3.5))));

        // map / indexedMap (ArrayIndexedMapFloatAddIndexTest: f (offset + i) x)
        Object inc = fn1(x -> i(l(x) + 1));
        t.shows("map", "#[2,3]", JsArray.map(inc, arr(i(1), i(2))));
        t.shows("map_Int", "#[2]", JsArray.map_Int(inc, arr(i(1))));
        t.shows("map_Float", "#[2.0f]", JsArray.map_Float(fn1(x -> f((Double) x + 1)), arr(f(1))));
        t.shows("map_Char", "#['b']", JsArray.map_Char(fn1(x -> c(((eco.runtime.ElmChar) x).code + 1)), arr(c('a'))));
        t.shows("map empty", "#[]", JsArray.map(inc, JsArray.empty()));
        Object pair = fn2((k, x) -> Shapes.tuple2(k, x));
        t.shows("indexedMap_Int", "#[(5,\"a\"),(6,\"b\")]", JsArray.indexedMap_Int(pair, 5, arr("a", "b")));
        t.shows("indexedMap boxed offset", "#[(0,\"a\")]", JsArray.indexedMap(pair, i(0), arr("a")));
        t.shows("indexedMap_Int_Int", "#[(1,\"a\")]", JsArray.indexedMap_Int_Int(pair, 1, arr("a")));
        t.shows("indexedMap_Int_Float", "#[(2,\"a\")]", JsArray.indexedMap_Int_Float(pair, 2, arr("a")));
        t.shows("indexedMap_Int_Char", "#[(3,\"a\")]", JsArray.indexedMap_Int_Char(pair, 3, arr("a")));

        // slice: JavaScript Array.slice
        Object five = arr(i(1), i(2), i(3), i(4), i(5));
        t.shows("slice 1 3", "#[2,3]", JsArray.slice_Int(1, 3, five));
        t.shows("slice -2 5", "#[4,5]", JsArray.slice_Int(-2, 5, five));
        t.shows("slice -2 -1", "#[4]", JsArray.slice_Int(-2, -1, five));
        t.shows("slice 0 99", "#[1,2,3,4,5]", JsArray.slice_Int(0, 99, five));
        t.shows("slice -99 2", "#[1,2]", JsArray.slice_Int(-99, 2, five));
        t.shows("slice 3 1", "#[]", JsArray.slice_Int(3, 1, five));
        t.shows("slice boxed", "#[3]", JsArray.slice(i(2), i(3), five));

        // appendN n dest src: dest ++ first (n - len dest) of src (JsArrayPushSliceTest append1)
        t.shows("appendN", "#[1,2,3,4,5]", JsArray.appendN_Int(32, arr(i(1), i(2)), arr(i(3), i(4), i(5))));
        t.shows("appendN caps", "#[1,2,3]", JsArray.appendN_Int(3, arr(i(1), i(2)), arr(i(3), i(4), i(5))));
        t.shows("appendN dest full", "#[1,2]", JsArray.appendN_Int(1, arr(i(1), i(2)), arr(i(3))));
        t.shows("appendN boxed n", "#[3]", JsArray.appendN(i(5), JsArray.empty(), arr(i(3))));

        // eco extras
        t.shows("unsafeInsert middle", "#[1,9,2]", JsArray.unsafeInsert(1, i(9), arr(i(1), i(2))));
        t.shows("unsafeInsert below 0", "#[9,1]", JsArray.unsafeInsert(-4, i(9), arr(i(1))));
        t.shows("unsafeInsert beyond", "#[1,9]", JsArray.unsafeInsert(40, i(9), arr(i(1))));
        t.shows("removeIndex", "#[1,3]", JsArray.removeIndex(1, arr(i(1), i(2), i(3))));
        t.shows("removeIndex outside", "#[1]", JsArray.removeIndex(5, arr(i(1))));

        t.done();
    }
}
