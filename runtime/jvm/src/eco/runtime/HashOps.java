package eco.runtime;

import eco.kernel.system.FNV;
import eco.kernel.system.Hashed;
import eco.runtime.EStrs;
import eco.runtime.Empty;
import eco.runtime.HashSlot;

/**
 * The hash intrinsics' helpers (JVM phase 5 H10; research RC §4.1): what generated code calls for
 * {@code eco.hash} (kinds bool, string, hashed), {@code eco.hash.mix}, {@code eco.hash.finish},
 * {@code eco.hash.walk}, {@code eco.hashed.view} and {@code eco.hashed.value}. Not kernel symbols (no twin
 * rows). Each is a few dozen bytes of bytecode, so HotSpot inlines it at the call site.
 *
 * <p>A running state is a u32 held zero-extended in a long, as natively (an {@code i64} whose high half is
 * 0: every result is {@code & 0xFFFFFFFF}, native's {@code arith.extui}). Each step is exactly the walker's
 * step for that field ({@link ValueHash}; EcoToLLVMArith.cpp {@code valuehash} 954-1079, HashMixOpLowering
 * 1151-1208), so a chain gives the walker's number (CGEN_095).
 */
public final class HashOps {
    private HashOps() {}

    private static final long U32 = 0xFFFFFFFFL;

    // ---- eco.hash.mix (HashMixOpLowering, EcoToLLVMArith.cpp:1151-1208) -----------------------------

    /** Kind {@code marker}: {@code mix(h, marker)}. */
    public static long mixMarker(long state, int marker) {
        return ValueHash.mix((int) state, marker) & U32;
    }

    /** Kind {@code int}: {@code kInt}, then the Int's low and high halves ({@code mixPrimitive}). */
    public static long mixInt(long state, long v) {
        return ValueHash.mix64(ValueHash.mix((int) state, ValueHash.K_INT), v) & U32;
    }

    /** Kind {@code float}: {@code kFloat}, -0.0 as 0.0, the raw bits' halves (NaN not canonicalised). */
    public static long mixFloat(long state, double v) {
        return ValueHash.mixFloatValue((int) state, v) & U32;
    }

    /** Kind {@code char}: {@code kChar}, then the code point. */
    public static long mixChar(long state, int c) {
        return ValueHash.mix(ValueHash.mix((int) state, ValueHash.K_CHAR), c) & U32;
    }

    /**
     * Kind {@code bool} (an i1, 0 or 1 in an int as generated code holds it): {@code kConst}, then the True
     * (0x5) or False (0x4) word's halves.
     */
    public static long mixBool(long state, int b) {
        return ValueHash.mix64(ValueHash.mix((int) state, ValueHash.K_CONST), b != 0 ? ValueHash.WORD_TRUE : ValueHash.WORD_FALSE)
                & U32;
    }

    /**
     * Kind {@code boolword} (a Bool as {@code !eco.value}): as {@link #mixBool}, True by identity with the
     * one True object (D4: the only Bools are Boolean.TRUE and Boolean.FALSE; native compares the word with
     * True, 0x5).
     */
    public static long mixBoolWord(long state, Object v) {
        return mixBool(state, v == Boolean.TRUE ? 1 : 0);
    }

    /**
     * Kind {@code string} ({@code eco_hash_mix_string}, ValueHash.cpp:743-753): the empty String
     * ({@code Empty}) as {@code kEmpty}, any other String {@code kString} and its hash
     * ({@link ValueHash#stringHash}).
     */
    public static long mixString(long state, Object s) {
        int h = s == Empty.INSTANCE ? ValueHash.mix((int) state, ValueHash.K_EMPTY)
                : ValueHash.mix(ValueHash.mix((int) state, ValueHash.K_STRING), EStrs.hash(s));
        return h & U32;
    }


    /** Kind {@code hashed}: {@code kHashed}, then the stored hash; the value is not walked. */
    public static long mixHashed(long state, Object hashed) {
        return ValueHash.mix(ValueHash.mix((int) state, ValueHash.K_HASHED), ((Hashed) hashed).hash) & U32;
    }

    // ---- eco.hash.finish, eco.hash.walk ---------------------------------------------------------------

    /** {@code eco.hash.finish} (EcoToLLVMArith.cpp:1319-1330): fmix32 of the low half, 0 as 1. */
    public static long finish(long state) {
        return ValueHash.finish((int) state) & U32;
    }

    /**
     * {@code eco.hash.walk} ({@code eco_hash_walk}, ValueHash.cpp:755-761): the walker's {@code boxed(v,
     * depth)} from state {@code state} with {@code items} items left; the result packs the items left in
     * bits 32-63 (signed: they may be negative) and the state in bits 0-31. The walker reads no hash slot.
     */
    public static long walk(long state, long items, Object v, int depth) {
        ValueHash.Hasher w = new ValueHash.Hasher();
        w.h = (int) state;
        w.items = (int) items;
        w.boxed(v, depth);
        return ((long) w.items << 32) | (w.h & U32);
    }

    // ---- eco.hash of kinds bool, string, hashed (HashOpLowering, EcoToLLVMArith.cpp:1090-1143) --------

    /** {@code eco.hash} of kind {@code bool} (an i1 as 0 or 1): the Bool's hash, without boxing it. */
    public static long hashBool(int b) {
        return finish(mixBool(ValueHash.FNV_OFFSET & U32, b));
    }

    /** {@code eco.hash} of kind {@code string} ({@code eco_hash_string}, ValueHash.cpp:710-719). */
    public static long hashString(Object s) {
        return finish(mixString(ValueHash.FNV_OFFSET & U32, s));
    }

    /** {@code eco.hash} of kind {@code hashed}: the stored hash (HEAP_089). */
    public static long hashHashed(Object hashed) {
        return ((Hashed) hashed).hash & U32;
    }

    // ---- eco.hashed.view / eco.hashed.value -----------------------------------------------------------

    /**
     * {@code eco.hashed.view} (HEAP_091): the {@code Hash.Hashed} of the fresh hash-slotted object
     * {@code obj}, its hash read from the slot, which this fills (one walk) when empty. The JVM's Hashed is
     * a wrapper ({@link Hashed}); the object keeps its slot, so a later {@code Hash.hashed} of it
     * ({@link FNV#hashed}) or a top-level {@code FNV.hash} reads the slot instead of walking again. An
     * object without a slot (a wide layout, which has no slotted class) is wrapped after a walk.
     */
    public static Object view(Object obj) {
        if (obj instanceof HashSlot s) {
            return Hashed.ofBoxed(ValueHash.slotHash(s), obj);
        }
        return FNV.hashed(obj);
    }

    /** {@code eco.hashed.value} with an {@code !eco.value} result: the value (a primitive boxed). */
    public static Object value(Object hashed) {
        return ((Hashed) hashed).value();
    }
}
