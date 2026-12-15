package eco.runtime;

import java.util.function.BiPredicate;

/**
 * Structural equality and ordering of Elm values (R3 §6), ports of
 * elm-kernel-cpp/src/core/Utils.cpp {@code equal}/{@code eqHelp} (:521-813, with
 * {@code equalRespectingConstants}, UtilsExports.cpp:99-120) and {@code cmp} (:363-499, with
 * {@code compareUnboxableSlot}, :232-292).
 *
 * <p>JVM mapping. Natively Int, Float and Char fields are usually raw slots compared by value (Floats
 * with IEEE {@code ==}), while two boxed words that are the same object are equal before anything is
 * read ({@code eqHelp}: {@code if (a == b) return true}). Here a field may be boxed (D4), so a
 * {@code Double} met inside a container is compared as the raw slot it stands for, by IEEE
 * {@code ==} even when both sides are one object; every other pair, and the top-level pair, is first
 * compared by reference. So {@code x == x} is True for a NaN {@code x} passed to a polymorphic
 * {@code ==} (the same heap word natively), while {@code (nan, 1) == (nan, 1)} built twice is False.
 *
 * <p>Shape of the code (phase 5 H14, plans/jvm-phase5-09-equality.md). {@link #equal} and {@link #cmp}
 * are small entries (below HotSpot's 325-byte inlining limit) that settle identity, strings, scalars,
 * values of different families and Customs of different tags without allocating. Each family (Customs,
 * Records, 2- and 3-tuples, list cells, Dicts, JsArrays) has its own slot loop, so the virtual
 * {@code kind}/{@code getLong}/... call sites of one family's loop never see another family's classes
 * (one shared loop goes megamorphic: RD §7.2). A nested pair is compared by bounded recursion
 * ({@link #MAX_DEPTH} levels, no allocation); below that the explicit work list ({@link Work}) is
 * created and the rest of the walk is iterative, so the Java stack never grows with the value's depth.
 * All String handling is in {@link #isStr}, {@link #strEq} and {@link #strCmp}.
 */
