package eco.kernel.elm.regex;

/**
 * SRELL's {@code range_pairs} (elm-kernel-cpp/vendor/srell.hpp:14729-15287): a sorted list of
 * disjoint, non-adjacent code point ranges {@code [first, second]}, the representation of a
 * character class. Method names follow the C++ ones. Values are code points (at most 0x10FFFF), so
 * {@code int} holds them; the C++ {@code ui_l32} arithmetic never leaves that range here.
 */
final class RangePairs {
    int[] first = new int[8];
    int[] second = new int[8];
    int size;

    RangePairs() {}

    RangePairs(RangePairs o) {
        assign(o, 0, o.size);
    }

    int size() {
        return size;
    }

    void clear() {
        size = 0;
    }

    private void ensure(int n) {
        if (n > first.length) {
            int cap = Math.max(n, first.length * 2);
            first = java.util.Arrays.copyOf(first, cap);
            second = java.util.Arrays.copyOf(second, cap);
        }
    }

    void resize(int n) {
        ensure(n);
        size = n;
    }

    /** {@code assign(p, len)} from {@code src}'s pairs {@code [pos, pos + len)}. */
    void assign(RangePairs src, int pos, int len) {
        int[] f = java.util.Arrays.copyOfRange(src.first, pos, pos + len);
        int[] s = java.util.Arrays.copyOfRange(src.second, pos, pos + len);
        ensure(len);
        System.arraycopy(f, 0, first, 0, len);
        System.arraycopy(s, 0, second, 0, len);
        size = len;
    }

    void swap(RangePairs o) {
        int[] f = first;
        int[] s = second;
        int n = size;
        first = o.first;
        second = o.second;
        size = o.size;
        o.first = f;
        o.second = s;
        o.size = n;
    }

    /** {@code push_back} / {@code append_newpair}. */
    void pushBack(int f, int s) {
        ensure(size + 1);
        first[size] = f;
        second[size] = s;
        size++;
    }

    /** {@code append} / {@code append_newclass}: every pair of {@code o}. */
    void append(RangePairs o) {
        int n = o.size;
        ensure(size + n);
        System.arraycopy(o.first, 0, first, size, n);
        System.arraycopy(o.second, 0, second, size, n);
        size += n;
    }

    private void insertAt(int pos, int f, int s) {
        ensure(size + 1);
        System.arraycopy(first, pos, first, pos + 1, size - pos);
        System.arraycopy(second, pos, second, pos + 1, size - pos);
        first[pos] = f;
        second[pos] = s;
        size++;
    }

    /** {@code simple_array::erase(pos, len)}. */
    private void erase(int pos, int len) {
        if (pos < size) {
            int rmndr = size - pos;
            if (rmndr > len) {
                rmndr -= len;
                System.arraycopy(first, pos + len, first, pos, rmndr);
                System.arraycopy(second, pos + len, second, pos, rmndr);
                size -= len;
            } else {
                size = pos;
            }
        }
    }

    /** {@code set_solerange} (srell.hpp:14768-14772). */
    void setSolerange(int f, int s) {
        resize(1);
        first[0] = f;
        second[0] = s;
    }

    /** {@code join} (srell.hpp:14789-14880): adds {@code [rf, rs]}, merging overlapping and adjacent ranges. */
    void join(int rf, int rs) {
        int count = size;
        if (count == 0) {
            pushBack(rf, rs);
            return;
        }
        int base = 0;
        do {
            int mid = count / 2;
            int cp = base + mid;
            if (first[cp] != 0 && (Integer.compareUnsigned(rs, first[cp] - 1) < 0)) {
                count = mid;
            } else if (rf != 0 && (Integer.compareUnsigned(second[cp], rf - 1) < 0)) {
                ++mid;
                base += mid;
                count -= mid;
            } else {
                if (first[cp] > rf) {
                    first[cp] = rf;
                }
                if (second[cp] < rs) {
                    second[cp] = rs;
                }
                int lw = cp;
                if (first[cp] > 0) {
                    for (--first[cp]; lw != 0;) {
                        if (second[--lw] < first[cp]) {
                            ++lw;
                            break;
                        }
                    }
                    ++first[cp];
                } else {
                    lw = 0;
                }
                if (lw != cp) {
                    if (first[cp] > first[lw]) {
                        first[cp] = first[lw];
                    }
                    erase(lw, cp - lw);
                    cp = lw;
                }
                int rend = size;
                int rw = cp;
                if (++second[cp] > 0) {
                    for (; ++rw != rend;) {
                        if (second[cp] < first[rw]) {
                            break;
                        }
                    }
                    --rw;
                } else {
                    rw = rend - 1;
                }
                --second[cp];
                if (rw != cp) {
                    if (second[rw] < second[cp]) {
                        second[rw] = second[cp];
                    }
                    first[rw] = first[cp];
                    erase(cp, rw - cp);
                }
                return;
            }
        } while (count != 0);
        insertAt(base, rf, rs);
    }

