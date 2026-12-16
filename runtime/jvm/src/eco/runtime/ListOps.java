package eco.runtime;

import java.util.ArrayList;

/**
 * The {@code eco.list.*} template ops (runtime/src/codegen/dialect/EcoListOps.td) over plain {@link Cons} /
 * {@link Empty} lists. The JVM profile turns {@code list.chunks} on so that the compiler emits these
 * templates (design_docs/jvm-backend/README.md §2): List.map then calls its callback first element first,
 * as eco does natively (SPAN_014/SPAN_015). Every method reproduces the callback order, short-circuiting
 * and sharing of the native expansion
 * (runtime/src/codegen/Passes/EcoSpanTemplate.cpp), which is what Debug.log and {@code eco.value.eq}'s
 * identity fast path can observe.
 *
 * <p>The callback is applied through its typed entries with the kinds in hand (a typed cell's head raw,
 * an accumulator in its kind, a result in the kind the first call showed: see "Callbacks" below;
 * {@link Closure#apply} for three or more lists; closures-and-calls.md). When the op names a {@code callee}, that
 * is the function the closure calls with its captures, so applying the closure is the same call.
 *
 * <p>Chunk views (JVM phase 6 K7, plans/jvm-phase6-04-chunked-lists.md S2; {@link ListChunk}): every walker
 * here has a chunk arm. A cell is handled as before; a node whose run continues ({@link Cons#chunk()}) is
 * walked as a counted loop over its run, reading elements by index ({@link ListChunk#longAt} etc.), and
 * the walk continues at {@link ListChunk#next()}, so no view is made per element. Copies of chunk
 * elements in the map family are cells ({@link ListChunk#cellAt}): the map family returns cells
 * (JVM_LIST_003). The bulk producers (take, takeCopy, reverse, concat, concatCopy, sortWith and
 * {@link Rt#listAppend} through {@link #copyOnto}) make chunk views from {@link ChunkBuilder#MIN} elements
 * (plan 04 S4, {@link ChunkBuilder}), copying the elements; they share exactly what they shared before (the
 * right list of an append, the last list of a concat, the list itself from a take that reaches its end).
 */
public final class ListOps {
    private ListOps() {}

    private static final Object NIL = Empty.INSTANCE;

    private static Object fromList(ArrayList<Object> xs, Object tail) {
        Object l = tail;
        for (int i = xs.size() - 1; i >= 0; i--) {
            l = Shapes.cons(xs.get(i), l);
        }
        return l;
    }

    // --- Callbacks through typed entries (phase 4 G8, sub-plan 04) -----------------------------------
    //
    // A typed list cell (ConsJ/ConsD/ConsC) hands its head to the callback raw, through the typed entry
    // of the head's kind; a result whose kind is not known in advance is taken boxed from the first call
    // and, when it is an Int, Float or Char, the following calls ask for that kind raw (every result of
    // one callback has one type, and a Long is only ever an Int, D4). Any entry is correct on any
    // closure (closures-and-calls.md §4); the choice only decides where a box is made, if at all.

    /** {@code f} on the head of {@code c}, the result boxed. */
    public static Object applyO(Closure f, Cons c) {
        return switch (c.headKind()) {
            case Shapes.KIND_INT -> f.call_J_O(c.headLong());
            case Shapes.KIND_FLOAT -> f.call_D_O(c.headDouble());
            case Shapes.KIND_CHAR -> f.call_C_O(c.headChar());
            default -> f.call1(c.head());
        };
    }

    /** {@code f} on the head of {@code c}, an Int result. */
    public static long applyJ(Closure f, Cons c) {
        return switch (c.headKind()) {
            case Shapes.KIND_INT -> f.call_J_J(c.headLong());
            case Shapes.KIND_FLOAT -> f.call_D_J(c.headDouble());
            case Shapes.KIND_CHAR -> f.call_C_J(c.headChar());
            default -> f.call_O_J(c.head());
        };
    }

    /** {@code f} on the head of {@code c}, a Float result. */
    public static double applyD(Closure f, Cons c) {
        return switch (c.headKind()) {
            case Shapes.KIND_INT -> f.call_J_D(c.headLong());
            case Shapes.KIND_FLOAT -> f.call_D_D(c.headDouble());
            case Shapes.KIND_CHAR -> f.call_C_D(c.headChar());
            default -> f.call_O_D(c.head());
        };
    }

    /** {@code f} on the head of {@code c}, a Char result (a code point). */
    public static int applyC(Closure f, Cons c) {
        return switch (c.headKind()) {
            case Shapes.KIND_INT -> f.call_J_C(c.headLong());
            case Shapes.KIND_FLOAT -> f.call_D_C(c.headDouble());
            case Shapes.KIND_CHAR -> f.call_C_C(c.headChar());
            default -> f.call_O_C(c.head());
        };
    }

    /** {@code f i x} with {@code x} the head of {@code c}, the result boxed. */
    private static Object applyIndexedO(Closure f, long i, Cons c) {
        return switch (c.headKind()) {
            case Shapes.KIND_INT -> f.call_JJ_O(i, c.headLong());
            case Shapes.KIND_FLOAT -> f.call_JD_O(i, c.headDouble());
            case Shapes.KIND_CHAR -> f.call_JC_O(i, c.headChar());
            default -> f.call_JO_O(i, c.head());
        };
    }

    /** {@code f i x}, an Int result. */
    private static long applyIndexedJ(Closure f, long i, Cons c) {
        return switch (c.headKind()) {
            case Shapes.KIND_INT -> f.call_JJ_J(i, c.headLong());
            case Shapes.KIND_FLOAT -> f.call_JD_J(i, c.headDouble());
            case Shapes.KIND_CHAR -> f.call_JC_J(i, c.headChar());
            default -> f.call_JO_J(i, c.head());
        };
    }

    /** {@code f i x}, a Float result. */
    private static double applyIndexedD(Closure f, long i, Cons c) {
        return switch (c.headKind()) {
            case Shapes.KIND_INT -> f.call_JJ_D(i, c.headLong());
            case Shapes.KIND_FLOAT -> f.call_JD_D(i, c.headDouble());
            case Shapes.KIND_CHAR -> f.call_JC_D(i, c.headChar());
            default -> f.call_JO_D(i, c.head());
        };
    }

    /** {@code f i x}, a Char result. */
    private static int applyIndexedC(Closure f, long i, Cons c) {
        return switch (c.headKind()) {
            case Shapes.KIND_INT -> f.call_JJ_C(i, c.headLong());
            case Shapes.KIND_FLOAT -> f.call_JD_C(i, c.headDouble());
            case Shapes.KIND_CHAR -> f.call_JC_C(i, c.headChar());
            default -> f.call_JO_C(i, c.head());
        };
    }

    /** {@code f x acc} with {@code x} the head of {@code c} and a boxed accumulator. */
    private static Object stepO(Closure f, Cons c, Object acc) {
        return switch (c.headKind()) {
            case Shapes.KIND_INT -> f.call_JO_O(c.headLong(), acc);
            case Shapes.KIND_FLOAT -> f.call_DO_O(c.headDouble(), acc);
            case Shapes.KIND_CHAR -> f.call_CO_O(c.headChar(), acc);
            default -> f.call2(c.head(), acc);
        };
    }

    /** {@code f x acc} with an Int accumulator. */
    private static long stepJ(Closure f, Cons c, long acc) {
        return switch (c.headKind()) {
            case Shapes.KIND_INT -> f.call_JJ_J(c.headLong(), acc);
            case Shapes.KIND_FLOAT -> f.call_DJ_J(c.headDouble(), acc);
            case Shapes.KIND_CHAR -> f.call_CJ_J(c.headChar(), acc);
            default -> f.call_OJ_J(c.head(), acc);
        };
    }

    /** {@code f x acc} with a Float accumulator. */
    private static double stepD(Closure f, Cons c, double acc) {
        return switch (c.headKind()) {
            case Shapes.KIND_INT -> f.call_JD_D(c.headLong(), acc);
            case Shapes.KIND_FLOAT -> f.call_DD_D(c.headDouble(), acc);
            case Shapes.KIND_CHAR -> f.call_CD_D(c.headChar(), acc);
            default -> f.call_OD_D(c.head(), acc);
        };
    }

