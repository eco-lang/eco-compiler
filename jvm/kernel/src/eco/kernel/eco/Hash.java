package eco.kernel.eco;

import eco.runtime.EStr;
import eco.runtime.EStrs;
import eco.runtime.Rt;


/**
 * eco/kernel's String hashes (eco-kernel-cpp/src/eco-kernel/Hash.{hpp,cpp}), over the UTF-16 code units of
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
}
