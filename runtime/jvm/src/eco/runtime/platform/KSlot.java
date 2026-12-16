package eco.runtime.platform;

import eco.runtime.Closure;
import eco.runtime.ElmChar;
import eco.runtime.Shape;
import eco.runtime.Shapes;

/**
 * A value in its own kind: the JVM form of the native {@code KSlot}, "a word plus a kind"
 * (value-representation.md, "Runtime state that may hold a primitive"; PLAT_MSG_001, HEAP_046). An Int,
 * Float or Char is held raw ({@link #bits}: the Int, the Float's raw bits, the Char's code point), any
 * other value as a reference ({@link #ref}). Used by the platform for the model, messages in flight,
 * MVar contents and port payloads, so that none of them is boxed. Mutable; eco thread only, except
 * where a caller hands a filled slot to the eco thread through a synchronised queue.
 */
public final class KSlot {
    /** The slot kind ({@link Shapes#KIND_BOXED} .. {@link Shapes#KIND_CHAR}). */
    public int kind;
    /** The value when {@link #kind} is {@link Shapes#KIND_BOXED}, else null. */
    public Object ref;
    /** The raw value when {@link #kind} is a primitive kind. */
    public long bits;

    public KSlot() {}

    /** Sets a boxed-kind value. A Long, Double or ElmChar (D4: always an Int, Float or Char) is taken raw. */
    public KSlot set(Object v) {
        if (v instanceof Long l) {
            return setJ(l);
        }
        if (v instanceof Double d) {
            return setD(d);
        }
        if (v instanceof ElmChar c) {
            return setC(c.code);
        }
        kind = Shapes.KIND_BOXED;
        ref = v;
        bits = 0;
        return this;
    }

    public KSlot setJ(long v) {
        kind = Shapes.KIND_INT;
        ref = null;
        bits = v;
        return this;
    }

    public KSlot setD(double v) {
        kind = Shapes.KIND_FLOAT;
        ref = null;
        bits = Double.doubleToRawLongBits(v);
        return this;
    }

    public KSlot setC(int v) {
        kind = Shapes.KIND_CHAR;
        ref = null;
        bits = v;
        return this;
    }

    /** Copies another slot. */
    public KSlot set(KSlot o) {
        kind = o.kind;
        ref = o.ref;
        bits = o.bits;
        return this;
    }

    /** Slot {@code i} of a shape, read by its kind (no box). */
    public KSlot setFrom(Shape s, int i) {
        switch (s.kind(i)) {
            case Shapes.KIND_INT -> setJ(s.getLong(i));
            case Shapes.KIND_FLOAT -> setD(s.getDouble(i));
            case Shapes.KIND_CHAR -> setC(s.getChar(i));
            default -> {
                kind = Shapes.KIND_BOXED;
                ref = s.get(i);
                bits = 0;
            }
        }
        return this;
    }

    public long j() {
        return bits;
    }

    public double d() {
        return Double.longBitsToDouble(bits);
    }

    public int c() {
        return (int) bits;
    }

    /**
     * The value boxed: only for a consumer whose contract is an {@code Object} (a host listener with no
     * typed overload, a generic test); the platform itself never calls it on its value paths.
     */
    public Object boxed() {
        return switch (kind) {
            case Shapes.KIND_INT -> Long.valueOf(bits);
            case Shapes.KIND_FLOAT -> Double.valueOf(d());
            case Shapes.KIND_CHAR -> ElmChar.of((int) bits);
            default -> ref;
        };
    }

    /** {@code f v}, calling the entry of this value's kind (G8; the base entries make any closure answer it). */
    public Object applyTo(Object f) {
        Closure c = (Closure) f;
        return switch (kind) {
            case Shapes.KIND_INT -> c.call_J_O(bits);
            case Shapes.KIND_FLOAT -> c.call_D_O(d());
            case Shapes.KIND_CHAR -> c.call_C_O((int) bits);
            default -> c.call1(ref);
        };
    }

