package eco.kernel.elm.regex;

/**
 * SRELL's matcher, {@code re_object::search}, {@code do_search}, {@code do_search_sc} and
 * {@code do_match} (elm-kernel-cpp/vendor/srell.hpp:21969-23141), with the search state of
 * {@code re_search_state} (srell.hpp:16450-16561), for a {@code char16_t} subject read one unit per
 * character. Positions are indexes into the subject's units.
 *
 * <p>{@code do_match} backtracks with an explicit stack, as the C++ does: the subject's length never
 * deepens the Java stack. Like the C++ it calls itself once per lookaround it enters, so its depth
 * is bounded by the pattern's lookaround nesting. The subject is a {@code std::u16string} iterator
 * natively, which is trivially copyable, so the C++ keeps one byte stack for backtracking entries,
 * captures, counters and repeat positions ({@code re_search_state_types<..., true>},
 * srell.hpp:16342-16444); {@link #stack} is that stack, one long per value.
 *
 * <p>The failure counter starts at 2^21 for each start position ({@code reset(limit_counter)}) and
 * counts every backtrack ({@code NOT_MATCHED}); when it reaches zero the match fails with
 * {@code error_complexity}, which {@link #search} throws as {@link Compiler.Error}.
 */
final class Matcher {
    private final Program p;
    private final char[] text;

    /** {@code re_search_state} (srell.hpp:16450-16561). */
    static final class SearchState {
        int sscState;
        int sscIter;
        int btstackSize;
        long[] bracketOpen;
        long[] bracketClose;
        long[] bracketCounter;
        long[] counter;
        long[] repeat;
        long failureCounter;
        int reallblim;
        int srchbegin;
        int lblim;
        int curbegin;
        int nextpos;
        int srchend;
        int entryState;
        int flags;

        /** {@code set_bracket0} (srell.hpp:16555-16560). */
        boolean setBracket0(int begin, int end) {
            sscIter = begin;
            nextpos = end;
            return true;
        }
    }

    private final SearchState ss = new SearchState();
    private long[] stack = new long[64];
    private int sp;

    Matcher(Program p, char[] text) {
        this.p = p;
        this.text = text;
    }

    /** The result of a successful {@link #search}: [0] is the whole match; -1 marks an unmatched group. */
    static final class Result {
        int[] first;
        int[] second;
    }

    /**
     * {@code re_object::search} (srell.hpp:21973-22059): the first match in {@code [begin, end)},
     * with lookbehind allowed back to {@code lookbehindLimit}; null when there is none. Throws
     * {@link Compiler.Error} ({@code error_complexity}) when the backtracking budget runs out.
     */
    Result search(int begin, int end, int lookbehindLimit, int matchFlags) {
        int reason = 0;
        if (p.type.length != 0) {
            ss.reallblim = ss.lblim = lookbehindLimit;
            ss.nextpos = ss.srchbegin = begin;
            ss.srchend = end;
            ss.flags = matchFlags | (int) (p.soflags & Consts.STICKY);

            if (p.bmdata != null && (ss.flags & Consts.MATCH_CONTINUOUS) == 0) {
                boolean found = !p.isRicase() ? p.bmdata.doCasesensitivesearch(ss, text)
                        : p.bmdata.doIcasesearch(ss, text);
                if (found) {
                    Result r = new Result();
                    r.first = new int[] {ss.sscIter};
                    r.second = new int[] {ss.nextpos};
                    return r;
                }
            } else {
                init2();
                if ((ss.flags & Consts.MATCH_CONTINUOUS) != 0) {
                    ss.entryState = p.n2[0];
                    ss.sscIter = ss.nextpos;
                    reset();
                    reason = doMatch(false);
                } else {
                    ss.entryState = p.n1[0];
                    // On x86-64 the native build has SRELL_HAS_SSE42 (srell.hpp:70-87: GCC >= 4.9 or
                    // Clang >= 3.8), so simd_ac is the contiguous-iterator tag and search() always
                    // takes do_search (srell.hpp:22030-22040), whose SIMD scan (taken when the
                    // first-character set is at most four ranges) tries exactly the start positions
                    // the bitset admits, then the final position too. do_search_sc, which a build
                    // without SSE4.2 uses for a single entry unit, never tries the final position;
                    // that is observable (a rewinder run at the end can exhaust the budget), and
                    // the x86-64 behaviour is the one followed here.
                    reason = doSearch();
                }
                if (reason == 1) {
                    Result r = new Result();
                    int nb = p.numberOfBrackets;
                    r.first = new int[nb];
                    r.second = new int[nb];
                    r.first[0] = ss.curbegin;
                    r.second[0] = ss.sscIter;
                    for (int i = 1; i < nb; ++i) {
                        if (ss.bracketCounter[i] != 0) {
                            r.first[i] = (int) ss.bracketOpen[i];
                            r.second[i] = (int) ss.bracketClose[i];
                        } else {
                            r.first[i] = -1;
                            r.second[i] = -1;
                        }
                    }
                    return r;
                }
                if (reason != 0) {
                    throw new Compiler.Error(reason);
                }
            }
        }
        return null;
    }

