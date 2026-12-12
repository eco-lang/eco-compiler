package runtime;

import static runtime.support.V.*;

import eco.runtime.Closure;
import eco.runtime.Empty;
import eco.runtime.ListOps;
import eco.runtime.Rt;
import java.util.ArrayList;
import java.util.List;
import runtime.support.T;

/** The eco.list.* template helpers (ListOps): results, callback order, short-circuits, sharing. */
public final class ListOpsTest {
    private ListOpsTest() {}

    private static String show(Object v) {
        return Rt.str(Rt.debugToStringUntyped(v));
    }

    public static void main(String[] args) {
        T t = T.start("ListOpsTest");
        List<Object> seen = new ArrayList<>();
        Object xs = list(i(1), i(2), i(3), i(4));
        Object times10 = Closure.ofFn1(x -> {
            seen.add(x);
            return i(Rt.unboxInt(x) * 10);
        });
        t.eq("map", "[10,20,30,40]", show(ListOps.map(times10, xs)));
        t.eq("map calls first to last", "[1, 2, 3, 4]", seen.toString());
        t.eq("map []", Empty.INSTANCE, ListOps.map(times10, NIL));
        t.eq("indexedMap", "[(0,1),(1,2)]",
                show(ListOps.indexedMap(Closure.ofFn2((k, x) -> t2(k, x)), list(i(1), i(2)))));
        t.eq("mapN to the shortest", "[11,22]", show(ListOps.mapN(
                Closure.ofFn2((a, b) -> i(Rt.unboxInt(a) + Rt.unboxInt(b))), new Object[] {xs, list(i(10), i(20))})));
        seen.clear();
        Object even = Closure.ofFn1(x -> {
            seen.add(x);
            return b(Rt.unboxInt(x) % 2 == 0);
        });
        t.eq("filter", "[2,4]", show(ListOps.filter(even, xs)));
        seen.clear();
        t.eq("any", Boolean.TRUE, ListOps.any(even, xs));
        t.eq("any stops at the first True", "[1, 2]", seen.toString());
        seen.clear();
        t.eq("all", Boolean.FALSE, ListOps.all(even, xs));
        t.eq("all stops at the first False", "[1]", seen.toString());
        t.eq("all []", Boolean.TRUE, ListOps.all(even, NIL));
        Object digits = Closure.ofFn2((x, acc) -> i(Rt.unboxInt(acc) * 10 + Rt.unboxInt(x)));
        t.eq("foldl first to last", 1234L, Rt.unboxInt(ListOps.foldl(digits, i(0), xs)));
        t.eq("foldr last to first", 4321L, Rt.unboxInt(ListOps.foldr(digits, i(0), xs)));
        t.eq("length", 4L, ListOps.length(xs));
        t.eq("reverse", "[4,3,2,1]", show(ListOps.reverse(xs)));
        t.eq("take 2", "[1,2]", show(ListOps.take(2, xs)));
        t.ok("take n >= length is the list itself", ListOps.take(4, xs) == xs);
        t.eq("take 0", Empty.INSTANCE, ListOps.take(0, xs));
        t.eq("drop 2", "[3,4]", show(ListOps.drop(2, xs)));
        t.ok("drop shares the suffix", ListOps.drop(0, xs) == xs);
        Object tail = list(i(3));
        Object cat = ListOps.concat(list(list(i(1), i(2)), NIL, tail, NIL));
        t.eq("concat", "[1,2,3]", show(cat));
        t.ok("concat shares the last non-empty list",
                ((eco.runtime.Cons) ((eco.runtime.Cons) cat).tail()).tail() == tail);
        // sortWith: the native template's comparator calls (insertion in runs of 16, then merges).
        List<String> cmps = new ArrayList<>();
        Object cmp = Closure.ofFn2((a, c) -> {
            cmps.add(a + "/" + c);
            return Rt.compare(a, c);
        });
        t.eq("sortWith", "[1,2,3]", show(ListOps.sortWith(cmp, list(i(3), i(1), i(2)))));
        t.eq("sortWith comparator calls", "[3/1, 3/2, 1/2]", cmps.toString());
        Object one = list(i(5));
        t.ok("sortWith of one element is the list itself", ListOps.sortWith(cmp, one) == one);
        Object[] big = new Object[40];
        for (int k = 0; k < 40; k++) {
            big[k] = t2(i((k * 7) % 5), i(k));
        }
        Object byFirst = Closure.ofFn2((a, c) -> Rt.compare(((eco.runtime.Tuple2) a).get(0), ((eco.runtime.Tuple2) c).get(0)));
        Object sorted = ListOps.sortWith(byFirst, list(big));
        boolean stable = true;
        Object prev = null;
        for (Object p = sorted; p instanceof eco.runtime.Cons c; p = c.tail()) {
            eco.runtime.Tuple2 x = (eco.runtime.Tuple2) c.head();
            if (prev != null) {
                eco.runtime.Tuple2 y = (eco.runtime.Tuple2) prev;
                long ka = y.getLong(0), kb = x.getLong(0);
                stable &= ka < kb || (ka == kb && y.getLong(1) < x.getLong(1));
            }
            prev = x;
        }
        t.ok("sortWith across merge passes is sorted and stable", stable && ListOps.length(sorted) == 40);
        ArrayList<Object> bld = ListOps.builder();
        ListOps.add(i(1), bld);
        ListOps.add(i(2), bld);
        t.eq("builder", "[1,2]", show(ListOps.build(bld)));
        t.done();
    }
}