    /**
     * {@code f v} stored back into this slot: the entry of this value's kind and of the closure's own
     * result kind ({@link Closure#resultKind}, native's closure result kind; PLAT_MSG_001 for taggers), so
     * an Int, Float or Char goes in and comes out raw.
     */
    public KSlot mapBy(Object f) {
        if (f instanceof SlotFn sf) {
            sf.applyIn(this);
            return this;
        }
        Closure c = (Closure) f;
        switch (c.resultKind) {
            case Shapes.KIND_INT -> {
                return setJ(switch (kind) {
                    case Shapes.KIND_INT -> c.call_J_J(bits);
                    case Shapes.KIND_FLOAT -> c.call_D_J(d());
                    case Shapes.KIND_CHAR -> c.call_C_J((int) bits);
                    default -> c.call_O_J(ref);
                });
            }
            case Shapes.KIND_FLOAT -> {
                return setD(switch (kind) {
                    case Shapes.KIND_INT -> c.call_J_D(bits);
                    case Shapes.KIND_FLOAT -> c.call_D_D(d());
                    case Shapes.KIND_CHAR -> c.call_C_D((int) bits);
                    default -> c.call_O_D(ref);
                });
            }
            case Shapes.KIND_CHAR -> {
                return setC(switch (kind) {
                    case Shapes.KIND_INT -> c.call_J_C(bits);
                    case Shapes.KIND_FLOAT -> c.call_D_C(d());
                    case Shapes.KIND_CHAR -> c.call_C_C((int) bits);
                    default -> c.call_O_C(ref);
                });
            }
            default -> {
                return set(applyTo(c));
            }
        }
    }

    /**
     * {@code f v w} with this slot as the first argument and {@code w} as the second, through the entry
     * of their two kinds with a boxed result (every {@code XY_O} is in the runtime set R).
     */
    public Object applyTo2(Object f, KSlot w) {
        Closure c = (Closure) f;
        switch (kind) {
            case Shapes.KIND_INT -> {
                return switch (w.kind) {
                    case Shapes.KIND_INT -> c.call_JJ_O(bits, w.bits);
                    case Shapes.KIND_FLOAT -> c.call_JD_O(bits, w.d());
                    case Shapes.KIND_CHAR -> c.call_JC_O(bits, w.c());
                    default -> c.call_JO_O(bits, w.ref);
                };
            }
            case Shapes.KIND_FLOAT -> {
                return switch (w.kind) {
                    case Shapes.KIND_INT -> c.call_DJ_O(d(), w.bits);
                    case Shapes.KIND_FLOAT -> c.call_DD_O(d(), w.d());
                    case Shapes.KIND_CHAR -> c.call_DC_O(d(), w.c());
                    default -> c.call_DO_O(d(), w.ref);
                };
            }
            case Shapes.KIND_CHAR -> {
                return switch (w.kind) {
                    case Shapes.KIND_INT -> c.call_CJ_O(c(), w.bits);
                    case Shapes.KIND_FLOAT -> c.call_CD_O(c(), w.d());
                    case Shapes.KIND_CHAR -> c.call_CC_O(c(), w.c());
                    default -> c.call_CO_O(c(), w.ref);
                };
            }
            default -> {
                return switch (w.kind) {
                    case Shapes.KIND_INT -> c.call_OJ_O(ref, w.bits);
                    case Shapes.KIND_FLOAT -> c.call_OD_O(ref, w.d());
                    case Shapes.KIND_CHAR -> c.call_OC_O(ref, w.c());
                    default -> c.call2(ref, w.ref);
                };
            }
        }
    }

    /**
     * A kernel-built function of one argument that maps a slot in place, each step in its own kinds: the
     * platform's tagger compositions ({@code Cmd.map}/{@code Sub.map} chains, native {@code composeTaggers}).
     * {@link #mapBy} applies it without going through a closure entry.
     */
    public interface SlotFn {
        void applyIn(KSlot v);
    }

    /** {@code \x -> f (g x)} as a {@link SlotFn} closure: g, then f, each through the entries of its kinds. */
    public static Closure compose(Object f, Object g) {
        return new Composed(f, g);
    }

    private static final class Composed extends Closure.Of1 implements SlotFn {
        private final Object f;
        private final Object g;

        Composed(Object f, Object g) {
            super(((Closure) f).resultKind);
            this.f = f;
            this.g = g;
        }

        @Override
        public void applyIn(KSlot v) {
            v.mapBy(g).mapBy(f);
        }

