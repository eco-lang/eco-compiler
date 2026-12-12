package eco.kernel.eco;

import eco.runtime.DebugRender;
import eco.runtime.Rt;
import eco.runtime.Structural;
import eco.runtime.StructuralValue;
import eco.runtime.TypedWrapper;

/**
 * eco/system's {@code Hash.Hashed a} (HEAP_089): a value paired with its value hash, made only by
 * {@link FNV#hashed} and its typed variants. The JVM has one form, the wrapper ({@code ElmHashed},
 * runtime/src/allocator/Heap.hpp); natively a value with a hash slot may also be its own Hashed through a
 * view word (HEAP_091), which hashes, compares and prints exactly as a wrapper does, so nothing observable
 * is lost. An Int, Float or Char value is held boxed (a Long, Double or ElmChar); natively it is raw with
 * its slot kind, with the same hash.
 *
 * <p>Semantics the runtime must give it, as natively:
 * <ul>
 *   <li>{@code ==}: two Hashed are equal when their hashes are and then their values are
 *       ({@code eqHelp}, elm-kernel-cpp core/Utils.cpp);
 *   <li>{@code Debug.toString} prints the value alone (RuntimeExports.cpp:3762-3770 untyped,
 *       4503-4515 typed: the type {@code Hashed a} is builtin 10 in {@code type_meta});
 *   <li>the value hash of a structure holding a Hashed mixes {@code kHashed} and {@link #hash} instead of
 *       walking the value ({@link ValueHash}).
 * </ul>
 * The untyped printer is served by {@link DebugRender} and equality by {@link StructuralValue}; the typed
 * printer needs {@code eco.runtime.Printer} to print a value of builtin type 10 as its value (requested of
 * the runtime owner). Immutable.
 */
public final class Hashed implements DebugRender, StructuralValue, TypedWrapper {
    /** The value hash of {@link #value}, a u32 in [1, 2^32) held in an int. */
    public final int hash;
    /** The value. */
    public final Object value;

    Hashed(int hash, Object value) {
        this.hash = hash;
        this.value = value;
    }

    /** The value, for the typed printer (eco.runtime.TypedWrapper; RuntimeExports.cpp:4503-4525). */
    @Override
    public Object wrappedValue() {
        return value;
    }

    /** The hash as Elm reads it: the u32 zero-extended. */
    public long hashLong() {
        return hash & 0xFFFFFFFFL;
    }

    /** Value equality of two Hashed: hashes first, then the values ({@code eqHelp}). */
    public static boolean equal(Hashed a, Hashed b) {
        return a == b || (a.hash == b.hash && Structural.equal(a.value, b.value));
    }

    @Override
    public boolean structEquals(Object other) {
        return other instanceof Hashed h && equal(this, h);
    }

    @Override
    public String debugRender() {
        return Rt.str(Rt.debugToStringUntyped(value));
    }

    @Override
    public String toString() {
        return "Hashed(" + hashLong() + ")";
    }
}
