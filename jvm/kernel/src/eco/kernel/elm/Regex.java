package eco.kernel.elm;

import eco.kernel.elm.regex.Engine;
import eco.kernel.elm.regex.Program;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.EStr;
import eco.runtime.EStrBuilder;
import eco.runtime.EStrs;
import eco.runtime.Empty;
import eco.runtime.Record;
import eco.runtime.Rt;
import eco.runtime.Shapes;

/**
 * The elm/regex kernel ({@code Elm_Kernel_Regex_*}; elm-kernel-cpp/src/regex/RegexExports.cpp). The
 * engine is a port of the vendored SRELL 4.140 the native kernel uses ({@link eco.kernel.elm.regex}),
 * never {@code java.util.regex}: patterns are SRELL's ECMAScript syntax and both pattern and subject
 * are read one UTF-16 unit per character, so a match's {@code index} is a UTF-16 index and a
 * character above U+FFFF is two characters, one per surrogate (RegexExports.cpp:14-22).
 *
 * <p>A {@code Regex} value is a Custom with tag {@code CTOR_REGEX} (0xFF00) and the fields
 * [side-table id, caseInsensitive 0/1, multiline 0/1], all Ints (RegexExports.cpp:64-66, 143-152).
 * Equal patterns compiled with equal options share one id (they are interned), so equal regexes are
 * equal values, as natively. A count {@code n} limits the matches used: 0 means none and a negative
 * {@code n} no limit. Only the engine's own failure (an invalid pattern, or a match that runs out of
 * its backtracking budget) is caught; anything else, such as an exception thrown by the replacer,
 * propagates (RegexExports.cpp:36-39).
 *
 * <p>Strings (phase 5, H4/H7): the subject is handed to the engine as its UTF-16 units, one copy
 * as natively (RegexExports.cpp converts to {@code std::u16string}), or the char-form array itself
 * when the String is exactly that array; a rope is flattened once (cached in the node). Matches,
 * groups and split pieces are slices of the subject ({@link EStrs#sub}: at most 128 units copied,
 * longer ones share); a replacement is built in an {@link EStrBuilder}. The pattern goes to the
 * engine as Java text: it is compiled once and is the intern table's key.
 */
public final class Regex {
    private Regex() {}

    /** {@code CTOR_REGEX} (RegexExports.cpp:66). */
    private static final int CTOR_REGEX = 0xFF00;

    /** A String value as Empty or its flat run (a rope's flat copy is cached in the node). */
    private static Object flatSubject(Object str) {
        Object s = Rt.estr(str);
        return s == Empty.INSTANCE ? s : EStrs.flat(s);
    }

    /**
     * The UTF-16 units of {@code subj} (Empty or an {@link EStr}) for the engine, which only reads
     * them: the char-form array itself when the run is that whole array, else a copy.
     */
    private static char[] units(Object subj) {
        if (subj instanceof EStr e) {
            char[] w = e.wideArray();
            int n = e.length();
            if (w != null && e.offset() == 0 && w.length == n) {
                return w;
            }
            char[] c = new char[n];
            EStrs.copyUnits(e, 0, n, c, 0);
            return c;
        }
        return new char[0];
    }

    /** The id of {@code never}'s pattern, compiled on the first call (RegexExports.cpp:304). */
    private static long neverId;

    /** {@code regexValue} (RegexExports.cpp:143-152). */
    private static Object regexValue(long id, boolean caseInsensitive, boolean multiline) {
        return Shapes.customJJJ(CTOR_REGEX, id, caseInsensitive ? 1 : 0, multiline ? 1 : 0);
    }

    /**
     * {@code getCompiledRegex} (RegexExports.cpp:205-222): the compiled pattern {@code regex} names,
     * or null when it is not a Custom with tag {@code CTOR_REGEX} or its id is not in the table.
     */
    private static Program getCompiledRegex(Object regex) {
        if (!(regex instanceof Custom c) || c.tag() != CTOR_REGEX) {
            return null;
        }
        return Engine.lookup(c.getLong(0));
    }

