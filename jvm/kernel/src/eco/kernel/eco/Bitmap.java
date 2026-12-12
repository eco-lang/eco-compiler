package eco.kernel.eco;

/**
 * eco/system's Bitmap kernel (system-kernel-cpp/src/eco-system/Bitmap/BitmapExports.cpp): set-bit counts in
 * the low 32 bits of an Int, for SeqDict's trie bitmaps. Compiled code normally gets the ops
 * {@code eco.int.bitmap_index}/{@code eco.int.popcount32}; these serve the function-value uses.
 */
public final class Bitmap {
    private Bitmap() {}

    /** {@code Eco_Kernel_Bitmap_index bitmap i}: the set bits of {@code bitmap} below bit {@code i mod 32}. */
    public static long index(long bitmap, long i) {
        int mask = (1 << ((int) i & 31)) - 1;
        return Integer.bitCount((int) bitmap & mask);
    }

    /** {@code Eco_Kernel_Bitmap_popCount32 x}: the set bits of the low 32 bits of {@code x}. */
    public static long popCount32(long x) {
        return Integer.bitCount((int) x);
    }
}
