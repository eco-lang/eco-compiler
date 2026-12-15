package eco.runtime;

import java.util.ArrayList;
import java.util.SplittableRandom;

/**
 * The runtime's chunk producer (JVM phase 6 K7, plans/jvm-phase6-04-chunked-lists.md S4; the JVM analogue of
 * native's {@code ListChainWriter}/{@code ListChainReverseWriter}, HeapHelpers.hpp): builds a list of a
 * number of elements known in advance as chunk views ({@link ListChunk}, made through
 * {@code Shapes.chunkJ/chunkD/chunkC/chunkO}) over fresh typed backings, followed by a given tail. The bulk
 * producers use it: {@code ListOps} take/takeCopy/reverse/concat/concatCopy/sortWith, {@code Rt.listAppend}
 * (through {@code ListOps.copyOnto}), the List kernel's reverse and sorts, {@code String.split/lines/words/
 * indexes}, the JSON list and key-value decoders, and {@code List.fromArray} of a JsArray. The map family
 * ({@link ListBuilder}) and {@code ::} keep making cells (JVM_LIST_003).
 *
 * <p>Rules (invariants JVM_LIST_001, JVM_LIST_003):
 * <ul>
 *   <li><b>Typed kinds only.</b> Every element is classified as it is added: an Int goes in a
 *       {@code long[]}, a Float in a {@code double[]}, a Char in an {@code int[]}, anything else in an
 *       {@code Object[]} ({@link Shapes#kindOf}: a {@code Long} is only ever an Int, D4), whatever cell it
 *       came from (a boxed {@code ConsO} cell holding a {@code Long} gives an Int). A change of kind ends the
 *       run and starts another, so a list of mixed kinds (a {@code List Json.Value}) is correct too.</li>
 *   <li><b>Copies, not shares.</b> Backings are fresh arrays, never written once a view of them exists;
 *       the only shared part of a result is the tail the caller passes (the right list of an append, the
 *       last list of a concat).</li>
 *   <li><b>From {@link #MIN} elements.</b> A producer chunks a result of at least {@code MIN} (16)
 *       elements and makes cells below (a very short list is cheaper as cells: P6-06); a short run inside a
 *       longer result (the last run of a chain, one after a change of kind) is a view.</li>
 *   <li><b>Runs of at most {@link #RUN_MAX}</b> (32,768) elements, chained: a {@code long[]} of 32K is
 *       256 KiB, under G1's humongous threshold (half a region; 512 KiB with 1 MiB regions).</li>
 * </ul>
 *
 * <p><b>Forced-chunk mode</b> ({@code -Deco.lists.forceChunks=true}, the test mode of plan 04; seed
 * {@code -Deco.lists.forceChunks.seed}, default 604): every producer chunks from one element, runs are split
 * at random lengths (1 to 40) inside larger backings, one run in five is made of cells, and the map family's
 * results ({@link ListBuilder}, {@link FoldrBuilder}) are rebuilt the same way ({@link #rechunk}). Program
 * output must be byte-identical to normal mode (chunk boundaries are not identity, JVM_LIST_004).
 *
 * <p><b>View counter</b> ({@code -Deco.lists.viewCount=true}): counts the views made after a chunk's
 * first ({@code Cons.tail()} inside a run and {@code ListChunk.viewAt}), and the elements put in chunks,
 * and prints both to stderr at exit ({@link #stats}). A walker that makes one view per element of a chunk
 * (a missed consumer) shows as a ratio near 1.
 *
 * <p>Use: {@link #forward} (elements arrive first to last) or {@link #reversed} (last to first, as
 * {@code reverse} and a decoder that conses from the end produce them), then the {@code add} methods exactly
 * {@code n} times in all, then {@link #finish}. Not shared between threads; never seen by Elm code.
 */
public final class ChunkBuilder {
    /** Forced-chunk mode ({@code -Deco.lists.forceChunks=true}). */
    public static final boolean FORCE = Boolean.getBoolean("eco.lists.forceChunks");

    /** The view counter ({@code -Deco.lists.viewCount=true}). */
    public static final boolean COUNT_VIEWS = Boolean.getBoolean("eco.lists.viewCount");

