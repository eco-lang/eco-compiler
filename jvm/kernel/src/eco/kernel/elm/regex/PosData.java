package eco.kernel.elm.regex;

/**
 * SRELL's {@code posdata_holder} (elm-kernel-cpp/vendor/srell.hpp:16864-17198): a character class
 * that may also hold strings, as the {@code v} mode's class set operations and properties of
 * strings make. {@code ranges} holds the single code points; {@code seqs} the strings grouped by
 * length, delimited by {@code indices} ({@code indices[n]..indices[n-1]} is the block of length-n
 * strings; {@code indices[0] != indices[1]} means the empty string is a member).
 */
final class PosData {
    LongArray indices = new LongArray();
    LongArray seqs = new LongArray();
    RangePairs ranges = new RangePairs();
    long lengthFirst = 1;
    long lengthSecond = 1;

    void clear() {
        indices.clear();
        seqs.clear();
        ranges.clear();
        lengthFirst = 1;
        lengthSecond = 1;
    }

    boolean hasEmpty() {
        return indices.size() >= 2 && indices.get(0) != indices.get(1);
    }

    boolean hasData() {
        return ranges.size() > 0 || indices.size() > 0;
    }

    boolean mayContainStrings() {
        return indices.size() > 0;
    }

    void swap(PosData r) {
        indices.swap(r.indices);
        seqs.swap(r.seqs);
        ranges.swap(r.ranges);
        long f = lengthFirst;
        long s = lengthSecond;
        lengthFirst = r.lengthFirst;
        lengthSecond = r.lengthSecond;
        r.lengthFirst = f;
        r.lengthSecond = s;
    }

    /** {@code do_union} (srell.hpp:16902-16940). */
    void doUnion(PosData right) {
        LongArray curseq = new LongArray();
        ranges.merge(right.ranges);
        if (right.hasEmpty() && !hasEmpty()) {
            registerEmptystring();
        }
        for (int seqlen = 2; seqlen < right.indices.size(); ++seqlen) {
            long end = right.indices.get(seqlen - 1);
            long begin = right.indices.get(seqlen);
            if (begin != end) {
                ensureLength(seqlen);
                curseq.resize(seqlen);
                for (; begin < end;) {
                    long inspos = findSeq(right.seqs, (int) begin, seqlen);
                    if (inspos == indices.get(seqlen - 1)) {
                        for (int i = 0; i < seqlen; ++i, ++begin) {
                            curseq.set(i, right.seqs.get((int) begin));
                        }
                        seqs.insert((int) inspos, curseq);
                        for (int i = 0; i < seqlen; ++i) {
                            indices.set(i, indices.get(i) + seqlen);
                        }
                    } else {
                        begin += seqlen;
                    }
                }
            }
        }
        checkLengths();
    }

    /** {@code do_subtract} (srell.hpp:16942-16979). */
    void doSubtract(PosData right) {
        int maxlen = Math.min(indices.size(), right.indices.size());
        {
            RangePairs removed = new RangePairs();
            ranges.splitRanges(removed, right.ranges);
        }
        if (right.hasEmpty() && hasEmpty()) {
            unregisterEmptystring();
        }
        for (int seqlen = 2; seqlen < maxlen; ++seqlen) {
            long end = right.indices.get(seqlen - 1);
            long begin = right.indices.get(seqlen);
            if (begin != end) {
                for (; begin < end;) {
                    long delpos = findSeq(right.seqs, (int) begin, seqlen);
                    if (delpos < indices.get(seqlen - 1)) {
                        seqs.erase((int) delpos, seqlen);
                        for (int i = 0; i < seqlen; ++i) {
                            indices.set(i, indices.get(i) - seqlen);
                        }
                    } else {
                        begin += seqlen;
                    }
                }
            }
        }
        checkLengths();
    }

    /** {@code do_and} (srell.hpp:16981-17032). */
    void doAnd(PosData right) {
        int maxlen = Math.min(indices.size(), right.indices.size());
        PosData newpos = new PosData();
        LongArray curseq = new LongArray();
        ranges.splitRanges(newpos.ranges, right.ranges);
        ranges.swap(newpos.ranges);
        if (hasEmpty() && right.hasEmpty()) {
            newpos.registerEmptystring();
        } else if (mayContainStrings() || right.mayContainStrings()) {
            ensureLength(1);
        }
        for (int seqlen = 2; seqlen < maxlen; ++seqlen) {
            long end = right.indices.get(seqlen - 1);
            long begin = right.indices.get(seqlen);
            if (begin != end) {
                long myend = indices.get(seqlen - 1);
                curseq.resize(seqlen);
                for (; begin < end; begin += seqlen) {
                    long srcpos = findSeq(right.seqs, (int) begin, seqlen);
                    if (srcpos < myend) {
                        newpos.ensureLength(seqlen);
                        long inspos = newpos.findSeq(right.seqs, (int) begin, seqlen);
                        if (inspos == newpos.indices.get(seqlen - 1)) {
                            for (int i = 0; i < seqlen; ++i) {
                                curseq.set(i, right.seqs.get((int) begin + i));
                            }
                            newpos.seqs.insert((int) inspos, curseq);
                            for (int i = 0; i < seqlen; ++i) {
                                newpos.indices.set(i, newpos.indices.get(i) + seqlen);
                            }
                        }
                    }
                }
            }
        }
        indices.swap(newpos.indices);
        seqs.swap(newpos.seqs);
        checkLengths();
    }