    /** {@code f x acc} with a Char accumulator. */
    private static int stepC(Closure f, Cons c, int acc) {
        return switch (c.headKind()) {
            case Shapes.KIND_INT -> f.call_JC_C(c.headLong(), acc);
            case Shapes.KIND_FLOAT -> f.call_DC_C(c.headDouble(), acc);
            case Shapes.KIND_CHAR -> f.call_CC_C(c.headChar(), acc);
            default -> f.call_OC_C(c.head(), acc);
        };
    }

    // --- The same callbacks on element k of a chunk run (S2 chunk arms) --------------------------------

    /** {@code f} on element {@code k} of the run of {@code ch}, the result boxed. */
    private static Object applyO(Closure f, ListChunk ch, int k) {
        return switch (ch.headKind()) {
            case Shapes.KIND_INT -> f.call_J_O(ch.longAt(k));
            case Shapes.KIND_FLOAT -> f.call_D_O(ch.doubleAt(k));
            case Shapes.KIND_CHAR -> f.call_C_O(ch.charAt(k));
            default -> f.call1(ch.headAt(k));
        };
    }

    /** {@code f} on element {@code k} of the run of {@code ch}, an Int result. */
    private static long applyJ(Closure f, ListChunk ch, int k) {
        return switch (ch.headKind()) {
            case Shapes.KIND_INT -> f.call_J_J(ch.longAt(k));
            case Shapes.KIND_FLOAT -> f.call_D_J(ch.doubleAt(k));
            case Shapes.KIND_CHAR -> f.call_C_J(ch.charAt(k));
            default -> f.call_O_J(ch.headAt(k));
        };
    }

    /** {@code f} on element {@code k} of the run of {@code ch}, a Float result. */
    private static double applyD(Closure f, ListChunk ch, int k) {
        return switch (ch.headKind()) {
            case Shapes.KIND_INT -> f.call_J_D(ch.longAt(k));
            case Shapes.KIND_FLOAT -> f.call_D_D(ch.doubleAt(k));
            case Shapes.KIND_CHAR -> f.call_C_D(ch.charAt(k));
            default -> f.call_O_D(ch.headAt(k));
        };
    }

    /** {@code f} on element {@code k} of the run of {@code ch}, a Char result. */
    private static int applyC(Closure f, ListChunk ch, int k) {
        return switch (ch.headKind()) {
            case Shapes.KIND_INT -> f.call_J_C(ch.longAt(k));
            case Shapes.KIND_FLOAT -> f.call_D_C(ch.doubleAt(k));
            case Shapes.KIND_CHAR -> f.call_C_C(ch.charAt(k));
            default -> f.call_O_C(ch.headAt(k));
        };
    }

    /** {@code f i x} with {@code x} element {@code k} of the run of {@code ch}, the result boxed. */
    private static Object applyIndexedO(Closure f, long i, ListChunk ch, int k) {
        return switch (ch.headKind()) {
            case Shapes.KIND_INT -> f.call_JJ_O(i, ch.longAt(k));
            case Shapes.KIND_FLOAT -> f.call_JD_O(i, ch.doubleAt(k));
            case Shapes.KIND_CHAR -> f.call_JC_O(i, ch.charAt(k));
            default -> f.call_JO_O(i, ch.headAt(k));
        };
    }

    /** {@code f i x} on a chunk element, an Int result. */
    private static long applyIndexedJ(Closure f, long i, ListChunk ch, int k) {
        return switch (ch.headKind()) {
            case Shapes.KIND_INT -> f.call_JJ_J(i, ch.longAt(k));
            case Shapes.KIND_FLOAT -> f.call_JD_J(i, ch.doubleAt(k));
            case Shapes.KIND_CHAR -> f.call_JC_J(i, ch.charAt(k));
            default -> f.call_JO_J(i, ch.headAt(k));
        };
    }

    /** {@code f i x} on a chunk element, a Float result. */
    private static double applyIndexedD(Closure f, long i, ListChunk ch, int k) {
        return switch (ch.headKind()) {
            case Shapes.KIND_INT -> f.call_JJ_D(i, ch.longAt(k));
            case Shapes.KIND_FLOAT -> f.call_JD_D(i, ch.doubleAt(k));
            case Shapes.KIND_CHAR -> f.call_JC_D(i, ch.charAt(k));
            default -> f.call_JO_D(i, ch.headAt(k));
        };
    }

    /** {@code f i x} on a chunk element, a Char result. */
    private static int applyIndexedC(Closure f, long i, ListChunk ch, int k) {
        return switch (ch.headKind()) {
            case Shapes.KIND_INT -> f.call_JJ_C(i, ch.longAt(k));
            case Shapes.KIND_FLOAT -> f.call_JD_C(i, ch.doubleAt(k));
            case Shapes.KIND_CHAR -> f.call_JC_C(i, ch.charAt(k));
            default -> f.call_JO_C(i, ch.headAt(k));
        };
    }

    /** {@code f x acc} with {@code x} element {@code k} of the run of {@code ch} and a boxed accumulator. */
    private static Object stepO(Closure f, ListChunk ch, int k, Object acc) {
        return switch (ch.headKind()) {
            case Shapes.KIND_INT -> f.call_JO_O(ch.longAt(k), acc);
            case Shapes.KIND_FLOAT -> f.call_DO_O(ch.doubleAt(k), acc);
            case Shapes.KIND_CHAR -> f.call_CO_O(ch.charAt(k), acc);
            default -> f.call2(ch.headAt(k), acc);
        };
    }

    /** {@code f x acc} on a chunk element with an Int accumulator. */
    private static long stepJ(Closure f, ListChunk ch, int k, long acc) {
        return switch (ch.headKind()) {
            case Shapes.KIND_INT -> f.call_JJ_J(ch.longAt(k), acc);
            case Shapes.KIND_FLOAT -> f.call_DJ_J(ch.doubleAt(k), acc);
            case Shapes.KIND_CHAR -> f.call_CJ_J(ch.charAt(k), acc);
            default -> f.call_OJ_J(ch.headAt(k), acc);
        };
    }

    /** {@code f x acc} on a chunk element with a Float accumulator. */
    private static double stepD(Closure f, ListChunk ch, int k, double acc) {
        return switch (ch.headKind()) {
            case Shapes.KIND_INT -> f.call_JD_D(ch.longAt(k), acc);
            case Shapes.KIND_FLOAT -> f.call_DD_D(ch.doubleAt(k), acc);
            case Shapes.KIND_CHAR -> f.call_CD_D(ch.charAt(k), acc);
            default -> f.call_OD_D(ch.headAt(k), acc);
        };
    }

    /** {@code f x acc} on a chunk element with a Char accumulator. */
    private static int stepC(Closure f, ListChunk ch, int k, int acc) {
        return switch (ch.headKind()) {
            case Shapes.KIND_INT -> f.call_JC_C(ch.longAt(k), acc);
            case Shapes.KIND_FLOAT -> f.call_DC_C(ch.doubleAt(k), acc);
            case Shapes.KIND_CHAR -> f.call_CC_C(ch.charAt(k), acc);
            default -> f.call_OC_C(ch.headAt(k), acc);
        };
    }