    /**
     * The fewest elements a producer chunks: a result of fewer is made of cells (1 in forced-chunk mode, so
     * that mode still makes chunks of every length). 16 in normal mode ({@code -Deco.lists.chunkMin}, a debug
     * knob for measurement): below it a chunk's gain is smaller than its cost (a backing, a view, and one more
     * view for every drop into it or step through {@code Cons.tail()}: fannkuch-redux's 9-element lists), while
     * a 26-element list that is dropped into repeatedly is faster as a chunk (unicode-string: 32 cost it 15%).
     * plans/jvm-phase6-04-chunked-lists.md, As built 2026-12-15 (P6-06).
     */
    public static final int MIN = FORCE ? 1 : Math.max(1, Integer.getInteger("eco.lists.chunkMin", 16));

    /**
     * A suffix of a chunk run shorter than this is copied to cells by {@link #suffix} instead of being made
     * a view: 8 ({@code -Deco.lists.suffixCells}, a debug knob for measurement; 0 in forced-chunk mode). A
     * longer bound copies too much where a drop's result is only read at its head (unicode-string).
     */
    public static final int SUFFIX_CELLS = FORCE ? 0 : Math.max(0, Integer.getInteger("eco.lists.suffixCells", 8));

    /** The most elements of one run (backing): {@code -Deco.lists.runMax}, default 32,768 (a debug knob). */
    public static final int RUN_MAX = Math.max(1, Math.min(1 << 20, Integer.getInteger("eco.lists.runMax", 32768)));

    private static final SplittableRandom RND =
            FORCE ? new SplittableRandom(Long.getLong("eco.lists.forceChunks.seed", 604L)) : null;

    private static long views;
    private static long elements;
    private static long chunks;

    static {
        if (COUNT_VIEWS) {
            EcoMain.addExitHook(() -> System.err.println(stats()));
        }
    }

    /**
     * With the counter: every N-th view's caller stack is tallied and the most frequent printed at exit
     * ({@code -Deco.lists.viewStacks=N}; 0, the default, records none), to find a missed consumer.
     */
    private static final int STACK_EVERY = COUNT_VIEWS ? Integer.getInteger("eco.lists.viewStacks", 0) : 0;

    private static java.util.HashMap<String, Long> stacks;

    /** Counts one view made after a chunk's first (the generated views call it under {@link #COUNT_VIEWS}). */
    public static void countView() {
        long v = ++views;
        if (STACK_EVERY > 0 && v % STACK_EVERY == 0) {
            recordStack();
        }
    }

    private static void recordStack() {
        StringBuilder sb = new StringBuilder();
        StackTraceElement[] st = new Throwable().getStackTrace();
        for (int i = 2; i < Math.min(st.length, 10); i++) {
            sb.append("\n    ").append(st[i]);
        }
        if (stacks == null) {
            stacks = new java.util.HashMap<>();
        }
        stacks.merge(sb.toString(), 1L, Long::sum);
    }

    /** The views counted so far (0 unless {@link #COUNT_VIEWS}). */
    public static long viewsMade() {
        return views;
    }

    /** The elements put in chunk views so far (0 unless {@link #COUNT_VIEWS}). */
    public static long elementsChunked() {
        return elements;
    }

    /** The counter line printed at exit under {@code -Deco.lists.viewCount=true}. */
    public static String stats() {
        StringBuilder sb = new StringBuilder("[eco.lists] chunks " + chunks + ", chunk elements " + elements
                + ", views made after the first " + views
                + String.format(" (%.4f per element)", elements == 0 ? 0.0 : (double) views / elements));
        if (stacks != null) {
            stacks.entrySet().stream().sorted((x, y) -> Long.compare(y.getValue(), x.getValue())).limit(8)
                    .forEach(e -> sb.append("\n  ").append(e.getValue()).append(" x").append(e.getKey()));
        }
        return sb.toString();
    }

    /** True when a producer of {@code n} elements makes chunks ({@code n >= MIN}). */
    public static boolean worth(long n) {
        return n >= MIN;
    }

    /**
     * The list from element {@code k} of the run of {@code ch} on ({@code 0 < k < ch.run()}), for {@code drop}
     * and the other suffix paths: a view of the rest of the run ({@link ListChunk#viewAt}), or, when fewer than
     * {@link #SUFFIX_CELLS} elements of the run are left, a copy of them as cells (of the run's kind) followed
     * by the run's {@code next} (shared). A short suffix as cells makes no further views when walked through
     * {@code Cons.tail()}.
     */
    public static Object suffix(ListChunk ch, int k) {
        int r = ch.run();
        if (r - k >= SUFFIX_CELLS) {
            return ch.viewAt(k);
        }
        Object l = ch.next();
        for (int i = r - 1; i >= k; i--) {
            l = ch.cellAt(i, l);
        }
        return l;
    }

