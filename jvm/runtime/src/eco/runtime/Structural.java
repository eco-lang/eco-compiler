package eco.runtime;

import java.util.ArrayDeque;

/**
 * Structural equality and ordering of Elm values (R3 §6), ports of
 * elm-kernel-cpp/src/core/Utils.cpp {@code equal}/{@code eqHelp} (:521-813, with
 * {@code equalRespectingConstants}, UtilsExports.cpp:99-120) and {@code cmp} (:363-499, with
 * {@code compareUnboxableSlot}, :232-292).
 *
 * <p>JVM mapping. Natively Int, Float and Char fields are usually raw slots compared by value (Floats
 * with IEEE {@code ==}), while two boxed words that are the same object are equal before anything is
 * read ({@code eqHelp}: {@code if (a == b) return true}). Here every field is boxed (D4), so a
 * {@code Double} met inside a container is compared as the raw slot it stands for, by IEEE
 * {@code ==} even when both sides are one object; every other pair, and the top-level pair, is first
 * compared by reference. So {@code x == x} is True for a NaN {@code x} passed to a polymorphic
 * {@code ==} (the same heap word natively), while {@code (nan, 1) == (nan, 1)} built twice is False.
 */
public final class Structural {
    private Structural() {}

    /** The reserved constructor tag of elm/core's {@code Dict.RBNode_elm_builtin} (Utils.cpp:44, CtorTag.elm). */
    public static final int CTOR_DICT_RBNODE = 0xFFFF;

    /** The tag {@code eco.get_tag} reports for the Empty constant (Heap.hpp {@code CONSTANT_TAG}). */
    public static final int CONSTANT_TAG = 0xFFFD;

    /**
     * The native heap tag (runtime/src/allocator/Heap.hpp {@code Tag}) of the object a JVM value
     * stands for, used where native code orders or reports by tag.
     */
    static int heapTag(Object v) {
        return switch (v) {
            case Long l -> 0;
            case Double d -> 1;
            case ElmChar c -> 2;
            case String s -> 3;
            case Tuple2 t -> 4;
            case Tuple3 t -> 5;
            case Cons c -> 6;
            case Custom c -> 7;
            case Record r -> 8;
            case Closure c -> 11;
            case Object[] a -> 15;
            default -> 31;
        };
    }

    // --- Equality ----------------------------------------------------------------------------------

    /**
     * Returns whether {@code a} and {@code b} are equal Elm values ({@code Elm_Kernel_Utils_equal},
     * {@code eco.value.eq}). The same object is equal to itself, NaN-holding or not. A constant (Empty,
     * a nullary constructor, a Bool) equals only the same constant, except that Empty equals a
     * zero-length String. Strings compare by content, Ints and Chars by value, Floats by IEEE
     * {@code ==}; tuples, list cells, Customs (tag, then fields), Records and JsArrays slot by slot;
     * a Dict by its in-order key/value pairs; functions are unequal (eco's divergence from elm/core's
     * crash).
     */
    public static boolean equal(Object a, Object b) {
        if (a == b) {
            return true;
        }
        // Iterative: a work list of pairs that must all be equal. Native code bounds its recursion by
        // deferring pairs past depth 100 (Utils.cpp:521-535); the order in which the pairs of a
        // conjunction are compared does not change it, so the result is the same.
        ArrayDeque<Object> work = new ArrayDeque<>();
        if (!shallowEqual(a, b, work)) {
            return false;
        }
        while (!work.isEmpty()) {
            Object y = work.pop();
            Object x = work.pop();
            // A Double inside a container stands for a raw Float slot: IEEE ==, never identity.
            if (x instanceof Double dx && y instanceof Double dy) {
                if (dx.doubleValue() != dy.doubleValue()) {
                    return false;
                }
                continue;
            }
            if (!shallowEqual(x, y, work)) {
                return false;
            }
        }
        return true;
    }

    private static void push(ArrayDeque<Object> work, Object x, Object y) {
        work.push(x);
        work.push(y);
    }