public final class Structural {
    private Structural() {}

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
     * The smallest tag that needs {@link #customSpecial}: {@link #CTOR_DICT_RBNODE} or the lowest
     * registered {@code min}. Two Customs whose tags are both below it are compared by tag and fields.
     */
    private static volatile int specialTagMin = CTOR_DICT_RBNODE;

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
        int m = CTOR_DICT_RBNODE;
        for (CustomEquality c : customEqualities) {
            if (c.min != minTag || c.max != maxTag) {
                l.add(c);
                m = Math.min(m, c.min);
            }
        }
        l.add(new CustomEquality(minTag, maxTag, eq));
        // The array first: a reader that sees the new minimum also sees the new entry.
        customEqualities = l.toArray(new CustomEquality[0]);
        specialTagMin = Math.min(m, minTag);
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
    static int heapTag(Object v) {
        if (isStr(v)) {
            return 3;
        }
        return switch (v) {
            case Long l -> 0;
            case Double d -> 1;
            case ElmChar c -> 2;
            case Tuple2 t -> 4;
            case Tuple3 t -> 5;
            case Cons c -> 6;
            case Custom c -> 7;
            case Record r -> 8;
            case Closure c -> 11;
            default -> JsArrays.isArray(v) ? 15 : otherTag(v);
        };
    }

    /** Fails ({@link StrCheck#stray}) when {@code x} or {@code y} is a stray {@code java.lang.String}. */
    private static void noJavaString(Object x, Object y) {
        if (x instanceof String || y instanceof String) {
            throw StrCheck.stray(x instanceof String ? x : y);
        }
    }

    /** The tag of a value of no other kind (31); a stray {@code java.lang.String} fails. */
    private static int otherTag(Object v) {
        if (v instanceof String) {
            throw StrCheck.stray(v);
        }
        return 31;
    }


    // --- Strings (the only String-aware code in this class) -----------------------------------------

    /**
     * Whether {@code v} is a String object (not the Empty constant): an {@link EStr} or an
     * {@link ERope} (H8 step 4: nothing else is an Elm String; a stray {@code java.lang.String}
     * fails in {@link #strEq}, {@link #other} or {@link #heapTag}, off the fast paths).
     */
    private static boolean isStr(Object v) {
        return v instanceof EStr || v instanceof ERope;
    }


    /**
     * {@code a == b} where at least one side {@link #isStr}: Strings by UTF-16 units, whatever their
     * forms; a String and the Empty constant are equal when the String has no units (native's rule,
     * HEAP_071; no zero-length EStr/ERope exists, H2); a String and anything else are unequal, a
     * stray {@code java.lang.String} fails.

     */
    private static boolean strEq(Object a, Object b) {
        if (isStr(a) && isStr(b)) {
            return Rt.stringEq(a, b) != 0;
        }
        Object other = isStr(a) ? b : a;
        Object s = isStr(a) ? a : b;
        if (other instanceof String) {
            throw StrCheck.stray(other);
        }
        return other == Empty.INSTANCE && Rt.stringLength(s) == 0;
    }

    /**
     * {@code compare a b} where at least one side {@link #isStr} and the other is a String or a constant
     * (Empty, a nullary constructor, a Bool, or null): two Strings by unsigned UTF-16 unit, unclamped
     * ({@link Rt#stringCompare}); a constant against a String is 0 when the String is empty, else the
     * constant is below (-1 or 1, Utils.cpp {@code cmp}'s constant rule).
     */
    private static int strCmp(Object a, Object b) {
        if (isStr(a)) {
            if (isStr(b)) {
                return Rt.stringCompare(a, b);
            }
            return Rt.stringLength(a) == 0 ? 0 : 1;
        }
        return Rt.stringLength(b) == 0 ? 0 : -1;
    }

    // --- Equality ----------------------------------------------------------------------------------

    /**
     * Levels of nested structure compared by plain recursion before the walk switches to the explicit
     * work list. A constant, so the Java stack depth stays bounded whatever the value's depth.
     */
    private static final int MAX_DEPTH = 6;

    /**
     * Returns whether {@code a} and {@code b} are equal Elm values ({@code Elm_Kernel_Utils_equal},
     * {@code eco.value.eq}). The same object is equal to itself, NaN-holding or not. A constant (Empty,
     * a nullary constructor, a Bool) equals only the same constant, except that Empty equals a
     * zero-length String. Strings compare by content, Ints and Chars by value, Floats by IEEE
     * {@code ==}; tuples, list cells, Customs (tag, then fields), Records and JsArrays slot by slot;
     * a Dict by its in-order key/value pairs; functions are unequal (eco's divergence from elm/core's
     * crash).
     *
     * <p>Native code bounds its recursion by deferring pairs past depth 100 (Utils.cpp:521-535); the order
     * in which the pairs of a conjunction are compared does not change the result.
     */
    public static boolean equal(Object a, Object b) {
        return a == b || notSame(a, b, null, 0);
    }

    /**
     * {@code a == b} for two references that are not the same object (or a pair taken from the work list,
     * which {@link #leaf} has not settled). With {@code w == null} the call decides the whole answer
     * ({@code d} is its recursion depth); with a work list it compares what it can and pushes the nested
     * pairs that must also be equal onto {@code w}.
     */
    private static boolean notSame(Object x, Object y, Work w, int d) {
        if (x instanceof Custom ux) {
            if (!(y instanceof Custom uy)) {
                return false;
            }
            int t = ux.tag();
            int u = uy.tag();
            int m = specialTagMin;
            if (t >= m || u >= m) {
                return customSpecial(ux, uy, w, d);
            }
            return t == u && customs(ux, uy, w, d);
        }
        if (isStr(x) || isStr(y)) {
            return strEq(x, y);
        }
        if (x instanceof Long lx) {
            return y instanceof Long ly && lx.longValue() == ly.longValue();
        }
        if (x instanceof Record rx) {
            return y instanceof Record ry && records(rx, ry, w, d);
        }
        if (x instanceof Tuple2 tx) {
            return y instanceof Tuple2 ty && tuple2s(tx, ty, w, d);
        }
        if (x instanceof Cons cx) {
            return y instanceof Cons cy && lists(cx, cy, w, d);
        }
        return other(x, y, w, d);
    }

    /** {@link #notSame} for the rarer cases: null, constants, Floats, Chars, 3-tuples, kernel values, JsArrays. */
    private static boolean other(Object x, Object y, Work w, int d) {
        if (x == null || y == null) {
            return false;
        }
        if (Printer.isConstant(x) || Printer.isConstant(y)) {
            // Two different constants, or a constant and an object (Empty against a String is strEq's).
            noJavaString(x, y);
            return x instanceof Boolean bx && y instanceof Boolean by && bx.booleanValue() == by.booleanValue();
        }
        switch (x) {
            case Double dx -> {
                return y instanceof Double dy && dx.doubleValue() == dy.doubleValue();
            }
            case ElmChar cx -> {
                return y instanceof ElmChar cy && cx.code == cy.code;
            }
            case Tuple3 tx -> {
                return y instanceof Tuple3 ty && tuple3s(tx, ty, w, d);
            }
            case StructuralValue sv -> {
                // A kernel value compared by content (StructuralValue; Bytes: Utils.cpp:610-616).
                return sv.structEquals(y);
            }
            default -> {
                if (JsArrays.isArray(x)) {
                    return arrays(x, y, w, d);
                }
                noJavaString(x, y);
                // Closures (Tag_Closure: False, eco's divergence) and any other object.
                return false;
            }
        }
    }

    /**
     * Settles a nested pair (two slot values, list heads or array elements) without descending: 1 equal,
     * 0 unequal, -1 when it needs {@link #notSame}. A {@code Double} pair is a raw Float slot: IEEE
     * {@code ==}, even for one object; any other identical pair is equal.
     */
    private static int leaf(Object p, Object q) {
        if (p instanceof Double dp) {
            return q instanceof Double dq && dp.doubleValue() == dq.doubleValue() ? 1 : 0;
        }
        if (p == q) {
            return 1;
        }
        if (isStr(p) || isStr(q)) {
            return strEq(p, q) ? 1 : 0;
        }
        if (p instanceof Long lp) {
            return q instanceof Long lq && lp.longValue() == lq.longValue() ? 1 : 0;
        }
        if (p instanceof Custom cp) {
            if (!(q instanceof Custom cq)) {
                return 0;
            }
            int t = cp.tag();
            int u = cq.tag();
            int m = specialTagMin;
            return t != u && t < m && u < m ? 0 : -1;
        }
        if (p == null || q == null || Printer.isConstant(p) || Printer.isConstant(q)) {
            return p instanceof Boolean bp && q instanceof Boolean bq && bp.booleanValue() == bq.booleanValue() ? 1 : 0;
        }
        return -1;
    }

    /**
     * A nested pair of a family loop: {@link #leaf}, else (no work list yet and recursion left) the full
     * answer by recursion. 1 equal, 0 unequal, -1 when the caller must push the pair onto the work list.
     */
    private static int nested(Object p, Object q, Work w, int d) {
        int r = leaf(p, q);
        if (r >= 0) {
            return r;
        }
        if (w == null && d < MAX_DEPTH) {
            return notSame(p, q, null, d + 1) ? 1 : 0;
        }
        return -1;
    }

    /**
     * Same-tag ordinary Customs: arity, then slot by slot. A pair of typed slots of one kind is compared
     * raw (Ints and Chars by value, Floats by IEEE {@code ==}); any other pair goes to {@link #nested}.
     * Comparing by kind, never by class, makes a generic and a typed instance of one value equal
     * (values-and-shapes.md §2 "Generic walkers"); two instances of one typed class have the same kinds.
     */
    private static boolean customs(Custom x, Custom y, Work w, int d) {
        int n = x.arity();
        if (n != y.arity()) {
            return false;
        }
        Work own = null;
        boolean same = x.getClass() == y.getClass() && !(x instanceof GenericCustom);
        for (int i = 0; i < n; i++) {
            int k = x.kind(i);
            if (k != Shapes.KIND_BOXED && (same || k == y.kind(i))) {
                if (k == Shapes.KIND_INT ? x.getLong(i) != y.getLong(i)
                        : k == Shapes.KIND_FLOAT ? !(x.getDouble(i) == y.getDouble(i))
                        : x.getChar(i) != y.getChar(i)) {
                    return false;
                }
            } else {
                Object p = x.get(i);
                Object q = y.get(i);
                int r = nested(p, q, w == null ? own : w, d);
                if (r == 0) {
                    return false;
                }
                if (r < 0) {
                    if (w != null) {
                        w.push(p, q);
                    } else {
                        if (own == null) {
                            own = new Work();
                        }
                        own.push(p, q);
                    }
                }
            }
        }
        return own == null || drain(own);
    }

    /** {@link #customs} for Records (their own loop: RD §7.2). */
    private static boolean records(Record x, Record y, Work w, int d) {
        int n = x.arity();
        if (n != y.arity()) {
            return false;
        }
        Work own = null;
        boolean same = x.getClass() == y.getClass() && !(x instanceof GenericRecord);
        for (int i = 0; i < n; i++) {
            int k = x.kind(i);
            if (k != Shapes.KIND_BOXED && (same || k == y.kind(i))) {
                if (k == Shapes.KIND_INT ? x.getLong(i) != y.getLong(i)
                        : k == Shapes.KIND_FLOAT ? !(x.getDouble(i) == y.getDouble(i))
                        : x.getChar(i) != y.getChar(i)) {
                    return false;
                }
            } else {
                Object p = x.get(i);
                Object q = y.get(i);
                int r = nested(p, q, w == null ? own : w, d);
                if (r == 0) {
                    return false;
                }
                if (r < 0) {
                    if (w != null) {
                        w.push(p, q);
                    } else {
                        if (own == null) {
                            own = new Work();
                        }
                        own.push(p, q);
                    }
                }
            }
        }
        return own == null || drain(own);
    }

    /** {@link #customs} for 2-tuples (every tuple class is typed: same class, same kinds). */
    private static boolean tuple2s(Tuple2 x, Tuple2 y, Work w, int d) {
        Work own = null;
        boolean same = x.getClass() == y.getClass();
        for (int i = 0; i < 2; i++) {
            int k = x.kind(i);
            if (k != Shapes.KIND_BOXED && (same || k == y.kind(i))) {
                if (k == Shapes.KIND_INT ? x.getLong(i) != y.getLong(i)
                        : k == Shapes.KIND_FLOAT ? !(x.getDouble(i) == y.getDouble(i))
                        : x.getChar(i) != y.getChar(i)) {
                    return false;
                }
            } else {
                Object p = x.get(i);
                Object q = y.get(i);
                int r = nested(p, q, w == null ? own : w, d);
                if (r == 0) {
                    return false;
                }
                if (r < 0) {
                    if (w != null) {
                        w.push(p, q);
                    } else {
                        if (own == null) {
                            own = new Work();
                        }
                        own.push(p, q);
                    }
                }
            }
        }
        return own == null || drain(own);
    }

    /** {@link #customs} for 3-tuples. */
    private static boolean tuple3s(Tuple3 x, Tuple3 y, Work w, int d) {
        Work own = null;
        boolean same = x.getClass() == y.getClass();
        for (int i = 0; i < 3; i++) {
            int k = x.kind(i);
            if (k != Shapes.KIND_BOXED && (same || k == y.kind(i))) {
                if (k == Shapes.KIND_INT ? x.getLong(i) != y.getLong(i)
                        : k == Shapes.KIND_FLOAT ? !(x.getDouble(i) == y.getDouble(i))
                        : x.getChar(i) != y.getChar(i)) {
                    return false;
                }
            } else {
                Object p = x.get(i);
                Object q = y.get(i);
                int r = nested(p, q, w == null ? own : w, d);
                if (r == 0) {
                    return false;
                }
                if (r < 0) {
                    if (w != null) {
                        w.push(p, q);
                    } else {
                        if (own == null) {
                            own = new Work();
                        }
                        own.push(p, q);
                    }
                }
            }
        }
        return own == null || drain(own);
    }

    /**
     * Two lists: the spines are walked here, in step (a long list never fills the work list with tails);
     * heads by kind as in {@link #customs} ({@code headKind}); a shared tail ends the walk; then the two
     * ends (Empty against a cell is unequal).
     */
    private static boolean lists(Cons x, Cons y, Work w, int d) {
        Work own = null;
        Object p = x;
        Object q = y;
        while (p instanceof Cons pc && q instanceof Cons qc) {
            if (pc == qc) {
                q = p; // shared tail
                break;
            }
            if (pc.chunk() != null || qc.chunk() != null) {
                return listRuns(p, q, w, d, own);
            }
            int k = pc.headKind();
            if (k != Shapes.KIND_BOXED && (pc.getClass() == qc.getClass() || k == qc.headKind())) {
                if (k == Shapes.KIND_INT ? pc.headLong() != qc.headLong()
                        : k == Shapes.KIND_FLOAT ? !(pc.headDouble() == qc.headDouble())
                        : pc.headChar() != qc.headChar()) {
                    return false;
                }
            } else {
                Object h = pc.head();
                Object g = qc.head();
                int r = nested(h, g, w == null ? own : w, d);
                if (r == 0) {
                    return false;
                }
                if (r < 0) {
                    if (w != null) {
                        w.push(h, g);
                    } else {
                        if (own == null) {
                            own = new Work();
                        }
                        own.push(h, g);
                    }
                }
            }
            p = pc.tail();
            q = qc.tail();
        }
        if (p != q && !notSame(p, q, w == null ? own : w, d)) {
            return false;
        }
        return own == null || drain(own);
    }

    /**
     * {@link #lists} from the first position where either list is in a chunk run (JVM phase 6 K7,
     * {@link ListChunk}): the same element-by-element walk on two {@link ListCursor}s, so runs are compared
     * against runs or cells by index, with no view per element; chunk boundaries are not identity.
     * {@code own} is {@link #lists}'s own work list so far.
     */
    private static boolean listRuns(Object p0, Object q0, Work w, int d, Work own) {
        ListCursor a = new ListCursor(p0);
        ListCursor b = new ListCursor(q0);
        boolean shared = false;
        while (a.more() && b.more()) {
            if (a.sameAs(b)) {
                shared = true; // shared tail
                break;
            }
            int k = a.headKind();
            if (k != Shapes.KIND_BOXED && k == b.headKind()) {
                if (k == Shapes.KIND_INT ? a.headLong() != b.headLong()
                        : k == Shapes.KIND_FLOAT ? !(a.headDouble() == b.headDouble())
                        : a.headChar() != b.headChar()) {
                    return false;
                }
            } else {
                Object h = a.head();
                Object g = b.head();
                int r = nested(h, g, w == null ? own : w, d);
                if (r == 0) {
                    return false;
                }
                if (r < 0) {
                    if (w != null) {
                        w.push(h, g);
                    } else {
                        if (own == null) {
                            own = new Work();
                        }
                        own.push(h, g);
                    }
                }
            }
            a.advance();
            b.advance();
        }
        if (!shared) {
            Object p = a.rest();
            Object q = b.rest();
            if (p != q && !notSame(p, q, w == null ? own : w, d)) {
                return false;
            }
        }
        return own == null || drain(own);
    }

    /**
     * Customs of which at least one tag is {@link #specialTagMin} or above: a Dict node on either side
     * compares as a Dict; two tags in one registered range by that equality; otherwise as ordinary
     * Customs.
     */
    private static boolean customSpecial(Custom x, Custom y, Work w, int d) {
        int t = x.tag();
        int u = y.tag();
        if (t == CTOR_DICT_RBNODE || u == CTOR_DICT_RBNODE) {
            return dictPairs(x, y, w, d);
        }
        for (CustomEquality c : customEqualities) {
            if (t >= c.min && t <= c.max && u >= c.min && u <= c.max) {
                return c.eq.test(x, y);
            }
        }
        return t == u && customs(x, y, w, d);
    }

    /**
     * {@code dictEq} (Utils.cpp:865-913): walks both trees in order, in step, and compares their key and
     * value pairs; colours and shape are ignored. A node that is not a Dict node ends that tree's walk.
     */
    private static boolean dictPairs(Custom a, Custom b, Work w, int d) {
        Work own = null;
        Work as = new Work();
        Work bs = new Work();
        pushLeftSpine(as, a);
        pushLeftSpine(bs, b);
        while (as.n > 0 && bs.n > 0) {
            Custom an = (Custom) as.pop();
            Custom bn = (Custom) bs.pop();
            for (int i = 1; i <= 2; i++) {
                int r = dictSlot(an, bn, i, w == null ? own : w, d);
                if (r == 0) {
                    return false;
                }
                if (r < 0) {
                    if (w != null) {
                        w.push(an.get(i), bn.get(i));
                    } else {
                        if (own == null) {
                            own = new Work();
                        }
                        own.push(an.get(i), bn.get(i));
                    }
                }
            }
            pushLeftSpine(as, an.get(4));
            pushLeftSpine(bs, bn.get(4));
        }
        if (as.n != 0 || bs.n != 0) {
            return false;
        }
        return own == null || drain(own);
    }

    /** Slot {@code i} (key 1, value 2) of two Dict nodes, as {@link #nested} answers (-1: push the boxed pair). */
    private static int dictSlot(Custom an, Custom bn, int i, Work w, int d) {
        int k = an.kind(i);
        if (k != Shapes.KIND_BOXED && k == bn.kind(i)) {
            return (k == Shapes.KIND_INT ? an.getLong(i) == bn.getLong(i)
                    : k == Shapes.KIND_FLOAT ? an.getDouble(i) == bn.getDouble(i)
                    : an.getChar(i) == bn.getChar(i)) ? 1 : 0;
        }
        return nested(an.get(i), bn.get(i), w, d);
    }

    private static void pushLeftSpine(Work stack, Object v) {
        while (v instanceof Custom node && node.tag() == CTOR_DICT_RBNODE && node.arity() == 5) {
            stack.push(node);
            v = node.get(3);
        }
    }

    /**
     * Two JsArrays (JsArrays): equal lengths (any two zero-length arrays are the empty array, whatever their
     * class), then element by element: raw for two primitive arrays of one kind, else as nested pairs
     * (boxed elements, or a boxed view where the classes differ, which no well-typed program compares).
     */
    private static boolean arrays(Object x, Object y, Work w, int d) {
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
        boolean boxed = kx == Shapes.KIND_BOXED && ky == Shapes.KIND_BOXED;
        Object[] ax = boxed ? JsArrays.objects(x) : null;
        Object[] ay = boxed ? JsArrays.objects(y) : null;
        Work own = null;
        for (int i = 0; i < n; i++) {
            Object p = boxed ? ax[i] : JsArrays.get(x, i);
            Object q = boxed ? ay[i] : JsArrays.get(y, i);
            int r = nested(p, q, w == null ? own : w, d);
            if (r == 0) {
                return false;
            }
            if (r < 0) {
                if (w != null) {
                    w.push(p, q);
                } else {
                    if (own == null) {
                        own = new Work();
                    }
                    own.push(p, q);
                }
            }
        }
        return own == null || drain(own);
    }

    /**
     * Compares the pairs on {@code w} (and the pairs they push) until it is empty or one is unequal. The
     * loop is iterative: the family methods it calls only push.
     */
    private static boolean drain(Work w) {
        while (w.n > 0) {
            Object y = w.pop();
            Object x = w.pop();
            int r = leaf(x, y);
            if (r == 0 || (r < 0 && !notSame(x, y, w, MAX_DEPTH))) {
                return false;
            }
        }
        return true;
    }

    /** The explicit work list: a growable stack of references (pairs are pushed as two entries). */
    private static final class Work {
        Object[] a = new Object[16];
        int n;

        void push(Object v) {
            if (n == a.length) {
                a = java.util.Arrays.copyOf(a, n * 2);
            }
            a[n++] = v;
        }

        void push(Object x, Object y) {
            if (n + 2 > a.length) {
                a = java.util.Arrays.copyOf(a, a.length * 2);
            }
            a[n] = x;
            a[n + 1] = y;
            n += 2;
        }

        Object pop() {
            Object v = a[--n];
            a[n] = null;
            return v;
        }
    }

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
     * Records and other values Elm cannot order compare equal. Recursion follows the nesting of the
     * comparable type (tuples and lists), never the length of a list.
     */
    public static int cmp(Object a, Object b) {
        if (a instanceof Long la && b instanceof Long lb) {
            return Long.compare(la.longValue(), lb.longValue());
        }
        if (isStr(a) && isStr(b)) {
            return strCmp(a, b);
        }
        return cmpGeneral(a, b);
    }

    /** {@link #cmp} past the Int and String fast paths. */
    private static int cmpGeneral(Object a, Object b) {
        boolean ac = a == null || Printer.isConstant(a);
        boolean bc = b == null || Printer.isConstant(b);
        if (ac || bc) {
            if (ac && bc) {
                return 0;
            }
            if (isStr(a) || isStr(b)) {
                return strCmp(a, b);
            }
            return ac ? -1 : 1;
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
                return cmpTuple2(x, (Tuple2) b);
            }
            case Tuple3 x -> {
                return cmpTuple3(x, (Tuple3) b);
            }
            case Cons x -> {
                return cmpLists(x, (Cons) b);
            }
            default -> {
                return 0;
            }
        }
    }