    /** {@code merge} (srell.hpp:14882-14892). */
    void merge(RangePairs right) {
        for (int i = 0; i < right.size; ++i) {
            join(right.first[i], right.second[i]);
        }
    }

    /** {@code same} (srell.hpp:14894-14904): whether pairs {@code [pos, pos + count)} equal {@code right}. */
    boolean same(int pos, int count, RangePairs right) {
        if (count != right.size) {
            return false;
        }
        for (int i = 0; i < count; ++i, ++pos) {
            if (first[pos] != right.first[i] || second[pos] != right.second[i]) {
                return false;
            }
        }
        return true;
    }

    /** {@code relationship} (srell.hpp:14906-14924): 0 same, 1 overlapped, 2 exclusive. */
    int relationship(RangePairs right) {
        if (size == right.size) {
            boolean differ = false;
            for (int i = 0; i < size; ++i) {
                if (first[i] != right.first[i] || second[i] != right.second[i]) {
                    if (i == 0) {
                        differ = true;
                        break;
                    }
                    return 1;
                }
            }
            if (!differ) {
                return 0;
            }
        }
        return isOverlap(right) ? 1 : 2;
    }

    /** {@code negation} (srell.hpp:14926-14957): the complement within [0, 0x10FFFF]. */
    void negation() {
        int begin = 0;
        int wpos = 0;
        for (int rpos = 0; rpos < size; ++rpos) {
            int rf = first[rpos];
            int nextbegin = second[rpos] + 1;
            if (begin < rf) {
                second[wpos] = rf - 1;
                first[wpos] = begin;
                ++wpos;
            }
            begin = nextbegin;
        }
        if (begin <= 0x10FFFF) {
            if (wpos >= size) {
                resize(wpos + 1);
            }
            first[wpos] = begin;
            second[wpos] = 0x10FFFF;
            // The C++ keeps the size when wpos < size here (srell.hpp:14950-14953).
        } else {
            size = wpos;
        }
    }

    /** {@code is_overlap} (srell.hpp:14959-14975). */
    boolean isOverlap(RangePairs right) {
        for (int i = 0; i < size; ++i) {
            for (int j = 0; j < right.size; ++j) {
                if (right.first[j] <= second[i] && first[i] <= right.second[j]) {
                    return true;
                }
            }
        }
        return false;
    }

    /** {@code load_from_memory} (srell.hpp:14977-14981): joins {@code n} pairs from {@code array}. */
    void loadFromMemory(int[] array, int at, int n) {
        for (; n != 0; --n, at += 2) {
            join(array[at], array[at + 1]);
        }
    }

    /** {@code make_caseunfoldedcharset} (srell.hpp:14983-15004): adds every case variant. */
    void makeCaseunfoldedcharset() {
        long[] table = new long[UnicodeTables.REV_MAXSET];
        RangePairs newranges = new RangePairs();
        for (int i = 0; i < size; ++i) {
            int rf = first[i];
            int rs = second[i];
            for (int ucp = rf; ucp <= rs && ucp <= UnicodeTables.REV_MAX; ++ucp) {
                int setnum = CaseFolding.doCaseunfolding(table, ucp);
                for (int j = 0; j < setnum; ++j) {
                    if (table[j] != ucp) {
                        newranges.join((int) table[j], (int) table[j]);
                    }
                }
            }
        }
        merge(newranges);
    }

