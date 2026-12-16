package eco.kernel.system;

import eco.runtime.DebugOutput;
import eco.runtime.DebugRender;
import eco.runtime.ElmChar;
import eco.runtime.Printer;
import eco.runtime.Shapes;
import eco.runtime.Structural;
import eco.runtime.StructuralValue;
import eco.runtime.TypedWrapper;

/**
 * eco/system's {@code Hash.Hashed a} (HEAP_089): a value paired with its value hash, made only by
 * {@link FNV#hashed} and its typed variants. The JVM has one form, the wrapper ({@code ElmHashed},
 * runtime/src/allocator/Heap.hpp); natively a value with a hash slot may also be its own Hashed through a
 * view word (HEAP_091), which hashes, compares and prints exactly as a wrapper does, so nothing observable
 * is lost. A constructor built with a hash slot ({@link eco.runtime.HashSlot}) keeps its hash in the slot,
so {@code Hash.hashed} of it again is a wrapper made without a walk ({@link FNV#hashed}). As natively the value field is a slot with its kind ({@code header.unboxed} bits 1:0): an Int,
 * Float or Char is held raw in {@link #bits} with {@link #kind}, anything else in {@link #ref}, so a
 * Hashed of a primitive is built and read without a box (phase 4 sub-plan 08).
 *
 * <p>Semantics the runtime must give it, as natively:
 * <ul>
 *   <li>{@code ==}: two Hashed are equal when their hashes are and then their values are
 *       ({@code eqHelp}, elm-kernel core/Utils.cpp);
 *   <li>{@code Debug.toString} prints the value alone (RuntimeExports.cpp:3762-3770 untyped,
 *       4503-4515 typed: the type {@code Hashed a} is builtin 10 in {@code type_meta});
 *   <li>the value hash of a structure holding a Hashed mixes {@code kHashed} and {@link #hash} instead of
 *       walking the value ({@link ValueHash}).
 * </ul>
 * The untyped printer is served by {@link DebugRender}, the typed one by {@link TypedWrapper} and equality
 * by {@link StructuralValue}. Immutable.
 */
public final class Hashed implements DebugRender, StructuralValue, TypedWrapper {
    /** The value hash of the value, a u32 in [1, 2^32) held in an int. */
    public final int hash;
    /** The slot kind of the value ({@link Shapes#KIND_BOXED} .. {@link Shapes#KIND_CHAR}). */
    public final int kind;
    /** The value when {@link #kind} is boxed, else null. */
    public final Object ref;
    /** The raw value when {@link #kind} is primitive: the Int, the Float's raw bits, the code point. */
    public final long bits;

    /** A Hashed of a value; a Long, Double or ElmChar (D4: an Int, Float or Char) is held raw. */
    Hashed(int hash, Object value) {
        this.hash = hash;
        int k = eco.kernel.experimental.dynamic.Walker.kindOf(value);
        this.kind = k;
        this.ref = k == Shapes.KIND_BOXED ? value : null;
        this.bits = switch (k) {
            case Shapes.KIND_INT -> (Long) value;
            case Shapes.KIND_FLOAT -> Double.doubleToRawLongBits((Double) value);
            case Shapes.KIND_CHAR -> ((ElmChar) value).code;
            default -> 0L;
        };
    }

    /** A Hashed of a boxed-kind value {@code ref} (not a Long, Double or ElmChar), whose hash is {@code hash}. */
    private Hashed(int hash, Object ref, boolean boxedKind) {
        this.hash = hash;
        this.kind = Shapes.KIND_BOXED;
        this.ref = ref;
        this.bits = 0L;
    }

    /**
     * The Hashed of {@code ref}, a value of boxed kind (a constructor object: {@code eco.hashed.view},
     * {@link FNV#hashed} of a hash-slotted object), with hash {@code hash}.
     */
    public static Hashed ofBoxed(int hash, Object ref) {
        return new Hashed(hash, ref, true);
    }

    /** A Hashed of a raw Int, Float or Char of slot kind {@code kind}. */
    Hashed(int hash, int kind, long bits) {
        this.hash = hash;
        this.kind = kind;
        this.ref = null;
        this.bits = bits;
    }

    /** The value, boxed when primitive: for a consumer whose contract is an {@code Object} (FNV.value's root). */
    public Object value() {
        return switch (kind) {
            case Shapes.KIND_INT -> Long.valueOf(bits);
            case Shapes.KIND_FLOAT -> Double.valueOf(Double.longBitsToDouble(bits));
            case Shapes.KIND_CHAR -> ElmChar.of((int) bits);
            default -> ref;
        };
    }

    /** The value, for the typed printer when it is boxed (eco.runtime.TypedWrapper; RuntimeExports.cpp:4503-4525). */
    @Override
    public Object wrappedValue() {
        return value();
    }

    @Override
    public int wrappedKind() {
        return kind;
    }

    @Override
    public long wrappedBits() {
        return bits;
    }

    /** The hash as Elm reads it: the u32 zero-extended. */
    public long hashLong() {
        return hash & 0xFFFFFFFFL;
    }

    /** Value equality of two Hashed: hashes first, then the values ({@code eqHelp}), a raw value by its kind. */
    public static boolean equal(Hashed a, Hashed b) {
        if (a == b) {
            return true;
        }
        if (a.hash != b.hash || a.kind != b.kind) {
            return false;
        }
        return switch (a.kind) {
            case Shapes.KIND_BOXED -> Structural.equal(a.ref, b.ref);
            case Shapes.KIND_FLOAT -> Double.longBitsToDouble(a.bits) == Double.longBitsToDouble(b.bits);
            default -> a.bits == b.bits;
        };
    }

    @Override
    public boolean structEquals(Object other) {
        return other instanceof Hashed h && equal(this, h);
    }

    @Override
    public String debugRender() {
        // The Debug.toString text ({@code Rt.debugToStringUntyped} / {@code debugToStringSlot}) as Java text,
        // without making the Elm String in between.
        if (kind == Shapes.KIND_BOXED) {
            return DebugOutput.sanitize(Printer.toStringUntyped(ref));
        }
        return DebugOutput.sanitize(Printer.toStringTypedSlotRaw(kind, bits, -1));

    }

    @Override
    public String toString() {
        return new StringBuilder("Hashed(").append(hashLong()).append(')').toString(); // no indy string concat (D10)
    }
}