    /** Two 2-tuples left to right; a pair of typed slots of one kind is ordered raw ({@code compareUnboxableSlot}). */
    private static int cmpTuple2(Tuple2 x, Tuple2 y) {
        boolean same = x.getClass() == y.getClass();
        for (int i = 0; i < 2; i++) {
            int k = x.kind(i);
            int o;
            if (k == Shapes.KIND_BOXED || !(same || k == y.kind(i))) {
                Object p = x.get(i);
                Object q = y.get(i);
                o = p == q ? 0 : cmp(p, q);
            } else {
                o = k == Shapes.KIND_INT ? Long.compare(x.getLong(i), y.getLong(i))
                        : k == Shapes.KIND_FLOAT ? compareFloat(x.getDouble(i), y.getDouble(i))
                        : Integer.compareUnsigned(x.getChar(i), y.getChar(i));
            }
            if (o != 0) {
                return o;
            }
        }
        return 0;
    }

    /** {@link #cmpTuple2} for 3-tuples. */
    private static int cmpTuple3(Tuple3 x, Tuple3 y) {
        boolean same = x.getClass() == y.getClass();
        for (int i = 0; i < 3; i++) {
            int k = x.kind(i);
            int o;
            if (k == Shapes.KIND_BOXED || !(same || k == y.kind(i))) {
                Object p = x.get(i);
                Object q = y.get(i);
                o = p == q ? 0 : cmp(p, q);
            } else {
                o = k == Shapes.KIND_INT ? Long.compare(x.getLong(i), y.getLong(i))
                        : k == Shapes.KIND_FLOAT ? compareFloat(x.getDouble(i), y.getDouble(i))
                        : Integer.compareUnsigned(x.getChar(i), y.getChar(i));
            }
            if (o != 0) {
                return o;
            }
        }
        return 0;
    }