    /**
     * {@code Elm_Kernel_Regex_never} (RegexExports.cpp:299-309): a Regex compiled from {@code (?!)},
     * which matches nowhere; every call names the same table entry.
     */
    public static synchronized Object never() {
        if (neverId == 0) {
            try {
                neverId = Engine.internRegex("(?!)", false, false);
            } catch (Engine.RegexError e) {
                return Empty.INSTANCE;
            }
        }
        return regexValue(neverId, false, false);
    }

    /**
     * {@code Elm_Kernel_Regex_infinity} (RegexExports.cpp:311-314). The C++ returns a double
     * +infinity, but the compiler declares the kernel {@code () -> i64} (its type is inferred from
     * the Int parameter of {@code findAtMost} and friends), so natively the caller reads whatever the
     * integer return register holds (design_docs/kernel-boundary/audit-04-json-url-parser-regex-bytes.md,
     * item 12) and only gets "every match" because the kernels treat {@code n <= 0} as no limit.
     * The JVM descriptor follows the declaration; the value is -1, the kernels' documented
     * "no limit" ({@code n < 0}, RegexExports.cpp:29-30).
     */
    public static long infinity() {
        return -1L;
    }

    /**
     * {@code Elm_Kernel_Regex_fromStringWith} (RegexExports.cpp:316-347): {@code Just} the Regex of
     * {@code pattern}, or Nothing when it does not compile. {@code options} is
     * {@code { caseInsensitive : Bool, multiline : Bool }}, two Bool slots in that order.
     */
    public static Object fromStringWith(Object options, Object pattern) {
        if (!(options instanceof Record opts)) {
            return Empty.INSTANCE;
        }
        boolean caseInsensitive = opts.get(0) == Boolean.TRUE;
        boolean multiline = opts.get(1) == Boolean.TRUE;
        long id;
        try {
            id = Engine.internRegex(Rt.str(pattern), caseInsensitive, multiline);
        } catch (Engine.RegexError e) {
            return Empty.INSTANCE;
        }
        return Shapes.custom(0, new Object[] {regexValue(id, caseInsensitive, multiline)});
    }

    /**
     * {@code Elm_Kernel_Regex_contains} (RegexExports.cpp:349-367): whether {@code regex} matches
     * anywhere in {@code str}; False for an unknown regex or when the engine fails.
     */
    public static Object contains(Object regex, Object str) {
        Program re = getCompiledRegex(regex);
        if (re == null) {
            return Boolean.FALSE;
        }
        try {
            return Engine.search(re, units(flatSubject(str))) ? Boolean.TRUE : Boolean.FALSE;
        } catch (Engine.RegexError e) {
            return Boolean.FALSE;
        }
    }

    /**
     * {@code createMatch} (RegexExports.cpp:240-293): the record
     * {@code { match, index, number, submatches }} in the compiler's slot order index, number,
     * match, submatches; a group that did not participate is Nothing, one that matched the empty
     * string {@code Just ""}.
     */
    private static Object createMatch(Object subject, Engine.Iterator it, long number) {
        Object submatches = Empty.INSTANCE;
        for (int i = it.groupCount(); i >= 1; --i) {
            int s = it.groupStart(i);
            Object v = s >= 0
                    ? Shapes.custom(0, new Object[] {EStrs.sub(subject, s, it.groupEnd(i))})
                    : Empty.INSTANCE;
            submatches = Shapes.cons(v, submatches);
        }
        int at = it.position();
        Object match = EStrs.sub(subject, at, at + it.length());
        return Shapes.recordJJOO(at, number, match, submatches);
    }

    /** The Elm list of {@code items}, in order. */
    private static Object list(java.util.ArrayList<Object> items) {
        Object out = Empty.INSTANCE;
        for (int i = items.size() - 1; i >= 0; --i) {
            out = Shapes.cons(items.get(i), out);
        }
        return out;
    }

