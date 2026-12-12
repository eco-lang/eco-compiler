package eco.kernel.elm.regex;

/**
 * SRELL's {@code re_state} (elm-kernel-cpp/vendor/srell.hpp:15992-16112) with its
 * {@code re_quantifier} (srell.hpp:15874-15989) inline: one state of the compiled NFA. The C++
 * copies states by value; here every copy is explicit ({@link #copy}, {@link #set}), and
 * {@link StateArray} copies on every insertion. {@code next1}/{@code next2} are relative offsets
 * while compiling, as in the C++ ({@code std::ptrdiff_t}).
 */
final class State {
    int type;
    long charNum;
    // re_quantifier.
    long atleast;
    long atmost;
    long isGreedy;
    long flags;
    int next1;
    int next2;

    State() {
        reset(Consts.ST_CHARACTER, 0);
    }

    State copy() {
        State s = new State();
        s.set(this);
        return s;
    }

    void set(State o) {
        type = o.type;
        charNum = o.charNum;
        atleast = o.atleast;
        atmost = o.atmost;
        isGreedy = o.isGreedy;
        flags = o.flags;
        next1 = o.next1;
        next2 = o.next2;
    }

    /** {@code reset} (srell.hpp:16039-16047). */
    void reset(int t, long c) {
        type = t;
        charNum = c;
        next1 = 1;
        next2 = 0;
        flags = 0;
        qReset(1);
    }

    void reset(int t) {
        reset(t, 0);
    }

    void reset() {
        reset(Consts.ST_CHARACTER, 0);
    }

    // --- re_quantifier ---------------------------------------------------------------------------

    /** {@code re_quantifier::reset}. */
    void qReset(long len) {
        atleast = atmost = len;
        isGreedy = 1;
    }

    void qSet(long min, long max) {
        atleast = min;
        atmost = max;
    }

    void qSet(long min, long max, long greedy) {
        atleast = min;
        atmost = max;
        isGreedy = greedy;
    }

    void qCopy(State o) {
        atleast = o.atleast;
        atmost = o.atmost;
        isGreedy = o.isGreedy;
    }

    boolean qIsValid() {
        return atleast <= atmost;
    }

    void qSetInfinity() {
        atmost = Consts.INFINITY;
    }

    boolean qIsInfinity() {
        return atmost == Consts.INFINITY;
    }

    boolean qIsSame() {
        return atleast == atmost;
    }

    boolean qIsQuestion() {
        return atleast == 0 && atmost == 1;
    }

    boolean qIsAsterisk() {
        return atleast == 0 && atmost == Consts.INFINITY;
    }

    boolean qIsPlus() {
        return atleast == 1 && atmost == Consts.INFINITY;
    }

    boolean qIsAsteriskOrPlus() {
        return atleast <= 1 && atmost == Consts.INFINITY;
    }

    /** {@code has_simple_equivalence} (srell.hpp:15955-15958). */
    boolean qHasSimpleEquivalence() {
        return (atleast <= 1 && atmost <= 3) || (atleast == 2 && atmost <= 4) || (atleast == atmost && atmost <= 6);
    }

    /** {@code multiply} (srell.hpp:15960-15969), in 32-bit unsigned arithmetic. */
    void qMultiply(State q) {
        long newal = Consts.u32(atleast * q.atleast);
        atleast = (newal == 0 || (atleast != Consts.INFINITY && q.atleast != Consts.INFINITY && newal >= atleast))
                ? newal : Consts.INFINITY;
        long newam = Consts.u32(atmost * q.atmost);
        atmost = (newam == 0 || (atmost != Consts.INFINITY && q.atmost != Consts.INFINITY && newam >= atmost))
                ? newam : Consts.INFINITY;
    }

    /** {@code add} (srell.hpp:15971-15988), in 32-bit unsigned arithmetic. */
    void qAdd(State q) {
        if (atleast != Consts.INFINITY) {
            if (q.atleast != Consts.INFINITY && Consts.u32(atleast + q.atleast) >= atleast) {
                atleast = Consts.u32(atleast + q.atleast);
            } else {
                atleast = Consts.INFINITY;
            }
        }
        if (atmost != Consts.INFINITY) {
            if (q.atmost != Consts.INFINITY && Consts.u32(atmost + q.atmost) >= atmost) {
                atmost = Consts.u32(atmost + q.atmost);
            } else {
                atmost = Consts.INFINITY;
            }
        }
    }

    // --- re_state --------------------------------------------------------------------------------

    boolean isCharacterOrClass() {
        return type == Consts.ST_CHARACTER || type == Consts.ST_CHARACTER_CLASS;
    }

    /** {@code has_quantifier} (srell.hpp:16054-16070). */
    boolean hasQuantifier() {
        return type < Consts.ST_ZERO_WIDTH_BOUNDARY;
    }

    boolean isNcgroupOpen() {
        return type == Consts.ST_EPSILON && charNum == Consts.ET_NCGOPEN;
    }

    boolean isNcgroupOpenOrClose() {
        return type == Consts.ST_EPSILON && next2 == 0
                && (charNum == Consts.ET_NCGOPEN || charNum == Consts.ET_NCGCLOSE);
    }

    boolean isAlt() {
        return type == Consts.ST_EPSILON && next2 != 0 && charNum == Consts.ET_ALT;
    }

    boolean isAsteriskOrPlusForOnelenAtom() {
        return type == Consts.ST_EPSILON && ((next1 == 1 && next2 == 2) || (next1 == 2 && next2 == 1))
                && qIsAsteriskOrPlus();
    }

    /** {@code is_same_character_or_charclass} (srell.hpp:16097-16101). */
    boolean isSameCharacterOrCharclass(State right) {
        return type == right.type && charNum == right.charNum
                && (type != Consts.ST_CHARACTER || ((flags ^ right.flags) & Consts.ICASE) == 0);
    }

    int nearnext() {
        return isGreedy != 0 ? next1 : next2;
    }

    int farnext() {
        return isGreedy != 0 ? next2 : next1;
    }
}
