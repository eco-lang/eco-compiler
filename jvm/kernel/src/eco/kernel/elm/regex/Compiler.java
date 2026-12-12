package eco.kernel.elm.regex;

/**
 * SRELL's pattern compiler, {@code re_compiler} with the data of {@code re_object_core}
 * (elm-kernel-cpp/vendor/srell.hpp:17233-17541, 17584-20934), ported function by function for
 * {@code basic_regex<char16_t, UnitTraits>} as elm-kernel-cpp/src/regex/RegexExports.cpp:68-81
 * instantiates it: the pattern is read one UTF-16 unit per character ({@code utf_traits_core}), in
 * SRELL's ECMAScript syntax, which is always the Unicode ({@code u}) mode grammar (no Annex B), plus
 * SRELL's extensions (unbounded {@code (?ims-ims)} at the start, {@code (?ims-ims:...)}).
 *
 * <p>The compiler builds the NFA state array, then optimises it exactly as the C++ does
 * ({@code branch_optimisation2}, {@code find_better_es}/{@code create_rewinder},
 * {@code asterisk_optimisation}, {@code branch_optimisation}, {@code create_firstchar_class},
 * {@code skip_epsilon}), because the optimised array decides how many backtracking failures a
 * match costs, and so when the 2^21 budget runs out. Each method cites the C++ it ports. Like the
 * C++, the compiler recurses on the pattern's nesting ({@code make_nfa_states}, at most
 * {@code SRELL_MAX_DEPTH} = 256 groups deep) and on {@code gather_nextchars}, which follows the
 * pattern's states; neither depends on the subject's length.
 */
final class Compiler {
    // --- re_object_core (srell.hpp:17233-17541) ---------------------------------------------------
    StateArray nfaStates = new StateArray();
    CharacterClass characterClass = new CharacterClass();
    final boolean[] firstcharClassBs = new boolean[0x10000];
    long numberOfBrackets;
    long numberOfCounters;
    long numberOfRepeats;
    long soflags;
    GroupNameMapper namedcaptures = new GroupNameMapper();
    Bmh bmdata;
    int ecode;

    // --- the pattern ------------------------------------------------------------------------------
    private long[] pat;
    private int end;
    /** {@code curpos}: the C++ passes it by reference ({@code const ui_l32 *&curpos}). */
    private int cur;

    /** {@code re_compiler_state} (srell.hpp:16115-16181). */
    private static final class Cvars {
        long soflags;
        long depth;
        boolean backrefUsed;
        final GroupNameMapper unresolvedGnames = new GroupNameMapper();
        final LongArray dupranges = new LongArray();

        boolean isBack() {
            return (soflags & Consts.BACK) != 0;
        }

        boolean isIcase() {
            return (soflags & Consts.ICASE) != 0;
        }

        boolean isMultiline() {
            return (soflags & Consts.MULTILINE) != 0;
        }

        boolean isDotall() {
            return (soflags & Consts.DOTALL) != 0;
        }

        boolean isVmode() {
            return (soflags & Consts.UNICODESETS) != 0;
        }

        boolean isNosubs() {
            return (soflags & Consts.NOSUBS) != 0;
        }
    }

    /** {@code identifier_charclass} (srell.hpp:15300-15365): ID_Start/ID_Continue plus $ _ ZWNJ ZWJ. */
    private static final class IdChecker {
        static final RangePairs START = new RangePairs();
        static final RangePairs PART = new RangePairs();

        static {
            int[] additions = {0x24, 0x24, 0x5f, 0x5f, 0x200c, 0x200d};
            int[] t = UnicodeProperty.rangeTable();
            START.loadFromMemory(t, UnicodeProperty.rangesOffset(UnicodeTables.BP_ID_START),
                    UnicodeProperty.numberOfRanges(UnicodeTables.BP_ID_START));
            START.loadFromMemory(additions, 0, 2);
            PART.loadFromMemory(t, UnicodeProperty.rangesOffset(UnicodeTables.BP_ID_CONTINUE),
                    UnicodeProperty.numberOfRanges(UnicodeTables.BP_ID_CONTINUE));
            PART.loadFromMemory(additions, 0, 3);
        }

        static boolean isIdentifier(long ch, boolean part) {
            RangePairs r = part ? PART : START;
            return r.isIncluded(0, r.size(), ch);
        }
    }

    /** Thrown for a pattern the native engine rejects; {@link #code} is SRELL's error code. */
    static final class Error extends RuntimeException {
        private static final long serialVersionUID = 1L;
        final int code;

        Error(int code) {
            super("regex_error " + code, null, false, false);
            this.code = code;
        }
    }

    /**
     * {@code compile} (srell.hpp:17589-17609): compiles {@code pattern} (UTF-16 units) with option
     * flags; throws {@link Error} when the pattern does not compile.
     */
    static Compiler compile(char[] pattern, long flags) {
        Compiler c = new Compiler();
        long[] u32 = new long[pattern.length];
        for (int i = 0; i < pattern.length; i++) {
            u32[i] = pattern[i];
        }
        boolean ok;
        try {
            ok = c.compileCore(u32, flags & Consts.PFLAGSMASK);
        } catch (RuntimeException e) {
            // A pattern the native compiler would read uninitialised or out-of-range states for
            // (see UndefinedReorder): rejected as error_internal rather than reproduced.
            c.ecode = Consts.ERROR_INTERNAL;
            ok = false;
        }
        if (!ok) {
            c.bmdata = null;
            throw new Error(c.ecode);
        }
        return c;
    }

    /** {@code is_ricase} (srell.hpp:17611-17614). */
    boolean isRicase() {
        return nfaStates.size() != 0 && nfaStates.get(0).flags != 0;
    }

    /** {@code set_error} (srell.hpp:17511-17517). */
    private boolean setError(int e) {
        nfaStates.clear();
        ecode = e;
        return false;
    }

    /** {@code re_object_core::reset} (srell.hpp:17326-17355). */
    private void reset(long flags) {
        nfaStates.clear();
        characterClass = new CharacterClass();
        java.util.Arrays.fill(firstcharClassBs, false);
        numberOfBrackets = 1;
        numberOfCounters = 0;
        numberOfRepeats = 0;
        soflags = flags;
        namedcaptures.clear();
        bmdata = null;
    }

    private long at(int p) {
        return pat[p];
    }

    /** {@code compile_core} (srell.hpp:17650-17688). */
    private boolean compileCore(long[] u32, long flags) {
        State piecesize = new State();
        Cvars cvars = new Cvars();
        State flstate = new State();
        pat = u32;
        end = u32.length;
        cur = 0;
        reset(flags);
        cvars.soflags = flags;

        flstate.reset(Consts.ST_EPSILON);
        flstate.next2 = 1;
        nfaStates.pushBack(flstate);

        if (!makeNfaStates(nfaStates, piecesize, cvars)) {
            return false;
        }
        if (cur != end) {
            return setError(Consts.ERROR_PAREN);
        }
        setupBmhdata();

        flstate.type = Consts.ST_SUCCESS;
        flstate.next1 = 0;
        flstate.next2 = 0;
        flstate.qCopy(piecesize);
        nfaStates.pushBack(flstate);

        if (cvars.backrefUsed && !checkBackreferences(cvars)) {
            return false;
        }
        boolean hasFcc = optimise(cvars);
        finalise(hasFcc);
        return true;
    }

    /** {@code make_nfa_states} (srell.hpp:17690-17760): alternatives up to ')' or the end. */
    private boolean makeNfaStates(StateArray piece, State piecesize, Cvars cvars) {
        long gnoAtGroupbegin = numberOfBrackets;
        boolean alreadyPushed = false;
        int prevbranchEnd = 0;
        State bstate = new State();
        StateArray branch = new StateArray();
        State branchsize = new State();

        piecesize.qSet(Consts.INFINITY, 0, 0);
        bstate.reset(Consts.ST_EPSILON, Consts.ET_ALT);

        for (;;) {
            branch.clear();
            if (!makeBranch(branch, branchsize, cvars)) {
                return false;
            }
            if (!piecesize.qIsValid() || piecesize.atleast > branchsize.atleast) {
                piecesize.atleast = branchsize.atleast;
            }
            if (piecesize.atmost < branchsize.atmost) {
                piecesize.atmost = branchsize.atmost;
            }
            if (cur != end && at(cur) == '|') {
                bstate.next2 = branch.size() + 2;
                branch.insert(0, bstate);
                if (gnoAtGroupbegin != numberOfBrackets) {
                    if (!alreadyPushed) {
                        cvars.dupranges.pushBack(gnoAtGroupbegin);
                        cvars.dupranges.pushBack(numberOfBrackets);
                        alreadyPushed = true;
                    } else {
                        cvars.dupranges.setBack(numberOfBrackets);
                    }
                }
            }
            if (prevbranchEnd != 0) {
                State pbend = piece.get(prevbranchEnd);
                pbend.next1 = branch.size() + 1;
                pbend.charNum = Consts.ET_BRNCHEND;
            }
            piece.append(branch);
            if (cur == end || at(cur) == ')') {
                break;
            }
            prevbranchEnd = piece.size();
            bstate.next2 = 0;
            piece.pushBack(bstate);
            ++cur;
        }
        return true;
    }