    // --- The builder --------------------------------------------------------------------------------------

    /** A finished run of the forward builder: its kind, backing (one of four) and {@code [lo, hi)}. */
    private static final class Seg {
        final int kind;
        final long[] js;
        final double[] ds;
        final int[] cs;
        final Object[] os;
        final int lo;
        final int hi;
        final boolean cells;

        Seg(int kind, long[] js, double[] ds, int[] cs, Object[] os, int lo, int hi, boolean cells) {
            this.kind = kind;
            this.js = js;
            this.ds = ds;
            this.cs = cs;
            this.os = os;
            this.lo = lo;
            this.hi = hi;
            this.cells = cells;
        }
    }

    private static final int NONE = -1;

    private final boolean rev;
    /** The element count is announced exactly ({@link #forward}, {@link #reversed}); else it is a bound. */
    private final boolean exact;
    /** Not exact: the capacity of the next run (doubling up to {@link #RUN_MAX}). */
    private int grow;
    /** Forward: the tail of the result. Reverse: the list built so far (the result's end). */
    private Object out;
    /** Elements still to come (exact), or at most still to come (a bound). */
    private long left;
    /** Elements added so far. */
    private long added;
    /** The open run's kind, or {@link #NONE}. */
    private int kind = NONE;
    private long[] js;
    private double[] ds;
    private int[] cs;
    private Object[] os;
    /** The open run's bounds in its backing: forward fills {@code [lo, pos)} up to {@code hi}; reverse fills {@code [pos, hi)} down to {@code lo}. */
    private int lo;
    private int hi;
    private int pos;
    /** Forced-chunk mode: the open run is made of cells. */
    private boolean asCells;
    /** Forward: the finished runs, first to last. */
    private ArrayList<Seg> segs;

    private ChunkBuilder(boolean rev, boolean exact, long n, int grow, Object tail) {
        this.rev = rev;
        this.exact = exact;
        this.left = n;
        this.grow = grow;
        this.out = tail;
    }

    /** The first run's capacity when the count is not known (then doubling). */
    private static final int GROW0 = 64;

    /** A builder of exactly {@code n} elements added first to last, followed by {@code tail} (shared). */
    public static ChunkBuilder forward(long n, Object tail) {
        return new ChunkBuilder(false, true, n, RUN_MAX, tail);
    }

    /**
     * A builder of exactly {@code n} elements added last to first (the first added is the last of the run
     * before {@code tail}), followed by {@code tail} (shared).
     */
    public static ChunkBuilder reversed(long n, Object tail) {
        return new ChunkBuilder(true, true, n, RUN_MAX, tail);
    }

    /**
     * A builder of at most {@code bound} elements added first to last (any number up to it), followed by
     * {@code tail}: for a producer that does not count its input first. Runs grow from
     * {@code min(bound, first)} (at least 64) by doubling up to {@link #RUN_MAX}; the last run is trimmed to
     * its elements. Fewer than {@link #MIN} elements in all come out as cells.
     */
    public static ChunkBuilder forwardUpTo(long bound, int first, Object tail) {
        return new ChunkBuilder(false, false, bound, Math.max(GROW0, Math.min(first, RUN_MAX)), tail);
    }

    /** As {@link #forwardUpTo}, the elements added last to first (as {@link #reversed}). */
    public static ChunkBuilder reversedUpTo(long bound, Object tail) {
        return new ChunkBuilder(true, false, bound, GROW0, tail);
    }

    // --- List.range (plan 04 S5, JVM_CGEN_013) ---------------------------------------------------------------

    /** The longest List.range result {@link #range} makes as cells (normal mode). */
    public static final int RANGE_CELLS = 32;