    /** Two lists element by element (heads by {@code headKind}); a proper prefix is below. */
    private static int cmpLists(Cons x, Cons y) {
        Object p = x;
        Object q = y;
        while (p instanceof Cons pc && q instanceof Cons qc) {
            if (pc.chunk() != null || qc.chunk() != null) {
                return cmpRuns(p, q);
            }
            int k = pc.headKind();
            int o;
            if (k == Shapes.KIND_BOXED || !(pc.getClass() == qc.getClass() || k == qc.headKind())) {
                Object h = pc.head();
                Object g = qc.head();
                o = h == g ? 0 : cmp(h, g);
            } else {
                o = k == Shapes.KIND_INT ? Long.compare(pc.headLong(), qc.headLong())
                        : k == Shapes.KIND_FLOAT ? compareFloat(pc.headDouble(), qc.headDouble())
                        : Integer.compareUnsigned(pc.headChar(), qc.headChar());
            }
            if (o != 0) {
                return o;
            }
            p = pc.tail();
            q = qc.tail();
        }
        if (p instanceof Cons) {
            return 1;
        }
        if (q instanceof Cons) {
            return -1;
        }
        return 0;
    }
    /**
     * {@link #cmpLists} from the first position where either list is in a chunk run: the same
     * element-by-element comparison on two {@link ListCursor}s (no view per element).
     */
    private static int cmpRuns(Object p, Object q) {
        ListCursor a = new ListCursor(p);
        ListCursor b = new ListCursor(q);
        for (; a.more() && b.more(); a.advance(), b.advance()) {
            int k = a.headKind();
            int o;
            if (k == Shapes.KIND_BOXED || k != b.headKind()) {
                Object h = a.head();
                Object g = b.head();
                o = h == g ? 0 : cmp(h, g);
            } else {
                o = k == Shapes.KIND_INT ? Long.compare(a.headLong(), b.headLong())
                        : k == Shapes.KIND_FLOAT ? compareFloat(a.headDouble(), b.headDouble())
                        : Integer.compareUnsigned(a.headChar(), b.headChar());
            }
            if (o != 0) {
                return o;
            }
        }
        if (a.more()) {
            return 1;
        }
        if (b.more()) {
            return -1;
        }
        return 0;
    }
}
