package runtime.support;

import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.ERope;
import eco.runtime.EStr;
import eco.runtime.EStrs;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.JsArrays;
import eco.runtime.NullCons;
import eco.runtime.Record;
import eco.runtime.Shape;
import eco.runtime.Shapes;
import eco.runtime.StructuralValue;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import java.util.ArrayDeque;
import java.util.function.BiPredicate;

/**
 * THE ORACLE: a verbatim copy of eco.runtime.Structural as it was before phase 5 sub-plan 09 (the
 * single-loop work-list walker), kept so StructuralAgreementTest can check the split implementation
 * against it. Only the package changed: {@code Printer.isConstant} is inlined as {@link #isConstant}, and
 * the registry of Custom equalities is this class's own (a test registers the same ranges in both).
 *
 * <p>Structural equality and ordering of Elm values (R3 §6), ports of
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
public final class StructuralOracle {
    private StructuralOracle() {}

    /**
     * The text of a String object in either representation (a {@code java.lang.String}, an
     * {@link EStr} or an {@link ERope}; phase 5 step A), or null for anything else (Empty included).
     */
    static String text(Object v) {
        if (v instanceof String s) {
            return s;
        }
        return v instanceof EStr || v instanceof ERope ? EStrs.toJava(v) : null;
    }


    /** {@code eco.runtime.isConstant} (package-private there). */
    static boolean isConstant(Object v) {
        return v == Empty.INSTANCE || v instanceof NullCons || v instanceof Boolean;
    }

    /** The reserved constructor tag of elm/core's {@code Dict.RBNode_elm_builtin} (Utils.cpp:44, CtorTag.elm). */
    public static final int CTOR_DICT_RBNODE = 0xFFFF;

    /**
     * The constructor tags of elm/json's Value forms, {@code json::kInt} (0xFFF0) to {@code json::kView}
     * (0xFFF5) (runtime/src/allocator/JsonValue.hpp:47-56).
     */
    public static final int JSON_CTOR_MIN = 0xFFF0;
    public static final int JSON_CTOR_MAX = 0xFFF5;

    /** One registered equality of Customs whose tags are both in [min, max]. */
    private record CustomEquality(int min, int max, BiPredicate<Object, Object> eq) {}

    /** The registered Custom equalities (copy on write; read without a lock). */
    private static volatile CustomEquality[] customEqualities = new CustomEquality[0];

    /**
     * Registers the equality of two kernel values that are {@link Custom}s with reserved constructor
     * tags in {@code [minTag, maxTag]} (a kernel value type that has its own class implements
     * {@link StructuralValue} instead). {@link #equal} calls {@code eq} for two Customs whose tags are
     * both in the range, at any depth, after the Dict check and instead of comparing tag and fields;
     * {@code eq} decides deep equality itself. A later registration of the same range replaces the
     * earlier one. Only equality: natively {@code compare} orders Customs as equal anyway.
     */
    public static synchronized void registerCustomEquality(int minTag, int maxTag, BiPredicate<Object, Object> eq) {
        java.util.List<CustomEquality> l = new java.util.ArrayList<>();
        for (CustomEquality c : customEqualities) {
            if (c.min != minTag || c.max != maxTag) {
                l.add(c);
            }
        }
        l.add(new CustomEquality(minTag, maxTag, eq));
        customEqualities = l.toArray(new CustomEquality[0]);
    }

    /**
     * Installs the equality of two elm/json Values (Customs with tags 0xFFF0-0xFFF5), as
     * elm-kernel-cpp/src/core/Utils.cpp:745-749 calls {@code json::equal}: an Int equals the Float of
     * the same number and an object's members compare in any order. The elm/json kernel
     * ({@code eco.kernel.elm.json.JsonValue}) calls it before it builds its first Value.
     */
    public static void setJsonEquality(BiPredicate<Object, Object> eq) {
        registerCustomEquality(JSON_CTOR_MIN, JSON_CTOR_MAX, eq);
    }

    /** The tag {@code eco.get_tag} reports for the Empty constant (Heap.hpp {@code CONSTANT_TAG}). */
    public static final int CONSTANT_TAG = 0xFFFD;

    /**
     * The native heap tag (runtime/src/allocator/Heap.hpp {@code Tag}) of the object a JVM value
     * stands for, used where native code orders or reports by tag.
     */
    public static int heapTag(Object v) {
        return switch (v) {
            case Long l -> 0;
            case Double d -> 1;
            case ElmChar c -> 2;
            case String s -> 3;
            case EStr s -> 3;
            case ERope s -> 3;
            case Tuple2 t -> 4;
            case Tuple3 t -> 5;
            case Cons c -> 6;
            case Custom c -> 7;
            case Record r -> 8;
            case Closure c -> 11;
            default -> JsArrays.isArray(v) ? 15 : 31;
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

    /**
     * Two JsArrays (JsArrays): equal lengths (any two zero-length arrays are the empty array, whatever their
     * class), then element by element: raw for two primitive arrays of one kind, else through the work list
     * (boxed elements, or a boxed view where the classes differ, which no well-typed program compares).
     */
    private static boolean arrayElements(Object x, Object y, ArrayDeque<Object> work) {
        if (!JsArrays.isArray(y)) {
            return false;
        }
        int n = JsArrays.length(x);
        if (n != JsArrays.length(y)) {
            return false;
        }
        if (n == 0) {
            return true;
        }
        int kx = JsArrays.kind(x);
        int ky = JsArrays.kind(y);
        if (kx == ky && kx != Shapes.KIND_BOXED) {
            return JsArrays.primitiveElementsEqual(x, y);
        }
        if (kx == Shapes.KIND_BOXED && ky == Shapes.KIND_BOXED) {
            Object[] ax = JsArrays.objects(x);
            Object[] ay = JsArrays.objects(y);
            for (int i = 0; i < n; i++) {
                push(work, ax[i], ay[i]);
            }
            return true;
        }
        for (int i = 0; i < n; i++) {
            push(work, JsArrays.get(x, i), JsArrays.get(y, i));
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
        boolean xc = isConstant(x);
        boolean yc = isConstant(y);
        if (xc || yc) {
            if (x instanceof Boolean bx && y instanceof Boolean by) {
                return bx.booleanValue() == by.booleanValue();
            }
            if (xc && yc) {
                return false;
            }
            Object other = xc ? y : x;
            return (xc ? x : y) == Empty.INSTANCE && "".equals(text(other));
        }
        if (x == null || y == null) {
            return false;
        }
        if (text(x) != null) {
            return text(x).equals(text(y));
        }
        switch (x) {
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
                return pushSlots(tx, ty, 2, work);
            }
            case Tuple3 tx -> {
                if (!(y instanceof Tuple3 ty)) {
                    return false;
                }
                return pushSlots(tx, ty, 3, work);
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
                    int k = pc.headKind();
                    if (k == Shapes.KIND_BOXED || k != qc.headKind()) {
                        push(work, pc.head(), qc.head());
                    } else if (!(k == Shapes.KIND_INT ? pc.headLong() == qc.headLong()
                            : k == Shapes.KIND_FLOAT ? pc.headDouble() == qc.headDouble()
                            : pc.headChar() == qc.headChar())) {
                        return false;
                    }
                    p = pc.tail();
                    q = qc.tail();
                }
                return p == q || shallowEqual(p, q, work);
            }
            case Custom ux -> {
                if (!(y instanceof Custom uy)) {
                    return false;
                }
                if (ux.tag() == CTOR_DICT_RBNODE || uy.tag() == CTOR_DICT_RBNODE) {
                    return dictPairs(ux, uy, work);
                }
                for (CustomEquality c : customEqualities) {
                    if (ux.tag() >= c.min && ux.tag() <= c.max && uy.tag() >= c.min && uy.tag() <= c.max) {
                        return c.eq.test(ux, uy);
                    }
                }
                if (ux.tag() != uy.tag() || ux.arity() != uy.arity()) {
                    return false;
                }
                return pushSlots(ux, uy, ux.arity(), work);
            }
            case Record rx -> {
                if (!(y instanceof Record ry) || rx.arity() != ry.arity()) {
                    return false;
                }
                return pushSlots(rx, ry, rx.arity(), work);
            }
            case StructuralValue sv -> {
                // A kernel value compared by content (StructuralValue; Bytes: Utils.cpp:610-616).
                return sv.structEquals(y);
            }
            default -> {
                if (JsArrays.isArray(x)) {
                    return arrayElements(x, y, work);
                }
                // Closures (Tag_Closure: False, eco's divergence) and any other object.
                return false;
            }
        }
    }

    /**
     * Slots {@code 0..n-1} of two shapes of the same family: a pair of typed slots of one kind is compared
     * here, without boxing (Ints and Chars by value, Floats by IEEE {@code ==}, as a pushed pair of boxes
     * would be); any other pair is pushed. Returns false if a typed pair is already unequal. Comparing
     * by kind, never by class, makes a generic and a typed instance of one value equal (values-and-shapes.md §2
     * "Generic walkers").
     */
    private static boolean pushSlots(Shape x, Shape y, int n, ArrayDeque<Object> work) {
        for (int i = 0; i < n; i++) {
            if (!pushSlot(x, y, i, work)) {
                return false;
            }
        }
        return true;
    }

    private static boolean pushSlot(Shape x, Shape y, int i, ArrayDeque<Object> work) {
        int k = x.kind(i);
        if (k == Shapes.KIND_BOXED || k != y.kind(i)) {
            push(work, x.get(i), y.get(i));
            return true;
        }
        return switch (k) {
            case Shapes.KIND_INT -> x.getLong(i) == y.getLong(i);
            case Shapes.KIND_FLOAT -> x.getDouble(i) == y.getDouble(i);
            default -> x.getChar(i) == y.getChar(i);
        };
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
            if (!pushSlot(an, bn, 1, work) || !pushSlot(an, bn, 2, work)) {
                return false;
            }
            pushLeftSpine(as, asDictNode(an.get(4)));
            pushLeftSpine(bs, asDictNode(bn.get(4)));
        }
        return as.isEmpty() && bs.isEmpty();
    }

    private static Custom asDictNode(Object v) {
        return v instanceof Custom c ? c : null;
    }

    private static void pushLeftSpine(ArrayDeque<Custom> stack, Custom node) {
        while (node != null && node.tag() == CTOR_DICT_RBNODE && node.arity() == 5) {
            stack.push(node);
            node = asDictNode(node.get(3));
        }
    }

    // --- Ordering ------------------------------------------------------------------------------------

    /**
     * {@link #equal} of slot {@code i} of {@code a} and slot {@code j} of {@code b}, read in their kinds: two
     * Int, Float or Char slots compare as primitives (a Float NaN unequal, as two boxed NaNs are), with no box;
     * anything else as {@code equal(a.get(i), b.get(j))}.
     */
    public static boolean equalSlots(Shape a, int i, Shape b, int j) {
        int k = a.kind(i);
        if (k != 0 && k == b.kind(j)) {
            return switch (k) {
                case 1 -> a.getLong(i) == b.getLong(j);
                case 2 -> a.getDouble(i) == b.getDouble(j);
                default -> a.getChar(i) == b.getChar(j);
            };
        }
        return equal(a.get(i), b.get(j));
    }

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
        boolean ac = a == null || isConstant(a);
        boolean bc = b == null || isConstant(b);
        if (ac && bc) {
            return 0;
        }
        if (ac) {
            return "".equals(text(b)) ? 0 : -1;
        }
        if (bc) {
            return "".equals(text(a)) ? 0 : 1;
        }
        if (text(a) != null && text(b) != null) {
            return text(a).compareTo(text(b));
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
                int o = cmpSlotAt(x, y, 0);
                return o != 0 ? o : cmpSlotAt(x, y, 1);
            }
            case Tuple3 x -> {
                Tuple3 y = (Tuple3) b;
                int o = cmpSlotAt(x, y, 0);
                if (o != 0) {
                    return o;
                }
                o = cmpSlotAt(x, y, 1);
                return o != 0 ? o : cmpSlotAt(x, y, 2);
            }
            case Cons x -> {
                Object p = x;
                Object q = b;
                while (p instanceof Cons pc && q instanceof Cons qc) {
                    int k = pc.headKind();
                    int o = k == Shapes.KIND_BOXED || k != qc.headKind() ? cmpSlot(pc.head(), qc.head())
                            : k == Shapes.KIND_INT ? Long.compare(pc.headLong(), qc.headLong())
                            : k == Shapes.KIND_FLOAT ? compareFloat(pc.headDouble(), qc.headDouble())
                            : Integer.compareUnsigned(pc.headChar(), qc.headChar());
                    if (o != 0) {
                        return o;
                    }
                    p = pc.tail();
                    q = qc.tail();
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
     * {@code compareUnboxableSlot}: slot {@code i} of two tuples; a pair of typed slots of one kind is
     * ordered here without boxing, exactly as {@link #cmp} orders the two boxes.
     */
    private static int cmpSlotAt(Shape x, Shape y, int i) {
        int k = x.kind(i);
        if (k == Shapes.KIND_BOXED || k != y.kind(i)) {
            return cmpSlot(x.get(i), y.get(i));
        }
        return switch (k) {
            case Shapes.KIND_INT -> Long.compare(x.getLong(i), y.getLong(i));
            case Shapes.KIND_FLOAT -> compareFloat(x.getDouble(i), y.getDouble(i));
            default -> Integer.compareUnsigned(x.getChar(i), y.getChar(i));
        };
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