    /**
     * {@code split_seqs_and_ranges} (srell.hpp:17034-17112): fills this from {@code inseqs}, a list
     * of entries [length+1, code points...] (length 1 means a range pair, 2 one code point or the
     * empty string).
     */
    void splitSeqsAndRanges(LongArray inseqs, boolean icase, boolean back) {
        int max = inseqs.size();
        LongArray curseq = new LongArray();
        clear();
        for (int indx = 0; indx < max;) {
            long elen = inseqs.get(indx++);
            if (elen == 1) {
                ranges.join((int) inseqs.get(indx), (int) inseqs.get(indx + 1));
                indx += 2;
            } else if (elen == 2) {
                long ucpval = inseqs.get(indx++);
                if (ucpval != Consts.CCSTR_EMPTY) {
                    ranges.join((int) ucpval, (int) ucpval);
                } else {
                    registerEmptystring();
                }
            } else if (elen >= 3) {
                int seqlen = (int) elen - 1;
                ensureLength(seqlen);
                long inspos = indices.get(seqlen - 1);
                curseq.resize(seqlen);
                if (!back) {
                    for (int j = 0; j < seqlen; ++j, ++indx) {
                        curseq.set(j, inseqs.get(indx));
                    }
                } else {
                    for (int j = seqlen; j != 0; ++indx) {
                        curseq.set(--j, inseqs.get(indx));
                    }
                }
                if (icase) {
                    for (int i = 0; i < curseq.size(); ++i) {
                        long cf = CaseFolding.tryCasefolding(curseq.get(i));
                        if (cf != Consts.INVALID_U32VALUE) {
                            curseq.set(i, cf | Consts.CFOLDED);
                        }
                    }
                }
                for (long i = indices.get(seqlen);; i += seqlen) {
                    if (i == inspos) {
                        seqs.insert((int) inspos, curseq);
                        for (int j = 0; j < seqlen; ++j) {
                            indices.set(j, indices.get(j) + seqlen);
                        }
                        break;
                    }
                    if (isSameseq(seqs, (int) i, curseq, 0, seqlen)) {
                        break;
                    }
                }
            }
            // elen == 0: padding.
        }
        if (icase) {
            ranges.makeCaseunfoldedcharset();
        }
        checkLengths();
    }

    private void registerEmptystring() {
        if (indices.size() < 2) {
            indices.resize(2);
            indices.set(1, 0);
            indices.set(0, 1);
        } else if (indices.get(0) == indices.get(1)) {
            indices.set(0, indices.get(0) + 1);
        }
        lengthFirst = 0;
    }

    private void unregisterEmptystring() {
        if (indices.size() >= 2 && indices.get(0) != indices.get(1)) {
            indices.set(0, indices.get(1));
        }
    }

    private void ensureLength(int seqlen) {
        int curlen = indices.size();
        if (seqlen >= curlen) {
            indices.resize(seqlen + 1);
            for (; curlen <= seqlen; ++curlen) {
                indices.set(curlen, 0);
            }
        }
    }

    /** {@code find_seq} (srell.hpp:17149-17159), the sequence read from {@code src} at {@code at}. */
    long findSeq(LongArray src, int at, int seqlen) {
        long end = indices.get(seqlen - 1);
        for (long begin = indices.get(seqlen); begin < end; begin += seqlen) {
            if (isSameseq(src, at, seqs, (int) begin, seqlen)) {
                return begin;
            }
        }
        return end;
    }

    private void checkLengths() {
        lengthFirst = Consts.MAX_U32VALUE;
        lengthSecond = 0;
        for (int i = 2; i < indices.size(); ++i) {
            if (indices.get(i) != indices.get(i - 1)) {
                if (lengthFirst > i) {
                    lengthFirst = i;
                }
                if (lengthSecond < i) {
                    lengthSecond = i;
                }
            }
        }
        if (ranges.size() != 0) {
            if (lengthFirst > 1) {
                lengthFirst = 1;
            }
            if (lengthSecond < 1) {
                lengthSecond = 1;
            }
        }
        if (hasEmpty()) {
            lengthFirst = 0;
        }
        if (lengthSecond == 0) {
            lengthFirst = 0;
        }
    }

    private static boolean isSameseq(LongArray s1, int a1, LongArray s2, int a2, int len) {
        for (int i = 0; i < len; ++i) {
            if (s1.get(a1 + i) != s2.get(a2 + i)) {
                return false;
            }
        }
        return true;
    }

}