        @Override
        public Object call1(Object x) {
            return new KSlot().set(x).mapBy(this).boxed();
        }
    }

    /**
     * {@code f v w} stored back into this slot, with this slot as the first argument and {@code w} as the
     * second: the entry {@code call_<x><y>_<r>} of the two arguments' kinds and of {@code f}'s own result
     * kind ({@link Closure#resultKind}, read only when {@code f}'s stage takes exactly two arguments), so an
     * Int, Float or Char goes in and comes out raw. Every two-argument signature but {@code OO_O} is in
     * the runtime set R; that one is {@code call2}.
     */
    public KSlot map2By(Object f, KSlot w) {
        Closure c = (Closure) f;
        int r = c.arity == 2 ? c.resultKind : Shapes.KIND_BOXED;
        Object v1 = ref;
        long b1 = bits;
        int k1 = kind;
        switch (k1 * 16 + w.kind * 4 + r) {
            case 0 -> { // OO_O
                return set(c.call2(v1, w.ref));
            }
            case 1 -> { // OO_J
                return setJ(c.call_OO_J(v1, w.ref));
            }
            case 2 -> { // OO_D
                return setD(c.call_OO_D(v1, w.ref));
            }
            case 3 -> { // OO_C
                return setC(c.call_OO_C(v1, w.ref));
            }
            case 4 -> { // OJ_O
                return set(c.call_OJ_O(v1, w.bits));
            }
            case 5 -> { // OJ_J
                return setJ(c.call_OJ_J(v1, w.bits));
            }
            case 6 -> { // OJ_D
                return setD(c.call_OJ_D(v1, w.bits));
            }
            case 7 -> { // OJ_C
                return setC(c.call_OJ_C(v1, w.bits));
            }
            case 8 -> { // OD_O
                return set(c.call_OD_O(v1, w.d()));
            }
            case 9 -> { // OD_J
                return setJ(c.call_OD_J(v1, w.d()));
            }
            case 10 -> { // OD_D
                return setD(c.call_OD_D(v1, w.d()));
            }
            case 11 -> { // OD_C
                return setC(c.call_OD_C(v1, w.d()));
            }
            case 12 -> { // OC_O
                return set(c.call_OC_O(v1, w.c()));
            }
            case 13 -> { // OC_J
                return setJ(c.call_OC_J(v1, w.c()));
            }
            case 14 -> { // OC_D
                return setD(c.call_OC_D(v1, w.c()));
            }
            case 15 -> { // OC_C
                return setC(c.call_OC_C(v1, w.c()));
            }
            case 16 -> { // JO_O
                return set(c.call_JO_O(b1, w.ref));
            }
            case 17 -> { // JO_J
                return setJ(c.call_JO_J(b1, w.ref));
            }
            case 18 -> { // JO_D
                return setD(c.call_JO_D(b1, w.ref));
            }
            case 19 -> { // JO_C
                return setC(c.call_JO_C(b1, w.ref));
            }
            case 20 -> { // JJ_O
                return set(c.call_JJ_O(b1, w.bits));
            }
            case 21 -> { // JJ_J
                return setJ(c.call_JJ_J(b1, w.bits));
            }
            case 22 -> { // JJ_D
                return setD(c.call_JJ_D(b1, w.bits));
            }
            case 23 -> { // JJ_C
                return setC(c.call_JJ_C(b1, w.bits));
            }
            case 24 -> { // JD_O
                return set(c.call_JD_O(b1, w.d()));
            }
            case 25 -> { // JD_J
                return setJ(c.call_JD_J(b1, w.d()));
            }
            case 26 -> { // JD_D
                return setD(c.call_JD_D(b1, w.d()));
            }
            case 27 -> { // JD_C
                return setC(c.call_JD_C(b1, w.d()));
            }
            case 28 -> { // JC_O
                return set(c.call_JC_O(b1, w.c()));
            }
            case 29 -> { // JC_J
                return setJ(c.call_JC_J(b1, w.c()));
            }
            case 30 -> { // JC_D
                return setD(c.call_JC_D(b1, w.c()));
            }
            case 31 -> { // JC_C
                return setC(c.call_JC_C(b1, w.c()));
            }
            case 32 -> { // DO_O
                return set(c.call_DO_O(Double.longBitsToDouble(b1), w.ref));
            }
            case 33 -> { // DO_J
                return setJ(c.call_DO_J(Double.longBitsToDouble(b1), w.ref));
            }
            case 34 -> { // DO_D
                return setD(c.call_DO_D(Double.longBitsToDouble(b1), w.ref));
            }
            case 35 -> { // DO_C
                return setC(c.call_DO_C(Double.longBitsToDouble(b1), w.ref));
            }
            case 36 -> { // DJ_O
                return set(c.call_DJ_O(Double.longBitsToDouble(b1), w.bits));
            }
            case 37 -> { // DJ_J
                return setJ(c.call_DJ_J(Double.longBitsToDouble(b1), w.bits));
            }
            case 38 -> { // DJ_D
                return setD(c.call_DJ_D(Double.longBitsToDouble(b1), w.bits));
            }
            case 39 -> { // DJ_C
                return setC(c.call_DJ_C(Double.longBitsToDouble(b1), w.bits));
            }
            case 40 -> { // DD_O
                return set(c.call_DD_O(Double.longBitsToDouble(b1), w.d()));
            }
            case 41 -> { // DD_J
                return setJ(c.call_DD_J(Double.longBitsToDouble(b1), w.d()));
            }
            case 42 -> { // DD_D
                return setD(c.call_DD_D(Double.longBitsToDouble(b1), w.d()));
            }
            case 43 -> { // DD_C
                return setC(c.call_DD_C(Double.longBitsToDouble(b1), w.d()));
            }
            case 44 -> { // DC_O
                return set(c.call_DC_O(Double.longBitsToDouble(b1), w.c()));
            }
            case 45 -> { // DC_J
                return setJ(c.call_DC_J(Double.longBitsToDouble(b1), w.c()));
            }
            case 46 -> { // DC_D
                return setD(c.call_DC_D(Double.longBitsToDouble(b1), w.c()));
            }
            case 47 -> { // DC_C
                return setC(c.call_DC_C(Double.longBitsToDouble(b1), w.c()));
            }
            case 48 -> { // CO_O
                return set(c.call_CO_O((int) b1, w.ref));
            }
            case 49 -> { // CO_J
                return setJ(c.call_CO_J((int) b1, w.ref));
            }
            case 50 -> { // CO_D
                return setD(c.call_CO_D((int) b1, w.ref));
            }
            case 51 -> { // CO_C
                return setC(c.call_CO_C((int) b1, w.ref));
            }
            case 52 -> { // CJ_O
                return set(c.call_CJ_O((int) b1, w.bits));
            }
            case 53 -> { // CJ_J
                return setJ(c.call_CJ_J((int) b1, w.bits));
            }
            case 54 -> { // CJ_D
                return setD(c.call_CJ_D((int) b1, w.bits));
            }
            case 55 -> { // CJ_C
                return setC(c.call_CJ_C((int) b1, w.bits));
            }
            case 56 -> { // CD_O
                return set(c.call_CD_O((int) b1, w.d()));
            }
            case 57 -> { // CD_J
                return setJ(c.call_CD_J((int) b1, w.d()));
            }
            case 58 -> { // CD_D
                return setD(c.call_CD_D((int) b1, w.d()));
            }
            case 59 -> { // CD_C
                return setC(c.call_CD_C((int) b1, w.d()));
            }
            case 60 -> { // CC_O
                return set(c.call_CC_O((int) b1, w.c()));
            }
            case 61 -> { // CC_J
                return setJ(c.call_CC_J((int) b1, w.c()));
            }
            case 62 -> { // CC_D
                return setD(c.call_CC_D((int) b1, w.c()));
            }
            case 63 -> { // CC_C
                return setC(c.call_CC_C((int) b1, w.c()));
            }
            default -> throw new IllegalStateException("eco: slot kind out of range");
        }
    }

    /** A Task that succeeds with this value. */
    public Task succeed() {
        return Task.succeedSlot(Task.SUCCEED, kind, ref, bits);
    }

    /** A fresh copy. */
    public KSlot copy() {
        return new KSlot().set(this);
    }
}
