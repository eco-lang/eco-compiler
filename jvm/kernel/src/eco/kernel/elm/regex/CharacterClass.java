package eco.kernel.elm.regex;

/**
 * SRELL's {@code re_character_class} (elm-kernel-cpp/vendor/srell.hpp:15369-15657): the compiled
 * pattern's character classes, numbered, each a slice of one flat {@link RangePairs}. Classes 0-5
 * are predefined (newline, dotall, space, digit, word, icase word). The native engine also builds
 * an Eytzinger copy of each class for its matcher ({@code create_el}); that only speeds up the
 * membership test, so the matcher here searches the sorted slice ({@code is_included}).
 */
final class CharacterClass {
    static final int NEWLINE = 0;
    static final int DOTALL = 1;
    static final int SPACE = 2;
    static final int DIGIT = 3;
    static final int WORD = 4;
    static final int ICASE_WORD = 5;
    static final int NUMBER_OF_PREDEFCLS = 6;

    final RangePairs charClass = new RangePairs();
    /** {@code char_class_pos_}: for each class, (offset, length) into {@link #charClass}. */
    int[] posFirst = new int[16];
    int[] posSecond = new int[16];
    int posSize;

    CharacterClass() {
        setupPredefinedclass();
    }

    /** {@code register_newclass} (srell.hpp:15445-15457): the number of an equal class, else a new one's. */
    long registerNewclass(RangePairs rps) {
        for (int no = 0; no < posSize; ++no) {
            if (charClass.same(posFirst[no], posSecond[no], rps)) {
                return no;
            }
        }
        appendCharclass(rps);
        return posSize - 1;
    }

    /** {@code copy_to} (srell.hpp:15459-15464). */
    void copyTo(RangePairs out, long no) {
        out.assign(charClass, posFirst[(int) no], posSecond[(int) no]);
    }

    /** {@code view} (srell.hpp:15465-15470), as a copy. */
    RangePairs view(long no) {
        RangePairs r = new RangePairs();
        copyTo(r, no);
        return r;
    }

    /** {@code is_included(class_number, c)} (srell.hpp:15419-15425). */
    boolean isIncluded(int no, long c) {
        return charClass.isIncluded(posFirst[no], posSecond[no], c);
    }

    /** {@code get_propertynumber} (srell.hpp:15506-15511). */
    long getPropertynumber(long[] pname, long[] pvalue) {
        return UnicodeProperty.lookupProperty(pname, pvalue);
    }

    /** {@code load_upranges} (srell.hpp:15513-15530). */
    boolean loadUpranges(RangePairs newranges, long pno) {
        newranges.clear();
        if (UnicodeProperty.isValidPno(pno)) {
            if (pno == UnicodeTables.BP_ASSIGNED) {
                loadUpdata(newranges, UnicodeTables.GC_UNASSIGNED);
                newranges.negation();
            } else {
                loadUpdata(newranges, pno);
            }
            return true;
        }
        return false;
    }

    boolean isPos(long pno) {
        return UnicodeProperty.isPos(pno);
    }

    /** {@code get_prawdata} (srell.hpp:15538-15557): the raw table entries of a property. */
    long[] getPrawdata(long pno) {
        if (pno != UnicodeProperty.ERROR_PROPERTY) {
            if (pno == UnicodeTables.BP_ASSIGNED) {
                pno = UnicodeTables.GC_UNASSIGNED;
            }
            int at = UnicodeProperty.rangesOffset(pno);
            int number = UnicodeProperty.numberOfRanges(pno) * 2;
            int[] t = UnicodeProperty.rangeTable();
            long[] seq = new long[number];
            for (int i = 0; i < number; ++i) {
                seq[i] = t[at + i];
            }
            return seq;
        }
        return new long[0];
    }

    private void loadUpdata(RangePairs newranges, long pno) {
        newranges.loadFromMemory(UnicodeProperty.rangeTable(), UnicodeProperty.rangesOffset(pno),
                UnicodeProperty.numberOfRanges(pno));
    }

    private void appendCharclass(RangePairs rps) {
        if (posSize == posFirst.length) {
            posFirst = java.util.Arrays.copyOf(posFirst, posSize * 2);
            posSecond = java.util.Arrays.copyOf(posSecond, posSize * 2);
        }
        posFirst[posSize] = charClass.size();
        posSecond[posSize] = rps.size();
        posSize++;
        charClass.append(rps);
    }

    /** {@code setup_predefinedclass} (srell.hpp:15606-15636). */
    private void setupPredefinedclass() {
        int[][] allranges = {
            {0x0a, 0x0a}, {0x0d, 0x0d}, {0x2028, 0x2029},
            {0x0000, 0x10ffff},
            {0x09, 0x0d}, {0x20, 0x20}, {0xa0, 0xa0}, {0x1680, 0x1680}, {0x2000, 0x200a},
            {0x2028, 0x2029}, {0x202f, 0x202f}, {0x205f, 0x205f}, {0x3000, 0x3000}, {0xfeff, 0xfeff},
            {0x30, 0x39},
            {0x41, 0x5a}, {0x5f, 0x5f}, {0x61, 0x7a},
            {0x017f, 0x017f}, {0x212a, 0x212a}
        };
        int[][] offsets = {{0, 3}, {3, 1}, {4, 10}, {14, 1}, {14, 4}, {14, 6}};
        for (int[] r : allranges) {
            charClass.pushBack(r[0], r[1]);
        }
        for (int[] o : offsets) {
            posFirst[posSize] = o[0];
            posSecond[posSize] = o[1];
            posSize++;
        }
    }
}
