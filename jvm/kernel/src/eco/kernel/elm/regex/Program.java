package eco.kernel.elm.regex;

/**
 * A compiled pattern as the matcher reads it: the NFA states after SRELL's {@code finalise}
 * (elm-kernel-cpp/vendor/srell.hpp:19808-19850), flattened into arrays. {@code n1}/{@code n2} are
 * the absolute indexes of {@code next_state1}/{@code next_state2}, -1 for NULL. For a class,
 * {@code ^}, {@code $} or {@code \b} state, {@code charNum} is the class number (the C++ stores the
 * class's position in the quantifier instead). Immutable once built, so one Program serves every
 * match of its pattern.
 */
public final class Program {
    final int[] type;
    final int[] charNum;
    final long[] atleast;
    final long[] atmost;
    final long[] isGreedy;
    final long[] flags;
    final int[] n1;
    final int[] n2;

    final RangePairs classRanges;
    final int[] classFirst;
    final int[] classLen;

    final boolean[] firstcharClassBs;
    final int numberOfBrackets;
    final int numberOfCounters;
    final int numberOfRepeats;
    final long soflags;
    final Bmh bmdata;
    final long limitCounter = Consts.LCOUNTER_DEFNUM;

    /**
     * {@code finalise}. With {@code hasFcc} the C++ also stores the first-character class's
     * Eytzinger position in state 0's quantifier, which only a multi-unit encoding reads; the
     * first-character test here is {@link #firstcharClassBs}.
     */
    Program(Compiler c, boolean hasFcc) {
        StateArray s = c.nfaStates;
        int n = s.size();
        type = new int[n];
        charNum = new int[n];
        atleast = new long[n];
        atmost = new long[n];
        isGreedy = new long[n];
        flags = new long[n];
        n1 = new int[n];
        n2 = new int[n];
        for (int pos = 0; pos < n; ++pos) {
            State st = s.get(pos);
            type[pos] = st.type;
            charNum[pos] = (int) st.charNum;
            atleast[pos] = st.atleast;
            atmost[pos] = st.atmost;
            isGreedy[pos] = st.isGreedy;
            flags[pos] = st.flags;
            if (st.next1 != 0 || st.type == Consts.ST_CHARACTER || st.type == Consts.ST_CHARACTER_CLASS) {
                n1[pos] = pos + st.next1;
            } else {
                n1[pos] = -1;
            }
            n2[pos] = st.next2 != 0 ? pos + st.next2 : -1;
            if (st.type == Consts.ST_CHARACTER && (st.flags & Consts.SF_ICASE) != 0) {
                type[pos] = Consts.ST_CHARACTERI;
            }
        }
        CharacterClass cc = c.characterClass;
        classRanges = cc.charClass;
        classFirst = java.util.Arrays.copyOf(cc.posFirst, cc.posSize);
        classLen = java.util.Arrays.copyOf(cc.posSecond, cc.posSize);
        firstcharClassBs = c.firstcharClassBs;
        numberOfBrackets = (int) c.numberOfBrackets;
        numberOfCounters = (int) c.numberOfCounters;
        numberOfRepeats = (int) c.numberOfRepeats;
        soflags = c.soflags;
        bmdata = c.bmdata;
    }

    /** {@code is_ricase} (srell.hpp:17611-17614). */
    boolean isRicase() {
        return type.length != 0 && flags[0] != 0;
    }

    /** {@code character_class.is_included(pos, len, c)} for the class of state {@code st}. */
    boolean classIncludes(int st, long c) {
        int no = charNum[st];
        return classRanges.isIncluded(classFirst[no], classLen[no], c);
    }
}