    /**
     * elm/core's {@code List.range lo hi} followed by {@code tail}: the Ints {@code lo, lo + 1, .., hi} (both
     * included), {@code tail} itself when {@code lo > hi}. eco-jvmc lowers elm/core's {@code List.range} to
     * this (plan 04 S5, JVM_CGEN_013). Up to {@link #RANGE_CELLS} elements the result is the cells
     * {@code rangeHelp} makes; above, chunk views over freshly filled {@code long[]} runs of at most
     * {@link #RUN_MAX} (the first run, holding {@code lo}, the shortest; cells when under {@link #MIN}).
     * The count is computed without overflow over the whole {@code long} range (a range that cannot fit in
     * memory fails with OutOfMemoryError, as building it as cells would; where hi is Long.MIN_VALUE the
     * compiled {@code rangeHelp} wraps {@code hi - 1} and never ends, while this gives the one-element list
     * elm/core means). In forced-chunk mode the elements go through a builder (random runs).
     */
    public static Object range(long lo, long hi, Object tail) {
        if (lo > hi) {
            return tail;
        }
        long rest = hi - lo; // Unsigned: the element count minus one.
        if (FORCE) {
            if (Long.compareUnsigned(rest, Integer.MAX_VALUE - 1) >= 0) {
                throw new OutOfMemoryError("List.range of " + Long.toUnsignedString(rest) + " + 1 elements");
            }
            ChunkBuilder b = forward(rest + 1, tail);
            for (long x = lo;; x++) {
                b.addJ(x);
                if (x == hi) {
                    break;
                }
            }
            return b.finish();
        }
        if (Long.compareUnsigned(rest, RANGE_CELLS) < 0) {
            Object l = tail;
            for (long x = hi;; x--) {
                l = Shapes.cons(x, l);
                if (x == lo) {
                    return l;
                }
            }
        }
        // Runs from the top: full runs of RUN_MAX, the remainder first.
        Object l = tail;
        long top = hi;
        while (true) {
            int k = Long.compareUnsigned(rest, RUN_MAX - 1) >= 0 ? RUN_MAX : (int) rest + 1;
            long first = top - (k - 1);
            long[] a = new long[k];
            for (int i = 0; i < k; i++) {
                a[i] = first + i;
            }
            boolean last = rest == k - 1;
            l = emit(Shapes.KIND_INT, a, null, null, null, 0, k, k < MIN, l);
            if (last) {
                return l;
            }
            rest -= k;
            top = first - 1;
        }
    }

    /** Opens a run of kind {@code k} for the elements still to come (at least one). */
    private void open(int k) {
        close();
        int cap = (int) Math.min(left, exact ? RUN_MAX : grow);
        if (!exact) {
            grow = Math.min(RUN_MAX, grow * 2);
        }
        int pre = 0;
        int post = 0;
        boolean cells = false;
        if (FORCE) {
            cap = Math.min(cap, 1 + RND.nextInt(1 + RND.nextInt(40)));
            pre = RND.nextInt(3);
            post = RND.nextInt(3);
            cells = RND.nextInt(5) == 0;
        }
        if (cap < 1) {
            throw new IllegalStateException("ChunkBuilder: more elements added than announced");
        }
        int size = pre + cap + post;
        switch (k) {
            case Shapes.KIND_INT -> js = new long[size];
            case Shapes.KIND_FLOAT -> ds = new double[size];
            case Shapes.KIND_CHAR -> cs = new int[size];
            default -> os = new Object[size];
        }
        kind = k;
        lo = pre;
        hi = pre + cap;
        pos = rev ? hi : lo;
        asCells = cells;
    }

    /** Ends the open run, if any: forward keeps it for {@link #finish}; reverse links it in front of the result. */
    private void close() {
        int k = kind;
        if (k == NONE) {
            return;
        }
        if (!exact && !FORCE && (rev ? pos > lo : pos < hi) && (rev ? hi - pos : pos - lo) >= MIN) {
            trim(k); // the last run of a builder that did not know its count: an exact backing
        }
        if (rev) {
            if (pos < hi) {
                out = emit(k, js, ds, cs, os, pos, hi, asCells || short_(), out);
            }
        } else if (pos > lo) {
            if (segs == null) {
                segs = new ArrayList<>();
            }
            segs.add(new Seg(k, js, ds, cs, os, lo, pos, asCells || short_()));
        }
        kind = NONE;
        js = null;
        ds = null;
        cs = null;
        os = null;
    }

    /** Replaces the open run's backing by a copy of exactly its elements. */
    private void trim(int k) {
        int from = rev ? pos : lo;
        int to = rev ? hi : pos;
        switch (k) {
            case Shapes.KIND_INT -> js = java.util.Arrays.copyOfRange(js, from, to);
            case Shapes.KIND_FLOAT -> ds = java.util.Arrays.copyOfRange(ds, from, to);
            case Shapes.KIND_CHAR -> cs = java.util.Arrays.copyOfRange(cs, from, to);
            default -> os = java.util.Arrays.copyOfRange(os, from, to);
        }
        lo = 0;
        hi = to - from;
        pos = rev ? 0 : hi;
    }