    /**
     * {@code consists_of_one_character} (srell.hpp:15051-15092): the code point when the class is
     * one code point; its folded form ORed with {@code masks::cfolded} when it is exactly one
     * case-unfolding set; otherwise {@code invalid_u32value}.
     */
    long consistsOfOneCharacter() {
        if (size == 1 && first[0] == second[0]) {
            return first[0];
        }
        if (size != 0) {
            int[] found = new int[UnicodeTables.REV_MAXSET];
            long[] uf = new long[UnicodeTables.REV_MAXSET];
            int setnum = CaseFolding.doCaseunfolding(uf, first[0]);
            for (int i = 0; i < size; ++i) {
                int crf = first[i];
                int crs = second[i];
                for (int ucp = crf;; ++ucp) {
                    for (int j = 0;; ++j) {
                        if (j == setnum) {
                            return CaseFolding.INVALID;
                        }
                        if (ucp == uf[j]) {
                            found[j] = 1;
                            break;
                        }
                    }
                    if (ucp == crs) {
                        break;
                    }
                }
            }
            for (int i = 0; i < setnum; ++i) {
                if (found[i] == 0) {
                    return CaseFolding.INVALID;
                }
            }
            return uf[0] | Consts.CFOLDED;
        }
        return CaseFolding.INVALID;
    }

    /**
     * {@code split_ranges} (srell.hpp:15094-15152): removes from this class what it shares with
     * {@code rightranges} and puts the shared part in {@code removed}.
     */
    void splitRanges(RangePairs removed, RangePairs rightranges) {
        int prevolj = 0;
        removed.clear();
        int i = 0;
        outer:
        for (;;) {
            if (i >= size) {
                break;
            }
            for (int j = prevolj; j < rightranges.size; ++j) {
                int r1 = rightranges.first[j];
                int r2 = rightranges.second[j];
                if (second[i] < r1) {
                    break;
                }
                if (first[i] <= r2) {
                    prevolj = j;
                    if (first[i] < r1) {
                        if (r2 < second[i]) {
                            removed.join(r1, r2);
                            int nf = r2 + 1;
                            int ns = second[i];
                            second[i] = r1 - 1;
                            insertAt(i + 1, nf, ns);
                        } else {
                            removed.join(r1, second[i]);
                            second[i] = r1 - 1;
                        }
                    } else if (r2 < second[i]) {
                        removed.join(first[i], r2);
                        first[i] = r2 + 1;
                    } else {
                        removed.join(first[i], second[i]);
                        erase(i, 1);
                        continue outer;
                    }
                }
            }
            ++i;
        }
    }

    /** {@code is_included(pos, count, c)} (srell.hpp:15168-15192): binary search of pairs {@code [pos, pos+count)}. */
    boolean isIncluded(int pos, int count, long c) {
        int base = pos;
        while (count != 0) {
            int mid = count >>> 1;
            int rp = base + mid;
            if (c <= second[rp]) {
                if (c >= first[rp]) {
                    return true;
                }
                count = mid;
            } else {
                ++mid;
                count -= mid;
                base += mid;
            }
        }
        return false;
    }

    /**
     * {@code num_codeunits<utf_traits_core<char16_t>>} (srell.hpp:15231-15258): the number of
     * distinct first code units of the class's code points; one unit per code point up to 0xFFFF.
     */
    long numCodeunits() {
        long prev2 = CaseFolding.INVALID;
        long num = 0;
        final long maxcp = 0xFFFF;
        for (int no = 0; no < size; ++no) {
            long crf = first[no];
            long crs = second[no];
            for (long f = crf; f <= maxcp;) {
                long nlc = maxcp + 1;
                long s = crs < nlc ? crs : (nlc - 1);
                long cu1 = f;
                long cu2 = s;
                num += cu2 - cu1 + (prev2 == cu1 ? 0 : 1);
                prev2 = cu2;
                if (s == crs) {
                    break;
                }
                f = s + 1;
            }
        }
        return num & 0xFFFFFFFFL;
    }
}
