package eco.kernel.eco;

import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.Structural;

/**
 * eco/system's FNV kernel (system-kernel-cpp/src/eco-system/FNV/FNVExports.cpp): the value hash
 * ({@code FNV.hash}, {@code Hash.hash}) and the {@code Hash.Hashed} wrapper (HEAP_089). Under the JVM
 * profile ({@code hashIntrinsic} and {@code hashedSpine} off) every hash and every {@code Hash.hashed} /
 * {@code Hash.value} of a program goes through these kernels. The hash itself is {@link ValueHash}.
 */
public final class FNV {
    private FNV() {}

    static {
        // A SeqDict exists only after its first FNV.hash, so the class is loaded before any SeqDict `==`.
        Structural.registerCustomEquality(ValueHash.CTOR_SEQDICT, ValueHash.CTOR_SEQDICT, FNV::seqDictEqual);
    }

    /**
     * {@code ==} of two SeqDicts ({@code seqDictEq}, elm-kernel-cpp/src/core/Utils.cpp:818-857): the same
     * entries, keys and values equal, in the same insertion order, whatever their tries and order arrays
     * hold otherwise (holes left by removals, indices). The native {@code ECO_SEQDICT_VALIDATE} check is a
     * native-only knob and is not made.
     */
    static boolean seqDictEqual(Object a, Object b) {
        java.util.List<Object> as = ValueHash.seqDictEntries((Custom) a);
        java.util.List<Object> bs = ValueHash.seqDictEntries((Custom) b);
        if (as.size() != bs.size()) {
            return false;
        }
        for (int i = 0; i < as.size(); i++) {
            if (!Structural.equal(as.get(i), bs.get(i))) {
                return false;
            }
        }
        return true;
    }

    /** {@code Eco_Kernel_FNV_hash : a -> Int} ({@code eco_hash_value}): in [1, 2^32). */
    public static long hash(Object value) {
        return ValueHash.hash(value);
    }

    /**
     * {@code Eco_Kernel_FNV_hashed : a -> Hashed a}: a wrapper holding the value and its hash, computed
     * once. A Hashed of a Hashed is a wrapper around it whose hash is the inner one's (FNVExports.cpp:46-55).
     */
    public static Object hashed(Object value) {
        return new Hashed((int) ValueHash.hash(value), value);
    }

    /** {@code Eco_Kernel_FNV_hashed_Int}: the hash of the boxed Int ({@code eco_hash_i64}). */
    public static Object hashed_Int(long v) {
        return new Hashed((int) ValueHash.hashInt(v), v);
    }

    /** {@code Eco_Kernel_FNV_hashed_Float}. */
    public static Object hashed_Float(double v) {
        return new Hashed((int) ValueHash.hashFloat(v), v);
    }

    /** {@code Eco_Kernel_FNV_hashed_Char}: the low 32 bits of the code point (FNVExports.cpp:103-106). */
    public static Object hashed_Char(int c) {
        return new Hashed((int) ValueHash.hashChar(c), ElmChar.of(c));
    }

    /** {@code Eco_Kernel_FNV_value : Hashed a -> a}. */
    public static Object value(Object hashedValue) {
        return ((Hashed) hashedValue).value;
    }
}