    /**
     * Decides what can be decided of {@code x == y} without descending, pushing the child pairs that
     * must also be equal; returns false if already unequal.
     */
    private static boolean shallowEqual(Object x, Object y, ArrayDeque<Object> work) {
        if (x == y) {
            return true;
        }
        boolean xc = Printer.isConstant(x);
        boolean yc = Printer.isConstant(y);
        if (xc || yc) {
            if (x instanceof Boolean bx && y instanceof Boolean by) {
                return bx.booleanValue() == by.booleanValue();
            }
            if (xc && yc) {
                return false;
            }
            Object other = xc ? y : x;
            return (xc ? x : y) == Empty.INSTANCE && other instanceof String s && s.isEmpty();
        }
        if (x == null || y == null) {
            return false;
        }
        switch (x) {
            case String sx -> {
                return y instanceof String sy && sx.equals(sy);
            }
            case Long lx -> {
                return y instanceof Long ly && lx.longValue() == ly.longValue();
            }
            case Double dx -> {
                return y instanceof Double dy && dx.doubleValue() == dy.doubleValue();
            }
            case ElmChar cx -> {
                return y instanceof ElmChar cy && cx.code == cy.code;
            }
            case Tuple2 tx -> {
                if (!(y instanceof Tuple2 ty)) {
                    return false;
                }
                push(work, tx.a, ty.a);
                push(work, tx.b, ty.b);
                return true;
            }
            case Tuple3 tx -> {
                if (!(y instanceof Tuple3 ty)) {
                    return false;
                }
                push(work, tx.a, ty.a);
                push(work, tx.b, ty.b);
                push(work, tx.c, ty.c);
                return true;
            }
            case Cons cx -> {
                if (!(y instanceof Cons cy)) {
                    return false;
                }
                // The spine is walked here, so a long list does not fill the work list with tails.
                Object p = cx;
                Object q = cy;
                while (p instanceof Cons pc && q instanceof Cons qc) {
                    if (pc == qc) {
                        return true; // shared tail
                    }
                    push(work, pc.head, qc.head);
                    p = pc.tail;
                    q = qc.tail;
                }
                return p == q || shallowEqual(p, q, work);
            }
            case Custom ux -> {
                if (!(y instanceof Custom uy)) {
                    return false;
                }
                if (ux.tag == CTOR_DICT_RBNODE || uy.tag == CTOR_DICT_RBNODE) {
                    return dictPairs(ux, uy, work);
                }
                if (ux.tag != uy.tag || ux.fields.length != uy.fields.length) {
                    return false;
                }
                for (int i = 0; i < ux.fields.length; i++) {
                    push(work, ux.fields[i], uy.fields[i]);
                }
                return true;
            }
            case Record rx -> {
                if (!(y instanceof Record ry) || rx.fields.length != ry.fields.length) {
                    return false;
                }
                for (int i = 0; i < rx.fields.length; i++) {
                    push(work, rx.fields[i], ry.fields[i]);
                }
                return true;
            }
            case Object[] ax -> {
                if (!(y instanceof Object[] ay) || ax.length != ay.length) {
                    return false;
                }
                for (int i = 0; i < ax.length; i++) {
                    push(work, ax[i], ay[i]);
                }
                return true;
            }
            default -> {
                // Closures (Tag_Closure: False, eco's divergence) and any other object.
                return false;
            }
        }
    }

    /**
     * {@code dictEq} (Utils.cpp:865-913): walks both trees in order, in step, and pushes their key and
     * value pairs; colours and shape are ignored. A node that is not a Dict node ends that tree's walk.
     */
    private static boolean dictPairs(Custom a, Custom b, ArrayDeque<Object> work) {
        ArrayDeque<Custom> as = new ArrayDeque<>();
        ArrayDeque<Custom> bs = new ArrayDeque<>();
        pushLeftSpine(as, a);
        pushLeftSpine(bs, b);
        while (!as.isEmpty() && !bs.isEmpty()) {
            Custom an = as.pop();
            Custom bn = bs.pop();
            push(work, an.fields[1], bn.fields[1]);
            push(work, an.fields[2], bn.fields[2]);
            pushLeftSpine(as, asDictNode(an.fields[4]));
            pushLeftSpine(bs, asDictNode(bn.fields[4]));
        }
        return as.isEmpty() && bs.isEmpty();
    }

