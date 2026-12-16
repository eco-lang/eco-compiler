package eco.runtime;

import java.nio.charset.StandardCharsets;

/**
 * String search through a cached {@code java.lang.String} copy ("view") of a long haystack (JVM
 * phase 6, decision K3; design_docs/jvm-backend/strings-bytes-lists.md §1 "Search views"; JVM_STR_010).
 *
 * <p>Native filters 64 positions a step on the needle's first and last units with AVX2
 * (StringOps.hpp:906-990, StringOps.cpp:1773-1860). Plain Java has no such filter: C2 widens bytes
 * to int lanes. The one memchr a JDK program reaches without a launch flag is HotSpot's
 * {@code indexOfChar} intrinsic behind {@code String.indexOf(int, int)}, and it needs a
 * {@code java.lang.String}. So a haystack of {@link #VIEW_MIN} to {@link #VIEW_MAX} units that is
 * searched again gets a copy of its units as a {@code String} (Latin-1 from the byte form, from the
 * {@code char[]} otherwise), cached in {@link EStr#view}, and the search finds candidates for the
 * needle's rarest unit ({@link #unitRank}) with the intrinsic and verifies each with
 * {@link EStrs#regionEq}.
 *
 * <p>The view is a cache, never an Elm value (JVM_STR_001): it lives exactly as long as its
 * {@code EStr} (a rope's lives on the rope's cached flat copy), so nothing global retains it. The
 * field is written racily and benignly ({@code String} is immutable and safely published), so a
 * kernel searching on another thread is safe. A copy is made only at a search from position 0
 * of an {@code EStr} already searched once ({@link #SEEN}): a whole second search, as native's M1
 * caches a haystack on its second search (StringOps.cpp:952-1004), and not the second step of one
 * {@code String.indexes} or {@code String.split} walk.
 */
final class EStrView {
    private EStrView() {}

    /** Haystacks shorter than this many units are never viewed (the block filter wins there). */
    static final int VIEW_MIN = 4096;
    /** Haystacks longer than this many units are never viewed (bounds the copy and its memory). */
    static final int VIEW_MAX = 8 << 20;
    /**
     * False candidates allowed per search, beyond one per 64 units scanned, before the rest of the
     * search goes to the block filter ({@link EStrs#search}): the rarest unit is frequent here.
     */
    static final int VIEW_FALSE_MAX = 64;

    /** {@link EStr#view} of a haystack searched once and not yet copied (compared by identity). */
    static final String SEEN = new String(new char[0]);

    /**
     * {@link EStrs#indexOf} for a haystack {@code h} of at least {@link #VIEW_MIN} units and a needle
     * {@code nd} of {@code m >= 1} units, {@code 0 <= from <= length(h) - m}.
     */
    static int indexOf(EStr h, EStr nd, int m, int from) {
        String v = h.view;
        if (v == null || v == SEEN) {
            v = admit(h, v, from);
            if (v == null) {
                return EStrs.search(h, nd, m, from);
            }
        }
        return search(h, v, nd, m, from);
    }

    /** The view to search {@code h} with now ({@code v} is its current field), or null. */
    private static String admit(EStr h, String v, int from) {
        int n = h.len;
        if (n > VIEW_MAX) {
            return null;
        }
        if (v == null) {
            h.view = SEEN;
            return null;
        }
        if (from != 0) {
            return null;
        }
        String c = h.a != null
                ? new String(h.a, h.off, n, StandardCharsets.ISO_8859_1)
                : new String(h.w, h.off, n);
        h.view = c;
        return c;
    }

    /**
     * Lower is rarer in text (the fixed rank of research6/R1 §5, as the {@code memchr} crate's
     * rare-byte heuristic): controls (DEL included) and non-ASCII 0, other ASCII 1, digits 2, space and lower-case
     * letters 3.
     */
    static int unitRank(int c) {
        if (c == ' ' || (c >= 'a' && c <= 'z')) {
            return 3;
        }
        if (c >= '0' && c <= '9') {
            return 2;
        }
        return c >= 0x20 && c < 0x7F ? 1 : 0;
    }

    /** The index of the needle's rarest unit by {@link #unitRank}, the earliest of equal rank. */
    static int rarest(EStr nd, int m) {
        int r = 0;
        int best = unitRank(nd.unitAt(0));
        for (int k = 1; k < m && best > 0; k++) {
            int rk = unitRank(nd.unitAt(k));
            if (rk < best) {
                best = rk;
                r = k;
            }
        }
        return r;
    }

    /** The search of {@code nd} in {@code h} through its view {@code v}. */
    private static int search(EStr h, String v, EStr nd, int m, int from) {
        int r = rarest(nd, m);
        int c = nd.unitAt(r);
        int at = from + r;
        int lastAt = h.len - m + r;
        int falses = 0;
        while (true) {
            int p = v.indexOf(c, at);
            if (p < 0 || p > lastAt) {
                return -1;
            }
            int st = p - r;
            if (m == 1 || EStrs.regionEq(h, st, nd, 0, m)) {
                return st;
            }
            at = p + 1;
            if (++falses > VIEW_FALSE_MAX + ((at - from) >>> 6)) {
                return st + 1 > h.len - m ? -1 : EStrs.search(h, nd, m, st + 1);
            }
        }
    }
}