    /**
     * Whether the run being closed is to be cells because the whole result is short: under {@link #MIN}
     * elements so far and (exact) none to come, or (a bound) its count not known yet, which
     * {@link #finish} settles. A short run inside a longer result (the last of a growing chain, one after a
     * change of kind) is a view.
     */
    private boolean short_() {
        return added < MIN && (!exact || left == 0);
    }

    /** The run {@code [from, to)} of a backing in front of {@code next}: a view, or cells when {@code cells}. */
    private static Object emit(int k, long[] js, double[] ds, int[] cs, Object[] os, int from, int to, boolean cells,
            Object next) {
        Object l = next;
        if (cells) {
            for (int i = to - 1; i >= from; i--) {
                l = switch (k) {
                    case Shapes.KIND_INT -> Shapes.cons(js[i], l);
                    case Shapes.KIND_FLOAT -> Shapes.cons(ds[i], l);
                    case Shapes.KIND_CHAR -> Shapes.consChar(cs[i], l);
                    default -> Shapes.cons(os[i], l);
                };
            }
            return l;
        }
        if (COUNT_VIEWS) {
            chunks++;
            elements += to - from;
        }
        return switch (k) {
            case Shapes.KIND_INT -> Shapes.chunkJ(js, from, to, next);
            case Shapes.KIND_FLOAT -> Shapes.chunkD(ds, from, to, next);
            case Shapes.KIND_CHAR -> Shapes.chunkC(cs, from, to, next);
            default -> Shapes.chunkO(os, from, to, next);
        };
    }

    /** Adds an Int. */
    public void addJ(long v) {
        if (rev) {
            if (kind != Shapes.KIND_INT || pos == lo) {
                open(Shapes.KIND_INT);
            }
            js[--pos] = v;
        } else {
            if (kind != Shapes.KIND_INT || pos == hi) {
                open(Shapes.KIND_INT);
            }
            js[pos++] = v;
        }
        left--;
        added++;
    }

    /** Adds a Float. */
    public void addD(double v) {
        if (rev) {
            if (kind != Shapes.KIND_FLOAT || pos == lo) {
                open(Shapes.KIND_FLOAT);
            }
            ds[--pos] = v;
        } else {
            if (kind != Shapes.KIND_FLOAT || pos == hi) {
                open(Shapes.KIND_FLOAT);
            }
            ds[pos++] = v;
        }
        left--;
        added++;
    }

    /** Adds a Char (code point). */
    public void addC(int v) {
        if (rev) {
            if (kind != Shapes.KIND_CHAR || pos == lo) {
                open(Shapes.KIND_CHAR);
            }
            cs[--pos] = v;
        } else {
            if (kind != Shapes.KIND_CHAR || pos == hi) {
                open(Shapes.KIND_CHAR);
            }
            cs[pos++] = v;
        }
        left--;
        added++;
    }

    /** Adds a value, classified by its class ({@link Shapes#kindOf}): a Long as an Int, and so on. */
    public void addO(Object v) {
        switch (Shapes.kindOf(v)) {
            case Shapes.KIND_INT -> addJ(((Long) v).longValue());
            case Shapes.KIND_FLOAT -> addD(((Double) v).doubleValue());
            case Shapes.KIND_CHAR -> addC(((ElmChar) v).code);
            default -> addBoxed(v);
        }
    }

    /** Adds a value that is not an Int, Float or Char box (the caller has classified it). */
    private void addBoxed(Object v) {
        if (rev) {
            if (kind != Shapes.KIND_BOXED || pos == lo) {
                open(Shapes.KIND_BOXED);
            }
            os[--pos] = v;
        } else {
            if (kind != Shapes.KIND_BOXED || pos == hi) {
                open(Shapes.KIND_BOXED);
            }
            os[pos++] = v;
        }
        left--;
        added++;
    }

    /** Adds the head of {@code c} (a cell, or a view read as one), in its kind. */
    public void addHead(Cons c) {
        switch (c.headKind()) {
            case Shapes.KIND_INT -> addJ(c.headLong());
            case Shapes.KIND_FLOAT -> addD(c.headDouble());
            case Shapes.KIND_CHAR -> addC(c.headChar());
            default -> addO(c.head());
        }
    }

