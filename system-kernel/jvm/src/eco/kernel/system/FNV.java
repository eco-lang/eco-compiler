package eco.kernel.system;

import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.HashSlot;
import eco.runtime.Shapes;
import eco.runtime.Structural;
import eco.runtime.ValueHash;

/**
 * eco/system's FNV kernel (system-kernel/src/eco-system/FNV/FNVExports.cpp): the value hash
 * ({@code FNV.hash}, {@code Hash.hash}) and the {@code Hash.Hashed} wrapper (HEAP_089). Under the JVM
 * profile ({@code hashIntrinsic} and {@code hashedSpine} off) every hash and every {@code Hash.hashed} /
 * {@code Hash.value} of a program goes through these kernels. The hash itself is {@link ValueHash}.
 */
public final class FNV {
    private FNV() {}

    /**
     * {@code ==} of two SeqDicts (registered with the runtime by {@link ValueHash}'s initialiser: a SeqDict
     * exists only after its first hash, and every hash path, the generated typed ones included, loads
     * ValueHash) ({@code seqDictEq}, elm-kernel/src/core/Utils.cpp:818-857): the same
     * entries, keys and values equal, in the same insertion order, whatever their tries and order arrays
     * hold otherwise (holes left by removals, indices). The native {@code ECO_SEQDICT_VALIDATE} check is a
     * native-only knob and is not made.
     */
    public static boolean seqDictEqual(Object a, Object b) {
        java.util.List<Custom> as = ValueHash.seqDictEntryNodes((Custom) a);
        java.util.List<Custom> bs = ValueHash.seqDictEntryNodes((Custom) b);
        if (as.size() != bs.size()) {
            return false;
        }
        // Key (slot 2) and value (slot 3) of each entry, compared in their kinds (no box for an Int key).
        for (int i = 0; i < as.size(); i++) {
            if (!Structural.equalSlots(as.get(i), 2, bs.get(i), 2) || !Structural.equalSlots(as.get(i), 3, bs.get(i), 3)) {
                return false;
            }
        }
        return true;
    }

    /** {@code Eco_Kernel_FNV_hash : a -> Int} ({@code eco_hash_value}): in [1, 2^32). */
    public static long hash(Object value) {
        return ValueHash.hash(value);
    }

    /** Twin of {@link #hash} for an Int (closures-and-calls.md §14): {@code eco_hash_i64}, the hash of the boxed Int. */
    public static long hash$J_J(long value) {
        return ValueHash.hashInt(value);
    }

    /** Twin of {@link #hash} for a Float: {@code eco_hash_f64}. */
    public static long hash$D_J(double value) {
        return ValueHash.hashFloat(value);
    }

    /** Twin of {@link #hash} for a Char (a code point): {@code eco_hash_char}. */
    public static long hash$C_J(int value) {
        return ValueHash.hashChar(value);
    }

    /**
     * {@code Eco_Kernel_FNV_hashed : a -> Hashed a}: a wrapper holding the value and its hash, computed
     * once. A Hashed of a Hashed is a wrapper around it whose hash is the inner one's (FNVExports.cpp:46-55).
     * A hash-slotted object (HEAP_090: a constructor built by {@code Hash.hashed (Ctor ...)}) gets its hash
     * from its slot, walked only when the slot is still empty, as native views an object that has a slot
     * instead of wrapping it (FNVExports.cpp:52-60).
     */
    public static Object hashed(Object value) {
        if (value instanceof HashSlot s) {
            return Hashed.ofBoxed(ValueHash.slotHash(s), value);
        }
        return new Hashed((int) ValueHash.hash(value), value);
    }

    /** {@code Eco_Kernel_FNV_hashed_Int}: the hash of the Int ({@code eco_hash_i64}), the Int held raw (HEAP_089). */
    public static Object hashed_Int(long v) {
        return new Hashed((int) ValueHash.hashInt(v), Shapes.KIND_INT, v);
    }

    /** {@code Eco_Kernel_FNV_hashed_Float}. */
    public static Object hashed_Float(double v) {
        return new Hashed((int) ValueHash.hashFloat(v), Shapes.KIND_FLOAT, Double.doubleToRawLongBits(v));
    }

    /** {@code Eco_Kernel_FNV_hashed_Char}: the low 32 bits of the code point (FNVExports.cpp:103-106). */
    public static Object hashed_Char(int c) {
        return new Hashed((int) ValueHash.hashChar(c), Shapes.KIND_CHAR, c);
    }

    /** {@code Eco_Kernel_FNV_value : Hashed a -> a}. */
    public static Object value(Object hashedValue) {
        return ((Hashed) hashedValue).value();
    }

    /** Twin of {@link #value} with an Int result (closures-and-calls.md §14): the held Long, raw. */
    public static long value$O_J(Object hashedValue) {
        Hashed h = (Hashed) hashedValue;
        return h.kind == Shapes.KIND_INT ? h.bits : ((Long) h.value()).longValue();
    }

    /** Twin of {@link #value} with a Float result. */
    public static double value$O_D(Object hashedValue) {
        Hashed h = (Hashed) hashedValue;
        return h.kind == Shapes.KIND_FLOAT ? Double.longBitsToDouble(h.bits) : ((Double) h.value()).doubleValue();
    }

    /** Twin of {@link #value} with a Char result (a code point). */
    public static int value$O_C(Object hashedValue) {
        Hashed h = (Hashed) hashedValue;
        return h.kind == Shapes.KIND_CHAR ? (int) h.bits : ((ElmChar) h.value()).code;
    }
}