    /**
     * {@code Elm_Kernel_Regex_findAtMost} (RegexExports.cpp:369-413): the Match records of the first
     * {@code n} matches, numbered from 1; the empty list for an unknown regex or when the engine
     * fails anywhere, including while looking for the match after the last one used.
     */
    public static Object findAtMost(long n, Object regex, Object str) {
        if (n == 0) {
            return Empty.INSTANCE;
        }
        Program re = getCompiledRegex(regex);
        if (re == null) {
            return Empty.INSTANCE;
        }
        Object subject = flatSubject(str);
        java.util.ArrayList<Object> matches = new java.util.ArrayList<>();
        long matchNum = 0;
        try {
            for (Engine.Iterator it = new Engine.Iterator(re, units(subject)); !it.done(); it.next()) {
                if (n > 0 && matchNum >= n) {
                    break;
                }
                matches.add(createMatch(subject, it, matchNum + 1));
                ++matchNum;
            }
        } catch (Engine.RegexError e) {
            return Empty.INSTANCE;
        }
        return list(matches);
    }

    /**
     * {@code Elm_Kernel_Regex_replaceAtMost} (RegexExports.cpp:415-487): {@code str} with its first
     * {@code n} matches replaced by what {@code closure} (Match -> String) returns for each, called
     * once per match in order; {@code str} itself for an unknown regex, {@code n == 0}, or when the
     * engine fails part-way.
     */
    public static Object replaceAtMost(long n, Object regex, Object closure, Object str) {
        Program re = getCompiledRegex(regex);
        if (re == null) {
            return str;
        }
        if (n == 0) {
            return str;
        }
        Object subject = flatSubject(str);
        EStrBuilder result = new EStrBuilder();
        int lastEnd = 0;
        long matchNum = 0;
        try {
            for (Engine.Iterator it = new Engine.Iterator(re, units(subject)); !it.done(); it.next()) {
                if (n > 0 && matchNum >= n) {
                    break;
                }
                int matchStart = it.position();
                int matchLen = it.length();
                result.append(subject, lastEnd, matchStart);
                Object matchRecord = createMatch(subject, it, matchNum + 1);
                Object replacement = ((Closure) closure).call1(matchRecord);
                result.append(Rt.estr(replacement));
                lastEnd = matchStart + matchLen;
                ++matchNum;
            }
            result.append(subject, lastEnd, EStrs.length(subject));
        } catch (Engine.RegexError e) {
            return str;
        }
        return result.build();
    }

    /**
     * {@code Elm_Kernel_Regex_splitAtMost} (RegexExports.cpp:489-548): the parts of {@code str}
     * between its first {@code n} matches; {@code [str]} for an unknown regex, {@code n == 0}, an
     * empty {@code str}, or when the engine fails part-way.
     */
    public static Object splitAtMost(long n, Object regex, Object str) {
        Program re = getCompiledRegex(regex);
        if (re == null) {
            return Shapes.cons(str, Empty.INSTANCE);
        }
        Object subject = flatSubject(str);
        if (n == 0 || subject == Empty.INSTANCE) {
            return Shapes.cons(str, Empty.INSTANCE);
        }
        java.util.ArrayList<Object> parts = new java.util.ArrayList<>();
        int lastEnd = 0;
        long splitCount = 0;
        try {
            for (Engine.Iterator it = new Engine.Iterator(re, units(subject)); !it.done(); it.next()) {
                if (n > 0 && splitCount >= n) {
                    break;
                }
                int matchStart = it.position();
                int matchLen = it.length();
                parts.add(EStrs.sub(subject, lastEnd, matchStart));
                lastEnd = matchStart + matchLen;
                ++splitCount;
            }
            parts.add(EStrs.sub(subject, lastEnd, EStrs.length(subject)));
        } catch (Engine.RegexError e) {
            return Shapes.cons(str, Empty.INSTANCE);
        }
        return list(parts);
    }
}