    /** Adds elements {@code [from, to)} (relative to the view) of the run of {@code ch}, a run at a time. */
    public void addRun(ListChunk ch, int from, int to) {
        int k = ch.headKind();
        int f = from;
        while (f < to) {
            if (rev) {
                if (kind != k || pos == lo) {
                    open(k);
                }
                int m = Math.min(pos - lo, to - f);
                int p = pos;
                switch (k) {
                    case Shapes.KIND_INT -> {
                        long[] d = js;
                        for (int i = 0; i < m; i++) {
                            d[p - 1 - i] = ch.longAt(f + i);
                        }
                    }
                    case Shapes.KIND_FLOAT -> {
                        double[] d = ds;
                        for (int i = 0; i < m; i++) {
                            d[p - 1 - i] = ch.doubleAt(f + i);
                        }
                    }
                    case Shapes.KIND_CHAR -> {
                        int[] d = cs;
                        for (int i = 0; i < m; i++) {
                            d[p - 1 - i] = ch.charAt(f + i);
                        }
                    }
                    default -> {
                        Object[] d = os;
                        for (int i = 0; i < m; i++) {
                            d[p - 1 - i] = ch.headAt(f + i);
                        }
                    }
                }
                pos = p - m;
                f += m;
                left -= m;
                added += m;
            } else {
                if (kind != k || pos == hi) {
                    open(k);
                }
                int m = Math.min(hi - pos, to - f);
                Object dst = switch (k) {
                    case Shapes.KIND_INT -> js;
                    case Shapes.KIND_FLOAT -> ds;
                    case Shapes.KIND_CHAR -> cs;
                    default -> os;
                };
                System.arraycopy(ch.backing(), ch.offset() + f, dst, pos, m);
                pos += m;
                f += m;
                left -= m;
                added += m;
            }
        }
    }

    /** Adds every element of {@code list}, cells one by one and chunk runs a run at a time. */
    public void addAll(Object list) {
        for (Object p = list; p instanceof Cons c; ) {
            ListChunk ch = c.chunk();
            if (ch == null) {
                addHead(c);
                p = c.tail();
            } else {
                addRun(ch, 0, ch.run());
                p = ch.next();
            }
        }
    }

    /**
     * Adds the first {@code n} elements of {@code list} (all of them when it is shorter); returns whether
     * the list has more than {@code n} elements.
     */
    public boolean addFirst(Object list, long n) {
        long i = 0;
        Object p = list;
        while (i < n && p instanceof Cons c) {
            ListChunk ch = c.chunk();
            if (ch == null) {
                addHead(c);
                i++;
                p = c.tail();
            } else {
                int r = ch.run();
                int m = (int) Math.min(r, n - i);
                addRun(ch, 0, m);
                i += m;
                if (m < r) {
                    return true;
                }
                p = ch.next();
            }
        }
        return p instanceof Cons;
    }

    /** The list: the elements added, then the tail. The builder must not be used afterwards. */
    public Object finish() {
        close();
        if (exact && left != 0) {
            throw new IllegalStateException("ChunkBuilder: " + left + " announced elements were not added");
        }
        Object l = out;
        if (!rev && segs != null) {
            for (int i = segs.size() - 1; i >= 0; i--) {
                Seg s = segs.get(i);
                l = emit(s.kind, s.js, s.ds, s.cs, s.os, s.lo, s.hi, s.cells, l);
            }
            segs = null;
        }
        out = null;
        return l;
    }

    // --- Whole lists -----------------------------------------------------------------------------------------

    /** The values {@code xs[from, to)} in order, then {@code tail}: chunks from {@link #MIN} elements, else cells. */
    public static Object ofArray(Object[] xs, int from, int to, Object tail) {
        if (!worth(to - from)) {
            Object l = tail;
            for (int i = to - 1; i >= from; i--) {
                l = Shapes.cons(xs[i], l);
            }
            return l;
        }
        ChunkBuilder b = forward(to - from, tail);
        for (int i = from; i < to; i++) {
            b.addO(xs[i]);
        }
        return b.finish();
    }

    /**
     * Forced-chunk mode only: {@code list} rebuilt as chunks (random runs, as every producer makes them),
     * for the map family's builders, whose results are cells in normal mode. Returns {@code list} itself
     * otherwise.
     */
    public static Object rechunk(Object list) {
        if (!FORCE || !(list instanceof Cons)) {
            return list;
        }
        ChunkBuilder b = forward(ListOps.length(list), Empty.INSTANCE);
        b.addAll(list);
        return b.finish();
    }
}
