package runtime;

import eco.runtime.ChunkBuilder;
import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.Shapes;
import eco.runtime.Structural;
import runtime.support.T;

/**
 * ChunkBuilder.range, elm/core's List.range as eco-jvmc lowers it (plans/jvm-phase6-04-chunked-lists.md S5,
 * JVM_CGEN_013): for ranges below, at and above the 32-cell limit and around the run size, negative and
 * empty ranges (lo > hi gives the tail itself), ranges ending at Long.MAX_VALUE and starting at
 * Long.MIN_VALUE, and a shared non-empty tail, the result must be lo, lo + 1, .., hi followed by the very
 * tail object, element by element and under Structural.equal against the cells elm/core's rangeHelp
 * builds; in normal mode a result of at most 32 elements is all cells and a longer one holds chunk views.
 */
public final class ChunkBuilderRangeTest {
    private ChunkBuilderRangeTest() {}

    private static T t;

    // rangeHelp's cells, counting with an index so that no bound wraps.
    private static Object reference(long lo, long hi, Object tail) {
        Object l = tail;
        if (lo > hi) {
            return l;
        }
        for (long x = hi;; x--) {
            l = Shapes.cons(x, l);
            if (x == lo) {
                return l;
            }
        }
    }

    private static void check(long lo, long hi, Object tail) {
        String w = lo + ".." + hi;
        Object got = ChunkBuilder.range(lo, hi, tail);
        if (lo > hi) {
            t.ok(w + " empty range is the tail", got == tail);
            return;
        }
        long n = hi - lo + 1;
        Object want = reference(lo, hi, tail);
        t.ok(w + " Structural.equal", Structural.equal(want, got));
        Object q = got;
        boolean ok = true;
        boolean chunk = false;
        boolean allCells = true;
        long x = lo;
        for (long i = 0; i < n; i++, x++) {
            if (!(q instanceof Cons c)) {
                ok = false;
                break;
            }
            if (c.chunk() != null || c instanceof eco.runtime.ListChunk) {
                chunk = true;
                allCells = false;
            }
            if (c.headLong() != x) {
                ok = false;
                break;
            }
            q = c.tail();
        }
        t.ok(w + " elements", ok);
        t.ok(w + " ends at the tail object", q == tail);
        if (!ChunkBuilder.FORCE) {
            if (n <= ChunkBuilder.RANGE_CELLS) {
                t.ok(w + " cells", allCells);
            } else {
                t.ok(w + " chunk views", chunk);
            }
        }
    }

    public static void main(String[] args) {
        t = T.start("ChunkBuilderRangeTest");
        Object shared = Shapes.cons(-7L, Shapes.cons(8L, Empty.INSTANCE));
        long[] lengths = {1, 2, 3, 4, 5, 31, 32, 33, 34, 35, 36, 100, 32767, 32768, 32769, 32768 + 3, 65536, 65537, 100000};
        for (Object tail : new Object[] {Empty.INSTANCE, shared}) {
            for (long n : lengths) {
                check(1, n, tail);
                check(-n / 2, n - 1 - n / 2, tail);
                check(Long.MAX_VALUE - (n - 1), Long.MAX_VALUE, tail);
                check(Long.MIN_VALUE, Long.MIN_VALUE + (n - 1), tail);
            }
            check(5, 4, tail);
            check(0, -1, tail);
            check(Long.MAX_VALUE, Long.MIN_VALUE, tail);
            check(Long.MIN_VALUE + 1, Long.MIN_VALUE, tail);
            check(Long.MAX_VALUE, Long.MAX_VALUE, tail);
            check(Long.MIN_VALUE, Long.MIN_VALUE, tail);
            check(-3, -3, tail);
        }
        t.done();
    }
}