    /** {@code init2} (srell.hpp:16523-16538). */
    private void init2() {
        ss.counter = new long[p.numberOfCounters];
        ss.repeat = new long[p.numberOfRepeats];
        int nb = p.numberOfBrackets;
        ss.bracketOpen = new long[nb];
        ss.bracketClose = new long[nb];
        ss.bracketCounter = new long[nb];
        for (int i = 1; i < nb; ++i) {
            ss.bracketOpen[i] = ss.bracketClose[i] = ss.srchend;
            ss.bracketCounter[i] = 0;
        }
        ss.btstackSize = 0;
        sp = 0;
    }

    /** {@code reset(limit)} (srell.hpp:16543-16553). */
    private void reset() {
        ss.sscState = ss.entryState;
        ss.curbegin = ss.sscIter;
        ss.failureCounter = p.limitCounter;
    }

    /** {@code do_search} (srell.hpp:22131-22200): tries each start whose unit is in the first-char set. */
    private int doSearch() {
        for (;;) {
            boolean fin = ss.nextpos == ss.srchend;
            ss.sscIter = ss.nextpos;
            if (!fin) {
                int cu = text[ss.nextpos];
                if (!p.firstcharClassBs[cu]) {
                    ++ss.nextpos;
                    continue;
                }
                ++ss.nextpos;
            }
            reset();
            int reason = doMatch(false);
            if (reason != 0) {
                return reason;
            }
            if (fin) {
                break;
            }
        }
        return 0;
    }

    // --- the backtracking stack (simple_stack; srell.hpp:1466-1510) -------------------------------

    private void ensure(int add) {
        if (sp + add > stack.length) {
            stack = java.util.Arrays.copyOf(stack, Math.max(stack.length * 2, sp + add));
        }
    }

    /** {@code push_bt}: a (state, position) backtracking entry. */
    private void pushBt(int state, int iter) {
        ensure(2);
        stack[sp++] = state;
        stack[sp++] = iter;
    }

    /** {@code push_sm}: a capture's (open, close). */
    private void pushSm(long open, long close) {
        ensure(2);
        stack[sp++] = open;
        stack[sp++] = close;
    }

    /** {@code push_c} / {@code push_rp}: one value. */
    private void push1(long v) {
        ensure(1);
        stack[sp++] = v;
    }

    /** {@code pop_bt}. */
    private void popBt() {
        ss.sscIter = (int) stack[--sp];
        ss.sscState = (int) stack[--sp];
    }

    private static final int CONTINUE = 0;
    private static final int NOT_MATCHED = 1;
    private static final int NOT_MATCHED0 = 2;

