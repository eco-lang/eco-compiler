package eco.kernel.elm.regex;

/**
 * The regex engine's interface to the {@code Regex} kernel: the side table of compiled patterns
 * with its interning (elm-kernel/src/regex/RegexExports.cpp:83-141), and the match iteration
 * of {@code srell::regex_iterator} (elm-kernel/vendor/srell.hpp:23484-23613).
 */
public final class Engine {
    private Engine() {}

    /** A failure of the engine: an invalid pattern, or a match that ran out of its backtracking budget. */
    public static final class RegexError extends RuntimeException {
        private static final long serialVersionUID = 1L;

        /** SRELL's {@code regex_constants::error_type}. */
        public final int code;

        RegexError(int code) {
            super("regex_error " + code, null, false, false);
            this.code = code;
        }
    }

    /**
     * {@code s_nextRegexId}, {@code regexTable()} and {@code internTable()}
     * (RegexExports.cpp:83-111): ids start at 1, are never reused, and equal patterns compiled with
     * equal flags share one id. Entries are never removed. Synchronised, though only the eco thread
     * compiles regexes.
     */
    private static long nextRegexId = 1;
    private static final eco.runtime.LongMap<Program> REGEX_TABLE = new eco.runtime.LongMap<>();
    private static final eco.kernel.system.io.StringLongMap INTERN_TABLE = new eco.kernel.system.io.StringLongMap();

    /**
     * {@code internRegex} (RegexExports.cpp:120-141): the id of {@code pattern} compiled with the
     * given options, compiling and registering it the first time. Throws {@link RegexError} when it
     * does not compile, entering nothing.
     */
    public static synchronized long internRegex(java.lang.String pattern, boolean caseInsensitive, boolean multiline) {
        // internKey (RegexExports.cpp:102-111): one unit with the two flag bits, then the pattern.
        java.lang.String key = (char) ((caseInsensitive ? 1 : 0) | (multiline ? 2 : 0)) + pattern;
        long known = INTERN_TABLE.get(key, 0L);   // ids start at 1
        if (known != 0) {
            return known;
        }
        long flags = Consts.ECMASCRIPT;
        if (caseInsensitive) {
            flags |= Consts.ICASE;
        }
        if (multiline) {
            flags |= Consts.MULTILINE;
        }
        Program re = compile(pattern, flags);
        long id = nextRegexId++;
        REGEX_TABLE.put(id, re);
        INTERN_TABLE.put(key, id);
        return id;
    }

    /** {@code getCompiledRegex}'s table lookup (RegexExports.cpp:217-221): null for an unknown id. */
    public static synchronized Program lookup(long id) {
        return REGEX_TABLE.get(id);
    }

    /**
     * A matcher that left the state array (only possible if a compiled program were corrupt, which
     * the compiler rules out): reported as SRELL's {@code error_internal}, the code its matcher
     * returns for a corrupt state (srell.hpp:23136-23138).
     */
    private static RegexError internal() {
        return new RegexError(Consts.ERROR_INTERNAL);
    }

    /** Compiles {@code pattern} with SRELL option flags; throws {@link RegexError} when it does not compile. */
    static Program compile(java.lang.String pattern, long flags) {
        try {
            return Compiler.compile(pattern.toCharArray(), flags).program;
        } catch (Compiler.Error e) {
            throw new RegexError(e.code);
        }
    }

    /** {@code srell::regex_search(begin, end, re)}: whether {@code re} matches anywhere in {@code subject}. */
    public static boolean search(Program re, java.lang.String subject) {
        return search(re, subject.toCharArray());
    }

    /**
     * {@link #search(Program, java.lang.String)} over the UTF-16 units {@code text} (read only; the
     * whole array is the subject).
     */
    public static boolean search(Program re, char[] text) {
        try {
            return new Matcher(re, text).search(0, text.length, 0, Consts.MATCH_DEFAULT) != null;
        } catch (Compiler.Error e) {
            throw new RegexError(e.code);
        } catch (RuntimeException e) {
            throw internal();
        }
    }

    /**
     * {@code regex_iterator<std::u16string::const_iterator>} (srell.hpp:23484-23613) over a whole
     * subject: the constructor finds the first match and {@link #next} the following one, so a
     * {@link RegexError} can come from either. After an empty match the next search starts at the
     * same position with {@code match_not_null | match_continuous}, and if that fails, one unit
     * further on with {@code match_prev_avail}.
     */
    public static final class Iterator {
        private final Matcher matcher;
        private final int begin;
        private final int end;
        private int flags;
        private Matcher.Result match;

        public Iterator(Program re, java.lang.String subject) {
            this(re, subject.toCharArray());
        }

        /** An iterator over the UTF-16 units {@code text} (read only; the whole array is the subject). */
        public Iterator(Program re, char[] text) {
            this.matcher = new Matcher(re, text);
            this.begin = 0;
            this.end = text.length;
            this.flags = Consts.MATCH_DEFAULT;
            this.match = search(begin, flags);
        }

        private Matcher.Result search(int start, int f) {
            try {
                return matcher.search(start, end, begin, f);
            } catch (Compiler.Error e) {
                throw new RegexError(e.code);
            } catch (RuntimeException e) {
                throw internal();
            }
        }

        /** Whether the iterator is past the last match ({@code it == regex_iterator()}). */
        public boolean done() {
            return match == null;
        }

        /** The current match's start, in UTF-16 units. */
        public int position() {
            return match.first[0];
        }

        /** The current match's length, in UTF-16 units. */
        public int length() {
            return match.second[0] - match.first[0];
        }

        /** The number of groups after the whole match ({@code match.size() - 1}). */
        public int groupCount() {
            return match.first.length - 1;
        }

        /** Group {@code i}'s start (1-based), or -1 when it did not participate. */
        public int groupStart(int i) {
            return match.first[i];
        }

        /** Group {@code i}'s end (1-based), or -1 when it did not participate. */
        public int groupEnd(int i) {
            return match.second[i];
        }

        /** {@code operator++} (srell.hpp:23559-23595). */
        public void next() {
            if (match != null) {
                int start = match.second[0];
                if (match.first[0] == start) {
                    if (start == end) {
                        match = null;
                    } else {
                        match = search(start, flags | Consts.MATCH_NOT_NULL | Consts.MATCH_CONTINUOUS);
                        if (match == null) {
                            ++start;
                            flags |= Consts.MATCH_PREV_AVAIL;
                            match = search(start, flags);
                        }
                    }
                } else {
                    flags |= Consts.MATCH_PREV_AVAIL;
                    match = search(start, flags);
                }
            }
        }
    }
}
