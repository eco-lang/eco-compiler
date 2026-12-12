package eco.kernel.elm.regex;

/**
 * SRELL's {@code re_bmh<char16_t, utf_traits_core>} (elm-kernel-cpp/vendor/srell.hpp:16574-16852):
 * the Boyer-Moore-Horspool search the native engine uses instead of the NFA when the whole pattern
 * is a literal string of at least two characters (set up by {@code setup_bmhdata},
 * srell.hpp:20265-20291). The subject is random access, so the {@code random_access_iterator_tag}
 * variants are the ones ported. The skip table is indexed by the low byte of a unit, as in C++.
 */
final class Bmh {
    private final LongArray u32string;
    private final long[] bmtable = new long[257];
    /** {@code repseq_}: the pattern's units, reversed (case-sensitive search only). */
    private char[] repseq = new char[0];

    /** {@code setup} (srell.hpp:16626-16636). */
    Bmh(LongArray u32s, boolean icase) {
        u32string = new LongArray(u32s);
        if (!icase) {
            setupForCasesensitive();
        } else {
            setupForIcase();
        }
    }

    /** {@code do_casesensitivesearch} (srell.hpp:16638-16664). */
    boolean doCasesensitivesearch(Matcher.SearchState ss, char[] text) {
        int begin = ss.srchbegin;
        int end = ss.srchend;
        long offset = repseq.length - 1;
        for (; (long) (end - begin) > offset;) {
            begin += (int) offset;
            if (text[begin] == repseq[0]) {
                int re = 1;
                int tail = begin;
                for (; repseq[re] == text[--tail];) {
                    if (++re == repseq.length) {
                        return ss.setBracket0(tail, ++begin);
                    }
                }
            }
            offset = bmtable[text[begin] & 0xff];
        }
        return false;
    }

    /** {@code do_icasesearch} (srell.hpp:16695-16733). */
    boolean doIcasesearch(Matcher.SearchState ss, char[] text) {
        int begin = ss.srchbegin;
        int end = ss.srchend;
        long offset = bmtable[256];
        long entrychar = u32string.get(0);
        int curpos = begin;
        for (; (long) (end - curpos) > offset;) {
            curpos += (int) offset;
            int la = curpos;
            long txtlastchar = text[la++];
            if (txtlastchar == entrychar || CaseFolding.doCasefolding(txtlastchar) == entrychar) {
                int re = 1;
                int tail = curpos;
                for (; u32string.get(re) == CaseFolding.doCasefolding(text[--tail]);) {
                    if (++re == u32string.size()) {
                        return ss.setBracket0(tail, la);
                    }
                    if (tail == begin) {
                        break;
                    }
                }
            }
            offset = bmtable[(int) (txtlastchar & 0xff)];
        }
        return false;
    }

    /** {@code setup_for_casesensitive_} (srell.hpp:16786-16804). */
    private void setupForCasesensitive() {
        // to_codeunits casts each code point to one char16_t unit (truncating above 0xFFFF), then
        // the sequence is reversed.
        int n = u32string.size();
        repseq = new char[n];
        for (int i = 0; i < n; ++i) {
            repseq[i] = (char) u32string.get(n - 1 - i);
        }
        for (int i = 0; i < 256; ++i) {
            bmtable[i] = repseq.length;
        }
        for (int i = repseq.length - 1; i != 0; --i) {
            bmtable[repseq[i] & 0xff] = i;
        }
    }

    /** {@code setup_for_icase_} (srell.hpp:16806-16840). */
    private void setupForIcase() {
        long[] unfolded = new long[UnicodeTables.REV_MAXSET];
        long culensum = 0;
        java.util.Arrays.fill(bmtable, 0);
        u32string.reverse();
        for (int i = 1; i < u32string.size(); ++i) {
            int setnum = CaseFolding.doCaseunfolding(unfolded, u32string.get(i));
            culensum += 1; // utf_traits_core::seqlen is always 1.
            for (int j = 0; j < setnum; ++j) {
                int slot = (int) (unfolded[j] & 0xff);
                if (bmtable[slot] == 0) {
                    bmtable[slot] = culensum;
                }
            }
        }
        ++culensum;
        for (int i = 0; i < 256; ++i) {
            if (bmtable[i] == 0) {
                bmtable[i] = culensum;
            }
        }
        bmtable[256] = --culensum;
    }
}
