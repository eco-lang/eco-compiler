package eco.kernel.elm.json;

import eco.runtime.Custom;
import eco.runtime.Shapes;

/**
 * elm/core {@code Array} values built by a kernel: a port of {@code buildElmArrayFromElements}
 * (elm-kernel-cpp/src/json/JsonExports.cpp:266-341).
 *
 * <p>The result has the shape elm/core's {@code Array.fromList} gives the same elements, because elm/core's
 * Array functions (and {@code ==}, which compares the trees field by field) read that shape:
 * {@code Array_elm_builtin length startShift tree tail} (tag 0; Ints boxed, D4). The tail holds the last
 * {@code len % 32} elements. Every full run of 32 elements before it is a {@code Leaf} (tag 1). While more
 * than 32 nodes remain at a level they are grouped, 32 at a time, into {@code SubTree} nodes (tag 0), and the
 * top level is a JsArray of at most 32 nodes. {@code startShift} is
 * {@code max 5 (5 * floor (log32 (treeLen - 1)))}, where treeLen is the number of elements in leaves.
 * Constructor tags are their declaration order in elm/core's Array.elm, as the compiler emits them.
 */
public final class ElmArrays {
    private ElmArrays() {}

    private static final int BRANCH = 32;
    private static final int CTOR_ARRAY = 0;
    private static final int CTOR_SUBTREE = 0;
    private static final int CTOR_LEAF = 1;

    /** The Array of {@code elements} in order. */
    public static Object fromElements(Object[] elements) {
        int len = elements.length;
        int tailLen = len % BRANCH;
        int tailStart = len - tailLen;
        int numLeaves = tailStart / BRANCH;

        Object[] tail = new Object[tailLen];
        System.arraycopy(elements, tailStart, tail, 0, tailLen);

        Object[] level = new Object[numLeaves];
        for (int k = 0; k < numLeaves; k++) {
            Object[] leaf = new Object[BRANCH];
            System.arraycopy(elements, k * BRANCH, leaf, 0, BRANCH);
            level[k] = Shapes.custom(CTOR_LEAF, new Object[] {leaf});
        }
        while (level.length > BRANCH) {
            int groups = (level.length + BRANCH - 1) / BRANCH;
            Object[] above = new Object[groups];
            for (int g = 0; g < groups; g++) {
                int start = g * BRANCH;
                int count = Math.min(BRANCH, level.length - start);
                Object[] sub = new Object[count];
                System.arraycopy(level, start, sub, 0, count);
                above[g] = Shapes.custom(CTOR_SUBTREE, new Object[] {sub});
            }
            level = above;
        }

        long startShift = 5;
        if (numLeaves > 0) {
            long v = (long) numLeaves * BRANCH - 1; // treeLen - 1
            long depth = 0;
            while (v >= BRANCH) {
                v /= BRANCH;
                depth++;
            }
            startShift = Math.max(5, 5 * depth);
        }
        return Shapes.custom(CTOR_ARRAY, Long.valueOf(len), Long.valueOf(startShift), level, tail);
    }
}