    /** {@code make_branch} (srell.hpp:17762-18059): one alternative, atom by atom. */
    private boolean makeBranch(StateArray branch, State branchsize, Cvars cvars) {
        StateArray piece = new StateArray();
        StateArray pieceWithQuantifier = new StateArray();
        State quantifier = new State();
        RangePairs tmpcc = new RangePairs();
        State astate = new State();
        PosData pos = new PosData();

        branchsize.qReset(0);

        for (;;) {
            if (cur == end || at(cur) == '|' || at(cur) == ')') {
                return true;
            }
            piece.clear();
            pieceWithQuantifier.clear();
            astate.reset(Consts.ST_CHARACTER, at(cur++));

            // 0: push astate (normal), 1: skip the icase check and push, 2: piece already set, 3: ADD_POS.
            int flow = 0;
            switch ((int) Math.min(astate.charNum, Integer.MAX_VALUE)) {
                case '(':
                    if (!parseGroup(piece, astate, cvars)) {
                        return false;
                    }
                    flow = 2;
                    break;

                case '[':
                    pos.clear();
                    if (!parseUnicharset(pos, cvars)) {
                        return false;
                    }
                    if (pos.mayContainStrings()) {
                        flow = 3;
                        break;
                    }
                    tmpcc.swap(pos.ranges);
                    astate.charNum = tmpcc.consistsOfOneCharacter();
                    if (astate.charNum != Consts.INVALID_U32VALUE) {
                        if ((astate.charNum & Consts.CFOLDED) != 0) {
                            astate.charNum ^= Consts.CFOLDED;
                            astate.flags = Consts.SF_ICASE;
                            nfaStates.get(0).flags |= astate.flags;
                        }
                        astate.type = Consts.ST_CHARACTER;
                    } else {
                        astate.type = Consts.ST_CHARACTER_CLASS;
                        astate.charNum = characterClass.registerNewclass(tmpcc);
                    }
                    flow = 1;
                    break;

                case '\\':
                    if (cur == end) {
                        return setError(Consts.ERROR_ESCAPE);
                    }
                    astate.charNum = at(cur);
                    if (astate.charNum >= '1' && astate.charNum <= '9') {
                        astate.charNum = translateNumbers(10, 0, 0, 0xfffffffeL);
                        if (astate.charNum == Consts.INVALID_U32VALUE) {
                            return setError(Consts.ERROR_ESCAPE);
                        }
                        astate.flags = 0;
                        backrefPostprocess(astate, cvars);
                        break;
                    }
                    ++cur;
                    switch ((int) astate.charNum) {
                        case 'B':
                        case 'b':
                            if (astate.charNum == 'B') {
                                astate.flags = Consts.IS_NOT;
                            }
                            astate.type = Consts.ST_BOUNDARY;
                            astate.qReset(0);
                            astate.charNum = !cvars.isIcase() ? CharacterClass.WORD : CharacterClass.ICASE_WORD;
                            break;

                        case 'k':
                            if (cur == end || at(cur) != '<') {
                                return setError(Consts.ERROR_ESCAPE);
                            } else {
                                ++cur;
                                java.lang.String groupname = getGroupname(cvars);
                                if (groupname.isEmpty()) {
                                    return false;
                                }
                                astate.flags = Consts.BACKREFNO_UNRESOLVED;
                                astate.charNum = cvars.unresolvedGnames.size() + 1;
                                astate.charNum = cvars.unresolvedGnames.assignNumber(groupname, astate.charNum);
                                backrefPostprocess(astate, cvars);
                            }
                            break;

                        default:
                            pos.clear();
                            if (!translateEscape(pos, astate, false, cvars)) {
                                return false;
                            }
                            if (pos.mayContainStrings()) {
                                flow = 3;
                                break;
                            }
                            if (astate.type == Consts.ST_CHARACTER_CLASS) {
                                astate.charNum = characterClass.registerNewclass(pos.ranges);
                            }
                    }
                    break;

                case '.':
                    astate.type = Consts.ST_CHARACTER_CLASS;
                    if (cvars.isDotall()) {
                        astate.charNum = CharacterClass.DOTALL;
                    } else {
                        characterClass.copyTo(tmpcc, CharacterClass.NEWLINE);
                        tmpcc.negation();
                        astate.charNum = characterClass.registerNewclass(tmpcc);
                    }
                    break;

                case '^':
                    astate.type = Consts.ST_BOL;
                    astate.charNum = CharacterClass.NEWLINE;
                    astate.qReset(0);
                    if (cvars.isMultiline()) {
                        astate.flags = Consts.SF_MULTILINE;
                    }
                    break;

                case '$':
                    astate.type = Consts.ST_EOL;
                    astate.charNum = CharacterClass.NEWLINE;
                    astate.qReset(0);
                    if (cvars.isMultiline()) {
                        astate.flags = Consts.SF_MULTILINE;
                    }
                    break;

                case '*':
                case '+':
                case '?':
                case '{':
                    return setError(Consts.ERROR_BADREPEAT);

                case '}':
                    return setError(Consts.ERROR_BRACE);

                case ']':
                    return setError(Consts.ERROR_BRACK);

                default:
            }

            if (flow == 3) {
                // ADD_POS (srell.hpp:17896-17899).
                transformSeqdata(piece, pos);
                astate.qSet(pos.lengthFirst, pos.lengthSecond);
                flow = 2;
            }
            if (flow == 0) {
                if (astate.type == Consts.ST_CHARACTER && (cvars.soflags & Consts.ICASE) != 0) {
                    long cf = CaseFolding.tryCasefolding(astate.charNum);
                    if (cf != Consts.INVALID_U32VALUE) {
                        astate.charNum = cf;
                        astate.flags = Consts.SF_ICASE;
                        nfaStates.get(0).flags |= astate.flags;
                    }
                }
            }
            if (flow != 2) {
                piece.pushBack(astate);
            }
            // AFTER_PIECE_SET (srell.hpp:17970).
            if (piece.size() != 0) {
                State firststate = piece.get(0);
                quantifier.qReset(1);
                if (firststate.hasQuantifier() && cur != end) {
                    boolean parsed = true;
                    switch ((int) Math.min(at(cur), Integer.MAX_VALUE)) {
                        case '*':
                            --quantifier.atleast;
                            quantifier.qSetInfinity();
                            break;
                        case '+':
                            quantifier.qSetInfinity();
                            break;
                        case '?':
                            --quantifier.atleast;
                            break;
                        case '{':
                            ++cur;
                            quantifier.atleast = translateNumbers(10, 1, 0, Consts.MAX_U32VALUE);
                            if (quantifier.atleast == Consts.INVALID_U32VALUE) {
                                return setError(Consts.ERROR_BRACE);
                            }
                            if (cur == end) {
                                return setError(Consts.ERROR_BRACE);
                            }
                            if (at(cur) == ',') {
                                ++cur;
                                quantifier.atmost = translateNumbers(10, 1, 0, Consts.MAX_U32VALUE);
                                if (quantifier.atmost == Consts.INVALID_U32VALUE) {
                                    quantifier.qSetInfinity();
                                }
                                if (!quantifier.qIsValid()) {
                                    return setError(Consts.ERROR_BADBRACE);
                                }
                            } else {
                                quantifier.atmost = quantifier.atleast;
                            }
                            if (cur == end || at(cur) != '}') {
                                return setError(Consts.ERROR_BRACE);
                            }
                            break;
                        default:
                            parsed = false;
                    }
                    if (parsed) {
                        if (++cur != end && at(cur) == '?') {
                            quantifier.isGreedy = 0;
                            ++cur;
                        }
                    }
                }
                if (piece.size() == 2 && firststate.isNcgroupOpen()) {
                    // (?:) alone or followed by a quantifier: does nothing.
                } else if (!combinePieceWithQuantifier(pieceWithQuantifier, piece, quantifier, astate)) {
                    return false;
                }
                astate.qMultiply(quantifier);
                branchsize.qAdd(astate);
                if (!cvars.isBack()) {
                    branch.append(pieceWithQuantifier);
                } else {
                    branch.insert(0, pieceWithQuantifier);
                }
            }
        }
    }

    /** BACKREF_POSTPROCESS (srell.hpp:17837-17848). */
    private static void backrefPostprocess(State astate, Cvars cvars) {
        astate.next2 = 1;
        astate.type = Consts.ST_BACKREFERENCE;
        astate.atleast = 0;
        cvars.backrefUsed = true;
        if (cvars.isIcase()) {
            astate.flags |= Consts.SF_ICASE;
        }
    }

    /**
     * {@code parse_group} (srell.hpp:18063-18351): after '(' — a group, a lookaround, or modifiers.
     * {@code astate}'s quantifier receives the group's size ({@code piecesize}).
     */
    private boolean parseGroup(StateArray piece, State piecesizeHolder, Cvars cvars) {
        long originalflags = cvars.soflags;
        State rbstate = new State();
        State piecesize = new State();

        if (cur == end) {
            return setError(Consts.ERROR_PAREN);
        }
        rbstate.reset(Consts.ST_ROUNDBRACKET_OPEN);

        // 0 = capturing group (CGROUP), 1 = non-capturing (NCGROUP), 2 = lookaround (already pushed).
        int kind;
        if (at(cur) == '?') {
            if (++cur == end) {
                return setError(Consts.ERROR_PAREN);
            }
            rbstate.charNum = at(cur);
            boolean named = false;
            if (rbstate.charNum == '<') {
                if (++cur == end) {
                    return setError(Consts.ERROR_PAREN);
                }
                rbstate.charNum = at(cur);
                if (rbstate.charNum != '=' && rbstate.charNum != '!') {
                    java.lang.String groupname = getGroupname(cvars);
                    if (groupname.isEmpty()) {
                        return false;
                    }
                    if (!namedcaptures.pushBack(groupname, numberOfBrackets, cvars.dupranges)) {
                        return setError(Consts.ERROR_BACKREF);
                    }
                    named = true;
                }
            } else {
                rbstate.isGreedy = 0;
            }
            if (named) {
                kind = 0;
            } else {
                switch ((int) Math.min(rbstate.charNum, Integer.MAX_VALUE)) {
                    case '!':
                    case '=':
                        if (rbstate.charNum == '!') {
                            rbstate.flags = Consts.IS_NOT;
                        }
                        cvars.soflags = rbstate.isGreedy != 0 ? (cvars.soflags | Consts.BACK) : (cvars.soflags & ~Consts.BACK);
                        rbstate.type = Consts.ST_LOOKAROUND_OPEN;
                        rbstate.next2 = 1;
                        rbstate.atleast = numberOfBrackets;
                        piece.pushBack(rbstate);
                        rbstate.next1 = 1;
                        rbstate.next2 = 0;
                        rbstate.type = Consts.ST_LOOKAROUND_POP;
                        ++cur;
                        piece.pushBack(rbstate);
                        kind = 2;
                        break;

                    case ':':
                        ++cur;
                        kind = 1;
                        break;

                    default: {
                        int boffset = cur;
                        long toBeModified = 0;
                        long modified = 0;
                        long localflags = cvars.soflags;
                        boolean negate = false;
                        for (;;) {
                            long ch = rbstate.charNum;
                            if (ch == ':') {
                                if (modified != 0) {
                                    if ((modified & (Consts.UNICODESETS | Consts.STICKY | Consts.NOSUBS)) != 0) {
                                        return setError(Consts.ERROR_PAREN);
                                    }
                                    break; // COLON_FOUND
                                }
                                return setError(Consts.ERROR_MODIFIER);
                            } else if (ch == ')') {
                                if (modified != 0) {
                                    cvars.soflags = localflags;
                                    if (boffset == 2) {
                                        soflags = localflags;
                                    } else if ((modified & Consts.STICKY) != 0) {
                                        return setError(Consts.ERROR_MODIFIER);
                                    }
                                    if (boffset == 2) {
                                        ++cur;
                                        return true;
                                    }
                                }
                                return setError(Consts.ERROR_MODIFIER);
                            } else if (ch == '-') {
                                if (negate) {
                                    return setError(Consts.ERROR_MODIFIER);
                                }
                                negate = true;
                            } else {
                                if (ch == 'i') {
                                    toBeModified = Consts.ICASE;
                                } else if (ch == 'm') {
                                    toBeModified = Consts.MULTILINE;
                                } else if (ch == 's') {
                                    toBeModified = Consts.DOTALL;
                                } else if (ch == 'v') {
                                    toBeModified = Consts.UNICODESETS;
                                } else if (ch == 'y') {
                                    toBeModified = Consts.STICKY;
                                } else if (ch == 'n') {
                                    toBeModified = Consts.NOSUBS;
                                } else {
                                    return setError(Consts.ERROR_PAREN);
                                }
                                if ((modified & toBeModified) != 0) {
                                    return setError(Consts.ERROR_MODIFIER);
                                }
                                modified |= toBeModified;
                                if (!negate) {
                                    localflags |= toBeModified;
                                } else {
                                    localflags &= ~toBeModified;
                                }
                            }
                            if (++cur == end) {
                                return setError(Consts.ERROR_PAREN);
                            }
                            rbstate.charNum = at(cur);
                        }
                        // COLON_FOUND
                        cvars.soflags = localflags;
                        ++cur;
                        kind = 1;
                    }
                }
            }
        } else {
            kind = cvars.isNosubs() ? 1 : 0;
        }

        if (kind == 1) {
            // NCGROUP (srell.hpp:18252-18256).
            rbstate.type = Consts.ST_EPSILON;
            rbstate.charNum = Consts.ET_NCGOPEN;
            rbstate.atleast = numberOfBrackets;
            piece.pushBack(rbstate);
        } else if (kind == 0) {
            // CGROUP (srell.hpp:18260-18275).
            if (numberOfBrackets > Consts.MAX_U32VALUE) {
                return setError(Consts.ERROR_COMPLEXITY);
            }
            rbstate.charNum = numberOfBrackets++;
            rbstate.next1 = 2;
            rbstate.next2 = 1;
            rbstate.atleast = numberOfBrackets;
            piece.pushBack(rbstate);
            rbstate.type = Consts.ST_ROUNDBRACKET_POP;
            rbstate.next1 = 0;
            rbstate.next2 = 0;
            piece.pushBack(rbstate);
        }

        int dzsize = cvars.dupranges.size();
        if (++cvars.depth > Consts.MAX_DEPTH) {
            return setError(Consts.ERROR_COMPLEXITY);
        }
        if (!makeNfaStates(piece, piecesize, cvars)) {
            return false;
        }
        if (cur == end) {
            return setError(Consts.ERROR_PAREN);
        }
        --cvars.depth;
        ++cur;
        cvars.dupranges.resize(dzsize);
        cvars.soflags = originalflags;

        State firststate = piece.get(0);
        firststate.atmost = numberOfBrackets - 1;

        switch (rbstate.type) {
            case Consts.ST_EPSILON:
                if (piece.size() == 2) {
                    piece.erase(0);
                    piecesizeHolder.qCopy(piecesize);
                    return true;
                }
                firststate.isGreedy = piecesize.atleast != 0 ? 1 : 0;
                rbstate.charNum = Consts.ET_NCGCLOSE;
                break;

            case Consts.ST_LOOKAROUND_POP:
                piecesize.qReset(0);
                firststate.next1 = piece.size() + 1;
                piece.get(1).atmost = firststate.atmost;
                rbstate.type = Consts.ST_LOOKAROUND_CLOSE;
                rbstate.next1 = 0;
                break;

            default:
                rbstate.type = Consts.ST_ROUNDBRACKET_CLOSE;
                rbstate.next1 = 1;
                rbstate.next2 = 1;
                piece.get(1).atmost = firststate.atmost;
                firststate.isGreedy = piecesize.atleast != 0 ? 1 : 0;
        }
        piece.pushBack(rbstate);
        piecesizeHolder.qCopy(piecesize);
        return true;
    }

