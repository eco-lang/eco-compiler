package eco.runtime;

/**
 * The JDK's String.indexOf(int) intrinsic (StringLatin1/StringUTF16.indexOfChar, AVX2) as the SIMD memchr,
 * on a java.lang.String copy of the haystack (cached by the caller), filtering on the needle's rarest unit
 * (a fixed ASCII rank, as the memchr crate's rare-byte heuristic) and verifying with regionEq.
 */
public final class R1Rare {
    private R1Rare() {}

    /** Lower is rarer: control/other 0, uppercase 1, punctuation 1, digit 2, lowercase/space 3. */
    static int rank(int c) {
        if (c == ' ' || (c >= 'a' && c <= 'z')) return 3;
        if (c >= '0' && c <= '9') return 2;
        if (c >= 'A' && c <= 'Z') return 1;
        if (c < 0x80) return c < 0x20 ? 0 : 1;
        return 0;
    }

    static int rareIndex(EStr nd) {
        int best = 0, br = 99;
        for (int k = nd.len - 1; k >= 0; k--) {
            int r = rank(nd.unitAt(k));
            if (r <= br) { br = r; best = k; }
        }
        return best;
    }

    public static int indexOf(EStr h, String hs, EStr nd, int from) {
        int m = nd.len, n = h.len;
        if (from > n - m) return -1;
        int r = rareIndex(nd);
        int c = nd.unitAt(r);
        int at = from + r;
        int lastAt = n - m + r;
        while (true) {
            int p = hs.indexOf(c, at);
            if (p < 0 || p > lastAt) return -1;
            int s = p - r;
            if (m == 1 || EStrs.regionEq(h, s, nd, 0, m)) return s;
            at = p + 1;
        }
    }
}
