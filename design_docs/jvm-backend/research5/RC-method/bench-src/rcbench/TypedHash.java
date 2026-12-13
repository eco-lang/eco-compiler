package rcbench;

import eco.kernel.eco.Hashed;
import eco.runtime.Custom;
import eco.runtime.Empty;

/**
 * Prototype of the typed hash helpers a JVM lowering of eco.hash / eco.hash.mix / eco.hash.finish would
 * call (RC-hashing.md section 4). Every method is small (well under the 325-byte inline limit) and
 * allocation-free. Numbers are value-hash.md definition v6 (runtime/src/allocator/ValueHash.cpp).
 */
public final class TypedHash {
    private TypedHash() {}

    static final int OFFSET = 0x811C9DC5, PRIME = 16777619;
    static final int K_INT = 1, K_FLOAT = 2, K_CHAR = 3, K_STRING = 4, K_EMPTY = 5, K_CONST = 6, K_HASHED = 18;

    // ---- the chain steps (eco.hash.mix), state as int ----
    public static int mix(int h, int x) { return (h ^ x) * PRIME; }

    public static int mixMarker(int h, int marker) { return (h ^ marker) * PRIME; }

    public static int mixInt(int h, long v) {
        h = (h ^ K_INT) * PRIME;
        h = (h ^ (int) v) * PRIME;
        return (h ^ (int) (v >>> 32)) * PRIME;
    }

    public static int mixFloat(int h, double f) {
        if (f == 0.0) {
            f = 0.0;
        }
        long bits = Double.doubleToRawLongBits(f);
        h = (h ^ K_FLOAT) * PRIME;
        h = (h ^ (int) bits) * PRIME;
        return (h ^ (int) (bits >>> 32)) * PRIME;
    }

    public static int mixChar(int h, int c) {
        h = (h ^ K_CHAR) * PRIME;
        return (h ^ c) * PRIME;
    }

    /** kind bool / boolword: the constant word 0x5 / 0x4, kConst then its two halves. */
    public static int mixBool(int h, boolean b) {
        h = (h ^ K_CONST) * PRIME;
        h = (h ^ (b ? 5 : 4)) * PRIME;
        return (h ^ 0) * PRIME;
    }

    /** kind string over java.lang.String (today's representation): Empty is "". */
    public static int mixString(int h, Object s) {
        if (s instanceof String str && !str.isEmpty()) {
            h = (h ^ K_STRING) * PRIME;
            return (h ^ Crc.stringHash(str)) * PRIME;
        }
        return (h ^ K_EMPTY) * PRIME; // Empty.INSTANCE
    }

    /** kind hashed: kHashed then the stored hash. */
    public static int mixHashed(int h, Object hashed) {
        h = (h ^ K_HASHED) * PRIME;
        return (h ^ ((Hashed) hashed).hash) * PRIME;
    }

    /** eco.hash.finish: fmix32, 0 -> 1, zero-extended. */
    public static long finish(int h) {
        h ^= h >>> 16;
        h *= 0x85ebca6b;
        h ^= h >>> 13;
        h *= 0xc2b2ae35;
        h ^= h >>> 16;
        return (h == 0 ? 1 : h) & 0xFFFFFFFFL;
    }

    // ---- whole-value eco.hash of a primitive kind ----
    public static long hashInt(long v) { return finish(mixInt(OFFSET, v)); }

    public static long hashString(Object s) { return finish(mixString(OFFSET, s)); }

    // ---- a Custom with a hash slot (the JVM analogue of HEAP_090) ----
    /** A node whose class carries an int slot; 0 = not computed (the walker never returns 0). */
    public interface Slotted {
        int slot();

        void fill(int h);
    }

    /** Hash.hashed of a slotted object: read (or fill once) its slot and wrap it; no walk after the first. */
    public static long slotHash(Custom c) {
        Slotted s = (Slotted) c;
        int h = s.slot();
        if (h == 0) {
            h = (int) eco.kernel.eco.ValueHash.hash(c);
            s.fill(h);
        }
        return h & 0xFFFFFFFFL;
    }

    static Object empty() { return Empty.INSTANCE; }
}