    /** {@code combine_piece_with_quantifier} (srell.hpp:18353-18574). */
    private boolean combinePieceWithQuantifier(StateArray pieceWithQuantifier, StateArray piece,
            State quantifier, State piecesize) {
        if (quantifier.atmost == 0) {
            return true;
        }
        State firststate = piece.get(0);
        State qstate = new State();

        qstate.reset(Consts.ST_EPSILON, firststate.isCharacterOrClass() ? Consts.ET_CCASTRSK : Consts.ET_DFASTRSK);
        qstate.qCopy(quantifier);

        if (quantifier.atmost == 1) {
            if (quantifier.atleast == 0) {
                qstate.next2 = piece.size() + 1;
                if (quantifier.isGreedy == 0) {
                    qstate.next1 = qstate.next2;
                    qstate.next2 = 1;
                }
                piece.get(piece.size() - 1).qCopy(quantifier);
                pieceWithQuantifier.pushBack(qstate);
            }
            if (firststate.type == Consts.ST_ROUNDBRACKET_OPEN) {
                firststate.atmost = 0;
                piece.get(1).atmost = 0;
            }
            pieceWithQuantifier.append(piece);
            return true;
        }

        // atmost >= 2
        if (qstate.charNum == Consts.ET_CCASTRSK && quantifier.qHasSimpleEquivalence()) {
            int branchsize = piece.size() + 1;
            for (long i = 0; i < quantifier.atleast; ++i) {
                pieceWithQuantifier.append(piece);
            }
            firststate.qSet(0, 1, quantifier.isGreedy);
            qstate.next2 = (int) (quantifier.atmost - quantifier.atleast) * branchsize;
            if (quantifier.isGreedy == 0) {
                qstate.next1 = qstate.next2;
                qstate.next2 = 1;
            }
            for (long i = quantifier.atleast; i < quantifier.atmost; ++i) {
                pieceWithQuantifier.pushBack(qstate);
                pieceWithQuantifier.append(piece);
                if (quantifier.isGreedy != 0) {
                    qstate.next2 -= branchsize;
                } else {
                    qstate.next1 -= branchsize;
                }
            }
            return true;
        }

        boolean useCounter = false;
        boolean addChecker = false;
        if (firststate.type == Consts.ST_BACKREFERENCE && (firststate.flags & Consts.BACKREFNO_UNRESOLVED) != 0) {
            firststate.qCopy(quantifier);
            qstate.qSet(1, 0);
            addChecker = true;
        } else if (firststate.isNcgroupOpen() && (piecesize.atleast == 0 || firststate.qIsValid())) {
            qstate.qCopy(firststate);
            addChecker = true;
        }
        if (addChecker) {
            // ADD_CHECKER (srell.hpp:18435-18461).
            if (numberOfRepeats > Consts.MAX_U32VALUE) {
                return setError(Consts.ERROR_COMPLEXITY);
            }
            qstate.charNum = numberOfRepeats++;
            qstate.type = Consts.ST_REPEAT_IN_POP;
            qstate.next1 = 0;
            qstate.next2 = 0;
            piece.insert(0, qstate);

            qstate.type = Consts.ST_REPEAT_IN_PUSH;
            qstate.next1 = 2;
            qstate.next2 = 1;
            piece.insert(0, qstate);

            qstate.qCopy(quantifier);
            qstate.type = Consts.ST_CHECK_0_WIDTH_REPEAT;
            qstate.next2 = 1;
            piece.pushBack(qstate);

            if (piecesize.atleast == 0 && piece.get(2).type != Consts.ST_BACKREFERENCE) {
                useCounter = true;
            } else {
                qstate.charNum = Consts.ET_DFASTRSK;
            }
        }

        boolean appendAtom = false;
        if (!useCounter) {
            qstate.type = Consts.ST_EPSILON;
            if (quantifier.qIsAsterisk()) {
                // {0,}: nothing to add.
            } else if (quantifier.qIsPlus()) {
                if (qstate.charNum == Consts.ET_CCASTRSK) {
                    pieceWithQuantifier.append(piece);
                    --qstate.atleast;
                } else {
                    long backup = qstate.charNum;
                    qstate.next1 = 2;
                    qstate.next2 = 0;
                    qstate.charNum = Consts.ET_JMPINLP;
                    pieceWithQuantifier.pushBack(qstate);
                    qstate.charNum = backup;
                }
            } else {
                if (qstate.charNum == Consts.ET_CCASTRSK && quantifier.qIsInfinity()) {
                    if (quantifier.atleast <= 6) {
                        for (long i = 0; i < quantifier.atleast; ++i) {
                            pieceWithQuantifier.append(piece);
                        }
                        qstate.atleast = 0;
                        appendAtom = true;
                    } else {
                        qstate.atmost = qstate.atleast;
                    }
                }
                if (!appendAtom) {
                    useCounter = true;
                }
            }
        }
        if (useCounter) {
            // USE_COUNTER (srell.hpp:18510-18539).
            if (numberOfCounters > Consts.MAX_U32VALUE) {
                return setError(Consts.ERROR_COMPLEXITY);
            }
            qstate.charNum = numberOfCounters++;

            qstate.type = Consts.ST_SAVE_AND_RESET_COUNTER;
            qstate.next1 = 2;
            qstate.next2 = 1;
            pieceWithQuantifier.pushBack(qstate);

            qstate.type = Consts.ST_RESTORE_COUNTER;
            qstate.next1 = 0;
            qstate.next2 = 0;
            pieceWithQuantifier.pushBack(qstate);

            qstate.type = Consts.ST_DECREMENT_COUNTER;
            piece.insert(0, qstate);

            qstate.next1 = 2;
            qstate.next2 = piece.get(1).isCharacterOrClass() ? 0 : 1;
            qstate.type = Consts.ST_INCREMENT_COUNTER;
            piece.insert(0, qstate);

            qstate.type = Consts.ST_CHECK_COUNTER;
        }

        // APPEND_ATOM (srell.hpp:18542-18570).
        for (;;) {
            int pieceSize = piece.size();
            State laststate = piece.get(pieceSize - 1);
            laststate.qCopy(qstate);
            laststate.next1 = -pieceSize;

            qstate.next1 = 1;
            qstate.next2 = pieceSize + 1;
            if (quantifier.isGreedy == 0) {
                qstate.next1 = qstate.next2;
                qstate.next2 = 1;
            }
            pieceWithQuantifier.pushBack(qstate);
            pieceWithQuantifier.append(piece);

            if (qstate.atmost != quantifier.atmost) {
                qstate.type = Consts.ST_EPSILON;
                qstate.charNum = Consts.ET_CCASTRSK;
                qstate.atleast = 0;
                qstate.atmost = quantifier.atmost;
                piece.erase(0, pieceSize - 1);
                continue;
            }
            break;
        }
        return true;
    }

    /** {@code parse_unicharset} (srell.hpp:18578-18795): after '['. */
    private boolean parseUnicharset(PosData basepos, Cvars cvars) {
        if (cur == end) {
            return setError(Consts.ERROR_BRACK);
        }
        final int opInit = 0;
        final int opFirstcc = 1;
        final int opUnion = 2;
        final int opIntersection = 3;
        final int opSubtraction = 4;

        boolean isUmode = !cvars.isVmode();
        boolean invert = false;
        if (at(cur) == '^') {
            ++cur;
            invert = true;
        }
        int otype = opInit;
        PosData newpos = new PosData();
        long crFirst;
        long crSecond;
        State castate = new State();

        for (;;) {
            if (cur == end) {
                return setError(Consts.ERROR_BRACK);
            }
            if (at(cur) == ']') {
                break;
            }
            boolean skipOperator = false;
            if (!isUmode) {
                long next2chars = Consts.INVALID_U32VALUE;
                if (cur + 1 != end && at(cur) == at(cur + 1)) {
                    long c = at(cur);
                    if (c == '&' || c == '!' || c == '#' || c == '$' || c == '%' || c == '*' || c == '+'
                            || c == ',' || c == '.' || c == ':' || c == ';' || c == '<' || c == '='
                            || c == '>' || c == '?' || c == '@' || c == '^' || c == '`' || c == '~' || c == '-') {
                        next2chars = c;
                    }
                }
                switch (otype) {
                    case opIntersection:
                        if (next2chars != '&') {
                            return setError(Consts.ERROR_OPERATOR);
                        }
                        cur += 2;
                        break;
                    case opSubtraction:
                        if (next2chars != '-') {
                            return setError(Consts.ERROR_OPERATOR);
                        }
                        cur += 2;
                        break;
                    case opFirstcc:
                        if (next2chars == '&') {
                            otype = opIntersection;
                        } else if (next2chars == '-') {
                            otype = opSubtraction;
                        } else if (next2chars == Consts.INVALID_U32VALUE) {
                            break;
                        } else {
                            return setError(Consts.ERROR_OPERATOR);
                        }
                        cur += 2;
                        break;
                    default:
                        if (next2chars != Consts.INVALID_U32VALUE) {
                            return setError(Consts.ERROR_OPERATOR);
                        }
                }
            }
            // AFTER_OPERATOR (srell.hpp:18678); re-entered from the "a--" subtraction below.
            for (;;) {
                if (cur == end) {
                    return setError(Consts.ERROR_BRACK);
                }
                castate.reset();
                if (!isUmode && at(cur) == '[') {
                    if (++cvars.depth > Consts.MAX_DEPTH) {
                        return setError(Consts.ERROR_COMPLEXITY);
                    }
                    ++cur;
                    if (!parseUnicharset(newpos, cvars)) {
                        return false;
                    }
                    --cvars.depth;
                } else if (!getClassatom(newpos, castate, cvars, false)) {
                    return false;
                }
                if (cur == end) {
                    return setError(Consts.ERROR_BRACK);
                }
                if (otype == opInit) {
                    otype = opFirstcc;
                } else if (otype == opFirstcc) {
                    otype = opUnion;
                }
                skipOperator = false;
                if (castate.type == Consts.ST_CHARACTER_CLASS) {
                    if (isUmode && cur != end && at(cur) == '-') {
                        if ((cur + 1) != end && at(cur + 1) != ']') {
                            return setError(Consts.ERROR_RANGE);
                        }
                    }
                } else if (castate.type == Consts.ST_CHARACTER) {
                    if (!newpos.hasData()) {
                        crFirst = castate.charNum;
                        crSecond = castate.charNum;
                        if (otype <= opUnion) {
                            if (at(cur) == '-' && (cur + 1) != end && at(cur + 1) != ']') {
                                ++cur;
                                if (!isUmode && otype < opUnion && at(cur) == '-') {
                                    otype = opSubtraction;
                                    ++cur;
                                    basepos.ranges.join((int) crFirst, (int) crSecond);
                                    skipOperator = true;
                                }
                                if (!skipOperator) {
                                    if (!getClassatom(newpos, castate, cvars, true)) {
                                        return false;
                                    }
                                    otype = opUnion;
                                    crSecond = castate.charNum;
                                    if (!(crFirst <= crSecond)) {
                                        return setError(Consts.ERROR_RANGE);
                                    }
                                }
                            }
                        }
                        if (!skipOperator) {
                            newpos.ranges.join((int) crFirst, (int) crSecond);
                            if (cvars.isIcase()) {
                                newpos.ranges.makeCaseunfoldedcharset();
                            }
                        }
                    }
                }
                if (skipOperator) {
                    continue; // goto AFTER_OPERATOR
                }
                break;
            }
            if (isUmode) {
                basepos.ranges.merge(newpos.ranges);
            } else {
                switch (otype) {
                    case opUnion:
                        basepos.doUnion(newpos);
                        break;
                    case opIntersection:
                        basepos.doAnd(newpos);
                        break;
                    case opSubtraction:
                        basepos.doSubtract(newpos);
                        break;
                    default:
                        basepos.swap(newpos);
                }
            }
        }
        ++cur;
        if (invert) {
            if (basepos.mayContainStrings()) {
                return setError(Consts.ERROR_COMPLEMENT);
            }
            basepos.ranges.negation();
        }
        return true;
    }

