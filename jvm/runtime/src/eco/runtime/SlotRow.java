package eco.runtime;

/**
 * The slots of a record, constructor or tuple under construction, each in its own kind: a Java walker that
 * builds an Elm value from a description (flags and port decoding, Dynamic) fills one and hands it to
 * {@link Shapes#record(SlotRow)}, {@link Shapes#custom(int, SlotRow)} or {@link Shapes#tuple(SlotRow)},
 * which build the layout's class through its typed constructor: an Int, Float or Char slot is never boxed
 * (HEAP_046: kernel-built aggregates match the static layout). Not shared between threads.
 */
public final class SlotRow {
    final int[] kinds;
    final Object[] refs;
    final long[] bits;

    /** A row of {@code n} slots, all of the boxed kind and null. */
    public SlotRow(int n) {
        kinds = new int[n];
        refs = new Object[n];
        bits = new long[n];
    }

    public int size() {
        return kinds.length;
    }

    /** Slot {@code i}, a value of the boxed kind (a Long, Double or ElmChar is taken raw, D4). */
    public SlotRow set(int i, Object v) {
        if (v instanceof Long l) {
            return setJ(i, l);
        }
        if (v instanceof Double d) {
            return setD(i, d);
        }
        if (v instanceof ElmChar c) {
            return setC(i, c.code);
        }
        kinds[i] = Shapes.KIND_BOXED;
        refs[i] = v;
        bits[i] = 0;
        return this;
    }

    public SlotRow setJ(int i, long v) {
        kinds[i] = Shapes.KIND_INT;
        refs[i] = null;
        bits[i] = v;
        return this;
    }

    public SlotRow setD(int i, double v) {
        kinds[i] = Shapes.KIND_FLOAT;
        refs[i] = null;
        bits[i] = Double.doubleToRawLongBits(v);
        return this;
    }

    public SlotRow setC(int i, int v) {
        kinds[i] = Shapes.KIND_CHAR;
        refs[i] = null;
        bits[i] = v;
        return this;
    }

    /** The list cell {@code slot i :: tail}, an Int, Float or Char head raw. */
    public Cons consAt(int i, Object tail) {
        return switch (kinds[i]) {
            case Shapes.KIND_INT -> Shapes.cons(bits[i], tail);
            case Shapes.KIND_FLOAT -> Shapes.cons(Double.longBitsToDouble(bits[i]), tail);
            case Shapes.KIND_CHAR -> Shapes.consChar((int) bits[i], tail);
            default -> Shapes.cons(refs[i], tail);
        };
    }

    /** Slot {@code i} := slot {@code j} of {@code src}, in its kind. */
    public SlotRow copy(int i, SlotRow src, int j) {
        kinds[i] = src.kinds[j];
        refs[i] = src.refs[j];
        bits[i] = src.bits[j];
        return this;
    }

    /**
     * {@code compare} of slot 0 of two rows, as {@link Structural#cmp} orders the boxed values: Ints
     * numerically, Floats by {@link Structural#compareFloat}, Chars by code point (unsigned); a slot of
     * the boxed kind by {@code Structural.cmp}. Both slots have the same kind (one Elm type).
     */
    public static int compareSlot0(SlotRow a, SlotRow b) {
        return switch (a.kinds[0]) {
            case Shapes.KIND_INT -> Long.compare(a.bits[0], b.bits[0]);
            case Shapes.KIND_FLOAT -> Structural.compareFloat(Double.longBitsToDouble(a.bits[0]),
                    Double.longBitsToDouble(b.bits[0]));
            case Shapes.KIND_CHAR -> Integer.compareUnsigned((int) a.bits[0], (int) b.bits[0]);
            default -> Structural.cmp(a.refs[0], b.refs[0]);
        };
    }

    /** The layout letters (O, J, D, C per slot). */
    String letters() {
        StringBuilder sb = new StringBuilder(kinds.length);
        for (int k : kinds) {
            sb.append(Shapes.KIND_LETTERS.charAt(k));
        }
        return sb.toString();
    }

    /** Slot {@code i} boxed (the generic fallback only). */
    Object boxed(int i) {
        return switch (kinds[i]) {
            case Shapes.KIND_INT -> Long.valueOf(bits[i]);
            case Shapes.KIND_FLOAT -> Double.valueOf(Double.longBitsToDouble(bits[i]));
            case Shapes.KIND_CHAR -> ElmChar.of((int) bits[i]);
            default -> refs[i];
        };
    }
}