    /**
     * {@code do_match<reverse>} (srell.hpp:22333-23141): runs the NFA from {@code ss.sscState} at
     * {@code ss.sscIter}. Returns 1 on a match, 0 when every path fails, and an error code
     * ({@code error_complexity}, {@code error_internal}) otherwise. The C++ {@code goto}s become
     * {@code ctl}: {@link #NOT_MATCHED} counts a failure and backtracks, {@link #NOT_MATCHED0}
     * backtracks without counting.
     */
    private int doMatch(boolean reverse) {
        final Program p = this.p;
        final char[] text = this.text;
        final SearchState ss = this.ss;
        int ctl = CONTINUE;

        for (;;) {
            if (ctl == NOT_MATCHED) {
                if (--ss.failureCounter == 0) {
                    return Consts.ERROR_COMPLEXITY;
                }
                ctl = NOT_MATCHED0;
            }
            if (ctl == NOT_MATCHED0) {
                if (sp > ss.btstackSize) {
                    popBt();
                    ss.sscState = p.n2[ss.sscState];
                } else {
                    return 0;
                }
                ctl = CONTINUE;
            }

            // START (srell.hpp:22370).
            int st = ss.sscState;
            int ty = p.type[st];

            if (ty <= Consts.ST_CHARACTERI) {
                boolean icase = ty == Consts.ST_CHARACTERI;
                if (!reverse) {
                    if (ss.sscIter != ss.srchend) {
                        int prevpos = ss.sscIter;
                        int uchar = text[ss.sscIter++];
                        if (icase) {
                            uchar = CaseFolding.foldUnit(uchar);
                        }
                        boolean jumped = false;
                        for (;;) {
                            if (p.charNum[ss.sscState] == uchar) {
                                ss.sscState = p.n1[ss.sscState];
                                jumped = true;
                                break;
                            }
                            if (p.n2[ss.sscState] >= 0) {
                                ss.sscState = p.n2[ss.sscState];
                                if (p.type[ss.sscState] == ty) {
                                    continue;
                                }
                                ss.sscIter = prevpos;
                                jumped = true;
                                break;
                            }
                            break;
                        }
                        if (jumped) {
                            continue;
                        }
                    } else if (p.n2[st] >= 0) {
                        ss.sscState = p.n2[st];
                        continue;
                    }
                } else {
                    if (ss.sscIter != ss.lblim) {
                        int prevpos = ss.sscIter;
                        int uchar = text[--ss.sscIter];
                        if (icase) {
                            uchar = CaseFolding.foldUnit(uchar);
                        }
                        boolean jumped = false;
                        for (;;) {
                            if (p.charNum[ss.sscState] == uchar) {
                                ss.sscState = p.n1[ss.sscState];
                                jumped = true;
                                break;
                            }
                            if (p.n2[ss.sscState] >= 0) {
                                ss.sscState = p.n2[ss.sscState];
                                if (p.type[ss.sscState] == ty) {
                                    continue;
                                }
                                ss.sscIter = prevpos;
                                jumped = true;
                                break;
                            }
                            break;
                        }
                        if (jumped) {
                            continue;
                        }
                    } else if (p.n2[st] >= 0) {
                        ss.sscState = p.n2[st];
                        continue;
                    }
                }
                ctl = NOT_MATCHED;
                continue;
            }

            if (ty <= Consts.ST_EPSILON) {
                if (ty != Consts.ST_EPSILON) {
                    // st_character_class.
                    if (!reverse) {
                        if (ss.sscIter != ss.srchend) {
                            int prevpos = ss.sscIter;
                            int uchar = text[ss.sscIter++];
                            if (p.classIncludes(st, uchar)) {
                                ss.sscState = p.n1[st];
                                continue;
                            }
                            if (p.n2[st] >= 0) {
                                ss.sscState = p.n2[st];
                                ss.sscIter = prevpos;
                                continue;
                            }
                        } else if (p.n2[st] >= 0) {
                            ss.sscState = p.n2[st];
                            continue;
                        }
                    } else {
                        if (ss.sscIter != ss.lblim) {
                            int prevpos = ss.sscIter;
                            int uchar = text[--ss.sscIter];
                            if (p.classIncludes(st, uchar)) {
                                ss.sscState = p.n1[st];
                                continue;
                            }
                            if (p.n2[st] >= 0) {
                                ss.sscState = p.n2[st];
                                ss.sscIter = prevpos;
                                continue;
                            }
                        } else if (p.n2[st] >= 0) {
                            ss.sscState = p.n2[st];
                            continue;
                        }
                    }
                    ctl = NOT_MATCHED;
                    continue;
                }
                // st_epsilon.
                pushBt(st, ss.sscIter);
                ss.sscState = p.n1[st];
                continue;
            }

            switch (ty) {
                case Consts.ST_CHECK_COUNTER: {
                    long counter = ss.counter[p.charNum[st]];
                    if (counter < p.atleast[st]) {
                        ++ss.sscState;
                        incrementCounter(ss.sscState);
                        continue;
                    }
                    if (counter < p.atmost[st] || p.atmost[st] == Consts.INFINITY) {
                        pushBt(st, ss.sscIter);
                        ss.sscState = p.n1[st];
                    } else {
                        ss.sscState = p.isGreedy[st] != 0 ? p.n2[st] : p.n1[st];
                    }
                    continue;
                }

                case Consts.ST_INCREMENT_COUNTER:
                    incrementCounter(st);
                    continue;

                case Consts.ST_DECREMENT_COUNTER:
                    --ss.counter[p.charNum[st]];
                    ctl = NOT_MATCHED0;
                    continue;

                case Consts.ST_SAVE_AND_RESET_COUNTER: {
                    int cno = p.charNum[st];
                    push1(ss.counter[cno]);
                    pushBt(st, ss.sscIter);
                    ss.counter[cno] = 0;
                    ss.sscState = p.n1[st];
                    // goto ST_CHECK_COUNTER (srell.hpp:22666).
                    int cs = ss.sscState;
                    long counter = ss.counter[p.charNum[cs]];
                    if (counter < p.atleast[cs]) {
                        ++ss.sscState;
                        incrementCounter(ss.sscState);
                        continue;
                    }
                    if (counter < p.atmost[cs] || p.atmost[cs] == Consts.INFINITY) {
                        pushBt(cs, ss.sscIter);
                        ss.sscState = p.n1[cs];
                    } else {
                        ss.sscState = p.isGreedy[cs] != 0 ? p.n2[cs] : p.n1[cs];
                    }
                    continue;
                }

                case Consts.ST_RESTORE_COUNTER:
                    ss.counter[p.charNum[st]] = stack[--sp];
                    ctl = NOT_MATCHED0;
                    continue;

                case Consts.ST_ROUNDBRACKET_OPEN: {
                    int bno = p.charNum[st];
                    pushSm(ss.bracketOpen[bno], ss.bracketClose[bno]);
                    ++ss.bracketCounter[bno];
                    for (long brno = p.atleast[st]; brno <= p.atmost[st]; ++brno) {
                        int b = (int) brno;
                        pushSm(ss.bracketOpen[b], ss.bracketClose[b]);
                        push1(ss.bracketCounter[b]);
                        ss.bracketOpen[b] = ss.bracketClose[b] = ss.srchend;
                        ss.bracketCounter[b] = 0;
                    }
                    pushBt(st, ss.sscIter);
                    if (!reverse) {
                        ss.bracketOpen[bno] = ss.sscIter;
                    } else {
                        ss.bracketClose[bno] = ss.sscIter;
                    }
                    ss.sscState = p.n1[st];
                    continue;
                }

                case Consts.ST_ROUNDBRACKET_POP: {
                    for (long brno = p.atmost[st]; brno >= p.atleast[st]; --brno) {
                        int b = (int) brno;
                        ss.bracketCounter[b] = stack[--sp];
                        ss.bracketClose[b] = stack[--sp];
                        ss.bracketOpen[b] = stack[--sp];
                    }
                    int bno = p.charNum[st];
                    --ss.bracketCounter[bno];
                    ss.bracketClose[bno] = stack[--sp];
                    ss.bracketOpen[bno] = stack[--sp];
                    ctl = NOT_MATCHED0;
                    continue;
                }

                case Consts.ST_ROUNDBRACKET_CLOSE: {
                    int bno = p.charNum[st];
                    long brcAt = !reverse ? ss.bracketOpen[bno] : ss.bracketClose[bno];
                    if (brcAt != ss.sscIter) {
                        ss.sscState = p.n1[st];
                    } else {
                        int nx = p.n1[st];
                        if (p.type[nx] != Consts.ST_CHECK_COUNTER) {
                            if (ss.bracketCounter[bno] > p.atleast[st]) {
                                ctl = NOT_MATCHED0;
                                continue;
                            }
                            ss.sscState = p.n2[st];
                        } else {
                            long counter = ss.counter[p.charNum[nx]];
                            if (counter > p.atleast[st]) {
                                ctl = NOT_MATCHED0;
                                continue;
                            }
                            ss.sscState = p.n1[st];
                        }
                    }
                    if (!reverse) {
                        ss.bracketClose[bno] = ss.sscIter;
                    } else {
                        ss.bracketOpen[bno] = ss.sscIter;
                    }
                    continue;
                }

                case Consts.ST_REPEAT_IN_PUSH: {
                    int rno = p.charNum[st];
                    push1(ss.repeat[rno]);
                    ss.repeat[rno] = ss.sscIter;
                    for (long brno = p.atleast[st]; brno <= p.atmost[st]; ++brno) {
                        int b = (int) brno;
                        pushSm(ss.bracketOpen[b], ss.bracketClose[b]);
                        push1(ss.bracketCounter[b]);
                        ss.bracketOpen[b] = ss.bracketClose[b] = ss.srchend;
                        ss.bracketCounter[b] = 0;
                    }
                    pushBt(st, ss.sscIter);
                    ss.sscState = p.n1[st];
                    continue;
                }

                case Consts.ST_REPEAT_IN_POP: {
                    for (long brno = p.atmost[st]; brno >= p.atleast[st]; --brno) {
                        int b = (int) brno;
                        ss.bracketCounter[b] = stack[--sp];
                        ss.bracketClose[b] = stack[--sp];
                        ss.bracketOpen[b] = stack[--sp];
                    }
                    ss.repeat[p.charNum[st]] = stack[--sp];
                    ctl = NOT_MATCHED0;
                    continue;
                }

                case Consts.ST_CHECK_0_WIDTH_REPEAT: {
                    if (ss.sscIter != ss.repeat[p.charNum[st]]) {
                        ss.sscState = p.n1[st];
                        continue;
                    }
                    int nx = p.n1[st];
                    if (p.type[nx] == Consts.ST_CHECK_COUNTER) {
                        long counter = ss.counter[p.charNum[nx]];
                        if (counter > p.atleast[nx]) {
                            ctl = NOT_MATCHED0;
                            continue;
                        }
                        ss.sscState = p.n1[st];
                    } else {
                        ss.sscState = p.n2[st];
                    }
                    continue;
                }

                case Consts.ST_BACKREFERENCE: {
                    int bno = p.charNum[st];
                    int open = (int) ss.bracketOpen[bno];
                    int close = (int) ss.bracketClose[bno];
                    if (ss.bracketCounter[bno] == 0 || open == close) {
                        ss.sscState = p.n2[st];
                        continue;
                    }
                    boolean ok = true;
                    if (!reverse) {
                        int backrefpos = open;
                        if (p.flags[st] == 0) {
                            for (; backrefpos != close;) {
                                if (ss.sscIter == ss.srchend || text[ss.sscIter++] != text[backrefpos++]) {
                                    ok = false;
                                    break;
                                }
                            }
                        } else {
                            for (; backrefpos != close;) {
                                if (ss.sscIter != ss.srchend) {
                                    int uchartxt = text[ss.sscIter++];
                                    int ucharref = text[backrefpos++];
                                    if (CaseFolding.foldUnit(uchartxt) == CaseFolding.foldUnit(ucharref)) {
                                        continue;
                                    }
                                }
                                ok = false;
                                break;
                            }
                        }
                    } else {
                        int backrefpos = close;
                        if (p.flags[st] == 0) {
                            for (; backrefpos != open;) {
                                if (ss.sscIter == ss.lblim || text[--ss.sscIter] != text[--backrefpos]) {
                                    ok = false;
                                    break;
                                }
                            }
                        } else {
                            for (; backrefpos != open;) {
                                if (ss.sscIter != ss.lblim) {
                                    int uchartxt = text[--ss.sscIter];
                                    int ucharref = text[--backrefpos];
                                    if (CaseFolding.foldUnit(uchartxt) == CaseFolding.foldUnit(ucharref)) {
                                        continue;
                                    }
                                }
                                ok = false;
                                break;
                            }
                        }
                    }
                    if (!ok) {
                        ctl = NOT_MATCHED;
                        continue;
                    }
                    ss.sscState = p.n1[st];
                    continue;
                }

                case Consts.ST_LOOKAROUND_OPEN: {
                    int lostate = st;
                    long losqAtleast = p.atleast[lostate];
                    long losqAtmost = p.atmost[lostate];
                    long losqGreedy = p.isGreedy[lostate];
                    for (long brno = losqAtleast; brno <= losqAtmost; ++brno) {
                        int b = (int) brno;
                        pushSm(ss.bracketOpen[b], ss.bracketClose[b]);
                        push1(ss.bracketCounter[b]);
                    }
                    int backupBottom = ss.btstackSize;
                    int orgpos = ss.sscIter;
                    if (losqAtleast <= losqAtmost) {
                        pushBt(ss.sscState, ss.sscIter);
                    }
                    if (losqGreedy >= 2) {
                        ss.lblim = ss.srchbegin;
                    }
                    ss.btstackSize = sp;
                    ss.sscState = p.n1[p.n2[lostate]];

                    int isMatched = losqGreedy == 0 ? doMatch(false) : doMatch(true);
                    if ((isMatched >> 1) != 0) {
                        return isMatched;
                    }
                    sp = ss.btstackSize;
                    if (losqGreedy >= 2) {
                        ss.lblim = ss.reallblim;
                        if (isMatched != 0) {
                            ss.curbegin = ss.sscIter;
                        }
                    }
                    if (losqGreedy < 3) {
                        ss.sscIter = orgpos;
                    }
                    ss.btstackSize = backupBottom;
                    if ((isMatched ^ p.flags[lostate]) != 0) {
                        if (losqGreedy == 3) {
                            ss.sscState = p.n2[0];
                        } else {
                            ss.sscState = p.n1[lostate];
                        }
                        continue;
                    }
                    if (losqAtleast <= losqAtmost) {
                        popBt();
                    }
                    ss.sscState = p.n2[lostate];
                    lookaroundPop(ss.sscState);
                    ctl = NOT_MATCHED0;
                    continue;
                }

                case Consts.ST_LOOKAROUND_POP:
                    lookaroundPop(st);
                    ctl = NOT_MATCHED0;
                    continue;

                case Consts.ST_BOL:
                    if (ss.sscIter == ss.lblim && !(ss.reallblim != ss.lblim || (ss.flags & Consts.MATCH_PREV_AVAIL) != 0)) {
                        if ((ss.flags & Consts.MATCH_NOT_BOL) == 0) {
                            ss.sscState = p.n1[st];
                            continue;
                        }
                    } else if (p.flags[st] != 0) {
                        // At the subject's first unit with match_prev_avail the C++ reads the unit
                        // before the buffer (undefined behaviour); here there is no such unit.
                        if (ss.sscIter > 0 && p.classIncludes(st, text[ss.sscIter - 1])) {
                            ss.sscState = p.n1[st];
                            continue;
                        }
                    }
                    ctl = NOT_MATCHED;
                    continue;

                case Consts.ST_EOL:
                    if (ss.sscIter == ss.srchend) {
                        if ((ss.flags & Consts.MATCH_NOT_EOL) == 0) {
                            ss.sscState = p.n1[st];
                            continue;
                        }
                    } else if (p.flags[st] != 0) {
                        int nextchar = text[ss.sscIter];
                        if (p.classIncludes(st, nextchar)) {
                            ss.sscState = p.n1[st];
                            continue;
                        }
                    }
                    ctl = NOT_MATCHED;
                    continue;

                case Consts.ST_BOUNDARY: {
                    long isMatched = p.flags[st];
                    if (ss.sscIter == ss.srchend) {
                        if ((ss.flags & Consts.MATCH_NOT_EOW) != 0) {
                            isMatched ^= 1;
                        }
                    } else {
                        if (p.classIncludes(st, text[ss.sscIter])) {
                            isMatched ^= 1;
                        }
                    }
                    if (ss.sscIter == ss.lblim && !(ss.reallblim != ss.lblim || (ss.flags & Consts.MATCH_PREV_AVAIL) != 0)) {
                        if ((ss.flags & Consts.MATCH_NOT_BOW) != 0) {
                            isMatched ^= 1;
                        }
                    } else {
                        // As for st_bol: no unit precedes the subject's first.
                        if (ss.sscIter > 0 && p.classIncludes(st, text[ss.sscIter - 1])) {
                            isMatched ^= 1;
                        }
                    }
                    if (isMatched != 0) {
                        ss.sscState = p.n1[st];
                        continue;
                    }
                    ctl = NOT_MATCHED;
                    continue;
                }

                case Consts.ST_SUCCESS:
                    if (ss.btstackSize != 0) {
                        return 1;
                    }
                    if (((ss.flags & Consts.MATCH_NOT_NULL) == 0 || ss.sscIter != ss.curbegin)
                            && ((ss.flags & Consts.MATCH_MATCH) == 0 || ss.sscIter == ss.srchend)) {
                        return 1;
                    }
                    ctl = NOT_MATCHED0;
                    continue;

                default:
                    return Consts.ERROR_INTERNAL;
            }
        }
    }

    /** {@code st_increment_counter} (srell.hpp:22637-22649), also reached by falling out of {@code st_check_counter}. */
    private void incrementCounter(int st) {
        int cno = p.charNum[st];
        long counter = ss.counter[cno];
        if (counter != Consts.INFINITY) {
            ss.counter[cno] = counter + 1;
            if (p.n2[st] >= 0) {
                pushBt(st, ss.sscIter);
            }
        }
        ss.sscState = p.n1[st];
    }

    /** {@code st_lookaround_pop} (srell.hpp:22980-22988): restores the captures saved on entry. */
    private void lookaroundPop(int st) {
        for (long brno = p.atmost[st]; brno >= p.atleast[st]; --brno) {
            int b = (int) brno;
            ss.bracketCounter[b] = stack[--sp];
            ss.bracketClose[b] = stack[--sp];
            ss.bracketOpen[b] = stack[--sp];
        }
    }
}