    /** {@code get_classatom} (srell.hpp:18797-18931): one class atom. */
    private boolean getClassatom(PosData pos, State castate, Cvars cvars, boolean noCcesc) {
        pos.clear();
        castate.charNum = at(cur++);
        long c = castate.charNum;
        if (c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '-' || c == '|') {
            return !cvars.isVmode() ? true : setError(Consts.ERROR_NOESCAPE);
        } else if (c != '\\') {
            return true;
        }
        if (cur == end) {
            return setError(Consts.ERROR_ESCAPE);
        }
        castate.charNum = at(cur++);
        c = castate.charNum;
        if (c == 'b') {
            castate.charNum = 0x08;
            return true;
        } else if (c == '-') {
            return true;
        } else if (c == '&' || c == '!' || c == '#' || c == '%' || c == ',' || c == ':' || c == ';' || c == '<'
                || c == '=' || c == '>' || c == '@' || c == '`' || c == '~') {
            if (cvars.isVmode()) {
                return true;
            }
        } else if (c == 'q') {
            if (cvars.isVmode() && !noCcesc) {
                if (cur == end || at(cur) != '{') {
                    return setError(Consts.ERROR_ESCAPE);
                }
                LongArray seqs = new LongArray();
                LongArray curseq = new LongArray();
                PosData dummypos = new PosData();
                State castate2 = new State();
                ++cur;
                for (;;) {
                    if (cur == end) {
                        return setError(Consts.ERROR_ESCAPE);
                    }
                    if (at(cur) == '|' || at(cur) == '}') {
                        int seqlen = curseq.size();
                        if (seqlen <= 1) {
                            seqs.pushBack(2);
                            seqs.pushBack(seqlen != 0 ? curseq.get(0) : Consts.CCSTR_EMPTY);
                        } else {
                            seqs.pushBack(seqlen + 1);
                            seqs.append(curseq);
                        }
                        if (at(cur) == '}') {
                            break;
                        }
                        curseq.clear();
                        ++cur;
                    } else {
                        castate2.reset();
                        if (!getClassatom(dummypos, castate2, cvars, true)) {
                            return false;
                        }
                        curseq.pushBack(castate2.charNum);
                    }
                }
                ++cur;
                pos.splitSeqsAndRanges(seqs, cvars.isIcase(), cvars.isBack());
                return true;
            }
        }
        return translateEscape(pos, castate, noCcesc, cvars);
    }

    /** {@code translate_escape} (srell.hpp:18933-19145): the escape after '\', its letter in {@code eastate.charNum}. */
    private boolean translateEscape(PosData pos, State eastate, boolean noCcesc, Cvars cvars) {
        if (!noCcesc) {
            long c = eastate.charNum;
            boolean predef = true;
            if (c == 'D' || c == 'd') {
                if (c == 'D') {
                    eastate.flags = Consts.IS_NOT;
                }
                eastate.charNum = CharacterClass.DIGIT;
            } else if (c == 'S' || c == 's') {
                if (c == 'S') {
                    eastate.flags = Consts.IS_NOT;
                }
                eastate.charNum = CharacterClass.SPACE;
            } else if (c == 'W' || c == 'w') {
                if (c == 'W') {
                    eastate.flags = Consts.IS_NOT;
                }
                eastate.charNum = !cvars.isIcase() ? CharacterClass.WORD : CharacterClass.ICASE_WORD;
            } else if (c == 'P' || c == 'p') {
                if (c == 'P') {
                    eastate.flags = Consts.IS_NOT;
                }
                return translateProperty(pos, eastate, cvars);
            } else {
                predef = false;
            }
            if (predef) {
                RangePairs predefclass = characterClass.view(eastate.charNum);
                if (eastate.flags != 0) {
                    predefclass.negation();
                }
                pos.ranges.merge(predefclass);
                eastate.flags = 0;
                eastate.type = Consts.ST_CHARACTER_CLASS;
                return true;
            }
        }
        // CHARACTER_ESCAPE (srell.hpp:19068).
        long c = eastate.charNum;
        if (c == 't') {
            eastate.charNum = 0x09;
        } else if (c == 'n') {
            eastate.charNum = 0x0a;
        } else if (c == 'v') {
            eastate.charNum = 0x0b;
        } else if (c == 'f') {
            eastate.charNum = 0x0c;
        } else if (c == 'r') {
            eastate.charNum = 0x0d;
        } else if (c == 'c') {
            if (cur != end) {
                eastate.charNum = at(cur) | Consts.ASC_ICASE;
                if (eastate.charNum >= 'a' && eastate.charNum <= 'z') {
                    eastate.charNum = at(cur++) & 0x1f;
                    return true;
                }
            }
            return setError(Consts.ERROR_ESCAPE);
        } else if (c == '0') {
            eastate.charNum = 0;
            if (cur != end && at(cur) >= '0' && at(cur) <= '9') {
                return setError(Consts.ERROR_ESCAPE);
            }
        } else if (c == 'x') {
            eastate.charNum = translateNumbers(16, 2, 2, 0xff);
        } else if (c == 'u') {
            eastate.charNum = parseEscapeU();
        } else if (c == '^' || c == '$' || c == '\\' || c == '.' || c == '*' || c == '+' || c == '?' || c == '('
                || c == ')' || c == '[' || c == ']' || c == '{' || c == '}' || c == '|' || c == '/') {
            // SyntaxCharacter and '/': themselves.
        } else {
            eastate.charNum = Consts.INVALID_U32VALUE;
        }
        if (eastate.charNum == Consts.INVALID_U32VALUE) {
            return setError(Consts.ERROR_ESCAPE);
        }
        return true;
    }

    /** The {@code \p{...}} / {@code \P{...}} case of {@code translate_escape} (srell.hpp:18965-19049). */
    private boolean translateProperty(PosData pos, State eastate, Cvars cvars) {
        long[] pname = new long[0];
        long[] pvalue;
        if (cur == end || at(cur) != '{') {
            return setError(Consts.ERROR_PROPERTY);
        }
        ++cur;
        int vbegin = cur;
        boolean digitFound = getPropertyNameOrValue();
        pvalue = java.util.Arrays.copyOfRange(pat, vbegin, cur);
        if (pvalue.length == 0) {
            return setError(Consts.ERROR_PROPERTY);
        }
        if (!digitFound) {
            if (cur == end) {
                return setError(Consts.ERROR_PROPERTY);
            }
            if (at(cur) == '=') {
                pname = pvalue;
                ++cur;
                vbegin = cur;
                getPropertyNameOrValue();
                pvalue = java.util.Arrays.copyOfRange(pat, vbegin, cur);
                if (pvalue.length == 0) {
                    return setError(Consts.ERROR_PROPERTY);
                }
            }
        }
        if (cur == end || at(cur) != '}') {
            return setError(Consts.ERROR_PROPERTY);
        }
        ++cur;
        eastate.charNum = characterClass.getPropertynumber(pname, pvalue);
        if (eastate.charNum == UnicodeProperty.ERROR_PROPERTY) {
            return setError(Consts.ERROR_PROPERTY);
        }
        if (!characterClass.isPos(eastate.charNum)) {
            pos.clear();
            characterClass.loadUpranges(pos.ranges, eastate.charNum);
            if (cvars.isVmode() && cvars.isIcase() && eastate.charNum >= CharacterClass.NUMBER_OF_PREDEFCLS) {
                pos.ranges.makeCaseunfoldedcharset();
            }
            if (eastate.flags != 0) {
                pos.ranges.negation();
                eastate.flags = 0;
            }
            if (!cvars.isVmode() && cvars.isIcase()) {
                pos.ranges.makeCaseunfoldedcharset();
            }
            eastate.type = Consts.ST_CHARACTER_CLASS;
            eastate.qReset(1);
        } else {
            if (!cvars.isVmode()) {
                return setError(Consts.ERROR_PROPERTY);
            }
            LongArray sequences = new LongArray();
            for (long v : characterClass.getPrawdata(eastate.charNum)) {
                sequences.pushBack(v);
            }
            pos.splitSeqsAndRanges(sequences, cvars.isIcase(), cvars.isBack());
            eastate.qSet(pos.lengthFirst, pos.lengthSecond);
            if (eastate.flags != 0) {
                return setError(Consts.ERROR_COMPLEMENT);
            }
        }
        return true;
    }

    /** {@code parse_escape_u} (srell.hpp:19147-19180): after {@code \\u}. */
    private long parseEscapeU() {
        long ucp;
        if (cur == end) {
            return Consts.INVALID_U32VALUE;
        }
        if (at(cur) == '{') {
            ++cur;
            ucp = translateNumbers(16, 1, 0, Consts.UNICODE_MAX_CODEPOINT);
            if (cur == end || at(cur) != '}') {
                return Consts.INVALID_U32VALUE;
            }
            ++cur;
        } else {
            ucp = translateNumbers(16, 4, 4, 0xffff);
            if (ucp >= 0xd800 && ucp <= 0xdbff && (cur + 6) <= end && at(cur) == '\\' && at(cur + 1) == 'u') {
                int saved = cur;
                cur += 2;
                long nextucp = translateNumbers(16, 4, 4, 0xffff);
                int la = cur;
                cur = saved;
                if (nextucp >= 0xdc00 && nextucp <= 0xdfff) {
                    cur = la;
                    ucp = Consts.u32((ucp << 10) + nextucp - 0x35fdc00L);
                }
            }
        }
        return ucp;
    }

    /** {@code get_property_name_or_value} (srell.hpp:19184-19213): advances over [A-Za-z0-9_]; true if a digit was seen. */
    private boolean getPropertyNameOrValue() {
        boolean numberFound = false;
        for (;; ++cur) {
            if (cur == end) {
                break;
            }
            long c = at(cur);
            if (c >= 'A' && c <= 'Z') {
                // letter
            } else if (c >= 'a' && c <= 'z') {
                // letter
            } else if (c == '_') {
                // underscore
            } else if (c >= '0' && c <= '9') {
                numberFound = true;
            } else {
                break;
            }
        }
        return numberFound;
    }

    /** {@code get_groupname} (srell.hpp:19219-19269): the name up to '>' (consumed); "" (and an error) when invalid. */
    private java.lang.String getGroupname(Cvars cvars) {
        StringBuilder groupname = new StringBuilder();
        for (;;) {
            if (cur == end) {
                groupname.setLength(0);
                break;
            }
            long curchar = at(cur++);
            if (curchar == '>') {
                break;
            }
            if (curchar == '\\' && cur != end && at(cur) == 'u') {
                ++cur;
                curchar = parseEscapeU();
            }
            if (!IdChecker.isIdentifier(curchar, groupname.length() != 0)) {
                curchar = Consts.INVALID_U32VALUE;
            }
            if (curchar == Consts.INVALID_U32VALUE) {
                groupname.setLength(0);
                break;
            }
            // utf_traits_core::to_codeunits: one unit, the code point cast to char16_t.
            groupname.append((char) curchar);
        }
        if (groupname.length() == 0) {
            setError(Consts.ERROR_ESCAPE);
        }
        return groupname.toString();
    }

