package kernel;

import static kernel.support.KT.*;

import eco.kernel.elm.List;
import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.util.ArrayList;
import kernel.support.KT;

/**
 * eco.kernel.elm.List: cons variants, the shunts (reverse, append, concat, take, drop), map2..map5
 * (shortest list, call order, curried closures), sortBy/sortWith (stability, keys computed once,
 * inconsistent comparators), fromArray/toArray identity, and million-element lists (no recursion).
 */
public final class ListTest {
    private ListTest() {}

    public static void main(String[] args) {
        KT t = KT.start("ListTest");

        // cons
        t.shows("cons", "[1,2]", List.cons(i(1), ints(2)));
        t.shows("cons_Int", "[7]", List.cons_Int(7, NIL));
        t.shows("cons_Float", "[1.5f]", List.cons_Float(1.5, NIL));
        t.shows("cons_Char", "['a','b']", List.cons_Char('a', List.cons_Char('b', NIL)));
        t.ok("cons_Char astral boxes the code point", ((eco.runtime.ElmChar) ((Cons) List.cons_Char(0x1F600, NIL)).head()).code == 0x1F600);

        // reverse
        t.shows("reverse", "[3,2,1]", List.reverse(ints(1, 2, 3)));
        t.same("reverse []", NIL, List.reverse(NIL));

        // append: ListAppendTest.elm-style; shares b, returns a side itself when the other is []
        Object b = ints(3, 4);
        Object ab = List.append(ints(1, 2), b);
        t.shows("append", "[1,2,3,4]", ab);
        t.same("append shares b", b, ((Cons) ((Cons) ab).tail()).tail());
        t.same("append [] b", b, List.append(NIL, b));
        t.same("append a []", b, List.append(b, NIL));

        // concat
        t.shows("concat", "[1,2,3,4]", List.concat(list(ints(1), NIL, ints(2, 3), ints(4))));
        t.same("concat []", NIL, List.concat(NIL));
        t.same("concat [[]]", NIL, List.concat(list(NIL, NIL)));

        // take / drop
        t.shows("take 2", "[1,2]", List.take(2, ints(1, 2, 3)));
        t.shows("take more", "[1,2,3]", List.take(10, ints(1, 2, 3)));
        t.same("take 0", NIL, List.take(0, ints(1, 2, 3)));
        t.same("take -1", NIL, List.take(-1, ints(1, 2, 3)));
        Object xs = ints(1, 2, 3);
        t.shows("drop 1", "[2,3]", List.drop(1, xs));
        t.same("drop shares the suffix", ((Cons) xs).tail(), List.drop(1, xs));
        t.same("drop 0 is the list", xs, List.drop(0, xs));
        t.same("drop -5 is the list", xs, List.drop(-5, xs));
        t.same("drop all", NIL, List.drop(3, xs));
        t.same("drop more", NIL, List.drop(Long.MAX_VALUE, xs));

        // map2..map5: ListMap2345Test.elm pins map2 (+) [1,2,3] [4,5,6] = [5,7,9], map3 = [12,15,18]
        Object plus = fn2((x, y) -> i(l(x) + l(y)));
        t.shows("map2 (+)", "[5,7,9]", List.map2(plus, ints(1, 2, 3), ints(4, 5, 6)));
        Object add3 = fn3((x, y, z) -> i(l(x) + l(y) + l(z)));
        t.shows("map3", "[12,15,18]", List.map3(add3, ints(1, 2, 3), ints(4, 5, 6), ints(7, 8, 9)));
        t.shows("map2 stops at the shortest", "[5,7]", List.map2(plus, ints(1, 2, 3), ints(4, 5)));
        t.same("map2 with []", NIL, List.map2(plus, NIL, ints(4, 5)));
        t.shows("map2_Int", "[5]", List.map2_Int(plus, ints(1), ints(4)));
        t.shows("map2_Float", "[2.5f]", List.map2_Float(fn2((x, y) -> f((Double) x + (Double) y)), list(f(1)), list(f(1.5))));
        t.shows("map2_Char", "['b']", List.map2_Char(fn2((x, y) -> y), list(c('a')), list(c('b'))));
        // A 4- and 5-argument function as a closure of arity 2 returning closures (over-saturation through Closure.apply).
        Object sum4 = fn2((w, x) -> fn2((y, z) -> i(l(w) + l(x) + l(y) + l(z))));
        t.shows("map4 curried", "[1111,2222]", List.map4(sum4, ints(1, 2), ints(10, 20), ints(100, 200), ints(1000, 2000, 3000)));
        t.shows("map4_Float", "<>", List.map4_Float(sum4, NIL, NIL, NIL, NIL));
        Object sum5 = fn3((v, w, x) -> fn2((y, z) -> i(l(v) + l(w) + l(x) + l(y) + l(z))));
        t.shows("map5 curried", "[11111]", List.map5(sum5, ints(1), ints(10), ints(100), ints(1000), ints(10000, 5)));
        t.shows("map5_Int", "[11111]", List.map5_Int(sum5, ints(1), ints(10), ints(100), ints(1000), ints(10000)));
        t.shows("map3_Int/Float/Char same as root", "[12]", List.map3_Char(add3, ints(1), ints(4), ints(7)));
        ArrayList<Object> calls = new ArrayList<>();
        List.map2(fn2((x, y) -> {
            calls.add(x);
            return x;
        }), ints(1, 2, 3), ints(1, 2, 3));
        t.eq("map2 calls first to last, once each", "[1, 2, 3]", calls.toString());

        // sortBy: SortByEmptyStringKeyMixedTest.elm pins [2,4,1,3] (stable; "" below "x")
        Object keyOf = fn1(n -> l(n) % 2 == 0 ? s("") : s("x"));
        t.shows("sortBy empty-string key, stable", "[2,4,1,3]", List.sortBy(keyOf, ints(1, 2, 3, 4)));
        // ListSortByFloatIdentityTest.elm: [1,2,3]
        t.shows("sortBy identity Float", "[1.0f,2.0f,3.0f]", List.sortBy(fn1(x -> x), list(f(3), f(1), f(2))));
        t.shows("sortBy NaN goes last", "[-1.0f,2.0f,NaNf]", List.sortBy(fn1(x -> x), list(f(Double.NaN), f(2), f(-1))));
        t.shows("sortBy tuples", "[(1,\"b\"),(2,\"a\")]", List.sortBy(fn1(x -> x), list(Rt.tuple2(i(2), "a"), Rt.tuple2(i(1), "b"))));
        t.shows("sortBy Chars", "['a','b','c']", List.sortBy(fn1(x -> x), list(c('c'), c('a'), c('b'))));
        t.same("sortBy []", NIL, List.sortBy(keyOf, NIL));
        int[] keyCalls = {0};
        List.sortBy(fn1(x -> {
            keyCalls[0]++;
            return x;
        }), ints(5, 3, 9, 1, 7));
        t.eq("sortBy computes each key once", 5, keyCalls[0]);
        // Stability on many equal keys: sort pairs by first only.
        Object pairs = NIL;
        for (int k = 199; k >= 0; k--) {
            pairs = Shapes.cons(Rt.tuple2(i(k % 3), i(k)), pairs);
        }
        Object byFirst = List.sortBy(fn1(p -> ((eco.runtime.Tuple2) p).get(0)), pairs);
        boolean stable = true;
        long prevKey = -1;
        long prevIdx = -1;
        for (Object p = byFirst; p instanceof Cons cc; p = cc.tail()) {
            eco.runtime.Tuple2 tp = (eco.runtime.Tuple2) cc.head();
            long key = l(tp.get(0));
            long idx = l(tp.get(1));
            if (key < prevKey || (key == prevKey && idx < prevIdx)) {
                stable = false;
            }
            prevKey = key;
            prevIdx = idx;
        }
        t.ok("sortBy stable over 200 elements with 3 keys", stable);

        // sortWith: SortCharTest/SortFloatTest/CompareIntCaptureTest: compare b a sorts descending
        Object desc = fn2((x, y) -> Rt.compare(y, x));
        t.shows("sortWith descending", "[9,7,4,2]", List.sortWith(desc, ints(2, 9, 4, 7)));
        t.shows("sortWith compare Float", "[1.0f,2.0f,3.0f]", List.sortWith(fn2(Rt::compare), list(f(3), f(1), f(2))));
        // DirectCallKernelsTest.elm: sortWith on first component is stable: [(1,"a"),(1,"c"),(2,"b"),(2,"d")]
        Object byFst = fn2((x, y) -> Rt.compare(((eco.runtime.Tuple2) x).get(0), ((eco.runtime.Tuple2) y).get(0)));
        t.shows("sortWith stable", "[(1,\"a\"),(1,\"c\"),(2,\"b\"),(2,\"d\")]",
                List.sortWith(byFst, list(Rt.tuple2(i(2), "b"), Rt.tuple2(i(1), "a"), Rt.tuple2(i(2), "d"), Rt.tuple2(i(1), "c"))));
        t.shows("sortWith always EQ keeps order", "[3,1,2]", List.sortWith(fn2((x, y) -> Rt.EQ), ints(3, 1, 2)));
        t.shows("sortWith always GT keeps order", "[3,1,2]", List.sortWith(fn2((x, y) -> Rt.GT), ints(3, 1, 2)));
        // An inconsistent comparator gives some permutation, never an exception (TimSort would throw).
        java.util.Random rnd = new java.util.Random(42);
        Object big = NIL;
        for (int k = 0; k < 2000; k++) {
            big = Shapes.cons(i(rnd.nextInt(100)), big);
        }
        Object chaos = List.sortWith(fn2((x, y) -> rnd.nextBoolean() ? Rt.LT : Rt.GT), big);
        long[] counts = new long[100];
        int len = 0;
        for (Object p = chaos; p instanceof Cons cc; p = cc.tail()) {
            counts[(int) l(cc.head())]++;
            len++;
        }
        for (Object p = big; p instanceof Cons cc; p = cc.tail()) {
            counts[(int) l(cc.head())]--;
        }
        boolean perm = len == 2000;
        for (long n : counts) {
            perm &= n == 0;
        }
        t.ok("sortWith inconsistent comparator gives a permutation", perm);
        // A curried comparator (arity 1 returning arity 1) through Closure.apply.
        Object curried = fn1(x -> fn1(y -> Rt.compare(x, y)));
        t.shows("sortWith curried comparator", "[1,2,3]", List.sortWith(curried, ints(3, 1, 2)));

        // fromArray / toArray: identity on lists (native; String.split / String.join)
        Object ys = ints(1, 2);
        t.same("toArray identity", ys, List.toArray(ys));
        t.same("toArray []", NIL, List.toArray(NIL));
        t.same("fromArray identity", ys, List.fromArray(ys));
        t.same("fromArray []", NIL, List.fromArray(NIL));

        // Long lists: nothing recurses on the length.
        Object million = range(1, 1_000_000);
        Object rev = List.reverse(million);
        t.eq("reverse 1e6 head", 1_000_000L, ((Cons) rev).head());
        t.eq("append 1e6", 1L, ((Cons) List.append(million, ints(0))).head());
        t.eq("take 1e6", 1L, ((Cons) List.take(999_999, million)).head());
        t.eq("drop 1e6", 1_000_000L, ((Cons) List.drop(999_999, million)).head());
        t.eq("sortBy 1e6 descending", 1L, ((Cons) List.sortBy(fn1(x -> x), rev)).head());
        t.eq("map2 1e6", 2L, ((Cons) List.map2(plus, million, million)).head());
        t.eq("concat 1e6", 1L, ((Cons) List.concat(list(million, million))).head());
        t.ok("Empty is the only []", List.take(0, million) == Empty.INSTANCE);

        t.done();
    }
}
