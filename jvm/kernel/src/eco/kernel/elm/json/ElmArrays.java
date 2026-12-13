package eco.kernel.elm.json;

import eco.runtime.JsArrays;
import eco.runtime.Shapes;

/**
 * elm/core {@code Array} values built by a kernel: a port of {@code buildElmArrayFromElements}
 * (elm-kernel-cpp/src/json/JsonExports.cpp:266-341).
 *
 * <p>The result has the shape elm/core's {@code Array.fromList} gives the same elements, because elm/core's
 * Array functions (and {@code ==}, which compares the trees field by field) read that shape:
 * {@code Array_elm_builtin length startShift tree tail} (tag 0; length and startShift raw Ints, the fixed
 * class {@code CustomJ2O2}); the tree is {@code Object[]} JsArrays of nodes, the leaves and the tail JsArrays of
 * the elements' kind (JsArrays). The tail holds the last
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

    /** Elements {@code [from, from + n)} of the JsArray {@code a}, in its class (the shared empty for none). */
    private static Object slice(Object a, int from, int n) {
        if (n == 0) {
            return JsArrays.empty();
        }
        Object out = JsArrays.newLike(a, n);
        System.arraycopy(a, from, out, 0, n);
        return JsArrays.checked(out);
    }

    /** The Array of the boxed {@code elements} in order; its leaves and tail in the elements' kind (JsArrays). */
    public static Object fromElements(Object[] elements) {
        return fromJsArray(JsArrays.fromBoxed(elements));
    }

    /**
     * The Array of the elements of the JsArray {@code elements} in order: the leaves and the tail are
     * slices of it, so they keep its class (a {@code long[]} of Ints gives {@code long[]} leaves).
     */
    public static Object fromJsArray(Object elements) {
        int len = JsArrays.length(elements);
        int tailLen = len % BRANCH;
        int tailStart = len - tailLen;
        int numLeaves = tailStart / BRANCH;

        Object tail = slice(elements, tailStart, tailLen);

        Object[] level = new Object[numLeaves];
        for (int k = 0; k < numLeaves; k++) {
            Object leaf = slice(elements, k * BRANCH, BRANCH);
            level[k] = Shapes.custom(CTOR_LEAF, leaf); // leaf is an Object: one field, never spread
        }
        while (level.length > BRANCH) {
            int groups = (level.length + BRANCH - 1) / BRANCH;
            Object[] above = new Object[groups];
            for (int g = 0; g < groups; g++) {
                int start = g * BRANCH;
                int count = Math.min(BRANCH, level.length - start);
                Object[] sub = new Object[count];
                System.arraycopy(level, start, sub, 0, count);
                above[g] = Shapes.custom(CTOR_SUBTREE, JsArrays.ofObjects(sub));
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
        return Shapes.customJJOO(CTOR_ARRAY, len, startShift, JsArrays.ofObjects(level), tail);
    }
}