    /** {@code transform_seqdata} (srell.hpp:19272-19440): a class with strings as alternatives. */
    private void transformSeqdata(StateArray piece, PosData pos) {
        int seqlen = pos.indices.size();
        State castate = new State();
        castate.reset(Consts.ST_CHARACTER_CLASS);
        castate.charNum = characterClass.registerNewclass(pos.ranges);

        if (seqlen > 0) {
            boolean hasEmpty = pos.hasEmpty();
            boolean hooked = false;
            int prevbranchEnd = 0;
            State branchstate = new State();
            State jumpstate = new State();
            StateArray branch = new StateArray();

            branch.resize(seqlen);
            for (int i = 0; i < seqlen; ++i) {
                branch.get(i).reset();
            }
            branchstate.reset(Consts.ST_EPSILON, Consts.ET_ALT);
            jumpstate.reset(Consts.ST_EPSILON, Consts.ET_BRNCHEND);

            for (--seqlen; seqlen >= 2; --seqlen) {
                long offset = pos.indices.get(seqlen);
                long seqend = pos.indices.get(seqlen - 1);
                if (offset != seqend) {
                    branch.shrink(seqlen + 1);
                    branch.put(seqlen, jumpstate);
                    for (int count = 0; offset < seqend; ++offset) {
                        long seqch = pos.seqs.get((int) offset);
                        State ost = branch.get(count++);
                        ost.charNum = seqch & Consts.CF_CHAR;
                        ost.flags = (seqch & Consts.CFOLDED) != 0 ? Consts.SF_ICASE : 0;
                        nfaStates.get(0).flags |= ost.flags;
                        if (count == seqlen) {
                            int bpos = 0;
                            boolean skipAppend = false;
                            for (int ppos = 0; ppos < piece.size();) {
                                if (bpos + 1 == branch.size()) {
                                    piece.pushBack(piece.get(ppos));
                                    State pst = piece.get(ppos);
                                    pst.reset(Consts.ST_EPSILON, Consts.ET_ALT);
                                    pst.next1 = piece.size() - ppos - 1;
                                    pst.next2 = prevbranchEnd - ppos;
                                    pst.flags |= Consts.HOOKING;
                                    hooked = true;
                                    State bst = piece.get(piece.size() - 1);
                                    bst.next1 = bst.next1 - pst.next1;
                                    bst.next2 = bst.next2 != 0 ? (bst.next2 - pst.next1) : 0;
                                    bst.flags |= Consts.HOOKEDLAST;
                                    skipAppend = true;
                                    break;
                                }
                                State pst = piece.get(ppos);
                                if (pst.charNum == branch.get(bpos).charNum) {
                                    ++bpos;
                                    ppos += pst.next1;
                                } else if (pst.next2 != 0) {
                                    ppos += pst.next2;
                                } else {
                                    pst.next2 = piece.size() - ppos;
                                    break;
                                }
                            }
                            if (!skipAppend) {
                                int alen = branch.size() - bpos;
                                if (piece.size() != 0) {
                                    piece.get(prevbranchEnd).next1 = piece.size() + alen - 1 - prevbranchEnd;
                                }
                                piece.append(branch, bpos, alen);
                                prevbranchEnd = piece.size() - 1;
                            }
                            // SKIP_APPEND
                            count = 0;
                        }
                    }
                }
            }
            if (piece.size() != 0) {
                State laststate = piece.get(prevbranchEnd);
                laststate.next1 = piece.size() + (hasEmpty ? 2 : 1) - prevbranchEnd;
                branchstate.next2 = piece.size() + 1;
                piece.insert(0, branchstate);
            }
            if (hasEmpty) {
                branchstate.next2 = 2;
                piece.pushBack(branchstate);
            }
            piece.pushBack(castate);

            branchstate.charNum = Consts.ET_NCGOPEN;
            branchstate.next1 = 1;
            branchstate.next2 = 0;
            branchstate.qSet(1, 0);
            piece.insert(0, branchstate);

            branchstate.charNum = Consts.ET_NCGCLOSE;
            branchstate.atmost = 1;
            piece.pushBack(branchstate);

            if (hooked) {
                reorderPiece(piece);
            }
        }
    }

    /**
     * {@code translate_numbers} (srell.hpp:19442-19481): reads digits of {@code radix} at
     * {@code cur} (at most {@code maxsize}, 0 for no limit) while the value stays at most
     * {@code maxvalue} in 32-bit arithmetic; {@code invalid_u32value} if fewer than {@code minsize}.
     */
    private long translateNumbers(long radix, long minsize, long maxsize, long maxvalue) {
        long count = 0;
        long u32value = 0;
        long num;
        for (; maxsize == 0 || count < maxsize; ++cur, ++count) {
            if (cur == end) {
                break;
            }
            long ch = at(cur);
            if (ch >= '0' && ch <= '9') {
                num = ch - '0';
            } else if (radix == 16) {
                ch |= Consts.ASC_ICASE;
                if (ch >= 'a' && ch <= 'f') {
                    num = ch - 'a' + 10;
                } else {
                    break;
                }
            } else {
                break;
            }
            long nextvalue = Consts.u32(u32value * radix + num);
            if (nextvalue > maxvalue || nextvalue < u32value) {
                break;
            }
            u32value = nextvalue;
        }
        if (count >= minsize) {
            return u32value;
        }
        return Consts.INVALID_U32VALUE;
    }

    /** {@code check_backreferences} (srell.hpp:19483-19585). */
    private boolean checkBackreferences(Cvars cvars) {
        int orgsize = nfaStates.size();
        boolean[] gnoFound = new boolean[(int) numberOfBrackets];
        StateArray additions = new StateArray();

        for (int backrefpos = 1; backrefpos < orgsize; ++backrefpos) {
            State brs = nfaStates.get(backrefpos);
            if (brs.type == Consts.ST_ROUNDBRACKET_CLOSE) {
                gnoFound[(int) brs.charNum] = true;
            } else if (brs.type == Consts.ST_BACKREFERENCE) {
                long backrefno = brs.charNum;
                boolean remove = false;
                if ((brs.flags & Consts.BACKREFNO_UNRESOLVED) != 0) {
                    if (backrefno > cvars.unresolvedGnames.size()) {
                        return setError(Consts.ERROR_BACKREF);
                    }
                    brs.flags &= ~Consts.BACKREFNO_UNRESOLVED;
                    int list = namedcaptures.find(cvars.unresolvedGnames.name(backrefno));
                    if (list < 0 || namedcaptures.at(list) < 1) {
                        return setError(Consts.ERROR_BACKREF);
                    }
                    long num = namedcaptures.at(list);
                    State newbrs = brs.copy();
                    for (int ino = 1; ino <= num; ++ino) {
                        long gno = namedcaptures.at(list + ino);
                        if (gnoFound[(int) gno]) {
                            newbrs.charNum = gno;
                            additions.pushBack(newbrs);
                        }
                    }
                    if (additions.size() == 0) {
                        remove = true;
                    } else {
                        brs.charNum = additions.get(0).charNum;
                        additions.erase(0);
                        if (additions.size() != 0) {
                            int next1abs = backrefpos + brs.next1;
                            int next2abs = backrefpos + brs.next2;
                            brs.next1 = nfaStates.size() - backrefpos;
                            brs.next2 = nfaStates.size() - backrefpos;
                            brs.flags |= Consts.HOOKING;
                            int lastabs = nfaStates.size() + additions.size() - 1;
                            State laststate = additions.back();
                            laststate.flags |= Consts.HOOKEDLAST;
                            laststate.next1 = next1abs - lastabs;
                            laststate.next2 = next2abs - lastabs;
                            nfaStates.append(additions);
                            additions.clear();
                        }
                    }
                } else {
                    if (backrefno >= numberOfBrackets) {
                        return setError(Consts.ERROR_BACKREF);
                    }
                    if (!gnoFound[(int) backrefno]) {
                        remove = true;
                    }
                }
                if (remove) {
                    // REMOVE_BACKREF (srell.hpp:19561-19577).
                    if (brs.next1 == -1) {
                        State prevstate = nfaStates.get(backrefpos + brs.next1);
                        if (prevstate.isAsteriskOrPlusForOnelenAtom()) {
                            prevstate.next1 = 2;
                            prevstate.next2 = 0;
                            prevstate.charNum = Consts.ET_FMRBCKRF;
                        }
                    }
                    brs.type = Consts.ST_EPSILON;
                    brs.next2 = 0;
                    brs.charNum = Consts.ET_FMRBCKRF;
                }
            }
        }
        if (orgsize != nfaStates.size()) {
            reorderPiece(nfaStates);
        }
        return true;
    }

    /** {@code create_firstchar_class} (srell.hpp:19589-19695). */
    private void createFirstcharClass() {
        RangePairs fcc = new RangePairs();
        boolean canbe0length = gatherNextchars(fcc, nfaStates.get(0).next1, 0, false);
        if (canbe0length) {
            fcc.setSolerange(0, (int) Consts.UNICODE_MAX_CODEPOINT);
        }
        nfaStates.get(0).isGreedy = characterClass.registerNewclass(fcc);

        long entrycu = Consts.MAX_U32VALUE;
        long cu2 = 0;
        final long maxcp = 0xFFFF;
        for (int i = 0; i < fcc.size(); ++i) {
            long rf = fcc.first[i];
            long rs = fcc.second[i];
            if (rf > maxcp) {
                break;
            }
            long maxr2 = rs <= maxcp ? rs : maxcp;
            long r1 = rf;
            for (; r1 <= maxr2;) {
                long cu1 = r1 & 0xFFFF;
                long r2 = (maxcp + 1) - 1;
                if (r2 > maxr2) {
                    r2 = maxr2;
                }
                cu2 = r2 & 0xFFFF;
                for (long cu = cu1; cu <= cu2; ++cu) {
                    firstcharClassBs[(int) cu] = true;
                }
                if (entrycu != Consts.INVALID_U32VALUE) {
                    if (cu1 == cu2 && (entrycu == cu1 || entrycu == Consts.MAX_U32VALUE)) {
                        entrycu = cu1;
                    } else {
                        entrycu = Consts.INVALID_U32VALUE;
                    }
                }
                if (r2 == maxr2) {
                    break;
                }
                r1 = r2 + 1;
            }
        }
        if (entrycu < Consts.MAX_U32VALUE) {
            ++entrycu;
        } else {
            entrycu = 0;
        }
        nfaStates.get(0).charNum = entrycu;
    }

