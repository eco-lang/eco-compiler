package eco.kernel.elm.regex;

/**
 * SRELL's constants (elm-kernel-cpp/vendor/srell.hpp:180-545): option and match flags, error
 * codes, NFA state types, and the {@code constants}, {@code masks}, {@code sflags} and
 * {@code epsilon_type} namespaces. Every {@code ui_l32} value is held in a {@code long}, so the
 * C++ unsigned comparisons keep their meaning.
 */
final class Consts {
    private Consts() {}

    // regex_constants::syntax_option_type (srell.hpp:182-205).
    static final long ICASE = 1 << 1;
    static final long NOSUBS = 1 << 2;
    static final long ECMASCRIPT = 1 << 0;
    static final long MULTILINE = 1 << 4;
    static final long STICKY = 1 << 5;
    static final long DOTALL = 1 << 6;
    static final long UNICODESETS = 1 << 7;
    static final long QUIET = 1 << 8;
    static final long BACK = 1 << 9;
    static final long PFLAGSMASK = (1 << 9) - 1;

    // regex_constants::match_flag_type (srell.hpp:245-266).
    static final int MATCH_DEFAULT = 0;
    static final int MATCH_NOT_BOL = 1 << 0;
    static final int MATCH_NOT_EOL = 1 << 1;
    static final int MATCH_NOT_BOW = 1 << 2;
    static final int MATCH_NOT_EOW = 1 << 3;
    static final int MATCH_NOT_NULL = 1 << 4;
    static final int MATCH_CONTINUOUS = 1 << 5;
    static final int MATCH_PREV_AVAIL = 1 << 6;
    static final int MATCH_MATCH = 1 << 9;

    // regex_constants::error_type (srell.hpp:306-352).
    static final int ERROR_ESCAPE = 102;
    static final int ERROR_BACKREF = 103;
    static final int ERROR_BRACK = 104;
    static final int ERROR_PAREN = 105;
    static final int ERROR_BRACE = 106;
    static final int ERROR_BADBRACE = 107;
    static final int ERROR_RANGE = 108;
    static final int ERROR_BADREPEAT = 110;
    static final int ERROR_COMPLEXITY = 111;
    static final int ERROR_UTF8 = 113;
    static final int ERROR_PROPERTY = 114;
    static final int ERROR_NOESCAPE = 115;
    static final int ERROR_OPERATOR = 116;
    static final int ERROR_COMPLEMENT = 117;
    static final int ERROR_MODIFIER = 118;
    static final int ERROR_INTERNAL = 999;

    // re_state_type (srell.hpp:367-405).
    static final int ST_CHARACTER = 0x00;
    static final int ST_CHARACTERI = 0x01;
    static final int ST_CHARACTER_CLASS = 0x02;
    static final int ST_EPSILON = 0x03;
    static final int ST_CHECK_COUNTER = 0x04;
    static final int ST_INCREMENT_COUNTER = 0x05;
    static final int ST_DECREMENT_COUNTER = 0x06;
    static final int ST_SAVE_AND_RESET_COUNTER = 0x07;
    static final int ST_RESTORE_COUNTER = 0x08;
    static final int ST_ROUNDBRACKET_OPEN = 0x09;
    static final int ST_ROUNDBRACKET_POP = 0x0a;
    static final int ST_ROUNDBRACKET_CLOSE = 0x0b;
    static final int ST_REPEAT_IN_PUSH = 0x0c;
    static final int ST_REPEAT_IN_POP = 0x0d;
    static final int ST_CHECK_0_WIDTH_REPEAT = 0x0e;
    static final int ST_BACKREFERENCE = 0x0f;
    static final int ST_LOOKAROUND_OPEN = 0x10;
    static final int ST_LOOKAROUND_POP = 0x11;
    static final int ST_BOL = 0x12;
    static final int ST_EOL = 0x13;
    static final int ST_BOUNDARY = 0x14;
    static final int ST_SUCCESS = 0x15;
    static final int ST_LOOKAROUND_CLOSE = ST_SUCCESS;
    static final int ST_ZERO_WIDTH_BOUNDARY = ST_LOOKAROUND_OPEN;

    // constants (srell.hpp:411-419).
    static final long UNICODE_MAX_CODEPOINT = 0x10ffff;
    static final long INVALID_U32VALUE = 0xFFFFFFFFL;
    static final long MAX_U32VALUE = 0xFFFFFFFEL;
    static final long CCSTR_EMPTY = 0xFFFFFFFFL;
    static final long INFINITY = 0xFFFFFFFFL;

    // masks (srell.hpp:421-428).
    static final long ASC_ICASE = 0x20;
    static final long CFOLDED = 0x200000;
    static final long CF_CHAR = 0x1fffff;

    // sflags (srell.hpp:430-440).
    static final long IS_NOT = 1;
    static final long SF_ICASE = 1;
    static final long SF_MULTILINE = 1;
    static final long BACKREFNO_UNRESOLVED = 1 << 1;
    static final long HOOKING = 1 << 2;
    static final long HOOKEDLAST = 1 << 3;
    static final long BYN2 = 1 << 4;
    static final long CLRN2 = 1 << 5;

    // epsilon_type (srell.hpp:526-542).
    static final long ET_DFASTRSK = 0x40;
    static final long ET_CCASTRSK = 0x2a;
    static final long ET_ALT = 0x7c;
    static final long ET_NCGOPEN = 0x3a;
    static final long ET_NCGCLOSE = 0x3b;
    static final long ET_JMPINLP = 0x2b;
    static final long ET_BRNCHEND = 0x2f;
    static final long ET_FMRBCKRF = 0x5c;
    static final long ET_BO1FMRBR = 0x31;
    static final long ET_BO2FMRBR = 0x32;
    static final long ET_BO2SKPD = 0x21;
    static final long ET_RVFMRCG = 0x28;
    static final long ET_MFRFMRCG = 0x29;
    static final long ET_AOFMRAST = 0x78;

    /** {@code SRELL_MAX_DEPTH} (srell.hpp:17230). */
    static final long MAX_DEPTH = 256;

    /** {@code re_object_core::lcounter_defnum_} (srell.hpp:17282): the backtracking budget, 1 << 21. */
    static final long LCOUNTER_DEFNUM = 1L << 21;

    /** Truncates to {@code ui_l32}. */
    static long u32(long v) {
        return v & 0xFFFFFFFFL;
    }
}
