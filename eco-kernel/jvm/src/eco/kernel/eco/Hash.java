package eco.kernel.eco;

import eco.runtime.EStr;
import eco.runtime.EStrs;
import eco.runtime.Rt;
import eco.kernel.elm.bytes.ElmBytes;


/**
 * eco/kernel's String hashes (eco-kernel/src/eco-kernel/Hash.{hpp,cpp}), over the UTF-16 code units of
 * the String, as natively ({@code StringOps::charAt}; a UTF-8 form's bytes are its units, which is what
 * {@code String.charAt} gives for an ASCII String too). Bit-exact: the compiler keys caches and hash maps on
 * them (Builder/File.elm, Data.HashMap).
 */
public final class Hash {
    private Hash() {}

    /** The narrow hash's modulus, 2^26 (Hash.cpp {@code kBase}). */
    private static final long BASE = 67108864L;

    /**
     * {@code Eco_Kernel_Hash_stringWithSeed seed str}: {@code h0 = seed mod 2^26} (never negative),
     * {@code h = (h * 33 + (c mod 2^26) + 7) mod 2^26} per unit; in [0, 2^26). Empty hashes to h0.
     */
    public static long stringWithSeed(long seed, Object str) {
        long h = ((seed % BASE) + BASE) % BASE;
        Object s = Rt.estr(str);
        if (s instanceof EStr e) {
            return runWithSeed(h, e);
        }
        // Empty has no runs; a rope is read run by run, without flattening.
        EStrs.Segments it = new EStrs.Segments(s);
        for (EStr e; (e = it.next()) != null;) {
            h = runWithSeed(h, e);
        }
        return h;
    }

    private static long runWithSeed(long h, EStr e) {
        for (int i = 0, n = e.length(); i < n; i++) {
            h = (h * 33 + (e.unitAt(i) % BASE) + 7) % BASE;
        }
        return h;
    }

    /**
     * {@code Eco_Kernel_Hash_string64 seed str}: 64-bit FNV-1a over the units from
     * {@code 0xcbf29ce484222325 ^ seed}, prime 1099511628211, as a signed Int.
     */
    public static long string64(long seed, Object str) {
        return EStrs.fnv1a64(0xcbf29ce484222325L ^ seed, Rt.estr(str));
    }

    /**
     * {@code Eco_Kernel_Hash_bytes128 bytes}: MurmurHash3_x86_128 with seed 0 over the bytes, as 32
     * lowercase hex digits (lanes h1..h4, 8 digits each), as Hash.cpp {@code bytes128Hex} computes it.
     */
    public static Object bytes128(Object bytes) {
        return Rt.fromJavaString(bytes128Hex(ElmBytes.toByteArray(bytes)));
    }

    /**
     * {@code Eco_Kernel_Hash_executableHash}: the empty String. The JVM host has no executable to hash,
     * so the incremental front end's fragment cache is off there, as on the JS host.
     */
    public static Object executableHash() {
        return Rt.fromJavaString("");
    }

    static String bytes128Hex(byte[] d) {
        final int c1 = 0x239b961b, c2 = 0xab0e9789, c3 = 0x38b34ae5, c4 = 0xa1e38b93;
        int h1 = 0, h2 = 0, h3 = 0, h4 = 0;
        int len = d.length;
        int nblocks = len / 16;
        for (int i = 0; i < nblocks; i++) {
            int o = i * 16;
            int k1 = le32(d, o), k2 = le32(d, o + 4), k3 = le32(d, o + 8), k4 = le32(d, o + 12);
            k1 *= c1; k1 = Integer.rotateLeft(k1, 15); k1 *= c2; h1 ^= k1;
            h1 = Integer.rotateLeft(h1, 19); h1 += h2; h1 = h1 * 5 + 0x561ccd1b;
            k2 *= c2; k2 = Integer.rotateLeft(k2, 16); k2 *= c3; h2 ^= k2;
            h2 = Integer.rotateLeft(h2, 17); h2 += h3; h2 = h2 * 5 + 0x0bcaa747;
            k3 *= c3; k3 = Integer.rotateLeft(k3, 17); k3 *= c4; h3 ^= k3;
            h3 = Integer.rotateLeft(h3, 15); h3 += h4; h3 = h3 * 5 + 0x96cd1c35;
            k4 *= c4; k4 = Integer.rotateLeft(k4, 18); k4 *= c1; h4 ^= k4;
            h4 = Integer.rotateLeft(h4, 13); h4 += h1; h4 = h4 * 5 + 0x32ac3b17;
        }
        int t = nblocks * 16;
        int rest = len & 15;
        int[] k = new int[4];
        for (int j = 0; j < rest; j++) {
            k[j / 4] ^= (d[t + j] & 0xFF) << (8 * (j % 4));
        }
        if (rest > 12) { int x = k[3] * c4; x = Integer.rotateLeft(x, 18); x *= c1; h4 ^= x; }
        if (rest > 8) { int x = k[2] * c3; x = Integer.rotateLeft(x, 17); x *= c4; h3 ^= x; }
        if (rest > 4) { int x = k[1] * c2; x = Integer.rotateLeft(x, 16); x *= c3; h2 ^= x; }
        if (rest > 0) { int x = k[0] * c1; x = Integer.rotateLeft(x, 15); x *= c2; h1 ^= x; }
        h1 ^= len; h2 ^= len; h3 ^= len; h4 ^= len;
        h1 += h2; h1 += h3; h1 += h4;
        h2 += h1; h3 += h1; h4 += h1;
        h1 = fmix(h1); h2 = fmix(h2); h3 = fmix(h3); h4 = fmix(h4);
        h1 += h2; h1 += h3; h1 += h4;
        h2 += h1; h3 += h1; h4 += h1;
        return String.format("%08x%08x%08x%08x", h1, h2, h3, h4);
    }

    private static int le32(byte[] d, int o) {
        return (d[o] & 0xFF) | ((d[o + 1] & 0xFF) << 8) | ((d[o + 2] & 0xFF) << 16) | ((d[o + 3] & 0xFF) << 24);
    }

    private static int fmix(int h) {
        h ^= h >>> 16;
        h *= 0x85ebca6b;
        h ^= h >>> 13;
        h *= 0xc2b2ae35;
        h ^= h >>> 16;
        return h;
    }
}