    /** {@code eco.list.map}: {@code f} over the elements first to last (SPAN_014). */
    public static Object map(Object f, Object list) {
        if (!(list instanceof Cons first)) {
            return NIL;
        }
        Closure fc = (Closure) f;
        ListBuilder out = new ListBuilder();
        // The closure states its result kind (Closure.resultKind): every element through the typed entry.
        switch (fc.arity == 1 ? fc.resultKind : Closure.KIND_BOXED) {
            case Closure.KIND_INT -> {
                for (Object q = list; q instanceof Cons c; ) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        out.addJ(applyJ(fc, c));
                        q = c.tail();
                    } else {
                        for (int k = 0, n = ch.run(); k < n; k++) {
                            out.addJ(applyJ(fc, ch, k));
                        }
                        q = ch.next();
                    }
                }
                return out.buildJ();
            }
            case Closure.KIND_FLOAT -> {
                for (Object q = list; q instanceof Cons c; ) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        out.addD(applyD(fc, c));
                        q = c.tail();
                    } else {
                        for (int k = 0, n = ch.run(); k < n; k++) {
                            out.addD(applyD(fc, ch, k));
                        }
                        q = ch.next();
                    }
                }
                return out.buildD();
            }
            case Closure.KIND_CHAR -> {
                for (Object q = list; q instanceof Cons c; ) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        out.addC(applyC(fc, c));
                        q = c.tail();
                    } else {
                        for (int k = 0, n = ch.run(); k < n; k++) {
                            out.addC(applyC(fc, ch, k));
                        }
                        q = ch.next();
                    }
                }
                return out.buildC();
            }
            default -> {
                // A closure that does not say: the first result's class decides.
            }
        }
        Object r0 = applyO(fc, first);
        Object p = first.tail();
        switch (Shapes.kindOf(r0)) {
            case Shapes.KIND_INT -> {
                out.addJ(((Long) r0).longValue());
                while (p instanceof Cons c) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        out.addJ(applyJ(fc, c));
                        p = c.tail();
                    } else {
                        for (int k = 0, n = ch.run(); k < n; k++) {
                            out.addJ(applyJ(fc, ch, k));
                        }
                        p = ch.next();
                    }
                }
                return out.buildJ();
            }
            case Shapes.KIND_FLOAT -> {
                out.addD(((Double) r0).doubleValue());
                while (p instanceof Cons c) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        out.addD(applyD(fc, c));
                        p = c.tail();
                    } else {
                        for (int k = 0, n = ch.run(); k < n; k++) {
                            out.addD(applyD(fc, ch, k));
                        }
                        p = ch.next();
                    }
                }
                return out.buildD();
            }
            case Shapes.KIND_CHAR -> {
                out.addC(((ElmChar) r0).code);
                while (p instanceof Cons c) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        out.addC(applyC(fc, c));
                        p = c.tail();
                    } else {
                        for (int k = 0, n = ch.run(); k < n; k++) {
                            out.addC(applyC(fc, ch, k));
                        }
                        p = ch.next();
                    }
                }
                return out.buildC();
            }
            default -> {
                out.addO(r0);
                while (p instanceof Cons c) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        out.addO(applyO(fc, c));
                        p = c.tail();
                    } else {
                        for (int k = 0, n = ch.run(); k < n; k++) {
                            out.addO(applyO(fc, ch, k));
                        }
                        p = ch.next();
                    }
                }
                return out.buildO();
            }
        }
    }

    /** {@code eco.list.indexed_map}: {@code f i x} with {@code i} (an Int) from 0, first to last. */
    public static Object indexedMap(Object f, Object list) {
        if (!(list instanceof Cons first)) {
            return NIL;
        }
        Closure fc = (Closure) f;
        ListBuilder out = new ListBuilder();
        // The closure states its result kind (Closure.resultKind): every element through the typed entry.
        switch (fc.arity == 2 ? fc.resultKind : Closure.KIND_BOXED) {
            case Closure.KIND_INT -> {
                long k = 0;
                for (Object q = list; q instanceof Cons c; ) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        out.addJ(applyIndexedJ(fc, k++, c));
                        q = c.tail();
                    } else {
                        for (int e = 0, n = ch.run(); e < n; e++) {
                            out.addJ(applyIndexedJ(fc, k++, ch, e));
                        }
                        q = ch.next();
                    }
                }
                return out.buildJ();
            }
            case Closure.KIND_FLOAT -> {
                long k = 0;
                for (Object q = list; q instanceof Cons c; ) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        out.addD(applyIndexedD(fc, k++, c));
                        q = c.tail();
                    } else {
                        for (int e = 0, n = ch.run(); e < n; e++) {
                            out.addD(applyIndexedD(fc, k++, ch, e));
                        }
                        q = ch.next();
                    }
                }
                return out.buildD();
            }
            case Closure.KIND_CHAR -> {
                long k = 0;
                for (Object q = list; q instanceof Cons c; ) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        out.addC(applyIndexedC(fc, k++, c));
                        q = c.tail();
                    } else {
                        for (int e = 0, n = ch.run(); e < n; e++) {
                            out.addC(applyIndexedC(fc, k++, ch, e));
                        }
                        q = ch.next();
                    }
                }
                return out.buildC();
            }
            default -> {
                // A closure that does not say: the first result's class decides.
            }
        }
        Object r0 = applyIndexedO(fc, 0, first);
        Object p = first.tail();
        long i = 1;
        switch (Shapes.kindOf(r0)) {
            case Shapes.KIND_INT -> {
                out.addJ(((Long) r0).longValue());
                while (p instanceof Cons c) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        out.addJ(applyIndexedJ(fc, i++, c));
                        p = c.tail();
                    } else {
                        for (int e = 0, n = ch.run(); e < n; e++) {
                            out.addJ(applyIndexedJ(fc, i++, ch, e));
                        }
                        p = ch.next();
                    }
                }
                return out.buildJ();
            }
            case Shapes.KIND_FLOAT -> {
                out.addD(((Double) r0).doubleValue());
                while (p instanceof Cons c) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        out.addD(applyIndexedD(fc, i++, c));
                        p = c.tail();
                    } else {
                        for (int e = 0, n = ch.run(); e < n; e++) {
                            out.addD(applyIndexedD(fc, i++, ch, e));
                        }
                        p = ch.next();
                    }
                }
                return out.buildD();
            }
            case Shapes.KIND_CHAR -> {
                out.addC(((ElmChar) r0).code);
                while (p instanceof Cons c) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        out.addC(applyIndexedC(fc, i++, c));
                        p = c.tail();
                    } else {
                        for (int e = 0, n = ch.run(); e < n; e++) {
                            out.addC(applyIndexedC(fc, i++, ch, e));
                        }
                        p = ch.next();
                    }
                }
                return out.buildC();
            }
            default -> {
                out.addO(r0);
                while (p instanceof Cons c) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        out.addO(applyIndexedO(fc, i++, c));
                        p = c.tail();
                    } else {
                        for (int e = 0, n = ch.run(); e < n; e++) {
                            out.addO(applyIndexedO(fc, i++, ch, e));
                        }
                        p = ch.next();
                    }
                }
                return out.buildO();
            }
        }
    }

    /** {@code f x y} with {@code x}, {@code y} the heads of {@code a}, {@code b}, an Int result: the typed entry
     * (R has every two-argument signature). */
    private static long apply2J(Closure f, Cons a, Cons b) {
        int kb = b.headKind();
        return switch (a.headKind()) {
            case Shapes.KIND_INT -> apply2J_J(f, a.headLong(), kb, b);
            case Shapes.KIND_FLOAT -> apply2J_D(f, a.headDouble(), kb, b);
            case Shapes.KIND_CHAR -> apply2J_C(f, a.headChar(), kb, b);
            default -> apply2J_O(f, a.head(), kb, b);
        };
    }

    /** {@link #apply2J} with the first head {@code x} (an Int), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static long apply2J_J(Closure f, long x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_JJ_J(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_JD_J(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_JC_J(x, b.headChar());
            default -> f.call_JO_J(x, b.head());
        };
    }

    /** {@link #apply2J} with the first head {@code x} (a Float), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static long apply2J_D(Closure f, double x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_DJ_J(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_DD_J(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_DC_J(x, b.headChar());
            default -> f.call_DO_J(x, b.head());
        };
    }

    /** {@link #apply2J} with the first head {@code x} (a Char), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static long apply2J_C(Closure f, int x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_CJ_J(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_CD_J(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_CC_J(x, b.headChar());
            default -> f.call_CO_J(x, b.head());
        };
    }

    /** {@link #apply2J} with the first head {@code x} (boxed), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static long apply2J_O(Closure f, Object x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_OJ_J(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_OD_J(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_OC_J(x, b.headChar());
            default -> f.call_OO_J(x, b.head());
        };
    }

    /** {@code f x y} with {@code x}, {@code y} the heads of {@code a}, {@code b}, a Float result: the typed entry
     * (R has every two-argument signature). */
    private static double apply2D(Closure f, Cons a, Cons b) {
        int kb = b.headKind();
        return switch (a.headKind()) {
            case Shapes.KIND_INT -> apply2D_J(f, a.headLong(), kb, b);
            case Shapes.KIND_FLOAT -> apply2D_D(f, a.headDouble(), kb, b);
            case Shapes.KIND_CHAR -> apply2D_C(f, a.headChar(), kb, b);
            default -> apply2D_O(f, a.head(), kb, b);
        };
    }

    /** {@link #apply2D} with the first head {@code x} (an Int), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static double apply2D_J(Closure f, long x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_JJ_D(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_JD_D(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_JC_D(x, b.headChar());
            default -> f.call_JO_D(x, b.head());
        };
    }

    /** {@link #apply2D} with the first head {@code x} (a Float), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static double apply2D_D(Closure f, double x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_DJ_D(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_DD_D(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_DC_D(x, b.headChar());
            default -> f.call_DO_D(x, b.head());
        };
    }

    /** {@link #apply2D} with the first head {@code x} (a Char), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static double apply2D_C(Closure f, int x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_CJ_D(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_CD_D(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_CC_D(x, b.headChar());
            default -> f.call_CO_D(x, b.head());
        };
    }

    /** {@link #apply2D} with the first head {@code x} (boxed), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static double apply2D_O(Closure f, Object x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_OJ_D(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_OD_D(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_OC_D(x, b.headChar());
            default -> f.call_OO_D(x, b.head());
        };
    }

    /** {@code f x y} with {@code x}, {@code y} the heads of {@code a}, {@code b}, a Char result: the typed entry
     * (R has every two-argument signature). */
    private static int apply2C(Closure f, Cons a, Cons b) {
        int kb = b.headKind();
        return switch (a.headKind()) {
            case Shapes.KIND_INT -> apply2C_J(f, a.headLong(), kb, b);
            case Shapes.KIND_FLOAT -> apply2C_D(f, a.headDouble(), kb, b);
            case Shapes.KIND_CHAR -> apply2C_C(f, a.headChar(), kb, b);
            default -> apply2C_O(f, a.head(), kb, b);
        };
    }

    /** {@link #apply2C} with the first head {@code x} (an Int), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static int apply2C_J(Closure f, long x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_JJ_C(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_JD_C(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_JC_C(x, b.headChar());
            default -> f.call_JO_C(x, b.head());
        };
    }

    /** {@link #apply2C} with the first head {@code x} (a Float), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static int apply2C_D(Closure f, double x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_DJ_C(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_DD_C(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_DC_C(x, b.headChar());
            default -> f.call_DO_C(x, b.head());
        };
    }

    /** {@link #apply2C} with the first head {@code x} (a Char), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static int apply2C_C(Closure f, int x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_CJ_C(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_CD_C(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_CC_C(x, b.headChar());
            default -> f.call_CO_C(x, b.head());
        };
    }

    /** {@link #apply2C} with the first head {@code x} (boxed), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static int apply2C_O(Closure f, Object x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_OJ_C(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_OD_C(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_OC_C(x, b.headChar());
            default -> f.call_OO_C(x, b.head());
        };
    }

    /**
     * {@code eco.list.map2} .. {@code map5}: {@code f} over the elements first to last, to the shortest
     * list. Two lists go through the typed two-argument entries for their head kinds (R has them all): when
     * the closure states a primitive result kind ({@link Closure#resultKind}), the entry returning it raw
     * and a typed list ({@code apply2J/D/C}); otherwise the {@code xy_O} entry ({@link #apply2O}). Three to five lists box the heads for {@link Closure#apply} (the array convention).
     */
    public static Object mapN(Object f, Object[] lists) {
        if (lists.length == 2 && ((Closure) f).arity == 2) {
            Closure fc = (Closure) f;
            Object p = lists[0];
            Object q = lists[1];
            // The closure states its result kind (Closure.resultKind): each result raw into a typed list.
            if (fc.arity == 2 && fc.resultKind != Closure.KIND_BOXED) {
                ListBuilder tb = new ListBuilder();
                int rk = fc.resultKind;
                while (p instanceof Cons a && q instanceof Cons b) {
                    if (a.chunk() != null || b.chunk() != null) {
                        return map2Rest(fc, rk, p, q, tb);
                    }
                    switch (rk) {
                        case Closure.KIND_INT -> tb.addJ(apply2J(fc, a, b));
                        case Closure.KIND_FLOAT -> tb.addD(apply2D(fc, a, b));
                        default -> tb.addC(apply2C(fc, a, b));
                    }
                    p = a.tail();
                    q = b.tail();
                }
                return switch (rk) {
                    case Closure.KIND_INT -> tb.buildJ();
                    case Closure.KIND_FLOAT -> tb.buildD();
                    default -> tb.buildC();
                };
            }
            ListBuilder out = new ListBuilder();
            while (p instanceof Cons a && q instanceof Cons b) {
                if (a.chunk() != null || b.chunk() != null) {
                    return map2Rest(fc, Closure.KIND_BOXED, p, q, out);
                }
                out.addO(apply2O(fc, a, b));
                p = a.tail();
                q = b.tail();
            }
            return out.buildO();
        }
        ListCursor[] cur = new ListCursor[lists.length];
        for (int k = 0; k < cur.length; k++) {
            cur[k] = new ListCursor(lists[k]);
        }
        // Three or more lists, or a callback whose stage is not two: the callback's stages one at a time
        // through typed entries where they
        // take one or two arguments (a curried callback: nothing boxed, the result raw by the last
        // stage's resultKind); a stage of three or more takes the rest in one Object[] (census K3).
        Cons[] cells = new Cons[cur.length];
        Raw r = new Raw();
        ListBuilder tb = new ListBuilder();
        int first = -1;
        while (true) {
            for (int k = 0; k < cur.length; k++) {
                ListCursor c = cur[k];
                if (!c.more()) {
                    return first < 0 ? NIL : switch (first) {
                        case Closure.KIND_INT -> tb.buildJ();
                        case Closure.KIND_FLOAT -> tb.buildD();
                        case Closure.KIND_CHAR -> tb.buildC();
                        default -> tb.buildO();
                    };
                }
                cells[k] = c.headCell(); // the cell itself; a new cell for an element of a chunk run
                c.advance();
            }
            applyStaged((Closure) f, cells, r);
            if (first < 0) {
                first = r.kind;
            }
            r.addTo(tb, first);
        }
    }

    /**
     * {@link #mapN}'s two-list loop from the first position where either list is in a chunk run, with
     * cursors (no view per element): results added to {@code out} as kind {@code rk} ({@code KIND_BOXED}
     * for the boxed path), then built.
     */
    private static Object map2Rest(Closure fc, int rk, Object l0, Object l1, ListBuilder out) {
        ListCursor a = new ListCursor(l0);
        ListCursor b = new ListCursor(l1);
        for (; a.more() && b.more(); a.advance(), b.advance()) {
            switch (rk) {
                case Closure.KIND_INT -> out.addJ(apply2J(fc, a, b));
                case Closure.KIND_FLOAT -> out.addD(apply2D(fc, a, b));
                case Closure.KIND_CHAR -> out.addC(apply2C(fc, a, b));
                default -> out.addO(apply2O(fc, a, b));
            }
        }
        return switch (rk) {
            case Closure.KIND_INT -> out.buildJ();
            case Closure.KIND_FLOAT -> out.buildD();
            case Closure.KIND_CHAR -> out.buildC();
            default -> out.buildO();
        };
    }

    /** One result of {@link #applyStaged}: raw in its kind, or boxed ({@code kind} KIND_BOXED). */
    private static final class Raw {
        int kind;
        long j;
        double d;
        int c;
        Object o;

        /** Adds the result to {@code tb} as kind {@code k} (the first result's: one callback, one type). */
        void addTo(ListBuilder tb, int k) {
            switch (k) {
                case Closure.KIND_INT -> tb.addJ(kind == k ? j : Closure.resultJ(o));
                case Closure.KIND_FLOAT -> tb.addD(kind == k ? d : Closure.resultD(o));
                case Closure.KIND_CHAR -> tb.addC(kind == k ? c : Closure.resultC(o));
                default -> tb.addO(kind == Closure.KIND_INT ? Rt.boxInt(j) : kind == Closure.KIND_FLOAT ? Rt.boxFloat(d)
                        : kind == Closure.KIND_CHAR ? Rt.boxChar(c) : o);
            }
        }
    }

    /** {@code f} applied to the heads of {@code cells}, stage by stage (see {@link #mapN}). */
    private static void applyStaged(Closure f, Cons[] cells, Raw out) {
        Closure g = f;
        int i = 0;
        int n = cells.length;
        while (true) {
            int rem = n - i;
            if (g.arity == 1) {
                if (rem == 1) {
                    lastStage1(g, cells[i], out);
                    return;
                }
                g = (Closure) applyO(g, cells[i]);
                i += 1;
                continue;
            }
            if (g.arity == 2 && rem >= 2) {
                if (rem == 2) {
                    lastStage2(g, cells[i], cells[i + 1], out);
                    return;
                }
                g = (Closure) apply2O(g, cells[i], cells[i + 1]);
                i += 2;
                continue;
            }
            // A stage of three or more (or more than the arguments left): one Object[] for that stage.
            int take = Math.min(g.arity, rem);
            Object[] args = new Object[take];
            for (int k = 0; k < take; k++) {
                args[k] = ApplyArgs.head(cells[i + k]);
            }
            Object v = Closure.apply(g, args);
            i += take;
            if (i == n) {
                out.kind = Closure.KIND_BOXED;
                out.o = v;
                return;
            }
            g = (Closure) v;
        }
    }

    /** {@link #applyStaged}'s last stage of one argument, the head of {@code c}: the result raw by the stage's result kind. */
    private static void lastStage1(Closure g, Cons c, Raw out) {
        out.kind = g.resultKind;
        switch (g.resultKind) {
            case Closure.KIND_INT -> out.j = applyJ(g, c);
            case Closure.KIND_FLOAT -> out.d = applyD(g, c);
            case Closure.KIND_CHAR -> out.c = applyC(g, c);
            default -> out.o = applyO(g, c);
        }
    }

    /** {@link #applyStaged}'s last stage of two arguments, the heads of {@code a} and {@code b}: the result raw by the stage's result kind. */
    private static void lastStage2(Closure g, Cons a, Cons b, Raw out) {
        out.kind = g.resultKind;
        switch (g.resultKind) {
            case Closure.KIND_INT -> out.j = apply2J(g, a, b);
            case Closure.KIND_FLOAT -> out.d = apply2D(g, a, b);
            case Closure.KIND_CHAR -> out.c = apply2C(g, a, b);
            default -> out.o = apply2O(g, a, b);
        }
    }

    /** {@code f x y} on the heads of {@code a} and {@code b}, the result boxed: {@code call_<x><y>_O} (R has all 16). */
    public static Object apply2O(Closure f, Cons a, Cons b) {
        int kb = b.headKind();
        return switch (a.headKind()) {
            case Shapes.KIND_INT -> apply2O_J(f, a.headLong(), kb, b);
            case Shapes.KIND_FLOAT -> apply2O_D(f, a.headDouble(), kb, b);
            case Shapes.KIND_CHAR -> apply2O_C(f, a.headChar(), kb, b);
            default -> apply2O_O(f, a.head(), kb, b);
        };
    }

    /** {@link #apply2O} with the first head {@code x} (an Int), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static Object apply2O_J(Closure f, long x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_JJ_O(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_JD_O(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_JC_O(x, b.headChar());
            default -> f.call_JO_O(x, b.head());
        };
    }

    /** {@link #apply2O} with the first head {@code x} (a Float), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static Object apply2O_D(Closure f, double x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_DJ_O(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_DD_O(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_DC_O(x, b.headChar());
            default -> f.call_DO_O(x, b.head());
        };
    }

    /** {@link #apply2O} with the first head {@code x} (a Char), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static Object apply2O_C(Closure f, int x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_CJ_O(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_CD_O(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_CC_O(x, b.headChar());
            default -> f.call_CO_O(x, b.head());
        };
    }

    /** {@link #apply2O} with the first head {@code x} (boxed), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static Object apply2O_O(Closure f, Object x, int kb, Cons b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_OJ_O(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_OD_O(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_OC_O(x, b.headChar());
            default -> f.call2(x, b.head());
        };
    }

    // --- Two-list callbacks on cursor positions (mapN over chunk runs, S2) --------------------------

    /** {@code f x y} with {@code x}, {@code y} the current elements of cursors {@code a}, {@code b}, an Int result: the typed entry
     * (R has every two-argument signature). */
    private static long apply2J(Closure f, ListCursor a, ListCursor b) {
        int kb = b.headKind();
        return switch (a.headKind()) {
            case Shapes.KIND_INT -> apply2J_J(f, a.headLong(), kb, b);
            case Shapes.KIND_FLOAT -> apply2J_D(f, a.headDouble(), kb, b);
            case Shapes.KIND_CHAR -> apply2J_C(f, a.headChar(), kb, b);
            default -> apply2J_O(f, a.head(), kb, b);
        };
    }

    /** {@link #apply2J} with the first head {@code x} (an Int), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static long apply2J_J(Closure f, long x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_JJ_J(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_JD_J(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_JC_J(x, b.headChar());
            default -> f.call_JO_J(x, b.head());
        };
    }

    /** {@link #apply2J} with the first head {@code x} (a Float), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static long apply2J_D(Closure f, double x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_DJ_J(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_DD_J(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_DC_J(x, b.headChar());
            default -> f.call_DO_J(x, b.head());
        };
    }

    /** {@link #apply2J} with the first head {@code x} (a Char), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static long apply2J_C(Closure f, int x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_CJ_J(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_CD_J(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_CC_J(x, b.headChar());
            default -> f.call_CO_J(x, b.head());
        };
    }

    /** {@link #apply2J} with the first head {@code x} (boxed), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static long apply2J_O(Closure f, Object x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_OJ_J(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_OD_J(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_OC_J(x, b.headChar());
            default -> f.call_OO_J(x, b.head());
        };
    }

    /** {@code f x y} with {@code x}, {@code y} the current elements of cursors {@code a}, {@code b}, a Float result: the typed entry
     * (R has every two-argument signature). */
    private static double apply2D(Closure f, ListCursor a, ListCursor b) {
        int kb = b.headKind();
        return switch (a.headKind()) {
            case Shapes.KIND_INT -> apply2D_J(f, a.headLong(), kb, b);
            case Shapes.KIND_FLOAT -> apply2D_D(f, a.headDouble(), kb, b);
            case Shapes.KIND_CHAR -> apply2D_C(f, a.headChar(), kb, b);
            default -> apply2D_O(f, a.head(), kb, b);
        };
    }

    /** {@link #apply2D} with the first head {@code x} (an Int), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static double apply2D_J(Closure f, long x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_JJ_D(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_JD_D(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_JC_D(x, b.headChar());
            default -> f.call_JO_D(x, b.head());
        };
    }

    /** {@link #apply2D} with the first head {@code x} (a Float), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static double apply2D_D(Closure f, double x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_DJ_D(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_DD_D(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_DC_D(x, b.headChar());
            default -> f.call_DO_D(x, b.head());
        };
    }

    /** {@link #apply2D} with the first head {@code x} (a Char), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static double apply2D_C(Closure f, int x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_CJ_D(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_CD_D(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_CC_D(x, b.headChar());
            default -> f.call_CO_D(x, b.head());
        };
    }

    /** {@link #apply2D} with the first head {@code x} (boxed), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static double apply2D_O(Closure f, Object x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_OJ_D(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_OD_D(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_OC_D(x, b.headChar());
            default -> f.call_OO_D(x, b.head());
        };
    }

    /** {@code f x y} with {@code x}, {@code y} the current elements of cursors {@code a}, {@code b}, a Char result: the typed entry
     * (R has every two-argument signature). */
    private static int apply2C(Closure f, ListCursor a, ListCursor b) {
        int kb = b.headKind();
        return switch (a.headKind()) {
            case Shapes.KIND_INT -> apply2C_J(f, a.headLong(), kb, b);
            case Shapes.KIND_FLOAT -> apply2C_D(f, a.headDouble(), kb, b);
            case Shapes.KIND_CHAR -> apply2C_C(f, a.headChar(), kb, b);
            default -> apply2C_O(f, a.head(), kb, b);
        };
    }

    /** {@link #apply2C} with the first head {@code x} (an Int), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static int apply2C_J(Closure f, long x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_JJ_C(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_JD_C(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_JC_C(x, b.headChar());
            default -> f.call_JO_C(x, b.head());
        };
    }

    /** {@link #apply2C} with the first head {@code x} (a Float), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static int apply2C_D(Closure f, double x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_DJ_C(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_DD_C(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_DC_C(x, b.headChar());
            default -> f.call_DO_C(x, b.head());
        };
    }

    /** {@link #apply2C} with the first head {@code x} (a Char), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static int apply2C_C(Closure f, int x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_CJ_C(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_CD_C(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_CC_C(x, b.headChar());
            default -> f.call_CO_C(x, b.head());
        };
    }

    /** {@link #apply2C} with the first head {@code x} (boxed), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static int apply2C_O(Closure f, Object x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_OJ_C(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_OD_C(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_OC_C(x, b.headChar());
            default -> f.call_OO_C(x, b.head());
        };
    }

    /** {@code f x y} on the current elements of cursors {@code a} and {@code b}, the result boxed: {@code call_<x><y>_O} (R has all 16). */
    private static Object apply2O(Closure f, ListCursor a, ListCursor b) {
        int kb = b.headKind();
        return switch (a.headKind()) {
            case Shapes.KIND_INT -> apply2O_J(f, a.headLong(), kb, b);
            case Shapes.KIND_FLOAT -> apply2O_D(f, a.headDouble(), kb, b);
            case Shapes.KIND_CHAR -> apply2O_C(f, a.headChar(), kb, b);
            default -> apply2O_O(f, a.head(), kb, b);
        };
    }

    /** {@link #apply2O} with the first head {@code x} (an Int), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static Object apply2O_J(Closure f, long x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_JJ_O(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_JD_O(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_JC_O(x, b.headChar());
            default -> f.call_JO_O(x, b.head());
        };
    }

    /** {@link #apply2O} with the first head {@code x} (a Float), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static Object apply2O_D(Closure f, double x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_DJ_O(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_DD_O(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_DC_O(x, b.headChar());
            default -> f.call_DO_O(x, b.head());
        };
    }

    /** {@link #apply2O} with the first head {@code x} (a Char), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static Object apply2O_C(Closure f, int x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_CJ_O(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_CD_O(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_CC_O(x, b.headChar());
            default -> f.call_CO_O(x, b.head());
        };
    }

    /** {@link #apply2O} with the first head {@code x} (boxed), by the second head's kind {@code kb}: split out so each method stays under C2's hot-inlining limit (FreqInlineSize, 325 bytes). */
    private static Object apply2O_O(Closure f, Object x, int kb, ListCursor b) {
        return switch (kb) {
            case Shapes.KIND_INT -> f.call_OJ_O(x, b.headLong());
            case Shapes.KIND_FLOAT -> f.call_OD_O(x, b.headDouble());
            case Shapes.KIND_CHAR -> f.call_OC_O(x, b.headChar());
            default -> f.call2(x, b.head());
        };
    }

    /** {@code eco.list.filter}: the elements {@code f} keeps ({@code f} returns a Bool), first to last. */
    public static Object filter(Object f, Object list) {
        Closure fc = (Closure) f;
        Cons head = null;
        Cons last = null;
        for (Object p = list; p instanceof Cons c; ) {
            ListChunk ch = c.chunk();
            if (ch == null) {
                if (applyO(fc, c) == Boolean.TRUE) {
                    Cons cell = c.withTail(NIL);
                    if (last == null) {
                        head = cell;
                    } else {
                        last.linkTail(cell);
                    }
                    last = cell;
                }
                p = c.tail();
                continue;
            }
            for (int k = 0, n = ch.run(); k < n; k++) {
                if (applyO(fc, ch, k) == Boolean.TRUE) {
                    Cons cell = ch.cellAt(k, NIL);
                    if (last == null) {
                        head = cell;
                    } else {
                        last.linkTail(cell);
                    }
                    last = cell;
                }
            }
            p = ch.next();
        }
        return head == null ? NIL : ChunkBuilder.rechunk(head);
    }

    /**
     * {@code eco.list.foldl}: {@code f x acc} over the elements first to last. The accumulator's kind is
     * the callback's result kind, so a boxed Int, Float or Char accumulator is carried raw and boxed once
     * at the end.
     */
    public static Object foldl(Object f, Object acc, Object list) {
        switch (acc) {
            case Long l -> {
                return list instanceof Cons ? Long.valueOf(foldlJ(f, l.longValue(), list)) : acc;
            }
            case Double d -> {
                return list instanceof Cons ? Double.valueOf(foldlD(f, d.doubleValue(), list)) : acc;
            }
            case ElmChar ch -> {
                return list instanceof Cons ? ElmChar.of(foldlC(f, ch.code, list)) : acc;
            }
            default -> {
                Closure fc = (Closure) f;
                Object a = acc;
                for (Object p = list; p instanceof Cons c; ) {
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        a = stepO(fc, c, a);
                        p = c.tail();
                    } else {
                        for (int k = 0, n = ch.run(); k < n; k++) {
                            a = stepO(fc, ch, k, a);
                        }
                        p = ch.next();
                    }
                }
                return a;
            }
        }
    }

    /**
     * {@link #foldl} with an Int accumulator, raw in and out: the lowering of an {@code eco.list.foldl}
     * without a callee whose accumulator is an {@code i64} (no box at the call).
     */
    public static long foldlJ(Object f, long acc, Object list) {
        Closure fc = (Closure) f;
        long a = acc;
        for (Object p = list; p instanceof Cons c; ) {
            ListChunk ch = c.chunk();
            if (ch == null) {
                a = stepJ(fc, c, a);
                p = c.tail();
            } else {
                for (int k = 0, n = ch.run(); k < n; k++) {
                    a = stepJ(fc, ch, k, a);
                }
                p = ch.next();
            }
        }
        return a;
    }

    /** {@link #foldlJ} for a Float accumulator. */
    public static double foldlD(Object f, double acc, Object list) {
        Closure fc = (Closure) f;
        double a = acc;
        for (Object p = list; p instanceof Cons c; ) {
            ListChunk ch = c.chunk();
            if (ch == null) {
                a = stepD(fc, c, a);
                p = c.tail();
            } else {
                for (int k = 0, n = ch.run(); k < n; k++) {
                    a = stepD(fc, ch, k, a);
                }
                p = ch.next();
            }
        }
        return a;
    }

    /** {@link #foldlJ} for a Char accumulator. */
    public static int foldlC(Object f, int acc, Object list) {
        Closure fc = (Closure) f;
        int a = acc;
        for (Object p = list; p instanceof Cons c; ) {
            ListChunk ch = c.chunk();
            if (ch == null) {
                a = stepC(fc, c, a);
                p = c.tail();
            } else {
                for (int k = 0, n = ch.run(); k < n; k++) {
                    a = stepC(fc, ch, k, a);
                }
                p = ch.next();
            }
        }
        return a;
    }

    /** {@code eco.list.foldr}: {@code f x acc} over the elements last to first (accumulator kinds as foldl). */
    public static Object foldr(Object f, Object acc, Object list) {
        if (!(list instanceof Cons)) {
            return acc;
        }
        switch (acc) {
            case Long l -> {
                return Long.valueOf(foldrJ(f, l.longValue(), list));
            }
            case Double d -> {
                return Double.valueOf(foldrD(f, d.doubleValue(), list));
            }
            case ElmChar ch -> {
                return ElmChar.of(foldrC(f, ch.code, list));
            }
            default -> {
                Closure fc = (Closure) f;
                ArrayList<Cons> xs = cells(list);
                Object a = acc;
                for (int i = xs.size() - 1; i >= 0; i--) {
                    Cons c = xs.get(i);
                    ListChunk ch = c.chunk();
                    if (ch == null) {
                        a = stepO(fc, c, a);
                    } else {
                        for (int k = ch.run() - 1; k >= 0; k--) {
                            a = stepO(fc, ch, k, a);
                        }
                    }
                }
                return a;
            }
        }
    }

    /**
     * The nodes of {@code list} in order, for foldr's walk back: each cell, and each chunk view whose run
     * continues standing for its whole run ({@link Cons#chunk()}: the walk back loops over the run).
     */
    private static ArrayList<Cons> cells(Object list) {
        ArrayList<Cons> xs = new ArrayList<>();
        for (Object p = list; p instanceof Cons c; ) {
            xs.add(c);
            ListChunk ch = c.chunk();
            p = ch == null ? c.tail() : ch.next();
        }
        return xs;
    }

    /** {@link #foldr} with an Int accumulator, raw in and out (see {@link #foldlJ}). */
    public static long foldrJ(Object f, long acc, Object list) {
        Closure fc = (Closure) f;
        ArrayList<Cons> xs = cells(list);
        long a = acc;
        for (int i = xs.size() - 1; i >= 0; i--) {
            Cons c = xs.get(i);
            ListChunk ch = c.chunk();
            if (ch == null) {
                a = stepJ(fc, c, a);
            } else {
                for (int k = ch.run() - 1; k >= 0; k--) {
                    a = stepJ(fc, ch, k, a);
                }
            }
        }
        return a;
    }

    /** {@link #foldrJ} for a Float accumulator. */
    public static double foldrD(Object f, double acc, Object list) {
        Closure fc = (Closure) f;
        ArrayList<Cons> xs = cells(list);
        double a = acc;
        for (int i = xs.size() - 1; i >= 0; i--) {
            Cons c = xs.get(i);
            ListChunk ch = c.chunk();
            if (ch == null) {
                a = stepD(fc, c, a);
            } else {
                for (int k = ch.run() - 1; k >= 0; k--) {
                    a = stepD(fc, ch, k, a);
                }
            }
        }
        return a;
    }

    /** {@link #foldrJ} for a Char accumulator. */
    public static int foldrC(Object f, int acc, Object list) {
        Closure fc = (Closure) f;
        ArrayList<Cons> xs = cells(list);
        int a = acc;
        for (int i = xs.size() - 1; i >= 0; i--) {
            Cons c = xs.get(i);
            ListChunk ch = c.chunk();
            if (ch == null) {
                a = stepC(fc, c, a);
            } else {
                for (int k = ch.run() - 1; k >= 0; k--) {
                    a = stepC(fc, ch, k, a);
                }
            }
        }
        return a;
    }

    /** {@code eco.list.any}: first to last until {@code f} returns True; a Bool. */
    public static Object any(Object f, Object list) {
        Closure fc = (Closure) f;
        for (Object p = list; p instanceof Cons c; ) {
            ListChunk ch = c.chunk();
            if (ch == null) {
                if (applyO(fc, c) == Boolean.TRUE) {
                    return Boolean.TRUE;
                }
                p = c.tail();
            } else {
                for (int k = 0, n = ch.run(); k < n; k++) {
                    if (applyO(fc, ch, k) == Boolean.TRUE) {
                        return Boolean.TRUE;
                    }
                }
                p = ch.next();
            }
        }
        return Boolean.FALSE;
    }

    /** {@code eco.list.all}: first to last until {@code f} returns False; a Bool. */
    public static Object all(Object f, Object list) {
        Closure fc = (Closure) f;
        for (Object p = list; p instanceof Cons c; ) {
            ListChunk ch = c.chunk();
            if (ch == null) {
                if (applyO(fc, c) != Boolean.TRUE) {
                    return Boolean.FALSE;
                }
                p = c.tail();
            } else {
                for (int k = 0, n = ch.run(); k < n; k++) {
                    if (applyO(fc, ch, k) != Boolean.TRUE) {
                        return Boolean.FALSE;
                    }
                }
                p = ch.next();
            }
        }
        return Boolean.TRUE;
    }

    /** {@code eco.list.length}. */
    public static long length(Object list) {
        long n = 0;
        for (Object p = list; p instanceof Cons c; ) {
            ListChunk ch = c.chunk();
            if (ch == null) {
                n++;
                p = c.tail();
            } else {
                n += ch.run();
                p = ch.next();
            }
        }
        return n;
    }

    /**
     * {@code eco.list.reverse}: a new list (Empty for an empty one); from {@link ChunkBuilder#MIN} elements
     * a chunk chain filled from the back in one walk (S4: runs grow by doubling, no count first), below
     * that cells.
     */
    public static Object reverse(Object list) {
        // Cells first (one walk, as before S4): a list of cells that ends before MIN elements is done here.
        Object r = NIL;
        int k = 0;
        for (Object p = list; p instanceof Cons c; p = c.tail()) {
            if (k == ChunkBuilder.MIN - 1 || c.chunk() != null) {
                return reverseLong(list);
            }
            r = c.withTail(r);
            k++;
        }
        return r;
    }

    /** {@link #reverse} of a list that may have MIN elements or more, or a chunk run. */
    private static Object reverseLong(Object list) {
        if (longerThan(list, ChunkBuilder.MIN - 1)) {
            ChunkBuilder b = ChunkBuilder.reversedUpTo(Long.MAX_VALUE, NIL);
            b.addAll(list);
            return b.finish();
        }
        Object r = NIL;
        for (Object p = list; p instanceof Cons c; ) {
            ListChunk ch = c.chunk();
            if (ch == null) {
                r = c.withTail(r);
                p = c.tail();
            } else {
                for (int k = 0, m = ch.run(); k < m; k++) {
                    r = ch.cellAt(k, r);
                }
                p = ch.next();
            }
        }
        return r;
    }

    /** True when {@code list} has more than {@code n} elements ({@code n >= 0}): a walk of at most n cells, runs skipped whole. */
    static boolean longerThan(Object list, long n) {
        long i = 0;
        for (Object p = list; p instanceof Cons c; ) {
            ListChunk ch = c.chunk();
            if (ch == null) {
                if (i == n) {
                    return true;
                }
                i++;
                p = c.tail();
            } else {
                i += ch.run();
                if (i > n) {
                    return true;
                }
                p = ch.next();
            }
        }
        return false;
    }

    /** The first {@code n} elements of {@code list} (it has at least n) copied as cells onto {@code tail}, built forward. */
    private static Object copyCells(Object list, long n, Object tail) {
        Cons head = null;
        Cons last = null;
        ListCursor q = new ListCursor(list);
        for (long i = 0; i < n; i++, q.advance()) {
            Cons cell = q.cellOnto(tail);
            if (last == null) {
                head = cell;
            } else {
                last.linkTail(cell);
            }
            last = cell;
        }
        return head == null ? tail : head;
    }


    /**
     * {@code eco.list.concat}: every inner list before the last non-empty one copied, that one shared as
     * the tail.
     */
    public static Object concat(Object lists) {
        // The position of the last non-empty inner list in the outer list: its list is shared, not copied.
        long lastAt = -1;
        Object lastList = null;
        long i = 0;
        for (ListCursor o = new ListCursor(lists); o.more(); o.advance(), i++) {
            Object h = o.head();
            if (h instanceof Cons) {
                lastAt = i;
                lastList = h;
            }
        }
        if (lastAt < 0) {
            return NIL;
        }
        return copyAll(lists, lastAt, lastList);
    }

    /**
     * {@code Elm_Kernel_List_concat}: the elements of every inner list in order as one new list; every
     * element is a copy (the last inner list is not shared). Built forward.
     */
    public static Object concatCopy(Object lists) {
        return copyAll(lists, -1, NIL);
    }

    /**
     * The elements of the inner lists of {@code lists} before position {@code stop} of the outer list (all
     * of them when {@code stop} is negative) copied in order, ending in {@code rest}: from
     * {@link ChunkBuilder#MIN} elements in all a chunk chain (S4), else cells keeping their classes. The stop
     * is a position, not a cell identity (an outer list that is a view has no stable cells).
     */
    private static Object copyAll(Object lists, long stop, Object rest) {
        // One walk into a builder that grows its runs (a result under MIN elements comes out as cells).
        ChunkBuilder b = ChunkBuilder.forwardUpTo(Long.MAX_VALUE, 0, rest);
        long i = 0;
        for (ListCursor o = new ListCursor(lists); o.more() && i != stop; o.advance(), i++) {
            b.addAll(o.head());
        }
        return b.finish();
    }

    /**
     * {@code eco.list.take} (the native template, EcoSpanTemplate.cpp take): Empty when n <= 0, the list
     * itself when n reaches its length, else a copy of the first n elements. One walk of at most n
     * elements copies them (runs a run at a time) and drops the copy when the list ends within them, so the
     * cost is O(min(n, length)), never O(length) (plans/jvm-phase6-03-forward-lists.md); the copy is a
     * chunk chain from {@link ChunkBuilder#MIN} elements (S4), else cells built forward.
     */
    public static Object take(long n, Object list) {
        if (n <= 0 || !(list instanceof Cons)) {
            return n <= 0 ? NIL : list;
        }
        if (n < ChunkBuilder.MIN) {
            // Cells (one walk, as before S4); a list that ends within n elements is the list itself.
            Cons head = null;
            Cons last = null;
            Object p = list;
            for (long i = 0; i < n; i++) {
                if (!(p instanceof Cons c)) {
                    return list;
                }
                if (c.chunk() != null) {
                    return longerThan(list, n) ? copyCells(list, n, NIL) : list;
                }
                Cons cell = c.withTail(NIL);
                if (last == null) {
                    head = cell;
                } else {
                    last.linkTail(cell);
                }
                last = cell;
                p = c.tail();
            }
            return p instanceof Cons ? head : list;
        }
        // One walk: the first n elements into a builder (runs from min(n, 4096) up), dropped when the list
        // ends within them.
        ChunkBuilder b = ChunkBuilder.forwardUpTo(n, (int) Math.min(n, 4096), NIL);
        return b.addFirst(list, n) ? b.finish() : list;
    }

    /**
     * {@code Elm_Kernel_List_take}: a new list of the first n elements (all of them when the list is
     * shorter; Empty when n <= 0 or the list is empty), never the list itself: chunks from MIN elements,
     * else cells.
     */
    public static Object takeCopy(long n, Object list) {
        if (n <= 0 || !(list instanceof Cons)) {
            return NIL;
        }
        ChunkBuilder b = ChunkBuilder.forwardUpTo(n, (int) Math.min(n, 4096), NIL);
        b.addFirst(list, n);
        return b.finish();
    }

    /**
     * {@code a ++ b} for a non-empty {@code a}: the elements of {@code a} copied in order in front of
     * {@code b}, which is shared. From {@link ChunkBuilder#MIN} elements a chunk chain ending in {@code b}
     * (S4), else cells copied forward (each keeping its class) and linked before the result is returned.
     */
    static Object copyOnto(Cons a, Object b) {
        // Cells first (one walk, as before S4): a list of cells that ends before MIN elements is copied here.
        Cons head = null;
        Cons last = null;
        int k = 0;
        for (Object p = a; p instanceof Cons c; p = c.tail()) {
            if (k == ChunkBuilder.MIN - 1 || c.chunk() != null) {
                return copyOntoLong(a, b);
            }
            Cons cell = c.withTail(b);
            if (last == null) {
                head = cell;
            } else {
                last.linkTail(cell);
            }
            last = cell;
            k++;
        }
        return head;
    }

    /** {@link #copyOnto} of a list that may have MIN elements or more, or a chunk run. */
    private static Object copyOntoLong(Cons a, Object b) {
        if (longerThan(a, ChunkBuilder.MIN - 1)) {
            ChunkBuilder w = ChunkBuilder.forwardUpTo(Long.MAX_VALUE, 0, b);
            w.addAll(a);
            return w.finish();
        }
        return copyCells(a, length(a), b);
    }

    /**
     * {@code eco.list.drop}: the suffix after the first n elements, shared; inside a chunk run the rest of the
     * run as one view, or as cells when short ({@link ChunkBuilder#suffix}).
     */
    public static Object drop(long n, Object list) {
        Object p = list;
        for (long i = 0; i < n && p instanceof Cons c; ) {
            ListChunk ch = c.chunk();
            if (ch == null) {
                p = c.tail();
                i++;
            } else {
                int r = ch.run();
                if (n - i < r) {
                    return ChunkBuilder.suffix(ch, (int) (n - i)); // a suffix of the run: one view, or short cells
                }
                p = ch.next();
                i += r;
            }
        }
        return p;
    }

    /** Builder for {@code eco.list.filter_map}, whose regions the lowering emits inline: a new builder. */
    public static ArrayList<Object> builder() {
        return new ArrayList<>();
    }

    /** Adds {@code v} to a {@link #builder}. */
    public static void add(Object v, ArrayList<Object> b) {
        b.add(v);
    }

    /** The list of a {@link #builder}'s elements in order: cells (rebuilt as chunks in forced-chunk mode). */
    public static Object build(ArrayList<Object> b) {
        return ChunkBuilder.rechunk(fromList(b, NIL));
    }

    /** A sort run, sorted by insertion (EcoSpanTemplate.cpp kSortRun). */
    private static final int SORT_RUN = 16;

    /**
     * {@code eco.list.sort_with}: the native template's stable sort, comparator calls included
     * (EcoSpanTemplate.cpp sortWith): under two elements the list itself; else indices sorted by
     * insertion in runs of 16, then by bottom-up pairwise merges, where an element goes ahead of an earlier
     * one only when the comparator says GT. The elements are gathered into one typed array
     * ({@link ListElems}: chunk runs a run at a time) and the result is a new list of them (a chunk chain
     * from {@link ChunkBuilder#MIN} elements, S4).
     */
    public static Object sortWith(Object f, Object list) {
        if (!longerThan(list, 1)) {
            return list;
        }
        ListElems e = ListElems.of(list);
        int n = e.n;
        Closure fc = (Closure) f;
        int[] src = new int[n];
        int[] dst = new int[n];
        for (int i = 0; i < n; i++) {
            src[i] = i;
        }
        for (int s = 0; s < n; s += SORT_RUN) {
            int end = Math.min(s + SORT_RUN, n);
            for (int i = s + 1; i < end; i++) {
                int v = src[i];
                int j = i;
                while (s < j && gt(fc, e, src[j - 1], v)) {
                    src[j] = src[j - 1];
                    j--;
                }
                src[j] = v;
            }
        }
        for (int width = SORT_RUN; width < n; width *= 2) {
            for (int lo = 0; lo < n; lo += 2 * width) {
                int mid = Math.min(lo + width, n);
                int hi = Math.min(lo + 2 * width, n);
                int i = lo, j = mid;
                for (int k = lo; k < hi; k++) {
                    boolean leftLive = i < mid;
                    boolean takeLeft = (leftLive && j < hi) ? !gt(fc, e, src[i], src[j]) : leftLive;
                    dst[k] = takeLeft ? src[i++] : src[j++];
                }
            }
            int[] t = src;
            src = dst;
            dst = t;
        }
        return e.list(src);
    }

    /** {@code f a b == GT} on elements {@code a} and {@code b} (typed entries: {@code call_JJ_O} for Ints). */
    private static boolean gt(Closure f, ListElems e, int a, int b) {
        return Rt.getTag(e.apply2O(f, a, b)) == 2;
    }
}
