package eco.kernel.elm.regex;

/**
 * SRELL's {@code unicode_case_folding} (elm-kernel-cpp/vendor/srell.hpp:4303-4382): Unicode simple
 * case folding (CaseFolding-17.0.0, statuses C and S) and its reverse, the set of code points that
 * fold to the same code point. The native engine is built without {@code SRELL_NO_UNICODE_ICASE},
 * so these are the full Unicode tables, not the ASCII-only fallback. The data is
 * {@link UnicodeTables}, decoded on first use.
 */
final class CaseFolding {
    private CaseFolding() {}

    /** {@code constants::invalid_u32value}. */
    static final long INVALID = 0xFFFFFFFFL;

    private static final class Fold {
        /** fold[cp] for cp in the BMP; above it, the sorted pairs {@link #suppFrom}/{@link #suppTo}. */
        static final char[] BMP = new char[0x10000];
        static final int[] SUPP_FROM;
        static final int[] SUPP_TO;

        static {
            for (int cp = 0; cp < 0x10000; cp++) {
                BMP[cp] = (char) cp;
            }
            int[] v = UnicodeTables.decode(UnicodeTables.foldText());
            int nSupp = 0;
            int cp = 0;
            for (int k = 0; k < v.length; k += 2) {
                cp += v[k];
                if (cp >= 0x10000) {
                    nSupp++;
                }
            }
            SUPP_FROM = new int[nSupp];
            SUPP_TO = new int[nSupp];
            cp = 0;
            int s = 0;
            for (int k = 0; k < v.length; k += 2) {
                cp += v[k];
                int to = cp + UnicodeTables.unzig(v[k + 1]);
                if (cp < 0x10000) {
                    BMP[cp] = (char) to;
                } else {
                    SUPP_FROM[s] = cp;
                    SUPP_TO[s++] = to;
                }
            }
        }
    }

    private static final class Rev {
        /** For each code point up to REV_MAX: offset into SETS, or -1 when it has no set. */
        static final int[] INDEX = new int[UnicodeTables.REV_MAX + 1];
        /** Each set as its length followed by its members, in table order (folded form first). */
        static final int[] SETS;

        static {
            java.util.Arrays.fill(INDEX, -1);
            int[] v = UnicodeTables.decode(UnicodeTables.revText());
            int[] sets = new int[v.length];
            int n = 0;
            int cp = 0;
            for (int k = 0; k < v.length;) {
                cp += v[k++];
                int len = v[k++];
                INDEX[cp] = n;
                sets[n++] = Math.min(len, UnicodeTables.REV_MAXSET);
                for (int j = 0; j < len; j++) {
                    int e = cp + UnicodeTables.unzig(v[k++]);
                    if (j < UnicodeTables.REV_MAXSET) {
                        sets[n++] = e;
                    }
                }
            }
            SETS = java.util.Arrays.copyOf(sets, n);
        }
    }

    /** {@code do_casefolding} (srell.hpp:4308-4318): the simple case folding of {@code cp}. */
    static long doCasefolding(long cp) {
        if (cp <= UnicodeTables.UCF_MAX) {
            if (cp < 0x10000) {
                return Fold.BMP[(int) cp];
            }
            int i = java.util.Arrays.binarySearch(Fold.SUPP_FROM, (int) cp);
            return i >= 0 ? Fold.SUPP_TO[i] : cp;
        }
        return cp;
    }

    /** {@code do_casefolding} for a UTF-16 unit, the matcher's hot path. */
    static int foldUnit(int unit) {
        return Fold.BMP[unit];
    }

    /**
     * {@code do_caseunfolding} (srell.hpp:4320-4346): writes into {@code out} (length at least
     * {@link UnicodeTables#REV_MAXSET}) every code point whose folding equals that of {@code cp},
     * the folded form first, and returns their number; a code point without a set gives itself.
     */
    static int doCaseunfolding(long[] out, long cp) {
        int count = 0;
        if (cp <= UnicodeTables.REV_MAX) {
            int at = Rev.INDEX[(int) cp];
            if (at >= 0) {
                int len = Rev.SETS[at];
                for (int j = 0; j < len; j++) {
                    out[count++] = Rev.SETS[at + 1 + j];
                }
            }
        }
        if (count == 0) {
            out[count++] = cp;
        }
        return count;
    }

    /**
     * {@code try_casefolding} (srell.hpp:4348-4366): the first member of {@code cp}'s set (its
     * folded form), or {@link #INVALID} when {@code cp} has no set.
     */
    static long tryCasefolding(long cp) {
        if (cp <= UnicodeTables.REV_MAX) {
            int at = Rev.INDEX[(int) cp];
            return at >= 0 ? Rev.SETS[at + 1] : INVALID;
        }
        return INVALID;
    }
}