    /** {@code gather_nextchars} (srell.hpp:19698-19786): the characters that can come first from {@code pos}. */
    private boolean gatherNextchars(RangePairs nextcharclass, int pos, boolean[] checked, long bracketNumber,
            boolean subsequent) {
        boolean canbe0length = false;
        for (;;) {
            State state = nfaStates.get(pos);
            if (checked[pos]) {
                break;
            }
            checked[pos] = true;
            if (state.next2 != 0
                    && (state.type != Consts.ST_INCREMENT_COUNTER)
                    && (state.type != Consts.ST_SAVE_AND_RESET_COUNTER)
                    && (state.type != Consts.ST_ROUNDBRACKET_OPEN)
                    && (state.type != Consts.ST_ROUNDBRACKET_CLOSE || state.charNum != bracketNumber)
                    && (state.type != Consts.ST_REPEAT_IN_PUSH)
                    && (state.type != Consts.ST_BACKREFERENCE || (state.next1 != state.next2))
                    && (state.type != Consts.ST_LOOKAROUND_OPEN)) {
                if (gatherNextchars(nextcharclass, pos + state.next2, checked, bracketNumber, subsequent)) {
                    canbe0length = true;
                }
            }
            switch (state.type) {
                case Consts.ST_CHARACTER:
                    if ((state.flags & Consts.SF_ICASE) == 0) {
                        nextcharclass.join((int) state.charNum, (int) state.charNum);
                    } else {
                        long[] table = new long[UnicodeTables.REV_MAXSET];
                        int setnum = CaseFolding.doCaseunfolding(table, state.charNum);
                        for (int j = 0; j < setnum; ++j) {
                            nextcharclass.join((int) table[j], (int) table[j]);
                        }
                    }
                    return canbe0length;

                case Consts.ST_CHARACTER_CLASS:
                    nextcharclass.merge(characterClass.view(state.charNum));
                    return canbe0length;

                case Consts.ST_BACKREFERENCE: {
                    int nextpos = findNext1OfBracketopen(state.charNum);
                    gatherNextchars(nextcharclass, nextpos, state.charNum, subsequent);
                    break;
                }

                case Consts.ST_EOL:
                case Consts.ST_BOL:
                case Consts.ST_BOUNDARY:
                    if (subsequent) {
                        nextcharclass.setSolerange(0, (int) Consts.UNICODE_MAX_CODEPOINT);
                    }
                    break;

                case Consts.ST_LOOKAROUND_OPEN:
                    if (state.flags == 0 && state.isGreedy == 0) {
                        gatherNextchars(nextcharclass, pos + 2, checked, 0, subsequent);
                    } else if (subsequent) {
                        nextcharclass.setSolerange(0, (int) Consts.UNICODE_MAX_CODEPOINT);
                    }
                    break;

                case Consts.ST_ROUNDBRACKET_CLOSE:
                    if (state.charNum != bracketNumber) {
                        break;
                    }
                    return true;

                case Consts.ST_SUCCESS:
                    return true;

                default:
            }
            if (state.next1 != 0) {
                pos += state.next1;
            } else {
                break;
            }
        }
        return canbe0length;
    }

    private boolean gatherNextchars(RangePairs nextcharclass, int pos, long bracketNumber, boolean subsequent) {
        boolean[] checked = new boolean[nfaStates.size()];
        return gatherNextchars(nextcharclass, pos, checked, bracketNumber, subsequent);
    }

    /** {@code find_next1_of_bracketopen} (srell.hpp:19796-19806). */
    private int findNext1OfBracketopen(long bracketno) {
        for (int no = 0; no < nfaStates.size(); ++no) {
            State state = nfaStates.get(no);
            if (state.type == Consts.ST_ROUNDBRACKET_OPEN && state.charNum == bracketno) {
                return no + state.next1;
            }
        }
        return 0;
    }

    /**
     * {@code finalise} (srell.hpp:19808-19850): turns the relative {@code next1}/{@code next2} into
     * state indexes ({@link Program} holds them; -1 is the C++ NULL) and icase characters into
     * {@code st_characteri}.
     */
    Program finalise(boolean hasFcc) {
        Program p = new Program(this, hasFcc);
        program = p;
        return p;
    }

    /** The program {@link #finalise} made. */
    Program program;

    /**
     * {@link #reorderPiece} found that the native code would leave an uninitialised state (see
     * there). Where the native step is an optimisation the port drops that step instead, keeping
     * the states from before it, so the pattern still matches as written; elsewhere the pattern
     * is rejected.
     */
    private static final class UndefinedReorder extends RuntimeException {
        private static final long serialVersionUID = 1L;

        UndefinedReorder() {
            super("SRELL reorder_piece: not a permutation", null, false, false);
        }
    }

    /** A deep copy of the state array, to undo an optimisation step. */
    private StateArray snapshot() {
        StateArray copy = new StateArray();
        copy.append(nfaStates);
        return copy;
    }

    /** {@code optimise} (srell.hpp:19852-19888). */
    private boolean optimise(Cvars cvars) {
        boolean needsPrefilter = bmdata == null && (soflags & Consts.STICKY) == 0;
        StateArray before = snapshot();
        try {
            branchOptimisation2();
        } catch (UndefinedReorder e) {
            nfaStates = before;
        }
        if (needsPrefilter) {
            findBetterEs(1, cvars);
        }
        before = snapshot();
        int classes = characterClass.posSize;
        int classRanges = characterClass.charClass.size;
        try {
            asteriskOptimisation();
        } catch (UndefinedReorder e) {
            nfaStates = before;
            characterClass.posSize = classes;
            characterClass.charClass.size = classRanges;
        }
        branchOptimisation();
        if (needsPrefilter) {
            createFirstcharClass();
        }
        skipEpsilon();
        return needsPrefilter;
    }

    /** {@code skip_epsilon} (srell.hpp:19892-19904). */
    private void skipEpsilon() {
        for (int pos = 0; pos < nfaStates.size(); ++pos) {
            State state = nfaStates.get(pos);
            if (state.next1 != 0) {
                state.next1 = skipNonbranchEpsilon(pos + state.next1) - pos;
            }
            if (state.next2 != 0) {
                state.next2 = skipNonbranchEpsilon(pos + state.next2) - pos;
            }
        }
    }

    /** {@code skip_nonbranch_epsilon} (srell.hpp:19906-19920). */
    private int skipNonbranchEpsilon(int pos) {
        for (;;) {
            State state = nfaStates.get(pos);
            if (state.type == Consts.ST_EPSILON && state.next2 == 0) {
                pos += state.next1;
                continue;
            }
            break;
        }
        return pos;
    }

    /** {@code asterisk_optimisation} (srell.hpp:19926-20124). */
    private void asteriskOptimisation() {
        int orgsize = nfaStates.size();
        RangePairs removed = new RangePairs();
        RangePairs curcc = new RangePairs();
        RangePairs nextcc = new RangePairs();
        StateArray additions = new StateArray();

        for (int pos = 1; pos < orgsize; ++pos) {
            State curstate = nfaStates.get(pos);
            if ((curstate.type == Consts.ST_CHARACTER || curstate.type == Consts.ST_CHARACTER_CLASS)
                    && !curstate.qIsSame()) {
                int bpos = pos + (curstate.next1 < 0 ? curstate.next1 : (curstate.qIsQuestion() ? -1 : 0));
                if (bpos == pos) {
                    continue;
                }
                State bstate = nfaStates.get(bpos);
                int nextno = bpos + bstate.farnext();
                State bq = bstate; // const re_quantifier &bq = bstate.quantifier
                State orgcur = curstate.copy();
                boolean exclusive = false;

                if (curstate.type == Consts.ST_CHARACTER) {
                    curcc.setSolerange((int) curstate.charNum, (int) curstate.charNum);
                    if ((curstate.flags & Consts.SF_ICASE) != 0) {
                        curcc.makeCaseunfoldedcharset();
                    }
                } else {
                    characterClass.copyTo(curcc, curstate.charNum);
                    if (curcc.size() == 0) {
                        exclusive = true;
                    }
                }
                if (!exclusive) {
                    additions.clear();
                    nextcc.clear();
                    boolean canbe0length = gatherNextchars(nextcc, nextno, 0, true);
                    if (nextcc.size() != 0) {
                        if (!canbe0length || bq.isGreedy != 0) {
                            curcc.splitRanges(removed, nextcc);
                            RangePairs kept = curcc;
                            if (removed.size() == 0) {
                                exclusive = true;
                            } else if (curstate.type == Consts.ST_CHARACTER_CLASS && kept.size() != 0) {
                                curstate.charNum = kept.consistsOfOneCharacter();
                                if (curstate.charNum != Consts.INVALID_U32VALUE) {
                                    if ((curstate.charNum & Consts.CFOLDED) != 0) {
                                        curstate.charNum ^= Consts.CFOLDED;
                                        curstate.flags = Consts.SF_ICASE;
                                        nfaStates.get(0).flags |= curstate.flags;
                                    }
                                    curstate.type = Consts.ST_CHARACTER;
                                } else {
                                    curstate.charNum = characterClass.registerNewclass(kept);
                                }
                                curstate.flags |= (Consts.HOOKING | Consts.BYN2);
                                curstate.next2 = nfaStates.size() - pos;

                                additions.resize(2);
                                State n0 = additions.get(0);
                                State n1 = additions.get(1);

                                n0.reset(Consts.ST_EPSILON, Consts.ET_CCASTRSK);
                                n0.qCopy(bq);
                                n0.next2 = nextno - nfaStates.size();
                                if (n0.isGreedy == 0) {
                                    n0.next1 = n0.next2;
                                    n0.next2 = 1;
                                }
                                n1.reset(Consts.ST_CHARACTER_CLASS, removed.consistsOfOneCharacter());
                                if (n1.charNum != Consts.INVALID_U32VALUE) {
                                    if ((n1.charNum & Consts.CFOLDED) != 0) {
                                        n1.charNum ^= Consts.CFOLDED;
                                        n1.flags = Consts.SF_ICASE;
                                        nfaStates.get(0).flags |= n1.flags;
                                    }
                                    n1.type = Consts.ST_CHARACTER;
                                } else {
                                    n1.charNum = characterClass.registerNewclass(removed);
                                }
                                n1.next1 = (bq.qIsInfinity() ? pos : (pos + curstate.next1)) - nfaStates.size() - 1;
                                n1.flags |= Consts.HOOKEDLAST;
                                exclusive = true;
                            }
                        }
                    } else if (!canbe0length || bq.isGreedy != 0) {
                        exclusive = true;
                    }
                    if (!exclusive) {
                        continue;
                    }
                }
                // IS_EXCLUSIVE (srell.hpp:20049).
                if (bstate.type != Consts.ST_CHECK_COUNTER) {
                    bstate.next1 = 1;
                    bstate.next2 = 0;
                    bstate.charNum = Consts.ET_AOFMRAST;
                    if (curstate.next1 < 0) {
                        curstate.next1 = 0;
                    }
                } else {
                    if (bstate.atleast != 0) {
                        int addpos = nfaStates.size() + additions.size();
                        int srpos = bpos - 2;
                        int rcpos = bpos - 1;
                        State srstate = nfaStates.get(srpos);
                        State rcstate = nfaStates.get(rcpos);

                        if (bstate.atleast <= 4) {
                            orgcur.next1 = 1;
                            orgcur.next2 = 0;
                            orgcur.qReset(1);
                            additions.append(bstate.atleast, orgcur);

                            orgcur.flags |= Consts.HOOKING;
                            orgcur.next1 = addpos - srpos;

                            int movedsrpos = addpos + (int) bstate.atleast - 1;

                            srstate.next1 = bpos - movedsrpos;
                            srstate.next2 = rcpos - movedsrpos;
                            srstate.flags |= Consts.HOOKEDLAST;
                            additions.put(additions.size() - 1, srstate);

                            srstate.set(orgcur);

                            bstate.atmost -= bstate.atleast;
                        } else {
                            additions.append(nfaStates, bpos, 4);

                            srstate.next1 = addpos - srpos;

                            rcstate.flags |= (Consts.HOOKING | Consts.BYN2 | Consts.CLRN2);
                            rcstate.next2 = addpos - rcpos;

                            State flcc = additions.get(additions.size() - 4);
                            if (flcc.isGreedy != 0) {
                                flcc.next2 = bpos - addpos;
                            } else {
                                flcc.next1 = bpos - addpos;
                            }
                            flcc.atmost = flcc.atleast;

                            orgcur.flags |= Consts.HOOKEDLAST;
                            orgcur.atmost = orgcur.atleast;
                            additions.put(additions.size() - 1, orgcur);
                        }
                    }
                    bstate.atleast = bstate.atmost;
                    curstate.atmost -= curstate.atleast;
                    curstate.atleast = 0;
                }
                if (curstate.next2 == 0) {
                    curstate.next2 = nextno - pos;
                }
                nfaStates.append(additions);
            }
        }
        if (orgsize != nfaStates.size()) {
            reorderPiece(nfaStates);
        }
    }