    private static Custom asDictNode(Object v) {
        return v instanceof Custom c ? c : null;
    }

    private static void pushLeftSpine(ArrayDeque<Custom> stack, Custom node) {
        while (node != null && node.tag == CTOR_DICT_RBNODE && node.fields.length == 5) {
            stack.push(node);
            node = asDictNode(node.fields[3]);
        }
    }

    // --- Ordering ------------------------------------------------------------------------------------

    /**
     * Float's total order for {@code compare} ({@code compareFloat}, Utils.hpp:89-96): NaN equals NaN
     * and is above every number; -0 equals +0. Not {@code Double.compare}, which orders -0 below +0.
     */
    public static int compareFloat(double a, double b) {
        if (a < b) {
            return -1;
        }
        if (a > b) {
            return 1;
        }
        if (a == b) {
            return 0;
        }
        boolean an = a != a;
        boolean bn = b != b;
        return an == bn ? 0 : (an ? 1 : -1);
    }

    /**
     * Returns the order of {@code a} and {@code b}: negative, zero or positive, unclamped
     * ({@code Utils::cmp}, Utils.cpp:363-499). Ints numerically, Floats by {@link #compareFloat},
     * Chars by code point, Strings by UTF-16 unit, tuples left to right, lists element-wise with a
     * proper prefix below. A constant is below any object except that Empty equals a zero-length
     * String; two constants are equal. Values of different kinds order by native heap tag; Customs,
     * Records and other values Elm cannot order compare equal.
     */
    public static int cmp(Object a, Object b) {
        boolean ac = a == null || Printer.isConstant(a);
        boolean bc = b == null || Printer.isConstant(b);
        if (ac && bc) {
            return 0;
        }
        if (ac) {
            return b instanceof String s && s.isEmpty() ? 0 : -1;
        }
        if (bc) {
            return a instanceof String s && s.isEmpty() ? 0 : 1;
        }
        if (a instanceof String sa && b instanceof String sb) {
            return sa.compareTo(sb);
        }
        int ta = heapTag(a);
        int tb = heapTag(b);
        if (ta != tb) {
            return ta - tb;
        }
        switch (a) {
            case Long la -> {
                return Long.compare(la, (Long) b);
            }
            case Double da -> {
                return compareFloat(da, (Double) b);
            }
            case ElmChar ca -> {
                return Integer.compareUnsigned(ca.code, ((ElmChar) b).code);
            }
            case Tuple2 x -> {
                Tuple2 y = (Tuple2) b;
                int o = cmpSlot(x.a, y.a);
                return o != 0 ? o : cmpSlot(x.b, y.b);
            }
            case Tuple3 x -> {
                Tuple3 y = (Tuple3) b;
                int o = cmpSlot(x.a, y.a);
                if (o != 0) {
                    return o;
                }
                o = cmpSlot(x.b, y.b);
                return o != 0 ? o : cmpSlot(x.c, y.c);
            }
            case Cons x -> {
                Object p = x;
                Object q = b;
                while (p instanceof Cons pc && q instanceof Cons qc) {
                    int o = cmpSlot(pc.head, qc.head);
                    if (o != 0) {
                        return o;
                    }
                    p = pc.tail;
                    q = qc.tail;
                }
                boolean pMore = p instanceof Cons;
                boolean qMore = q instanceof Cons;
                if (pMore) {
                    return 1;
                }
                if (qMore) {
                    return -1;
                }
                return 0;
            }
            default -> {
                return 0;
            }
        }
    }

    /**
     * {@code compareUnboxableSlot} for a boxed slot: two constants that are the same are equal; Empty
     * against a String is 0 when the String is empty and below it otherwise; any other constant is
     * below an object; two objects go to {@link #cmp}.
     */
    private static int cmpSlot(Object a, Object b) {
        if (a == b) {
            return 0;
        }
        return cmp(a, b);
    }
}