    /** {@code reorder_piece} (srell.hpp:20128-20183): moves each hooked run of states next to its hook. */
    private void reorderPiece(StateArray piece) {
        int n = piece.size();
        long[] newpos = new long[n + 1];
        long offset = 0;
        newpos[n] = n;
        for (int indx = 0; indx < n; ++indx) {
            if (newpos[indx] == 0) {
                newpos[indx] = indx + offset;
                State st = piece.get(indx);
                if ((st.flags & Consts.HOOKING) != 0) {
                    int next1or2;
                    if ((st.flags & Consts.BYN2) != 0) {
                        st.flags ^= Consts.BYN2;
                        next1or2 = st.next2;
                    } else {
                        next1or2 = st.next1;
                    }
                    st.flags ^= Consts.HOOKING;
                    if ((st.flags & Consts.CLRN2) != 0) {
                        st.flags ^= Consts.CLRN2;
                        st.next2 = 0;
                    }
                    for (long i = Consts.u32(indx + next1or2); i < n; ++i) {
                        ++offset;
                        newpos[(int) i] = indx + offset;
                        if ((piece.get((int) i).flags & Consts.HOOKEDLAST) != 0) {
                            piece.get((int) i).flags ^= Consts.HOOKEDLAST;
                            break;
                        }
                    }
                }
            } else {
                --offset;
            }
        }
        // The C++ fills newpiece by newpos without checking that newpos is a permutation. For some
        // patterns branch_optimisation2 hooks states so that it is not (e.g. (?:foo|foobar)baz):
        // two states land in one slot and another slot keeps the uninitialised memory of
        // state_array newpiece(n), after which the native compiler reads garbage states and, in
        // practice, never returns (undefined behaviour in SRELL 4.140). That is detected here.
        boolean[] hit = new boolean[n];
        for (int indx = 0; indx < n; ++indx) {
            long to = newpos[indx];
            if (to < 0 || to >= n || hit[(int) to]) {
                throw new UndefinedReorder();
            }
            hit[(int) to] = true;
        }
        StateArray newpiece = new StateArray();
        newpiece.resize(n);
        for (int indx = 0; indx < n; ++indx) {
            State st = piece.get(indx);
            if (st.next1 != 0) {
                st.next1 = (int) (newpos[indx + st.next1] - newpos[indx]);
            }
            if (st.next2 != 0) {
                st.next2 = (int) (newpos[indx + st.next2] - newpos[indx]);
            }
            newpiece.put((int) newpos[indx], st);
        }
        newpiece.swap(piece);
    }

    /** {@code check_if_backref_used} (srell.hpp:20185-20195). */
    private boolean checkIfBackrefUsed(int pos, long number) {
        for (; pos < nfaStates.size(); ++pos) {
            State state = nfaStates.get(pos);
            if (state.type == Consts.ST_BACKREFERENCE && state.charNum == number) {
                return true;
            }
        }
        return false;
    }

    /** {@code gather_if_char_or_charclass} (srell.hpp:20199-20228). */
    private int gatherIfCharOrCharclass(RangePairs charclass, int pos) {
        for (;;) {
            State cst = nfaStates.get(pos);
            if (cst.next2 != 0) {
                break;
            }
            if (cst.type == Consts.ST_CHARACTER) {
                charclass.setSolerange((int) cst.charNum, (int) cst.charNum);
                if ((cst.flags & Consts.SF_ICASE) != 0) {
                    charclass.makeCaseunfoldedcharset();
                }
                return pos;
            } else if (cst.type == Consts.ST_CHARACTER_CLASS) {
                characterClass.copyTo(charclass, cst.charNum);
                return pos;
            } else if (cst.type == Consts.ST_EPSILON && cst.charNum != Consts.ET_JMPINLP) {
                pos += cst.next1;
            } else {
                break;
            }
        }
        return 0;
    }

    /** {@code branch_optimisation} (srell.hpp:20232-20261). */
    private void branchOptimisation() {
        RangePairs nextcharclass1 = new RangePairs();
        for (int pos = 1; pos < nfaStates.size(); ++pos) {
            State state = nfaStates.get(pos);
            if (state.isAlt()) {
                int nextcharpos = gatherIfCharOrCharclass(nextcharclass1, pos + state.next1);
                if (nextcharpos != 0) {
                    RangePairs nextcharclass2 = new RangePairs();
                    boolean canbe0length = gatherNextchars(nextcharclass2, pos + state.next2, 0, true);
                    if (!canbe0length && !nextcharclass1.isOverlap(nextcharclass2)) {
                        State branch = nfaStates.get(pos);
                        State next1 = nfaStates.get(nextcharpos);
                        next1.next2 = pos + branch.next2 - nextcharpos;
                        branch.next2 = 0;
                        branch.charNum = Consts.ET_BO1FMRBR;
                    }
                }
            }
        }
    }

    /** {@code setup_bmhdata} (srell.hpp:20265-20291). */
    private void setupBmhdata() {
        boolean folded = (nfaStates.get(0).flags & Consts.SF_ICASE) != 0;
        LongArray u32s = new LongArray();
        for (int i = 1; i < nfaStates.size(); ++i) {
            State state = nfaStates.get(i);
            if (state.isNcgroupOpenOrClose()) {
                continue;
            }
            if (state.type != Consts.ST_CHARACTER) {
                return;
            }
            if (folded && (state.flags & Consts.SF_ICASE) == 0
                    && CaseFolding.tryCasefolding(state.charNum) != Consts.INVALID_U32VALUE) {
                return;
            }
            u32s.pushBack(state.charNum);
        }
        if (u32s.size() > 1) {
            bmdata = new Bmh(u32s, folded);
        }
    }

    /** {@code branch_optimisation2} (srell.hpp:20296-20417). */
    private void branchOptimisation2() {
        boolean hooked = false;
        RangePairs basealt1stch = new RangePairs();
        RangePairs nextalt1stch = new RangePairs();

        for (int pos = 1; pos < nfaStates.size(); ++pos) {
            State curstate = nfaStates.get(pos);
            if (curstate.isAlt()) {
                int precharchainpos = pos;
                int n1pos = gatherIfCharOrCharclass(basealt1stch, pos + curstate.next1);
                if (n1pos != 0) {
                    State n1ref = nfaStates.get(n1pos);
                    int n2pos = precharchainpos + curstate.next2;
                    int postcharchainpos = 0;
                    for (;;) {
                        State n2ref = nfaStates.get(n2pos);
                        boolean n2isalt = n2ref.isAlt();
                        int next2next1poso = n2pos + (n2isalt ? n2ref.next1 : 0);
                        int next2next2pos = n2isalt ? n2pos + n2ref.next2 : 0;
                        int next2next1pos = gatherIfCharOrCharclass(nextalt1stch, next2next1poso);
                        if (next2next1pos != 0) {
                            int relation = basealt1stch.relationship(nextalt1stch);
                            if (relation == 0) {
                                State prechainalt = nfaStates.get(precharchainpos);
                                State becomesUnused = nfaStates.get(next2next1pos);
                                int next1next1pos = n1pos + n1ref.next1;
                                becomesUnused.type = Consts.ST_EPSILON;
                                if (next2next2pos != 0) {
                                    becomesUnused.charNum = Consts.ET_BO2FMRBR;
                                    if (postcharchainpos == 0) {
                                        n2ref.next1 = next1next1pos - n2pos;
                                        n2ref.next2 = next2next1pos - n2pos;
                                        n1ref.next1 = n2pos - n1pos;
                                        n1ref.flags |= Consts.HOOKING;
                                        n2ref.flags |= Consts.HOOKEDLAST;
                                        hooked = true;
                                    } else {
                                        State becomesAlt = nfaStates.get(postcharchainpos);
                                        becomesAlt.charNum = Consts.ET_ALT;
                                        becomesAlt.next2 = next2next1pos - postcharchainpos;
                                        n2ref.next2 = 0;
                                        n2ref.charNum = Consts.ET_BO2SKPD;
                                    }
                                    postcharchainpos = next2next1pos;
                                    prechainalt.next2 = next2next2pos - precharchainpos;
                                } else {
                                    if (postcharchainpos == 0) {
                                        becomesUnused.charNum = Consts.ET_ALT;
                                        becomesUnused.next2 = becomesUnused.next1;
                                        becomesUnused.next1 = next1next1pos - next2next1pos;
                                        n1ref.next1 = next2next1pos - n1pos;
                                        n1ref.flags |= Consts.HOOKING;
                                        becomesUnused.flags |= Consts.HOOKEDLAST;
                                        hooked = true;
                                    } else {
                                        State becomesAlt = nfaStates.get(postcharchainpos);
                                        becomesAlt.charNum = Consts.ET_ALT;
                                        becomesAlt.next2 = next2next1pos + becomesUnused.next1 - postcharchainpos;
                                        becomesUnused.charNum = Consts.ET_BO2SKPD;
                                    }
                                    prechainalt.next2 = 0;
                                    prechainalt.charNum = Consts.ET_BO2FMRBR;
                                }
                            } else if (relation == 1) {
                                break;
                            } else {
                                precharchainpos = n2pos;
                            }
                        } else {
                            break;
                        }
                        if (next2next2pos == 0) {
                            break;
                        }
                        n2pos = next2next2pos;
                    }
                }
            }
        }
        if (hooked) {
            reorderPiece(nfaStates);
        }
    }

    /** {@code has_obstacle_to_reverse} (srell.hpp:20422-20467). */
    private boolean hasObstacleToReverse(int pos, int end, boolean checkOptseq) {
        for (; pos < end;) {
            State s = nfaStates.get(pos);
            if (s.type == Consts.ST_EPSILON) {
                if (s.charNum == Consts.ET_ALT) {
                    return true;
                }
                if (checkOptseq) {
                    if (s.charNum == Consts.ET_JMPINLP) {
                        pos += s.next1;
                        continue;
                    }
                    if (s.charNum == Consts.ET_DFASTRSK && !nfaStates.get(pos + s.nearnext()).isCharacterOrClass()) {
                        return true;
                    }
                }
            } else if (s.type == Consts.ST_BACKREFERENCE) {
                return true;
            } else if (s.type == Consts.ST_LOOKAROUND_OPEN) {
                return true;
            } else if (checkOptseq && s.type == Consts.ST_CHECK_COUNTER) {
                if (s.atleast == 0 && !nfaStates.get(pos + 3).isCharacterOrClass()) {
                    return true;
                }
                pos += 3;
                continue;
            }
            ++pos;
        }
        return false;
    }

    private int skipBracket(long no, StateArray nfas, int pos) {
        return findPair(Consts.ST_ROUNDBRACKET_CLOSE, nfas, no, pos);
    }

    private int skip0widthChecker(long no, StateArray nfas, int pos) {
        return findPair(Consts.ST_CHECK_0_WIDTH_REPEAT, nfas, no, pos);
    }

    /** {@code find_pair} (srell.hpp:20479-20489). */
    private static int findPair(int type, StateArray nfas, long no, int pos) {
        for (++pos; pos < nfas.size(); ++pos) {
            State s = nfas.get(pos);
            if (s.type == type && s.charNum == no) {
                return pos;
            }
        }
        return 0;
    }

    /** {@code skip_group} (srell.hpp:20491-20511). */
    private static int skipGroup(StateArray nfas, int pos) {
        long depth = 1;
        for (++pos; pos < nfas.size(); ++pos) {
            State s = nfas.get(pos);
            if (s.type == Consts.ST_EPSILON) {
                if (s.charNum == Consts.ET_NCGOPEN) {
                    ++depth;
                } else if (s.charNum == Consts.ET_NCGCLOSE) {
                    if (--depth == 0) {
                        return pos;
                    }
                }
            }
        }
        return 0;
    }

    /** {@code create_rewinder} (srell.hpp:20513-20547). */
    private boolean createRewinder(int end, int needsRerun, Cvars cvars) {
        StateArray newNfas = new StateArray();
        State rwstate = new State();
        if (!reverseAtoms(newNfas, nfaStates, 1, end, cvars) || newNfas.size() == 0) {
            return false;
        }
        rwstate.reset(Consts.ST_LOOKAROUND_POP, '=');
        rwstate.atmost = 0;
        newNfas.insert(0, rwstate);

        rwstate.type = Consts.ST_LOOKAROUND_OPEN;
        rwstate.next1 = end + newNfas.size() + 2 - 1;
        rwstate.next2 = 1;
        rwstate.isGreedy = needsRerun != 0 ? 3 : 2;
        newNfas.insert(0, rwstate);

        rwstate.type = Consts.ST_LOOKAROUND_CLOSE;
        rwstate.next1 = 0;
        rwstate.next2 = 0;
        newNfas.append(1, rwstate);

        nfaStates.insert(1, newNfas);
        nfaStates.get(0).next2 = newNfas.size() + 1;
        return true;
    }

    /** {@code reverse_atoms} (srell.hpp:20549-20698). */
    private boolean reverseAtoms(StateArray revNfas, StateArray nfas, int cur, int send, Cvars cvars) {
        int orglen = send - cur;
        StateArray atomseq = new StateArray();
        StateArray revgrp = new StateArray();
        State epsilon = new State();
        epsilon.reset(Consts.ST_EPSILON, Consts.ET_RVFMRCG);
        revNfas.clear();

        for (; cur < send;) {
            State state = nfas.get(cur);
            if (state.type == Consts.ST_EPSILON) {
                if (state.isNcgroupOpenOrClose()) {
                    revNfas.insert(0, epsilon);
                    ++cur;
                    continue;
                }
            } else if (state.type == Consts.ST_ROUNDBRACKET_OPEN) {
                atomseq.clear();
                atomseq.pushBack(epsilon);
                atomseq.pushBack(epsilon);
                revNfas.insert(0, atomseq);
                cur += 2;
                continue;
            } else if (state.type == Consts.ST_ROUNDBRACKET_CLOSE) {
                revNfas.insert(0, epsilon);
                cur += 1;
                continue;
            }
            int boundary = findAtomBoundary(nfas, cur, send, false);
            if (boundary == 0 || cur == boundary) {
                return false;
            }
            atomseq.clear();
            atomseq.append(nfas, cur, boundary - cur);

            for (int pos = 0; pos < atomseq.size(); ++pos) {
                State s = atomseq.get(pos);
                if (s.type == Consts.ST_ROUNDBRACKET_OPEN) {
                    if (!cvars.backrefUsed || !checkIfBackrefUsed(pos + 1, s.charNum)) {
                        int rbend = skipBracket(s.charNum, atomseq, pos);
                        if (rbend != 0) {
                            pos += 2;
                            if (reverseAtoms(revgrp, atomseq, pos, rbend, cvars)) {
                                if (s.isGreedy != 0) {
                                    atomseq.get(pos - 2).reset(Consts.ST_EPSILON, Consts.ET_MFRFMRCG);
                                    atomseq.get(pos - 1).reset(Consts.ST_EPSILON, Consts.ET_MFRFMRCG);
                                    atomseq.get(rbend).type = Consts.ST_EPSILON;
                                    atomseq.get(rbend).charNum = Consts.ET_MFRFMRCG;
                                    atomseq.get(rbend).next2 = 0;
                                } else {
                                    State bro = atomseq.get(pos - 2);
                                    State brp = atomseq.get(pos - 1);
                                    State brc = atomseq.get(rbend);
                                    bro.type = Consts.ST_REPEAT_IN_PUSH;
                                    brp.type = Consts.ST_REPEAT_IN_POP;
                                    brc.type = Consts.ST_CHECK_0_WIDTH_REPEAT;
                                    if (numberOfRepeats > Consts.MAX_U32VALUE) {
                                        return false;
                                    }
                                    bro.charNum = numberOfRepeats;
                                    brp.charNum = numberOfRepeats;
                                    brc.charNum = numberOfRepeats;
                                    ++numberOfRepeats;
                                }
                                atomseq.replace(pos, rbend - pos, revgrp);
                                pos = rbend;
                                continue;
                            }
                        }
                    }
                    return false;
                } else if (s.type == Consts.ST_EPSILON) {
                    if (s.charNum == Consts.ET_NCGOPEN) {
                        int grend = skipGroup(atomseq, pos);
                        if (grend != 0) {
                            ++pos;
                            if (reverseAtoms(revgrp, atomseq, pos, grend, cvars)) {
                                atomseq.replace(pos, grend - pos, revgrp);
                                pos = grend;
                                continue;
                            }
                        }
                        return false;
                    } else if ((s.charNum == Consts.ET_CCASTRSK || s.charNum == Consts.ET_DFASTRSK)
                            && s.next2 != 0 && s.isGreedy == 0) {
                        s.next2 = s.next1;
                        s.next1 = 1;
                        s.isGreedy = 1;
                    }
                    continue;
                } else if (s.type == Consts.ST_CHECK_COUNTER) {
                    if (pos + 3 < atomseq.size()) {
                        if (s.isGreedy == 0) {
                            s.next2 = s.next1;
                            s.next1 = 1;
                            s.isGreedy = 1;
                        }
                        continue;
                    }
                    return false;
                }
            }
            cur = boundary;
            revNfas.insert(0, atomseq);
        }
        return revNfas.size() == orglen;
    }

    /** {@code find_atom_boundary} (srell.hpp:20700-20849). */
    private int findAtomBoundary(StateArray nfas, int cur, int end, boolean separate) {
        int begin = cur;
        int charatomseqEndpos = cur;
        State charatomseqBegin = null;

        for (; cur < end;) {
            State cst = nfas.get(cur);
            switch (cst.type) {
                case Consts.ST_CHARACTER:
                case Consts.ST_CHARACTER_CLASS:
                    if (charatomseqBegin == null) {
                        charatomseqBegin = cst;
                    } else if (separate || !charatomseqBegin.isSameCharacterOrCharclass(cst)) {
                        return charatomseqEndpos;
                    }
                    charatomseqEndpos = ++cur;
                    continue;

                case Consts.ST_EPSILON:
                    if (cst.next2 == 0) {
                        if (charatomseqBegin != null) {
                            return charatomseqEndpos;
                        }
                        if (cst.charNum == Consts.ET_JMPINLP) {
                            ++cur;
                            continue;
                        } else if (cst.charNum == Consts.ET_NCGOPEN) {
                            int gend = skipGroup(nfas, cur);
                            return gend != 0 ? gend + 1 : 0;
                        } else if (cst.charNum != Consts.ET_BRNCHEND) {
                            return cur + 1;
                        }
                        return 0;
                    }
                    if (cst.charNum == Consts.ET_CCASTRSK) {
                        if (cur + 1 < end) {
                            State repatom = nfas.get(cur + 1);
                            if (charatomseqBegin == null) {
                                charatomseqBegin = repatom;
                            } else if (separate || !charatomseqBegin.isSameCharacterOrCharclass(repatom)) {
                                return charatomseqEndpos;
                            }
                            return cur + cst.farnext();
                        }
                        return 0;
                    } else if (cst.charNum == Consts.ET_ALT) {
                        if (charatomseqBegin != null) {
                            return charatomseqEndpos;
                        }
                        int altend = cur + cst.next2 - 1;
                        for (; nfas.get(altend).type == Consts.ST_EPSILON
                                && nfas.get(altend).charNum == Consts.ET_BRNCHEND; altend += nfas.get(altend).next1) {
                            // skips to the end of the last alternative
                        }
                        return altend;
                    }
                    if (cst.charNum == Consts.ET_DFASTRSK) {
                        return charatomseqBegin != null ? charatomseqEndpos : cur + cst.farnext();
                    }
                    return 0;

                case Consts.ST_SAVE_AND_RESET_COUNTER:
                case Consts.ST_CHECK_COUNTER: {
                    if (cst.type == Consts.ST_SAVE_AND_RESET_COUNTER) {
                        cur += cst.next1;
                    }
                    State ccstate = nfas.get(cur);
                    State repatom = nfas.get(cur + 3);
                    if (charatomseqBegin != null) {
                        if (separate || !charatomseqBegin.isSameCharacterOrCharclass(repatom)) {
                            return charatomseqEndpos;
                        }
                    } else if (repatom.isCharacterOrClass()) {
                        charatomseqBegin = repatom;
                    } else {
                        return cur + ccstate.farnext();
                    }
                    cur += ccstate.farnext();
                    charatomseqEndpos = cur;
                    continue;
                }

                case Consts.ST_BOL:
                case Consts.ST_EOL:
                case Consts.ST_BOUNDARY:
                case Consts.ST_BACKREFERENCE:
                    if (charatomseqBegin != null) {
                        return charatomseqEndpos;
                    }
                    return cur + 1;

                case Consts.ST_ROUNDBRACKET_OPEN:
                    if (charatomseqBegin != null) {
                        return charatomseqEndpos;
                    } else {
                        int rbend = skipBracket(cst.charNum, nfas, cur);
                        if (rbend != 0) {
                            return rbend + 1;
                        }
                    }
                    return 0;

                case Consts.ST_REPEAT_IN_PUSH:
                    if (charatomseqBegin != null) {
                        return charatomseqEndpos;
                    } else {
                        int rpend = skip0widthChecker(cst.charNum, nfas, cur);
                        if (rpend != 0) {
                            return rpend + 1;
                        }
                    }
                    return 0;

                case Consts.ST_LOOKAROUND_OPEN:
                    if (charatomseqBegin != null) {
                        return charatomseqEndpos;
                    }
                    return cur + cst.next1;

                case Consts.ST_ROUNDBRACKET_CLOSE:
                case Consts.ST_CHECK_0_WIDTH_REPEAT:
                case Consts.ST_LOOKAROUND_CLOSE:
                    return charatomseqEndpos;

                default:
                    return 0;
            }
        }
        return begin != charatomseqEndpos ? charatomseqEndpos : 0;
    }

    /** {@code find_better_es} (srell.hpp:20851-20927): picks the entry state with the fewest first units. */
    private boolean findBetterEs(int cur, Cvars cvars) {
        StateArray nfas = nfaStates;
        int betterpos = 0;
        long bpCunum = Consts.INVALID_U32VALUE;
        long charcount = 0;
        int needsRerun = 0;
        int nextNr = 0;
        RangePairs nextcc = new RangePairs();

        for (; cur < nfas.size();) {
            State state = nfas.get(cur);
            if (state.type == Consts.ST_EPSILON) {
                if (state.next2 == 0 && state.charNum != Consts.ET_JMPINLP) {
                    ++cur;
                    continue;
                }
            } else if (state.type == Consts.ST_ROUNDBRACKET_OPEN) {
                cur += state.next1;
                nextNr = 1;
                continue;
            } else if (state.type == Consts.ST_BOL || state.type == Consts.ST_EOL || state.type == Consts.ST_BOUNDARY) {
                cur += state.next1;
                continue;
            } else if (state.type == Consts.ST_ROUNDBRACKET_CLOSE) {
                cur += state.next2;
                continue;
            } else if (state.type == Consts.ST_BACKREFERENCE || state.type == Consts.ST_LOOKAROUND_OPEN) {
                break;
            }
            int boundary = findAtomBoundary(nfas, cur, nfas.size(), true);
            if (boundary == 0 || cur == boundary) {
                break;
            }
            nextcc.clear();
            boolean canbe0length = gatherNextchars(nextcc, cur, 0, false);
            if (canbe0length) {
                break;
            }
            long cunum = nextcc.numCodeunits();
            boolean hasObstacle = hasObstacleToReverse(cur, boundary, true);
            if (bpCunum >= cunum) {
                betterpos = cur;
                bpCunum = cunum;
                ++charcount;
                needsRerun |= nextNr;
            }
            if (hasObstacle) {
                break;
            }
            int atomlen = boundary - cur;
            if ((atomlen != 1 || !state.isCharacterOrClass())
                    && (atomlen != 6 || nfas.get(cur + 2).type != Consts.ST_CHECK_COUNTER
                        || !nfas.get(cur + 2).qIsSame() || !nfas.get(cur + 5).isCharacterOrClass())) {
                nextNr = 1;
            }
            cur = boundary;
        }
        return (charcount > 1) ? createRewinder(betterpos, needsRerun, cvars) : false;
    }
}
